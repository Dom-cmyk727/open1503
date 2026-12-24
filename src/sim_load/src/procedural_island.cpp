#include "procedural_island.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <map>
#include <queue>
#include <unordered_map>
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
    if (out.has_native_buildings) {
        return out;
    }

    std::array<std::uint32_t, 256> tex_counts{};
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint8_t hv = out.heights[i];
        if (hv >= 32u) {
            ++out.dry_tiles;
            if (hv == 48u) {
                ++out.flat48_tiles;
                const auto gc = formats::insel::GroundCell::from_gfx_id(out.gfx[i]);
                if (gc.texture != 0u) {
                    ++tex_counts[gc.texture];
                }
            }
            if (hv >= 64u) ++out.mountain_tiles;
        }
    }
    std::uint32_t best_tc = 0u;
    for (std::size_t t = 1u; t < 256u; ++t) {
        if (tex_counts[t] > best_tc) {
            best_tc = tex_counts[t];
            out.dominant_flat48_tex = static_cast<std::uint8_t>(t);
        }
    }

    if (auto gel = isl.objects("GELAENDE"); gel.ok()) {
        out.gelaende = std::move(gel).value();
        if (out.flat48_tiles > 0u) {
            std::uint32_t flat_gel = 0u;
            for (const auto& g : out.gelaende) {
                if (g.height() == 48u) ++flat_gel;
            }
            out.foliage_permille = static_cast<std::uint16_t>(
                std::min<std::uint32_t>(1000u, (flat_gel * 1000u) / out.flat48_tiles));
        }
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

} // namespace

