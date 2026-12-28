#include "island_builder.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <future>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <utility>

#include <anno/formats/game_source.hpp>

#include "island_geology.hpp"
#include "island_painter.hpp"

namespace anno::sim_load {

namespace {

using namespace paint;

/// `f(i)` for every i below n, on all processor cores but `spare`.
template <class F> void on_all_cores(std::size_t n, const F& f, unsigned spare = 0) {
    std::atomic<std::size_t> next = 0;
    std::vector<std::future<void>> workers;
    const unsigned cores = std::thread::hardware_concurrency();
    for (std::size_t t = std::min<std::size_t>(n, cores > spare ? cores - spare : 1u); t > 0; --t) {
        workers.push_back(std::async(std::launch::async, [&] {
            for (std::size_t i = next++; i < n; i = next++)
                f(i);
        }));
    }
    for (auto& w : workers)
        w.get();
}

/// What an island of a climate should have (shares measured on the originals).
struct Wish {
    double land, mountains, barren;
    i32 rivers, cells_per_river, barren_cap;
};
constexpr std::array<Wish, 6> kWish{{
    {0.40, 0.09, 0.00, 0, 1, 0},        // Polar
    {0.43, 0.09, 0.06, 2, 14000, 80},   // Tundra
    {0.43, 0.12, 0.03, 5, 13000, 60},   // Nord
    {0.43, 0.075, 0.12, 1, 20000, 120}, // Prairie
    {0.43, 0.13, 0.08, 4, 16000, 100},  // Jungle
    {0.43, 0.11, 0.18, 2, 25000, 200},  // Steppe
}};

std::vector<double> box_mean(const std::vector<double>& v, i32 w, i32 r) {
    std::vector<double> t(v.size()), out(v.size());
    const i32 h = i32(v.size()) / w;
    for (i32 y = 0; y < h; ++y) {
        double s = 0;
        for (i32 x = -r; x < w; ++x) {
            if (x + r < w)
                s += v[z(y * w + x + r)];
            if (x - r - 1 >= 0)
                s -= v[z(y * w + x - r - 1)];
            if (x >= 0)
                t[z(y * w + x)] = s;
        }
    }
    for (i32 x = 0; x < w; ++x) {
        double s = 0;
        for (i32 y = -r; y < h; ++y) {
            if (y + r < h)
                s += t[z((y + r) * w + x)];
            if (y - r - 1 >= 0)
                s -= t[z((y - r - 1) * w + x)];
            if (y >= 0)
                out[z(y * w + x)] = s / double((2 * r + 1) * (2 * r + 1));
        }
    }
    return out;
}

/// Sets whole original mountains on the planned ranges, the largest first, with passes in between.
void place_massifs(Canvas& cv, const Plan& p, double budget, i32 barren_cap) {
    const i32 W = p.W;
    std::vector<std::pair<double, i32>> cum;
    double sum = 0;
    for (i32 c = 0; c < W * W; ++c) {
        const double r = double(p.relief[z(c)]);
        if (r > 0.12) {
            sum += r * r;
            cum.push_back({sum, c});
        }
    }
    if (cum.empty() || cv.lib.massifs.empty())
        return;
    std::vector<u8> taken(z(W * W), 0);
    std::map<std::array<i32, 2>, i32>
        used; // {original, area}: the same mountain (or its turned twin) again
    const std::uint64_t taste = cv.rng.next(); // every island favours other mountains
    double left = budget;
    const double small = std::min(250.0, budget / 5);
    i32 ores = std::max(4, i32(budget / 250)); // mines the island must have at least
    auto commit_massif = [&](i32 mi, i32 ox, i32 oy) {
        const Massif& m = cv.lib.massifs[z(mi)];
        ++used[{m.src / 2, m.area}];
        left -= m.area;
        ores -= m.ores;
        const i32 id = i32(cv.pl.size());
        cv.pl.push_back({m.src, ox - m.x0, oy - m.y0});
        for (i32 y = 0; y < m.h; ++y)
            for (i32 x = 0; x < m.w; ++x) {
                if (!m.cells[z(y * m.w + x)])
                    continue;
                const i32 cx = x + ox, cy = y + oy;
                cv.cell[z(cy * W + cx)] = id;
                cv.locked[z(cy * W + cx)] = 1;
                for (i32 dy = -4; dy <= 4; ++dy)
                    for (i32 dx = -4; dx <= 4; ++dx)
                        taken[z((cy + dy) * W + cx + dx)] = 1;
            }
    };
    // On Huge continents (384x384 / 448x448), tectonic ridges sit deep inland (70-130 tiles from
    // shore). Seed one authentic ore-bearing coastal foothill massif per land quadrant (10-30 tiles
    // inland, keeping a 9+ tile flat coastal beach intact) so any coastal Kontor has practical
    // access to Stone Quarries and early-game Mines without marching 4 Market Halls inland.
    if (W >= 384) {
        std::vector<u8> sea(z(W * W));
        std::int64_t sum_x = 0, sum_y = 0, land_n = 0;
        for (i32 c = 0; c < W * W; ++c) {
            sea[z(c)] = !p.land[z(c)];
            if (p.land[z(c)]) {
                sum_x += c % W;
                sum_y += c / W;
                ++land_n;
            }
        }
        if (land_n > 0) {
            const auto sea_dist = chamfer(sea, W); // exact 5 * tiles from water
            const i32 lcx = i32(sum_x / land_n), lcy = i32(sum_y / land_n);
            std::array<std::vector<i32>, 4> q_cands;
            for (i32 c = 0; c < W * W; ++c) {
                if (!p.land[z(c)])
                    continue;
                const i32 d = sea_dist[z(c)];
                if (d < 12 * 5 || d > 38 * 5)
                    continue;
                const i32 q = ((c % W) >= lcx ? 1 : 0) | ((c / W) >= lcy ? 2 : 0);
                q_cands[z(q)].push_back(c);
            }
            for (i32 q = 0; q < 4 && left > 200; ++q) {
                const auto& bucket = q_cands[z(q)];
                if (bucket.empty())
                    continue;
                double best = 0;
                std::array<i32, 3> pick{-1, 0, 0};
                const double max_coastal_area = std::min(left * 0.35, 1900.0);
                for (i32 t = 0; t < 500; ++t) {
                    const i32 mi = i32(cv.rng.range(std::uint32_t(cv.lib.massifs.size())));
                    const Massif& m = cv.lib.massifs[z(mi)];
                    if (m.ores <= 0 || m.area < 120 || m.area > max_coastal_area)
                        continue;
                    if (barren_cap > 0 && m.bare > barren_cap)
                        continue;
                    const auto it = used.find({m.src / 2, m.area});
                    const i32 before = it == used.end() ? 0 : it->second;
                    if (before * m.area >= 150)
                        continue;
                    const i32 c = bucket[z(cv.rng.range(std::uint32_t(bucket.size())))];
                    const i32 ox = c % W - m.w / 2, oy = c / W - m.h / 2;
                    double rel_sum = 0;
                    i32 n = 0, min_sea = W * 5;
                    bool ok = true;
                    for (i32 y = 0; y < m.h && ok; ++y)
                        for (i32 x = 0; x < m.w; ++x) {
                            if (!m.cells[z(y * m.w + x)])
                                continue;
                            const i32 cx = x + ox, cy = y + oy;
                            if (cx < 0 || cy < 0 || cx >= W || cy >= W ||
                                p.coast[z(cy * W + cx)] < 9 || taken[z(cy * W + cx)]) {
                                ok = false;
                                break;
                            }
                            min_sea = std::min(min_sea, sea_dist[z(cy * W + cx)]);
                            rel_sum += double(p.relief[z(cy * W + cx)]);
                            ++n;
                        }
                    if (!ok || n == 0 || min_sea > 30 * 5)
                        continue;
                    const double coast_fit = 1.0 / (1.0 + double(std::max(0, min_sea - 11 * 5)) / 40.0);
                    const double ore_bonus = m.ores >= 2 ? 2.6 : 1.0;
                    const double borrow_pen = m.borrowed ? (cv.lib.narrow ? 0.7 : 0.3) : 1.0;
                    const i32 liking = i32(
                        SplitMix64(taste + std::uint64_t(m.src / 2 * 65536 + m.area)).range(1024));
                    const double score = (0.35 + rel_sum / n) * coast_fit * ore_bonus * borrow_pen *
                                         std::sqrt(double(m.area)) *
                                         (0.45 + 0.55 * double(liking) / 1024) /
                                         (1.0 + 3.0 * before);
                    if (score > best) {
                        best = score;
                        pick = {mi, ox, oy};
                    }
                }
                if (pick[0] >= 0)
                    commit_massif(pick[0], pick[1], pick[2]);
            }
        }
    }
    for (i32 round = 0; round < 80 && (left > 40 || ores > 0); ++round) {
        double best = 0;
        std::array<i32, 3> pick{-1, 0, 0};
        for (i32 t = 0; t < 700; ++t) {
            const i32 mi = i32(cv.rng.range(std::uint32_t(cv.lib.massifs.size())));
            const Massif& m = cv.lib.massifs[z(mi)];
            if (m.area > std::max(left * 1.15, ores > 0 ? 150.0 : 0.0) ||
                (left <= 40 && m.ores == 0))
                continue;
            if (m.area < small && (ores <= 0 || m.ores == 0))
                continue; // rock clumps on the plain only where a mine is still missing
            const auto it = used.find({m.src / 2, m.area});
            const i32 before = it == used.end() ? 0 : it->second;
            if (before * m.area >= 150)
                continue; // no large mountain twice
            const double q = double(cv.rng.next() >> 11) / 9007199254740992.0 * sum;
            const i32 c = std::lower_bound(cum.begin(), cum.end(), std::pair{q, 0})->second;
            if (barren_cap > 0 && m.bare > barren_cap)
                continue; // mountains stay whole, so this patch could not be broken up
            const i32 ox = c % W - m.w / 2, oy = c / W - m.h / 2;
            double score = 0;
            i32 n = 0;
            bool ok = true;
            for (i32 y = 0; y < m.h && ok; ++y)
                for (i32 x = 0; x < m.w; ++x) {
                    if (!m.cells[z(y * m.w + x)])
                        continue;
                    const i32 cx = x + ox, cy = y + oy;
                    if (cx < 0 || cy < 0 || cx >= W || cy >= W || p.coast[z(cy * W + cx)] < 9 ||
                        taken[z(cy * W + cx)]) {
                        ok = false;
                        break;
                    }
                    score += double(p.relief[z(cy * W + cx)]);
                    ++n;
                }
            if (!ok)
                continue;
            if (ores > 0)
                score *= m.ores > 0 ? 2.5 : 0.4;
            if (m.borrowed)
                score *= cv.lib.narrow ? 0.7 : 0.3;
            // prefer large mountains that fill the range, and ones not shown yet
            const i32 liking =
                i32(SplitMix64(taste + std::uint64_t(m.src / 2 * 65536 + m.area)).range(1024));
            score = score / n * std::sqrt(double(m.area) * std::sqrt(double(m.area))) *
                    (0.35 + 0.65 * double(liking) / 1024) / (1.0 + 3.0 * before);
            if (score > best) {
                best = score;
                pick = {mi, ox, oy};
            }
        }
        if (pick[0] < 0)
            break;
        commit_massif(pick[0], pick[1], pick[2]);
    }
}

/// Paints up to `want` rivers along the planned valleys and marks their beds in the guide.
void lay_rivers(Canvas& cv, const Plan& p, i32 want) {
    const i32 W = p.W;
    if (cv.lib.river_spots.empty())
        return;
    i32 n = 0;
    std::vector<u8> bed(z(W * W), 0);
    const auto d = chamfer(cv.locked, W);
    for (const auto& r : p.rivers) {
        if (n >= want)
            break;
        std::vector<i32> path;
        bool clash = false;
        for (std::size_t i = 0; i < r.size() && !clash; ++i) {
            if (d[z(r[i])] < 5 * 8)
                break; // springs at the foot of the mountains
            const i32 b = i + 1 < r.size() ? r[i + 1] : r[i];
            for (const i32 c : {r[i], (r[i] / W + b / W) / 2 * W + (r[i] % W + b % W) / 2})
                if (p.coast[z(c)] >= 3)
                    path.push_back(c);
            for (i32 dy = -15; dy <= 15; dy += 3)
                for (i32 dx = -15; dx <= 15; dx += 3) {
                    const i32 x = r[i] % W + dx, y = r[i] / W + dy;
                    clash |= x >= 0 && y >= 0 && x < W && y < W && bed[z(y * W + x)];
                }
        }
        if (clash || path.size() < 30)
            continue;
        const auto water = cv.grow_river(path);
        for (const i32 c : water)
            bed[z(c)] = 1;
        n += !water.empty();
    }
    const auto dr = chamfer(bed, W);
    for (std::size_t k = 0; k < dr.size(); ++k) {
        cv.guide[k].river = u8(std::min(7, dr[k] / 5));
        if (dr[k] <= 5 * 3 && cv.cell[k] > 0)
            cv.locked[k] = 1;
    }
}

/// Forest, meadow and barren ground. Wetness is ranked against its own surroundings (about 70
/// cells), so every district gets the originals' whole mix, on a small island as on a continent.
void plan_ecology(Canvas& cv, const Plan& p, double barren, std::uint64_t seed) {
    const i32 W = p.W;
    SplitMix64 rng(seed);
    const std::uint64_t s = rng.next();
    static constexpr i32 kWind[8][2] = {{1, 0},  {1, 1},   {0, 1},  {-1, 1},
                                        {-1, 0}, {-1, -1}, {0, -1}, {1, -1}};
    const auto& wind = kWind[rng.range(8)];
    std::vector<double> m(z(W * W)), one(m.size()), sq(m.size());
    for (i32 y = 0; y < W; ++y)
        for (i32 x = 0; x < W; ++x) {
            const std::size_t k = z(y * W + x);
            double v = double(smooth_noise_1024(x, y, 34, s)) / 512 +
                       0.7 * double(smooth_noise_1024(x, y, 15, s + 1)) / 512 +
                       0.35 * double(smooth_noise_1024(x, y, 7, s + 2)) / 512;
            double shadow = 0; // rain falls on the windward side
            for (i32 q = 6; q <= 36; q += 6) {
                const i32 ux = x - wind[0] * q, uy = y - wind[1] * q;
                if (ux >= 0 && uy >= 0 && ux < W && uy < W)
                    shadow = std::max(shadow, double(p.relief[z(uy * W + ux)]));
            }
            v += 0.12 * (7 - cv.guide[k].river) - 0.8 * shadow;
            const bool land = p.coast[k] >= 3 && !cv.locked[k];
            m[k] = land ? v : 0;
            one[k] = land;
            sq[k] = land ? v * v : 0;
        }
    const auto a = box_mean(m, W, 35), b = box_mean(one, W, 35), c = box_mean(sq, W, 35);
    std::vector<u8> poor(m.size(), 0);
    for (std::size_t k = 0; k < m.size(); ++k) {
        Feat& g = cv.guide[k];
        if (one[k] == 0)
            continue;
        const double mean = a[k] / b[k], var = std::max(1e-6, c[k] / b[k] - mean * mean);
        const double dev = (m[k] - mean) / std::sqrt(var) * 1.25,
                     rank = 0.5 + 0.5 * dev / std::sqrt(1 + dev * dev);
        const auto q = std::size_t(std::clamp(rank * 100, 0.0, 100.0));
        g.veg = u8(cv.lib.veg_q[q]);
        g.pasture = u8(cv.lib.pas_q[100 - q]);
        poor[k] = rank < barren;
    }
    const auto bar = box_percent(poor, W, 2);
    for (std::size_t k = 0; k < m.size(); ++k)
        cv.guide[k].barren = u8(bar[k]);
}

/// All cells with lo <= guide.coast <= hi, nearest to the painted ones first (so patches grow
/// outwards).
std::vector<i32> growth_order(const Canvas& cv, i32 lo, i32 hi) {
    const i32 W = cv.W;
    std::vector<i32> out;
    std::vector<u8> seen(cv.cell.size(), 0);
    const auto enter = [&](i32 c) {
        if (seen[z(c)] || cv.guide[z(c)].coast < lo || cv.guide[z(c)].coast > hi)
            return;
        seen[z(c)] = 1;
        out.push_back(c);
    };
    std::size_t done = 0;
    const auto flood = [&] {
        for (; done < out.size(); ++done) {
            const i32 c = out[done], x = c % W, y = c / W;
            if (x + 1 < W)
                enter(c + 1);
            if (y + 1 < W)
                enter(c + W);
            if (x > 0)
                enter(c - 1);
            if (y > 0)
                enter(c - W);
        }
    };
    for (i32 c = 0; c < W * W; ++c)
        if (cv.cell[z(c)] > 0)
            enter(c);
    flood();
    for (i32 c = 0; c < W * W; ++c) {
        enter(c);
        flood();
    }
    return out;
}

/// Southern rivers: where two stretches met, the bed can be a step too high and hide the water; dig
/// it through.
void dig_through(const Canvas& cv, std::vector<u8>& H) {
    const i32 W = cv.W;
    std::vector<i32> part(H.size(), -1), from(H.size(), -1), whole;
    const auto root = [&](i32 a) {
        while (whole[z(a)] != a)
            a = whole[z(a)];
        return a;
    };
    const auto spread = [&](std::vector<i32>& q, const auto& enter) {
        for (std::size_t i = 0; i < q.size(); ++i)
            for (i32 dy = -1; dy <= 1; ++dy)
                for (i32 dx = -1; dx <= 1; ++dx) {
                    const i32 x = q[i] % W + dx, y = q[i] / W + dy;
                    if (x >= 0 && y >= 0 && x < W && y < W && enter(q[i], y * W + x))
                        q.push_back(y * W + x);
                }
    };
    std::vector<i32> shore;
    for (i32 k = 0; k < W * W; ++k) {
        if (H[z(k)] > 36)
            continue;
        shore.push_back(k);
        if (part[z(k)] >= 0)
            continue;
        const i32 id = i32(whole.size());
        whole.push_back(id);
        part[z(k)] = id;
        std::vector<i32> q{k};
        spread(q, [&](i32, i32 n) {
            if (H[z(n)] > 36 || part[z(n)] >= 0)
                return false;
            part[z(n)] = id;
            return true;
        });
    }
    std::vector<i32> far(H.size(), 0);
    spread(shore, [&](i32 a, i32 n) {
        if (part[z(n)] < 0) {
            if (H[z(n)] > 42 || cv.guide[z(n)].coast < 2 || far[z(a)] >= 3)
                return false;
            part[z(n)] = part[z(a)];
            from[z(n)] = a;
            far[z(n)] = far[z(a)] + 1;
            return true;
        }
        const i32 ra = root(part[z(a)]), rn = root(part[z(n)]);
        if (ra == rn)
            return false;
        whole[z(ra)] = rn;
        for (i32 c : {a, n})
            for (; c >= 0 && H[z(c)] > 36; c = from[z(c)])
                H[z(c)] = 36;
        return false;
    });
}

/// Which ores stay: a limited number, well apart, always the one farthest from the others next.
/// Every quarter of a large island that has a mountain gets one, and the island has at least
/// `req.min_ores`.
std::vector<LoadedScpTemplate::OreRec> choose_ores(std::vector<LoadedScpTemplate::OreRec> all,
                                                   const std::vector<u8>& H,
                                                   const IslandRequest& req) {
    const i32 W = req.size, apart = W >= 384 ? 10 : 12;
    const std::size_t most = W >= 384 ? 32 : 16;
    std::vector<LoadedScpTemplate::OreRec> out;
    const auto away = [&](i32 x, i32 y) {
        i32 d = 2 * W;
        for (const auto& o : out)
            d = std::min(d, std::max(std::abs(i32(o.x) - x), std::abs(i32(o.y) - y)));
        return d;
    };
    std::vector<i32> sea_dist;
    if (W >= 384) {
        std::vector<u8> sea(H.size(), 0);
        for (std::size_t k = 0; k < H.size(); ++k)
            sea[k] = H[k] <= 16;
        sea_dist = chamfer(sea, W); // exact 5 * tiles from water
        // Preserve up to 2 well-separated coastal ores per quadrant first so coastal foothill
        // massifs keep both Iron and Salt faces instead of being crowded out by deep highlands.
        const i32 half = W / 2;
        for (i32 q = 0; q < 4; ++q) {
            const i32 qx0 = (q % 2) * half, qy0 = (q / 2) * half;
            for (i32 slot = 0; slot < 2 && out.size() < most; ++slot) {
                std::size_t best_i = all.size();
                i32 best_d = 46 * 5;
                for (std::size_t i = 0; i < all.size(); ++i) {
                    const i32 ox = std::clamp(i32(all[i].x), 0, W - 1);
                    const i32 oy = std::clamp(i32(all[i].y), 0, W - 1);
                    if (ox / half * half != qx0 || oy / half * half != qy0)
                        continue;
                    const i32 sd = sea_dist[z(oy * W + ox)];
                    if (sd <= best_d && away(ox, oy) >= apart) {
                        best_d = sd;
                        best_i = i;
                    }
                }
                if (best_i >= all.size())
                    break;
                out.push_back(all[best_i]);
                all.erase(all.begin() + std::ptrdiff_t(best_i));
            }
        }
    }
    while (out.size() < most && !all.empty()) {
        std::size_t pick = 0;
        i32 far = -1;
        for (std::size_t i = 0; i < all.size(); ++i)
            if (const i32 d = away(i32(all[i].x), i32(all[i].y)); d > far) {
                far = d;
                pick = i;
            }
        if (far < apart && out.size() >= req.min_ores)
            break;
        out.push_back(all[pick]);
        all.erase(all.begin() + std::ptrdiff_t(pick));
    }
    // a new one on the highest rock of the area, if there are at least `rocks` cells of it
    const auto add = [&](i32 x0, i32 y0, i32 size, i32 rocks, i32 max_sea_5) {
        i32 n = 0, top = -1, top_score = -1;
        const i32 min_sep = W >= 384 ? 10 : 12;
        for (i32 y = y0; y < y0 + size; ++y)
            for (i32 x = x0; x < x0 + size; ++x) {
                const std::size_t idx = z(y * W + x);
                const u8 h = H[idx];
                if (h < 64)
                    continue;
                if (max_sea_5 > 0 && !sea_dist.empty() && sea_dist[idx] > max_sea_5)
                    continue;
                ++n;
                if (h > 144 || away(x, y) < min_sep)
                    continue;
                if (max_sea_5 > 0 && !sea_dist.empty()) {
                    // Prefer buildable mountain flanks near flat ground (h==48) and close to coast.
                    bool near_flat = false;
                    for (i32 dy = -3; dy <= 3 && !near_flat; ++dy)
                        for (i32 dx = -3; dx <= 3; ++dx) {
                            const i32 nx = x + dx, ny = y + dy;
                            if (nx >= 0 && ny >= 0 && nx < W && ny < W && H[z(ny * W + nx)] == 48) {
                                near_flat = true;
                                break;
                            }
                        }
                    const i32 sc = (near_flat ? 10000 : 0) + (max_sea_5 - sea_dist[idx]) * 4 +
                                   i32(h <= 128 ? h : 128);
                    if (top < 0 || sc > top_score) {
                        top = y * W + x;
                        top_score = sc;
                    }
                } else if (top < 0 || h > H[z(top)]) {
                    top = y * W + x;
                }
            }
        if (n < rocks || top < 0)
            return false;
        out.push_back(
            {float(top % W), float(top / W), float(H[z(top)]) * 0.25f, req.default_ore_type, 450u});
        return true;
    };
    const i32 half = W / 2;
    for (i32 q = 0; q < 4 && W >= 256; ++q) {
        const i32 x0 = q % 2 * half, y0 = q / 2 * half;
        if (W >= 384 && !sea_dist.empty()) {
            auto coastal_in_q = [&]() {
                i32 cnt = 0;
                for (const auto& o : out) {
                    const i32 ox = std::clamp(i32(o.x), 0, W - 1);
                    const i32 oy = std::clamp(i32(o.y), 0, W - 1);
                    if (ox / half * half == x0 && oy / half * half == y0 &&
                        sea_dist[z(oy * W + ox)] <= 48 * 5)
                        ++cnt;
                }
                return cnt;
            };
            while (coastal_in_q() < 2 && out.size() < most && add(x0, y0, half, 30, 48 * 5)) {
            }
        }
        if (std::none_of(out.begin(), out.end(), [&](const auto& o) {
                return i32(o.x) / half * half == x0 && i32(o.y) / half * half == y0;
            }))
            add(x0, y0, half, 40, 0);
    }
    while (out.size() < req.min_ores && add(0, 0, W, 1, 0)) {
    }
    return out;
}

/// Even ground up to the mountains: small hills, dry hollows and puddles go to building height.
/// The planned mountains, everything higher than `top`, places with an ore and waters stay.
void level_ground(const Canvas& cv, const std::vector<LoadedScpTemplate::OreRec>& ores,
                  const std::vector<u8>& wet, u8 top, std::vector<u8>& H, std::vector<u16>& G,
                  std::vector<PlacedItem>& gel) {
    constexpr u8 kEven = 48;
    const i32 W = cv.W;
    std::vector<u8> seen(H.size(), 0), ore(seen), levelled(seen);
    for (const auto& o : ores)
        ore[z(i32(o.y) * W + i32(o.x))] = 1;
    std::vector<std::size_t> part;
    for (std::size_t k0 = 0; k0 < H.size(); ++k0) {
        if (seen[k0] || H[k0] == kEven)
            continue;
        const bool hill = H[k0] > kEven;
        bool stays = false, water = false;
        seen[k0] = 1;
        part.assign(1, k0);
        for (std::size_t i = 0; i < part.size(); ++i) {
            const std::size_t k = part[i];
            stays |= hill ? H[k] > top || cv.guide[k].mtn < 3 || ore[k] : wet[k] != 0;
            water |= H[k] <= 36;
            const i32 x = i32(k) % W, y = i32(k) / W;
            for (i32 v = std::max(0, y - 1); v <= std::min(W - 1, y + 1); ++v)
                for (i32 u = std::max(0, x - 1); u <= std::min(W - 1, x + 1); ++u) {
                    const std::size_t n = z(v * W + u);
                    if (!seen[n] && H[n] != kEven && (H[n] > kEven) == hill) {
                        seen[n] = 1;
                        part.push_back(n);
                    }
                }
        }
        if (stays || (water && part.size() >= 40))
            continue;
        for (const std::size_t k : part) {
            H[k] = kEven;
            levelled[k] = 1;
        }
    }
    // Ground pictures that look like a hump (69) or like a mountain top become plain dry ground.
    for (i32 y = 0; y + 1 < W; ++y)
        for (i32 x = 0; x + 1 < W; ++x) {
            const std::size_t k = z(y * W + x), corners[] = {k, k + 1, k + z(W), k + z(W) + 1};
            if (cv.guide[k].mtn < 3 ||
                std::any_of(corners, corners + 4, [&](std::size_t n) { return H[n] != kEven; }))
                continue;
            const i32 picture = G[k] >> 8;
            const bool peak = picture == 19 || picture == 20 || (picture >= 77 && picture <= 81) ||
                             picture == 104 || picture == 105;
            if (picture == 69 || (peak && std::any_of(corners, corners + 4,
                                                     [&](std::size_t n) { return levelled[n]; })))
                G[k] = u16(64 << 8 | (G[k] & 255));
        }
    std::erase_if(gel, [&](PlacedItem& it) {
        if (!levelled[z(it.y * W + it.x)])
            return false;
        it.state = u16(kEven << 8 | (it.state & 255));
        const i32 a = it.anlage & 4095;
        return (a >= 1505 && a <= 1534) || (a >= 1580 && a <= 1602); // crags stand on mountains only
    });
}

/// The painted canvas as an island file.
std::optional<std::vector<u8>> finish(const Canvas& cv, const IslandRequest& req,
                                      const sim::TypeRegistry& types) {
    const i32 W = cv.W;
    std::vector<u8> H(z(W * W), 0), F(H);
    std::vector<u16> G(H.size(), 0);
    std::vector<PlacedItem> gel, wat;
    std::vector<LoadedScpTemplate::OreRec> ores;
    const auto shown = [&](i32 x, i32 y) -> const Placement& {
        return cv.pl[z(cv.cell[z(y * W + x)])];
    };
    for (i32 y = 0; y < W; ++y)
        for (i32 x = 0; x < W; ++x) {
            const Placement& p = shown(x, y);
            if (cv.look(p, x, y) == nullptr)
                continue;
            const Skin& s = cv.skin(p, x, y);
            H[z(y * W + x)] = s.h[0];
            F[z(y * W + x)] = s.fertility;
            G[z(y * W + x)] = s.ground;
            const auto copy = [&](const std::vector<PlacedItem>& v, bool foreign_plants,
                                  std::vector<PlacedItem>& out) {
                const auto [from, to] = items_on(v, x - p.ox, y - p.oy);
                for (auto i = from; i != to; ++i) {
                    if (foreign_plants && !cv.lib.native[i->anlage & 4095u])
                        continue;
                    PlacedItem it = *i;
                    it.x = u16(x);
                    it.y = u16(y);
                    const auto [fw, fh] = object_footprint(types, it.anlage, it.rotation);
                    i32 mine = 0;
                    for (i32 dy = 0; dy < fh; ++dy)
                        for (i32 dx = 0; dx < fw; ++dx)
                            mine += x + dx < W && y + dy < W && shown(x + dx, y + dy).same(p);
                    if (mine * 3 >= fw * fh * 2)
                        out.push_back(it); // a rock with a cut-off corner stays, half a rock goes
                }
            };
            const Source& s0 = *cv.lib.src[z(p.src)];
            copy(s0.gel, z(p.src) >= cv.lib.own, gel);
            copy(s0.wat, false, wat);
        }
    if (cv.lib.narrow)
        dig_through(cv, H);
    // river beds whose water piece was cut off get a new one
    std::vector<u8> wet(H.size(), 0);
    for (const PlacedItem& it : wat) {
        if (it.anlage == 2708)
            continue;
        const auto [fw, fh] = object_footprint(types, it.anlage, it.rotation);
        for (i32 y = it.y; y < std::min(it.y + i32(fh), W); ++y)
            for (i32 x = it.x; x < std::min(it.x + i32(fw), W); ++x)
                wet[z(y * W + x)] = 1;
    }
    for (i32 y = 1; y + 2 < W; ++y)
        for (i32 x = 1; x + 2 < W; ++x) {
            const std::size_t k = z(y * W + x);
            const i32 low = std::min({H[k], H[k + 1], H[k + z(W)], H[k + z(W) + 1]});
            if (wet[k] || low < 28 || low > 36 || cv.guide[k].coast < 2 || cv.guide[k].river > 1)
                continue;
            wat.push_back(PlacedItem{u16(x - 1), u16(y - 1), 2701, 0, 0, u16(32 << 8)});
            for (i32 dy = -1; dy <= 1; ++dy)
                for (i32 dx = -1; dx <= 1; ++dx)
                    wet[z((y + dy) * W + x + dx)] = 1;
        }
    std::set<std::array<i32, 3>> once;
    for (const Placement& p : cv.pl) {
        if (p.src < 0 || !once.insert({p.src, p.ox, p.oy}).second)
            continue;
        for (auto ore : cv.lib.src[z(p.src)]->ores) {
            const i32 x = i32(ore.x) + p.ox, y = i32(ore.y) + p.oy;
            if (x < 0 || y < 0 || x >= W || y >= W || !shown(x, y).same(p))
                continue;
            ore.x += float(p.ox);
            ore.y += float(p.oy);
            ores.push_back(ore);
        }
    }
    level_ground(cv, ores, wet, hill_top(req.climate), H, G, gel);
    ores = choose_ores(std::move(ores), H, req);
    smooth_and_boost_island_fertility(req.size, req.size, req.climate, H, F);
    return serialize_insel5(req.size, req.size, req.climate, H, G, F, gel, wat, ores);
}

std::optional<std::vector<u8>> build_island(const IslandRequest& req, const Library& lib,
                                            const GroundColours& gc,
                                            const sim::TypeRegistry& types,
                                            const std::atomic<bool>* stop) {
    const i32 W = req.size;
    const Wish& wish = kWish[req.climate];
    const Plan p = Geology(W, req.seed * 1000003 + req.climate)
                       .run(wish.land * (0.84 + 0.02 * double(req.seed * 7 % 11)));
    const double land = double(std::count(p.land.begin(), p.land.end(), 1));
    Canvas cv(lib, gc, W, req.seed);
    cv.stop = stop;
    for (std::size_t k = 0; k < p.coast.size(); ++k)
        cv.guide[k].coast = p.coast[k];
    place_massifs(cv, p, land * wish.mountains, wish.barren_cap);
    const auto dm = chamfer(cv.locked, W);
    for (std::size_t k = 0; k < dm.size(); ++k)
        cv.guide[k].mtn = std::int8_t(std::min(9, dm[k] / 5 + 2));
    lay_rivers(cv, p, std::min(wish.rivers, i32(land / wish.cells_per_river + 0.5)));
    plan_ecology(cv, p, wish.barren, req.seed + 77);

    constexpr i32 kTries = 6000;
    for (std::size_t k = 0; k < cv.cell.size(); ++k)
        if (cv.cell[k] < 0 && cv.guide[k].coast <= -12)
            cv.cell[k] = 0;
    cv.fill(growth_order(cv, -11, 6), kTries);
    cv.fill(growth_order(cv, 7, 15), 5000);
    if (cv.stopped())
        return std::nullopt; // not every cell is painted: nothing below can work with that
    for (const i32 threshold : {300, 150, 80, 80})
        cv.repair(threshold, kTries);
    if (wish.barren_cap > 0) {
        cv.tame(wish.barren_cap, kTries);
        for (const i32 threshold : {250, 250, 200})
            cv.mend(threshold, kTries); // the cuts made there
    }
    return finish(cv, req, types);
}

std::mutex g_island_builder_mu;
std::map<IslandRequest, std::vector<u8>> g_island_builder_kept;
std::filesystem::path g_island_builder_kept_from;

} // namespace

void clear_island_builder_cache() {
    const std::scoped_lock lock(g_island_builder_mu);
    g_island_builder_kept.clear();
    g_island_builder_kept_from.clear();
}

formats::Result<std::vector<std::vector<std::uint8_t>>, std::string>
build_islands(const std::filesystem::path& game_dir, const IslandTemplates& templates,
              const sim::TypeRegistry& types, std::span<const IslandRequest> requests,
              const std::atomic<bool>* stop) {
    std::vector<std::vector<u8>> out(requests.size());
    if (requests.empty())
        return out;
    const auto stopped = [&] { return stop != nullptr && stop->load(); };
    if (stopped())
        return std::string("not wanted any more");
    const std::scoped_lock lock(g_island_builder_mu);
    if (stopped())
        return std::string("not wanted any more");
    if (std::exchange(g_island_builder_kept_from, game_dir) != game_dir)
        g_island_builder_kept.clear();
    std::vector<std::size_t> order; // of the islands to build
    for (std::size_t i = 0; i < requests.size(); ++i) {
        if (const auto it = g_island_builder_kept.find(requests[i]);
            it != g_island_builder_kept.end())
            out[i] = it->second;
        else
            order.push_back(i);
    }
    if (order.empty())
        return out;
    const auto game = formats::GameSource::open(game_dir);
    if (!game)
        return game.error();
    const auto ground = game.value().textures_path("Felder.tex");
    const auto gc = GroundColours::load(ground);
    if (!gc)
        return "cannot read the ground pictures in " + ground.string();

    std::array<bool, 6> wanted{};
    for (const std::size_t i : order) {
        const IslandRequest& r = requests[i];
        if (r.climate >= 6 || r.size < 64 || r.size > 1024 || r.size % 4 != 0)
            return std::string("an island of this kind cannot be built");
        wanted[r.climate] = true;
    }
    const auto lends = [&](u8 c) { // to a climate of the same half of the world
        for (u8 w = 1; w < 6; ++w)
            if (wanted[w] && c > 0 && (w >= 3) == (c >= 3))
                return true;
        return false;
    };
    std::vector<Original> originals(std::min(templates.summaries.size(), templates.files.size()));
    on_all_cores(originals.size(), [&](std::size_t i) {
        if (stopped())
            return;
        const auto& s = templates.summaries[i];
        const u8 climate = s.info[0];
        if (climate >= 6 || s.w != s.h || s.w < 64 || s.w > 256 || s.w % 4 != 0 ||
            !(wanted[climate] || (s.w >= 128 && lends(climate))))
            return;
        auto t = parse_scp_template(i, templates.files[i], climate, types);
        if (!t || t->has_native_buildings)
            return;
        Original& o = originals[i];
        o.climate = climate;
        o.usable_alone = t->dry_tiles >= 400;
        for (const bool half_turn : {false, true})
            o.sources.push_back(make_source(*t, half_turn, climate >= 3, types, *gc));
        o.heights = std::move(t->heights);
    });
    if (stopped())
        return std::string("not wanted any more");
    std::array<Library, 6> libraries;
    on_all_cores(6, [&](std::size_t c) {
        if (wanted[c] && !stopped())
            libraries[c] = build_library(originals, u8(c));
    });
    if (stopped())
        return std::string("not wanted any more");
    for (std::size_t c = 0; c < 6; ++c)
        if (wanted[c] && (libraries[c].own == 0 || libraries[c].spots[15].empty()))
            return "no original islands of climate " + std::to_string(c);

    // the largest first, so that no core is left waiting for one
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return requests[a].size > requests[b].size;
    });
    on_all_cores(
        order.size(),
        [&](std::size_t k) {
            if (stopped())
                return;
            const IslandRequest& r = requests[order[k]];
            if (auto bytes = build_island(r, libraries[r.climate], *gc, types, stop))
                out[order[k]] = std::move(*bytes);
        },
        stop != nullptr ? 2u : 0u);
    if (stopped())
        return std::string("not wanted any more");
    for (const auto& bytes : out)
        if (bytes.empty())
            return std::string("an island could not be written");
    g_island_builder_kept.clear();
    for (std::size_t i = 0; i < requests.size(); ++i)
        g_island_builder_kept.emplace(requests[i], out[i]);
    return out;
}

} // namespace anno::sim_load
