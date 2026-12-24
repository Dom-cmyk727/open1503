#include "procedural_island.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <map>
#include <queue>
#include <set>
#include <utility>
#include <vector>

#include <anno/formats/bytes.hpp>
#include <anno/formats/chunk.hpp>
#include <anno/formats/file.hpp>
#include <anno/formats/insel.hpp>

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
    std::uint64_t h = seed ^ (static_cast<std::uint64_t>(static_cast<std::uint32_t>(gx)) * 0x9E3779B185EBCA87ULL) ^
                      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(gy)) * 0xC2B2AE3D27D4EB4FULL);
    h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ULL;
    h = (h ^ (h >> 27)) * 0x94D049BB133111EBULL;
    return static_cast<std::uint32_t>((h ^ (h >> 31)) & 0x3FFu); // 0..1023
}

// Smooth bilinear value noise in pure integer arithmetic, returns 0..1023.
std::int32_t value_noise_1024(std::int32_t x, std::int32_t y, std::int32_t period,
                              std::uint64_t seed) {
    const std::int32_t p = std::max(period, 1);
    const std::int32_t gx = x >= 0 ? (x / p) : -((-x + p - 1) / p);
    const std::int32_t gy = y >= 0 ? (y / p) : -((-y + p - 1) / p);
    const std::int32_t rx = x - gx * p;
    const std::int32_t ry = y - gy * p;
    // Smoothstep t in 0..256: t*t*(768 - 2*t) / 65536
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

std::int32_t fbm_1024(std::int32_t x, std::int32_t y, std::int32_t base_period,
                      std::uint64_t seed) {
    const std::int32_t n0 = value_noise_1024(x, y, base_period, seed);
    const std::int32_t n1 = value_noise_1024(x, y, std::max(base_period / 2, 4), seed ^ 0x517CC1B7ULL);
    const std::int32_t n2 = value_noise_1024(x, y, std::max(base_period / 4, 2), seed ^ 0x9E3779B9ULL);
    return (n0 * 5 + n1 * 3 + n2 * 2) / 10;
}

template <class MapT>
std::vector<std::uint16_t> top_keys(const MapT& counts, std::size_t limit) {
    std::vector<std::pair<std::uint64_t, std::uint16_t>> items;
    items.reserve(counts.size());
    for (const auto& [k, v] : counts) {
        if (v > 0) {
            items.emplace_back(v, k);
        }
    }
    std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
        return a.first != b.first ? a.first > b.first : a.second < b.second;
    });
    std::vector<std::uint16_t> out;
    for (std::size_t i = 0; i < items.size() && i < limit; ++i) {
        out.push_back(items[i].second);
    }
    return out;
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
    std::uint8_t height = 48;
    std::uint8_t phase = 0;
};

struct OreEntry {
    std::uint16_t x = 0;
    std::uint16_t y = 0;
    std::uint8_t height = 64;
    std::uint32_t type = 1560;
    std::uint16_t amount = 400;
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
        const std::size_t bi = (it.y / formats::insel::kBlock) * bx_cnt +
                               (it.x / formats::insel::kBlock);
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
                    (it.anlage & 0x0FFFu) | ((static_cast<std::uint16_t>(it.rotation) & 3u) << 14));
                const std::uint16_t st = static_cast<std::uint16_t>(
                    (static_cast<std::uint16_t>(it.height) << 8) | (it.phase & 0x3Fu));
                push_u16_le(payload, idw);
                push_u16_le(payload, st);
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

std::uint16_t pick_cell(const std::vector<std::uint16_t>& cells, std::uint32_t idx,
                        std::uint8_t rot, std::uint16_t fallback) {
    const std::uint16_t base =
        cells.empty() ? fallback : cells[idx % static_cast<std::uint32_t>(cells.size())];
    return static_cast<std::uint16_t>((base & 0xFFFCu) | (rot & 3u));
}

} // namespace

