// Pure-function town plan and housing-block layout tests (Phase B).
#include <algorithm>
#include <cstdint>

#include <doctest/doctest.h>

#include <anno/sim/ai_layout.hpp>
#include <anno/sim/island.hpp>
#include <anno/sim/placement.hpp>

#include "../src/ai_internal.hpp"
#include "tutorial_town.hpp"

namespace sim = anno::sim;

namespace {

/// Builds a flat synthetic island with a coast strip on the west and flat plateau inland.
sim::Island make_flat_island(std::uint32_t w, std::uint32_t h, std::int32_t x0 = 100,
                             std::int32_t y0 = 100) {
    sim::Island isl;
    isl.index = sim::IslandId{0};
    isl.tiles = sim::TileLayer(x0, y0, w, h, 16u);
    std::vector<std::uint8_t> height(std::size_t{w} * h, 32u);
    // West 4 columns are water (height 0) to simulate a coastline where the Kontor sits.
    for (std::uint32_t vy = 0; vy < h; ++vy) {
        for (std::uint32_t vx = 0; vx < 4u && vx < w; ++vx) {
            height[std::size_t{vy} * w + vx] = 0u;
        }
    }
    isl.terrain = sim::make_terrain(std::move(height), {}, {});
    return isl;
}

} // namespace

TEST_CASE("AI town plan: an isolated first house cannot claim the next district stand") {
    sim::ai_detail::UncoveredResult district;
    district.reach = 23;
    district.houses = {{5, 5}, {91, 92}, {95, 92}, {99, 92}, {91, 96}, {95, 96}};
    const auto original = district.houses;
    district.choose_district();
    const auto center = district.centroid;
    CHECK(district.covered_at(center) == 5u);
    CHECK(district.covered_at(center) < sim::ai_detail::kAiStandMinUncovered);
    CHECK(district.covered_at(original.front()) == 1u);
    district.houses = original;
    std::reverse(district.houses.begin(), district.houses.end());
    district.choose_district();
    CHECK(district.centroid == center);
    district.houses.push_back({99, 96});
    district.choose_district();
    CHECK(district.covered_at(district.centroid) == sim::ai_detail::kAiStandMinUncovered);
}

TEST_CASE("AI town plan: a district spans the full diameter and checks the actual centre") {
    sim::ai_detail::UncoveredResult district;
    district.reach = 10;
    district.houses = {{10, 10}, {14, 10}, {10, 14}, {30, 30}};
    district.choose_district();
    // The raw centroid would miss the far house. Only this centre reaches all four.
    const sim::TileXY only_center{20, 20};
    CHECK(district.centroid == only_center);
    CHECK(district.covered_at(district.centroid) == 4u);
    CHECK(district.covered_at({19, 20}) == 3u);
    district.houses.push_back({60, 60});
    district.choose_district();
    CHECK(district.centroid == only_center);
    CHECK(district.covered_at(district.centroid) == 4u);
}

TEST_CASE("AI town plan: equal districts tie spatially even in an inherited city") {
    sim::ai_detail::UncoveredResult district;
    district.reach = 4;
    for (std::int32_t i = 0; i < 100; ++i) {
        district.houses.push_back({i * 4, 8});
        district.houses.push_back({i * 4, 80});
    }
    district.choose_district();
    const auto first = district.centroid;
    CHECK(district.covered_at(first) == 3u);
    std::reverse(district.houses.begin(), district.houses.end());
    district.choose_district();
    CHECK(district.centroid == first);
}

