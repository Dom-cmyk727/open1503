// Improved AI producer placement, road repair and overlapping crop plots.
#include <cstdint>
#include <vector>

#include <doctest/doctest.h>

#include <anno/sim/hunting.hpp>

#include "../src/ai_internal.hpp"
#include "slice_helpers.hpp"

namespace {
namespace sim = anno::sim;
namespace ai = sim::ai_detail;
constexpr sim::TypeId kGrain{ai::kTypeGrainFarm};
constexpr sim::TypeId kShop{1001u};
constexpr sim::TypeId kMarket{ai::kTypeMarket};
constexpr sim::TypeId kRoad{ai::kTypeDirtRoad};
constexpr sim::TypeId kCrop{ai::kTypeGrainCrop};
constexpr sim::TypeId kSheep{ai::kTypeSheepFarm};
constexpr sim::TypeId kGrass{700u};
constexpr sim::TypeId kLodge{ai::kTypeHunter};
constexpr sim::TypeId kTree{ai::kTypeForestTile};

sim::World producer_world() {
    sim::TypeRegistry::Builder base;
    base.add_farm(kGrain, "KORN", "GETREIDE", 37, 80, 7, 0)
        .action_radius(kGrain, 5)
        .add_workshop(kShop, "STOFFE", "WOLLE", 6, 11, 5, 0)
        .add_market(kMarket, 220, 0, 12)
        .add_plain(kCrop, 226)
        .flags_word(kCrop, 0x29u);
    for (auto id : {kGrain, kShop}) {
        base.footprint(id, 2, 2).flags_word(id, 4).entrances(id, {{3, 3}});
    }
    for (std::uint32_t t = kRoad.v; t < kRoad.v + 9u; ++t) {
        base.add_plain(sim::TypeId{t}, 193).flags_word(sim::TypeId{t}, 0x4104u);
    }
    auto original = base.build();
    REQUIRE_MESSAGE(original.ok(), (original.ok() ? std::string() : original.error()));
    sim::TypeRegistry::Builder builder;
    auto ripe = building_test::custom_type(sim::TypeId{kCrop.v + 1u}, 225, 1, 1);
    ripe.head_raw.assign(56, 0);
    ripe.head_raw[0x13] = 0x7e;
    ripe.output_goods = {ai::kCropGrain};
    ripe.flags_word = 0x29u;
    builder.add(ripe);
    auto grass = ripe;
    grass.id = kGrass;
    grass.output_goods = {ai::kCropGrass};
    builder.add(grass);
    auto tree = ripe;
    tree.id = kTree;
    tree.output_goods = {ai::kCropTrees};
    builder.add(tree);
    auto lodge = building_test::custom_type(kLodge, 5u, 3u, 3u);
    lodge.cost_gold = 1u;
    lodge.flags_word = 4u;
    lodge.has_prod = true;
    lodge.prod.id = kLodge.v;
    lodge.prod.display_rate0 = lodge.prod.display_rate1 = sim::kTon;
    lodge.output_goods = {ai::kGoodsFood, ai::kGoodsHides};
    builder.add(lodge);
    for (auto type : original.value()->types()) {
        if (type.id == kGrain || type.id == kShop) {
            // Only the middle subcell of the north-west tile and its north exit are open.
            type.walk_mask = {61, 61, 63, 63, 63, 63};
        }
        if (type.id == kGrain) {
            auto sheep = type;
            sheep.id = kSheep;
            sheep.output_goods = {ai::kGoodsWool};
            builder.add(sheep);
        }
        builder.add(type);
    }
    auto registry = builder.build();
    REQUIRE_MESSAGE(registry.ok(), (registry.ok() ? std::string() : registry.error()));
    auto spec = slice_test::cities_scenario(1);
    spec.islands[0].objects.clear();
    spec.islands[0].deposits.clear();
    building_test::Kit kit;
    kit.registry = registry.value();
    auto w = building_test::make_world(kit, spec);
    auto& isl = slice_test::island(w);
    isl.crops = {ai::kCropGrain};
    isl.terrain = sim::make_terrain(std::vector<std::uint8_t>(64u * 64u, 32u), {}, {});
    auto& pl = *sim::WorldTestAccess::players(w).slots[0];
    pl.flags |= 1u;
    pl.free_build = true;
    sim::WorldTestAccess::rules(w).forestry_claim_hygiene = true;
    return w;
}

struct ProducerCase {
    sim::World world = producer_world();
    slice_test::Tick tick{world, 500u};
    sim::Effects fx;
    sim::SerialWorld sw{world.islands(), world.config().layout, world.figures(), world.players(), fx};
    sim::Island& isl = slice_test::island(world);
    const sim::Player& player = *world.players().slots[0];
    ai::CityCensus city;
    std::vector<sim::Command> orders;

