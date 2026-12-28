#include <anno/render/ground_list.hpp>

#include <algorithm>
#include <cmath>

#include <anno/render/iso.hpp>
#include <anno/render/scene.hpp>
#include <anno/render/sea.hpp>

namespace anno::render {

namespace {

/// Pixels river content can reach beyond the boxes below: the fall, mouth and bed mask blur
/// (2r + 1 with r = th / 10, 9 px at zoom group 0). Generous on purpose.
constexpr int kRiverPadPx = 32;
/// Tiles beyond a river corner whose positions can read it: river_level reads the four
/// corners of a position's tile, so a corner reaches the tiles on its four sides; one more
/// for rounding at the tile edges.
constexpr float kCornerReachTiles = 2.0F;
/// Tiles around a river piece's footprint, and around a fall or river sprite without bounds.
constexpr float kPieceReachTiles = 2.0F;
constexpr float kSpriteReachTiles = 6.0F;

} // namespace

std::optional<Rect> chunk_river_box(const Scene& scene, std::size_t group, Rect rect) {
    if (group >= kGroups) {
        return rect;
    }
    const float tw = static_cast<float>(kTile[group].w);
    const float th = static_cast<float>(kTile[group].h);
    // The highest ground (255 HEIGHT units) lifts a tile at most this far up.
    const float raise = ground_px_per_unit(group, scene.lift) * 255.0F;
    const Rect grown{rect.x - kRiverPadPx, rect.y - kRiverPadPx, rect.w + 2 * kRiverPadPx,
                     rect.h + 2 * kRiverPadPx};
    std::optional<Rect> box;
    // A hit (scene pixels), grown by the pad and clipped to the chunk.
    auto add = [&](Rect hit) {
        const Rect g{hit.x - kRiverPadPx, hit.y - kRiverPadPx, hit.w + 2 * kRiverPadPx,
                     hit.h + 2 * kRiverPadPx};
        if (const auto c = g.intersect(rect)) {
            box = box ? box->unite(*c) : *c;
        }
    };
    for (const auto& p : scene.layouts[group]) {
        if (!p.bounds.intersect(grown)) {
            continue;
        }
        const int ox = p.offset.first, oy = p.offset.second;
        // The screen extent (scene pixels) of tile-space box [x0, x1] x [y0, y1] (island tiles,
        // lifted by the highest ground).
        auto tiles_box = [&](float x0, float y0, float x1, float y1) {
            const float sx0 = (y0 - x1) * tw / 2.0F, sx1 = (y1 - x0) * tw / 2.0F;
            const float sy0 = (x0 + y0) * th / 2.0F - raise, sy1 = (x1 + y1) * th / 2.0F;
            const int ix0 = static_cast<int>(std::floor(sx0)) + ox;
            const int iy0 = static_cast<int>(std::floor(sy0)) + oy;
            const int ix1 = static_cast<int>(std::ceil(sx1)) + ox;
            const int iy1 = static_cast<int>(std::ceil(sy1)) + oy;
            add(Rect{ix0, iy0, ix1 - ix0 + 1, iy1 - iy0 + 1});
        };
        const auto& lists = scene.island_lists(p.index);
        for (const auto* list : {&lists.falls_below, &lists.falls_above, &lists.river_sprites}) {
            for (const auto& q : *list) {
                if (const auto b = scene.object_bounds(p.index, q, group)) {
                    add(*b);
                } else {
                    const float x = q.first.x, y = q.first.y;
                    tiles_box(x - kSpriteReachTiles, y - kSpriteReachTiles, x + kSpriteReachTiles,
                              y + kSpriteReachTiles);
                }
            }
        }
        for (const auto& [x, y, w, h, level] : scene.river_pieces(p.index)) {
            tiles_box(static_cast<float>(x) - kPieceReachTiles,
                      static_cast<float>(y) - kPieceReachTiles,
                      static_cast<float>(x + w) + kPieceReachTiles,
                      static_cast<float>(y + h) + kPieceReachTiles);
        }
        if (!scene.river_pieces(p.index).empty()) {
            if (const sea::IslandWater* iw = scene.island_water_info(p.index);
                iw != nullptr && iw->w > 0) {
                for (std::size_t i = 0; i < iw->river.size(); ++i) {
                    if (std::isnan(iw->river[i])) {
                        continue;
                    }
                    const float x = static_cast<float>(i % iw->w),
                                y = static_cast<float>(i / iw->w);
                    tiles_box(x - kCornerReachTiles, y - kCornerReachTiles,
                              x + kCornerReachTiles, y + kCornerReachTiles);
                }
            }
        }
    }
    return box;
}

bool chunk_may_have_rivers(const Scene& scene, std::size_t group, Rect rect) {
    return chunk_river_box(scene, group, rect).has_value();
}

GroundList ground_list(const Scene& scene, std::size_t group, Rect rect) {
    GroundList out;
    out.rect = rect;
    out.group = static_cast<std::uint32_t>(group);
    for (const auto& p : scene.layouts[group]) {
        const auto r = p.bounds.intersect(rect);
        if (!r) {
            continue;
        }
        const auto* g = scene.island_grids(p.index);
        if (g == nullptr) {
            continue;
        }
        const auto& island = scene.islands[p.index];
        const std::size_t w = island.width, h = island.height;
        // draw_ground_grids draws nothing from short grids.
        if (w == 0 || h == 0 || g->first.size() < w * h || g->second.size() < w * h) {
            continue;
        }
        const Rect local{r->x - p.offset.first, r->y - p.offset.second, r->w, r->h};
        const auto order = ground_tile_order(w, h, g->second, group, scene.lift, local);
        GroundSegment seg;
        seg.island = static_cast<std::uint32_t>(p.index);
        seg.off_x = p.offset.first;
        seg.off_y = p.offset.second;
        seg.clip = *r;
        seg.first = static_cast<std::uint32_t>(out.tiles.size());
        seg.count = static_cast<std::uint32_t>(order.size());
        for (const std::size_t t : order) {
            out.tiles.push_back(static_cast<std::uint32_t>(t));
        }
        out.segments.push_back(seg);
    }
    return out;
}

} // namespace anno::render