TEST_CASE("AI town plan: civic center and plaza stay invariant when buildings and roads are added") {
    const auto o = tutorial_town::load_original();
    if (!o) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    sim::Island isl = make_flat_island(80u, 80u);
    const sim::TileXY kontor{104, 140};
    const sim::AiTownPlan p0 = sim::ai_compute_town_plan(isl, *o->types, kontor);
    REQUIRE(p0.valid());
    // Plaza must accommodate University (8x8), Church (6x7), Bathhouse (5x6), Theatre (7x6),
    // Library (5x6), and the civic core strip (>= 300 tiles total).
    CHECK(p0.plaza.w >= 19u);
    CHECK(p0.plaza.h >= 19u);
    CHECK(p0.plaza.w * p0.plaza.h >= 360u);
    CHECK(p0.north_y1 - p0.north_y0 + 1 >= 8);
    CHECK(p0.core_y1 - p0.core_y0 + 1 >= 4);
    CHECK(p0.south_y1 - p0.south_y0 + 1 >= 6);
    // Central and south avenues separate the three strips cleanly.
    CHECK(p0.core_y0 == p0.north_y1 + 2);
    CHECK(p0.south_y0 == p0.core_y1 + 2);

    // Mutate tile objects, walk codes, and ownership heavily: plan must stay bit-for-bit equal.
    for (std::int32_t y = 110; y < 170; ++y) {
        for (std::int32_t x = 105; x < 165; ++x) {
            if (const sim::Slot s = isl.tile_index(x, y); s != sim::kNoSlot) {
                isl.tiles.set_object(s, 501u);
                isl.tiles.set_owner(s, 1u);
                isl.tiles.set_walk_code(s, 3u);
            }
        }
    }
    const sim::AiTownPlan p1 = sim::ai_compute_town_plan(isl, *o->types, kontor);
    CHECK(p1.civic_center == p0.civic_center);
    CHECK(p1.plaza == p0.plaza);
    CHECK(p1.north_y0 == p0.north_y0);
    CHECK(p1.south_y1 == p0.south_y1);
}

TEST_CASE("AI town plan: double-row house rotations expose doors across the full upgrade chain") {
    const auto o = tutorial_town::load_original();
    if (!o) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const sim::TypeId kPioneer{501};
    for (const bool south : {false, true}) {
        for (const bool east : {false, true}) {
            const std::uint8_t rot =
                sim::ai_house_corner_rotation(*o->types, o->cfg, kPioneer, south, east);
            const auto cov =
                sim::ai_house_chain_door_coverage(*o->types, o->cfg, kPioneer, rot, south, east);
            REQUIRE(cov.total >= 30u);
            CAPTURE(south);
            CAPTURE(east);
            CAPTURE(rot);
            CHECK(cov.covered == cov.total);
        }
    }
}

