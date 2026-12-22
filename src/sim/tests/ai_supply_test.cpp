// The supply routes between a computer player's own cities in the improved mode (AI-LOG-4).
#include <vector>

#include <doctest/doctest.h>

#include <anno/sim/ai_supply.hpp>
#include <anno/sim/tick.hpp>

#include "../src/ai_internal.hpp"
#include "freight_helpers.hpp"
#include "slice_helpers.hpp"

namespace {

namespace sim = anno::sim;

constexpr sim::GoodsId kFood = 26, kCloth = 33, kTools = 41;
constexpr std::uint32_t kMax = 4u;
// 40 t a trip, 20 tiles a minute.
constexpr sim::AiSupplyShip kShip{40u * 256u, 20u * 256u, 4u};

} // namespace

TEST_CASE("AI docks: a distant ship's order blocks the same tiles as its hull") {
    namespace ft = freight_test;
    auto world = ft::make();
    const auto& island = *world.islands()[0];
    const auto& city = *island.cities[0];
    const auto* wh = island.find_building(ft::warehouse(world));
    REQUIRE(wh != nullptr);
    const auto* type = world.types().find(wh->type);
    REQUIRE(type != nullptr);
    const sim::WorldTileSource water(world);
    const slice_test::Tick tick(world, 500);
    const sim::FixedPos preferred{95 * 256 + 128, 108 * 256 + 128};
    auto choose = [&](sim::FigureId ignore = {}) {
        return sim::ai_detail::find_kontor_water_dock(island, city, *wh, *type, water, tick.ctx,
                                                       preferred, true, &world.figures(), ignore);
    };
    const auto clear = choose(ft::ship_id);
    REQUIRE(clear == sim::TileXY{95, 108});
    sim::WorldTestAccess::relocate(world, ft::ship_id, preferred);
    const auto blocked = choose();
    REQUIRE(blocked.has_value());
    CHECK(blocked != clear);
    sim::WorldTestAccess::relocate(world, ft::ship_id, {300 * 256, 200 * 256});
    CHECK(choose() == clear);
    auto& ship = ft::ship(world);
    auto& order = ship.nav->order.emplace();
    order.target_x_q8 = preferred.x;
    order.target_y_q8 = preferred.y;
    CHECK(choose() == blocked);
    CHECK(choose(ft::ship_id) == clear);
    ship.state_word |= sim::kShipOnStocksState;
    CHECK(choose() == clear);
}

TEST_CASE("AI supply: ships per route from the demand over a round trip") {
    // 2 t a minute over 100 tiles: a round trip of 10 minutes uses 20 t, one ship of 40 t.
    CHECK(sim::ai_supply_ships(2u * 256u, 100u, kShip, kMax) == 1u);
    // 10 t a minute: 100 t a round trip, three ships.
    CHECK(sim::ai_supply_ships(10u * 256u, 100u, kShip, kMax) == 3u);
    // Never more than the cap, never fewer than one.
    CHECK(sim::ai_supply_ships(100u * 256u, 400u, kShip, kMax) == kMax);
    CHECK(sim::ai_supply_ships(0u, 100u, kShip, kMax) == 1u);
    CHECK(sim::ai_supply_ships(256u, 10u, sim::AiSupplyShip{}, kMax) == 1u);
    CHECK(sim::ai_supply_ships(256u, 10u, kShip, 0u) == 0u);
}

