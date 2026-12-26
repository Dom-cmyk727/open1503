// The plan of an island: tectonics lift it, rivers wear it down, the sea floods the valleys, and
// wind and water decide what grows where. Only + - * / and sqrt are used, and every draw from the
// random numbers is a full expression or stands in a braced list, so every platform gets the same
// plan.
#pragma once

#include <cmath>
#include <queue>

#include "island_painter.hpp"

namespace anno::sim_load::paint {

struct Plan {
    i32 W = 0;
    std::vector<u8> land;
    std::vector<std::int8_t> coast;
    std::vector<float> relief;            ///< 0..1, how mountainous the ground wants to be
    std::vector<std::vector<i32>> rivers; ///< cells from the mouth upstream
};

class Geology {
  public:
    Geology(i32 w, std::uint64_t seed) : W_(w), n_(w / 2), rng_(seed), s_(rng_.next()) {}

    Plan run(double land_share) {
        shape();
        // a little more land than wanted: the sea then rises into the worn valleys
        std::vector<double> q = e_;
        std::sort(q.begin(), q.end());
        const double sea =
            q[std::size_t(double(q.size() - 1) * (1.0 - std::min(0.95, land_share * 1.12)))];
        for (double& v : e_)
            v -= sea;
        erode();
        Plan p;
        p.W = W_;
        flood(p, land_share);
        find_rivers(p);
        return p;
    }

  private:
    struct P {
        double x, y, r;
    };
    double u() { return double(rng_.next() >> 11) / 9007199254740992.0; }
    double u(double a, double b) { return a + (b - a) * u(); }
    /// Smooth noise, -1..1, `f` waves over the island.
    double noise(double x, double y, double f, std::uint64_t k) const {
        const i32 gx = i32((x + 2.0) * 4096.0), gy = i32((y + 2.0) * 4096.0);
        return double(smooth_noise_1024(gx, gy, i32(8192.0 / f), s_ + k * 7919)) / 511.5 - 1.0;
    }
    double fbm(double x, double y, double f, std::uint64_t k) const {
        return (noise(x, y, f, k) + 0.5 * noise(x, y, 2.03 * f, k + 1) +
                0.25 * noise(x, y, 4.1 * f, k + 2)) /
               1.4;
    }
    /// Distance to the chain of capsules `c` in units of their radius.
    static double chain(const std::vector<P>& c, double x, double y, double grow) {
        double best = 1e9;
        for (std::size_t i = 0; i < c.size(); ++i) {
            const P& a = c[i];
            const P& b = c[std::min(i + 1, c.size() - 1)];
            const double dx = b.x - a.x, dy = b.y - a.y, l = dx * dx + dy * dy;
            const double t =
                l > 0 ? std::clamp(((x - a.x) * dx + (y - a.y) * dy) / l, 0.0, 1.0) : 0.0;
            const double ex = x - a.x - t * dx, ey = y - a.y - t * dy,
                         r = (a.r + (b.r - a.r) * t) * grow;
            best = std::min(best, std::sqrt(ex * ex + ey * ey) / r);
        }
        return best;
    }
    /// A wandering line from (x, y) in direction (dx, dy).
    std::vector<P> walk(double x, double y, double dx, double dy, i32 steps, double len,
                        double bend, double r0, double r1) {
        std::vector<P> c{{x, y, u(r0, r1)}};
        double turn = u(-bend, bend);
        for (i32 i = 0; i < steps; ++i) {
            turn = turn * 0.6 + u(-bend, bend);
            const double nx = dx - turn * dy, ny = dy + turn * dx, l = std::sqrt(nx * nx + ny * ny);
            dx = nx / l;
            dy = ny / l;
            x = std::clamp(x + dx * len, -0.62, 0.62);
            y = std::clamp(y + dy * len, -0.62, 0.62);
            c.push_back({x, y, u(r0, r1)});
        }
        return c;
    }
    std::pair<double, double> dir() {
        for (;;) {
            const double x = u(-1, 1), y = u(-1, 1), l = std::sqrt(x * x + y * y);
            if (l > 0.2 && l < 1)
                return {x / l, y / l};
        }
    }

