#pragma once

#include <anno/render/iso.hpp>

namespace anno::render::river {
class RiverFlow;
struct Outlet;
}

namespace anno::render::cascade {

/// Scene-space projection of a waterfall's crest and receiving water surface.
/// drop_pixels is the world height difference projected vertically. phase
/// is in [0, 1] and should be anchored to the marker's world coordinates.
struct Marker {
    float lip_x, lip_y;
    float pool_x, pool_y;
    float half_width, drop_pixels, phase;
    float rim_slope = 0.0F; ///< Projected cross-bank dy/dx, zero for an unfitted sheet.
    bool coastal = false;
};

struct Sample {
    float cross = 0.0F;     ///< Signed displacement across the sheet, in half-widths.
    float progress = 0.0F;  ///< Fraction of fall height, with (1, 1.35] for the pool.
    float phase = 0.0F;
    float coverage = 0.0F;
};

/// The visibility of this projected sheet is clipped by the caller's depth test.
Sample sample(const Marker& marker, float x, float y);

/// Authored water pieces in the same island-local coordinate system.
struct Neighbours {
    std::span<const Prepared> falls_above, falls_below, river;
};

Marker project(const Prepared& placed, std::pair<int, int> island_offset, std::size_t group,
               Lift lift, Neighbours nearby = {});

/// Fit a sea lip to a solved upstream cross-section. The receiving grid and
/// visible sheet then share the same impact location, width and head. Outlets
/// are a writable frame copy in world coordinates. Returns the affected jet
/// so adjacent lips never accelerate it twice. The island solve stays immutable.
river::Outlet* couple(Marker& marker, const river::RiverFlow& flow, float island_x, float island_y,
                       std::span<river::Outlet> outlets, std::size_t group, Lift lift);

/// Brightness and shallow-water tint for the descending sheet and impact.
Shade shade(Sample value, std::uint64_t time_ms, float detail);

} // namespace anno::render::cascade
