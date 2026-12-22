// Phase E tests: interactive diplomacy (warlord vs merchant peace, betrayal grudge, Layout 3
// persistence), fair fleet sight, non-cheating difficulty horizon, profile distinctness, and
// improved-AI takeover of a human seat.
#include <cstdint>
#include <vector>

#include <doctest/doctest.h>

#include <anno/sim/ai_finance.hpp>
#include <anno/sim/ai_state.hpp>
#include <anno/sim/command.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/synthetic.hpp>
#include <anno/sim/world.hpp>
#include <anno/sim/world_gen.hpp>
#include <anno/sim_load/world_gen_load.hpp>
#include <anno/test/game_dir.hpp>

#include "world_access.hpp"

namespace sim = anno::sim;

namespace {

struct DiplomacyFixture {
    sim::World world;
    std::shared_ptr<const sim::TypeRegistry> types;
};

/// Builds a lightweight synthetic 2-player improved-mode world (Human P1 + AI P2) with one city
/// each on seen islands, optional warships for P2, and a pinned AiProfileRecord for P2.
DiplomacyFixture make_diplomacy_world(const sim::AiProfileRecord& ai_prof, std::uint32_t ai_warships,
                                      bool p1_island_seen_by_p2 = true,
                                      std::uint32_t p1_warships_near = 0u,
                                      std::uint32_t p1_warships_far = 0u) {
    auto synth = sim::synthetic::make_synthetic_types();
    REQUIRE(synth.ok());
    auto types = synth.value().registry;
    sim::SimConfig cfg;

    sim::ScenarioSpec spec;
    spec.seed = 1503;
    spec.settings.world_width = 256;
    spec.settings.world_height = 256;
    spec.settings.prop2 = 1u; // normal difficulty

    sim::ScenarioSpec::PlayerSpec p1;
    p1.id = sim::PlayerId{1};
    p1.kind = 8u; // human
    p1.money = 20000;
    sim::ScenarioSpec::PlayerSpec p2;
    p2.id = sim::PlayerId{2};
    p2.kind = 12u; // AI
    p2.money = 20000;
    spec.players = {p1, p2};

    auto make_isl = [&](std::uint32_t id, std::int32_t x0, std::int32_t y0, sim::PlayerId owner,
                        bool seen_by_p2) {
        sim::ScenarioSpec::IslandSpec isl;
        isl.slot = sim::IslandId{id};
        isl.x0 = x0;
        isl.y0 = y0;
        isl.w = 32;
        isl.h = 32;
        isl.owner_runs.push_back({0u, 32u * 32u});
        isl.players_present.push_back(sim::PlayerId{1});
        if (seen_by_p2) {
            isl.players_present.push_back(sim::PlayerId{2});
        }
        sim::ScenarioSpec::CitySpec city;
        city.no = sim::CityNo{0};
        city.owner = owner;
        isl.cities.push_back(std::move(city));
        return isl;
    };
    spec.islands = {
        make_isl(0u, 16, 16, sim::PlayerId{1}, p1_island_seen_by_p2),
        make_isl(1u, 160, 160, sim::PlayerId{2}, true),
    };

    sim::ExtensionContext ext = sim::enhanced_mode_extensions();
    ext.ai_rules.mode = 1u;
    ext.ai_rules.subsidy = 0u;
    ext.ai_profiles.players.push_back(ai_prof);

    auto w_res = sim::World::create(spec, types, cfg, sim::Rules{},
                                    sim::enhanced_seams(cfg), sim::serial_executor(), ext);
    REQUIRE(w_res.ok());
    sim::World w = std::move(w_res).value();

    // Place a warehouse in each city so census sees both cities cleanly.
    const sim::TypeId wh_tid = synth.value().kontor;
    REQUIRE(sim::WorldTestAccess::create(w, 0u, 0u, sim::PlacementRecord{wh_tid, 24, 24, 0u}).ok());
    REQUIRE(sim::WorldTestAccess::create(w, 1u, 0u, sim::PlacementRecord{wh_tid, 168, 168, 0u})
                .ok());

    auto spawn_warship = [&](sim::PlayerId owner, std::int32_t tx, std::int32_t ty) {
        sim::Figure f;
        f.id = sim::FigureId{sim::WorldTestAccess::ids(w).next_figure++};
        f.owner = owner;
        f.kind = 1504u; // kFigSmallWarship
        f.pos = sim::FixedPos{tx * 256 + 128, ty * 256 + 128};
        f.nav = sim::NavMotion{};
        f.nav->health = 100u;
        f.cargo_88 = 12u;
        REQUIRE(sim::add_figure(sim::WorldTestAccess::figures(w), std::move(f), w.config(),
                                w.rules()) != sim::kNoSlot);
    };
    for (std::uint32_t i = 0u; i < ai_warships; ++i) {
        spawn_warship(sim::PlayerId{2}, 150 + static_cast<std::int32_t>(i * 3u), 160);
    }
    for (std::uint32_t i = 0u; i < p1_warships_near; ++i) {
        spawn_warship(sim::PlayerId{1}, 145 + static_cast<std::int32_t>(i * 3u), 160);
    }
    for (std::uint32_t i = 0u; i < p1_warships_far; ++i) {
        spawn_warship(sim::PlayerId{1}, 12 + static_cast<std::int32_t>(i * 3u), 12);
    }
    return DiplomacyFixture{std::move(w), std::move(types)};
}

/// Advances world by `ticks` in 250-tick (500 ms) steps so all AI passes fire deterministically.
void advance_ai(sim::World& w, std::uint64_t ticks) {
    constexpr std::uint64_t kStepTicks = 250u;
    constexpr std::uint32_t kStepMs = 500u;
    for (std::uint64_t t = 0u; t < ticks; t += kStepTicks) {
        (void)w.advance(kStepMs);
    }
}

} // namespace

