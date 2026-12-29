// OPEN1503 Multiplayer Session: Lobby, Deterministic Lockstep, Continuous Desync Auto-Resync,
// Join-In-Progress, Drop Resilience + AI Takeover, Deterministic Host Migration, and Chat.
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <anno/formats/result.hpp>
#include <anno/net/lan_discovery.hpp>
#include <anno/net/protocol.hpp>
#include <anno/net/transport.hpp>
#include <anno/sim/gameplay_rules.hpp>
#include <anno/sim/command.hpp>
#include <anno/sim/hash_tree.hpp>

namespace anno::net {

inline constexpr std::uint32_t kMaxLobbySeats = 12;
inline constexpr std::uint8_t kNumLobbyColours = 12;
inline constexpr std::size_t kMaxTurnEntries = 1024;
inline constexpr std::size_t kMaxTurnSeatEvents = 32;
inline constexpr std::size_t kMaxTurnBundleBytes = 480u * 1024u;

// Bump when deterministic gameplay changes, even if packet and save formats stay compatible.
// The game driver checks this on join (including JIP) and in the Turn-0 rules digest.
inline constexpr std::uint64_t kGameplayRevision = 0x1503A015u; // upstream's 0x1503E010 at 6e70839, the doorsteps of hunters, GameplayRules, WorldChoices

/// Edition-neutral simulation identity checked during handshake (ADR 0005 / ADR 0006).
struct ContentIdentity {
    std::uint64_t registry_digest = 0;
    std::uint64_t walk_tables_digest = 0;
    std::uint64_t rules_digest = 0;
    std::uint32_t state_hash_version = 0;
    std::uint64_t map_digest = 0;

