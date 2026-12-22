// Per-pixel depth as the original's depth buffer.
//
// The original draws into a u16 depth buffer: u16 = floor(65536 · d) with
// d = 0.5 − 0.00023663246 · (x + y) − 0.00018957623 · up at view rotation 0, smaller = nearer
// (the live camera matrix,
// §9.1). A sprite pixel's depth is the sprite's base plus its signed z byte (Z formats) or a
// row ramp (V and H formats); a pixel is drawn when its depth is at most the buffer's.
//
// This renderer keeps D256 = 256 × that unit in i32 (no 16-bit wrap) and computes it from a
// point's scene screen row and height in integers, so the CPU paths and gpu.wgsl (depth_at
// there) give the same values bit for bit.
#pragma once

#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <anno/formats/figuren.hpp>
#include <anno/render/iso.hpp>
#include <anno/render/rect.hpp>

namespace anno::render::depth {

/// Original depth units (u16) per unit of world x + y: 65536 · 0.00023663246 (M: the camera
/// matrix's column 2).
inline constexpr double kPerTileSum = 65536.0 * 0.00023663246;
/// Original depth units per HEIGHT unit of a world point: 65536 · 0.00018957623 · 0.04.
inline constexpr double kPerHeight = 65536.0 * 0.00018957623 * 0.04;
/// D256 of the depth plane's zero row (0.5 · 65536 · 256).
inline constexpr std::int64_t kZero = 8388608;
/// No depth here (no terrain drawn, nothing written): the original's 0xFFFF clear.
inline constexpr std::int32_t kNone = std::numeric_limits<std::int32_t>::max();
/// `H` decals (roads, fields) test against bare terrain as if lifted by 48 HEIGHT units (in 1/64
/// units): a road's byte is a cell minimum rounded down to 16 on up to a 32-unit slope, a field's
/// the floor of its corner mean with no slope test, so a plane through the bare byte sinks under its
/// own sloped tile and the decal vanishes there (depth.md 2.1). Against a pixel an object already
/// wrote, the bare plane is kept, so decals never paint over standing objects. Same in gpu.wgsl.
inline constexpr std::int64_t kFlatSlack64 = 64 * 48;

/// The integer constants of one zoom group (8 fractional bits).
struct Params {
    /// D256 per two scene rows, times 256: round(256 · 256 · kPerTileSum / th).
    std::int32_t ca = 0;
    /// D256 per h64 (1/64 HEIGHT unit) at a fixed scene row, times 256:
    /// round(256 · 4 · (2 · kPerTileSum · L / th + kPerHeight)), L = lift px per HEIGHT unit.
    std::int32_t cb = 0;
    /// The V formats' row ramp (an upright surface), anchored at the frame's anchor row: D256 per
    /// row, times 256: round(256 · 256 · kPerHeight / L) ( starts at
    /// depth − anchor row · slope, the slope that computes from (0, 10, 0);
    /// brush +4 = 0x3dc9 / 65536 = 0.24135 per row at group 0, measured).
    std::int32_t sv = 0;
    /// The H formats' row ramp (a flat decal): the flat ground's D256 per row, times 256, −2 · ca.
    /// pixel() evaluates H pixels as the flat plane through the anchor at the pixel centre, which
    /// this is the slope of ( with the slope, which computes
    /// from (10, 0, 11) and (10, 0, 10): the original's flat-ground slope, −0.752 per row at
    /// group 0; this renderer's ground is −0.7385 per row, its tile 42 px high,
    /// ).
    std::int32_t sh = 0;
    /// Reconciles Class::Z baked camera row slope (`41.2402 / 2^g`) against integer tile height
    /// `kTile[g].h` (`42 / 21 / 10`): D256 per row from anchor_row, times 256.
    std::int32_t sz_corr = 0;
    bool operator==(const Params&) const = default;
};

/// The constants of `group` with the height scale `lift`.
Params params(std::size_t group, Lift lift);
/// Lift pixels per HEIGHT unit at `group`, scaled by 256 (8 fractional bits), for terrain-draped
/// road decals (`object_flags::kDrapedRoad`).
std::int32_t lift_q8(std::size_t group, Lift lift);
/// Vertical screen-row padding (pixels) of a draped road decal's box at `lq8` (covers up to
/// 36 HEIGHT units of corner offset from the tile's `0xF0`-quantised height byte).
inline constexpr int drape_pad_px(std::int32_t lq8) {
    return lq8 > 0 ? static_cast<int>(((2304 * lq8 + 8192) >> 14) + 2) : 0;
}
/// Screen-to-sprite row shift `dy` (pixels) of a draped road decal at terrain height `th`
/// (1/64 HEIGHT units) relative to `h_ref64` (`64 * byte0f`), matching `gpu.wgsl`.
inline constexpr int drape_dy(std::uint16_t th, std::int32_t h_ref64, std::int32_t lq8) {
    const std::int32_t raw = std::int32_t{th} - h_ref64;
    const std::int32_t dh64 = raw < -16384 ? -16384 : (raw > 16384 ? 16384 : raw);
    return static_cast<int>((dh64 * lq8 + 8192) >> 14);
}
/// Floor row shift `dy0` and 4-bit subpixel fraction `frac` (`0..15`) of a draped road decal,
/// matching `gpu.wgsl` bit-for-bit (`frac == 0` on flat `th == h_ref64`).
inline constexpr std::pair<int, std::uint32_t>
drape_shift_q14(std::uint16_t th, std::int32_t h_ref64, std::int32_t lq8) {
    const std::int32_t raw = std::int32_t{th} - h_ref64;
    const std::int32_t dh64 = raw < -16384 ? -16384 : (raw > 16384 ? 16384 : raw);
    const std::int32_t q14 = dh64 * lq8;
    return {static_cast<int>(q14 >> 14), static_cast<std::uint32_t>((q14 >> 10) & 15)};
}
/// Zoom-invariant directional slope shading factor (`[196..276]`, `256` = 1.00 on flat ground)
/// calibrated to Anno 1503's baked ramp lighting (`~1.02x` sunlit NW rise, `~0.76x` shadowed SE
/// back-slope), using one-sided fallback at chunk/target borders so chunk seams stay continuous.
inline constexpr std::uint32_t drape_shade_q8(std::uint16_t th, std::uint16_t th_l,
                                              std::uint16_t th_r, std::uint16_t th_u,
                                              std::uint16_t th_d, std::int32_t lq8) {
    constexpr std::uint16_t kNoH = 0xFFFFU;
    if (th == kNoH || lq8 <= 0) {
        return 256U;
    }
    const std::int32_t t = std::int32_t{th};
    const bool hl = th_l != kNoH, hr = th_r != kNoH;
    const bool hu = th_u != kNoH, hd = th_d != kNoH;
    const std::int32_t gx = (hl && hr) ? (std::int32_t{th_r} - std::int32_t{th_l})
                          : hr         ? 2 * (std::int32_t{th_r} - t)
                          : hl         ? 2 * (t - std::int32_t{th_l})
                                       : 0;
    const std::int32_t gy = (hu && hd) ? (std::int32_t{th_d} - std::int32_t{th_u})
                          : hd         ? 2 * (std::int32_t{th_d} - t)
                          : hu         ? 2 * (t - std::int32_t{th_u})
                                       : 0;
    const std::int32_t cgx = gx < -16384 ? -16384 : (gx > 16384 ? 16384 : gx);
    const std::int32_t cgy = gy < -16384 ? -16384 : (gy > 16384 ? 16384 : gy);
    const std::int32_t sx_q4 = (cgx * lq8) >> 10;
    const std::int32_t sy_q4 = (cgy * lq8) >> 10;
    const std::int32_t dot = -(sx_q4 + 2 * sy_q4);
    const std::int32_t d = dot >> 1;
    const std::int32_t delta = d < -60 ? -60 : (d > 20 ? 20 : d);
    return static_cast<std::uint32_t>(256 + delta);
}

/// D256 of the point at twice the scene row `y2` (2 · y for a point, 2 · y + 1 for a pixel
/// centre) and height h64 (1/64 HEIGHT units): kZero − floor((ca · y2 + cb · h64) / 256).
std::int32_t at(const Params& p, std::int64_t y2, std::int64_t h64);

/// at() split at a row origin, as the GPU evaluates it within a chunk: at(p, y2o + y2, h) ==
/// origin.base − floor_div(origin.frac + p.ca · y2 + p.cb · h, 256) for |y2|, h small enough
/// for i32 products (a chunk's rows).
struct Origin {
    std::int32_t base = 0;
    std::int32_t frac = 0;
};
Origin origin(const Params& p, std::int64_t y2o);

/// How a frame format meets the depth buffer.
enum class Class : std::uint8_t {
    /// No test, no write (shadows; units keep their former drawing).
    None = 0,
    /// base + 256 · z per pixel (RGBZ, RGBAZ, RGBZM, RGBWZ).
    Z = 1,
    /// base + the upright row ramp from the anchor row (RGBV, RGBAV).
    V = 2,
    /// The flat plane through the anchor (RGBH, RGBAH).
    H = 3,
};
/// The format's class and write rule: whether its drawn pixels write (RGBZ, RGBZM, RGBV and
/// RGBAZ do; RGBAV, RGBH and RGBAH never), and whether its level-1 (50 %) pixels skip the write
/// (RGBAZ).
struct Rule {
    Class cls = Class::None;
    bool writes = false;
    bool skip_half = false;
    bool operator==(const Rule&) const = default;
};
Rule rule(formats::figuren::FrameFormat format);

/// The alpha of a level-1 pixel (figure::kLevelAlpha[1]).
inline constexpr std::uint8_t kHalfAlpha = 128;

/// The depth buffer of a scene rectangle while objects are drawn into it.
struct Target {
    Rect rect;
    Params params;
    /// Per pixel of `rect` (row-major) D256, kNone where nothing is.
    std::vector<std::int32_t> d;
    /// Per pixel: the last object pixel drawn here was depth-tested (1) or not (0).
    std::vector<std::uint8_t> tested;
    /// Per pixel: an object wrote `d` (1), or it is still the terrain's (0); empty = all terrain.
    std::vector<std::uint8_t> written;
    /// Per pixel of `rect` (row-major) terrain height (1/64 HEIGHT units, kNoTerrain = none) when
    /// built via `from_terrain`, and `lift_q8` (> 0 when `Scene::drape_roads` is enabled).
    std::vector<std::uint16_t> terrain;
    std::int32_t lift_q8 = 0;

