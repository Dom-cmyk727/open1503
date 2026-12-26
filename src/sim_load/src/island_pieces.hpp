// What the island code of sim_load shares: random numbers, original islands as they are or turned
// by 180 degrees, and the INSEL5 writer.
#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <utility>
#include <vector>

#include <anno/sim/types.hpp>

#include "procedural_island.hpp"

namespace anno::sim_load {

struct SplitMix64 {
    std::uint64_t state = 1;
    explicit SplitMix64(std::uint64_t s) : state(s == 0 ? 0x9E3779B97F4A7C15ULL : s) {}
    std::uint64_t next() {
        std::uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }
    std::uint32_t range(std::uint32_t bound) {
        return bound == 0 ? 0u : static_cast<std::uint32_t>(next() % bound);
    }
};

/// Smooth integer value noise, 0..1023, with one independent value every `period` steps.
[[nodiscard]] std::int32_t smooth_noise_1024(std::int32_t x, std::int32_t y, std::int32_t period,
                                             std::uint64_t seed);

struct PlacedItem {
    std::uint16_t x = 0;
    std::uint16_t y = 0;
    std::uint16_t anlage = 0;
    std::uint8_t rotation = 0;
    std::uint8_t reserved = 0;
    std::uint16_t state = 0;
};

/// An original island's layers. Only turns by 0 and 180 degrees exist: they keep the diagonal along
/// which the game splits every slope into two triangles.
struct TurnedIsland {
    std::vector<std::uint8_t> heights;
    std::vector<std::uint16_t> gfx;
    std::vector<std::uint8_t> fertility;
    std::vector<PlacedItem> gelaende;
    std::vector<PlacedItem> water; ///< river pieces first, then surf
    std::vector<LoadedScpTemplate::OreRec> ores;
};

[[nodiscard]] TurnedIsland turned_island(const LoadedScpTemplate& tpl, bool half_turn,
                                         const sim::TypeRegistry& types);

/// Width and height of an object on the map.
[[nodiscard]] std::pair<std::uint16_t, std::uint16_t>
object_footprint(const sim::TypeRegistry& types, std::uint16_t anlage, std::uint8_t rot);

/// Reads an original island. One with a native village comes back without its layers.
[[nodiscard]] std::optional<LoadedScpTemplate> parse_scp_template(std::size_t idx,
                                                                  const std::filesystem::path& path,
                                                                  std::uint8_t climate,
                                                                  const sim::TypeRegistry& types);

/// Writes a complete ANNO -> INSEL5 file.
[[nodiscard]] std::optional<std::vector<std::uint8_t>> serialize_insel5(
    std::uint16_t W, std::uint16_t H, std::uint8_t climate, const std::vector<std::uint8_t>& height,
    const std::vector<std::uint16_t>& gfx, const std::vector<std::uint8_t>& fertility,
    const std::vector<PlacedItem>& gel_items, const std::vector<PlacedItem>& fluesse_items,
    const std::vector<LoadedScpTemplate::OreRec>& ores);

} // namespace anno::sim_load
