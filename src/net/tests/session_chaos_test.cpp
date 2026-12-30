#include <algorithm>
#include <cstdint>
#include <memory>
#include <vector>

#include <anno/formats/bytes.hpp>
#include <anno/net/session.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <doctest/doctest.h>

using namespace anno::net;

namespace {

/// Tiny deterministic state machine mirroring World::run_turn / save / load / state_hash
/// so multiplayer protocol chaos tests run fast and prove exact convergence.
struct MockWorld {
    std::uint64_t turn = 0;
    std::uint64_t accum = 0x15030001ULL;
    std::uint32_t cmds_applied = 0;
    std::uint32_t speed_pct = 100;

    void apply_turn(const AuthoritativeTurn& t) {
        REQUIRE(t.turn == turn + 1);
        turn = t.turn;
        accum = (accum * 6364136223846793005ULL + turn * 1442695040888963407ULL) ^ t.step_ms;
        for (const auto& e : t.entries) {
            ++cmds_applied;
            accum ^= (static_cast<std::uint64_t>(e.command.issuer.v) << 32) ^ e.seq;
            if (const auto* sp = std::get_if<anno::sim::SetSpeedCmd>(&e.command.body)) {
                speed_pct = sp->percent;
                accum ^= sp->percent * 2654435761ULL;
            } else if (const auto* mv = std::get_if<anno::sim::MoveCmd>(&e.command.body)) {
                accum ^= static_cast<std::uint64_t>(mv->target_x_q8) * std::uint64_t{1315423911} +
                         static_cast<std::uint64_t>(mv->target_y_q8);
            }
        }
    }

    [[nodiscard]] std::uint64_t state_hash() const {
        return accum ^ (turn << 17) ^ (static_cast<std::uint64_t>(cmds_applied) << 40);
    }

    [[nodiscard]] std::vector<std::uint8_t> save() const {
        WireWriter w;
        w.u64(turn);
        w.u64(accum);
        w.u32(cmds_applied);
        w.u32(speed_pct);
        // Pad with 16 KB deterministic data to exercise multi-chunk snapshot streaming
        for (std::uint32_t i = 0; i < 4096; ++i) {
            w.u32((i % 16 == 0) ? (cmds_applied + i) : 0u);
        }
        return w.take();
    }

    bool load(std::span<const std::uint8_t> bytes) {
        WireReader r(bytes);
        turn = r.u64();
        accum = r.u64();
        cmds_applied = r.u32();
        speed_pct = r.u32();
        return r.ok();
    }
};

struct PeerNode {
    std::unique_ptr<MpSession> session;
    MockWorld world;
    bool started = false;

    void pump(std::uint64_t now_ms) {
        session->tick(now_ms);
        while (auto snap = session->poll_snapshot()) {
            MockWorld staged;
            REQUIRE(staged.load(snap->save_bytes));
            REQUIRE(staged.turn == snap->turn);
            const std::uint64_t h = staged.state_hash();
            if (session->commit_snapshot(snap->snapshot_id, h)) {
                world = std::move(staged);
            }
        }
        while (auto t = session->poll_ready_turn()) {
            world.apply_turn(*t);
            session->report_turn_executed(world.turn, world.state_hash());
        }
    }
};

} // namespace

TEST_CASE("MpSession gameplay revision rejects old builds in lobby, JIP and endpoint reuse") {
    SimNetwork net;
    MpSession host(net.create_endpoint());
    MpSession client(net.create_endpoint());
    ContentIdentity current;
    current.rules_digest = kGameplayRevision;
    CHECK(kGameplayRevision == 0x1503A01Au);
    ContentIdentity old = current;
    old.rules_digest = 0x1503E00Eu; // islands with small hills, more wildlife on large ones
    host.set_content_identity(current);
    LobbyConfig cfg;
    cfg.max_players = 3;
    cfg.allow_jip = true;
    REQUIRE(host.host(15030, cfg, "Host", false).ok());

    auto pump = [&]() {
        for (int i = 0; i < 10; ++i) {
            net.advance_to(net.now_ms() + 20u);
            host.tick(net.now_ms());
            client.tick(net.now_ms());
        }
    };
    auto reject_old_build = [&](std::uint16_t port) {
        client.set_content_identity(old);
        REQUIRE(client.join(host.local_endpoint(), "Alice", port).ok());
        pump();
        REQUIRE(client.phase() == SessionPhase::Disconnected);
        CHECK(client.last_error() == "Content mismatch: rules");
        CHECK(client.local_peer_id() == 0u);
    };

    reject_old_build(0);
    CHECK_FALSE(host.seats()[1].connected);
    client.set_content_identity(current);
    REQUIRE(client.join(host.local_endpoint(), "Alice").ok());
    pump();
    REQUIRE(client.phase() == SessionPhase::Lobby);
    client.set_local_ready(true);
    pump();
    REQUIRE(host.start_game().ok());
    pump();
    REQUIRE(client.phase() == SessionPhase::Playing);
    REQUIRE(host.current_turn() > 0u);

    // Drop without LeaveNotice. The old endpoint still looks connected to the host.
    const Endpoint previous = client.local_endpoint();
    net.kill_endpoint(previous);
    reject_old_build(previous.port);
    reject_old_build(0); // A fresh JIP endpoint must also fail before claiming the spare seat.
    CHECK_FALSE(host.seats()[2].connected);
    CHECK_FALSE(host.recovery_pending());
}

TEST_CASE("net session: 4-peer chaos lockstep + desync auto-resync + JIP + host migration") {
    SimNetwork net(0x55AA1503ULL);
    // Harsh real-world WAN/Wi-Fi chaos: 60ms base + 30ms jitter + 4% loss + 2% dup + 4% reorder
    net.set_conditions(SimNetConditions{60, 30, 40, 20, 40});

    SessionTuning tuning;
    tuning.turn_interval_ms = 100;
    tuning.hash_every_turns = 10;
    tuning.host_timeout_ms = 2500;
    tuning.client_grace_ms = 8000;

    ContentIdentity id{0x1111, 0x2222, 0x3333, 139, 0x4444};

    auto make_node = [&]() {
        auto n = std::make_unique<PeerNode>();
        n->session = std::make_unique<MpSession>(net.create_endpoint(), tuning);
        n->session->set_content_identity(id);
        MpCallbacks cb;
        cb.capture_save = [raw = n.get()]() { return raw->world.save(); };
        cb.on_game_start = [raw = n.get()](const LobbyConfig&, const std::vector<LobbySeat>&,
                                           std::uint8_t) { raw->started = true; };
        n->session->set_callbacks(std::move(cb));
        return n;
    };

    auto host = make_node();
    auto p1 = make_node();
    auto p2 = make_node();

    LobbyConfig cfg;
    cfg.max_players = 4;
    cfg.allow_jip = true;
    cfg.enhanced_rules = true;

    REQUIRE(host->session->host(15030, cfg, "Host", /*advertise_lan=*/false).ok());
    const Endpoint host_ep = host->session->local_endpoint();

    REQUIRE(p1->session->join(host_ep, "Alice").ok());
    REQUIRE(p2->session->join(host_ep, "Bob").ok());

    // Negative control: wrong content identity is rejected cleanly
    auto bad_peer = make_node();
    ContentIdentity bad_id = id;
    bad_id.rules_digest ^= 0xFF;
    bad_peer->session->set_content_identity(bad_id);
    REQUIRE(bad_peer->session->join(host_ep, "BadRules").ok());

    std::uint64_t now = 0;
    auto step_all = [&](std::vector<PeerNode*> nodes, std::uint64_t duration_ms) {
        for (std::uint64_t t = 0; t < duration_ms; t += 20) {
            now += 20;
            net.advance_to(now);
            for (PeerNode* n : nodes) {
                n->pump(now);
            }
        }
    };

    step_all({host.get(), p1.get(), p2.get(), bad_peer.get()}, 1500);
    CHECK(bad_peer->session->phase() == SessionPhase::Disconnected);
    CHECK(bad_peer->session->last_error().find("rules") != std::string::npos);

    REQUIRE(p1->session->phase() == SessionPhase::Lobby);
    REQUIRE(p2->session->phase() == SessionPhase::Lobby);

    p1->session->set_local_ready(true);
    p2->session->set_local_ready(true);
    p1->session->send_chat("Ready to sail!");
    step_all({host.get(), p1.get(), p2.get()}, 800);

    // Start match!
    REQUIRE(host->session->start_game().ok());
    step_all({host.get(), p1.get(), p2.get()}, 1500);
    CHECK(host->started);
    CHECK(p1->started);
    CHECK(p2->started);

    // Submit commands from all 3 players during live chaos match
    host->session->submit_command(anno::sim::MoveCmd{anno::sim::FigureId{1}, 100, 200});
    p1->session->submit_command(anno::sim::MoveCmd{anno::sim::FigureId{2}, 300, 400});
    p2->session->submit_command(anno::sim::MoveCmd{anno::sim::FigureId{3}, 500, 600});
    step_all({host.get(), p1.get(), p2.get()}, 2500);

    // Verify all 3 peers converged identically despite 4% loss + jitter + reorder
    CHECK(host->world.turn >= 20);
    // Let clients catch up on final in-flight turn
    const std::uint64_t min_turn = std::min({host->world.turn, p1->world.turn, p2->world.turn});
    CHECK(min_turn >= 18);
    CHECK(host->world.cmds_applied == 3);
    CHECK(p1->world.cmds_applied == 3);
    CHECK(p2->world.cmds_applied == 3);

    // --- TEST 2: Forced Desync -> Automatic Snapshot Resync ---
    p2->world.accum ^= 0xDEADBEEFULL; // inject artificial desync on Bob!
    step_all({host.get(), p1.get(), p2.get()}, 4500);
    CHECK(host->session->resync_count() >= 1);
    CHECK(p2->session->resync_count() >= 1);
    // Freeze new turns via pause momentarily so we compare exact same turn hash
    host->session->request_pause(true);
    step_all({host.get(), p1.get(), p2.get()}, 1200);
    CHECK(p2->world.turn == host->world.turn);
    CHECK(p2->world.state_hash() == host->world.state_hash());
    CHECK(p1->world.state_hash() == host->world.state_hash());
    host->session->request_pause(false);

    // --- TEST 3: Join-In-Progress (Charlie joins live at turn ~70 without pausing!) ---
    auto p3 = make_node();
    REQUIRE(p3->session->join(host_ep, "Charlie").ok());
    step_all({host.get(), p1.get(), p2.get(), p3.get()}, 4500);
    CHECK(p3->session->phase() == SessionPhase::Playing);
    p3->session->submit_command(anno::sim::MoveCmd{anno::sim::FigureId{4}, 777, 888});
    step_all({host.get(), p1.get(), p2.get(), p3.get()}, 2000);
    CHECK(host->world.cmds_applied == 4);
    CHECK(p3->world.cmds_applied == 4);

    // --- TEST 4: Short 1.5s network outage on Alice (zero drop, recovers from turn buffer!) ---
    net.cut_endpoint(p1->session->local_endpoint(), now + 1500);
    step_all({host.get(), p1.get(), p2.get(), p3.get()}, 3500);
    CHECK(p1->session->phase() == SessionPhase::Playing);
    CHECK(p1->world.cmds_applied == 4);

    // --- TEST 5: Brutal Host Kill -> Deterministic Host Migration to Seat 1 (Alice) ---
    net.kill_endpoint(host->session->local_endpoint());
    // Stop pumping dead host; pump survivors p1, p2, p3
    step_all({p1.get(), p2.get(), p3.get()}, 4000);
    // Verify deterministic lowest-seat election (whichever peer holds seat 1 became host!)
    int host_count = 0;
    for (PeerNode* n : {p1.get(), p2.get(), p3.get()}) {
        if (n->session->is_host()) {
            ++host_count;
            CHECK(n->session->local_seat() == 1);
            CHECK(n->session->host_migrations() >= 1);
        }
    }
    CHECK(host_count == 1);
    CHECK(p1->session->epoch() == 2);
    CHECK(p2->session->epoch() == 2);
    CHECK(p3->session->epoch() == 2);

    // Submit a command after host migration and verify all 3 survivors stay in lockstep!
    p2->session->submit_command(anno::sim::MoveCmd{anno::sim::FigureId{9}, 999, 111});
    step_all({p1.get(), p2.get(), p3.get()}, 2000);
    CHECK(p1->world.cmds_applied == 5);
    CHECK(p2->world.cmds_applied == 5);
    CHECK(p3->world.cmds_applied == 5);
}

