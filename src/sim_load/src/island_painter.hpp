// The painter: builds an island out of small pieces of the player's own original islands.
//
// Every cell of the canvas belongs to a "placement" = (original island, offset). A piece carries
// all layers of its cells together: heights, ground, fertility, trees, rocks, ores. Pieces are
// chosen by how well they fit a guide (what the geology and ecology want there) and what is already
// painted, and joined along a minimum cut, whose cost is the visible seam: jumps in height, colour
// mismatch of the ground pictures along the tile edge, and rocks or river pieces cut in two.
//
// Every peer of a multiplayer game builds its islands itself, so the result may depend on nothing
// but the seed and the game's files: integers only, and no order that a container leaves open.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif

#include <anno/formats/file.hpp>
#include <anno/formats/tex.hpp>
#include <anno/sim/hunting.hpp>
#include <anno/sim/types.hpp>

#include "island_pieces.hpp"

namespace anno::sim_load::paint {

using i32 = std::int32_t;
using i64 = std::int64_t;
using u8 = std::uint8_t;
using u16 = std::uint16_t;

/// Index of a container from the signed arithmetic of map coordinates.
constexpr std::size_t z(i32 i) {
    return static_cast<std::size_t>(i);
}

// ---------------------------------------------------------------- ground pictures

/// Mean colours of every ground cell a GFXID can show.
struct GroundColours {
    /// Along the four edges (right, down, left, up), 3 samples of 3 bytes each, the rest is 0.
    using Edge = std::array<u8, 16>;
    std::vector<std::array<Edge, 4>> edge = std::vector<std::array<Edge, 4>>(65536);
    std::vector<std::array<u8, 3>> mean = std::vector<std::array<u8, 3>>(65536);

    static std::optional<GroundColours> load(const std::filesystem::path& felder_tex) {
        const auto buf = formats::read_file(felder_tex);
        if (!buf)
            return std::nullopt;
        const auto tf = formats::tex::TexFile::parse(formats::Bytes(*buf));
        if (!tf.ok())
            return std::nullopt;
        GroundColours g;
        for (const auto& t : tf.value().textures) {
            const auto px = t.decode();
            const auto* pal = tf.value().palette(t.head.palette_id);
            if (!px.ok() || pal == nullptr || t.id > 255 || t.head.width != 256 ||
                t.head.height != 256) {
                continue;
            }
            const auto rgb = [&](i32 x, i32 y) {
                return pal->rgb(px.value()[z(y) * 256 + z(x)].value_or(0));
            };
            constexpr i32 S = 42; // a ground cell is 256 / 6 pixels
            for (i32 v = 0; v < 6; ++v)
                for (i32 u = 0; u < 6; ++u) {
                    const i32 cx = u * 256 / 6, cy = v * 256 / 6;
                    for (i32 r = 0; r < 4; ++r) {
                        const std::size_t id = t.id << 8 | z(u) << 5 | z(v) << 2 | z(r);
                        // tile-local pixel (x right, y down) -> texture, for quarter turn r
                        const auto at = [&](i32 x, i32 y) {
                            const i32 tu = r == 0 ? x : r == 1 ? S - 1 - y : r == 2 ? S - 1 - x : y;
                            const i32 tv = r == 0 ? y : r == 1 ? x : r == 2 ? S - 1 - y : S - 1 - x;
                            return rgb(cx + tu, cy + tv);
                        };
                        const auto box = [&](i32 x0, i32 y0, i32 w, i32 h, u8* out) {
                            i32 s[3] = {0, 0, 0};
                            for (i32 y = y0; y < y0 + h; ++y)
                                for (i32 x = x0; x < x0 + w; ++x) {
                                    const auto c = at(x, y);
                                    for (std::size_t k = 0; k < 3; ++k)
                                        s[k] += c[k];
                                }
                            for (std::size_t k = 0; k < 3; ++k)
                                out[k] = u8(s[k] / (w * h));
                        };
                        auto& e = g.edge[id];
                        for (i32 k = 0; k < 3; ++k) {
                            box(S - 8, k * 14, 8, 14, e[0].data() + k * 3);
                            box(k * 14, S - 8, 14, 8, e[1].data() + k * 3);
                            box(0, k * 14, 8, 14, e[2].data() + k * 3);
                            box(k * 14, 0, 14, 8, e[3].data() + k * 3);
                        }
                        box(0, 0, S, S, g.mean[id].data());
                    }
                }
        }
        return g;
    }

    /// Sum of the differences along an edge.
    static i32 difference(const Edge& a, const Edge& b) {
#if defined(_M_X64) || defined(__SSE2__)
        const __m128i d = _mm_sad_epu8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(a.data())),
                                       _mm_loadu_si128(reinterpret_cast<const __m128i*>(b.data())));
        return _mm_cvtsi128_si32(d) + _mm_extract_epi16(d, 4);
#else
        i32 d = 0;
        for (std::size_t k = 0; k < 9; ++k)
            d += std::abs(i32(a[k]) - i32(b[k]));
        return d;
#endif
    }
};

// ---------------------------------------------------------------- features

/// What a cell is like: compared between the guide and the originals.
struct Feat {
    std::int8_t coast = 15; ///< cells to the coast line, positive on land, clamped to -15..15
    std::int8_t mtn = 9; ///< 0..9 cells to the next mountain; negative inside (steps of 16 units)
    u8 river = 7;        ///< 0..7 cells to the next inland low ground
    u8 veg = 0;          ///< percent of cells with a tree around
    u8 barren = 0;       ///< percent of cells with poor soil around
    u8 pasture = 0;      ///< percent of cells with grass objects around
};

/// Chamfer distance (cells * 5) from every cell to the nearest cell where `in` is set.
inline std::vector<i32> chamfer(const std::vector<u8>& in, i32 w) {
    const i32 h = i32(in.size()) / w;
    std::vector<i32> d(in.size(), 100000);
    for (std::size_t i = 0; i < in.size(); ++i)
        if (in[i])
            d[i] = 0;
    const auto rel = [&](i32 i, i32 x, i32 y, i32 c) {
        if (x >= 0 && y >= 0 && x < w && y < h)
            d[z(i)] = std::min(d[z(i)], d[z(y * w + x)] + c);
    };
    for (i32 y = 0; y < h; ++y)
        for (i32 x = 0; x < w; ++x) {
            const i32 i = y * w + x;
            rel(i, x - 1, y, 5);
            rel(i, x, y - 1, 5);
            rel(i, x - 1, y - 1, 7);
            rel(i, x + 1, y - 1, 7);
        }
    for (i32 y = h - 1; y >= 0; --y)
        for (i32 x = w - 1; x >= 0; --x) {
            const i32 i = y * w + x;
            rel(i, x + 1, y, 5);
            rel(i, x, y + 1, 5);
            rel(i, x + 1, y + 1, 7);
            rel(i, x - 1, y + 1, 7);
        }
    return d;
}

/// Percent of the cells with `v` set in the (2r+1)^2 box around every cell.
inline std::vector<i32> box_percent(const std::vector<u8>& v, i32 w, i32 r) {
    const i32 h = i32(v.size()) / w;
    std::vector<i32> s(z(w + 1) * z(h + 1), 0), out(v.size());
    for (i32 y = 0; y < h; ++y)
        for (i32 x = 0; x < w; ++x)
            s[z((y + 1) * (w + 1) + x + 1)] = i32(v[z(y * w + x)]) + s[z(y * (w + 1) + x + 1)] +
                                              s[z((y + 1) * (w + 1) + x)] - s[z(y * (w + 1) + x)];
    for (i32 y = 0; y < h; ++y)
        for (i32 x = 0; x < w; ++x) {
            const i32 x0 = std::max(0, x - r), y0 = std::max(0, y - r);
            const i32 x1 = std::min(w, x + r + 1), y1 = std::min(h, y + r + 1);
            const i32 t = s[z(y1 * (w + 1) + x1)] - s[z(y0 * (w + 1) + x1)] -
                          s[z(y1 * (w + 1) + x0)] + s[z(y0 * (w + 1) + x0)];
            out[z(y * w + x)] = t * 100 / ((x1 - x0) * (y1 - y0));
        }
    return out;
}