    ProducerCase() {
        tick.ctx.ai_improved = true;
        city.island = &isl;
        city.city = &slice_test::city(world, 0);
        city.ref = {isl.index, city.city->number};
    }
    void own(int x, int y, std::uint32_t object = 0u) {
        const auto tile = isl.tile_index(x, y);
        isl.tiles.set_owner(tile, 0u);
        isl.tiles.set_object(tile, object);
        isl.tiles.set_walk_code(tile, 2u);
    }
    const std::vector<sim::PlacementWire>& placements() const {
        REQUIRE(orders.size() == 1u);
        return std::get<sim::BuildCmd>(orders.front().body).placements;
    }
};
} // namespace

TEST_CASE("AI producer: lodges need reachable woodland outside the proposed footprint") {
    ProducerCase c;
    c.isl.terrain = sim::make_terrain(std::vector<std::uint8_t>(64u * 64u, 48u), {}, {});
    for (int y = 116; y <= 128; ++y) {
        for (int x = 116; x <= 128; ++x) {
            const auto idx = c.isl.tile_index(x, y);
            c.isl.tiles.set_walk_code(idx, 2u);
            if (x >= 120 && x < 123 && y >= 120 && y < 123) {
                c.own(x, y);
            }
        }
    }
    const auto place = [&] {
        return ai::try_build_one(c.city, c.tick.ctx, c.sw, c.player, kLodge.v, {120, 120},
                                 ai::PlaceZone::Farm, 0, 0, 0, "test", c.orders, nullptr);
    };
    CHECK_FALSE(place());
    c.own(116, 116, kTree.v);
    c.own(126, 126, kTree.v);
    CHECK_FALSE(place()); // two isolated trees cannot share a 3x3 habitat
    c.own(126, 125, kTree.v);
    c.own(125, 126, kTree.v);
    CHECK_FALSE(place()); // 3 trees still fall short of (>= 4 trees in 3x3)
    c.own(125, 125, kTree.v);
    REQUIRE(place());
    CHECK(c.placements().front().x == 120);
    CHECK(c.placements().front().y == 120);
}

TEST_CASE("AI producer: mature hunting supply is credited to the delivering lodge per good") {
    ProducerCase c;
    auto& stock = slice_test::city(c.world, 0).stock;
    stock.capacity = 50u * sim::kTon;
    stock.stock.at(ai::kGoodsFood) = stock.stock.at(ai::kGoodsHides) = 0u;
    sim::Building lodge;
    lodge.id = sim::BuildingId{1u};
    lodge.type = kLodge;
    sim::Inert inert;
    lodge.payload = inert;
    c.city.prod_buildings = {&lodge};
    sim::HuntingState book;
    sim::WildlifeState wl;
    c.tick.ctx.hunting = &book;
    c.tick.ctx.wildlife = &wl;
    const auto supply = [&](sim::GoodsId good) { return ai::city_supply(c.city, c.tick.ctx, good); };
    // Fresh lodge with no activity yet reports nominal rate (152).
    CHECK(supply(ai::kGoodsFood).available_88 == 152u);
    CHECK(supply(ai::kGoodsHides).available_88 == 152u);
    auto& hl = wl.ensure_lodge(lodge.id);
    // activity = 1300 -> (1300 * 60) >> 11 = 38 (8.8 t/min).
    hl.activity = {1300u, 1300u};
    CHECK(supply(ai::kGoodsFood).rate_88 == 152u);
    CHECK(supply(ai::kGoodsFood).available_88 == 38u);
    CHECK(supply(ai::kGoodsHides).available_88 == 38u);
    // Blocking with empty raw & idle activity marks the lodge blocked for both goods.
    hl.activity = {0u, 0u};
    hl.raw = 0u;
    std::get<sim::Inert>(lodge.payload).blocked = true;
    CHECK(supply(ai::kGoodsHides).available_88 == 0u);
    CHECK(supply(ai::kGoodsHides).blocked == 1u);
    CHECK(supply(ai::kGoodsHides).rate_88 == 152u);
    // Local storage full (4 t) without cart pickup when city has room marks stalled_pickup.
    std::get<sim::Inert>(lodge.payload).blocked = false;
    hl.out = {4u * sim::kTon, 4u * sim::kTon};
    CHECK(ai::stalled_pickup(c.city, lodge, *c.tick.ctx.types.find(kLodge), &c.tick.ctx));
    c.tick.ctx.ai_improved = false;
    CHECK(supply(ai::kGoodsHides).available_88 == 152u);
}