TEST_CASE("session: 5-player LAN lockstep, Ch0 >1200B fragmentation, live rename & seat clamp") {
    SimNetwork net(0x5A1503ULL);
    net.set_conditions(SimNetConditions{12, 6, 20, 10, 15}); // 2% LAN loss + jitter/reorder

    ContentIdentity cid;
    cid.registry_digest = 0x1111;
    cid.walk_tables_digest = 0x2222;
    cid.rules_digest = 0;
    cid.state_hash_version = 1;
    cid.map_digest = 0x3333;

    auto make_node = [&]() {
        auto n = std::make_unique<PeerNode>();
        n->session = std::make_unique<MpSession>(net.create_endpoint());
        n->session->set_content_identity(cid);
        MpCallbacks cb;
        cb.capture_save = [raw = n.get()]() { return raw->world.save(); };
        n->session->set_callbacks(std::move(cb));
        return n;
    };

    std::array<std::unique_ptr<PeerNode>, 5> nodes;
    for (auto& n : nodes) {
        n = make_node();
    }

    LobbyConfig cfg;
    cfg.max_players = 5;
    cfg.map_seed = 1503;
    cfg.allow_jip = true;
    REQUIRE(nodes[0]->session->host(15030, cfg, "Governor", /*advertise_lan=*/false).ok());
    const Endpoint host_ep = nodes[0]->session->local_endpoint();

    // All 4 clients join with the SAME default name -> host deduplicates cleanly!
    for (std::size_t i = 1; i < 5; ++i) {
        REQUIRE(nodes[i]->session->join(host_ep, "Governor").ok());
    }

    std::uint64_t now = 100;
    auto step_all = [&](int ms) {
        for (int t = 0; t < ms; t += 20) {
            now += 20;
            net.advance_to(now);
            for (auto& n : nodes) {
                n->pump(now);
            }
        }
    };

    step_all(1200);
    for (std::size_t i = 0; i < 5; ++i) {
        REQUIRE(nodes[i]->session->phase() == SessionPhase::Lobby);
    }
    // Verify deduplicated distinct names across all 5 seats
    CHECK(nodes[0]->session->seats()[0].name == "Governor");
    CHECK(nodes[0]->session->seats()[1].name == "Governor (2)");
    CHECK(nodes[0]->session->seats()[4].name == "Governor (5)");

    // Verify live in-lobby rename propagates to all 5 peers
    const std::uint8_t n2_seat = nodes[2]->session->local_seat();
    nodes[2]->session->set_local_name("Captain_Three");
    nodes[0]->session->set_local_name("Admiral_Host");
    // Verify lowering max_players below 5 occupied seats is safely clamped to 5!
    LobbyConfig shrink = cfg;
    shrink.max_players = 2;
    nodes[0]->session->update_config(shrink);
    CHECK(nodes[0]->session->config().max_players == 5);

    for (std::size_t i = 1; i < 5; ++i) {
        nodes[i]->session->set_local_ready(true);
    }
    step_all(800);
    CHECK(nodes[0]->session->seats()[0].name == "Admiral_Host");
    CHECK(nodes[0]->session->seats()[n2_seat].name == "Captain_Three");
    CHECK(nodes[4]->session->seats()[n2_seat].name == "Captain_Three");

    REQUIRE(nodes[0]->session->start_game().ok());
    step_all(800);

    // Send an OVERSIZED BuildCmd (>2,000B, >120 placements -> forces Ch0 fragmentation!) from
    // ALL 5 peers in the SAME turn, forcing an even larger (>10 KB) fragmented TurnBundle!
    for (std::size_t i = 0; i < 5; ++i) {
        anno::sim::BuildCmd big;
        big.city = anno::sim::CityRef{anno::sim::IslandId{0}, anno::sim::CityNo{0}};
        for (int k = 0; k < 120; ++k) {
            big.placements.push_back(anno::sim::PlacementWire{
                anno::sim::TypeId{2520},
                static_cast<std::int32_t>(i * 20u + static_cast<std::size_t>(k % 20)),
                static_cast<std::int32_t>(k / 20), 0});
        }
        nodes[i]->session->submit_command(std::move(big));
    }
    step_all(3000);

    // Pause to align exact turn across all 5 peers and verify bit-identical hashes & 0 resyncs!
    nodes[0]->session->request_pause(true);
    step_all(800);
    const std::uint64_t expected_hash = nodes[0]->world.state_hash();
    for (std::size_t i = 0; i < 5; ++i) {
        CHECK(nodes[i]->world.cmds_applied == 5);
        CHECK(nodes[i]->world.state_hash() == expected_hash);
    }
    CHECK(nodes[0]->session->resync_count() == 0);
}

TEST_CASE("lobby 10-colour picker prevents occupied collisions and allows Open slot colours") {
    SimNetwork net(9191);
    ContentIdentity cid;
    cid.registry_digest = 0x1111;
    cid.walk_tables_digest = 0x2222;
    cid.state_hash_version = 1;
    cid.map_digest = 0x3333;

    auto make_node = [&]() {
        auto n = std::make_unique<PeerNode>();
        n->session = std::make_unique<MpSession>(net.create_endpoint());
        n->session->set_content_identity(cid);
        MpCallbacks cb;
        cb.capture_save = [raw = n.get()]() { return raw->world.save(); };
        n->session->set_callbacks(std::move(cb));
        return n;
    };

    auto host = make_node();
    auto client = make_node();

    LobbyConfig cfg;
    cfg.max_players = 5;
    cfg.resources = 2;
    cfg.starting_gold = 15000;
    cfg.sandbox_mode = true;
    cfg.ai_mode = 1;
    cfg.ai_subsidy = true;
    CHECK_FALSE(cfg.allow_golondrina);
    cfg.allow_golondrina = true;
    CHECK(cfg.wildlife_density == 1u);
    cfg.wildlife_density = 3u;
    CHECK(cfg.gameplay == anno::sim::GameplayRules{});
    cfg.gameplay = {anno::sim::kFiresOff, 0u, 75u};
    cfg.choices = {3u, 0u, 1u};

    REQUIRE(host->session->host(15040, cfg, "Host", /*advertise_lan=*/false).ok());
    REQUIRE(client->session->join(host->session->local_endpoint(), "Client").ok());

    std::uint64_t now = 100;
    auto step_both = [&](int ms) {
        for (int t = 0; t < ms; t += 20) {
            now += 20;
            net.advance_to(now);
            host->pump(now);
            client->pump(now);
        }
    };

    step_both(1000);
    REQUIRE(client->session->phase() == SessionPhase::Lobby);
    // Seats: 0=Host (col 0), 1=Client (col 1), 2..4=Open (col 2,3,4).
    CHECK(host->session->seats()[0].colour == 0);
    CHECK(host->session->seats()[1].colour == 1);

    // Host picks colour 9 (10-colour palette) and tries Client's colour 1 (blocked!).
    host->session->set_local_colour(9);
    CHECK(host->session->seats()[0].colour == 9);
    host->session->set_local_colour(1); // occupied by Client -> refused
    CHECK(host->session->seats()[0].colour == 9);
    // Host picks colour 2 (currently held by Open slot 2) -> ALLOWED!
    host->session->set_local_colour(2);
    CHECK(host->session->seats()[0].colour == 2);

    // Toggle Open slot 2 to AI -> must auto-reassign to a non-colliding colour (not 2 and not 1)!
    host->session->set_seat_kind(2, SeatKind::Ai);
    CHECK(host->session->seats()[2].kind == SeatKind::Ai);
    CHECK(host->session->seats()[2].colour != host->session->seats()[0].colour);
    CHECK(host->session->seats()[2].colour != host->session->seats()[1].colour);

    // Client tries to steal Host's colour 2 -> rejected; picks free colour 7 -> accepted!
    client->session->set_local_colour(2);
    step_both(600);
    CHECK(host->session->seats()[1].colour == 1);
    client->session->set_local_colour(7);
    step_both(600);
    CHECK(host->session->seats()[1].colour == 7);
    CHECK(client->session->config().resources == 2);
    CHECK(client->session->config().starting_gold == 15000);
    CHECK(client->session->config().sandbox_mode == true);
    CHECK(client->session->config().ai_mode == 1);
    CHECK(client->session->config().ai_subsidy == true);
    CHECK(client->session->config().allow_golondrina);
    CHECK_FALSE(client->session->config().any_side_road_access);
    CHECK(client->session->config().wildlife_density == 3u);
    CHECK(client->session->config().gameplay == cfg.gameplay);
    CHECK(client->session->config().choices == cfg.choices);
    cfg.allow_golondrina = false;
    cfg.any_side_road_access = true;
    cfg.wildlife_density = 0u;
    host->session->update_config(cfg);
    step_both(400);
    CHECK_FALSE(client->session->config().allow_golondrina);
    CHECK(client->session->config().any_side_road_access);
    CHECK(client->session->config().wildlife_density == 0u);

    // Host takes remaining Open seat 3's colour (3) and starts match -> start_game() MUST
    // deduplicate Open seat colours so all 5 seats have strictly unique colours!
    host->session->set_local_colour(3);
    client->session->set_local_ready(true);
    step_both(400);
    REQUIRE(host->session->start_game().ok());
    step_both(400);
    std::array<bool, kNumLobbyColours> seen{};
    for (const auto& s : host->session->seats()) {
        REQUIRE(s.colour < kNumLobbyColours);
        CHECK_FALSE(seen[s.colour]);
        seen[s.colour] = true;
    }
}