inline std::vector<std::int8_t> coast_distance(const std::vector<u8>& land, i32 w) {
    std::vector<u8> sea(land.size());
    for (std::size_t i = 0; i < land.size(); ++i)
        sea[i] = !land[i];
    const auto a = chamfer(sea, w), b = chamfer(land, w);
    std::vector<std::int8_t> out(land.size());
    for (std::size_t i = 0; i < land.size(); ++i)
        out[i] = std::int8_t(std::clamp(land[i] ? (a[i] + 2) / 5 : -((b[i] + 2) / 5) + 1, -15, 15));
    return out;
}

/// The highest top of a hill that is no mountain: in the originals, only higher ones carry rocks.
constexpr u8 hill_top(u8 climate) {
    return climate == 1 || climate == 2 ? 112 : 80;
}

/// Building land on which nothing grows.
constexpr bool barren_ground(i32 height, u8 fertility) {
    return height == 48 && (fertility & 15) < 5;
}

// ---------------------------------------------------------------- the originals

/// What the seam to a neighbour needs to know of a cell.
struct Skin {
    std::array<u8, 4> h{}; ///< height of its corners: own, right, below, below right
    u16 ground = 0;        ///< GFXID
    u8 bound = 0; ///< an object spans this cell and the one 1 right, 2 below, 4 left, 8 above
    u8 fertility = 0;
};

/// What a cell is like, with its height and colour.
struct Look {
    Feat f;
    std::array<u8, 3> colour{};
    u8 h = 0;
};

struct Massif {
    i32 src = 0, x0 = 0, y0 = 0, w = 0, h = 0, area = 0, ores = 0;
    i32 bare = 0;          ///< its largest patch of building land on which nothing grows
    bool borrowed = false; ///< from a sister climate
    std::vector<u8> cells; ///< w * h, the cells that belong to it (rock, slopes, a rim of 2)
};

/// One original island, or its twin turned by 180 degrees.
struct Source {
    i32 w = 0;
    std::vector<Skin> skins; ///< (w + 1)^2: one more row above and column to the left
    /// w * w. Cells whose x and y are the same modulo 4 lie together, because the search for a
    /// piece compares every fourth cell.
    std::vector<Look> looks;
    std::vector<PlacedItem> gel, wat; ///< sorted by cell
    std::vector<LoadedScpTemplate::OreRec> ores;
    std::vector<Massif> massifs;
    std::array<std::vector<i32>, 16> spots; ///< cells by distance to the coast (0 = and seaward)
    std::vector<i32> river_spots;           ///< cells of river beds

    [[nodiscard]] std::size_t look_index(i32 x, i32 y) const {
        const i32 q = w / 4;
        return z(((y & 3) * 4 + (x & 3)) * q * q + (y >> 2) * q + (x >> 2));
    }
    [[nodiscard]] const Look& look(i32 cell) const { return looks[look_index(cell % w, cell / w)]; }
    [[nodiscard]] const Skin& skin(i32 cell) const {
        return skins[z((cell / w + 1) * (w + 1) + cell % w + 1)];
    }
    [[nodiscard]] bool barren(i32 cell) const {
        return barren_ground(skin(cell).h[0], skin(cell).fertility);
    }
};

/// The items on a cell, of a list sorted by cell.
inline auto items_on(const std::vector<PlacedItem>& v, i32 x, i32 y) {
    const auto before = [](const PlacedItem& a, std::pair<i32, i32> b) {
        return std::pair{i32(a.y), i32(a.x)} < b;
    };
    return std::pair{std::lower_bound(v.begin(), v.end(), std::pair{y, x}, before),
                     std::lower_bound(v.begin(), v.end(), std::pair{y, x + 1}, before)};
}

