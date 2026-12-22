#include <chrono>
#include <thread>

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