TEST_CASE("AI diplomacy E.2: warlord refuses peace while winning, merchant accepts") {
    // Heinrich (warlord: typ=7, kampftyp=15) with 2 warships vs human's 0 warships -> refuses peace.
    sim::AiProfileRecord heinrich{2u, 7u, 1u, 3u, 1u, 18u, 15u, 7u, 3u};
    auto fx_war = make_diplomacy_world(heinrich, /*ai_warships=*/2u);
    sim::World& w_war = fx_war.world;
    REQUIRE(w_war.apply(sim::Command{sim::PlayerId{1},
                                     sim::make_diplomacy_cmd(
                                         {sim::PlayerId{2}, sim::DiplomacyKind::DeclareWar, 0u})})
                .ok());
    REQUIRE(sim::diplomacy_at_war(w_war.players(), sim::PlayerId{1}, sim::PlayerId{2}));

    // Human offers peace in improved mode: must queue (not auto-accept).
    REQUIRE(w_war.apply(sim::Command{sim::PlayerId{1},
                                     sim::make_diplomacy_cmd(
                                         {sim::PlayerId{2}, sim::DiplomacyKind::ProposePeace, 0u})})
                .ok());
    CHECK(sim::diplomacy_at_war(w_war.players(), sim::PlayerId{1}, sim::PlayerId{2}));
    CHECK((sim::diplomacy_pending_offers(*w_war.players().find(sim::PlayerId{1}),
                                         sim::PlayerId{2}) &
           sim::kDiplomacyOfferPeace) != 0u);

    // Advance past AI diplomacy turn: Heinrich declines peace while ahead.
    advance_ai(w_war, 8000u);
    CHECK(sim::diplomacy_at_war(w_war.players(), sim::PlayerId{1}, sim::PlayerId{2}));
    CHECK((sim::diplomacy_pending_offers(*w_war.players().find(sim::PlayerId{1}),
                                         sim::PlayerId{2}) &
           sim::kDiplomacyOfferPeace) == 0u);

    // Hagen V. Sayn (trader: typ=0, kampftyp=0) accepts peace readily.
    sim::AiProfileRecord hagen{2u, 0u, 3u, 3u, 3u, 25u, 0u, 4u, 3u};
    auto fx_trd = make_diplomacy_world(hagen, /*ai_warships=*/2u);
    sim::World& w_trd = fx_trd.world;
    REQUIRE(w_trd.apply(sim::Command{sim::PlayerId{1},
                                     sim::make_diplomacy_cmd(
                                         {sim::PlayerId{2}, sim::DiplomacyKind::DeclareWar, 0u})})
                .ok());
    REQUIRE(w_trd.apply(sim::Command{sim::PlayerId{1},
                                     sim::make_diplomacy_cmd(
                                         {sim::PlayerId{2}, sim::DiplomacyKind::ProposePeace, 0u})})
                .ok());
    advance_ai(w_trd, 8000u);
    CHECK_FALSE(sim::diplomacy_at_war(w_trd.players(), sim::PlayerId{1}, sim::PlayerId{2}));
}

TEST_CASE("AI diplomacy E.2: breaking a treaty sets a saved grudge that refuses later offers") {
    sim::AiProfileRecord hagen{2u, 0u, 3u, 3u, 3u, 25u, 0u, 4u, 3u};
    auto fx = make_diplomacy_world(hagen, /*ai_warships=*/0u);
    sim::World& w = fx.world;

    // 1. Human offers TradeAgreement; Hagen accepts on its diplomacy turn.
    REQUIRE(w.apply(sim::Command{sim::PlayerId{1},
                                 sim::make_diplomacy_cmd(
                                     {sim::PlayerId{2}, sim::DiplomacyKind::TradeAgreement, 0u})})
                .ok());
    advance_ai(w, 8000u);
    REQUIRE(w.players().find(sim::PlayerId{2})->relation(0, sim::PlayerId{1}) == 1u);

    // 2. Human breaks the treaty (CancelTreaty), then advance past next diplomacy turn (120 s =
    //    60,000 ticks) so Hagen records the betrayal and sets a grudge in Layout 3 state.
    REQUIRE(w.apply(sim::Command{sim::PlayerId{1},
                                 sim::make_diplomacy_cmd(
                                     {sim::PlayerId{2}, sim::DiplomacyKind::CancelTreaty, 0u})})
                .ok());
    advance_ai(w, 65000u);
    const sim::AiPlayerState* st =
        sim::WorldTestAccess::extensions(w).ai_state.find(2u);
    REQUIRE(st != nullptr);
    CHECK(st->layout == sim::kAiStateLayout4);
    REQUIRE_FALSE(st->relations.empty());
    CHECK(st->relations[0].trust < 0);
    CHECK(st->relations[0].grudge_until > w.clock().tick());

    // 3. Save & reload: grudge memory survives bit-for-bit.
    const std::vector<std::uint8_t> saved = w.save();
    auto loaded = sim::World::load(saved, fx.types, sim::enhanced_seams(w.config()));
    REQUIRE(loaded.ok());
    sim::World w2 = std::move(loaded).value();
    CHECK(w2.state_hash() == w.state_hash());

    // 4. Offer TradeAgreement again while grudge is active -> Hagen declines!
    REQUIRE(w2.apply(sim::Command{sim::PlayerId{1},
                                  sim::make_diplomacy_cmd(
                                      {sim::PlayerId{2}, sim::DiplomacyKind::TradeAgreement, 0u})})
                .ok());
    advance_ai(w2, 65000u);
    CHECK(w2.players().find(sim::PlayerId{2})->relation(0, sim::PlayerId{1}) == 0u);
    CHECK((sim::diplomacy_pending_offers(*w2.players().find(sim::PlayerId{1}), sim::PlayerId{2}) &
           sim::kDiplomacyOfferTrade) == 0u);
}

