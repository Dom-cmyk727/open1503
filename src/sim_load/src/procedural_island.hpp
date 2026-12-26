// The shipped .scp islands of the player's game: read for the choice of starters and the avoidance of
// repeated shapes in Endless worlds, turned by 180 degrees, and their fertility evened out.
// Islands of any other shape or size come from island_builder.hpp.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include <anno/formats/insel.hpp>
#include <anno/sim/types.hpp>
#include <anno/sim_load/scenario_load.hpp>

namespace anno::sim_load {

struct LoadedScpTemplate {
    std::size_t template_index = 0; // Index into IslandTemplates::files / summaries
    std::uint16_t width = 0;
    std::uint16_t height = 0;
    std::uint8_t climate = 2;
    bool has_native_buildings = false;
    std::uint32_t dry_tiles = 0;
    std::uint32_t flat48_tiles = 0;
    std::uint32_t mountain_tiles = 0;
    /// Count of dry tiles carrying non-snow ground textures (used on Polar climate == 0 to
    /// distinguish pure snow/ice templates from templates with a green grass center patch).
    std::uint32_t non_snow_tiles = 0;

    std::vector<std::uint8_t> heights;
    std::vector<std::uint16_t> gfx;
    std::vector<std::uint8_t> fertility;
    std::vector<formats::insel::PlacedObject> gelaende;
    std::vector<formats::insel::PlacedObject> fluesse;

    struct OreRec {
        float x = 0.0f;
        float y = 0.0f;
        float h = 16.0f;
        std::uint32_t type = 1560u;
        std::uint16_t amount = 400u;
    };
    std::vector<OreRec> ores;
};

struct NativeTemplateInfo {
    std::size_t template_index = 0;
    std::uint16_t width = 0;
    std::uint32_t dry_tiles = 0;
    std::uint32_t mountain_tiles = 0;
    std::uint32_t non_snow_tiles = 0;
};

struct AuthenticTemplatePool {
    /// Non-native loaded templates per climate (0..5), split by size (80, 128, 256).
    std::array<std::vector<LoadedScpTemplate>, 6> non_native_256{};
    std::array<std::vector<LoadedScpTemplate>, 6> non_native_128{};
    std::array<std::vector<LoadedScpTemplate>, 6> non_native_80{};
    /// Metadata for native-settlement templates (80/128/256) per climate (0..5).
    std::array<std::vector<NativeTemplateInfo>, 6> native_std{};
};

/// Loads and indexes non-native 80/128/256 and native real .scp templates per climate from the
/// user's Anno 1503 installation. Used for starter selection and deduplication.
[[nodiscard]] AuthenticTemplatePool build_authentic_template_pool(const IslandTemplates& templates,
                                                                  const sim::TypeRegistry& types);

/// Produces an exact 180-degree rotated INSEL5 chunk buffer from a non-native `LoadedScpTemplate`,
/// preserving 100% original Anno 1503 terrain diagonal split, lighting, objects, rivers, and ores.
[[nodiscard]] std::optional<std::vector<std::uint8_t>>
rotate_scp_180(const LoadedScpTemplate& tpl, const sim::TypeRegistry& types);

/// Smooths out isolated unfertile 1x1 speckles and boosts overly arid flat-land patches on
/// randomly generated islands (all climates and sizes) so plains are reliably fertile while
/// keeping any remaining arid zones organic and cohesive. Pure deterministic integer math.
void smooth_and_boost_island_fertility(std::uint16_t w, std::uint16_t h, std::uint8_t climate,
                                       const std::vector<std::uint8_t>& height,
                                       std::vector<std::uint8_t>& fertility);

} // namespace anno::sim_load
