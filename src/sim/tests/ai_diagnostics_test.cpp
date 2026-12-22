// The AI should distinguish a production shortage from a healthy cart trip. All data are
// synthetic, with a north-facing door and a deliberately misleading road to the east.
#include <cstdint>
#include <utility>
#include <vector>

#include <doctest/doctest.h>

#include "../src/ai_internal.hpp"
#include "slice_helpers.hpp"

namespace {

namespace sim = anno::sim;
namespace ai = anno::sim::ai_detail;

building_test::Kit diagnostics_kit() {
    auto kit = building_test::make_kit();
    sim::TypeRegistry::Builder builder;
    for (auto type : kit.registry->types()) {
        type.cost_gold = 1u;
        if (type.has_prod) {
            type.prod.display_rate0 = sim::kTon;
            type.prod.display_rate1 = sim::kTon;
        }
        if (type.id == kit.farm) {
            type.walk_mask = {5u, 7u, 7u};
            type.entrances = {{3u, 1u}};
        } else if (type.id == kit.road) {
            type.flags_word |= sim::kRoadFlag;
        }
        builder.add(type);
    }
    builder.walk_tables(sim::synthetic_walk_tables());
    auto registry = builder.build();
    REQUIRE_MESSAGE(registry.ok(), (registry.ok() ? "" : registry.error()));
    kit.registry = std::move(registry).value();
    return kit;
}

struct Town {
    building_test::Kit kit = diagnostics_kit();
    sim::World world = building_test::make_world(kit, slice_test::cities_scenario(1u));
    slice_test::Tick tick{world, 1000u};
    sim::Island& island = slice_test::island(world);
    sim::City& city = slice_test::city(world, 0u);
    sim::Building b;
    sim::Player pl;
    ai::CityCensus cc;
    Town() {
        tick.ctx.ai_improved = true;
        pl.kind = 12u;
        pl.index = sim::PlayerId{0u};
        cc.city = &city;
        cc.island = &island;
        cc.ref = sim::CityRef{island.index, city.number};
        cc.is_capital = true;
        city.stock.capacity = 50u * sim::kTon;
        b.type = kit.farm;
        b.x = 110;
        b.y = 110;
        b.payload = sim::Farm{};
        cc.prod_buildings.push_back(&b);
    }
    ai::CitySupply supply(std::size_t line = 0u) const {
        return ai::city_supply(cc, tick.ctx, world.types().find(b.type)->output_goods.at(line));
    }
};

} // namespace

TEST_CASE("AI diagnostics: a road beside a closed wall cannot empty the full farm") {
    Town t;
    const auto& bt = *t.world.types().find(t.b.type);
    auto& farm = std::get<sim::Farm>(t.b.payload);
    farm.out = bt.prod.capacity.front();
    farm.blocked = true;
    farm.activity = 1u;
    t.island.tiles.set_object(t.island.tile_index(111, 110), t.kit.road.v);
    CHECK(ai::footprint_touches_road(t.island, t.world.types(), 110, 110, 1, 1));
    CHECK_FALSE(ai::producer_touches_road(t.cc, t.tick.ctx, t.b));
    CHECK(ai::stalled_pickup(t.cc, t.b, bt));
    const auto s = t.supply();
    CHECK(s.buildings == 1u);
    CHECK(s.rate_88 == sim::kTon);
    CHECK(s.available_88 == 0u);
    CHECK(s.blocked == 1u);

    SUBCASE("a pending pickup is evidence the route works") {
        farm.reserved = sim::kTon;
        CHECK_FALSE(ai::stalled_pickup(t.cc, t.b, bt));
        CHECK(t.supply().available_88 == sim::kTon);
    }
    SUBCASE("storage full is a separate constraint") {
        t.city.stock.stock.at(bt.output_goods.front()) = t.city.stock.capacity;
        CHECK_FALSE(ai::stalled_pickup(t.cc, t.b, bt));
        CHECK(t.supply().available_88 == sim::kTon);
    }
    SUBCASE("road fixed, then an extended stall and a successful pickup") {
        t.island.tiles.set_object(t.island.tile_index(110, 109), t.kit.road.v);
        CHECK(ai::producer_touches_road(t.cc, t.tick.ctx, t.b));
        CHECK(t.supply().available_88 == sim::kTon);
        farm.activity = 0u;
        CHECK(t.supply().available_88 == 0u);
        farm.out = 0u;
        farm.raw = sim::kTon;
        CHECK_FALSE(ai::stalled_pickup(t.cc, t.b, bt));
        CHECK(t.supply().available_88 == sim::kTon);
    }
    SUBCASE("frozen AI retains its nominal credit") {
        t.tick.ctx.ai_improved = false;
        CHECK(t.supply().available_88 == sim::kTon);
        CHECK(t.supply().blocked == 0u);
    }
}