TEST_CASE("AI supply: the nearest city with the good to spare, the emergencies first") {
    // City 0 lacks cloth and food; city 1 (near) and city 2 (far) have cloth, city 2 has food.
    const std::vector<sim::AiSupplyCity> cities = {
        {0, 0, {}},
        {30, 0, {kCloth}},
        {200, 0, {kCloth, kFood}},
    };
    std::vector<sim::AiSupplyNeed> needs = {{0, kCloth, 256u, false}, {0, kFood, 256u, false}};
    auto r = sim::ai_next_supply_route(cities, needs, {}, kShip, kMax);
    REQUIRE(r.has_value());
    CHECK(*r == sim::AiSupplyRoute{1u, 0u, kCloth});
    // Food running out goes first, whatever the order of the needs.
    needs[1].emergency = true;
    r = sim::ai_next_supply_route(cities, needs, {}, kShip, kMax);
    REQUIRE(r.has_value());
    CHECK(*r == sim::AiSupplyRoute{2u, 0u, kFood});
    // Ties go to the lower index.
    const std::vector<sim::AiSupplyCity> twins = {{0, 0, {}}, {10, 0, {kTools}}, {0, 10, {kTools}}};
    const std::vector<sim::AiSupplyNeed> tools = {{0, kTools, 256u, false}};
    r = sim::ai_next_supply_route(twins, tools, {}, kShip, kMax);
    REQUIRE(r.has_value());
    CHECK(r->from == 1u);
}

TEST_CASE("AI supply: enough ships per need, and no good shuttling between two cities") {
    const std::vector<sim::AiSupplyCity> cities = {{0, 0, {}}, {100, 0, {kCloth}}};
    // 10 t a minute over 100 tiles wants three ships.
    const std::vector<sim::AiSupplyNeed> needs = {{0, kCloth, 10u * 256u, false}};
    std::vector<sim::AiSupplyRoute> running = {{1, 0, kCloth}, {1, 0, kCloth}};
    auto r = sim::ai_next_supply_route(cities, needs, running, kShip, kMax);
    REQUIRE(r.has_value());
    CHECK(*r == sim::AiSupplyRoute{1u, 0u, kCloth});
    running.push_back({1, 0, kCloth});
    CHECK_FALSE(sim::ai_next_supply_route(cities, needs, running, kShip, kMax).has_value());

    // A route already takes cloth from city 0 to city 1: city 1 does not send it back.
    const std::vector<sim::AiSupplyRoute> other_way = {{0, 1, kCloth}};
    CHECK_FALSE(sim::ai_next_supply_route(cities, needs, other_way, kShip, kMax).has_value());

    // Nobody has the good to spare, or the need names no city: no route.
    const std::vector<sim::AiSupplyNeed> food = {{0, kFood, 256u, true}, {7, kCloth, 256u, false}};
    CHECK_FALSE(sim::ai_next_supply_route(cities, food, {}, kShip, kMax).has_value());
}

TEST_CASE("AI supply: the fleet a player keeps") {
    // One trader a route plus the spare ones; a guard a city, never fewer than the original count.
    auto t = sim::ai_fleet_target(3u, 2u, 1u, false, 2u, 6u, 4u);
    CHECK(t.traders == 4u);
    CHECK(t.warships == 3u);
    t = sim::ai_fleet_target(6u, 9u, 2u, false, 2u, 6u, 4u);
    CHECK(t.traders == 6u);
    CHECK(t.warships == 4u);
    CHECK(sim::ai_fleet_target(1u, 0u, 3u, false, 2u, 6u, 4u).warships == 3u);
    // A player that keeps no warships keeps none; in debt no new ship at all.
    CHECK(sim::ai_fleet_target(5u, 0u, 0u, false, 2u, 6u, 4u).warships == 0u);
    t = sim::ai_fleet_target(5u, 3u, 2u, true, 2u, 6u, 4u);
    CHECK(t.traders == 0u);
    CHECK(t.warships == 0u);
}