/// `narrow`: southern rivers, one vertex wide, their bed goes up and down.
inline Source make_source(const LoadedScpTemplate& t, bool half_turn, bool narrow,
                          const sim::TypeRegistry& types, const GroundColours& gc) {
    TurnedIsland isl = turned_island(t, half_turn, types);
    Source s;
    s.w = t.width;
    const i32 w = s.w, n = w * w;
    const auto& H = isl.heights;
    const auto& F = isl.fertility;
    s.gel = std::move(isl.gelaende);
    s.wat = std::move(isl.water);
    s.ores = std::move(isl.ores);
    std::vector<u8> bind(z(n), 0), tree(z(n), 0), grass(z(n), 0);
    for (auto* items : {&s.gel, &s.wat}) {
        std::erase_if(*items, [&](const PlacedItem& p) { return p.x >= w || p.y >= w; });
        std::stable_sort(items->begin(), items->end(),
                         [](const PlacedItem& a, const PlacedItem& b) {
                             return std::pair{a.y, a.x} < std::pair{b.y, b.x};
                         });
        for (const auto& p : *items) {
            const auto [fw, fh] = object_footprint(types, p.anlage, p.rotation);
            if (fw * fh == 1 || p.anlage == 2708)
                continue;
            for (i32 y = p.y; y < std::min(p.y + fh, w); ++y)
                for (i32 x = p.x; x < std::min(p.x + fw, w); ++x) {
                    if (x + 1 < p.x + fw)
                        bind[z(y * w + x)] |= 1;
                    if (y + 1 < p.y + fh)
                        bind[z(y * w + x)] |= 2;
                }
        }
    }
    for (const auto& p : s.gel) {
        const auto* bt = types.find(sim::TypeId{p.anlage});
        if (bt == nullptr)
            continue;
        const std::size_t i = z(p.y * w + p.x);
        if (sim::is_hunt_tree(*bt, &types))
            tree[i] = 1;
        if (!bt->output_goods.empty() && bt->output_goods[0] == 69u)
            grass[i] = 1;
    }
    std::vector<u8> land(z(n)), hi(z(n)), low(z(n)), poor(z(n));
    for (std::size_t k = 0; k < z(n); ++k) {
        land[k] = H[k] >= 32;
        hi[k] = H[k] > 50;
        poor[k] = barren_ground(H[k], F[k]);
    }
    const auto coast = coast_distance(land, w);
    for (std::size_t k = 0; k < z(n); ++k)
        low[k] = H[k] < 44 && coast[k] >= 4;
    const auto dm = chamfer(hi, w), dr = chamfer(low, w);
    const auto veg = box_percent(tree, w, 4), pas = box_percent(grass, w, 4),
               bar = box_percent(poor, w, 2);
    s.looks.resize(z(n));
    for (i32 y = 0; y < w; ++y)
        for (i32 x = 0; x < w; ++x) {
            const std::size_t k = z(y * w + x);
            Look& l = s.looks[s.look_index(x, y)];
            l.f.coast = coast[k];
            l.f.mtn =
                hi[k] ? std::int8_t(-1 - (H[k] - 48) / 16) : std::int8_t(std::min(9, dm[k] / 5));
            l.f.river = u8(std::min(7, dr[k] / 5));
            l.f.veg = u8(veg[k]);
            l.f.barren = u8(bar[k]);
            l.f.pasture = u8(pas[k]);
            l.colour = gc.mean[isl.gfx[k]];
            l.h = H[k];
        }
    s.skins.resize(z((w + 1) * (w + 1)));
    for (i32 y = -1; y < w; ++y)
        for (i32 x = -1; x < w; ++x) {
            const auto h = [&](i32 a, i32 b) {
                return a < 0 || b < 0 || a >= w || b >= w ? u8{0} : H[z(b * w + a)];
            };
            Skin& c = s.skins[z((y + 1) * (w + 1) + x + 1)];
            c.h = {h(x, y), h(x + 1, y), h(x, y + 1), h(x + 1, y + 1)};
            if (x < 0 || y < 0)
                continue;
            const std::size_t k = z(y * w + x);
            c.ground = isl.gfx[k];
            c.fertility = F[k];
            c.bound = bind[k];
            if (x > 0 && (bind[k - 1] & 1))
                c.bound |= 4;
            if (y > 0 && (bind[k - z(w)] & 2))
                c.bound |= 8;
        }
    for (i32 y = 4; y < w - 4; ++y)
        for (i32 x = 4; x < w - 4; ++x) {
            const i32 k = y * w + x, c = coast[z(k)];
            if (low[z(k)] && H[z(k)] <= (narrow ? 42 : 36))
                s.river_spots.push_back(k);
            if (c >= -6)
                s.spots[z(std::clamp(c, 0, 15))].push_back(k);
        }
    // self-contained mountains: connected ground off the 48 plain that keeps clear of the shore
    std::vector<u8> seen(z(n), 0);
    for (i32 i = 0; i < n; ++i) {
        if (seen[z(i)] || !hi[z(i)])
            continue;
        std::vector<i32> comp{i};
        seen[z(i)] = 1;
        bool inland = true;
        i32 x0 = w, y0 = w, x1 = 0, y1 = 0, area = 0;
        for (std::size_t q = 0; q < comp.size(); ++q) {
            const i32 cx = comp[q] % w, cy = comp[q] / w;
            x0 = std::min(x0, cx);
            x1 = std::max(x1, cx);
            y0 = std::min(y0, cy);
            y1 = std::max(y1, cy);
            area += hi[z(comp[q])];
            inland &= coast[z(comp[q])] >= 7;
            for (i32 dy = -2; dy <= 2; ++dy)
                for (i32 dx = -2; dx <= 2; ++dx) {
                    const i32 nx = cx + dx, ny = cy + dy;
                    if (nx < 0 || ny < 0 || nx >= w || ny >= w)
                        continue;
                    const std::size_t k = z(ny * w + nx);
                    if (!seen[k] && H[k] != 48 && coast[k] >= 5) {
                        seen[k] = 1;
                        comp.push_back(i32(k));
                    }
                }
        }
        const bool low_hill =
            std::none_of(comp.begin(), comp.end(), [&](i32 c) { return H[z(c)] > hill_top(t.climate); });
        if (!inland || area < 20 || low_hill || x0 < 3 || y0 < 3 || x1 + 3 >= w || y1 + 3 >= w)
            continue;
        Massif m;
        m.area = area;
        m.x0 = x0 - 3;
        m.y0 = y0 - 3;
        m.w = x1 - x0 + 7;
        m.h = y1 - y0 + 7;
        m.cells.assign(z(m.w * m.h), 0);
        for (const i32 c : comp)
            for (i32 dy = -2; dy <= 2; ++dy)
                for (i32 dx = -2; dx <= 2; ++dx)
                    m.cells[z((c / w - m.y0 + dy) * m.w + c % w - m.x0 + dx)] = 1;
        for (const auto& ore : s.ores) {
            const i32 x = i32(ore.x) - m.x0, y = i32(ore.y) - m.y0;
            m.ores += x >= 0 && y >= 0 && x < m.w && y < m.h && m.cells[z(y * m.w + x)];
        }
        std::vector<u8> waste(m.cells.size(), 0);
        for (i32 c = 0; c < m.w * m.h; ++c)
            waste[z(c)] = m.cells[z(c)] && poor[z((m.y0 + c / m.w) * w + m.x0 + c % m.w)];
        for (i32 c = 0; c < m.w * m.h; ++c) {
            if (!waste[z(c)])
                continue;
            std::vector<i32> q{c};
            waste[z(c)] = 0;
            for (std::size_t j = 0; j < q.size();
                 ++j) // the rim of 1 around the cells keeps this inside
                for (const i32 e : {q[j] + 1, q[j] - 1, q[j] + m.w, q[j] - m.w})
                    if (waste[z(e)]) {
                        waste[z(e)] = 0;
                        q.push_back(e);
                    }
            m.bare = std::max(m.bare, i32(q.size()));
        }
        s.massifs.push_back(std::move(m));
    }
    return s;
}

/// An original island and its turned twin; `sources` is empty if it cannot be used.
struct Original {
    u8 climate = 0;
    u8 usable_alone = 0; ///< enough land to give more than mountains and rivers
    std::vector<u8> heights;
    std::vector<Source> sources;
};

/// All that the painter knows of a climate.
struct Library {
    bool narrow = false;
    std::vector<const Source*> src; ///< an original and its twin are neighbours: 2 k and 2 k + 1
    std::size_t own =
        0; ///< the first `own` are of this climate, the others only lend mountains and rivers
    std::vector<Massif> massifs;
    std::array<std::vector<std::array<i32, 2>>, 16>
        spots; ///< {source, cell} by distance to the coast
    std::vector<std::array<i32, 2>> river_spots;
    std::vector<u8> native;                ///< by building type: a plant that grows in this climate
    std::array<i32, 101> veg_q{}, pas_q{}; ///< quantiles of the inland cells
};

/// `originals` in the order of their files. An island whose heights an earlier one has already is
/// left out.
inline Library build_library(const std::vector<Original>& originals, u8 climate) {
    Library lib;
    lib.narrow = climate >= 3;
    std::set<const std::vector<u8>*,
             decltype([](const std::vector<u8>* a, const std::vector<u8>* b) { return *a < *b; })>
        seen;
    const auto add = [&](const Original& o) {
        for (const Source& s : o.sources) {
            const i32 id = i32(lib.src.size());
            for (Massif m : s.massifs) {
                m.src = id;
                lib.massifs.push_back(std::move(m));
            }
            for (const i32 c : s.river_spots)
                lib.river_spots.push_back({id, c});
            lib.src.push_back(&s);
        }
    };
    for (const Original& o : originals) {
        if (o.sources.empty() || o.climate != climate || !o.usable_alone ||
            !seen.insert(&o.heights).second)
            continue;
        add(o);
    }
    lib.own = lib.src.size();
    std::array<i32, 256> tex{};
    i32 ground = 0;
    std::array<i32, 4096> plants{};
    std::vector<i32> veg, pas;
    for (std::size_t i = 0; i < lib.own; ++i) {
        const Source& s = *lib.src[i];
        for (std::size_t b = 0; b < 16; ++b)
            for (const i32 c : s.spots[b])
                lib.spots[b].push_back({i32(i), c});
        for (i32 c = 0; c < s.w * s.w; ++c) {
            const Feat& f = s.look(c).f;
            if (f.coast < 6)
                continue;
            ++tex[s.skin(c).ground >> 8];
            ++ground;
            if (f.mtn >= 3) {
                veg.push_back(f.veg);
                pas.push_back(f.pasture);
            }
        }
        for (const PlacedItem& it : s.gel)
            ++plants[it.anlage & 4095u];
    }
    std::sort(veg.begin(), veg.end());
    std::sort(pas.begin(), pas.end());
    for (std::size_t q = 0; q <= 100 && !veg.empty(); ++q) {
        lib.veg_q[q] = veg[(veg.size() - 1) * q / 100];
        lib.pas_q[q] = pas[(pas.size() - 1) * q / 100];
    }
    lib.native.resize(plants.size());
    for (std::size_t i = 0; i < plants.size(); ++i)
        lib.native[i] = plants[i] >= 40;

    // mountains and rivers of the sister climates, if their foot stands on ground this climate has
    // as well
    const std::size_t own_massifs = lib.massifs.size(), own_rivers = lib.river_spots.size();
    for (const Original& o : originals) {
        if (climate == 0 || o.sources.empty() || o.climate == 0 || o.climate == climate ||
            (o.climate >= 3) != (climate >= 3) || o.sources[0].w < 128 ||
            !seen.insert(&o.heights).second) {
            continue;
        }
        add(o);
    }
    const auto fits = [&](const Source& s, i32 c) {
        return tex[s.skin(c).ground >> 8] * 1000 >= ground;
    };
    std::size_t n = own_massifs;
    for (std::size_t i = own_massifs; i < lib.massifs.size(); ++i) {
        const Massif& m = lib.massifs[i];
        const Source& s = *lib.src[z(m.src)];
        i32 rim = 0, good = 0;
        for (i32 y = 0; y < m.h; ++y)
            for (i32 x = 0; x < m.w; ++x) {
                if (!m.cells[z(y * m.w + x)])
                    continue;
                ++rim;
                good += fits(s, (y + m.y0) * s.w + x + m.x0);
                const auto [from, to] = items_on(s.gel, x + m.x0, y + m.y0);
                for (auto it = from; it != to; ++it) {
                    rim += 3;
                    good += 3 * lib.native[it->anlage & 4095u];
                }
            }
        if (good * 20 < rim * 19)
            continue;
        if (n != i)
            lib.massifs[n] = std::move(lib.massifs[i]);
        lib.massifs[n++].borrowed = true;
    }
    lib.massifs.resize(n);
    n = own_rivers;
    for (std::size_t i = own_rivers; i < lib.river_spots.size(); ++i) {
        const auto [id, c] = lib.river_spots[i];
        const Source& s = *lib.src[z(id)];
        i32 good = 0;
        for (const i32 d : {-6, 6, -6 * s.w, 6 * s.w, -11, 11, -11 * s.w, 11 * s.w})
            good += c + d >= 0 && c + d < s.w * s.w && fits(s, c + d);
        if (good >= 7)
            lib.river_spots[n++] = lib.river_spots[i];
    }
    lib.river_spots.resize(n);
    return lib;
}

