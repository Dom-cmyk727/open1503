// The script commands of the missions: quest log, outcome, diplomacy, trade log, orders.
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <tuple>

#include <doctest/doctest.h>

#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/house_transition.hpp>
#include <anno/sim/script_runtime.hpp>
#include <anno/sim/state_fields.hpp>
#include <anno/sim/world_gen.hpp>
#include <anno/sim_load/original_registry.hpp>
#include <anno/sim_load/scenario_load.hpp>
#include <anno/test/game_dir.hpp>

#include "script_fixture.hpp"
#include "world_access.hpp"
using namespace anno::sim;
using Access = WorldTestAccess;
namespace {
void run(World& w, int seconds) {
    for (int i = 0; i < seconds * 2; ++i)
        w.advance(500);
    REQUIRE_FALSE(w.faulted());
}
World reloaded(const World& w, const std::shared_ptr<const TypeRegistry>& types,
               const Seams& seams = {}) {
    auto r = World::load(w.save(), types, seams);
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? "" : r.error()));
    CHECK(r.value().state_hash() == w.state_hash());
    CHECK(r.value().mission() == w.mission());
    return std::move(r).value();
}
} // namespace

TEST_CASE("mission: quest log and outcome are kept, saved and shown through events") {
    auto f = script_test::make(false, std::string(
        "INITBLOCK(){ QUESTLOG_SHOW(\"ME\",\"Goal_1\",TRUE); QUESTLOG_SHOW(\"ME\",\"GOAL_2\",FALSE);"
        " QUESTLOG_DRAW(); GOTO_SCREEN(12,34,2); }\n"
        "SET DONE = FALSE;\n"
        "IF DONE == FALSE && PLAYTIME > 1 THEN { DONE = TRUE; QUESTLOG_SHOW(\"ME\",\"GOAL_1\",FALSE);"
        " SHOWTEXT(\"END.HTM\"); LOST(\"ME\"); WON(\"ME\"); }\n"));
    REQUIRE(f.world.initialize_scripts().empty());
    const std::vector<MissionQuest> start{{0, "GOAL_1", 1}, {0, "GOAL_2", 0}};
    CHECK(f.world.mission().quests == start);
    auto events = f.world.drain_events();
    REQUIRE(events.size() == 2);
    CHECK(events[0].kind == SimEventKind::ScriptQuestLog);
    CHECK(events[1].kind == SimEventKind::ScriptCamera);
    CHECK(events[1].x == 12);
    CHECK(events[1].y == 34);

    auto other = reloaded(f.world, f.types.registry);
    for (auto* w : {&f.world, &other}) {
        run(*w, 4);
        CHECK(w->mission().quests[0].shown == 0);
        REQUIRE(w->mission().outcome(0) != nullptr);
        CHECK(w->mission().outcome(0)->won == 0); // the first outcome stays
        CHECK(w->mission().outcome(1) == nullptr);
        const auto later = w->drain_events();
        CHECK(std::count_if(later.begin(), later.end(), [](const auto& e) {
                  return e.kind == SimEventKind::ScriptText && e.wave->asset == "END.HTM";
              }) == 1);
    }
    CHECK(other.state_hash() == f.world.state_hash());
    (void)reloaded(f.world, f.types.registry);
}

TEST_CASE("mission: a script without these commands adds nothing to the save") {
    auto f = script_test::make();
    REQUIRE(f.world.initialize_scripts().empty());
    run(f.world, 2);
    CHECK(f.world.mission() == MissionState{});
}

TEST_CASE("mission: war and peace hold for both sides, orders replace each other") {
    auto f = script_test::make(false, std::string(
        "INITBLOCK(){ SET_DIPLOMACY(\"ME\",\"OTHER\",-127); SET_PROFILE(\"OTHER\",\"COMPCAPS_KAMPFTYP\",5); }\n"
        "SET P = TRUE;\nIF P && PLAYTIME > 1 THEN { P = FALSE; SET_DIPLOMACY(\"OTHER\",\"ME\",0);"
        " SET_PROFILE(\"OTHER\",\"COMPCAPS_KAMPFTYP\",1); }\n"));
    REQUIRE(f.world.initialize_scripts().empty());
    CHECK(diplomacy_at_war(f.world.players(), PlayerId{0}, PlayerId{1}));
    CHECK(diplomacy_at_war(f.world.players(), PlayerId{1}, PlayerId{0}));
    CHECK(Access::extensions(f.world).ai_profiles.find(1)->kampftyp == 5);
    run(f.world, 4);
    CHECK_FALSE(diplomacy_at_war(f.world.players(), PlayerId{0}, PlayerId{1}));
    CHECK(Access::extensions(f.world).ai_profiles.players.size() == 1);
    CHECK(Access::extensions(f.world).ai_profiles.find(1)->kampftyp == 1);
}

