#include "procedural_island.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <map>
#include <queue>
#include <utility>
#include <vector>

#include <anno/formats/bytes.hpp>
#include <anno/formats/chunk.hpp>
#include <anno/formats/file.hpp>
#include <anno/formats/insel.hpp>
#include <anno/formats/tagged.hpp>

namespace anno::sim_load {

namespace {

struct SplitMix64 {
    std::uint64_t state = 1;
    explicit SplitMix64(std::uint64_t s) : state(s == 0 ? 0x9E3779B97F4A7C15ULL : s) {}
    std::uint64_t next() {
        std::uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }
    std::uint32_t range(std::uint32_t bound) {
        return bound == 0 ? 0u : static_cast<std::uint32_t>(next() % bound);
    }
    std::int32_t signed_range(std::int32_t lo, std::int32_t hi) {
        if (hi <= lo) return lo;
        return lo + static_cast<std::int32_t>(range(static_cast<std::uint32_t>(hi - lo + 1)));
    }
};

std::uint32_t hash2d(std::int32_t gx, std::int32_t gy, std::uint64_t seed) {
    std::uint64_t h =
        seed ^
        (static_cast<std::uint64_t>(static_cast<std::uint32_t>(gx)) * 0x9E3779B185EBCA87ULL) ^
        (static_cast<std::uint64_t>(static_cast<std::uint32_t>(gy)) * 0xC2B2AE3D27D4EB4FULL);
    h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ULL;
    h = (h ^ (h >> 27)) * 0x94D049BB133111EBULL;
    return static_cast<std::uint32_t>((h ^ (h >> 31)) & 0x3FFu);
}

// Smooth low-frequency integer value noise (0..1023) used strictly to gently warp Voronoi lobe
// seam boundaries on flat h=48 meadow interiors so lobe seams never look ruler-straight.
std::int32_t smooth_noise_1024(std::int32_t x, std::int32_t y, std::int32_t period,
                               std::uint64_t seed) {
    const std::int32_t p = std::max(period, 1);
    const std::int32_t gx = x >= 0 ? (x / p) : -((-x + p - 1) / p);
    const std::int32_t gy = y >= 0 ? (y / p) : -((-y + p - 1) / p);
    const std::int32_t rx = x - gx * p;
    const std::int32_t ry = y - gy * p;
    const std::int64_t tx = (static_cast<std::int64_t>(rx) * 256) / p;
    const std::int64_t ty = (static_cast<std::int64_t>(ry) * 256) / p;
    const std::int64_t sx = (tx * tx * (768 - 2 * tx)) >> 16;
    const std::int64_t sy = (ty * ty * (768 - 2 * ty)) >> 16;
    const std::int64_t c00 = hash2d(gx, gy, seed);
    const std::int64_t c10 = hash2d(gx + 1, gy, seed);
    const std::int64_t c01 = hash2d(gx, gy + 1, seed);
    const std::int64_t c11 = hash2d(gx + 1, gy + 1, seed);
    const std::int64_t a = c00 + (((c10 - c00) * sx) >> 8);
    const std::int64_t b = c01 + (((c11 - c01) * sx) >> 8);
    return static_cast<std::int32_t>(a + (((b - a) * sy) >> 8));
}

void push_u16_le(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
}

void push_u32_le(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
}

struct PlacedItem {
    std::uint16_t x = 0;
    std::uint16_t y = 0;
    std::uint16_t anlage = 0;
    std::uint8_t rotation = 0;
    std::uint8_t reserved = 0;
    std::uint16_t state = 0;
};

void append_object_blocks(const std::vector<PlacedItem>& items, std::uint16_t w, std::uint16_t h,
                          std::string_view chunk_name, std::vector<std::uint8_t>& dst) {
    if (items.empty()) {
        return;
    }
    const std::size_t bx_cnt = (w + formats::insel::kBlock - 1u) / formats::insel::kBlock;
    const std::size_t by_cnt = (h + formats::insel::kBlock - 1u) / formats::insel::kBlock;
    std::vector<std::vector<PlacedItem>> buckets(bx_cnt * by_cnt);
    for (const PlacedItem& it : items) {
        if (it.x >= w || it.y >= h) continue;
        const std::size_t bi =
            (it.y / formats::insel::kBlock) * bx_cnt + (it.x / formats::insel::kBlock);
        buckets[bi].push_back(it);
    }
    const auto nf = formats::chunk::name_field(chunk_name);
    if (!nf) return;
    for (std::size_t by = 0; by < by_cnt; ++by) {
        for (std::size_t bx = 0; bx < bx_cnt; ++bx) {
            const auto& vec = buckets[by * bx_cnt + bx];
            if (vec.empty()) continue;
            const std::uint16_t x0 = static_cast<std::uint16_t>(bx * formats::insel::kBlock);
            const std::uint16_t y0 = static_cast<std::uint16_t>(by * formats::insel::kBlock);
            const std::uint8_t bw = static_cast<std::uint8_t>(
                std::min<std::size_t>(formats::insel::kBlock, w - x0));
            const std::uint8_t bh = static_cast<std::uint8_t>(
                std::min<std::size_t>(formats::insel::kBlock, h - y0));
            std::vector<std::uint8_t> payload;
            payload.reserve(6u + vec.size() * 6u);
            push_u16_le(payload, x0);
            push_u16_le(payload, y0);
            payload.push_back(bw);
            payload.push_back(bh);
            for (const PlacedItem& it : vec) {
                const std::uint16_t idw = static_cast<std::uint16_t>(
                    (it.anlage & 0x0FFFu) | ((it.reserved & 3u) << 12) | ((it.rotation & 3u) << 14));
                push_u16_le(payload, idw);
                push_u16_le(payload, it.state);
                payload.push_back(static_cast<std::uint8_t>(it.x - x0));
                payload.push_back(static_cast<std::uint8_t>(it.y - y0));
            }
            formats::chunk::Chunk ch;
            ch.name_field = *nf;
            ch.payload = payload;
            ch.is_container = false;
            (void)formats::chunk::write_chunk(ch, dst);
        }
    }
}

std::pair<std::uint16_t, std::uint16_t> object_footprint(const sim::TypeRegistry& types,
                                                         std::uint16_t anlage, std::uint8_t rot) {
    if (const sim::BuildingType* bt = types.find(sim::TypeId{anlage})) {
        const std::uint16_t bw = std::max<std::uint16_t>(1u, static_cast<std::uint16_t>(bt->width));
        const std::uint16_t bh =
            std::max<std::uint16_t>(1u, static_cast<std::uint16_t>(bt->height));
        return (rot & 1u) ? std::pair{bh, bw} : std::pair{bw, bh};
    }
    return {std::uint16_t{1u}, std::uint16_t{1u}};
}

constexpr std::uint32_t pack_corners(std::uint8_t c0, std::uint8_t c1, std::uint8_t c2,
                                     std::uint8_t c3) {
    return std::uint32_t{c0} | (std::uint32_t{c1} << 8) | (std::uint32_t{c2} << 16) |
           (std::uint32_t{c3} << 24);
}

std::uint8_t rotate_exit_mask_180(std::uint8_t m) {
    // bit0=N <-> bit2=S, bit1=E <-> bit3=W
    return static_cast<std::uint8_t>(((m & 1u) << 2) | ((m & 4u) >> 2) | ((m & 2u) << 2) |
                                     ((m & 8u) >> 2));
}

int popcount4(std::uint8_t m) {
    return ((m >> 0) & 1) + ((m >> 1) & 1) + ((m >> 2) & 1) + ((m >> 3) & 1);
}

// One rotated (0 or 180 deg) source template positioned inside the output super-island canvas.
// Uses ONLY even rotations (0 and 2) so Anno 1503's terrain triangle split diagonal (B-C) matches
// the source template 100% identically on every single cliff and slope tile!
struct PlacedLobe {
    const LoadedScpTemplate* src = nullptr;
    std::int32_t ox = 0;
    std::int32_t oy = 0;
    std::uint16_t sw = 0;
    std::uint16_t sh = 0;
    std::uint8_t rot = 0; // 0 or 2 (0 or 180 deg)
    std::int32_t cx = 0;  // land centroid in canvas coords
    std::int32_t cy = 0;

    std::vector<std::uint8_t> heights;
    std::vector<std::uint8_t> mtn_halo; // 5 on h>48, 4..1 on 1..4-tile h==48 mountain base skirt
    std::vector<std::uint16_t> gfx;
    std::vector<std::uint8_t> fertility;
    std::vector<PlacedItem> gelaende;
    std::vector<PlacedItem> river_items;
    std::vector<PlacedItem> surf_items;
    std::vector<LoadedScpTemplate::OreRec> ores;

    std::uint8_t h_at(std::int32_t x, std::int32_t y) const {
        const std::int32_t lx = x - ox;
        const std::int32_t ly = y - oy;
        if (lx < 0 || ly < 0 || lx >= static_cast<std::int32_t>(sw) ||
            ly >= static_cast<std::int32_t>(sh)) {
            return 0u;
        }
        return heights[static_cast<std::size_t>(ly) * sw + static_cast<std::size_t>(lx)];
    }

    std::uint8_t halo_at(std::int32_t x, std::int32_t y) const {
        const std::int32_t lx = x - ox;
        const std::int32_t ly = y - oy;
        if (lx < 0 || ly < 0 || lx >= static_cast<std::int32_t>(sw) ||
            ly >= static_cast<std::int32_t>(sh)) {
            return 0u;
        }
        return mtn_halo[static_cast<std::size_t>(ly) * sw + static_cast<std::size_t>(lx)];
    }

    std::uint16_t gfx_at(std::int32_t x, std::int32_t y) const {
        const std::int32_t lx = x - ox;
        const std::int32_t ly = y - oy;
        if (lx < 0 || ly < 0 || lx >= static_cast<std::int32_t>(sw) ||
            ly >= static_cast<std::int32_t>(sh)) {
            return 0u;
        }
        return gfx[static_cast<std::size_t>(ly) * sw + static_cast<std::size_t>(lx)];
    }

    std::uint8_t fert_at(std::int32_t x, std::int32_t y) const {
        const std::int32_t lx = x - ox;
        const std::int32_t ly = y - oy;
        if (lx < 0 || ly < 0 || lx >= static_cast<std::int32_t>(sw) ||
            ly >= static_cast<std::int32_t>(sh)) {
            return 0u;
        }
        return fertility[static_cast<std::size_t>(ly) * sw + static_cast<std::size_t>(lx)];
    }

    std::uint32_t tile_corners_sig(std::int32_t x, std::int32_t y) const {
        return pack_corners(h_at(x, y), h_at(x + 1, y), h_at(x, y + 1), h_at(x + 1, y + 1));
    }
};

PlacedLobe make_placed_lobe(const LoadedScpTemplate& tpl, std::int32_t ox, std::int32_t oy,
                            std::uint8_t rot, const sim::TypeRegistry& types) {
    PlacedLobe lb;
    lb.src = &tpl;
    lb.ox = ox;
    lb.oy = oy;
    lb.sw = tpl.width;
    lb.sh = tpl.height;
    lb.rot = (rot & 2u); // strictly 0 or 2

    const std::size_t iw = tpl.width;
    const std::size_t ih = tpl.height;
    const std::size_t n = iw * ih;
    lb.heights.assign(n, 0u);
    lb.gfx.assign(n, 0u);
    lb.fertility.assign(n, 0u);

    if (lb.rot == 0u) {
        lb.heights = tpl.heights;
        lb.gfx = tpl.gfx;
        lb.fertility = tpl.fertility;
    } else {
        // Exact 180-deg rotation matching view_rotate.cpp:
        // Vertex (vlx, vly) reads src (clamp(iw - vlx, 0, iw - 1), clamp(ih - vly, 0, ih - 1)).
        for (std::size_t vly = 0; vly < ih; ++vly) {
            const std::size_t wly = std::min(ih - 1u, ih - vly);
            for (std::size_t vlx = 0; vlx < iw; ++vlx) {
                const std::size_t wlx = std::min(iw - 1u, iw - vlx);
                lb.heights[vly * iw + vlx] = tpl.heights[wly * iw + wlx];
            }
        }
        // Tile (lx, ly) maps to (iw - 1 - lx, ih - 1 - ly), GroundCell rotation += 2.
        for (std::size_t ly = 0; ly < ih; ++ly) {
            const std::size_t vy = ih - 1u - ly;
            for (std::size_t lx = 0; lx < iw; ++lx) {
                const std::size_t vx = iw - 1u - lx;
                auto gc = formats::insel::GroundCell::from_gfx_id(tpl.gfx[ly * iw + lx]);
                if (gc.texture != 0u) {
                    gc.rotation = static_cast<std::uint8_t>((gc.rotation + 2u) & 3u);
                }
                lb.gfx[vy * iw + vx] = gc.to_gfx_id();
                lb.fertility[vy * iw + vx] = tpl.fertility[ly * iw + lx];
            }
        }
    }

    // Compute 4-tile mountain-skirt halo so a lobe always keeps its entire hand-painted
    // scree-to-grass base transition intact when overlapping another lobe's flat h=48 meadow!
    lb.mtn_halo.assign(n, 0u);
    for (std::size_t i = 0; i < n; ++i) {
        if (lb.heights[i] > 48u) {
            lb.mtn_halo[i] = 5u;
        }
    }
    for (std::uint8_t pass = 4u; pass >= 1u; --pass) {
        const std::uint8_t want_nbr = static_cast<std::uint8_t>(pass + 1u);
        for (std::size_t ly = 1; ly + 1 < ih; ++ly) {
            for (std::size_t lx = 1; lx + 1 < iw; ++lx) {
                const std::size_t idx = ly * iw + lx;
                if (lb.mtn_halo[idx] != 0u || lb.heights[idx] < 48u) continue;
                if (lb.mtn_halo[idx - 1u] == want_nbr || lb.mtn_halo[idx + 1u] == want_nbr ||
                    lb.mtn_halo[idx - iw] == want_nbr || lb.mtn_halo[idx + iw] == want_nbr ||
                    lb.mtn_halo[idx - iw - 1u] == want_nbr || lb.mtn_halo[idx - iw + 1u] == want_nbr ||
                    lb.mtn_halo[idx + iw - 1u] == want_nbr || lb.mtn_halo[idx + iw + 1u] == want_nbr) {
                    lb.mtn_halo[idx] = pass;
                }
            }
        }
    }

    // Compute land centroid in canvas coordinates.
    std::int64_t sum_x = 0, sum_y = 0, cnt = 0;
    for (std::size_t ly = 0; ly < ih; ++ly) {
        for (std::size_t lx = 0; lx < iw; ++lx) {
            if (lb.heights[ly * iw + lx] >= 48u) {
                sum_x += static_cast<std::int64_t>(lx);
                sum_y += static_cast<std::int64_t>(ly);
                ++cnt;
            }
        }
    }
    if (cnt > 0) {
        lb.cx = ox + static_cast<std::int32_t>(sum_x / cnt);
        lb.cy = oy + static_cast<std::int32_t>(sum_y / cnt);
    } else {
        lb.cx = ox + static_cast<std::int32_t>(iw / 2u);
        lb.cy = oy + static_cast<std::int32_t>(ih / 2u);
    }

    auto transform_obj = [&](const formats::insel::PlacedObject& o,
                             std::vector<PlacedItem>& out_vec) {
        const auto [ow, oh] = object_footprint(types, o.anlage, o.rotation);
        std::int32_t vx = static_cast<std::int32_t>(o.x);
        std::int32_t vy = static_cast<std::int32_t>(o.y);
        std::uint8_t nrot = o.rotation;
        if (lb.rot == 2u) {
            vx = static_cast<std::int32_t>(iw) - static_cast<std::int32_t>(o.x) -
                 static_cast<std::int32_t>(ow);
            vy = static_cast<std::int32_t>(ih) - static_cast<std::int32_t>(o.y) -
                 static_cast<std::int32_t>(oh);
            nrot = static_cast<std::uint8_t>((o.rotation + 2u) & 3u);
        }
        const std::int32_t cx = ox + vx;
        const std::int32_t cy = oy + vy;
        if (cx < 0 || cy < 0) return;
        out_vec.push_back(PlacedItem{static_cast<std::uint16_t>(cx), static_cast<std::uint16_t>(cy),
                                     o.anlage, nrot, o.reserved, o.state});
    };

    lb.gelaende.reserve(tpl.gelaende.size());
    for (const auto& o : tpl.gelaende) {
        transform_obj(o, lb.gelaende);
    }
    for (const auto& o : tpl.fluesse) {
        if (o.anlage == 2708u) {
            transform_obj(o, lb.surf_items);
        } else if (o.anlage >= 2701u && o.anlage <= 2707u) {
            transform_obj(o, lb.river_items);
        }
    }

    lb.ores.reserve(tpl.ores.size());
    for (const auto& ore : tpl.ores) {
        float rx = ore.x;
        float ry = ore.y;
        if (lb.rot == 2u) {
            rx = static_cast<float>(iw - 1u) - rx;
            ry = static_cast<float>(ih - 1u) - ry;
        }
        lb.ores.push_back(LoadedScpTemplate::OreRec{static_cast<float>(ox) + rx,
                                                    static_cast<float>(oy) + ry, ore.h, ore.type,
                                                    ore.amount});
    }
    return lb;
}

std::optional<LoadedScpTemplate> parse_scp_template(std::size_t idx,
                                                    const std::filesystem::path& path,
                                                    std::uint8_t climate,
                                                    const sim::TypeRegistry& types) {
    auto bytes = formats::read_file(path);
    if (!bytes) return std::nullopt;
    auto isls = formats::insel::islands(*bytes);
    if (!isls || isls.value().empty()) return std::nullopt;
    const formats::insel::Island& isl = isls.value().front();
    if (isl.width == 0u || isl.height == 0u) return std::nullopt;

    auto hr = isl.heights();
    auto gr = isl.gfx_ids();
    if (!hr || !gr) return std::nullopt;
    const std::size_t n = std::size_t{isl.width} * isl.height;
    if (hr.value().size() != n || gr.value().size() != n) return std::nullopt;

    LoadedScpTemplate out;
    out.template_index = idx;
    out.width = isl.width;
    out.height = isl.height;
    out.climate = climate;
    out.heights = std::move(hr).value();
    out.gfx = std::move(gr).value();

    if (auto f = isl.fertility(); f && f->size() == n) {
        out.fertility.assign(f->begin(), f->end());
    } else {
        out.fertility.resize(n, 0u);
        for (std::size_t i = 0; i < n; ++i) {
            out.fertility[i] = (out.heights[i] == 48u) ? 10u : ((out.heights[i] >= 32u) ? 6u : 0u);
        }
    }

    if (auto p2 = isl.objects("PROD2"); p2.ok()) {
        for (const auto& o : p2.value()) {
            if (o.anlage >= 3000u && o.anlage < 4000u) {
                out.has_native_buildings = true;
                break;
            }
        }
    }

    std::array<std::uint32_t, 256> tex_counts{};
    std::uint32_t h64_tiles = 0u;
    std::uint32_t h96_tiles = 0u;
    std::uint32_t steep32_edges = 0u;
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint8_t hv = out.heights[i];
        if (hv > out.max_height) out.max_height = hv;
        if (hv >= 32u) {
            ++out.dry_tiles;
            const auto gc = formats::insel::GroundCell::from_gfx_id(out.gfx[i]);
            if (climate == 0u && gc.texture >= 104u) {
                ++out.non_snow_tiles;
            }
            if (hv == 48u) {
                ++out.flat48_tiles;
                if (gc.texture != 0u) {
                    ++tex_counts[gc.texture];
                }
            }
            if (hv >= 64u) ++out.mountain_tiles;
            if (hv == 64u) ++h64_tiles;
            if (hv >= 96u) ++h96_tiles;
        }
    }
    if (out.has_native_buildings) {
        out.heights.clear();
        out.gfx.clear();
        out.fertility.clear();
        return out;
    }
    for (std::size_t y = 0; y + 1 < isl.height; ++y) {
        for (std::size_t x = 0; x + 1 < isl.width; ++x) {
            const std::size_t i = y * isl.width + x;
            const int h0 = out.heights[i];
            if (h0 < 48) continue;
            const int hx = out.heights[i + 1u];
            const int hy = out.heights[i + isl.width];
            if (hx >= 48 && std::abs(h0 - hx) >= 32) ++steep32_edges;
            if (hy >= 48 && std::abs(h0 - hy) >= 32) ++steep32_edges;
        }
    }
    // Count distinct h >= 80 peak clusters (size >= 4 vertices) so monolithic Anno 1503 massifs
    // outrank scattered spike pimples.
    std::uint32_t peak_clusters = 0u;
    {
        std::vector<std::uint8_t> vis(n, 0u);
        std::vector<std::uint32_t> stk;
        for (std::size_t i = 0; i < n; ++i) {
            if (vis[i] || out.heights[i] < 80u) continue;
            vis[i] = 1u;
            stk.clear();
            stk.push_back(static_cast<std::uint32_t>(i));
            std::uint32_t sz = 0u;
            while (!stk.empty()) {
                const std::uint32_t cur = stk.back();
                stk.pop_back();
                ++sz;
                const std::size_t cx = cur % isl.width;
                const std::size_t cy = cur / isl.width;
                auto push_n = [&](std::size_t nx, std::size_t ny) {
                    const std::size_t ni = ny * isl.width + nx;
                    if (!vis[ni] && out.heights[ni] >= 80u) {
                        vis[ni] = 1u;
                        stk.push_back(static_cast<std::uint32_t>(ni));
                    }
                };
                if (cx > 0) push_n(cx - 1u, cy);
                if (cx + 1u < isl.width) push_n(cx + 1u, cy);
                if (cy > 0) push_n(cx, cy - 1u);
                if (cy + 1u < isl.height) push_n(cx, cy + 1u);
            }
            if (sz >= 4u) ++peak_clusters;
        }
    }
    std::uint32_t best_tc = 0u;
    for (std::size_t t = 1u; t < 256u; ++t) {
        if (tex_counts[t] > best_tc) {
            best_tc = tex_counts[t];
            out.dominant_flat48_tex = static_cast<std::uint8_t>(t);
        }
    }