TEST_CASE("session: 8-player harsh WAN chaos, pause sync, >80KB TurnBundle, 3s stall no split-brain, multi-MB JIP") {
    SimNetwork net(0x881503ULL);
    // Harsh real internet WAN: 140ms base + 40ms jitter + 5% loss + 2% dup + 4% reorder
    net.set_conditions(SimNetConditions{140, 40, 50, 20, 40});

    SessionTuning tuning; // uses new WAN-safe 10s host_timeout_ms default!
    tuning.turn_interval_ms = 100;
    tuning.hash_every_turns = 10;

    ContentIdentity cid{0xAAA1, 0xBBB2, 0xCCC3, 139, 0xDDD4};

    auto make_node = [&]() {
        auto n = std::make_unique<PeerNode>();
        n->session = std::make_unique<MpSession>(net.create_endpoint(), tuning);
        n->session->set_content_identity(cid);
        MpCallbacks cb;
        // Larger 128 KB save payload to exercise wide-window Ch1 + extended SACK under 5% loss
        cb.capture_save = [raw = n.get()]() {
            auto base = raw->world.save();
            base.resize(128u * 1024u, 0u);
            for (std::size_t i = 64; i < base.size(); i += 137) {
                base[i] = static_cast<std::uint8_t>((i * 31u + raw->world.cmds_applied) & 0xFFu);
            }
            return base;
        };
        cb.on_game_start = [raw = n.get()](const LobbyConfig&, const std::vector<LobbySeat>&,
                                           std::uint8_t) { raw->started = true; };
        n->session->set_callbacks(std::move(cb));
        return n;
    };

    std::vector<std::unique_ptr<PeerNode>> nodes;
    for (int i = 0; i < 7; ++i) { // 1 host + 6 initial clients, seat 7 reserved for live JIP!
        nodes.push_back(make_node());
    }
    LobbyConfig cfg;
    cfg.max_players = 8;
    cfg.allow_jip = true;
    cfg.enhanced_rules = true;
    REQUIRE(nodes[0]->session->host(15030, cfg, "Host8", /*advertise_lan=*/false).ok());
    const Endpoint host_ep = nodes[0]->session->local_endpoint();
    for (std::size_t i = 1; i < 7; ++i) {
        REQUIRE(nodes[i]->session->join(host_ep, "Peer" + std::to_string(i)).ok());
    }

    std::uint64_t now = 0;
    auto step_all = [&](std::uint64_t dur_ms) {
        for (std::uint64_t t = 0; t < dur_ms; t += 20) {
            now += 20;
            net.advance_to(now);
            for (auto& n : nodes) {
                // Only hash when needs_hash_for_turn() says so (verifies new skip-hash contract!)
                n->session->tick(now);
                while (auto snap = n->session->poll_snapshot()) {
                    MockWorld staged;
                    REQUIRE(staged.load(snap->save_bytes));
                    REQUIRE(staged.turn == snap->turn);
                    if (n->session->commit_snapshot(snap->snapshot_id, staged.state_hash())) {
                        n->world = std::move(staged);
                    }
                }
                while (auto tb = n->session->poll_ready_turn()) {
                    n->world.apply_turn(*tb);
                    std::optional<std::uint64_t> h;
                    if (n->session->needs_hash_for_turn(n->world.turn)) {
                        h = n->world.state_hash();
                    }
                    n->session->report_turn_executed(n->world.turn, h);
                }
            }
        }
    };

    step_all(2500);
    for (std::size_t i = 1; i < 7; ++i) {
        REQUIRE(nodes[i]->session->phase() == SessionPhase::Lobby);
        nodes[i]->session->set_local_ready(true);
    }
    step_all(1200);
    REQUIRE(nodes[0]->session->start_game().ok());
    step_all(1500);

    // 1. Pause replication reaches all 6 clients cleanly!
    nodes[0]->session->request_pause(true);
    step_all(1500);
    for (std::size_t i = 1; i < 7; ++i) {
        CHECK(nodes[i]->session->is_paused());
    }
    nodes[0]->session->request_pause(false);
    step_all(1500);
    for (std::size_t i = 1; i < 7; ++i) {
        CHECK_FALSE(nodes[i]->session->is_paused());
    }

    // 2. Massive >80 KiB TurnBundle burst across all 7 players (previously deadlocked >64 KiB!)
    for (std::size_t i = 0; i < 7; ++i) {
        anno::sim::BuildCmd big;
        big.city = anno::sim::CityRef{anno::sim::IslandId{0}, anno::sim::CityNo{0}};
        for (int k = 0; k < 700; ++k) { // ~14 KB per player -> ~98 KB TurnBundle!
            big.placements.push_back(
                anno::sim::PlacementWire{anno::sim::TypeId{501u}, k, static_cast<std::int32_t>(i),
                                         0});
        }
        nodes[i]->session->submit_command(big);
    }
    step_all(4000);
    for (std::size_t i = 0; i < 7; ++i) {
        CHECK(nodes[i]->world.cmds_applied == 7u);
    }

    // 3. 3-second ISP hiccup on client 1 -> ZERO spurious host migration (WAN 10s timeout)!
    net.cut_endpoint(nodes[1]->session->local_endpoint(), now + 3000);
    step_all(5000);
    CHECK_FALSE(nodes[1]->session->is_host());
    CHECK(nodes[1]->session->host_migrations() == 0u);
    CHECK(nodes[1]->session->phase() == SessionPhase::Playing);

    // 4. 8th player joins in progress under 5% WAN loss + 140ms RTT with skip-hash enabled!
    nodes.push_back(make_node());
    REQUIRE(nodes[7]->session->join(host_ep, "LateJip8").ok());
    step_all(8000);
    CHECK(nodes[7]->session->phase() == SessionPhase::Playing);
    nodes[7]->session->submit_command(anno::sim::MoveCmd{anno::sim::FigureId{88}, 123, 456});
    step_all(3000);

    // Freeze via pause and verify ALL 8 peers converged to identical state_hash!
    nodes[0]->session->request_pause(true);
    step_all(2500);
    for (std::size_t i = 1; i < 8; ++i) {
        CHECK(nodes[i]->world.cmds_applied == 8u);
        CHECK(nodes[i]->world.turn == nodes[0]->world.turn);
        CHECK(nodes[i]->world.state_hash() == nodes[0]->world.state_hash());
    }
}

TEST_CASE("MpSession security: blocks spoofed HostSyncAck and client kWireSetAiTakeover") {
    SimNetwork net(4242);
    net.set_conditions(SimNetConditions{10, 2, 0, 0, 0});

    SessionTuning tuning;
    tuning.turn_interval_ms = 100;
    ContentIdentity cid{0x101, 0x202, 0x303, 139, 0x404};

    auto host = std::make_unique<PeerNode>();
    auto client = std::make_unique<PeerNode>();
    host->session = std::make_unique<MpSession>(net.create_endpoint(), tuning);
    client->session = std::make_unique<MpSession>(net.create_endpoint(), tuning);
    host->session->set_content_identity(cid);
    client->session->set_content_identity(cid);

    LobbyConfig lcfg;
    lcfg.max_players = 4;
    REQUIRE(host->session->host(15030, lcfg, "Host", false).ok());
    const Endpoint host_ep = host->session->local_endpoint();
    REQUIRE(client->session->join(host_ep, "Client").ok());

    auto attacker_tx = net.create_endpoint();
    std::uint64_t now = 0;
    auto step = [&](std::uint64_t dur) {
        for (std::uint64_t t = 0; t < dur; t += 20) {
            now += 20;
            net.advance_to(now);
            host->pump(now);
            client->pump(now);
        }
    };

    step(500);
    REQUIRE(client->session->phase() == SessionPhase::Lobby);
    client->session->set_local_ready(true);
    step(300);
    REQUIRE(host->session->start_game().ok());
    step(400);

    // 1. Forged HostSyncAck from an unknown attacker trying to hijack seat 0 with wrong secret
    WireWriter forged;
    forged.u32(99);   // fake pid
    forged.u8(0);     // seat 0 (host!)
    forged.u64(1);    // exec
    forged.u64(1);    // cur
    forged.u32(0);    // last_cseq
    forged.u64(0xDEADBEEFULL); // wrong session_secret
    PacketHeader fh;
    fh.version = kProtocolVersion;
    fh.epoch = 1;
    fh.session_id = host->session->session_id();
    fh.peer_id = 99;
    fh.auth_token = 0xCAFEBABEULL;
    fh.channel = Channel::ControlTurns;
    fh.msg_type = MsgType::HostSyncAck;
    fh.seq = 1;
    fh.payload_len = static_cast<std::uint16_t>(forged.data().size());
    (void)attacker_tx->send(host_ep, encode_packet(fh, forged.data()));

    // 2. Malicious client attempts to inject kWireSetAiTakeover(mode=3 HostChanged)
    anno::sim::SetAiTakeoverPayload evil;
    evil.player = anno::sim::PlayerId{2};
    evil.mode = 3u;
    client->session->submit_command(anno::sim::make_set_ai_takeover_cmd(evil));
    CHECK_FALSE(client->session->submit_command(anno::sim::make_set_golondrina_cmd(true)));
    step(800);

    CHECK(host->world.cmds_applied == 0u);
    CHECK(client->world.cmds_applied == 0u);
    CHECK(host->session->seats()[0].peer_id == 1u);

    // 3. Legitimate client MoveCmd still flows normally
    client->session->submit_command(anno::sim::MoveCmd{anno::sim::FigureId{7}, 10, 20});
    step(800);
    host->session->request_pause(true);
    step(400);
    CHECK(host->world.cmds_applied == 1u);
    CHECK(client->world.cmds_applied == 1u);
    CHECK(host->world.turn == client->world.turn);
    CHECK(host->world.state_hash() == client->world.state_hash());
}

TEST_CASE("MpSession post-migration JIP has no peer_id collision or duplicate commands") {
    SimNetwork net(8888);
    net.set_conditions(SimNetConditions{20, 5, 0, 0, 0});

    SessionTuning tuning;
    tuning.turn_interval_ms = 100;
    tuning.host_timeout_ms = 2000;
    tuning.hash_every_turns = 5;
    ContentIdentity cid{0xA1, 0xB2, 0xC3, 139, 0xD4};

    auto make_node = [&]() {
        auto n = std::make_unique<PeerNode>();
        n->session = std::make_unique<MpSession>(net.create_endpoint(), tuning);
        n->session->set_content_identity(cid);
        MpCallbacks cb;
        cb.capture_save = [raw = n.get()]() { return raw->world.save(); };
        n->session->set_callbacks(std::move(cb));
        return n;
    };

    auto host = make_node();
    auto alice = make_node();
    auto bob = make_node();

    LobbyConfig lcfg;
    lcfg.max_players = 4;
    lcfg.allow_jip = true;
    REQUIRE(host->session->host(15030, lcfg, "Host", false).ok());
    const Endpoint host_ep = host->session->local_endpoint();
    std::uint64_t now = 0;
    auto step3 = [&](std::uint64_t dur, bool host_alive, PeerNode* carol = nullptr) {
        for (std::uint64_t t = 0; t < dur; t += 20) {
            now += 20;
            net.advance_to(now);
            if (host_alive) {
                host->pump(now);
            }
            alice->pump(now);
            bob->pump(now);
            if (carol) {
                carol->pump(now);
            }
        }
    };

    // Join Alice first so Alice deterministically takes seat 1 and Bob takes seat 2
    REQUIRE(alice->session->join(host_ep, "Alice").ok());
    step3(200, true);
    REQUIRE(bob->session->join(host_ep, "Bob").ok());
    step3(400, true);
    alice->session->set_local_ready(true);
    bob->session->set_local_ready(true);
    step3(400, true);
    REQUIRE(host->session->start_game().ok());
    step3(800, true);

    // Bob issues a command before host dies
    bob->session->submit_command(anno::sim::MoveCmd{anno::sim::FigureId{3}, 55, 66});
    step3(800, true);
    REQUIRE(alice->world.cmds_applied == 1u);
    REQUIRE(bob->world.cmds_applied == 1u);

    // Kill original host -> Alice (seat 1) migrates to host
    host->session->disconnect();
    step3(3500, false);
    REQUIRE(alice->session->is_host());
    REQUIRE_FALSE(bob->session->is_host());

    // Now Carol joins in progress against new host Alice (must not collide with Alice/Bob pids!)
    auto carol = make_node();
    REQUIRE(carol->session->join(alice->session->local_endpoint(), "Carol").ok());
    step3(4000, false, carol.get());
    CHECK(carol->session->phase() == SessionPhase::Playing);

    // Both Bob and Carol issue a command after migration
    bob->session->submit_command(anno::sim::MoveCmd{anno::sim::FigureId{4}, 77, 88});
    carol->session->submit_command(anno::sim::MoveCmd{anno::sim::FigureId{5}, 99, 100});
    step3(2000, false, carol.get());

    alice->session->request_pause(true);
    step3(1000, false, carol.get());

    CHECK(alice->world.cmds_applied == 3u);
    CHECK(bob->world.cmds_applied == 3u);
    CHECK(carol->world.cmds_applied == 3u);
    CHECK(bob->world.state_hash() == alice->world.state_hash());
    CHECK(carol->world.state_hash() == alice->world.state_hash());
}

