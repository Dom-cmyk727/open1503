#include "island_pieces.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <queue>
#include <thread>
#include <utility>
#include <vector>

#include <anno/formats/bytes.hpp>
#include <anno/formats/chunk.hpp>
#include <anno/formats/file.hpp>
#include <anno/formats/insel.hpp>
#include <anno/formats/tagged.hpp>

namespace anno::sim_load {

namespace {

std::uint32_t hash2d(std::int32_t gx, std::int32_t gy, std::uint64_t seed) {
    std::uint64_t h =
        seed ^
        (static_cast<std::uint64_t>(static_cast<std::uint32_t>(gx)) * 0x9E3779B185EBCA87ULL) ^
        (static_cast<std::uint64_t>(static_cast<std::uint32_t>(gy)) * 0xC2B2AE3D27D4EB4FULL);
    h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ULL;
    h = (h ^ (h >> 27)) * 0x94D049BB133111EBULL;
    return static_cast<std::uint32_t>((h ^ (h >> 31)) & 0x3FFu);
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

} // namespace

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

TurnedIsland turned_island(const LoadedScpTemplate& tpl, bool half_turn,
                           const sim::TypeRegistry& types) {
    TurnedIsland out;
    const std::size_t iw = tpl.width;
    const std::size_t ih = tpl.height;
    if (!half_turn) {
        out.heights = tpl.heights;
        out.gfx = tpl.gfx;
        out.fertility = tpl.fertility;
    } else {
        const std::size_t n = iw * ih;
        out.heights.assign(n, 0u);
        out.gfx.assign(n, 0u);
        out.fertility.assign(n, 0u);
        // Exact 180-deg rotation matching view_rotate.cpp:
        // Vertex (vlx, vly) reads src (clamp(iw - vlx, 0, iw - 1), clamp(ih - vly, 0, ih - 1)).
        for (std::size_t vly = 0; vly < ih; ++vly) {
            const std::size_t wly = std::min(ih - 1u, ih - vly);
            for (std::size_t vlx = 0; vlx < iw; ++vlx) {
                const std::size_t wlx = std::min(iw - 1u, iw - vlx);
                out.heights[vly * iw + vlx] = tpl.heights[wly * iw + wlx];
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
                out.gfx[vy * iw + vx] = gc.to_gfx_id();
                out.fertility[vy * iw + vx] = tpl.fertility[ly * iw + lx];
            }
        }
    }

    auto transform_obj = [&](const formats::insel::PlacedObject& o,
                             std::vector<PlacedItem>& out_vec) {
        const auto [ow, oh] = object_footprint(types, o.anlage, o.rotation);
        std::int32_t vx = static_cast<std::int32_t>(o.x);
        std::int32_t vy = static_cast<std::int32_t>(o.y);
        std::uint8_t nrot = o.rotation;
        if (half_turn) {
            vx = static_cast<std::int32_t>(iw) - vx - static_cast<std::int32_t>(ow);
            vy = static_cast<std::int32_t>(ih) - vy - static_cast<std::int32_t>(oh);
            nrot = static_cast<std::uint8_t>((o.rotation + 2u) & 3u);
        }
        if (vx < 0 || vy < 0) return;
        out_vec.push_back(PlacedItem{static_cast<std::uint16_t>(vx), static_cast<std::uint16_t>(vy),
                                     o.anlage, nrot, o.reserved, o.state});
    };
    out.gelaende.reserve(tpl.gelaende.size());
    for (const auto& o : tpl.gelaende) {
        transform_obj(o, out.gelaende);
    }
    for (const auto& o : tpl.fluesse) {
        if (o.anlage >= 2701u && o.anlage <= 2707u) transform_obj(o, out.water);
    }
    for (const auto& o : tpl.fluesse) {
        if (o.anlage == 2708u) transform_obj(o, out.water);
    }

    out.ores = tpl.ores;
    if (half_turn) {
        for (auto& ore : out.ores) {
            ore.x = static_cast<float>(iw - 1u) - ore.x;
            ore.y = static_cast<float>(ih - 1u) - ore.y;
        }
    }
    return out;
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

    for (std::size_t i = 0; i < n; ++i) {
        const std::uint8_t hv = out.heights[i];
        if (hv >= 32u) {
            ++out.dry_tiles;
            const auto gc = formats::insel::GroundCell::from_gfx_id(out.gfx[i]);
            if (climate == 0u && gc.texture >= 104u) {
                ++out.non_snow_tiles;
            }
            if (hv == 48u) ++out.flat48_tiles;
            if (hv >= 64u) ++out.mountain_tiles;
        }
    }
    if (out.has_native_buildings) {
        out.heights.clear();
        out.gfx.clear();
        out.fertility.clear();
        return out;
    }
    if (auto gel = isl.objects("GELAENDE"); gel.ok()) {
        out.gelaende = std::move(gel).value();
    }
    if (auto fl = isl.objects("FLUESSE"); fl.ok()) {
        out.fluesse = std::move(fl).value();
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

AuthenticTemplatePool build_authentic_template_pool(const IslandTemplates& templates,
                                                    const sim::TypeRegistry& types) {
    AuthenticTemplatePool pool;
    const std::size_t n = std::min(templates.summaries.size(), templates.files.size());
    std::vector<std::optional<LoadedScpTemplate>> parsed_all(n);
    auto parse_one = [&](std::size_t i) {
        const auto& s = templates.summaries[i];
        const std::uint8_t clim = s.info[0];
        if (clim >= 6u) return;
        if (s.w != s.h || (s.w != 80u && s.w != 128u && s.w != 256u)) return;
        parsed_all[i] = parse_scp_template(i, templates.files[i], clim, types);
    };
    const std::size_t workers =
        n >= 8u ? std::min<std::size_t>(n, std::max(1u, std::thread::hardware_concurrency())) : 1u;
    if (workers <= 1u) {
        for (std::size_t i = 0; i < n; ++i) {
            parse_one(i);
        }
    } else {
        std::atomic<std::size_t> next{0u};
        auto run = [&] {
            for (std::size_t i; (i = next.fetch_add(1u, std::memory_order_relaxed)) < n;) {
                parse_one(i);
            }
        };
        std::vector<std::thread> pool_threads;
        pool_threads.reserve(workers - 1u);
        for (std::size_t t = 1u; t < workers; ++t) {
            pool_threads.emplace_back(run);
        }
        run();
        for (auto& th : pool_threads) {
            th.join();
        }
    }
    for (std::size_t i = 0; i < n; ++i) {
        auto& parsed = parsed_all[i];
        if (!parsed) continue;
        const auto& s = templates.summaries[i];
        const std::uint8_t clim = s.info[0];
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
    const TurnedIsland t = turned_island(tpl, true, types);
    return serialize_insel5(tpl.width, tpl.height, tpl.climate, t.heights, t.gfx, t.fertility,
                            t.gelaende, t.water, t.ores);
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
                    const std::size_t ni =
                        static_cast<std::size_t>(ny) * w + static_cast<std::size_t>(nx);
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

} // namespace anno::sim_load