    friend bool operator==(const ContentIdentity&, const ContentIdentity&) = default;
    [[nodiscard]] std::string describe_mismatch(const ContentIdentity& other) const;
};

enum class SeatKind : std::uint8_t { Open = 0, Human = 1, Ai = 2 };
enum class MapMode : std::uint8_t { GeneratedEndless = 0, AuthoredScenario = 1 };
enum class StartMode : std::uint8_t { Spread = 0, Together = 1 };
enum class PirateLevel : std::uint8_t { None = 0, Mild = 1, Aggressive = 2 };

struct LobbySeat {
    std::uint8_t seat_index = 0; // 0..11 -> canonical sim player slot (player_id or seat_index + 1)
    std::uint32_t player_id = 0; // explicit sim PlayerId (0 = default seat_index + 1)
    SeatKind kind = SeatKind::Open;
    std::uint32_t peer_id = 0; // 0 if Open or AI
    std::string name;
    std::uint8_t colour = 0; // 0..11
    bool ready = false;
    bool connected = false;
    bool ai_takeover = false; // dropped human temporarily driven by deterministic in-sim AI
    std::uint32_t ping_ms = 0;
    std::uint64_t last_executed_turn = 0;
    std::uint64_t last_verified_turn = 0;
    bool synced = true;
};

struct LobbyConfig {
    std::string host_name = "OPEN1503 Host";
    MapMode map_mode = MapMode::GeneratedEndless;
    std::string scenario_rel; // when AuthoredScenario
    std::uint32_t map_seed = 1503;
    std::uint8_t max_players = 5; // 2..12 (5-player LAN ready by default)
    std::uint8_t map_size = 1;    // 0=Small, 1=Medium, 2=Large, 3=Huge
    std::uint8_t island_size = 1; // 0=Small, 1=Medium, 2=Large, 3=Huge
    std::uint8_t island_qty = 1;  // 0=Few, 1=Normal, 2=Many
    std::uint8_t resources = 1;   // 0=Scarce, 1=Regular (HE default), 2=Plenty
    StartMode start_mode = StartMode::Spread;
    PirateLevel pirates = PirateLevel::Mild;
    std::int64_t starting_gold = 40000;
    bool enhanced_rules = true; // default ON per OPEN1503 Enhanced Mode
    bool allow_jip = true;
    bool sandbox_mode = false;
    std::uint8_t ai_mode = 1; // 0=Classic, 1=Improved (default flipped after Phase A gate)
    bool ai_subsidy = false;  // AI gold bonus (handicap; off by default after Phase C gate)
    bool any_side_road_access = false; // Connect roads to any side of production buildings
    bool allow_golondrina = false; // Allow construction of the optional fast trader
    std::uint8_t wildlife_density = 1; // 0=Less, 1=Faithful (default), 2=More, 3=Very High
    sim::GameplayRules gameplay; // accidents and the demolition refund
    sim::WorldChoices choices;   // AI difficulty, price level, ore (generated worlds)
};

struct ChatMessage {
    std::uint64_t timestamp_ms = 0;
    std::uint8_t sender_seat = 0xFF; // 0xFF = system notice
    std::string sender_name;
    std::string text;
};

enum class SeatEventKind : std::uint8_t {
    ActivateHuman = 1,
    SetAiTakeover = 2,
    ReleaseAiTakeover = 3,
    HostChanged = 4,
};

struct SeatEvent {
    SeatEventKind kind = SeatEventKind::ActivateHuman;
    std::uint8_t seat = 0;
    std::uint32_t peer_id = 0;
};

/// One authoritative lockstep turn delivered to the simulation runner.
struct AuthoritativeTurn {
    std::uint64_t turn = 0;
    std::uint32_t step_ms = 10;
    std::uint32_t turn_interval_ms = 100;
    std::uint32_t target_speed_percent = 0;
    bool paused = false;
    std::vector<sim::TurnEntry> entries;
    std::vector<std::uint32_t> entry_client_seqs; // parallel to entries (0 for host/unspecified)
    std::vector<std::uint32_t> entry_client_peer_ids; // identity survives seat reuse
    std::vector<SeatEvent> seat_events;
};

/// A received full-world snapshot (from desync auto-resync or join-in-progress).
/// Remains staged (without advancing executed_turn_ or ready_turns_) until the application calls
/// `commit_snapshot()` after successful load/hash/scene validation, or `reject_snapshot()` on error.
struct ReceivedSnapshot {
    // Opaque local staging handle. Wire snapshot IDs can repeat after migration.
    std::uint32_t snapshot_id = 0;
    std::uint32_t recovery_gen = 0;
    std::uint64_t turn = 0;
    std::uint64_t expected_hash = 0;
    bool is_jip = false;
    bool is_compressed = false; // true when returned via poll_compressed_snapshot()
    std::vector<std::uint8_t> save_bytes;
};

enum class SessionPhase : std::uint8_t {
    Idle = 0,
    Connecting = 1,
    Lobby = 2,
    CatchingUp = 3, // Join-in-progress downloading/replaying to live turn
    Playing = 4,
    Resyncing = 5,
    Disconnected = 6,
};

struct SessionTuning {
    std::uint64_t turn_interval_ms = 100;
    std::uint64_t command_delay_turns = 1;
    std::uint64_t hash_every_turns = 25;
    std::uint64_t ping_interval_ms = 1000;
    std::uint64_t host_timeout_ms = 10000;
    std::uint64_t client_grace_ms = 15000;
    std::size_t max_turn_history = 600; // 60 seconds rolling turn buffer
    std::size_t max_jip_pin_turns = 4096;
    std::uint64_t max_client_lag_turns = 25; // backpressure threshold (~2.5s behind host)
    std::uint64_t max_table_stall_ms = 500;  // cap whole-table stall before letting healthy peers run
    std::uint32_t max_turns_per_tick = 4;    // cap catch-up burst after host stall/alt-tab
    bool adaptive_command_delay = true;      // monotonic RTT-based delay (command_delay..6 turns)
    bool adaptive_speed_governor = true;     // smoothly pace step_ms when a peer CPU nears budget
    bool fast_lan_turns_at_4x = true;        // use 50ms turn cadence at 4x when all peers RTT < 60ms
    std::uint64_t recovery_timeout_ms = 60000;
    std::uint8_t max_recovery_retries = 3;
    std::size_t max_concurrent_snapshot_transfers = 2; // 0 = unlimited; queues extra JIP/resyncs
    std::uint64_t hash_stale_ms = 15000;     // mark peer unverified when hash reports go stale
    bool require_start_barrier = false;      // wait for all peers' Turn-0 digest/hash before turn 1
    std::uint64_t start_barrier_timeout_ms = 15000;
};

struct MpCallbacks {
    /// Called on host when a snapshot is needed for resync or join-in-progress (sync fallback).
    std::function<std::vector<std::uint8_t>()> capture_save;
    /// Optional non-blocking async snapshot request on host: when set, host defers compression
    /// off-thread and later calls `MpSession::submit_async_snapshot(...)` at a turn boundary.
    /// Keep capture_id with each target, even when sharing one compression job across peers.
    std::function<void(std::uint32_t peer_id, std::uint64_t snap_turn, std::uint64_t snap_hash,
                       bool is_jip, std::uint64_t capture_id)>
        request_async_snapshot;
    /// Optional: capture hierarchical hash tree for desync diagnostics.
    std::function<sim::HashTree()> capture_hash_tree;
    /// Called when the match transitions from Lobby -> Playing (both host and clients).
    std::function<void(const LobbyConfig&, const std::vector<LobbySeat>&, std::uint8_t local_seat)>
        on_game_start;
    /// Called on system/chat notices.
    std::function<void(const ChatMessage&)> on_chat;
};

/// Unified Host / Client multiplayer session controller.
class MpSession {
  public:
    explicit MpSession(std::unique_ptr<ITransport> transport = nullptr,
                       SessionTuning tuning = {});
    ~MpSession();
    MpSession(const MpSession&) = delete;
    MpSession& operator=(const MpSession&) = delete;