TEST_CASE("MpSession drops sim-frozen client via lag_since_ms without deadlocking lobby") {
    SimNetwork net(9191);
    net.set_conditions(SimNetConditions{10, 2, 0, 0, 0});

    SessionTuning tuning;
    tuning.turn_interval_ms = 100;
    tuning.max_client_lag_turns = 5;
    tuning.client_grace_ms = 2000;
    tuning.ping_interval_ms = 250;
    ContentIdentity cid{0x11, 0x22, 0x33, 139, 0x44};

    auto host = std::make_unique<PeerNode>();
    auto alice = std::make_unique<PeerNode>();
    auto frozen = std::make_unique<PeerNode>();
    host->session = std::make_unique<MpSession>(net.create_endpoint(), tuning);
    alice->session = std::make_unique<MpSession>(net.create_endpoint(), tuning);
    frozen->session = std::make_unique<MpSession>(net.create_endpoint(), tuning);
    host->session->set_content_identity(cid);
    alice->session->set_content_identity(cid);
    frozen->session->set_content_identity(cid);

    LobbyConfig lcfg;
    lcfg.max_players = 4;
    REQUIRE(host->session->host(15030, lcfg, "Host", false).ok());
    const Endpoint host_ep = host->session->local_endpoint();
    REQUIRE(alice->session->join(host_ep, "Alice").ok());
    REQUIRE(frozen->session->join(host_ep, "FrozenPeer").ok());

    std::uint64_t now = 0;
    auto step = [&](std::uint64_t dur, bool freeze_peer) {
        for (std::uint64_t t = 0; t < dur; t += 20) {
            now += 20;
            net.advance_to(now);
            host->pump(now);
            alice->pump(now);
            if (freeze_peer) {
                // Keep networking/Ping-Pong alive, but stop executing sim turns!
                frozen->session->tick(now);
            } else {
                frozen->pump(now);
            }
        }
    };

    step(500, false);
    alice->session->set_local_ready(true);
    frozen->session->set_local_ready(true);
    step(300, false);
    REQUIRE(host->session->start_game().ok());
    step(1000, false);
    REQUIRE(frozen->world.turn >= 5u);

    // Freeze FrozenPeer's sim while its UDP Ping/Pong stays alive
    const std::uint64_t turn_at_freeze = host->world.turn;
    step(5000, true);

    // Host must have dropped FrozenPeer to AI takeover and kept advancing with Alice!
    const std::uint8_t frozen_seat = frozen->session->local_seat();
    CHECK_FALSE(host->session->seats()[frozen_seat].connected);
    CHECK(host->session->seats()[frozen_seat].ai_takeover);
    CHECK(host->world.turn > turn_at_freeze + 15u);
    CHECK(alice->world.turn >= host->world.turn - 2u);
}

TEST_CASE("MpSession N2+N3: failed/mismatched snapshot never advances cursor and recovers cleanly") {
    SimNetwork net(20261213ULL);
    net.set_conditions(SimNetConditions{15, 2, 0, 0, 0});

    SessionTuning tuning;
    tuning.turn_interval_ms = 100;
    tuning.hash_every_turns = 5;
    tuning.max_recovery_retries = 2;
    ContentIdentity cid{0xA1, 0xB2, 0xC3, 139, 0xD4};

    auto make_node = [&]() {
        auto n = std::make_unique<PeerNode>();
        n->session = std::make_unique<MpSession>(net.create_endpoint(), tuning);
        n->session->set_content_identity(cid);
        MpCallbacks cb;
        cb.capture_save = [raw = n.get()]() { return raw->world.save(); };
        n->session->set_callbacks(std::move(cb));
        return n;
    };

    auto host = make_node();
    auto client = make_node();
    LobbyConfig cfg;
    cfg.max_players = 4;
    REQUIRE(host->session->host(15050, cfg, "Host", false).ok());
    REQUIRE(client->session->join(host->session->local_endpoint(), "Client").ok());

    std::uint64_t now = 0;
    bool inject_first_snap_reject = true;
    int rejected_snaps = 0;
    auto step = [&](std::uint64_t dur) {
        for (std::uint64_t t = 0; t < dur; t += 20) {
            now += 20;
            net.advance_to(now);
            host->pump(now);
            client->session->tick(now);
            while (auto snap = client->session->poll_snapshot()) {
                if (inject_first_snap_reject) {
                    inject_first_snap_reject = false;
                    ++rejected_snaps;
                    const std::uint64_t pre_exec = client->session->executed_turn();
                    // Wrong hash must fail commit_snapshot WITHOUT advancing executed_turn_!
                    CHECK_FALSE(client->session->commit_snapshot(snap->snapshot_id, 0xBAD0BAD0ULL));
                    CHECK(client->session->executed_turn() == pre_exec);
                    CHECK(client->session->phase() == SessionPhase::Resyncing);
                } else {
                    MockWorld staged;
                    REQUIRE(staged.load(snap->save_bytes));
                    REQUIRE(client->session->commit_snapshot(snap->snapshot_id, staged.state_hash()));
                    client->world = std::move(staged);
                }
            }
            while (auto tb = client->session->poll_ready_turn()) {
                client->world.apply_turn(*tb);
                client->session->report_turn_executed(client->world.turn, client->world.state_hash());
            }
        }
    };

    step(400);
    client->session->set_local_ready(true);
    step(300);
    REQUIRE(host->session->start_game().ok());
    step(800);
    REQUIRE(client->world.turn >= 5u);

    // Pause host and inject desync on client -> first snapshot rejected -> host retries and
    // completes resync EVEN WHILE PAUSED via SnapshotAck!
    client->world.accum ^= 0xDEADBEEFULL;
    step(1200);
    host->session->request_pause(true);
    step(2500);

    CHECK(rejected_snaps == 1);
    CHECK(client->session->phase() == SessionPhase::Playing);
    CHECK(client->world.turn == host->world.turn);
    CHECK(client->world.state_hash() == host->world.state_hash());
    CHECK(host->session->seats()[client->session->local_seat()].synced);
}

TEST_CASE("MpSession async capture ignores stale failure and success on same-turn retries") {
    SimNetwork net(0xCA971503ULL);
    SessionTuning tuning;
    tuning.turn_interval_ms = 50;
    tuning.recovery_timeout_ms = 300;
    tuning.max_recovery_retries = 2;
    PeerNode host, a, b;
    for (auto* p : {&host, &a, &b}) {
        p->session = std::make_unique<MpSession>(net.create_endpoint(), tuning);
    }
    struct Request {
        std::uint32_t peer;
        std::uint64_t id;
    };
    std::vector<Request> requests;
    MpCallbacks cb;
    cb.request_async_snapshot = [&](std::uint32_t peer, std::uint64_t turn, std::uint64_t hash,
                                    bool jip, std::uint64_t id) {
        CHECK(jip);
        CHECK(turn == host.world.turn);
        CHECK(hash == host.world.state_hash());
        requests.push_back({peer, id});
    };
    host.session->set_callbacks(std::move(cb));
    std::uint64_t now = 1000;
    auto step = [&](int ms) {
        for (int i = 0; i < ms; i += 10) {
            net.advance_to(now += 10);
            host.pump(now);
            a.pump(now);
            b.pump(now);
        }
    };
    REQUIRE(host.session->host(15075, LobbyConfig{}, "Host", false).ok());
    REQUIRE(host.session->start_game().ok());
    step(400);
    REQUIRE(host.world.turn > 0u);
    host.session->request_pause(true);
    const auto ep = host.session->local_endpoint();
    REQUIRE(a.session->join(ep, "A").ok());
    REQUIRE(b.session->join(ep, "B").ok());
    step(100);
    REQUIRE(requests.size() == 2u);
    const auto old_a = requests[0];
    const auto old_b = requests[1];
    REQUIRE(old_a.peer == a.session->local_peer_id());
    REQUIRE(old_b.peer == b.session->local_peer_id());
    const auto turn = host.world.turn;
    const auto hash = host.world.state_hash();
    const auto blob = std::make_shared<const std::vector<std::uint8_t>>(
        compress_bytes(host.world.save()));

    // Both workers miss the deadline. The paused retries have exactly the same peer,
    // turn, hash, and mode as their original requests. Only the capture IDs differ.
    step(300);
    REQUIRE(requests.size() == 4u);
    const auto retry_a = requests[2];
    const auto retry_b = requests[3];
    REQUIRE(retry_a.peer == old_a.peer);
    REQUIRE(retry_b.peer == old_b.peer);
    REQUIRE(retry_a.id != old_a.id);
    REQUIRE(retry_b.id != old_b.id);
    REQUIRE(retry_a.id != retry_b.id);
    host.session->fail_async_snapshot(old_a.peer, "late failure", old_a.id);
    host.session->submit_async_snapshot(old_b.peer, turn, hash, true, *blob, old_b.id);
    host.session->submit_async_snapshot(retry_a.peer, turn, hash, true, blob, retry_b.id);
    step(60);
    REQUIRE(requests.size() == 4u);
    REQUIRE(host.session->recovery_pending());
    CHECK(a.world.turn == 0u);
    CHECK(b.world.turn == 0u);

    // A real failure still consumes one retry. A duplicate completion for B cannot
    // revoke the accepted success or drain the retry budget of either peer.
    host.session->fail_async_snapshot(retry_a.peer, "current failure", retry_a.id);
    REQUIRE(requests.size() == 5u);
    const auto final_a = requests.back();
    REQUIRE(final_a.peer == old_a.peer);
    REQUIRE(final_a.id != retry_a.id);
    host.session->submit_async_snapshot(retry_b.peer, turn, hash, true, blob, retry_b.id);
    host.session->fail_async_snapshot(retry_b.peer, "duplicate failure", retry_b.id);
    host.session->submit_async_snapshot(final_a.peer, turn, hash, true, blob, final_a.id);
    step(400);
    CHECK(requests.size() == 5u);
    CHECK_FALSE(host.session->recovery_pending());
    for (auto* p : {&a, &b}) {
        CHECK(p->session->phase() == SessionPhase::Playing);
        CHECK_FALSE(p->session->recovery_pending());
        CHECK(p->world.turn == turn);
        CHECK(p->world.state_hash() == hash);
    }
}

