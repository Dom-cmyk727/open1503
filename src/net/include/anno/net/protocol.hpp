// OPEN1503 wire protocol (O153), reliable selective-ACK channel engine, and fast snapshot codec.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <anno/formats/result.hpp>

namespace anno::net {

inline constexpr std::array<std::uint8_t, 4> kPacketMagic = {'O', '1', '5', '3'};
// v5 requires the committed recovery generation on HashReport. A v4 report cannot
// distinguish a delayed pre-repair world from a replay of the exact same turn.
inline constexpr std::uint16_t kProtocolVersion = 5;
inline constexpr std::size_t kPacketHeaderBytes = 40;
inline constexpr std::size_t kMaxPacketPayload = 1200;
inline constexpr std::uint16_t kDefaultGamePort = 15030;
inline constexpr std::uint16_t kDefaultDiscoveryPort = 15031;

enum class Channel : std::uint8_t {
    ControlTurns = 0, // Reliable, ordered: handshake, lobby, commands, turns, chat, host migration
    Snapshot = 1,     // Reliable, ordered: compressed savegame chunks (resync / join-in-progress)
    Telemetry = 2,    // Unreliable: ping/pong, hash reports, LAN discovery
};

enum class MsgType : std::uint8_t {
    // Telemetry / Discovery (Channel 2)
    LanProbe = 1,
    LanAdvertise = 2,
    Ping = 3,
    Pong = 4,
    HashReport = 5, // turn:u64, state_hash:u64, committed_recovery_gen:u32
    AckOnly = 6,

    // Handshake & Lobby (Channel 0)
    JoinRequest = 10,
    JoinAccept = 11,
    JoinReject = 12,
    LobbyState = 13,
    LobbyUpdateSeat = 14,
    LobbySetReady = 15,
    LobbySetConfig = 16,
    ChatMsg = 17,
    GameStart = 18,
    LeaveNotice = 19,

    // Lockstep Turns (Channel 0)
    ClientCommand = 20,
    TurnBundle = 21, // v5 appends (command sequence, originating peer) for each entry
    TurnResendReq = 22,
    PauseControl = 23,
    SpeedControl = 24,
    LobbySetName = 25,
    Ch0Fragment = 26,

    // Resync & Join-In-Progress (Channel 0 control + Channel 1 bulk data)
    DesyncNotice = 30,
    SnapshotStart = 31, // v5 includes per-seat (peer, executed command sequence) at save turn
    SnapshotChunk = 32,
    SnapshotComplete = 33,
    JoinHashVerify = 34,
    SeatActivation = 35,
    SnapshotAck = 36,
    StartReady = 37,

    // Host Migration (Channel 0)
    HostPromote = 40,
    HostSyncAck = 41, // v5 appends client phase:u8 to restart interrupted recovery
    CommandProgress = 42, // successor -> peer: retained command sequence, old-host turn frontier
};

struct PacketHeader {
    std::uint16_t version = kProtocolVersion;
    std::uint16_t epoch = 0;
    std::uint32_t session_id = 0;
    std::uint32_t peer_id = 0;
    std::uint64_t auth_token = 0;
    Channel channel = Channel::ControlTurns;
    MsgType msg_type = MsgType::AckOnly;
    std::uint16_t payload_len = 0;
    std::uint32_t seq = 0;
    std::uint32_t ack = 0;
    std::uint32_t ack_bits = 0;
};

struct Packet {
    PacketHeader header;
    std::vector<std::uint8_t> payload;
};

[[nodiscard]] std::vector<std::uint8_t> encode_packet(const PacketHeader& h,
                                                      std::span<const std::uint8_t> payload);
[[nodiscard]] formats::Result<Packet, std::string>
decode_packet(std::span<const std::uint8_t> bytes);

/// Fast deterministic LZ77/RLE compression for savegame snapshots (zero third-party deps).
[[nodiscard]] std::vector<std::uint8_t> compress_bytes(std::span<const std::uint8_t> input);
[[nodiscard]] formats::Result<std::vector<std::uint8_t>, std::string>
decompress_bytes(std::span<const std::uint8_t> compressed, std::size_t max_output_bytes = 256u * 1024u * 1024u);

/// Explicit little-endian binary writer/reader for protocol payloads.
class WireWriter {
  public:
    void u8(std::uint8_t v);
    void u16(std::uint16_t v);
    void u32(std::uint32_t v);
    void u64(std::uint64_t v);
    void i32(std::int32_t v);
    void str(std::string_view s);
    void bytes(std::span<const std::uint8_t> b);
    void raw(std::span<const std::uint8_t> b);
    [[nodiscard]] const std::vector<std::uint8_t>& data() const { return buf_; }
    [[nodiscard]] std::vector<std::uint8_t> take() { return std::move(buf_); }

  private:
    std::vector<std::uint8_t> buf_;
};

class WireReader {
  public:
    explicit WireReader(std::span<const std::uint8_t> data) : data_(data) {}
    [[nodiscard]] bool ok() const { return ok_; }
    [[nodiscard]] std::size_t remaining() const { return ok_ ? (data_.size() - pos_) : 0; }

