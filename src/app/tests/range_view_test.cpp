// UI-RANGE-1 B1: the lit city and the dark tiles of the range display (range_view.hpp,
// ).
#include <cstdint>
#include <optional>

#include <doctest/doctest.h>

#include <anno/app/range_view.hpp>
#include <anno/app/view_rotate.hpp>

namespace {

using anno::app::RangeCity;
using anno::app::RangeInput;
using anno::app::RangeTriggers;
using anno::app::TerritoryIsland;
using anno::app::TerritoryView;
using anno::sim::TileXY;

constexpr std::uint32_t kNeutral = 15;

/// Island 0 at (10, 10), 4 x 2: city 1 owns the left two columns, city 2 the third, the
/// fourth is neutral. Island 1 at (30, 10), 2 x 2, all city 1 (another island's city 1).
TerritoryView two_islands() {
    TerritoryView v;
    v.neutral_owner = kNeutral;
    TerritoryIsland a;
    a.index = 0;
    a.x0 = 10;
    a.y0 = 10;
    a.w = 4;
    a.h = 2;
    a.owner = {1, 1, 2, kNeutral, 1, 1, 2, kNeutral};
    TerritoryIsland b;
    b.index = 1;
    b.x0 = 30;
    b.y0 = 10;
    b.w = 2;
    b.h = 2;
    b.owner = {1, 1, 1, 1};
    v.islands = {a, b};
    return v;
}

} // namespace

TEST_CASE("range: a selected Kontor lights its city and darkens every other tile") {
    const TerritoryView v = two_islands();
    RangeInput in;
    in.selected_prodtype = 35; // KONTOR
    in.selected_tile = TileXY{11, 10};
    const auto c = anno::app::range_city(in, RangeTriggers{}, v);
    REQUIRE(c.has_value());
    CHECK(*c == RangeCity{0, 1});
    CHECK_FALSE(anno::app::range_dark(v, 0, 0, *c)); // city 1
    CHECK(anno::app::range_dark(v, 0, 2, *c));       // city 2
    CHECK(anno::app::range_dark(v, 0, 3, *c));       // neutral
    CHECK(anno::app::range_dark(v, 1, 0, *c));       // the other island's city 1
    CHECK(anno::app::range_dark_count(v, *c) == 4 + 4);
}

TEST_CASE("range: Kontor and market show the same combined range (one owner test)") {
    const TerritoryView v = two_islands();
    RangeInput kontor;
    kontor.selected_prodtype = 35;
    kontor.selected_tile = TileXY{10, 10};
    RangeInput market;
    market.selected_prodtype = 33;
    market.selected_tile = TileXY{11, 11};
    const auto a = anno::app::range_city(kontor, RangeTriggers{}, v);
    const auto b = anno::app::range_city(market, RangeTriggers{}, v);
    REQUIRE(a.has_value());
    CHECK(a == b);
}

TEST_CASE("range: an armed market lights the city under the pointer, over the selection") {
    const TerritoryView v = two_islands();
    RangeInput in;
    in.selected_prodtype = 35;
    in.selected_tile = TileXY{10, 10}; // city 1
    in.armed_prodtype = 33;
    in.pointer_tile = TileXY{12, 11}; // city 2
    const auto c = anno::app::range_city(in, RangeTriggers{}, v);
    REQUIRE(c.has_value());
    CHECK(*c == RangeCity{0, 2});
    in.pointer_tile = TileXY{13, 10}; // neutral: nothing lit (OQ-797)
    CHECK_FALSE(anno::app::range_city(in, RangeTriggers{}, v).has_value());
    in.pointer_tile = TileXY{50, 50}; // open sea
    CHECK_FALSE(anno::app::range_city(in, RangeTriggers{}, v).has_value());
}

TEST_CASE("range: an armed road darkens, and the trigger list is data") {
    const TerritoryView v = two_islands();
    RangeInput in;
    in.armed_road = true;
    in.pointer_tile = TileXY{31, 11};
    const auto c = anno::app::range_city(in, RangeTriggers{}, v);
    REQUIRE(c.has_value());
    CHECK(*c == RangeCity{1, 1});
    RangeTriggers off;
    off.armed_road = false;
    CHECK_FALSE(anno::app::range_city(in, off, v).has_value());
}

TEST_CASE("range: nothing selected or armed, or an unlisted type, darkens nothing") {
    const TerritoryView v = two_islands();
    CHECK_FALSE(anno::app::range_city(RangeInput{}, RangeTriggers{}, v).has_value());
    RangeInput house;
    house.selected_prodtype = 1; // not in the selected list
    house.selected_tile = TileXY{10, 10};
    house.armed_prodtype = 1; // not in the armed list
    house.pointer_tile = TileXY{10, 10};
    CHECK_FALSE(anno::app::range_city(house, RangeTriggers{}, v).has_value());
}

TEST_CASE("range: two cities on one island each light only their own tiles") {
    const TerritoryView v = two_islands();
    const RangeCity one{0, 1};
    const RangeCity two{0, 2};
    CHECK(anno::app::range_dark_count(v, one) == 4 + 4);
    CHECK(anno::app::range_dark_count(v, two) == 6 + 4);
    CHECK(anno::app::range_dark(v, 0, 0, two));
    CHECK_FALSE(anno::app::range_dark(v, 0, 6, two));
}

