#include <cstdint>
#include <vector>

#include <anno/net/protocol.hpp>
#include <anno/net/transport.hpp>
#include <doctest/doctest.h>

using namespace anno::net;

TEST_CASE("net protocol: packet encode/decode round-trip and hostile rejection") {
    PacketHeader h;
    h.epoch = 3;
    h.session_id = 0x1503BEEFu;
    h.channel = Channel::ControlTurns;
    h.msg_type = MsgType::TurnBundle;
    h.seq = 42;
    h.ack = 40;
    h.ack_bits = 0xA5A5A5A5u;

    std::vector<std::uint8_t> payload = {1, 2, 3, 4, 5, 99, 255};
    const auto wire = encode_packet(h, payload);
    REQUIRE(wire.size() == kPacketHeaderBytes + payload.size());

    auto dec = decode_packet(wire);
    REQUIRE(dec.ok());
    CHECK(dec.value().header.epoch == 3);
    CHECK(dec.value().header.session_id == 0x1503BEEFu);
    CHECK(dec.value().header.channel == Channel::ControlTurns);
    CHECK(dec.value().header.msg_type == MsgType::TurnBundle);
    CHECK(dec.value().header.seq == 42);
    CHECK(dec.value().header.ack == 40);
    CHECK(dec.value().header.ack_bits == 0xA5A5A5A5u);
    CHECK(dec.value().payload == payload);

    // Hostile cases: truncated, bad magic, bad version, bad length
    CHECK(!decode_packet(std::span<const std::uint8_t>(wire.data(), 10)).ok());
    auto bad_magic = wire;
    bad_magic[0] = 'X';
    CHECK(!decode_packet(bad_magic).ok());
    auto bad_ver = wire;
    bad_ver[4] = 99;
    CHECK(!decode_packet(bad_ver).ok());
    auto bad_len = wire;
    bad_len.push_back(0);
    CHECK(!decode_packet(bad_len).ok());
}

TEST_CASE("net protocol: snapshot compression round-trip and ratio on sparse save data") {
    std::vector<std::uint8_t> raw(256 * 1024, 0u);
    // Inject structured repeating blocks + non-zero data like an island save
    for (std::size_t i = 0; i < 4096; ++i) {
        raw[1024 + i] = static_cast<std::uint8_t>((i * 17) & 0xFFu);
        raw[65536 + i] = static_cast<std::uint8_t>((i * 17) & 0xFFu);
    }
    for (std::size_t i = 0; i < 200; ++i) {
        raw[200000 + i] = static_cast<std::uint8_t>(i ^ 0x5Au);
    }

    const auto comp = compress_bytes(raw);
    CHECK(comp.size() < raw.size() / 4); // must achieve strong compression on sparse state

    auto decomp = decompress_bytes(comp);
    REQUIRE(decomp.ok());
    CHECK(decomp.value() == raw);

    // Negative control: corrupted length fails cleanly
    auto corrupt = comp;
    corrupt.resize(corrupt.size() - 5);
    CHECK(!decompress_bytes(corrupt).ok());

    // Edge cases: empty, 1..7 bytes, overlapping RLE strides (1, 2, 3, 4), incompressible noise,
    // and legacy v1 stream backwards compatibility.
    for (std::size_t sz : {std::size_t{0}, std::size_t{1}, std::size_t{3}, std::size_t{7},
                           std::size_t{64}}) {
        std::vector<std::uint8_t> small(sz);
        for (std::size_t i = 0; i < sz; ++i) {
            small[i] = static_cast<std::uint8_t>((i * 37u + 11u) & 0xFFu);
        }
        const auto c = compress_bytes(small);
        const auto d = decompress_bytes(c);
        REQUIRE(d.ok());
        CHECK(d.value() == small);
    }
    for (std::size_t stride : {std::size_t{1}, std::size_t{2}, std::size_t{3}, std::size_t{4}}) {
        std::vector<std::uint8_t> rle(8192);
        for (std::size_t i = 0; i < rle.size(); ++i) {
            rle[i] = static_cast<std::uint8_t>(0x30u + (i % stride));
        }
        const auto c = compress_bytes(rle);
        CHECK(c.size() < 128u);
        const auto d = decompress_bytes(c);
        REQUIRE(d.ok());
        CHECK(d.value() == rle);
    }
    // Legacy v1 stream: orig_sz=6, literal 3 bytes {1,2,3}, zero-run 3 bytes {0,0,0}
    const std::vector<std::uint8_t> legacy_v1 = {6, 0, 0, 0, 0x02, 1, 2, 3, 0x80};
    const auto d_v1 = decompress_bytes(legacy_v1);
    REQUIRE(d_v1.ok());
    CHECK(d_v1.value() == std::vector<std::uint8_t>{1, 2, 3, 0, 0, 0});
    // Zip-bomb guard: rejects declared size > max_output_bytes
    CHECK(!decompress_bytes(comp, 1024u).ok());
}