    void set_callbacks(MpCallbacks cb) { cb_ = std::move(cb); }
    void set_content_identity(const ContentIdentity& id) { content_id_ = id; }

    /// Host a new session on `port` (0 = ephemeral). Optionally advertises on LAN.
    [[nodiscard]] formats::Result<std::uint16_t, std::string>
    host(std::uint16_t port, const LobbyConfig& config, std::string player_name,
         bool advertise_lan = true, std::uint16_t discovery_port = kDefaultDiscoveryPort);

    /// Join an existing session (Lobby OR Join-In-Progress!).
    [[nodiscard]] formats::Result<bool, std::string>
    join(const Endpoint& host_ep, std::string player_name, std::uint16_t local_port = 0);

    void disconnect();

    /// Advance network I/O, timers, turn emission, resync, JIP, and host migration.
    void tick(std::uint64_t now_ms);

    // --- Lobby actions ---
    void set_local_ready(bool ready);
    void set_local_colour(std::uint8_t colour);
    void set_local_name(std::string_view name);
    void set_seat_kind(std::uint8_t seat, SeatKind kind); // host only
    void update_config(const LobbyConfig& config);        // host only
    void send_chat(std::string_view text);
    [[nodiscard]] formats::Result<bool, std::string> start_game(); // host only
    [[nodiscard]] static std::string sanitize_name(std::string_view name);

    // --- In-game actions ---
    /// Returns true if accepted/queued; false if rejected (not Playing, pending snapshot, unencodable,
    /// or over wire bundle budget).
    bool submit_command(sim::Body body);
    void request_pause(bool paused);         // host only (or forwarded to host)
    void request_speed(std::uint32_t pct);   // 50, 100, 200, 400
    /// Reports wall-clock duration (ms) of one 20ms sim advance for the adaptive speed governor.
    void report_local_advance_ms(double advance_ms);