TEST_CASE("MpSession superseded client load cannot commit or reject its replacement") {
    SimNetwork net(0x10AD1503ULL);
    SessionTuning tuning;
    tuning.turn_interval_ms = 50;
    tuning.recovery_timeout_ms = 300;
    PeerNode host;
    host.session = std::make_unique<MpSession>(net.create_endpoint(), tuning);
    MpSession client(net.create_endpoint(), tuning);
    unsigned captures = 0;
    MpCallbacks cb;
    cb.capture_save = [&]() {
        ++captures;
        return host.world.save();
    };
    host.session->set_callbacks(std::move(cb));
    std::uint64_t now = 1000;
    auto step = [&](int ms) {
        for (int i = 0; i < ms; i += 10) {
            net.advance_to(now += 10);
            host.pump(now);
            client.tick(now);
        }
    };
    REQUIRE(host.session->host(15076, LobbyConfig{}, "Host", false).ok());
    REQUIRE(host.session->start_game().ok());
    step(400);
    host.session->request_pause(true);
    REQUIRE(client.join(host.session->local_endpoint(), "Staging").ok());
    step(100);
    const auto old = client.poll_compressed_snapshot();
    REQUIRE(old.has_value());
    REQUIRE(client.is_snapshot_current(old->snapshot_id));
    // Keep the worker occupied through a host-side timeout and replacement transfer.
    step(350);
    const auto next = client.poll_snapshot();
    REQUIRE(next.has_value());
    REQUIRE(next->turn == old->turn);
    REQUIRE(next->expected_hash == old->expected_hash);
    REQUIRE(next->recovery_gen > old->recovery_gen);
    REQUIRE_FALSE(client.is_snapshot_current(old->snapshot_id));
    REQUIRE_FALSE(client.commit_snapshot(old->snapshot_id, old->expected_hash));
    client.reject_snapshot(old->snapshot_id, "stale worker error");
    CHECK(client.executed_turn() == 0u);
    REQUIRE(client.is_snapshot_current(next->snapshot_id));
    MockWorld loaded;
    REQUIRE(loaded.load(next->save_bytes));
    REQUIRE(client.commit_snapshot(next->snapshot_id, loaded.state_hash()));
    CHECK_FALSE(client.is_snapshot_current(next->snapshot_id));
    step(200);
    CHECK(captures == 2u);
    CHECK(client.phase() == SessionPhase::Playing);
    CHECK_FALSE(client.recovery_pending());
    CHECK_FALSE(host.session->recovery_pending());
    CHECK(client.executed_turn() == host.world.turn);
    CHECK(loaded.state_hash() == host.world.state_hash());
}

TEST_CASE("MpSession N5: over-budget TurnBundle spills deterministically without losing commands") {
    SimNetwork net(55555ULL);
    net.set_conditions(SimNetConditions{10, 0, 0, 0, 0});

    SessionTuning tuning;
    tuning.turn_interval_ms = 100;
    tuning.hash_every_turns = 10;
    ContentIdentity cid{1, 2, 3, 139, 4};

    auto make_node = [&]() {
        auto n = std::make_unique<PeerNode>();
        n->session = std::make_unique<MpSession>(net.create_endpoint(), tuning);
        n->session->set_content_identity(cid);
        MpCallbacks cb;
        cb.capture_save = [raw = n.get()]() { return raw->world.save(); };
        n->session->set_callbacks(std::move(cb));
        return n;
    };

    auto host = make_node();
    auto client = make_node();
    LobbyConfig cfg;
    cfg.max_players = 4;
    REQUIRE(host->session->host(15055, cfg, "Host", false).ok());
    REQUIRE(client->session->join(host->session->local_endpoint(), "Client").ok());

    std::uint64_t now = 0;
    auto step = [&](std::uint64_t dur) {
        for (std::uint64_t t = 0; t < dur; t += 20) {
            now += 20;
            net.advance_to(now);
            host->pump(now);
            client->pump(now);
        }
    };

    step(400);
    client->session->set_local_ready(true);
    step(300);
    REQUIRE(host->session->start_game().ok());
    step(400);

    // Pause and queue 1,100 commands (> kMaxTurnEntries=1024) on the same target turn!
    host->session->request_pause(true);
    step(300);
    for (int i = 0; i < 600; ++i) {
        CHECK(host->session->submit_command(anno::sim::MoveCmd{anno::sim::FigureId{1}, i, 10}));
    }
    for (int i = 0; i < 500; ++i) {
        CHECK(client->session->submit_command(anno::sim::MoveCmd{anno::sim::FigureId{2}, i, 20}));
    }
    step(600);
    host->session->request_pause(false);
    step(2500);
    host->session->request_pause(true);
    step(600);

    CHECK(host->world.cmds_applied == 1100u);
    CHECK(client->world.cmds_applied == 1100u);
    CHECK(host->world.turn == client->world.turn);
    CHECK(host->world.state_hash() == client->world.state_hash());
}

TEST_CASE("MpSession N6: zero-progress and slow-drip peers never freeze healthy players past stall cap") {
    SimNetwork net(66666ULL);
    net.set_conditions(SimNetConditions{10, 0, 0, 0, 0});

    SessionTuning tuning;
    tuning.turn_interval_ms = 100;
    tuning.max_client_lag_turns = 5;
    tuning.max_table_stall_ms = 300;
    tuning.client_grace_ms = 2500;
    tuning.ping_interval_ms = 200;
    ContentIdentity cid{1, 2, 3, 139, 4};

    auto make_node = [&]() {
        auto n = std::make_unique<PeerNode>();
        n->session = std::make_unique<MpSession>(net.create_endpoint(), tuning);
        n->session->set_content_identity(cid);
        MpCallbacks cb;
        cb.capture_save = [raw = n.get()]() { return raw->world.save(); };
        n->session->set_callbacks(std::move(cb));
        return n;
    };

    auto host = make_node();
    auto healthy = make_node();
    auto stalled0 = make_node();
    LobbyConfig cfg;
    cfg.max_players = 4;
    REQUIRE(host->session->host(15056, cfg, "Host", false).ok());
    REQUIRE(healthy->session->join(host->session->local_endpoint(), "Healthy").ok());
    REQUIRE(stalled0->session->join(host->session->local_endpoint(), "StuckZero").ok());

    std::uint64_t now = 0;
    for (int i = 0; i < 25; ++i) {
        now += 20;
        net.advance_to(now);
        host->pump(now);
        healthy->pump(now);
        stalled0->pump(now);
    }
    healthy->session->set_local_ready(true);
    stalled0->session->set_local_ready(true);
    for (int i = 0; i < 15; ++i) {
        now += 20;
        net.advance_to(now);
        host->pump(now);
        healthy->pump(now);
        stalled0->pump(now);
    }
    REQUIRE(host->session->start_game().ok());

    // StuckZero NEVER executes turn 1 (keeps answering Ping/Pong via tick() only!).
    for (int i = 0; i < 200; ++i) { // 4000 ms
        now += 20;
        net.advance_to(now);
        host->pump(now);
        healthy->pump(now);
        stalled0->session->tick(now);
    }

    const std::uint8_t s0 = stalled0->session->local_seat();
    CHECK(stalled0->world.turn == 0u);
    CHECK_FALSE(host->session->seats()[s0].connected);
    CHECK(host->session->seats()[s0].ai_takeover);
    // Healthy table kept advancing past 25 turns instead of blocking for client_grace_ms!
    CHECK(host->world.turn >= 25u);
    CHECK(healthy->world.turn >= host->world.turn - 2u);
}

TEST_CASE("MpSession N8+§7.3+N4: start barrier catches mismatch, speed survives migration, 12 seats work") {
    SimNetwork net(121212ULL);
    net.set_conditions(SimNetConditions{15, 2, 0, 0, 0});

    // Part A: Turn-0 start barrier detects mismatched map/turn0 digest cleanly
    {
        SessionTuning tuning;
        tuning.require_start_barrier = true;
        tuning.start_barrier_timeout_ms = 5000;
        ContentIdentity cid{10, 20, 30, 139, 40};
        MpSession h(net.create_endpoint(), tuning);
        MpSession c(net.create_endpoint(), tuning);
        h.set_content_identity(cid);
        c.set_content_identity(cid);
        LobbyConfig cfg;
        cfg.max_players = 4;
        REQUIRE(h.host(15060, cfg, "H", false).ok());
        REQUIRE(c.join(h.local_endpoint(), "C").ok());
        std::uint64_t now = 0;
        auto tick2 = [&](int steps) {
            for (int i = 0; i < steps; ++i) {
                now += 20;
                net.advance_to(now);
                h.tick(now);
                c.tick(now);
            }
        };
        tick2(20);
        c.set_local_ready(true);
        tick2(10);
        REQUIRE(h.start_game().ok());
        CHECK(h.is_start_barrier_pending());
        tick2(15);
        // No turn emitted before barrier finishes!
        CHECK(h.current_turn() == 0u);
        h.report_turn0_ready(0x1111, 0x2222, 0xAAAA, true);
        c.report_turn0_ready(0x1111, 0x2222, 0xBBBB, true); // mismatched turn0 hash!
        tick2(15);
        CHECK(h.phase() == SessionPhase::Disconnected);
        CHECK(h.last_error().find("turn0_world_hash") != std::string::npos);
        CHECK(c.phase() == SessionPhase::Disconnected);
        CHECK(c.last_error().find("turn0_world_hash") != std::string::npos);
    }

    // Part B: 12-seat lobby with 12 unique colours + speed 200% preserved across host migration + seat 12 JIP
    {
        SessionTuning tuning;
        tuning.turn_interval_ms = 100;
        tuning.host_timeout_ms = 1500;
        tuning.hash_every_turns = 5;
        ContentIdentity cid{7, 8, 9, 139, 10};

        auto make_node = [&]() {
            auto n = std::make_unique<PeerNode>();
            n->session = std::make_unique<MpSession>(net.create_endpoint(), tuning);
            n->session->set_content_identity(cid);
            MpCallbacks cb;
            cb.capture_save = [raw = n.get()]() { return raw->world.save(); };
            n->session->set_callbacks(std::move(cb));
            return n;
        };

        auto host = make_node();
        auto p2 = make_node();
        auto p3 = make_node();
        LobbyConfig cfg;
        cfg.max_players = 12;
        cfg.allow_jip = true;
        REQUIRE(host->session->host(15062, cfg, "Host12", false).ok());
        REQUIRE(host->session->seats().size() == 12u);
        REQUIRE(p2->session->join(host->session->local_endpoint(), "Seat2").ok());
        std::uint64_t now = 10000;
        auto step_all = [&](std::uint64_t dur, bool host_up, PeerNode* late = nullptr) {
            for (std::uint64_t t = 0; t < dur; t += 20) {
                now += 20;
                net.advance_to(now);
                if (host_up) {
                    host->pump(now);
                }
                p2->pump(now);
                p3->pump(now);
                if (late) {
                    late->pump(now);
                }
            }
        };
        step_all(200, true);
        REQUIRE(p3->session->join(host->session->local_endpoint(), "Seat3").ok());
        step_all(400, true);
        // Set seats 3..10 as AI, leave seat 11 (12th seat) Open for JIP
        for (std::uint8_t s = 3; s < 11; ++s) {
            host->session->set_seat_kind(s, SeatKind::Ai);
        }
        p2->session->set_local_ready(true);
        p3->session->set_local_ready(true);
        step_all(400, true);
        REQUIRE(host->session->start_game().ok());
        std::array<bool, kNumLobbyColours> used{};
        for (const auto& s : host->session->seats()) {
            REQUIRE(s.colour < kNumLobbyColours);
            CHECK_FALSE(used[s.colour]);
            used[s.colour] = true;
            CHECK(s.player_id == static_cast<std::uint32_t>(s.seat_index + 1u));
        }

        // Switch to 200% speed, advance, then migrate host -> speed 200% must survive on new host p2!
        host->session->request_speed(200);
        step_all(1000, true);
        CHECK(p2->session->speed_percent() == 200u);
        CHECK(p3->session->speed_percent() == 200u);

        host->session->disconnect();
        step_all(2500, false);
        REQUIRE(p2->session->is_host());
        CHECK(p2->session->speed_percent() == 200u);

        // 12th seat (index 11) joins in progress after migration!
        auto p12 = make_node();
        REQUIRE(p12->session->join(p2->session->local_endpoint(), "Seat12").ok());
        step_all(3500, false, p12.get());
        CHECK(p12->session->local_seat() == 11u);
        CHECK(p12->session->phase() == SessionPhase::Playing);
        p12->session->submit_command(anno::sim::MoveCmd{anno::sim::FigureId{12}, 120, 240});
        step_all(1200, false, p12.get());
        p2->session->request_pause(true);
        step_all(600, false, p12.get());
        CHECK(p12->world.turn == p2->world.turn);
        CHECK(p12->world.state_hash() == p2->world.state_hash());
        CHECK(p3->world.state_hash() == p2->world.state_hash());
    }
}