    std::uint32_t mtn_rock_objs = 0u;
    if (auto gel = isl.objects("GELAENDE"); gel.ok()) {
        out.gelaende = std::move(gel).value();
        std::uint32_t flat_gel = 0u;
        for (const auto& g : out.gelaende) {
            if (g.height() == 48u) {
                ++flat_gel;
            } else if (g.height() >= 64u) {
                ++mtn_rock_objs;
            }
        }
        if (out.flat48_tiles > 0u) {
            out.foliage_permille = static_cast<std::uint16_t>(
                std::min<std::uint32_t>(1000u, (flat_gel * 1000u) / out.flat48_tiles));
        }
    }
    // Edition-neutral terrain quality score:
    // - Rewards soaring monolithic Anno 1503 pyramidal massifs (h>=112..144) with rich 3D crag
    //   rock scenery & open h=48 meadows
    // - Penalizes sawblade steep32 cliff walls, bloated flat h=64 grey scree plateaus,
    //   bare un-peaked rock domes with sparse 3D rocks, scattered spike pimples, and >68% confetti.
    {
        std::int32_t q = 0;
        if (out.max_height >= 128u) {
            q += 320;
        } else if (out.max_height >= 112u) {
            q += 200;
        } else if (out.max_height >= 96u) {
            q += 90;
        }
        q += static_cast<std::int32_t>(std::min<std::uint32_t>(260u, h96_tiles / 8u));
        q += static_cast<std::int32_t>(std::min<std::uint32_t>(160u, out.flat48_tiles / 200u));
        q -= static_cast<std::int32_t>(steep32_edges) * 3;
        const std::int32_t excess_h64 =
            static_cast<std::int32_t>(h64_tiles) - static_cast<std::int32_t>(h96_tiles) * 3;
        if (excess_h64 > 600) {
            q -= (excess_h64 - 600) / 10;
        }
        if (out.mountain_tiles > 400u && mtn_rock_objs * 10u < out.mountain_tiles) {
            q -= 220;
        }
        if (peak_clusters > 3u) {
            q -= static_cast<std::int32_t>(peak_clusters - 3u) * 55;
        }
        if (out.foliage_permille > 680u) {
            q -= static_cast<std::int32_t>(out.foliage_permille - 680u);
        }
        out.quality_score = q;
    }
    if (auto fl = isl.objects("FLUESSE"); fl.ok()) {
        out.fluesse = std::move(fl).value();
        const std::int32_t mid_x = static_cast<std::int32_t>(isl.width / 2u);
        const std::int32_t mid_y = static_cast<std::int32_t>(isl.height / 2u);
        std::uint8_t mouth_mask = 0u;
        std::uint8_t low_mask = 0u;
        std::uint8_t min_rh = 255u;
        for (const auto& o : out.fluesse) {
            if (o.anlage >= 2701u && o.anlage <= 2707u) {
                ++out.river_pieces;
                min_rh = std::min(min_rh, o.height());
            }
        }
        for (const auto& o : out.fluesse) {
            if (o.anlage < 2701u || o.anlage > 2707u) continue;
            const std::int32_t dx = static_cast<std::int32_t>(o.x) - mid_x;
            const std::int32_t dy = static_cast<std::int32_t>(o.y) - mid_y;
            std::uint8_t dir_bit = 0u;
            if (std::abs(dy) >= std::abs(dx)) {
                dir_bit = (dy < 0) ? 1u : 4u; // N or S
            } else {
                dir_bit = (dx > 0) ? 2u : 8u; // E or W
            }
            if (o.anlage == 2703u || o.anlage == 2704u) {
                mouth_mask |= dir_bit;
            } else if (o.height() <= min_rh + 4u) {
                low_mask |= dir_bit;
            }
        }
        out.river_exit_mask = mouth_mask != 0u ? mouth_mask : low_mask;
    }

    if (auto occ = isl.record("OCCUR"); occ && !occ->empty()) {
        if (auto entries = formats::tagged::parse_records(*occ, 0u); entries.ok()) {
            for (const auto& e : entries.value()) {
                if (e.name != "ENTRY2" || e.payload.size() != 24u) continue;
                const std::uint32_t otype = (formats::u32_le(e.payload, 0) >> 14) & 0x0FFFu;
                const sim::FigureType* ft = types.find_figure_type(otype);
                if (ft == nullptr || ft->bewohntype != 145u) continue;
                const float lx = std::bit_cast<float>(formats::u32_le(e.payload, 4));
                const float ly = std::bit_cast<float>(formats::u32_le(e.payload, 8));
                const float lh = std::bit_cast<float>(formats::u32_le(e.payload, 12));
                const std::uint16_t amt = formats::u16_le(e.payload, 16);
                if (!std::isfinite(lx) || !std::isfinite(ly) || !std::isfinite(lh)) continue;
                if (lx < 0.0f || ly < 0.0f || lx >= static_cast<float>(isl.width) ||
                    ly >= static_cast<float>(isl.height)) {
                    continue;
                }
                out.ores.push_back(LoadedScpTemplate::OreRec{lx, ly, lh, otype, amt});
            }
        }
    }
    return out;
}

std::optional<std::vector<std::uint8_t>> serialize_insel5(
    std::uint16_t W, std::uint16_t H, std::uint8_t climate,
    const std::vector<std::uint8_t>& height, const std::vector<std::uint16_t>& gfx,
    const std::vector<std::uint8_t>& fertility, const std::vector<PlacedItem>& gel_items,
    const std::vector<PlacedItem>& fluesse_items,
    const std::vector<LoadedScpTemplate::OreRec>& ores) {
    const std::size_t N = std::size_t{W} * H;
    std::vector<std::uint8_t> insel5_payload;
    insel5_payload.reserve(N * 4u + 16384u);
    push_u16_le(insel5_payload, 0u);
    push_u16_le(insel5_payload, 0u);
    push_u16_le(insel5_payload, W);
    push_u16_le(insel5_payload, H);
    push_u32_le(insel5_payload, 0u);

    auto write_leaf = [&](std::string_view name, std::span<const std::uint8_t> pay) {
        const auto nf = formats::chunk::name_field(name);
        if (!nf) return;
        formats::chunk::Chunk ch;
        ch.name_field = *nf;
        ch.payload = pay;
        ch.is_container = false;
        (void)formats::chunk::write_chunk(ch, insel5_payload);
    };

    std::array<std::uint8_t, 12> info_bytes{};
    info_bytes[0] = climate;
    info_bytes[4] = static_cast<std::uint8_t>(std::min<std::size_t>(ores.size(), 255u));
    write_leaf("INFO", info_bytes);

    const auto h_blocks = formats::insel::encode_blocks(height, W, H, 1u);
    for (const auto& blk : h_blocks) {
        write_leaf("HEIGHT", blk);
    }

    std::vector<std::uint8_t> gfx_raw(N * 2u);
    for (std::size_t i = 0; i < N; ++i) {
        gfx_raw[i * 2u] = static_cast<std::uint8_t>(gfx[i] & 0xFFu);
        gfx_raw[i * 2u + 1u] = static_cast<std::uint8_t>((gfx[i] >> 8) & 0xFFu);
    }
    const auto g_blocks = formats::insel::encode_blocks(gfx_raw, W, H, 2u);
    for (const auto& blk : g_blocks) {
        write_leaf("GFXID", blk);
    }

    write_leaf("FRUCHTBAR", fertility);
    append_object_blocks(gel_items, W, H, "GELAENDE", insel5_payload);
    append_object_blocks(fluesse_items, W, H, "FLUESSE", insel5_payload);

    if (!ores.empty()) {
        std::vector<std::uint8_t> occ;
        occ.reserve(ores.size() * 32u);
        for (const auto& oe : ores) {
            static constexpr std::array<std::uint8_t, 6> kTag = {'E', 'N', 'T', 'R', 'Y', '2'};
            occ.insert(occ.end(), kTag.begin(), kTag.end());
            push_u16_le(occ, 24u);
            push_u32_le(occ, (oe.type & 0x0FFFu) << 14);
            push_u32_le(occ, std::bit_cast<std::uint32_t>(oe.x));
            push_u32_le(occ, std::bit_cast<std::uint32_t>(oe.y));
            push_u32_le(occ, std::bit_cast<std::uint32_t>(oe.h));
            push_u16_le(occ, oe.amount);
            push_u16_le(occ, 0u);
            push_u32_le(occ, 0u);
        }
        write_leaf("OCCUR", occ);
    }

    const auto anno_nf = formats::chunk::name_field("ANNO");
    const auto insel_nf = formats::chunk::name_field("INSEL5");
    if (!anno_nf || !insel_nf) return std::nullopt;
    formats::chunk::Chunk insel_ch;
    insel_ch.name_field = *insel_nf;
    insel_ch.payload = insel5_payload;
    insel_ch.is_container = false;

    formats::chunk::Chunk root_ch;
    root_ch.name_field = *anno_nf;
    root_ch.is_container = true;
    root_ch.children.push_back(std::move(insel_ch));

    formats::chunk::ChunkFile cf;
    cf.chunks.push_back(std::move(root_ch));

    std::vector<std::uint8_t> final_buf;
    if (!formats::chunk::write_file(cf, final_buf)) {
        return std::nullopt;
    }
    return final_buf;
}

} // namespace

AuthenticTemplatePool build_authentic_template_pool(const IslandTemplates& templates,
                                                    const sim::TypeRegistry& types) {
    AuthenticTemplatePool pool;
    const std::size_t n = std::min(templates.summaries.size(), templates.files.size());
    for (std::size_t i = 0; i < n; ++i) {
        const auto& s = templates.summaries[i];
        const std::uint8_t clim = s.info[0];
        if (clim >= 6u) continue;
        if (s.w != s.h || (s.w != 80u && s.w != 128u && s.w != 256u)) continue;
        auto parsed = parse_scp_template(i, templates.files[i], clim, types);
        if (!parsed) continue;
        if (parsed->has_native_buildings) {
            if (parsed->dry_tiles >= 1000u) {
                pool.native_std[clim].push_back(NativeTemplateInfo{
                    i, static_cast<std::uint16_t>(s.w), parsed->dry_tiles, parsed->mountain_tiles,
                    parsed->non_snow_tiles});
            }
            continue;
        }
        if (s.w == 80u) {
            if (parsed->dry_tiles >= 1000u) {
                pool.non_native_80[clim].push_back(std::move(*parsed));
            }
            continue;
        }
        if (parsed->dry_tiles < 1500u) continue;
        if (s.w == 256u) {
            pool.non_native_256[clim].push_back(std::move(*parsed));
        } else {
            pool.non_native_128[clim].push_back(std::move(*parsed));
        }
    }
    // Sort deterministically by template_index so pool order never varies across filesystems.
    for (std::size_t c = 0; c < 6u; ++c) {
        auto by_idx = [](const LoadedScpTemplate& a, const LoadedScpTemplate& b) {
            return a.template_index < b.template_index;
        };
        std::sort(pool.non_native_256[c].begin(), pool.non_native_256[c].end(), by_idx);
        std::sort(pool.non_native_128[c].begin(), pool.non_native_128[c].end(), by_idx);
        std::sort(pool.non_native_80[c].begin(), pool.non_native_80[c].end(), by_idx);
        std::sort(pool.native_std[c].begin(), pool.native_std[c].end(),
                  [](const NativeTemplateInfo& a, const NativeTemplateInfo& b) {
                      return a.template_index < b.template_index;
                  });
    }
    return pool;
}

std::optional<std::vector<std::uint8_t>>
rotate_scp_180(const LoadedScpTemplate& tpl, const sim::TypeRegistry& types) {
    if (tpl.width == 0u || tpl.height == 0u || tpl.heights.empty() || tpl.has_native_buildings) {
        return std::nullopt;
    }
    const PlacedLobe lb = make_placed_lobe(tpl, 0, 0, 2u, types);
    std::vector<PlacedItem> fluesse_all = lb.river_items;
    fluesse_all.insert(fluesse_all.end(), lb.surf_items.begin(), lb.surf_items.end());
    return serialize_insel5(tpl.width, tpl.height, tpl.climate, lb.heights, lb.gfx, lb.fertility,
                            lb.gelaende, fluesse_all, lb.ores);
}

void smooth_and_boost_island_fertility(std::uint16_t w, std::uint16_t h, std::uint8_t climate,
                                       const std::vector<std::uint8_t>& height,
                                       std::vector<std::uint8_t>& fertility) {
    const std::size_t n = std::size_t{w} * h;
    if (w < 4u || h < 4u || height.size() != n || fertility.size() != n) {
        return;
    }
    auto is_flat48 = [&](std::uint32_t x, std::uint32_t y) -> bool {
        const std::uint32_t x1 = (x + 1u < w) ? (x + 1u) : x;
        const std::uint32_t y1 = (y + 1u < h) ? (y + 1u) : y;
        return height[std::size_t{y} * w + x] == 48u &&
               height[std::size_t{y} * w + x1] == 48u &&
               height[std::size_t{y1} * w + x] == 48u &&
               height[std::size_t{y1} * w + x1] == 48u;
    };
    std::vector<std::uint8_t> flat(n, 0u);
    std::size_t flat_total = 0u;
    for (std::uint32_t y = 0u; y < h; ++y) {
        for (std::uint32_t x = 0u; x < w; ++x) {
            const std::size_t idx = std::size_t{y} * w + x;
            if (!is_flat48(x, y)) {
                continue;
            }
            flat[idx] = 1u;
            ++flat_total;
            const std::uint8_t hi = static_cast<std::uint8_t>(fertility[idx] & 0xF0u);
            const std::uint8_t low = static_cast<std::uint8_t>(fertility[idx] & 0x0Fu);
            // Eliminate half-fertile checkerboard holes (5..9 -> 10) and boost low semi-fertile
            // soil (1..4) across all climates so meadows & plains support full farm layouts.
            std::uint8_t boosted = low;
            if (low >= 5u) {
                boosted = 10u;
            } else if (low >= 1u) {
                boosted = (climate == 5u || climate == 0u) ? 8u : 10u;
            }
            fertility[idx] = static_cast<std::uint8_t>(hi | boosted);
        }
    }
    if (flat_total == 0u) {
        return;
    }

    // Morphological closing (3 passes): seal isolated 1x1 unfertile speckles, thin dry ribbons,
    // and jagged notches surrounded by fertile flat ground.
    for (int pass = 0; pass < 3; ++pass) {
        std::vector<std::uint8_t> next = fertility;
        for (std::uint32_t y = 1u; y + 1u < h; ++y) {
            for (std::uint32_t x = 1u; x + 1u < w; ++x) {
                const std::size_t idx = std::size_t{y} * w + x;
                if (!flat[idx] || (fertility[idx] & 0x0Fu) >= 8u) {
                    continue;
                }
                const bool fn = (fertility[idx - w] & 0x0Fu) >= 8u;
                const bool fs = (fertility[idx + w] & 0x0Fu) >= 8u;
                const bool fw = (fertility[idx - 1u] & 0x0Fu) >= 8u;
                const bool fe = (fertility[idx + 1u] & 0x0Fu) >= 8u;
                int f8 = static_cast<int>(fn) + static_cast<int>(fs) + static_cast<int>(fw) +
                         static_cast<int>(fe);
                f8 += ((fertility[idx - w - 1u] & 0x0Fu) >= 8u) ? 1 : 0;
                f8 += ((fertility[idx - w + 1u] & 0x0Fu) >= 8u) ? 1 : 0;
                f8 += ((fertility[idx + w - 1u] & 0x0Fu) >= 8u) ? 1 : 0;
                f8 += ((fertility[idx + w + 1u] & 0x0Fu) >= 8u) ? 1 : 0;
                if ((fn && fs) || (fw && fe) || f8 >= 4) {
                    next[idx] = static_cast<std::uint8_t>((fertility[idx] & 0xF0u) | 10u);
                }
            }
        }
        fertility = std::move(next);
    }

    // Shrink oversized barren plains from their fertile edges inward so every climate retains
    // generous buildable farmland (<= 4% arid on temperate/prairie/jungle/tundra, <= 10% steppe/polar).
    const std::size_t max_barren =
        (climate == 5u || climate == 0u) ? (flat_total / 10u) : (flat_total / 25u);
    auto count_barren = [&]() -> std::size_t {
        std::size_t c = 0u;
        for (std::size_t i = 0u; i < n; ++i) {
            if (flat[i] && (fertility[i] & 0x0Fu) < 8u) ++c;
        }
        return c;
    };
    for (int shrink = 0; shrink < 12 && count_barren() > max_barren; ++shrink) {
        std::vector<std::uint8_t> next = fertility;
        bool any = false;
        for (std::uint32_t y = 1u; y + 1u < h; ++y) {
            for (std::uint32_t x = 1u; x + 1u < w; ++x) {
                const std::size_t idx = std::size_t{y} * w + x;
                if (!flat[idx] || (fertility[idx] & 0x0Fu) >= 8u) {
                    continue;
                }
                if ((fertility[idx - 1u] & 0x0Fu) >= 8u || (fertility[idx + 1u] & 0x0Fu) >= 8u ||
                    (fertility[idx - w] & 0x0Fu) >= 8u || (fertility[idx + w] & 0x0Fu) >= 8u) {
                    next[idx] = static_cast<std::uint8_t>((fertility[idx] & 0xF0u) | 10u);
                    any = true;
                }
            }
        }
        fertility = std::move(next);
        if (!any) {
            // Completely barren flat island fallback: lift all flat tiles to fertile 10.
            for (std::size_t i = 0u; i < n; ++i) {
                if (flat[i] && (fertility[i] & 0x0Fu) < 8u) {
                    fertility[i] = static_cast<std::uint8_t>((fertility[i] & 0xF0u) | 10u);
                }
            }
            break;
        }
    }

    // Eliminate any remaining tiny (< 24-tile) isolated unfertile blotches via 4-connected BFS.
    std::vector<std::uint8_t> vis(n, 0u);
    std::vector<std::size_t> comp;
    std::queue<std::uint32_t> q;
    static constexpr int kDx[4] = {1, -1, 0, 0};
    static constexpr int kDy[4] = {0, 0, 1, -1};
    for (std::uint32_t y = 0u; y < h; ++y) {
        for (std::uint32_t x = 0u; x < w; ++x) {
            const std::size_t start = std::size_t{y} * w + x;
            if (vis[start] || !flat[start] || (fertility[start] & 0x0Fu) >= 8u) {
                continue;
            }
            comp.clear();
            vis[start] = 1u;
            q.push(static_cast<std::uint32_t>(start));
            while (!q.empty()) {
                const std::uint32_t cur = q.front();
                q.pop();
                comp.push_back(cur);
                const int cx = static_cast<int>(cur % w);
                const int cy = static_cast<int>(cur / w);
                for (int d = 0; d < 4; ++d) {
                    const int nx = cx + kDx[d];
                    const int ny = cy + kDy[d];
                    if (nx < 0 || ny < 0 || nx >= static_cast<int>(w) ||
                        ny >= static_cast<int>(h)) {
                        continue;
                    }
                    const std::size_t ni = static_cast<std::size_t>(ny) * w + nx;
                    if (!vis[ni] && flat[ni] && (fertility[ni] & 0x0Fu) < 8u) {
                        vis[ni] = 1u;
                        q.push(static_cast<std::uint32_t>(ni));
                    }
                }
            }
            if (comp.size() < 24u) {
                for (const std::size_t ci : comp) {
                    fertility[ci] = static_cast<std::uint8_t>((fertility[ci] & 0xF0u) | 10u);
                }
            }
        }
    }
}