// ---------------------------------------------------------------- the canvas

/// Canvas cell (x, y) shows source cell (x - ox, y - oy); src -1 = open sea.
struct Placement {
    i32 src = -1, ox = 0, oy = 0;
    /// The same picture, whatever the offset of the sea.
    [[nodiscard]] bool same(const Placement& b) const {
        return src == b.src && (src < 0 || (ox == b.ox && oy == b.oy));
    }
};

constexpr i32 kR = 15, kWin = 2 * kR + 1; ///< a piece fits into kWin x kWin cells
constexpr i32 kStride = kWin + 2;         ///< the window with a rim of one cell
constexpr i32 kInland = 6, kSeaBed = 20;  ///< cells from the shore; ground below this is sea

/// Minimum cut on the window's grid (Dinic). A node on the source's side stays OLD, the others turn
/// NEW. The smallest source side is the same whichever way the flow was found.
class GridCut {
  public:
    static constexpr std::size_t kNodes = z(kStride * kStride);
    static constexpr i32 kStep[4] = {1, -1, kStride, -kStride};
    std::array<std::array<i32, 4>, kNodes> cap; ///< to the node at kStep[d]
    std::array<i32, kNodes> excess;             ///< > 0: capacity from the source, < 0: to the sink

    /// The largest flow, or some value of at least `enough` as soon as the flow gets there.
    i64 solve(const std::vector<i32>& nodes, i64 enough) {
        i64 flow = 0;
        while (flow < enough && levels(nodes)) {
            next_.fill(0);
            for (const i32 v : nodes)
                if (excess[z(v)] > 0) {
                    const i32 f = push(v, excess[z(v)]);
                    excess[z(v)] -= f;
                    flow += f;
                }
        }
        return flow;
    }
    [[nodiscard]] bool stays_old(i32 v) const {
        return level_[z(v)] > 0;
    } ///< after a complete solve()

  private:
    bool levels(const std::vector<i32>& nodes) {
        level_.fill(0);
        queue_.clear();
        for (const i32 v : nodes)
            if (excess[z(v)] > 0) {
                level_[z(v)] = 1;
                queue_.push_back(v);
            }
        bool sink = false;
        for (std::size_t k = 0; k < queue_.size(); ++k) {
            const i32 v = queue_[k];
            sink |= excess[z(v)] < 0;
            for (std::size_t d = 0; d < 4; ++d)
                if (const i32 t = v + kStep[d]; cap[z(v)][d] > 0 && level_[z(t)] == 0) {
                    level_[z(t)] = level_[z(v)] + 1;
                    queue_.push_back(t);
                }
        }
        return sink;
    }
    i32 push(i32 v, i32 f) {
        i32 sent = 0;
        if (excess[z(v)] < 0) {
            sent = std::min(f, -excess[z(v)]);
            excess[z(v)] += sent;
        }
        for (u8& d = next_[z(v)]; d < 4 && sent < f; ++d) {
            const i32 t = v + kStep[d];
            if (cap[z(v)][d] <= 0 || level_[z(t)] != level_[z(v)] + 1)
                continue;
            const i32 g = push(t, std::min(f - sent, cap[z(v)][d]));
            cap[z(v)][d] -= g;
            cap[z(t)][d ^ 1u] += g;
            sent += g;
            if (sent == f)
                break; // this way may lead on
        }
        return sent;
    }
    std::array<i32, kNodes> level_;
    std::array<u8, kNodes> next_;
    std::vector<i32> queue_;
};

class Canvas {
  public:
    const Library& lib;
    const GroundColours& gc;
    i32 W;
    std::vector<Feat> guide;
    std::vector<i32> cell;  ///< placement of every cell, -1 = not painted yet
    std::vector<u8> locked; ///< mountains and rivers: never repainted
    std::vector<Placement> pl{Placement{}};
    SplitMix64 rng;
    const std::atomic<bool>* stop = nullptr; ///< set: the island is not wanted any more
    [[nodiscard]] bool stopped() const { return stop != nullptr && stop->load(); }

    Canvas(const Library& l, const GroundColours& g, i32 w, std::uint64_t seed)
        : lib(l), gc(g), W(w), guide(z(w * w)), cell(z(w * w), -1), locked(z(w * w), 0), rng(seed),
          taste_(rng.next() >> 8), used_(l.src.size(), 0), shown_((l.src.size() + 1) / 2 << 12, 0) {
    }

    [[nodiscard]] const Skin& skin(const Placement& p, i32 x, i32 y) const {
        static constexpr Skin kSea{};
        if (p.src < 0)
            return kSea;
        const Source& s = *lib.src[z(p.src)];
        const i32 sx = x - p.ox + 1, sy = y - p.oy + 1;
        return sx < 0 || sy < 0 || sx > s.w || sy > s.w ? kSea : s.skins[z(sy * (s.w + 1) + sx)];
    }
    [[nodiscard]] i32 height(const Placement& p, i32 x, i32 y) const { return skin(p, x, y).h[0]; }
    [[nodiscard]] bool barren(const Placement& p, i32 x, i32 y) const {
        const Skin& s = skin(p, x, y);
        return barren_ground(s.h[0], s.fertility);
    }
    [[nodiscard]] const Look* look(const Placement& p, i32 x,
                                   i32 y) const { ///< null outside the source
        if (p.src < 0)
            return nullptr;
        const Source& s = *lib.src[z(p.src)];
        const i32 sx = x - p.ox, sy = y - p.oy;
        return sx < 0 || sy < 0 || sx >= s.w || sy >= s.w ? nullptr
                                                          : &s.looks[s.look_index(sx, sy)];
    }

    /// Paints every empty cell of `order` (and what a patch around it covers).
    void fill(const std::vector<i32>& order, i32 tries) {
        for (const i32 c : order) {
            if (stopped())
                return;
            if (cell[z(c)] >= 0)
                continue;
            const i32 cx = c % W, cy = c / W;
            auto b = blob();
            b[z(kR * kWin + kR)] = 1;
            look_at(cx, cy, b, 2);
            Move best;
            best.gain = std::numeric_limits<i64>::min();
            for (const Placement& p : candidates(cx, cy, tries)) {
                if (!cut(p, best.gain))
                    continue;
                // guide costs of new cells are neutral in the cut: compare them here
                for (i32 j = 0; j < kWin; ++j)
                    for (i32 i = 0; i < kWin; ++i)
                        if (move_.take[z(j * kWin + i)])
                            move_.gain -= guide_cost(p, cx + i - kR, cy + j - kR) / 6;
                if (move_.gain > best.gain)
                    std::swap(best, move_);
            }
            if (best.take.empty()) {
                cell[z(c)] = 0;
                continue;
            }
            apply(best, cx, cy);
        }
    }