TEST_CASE("AI supply: multi-good consolidation and return construction backhaul") {
    constexpr sim::GoodsId kWood = 42, kBricks = 43, kSpices = 31, kTobacco = 30;
    // City 0 (capital) has surplus Wood & Bricks and needs Spices, Tobacco, and Food;
    // City 1 (colony) has surplus Spices, Tobacco, and Food and needs Wood & Bricks backhaul.
    const std::vector<sim::AiSupplyCity> cities = {
        {0, 0, {kWood, kBricks}},
        {40, 0, {kSpices, kTobacco, kFood}},
    };
    const std::vector<sim::AiSupplyNeed> needs = {
        {0, kSpices, 256u, false}, {0, kTobacco, 256u, false}, {0, kFood, 256u, true},
        {1, kWood, 256u, false},   {1, kBricks, 256u, false},
    };
    const auto plan = sim::ai_plan_multi_route(cities, needs, {}, kShip, kMax, 4u, 2u);
    REQUIRE(plan.has_value());
    CHECK(plan->from == 1u);
    CHECK(plan->to == 0u);
    // Emergency Food comes first, followed by Spices and Tobacco on the same route.
    REQUIRE(plan->forward.size() == 3u);
    CHECK(plan->forward[0] == kFood);
    CHECK(plan->forward[1] == kSpices);
    CHECK(plan->forward[2] == kTobacco);
    // Return backhaul brings Wood & Bricks back to the colony on the same ship!
    REQUIRE(plan->backhaul.size() == 2u);
    CHECK(plan->backhaul[0] == kWood);
    CHECK(plan->backhaul[1] == kBricks);

    // Respects ship hold cap (2-hold small trader packs at most 2 forward and 2 backhaul).
    const auto small_plan = sim::ai_plan_multi_route(cities, needs, {}, kShip, kMax, 2u, 1u);
    REQUIRE(small_plan.has_value());
    CHECK(small_plan->forward.size() == 2u);
    CHECK(small_plan->backhaul.size() == 1u);
}

TEST_CASE("AI supply: one or eight holds, aggregate and repeated orders deliver the same cargo") {
    namespace ft = freight_test;
    for (const unsigned holds : {1u, 8u}) {
        for (const bool repeated : {false, true}) {
            CAPTURE(holds);
            CAPTURE(repeated);
            ft::Setup setup;
            const auto payload = holds * 50u;
            setup.cargo_holds = holds;
            setup.initial_holds.resize(holds);
            setup.store_capacity = payload * sim::kTon;
            setup.stock = {{ft::goods, setup.store_capacity}};
            auto world = ft::make_with(setup);
            auto route = ft::route(world);
            const auto* type = world.types().find_figure_type(ft::ship_kind);
            REQUIRE(type != nullptr);
            const auto spec = sim::ai_supply_ship(*type, ft::ship(world).holds.size());
            CHECK(spec.capacity_88 == setup.store_capacity);
            const std::vector<sim::AiSupplyCity> cities{{98, 110, {ft::goods}}, {178, 110, {}}};
            const std::vector<sim::AiSupplyNeed> needs{{1, ft::goods, sim::kTon, false}};
            const auto plan = sim::ai_plan_multi_route(cities, needs, {}, spec, kMax, 4u, 2u);
            REQUIRE(plan);
            REQUIRE(
                sim::ai_pack_supply(*plan, spec, cities, needs, route.stops[0], route.stops[1]));
            for (auto& stop : route.stops) {
                REQUIRE(stop.actions.size() == 1u);
                CHECK(stop.actions.front().tons == payload);
                if (repeated) {
                    auto slot = stop.actions.front();
                    slot.tons = 50u;
                    stop.actions.assign(holds, slot);
                }
            }
            REQUIRE(ft::apply(world, route).ok());
            const auto& stops = ft::live_route(world).stops;
            CHECK(stops[0].actions.front().tons == payload);
            if (repeated && holds > 1u) {
                REQUIRE(stops[0].actions.size() == holds);
                CHECK(stops[0].actions.back().tons == 0u);
            }
            std::vector<sim::AiSupplyRoute> services;
            sim::ai_record_supply(services, spec, 0, 1, stops[0], stops[1]);
            REQUIRE(services.size() == 1u);
            CHECK(services[0].rate_88 == payload * spec.tiles_per_minute_88 / 160u);
            for (unsigned i = 0; i < 1000 && ft::live_route(world).completed_cycles == 0; ++i) {
                world.advance(1000);
            }
            REQUIRE(ft::live_route(world).completed_cycles != 0u);
            CHECK(world.islands()[0]->cities[0]->stock.stock[ft::goods] == 0u);
            CHECK(world.islands()[1]->cities[0]->stock.stock[ft::goods] == setup.store_capacity);
            for (const auto& hold : ft::ship(world).holds) {
                CHECK(hold.amount_88 == 0u);
            }
            CHECK(world.check_invariants().empty());
        }
    }
}

