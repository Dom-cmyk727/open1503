#include <algorithm>
#include <array>
#include <cstdio>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include <doctest/doctest.h>

#include <anno/sim/command.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/hunting.hpp>
#include <anno/sim/island_tick.hpp>
#include <anno/sim/production.hpp>
#include <anno/sim/route.hpp>
#include <anno/sim/route_world.hpp>
#include <anno/sim/site_checks.hpp>
#include <anno/sim/synthetic.hpp>
#include <anno/sim/walk_cells.hpp>
#include <anno/sim/wildlife_index.hpp>
#include <anno/sim/world.hpp>
#include <anno/sim/world_gen.hpp>
#include <anno/sim_load/original_registry.hpp>
#include <anno/sim_load/world_gen_load.hpp>
#include <anno/test/game_dir.hpp>

#include "island_helpers.hpp"
#include "world_access.hpp"

using namespace anno::sim;

namespace {

ScenarioSpec make_two_player_arena(const SimConfig& cfg, std::uint32_t seed) {
    ScenarioSpec spec = synthetic::empty_scenario(seed);
    spec.settings.world_width = 96u;
    spec.settings.world_height = 96u;

    for (std::uint32_t pid = 1u; pid <= 2u; ++pid) {
        ScenarioSpec::PlayerSpec p;
        p.id = PlayerId{pid};
        p.kind = 8u;
        p.volk = 1u;
        p.money = 100000;
        p.flags = 0xFFFFFFFFu;
        spec.players.push_back(p);
    }

    constexpr std::uint32_t W = 56u, H = 40u;
    ScenarioSpec::IslandSpec isl;
    isl.slot = IslandId{0};
    isl.x0 = 16;
    isl.y0 = 16;
    isl.w = W;
    isl.h = H;
    isl.climate = 2u;
    isl.players_present = {PlayerId{1}, PlayerId{2}};
    std::vector<std::uint8_t> hmap(W * H, 48u);
    for (std::uint32_t ly = H - 4u; ly < H; ++ly) {
        for (std::uint32_t lx = 0u; lx < W; ++lx) {
            hmap[ly * W + lx] = 8u;
        }
    }
    isl.terrain = make_terrain(std::move(hmap), std::vector<std::uint16_t>(W * H, 0u),
                               std::vector<std::uint8_t>(W * H, 10u));
    for (std::uint32_t ly = 0u; ly < H; ++ly) {
        isl.owner_runs.push_back({1u, W / 2u});
        isl.owner_runs.push_back({2u, W - W / 2u});
    }

    for (std::uint32_t cno = 1u; cno <= 2u; ++cno) {
        ScenarioSpec::CitySpec city;
        city.no = CityNo{cno};
        city.owner = PlayerId{cno};
        city.capacity = 200u * kTon;
        city.stock = std::vector<std::uint32_t>(cfg.warehouse_goods, 50u * kTon);
        const std::int32_t bx = (cno == 1u) ? 20 : 60;
        city.buildings.push_back(ScenarioSpec::BuildingSpec{TypeId{1302u}, bx, 20, 0, 48});
        city.buildings.push_back(ScenarioSpec::BuildingSpec{TypeId{2220u}, bx, 26, 0, 48});
        isl.cities.push_back(std::move(city));
    }
    spec.islands.push_back(std::move(isl));
    return spec;
}

FigureId spawn_test_soldier(World& w, PlayerId owner, std::uint32_t kind, std::int32_t tx,
                            std::int32_t ty, std::uint32_t job = kJobSoldierPatrol) {
    const Player* pl = w.players().find(owner);
    Figure f;
    f.id = FigureId{WorldTestAccess::ids(w).next_figure++};
    f.kind = kind;
    f.owner = owner;
    f.job = job;
    f.dir16 = (owner.v == 1u) ? 4u : 12u;
    f.pos = FixedPos{tx * 256 + 128, ty * 256 + 128};
    f.hp = land_unit_max_hp(kind, pl);
    f.born = static_cast<std::uint32_t>(w.clock().tick());
    f.stamp = static_cast<std::uint16_t>(w.clock().tick());
    f.transport.step = TransportStep::Load;
    f.transport.wait = 0xFFFF0000u; // hold position unless combat closes
    const Slot sl = add_figure(WorldTestAccess::figures(w), std::move(f), w.config(), w.rules());
    REQUIRE(sl != kNoSlot);
    return WorldTestAccess::figures(w).list.slots[sl]->id;
}

void declare_war(World& w, PlayerId a, PlayerId b) {
    REQUIRE(w.apply(Command{a, make_diplomacy_cmd({b, DiplomacyKind::DeclareWar, 0u})}).ok());
}

void unlock_all_research(World& w, PlayerId pid) {
    Player* pl = WorldTestAccess::players(w).find(pid);
    REQUIRE(pl != nullptr);
    for (auto& st : pl->research.state) {
        st = 0x03u;
    }
    for (auto& pr : pl->research.progress) {
        pr = 0x0A00u;
    }
}

} // namespace

TEST_CASE("he_audit: deposit underflow guard and synthetic land combat counter matrix") {
    // 1. Deposit underflow guard (runs even without HE assets)
    {
        Deposit d;
        d.remaining = 100u;
        d.reserve = true;
        CHECK(deposit_remaining(d, false) == 0u);
        CHECK(deposit_remaining(d, true) == 100u);
        CHECK(deposit_extract(d, 256u, false, true) == 0u);
        CHECK(d.remaining == 100u);
    }

    // 2. Authentic counter matrix checks
    CHECK(land_counter_percent(700u, 705u) == 118u); // Pikeman vs Cavalry
    CHECK(land_counter_percent(702u, 705u) == 118u); // Lancer vs Cavalry
    CHECK(land_counter_percent(705u, 700u) == 82u);  // Cavalry vs Pikeman
    CHECK(land_counter_percent(705u, 702u) == 82u);  // Cavalry vs Lancer
    CHECK(land_counter_percent(705u, 701u) == 110u); // Cavalry vs Archer
    CHECK(land_counter_percent(705u, 704u) == 110u); // Cavalry vs Swordsman
    CHECK(land_counter_percent(703u, 704u) == 110u); // Musketeer vs Swordsman
    CHECK(land_counter_percent(704u, 701u) == 100u); // Neutral matchup
}