    /// Repaints the worst seams; a move is taken only if it lowers the total energy.
    void repair(i32 threshold, i32 tries) {
        std::vector<std::pair<i32, i32>> bad;
        for (i32 y = 0; y < W; ++y)
            for (i32 x = 0; x < W; ++x) {
                const Placement& a = pl[z(cell[z(y * W + x)])];
                i32 s = 0;
                if (x + 1 < W)
                    s += seam(a, pl[z(cell[z(y * W + x + 1)])], x, y, 0);
                if (y + 1 < W)
                    s += seam(a, pl[z(cell[z((y + 1) * W + x)])], x, y, 1);
                if (s >= threshold)
                    bad.push_back({-s, y * W + x});
            }
        std::sort(bad.begin(), bad.end());
        std::vector<u8> skip(cell.size(), 0);
        for (const auto& [s, c] : bad) {
            if (stopped())
                return;
            const i32 cx = c % W, cy = c / W;
            if (skip[z(c)])
                continue;
            for (i32 y = std::max(0, cy - 5); y <= std::min(W - 1, cy + 5); ++y)
                for (i32 x = std::max(0, cx - 5); x <= std::min(W - 1, cx + 5); ++x)
                    skip[z(y * W + x)] = 1;
            repaint(cx, cy, tries, 2);
        }
    }

    /// As repair(), but fertile ground stays fertile.
    void mend(i32 threshold, i32 tries) {
        mending_ = true;
        repair(threshold, tries);
        mending_ = false;
    }

    /// Breaks up connected barren ground of more than `cap` tiles: a fertile patch is painted into
    /// its middle.
    void tame(i32 cap, i32 tries) {
        strict_ = 12;
        for (i32 round = 0; round < 10; ++round) {
            std::vector<u8> poor(cell.size(), 0), fine(cell.size(), 1);
            for (i32 c = 0; c < W * W; ++c)
                if (barren(pl[z(cell[z(c)])], c % W, c / W)) {
                    poor[z(c)] = 1;
                    fine[z(c)] = 0;
                }
            const auto deep = chamfer(fine, W);
            bool large = false;
            for (i32 c = 0; c < W * W; ++c) {
                if (!poor[z(c)])
                    continue;
                std::vector<i32> q{c};
                poor[z(c)] = 0;
                for (std::size_t i = 0; i < q.size(); ++i)
                    for (const i32 d : {1, -1, W, -W})
                        if (const i32 n = q[i] + d; n >= 0 && n < W * W && poor[z(n)]) {
                            poor[z(n)] = 0;
                            q.push_back(n);
                        }
                if (i32(q.size()) <= cap)
                    continue;
                large = true;
                // one patch per `cap` tiles, in the deepest places that keep apart
                std::sort(q.begin(), q.end(), [&](i32 a, i32 b) {
                    return std::pair{-deep[z(a)], a} < std::pair{-deep[z(b)], b};
                });
                std::vector<i32> spots;
                for (const i32 m : q) {
                    // narrow ones only if nothing else helped
                    if (i32(spots.size()) * cap >= i32(q.size()) ||
                        deep[z(m)] < (round < 3 ? 10 : 5))
                        break;
                    if (locked[z(m)])
                        continue;
                    bool apart = true;
                    for (const i32 o : spots)
                        apart &= std::max(std::abs(m % W - o % W), std::abs(m / W - o / W)) >= 14;
                    if (apart)
                        spots.push_back(m);
                }
                for (const i32 m : spots) {
                    const i32 cx = m % W, cy = m / W;
                    if (cx < kR || cy < kR || cx >= W - kR || cy >= W - kR)
                        continue;
                    for (i32 dy = -8; dy <= 8; ++dy)
                        for (i32 dx = -8; dx <= 8; ++dx) {
                            Feat& g = guide[z((cy + dy) * W + cx + dx)];
                            g.barren = 0;
                            g.veg = std::max(g.veg, u8(lib.veg_q[50]));
                        }
                    repaint(cx, cy, tries, 8);
                }
            }
            if (!large)
                break;
        }
        strict_ = 1;
    }

    /// Grows a river from the sea along `path`. Every fragment of an original river is laid so that
    /// its water joins the water already there; the rest of the path bends to where the fragment
    /// really leads. Returns the bed, empty if no river could be made.
    std::vector<i32> grow_river(std::vector<i32> path) {
        const auto undo = cell;
        const i32 n = i32(path.size());
        i32 done = 0, from = path[0];
        const i32 mouth = path[0];
        std::vector<i32> bed;
        for (i32 step = 0; step < 80; ++step) {
            bool last = done >= n - 4;
            i32 to = river_step(path, done, from, mouth, step == 0, last, bed);
            if (to < 0 && !last) { // the last fragment holds a spring: water that leads nowhere
                last = true;
                to = river_step(path, done, from, mouth, step == 0, last, bed);
            }
            if (to >= 0) {
                from = bed.back();
                const i32 ox = from % W - path[z(to)] % W, oy = from / W - path[z(to)] / W;
                for (i32 j = to; j < n; ++j) {
                    const i32 f = std::max(0, 24 - (j - to));
                    const i32 x = path[z(j)] % W + ox * f / 24, y = path[z(j)] / W + oy * f / 24;
                    path[z(j)] = std::clamp(y, 0, W - 1) * W + std::clamp(x, 0, W - 1);
                }
                done = to;
            }
            if (last)
                break;
        }
        if (done < 14) {
            cell = undo;
            bed.clear();
        }
        return bed;
    }

  private:
    struct Move {
        Placement p;
        i64 gain = 0;
        std::vector<u8> take;
    };

    /// A part of 8 x 8 cells of an original, the same for its turned twin.
    [[nodiscard]] std::size_t block(i32 src, i32 x, i32 y) const {
        const i32 w = lib.src[z(src)]->w;
        if (src & 1) {
            x = w - 1 - x;
            y = w - 1 - y;
        }
        return z((src / 2) << 12 | (y / 8) << 6 | x / 8);
    }

    /// The visible seam between two cells; `b` is right of `a` (dir 0) or below it (dir 1).
    [[nodiscard]] i32 seam(const Skin& a, const Skin& b, std::size_t dir) const {
        const i32 dh = std::abs(a.h[1 + dir] - b.h[0]) + std::abs(a.h[3] - b.h[2 - dir]);
        i32 c = 6 * dh + (dh >= 16 ? 160 : 0);
        const i32 d = std::max(
            0, GroundColours::difference(gc.edge[a.ground][dir], gc.edge[b.ground][2 + dir]) - 45);
        c += std::max(a.h[0], b.h[0]) <= 4 ? d / 8
             : d > 175                     ? d + 200
                                           : d; // two grounds that do not meet are seen at once
        if (a.bound & (1u << dir))
            c += 300;
        if (b.bound & (4u << dir))
            c += 300;
        return c + 1;
    }
    [[nodiscard]] i32 seam(const Placement& a, const Placement& b, i32 x, i32 y,
                           std::size_t dir) const {
        return a.same(b) ? 0 : seam(skin(a, x, y), skin(b, x + (dir == 0), y + (dir == 1)), dir);
    }