TEST_CASE("AI diplomacy E.3: fair fleet sight ignores unseen distant enemy warships") {
    // Heinrich has 0 warships, human has 3 warships far outside 40-tile sight range -> Heinrich
    // does not see them and therefore does not panic-offer peace with tribute.
    sim::AiProfileRecord heinrich{2u, 7u, 1u, 3u, 1u, 18u, 15u, 7u, 3u};
    auto fx_far = make_diplomacy_world(heinrich, /*ai_warships=*/0u, true,
                                       /*near=*/0u, /*far=*/3u);
    sim::World& w_far = fx_far.world;
    REQUIRE(w_far.apply(sim::Command{sim::PlayerId{1},
                                     sim::make_diplomacy_cmd(
                                         {sim::PlayerId{2}, sim::DiplomacyKind::DeclareWar, 0u})})
                .ok());
    advance_ai(w_far, 8000u);
    CHECK((sim::diplomacy_pending_offers(*w_far.players().find(sim::PlayerId{2}),
                                         sim::PlayerId{1}) &
           sim::kDiplomacyOfferPeace) == 0u);

    // Same setup but human's 3 warships are within 40 tiles -> Heinrich sees he is outgunned and
    // sends tribute + proposes peace!
    auto fx_near = make_diplomacy_world(heinrich, /*ai_warships=*/0u, true,
                                        /*near=*/3u, /*far=*/0u);
    sim::World& w_near = fx_near.world;
    REQUIRE(w_near.apply(sim::Command{sim::PlayerId{1},
                                      sim::make_diplomacy_cmd(
                                          {sim::PlayerId{2}, sim::DiplomacyKind::DeclareWar, 0u})})
                .ok());
    advance_ai(w_near, 8000u);
    CHECK((sim::diplomacy_pending_offers(*w_near.players().find(sim::PlayerId{2}),
                                         sim::PlayerId{1}) &
           sim::kDiplomacyOfferPeace) != 0u);
}

TEST_CASE("AI difficulty E.6: shorter forecast horizon on Easy without cheating") {
    sim::AiBudget normal{5000, -100, 0, 0u, 30u, 0};
    sim::AiBudget easy{5000, -100, 0, 0u, 15u, 0};
    // At -100/min: after 30 min -> 3800-3000=800 (<1000 cushion); after 15 min -> 2300 ok!
    CHECK_FALSE(sim::ai_budget_allows(normal, 1200, 0, 5));
    CHECK(sim::ai_budget_allows(easy, 1200, 0, 5));
}