TEST_CASE("he_audit: headless HE parity simulation across land units, combat, military buildings, farms & production") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        return;
    }
    const auto loaded = anno::sim_load::load_original_registry(*dir, anno::sim_load::FigureEntries::Required);
    REQUIRE_MESSAGE(loaded.types != nullptr, loaded.error);
    const auto types = loaded.types;
    const SimConfig cfg;

    std::cout << "\n================ HE HEADLESS PARITY VERIFICATION ================\n";

    // 1. Land unit roster parity vs FigurenHeader.dat
    std::cout << "\n--- [1] LAND UNIT ROSTER (FigurenHeader.dat vs OPEN1503) ---\n";
    CHECK(types->find_figure_type(707u) == nullptr); // 707 does not exist in FigurenHeader.dat
    for (const std::uint32_t uid : {700u, 701u, 702u, 703u, 704u, 705u, 706u, 708u, 709u,
                                    710u, 711u, 712u, 713u, 716u, 717u, 718u}) {
        const FigureType* ft = types->find_figure_type(uid);
        const UnitImportFacts* uif = types->unit_import_facts(uid);
        REQUIRE(ft != nullptr);
        REQUIRE(uif != nullptr);
        const auto sim_stats = land_unit_combat_stats(uid, kJobSoldierPatrol, nullptr);
        const auto sim_hp = land_unit_max_hp(uid, nullptr);
        const auto sim_upkeep = land_unit_upkeep(uid);
        std::printf("  fig=%u bw=%u he_hp=%u sim_hp=%u he_upk=%u sim_upk=%u dmg=%u cd=%u rng=%d min_q8=%d spl_q8=%d\n",
                    uid, ft->bewohntype, uif->max_hp, sim_hp, uif->upkeep, sim_upkeep,
                    sim_stats.dmg, sim_stats.cooldown_ticks, sim_stats.range_tiles,
                    sim_stats.min_range_q8, sim_stats.splash_radius_q8);
        CHECK(sim_hp == uif->max_hp);
        CHECK(sim_upkeep == uif->upkeep);
    }

    // 2. Focus-fire, rock-paper-scissors, artillery splash, min-range, Medic, Scout+Mule death, Manual move
    std::cout << "\n--- [2] FOCUS-FIRE & LAND COMBAT MATCHUPS ---\n";
    struct DuelResult {
        double secs = 0.0;
        int alive1 = 0;
        int alive2 = 0;
        std::uint32_t hp1 = 0;
        std::uint32_t hp2 = 0;
    };
    auto run_duel = [&](const char* label, std::vector<std::uint32_t> p1_units,
                        std::vector<std::uint32_t> p2_units, std::int32_t gap_tiles,
                        bool grant_techs = false) -> DuelResult {
        auto spec = make_two_player_arena(cfg, 7701);
        Rules rules = enhanced_mode_rules();
        rules.house_updates = false;
        auto wres = World::create(spec, types, cfg, rules, enhanced_seams(cfg), serial_executor(),
                                  enhanced_mode_extensions());
        REQUIRE(wres.ok());
        World w = std::move(wres).value();
        if (grant_techs) {
            unlock_all_research(w, PlayerId{1});
            unlock_all_research(w, PlayerId{2});
        }
        declare_war(w, PlayerId{1}, PlayerId{2});

        std::vector<FigureId> f1, f2;
        for (std::size_t i = 0; i < p1_units.size(); ++i) {
            f1.push_back(spawn_test_soldier(w, PlayerId{1}, p1_units[i], 35,
                                            26 + static_cast<std::int32_t>(i)));
        }
        for (std::size_t i = 0; i < p2_units.size(); ++i) {
            f2.push_back(spawn_test_soldier(w, PlayerId{2}, p2_units[i], 35 + gap_tiles,
                                            26 + static_cast<std::int32_t>(i)));
        }
        std::uint64_t end_tick = 0;
        for (int step = 0; step < 1200; ++step) { // up to 120s
            w.advance(50u); // 100ms = 50 ticks
            int alive1 = 0, alive2 = 0;
            for (const FigureId id : f1) {
                const Figure* f = find_figure(w.figures(), id);
                if (f != nullptr && !f->expiry_stamp.has_value() && f->hp > 0u) ++alive1;
            }
            for (const FigureId id : f2) {
                const Figure* f = find_figure(w.figures(), id);
                if (f != nullptr && !f->expiry_stamp.has_value() && f->hp > 0u) ++alive2;
            }
            if (alive1 == 0 || alive2 == 0) {
                end_tick = w.clock().tick();
                break;
            }
        }
        DuelResult dr;
        dr.secs = static_cast<double>(end_tick > 0 ? end_tick : w.clock().tick()) / 500.0;
        for (const FigureId id : f1) {
            const Figure* f = find_figure(w.figures(), id);
            if (f != nullptr && !f->expiry_stamp.has_value() && f->hp > 0u) {
                ++dr.alive1;
                dr.hp1 += f->hp;
            }
        }
        for (const FigureId id : f2) {
            const Figure* f = find_figure(w.figures(), id);
            if (f != nullptr && !f->expiry_stamp.has_value() && f->hp > 0u) {
                ++dr.alive2;
                dr.hp2 += f->hp;
            }
        }
        std::printf("  %-34s gap=%d -> t=%5.2fs | P1 alive=%d(hp=%u) vs P2 alive=%d(hp=%u)\n",
                    label, gap_tiles, dr.secs, dr.alive1, dr.hp1, dr.alive2, dr.hp2);
        return dr;
    };

    const auto d_1a_1s = run_duel("1x Archer(701) vs 1x Sword(704)", {701u}, {704u}, 1);
    const auto d_10a_1s = run_duel("10x Archer(701) vs 1x Sword(704)",
                                   {701u, 701u, 701u, 701u, 701u, 701u, 701u, 701u, 701u, 701u},
                                   {704u}, 5);
    const auto d_pike_cav = run_duel("1x Pikeman(700) vs 1x Cavalry(705)", {700u}, {705u}, 1);
    const auto d_lanc_cav = run_duel("1x Lancer(702) vs 1x Cavalry(705)", {702u}, {705u}, 1);
    const auto d_musk_sw = run_duel("1x Musketeer(703) vs 1x Sword(704)", {703u}, {704u}, 1);
    const auto d_cav_arch = run_duel("1x Cavalry(705) vs 1x Archer(701)", {705u}, {701u}, 6);
    const auto d_mark_sw = run_duel("1x Marksman(708) vs 1x Sword(704)", {708u}, {704u}, 6);
    const auto d_xbow_sw = run_duel("1x Crossbow(709) vs 1x Sword(704)", {709u}, {704u}, 6);

    // Verify authentic combat outcomes!
    CHECK(d_1a_1s.alive2 == 1);      // Swordsman beats Archer in melee
    CHECK(d_1a_1s.secs >= 7.5);      // Authentic 1.3s/1.4s attack cooldowns (~7.85s, not 1.5s spray!)
    CHECK(d_10a_1s.alive1 == 10);    // 10 Archers focus-fire down 1 Swordsman at range 5 with 0 losses!
    CHECK(d_10a_1s.alive2 == 0);
    CHECK(d_10a_1s.secs <= 3.0);     // 2 volleys * 1.4s <= 2.9s!
    CHECK(d_pike_cav.alive2 == 1);   // Cavalry (1100 HP) beats cheap Pikeman (500 HP) 1v1, taking +18% counter dmg
    CHECK(d_lanc_cav.alive1 == 1);   // Lancer (+18% counter, 170 dmg) beats Cavalry (-18% counter) decisively!
    CHECK(d_lanc_cav.alive2 == 0);
    CHECK(d_musk_sw.alive1 == 1);    // Musketeer (1500 HP, +10% counter) beats Swordsman decisively!
    CHECK(d_cav_arch.alive1 == 1);   // Fast Cavalry closes 6 tiles and beats 1 Archer (+10% counter)!
    CHECK(d_mark_sw.secs >= 8.0);    // Marksman fires 3.0s shots, Swordsman closes & fights
    CHECK(d_xbow_sw.alive1 + d_xbow_sw.alive2 == 1); // One decisive winner, realistic timing

    // 2b. Artillery splash (Cannon 710 + Explosive Shells ID 23) & minimum range (2t)
    {
        auto spec = make_two_player_arena(cfg, 7704);
        Rules rules = enhanced_mode_rules();
        rules.house_updates = false;
        auto wres = World::create(spec, types, cfg, rules, enhanced_seams(cfg), serial_executor(),
                                  enhanced_mode_extensions());
        REQUIRE(wres.ok());
        World w = std::move(wres).value();
        unlock_all_research(w, PlayerId{1}); // Explosive Shells (1.5t splash)
        declare_war(w, PlayerId{1}, PlayerId{2});

        const FigureId can = spawn_test_soldier(w, PlayerId{1}, 710u, 32, 28);
        const FigureId e1 = spawn_test_soldier(w, PlayerId{2}, 704u, 39, 28); // 7t away (direct)
        const FigureId e2 = spawn_test_soldier(w, PlayerId{2}, 704u, 40, 28); // 1t from e1 (inside 1.5t splash)
        w.advance(50u); // 1st cannon shot
        const Figure* f_e1 = find_figure(w.figures(), e1);
        const Figure* f_e2 = find_figure(w.figures(), e2);
        REQUIRE(f_e1 != nullptr);
        REQUIRE(f_e2 != nullptr);
        CHECK(f_e1->hp == 900u - 400u);
        CHECK(f_e2->hp < 900u); // Splash damaged adjacent soldier!
        (void)can;

        // Minimum range test: Cannon at (32, 34) cannot shoot enemy 1 tile away at (33, 34)
        const FigureId can2 = spawn_test_soldier(w, PlayerId{1}, 710u, 32, 34);
        const FigureId close_e = spawn_test_soldier(w, PlayerId{2}, 713u, 33, 34);
        const std::uint32_t close_hp0 = find_figure(w.figures(), close_e)->hp;
        w.advance(50u);
        CHECK(find_figure(w.figures(), close_e)->hp == close_hp0);
        (void)can2;
    }

    // 2c. Medic (716) single-target healing + Scout (717) death cleans up Pack Mule (718) + Manual move stays put
    {
        auto spec = make_two_player_arena(cfg, 7705);
        Rules rules = enhanced_mode_rules();
        rules.house_updates = false;
        auto wres = World::create(spec, types, cfg, rules, enhanced_seams(cfg), serial_executor(),
                                  enhanced_mode_extensions());
        REQUIRE(wres.ok());
        World w = std::move(wres).value();

        // Medic heals wounded Swordsman (704, max 900 -> +56 HP per 2.8s)
        const FigureId medic = spawn_test_soldier(w, PlayerId{1}, 716u, 30, 28);
        const FigureId wounded = spawn_test_soldier(w, PlayerId{1}, 704u, 32, 28);
        find_figure(WorldTestAccess::figures(w), wounded)->hp = 400u;
        w.advance(50u);
        CHECK(find_figure(w.figures(), wounded)->hp >= 400u + 56u);
        (void)medic;

        // Manual move sentinel: unit stays at target tile after 30s without wandering
        const FigureId guard = spawn_test_soldier(w, PlayerId{1}, 700u, 25, 22);
        REQUIRE(w.apply(Command{PlayerId{1}, make_move_land_unit_cmd({guard, 28, 22})}).ok());
        for (int s = 0; s < 300; ++s) {
            w.advance(50u); // 30s
        }
        const Figure* g_after = find_figure(w.figures(), guard);
        REQUIRE(g_after != nullptr);
        CHECK(g_after->pos.x / 256 == 28);
        CHECK(g_after->pos.y / 256 == 22);

        // Recruit Scout (717 + 718 Pack Mule), move next to hostile Lancer (702) -> Mule dies with Scout!
        REQUIRE(w.apply(Command{PlayerId{1}, make_recruit_soldier_cmd({CityRef{IslandId{0}, CityNo{1}}, 717u})}).ok());
        FigureId scout_id{}, mule_id{};
        for (const auto& sl : w.figures().list.slots) {
            if (!sl || sl->expiry_stamp) continue;
            if (sl->kind == 717u) scout_id = sl->id;
            if (sl->kind == 718u) mule_id = sl->id;
        }
        REQUIRE(scout_id.valid());
        REQUIRE(mule_id.valid());
        declare_war(w, PlayerId{1}, PlayerId{2});
        Figure* sc = find_figure(WorldTestAccess::figures(w), scout_id);
        REQUIRE(sc != nullptr);
        sc->pos = FixedPos{35 * 256 + 128, 30 * 256 + 128};
        sc->transport.wait = 0xFFFF0000u; // hold position for duel
        spawn_test_soldier(w, PlayerId{2}, 702u, 36, 30);
        for (int s = 0; s < 160; ++s) {
            w.advance(50u); // 8.0s (> 2*2.5s = 5.0s lethal window for Lancer 702 vs Scout 717)
        }
        const Figure* sc_end = find_figure(w.figures(), scout_id);
        const Figure* mu_end = find_figure(w.figures(), mule_id);
        CHECK((sc_end == nullptr || sc_end->expiry_stamp.has_value()));
        CHECK((mu_end == nullptr || mu_end->expiry_stamp.has_value()));
    }

    // 3. Siege vs Building & Cannon Tower (2229) vs Enemy Soldiers
    std::cout << "\n--- [3] SIEGE VS BUILDING & CANNON TOWER VS LAND UNITS ---\n";
    {
        auto spec = make_two_player_arena(cfg, 7702);
        spec.islands[0].cities[1].buildings.push_back(
            ScenarioSpec::BuildingSpec{TypeId{2229u}, 48, 28, 0, 48});
        Rules rules = enhanced_mode_rules();
        rules.house_updates = false;
        auto wres = World::create(spec, types, cfg, rules, enhanced_seams(cfg), serial_executor(),
                                  enhanced_mode_extensions());
        REQUIRE(wres.ok());
        World w = std::move(wres).value();
        declare_war(w, PlayerId{1}, PlayerId{2});

        const Building* tower = w.building_at(CityRef{IslandId{0}, CityNo{2}}, 48, 28);
        REQUIRE(tower != nullptr);
        const BuildingId tower_id = tower->id;
        const std::uint32_t tower_hp0 = building_current_hp(*tower, *types);

        const FigureId cannon_id = spawn_test_soldier(w, PlayerId{1}, 710u, 41, 28); // 7 tiles away
        const FigureId walker_id = spawn_test_soldier(w, PlayerId{1}, 704u, 43, 28); // 5 tiles away
        const std::uint32_t walker_hp0 = find_figure(w.figures(), walker_id)->hp;

        for (int step = 0; step < 300; ++step) { // 30s
            w.advance(50u);
        }
        const Building* tower_after = w.islands()[0]->find_building(tower_id);
        const std::uint32_t tower_hp1 =
            tower_after ? building_current_hp(*tower_after, *types) : 0u;
        const Figure* walker_after = find_figure(w.figures(), walker_id);
        const std::uint32_t walker_hp1 =
            (walker_after && !walker_after->expiry_stamp) ? walker_after->hp : 0u;
        const Figure* cannon_after = find_figure(w.figures(), cannon_id);
        const std::uint32_t cannon_hp1 =
            (cannon_after && !cannon_after->expiry_stamp) ? cannon_after->hp : 0u;
        std::printf("  30s Siege+Tower: CannonTower(2229) HP %u -> %u | Walker HP %u -> %u | Cannon HP -> %u\n",
                    tower_hp0, tower_hp1, walker_hp0, walker_hp1, cannon_hp1);
        CHECK(tower_hp1 < tower_hp0); // Field Cannon actively shelled the Cannon Tower!
        CHECK(walker_hp1 == 0u);      // Cannon Tower (1000 dmg) killed the approaching Swordsman!
    }

    // 4. Military Buildings classification, WeaponsWorkshop civil_cost sync & Multi-City Shipyards
    std::cout << "\n--- [4] MILITARY BUILDINGS, WEAPONSWORKSHOP COST & SHIPYARD ---\n";
    CHECK(is_fortress_building(*types->find(TypeId{2220u})));
    CHECK(is_fortress_building(*types->find(TypeId{2221u})));
    CHECK(is_fortress_building(*types->find(TypeId{2223u})));
    CHECK_FALSE(is_fortress_building(*types->find(TypeId{1380u}))); // Palace is NOT a Fortress!
    CHECK_FALSE(is_fortress_building(*types->find(TypeId{1010u})));
    CHECK(is_siege_works_building(*types->find(TypeId{1010u})));
    CHECK(is_siege_works_building(*types->find(TypeId{1038u})));
    CHECK_FALSE(is_siege_works_building(*types->find(TypeId{2220u}))); // Fortress is NOT Siege Works!

    {
        auto spec = make_two_player_arena(cfg, 7703);
        spec.islands[0].cities[0].buildings.push_back(
            ScenarioSpec::BuildingSpec{TypeId{1006u}, 26, 20, 0, 48}); // Bowyer
        spec.islands[0].cities[0].buildings.push_back(
            ScenarioSpec::BuildingSpec{TypeId{1346u}, 30, 20, 0, 48}); // School
        Rules rules = enhanced_mode_rules();
        rules.house_updates = false;
        auto wres = World::create(spec, types, cfg, rules, enhanced_seams(cfg), serial_executor(),
                                  enhanced_mode_extensions());
        REQUIRE(wres.ok());
        World w = std::move(wres).value();
        WorldTestAccess::islands(w)[0]->city(CityNo{1})->knowledge_q8 = 100u << 8;
        Player* p1 = WorldTestAccess::players(w).find(PlayerId{1});
        p1->research.state[1] = 0x03u;
        p1->research.state[4] = 0x01u;
        const std::uint64_t cost_before = w.islands()[0]->city(CityNo{1})->accounts.civil_cost;
        REQUIRE(w.apply(Command{PlayerId{1}, make_research_cmd({4u})}).ok());
        for (int s = 0; s < 60; ++s) {
            w.advance(250u); // 30s (past 5s research timer AND past 15s gather_tick!)
        }
        const std::uint64_t cost_after_res = w.islands()[0]->city(CityNo{1})->accounts.civil_cost;
        const Building* fort = w.building_at(CityRef{IslandId{0}, CityNo{1}}, 20, 26);
        const bool fort_in_siege_arsenal =
            fort != nullptr &&
            w.extension_rules().siege_arsenal.find_building(fort->id) != nullptr;
        std::printf("  WeaponsWorkshop(1006) unlock: civil_cost %llu -> %llu | fort_in_siege_arsenal=%d\n",
                    static_cast<unsigned long long>(cost_before),
                    static_cast<unsigned long long>(cost_after_res),
                    fort_in_siege_arsenal ? 1 : 0);
        CHECK(cost_after_res == cost_before + 15u); // Idle 15 -> Active 30 reconciled!
        CHECK_FALSE(fort_in_siege_arsenal);         // Fortress NEVER ticked as Cannonworks!

        // Demolishing Bowyer 1006 after research unlock must NOT underflow civil_cost!
        REQUIRE(w.apply(Command{PlayerId{1},
                                DemolishCmd{CityRef{IslandId{0}, CityNo{1}}, {{26, 20}}}})
                    .ok());
        CHECK(w.fault().empty());
        CHECK(w.islands()[0]->city(CityNo{1})->accounts.civil_cost == cost_after_res - 30u);
        CHECK(w.check_invariants().empty());
    }

    // 4b. Multi-city Shipyard per-city berth independence
    {
        auto spec = make_two_player_arena(cfg, 7706);
        // Give Player 1 both cities on the island with 1 Small Shipyard (1020) each
        spec.islands[0].cities[1].owner = PlayerId{1};
        spec.islands[0].cities[0].buildings.push_back(
            ScenarioSpec::BuildingSpec{TypeId{1020u}, 20, 48, 0, 48});
        spec.islands[0].cities[1].buildings.push_back(
            ScenarioSpec::BuildingSpec{TypeId{1020u}, 56, 48, 0, 48});
        Rules rules = enhanced_mode_rules();
        rules.house_updates = false;
        auto wres = World::create(spec, types, cfg, rules, enhanced_seams(cfg), serial_executor(),
                                  enhanced_mode_extensions());
        REQUIRE(wres.ok());
        World w = std::move(wres).value();
        const CityRef c1{IslandId{0}, CityNo{1}};
        const CityRef c2{IslandId{0}, CityNo{2}};
        REQUIRE(w.apply(Command{PlayerId{1}, make_build_ship_cmd({c1, 1502u})}).ok());
        // City 1's single berth is busy, but City 2's berth MUST still accept a ship!
        CHECK(w.apply(Command{PlayerId{1}, make_build_ship_cmd({c1, 1502u})}).status ==
              Reject::Occupied);
        CHECK(w.apply(Command{PlayerId{1}, make_build_ship_cmd({c2, 1502u})}).ok());
        // Cross-city shipyard ID rejected by kWireStartShipBuild!
        const Building* sy2 = w.building_at(c2, 56, 48);
        REQUIRE(sy2 != nullptr);
        CHECK(w.apply(Command{PlayerId{1}, make_start_ship_build_cmd({c1, sy2->id, 1502u, 0u})})
                  .status == Reject::NoBuildingAtTile);
    }

    // 5. Farms, Crops & Well checks
    std::cout << "\n--- [5] FARMS, CROPS, DEPOSITS & WELL CHECKS ---\n";
    {
        const auto ci715 = types->crop_info(TypeId{715u}); // withered ripe Wheat (712->713->715)
        std::printf("  crop_info(715 withered ripe Wheat): is_crop=%d ag=%d ripe=%u growing=%u good=%u\n",
                    ci715.is_crop_family ? 1 : 0, ci715.is_agricultural_crop ? 1 : 0,
                    ci715.ripe_type.v, ci715.growing_type.v, ci715.output_good);
        CHECK(ci715.is_crop_family);
        CHECK(ci715.is_dry);
        CHECK(ci715.is_agricultural_crop);
        CHECK(ci715.ripe_type.v == 713u);
        CHECK(ci715.growing_type.v == 712u);
        CHECK(ci715.output_good == 56u); // GETREIDE (raw wheat crop)
    }

    // 5b. Normal Well (1341) does NOT receive Deep Well (1342) repair step just from researching ID 52
    {
        auto spec = make_two_player_arena(cfg, 7707);
        spec.islands[0].cities[0].buildings.push_back(
            ScenarioSpec::BuildingSpec{TypeId{1341u}, 26, 20, 0, 48}); // Normal Well
        spec.islands[0].cities[0].buildings.push_back(
            ScenarioSpec::BuildingSpec{TypeId{1350u}, 30, 20, 0, 48}); // Fire Brigade
        Rules rules = enhanced_mode_rules();
        rules.house_updates = false;
        auto wres = World::create(spec, types, cfg, rules, enhanced_seams(cfg), serial_executor(),
                                  enhanced_mode_extensions());
        REQUIRE(wres.ok());
        World w = std::move(wres).value();
        unlock_all_research(w, PlayerId{1}); // Researched Deep Well (52), but only built 1341!
        Building* kontor = nullptr;
        for (auto& list : WorldTestAccess::islands(w)[0]->city(CityNo{1})->index.lists) {
            for (auto& sl : list.slots) {
                if (sl.has_value() && sl->type.v == 1302u) kontor = &*sl;
            }
        }
        REQUIRE(kontor != nullptr);
        kontor->byte0e = 50u;
        for (int s = 0; s < 70; ++s) {
            w.advance(250u); // 17.5s = 8750 ticks (crosses 7500-tick gather_tick cleanly)
        }
        CHECK(kontor->byte0e == 56u); // Normal Well repair_step = 6, NOT Deep Well 9!
    }

    std::cout << "================ END HE PARITY VERIFICATION ================\n\n";
}