TEST_CASE("AI diagnostics: current inputs and activity distinguish supply from installed capacity") {
    Town t;
    t.b.type = t.kit.weaver;
    const auto& bt = *t.world.types().find(t.b.type);
    t.b.payload = sim::make_workshop(bt.prod);
    auto& w = std::get<sim::Workshop>(t.b.payload);
    w.blocked = true;
    w.status.code = sim::Status::MissingInput;
    CHECK(t.supply().available_88 == 0u);
    w.activity[0] = 4u;
    CHECK(t.supply().available_88 == sim::kTon);
    w.activity[0] = 0u;
    w.in[0] = bt.prod.input_per_step[0];
    CHECK(t.supply().available_88 == sim::kTon);
    w.switched_on = false;
    CHECK(t.supply().available_88 == 0u);
    w.switched_on = true;
    w.suspended = true;
    CHECK(t.supply().available_88 == 0u);
    sim::Building second = t.b;
    std::get<sim::Workshop>(second.payload).suspended = false;
    t.cc.prod_buildings.push_back(&second);
    const auto both = t.supply();
    CHECK(both.buildings == 2u);
    CHECK(both.rate_88 == 2u * sim::kTon);
    CHECK(both.available_88 == sim::kTon);
    CHECK(both.blocked == 1u);
}

TEST_CASE("AI diagnostics: a small farm's disabled line is independent of the other line") {
    Town t;
    t.b.type = t.kit.small_farm;
    const auto& bt = *t.world.types().find(t.b.type);
    t.b.payload = sim::make_small_farm(bt.prod);
    auto& sf = std::get<sim::SmallFarm>(t.b.payload);
    sf.line_on[0] = false;
    CHECK(t.supply(0).available_88 == 0u);
    CHECK(t.supply(1).available_88 == sim::kTon);
    sf.line_on[0] = true;
    sf.blocked = true;
    sf.raw[1] = sim::kTon;
    sf.out[0] = bt.prod.capacity.front();
    CHECK(t.supply(0).available_88 == 0u);
    CHECK(t.supply(1).available_88 == sim::kTon);
    sf.reserved[0] = sim::kTon;
    CHECK(t.supply(0).available_88 == sim::kTon);
    CHECK_FALSE(ai::stalled_pickup(t.cc, t.b, bt));
}

TEST_CASE("AI diagnostics: keep essential imports open while a nominal local producer is idle") {
    Town t;
    t.b.type = t.kit.weaver;
    const auto& bt = *t.world.types().find(t.b.type);
    t.b.payload = sim::make_workshop(bt.prod);
    auto& w = std::get<sim::Workshop>(t.b.payload);
    const auto good = bt.output_goods.front();
    t.city.stock.stock.at(good) = 8u * sim::kTon;
    t.city.trade_lists.at(0) = {{good, 10u * sim::kTon, 35u}};
    ai::AiProfile profile;
    profile.handel = 0u;
    std::vector<sim::Command> orders;
    w.switched_on = false;
    CHECK_FALSE(ai::run_ai_trade_lists(t.tick.ctx, t.pl, profile, t.cc, orders, nullptr));
    CHECK(orders.empty());
    w.switched_on = true;
    CHECK(ai::run_ai_trade_lists(t.tick.ctx, t.pl, profile, t.cc, orders, nullptr));
    REQUIRE(orders.size() == 1u);
    const auto& clear = std::get<sim::SetTradeSlotCmd>(orders.front().body);
    CHECK(clear.list == 0u);
    CHECK(clear.goods == 0u);
}