TEST_CASE("AI supply: respect both hold limits and reject unusable cargo space") {
    sim::FigureType type;
    type.nav.emplace();
    type.capacity_88 = 50u * sim::kTon + sim::kTon / 2u;
    type.nav->hold_count_a = 3u;
    CHECK(sim::ai_supply_ship(type, 2u).capacity_88 == 100u * sim::kTon);
    CHECK(sim::ai_supply_ship(type, 8u).capacity_88 == 150u * sim::kTon);
    const std::vector<sim::AiSupplyCity> cities{{0, 0, {kFood}}, {10, 0, {}}};
    const std::vector<sim::AiSupplyNeed> needs{{1, kFood, sim::kTon, true}};
    auto verify = [&](std::size_t count) {
        const auto unusable = sim::ai_supply_ship(type, count);
        CHECK(unusable.capacity_88 == 0u);
        CHECK_FALSE(sim::ai_plan_multi_route(cities, needs, {}, unusable, kMax, 4, 2));
    };
    verify(0u);
    type.nav->hold_count_a = 0u;
    verify(8u);
    type.nav->hold_count_a = 8u;
    type.capacity_88 = sim::kTon - 1u;
    verify(8u);
    type.capacity_88 = sim::kTon;
    type.nav.reset();
    verify(8u);
}

TEST_CASE("AI supply: mixed legs allocate whole holds, reserve stock and cap project deliveries") {
    using D = sim::FreightDirection;
    constexpr sim::GoodsId wood = 42u, bricks = 43u, tobacco = 30u;
    const sim::AiSupplyShip ship{400u * sim::kTon, 20u * sim::kTon, 8u};
    std::vector<sim::AiSupplyCity> cities{{0, 0, {kFood, kCloth, tobacco}},
                                          {100, 0, {wood, bricks}, {{wood, 7u}}}};
    std::vector<sim::AiSupplyNeed> needs{{1, kFood, sim::kTon, true},
                                         {1, kCloth, sim::kTon, false},
                                         {1, tobacco, sim::kTon, false},
                                         {0, wood, sim::kTon, false, 12u, true},
                                         {0, bricks, sim::kTon, false, 21u, true}};
    const auto plan = sim::ai_plan_multi_route(cities, needs, {}, ship, kMax, 4u, 2u);
    REQUIRE(plan);
    sim::FreightStop a, b;
    b.dock_x_q8 = 100 * 256;
    REQUIRE(sim::ai_pack_supply(*plan, ship, cities, needs, a, b));
    REQUIRE(a.actions.size() == 5u);
    REQUIRE(b.actions.size() == 5u);
    CHECK(a.actions[0] == sim::FreightAction{D::UnloadAmount, wood, 7});
    CHECK(a.actions[1] == sim::FreightAction{D::UnloadAmount, bricks, 21});
    CHECK(a.actions[2] == sim::FreightAction{D::LoadTarget, kFood, 150});
    CHECK(a.actions[3] == sim::FreightAction{D::LoadTarget, kCloth, 150});
    CHECK(a.actions[4] == sim::FreightAction{D::LoadTarget, tobacco, 100});
    CHECK(b.actions[0] == sim::FreightAction{D::UnloadAmount, kFood, 150});
    CHECK(b.actions[1] == sim::FreightAction{D::UnloadAmount, kCloth, 150});
    CHECK(b.actions[2] == sim::FreightAction{D::UnloadAmount, tobacco, 100});
    CHECK(b.actions[3] == sim::FreightAction{D::LoadTarget, wood, 7});
    CHECK(b.actions[4] == sim::FreightAction{D::LoadTarget, bricks, 21});
    std::vector<sim::AiSupplyRoute> running;
    sim::ai_record_supply(running, ship, 0, 1, a, b);
    // One hull carries 10 tons of tobacco and only 0.7 tons of wood a minute.
    // The construction request awaits this vessel, even if a rate estimate would call for two.
    CHECK_FALSE(sim::ai_next_supply_route(cities, needs, running, ship, kMax));
    needs[2].demand_88 = 11u * sim::kTon;
    const auto second = sim::ai_next_supply_route(cities, needs, running, ship, kMax);
    REQUIRE(second);
    CHECK(second->good == tobacco);
    // One capped order uses one hold, so the two other goods can use four and three.
    needs[1].limit_tons = 21u;
    REQUIRE(sim::ai_pack_supply(*plan, ship, cities, needs, a, b));
    CHECK(a.actions[2].tons == 200u);
    CHECK(a.actions[3].tons == 21u);
    CHECK(a.actions[4].tons == 150u);
}