TEST_CASE("AI town plan: a legal house plot must keep upgrade doors open, including fallback") {
    const auto o = tutorial_town::load_original();
    if (!o) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    namespace ai = sim::ai_detail;
    const sim::PlayerId owner{1};
    sim::PlayerTable players = sim::make_player_table(o->cfg);
    auto& player = players.slots[owner.v].emplace(sim::make_player(owner, o->cfg));
    player.free_build = true;
    player.flags = 0xffffffffu;
    const sim::FigureRegistry figures;
    std::vector<std::optional<sim::Island>> islands;
    islands.emplace_back(make_flat_island(64, 64));
    sim::Island& island = *islands.front();
    sim::City city = sim::make_city(sim::CityNo{1}, owner, o->cfg);
    sim::WorldRng rng;
    sim::GlobalDraw draw(rng);
    const sim::Rules rules;
    const sim::WorldSettings settings;
    const sim::Seams seams;
    sim::TickContext tc{0, 0, o->cfg, rules, settings, *o->types,
                        sim::PlayersView(players), sim::IslandsView(islands), draw, seams};
    tc.ai_improved = true;
    sim::Effects effects;
    const sim::SerialWorld sw(islands, o->cfg.layout, figures, players, effects);
    ai::CityCensus cc;
    cc.city = &city;
    cc.island = &island;
    cc.ref = {island.index, city.number};
    cc.is_capital = true;
    cc.town_plan.plaza = {112, 112, 9u, 9u};
    cc.town_plan.civic_center = {116, 116};
    // At (+2, +2) blocks from the plaza, keep just one aligned 4x4 site and its two
    // street edges open. The rest of the map is marked occupied in the placement cache.
    island.cache.grids.emplace_back(64u * 64u, 1u);
    auto& occupied = island.cache.grids.back();
    for (int y = 129; y < 134; ++y) {
        for (int x = 129; x < 134; ++x) {
            const auto idx = island.tile_index(x, y);
            island.tiles.set_owner(idx, city.number.v);
            occupied[idx] = 0u;
        }
    }
    std::vector<sim::Command> orders;
    const auto build = [&] {
        return ai::try_build_one(cc, tc, sw, player, ai::kTypePioneerHouse, {130, 130},
                                 ai::PlaceZone::HouseGrid, 0, 0, 0, "p5_house", orders, nullptr);
    };
    REQUIRE(build());
    REQUIRE(orders.size() == 1u);
    const auto& placed = std::get<sim::BuildCmd>(orders.front().body).placements.front();
    CHECK(placed.x == 130);
    CHECK(placed.y == 130);
    const auto coverage = sim::ai_house_chain_door_coverage(
        *o->types, o->cfg, tutorial_town::kPioneer, placed.rotation, false, false);
    CHECK(coverage.covered == coverage.total);
    for (int i = 129; i < 134; ++i) {
        occupied[island.tile_index(i, 129)] = 1u;
        occupied[island.tile_index(129, i)] = 1u;
    }
    orders.clear();
    CHECK_FALSE(build());
    CHECK(orders.empty());

    // A later stand cannot take the unpaved west frontage of the occupied corner.
    // After demolition the site is released, subject to the actual district threshold.
    const auto* stand = o->types->find(sim::TypeId{ai::kTypeStandFoodSalt});
    REQUIRE(stand != nullptr);
    const auto w = static_cast<std::int32_t>(stand->width);
    const auto h = static_cast<std::int32_t>(stand->height);
    const sim::TileXY center{130 - w + w / 2, 130 + h / 2};
    std::fill(occupied.begin(), occupied.end(), 1u);
    for (int y = 130; y < 130 + h; ++y) {
        for (int x = 130 - w; x < 130; ++x) {
            const auto idx = island.tile_index(x, y);
            island.tiles.set_owner(idx, city.number.v);
            occupied[idx] = 0u;
        }
    }
    sim::Building home;
    home.type = tutorial_town::kPioneer;
    home.x = 130;
    home.y = 130;
    cc.houses.push_back(&home);
    ai::UncoveredResult district;
    district.reach = ai::kAiStandCoverRadius;
    district.houses = {{124, 125}, {128, 125}, {132, 125}, {136, 125},
                       {124, 121}, {center.x + district.reach, 125}};
    const auto place_stand = [&] {
        district.choose_district();
        return ai::try_build_one(cc, tc, sw, player, ai::kTypeStandFoodSalt, district.centroid,
                                 ai::PlaceZone::StandCentroid, 0, 0, 0, "p3_stand_food", orders,
                                 nullptr, &district, ai::kAiStandMinUncovered);
    };
    CHECK_FALSE(place_stand());
    cc.houses.clear();
    CHECK(place_stand());
    // Moving one house by one tile leaves the suggested centre viable, but the
    // only buildable site can reach just five households and must be rejected.
    const auto farthest = std::max_element(
        district.houses.begin(), district.houses.end(),
        [](sim::TileXY a, sim::TileXY b) { return a.x < b.x; });
    ++farthest->x;
    CHECK_FALSE(place_stand());
    CHECK(district.covered_at(district.centroid) == ai::kAiStandMinUncovered);
    CHECK(district.covered_at(center) == ai::kAiStandMinUncovered - 1u);
}

TEST_CASE("AI needs: Pavilion 1386 is discovered automatically from data for PARK service") {
    const auto o = tutorial_town::load_original();
    if (!o) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const sim::BuildingType* pav = o->types->find(sim::TypeId{1386});
    REQUIRE(pav != nullptr);
    CHECK(pav->width == 3u);
    CHECK(pav->height == 3u);
    REQUIRE_FALSE(pav->output_goods.empty());
    const sim::GoodsId park_ware = pav->output_goods[0];
    const sim::GoodsInfo* gi = o->types->goods(park_ware);
    REQUIRE(gi != nullptr);
    CHECK(gi->name == "PARK");
}