TEST_CASE("AI producer: rotate a single door toward the only connected road") {
    ProducerCase c;
    sim::Building market;
    market.type = kMarket;
    market.x = 119;
    market.y = 123;
    c.city.markets = {&market};
    for (int y = 120; y <= 121; ++y) {
        for (int x = 120; x <= 121; ++x) {
            c.own(x, y);
        }
    }
    c.own(121, 122, kRoad.v);
    for (const auto id : {kGrain, kShop}) {
        for (bool improved : {false, true}) {
            c.orders.clear();
            c.tick.ctx.ai_improved = improved;
            const auto zone = id == kGrain ? ai::PlaceZone::Farm : ai::PlaceZone::Workshop;
            REQUIRE(ai::try_build_one(c.city, c.tick.ctx, c.sw, c.player, id.v, {120, 120}, zone,
                                      0, 0, 0, "test", c.orders, nullptr));
            REQUIRE(c.placements().size() == 1u);
            const auto& p = c.placements().front();
            CHECK(p.x == 120);
            CHECK(p.y == 120);
            CHECK(p.rotation == (improved ? 2u : 0u));
            sim::Building b;
            b.type = id;
            b.x = p.x;
            b.y = p.y;
            b.rotation = p.rotation;
            CHECK(ai::producer_touches_road(c.city, c.tick.ctx, b) == improved);
        }
    }
}

TEST_CASE("AI producer: a new sheep farm must have separate grazing space") {
    ProducerCase c;
    sim::Building market, barn;
    market.type = kMarket;
    market.x = 119;
    market.y = 123;
    c.city.markets = {&market};
    barn.type = kSheep;
    barn.x = 124;
    barn.y = 120;
    c.city.prod_buildings = {&barn};
    for (int y = 120; y <= 121; ++y) {
        for (int x = 120; x <= 121; ++x) {
            c.own(x, y);
        }
    }
    c.own(121, 122, kRoad.v);
    c.own(118, 120, kGrass.v);
    const auto place = [&] {
        return ai::try_build_one(c.city, c.tick.ctx, c.sw, c.player, kSheep.v, {120, 120},
                                 ai::PlaceZone::Farm, 0, 0, 0, "test", c.orders, nullptr);
    };
    CHECK_FALSE(place());
    barn.x = 120 + ai::kAiGrazerMinSpacing;
    REQUIRE(place());
    CHECK(c.placements().front().x == 120);
}

TEST_CASE("AI producer: repair a one-tile gap to the entrance using the closer market") {
    ProducerCase c;
    sim::Building near_market, far_market, shop;
    near_market.type = far_market.type = kMarket;
    near_market.x = 121;
    near_market.y = 116;
    far_market.x = 112;
    far_market.y = 119;
    shop.type = kShop;
    shop.x = shop.y = 120;
    c.city.markets = {&far_market, &near_market};
    c.city.prod_buildings = {&shop};
    for (int x = 115; x <= 120; ++x) {
        c.own(x, 119);
    }
    c.own(121, 119, kRoad.v); // connected to the near market but beside a closed wall
    CHECK_FALSE(ai::producer_touches_road(c.city, c.tick.ctx, shop));
    c.city.is_capital = true;
    c.city.roads = ai::kRoadTilesMax;
    c.tick.ctx.ai_improved = false;
    CHECK_FALSE(ai::try_connect_city_roads(c.city, c.tick.ctx, c.sw, c.player, kRoad.v, c.orders,
                                           nullptr));
    c.tick.ctx.ai_improved = true;
    c.city.prod_buildings.clear();
    c.city.service_buildings = {&shop};
    CHECK_FALSE(ai::try_connect_city_roads(c.city, c.tick.ctx, c.sw, c.player, kRoad.v, c.orders,
                                           nullptr));
    c.city.service_buildings.clear();
    c.city.prod_buildings = {&shop};
    REQUIRE(ai::try_connect_city_roads(c.city, c.tick.ctx, c.sw, c.player, kRoad.v, c.orders,
                                       nullptr));
    REQUIRE(c.placements().size() == 1u);
    CHECK(c.placements()[0].x == 120);
    CHECK(c.placements()[0].y == 119);
    c.own(120, 119, kRoad.v);
    CHECK(ai::producer_touches_road(c.city, c.tick.ctx, shop));
    c.orders.clear();
    CHECK_FALSE(ai::try_connect_city_roads(c.city, c.tick.ctx, c.sw, c.player, kRoad.v, c.orders,
                                           nullptr));
    CHECK(c.orders.empty());
}

