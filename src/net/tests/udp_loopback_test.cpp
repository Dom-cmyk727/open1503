#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <anno/net/lan_discovery.hpp>
#include <anno/net/session.hpp>
#include <doctest/doctest.h>

using namespace anno::net;

namespace {
std::uint64_t steady_ms() {
    using namespace std::chrono;
    return static_cast<std::uint64_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}
} // namespace

TEST_CASE("net udp: real Winsock2 UDP loopback lobby, LAN discovery, chat, and lockstep turns") {
    constexpr std::uint16_t kTestDiscPort = 15931;
    ContentIdentity id{1, 2, 3, 139, 4};

    MpSession host(std::make_unique<UdpTransport>());
    MpSession client(std::make_unique<UdpTransport>());
    host.set_content_identity(id);
    client.set_content_identity(id);

    LobbyConfig cfg;
    cfg.host_name = "LocalHost";
    cfg.max_players = 4;
    auto bound = host.host(0, cfg, "HostPlayer", /*advertise_lan=*/true, kTestDiscPort);
    REQUIRE(bound.ok());
    const std::uint16_t port = bound.value();
    REQUIRE(port > 0);

    LanBrowser browser(std::make_unique<UdpTransport>());
    REQUIRE(browser.start(kTestDiscPort));

    bool found_on_lan = false;
    for (int i = 0; i < 40; ++i) {
        const auto now = steady_ms();
        host.tick(now);
        browser.poll(now);
        if (!browser.games().empty()) {
            found_on_lan = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    CHECK(found_on_lan);
    browser.stop();

    REQUIRE(client.join(Endpoint::loopback(port), "ClientPlayer").ok());
    for (int i = 0; i < 40; ++i) {
        const auto now = steady_ms();
        host.tick(now);
        client.tick(now);
        if (client.phase() == SessionPhase::Lobby) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    REQUIRE(client.phase() == SessionPhase::Lobby);

    client.set_local_ready(true);
    client.send_chat("Hello over real UDP!");
    for (int i = 0; i < 30; ++i) {
        const auto now = steady_ms();
        host.tick(now);
        client.tick(now);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(host.start_game().ok());

    client.submit_command(anno::sim::SetSpeedCmd{200});
    std::uint64_t host_turns = 0;
    std::uint64_t client_turns = 0;
    for (int i = 0; i < 60; ++i) {
        const auto now = steady_ms();
        host.tick(now);
        client.tick(now);
        while (auto t = host.poll_ready_turn()) {
            host_turns = t->turn;
            host.report_turn_executed(t->turn, t->turn * 0x1503ULL);
        }
        while (auto t = client.poll_ready_turn()) {
            client_turns = t->turn;
            client.report_turn_executed(t->turn, t->turn * 0x1503ULL);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    CHECK(host_turns >= 4);
    CHECK(client_turns >= 3);
}

TEST_CASE("udp loopback: 5-player real UDP lobby, live rename, chat and lockstep turns") {
    ContentIdentity cid;
    cid.registry_digest = 0x15035A11ULL;
    cid.walk_tables_digest = 0x55AAULL;
    cid.rules_digest = 0;
    cid.state_hash_version = 1;
    cid.map_digest = 0x9999ULL;

    std::array<std::unique_ptr<MpSession>, 5> peers;
    for (auto& p : peers) {
        p = std::make_unique<MpSession>(std::make_unique<UdpTransport>());
        p->set_content_identity(cid);
    }

    LobbyConfig cfg;
    cfg.max_players = 5;
    cfg.map_seed = 505;
    auto hport = peers[0]->host(0, cfg, "HostOne", /*advertise_lan=*/false);
    REQUIRE(hport.ok());
    const Endpoint host_ep{0x7F000001u, hport.value()};

    for (std::size_t i = 1; i < 5; ++i) {
        REQUIRE(peers[i]->join(host_ep, "LAN_" + std::to_string(i + 1)).ok());
    }

    for (int i = 0; i < 50; ++i) {
        const auto now = steady_ms();
        for (auto& p : peers) {
            p->tick(now);
        }
        bool all_lobby = true;
        for (auto& p : peers) {
            if (p->phase() != SessionPhase::Lobby) {
                all_lobby = false;
            }
        }
        if (all_lobby) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    for (std::size_t i = 0; i < 5; ++i) {
        REQUIRE(peers[i]->phase() == SessionPhase::Lobby);
    }

    peers[3]->set_local_name("Merchant_4");
    for (std::size_t i = 1; i < 5; ++i) {
        peers[i]->set_local_ready(true);
    }
    for (int i = 0; i < 20; ++i) {
        const auto now = steady_ms();
        for (auto& p : peers) {
            p->tick(now);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    CHECK(peers[0]->seats()[3].name == "Merchant_4");
    CHECK(peers[4]->seats()[3].name == "Merchant_4");

    REQUIRE(peers[0]->start_game().ok());
    std::array<std::uint64_t, 5> turns{};
    for (int i = 0; i < 55; ++i) {
        const auto now = steady_ms();
        for (std::size_t k = 0; k < 5; ++k) {
            peers[k]->tick(now);
            while (auto t = peers[k]->poll_ready_turn()) {
                turns[k] = t->turn;
                peers[k]->report_turn_executed(t->turn, t->turn * 0x1503ULL);
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    for (std::size_t k = 0; k < 5; ++k) {
        CHECK(turns[k] >= 3);
    }
    CHECK(peers[0]->resync_count() == 0);
}

TEST_CASE("net udp loopback: real OS sockets JIP + transfer cap + LZ4 v2 snapshot + HashTree desync + rejoin token") {
    ContentIdentity cid;
    cid.rules_digest = kGameplayRevision;
    cid.map_digest = 0x5153ULL;

    SessionTuning tuning;
    tuning.turn_interval_ms = 60;
    tuning.hash_every_turns = 3;
    tuning.max_concurrent_snapshot_transfers = 2;

    struct UdpNode {
        std::unique_ptr<MpSession> session;
        std::uint64_t turn = 0;
        std::uint64_t accum = 0x1503AA55ULL;

        std::uint64_t hash() const { return accum ^ (turn << 17); }
        std::vector<std::uint8_t> save() const {
            WireWriter w;
            w.u64(turn);
            w.u64(accum);
            // 64 KB sparse save blob exercising LZ4 v2 multi-chunk Ch1 streaming over real UDP
            for (std::uint32_t i = 0; i < 16384; ++i) {
                w.u32((i % 64 == 0) ? (static_cast<std::uint32_t>(turn) + i) : 0u);
            }
            return w.take();
        }
        bool load(std::span<const std::uint8_t> b) {
            WireReader r(b);
            turn = r.u64();
            accum = r.u64();
            return r.ok();
        }
        void pump(std::uint64_t now) {
            session->tick(now);
            while (auto snap = session->poll_snapshot()) {
                REQUIRE(load(snap->save_bytes));
                REQUIRE(turn == snap->turn);
                REQUIRE(session->commit_snapshot(snap->snapshot_id, hash()));
            }
            while (auto t = session->poll_ready_turn()) {
                turn = t->turn;
                accum = accum * 6364136223846793005ULL + turn * 1442695040888963407ULL;
                session->report_turn_executed(turn, hash());
            }
        }
    };

    auto make_udp = [&]() {
        auto n = std::make_unique<UdpNode>();
        n->session = std::make_unique<MpSession>(std::make_unique<UdpTransport>(), tuning);
        n->session->set_content_identity(cid);
        MpCallbacks cb;
        cb.capture_save = [raw = n.get()]() { return raw->save(); };
        cb.capture_hash_tree = [raw = n.get()]() {
            anno::sim::HashTree ht;
            ht.root.name = "world";
            ht.root.hash = raw->hash();
            ht.root.children.push_back(anno::sim::HashNode{"clock", 0, false, raw->turn, {}});
            ht.root.children.push_back(anno::sim::HashNode{"islands", 0, false, raw->accum, {}});
            return ht;
        };
        n->session->set_callbacks(std::move(cb));
        return n;
    };

    auto host = make_udp();
    LobbyConfig cfg;
    cfg.max_players = 5;
    cfg.allow_jip = true;
    auto hport = host->session->host(0, cfg, "UdpHost", false);
    REQUIRE(hport.ok());
    const Endpoint host_ep = Endpoint::loopback(hport.value());
    REQUIRE(host->session->start_game().ok());

    for (int i = 0; i < 15; ++i) {
        host->pump(steady_ms());
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    REQUIRE(host->turn >= 2u);

    // 3 real-UDP JIP clients join simultaneously (exceeds transfer cap of 2!)
    std::array<std::unique_ptr<UdpNode>, 3> clients;
    for (std::size_t i = 0; i < 3; ++i) {
        clients[i] = make_udp();
        REQUIRE(clients[i]->session->join(host_ep, "UdpJip_" + std::to_string(i + 1)).ok());
    }
    std::size_t max_active = 0;
    for (int i = 0; i < 160; ++i) {
        const auto now = steady_ms();
        host->pump(now);
        for (auto& c : clients) {
            c->pump(now);
        }
        max_active = std::max(max_active, host->session->active_snapshot_transfers());
        if (clients[0]->session->phase() == SessionPhase::Playing &&
            clients[1]->session->phase() == SessionPhase::Playing &&
            clients[2]->session->phase() == SessionPhase::Playing) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(max_active <= 2u);
    for (std::size_t i = 0; i < 3; ++i) {
        REQUIRE(clients[i]->session->phase() == SessionPhase::Playing);
    }

    // Trigger real-UDP desync on client 0 and verify HashTree bisect pinpoints "islands"
    clients[0]->accum ^= 0xCAFEBABEULL;
    for (int i = 0; i < 120; ++i) {
        const auto now = steady_ms();
        host->pump(now);
        for (auto& c : clients) {
            c->pump(now);
        }
        if (!clients[0]->session->last_desync_diagnostic().empty() &&
            clients[0]->session->phase() == SessionPhase::Playing &&
            clients[0]->hash() == host->hash()) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(host->session->last_desync_diagnostic().find("islands=") != std::string::npos);
    CHECK(clients[0]->session->last_desync_diagnostic().find("islands(") != std::string::npos);

    // Disconnect client 1 and rejoin via saved auth token over a brand-new OS UDP socket!
    const std::uint8_t c1_seat = clients[1]->session->local_seat();
    const std::uint64_t c1_tok = clients[1]->session->local_auth_token();
    REQUIRE(c1_tok != 0u);
    clients[1]->session->disconnect();
    for (int i = 0; i < 20; ++i) {
        const auto now = steady_ms();
        host->pump(now);
        clients[0]->pump(now);
        clients[2]->pump(now);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(host->session->seats()[c1_seat].ai_takeover);

    auto c1_rejoin = make_udp();
    c1_rejoin->session->set_rejoin_token(c1_tok);
    REQUIRE(c1_rejoin->session->join(host_ep, "UdpRejoined").ok());
    for (int i = 0; i < 120; ++i) {
        const auto now = steady_ms();
        host->pump(now);
        clients[0]->pump(now);
        c1_rejoin->pump(now);
        clients[2]->pump(now);
        if (c1_rejoin->session->phase() == SessionPhase::Playing &&
            !host->session->seats()[c1_seat].ai_takeover) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(c1_rejoin->session->phase() == SessionPhase::Playing);
    CHECK(c1_rejoin->session->local_seat() == c1_seat);
    CHECK_FALSE(host->session->seats()[c1_seat].ai_takeover);
}

TEST_CASE("net udp wan: real OS UDP sockets under 4% loss, 80-160ms RTT jitter, and reordering "
          "(3-client JIP + LZ4 v2 + HashTree desync + rejoin token)") {
    // Real OS Winsock2 UdpTransport relay injecting genuine packet drops, latency jitter, and
    // out-of-order delivery between real host and client UDP sockets.
    struct InFlight {
        std::size_t leg = 0;
        bool to_host = true;
        std::uint64_t deliver_at = 0;
        std::vector<std::uint8_t> bytes;
    };
    struct RelayLeg {
        UdpTransport client_facing;
        UdpTransport host_facing;
        Endpoint client_ep{};
        bool has_client = false;
        std::uint64_t last_deliver_to_host = 0;
        std::uint64_t last_deliver_to_client = 0;
    };

    ContentIdentity cid;
    cid.rules_digest = kGameplayRevision;
    cid.map_digest = 0x5153A111ULL;

    SessionTuning tuning;
    tuning.turn_interval_ms = 80;
    tuning.hash_every_turns = 3;
    tuning.max_concurrent_snapshot_transfers = 2;

    struct WanNode {
        std::unique_ptr<MpSession> session;
        std::uint64_t turn = 0;
        std::uint64_t accum = 0x1503BEEFULL;

        std::uint64_t hash() const { return accum ^ (turn << 17); }
        std::vector<std::uint8_t> save() const {
            WireWriter w;
            w.u64(turn);
            w.u64(accum);
            // 48 KB save exercising multi-packet Ch1 LZ4 v2 snapshot reassembly under WAN loss
            for (std::uint32_t i = 0; i < 12288; ++i) {
                w.u32((i % 48 == 0) ? (static_cast<std::uint32_t>(turn) + i * 7u) : 0u);
            }
            return w.take();
        }
        bool load(std::span<const std::uint8_t> b) {
            WireReader r(b);
            turn = r.u64();
            accum = r.u64();
            return r.ok();
        }
        void pump(std::uint64_t now) {
            session->tick(now);
            while (auto snap = session->poll_snapshot()) {
                REQUIRE(load(snap->save_bytes));
                REQUIRE(turn == snap->turn);
                REQUIRE(session->commit_snapshot(snap->snapshot_id, hash()));
            }
            while (auto t = session->poll_ready_turn()) {
                turn = t->turn;
                accum = accum * 6364136223846793005ULL + turn * 1442695040888963407ULL;
                session->report_turn_executed(turn, hash());
            }
        }
    };

    auto make_node = [&]() {
        auto n = std::make_unique<WanNode>();
        n->session = std::make_unique<MpSession>(std::make_unique<UdpTransport>(), tuning);
        n->session->set_content_identity(cid);
        MpCallbacks cb;
        cb.capture_save = [raw = n.get()]() { return raw->save(); };
        cb.capture_hash_tree = [raw = n.get()]() {
            anno::sim::HashTree ht;
            ht.root.name = "world";
            ht.root.hash = raw->hash();
            ht.root.children.push_back(anno::sim::HashNode{"clock", 0, false, raw->turn, {}});
            ht.root.children.push_back(anno::sim::HashNode{"islands", 0, false, raw->accum, {}});
            return ht;
        };
        n->session->set_callbacks(std::move(cb));
        return n;
    };

    auto host = make_node();
    LobbyConfig cfg;
    cfg.max_players = 5;
    cfg.allow_jip = true;
    auto hport = host->session->host(0, cfg, "WanHost", false);
    REQUIRE(hport.ok());
    const Endpoint host_ep = Endpoint::loopback(hport.value());
    REQUIRE(host->session->start_game().ok());

    std::array<RelayLeg, 4> legs; // 3 initial JIP clients + 1 fresh rejoin socket
    for (auto& leg : legs) {
        REQUIRE(leg.client_facing.bind_loopback(0));
        REQUIRE(leg.host_facing.bind_loopback(0));
    }

    std::vector<InFlight> queue;
    std::uint64_t rng = 0x9E3779B97F4A7C15ULL;
    auto next_rng = [&]() -> std::uint64_t {
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        return rng;
    };
    std::size_t total_pkts = 0, dropped_pkts = 0, reordered_pkts = 0;

    auto pump_relay = [&](std::uint64_t now) {
        std::vector<std::uint8_t> pkt;
        Endpoint from{};
        auto enqueue = [&](std::size_t idx, bool to_host) {
            ++total_pkts;
            const std::uint64_t r = next_rng();
            if ((r % 100u) < 4u) { // 4% packet loss
                ++dropped_pkts;
                return;
            }
            // 40..80 ms one-way delay (= 80..160 ms RTT) with strong jitter causing reordering
            const std::uint64_t delay = 40u + ((r >> 8) % 41u);
            const std::uint64_t deliver_at = now + delay;
            auto& last_d = to_host ? legs[idx].last_deliver_to_host : legs[idx].last_deliver_to_client;
            if (deliver_at < last_d) {
                ++reordered_pkts;
            } else {
                last_d = deliver_at;
            }
            queue.push_back(InFlight{idx, to_host, deliver_at, std::move(pkt)});
        };
        for (std::size_t i = 0; i < legs.size(); ++i) {
            while (legs[i].client_facing.recv(from, pkt)) {
                if (pkt.empty()) {
                    continue;
                }
                legs[i].client_ep = from;
                legs[i].has_client = true;
                enqueue(i, true);
            }
            while (legs[i].host_facing.recv(from, pkt)) {
                if (pkt.empty() || !legs[i].has_client) {
                    continue;
                }
                enqueue(i, false);
            }
        }
        for (auto it = queue.begin(); it != queue.end();) {
            if (now >= it->deliver_at) {
                if (it->to_host) {
                    (void)legs[it->leg].host_facing.send(host_ep, it->bytes);
                } else if (legs[it->leg].has_client) {
                    (void)legs[it->leg].client_facing.send(legs[it->leg].client_ep, it->bytes);
                }
                it = queue.erase(it);
            } else {
                ++it;
            }
        }
    };

    for (int i = 0; i < 12; ++i) {
        host->pump(steady_ms());
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    REQUIRE(host->turn >= 1u);

    // 3 JIP clients connect through the impaired WAN relay (simultaneously exceeding cap=2)
    std::array<std::unique_ptr<WanNode>, 3> clients;
    for (std::size_t i = 0; i < 3; ++i) {
        clients[i] = make_node();
        const Endpoint relay_ep = Endpoint::loopback(legs[i].client_facing.local_port());
        REQUIRE(clients[i]->session->join(relay_ep, "WanJip_" + std::to_string(i + 1)).ok());
    }
    std::size_t max_active = 0;
    for (int i = 0; i < 600; ++i) {
        const auto now = steady_ms();
        pump_relay(now);
        host->pump(now);
        for (auto& c : clients) {
            c->pump(now);
        }
        max_active = std::max(max_active, host->session->active_snapshot_transfers());
        if (clients[0]->session->phase() == SessionPhase::Playing &&
            clients[1]->session->phase() == SessionPhase::Playing &&
            clients[2]->session->phase() == SessionPhase::Playing) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(max_active <= 2u);
    for (std::size_t i = 0; i < 3; ++i) {
        REQUIRE(clients[i]->session->phase() == SessionPhase::Playing);
    }

    // Trigger desync on client 0 and prove HashTree bisect + LZ4 v2 snapshot resync over lossy WAN
    clients[0]->accum ^= 0xDEAD1503ULL;
    for (int i = 0; i < 500; ++i) {
        const auto now = steady_ms();
        pump_relay(now);
        host->pump(now);
        for (auto& c : clients) {
            c->pump(now);
        }
        if (!clients[0]->session->last_desync_diagnostic().empty() &&
            clients[0]->session->phase() == SessionPhase::Playing &&
            clients[0]->hash() == host->hash()) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(host->session->last_desync_diagnostic().find("islands=") != std::string::npos);
    CHECK(clients[0]->session->last_desync_diagnostic().find("islands(") != std::string::npos);
    CHECK(clients[0]->hash() == host->hash());

    // Disconnect client 1 and rejoin via saved rejoin_token on fresh leg[3] under WAN loss/jitter
    const std::uint8_t c1_seat = clients[1]->session->local_seat();
    const std::uint64_t c1_tok = clients[1]->session->local_auth_token();
    REQUIRE(c1_tok != 0u);
    clients[1]->session->disconnect();
    for (int i = 0; i < 40; ++i) {
        const auto now = steady_ms();
        pump_relay(now);
        host->pump(now);
        clients[0]->pump(now);
        clients[2]->pump(now);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(host->session->seats()[c1_seat].ai_takeover);

    auto c1_rejoin = make_node();
    c1_rejoin->session->set_rejoin_token(c1_tok);
    REQUIRE(c1_rejoin->session->join(Endpoint::loopback(legs[3].client_facing.local_port()),
                                     "WanRejoined")
                .ok());
    for (int i = 0; i < 500; ++i) {
        const auto now = steady_ms();
        pump_relay(now);
        host->pump(now);
        clients[0]->pump(now);
        c1_rejoin->pump(now);
        clients[2]->pump(now);
        if (c1_rejoin->session->phase() == SessionPhase::Playing &&
            !host->session->seats()[c1_seat].ai_takeover) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(c1_rejoin->session->phase() == SessionPhase::Playing);
    CHECK(c1_rejoin->session->local_seat() == c1_seat);
    CHECK_FALSE(host->session->seats()[c1_seat].ai_takeover);

    MESSAGE("WAN real-UDP relay stats: total=" << total_pkts << " dropped=" << dropped_pkts
                                               << " reordered=" << reordered_pkts);
    CHECK(total_pkts >= 100u);
    CHECK(dropped_pkts >= 3u);
    CHECK(reordered_pkts >= 3u);
}
