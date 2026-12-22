// The placement ghost as the original shows it (UI-GHOST-1;
// section 5.1). Four states, chosen in the window from the sim's own verdict on the record a click
// would send (World::check_build_record, asked through PlayRunner::request_build_probe), never from
// a partial check of the window's:
//  - hidden: nothing armed, an empty footprint, or the pointer over the drawn chrome;
//  - refused: the site is refused; a 1-pixel 0xffff00 outline of the footprint along its tile
//    corners, no building and no radius;
//  - unaffordable: the site is legal but the cost is not in stock (Reject::CannotAfford); as valid,
//    but the building hides while the blink phase is 1 (the chunk draw's real-tile copy, AnnoWelt
//    ); the radius outline does not blink;
//  - valid: the building plus the action-radius outline, 0xffff00.
// The blink is one accumulator per view on the window's clock:
// add the frame's milliseconds, and when the sum exceeds 699 subtract 699 and flip the phase. It is
// window state only: never sim state, never hashed.
// Everything here is pure (no SDL, no World); the window draws with it (viewer.cpp).
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <anno/app/loader.hpp>
#include <anno/assets/texture.hpp>
#include <anno/formats/anlagen.hpp>
#include <anno/render/iso.hpp>
#include <anno/render/picking.hpp>
#include <anno/render/scene.hpp>
#include <anno/sim/reject.hpp>
#include <anno/sim/types.hpp>

namespace anno::sim {
struct SearchArea;
}

namespace anno::app {

enum class GhostState : std::uint8_t { Hidden, Refused, Unaffordable, Valid };

/// "hidden", "refused", "unaffordable", "valid" (the `tool.ghost` fact).
[[nodiscard]] std::string_view ghost_state_name(GhostState state);

/// What the state is chosen from.
struct GhostInputs {
    /// The tool builds (on, not demolishing, a type selected) and the pointer is over a map tile
    /// (DevTool::ghost_hover: anywhere on the map, UI-GHOST-1 R1; off the city's island the sim's
    /// verdict refuses, as the original draws the refused footprint everywhere).
    bool armed = false;
    /// The selected type's footprint has no tile (nothing is drawn).
    bool footprint_empty = false;
    /// The pointer is over drawn chrome (the panel, the status bar). HE-observed, GOG unread
    /// (OQ-757): the History Edition hides the ghost and its radius outline there (ui_9 4:03-4:05).
    bool pointer_on_chrome = false;
    /// The sim's verdict on exactly the record a click at the hovered tile would send; nullopt
    /// while the answer for that record has not been published yet.
    std::optional<sim::Reject> verdict;
};

/// The state, in the priority hidden > refused > unaffordable > valid. A verdict of None is
/// valid, CannotAfford (step 6 of Build's check, which runs after every site test) unaffordable,
/// any other reject refused. While the verdict is pending the state shown before (`previous`) is
/// kept, so a pointer moving tile by tile does not flash the ghost off for a turn; with nothing
/// shown before (previous hidden) it stays hidden until the answer comes (one turn at most).
[[nodiscard]] GhostState ghost_state(const GhostInputs& in, GhostState previous);

/// The blink threshold: `cmp ax, 0x2bb` (699 ms; HE measures 0.700 s on and
/// 0.700 s off at 80 fps, (1)).
inline constexpr std::uint64_t kGhostBlinkThresholdMs = 699;

/// The blink phase (frame +0x1420/+0x1422). Starts shown with an
/// empty accumulator (the reset, sets phase 0).
class GhostBlink {
  public:
    /// One frame of `dt_ms` window milliseconds: `acc += dt; if (acc > 699) { acc -= 699; flip }`,
    /// at most one flip per call, the surplus kept, as the original (a frame longer than 1398 ms
    /// leaves more than 699, and the next frames flip once each until it is spent). True when the
    /// phase flipped.
    bool advance(std::uint64_t dt_ms);
    /// Phase 1: the unaffordable ghost's building is hidden.
    [[nodiscard]] bool hidden() const { return phase_; }
    [[nodiscard]] std::uint64_t accumulator() const { return acc_; }
    /// Flips so far.
    [[nodiscard]] std::uint64_t flips() const { return flips_; }
    /// The milliseconds after which the next advance flips (at least 1).
    [[nodiscard]] std::uint64_t ms_to_flip() const {
        return acc_ > kGhostBlinkThresholdMs ? 1 : kGhostBlinkThresholdMs + 1 - acc_;
    }