    /// Hands a completed snapshot (decompressed) to the application for staging.
    /// Does NOT advance executed_turn_/ready_turns_; caller MUST call `commit_snapshot()` or
    /// `reject_snapshot()` after staging completes.
    [[nodiscard]] std::optional<ReceivedSnapshot> poll_snapshot();
    /// Same as `poll_snapshot()`, but returns the still-compressed payload for off-thread
    /// decompression and world loading (`is_compressed = true`).
    [[nodiscard]] std::optional<ReceivedSnapshot> poll_compressed_snapshot();
    /// Check a completed worker's staging handle before touching the world or render scene.
    [[nodiscard]] bool is_snapshot_current(std::uint32_t snapshot_id) const;
    /// Atomically accepts a staged snapshot after world load, expected-hash check, and scene build.
    bool commit_snapshot(std::uint32_t snapshot_id, std::uint64_t computed_hash);
    /// Rejects a staged snapshot without advancing the committed turn cursor; signals host retry.
    void reject_snapshot(std::uint32_t snapshot_id, std::string reason);

    /// Reports Turn-0 world creation result and content/state digests for the start barrier (N8).
    void report_turn0_ready(std::uint64_t rules_digest, std::uint64_t map_digest,
                            std::uint64_t turn0_hash, bool ok, std::string error = {});
    /// Stops turn progression explicitly on a simulation fault or failed authoritative seat event (N7).
    void report_simulation_fault(std::string reason);

    /// Drains next in-order authoritative turn ready for sim execution.
    [[nodiscard]] std::optional<AuthoritativeTurn> poll_ready_turn();

    /// True when the sim runner should compute and report `state_hash` for `turn`
    /// (hash cadence turn, active JIP catch-up, or pending host snapshot verification).
    [[nodiscard]] bool needs_hash_for_turn(std::uint64_t turn) const;

    /// Called by sim/app immediately after executing `turn` with optional `state_hash`.
    void report_turn_executed(std::uint64_t turn, std::optional<std::uint64_t> state_hash);
    void report_turn_executed(std::uint64_t turn, std::uint64_t state_hash) {
        report_turn_executed(turn, std::optional<std::uint64_t>{state_hash});
    }

    /// Delivers a compressed snapshot produced off-thread for `peer_id` (paired with
    /// `MpCallbacks::request_async_snapshot`). Zero-copy shared blob across concurrent peers.
    /// Both completion paths require the original capture_id. Retries may use the same
    /// peer, turn and hash while paused. Stale and duplicate completions are ignored.
    void submit_async_snapshot(std::uint32_t peer_id, std::uint64_t snap_turn,
                               std::uint64_t snap_hash, bool is_jip,
                               std::shared_ptr<const std::vector<std::uint8_t>> compressed_bytes,
                               std::uint64_t capture_id);
    void submit_async_snapshot(std::uint32_t peer_id, std::uint64_t snap_turn,
                               std::uint64_t snap_hash, bool is_jip,
                               std::vector<std::uint8_t> compressed_bytes, std::uint64_t capture_id);
    /// Reports an off-thread snapshot capture/compression failure so retry/deadline logic runs.
    void fail_async_snapshot(std::uint32_t peer_id, std::string reason, std::uint64_t capture_id);

    /// Sends a non-blocking RFC 5389 STUN Binding Request over the game UDP socket so the host
    /// lobby can display its public IPv4:port for direct internet play.
    void start_stun_probe(std::string_view stun_server = "stun.l.google.com:19302");
    [[nodiscard]] std::optional<Endpoint> public_endpoint() const { return public_endpoint_; }

    /// Milliseconds since last packet received from host (client only; 0 when host or idle).
    [[nodiscard]] std::uint64_t host_silence_ms() const;