TEST_CASE("range: building_in_search_area and build_territory_tile_map handle rotations cleanly") {
    const auto area = anno::sim::search_disc({20, 20}, 2, 2, 5, false);
    CHECK(anno::app::building_in_search_area(area, 20, 20, 2, 2));
    CHECK(anno::app::building_in_search_area(area, 26, 20, 2, 2)); // overlaps edge tile (26,20)
    CHECK_FALSE(anno::app::building_in_search_area(area, 30, 30, 2, 2));

    anno::render::RangeOverlaySpec spec;
    anno::app::fill_range_disc(spec, area);
    CHECK(spec.has_disc);
    CHECK(spec.radius == 5u);
    CHECK(spec.half[0] == area.half[0]);
    CHECK(spec.half[5] == area.half[5]);

    const TerritoryView v = two_islands();
    std::uint32_t w0 = 0, h0 = 0;
    const auto map0 = anno::app::build_territory_tile_map(v, nullptr, 1u, 64, 64, 0u, w0, h0);
    CHECK(w0 == 64u);
    CHECK(h0 == 64u);
    CHECK(map0[10u * 64u + 10u] == 1u); // Island 0 city 1
    CHECK(map0[10u * 64u + 12u] == 0u); // Island 0 city 2
    CHECK(map0[10u * 64u + 13u] == 0u); // Neutral

    std::uint32_t w1 = 0, h1 = 0;
    const auto map1 = anno::app::build_territory_tile_map(v, nullptr, 1u, 64, 64, 1u, w1, h1);
    CHECK(w1 == 64u);
    CHECK(h1 == 64u);
    // Rotation 1 maps world (10, 10) cleanly to its rotated view tile.
    const auto vt1 = anno::app::world_to_view_tile({10, 10}, 64, 64, 1u);
    CHECK(map1[static_cast<std::size_t>(vt1.y) * 64u + static_cast<std::size_t>(vt1.x)] == 1u);
}

TEST_CASE("range: building_affected_by_range filters public buildings to houses and workshops to suppliers") {
    using RC = anno::sim::RuntimeClass;
    auto mk = [](RC cls, std::uint32_t pt, std::vector<anno::sim::GoodsId> in = {},
                 std::vector<anno::sim::GoodsId> out = {}) {
        anno::sim::BuildingType bt;
        bt.cls = cls;
        bt.prodtype = pt;
        bt.input_goods = std::move(in);
        bt.output_goods = std::move(out);
        return bt;
    };
    const auto house = mk(RC::House, 97u);
    const auto tavern = mk(RC::Inn, 66u);
    const auto chapel = mk(RC::PublicService, 67u);
    const auto stand = mk(RC::MarketStall, 161u);
    const auto fire = mk(RC::FireBrigade, 77u);
    const auto market = mk(RC::Market, 34u);
    const auto tannery = mk(RC::Workshop, 1u, {18u}, {27u});
    const auto hunter = mk(RC::Hunter, 5u, {137u}, {26u, 18u});
    const auto farm = mk(RC::SmallFarm, 9u, {}, {29u, 26u});

    // Citizen-service public buildings & stands affect ONLY houses, never Tannery/Market/Hunter/Farm.
    for (const auto* pub : {&tavern, &chapel, &stand}) {
        CHECK(anno::app::building_affected_by_range(*pub, house));
        CHECK_FALSE(anno::app::building_affected_by_range(*pub, tannery));
        CHECK_FALSE(anno::app::building_affected_by_range(*pub, market));
        CHECK_FALSE(anno::app::building_affected_by_range(*pub, hunter));
        CHECK_FALSE(anno::app::building_affected_by_range(*pub, farm));
        CHECK_FALSE(anno::app::building_affected_by_range(*pub, stand));
    }
    // Fire Brigade & Market cover all own buildings.
    CHECK(anno::app::building_affected_by_range(fire, house));
    CHECK(anno::app::building_affected_by_range(fire, tannery));
    CHECK(anno::app::building_affected_by_range(market, tannery));
    // Tannery highlights Markets and Hides producers (Hunter), not Houses or Small Farms.
    CHECK(anno::app::building_affected_by_range(tannery, market));
    CHECK(anno::app::building_affected_by_range(tannery, hunter));
    CHECK_FALSE(anno::app::building_affected_by_range(tannery, house));
    CHECK_FALSE(anno::app::building_affected_by_range(tannery, farm));
    // Field/forest gatherers target terrain/trees, never unrelated neighboring buildings.
    CHECK_FALSE(anno::app::building_affected_by_range(hunter, house));
    CHECK_FALSE(anno::app::building_affected_by_range(farm, house));
    // Selected House highlights its servicing public buildings, market stalls, markets, and fire
    // brigades, without highlighting unrelated workshops, farms, or neighbor houses.
    CHECK(anno::app::building_affected_by_range(house, tavern));
    CHECK(anno::app::building_affected_by_range(house, chapel));
    CHECK(anno::app::building_affected_by_range(house, stand));
    CHECK(anno::app::building_affected_by_range(house, market));
    CHECK(anno::app::building_affected_by_range(house, fire));
    CHECK_FALSE(anno::app::building_affected_by_range(house, tannery));
    CHECK_FALSE(anno::app::building_affected_by_range(house, hunter));
    CHECK_FALSE(anno::app::building_affected_by_range(house, farm));
    CHECK_FALSE(anno::app::building_affected_by_range(house, house));

    // Land-only territory map (include_water = false) preserves owned land tiles.
    std::uint32_t lw = 0, lh = 0;
    const TerritoryView tv = two_islands();
    const auto land_only =
        anno::app::build_territory_tile_map(tv, nullptr, 1u, 64, 64, 0u, lw, lh, false);
    CHECK(land_only[10u * 64u + 10u] == 1u);
    CHECK(land_only[10u * 64u + 12u] == 0u);
}