    /// A torn-off piece of river or mountain where none is planned.
    static i32 stray(const Feat& f, const Feat& g) {
        return (f.river == 0 && g.river > 3 ? 90 : 0) + (f.mtn < 0 && g.mtn > 5 ? 50 : 0);
    }
    [[nodiscard]] i32 growth(const Feat& f, const Feat& g) const {
        return std::abs(i32(f.veg) - i32(g.veg)) +
               std::abs(i32(f.barren) - i32(g.barren)) * strict_ / 2 +
               std::abs(i32(f.pasture) - i32(g.pasture)) / 2;
    }
    [[nodiscard]] i32 guide_cost(const Placement& p, i32 x, i32 y) const {
        const Feat& g = guide[z(y * W + x)];
        const Look* l = look(p, x, y);
        if (l == nullptr)
            return g.coast < -6 ? 0 : 6 * (g.coast + 15);
        const Feat& f = l->f;
        i32 e = 7 * std::abs(f.coast - g.coast);
        if (g.coast < -2)
            return e / 2;
        if (g.coast > kInland && l->h < kSeaBed)
            e += 600; // a piece of a shore, which would leave a puddle of sea in the land
        e += stray(f, g) + 7 * std::abs(f.mtn - g.mtn) + 9 * std::abs(i32(f.river) - i32(g.river));
        if (g.coast >= 3)
            e += growth(f, g);
        return e;
    }

    // ---- the window: what cut() needs to know of the canvas, the same for all candidates

    enum State : u8 { Outside, Old, Free, New }; ///< Old and New: no choice
    i32 cx_ = 0, cy_ = 0, weight_ = 2;
    std::array<State, GridCut::kNodes> state_{};
    std::array<const Skin*, GridCut::kNodes> skin_{}; ///< null = not painted, or not on the canvas
    std::array<Placement, GridCut::kNodes> place_{};
    std::array<i32, GridCut::kNodes> keep_{}; ///< cost of a free cell staying as it is
    std::array<std::array<i32, 2>, GridCut::kNodes>
        seam_{};                     ///< today's seams to the right and below
    std::vector<i32> active_, free_; ///< nodes that may turn new, and those of them that need not
    i64 before_ = 0;
    GridCut grid_;
    Move move_; ///< the result of cut()

    [[nodiscard]] i32 node_x(i32 v) const { return cx_ - kR + v % kStride - 1; }
    [[nodiscard]] i32 node_y(i32 v) const { return cy_ - kR + v / kStride - 1; }

    void look_at(i32 cx, i32 cy, const std::vector<u8>& blob, i32 weight) {
        cx_ = cx;
        cy_ = cy;
        weight_ = weight;
        active_.clear();
        free_.clear();
        before_ = 0;
        for (i32 v = 0; v < kStride * kStride; ++v) {
            const i32 x = node_x(v), y = node_y(v), i = v % kStride - 1, j = v / kStride - 1;
            const bool window = i >= 0 && j >= 0 && i < kWin && j < kWin;
            state_[z(v)] = Outside;
            skin_[z(v)] = nullptr;
            if (x < 0 || y < 0 || x >= W || y >= W)
                continue;
            const i32 old = cell[z(y * W + x)];
            if (old >= 0) {
                place_[z(v)] = pl[z(old)];
                skin_[z(v)] = &skin(place_[z(v)], x, y);
            }
            if (!window)
                continue;
            state_[z(v)] = Old;
            if (!blob[z(j * kWin + i)] || locked[z(y * W + x)])
                continue;
            state_[z(v)] = old < 0 ? New : Free;
            active_.push_back(v);
            if (old < 0)
                continue;
            free_.push_back(v);
            keep_[z(v)] = guide_cost(place_[z(v)], x, y) * weight / 8;
            before_ += keep_[z(v)];
        }
        const auto seam_of = [&](i32 a, std::size_t dir) {
            const i32 b = a + GridCut::kStep[2 * dir];
            seam_[z(a)][dir] = 0;
            if (skin_[z(a)] && skin_[z(b)] && !place_[z(a)].same(place_[z(b)]))
                seam_[z(a)][dir] = seam(*skin_[z(a)], *skin_[z(b)], dir);
            return seam_[z(a)][dir];
        };
        for (const i32 v : active_)
            for (std::size_t dir = 0; dir < 2; ++dir) {
                before_ += seam_of(v, dir);
                if (const i32 u = v - GridCut::kStep[2 * dir]; state_[z(u)] < Free)
                    before_ += seam_of(u, dir);
            }
    }

    /// The best cut for painting `p` into the window goes to move_. gain = old energy - new energy
    /// (painting an empty cell counts as neutral). False if the gain is not above `least`; move_ is
    /// then not complete.
    bool cut(const Placement& p, i64 least) {
        std::array<const Skin*, GridCut::kNodes> mine;
        std::array<i32, GridCut::kNodes> as_new, as_old;
        for (const i32 v : active_) {
            const i32 x = node_x(v), y = node_y(v);
            mine[z(v)] = &skin(p, x, y);
            as_new[z(v)] = as_old[z(v)] = 0;
            if (state_[z(v)] != Free)
                continue;
            grid_.cap[z(v)] = {};
            as_old[z(v)] = keep_[z(v)];
            as_new[z(v)] = guide_cost(p, x, y) * weight_ / 8;
            if (mending_ && barren_ground(mine[z(v)]->h[0], mine[z(v)]->fertility) &&
                !barren_ground(skin_[z(v)]->h[0], skin_[z(v)]->fertility)) {
                as_new[z(v)] += 20000;
            }
        }
        i64 fixed = 0;
        // the seam between an old cell and its new neighbour, 0 if there is no old picture
        const auto old_new = [&](i32 a, i32 b, std::size_t dir) {
            return skin_[z(a)] == nullptr || place_[z(a)].same(p)
                       ? 0
                       : seam(*skin_[z(a)], *mine[z(b)], dir);
        };
        const auto new_old = [&](i32 a, i32 b, std::size_t dir) {
            return skin_[z(b)] == nullptr || place_[z(b)].same(p)
                       ? 0
                       : seam(*mine[z(a)], *skin_[z(b)], dir);
        };
        for (const i32 v : active_)
            for (std::size_t dir = 0; dir < 2; ++dir) {
                const i32 b = v + GridCut::kStep[2 * dir], today = seam_[z(v)][dir];
                if (state_[z(v)] == Free) {
                    if (state_[z(b)] == Free) {
                        as_old[z(v)] += today;
                        grid_.cap[z(v)][2 * dir] = std::max(0, old_new(v, b, dir) - today);
                        grid_.cap[z(b)][2 * dir + 1] = new_old(v, b, dir);
                    } else if (state_[z(b)] == New) {
                        as_old[z(v)] += old_new(v, b, dir);
                    } else {
                        as_old[z(v)] += today;
                        as_new[z(v)] += new_old(v, b, dir);
                    }
                } else if (state_[z(b)] == Free) {
                    as_old[z(b)] += new_old(v, b, dir);
                } else if (state_[z(b)] != New) {
                    fixed += new_old(v, b, dir);
                }
                const i32 a = v - GridCut::kStep[2 * dir];
                if (state_[z(a)] >= Free)
                    continue;
                const i32 now = seam_[z(a)][dir], then = old_new(a, v, dir);
                const i32 cost = state_[z(a)] == Old ? std::max(now, then) : then;
                if (state_[z(v)] == Free) {
                    as_old[z(v)] += now;
                    as_new[z(v)] += cost;
                } else {
                    fixed += cost;
                }
            }
        for (const i32 v : free_) {
            fixed += std::min(as_new[z(v)], as_old[z(v)]);
            grid_.excess[z(v)] = as_new[z(v)] - as_old[z(v)];
        }
        const i64 spare = least == std::numeric_limits<i64>::min() ? std::numeric_limits<i64>::max()
                                                                   : before_ - fixed - least;
        if (spare <= 0)
            return false;
        const i64 flow = grid_.solve(free_, spare);
        if (flow >= spare)
            return false;
        move_.p = p;
        move_.gain = before_ - fixed - flow;
        move_.take.assign(z(kWin * kWin), 0);
        for (const i32 v : active_)
            move_.take[z((v / kStride - 1) * kWin + v % kStride - 1)] =
                state_[z(v)] == New || !grid_.stays_old(v);
        return true;
    }

