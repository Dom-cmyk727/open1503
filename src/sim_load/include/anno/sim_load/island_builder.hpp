// Random islands of any size, painted out of the player's own original islands.
//
// Geology draws the map: tectonics lift it, rivers wear it down, the sea floods the valleys
// (island_geology.hpp). The original artists paint it: every piece of ground, forest, mountain and
// river comes from an original island of the same climate, joined where the seam shows least
// (island_painter.hpp).
#pragma once

#include <atomic>
#include <compare>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include <anno/formats/result.hpp>
#include <anno/sim/types.hpp>
#include <anno/sim_load/scenario_load.hpp>

namespace anno::sim_load {

struct IslandRequest {
    std::uint64_t seed = 1;
    std::uint16_t size = 256; ///< cells along each side of the square, a multiple of 4
    std::uint8_t climate = 2; ///< 0 Polar, 1 Tundra, 2 Nord, 3 Prairie, 4 Jungle, 5 Steppe
    std::uint32_t min_ores = 2;
    std::uint32_t default_ore_type = 1560; ///< EISENERZ
    auto operator<=>(const IslandRequest&) const = default;
};

/// One INSEL5 file per request. An island depends on its own request and the game's files only,
/// not on the other requests or on the number of processor cores that work on them. The islands of
/// the last call are kept: one that is asked for again is there at once. One call runs at a time.
/// With `stop` the call works ahead: it leaves two cores alone and gives up when `stop` is set.
[[nodiscard]] formats::Result<std::vector<std::vector<std::uint8_t>>, std::string>
build_islands(const std::filesystem::path& game_dir, const IslandTemplates& templates,
              const sim::TypeRegistry& types, std::span<const IslandRequest> requests,
              const std::atomic<bool>* stop = nullptr);

/// Releases the cached painted-island byte buffers retained from the last build_islands() call.
void clear_island_builder_cache();

} // namespace anno::sim_load