    void shape() {
        std::vector<std::vector<P>> bodies, ridges;
        const auto [dx, dy] = dir();
        bool straits = false;
        std::vector<P> skerries;
        for (i32 i = i32(rng_.range(4)); i > 0; --i) {
            const auto [ax, ay] = dir();
            const double q = u(0.7, 0.8);
            skerries.push_back({ax * q, ay * q, u(0.09, 0.15)});
        }
        switch (rng_.range(6)) {
        case 0: { // a folded range: long, bent, mountains along its back
            auto b = walk(-dx * 0.58, -dy * 0.58, dx, dy, 5, 0.25, 0.45, 0.20, 0.36);
            ridges.push_back(b);
            bodies.push_back(std::move(b));
            break;
        }
        case 1: { // a drowned volcano: a ring open to one side
            std::vector<P> b;
            double x = dx, y = dy;
            const i32 k = 9 + i32(rng_.range(3));
            for (i32 i = 0; i < k; ++i) {
                b.push_back({x * 0.47, y * 0.47, u(0.17, 0.29)});
                const double c = 0.848, s = 0.53; // a turn by 32 degrees
                const double nx = c * x - s * y;
                y = s * x + c * y;
                x = nx;
            }
            ridges.push_back(b);
            bodies.push_back(std::move(b));
            break;
        }
        case 2: { // two massifs and an isthmus
            const double a = u(0.34, 0.48);
            bodies.push_back({{-dx * a, -dy * a, u(0.36, 0.48)},
                              {0, 0, u(0.13, 0.2)},
                              {dx * a, dy * a, u(0.3, 0.44)}});
            ridges.push_back(walk(-dx * a, -dy * a, -dy, dx, 2, 0.15, 0.6, 0.2, 0.3));
            ridges.push_back(walk(dx * a, dy * a, dy, dx, 2, 0.15, 0.6, 0.2, 0.3));
            break;
        }
        case 3: { // an old shield: broad, with peninsulas all around
            bodies.push_back({{u(-0.1, 0.1), u(-0.1, 0.1), u(0.4, 0.5)}});
            for (i32 i = 0, k = 4 + i32(rng_.range(3)); i < k; ++i) {
                const auto [ax, ay] = dir();
                bodies.push_back(walk(ax * 0.3, ay * 0.3, ax, ay, 2, 0.19, 0.7, 0.13, 0.24));
            }
            for (i32 i = 0; i < 3; ++i) {
                const double b = u(-0.35, 0.35), a = u(-0.35, 0.35);
                ridges.push_back(walk(a, b, dx, dy, 2, 0.12, 0.6, 0.15, 0.25));
            }
            break;
        }
        case 4: { // broken land: blocks with narrow straits
            straits = true;
            for (i32 i = 0, k = 4 + i32(rng_.range(2)); i < k; ++i) {
                const auto [ax, ay] = dir();
                const double q = i == 0 ? 0.0 : u(0.36, 0.56);
                bodies.push_back({{ax * q, ay * q, i == 0 ? u(0.34, 0.42) : u(0.19, 0.31)}});
                if (i < 3)
                    ridges.push_back(walk(ax * q, ay * q, dx, dy, 1, 0.14, 0.5, 0.15, 0.25));
            }
            break;
        }
        default: { // a rift: a spine with a side arm, one long inlet
            auto b = walk(-dx * 0.55, -dy * 0.55, dx, dy, 4, 0.27, 0.3, 0.18, 0.3);
            const P m = b[b.size() / 2];
            bodies.push_back(walk(m.x, m.y, -dy, dx, 3, 0.2, 0.4, 0.17, 0.29));
            ridges.push_back(b);
            bodies.push_back(std::move(b));
        }
        }
        // headlands reach out from the body, bays cut in from the sea
        for (i32 i = 1 + i32(rng_.range(4)); i > 0; --i) {
            const auto& b = bodies[rng_.range(std::uint32_t(bodies.size()))];
            const P from = b[rng_.range(std::uint32_t(b.size()))];
            const auto [ax, ay] = dir();
            bodies.push_back(walk(from.x, from.y, ax, ay, 4, 0.17, 0.5, 0.09, 0.16));
        }
        std::vector<std::vector<P>> bays;
        for (i32 i = 1 + i32(rng_.range(4)); i > 0; --i) {
            const auto [ax, ay] = dir();
            bays.push_back({{ax * 0.95, ay * 0.95, u(0.12, 0.24)}});
            const double in = u(0.15, 0.5), side = u(-0.25, 0.25);
            bays.back().push_back({ax * in - ay * side, ay * in + ax * side, u(0.03, 0.10)});
        }
        e_.assign(std::size_t(n_ * n_), 0);
        up_ = e_;
        ridge_ = e_;
        for (i32 j = 0; j < n_; ++j)
            for (i32 i = 0; i < n_; ++i) {
                const double x0 = 2.0 * i / n_ - 1, y0 = 2.0 * j / n_ - 1;
                const double x = x0 + 0.13 * fbm(x0, y0, 3, 10) + 0.035 * fbm(x0, y0, 11, 20);
                const double y = y0 + 0.13 * fbm(x0, y0, 3, 30) + 0.035 * fbm(x0, y0, 11, 40);
                double d = 1e9, d2 = 1e9, r = 1e9;
                for (const auto& b : bodies) {
                    const double q = chain(b, x, y, 1.0);
                    d2 = std::min(d2, std::max(d, q));
                    d = std::min(d, q);
                }
                for (const auto& b : ridges)
                    r = std::min(r, chain(b, x, y, 0.62));
                // capes and coves: ridged noise bites into the shore more than into the interior
                const double bay = 1.0 - 2.0 * std::abs(noise(x0, y0, 6.5, 55));
                double v =
                    1.0 - d + 0.30 * fbm(x0, y0, 4, 50) + 0.24 * bay + 0.16 * fbm(x0, y0, 14, 60);
                if (straits)
                    v -= 0.9 * std::max(0.0, 1.0 - (d2 - d) / 0.35);
                double bite = 9;
                for (const auto& b : bays)
                    bite = std::min(bite, chain(b, x, y, 1.0));
                v -= 2.2 * std::max(0.0, 1.25 - bite);
                for (const P& q : skerries) {
                    const double ex = x - q.x, ey = y - q.y;
                    v = std::max(v, 0.9 * (1.0 - (ex * ex + ey * ey) / (q.r * q.r)));
                }
                const double m = std::sqrt(std::sqrt(
                    x0 * x0 * x0 * x0 + y0 * y0 * y0 * y0)); // a squircle, no straight sides
                if (m > 0.7)
                    v -= 14.0 * (m - 0.7) * (m - 0.7) + 1.2 * (m - 0.7);
                const std::size_t k = std::size_t(j * n_ + i);
                e_[k] = v;
                ridge_[k] = std::max(0.0, 1.0 - r) + 0.25 * std::max(0.0, fbm(x0, y0, 6, 70));
                up_[k] = (std::max(0.0, v) * 0.5 + ridge_[k]) * (1.0 + 0.7 * noise(x0, y0, 24, 80));
            }
    }