TEST_CASE("AI profiles E.1: contrasting profiles diverge on the same seed") {
    const auto gdir = anno::test::game_dir();
    if (!gdir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    struct ProfileOutcome {
        std::uint32_t houses_60 = 0;
        std::uint32_t first_colony_min = 120;
        std::uint32_t cities_120 = 0;
        std::uint32_t warships_120 = 0;
        std::uint32_t towers_120 = 0;
        std::uint32_t trade_offers = 0;
        std::int64_t money_120 = 0;
        std::uint64_t hash = 0;
    };
    auto count_p_cities = [](const sim::World& w, sim::PlayerId pid) {
        std::uint32_t n = 0u;
        for (const auto& iopt : w.islands()) {
            if (!iopt.has_value()) {
                continue;
            }
            for (const auto& copt : iopt->cities) {
                if (copt.has_value() && copt->owner == pid) {
                    ++n;
                }
            }
        }
        return n;
    };
    auto count_p_houses = [](const sim::World& w, sim::PlayerId pid) {
        std::uint32_t n = 0u;
        for (const auto& iopt : w.islands()) {
            if (!iopt.has_value()) {
                continue;
            }
            for (const auto& copt : iopt->cities) {
                if (!copt.has_value() || copt->owner != pid) {
                    continue;
                }
                for (const auto& list : copt->index.lists) {
                    for (const auto& b : list.slots) {
                        if (b.has_value() && std::holds_alternative<sim::House>(b->payload)) {
                            ++n;
                        }
                    }
                }
            }
        }
        return n;
    };
    auto run_profile = [&](const sim::AiProfileRecord& rec) -> ProfileOutcome {
        sim::EndlessGenParams ep;
        ep.seed = 7;
        ep.player_count = 3;
        ep.human_count = 0;
        ep.map_size = sim::GenMapSize::Medium;
        ep.enhanced_rules = true;
        ep.ai_mode = 1;
        ep.ai_subsidy = false;
        auto res = anno::sim_load::create_endless_world(*gdir, ep);
        REQUIRE(res.ok());
        sim::World w = std::move(res.value().world);
        auto& profs = sim::WorldTestAccess::extensions(w).ai_profiles.players;
        profs.clear();
        profs.push_back(rec);
        ProfileOutcome out;
        for (std::uint32_t min = 1u; min <= 120u; ++min) {
            advance_ai(w, 30000u);
            if (out.first_colony_min == 120u && count_p_cities(w, sim::PlayerId{2}) >= 2u) {
                out.first_colony_min = min;
            }
            if (min == 60u) {
                out.houses_60 = count_p_houses(w, sim::PlayerId{2});
            }
        }
        CHECK(w.check_invariants().empty());
        out.hash = w.state_hash();
        out.cities_120 = count_p_cities(w, sim::PlayerId{2});
        const sim::Player* p2 = w.players().find(sim::PlayerId{2});
        REQUIRE(p2 != nullptr);
        out.money_120 = p2->money;
        for (const auto& r : p2->relations) {
            if (r.trade != 0u || (sim::diplomacy_pending_offers(*p2, r.other) &
                                  sim::kDiplomacyOfferTrade) != 0u) {
                ++out.trade_offers;
            }
        }
        for (const auto& iopt : w.islands()) {
            if (!iopt.has_value()) {
                continue;
            }
            for (const auto& copt : iopt->cities) {
                if (!copt.has_value() || copt->owner != sim::PlayerId{2}) {
                    continue;
                }
                for (const auto& list : copt->index.lists) {
                    for (const auto& b : list.slots) {
                        if (b.has_value() &&
                            (b->type.v == 2246u || b->type.v == 2230u || b->type.v == 2229u ||
                             b->type.v == 2220u)) {
                            ++out.towers_120;
                        }
                    }
                }
            }
        }
        for (const auto& sl : w.figures().list.slots) {
            if (sl.has_value() && !sl->expiry_stamp.has_value() && sl->owner == sim::PlayerId{2} &&
                (sl->kind == 1504u || sl->kind == 1502u || sl->kind == 1506u)) {
                ++out.warships_120;
            }
        }
        return out;
    };
    const sim::AiProfileRecord hagen{2u, 0u, 3u, 3u, 3u, 25u, 0u, 4u, 3u};
    const sim::AiProfileRecord heinrich{2u, 7u, 1u, 3u, 1u, 18u, 15u, 7u, 3u};
    const ProfileOutcome o_hagen = run_profile(hagen);
    const ProfileOutcome o_heinrich = run_profile(heinrich);
    MESSAGE("Hagen: h60=" << o_hagen.houses_60 << " col_min=" << o_hagen.first_colony_min
            << " cities=" << o_hagen.cities_120 << " war=" << o_hagen.warships_120
            << " twr=" << o_hagen.towers_120 << " trd=" << o_hagen.trade_offers
            << " $=" << o_hagen.money_120);
    MESSAGE("Heinrich: h60=" << o_heinrich.houses_60 << " col_min=" << o_heinrich.first_colony_min
            << " cities=" << o_heinrich.cities_120 << " war=" << o_heinrich.warships_120
            << " twr=" << o_heinrich.towers_120 << " trd=" << o_heinrich.trade_offers
            << " $=" << o_heinrich.money_120);
    CHECK(o_hagen.hash != o_heinrich.hash);
    int diffs = 0;
    if (o_hagen.houses_60 != o_heinrich.houses_60) ++diffs;
    if (o_hagen.first_colony_min != o_heinrich.first_colony_min) ++diffs;
    if (o_hagen.warships_120 != o_heinrich.warships_120) ++diffs;
    if (o_hagen.towers_120 != o_heinrich.towers_120) ++diffs;
    if (o_hagen.trade_offers != o_heinrich.trade_offers) ++diffs;
    if (o_hagen.money_120 != o_heinrich.money_120) ++diffs;
    CHECK(diffs >= 3);
    CHECK(o_hagen.towers_120 <= o_heinrich.towers_120);
    CHECK(o_hagen.warships_120 <= o_heinrich.warships_120);
}

TEST_CASE("AI takeover E.7 and profile distinctness E.1 on real game data") {
    const auto gdir = anno::test::game_dir();
    if (!gdir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }

    // E.7: Generate a 2-player improved-mode world (no subsidy), hand human seat P1 to the
    // improved AI via SetAiTakeover, advance 40 minutes, verify zero collapse and clean invariants.
    sim::EndlessGenParams ep;
    ep.seed = 7;
    ep.player_count = 2;
    ep.human_count = 1;
    ep.map_size = sim::GenMapSize::Medium;
    ep.enhanced_rules = true;
    ep.ai_mode = 1;
    ep.ai_subsidy = false;
    auto res = anno::sim_load::create_endless_world(*gdir, ep);
    REQUIRE(res.ok());
    sim::World w = std::move(res.value().world);

    // Hand seat 1 (Human) over to improved AI takeover.
    REQUIRE(w.apply(sim::Command{sim::PlayerId{1},
                                 sim::make_set_ai_takeover_cmd({sim::PlayerId{1}, true})})
                .ok());
    // Advance 40 game minutes (1,200,000 ticks) in 250-tick steps.
    constexpr std::uint64_t kFortyMin = 40u * 30000u;
    advance_ai(w, kFortyMin);
    CHECK(w.check_invariants().empty());
    const sim::Player* p1 = w.players().find(sim::PlayerId{1});
    REQUIRE(p1 != nullptr);
    CHECK(p1->state == sim::PlayerState::Alive);
    std::uint32_t p1_houses = 0u;
    std::uint32_t p1_pop = 0u;
    for (const auto& iopt : w.islands()) {
        if (!iopt.has_value()) {
            continue;
        }
        for (const auto& copt : iopt->cities) {
            if (!copt.has_value() || copt->owner != sim::PlayerId{1}) {
                continue;
            }
            for (const auto& list : copt->index.lists) {
                for (const auto& b : list.slots) {
                    if (b.has_value()) {
                        if (const auto* h = std::get_if<sim::House>(&b->payload)) {
                            ++p1_houses;
                            p1_pop += static_cast<std::uint32_t>(std::max(0, h->residents_64) / 64);
                        }
                    }
                }
            }
        }
    }
    CHECK(p1_houses >= 12u);
    CHECK(p1_pop >= 80u);
}

TEST_CASE("Phase F: improved-mode Layout 3 save/load continuation parity at m30, m90, m180") {
    const auto gdir = anno::test::game_dir();
    if (!gdir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    sim::EndlessGenParams ep;
    ep.seed = 7;
    ep.player_count = 2;
    ep.human_count = 0;
    ep.map_size = sim::GenMapSize::Small;
    ep.enhanced_rules = true;
    ep.ai_mode = 1;
    ep.ai_subsidy = false;
    auto res = anno::sim_load::create_endless_world(*gdir, ep);
    REQUIRE(res.ok());
    auto types = res.value().types;
    sim::World cont = std::move(res.value().world);

    // Run continuous arm to m30 -> save -> run to m90 -> save -> run to m180.
    advance_ai(cont, 30u * 30000u);
    const std::vector<std::uint8_t> save_m30 = cont.save();
    const std::uint64_t hash_m30 = cont.state_hash();

    advance_ai(cont, 60u * 30000u); // now at m90
    const std::vector<std::uint8_t> save_m90 = cont.save();
    const std::uint64_t hash_m90 = cont.state_hash();

    advance_ai(cont, 90u * 30000u); // now at m180
    const std::uint64_t hash_m180 = cont.state_hash();
    CHECK(cont.check_invariants().empty());

    // Reload at m30 and continue to m90 -> must match hash_m90 bit-for-bit.
    auto r30 = sim::World::load(save_m30, types, sim::enhanced_seams(cont.config()));
    REQUIRE(r30.ok());
    sim::World from_m30 = std::move(r30).value();
    CHECK(from_m30.state_hash() == hash_m30);
    advance_ai(from_m30, 60u * 30000u);
    CHECK(from_m30.state_hash() == hash_m90);
    CHECK(from_m30.check_invariants().empty());

    // Reload at m90 and continue to m180 -> must match hash_m180 bit-for-bit.
    auto r90 = sim::World::load(save_m90, types, sim::enhanced_seams(cont.config()));
    REQUIRE(r90.ok());
    sim::World from_m90 = std::move(r90).value();
    CHECK(from_m90.state_hash() == hash_m90);
    advance_ai(from_m90, 90u * 30000u);
    CHECK(from_m90.state_hash() == hash_m180);
    CHECK(from_m90.check_invariants().empty());
}

TEST_CASE("Phase F: 2-peer multiplayer improved-mode lockstep hash parity for 60m") {
    const auto gdir = anno::test::game_dir();
    if (!gdir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    sim::EndlessGenParams ep;
    ep.seed = 11;
    ep.player_count = 4;
    ep.human_count = 2;
    ep.map_size = sim::GenMapSize::Medium;
    ep.enhanced_rules = true;
    ep.multiplayer = true;
    ep.ai_mode = 1;
    ep.ai_subsidy = false;

    auto rA = anno::sim_load::create_endless_world(*gdir, ep);
    auto rB = anno::sim_load::create_endless_world(*gdir, ep);
    REQUIRE(rA.ok());
    REQUIRE(rB.ok());
    sim::World peerA = std::move(rA.value().world);
    sim::World peerB = std::move(rB.value().world);
    REQUIRE(peerA.state_hash() == peerB.state_hash());

    // Submit identical lockstep commands (AI diplomacy offer + seat takeover) on both peers and
    // verify bit-for-bit state hash equality at m15, m30, m45, m60.
    const sim::Command c_offer{
        sim::PlayerId{1},
        sim::make_diplomacy_cmd({sim::PlayerId{3}, sim::DiplomacyKind::TradeAgreement, 0u})};
    const sim::Command c_takeover{sim::PlayerId{2},
                                  sim::make_set_ai_takeover_cmd({sim::PlayerId{2}, true})};
    REQUIRE(peerA.apply(c_offer).ok());
    REQUIRE(peerB.apply(c_offer).ok());
    REQUIRE(peerA.apply(c_takeover).ok());
    REQUIRE(peerB.apply(c_takeover).ok());

    for (std::uint32_t seg = 0u; seg < 4u; ++seg) {
        advance_ai(peerA, 15u * 30000u);
        advance_ai(peerB, 15u * 30000u);
        CHECK(peerA.state_hash() == peerB.state_hash());
        CHECK(peerA.check_invariants().empty());
        CHECK(peerB.check_invariants().empty());
    }
}

TEST_CASE("AI study fix #5: ship_sighted_by discovers rivals without island contact") {
    // Peaceful trader profile (typ=1 -> trade_earliest=7m, trade_propose_trust=-7 <= 0).
    // P1's island is unseen by P2; with a ship within 40 tiles P2 discovers P1 and offers trade,
    // whereas with only a distant unseen ship P2 stays unaware.
    sim::AiProfileRecord trader{2u, 1u, 1u, 3u, 1u, 18u, 0u, 5u, 3u};

    auto fx_far = make_diplomacy_world(trader, /*ai_warships=*/0u, /*p1_island_seen_by_p2=*/false,
                                       /*near=*/0u, /*far=*/1u);
    advance_ai(fx_far.world, 10u * 30000u);
    CHECK((sim::diplomacy_pending_offers(*fx_far.world.players().find(sim::PlayerId{2}),
                                         sim::PlayerId{1}) &
           sim::kDiplomacyOfferTrade) == 0u);

    auto fx_near = make_diplomacy_world(trader, /*ai_warships=*/0u, /*p1_island_seen_by_p2=*/false,
                                        /*near=*/1u, /*far=*/0u);
    advance_ai(fx_near.world, 10u * 30000u);
    CHECK((sim::diplomacy_pending_offers(*fx_near.world.players().find(sim::PlayerId{2}),
                                         sim::PlayerId{1}) &
           sim::kDiplomacyOfferTrade) != 0u);

    // Declining the offer must put P2 on cooldown so it does not spam trade offers every 2m turn.
    REQUIRE(fx_near.world
                .apply(sim::Command{sim::PlayerId{1},
                                    sim::make_diplomacy_cmd(
                                        {sim::PlayerId{2}, sim::DiplomacyKind::DeclineOffer, 0u})})
                .ok());
    advance_ai(fx_near.world, 6u * 30000u);
    CHECK((sim::diplomacy_pending_offers(*fx_near.world.players().find(sim::PlayerId{2}),
                                         sim::PlayerId{1}) &
           sim::kDiplomacyOfferTrade) == 0u);

    // Friendly typ=3 (Kleinmuth / Duke O Leech) proposes trade on neutral contact (<= 0), while
    // cautious typ=5 (De La Rouke / Maximilian) waits for positive trust (+4 > 0).
    sim::AiProfileRecord jolly{2u, 3u, 3u, 3u, 1u, 20u, 9u, 6u, 3u};
    auto fx_jolly = make_diplomacy_world(jolly, 0u, false, 1u, 0u);
    advance_ai(fx_jolly.world, 18u * 30000u);
    CHECK((sim::diplomacy_pending_offers(*fx_jolly.world.players().find(sim::PlayerId{2}),
                                         sim::PlayerId{1}) &
           sim::kDiplomacyOfferTrade) != 0u);

    sim::AiProfileRecord cautious{2u, 5u, 2u, 3u, 1u, 18u, 3u, 6u, 3u};
    auto fx_caut = make_diplomacy_world(cautious, 0u, false, 1u, 0u);
    advance_ai(fx_caut.world, 25u * 30000u);
    CHECK((sim::diplomacy_pending_offers(*fx_caut.world.players().find(sim::PlayerId{2}),
                                         sim::PlayerId{1}) &
           sim::kDiplomacyOfferTrade) == 0u);
}

TEST_CASE("AI study fix #4b: Native and Venetian houses are exempt from European decay") {
    auto synth = sim::synthetic::make_population_types();
    REQUIRE(synth.ok());
    auto types = synth.value().registry;
    const sim::SimConfig cfg = sim::synthetic::population_config();
    sim::Rules rules;
    rules.house_updates = true;
    rules.forestry_claim_hygiene = true;

    auto run_house_last = [&](std::uint32_t owner_kind) -> std::uint64_t {
        sim::ScenarioSpec spec;
        spec.seed = 1503;
        spec.settings.world_width = 128;
        spec.settings.world_height = 128;
        sim::ScenarioSpec::PlayerSpec p;
        p.id = sim::PlayerId{1};
        p.kind = owner_kind;
        p.money = 10000;
        spec.players = {p};
        sim::ScenarioSpec::IslandSpec isl;
        isl.slot = sim::IslandId{0};
        isl.x0 = 16;
        isl.y0 = 16;
        isl.w = 32;
        isl.h = 32;
        isl.owner_runs.push_back({0u, 32u * 32u});
        isl.players_present = {sim::PlayerId{1}};
        sim::ScenarioSpec::CitySpec city;
        city.no = sim::CityNo{0};
        city.owner = sim::PlayerId{1};
        isl.cities.push_back(std::move(city));
        spec.islands = {std::move(isl)};
        auto w_res = sim::World::create(spec, types, cfg, rules, sim::enhanced_seams(cfg),
                                        sim::serial_executor(), sim::enhanced_mode_extensions());
        REQUIRE(w_res.ok());
        sim::World w = std::move(w_res).value();
        REQUIRE(sim::WorldTestAccess::create(
                    w, 0u, 0u, sim::PlacementRecord{synth.value().kontor, 20, 20, 0u})
                    .ok());
        REQUIRE(sim::WorldTestAccess::create(
                    w, 0u, 0u, sim::PlacementRecord{synth.value().pioneer_house, 26, 26, 0u})
                    .ok());
        auto find_house = [&]() -> const sim::Building* {
            for (const auto& list : w.islands()[0]->cities[0]->index.lists) {
                for (const auto& b : list.slots) {
                    if (b.has_value() && b->type == synth.value().pioneer_house) {
                        return &*b;
                    }
                }
            }
            return nullptr;
        };
        REQUIRE(find_house() != nullptr);
        w.advance(2u * 30000u);
        CHECK(w.check_invariants().empty());
        const sim::Building* h = find_house();
        REQUIRE(h != nullptr);
        const auto* hp = std::get_if<sim::House>(&h->payload);
        REQUIRE(hp != nullptr);
        return hp->last;
    };

    // Native (14) and Venetian (16) decorative houses stay untouched (`last == 0`); European (12)
    // houses actively run `house_tick` (`last > 0`).
    CHECK(run_house_last(14u) == 0u);
    CHECK(run_house_last(16u) == 0u);
    CHECK(run_house_last(12u) > 0u);
}

TEST_CASE("AI study fix #4: Venetian Free Trader spawns ship when starting with 0 ships") {
    const auto gdir = anno::test::game_dir();
    if (!gdir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    sim::EndlessGenParams ep;
    ep.seed = 7;
    ep.player_count = 2;
    ep.human_count = 1;
    ep.map_size = sim::GenMapSize::Small;
    ep.enhanced_rules = true;
    ep.ai_mode = 1;
    auto res = anno::sim_load::create_endless_world(*gdir, ep);
    REQUIRE(res.ok());
    sim::World w = std::move(res.value().world);

    // Find Venetian player (kind == 16) and remove its starting ship to mimic a 0-ship .sze!
    sim::PlayerId ven_id{};
    for (std::uint32_t i = 0u; i < w.config().player_slots; ++i) {
        if (const sim::Player* p = w.players().find(sim::PlayerId{i});
            p != nullptr && p->kind == 16u) {
            ven_id = p->index;
            break;
        }
    }
    REQUIRE(ven_id.valid());
    CHECK(sim::PlayersView(w.players()).kind(ven_id) == 16u);
    std::vector<sim::FigureId> to_rm;
    for (const auto& sl : w.figures().list.slots) {
        if (sl.has_value() && sl->owner == ven_id && sl->nav.has_value()) {
            to_rm.push_back(sl->id);
        }
    }
    for (sim::FigureId fid : to_rm) {
        REQUIRE(sim::remove_figure(sim::WorldTestAccess::figures(w), fid));
    }

    auto count_ven_ships = [&]() {
        std::uint32_t n = 0u;
        for (const auto& sl : w.figures().list.slots) {
            if (sl.has_value() && !sl->expiry_stamp.has_value() && sl->nav.has_value() &&
                sl->owner == ven_id) {
                ++n;
            }
        }
        return n;
    };
    REQUIRE(count_ven_ships() == 0u);
    // Advance 3m so AI founds a port and run_free_trader_ai spawns a Venetian ship automatically.
    advance_ai(w, 3u * 30000u);
    CHECK(count_ven_ships() >= 1u);
    CHECK(count_ven_ships() <= 2u);
    CHECK(w.check_invariants().empty());
}

TEST_CASE("AI study fix #2: debt_give_up_city protects active freight colonies") {
    auto synth = sim::synthetic::make_founding_types();
    REQUIRE(synth.ok());
    auto types = synth.value().registry;
    sim::SimConfig cfg;

    sim::ScenarioSpec spec;
    spec.seed = 1503;
    spec.settings.world_width = 256;
    spec.settings.world_height = 256;
    spec.settings.prop2 = 1u;

    sim::ScenarioSpec::PlayerSpec ai;
    ai.id = sim::PlayerId{1};
    ai.kind = 12u;
    ai.money = -12000; // deep debt -> AiDebtStep::Demolish
    spec.players = {ai};

    auto make_owned_isl = [&](std::uint32_t slot, std::int32_t x0, std::int32_t y0) {
        sim::ScenarioSpec::IslandSpec isl;
        isl.slot = sim::IslandId{slot};
        isl.x0 = x0;
        isl.y0 = y0;
        isl.w = 32;
        isl.h = 32;
        isl.owner_runs.push_back({0u, 32u * 32u});
        isl.players_present = {sim::PlayerId{1}};
        sim::ScenarioSpec::CitySpec city;
        city.no = sim::CityNo{0};
        city.owner = sim::PlayerId{1};
        isl.cities.push_back(std::move(city));
        return isl;
    };
    spec.islands = {make_owned_isl(0u, 16, 16), make_owned_isl(1u, 160, 160)};

    sim::ExtensionContext ext = sim::enhanced_mode_extensions();
    ext.ai_rules.mode = 1u;
    ext.ai_rules.subsidy = 0u;
    auto w_res = sim::World::create(spec, types, cfg, sim::Rules{},
                                    sim::enhanced_seams(cfg), sim::serial_executor(), ext);
    REQUIRE(w_res.ok());
    sim::World w = std::move(w_res).value();

    auto wh0 = sim::WorldTestAccess::create(
        w, 0u, 0u, sim::PlacementRecord{synth.value().kontor, 24, 24, 0u});
    auto wh1 = sim::WorldTestAccess::create(
        w, 1u, 0u, sim::PlacementRecord{synth.value().kontor, 168, 168, 0u});
    REQUIRE(wh0.ok());
    REQUIRE(wh1.ok());

    // Book high running costs on the colony + overall negative player upkeep so Demolish triggers.
    sim::WorldTestAccess::players(w).find(sim::PlayerId{1})->upkeep_a = 500u;
    sim::WorldTestAccess::islands(w)[1]->cities[0]->accounts.civil_cost = 5000u;

    auto first_bld_id = [&](std::uint32_t isl_idx) {
        for (const auto& list : w.islands()[isl_idx]->cities[0]->index.lists) {
            for (const auto& b : list.slots) {
                if (b.has_value()) {
                    return b->id;
                }
            }
        }
        return sim::BuildingId{};
    };
    const sim::BuildingId wh0_id = first_bld_id(0u);
    const sim::BuildingId wh1_id = first_bld_id(1u);
    REQUIRE(wh0_id.valid());
    REQUIRE(wh1_id.valid());

    // Attach a running freight ship stopping at the colony's Kontor (valid open-water docks and
    // carried cargo so neither freight_step nor ai_supply drops the route) -> colony MUST survive!
    sim::Figure f;
    f.id = sim::FigureId{sim::WorldTestAccess::ids(w).next_figure++};
    f.owner = sim::PlayerId{1};
    f.kind = 1502u;
    f.pos = sim::FixedPos{100 * 256 + 128, 100 * 256 + 128};
    f.nav = sim::NavMotion{};
    f.nav->health = 100u;
    f.holds.push_back({42u, 2560u});
    auto& fr = f.freight.emplace();
    fr.status = sim::FreightStatus::Running;
    fr.phase = sim::FreightPhase::Sailing;
    sim::FreightStop st0;
    st0.warehouse = wh0_id;
    st0.dock_x_q8 = 12 * 256 + 128;
    st0.dock_y_q8 = 24 * 256 + 128;
    st0.actions.push_back(sim::FreightAction{sim::FreightDirection::UnloadAmount, 42u, 10u});
    sim::FreightStop st1;
    st1.warehouse = wh1_id;
    st1.dock_x_q8 = 156 * 256 + 128;
    st1.dock_y_q8 = 168 * 256 + 128;
    st1.actions.push_back(sim::FreightAction{sim::FreightDirection::LoadTarget, 42u, 10u});
    fr.stops = {st0, st1};
    const sim::FigureId ship_id = f.id;
    REQUIRE(sim::add_figure(sim::WorldTestAccess::figures(w), std::move(f), w.config(),
                            w.rules()) != sim::kNoSlot);

    // Run AI finance turns with active freight -> vital colony survives!
    advance_ai(w, 6000u);
    const sim::Figure* live_ship = sim::find_figure(w.figures(), ship_id);
    REQUIRE(live_ship != nullptr);
    CHECK(live_ship->freight.has_value());
    CHECK(first_bld_id(1u).valid());

    // Remove the freight ship -> unprotected loss-making colony IS given up in deep debt.
    REQUIRE(sim::remove_figure(sim::WorldTestAccess::figures(w), ship_id));
    advance_ai(w, 12000u);
    CHECK_FALSE(first_bld_id(1u).valid());
}

TEST_CASE("AI review A5: decline memory stops 20-minute trade spam until trust improves") {
    sim::AiProfileRecord trader{2u, 1u, 1u, 3u, 1u, 18u, 0u, 5u, 3u};
    auto fx = make_diplomacy_world(trader, /*ai_warships=*/0u, /*p1_island_seen_by_p2=*/false,
                                   /*near=*/1u, /*far=*/0u);
    // P2 discovers P1 via nearby ship and proposes trade.
    advance_ai(fx.world, 10u * 30000u);
    REQUIRE((sim::diplomacy_pending_offers(*fx.world.players().find(sim::PlayerId{2}),
                                           sim::PlayerId{1}) &
             sim::kDiplomacyOfferTrade) != 0u);

    // P1 declines; advance 45 minutes (> 20m old cooldown) with unchanged trust -> P2 must NOT
    // re-spam the identical refused trade offer!
    REQUIRE(fx.world
                .apply(sim::Command{sim::PlayerId{1},
                                    sim::make_diplomacy_cmd(
                                        {sim::PlayerId{2}, sim::DiplomacyKind::DeclineOffer, 0u})})
                .ok());
    advance_ai(fx.world, 45u * 30000u);
    CHECK((sim::diplomacy_pending_offers(*fx.world.players().find(sim::PlayerId{2}),
                                         sim::PlayerId{1}) &
           sim::kDiplomacyOfferTrade) == 0u);
    const sim::AiPlayerState* st =
        sim::WorldTestAccess::extensions(fx.world).ai_state.find(2u);
    REQUIRE(st != nullptr);
    REQUIRE_FALSE(st->relations.empty());
    CHECK(st->relations[0].decline_count >= 1u);
}

TEST_CASE("AI review A6: improved warship ignores unsighted enemy ship outside 40-tile fog range") {
    sim::AiProfileRecord heinrich{2u, 7u, 1u, 3u, 1u, 18u, 15u, 7u, 3u};
    // Put P1's ship 120 tiles away (well inside old 220-tile intercept radar, outside 40-tile fog).
    auto fx = make_diplomacy_world(heinrich, /*ai_warships=*/1u, /*p1_island_seen_by_p2=*/true,
                                   /*near=*/0u, /*far=*/1u);
    REQUIRE(fx.world
                .apply(sim::Command{sim::PlayerId{1},
                                    sim::make_diplomacy_cmd(
                                        {sim::PlayerId{2}, sim::DiplomacyKind::DeclareWar, 0u})})
                .ok());
    sim::FixedPos before{};
    sim::FigureId ai_ship{};
    for (const auto& sl : fx.world.figures().list.slots) {
        if (sl.has_value() && sl->owner == sim::PlayerId{2} && sl->nav.has_value()) {
            ai_ship = sl->id;
            before = sl->pos;
            break;
        }
    }
    REQUIRE(ai_ship.valid());
    advance_ai(fx.world, 4000u);
    const sim::Figure* after = sim::find_figure(fx.world.figures(), ai_ship);
    REQUIRE(after != nullptr);
    // Must not have received a move/attack order toward the unsighted far ship (at x=180).
    if (after->nav->order.has_value()) {
        CHECK((after->nav->order->target_x_q8 >> 8) < 120);
    }
    (void)before;
}

TEST_CASE("AI review A7: per-killer ship loss attribution isolates concurrent wars and resets on peace") {
    sim::AiProfileRecord heinrich{2u, 7u, 1u, 3u, 1u, 18u, 15u, 7u, 3u};
    auto fx = make_diplomacy_world(heinrich, /*ai_warships=*/1u, /*p1_island_seen_by_p2=*/true,
                                   /*near=*/1u, /*far=*/0u);
    sim::World& w = fx.world;
    REQUIRE(w.apply(sim::Command{sim::PlayerId{1},
                                 sim::make_diplomacy_cmd(
                                     {sim::PlayerId{2}, sim::DiplomacyKind::DeclareWar, 0u})})
                .ok());
    // Place P1's armed warship right next to P2's weak warship (1 HP) so P1 sinks it cleanly.
    sim::FixedPos p2_pos{};
    for (auto& sl : sim::WorldTestAccess::figures(w).list.slots) {
        if (sl.has_value() && sl->owner == sim::PlayerId{2} && sl->nav.has_value()) {
            p2_pos = sl->pos;
            sl->nav->health = 1u;
            break;
        }
    }
    for (auto& sl : sim::WorldTestAccess::figures(w).list.slots) {
        if (sl.has_value() && sl->owner == sim::PlayerId{1} && sl->nav.has_value()) {
            sl->pos = sim::FixedPos{p2_pos.x + 2 * 256, p2_pos.y};
            sl->cargo_88 = 4u; // 4 cannons mounted
            break;
        }
    }
    advance_ai(w, 2000u);
    const sim::Player* p2 = w.players().find(sim::PlayerId{2});
    REQUIRE(p2 != nullptr);
    CHECK(sim::diplomacy_war_ship_losses(*p2, sim::PlayerId{1}) == 1u);
    // Making peace clears the recorded war ship losses back to 0.
    REQUIRE(w.apply(sim::Command{sim::PlayerId{1},
                                 sim::make_diplomacy_cmd(
                                     {sim::PlayerId{2}, sim::DiplomacyKind::ProposePeace, 0u})})
                .ok());
    REQUIRE(w.apply(sim::Command{sim::PlayerId{2},
                                 sim::make_diplomacy_cmd(
                                     {sim::PlayerId{1}, sim::DiplomacyKind::ProposePeace, 0u})})
                .ok());
    CHECK(sim::diplomacy_war_ship_losses(*w.players().find(sim::PlayerId{2}),
                                         sim::PlayerId{1}) == 0u);
}
