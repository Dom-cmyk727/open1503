// Authentic real-.scp Super-Island Compositor for Enhanced Endless worlds.
// Composes oversized super-continents (384x384, 448x448, and Prairie 256x256+) exclusively by
// seamlessly fusing real shipped Anno 1503 .scp templates of the exact same climate (0/180-deg
// oriented so coastlines, 3D cliffs/mountains, biome forests, waterfalls/rivers, and ores remain
// 100% authentic Anno 1503 artwork with zero synthetic noise terrain).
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
    std::uint32_t river_pieces = 0;
    /// Dominant Felder.tex texture ID on deep-interior flat h=48 meadow tiles (used to match
    /// sub-biome ground tone across fused lobes so no abrupt grass-vs-sand seam occurs).
    std::uint8_t dominant_flat48_tex = 0;
    /// Fraction of flat h=48 tiles carrying GELAENDE foliage (0..1000).
    std::uint16_t foliage_permille = 0;
    /// Bitmask of river mouth exit directions relative to template center:
    /// bit 0 = North, bit 1 = East, bit 2 = South, bit 3 = West.
    std::uint8_t river_exit_mask = 0;
    /// Maximum terrain vertex height (Anno 1503 HEIGHT units; iconic massifs reach >= 112..160).
    std::uint8_t max_height = 0;
    /// Edition-neutral terrain & mountain beauty score (higher = soaring monolithic Anno 1503
    /// massifs & clean meadows; penalizes sawblade steep32 walls, bloated flat h=64 scree
    /// plateaus, scattered rock pimples, and wall-to-wall confetti foliage).
    std::int32_t quality_score = 0;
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
/// user's Anno 1503 installation. Used for starter selection, deduplication, and super-island fusion.
[[nodiscard]] AuthenticTemplatePool build_authentic_template_pool(const IslandTemplates& templates,
                                                                  const sim::TypeRegistry& types);

/// Produces an exact 180-degree rotated INSEL5 chunk buffer from a non-native `LoadedScpTemplate`,
/// preserving 100% original Anno 1503 terrain diagonal split, lighting, objects, rivers, and ores.
[[nodiscard]] std::optional<std::vector<std::uint8_t>>
rotate_scp_180(const LoadedScpTemplate& tpl, const sim::TypeRegistry& types);

struct SuperIslandRequest {
    std::uint32_t seed = 1503;
    std::uint32_t link_number = 1;
    std::uint16_t width = 384;
    std::uint16_t height = 384;
    std::uint8_t climate = 2; // 0=Polar, 1=Tundra, 2=Nord, 3=Prairie, 4=Jungle, 5=Steppe
    std::uint32_t min_ore_slots = 2;
    std::uint32_t default_ore_type = 1560; // EISENERZ
    bool prefer_river = true;
    bool starter_island = false;
    /// Template indices already used as anchor lobes on earlier super-islands in the same world
    /// (deprioritized so no two Huge continents look like clones).
    std::vector<std::size_t> avoid_templates;
    /// Optional output: receives the chosen anchor template index (template_index) for world-wide
    /// deduplication across super-islands.
    std::vector<std::size_t>* used_templates_out = nullptr;
};

/// Smooths out isolated unfertile 1x1 speckles and boosts overly arid flat-land patches on
/// randomly generated islands (all climates and sizes) so plains are reliably fertile while
/// keeping any remaining arid zones organic and cohesive. Pure deterministic integer math.
void smooth_and_boost_island_fertility(std::uint16_t w, std::uint16_t h, std::uint8_t climate,
                                       const std::vector<std::uint8_t>& height,
                                       std::vector<std::uint8_t>& fertility);

/// Composes a complete, deterministic INSEL5 chunk buffer (ANNO -> INSEL5) by fusing real shipped
/// .scp templates of `req.climate` onto a `req.width x req.height` canvas.
[[nodiscard]] std::optional<std::vector<std::uint8_t>>
compose_super_island(const SuperIslandRequest& req, const AuthenticTemplatePool& pool,
                     const sim::TypeRegistry& types);

} // namespace anno::sim_load
