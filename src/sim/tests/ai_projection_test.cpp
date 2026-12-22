// Economic decisions that depend on movement of goods, not the number of ships in the scene.
#include <array>

#include "../src/ai_internal.hpp"
#include "freight_helpers.hpp"
#include "tutorial_town.hpp"

namespace {
namespace sim = anno::sim;
namespace ai = anno::sim::ai_detail;
namespace ft = freight_test;

struct Economy {
    sim::World world = ft::make();
    sim::GlobalDraw draw{sim::WorldTestAccess::rng(world)};
    sim::SerialResources serial{&sim::WorldTestAccess::players(world),
                                &sim::WorldTestAccess::figures(world)};
    sim::TickContext tc{0, 0, world.config(), world.rules(), world.settings(), world.types(),
                        sim::PlayersView(world.players()), sim::IslandsView(world.islands()), draw,
                        world.seams()};
    sim::City& city = *sim::WorldTestAccess::islands(world)[1]->cities[0];
    ai::CityCensus cc;
    Economy() {
        sim::WorldTestAccess::extensions(world).ai_rules.mode = 1u;
        tc.ai_improved = true;
        tc.serial = &serial;
        tc.freight_receipts = &world.extension_rules().freight_receipts;
        cc.ref = {sim::IslandId{1}, sim::CityNo{0}};
        cc.city = &city;
        cc.kontor = world.building_at(cc.ref, 180, 108);
        REQUIRE(cc.kontor != nullptr);
    }
};
} // namespace

TEST_CASE("AI projection: a ship arriving after the shortage cannot fund a growth wave") {
    constexpr auto minute = ai::kTicksPerMinute;
    const std::array early{ai::ExpectedDelivery{minute / 2u, 20 * sim::kTon}};
    const std::array late{ai::ExpectedDelivery{minute + minute / 2u, 20 * sim::kTon}};
    const std::array crowded{ai::ExpectedDelivery{minute / 2u, 20 * sim::kTon},
                             ai::ExpectedDelivery{minute / 2u, 20 * sim::kTon}};
    CHECK(ai::stock_covers_growth(8 * sim::kTon, 50 * sim::kTon, 8 * sim::kTon, early));
    CHECK_FALSE(ai::stock_covers_growth(8 * sim::kTon, 50 * sim::kTon, 8 * sim::kTon, late));
    CHECK_FALSE(ai::stock_covers_growth(8 * sim::kTon, 10 * sim::kTon, 8 * sim::kTon, crowded));
    CHECK(ai::stock_covers_growth(16 * sim::kTon, 50 * sim::kTon, 8 * sim::kTon, {}));
    CHECK_FALSE(ai::stock_covers_growth(16 * sim::kTon - 1, 50 * sim::kTon, 8 * sim::kTon, {}));
}

TEST_CASE("AI projection: a new citizen tier cannot bypass the next four-house supply check") {
    const auto original = tutorial_town::load_original();
    if (!original) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    Economy e;
    const auto& w = e.world;
    sim::TickContext tc{0, 0, original->cfg, w.rules(), w.settings(), *original->types,
                        sim::PlayersView(w.players()), sim::IslandsView(w.islands()), e.draw,
                        w.seams()};
    tc.ai_improved = true;
    const auto* pl = w.players().find(e.city.owner);
    REQUIRE(pl);
    constexpr std::uint32_t houses = 28;
    e.cc.tier = ai::kAiCitizenTier;
    e.cc.houses.resize(houses);
    e.cc.houses_by_tier[ai::kAiSettlerTier] = houses - 1u;
    e.cc.houses_by_tier[ai::kAiCitizenTier] = 1u;
    e.city.stock.stock[ai::kGoodsFood] = 10u * sim::kTon;
    e.city.stock.stock[ai::kGoodsCloth] = 0u;
    auto player = *pl;
    player.money = ai::kAiAusteritySwitchGold;
    const auto target = [&] { return ai::city_target_houses(e.cc, tc, player, ai::AiProfile{}); };
    CHECK(target() == houses);
    REQUIRE(e.cc.growth_funded.has_value());
    CHECK_FALSE(e.cc.growth_funded.value());
    e.city.stock.stock[ai::kGoodsCloth] = ai::kAiHouseClothCushionTons * sim::kTon;
    e.city.stock.stock[ai::kGoodsSalt] = sim::kTon;
    e.city.stock.stock[ai::kGoodsAlcohol] = sim::kTon;
    CHECK(target() == houses + 1u);
    --player.money;
    CHECK(target() == houses);
    // Even a positive forecast from the same census may release only one batch.
    e.cc.growth_funded = true;
    CHECK(target() == houses + ai::kAiHouseGrowthStep);
}