std::optional<std::vector<std::uint8_t>>
compose_super_island(const SuperIslandRequest& req, const AuthenticTemplatePool& pool,
                     const sim::TypeRegistry& types) {
    const std::uint16_t W = req.width;
    const std::uint16_t H = req.height;
    if (W < 128u || H < 128u || W > 512u || H > 512u || W != H) {
        return std::nullopt;
    }
    const std::uint8_t climate = std::min<std::uint8_t>(req.climate, 5u);

    const bool use_256 = (W >= 320u && !pool.non_native_256[climate].empty());
    const bool use_80 = (!use_256 && W == 128u && climate == 0u && !pool.non_native_80[0].empty());
    const auto& src_list = use_256 ? pool.non_native_256[climate]
                                   : (use_80 ? pool.non_native_80[0] : pool.non_native_128[climate]);
    if (src_list.empty()) {
        return std::nullopt;
    }

    const std::uint64_t island_seed =
        (static_cast<std::uint64_t>(req.seed) * 0x9E3779B97F4A7C15ULL) ^
        (static_cast<std::uint64_t>(req.link_number) * 0xBF58476D1CE4E5B9ULL) ^
        (static_cast<std::uint64_t>(climate) << 40) ^ (static_cast<std::uint64_t>(W) << 24);
    SplitMix64 rng(island_seed);

    // 1. Build a quality-curated, deterministically shuffled candidate order from `src_list`.
    //    - Exclude narrow <5500-dry-tile 128x128 islets so adjacent lobes solidly overlap.
    //    - On Polar (climate == 0), prefer pure snow/ice templates (non_snow_tiles <= 220) so
    //      ice archipelagos never show an awkward green temperate grass hole in the center.
    //    - For 256x256 climates with rich pools (>=6 templates), prefer the top ~65% highest
    //      `quality_score` templates (soaring monolithic Anno 1503 mountains & open meadows).
    std::vector<std::size_t> order;
    order.reserve(src_list.size());
    for (std::size_t i = 0; i < src_list.size(); ++i) {
        if (use_80) {
            if (src_list[i].non_snow_tiles > 20u) continue;
        } else if (!use_256) {
            if (src_list[i].dry_tiles < 5500u) continue;
        }
        order.push_back(i);
    }
    if (order.size() < (use_80 ? 2u : 4u)) {
        order.clear();
        for (std::size_t i = 0; i < src_list.size(); ++i) {
            order.push_back(i);
        }
    }
    if ((use_256 || climate == 3u) && order.size() >= 6u) {
        std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
            return src_list[a].quality_score > src_list[b].quality_score;
        });
        const std::size_t keep_n = std::max<std::size_t>(4u, (order.size() * 2u + 1u) / 3u);
        order.resize(std::min(order.size(), keep_n));
    }
    for (std::size_t i = order.size(); i > 1u; --i) {
        const std::size_t j = rng.range(static_cast<std::uint32_t>(i));
        std::swap(order[i - 1u], order[j]);
    }
    // Deprioritize anchor templates already used by earlier super-islands in the same world so
    // no two Huge continents share the same primary landmass or silhouette!
    if (!req.avoid_templates.empty() && order.size() >= 2u) {
        auto is_avoided = [&](std::size_t i) {
            const std::size_t tidx = src_list[i].template_index;
            return std::find(req.avoid_templates.begin(), req.avoid_templates.end(), tidx) !=
                   req.avoid_templates.end();
        };
        std::stable_partition(order.begin(), order.end(),
                              [&](std::size_t i) { return !is_avoided(i); });
    }
    // Match sub-biome ground texture & foliage density to the anchor lobe (order[0]) so fused
    // lobes never create jarring half-sand/half-pine or dry-tan-vs-emerald biome splits!
    if (order.size() >= 3u) {
        const auto& anchor = src_list[order.front()];
        std::stable_sort(order.begin() + 1, order.end(), [&](std::size_t a, std::size_t b) {
            const auto& ta = src_list[a];
            const auto& tb = src_list[b];
            const bool tex_a = (ta.dominant_flat48_tex == anchor.dominant_flat48_tex);
            const bool tex_b = (tb.dominant_flat48_tex == anchor.dominant_flat48_tex);
            if (tex_a != tex_b) return tex_a;
            const int fd_a = std::abs(static_cast<int>(ta.foliage_permille) -
                                      static_cast<int>(anchor.foliage_permille));
            const int fd_b = std::abs(static_cast<int>(tb.foliage_permille) -
                                      static_cast<int>(anchor.foliage_permille));
            // Strict weak ordering (bucketized by 120 permille) for 100% MSVC/GCC parity.
            const int bucket_a = fd_a / 120;
            const int bucket_b = fd_b / 120;
            if (bucket_a != bucket_b) return bucket_a < bucket_b;
            return false;
        });
    }
    // Keep anchor unique across continents; for starters just gently verify the anchor has decent
    // coastal flatlands (>= 20k flat48 tiles on 256x256) without collapsing starters to clones.
    if (req.starter_island && use_256 && src_list[order.front()].flat48_tiles < 20000u) {
        for (std::size_t i = 1u; i < order.size(); ++i) {
            if (src_list[order[i]].flat48_tiles >= 20000u) {
                std::swap(order[0], order[i]);
                break;
            }
        }
    }

    // 2. Construct varied organic multi-lobe continent silhouettes (Crescent / Sweeping Triangle /
    //    Asymmetric Mega-Continent) so every Huge island looks like an iconic hand-crafted
    //    Anno 1503 landmass with sweeping bays and natural peninsulas — never a rigid 2x2 brick!
    struct LobeSlot {
        std::int32_t ox = 0;
        std::int32_t oy = 0;
        std::uint8_t ocean_mask = 0; // bit0=N, bit1=E, bit2=S, bit3=W
    };
    std::vector<LobeSlot> slots;
    auto snap3 = [](std::int32_t v, std::int32_t lo_v, std::int32_t hi_v) -> std::int32_t {
        std::int32_t c = std::clamp(v, lo_v, hi_v);
        std::int32_t s = ((c + 1) / 3) * 3;
        if (s < lo_v) s += 3;
        if (s > hi_v) s -= 3;
        return std::clamp(s, lo_v, hi_v);
    };
    if (use_80) {
        // Pure-snow 128x128 Polar composition from 2-3 distinct 80x80 Polar ice templates:
        // yields varied organic Arctic silhouettes (diagonal ridge, curved crescent, or 3-lobe
        // ice floe cluster) with zero copy-pasting and zero green center grass holes!
        const std::int32_t min_o = 6;
        const std::int32_t max_o = static_cast<std::int32_t>(W) - 80 - min_o; // 42
        const std::uint32_t arch = rng.range(6u);
        std::vector<LobeSlot> base;
        if (arch == 0u) {
            base = {{9, 9, 0b1001u}, {39, 39, 0b0110u}};
        } else if (arch == 1u) {
            base = {{39, 9, 0b0011u}, {9, 39, 0b1100u}};
        } else if (arch == 2u) {
            base = {{9, 21, 0b1101u}, {39, 24, 0b0111u}};
        } else if (arch == 3u) {
            base = {{24, 9, 0b1011u}, {9, 39, 0b1100u}, {39, 39, 0b0110u}};
        } else if (arch == 4u) {
            base = {{9, 9, 0b1001u}, {39, 9, 0b0011u}, {24, 39, 0b1110u}};
        } else {
            base = {{9, 9, 0b1001u}, {9, 39, 0b1100u}, {39, 24, 0b0111u}};
        }
        for (const auto& s : base) {
            const std::int32_t jx = rng.signed_range(-3, 3);
            const std::int32_t jy = rng.signed_range(-3, 3);
            slots.push_back(LobeSlot{snap3(s.ox + jx, min_o, max_o),
                                     snap3(s.oy + jy, min_o, max_o), s.ocean_mask});
        }
    } else if (use_256) {
        const std::int32_t min_o = (W >= 448u) ? 10 : 6;
        const std::int32_t max_o = static_cast<std::int32_t>(W) - 256 - min_o;
        const std::int32_t mid = (min_o + max_o) / 2;
        const std::int32_t lo = (W >= 448u) ? 18 : 10;
        const std::int32_t hi = (W >= 448u) ? 174 : static_cast<std::int32_t>(W) - 266;
        const std::int32_t jit = (W >= 448u) ? 10 : 6;

        // Archetype selection:
        // - W == 384: 50% 3-lobe Crescent Bay, 50% 3-lobe Sweeping Triangle
        // - W >= 448: 35% 3-lobe Grand Crescent, 35% 3-lobe Grand Triangle, 30% Asymmetric 4-lobe
        const std::uint32_t shape_roll = rng.range(20u);
        const bool four_lobe = (W >= 448u) && (shape_roll >= 14u);
        const bool triangle = !four_lobe && ((shape_roll & 1u) != 0u);
        const std::uint32_t orient = rng.range(4u);

        std::vector<LobeSlot> base;
        if (four_lobe) {
            // Asymmetric 4-lobe continent: pull one wing slightly inward for a dramatic deep cove
            // instead of a uniform box, while keeping >= 55-tile solid dry overlap on all seams.
            base = {
                {lo, lo, 0b1001u}, // NW
                {hi, lo, 0b0011u}, // NE
                {lo, hi, 0b1100u}, // SW
                {hi, hi, 0b0110u}, // SE
            };
            const std::size_t tucked = orient;
            base[tucked].ox += (base[tucked].ox == lo ? 16 : -16);
            base[tucked].oy += (base[tucked].oy == lo ? 16 : -16);
        } else if (triangle) {
            // 3-lobe Sweeping Triangle (4 cardinal apex orientations): every pair shares >= 50
            // solid dry tiles, carving three sweeping bays & peninsulas across the full 384/448 span!
            switch (orient) {
            case 0u: // Apex North
                base = {{mid, lo, 0b1011u}, {lo, hi, 0b1100u}, {hi, hi, 0b0110u}};
                break;
            case 1u: // Apex East
                base = {{hi, mid, 0b0111u}, {lo, lo, 0b1001u}, {lo, hi, 0b1100u}};
                break;
            case 2u: // Apex South
                base = {{mid, hi, 0b1110u}, {lo, lo, 0b1001u}, {hi, lo, 0b0011u}};
                break;
            default: // Apex West
                base = {{lo, mid, 0b1101u}, {hi, lo, 0b0011u}, {hi, hi, 0b0110u}};
                break;
            }
        } else {
            // 3-lobe Grand Crescent / L-Peninsula: omit 1 of the 4 quadrants to carve a huge
            // natural Anno 1503 harbor bay, tucking the elbow slightly inward for a solid heartland.
            const std::array<LobeSlot, 4> corners = {{
                {lo, lo, 0b1001u}, // 0: NW
                {hi, lo, 0b0011u}, // 1: NE
                {lo, hi, 0b1100u}, // 2: SW
                {hi, hi, 0b0110u}, // 3: SE
            }};
            const std::size_t omit = orient;
            const std::size_t elbow = 3u - omit;
            for (std::size_t ci = 0; ci < 4u; ++ci) {
                if (ci == omit) continue;
                LobeSlot s = corners[ci];
                if (ci == elbow) {
                    s.ox += (s.ox == lo ? 14 : -14);
                    s.oy += (s.oy == lo ? 14 : -14);
                } else {
                    // Open-bay side also faces outer sea on the omitted quadrant!
                    if ((omit ^ ci) == 1u) s.ocean_mask |= (omit & 1u) ? 2u : 8u;
                    if ((omit ^ ci) == 2u) s.ocean_mask |= (omit & 2u) ? 4u : 1u;
                }
                base.push_back(s);
            }
        }
        for (const auto& s : base) {
            const std::int32_t jx = rng.signed_range(-jit, jit);
            const std::int32_t jy = rng.signed_range(-jit, jit);
            slots.push_back(LobeSlot{snap3(s.ox + jx, min_o, max_o),
                                     snap3(s.oy + jy, min_o, max_o), s.ocean_mask});
        }
    } else {
        // Climate only has 128x128 non-native templates (e.g. Prairie 256 / 384 / 448).
        // Use 72..76-tile step so ~104-tile-wide dry islands overlap by ~30 solid dry tiles on
        // every shared edge, preventing pinched bays and inland water holes.
        std::vector<std::int32_t> grid;
        std::int32_t jit = 4;
        if (W <= 256u) {
            grid = {27, 99};
        } else if (W <= 384u) {
            grid = {48, 123, 198};
            jit = 5;
        } else {
            grid = {39, 114, 189, 261};
            jit = 5;
        }
        const std::size_t g = grid.size();
        const std::int32_t min_o = 6;
        const std::int32_t max_o = static_cast<std::int32_t>(W) - 128 - min_o;
        for (std::size_t gy = 0; gy < g; ++gy) {
            for (std::size_t gx = 0; gx < g; ++gx) {
                std::uint8_t mask = 0u;
                if (gy == 0u) mask |= 1u;
                if (gx + 1u == g) mask |= 2u;
                if (gy + 1u == g) mask |= 4u;
                if (gx == 0u) mask |= 8u;
                const std::int32_t jx = rng.signed_range(-jit, jit);
                const std::int32_t jy = rng.signed_range(-jit, jit);
                slots.push_back(LobeSlot{snap3(grid[gx] + jx, min_o, max_o),
                                         snap3(grid[gy] + jy, min_o, max_o), mask});
            }
        }
    }

    // Ensure at least one river-bearing template sits among the chosen slots when desired, while
    // keeping order[0] (the deduplicated anchor) intact.
    const std::size_t active_slots = std::min<std::size_t>(order.size(), slots.size());
    if (req.prefer_river && active_slots >= 2u) {
        bool has_riv = false;
        for (std::size_t i = 0; i < active_slots; ++i) {
            if (src_list[order[i]].river_pieces > 0u) {
                has_riv = true;
                break;
            }
        }
        if (!has_riv) {
            for (std::size_t i = active_slots; i < order.size(); ++i) {
                if (src_list[order[i]].river_pieces > 0u) {
                    std::swap(order[active_slots - 1u], order[i]);
                    break;
                }
            }
        }
    }
    if (req.used_templates_out != nullptr && !order.empty()) {
        req.used_templates_out->push_back(src_list[order.front()].template_index);
    }

    // 3. Instantiate lobes (prefer rot == 0 to preserve 100% original artist mountain lighting and
    //    rock layering; use rot == 2 or small snapped-to-3 offset adjustments when needed to aim
    //    a river mouth toward open ocean OR prevent two lobes' mountains from colliding and
    //    stripping each other's 3D spires!).
    std::vector<PlacedLobe> lobes;
    lobes.reserve(slots.size());
    for (std::size_t si = 0; si < slots.size(); ++si) {
        const std::size_t tpl_i = order[si % order.size()];
        const LoadedScpTemplate& tpl = src_list[tpl_i];
        std::uint8_t base_rot = (si >= order.size()) ? 2u : 0u;
        int riv_pref = 0; // >0 prefers rot 0, <0 prefers rot 2
        if (tpl.river_exit_mask != 0u && slots[si].ocean_mask != 0u) {
            const int s0 =
                popcount4(static_cast<std::uint8_t>(tpl.river_exit_mask & slots[si].ocean_mask));
            const int s2 = popcount4(static_cast<std::uint8_t>(
                rotate_exit_mask_180(tpl.river_exit_mask) & slots[si].ocean_mask));
            riv_pref = s0 - s2;
            if (s2 > s0) {
                base_rot = 2u;
            } else if (s0 >= s2 && si < order.size()) {
                base_rot = 0u;
            }
        }
        std::int32_t best_ox = slots[si].ox;
        std::int32_t best_oy = slots[si].oy;
        std::uint8_t best_rot = base_rot;
        if (si > 0u && tpl.mountain_tiles > 0u) {
            const std::int32_t min_c = 6;
            const std::int32_t max_c =
                std::max<std::int32_t>(min_c, static_cast<std::int32_t>(W) -
                                                  static_cast<std::int32_t>(tpl.width) - min_c);
            auto eval_mtn_clash = [&](std::int32_t cand_ox, std::int32_t cand_oy,
                                      std::uint8_t cand_rot, std::uint32_t& dry_overlap) {
                std::uint32_t clash = 0u;
                dry_overlap = 0u;
                const std::int32_t tw = static_cast<std::int32_t>(tpl.width);
                const std::int32_t th = static_cast<std::int32_t>(tpl.height);
                for (std::int32_t ly = 0; ly < th; ly += 4) {
                    const std::int32_t cy = cand_oy + ly;
                    if (cy < 0 || cy >= static_cast<std::int32_t>(H)) continue;
                    const std::int32_t sy = (cand_rot == 2u) ? (th - 1 - ly) : ly;
                    for (std::int32_t lx = 0; lx < tw; lx += 4) {
                        const std::int32_t cx = cand_ox + lx;
                        if (cx < 0 || cx >= static_cast<std::int32_t>(W)) continue;
                        const std::int32_t sx = (cand_rot == 2u) ? (tw - 1 - lx) : lx;
                        const std::uint8_t ch =
                            tpl.heights[static_cast<std::size_t>(sy) * tpl.width + sx];
                        if (ch < 48u) continue;
                        bool prev_dry = false;
                        bool prev_mtn = false;
                        for (const PlacedLobe& pl : lobes) {
                            const std::uint8_t ph = pl.h_at(cx, cy);
                            if (ph >= 48u) prev_dry = true;
                            if (ph > 48u || pl.halo_at(cx, cy) >= 3u) prev_mtn = true;
                        }
                        if (prev_dry) ++dry_overlap;
                        if (ch > 48u && prev_mtn) ++clash;
                    }
                }
                return clash;
            };
            std::uint32_t base_dry = 0u;
            std::uint32_t best_clash = eval_mtn_clash(best_ox, best_oy, best_rot, base_dry);
            if (best_clash > 0u) {
                static constexpr std::array<std::pair<std::int32_t, std::int32_t>, 9> kShifts{{
                    {0, 0}, {12, 0}, {-12, 0}, {0, 12}, {0, -12},
                    {9, 9}, {-9, 9}, {9, -9}, {-9, -9},
                }};
                const std::uint32_t min_dry = std::max<std::uint32_t>(24u, (base_dry * 7u) / 10u);
                std::int32_t best_pen = static_cast<std::int32_t>(best_clash) * 100;
                for (const std::uint8_t cr : {base_rot, static_cast<std::uint8_t>(base_rot ^ 2u)}) {
                    const int rot_pen =
                        (cr == base_rot) ? 0 : (riv_pref != 0 ? 450 : 40);
                    for (const auto [dx, dy] : kShifts) {
                        const std::int32_t cox = snap3(slots[si].ox + dx, min_c, max_c);
                        const std::int32_t coy = snap3(slots[si].oy + dy, min_c, max_c);
                        std::uint32_t dry_ov = 0u;
                        const std::uint32_t cl = eval_mtn_clash(cox, coy, cr, dry_ov);
                        if (dry_ov < min_dry) continue;
                        const std::int32_t pen =
                            static_cast<std::int32_t>(cl) * 100 + rot_pen +
                            (std::abs(dx) + std::abs(dy));
                        if (pen < best_pen) {
                            best_pen = pen;
                            best_clash = cl;
                            best_ox = cox;
                            best_oy = coy;
                            best_rot = cr;
                        }
                    }
                }
            }
        }
        lobes.push_back(make_placed_lobe(tpl, best_ox, best_oy, best_rot, types));
    }

    // 3B. Curate Prairie (climate == 3) composed multi-lobe hills: Prairie only ships 128x128
    //     templates, and some 5B/6B templates contain scattered tiny low gravel hummocks that look
    //     chaotic when composed across 3x3 / 4x4 lobes. First prune disconnected small/low micro-
    //     mound components (< 45 tiles, or low h<=64 mounds < 90 tiles) on every Prairie lobe; then
    //     keep cohesive full mountain massifs on 1 anchor lobe per quadrant (preferring the largest
    //     contiguous peak massif) and flatten redundant interior lobes into lush rolling prairie!
    if (climate == 3u && !use_256 && lobes.size() >= 4u) {
        auto cleanup_flattened = [](PlacedLobe& lb, const std::vector<std::uint8_t>& flattened) {
            const std::size_t ln = std::size_t{lb.sw} * lb.sh;
            // Recompute mtn_halo from remaining h > 48 tiles so kept peaks keep intact skirts while
            // flattened mounds' 4-tile halo is erased cleanly to seamless prairie grass!
            std::vector<std::uint8_t> new_halo(ln, 0u);
            for (std::size_t i = 0; i < ln; ++i) {
                if (lb.heights[i] > 48u) new_halo[i] = 5u;
            }
            for (std::uint8_t pass = 4u; pass >= 1u; --pass) {
                const std::uint8_t want = static_cast<std::uint8_t>(pass + 1u);
                for (std::size_t ly = 1u; ly + 1u < lb.sh; ++ly) {
                    for (std::size_t lx = 1u; lx + 1u < lb.sw; ++lx) {
                        const std::size_t li = ly * lb.sw + lx;
                        if (new_halo[li] != 0u || lb.heights[li] < 48u) continue;
                        if (new_halo[li - 1u] == want || new_halo[li + 1u] == want ||
                            new_halo[li - lb.sw] == want || new_halo[li + lb.sw] == want ||
                            new_halo[li - lb.sw - 1u] == want ||
                            new_halo[li - lb.sw + 1u] == want ||
                            new_halo[li + lb.sw - 1u] == want ||
                            new_halo[li + lb.sw + 1u] == want) {
                            new_halo[li] = pass;
                        }
                    }
                }
            }
            for (std::size_t i = 0; i < ln; ++i) {
                if (flattened[i] || (lb.mtn_halo[i] != 0u && new_halo[i] == 0u)) {
                    lb.gfx[i] = 0u;
                    lb.fertility[i] = 10u;
                }
            }
            lb.mtn_halo = std::move(new_halo);
            std::erase_if(lb.gelaende, [&](const PlacedItem& it) {
                const std::int32_t lx = static_cast<std::int32_t>(it.x) - lb.ox;
                const std::int32_t ly = static_cast<std::int32_t>(it.y) - lb.oy;
                if (lx >= 0 && ly >= 0 && lx < static_cast<std::int32_t>(lb.sw) &&
                    ly < static_cast<std::int32_t>(lb.sh)) {
                    const std::size_t li = static_cast<std::size_t>(ly) * lb.sw + lx;
                    if (flattened[li] || lb.gfx[li] == 0u) return true;
                }
                return false;
            });
            std::erase_if(lb.ores, [&](const LoadedScpTemplate::OreRec& ore) {
                const std::int32_t lx = static_cast<std::int32_t>(ore.x) - lb.ox;
                const std::int32_t ly = static_cast<std::int32_t>(ore.y) - lb.oy;
                if (lx >= 0 && ly >= 0 && lx < static_cast<std::int32_t>(lb.sw) &&
                    ly < static_cast<std::int32_t>(lb.sh)) {
                    return flattened[static_cast<std::size_t>(ly) * lb.sw + lx] != 0u;
                }
                return false;
            });
        };

        // Pass 1: Prune ONLY tiny low rock pimples (max_h <= 64 and < 40 tiles) while keeping
        // EVERY tall soaring peak (max_h >= 80) intact, and rank each lobe by its template
        // quality_score + peak height so cohesive monolithic Anno 1503 Prairie peaks beat flat
        // jagged h=64 plateaus.
        std::vector<std::int64_t> lobe_massif_score(lobes.size(), std::numeric_limits<std::int64_t>::min());
        for (std::size_t k = 0; k < lobes.size(); ++k) {
            PlacedLobe& lb = lobes[k];
            const std::size_t ln = std::size_t{lb.sw} * lb.sh;
            std::vector<std::uint8_t> vis(ln, 0u);
            std::vector<std::uint8_t> flattened(ln, 0u);
            bool any_pruned = false;
            std::uint8_t lobe_max_h = 48u;
            std::uint32_t lobe_mtn_tiles = 0u;
            std::vector<std::size_t> comp;
            for (std::size_t i = 0; i < ln; ++i) {
                if (vis[i] || lb.heights[i] <= 48u) continue;
                comp.clear();
                std::queue<std::size_t> q;
                vis[i] = 1u;
                q.push(i);
                std::uint8_t max_h = lb.heights[i];
                while (!q.empty()) {
                    const std::size_t cur = q.front();
                    q.pop();
                    comp.push_back(cur);
                    if (lb.heights[cur] > max_h) max_h = lb.heights[cur];
                    const std::size_t cx = cur % lb.sw;
                    const std::size_t cy = cur / lb.sw;
                    for (int dy = -1; dy <= 1; ++dy) {
                        for (int dx = -1; dx <= 1; ++dx) {
                            if (dx == 0 && dy == 0) continue;
                            const std::int32_t nx = static_cast<std::int32_t>(cx) + dx;
                            const std::int32_t ny = static_cast<std::int32_t>(cy) + dy;
                            if (nx < 0 || ny < 0 || nx >= static_cast<std::int32_t>(lb.sw) ||
                                ny >= static_cast<std::int32_t>(lb.sh))
                                continue;
                            const std::size_t ni = static_cast<std::size_t>(ny) * lb.sw + nx;
                            if (!vis[ni] && lb.heights[ni] > 48u) {
                                vis[ni] = 1u;
                                q.push(ni);
                            }
                        }
                    }
                }
                if (max_h <= 64u && comp.size() < 40u) {
                    for (const std::size_t ci : comp) {
                        lb.heights[ci] = 48u;
                        flattened[ci] = 1u;
                    }
                    any_pruned = true;
                } else {
                    if (max_h > lobe_max_h) lobe_max_h = max_h;
                    lobe_mtn_tiles += static_cast<std::uint32_t>(comp.size());
                }
            }
            if (any_pruned) {
                cleanup_flattened(lb, flattened);
            }
            if (lobe_mtn_tiles >= 40u) {
                const std::int64_t q = lb.src != nullptr ? lb.src->quality_score : 0;
                lobe_massif_score[k] = q + static_cast<std::int64_t>(lobe_max_h) * 8;
            }
        }

        const std::size_t target_mtn_lobes = (W >= 448u) ? 4u : ((W >= 384u) ? 3u : 2u);
        std::vector<std::uint8_t> keep_mtn(lobes.size(), 0u);
        std::array<std::optional<std::size_t>, 4> quad_best;
        std::array<std::int64_t, 4> quad_score = {
            std::numeric_limits<std::int64_t>::min(), std::numeric_limits<std::int64_t>::min(),
            std::numeric_limits<std::int64_t>::min(), std::numeric_limits<std::int64_t>::min()};
        for (std::size_t k = 0; k < lobes.size(); ++k) {
            if (lobe_massif_score[k] == std::numeric_limits<std::int64_t>::min()) continue;
            const std::size_t qx = (lobes[k].cx * 2 >= static_cast<std::int32_t>(W)) ? 1u : 0u;
            const std::size_t qy = (lobes[k].cy * 2 >= static_cast<std::int32_t>(H)) ? 2u : 0u;
            const std::size_t qi = qx | qy;
            if (!quad_best[qi].has_value() || lobe_massif_score[k] > quad_score[qi]) {
                quad_best[qi] = k;
                quad_score[qi] = lobe_massif_score[k];
            }
        }
        std::size_t kept_n = 0u;
        for (std::size_t qi = 0; qi < 4u && kept_n < target_mtn_lobes; ++qi) {
            const std::size_t rot_q = (qi + static_cast<std::size_t>(island_seed & 3u)) & 3u;
            if (quad_best[rot_q].has_value()) {
                keep_mtn[*quad_best[rot_q]] = 1u;
                ++kept_n;
            }
        }
        for (std::size_t k = 0; k < lobes.size(); ++k) {
            if (keep_mtn[k]) continue;
            PlacedLobe& lb = lobes[k];
            const std::size_t ln = std::size_t{lb.sw} * lb.sh;
            std::vector<std::uint8_t> flattened(ln, 0u);
            bool any_flat = false;
            for (std::size_t i = 0; i < ln; ++i) {
                if (lb.heights[i] > 48u) {
                    lb.heights[i] = 48u;
                    flattened[i] = 1u;
                    any_flat = true;
                }
            }
            if (!any_flat) continue;
            cleanup_flattened(lb, flattened);
            lb.ores.clear();
        }
    }

    // 4. Build authentic climate lookup tables from the chosen real .scp lobes:
    //    - exact 4-corner height signature -> most frequent genuine GFXID (std::map for 100%
    //      cross-platform MSVC/GCC iteration parity!)
    //    - deep-interior h=48 flat meadow GFXIDs (zero coast/cliff transition edge tiles!)
    //    - organic BiomeFloraPalette mined from all lobes' real flat h=48 1x1 GELAENDE flora.
    std::map<std::uint32_t, std::map<std::uint16_t, std::uint32_t>> corner_gfx_counts;
    std::vector<std::uint16_t> flat48_interior_gfx;
    constexpr std::uint32_t kFlat48Sig = pack_corners(48u, 48u, 48u, 48u);

    for (const PlacedLobe& lb : lobes) {
        // Mask out riverbeds + 5-tile brown dirt riverbanks so corner_to_gfx and
        // flat48_interior_gfx never sample brown riverbed dirt onto dry meadows or hills!
        std::vector<std::uint8_t> near_riv(std::size_t{lb.sw} * lb.sh, 0u);
        for (const auto& r : lb.river_items) {
            const std::int32_t rx = static_cast<std::int32_t>(r.x) - lb.ox;
            const std::int32_t ry = static_cast<std::int32_t>(r.y) - lb.oy;
            for (std::int32_t dy = -5; dy <= 7; ++dy) {
                for (std::int32_t dx = -5; dx <= 7; ++dx) {
                    const std::int32_t nx = rx + dx;
                    const std::int32_t ny = ry + dy;
                    if (nx >= 0 && ny >= 0 && nx < static_cast<std::int32_t>(lb.sw) &&
                        ny < static_cast<std::int32_t>(lb.sh)) {
                        near_riv[static_cast<std::size_t>(ny) * lb.sw + nx] = 1u;
                    }
                }
            }
        }
        for (std::int32_t ly = 1; ly + 2 < static_cast<std::int32_t>(lb.sh); ++ly) {
            for (std::int32_t lx = 1; lx + 2 < static_cast<std::int32_t>(lb.sw); ++lx) {
                const std::size_t li = static_cast<std::size_t>(ly) * lb.sw + lx;
                if (near_riv[li]) continue;
                const std::uint16_t g = lb.gfx[li];
                if (g == 0u) continue;
                const std::uint8_t c0 = lb.heights[li];
                const std::uint8_t c1 = lb.heights[li + 1u];
                const std::uint8_t c2 = lb.heights[li + lb.sw];
                const std::uint8_t c3 = lb.heights[li + lb.sw + 1u];
                const std::uint32_t sig = pack_corners(c0, c1, c2, c3);
                ++corner_gfx_counts[sig][g];
                if (sig == kFlat48Sig) {
                    // Require 3x3 ring of h==48 vertices so transition grass tiles are excluded.
                    bool deep = true;
                    for (std::int32_t dy = -1; dy <= 2 && deep; ++dy) {
                        for (std::int32_t dx = -1; dx <= 2; ++dx) {
                            const std::int32_t nx = lx + dx;
                            const std::int32_t ny = ly + dy;
                            if (nx < 0 || ny < 0 || nx >= static_cast<std::int32_t>(lb.sw) ||
                                ny >= static_cast<std::int32_t>(lb.sh) ||
                                lb.heights[static_cast<std::size_t>(ny) * lb.sw + nx] != 48u ||
                                near_riv[static_cast<std::size_t>(ny) * lb.sw + nx] != 0u) {
                                deep = false;
                                break;
                            }
                        }
                    }
                    if (deep && flat48_interior_gfx.size() < 4096u) {
                        flat48_interior_gfx.push_back(g);
                    }
                }
            }
        }
    }

    std::map<std::uint32_t, std::uint16_t> corner_to_gfx;
    std::vector<std::pair<std::uint32_t, std::uint16_t>> corner_table_list;
    corner_table_list.reserve(corner_gfx_counts.size());
    for (const auto& [sig, gmap] : corner_gfx_counts) {
        std::uint16_t best_g = 0u;
        std::uint32_t best_c = 0u;
        for (const auto& [g, cnt] : gmap) {
            if (cnt > best_c) {
                best_c = cnt;
                best_g = g;
            }
        }
        if (best_g != 0u) {
            corner_to_gfx[sig] = best_g;
            corner_table_list.emplace_back(sig, best_g);
        }
    }
    if (flat48_interior_gfx.empty()) {
        if (auto it = corner_to_gfx.find(kFlat48Sig); it != corner_to_gfx.end()) {
            flat48_interior_gfx.push_back(it->second);
        } else if (!corner_table_list.empty()) {
            flat48_interior_gfx.push_back(corner_table_list.front().second);
        } else {
            return std::nullopt;
        }
    }

    // Mine an organic, edition-neutral flat-meadow flora palette from ALL chosen lobes' deep
    // non-river h=48 1x1 GELAENDE scenery (replacing tiled 16x16 patches so filled valleys and
    // healed river corridors NEVER exhibit periodic 16-tile striping or straight forest walls!).
    struct BiomeFloraPalette {
        std::vector<PlacedItem> core_woods;   // >= 3 adjacent 1x1 flora (dense canopy groves)
        std::vector<PlacedItem> edge_woods;   // 1..2 adjacent 1x1 flora (woodland taper/saplings)
        std::vector<PlacedItem> meadow_decor; // isolated 0-neighbor bushes/grasses/flowers
        std::uint32_t target_foliage_permille = 320u;
    } flora;
    {
        std::uint64_t fsum = 0u;
        for (const PlacedLobe& lb : lobes) {
            if (lb.src != nullptr) fsum += lb.src->foliage_permille;
            const std::size_t ln = std::size_t{lb.sw} * lb.sh;
            std::vector<std::uint8_t> lb_riv(ln, 0u);
            for (const auto& r : lb.river_items) {
                const std::int32_t rx = static_cast<std::int32_t>(r.x) - lb.ox;
                const std::int32_t ry = static_cast<std::int32_t>(r.y) - lb.oy;
                for (std::int32_t dy = -5; dy <= 7; ++dy) {
                    const std::int32_t ny = ry + dy;
                    if (ny < 0 || ny >= static_cast<std::int32_t>(lb.sh)) continue;
                    for (std::int32_t dx = -5; dx <= 7; ++dx) {
                        const std::int32_t nx = rx + dx;
                        if (nx >= 0 && nx < static_cast<std::int32_t>(lb.sw)) {
                            lb_riv[static_cast<std::size_t>(ny) * lb.sw + nx] = 1u;
                        }
                    }
                }
            }
            std::vector<std::uint8_t> has_gel(ln, 0u);
            std::vector<std::pair<std::size_t, PlacedItem>> flat1x1;
            flat1x1.reserve(lb.gelaende.size() / 2u);
            for (const PlacedItem& g : lb.gelaende) {
                if ((g.state >> 8) != 48u) continue;
                const auto [fw, fh] = object_footprint(types, g.anlage, g.rotation);
                if (fw != 1u || fh != 1u) continue;
                const std::int32_t lx = static_cast<std::int32_t>(g.x) - lb.ox;
                const std::int32_t ly = static_cast<std::int32_t>(g.y) - lb.oy;
                if (lx < 2 || ly < 2 || lx + 2 >= static_cast<std::int32_t>(lb.sw) ||
                    ly + 2 >= static_cast<std::int32_t>(lb.sh)) {
                    continue;
                }
                const std::size_t li = static_cast<std::size_t>(ly) * lb.sw + lx;
                if (lb.heights[li] != 48u || lb.heights[li + 1u] != 48u ||
                    lb.heights[li + lb.sw] != 48u || lb.heights[li + lb.sw + 1u] != 48u ||
                    lb_riv[li] != 0u || lb.mtn_halo[li] != 0u) {
                    continue;
                }
                has_gel[li] = 1u;
                flat1x1.emplace_back(li, g);
            }
            for (const auto& [li, g] : flat1x1) {
                const int nbrs = has_gel[li - lb.sw - 1u] + has_gel[li - lb.sw] +
                                 has_gel[li - lb.sw + 1u] + has_gel[li - 1u] + has_gel[li + 1u] +
                                 has_gel[li + lb.sw - 1u] + has_gel[li + lb.sw] +
                                 has_gel[li + lb.sw + 1u];
                if (nbrs >= 3) {
                    if (flora.core_woods.size() < 4096u) flora.core_woods.push_back(g);
                } else if (nbrs >= 1) {
                    if (flora.edge_woods.size() < 2048u) flora.edge_woods.push_back(g);
                } else {
                    if (flora.meadow_decor.size() < 1024u) flora.meadow_decor.push_back(g);
                }
            }
        }
        if (!lobes.empty()) {
            flora.target_foliage_permille =
                std::clamp<std::uint32_t>(static_cast<std::uint32_t>(fsum / lobes.size()), 120u, 520u);
        }
        // Sort core_woods by (anlage, rotation, state) so low-frequency stand noise groups similar
        // tree species into natural groves rather than uniform salt-and-pepper confetti.
        auto by_species = [](const PlacedItem& a, const PlacedItem& b) {
            if (a.anlage != b.anlage) return a.anlage < b.anlage;
            if (a.rotation != b.rotation) return a.rotation < b.rotation;
            return a.state < b.state;
        };
        std::sort(flora.core_woods.begin(), flora.core_woods.end(), by_species);
        if (flora.edge_woods.empty()) flora.edge_woods = flora.core_woods;
    }

    struct LowChoices {
        std::array<std::uint8_t, 4> vals{};
        std::uint8_t count = 0u;
        std::uint8_t pick(std::int32_t x, std::int32_t y, std::uint64_t seed) const {
            return count > 0u ? vals[hash2d(x, y, seed) % count] : 0u;
        }
    };
    struct GroundAutotileTable {
        std::uint8_t base_tex = 0u;
        bool base_is_3x3 = false;
        std::uint8_t phase_x = 0u;
        std::uint8_t phase_y = 0u;
        std::array<bool, 256> is_coast_riv_tex{};
        std::array<bool, 256> can_touch_base{};
        std::array<bool, 256> is_3x3_tex{};
        std::array<std::uint8_t, 256> bridge_to_base{};
        std::map<std::uint16_t, LowChoices> mask8_to_low; // (tex<<8)|m8 -> top low bytes
        std::map<std::uint16_t, LowChoices> mask4_to_low; // (tex<<4)|m4 -> top low bytes
        std::map<std::uint16_t, std::uint32_t> pair_counts; // (lo<<8)|hi -> count

        std::uint32_t pair_cnt(std::uint8_t a, std::uint8_t b) const {
            if (a == b) return 1000000u;
            const std::uint16_t k = (a < b) ? static_cast<std::uint16_t>((std::uint16_t{a} << 8) | b)
                                            : static_cast<std::uint16_t>((std::uint16_t{b} << 8) | a);
            const auto it = pair_counts.find(k);
            return it != pair_counts.end() ? it->second : 0u;
        }

        bool valid_pair(std::uint8_t a, std::uint8_t b) const {
            if (a == b) return true;
            if (a == base_tex) return can_touch_base[b];
            if (b == base_tex) return can_touch_base[a];
            return pair_cnt(a, b) >= 24u;
        }

        bool same_or_inner(std::uint8_t nt, std::uint8_t t) const {
            return nt == t || (nt != 0u && bridge_to_base[nt] == t);
        }

        std::uint16_t base_gfx_at(std::int32_t x, std::int32_t y) const {
            const std::uint8_t u = static_cast<std::uint8_t>((x + phase_x) % 3);
            const std::uint8_t v = static_cast<std::uint8_t>((y + phase_y) % 3);
            return formats::insel::GroundCell{base_tex, u, v, 0u}.to_gfx_id();
        }
    } autotile;
    {
        std::array<std::uint32_t, 256> deep_tex_cnt{};
        std::array<std::uint32_t, 256> cr_tex_cnt{};
        std::array<std::uint32_t, 256> base_3x3_hits{};
        std::array<std::uint32_t, 256> base_int_total{};

        // Precompute coast/river masks per source template once for both pair-graph & autotile pass.
        std::vector<std::vector<std::uint8_t>> cr_masks(src_list.size());
        for (std::size_t ti = 0; ti < src_list.size(); ++ti) {
            const LoadedScpTemplate& t = src_list[ti];
            const std::int32_t tw = static_cast<std::int32_t>(t.width);
            const std::int32_t th = static_cast<std::int32_t>(t.height);
            auto& cr_mask = cr_masks[ti];
            cr_mask.assign(std::size_t{t.width} * t.height, 0u);
            for (const auto& fl : t.fluesse) {
                if (fl.anlage < 2701u || fl.anlage > 2707u) continue;
                for (std::int32_t dy = -5; dy <= 7; ++dy) {
                    const std::int32_t ny = static_cast<std::int32_t>(fl.y) + dy;
                    if (ny < 0 || ny >= th) continue;
                    for (std::int32_t dx = -5; dx <= 7; ++dx) {
                        const std::int32_t nx = static_cast<std::int32_t>(fl.x) + dx;
                        if (nx >= 0 && nx < tw) cr_mask[static_cast<std::size_t>(ny) * tw + nx] = 1u;
                    }
                }
            }
            for (std::int32_t y = 0; y < th; ++y) {
                for (std::int32_t x = 0; x < tw; ++x) {
                    if (t.heights[static_cast<std::size_t>(y) * tw + x] >= 48u) continue;
                    for (std::int32_t dy = -4; dy <= 4; ++dy) {
                        const std::int32_t ny = y + dy;
                        if (ny < 0 || ny >= th) continue;
                        for (std::int32_t dx = -4; dx <= 4; ++dx) {
                            const std::int32_t nx = x + dx;
                            if (nx >= 0 && nx < tw) cr_mask[static_cast<std::size_t>(ny) * tw + nx] = 1u;
                        }
                    }
                }
            }
            auto is_flat48_t = [&](std::int32_t x, std::int32_t y) {
                const std::size_t i = static_cast<std::size_t>(y) * tw + x;
                return t.heights[i] == 48u && t.heights[i + 1u] == 48u &&
                       t.heights[i + tw] == 48u && t.heights[i + tw + 1u] == 48u;
            };
            for (std::int32_t y = 1; y + 2 < th; ++y) {
                for (std::int32_t x = 1; x + 2 < tw; ++x) {
                    if (!is_flat48_t(x, y)) continue;
                    const std::size_t i = static_cast<std::size_t>(y) * tw + x;
                    const std::uint16_t g = t.gfx[i];
                    const std::uint8_t tex = static_cast<std::uint8_t>(g >> 8);
                    if (tex == 0u) continue;
                    if (cr_mask[i]) {
                        ++cr_tex_cnt[tex];
                        continue;
                    }
                    ++deep_tex_cnt[tex];
                    const std::uint8_t tn = static_cast<std::uint8_t>(t.gfx[i - tw] >> 8);
                    const std::uint8_t te = static_cast<std::uint8_t>(t.gfx[i + 1u] >> 8);
                    const std::uint8_t ts = static_cast<std::uint8_t>(t.gfx[i + tw] >> 8);
                    const std::uint8_t tw_t = static_cast<std::uint8_t>(t.gfx[i - 1u] >> 8);
                    if (tn == tex && te == tex && ts == tex && tw_t == tex) {
                        ++base_int_total[tex];
                        const auto gc = formats::insel::GroundCell::from_gfx_id(g);
                        if (gc.u <= 2u && gc.v <= 2u && gc.rotation == 0u) {
                            ++base_3x3_hits[tex];
                        }
                    }
                    for (const std::uint8_t nt : {te, ts}) {
                        if (nt != 0u && nt != tex) {
                            const std::uint16_t pk =
                                (tex < nt) ? static_cast<std::uint16_t>((std::uint16_t{tex} << 8) | nt)
                                           : static_cast<std::uint16_t>((std::uint16_t{nt} << 8) | tex);
                            ++autotile.pair_counts[pk];
                        }
                    }
                }
            }
        }
        // Choose base_tex: lobe 0's dominant flat texture if strongly present, else climate mode.
        std::uint32_t best_c = 0u;
        for (std::size_t t = 1u; t < 256u; ++t) {
            if (deep_tex_cnt[t] > best_c) {
                best_c = deep_tex_cnt[t];
                autotile.base_tex = static_cast<std::uint8_t>(t);
            }
        }
        if (lobes.front().src != nullptr && lobes.front().src->dominant_flat48_tex != 0u &&
            deep_tex_cnt[lobes.front().src->dominant_flat48_tex] * 4u >= best_c) {
            autotile.base_tex = lobes.front().src->dominant_flat48_tex;
        }
        // Discover direct-base compatibility and 2-stage bridge textures (e.g. Nord solid scree
        // 64 -> transition scree 66 -> base grass 13) 100% edition-neutrally from real .scp pairs!
        autotile.can_touch_base[autotile.base_tex] = true;
        for (std::size_t t = 1u; t < 256u; ++t) {
            if (t == autotile.base_tex) continue;
            if (autotile.pair_cnt(static_cast<std::uint8_t>(t), autotile.base_tex) >= 60u) {
                autotile.can_touch_base[t] = true;
            }
        }
        for (std::size_t t = 1u; t < 256u; ++t) {
            if (t == autotile.base_tex || autotile.can_touch_base[t] || deep_tex_cnt[t] == 0u) {
                continue;
            }
            std::uint8_t best_b = 0u;
            std::uint32_t best_score = 0u;
            for (std::size_t b = 1u; b < 256u; ++b) {
                if (b == t || b == autotile.base_tex || !autotile.can_touch_base[b]) continue;
                const std::uint32_t sc = std::min(
                    autotile.pair_cnt(static_cast<std::uint8_t>(t), static_cast<std::uint8_t>(b)),
                    autotile.pair_cnt(static_cast<std::uint8_t>(b), autotile.base_tex));
                if (sc > best_score) {
                    best_score = sc;
                    best_b = static_cast<std::uint8_t>(b);
                }
            }
            if (best_score >= 40u) {
                autotile.bridge_to_base[t] = best_b;
            }
        }
        for (std::size_t t = 1u; t < 256u; ++t) {
            if (base_int_total[t] >= 16u && base_3x3_hits[t] * 10u >= base_int_total[t] * 6u) {
                autotile.is_3x3_tex[t] = true;
            }
        }
        if (autotile.base_tex != 0u && autotile.is_3x3_tex[autotile.base_tex]) {
            autotile.base_is_3x3 = true;
            std::array<std::uint32_t, 3> px_cnt{}, py_cnt{};
            const PlacedLobe& lb0 = lobes.front();
            for (std::int32_t ly = 1; ly + 2 < static_cast<std::int32_t>(lb0.sh); ++ly) {
                for (std::int32_t lx = 1; lx + 2 < static_cast<std::int32_t>(lb0.sw); ++lx) {
                    const std::size_t li = static_cast<std::size_t>(ly) * lb0.sw + lx;
                    if (lb0.heights[li] != 48u) continue;
                    const auto gc = formats::insel::GroundCell::from_gfx_id(lb0.gfx[li]);
                    if (gc.texture == autotile.base_tex && gc.u <= 2u && gc.v <= 2u &&
                        gc.rotation == 0u) {
                        const std::int32_t cx = lb0.ox + lx;
                        const std::int32_t cy = lb0.oy + ly;
                        ++px_cnt[static_cast<std::size_t>((gc.u + 3 - (cx % 3)) % 3)];
                        ++py_cnt[static_cast<std::size_t>((gc.v + 3 - (cy % 3)) % 3)];
                    }
                }
            }
            autotile.phase_x = static_cast<std::uint8_t>(
                std::distance(px_cnt.begin(), std::max_element(px_cnt.begin(), px_cnt.end())));
            autotile.phase_y = static_cast<std::uint8_t>(
                std::distance(py_cnt.begin(), std::max_element(py_cnt.begin(), py_cnt.end())));
        }
        for (std::size_t t = 1u; t < 256u; ++t) {
            if (t == autotile.base_tex) continue;
            if (cr_tex_cnt[t] > 0u && cr_tex_cnt[t] * 2u >= deep_tex_cnt[t]) {
                autotile.is_coast_riv_tex[t] = true;
            }
        }
        // Second pass: mine 8-neighbor and 4-neighbor transition histograms using `same_or_inner`
        // so bridge rings (e.g. 66 around 64) orient cleanly outward toward `base_tex` (13)!
        std::map<std::uint16_t, std::map<std::uint8_t, std::uint32_t>> m8_hist;
        std::map<std::uint16_t, std::map<std::uint8_t, std::uint32_t>> m4_hist;
        for (std::size_t ti = 0; ti < src_list.size(); ++ti) {
            const LoadedScpTemplate& t = src_list[ti];
            const std::int32_t tw = static_cast<std::int32_t>(t.width);
            const std::int32_t th = static_cast<std::int32_t>(t.height);
            const auto& cr_mask = cr_masks[ti];
            for (std::int32_t y = 1; y + 2 < th; ++y) {
                for (std::int32_t x = 1; x + 2 < tw; ++x) {
                    const std::size_t i = static_cast<std::size_t>(y) * tw + x;
                    if (cr_mask[i] || t.heights[i] != 48u || t.heights[i + 1u] != 48u ||
                        t.heights[i + tw] != 48u || t.heights[i + tw + 1u] != 48u) {
                        continue;
                    }
                    const std::uint16_t g = t.gfx[i];
                    const std::uint8_t tex = static_cast<std::uint8_t>(g >> 8);
                    if (tex == 0u || tex == autotile.base_tex) continue;
                    auto si = [&](std::size_t ni) {
                        return autotile.same_or_inner(static_cast<std::uint8_t>(t.gfx[ni] >> 8), tex);
                    };
                    const std::uint8_t m4 = static_cast<std::uint8_t>(
                        (si(i - tw) ? 1u : 0u) | (si(i + 1u) ? 2u : 0u) |
                        (si(i + tw) ? 4u : 0u) | (si(i - 1u) ? 8u : 0u));
                    const std::uint8_t m8 = static_cast<std::uint8_t>(
                        m4 | (si(i - tw + 1u) ? 16u : 0u) | (si(i + tw + 1u) ? 32u : 0u) |
                        (si(i + tw - 1u) ? 64u : 0u) | (si(i - tw - 1u) ? 128u : 0u));
                    const std::uint8_t low = static_cast<std::uint8_t>(g & 0xFFu);
                    ++m8_hist[static_cast<std::uint16_t>((std::uint16_t{tex} << 8) | m8)][low];
                    ++m4_hist[static_cast<std::uint16_t>((std::uint16_t{tex} << 4) | m4)][low];
                }
            }
        }
        auto extract_choices = [](const std::map<std::uint8_t, std::uint32_t>& hist) -> LowChoices {
            std::vector<std::pair<std::uint32_t, std::uint8_t>> v;
            v.reserve(hist.size());
            for (const auto& [l, c] : hist) v.emplace_back(c, l);
            std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) {
                return a.first != b.first ? a.first > b.first : a.second < b.second;
            });
            LowChoices ch;
            if (v.empty()) return ch;
            const std::uint32_t thresh = std::max<std::uint32_t>(1u, v.front().first / 2u);
            for (const auto& [c, l] : v) {
                if (c < thresh || ch.count >= 4u) break;
                ch.vals[ch.count++] = l;
            }
            return ch;
        };
        for (const auto& [k, hist] : m8_hist) autotile.mask8_to_low[k] = extract_choices(hist);
        for (const auto& [k, hist] : m4_hist) autotile.mask4_to_low[k] = extract_choices(hist);
    }

    // 5. Merge HEIGHT grid via pointwise max(h_k) + mountain-skirt halo dominance + smooth
    //    low-frequency warped Voronoi tie-break on flat h=48 meadows (ZERO per-pixel dither so
    //    lobe seams never stamp isolated 1x1 diamond sticker tiles!).
    const std::size_t N = std::size_t{W} * H;
    std::vector<std::uint8_t> height(N, 0u);
    std::vector<std::uint8_t> owner(N, 0u);
    std::vector<std::uint8_t> mtn_halo_out(N, 0u);
    const std::uint64_t warp_seed = rng.next();

    for (std::int32_t y = 0; y < static_cast<std::int32_t>(H); ++y) {
        for (std::int32_t x = 0; x < static_cast<std::int32_t>(W); ++x) {
            const std::size_t idx = static_cast<std::size_t>(y) * W + x;
            std::uint8_t best_h = 0u;
            std::uint8_t best_halo = 0u;
            std::uint8_t best_k = 0u;
            std::int64_t best_score = (1LL << 60);
            const std::int32_t wx =
                x + ((smooth_noise_1024(x, y, 40, warp_seed) - 512) * 26) / 512 +
                ((smooth_noise_1024(x, y, 14, warp_seed ^ 0x13579BDFULL) - 512) * 10) / 512;
            const std::int32_t wy =
                y + ((smooth_noise_1024(x, y, 40, warp_seed ^ 0xA5A55A5AULL) - 512) * 26) / 512 +
                ((smooth_noise_1024(x, y, 14, warp_seed ^ 0x2468ACE0ULL) - 512) * 10) / 512;
            for (std::size_t k = 0; k < lobes.size(); ++k) {
                const std::uint8_t hk = lobes[k].h_at(x, y);
                if (hk == 0u && best_h > 0u) continue;
                const std::uint8_t halok = lobes[k].halo_at(x, y);
                const std::int64_t dx = static_cast<std::int64_t>(wx) - lobes[k].cx;
                const std::int64_t dy = static_cast<std::int64_t>(wy) - lobes[k].cy;
                const std::int64_t score = dx * dx + dy * dy;
                bool better = false;
                if (hk > best_h) {
                    better = true;
                } else if (hk == best_h) {
                    if (halok > best_halo) {
                        better = true;
                    } else if (halok == best_halo && score < best_score) {
                        better = true;
                    }
                }
                if (better) {
                    best_h = hk;
                    best_halo = halok;
                    best_k = static_cast<std::uint8_t>(k);
                    best_score = score;
                }
            }
            height[idx] = best_h;
            owner[idx] = best_k;
            mtn_halo_out[idx] = best_halo;
        }
    }
    // Two-pass majority filter on flat h==48 non-mountain-skirt owner[idx] so lobe boundaries are
    // silky-smooth curves with zero 1-tile spikes or isolated owner dots!
    for (int pass = 0; pass < 2; ++pass) {
        std::vector<std::uint8_t> next_owner = owner;
        for (std::int32_t y = 1; y + 1 < static_cast<std::int32_t>(H); ++y) {
            for (std::int32_t x = 1; x + 1 < static_cast<std::int32_t>(W); ++x) {
                const std::size_t idx = static_cast<std::size_t>(y) * W + x;
                if (height[idx] != 48u || mtn_halo_out[idx] != 0u) continue;
                const std::uint8_t cur = owner[idx];
                std::uint8_t same = 0u;
                std::array<std::uint8_t, 4> nbrs = {owner[idx - 1u], owner[idx + 1u],
                                                    owner[idx - W], owner[idx + W]};
                for (const std::uint8_t nk : nbrs) {
                    if (nk == cur) ++same;
                }
                if (same <= 1u) {
                    // Adopt majority cardinal neighbor that also has h == 48 here.
                    for (const std::uint8_t cand : nbrs) {
                        if (cand == cur || lobes[cand].h_at(x, y) != 48u) continue;
                        int cnt = 0;
                        for (const std::uint8_t nk : nbrs) {
                            if (nk == cand) ++cnt;
                        }
                        if (cnt >= 2) {
                            next_owner[idx] = cand;
                            break;
                        }
                    }
                }
            }
        }
        owner = std::move(next_owner);
    }

    // 6A. Morphological opening + Border BFS for true outer ocean (`ocean_core` & `is_outer_sea`).
    //     Erode H<32 by 3 tiles (requiring wide >=7-tile open sea channels) before border BFS, then
    //     dilate back 4 tiles into H<32. Do NOT lift inland low terrain yet so intact rivers are
    //     validated verbatim first in Step 7!
    std::vector<std::uint8_t> sea_core(N, 0u);
    std::vector<std::uint8_t> ocean_core(N, 0u);
    std::vector<std::uint8_t> is_outer_sea(N, 0u);
    std::vector<std::uint8_t> filled_valley(N, 0u);
    {
        for (std::size_t i = 0; i < N; ++i) {
            if (height[i] < 32u) sea_core[i] = 1u;
        }
        for (int erode = 0; erode < 2; ++erode) {
            std::vector<std::uint8_t> next_core = sea_core;
            for (std::int32_t y = 1; y + 1 < static_cast<std::int32_t>(H); ++y) {
                for (std::int32_t x = 1; x + 1 < static_cast<std::int32_t>(W); ++x) {
                    const std::size_t idx = static_cast<std::size_t>(y) * W + x;
                    if (!sea_core[idx]) continue;
                    if (!sea_core[idx - 1u] || !sea_core[idx + 1u] || !sea_core[idx - W] ||
                        !sea_core[idx + W] || !sea_core[idx - W - 1u] || !sea_core[idx - W + 1u] ||
                        !sea_core[idx + W - 1u] || !sea_core[idx + W + 1u]) {
                        next_core[idx] = 0u;
                    }
                }
            }
            sea_core = std::move(next_core);
        }

        std::queue<std::uint32_t> q;
        for (std::uint32_t x = 0; x < W; ++x) {
            const std::uint32_t top = x;
            const std::uint32_t bot = static_cast<std::uint32_t>(H - 1u) * W + x;
            if (sea_core[top] && !ocean_core[top]) {
                ocean_core[top] = 1u;
                q.push(top);
            }
            if (sea_core[bot] && !ocean_core[bot]) {
                ocean_core[bot] = 1u;
                q.push(bot);
            }
        }
        for (std::uint32_t y = 0; y < H; ++y) {
            const std::uint32_t lft = y * W;
            const std::uint32_t rgt = y * W + (W - 1u);
            if (sea_core[lft] && !ocean_core[lft]) {
                ocean_core[lft] = 1u;
                q.push(lft);
            }
            if (sea_core[rgt] && !ocean_core[rgt]) {
                ocean_core[rgt] = 1u;
                q.push(rgt);
            }
        }
        static constexpr std::int32_t kDx[4] = {1, -1, 0, 0};
        static constexpr std::int32_t kDy[4] = {0, 0, 1, -1};
        while (!q.empty()) {
            const std::uint32_t cur = q.front();
            q.pop();
            const std::int32_t cx = static_cast<std::int32_t>(cur % W);
            const std::int32_t cy = static_cast<std::int32_t>(cur / W);
            for (int d = 0; d < 4; ++d) {
                const std::int32_t nx = cx + kDx[d];
                const std::int32_t ny = cy + kDy[d];
                if (nx < 0 || ny < 0 || nx >= static_cast<std::int32_t>(W) ||
                    ny >= static_cast<std::int32_t>(H)) {
                    continue;
                }
                const std::uint32_t ni = static_cast<std::uint32_t>(ny) * W + nx;
                if (!ocean_core[ni] && sea_core[ni]) {
                    ocean_core[ni] = 1u;
                    q.push(ni);
                }
            }
        }
        is_outer_sea = ocean_core;
        // Dilate open ocean core back out 4 tiles into genuine outer coastal shallows (H < 32).
        for (int dil = 0; dil < 4; ++dil) {
            std::vector<std::uint8_t> next_sea = is_outer_sea;
            for (std::int32_t y = 1; y + 1 < static_cast<std::int32_t>(H); ++y) {
                for (std::int32_t x = 1; x + 1 < static_cast<std::int32_t>(W); ++x) {
                    const std::size_t idx = static_cast<std::size_t>(y) * W + x;
                    if (is_outer_sea[idx] || height[idx] >= 32u) continue;
                    if (is_outer_sea[idx - 1u] || is_outer_sea[idx + 1u] ||
                        is_outer_sea[idx - W] || is_outer_sea[idx + W] ||
                        is_outer_sea[idx - W - 1u] || is_outer_sea[idx - W + 1u] ||
                        is_outer_sea[idx + W - 1u] || is_outer_sea[idx + W + 1u]) {
                        next_sea[idx] = 1u;
                    }
                }
            }
            is_outer_sea = std::move(next_sea);
        }
    }

    // 7. All-or-nothing integrity validation per FLUESSE river component BEFORE inland valley fill!
    //    Keep a river component ONLY when every piece's height footprint is untouched by other
    //    lobes' land (h >= 32) AND it opens directly into wide outer sea. Protect kept rivers from
    //    Step 6B's inland trough fill; any dropped river or non-river inland double-beach valley is
    //    lifted completely to h = 48 meadow in Step 6B!
    auto merged_tile_sig = [&](std::int32_t x, std::int32_t y) -> std::uint32_t {
        auto hv = [&](std::int32_t vx, std::int32_t vy) -> std::uint8_t {
            const std::int32_t cx = std::clamp(vx, 0, static_cast<std::int32_t>(W) - 1);
            const std::int32_t cy = std::clamp(vy, 0, static_cast<std::int32_t>(H) - 1);
            return height[static_cast<std::size_t>(cy) * W + cx];
        };
        return pack_corners(hv(x, y), hv(x + 1, y), hv(x, y + 1), hv(x + 1, y + 1));
    };

    auto count_outer_sea = [&](std::int32_t x, std::int32_t y, std::int32_t rad) -> std::uint32_t {
        std::uint32_t cnt = 0u;
        for (std::int32_t dy = -rad; dy <= rad; ++dy) {
            const std::int32_t ny = y + dy;
            if (ny < 0 || ny >= static_cast<std::int32_t>(H)) continue;
            for (std::int32_t dx = -rad; dx <= rad; ++dx) {
                const std::int32_t nx = x + dx;
                if (nx < 0 || nx >= static_cast<std::int32_t>(W)) continue;
                if (is_outer_sea[static_cast<std::size_t>(ny) * W + nx]) {
                    ++cnt;
                }
            }
        }
        return cnt;
    };

    auto near_outer_sea = [&](std::int32_t x, std::int32_t y, std::int32_t rad) -> bool {
        return count_outer_sea(x, y, rad) > 0u;
    };

    // owner_occ: 0 = empty, 1..250 = lobe index + 1 (allows authentic same-lobe stacked mountain
    // rocks/cliffs!), 255 = FLUESSE river or surf (strictly exclusive).
    std::vector<PlacedItem> kept_fluesse;
    std::vector<std::uint8_t> owner_occ(N, 0u);
    std::vector<std::uint8_t> kept_river_protect(N, 0u);
    std::vector<std::uint8_t> dropped_river_zone(N, 0u);

    for (std::size_t k = 0; k < lobes.size(); ++k) {
        const PlacedLobe& lb = lobes[k];
        if (lb.river_items.empty()) continue;
        const std::size_t rn = lb.river_items.size();
        // Union-find connected components of river pieces within Chebyshev distance <= 10 tiles
        // so wide estuaries/waterfalls never split one river into half-kept / half-dropped pieces.
        std::vector<std::size_t> parent(rn);
        for (std::size_t i = 0; i < rn; ++i) parent[i] = i;
        auto find_p = [&](std::size_t a) {
            while (parent[a] != a) {
                parent[a] = parent[parent[a]];
                a = parent[a];
            }
            return a;
        };
        for (std::size_t i = 0; i < rn; ++i) {
            for (std::size_t j = i + 1u; j < rn; ++j) {
                const std::int32_t dx = std::abs(static_cast<std::int32_t>(lb.river_items[i].x) -
                                                 static_cast<std::int32_t>(lb.river_items[j].x));
                const std::int32_t dy = std::abs(static_cast<std::int32_t>(lb.river_items[i].y) -
                                                 static_cast<std::int32_t>(lb.river_items[j].y));
                if (dx <= 10 && dy <= 10) {
                    const std::size_t ra = find_p(i);
                    const std::size_t rb = find_p(j);
                    if (ra != rb) parent[rb] = ra;
                }
            }
        }
        std::map<std::size_t, std::vector<std::size_t>> comps;
        for (std::size_t i = 0; i < rn; ++i) {
            comps[find_p(i)].push_back(i);
        }
        for (const auto& [root, idxs] : comps) {
            bool all_intact = true;
            bool opens_to_sea = false;
            for (const std::size_t ri : idxs) {
                const PlacedItem& it = lb.river_items[ri];
                const auto [fw, fh] = object_footprint(types, it.anlage, it.rotation);
                if (it.x + fw + 2u >= W || it.y + fh + 2u >= H || it.x <= 1u || it.y <= 1u) {
                    all_intact = false;
                    break;
                }
                for (std::uint16_t dy = 0u; dy < fh && all_intact; ++dy) {
                    for (std::uint16_t dx = 0u; dx < fw; ++dx) {
                        const std::int32_t tx = static_cast<std::int32_t>(it.x + dx);
                        const std::int32_t ty = static_cast<std::int32_t>(it.y + dy);
                        const std::size_t ti = static_cast<std::size_t>(ty) * W + tx;
                        if (owner_occ[ti] != 0u || merged_tile_sig(tx, ty) != lb.tile_corners_sig(tx, ty)) {
                            all_intact = false;
                            break;
                        }
                    }
                }
                if (!all_intact) break;
                // Require a 3-tile dry-land clearance buffer where NO OTHER lobe contributes dry
                // land/beach (h >= 32) around every piece of the river/waterfall.
                for (std::int32_t dy = -3; dy <= static_cast<std::int32_t>(fh) + 2 && all_intact; ++dy) {
                    const std::int32_t ny = static_cast<std::int32_t>(it.y) + dy;
                    if (ny < 0 || ny >= static_cast<std::int32_t>(H)) continue;
                    for (std::int32_t dx = -3; dx <= static_cast<std::int32_t>(fw) + 2 && all_intact; ++dx) {
                        const std::int32_t nx = static_cast<std::int32_t>(it.x) + dx;
                        if (nx < 0 || nx >= static_cast<std::int32_t>(W)) continue;
                        for (std::size_t j = 0; j < lobes.size(); ++j) {
                            if (j == k) continue;
                            if (lobes[j].h_at(nx, ny) >= 32u) {
                                all_intact = false;
                                break;
                            }
                        }
                    }
                }
                if (!all_intact) break;
                if (it.anlage == 2703u || it.anlage == 2704u || (it.state >> 8) <= 32u) {
                    if (near_outer_sea(it.x, it.y, 4) && count_outer_sea(it.x, it.y, 6) >= 12u) {
                        opens_to_sea = true;
                    }
                }
            }
            if (all_intact && opens_to_sea) {
                for (const std::size_t ri : idxs) {
                    const PlacedItem& it = lb.river_items[ri];
                    const auto [fw, fh] = object_footprint(types, it.anlage, it.rotation);
                    kept_fluesse.push_back(it);
                    for (std::uint16_t dy = 0u; dy < fh; ++dy) {
                        for (std::uint16_t dx = 0u; dx < fw; ++dx) {
                            owner_occ[static_cast<std::size_t>(it.y + dy) * W + (it.x + dx)] = 255u;
                        }
                    }
                    // Protect the entire kept river & its banks from Step 6B valley fill!
                    for (std::int32_t dy = -5; dy <= static_cast<std::int32_t>(fh) + 5; ++dy) {
                        const std::int32_t ny = static_cast<std::int32_t>(it.y) + dy;
                        if (ny < 0 || ny >= static_cast<std::int32_t>(H)) continue;
                        for (std::int32_t dx = -5; dx <= static_cast<std::int32_t>(fw) + 5; ++dx) {
                            const std::int32_t nx = static_cast<std::int32_t>(it.x) + dx;
                            if (nx < 0 || nx >= static_cast<std::int32_t>(W)) continue;
                            kept_river_protect[static_cast<std::size_t>(ny) * W + nx] = 1u;
                        }
                    }
                }
            } else {
                // Dropped colliding/inward river: mark ONLY the actual riverbed (h < 48) and
                // genuine riverbank mud/shore textures (is_coast_riv_tex on h == 48) within +-3
                // tiles — NEVER mark mountain slopes/peaks (h > 48) or healthy surrounding forest
                // so 3D mountain spires and foothill woods remain 100% intact!
                for (const std::size_t ri : idxs) {
                    const PlacedItem& it = lb.river_items[ri];
                    const auto [fw, fh] = object_footprint(types, it.anlage, it.rotation);
                    for (std::int32_t dy = -3; dy <= static_cast<std::int32_t>(fh) + 3; ++dy) {
                        const std::int32_t ny = static_cast<std::int32_t>(it.y) + dy;
                        if (ny < 1 || ny + 1 >= static_cast<std::int32_t>(H)) continue;
                        for (std::int32_t dx = -3; dx <= static_cast<std::int32_t>(fw) + 3; ++dx) {
                            const std::int32_t nx = static_cast<std::int32_t>(it.x) + dx;
                            if (nx < 1 || nx + 1 >= static_cast<std::int32_t>(W)) continue;
                            const std::size_t ni = static_cast<std::size_t>(ny) * W + nx;
                            if (kept_river_protect[ni] || height[ni] > 48u) continue;
                            const bool in_foot =
                                (dx >= -1 && dx <= static_cast<std::int32_t>(fw) &&
                                 dy >= -1 && dy <= static_cast<std::int32_t>(fh));
                            if (height[ni] < 48u || in_foot) {
                                dropped_river_zone[ni] = 1u;
                            } else if (owner[ni] < lobes.size()) {
                                const std::uint8_t stex =
                                    static_cast<std::uint8_t>(lobes[owner[ni]].gfx_at(nx, ny) >> 8);
                                if (autotile.is_coast_riv_tex[stex]) {
                                    dropped_river_zone[ni] = 1u;
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // 6B. Bounded outer-beach distance BFS (dist <= 4 from `is_outer_sea`) + protected kept rivers!
    //     Every genuine outer ocean beach slopes 0 -> 16 -> 32 -> 48 within <= 4 tiles of
    //     `is_outer_sea`. Bounding `reaches_ocean` to dist <= 4 (except inside `kept_river_protect`)
    //     eliminates BOTH winding inland double-beach brown trenches between overlapping lobes AND
    //     dropped river canyons AND detached inland puddles in one unified pass!
    {
        std::vector<std::uint8_t> beach_dist(N, 255u);
        std::queue<std::uint32_t> q;
        for (std::uint32_t i = 0; i < N; ++i) {
            if (is_outer_sea[i]) {
                beach_dist[i] = 0u;
                q.push(i);
            }
        }
        static constexpr std::int32_t kDx[4] = {1, -1, 0, 0};
        static constexpr std::int32_t kDy[4] = {0, 0, 1, -1};
        while (!q.empty()) {
            const std::uint32_t cur = q.front();
            q.pop();
            const std::uint8_t dcur = beach_dist[cur];
            const std::int32_t cx = static_cast<std::int32_t>(cur % W);
            const std::int32_t cy = static_cast<std::int32_t>(cur / W);
            for (int d = 0; d < 4; ++d) {
                const std::int32_t nx = cx + kDx[d];
                const std::int32_t ny = cy + kDy[d];
                if (nx < 0 || ny < 0 || nx >= static_cast<std::int32_t>(W) ||
                    ny >= static_cast<std::int32_t>(H)) {
                    continue;
                }
                const std::uint32_t ni = static_cast<std::uint32_t>(ny) * W + nx;
                if (beach_dist[ni] != 255u || height[ni] >= 48u) {
                    continue;
                }
                if (kept_river_protect[ni]) {
                    beach_dist[ni] = 0u;
                    q.push(ni);
                } else if (dcur < 4u && height[ni] >= 24u && !dropped_river_zone[ni]) {
                    beach_dist[ni] = static_cast<std::uint8_t>(dcur + 1u);
                    q.push(ni);
                }
            }
        }
        for (std::size_t i = 0; i < N; ++i) {
            if (height[i] < 48u && beach_dist[i] == 255u && !kept_river_protect[i]) {
                height[i] = 48u;
                filled_valley[i] = 1u;
                is_outer_sea[i] = 0u;
            }
        }
        // Coastal cliff guard: a filled inland trough must NEVER form a razor-straight vertical
        // 48->0 drop directly against open ocean (`is_outer_sea`). Enforce a smooth 0->16->32->48
        // shore ramp along any boundary where `filled_valley` meets `is_outer_sea`!
        {
            std::vector<std::uint8_t> sea_ramp(N, 255u);
            std::queue<std::uint32_t> rq;
            for (std::uint32_t i = 0; i < N; ++i) {
                if (is_outer_sea[i] && height[i] <= 16u) {
                    sea_ramp[i] = 0u;
                    rq.push(i);
                }
            }
            while (!rq.empty()) {
                const std::uint32_t cur = rq.front();
                rq.pop();
                const std::uint8_t dc = sea_ramp[cur];
                if (dc >= 2u) continue;
                const std::int32_t cx = static_cast<std::int32_t>(cur % W);
                const std::int32_t cy = static_cast<std::int32_t>(cur / W);
                for (int dy = -1; dy <= 1; ++dy) {
                    const std::int32_t ny = cy + dy;
                    if (ny < 0 || ny >= static_cast<std::int32_t>(H)) continue;
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dy == 0) continue;
                        const std::int32_t nx = cx + dx;
                        if (nx < 0 || nx >= static_cast<std::int32_t>(W)) continue;
                        const std::uint32_t ni = static_cast<std::uint32_t>(ny) * W + nx;
                        if (sea_ramp[ni] != 255u || !filled_valley[ni]) continue;
                        sea_ramp[ni] = static_cast<std::uint8_t>(dc + 1u);
                        rq.push(ni);
                    }
                }
            }
            for (std::size_t i = 0; i < N; ++i) {
                if (!filled_valley[i]) continue;
                if (sea_ramp[i] == 1u) {
                    height[i] = 16u;
                    is_outer_sea[i] = 1u;
                    filled_valley[i] = 0u;
                } else if (sea_ramp[i] == 2u) {
                    height[i] = 32u;
                    filled_valley[i] = 0u;
                }
            }
        }
        // Expand meadow repaint ONLY 1 tile around filled valleys plus up to 6 tiles strictly on
        // leftover coastal/riverbank dirt/beach textures (`is_coast_riv_tex`) — erasing stranded
        // inland pebble/surf beaches behind healed coves without stripping healthy woods!
        for (std::int32_t y = 1; y + 1 < static_cast<std::int32_t>(H); ++y) {
            for (std::int32_t x = 1; x + 1 < static_cast<std::int32_t>(W); ++x) {
                const std::size_t idx = static_cast<std::size_t>(y) * W + x;
                if (!filled_valley[idx]) continue;
                for (std::int32_t dy = -6; dy <= 6; ++dy) {
                    const std::int32_t ny = y + dy;
                    if (ny < 1 || ny + 1 >= static_cast<std::int32_t>(H)) continue;
                    for (std::int32_t dx = -6; dx <= 6; ++dx) {
                        const std::int32_t nx = x + dx;
                        if (nx < 1 || nx + 1 >= static_cast<std::int32_t>(W)) continue;
                        const std::size_t ni = static_cast<std::size_t>(ny) * W + nx;
                        if (height[ni] != 48u || kept_river_protect[ni] || is_outer_sea[ni]) {
                            continue;
                        }
                        const int cheb = std::max(std::abs(dx), std::abs(dy));
                        if (cheb <= 1) {
                            dropped_river_zone[ni] = 1u;
                        } else if (owner[ni] < lobes.size()) {
                            const std::uint8_t stex =
                                static_cast<std::uint8_t>(lobes[owner[ni]].gfx_at(nx, ny) >> 8);
                            if (autotile.is_coast_riv_tex[stex]) {
                                dropped_river_zone[ni] = 1u;
                            }
                        }
                    }
                }
            }
        }
    }

    // 8. Smooth any isolated 1-tile diagonal checkerboard coastal pinch where two lobe coasts crossed.
    for (std::int32_t y = 1; y + 2 < static_cast<std::int32_t>(H); ++y) {
        for (std::int32_t x = 1; x + 2 < static_cast<std::int32_t>(W); ++x) {
            const std::size_t i00 = static_cast<std::size_t>(y) * W + x;
            const std::size_t i10 = i00 + 1u;
            const std::size_t i01 = i00 + W;
            const std::size_t i11 = i01 + 1u;
            const std::uint8_t c0 = height[i00], c1 = height[i10], c2 = height[i01], c3 = height[i11];
            const bool diag_a = (c0 >= 48u && c3 >= 48u && c1 < 48u && c2 < 48u);
            const bool diag_b = (c1 >= 48u && c2 >= 48u && c0 < 48u && c3 < 48u);
            if (diag_a && c1 >= 24u && c2 >= 24u && owner_occ[i00] == 0u) {
                height[i10] = 48u;
                height[i01] = 48u;
                filled_valley[i10] = 1u;
                filled_valley[i01] = 1u;
            } else if (diag_b && c0 >= 24u && c3 >= 24u && owner_occ[i00] == 0u) {
                height[i00] = 48u;
                height[i11] = 48u;
                filled_valley[i00] = 1u;
                filled_valley[i11] = 1u;
            }
        }
    }

    // 9. Keep authentic outer coastal surf (2708) strictly along intact outer shorelines,
    //    excluding kept river mouths so no wave barrier ever cuts across a river opening!
    for (std::size_t k = 0; k < lobes.size(); ++k) {
        const PlacedLobe& lb = lobes[k];
        for (const PlacedItem& it : lb.surf_items) {
            const auto [fw, fh] = object_footprint(types, it.anlage, it.rotation);
            if (it.x + fw + 1u >= W || it.y + fh + 1u >= H || it.x == 0u || it.y == 0u) continue;
            bool ok = true;
            for (std::uint16_t dy = 0u; dy < fh && ok; ++dy) {
                for (std::uint16_t dx = 0u; dx < fw; ++dx) {
                    const std::int32_t tx = static_cast<std::int32_t>(it.x + dx);
                    const std::int32_t ty = static_cast<std::int32_t>(it.y + dy);
                    const std::size_t ti = static_cast<std::size_t>(ty) * W + tx;
                    if (owner_occ[ti] != 0u || kept_river_protect[ti] != 0u ||
                        merged_tile_sig(tx, ty) != lb.tile_corners_sig(tx, ty)) {
                        ok = false;
                        break;
                    }
                }
            }
            if (ok && near_outer_sea(it.x, it.y, 4)) {
                kept_fluesse.push_back(it);
                for (std::uint16_t dy = 0u; dy < fh; ++dy) {
                    for (std::uint16_t dx = 0u; dx < fw; ++dx) {
                        owner_occ[static_cast<std::size_t>(it.y + dy) * W + (it.x + dx)] = 255u;
                    }
                }
            }
        }
    }

    // 10. Assign 100% authentic GFXID & FRUCHTBAR!
    //     ~99.5% of tiles copy verbatim from their owning source lobe (identical 4-corner match);
    //     ~0.5% crossing-seam tiles resolve via the climate's exact real-.scp 4-corner GFXID table!
    std::vector<std::uint16_t> gfx(N, 0u);
    std::vector<std::uint8_t> fertility(N, 0u);
    const std::uint64_t fill_seed = rng.next();

    auto lookup_nearest_corner_gfx = [&](std::uint32_t sig) -> std::uint16_t {
        if (auto it = corner_to_gfx.find(sig); it != corner_to_gfx.end()) {
            return it->second;
        }
        const int a0 = static_cast<int>(sig & 0xFFu);
        const int a1 = static_cast<int>((sig >> 8) & 0xFFu);
        const int a2 = static_cast<int>((sig >> 16) & 0xFFu);
        const int a3 = static_cast<int>((sig >> 24) & 0xFFu);
        const bool a_has_mtn = (a0 > 48 || a1 > 48 || a2 > 48 || a3 > 48);
        const bool a_has_coast = (a0 < 48 || a1 < 48 || a2 < 48 || a3 < 48);
        std::uint16_t best_g = flat48_interior_gfx.front();
        int best_d = 1 << 20;
        for (const auto& [csig, cg] : corner_table_list) {
            const int b0 = static_cast<int>(csig & 0xFFu);
            const int b1 = static_cast<int>((csig >> 8) & 0xFFu);
            const int b2 = static_cast<int>((csig >> 16) & 0xFFu);
            const int b3 = static_cast<int>((csig >> 24) & 0xFFu);
            const bool b_has_mtn = (b0 > 48 || b1 > 48 || b2 > 48 || b3 > 48);
            const bool b_has_coast = (b0 < 48 || b1 < 48 || b2 < 48 || b3 < 48);
            // Strictly never stamp a mountain cliff texture onto coast/flat ground or vice versa!
            if (a_has_mtn != b_has_mtn || a_has_coast != b_has_coast) continue;
            const int d = std::abs(a0 - b0) + std::abs(a1 - b1) + std::abs(a2 - b2) +
                          std::abs(a3 - b3);
            if (d < best_d) {
                best_d = d;
                best_g = cg;
                if (d == 0) break;
            }
        }
        corner_to_gfx[sig] = best_g;
        return best_g;
    };

    std::vector<std::uint8_t> needs_meadow_fill(N, 0u);
    for (std::int32_t y = 0; y + 1 < static_cast<std::int32_t>(H); ++y) {
        for (std::int32_t x = 0; x + 1 < static_cast<std::int32_t>(W); ++x) {
            const std::size_t idx = static_cast<std::size_t>(y) * W + x;
            const std::uint32_t sig = merged_tile_sig(x, y);
            if (sig == 0u) {
                gfx[idx] = 0u;
                fertility[idx] = 0u;
                continue;
            }
            const bool valley_tile =
                (filled_valley[idx] || filled_valley[idx + 1u] || filled_valley[idx + W] ||
                 filled_valley[idx + W + 1u]);
            const bool dropped_riv_tile =
                (dropped_river_zone[idx] || dropped_river_zone[idx + 1u] ||
                 dropped_river_zone[idx + W] || dropped_river_zone[idx + W + 1u]);
            if ((valley_tile || dropped_riv_tile) && sig == kFlat48Sig) {
                needs_meadow_fill[idx] = 1u;
                fertility[idx] = 10u;
                continue;
            }
            // Erase brown hillside/waterfall riverbank textures inside any dropped river corridor
            // using clean non-river 4-corner slope lookups from Step 4!
            if (dropped_riv_tile) {
                gfx[idx] = lookup_nearest_corner_gfx(sig);
                const std::uint8_t hmin = std::min({static_cast<std::uint8_t>(sig & 0xFFu),
                                                    static_cast<std::uint8_t>((sig >> 8) & 0xFFu),
                                                    static_cast<std::uint8_t>((sig >> 16) & 0xFFu),
                                                    static_cast<std::uint8_t>((sig >> 24) & 0xFFu)});
                fertility[idx] = (hmin >= 48u) ? 10u : ((hmin >= 32u) ? 6u : 0u);
                continue;
            }

            // Primary path (~99.6% of tiles): check any of this tile's 4 corner owners first so
            // mountain slopes & base skirts always draw from the exact lobe owning the slope!
            const std::array<std::size_t, 4> cand_k = {
                owner[idx], owner[idx + 1u], owner[idx + W], owner[idx + W + 1u]};
            bool matched = false;
            for (const std::size_t ck : cand_k) {
                if (ck < lobes.size() && lobes[ck].tile_corners_sig(x, y) == sig) {
                    const std::uint16_t g = lobes[ck].gfx_at(x, y);
                    if (g != 0u) {
                        gfx[idx] = g;
                        fertility[idx] = lobes[ck].fert_at(x, y);
                        matched = true;
                        break;
                    }
                }
            }
            if (matched) continue;
            // Secondary path: any other overlapping lobe has exact matching 4-corner heights!
            for (std::size_t k = 0; k < lobes.size(); ++k) {
                if (lobes[k].tile_corners_sig(x, y) == sig) {
                    const std::uint16_t g = lobes[k].gfx_at(x, y);
                    if (g != 0u) {
                        gfx[idx] = g;
                        fertility[idx] = lobes[k].fert_at(x, y);
                        matched = true;
                        break;
                    }
                }
            }
            if (matched) continue;

            // Crossing seam tile (~0.3% of tiles): exact real-.scp 4-corner texture lookup!
            if (sig == kFlat48Sig) {
                needs_meadow_fill[idx] = 1u;
                fertility[idx] = 10u;
            } else {
                gfx[idx] = lookup_nearest_corner_gfx(sig);
                const std::uint8_t hmin = std::min({static_cast<std::uint8_t>(sig & 0xFFu),
                                                    static_cast<std::uint8_t>((sig >> 8) & 0xFFu),
                                                    static_cast<std::uint8_t>((sig >> 16) & 0xFFu),
                                                    static_cast<std::uint8_t>((sig >> 24) & 0xFFu)});
                fertility[idx] = (hmin >= 48u) ? 10u : ((hmin >= 32u) ? 6u : 0u);
            }
        }
    }

    // 10A. Locally-matched organic ground fill for filled valleys & healed river corridors:
    //      Propagate the nearest unmodified healthy non-river flat h=48 texture class (e.g. lush
    //      dark forest floor or natural meadow) via multi-source BFS so healed rivers/valleys
    //      blend organically into their surrounding turf instead of painting a uniform neon-lime
    //      mowed-lawn moat or runway!
    {
        std::vector<std::uint8_t> prop_tex(N, 0u);
        std::vector<std::uint8_t> prop_dist(N, 255u);
        std::queue<std::uint32_t> fq;
        for (std::int32_t y = 1; y + 2 < static_cast<std::int32_t>(H); ++y) {
            for (std::int32_t x = 1; x + 2 < static_cast<std::int32_t>(W); ++x) {
                const std::size_t idx = static_cast<std::size_t>(y) * W + x;
                if (needs_meadow_fill[idx] || merged_tile_sig(x, y) != kFlat48Sig ||
                    kept_river_protect[idx]) {
                    continue;
                }
                const std::uint8_t tex = static_cast<std::uint8_t>(gfx[idx] >> 8);
                if (tex == 0u || autotile.is_coast_riv_tex[tex] ||
                    (tex != autotile.base_tex && !autotile.can_touch_base[tex])) {
                    continue;
                }
                // Only seed non-base turf from coherent patches (not isolated 1-tile speckles).
                if (tex != autotile.base_tex) {
                    const int same_n =
                        (static_cast<std::uint8_t>(gfx[idx - 1u] >> 8) == tex) +
                        (static_cast<std::uint8_t>(gfx[idx + 1u] >> 8) == tex) +
                        (static_cast<std::uint8_t>(gfx[idx - W] >> 8) == tex) +
                        (static_cast<std::uint8_t>(gfx[idx + W] >> 8) == tex);
                    if (same_n < 2) continue;
                }
                if (needs_meadow_fill[idx - 1u] || needs_meadow_fill[idx + 1u] ||
                    needs_meadow_fill[idx - W] || needs_meadow_fill[idx + W]) {
                    prop_tex[idx] = tex;
                    prop_dist[idx] = 0u;
                    fq.push(static_cast<std::uint32_t>(idx));
                }
            }
        }
        static constexpr std::int32_t kDx[4] = {1, -1, 0, 0};
        static constexpr std::int32_t kDy[4] = {0, 0, 1, -1};
        while (!fq.empty()) {
            const std::uint32_t cur = fq.front();
            fq.pop();
            const std::uint8_t dc = prop_dist[cur];
            if (dc >= 12u) continue;
            const std::int32_t cx = static_cast<std::int32_t>(cur % W);
            const std::int32_t cy = static_cast<std::int32_t>(cur / W);
            for (int d = 0; d < 4; ++d) {
                const std::int32_t nx = cx + kDx[d];
                const std::int32_t ny = cy + kDy[d];
                if (nx < 1 || ny < 1 || nx + 2 >= static_cast<std::int32_t>(W) ||
                    ny + 2 >= static_cast<std::int32_t>(H)) {
                    continue;
                }
                const std::uint32_t ni = static_cast<std::uint32_t>(ny) * W + nx;
                if (!needs_meadow_fill[ni] || prop_dist[ni] != 255u) continue;
                prop_tex[ni] = prop_tex[cur];
                prop_dist[ni] = static_cast<std::uint8_t>(dc + 1u);
                fq.push(ni);
            }
        }
        std::vector<std::uint16_t> base_only_gfx;
        if (autotile.base_tex != 0u) {
            for (const std::uint16_t g : flat48_interior_gfx) {
                if ((g >> 8) == autotile.base_tex) base_only_gfx.push_back(g);
            }
        }
        const auto& fallback_gfx = base_only_gfx.empty() ? flat48_interior_gfx : base_only_gfx;
        const std::uint64_t turf_seed = fill_seed ^ 0x705F1234ULL;
        for (std::int32_t y = 0; y + 1 < static_cast<std::int32_t>(H); ++y) {
            for (std::int32_t x = 0; x + 1 < static_cast<std::int32_t>(W); ++x) {
                const std::size_t idx = static_cast<std::size_t>(y) * W + x;
                if (!needs_meadow_fill[idx]) continue;
                const std::uint8_t ptex = prop_tex[idx];
                const std::uint8_t pdist = prop_dist[idx];
                const std::int32_t n_fade = smooth_noise_1024(x, y, 18, turf_seed);
                // Keep surrounding non-base lush turf smoothly across narrow healed corridors
                // (dist <= 6 + organic noise warp), then transition cleanly to base meadow.
                const bool use_prop =
                    (ptex != 0u && ptex != autotile.base_tex &&
                     static_cast<int>(pdist) * 120 < 480 + (n_fade * 5) / 10);
                if (use_prop) {
                    if (autotile.is_3x3_tex[ptex]) {
                        const std::uint8_t u =
                            static_cast<std::uint8_t>((x + autotile.phase_x) % 3);
                        const std::uint8_t v =
                            static_cast<std::uint8_t>((y + autotile.phase_y) % 3);
                        gfx[idx] = formats::insel::GroundCell{ptex, u, v, 0u}.to_gfx_id();
                        continue;
                    }
                    const std::uint16_t kfull =
                        static_cast<std::uint16_t>((std::uint16_t{ptex} << 8) | 0xFFu);
                    if (const auto it = autotile.mask8_to_low.find(kfull);
                        it != autotile.mask8_to_low.end() && it->second.count > 0u) {
                        gfx[idx] = static_cast<std::uint16_t>(
                            (std::uint16_t{ptex} << 8) | it->second.pick(x, y, turf_seed));
                        continue;
                    }
                }
                if (autotile.base_is_3x3 && autotile.base_tex != 0u) {
                    gfx[idx] = autotile.base_gfx_at(x, y);
                } else {
                    gfx[idx] = fallback_gfx[hash2d(x, y, fill_seed) % fallback_gfx.size()];
                }
            }
        }
    }

    // 10B. Seam-Zone Autotile Healer & Global 3x3 Base-Grass Phase Lock:
    //      Eliminates razor-sharp straight seams between grass/wildflower/dirt/scree classes
    //      across lobe joins & filled valleys, prunes isolated 1x1 sticker tiles and 1-tile
    //      zigzag dirt ribbons, and re-synthesizes genuine artist-authored Anno 1503 feathered
    //      edge/corner transition tiles from `autotile` (zero hardcoded texture IDs)!
    if (autotile.base_tex != 0u) {
        std::vector<std::uint8_t> flat48_tile(N, 0u);
        std::vector<std::uint8_t> seam_zone(N, 0u);
        for (std::int32_t y = 1; y + 2 < static_cast<std::int32_t>(H); ++y) {
            for (std::int32_t x = 1; x + 2 < static_cast<std::int32_t>(W); ++x) {
                const std::size_t idx = static_cast<std::size_t>(y) * W + x;
                if (merged_tile_sig(x, y) == kFlat48Sig && !kept_river_protect[idx]) {
                    flat48_tile[idx] = 1u;
                }
            }
        }
        // Mark seed seam tiles (owner boundary, filled_valley, or dropped_river_zone) and dilate
        // 6 tiles across flat h=48 ground so every sliced overlay patch is cleanly healed!
        for (std::int32_t y = 1; y + 2 < static_cast<std::int32_t>(H); ++y) {
            for (std::int32_t x = 1; x + 2 < static_cast<std::int32_t>(W); ++x) {
                const std::size_t idx = static_cast<std::size_t>(y) * W + x;
                if (!flat48_tile[idx]) continue;
                const bool is_seed =
                    filled_valley[idx] || dropped_river_zone[idx] || needs_meadow_fill[idx] ||
                    owner[idx] != owner[idx - 1u] || owner[idx] != owner[idx + 1u] ||
                    owner[idx] != owner[idx - W] || owner[idx] != owner[idx + W];
                if (is_seed) {
                    seam_zone[idx] = 1u;
                }
            }
        }
        for (int dil = 0; dil < 4; ++dil) {
            std::vector<std::uint8_t> next_sz = seam_zone;
            for (std::int32_t y = 1; y + 2 < static_cast<std::int32_t>(H); ++y) {
                for (std::int32_t x = 1; x + 2 < static_cast<std::int32_t>(W); ++x) {
                    const std::size_t idx = static_cast<std::size_t>(y) * W + x;
                    // Protect intact artist-painted mountain-base foothill skirts from being chewed
                    // away by seam dilation!
                    if (!flat48_tile[idx] || seam_zone[idx] || mtn_halo_out[idx] != 0u) continue;
                    if (seam_zone[idx - 1u] || seam_zone[idx + 1u] || seam_zone[idx - W] ||
                        seam_zone[idx + W]) {
                        next_sz[idx] = 1u;
                    }
                }
            }
            seam_zone = std::move(next_sz);
        }

        std::vector<std::uint16_t> base_only_b;
        for (const std::uint16_t g : flat48_interior_gfx) {
            if ((g >> 8) == autotile.base_tex) base_only_b.push_back(g);
        }
        const auto& clean_base_gfx = base_only_b.empty() ? flat48_interior_gfx : base_only_b;
        auto make_base = [&](std::int32_t x, std::int32_t y) -> std::uint16_t {
            if (autotile.base_is_3x3) {
                return autotile.base_gfx_at(x, y);
            }
            return clean_base_gfx[hash2d(x, y, fill_seed) % clean_base_gfx.size()];
        };

        // Pass 1: Prune isolated 1x1 sticker tiles, 1-tile-wide checkerboard spikes/ribbons, and
        // incompatible texture collisions across ALL non-mountain-halo flat ground (plus the full
        // `seam_zone`) so zero artificial 1x1 checkerboard patches survive anywhere on the island!
        std::vector<std::uint8_t> touched(N, 0u);
        for (int iter = 0; iter < 5; ++iter) {
            bool any = false;
            std::vector<std::uint16_t> next_gfx = gfx;
            for (std::int32_t y = 2; y + 3 < static_cast<std::int32_t>(H); ++y) {
                for (std::int32_t x = 2; x + 3 < static_cast<std::int32_t>(W); ++x) {
                    const std::size_t idx = static_cast<std::size_t>(y) * W + x;
                    if (!flat48_tile[idx]) continue;
                    const bool in_seam = (seam_zone[idx] != 0u);
                    if (!in_seam && mtn_halo_out[idx] != 0u) continue;
                    const std::uint8_t t = static_cast<std::uint8_t>(gfx[idx] >> 8);
                    if (t == 0u) continue;
                    const std::uint8_t tn = static_cast<std::uint8_t>(gfx[idx - W] >> 8);
                    const std::uint8_t te = static_cast<std::uint8_t>(gfx[idx + 1u] >> 8);
                    const std::uint8_t ts = static_cast<std::uint8_t>(gfx[idx + W] >> 8);
                    const std::uint8_t tw_t = static_cast<std::uint8_t>(gfx[idx - 1u] >> 8);
                    if (t == autotile.base_tex) {
                        // Fill 1-tile base pinholes surrounded on >= 3 sides by the same overlay T.
                        for (const std::uint8_t cand : {tn, te, ts, tw_t}) {
                            if (cand == 0u || cand == autotile.base_tex ||
                                !autotile.can_touch_base[cand] || autotile.is_coast_riv_tex[cand]) {
                                continue;
                            }
                            const int cnt = (tn == cand) + (te == cand) + (ts == cand) +
                                            (tw_t == cand);
                            if (cnt >= 3) {
                                next_gfx[idx] = static_cast<std::uint16_t>(std::uint16_t{cand} << 8);
                                touched[idx] = 1u;
                                any = true;
                                break;
                            }
                        }
                        continue;
                    }
                    // If a non-base-compatible texture (e.g. solid grey scree 64) touches base_tex
                    // (13) directly across a seam, convert this edge tile into its 2-stage bridge
                    // texture (66) so it feathers cleanly into grass instead of a 45-deg sawtooth!
                    if (in_seam && !autotile.can_touch_base[t]) {
                        bool touches_base = false;
                        for (const std::uint8_t nt : {tn, te, ts, tw_t,
                                                      static_cast<std::uint8_t>(gfx[idx - W - 1u] >> 8),
                                                      static_cast<std::uint8_t>(gfx[idx - W + 1u] >> 8),
                                                      static_cast<std::uint8_t>(gfx[idx + W - 1u] >> 8),
                                                      static_cast<std::uint8_t>(gfx[idx + W + 1u] >> 8)}) {
                            if (nt == autotile.base_tex) {
                                touches_base = true;
                                break;
                            }
                        }
                        if (touches_base) {
                            const std::uint8_t br = autotile.bridge_to_base[t];
                            next_gfx[idx] =
                                br != 0u ? static_cast<std::uint16_t>(std::uint16_t{br} << 8)
                                         : make_base(x, y);
                            touched[idx] = 1u;
                            any = true;
                            continue;
                        }
                    }
                    const int orth_same = autotile.same_or_inner(tn, t) +
                                          autotile.same_or_inner(te, t) +
                                          autotile.same_or_inner(ts, t) +
                                          autotile.same_or_inner(tw_t, t);
                    const int diag_same =
                        autotile.same_or_inner(static_cast<std::uint8_t>(gfx[idx - W + 1u] >> 8), t) +
                        autotile.same_or_inner(static_cast<std::uint8_t>(gfx[idx + W + 1u] >> 8), t) +
                        autotile.same_or_inner(static_cast<std::uint8_t>(gfx[idx + W - 1u] >> 8), t) +
                        autotile.same_or_inner(static_cast<std::uint8_t>(gfx[idx - W - 1u] >> 8), t);
                    // Erase isolated 1x1 dots & dead-end spikes globally, and also erase 1-tile
                    // thin ribbons / coastal dirt slivers inside seams.
                    const bool thin_strip =
                        (orth_same < 2) ||
                        (orth_same == 2 && diag_same == 0) ||
                        (in_seam && autotile.is_coast_riv_tex[t] && orth_same <= 2 && diag_same <= 1);
                    bool bad_nbr = false;
                    if (in_seam) {
                        for (const std::uint8_t nt : {tn, te, ts, tw_t}) {
                            if (nt != 0u && nt != t && !autotile.valid_pair(t, nt)) {
                                bad_nbr = true;
                                break;
                            }
                        }
                    }
                    if (thin_strip || bad_nbr) {
                        next_gfx[idx] = make_base(x, y);
                        touched[idx] = 1u;
                        any = true;
                    }
                }
            }
            gfx = std::move(next_gfx);
            if (!any) break;
        }

        // Pass 2: Re-synthesize genuine artist-authored Anno 1503 feathered edge/corner transitions
        // strictly on tiles whose 3x3 neighborhood was modified or crosses a lobe/valley seam
        // (preserving 100% of untouched original artist-painted edges verbatim!).
        for (std::int32_t y = 2; y + 3 < static_cast<std::int32_t>(H); ++y) {
            for (std::int32_t x = 2; x + 3 < static_cast<std::int32_t>(W); ++x) {
                const std::size_t idx = static_cast<std::size_t>(y) * W + x;
                if (!flat48_tile[idx]) continue;
                const std::uint8_t t = static_cast<std::uint8_t>(gfx[idx] >> 8);
                if (t == 0u) continue;
                // Lock 3x3 seamless phase globally across ALL 3x3 ground textures (base & overlay,
                // including 180-deg rotated lobes!) so zero phase seams appear.
                if (t == autotile.base_tex) {
                    if (autotile.base_is_3x3) {
                        const auto gc = formats::insel::GroundCell::from_gfx_id(gfx[idx]);
                        if (gc.u <= 2u && gc.v <= 2u && gc.rotation == 0u) {
                            gfx[idx] = autotile.base_gfx_at(x, y);
                        }
                    }
                    continue;
                }
                const std::uint8_t cur_o = owner[idx];
                bool dirty_3x3 = touched[idx] || filled_valley[idx] || dropped_river_zone[idx] ||
                                 needs_meadow_fill[idx];
                if (!dirty_3x3) {
                    for (std::int32_t dy = -1; dy <= 1 && !dirty_3x3; ++dy) {
                        for (std::int32_t dx = -1; dx <= 1; ++dx) {
                            const std::size_t ni =
                                static_cast<std::size_t>(y + dy) * W + (x + dx);
                            if (touched[ni] || filled_valley[ni] || dropped_river_zone[ni] ||
                                needs_meadow_fill[ni] || owner[ni] != cur_o) {
                                dirty_3x3 = true;
                                break;
                            }
                        }
                    }
                }
                if (!dirty_3x3) {
                    if (autotile.is_3x3_tex[t]) {
                        const auto gc = formats::insel::GroundCell::from_gfx_id(gfx[idx]);
                        if (gc.u <= 2u && gc.v <= 2u && gc.rotation == 0u) {
                            const std::uint8_t u =
                                static_cast<std::uint8_t>((x + autotile.phase_x) % 3);
                            const std::uint8_t v =
                                static_cast<std::uint8_t>((y + autotile.phase_y) % 3);
                            gfx[idx] = formats::insel::GroundCell{t, u, v, 0u}.to_gfx_id();
                        }
                    }
                    continue;
                }
                auto si = [&](std::size_t ni) {
                    return autotile.same_or_inner(static_cast<std::uint8_t>(gfx[ni] >> 8), t);
                };
                const std::uint8_t m4 = static_cast<std::uint8_t>(
                    (si(idx - W) ? 1u : 0u) | (si(idx + 1u) ? 2u : 0u) |
                    (si(idx + W) ? 4u : 0u) | (si(idx - 1u) ? 8u : 0u));
                const std::uint8_t m8 = static_cast<std::uint8_t>(
                    m4 | (si(idx - W + 1u) ? 16u : 0u) | (si(idx + W + 1u) ? 32u : 0u) |
                    (si(idx + W - 1u) ? 64u : 0u) | (si(idx - W - 1u) ? 128u : 0u));
                if (m8 == 255u && !touched[idx]) {
                    if (autotile.is_3x3_tex[t]) {
                        const auto gc = formats::insel::GroundCell::from_gfx_id(gfx[idx]);
                        if (gc.u <= 2u && gc.v <= 2u && gc.rotation == 0u) {
                            const std::uint8_t u =
                                static_cast<std::uint8_t>((x + autotile.phase_x) % 3);
                            const std::uint8_t v =
                                static_cast<std::uint8_t>((y + autotile.phase_y) % 3);
                            gfx[idx] = formats::insel::GroundCell{t, u, v, 0u}.to_gfx_id();
                        }
                    }
                    continue;
                }
                const std::uint16_t k8 = static_cast<std::uint16_t>((std::uint16_t{t} << 8) | m8);
                if (const auto it8 = autotile.mask8_to_low.find(k8);
                    it8 != autotile.mask8_to_low.end() && it8->second.count > 0u) {
                    gfx[idx] = static_cast<std::uint16_t>(
                        (std::uint16_t{t} << 8) | it8->second.pick(x, y, fill_seed));
                } else {
                    const std::uint16_t k4 =
                        static_cast<std::uint16_t>((std::uint16_t{t} << 4) | m4);
                    if (const auto it4 = autotile.mask4_to_low.find(k4);
                        it4 != autotile.mask4_to_low.end() && it4->second.count > 0u) {
                        gfx[idx] = static_cast<std::uint16_t>(
                            (std::uint16_t{t} << 8) | it4->second.pick(x, y, fill_seed));
                    } else if (touched[idx]) {
                        // Never leave a raw `low == 0` unfeathered diamond sticker behind!
                        if (m4 == 0x0Fu && autotile.is_3x3_tex[t]) {
                            const std::uint8_t u =
                                static_cast<std::uint8_t>((x + autotile.phase_x) % 3);
                            const std::uint8_t v =
                                static_cast<std::uint8_t>((y + autotile.phase_y) % 3);
                            gfx[idx] = formats::insel::GroundCell{t, u, v, 0u}.to_gfx_id();
                        } else if (const auto itf = autotile.mask8_to_low.find(
                                       static_cast<std::uint16_t>((std::uint16_t{t} << 8) | 0xFFu));
                                   m4 == 0x0Fu && itf != autotile.mask8_to_low.end() &&
                                   itf->second.count > 0u) {
                            gfx[idx] = static_cast<std::uint16_t>(
                                (std::uint16_t{t} << 8) | itf->second.pick(x, y, fill_seed));
                        } else {
                            gfx[idx] = make_base(x, y);
                        }
                    }
                }
            }
        }
    }

    // 11. Copy authentic GELAENDE scenery (biome forests, palms, snowy firs, mountain/coastal rocks)
    //     preserving 100% of same-lobe stacked 3D mountain peaks/crags while preventing cross-lobe
    //     collisions, river collisions, or submerged trees!
    std::vector<PlacedItem> gel_items;
    gel_items.reserve(N / 3u);
    std::vector<std::uint8_t> has_flat_flora(N, 0u);
    for (std::size_t k = 0; k < lobes.size(); ++k) {
        const PlacedLobe& lb = lobes[k];
        const std::uint8_t lobe_tag = static_cast<std::uint8_t>(k + 1u);
        for (const PlacedItem& it : lb.gelaende) {
            const auto [fw, fh] = object_footprint(types, it.anlage, it.rotation);
            if (it.x == 0u || it.y == 0u || it.x + fw + 1u >= W || it.y + fh + 1u >= H) continue;
            const std::uint8_t orig_h = static_cast<std::uint8_t>(it.state >> 8);
            const bool originally_dry = (orig_h >= 32u);
            const bool is_mountain_obj = (orig_h > 48u);
            bool ok = true;
            for (std::uint16_t dy = 0u; dy < fh && ok; ++dy) {
                for (std::uint16_t dx = 0u; dx < fw; ++dx) {
                    const std::int32_t tx = static_cast<std::int32_t>(it.x + dx);
                    const std::int32_t ty = static_cast<std::int32_t>(it.y + dy);
                    const std::size_t ti = static_cast<std::size_t>(ty) * W + tx;
                    if (owner_occ[ti] != 0u && owner_occ[ti] != lobe_tag) {
                        ok = false;
                        break;
                    }
                    if (originally_dry && is_outer_sea[ti] != 0u) {
                        ok = false;
                        break;
                    }
                    if (is_mountain_obj) {
                        // Preserve 3D mountain spires/rocks even if a dropped waterfall touched the
                        // slope or a flat h==48 fringe tile shifted owner, requiring exact height
                        // match on all elevated vertices.
                        if (height[ti] > 48u &&
                            merged_tile_sig(tx, ty) != lb.tile_corners_sig(tx, ty)) {
                            ok = false;
                            break;
                        }
                    } else {
                        if (owner[ti] != k || filled_valley[ti] != 0u ||
                            dropped_river_zone[ti] != 0u ||
                            merged_tile_sig(tx, ty) != lb.tile_corners_sig(tx, ty)) {
                            ok = false;
                            break;
                        }
                    }
                }
            }
            if (ok) {
                gel_items.push_back(it);
                for (std::uint16_t dy = 0u; dy < fh; ++dy) {
                    for (std::uint16_t dx = 0u; dx < fw; ++dx) {
                        const std::size_t ti =
                            static_cast<std::size_t>(it.y + dy) * W + (it.x + dx);
                        owner_occ[ti] = lobe_tag;
                        if (orig_h == 48u) {
                            has_flat_flora[ti] = 1u;
                        }
                    }
                }
            }
        }
    }
    // Populate filled valleys & healed river corridors with organic, zero-periodicity woodland &
    // meadow flora: blend surrounding real .scp canopy density (smooth 5-tile box blur) with
    // isotropic multi-octave smooth value noise (scales 28, 13, 5) so adjacent real forests flow
    // organically across seams without ANY 16-tile grid stripes, straight walls, or bald runways!
    if (!flora.core_woods.empty()) {
        // O(N) separable 1D box blur (radius 5) of unmodified flat .scp flora density -> 0..1023
        constexpr std::int32_t kR = 5;
        std::vector<std::uint16_t> hblur(N, 0u);
        std::vector<std::uint16_t> canopy(N, 0u);
        for (std::int32_t y = 0; y < static_cast<std::int32_t>(H); ++y) {
            std::int32_t sum = 0;
            const std::size_t row = static_cast<std::size_t>(y) * W;
            for (std::int32_t x = 0; x < static_cast<std::int32_t>(W); ++x) {
                if (x == 0) {
                    for (std::int32_t k = 0; k <= kR && k < static_cast<std::int32_t>(W); ++k) {
                        sum += has_flat_flora[row + k];
                    }
                } else {
                    if (x + kR < static_cast<std::int32_t>(W)) sum += has_flat_flora[row + x + kR];
                    if (x - kR - 1 >= 0) sum -= has_flat_flora[row + x - kR - 1];
                }
                hblur[row + x] = static_cast<std::uint16_t>(sum);
            }
        }
        for (std::int32_t x = 0; x < static_cast<std::int32_t>(W); ++x) {
            std::int32_t sum = 0;
            for (std::int32_t y = 0; y < static_cast<std::int32_t>(H); ++y) {
                if (y == 0) {
                    for (std::int32_t k = 0; k <= kR && k < static_cast<std::int32_t>(H); ++k) {
                        sum += hblur[static_cast<std::size_t>(k) * W + x];
                    }
                } else {
                    if (y + kR < static_cast<std::int32_t>(H)) {
                        sum += hblur[static_cast<std::size_t>(y + kR) * W + x];
                    }
                    if (y - kR - 1 >= 0) {
                        sum -= hblur[static_cast<std::size_t>(y - kR - 1) * W + x];
                    }
                }
                const std::uint32_t scaled =
                    std::min<std::uint32_t>(1023u, (static_cast<std::uint32_t>(sum) * 1023u) / 72u);
                canopy[static_cast<std::size_t>(y) * W + x] = static_cast<std::uint16_t>(scaled);
            }
        }

        const std::uint64_t fseed1 = fill_seed ^ 0x51A7BEEFULL;
        const std::uint64_t fseed2 = fill_seed ^ 0xC0FFEE99ULL;
        const std::uint64_t fseed3 = fill_seed ^ 0x91827364ULL;
        const std::uint64_t sp_seed = fill_seed ^ 0x4242F00DULL;
        // Adjust forest threshold to match the island's authentic foliage density.
        const std::int32_t core_thresh =
            std::clamp<std::int32_t>(760 - static_cast<std::int32_t>(flora.target_foliage_permille),
                                     380, 620);
        const std::int32_t edge_thresh = core_thresh - 140;

        for (std::int32_t y = 2; y + 2 < static_cast<std::int32_t>(H); ++y) {
            for (std::int32_t x = 2; x + 2 < static_cast<std::int32_t>(W); ++x) {
                const std::size_t ti = static_cast<std::size_t>(y) * W + x;
                if ((!filled_valley[ti] && !dropped_river_zone[ti]) || owner_occ[ti] != 0u ||
                    kept_river_protect[ti] != 0u || merged_tile_sig(x, y) != kFlat48Sig) {
                    continue;
                }
                const std::int32_t n_macro = smooth_noise_1024(x, y, 28, fseed1);
                const std::int32_t n_mid = smooth_noise_1024(x, y, 13, fseed2);
                const std::int32_t n_fine = smooth_noise_1024(x, y, 5, fseed3);
                const std::int32_t noise_val = (n_macro * 5 + n_mid * 3 + n_fine * 2) / 10;
                const std::int32_t loc = static_cast<std::int32_t>(canopy[ti]);
                // Blend local surrounding real .scp forest smoothly with organic noise so
                // woods continue seamlessly across healed seams while forming natural glades.
                const std::int32_t blend = (loc * 55 + noise_val * 45) / 100;
                const std::uint32_t roll = hash2d(x, y, sp_seed);
                std::optional<PlacedItem> pick;
                if (blend >= core_thresh) {
                    // Dense woodland interior (~78..92% tree fill, slight natural breathing holes).
                    const std::uint32_t fill_p =
                        std::min<std::uint32_t>(940u, 760u + static_cast<std::uint32_t>(blend - core_thresh));
                    if (roll < fill_p) {
                        // Low-frequency species-stand noise selects natural groves from sorted core_woods.
                        const std::int32_t stand_n =
                            (smooth_noise_1024(x, y, 22, sp_seed ^ 0x1111ULL) * 7 +
                             static_cast<std::int32_t>(hash2d(x, y, sp_seed ^ 0x2222ULL)) * 3) /
                            10;
                        const std::size_t idx_s =
                            (static_cast<std::size_t>(std::clamp(stand_n, 0, 1023)) *
                             flora.core_woods.size()) /
                            1024u;
                        pick = flora.core_woods[std::min(idx_s, flora.core_woods.size() - 1u)];
                    }
                } else if (blend >= edge_thresh) {
                    // Feathered woodland edge: smooth probability taper from ~65% down to ~8%.
                    const std::uint32_t prob =
                        80u + static_cast<std::uint32_t>((blend - edge_thresh) * 580 / 140);
                    if (roll < prob) {
                        const std::size_t idx_e =
                            hash2d(x, y, sp_seed ^ 0x3333ULL) % flora.edge_woods.size();
                        pick = flora.edge_woods[idx_e];
                    }
                } else if (!flora.meadow_decor.empty() && roll < 38u) {
                    const std::size_t idx_m =
                        hash2d(x, y, sp_seed ^ 0x4444ULL) % flora.meadow_decor.size();
                    pick = flora.meadow_decor[idx_m];
                }
                if (pick) {
                    pick->x = static_cast<std::uint16_t>(x);
                    pick->y = static_cast<std::uint16_t>(y);
                    gel_items.push_back(*pick);
                    owner_occ[ti] = 254u;
                }
            }
        }
    }

    // 12. Collect authentic mountain OCCUR ore deposits fairly across ALL lobes via round-robin
    //     so early NW lobes can never consume all slots and starve southern/eastern mountain ranges!
    const std::size_t max_ores = (W >= 384u) ? 24u : 16u;
    const float min_ore_sep = (W >= 384u) ? 20.0f : 12.0f;
    std::vector<std::vector<LoadedScpTemplate::OreRec>> lobe_ores(lobes.size());
    std::size_t max_per_lobe = 0u;
    for (std::size_t k = 0; k < lobes.size(); ++k) {
        const PlacedLobe& lb = lobes[k];
        for (const auto& ore : lb.ores) {
            const std::int32_t tx = static_cast<std::int32_t>(std::trunc(ore.x));
            const std::int32_t ty = static_cast<std::int32_t>(std::trunc(ore.y));
            if (tx < 2 || ty < 2 || tx + 2 >= static_cast<std::int32_t>(W) ||
                ty + 2 >= static_cast<std::int32_t>(H)) {
                continue;
            }
            const std::size_t ti = static_cast<std::size_t>(ty) * W + tx;
            if (owner[ti] != k || height[ti] < 48u || height[ti] != lb.h_at(tx, ty)) {
                continue;
            }
            lobe_ores[k].push_back(ore);
        }
        max_per_lobe = std::max(max_per_lobe, lobe_ores[k].size());
    }
    std::vector<LoadedScpTemplate::OreRec> ores;
    auto try_add_ore = [&](const LoadedScpTemplate::OreRec& cand, float sep) -> bool {
        for (const auto& ex : ores) {
            if (std::fabs(ex.x - cand.x) < sep && std::fabs(ex.y - cand.y) < sep) {
                return false;
            }
        }
        ores.push_back(cand);
        return true;
    };
    for (std::size_t round = 0u; round < max_per_lobe && ores.size() < max_ores; ++round) {
        for (std::size_t k = 0u; k < lobes.size() && ores.size() < max_ores; ++k) {
            if (round >= lobe_ores[k].size()) continue;
            (void)try_add_ore(lobe_ores[k][round], min_ore_sep);
        }
    }
    // Quadrant coverage guarantee: every quadrant with a real mountain massif (>= 40 tiles h>=64)
    // receives at least 1 ore deposit so no huge island half ever has zero ores!
    if (W >= 256u) {
        for (int qy = 0; qy < 2 && ores.size() < max_ores; ++qy) {
            for (int qx = 0; qx < 2 && ores.size() < max_ores; ++qx) {
                const std::int32_t x0 = qx == 0 ? 12 : static_cast<std::int32_t>(W / 2u);
                const std::int32_t x1 =
                    qx == 0 ? static_cast<std::int32_t>(W / 2u) : static_cast<std::int32_t>(W) - 12;
                const std::int32_t y0 = qy == 0 ? 12 : static_cast<std::int32_t>(H / 2u);
                const std::int32_t y1 =
                    qy == 0 ? static_cast<std::int32_t>(H / 2u) : static_cast<std::int32_t>(H) - 12;
                bool has_quad_ore = false;
                for (const auto& ex : ores) {
                    if (ex.x >= static_cast<float>(x0) && ex.x < static_cast<float>(x1) &&
                        ex.y >= static_cast<float>(y0) && ex.y < static_cast<float>(y1)) {
                        has_quad_ore = true;
                        break;
                    }
                }
                if (has_quad_ore) continue;
                std::uint32_t mtn_cnt = 0u;
                std::int32_t best_x = -1, best_y = -1;
                std::uint8_t best_h = 0u;
                for (std::int32_t y = y0; y < y1; y += 2) {
                    for (std::int32_t x = x0; x < x1; x += 2) {
                        const std::uint8_t hv = height[static_cast<std::size_t>(y) * W + x];
                        if (hv >= 64u) {
                            ++mtn_cnt;
                            if (hv > best_h && hv <= 144u) {
                                best_h = hv;
                                best_x = x;
                                best_y = y;
                            }
                        }
                    }
                }
                if (mtn_cnt >= 12u && best_x >= 0) {
                    (void)try_add_ore(LoadedScpTemplate::OreRec{
                        static_cast<float>(best_x), static_cast<float>(best_y),
                        static_cast<float>(best_h) * 0.25f, req.default_ore_type, 450u},
                                      12.0f);
                }
            }
        }
    }
    // Guarantee at least `req.min_ore_slots` deposits if a flat Prairie combination had few ores.
    if (ores.size() < req.min_ore_slots) {
        for (std::int32_t y = 16; y + 16 < static_cast<std::int32_t>(H) && ores.size() < req.min_ore_slots;
             y += 12) {
            for (std::int32_t x = 16; x + 16 < static_cast<std::int32_t>(W) && ores.size() < req.min_ore_slots;
                 x += 12) {
                const std::uint8_t hv = height[static_cast<std::size_t>(y) * W + x];
                if (hv < 64u) continue;
                (void)try_add_ore(LoadedScpTemplate::OreRec{
                    static_cast<float>(x), static_cast<float>(y),
                    static_cast<float>(hv) * 0.25f, req.default_ore_type, 450u},
                                  12.0f);
            }
        }
    }

    // 12B. Smooth isolated 1x1 unfertile speckles and ensure cohesive lush flat plains.
    smooth_and_boost_island_fertility(W, H, climate, height, fertility);

    // 13. Serialize complete valid INSEL5 chunk buffer (ANNO -> INSEL5).
    return serialize_insel5(W, H, climate, height, gfx, fertility, gel_items, kept_fluesse, ores);
}

} // namespace anno::sim_load