    // --- State queries ---
    [[nodiscard]] SessionPhase phase() const { return phase_; }
    [[nodiscard]] bool is_host() const { return is_host_; }
    [[nodiscard]] std::uint8_t local_seat() const { return local_seat_; }
    [[nodiscard]] std::uint8_t host_seat() const { return host_seat_; }
    [[nodiscard]] std::uint32_t local_peer_id() const { return local_peer_id_; }
    [[nodiscard]] std::uint32_t next_local_cmd_seq() const { return next_local_cmd_seq_; }
    [[nodiscard]] std::uint32_t next_turn_entry_seq() const { return next_turn_entry_seq_; }
    [[nodiscard]] std::uint32_t session_id() const { return session_id_; }
    [[nodiscard]] std::uint16_t epoch() const { return epoch_; }
    [[nodiscard]] std::uint64_t current_turn() const { return current_turn_; }
    [[nodiscard]] std::uint64_t executed_turn() const { return executed_turn_; }
    [[nodiscard]] std::uint64_t last_confirmed_turn() const { return last_confirmed_turn_; }
    [[nodiscard]] bool has_pending_snapshot() const { return pending_snapshot_.has_value(); }
    [[nodiscard]] bool is_start_barrier_pending() const { return start_barrier_pending_; }
    [[nodiscard]] bool is_migrating() const { return migration_barrier_until_ms_ != 0; }
    /// Recovery or migration in progress, including snapshot and handshake delivery.
    [[nodiscard]] bool recovery_pending() const;
    /// Local orders awaiting echo, scheduled orders/events and unexecuted nonempty turns.
    [[nodiscard]] bool commands_pending() const;
    [[nodiscard]] bool is_paused() const { return paused_; }
    [[nodiscard]] std::uint32_t speed_percent() const { return speed_percent_; }
    [[nodiscard]] std::uint32_t effective_speed_percent() const { return effective_speed_percent_; }
    [[nodiscard]] bool speed_governed() const {
        return effective_speed_percent_ > 0u && effective_speed_percent_ + 15u < speed_percent_;
    }
    [[nodiscard]] const LobbyConfig& config() const { return config_; }
    [[nodiscard]] const std::vector<LobbySeat>& seats() const { return seats_; }
    [[nodiscard]] const std::deque<ChatMessage>& chat_log() const { return chat_log_; }
    [[nodiscard]] const std::string& last_error() const { return last_error_; }
    [[nodiscard]] const std::string& last_desync_diagnostic() const {
        return last_desync_diagnostic_;
    }
    [[nodiscard]] std::uint64_t local_auth_token() const { return local_auth_token_; }
    void set_rejoin_token(std::uint64_t token) { rejoin_token_ = token; }
    [[nodiscard]] std::size_t active_snapshot_transfers() const;
    [[nodiscard]] std::size_t queued_snapshot_transfers() const;
    [[nodiscard]] std::uint32_t host_migrations() const { return host_migrations_; }
    [[nodiscard]] std::uint32_t resync_count() const { return resync_count_; }
    [[nodiscard]] Endpoint local_endpoint() const {
        return transport_ ? transport_->local_endpoint() : Endpoint{};
    }

  private:
    struct PeerState {
        std::uint32_t peer_id = 0;
        std::uint64_t auth_token = 0;
        std::uint8_t seat = 0;
        Endpoint endpoint;
        std::string name;
        ReliableChannel ch0;
        ReliableChannel ch1;
        std::uint64_t last_rx_ms = 0;
        std::uint64_t last_ping_sent_ms = 0;
        std::uint32_t rtt_ms = 50;
        std::uint16_t advance_ema_0p1ms = 0; // moving avg of 20ms sim advance in 0.1ms units
        std::uint32_t last_client_cmd_seq = 0;
        std::uint64_t last_executed_turn = 0;
        std::uint64_t last_verified_turn = 0;
        std::uint64_t last_hash_verified_ms = 0;
        std::uint64_t playing_since_ms = 0;
        std::map<std::uint64_t, std::uint64_t> reported_hashes; // turn -> hash
        bool catching_up = false;                               // JIP peer
        bool needs_resync = false;
        std::uint32_t recovery_gen = 0;
        std::optional<std::uint32_t> awaiting_snapshot_ack;
        std::optional<std::uint64_t> awaiting_capture;
        bool queued_snapshot = false;
        bool queued_snapshot_is_jip = false;
        std::uint64_t queued_snapshot_since_ms = 0;
        std::uint64_t recovery_started_ms = 0;
        std::uint64_t last_recovery_progress_ms = 0;
        std::uint8_t recovery_retries = 0;
        bool activation_scheduled = false;
        std::uint64_t pending_jip_verify_turn = 0;
        std::uint64_t pending_jip_verify_hash = 0;
        std::uint32_t pending_jip_verify_gen = 0;
        std::uint64_t resync_target_turn = 0;
        bool dropped = false;
        bool awaiting_host_sync_ack = false;
        std::uint64_t last_promote_ms = 0;
        std::uint64_t jip_snapshot_turn = 0;
        std::uint64_t lag_since_ms = 0;
        bool start_ready = false;
        std::uint64_t start_rules_digest = 0;
        std::uint64_t start_map_digest = 0;
        std::uint64_t start_turn0_hash = 0;