ProceduralPaletteSet extract_climate_palettes(const IslandTemplates& templates,
                                              const sim::TypeRegistry& types) {
    ProceduralPaletteSet out;
    struct Accum {
        std::map<std::uint16_t, std::uint64_t> shallow, beach, flat_main, terrace, rock_low,
            rock_high;
        std::map<std::uint16_t, std::uint64_t> trees, flora, rocks;
        std::uint32_t samples = 0;
    };
    std::array<Accum, 6> acc{};

    // Prefer 128x128 and 256x256 real templates (rich terrain + mountain + forest coverage).
    std::vector<std::size_t> order(templates.summaries.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        const auto& sa = templates.summaries[a];
        const auto& sb = templates.summaries[b];
        const int pa = (sa.w == 128u ? 2 : (sa.w == 256u ? 1 : 0));
        const int pb = (sb.w == 128u ? 2 : (sb.w == 256u ? 1 : 0));
        if (pa != pb) return pa > pb;
        return sa.name < sb.name;
    });

    for (const std::size_t idx : order) {
        const auto& sum = templates.summaries[idx];
        const std::uint8_t cl = sum.info[0];
        if (cl >= 6u || acc[cl].samples >= 4u) continue;
        if (sum.info[8] != 0u || sum.info[9] != 0u) continue;
        const auto bytes = formats::read_file(templates.files[idx]);
        if (!bytes) continue;
        const auto isls = formats::insel::islands(*bytes);
        if (!isls || isls.value().empty()) continue;
        const auto& isl = isls.value().front();
        const auto hr = isl.heights();
        const auto gr = isl.gfx_ids();
        if (!hr || !gr || hr.value().size() != std::size_t{isl.width} * isl.height ||
            gr.value().size() != hr.value().size()) {
            continue;
        }
        const auto& hm = hr.value();
        const auto& gm = gr.value();
        auto& ac = acc[cl];
        for (std::size_t i = 0; i < hm.size(); ++i) {
            const std::uint8_t h = hm[i];
            const std::uint16_t g = gm[i];
            const std::uint8_t tex = static_cast<std::uint8_t>(g >> 8);
            if (tex == 0u) continue;
            const std::uint16_t cell = static_cast<std::uint16_t>(g & 0xFFFCu);
            if (h >= 1u && h <= 20u) {
                ++ac.shallow[cell];
            } else if (h >= 21u && h <= 44u) {
                ++ac.beach[cell];
            } else if (h == 48u) {
                ++ac.flat_main[cell];
            } else if (h == 64u) {
                ++ac.terrace[cell];
            } else if (h >= 72u && h <= 104u) {
                ++ac.rock_low[cell];
            } else if (h >= 105u) {
                ++ac.rock_high[cell];
            }
        }
        if (const auto gel = isl.objects("GELAENDE"); gel.ok()) {
            for (const auto& po : gel.value()) {
                if (po.x >= isl.width || po.y >= isl.height) continue;
                const sim::BuildingType* bt = types.find(sim::TypeId{po.anlage});
                if (bt == nullptr || bt->width != 1u || bt->height != 1u) continue;
                if ((bt->flags_word & 0x20u) == 0u) continue; // only overbuildable natural scenery
                const std::uint8_t th = hm[static_cast<std::size_t>(po.y) * isl.width + po.x];
                const bool is_harvest_tree =
                    !bt->output_goods.empty() &&
                    (bt->output_goods[0] == 70u || bt->output_goods[0] == 42u) &&
                    bt->prodtype == 227u;
                if (is_harvest_tree && th == 48u) {
                    ++ac.trees[po.anlage];
                } else if (th == 48u && bt->prodtype != 226u && bt->prodtype != 227u) {
                    ++ac.flora[po.anlage];
                } else if (th >= 64u && bt->prodtype != 226u && bt->prodtype != 227u) {
                    ++ac.rocks[po.anlage];
                }
            }
        }
        ++ac.samples;
    }

    for (std::size_t c = 0; c < 6u; ++c) {
        auto& dst = out.by_climate[c];
        const auto& ac = acc[c];
        if (ac.samples == 0u) continue;
        dst.shallow = top_keys(ac.shallow, 2u);
        dst.beach = top_keys(ac.beach, 3u);
        dst.flat_main = top_keys(ac.flat_main, 2u);
        dst.terrace = top_keys(ac.terrace, 2u);
        dst.rock_low = top_keys(ac.rock_low, 3u);
        dst.rock_high = top_keys(ac.rock_high, 2u);
        dst.trees = top_keys(ac.trees, 6u);
        dst.flora = top_keys(ac.flora, 6u);
        dst.rocks = top_keys(ac.rocks, 5u);
        if (dst.terrace.empty()) dst.terrace = dst.flat_main;
        if (dst.beach.empty()) dst.beach = dst.flat_main;
        if (dst.shallow.empty()) dst.shallow = dst.beach;
        if (dst.rock_low.empty()) dst.rock_low = dst.terrace;
        if (dst.rock_high.empty()) dst.rock_high = dst.rock_low;
        dst.valid = !dst.flat_main.empty();
    }

    // Backfill any missing climate from Nord (2) or first valid climate.
    const ClimatePalette* fallback = out.by_climate[2].valid ? &out.by_climate[2] : nullptr;
    if (fallback == nullptr) {
        for (const auto& cp : out.by_climate) {
            if (cp.valid) {
                fallback = &cp;
                break;
            }
        }
    }
    if (fallback != nullptr) {
        for (auto& cp : out.by_climate) {
            if (!cp.valid) cp = *fallback;
            if (cp.trees.empty()) cp.trees = fallback->trees;
            if (cp.flora.empty()) cp.flora = fallback->flora;
            if (cp.rocks.empty()) cp.rocks = fallback->rocks;
        }
    }
    return out;
}

