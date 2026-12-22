#pragma once

#include <anno/render/river.hpp>

namespace anno::render::river {

/// Ground-contact obstacles represented by the Anlagen PRODTYPE records.
bool is_obstacle_anlage(const formats::anlagen::AnlagenFile& anlagen, std::uint32_t id);

namespace detail {

/// World-space core bounds and crown height, in tiles and HEIGHT units respectively.
/// A tapered rock raises the bed at its perimeter. A rigid support reaches the bed.
struct ObstacleFootprint {
    float x, y, radius_x, radius_y, crown;
    bool support = false;
};

void apply_obstacle(RiverMask& mask, const ObstacleFootprint& obstacle, float min_depth);

/// Intersect the placed, full-resolution Z sprite with each wet cell it touches.
/// The placement is the sprite anchor in island-local tiles and HEIGHT units.
void apply_rock(RiverMask& mask, const Rgba& image, int anchor_x, int anchor_y, float x, float y,
                float base, float min_depth);

} // namespace detail
} // namespace anno::render::river