    /// Stream-power erosion: rivers cut down where much water flows (implicit scheme along the
    /// drainage).
    void erode() {
        const std::size_t N = e_.size();
        rcv_.assign(N, -1);
        area_.assign(N, 1.0);
        std::vector<double> h(N);
        for (std::size_t k = 0; k < N; ++k)
            h[k] = e_[k] > 0 ? 0.02 + 0.2 * e_[k] : 0.0;
        for (i32 it = 0; it < 14; ++it) {
            drain(h);
            for (const i32 c : order_) { // from the sea upstream
                const std::size_t k = std::size_t(c);
                if (e_[k] <= 0) {
                    h[k] = 0;
                    continue;
                }
                const double a = 0.10 * std::sqrt(area_[k]);
                h[k] = (h[k] + 0.05 * up_[k] + a * h[std::size_t(rcv_[k])]) / (1.0 + a);
            }
        }
        drain(h);
        h_ = std::move(h);
    }

    /// Fills hollows and lets every cell drain to its lowest neighbour (priority flood from the
    /// sea).
    void drain(std::vector<double>& h) {
        using Q = std::pair<double, i32>;
        std::priority_queue<Q, std::vector<Q>, std::greater<>> q;
        std::vector<u8> seen(h.size(), 0);
        order_.clear();
        for (i32 c = 0; c < n_ * n_; ++c)
            if (e_[z(c)] <= 0) {
                rcv_[z(c)] = c;
                seen[z(c)] = 1;
                q.push({0.0, c});
            }
        while (!q.empty()) {
            const auto [level, c] = q.top();
            q.pop();
            order_.push_back(c);
            for (i32 d = 0; d < 8; ++d) {
                static constexpr i32 kX[8] = {1, 0, -1, 0, 1, -1, -1, 1},
                                     kY[8] = {0, 1, 0, -1, 1, 1, -1, -1};
                const i32 x = c % n_ + kX[d], y = c / n_ + kY[d];
                if (x < 0 || y < 0 || x >= n_ || y >= n_)
                    continue;
                const std::size_t k = std::size_t(y * n_ + x);
                if (seen[k])
                    continue;
                seen[k] = 1;
                rcv_[k] = c;
                h[k] = std::max(h[k], level + 1e-6);
                q.push({h[k], i32(k)});
            }
        }
        std::fill(area_.begin(), area_.end(), 1.0);
        for (std::size_t i = order_.size(); i-- > 0;) {
            const std::size_t k = std::size_t(order_[i]);
            if (rcv_[k] != order_[i])
                area_[std::size_t(rcv_[k])] += area_[k];
        }
    }