TEST_CASE("mission: unknown values and arguments are refused when the script is read") {
    const auto refused = [](const std::string& call, const std::string& why) {
        CAPTURE(call);
        const auto p = compile_script(script_test::source("INITBLOCK(){ " + call + "; }\n"), {});
        REQUIRE_FALSE(p);
        CHECK(p.error().message.find(why) != std::string::npos);
    };
    refused("WON(\"NOBODY\")", "unknown player mapping");
    refused("WON(1)", "argument types/count");
    refused("FREEZE_CITY(\"NOWHERE\")", "unknown city object");
    refused("MINIMAP_ALERT(1)", "argument types/count");
    refused("GOTO_SCREEN(1,2,4)", "zoom");
    refused("SET_DIPLOMACY(\"ME\",\"OTHER\",-129)", "SET_DIPLOMACY value");
    refused("SET_PROFILE(\"ME\",\"COMPCAPS_SUSPEND\",TRUE)", "unsupported SET_PROFILE");
    refused("SET_FOR_BUY(\"NOTHING\",\"ME\",5)", "unknown good");
    refused("SHOWTEXT(\"../X.HTM\")", "invalid relative");
    refused("ATTACK_AREA(\"ME\",\"NOWHERE\")", "unknown area");
}

TEST_CASE("mission: counting conditions, profit, war, map alert and a frozen city") {
    auto f = script_test::make();
    REQUIRE(f.world.initialize_scripts().empty());
    auto& w = f.world;
    const auto& reg = *f.types.registry;
    // The player's cities and what the conditions should find in them.
    auto& money = *Access::players(w).find(PlayerId{0});
    const auto check = [&](const std::string& condition, bool expected) {
        CAPTURE(condition);
        auto text = script_test::source("SET HIT=FALSE;\nIF " + condition +
                                        " THEN { HIT=TRUE; FREEZE_CITY(\"TOWN\");"
                                        " MINIMAP_ALERT(5,6); PLAYVIDEO(\"A.BIK\"); }");
        text.replace(0, std::string("[OBJECT_DEFINE]\n[AREA_DEFINE]\n").size(),
                     "[OBJECT_DEFINE]\nOBJECT_STADT \"TOWN\" 256\n"
                     "[AREA_DEFINE]\n\"ALL_MAP\" 0,0,4096,4096\n");
        auto runtime = prepare_script(text, reg, w.players(), w.config());
        REQUIRE_MESSAGE(runtime, (runtime ? "" : runtime.error()));
        MissionState state;
        AiProfileTable profiles;
        ScriptMission mission{state, profiles, w.config(), true, {}};
        std::vector<SimEvent> events;
        REQUIRE(advance_script(runtime.value(), Access::players(w), Access::timers(w), reg, 250,
                               &w.figures(), &w.settings(), &events, 0, w.islands(), &mission));
        CHECK(bool(runtime.value().state.signals[1]) == expected);
        CHECK(state.is_frozen(0, 1) == expected);
        CHECK(events.size() == (expected ? 2u : 0u));
        if (expected) {
            CHECK(events[1].kind == SimEventKind::ScriptVideo);
            CHECK(events[1].wave->asset == "A.BIK");
            CHECK(events[0].kind == SimEventKind::ScriptAlert);
            CHECK(events[0].x == 5);
            CHECK(events[0].y == 6);
        }
    };
    std::int64_t most = 0, all = 0;
    for (const auto& island : w.islands())
        if (island)
            for (const auto& city : island->cities)
                if (city && city->owner == PlayerId{0}) {
                    const auto n = residents_at_or_above(w.config(), reg, *city, 0);
                    most = std::max(most, n);
                    all += n;
                }
    check("PLAYER \"ME\" INHABITANTCOUNT \"ALL\" == " + std::to_string(most), true);
    check("PLAYER \"ME\" INHABITANT_AMOUNT == " + std::to_string(all), true);
    check("PLAYER \"ME\" INHABITANT_AMOUNT > " + std::to_string(all), false);

    std::int64_t ships = 0;
    for (const auto& slot : w.figures().list.slots)
        if (slot && slot->owner == PlayerId{0} && slot->nav)
            ++ships;
    check("PLAYER \"ME\" SHIPCNT == " + std::to_string(ships), true);
    check("AREA \"ALL_MAP\" CONTAINS \"PIONIER\" > 0", false);
    check("AREA \"ALL_MAP\" SOLDIERCNT_FROM \"ME\" > 0", false);
    check("PLAYER \"ME\" SOLDIERCOUNT \"MOERSER\" == 0", true);

    money.upkeep_a = 0;
    money.upkeep_b = 0;
    for (auto& island : Access::islands(w))
        if (island)
            for (auto& city : island->cities)
                if (city && city->owner == PlayerId{0})
                    city->accounts = {};
    check("PLAYER \"ME\" MAKES_PROFIT", true);
    money.upkeep_a = 5;
    check("PLAYER \"ME\" MAKES_PROFIT", false);

    const bool war = diplomacy_at_war(w.players(), PlayerId{0}, PlayerId{1});
    check("PLAYER \"ME\" WAR_STATUS \"OTHER\"", war);
}