TEST_CASE("AI producer: two overlapping grain farms only receive credit for twelve shared crops") {
    ProducerCase c;
    sim::Building west, east;
    west.type = east.type = kGrain;
    west.x = 119;
    east.x = 123;
    west.y = east.y = 119;
    c.city.farms_needing_crops = {&west, &east};
    for (int y = 114; y <= 126; ++y) {
        for (int x = 114; x <= 130; ++x) {
            c.own(x, y);
        }
    }
    for (int y : {117, 118, 121, 122}) {
        for (int x = 121; x <= 123; ++x) {
            c.own(x, y, kCrop.v);
        }
    }
    c.tick.ctx.ai_improved = false;
    CHECK_FALSE(ai::try_plant_farm_crops(c.city, c.tick.ctx, c.sw, c.player, c.orders, nullptr));
    c.tick.ctx.ai_improved = true;
    REQUIRE(ai::try_plant_farm_crops(c.city, c.tick.ctx, c.sw, c.player, c.orders, nullptr));
    // Four tiles tied on distance are assigned to the western farm. It has eight
    // and requests exactly four. The eastern farm has four and asks for a full batch.
    REQUIRE(c.placements().size() == 4u);
    for (const auto& p : c.placements()) {
        CHECK(p.x <= 122);
        c.own(p.x, p.y, kCrop.v);
    }
    c.orders.clear();
    REQUIRE(ai::try_plant_farm_crops(c.city, c.tick.ctx, c.sw, c.player, c.orders, nullptr));
    REQUIRE(c.placements().size() == 6u);
    for (const auto& p : c.placements()) {
        CHECK(p.x > 122);
    }
}

TEST_CASE("AI producer: plantations take fertile cells and workshops leave them free") {
    for (bool fertile_west : {true, false}) {
        ProducerCase c;
        std::vector<std::uint8_t> soil(64u * 64u, 0u);
        sim::Building west, east;
        west.type = east.type = kMarket;
        west.x = 109;
        east.x = 129;
        west.y = east.y = 123;
        c.city.markets = {&west, &east};
        for (int x : {110, 130}) {
            // Same footprint, entrance, market distance and free ground. The two
            // patches have opposite fertility, reversed on the second iteration.
            for (int y = 116; y <= 126; ++y) {
                for (int dx = -4; dx <= 6; ++dx) {
                    if ((x == 110) == fertile_west) {
                        soil[c.isl.tile_index(x + dx, y)] = 10u;
                    }
                    if ((dx >= 0 && dx < 2 && y >= 120 && y < 122) ||
                        (dx % 2 != 0 && y % 2 != 0)) {
                        c.own(x + dx, y);
                    }
                }
            }
            c.own(x + 1, 122, kRoad.v);
        }
        c.isl.terrain = sim::make_terrain(std::vector<std::uint8_t>(64u * 64u, 32u), {},
                                          std::move(soil));
        for (auto id : {kGrain, kShop}) {
            c.orders.clear();
            const auto zone = id == kGrain ? ai::PlaceZone::Farm : ai::PlaceZone::Workshop;
            REQUIRE(ai::try_build_one(c.city, c.tick.ctx, c.sw, c.player, id.v, {120, 120}, zone,
                                      0, 0, 0, "test", c.orders, nullptr));
            REQUIRE(c.placements().size() == 1u);
            CHECK(c.placements()[0].x == ((id == kGrain) == fertile_west ? 110 : 130));
        }
    }
}

