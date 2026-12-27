// The painted islands of Endless worlds (src/sim_load/src/island_builder.hpp): every computer gets
// the same ones, and they stay playable whatever their size.
#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

#include <doctest/doctest.h>

#include <anno/formats/insel.hpp>
#include <anno/sim/hunting.hpp>
#include <anno/sim/island_links.hpp>
#include <anno/sim_load/original_registry.hpp>
#include <anno/sim_load/scenario_load.hpp>
#include <anno/test/game_dir.hpp>

#include <anno/sim_load/island_builder.hpp>

using namespace anno;

namespace {

/// Tiles in the largest connected patch of building land on which nothing grows.
std::size_t largest_barren_patch(std::vector<std::uint8_t> barren, std::size_t w) {
    std::size_t largest = 0;
    for (std::size_t start = 0; start < barren.size(); ++start) {
        std::vector<std::size_t> patch;
        const auto enter = [&](std::size_t i) {
            if (i < barren.size() && barren[i] != 0u) {
                barren[i] = 0;
                patch.push_back(i);
            }
        };
        enter(start);
        for (std::size_t k = 0; k < patch.size(); ++k) {
            enter(patch[k] + 1);
            enter(patch[k] - 1);
            enter(patch[k] + w);
            enter(patch[k] - w);
        }
        largest = std::max(largest, patch.size());
    }
    return largest;
}

/// Cells of hills lower than a mountain: connected ground above 48 that nowhere passes `top`.
std::size_t small_hills(std::span<const std::uint8_t> heights, std::size_t w, std::uint8_t top) {
    std::vector<std::uint8_t> seen(heights.size(), 0u);
    std::size_t cells = 0;
    for (std::size_t start = 0; start < heights.size(); ++start) {
        std::vector<std::size_t> hill;
        const auto enter = [&](std::size_t i) {
            if (i < heights.size() && seen[i] == 0u && heights[i] > 48u) {
                seen[i] = 1u;
                hill.push_back(i);
            }
        };
        enter(start);
        bool mountain = false;
        for (std::size_t k = 0; k < hill.size(); ++k) {
            mountain |= heights[hill[k]] > top;
            for (const std::size_t row : {hill[k] - w, hill[k], hill[k] + w}) {
                enter(row - 1);
                enter(row);
                enter(row + 1);
            }
        }
        cells += mountain ? 0u : hill.size();
    }
    return cells;
}

} // namespace

TEST_CASE("painted islands: the same alone and among others, fertile, wooded, with ores") {
    const auto dir = test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const auto reg = sim_load::load_original_registry(*dir, sim_load::FigureEntries::Required);
    REQUIRE_MESSAGE(reg.types, reg.error);
    const auto templates = sim_load::scan_island_templates(*dir);

    std::vector<sim_load::IslandRequest> wanted;
    for (std::uint8_t climate = 0; climate < 6u; ++climate) {
        for (const std::uint16_t size : {std::uint16_t{128}, std::uint16_t{256}}) {
            wanted.push_back({.seed = 1503, .size = size, .climate = climate, .min_ores = 3});
        }
    }
    const auto built = sim_load::build_islands(*dir, templates, *reg.types, wanted);
    REQUIRE_MESSAGE(built.ok(), built.error());
    REQUIRE(built.value().size() == wanted.size());

    // Not a trace of the other islands, or of how the work was divided among the processor cores.
    for (const std::size_t i : {std::size_t{5}, std::size_t{8}}) {
        const auto alone = sim_load::build_islands(*dir, templates, *reg.types, {&wanted[i], 1});
        REQUIRE_MESSAGE(alone.ok(), alone.error());
        CHECK(alone.value().front() == built.value()[i]);
    }

    // By climate: tiles in a barren patch at most, percent of the building land on which something
    // grows and trees per 1000 land tiles at least. Polar is barren by nature.
    constexpr std::size_t kPatch[6] = {0, 80, 60, 130, 110, 210};
    constexpr std::size_t kFertile[6] = {0, 95, 97, 88, 87, 78};
    constexpr std::size_t kTrees[6] = {0, 100, 100, 100, 100, 50};
    for (std::size_t i = 0; i < wanted.size(); ++i) {
        CAPTURE(int{wanted[i].climate});
        CAPTURE(wanted[i].size);
        const auto islands = formats::insel::islands(built.value()[i]);
        REQUIRE(islands.ok());
        const auto& isl = islands.value().front();
        const std::size_t w = isl.width;
        REQUIRE(w == wanted[i].size);
        const auto heights = isl.heights();
        const auto fertility = isl.fertility();
        REQUIRE(heights.ok());
        REQUIRE(fertility.has_value());
        std::size_t land = 0, flat = 0, trees = 0;
        std::vector<std::uint8_t> barren(w * w, 0u);
        for (std::size_t t = 0; t < barren.size(); ++t) {
            land += heights.value()[t] >= 32u;
            flat += heights.value()[t] == 48u;
            barren[t] = heights.value()[t] == 48u && ((*fertility)[t] & 15u) < 5u;
        }
        CHECK(land * 100 > w * w * 25);
        // Even ground up to the mountains; a hill may stay for its ore.
        const bool temperate = wanted[i].climate == 1u || wanted[i].climate == 2u;
        CHECK(small_hills(heights.value(), w, temperate ? 112u : 80u) * 200 <= land);
        const auto summary = sim::template_summary(built.value()[i], "PAINTED.SCP");
        REQUIRE(summary.has_value());
        CHECK(summary->info[0] == wanted[i].climate);
        CHECK(summary->info[4] >= 3u); // ores
        CHECK(summary->info[4] <= 16u);
        if (wanted[i].climate == 0u) {
            continue;
        }
        const auto objects = isl.objects("GELAENDE");
        REQUIRE(objects.ok());
        for (const auto& o : objects.value()) {
            const auto* type = reg.types->find(sim::TypeId{o.anlage});
            trees += type != nullptr && sim::is_hunt_tree(*type, reg.types.get());
        }
        CHECK(trees * 1000 >= land * kTrees[wanted[i].climate]);
        const auto poor = static_cast<std::size_t>(std::count(barren.begin(), barren.end(), 1u));
        CHECK((flat - poor) * 100 >= flat * kFertile[wanted[i].climate]);
        CHECK(largest_barren_patch(barren, w) <= kPatch[wanted[i].climate]);
    }

    wanted.resize(1);
    CHECK_FALSE(sim_load::build_islands(*dir / "Textures", templates, *reg.types, wanted).ok());
    wanted[0].size = 130; // not a multiple of 4
    CHECK_FALSE(sim_load::build_islands(*dir, templates, *reg.types, wanted).ok());
}