TEST_CASE("package 5 (S-08): AI house planner fills interior vacancy inside started 2x2 block first") {
    const auto o = tutorial_town::load_original();
    if (!o) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    namespace ai = sim::ai_detail;
    const sim::PlayerId owner{1};
    sim::PlayerTable players = sim::make_player_table(o->cfg);
    auto& player = players.slots[owner.v].emplace(sim::make_player(owner, o->cfg));
    player.free_build = true;
    player.flags = 0xffffffffu;
    const sim::FigureRegistry figures;
    std::vector<std::optional<sim::Island>> islands;
    islands.emplace_back(make_flat_island(64, 64));
    sim::Island& island = *islands.front();
    sim::City city = sim::make_city(sim::CityNo{1}, owner, o->cfg);
    sim::WorldRng rng;
    sim::GlobalDraw draw(rng);
    const sim::Rules rules;
    const sim::WorldSettings settings;
    const sim::Seams seams;
    sim::TickContext tc{0, 0, o->cfg, rules, settings, *o->types,
                        sim::PlayersView(players), sim::IslandsView(islands), draw, seams};
    tc.ai_improved = true;
    sim::Effects effects;
    const sim::SerialWorld sw(islands, o->cfg.layout, figures, players, effects);
    ai::CityCensus cc;
    cc.city = &city;
    cc.island = &island;
    cc.ref = {island.index, city.number};
    cc.is_capital = true;
    cc.town_plan.plaza = {112, 112, 9u, 9u};
    cc.town_plan.civic_center = {116, 116};

    island.cache.grids.emplace_back(64u * 64u, 1u);
    auto& occ = island.cache.grids.back();
    // Open two competing legal 4x4 house sites:
    //   1) An interior vacant slot (col=1,row=0) at (125,112) inside started block (+1, 0)
    //      where (121,112) already has a house (slightly farther from civic_center 116,116).
    //   2) An empty block (-1, 0) slot (col=1,row=0) at (107,112) at the exact same distance.
    auto open_rect = [&](int x0, int y0, int x1, int y1) {
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                const auto idx = island.tile_index(x, y);
                if (idx != sim::kNoSlot) {
                    island.tiles.set_owner(idx, city.number.v);
                    occ[idx] = 0u;
                }
            }
        }
    };
    open_rect(124, 111, 129, 116); // started block (+1,0) vacant corner (125,112) + streets
    open_rect(106, 111, 111, 116); // empty block (-1,0) corner (107,112) + streets
    // Existing house in block (+1,0) at (121,112) marks that 2x2 block as started (occupied=1).
    sim::Building existing;
    existing.type = tutorial_town::kPioneer;
    existing.x = 121;
    existing.y = 112;
    cc.houses.push_back(&existing);

    std::vector<sim::Command> orders;
    REQUIRE(ai::try_build_one(cc, tc, sw, player, ai::kTypePioneerHouse, {116, 116},
                              ai::PlaceZone::HouseGrid, 0, 0, 0, "p5_infill", orders, nullptr));
    REQUIRE(orders.size() == 1u);
    const auto& placed = std::get<sim::BuildCmd>(orders.front().body).placements.front();
    // Must pick the interior vacancy (125,112) in the started block over empty block (107,112).
    CHECK(placed.x == 125);
    CHECK(placed.y == 112);
    const auto cov = sim::ai_house_chain_door_coverage(
        *o->types, o->cfg, tutorial_town::kPioneer, placed.rotation, false, true);
    CHECK(cov.covered == cov.total);
}

TEST_CASE("review #12: AI forestry selects climate-compatible wet trees (201/202 in climates 4-6)") {
    const auto o = tutorial_town::load_original();
    if (!o) {
        return;
    }
    for (const std::uint32_t climate : {1u, 2u, 3u, 4u, 5u, 6u}) {
        sim::Island isl = make_flat_island(16u, 16u, 0, 0);
        isl.climate = climate;
        const std::uint32_t sap =
            sim::ai_detail::resolve_ai_crop_tile(isl, *o->types, sim::ai_detail::kTypeForester);
        const auto* ripe = o->types->find(sim::TypeId{sap + 1u});
        REQUIRE(ripe != nullptr);
        REQUIRE(ripe->head_raw.size() > 0x13u);
        CHECK((ripe->head_raw[0x13] & (1u << climate)) != 0u);
        if (climate >= 4u && climate <= 6u) {
            CHECK(sap != 104u); // climates 4-6 must NOT pick northern dry 104/105!
        }
    }
}