    [[nodiscard]] double sample(const std::vector<double>& v, i32 x, i32 y) const {
        const double fx = std::clamp(x * 0.5, 0.0, n_ - 1.001),
                     fy = std::clamp(y * 0.5, 0.0, n_ - 1.001);
        const i32 i = i32(fx), j = i32(fy);
        const double a = fx - i, b = fy - j;
        const auto at = [&](i32 p, i32 q) { return v[std::size_t(q * n_ + p)]; };
        return (at(i, j) * (1 - a) + at(i + 1, j) * a) * (1 - b) +
               (at(i, j + 1) * (1 - a) + at(i + 1, j + 1) * a) * b;
    }

    /// The sea rises until `share` of the square is land: worn valleys become coves, ridges capes.
    void flood(Plan& p, double share) {
        const std::size_t N = z(W_ * W_);
        std::vector<double> ground(N);
        for (i32 y = 0; y < W_; ++y)
            for (i32 x = 0; x < W_; ++x) {
                const std::size_t k = std::size_t(y * W_ + x);
                ground[k] = std::min(sample(e_, x, y), 0.02 + 0.6 * sample(h_, x, y));
                if (x < 9 || y < 9 || x >= W_ - 9 || y >= W_ - 9)
                    ground[k] = -9;
            }
        std::vector<double> s = ground;
        std::sort(s.begin(), s.end());
        const double level = std::max(s[std::size_t(double(N - 1) * (1.0 - share))], -8.0);
        p.land.assign(N, 0);
        for (std::size_t k = 0; k < N; ++k)
            p.land[k] = ground[k] > level;
        for (i32 i = 0; i < 2; ++i) { // no slivers: majority of the surroundings
            const auto m = box_percent(p.land, W_, 2);
            for (std::size_t k = 0; k < N; ++k)
                p.land[k] = m[k] >= 50;
        }
        keep_large(p.land, 1, 250);
        // No inlets narrower than 11 cells: painted shores would close them and leave puddles of sea.
        auto open = chamfer(p.land, W_);
        std::vector<u8> wide(N);
        for (std::size_t k = 0; k < N; ++k)
            wide[k] = open[k] >= 6 * 5;
        keep_large(wide, 1, 500);
        open = chamfer(wide, W_);
        for (std::size_t k = 0; k < N; ++k)
            p.land[k] |= open[k] > 7 * 5;
        p.coast = coast_distance(p.land, W_);
        p.relief.assign(N, 0);
        double top = 1e-9;
        for (i32 y = 0; y < W_; ++y)
            for (i32 x = 0; x < W_; ++x) {
                const std::size_t k = std::size_t(y * W_ + x);
                if (p.coast[k] >= 8)
                    p.relief[k] = float(sample(ridge_, x, y) + 1.5 * sample(h_, x, y));
                top = std::max(top, double(p.relief[k]));
            }
        for (float& r : p.relief)
            r = float(r / top);
    }
    /// Turns areas of `what` smaller than `min` cells into the opposite.
    void keep_large(std::vector<u8>& m, u8 what, std::size_t min) const {
        std::vector<u8> seen(m.size(), 0);
        for (i32 c = 0; c < i32(m.size()); ++c) {
            if (seen[z(c)] || m[z(c)] != what)
                continue;
            std::vector<i32> q{c};
            seen[z(c)] = 1;
            for (std::size_t i = 0; i < q.size(); ++i)
                for (const i32 d : {1, -1, W_, -W_}) {
                    const i32 k = q[i] + d;
                    if (k < 0 || k >= i32(m.size()) || (std::abs(d) == 1 && k / W_ != q[i] / W_))
                        continue;
                    if (!seen[z(k)] && m[z(k)] == what) {
                        seen[z(k)] = 1;
                        q.push_back(k);
                    }
                }
            if (q.size() < min)
                for (const i32 k : q)
                    m[z(k)] = !what;
        }
    }