    void apply(const Move& m, i32 cx, i32 cy) {
        const i32 id = i32(pl.size());
        pl.push_back(m.p);
        for (i32 dy = -8; dy <= 8; dy += 8)
            for (i32 dx = -8; dx <= 8; dx += 8)
                if (look(m.p, cx + dx, cy + dy) != nullptr)
                    ++shown_[block(m.p.src, cx + dx - m.p.ox, cy + dy - m.p.oy)];
        for (i32 j = 0; j < kWin; ++j)
            for (i32 i = 0; i < kWin; ++i)
                if (m.take[z(j * kWin + i)]) {
                    i32& c = cell[z((cy + j - kR) * W + cx + i - kR)];
                    if (c > 0 && pl[z(c)].src >= 0)
                        --used_[z(pl[z(c)].src)];
                    c = id;
                    ++used_[z(m.p.src)];
                }
    }

    void repaint(i32 cx, i32 cy, i32 tries, i32 weight) {
        look_at(cx, cy, blob(), weight);
        Move best;
        for (const Placement& p : candidates(cx, cy, tries))
            if (cut(p, best.gain))
                std::swap(best, move_);
        if (best.gain > 0)
            apply(best, cx, cy);
    }

    /// An irregular patch outline: a disc with a wobbling rim.
    [[nodiscard]] std::vector<u8> blob() {
        const std::uint64_t s = rng.next();
        std::vector<u8> b(z(kWin * kWin));
        for (i32 j = 0; j < kWin; ++j)
            for (i32 i = 0; i < kWin; ++i) {
                const i32 dx = i - kR, dy = j - kR, n = smooth_noise_1024(i, j, 7, s);
                b[z(j * kWin + i)] = (dx * dx + dy * dy) * 1024 <= kR * kR * (560 + n * 5 / 8);
            }
        return b;
    }

    /// A cell of the canvas that candidates are compared with.
    struct Sample {
        i32 i, j;
        bool far_out, done, coloured;
        i32 river_stray, mtn_stray; ///< cost of water or rock where none is planned
        std::array<i32, 6> weight;  ///< of the features, doubled
        Look want;                  ///< the guide's features, the painted height and colour
        i64 told = 0;

        Sample(i32 i_, i32 j_, const Feat& g, i32 strict, bool painted, const Look* shown)
            : i(i_), j(j_), far_out(g.coast < -4), done(painted),
              coloured(shown != nullptr && shown->h > 4),
              river_stray(g.coast >= -2 && g.river > 3 ? 90 : 0),
              mtn_stray(g.coast >= -2 && g.mtn > 5 ? 50 : 0) {
            const i32 shore = g.coast >= -2, inland = g.coast >= 3;
            weight = {14, 14 * shore, 18 * shore, 2 * inland, strict * inland, inland};
            if (shown != nullptr)
                want = *shown;
            want.f = g;
        }
        [[nodiscard]] i32 cost(const Look& l) const {
            const Feat& f = l.f;
            const Feat& g = want.f;
            i32 c = (weight[0] * std::abs(f.coast - g.coast) + weight[1] * std::abs(f.mtn - g.mtn) +
                     weight[2] * std::abs(i32(f.river) - i32(g.river)) +
                     weight[3] * std::abs(i32(f.veg) - i32(g.veg))) /
                        2 +
                    weight[4] * std::abs(i32(f.barren) - i32(g.barren)) / 2 +
                    weight[5] * std::abs(i32(f.pasture) - i32(g.pasture)) / 2;
            c += (f.river == 0 ? river_stray : 0) + (f.mtn < 0 ? mtn_stray : 0);
            if (!done)
                return c;
            c = c / 2 + 3 * std::min(24, std::abs(i32(l.h) - i32(want.h)));
            if (!coloured)
                return c;
            return c + (std::abs(l.colour[0] - want.colour[0]) +
                        std::abs(l.colour[1] - want.colour[1]) +
                        std::abs(l.colour[2] - want.colour[2])) /
                           3;
        }
    };
    static void fetch(const void* p) { ///< into the cache, ahead of its use
#if defined(_M_X64) || defined(__SSE2__)
        _mm_prefetch(static_cast<const char*>(p), _MM_HINT_T0);
#else
        (void)p;
#endif
    }

    /// The `keep` placements that fit best around (cx, cy), by comparing every fourth cell.
    [[nodiscard]] std::vector<Placement> candidates(i32 cx, i32 cy, i32 tries,
                                                    std::size_t keep = 8) {
        constexpr i32 kFirst = -kR + 1;
        std::vector<Sample> smp;
        for (i32 j = 0; kFirst + 4 * j < kR; ++j)
            for (i32 i = 0; kFirst + 4 * i < kR; ++i) {
                const i32 dx = kFirst + 4 * i, dy = kFirst + 4 * j, x = cx + dx, y = cy + dy;
                if (dx * dx + dy * dy > kR * kR || x < 0 || y < 0 || x >= W || y >= W)
                    continue;
                const i32 c = cell[z(y * W + x)];
                smp.emplace_back(i, j, guide[z(y * W + x)], strict_, c >= 0,
                                 c >= 0 ? look(pl[z(c)], x, y) : nullptr);
            }
        // every region of about 80 cells prefers some of the originals: its woods and meadows get a
        // character of their own
        const i32 rx = cx + (smooth_noise_1024(cx, cy, 40, taste_) - 512) / 16;
        const i32 ry = cy + (smooth_noise_1024(cx, cy, 40, taste_ + 1) - 512) / 16;
        const std::uint64_t region =
            taste_ + std::uint64_t((ry + 64) / 80 * 64 + (rx + 64) / 80) * 1000;
        const i32 want = guide[z(cy * W + cx)].coast;
        std::vector<std::array<i32, 2>> spots;
        spots.reserve(z(tries));
        for (i32 t = 0; t < tries; ++t) {
            const auto& bucket = lib.spots[z(std::clamp(want + i32(rng.range(3)) - 1, 0, 15))];
            if (!bucket.empty())
                spots.push_back(bucket[rng.range(std::uint32_t(bucket.size()))]);
        }
        std::vector<std::pair<i32, std::array<i32, 2>>> best;
        i32 worst = 1 << 30;
        for (std::size_t t = 0; t < spots.size(); ++t) {
            // The order of the samples changes nothing but how soon a bad piece is given up:
            // those that told most so far come first.
            if (t == 64 || t == 512)
                std::stable_sort(smp.begin(), smp.end(),
                                 [](const Sample& a, const Sample& b) { return a.told > b.told; });
            constexpr std::size_t kAhead = 6;
            if (t + kAhead < spots.size()) {
                const auto& next = spots[t + kAhead];
                const Source& s = *lib.src[z(next[0])];
                const i32 x0 = next[1] % s.w + kFirst, y0 = next[1] / s.w + kFirst;
                if (x0 >= 0 && y0 >= 0 && x0 + 28 < s.w && y0 + 28 < s.w)
                    for (std::size_t k = 0; k < std::min<std::size_t>(smp.size(), 8); ++k)
                        fetch(&s.looks[s.look_index(x0, y0)] + smp[k].j * (s.w / 4) + smp[k].i);
            }
            const auto& spot = spots[t];
            const Source& s = *lib.src[z(spot[0])];
            const i32 sx = spot[1] % s.w, sy = spot[1] / s.w;
            i32 cost = used_[z(spot[0])] / 12 + 400 * shown_[block(spot[0], sx, sy)] +
                       i32(SplitMix64(region + std::uint64_t(spot[0] / 2)).range(4)) * 70;
            const i32 x0 = sx + kFirst, y0 = sy + kFirst;
            if (x0 >= 0 && y0 >= 0 && x0 + 28 < s.w && y0 + 28 < s.w) {
                const Look* const first = &s.looks[s.look_index(x0, y0)];
                for (Sample& m : smp) {
                    if (cost >= worst)
                        break;
                    const i32 c = m.cost(first[m.j * (s.w / 4) + m.i]);
                    m.told += c;
                    cost += c;
                }
            } else {
                for (const Sample& m : smp) {
                    if (cost >= worst)
                        break;
                    const i32 x = x0 + 4 * m.i, y = y0 + 4 * m.j;
                    if (x < 0 || y < 0 || x >= s.w || y >= s.w) {
                        cost += m.far_out ? 0 : 200;
                    } else {
                        cost += m.cost(s.looks[s.look_index(x, y)]);
                    }
                }
            }
            if (cost >= worst)
                continue;
            best.push_back({cost, spot});
            std::sort(best.begin(), best.end());
            if (best.size() > keep)
                best.pop_back();
            if (best.size() == keep)
                worst = best.back().first;
        }
        std::vector<Placement> out;
        for (const auto& [c, s] : best) {
            const i32 w = lib.src[z(s[0])]->w;
            out.push_back({s[0], cx - s[1] % w, cy - s[1] / w});
        }
        return out;
    }