TEST_CASE("AI supply: an unpaired load blocks space without supplying the destination") {
    using D = sim::FreightDirection;
    sim::FreightStop a, b;
    b.dock_x_q8 = 100 * 256;
    a.actions = {
        {D::LoadTarget, kFood, 10}, {D::LoadTarget, kCloth, 30}, {D::LoadTarget, kTools, 20}};
    b.actions = {{D::UnloadAmount, kCloth, 12}, {D::UnloadAmount, kTools, 20}};
    std::vector<sim::AiSupplyRoute> running;
    sim::ai_record_supply(running, kShip, 0u, 1u, a, b);
    REQUIRE(running.size() == 1u);
    CHECK(running[0].good == kCloth);
    CHECK(running[0].rate_88 == 12u * sim::kTon / 10u);
}

TEST_CASE("AI supply: two building projects cannot spend the same stock") {
    std::vector<sim::AiSupplyCity> cities{{0, 0, {kTools}}, {5, 0, {}}, {10, 0, {}}};
    const std::vector<sim::AiSupplyNeed> needs{{1, kTools, sim::kTon, false, 8u, true},
                                               {2, kTools, sim::kTon, false, 10u, true}};
    const std::vector<sim::AiSupplyRoute> orders{{0, 1, kTools, 1u}};
    CHECK_FALSE(sim::ai_next_supply_route(cities, needs, orders, kShip, kMax));
    cities.push_back({100, 0, {kTools}});
    const auto plan = sim::ai_next_supply_route(cities, needs, orders, kShip, kMax);
    REQUIRE(plan);
    CHECK(*plan == sim::AiSupplyRoute{3, 2, kTools});
}

