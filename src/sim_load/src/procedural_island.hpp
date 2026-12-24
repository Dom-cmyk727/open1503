// Deterministic integer-only procedural INSEL5 island synthesizer for Enhanced Endless worlds.
// Extracts authentic ground GFXID cells and GELAENDE scenery IDs from the user's loaded climate
// .scp templates at runtime (zero shipped assets, 100% edition-neutral).
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include <anno/sim/types.hpp>
#include <anno/sim_load/scenario_load.hpp>

namespace anno::sim_load {

struct ClimatePalette {
    // Solid ground GFXID cells with rotation bits (0..1) cleared: (texture << 8) | (u << 5) | (v << 2).
    std::vector<std::uint16_t> shallow;   // h in 1..20
    std::vector<std::uint16_t> beach;     // h in 21..44
    std::vector<std::uint16_t> flat_main; // h == 48 (dominant meadow/ground cells)
    std::vector<std::uint16_t> terrace;   // h == 64
    std::vector<std::uint16_t> rock_low;  // h in 72..104
    std::vector<std::uint16_t> rock_high; // h >= 105

    // Verified 1x1 GELAENDE object IDs sampled from real templates of this climate.
    std::vector<std::uint16_t> trees; // harvestable mature trees (BAUM / HOLZ)
    std::vector<std::uint16_t> flora; // overbuildable grass / bushes / flowers
    std::vector<std::uint16_t> rocks; // mountain & coastal rocks
    bool valid = false;
};

struct ProceduralPaletteSet {
    std::array<ClimatePalette, 6> by_climate{};
};

/// Scans representative loaded templates per climate (0..5) to build authentic ground & scenery
/// palettes. Never fails if a climate lacks templates (falls back to nearest valid climate).
[[nodiscard]] ProceduralPaletteSet extract_climate_palettes(const IslandTemplates& templates,
                                                            const sim::TypeRegistry& types);

struct ProceduralIslandRequest {
    std::uint32_t seed = 1503;
    std::uint32_t link_number = 1;
    std::uint16_t width = 256;
    std::uint16_t height = 256;
    std::uint8_t climate = 2; // 0=Polar, 1=Tundra, 2=Nord, 3=Prairie, 4=Jungle, 5=Steppe
    std::uint32_t min_ore_slots = 1;
    std::uint32_t default_ore_type = 1560; // EISENERZ
    bool prefer_river = true;
    bool starter_island = false;
};

/// Synthesizes a complete, deterministic INSEL5 chunk buffer (ANNO -> INSEL5) ready for both
/// sim::place_island_links() and render::Scene loading.
[[nodiscard]] std::optional<std::vector<std::uint8_t>>
synthesize_procedural_island(const ProceduralIslandRequest& req,
                             const ProceduralPaletteSet& palettes,
                             const sim::TypeRegistry& types);

} // namespace anno::sim_load