    /// One fragment around `from`. Returns how far along the path the water now reaches (-1:
    /// nothing fits); `bed` then holds all water connected with the mouth, its last cell being
    /// where to go on.
    i32 river_step(const std::vector<i32>& path, i32 done, i32 from, i32 mouth, bool first,
                   bool last, std::vector<i32>& bed) {
        const i32 cx = from % W, cy = from / W;
        struct S {
            i32 dx, dy, h, away;
            Feat g;
        };
        std::vector<S> smp;
        const i32 end = last ? done : std::min(i32(path.size()) - 1, done + 13);
        for (i32 dy = -kR; dy <= kR; ++dy)
            for (i32 dx = -kR; dx <= kR; ++dx) {
                const i32 x = cx + dx, y = cy + dy, r = dx * dx + dy * dy;
                if (r > kR * kR || x < 0 || y < 0 || x >= W || y >= W)
                    continue;
                const i32 c = cell[z(y * W + x)];
                const i32 grid = c >= 0 && r <= 64 ? 1 : 3;
                if (dx % grid != 0 || dy % grid != 0)
                    continue;
                i32 away = 99;
                for (i32 j = done; j <= end; ++j)
                    away = std::min(
                        away, std::max(std::abs(path[z(j)] % W - x), std::abs(path[z(j)] / W - y)));
                smp.push_back(
                    {dx, dy, c >= 0 ? height(pl[z(c)], x, y) : -1, away, guide[z(y * W + x)]});
            }
        std::vector<std::pair<i32, std::array<i32, 2>>> best;
        i32 worst = 1 << 30;
        for (const auto& spot : lib.river_spots) {
            const Source& s = *lib.src[z(spot[0])];
            const i32 sx = spot[1] % s.w, sy = spot[1] / s.w;
            if (first && s.look(spot[1]).f.coast > 6)
                continue;
            i32 cost = 150 * shown_[block(spot[0], sx, sy)];
            for (i32 j = done + 2; j <= end && cost < worst; j += 2) {
                const i32 x = path[z(j)] % W - cx + sx, y = path[z(j)] / W - cy + sy;
                cost += x < 0 || y < 0 || x >= s.w || y >= s.w
                            ? 200
                            : 25 * s.looks[s.look_index(x, y)].f.river;
            }
            for (const S& m : smp) {
                if (cost >= worst)
                    break;
                const i32 x = sx + m.dx, y = sy + m.dy;
                if (x < 0 || y < 0 || x >= s.w || y >= s.w) {
                    cost += 60;
                    continue;
                }
                const Look& l = s.looks[s.look_index(x, y)];
                if (m.h >= 0) {
                    cost += 2 * std::min(24, std::abs(i32(l.h) - m.h));
                    continue;
                }
                cost += 6 * std::abs(l.f.coast - m.g.coast) + 5 * std::abs(l.f.mtn - m.g.mtn);
                if (l.f.river == 0 && l.f.coast > 3 && m.away > 4)
                    cost += 60;
            }
            if (cost >= worst)
                continue;
            best.push_back({cost, spot});
            std::sort(best.begin(), best.end());
            if (best.size() > 14)
                best.pop_back();
            if (best.size() == 14)
                worst = best.back().first;
        }
        auto b = blob();
        for (i32 dy = -3; dy <= 3; ++dy)
            for (i32 dx = -3; dx <= 3; ++dx)
                b[z((kR + dy) * kWin + kR + dx)] = 1;
        look_at(cx, cy, b, 1);
        i64 top = std::numeric_limits<i64>::min();
        Move pick;
        i32 reach = -1;
        for (const auto& [cost, spot] : best) {
            const i32 w = lib.src[z(spot[0])]->w;
            cut({spot[0], cx - spot[1] % w, cy - spot[1] / w}, std::numeric_limits<i64>::min());
            // The mouth of an original river belongs at the coast: no sea in the middle of the land.
            i32 inland_sea = 0;
            for (i32 j = 0; j < kWin; ++j)
                for (i32 i = 0; i < kWin; ++i) {
                    const i32 x = cx - kR + i, y = cy - kR + j;
                    inland_sea += move_.take[z(j * kWin + i)] && x >= 0 && y >= 0 && x < W &&
                                  y < W && guide[z(y * W + x)].coast > kInland &&
                                  height(move_.p, x, y) < kSeaBed;
                }
            if (inland_sea > 0)
                continue;
            // what the water would look like
            const auto deep = [&](i32 c) {
                const i32 x = c % W, y = c / W, i = x - cx + kR, j = y - cy + kR;
                const bool now =
                    i >= 0 && j >= 0 && i < kWin && j < kWin && move_.take[z(j * kWin + i)];
                if (!now && cell[z(c)] <= 0)
                    return false;
                const i32 h = height(now ? move_.p : pl[z(cell[z(c)])], x, y);
                return h >= 20 && h <= (lib.narrow ? 42 : 36);
            };
            if (!deep(mouth))
                continue;
            std::vector<i32> q{mouth};
            std::set<i32> seen{mouth};
            bool sea = false;
            i32 far = done, at_cell = -1, gap = 99;
            for (std::size_t i = 0; i < q.size() && q.size() < 6000; ++i) {
                const i32 x = q[i] % W, y = q[i] / W;
                sea |= guide[z(q[i])].coast <= 1;
                for (i32 j = done + (last ? 0 : 1); j <= std::min(i32(path.size()) - 1, done + 14);
                     ++j) {
                    const i32 d =
                        std::max(std::abs(path[z(j)] % W - x), std::abs(path[z(j)] / W - y));
                    if (d <= 5 && (j > far || (j == far && d < gap) || at_cell < 0)) {
                        far = j;
                        gap = d;
                        at_cell = q[i];
                    }
                }
                static constexpr i32 kX[8] = {1, 0, -1, 0, 1, -1, -1, 1},
                                     kY[8] = {0, 1, 0, -1, 1, 1, -1, -1};
                for (i32 e = 0; e < (lib.narrow ? 8 : 4); ++e)
                    if (const i32 c = q[i] + kX[e] + kY[e] * W;
                        guide[z(c)].coast >= 0 && !seen.contains(c) && deep(c)) {
                        seen.insert(c);
                        q.push_back(c);
                    }
            }
            if (!sea || at_cell < 0 || (!last && far < done + 5))
                continue;
            const i64 value = move_.gain - cost + 60 * far;
            if (value <= top)
                continue;
            top = value;
            pick = move_;
            reach = far;
            bed = std::move(q);
            bed.push_back(at_cell);
        }
        if (reach >= 0)
            apply(pick, cx, cy);
        return reach;
    }

    std::uint64_t taste_;
    std::vector<i32> used_;  ///< how many cells each source has given
    std::vector<i32> shown_; ///< how often each block() is on the canvas
    i32 strict_ = 1;         ///< weight of the barren ground in the guide
    bool mending_ = false;
};

} // namespace anno::sim_load::paint