TEST_CASE("AI supply: release completed construction shuttles, protect cargo and human routes") {
    namespace ft = freight_test;
    namespace ai = sim::ai_detail;
    ft::Setup setup;
    // Both outposts already have their starting wood. No further wood shipment is due.
    constexpr sim::GoodsId wood = 42u, bricks = 43u;
    setup.stock = {{wood, 45u * sim::kTon}, {kTools, 46u * sim::kTon}, {bricks, 48u * sim::kTon}};
    setup.destination_stock = {
        {wood, 33u * sim::kTon}, {kTools, 22u * sim::kTon}, {bricks, 3u * sim::kTon}};
    auto w = ft::make_with(setup);
    auto route = ft::route(w);
    REQUIRE(ft::apply(w, route).ok());
    const auto inherited = ft::live_route(w);
    const auto* owner = w.players().find(sim::PlayerId{0u});
    REQUIRE(owner != nullptr);
    auto player = *owner;
    sim::GlobalDraw draw(sim::WorldTestAccess::rng(w));
    sim::TickContext tc{0u,
                        0u,
                        w.config(),
                        w.rules(),
                        w.settings(),
                        w.types(),
                        sim::PlayersView(w.players()),
                        sim::IslandsView(w.islands()),
                        draw,
                        w.seams()};
    tc.ai_improved = true;
    const sim::WorldTileSource water(w, sim::ship_route_terrain_options());
    std::vector<ai::CityCensus> cities(2);
    for (unsigned i = 0; i < cities.size(); ++i) {
        auto& cc = cities[i];
        cc.ref = {sim::IslandId{i}, sim::CityNo{0}};
        cc.island = &*w.islands()[i];
        cc.city = &*cc.island->cities[0];
        cc.kontor = w.building_at(cc.ref, 100 + 80 * static_cast<int>(i), 108);
        REQUIRE(cc.kontor != nullptr);
    }
    auto& hull = ft::ship(w);
    const std::vector<const sim::Figure*> ships{&hull};
    std::vector<sim::Command> orders;
    auto run = [&] {
        return ai::run_supply_routes(tc, water, player, cities, ships, nullptr, orders, nullptr);
    };
    player.flags_a0 |= 0x80000000u;
    CHECK_FALSE(run());
    CHECK(orders.empty());
    CHECK(ft::live_route(w) == inherited);
    player.flags_a0 &= ~0x80000000u;
    hull.holds[0] = {ft::goods, sim::kTon};
    CHECK_FALSE(run());
    CHECK(orders.empty());
    hull.holds[0] = {};
    REQUIRE(run());
    REQUIRE(orders.size() == 1u);
    CHECK(std::get<sim::ControlFreightRouteCmd>(orders.front().body) ==
          sim::ControlFreightRouteCmd{ft::ship_id, sim::FreightControl::Cancel});
    REQUIRE(ft::apply(w, orders.front().body).ok());
    CHECK_FALSE(ft::ship(w).freight.has_value());

    // An empty outpost may be waiting for production or still on the positioning lap.
    // After two missed calls, release the idle hull. A real recent receipt buys time.
    sim::FreightReceipts book;
    tc.freight_receipts = &book;
    orders.clear();
    REQUIRE(ft::apply(w, ft::route(w, kFood)).ok());
    hull.freight->completed_cycles = 2u;
    CHECK_FALSE(run());
    hull.freight->completed_cycles = 3u;
    book.credit(ft::warehouse(w, 1), kFood, hull.id, hull.freight_generation, 1u, 100u, sim::kTon);
    CHECK_FALSE(run());
    hull.freight->completed_cycles = 4u;
    REQUIRE(run());
    REQUIRE(orders.size() == 1u);
    REQUIRE(std::holds_alternative<sim::ControlFreightRouteCmd>(orders.front().body));
    REQUIRE(ft::apply(w, orders.front().body).ok());

    // A populated source with no spare food must stop even a previously viable order
    // before waiting for two misses. A temporary controller cannot rewrite it.
    orders.clear();
    cities[0].is_capital = true;
    // The existing 3 t cover the full bill. No competing starter shipment is due.
    cities[1].project_cost_88 = {{bricks, 3u * sim::kTon}};
    REQUIRE(ft::apply(w, ft::route(w, kFood)).ok());
    player.flags_a0 |= ai::kAiTemporaryController;
    CHECK_FALSE(run());
    player.flags_a0 &= ~ai::kAiTemporaryController;
    REQUIRE(run());
    REQUIRE(orders.size() == 1u);
    REQUIRE(std::holds_alternative<sim::ControlFreightRouteCmd>(orders.front().body));
    REQUIRE(ft::apply(w, orders.front().body).ok());

    // Two planned halls at the other port require
    // 20 tools, 16 wood and 24 bricks. Only 21 t of bricks are missing.
    orders.clear();
    cities[1].project_cost_88 = {
        {kTools, 20u * sim::kTon}, {wood, 16u * sim::kTon}, {bricks, 24u * sim::kTon}};
    REQUIRE(ai::run_supply_routes(tc, water, player, cities, ships, &hull, orders, nullptr));
    REQUIRE(orders.size() == 1u);
    const auto& job = std::get<sim::AssignFreightRouteCmd>(orders.front().body);
    REQUIRE(job.stops.size() == 2u);
    REQUIRE(job.stops[0].actions.size() == 1u);
    CHECK(job.stops[0].actions[0] ==
          sim::FreightAction{sim::FreightDirection::LoadTarget, bricks, 21u});
    REQUIRE(ft::apply(w, job).ok());
}
