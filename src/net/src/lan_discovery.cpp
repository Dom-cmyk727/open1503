#include <algorithm>

#include <anno/net/lan_discovery.hpp>

namespace anno::net {

namespace {

constexpr std::uint64_t kBroadcastIntervalMs = 1000;
constexpr std::uint64_t kListingExpireMs = 5000;

} // namespace

LanAdvertiser::LanAdvertiser(std::unique_ptr<ITransport> transport)
    : transport_(transport ? std::move(transport) : std::make_unique<UdpTransport>()) {}

bool LanAdvertiser::start(std::uint16_t discovery_port) {
    discovery_port_ = discovery_port;
    active_ = transport_->bind(discovery_port_, /*enable_broadcast=*/true);
    if (!active_) {
        // Fallback to ephemeral port (e.g. second host on same machine) — still broadcasts!
        active_ = transport_->bind(0, /*enable_broadcast=*/true);
    }
    last_broadcast_ms_ = 0;
    return active_;
}

void LanAdvertiser::stop() {
    active_ = false;
    if (transport_) {
        transport_->close();
    }
}

void LanAdvertiser::update_info(const LanGameListing& info) { info_ = info; }

std::vector<std::uint8_t> LanAdvertiser::build_advertise_packet() const {
    WireWriter w;
    w.u32(info_.session_id);
    w.u16(info_.host_endpoint.port);
    w.str(info_.host_name);
    w.str(info_.map_name);
    w.u8(info_.current_players);
    w.u8(info_.max_players);
    w.u8(info_.in_progress ? 1u : 0u);
    w.u8(info_.enhanced_rules ? 1u : 0u);
    PacketHeader h;
    h.session_id = info_.session_id;
    h.channel = Channel::Telemetry;
    h.msg_type = MsgType::LanAdvertise;
    return encode_packet(h, w.data());
}

void LanAdvertiser::poll(std::uint64_t now_ms) {
    if (!active_ || !transport_) {
        return;
    }
    Endpoint from;
    std::vector<std::uint8_t> raw;
    while (transport_->recv(from, raw)) {
        auto pkt = decode_packet(raw);
        if (pkt && pkt.value().header.msg_type == MsgType::LanProbe) {
            const auto reply = build_advertise_packet();
            (void)transport_->send(from, reply);
        }
    }
    if (last_broadcast_ms_ == 0 || now_ms >= last_broadcast_ms_ + kBroadcastIntervalMs) {
        last_broadcast_ms_ = now_ms;
        const auto adv = build_advertise_packet();
        (void)transport_->send(Endpoint::broadcast(discovery_port_), adv);
        (void)transport_->send(Endpoint::loopback(discovery_port_), adv);
    }
}

LanBrowser::LanBrowser(std::unique_ptr<ITransport> transport)
    : transport_(transport ? std::move(transport) : std::make_unique<UdpTransport>()) {}

bool LanBrowser::start(std::uint16_t discovery_port) {
    discovery_port_ = discovery_port;
    // Bind ephemeral port so multiple browsers + host can coexist on the same Windows PC.
    active_ = transport_->bind(0, /*enable_broadcast=*/true);
    last_probe_ms_ = 0;
    games_.clear();
    return active_;
}

void LanBrowser::stop() {
    active_ = false;
    if (transport_) {
        transport_->close();
    }
    games_.clear();
}

void LanBrowser::send_probe(std::uint64_t now_ms) {
    if (!active_ || !transport_) {
        return;
    }
    last_probe_ms_ = now_ms;
    WireWriter w;
    w.u64(now_ms);
    PacketHeader h;
    h.channel = Channel::Telemetry;
    h.msg_type = MsgType::LanProbe;
    const auto pkt = encode_packet(h, w.data());
    (void)transport_->send(Endpoint::broadcast(discovery_port_), pkt);
    (void)transport_->send(Endpoint::loopback(discovery_port_), pkt);
}

void LanBrowser::poll(std::uint64_t now_ms) {
    if (!active_ || !transport_) {
        return;
    }
    if (last_probe_ms_ == 0 || now_ms >= last_probe_ms_ + kBroadcastIntervalMs) {
        send_probe(now_ms);
    }
    Endpoint from;
    std::vector<std::uint8_t> raw;
    while (transport_->recv(from, raw)) {
        auto pkt = decode_packet(raw);
        if (!pkt || pkt.value().header.msg_type != MsgType::LanAdvertise) {
            continue;
        }
        WireReader r(pkt.value().payload);
        LanGameListing entry;
        entry.session_id = r.u32();
        const std::uint16_t game_port = r.u16();
        entry.host_endpoint = Endpoint{from.ip, game_port};
        entry.host_name = r.str(64);
        entry.map_name = r.str(128);
        entry.current_players = r.u8();
        entry.max_players = r.u8();
        entry.in_progress = r.u8() != 0;
        entry.enhanced_rules = r.u8() != 0;
        if (!r.ok()) {
            continue;
        }
        entry.last_seen_ms = now_ms;
        entry.ping_ms = static_cast<std::uint32_t>(
            now_ms >= last_probe_ms_ ? std::min<std::uint64_t>(now_ms - last_probe_ms_, 999) : 0);

        bool updated = false;
        constexpr std::uint32_t kLoopbackIp = 0x7F000001u;
        for (auto& g : games_) {
            const bool same_session =
                (entry.session_id != 0u && g.session_id == entry.session_id);
            if (same_session || (g.session_id == entry.session_id &&
                                 g.host_endpoint == entry.host_endpoint)) {
                // Deduplicate loopback (127.0.0.1) vs LAN IP for the same hosted lobby, preferring LAN IP
                const Endpoint keep_ep =
                    (g.host_endpoint.ip != kLoopbackIp && entry.host_endpoint.ip == kLoopbackIp)
                        ? g.host_endpoint
                        : entry.host_endpoint;
                g = entry;
                g.host_endpoint = keep_ep;
                updated = true;
                break;
            }
        }
        if (!updated) {
            games_.push_back(std::move(entry));
        }
    }
    games_.erase(std::remove_if(games_.begin(), games_.end(),
                                [now_ms](const LanGameListing& g) {
                                    return now_ms > g.last_seen_ms + kListingExpireMs;
                                }),
                 games_.end());
}

} // namespace anno::net
