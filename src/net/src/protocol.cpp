#include <algorithm>
#include <cstring>

#include <anno/formats/bytes.hpp>
#include <anno/net/protocol.hpp>

namespace anno::net {

namespace {

void put_u16(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
}

void put_u32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
}

void put_u64(std::vector<std::uint8_t>& out, std::uint64_t v) {
    put_u32(out, static_cast<std::uint32_t>(v & 0xFFFFFFFFu));
    put_u32(out, static_cast<std::uint32_t>((v >> 32) & 0xFFFFFFFFu));
}

} // namespace

std::vector<std::uint8_t> encode_packet(const PacketHeader& h,
                                        std::span<const std::uint8_t> payload) {
    std::vector<std::uint8_t> out;
    out.reserve(kPacketHeaderBytes + payload.size());
    out.insert(out.end(), kPacketMagic.begin(), kPacketMagic.end());
    put_u16(out, h.version);
    put_u16(out, h.epoch);
    put_u32(out, h.session_id);
    put_u32(out, h.peer_id);
    put_u64(out, h.auth_token);
    out.push_back(static_cast<std::uint8_t>(h.channel));
    out.push_back(static_cast<std::uint8_t>(h.msg_type));
    put_u16(out, static_cast<std::uint16_t>(payload.size()));
    put_u32(out, h.seq);
    put_u32(out, h.ack);
    put_u32(out, h.ack_bits);
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

formats::Result<Packet, std::string> decode_packet(std::span<const std::uint8_t> bytes) {
    if (bytes.size() < kPacketHeaderBytes) {
        return std::string("packet shorter than 40-byte header");
    }
    if (!std::equal(kPacketMagic.begin(), kPacketMagic.end(), bytes.begin())) {
        return std::string("invalid packet magic");
    }
    Packet pkt;
    pkt.header.version = formats::u16_le(bytes, 4);
    if (pkt.header.version != kProtocolVersion) {
        return std::string("unsupported protocol version");
    }
    pkt.header.epoch = formats::u16_le(bytes, 6);
    pkt.header.session_id = formats::u32_le(bytes, 8);
    pkt.header.peer_id = formats::u32_le(bytes, 12);
    pkt.header.auth_token =
        static_cast<std::uint64_t>(formats::u32_le(bytes, 16)) |
        (static_cast<std::uint64_t>(formats::u32_le(bytes, 20)) << 32);
    const std::uint8_t ch = bytes[24];
    if (ch > 2) {
        return std::string("invalid channel");
    }
    pkt.header.channel = static_cast<Channel>(ch);
    pkt.header.msg_type = static_cast<MsgType>(bytes[25]);
    pkt.header.payload_len = formats::u16_le(bytes, 26);
    if (pkt.header.payload_len > kMaxPacketPayload ||
        bytes.size() != kPacketHeaderBytes + pkt.header.payload_len) {
        return std::string("packet payload length mismatch");
    }
    pkt.header.seq = formats::u32_le(bytes, 28);
    pkt.header.ack = formats::u32_le(bytes, 32);
    pkt.header.ack_bits = formats::u32_le(bytes, 36);
    pkt.payload.assign(bytes.begin() + kPacketHeaderBytes, bytes.end());
    return pkt;
}

// Fast deterministic LZ77 + zero-run codec for World::save() snapshots.
// Header: u32 original_size.
// Tokens:
//   0x00..0x7F: literal run of (token + 1) raw bytes
//   0x80..0xBF: zero run of ((token & 0x3F) + 3) zero bytes (3..66)
//   0xC0..0xFF: back-reference match: len = ((token & 0x3F) + 4) (4..67), followed by u16 LE dist (1..65535)
std::vector<std::uint8_t> compress_bytes(std::span<const std::uint8_t> input) {
    std::vector<std::uint8_t> out;
    out.reserve(input.size() / 2 + 16);
    put_u32(out, static_cast<std::uint32_t>(input.size()));

    constexpr std::size_t kHashSize = 1u << 14;
    std::vector<std::int32_t> head(kHashSize, -1);
    auto hash4 = [&](std::size_t pos) -> std::size_t {
        const std::uint32_t v = static_cast<std::uint32_t>(input[pos]) |
                                (static_cast<std::uint32_t>(input[pos + 1]) << 8) |
                                (static_cast<std::uint32_t>(input[pos + 2]) << 16) |
                                (static_cast<std::uint32_t>(input[pos + 3]) << 24);
        return ((v * 2654435761u) >> 18) & (kHashSize - 1);
    };

    std::size_t pos = 0;
    std::size_t lit_start = 0;
    auto flush_literals = [&](std::size_t up_to) {
        while (lit_start < up_to) {
            const std::size_t chunk = std::min<std::size_t>(128, up_to - lit_start);
            out.push_back(static_cast<std::uint8_t>(chunk - 1));
            out.insert(out.end(), input.begin() + static_cast<std::ptrdiff_t>(lit_start),
                       input.begin() + static_cast<std::ptrdiff_t>(lit_start + chunk));
            lit_start += chunk;
        }
    };

    while (pos < input.size()) {
        // Check zero run first (very common in tile/island/city buffers)
        if (input[pos] == 0) {
            std::size_t z = 1;
            const std::size_t zmax = std::min<std::size_t>(66, input.size() - pos);
            while (z < zmax && input[pos + z] == 0) {
                ++z;
            }
            if (z >= 3) {
                flush_literals(pos);
                out.push_back(static_cast<std::uint8_t>(0x80u | (z - 3)));
                pos += z;
                lit_start = pos;
                continue;
            }
        }
        // Check 4+ byte LZ match
        if (pos + 4 <= input.size()) {
            const std::size_t h = hash4(pos);
            const std::int32_t prev = head[h];
            head[h] = static_cast<std::int32_t>(pos);
            if (prev >= 0) {
                const std::size_t dist = pos - static_cast<std::size_t>(prev);
                if (dist >= 1 && dist <= 65535 &&
                    input[static_cast<std::size_t>(prev)] == input[pos] &&
                    input[static_cast<std::size_t>(prev) + 1] == input[pos + 1] &&
                    input[static_cast<std::size_t>(prev) + 2] == input[pos + 2] &&
                    input[static_cast<std::size_t>(prev) + 3] == input[pos + 3]) {
                    std::size_t len = 4;
                    const std::size_t max_len = std::min<std::size_t>(67, input.size() - pos);
                    while (len < max_len &&
                           input[static_cast<std::size_t>(prev) + len] == input[pos + len]) {
                        ++len;
                    }
                    flush_literals(pos);
                    out.push_back(static_cast<std::uint8_t>(0xC0u | (len - 4)));
                    put_u16(out, static_cast<std::uint16_t>(dist));
                    pos += len;
                    lit_start = pos;
                    continue;
                }
            }
        }
        ++pos;
    }
    flush_literals(input.size());
    return out;
}

formats::Result<std::vector<std::uint8_t>, std::string>
decompress_bytes(std::span<const std::uint8_t> compressed, std::size_t max_output_bytes) {
    if (compressed.size() < 4) {
        return std::string("compressed stream truncated before header");
    }
    const std::size_t expected = formats::u32_le(compressed, 0);
    if (expected > max_output_bytes) {
        return std::string("decompressed size exceeds limit");
    }
    std::vector<std::uint8_t> out;
    const std::size_t safe_reserve = (compressed.size() <= max_output_bytes / 8u)
                                         ? (compressed.size() * 8u + 4096u)
                                         : max_output_bytes;
    out.reserve(std::min<std::size_t>(expected, safe_reserve));
    std::size_t pos = 4;
    while (pos < compressed.size()) {
        const std::uint8_t tok = compressed[pos++];
        if (tok < 0x80u) {
            const std::size_t len = static_cast<std::size_t>(tok) + 1;
            if (pos + len > compressed.size() || out.size() + len > expected) {
                return std::string("literal run out of bounds");
            }
            out.insert(out.end(), compressed.begin() + static_cast<std::ptrdiff_t>(pos),
                       compressed.begin() + static_cast<std::ptrdiff_t>(pos + len));
            pos += len;
        } else if (tok < 0xC0u) {
            const std::size_t len = static_cast<std::size_t>(tok & 0x3Fu) + 3;
            if (out.size() + len > expected) {
                return std::string("zero run out of bounds");
            }
            out.insert(out.end(), len, 0u);
        } else {
            const std::size_t len = static_cast<std::size_t>(tok & 0x3Fu) + 4;
            if (pos + 2 > compressed.size()) {
                return std::string("match distance truncated");
            }
            const std::size_t dist = formats::u16_le(compressed, pos);
            pos += 2;
            if (dist == 0 || dist > out.size() || out.size() + len > expected) {
                return std::string("match back-reference out of bounds");
            }
            for (std::size_t i = 0; i < len; ++i) {
                out.push_back(out[out.size() - dist]);
            }
        }
    }
    if (out.size() != expected) {
        return std::string("decompressed length mismatch");
    }
    return out;
}

void WireWriter::u8(std::uint8_t v) { buf_.push_back(v); }
void WireWriter::u16(std::uint16_t v) { put_u16(buf_, v); }
void WireWriter::u32(std::uint32_t v) { put_u32(buf_, v); }
void WireWriter::u64(std::uint64_t v) { put_u64(buf_, v); }
void WireWriter::i32(std::int32_t v) { put_u32(buf_, static_cast<std::uint32_t>(v)); }
void WireWriter::str(std::string_view s) {
    put_u16(buf_, static_cast<std::uint16_t>(s.size()));
    buf_.insert(buf_.end(), s.begin(), s.end());
}
void WireWriter::bytes(std::span<const std::uint8_t> b) {
    put_u32(buf_, static_cast<std::uint32_t>(b.size()));
    buf_.insert(buf_.end(), b.begin(), b.end());
}
void WireWriter::raw(std::span<const std::uint8_t> b) {
    buf_.insert(buf_.end(), b.begin(), b.end());
}

std::uint8_t WireReader::u8() {
    if (!ok_ || pos_ + 1 > data_.size()) {
        ok_ = false;
        return 0;
    }
    return data_[pos_++];
}

std::uint16_t WireReader::u16() {
    if (!ok_ || pos_ + 2 > data_.size()) {
        ok_ = false;
        return 0;
    }
    const std::uint16_t v = formats::u16_le(data_, pos_);
    pos_ += 2;
    return v;
}

std::uint32_t WireReader::u32() {
    if (!ok_ || pos_ + 4 > data_.size()) {
        ok_ = false;
        return 0;
    }
    const std::uint32_t v = formats::u32_le(data_, pos_);
    pos_ += 4;
    return v;
}

std::uint64_t WireReader::u64() {
    const std::uint32_t lo = u32();
    const std::uint32_t hi = u32();
    return static_cast<std::uint64_t>(lo) | (static_cast<std::uint64_t>(hi) << 32);
}

std::int32_t WireReader::i32() { return static_cast<std::int32_t>(u32()); }

std::string WireReader::str(std::size_t max_len) {
    const std::uint16_t n = u16();
    if (!ok_ || n > max_len || pos_ + n > data_.size()) {
        ok_ = false;
        return {};
    }
    std::string s(reinterpret_cast<const char*>(data_.data() + pos_), n);
    pos_ += n;
    return s;
}

std::vector<std::uint8_t> WireReader::bytes(std::size_t max_len) {
    const std::uint32_t n = u32();
    if (!ok_ || n > max_len || pos_ + n > data_.size()) {
        ok_ = false;
        return {};
    }
    std::vector<std::uint8_t> out(data_.begin() + static_cast<std::ptrdiff_t>(pos_),
                                  data_.begin() + static_cast<std::ptrdiff_t>(pos_ + n));
    pos_ += n;
    return out;
}

// --- ReliableChannel ---

void ReliableChannel::reset() {
    cwnd_ = std::min<std::size_t>(kSendWindow, max_window_);
    cwnd_ack_acc_ = 0;
    last_loss_ms_ = 0;
    highest_sacked_ = 0;
    next_tx_seq_ = 1;
    pending_.clear();
    in_flight_.clear();
    next_deliver_seq_ = 1;
    rx_reorder_.clear();
    ack_dirty_ = false;
}

void ReliableChannel::set_max_window(std::size_t window) {
    max_window_ = std::clamp<std::size_t>(window, 8u, kMaxWindowCap);
    cwnd_ = std::min<std::size_t>(std::max<std::size_t>(cwnd_, 16u), max_window_);
}

void ReliableChannel::set_max_burst(std::size_t burst) {
    max_burst_ = std::clamp<std::size_t>(burst, 4u, kMaxWindowCap);
}

void ReliableChannel::enqueue(MsgType type, std::vector<std::uint8_t> payload) {
    pending_.push_back(QueuedMessage{type, std::move(payload)});
}

void ReliableChannel::note_ack_progress(std::size_t acked_now) {
    if (acked_now == 0 || cwnd_ >= max_window_) {
        return;
    }
    cwnd_ack_acc_ += acked_now;
    const std::size_t step = std::max<std::size_t>(2u, cwnd_ / 8u);
    while (cwnd_ < max_window_ && cwnd_ack_acc_ >= step) {
        cwnd_ack_acc_ -= step;
        ++cwnd_;
    }
}

std::vector<ReliableChannel::OutgoingPacket>
ReliableChannel::poll_tx(std::uint64_t now_ms, std::uint64_t rtt_ms) {
    std::vector<OutgoingPacket> out;
    const std::uint64_t rto = std::clamp<std::uint64_t>(std::max(kBaseRtoMs, rtt_ms * 2 + 60),
                                                        kBaseRtoMs, kMaxRtoMs);
    const std::uint64_t fast_rtx_cd = std::max<std::uint64_t>(25u, rtt_ms / 2u);
    bool noted_loss = false;

    // 1. Retransmit SACK-hole fast-retransmit packets and RTO-expired packets first
    for (auto& [seq, entry] : in_flight_) {
        if (out.size() >= max_burst_) {
            break;
        }
        const std::uint64_t backoff =
            std::min<std::uint64_t>(kMaxRtoMs, rto << std::min<std::uint32_t>(entry.retries, 3));
        const bool rto_due = now_ms >= entry.last_sent_ms + backoff;
        // First fast-retransmit fires quickly after 3 SACKed packets ahead; subsequent SACK-hole
        // retransmits wait a full RTT + jitter so high-RTT WAN links don't spam duplicates.
        const std::uint64_t hole_cd =
            (entry.retries == 0u) ? fast_rtx_cd : (rtt_ms + 40u);
        const bool sack_hole_due = (highest_sacked_ > seq && (highest_sacked_ - seq) >= 3u) &&
                                   (now_ms >= entry.last_sent_ms + hole_cd);
        if (rto_due || sack_hole_due) {
            entry.last_sent_ms = now_ms;
            ++entry.retries;
            out.push_back(OutgoingPacket{entry.seq, entry.type, entry.payload});
            if (!noted_loss && now_ms >= last_loss_ms_ + std::max<std::uint64_t>(150u, rtt_ms * 2u)) {
                noted_loss = true;
                last_loss_ms_ = now_ms;
                const std::size_t floor =
                    std::min<std::size_t>(max_window_, max_window_ >= 128u ? 8u : 4u);
                const std::size_t next_cwnd = rto_due ? ((cwnd_ * 3u) / 4u) : ((cwnd_ * 7u) / 8u);
                cwnd_ = std::max<std::size_t>(floor, next_cwnd);
                cwnd_ack_acc_ = 0;
            }
        }
    }

    // 2. Fill remaining congestion & sequence-span window with new packets (paced to max_burst_)
    const std::size_t effective_cwnd = std::min(cwnd_, max_window_);
    while (!pending_.empty() && in_flight_.size() < effective_cwnd && out.size() < max_burst_) {
        if (!in_flight_.empty() && (next_tx_seq_ - in_flight_.begin()->first) >= max_window_) {
            break; // never advance past receiver's SACK/reorder span (prevents head deadlock)
        }
        QueuedMessage msg = std::move(pending_.front());
        pending_.pop_front();
        const std::uint32_t seq = next_tx_seq_++;
        InFlightEntry e{seq, msg.type, msg.payload, now_ms, 0};
        in_flight_.emplace(seq, e);
        out.push_back(OutgoingPacket{seq, msg.type, std::move(msg.payload)});
    }
    return out;
}

void ReliableChannel::on_ack(std::uint32_t cum_ack, std::uint32_t sack_bits) {
    std::size_t acked = 0;
    // Cumulative ACK: every sequence <= cum_ack is guaranteed delivered in order.
    auto it = in_flight_.begin();
    while (it != in_flight_.end() && it->first <= cum_ack) {
        it = in_flight_.erase(it);
        ++acked;
    }
    if (cum_ack < next_tx_seq_ && cum_ack > highest_sacked_) {
        highest_sacked_ = cum_ack;
    }
    // Forward SACK: bit i acknowledges sequence (cum_ack + 1 + i).
    for (std::uint32_t i = 0; i < 32u; ++i) {
        if ((sack_bits & (1u << i)) != 0u) {
            const std::uint32_t s = cum_ack + 1u + i;
            if (in_flight_.erase(s) > 0) {
                ++acked;
            }
            if (s < next_tx_seq_ && s > highest_sacked_) {
                highest_sacked_ = s;
            }
        }
    }
    note_ack_progress(acked);
}

void ReliableChannel::on_extended_sack(std::uint32_t cum_ack,
                                       const std::array<std::uint64_t, 4>& words) {
    std::size_t acked = 0;
    auto it = in_flight_.begin();
    while (it != in_flight_.end() && it->first <= cum_ack) {
        it = in_flight_.erase(it);
        ++acked;
    }
    if (cum_ack < next_tx_seq_ && cum_ack > highest_sacked_) {
        highest_sacked_ = cum_ack;
    }
    for (std::size_t w = 0; w < 4u; ++w) {
        std::uint64_t bits = words[w];
        while (bits != 0u) {
            for (std::uint32_t b = 0; b < 64u && bits != 0u; ++b) {
                if ((bits & (std::uint64_t{1} << b)) != 0u) {
                    bits &= ~(std::uint64_t{1} << b);
                    const std::uint32_t s =
                        cum_ack + 1u + static_cast<std::uint32_t>(w * 64u) + b;
                    if (in_flight_.erase(s) > 0) {
                        ++acked;
                    }
                    if (s < next_tx_seq_ && s > highest_sacked_) {
                        highest_sacked_ = s;
                    }
                }
            }
        }
    }
    note_ack_progress(acked);
}

std::vector<ReliableChannel::QueuedMessage>
ReliableChannel::on_rx(std::uint32_t seq, MsgType type, std::vector<std::uint8_t> payload) {
    std::vector<QueuedMessage> delivered;
    if (seq == 0) {
        return delivered;
    }
    ack_dirty_ = true;
    if (seq < next_deliver_seq_) {
        return delivered; // duplicate already delivered
    }
    if (seq >= next_deliver_seq_ + kMaxReorderWindow) {
        return delivered; // reject far-future sequences to bound memory
    }
    if (rx_reorder_.find(seq) == rx_reorder_.end()) {
        rx_reorder_.emplace(seq, QueuedMessage{type, std::move(payload)});
    }
    while (true) {
        auto it = rx_reorder_.find(next_deliver_seq_);
        if (it == rx_reorder_.end()) {
            break;
        }
        delivered.push_back(std::move(it->second));
        rx_reorder_.erase(it);
        ++next_deliver_seq_;
    }
    return delivered;
}

std::uint32_t ReliableChannel::rx_ack_bits() const {
    std::uint32_t bits = 0;
    const std::uint32_t base = next_deliver_seq_;
    for (const auto& [s, _] : rx_reorder_) {
        if (s < base) {
            continue;
        }
        const std::uint32_t diff = s - base;
        if (diff >= 32u) {
            break;
        }
        bits |= (1u << diff);
    }
    return bits;
}

bool ReliableChannel::has_extended_sack() const {
    return !rx_reorder_.empty() && rx_reorder_.rbegin()->first >= next_deliver_seq_ + 32u;
}

std::array<std::uint64_t, 4> ReliableChannel::rx_extended_sack() const {
    std::array<std::uint64_t, 4> words{};
    const std::uint32_t base = next_deliver_seq_;
    for (const auto& [s, _] : rx_reorder_) {
        if (s < base) {
            continue;
        }
        const std::uint32_t diff = s - base;
        if (diff >= 256u) {
            break;
        }
        words[diff / 64u] |= (std::uint64_t{1} << (diff % 64u));
    }
    return words;
}

} // namespace anno::net