TEST_CASE("AI projection: Nedda pays for six processors, then needs 21 bricks and later 8 tools") {
    Economy e;
    auto& stock = e.city.stock.stock;
    const auto* pl = e.world.players().find(e.city.owner);
    REQUIRE(pl);
    sim::BuildingType factory, market;
    factory.cost_goods = {{ai::kGoodsTools, 4 * sim::kTon}, {ai::kGoodsWood, 2 * sim::kTon},
                          {ai::kGoodsBricks, 6 * sim::kTon}};
    market.cost_goods = {{ai::kGoodsTools, 10 * sim::kTon}, {ai::kGoodsWood, 8 * sim::kTon},
                         {ai::kGoodsBricks, 12 * sim::kTon}};
    stock[ai::kGoodsTools] = 46 * sim::kTon;
    stock[ai::kGoodsWood] = 45 * sim::kTon;
    stock[ai::kGoodsBricks] = 39 * sim::kTon;
    e.cc.plan_build(factory, 6);
    e.cc.plan_build(market, 2);
    const auto missing = [&](sim::GoodsId g) {
        return ai::colony_material_shortfall(e.cc, e.tc, *pl, g);
    };
    CHECK(e.cc.project_tons(ai::kGoodsBricks) == 60u);
    CHECK(missing(ai::kGoodsBricks) == 21u);
    CHECK(missing(ai::kGoodsWood) == 0u);
    CHECK(missing(ai::kGoodsTools) == 0u);
    stock[ai::kGoodsBricks] += 87 * sim::kTon;
    e.cc.plan_build(market);
    CHECK(missing(ai::kGoodsBricks) == 0u);
    CHECK(missing(ai::kGoodsTools) == 8u);
    e.tc.ai_improved = false;
    CHECK(missing(ai::kGoodsTools) == 0u);
}

TEST_CASE("AI projection: only actual repeated unloads count, including after a reload") {
    Economy e;
    auto& w = e.world;
    const auto route = ft::route(w);
    REQUIRE(ft::apply(w, route).ok());
    CHECK(e.tc.freight_receipts->entries.empty());
    auto complete = [&](unsigned cycles) {
        for (unsigned i = 0; i < 1000 && ft::live_route(w).completed_cycles < cycles; ++i) {
            w.advance(1000);
        }
        REQUIRE(ft::live_route(w).completed_cycles == cycles);
        e.tc.tick = w.clock().tick();
    };
    complete(1);
    REQUIRE(e.tc.freight_receipts->entries.size() == 1u);
    CHECK(e.tc.freight_receipts->entries[0].last_88 == 2 * sim::kTon);
    CHECK_FALSE(ai::sustained_import(e.cc, e.tc, ft::goods));
    complete(2);
    CHECK(ai::sustained_import(e.cc, e.tc, ft::goods, ft::warehouse(w)));
    CHECK_FALSE(ai::sustained_import(e.cc, e.tc, ft::goods, ft::warehouse(w, 1)));
    const auto bytes = w.save();
    auto result = sim::World::load(bytes, ft::registry());
    REQUIRE_MESSAGE(result.ok(), (result.ok() ? "" : result.error()));
    auto& restored = result.value();
    CHECK(restored.save() == bytes);
    CHECK(restored.state_hash() == w.state_hash());
    CHECK(restored.extension_rules().freight_receipts == *e.tc.freight_receipts);
    for (unsigned i = 0; i < 100; ++i) {
        restored.advance(1000);
        w.advance(1000);
    }
    CHECK(restored.state_hash() == w.state_hash());
    const auto& row = e.tc.freight_receipts->entries.front();
    e.tc.tick = row.last_tick + 2 * (row.last_tick - row.previous_tick);
    CHECK_FALSE(ai::sustained_import(e.cc, e.tc, ft::goods));
    e.tc.tick = w.clock().tick();
    REQUIRE(ft::apply(w, route).ok());
    CHECK_FALSE(ai::sustained_import(e.cc, e.tc, ft::goods));
}

TEST_CASE("AI projection: same-visit holds merge, bounded history evicts oldest deterministically") {
    sim::FreightReceipts book;
    const auto port = sim::make_building_id(sim::IslandId{1}, 1u);
    const sim::FigureId ship{1};
    book.credit(port, ft::goods, ship, 1, 1, 10, 0);
    CHECK(book.entries.empty());
    for (unsigned i = 0; i < 8; ++i) {
        book.credit(port, ft::goods, ship, 1, 1, 10 + i, 50 * sim::kTon);
    }
    REQUIRE(book.entries.size() == 1u);
    CHECK(book.entries.front().last_88 == 400 * sim::kTon);
    CHECK(book.entries.front().previous_88 == 0u);
    book.credit(port, ft::goods, ship, 1, 2, 20, 7 * sim::kTon);
    CHECK(book.entries.front().previous_88 == 400 * sim::kTon);
    book.credit(port, ft::goods, ship, 2, 0, 30, 2 * sim::kTon);
    CHECK(book.entries.front().previous_88 == 0u);
    for (std::size_t i = 0; i < sim::FreightReceipts::max_entries; ++i) {
        book.credit(port, ft::goods, sim::FigureId{i + 2}, 1, 1, 31 + i, sim::kTon);
    }
    CHECK(book.entries.size() == sim::FreightReceipts::max_entries);
    CHECK(book.entries.front().ship == sim::FigureId{2});
    CHECK(book.validate().empty());
    book.entries.back() = book.entries.front();
    CHECK_FALSE(book.validate().empty());
}