        struct OutgoingSnapshotStream {
            std::uint32_t id = 0;
            std::uint32_t recovery_gen = 0;
            std::shared_ptr<const std::vector<std::uint8_t>> blob;
            std::uint32_t next_chunk = 0;
            std::uint32_t chunk_count = 0;
            bool complete_queued = false;
        };
        std::optional<OutgoingSnapshotStream> tx_snapshot;

        struct Ch0FragBuf {
            MsgType orig_type = MsgType::AckOnly;
            std::uint16_t count = 0;
            std::map<std::uint16_t, std::vector<std::uint8_t>> parts;
        };
        std::map<std::uint32_t, Ch0FragBuf> rx_ch0_frags;
    };

    struct CommandReceipt {
        std::uint32_t peer_id = 0;
        std::uint32_t seq = 0;
    };
    using CommandReceipts = std::array<CommandReceipt, kMaxLobbySeats>;

    struct IncomingSnapshot {
        CommandReceipts receipts{};
        std::uint32_t id = 0;
        std::uint32_t recovery_gen = 0;
        std::uint64_t turn = 0;
        std::uint64_t expected_hash = 0;
        std::uint32_t total_bytes = 0;
        std::uint32_t chunk_count = 0;
        bool is_jip = false;
        std::vector<std::uint8_t> data;
        std::vector<std::uint8_t> got_chunk;
        std::uint32_t received_chunks = 0;
    };

    struct StagedSnapshotMeta {
        CommandReceipts receipts{};
        std::uint32_t handle = 0;
        std::uint32_t id = 0;
        std::uint32_t recovery_gen = 0;
        std::uint64_t turn = 0;
        std::uint64_t expected_hash = 0;
        bool is_jip = false;
        bool handed_to_app = false;
        std::vector<std::uint8_t> compressed_bytes;
    };

    void send_raw(const Endpoint& to, Channel ch, MsgType type, std::uint32_t seq,
                  std::uint32_t ack, std::uint32_t ack_bits,
                  std::span<const std::uint8_t> payload, std::uint64_t token_override = 0);
    static void configure_peer_channels(PeerState& peer);
    [[nodiscard]] std::uint64_t effective_command_delay() const;
    [[nodiscard]] std::uint64_t next_monotonic_schedule_turn();
    [[nodiscard]] std::uint32_t max_committed_cseq_for_seat(std::uint8_t seat) const;
    void resend_local_commands();
    void record_command_receipts(const AuthoritativeTurn& turn);
    void trim_local_hashes();
    void enqueue_compressed_snapshot(PeerState& peer, std::uint64_t snap_turn,
                                     std::uint64_t snap_hash, bool is_jip,
                                     std::shared_ptr<const std::vector<std::uint8_t>> compressed);
    void pump_peer_snapshot_stream(PeerState& peer);
    void host_retry_or_drop_recovery(PeerState& peer, std::string_view reason,
                                     std::uint64_t now_ms);
    void host_try_complete_jip_verify(PeerState& peer, std::uint64_t now_ms);
    void host_check_start_barrier(std::uint64_t now_ms);
    void send_snapshot_ack(std::uint32_t snap_id, std::uint32_t recovery_gen, std::uint64_t turn,
                           std::uint64_t hash, bool accepted);
    [[nodiscard]] std::uint32_t player_id_for_seat(std::uint8_t seat) const;
    [[nodiscard]] std::uint64_t effective_max_client_lag_turns() const;
    void flush_peer_ch0(PeerState& peer, std::uint64_t now_ms);
    void flush_peer_ch1(PeerState& peer, std::uint64_t now_ms);
    void enqueue_ch0(PeerState& peer, MsgType type, std::vector<std::uint8_t> payload);
    [[nodiscard]] std::string
    deduplicate_name(std::string_view desired,
                     std::optional<std::uint8_t> ignore_seat = std::nullopt) const;
    void handle_packet(const Endpoint& from, const Packet& pkt, std::uint64_t now_ms);
    void handle_ch0_message(PeerState* peer, const Endpoint& from, MsgType type,
                            std::span<const std::uint8_t> payload, std::uint64_t now_ms);
    void handle_ch1_message(PeerState* peer, MsgType type, std::span<const std::uint8_t> payload);