TEST_CASE("ai census: Courthouse (RuntimeClass::Plain) is indexed in service_buildings") {
    sim::TypeRegistry::Builder base;
    base.add_market(kMarket, 220, 0, 12);
    auto courthouse = building_test::custom_type(sim::TypeId{ai::kTypeCourthouse}, 76u, 3u, 3u);
    courthouse.flags_word = 4u;
    base.add(courthouse);
    auto reg = base.build();
    REQUIRE(reg.ok());

    auto spec = slice_test::cities_scenario(1);
    spec.islands[0].objects.clear();
    spec.islands[0].deposits.clear();
    sim::ScenarioSpec::BuildingSpec ch;
    ch.type = sim::TypeId{ai::kTypeCourthouse};
    ch.x = 120;
    ch.y = 120;
    ch.rotation = 0u;
    spec.islands[0].cities[0].buildings.push_back(ch);

    building_test::Kit kit;
    kit.registry = reg.value();
    auto w = building_test::make_world(kit, spec);
    slice_test::Tick tick{w, 500u};
    tick.ctx.ai_improved = true;
    const auto cc = ai::build_city_census(tick.ctx, slice_test::island(w), slice_test::city(w, 0),
                                          *w.players().slots[0]);
    const bool found_courthouse = std::any_of(
        cc.service_buildings.begin(), cc.service_buildings.end(),
        [](const sim::Building* b) { return b->type.v == ai::kTypeCourthouse; });
    CHECK(found_courthouse);
}

TEST_CASE("ai quarry placement: improved mode skips dead quarry slopes with no reachable stonemason pad") {
    sim::TypeRegistry::Builder base;
    base.add_market(kMarket, 220, 0, 24);
    for (std::uint32_t t = kRoad.v; t < kRoad.v + 9u; ++t) {
        base.add_plain(sim::TypeId{t}, 193).flags_word(sim::TypeId{t}, 0x4104u);
    }
    auto quarry = building_test::custom_type(sim::TypeId{ai::kTypeQuarryA}, 13u, 2u, 2u);
    quarry.flags_word = 4u;
    quarry.output_goods = {ai::kGoodsStone};
    quarry.entrances = {{0, 1}};
    base.add(quarry);
    base.add_farm(sim::TypeId{ai::kTypeStonemason}, "ZIEGEL", "STEINE", 10, 10, 5, 0)
        .footprint(sim::TypeId{ai::kTypeStonemason}, 2, 2)
        .flags_word(sim::TypeId{ai::kTypeStonemason}, 4)
        .entrances(sim::TypeId{ai::kTypeStonemason}, {{0, 1}});
    auto reg = base.build();
    const std::string reg_err = reg.ok() ? std::string() : reg.error();
    INFO(reg_err);
    REQUIRE(reg.ok());

    auto spec = slice_test::cities_scenario(1);
    spec.islands[0].objects.clear();
    spec.islands[0].deposits.clear();
    building_test::Kit kit;
    kit.registry = reg.value();
    auto w = building_test::make_world(kit, spec);
    auto& isl = slice_test::island(w);
    auto& pl = *sim::WorldTestAccess::players(w).slots[0];
    pl.flags |= 1u;
    pl.free_build = true;

    // Block all tiles with roads except the two explicit buildable pockets: near (112, 112) fits
    // ONLY a 2x2 quarry (no mason room), while far (136, 112) has an adjacent 2x2 flat pad at
    // (139, 112) for a Stonemason!
    std::vector<std::uint8_t> heights(64u * 64u, 32u);
    isl.terrain = sim::make_terrain(std::move(heights), {}, {});
    for (std::size_t i = 0; i < 64u * 64u; ++i) {
        isl.tiles.set_owner(i, w.config().neutral_owner);
        isl.tiles.set_object(i, kRoad.v);
    }
    auto own_tile = [&](int x, int y) {
        const auto idx = isl.tile_index(x, y);
        REQUIRE(idx != sim::kNoSlot);
        isl.tiles.set_owner(idx, 0u);
        isl.tiles.set_object(idx, 0u);
        isl.tiles.set_walk_code(idx, 2u);
    };
    for (int dy = 0; dy < 2; ++dy) {
        for (int dx = 0; dx < 2; ++dx) {
            own_tile(112 + dx, 112 + dy);
            own_tile(136 + dx, 112 + dy);
            own_tile(139 + dx, 112 + dy);
        }
    }

    slice_test::Tick tick{w, 500u};
    tick.ctx.ai_improved = true;
    sim::Effects fx;
    sim::SerialWorld sw{w.islands(), w.config().layout, w.figures(), w.players(), fx};
    ai::CityCensus cc;
    cc.island = &isl;
    cc.city = &slice_test::city(w, 0);
    cc.ref = {isl.index, cc.city->number};

    std::vector<sim::Command> orders;
    REQUIRE(ai::try_build_one(cc, tick.ctx, sw, pl, ai::kTypeQuarryA, {112, 112},
                              ai::PlaceZone::Quarry, 0, 0, 0, "test_quarry", orders, nullptr));
    REQUIRE(orders.size() == 1u);
    const auto& placements = std::get<sim::BuildCmd>(orders.front().body).placements;
    REQUIRE(placements.size() == 1u);
    CHECK(placements[0].x == 136);
    CHECK(placements[0].y == 112);
}

