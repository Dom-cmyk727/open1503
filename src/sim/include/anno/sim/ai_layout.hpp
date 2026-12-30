// Pure-function urban town plan for the improved AI mode (Phase B).
// Computes a fixed civic center, registry-sized reserved plaza, and double-row housing block
// rotations purely from immutable terrain, Kontor anchor, and TypeRegistry data — zero saved state.
#pragma once

#include <cstdint>

#include <anno/sim/config.hpp>
#include <anno/sim/ids.hpp>
#include <anno/sim/island.hpp>
#include <anno/sim/types.hpp>

namespace anno::sim {

/// Fixed civic center and zoned plaza reservation derived solely from terrain, anchor, and
/// registry building footprints. Recomputed identically every census; never persisted.
struct AiTownPlan {
    TileXY civic_center{0, 0};
    TileRect plaza{0, 0, 0, 0}; ///< reserved plaza rectangle (width x height tiles)
    std::int32_t north_y0 = 0;  ///< North monument strip [north_y0, north_y1]
    std::int32_t north_y1 = 0;
    std::int32_t core_y0 = 0;   ///< Civic core strip [core_y0, core_y1]
    std::int32_t core_y1 = 0;
    std::int32_t south_y0 = 0;  ///< South monument strip [south_y0, south_y1]
    std::int32_t south_y1 = 0;

    [[nodiscard]] bool valid() const { return plaza.w > 0u && plaza.h > 0u; }

    /// Whether footprint `(x, y, fw, fh)` overlaps the plaza expanded by `margin` tiles on each
    /// side (use margin = 1 for houses/farms to preserve the perimeter ring avenue).
    [[nodiscard]] bool overlaps_plaza(std::int32_t x, std::int32_t y, std::uint32_t fw,
                                      std::uint32_t fh, std::int32_t margin = 0) const {
        if (!valid()) {
            return false;
        }
        const std::int32_t x0 = plaza.x0 - margin;
        const std::int32_t y0 = plaza.y0 - margin;
        const std::int32_t x1 = plaza.x0 + static_cast<std::int32_t>(plaza.w) + margin;
        const std::int32_t y1 = plaza.y0 + static_cast<std::int32_t>(plaza.h) + margin;
        return x < x1 && x + static_cast<std::int32_t>(fw) > x0 && y < y1 &&
               y + static_cast<std::int32_t>(fh) > y0;
    }

    /// Whether tile `(x, y)` lies strictly inside one of the two reserved monument strips (and
    /// thus should stay free of through-roads until a monument stands beside it).
    [[nodiscard]] bool in_monument_strip(std::int32_t x, std::int32_t y) const {
        if (!valid() || x < plaza.x0 || x >= plaza.x0 + static_cast<std::int32_t>(plaza.w)) {
            return false;
        }
        return (y >= north_y0 && y <= north_y1) || (y >= south_y0 && y <= south_y1);
    }

    /// Whether footprint `(x, y, fw, fh)` fits completely inside `[y0, y1]` within the plaza's
    /// horizontal span.
    [[nodiscard]] bool fits_in_band(std::int32_t x, std::int32_t y, std::uint32_t fw,
                                    std::uint32_t fh, std::int32_t band_y0,
                                    std::int32_t band_y1) const {
        if (!valid()) {
            return false;
        }
        return x >= plaza.x0 &&
               x + static_cast<std::int32_t>(fw) <= plaza.x0 + static_cast<std::int32_t>(plaza.w) &&
               y >= band_y0 && y + static_cast<std::int32_t>(fh) - 1 <= band_y1;
    }
};

/// Computes the fixed civic center and registry-sized plaza purely from immutable island terrain
/// (`VertexGrid` heights >= 32, flat 4-corner tiles) and `anchor` (Kontor tile). Never inspects
/// buildings, roads, trees, or tile ownership so the plan never drifts as the city grows.
[[nodiscard]] AiTownPlan ai_compute_town_plan(const Island& isl, const TypeRegistry& types,
                                              TileXY anchor,
                                              std::optional<std::uint32_t> city_owner = std::nullopt,
                                              std::uint32_t neutral_owner = 0u);

/// Returns the best rotation (0..3) for a house starting at `base_house` (e.g. Pioneer 501) in a
/// 2x2 double-row block (8x8 footprint, period 9x9) so that 100% of variants across its entire
/// upgrade ladder open a walkable door onto at least one of its two adjacent block streets
/// (`face_south ? +y : -y` or `face_east ? +x : -x`).
[[nodiscard]] std::uint8_t ai_house_corner_rotation(const TypeRegistry& types, const SimConfig& cfg,
                                                    TypeId base_house, bool face_south,
                                                    bool face_east);

/// Counts how many house variants across `base_house`'s upgrade chain have at least one walkable
/// door exiting onto either of the corner's two street sides at `rotation`, alongside total count.
struct AiHouseDoorCoverage {
    std::uint32_t covered = 0;
    std::uint32_t total = 0;
};
[[nodiscard]] AiHouseDoorCoverage ai_house_chain_door_coverage(const TypeRegistry& types,
                                                               const SimConfig& cfg,
                                                               TypeId base_house,
                                                               std::uint8_t rotation,
                                                               bool face_south, bool face_east);

} // namespace anno::sim
