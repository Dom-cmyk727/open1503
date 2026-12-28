// Loads a generated endless world (1..8 players) against a real History Edition / GOG game directory.
#pragma once

#include <atomic>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <anno/formats/result.hpp>
#include <anno/sim/world.hpp>
#include <anno/sim/world_gen.hpp>
#include <anno/sim_load/scenario_load.hpp>

namespace anno::sim_load {

struct ResolvedEndlessWorld {
    sim::World world;
    std::shared_ptr<const sim::TypeRegistry> types;
    sim::GeneratedEndlessSpec generated;
    sim::LinkResolution resolution;
    std::vector<std::pair<std::uint32_t, std::filesystem::path>> island_template_paths;
    /// Procedurally synthesized INSEL5 buffers keyed by link number (non-empty for Enhanced
    /// procedural islands; when present, the renderer uses these bytes directly instead of disk).
    std::vector<std::pair<std::uint32_t, std::vector<std::uint8_t>>> island_inline_bytes;
};

struct ResolvedEndlessLayout {
    std::shared_ptr<const sim::TypeRegistry> types;
    std::vector<sim::IslandLinkSpec> links;
    std::vector<std::pair<std::uint32_t, std::filesystem::path>> island_template_paths;
    std::vector<std::pair<std::uint32_t, std::vector<std::uint8_t>>> island_inline_bytes;
};

/// Generates an endless world for 1..8 players, resolves all island links against the real
/// island templates in `game_dir`, places them, and creates a deterministic sim::World
/// (with OPEN1503 Enhanced Mode rules, extensions, and seams enabled when `params.enhanced_rules`).
[[nodiscard]] formats::Result<ResolvedEndlessWorld, std::string>
create_endless_world(const std::filesystem::path& game_dir, const sim::EndlessGenParams& params);

/// Resolves only the deterministic island template layout and inline bytes for `params` without
/// populating tiles, native settlements, or constructing a throwaway `sim::World` (fast JIP path).
[[nodiscard]] formats::Result<ResolvedEndlessLayout, std::string>
resolve_endless_layout(const std::filesystem::path& game_dir, const sim::EndlessGenParams& params);

/// Builds the new islands of such a world ahead, by far the longest part of its creation: the next
/// create_endless_world() with the same islands finds them ready. Gives up when `stop` is set.
void prepare_endless_islands(const std::filesystem::path& game_dir,
                             const sim::EndlessGenParams& params, const std::atomic<bool>& stop);

} // namespace anno::sim_load
