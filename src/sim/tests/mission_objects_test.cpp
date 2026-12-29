// The script commands for the units, buildings and cities a mission names.
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>

#include <doctest/doctest.h>

#include <anno/sim/enhanced_gameplay.hpp>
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
const PlayerId kHuman{0};

struct Game {
    std::filesystem::path dir;
    std::shared_ptr<const TypeRegistry> types;
    SimConfig cfg;
    Rules rules = enhanced_mode_rules();
    Seams seams = enhanced_seams(cfg);

    World start(const std::string& name) const {
        std::filesystem::path file;
        for (const auto& e :
             std::filesystem::recursive_directory_iterator(anno::test::scenes_dir(dir)))
            if (e.path().filename() == name)
                file = e.path();
        REQUIRE_FALSE(file.empty());
        std::ifstream in(file, std::ios::binary);
        const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in), {}};
        auto loaded = anno::sim_load::load_scenario_with_context(
            bytes, file, dir, anno::sim_load::scan_island_templates(dir), *types, cfg, rules);
        REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? "" : loaded.error()));
        auto ext = enhanced_mode_extensions();
        ext.ai_profiles = loaded.value().loaded.ai_profiles;
        auto made = World::create(loaded.value().loaded.spec, types, cfg, rules, seams,
                                  serial_executor(), ext);
        REQUIRE_MESSAGE(made.ok(), (made.ok() ? "" : made.error()));
        auto w = std::move(made).value();
        REQUIRE(w.initialize_scripts().empty());
        return w;
    }
    World reloaded(const World& w) const {
        auto r = World::load(w.save(), types, seams);
        REQUIRE_MESSAGE(r.ok(), (r.ok() ? "" : r.error()));
        CHECK(r.value().state_hash() == w.state_hash());
        CHECK(r.value().mission() == w.mission());
        return std::move(r).value();
    }
};
std::optional<Game> game() {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipped: ANNO1503_GAME_DIR not set");
        return std::nullopt;
    }
    Game g;
    g.dir = *dir;
    const auto registry =
        anno::sim_load::load_original_registry(*dir, anno::sim_load::FigureEntries::Required);
    REQUIRE(registry.error.empty());
    g.types = registry.types;
    return g;
}
void run(World& w, int seconds, const std::function<bool()>& until = {}) {
    for (int i = 0; i < seconds * 5 && !(until && until()); ++i) {
        w.advance(100);
        (void)w.drain_events();
    }
    REQUIRE_MESSAGE(!w.faulted(), w.fault());
}
std::optional<bool> outcome(const World& w) {
    const auto* o = w.mission().outcome(kHuman.v);
    return o ? std::optional<bool>{o->won != 0} : std::nullopt;
}
void signal(World& w, std::string_view name, bool value) {
    auto& script = Access::script(w);
    const auto& names = script.program->symbols;
    const auto at = std::find(names.begin(), names.end(), name);
    REQUIRE(at != names.end());
    script.state.signals[static_cast<std::size_t>(at - names.begin())] = value ? 1 : 0;
}
bool signal(const World& w, std::string_view name) {
    const auto& names = w.script().program->symbols;
    const auto at = std::find(names.begin(), names.end(), name);
    REQUIRE(at != names.end());
    return w.script().state.signals[static_cast<std::size_t>(at - names.begin())] != 0;
}
void tear_down(World& w, BuildingId id) {
    const auto& island = *w.islands()[island_of(id).v];
    REQUIRE(Access::remove(w, island.cache.by_id.at(id)));
}
} // namespace