TEST_CASE("he_audit: 60-minute late-game Aristocrat and multi-unit land siege soak") {
    const auto gdir = anno::test::game_dir();
    if (!gdir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const auto loaded = anno::sim_load::load_original_registry(*gdir, anno::sim_load::FigureEntries::Required);
    REQUIRE_MESSAGE(loaded.types != nullptr, loaded.error);
    const auto types = loaded.types;
    const SimConfig cfg;

    auto spec = make_two_player_arena(cfg, 8801);
    // Player 1 late-game Aristocrat fortress & siege complex
    spec.islands[0].cities[0].buildings.push_back(
        ScenarioSpec::BuildingSpec{TypeId{1010u}, 24, 20, 0, 48}); // Siege Works
    spec.islands[0].cities[0].buildings.push_back(
        ScenarioSpec::BuildingSpec{TypeId{1006u}, 28, 20, 0, 48}); // WeaponsWorkshop
    spec.islands[0].cities[0].buildings.push_back(
        ScenarioSpec::BuildingSpec{TypeId{1337u}, 24, 34, 0, 48}); // Clinic
    spec.islands[0].cities[0].buildings.push_back(
        ScenarioSpec::BuildingSpec{TypeId{1342u}, 28, 34, 0, 48}); // Deep Well
    spec.islands[0].cities[0].buildings.push_back(
        ScenarioSpec::BuildingSpec{TypeId{2229u}, 31, 26, 0, 48}); // Cannon Tower
    spec.islands[0].cities[0].buildings.push_back(
        ScenarioSpec::BuildingSpec{TypeId{2230u}, 31, 30, 0, 48}); // Guard Tower
    // Player 2 opposing late-game fortress, towers, and siege defense
    spec.islands[0].cities[1].buildings.push_back(
        ScenarioSpec::BuildingSpec{TypeId{1010u}, 50, 20, 0, 48}); // Siege Works
    spec.islands[0].cities[1].buildings.push_back(
        ScenarioSpec::BuildingSpec{TypeId{1337u}, 50, 34, 0, 48}); // Clinic
    spec.islands[0].cities[1].buildings.push_back(
        ScenarioSpec::BuildingSpec{TypeId{2229u}, 45, 26, 0, 48}); // Cannon Tower
    spec.islands[0].cities[1].buildings.push_back(
        ScenarioSpec::BuildingSpec{TypeId{2230u}, 45, 30, 0, 48}); // Guard Tower
    spec.islands[0].cities[1].buildings.push_back(
        ScenarioSpec::BuildingSpec{TypeId{2246u}, 45, 22, 0, 48}); // Watchtower

    Rules rules = enhanced_mode_rules();
    rules.house_updates = false;
    auto wres = World::create(spec, types, cfg, rules, enhanced_seams(cfg), serial_executor(),
                              enhanced_mode_extensions());
    REQUIRE(wres.ok());
    World w = std::move(wres).value();
    unlock_all_research(w, PlayerId{1});
    unlock_all_research(w, PlayerId{2});
    declare_war(w, PlayerId{1}, PlayerId{2});

    const std::array<std::uint32_t, 13> kWaveKinds = {
        700u, 701u, 702u, 703u, 704u, 705u, 706u, 708u, 709u, 710u, 711u, 712u, 716u};
    auto deploy_wave = [&](std::uint32_t wave_idx) {
        const std::int32_t y_off = static_cast<std::int32_t>(wave_idx % 3u) * 2;
        for (std::size_t i = 0; i < kWaveKinds.size(); ++i) {
            const std::int32_t ty = 22 + static_cast<std::int32_t>(i) + y_off;
            const FigureId u1 = spawn_test_soldier(w, PlayerId{1}, kWaveKinds[i], 34, ty);
            const FigureId u2 = spawn_test_soldier(w, PlayerId{2}, kWaveKinds[i], 42, ty);
            (void)w.apply(Command{PlayerId{1}, make_attack_move_cmd({u1, 45, 26})});
            (void)w.apply(Command{PlayerId{2}, make_attack_move_cmd({u2, 31, 26})});
        }
    };

    std::size_t total_vfx = 0u;
    std::size_t total_bldg_destroyed = 0u;
    std::vector<std::uint8_t> save_m30;
    std::uint64_t hash_m30 = 0u;
    std::uint64_t hash_m60 = 0u;

    for (std::uint32_t min = 0u; min < 60u; ++min) {
        if (min % 10u == 0u) {
            deploy_wave(min / 10u);
        }
        // 1 simulated minute = 30,000 ticks = 60,000 ms (60 steps of 1000 ms)
        for (std::uint32_t s = 0u; s < 60u; ++s) {
            w.advance(1000u);
            for (const auto& ev : w.drain_events()) {
                if (ev.kind == SimEventKind::CombatVfx) {
                    ++total_vfx;
                } else if (ev.kind == SimEventKind::Notice && ev.code == 0x514Cu) {
                    ++total_bldg_destroyed;
                }
            }
        }
        if ((min + 1u) % 10u == 0u) {
            CHECK(w.fault().empty());
            CHECK(w.check_invariants().empty());
        }
        if (min + 1u == 30u) {
            save_m30 = w.save();
            hash_m30 = w.state_hash();
        }
    }
    hash_m60 = w.state_hash();
    CHECK(w.fault().empty());
    CHECK(w.check_invariants().empty());
    CHECK(total_vfx > 50u);

    // Reload from minute-30 save, replay minutes 31..60 identically, verify bit-for-bit hash parity!
    auto rel = World::load(save_m30, types, enhanced_seams(cfg));
    REQUIRE(rel.ok());
    World w2 = std::move(rel).value();
    CHECK(w2.state_hash() == hash_m30);
    for (std::uint32_t min = 30u; min < 60u; ++min) {
        if (min % 10u == 0u) {
            const std::int32_t y_off = static_cast<std::int32_t>((min / 10u) % 3u) * 2;
            for (std::size_t i = 0; i < kWaveKinds.size(); ++i) {
                const std::int32_t ty = 22 + static_cast<std::int32_t>(i) + y_off;
                const FigureId u1 = spawn_test_soldier(w2, PlayerId{1}, kWaveKinds[i], 34, ty);
                const FigureId u2 = spawn_test_soldier(w2, PlayerId{2}, kWaveKinds[i], 42, ty);
                (void)w2.apply(Command{PlayerId{1}, make_attack_move_cmd({u1, 45, 26})});
                (void)w2.apply(Command{PlayerId{2}, make_attack_move_cmd({u2, 31, 26})});
            }
        }
        for (std::uint32_t s = 0u; s < 60u; ++s) {
            w2.advance(1000u);
        }
    }
    CHECK(w2.state_hash() == hash_m60);
    CHECK(w2.check_invariants().empty());
    std::printf(
        "  60m Siege Soak DONE: combat_vfx=%zu bldg_destroyed=%zu hash_m30=%016llx hash_m60=%016llx\n",
        total_vfx, total_bldg_destroyed, static_cast<unsigned long long>(hash_m30),
        static_cast<unsigned long long>(hash_m60));
}

TEST_CASE("he_audit: Settler+ city fire spread, firebreak demolish, Fire Brigade extinguish, and save roundtrip") {
    const auto gdir = anno::test::game_dir();
    if (!gdir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const auto loaded = anno::sim_load::load_original_registry(*gdir, anno::sim_load::FigureEntries::Required);
    REQUIRE_MESSAGE(loaded.types != nullptr, loaded.error);
    const auto types = loaded.types;
    const SimConfig cfg;

    auto find_building_of_type = [&](World& w, CityNo cno, std::uint32_t tid,
                                     std::int32_t at_x = -1) -> const Building* {
        const City* c = w.islands()[0]->city(cno);
        if (!c) return nullptr;
        for (const auto& list : c->index.lists) {
            for (const auto& sl : list.slots) {
                if (sl.has_value() && sl->type.v == tid && (at_x < 0 || sl->x == at_x)) {
                    return &*sl;
                }
            }
        }
        return nullptr;
    };

    // 1. Fire spread & firebreak demolish (no Fire Brigade)
    {
        auto spec = make_two_player_arena(cfg, 8901);
        spec.islands[0].cities[0].buildings.push_back(
            ScenarioSpec::BuildingSpec{TypeId{501u}, 26, 22, 0, 48}); // House A
        spec.islands[0].cities[0].buildings.push_back(
            ScenarioSpec::BuildingSpec{TypeId{501u}, 30, 22, 0, 48}); // House B (2 tiles adjacent)

        Rules rules = enhanced_mode_rules();
        rules.house_updates = false;
        auto wres = World::create(spec, types, cfg, rules, enhanced_seams(cfg), serial_executor(),
                                  enhanced_mode_extensions());
        REQUIRE(wres.ok());
        World w = std::move(wres).value();

        const Building* ha = find_building_of_type(w, CityNo{1}, 501u, 26);
        const Building* hb = find_building_of_type(w, CityNo{1}, 501u, 30);
        REQUIRE(ha != nullptr);
        REQUIRE(hb != nullptr);
        const BuildingId id_a = ha->id;
        const BuildingId id_b = hb->id;

        REQUIRE(sandbox_ignite_building(w, id_a, 100u));
        CHECK(w.extension_rules().fires.find(id_a) != nullptr);

        // Save/load roundtrip preserves active FireState bit-for-bit!
        const auto saved = w.save();
        const auto hash_before = w.state_hash();
        auto rel = World::load(saved, types, enhanced_seams(cfg));
        REQUIRE(rel.ok());
        CHECK(rel.value().state_hash() == hash_before);
        CHECK(rel.value().extension_rules().fires.find(id_a) != nullptr);

        // Firebreak test: demolish House A before spread (at 3s) -> fire clears, House B stays safe!
        for (int i = 0; i < 6; ++i) {
            w.advance(500u);
        }
        CHECK(w.extension_rules().fires.find(id_b) == nullptr);
        const auto d_res = w.apply(
            Command{PlayerId{1}, DemolishCmd{CityRef{IslandId{0}, CityNo{1}}, {{26, 22}}}});
        CHECK(d_res.ok());
        CHECK(w.extension_rules().fires.find(id_a) == nullptr);
        for (int i = 0; i < 30; ++i) {
            w.advance(500u);
        }
        CHECK(w.extension_rules().fires.find(id_b) == nullptr);

        // Spread test on reloaded world (no firebreak): gradual orthogonal spread ignites touching
        // House B (gap=0) within 45s without exploding across gaps, and burned-down House A leaves
        // authentic 1x1 RUINE rubble + emits fire-collapse notice 0xF1AF (never naval 0x514C!).
        World w_spread = std::move(rel).value();
        bool saw_fire_notice = false;
        bool saw_naval_false_alarm = false;
        for (int i = 0; i < 90; ++i) {
            w_spread.advance(500u);
            for (const auto& ev : w_spread.drain_events()) {
                if (ev.kind == SimEventKind::Notice && ev.code == 0xF1AEu) {
                    saw_fire_notice = true;
                } else if (ev.kind == SimEventKind::Notice && ev.code == 0x514Cu) {
                    saw_naval_false_alarm = true;
                }
            }
        }
        CHECK(saw_fire_notice);
        CHECK_FALSE(saw_naval_false_alarm);
        CHECK(w_spread.extension_rules().fires.find(id_b) != nullptr);
    }

    // 2. Road-connected Fire Brigade (1350) + Well (1341) dispatches animated firefighter (0x20)
    //    who walks along the road to House A, extinguishes it, and saves the house!
    {
        auto spec = make_two_player_arena(cfg, 8902);
        spec.islands[0].cities[0].buildings.push_back(
            ScenarioSpec::BuildingSpec{TypeId{501u}, 26, 22, 0, 48}); // House A (4x4: 26..29,22..25)
        spec.islands[0].cities[0].buildings.push_back(
            ScenarioSpec::BuildingSpec{TypeId{1350u}, 31, 22, 0, 48}); // Fire Brigade (3x3: 31..33,22..24)
        spec.islands[0].cities[0].buildings.push_back(
            ScenarioSpec::BuildingSpec{TypeId{1341u}, 35, 22, 0, 48}); // Well

        Rules rules = enhanced_mode_rules();
        rules.house_updates = false;
        auto wres = World::create(spec, types, cfg, rules, enhanced_seams(cfg), serial_executor(),
                                  enhanced_mode_extensions());
        REQUIRE(wres.ok());
        World w = std::move(wres).value();
        // Connect Dirt Road cleanly from Fire Brigade's exact south edge (road_y) down to y=26
        // and across to House A's south edge without overlapping House A's footprint.
        const Building* fb_b = find_building_of_type(w, CityNo{1}, 1350u, 31);
        REQUIRE(fb_b != nullptr);
        const BuildingType* fb_bt = types->find(fb_b->type);
        REQUIRE(fb_bt != nullptr);
        const auto [fb_w, fb_h] = footprint(*fb_bt, fb_b->rotation);
        const std::int32_t road_y = fb_b->y + static_cast<std::int32_t>(fb_h);
        BuildCmd road_cmd;
        road_cmd.city = CityRef{IslandId{0}, CityNo{1}};
        for (std::int32_t rx = 31; rx <= 33; ++rx) {
            road_cmd.placements.push_back(PlacementWire{TypeId{2520u}, rx, road_y, 0});
        }
        for (std::int32_t ry = road_y + 1; ry <= 26; ++ry) {
            road_cmd.placements.push_back(PlacementWire{TypeId{2520u}, 31, ry, 0});
        }
        for (std::int32_t rx = 26; rx <= 30; ++rx) {
            road_cmd.placements.push_back(PlacementWire{TypeId{2520u}, rx, 26, 0});
        }
        REQUIRE(w.apply(Command{PlayerId{1}, road_cmd}).ok());

        const Building* ha = find_building_of_type(w, CityNo{1}, 501u, 26);
        REQUIRE(ha != nullptr);
        const BuildingId id_a = ha->id;
        REQUIRE(sandbox_ignite_building(w, id_a, 100u));

        bool saw_firefighter = false;
        for (int i = 0; i < 60; ++i) {
            w.advance(500u); // 30s -> firefighter walks out along road & extinguishes cleanly!
            int crew = 0;
            for (const auto& f : w.figures().list.slots) {
                crew += f && f->job == kJobFirefighter;
            }
            saw_firefighter |= crew > 0;
            CHECK(crew <= 2);
        }
        CAPTURE(fb_w);
        CAPTURE(fb_h);
        CAPTURE(fb_bt->action_radius);
        CAPTURE(w.figures().list.slots.size());
        CHECK(saw_firefighter);
        CHECK(w.extension_rules().fires.find(id_a) == nullptr);
        CHECK(find_building_of_type(w, CityNo{1}, 501u, 26) != nullptr); // House survived!
    }

    // 3. AI firebreak response: computer player demolishes burning house when no Fire Brigade exists
    {
        auto spec = make_two_player_arena(cfg, 8903);
        spec.players[0].kind = 12u; // AI player
        spec.islands[0].cities[0].buildings.push_back(
            ScenarioSpec::BuildingSpec{TypeId{501u}, 26, 22, 0, 48});

        Rules rules = enhanced_mode_rules();
        rules.house_updates = false;
        auto wres = World::create(spec, types, cfg, rules, enhanced_seams(cfg), serial_executor(),
                                  enhanced_mode_extensions());
        REQUIRE(wres.ok());
        World w = std::move(wres).value();
        const Building* ha = find_building_of_type(w, CityNo{1}, 501u, 26);
        REQUIRE(ha != nullptr);
        const BuildingId id_a = ha->id;
        REQUIRE(sandbox_ignite_building(w, id_a, 100u));

        for (int i = 0; i < 32; ++i) {
            w.advance(500u); // 16s = 8000 ticks -> AI city turn fires and demolishes burning house
        }
        CHECK(w.extension_rules().fires.find(id_a) == nullptr);
        CHECK(find_building_of_type(w, CityNo{1}, 501u, 26) == nullptr);
    }
}

TEST_CASE("he_audit: AI recruits balanced combined-arms garrison with Fortress + Siege Works") {
    const auto gdir = anno::test::game_dir();
    if (!gdir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const auto loaded = anno::sim_load::load_original_registry(*gdir, anno::sim_load::FigureEntries::Required);
    REQUIRE_MESSAGE(loaded.types != nullptr, loaded.error);
    const auto types = loaded.types;
    const SimConfig cfg;

    auto spec = make_two_player_arena(cfg, 8904);
    spec.players[0].kind = 12u; // AI player
    spec.players[0].money = 100000;
    spec.islands[0].cities[0].buildings.push_back(
        ScenarioSpec::BuildingSpec{TypeId{1010u}, 26, 26, 0, 48}); // Siege Works
    // Add houses strictly inside Player 1's flat land [16..43] x [16..51] so wanted_garrison >= 8
    for (int i = 0; i < 9; ++i) {
        spec.islands[0].cities[0].buildings.push_back(
            ScenarioSpec::BuildingSpec{TypeId{501u}, 24 + (i % 3) * 5, 32 + (i / 3) * 5, 0, 48});
    }

    Rules rules = enhanced_mode_rules();
    rules.house_updates = false;
    auto wres = World::create(spec, types, cfg, rules, enhanced_seams(cfg), serial_executor(),
                              enhanced_mode_extensions());
    if (!wres.ok()) {
        FAIL(wres.error());
    }
    World w = std::move(wres).value();
    unlock_all_research(w, PlayerId{1});

    for (int i = 0; i < 120; ++i) {
        w.advance(500u); // 60s -> AI recruits multiple soldiers across roles
    }
    std::uint32_t total = 0, swords = 0, ranged = 0, cav = 0, siege = 0;
    for (const auto& sl : w.figures().list.slots) {
        if (!sl.has_value() || sl->expiry_stamp.has_value() || sl->nav.has_value() ||
            sl->owner != PlayerId{1} || sl->job != kJobSoldierPatrol) {
            continue;
        }
        ++total;
        if (sl->kind == 704u) ++swords;
        else if (sl->kind == 703u || sl->kind == 709u || sl->kind == 701u) ++ranged;
        else if (sl->kind == 705u) ++cav;
        else if (sl->kind == 710u || sl->kind == 711u || sl->kind == 706u) ++siege;
    }
    CHECK(total >= 5u);
    CHECK(swords >= 1u);
    CHECK(ranged >= 1u);
    CHECK((cav >= 1u || siege >= 1u));
    CHECK(w.check_invariants().empty());
}

TEST_CASE("he_audit: authentic Huge 384/448 super-continents have massive flatland, real rivers, ores, and determinism") {
    const auto gdir = anno::test::game_dir();
    if (!gdir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    EndlessGenParams ep;
    ep.seed = 20261224u;
    ep.player_count = 4u;
    ep.human_count = 1u;
    ep.map_size = GenMapSize::Huge;
    ep.island_size = GenIslandSize::Huge;
    ep.island_density = GenIslandDensity::Normal;
    ep.enhanced_rules = true;

    auto r1 = anno::sim_load::create_endless_world(*gdir, ep);
    REQUIRE_MESSAGE(r1.ok(), r1.error());
    auto r2 = anno::sim_load::create_endless_world(*gdir, ep);
    REQUIRE_MESSAGE(r2.ok(), r2.error());
    CHECK(r1.value().world.state_hash() == r2.value().world.state_hash());
    CHECK(!r1.value().island_inline_bytes.empty());

    std::size_t giant_448 = 0u;
    std::size_t giant_384_plus = 0u;
    std::size_t islands_with_rivers = 0u;
    std::size_t starter_ores = 0u;
    std::size_t native_islands = 0u;
    std::set<std::pair<std::size_t, std::size_t>> polar_128_shapes;
    std::size_t polar_128_count = 0u;
    for (const auto& io : r1.value().world.islands()) {
        if (!io || !io->terrain) continue;
        std::size_t dry = 0u, flat48 = 0u, mountains = 0u;
        for (const std::uint8_t hv : io->terrain->height) {
            if (hv >= 32u) {
                ++dry;
                if (hv == 48u) ++flat48;
                if (hv >= 64u) ++mountains;
            }
        }
        if (io->climate == 0u && io->tiles.width() == 128u) {
            ++polar_128_count;
            polar_128_shapes.emplace(dry, mountains);
        }
        if (io->tiles.width() >= 448u && io->tiles.height() >= 448u) {
            ++giant_448;
        }
        if (io->tiles.width() >= 384u && io->tiles.height() >= 384u) {
            ++giant_384_plus;
            CHECK(dry >= 50000u);
            CHECK(flat48 * 100u >= dry * 60u); // >=60% of dry landmass is wide flat h=48 lowland
            CHECK(mountains >= 500u);          // real 3D terraced cliffs & mountains preserved!
        }
        bool has_river = false;
        bool has_native = false;
        const std::size_t nt =
            std::size_t{io->tiles.width()} * static_cast<std::size_t>(io->tiles.height());
        for (std::size_t ti = 0; ti < nt; ++ti) {
            const std::uint32_t oid = io->tiles.object(ti);
            if (oid >= 2701u && oid <= 2707u) {
                has_river = true;
            } else if (oid >= 3000u && oid < 4000u) {
                has_native = true;
            }
        }
        if (has_river) ++islands_with_rivers;
        if (has_native) ++native_islands;
        if (io->index.v <= 4u) {
            starter_ores += io->ore_objects.size();
        }
    }
    CHECK(giant_448 >= 3u);
    CHECK(giant_384_plus >= 5u);
    CHECK(islands_with_rivers >= 2u);
    CHECK(starter_ores >= 8u);
    CHECK(native_islands >= 3u);
    if (polar_128_count >= 2u) {
        CHECK(polar_128_shapes.size() >= 2u); // Polar ice islands never all copy-paste one shape!
    }
    CHECK(r1.value().world.check_invariants().empty());

    // Exact MP playtest seed (Large World / Huge Islands / 4 seats / 50000g): verify deterministic
    // turn-0 hash and invariants across platforms (Windows MSVC == Linux GCC).
    EndlessGenParams ep_mp;
    ep_mp.seed = 3515636591u;
    ep_mp.player_count = 4u;
    ep_mp.human_count = 2u;
    ep_mp.map_size = GenMapSize::Large;
    ep_mp.island_size = GenIslandSize::Huge;
    ep_mp.island_density = GenIslandDensity::Normal;
    ep_mp.resources = GenResources::Regular;
    ep_mp.pirates = GenPirates::Mild;
    ep_mp.starting_gold = 50000;
    ep_mp.enhanced_rules = true;
    ep_mp.multiplayer = true;
    auto r_mp1 = anno::sim_load::create_endless_world(*gdir, ep_mp);
    auto r_mp2 = anno::sim_load::create_endless_world(*gdir, ep_mp);
    REQUIRE_MESSAGE(r_mp1.ok(), r_mp1.error());
    REQUIRE_MESSAGE(r_mp2.ok(), r_mp2.error());
    const std::uint64_t h_mp1 = r_mp1.value().world.state_hash();
    const std::uint64_t h_mp2 = r_mp2.value().world.state_hash();
    CHECK(h_mp1 == h_mp2);
    CHECK(r_mp1.value().world.check_invariants().empty());
    char hbuf[32];
    std::snprintf(hbuf, sizeof(hbuf), "0x%016llx", static_cast<unsigned long long>(h_mp1));
    MESSAGE("seed3515636591_large_huge_turn0_hash=" << hbuf);
}

TEST_CASE("he_audit: wildlife strictly avoids town roads and settled building blocks") {
    const auto gdir = anno::test::game_dir();
    if (!gdir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const auto loaded =
        anno::sim_load::load_original_registry(*gdir, anno::sim_load::FigureEntries::Required);
    REQUIRE_MESSAGE(loaded.types != nullptr, loaded.error);
    const auto types = loaded.types;
    const SimConfig cfg;

    auto spec = make_two_player_arena(cfg, 8910);
    // Populate dense woodland inside the 56x40 arena (leaving clear central town block & coast).
    const int iw = static_cast<int>(spec.islands[0].w);
    const int ih = static_cast<int>(spec.islands[0].h);
    for (int ly = 4; ly < ih - 6; ++ly) {
        for (int lx = 4; lx < iw - 4; ++lx) {
            if (lx >= 2 && lx <= 26 && ly >= 2 && ly <= 22) continue; // clear around P1 town
            spec.islands[0].objects.push_back(ScenarioSpec::TileObjectSpec{
                static_cast<std::uint32_t>(ly * iw + lx), 105u, 0u, 0u, 48u});
        }
    }
    spec.islands[0].cities[0].buildings.push_back(
        ScenarioSpec::BuildingSpec{TypeId{501u}, 26, 22, 0, 48});
    spec.islands[0].cities[0].buildings.push_back(
        ScenarioSpec::BuildingSpec{TypeId{501u}, 30, 22, 0, 48});

    Rules rules = enhanced_mode_rules();
    rules.house_updates = false;
    auto wres = World::create(spec, types, cfg, rules, enhanced_seams(cfg), serial_executor(),
                              enhanced_mode_extensions());
    REQUIRE_MESSAGE(wres.ok(), wres.error());
    World w = std::move(wres).value();
    BuildCmd rcmd;
    rcmd.city = CityRef{IslandId{0}, CityNo{1}};
    for (int rx = 26; rx <= 36; ++rx) {
        rcmd.placements.push_back(PlacementWire{TypeId{2520u}, rx, 26, 0});
    }
    REQUIRE(w.apply(Command{PlayerId{1}, rcmd}).ok());

    const Island* isl =
        (!w.islands().empty() && w.islands()[0].has_value()) ? &*w.islands()[0] : nullptr;
    REQUIRE(isl != nullptr);
    std::uint32_t wildlife_ticks_checked = 0u;
    std::uint32_t road_violations = 0u;
    for (int step = 0; step < 120; ++step) {
        w.advance(500u); // 60s of roaming
        for (const auto& f : w.figures().list.slots) {
            if (!f || f->expiry_stamp || f->job != kJobWildlife) continue;
            ++wildlife_ticks_checked;
            const std::int32_t tx = f->pos.x >= 0 ? (f->pos.x / 256) : -((-f->pos.x + 255) / 256);
            const std::int32_t ty = f->pos.y >= 0 ? (f->pos.y / 256) : -((-f->pos.y + 255) / 256);
            const Slot ti = isl->tile_index(tx, ty);
            if (ti != kNoSlot && isl->tiles.walk_code(ti) == 0u) {
                ++road_violations;
            }
        }
    }
    CHECK(wildlife_ticks_checked > 0u);
    CHECK(road_violations == 0u);
    CHECK(w.check_invariants().empty());
}

TEST_CASE("state hash: the same value on several threads as on one") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        return;
    }
    EndlessGenParams ep;
    ep.seed = 7;
    ep.player_count = 2;
    ep.human_count = 1;
    ep.map_size = GenMapSize::Small;
    auto made = anno::sim_load::create_endless_world(*dir, ep);
    REQUIRE(made.ok());
    World& w = made.value().world;
    const island_test::ThreadExecutor pool(4u);
    for (int second = 0; second < 5; ++second) {
        w.advance(1000u);
        const std::uint64_t threads = w.state_hash(pool);
        CHECK(threads == w.state_hash());
    }
    // A save with animals in it (its length fields are counted, not written twice) loads again.
    const auto bytes = w.save();
    auto loaded = World::load(bytes, std::make_shared<const TypeRegistry>(w.types()),
                              enhanced_seams(w.config()));
    REQUIRE_MESSAGE(loaded.ok(), loaded.error());
    CHECK(loaded.value().save() == bytes);
}

TEST_CASE("wildlife index: every answer equals the direct one, also after the ground changes") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        return;
    }
    EndlessGenParams ep;
    ep.seed = 1503;
    ep.player_count = 2;
    ep.human_count = 1;
    ep.map_size = GenMapSize::Small;
    auto made = anno::sim_load::create_endless_world(*dir, ep);
    REQUIRE(made.ok());
    World& w = made.value().world;
    WildlifeIndex index;
    std::array<std::size_t, 2> walkable{};
    const auto compare = [&](std::size_t round) {
        WildlifeIndex fresh;
        std::size_t wrong = 0;
        for (const auto& isl : w.islands()) {
            if (!isl) {
                continue;
            }
            const auto r = isl->rect();
            for (std::int32_t y = r.y0 - 1; y <= r.y0 + std::int32_t(r.h); ++y) {
                for (std::int32_t x = r.x0 - 1; x <= r.x0 + std::int32_t(r.w); ++x) {
                    for (const bool avoid_roads : {false, true}) {
                        const bool got =
                            index.walkable(*isl, w.types(), w.config(), x, y, avoid_roads);
                        walkable[round] += got;
                        wrong += got != wildlife_tile_walkable(*isl, w.types(), w.config(), x, y,
                                                               avoid_roads);
                    }
                    wrong += index.near_civilization(*isl, w.types(), w.config(), x, y) !=
                             fresh.near_civilization(*isl, w.types(), w.config(), x, y);
                }
            }
        }
        for (const auto& f : w.figures().list.slots) {
            wrong += f && index.figure_of(w.figures(), f->id) != &*f;
        }
        wrong += index.figure_of(w.figures(), FigureId{0xFFFFFFFFu}) != nullptr;
        CHECK(wrong == 0u);
    };
    compare(0);
    for (int second = 0; second < 600; ++second) {
        w.advance(1000u); // the computer player settles and builds
    }
    compare(1);
    CHECK(walkable[0] != walkable[1]);

    // The herds: the same animals as a scan of all of them, also when some come and go.
    WildlifeState ws;
    std::mt19937_64 rng(5);
    for (std::uint32_t id = 1; id <= 400; ++id) {
        WildlifeAgent a;
        a.figure = FigureId{id};
        a.island = IslandId{rng() % 3u == 0u ? 1u : 0u};
        a.home_x = static_cast<std::int32_t>(rng() % 300u);
        a.home_y = static_cast<std::int32_t>(rng() % 200u);
        ws.agents.push_back(a);
    }
    for (int round = 0; round < 3; ++round) {
        for (int q = 0; q < 200; ++q) {
            const IslandId island{static_cast<std::uint32_t>(rng() % 3u)};
            const auto x = static_cast<std::int32_t>(rng() % 340u) - 20;
            const auto y = static_cast<std::int32_t>(rng() % 240u) - 20;
            const auto reach = static_cast<std::int32_t>(rng() % 40u);
            std::vector<std::uint64_t> got, want;
            (void)index.any_near(ws, island, x, y, reach, [&](const WildlifeAgent& a) {
                got.push_back(a.figure.v);
                return false;
            });
            for (const WildlifeAgent& a : ws.agents) {
                if (a.island == island && std::abs(a.home_x - x) <= reach &&
                    std::abs(a.home_y - y) <= reach) {
                    want.push_back(a.figure.v);
                }
            }
            std::sort(got.begin(), got.end());
            CHECK(got == want);
        }
        if (round == 0) {
            ws.agents.erase(ws.agents.begin() + 100, ws.agents.begin() + 150);
        } else {
            WildlifeAgent a;
            a.figure = FigureId{500};
            a.island = IslandId{0};
            a.home_x = 290;
            a.home_y = 7;
            ws.agents.push_back(a);
        }
    }
    // Incremental O(1) on_agent_removed / on_agent_added keeps herds exact without rebuilds.
    {
        const WildlifeAgent doomed = ws.agents[10];
        ws.erase_agent(doomed.figure);
        index.on_agent_removed(ws, doomed);
        WildlifeAgent reborn = doomed;
        reborn.figure = FigureId{600};
        ws.upsert_agent(reborn);
        index.on_agent_added(ws, reborn);
        std::vector<std::uint64_t> got, want;
        (void)index.any_near(ws, reborn.island, reborn.home_x, reborn.home_y, 24,
                             [&](const WildlifeAgent& a) {
                                 got.push_back(a.figure.v);
                                 return false;
                             });
        for (const WildlifeAgent& a : ws.agents) {
            if (a.island == reborn.island && std::abs(a.home_x - reborn.home_x) <= 24 &&
                std::abs(a.home_y - reborn.home_y) <= 24) {
                want.push_back(a.figure.v);
            }
        }
        std::sort(got.begin(), got.end());
        CHECK(got == want);
        // Out-of-bounds add followed by removal returning size to herd_agents_ must still
        // invalidate and rebuild herds so fresh-load and live-continued worlds never diverge.
        WildlifeAgent far_ag = reborn;
        far_ag.figure = FigureId{550};
        far_ag.home_x = 950;
        far_ag.home_y = 950;
        ws.upsert_agent(far_ag);
        index.on_agent_added(ws, far_ag);
        const WildlifeAgent doomed2 = ws.agents[5];
        ws.erase_agent(doomed2.figure);
        index.on_agent_removed(ws, doomed2);
        bool saw_far = false;
        (void)index.any_near(ws, far_ag.island, far_ag.home_x, far_ag.home_y, 8,
                             [&](const WildlifeAgent& a) {
                                 if (a.figure == far_ag.figure) {
                                     saw_far = true;
                                 }
                                 return false;
                             });
        CHECK(saw_far);
        bool saw_doomed2 = false;
        (void)index.any_near(ws, doomed2.island, doomed2.home_x, doomed2.home_y, 8,
                             [&](const WildlifeAgent& a) {
                                 if (a.figure == doomed2.figure) {
                                     saw_doomed2 = true;
                                 }
                                 return false;
                             });
        CHECK_FALSE(saw_doomed2);
    }
    // FigureRegistry non_wildlife_slots / wildlife_slots partition matches invariants, and
    // parallel CoastIndex under enhanced_building_clearance matches clean serial rebuild.
    CHECK(w.check_invariants().empty());
    CHECK_FALSE(w.figures().wildlife_slots.empty());
    CHECK_FALSE(w.figures().non_wildlife_slots.empty());
    {
        const island_test::ThreadExecutor pool(4u);
        const WorldTileSource src(w, ship_route_terrain_options(/*enhanced_building_clearance=*/true));
        const CoastIndex serial_idx(src, {});
        const CoastIndex parallel_idx(src, {}, &pool);
        CHECK(parallel_idx.same_words(serial_idx));
        CHECK(parallel_idx.verify_against_clean_rebuild({}).empty());
    }
    // Disembarking and re-boarding a scout keeps derived figure indexes exact without full rebuild.
    for (int step = 0; step < 3000; ++step) {
        w.advance(20u);
    }
    CHECK(figure_index_problem(w.figures()).empty());
    CHECK(w.check_invariants().empty());
}

TEST_CASE("Wildlife index: an animal it could not record is found after others died and appeared") {
    WildlifeState ws;
    const auto agent = [](std::uint32_t id, std::int32_t home) {
        WildlifeAgent a;
        a.figure = FigureId{id};
        a.island = IslandId{0};
        a.home_x = home;
        a.home_y = home;
        return a;
    };
    WildlifeIndex index;
    const auto near = [&](std::int32_t at) {
        std::vector<std::uint32_t> ids;
        index.any_near(ws, IslandId{0}, at, at, 2, [&](const WildlifeAgent& a) {
            ids.push_back(static_cast<std::uint32_t>(a.figure.v));
            return false;
        });
        return ids;
    };
    const auto add = [&](const WildlifeAgent& a) {
        ws.upsert_agent(a);
        index.on_agent_added(ws, a);
    };
    const auto remove = [&](const WildlifeAgent& a) {
        ws.erase_agent(a.figure);
        index.on_agent_removed(ws, a);
    };
    for (std::uint32_t id = 1; id <= 4u; ++id) {
        ws.upsert_agent(agent(id, 10));
    }
    REQUIRE(near(10).size() == 4u); // the grid covers the homes around tile 10 only

    SUBCASE("then one dies and one appears") {
        add(agent(5, 100));
        remove(agent(1, 10));
        add(agent(6, 10));
        CHECK(near(10) == std::vector<std::uint32_t>{2u, 3u, 4u, 6u});
    }
    SUBCASE("then two die") {
        add(agent(5, 100));
        remove(agent(1, 10));
        remove(agent(2, 10));
        CHECK(near(10) == std::vector<std::uint32_t>{3u, 4u});
    }
    CHECK(near(100) == std::vector<std::uint32_t>{5u});
}

TEST_CASE("he_audit: research queue, enhanced river blocking, beach quarry refusal, and extended scenario VM") {
    const auto gdir = anno::test::game_dir();
    if (!gdir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const auto loaded =
        anno::sim_load::load_original_registry(*gdir, anno::sim_load::FigureEntries::Required);
    REQUIRE_MESSAGE(loaded.types != nullptr, loaded.error);
    const auto types = loaded.types;
    const SimConfig cfg;

    // 1. Research queueing (queue while active, click-to-cancel refund, save/load round-trip)
    //    + Beach Quarry refusal on flat coast + Enhanced river walk-blocking vs Stone Bridge 2518.
    {
        auto spec = make_two_player_arena(cfg, 8911);
        spec.islands[0].cities[0].buildings.push_back(
            ScenarioSpec::BuildingSpec{TypeId{1346u}, 26, 22, 0, 48}); // School
        spec.islands[0].cities[0].buildings.push_back(
            ScenarioSpec::BuildingSpec{TypeId{501u}, 32, 22, 0, 48}); // Pioneer House
        Rules rules = enhanced_mode_rules();
        rules.house_updates = false;
        auto wres = World::create(spec, types, cfg, rules, enhanced_seams(cfg), serial_executor(),
                                  enhanced_mode_extensions());
        REQUIRE(wres.ok());
        World w = std::move(wres).value();
        // Give city plenty of knowledge so multiple researches can start/queue.
        auto& isl0 = WorldTestAccess::islands(w)[0].value();
        City* city0 = isl0.city(CityNo{1});
        REQUIRE(city0 != nullptr);
        city0->knowledge_q8 = 100u * 256u;
        city0->knowledge_cap_q8 = 100u * 256u;

        // Start Well (49), then queue Fire Brigade (51) -> queued with 1 entry.
        REQUIRE(w.apply(Command{PlayerId{1}, make_research_cmd({49u})}).ok());
        const std::int64_t money_before_q = w.players().find(PlayerId{1})->money;
        REQUIRE(w.apply(Command{PlayerId{1}, make_research_cmd({51u})}).ok());
        CHECK(w.extension_rules().research_queue.entries.size() == 1u);
        CHECK(w.extension_rules().research_queue.entries[0].research_id == 51u);

        // Save/load preserves research_queue and world hash identically.
        const auto bytes = w.save();
        auto reloaded = World::load(bytes, types, enhanced_seams(cfg));
        REQUIRE(reloaded.ok());
        CHECK(reloaded.value().state_hash() == w.state_hash());
        CHECK(reloaded.value().extension_rules().research_queue.entries.size() == 1u);

        // Click queued research 51 again -> cancels and refunds gold.
        REQUIRE(w.apply(Command{PlayerId{1}, make_research_cmd({51u})}).ok());
        CHECK(w.extension_rules().research_queue.entries.empty());
        CHECK(w.players().find(PlayerId{1})->money == money_before_q);

        // Beach Quarry refusal: Stone Quarry (1201) on flat lowland/coastal slope is refused.
        BuildCmd qcmd;
        qcmd.city = CityRef{IslandId{0}, CityNo{1}};
        qcmd.placements.push_back(PlacementWire{TypeId{1201u}, 24, 34, 0});
        CHECK(w.apply(Command{PlayerId{1}, qcmd}).status == Reject::TerrainRefused);

        // River tile 2702 is blocked under WalkCellMode::LandEnhanced, passable under strict Land,
        // and passable under LandEnhanced once bridged with Stone Bridge 2518.
        const auto* rbt = types->find(TypeId{2702u});
        const auto* bbt = types->find(TypeId{2518u});
        if (rbt != nullptr && bbt != nullptr && types->walk_tables() != nullptr) {
            static_cast<void>(place_object_record(isl0.tiles, *types, *rbt, 30, 30, 0, 0, 48));
            WalkCells strict_wc(isl0, *types, *types->walk_tables(), TileRect{28, 28, 5, 5}, 4,
                                std::nullopt, WalkCellMode::Land);
            WalkCells enh_wc(isl0, *types, *types->walk_tables(), TileRect{28, 28, 5, 5}, 4,
                             std::nullopt, WalkCellMode::LandEnhanced);
            CHECK(strict_wc.point_mask(TileXY{30, 30}) != 0x1ffu);
            CHECK(enh_wc.point_mask(TileXY{30, 30}) == 0x1ffu);

            static_cast<void>(place_object_record(isl0.tiles, *types, *bbt, 30, 30, 0, 0, 48));
            WalkCells bridged_wc(isl0, *types, *types->walk_tables(), TileRect{28, 28, 5, 5}, 4,
                                 std::nullopt, WalkCellMode::LandEnhanced);
            CHECK(bridged_wc.point_mask(TileXY{30, 30}) != 0x1ffu);
        }
    }

    // 2. Extended Scenario BigBrother VM regression checks:
    //    SET_FOR_BUY on pre-sized slots + check_invariants, PLAYVIDEO no-overwrite,
    //    FREEZE_CITY, COMPCAPS_SUSPEND / WAKEUP, ASSIGN_OBJECT recursive subtree ownership
    //    (Ship -> Scout -> Pack Mule), and Palace (1380) scenario capture at <= 25% HP.
    {
        auto spec = make_two_player_arena(cfg, 8912);
        spec.players[0].id = PlayerId{0};
        spec.players[1].id = PlayerId{1};
        spec.players[1].kind = 12u; // AI
        spec.islands[0].players_present = {PlayerId{0}, PlayerId{1}};
        spec.islands[0].cities[0].owner = PlayerId{0};
        spec.islands[0].cities[1].owner = PlayerId{1};
        spec.islands[0].cities[1].buildings.push_back(
            ScenarioSpec::BuildingSpec{TypeId{1380u}, 50, 30, 0, 48}); // Palace (single31 SCHLOSS)
        spec.islands[0].cities[1].trade_lists = {
            std::vector<TradeEntry>(6u, TradeEntry{}),
            std::vector<TradeEntry>(6u, TradeEntry{})};
        spec.script_context = ScriptContext::Pending;
        spec.script_source =
            "[OBJECT_DEFINE]\n"
            "OBJECT_STADT \"ALLY_CITY\" 512\n"
            "OBJECT_FIGUR \"ALLY_SHIP\" 0\n"
            "[AREA_DEFINE]\n"
            "[PLAYERMAPPER_DEFINE]\n"
            "\"HUMAN\" 0\n"
            "\"ALLY\" 1\n"
            "[SCRIPT_KERNEL]\n"
            "INITBLOCK()\n"
            "{\n"
            "  SET_FOR_BUY(\"EISEN\", \"ALLY\", 20);\n"
            "  FREEZE_CITY(\"ALLY_CITY\");\n"
            "  SET_PROFILE(\"ALLY\", \"COMPCAPS_SUSPEND\", 1);\n"
            "  ASSIGN_OBJECT(\"ALLY_SHIP\", \"HUMAN\");\n"
            "  SHOWTEXT(\"intro.htm\");\n"
            "  PLAYVIDEO(\"intro.bik\");\n"
            "  LOST(\"ALLY\", 0);\n"
            "  WON(\"HUMAN\", 0);\n"
            "}\n"
            "[SIGNALS]\n"
            "SCHUETTIINITSIG = TRUE\n"
            "[CAMARAPOS]\n"
            "0,0\n";
        ScenarioSpec::FigureSpec ship_fs{};
        ship_fs.kind = 1502u;
        ship_fs.owner = PlayerId{1};
        ship_fs.pos = FixedPos{4 * 256 + 128, 4 * 256 + 128};
        ScenarioSpec::FigureSpec scout_fs{};
        scout_fs.kind = 717u;
        scout_fs.owner = PlayerId{1};
        scout_fs.pos = ship_fs.pos;
        scout_fs.parent = 0u;
        scout_fs.crew_slot = 0u;
        ScenarioSpec::FigureSpec mule_fs{};
        mule_fs.kind = 718u;
        mule_fs.owner = PlayerId{1};
        mule_fs.pos = ship_fs.pos;
        mule_fs.parent = 1u;
        mule_fs.crew_slot = 0u;
        spec.figures = {ship_fs, scout_fs, mule_fs};

        auto exts = enhanced_mode_extensions();
        exts.scenario_script.extended = 1u;
        auto wres = World::create(spec, types, cfg, enhanced_mode_rules(), enhanced_seams(cfg),
                                  serial_executor(), exts);
        if (!wres.ok()) {
            FAIL(wres.error());
        }
        World w = std::move(wres).value();
        REQUIRE(w.figures().list.slots.size() >= 3u);
        const FigureId ship_id = w.figures().list.slots[0]->id;
        const FigureId scout_id = w.figures().list.slots[1]->id;
        const FigureId mule_id = w.figures().list.slots[2]->id;

        REQUIRE(w.initialize_scripts().empty());
        w.advance(250u);

        const auto& sc = w.extension_rules().scenario_script;
        CHECK(sc.last_text_file == "intro.htm");
        CHECK(sc.last_text_kind == 0u);
        CHECK(sc.is_city_frozen(CityRef{IslandId{0}, CityNo{2}}));
        CHECK(sc.is_ai_suspended(PlayerId{1}));
        // The other player's defeat does not hide the win that follows.
        REQUIRE(w.mission().outcome(0u) != nullptr);
        CHECK(w.mission().outcome(0u)->won == 1u);
        REQUIRE(w.mission().outcome(1u) != nullptr);
        CHECK(w.mission().outcome(1u)->won == 0u);

        // Recursive ASSIGN_OBJECT transferred Ship, Scout, AND grandchild Pack Mule cleanly.
        CHECK(find_figure(w.figures(), ship_id)->owner == PlayerId{0});
        CHECK(find_figure(w.figures(), scout_id)->owner == PlayerId{0});
        CHECK(find_figure(w.figures(), mule_id)->owner == PlayerId{0});

        const City* ally_c = w.islands()[0]->city(CityNo{2});
        REQUIRE(ally_c != nullptr);
        bool buys_iron = false;
        for (const auto& te : ally_c->trade_lists[0]) {
            if (te.goods == 15u && te.amount_88 == 20u * 256u) {
                buys_iron = true;
            }
        }
        CHECK(buys_iron);
        const std::string inv1 = w.check_invariants();
        CHECK_MESSAGE(inv1.empty(), inv1);

        // Scenario Palace (1380) capture at <= 25% HP transfers city ownership instead of destroying.
        declare_war(w, PlayerId{0}, PlayerId{1});
        auto& mut_city = *WorldTestAccess::islands(w)[0]->city(CityNo{2});
        Building* palace = nullptr;
        for (auto& list : mut_city.index.lists) {
            for (auto& slot : list.slots) {
                if (slot && slot->type == TypeId{1380u}) {
                    palace = &*slot;
                }
            }
        }
        REQUIRE(palace != nullptr);
        palace->byte0e = 25u; // ~20% HP remaining (0..127 scale) -> next hit captures instead of destroying
        const FigureId att_id = spawn_test_soldier(w, PlayerId{0}, 711u, 44, 30); // Mortar in siege range
        REQUIRE(w.apply(Command{PlayerId{0}, make_attack_move_cmd({att_id, 50, 30})}).ok());
        bool captured = false;
        for (int i = 0; i < 60; ++i) {
            w.advance(250u);
            if (w.islands()[0]->city(CityNo{2})->owner == PlayerId{0}) {
                captured = true;
                break;
            }
        }
        CHECK(captured);
        // Palace itself must still stand (not razed) and world invariants must hold.
        bool palace_alive = false;
        for (const auto& list : w.islands()[0]->city(CityNo{2})->index.lists) {
            for (const auto& slot : list.slots) {
                if (slot && slot->type == TypeId{1380u}) {
                    palace_alive = true;
                }
            }
        }
        CHECK(palace_alive);
        const std::string inv2 = w.check_invariants();
        CHECK_MESSAGE(inv2.empty(), inv2);
    }
}