TEST_CASE("AI diagnostics: an import shock stops discretionary purchases before essential ones") {
    Town t;
    t.pl.money = ai::kAiAusteritySwitchGold + 1;
    t.city.trade_lists[0] = {{ai::kGoodsSalt, 4u * sim::kTon, 30u},
                             {ai::kGoodsSpices, 10u * sim::kTon, 75u}};
    ai::AiProfile profile;
    profile.handel = 0u;
    std::vector<sim::Command> orders;
    auto decide = [&] {
        return ai::run_ai_trade_lists(t.tick.ctx, t.pl, profile, t.cc, orders, nullptr);
    };
    CHECK_FALSE(decide());
    t.city.accounts.trade_purchases = 10000;
    t.tick.ctx.ai_improved = false;
    CHECK_FALSE(decide());
    t.tick.ctx.ai_improved = true;
    REQUIRE(decide());
    REQUIRE(orders.size() == 1u);
    const auto& clear = std::get<sim::SetTradeSlotCmd>(orders[0].body);
    CHECK(clear.list == 0u);
    CHECK(clear.index == 1u);
    CHECK(clear.goods == 0u);
    orders.clear();
    // A speculative tool order should not keep spending after the basic reserve is full.
    t.city.trade_lists[0][1] = {ai::kGoodsTools, 36u * sim::kTon, 64u};
    t.city.stock.stock.at(ai::kGoodsTools) = ai::kAiBuyToolsMinTons * sim::kTon;
    REQUIRE(decide());
    REQUIRE(orders.size() == 1u);
    CHECK(std::get<sim::SetTradeSlotCmd>(orders.front().body).index == 1u);
    orders.clear();
    t.city.stock.stock.at(ai::kGoodsTools) = 0u;
    CHECK_FALSE(decide());
    t.city.trade_lists[0][1] = {ai::kGoodsSpices, 10u * sim::kTon, 75u};
    t.city.accounts.trade_sales = t.city.accounts.trade_purchases;
    CHECK_FALSE(decide());
}

TEST_CASE("AI diagnostics: small trader materials stay reserved without rewriting takeover sales") {
    Town t;
    t.cc.shipyards = 1u;
    t.city.trade_lists.at(1) = {{ai::kGoodsRopes, sim::kTon, 45u}};
    ai::AiProfile profile;
    profile.handel = 0u;
    std::vector<sim::Command> orders;
    CHECK(ai::sale_floor_tons(t.cc, ai::kGoodsRopes) == ai::kAiSmallTraderRopes);
    CHECK(ai::sale_floor_tons(t.cc, ai::kGoodsWood) == ai::kAiSmallTraderWood);
    CHECK(ai::sale_floor_tons(t.cc, ai::kGoodsCloth) == ai::kAiSmallTraderCloth);
    CHECK(ai::run_ai_trade_lists(t.tick.ctx, t.pl, profile, t.cc, orders, nullptr));
    REQUIRE(orders.size() == 1u);
    const auto update = std::get<sim::SetTradeSlotCmd>(orders.front().body);
    CHECK(update.goods == ai::kGoodsRopes);
    CHECK(update.list == 1u);
    CHECK(update.amount_88 == ai::kAiSmallTraderRopes * sim::kTon);
    CHECK(update.price == 45u);
    orders.clear();
    t.pl.kind = 8u;
    t.pl.flags_a0 |= ai::kAiTemporaryController;
    CHECK_FALSE(ai::run_ai_trade_lists(t.tick.ctx, t.pl, profile, t.cc, orders, nullptr));
    CHECK(orders.empty());
}
