#include <algorithm>
#include <bit>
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

// Fast deterministic LZ4-style block + extended zero-run codec (v2) for World::save() snapshots,
// with 100% backwards-compatible v1 decoding.
//
// v2 header (12 bytes):
//   u32 sentinel = 0xFFFFFFFFu (never valid as a v1 original_size)
//   u32 magic    = 0x31345A4Cu ("LZ41")
//   u32 orig_sz  = uncompressed byte count
//
// v2 sequence format:
//   tok = (min(lit_len, 15) << 4) | min(match_code, 15)
//   optional lit_len extension bytes (255, ..., rem) when lit_len >= 15
//   lit_len raw literal bytes
//   if at end of stream -> done (trailing literals, no match follows)
//   u16 LE offset:
//     offset == 0: zero run of length (match_code + 4) + optional extension bytes
//     offset >= 1: back-reference match of length (match_code + 4) + optional extension bytes
namespace {

constexpr std::uint32_t kLz4V2Sentinel = 0xFFFFFFFFu;
constexpr std::uint32_t kLz4V2Magic = 0x31345A4Cu; // "LZ41"

inline std::uint32_t read_u32_unaligned(const std::uint8_t* p) {
    std::uint32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

inline std::uint64_t read_u64_unaligned(const std::uint8_t* p) {
    std::uint64_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

inline void emit_ext_len(std::vector<std::uint8_t>& out, std::size_t rem) {
    while (rem >= 255u) {
        out.push_back(255u);
        rem -= 255u;
    }
    out.push_back(static_cast<std::uint8_t>(rem));
}

formats::Result<std::vector<std::uint8_t>, std::string>
decompress_v1(std::span<const std::uint8_t> compressed, std::size_t expected,
              std::size_t max_output_bytes) {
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

formats::Result<std::vector<std::uint8_t>, std::string>
decompress_v2(std::span<const std::uint8_t> compressed, std::size_t max_output_bytes) {
    if (compressed.size() < 12u || formats::u32_le(compressed, 4) != kLz4V2Magic) {
        return std::string("invalid v2 compressed header");
    }
    const std::size_t expected = formats::u32_le(compressed, 8);
    if (expected > max_output_bytes) {
        return std::string("decompressed size exceeds limit");
    }
    std::vector<std::uint8_t> out;
    const std::size_t safe_reserve = (compressed.size() <= max_output_bytes / 16u)
                                         ? (compressed.size() * 16u + 4096u)
                                         : max_output_bytes;
    out.reserve(std::min<std::size_t>(expected, safe_reserve));

    const std::uint8_t* const src = compressed.data();
    const std::size_t src_end = compressed.size();
    std::size_t pos = 12u;

    while (pos < src_end) {
        const std::uint8_t tok = src[pos++];
        std::size_t lit_len = static_cast<std::size_t>(tok >> 4);
        if (lit_len == 15u) {
            std::uint8_t b = 255u;
            while (b == 255u) {
                if (pos >= src_end) {
                    return std::string("literal length extension truncated");
                }
                b = src[pos++];
                if (lit_len > expected - out.size()) {
                    return std::string("literal length overflow");
                }
                lit_len += b;
            }
        }
        if (lit_len > src_end - pos || lit_len > expected - out.size()) {
            return std::string("literal run out of bounds");
        }
        if (lit_len > 0u) {
            const std::size_t cur = out.size();
            out.resize(cur + lit_len);
            std::memcpy(out.data() + cur, src + pos, lit_len);
            pos += lit_len;
        }
        if (pos == src_end) {
            break; // trailing literals terminate the block
        }
        if (src_end - pos < 2u) {
            return std::string("match offset truncated");
        }
        const std::size_t dist =
            static_cast<std::size_t>(src[pos]) | (static_cast<std::size_t>(src[pos + 1]) << 8);
        pos += 2u;

        std::size_t match_len = static_cast<std::size_t>(tok & 0x0Fu) + 4u;
        if ((tok & 0x0Fu) == 15u) {
            std::uint8_t b = 255u;
            while (b == 255u) {
                if (pos >= src_end) {
                    return std::string("match length extension truncated");
                }
                b = src[pos++];
                if (match_len > expected - out.size()) {
                    return std::string("match length overflow");
                }
                match_len += b;
            }
        }
        if (match_len > expected - out.size()) {
            return std::string("match output out of bounds");
        }
        const std::size_t cur = out.size();
        if (dist == 0u) {
            // Fast extended zero run
            out.resize(cur + match_len);
            std::memset(out.data() + cur, 0, match_len);
        } else {
            if (dist > cur) {
                return std::string("match back-reference out of bounds");
            }
            out.resize(cur + match_len);
            std::uint8_t* dst = out.data() + cur;
            const std::uint8_t* ref = dst - dist;
            if (dist >= match_len) {
                std::memcpy(dst, ref, match_len);
            } else if (dist == 1u) {
                std::memset(dst, *ref, match_len);
            } else {
                // Doubling memcpy handles overlapping matches (e.g. stride-4 repeating patterns)
                std::size_t copied = 0u;
                std::size_t span = dist;
                while (copied < match_len) {
                    const std::size_t chunk = std::min(span, match_len - copied);
                    std::memcpy(dst + copied, ref, chunk);
                    copied += chunk;
                    ref = dst;
                    span = copied;
                }
            }
        }
    }
    if (out.size() != expected) {
        return std::string("decompressed length mismatch");
    }
    return out;
}

} // namespace

std::vector<std::uint8_t> compress_bytes(std::span<const std::uint8_t> input) {
    std::vector<std::uint8_t> out;
    out.reserve(input.size() / 3u + 64u);
    put_u32(out, kLz4V2Sentinel);
    put_u32(out, kLz4V2Magic);
    put_u32(out, static_cast<std::uint32_t>(input.size()));
    if (input.empty()) {
        return out;
    }

    constexpr std::size_t kHashBits = 16u;
    constexpr std::size_t kHashSize = std::size_t{1} << kHashBits;
    std::vector<std::int32_t> head(kHashSize, -1);

    const std::uint8_t* const data = input.data();
    const std::size_t n = input.size();
    auto hash4 = [](const std::uint8_t* p) -> std::size_t {
        const std::uint32_t v = read_u32_unaligned(p);
        return (static_cast<std::size_t>(v * 2654435761u) >> (32u - kHashBits)) & (kHashSize - 1u);
    };

    auto emit_seq = [&](std::size_t lit_start, std::size_t lit_len, std::uint16_t offset,
                        std::size_t match_len) {
        const std::size_t ml_code = match_len - 4u;
        const std::uint8_t tok =
            static_cast<std::uint8_t>((std::min<std::size_t>(lit_len, 15u) << 4) |
                                      std::min<std::size_t>(ml_code, 15u));
        out.push_back(tok);
        if (lit_len >= 15u) {
            emit_ext_len(out, lit_len - 15u);
        }
        if (lit_len > 0u) {
            const std::size_t cur = out.size();
            out.resize(cur + lit_len);
            std::memcpy(out.data() + cur, data + lit_start, lit_len);
        }
        put_u16(out, offset);
        if (ml_code >= 15u) {
            emit_ext_len(out, ml_code - 15u);
        }
    };

    std::size_t anchor = 0u;
    std::size_t pos = 0u;
    std::size_t miss = 0u;

    while (pos + 4u <= n) {
        // Fast path: 4+ byte zero run (very common in island/city/figure save buffers)
        if (read_u32_unaligned(data + pos) == 0u) {
            std::size_t z = 4u;
            const std::size_t rem = n - pos;
            while (z + 8u <= rem && read_u64_unaligned(data + pos + z) == 0u) {
                z += 8u;
            }
            while (z < rem && data[pos + z] == 0u) {
                ++z;
            }
            emit_seq(anchor, pos - anchor, /*offset=*/0u, z);
            pos += z;
            anchor = pos;
            miss = 0u;
            continue;
        }

        const std::size_t h = hash4(data + pos);
        const std::int32_t prev = head[h];
        head[h] = static_cast<std::int32_t>(pos);

        if (prev >= 0) {
            const std::size_t dist = pos - static_cast<std::size_t>(prev);
            if (dist >= 1u && dist <= 65535u &&
                read_u32_unaligned(data + prev) == read_u32_unaligned(data + pos)) {
                // Extend match 8 bytes at a time via XOR + countr_zero
                std::size_t len = 4u;
                const std::size_t max_len = n - pos;
                const std::uint8_t* const p_prev = data + prev;
                const std::uint8_t* const p_cur = data + pos;
                while (len + 8u <= max_len) {
                    const std::uint64_t diff =
                        read_u64_unaligned(p_prev + len) ^ read_u64_unaligned(p_cur + len);
                    if (diff != 0u) {
                        len += static_cast<std::size_t>(std::countr_zero(diff) >> 3);
                        goto match_done;
                    }
                    len += 8u;
                }
                while (len < max_len && p_prev[len] == p_cur[len]) {
                    ++len;
                }
            match_done:
                emit_seq(anchor, pos - anchor, static_cast<std::uint16_t>(dist), len);
                pos += len;
                if (pos >= 2u && pos + 4u <= n) {
                    head[hash4(data + pos - 2u)] = static_cast<std::int32_t>(pos - 2u);
                }
                anchor = pos;
                miss = 0u;
                continue;
            }
        }
        ++miss;
        pos += 1u + (miss >> 6);
    }

    // Emit trailing literals (no match follows at end-of-block)
    const std::size_t tail_lit = n - anchor;
    if (tail_lit > 0u) {
        const std::uint8_t tok =
            static_cast<std::uint8_t>(std::min<std::size_t>(tail_lit, 15u) << 4);
        out.push_back(tok);
        if (tail_lit >= 15u) {
            emit_ext_len(out, tail_lit - 15u);
        }
        const std::size_t cur = out.size();
        out.resize(cur + tail_lit);
        std::memcpy(out.data() + cur, data + anchor, tail_lit);
    }
    return out;
}

formats::Result<std::vector<std::uint8_t>, std::string>
decompress_bytes(std::span<const std::uint8_t> compressed, std::size_t max_output_bytes) {
    if (compressed.size() < 4u) {
        return std::string("compressed stream truncated before header");
    }
    const std::uint32_t first = formats::u32_le(compressed, 0);
    if (first == kLz4V2Sentinel) {
        return decompress_v2(compressed, max_output_bytes);
    }
    return decompress_v1(compressed, first, max_output_bytes);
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