std::optional<std::vector<std::uint8_t>>
synthesize_procedural_island(const ProceduralIslandRequest& req,
                             const ProceduralPaletteSet& palettes,
                             const sim::TypeRegistry& types) {
    const std::uint16_t W = req.width;
    const std::uint16_t H = req.height;
    if (W < 64u || H < 64u || W > 512u || H > 512u) {
        return std::nullopt;
    }
    const std::uint8_t climate = std::min<std::uint8_t>(req.climate, 5u);
    const ClimatePalette& pal = palettes.by_climate[climate];
    if (!pal.valid) {
        return std::nullopt;
    }

    const std::uint64_t seed_mix =
        (static_cast<std::uint64_t>(req.seed) << 32) ^
        (static_cast<std::uint64_t>(req.link_number) * 0x9E3779B97F4A7C15ULL) ^
        (static_cast<std::uint64_t>(W) << 16) ^ (static_cast<std::uint64_t>(climate) << 8) ^
        0x51A0F3B917C42D6BULL;
    SplitMix64 rng(seed_mix);
    const std::uint64_t shape_seed = rng.next();
    const std::uint64_t meadow_seed = rng.next();
    const std::uint64_t forest_seed = rng.next();

    const std::size_t N = std::size_t{W} * H;
    const std::int32_t border = (W >= 256u) ? 14 : ((W >= 128u) ? 10 : 8);

    // 1. Organic multi-lobe land mask (generous open-sea border + smooth natural bays/peninsulas).
    struct Lobe {
        std::int32_t cx = 0, cy = 0;
        std::int32_t rx = 1, ry = 1;
    };
    const std::uint32_t lobe_count =
        (W >= 320u) ? (5u + rng.range(3u)) : ((W >= 256u) ? (4u + rng.range(3u)) : (3u + rng.range(2u)));
    std::vector<Lobe> lobes;
    lobes.reserve(lobe_count);
    const std::int32_t half_w = W / 2;
    const std::int32_t half_h = H / 2;
    const std::int32_t usable_r = std::max(12, half_w - border - 4);
    // Anchor central core lobe so the island is always one rich, cohesive landmass.
    lobes.push_back(Lobe{half_w + rng.signed_range(-usable_r / 8, usable_r / 8),
                         half_h + rng.signed_range(-usable_r / 8, usable_r / 8),
                         (usable_r * (68 + static_cast<std::int32_t>(rng.range(16)))) / 100,
                         (usable_r * (68 + static_cast<std::int32_t>(rng.range(16)))) / 100});
    for (std::uint32_t li = 1u; li < lobe_count; ++li) {
        const std::int32_t off_x = rng.signed_range(-usable_r * 42 / 100, usable_r * 42 / 100);
        const std::int32_t off_y = rng.signed_range(-usable_r * 42 / 100, usable_r * 42 / 100);
        const std::int32_t rx =
            (usable_r * (40 + static_cast<std::int32_t>(rng.range(26)))) / 100;
        const std::int32_t ry =
            (usable_r * (40 + static_cast<std::int32_t>(rng.range(26)))) / 100;
        lobes.push_back(Lobe{std::clamp(half_w + off_x, border + 10, static_cast<std::int32_t>(W) - border - 10),
                             std::clamp(half_h + off_y, border + 10, static_cast<std::int32_t>(H) - border - 10),
                             std::max(10, rx), std::max(10, ry)});
    }
    // Optional gentle coastal bay carving on larger islands for scenic harbors.
    bool has_bay = (W >= 128u) && (rng.range(100u) < 75u);
    std::int32_t bay_x = 0, bay_y = 0, bay_r = 1;
    if (has_bay) {
        const std::uint32_t side = rng.range(4u);
        const std::int32_t bdist = (usable_r * 78) / 100;
        const std::int32_t bjit = rng.signed_range(-usable_r / 4, usable_r / 4);
        if (side == 0u) { bay_x = half_w + bjit; bay_y = half_h - bdist; }
        else if (side == 1u) { bay_x = half_w + bdist; bay_y = half_h + bjit; }
        else if (side == 2u) { bay_x = half_w + bjit; bay_y = half_h + bdist; }
        else { bay_x = half_w - bdist; bay_y = half_h + bjit; }
        bay_r = std::max(10, (usable_r * (22 + static_cast<std::int32_t>(rng.range(10)))) / 100);
    }

    const std::int32_t noise_period = std::max<std::int32_t>(16, W / 5);
    std::vector<std::uint8_t> land(N, 0u);
    for (std::int32_t y = border; y < static_cast<std::int32_t>(H) - border; ++y) {
        for (std::int32_t x = border; x < static_cast<std::int32_t>(W) - border; ++x) {
            // Smooth max over lobes in fixed-point (1024 = on lobe perimeter, >1024 = inside).
            std::int32_t best = -4096;
            for (const Lobe& lb : lobes) {
                const std::int64_t dx = x - lb.cx;
                const std::int64_t dy = y - lb.cy;
                const std::int64_t norm =
                    (dx * dx * 1024) / (static_cast<std::int64_t>(lb.rx) * lb.rx) +
                    (dy * dy * 1024) / (static_cast<std::int64_t>(lb.ry) * lb.ry);
                const std::int32_t score = static_cast<std::int32_t>(1024 - norm);
                if (score > best) best = score;
            }
            if (has_bay) {
                const std::int64_t dx = x - bay_x;
                const std::int64_t dy = y - bay_y;
                const std::int64_t d2 = dx * dx + dy * dy;
                const std::int64_t r2 = static_cast<std::int64_t>(bay_r) * bay_r;
                if (d2 < r2) {
                    const std::int32_t carve = static_cast<std::int32_t>(((r2 - d2) * 900) / r2);
                    best -= carve;
                }
            }
            // Border falloff so coastline gently curves away from island bounding edge.
            const std::int32_t edge_d =
                std::min({x - border, y - border, static_cast<std::int32_t>(W) - 1 - border - x,
                          static_cast<std::int32_t>(H) - 1 - border - y});
            if (edge_d < 8) {
                best -= (8 - edge_d) * 140;
            }
            const std::int32_t warp = fbm_1024(x, y, noise_period, shape_seed) - 512;
            if (best + (warp * 68) / 100 > 0) {
                land[static_cast<std::size_t>(y) * W + x] = 1u;
            }
        }
    }

    // 2. Smooth jagged 1-tile speckles & keep ONLY the single largest connected landmass (zero
    //    awkward disconnected islets or inland cliff-craters/ponds).
    for (int pass = 0; pass < 2; ++pass) {
        std::vector<std::uint8_t> next = land;
        for (std::int32_t y = border; y < static_cast<std::int32_t>(H) - border; ++y) {
            for (std::int32_t x = border; x < static_cast<std::int32_t>(W) - border; ++x) {
                int cnt = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        cnt += land[static_cast<std::size_t>(y + dy) * W + (x + dx)];
                    }
                }
                next[static_cast<std::size_t>(y) * W + x] = (cnt >= 5) ? 1u : 0u;
            }
        }
        land = std::move(next);
    }
    // Fill any interior enclosed sea holes so we never get inland water craters.
    {
        std::vector<std::uint8_t> sea_vis(N, 0u);
        std::queue<std::uint32_t> q;
        for (std::uint16_t x = 0; x < W; ++x) {
            if (land[x] == 0u) { sea_vis[x] = 1u; q.push(x); }
            const std::uint32_t b = static_cast<std::uint32_t>(H - 1u) * W + x;
            if (land[b] == 0u) { sea_vis[b] = 1u; q.push(b); }
        }
        for (std::uint16_t y = 1; y + 1u < H; ++y) {
            const std::uint32_t l = static_cast<std::uint32_t>(y) * W;
            const std::uint32_t r = l + (W - 1u);
            if (land[l] == 0u) { sea_vis[l] = 1u; q.push(l); }
            if (land[r] == 0u) { sea_vis[r] = 1u; q.push(r); }
        }
        while (!q.empty()) {
            const std::uint32_t cur = q.front();
            q.pop();
            const std::int32_t cx = static_cast<std::int32_t>(cur % W);
            const std::int32_t cy = static_cast<std::int32_t>(cur / W);
            static constexpr std::int32_t kDx[4] = {1, -1, 0, 0};
            static constexpr std::int32_t kDy[4] = {0, 0, 1, -1};
            for (int d = 0; d < 4; ++d) {
                const std::int32_t nx = cx + kDx[d];
                const std::int32_t ny = cy + kDy[d];
                if (nx < 0 || ny < 0 || nx >= W || ny >= H) continue;
                const std::uint32_t ni = static_cast<std::uint32_t>(ny) * W + nx;
                if (land[ni] == 0u && sea_vis[ni] == 0u) {
                    sea_vis[ni] = 1u;
                    q.push(ni);
                }
            }
        }
        for (std::size_t i = 0; i < N; ++i) {
            if (land[i] == 0u && sea_vis[i] == 0u) {
                land[i] = 1u;
            }
        }
    }
    // Keep only the largest connected land component.
    {
        std::vector<std::int32_t> comp(N, -1);
        std::int32_t best_id = -1;
        std::size_t best_cnt = 0;
        std::int32_t cur_id = 0;
        std::queue<std::uint32_t> q;
        for (std::size_t i = 0; i < N; ++i) {
            if (land[i] == 0u || comp[i] >= 0) continue;
            std::size_t cnt = 0;
            comp[i] = cur_id;
            q.push(static_cast<std::uint32_t>(i));
            while (!q.empty()) {
                const std::uint32_t cur = q.front();
                q.pop();
                ++cnt;
                const std::int32_t cx = static_cast<std::int32_t>(cur % W);
                const std::int32_t cy = static_cast<std::int32_t>(cur / W);
                static constexpr std::int32_t kDx[4] = {1, -1, 0, 0};
                static constexpr std::int32_t kDy[4] = {0, 0, 1, -1};
                for (int d = 0; d < 4; ++d) {
                    const std::int32_t nx = cx + kDx[d];
                    const std::int32_t ny = cy + kDy[d];
                    if (nx < 0 || ny < 0 || nx >= W || ny >= H) continue;
                    const std::uint32_t ni = static_cast<std::uint32_t>(ny) * W + nx;
                    if (land[ni] != 0u && comp[ni] < 0) {
                        comp[ni] = cur_id;
                        q.push(ni);
                    }
                }
            }
            if (cnt > best_cnt) {
                best_cnt = cnt;
                best_id = cur_id;
            }
            ++cur_id;
        }
        if (best_id < 0 || best_cnt < 100u) {
            return std::nullopt;
        }
        for (std::size_t i = 0; i < N; ++i) {
            land[i] = (comp[i] == best_id) ? 1u : 0u;
        }
    }

    // 3. BFS distances inward (d_coast) and outward (d_sea) for Kontor-ready smooth coastline.
    std::vector<std::uint16_t> d_coast(N, 0u);
    std::vector<std::uint16_t> d_sea(N, 0u);
    {
        std::queue<std::uint32_t> q_in, q_out;
        for (std::int32_t y = 0; y < H; ++y) {
            for (std::int32_t x = 0; x < W; ++x) {
                const std::uint32_t i = static_cast<std::uint32_t>(y) * W + x;
                static constexpr std::int32_t kDx[4] = {1, -1, 0, 0};
                static constexpr std::int32_t kDy[4] = {0, 0, 1, -1};
                if (land[i] != 0u) {
                    for (int d = 0; d < 4; ++d) {
                        const std::int32_t nx = x + kDx[d], ny = y + kDy[d];
                        if (nx < 0 || ny < 0 || nx >= W || ny >= H ||
                            land[static_cast<std::size_t>(ny) * W + nx] == 0u) {
                            d_coast[i] = 1u;
                            q_in.push(i);
                            break;
                        }
                    }
                } else {
                    for (int d = 0; d < 4; ++d) {
                        const std::int32_t nx = x + kDx[d], ny = y + kDy[d];
                        if (nx >= 0 && ny >= 0 && nx < W && ny < H &&
                            land[static_cast<std::size_t>(ny) * W + nx] != 0u) {
                            d_sea[i] = 1u;
                            q_out.push(i);
                            break;
                        }
                    }
                }
            }
        }
        auto run_bfs = [&](std::queue<std::uint32_t>& q, std::vector<std::uint16_t>& dist,
                           std::uint8_t want_land, std::uint16_t cap) {
            while (!q.empty()) {
                const std::uint32_t cur = q.front();
                q.pop();
                if (dist[cur] >= cap) continue;
                const std::int32_t cx = static_cast<std::int32_t>(cur % W);
                const std::int32_t cy = static_cast<std::int32_t>(cur / W);
                static constexpr std::int32_t kDx[4] = {1, -1, 0, 0};
                static constexpr std::int32_t kDy[4] = {0, 0, 1, -1};
                for (int d = 0; d < 4; ++d) {
                    const std::int32_t nx = cx + kDx[d], ny = cy + kDy[d];
                    if (nx < 0 || ny < 0 || nx >= W || ny >= H) continue;
                    const std::uint32_t ni = static_cast<std::uint32_t>(ny) * W + nx;
                    if (land[ni] == want_land && dist[ni] == 0u) {
                        dist[ni] = static_cast<std::uint16_t>(dist[cur] + 1u);
                        q.push(ni);
                    }
                }
            }
        };
        run_bfs(q_in, d_coast, 1u, 255u);
        run_bfs(q_out, d_sea, 0u, 16u);
    }

    // 4. Base HEIGHT field: smooth Kontor-ready coast (0 -> 8 -> 16 -> 32 -> 48) + wide flat
    //    h = 48 buildable heartland!
    std::vector<std::uint8_t> height(N, 0u);
    for (std::size_t i = 0; i < N; ++i) {
        if (land[i] != 0u) {
            height[i] = (d_coast[i] <= 1u) ? 32u : 48u;
        } else {
            if (d_sea[i] == 1u) height[i] = 16u;
            else if (d_sea[i] == 2u) height[i] = 8u;
            else height[i] = 0u;
        }
    }

    // 5. Compact flank mountain massifs (far fewer interior plateaus; keeps central lowland huge!)
    //    and guaranteed mine-ready foothill OCCUR ore deposits.
    struct Mountain {
        std::int32_t cx = 0, cy = 0;
        std::int32_t rad = 10;
        std::uint8_t peak = 112;
    };
    const std::uint32_t want_ores = std::max<std::uint32_t>(
        req.min_ore_slots,
        req.starter_island ? ((W >= 256u) ? 3u : 2u) : ((W >= 320u) ? 3u : ((W >= 256u) ? 2u : 1u)));
    const std::uint32_t max_massifs =
        (W >= 320u) ? 3u : ((W >= 256u) ? 2u : ((W >= 80u) ? 1u : 0u));
    std::vector<Mountain> mountains;
    if (max_massifs > 0u) {
        // Prefer flank positions (d_coast >= 10..26) so the city-building center stays wide open.
        const std::int32_t min_sep = (W >= 256u) ? (W / 3) : (W / 4);
        for (std::uint32_t m = 0; m < max_massifs; ++m) {
            const std::int32_t mrad =
                (W >= 320u) ? rng.signed_range(16, 22)
                            : ((W >= 256u) ? rng.signed_range(13, 18)
                                           : ((W >= 128u) ? rng.signed_range(9, 13) : rng.signed_range(6, 9)));
            const std::uint16_t min_dc = static_cast<std::uint16_t>(std::max(8, mrad + 2));
            bool placed = false;
            for (int tries = 0; tries < 240; ++tries) {
                const std::int32_t cx = rng.signed_range(border + mrad, static_cast<std::int32_t>(W) - border - mrad);
                const std::int32_t cy = rng.signed_range(border + mrad, static_cast<std::int32_t>(H) - border - mrad);
                const std::uint16_t dc = d_coast[static_cast<std::size_t>(cy) * W + cx];
                if (dc < min_dc) continue;
                // Push mountains toward outer flanks on larger islands (avoid dead center).
                if (W >= 256u && tries < 160) {
                    const std::int64_t dxc = cx - half_w;
                    const std::int64_t dyc = cy - half_h;
                    const std::int64_t min_center_r = usable_r / 4;
                    if (dxc * dxc + dyc * dyc < min_center_r * min_center_r) continue;
                }
                bool too_close = false;
                for (const Mountain& other : mountains) {
                    const std::int64_t dx = cx - other.cx;
                    const std::int64_t dy = cy - other.cy;
                    if (dx * dx + dy * dy < static_cast<std::int64_t>(min_sep) * min_sep) {
                        too_close = true;
                        break;
                    }
                }
                if (too_close) continue;
                const std::uint8_t peak = (W >= 256u) ? static_cast<std::uint8_t>(112u + 16u * rng.range(3u))
                                                      : static_cast<std::uint8_t>(96u + 16u * rng.range(2u));
                mountains.push_back(Mountain{cx, cy, mrad, peak});
                placed = true;
                break;
            }
            if (!placed && m == 0u && W >= 80u) {
                // Fallback: place single compact mountain at deepest interior point.
                std::uint16_t best_dc = 0u;
                std::int32_t bx = half_w, by = half_h;
                for (std::int32_t y = border; y < static_cast<std::int32_t>(H) - border; y += 2) {
                    for (std::int32_t x = border; x < static_cast<std::int32_t>(W) - border; x += 2) {
                        const std::uint16_t dc = d_coast[static_cast<std::size_t>(y) * W + x];
                        if (dc > best_dc) { best_dc = dc; bx = x; by = y; }
                    }
                }
                if (best_dc >= 8u) {
                    mountains.push_back(Mountain{bx, by, std::min<std::int32_t>(mrad, best_dc - 3), 96u});
                }
            }
        }
    }

    // Optional single gentle scenic h=64 flank terrace on ~40% of Huge/Large islands (NEVER
    // fragmented central mesas — keeps >= 75% of land wide flat h=48!).
    if (W >= 256u && !mountains.empty() && rng.range(100u) < 40u) {
        const Mountain& anchor = mountains[0];
        const std::int32_t tx = anchor.cx + rng.signed_range(-anchor.rad, anchor.rad);
        const std::int32_t ty = anchor.cy + rng.signed_range(-anchor.rad, anchor.rad);
        const std::int32_t trad = rng.signed_range(12, 18);
        for (std::int32_t y = std::max(0, ty - trad - 4); y <= std::min(static_cast<std::int32_t>(H) - 1, ty + trad + 4); ++y) {
            for (std::int32_t x = std::max(0, tx - trad - 4); x <= std::min(static_cast<std::int32_t>(W) - 1, tx + trad + 4); ++x) {
                const std::size_t idx = static_cast<std::size_t>(y) * W + x;
                if (d_coast[idx] < 7u) continue;
                const std::int64_t dx = x - tx;
                const std::int64_t dy = y - ty;
                const std::int32_t wnoise = (value_noise_1024(x, y, 10, shape_seed ^ 0x3311ULL) - 512) / 140;
                const std::int64_t d2 = dx * dx + dy * dy;
                const std::int64_t r_in = std::max<std::int64_t>(4, trad + wnoise);
                const std::int64_t r_out = r_in + 2;
                if (d2 <= r_in * r_in) {
                    height[idx] = std::max<std::uint8_t>(height[idx], 64u);
                } else if (d2 <= r_out * r_out) {
                    height[idx] = std::max<std::uint8_t>(height[idx], 56u);
                }
            }
        }
    }

    // Stamp smooth layered mountains (48 -> 56 -> 64 -> 80 -> 96 -> peak) so Mines & Quarries
    // find crisp valid slopes around the entire foothill skirt.
    for (const Mountain& m : mountains) {
        const std::int32_t r_ext = m.rad + 4;
        for (std::int32_t y = std::max(0, m.cy - r_ext);
             y <= std::min(static_cast<std::int32_t>(H) - 1, m.cy + r_ext); ++y) {
            for (std::int32_t x = std::max(0, m.cx - r_ext);
                 x <= std::min(static_cast<std::int32_t>(W) - 1, m.cx + r_ext); ++x) {
                const std::size_t idx = static_cast<std::size_t>(y) * W + x;
                if (d_coast[idx] < 5u) continue;
                const std::int64_t dx = x - m.cx;
                const std::int64_t dy = y - m.cy;
                const std::int32_t ridge =
                    (value_noise_1024(x, y, 8, shape_seed ^ (static_cast<std::uint64_t>(m.cx) * 131ULL)) - 512) /
                    128;
                const std::int64_t eff_r = std::max<std::int64_t>(5, m.rad + ridge);
                const std::int64_t d2 = dx * dx + dy * dy;
                if (d2 >= eff_r * eff_r) continue;
                // Smooth radial rise in integer fixed point (0..1024).
                const std::int64_t t = 1024 - (d2 * 1024) / (eff_r * eff_r);
                const std::int64_t add = (t * static_cast<std::int64_t>(m.peak - 48u)) / 1024;
                // Quantize gently to 8-unit steps so foothills have clean mine-friendly slopes.
                const std::uint8_t mh = static_cast<std::uint8_t>(
                    std::min<std::int64_t>(160, 48 + ((add + 4) / 8) * 8));
                if (mh > height[idx]) {
                    height[idx] = mh;
                }
            }
        }
    }

    // 6. Place verified OCCUR ore deposits on foothill mountain slopes (h in 64..96 near h == 48).
    std::vector<OreEntry> ores;
    if (!mountains.empty() && want_ores > 0u) {
        std::vector<std::pair<std::int32_t, std::int32_t>> slope_cands;
        for (const Mountain& m : mountains) {
            const std::int32_t sr = m.rad + 2;
            for (std::int32_t y = std::max(border, m.cy - sr);
                 y <= std::min(static_cast<std::int32_t>(H) - border, m.cy + sr); y += 2) {
                for (std::int32_t x = std::max(border, m.cx - sr);
                     x <= std::min(static_cast<std::int32_t>(W) - border, m.cx + sr); x += 2) {
                    const std::uint8_t ch = height[static_cast<std::size_t>(y) * W + x];
                    if (ch < 64u || ch > 96u) continue;
                    // Check adjacent lowland access within 4 tiles so player can build a mine.
                    bool near_flat = false;
                    for (int dy = -4; dy <= 4 && !near_flat; dy += 2) {
                        for (int dx = -4; dx <= 4; dx += 2) {
                            const std::int32_t nx = x + dx, ny = y + dy;
                            if (nx >= 0 && ny >= 0 && nx < W && ny < H &&
                                height[static_cast<std::size_t>(ny) * W + nx] == 48u) {
                                near_flat = true;
                                break;
                            }
                        }
                    }
                    if (near_flat) {
                        slope_cands.emplace_back(x, y);
                    }
                }
            }
        }
        // Deterministically shuffle candidates and pick well-spaced ore sites.
        for (std::size_t i = slope_cands.size(); i > 1u; --i) {
            const std::size_t j = rng.range(static_cast<std::uint32_t>(i));
            std::swap(slope_cands[i - 1u], slope_cands[j]);
        }
        const std::uint32_t target_ores =
            std::min<std::uint32_t>(std::max(want_ores, static_cast<std::uint32_t>(mountains.size())),
                                    (W >= 320u) ? 5u : ((W >= 256u) ? 4u : 2u));
        for (const auto& [ox, oy] : slope_cands) {
            if (ores.size() >= target_ores) break;
            bool ok = true;
            for (const OreEntry& prev : ores) {
                const std::int64_t dx = ox - prev.x;
                const std::int64_t dy = oy - prev.y;
                if (dx * dx + dy * dy < 100) {
                    ok = false;
                    break;
                }
            }
            if (!ok) continue;
            ores.push_back(OreEntry{static_cast<std::uint16_t>(ox), static_cast<std::uint16_t>(oy),
                                    height[static_cast<std::size_t>(oy) * W + ox],
                                    req.default_ore_type,
                                    static_cast<std::uint16_t>(350u + rng.range(250u))});
        }
    }

    // 7. Authentic flowing river (FLUESSE: 2701 stream + 2702 waterfall + 2703 mouth) on medium,
    //    large, and huge non-polar islands! Preserves OPEN1503's shimmering GPU river water.
    std::vector<PlacedItem> river_items;
    std::vector<std::uint8_t> river_clear(N, 0u); // keep trees/rocks clear of river corridor
    std::set<std::uint32_t> used_origins;
    const sim::BuildingType* bt_river = types.find(sim::TypeId{2701u});
    const sim::BuildingType* bt_fall = types.find(sim::TypeId{2702u});
    const sim::BuildingType* bt_mouth = types.find(sim::TypeId{2703u});
    const bool want_river = req.prefer_river && climate != 0u && W >= 128u &&
                            bt_river != nullptr && bt_fall != nullptr && bt_mouth != nullptr &&
                            (W >= 256u || rng.range(100u) < 80u);
    if (want_river) {
        // Choose a clean spring point on flat h=48 lowland near a mountain foothill (or inland)
        // with a direct, mountain-free corridor to the coast in one cardinal direction.
        static constexpr std::int32_t kDirX[4] = {0, 1, 0, -1}; // matches cascade.cpp axis rot 0..3
        static constexpr std::int32_t kDirY[4] = {1, 0, -1, 0};
        struct RiverPlan {
            std::int32_t sx = 0, sy = 0;
            std::uint8_t dir = 0;
            std::int32_t length = 0;
        };
        std::optional<RiverPlan> best_plan;
        for (int attempt = 0; attempt < 96; ++attempt) {
            std::int32_t sx = 0, sy = 0;
            if (!mountains.empty() && attempt < 64) {
                const Mountain& m = mountains[attempt % mountains.size()];
                const std::int32_t ang_dx = rng.signed_range(-m.rad - 5, m.rad + 5);
                const std::int32_t ang_dy = rng.signed_range(-m.rad - 5, m.rad + 5);
                sx = std::clamp(m.cx + ang_dx, border + 8, static_cast<std::int32_t>(W) - border - 8);
                sy = std::clamp(m.cy + ang_dy, border + 8, static_cast<std::int32_t>(H) - border - 8);
            } else {
                sx = rng.signed_range(border + 14, static_cast<std::int32_t>(W) - border - 14);
                sy = rng.signed_range(border + 14, static_cast<std::int32_t>(H) - border - 14);
            }
            const std::size_t si = static_cast<std::size_t>(sy) * W + sx;
            if (height[si] != 48u || d_coast[si] < 16u) continue;
            // Test all 4 outflow directions for a clean flat corridor to the sea.
            for (std::uint8_t dir = 0; dir < 4u; ++dir) {
                const std::int32_t dx = kDirX[dir];
                const std::int32_t dy = kDirY[dir];
                std::int32_t px = sx, py = sy;
                std::int32_t steps = 0;
                bool clean = true;
                bool hit_coast = false;
                const std::int32_t max_len = (W >= 320u) ? 140 : ((W >= 256u) ? 110 : 65);
                while (steps < max_len) {
                    px += dx;
                    py += dy;
                    ++steps;
                    if (px < 6 || py < 6 || px + 6 >= W || py + 6 >= H) {
                        clean = false;
                        break;
                    }
                    const std::size_t pi = static_cast<std::size_t>(py) * W + px;
                    if (land[pi] == 0u) {
                        hit_coast = true;
                        break;
                    }
                    if (height[pi] > 48u) {
                        clean = false;
                        break;
                    }
                    // Also require 4-tile side clearance from mountains/hills.
                    const std::int32_t perp_x = -dy, perp_y = dx;
                    for (int s = -4; s <= 4; ++s) {
                        const std::int32_t nx = px + perp_x * s;
                        const std::int32_t ny = py + perp_y * s;
                        if (nx >= 0 && ny >= 0 && nx < W && ny < H &&
                            height[static_cast<std::size_t>(ny) * W + nx] > 48u) {
                            clean = false;
                            break;
                        }
                    }
                    if (!clean) break;
                }
                const std::int32_t min_len = (W >= 256u) ? 28 : 16;
                if (clean && hit_coast && steps >= min_len) {
                    if (!best_plan || steps > best_plan->length) {
                        best_plan = RiverPlan{sx, sy, dir, steps};
                    }
                }
            }
        }

        if (best_plan) {
            const std::int32_t dx = kDirX[best_plan->dir];
            const std::int32_t dy = kDirY[best_plan->dir];
            const std::int32_t px_dir = -dy;
            const std::int32_t py_dir = dx;
            const std::uint8_t r_rot = best_plan->dir;

            // Trace smoothly meandering centerline from spring to sea.
            std::vector<std::pair<std::int32_t, std::int32_t>> path;
            path.reserve(static_cast<std::size_t>(best_plan->length) + 8u);
            std::int32_t lateral = 0;
            const std::int32_t phase_off = static_cast<std::int32_t>(rng.range(32u));
            const std::int32_t max_amp = (W >= 256u) ? 5 : 3;
            for (std::int32_t step = 0; step <= best_plan->length + 4; ++step) {
                // Smooth gentle triangle-wave meander damped to 0 at spring and mouth.
                const std::int32_t ramp_in = std::min<std::int32_t>(step, 6);
                const std::int32_t ramp_out =
                    std::min<std::int32_t>(std::max<std::int32_t>(0, best_plan->length - step), 6);
                const std::int32_t env = std::min(ramp_in, ramp_out);
                const std::int32_t cyc = ((step + phase_off) % 24);
                const std::int32_t tri = (cyc < 12) ? (cyc - 6) : (18 - cyc); // -6..+6
                const std::int32_t want_lat = (tri * max_amp * env) / (6 * 6);
                if (want_lat > lateral) ++lateral;
                else if (want_lat < lateral) --lateral;
                const std::int32_t cx = best_plan->sx + dx * step + px_dir * lateral;
                const std::int32_t cy = best_plan->sy + dy * step + py_dir * lateral;
                if (cx < 4 || cy < 4 || cx + 4 >= W || cy + 4 >= H) break;
                // Keep away from mountains if lateral meander drifts near one.
                if (height[static_cast<std::size_t>(cy) * W + cx] > 48u) {
                    lateral = 0;
                }
                const std::int32_t fx = best_plan->sx + dx * step + px_dir * lateral;
                const std::int32_t fy = best_plan->sy + dy * step + py_dir * lateral;
                path.emplace_back(fx, fy);
                if (land[static_cast<std::size_t>(fy) * W + fx] == 0u) {
                    break;
                }
            }

            const auto [rfw, rfh] = sim::footprint(*bt_river, r_rot);
            const auto [ffw, ffh] = sim::footprint(*bt_fall, r_rot);
            const auto [mfw, mfh] = sim::footprint(*bt_mouth, r_rot);
            auto try_add_water = [&](std::int32_t ox, std::int32_t oy, std::uint16_t aid,
                                     std::uint8_t rot, std::uint8_t z, std::uint32_t fw,
                                     std::uint32_t fh) {
                if (ox < 1 || oy < 1 || ox + static_cast<std::int32_t>(fw) + 1 >= W ||
                    oy + static_cast<std::int32_t>(fh) + 1 >= H) {
                    return;
                }
                const std::uint32_t orig = static_cast<std::uint32_t>(oy) * W + ox;
                if (!used_origins.insert(orig).second) return;
                river_items.push_back(PlacedItem{static_cast<std::uint16_t>(ox),
                                                 static_cast<std::uint16_t>(oy), aid, rot, z, 0u});
            };

            for (std::size_t pi = 0; pi < path.size(); ++pi) {
                const auto [cx, cy] = path[pi];
                const std::size_t ci = static_cast<std::size_t>(cy) * W + cx;
                const bool is_end_sea = (land[ci] == 0u);
                const bool is_coast_drop = !is_end_sea && d_coast[ci] <= 2u;

                // Mark vegetation clear zone around river so banks stay clean & visible.
                for (int oy = -4; oy <= 4; ++oy) {
                    for (int ox = -4; ox <= 4; ++ox) {
                        const std::int32_t nx = cx + ox, ny = cy + oy;
                        if (nx >= 0 && ny >= 0 && nx < W && ny < H) {
                            river_clear[static_cast<std::size_t>(ny) * W + nx] = 1u;
                        }
                    }
                }

                if (is_end_sea) {
                    // River mouth (2703) right at sea entry.
                    try_add_water(cx - static_cast<std::int32_t>(mfw / 2u),
                                  cy - static_cast<std::int32_t>(mfh / 2u), 2703u, r_rot, 0u, mfw,
                                  mfh);
                    break;
                }
                if (is_coast_drop) {
                    // Gently carve coastal mouth lip & place oriented 2702 waterfall (h = 16).
                    for (int oy = -1; oy <= 1; ++oy) {
                        for (int ox = -1; ox <= 1; ++ox) {
                            const std::int32_t nx = cx + ox, ny = cy + oy;
                            if (nx >= 0 && ny >= 0 && nx < W && ny < H) {
                                const std::size_t ni = static_cast<std::size_t>(ny) * W + nx;
                                if (height[ni] > 24u) height[ni] = 24u;
                            }
                        }
                    }
                    try_add_water(cx - static_cast<std::int32_t>(ffw / 2u),
                                  cy - static_cast<std::int32_t>(ffh / 2u), 2702u, r_rot, 16u, ffw,
                                  ffh);
                    continue;
                }

                // Carve smooth riverbed trough into h=48 lowland (center=32..34, bank=42).
                for (int oy = -2; oy <= 2; ++oy) {
                    for (int ox = -2; ox <= 2; ++ox) {
                        const std::int32_t nx = cx + ox, ny = cy + oy;
                        if (nx < 0 || ny < 0 || nx >= W || ny >= H) continue;
                        const std::size_t ni = static_cast<std::size_t>(ny) * W + nx;
                        if (height[ni] > 48u || d_coast[ni] <= 1u) continue;
                        const int dist2 = ox * ox + oy * oy;
                        if (dist2 <= 1) {
                            height[ni] = std::min<std::uint8_t>(height[ni], 34u);
                        } else if (dist2 <= 4) {
                            height[ni] = std::min<std::uint8_t>(height[ni], 42u);
                        }
                    }
                }

                // Stamp connected 2701 river pieces every 2 tiles so IslandWater forms a seamless stream.
                if (pi % 2u == 0u) {
                    try_add_water(cx - static_cast<std::int32_t>(rfw / 2u),
                                  cy - static_cast<std::int32_t>(rfh / 2u), 2701u,
                                  static_cast<std::uint8_t>(r_rot & 1u), 32u, rfw, rfh);
                }
            }
        }
    }

    // 8. Paint authentic GFXID textures (from extracted climate palette) + FRUCHTBAR fertility!
    std::vector<std::uint16_t> gfx(N, 0u);
    std::vector<std::uint8_t> fertility(N, 0u);
    const std::uint16_t fb_cell = pal.flat_main.front();
    for (std::int32_t y = 0; y < H; ++y) {
        for (std::int32_t x = 0; x < W; ++x) {
            const std::size_t i = static_cast<std::size_t>(y) * W + x;
            const std::uint8_t h = height[i];
            const std::uint8_t rot = static_cast<std::uint8_t>(hash2d(x, y, meadow_seed) & 3u);
            if (land[i] == 0u && d_sea[i] == 0u) {
                gfx[i] = 0u; // deep open ocean
                fertility[i] = 0u;
            } else if (h <= 20u) {
                gfx[i] = pick_cell(pal.shallow, hash2d(x / 4, y / 4, meadow_seed), rot, fb_cell);
                fertility[i] = 0u;
            } else if (h < 48u) {
                if (river_clear[i] != 0u && d_coast[i] >= 3u) {
                    // Inland riverbed & green riverbanks use meadow/beach blend.
                    gfx[i] = pick_cell(pal.beach, 0u, rot, fb_cell);
                    fertility[i] = (h >= 40u) ? 8u : 0u;
                } else {
                    gfx[i] = pick_cell(pal.beach, hash2d(x / 3, y / 3, meadow_seed), rot, fb_cell);
                    fertility[i] = (h >= 32u) ? 6u : 0u;
                }
            } else if (h == 48u) {
                const std::int32_t patch = value_noise_1024(x, y, 18, meadow_seed);
                const std::uint32_t pick =
                    (pal.flat_main.size() >= 2u && patch > 580) ? 1u : 0u;
                gfx[i] = pick_cell(pal.flat_main, pick, rot, fb_cell);
                fertility[i] = (d_coast[i] >= 3u) ? 10u : 9u;
            } else if (h <= 64u) {
                gfx[i] = pick_cell(pal.terrace, hash2d(x / 6, y / 6, meadow_seed), rot, fb_cell);
                fertility[i] = (h == 64u) ? 8u : 6u;
            } else if (h <= 104u) {
                gfx[i] = pick_cell(pal.rock_low, hash2d(x / 4, y / 4, meadow_seed), rot, fb_cell);
                fertility[i] = 0u;
            } else {
                gfx[i] = pick_cell(pal.rock_high, hash2d(x / 4, y / 4, meadow_seed), rot, fb_cell);
                fertility[i] = 0u;
            }
        }
    }

    // 9. Natural clumped forests, light meadow flora, and mountain rocks in GELAENDE.
    //    Keeps ~60-65% of flat lowland sunlit and open for effortless town building while forming
    //    lush woodland groves (~30-35%) for Foresters, Hunters, and Wildlife!
    std::vector<PlacedItem> gel_items;
    gel_items.reserve(N / 5u);
    const std::int32_t grove_period = (W >= 256u) ? 26 : 16;
    const std::int32_t forest_thresh = (climate == 4u) ? 500 : ((climate == 5u || climate == 0u) ? 670 : 575);
    for (std::int32_t y = 2; y + 2 < H; ++y) {
        for (std::int32_t x = 2; x + 2 < W; ++x) {
            const std::size_t i = static_cast<std::size_t>(y) * W + x;
            if (land[i] == 0u || river_clear[i] != 0u) continue;
            const std::uint32_t orig = static_cast<std::uint32_t>(i);
            if (used_origins.find(orig) != used_origins.end()) continue;
            const std::uint8_t h = height[i];
            const std::uint32_t rh = hash2d(x, y, forest_seed);
            if (h == 48u && d_coast[i] >= 3u) {
                const std::int32_t grove = fbm_1024(x, y, grove_period, forest_seed);
                if (grove > forest_thresh && !pal.trees.empty()) {
                    // Dense woodland inside grove core, looser feathered edge.
                    const std::uint32_t density =
                        (grove > forest_thresh + 90) ? 720u : 420u;
                    if (rh < density) {
                        const std::uint16_t tid = pal.trees[(rh >> 3) % pal.trees.size()];
                        used_origins.insert(orig);
                        gel_items.push_back(PlacedItem{static_cast<std::uint16_t>(x),
                                                       static_cast<std::uint16_t>(y), tid,
                                                       static_cast<std::uint8_t>(rh & 3u), h, 0u});
                    }
                } else if (!pal.flora.empty() && rh < 72u) {
                    const std::uint16_t fid = pal.flora[(rh >> 3) % pal.flora.size()];
                    used_origins.insert(orig);
                    gel_items.push_back(PlacedItem{static_cast<std::uint16_t>(x),
                                                   static_cast<std::uint16_t>(y), fid,
                                                   static_cast<std::uint8_t>(rh & 3u), h, 0u});
                }
            } else if (h >= 72u && h <= 128u && !pal.rocks.empty() && rh < 110u) {
                const std::uint16_t rid = pal.rocks[(rh >> 3) % pal.rocks.size()];
                used_origins.insert(orig);
                gel_items.push_back(PlacedItem{static_cast<std::uint16_t>(x),
                                               static_cast<std::uint16_t>(y), rid,
                                               static_cast<std::uint8_t>(rh & 3u), h, 0u});
            }
        }
    }

    // 10. Serialize complete valid INSEL5 chunk buffer (ANNO -> INSEL5).
    std::vector<std::uint8_t> insel5_payload;
    insel5_payload.reserve(N * 4u + 8192u);
    // 12-byte INSEL5 head: x=0, y=0, width=W, height=H, number=0.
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

    // INFO (12 bytes): [climate, 0, 0, 0, ore_slots, 0, ...]
    std::array<std::uint8_t, 12> info_bytes{};
    info_bytes[0] = climate;
    info_bytes[4] = static_cast<std::uint8_t>(std::min<std::size_t>(ores.size(), 255u));
    write_leaf("INFO", info_bytes);

    // HEIGHT 32x32 blocks
    const auto h_blocks = formats::insel::encode_blocks(height, W, H, 1u);
    for (const auto& blk : h_blocks) {
        write_leaf("HEIGHT", blk);
    }

    // GFXID 32x32 blocks (little-endian u16 per tile)
    std::vector<std::uint8_t> gfx_raw(N * 2u);
    for (std::size_t i = 0; i < N; ++i) {
        gfx_raw[i * 2u] = static_cast<std::uint8_t>(gfx[i] & 0xFFu);
        gfx_raw[i * 2u + 1u] = static_cast<std::uint8_t>((gfx[i] >> 8) & 0xFFu);
    }
    const auto g_blocks = formats::insel::encode_blocks(gfx_raw, W, H, 2u);
    for (const auto& blk : g_blocks) {
        write_leaf("GFXID", blk);
    }

    // FRUCHTBAR (1 byte per tile)
    write_leaf("FRUCHTBAR", fertility);

    // GELAENDE & FLUESSE 32x32 object blocks
    append_object_blocks(gel_items, W, H, "GELAENDE", insel5_payload);
    append_object_blocks(river_items, W, H, "FLUESSE", insel5_payload);

    // OCCUR: 24-byte ENTRY2 ore deposits
    if (!ores.empty()) {
        std::vector<std::uint8_t> occ;
        occ.reserve(ores.size() * 32u);
        for (const OreEntry& oe : ores) {
            static constexpr std::array<std::uint8_t, 6> kTag = {'E', 'N', 'T', 'R', 'Y', '2'};
            occ.insert(occ.end(), kTag.begin(), kTag.end());
            push_u16_le(occ, 24u);
            push_u32_le(occ, (oe.type & 0x0FFFu) << 14);
            push_u32_le(occ, std::bit_cast<std::uint32_t>(static_cast<float>(oe.x)));
            push_u32_le(occ, std::bit_cast<std::uint32_t>(static_cast<float>(oe.y)));
            push_u32_le(occ, std::bit_cast<std::uint32_t>(static_cast<float>(oe.height) * 0.25f));
            push_u16_le(occ, oe.amount);
            push_u16_le(occ, 0u);
            push_u32_le(occ, 0u); // discovery mask = 0
        }
        write_leaf("OCCUR", occ);
    }

    // Wrap INSEL5 inside root ANNO container.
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