    /// A target over `rect` from the terrain heights seen there (1/kTerrainScale HEIGHT units,
    /// kNoTerrain = none), as Chunk::terrain.
    static Target from_terrain(Rect rect, const Params& params,
                               const std::vector<std::uint16_t>& terrain);
    /// Index of scene pixel (sx, sy), or npos when outside.
    [[nodiscard]] std::size_t index(int sx, int sy) const;
    /// The submerged plane: 1 where the last drawn object pixel was tested and the scene depth
    /// there lies behind the sea plane at `sea_h64`; empty if none.
    [[nodiscard]] std::vector<std::uint8_t> submerged(std::int64_t sea_h64) const;
    /// Per-pixel static 3D object front offset above the terrain/sea reference plane, in 1/16
    /// original depth units (`clamp((ref_dz - d + 15) >> 4, 0, 65535)`): 0 on bare terrain,
    /// shadows, and flat decals (`Class::H`); > 0 where an upright object (`Class::Z`/`V`) wrote
    /// a nearer depth. Empty when all pixels are 0.
    [[nodiscard]] std::vector<std::uint16_t>
    obj_depth(std::span<const std::uint16_t> terrain_in) const;
};

/// The sea plane's height in 1/64 HEIGHT units (Scene::shore_height).
std::int64_t sea_h64(float shore_height);

/// One sprite draw's depth: the base (D256 of its anchor point), its format's rule, the frame's
/// anchor row (Frame::anchor_y, where the V ramp is at the base) and the anchor's height in
/// 1/64 HEIGHT units (the H plane).
struct Draw {
    std::int32_t base = 0;
    Rule rule;
    std::int32_t anchor_row = 0;
    std::int64_t h64 = 0;
    bool fig_occlude = true;
    /// True for coastal structures (`object_flags::kCoastSlack`): clamps bare terrain heights
    /// strictly inside the placement slack band `(h64, h64 + 16*64)` to `h64`.
    bool coast_slack = false;
    bool operator==(const Draw&) const = default;
};
/// The depth of the anchor at scene row `anchor_y` of an object `height` HEIGHT units up (its
/// item height byte), drawn with `format` (nullopt: no depth) from a frame whose anchor row is
/// `frame_anchor_y`.
Draw draw(const Params& p, int anchor_y, std::uint8_t height,
          std::optional<formats::figuren::FrameFormat> format, int frame_anchor_y);

/// The depth of image row `row` (from the frame's top) of draw `d` at twice the scene row `y2`
/// (2 · y + 1 for the pixel centre), `z` the stored byte: Z base + 256 · z; V base + the upright
/// ramp from the anchor row; H the flat plane through the anchor, at(p, y2, d.h64).
std::int32_t pixel(const Params& p, const Draw& d, std::int32_t row, std::int64_t y2,
                   std::uint8_t z);

/// The test of image pixel (col, row) of a draw landing on scene pixel (sx, sy): false when the
/// target holds something nearer there (the pixel is not drawn); otherwise the pixel is drawn,
/// written when the rule says so, and marked tested. A pixel outside the target, or of a draw
/// without depth, passes.
bool test(Target& t, int sx, int sy, const Rgba& img, int col, int row, const Draw& d);
/// A drawn pixel of a draw without depth (a unit) over scene pixel (sx, sy): no longer tested.
void untest(Target& t, int sx, int sy);
/// Blits a terrain-draped 1x1 `Class::H` road decal into `into` at canvas frame top-left
/// `(ox, oy)` (`scene_off` = scene position of `into`'s local `(0, 0)`), evaluating the exact
/// integer screen-space inverse lookup shared with `replay_binned` and `chunk_build_cs`.
void blit_draped_road(Canvas& into, const Rgba& image, const formats::figuren::Frame& header,
                      std::span<const std::uint16_t> keel, int ox, int oy, bool track,
                      std::int32_t h_ref64, std::int32_t lq8, Target& dt,
                      std::pair<int, int> scene_off);

/// draw_prepared (time `time_ms`, decoded variant 0, every pixel kept) with each object's
/// pixels tested against `t`; `offset` = scene position of `canvas`'s local point (0, 0).
DrawStats draw_prepared(Canvas& canvas, std::span<const Prepared> list,
                        const formats::anlagen::AnlagenFile& anlagen, std::size_t group, Lift lift,
                        std::uint64_t time_ms, SpriteCache& cache, Target& t,
                        std::pair<int, int> offset);

} // namespace anno::render::depth