TEST_CASE("mission objects: definitions and arguments are checked when the script is read") {
    const auto compiled = [](const std::string& kernel) {
        auto text = script_test::source(kernel);
        text.replace(0, std::string("[OBJECT_DEFINE]\n[AREA_DEFINE]\n").size(),
                     "[OBJECT_DEFINE]\nOBJECT_STADT \"TOWN\" 0\nOBJECT_FIGUR \"SHIP\" 4\n"
                     "OBJECT_ANLAGE \"FORT\" 10,20,2221\n[AREA_DEFINE]\n\"BAY\" 1,2,3,4\n");
        return compile_script(text, {});
    };
    const auto good = compiled("INITBLOCK(){ SET_UNIT_VISIBLE(\"ship\",FALSE); MOVE_UNIT(\"SHIP\",\"BAY\");"
                               " ASSIGN_OBJECT(\"SHIP\",\"OTHER\"); GOTO_SCREEN(\"SHIP\",2);"
                               " BEAMUP(\"BAY\"); }\n");
    REQUIRE_MESSAGE(good, (good ? "" : good.error().message));
    REQUIRE(good.value().unit_objects.size() == 1);
    CHECK(good.value().unit_objects[0].number == 4);
    REQUIRE(good.value().building_objects.size() == 1);
    CHECK(good.value().building_objects[0].x == 10);
    CHECK(good.value().building_objects[0].y == 20);
    const auto refused = [&](const std::string& call, const std::string& why) {
        CAPTURE(call);
        const auto p = compiled("INITBLOCK(){ " + call + "; }\n");
        REQUIRE_FALSE(p);
        CHECK(p.error().message.find(why) != std::string::npos);
    };
    refused("SET_UNIT_VISIBLE(\"FORT\",TRUE)", "unknown unit object");
    refused("MOVE_UNIT(\"SHIP\",\"NOWHERE\")", "unknown area");
    refused("ASSIGN_OBJECT(\"TOWN\",\"ME\")", "unknown unit object");
    refused("GOTO_SCREEN(\"SHIP\",4)", "zoom");
    refused("CHEAT(\"SHIP\",\"X\",5)", "unknown city object");
    refused("SETTRIBUTE(\"ME\",\"OTHER\",-1,\"CLEAR\",0,\"CLEAR\",0)", "SETTRIBUTE amount");
    // A building that changes hands is not known to the engine yet.
    CHECK_FALSE(compiled("SET A=TRUE;\nIF OBJECT \"FORT\" OWNER == \"ME\" THEN { A=FALSE; }\n"));
}

