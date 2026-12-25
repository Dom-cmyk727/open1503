// A CPU model of the GPU's binned objects pass,
// shared by the synthetic and the corpus tests of the chunk draw list.
#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

#include <anno/render/chunk_draws.hpp>
#include <anno/render/frame_table.hpp>
#include <anno/render/iso.hpp>

namespace anno::render::test {

namespace flags = object_flags;
/// frame.hpp's kNoTerrain (not included: the model needs only chunk_draws.hpp).
inline constexpr std::uint16_t kNoTerrainModel = 0xFFFF;

/// What the GPU's binned pass computes (gpu-chunks.md 5.1), per pixel, from the
/// bins alone: the oracle that the bins and the record fields are sufficient.
/// With d.depth_test, the depth of gpu.wgsl's chunk_build_cs (depth.md 2.2) from
/// `terrain` (Chunk::terrain; null or empty = none), and its submerged plane into
/// `submerged` when given.
inline void replay_binned(const ChunkDraws& d, const FrameTable& t, std::vector<Px>& px,
                          std::vector<std::uint8_t>& base,
                          const std::vector<std::uint16_t>* terrain = nullptr,
                          std::vector<std::uint8_t>* submerged = nullptr) {
    const int w = d.rect.w, h = d.rect.h;
    px.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), Px{0, 0, 0, 0});
    base.assign(px.size(), 255);
    if (submerged != nullptr) {
        submerged->assign(px.size(), 0);
    }
    const bool has_terrain = terrain != nullptr && terrain->size() == px.size();
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const std::int64_t y2 = 2 * (std::int64_t{d.rect.y} + y) + 1;
            const std::size_t ti = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                   static_cast<std::size_t>(x);
            std::int32_t dz = depth::kNone;
            bool dz_obj = false; // dz is an object's (no flat-decal slack against it)
            if (has_terrain && (*terrain)[ti] != kNoTerrainModel) {
                dz = depth::at(d.depth, y2, (*terrain)[ti]);
            }
            bool tested = false;
            const std::size_t bin = static_cast<std::size_t>(y) / d.bin_px * d.bins_x +
                                    static_cast<std::size_t>(x) / d.bin_px;
            Px acc{0, 0, 0, 0}, loc{0, 0, 0, 0};
            std::uint8_t abase = 255, lbase = 255;
            std::optional<std::uint32_t> seg;
            auto flush = [&] {
                if (seg) {
                    render::over(acc, loc);
                    if (loc[3] != 0) {
                        abase = lbase;
                    }
                    loc = Px{0, 0, 0, 0};
                    lbase = 255;
                    seg.reset();
                }
            };
            for (std::uint32_t k = d.bin_offsets[bin]; k < d.bin_offsets[bin + 1]; ++k) {
                const ObjectRecord r = d.object(d.bin_indices[k]);
                Px* dst = &acc;
                std::uint8_t* dbase = &abase;
                if (r.clip == render::kClipNone) {
                    flush();
                } else {
                    if (!seg || *seg != r.clip) {
                        flush();
                        seg = r.clip;
                    }
                    dst = &loc;
                    dbase = &lbase;
                    const Rect& c = d.clips[r.clip];
                    const int sx = d.rect.x + x, sy = d.rect.y + y;
                    if (sx < c.x || sy < c.y || sx >= c.x + c.w || sy >= c.y + c.h) {
                        continue;
                    }
                }
                const auto f = t.get(r.frame);
                const bool draped =
                    (r.flags & flags::kDrapedRoad) != 0 && d.depth_test && d.lift_q8 > 0;
                const int sx = d.rect.x + x, sy = d.rect.y + y;
                const int lx = sx - r.x;
                int ly = sy - r.y;
                const std::uint16_t th_px = has_terrain ? (*terrain)[ti] : kNoTerrainModel;
                Px sampled{0, 0, 0, 0};
                if (draped) {
                    const int pad = depth::drape_pad_px(d.lift_q8);
                    if (lx < 0 || lx >= f->image->width || sy < r.y - pad ||
                        sy >= r.y + f->image->height + pad) {
                        continue;
                    }
                    int ly0 = ly;
                    std::uint32_t frac = 0U;
                    if (th_px != kNoTerrainModel) {
                        const auto h_ref64 = static_cast<std::int32_t>(
                            64 * ((r.flags & flags::kHeightMask) >> flags::kHeightShift));
                        const auto [dy0, f4] = depth::drape_shift_q14(th_px, h_ref64, d.lift_q8);
                        ly0 += dy0;
                        frac = f4;
                    }
                    auto tex = [&](int r_y) -> Px {
                        if (r_y < 0 || r_y >= f->image->height) {
                            return Px{0, 0, 0, 0};
                        }
                        const std::uint8_t* p =
                            &f->image->pixels[(static_cast<std::size_t>(r_y) * f->image->width +
                                               static_cast<std::size_t>(lx)) *
                                              4];
                        return Px{p[0], p[1], p[2], p[3]};
                    };
                    const Px t0 = tex(ly0);
                    const Px t1 = frac != 0U ? tex(ly0 + 1) : Px{0, 0, 0, 0};
                    if (frac == 0U) {
                        sampled = t0;
                        ly = ly0;
                    } else if (t0[3] != 0 && t1[3] != 0) {
                        const std::uint32_t w1 = frac, w0 = 16U - frac;
                        for (std::size_t c = 0; c < 4; ++c) {
                            sampled[c] = static_cast<std::uint8_t>(
                                (std::uint32_t{t0[c]} * w0 + std::uint32_t{t1[c]} * w1 + 8U) >> 4);
                        }
                        ly = frac >= 8U ? ly0 + 1 : ly0;
                    } else {
                        sampled = frac >= 8U ? t1 : t0;
                        ly = frac >= 8U ? ly0 + 1 : ly0;
                    }
                    if (sampled[3] == 0) {
                        continue;
                    }
                } else {
                    if (lx < 0 || ly < 0 || lx >= f->image->width || ly >= f->image->height) {
                        continue;
                    }
                    const std::uint8_t* tx =
                        &f->image->pixels[(static_cast<std::size_t>(ly) * f->image->width +
                                           static_cast<std::size_t>(lx)) *
                                          4];
                    if (tx[3] == 0) {
                        continue;
                    }
                    sampled = Px{tx[0], tx[1], tx[2], tx[3]};
                }
                const bool shadow = (r.flags & flags::kShadow) != 0;
                if (!shadow && d.depth_test) {
                    const depth::Rule rule = flags::depth_rule(r.flags);
                    if (rule.cls == depth::Class::None) {
                        tested = false;
                    } else {
                        const std::size_t zi = static_cast<std::size_t>(ly) * f->image->width +
                                               static_cast<std::size_t>(lx);
                        const std::uint8_t z = zi < f->image->z.size() ? f->image->z[zi] : 0;
                        const depth::Draw dd{
                            r.depth, rule, f->header.anchor_y,
                            64 * static_cast<std::int64_t>((r.flags & flags::kHeightMask) >>
                                                           flags::kHeightShift),
                            (r.flags & flags::kCoastSlack) != 0};
                        const std::int32_t pd =
                            (draped && th_px != kNoTerrainModel)
                                ? depth::at(d.depth, y2, th_px)
                                : (rule.cls == depth::Class::H && !dz_obj
                                       ? depth::at(d.depth, y2, dd.h64 + depth::kFlatSlack64)
                                       : depth::pixel(d.depth, dd, ly, y2, z));
                        // Class::Z in whole u16 units, as depth::test and chunk_build_cs.
                        std::int32_t cmp_dz = dz;
                        if (dd.coast_slack && !dz_obj && th_px != kNoTerrainModel &&
                            std::int64_t{th_px} > dd.h64 &&
                            (std::int64_t{th_px} < dd.h64 + 16 * 64 ||
                             (std::int64_t{th_px} <= 48 * 64 &&
                              std::int64_t{th_px} <= dd.h64 + 16 * 64))) {
                            cmp_dz = depth::at(d.depth, y2, dd.h64);
                        }
                        if (rule.cls == depth::Class::Z ? (pd >> 8) > (cmp_dz >> 8) : pd > cmp_dz) {
                            continue;
                        }
                        if ((r.flags & flags::kDepthOnly) != 0U) {
                            continue;
                        }
                        if (rule.writes && !(rule.skip_half && sampled[3] == depth::kHalfAlpha)) {
                            dz = pd;
                            dz_obj = true;
                        }
                        tested = true;
                    }
                }
                if ((r.flags & flags::kDepthOnly) != 0U) {
                    continue;
                }
                if (draped && !shadow && th_px != kNoTerrainModel) {
                    auto t_at = [&](int qx, int qy) -> std::uint16_t {
                        if (!has_terrain || qx < 0 || qy < 0 || qx >= w || qy >= h) {
                            return kNoTerrainModel;
                        }
                        return (*terrain)[static_cast<std::size_t>(qy) * static_cast<std::size_t>(w) +
                                          static_cast<std::size_t>(qx)];
                    };
                    const std::uint32_t sq8 =
                        depth::drape_shade_q8(th_px, t_at(x - 1, y), t_at(x + 1, y),
                                              t_at(x, y - 1), t_at(x, y + 1), d.lift_q8);
                    if (sq8 != 256U) {
                        for (std::size_t c = 0; c < 3; ++c) {
                            sampled[c] = static_cast<std::uint8_t>(std::min<std::uint32_t>(
                                (std::uint32_t{sampled[c]} * sq8 + 128U) >> 8, 255U));
                        }
                    }
                }
                render::over(*dst, shadow ? render::kShadow : sampled);
                if ((r.flags & flags::kTrackBase) != 0) {
                    const int keel = f->keel[static_cast<std::size_t>(lx)];
                    *dbase = keel + d.base_band >= f->header.anchor_y
                                 ? static_cast<std::uint8_t>(std::min(keel - ly, 254))
                                 : std::uint8_t{255};
                }
            }
            flush();
            const auto i = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                           static_cast<std::size_t>(x);
            px[i] = acc;
            base[i] = abase;
            if (submerged != nullptr && d.depth_test && tested &&
                depth::at(d.depth, y2, d.sea_h64) <= dz) {
                (*submerged)[i] = 1;
            }
        }
    }
}

} // namespace anno::render::test
