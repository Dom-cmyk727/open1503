// Genuine 90-degree isometric map camera rotation helpers for OPEN1503:
// maps world coordinates/tiles/footprints/facings <-> rotated view space (0..3 quarter turns CW)
// and derives a view-rotated render::Scene sharing the base scene's textures & Anlagen backing.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include <anno/render/frame.hpp>
#include <anno/render/scene.hpp>
#include <anno/sim/ids.hpp>

namespace anno::app {

struct ViewRect {
    int x = 0;
    int y = 0;
    int w = 1;
    int h = 1;
};

/// Continuous world tile point (wx, wy) in [0, W] x [0, H] -> view point for `cam_rot` (0..3 CW).
[[nodiscard]] std::pair<double, double>
world_to_view_pt(double wx, double wy, int world_w, int world_h, std::uint8_t cam_rot);

/// Inverse of `world_to_view_pt`.
[[nodiscard]] std::pair<double, double>
view_to_world_pt(double vx, double vy, int world_w, int world_h, std::uint8_t cam_rot);

/// Integer world tile (wx, wy) in [0, W) x [0, H) -> view tile.
[[nodiscard]] sim::TileXY
world_to_view_tile(sim::TileXY w, int world_w, int world_h, std::uint8_t cam_rot);

/// Inverse of `world_to_view_tile`.
[[nodiscard]] sim::TileXY
view_to_world_tile(sim::TileXY v, int world_w, int world_h, std::uint8_t cam_rot);

/// Footprint rectangle [x, x+w) x [y, y+h) in world tiles -> view tiles.
[[nodiscard]] ViewRect
world_to_view_rect(int x, int y, int w, int h, int world_w, int world_h, std::uint8_t cam_rot);

/// Rotates a 16-direction world heading (dir16) into view space.
[[nodiscard]] inline std::uint8_t world_to_view_dir16(std::uint8_t dir16, std::uint8_t cam_rot) {
    return static_cast<std::uint8_t>((dir16 + (cam_rot & 3u) * 4u) & 15u);
}

/// Rotates a 4-direction building rotation into view space.
[[nodiscard]] inline std::uint8_t world_to_view_rot4(std::uint8_t rot, std::uint8_t cam_rot) {
    return static_cast<std::uint8_t>((rot + (cam_rot & 3u)) & 3u);
}

/// Builds a view-rotated render::Scene for `cam_rot` (returns `base` directly when cam_rot == 0).
/// Shares `base`'s Anlagen backing & GroundTextures with zero disk I/O.
[[nodiscard]] std::shared_ptr<const render::Scene>
rotate_scene_for_view(const std::shared_ptr<const render::Scene>& base, int world_w, int world_h,
                      std::uint8_t cam_rot);

struct RotatedScenePatch {
    std::shared_ptr<const render::Scene> scene;
    std::vector<render::ChunkKey> invalidated_keys;
};

/// Incrementally updates only `changed_islands` in an existing rotated scene `prev_rot` from
/// `base`, preserving all static rotated HEIGHT/GFXID records, unchanged islands, sea patterns,
/// and river flows, and returns the minimal rotated chunk keys to invalidate.
[[nodiscard]] RotatedScenePatch
update_rotated_scene_islands(const std::shared_ptr<const render::Scene>& prev_rot,
                             const std::shared_ptr<const render::Scene>& base,
                             std::span<const std::size_t> changed_islands, int world_w, int world_h,
                             std::uint8_t cam_rot);

} // namespace anno::app