TEST_CASE("mission objects: the new lists are saved, older forms still load") {
    const auto bytes = [](MissionState m) {
        WriteArchive a;
        mission_fields(a, m);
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
    MissionState state;
    state.finish(0, true);
    const auto oldest = bytes(state);
    CHECK(read(oldest) == state);
    auto frozen = state;
    frozen.freeze(3, 1);
    CHECK(bytes(frozen).size() == oldest.size() + 16);
    CHECK(read(bytes(frozen)) == frozen);
    state.units = {FigureId{7}, FigureId{}};
    state.buildings = {BuildingId{9}};
    state.moves.push_back({FigureId{7}, 1, 2, 3, 4, 5});
    state.demand({1, 0, 500, 31, 20, 0, 0, 0});
    Figure f;
    f.id = FigureId{8};
    f.hp = 200;
    state.hidden.push_back(f);
    CHECK(read(bytes(state)) == state); // without a frozen city
    CHECK(state.leads(FigureId{7}));
    CHECK_FALSE(state.leads(FigureId{8}));
    REQUIRE(state.owed(PlayerId{0}, PlayerId{1}) != nullptr);
    CHECK_FALSE(state.paid_tribute(PlayerId{0}, PlayerId{1}));
    state.watches.push_back({FigureId{7}, 750});
    CHECK(read(bytes(state)) == state);
    CHECK(state.health_after(FigureId{7}, 1000, 200) == 800);
    CHECK(state.health_after(FigureId{7}, 1000, 900) == 100);
    CHECK(state.health_after(FigureId{7}, 1000, 5000) == 749); // first it gives up
    CHECK(state.health_after(FigureId{7}, 749, 5000) == 0);    // then it sinks
    CHECK(state.health_after(FigureId{8}, 1000, 5000) == 0);
    state.hidden.push_back(f);
    CHECK_FALSE(validate_mission_state(state).empty());
}

TEST_CASE("mission objects: mission 1, the girl appears, is brought home and may not die "
          "(game files)") {
    const auto g = game();
    if (!g)
        return;
    auto w = g->start("S01_01_01.sze");
    REQUIRE(w.mission().units.size() == 1);
    const auto girl = w.mission().units[0];
    CHECK(find_figure(w.figures(), girl) == nullptr);
    REQUIRE(w.mission().hidden_unit(girl) != nullptr);
    run(w, 20);
    CHECK_FALSE(outcome(w));
    w = g->reloaded(w);
    signal(w, "PART1", false);
    signal(w, "PART2", true);
    run(w, 10);
    REQUIRE(find_figure(w.figures(), girl) != nullptr);
    CHECK(w.mission().hidden.empty());
    CHECK(signal(w, "PART2"));
    CHECK(w.check_invariants().empty());
    auto dead = g->reloaded(w);

    // She walks like any unit of the player.
    const auto from = find_figure(w.figures(), girl)->pos;
    bool walks = false;
    for (int d = 2; d < 8 && !walks; ++d)
        for (const auto& [dx, dy] : {std::pair{d, 0}, {-d, 0}, {0, d}, {0, -d}})
            walks = walks || w.apply(Command{kHuman, make_move_land_unit_cmd({girl, from.x / 256 + dx,
                                                                     from.y / 256 + dy})})
                                 .ok();
    CHECK(walks);
    run(w, 10);
    CHECK(find_figure(w.figures(), girl)->pos != from);

    {
        // A ship next to her takes her aboard.
        auto trip = g->reloaded(w);
        FigureId ship;
        for (const auto& f : trip.figures().list.slots)
            if (f && f->owner == kHuman && f->nav)
                ship = f->id;
        REQUIRE(ship.valid());
        Access::relocate(trip, ship, find_figure(trip.figures(), girl)->pos);
        for (int i = 0; i < 2 && !find_figure(trip.figures(), girl)->parent.valid(); ++i)
            (void)trip.apply(Command{kHuman, make_disembark_scout_cmd({ship, 0, 0})});
        CHECK(find_figure(trip.figures(), girl)->parent == ship);
    }

    const auto& area = w.script().program->areas[1];
    auto* f = find_figure(Access::figures(w), girl);
    const auto before = capture_figure_index_key(*f);
    f->pos = FixedPos{(area.x0 + area.x1) * 128, (area.y0 + area.y1) * 128};
    f->transport.route.clear();
    sync_figure_index(Access::figures(w), *f, before);
    run(w, 10);
    CHECK(signal(w, "PART3"));
    CHECK(find_figure(w.figures(), girl) == nullptr); // hidden again
    CHECK_FALSE(outcome(w));

    REQUIRE(remove_figure(Access::figures(dead), girl));
    run(dead, 10);
    CHECK(outcome(dead) == false);
}

TEST_CASE("mission objects: mission 4, two tributes and a fort (game files)") {
    const auto g = game();
    if (!g)
        return;
    auto w = g->start("S01_04_01.sze");
    REQUIRE(w.mission().buildings.size() == 1);
    REQUIRE(w.mission().buildings[0].valid());
    const PlayerId gold_lord{1}, spice_lord{2};
    const auto* gold = w.mission().owed(kHuman, gold_lord);
    REQUIRE(gold != nullptr);
    CHECK(gold->gold == 10000);
    const auto* spice = w.mission().owed(kHuman, spice_lord);
    REQUIRE(spice != nullptr);
    CHECK(spice->tons_a == 50);
    const auto good = spice->goods_a;
    const auto pay = [&](PlayerId to) {
        return w.apply(Command{kHuman, make_diplomacy_cmd({to, DiplomacyKind::PayTribute, 0})});
    };
    auto& human = *Access::players(w).find(kHuman);
    human.money = 9999;
    CHECK(pay(gold_lord).status == Reject::CannotAfford);
    CHECK(human.money == 9999);
    human.money = 12000;
    CHECK(pay(gold_lord).ok());
    CHECK(human.money == 2000);
    CHECK_FALSE(pay(gold_lord).ok()); // once is enough
    CHECK_FALSE(pay(spice_lord).ok());
    CHECK_FALSE(pay(PlayerId{3}).ok());
    // The player has no city at the start; one of the others' stands in for it.
    City* city = nullptr;
    for (auto& island : Access::islands(w))
        if (island)
            for (auto& c : island->cities)
                if (c && c->owner == PlayerId{3} && !city)
                    city = &*c;
    REQUIRE(city != nullptr);
    city->owner = kHuman;
    city->stock.stock[good] = 60 * 256;
    CHECK(pay(spice_lord).ok());
    CHECK(city->stock.stock[good] == 10 * 256);
    city->owner = PlayerId{3};
    run(w, 10);
    CHECK(signal(w, "TASK_1"));
    CHECK(signal(w, "TASK_2"));
    CHECK_FALSE(signal(w, "TASK_3"));
    CHECK_FALSE(outcome(w));
    w = g->reloaded(w);
    tear_down(w, w.mission().buildings[0]);
    run(w, 10);
    CHECK(outcome(w) == true);
}

TEST_CASE("mission objects: missions 5, 9 and 12 read their cities and castles (game files)") {
    const auto g = game();
    if (!g)
        return;
    {
        auto w = g->start("S01_05_01.sze");
        run(w, 10);
        CHECK_FALSE(outcome(w));
        const auto town = w.script().program->city_objects.at(0);
        auto& city = *Access::islands(w)[town.island.v]->cities[town.city.v];
        const auto& goods = g->types->goods_table();
        const auto id = [&](std::string_view name) {
            return static_cast<GoodsId>(
                std::find_if(goods.begin(), goods.end(),
                             [&](const auto& e) { return e.name == name; }) -
                goods.begin());
        };
        const auto rope = id("SEILE"), food = id("NAHRUNG");
        REQUIRE(rope < goods.size());
        REQUIRE(food < goods.size());
        CHECK_FALSE(signal(w, "TEIL1"));
        city.stock.capacity = std::max(city.stock.capacity, 60u * 256u);
        const auto ropes = city.stock.stock[rope];
        city.stock.stock[food] = 60 * 256;
        run(w, 5);
        CHECK(signal(w, "TEIL1"));
        CHECK(city.stock.stock[rope] == std::min(ropes + 50u * 256u, city.stock.capacity));
        CHECK_FALSE(signal(w, "TEIL2_1A"));
        REQUIRE(find_figure(w.figures(), w.mission().units.at(0)) != nullptr);
    }
    {
        auto w = g->start("S01_09_01.sze");
        run(w, 10);
        CHECK_FALSE(outcome(w));
    }
    {
        auto w = g->start("S01_12_01.sze");
        const auto castles = w.mission().buildings;
        REQUIRE(castles.size() == 21);
        auto sorted = castles;
        std::sort(sorted.begin(), sorted.end());
        CHECK(std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end()); // 21 different ones
        CHECK(std::all_of(castles.begin(), castles.end(), [](auto id) { return id.valid(); }));
        for (std::size_t i = 0; i + 1 < castles.size(); ++i)
            tear_down(w, castles[i]);
        run(w, 5);
        CHECK_FALSE(outcome(w));
        tear_down(w, castles.back());
        run(w, 5);
        CHECK(outcome(w) == true);
    }
}

TEST_CASE("mission objects: mission 11, the flagship sails its course and escapes or gives up "
          "(game files)") {
    const auto g = game();
    if (!g)
        return;
    auto w = g->start("S01_11_01.sze");
    const auto ship = w.mission().units.at(0);
    REQUIRE(ship.valid());
    CHECK(w.mission().leads(ship));
    // The computer player's own orders for it are left out, the script's are carried out.
    run(w, 900, [&] { return signal(w, "WP01_HIT"); });
    REQUIRE(signal(w, "WP01_HIT"));
    CHECK_FALSE(outcome(w));
    auto hurt = g->reloaded(w);
    find_figure(Access::figures(hurt), ship)->nav->health = 740;
    run(hurt, 5);
    CHECK(outcome(hurt) == true);
    // The whole fleet in pursuit: heavy fire makes it give up, not sink.
    auto chase = g->start("S01_11_01.sze");
    for (int i = 0; i < 3000 && !outcome(chase); ++i) {
        const auto* prey = find_figure(chase.figures(), ship);
        if (prey != nullptr && i % 15 == 0) {
            std::vector<FigureId> fleet;
            for (const auto& f : chase.figures().list.slots)
                if (f && f->owner == kHuman && f->nav)
                    fleet.push_back(f->id);
            const auto to = prey->pos;
            for (std::size_t k = 0; k < fleet.size(); ++k)
                (void)chase.apply(Command{
                    kHuman, MoveCmd{fleet[k], to.x + (k % 2 == 0 ? 3 : -3) * 256,
                                    to.y + (static_cast<int>(k % 4) - 2) * 512}});
        }
        chase.advance(100);
        (void)chase.drain_events();
    }
    CHECK(outcome(chase) == true);
    run(w, 3600, [&] { return outcome(w).has_value(); });
    CHECK(signal(w, "WP06_HIT"));
    CHECK(outcome(w) == false);
    CHECK(w.check_invariants().empty());
}

TEST_CASE("mission objects: a ship is hidden with its crew and given to another player "
          "(game files)") {
    const auto g = game();
    if (!g)
        return;
    auto w = g->start("S01_06_01.sze"); // its ship carries soldiers
    FigureId ship;
    for (const auto& f : w.figures().list.slots)
        if (f && f->owner == kHuman && f->nav)
            ship = f->id;
    REQUIRE(ship.valid());
    const auto count = [&](const auto& range, PlayerId owner) {
        std::size_t n = 0;
        for (const auto& f : w.figures().list.slots)
            n += f && f->owner == owner ? 1u : 0u;
        for (const auto& f : range)
            n += f.owner == owner ? 1u : 0u;
        return n;
    };
    const auto all = count(w.mission().hidden, kHuman);
    REQUIRE(all > 1);
    auto& script = Access::script(w);
    auto text = script_test::source(
        "SET HIDE=TRUE;\nSET SHOW=FALSE;\n"
        "IF HIDE THEN { HIDE=FALSE; SET_UNIT_VISIBLE(\"SHIP\",FALSE); ASSIGN_OBJECT(\"SHIP\",\"OTHER\"); }\n"
        "IF SHOW THEN { SHOW=FALSE; SET_UNIT_VISIBLE(\"SHIP\",TRUE); }\n");
    text.replace(0, std::string("[OBJECT_DEFINE]\n").size(),
                 "[OBJECT_DEFINE]\nOBJECT_FIGUR \"SHIP\" 0\n");
    auto made = prepare_script(text, *g->types, w.players(), w.config());
    REQUIRE_MESSAGE(made, (made ? "" : made.error()));
    script = std::move(made).value();
    Access::extensions(w).mission = {};
    Access::extensions(w).mission.units = {ship};
    run(w, 3);
    CHECK(find_figure(w.figures(), ship) == nullptr);
    CHECK(w.mission().hidden.size() > 1);
    CHECK(count(w.mission().hidden, kHuman) == all - w.mission().hidden.size());
    CHECK(w.check_invariants().empty());
    std::vector<FigureId> hidden;
    for (const auto& f : w.mission().hidden)
        hidden.push_back(f.id);
    w = g->reloaded(w);
    signal(w, "SHOW", true);
    run(w, 3);
    CHECK(w.mission().hidden.empty());
    REQUIRE(find_figure(w.figures(), ship) != nullptr);
    CHECK(find_figure(w.figures(), ship)->owner == PlayerId{1});
    for (const auto id : hidden) {
        const auto* f = find_figure(w.figures(), id);
        REQUIRE(f != nullptr);
        CHECK(f->owner == PlayerId{1});
        CHECK((f->parent.valid() || id == ship));
    }
    CHECK(w.check_invariants().empty());
    (void)g->reloaded(w);
}
