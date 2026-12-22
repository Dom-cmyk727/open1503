// The ground of a chunk as a tile list for the GPU ground pass:
// which tiles draw_ground_grids would draw into the chunk, in its order, per island segment.
// The GPU repeats the CPU rasteriser per pixel from this list (gpu.wgsl ground_*_cs) and
// derives the ground, terrain and sea field planes from it, so a chunk built with
// ChunkBuilder::GpuGround carries no ground, probe or terrain pixels, and field pixels only
// where river content can reach (river_box).
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include <anno/render/rect.hpp>

namespace anno::render {

class Scene;

/// One island's part of a chunk: the CPU's local canvas of Scene::ground_with_probe.
struct GroundSegment {
    /// Index into Scene::islands.
    std::uint32_t island = 0;
    /// Scene position of the island's local point (0, 0) (Placement::offset).
    std::int32_t off_x = 0, off_y = 0;
    /// Island bounds ∩ chunk rect, scene pixels: the island draws nothing outside.
    Rect clip;
    /// The segment's tiles: GroundList::tiles[first, first + count).
    std::uint32_t first = 0, count = 0;
};

/// The ground tiles of one chunk, in draw_ground_grids' order per segment, segments in layout
/// order (later ones drawn over earlier ones).
struct GroundList {
    Rect rect;
    std::uint32_t group = 0;
    std::vector<GroundSegment> segments;
    /// Tile index y * island width + x.
    std::vector<std::uint32_t> tiles;
    /// Where river content can reach (chunk_river_box): the CPU's sea field there (Chunk::field
    /// layout, row-major over river_box), which replaces the GPU's.
    std::optional<Rect> river_box;
    std::vector<std::uint8_t> river_field;
    [[nodiscard]] std::size_t bytes() const {
        return segments.capacity() * sizeof(GroundSegment) + tiles.capacity() * 4 +
               river_field.capacity();
    }
};

/// Whether chunk `rect` at `group` may show river content: enhanced river water (field flag bit
/// 1), waterfall, mouth or bed masks, or a river flow lattice. Conservative: it may say true
/// where there is none, never false where there is some (ground_gpu_test checks that over
/// every chunk of the test scenes).
[[nodiscard]] bool chunk_may_have_rivers(const Scene& scene, std::size_t group, Rect rect);
/// The part of chunk `rect` river content may reach (the union of the river elements' padded
/// boxes, clipped to the chunk); nullopt where chunk_may_have_rivers is false.
[[nodiscard]] std::optional<Rect> chunk_river_box(const Scene& scene, std::size_t group, Rect rect);

/// The ground list of chunk `rect` at built level `group`.
[[nodiscard]] GroundList ground_list(const Scene& scene, std::size_t group, Rect rect);

} // namespace anno::render
