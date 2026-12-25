#include <cmath>

#include <anno/render/depth.hpp>
#include <anno/render/frame.hpp>
#include <anno/render/numeric.hpp>

namespace anno::render::depth {

namespace fig = formats::figuren;

Params params(std::size_t group, Lift lift) {
    const double th = static_cast<double>(kTile[group].h);
    // Lift::scaled's px per HEIGHT unit at `group`, unrounded.
    const double l = static_cast<double>(lift.num) / static_cast<double>(lift.den) *
                     static_cast<double>(kTile[group].w) / static_cast<double>(kTile[0].w);
    Params p;
    p.ca = static_cast<std::int32_t>(std::lround(256.0 * 256.0 * kPerTileSum / th));
    p.cb = static_cast<std::int32_t>(
        std::lround(256.0 * 4.0 * (2.0 * kPerTileSum * l / th + kPerHeight)));
    p.sv = l > 0.0 ? static_cast<std::int32_t>(std::lround(256.0 * 256.0 * kPerHeight / l)) : 0;
    p.sh = -2 * p.ca;
    const double th_orig = 41.2402 / static_cast<double>(1 << group);
    p.sz_corr = static_cast<std::int32_t>(
        std::lround(256.0 * 256.0 * 2.0 * kPerTileSum * (1.0 / th_orig - 1.0 / th)));
    return p;
}

std::int32_t lift_q8(std::size_t group, Lift lift) {
    if (lift.den == 0 || group >= kGroups) {
        return 0;
    }
    const double l = static_cast<double>(lift.num) / static_cast<double>(lift.den) *
                     static_cast<double>(kTile[group].w) / static_cast<double>(kTile[0].w);
    return static_cast<std::int32_t>(std::lround(256.0 * l));
}

std::int32_t at(const Params& p, std::int64_t y2, std::int64_t h64) {
    return static_cast<std::int32_t>(kZero - div_euclid<std::int64_t>(p.ca * y2 + p.cb * h64, 256));
}

Origin origin(const Params& p, std::int64_t y2o) {
    const std::int64_t a = p.ca * y2o;
    return {static_cast<std::int32_t>(kZero - div_euclid<std::int64_t>(a, 256)),
            static_cast<std::int32_t>(a - 256 * div_euclid<std::int64_t>(a, 256))};
}

Rule rule(fig::FrameFormat format) {
    switch (format) {
    case fig::FrameFormat::RgbZ:
    case fig::FrameFormat::RgbZM:
        return {Class::Z, true, false};
    case fig::FrameFormat::RgbAZ:
        return {Class::Z, true, true};
    case fig::FrameFormat::RgbWZ:
        return {Class::Z, false, false};
    case fig::FrameFormat::RgbV:
        return {Class::V, true, false};
    case fig::FrameFormat::RgbAV:
        return {Class::V, false, false};
    case fig::FrameFormat::RgbH:
    case fig::FrameFormat::RgbAH:
        return {Class::H, false, false};
    case fig::FrameFormat::Alpha:
        return {};
    }
    return {};
}

std::int32_t pixel(const Params& p, const Draw& d, std::int32_t row, std::int64_t y2,
                   std::uint8_t z) {
    switch (d.rule.cls) {
    case Class::Z:
        return d.base + 256 * static_cast<std::int32_t>(static_cast<std::int8_t>(z)) +
               static_cast<std::int32_t>(div_euclid<std::int64_t>(
                   std::int64_t{p.sz_corr} * (std::int64_t{row} - d.anchor_row), 256));
    case Class::V:
        // In i64: no overflow for any frame height or zoom group.
        return d.base + static_cast<std::int32_t>(div_euclid<std::int64_t>(
                            std::int64_t{p.sv} * (std::int64_t{row} - d.anchor_row), 256));
    case Class::H:
        return at(p, y2, d.h64);
    case Class::None:
        break;
    }
    return d.base;
}

Target Target::from_terrain(Rect rect, const Params& params,
                            const std::vector<std::uint16_t>& terrain) {
    Target t{rect, params, {}, {}, {}, {}};
    const auto w = static_cast<std::size_t>(rect.w), h = static_cast<std::size_t>(rect.h);
    t.d.assign(w * h, kNone);
    t.tested.assign(w * h, 0);
    t.written.assign(w * h, 0);
    if (terrain.size() != w * h) {
        return t;
    }
    t.terrain = terrain;
    for (std::size_t row = 0; row < h; ++row) {
        const std::int64_t y2 = 2 * (std::int64_t{rect.y} + static_cast<std::int64_t>(row)) + 1;
        for (std::size_t col = 0; col < w; ++col) {
            const std::uint16_t v = terrain[row * w + col];
            if (v != kNoTerrain) {
                t.d[row * w + col] = at(params, y2, v);
            }
        }
    }
    return t;
}

std::size_t Target::index(int sx, int sy) const {
    if (sx < rect.x || sy < rect.y || sx >= rect.x + rect.w || sy >= rect.y + rect.h) {
        return static_cast<std::size_t>(-1);
    }
    return static_cast<std::size_t>(sy - rect.y) * static_cast<std::size_t>(rect.w) +
           static_cast<std::size_t>(sx - rect.x);
}

std::vector<std::uint8_t> Target::submerged(std::int64_t sea_h64) const {
    std::vector<std::uint8_t> out;
    const auto w = static_cast<std::size_t>(rect.w);
    bool any = false;
    for (std::size_t i = 0; i < tested.size(); ++i) {
        if (tested[i] == 0) {
            continue;
        }
        const std::int64_t y2 = 2 * (std::int64_t{rect.y} + static_cast<std::int64_t>(i / w)) + 1;
        if (at(params, y2, sea_h64) <= d[i]) {
            if (!any) {
                out.assign(tested.size(), 0);
                any = true;
            }
            out[i] = 1;
        }
    }
    return out;
}

std::vector<std::uint16_t> Target::obj_depth(std::span<const std::uint16_t> terrain_in) const {
    std::vector<std::uint16_t> out;
    const auto w = static_cast<std::size_t>(rect.w);
    const bool has_terrain = terrain_in.size() == d.size();
    bool any = false;
    for (std::size_t i = 0; i < d.size(); ++i) {
        if (d[i] == kNone) {
            continue;
        }
        if (i < written.size() && (written[i] & 2) == 0) {
            continue;
        }
        const std::uint16_t th = has_terrain ? terrain_in[i] : kNoTerrain;
        const std::int64_t y2 = 2 * (std::int64_t{rect.y} + static_cast<std::int64_t>(i / w)) + 1;
        const std::int32_t ref_dz = at(params, y2, th == kNoTerrain ? 0 : th);
        if (d[i] < ref_dz) {
            const std::int64_t front = std::int64_t{ref_dz} - std::int64_t{d[i]};
            const auto q = static_cast<std::uint16_t>(
                std::min<std::int64_t>((front + 8) >> 4, 65535));
            if (q != 0u) {
                if (!any) {
                    out.assign(d.size(), 0);
                    any = true;
                }
                out[i] = q;
            }
        }
    }
    return out;
}

Draw draw(const Params& p, int anchor_y, std::uint8_t height,
          std::optional<fig::FrameFormat> format, int frame_anchor_y) {
    if (!format) {
        return {};
    }
    const std::int64_t h64 = 64 * std::int64_t{height};
    const Rule r = rule(*format);
    // Match terrain's pixel-centre sampling (2 * y + 1) for Class::Z so ground-plane z-bytes do
    // not sit +0.37 u16 behind the terrain at their own anchor row.
    const std::int64_t y2 = 2 * std::int64_t{anchor_y} + (r.cls == Class::Z ? 1 : 0);
    return {at(p, y2, h64), r, frame_anchor_y, h64};
}

bool test(Target& t, int sx, int sy, const Rgba& img, int col, int row, const Draw& d) {
    if (d.rule.cls == Class::None) {
        return true;
    }
    const std::size_t i = t.index(sx, sy);
    if (i >= t.d.size()) {
        return true;
    }
    const std::size_t k = static_cast<std::size_t>(row) * img.width + static_cast<std::size_t>(col);
    const std::uint8_t z = k < img.z.size() ? img.z[k] : std::uint8_t{0};
    const std::int64_t y2 = 2 * std::int64_t{sy} + 1;
    const bool on_terrain = i >= t.written.size() || t.written[i] == 0;
    const std::int32_t pd = d.rule.cls == Class::H && on_terrain
                                ? at(t.params, y2, d.h64 + kFlatSlack64)
                                : pixel(t.params, d, row, y2, z);
    // Original AnnoDisplay.dll compares Class::Z in whole u16 units.
    // Against bare terrain, nearest-u16 rounding absorbs +/-0.5 u16 8-bit z quantisation, and
    // coastal structures (`coast_slack`) clamp terrain strictly inside the placement slack band
    // `(h64, h64 + 16*64)` to `h64` so sloping shore grass never clips flat piers while keeping
    // submerged pilings (<= h64) and steep foreground hills (>= h64 + 16*64) intact.
    std::int32_t cmp_dz = t.d[i];
    if (d.coast_slack && on_terrain && i < t.terrain.size()) {
        const std::uint16_t th_px = t.terrain[i];
        // Include flat dry beach (<= 48*64) at the exact +16*64 boundary so h=32 piers/Fisher Huts
        // never get occluded by adjacent h=48 sand, while keeping steep hills (> 48*64) strict.
        if (th_px != kNoTerrain && std::int64_t{th_px} > d.h64 &&
            (std::int64_t{th_px} < d.h64 + 16 * 64 ||
             (std::int64_t{th_px} <= 48 * 64 && std::int64_t{th_px} <= d.h64 + 16 * 64))) {
            cmp_dz = at(t.params, y2, d.h64);
        }
    }
    const bool behind =
        d.rule.cls == Class::Z ? ((pd >> 8) > (cmp_dz >> 8)) : (pd > cmp_dz);
    if (behind) {
        return false;
    }
    const bool half = d.rule.skip_half && img.pixels[k * 4 + 3] == kHalfAlpha;
    if (d.rule.writes && !half) {
        t.d[i] = pd;
        if (i < t.written.size()) {
            t.written[i] = d.fig_occlude ? std::uint8_t{3} : std::uint8_t{1};
        }
    }
    t.tested[i] = 1;
    return true;
}

void untest(Target& t, int sx, int sy) {
    const std::size_t i = t.index(sx, sy);
    if (i < t.tested.size()) {
        t.tested[i] = 0;
    }
}

void blit_draped_road(Canvas& into, const Rgba& image, const formats::figuren::Frame& header,
                      std::span<const std::uint16_t> keel, int ox, int oy, bool track,
                      std::int32_t h_ref64, std::int32_t lq8, Target& dt,
                      std::pair<int, int> scene_off) {
    const int pad = drape_pad_px(lq8);
    const int x0 = std::max(ox, into.origin.first);
    const int x1 = std::min(ox + image.width, into.origin.first + static_cast<int>(into.width));
    const int y0 = std::max(oy - pad, into.origin.second);
    const int y1 =
        std::min(oy + image.height + pad, into.origin.second + static_cast<int>(into.height));
    if (x0 >= x1 || y0 >= y1) {
        return;
    }
    const bool has_terrain = dt.terrain.size() == dt.d.size();
    auto terrain_at_scene = [&](int qx, int qy) -> std::uint16_t {
        if (!has_terrain) {
            return kNoTerrain;
        }
        const std::size_t qi = dt.index(qx, qy);
        return qi < dt.terrain.size() ? dt.terrain[qi] : kNoTerrain;
    };
    auto sample_texel = [&](int lx_in, int ly_in) -> Px {
        if (ly_in < 0 || ly_in >= image.height) {
            return Px{0, 0, 0, 0};
        }
        const std::uint8_t* p =
            &image.pixels[(static_cast<std::size_t>(ly_in) * static_cast<std::size_t>(image.width) +
                           static_cast<std::size_t>(lx_in)) *
                          4];
        return Px{p[0], p[1], p[2], p[3]};
    };
    for (int y = y0; y < y1; ++y) {
        const int sy = y + scene_off.second;
        const std::int64_t y2 = 2 * std::int64_t{sy} + 1;
        for (int x = x0; x < x1; ++x) {
            const int sx = x + scene_off.first;
            const std::size_t ti = dt.index(sx, sy);
            const std::uint16_t th_px =
                (has_terrain && ti < dt.terrain.size()) ? dt.terrain[ti] : kNoTerrain;
            const int lx = x - ox;
            int ly0 = y - oy;
            std::uint32_t frac = 0U;
            if (th_px != kNoTerrain) {
                const std::int32_t raw_dh = std::int32_t{th_px} - h_ref64;
                if (raw_dh < -2304 || raw_dh > 2304) {
                    continue;
                }
                const auto [dy0, f4] = drape_shift_q14(th_px, h_ref64, lq8);
                ly0 += dy0;
                frac = f4;
            }
            const Px t0 = sample_texel(lx, ly0);
            const Px t1 = frac != 0U ? sample_texel(lx, ly0 + 1) : Px{0, 0, 0, 0};
            Px px{0, 0, 0, 0};
            int ly_pick = ly0;
            if (frac == 0U) {
                px = t0;
            } else if (t0[3] != 0 && t1[3] != 0) {
                const std::uint32_t w1 = frac;
                const std::uint32_t w0 = 16U - frac;
                for (std::size_t c = 0; c < 4; ++c) {
                    px[c] = static_cast<std::uint8_t>((std::uint32_t{t0[c]} * w0 +
                                                       std::uint32_t{t1[c]} * w1 + 8U) >>
                                                      4);
                }
                ly_pick = frac >= 8U ? ly0 + 1 : ly0;
            } else {
                px = frac >= 8U ? t1 : t0;
                ly_pick = frac >= 8U ? ly0 + 1 : ly0;
            }
            if (px[3] == 0) {
                continue;
            }
            if (ti < dt.d.size()) {
                const bool on_terrain = ti >= dt.written.size() || dt.written[ti] == 0;
                const std::int32_t pd =
                    th_px != kNoTerrain
                        ? at(dt.params, y2, std::int64_t{th_px} + (on_terrain ? kFlatSlack64 : 0))
                        : at(dt.params, y2, std::int64_t{h_ref64} + (on_terrain ? kFlatSlack64 : 0));
                if (pd > dt.d[ti]) {
                    continue;
                }
                dt.tested[ti] = 1;
            }
            if (th_px != kNoTerrain) {
                const std::uint32_t sq8 =
                    drape_shade_q8(th_px, terrain_at_scene(sx - 1, sy), terrain_at_scene(sx + 1, sy),
                                   terrain_at_scene(sx, sy - 1), terrain_at_scene(sx, sy + 1), lq8);
                if (sq8 != 256U) {
                    for (std::size_t c = 0; c < 3; ++c) {
                        px[c] = static_cast<std::uint8_t>(
                            std::min<std::uint32_t>((std::uint32_t{px[c]} * sq8 + 128U) >> 8, 255U));
                    }
                }
            }
            into.put(x, y, px);
            if (track) {
                if (const auto o = into.index(x, y)) {
                    const int krow = static_cast<int>(keel[static_cast<std::size_t>(lx)]);
                    into.base[*o / 4] =
                        (krow + into.base_band >= header.anchor_y)
                            ? static_cast<std::uint8_t>(std::min(krow - ly_pick, 254))
                            : std::uint8_t{255};
                }
            }
        }
    }
}

DrawStats draw_prepared(Canvas& canvas, std::span<const Prepared> list,
                        const formats::anlagen::AnlagenFile& anlagen, std::size_t group, Lift lift,
                        std::uint64_t time_ms, SpriteCache& cache, Target& t,
                        std::pair<int, int> offset) {
    const int pad = drape_pad_px(t.lift_q8);
    std::vector<SpriteDraw> draws;
    DrawStats stats = place_prepared(
        list, anlagen, group, lift, time_ms,
        [&canvas, pad](int x, int y, int w, int h) {
            return canvas.overlaps(x, y - pad, w, h + 2 * pad);
        },
        draws);
    for (const auto& sd : draws) {
        const auto img = cache.get(anlagen, sd.key, *sd.frame);
        if (!img) {
            if (!sd.is_shadow()) {
                --stats.drawn;
                ++stats.failed;
            }
            continue;
        }
        Draw d = sd.is_shadow() ? Draw{}
                                : draw(t.params, sd.anchor.second + offset.second, sd.height,
                                       sd.frame->format(), sd.frame->anchor_y);
        if (!sd.is_shadow() && d.rule.writes) {
            const std::uint32_t aid = std::get<0>(sd.key);
            if (is_walkable_deck_anlage(aid) || is_low_ground_flora_anlage(anlagen, aid)) {
                d.fig_occlude = false;
            }
            if (is_coast_slack_anlage(anlagen, aid)) {
                d.coast_slack = true;
            }
        }
        const int ox = sd.anchor.first - sd.frame->anchor_x;
        const int oy = sd.anchor.second - sd.frame->anchor_y;
        const Rgba& image = *img;
        if (!sd.is_shadow() && d.rule.cls == Class::H && t.lift_q8 > 0 &&
            is_draped_road_anlage(std::get<0>(sd.key))) {
            const bool track = !canvas.base.empty();
            std::vector<std::uint16_t> keel;
            if (track) {
                keel = keel_rows(image);
            }
            blit_draped_road(canvas, image, *sd.frame, keel, ox, oy, track,
                             static_cast<std::int32_t>(d.h64), t.lift_q8, t, offset);
            continue;
        }
        blit_sprite(
            canvas, image, *sd.frame, sd.anchor, sd.is_shadow(),
            [&](int x, int y, Px px) -> std::optional<Px> {
                if (!canvas.index(x, y)) {
                    return std::nullopt;
                }
                if (!test(t, x + offset.first, y + offset.second, image, x - ox, y - oy, d)) {
                    return std::nullopt;
                }
                return px;
            });
    }
    return stats;
}

std::int64_t sea_h64(float shore_height) {
    return static_cast<std::int64_t>(std::lround(static_cast<double>(shore_height) * 64.0));
}

} // namespace anno::render::depth