  private:
    std::uint64_t acc_ = 0;
    bool phase_ = false;
    std::uint64_t flips_ = 0;
};

/// The radius outline's half-width per row, w[0..r]: a
/// midpoint-circle loop over r*r and (r-1)*r with odd steps, plus 1 on the outer rows
/// r - (r+1)/4 .. r when r <= 3. Row cy +- i spans the tiles cx - w[i] .. cx + w[i].
[[nodiscard]] std::vector<std::uint32_t> radius_half_widths(std::uint32_t radius);

/// A footprint in world tiles (corner x0, y0; w x h tiles).
struct GhostBox {
    std::int64_t x0 = 0, y0 = 0;
    std::uint32_t w = 0, h = 0;
};

/// One unit edge between two adjacent world tile corners.
struct CornerEdge {
    std::int64_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    friend bool operator==(const CornerEdge&, const CornerEdge&) = default;
};

/// The footprint rectangle's boundary, one edge per tile side (four strips
/// with one vertex per tile corner). Empty for an empty box.
[[nodiscard]] std::vector<CornerEdge> footprint_outline(const GhostBox& box);

/// The boundary of the radius disc: the tiles (cx + dx, cy + dy) with |dy| <= r and |dx| <= w[|dy|]
/// (radius_half_widths), cx = x0 + (w - 1) / 2, cy = y0 + (h - 1) / 2.
/// Edges with a corner below 0 are dropped (the original clips to the map, slots +0x54/+0x58; the
/// window does not know the map's far edge, so only the near one is applied). That the strips
/// outline exactly these tiles is L (OQ-756). Empty for an empty box. In ascending order.
[[nodiscard]] std::vector<CornerEdge> radius_outline(const GhostBox& box, std::uint32_t radius);

/// Exact resident search boundary, including the second centre of an even footprint.
[[nodiscard]] std::vector<CornerEdge> service_outline(const sim::SearchArea& area);

/// The outline's colour (the same 0xffff00 for both outlines in GOG; the
/// History Edition draws the radius green, the packet follows GOG).
inline constexpr std::uint32_t kGhostOutlineRgb = 0xFFFF00;

/// ADAPTATION (default off, --occupied-outline on|off): outline colour for blocking
/// building/object footprint(s) when a placement preview is refused with Reject::Occupied.
inline constexpr std::uint32_t kOccupiedOutlineRgb = 0xFF4040;

/// Preview removal of demolishable tile objects (trees, roads, plazas, fences, walls, crops).
/// Decorative grass, natural rocks, and real buildings stay visible.
[[nodiscard]] constexpr Cover demolition_preview_cover(std::int64_t x0, std::int64_t y0,
                                                        std::int64_t x1, std::int64_t y1) {
    return Cover{x0, y0, x1, y1, false, /*trees_only=*/false, /*replace_any=*/false,
                 /*demolish_tile_objects=*/true};
}

/// Sorted indices into `scene.island_lists(island).other` whose flag-0x20 static objects lie under
/// any shown ghost `Cover` in `covers` and satisfy `overwrites()` (so flag-0x10 rocks stay visible
/// under flag-0x10 mines while flag-0x20 trees/crops/stones hide).
[[nodiscard]] std::vector<std::size_t>
collect_suppressed_object_indices(const render::Scene& scene, std::size_t island,
                                  std::span<const Cover> covers);

/// Inputs for finding which existing footprint(s) block `target` (`Reject::Occupied`).
struct BlockingQuery {
    GhostBox target;
    std::int32_t island_x0 = 0, island_y0 = 0;
    std::span<const SceneBuilding> buildings;
    const sim::TypeRegistry* registry = nullptr;
    const formats::anlagen::AnlagenFile* anlagen = nullptr;
    std::span<const SceneTileObject> tile_objects;
    std::span<const render::Prepared> static_objects;
};

/// World-tile footprints overlapping `q.target` that explain `Reject::Occupied` (blocking placed
/// buildings and live tile objects, falling back to non-overlappable static scenery).
[[nodiscard]] std::vector<GhostBox> occupied_blocking_boxes(const BlockingQuery& q);

/// Deduplicated perimeter edges of all boxes in `boxes`.
[[nodiscard]] std::vector<CornerEdge> blocking_footprint_outline(std::span<const GhostBox> boxes);

/// ADAPTATION (accepted by the orchestrator, 2026-11-17): the lift above the ground, 2 x 0.04
/// , applied in the rebuild's HEIGHT units. The original's height unit for
/// this lift is not established; the difference is below a pixel either way.
inline constexpr double kGhostOutlineLift = 0.08;

/// Where a world corner is drawn: the frame's tile geometry and screen map, the city island's
/// placement rounding (placement_rounding) and the ground height at a world point.
struct OutlineProjection {
    render::PickGeometry geometry;
    render::ScreenMap map;
    std::pair<double, double> rounding{0.0, 0.0};
    std::function<double(double u, double v)> height;
};

/// The drawable pixel of world corner (u, v): the pick's forward rule (render::corner_point at the
/// ground height plus kGhostOutlineLift, plus the rounding), through the screen map.
[[nodiscard]] std::pair<double, double> project_corner(const OutlineProjection& p, double u,
                                                       double v);

/// Draws `edges` as 1-pixel lines (Bresenham between the projected corners' pixels) of `rgb`
/// into an XRGB8888 frame of w x h pixels, clipped to it. Returns the pixels written.
std::uint64_t draw_outline_xrgb(std::span<const CornerEdge> edges, const OutlineProjection& p,
                                std::uint32_t* xrgb, int w, int h, std::uint32_t rgb);

/// The same into a straight-alpha RGBA image, opaque, only where the image is fully transparent:
/// the drawn chrome stays on top (the GPU path's UI overlay). Returns the pixels written.
std::uint64_t draw_outline_rgba_under(std::span<const CornerEdge> edges, const OutlineProjection& p,
                                      assets::Rgba& canvas, std::uint32_t rgb);

/// Pale range line with a dark one-pixel border, both beneath existing chrome.
void draw_range_rgba_under(std::span<const CornerEdge> edges, const OutlineProjection& p,
                           assets::Rgba& canvas);

/// High-contrast two-tone display-scaled demolition marquee (crimson when demolishable tiles are
/// targeted, light gray otherwise), drawn strictly beneath existing HUD chrome.
std::uint64_t draw_demolish_marquee_rgba_under(std::span<const CornerEdge> edges,
                                               const OutlineProjection& p, assets::Rgba& canvas,
                                               bool active, float ui_scale = 1.0f);

} // namespace anno::app