TEST_CASE("mission: a frozen city is saved, and a state without one keeps its old form") {
    MissionState state;
    state.finish(0, true);
    const auto bytes = [](const MissionState& m) {
        WriteArchive a;
        auto copy = m;
        mission_fields(a, copy);
        return a.take();
    };
    const auto read = [](const auto& data) {
        ReadArchive a(data);
        MissionState m;
        mission_fields(a, m);
        CHECK_FALSE(a.failed());
        CHECK(a.remaining() == 0);
        return m;
    };
    const auto before = bytes(state);
    CHECK(read(before) == state);
    state.freeze(3, 1);
    state.freeze(3, 1);
    CHECK(state.frozen.size() == 1);
    const auto after = bytes(state);
    CHECK(after.size() == before.size() + 8 + 8); // the count and one city
    CHECK(read(after) == state);
}

TEST_CASE("mission: units of the maps, and mission 6 won by landing and lost without guns "
          "(game files)") {
    const auto game = anno::test::game_dir();
    if (!game) {
        MESSAGE("skipped: ANNO1503_GAME_DIR not set");
        return;
    }
    const auto registry =
        anno::sim_load::load_original_registry(*game, anno::sim_load::FigureEntries::Required);
    REQUIRE(registry.error.empty());
    const auto templates = anno::sim_load::scan_island_templates(*game);
    const SimConfig cfg;
    const auto rules = enhanced_mode_rules();
    const auto seams = enhanced_seams(cfg);
    std::size_t land = 0, mules = 0, guns = 0, maps = 0;
    std::optional<World> sixth;
    for (const auto& e :
         std::filesystem::recursive_directory_iterator(anno::test::scenes_dir(*game))) {
        if (e.path().extension() != ".sze")
            continue;
        CAPTURE(e.path().filename().string());
        std::ifstream in(e.path(), std::ios::binary);
        const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in), {}};
        auto loaded = anno::sim_load::load_scenario_with_context(bytes, e.path(), *game, templates,
                                                                 *registry.types, cfg, rules);
        REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? "" : loaded.error()));
        ++maps;
        for (const auto& f : loaded.value().loaded.spec.figures) {
            land += f.on_land && !f.follows ? 1u : 0u;
            mules += f.follows ? 1u : 0u;
            guns += f.cannons;
        }
        if (e.path().filename() == "S01_06_01.sze") {
            auto ext = enhanced_mode_extensions();
            ext.ai_profiles = loaded.value().loaded.ai_profiles;
            auto made = World::create(loaded.value().loaded.spec, registry.types, cfg, rules, seams,
                                      serial_executor(), ext);
            REQUIRE_MESSAGE(made.ok(), (made.ok() ? "" : made.error()));
            sixth = std::move(made).value();
        }
    }
    CHECK(maps == 50);
    CHECK(land == 2317); // every SOLDAT record of the game
    CHECK(mules == 29);
    CHECK(guns > 1000);

    REQUIRE(sixth.has_value());
    auto& w = *sixth;
    REQUIRE(w.initialize_scripts().empty());
    run(w, 30);
    REQUIRE(w.mission().outcome(0) == nullptr);
    auto lost = reloaded(w, registry.types, seams);
    const PlayerId human{0};
    FigureId ship;
    for (const auto& f : w.figures().list.slots)
        if (f && f->owner == human && f->nav)
            ship = f->id;
    REQUIRE(ship.valid());
    // Landing in the area the script names wins.
    const auto& area = w.script().program->areas.at(0);
    ApplyResult landed;
    landed.status = Reject::OutOfRange;
    for (auto y = std::min(area.y0, area.y1) + 4; y < std::max(area.y0, area.y1) && !landed.ok(); y += 8)
        for (auto x = std::min(area.x0, area.x1) + 4; x < std::max(area.x0, area.x1) && !landed.ok();
             x += 8) {
            Access::relocate(w, ship, FixedPos{x * 256 + 128, y * 256 + 128});
            landed = w.apply(Command{human, make_disembark_scout_cmd({ship, x, y})});
        }
    REQUIRE(landed.ok());
    std::size_t marching = 0;
    for (const auto& f : w.figures().list.slots)
        if (f && f->owner == human && f->job == kJobSoldierPatrol)
            for (auto y = std::min(area.y0, area.y1) + 1; y < std::max(area.y0, area.y1); ++y)
                if (w.apply(Command{human, make_move_land_unit_cmd(
                                               {f->id, (area.x0 + area.x1) / 2, y})})
                        .ok()) {
                    ++marching;
                    break;
                }
    CHECK(marching > 0);
    for (int i = 0; i < 60 && w.mission().outcome(0) == nullptr; ++i)
        run(w, 5);
    REQUIRE(w.mission().outcome(0) != nullptr);
    CHECK(w.mission().outcome(0)->won);

    // Without mortars and gunners the mission is lost.
    std::vector<FigureId> gone;
    for (const auto& f : lost.figures().list.slots)
        if (f && f->owner == human && (f->kind == 711 || f->kind == 713))
            gone.push_back(f->id);
    CHECK_FALSE(gone.empty());
    for (auto id = gone.rbegin(); id != gone.rend(); ++id) // gunners after their guns
        (void)remove_figure(Access::figures(lost), *id);
    run(lost, 5);
    REQUIRE(lost.mission().outcome(0) != nullptr);
    CHECK_FALSE(lost.mission().outcome(0)->won);
}