TEST_CASE("MpSession JIP after turn exceeds max_turn_history does not abort on pre-snapshot TurnResendReq") {
    SimNetwork net(0x99887766ULL);
    net.set_conditions(SimNetConditions{40, 15, 10, 0, 10});
    SessionTuning tuning;
    tuning.turn_interval_ms = 100;
    tuning.max_turn_history = 40; // small retained history so turn 1 is quickly evicted
    tuning.hash_every_turns = 5;
    ContentIdentity cid{11, 22, 33, 139, 44};

    auto make_node = [&]() {
        auto n = std::make_unique<PeerNode>();
        n->session = std::make_unique<MpSession>(net.create_endpoint(), tuning);
        n->session->set_content_identity(cid);
        MpCallbacks cb;
        cb.capture_save = [raw = n.get()]() { return raw->world.save(); };
        n->session->set_callbacks(std::move(cb));
        return n;
    };

    auto host = make_node();
    auto p2 = make_node();
    LobbyConfig cfg;
    cfg.max_players = 4;
    cfg.allow_jip = true;
    REQUIRE(host->session->host(15070, cfg, "HostLate", false).ok());
    REQUIRE(p2->session->join(host->session->local_endpoint(), "P2").ok());

    std::uint64_t now = 1000;
    auto step = [&](std::uint64_t ms, PeerNode* late = nullptr) {
        for (std::uint64_t t = 0; t < ms; t += 20) {
            now += 20;
            net.advance_to(now);
            host->pump(now);
            p2->pump(now);
            if (late) {
                late->pump(now);
            }
        }
    };
    step(400);
    p2->session->set_local_ready(true);
    step(400);
    REQUIRE(host->session->start_game().ok());
    // Advance well past max_turn_history (40 turns -> 70 turns) so turn 1 is evicted.
    step(7500);
    REQUIRE(host->world.turn > 55u);

    auto late = make_node();
    REQUIRE(late->session->join(host->session->local_endpoint(), "LateJoiner").ok());
    step(4000, late.get());
    CHECK(late->session->phase() == SessionPhase::Playing);
    host->session->request_pause(true);
    step(800, late.get());
    CHECK(late->world.turn == host->world.turn);
    CHECK(late->world.state_hash() == host->world.state_hash());
    // Must not have logged any spurious "turn history gap beyond retained window" retry!
    for (const auto& msg : host->session->chat_log()) {
        CHECK(msg.text.find("turn history gap") == std::string::npos);
    }
}

TEST_CASE("MpSession JIP past 512 cadence hashes preserves recent non-cadence host hashes") {
    SimNetwork net(0x51205120ULL);
    net.set_conditions(SimNetConditions{20, 5, 0, 0, 0});
    SessionTuning tuning;
    tuning.turn_interval_ms = 20;
    tuning.hash_every_turns = 2; // fills 512 cadence entries in ~1,024 turns
    tuning.max_turn_history = 200;
    tuning.recovery_timeout_ms = 10000;
    ContentIdentity cid{7, 8, 9, 139, 10};

    auto make_node = [&]() {
        auto n = std::make_unique<PeerNode>();
        n->session = std::make_unique<MpSession>(net.create_endpoint(), tuning);
        n->session->set_content_identity(cid);
        MpCallbacks cb;
        cb.capture_save = [raw = n.get()]() { return raw->world.save(); };
        n->session->set_callbacks(std::move(cb));
        return n;
    };

    auto host = make_node();
    auto p2 = make_node();
    LobbyConfig cfg;
    cfg.max_players = 4;
    cfg.allow_jip = true;
    REQUIRE(host->session->host(15071, cfg, "Host512", false).ok());
    REQUIRE(p2->session->join(host->session->local_endpoint(), "P2").ok());

    std::uint64_t now = 1000;
    auto step = [&](std::uint64_t ms, PeerNode* late = nullptr) {
        for (std::uint64_t t = 0; t < ms; t += 20) {
            now += 20;
            net.advance_to(now);
            host->pump(now);
            p2->pump(now);
            if (late) {
                late->pump(now);
            }
        }
    };
    step(300);
    p2->session->set_local_ready(true);
    step(300);
    REQUIRE(host->session->start_game().ok());
    // Run >1,050 turns so local_hashes_ reaches 512 cadence entries.
    step(22000);
    REQUIRE(host->world.turn > 1050u);

    // Join on an odd (non-cadence) turn: JoinHashVerify must match immediately without timing out.
    if ((host->world.turn % 2u) == 0u) {
        step(20);
    }
    auto late = make_node();
    REQUIRE(late->session->join(host->session->local_endpoint(), "Late512").ok());
    step(2500, late.get());
    CHECK(late->session->phase() == SessionPhase::Playing);
    for (const auto& msg : host->session->chat_log()) {
        CHECK(msg.text.find("Retrying snapshot") == std::string::npos);
    }
}

TEST_CASE("MpSession reconnect and migration keep new occupant orders exactly once across repair") {
    SimNetwork net(0x515C1503ULL);
    SessionTuning tuning;
    tuning.turn_interval_ms = 50;
    tuning.hash_every_turns = 1;
    tuning.host_timeout_ms = 900;
    tuning.ping_interval_ms = 100;
    PeerNode host, successor, client;
    for (auto* p : {&host, &successor, &client}) {
        p->session = std::make_unique<MpSession>(net.create_endpoint(), tuning);
        MpCallbacks cb;
        cb.capture_save = [p]() { return p->world.save(); };
        p->session->set_callbacks(std::move(cb));
    }
    REQUIRE(host.session->host(15077, LobbyConfig{}, "Old", false).ok());
    const auto ep = host.session->local_endpoint();
    REQUIRE(successor.session->join(ep, "Successor").ok());
    REQUIRE(client.session->join(ep, "Client").ok());
    std::uint64_t now = 1000;
    bool live = true;
    auto step = [&](int ms) {
        for (int i = 0; i < ms; i += 10) {
            net.advance_to(now += 10);
            if (live) {
                host.pump(now);
            }
            successor.pump(now);
            client.pump(now);
        }
    };
    step(250);
    successor.session->set_local_ready(true);
    client.session->set_local_ready(true);
    step(200);
    REQUIRE(host.session->start_game().ok());
    step(200);
    const auto seat = client.session->local_seat();
    const auto first_id = client.session->local_peer_id();
    auto order = [&](int x) {
        REQUIRE(client.session->submit_command(anno::sim::MoveCmd{anno::sim::FigureId{5}, x, 12}));
    };
    for (int i = 0; i < 8; ++i) {
        order(i);
    }
    step(400);
    REQUIRE(host.world.cmds_applied == 8u);
    client.session->disconnect();
    step(200);
    REQUIRE(client.session->join(ep, "Client").ok());
    step(600);
    REQUIRE(client.session->phase() == SessionPhase::Playing);
    REQUIRE(client.session->local_seat() == seat);
    REQUIRE(client.session->local_peer_id() != first_id);
    REQUIRE(client.session->next_local_cmd_seq() == 1u);
    order(11);
    step(300);
    client.world.accum ^= 0xDEADC0DEULL;
    step(500);
    REQUIRE(client.session->resync_count() == 1u);
    REQUIRE(client.world.cmds_applied == 9u);
    // The failed authority has scheduled but not emitted #2. The successor must
    // replay #2 only, ignoring #1 and the former occupant's higher sequence.
    host.session->request_pause(true);
    step(150);
    order(22);
    step(100);
    REQUIRE(host.session->commands_pending());
    live = false;
    net.kill_endpoint(ep);
    step(1400);
    REQUIRE(successor.session->is_host());
    successor.session->request_pause(false);
    step(500);
    order(33);
    step(500);
    successor.session->request_pause(true);
    step(200);
    CHECK_FALSE(client.session->commands_pending());
    CHECK_FALSE(successor.session->commands_pending());
    CHECK_FALSE(client.session->recovery_pending());
    CHECK(client.world.cmds_applied == 11u);
    CHECK(successor.world.cmds_applied == 11u);
    CHECK(successor.world.state_hash() == client.world.state_hash());
}

