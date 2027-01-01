#include <algorithm>
#include <chrono>
#include <cstdio>
#include <iterator>
#include <random>
#include <sstream>

#include <anno/net/session.hpp>
#include <anno/sim/enhanced_gameplay.hpp>

namespace anno::net {

namespace {

constexpr std::size_t kSnapshotChunkBytes = 1080;
constexpr std::size_t kMaxSnapshotCompressedBytes = 128u * 1024u * 1024u;
constexpr std::size_t kCh0FragDataBytes = 1180; // leaves room for 9B frag header <= 1200B
constexpr std::size_t kMaxCh0ReassembledBytes = 512u * 1024u;
constexpr std::uint16_t kMaxCh0Fragments = 512u;
constexpr std::uint64_t kConnectTimeoutMs = 10000u;

std::uint32_t speed_for_mp_step_ms(std::uint32_t step_ms, std::uint32_t turn_interval_ms = 100u) {
    const std::uint32_t iv = std::max<std::uint32_t>(1u, turn_interval_ms);
    const std::uint32_t pct = (step_ms * 100u + iv / 2u) / iv;
    if (pct <= 60u) {
        return 50u;
    }
    if (pct <= 140u) {
        return 100u;
    }
    if (pct <= 280u) {
        return 200u;
    }
    return 400u;
}

bool colour_taken_by_occupied(const std::vector<LobbySeat>& seats, std::uint8_t col,
                              std::uint8_t ignore_seat) {
    for (const auto& s : seats) {
        if (s.seat_index != ignore_seat && s.kind != SeatKind::Open &&
            (s.colour % kNumLobbyColours) == (col % kNumLobbyColours)) {
            return true;
        }
    }
    return false;
}

std::uint8_t next_free_colour(const std::vector<LobbySeat>& seats, std::uint8_t preferred,
                              std::uint8_t ignore_seat) {
    const std::uint8_t pref = preferred % kNumLobbyColours;
    if (!colour_taken_by_occupied(seats, pref, ignore_seat)) {
        return pref;
    }
    for (std::uint8_t c = 0; c < kNumLobbyColours; ++c) {
        if (!colour_taken_by_occupied(seats, c, ignore_seat)) {
            return c;
        }
    }
    return pref;
}

std::uint32_t random_session_id() {
    std::random_device rd;
    const std::uint32_t v = rd();
    return v != 0 ? v : 0x15031503u;
}

std::uint64_t random_token64() {
    std::random_device rd;
    const std::uint64_t hi = rd();
    const std::uint64_t lo = rd();
    const std::uint64_t v = (hi << 32) ^ lo;
    return v != 0 ? v : 0x1503CAFEBEEF0001ULL;
}

std::uint32_t mp_step_ms_for_speed(std::uint32_t pct, std::uint32_t turn_interval_ms = 100u) {
    // True real-time parity with Singleplayer (executed in deterministic 20ms substeps;
    // at 50% with 100ms turns: 50ms = 20+20+10; at 400% with 50ms LAN turns: 200ms = 10x20ms;
    // at 400% with 100ms turns: 400ms = 20x20ms).
    std::uint32_t norm = 100u;
    if (pct <= 50u) {
        norm = 50u;
    } else if (pct >= 400u) {
        norm = 400u;
    } else if (pct >= 200u) {
        norm = 200u;
    }
    const std::uint32_t raw = (norm * std::max<std::uint32_t>(20u, turn_interval_ms)) / 100u;
    return std::max<std::uint32_t>(10u, raw);
}

} // namespace

std::string ContentIdentity::describe_mismatch(const ContentIdentity& other) const {
    std::vector<std::string> diffs;
    if (registry_digest != other.registry_digest) {
        diffs.push_back("type_registry");
    }
    if (walk_tables_digest != other.walk_tables_digest) {
        diffs.push_back("walk_tables");
    }
    if (rules_digest != other.rules_digest) {
        diffs.push_back("rules");
    }
    if (state_hash_version != other.state_hash_version) {
        diffs.push_back("state_version");
    }
    if (map_digest != other.map_digest) {
        diffs.push_back("map");
    }
    std::ostringstream oss;
    for (std::size_t i = 0; i < diffs.size(); ++i) {
        if (i > 0) {
            oss << ", ";
        }
        oss << diffs[i];
    }
    return oss.str();
}

MpSession::MpSession(std::unique_ptr<ITransport> transport, SessionTuning tuning)
    : transport_(transport ? std::move(transport) : std::make_unique<UdpTransport>()),
      tuning_(tuning) {}

MpSession::~MpSession() { disconnect(); }

void MpSession::write_content_id(WireWriter& w, const ContentIdentity& id) {
    w.u64(id.registry_digest);
    w.u64(id.walk_tables_digest);
    w.u64(id.rules_digest);
    w.u32(id.state_hash_version);
    w.u64(id.map_digest);
}

ContentIdentity MpSession::read_content_id(WireReader& r) {
    ContentIdentity id;
    id.registry_digest = r.u64();
    id.walk_tables_digest = r.u64();
    id.rules_digest = r.u64();
    id.state_hash_version = r.u32();
    id.map_digest = r.u64();
    return id;
}

formats::Result<std::uint16_t, std::string>
MpSession::host(std::uint16_t port, const LobbyConfig& config, std::string player_name,
                bool advertise_lan, std::uint16_t discovery_port) {
    disconnect();
    if (!transport_->bind(port, /*enable_broadcast=*/true)) {
        return std::string("failed to bind UDP port ") + std::to_string(port);
    }
    is_host_ = true;
    session_id_ = random_session_id();
    session_secret_ = random_token64();
    local_auth_token_ = random_token64();
    epoch_ = 1;
    local_seat_ = 0;
    host_seat_ = 0;
    local_peer_id_ = 1;
    next_peer_id_ = 2;
    last_scheduled_turn_ = 0;
    public_endpoint_.reset();
    stun_txid_.reset();
    local_name_ = sanitize_name(player_name);
    if (local_name_.empty()) {
        local_name_ = "Host";
    }
    config_ = config;
    if (config_.max_players < 2) {
        config_.max_players = 2;
    }
    if (config_.max_players > kMaxLobbySeats) {
        config_.max_players = static_cast<std::uint8_t>(kMaxLobbySeats);
    }
    config_.host_name = local_name_;
    phase_ = SessionPhase::Lobby;
    current_turn_ = 0;
    executed_turn_ = 0;
    next_ready_turn_ = 1;
    paused_ = false;
    speed_percent_ = 100;
    effective_speed_percent_ = 100;
    active_turn_interval_ms_ = static_cast<std::uint32_t>(std::max<std::uint64_t>(20u, tuning_.turn_interval_ms));
    last_turn_iv_switch_ms_ = 0;
    governed_step_ms_ = 0;
    governor_ramp_counter_ = 0;
    local_advance_ema_0p1ms_ = 0;

    seats_.clear();
    seats_.resize(config_.max_players);
    for (std::uint8_t i = 0; i < config_.max_players; ++i) {
        seats_[i].seat_index = i;
        seats_[i].player_id = static_cast<std::uint32_t>(i + 1u);
        seats_[i].colour = i % kNumLobbyColours;
        if (i == 0) {
            seats_[i].kind = SeatKind::Human;
            seats_[i].peer_id = local_peer_id_;
            seats_[i].name = local_name_;
            seats_[i].ready = true;
            seats_[i].connected = true;
        } else {
            seats_[i].kind = SeatKind::Open;
            seats_[i].name = "Open";
        }
    }
    seat_endpoints_.clear();
    seat_endpoints_[0] = transport_->local_endpoint();

    if (advertise_lan) {
        advertiser_ = std::make_unique<LanAdvertiser>();
        (void)advertiser_->start(discovery_port);
        host_update_lan_listing();
    }
    push_system_chat(0, "Lobby hosted on UDP port " + std::to_string(transport_->local_port()));
    return transport_->local_port();
}

formats::Result<bool, std::string> MpSession::join(const Endpoint& host_ep, std::string player_name,
                                                   std::uint16_t local_port) {
    disconnect();
    if (!transport_->bind(local_port, /*enable_broadcast=*/false)) {
        return std::string("failed to bind local UDP socket");
    }
    is_host_ = false;
    host_endpoint_ = host_ep;
    local_name_ = sanitize_name(player_name);
    if (local_name_.empty()) {
        local_name_ = "Player";
    }
    phase_ = SessionPhase::Connecting;
    epoch_ = 1;
    session_id_ = 0;
    local_peer_id_ = 0;
    local_auth_token_ = 0;
    session_secret_ = 0;
    current_turn_ = 0;
    executed_turn_ = 0;
    next_ready_turn_ = 1;
    last_scheduled_turn_ = 0;
    last_join_req_ms_ = 0;
    connect_start_ms_ = 0;
    last_error_.clear();
    early_connect_pkts_.clear();
    peers_.clear();

    PeerState host_peer;
    host_peer.peer_id = 1;
    host_peer.seat = 0;
    host_peer.endpoint = host_ep;
    host_peer.name = "Host";
    configure_peer_channels(host_peer);
    peers_.emplace(1, std::move(host_peer));
    return true;
}

void MpSession::disconnect() {
    if (phase_ != SessionPhase::Idle && phase_ != SessionPhase::Disconnected && transport_ &&
        transport_->is_open()) {
        WireWriter w;
        w.u32(local_peer_id_);
        w.u8(local_seat_);
        if (is_host_) {
            for (const auto& [pid, peer] : peers_) {
                send_raw(peer.endpoint, Channel::Telemetry, MsgType::LeaveNotice, 0, 0, 0, w.data());
            }
        } else {
            send_raw(host_endpoint_, Channel::Telemetry, MsgType::LeaveNotice, 0, 0, 0, w.data());
        }
    }
    if (stun_resolve_future_.valid()) {
        stun_resolve_future_.wait();
        stun_resolve_future_ = {};
    }
    if (advertiser_) {
        advertiser_->stop();
        advertiser_.reset();
    }
    if (transport_) {
        transport_->close();
    }
    peers_.clear();
    seats_.clear();
    seat_endpoints_.clear();
    scheduled_cmds_.clear();
    scheduled_seat_events_.clear();
    turn_history_.clear();
    local_hashes_.clear();
    rx_future_turns_.clear();
    ready_turns_.clear();
    unacked_local_cmds_.clear();
    next_local_cmd_seq_ = 1;
    executed_receipts_ = {};
    awaiting_command_progress_ = false;
    capture_receipts_.clear();
    early_connect_pkts_.clear();
    rx_snapshot_.reset();
    pending_snapshot_.reset();
    local_recovery_gen_ = 0;
    committed_recovery_gen_ = 0;
    recovery_started_ms_ = 0;
    last_rx_snapshot_progress_ms_ = 0;
    verify_sent_gen_ = 0;
    verify_sent_ms_ = 0;
    pending_activation_turn_.reset();
    last_confirmed_turn_ = 0;
    migration_barrier_until_ms_ = 0;
    migration_base_turn_ = 0;
    start_barrier_pending_ = false;
    start_barrier_since_ms_ = 0;
    local_start_ready_ = false;
    local_start_rules_digest_ = 0;
    local_start_map_digest_ = 0;
    local_start_turn0_hash_ = 0;
    last_turn_resend_req_ms_ = 0;
    last_turn_resend_from_ = 0;
    public_endpoint_.reset();
    stun_txid_.reset();
    local_auth_token_ = 0;
    session_secret_ = 0;
    last_scheduled_turn_ = 0;
    effective_speed_percent_ = 100;
    active_turn_interval_ms_ = 100;
    last_turn_iv_switch_ms_ = 0;
    governed_step_ms_ = 0;
    governor_ramp_counter_ = 0;
    local_advance_ema_0p1ms_ = 0;
    phase_ = SessionPhase::Idle;
    is_host_ = false;
}

void MpSession::configure_peer_channels(PeerState& peer) {
    peer.ch0.set_max_window(64);
    peer.ch0.set_max_burst(32);
    // Match the 256-bit extended SACK window so multi-MiB 12-player Huge-map snapshots
    // transfer in seconds over WAN latency/loss instead of stalling below recovery timeout.
    peer.ch1.set_max_window(256);
    peer.ch1.set_max_burst(32);
}

std::uint64_t MpSession::effective_command_delay() const {
    if (!tuning_.adaptive_command_delay) {
        return std::max<std::uint64_t>(1u, tuning_.command_delay_turns);
    }
    std::uint32_t max_rtt = 0;
    for (const auto& [pid, peer] : peers_) {
        if (!peer.dropped && !peer.catching_up) {
            max_rtt = std::max(max_rtt, peer.rtt_ms);
        }
    }
    const std::uint64_t iv = std::max<std::uint64_t>(20u, active_turn_interval_ms_);
    const std::uint64_t rtt_turns = (static_cast<std::uint64_t>(max_rtt) + iv / 2u) / iv + 1u;
    return std::clamp<std::uint64_t>(rtt_turns, std::max<std::uint64_t>(1u, tuning_.command_delay_turns),
                                     6u);
}

std::uint64_t MpSession::next_monotonic_schedule_turn() {
    const std::uint64_t raw = current_turn_ + effective_command_delay();
    const std::uint64_t target = std::max(raw, last_scheduled_turn_);
    last_scheduled_turn_ = target;
    return target;
}

std::uint32_t MpSession::player_id_for_seat(std::uint8_t seat) const {
    if (seat < seats_.size() && seats_[seat].player_id != 0u) {
        return seats_[seat].player_id;
    }
    return static_cast<std::uint32_t>(seat + 1u);
}

std::uint32_t MpSession::max_committed_cseq_for_seat(std::uint8_t seat) const {
    if (seat >= seats_.size() || seat >= executed_receipts_.size()) {
        return 0u;
    }
    const auto peer_id = seats_[seat].peer_id;
    const auto& receipt = executed_receipts_[seat];
    std::uint32_t max_cseq = receipt.peer_id == peer_id ? receipt.seq : 0u;
    for (const auto& [t, tb] : turn_history_) {
        for (std::size_t i = 0; i < tb.entry_client_peer_ids.size(); ++i) {
            if (tb.entry_client_peer_ids[i] == peer_id) {
                max_cseq = std::max(max_cseq, tb.entry_client_seqs[i]);
            }
        }
    }
    return max_cseq;
}

void MpSession::record_command_receipts(const AuthoritativeTurn& turn) {
    for (std::size_t i = 0; i < turn.entry_client_peer_ids.size(); ++i) {
        const auto pid = turn.entry_client_peer_ids[i];
        if (pid == 0u) {
            continue;
        }
        for (const auto& seat : seats_) {
            if (seat.peer_id == pid) {
                if (seat.seat_index < executed_receipts_.size()) {
                    auto& receipt = executed_receipts_[seat.seat_index];
                    const auto seq = turn.entry_client_seqs[i];
                    if (receipt.peer_id != pid || seq > receipt.seq) {
                        receipt = {pid, seq};
                    }
                }
                break;
            }
        }
    }
}

void MpSession::resend_local_commands() {
    if (awaiting_command_progress_) {
        return;
    }
    for (const auto& [cseq, body] : unacked_local_cmds_) {
        if (auto enc = sim::encode_record(body); enc.ok()) {
            WireWriter cw;
            cw.u32(cseq);
            cw.bytes(enc.value());
            enqueue_ch0(peers_.at(1), MsgType::ClientCommand, cw.take());
        }
    }
}

void MpSession::trim_local_hashes() {
    constexpr std::size_t kMaxLocalHashes = 512u;
    constexpr std::uint64_t kRecentProtectTurns = 64u;
    if (local_hashes_.size() <= kMaxLocalHashes) {
        return;
    }
    const std::uint64_t newest = local_hashes_.rbegin()->first;
    const std::uint64_t recent_cutoff =
        newest > kRecentProtectTurns ? (newest - kRecentProtectTurns) : 0u;
    auto is_pinned = [&](std::uint64_t turn) {
        if (turn >= recent_cutoff) {
            return true;
        }
        for (const auto& [pid, p] : peers_) {
            if (!p.dropped && ((p.catching_up && p.jip_snapshot_turn == turn) ||
                               (p.needs_resync && p.resync_target_turn == turn))) {
                return true;
            }
        }
        return false;
    };
    // Pass 1: evict old non-cadence (per-turn JIP) hashes first while preserving recent turns
    // so live JIP JoinHashVerify past turn 5,120 never loses its freshly recorded host hash.
    for (auto it = local_hashes_.begin();
         it != local_hashes_.end() && local_hashes_.size() > kMaxLocalHashes;) {
        const bool is_cadence =
            tuning_.hash_every_turns > 0 && (it->first % tuning_.hash_every_turns) == 0;
        if (is_pinned(it->first) || is_cadence) {
            ++it;
        } else {
            it = local_hashes_.erase(it);
        }
    }
    // Pass 2: if still above cap, evict oldest unpinned entries (including stale cadence entries).
    for (auto it = local_hashes_.begin();
         it != local_hashes_.end() && local_hashes_.size() > kMaxLocalHashes;) {
        if (is_pinned(it->first)) {
            ++it;
        } else {
            it = local_hashes_.erase(it);
        }
    }
}

void MpSession::start_stun_probe(std::string_view stun_server) {
    if (!transport_ || !transport_->is_open() || stun_resolve_future_.valid()) {
        return;
    }
    // Resolve STUN hostname off-thread so slow/offline DNS never blocks the UI thread.
    stun_resolve_future_ = std::async(
        std::launch::async,
        [srv = std::string(stun_server)]() -> std::optional<Endpoint> {
            return Endpoint::parse(srv, 19302);
        });
}

std::uint64_t MpSession::host_silence_ms() const {
    if (is_host_ || phase_ == SessionPhase::Idle || phase_ == SessionPhase::Disconnected) {
        return 0;
    }
    auto it = peers_.find(1);
    if (it == peers_.end() || it->second.last_rx_ms == 0 || last_now_ms_ < it->second.last_rx_ms) {
        return 0;
    }
    return last_now_ms_ - it->second.last_rx_ms;
}

void MpSession::send_raw(const Endpoint& to, Channel ch, MsgType type, std::uint32_t seq,
                         std::uint32_t ack, std::uint32_t ack_bits,
                         std::span<const std::uint8_t> payload, std::uint64_t token_override) {
    if (!transport_ || !transport_->is_open()) {
        return;
    }
    PacketHeader h;
    h.version = kProtocolVersion;
    h.epoch = epoch_;
    h.session_id = session_id_;
    h.peer_id = local_peer_id_;
    h.auth_token = token_override != 0 ? token_override : local_auth_token_;
    h.channel = ch;
    h.msg_type = type;
    h.payload_len = static_cast<std::uint16_t>(payload.size());
    h.seq = seq;
    h.ack = ack;
    h.ack_bits = ack_bits;
    const auto wire = encode_packet(h, payload);
    (void)transport_->send(to, wire);
}

void MpSession::enqueue_ch0(PeerState& peer, MsgType type, std::vector<std::uint8_t> payload) {
    if (payload.size() <= kMaxPacketPayload) {
        peer.ch0.enqueue(type, std::move(payload));
        return;
    }
    if (payload.size() > kMaxCh0ReassembledBytes) {
        return; // hard safety cap against abusive packets
    }
    const std::uint32_t frag_id = next_ch0_frag_id_++;
    const std::uint16_t count = static_cast<std::uint16_t>(
        (payload.size() + kCh0FragDataBytes - 1u) / kCh0FragDataBytes);
    for (std::uint16_t idx = 0; idx < count; ++idx) {
        const std::size_t off = static_cast<std::size_t>(idx) * kCh0FragDataBytes;
        const std::size_t len = std::min(kCh0FragDataBytes, payload.size() - off);
        WireWriter fw;
        fw.u32(frag_id);
        fw.u8(static_cast<std::uint8_t>(type));
        fw.u16(idx);
        fw.u16(count);
        fw.raw(std::span<const std::uint8_t>(payload.data() + off, len));
        peer.ch0.enqueue(MsgType::Ch0Fragment, fw.take());
    }
}

std::string MpSession::sanitize_name(std::string_view name) {
    std::string out;
    out.reserve(std::min<std::size_t>(name.size(), 24u));
    for (const char ch : name) {
        const unsigned char u = static_cast<unsigned char>(ch);
        if (u >= 0x20u && u <= 0x7Eu) {
            out.push_back(ch);
            if (out.size() >= 24u) {
                break;
            }
        }
    }
    while (!out.empty() && out.front() == ' ') {
        out.erase(out.begin());
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

std::string MpSession::deduplicate_name(std::string_view desired,
                                        std::optional<std::uint8_t> ignore_seat) const {
    std::string base = sanitize_name(desired);
    if (base.empty()) {
        base = "Governor";
    }
    auto in_use = [&](const std::string& candidate) -> bool {
        for (const auto& s : seats_) {
            if (ignore_seat && s.seat_index == *ignore_seat) {
                continue;
            }
            if ((s.kind == SeatKind::Human || s.kind == SeatKind::Ai) && s.name == candidate) {
                return true;
            }
        }
        return false;
    };
    if (!in_use(base)) {
        return base;
    }
    for (int n = 2; n <= 16; ++n) {
        const std::string suffix = " (" + std::to_string(n) + ")";
        std::string cand = base.substr(0, base.size() + suffix.size() > 24u
                                              ? (24u - suffix.size())
                                              : base.size()) +
                           suffix;
        if (!in_use(cand)) {
            return cand;
        }
    }
    return base;
}

void MpSession::pump_peer_snapshot_stream(PeerState& peer) {
    if (!peer.tx_snapshot || !peer.tx_snapshot->blob) {
        return;
    }
    auto& st = *peer.tx_snapshot;
    constexpr std::size_t kCh1LowWater = 192u;
    while (st.next_chunk < st.chunk_count && peer.ch1.pending_queue_size() < kCh1LowWater) {
        const std::size_t off = static_cast<std::size_t>(st.next_chunk) * kSnapshotChunkBytes;
        const std::size_t len = std::min(kSnapshotChunkBytes, st.blob->size() - off);
        WireWriter cw;
        cw.u32(st.id);
        cw.u32(st.next_chunk);
        cw.bytes(std::span<const std::uint8_t>(st.blob->data() + off, len));
        peer.ch1.enqueue(MsgType::SnapshotChunk, cw.take());
        ++st.next_chunk;
    }
    if (st.next_chunk >= st.chunk_count && !st.complete_queued) {
        WireWriter done;
        done.u32(st.id);
        done.u32(st.recovery_gen);
        peer.ch1.enqueue(MsgType::SnapshotComplete, done.take());
        st.complete_queued = true;
        peer.tx_snapshot.reset();
    }
}

std::uint64_t MpSession::effective_max_client_lag_turns() const {
    if (tuning_.max_client_lag_turns == 0u) {
        return 0u;
    }
    const std::uint64_t base_iv = std::max<std::uint64_t>(20u, tuning_.turn_interval_ms);
    const std::uint64_t cur_iv = std::max<std::uint64_t>(20u, active_turn_interval_ms_);
    if (cur_iv >= base_iv) {
        return tuning_.max_client_lag_turns;
    }
    return (tuning_.max_client_lag_turns * base_iv + cur_iv - 1u) / cur_iv;
}

void MpSession::flush_peer_ch0(PeerState& peer, std::uint64_t now_ms) {
    if (peer.endpoint.port == 0u) {
        return;
    }
    // Channel 0 reliable packets
    const auto tx0 = peer.ch0.poll_tx(now_ms, peer.rtt_ms);
    for (const auto& p : tx0) {
        send_raw(peer.endpoint, Channel::ControlTurns, p.type, p.seq, peer.ch0.rx_ack(),
                 peer.ch0.rx_ack_bits(), p.payload);
        peer.ch0.clear_ack_dirty();
    }
    if (peer.ch0.needs_ack_flush()) {
        // Piggyback client progress & advance EMA on Ch0 AckOnly (10-20 Hz instead of 1 Hz Pong).
        WireWriter tw;
        tw.u64(executed_turn_);
        tw.u16(local_advance_ema_0p1ms_);
        send_raw(peer.endpoint, Channel::ControlTurns, MsgType::AckOnly, 0, peer.ch0.rx_ack(),
                 peer.ch0.rx_ack_bits(), tw.data());
        peer.ch0.clear_ack_dirty();
    }
}

void MpSession::flush_peer_ch1(PeerState& peer, std::uint64_t now_ms) {
    if (peer.endpoint.port == 0u) {
        return;
    }
    pump_peer_snapshot_stream(peer);
    // Channel 1 reliable snapshot packets
    const auto tx1 = peer.ch1.poll_tx(now_ms, peer.rtt_ms);
    for (const auto& p : tx1) {
        send_raw(peer.endpoint, Channel::Snapshot, p.type, p.seq, peer.ch1.rx_ack(),
                 peer.ch1.rx_ack_bits(), p.payload);
        peer.ch1.clear_ack_dirty();
    }
    if (peer.ch1.needs_ack_flush()) {
        std::vector<std::uint8_t> sack_payload;
        if (peer.ch1.has_extended_sack()) {
            const auto words = peer.ch1.rx_extended_sack();
            WireWriter sw;
            for (const std::uint64_t w : words) {
                sw.u64(w);
            }
            sack_payload = sw.take();
        }
        send_raw(peer.endpoint, Channel::Snapshot, MsgType::AckOnly, 0, peer.ch1.rx_ack(),
                 peer.ch1.rx_ack_bits(), sack_payload);
        peer.ch1.clear_ack_dirty();
    }
}

void MpSession::tick(std::uint64_t now_ms) {
    last_now_ms_ = now_ms;
    if (phase_ == SessionPhase::Idle || phase_ == SessionPhase::Disconnected || !transport_) {
        return;
    }

    // 0. Dispatch non-blocking STUN probe once off-thread DNS resolution finishes
    if (stun_resolve_future_.valid() &&
        stun_resolve_future_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        std::optional<Endpoint> ep;
        try {
            ep = stun_resolve_future_.get();
        } catch (...) {
        }
        if (ep && transport_->is_open()) {
            std::array<std::uint8_t, 12> txid{};
            const std::uint64_t r1 = random_token64();
            const std::uint64_t r2 = random_token64();
            for (std::size_t i = 0; i < 8; ++i) {
                txid[i] = static_cast<std::uint8_t>((r1 >> (i * 8)) & 0xFFu);
            }
            for (std::size_t i = 0; i < 4; ++i) {
                txid[8 + i] = static_cast<std::uint8_t>((r2 >> (i * 8)) & 0xFFu);
            }
            stun_txid_ = txid;
            const auto req = UdpTransport::build_stun_binding_request(txid);
            (void)transport_->send(*ep, req);
        }
    }

    // 1. Drain all incoming UDP datagrams (also intercepts RFC 5389 STUN Binding Responses)
    Endpoint from;
    std::vector<std::uint8_t> raw;
    while (transport_->recv(from, raw)) {
        if (stun_txid_.has_value()) {
            if (auto pub = UdpTransport::parse_stun_binding_response(raw, *stun_txid_)) {
                public_endpoint_ = *pub;
                stun_txid_.reset();
                continue;
            }
        }
        auto parsed = decode_packet(raw);
        if (!parsed) {
            continue;
        }
        handle_packet(from, parsed.value(), now_ms);
    }

    // 2. Connecting client retries JoinRequest until accepted/rejected (or 10s timeout)
    if (!is_host_ && phase_ == SessionPhase::Connecting) {
        if (connect_start_ms_ == 0) {
            connect_start_ms_ = now_ms;
        } else if (now_ms >= connect_start_ms_ + kConnectTimeoutMs) {
            last_error_ = "Connection timed out (no response from host)";
            phase_ = SessionPhase::Disconnected;
            return;
        }
        if (last_join_req_ms_ == 0 || now_ms >= last_join_req_ms_ + 500) {
            last_join_req_ms_ = now_ms;
            WireWriter w;
            w.str(local_name_);
            write_content_id(w, content_id_);
            w.u64(rejoin_token_ != 0u ? rejoin_token_ : local_auth_token_);
            send_raw(host_endpoint_, Channel::Telemetry, MsgType::JoinRequest, 0, 0, 0, w.data());
        }
        return;
    }

    // 3. Ping / KeepAlive every ping_interval_ms
    for (auto& [pid, peer] : peers_) {
        if (peer.dropped || peer.endpoint.port == 0u) {
            continue;
        }
        if (peer.last_ping_sent_ms == 0 ||
            now_ms >= peer.last_ping_sent_ms + tuning_.ping_interval_ms) {
            peer.last_ping_sent_ms = now_ms;
            WireWriter w;
            w.u64(now_ms);
            w.u32(local_peer_id_);
            send_raw(peer.endpoint, Channel::Telemetry, MsgType::Ping, 0, 0, 0, w.data());
        }
    }

    // 4. Host turn clock, client timeout detection, LAN advertiser
    if (is_host_) {
        if (advertiser_) {
            host_update_lan_listing();
            advertiser_->poll(now_ms);
        }
        if (phase_ == SessionPhase::Playing) {
            if (start_barrier_pending_) {
                host_check_start_barrier(now_ms);
                last_turn_emit_ms_ = now_ms;
            } else if (migration_barrier_until_ms_ != 0u) {
                bool all_acked = true;
                for (const auto& [pid, peer] : peers_) {
                    if (!peer.dropped && peer.awaiting_host_sync_ack) {
                        all_acked = false;
                        break;
                    }
                }
                if (all_acked || now_ms >= migration_barrier_until_ms_) {
                    migration_barrier_until_ms_ = 0u;
                    last_turn_emit_ms_ = now_ms;
                }
            }
            if (start_barrier_pending_ || migration_barrier_until_ms_ != 0u ||
                last_turn_emit_ms_ == 0 || paused_) {
                last_turn_emit_ms_ = now_ms;
                if (paused_) {
                    for (auto& [pid, peer] : peers_) {
                        peer.lag_since_ms = 0;
                    }
                }
            } else {
                // Bounded backpressure (N6): track lag for ALL active peers (including peers stuck
                // at turn 0), never clear lag_since_ms until truly caught up, and cap table-wide
                // stall to max_table_stall_ms so one slow client never freezes healthy players for
                // the entire client_grace_ms window.
                bool table_should_pause = false;
                const std::uint64_t max_lag = effective_max_client_lag_turns();
                for (auto& [pid, peer] : peers_) {
                    const bool is_behind =
                        max_lag > 0 && !peer.dropped && !peer.catching_up &&
                        !peer.needs_resync &&
                        current_turn_ > peer.last_executed_turn + max_lag;
                    if (is_behind) {
                        if (peer.lag_since_ms == 0) {
                            peer.lag_since_ms = now_ms;
                        }
                        if (tuning_.max_table_stall_ms > 0 &&
                            now_ms < peer.lag_since_ms + tuning_.max_table_stall_ms) {
                            table_should_pause = true;
                        }
                    } else {
                        peer.lag_since_ms = 0;
                    }
                }
                if (table_should_pause) {
                    last_turn_emit_ms_ = now_ms;
                } else {
                    std::uint64_t turn_iv = std::max<std::uint64_t>(20u, tuning_.turn_interval_ms);
                    if (tuning_.fast_lan_turns_at_4x && turn_iv == 100u && speed_percent_ >= 400u) {
                        std::uint32_t worst_rtt = 0u;
                        for (const auto& [pid, peer] : peers_) {
                            if (!peer.dropped && !peer.catching_up) {
                                worst_rtt = std::max(worst_rtt, peer.rtt_ms);
                            }
                        }
                        const bool currently_fast = (active_turn_interval_ms_ == 50u);
                        const bool cooldown_ok =
                            (last_turn_iv_switch_ms_ == 0u || now_ms >= last_turn_iv_switch_ms_ + 3000u);
                        if (currently_fast) {
                            if (worst_rtt < 75u || !cooldown_ok) {
                                turn_iv = 50u;
                            }
                        } else if (worst_rtt < 45u && cooldown_ok) {
                            turn_iv = 50u;
                        }
                    }
                    if (active_turn_interval_ms_ != static_cast<std::uint32_t>(turn_iv)) {
                        const std::uint32_t old_iv = std::max<std::uint32_t>(20u, active_turn_interval_ms_);
                        active_turn_interval_ms_ = static_cast<std::uint32_t>(turn_iv);
                        last_turn_iv_switch_ms_ = now_ms;
                        if (governed_step_ms_ > 0u) {
                            const std::uint32_t scaled =
                                ((governed_step_ms_ * active_turn_interval_ms_) / old_iv / 20u) * 20u;
                            governed_step_ms_ = std::max<std::uint32_t>(20u, scaled);
                        }
                    }
                    std::uint32_t emitted = 0;
                    const std::uint32_t cap = std::max<std::uint32_t>(1u, tuning_.max_turns_per_tick);
                    while (now_ms >= last_turn_emit_ms_ + turn_iv && emitted < cap) {
                        last_turn_emit_ms_ += turn_iv;
                        host_emit_turn(now_ms);
                        ++emitted;
                    }
                    if (emitted >= cap && now_ms >= last_turn_emit_ms_ + turn_iv) {
                        // Drop excess wall-clock debt after a long host alt-tab/sleep instead of
                        // flooding 50 turns at once.
                        last_turn_emit_ms_ = now_ms;
                    }
                }
            }
            // Retry HostPromote for peers that have not yet sent HostSyncAck after host migration
            for (auto& [pid, peer] : peers_) {
                if (!peer.dropped && peer.awaiting_host_sync_ack &&
                    now_ms >= peer.last_promote_ms + 250) {
                    peer.last_promote_ms = now_ms;
                    WireWriter promo;
                    promo.u8(local_seat_);
                    promo.u64(migration_base_turn_);
                    promo.u64(last_confirmed_turn_);
                    promo.u32(speed_percent_);
                    promo.u8(paused_ ? 1u : 0u);
                    send_raw(peer.endpoint, Channel::Telemetry, MsgType::HostPromote, 0, 0, 0,
                             promo.data(), session_secret_);
                }
            }
            // Bounded recovery deadline on host (N3): retry or fail stalled snapshot recoveries
            // without killing healthy Huge-map transfers actively making forward ch1 ACK progress.
            if (tuning_.recovery_timeout_ms > 0) {
                for (auto& [pid, peer] : peers_) {
                    if (!peer.dropped && (peer.catching_up || peer.needs_resync) &&
                        peer.recovery_started_ms > 0) {
                        const std::uint64_t ref_ms =
                            std::max(peer.recovery_started_ms, peer.last_recovery_progress_ms);
                        if (now_ms > ref_ms + tuning_.recovery_timeout_ms) {
                            host_retry_or_drop_recovery(peer, "snapshot recovery timed out", now_ms);
                        }
                    }
                }
            }
            host_pump_snapshot_queue(now_ms);
            host_check_client_timeouts(now_ms);
        }
    } else if (phase_ == SessionPhase::Playing || phase_ == SessionPhase::CatchingUp ||
               phase_ == SessionPhase::Resyncing) {
        client_check_host_timeout(now_ms);
        // Bounded recovery deadline on client (N3)
        if ((phase_ == SessionPhase::CatchingUp || phase_ == SessionPhase::Resyncing) &&
            recovery_started_ms_ > 0 && tuning_.recovery_timeout_ms > 0) {
            const std::uint64_t total_budget =
                tuning_.recovery_timeout_ms *
                static_cast<std::uint64_t>(std::max<std::uint8_t>(1u, tuning_.max_recovery_retries) + 1u);
            const std::uint64_t ref_ms = std::max(recovery_started_ms_, last_rx_snapshot_progress_ms_);
            if (now_ms > ref_ms + total_budget) {
                rx_snapshot_.reset();
                pending_snapshot_.reset();
                last_error_ = "Snapshot recovery timed out";
                phase_ = SessionPhase::Disconnected;
                return;
            }
        }
        // Repair missing turn suffix after a snapshot has been committed (N3): never request
        // turn 1..N while the baseline JIP/resync snapshot is still in flight or uncommitted.
        if (!rx_snapshot_ && !pending_snapshot_ && ready_turns_.empty() &&
            next_ready_turn_ <= current_turn_ && rx_future_turns_.count(next_ready_turn_) == 0u &&
            (phase_ == SessionPhase::Playing ||
             (phase_ == SessionPhase::CatchingUp && executed_turn_ > 0u))) {
            if (last_turn_resend_from_ != next_ready_turn_ ||
                now_ms >= last_turn_resend_req_ms_ + 1000u) {
                if (auto hit = peers_.find(1); hit != peers_.end()) {
                    last_turn_resend_req_ms_ = now_ms;
                    last_turn_resend_from_ = next_ready_turn_;
                    WireWriter req;
                    req.u64(next_ready_turn_);
                    req.u64(current_turn_);
                    enqueue_ch0(hit->second, MsgType::TurnResendReq, req.take());
                }
            }
        }
    }

    // 5. Flush Ch0 (control/turns) for all peers first so bulk snapshot bursts never starve turns.
    for (auto& [pid, peer] : peers_) {
        if (!peer.dropped) {
            flush_peer_ch0(peer, now_ms);
        }
    }
    // Pace Ch1 across concurrent snapshot transfers with a host-wide per-tick cap (~64 pkts/tick).
    std::size_t active_ch1 = 0u;
    if (is_host_) {
        for (const auto& [pid, peer] : peers_) {
            if (!peer.dropped && (peer.tx_snapshot.has_value() ||
                                  peer.ch1.pending_queue_size() > 0u ||
                                  peer.ch1.unacked_count() > 0u)) {
                ++active_ch1;
            }
        }
    }
    const std::size_t ch1_burst =
        (is_host_ && active_ch1 > 1u) ? std::max<std::size_t>(4u, 64u / active_ch1) : 32u;
    for (auto& [pid, peer] : peers_) {
        if (!peer.dropped) {
            peer.ch1.set_max_burst(ch1_burst);
            flush_peer_ch1(peer, now_ms);
        }
    }
}

void MpSession::handle_packet(const Endpoint& from, const Packet& pkt, std::uint64_t now_ms) {
    const auto& h = pkt.header;

    // Handle JoinRequest on Host (unreliable entry before peer exists)
    if (is_host_ && h.msg_type == MsgType::JoinRequest) {
        WireReader r(pkt.payload);
        const std::string name = r.str(48);
        const ContentIdentity remote_id = read_content_id(r);
        if (!r.ok()) {
            return;
        }
        const std::uint64_t req_rejoin_token = (r.remaining() >= 8u) ? r.u64() : 0u;
        if (!r.ok()) {
            return;
        }
        // A restarted client may reuse its UDP endpoint before the old peer times out.
        // Validate its revision even when this looks like a retry of an accepted request.
        if (remote_id != content_id_) {
            WireWriter w;
            w.str("Content mismatch: " + content_id_.describe_mismatch(remote_id));
            send_raw(from, Channel::Telemetry, MsgType::JoinReject, 0, 0, 0, w.data());
            return;
        }
        // Check duplicate JoinRequest from already-connected endpoint
        for (auto& [pid, existing] : peers_) {
            if (existing.endpoint == from && !existing.dropped) {
                WireWriter w;
                w.u32(session_id_);
                w.u32(existing.peer_id);
                w.u8(existing.seat);
                w.u8(phase_ == SessionPhase::Playing ? 1u : 0u);
                w.u64(current_turn_);
                w.u64(existing.auth_token);
                w.u64(session_secret_);
                send_raw(from, Channel::Telemetry, MsgType::JoinAccept, 0, 0, 0, w.data());
                return;
            }
        }
        if (phase_ == SessionPhase::Playing && !config_.allow_jip) {
            WireWriter w;
            w.str("Game already in progress (join-in-progress disabled)");
            send_raw(from, Channel::Telemetry, MsgType::JoinReject, 0, 0, 0, w.data());
            return;
        }

        // Find a seat: rejoining dropped seat (prefer auth token, else same-IP name fallback),
        // or Open seat, or AI/disconnected seat during JIP.
        std::optional<std::uint8_t> chosen_seat;
        bool is_rejoin = false;
        if (req_rejoin_token != 0u) {
            for (const auto& s : seats_) {
                if (s.kind == SeatKind::Human && !s.connected) {
                    const auto tok_it = seat_rejoin_tokens_.find(s.seat_index);
                    if (tok_it != seat_rejoin_tokens_.end() && tok_it->second == req_rejoin_token) {
                        chosen_seat = s.seat_index;
                        is_rejoin = true;
                        break;
                    }
                }
            }
        }
        if (!chosen_seat && req_rejoin_token == 0u) {
            for (const auto& s : seats_) {
                if (s.kind == SeatKind::Human && !s.connected && s.name == name) {
                    const auto tok_it = seat_rejoin_tokens_.find(s.seat_index);
                    const auto ep_it = seat_endpoints_.find(s.seat_index);
                    const bool no_token = tok_it == seat_rejoin_tokens_.end() || tok_it->second == 0u;
                    const bool same_ip = ep_it != seat_endpoints_.end() && ep_it->second.ip == from.ip;
                    if (no_token || same_ip) {
                        chosen_seat = s.seat_index;
                        is_rejoin = true;
                        break;
                    }
                }
            }
        }
        if (!chosen_seat) {
            for (const auto& s : seats_) {
                if (s.kind == SeatKind::Open) {
                    chosen_seat = s.seat_index;
                    break;
                }
            }
        }
        if (!chosen_seat && phase_ == SessionPhase::Playing) {
            for (const auto& s : seats_) {
                if (s.kind == SeatKind::Ai) {
                    chosen_seat = s.seat_index;
                    break;
                }
            }
        }
        if (!chosen_seat && phase_ == SessionPhase::Playing) {
            for (const auto& s : seats_) {
                if (s.kind == SeatKind::Human && !s.connected) {
                    const auto tok_it = seat_rejoin_tokens_.find(s.seat_index);
                    const auto ep_it = seat_endpoints_.find(s.seat_index);
                    const bool no_token = tok_it == seat_rejoin_tokens_.end() || tok_it->second == 0u;
                    const bool same_ip = ep_it != seat_endpoints_.end() && ep_it->second.ip == from.ip;
                    if (no_token || same_ip) {
                        chosen_seat = s.seat_index;
                        break;
                    }
                }
            }
        }
        if (!chosen_seat) {
            WireWriter w;
            w.str("Lobby is full");
            send_raw(from, Channel::Telemetry, MsgType::JoinReject, 0, 0, 0, w.data());
            return;
        }

        const std::string clean_name = sanitize_name(name);
        const std::string final_name =
            is_rejoin ? seats_[*chosen_seat].name
                      : deduplicate_name(
                            clean_name.empty() ? ("Player " + std::to_string(*chosen_seat + 1))
                                               : clean_name,
                            *chosen_seat);

        const std::uint32_t pid = next_peer_id_++;
        PeerState peer;
        peer.peer_id = pid;
        peer.auth_token = random_token64();
        peer.seat = *chosen_seat;
        peer.endpoint = from;
        peer.name = final_name;
        peer.last_rx_ms = now_ms;
        peer.last_hash_verified_ms = now_ms;
        peer.playing_since_ms = now_ms;
        peer.catching_up = (phase_ == SessionPhase::Playing);
        if (peer.catching_up) {
            peer.recovery_gen = 1u;
            peer.recovery_started_ms = now_ms;
            peer.recovery_retries = 0u;
            peer.activation_scheduled = false;
        }
        configure_peer_channels(peer);

        auto& seat = seats_[*chosen_seat];
        seat.kind = SeatKind::Human;
        seat.peer_id = pid;
        seat.name = peer.name;
        seat.colour = next_free_colour(seats_, seat.colour, seat.seat_index);
        seat.connected = true;
        seat.ready = (phase_ == SessionPhase::Playing);
        seat.synced = (phase_ != SessionPhase::Playing);
        if (phase_ != SessionPhase::Playing) {
            seat.ai_takeover = false;
        }
        seat_endpoints_[*chosen_seat] = from;
        seat_rejoin_tokens_[*chosen_seat] = peer.auth_token;

        auto [it, inserted] = peers_.emplace(pid, std::move(peer));
        (void)inserted;

        WireWriter accept;
        accept.u32(session_id_);
        accept.u32(pid);
        accept.u8(*chosen_seat);
        accept.u8(phase_ == SessionPhase::Playing ? 1u : 0u);
        accept.u64(current_turn_);
        accept.u64(it->second.auth_token);
        accept.u64(session_secret_);
        send_raw(from, Channel::Telemetry, MsgType::JoinAccept, 0, 0, 0, accept.data());

        host_broadcast_lobby();
        push_system_chat(now_ms, it->second.name + " joined (seat " +
                                     std::to_string(*chosen_seat + 1) + ")");

        if (phase_ == SessionPhase::Playing) {
            host_begin_snapshot_transfer(it->second, /*is_jip=*/true, now_ms);
        }
        return;
    }

    // Handle JoinAccept / JoinReject on Connecting Client
    if (!is_host_ && phase_ == SessionPhase::Connecting) {
        if (h.msg_type == MsgType::JoinReject) {
            WireReader r(pkt.payload);
            last_error_ = r.str(256);
            phase_ = SessionPhase::Disconnected;
            return;
        }
        if (h.msg_type == MsgType::JoinAccept) {
            WireReader r(pkt.payload);
            const std::uint32_t sid = r.u32();
            const std::uint32_t pid = r.u32();
            const std::uint8_t assigned_seat = r.u8();
            const bool in_progress = r.u8() != 0;
            const std::uint64_t host_turn = r.u64();
            const std::uint64_t auth_tok = r.u64();
            const std::uint64_t secret = r.u64();
            if (!r.ok() || assigned_seat >= kMaxLobbySeats) {
                return;
            }
            session_id_ = sid;
            local_peer_id_ = pid;
            local_seat_ = assigned_seat;
            local_auth_token_ = auth_tok;
            rejoin_token_ = auth_tok;
            session_secret_ = secret;
            epoch_ = h.epoch;
            if (auto it = peers_.find(1); it != peers_.end()) {
                it->second.last_rx_ms = now_ms;
                it->second.auth_token = h.auth_token;
            }
            if (in_progress) {
                phase_ = SessionPhase::CatchingUp;
                current_turn_ = host_turn;
                local_recovery_gen_ = std::max<std::uint32_t>(local_recovery_gen_, 1u);
                recovery_started_ms_ = now_ms;
                push_system_chat(now_ms, "Joining game in progress (syncing snapshot)...");
            } else {
                phase_ = SessionPhase::Lobby;
                push_system_chat(now_ms, "Connected to lobby (seat " +
                                             std::to_string(local_seat_ + 1) + ")");
            }
            // Replay any Ch0/Ch1 packets that arrived ahead of unreliable JoinAccept.
            auto early = std::move(early_connect_pkts_);
            early_connect_pkts_.clear();
            for (const auto& [efrom, epkt] : early) {
                handle_packet(efrom, epkt, now_ms);
            }
            return;
        }
        // Buffer early reliable packets from host until JoinAccept arrives.
        if (from == host_endpoint_ &&
            (h.channel == Channel::ControlTurns || h.channel == Channel::Snapshot) &&
            early_connect_pkts_.size() < 16u) {
            early_connect_pkts_.emplace_back(from, pkt);
        }
        return;
    }

    // Handle HostPromote on any client (authenticated by session_secret_ to block spoofing)
    if (h.msg_type == MsgType::HostPromote && h.session_id == session_id_ && h.epoch >= epoch_ &&
        (session_secret_ == 0 || h.auth_token == session_secret_)) {
        WireReader r(pkt.payload);
        const std::uint8_t new_host_seat = r.u8();
        const std::uint64_t host_turn = r.u64();
        std::uint64_t host_verified = 0;
        std::uint32_t host_speed = speed_percent_;
        bool host_paused = paused_;
        if (r.remaining() >= 13u) {
            host_verified = r.u64();
            host_speed = r.u32();
            host_paused = r.u8() != 0;
        }
        (void)host_verified;
        if (!r.ok()) {
            return;
        }
        const bool same_epoch = (h.epoch == epoch_);
        if (same_epoch) {
            if (is_host_) {
                if (new_host_seat >= local_seat_) {
                    return; // We hold the lower authoritative seat at this epoch.
                }
                // Same-epoch dual-host tie-breaker: higher seat steps down cleanly.
            } else if (host_seat_ == new_host_seat) {
                auto hit = peers_.find(1);
                if (hit != peers_.end() && hit->second.endpoint.port != 0u) {
                    host_endpoint_ = from;
                    hit->second.endpoint = from;
                    speed_percent_ = host_speed;
                    paused_ = host_paused;
                    hit->second.last_rx_ms = now_ms;
                    send_host_sync_ack();
                    return;
                }
                // Waiting client had no endpoint for new host yet -> bind it below.
            } else if (new_host_seat >= host_seat_) {
                return;
            }
        }
        epoch_ = h.epoch;
        is_host_ = false;
        host_seat_ = new_host_seat;
        host_endpoint_ = from;
        speed_percent_ = host_speed;
        paused_ = host_paused;
        if (!same_epoch) {
            ++host_migrations_;
        }
        reset_client_recovery_epoch(now_ms);
        peers_.clear();
        PeerState hp;
        hp.peer_id = 1;
        hp.seat = new_host_seat;
        hp.endpoint = from;
        hp.last_rx_ms = now_ms;
        configure_peer_channels(hp);
        peers_.emplace(1, std::move(hp));

        // N4: if we had already received a higher turn from the dead old host than the new host
        // ever committed, our suffix may diverge — enter Resyncing so the new host's snapshot
        // re-establishes one common history instead of silently dropping replacement turns.
        if (host_turn < current_turn_) {
            if (phase_ != SessionPhase::CatchingUp) {
                phase_ = SessionPhase::Resyncing;
            }
            recovery_started_ms_ = now_ms;
            ready_turns_.clear();
            rx_future_turns_.clear();
            turn_history_.erase(turn_history_.lower_bound(host_turn + 1u), turn_history_.end());
            current_turn_ = host_turn;
        }

        send_host_sync_ack();
        // Resend any unacked local commands to the new host (fragmented via enqueue_ch0 if >1200B!)
        resend_local_commands();
        push_system_chat(now_ms, "Host migrated to seat " + std::to_string(new_host_seat + 1) +
                                     " (turn " + std::to_string(host_turn) + ")");
        return;
    }

    // Filter by session_id & epoch
    if (session_id_ != 0 && h.session_id != session_id_) {
        return;
    }
    if (h.epoch != epoch_) {
        return; // Only HostPromote above may advance the authority epoch.
    }

    // Helper to authenticate a HostSyncAck payload via session_secret_ during host migration.
    auto parse_authenticated_sync_ack = [&](std::uint32_t& out_pid, std::uint8_t& out_seat) -> bool {
        if (h.msg_type != MsgType::HostSyncAck) {
            return false;
        }
        if (session_secret_ != 0 && h.auth_token == 0) {
            return false;
        }
        WireReader r(pkt.payload);
        out_pid = r.u32();
        out_seat = r.u8();
        (void)r.u64(); // executed_turn
        (void)r.u64(); // current_turn
        (void)r.u32(); // last_cseq
        const std::uint64_t secret = r.u64();
        return r.ok() && (session_secret_ == 0 || secret == session_secret_);
    };

    // Locate peer: on host, prefer authenticated peer_id (survives NAT port rebinding!)
    PeerState* peer = nullptr;
    if (is_host_) {
        if (h.peer_id != 0) {
            if (auto it = peers_.find(h.peer_id); it != peers_.end()) {
                if (it->second.dropped) {
                    return; // dead peer must rejoin via JoinRequest + JIP snapshot
                }
                if (it->second.auth_token != 0) {
                    if (h.auth_token == it->second.auth_token ||
                        (session_secret_ != 0 && h.auth_token == session_secret_)) {
                        peer = &it->second;
                    } else {
                        return; // spoofed packet with mismatched auth token
                    }
                } else {
                    // Pre-created peer after host migration: only authenticated HostSyncAck may
                    // pin its auth_token and rebind its endpoint.
                    std::uint32_t ack_pid = 0;
                    std::uint8_t ack_seat = 0;
                    if (it->second.awaiting_host_sync_ack &&
                        parse_authenticated_sync_ack(ack_pid, ack_seat) &&
                        ack_pid == it->first && ack_seat == it->second.seat) {
                        it->second.auth_token = h.auth_token;
                        peer = &it->second;
                    } else {
                        return;
                    }
                }
                if (peer->endpoint != from) {
                    peer->endpoint = from;
                    seat_endpoints_[peer->seat] = from;
                }
            }
        }
        if (peer == nullptr) {
            for (auto& [pid, p] : peers_) {
                if (p.dropped) {
                    continue;
                }
                if (p.endpoint == from && p.auth_token != 0 &&
                    (h.auth_token == p.auth_token ||
                     (session_secret_ != 0 && h.auth_token == session_secret_))) {
                    peer = &p;
                    break;
                }
            }
        }
    } else {
        if (auto it = peers_.find(1); it != peers_.end()) {
            if (it->second.endpoint == from ||
                (session_secret_ != 0 && h.auth_token == session_secret_)) {
                peer = &it->second;
                if (peer->endpoint != from) {
                    peer->endpoint = from;
                    host_endpoint_ = from;
                }
            }
        }
    }
    if (peer == nullptr && is_host_ && h.msg_type == MsgType::HostSyncAck) {
        // Surviving peer connecting to us after we migrated to host (must prove session_secret_
        // and match a known human seat + peer_id).
        std::uint32_t pid = 0;
        std::uint8_t seat = 0;
        if (parse_authenticated_sync_ack(pid, seat) && pid != 0 && pid != local_peer_id_ &&
            seat < seats_.size() && seat != local_seat_ &&
            seats_[seat].kind == SeatKind::Human && seats_[seat].peer_id == pid &&
            peers_.find(pid) == peers_.end()) {
            PeerState np;
            np.peer_id = pid;
            np.auth_token = h.auth_token;
            np.seat = seat;
            np.endpoint = from;
            np.name = seats_[seat].name;
            np.last_rx_ms = now_ms;
            np.last_client_cmd_seq = max_committed_cseq_for_seat(seat);
            np.awaiting_host_sync_ack = true;
            configure_peer_channels(np);
            seats_[seat].connected = true;
            seat_endpoints_[seat] = from;
            auto [it, ok] = peers_.emplace(pid, std::move(np));
            (void)ok;
            peer = &it->second;
        }
    }
    if (peer == nullptr || peer->dropped) {
        return;
    }
    peer->last_rx_ms = now_ms;

    // Telemetry channel (unreliable)
    if (h.channel == Channel::Telemetry) {
        if (h.msg_type == MsgType::Ping) {
            WireReader r(pkt.payload);
            const std::uint64_t ts = r.u64();
            if (r.ok()) {
                WireWriter w;
                w.u64(ts);
                w.u64(executed_turn_);
                w.u16(local_advance_ema_0p1ms_);
                send_raw(from, Channel::Telemetry, MsgType::Pong, 0, 0, 0, w.data());
            }
        } else if (h.msg_type == MsgType::Pong) {
            WireReader r(pkt.payload);
            const std::uint64_t ts = r.u64();
            if (r.ok() && now_ms >= ts) {
                const std::uint32_t sample = static_cast<std::uint32_t>(now_ms - ts);
                peer->rtt_ms = (peer->rtt_ms * 3 + sample) / 4;
                if (peer->seat < seats_.size()) {
                    seats_[peer->seat].ping_ms = peer->rtt_ms;
                }
                if (r.remaining() >= 8) {
                    const std::uint64_t pexec = r.u64();
                    if (r.ok() && pexec > peer->last_executed_turn) {
                        peer->last_executed_turn = pexec;
                        if (peer->seat < seats_.size()) {
                            seats_[peer->seat].last_executed_turn = pexec;
                        }
                        if (current_turn_ <= peer->last_executed_turn + effective_max_client_lag_turns()) {
                            peer->lag_since_ms = 0;
                        }
                    }
                }
                if (r.remaining() >= 2) {
                    const std::uint16_t ema = r.u16();
                    if (r.ok()) {
                        peer->advance_ema_0p1ms = ema;
                    }
                }
            }
        } else if (h.msg_type == MsgType::HashReport && is_host_) {
            WireReader r(pkt.payload);
            const std::uint64_t turn = r.u64();
            const std::uint64_t hash = r.u64();
            const std::uint32_t gen = r.u32();
            // A client can run ahead of the host and then replay the same turns after
            // repair. A turn floor alone cannot distinguish the two timelines. Filter
            // before updating lag/freshness or displacing valid reports from the buffer.
            if (r.ok() && gen == peer->recovery_gen && !peer->awaiting_host_sync_ack &&
                !peer->catching_up && turn > peer->last_verified_turn && turn <= current_turn_) {
                if (turn > peer->last_executed_turn) {
                    peer->last_executed_turn = turn;
                    if (peer->seat < seats_.size()) {
                        seats_[peer->seat].last_executed_turn = turn;
                    }
                    if (current_turn_ <= peer->last_executed_turn + effective_max_client_lag_turns()) {
                        peer->lag_since_ms = 0;
                    }
                }
                peer->reported_hashes[turn] = hash;
                while (peer->reported_hashes.size() > 64) {
                    peer->reported_hashes.erase(peer->reported_hashes.begin());
                }
                host_check_desync(turn, now_ms);
            }
        } else if (h.msg_type == MsgType::LeaveNotice) {
            if (is_host_) {
                peer->dropped = true;
                peer->queued_snapshot = false;
                peer->tx_snapshot.reset();
                peer->awaiting_capture.reset();
                peer->awaiting_snapshot_ack.reset();
                peer->ch0.reset();
                peer->ch1.reset();
                peer->rx_ch0_frags.clear();
                peer->reported_hashes.clear();
                if (peer->seat < seats_.size()) {
                    seats_[peer->seat].connected = false;
                    if (phase_ == SessionPhase::Lobby) {
                        seats_[peer->seat].kind = SeatKind::Open;
                        seats_[peer->seat].name = "Open";
                        seats_[peer->seat].ready = false;
                        seats_[peer->seat].peer_id = 0;
                        seat_rejoin_tokens_.erase(peer->seat);
                    } else if (phase_ == SessionPhase::Playing) {
                        seats_[peer->seat].ai_takeover = true;
                        const std::uint64_t target = next_monotonic_schedule_turn();
                        scheduled_seat_events_[target].push_back(
                            SeatEvent{SeatEventKind::SetAiTakeover, peer->seat, peer->peer_id});
                    }
                }
                push_system_chat(now_ms, peer->name + " left the session");
                host_broadcast_lobby();
            } else {
                WireReader r(pkt.payload);
                (void)r.u32();
                (void)r.u8();
                const std::string reason = (r.remaining() > 0u) ? r.str(256) : std::string{};
                if (!reason.empty()) {
                    // Explicit host abort (e.g. start mismatch) -> exit cleanly with exact error.
                    last_error_ = reason;
                    phase_ = SessionPhase::Disconnected;
                } else if (phase_ == SessionPhase::Playing) {
                    // Host left gracefully -> trigger immediate host migration
                    begin_host_migration(now_ms);
                } else {
                    last_error_ = "Host closed the lobby";
                    phase_ = SessionPhase::Disconnected;
                }
            }
        }
        return;
    }

    // Channel 0 (Reliable Control & Turns)
    if (h.channel == Channel::ControlTurns) {
        peer->ch0.on_ack(h.ack, h.ack_bits);
        if (h.msg_type == MsgType::AckOnly) {
            if (is_host_ && pkt.payload.size() >= 10u) {
                WireReader tr(pkt.payload);
                const std::uint64_t pexec = tr.u64();
                const std::uint16_t ema = tr.u16();
                if (tr.ok()) {
                    if (pexec > peer->last_executed_turn) {
                        peer->last_executed_turn = pexec;
                        if (peer->seat < seats_.size()) {
                            seats_[peer->seat].last_executed_turn = pexec;
                        }
                        if (current_turn_ <=
                            peer->last_executed_turn + effective_max_client_lag_turns()) {
                            peer->lag_since_ms = 0;
                        }
                    }
                    if (ema > 0u) {
                        peer->advance_ema_0p1ms = ema;
                    }
                }
            }
            return;
        }
        if (h.seq == 0) {
            return;
        }
        auto delivered = peer->ch0.on_rx(h.seq, h.msg_type, pkt.payload);
        for (const auto& msg : delivered) {
            handle_ch0_message(peer, from, msg.type, msg.payload, now_ms);
        }
        return;
    }

    // Channel 1 (Reliable Snapshots)
    if (h.channel == Channel::Snapshot) {
        const std::size_t unacked_before = peer->ch1.unacked_count();
        if (h.msg_type == MsgType::AckOnly && pkt.payload.size() == 32u) {
            WireReader sr(pkt.payload);
            std::array<std::uint64_t, 4> words{};
            for (std::size_t i = 0; i < 4u; ++i) {
                words[i] = sr.u64();
            }
            if (sr.ok()) {
                peer->ch1.on_extended_sack(h.ack, words);
            } else {
                peer->ch1.on_ack(h.ack, h.ack_bits);
            }
            if (peer->ch1.unacked_count() < unacked_before) {
                peer->last_recovery_progress_ms = now_ms;
            }
            return;
        }
        peer->ch1.on_ack(h.ack, h.ack_bits);
        if (peer->ch1.unacked_count() < unacked_before) {
            peer->last_recovery_progress_ms = now_ms;
        }
        if (h.msg_type == MsgType::AckOnly || h.seq == 0) {
            return;
        }
        auto delivered = peer->ch1.on_rx(h.seq, h.msg_type, pkt.payload);
        for (const auto& msg : delivered) {
            handle_ch1_message(peer, msg.type, msg.payload);
        }
        return;
    }
}

void MpSession::handle_ch0_message(PeerState* peer, const Endpoint& /*from*/, MsgType type,
                                   std::span<const std::uint8_t> payload, std::uint64_t now_ms) {
    WireReader r(payload);
    switch (type) {
    case MsgType::Ch0Fragment: {
        if (peer == nullptr) {
            break;
        }
        const std::uint32_t frag_id = r.u32();
        const MsgType orig_type = static_cast<MsgType>(r.u8());
        const std::uint16_t idx = r.u16();
        const std::uint16_t count = r.u16();
        if (!r.ok() || count == 0 || count > kMaxCh0Fragments || idx >= count ||
            orig_type == MsgType::Ch0Fragment) {
            break;
        }
        const std::size_t rem = r.remaining();
        std::vector<std::uint8_t> part(
            payload.begin() + static_cast<std::ptrdiff_t>(payload.size() - rem), payload.end());
        auto& buf = peer->rx_ch0_frags[frag_id];
        if (buf.count == 0) {
            buf.orig_type = orig_type;
            buf.count = count;
        }
        if (buf.count == count && buf.orig_type == orig_type) {
            buf.parts[idx] = std::move(part);
            if (buf.parts.size() == count) {
                std::vector<std::uint8_t> full;
                for (std::uint16_t i = 0; i < count; ++i) {
                    const auto& p = buf.parts[i];
                    if (full.size() + p.size() > kMaxCh0ReassembledBytes) {
                        full.clear();
                        break;
                    }
                    full.insert(full.end(), p.begin(), p.end());
                }
                const MsgType dispatch_type = buf.orig_type;
                peer->rx_ch0_frags.erase(frag_id);
                if (!full.empty()) {
                    handle_ch0_message(peer, Endpoint{}, dispatch_type, full, now_ms);
                }
            }
        }
        while (peer->rx_ch0_frags.size() > 16u) {
            peer->rx_ch0_frags.erase(peer->rx_ch0_frags.begin());
        }
        break;
    }
    case MsgType::LobbySetName: {
        if (is_host_ && peer != nullptr && phase_ == SessionPhase::Lobby) {
            const std::string raw_name = r.str(48);
            if (r.ok() && peer->seat < seats_.size()) {
                const std::string final_name = deduplicate_name(raw_name, peer->seat);
                if (final_name != seats_[peer->seat].name) {
                    const std::string old_name = seats_[peer->seat].name;
                    seats_[peer->seat].name = final_name;
                    peer->name = final_name;
                    push_system_chat(now_ms, old_name + " is now known as " + final_name);
                    host_broadcast_lobby();
                }
            }
        }
        break;
    }
    case MsgType::LobbyState: {
        if (!is_host_ && decode_lobby_state(payload)) {
            if (local_seat_ < seats_.size() && !seats_[local_seat_].name.empty()) {
                local_name_ = seats_[local_seat_].name;
            }
        }
        break;
    }
    case MsgType::LobbySetReady: {
        if (is_host_ && peer != nullptr) {
            const bool ready = r.u8() != 0;
            const std::uint8_t colour = r.u8();
            if (r.ok() && peer->seat < seats_.size()) {
                seats_[peer->seat].ready = ready;
                const std::uint8_t wanted = colour % kNumLobbyColours;
                if (!colour_taken_by_occupied(seats_, wanted, peer->seat)) {
                    seats_[peer->seat].colour = wanted;
                }
                host_broadcast_lobby();
            }
        }
        break;
    }
    case MsgType::ChatMsg: {
        const std::uint8_t sender_seat = r.u8();
        const std::string sender_name = r.str(64);
        const std::string text = r.str(256);
        if (!r.ok()) {
            break;
        }
        ChatMessage cm{now_ms, sender_seat, sender_name, text};
        push_chat(cm);
        if (is_host_ && peer != nullptr) {
            // Relay to all other connected peers
            WireWriter w;
            w.u8(peer->seat);
            w.str(peer->name);
            w.str(text);
            host_broadcast_ch0(MsgType::ChatMsg, w.take(), /*exclude_peer=*/peer->peer_id);
        }
        break;
    }
    case MsgType::GameStart: {
        if (!is_host_) {
            (void)decode_lobby_state(payload);
            phase_ = SessionPhase::Playing;
            current_turn_ = 0;
            executed_turn_ = 0;
            next_ready_turn_ = 1;
            local_start_ready_ = false;
            start_barrier_pending_ = false;
            pending_activation_turn_.reset();
            if (cb_.on_game_start) {
                cb_.on_game_start(config_, seats_, local_seat_);
            }
        }
        break;
    }
    case MsgType::ClientCommand: {
        if (is_host_ && peer != nullptr && phase_ == SessionPhase::Playing) {
            const std::uint32_t cseq = r.u32();
            const auto rec = r.bytes(kMaxCh0ReassembledBytes);
            if (!r.ok() || cseq <= peer->last_client_cmd_seq) {
                break; // deduplicate retransmitted client command
            }
            if (rec.empty() || rec.size() > kMaxTurnBundleBytes - 256u) {
                break; // refuse empty or over-budget single command
            }
            peer->last_client_cmd_seq = cseq;
            auto decoded = sim::decode_record(rec);
            if (!decoded) {
                break;
            }
            // Only the host may change game rules, seat ownership or internal AI state.
            if (const auto* raw = std::get_if<sim::LegacyRawCmd>(&decoded.value())) {
                if (raw->type == sim::kWireSetAiTakeover || raw->type == sim::kWireAiState ||
                    raw->type == sim::kWireSetGolondrina) {
                    break;
                }
            }
            // Stamp authoritative issuer from authenticated peer seat (never trust client issuer)
            sim::TurnEntry entry;
            entry.command.issuer = sim::PlayerId{player_id_for_seat(peer->seat)};
            entry.command.body = std::move(decoded).value();
            entry.seq = next_turn_entry_seq_++;
            const std::uint64_t target = next_monotonic_schedule_turn();
            scheduled_cmds_[target].push_back(ScheduledCmd{std::move(entry), cseq, peer->peer_id});
        }
        break;
    }
    case MsgType::PauseControl: {
        if (!is_host_) {
            const bool p = r.u8() != 0;
            if (r.ok()) {
                paused_ = p;
                push_system_chat(now_ms, p ? "Game paused by host" : "Game resumed by host");
            }
        }
        break;
    }
    case MsgType::TurnBundle: {
        if (!is_host_) {
            auto tb = decode_turn_bundle(payload);
            if (!tb) {
                break;
            }
            const std::uint64_t t = tb->turn;
            if (t > current_turn_) {
                current_turn_ = t;
            }
            paused_ = tb->paused;
            const std::uint32_t iv = std::max<std::uint32_t>(20u, tb->turn_interval_ms);
            active_turn_interval_ms_ = iv;
            speed_percent_ = tb->target_speed_percent != 0u
                                 ? tb->target_speed_percent
                                 : speed_for_mp_step_ms(tb->step_ms, iv);
            effective_speed_percent_ = (tb->step_ms * 100u) / iv;
            // Record in client's rolling turn history for host migration and long snapshot suffix!
            turn_history_[t] = *tb;
            const std::size_t keep =
                (phase_ == SessionPhase::CatchingUp || phase_ == SessionPhase::Resyncing)
                    ? tuning_.max_jip_pin_turns
                    : tuning_.max_turn_history;
            while (turn_history_.size() > keep) {
                turn_history_.erase(turn_history_.begin());
            }
            // A reconnected seat can have the same issuer and sequence as its old occupant.
            for (std::size_t idx = 0; idx < tb->entry_client_peer_ids.size(); ++idx) {
                if (tb->entry_client_peer_ids[idx] == local_peer_id_) {
                    unacked_local_cmds_.erase(tb->entry_client_seqs[idx]);
                }
            }
            queue_turn_for_execution(std::move(*tb));
        }
        break;
    }
    case MsgType::TurnResendReq: {
        if (is_host_ && peer != nullptr && phase_ == SessionPhase::Playing) {
            const std::uint64_t from_turn = r.u64();
            const std::uint64_t to_turn = r.u64();
            if (!r.ok() || from_turn == 0u || to_turn < from_turn) {
                break;
            }
            // Ignore pre-snapshot turn requests while a baseline snapshot is still streaming or
            // for turns at/before the peer's active JIP snapshot turn.
            if (peer->tx_snapshot.has_value() ||
                (peer->catching_up && peer->jip_snapshot_turn > 0u &&
                 from_turn <= peer->jip_snapshot_turn)) {
                break;
            }
            if (turn_history_.count(from_turn) != 0u) {
                std::size_t resent = 0;
                for (auto it = turn_history_.lower_bound(from_turn);
                     it != turn_history_.end() && it->first <= to_turn && resent < 256u; ++it) {
                    enqueue_ch0(*peer, MsgType::TurnBundle, encode_turn_bundle(it->second));
                    ++resent;
                }
            } else {
                // Required turn suffix was evicted from history -> restart from a fresh baseline (N3).
                host_retry_or_drop_recovery(*peer, "turn history gap beyond retained window", now_ms);
            }
        }
        break;
    }
    case MsgType::DesyncNotice: {
        if (!is_host_) {
            const std::uint64_t turn = r.u64();
            const std::uint32_t rec_gen = (r.remaining() >= 4u) ? r.u32() : 0u;
            std::vector<std::pair<std::string, std::uint64_t>> host_subs;
            if (r.remaining() >= 1u) {
                const std::uint8_t n_sub = r.u8();
                const std::size_t clamped = std::min<std::size_t>(n_sub, 32u);
                host_subs.reserve(clamped);
                for (std::size_t i = 0; i < clamped && r.ok(); ++i) {
                    std::string sname = r.str(64);
                    const std::uint64_t shash = r.u64();
                    if (r.ok()) {
                        host_subs.emplace_back(std::move(sname), shash);
                    }
                }
            }
            if (r.ok()) {
                // Ignore late Ch0 DesyncNotice from an already-committed or superseded recovery (N3).
                if (rec_gen <= committed_recovery_gen_ || rec_gen < local_recovery_gen_) {
                    break;
                }
                std::string diag_suffix;
                if (!host_subs.empty() && cb_.capture_hash_tree) {
                    const sim::HashTree local_tree = cb_.capture_hash_tree();
                    std::ostringstream ds;
                    std::size_t n_diff = 0u;
                    for (const auto& [hname, hhash] : host_subs) {
                        bool found = false;
                        std::uint64_t lhash = 0u;
                        for (const auto& ch : local_tree.root.children) {
                            if (ch.name == hname) {
                                found = true;
                                lhash = ch.hash;
                                break;
                            }
                        }
                        if (!found || lhash != hhash) {
                            if (n_diff > 0u) {
                                ds << ", ";
                            }
                            char buf[96];
                            std::snprintf(buf, sizeof(buf), "%s(host=0x%016llx,local=0x%016llx)",
                                          hname.c_str(),
                                          static_cast<unsigned long long>(hhash),
                                          static_cast<unsigned long long>(lhash));
                            ds << buf;
                            ++n_diff;
                        }
                    }
                    last_desync_diagnostic_ =
                        "turn=" + std::to_string(turn) +
                        " local_turn=" + std::to_string(executed_turn_) + " " +
                        (n_diff > 0u ? ("diverged: " + ds.str()) : std::string("subsystems matched"));
                    std::fprintf(stderr, "open1503-mp: client desync bisect: %s\n",
                                 last_desync_diagnostic_.c_str());
                    if (n_diff > 0u) {
                        diag_suffix = " [" + ds.str() + "]";
                    }
                }
                if (rec_gen == local_recovery_gen_ && phase_ == SessionPhase::Resyncing) {
                    if (!diag_suffix.empty()) {
                        push_system_chat(now_ms, "Desync bisect at turn " + std::to_string(turn) +
                                                     diag_suffix);
                    }
                    break; // SnapshotStart already announced this recovery on Ch1.
                }
                local_recovery_gen_ = rec_gen;
                pending_activation_turn_.reset();
                recovery_started_ms_ = now_ms;
                phase_ = SessionPhase::Resyncing;
                ++resync_count_;
                push_system_chat(now_ms, "Desync detected at turn " + std::to_string(turn) +
                                             diag_suffix +
                                             " — downloading authoritative snapshot...");
            }
        }
        break;
    }
    case MsgType::JoinHashVerify: {
        if (is_host_ && peer != nullptr) {
            const std::uint64_t turn = r.u64();
            const std::uint64_t hash = r.u64();
            const std::uint32_t rec_gen = (r.remaining() >= 4u) ? r.u32() : 0u;
            if (!r.ok()) {
                break;
            }
            // One-shot activation guard (N3): ignore duplicates once activation is already scheduled.
            if (!peer->catching_up || peer->activation_scheduled) {
                break;
            }
            if (rec_gen != peer->recovery_gen || peer->awaiting_snapshot_ack ||
                peer->awaiting_capture) {
                break;
            }
            // Buffer verification even if host is still pacing substeps of `turn` (completed as
            // soon as host finishes `turn` in report_turn_executed).
            if (turn >= peer->pending_jip_verify_turn) {
                peer->pending_jip_verify_turn = turn;
                peer->pending_jip_verify_hash = hash;
                peer->pending_jip_verify_gen = rec_gen;
            }
            host_try_complete_jip_verify(*peer, now_ms);
        }
        break;
    }
    case MsgType::SeatActivation: {
        if (!is_host_) {
            const std::uint8_t seat = r.u8();
            const std::uint64_t act_turn = r.u64();
            const std::uint32_t rec_gen = (r.remaining() >= 4u) ? r.u32() : 0u;
            if (r.ok() && seat == local_seat_) {
                if (rec_gen != 0u && rec_gen < local_recovery_gen_) {
                    break;
                }
                committed_recovery_gen_ = std::max(committed_recovery_gen_, rec_gen);
                if (paused_ || executed_turn_ >= act_turn) {
                    phase_ = SessionPhase::Playing;
                    recovery_started_ms_ = 0;
    last_rx_snapshot_progress_ms_ = 0;
                    pending_activation_turn_.reset();
                } else {
                    pending_activation_turn_ = act_turn;
                }
                push_system_chat(now_ms, "Synced and active at turn " + std::to_string(act_turn));
            }
        }
        break;
    }
    case MsgType::SnapshotAck: {
        if (is_host_ && peer != nullptr) {
            const std::uint32_t snap_id = r.u32();
            const std::uint32_t rec_gen = r.u32();
            const std::uint64_t snap_turn = r.u64();
            const std::uint64_t snap_hash = r.u64();
            const bool accepted = r.u8() != 0;
            if (!r.ok() || rec_gen != peer->recovery_gen || peer->awaiting_snapshot_ack != snap_id ||
                (accepted && snap_turn != peer->jip_snapshot_turn)) {
                break;
            }
            peer->awaiting_snapshot_ack.reset();
            if (!accepted) {
                host_retry_or_drop_recovery(*peer, "client rejected snapshot", now_ms);
                break;
            }
            const auto lit = local_hashes_.find(snap_turn);
            if (lit != local_hashes_.end() && snap_hash != 0u && lit->second != snap_hash) {
                host_retry_or_drop_recovery(*peer, "snapshot ack hash mismatch", now_ms);
                break;
            }
            if (snap_turn > peer->last_executed_turn) {
                peer->last_executed_turn = snap_turn;
                if (peer->seat < seats_.size()) {
                    seats_[peer->seat].last_executed_turn = snap_turn;
                }
            }
            peer->last_hash_verified_ms = now_ms;
            peer->last_verified_turn = std::max(peer->last_verified_turn, snap_turn);
            last_confirmed_turn_ = std::max(last_confirmed_turn_, snap_turn);
            if (peer->seat < seats_.size()) {
                seats_[peer->seat].last_verified_turn = peer->last_verified_turn;
            }
            // Explicit paused/live resync completion confirmation (N3)
            if (!peer->catching_up && peer->needs_resync) {
                peer->needs_resync = false;
                peer->recovery_started_ms = 0;
                peer->recovery_retries = 0;
                if (peer->seat < seats_.size()) {
                    seats_[peer->seat].synced = true;
                }
                host_broadcast_lobby();
                // New-generation telemetry may beat the reliable acknowledgement.
                host_check_buffered_reports(*peer, now_ms);
            }
        }
        break;
    }
    case MsgType::StartReady: {
        if (is_host_ && peer != nullptr) {
            const std::uint64_t rules_d = r.u64();
            const std::uint64_t map_d = r.u64();
            const std::uint64_t t0_hash = r.u64();
            const bool ok = r.u8() != 0;
            const std::string err = r.str(256);
            if (!r.ok()) {
                break;
            }
            if (!ok) {
                last_error_ = "Start failed on " + peer->name + ": " + err;
                push_system_chat(now_ms, last_error_);
                start_barrier_pending_ = false;
                phase_ = SessionPhase::Disconnected;
                break;
            }
            peer->start_ready = true;
            peer->start_rules_digest = rules_d;
            peer->start_map_digest = map_d;
            peer->start_turn0_hash = t0_hash;
            host_check_start_barrier(now_ms);
        }
        break;
    }
    case MsgType::CommandProgress: {
        if (!is_host_ && awaiting_command_progress_) {
            const auto committed = r.u32();
            const auto frontier = r.u64();
            if (!r.ok()) {
                break;
            }
            awaiting_command_progress_ = false;
            unacked_local_cmds_.erase(unacked_local_cmds_.begin(),
                                      unacked_local_cmds_.upper_bound(committed));
            if (frontier != UINT64_MAX && current_turn_ > frontier) {
                turn_history_.erase(turn_history_.upper_bound(frontier), turn_history_.end());
                ready_turns_.clear();
                rx_future_turns_.clear();
                current_turn_ = frontier;
            }
            resend_local_commands();
        }
        break;
    }
    case MsgType::HostSyncAck: {
        if (is_host_ && peer != nullptr) {
            const std::uint32_t pid = r.u32();
            const std::uint8_t seat = r.u8();
            const std::uint64_t peer_exec = r.u64();
            const std::uint64_t peer_cur = r.u64();
            if (!r.ok() || !peer->awaiting_host_sync_ack || pid != peer->peer_id ||
                seat != peer->seat) {
                break;
            }
            if (peer_exec > peer->last_executed_turn) {
                peer->last_executed_turn = peer_exec;
                if (peer->seat < seats_.size()) {
                    seats_[peer->seat].last_executed_turn = peer_exec;
                }
                if (current_turn_ <= peer->last_executed_turn + effective_max_client_lag_turns()) {
                    peer->lag_since_ms = 0;
                }
            }
            if (r.remaining() >= 4) {
                const std::uint32_t last_cseq = r.u32();
                if (r.ok() && last_cseq > peer->last_client_cmd_seq) {
                    (void)last_cseq;
                }
            }
            (void)r.u64(); // session secret, verified at peer binding
            const auto prior_phase = static_cast<SessionPhase>(r.u8());
            if (!r.ok()) {
                break;
            }
            peer->awaiting_host_sync_ack = false;
            WireWriter progress;
            progress.u32(peer->last_client_cmd_seq);
            progress.u64(peer_cur > migration_base_turn_ ? migration_base_turn_ : UINT64_MAX);
            enqueue_ch0(*peer, MsgType::CommandProgress, progress.take());
            if (prior_phase == SessionPhase::CatchingUp) {
                peer->catching_up = true;
                seats_[peer->seat].synced = false;
                host_begin_snapshot_transfer(*peer, /*is_jip=*/true, now_ms);
            } else if (peer_cur > migration_base_turn_ || prior_phase == SessionPhase::Resyncing) {
                // N4: peer saw turns from the old host beyond our committed turn!
                // Re-anchor it cleanly via authoritative snapshot so histories cannot fork.
                peer->needs_resync = true;
                ++peer->recovery_gen;
                peer->recovery_started_ms = now_ms;
                peer->recovery_retries = 0;
                if (peer->seat < seats_.size()) {
                    seats_[peer->seat].synced = false;
                }
                WireWriter dn;
                dn.u64(migration_base_turn_);
                dn.u32(peer->recovery_gen);
                enqueue_ch0(*peer, MsgType::DesyncNotice, dn.take());
                host_begin_snapshot_transfer(*peer, /*is_jip=*/false, now_ms);
            } else {
                // Resend any turns the re-synced client is missing from our turn_history_
                for (const auto& [t, tb] : turn_history_) {
                    if (t > peer_cur) {
                        enqueue_ch0(*peer, MsgType::TurnBundle, encode_turn_bundle(tb));
                    }
                }
            }
        }
        break;
    }
    default:
        break;
    }
}

void MpSession::handle_ch1_message(PeerState* /*peer*/, MsgType type,
                                   std::span<const std::uint8_t> payload) {
    if (is_host_) {
        return;
    }
    WireReader r(payload);
    if (type == MsgType::SnapshotStart) {
        IncomingSnapshot snap;
        snap.id = r.u32();
        snap.turn = r.u64();
        snap.expected_hash = r.u64();
        snap.total_bytes = r.u32();
        snap.chunk_count = r.u32();
        snap.is_jip = r.u8() != 0;
        snap.recovery_gen = r.u32();
        for (auto& receipt : snap.receipts) {
            receipt = {r.u32(), r.u32()};
        }
        const std::uint32_t expected_chunks = static_cast<std::uint32_t>(
            (static_cast<std::uint64_t>(snap.total_bytes) + kSnapshotChunkBytes - 1u) /
            kSnapshotChunkBytes);
        if (r.ok() && snap.total_bytes > 0 && snap.total_bytes <= kMaxSnapshotCompressedBytes &&
            snap.chunk_count > 0 && snap.chunk_count == expected_chunks) {
            if (snap.recovery_gen < local_recovery_gen_ ||
                snap.recovery_gen <= committed_recovery_gen_) {
                return;
            }
            // Ch1 can overtake DesyncNotice on Ch0. Freeze as soon as either arrives.
            if (!snap.is_jip && snap.recovery_gen > local_recovery_gen_) {
                pending_activation_turn_.reset();
                phase_ = SessionPhase::Resyncing;
                recovery_started_ms_ = last_now_ms_;
                ++resync_count_;
            }
            local_recovery_gen_ = snap.recovery_gen;
            snap.data.resize(snap.total_bytes);
            snap.got_chunk.assign(snap.chunk_count, 0u);
            snap.received_chunks = 0u;
            last_rx_snapshot_progress_ms_ = last_now_ms_;
            rx_snapshot_ = std::move(snap);
        }
    } else if (type == MsgType::SnapshotChunk) {
        const std::uint32_t id = r.u32();
        const std::uint32_t idx = r.u32();
        const auto data = r.bytes(kMaxPacketPayload);
        if (r.ok() && rx_snapshot_ && rx_snapshot_->id == id && idx < rx_snapshot_->chunk_count) {
            const std::size_t off = static_cast<std::size_t>(idx) * kSnapshotChunkBytes;
            const std::size_t exp_len =
                std::min<std::size_t>(kSnapshotChunkBytes, rx_snapshot_->total_bytes - off);
            if (data.size() == exp_len && off + exp_len <= rx_snapshot_->data.size()) {
                if (rx_snapshot_->got_chunk[idx] == 0u) {
                    std::copy(data.begin(), data.end(),
                              rx_snapshot_->data.begin() + static_cast<std::ptrdiff_t>(off));
                    rx_snapshot_->got_chunk[idx] = 1u;
                    ++rx_snapshot_->received_chunks;
                }
                last_rx_snapshot_progress_ms_ = last_now_ms_;
            }
        }
    } else if (type == MsgType::SnapshotComplete) {
        const std::uint32_t id = r.u32();
        const std::uint32_t rec_gen = (r.remaining() >= 4u) ? r.u32() : 0u;
        if (!r.ok() || !rx_snapshot_ || rx_snapshot_->id != id) {
            return;
        }
        if (rec_gen != rx_snapshot_->recovery_gen || rec_gen != local_recovery_gen_) {
            return; // A retry notice on Ch0 may supersede this transfer in flight.
        }
        const std::uint32_t eff_gen = rec_gen;
        if (rx_snapshot_->received_chunks != rx_snapshot_->chunk_count) {
            rx_snapshot_.reset();
            send_snapshot_ack(id, eff_gen, executed_turn_, 0u, /*accepted=*/false);
            return;
        }
        // N2 & F4: stage compressed snapshot WITHOUT advancing executed_turn_, next_ready_turn_,
        // ready_turns_, or phase_! The app must load, verify expected_hash, build scene (N1), and
        // call commit_snapshot() (or reject_snapshot() on failure).
        StagedSnapshotMeta staged;
        staged.handle = next_staging_handle_++;
        staged.receipts = rx_snapshot_->receipts;
        staged.id = rx_snapshot_->id;
        staged.recovery_gen = eff_gen;
        staged.turn = rx_snapshot_->turn;
        staged.expected_hash = rx_snapshot_->expected_hash;
        staged.is_jip = rx_snapshot_->is_jip;
        staged.handed_to_app = false;
        staged.compressed_bytes = std::move(rx_snapshot_->data);
        last_rx_snapshot_progress_ms_ = last_now_ms_;
        rx_snapshot_.reset();
        pending_snapshot_ = std::move(staged);
    }
}

void MpSession::host_emit_turn(std::uint64_t /*now_ms*/) {
    const std::uint64_t t = ++current_turn_;
    AuthoritativeTurn tb;
    tb.turn = t;
    const std::uint32_t iv = std::max<std::uint32_t>(20u, active_turn_interval_ms_);
    const std::uint32_t raw_step_ms = mp_step_ms_for_speed(speed_percent_, iv);
    std::uint32_t chosen_step_ms = raw_step_ms;
    if (tuning_.adaptive_speed_governor && speed_percent_ >= 200u) {
        std::uint16_t worst_0p1ms = local_advance_ema_0p1ms_;
        std::uint64_t worst_lag = 0u;
        for (const auto& [pid, peer] : peers_) {
            if (!peer.dropped && !peer.catching_up && !peer.needs_resync) {
                worst_0p1ms = std::max(worst_0p1ms, peer.advance_ema_0p1ms);
                if (t > peer.last_executed_turn) {
                    worst_lag = std::max(worst_lag, t - peer.last_executed_turn);
                }
            }
        }
        if (worst_0p1ms > 0u) {
            // Keep slowest peer <= 80% of turn wall time (in 0.1ms units), quantised to 20ms steps.
            const std::uint32_t budget_0p1ms = iv * 8u;
            std::uint32_t max_substeps =
                std::max<std::uint32_t>(1u, budget_0p1ms / std::uint32_t{worst_0p1ms});
            const std::uint64_t lag_knee = (iv < 100u) ? 6u : 4u;
            if (worst_lag > lag_knee && max_substeps > 1u) {
                --max_substeps;
            }
            // Allow weak machines down to ~40-50% in clean 20ms multiples (no 50ms -> 20+20+10 half-step).
            const std::uint32_t half_step = std::max<std::uint32_t>(20u, ((iv / 2u) / 20u) * 20u);
            const std::uint32_t floor_step = std::min<std::uint32_t>(raw_step_ms, half_step);
            const std::uint32_t target =
                std::clamp<std::uint32_t>(max_substeps * 20u, floor_step, raw_step_ms);
            if (governed_step_ms_ == 0u || governed_step_ms_ > raw_step_ms) {
                governed_step_ms_ = target;
                governor_ramp_counter_ = 0u;
            } else if (target < governed_step_ms_) {
                // Drop immediately on CPU overload so no peer enters a lag-stall spiral.
                governed_step_ms_ = target;
                governor_ramp_counter_ = 0u;
            } else if (target > governed_step_ms_) {
                // Hysteresis ramp-up: +20ms every 5 turns once headroom returns.
                if (++governor_ramp_counter_ >= 5u) {
                    governed_step_ms_ = std::min<std::uint32_t>(target, governed_step_ms_ + 20u);
                    governor_ramp_counter_ = 0u;
                }
            }
            chosen_step_ms = governed_step_ms_;
        } else {
            governed_step_ms_ = raw_step_ms;
        }
    } else {
        governed_step_ms_ = 0u;
    }
    tb.step_ms = chosen_step_ms;
    tb.turn_interval_ms = iv;
    tb.target_speed_percent = speed_percent_;
    tb.paused = paused_;
    effective_speed_percent_ = (tb.step_ms * 100u) / iv;

    // N5: enforce shared limits (kMaxTurnSeatEvents, kMaxTurnEntries, kMaxTurnBundleBytes) BEFORE
    // committing the turn, deterministically spilling excess entries/events to turn t + 1 with
    // fair per-seat round-robin admission.
    std::size_t approx_bytes = 64u;
    if (auto it = scheduled_seat_events_.find(t); it != scheduled_seat_events_.end()) {
        auto& evs = it->second;
        const std::size_t take_ev = std::min(evs.size(), kMaxTurnSeatEvents);
        const auto take_ev_diff = static_cast<std::ptrdiff_t>(take_ev);
        tb.seat_events.insert(tb.seat_events.end(), evs.begin(), evs.begin() + take_ev_diff);
        approx_bytes += take_ev * 6u;
        if (take_ev < evs.size()) {
            auto& next_evs = scheduled_seat_events_[t + 1u];
            next_evs.insert(next_evs.begin(), evs.begin() + take_ev_diff, evs.end());
            last_scheduled_turn_ = std::max(last_scheduled_turn_, t + 1u);
        }
        scheduled_seat_events_.erase(it);
    }

    if (auto it = scheduled_cmds_.find(t); it != scheduled_cmds_.end()) {
        auto cmds = std::move(it->second);
        scheduled_cmds_.erase(it);

        // Pre-encode every entry to measure exact wire cost and reject any unencodable body.
        struct PreparedCmd {
            ScheduledCmd sc;
            std::size_t wire_cost = 0;
        };
        std::map<std::uint32_t, std::deque<PreparedCmd>> by_issuer;
        std::vector<std::uint32_t> issuer_order;
        for (auto& sc : cmds) {
            auto enc = sim::encode_turn_entry(sc.entry);
            if (!enc || enc.value().empty()) {
                continue;
            }
            const std::size_t cost = 4u + enc.value().size() + 8u; // len + bytes + seq + peer
            if (cost + 64u > kMaxTurnBundleBytes) {
                continue; // single command exceeds hard wire cap
            }
            const std::uint32_t iss = sc.entry.command.issuer.v;
            if (by_issuer.find(iss) == by_issuer.end()) {
                issuer_order.push_back(iss);
            }
            by_issuer[iss].push_back(PreparedCmd{std::move(sc), cost});
        }

        // Fast path: everything fits under count and byte budgets -> keep original arrival order.
        std::size_t total_count = 0;
        std::size_t total_cost = approx_bytes;
        for (const auto& [iss, q] : by_issuer) {
            total_count += q.size();
            for (const auto& p : q) {
                total_cost += p.wire_cost;
            }
        }
        std::vector<ScheduledCmd> overflow;
        if (total_count <= kMaxTurnEntries && total_cost <= kMaxTurnBundleBytes) {
            // Re-sort admitted entries by TurnEntry::seq to preserve deterministic scheduling order.
            std::vector<ScheduledCmd> all;
            all.reserve(total_count);
            for (auto& [iss, q] : by_issuer) {
                while (!q.empty()) {
                    all.push_back(std::move(q.front().sc));
                    q.pop_front();
                }
            }
            std::sort(all.begin(), all.end(),
                      [](const ScheduledCmd& a, const ScheduledCmd& b) {
                          return a.entry.seq < b.entry.seq;
                      });
            tb.entries.reserve(all.size());
            tb.entry_client_seqs.reserve(all.size());
            tb.entry_client_peer_ids.reserve(all.size());
            for (auto& sc : all) {
                tb.entries.push_back(std::move(sc.entry));
                tb.entry_client_seqs.push_back(sc.client_cseq);
                tb.entry_client_peer_ids.push_back(sc.client_peer_id);
            }
        } else {
            // Fair round-robin admission across issuers; spill remaining deterministically to t + 1.
            bool progressed = true;
            while (progressed && tb.entries.size() < kMaxTurnEntries) {
                progressed = false;
                for (const std::uint32_t iss : issuer_order) {
                    auto& q = by_issuer[iss];
                    if (q.empty() || tb.entries.size() >= kMaxTurnEntries) {
                        continue;
                    }
                    if (approx_bytes + q.front().wire_cost <= kMaxTurnBundleBytes) {
                        approx_bytes += q.front().wire_cost;
                        tb.entries.push_back(std::move(q.front().sc.entry));
                        tb.entry_client_seqs.push_back(q.front().sc.client_cseq);
                        tb.entry_client_peer_ids.push_back(q.front().sc.client_peer_id);
                        q.pop_front();
                        progressed = true;
                    }
                }
            }
            for (const std::uint32_t iss : issuer_order) {
                auto& q = by_issuer[iss];
                while (!q.empty()) {
                    overflow.push_back(std::move(q.front().sc));
                    q.pop_front();
                }
            }
            if (!overflow.empty()) {
                std::sort(overflow.begin(), overflow.end(),
                          [](const ScheduledCmd& a, const ScheduledCmd& b) {
                              return a.entry.seq < b.entry.seq;
                          });
                auto& next_q = scheduled_cmds_[t + 1u];
                next_q.insert(next_q.begin(), std::make_move_iterator(overflow.begin()),
                              std::make_move_iterator(overflow.end()));
                last_scheduled_turn_ = std::max(last_scheduled_turn_, t + 1u);
            }
        }
    }

    turn_history_[t] = tb;
    // Pin extra turns whenever ANY peer is catching up OR resyncing (N3)
    std::size_t keep = tuning_.max_turn_history;
    for (const auto& [pid, p] : peers_) {
        if (!p.dropped && (p.catching_up || p.needs_resync)) {
            keep = tuning_.max_jip_pin_turns;
            break;
        }
    }
    while (turn_history_.size() > keep) {
        turn_history_.erase(turn_history_.begin());
    }

    const auto encoded = encode_turn_bundle(tb);
    host_broadcast_ch0(MsgType::TurnBundle, encoded);
    queue_turn_for_execution(std::move(tb));
}

void MpSession::queue_turn_for_execution(AuthoritativeTurn turn) {
    if (turn.turn < next_ready_turn_) {
        return;
    }
    if (turn.turn == next_ready_turn_) {
        ready_turns_.push_back(std::move(turn));
        ++next_ready_turn_;
        for (auto it = rx_future_turns_.find(next_ready_turn_); it != rx_future_turns_.end();
             it = rx_future_turns_.find(next_ready_turn_)) {
            ready_turns_.push_back(std::move(it->second));
            rx_future_turns_.erase(it);
            ++next_ready_turn_;
        }
    } else {
        rx_future_turns_.emplace(turn.turn, std::move(turn));
    }
}

void MpSession::host_check_desync(std::uint64_t turn, std::uint64_t now_ms) {
    const auto local_it = local_hashes_.find(turn);
    if (local_it == local_hashes_.end()) {
        return;
    }
    const std::uint64_t expected = local_it->second;
    for (auto& [pid, peer] : peers_) {
        if (peer.dropped || peer.catching_up || peer.needs_resync ||
            peer.awaiting_host_sync_ack || turn <= peer.last_verified_turn) {
            continue; // Only the matching snapshot ACK can end a live repair.
        }
        auto rit = peer.reported_hashes.find(turn);
        if (rit == peer.reported_hashes.end()) {
            continue;
        }
        const bool matches = rit->second == expected;
        peer.reported_hashes.erase(peer.reported_hashes.begin(), std::next(rit));
        if (matches) {
            peer.last_hash_verified_ms = now_ms;
            peer.last_verified_turn = std::max(peer.last_verified_turn, turn);
            last_confirmed_turn_ = std::max(last_confirmed_turn_, turn);
            if (peer.seat < seats_.size()) {
                seats_[peer.seat].last_verified_turn = peer.last_verified_turn;
                seats_[peer.seat].synced = true;
            }
        } else {
            // Desync detected! Trigger automatic live snapshot resync for this peer!
            peer.needs_resync = true;
            ++peer.recovery_gen;
            peer.recovery_started_ms = now_ms;
            peer.recovery_retries = 0;
            ++resync_count_;
            if (peer.seat < seats_.size()) {
                seats_[peer.seat].synced = false;
            }
            WireWriter w;
            w.u64(turn);
            w.u32(peer.recovery_gen);
            if (cb_.capture_hash_tree) {
                const sim::HashTree host_tree = cb_.capture_hash_tree();
                const std::size_t n_sub =
                    std::min<std::size_t>(host_tree.root.children.size(), 32u);
                w.u8(static_cast<std::uint8_t>(n_sub));
                std::ostringstream hs;
                hs << "turn=" << turn << " peer=" << peer.name;
                char rbuf[48];
                std::snprintf(rbuf, sizeof(rbuf), " root=0x%016llx [",
                              static_cast<unsigned long long>(host_tree.root.hash));
                hs << rbuf;
                for (std::size_t i = 0; i < n_sub; ++i) {
                    const auto& ch = host_tree.root.children[i];
                    w.str(std::string(ch.name));
                    w.u64(ch.hash);
                    if (i > 0u) {
                        hs << ", ";
                    }
                    char sbuf[96];
                    std::snprintf(sbuf, sizeof(sbuf), "%.*s=0x%016llx",
                                  static_cast<int>(std::min<std::size_t>(ch.name.size(), 32u)),
                                  ch.name.data(), static_cast<unsigned long long>(ch.hash));
                    hs << sbuf;
                }
                hs << "]";
                last_desync_diagnostic_ = hs.str();
                std::fprintf(stderr, "open1503-mp: host desync bisect: %s\n",
                             last_desync_diagnostic_.c_str());
            }
            enqueue_ch0(peer, MsgType::DesyncNotice, w.take());
            push_system_chat(now_ms, "Desync detected for " + peer.name + " at turn " +
                                         std::to_string(turn) + " — sending auto-resync snapshot");
            host_begin_snapshot_transfer(peer, /*is_jip=*/false, now_ms);
        }
    }
}

void MpSession::host_check_buffered_reports(PeerState& peer, std::uint64_t now_ms) {
    peer.reported_hashes.erase(peer.reported_hashes.begin(),
                               peer.reported_hashes.upper_bound(peer.last_verified_turn));
    // host_check_desync consumes reports and may start another repair. Reacquire
    // iterators after each check. Reports ahead of the host wait for local execution.
    auto it = peer.reported_hashes.begin();
    while (!peer.needs_resync && it != peer.reported_hashes.end()) {
        const auto turn = it->first;
        host_check_desync(turn, now_ms);
        it = peer.reported_hashes.upper_bound(turn);
    }
}

void MpSession::host_try_complete_jip_verify(PeerState& peer, std::uint64_t now_ms) {
    if (!is_host_ || peer.dropped || !peer.catching_up || peer.activation_scheduled ||
        peer.pending_jip_verify_turn == 0u) {
        return;
    }
    const std::uint64_t turn = peer.pending_jip_verify_turn;
    const std::uint64_t hash = peer.pending_jip_verify_hash;
    const auto it = local_hashes_.find(turn);
    if (it == local_hashes_.end()) {
        return; // host hasn't finished pacing `turn` yet; re-checked in report_turn_executed
    }
    peer.pending_jip_verify_turn = 0u;
    if (it->second == hash) {
        peer.activation_scheduled = true;
        peer.catching_up = false;
        peer.needs_resync = false;
        peer.recovery_started_ms = 0;
        peer.recovery_retries = 0;
        peer.last_hash_verified_ms = now_ms;
        peer.last_verified_turn = std::max(peer.last_verified_turn, turn);
        last_confirmed_turn_ = std::max(last_confirmed_turn_, turn);
        if (peer.seat < seats_.size()) {
            seats_[peer.seat].last_verified_turn = peer.last_verified_turn;
            seats_[peer.seat].synced = true;
            seats_[peer.seat].ai_takeover = false;
        }
        const std::uint64_t act_turn = next_monotonic_schedule_turn();
        scheduled_seat_events_[act_turn].push_back(
            SeatEvent{SeatEventKind::ActivateHuman, peer.seat, peer.peer_id});
        WireWriter w;
        w.u8(peer.seat);
        w.u64(act_turn);
        w.u32(peer.recovery_gen);
        enqueue_ch0(peer, MsgType::SeatActivation, w.take());
        host_broadcast_lobby();
        push_system_chat(now_ms, peer.name + " synced and active at turn " +
                                     std::to_string(act_turn));
    } else {
        host_retry_or_drop_recovery(peer, "join hash verification mismatch", now_ms);
    }
}

void MpSession::host_retry_or_drop_recovery(PeerState& peer, std::string_view reason,
                                            std::uint64_t now_ms) {
    if (peer.dropped) {
        return;
    }
    peer.tx_snapshot.reset();
    peer.awaiting_capture.reset();
    peer.awaiting_snapshot_ack.reset();
    peer.queued_snapshot = false;
    peer.pending_jip_verify_turn = 0u;
    if (peer.recovery_retries < tuning_.max_recovery_retries) {
        ++peer.recovery_retries;
        ++peer.recovery_gen;
        peer.recovery_started_ms = now_ms;
        peer.activation_scheduled = false;
        const bool is_jip = peer.catching_up;
        if (!is_jip) {
            peer.needs_resync = true;
            WireWriter dn;
            dn.u64(executed_turn_);
            dn.u32(peer.recovery_gen);
            enqueue_ch0(peer, MsgType::DesyncNotice, dn.take());
        }
        push_system_chat(now_ms, "Retrying snapshot for " + peer.name + " (" +
                                     std::string(reason) + ", attempt " +
                                     std::to_string(peer.recovery_retries) + "/" +
                                     std::to_string(tuning_.max_recovery_retries) + ")");
        host_begin_snapshot_transfer(peer, is_jip, now_ms);
        return;
    }
    // Exhausted retries -> drop peer cleanly, release buffers, and transfer seat to AI takeover.
    peer.dropped = true;
    peer.catching_up = false;
    peer.needs_resync = false;
    peer.queued_snapshot = false;
    peer.awaiting_capture.reset();
    peer.awaiting_snapshot_ack.reset();
    peer.recovery_started_ms = 0;
    peer.ch0.reset();
    peer.ch1.reset();
    peer.rx_ch0_frags.clear();
    peer.reported_hashes.clear();
    if (peer.seat < seats_.size()) {
        seats_[peer.seat].connected = false;
        seats_[peer.seat].synced = false;
        if (!seats_[peer.seat].ai_takeover) {
            seats_[peer.seat].ai_takeover = true;
            const std::uint64_t target = next_monotonic_schedule_turn();
            scheduled_seat_events_[target].push_back(
                SeatEvent{SeatEventKind::SetAiTakeover, peer.seat, peer.peer_id});
        }
    }
    push_system_chat(now_ms, peer.name + " recovery failed (" + std::string(reason) +
                                 ") — AI assumed control");
    host_broadcast_lobby();
}

void MpSession::enqueue_compressed_snapshot(PeerState& peer, std::uint64_t snap_turn,
                                            std::uint64_t snap_hash, bool is_jip,
                                            std::shared_ptr<const std::vector<std::uint8_t>> compressed) {
    if (!compressed || compressed->empty() || compressed->size() > kMaxSnapshotCompressedBytes) {
        host_retry_or_drop_recovery(peer, "snapshot empty or exceeded 128 MiB limit", last_now_ms_);
        return;
    }
    // The async provider may capture at a later boundary and finish still later.
    // Never acknowledge commands from turns beyond the actual saved world.
    const auto saved = capture_receipts_.find(snap_turn);
    if (snap_turn != executed_turn_ && saved == capture_receipts_.end()) {
        host_retry_or_drop_recovery(peer, "snapshot command history expired", last_now_ms_);
        return;
    }
    const auto& receipts = snap_turn == executed_turn_ ? executed_receipts_ : saved->second;
    const std::uint32_t snap_id = next_snapshot_id_++;
    peer.awaiting_snapshot_ack = snap_id;
    const std::uint32_t chunk_count = static_cast<std::uint32_t>(
        (compressed->size() + kSnapshotChunkBytes - 1) / kSnapshotChunkBytes);

    if (peer.recovery_gen == 0u) {
        peer.recovery_gen = 1u;
    }
    peer.jip_snapshot_turn = snap_turn;
    if (snap_hash != 0) {
        local_hashes_[snap_turn] = snap_hash;
    }

    WireWriter start;
    start.u32(snap_id);
    start.u64(snap_turn);
    start.u64(snap_hash);
    start.u32(static_cast<std::uint32_t>(compressed->size()));
    start.u32(chunk_count);
    start.u8(is_jip ? 1u : 0u);
    start.u32(peer.recovery_gen);
    for (const auto& receipt : receipts) {
        start.u32(receipt.peer_id);
        start.u32(receipt.seq);
    }
    peer.ch1.enqueue(MsgType::SnapshotStart, start.take());

    // F4: store shared immutable compressed blob and stream chunks lazily in flush_peer()!
    PeerState::OutgoingSnapshotStream stream;
    stream.id = snap_id;
    stream.recovery_gen = peer.recovery_gen;
    stream.blob = std::move(compressed);
    stream.next_chunk = 0;
    stream.chunk_count = chunk_count;
    stream.complete_queued = false;
    peer.tx_snapshot = std::move(stream);
    pump_peer_snapshot_stream(peer);

    // Also enqueue any turns already emitted after snap_turn so the peer catches up seamlessly!
    for (const auto& [t, tb] : turn_history_) {
        if (t > snap_turn) {
            enqueue_ch0(peer, MsgType::TurnBundle, encode_turn_bundle(tb));
        }
    }
    if (!is_jip) {
        peer.resync_target_turn = snap_turn;
    }
}

void MpSession::submit_async_snapshot(
    std::uint32_t peer_id, std::uint64_t snap_turn, std::uint64_t snap_hash, bool is_jip,
    std::shared_ptr<const std::vector<std::uint8_t>> compressed_bytes, std::uint64_t capture_id) {
    if (!is_host_ || phase_ != SessionPhase::Playing) {
        return;
    }
    auto it = peers_.find(peer_id);
    if (it == peers_.end() || it->second.dropped || it->second.awaiting_capture != capture_id ||
        is_jip != it->second.catching_up || snap_turn < it->second.jip_snapshot_turn ||
        snap_turn > executed_turn_) {
        return;
    }
    it->second.awaiting_capture.reset();
    enqueue_compressed_snapshot(it->second, snap_turn, snap_hash, is_jip,
                                std::move(compressed_bytes));
}

void MpSession::submit_async_snapshot(std::uint32_t peer_id, std::uint64_t snap_turn,
                                      std::uint64_t snap_hash, bool is_jip,
                                      std::vector<std::uint8_t> compressed_bytes,
                                      std::uint64_t capture_id) {
    submit_async_snapshot(
        peer_id, snap_turn, snap_hash, is_jip,
        std::make_shared<const std::vector<std::uint8_t>>(std::move(compressed_bytes)), capture_id);
}

void MpSession::fail_async_snapshot(std::uint32_t peer_id, std::string reason,
                                    std::uint64_t capture_id) {
    if (!is_host_ || phase_ != SessionPhase::Playing) {
        return;
    }
    auto it = peers_.find(peer_id);
    if (it == peers_.end() || it->second.dropped || it->second.awaiting_capture != capture_id) {
        return;
    }
    it->second.awaiting_capture.reset();
    host_retry_or_drop_recovery(it->second, reason, last_now_ms_);
}

std::size_t MpSession::active_snapshot_transfers() const {
    std::size_t active = 0u;
    for (const auto& [pid, p] : peers_) {
        if (!p.dropped && (p.awaiting_capture.has_value() || p.tx_snapshot.has_value() ||
                           p.awaiting_snapshot_ack.has_value())) {
            ++active;
        }
    }
    return active;
}

std::size_t MpSession::queued_snapshot_transfers() const {
    std::size_t queued = 0u;
    for (const auto& [pid, p] : peers_) {
        if (!p.dropped && p.queued_snapshot) {
            ++queued;
        }
    }
    return queued;
}

void MpSession::host_pump_snapshot_queue(std::uint64_t now_ms) {
    if (!is_host_) {
        return;
    }
    for (;;) {
        if (tuning_.max_concurrent_snapshot_transfers > 0u &&
            active_snapshot_transfers() >= tuning_.max_concurrent_snapshot_transfers) {
            break;
        }
        PeerState* next = nullptr;
        for (auto& [pid, p] : peers_) {
            if (p.dropped || !p.queued_snapshot) {
                continue;
            }
            if (next == nullptr ||
                std::tie(p.queued_snapshot_since_ms, p.peer_id) <
                    std::tie(next->queued_snapshot_since_ms, next->peer_id)) {
                next = &p;
            }
        }
        if (next == nullptr) {
            break;
        }
        next->queued_snapshot = false;
        host_begin_snapshot_transfer(*next, next->queued_snapshot_is_jip, now_ms);
    }
    // Keep queued peers' recovery deadlines fresh while waiting for an active transfer slot.
    for (auto& [pid, p] : peers_) {
        if (!p.dropped && p.queued_snapshot) {
            p.recovery_started_ms = now_ms;
        }
    }
}

void MpSession::host_begin_snapshot_transfer(PeerState& peer, bool is_jip,
                                             std::uint64_t now_ms) {
    peer.queued_snapshot = false;
    peer.tx_snapshot.reset();
    peer.awaiting_snapshot_ack.reset();
    peer.awaiting_capture.reset();
    if (tuning_.max_concurrent_snapshot_transfers > 0u &&
        active_snapshot_transfers() >= tuning_.max_concurrent_snapshot_transfers) {
        peer.queued_snapshot = true;
        peer.queued_snapshot_is_jip = is_jip;
        peer.queued_snapshot_since_ms = now_ms;
        if (peer.recovery_gen == 0u) {
            peer.recovery_gen = 1u;
        }
        peer.recovery_started_ms = now_ms;
        return;
    }
    const std::uint64_t snap_turn = executed_turn_;
    const std::uint64_t snap_hash =
        local_hashes_.count(snap_turn) ? local_hashes_[snap_turn] : 0;
    peer.reported_hashes.clear();
    peer.jip_snapshot_turn = snap_turn;
    if (peer.recovery_gen == 0u) {
        peer.recovery_gen = 1u;
    }
    if (peer.recovery_started_ms == 0u) {
        peer.recovery_started_ms = now_ms;
    }
    if (!is_jip) {
        peer.resync_target_turn = snap_turn;
    }
    if (cb_.request_async_snapshot) {
        capture_receipts_[snap_turn] = executed_receipts_;
        peer.awaiting_capture = next_capture_id_++;
        cb_.request_async_snapshot(peer.peer_id, snap_turn, snap_hash, is_jip,
                                   *peer.awaiting_capture);
        return;
    }
    if (!cb_.capture_save) {
        host_retry_or_drop_recovery(peer, "no snapshot provider available", now_ms);
        return;
    }
    const std::vector<std::uint8_t> save = cb_.capture_save();
    if (save.empty()) {
        host_retry_or_drop_recovery(peer, "capture_save returned empty snapshot", now_ms);
        return;
    }
    auto compressed = std::make_shared<const std::vector<std::uint8_t>>(compress_bytes(save));
    enqueue_compressed_snapshot(peer, snap_turn, snap_hash, is_jip, std::move(compressed));
}

void MpSession::host_check_client_timeouts(std::uint64_t now_ms) {
    bool changed = false;
    for (auto& [pid, peer] : peers_) {
        if (peer.dropped) {
            continue;
        }
        // §7.3 Verification freshness: mark peer unverified when hash reports stop arriving
        // even if Ping/Pong keeps the transport alive.
        if (!paused_ && !peer.catching_up && !peer.needs_resync && tuning_.hash_stale_ms > 0 &&
            tuning_.hash_every_turns > 0 && peer.last_hash_verified_ms > 0 &&
            current_turn_ >= tuning_.hash_every_turns &&
            now_ms > peer.last_hash_verified_ms + tuning_.hash_stale_ms) {
            if (peer.seat < seats_.size() && seats_[peer.seat].synced) {
                seats_[peer.seat].synced = false;
                changed = true;
            }
        }
        const bool rx_timed_out =
            peer.last_rx_ms > 0 && now_ms > peer.last_rx_ms + tuning_.client_grace_ms;
        const bool lag_timed_out =
            !paused_ && peer.lag_since_ms > 0 && now_ms > peer.lag_since_ms + tuning_.client_grace_ms;
        if (rx_timed_out || lag_timed_out) {
            peer.dropped = true;
            peer.lag_since_ms = 0;
            peer.queued_snapshot = false;
            peer.awaiting_capture.reset();
            peer.awaiting_snapshot_ack.reset();
            peer.tx_snapshot.reset();
            peer.ch0.reset();
            peer.ch1.reset();
            peer.rx_ch0_frags.clear();
            peer.reported_hashes.clear();
            if (peer.seat < seats_.size()) {
                seats_[peer.seat].connected = false;
                seats_[peer.seat].synced = false;
                if (!seats_[peer.seat].ai_takeover) {
                    seats_[peer.seat].ai_takeover = true;
                    const std::uint64_t target = next_monotonic_schedule_turn();
                    scheduled_seat_events_[target].push_back(
                        SeatEvent{SeatEventKind::SetAiTakeover, peer.seat, peer.peer_id});
                }
            }
            push_system_chat(now_ms,
                             peer.name + (lag_timed_out && !rx_timed_out
                                              ? " stalled — AI assumed temporary control"
                                              : " timed out — AI assumed temporary control"));
            changed = true;
        }
    }
    if (changed) {
        host_broadcast_lobby();
    }
}

void MpSession::client_check_host_timeout(std::uint64_t now_ms) {
    auto it = peers_.find(1);
    if (it == peers_.end()) {
        return;
    }
    if (it->second.last_rx_ms > 0 && now_ms > it->second.last_rx_ms + tuning_.host_timeout_ms) {
        begin_host_migration(now_ms);
    }
}

void MpSession::reset_client_recovery_epoch(std::uint64_t now_ms) {
    // The failed host may have echoed an order in a suffix the successor never
    // received. Retain its body until the new authority identifies its actual prefix.
    awaiting_command_progress_ = true;
    for (const auto& [turn, tb] : turn_history_) {
        for (std::size_t i = 0; i < tb.entry_client_peer_ids.size(); ++i) {
            if (tb.entry_client_peer_ids[i] == local_peer_id_) {
                unacked_local_cmds_.try_emplace(tb.entry_client_seqs[i], tb.entries[i].command.body);
            }
        }
    }
    // A worker may still hold the previous authority's snapshot. Invalidate the staged
    // handle, and request a replacement from the successor via HostSyncAck.
    rx_snapshot_.reset();
    pending_snapshot_.reset();
    pending_activation_turn_.reset();
    committed_recovery_gen_ = verify_sent_gen_ = 0;
    local_recovery_gen_ = phase_ == SessionPhase::CatchingUp ? 1u : 0u;
    verify_sent_ms_ = 0;
    recovery_started_ms_ = phase_ == SessionPhase::Playing ? 0u : now_ms;
    last_rx_snapshot_progress_ms_ = recovery_started_ms_;
}

void MpSession::send_host_sync_ack() {
    WireWriter ack;
    ack.u32(local_peer_id_);
    ack.u8(local_seat_);
    ack.u64(executed_turn_);
    ack.u64(current_turn_);
    ack.u32(next_local_cmd_seq_ > 1 ? (next_local_cmd_seq_ - 1) : 0);
    ack.u64(session_secret_);
    ack.u8(static_cast<std::uint8_t>(phase_));
    enqueue_ch0(peers_.at(1), MsgType::HostSyncAck, ack.take());
}

void MpSession::begin_host_migration(std::uint64_t now_ms) {
    // N4: Deterministic election — lowest synced connected human seat != current host_seat_.
    // Refuse promoting any unsynced/Resyncing/CatchingUp peer so an unverified world never becomes host.
    std::optional<std::uint8_t> successor;
    for (const auto& s : seats_) {
        if (s.kind == SeatKind::Human && s.connected && s.synced && s.seat_index != host_seat_) {
            successor = s.seat_index;
            break;
        }
    }
    if (!successor) {
        last_error_ = "Host disconnected and no verified successor seat available";
        phase_ = SessionPhase::Disconnected;
        return;
    }

    const std::uint8_t old_host = host_seat_;
    if (old_host < seats_.size()) {
        seats_[old_host].connected = false;
        seats_[old_host].synced = false;
        seats_[old_host].ai_takeover = true;
    }
    ++epoch_;
    ++host_migrations_;
    host_seat_ = *successor;

    if (*successor == local_seat_) {
        if (phase_ == SessionPhase::CatchingUp || phase_ == SessionPhase::Resyncing ||
            pending_snapshot_.has_value()) {
            // Never promote a peer whose world is mid-recovery or unverified!
            rx_snapshot_.reset();
            pending_snapshot_.reset();
            last_error_ = "Host disconnected while local recovery was in progress";
            phase_ = SessionPhase::Disconnected;
            return;
        }
        // We are the new authoritative host!
        is_host_ = true;
        awaiting_command_progress_ = false;
        migration_base_turn_ = current_turn_;
        last_turn_emit_ms_ = now_ms;
        peers_.clear();

        // Advance next_peer_id_ and next_turn_entry_seq_ past all known history so neither collides.
        std::uint32_t max_pid = std::max<std::uint32_t>(1u, local_peer_id_);
        for (const auto& s : seats_) {
            max_pid = std::max(max_pid, s.peer_id);
        }
        next_peer_id_ = max_pid + 1u;
        std::uint32_t max_entry_seq = 0u;
        for (const auto& [ht, htb] : turn_history_) {
            for (const auto& e : htb.entries) {
                max_entry_seq = std::max(max_entry_seq, e.seq);
            }
        }
        for (const auto& rtb : ready_turns_) {
            for (const auto& e : rtb.entries) {
                max_entry_seq = std::max(max_entry_seq, e.seq);
            }
        }
        next_turn_entry_seq_ = std::max(next_turn_entry_seq_, max_entry_seq + 1u);

        // Schedule AI takeover for the dropped old host AND deterministic HostChanged event
        const std::uint64_t target = next_monotonic_schedule_turn();
        scheduled_seat_events_[target].push_back(
            SeatEvent{SeatEventKind::SetAiTakeover, old_host, 0});
        scheduled_seat_events_[target].push_back(
            SeatEvent{SeatEventKind::HostChanged, local_seat_, local_peer_id_});

        // Apply any unacked local commands into our own schedule (skipping any already committed)
        const std::uint32_t local_committed = max_committed_cseq_for_seat(local_seat_);
        for (const auto& [cseq, body] : unacked_local_cmds_) {
            if (cseq <= local_committed) {
                continue;
            }
            sim::TurnEntry entry;
            entry.command.issuer = sim::PlayerId{player_id_for_seat(local_seat_)};
            entry.command.body = body;
            entry.seq = next_turn_entry_seq_++;
            scheduled_cmds_[target].push_back(ScheduledCmd{std::move(entry), cseq, local_peer_id_});
        }
        unacked_local_cmds_.clear();

        WireWriter promo;
        promo.u8(local_seat_);
        promo.u64(current_turn_);
        promo.u64(last_confirmed_turn_);
        promo.u32(speed_percent_);
        promo.u8(paused_ ? 1u : 0u);
        const auto promo_bytes = promo.take();

        for (const auto& s : seats_) {
            if (s.kind == SeatKind::Human && s.connected && s.seat_index != local_seat_) {
                auto eit = seat_endpoints_.find(s.seat_index);
                if (eit != seat_endpoints_.end()) {
                    PeerState np;
                    np.peer_id = s.peer_id != 0 ? s.peer_id : next_peer_id_++;
                    np.seat = s.seat_index;
                    np.endpoint = eit->second;
                    np.name = s.name;
                    np.last_rx_ms = now_ms;
                    np.last_hash_verified_ms = now_ms;
                    np.playing_since_ms = now_ms;
                    np.last_client_cmd_seq = max_committed_cseq_for_seat(s.seat_index);
                    np.awaiting_host_sync_ack = true;
                    np.last_promote_ms = now_ms;
                    configure_peer_channels(np);
                    peers_.emplace(np.peer_id, std::move(np));
                    send_raw(eit->second, Channel::Telemetry, MsgType::HostPromote, 0, 0, 0,
                             promo_bytes, session_secret_);
                }
            }
        }
        // Notify the old host too so a momentarily frozen host steps down instead of forking.
        if (auto oit = seat_endpoints_.find(old_host); oit != seat_endpoints_.end()) {
            send_raw(oit->second, Channel::Telemetry, MsgType::HostPromote, 0, 0, 0, promo_bytes,
                     session_secret_);
        }
        // Hold new-epoch turn emission briefly until surviving peers reconcile via HostSyncAck (N4).
        if (!peers_.empty()) {
            migration_barrier_until_ms_ =
                now_ms + std::min<std::uint64_t>(tuning_.host_timeout_ms / 2u, 1500u);
        } else {
            migration_barrier_until_ms_ = 0u;
        }
        host_broadcast_lobby();
        push_system_chat(now_ms, "You are now the host (epoch " + std::to_string(epoch_) + ")");
    } else {
        // Point to the new host endpoint (or wait cleanly for HostPromote if unknown yet).
        reset_client_recovery_epoch(now_ms);
        peers_.clear();
        PeerState hp;
        hp.peer_id = 1;
        hp.seat = *successor;
        hp.last_rx_ms = now_ms;
        configure_peer_channels(hp);
        auto eit = seat_endpoints_.find(*successor);
        if (eit != seat_endpoints_.end()) {
            host_endpoint_ = eit->second;
            hp.endpoint = host_endpoint_;
            peers_.emplace(1, std::move(hp));
            send_host_sync_ack();
            resend_local_commands();
        } else {
            host_endpoint_ = Endpoint{};
            peers_.emplace(1, std::move(hp));
        }
        push_system_chat(now_ms,
                         "Migrating host to seat " + std::to_string(*successor + 1) + "...");
    }
}

void MpSession::host_broadcast_ch0(MsgType type, const std::vector<std::uint8_t>& payload,
                                   std::uint32_t exclude_peer) {
    for (auto& [pid, peer] : peers_) {
        if (!peer.dropped && pid != exclude_peer) {
            enqueue_ch0(peer, type, payload);
        }
    }
}

void MpSession::host_broadcast_lobby() {
    if (!is_host_) {
        return;
    }
    host_broadcast_ch0(MsgType::LobbyState, encode_lobby_state());
}

void MpSession::host_update_lan_listing() {
    if (!advertiser_ || !transport_) {
        return;
    }
    LanGameListing info;
    info.session_id = session_id_;
    info.host_endpoint = transport_->local_endpoint();
    info.host_name = config_.host_name;
    info.map_name = config_.map_mode == MapMode::GeneratedEndless
                        ? ("Endless Seed " + std::to_string(config_.map_seed))
                        : config_.scenario_rel;
    std::uint8_t humans = 0;
    for (const auto& s : seats_) {
        if (s.kind == SeatKind::Human && s.connected) {
            ++humans;
        }
    }
    info.current_players = humans;
    info.max_players = config_.max_players;
    info.in_progress = (phase_ == SessionPhase::Playing);
    info.enhanced_rules = config_.enhanced_rules;
    advertiser_->update_info(info);
}

// --- Public lobby & game controls ---

void MpSession::set_local_ready(bool ready) {
    if (local_seat_ < seats_.size()) {
        seats_[local_seat_].ready = ready;
    }
    if (is_host_) {
        host_broadcast_lobby();
    } else if (auto it = peers_.find(1); it != peers_.end()) {
        WireWriter w;
        w.u8(ready ? 1u : 0u);
        w.u8(local_seat_ < seats_.size() ? seats_[local_seat_].colour : 0u);
        enqueue_ch0(it->second, MsgType::LobbySetReady, w.take());
    }
}

void MpSession::set_local_colour(std::uint8_t colour) {
    if (local_seat_ < seats_.size()) {
        const std::uint8_t wanted = colour % kNumLobbyColours;
        if (colour_taken_by_occupied(seats_, wanted, local_seat_)) {
            return; // disallow selecting a colour already held by an occupied Human or AI slot
        }
        seats_[local_seat_].colour = wanted;
    }
    set_local_ready(local_seat_ < seats_.size() ? seats_[local_seat_].ready : false);
}

void MpSession::set_local_name(std::string_view name) {
    const std::string clean = sanitize_name(name);
    if (clean.empty()) {
        return;
    }
    if (is_host_) {
        const std::string final_name = deduplicate_name(clean, local_seat_);
        local_name_ = final_name;
        config_.host_name = final_name;
        if (local_seat_ < seats_.size()) {
            seats_[local_seat_].name = final_name;
        }
        host_broadcast_lobby();
    } else {
        local_name_ = clean;
        if (local_seat_ < seats_.size()) {
            seats_[local_seat_].name = clean;
        }
        if (phase_ == SessionPhase::Lobby) {
            if (auto it = peers_.find(1); it != peers_.end()) {
                WireWriter w;
                w.str(clean);
                enqueue_ch0(it->second, MsgType::LobbySetName, w.take());
            }
        }
    }
}

void MpSession::set_seat_kind(std::uint8_t seat, SeatKind kind) {
    if (!is_host_ || seat >= seats_.size() || seat == local_seat_) {
        return;
    }
    if (seats_[seat].kind == SeatKind::Human && seats_[seat].connected) {
        return; // don't overwrite an active connected human
    }
    seats_[seat].kind = kind;
    seats_[seat].ready = (kind == SeatKind::Ai);
    seats_[seat].name =
        kind == SeatKind::Ai ? ("AI Baron " + std::to_string(seat + 1)) : std::string("Open");
    if (kind == SeatKind::Ai) {
        seats_[seat].colour = next_free_colour(seats_, seats_[seat].colour, seat);
    }
    host_broadcast_lobby();
}

void MpSession::update_config(const LobbyConfig& config) {
    if (!is_host_ || phase_ != SessionPhase::Lobby) {
        return;
    }
    std::uint8_t min_seats = 2;
    for (const auto& s : seats_) {
        if (s.kind == SeatKind::Human && s.connected) {
            min_seats = std::max<std::uint8_t>(min_seats, static_cast<std::uint8_t>(s.seat_index + 1));
        }
    }
    config_ = config;
    if (config_.max_players < min_seats) {
        config_.max_players = min_seats;
    }
    if (config_.max_players > kMaxLobbySeats) {
        config_.max_players = static_cast<std::uint8_t>(kMaxLobbySeats);
    }
    if (seats_.size() != config_.max_players) {
        const std::size_t old_n = seats_.size();
        seats_.resize(config_.max_players);
        for (std::size_t i = old_n; i < seats_.size(); ++i) {
            seats_[i].seat_index = static_cast<std::uint8_t>(i);
            seats_[i].player_id = static_cast<std::uint32_t>(i + 1u);
            seats_[i].colour = static_cast<std::uint8_t>(i % kNumLobbyColours);
            seats_[i].kind = SeatKind::Open;
            seats_[i].name = "Open";
        }
    }
    host_broadcast_lobby();
}

void MpSession::send_chat(std::string_view text) {
    if (text.empty()) {
        return;
    }
    const std::string_view bounded = text.substr(0, std::min<std::size_t>(text.size(), 256u));
    ChatMessage cm{last_now_ms_, local_seat_, local_name_, std::string(bounded)};
    push_chat(cm);
    WireWriter w;
    w.u8(local_seat_);
    w.str(local_name_);
    w.str(bounded);
    if (is_host_) {
        host_broadcast_ch0(MsgType::ChatMsg, w.take());
    } else if (auto it = peers_.find(1); it != peers_.end()) {
        enqueue_ch0(it->second, MsgType::ChatMsg, w.take());
    }
}

formats::Result<bool, std::string> MpSession::start_game() {
    if (!is_host_ || phase_ != SessionPhase::Lobby) {
        return std::string("only the host in Lobby phase can start the game");
    }
    for (const auto& s : seats_) {
        if (s.kind == SeatKind::Human && s.connected && !s.ready) {
            return std::string("waiting for ") + s.name + " to ready up";
        }
    }
    // Deduplicate any remaining Open seat colours (Open seats become AI factions at match start)
    // against all occupied seats and earlier seats so no two factions share a colour.
    std::array<bool, kNumLobbyColours> used_col{};
    for (const auto& s : seats_) {
        if (s.kind != SeatKind::Open) {
            used_col[s.colour % kNumLobbyColours] = true;
        }
    }
    for (auto& s : seats_) {
        if (s.kind == SeatKind::Open) {
            std::uint8_t col = s.colour % kNumLobbyColours;
            if (used_col[col]) {
                for (std::uint8_t c = 0; c < kNumLobbyColours; ++c) {
                    if (!used_col[c]) {
                        col = c;
                        break;
                    }
                }
            }
            s.colour = col;
            used_col[col] = true;
        }
    }
    phase_ = SessionPhase::Playing;
    current_turn_ = 0;
    executed_turn_ = 0;
    next_ready_turn_ = 1;
    last_turn_emit_ms_ = last_now_ms_;
    local_start_ready_ = false;
    start_barrier_pending_ = tuning_.require_start_barrier;
    start_barrier_since_ms_ = last_now_ms_;
    for (auto& [pid, peer] : peers_) {
        peer.playing_since_ms = last_now_ms_;
        peer.last_hash_verified_ms = last_now_ms_;
        peer.start_ready = false;
    }

    host_broadcast_ch0(MsgType::GameStart, encode_lobby_state());
    if (cb_.on_game_start) {
        cb_.on_game_start(config_, seats_, local_seat_);
    }
    return true;
}

bool MpSession::submit_command(sim::Body body) {
    if (phase_ != SessionPhase::Playing || pending_snapshot_.has_value()) {
        return false;
    }
    if (!is_host_) {
        if (const auto* raw = std::get_if<sim::LegacyRawCmd>(&body);
            raw && (raw->type == sim::kWireSetAiTakeover || raw->type == sim::kWireAiState ||
                    raw->type == sim::kWireSetGolondrina)) {
            return false; // never queue orders the host must discard without an echo
        }
    }
    auto enc = sim::encode_record(body);
    if (!enc || enc.value().empty() || enc.value().size() > kMaxTurnBundleBytes - 256u) {
        return false;
    }
    if (is_host_) {
        sim::TurnEntry entry;
        entry.command.issuer = sim::PlayerId{player_id_for_seat(local_seat_)};
        entry.command.body = std::move(body);
        entry.seq = next_turn_entry_seq_++;
        const std::uint64_t target = next_monotonic_schedule_turn();
        scheduled_cmds_[target].push_back(ScheduledCmd{std::move(entry), 0u});
        return true;
    }
    if (auto it = peers_.find(1); it != peers_.end()) {
        const std::uint32_t cseq = next_local_cmd_seq_++;
        unacked_local_cmds_[cseq] = std::move(body);
        if (awaiting_command_progress_) {
            return true;
        }
        WireWriter w;
        w.u32(cseq);
        w.bytes(enc.value());
        enqueue_ch0(it->second, MsgType::ClientCommand, w.take());
        return true;
    }
    return false;
}

void MpSession::request_pause(bool paused) {
    if (is_host_) {
        paused_ = paused;
        WireWriter w;
        w.u8(paused ? 1u : 0u);
        host_broadcast_ch0(MsgType::PauseControl, w.take());
        push_system_chat(last_now_ms_, paused ? "Game paused by host" : "Game resumed by host");
    }
}

void MpSession::request_speed(std::uint32_t pct) {
    if (!is_host_) {
        return;
    }
    if (pct <= 50u) {
        speed_percent_ = 50u;
    } else if (pct >= 400u) {
        speed_percent_ = 400u;
    } else if (pct >= 200u) {
        speed_percent_ = 200u;
    } else {
        speed_percent_ = 100u;
    }
    governed_step_ms_ = 0u;
    governor_ramp_counter_ = 0u;
    effective_speed_percent_ = speed_percent_;
    (void)submit_command(sim::SetSpeedCmd{speed_percent_});
}

void MpSession::report_local_advance_ms(double advance_ms) {
    if (advance_ms < 0.0) {
        return;
    }
    const double clamped = std::min(advance_ms, 500.0);
    const auto sample = static_cast<std::uint16_t>(std::max<int>(1, static_cast<int>(clamped * 10.0 + 0.5)));
    if (local_advance_ema_0p1ms_ == 0u) {
        local_advance_ema_0p1ms_ = sample;
    } else {
        local_advance_ema_0p1ms_ = static_cast<std::uint16_t>(
            (std::uint32_t{local_advance_ema_0p1ms_} * 7u + sample) / 8u);
    }
}

void MpSession::send_snapshot_ack(std::uint32_t snap_id, std::uint32_t recovery_gen,
                                  std::uint64_t turn, std::uint64_t hash, bool accepted) {
    if (is_host_) {
        return;
    }
    if (auto it = peers_.find(1); it != peers_.end()) {
        WireWriter w;
        w.u32(snap_id);
        w.u32(recovery_gen);
        w.u64(turn);
        w.u64(hash);
        w.u8(accepted ? 1u : 0u);
        enqueue_ch0(it->second, MsgType::SnapshotAck, w.take());
    }
}

std::optional<ReceivedSnapshot> MpSession::poll_snapshot() {
    if (awaiting_command_progress_ || !pending_snapshot_ || pending_snapshot_->handed_to_app) {
        return std::nullopt;
    }
    auto decompressed = decompress_bytes(pending_snapshot_->compressed_bytes);
    if (!decompressed) {
        const std::uint32_t id = pending_snapshot_->handle;
        reject_snapshot(id, "snapshot decompression failed: " + decompressed.error());
        return std::nullopt;
    }
    pending_snapshot_->handed_to_app = true;
    pending_snapshot_->compressed_bytes.clear();
    pending_snapshot_->compressed_bytes.shrink_to_fit();
    ReceivedSnapshot s;
    s.snapshot_id = pending_snapshot_->handle;
    s.recovery_gen = pending_snapshot_->recovery_gen;
    s.turn = pending_snapshot_->turn;
    s.expected_hash = pending_snapshot_->expected_hash;
    s.is_jip = pending_snapshot_->is_jip;
    s.is_compressed = false;
    s.save_bytes = std::move(decompressed).value();
    return s;
}

std::optional<ReceivedSnapshot> MpSession::poll_compressed_snapshot() {
    if (awaiting_command_progress_ || !pending_snapshot_ || pending_snapshot_->handed_to_app) {
        return std::nullopt;
    }
    pending_snapshot_->handed_to_app = true;
    ReceivedSnapshot s;
    s.snapshot_id = pending_snapshot_->handle;
    s.recovery_gen = pending_snapshot_->recovery_gen;
    s.turn = pending_snapshot_->turn;
    s.expected_hash = pending_snapshot_->expected_hash;
    s.is_jip = pending_snapshot_->is_jip;
    s.is_compressed = true;
    s.save_bytes = std::move(pending_snapshot_->compressed_bytes);
    return s;
}

bool MpSession::is_snapshot_current(std::uint32_t snapshot_id) const {
    return !is_host_ && (phase_ == SessionPhase::CatchingUp || phase_ == SessionPhase::Resyncing) &&
           pending_snapshot_ && pending_snapshot_->handle == snapshot_id &&
           pending_snapshot_->recovery_gen == local_recovery_gen_;
}

bool MpSession::commit_snapshot(std::uint32_t snapshot_id, std::uint64_t computed_hash) {
    if (!is_snapshot_current(snapshot_id)) {
        return false;
    }
    const StagedSnapshotMeta done = *pending_snapshot_;
    if (done.expected_hash != 0u && computed_hash != done.expected_hash) {
        reject_snapshot(snapshot_id, "snapshot state_hash mismatch against host expected_hash");
        return false;
    }

    // N2: atomically advance ready queue watermark & rebuild suffix only AFTER app validated load!
    next_ready_turn_ = done.turn + 1u;
    executed_turn_ = done.turn;
    executed_receipts_ = done.receipts;
    if (local_seat_ < executed_receipts_.size()) {
        const auto& receipt = executed_receipts_[local_seat_];
        if (receipt.peer_id == local_peer_id_) {
            unacked_local_cmds_.erase(unacked_local_cmds_.begin(),
                                      unacked_local_cmds_.upper_bound(receipt.seq));
        }
    }
    ready_turns_.clear();
    for (auto it = rx_future_turns_.begin(); it != rx_future_turns_.end();) {
        if (it->first <= done.turn) {
            it = rx_future_turns_.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto& [t, tb] : turn_history_) {
        if (t > done.turn && !rx_future_turns_.count(t)) {
            rx_future_turns_.emplace(t, tb);
        }
    }
    for (auto it = rx_future_turns_.find(next_ready_turn_); it != rx_future_turns_.end();
         it = rx_future_turns_.find(next_ready_turn_)) {
        ready_turns_.push_back(std::move(it->second));
        rx_future_turns_.erase(it);
        ++next_ready_turn_;
    }

    // N3: if transfer left a gap between done.turn + 1 and current_turn_, request missing suffix now.
    if (current_turn_ > done.turn && next_ready_turn_ <= current_turn_ &&
        rx_future_turns_.count(next_ready_turn_) == 0u) {
        if (auto hit = peers_.find(1); hit != peers_.end()) {
            last_turn_resend_req_ms_ = last_now_ms_;
            last_turn_resend_from_ = next_ready_turn_;
            WireWriter req;
            req.u64(next_ready_turn_);
            req.u64(current_turn_);
            enqueue_ch0(hit->second, MsgType::TurnResendReq, req.take());
        }
    }

    // Never carry discarded history into a later promotion of this client.
    local_hashes_.clear();
    local_hashes_[done.turn] = computed_hash;
    trim_local_hashes();
    committed_recovery_gen_ = std::max(committed_recovery_gen_, done.recovery_gen);
    last_confirmed_turn_ = std::max(last_confirmed_turn_, done.turn);
    if (local_seat_ < seats_.size()) {
        seats_[local_seat_].last_executed_turn = done.turn;
        seats_[local_seat_].last_verified_turn =
            std::max(seats_[local_seat_].last_verified_turn, done.turn);
    }
    send_snapshot_ack(done.id, done.recovery_gen, done.turn, computed_hash, /*accepted=*/true);
    resend_local_commands();
    pending_snapshot_.reset();

    if (!done.is_jip && done.recovery_gen >= local_recovery_gen_) {
        phase_ = SessionPhase::Playing;
        recovery_started_ms_ = 0;
    last_rx_snapshot_progress_ms_ = 0;
    } else if (done.is_jip && phase_ == SessionPhase::CatchingUp && done.turn >= current_turn_) {
        // JIP snapshot landed at live turn (including while paused) -> send JoinHashVerify now!
        if (auto hit = peers_.find(1); hit != peers_.end()) {
            verify_sent_gen_ = done.recovery_gen;
            verify_sent_ms_ = last_now_ms_;
            WireWriter w;
            w.u64(done.turn);
            w.u64(computed_hash);
            w.u32(done.recovery_gen);
            enqueue_ch0(hit->second, MsgType::JoinHashVerify, w.take());
        }
    }
    return true;
}

void MpSession::reject_snapshot(std::uint32_t snapshot_id, std::string reason) {
    if (!is_snapshot_current(snapshot_id)) {
        return;
    }
    const std::uint32_t wire_id = pending_snapshot_->id;
    const std::uint32_t rec_gen = pending_snapshot_->recovery_gen;
    pending_snapshot_.reset();
    last_error_ = std::move(reason);
    send_snapshot_ack(wire_id, rec_gen, executed_turn_, 0u, /*accepted=*/false);
}

void MpSession::host_check_start_barrier(std::uint64_t now_ms) {
    if (!is_host_ || !start_barrier_pending_) {
        return;
    }
    if (tuning_.start_barrier_timeout_ms > 0 && start_barrier_since_ms_ > 0 &&
        now_ms > start_barrier_since_ms_ + tuning_.start_barrier_timeout_ms) {
        last_error_ = "Start readiness barrier timed out waiting for all peers";
        start_barrier_pending_ = false;
        phase_ = SessionPhase::Disconnected;
        return;
    }
    if (!local_start_ready_) {
        return;
    }
    for (const auto& [pid, peer] : peers_) {
        if (peer.dropped) {
            continue;
        }
        if (!peer.start_ready) {
            return;
        }
        std::string mismatch;
        if (peer.start_rules_digest != local_start_rules_digest_) {
            mismatch = "rules";
        } else if (peer.start_map_digest != local_start_map_digest_) {
            mismatch = "map";
        } else if (peer.start_turn0_hash != local_start_turn0_hash_) {
            mismatch = "turn0_world_hash";
        }
        if (!mismatch.empty()) {
            char hbuf[96];
            if (mismatch == "turn0_world_hash") {
                std::snprintf(hbuf, sizeof(hbuf), " local=0x%016llx remote=0x%016llx",
                              static_cast<unsigned long long>(local_start_turn0_hash_),
                              static_cast<unsigned long long>(peer.start_turn0_hash));
            } else {
                hbuf[0] = '\0';
            }
            last_error_ = "Start mismatch with " + peer.name + " (" + mismatch + hbuf + ")";
            push_system_chat(now_ms, last_error_);
            // Notify every connected peer immediately so clients never stay stranded in-game
            // seeing "MP OK" after the host aborts a mismatched start!
            if (transport_ && transport_->is_open()) {
                WireWriter w;
                w.u32(local_peer_id_);
                w.u8(local_seat_);
                w.str(last_error_.substr(0, 220));
                for (const auto& [opid, opeer] : peers_) {
                    if (!opeer.dropped) {
                        send_raw(opeer.endpoint, Channel::Telemetry, MsgType::LeaveNotice, 0, 0, 0,
                                 w.data());
                    }
                }
            }
            if (advertiser_) {
                advertiser_->stop();
                advertiser_.reset();
            }
            start_barrier_pending_ = false;
            phase_ = SessionPhase::Disconnected;
            return;
        }
    }
    start_barrier_pending_ = false;
    last_turn_emit_ms_ = now_ms;
}

void MpSession::report_turn0_ready(std::uint64_t rules_digest, std::uint64_t map_digest,
                                   std::uint64_t turn0_hash, bool ok, std::string error) {
    if (is_host_) {
        if (!ok) {
            last_error_ = "Host world creation failed: " + error;
            start_barrier_pending_ = false;
            phase_ = SessionPhase::Disconnected;
            return;
        }
        local_start_ready_ = true;
        local_start_rules_digest_ = rules_digest;
        local_start_map_digest_ = map_digest;
        local_start_turn0_hash_ = turn0_hash;
        local_hashes_[0] = turn0_hash;
        host_check_start_barrier(last_now_ms_);
    } else if (auto it = peers_.find(1); it != peers_.end()) {
        if (!ok) {
            last_error_ = "World creation failed: " + error;
        } else {
            local_hashes_[0] = turn0_hash;
        }
        WireWriter w;
        w.u64(rules_digest);
        w.u64(map_digest);
        w.u64(turn0_hash);
        w.u8(ok ? 1u : 0u);
        w.str(error.substr(0, 200));
        enqueue_ch0(it->second, MsgType::StartReady, w.take());
        if (!ok) {
            phase_ = SessionPhase::Disconnected;
        }
    }
}

void MpSession::report_simulation_fault(std::string reason) {
    last_error_ = "Simulation fault: " + reason;
    push_system_chat(last_now_ms_, last_error_);
    ready_turns_.clear();
    rx_future_turns_.clear();
    start_barrier_pending_ = false;
    migration_barrier_until_ms_ = 0u;
    phase_ = SessionPhase::Disconnected;
}

bool MpSession::recovery_pending() const {
    if (phase_ == SessionPhase::Connecting || phase_ == SessionPhase::CatchingUp ||
        phase_ == SessionPhase::Resyncing || rx_snapshot_ || pending_snapshot_ ||
        pending_activation_turn_ || start_barrier_pending_ || is_migrating() ||
        awaiting_command_progress_) {
        return true;
    }
    for (const auto& [id, p] : peers_) {
        if (p.dropped) {
            continue;
        }
        if (p.awaiting_host_sync_ack || p.catching_up || p.needs_resync ||
            p.pending_jip_verify_turn != 0 || p.awaiting_capture || p.awaiting_snapshot_ack ||
            p.tx_snapshot || p.ch1.pending_queue_size() || p.ch1.unacked_count() ||
            p.ch0.has_pending(MsgType::CommandProgress) || p.ch0.has_pending(MsgType::HostSyncAck) ||
            p.ch0.has_pending(MsgType::SnapshotAck) ||
            p.ch0.has_pending(MsgType::JoinHashVerify) || p.ch0.has_pending(MsgType::SeatActivation) ||
            p.ch0.has_pending(MsgType::DesyncNotice) || p.ch0.has_pending(MsgType::TurnResendReq)) {
            return true;
        }
    }
    return false;
}

bool MpSession::commands_pending() const {
    if (!unacked_local_cmds_.empty() || !scheduled_cmds_.empty() || !scheduled_seat_events_.empty()) {
        return true;
    }
    for (auto it = turn_history_.upper_bound(executed_turn_); it != turn_history_.end(); ++it) {
        if (!it->second.entries.empty() || !it->second.seat_events.empty()) {
            return true;
        }
    }
    return false;
}

std::optional<AuthoritativeTurn> MpSession::poll_ready_turn() {
    if (rx_snapshot_ || pending_snapshot_ || phase_ == SessionPhase::Resyncing ||
        (phase_ == SessionPhase::CatchingUp && committed_recovery_gen_ != local_recovery_gen_) ||
        ready_turns_.empty()) {
        return std::nullopt;
    }
    AuthoritativeTurn t = std::move(ready_turns_.front());
    ready_turns_.pop_front();
    return t;
}

bool MpSession::needs_hash_for_turn(std::uint64_t turn) const {
    if (tuning_.hash_every_turns > 0 && (turn % tuning_.hash_every_turns) == 0) {
        return true;
    }
    if (!is_host_ && phase_ == SessionPhase::CatchingUp && turn >= current_turn_) {
        return true;
    }
    if (is_host_) {
        for (const auto& [pid, peer] : peers_) {
            if (!peer.dropped && (peer.catching_up || peer.needs_resync)) {
                return true;
            }
        }
    }
    return false;
}

void MpSession::report_turn_executed(std::uint64_t turn, std::optional<std::uint64_t> state_hash) {
    executed_turn_ = turn;
    if (const auto it = turn_history_.find(turn); it != turn_history_.end()) {
        record_command_receipts(it->second);
    }
    if (is_host_ && !capture_receipts_.empty()) {
        const bool capturing = std::any_of(peers_.begin(), peers_.end(), [](const auto& p) {
            return !p.second.dropped && p.second.awaiting_capture.has_value();
        });
        if (capturing) {
            capture_receipts_[turn] = executed_receipts_;
            while (capture_receipts_.size() > tuning_.max_jip_pin_turns) {
                capture_receipts_.erase(capture_receipts_.begin());
            }
        } else {
            capture_receipts_.clear();
        }
    }
    if (state_hash.has_value()) {
        local_hashes_[turn] = *state_hash;
        trim_local_hashes();
    }
    if (local_seat_ < seats_.size()) {
        seats_[local_seat_].last_executed_turn = turn;
        if (is_host_ && state_hash.has_value()) {
            seats_[local_seat_].last_verified_turn =
                std::max(seats_[local_seat_].last_verified_turn, turn);
        }
    }
    // Complete deferred JIP activation strictly at the scheduled activation turn (N3).
    if (!is_host_ && pending_activation_turn_.has_value() && turn >= *pending_activation_turn_) {
        phase_ = SessionPhase::Playing;
        recovery_started_ms_ = 0;
    last_rx_snapshot_progress_ms_ = 0;
        pending_activation_turn_.reset();
    }

    if (is_host_) {
        if (state_hash.has_value()) {
            for (auto& [pid, peer] : peers_) {
                if (!peer.dropped && peer.catching_up && peer.pending_jip_verify_turn != 0u) {
                    host_try_complete_jip_verify(peer, last_now_ms_);
                }
            }
            if (tuning_.hash_every_turns > 0 && (turn % tuning_.hash_every_turns) == 0) {
                host_check_desync(turn, last_now_ms_);
            }
        }
    } else if (auto it = peers_.find(1); it != peers_.end()) {
        if (state_hash.has_value() && phase_ == SessionPhase::CatchingUp &&
            !pending_activation_turn_.has_value() && turn >= current_turn_) {
            // One-shot JoinHashVerify per recovery_gen (retry only if unanswered for >2s).
            if (verify_sent_gen_ != local_recovery_gen_ || last_now_ms_ >= verify_sent_ms_ + 2000u) {
                verify_sent_gen_ = local_recovery_gen_;
                verify_sent_ms_ = last_now_ms_;
                WireWriter w;
                w.u64(turn);
                w.u64(*state_hash);
                w.u32(local_recovery_gen_);
                enqueue_ch0(it->second, MsgType::JoinHashVerify, w.take());
            }
        } else if (phase_ == SessionPhase::Playing && !rx_snapshot_ && !pending_snapshot_ &&
                   state_hash.has_value() && tuning_.hash_every_turns > 0 &&
                   (turn % tuning_.hash_every_turns) == 0) {
            WireWriter w;
            w.u64(turn);
            w.u64(*state_hash);
            w.u32(committed_recovery_gen_);
            send_raw(it->second.endpoint, Channel::Telemetry, MsgType::HashReport, 0, 0, 0,
                     w.data());
        }
    }
}

void MpSession::push_system_chat(std::uint64_t now_ms, std::string text) {
    push_chat(ChatMessage{now_ms, 0xFF, "System", std::move(text)});
}

void MpSession::push_chat(ChatMessage msg) {
    chat_log_.push_back(msg);
    while (chat_log_.size() > 64) {
        chat_log_.pop_front();
    }
    if (cb_.on_chat) {
        cb_.on_chat(msg);
    }
}

// --- Serialization helpers ---

std::vector<std::uint8_t> MpSession::encode_lobby_state() const {
    WireWriter w;
    w.u8(host_seat_);
    w.str(config_.host_name);
    w.u8(static_cast<std::uint8_t>(config_.map_mode));
    w.str(config_.scenario_rel);
    w.u32(config_.map_seed);
    w.u8(config_.max_players);
    w.u8(config_.map_size);
    w.u8(config_.island_size);
    w.u8(config_.island_qty);
    w.u8(static_cast<std::uint8_t>(config_.start_mode));
    w.u8(static_cast<std::uint8_t>(config_.pirates));
    w.u8(config_.enhanced_rules ? 1u : 0u);
    w.u8(config_.allow_jip ? 1u : 0u);

    w.u8(static_cast<std::uint8_t>(seats_.size()));
    for (const auto& s : seats_) {
        w.u8(s.seat_index);
        w.u8(static_cast<std::uint8_t>(s.kind));
        w.u32(s.peer_id);
        w.str(s.name);
        w.u8(s.colour);
        w.u8(s.ready ? 1u : 0u);
        w.u8(s.connected ? 1u : 0u);
        w.u8(s.ai_takeover ? 1u : 0u);
        w.u32(s.ping_ms);
        // Share peer endpoint for deterministic host migration
        Endpoint ep{};
        if (auto it = seat_endpoints_.find(s.seat_index); it != seat_endpoints_.end()) {
            ep = it->second;
        }
        w.u32(ep.ip);
        w.u16(ep.port);
    }
    // Trailing v1.1 / v3 extension fields
    w.u8(config_.resources);
    w.u32(static_cast<std::uint32_t>(std::max<std::int64_t>(0, config_.starting_gold)));
    w.u8(config_.sandbox_mode ? 1u : 0u);
    w.u8(config_.ai_mode);
    w.u8(config_.ai_subsidy ? 1u : 0u);
    // Trailing v4 fields (N4, §7.3, C1): epoch, speed, pause, per-seat player_id/sync/verified turns
    w.u16(epoch_);
    w.u32(speed_percent_);
    w.u8(paused_ ? 1u : 0u);
    for (const auto& s : seats_) {
        w.u32(s.player_id != 0u ? s.player_id : static_cast<std::uint32_t>(s.seat_index + 1u));
        w.u8(s.synced ? 1u : 0u);
        w.u64(s.last_executed_turn);
        w.u64(s.last_verified_turn);
    }
    // Trailing v5 field: optional any-side building road access rule
    w.u8(config_.any_side_road_access ? 1u : 0u);
    // Trailing v6 field: optional La Golondrina construction
    w.u8(config_.allow_golondrina ? 1u : 0u);
    // Trailing v7 field: 4-stage wildlife density multiplier (0..3, default 1=Faithful)
    w.u8(config_.wildlife_density <= 3u ? config_.wildlife_density : 1u);
    // Trailing v8 fields: accidents and the demolition refund
    w.u8(config_.gameplay.fires);
    w.u8(config_.gameplay.droughts);
    w.u8(config_.gameplay.demolish_refund);
    // Trailing v9 fields: choices for a generated world
    w.u8(config_.choices.ai_difficulty);
    w.u8(config_.choices.prices);
    w.u8(config_.choices.endless_ore);
    return w.take();
}

bool MpSession::decode_lobby_state(std::span<const std::uint8_t> payload) {
    WireReader r(payload);
    host_seat_ = r.u8();
    config_.host_name = r.str(64);
    config_.map_mode = static_cast<MapMode>(r.u8());
    config_.scenario_rel = r.str(128);
    config_.map_seed = r.u32();
    config_.max_players = r.u8();
    config_.map_size = r.u8();
    config_.island_size = r.u8();
    config_.island_qty = r.u8();
    config_.start_mode = static_cast<StartMode>(r.u8());
    config_.pirates = static_cast<PirateLevel>(r.u8());
    config_.enhanced_rules = r.u8() != 0;
    config_.allow_jip = r.u8() != 0;

    const std::uint8_t n = r.u8();
    if (!r.ok() || n > kMaxLobbySeats) {
        return false;
    }
    std::vector<LobbySeat> next(n);
    std::map<std::uint8_t, Endpoint> next_eps;
    for (std::uint8_t i = 0; i < n; ++i) {
        auto& s = next[i];
        s.seat_index = r.u8();
        if (!r.ok() || s.seat_index != i || s.seat_index >= kMaxLobbySeats) {
            return false;
        }
        s.kind = static_cast<SeatKind>(r.u8());
        s.peer_id = r.u32();
        s.name = r.str(64);
        s.colour = r.u8();
        s.ready = r.u8() != 0;
        s.connected = r.u8() != 0;
        s.ai_takeover = r.u8() != 0;
        s.ping_ms = r.u32();
        const std::uint32_t ip = r.u32();
        const std::uint16_t port = r.u16();
        if (port != 0) {
            next_eps[s.seat_index] = Endpoint{ip, port};
        }
    }
    if (!r.ok()) {
        return false;
    }
    if (r.remaining() >= 6) {
        config_.resources = r.u8();
        config_.starting_gold = static_cast<std::int64_t>(r.u32());
        config_.sandbox_mode = r.u8() != 0;
    } else {
        config_.resources = 1;
        config_.starting_gold = 10000;
        config_.sandbox_mode = false;
    }
    if (r.remaining() >= 2) {
        config_.ai_mode = r.u8() != 0 ? 1u : 0u;
        config_.ai_subsidy = r.u8() != 0;
    } else {
        config_.ai_mode = 0u;
        config_.ai_subsidy = true;
    }
    if (r.remaining() >= 7u + static_cast<std::size_t>(n) * 21u) {
        const std::uint16_t remote_epoch = r.u16();
        if (remote_epoch > epoch_) {
            epoch_ = remote_epoch;
        }
        speed_percent_ = r.u32();
        paused_ = r.u8() != 0;
        for (std::uint8_t i = 0; i < n; ++i) {
            next[i].player_id = r.u32();
            next[i].synced = r.u8() != 0;
            next[i].last_executed_turn = r.u64();
            next[i].last_verified_turn = r.u64();
        }
        config_.any_side_road_access = r.remaining() >= 1u && r.u8() != 0;
        config_.allow_golondrina = r.remaining() >= 1u && r.u8() != 0;
        if (r.remaining() >= 1u) {
            const std::uint8_t wd = r.u8();
            config_.wildlife_density = wd <= 3u ? wd : 1u;
        } else {
            config_.wildlife_density = 1u;
        }
        config_.gameplay = {};
        if (r.remaining() >= 3u) {
            sim::GameplayRules g;
            g.fires = r.u8();
            g.droughts = r.u8();
            g.demolish_refund = r.u8();
            if (g.valid()) {
                config_.gameplay = g;
            }
        }
        config_.choices = {};
        if (r.remaining() >= 3u) {
            sim::WorldChoices ch;
            ch.ai_difficulty = r.u8();
            ch.prices = r.u8();
            ch.endless_ore = r.u8();
            if (ch.valid()) {
                config_.choices = ch;
            }
        }
    } else {
        config_.gameplay = {};
        config_.choices = {};
        config_.any_side_road_access = false;
        config_.allow_golondrina = false;
        config_.wildlife_density = 1u;
        for (std::uint8_t i = 0; i < n; ++i) {
            next[i].player_id = static_cast<std::uint32_t>(next[i].seat_index + 1u);
        }
    }
    if (!r.ok()) {
        return false;
    }
    seats_ = std::move(next);
    seat_endpoints_ = std::move(next_eps);
    return true;
}

std::vector<std::uint8_t> MpSession::encode_turn_bundle(const AuthoritativeTurn& t) {
    WireWriter w;
    w.u64(t.turn);
    w.u32(t.step_ms);
    w.u8(t.paused ? 1u : 0u);
    // Filter out any unencodable entries upfront so count, entries, and client_seqs always align.
    std::vector<std::pair<std::vector<std::uint8_t>, CommandReceipt>> enc_entries;
    enc_entries.reserve(t.entries.size());
    for (std::size_t i = 0; i < t.entries.size(); ++i) {
        if (auto enc = sim::encode_turn_entry(t.entries[i]); enc.ok() && !enc.value().empty()) {
            const std::uint32_t cseq =
                i < t.entry_client_seqs.size() ? t.entry_client_seqs[i] : 0u;
            const auto pid = i < t.entry_client_peer_ids.size() ? t.entry_client_peer_ids[i] : 0u;
            enc_entries.emplace_back(std::move(enc).value(), CommandReceipt{pid, cseq});
        }
    }
    w.u16(static_cast<std::uint16_t>(enc_entries.size()));
    for (const auto& [bytes, cseq] : enc_entries) {
        (void)cseq;
        w.bytes(bytes);
    }
    w.u8(static_cast<std::uint8_t>(t.seat_events.size()));
    for (const auto& ev : t.seat_events) {
        w.u8(static_cast<std::uint8_t>(ev.kind));
        w.u8(ev.seat);
        w.u32(ev.peer_id);
    }
    // Trailing client command seqs (parallel to entries) for exact unacked command matching
    for (const auto& [bytes, receipt] : enc_entries) {
        (void)bytes;
        w.u32(receipt.seq);
        w.u32(receipt.peer_id);
    }
    // Adaptive MP turn pacing metadata (turn_interval_ms, target_speed_percent).
    w.u16(static_cast<std::uint16_t>(std::clamp<std::uint32_t>(t.turn_interval_ms, 20u, 1000u)));
    w.u16(static_cast<std::uint16_t>(std::min<std::uint32_t>(t.target_speed_percent, 1000u)));
    return w.take();
}

std::optional<AuthoritativeTurn> MpSession::decode_turn_bundle(std::span<const std::uint8_t> p) {
    WireReader r(p);
    AuthoritativeTurn t;
    t.turn = r.u64();
    t.step_ms = r.u32();
    t.paused = r.u8() != 0;
    const std::uint16_t n_entries = r.u16();
    if (!r.ok() || n_entries > kMaxTurnEntries) {
        return std::nullopt;
    }
    t.entries.reserve(n_entries);
    for (std::uint16_t i = 0; i < n_entries; ++i) {
        const auto raw = r.bytes(kMaxCh0ReassembledBytes);
        if (!r.ok() || raw.empty()) {
            return std::nullopt;
        }
        auto dec = sim::decode_turn_entry(raw);
        if (!dec) {
            return std::nullopt;
        }
        t.entries.push_back(std::move(dec).value());
    }
    const std::uint8_t n_ev = r.u8();
    if (!r.ok() || n_ev > kMaxTurnSeatEvents) {
        return std::nullopt;
    }
    t.seat_events.reserve(n_ev);
    for (std::uint8_t i = 0; i < n_ev; ++i) {
        SeatEvent ev;
        ev.kind = static_cast<SeatEventKind>(r.u8());
        ev.seat = r.u8();
        ev.peer_id = r.u32();
        t.seat_events.push_back(ev);
    }
    if (!r.ok()) {
        return std::nullopt;
    }
    const std::size_t expected_base = t.entries.size() * 8u;
    if (r.remaining() != expected_base && r.remaining() != expected_base + 4u) {
        return std::nullopt;
    }
    t.entry_client_seqs.reserve(t.entries.size());
    t.entry_client_peer_ids.reserve(t.entries.size());
    for (std::size_t i = 0; i < t.entries.size(); ++i) {
        t.entry_client_seqs.push_back(r.u32());
        t.entry_client_peer_ids.push_back(r.u32());
    }
    if (r.remaining() == 4u) {
        const std::uint16_t iv = r.u16();
        const std::uint16_t tgt = r.u16();
        if (!r.ok()) {
            return std::nullopt;
        }
        t.turn_interval_ms = iv >= 20u ? iv : 100u;
        t.target_speed_percent = tgt;
    } else {
        t.turn_interval_ms = 100u;
        t.target_speed_percent = 0u;
    }
    return t;
}

} // namespace anno::net