    /// The largest streams, from the mouth up to where they get small.
    void find_rivers(Plan& p) {
        std::vector<std::pair<double, i32>> mouths;
        const auto dry = [&](i32 c) {
            return p.coast[std::size_t((c / n_ * 2) * W_ + c % n_ * 2)] > 0;
        };
        std::vector<std::vector<i32>> up(e_.size());
        for (i32 c = 0; c < n_ * n_; ++c) {
            const i32 r = rcv_[z(c)];
            if (r == c || !dry(c))
                continue;
            if (dry(r))
                up[z(r)].push_back(c);
            else
                mouths.push_back({-area_[z(c)], c});
        }
        std::sort(mouths.begin(), mouths.end());
        for (const auto& [a, m] : mouths) {
            if (p.rivers.size() >= 8 || -a < 260)
                break;
            std::vector<i32> r;
            for (i32 c = m; area_[z(c)] > 60;) {
                r.push_back((c / n_ * 2) * W_ + c % n_ * 2);
                i32 next = -1;
                for (const i32 q : up[z(c)])
                    if (next < 0 || area_[z(q)] > area_[z(next)])
                        next = q;
                if (next < 0)
                    break;
                c = next;
            }
            if (r.size() >= 18)
                p.rivers.push_back(std::move(r));
        }
    }

    i32 W_, n_;
    SplitMix64 rng_;
    std::uint64_t s_;
    std::vector<double> e_, up_, ridge_, h_, area_;
    std::vector<i32> rcv_, order_;
};

} // namespace anno::sim_load::paint