    std::uint8_t u8();
    std::uint16_t u16();
    std::uint32_t u32();
    std::uint64_t u64();
    std::int32_t i32();
    std::string str(std::size_t max_len = 1024);
    std::vector<std::uint8_t> bytes(std::size_t max_len = kMaxPacketPayload);

  private:
    std::span<const std::uint8_t> data_;
    std::size_t pos_ = 0;
    bool ok_ = true;
};

/// Per-channel reliable-ordered sender/receiver with cumulative ACK, forward SACK,
/// SACK-hole fast retransmit, AIMD pacing, and bounded reorder window.
class ReliableChannel {
  public:
    static constexpr std::size_t kSendWindow = 32;
    static constexpr std::size_t kMaxWindowCap = 256;
    static constexpr std::size_t kMaxReorderWindow = 512;
    static constexpr std::uint64_t kBaseRtoMs = 200;
    static constexpr std::uint64_t kMaxRtoMs = 1500;

    struct QueuedMessage {
        MsgType type = MsgType::AckOnly;
        std::vector<std::uint8_t> payload;
    };

    struct OutgoingPacket {
        std::uint32_t seq = 0;
        MsgType type = MsgType::AckOnly;
        std::vector<std::uint8_t> payload;
    };

    void reset();
    void set_max_window(std::size_t window);
    void set_max_burst(std::size_t burst);
    void enqueue(MsgType type, std::vector<std::uint8_t> payload);

    /// Returns newly ready, fast-retransmit, or timed-out packets that should be transmitted now.
    std::vector<OutgoingPacket> poll_tx(std::uint64_t now_ms, std::uint64_t rtt_ms = 100);

    /// Processes cumulative ACK + 32-bit forward SACK [ack+1..ack+32] from any incoming packet.
    void on_ack(std::uint32_t cum_ack, std::uint32_t sack_bits);

    /// Processes cumulative ACK + 256-bit forward SACK [cum_ack+1..cum_ack+256] (Snapshot channel).
    void on_extended_sack(std::uint32_t cum_ack, const std::array<std::uint64_t, 4>& words);

    /// Processes an incoming reliable packet; buffers out-of-order and returns newly in-order msgs.
    std::vector<QueuedMessage> on_rx(std::uint32_t seq, MsgType type,
                                     std::vector<std::uint8_t> payload);

    /// Cumulative ACK: every sequence <= rx_ack() has been delivered in order.
    [[nodiscard]] std::uint32_t rx_ack() const {
        return next_deliver_seq_ > 1 ? (next_deliver_seq_ - 1) : 0;
    }
    /// Forward SACK bitmask for [rx_ack()+1 .. rx_ack()+32].
    [[nodiscard]] std::uint32_t rx_ack_bits() const;
    /// True when out-of-order packets exist beyond rx_ack()+32 (caller should attach extended SACK).
    [[nodiscard]] bool has_extended_sack() const;
    /// Forward 256-bit SACK bitmask for [rx_ack()+1 .. rx_ack()+256].
    [[nodiscard]] std::array<std::uint64_t, 4> rx_extended_sack() const;
    [[nodiscard]] bool needs_ack_flush() const { return ack_dirty_; }
    void clear_ack_dirty() { ack_dirty_ = false; }
    [[nodiscard]] std::size_t unacked_count() const { return in_flight_.size(); }
    [[nodiscard]] std::size_t pending_queue_size() const { return pending_.size(); }
    /// Includes queued and sent controls until their delivery is acknowledged.
    [[nodiscard]] bool has_pending(MsgType type) const {
        for (const auto& msg : pending_) {
            if (msg.type == type) {
                return true;
            }
        }
        for (const auto& [seq, msg] : in_flight_) {
            if (msg.type == type) {
                return true;
            }
        }
        return false;
    }
    [[nodiscard]] std::size_t congestion_window() const { return cwnd_; }

  private:
    struct InFlightEntry {
        std::uint32_t seq = 0;
        MsgType type = MsgType::AckOnly;
        std::vector<std::uint8_t> payload;
        std::uint64_t last_sent_ms = 0;
        std::uint32_t retries = 0;
    };

    void note_ack_progress(std::size_t acked_now);

    std::size_t max_window_ = kSendWindow;
    std::size_t max_burst_ = kSendWindow;
    std::size_t cwnd_ = kSendWindow;
    std::size_t cwnd_ack_acc_ = 0;
    std::uint64_t last_loss_ms_ = 0;
    std::uint32_t highest_sacked_ = 0;

    std::uint32_t next_tx_seq_ = 1;
    std::deque<QueuedMessage> pending_;
    std::map<std::uint32_t, InFlightEntry> in_flight_;

    std::uint32_t next_deliver_seq_ = 1;
    std::map<std::uint32_t, QueuedMessage> rx_reorder_;
    bool ack_dirty_ = false;
};

} // namespace anno::net
