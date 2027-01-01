// The script commands for the units, buildings and cities a mission names.
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>

#include <doctest/doctest.h>

#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/founding.hpp>
#include <anno/sim/ship.hpp>
#include <anno/sim/site_checks.hpp>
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

    World start(const std::string& name, const std::vector<CarriedUnit>& carried = {}) const {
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
        ext.mission.carried = carried;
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
void place(World& w, FigureId unit, FixedPos pos) {
    Figure& f = *find_figure(Access::figures(w), unit);
    const auto before = capture_figure_index_key(f);
    f.pos = pos;
    sync_figure_index(Access::figures(w), f, before);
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
    const auto owner = [&](const std::string& what) {
        return compiled("SET A=TRUE;\nIF OBJECT " + what + " THEN { A=FALSE; }\n").ok();
    };
    CHECK(owner("\"FORT\" OWNER == \"ME\""));
    CHECK_FALSE(owner("\"SHIP\" OWNER == \"ME\""));
    CHECK_FALSE(owner("\"FORT\" OWNER == \"NOBODY\""));
    CHECK_FALSE(owner("\"FORT\" OWNER == 1"));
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

TEST_CASE("takeover: mission 8, a scout builds over a main market and wins the castle "
          "(game files)") {
    const auto g = game();
    if (!g)
        return;
    auto w = g->start("S01_08_01.sze");
    run(w, 2);
    REQUIRE(w.mission().buildings.size() == 1);
    const auto castle = w.mission().buildings[0];
    REQUIRE(castle.valid());
    CHECK(w.mission().spares(castle));

    FigureId scout, ship;
    for (const auto& f : w.figures().list.slots) {
        if (f && f->owner == kHuman && Founding::is_landed_scout(*f) && !scout.valid())
            scout = f->id;
        if (f && f->owner == kHuman && f->nav && f->kind == 1506u && !f->holds.empty() &&
            f->holds[0].amount_88 > 0)
            ship = f->id;
    }
    REQUIRE(scout.valid());
    REQUIRE(ship.valid());
    const auto order = [&](const Body& body) {
        Command c;
        c.issuer = kHuman;
        c.body = body;
        const auto before = w.state_hash();
        const auto r = w.apply(c).status;
        if (r != Reject::None)
            CHECK(w.state_hash() == before); // a refusal changes nothing
        return r;
    };
    const auto load_of = [&](FigureId id) {
        std::uint64_t all = 0;
        for (const auto& h : find_figure(w.figures(), id)->holds)
            all += h.amount_88;
        return all;
    };
    // Loading needs a ship or warehouse in reach.
    CHECK(order(make_scout_cargo_cmd(scout, true)) == Reject::OutOfRange);
    place(w, scout, find_figure(w.figures(), ship)->pos);
    const auto together = load_of(ship);
    CHECK(order(make_scout_cargo_cmd(scout, true)) == Reject::None);
    CHECK(load_of(scout) > 0);
    CHECK(load_of(scout) + load_of(ship) == together);
    CHECK(order(make_scout_cargo_cmd(scout, false)) == Reject::None);
    CHECK(load_of(scout) == 0);
    CHECK(load_of(ship) == together);
    CHECK(order(make_scout_cargo_cmd(scout, true)) == Reject::None);

    // The main market nearest to the castle whose area holds it.
    auto& island = *Access::islands(w)[island_of(castle).v];
    const auto city_of = [&](BuildingId id) {
        return Access::islands(w)[island_of(castle).v]->cache.by_id.at(id).city.city;
    };
    const auto enemy = city_of(castle);
    Building* market = nullptr;
    std::size_t before = 0, markets = 0;
    const auto market_list = w.config().layout.roles.market_list;
    for (std::size_t l = 0; l < island.city(enemy)->index.lists.size(); ++l)
        for (auto& b : island.city(enemy)->index.lists[l].slots)
            if (b) {
                ++before;
                markets += l == market_list ? 1u : 0u;
                if (l == market_list && b->x == 205 && b->y == 221)
                    market = &*b;
            }
    REQUIRE(market != nullptr);
    CHECK(markets == 8);
    const auto market_id = market->id;
    FoundCmd found;
    found.ship = scout;
    found.placement.type = TypeId{Founding::kScoutMarket};
    found.placement.x = found.click_x = market->x;
    found.placement.y = found.click_y = market->y;
    CHECK(order(found) == Reject::OutOfRange);
    place(w, scout, {(market->x - 2) * 256, (market->y - 2) * 256});
    CHECK(order(found) == Reject::NotWeakened);
    market->byte0e = 20; // of 127
    const auto loaded = load_of(scout);
    CHECK_FALSE(outcome(w));
    REQUIRE(order(found) == Reject::None);

    CHECK(w.check_invariants() == "");
    CHECK(load_of(scout) < loaded);
    const auto mine = city_of(castle);
    CHECK(mine != enemy);
    CHECK(w.islands()[island_of(castle).v]->city(mine)->owner == kHuman);
    CHECK(w.islands()[island_of(castle).v]->find_building(market_id) == nullptr);
    const auto count = [&](CityNo no) {
        std::size_t n = 0;
        for (const auto& list : w.islands()[island_of(castle).v]->city(no)->index.lists)
            n += list.live();
        return n;
    };
    MESSAGE("taken with the castle: " << count(mine) << " of " << before << " buildings");
    CHECK(count(mine) + count(enemy) == before); // one market for the other
    CHECK(count(mine) > 2);
    w = g->reloaded(w);
    run(w, 3, [&] { return outcome(w).has_value(); });
    CHECK(outcome(w) == std::optional<bool>{true});
    // Both cities live on.
    run(w, 60);
    CHECK(w.check_invariants() == "");
}

TEST_CASE("takeover: a scout founds a settlement on free land from its load (game files)") {
    const auto g = game();
    if (!g)
        return;
    auto w = g->start("S01_08_01.sze");
    FigureId scout;
    for (const auto& f : w.figures().list.slots)
        if (f && f->owner == kHuman && Founding::is_landed_scout(*f))
            scout = f->id;
    REQUIRE(scout.valid());
    const auto& type = *w.types().find(TypeId{Founding::kScoutMarket});
    const auto at = find_figure(w.figures(), scout)->pos;
    const auto attempt = [&]() {
        Reject last = Reject::None;
        for (int dy = -8; dy <= 8; ++dy)
            for (int dx = -8; dx <= 8; ++dx) {
                FoundCmd f;
                f.ship = scout;
                f.click_x = at.x / 256 + dx;
                f.click_y = at.y / 256 + dy;
                const auto [fw, fh] = footprint(type, 0);
                const auto o = site::centred_origin(f.click_x, f.click_y, fw, fh);
                f.placement.type = type.id;
                f.placement.x = static_cast<std::int32_t>(o.x);
                f.placement.y = static_cast<std::int32_t>(o.y);
                Command c;
                c.issuer = kHuman;
                c.body = f;
                last = w.apply(c).status;
                if (last == Reject::None || last == Reject::CannotAfford)
                    return last;
            }
        return last;
    };
    CHECK(attempt() == Reject::CannotAfford); // an empty scout pays nothing
    for (const auto& cost : type.cost_goods)
        const_cast<Figure*>(find_figure(w.figures(), scout))
            ->holds.push_back({cost.goods, cost.amount_88});
    CHECK(attempt() == Reject::None);
    CHECK(w.check_invariants() == "");
    std::size_t cities = 0;
    for (const auto& i : w.islands())
        if (i)
            for (const auto& c : i->cities)
                cities += c && c->owner == kHuman ? 1u : 0u;
    CHECK(cities == 1);
    for (const auto& h : find_figure(w.figures(), scout)->holds)
        CHECK(h.amount_88 == 0);
    w = g->reloaded(w);
    run(w, 30);
    CHECK(w.check_invariants() == "");
}

TEST_CASE("campaign: the ships gathered at the end of mission 1 sail on in mission 2 (game files)") {
    const auto g = game();
    if (!g)
        return;
    auto w = g->start("S01_01_01.sze");
    run(w, 2);
    const auto add = [&](std::uint32_t kind, FigureId parent, std::optional<std::uint32_t> slot) {
        Figure f;
        f.id = FigureId{Access::ids(w).next_figure++};
        f.kind = kind;
        f.owner = kHuman;
        f.pos = FixedPos{970 * 256 + 128, 50 * 256 + 128};
        f.parent = parent;
        f.crew_slot = slot;
        f.stamp = static_cast<std::uint16_t>(Access::clock(w).tick());
        const auto id = f.id;
        const auto* type = g->types->find_figure_type(kind);
        REQUIRE(type != nullptr);
        if (type->nav) {
            f.nav = make_nav_motion(f.pos, f.stamp);
            f.nav->health = 77;
            f.cargo_88 = 1;
            f.holds.resize(type->nav->hold_count_a);
            const auto fill = [&](std::size_t hold, GoodsId goods, std::uint64_t tons) {
                f.holds.at(hold) = ShipHold{goods, tons * 256u};
            };
            fill(0, 42, 50); // wood
            fill(1, 41, 50); // tools
            fill(2, 41, 50);
            fill(3, 26, 50); // food
        } else {
            f.hp = 5;
        }
        REQUIRE(add_figure(Access::figures(w), std::move(f), w.config(), w.rules()) != kNoSlot);
        return id;
    };
    const auto ship = add(1501, {}, std::nullopt);
    for (std::uint32_t i = 0; i < 4; ++i) {
        add(701, ship, 2 * i);
        add(704, ship, 2 * i + 1);
    }
    const auto scout = add(717, ship, 8);
    add(718, scout, std::nullopt);
    signal(w, "PART1", false);
    signal(w, "PART4", true);
    CHECK(w.mission().carried.empty());
    run(w, 30, [&] { return outcome(w).has_value(); });
    REQUIRE(outcome(w) == true);
    CHECK(find_figure(w.figures(), ship) != nullptr); // playing on keeps it
    w = g->reloaded(w);
    const auto carried = w.mission().carried;
    REQUIRE(carried.size() == 11);
    CHECK(carried[0].kind == 1501);
    CHECK(carried[0].health == 77);
    CHECK(carried[10].kind == 718);
    CHECK(carried[carried[10].parent - 1].kind == 717);

    auto next = g->start("S01_02_01.sze", carried);
    run(next, 2);
    CHECK(next.check_invariants() == "");
    CHECK(next.mission().carried.empty());
    std::map<std::uint32_t, int> kinds;
    const Figure* landed = nullptr;
    for (const auto& f : next.figures().list.slots)
        if (f && f->owner == kHuman) {
            ++kinds[f->kind];
            if (f->nav)
                landed = &*f;
        }
    CHECK(kinds == std::map<std::uint32_t, int>{{701, 4}, {704, 4}, {717, 1}, {718, 1}, {1501, 1}});
    REQUIRE(landed != nullptr);
    CHECK(landed->nav->health == 77);
    CHECK(landed->cargo_88 == 1);
    CHECK(landed->holds == find_figure(w.figures(), ship)->holds);
    (void)g->reloaded(next);

    // Nonsense from a damaged profile: the mission starts with its usual ship.
    auto wrong = carried;
    wrong[0].kind = 999999;
    auto usual = g->start("S01_02_01.sze", wrong);
    run(usual, 2);
    CHECK(usual.check_invariants() == "");
    CHECK(std::any_of(usual.figures().list.slots.begin(), usual.figures().list.slots.end(),
                      [](const auto& f) { return f && f->owner == kHuman && f->nav; }));
}

TEST_CASE("trade routes: the ships of the missions sail them from the start (game files)") {
    const auto g = game();
    if (!g)
        return;
    struct Expected {
        const char* file;
        std::size_t running, paused;
    };
    // In mission 7 a paused ship; in mission 9 one of the 14 has a stop where nothing stands.
    for (const auto& [file, running, paused] :
         {Expected{"S01_03_01.sze", 3, 0}, Expected{"S01_07_01.sze", 3, 1},
          Expected{"S01_09_01.sze", 11, 1}, Expected{"S01_10_01.sze", 1, 0},
          Expected{"S01_12_01.sze", 1, 0}}) {
        INFO(std::string(file));
        auto w = g->start(file);
        std::vector<FigureId> ships;
        std::size_t waiting = 0;
        for (const auto& f : w.figures().list.slots) {
            if (!f || !f->freight.has_value())
                continue;
            if (f->freight->status == FreightStatus::Running)
                ships.push_back(f->id);
            else
                ++waiting;
        }
        CHECK(ships.size() == running);
        CHECK(waiting == paused);
        CHECK(w.check_invariants().empty());
        (void)g->reloaded(w);
        const auto under_way = [&](FigureId id) {
            const Figure* f = find_figure(w.figures(), id);
            return f != nullptr && f->freight.has_value() &&
                   (f->freight->stop_index > 0 || f->freight->completed_cycles > 0);
        };
        run(w, 300, [&] {
            // Ships are pushed apart in the harbours: that must leave a world that can be saved.
            const auto problem = w.check_invariants();
            INFO(problem);
            REQUIRE(problem.empty());
            return std::all_of(ships.begin(), ships.end(), under_way);
        });
        for (const auto id : ships) {
            const Figure* f = find_figure(w.figures(), id);
            REQUIRE(f != nullptr); // nobody sank it
            INFO("ship at ", f->pos.x >> 8, ",", f->pos.y >> 8);
            REQUIRE(f->freight.has_value());
            CHECK(f->freight->status == FreightStatus::Running);
            CHECK(static_cast<int>(f->freight->last_reject) == 0);
            CHECK(under_way(id));
        }
    }
}