TEST_CASE("MpSession resync after host migration accepts epoch-fresh recovery_gen without retries") {
    SimNetwork net(0xE0C41234ULL);
    net.set_conditions(SimNetConditions{20, 5, 0, 0, 0});
    SessionTuning tuning;
    tuning.turn_interval_ms = 100;
    tuning.hash_every_turns = 5;
    tuning.host_timeout_ms = 1500;
    tuning.recovery_timeout_ms = 8000;
    ContentIdentity cid{12, 13, 14, 139, 15};

    auto make_node = [&]() {
        auto n = std::make_unique<PeerNode>();
        n->session = std::make_unique<MpSession>(net.create_endpoint(), tuning);
        n->session->set_content_identity(cid);
        MpCallbacks cb;
        cb.capture_save = [raw = n.get()]() { return raw->world.save(); };
        n->session->set_callbacks(std::move(cb));
        return n;
    };

    auto host = make_node();
    auto p2 = make_node();
    auto p3 = make_node();
    LobbyConfig cfg;
    cfg.max_players = 4;
    REQUIRE(host->session->host(15072, cfg, "HostM", false).ok());
    REQUIRE(p2->session->join(host->session->local_endpoint(), "P2").ok());
    REQUIRE(p3->session->join(host->session->local_endpoint(), "P3").ok());

    std::uint64_t now = 1000;
    auto step = [&](std::uint64_t ms, bool run_host) {
        for (std::uint64_t t = 0; t < ms; t += 20) {
            now += 20;
            net.advance_to(now);
            if (run_host) {
                host->pump(now);
            }
            p2->pump(now);
            p3->pump(now);
        }
    };
    step(400, true);
    p2->session->set_local_ready(true);
    p3->session->set_local_ready(true);
    step(400, true);
    REQUIRE(host->session->start_game().ok());
    step(800, true);

    // Desync P3 twice in Epoch 1 so P3's committed_recovery_gen_ advances to 2.
    for (int i = 0; i < 2; ++i) {
        p3->world.accum ^= std::uint64_t{0xDEADBEEF00u} + static_cast<std::uint64_t>(i);
        step(2500, true);
        host->session->request_pause(true);
        step(400, true);
        REQUIRE(p3->world.turn == host->world.turn);
        REQUIRE(p3->world.state_hash() == host->world.state_hash());
        host->session->request_pause(false);
        step(200, true);
    }
    REQUIRE(p3->session->resync_count() >= 2u);

    // Kill Host -> deterministic migration to P2 (Epoch 2, fresh PeerState.recovery_gen == 0).
    net.kill_endpoint(host->session->local_endpoint());
    step(3500, false);
    REQUIRE(p2->session->is_host());

    // Desync P3 under new host P2: rec_gen=1 in Epoch 2 must succeed on attempt 0 (zero retries!).
    const std::uint64_t before_resync = p3->session->resync_count();
    p3->world.accum ^= 0xCAFEBABEULL;
    step(3000, false);
    p2->session->request_pause(true);
    step(400, false);
    CHECK(p3->session->phase() == SessionPhase::Playing);
    CHECK(p3->session->resync_count() == before_resync + 1u);
    CHECK(p3->world.turn == p2->world.turn);
    CHECK(p3->world.state_hash() == p2->world.state_hash());
    for (const auto& msg : p2->session->chat_log()) {
        CHECK(msg.text.find("Retrying snapshot") == std::string::npos);
    }
}

TEST_CASE("MpSession Resyncing client pauses turn execution so stale hashes never trigger double resync") {
    SimNetwork net(0xD0B1E57CULL);
    net.set_conditions(SimNetConditions{30, 10, 0, 0, 0});
    SessionTuning tuning;
    tuning.turn_interval_ms = 50;
    tuning.hash_every_turns = 5;
    tuning.recovery_timeout_ms = 10000;
    ContentIdentity cid{21, 22, 23, 139, 24};

    auto make_node = [&]() {
        auto n = std::make_unique<PeerNode>();
        n->session = std::make_unique<MpSession>(net.create_endpoint(), tuning);
        n->session->set_content_identity(cid);
        MpCallbacks cb;
        cb.capture_save = [raw = n.get()]() { return raw->world.save(); };
        n->session->set_callbacks(std::move(cb));
        return n;
    };

    auto host = make_node();
    auto client = make_node();
    LobbyConfig cfg;
    cfg.max_players = 4;
    REQUIRE(host->session->host(15073, cfg, "HostResync", false).ok());
    REQUIRE(client->session->join(host->session->local_endpoint(), "ClientResync").ok());

    std::uint64_t now = 1000;
    auto step = [&](std::uint64_t ms) {
        for (std::uint64_t t = 0; t < ms; t += 20) {
            now += 20;
            net.advance_to(now);
            host->pump(now);
            client->pump(now);
        }
    };
    step(400);
    client->session->set_local_ready(true);
    step(300);
    REQUIRE(host->session->start_game().ok());
    step(600);

    // Perturb client state: must trigger exactly ONE resync (no stale-hash double-resync cascade).
    client->world.accum ^= 0x12345678ULL;
    step(3000);
    host->session->request_pause(true);
    step(500);
    CHECK(client->session->phase() == SessionPhase::Playing);
    CHECK(client->session->resync_count() == 1u);
    CHECK(client->world.turn == host->world.turn);
    CHECK(client->world.state_hash() == host->world.state_hash());
}

TEST_CASE("MpSession migrated lagging host rejects delayed pre-repair hashes but repairs new drift") {
    SimNetwork net(0x5A1E1503ULL);
    SessionTuning tuning;
    tuning.turn_interval_ms = 50;
    tuning.hash_every_turns = 1;
    tuning.host_timeout_ms = 1800;
    tuning.ping_interval_ms = 200;
    PeerNode old, host, client, healthy;
    unsigned captures = 0;
    for (auto* p : {&old, &host, &client, &healthy}) {
        p->session = std::make_unique<MpSession>(net.create_endpoint(), tuning);
        MpCallbacks cb;
        cb.capture_save = [p, &captures]() {
            ++captures;
            return p->world.save();
        };
        p->session->set_callbacks(std::move(cb));
    }
    LobbyConfig cfg;
    cfg.max_players = 4;
    REQUIRE(old.session->host(15074, cfg, "Old", false).ok());
    const auto ep = old.session->local_endpoint();
    REQUIRE(host.session->join(ep, "Successor").ok());
    REQUIRE(client.session->join(ep, "Repair").ok());
    REQUIRE(healthy.session->join(ep, "Healthy").ok());
    std::uint64_t now = 1000;
    auto advance = [&]() {
        now += 10;
        net.advance_to(now);
    };
    bool old_live = true;
    auto step = [&](int ms) {
        for (int i = 0; i < ms; i += 10) {
            advance();
            if (old_live) {
                old.pump(now);
            }
            host.pump(now);
            client.pump(now);
            healthy.pump(now);
        }
    };
    step(300);
    for (auto* p : {&host, &client, &healthy}) {
        p->session->set_local_ready(true);
    }
    step(300);
    REQUIRE(old.session->start_game().ok());
    step(3500);
    old_live = false;
    net.kill_endpoint(ep);
    step(3000);
    REQUIRE(host.session->is_host());
    host.session->request_pause(true);
    step(200);
    REQUIRE_FALSE(host.session->recovery_pending());
    REQUIRE_FALSE(host.session->commands_pending());
    REQUIRE(client.world.state_hash() == host.world.state_hash());
    REQUIRE(captures == 0u);
    REQUIRE(healthy.session->submit_command(anno::sim::MoveCmd{anno::sim::FigureId{3}, 50, 80}));
    REQUIRE(healthy.session->commands_pending());
    step(100);
    REQUIRE(host.session->commands_pending());
    host.session->request_pause(false);
    step(500);
    host.session->request_pause(true);
    step(100);
    REQUIRE_FALSE(healthy.session->commands_pending());
    REQUIRE_FALSE(host.session->commands_pending());
    REQUIRE(host.world.cmds_applied == 1u);

    // Let clients execute four turns while the promoted host services only network I/O.
    // Deliver the first mismatch promptly. Hold the remaining bad hashes in flight.
    const auto base = host.world.turn;
    client.world.accum ^= 0xDEADBEEFULL;
    host.session->request_pause(false);
    for (int i = 0; i < 23; ++i) {
        advance();
        host.session->tick(now);
        healthy.pump(now);
        if (client.world.turn > base) {
            net.set_conditions(SimNetConditions{800, 0, 0, 0, 0});
        }
        client.pump(now);
        net.set_conditions({});
    }
    host.session->request_pause(true);
    REQUIRE(client.world.turn == base + 4u);
    REQUIRE(host.world.turn == base);
    REQUIRE(captures == 0u);
    const auto first = host.session->poll_ready_turn();
    REQUIRE(first.has_value());
    host.world.apply_turn(*first);
    host.session->report_turn_executed(host.world.turn, host.world.state_hash());
    REQUIRE(captures == 1u);
    REQUIRE(host.session->recovery_pending());

    // Stage without committing so ready turns and the host's ACK gate can be inspected.
    for (int i = 0; i < 20 && !client.session->has_pending_snapshot(); ++i) {
        advance();
        host.pump(now);
        healthy.pump(now);
        client.session->tick(now);
    }
    REQUIRE(client.session->has_pending_snapshot());
    REQUIRE(client.session->recovery_pending());
    CHECK_FALSE(client.session->poll_ready_turn().has_value());
    REQUIRE(host.session->recovery_pending());
    // Suppress replay telemetry only. The reliable SnapshotAck is queued by commit
    // after tick and leaves on the following tick. Thus the old hashes are *above*
    // the host's verified floor when delivered, defeating a turn-only stale filter.
    net.set_conditions(SimNetConditions{0, 0, 1000, 0, 0});
    client.pump(now);
    net.set_conditions({});
    REQUIRE(client.session->recovery_pending());
    REQUIRE(client.world.state_hash() == host.world.state_hash());
    step(250);
    REQUIRE_FALSE(host.session->recovery_pending());
    REQUIRE(host.session->seats()[client.session->local_seat()].last_verified_turn == base + 1u);
    step(1000);
    CHECK(host.session->resync_count() == 1u);
    CHECK(client.session->resync_count() == 1u);
    CHECK(captures == 1u);

    // No blanket cooldown. A new, genuinely divergent generation must still repair.
    client.world.accum ^= 0x1234ABCDULL;
    host.session->request_pause(false);
    step(800);
    host.session->request_pause(true);
    step(300);
    CHECK(host.session->resync_count() == 2u);
    CHECK(client.session->resync_count() == 2u);
    CHECK(healthy.session->resync_count() == 0u);
    CHECK(captures == 2u);
    for (auto* p : {&host, &client, &healthy}) {
        CHECK_FALSE(p->session->recovery_pending());
        CHECK(p->session->phase() == SessionPhase::Playing);
        CHECK(p->world.turn == host.world.turn);
        CHECK(p->world.state_hash() == host.world.state_hash());
    }
}

TEST_CASE("MpSession: 4x speed with 50ms LAN turn cadence and adaptive slowest-peer CPU governor") {
    SimNetwork net(0x40040040ULL);
    net.set_conditions(SimNetConditions{10, 2, 0, 0, 0}); // 20ms RTT LAN
    SessionTuning tuning;
    tuning.turn_interval_ms = 100;
    tuning.hash_every_turns = 10;
    tuning.ping_interval_ms = 200;
    tuning.adaptive_speed_governor = true;
    tuning.fast_lan_turns_at_4x = true;

    PeerNode host{std::make_unique<MpSession>(net.create_endpoint(), tuning), {}, false};
    PeerNode peer{std::make_unique<MpSession>(net.create_endpoint(), tuning), {}, false};
    LobbyConfig cfg;
    cfg.max_players = 2;
    REQUIRE(host.session->host(0, cfg, "Host", false).ok());
    REQUIRE(peer.session->join(host.session->local_endpoint(), "Peer").ok());
    std::uint64_t now = 1000;
    auto step = [&](std::uint64_t ms) {
        for (std::uint64_t t = 0; t < ms; t += 25) {
            now += 25;
            net.advance_to(now);
            host.pump(now);
            peer.pump(now);
        }
    };
    step(400);
    peer.session->set_local_ready(true);
    step(200);
    REQUIRE(host.session->start_game().ok());
    step(600);

    // 1. Host switches to 400% (4x) on low-RTT LAN -> 50ms turns, 200ms step_ms (= 4.0x exact).
    host.session->report_local_advance_ms(1.2);
    peer.session->report_local_advance_ms(1.5);
    host.session->request_speed(400);
    step(1000);
    CHECK(host.session->speed_percent() == 400u);
    CHECK(peer.session->speed_percent() == 400u);
    CHECK(host.session->effective_speed_percent() == 400u);
    CHECK(peer.session->effective_speed_percent() == 400u);
    CHECK_FALSE(host.session->speed_governed());
    CHECK(host.session->resync_count() == 0u);

    // 2. Peer CPU gets overloaded (6.0ms per 20ms advance): governor smoothly paces step_ms down
    //    without freezing or desyncing the session!
    for (int i = 0; i < 16; ++i) {
        peer.session->report_local_advance_ms(6.0);
    }
    step(1200);
    CHECK(host.session->speed_percent() == 400u);
    CHECK(host.session->effective_speed_percent() < 400u);
    CHECK(host.session->effective_speed_percent() >= 100u);
    CHECK(host.session->speed_governed());
    CHECK(host.session->resync_count() == 0u);

    // 3. Peer load recovers (1.0ms per advance): governor smoothly ramps back up to full 400%!
    for (int i = 0; i < 32; ++i) {
        peer.session->report_local_advance_ms(1.0);
    }
    step(4000);
    CHECK(host.session->effective_speed_percent() == 400u);
    CHECK_FALSE(host.session->speed_governed());
    CHECK(host.session->resync_count() == 0u);

    // Pause briefly so in-flight turn bundles settle on both peers, then prove exact lockstep equality.
    host.session->request_pause(true);
    step(300);
    // Drain any in-flight turn on peer without emitting new non-paused turns.
    while (peer.world.turn < host.world.turn) {
        now += 25;
        net.advance_to(now);
        peer.pump(now);
    }
    CHECK(peer.world.turn == host.world.turn);
    CHECK(peer.world.state_hash() == host.world.state_hash());
    CHECK(host.session->resync_count() == 0u);
    CHECK(peer.session->resync_count() == 0u);
}