    // Host routines
    void host_emit_turn(std::uint64_t now_ms);
    void host_broadcast_lobby();
    void host_broadcast_ch0(MsgType type, const std::vector<std::uint8_t>& payload,
                            std::uint32_t exclude_peer = 0);
    void host_check_desync(std::uint64_t turn, std::uint64_t now_ms);
    void host_check_buffered_reports(PeerState& peer, std::uint64_t now_ms);
    void host_begin_snapshot_transfer(PeerState& peer, bool is_jip, std::uint64_t now_ms);
    void host_pump_snapshot_queue(std::uint64_t now_ms);
    void host_check_client_timeouts(std::uint64_t now_ms);
    void host_update_lan_listing();

    // Client & migration routines
    void client_check_host_timeout(std::uint64_t now_ms);
    void begin_host_migration(std::uint64_t now_ms);
    void reset_client_recovery_epoch(std::uint64_t now_ms);
    void send_host_sync_ack();
    void queue_turn_for_execution(AuthoritativeTurn turn);
    void push_system_chat(std::uint64_t now_ms, std::string text);
    void push_chat(ChatMessage msg);

    std::vector<std::uint8_t> encode_lobby_state() const;
    bool decode_lobby_state(std::span<const std::uint8_t> payload);
    static std::vector<std::uint8_t> encode_turn_bundle(const AuthoritativeTurn& t);
    static std::optional<AuthoritativeTurn> decode_turn_bundle(std::span<const std::uint8_t> p);
    static void write_content_id(WireWriter& w, const ContentIdentity& id);
    static ContentIdentity read_content_id(WireReader& r);

    std::unique_ptr<ITransport> transport_;
    std::unique_ptr<LanAdvertiser> advertiser_;
    SessionTuning tuning_;
    MpCallbacks cb_;
    ContentIdentity content_id_;

    SessionPhase phase_ = SessionPhase::Idle;
    bool is_host_ = false;
    std::uint32_t session_id_ = 0;
    std::uint16_t epoch_ = 1;
    std::uint8_t local_seat_ = 0;
    std::uint8_t host_seat_ = 0;
    std::uint32_t local_peer_id_ = 0;
    std::uint64_t local_auth_token_ = 0;
    std::uint64_t rejoin_token_ = 0;
    std::uint64_t session_secret_ = 0;
    std::uint32_t next_peer_id_ = 2;
    std::string local_name_;
    Endpoint host_endpoint_;
    std::optional<Endpoint> public_endpoint_;
    std::optional<std::array<std::uint8_t, 12>> stun_txid_;
    std::future<std::optional<Endpoint>> stun_resolve_future_;

    LobbyConfig config_;
    std::vector<LobbySeat> seats_;
    std::map<std::uint32_t, PeerState> peers_; // keyed by peer_id (on client: single host entry id=1)
    std::map<std::uint8_t, Endpoint> seat_endpoints_; // known endpoints for host migration
    std::map<std::uint8_t, std::uint64_t> seat_rejoin_tokens_; // seat -> auth token for rejoin