TEST_CASE("net protocol: ReliableChannel out-of-order, duplicates, and loss recovery") {
    ReliableChannel tx, rx;
    for (std::uint8_t i = 1; i <= 10; ++i) {
        tx.enqueue(MsgType::ChatMsg, {i});
    }
    auto batch = tx.poll_tx(1000, 50);
    REQUIRE(batch.size() == 10);

    // Deliver out of order, drop seq 3 and 7, duplicate seq 2
    std::vector<std::uint8_t> delivered_vals;
    auto feed = [&](const ReliableChannel::OutgoingPacket& p) {
        for (const auto& m : rx.on_rx(p.seq, p.type, p.payload)) {
            delivered_vals.push_back(m.payload[0]);
        }
    };
    feed(batch[0]); // 1 -> delivered
    feed(batch[1]); // 2 -> delivered
    feed(batch[1]); // dup 2 -> ignored
    feed(batch[3]); // 4 -> buffered
    feed(batch[4]); // 5 -> buffered
    feed(batch[5]); // 6 -> buffered
    feed(batch[7]); // 8 -> buffered
    feed(batch[8]); // 9 -> buffered
    feed(batch[9]); // 10 -> buffered

    CHECK(delivered_vals == std::vector<std::uint8_t>{1, 2});

    // Selective ACK back to sender: ack=10, missing 3 and 7
    tx.on_ack(rx.rx_ack(), rx.rx_ack_bits());
    CHECK(tx.unacked_count() == 2); // only seq 3 and seq 7 remain unacked!

    // Advance time past RTO -> sender retransmits ONLY seq 3 and seq 7
    auto retries = tx.poll_tx(1500, 50);
    REQUIRE(retries.size() == 2);
    CHECK(retries[0].seq == 3);
    CHECK(retries[1].seq == 7);

    feed(retries[0]); // unlocks 3,4,5,6
    CHECK(delivered_vals == std::vector<std::uint8_t>{1, 2, 3, 4, 5, 6});
    feed(retries[1]); // unlocks 7,8,9,10
    CHECK(delivered_vals == std::vector<std::uint8_t>{1, 2, 3, 4, 5, 6, 7, 8, 9, 10});

    tx.on_ack(rx.rx_ack(), rx.rx_ack_bits());
    CHECK(tx.unacked_count() == 0);
}

TEST_CASE("net protocol: wide-window cumulative ACK + extended SACK never deadlocks on seq-1 drop") {
    ReliableChannel tx, rx;
    tx.set_max_window(128);
    tx.set_max_burst(64);
    for (std::uint32_t i = 1; i <= 160; ++i) {
        tx.enqueue(MsgType::SnapshotChunk, {static_cast<std::uint8_t>(i & 0xFFu)});
    }
    std::uint64_t now = 1000;
    std::uint32_t delivered = 0;
    bool dropped_first = false;
    bool saw_fast_rtx = false;
    for (int step = 0; step < 30 && delivered < 160; ++step) {
        now += 35; // < 200ms RTO, proving SACK fast-retransmit recovers seq 1!
        const auto pkts = tx.poll_tx(now, 50);
        for (const auto& p : pkts) {
            if (!dropped_first && p.seq == 1) {
                dropped_first = true;
                continue; // drop seq 1 while 2..64 arrive!
            }
            if (dropped_first && p.seq == 1 && now < 1200) {
                saw_fast_rtx = true;
            }
            delivered += static_cast<std::uint32_t>(rx.on_rx(p.seq, p.type, p.payload).size());
        }
        if (rx.has_extended_sack()) {
            tx.on_extended_sack(rx.rx_ack(), rx.rx_extended_sack());
        } else {
            tx.on_ack(rx.rx_ack(), rx.rx_ack_bits());
        }
    }
    CHECK(saw_fast_rtx);
    CHECK(delivered == 160u);
    CHECK(tx.unacked_count() == 0u);

    // OOM guard: far-future sequence numbers beyond kMaxReorderWindow are rejected cleanly
    CHECK(rx.on_rx(100000u, MsgType::ChatMsg, {1, 2, 3}).empty());
    CHECK(rx.rx_ack() == 160u);
}

TEST_CASE("net transport: RFC 5389 STUN binding request & XOR-MAPPED-ADDRESS response") {
    const std::array<std::uint8_t, 12> txid{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    const auto req = UdpTransport::build_stun_binding_request(txid);
    REQUIRE(req.size() == 20u);
    CHECK(req[0] == 0x00u);
    CHECK(req[1] == 0x01u);
    CHECK(req[4] == 0x21u);

    // Synthetic STUN Binding Success Response with XOR-MAPPED-ADDRESS for 203.0.113.42:15030
    std::vector<std::uint8_t> resp(32u, 0u);
    resp[0] = 0x01u;
    resp[1] = 0x01u;
    resp[2] = 0x00u;
    resp[3] = 0x0Cu; // 12 bytes of attributes
    resp[4] = 0x21u;
    resp[5] = 0x12u;
    resp[6] = 0xA4u;
    resp[7] = 0x42u;
    for (std::size_t i = 0; i < 12u; ++i) {
        resp[8 + i] = txid[i];
    }
    resp[20] = 0x00u;
    resp[21] = 0x20u; // XOR-MAPPED-ADDRESS
    resp[22] = 0x00u;
    resp[23] = 0x08u; // len 8
    resp[25] = 0x01u; // IPv4
    const std::uint16_t xport = static_cast<std::uint16_t>(15030u ^ 0x2112u);
    resp[26] = static_cast<std::uint8_t>(xport >> 8);
    resp[27] = static_cast<std::uint8_t>(xport & 0xFFu);
    const std::uint32_t xip = ((203u << 24) | (0u << 16) | (113u << 8) | 42u) ^ 0x2112A442u;
    resp[28] = static_cast<std::uint8_t>((xip >> 24) & 0xFFu);
    resp[29] = static_cast<std::uint8_t>((xip >> 16) & 0xFFu);
    resp[30] = static_cast<std::uint8_t>((xip >> 8) & 0xFFu);
    resp[31] = static_cast<std::uint8_t>(xip & 0xFFu);

    const auto pub = UdpTransport::parse_stun_binding_response(resp, txid);
    REQUIRE(pub.has_value());
    CHECK(pub->ip_string() == "203.0.113.42");
    CHECK(pub->port == 15030u);

    // Wrong txid rejected
    auto bad_tx = txid;
    bad_tx[0] ^= 0xFFu;
    CHECK_FALSE(UdpTransport::parse_stun_binding_response(resp, bad_tx).has_value());
}