TEST_CASE("MpSession: 4x governor reacts under production 1000ms ping interval via Ch0 AckOnly telemetry") {
    SimNetwork net(0x41004100ULL);
    net.set_conditions(SimNetConditions{10, 2, 0, 0, 0}); // 20ms RTT LAN
    SessionTuning tuning;
    tuning.turn_interval_ms = 100;
    tuning.ping_interval_ms = 1000; // production default (1 Hz Ping/Pong)
    tuning.adaptive_speed_governor = true;
    tuning.fast_lan_turns_at_4x = true;

    PeerNode host{std::make_unique<MpSession>(net.create_endpoint(), tuning), {}, false};
    PeerNode peer{std::make_unique<MpSession>(net.create_endpoint(), tuning), {}, false};
    LobbyConfig cfg;
    cfg.max_players = 2;
    REQUIRE(host.session->host(0, cfg, "Host", false).ok());
    REQUIRE(peer.session->join(host.session->local_endpoint(), "Peer").ok());
    std::uint64_t now = 1000;
    auto step = [&](std::uint64_t ms) {
        for (std::uint64_t t = 0; t < ms; t += 25) {
            now += 25;
            net.advance_to(now);
            host.pump(now);
            peer.pump(now);
        }
    };
    step(400);
    peer.session->set_local_ready(true);
    step(200);
    REQUIRE(host.session->start_game().ok());
    step(600);

    host.session->report_local_advance_ms(1.0);
    peer.session->report_local_advance_ms(1.0);
    host.session->request_speed(400);
    step(600);
    CHECK(host.session->effective_speed_percent() == 400u);

    // Overload peer CPU right after a ping boundary; Ch0 AckOnly piggybacking must carry EMA to
    // the host and drop effective speed well before the next 1000 ms Ping/Pong cycle!
    for (int i = 0; i < 16; ++i) {
        peer.session->report_local_advance_ms(12.0);
    }
    step(400);
    CHECK(host.session->speed_governed());
    CHECK(host.session->effective_speed_percent() < 400u);
    CHECK(host.session->effective_speed_percent() >= 40u);
}

TEST_CASE("MpSession Tier 2: concurrent snapshot cap queues excess JIP peers and HashTree bisect reports diverged subsystem") {
    SimNetwork net(0x52005200ULL);
    net.set_conditions(SimNetConditions{15, 2, 0, 0, 0});
    SessionTuning tuning;
    tuning.turn_interval_ms = 100;
    tuning.hash_every_turns = 5;
    tuning.max_concurrent_snapshot_transfers = 2;
    ContentIdentity cid{0x11, 0x22, 0x33, kGameplayRevision, 0x44};

    auto make_node = [&](std::uint32_t ip) {
        auto n = std::make_unique<PeerNode>();
        n->session = std::make_unique<MpSession>(net.create_endpoint(ip), tuning);
        n->session->set_content_identity(cid);
        MpCallbacks cb;
        cb.capture_save = [raw = n.get()]() { return raw->world.save(); };
        cb.capture_hash_tree = [raw = n.get()]() {
            anno::sim::HashTree ht;
            ht.root.name = "world";
            ht.root.hash = raw->world.state_hash();
            ht.root.children.push_back(anno::sim::HashNode{"clock", 0, false, raw->world.turn, {}});
            ht.root.children.push_back(
                anno::sim::HashNode{"figures", 0, false, raw->world.accum, {}});
            return ht;
        };
        n->session->set_callbacks(std::move(cb));
        return n;
    };

    auto host = make_node(0x0A000001u);
    LobbyConfig cfg;
    cfg.max_players = 5;
    cfg.allow_jip = true;
    REQUIRE(host->session->host(15070, cfg, "Host", false).ok());
    REQUIRE(host->session->start_game().ok());

    std::uint64_t now = 1000;
    for (int i = 0; i < 20; ++i) {
        now += 25;
        net.advance_to(now);
        host->pump(now);
    }

    // 3 JIP peers join simultaneously while max_concurrent_snapshot_transfers == 2
    auto j1 = make_node(0x0A000002u);
    auto j2 = make_node(0x0A000003u);
    auto j3 = make_node(0x0A000004u);
    REQUIRE(j1->session->join(host->session->local_endpoint(), "J1").ok());
    REQUIRE(j2->session->join(host->session->local_endpoint(), "J2").ok());
    REQUIRE(j3->session->join(host->session->local_endpoint(), "J3").ok());

    std::size_t max_active_seen = 0u;
    std::size_t max_queued_seen = 0u;
    for (int i = 0; i < 200; ++i) {
        now += 25;
        net.advance_to(now);
        host->pump(now);
        j1->pump(now);
        j2->pump(now);
        j3->pump(now);
        max_active_seen = std::max(max_active_seen, host->session->active_snapshot_transfers());
        max_queued_seen = std::max(max_queued_seen, host->session->queued_snapshot_transfers());
    }
    CHECK(max_active_seen <= 2u);
    CHECK(max_queued_seen >= 1u);
    CHECK(j1->session->phase() == SessionPhase::Playing);
    CHECK(j2->session->phase() == SessionPhase::Playing);
    CHECK(j3->session->phase() == SessionPhase::Playing);

    // Inject a state divergence on j1 (corrupting figures digest) and verify HashTree bisect logs it.
    j1->world.accum ^= 0xDEADBEEFULL;
    for (int i = 0; i < 120; ++i) {
        now += 25;
        net.advance_to(now);
        host->pump(now);
        j1->pump(now);
        j2->pump(now);
        j3->pump(now);
    }
    CHECK(host->session->resync_count() >= 1u);
    CHECK(host->session->last_desync_diagnostic().find("figures=") != std::string::npos);
    CHECK(j1->session->last_desync_diagnostic().find("figures(") != std::string::npos);
    CHECK(j1->world.state_hash() == host->world.state_hash());
}

TEST_CASE("MpSession Tier 2: rejoin auth token blocks remote name hijack and preserves ai_takeover until activation") {
    SimNetwork net(0x53005300ULL);
    net.set_conditions(SimNetConditions{10, 2, 0, 0, 0});
    SessionTuning tuning;
    tuning.turn_interval_ms = 100;
    tuning.hash_every_turns = 5;
    ContentIdentity cid{0x55, 0x66, 0x77, kGameplayRevision, 0x88};

    auto make_node = [&](std::uint32_t ip) {
        auto n = std::make_unique<PeerNode>();
        n->session = std::make_unique<MpSession>(net.create_endpoint(ip), tuning);
        n->session->set_content_identity(cid);
        MpCallbacks cb;
        cb.capture_save = [raw = n.get()]() { return raw->world.save(); };
        n->session->set_callbacks(std::move(cb));
        return n;
    };

    auto host = make_node(0x0A010001u);
    auto alice = make_node(0x0A010002u);
    LobbyConfig cfg;
    cfg.max_players = 2; // exactly 2 seats: Host + Alice (no Open seat left)
    cfg.allow_jip = true;
    REQUIRE(host->session->host(15080, cfg, "Host", false).ok());
    REQUIRE(alice->session->join(host->session->local_endpoint(), "Alice").ok());

    std::uint64_t now = 1000;
    auto tick_ha = [&](int n) {
        for (int i = 0; i < n; ++i) {
            now += 25;
            net.advance_to(now);
            host->pump(now);
            alice->pump(now);
        }
    };
    tick_ha(20);
    alice->session->set_local_ready(true);
    tick_ha(10);
    REQUIRE(host->session->start_game().ok());
    tick_ha(25);

    const std::uint8_t alice_seat = alice->session->local_seat();
    const std::uint64_t alice_token = alice->session->local_auth_token();
    REQUIRE(alice_token != 0u);

    // Alice disconnects -> seat enters AI takeover.
    alice->session->disconnect();
    tick_ha(20);
    REQUIRE_FALSE(host->session->seats()[alice_seat].connected);
    REQUIRE(host->session->seats()[alice_seat].ai_takeover);

    // Impersonator from a different IP with the same name "Alice" and no token must be rejected!
    auto evil = make_node(0x0A010099u);
    REQUIRE(evil->session->join(host->session->local_endpoint(), "Alice").ok());
    for (int i = 0; i < 20; ++i) {
        now += 25;
        net.advance_to(now);
        host->pump(now);
        evil->pump(now);
    }
    CHECK(evil->session->phase() == SessionPhase::Disconnected);
    CHECK(host->session->seats()[alice_seat].ai_takeover);
    CHECK_FALSE(host->session->seats()[alice_seat].connected);

    // Legitimate Alice reconnects from a new IP (e.g. mobile/NAT switch) using her rejoin token!
    auto alice2 = make_node(0x0A010077u);
    alice2->session->set_rejoin_token(alice_token);
    REQUIRE(alice2->session->join(host->session->local_endpoint(), "AliceNewName").ok());
    // Right after JoinAccept (before snapshot verify), ai_takeover must STILL be true!
    for (int i = 0; i < 3; ++i) {
        now += 25;
        net.advance_to(now);
        host->pump(now);
        alice2->session->tick(now); // do NOT commit snapshot yet
    }
    REQUIRE(host->session->seats()[alice_seat].connected);
    CHECK(host->session->seats()[alice_seat].ai_takeover);

    // Once Alice2 finishes JIP snapshot + hash verification -> seat activates and ai_takeover clears!
    for (int i = 0; i < 120; ++i) {
        now += 25;
        net.advance_to(now);
        host->pump(now);
        alice2->pump(now);
    }
    CHECK(alice2->session->phase() == SessionPhase::Playing);
    CHECK(alice2->session->local_seat() == alice_seat);
    CHECK_FALSE(host->session->seats()[alice_seat].ai_takeover);
    CHECK(host->session->seats()[alice_seat].synced);
}