    // Turn & command state
    std::uint64_t current_turn_ = 0;  // latest scheduled/received turn
    std::uint64_t executed_turn_ = 0; // latest turn reported executed by sim
    std::uint64_t last_turn_emit_ms_ = 0;
    std::uint32_t next_local_cmd_seq_ = 1;
    std::uint32_t next_turn_entry_seq_ = 1;
    std::uint32_t next_snapshot_id_ = 1;
    std::uint32_t next_staging_handle_ = 1;
    std::uint64_t next_capture_id_ = 1; // local worker handle, never reset on disconnect or migration
    std::uint32_t next_ch0_frag_id_ = 1;
    std::uint64_t connect_start_ms_ = 0;
    bool paused_ = false;
    std::uint32_t speed_percent_ = 100;
    std::uint32_t effective_speed_percent_ = 100;
    std::uint32_t active_turn_interval_ms_ = 100;
    std::uint64_t last_turn_iv_switch_ms_ = 0;
    std::uint32_t governed_step_ms_ = 0;
    std::uint32_t governor_ramp_counter_ = 0;
    std::uint16_t local_advance_ema_0p1ms_ = 0;

    // Pending scheduled entries on host (turn -> entries / seat events)
    std::uint64_t last_scheduled_turn_ = 0;
    struct ScheduledCmd {
        sim::TurnEntry entry;
        std::uint32_t client_cseq = 0;
        std::uint32_t client_peer_id = 0;
    };
    std::map<std::uint64_t, std::vector<ScheduledCmd>> scheduled_cmds_;
    std::map<std::uint64_t, std::vector<SeatEvent>> scheduled_seat_events_;

    // Early Ch0/Ch1 packets received while client is still in Connecting (before JoinAccept)
    std::vector<std::pair<Endpoint, Packet>> early_connect_pkts_;

    // Rolling turn history for drop recovery, JIP tail, and host migration
    std::map<std::uint64_t, AuthoritativeTurn> turn_history_;
    std::map<std::uint64_t, std::uint64_t> local_hashes_; // turn -> state_hash
    std::map<std::uint64_t, AuthoritativeTurn> rx_future_turns_;
    std::deque<AuthoritativeTurn> ready_turns_;
    std::uint64_t next_ready_turn_ = 1;

    // Pending client unacked commands (for replay across host migration)
    std::map<std::uint32_t, sim::Body> unacked_local_cmds_;
    CommandReceipts executed_receipts_{};
    bool awaiting_command_progress_ = false;
    std::map<std::uint64_t, CommandReceipts> capture_receipts_;

    // Resync / JIP incoming snapshot (staged until app commit_snapshot / reject_snapshot)
    std::optional<IncomingSnapshot> rx_snapshot_;
    std::optional<StagedSnapshotMeta> pending_snapshot_;
    std::uint32_t local_recovery_gen_ = 0;
    std::uint32_t committed_recovery_gen_ = 0;
    std::uint64_t recovery_started_ms_ = 0;
    std::uint64_t last_rx_snapshot_progress_ms_ = 0;
    std::uint32_t verify_sent_gen_ = 0;
    std::uint64_t verify_sent_ms_ = 0;
    std::optional<std::uint64_t> pending_activation_turn_;
    std::uint64_t last_confirmed_turn_ = 0;
    std::uint64_t migration_barrier_until_ms_ = 0;
    std::uint64_t migration_base_turn_ = 0;
    bool start_barrier_pending_ = false;
    std::uint64_t start_barrier_since_ms_ = 0;
    bool local_start_ready_ = false;
    std::uint64_t local_start_rules_digest_ = 0;
    std::uint64_t local_start_map_digest_ = 0;
    std::uint64_t local_start_turn0_hash_ = 0;
    std::uint64_t last_turn_resend_req_ms_ = 0;
    std::uint64_t last_turn_resend_from_ = 0;
    std::uint64_t last_join_req_ms_ = 0;
    std::uint64_t last_now_ms_ = 0;

    std::deque<ChatMessage> chat_log_;
    std::string last_error_;
    std::string last_desync_diagnostic_;
    std::uint32_t host_migrations_ = 0;
    std::uint32_t resync_count_ = 0;
};

} // namespace anno::net