TEST_CASE("mission: campaign mission 2 from its start to victory and to defeat (game files)") {
    const auto game = anno::test::game_dir();
    if (!game) {
        MESSAGE("skipped: ANNO1503_GAME_DIR not set");
        return;
    }
    std::filesystem::path file;
    for (const auto& e :
         std::filesystem::recursive_directory_iterator(anno::test::scenes_dir(*game)))
        if (e.path().filename() == "S01_02_01.sze")
            file = e.path();
    REQUIRE_FALSE(file.empty());
    std::ifstream in(file, std::ios::binary);
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in), {}};
    const auto registry =
        anno::sim_load::load_original_registry(*game, anno::sim_load::FigureEntries::Required);
    REQUIRE(registry.error.empty());
    const auto templates = anno::sim_load::scan_island_templates(*game);
    const SimConfig cfg;
    const auto rules = enhanced_mode_rules();
    auto loaded = anno::sim_load::load_scenario_with_context(bytes, file, *game, templates,
                                                             *registry.types, cfg, rules);
    REQUIRE(loaded.ok());
    auto ext = enhanced_mode_extensions();
    ext.ai_profiles = loaded.value().loaded.ai_profiles;
    const auto seams = enhanced_seams(cfg);
    auto made = World::create(loaded.value().loaded.spec, registry.types, cfg, rules, seams,
                              serial_executor(), ext);
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? "" : made.error()));
    auto w = std::move(made).value();
    REQUIRE(w.initialize_scripts().empty());
    const PlayerId human{0}, ally{1};
    constexpr GoodsId kIron = 36;
    const auto iron = [&] {
        for (GoodsId g = 1; g < registry.types->goods_table().size(); ++g)
            if (registry.types->goods_table()[g].name == "EISEN")
                return g;
        return kIron;
    }();

    // The human player owns nothing but the ship that comes over from mission 1.
    FigureId ship;
    std::map<std::uint32_t, int> crew;
    for (const auto& f : w.figures().list.slots)
        if (f && f->owner == human) {
            if (f->nav)
                ship = f->id;
            else
                ++crew[f->kind];
        }
    REQUIRE(ship.valid());
    CHECK(crew == std::map<std::uint32_t, int>{{701, 4}, {704, 4}, {717, 1}, {718, 1}});
    CHECK(w.mission().quests.size() == 3);
    run(w, 30);
    CHECK(w.mission().outcome(0) == nullptr);
    auto lost = reloaded(w, registry.types, seams);

    // The enemy's cities count one by one for "a city with", together for the whole amount.
    {
        std::int64_t most = 0, all = 0;
        for (const auto& island : w.islands())
            if (island)
                for (const auto& city : island->cities)
                    if (city && city->owner == PlayerId{2}) {
                        const auto n = residents_at_or_above(cfg, *registry.types, *city, 0);
                        most = std::max(most, n);
                        all += n;
                    }
        CHECK(most > 0);
        CHECK(all > most);
        auto runtime = prepare_script(
            script_test::source("SET A=FALSE;\nSET B=FALSE;\n"
                                "IF PLAYER \"ENEMY\" INHABITANTCOUNT \"ALL\" == " +
                                std::to_string(most) +
                                " THEN { A=TRUE; }\nIF PLAYER \"ENEMY\" INHABITANT_AMOUNT == " +
                                std::to_string(all) + " THEN { B=TRUE; }")
                .replace(std::string("[OBJECT_DEFINE]\n[AREA_DEFINE]\n[PLAYERMAPPER_DEFINE]\n").size(),
                         0, "\"ENEMY\" 2\n"),
            *registry.types, w.players(), cfg);
        REQUIRE_MESSAGE(runtime, (runtime ? "" : runtime.error()));
        MissionState state;
        AiProfileTable profiles;
        ScriptMission mission{state, profiles, cfg, true, {}};
        std::vector<SimEvent> events;
        for (std::uint32_t i = 0; i < 2; ++i)
            REQUIRE(advance_script(runtime.value(), Access::players(w), Access::timers(w),
                                   *registry.types, 250, &w.figures(), &w.settings(), &events, 0,
                                   w.islands(), &mission));
        CHECK(runtime.value().state.signals[1] == 1);
        CHECK(runtime.value().state.signals[2] == 1);
    }

    // The ship and what is on board are enough to found the first city.
    const auto founds = [&](const Island& island) {
        const auto x0 = island.tiles.x0(), y0 = island.tiles.y0();
        const auto x1 = x0 + static_cast<std::int32_t>(island.tiles.width());
        const auto y1 = y0 + static_cast<std::int32_t>(island.tiles.height());
        for (std::int32_t y = y0 + 8; y < y1 - 8; y += 3)
            for (std::int32_t x = x0 + 8; x < x1 - 8; x += 3)
                for (const auto [dx, dy] : {std::pair{6, 0}, {-6, 0}, {0, 6}, {0, -6}}) {
                    Access::relocate(lost, ship, FixedPos{(x + dx) * 256 + 128, (y + dy) * 256 + 128});
                    FoundCmd cmd;
                    cmd.ship = ship;
                    cmd.placement.type = TypeId{1302};
                    cmd.placement.x = x - 1;
                    cmd.placement.y = y - 1;
                    cmd.click_x = x;
                    cmd.click_y = y;
                    if (lost.apply(Command{human, cmd}).ok())
                        return true;
                }
        return false;
    };
    {
        const auto before = lost.save();
        bool founded = false;
        for (std::size_t i = 0; i < lost.islands().size() && !founded; ++i) {
            const auto& island = lost.islands()[i];
            if (island && std::none_of(island->cities.begin(), island->cities.end(),
                                       [](const auto& c) { return c.has_value(); }))
                founded = founds(*island);
        }
        CHECK(founded);
        run(lost, 5);
        CHECK(lost.mission().outcome(0) == nullptr);
        auto back = World::load(before, registry.types, seams);
        REQUIRE(back.ok());
        lost = std::move(back).value();
    }

    // Selling Covana 25 t of iron through the normal unload command.
    const Building* kontor = nullptr;
    for (const auto& island : w.islands())
        if (island)
            for (const auto& city : island->cities)
                if (city && city->owner == ally)
                    for (const auto& b :
                         city->index.lists[cfg.layout.roles.market_list].slots)
                        if (b && !kontor &&
                            std::binary_search(rules.cargo.warehouse_prodtypes.begin(),
                                               rules.cargo.warehouse_prodtypes.end(),
                                               registry.types->find(b->type)->prodtype))
                            kontor = &*b;
    REQUIRE(kontor != nullptr);
    const auto warehouse = kontor->id;
    const TileXY at{kontor->x, kontor->y};
    ApplyResult sale;
    sale.status = Reject::OutOfRange;
    for (int d = 1; d < 8 && !sale.ok(); ++d)
        for (const auto [dx, dy] : {std::pair{d, 0}, {-d, 0}, {0, d}, {0, -d}}) {
            Access::relocate(w, ship, FixedPos{(at.x + dx) * 256, (at.y + dy) * 256});
            find_figure(Access::figures(w), ship)->holds[0] = ShipHold{iron, 25u * 256u};
            sale = w.apply(Command{human, UnloadCmd{ship, warehouse, 0, iron, 25}});
            if (sale.ok())
                break;
        }
    REQUIRE(sale.ok());
    CHECK(w.mission().traded_tons(ally.v, human.v, iron) == 25);
    run(w, 5);
    const auto shown = [&](const World& world, const std::string& key) {
        return std::any_of(world.mission().quests.begin(), world.mission().quests.end(),
                           [&](const auto& q) { return q.key == key && q.shown; });
    };
    CHECK(shown(w, "SZENARIO02_100071"));
    CHECK_FALSE(shown(w, "SZENARIO02_100090"));

    // 13 citizens: one of Covana's houses becomes a citizens' house, and the city changes hands for
    // the count, then goes back.
    TypeId citizens;
    for (const auto& t : registry.types->types())
        if (house_group(cfg, t.prodtype) == 2u)
            citizens = t.id;
    REQUIRE(citizens.valid());
    for (auto& island : Access::islands(w))
        if (island)
            for (auto& city : island->cities)
                if (city && city->owner == ally) {
                    city->owner = human;
                    House* home = nullptr;
                    TypeId* type = nullptr;
                    for (auto& list : city->index.lists)
                        for (auto& b : list.slots)
                            if (b && !home && (home = std::get_if<House>(&b->payload)))
                                type = &b->type;
                    REQUIRE(home != nullptr);
                    const auto before = std::pair{*type, home->residents_64};
                    *type = citizens;
                    home->residents_64 = 13 * 64;
                    CHECK(residents_at_or_above(cfg, *registry.types, *city, 2) > 12);
                    std::vector<SimEvent> events;
                    ScriptMission mission{Access::extensions(w).mission,
                                          Access::extensions(w).ai_profiles, cfg, true, {}};
                    for (std::uint32_t i = 0; i < 12; ++i)
                        REQUIRE(advance_script(Access::script(w), Access::players(w),
                                               Access::timers(w), *registry.types, 250,
                                               &w.figures(), &w.settings(), &events, 0,
                                               w.islands(), &mission));
                    std::tie(*type, home->residents_64) = before;
                    city->owner = ally;
                }
    CHECK(shown(w, "SZENARIO02_100061"));
    CHECK(shown(w, "SZENARIO02_100090"));
    CHECK(w.mission().outcome(0) == nullptr);

    // Ramirez's capital falls: its last warehouse and market are gone, the city record stays.
    auto& capital = *Access::islands(w)[4]->cities[0];
    REQUIRE(city_stands(capital, cfg));
    for (std::size_t s = 0; s < capital.index.lists[cfg.layout.roles.market_list].slots.size(); ++s)
        if (capital.index.lists[cfg.layout.roles.market_list].slots[s])
            CHECK(Access::remove(w, BuildingKey{CityRef{IslandId{4}, CityNo{0}},
                                                cfg.layout.roles.market_list,
                                                static_cast<Slot>(s)}));
    run(w, 5);
    REQUIRE(w.mission().outcome(0) != nullptr);
    CHECK(w.mission().outcome(0)->won == 1);
    CHECK(shown(w, "SZENARIO02_100091"));

    // The other end: without ship and city the mission is lost.
    find_figure(Access::figures(lost), ship)->owner = PlayerId{31};
    run(lost, 5);
    REQUIRE(lost.mission().outcome(0) != nullptr);
    CHECK(lost.mission().outcome(0)->won == 0);
}