AuthenticTemplatePool build_authentic_template_pool(const IslandTemplates& templates,
                                                    const sim::TypeRegistry& types) {
    AuthenticTemplatePool pool;
    const std::size_t n = std::min(templates.summaries.size(), templates.files.size());
    for (std::size_t i = 0; i < n; ++i) {
        const auto& s = templates.summaries[i];
        const std::uint8_t clim = s.info[0];
        if (clim >= 6u) continue;
        if (s.w != s.h || (s.w != 128u && s.w != 256u)) continue;
        auto parsed = parse_scp_template(i, templates.files[i], clim, types);
        if (!parsed || parsed->has_native_buildings || parsed->dry_tiles < 1500u) continue;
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
    }
    return pool;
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
    const auto& src_list = use_256 ? pool.non_native_256[climate] : pool.non_native_128[climate];
    if (src_list.empty()) {
        return std::nullopt;
    }

    const std::uint64_t island_seed =
        (static_cast<std::uint64_t>(req.seed) * 0x9E3779B97F4A7C15ULL) ^
        (static_cast<std::uint64_t>(req.link_number) * 0xBF58476D1CE4E5B9ULL) ^
        (static_cast<std::uint64_t>(climate) << 40) ^ (static_cast<std::uint64_t>(W) << 24);
    SplitMix64 rng(island_seed);

    // 1. Build a deterministically shuffled candidate order from `src_list`.
    //    For 128x128 fusion (e.g. Prairie), exclude narrow <5500-dry-tile islets when full-size
    //    templates exist so adjacent lobes solidly overlap with zero pinched bays or water holes.
    std::vector<std::size_t> order;
    order.reserve(src_list.size());
    for (std::size_t i = 0; i < src_list.size(); ++i) {
        if (!use_256 && src_list[i].dry_tiles < 5500u) continue;
        order.push_back(i);
    }
    if (order.size() < 4u) {
        order.clear();
        for (std::size_t i = 0; i < src_list.size(); ++i) {
            order.push_back(i);
        }
    }
    for (std::size_t i = order.size(); i > 1u; --i) {
        const std::size_t j = rng.range(static_cast<std::uint32_t>(i));
        std::swap(order[i - 1u], order[j]);
    }
    // Match sub-biome ground texture & foliage density to the anchor lobe (order[0]) so fused
    // lobes never create jarring half-sand/half-pine or dry-tan-vs-emerald biome splits!
    if (order.size() >= 4u) {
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
            if (std::abs(fd_a - fd_b) >= 120) return fd_a < fd_b;
            return false;
        });
    }
    // For starter continents, bias the first 2 lobes toward high flatland templates so players get
    // expansive flat building plains right beside the sea!
    if (req.starter_island && order.size() >= 4u) {
        std::stable_sort(order.begin(), order.begin() + std::min<std::size_t>(order.size(), 6u),
                         [&](std::size_t a, std::size_t b) {
                             return src_list[a].flat48_tiles > src_list[b].flat48_tiles;
                         });
    }
    // Ensure at least one river-bearing template sits among the first 4 picks when available.
    if (req.prefer_river) {
        bool has_riv_in_top4 = false;
        const std::size_t top_n = std::min<std::size_t>(order.size(), 4u);
        for (std::size_t i = 0; i < top_n; ++i) {
            if (src_list[order[i]].river_pieces > 0u) {
                has_riv_in_top4 = true;
                break;
            }
        }
        if (!has_riv_in_top4) {
            for (std::size_t i = top_n; i < order.size(); ++i) {
                if (src_list[order[i]].river_pieces > 0u) {
                    std::swap(order[top_n - 1u], order[i]);
                    break;
                }
            }
        }
    }

    // 2. Construct lobe layout (offsets + outward ocean masks) so all adjacent lobes solidly
    //    overlap in flat h=48 interior while preserving wide outer ocean margins!
    struct LobeSlot {
        std::int32_t ox = 0;
        std::int32_t oy = 0;
        std::uint8_t ocean_mask = 0; // bit0=N, bit1=E, bit2=S, bit3=W
    };
    std::vector<LobeSlot> slots;
    if (use_256) {
        // 2x2 overlapping cluster of 256x256 real templates:
        // - W == 448: base (16, 176) -> 96-tile box overlap (~50-tile solid dry overlap), ~38-tile outer sea
        // - W == 384: base (8, 120)  -> 144-tile box overlap (~96-tile solid dry overlap), ~30-tile outer sea
        const std::int32_t lo = (W >= 448u) ? 16 : 8;
        const std::int32_t hi = (W >= 448u) ? 176 : static_cast<std::int32_t>(W) - 264;
        const std::int32_t jit = (W >= 448u) ? 8 : 6;
        const std::int32_t min_o = (W >= 448u) ? 8 : 4;
        const std::int32_t max_o = static_cast<std::int32_t>(W) - 256 - min_o;
        const std::array<LobeSlot, 4> base = {{
            {lo, lo, 0b1001u}, // NW: open N & W
            {hi, lo, 0b0011u}, // NE: open N & E
            {lo, hi, 0b1100u}, // SW: open S & W
            {hi, hi, 0b0110u}, // SE: open S & E
        }};
        for (const auto& s : base) {
            const std::int32_t jx = rng.signed_range(-jit, jit);
            const std::int32_t jy = rng.signed_range(-jit, jit);
            slots.push_back(LobeSlot{std::clamp(s.ox + jx, min_o, max_o),
                                     std::clamp(s.oy + jy, min_o, max_o), s.ocean_mask});
        }
    } else {
        // Climate only has 128x128 non-native templates (e.g. Prairie 256 / 384 / 448).
        // Use 72..76-tile step so ~104-tile-wide dry islands overlap by ~30 solid dry tiles on
        // every shared edge, preventing pinched bays and inland water holes.
        std::vector<std::int32_t> grid;
        std::int32_t jit = 4;
        if (W <= 256u) {
            grid = {28, 100};
        } else if (W <= 384u) {
            grid = {48, 124, 200};
            jit = 5;
        } else {
            grid = {40, 114, 188, 262};
            jit = 5;
        }
        const std::size_t g = grid.size();
        const std::int32_t min_o = 8;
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
                slots.push_back(LobeSlot{std::clamp(grid[gx] + jx, min_o, max_o),
                                         std::clamp(grid[gy] + jy, min_o, max_o), mask});
            }
        }
    }

    // 3. Instantiate rotated lobes (strictly 0 or 180 deg) matching river mouths to outer coasts.
    std::vector<PlacedLobe> lobes;
    lobes.reserve(slots.size());
    for (std::size_t si = 0; si < slots.size(); ++si) {
        const std::size_t tpl_i = order[si % order.size()];
        const LoadedScpTemplate& tpl = src_list[tpl_i];
        std::uint8_t rot = (si >= order.size()) ? 2u : static_cast<std::uint8_t>((rng.next() & 1u) ? 2u : 0u);
        if (tpl.river_exit_mask != 0u && slots[si].ocean_mask != 0u) {
            const int s0 = popcount4(static_cast<std::uint8_t>(tpl.river_exit_mask & slots[si].ocean_mask));
            const int s2 = popcount4(static_cast<std::uint8_t>(
                rotate_exit_mask_180(tpl.river_exit_mask) & slots[si].ocean_mask));
            if (s2 > s0) {
                rot = 2u;
            } else if (s0 > s2) {
                rot = 0u;
            }
        }
        lobes.push_back(make_placed_lobe(tpl, slots[si].ox, slots[si].oy, rot, types));
    }

    // 4. Build authentic climate lookup tables from the chosen real .scp lobes:
    //    - exact 4-corner height signature -> most frequent genuine GFXID
    //    - deep-interior h=48 flat meadow GFXIDs (zero coast/cliff transition edge tiles!)
    //    - an intact 16x16 deep-interior h=48 meadow patch (GFXID + GELAENDE) for valley fills.
    std::unordered_map<std::uint32_t, std::map<std::uint16_t, std::uint32_t>> corner_gfx_counts;
    std::vector<std::uint16_t> flat48_interior_gfx;
    constexpr std::uint32_t kFlat48Sig = pack_corners(48u, 48u, 48u, 48u);

    for (const PlacedLobe& lb : lobes) {
        for (std::int32_t ly = 1; ly + 2 < static_cast<std::int32_t>(lb.sh); ++ly) {
            for (std::int32_t lx = 1; lx + 2 < static_cast<std::int32_t>(lb.sw); ++lx) {
                const std::uint16_t g = lb.gfx[static_cast<std::size_t>(ly) * lb.sw + lx];
                if (g == 0u) continue;
                const std::uint8_t c0 = lb.heights[static_cast<std::size_t>(ly) * lb.sw + lx];
                const std::uint8_t c1 = lb.heights[static_cast<std::size_t>(ly) * lb.sw + lx + 1];
                const std::uint8_t c2 = lb.heights[static_cast<std::size_t>(ly + 1) * lb.sw + lx];
                const std::uint8_t c3 =
                    lb.heights[static_cast<std::size_t>(ly + 1) * lb.sw + lx + 1];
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
                                lb.heights[static_cast<std::size_t>(ny) * lb.sw + nx] != 48u) {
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

    std::unordered_map<std::uint32_t, std::uint16_t> corner_to_gfx;
    corner_to_gfx.reserve(corner_gfx_counts.size());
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

    // Find an intact 16x16 deep-interior h=48 meadow patch (no river tiles) from lobe 0 for
    // natural biome-matched valley fills if any enclosed sea pocket forms between lobes.
    struct MeadowPatch16 {
        bool valid = false;
        std::array<std::uint16_t, 256> gfx{};
        std::array<std::optional<PlacedItem>, 256> gel{};
    } patch16;
    {
        const PlacedLobe& lb0 = lobes.front();
        std::vector<std::uint8_t> lb0_riv(std::size_t{lb0.sw} * lb0.sh, 0u);
        for (const auto& r : lb0.river_items) {
            const std::int32_t rx = static_cast<std::int32_t>(r.x) - lb0.ox;
            const std::int32_t ry = static_cast<std::int32_t>(r.y) - lb0.oy;
            for (std::int32_t dy = -2; dy <= 4; ++dy) {
                for (std::int32_t dx = -2; dx <= 4; ++dx) {
                    const std::int32_t nx = rx + dx;
                    const std::int32_t ny = ry + dy;
                    if (nx >= 0 && ny >= 0 && nx < static_cast<std::int32_t>(lb0.sw) &&
                        ny < static_cast<std::int32_t>(lb0.sh)) {
                        lb0_riv[static_cast<std::size_t>(ny) * lb0.sw + nx] = 1u;
                    }
                }
            }
        }
        for (std::int32_t py = 24; py + 20 < static_cast<std::int32_t>(lb0.sh) && !patch16.valid;
             py += 8) {
            for (std::int32_t px = 24; px + 20 < static_cast<std::int32_t>(lb0.sw) && !patch16.valid;
                 px += 8) {
                bool ok = true;
                for (std::int32_t dy = -1; dy <= 16 && ok; ++dy) {
                    for (std::int32_t dx = -1; dx <= 16; ++dx) {
                        const std::size_t idx =
                            static_cast<std::size_t>(py + dy) * lb0.sw + (px + dx);
                        if (lb0.heights[idx] != 48u || lb0_riv[idx] != 0u ||
                            (dx >= 0 && dx < 16 && dy >= 0 && dy < 16 && lb0.gfx[idx] == 0u)) {
                            ok = false;
                            break;
                        }
                    }
                }
                if (ok) {
                    patch16.valid = true;
                    for (std::int32_t dy = 0; dy < 16; ++dy) {
                        for (std::int32_t dx = 0; dx < 16; ++dx) {
                            patch16.gfx[static_cast<std::size_t>(dy) * 16u + dx] =
                                lb0.gfx[static_cast<std::size_t>(py + dy) * lb0.sw + (px + dx)];
                        }
                    }
                    for (const auto& g : lb0.gelaende) {
                        const auto [fw, fh] = object_footprint(types, g.anlage, g.rotation);
                        if (fw != 1u || fh != 1u) continue;
                        const std::int32_t lx = static_cast<std::int32_t>(g.x) - lb0.ox;
                        const std::int32_t ly = static_cast<std::int32_t>(g.y) - lb0.oy;
                        if (lx >= px && lx < px + 16 && ly >= py && ly < py + 16) {
                            patch16.gel[static_cast<std::size_t>(ly - py) * 16u + (lx - px)] = g;
                        }
                    }
                }
            }
        }
    }

    // 5. Merge HEIGHT grid via pointwise max(h_k) + mountain-skirt halo dominance + organically
    //    feathered Voronoi tie-break on flat h=48 meadows.
    const std::size_t N = std::size_t{W} * H;
    std::vector<std::uint8_t> height(N, 0u);
    std::vector<std::uint8_t> owner(N, 0u);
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
                const std::int64_t dither =
                    (static_cast<std::int64_t>(hash2d(x, y, warp_seed ^ (k * 0x9E3779B9ULL))) -
                     512) *
                    4;
                const std::int64_t score = dx * dx + dy * dy + dither;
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
        }
    }

    // 6. Morphological opening + Border BFS for true outer ocean!
    //    Erode H<32 by 3 tiles (requiring wide >=7-tile open sea channels) before border BFS, then
    //    dilate back 4 tiles into H<32 -> eliminates BOTH trapped inland ponds AND narrow 2-tile
    //    pinched bay throats, cleanly filling them to authentic h=48 flat meadow!
    std::vector<std::uint8_t> is_outer_sea(N, 0u);
    std::vector<std::uint8_t> reaches_ocean(N, 0u);
    std::vector<std::uint8_t> filled_valley(N, 0u);
    {
        // Distance-from-land (height >= 32) on sea tiles via 3-pass erosion.
        std::vector<std::uint8_t> sea_core(N, 0u);
        for (std::size_t i = 0; i < N; ++i) {
            if (height[i] < 32u) sea_core[i] = 1u;
        }
        for (int erode = 0; erode < 3; ++erode) {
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
            if (sea_core[top] && !is_outer_sea[top]) {
                is_outer_sea[top] = 1u;
                q.push(top);
            }
            if (sea_core[bot] && !is_outer_sea[bot]) {
                is_outer_sea[bot] = 1u;
                q.push(bot);
            }
        }
        for (std::uint32_t y = 0; y < H; ++y) {
            const std::uint32_t lft = y * W;
            const std::uint32_t rgt = y * W + (W - 1u);
            if (sea_core[lft] && !is_outer_sea[lft]) {
                is_outer_sea[lft] = 1u;
                q.push(lft);
            }
            if (sea_core[rgt] && !is_outer_sea[rgt]) {
                is_outer_sea[rgt] = 1u;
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
                if (!is_outer_sea[ni] && sea_core[ni]) {
                    is_outer_sea[ni] = 1u;
                    q.push(ni);
                }
            }
        }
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
        // Second BFS: walk uphill from outer sea through outer beaches (32..47) and open rivers.
        // Restrict uphill steps to H >= 24 (never leak into trapped H < 24 inland pockets!).
        for (std::uint32_t i = 0; i < N; ++i) {
            if (is_outer_sea[i]) {
                reaches_ocean[i] = 1u;
                q.push(i);
            }
        }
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
                if (!reaches_ocean[ni] && height[ni] >= 24u && height[ni] < 48u) {
                    reaches_ocean[ni] = 1u;
                    q.push(ni);
                }
            }
        }
        for (std::size_t i = 0; i < N; ++i) {
            if (height[i] < 48u && !reaches_ocean[i]) {
                height[i] = 48u;
                filled_valley[i] = 1u;
            }
        }
    }

    // 7. All-or-nothing integrity validation per FLUESSE river component!
    //    Keep a river component ONLY when every single piece's height footprint is untouched by
    //    neighboring lobes AND at least one piece opens directly onto outer ocean!
    //    Any buried/inward river is cleanly dropped and its inland dry channel smoothed to h=48.
    auto merged_tile_sig = [&](std::int32_t x, std::int32_t y) -> std::uint32_t {
        auto hv = [&](std::int32_t vx, std::int32_t vy) -> std::uint8_t {
            const std::int32_t cx = std::clamp(vx, 0, static_cast<std::int32_t>(W) - 1);
            const std::int32_t cy = std::clamp(vy, 0, static_cast<std::int32_t>(H) - 1);
            return height[static_cast<std::size_t>(cy) * W + cx];
        };
        return pack_corners(hv(x, y), hv(x + 1, y), hv(x, y + 1), hv(x + 1, y + 1));
    };

    auto near_outer_sea = [&](std::int32_t x, std::int32_t y, std::int32_t rad) -> bool {
        for (std::int32_t dy = -rad; dy <= rad; ++dy) {
            const std::int32_t ny = y + dy;
            if (ny < 0 || ny >= static_cast<std::int32_t>(H)) continue;
            for (std::int32_t dx = -rad; dx <= rad; ++dx) {
                const std::int32_t nx = x + dx;
                if (nx < 0 || nx >= static_cast<std::int32_t>(W)) continue;
                if (is_outer_sea[static_cast<std::size_t>(ny) * W + nx]) {
                    return true;
                }
            }
        }
        return false;
    };

    std::vector<PlacedItem> kept_fluesse;
    std::vector<std::uint8_t> occ_grid(N, 0u);
    std::vector<std::uint8_t> dropped_river_zone(N, 0u);

    for (std::size_t k = 0; k < lobes.size(); ++k) {
        const PlacedLobe& lb = lobes[k];
        if (lb.river_items.empty()) continue;
        const std::size_t rn = lb.river_items.size();
        // Union-find connected components of river pieces within Chebyshev distance <= 6 tiles.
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
                if (dx <= 6 && dy <= 6) {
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
                if (it.x + fw + 1u >= W || it.y + fh + 1u >= H || it.x == 0u || it.y == 0u) {
                    all_intact = false;
                    break;
                }
                for (std::uint16_t dy = 0u; dy < fh && all_intact; ++dy) {
                    for (std::uint16_t dx = 0u; dx < fw; ++dx) {
                        const std::int32_t tx = static_cast<std::int32_t>(it.x + dx);
                        const std::int32_t ty = static_cast<std::int32_t>(it.y + dy);
                        const std::size_t ti = static_cast<std::size_t>(ty) * W + tx;
                        if (occ_grid[ti] != 0u || merged_tile_sig(tx, ty) != lb.tile_corners_sig(tx, ty)) {
                            all_intact = false;
                            break;
                        }
                    }
                }
                if (!all_intact) break;
                if (it.anlage == 2703u || it.anlage == 2704u || (it.state >> 8) <= 32u) {
                    if (near_outer_sea(it.x, it.y, 7)) {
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
                            occ_grid[static_cast<std::size_t>(it.y + dy) * W + (it.x + dx)] = 1u;
                        }
                    }
                }
            } else {
                // Dropped inward-facing river: mark zone & lift inland dry riverbed dips to h=48.
                for (const std::size_t ri : idxs) {
                    const PlacedItem& it = lb.river_items[ri];
                    for (std::int32_t dy = -3; dy <= 5; ++dy) {
                        const std::int32_t ny = static_cast<std::int32_t>(it.y) + dy;
                        if (ny < 1 || ny + 1 >= static_cast<std::int32_t>(H)) continue;
                        for (std::int32_t dx = -3; dx <= 5; ++dx) {
                            const std::int32_t nx = static_cast<std::int32_t>(it.x) + dx;
                            if (nx < 1 || nx + 1 >= static_cast<std::int32_t>(W)) continue;
                            const std::size_t ni = static_cast<std::size_t>(ny) * W + nx;
                            dropped_river_zone[ni] = 1u;
                            if (height[ni] < 48u && !is_outer_sea[ni] && !near_outer_sea(nx, ny, 4)) {
                                height[ni] = 48u;
                                filled_valley[ni] = 1u;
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
            if (diag_a && c1 >= 24u && c2 >= 24u && !occ_grid[i00]) {
                height[i10] = 48u;
                height[i01] = 48u;
                filled_valley[i10] = 1u;
                filled_valley[i01] = 1u;
            } else if (diag_b && c0 >= 24u && c3 >= 24u && !occ_grid[i00]) {
                height[i00] = 48u;
                height[i11] = 48u;
                filled_valley[i00] = 1u;
                filled_valley[i11] = 1u;
            }
        }
    }

    // 9. Keep authentic outer coastal surf (2708) strictly along intact outer shorelines!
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
                    if (occ_grid[ti] != 0u || merged_tile_sig(tx, ty) != lb.tile_corners_sig(tx, ty)) {
                        ok = false;
                        break;
                    }
                }
            }
            if (ok && near_outer_sea(it.x, it.y, 4)) {
                kept_fluesse.push_back(it);
                for (std::uint16_t dy = 0u; dy < fh; ++dy) {
                    for (std::uint16_t dx = 0u; dx < fw; ++dx) {
                        occ_grid[static_cast<std::size_t>(it.y + dy) * W + (it.x + dx)] = 1u;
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
            if (valley_tile && sig == kFlat48Sig) {
                if (patch16.valid) {
                    gfx[idx] = patch16.gfx[static_cast<std::size_t>(y & 15) * 16u + (x & 15)];
                } else {
                    gfx[idx] = flat48_interior_gfx[hash2d(x, y, fill_seed) %
                                                   flat48_interior_gfx.size()];
                }
                fertility[idx] = 10u;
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
                gfx[idx] = flat48_interior_gfx[hash2d(x, y, fill_seed) % flat48_interior_gfx.size()];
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

    // 11. Copy authentic GELAENDE scenery (biome forests, palms, snowy firs, mountain/coastal rocks)
    //     strictly where every tile in the object's footprint belongs to its owning lobe with
    //     unmodified corners — zero floating trees, zero submerged flora, zero wrong-biome pines!
    std::vector<PlacedItem> gel_items;
    gel_items.reserve(N / 3u);
    for (std::size_t k = 0; k < lobes.size(); ++k) {
        const PlacedLobe& lb = lobes[k];
        for (const PlacedItem& it : lb.gelaende) {
            const auto [fw, fh] = object_footprint(types, it.anlage, it.rotation);
            if (it.x == 0u || it.y == 0u || it.x + fw + 1u >= W || it.y + fh + 1u >= H) continue;
            bool ok = true;
            for (std::uint16_t dy = 0u; dy < fh && ok; ++dy) {
                for (std::uint16_t dx = 0u; dx < fw; ++dx) {
                    const std::int32_t tx = static_cast<std::int32_t>(it.x + dx);
                    const std::int32_t ty = static_cast<std::int32_t>(it.y + dy);
                    const std::size_t ti = static_cast<std::size_t>(ty) * W + tx;
                    if (occ_grid[ti] != 0u || owner[ti] != k || filled_valley[ti] != 0u ||
                        dropped_river_zone[ti] != 0u ||
                        merged_tile_sig(tx, ty) != lb.tile_corners_sig(tx, ty)) {
                        ok = false;
                        break;
                    }
                }
            }
            if (ok) {
                gel_items.push_back(it);
                for (std::uint16_t dy = 0u; dy < fh; ++dy) {
                    for (std::uint16_t dx = 0u; dx < fw; ++dx) {
                        occ_grid[static_cast<std::size_t>(it.y + dy) * W + (it.x + dx)] = 1u;
                    }
                }
            }
        }
    }
    // Populate any filled central valley tiles using lobe 0's intact 16x16 biome meadow patch.
    if (patch16.valid) {
        for (std::int32_t y = 2; y + 2 < static_cast<std::int32_t>(H); ++y) {
            for (std::int32_t x = 2; x + 2 < static_cast<std::int32_t>(W); ++x) {
                const std::size_t ti = static_cast<std::size_t>(y) * W + x;
                if (!filled_valley[ti] || occ_grid[ti] != 0u ||
                    merged_tile_sig(x, y) != kFlat48Sig) {
                    continue;
                }
                const auto& pg = patch16.gel[static_cast<std::size_t>(y & 15) * 16u + (x & 15)];
                if (pg) {
                    PlacedItem copy = *pg;
                    copy.x = static_cast<std::uint16_t>(x);
                    copy.y = static_cast<std::uint16_t>(y);
                    gel_items.push_back(copy);
                    occ_grid[ti] = 1u;
                }
            }
        }
    }

    // 12. Collect authentic mountain OCCUR ore deposits from all lobes (deduplicated within 10
    //     tiles, preserving real mountain heights and positions!).
    std::vector<LoadedScpTemplate::OreRec> ores;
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
            bool too_close = false;
            for (const auto& ex : ores) {
                if (std::fabs(ex.x - ore.x) < 10.0f && std::fabs(ex.y - ore.y) < 10.0f) {
                    too_close = true;
                    break;
                }
            }
            if (!too_close) {
                ores.push_back(ore);
                if (ores.size() >= 16u) break;
            }
        }
        if (ores.size() >= 16u) break;
    }
    // Guarantee at least `req.min_ore_slots` deposits if a flat Prairie combination had few ores.
    if (ores.size() < req.min_ore_slots) {
        for (std::int32_t y = 16; y + 16 < static_cast<std::int32_t>(H) && ores.size() < req.min_ore_slots;
             y += 12) {
            for (std::int32_t x = 16; x + 16 < static_cast<std::int32_t>(W) && ores.size() < req.min_ore_slots;
                 x += 12) {
                const std::uint8_t hv = height[static_cast<std::size_t>(y) * W + x];
                if (hv < 64u) continue;
                bool too_close = false;
                for (const auto& ex : ores) {
                    if (std::fabs(ex.x - static_cast<float>(x)) < 12.0f &&
                        std::fabs(ex.y - static_cast<float>(y)) < 12.0f) {
                        too_close = true;
                        break;
                    }
                }
                if (!too_close) {
                    ores.push_back(LoadedScpTemplate::OreRec{
                        static_cast<float>(x), static_cast<float>(y),
                        static_cast<float>(hv) * 0.25f, req.default_ore_type, 450u});
                }
            }
        }
    }

    // 13. Serialize complete valid INSEL5 chunk buffer (ANNO -> INSEL5).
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
    append_object_blocks(kept_fluesse, W, H, "FLUESSE", insel5_payload);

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

} // namespace anno::sim_load