TEST_CASE("AI monuments: Bathhouse picks South strip leaving 8x8 University North slot and material floor reaches 32t bricks") {
    const auto o = tutorial_town::load_original();
    if (!o) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    namespace ai = sim::ai_detail;
    const sim::PlayerId owner{1};
    sim::PlayerTable players = sim::make_player_table(o->cfg);
    auto& player = players.slots[owner.v].emplace(sim::make_player(owner, o->cfg));
    player.free_build = true;
    player.flags = 0xffffffffu;
    const sim::FigureRegistry figures;
    std::vector<std::optional<sim::Island>> islands;
    islands.emplace_back(make_flat_island(80, 80));
    sim::Island& island = *islands.front();
    sim::City city = sim::make_city(sim::CityNo{1}, owner, o->cfg);
    city.stage_mask = 0xffffffffu;
    for (std::size_t i = 0; i < island.tiles.tile_count(); ++i) {
        island.tiles.set_owner(i, city.number.v);
    }
    sim::WorldRng rng;
    sim::GlobalDraw draw(rng);
    const sim::Rules rules;
    const sim::WorldSettings settings;
    const sim::Seams seams;
    sim::TickContext tc{0, 0, o->cfg, rules, settings, *o->types,
                        sim::PlayersView(players), sim::IslandsView(islands), draw, seams};
    tc.ai_improved = true;
    sim::Effects effects;
    const sim::SerialWorld sw(islands, o->cfg.layout, figures, players, effects);

    ai::CityCensus cc;
    cc.city = &city;
    cc.island = &island;
    cc.ref = {island.index, city.number};
    cc.is_capital = true;
    cc.tier = ai::kAiCitizenTier;
    cc.town_plan = sim::ai_compute_town_plan(island, *o->types, {104, 140});
    REQUIRE(cc.town_plan.valid());
    sim::Building house;
    house.type = tutorial_town::kPioneer;
    house.x = cc.town_plan.civic_center.x;
    house.y = cc.town_plan.civic_center.y;
    cc.houses.push_back(&house);

    // Monument material floor must clear University (32t Bricks, 30t Wood, 25t Tools) and
    // Bathhouse (10t Marble) so debt/surplus caps at 25t never starve monument construction.
    CHECK(ai::ai_monument_material_floor_tons(cc, tc, player, ai::kGoodsBricks) >= 32u);
    CHECK(ai::ai_monument_material_floor_tons(cc, tc, player, ai::kGoodsWood) >= 30u);
    CHECK(ai::ai_monument_material_floor_tons(cc, tc, player, ai::kGoodsTools) >= 25u);
    CHECK(ai::ai_monument_material_floor_tons(cc, tc, player, ai::kGoodsMarble) >= 10u);

    // Bathhouse (5x6) must pick the South plaza strip, leaving the North strip open for 8x8 University.
    std::vector<sim::Command> orders;
    REQUIRE(ai::try_build_one(cc, tc, sw, player, ai::kTypeBathhouse, cc.town_plan.civic_center,
                              ai::PlaceZone::PublicCenter, 0, 0, 0, "p6i_service", orders,
                              nullptr));
    REQUIRE(orders.size() == 1u);
    const auto& bath = std::get<sim::BuildCmd>(orders.front().body).placements.front();
    CHECK(bath.y >= cc.town_plan.south_y0);
    CHECK(bath.y <= cc.town_plan.south_y1);

    orders.clear();
    REQUIRE(ai::try_build_one(cc, tc, sw, player, ai::kTypeUniversity, cc.town_plan.civic_center,
                              ai::PlaceZone::PublicCenter, 0, 0, 0, "p6i_service", orders,
                              nullptr));
    REQUIRE(orders.size() == 1u);
    const auto& univ = std::get<sim::BuildCmd>(orders.front().body).placements.front();
    CHECK(univ.y >= cc.town_plan.north_y0);
    CHECK(univ.y <= cc.town_plan.north_y1);
}