TEST_CASE("ai marble mason placement: odd-parity pad beside Marble Quarry 1218 is found at step 1") {
    sim::TypeRegistry::Builder base;
    base.add_market(kMarket, 220, 0, 24);
    for (std::uint32_t t = kRoad.v; t < kRoad.v + 9u; ++t) {
        base.add_plain(sim::TypeId{t}, 193).flags_word(sim::TypeId{t}, 0x4104u);
    }
    constexpr std::uint32_t kMarbleQuarry = 1218u;
    auto mquarry = building_test::custom_type(sim::TypeId{kMarbleQuarry}, 13u, 2u, 2u);
    mquarry.flags_word = 4u;
    mquarry.output_goods = {ai::kGoodsMarbleRaw};
    mquarry.entrances = {{0, 1}};
    base.add(mquarry);
    base.add_farm(sim::TypeId{803u}, "MAMOR", "MAMORSTEIN", 10, 10, 5, 0)
        .footprint(sim::TypeId{803u}, 2, 2)
        .flags_word(sim::TypeId{803u}, 4)
        .entrances(sim::TypeId{803u}, {{0, 1}});
    auto reg = base.build();
    REQUIRE(reg.ok());

    auto spec = slice_test::cities_scenario(1);
    spec.islands[0].objects.clear();
    spec.islands[0].deposits.clear();
    building_test::Kit kit;
    kit.registry = reg.value();
    auto w = building_test::make_world(kit, spec);
    auto& isl = slice_test::island(w);
    auto& pl = *sim::WorldTestAccess::players(w).slots[0];
    pl.flags |= 1u;
    pl.free_build = true;

    std::vector<std::uint8_t> heights(64u * 64u, 32u);
    isl.terrain = sim::make_terrain(std::move(heights), {}, {});
    for (std::size_t i = 0; i < 64u * 64u; ++i) {
        isl.tiles.set_owner(i, w.config().neutral_owner);
        isl.tiles.set_object(i, kRoad.v);
    }
    auto own_tile = [&](int x, int y) {
        const auto idx = isl.tile_index(x, y);
        REQUIRE(idx != sim::kNoSlot);
        isl.tiles.set_owner(idx, 0u);
        isl.tiles.set_object(idx, 0u);
        isl.tiles.set_walk_code(idx, 2u);
    };
    // Open TWO pads beside the quarry at (120, 120):
    //   1) (118, 120) directly covers the quarry's west outdoor door (119, 121) -> must be skipped!
    //   2) (123, 121) is an odd-parity 2x2 pad -> must be found at step=1 without blocking the door.
    for (int dy = 0; dy < 2; ++dy) {
        for (int dx = 0; dx < 2; ++dx) {
            own_tile(118 + dx, 120 + dy);
            own_tile(123 + dx, 121 + dy);
        }
    }

    slice_test::Tick tick{w, 500u};
    tick.ctx.ai_improved = true;
    sim::Effects fx;
    sim::SerialWorld sw{w.islands(), w.config().layout, w.figures(), w.players(), fx};
    ai::CityCensus cc;
    cc.island = &isl;
    cc.city = &slice_test::city(w, 0);
    cc.ref = {isl.index, cc.city->number};
    sim::Building q;
    q.type = sim::TypeId{kMarbleQuarry};
    q.x = 120;
    q.y = 120;
    cc.prod_buildings.push_back(&q);

    std::vector<sim::Command> orders;
    REQUIRE(ai::try_build_one(cc, tick.ctx, sw, pl, 803u, {120, 120}, ai::PlaceZone::Workshop, 0,
                              0, 0, "p6i_chain", orders, nullptr));
    REQUIRE(orders.size() == 1u);
    const auto& placements = std::get<sim::BuildCmd>(orders.front().body).placements;
    REQUIRE(placements.size() == 1u);
    CHECK(placements[0].x == 123);
    CHECK(placements[0].y == 121);
}
