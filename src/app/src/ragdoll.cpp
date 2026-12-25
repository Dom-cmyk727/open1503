// See ragdoll.hpp.
#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>

#include <anno/app/ragdoll.hpp>

namespace anno::app::ragdoll {

double length(V3 a) {
    return std::sqrt(dot(a, a));
}
V3 unit(V3 a) {
    const double l = length(a);
    return l > 0 ? a * (1 / l) : a;
}

M3 operator*(const M3& a, const M3& b) {
    M3 o{};
    for (std::size_t r = 0; r < 3; ++r) {
        for (std::size_t c = 0; c < 3; ++c) {
            o[3 * r + c] = a[3 * r] * b[c] + a[3 * r + 1] * b[3 + c] + a[3 * r + 2] * b[6 + c];
        }
    }
    return o;
}
V3 operator*(const M3& m, V3 v) {
    return {m[0] * v.x + m[1] * v.y + m[2] * v.z, m[3] * v.x + m[4] * v.y + m[5] * v.z,
            m[6] * v.x + m[7] * v.y + m[8] * v.z};
}
M3 transpose(const M3& m) {
    return {m[0], m[3], m[6], m[1], m[4], m[7], m[2], m[5], m[8]};
}
M3 between(V3 a, V3 b) {
    const auto [x, y, z] = cross(a, b);
    const double k = 1 / std::max(1 + dot(a, b), 1e-3);
    return {1 - k * (y * y + z * z), k * x * y - z,           k * x * z + y,
            k * x * y + z,           1 - k * (x * x + z * z), k * y * z - x,
            k * x * z - y,           k * y * z + x,           1 - k * (x * x + y * y)};
}

double Dice::operator()() { // mulberry32
    a_ += 0x6d2b79f5U;
    std::uint32_t t = (a_ ^ (a_ >> 15U)) * (1U | a_);
    t = (t + (t ^ (t >> 7U)) * (61U | t)) ^ t;
    return (t ^ (t >> 14U)) / 4294967296.0;
}

double lamp(double right, double front, double up) {
    // The artists' lamp, fitted to spots seen in several of the 8 pictures.
    return kAmbient + std::max(0.0, right * 0.682 + front * 0.533 + up * 0.5);
}

double per_px(std::size_t group) {
    return static_cast<double>(render::kTile[0].w) / render::kTile[group].w;
}

namespace {

constexpr double kDiagonal = 0.70710678118654752;
constexpr double kSunX = -0.35, kSunY = -0.5; // a shadow's screen shift per px of height, fitted
constexpr double kCell = 0.5;                 // the carved body's cells, in pixels
// They keep every cell off the pixel edges of all 8 pictures, where rounding could go either way.
constexpr double kOffX = 0.25, kOffY = 0.11, kOffSight = 0.07;

/// One of the 8 pictures and how the body's axes lie in it.
struct View {
    int w = 0, h = 0;
    double ax = 0, ay = 0;
    double rx = 0, ry = 0, nx = 0, ny = 0; // body x and y to the screen's right and to the viewer
    std::vector<std::uint32_t> px;         // 0 = clear
    std::vector<double> front;             // depth of the closest body cell in each pixel

    [[nodiscard]] double right(V3 p) const { return p.x * rx + p.y * ry + ax; }
    [[nodiscard]] double along(V3 p) const { return p.x * nx + p.y * ny; }
    [[nodiscard]] double down(V3 p) const { return along(p) * kFlat - p.z * kUp + ay; }
    [[nodiscard]] double depth(V3 p) const { return along(p) * kUp + p.z * kFlat; }
    /// The pixel at a place of the picture, -1 outside of it.
    [[nodiscard]] int pixel(double x, double y) const {
        return x >= 0 && y >= 0 && x < w && y < h ? static_cast<int>(y) * w + static_cast<int>(x)
                                                  : -1;
    }
    [[nodiscard]] bool solid(double x, double y) const {
        const int q = pixel(x, y);
        return q >= 0 && px.data()[q] != 0;
    }
};
constexpr double kNothing = -1e9; // View::front where there is no body

bool load(const Picture& picture, std::size_t side, View& out) {
    if (!picture.image) {
        return false;
    }
    const render::Rgba& im = *picture.image;
    out.w = im.width;
    out.h = im.height;
    out.ax = picture.ax;
    out.ay = picture.ay;
    const std::size_t n = static_cast<std::size_t>(im.width) * im.height;
    if (n == 0 || im.pixels.size() != 4 * n) {
        return false;
    }
    out.px.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint8_t* c = &im.pixels[4 * i];
        out.px[i] = c[3] < 128 ? 0U
                               : 0xff000000U | static_cast<std::uint32_t>(c[2]) << 16U |
                                     static_cast<std::uint32_t>(c[1]) << 8U | c[0];
    }
    // Forward is (-cos, sin) and left (-sin, -cos) of the side's angle in the ground's axes.
    const double a = static_cast<double>(side) * 0.78539816339744831;
    const double c = std::cos(a), s = std::sin(a);
    out.rx = (s + c) * kDiagonal;
    out.ry = (s - c) * kDiagonal;
    out.nx = (s - c) * kDiagonal;
    out.ny = -(s + c) * kDiagonal;
    return true;
}

/// A cell of the carved body.
struct Cell {
    int id = 0; // in Carving's grid
    V3 at;
    std::array<float, 3> out{};
    float lit = 0, dense = 1; // how much body surrounds it: little = weapon, feather
    float share = 0;
    std::uint32_t rgb = 0;
    std::uint8_t part = 0, other = 0;
    bool skin = false;
};

/// Cuts the body out of its 8 pictures.
struct Carving {
    std::array<View, 8> views;
    std::size_t ref = 0;
    double dx = 0, dy = 0;
    std::vector<Cell> cells;
    // The grid: cell i of an axis is (first + i) * kCell + offset, with kPad empty cells around.
    static constexpr int kPad = 6;
    std::array<int, 3> first{}, size{};
    std::vector<std::uint8_t> full;
    std::vector<std::int32_t> index; // cell + 1

    bool run(const Sides& sides, std::size_t on_screen);
    [[nodiscard]] std::array<int, 26> neighbours() const {
        std::array<int, 26> out{};
        std::size_t n = 0;
        for (int x = -1; x <= 1; ++x) {
            for (int y = -1; y <= 1; ++y) {
                for (int z = -1; z <= 1; ++z) {
                    if (x != 0 || y != 0 || z != 0) {
                        out[n++] = step(x, y, z);
                    }
                }
            }
        }
        return out;
    }

  private:
    [[nodiscard]] int step(int x, int y, int z) const { return (x * size[1] + y) * size[2] + z; }
    template <class Each>
    void sweep(double cell, double shift_x, double shift_y, Each&& each) const;
    void frame();
    bool add(int ix, int iy, int iz, bool only_seen);
    void see(V3 at);
    void refill(std::size_t k, bool all);
    void drop_specks();
    void look();
    double reach_ = 0, top_ = 0;
};

/// Calls each(ix, iy, iz) for every place of a lattice that all pictures cover.
template <class Each>
void Carving::sweep(double cell, double shift_x, double shift_y, Each&& each) const {
    struct Column {
        std::vector<int> lo, hi; // opaque rows of each column of a picture
    };
    std::array<Column, 8> cols;
    for (std::size_t k = 0; k < 8; ++k) {
        const View& v = views[k];
        cols[k].lo.assign(static_cast<std::size_t>(v.w), v.h);
        cols[k].hi.assign(static_cast<std::size_t>(v.w), -1);
        for (int r = 0; r < v.h; ++r) {
            for (int c = 0; c < v.w; ++c) {
                if (v.px.data()[r * v.w + c] != 0) {
                    int& lo = cols[k].lo.data()[c];
                    lo = std::min(lo, r);
                    cols[k].hi.data()[c] = r;
                }
            }
        }
    }
    const int n = static_cast<int>(std::lround(2 * reach_ / cell)) + 1;
    const int nz = static_cast<int>(std::lround(top_ / cell)) + 1;
    for (int ix = 0; ix < n; ++ix) {
        for (int iy = 0; iy < n; ++iy) {
            const V3 at{ix * cell - reach_ + kOffX, iy * cell - reach_ + kOffY, 0};
            std::array<int, 8> col{};
            std::array<double, 8> base{};
            int a = 0, b = nz - 1; // heights every picture allows at all
            for (std::size_t k = 0; k < 8 && a <= b; ++k) {
                const View& v = views[k];
                const double x = v.right(at) + shift_x;
                const int c = x >= 0 && x < v.w ? static_cast<int>(x) : -1;
                if (c < 0 || cols[k].hi.data()[c] < 0) {
                    b = -1;
                    break;
                }
                col[k] = c;
                base[k] = v.down(at) + shift_y;
                a = std::max(a, static_cast<int>(std::floor(
                                    ((base[k] - cols[k].hi.data()[c] - 1) / kUp - kOffX) / cell)));
                b = std::min(b, static_cast<int>(std::ceil(
                                    ((base[k] - cols[k].lo.data()[c]) / kUp - kOffX) / cell)));
            }
            for (int iz = a; iz <= b; ++iz) {
                const double z = (iz * cell + kOffX) * kUp;
                bool in = true;
                for (std::size_t k = 0; k < 8 && in; ++k) {
                    const View& v = views[k];
                    const double r = base[k] - z;
                    in = r >= 0 && r < v.h && v.px.data()[static_cast<int>(r) * v.w + col[k]] != 0;
                }
                if (in) {
                    each(ix, iy, iz);
                }
            }
        }
    }
}

/// Lays the grid around what the pictures can show, with room for refill().
void Carving::frame() {
    // Side 1 looks along the body's y axis and side 3 along its x axis.
    struct Box {
        double lo, hi, top;
    };
    const auto box = [&](const View& v) {
        int lo = v.w, hi = 0, top = v.h;
        for (int q = 0; q < v.w * v.h; ++q) {
            if (v.px.data()[q] != 0) {
                lo = std::min(lo, q % v.w);
                hi = std::max(hi, q % v.w + 1);
                top = std::min(top, q / v.w);
            }
        }
        return Box{lo - v.ax, hi - v.ax, v.ay - top};
    };
    constexpr double kRoom = 12; // pixels
    const Box x = box(views[1]), y = box(views[3]);
    const double high = std::min(-y.lo * kFlat + x.top, x.hi * kFlat + y.top) / kUp;
    const std::array<double, 3> lo{x.lo - kRoom, y.lo - kRoom, 0},
        hi{x.hi + kRoom, y.hi + kRoom, high + kRoom};
    for (std::size_t i = 0; i < 3; ++i) {
        first[i] = static_cast<int>(std::floor(lo[i] / kCell)) - kPad;
        size[i] = std::max(0, static_cast<int>(std::ceil(hi[i] / kCell)) - first[i] + kPad);
    }
    full.assign(static_cast<std::size_t>(size[0]) * static_cast<std::size_t>(size[1]) *
                    static_cast<std::size_t>(size[2]),
                0);
}

/// Fills a cell; `only_seen` = if the picture on the screen has a pixel there.
bool Carving::add(int ix, int iy, int iz, bool only_seen) {
    const int gx = ix - first[0], gy = iy - first[1], gz = iz - first[2];
    if (iz < 0 || gx < kPad || gy < kPad || gx >= size[0] - kPad || gy >= size[1] - kPad ||
        gz >= size[2] - kPad) {
        return false;
    }
    Cell c;
    c.id = step(gx, gy, gz);
    c.at = {ix * kCell + kOffX, iy * kCell + kOffY, iz * kCell + kOffX};
    const View& own = views[ref];
    if (full.data()[c.id] != 0 || (only_seen && !own.solid(own.right(c.at), own.down(c.at)))) {
        return false;
    }
    full.data()[c.id] = 1;
    cells.push_back(c);
    return true;
}

void Carving::see(V3 at) {
    for (View& v : views) {
        const int q = v.pixel(v.right(at), v.down(at));
        if (q >= 0) {
            double& front = v.front.data()[q];
            front = std::max(front, v.depth(at));
        }
    }
}

/// A blade is thinner than the pictures' rounding, so the strict cut loses it. Puts uncovered
/// pixels of side `k` back where most other pictures (one pixel of slack) agree, growing from
/// covered ones so that a blade stays in one piece. `all` = every pixel gets a cell.
void Carving::refill(std::size_t k, bool all) {
    const View& v = views[k];
    std::vector<int> bare;
    for (int q = 0; q < v.w * v.h; ++q) {
        if (v.px.data()[q] != 0 && v.front.data()[q] < kNothing / 10) {
            bare.push_back(q);
        }
    }
    const auto beside = [&](int q, int reach) -> std::optional<double> { // depth next to a pixel
        const int c = q % v.w, r = q / v.w;
        int best = 1 << 30;
        std::optional<double> depth;
        for (int y = std::max(0, r - reach); y <= std::min(v.h - 1, r + reach); ++y) {
            for (int x = std::max(0, c - reach); x <= std::min(v.w - 1, c + reach); ++x) {
                const int l = (x - c) * (x - c) + (y - r) * (y - r);
                const double front = v.front.data()[y * v.w + x];
                if (l < best && front > kNothing / 10) {
                    best = l;
                    depth = front;
                }
            }
        }
        return depth;
    };
    for (int reach = 1; !bare.empty() && reach < 99;) {
        const std::size_t before = bare.size();
        for (std::size_t t = bare.size(); t-- > 0;) {
            const int q = bare[t];
            const auto depth = beside(q, reach);
            if (!depth) {
                continue;
            }
            bare.erase(bare.begin() + static_cast<std::ptrdiff_t>(t));
            const double sx = q % v.w + 0.5 - v.ax, sy = q / v.w + 0.5 - v.ay;
            const double start = std::max(kFlat * sy + kUp * *depth, sy / kFlat + 1);
            const auto on_sight = [&](double g) { // the line of sight, by its place over the ground
                return V3{sx * v.rx + g * v.nx, sx * v.ry + g * v.ny, (g * kFlat - sy) / kUp};
            };
            double votes = 5.5;
            std::optional<double> best;
            for (double g = kOffSight - reach_; g <= reach_; g += kCell) {
                const V3 at = on_sight(g);
                if (at.z < 0) {
                    continue;
                }
                double n = 0;
                for (std::size_t j = 0; j < 8; ++j) {
                    if (j == k) {
                        continue;
                    }
                    const View& o = views[j];
                    const double x = o.right(at), y = o.down(at);
                    if (o.solid(x, y)) {
                        n += 1.01;
                    } else if (o.solid(x - 1, y) || o.solid(x + 1, y) || o.solid(x, y - 1) ||
                               o.solid(x, y + 1)) {
                        n += 1;
                    }
                }
                if (n > votes + 0.5 ||
                    (best && n > votes - 0.5 && std::abs(g - start) < std::abs(*best - start))) {
                    votes = std::max(votes, n);
                    best = g;
                }
            }
            if (!best && !all) {
                continue;
            }
            const V3 at = on_sight(best.value_or(start));
            const int ix = static_cast<int>(std::floor((at.x - kOffX) / kCell)),
                      iy = static_cast<int>(std::floor((at.y - kOffY) / kCell)),
                      iz = static_cast<int>(std::floor((at.z - kOffX) / kCell));
            for (int o = 0; o < 8; ++o) {
                if (add(ix + (o & 1), iy + (o >> 1 & 1), iz + (o >> 2), true)) {
                    see(cells.back().at);
                }
            }
        }
        if (bare.size() == before) {
            reach = all ? reach + 2 : 99;
        }
    }
}

/// Specks that hang in the air are rounding, not body.
void Carving::drop_specks() {
    const auto steps = neighbours();
    std::vector<std::uint8_t> mark(full.size());
    std::vector<int> piece;
    for (const Cell& c : cells) {
        if (mark.data()[c.id] != 0) {
            continue;
        }
        piece.assign(1, c.id);
        mark.data()[c.id] = 1;
        for (std::size_t h = 0; h < piece.size(); ++h) {
            for (const int s : steps) {
                const int o = piece[h] + s;
                if (full.data()[o] != 0 && mark.data()[o] == 0) {
                    mark.data()[o] = 1;
                    piece.push_back(o);
                }
            }
        }
        if (piece.size() < 60) {
            for (const int id : piece) {
                full.data()[id] = 0;
            }
        }
    }
    std::erase_if(cells, [&](const Cell& c) { return full.data()[c.id] == 0; });
}

/// What each cell looks like: which way its surface faces, and its colour out of the pictures.
void Carving::look() {
    struct Around {
        V3 way;
        int step;
    };
    std::vector<Around> ball;
    for (int x = -5; x <= 5; x += 2) {
        for (int y = -5; y <= 5; y += 2) {
            for (int z = -5; z <= 5; z += 2) {
                if (x * x + y * y + z * z <= 30) {
                    ball.push_back({V3{1.0 * x, 1.0 * y, 1.0 * z}, step(x, y, z)});
                }
            }
        }
    }
    const std::array<int, 6> sides{1, -1, size[2], -size[2], step(1, 0, 0), step(-1, 0, 0)};
    index.assign(full.size(), 0);
    std::vector<int> wave;
    for (std::size_t j = 0; j < cells.size(); ++j) {
        Cell& c = cells[j];
        index.data()[c.id] = static_cast<std::int32_t>(j) + 1;
        c.skin = std::ranges::any_of(sides, [&](int s) { return full.data()[c.id + s] == 0; });
        V3 out{0, 0, 1};
        if (c.skin) {
            V3 sum;
            int n = 0;
            for (const Around& a : ball) {
                if (full.data()[c.id + a.step] != 0) {
                    ++n;
                    sum = sum - a.way;
                }
            }
            out = unit(sum);
            c.dense = static_cast<float>(n) / static_cast<float>(ball.size());
        }
        c.out = {static_cast<float>(out.x), static_cast<float>(out.y), static_cast<float>(out.z)};
        // What the picture on the screen shows it owns; the rest blends those that see it best.
        double r = 0, g = 0, b = 0, w = 0, light = 0;
        for (std::size_t t = 0; t < 8; ++t) {
            const View& v = views[(ref + t) & 7U];
            const int q = v.pixel(v.right(c.at), v.down(c.at));
            const std::uint32_t pixel = q < 0 ? 0U : v.px.data()[q];
            if (pixel == 0 || v.front.data()[q] - v.depth(c.at) > 1.1) {
                continue;
            }
            const double side = out.x * v.rx + out.y * v.ry, front = out.x * v.nx + out.y * v.ny;
            const double f = t != 0 ? std::pow(std::max(0.0, front * kUp + out.z * kFlat), 6) : 1;
            r += f * (pixel & 255U);
            g += f * (pixel >> 8U & 255U);
            b += f * (pixel >> 16U & 255U);
            light += f * lamp(side, front, out.z);
            w += f;
            if (t == 0) {
                c.skin = true;
                break;
            }
        }
        if (w > 0.002) {
            const auto level = [w](double sum) {
                return static_cast<std::uint32_t>(std::floor(sum / w + 0.5));
            };
            c.rgb = 0xff000000U | level(b) << 16U | level(g) << 8U | level(r);
            c.lit = static_cast<float>(light / w);
            wave.push_back(static_cast<int>(j));
        }
    }
    // What no picture shows (the inside, armpits) takes the colour of the closest spot one does.
    for (std::size_t h = 0; h < wave.size(); ++h) {
        const Cell& from = cells.data()[wave[h]];
        for (const int s : sides) {
            const int j = index.data()[from.id + s] - 1;
            if (j >= 0 && cells.data()[j].rgb == 0) {
                cells.data()[j].rgb = from.rgb;
                cells.data()[j].lit = from.lit;
                wave.push_back(j);
            }
        }
    }
    for (Cell& c : cells) {
        if (c.rgb == 0) {
            c.rgb = 0xff303030U;
            c.lit = 1.2F;
        }
    }
}

bool Carving::run(const Sides& sides, std::size_t on_screen) {
    ref = on_screen;
    double wide = 0, high = 0;
    for (std::size_t k = 0; k < 8; ++k) {
        View& v = views[k];
        if (!load(sides[k], k, v)) {
            return false;
        }
        wide = std::max({wide, v.ax, v.w - v.ax});
        high = std::max(high, v.ay);
    }
    reach_ = std::ceil(wide) + 2;
    top_ = std::ceil((high + reach_ * kFlat) / kUp) + 2; // a blade held out in front is highest
    // The artists' anchors are off by up to a pixel: take the shift that keeps most of the body.
    int most = -1;
    for (const double x : {0.0, 0.5, 1.0, -0.5}) {
        for (const double y : {0.0, -0.5, 0.5}) {
            int n = 0;
            sweep(1.5, x, y, [&n](int, int, int) { ++n; });
            if (n > most * 1.01) {
                most = n;
                dx = x;
                dy = y;
            }
        }
    }
    if (most <= 0) {
        return false;
    }
    for (View& v : views) {
        v.ax += dx;
        v.ay += dy;
        v.front.assign(v.px.size(), kNothing);
    }
    frame();
    const int half = static_cast<int>(std::lround(reach_ / kCell));
    sweep(kCell, 0, 0, [&](int ix, int iy, int iz) { add(ix - half, iy - half, iz, false); });
    for (const Cell& c : cells) {
        see(c.at);
    }
    for (std::size_t k = 0; k < 8; ++k) {
        if (k != ref) {
            refill(k, false);
        }
    }
    drop_specks();
    if (cells.empty()) {
        return false;
    }
    for (View& v : views) {
        std::ranges::fill(v.front, kNothing);
    }
    for (const Cell& c : cells) {
        see(c.at);
    }
    refill(ref, true);
    look();
    return true;
}

// ---------------------------------------------------------------- weapon, joints, parts

/// How far a weapon spreads around its axis (px0): shafts and blades, a bow, a crossbow. The gun
/// crew has none.
double weapon_radius(std::uint32_t kind) {
    switch (kind) {
    case 700:
    case 702:
    case 708:
        return 3;
    case 701:
    case 709:
        return 7;
    case 703:
    case 704:
        return 2.6;
    default:
        return 0;
    }
}
double blade_radius(std::uint32_t kind) {
    return kind == 700 ? 7.5 : kind == 702 ? 5 : 0;
}

struct Weapon {
    V3 c, u; // the axis c + t * u for t = a .. b
    double a = 0, b = 0, r = 0;
    double score = 0;
    double blade_a = 0, blade_b = 0, blade_r = 0; // a wider end

    [[nodiscard]] V3 at(double t) const { return c + u * t; }
};

/// Distance of `a` from the line p .. q; `flat` stretches x: a torso is wider than deep.
double gap(V3 a, V3 p, V3 q, double flat = 1) {
    const V3 d = q - p;
    const double l = dot(d, d);
    V3 o = a - p - d * std::clamp(l > 0 ? dot(a - p, d) / l : 0.0, 0.0, 1.0);
    o.x *= flat;
    return length(o);
}

/// The longest straight thin thing in the body.
std::optional<Weapon> find_weapon(const std::vector<Cell>& cells, std::uint32_t kind, double r) {
    const bool wide = r > 5;
    std::vector<const Cell*> thin, all;
    for (std::size_t j = 0; j < cells.size(); ++j) {
        const Cell& c = cells[j];
        if (!c.skin) {
            continue;
        }
        if (wide ? c.dense < 0.25 : j % 2 == 1) {
            all.push_back(&c);
        }
        if (c.dense < (wide ? 0.25 : 0.42) && c.at.z > 5) {
            thin.push_back(&c);
        }
    }
    if (thin.size() <= 40) {
        return std::nullopt;
    }
    /// How well c + t * u runs along something long, straight and thin, and from where to where.
    const auto measure = [&](V3 c, V3 u) {
        std::array<int, 200> on{}, round{};
        std::array<float, 200> slim{};
        for (const Cell* cell : all) {
            const V3 q = cell->at - c;
            const double t = dot(q, u), off = dot(q, q) - t * t;
            const auto k = static_cast<std::size_t>(std::floor(t) + 100);
            if (t < -100 || t >= 100) {
                continue;
            }
            if (off < (wide ? 12 : 3)) {
                ++on[k];
                slim[k] += static_cast<float>(std::max(0.0, 0.42 - cell->dense));
            } else if (off > 16 && off < 42) {
                ++round[k];
            }
        }
        Weapon best;
        best.c = c;
        best.u = u;
        best.r = r;
        best.a = -100;
        best.b = -99;
        int last = -99, start = 0;
        double run = 0;
        for (int t = 0; t < 200; ++t) {
            const auto k = static_cast<std::size_t>(t);
            if (on[k] <= 1 || (!wide && round[k] > on[k])) {
                continue;
            }
            if (t - last > 18) {
                start = t;
                run = 0;
            }
            last = t;
            run += static_cast<double>(slim[k]) / on[k];
            if (run > best.score) {
                best.score = run;
                best.a = start - 100;
                best.b = t - 99;
            }
        }
        return best;
    };
    Dice dice(kind);
    const auto any = [&] {
        return thin[static_cast<std::size_t>(dice() * static_cast<double>(thin.size()))]->at;
    };
    Weapon best;
    for (int it = 0; it < 260; ++it) {
        const V3 c = any(), d = any() - c;
        if (length(d) < 14) {
            continue;
        }
        if (const Weapon line = measure(c, unit(d)); line.score > best.score) {
            best = line;
        }
    }
    if (best.score < 2.5) {
        return std::nullopt;
    }
    // Two points only give a rough line: lay it through all thin points around it.
    for (int it = 0; it < 5 && !wide; ++it) {
        V3 o, ot;
        double w = 0, t1 = 0, t2 = 0;
        for (const Cell* cell : thin) {
            const V3 q = cell->at - best.c;
            const double t = dot(q, best.u), f = 0.45 - static_cast<double>(cell->dense);
            if (t < best.a - 8 || t > best.b + 8 || dot(q, q) - t * t > 16) {
                continue;
            }
            w += f;
            t1 += f * t;
            t2 += f * t * t;
            const V3 e = (q - best.u * t) * f;
            o = o + e;
            ot = ot + e * t;
        }
        const double det = w * t2 - t1 * t1;
        if (det < 1e-3) {
            break;
        }
        const V3 tilt = (ot * w - o * t1) * (1 / det);
        const Weapon line = measure(best.c + (o - tilt * t1) * (1 / w), unit(best.u + tilt));
        if (line.score < 0.8 * best.score) {
            break;
        }
        best = line;
    }
    best.blade_r = blade_radius(kind);
    if (best.blade_r > 0) { // the end with more thin points around it carries the blade
        int at_a = 0, at_b = 0;
        for (const Cell* cell : thin) {
            const V3 q = cell->at - best.c;
            const double t = dot(q, best.u), off = std::sqrt(std::max(0.0, dot(q, q) - t * t));
            if (off <= 2 || off >= 8) {
                continue;
            }
            if (t > best.a - 3 && t < best.a + 14) {
                ++at_a;
            } else if (t < best.b + 3 && t > best.b - 14) {
                ++at_b;
            }
        }
        best.blade_a = at_a > at_b ? best.a - 3 : best.b - 14;
        best.blade_b = at_a > at_b ? best.a + 14 : best.b + 3;
    }
    return best;
}

double median(std::vector<double>& v) {
    if (v.empty()) {
        return 0;
    }
    const auto middle = v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2);
    std::ranges::nth_element(v, middle);
    return *middle;
}

/// Where the joints are in this frame: a standard soldier, pulled onto the carved body. The hilt
/// makes the weapon longer.
Rig find_rig(const std::vector<Cell>& cells, std::optional<Weapon>& w) {
    constexpr double H = Rig::kTall;
    Rig rig;
    auto& J = rig.joint;
    /// The middle of the solid part of the body between two heights.
    const auto slice = [&](double lo, double hi, double reach) {
        std::vector<double> x, y;
        for (const Cell& c : cells) {
            if (c.at.z >= lo * H && c.at.z < hi * H && c.dense > 0.45 &&
                std::hypot(c.at.x, c.at.y) < reach) {
                x.push_back(c.at.x);
                y.push_back(c.at.y);
            }
        }
        return V3{median(x), median(y), 0};
    };
    const V3 hip = slice(0.46, 0.56, 14), chest = slice(0.66, 0.8, 14), head = slice(0.86, 1, 16);
    // Feet: the two ends of the largest spread near the ground.
    V3 left{2, 4, 0}, right{-2, -4, 0};
    for (const auto& [a, b] :
         {std::pair{V3{0, 6, 0}, V3{0, -6, 0}}, std::pair{V3{8, 0, 0}, V3{-8, 0, 0}}}) {
        V3 p = a + hip, q = b + hip;
        for (int it = 0; it < 8; ++it) {
            V3 sum_p, sum_q;
            int n_p = 0, n_q = 0;
            for (const Cell& c : cells) {
                if (c.at.z >= 0.1 * H) {
                    continue;
                }
                const V3 at{c.at.x, c.at.y, 0};
                if (dot(at - p, at - p) < dot(at - q, at - q)) {
                    sum_p = sum_p + at;
                    ++n_p;
                } else {
                    sum_q = sum_q + at;
                    ++n_q;
                }
            }
            p = n_p > 0 ? sum_p * (1.0 / n_p) : p;
            q = n_q > 0 ? sum_q * (1.0 / n_q) : q;
        }
        if (length(p - q) > length(left - right) + 0.5) {
            left = p;
            right = q;
        }
    }
    if (left.y < right.y) {
        std::swap(left, right);
    }
    J[jHead] = {head.x, head.y, 0.92 * H};
    J[jNeck] = {(chest.x + head.x) / 2, (chest.y + head.y) / 2, 0.83 * H};
    J[jShoulderL] = {chest.x, chest.y + 5.5, 0.79 * H};
    J[jShoulderR] = {chest.x, chest.y - 5.5, 0.79 * H};
    J[jHipL] = {hip.x, hip.y + 3, 0.5 * H};
    J[jHipR] = {hip.x, hip.y - 3, 0.5 * H};
    J[jFootL] = {left.x, left.y, 2.2};
    J[jFootR] = {right.x, right.y, 2.2};
    const auto knee = [&](V3 h, V3 f) {
        return V3{(h.x + f.x) / 2 + 1.5, (h.y + f.y) / 2, 0.27 * H};
    };
    J[jKneeL] = knee(J[jHipL], left);
    J[jKneeR] = knee(J[jHipR], right);
    // Arms: solid cells that are neither torso, head nor leg.
    std::vector<const Cell*> arm;
    const V3 seat{hip.x, hip.y, 0.5 * H};
    for (const Cell& c : cells) {
        if (c.at.z < 0.4 * H || c.dense < 0.3 || gap(c.at, seat, J[jNeck], 1.2) < 6.6 ||
            gap(c.at, J[jHipL], J[jKneeL]) < 4.5 || gap(c.at, J[jHipR], J[jKneeR]) < 4.5 ||
            (c.at.z > 0.8 * H && std::hypot(c.at.x - head.x, c.at.y - head.y) < 8.5)) {
            continue;
        }
        arm.push_back(&c);
    }
    constexpr double kReach = 0.43 * H;
    std::array<std::optional<double>, 2> held; // where along the weapon each hand has it
    if (w) {
        // A hand is where flesh meets the weapon: the one or two best places along its axis within
        // a shoulder's reach.
        std::array<double, 224> flesh{};
        const auto slot = [](double t) {
            return static_cast<std::size_t>(std::floor(t + 0.5) + 112);
        };
        for (const Cell* c : arm) {
            const V3 q = c->at - w->c;
            const double t = dot(q, w->u);
            if (t > w->a - 9 && t < w->b + 9 && c->dense > 0.42 && dot(q, q) - t * t < 20) {
                for (std::size_t k = slot(t) - 2; k <= slot(t) + 2; ++k) {
                    flesh[k] += 1.0 / 5;
                }
            }
        }
        const auto far = [&](Joint shoulder, double t) { return length(w->at(t) - J[shoulder]); };
        std::array<std::optional<double>, 2> found;
        for (std::size_t k = 0; k < 2; ++k) {
            double top = 0, at = 0;
            for (double t = w->a - 9; t <= w->b + 9; ++t) {
                if (flesh[slot(t)] > top && (!found[0] || std::abs(*found[0] - t) > 6) &&
                    std::min(far(jShoulderL, t), far(jShoulderR, t)) < kReach) {
                    top = flesh[slot(t)];
                    at = t;
                }
            }
            if (top > (k != 0 ? 14 : 8)) {
                found[found[0] ? 1 : 0] = at;
            }
        }
        const auto cost = [&](const std::optional<double>& l, const std::optional<double>& r) {
            return (l ? far(jShoulderL, *l) : 0) + (r ? far(jShoulderR, *r) : 0);
        };
        held = found;
        if (cost(found[0], found[1]) >= cost(found[1], found[0])) {
            std::swap(held[0], held[1]);
        }
        for (std::size_t k = 0; k < 2; ++k) {
            if (held[k] && far(k != 0 ? jShoulderR : jShoulderL, *held[k]) >= kReach) {
                held[k].reset();
            }
            if (held[k]) {
                w->a = std::min(w->a, *held[k] - 1);
                w->b = std::max(w->b, *held[k] + 1);
            }
        }
        J[jWeaponA] = w->at(w->a);
        J[jWeaponB] = w->at(w->b);
        rig.armed = true;
    }
    // A free hand: the farthest point of the arm on its side; held out in front it may cross the
    // middle. What sticks out behind the hip is a scabbard. None stands out = the arm hangs down.
    const auto shoulder = [&](std::size_t k) { return J[k != 0 ? jShoulderR : jShoulderL]; };
    const auto side = [](std::size_t k) { return k != 0 ? -1.0 : 1.0; };
    const auto free_hand = [&](std::size_t k, const std::optional<V3>& taken) {
        double far = 9;
        std::optional<V3> tip;
        for (const Cell* c : arm) {
            const V3 q = c->at;
            const double d = length(q - shoulder(k)), front = q.x - chest.x;
            if ((q.y - chest.y) * side(k) < (front > 8 ? -5 : 0) || (front < -5 && q.z < 0.6 * H) ||
                d < far || d > kReach || (w && gap(q, J[jWeaponA], J[jWeaponB]) < 4) ||
                (taken && length(q - *taken) < 8)) {
                continue;
            }
            far = d;
            tip = q;
        }
        return tip;
    };
    std::array<std::optional<V3>, 2> tips;
    for (std::size_t k = 0; k < 2; ++k) {
        tips[k] = held[k] ? std::optional(w->at(*held[k])) : free_hand(k, std::nullopt);
    }
    if (tips[0] && tips[1] && length(*tips[0] - *tips[1]) < 8) {
        // Both found the same hand: it belongs to the closer shoulder.
        const std::size_t other =
            length(*tips[0] - shoulder(0)) < length(*tips[1] - shoulder(1)) ? 1 : 0;
        if (!held[other]) {
            tips[other] = free_hand(other, tips[1 - other]);
        }
    }
    for (std::size_t k = 0; k < 2; ++k) {
        const V3 s = shoulder(k);
        const V3 hand = tips[k].value_or(V3{s.x + 2, s.y + side(k) * 2, s.z - 0.32 * H});
        J[k != 0 ? jHandR : jHandL] = hand;
        // Elbow: around the line from shoulder to hand, where most flesh is; if in doubt low and
        // outside.
        const V3 d = hand - s, u = unit(d);
        const double sag = std::sqrt(std::max(1.0, 81 - dot(d, d) / 4));
        const V3 v = unit(cross(u, std::abs(u.z) > 0.8 ? V3{1, 0, 0} : V3{0, 0, 1}));
        const V3 across = cross(u, v);
        V3& elbow = J[k != 0 ? jElbowR : jElbowL];
        elbow = mix(s, hand, 0.5);
        double best = -1;
        for (int i = 0; i < 12; ++i) {
            const double a = i * 0.52359877559829882;
            const V3 q = s + d * 0.5 + v * (std::cos(a) * sag) + across * (std::sin(a) * sag);
            double m = 6 - 0.5 * (q.z - s.z) + 0.5 * side(k) * (q.y - s.y);
            for (const Cell* c : arm) {
                m += dot(c->at - q, c->at - q) < 9 ? 0.15 : 0;
            }
            if (m > best) {
                best = m;
                elbow = q;
            }
        }
    }
    return rig;
}

/// A part's bone from joint `a` to joint `b`, how thick it is, and the part it hangs on.
struct Bone {
    std::uint8_t a, b;
    double thick;
    std::uint8_t parent;
};
constexpr std::uint8_t jWaist = kJoints, jSeat = kJoints + 1;
constexpr std::array<Bone, kWeapon> kBones{{
    {jNeck, jHead, 5, kChest},
    {jNeck, jWaist, 6, kHips},
    {jWaist, jSeat, 5.5, kChest},
    {jShoulderL, jElbowL, 2.9, kChest},
    {jShoulderR, jElbowR, 2.9, kChest},
    {jElbowL, jHandL, 2.7, kArmL},
    {jElbowR, jHandR, 2.7, kArmR},
    {jHipL, jKneeL, 3.4, kHips},
    {jHipR, jKneeR, 3.4, kHips},
    {jKneeL, jFootL, 2.8, kThighL},
    {jKneeR, jFootR, 2.8, kThighR},
}};

/// Gives every cell its part (the nearest bone) and a soft share of the part next to it around a
/// joint, and returns what of the body is ever drawn.
std::vector<Spot> bind_skin(Carving& body, const Rig& rig, const std::optional<Weapon>& w) {
    constexpr double H = Rig::kTall;
    std::array<V3, kJoints + 2> joint{};
    std::ranges::copy(rig.joint, joint.begin());
    joint[jSeat] = mix(joint[jHipL], joint[jHipR], 0.5);
    joint[jWaist] = mix(mix(joint[jShoulderL], joint[jShoulderR], 0.5), joint[jSeat], 0.5);
    std::vector<Cell>& cells = body.cells;
    std::map<int, std::vector<const Cell*>> slots; // the weapon's cells by their place along it
    for (Cell& c : cells) {
        if (w) {
            const V3 q = c.at - w->c;
            const double t = dot(q, w->u), d = length(q - w->u * t);
            const bool blade = w->blade_r > 0 && d >= w->r && t > w->blade_a && t < w->blade_b;
            if (c.at.z > 6 && d < (blade ? w->blade_r : w->r) && t > w->a - 3 && t < w->b + 3 &&
                c.dense < (w->r > 5 || blade ? 0.3 : 0.5)) {
                c.part = c.other = kWeapon;
                slots[static_cast<int>(std::floor(t))].push_back(&c);
                continue;
            }
        }
        const double off = std::hypot(c.at.x - joint[jHead].x, c.at.y - joint[jHead].y);
        bool skull = c.at.z > 0.78 * H && off < 11;
        if (skull && off > 5.5) { // solid down to the shoulders: a quiver or a pack, not a hat
            double z = c.at.z;
            for (int id = c.id; z > 0.74 * H && body.index.data()[id] != 0; --id) {
                z -= kCell;
            }
            skull = z > 0.74 * H;
        }
        double best = 1e9;
        for (std::uint8_t p = skull ? kHead : kChest; p < kWeapon; ++p) {
            const Bone& b = kBones[p];
            const double d =
                gap(c.at, joint[b.a], joint[b.b], p == kChest || p == kHips ? 1.35 : 1) / b.thick;
            if (d < best) {
                best = d;
                c.part = p;
            }
        }
        c.other = c.part;
        for (std::uint8_t p = 0; p < kWeapon; ++p) { // its own root and its children's
            if (p != c.part && kBones[p].parent != c.part) {
                continue;
            }
            const double s = 0.5 * (1 - length(c.at - joint[kBones[p].a]) / 5);
            if (s > c.share) {
                c.share = static_cast<float>(s);
                c.other = p == c.part ? kBones[p].parent : p;
            }
        }
    }
    if (w) { // what is joined to the body only through the weapon belongs to the weapon
        struct Piece {
            std::vector<int> cells;
            bool armed = false;
        };
        const auto steps = body.neighbours();
        std::vector<Piece> pieces;
        std::vector<std::uint8_t> seen(cells.size());
        for (std::size_t j = 0; j < cells.size(); ++j) {
            if (seen[j] != 0 || cells[j].part == kWeapon) {
                continue;
            }
            Piece piece;
            piece.cells.push_back(static_cast<int>(j));
            seen[j] = 1;
            for (std::size_t h = 0; h < piece.cells.size(); ++h) {
                for (const int s : steps) {
                    const int o = body.index.data()[cells.data()[piece.cells[h]].id + s] - 1;
                    if (o < 0) {
                        continue;
                    }
                    if (cells.data()[o].part == kWeapon) {
                        piece.armed = true;
                    } else if (seen.data()[o] == 0) {
                        seen.data()[o] = 1;
                        piece.cells.push_back(o);
                    }
                }
            }
            pieces.push_back(std::move(piece));
        }
        std::ranges::stable_sort(pieces, std::ranges::greater{},
                                 [](const Piece& p) { return p.cells.size(); });
        std::vector<std::uint8_t> main(cells.size());
        for (std::size_t n = 0; n < pieces.size(); ++n) {
            if (n == 0) {
                for (const int j : pieces[0].cells) {
                    main.data()[j] = 1;
                }
                continue;
            }
            std::uint8_t to = kWeapon;
            if (!pieces[n].armed) { // a loose speck goes with what is closest
                const V3 at = cells.data()[pieces[n].cells[0]].at;
                double best = 1e9;
                for (std::size_t j = 0; j < cells.size(); ++j) {
                    const Cell& c = cells[j];
                    if (c.part != kWeapon && (!c.skin || main[j] == 0)) {
                        continue;
                    }
                    if (const double d = dot(c.at - at, c.at - at); d < best) {
                        best = d;
                        to = c.part;
                    }
                }
            }
            for (const int j : pieces[n].cells) {
                Cell& c = cells.data()[j];
                c.part = c.other = to;
                c.share = 0;
            }
        }
    }
    std::vector<Spot> out;
    const auto add = [&out](const Cell& c, V3 at) {
        Spot s;
        s.at = at;
        s.out = c.out;
        s.lit = c.lit;
        s.share = c.share;
        s.rgba = c.rgb;
        s.part = c.part;
        s.other = c.other;
        out.push_back(s);
    };
    for (const Cell& c : cells) { // the skin, and the inside where bending opens the body
        if (c.skin || c.share > 0.05) {
            add(c, c.at);
        }
    }
    if (!w) {
        return out;
    }
    // Hands and body hide a piece of the weapon: continue it from the closest piece in sight.
    const View& own = body.views[body.ref];
    const auto many = [&slots](int t) -> const std::vector<const Cell*>* {
        const auto it = slots.find(t);
        return it != slots.end() && it->second.size() > 5 ? &it->second : nullptr;
    };
    for (int s = static_cast<int>(std::floor(w->a)); s < w->b; ++s) {
        for (int k = 0; k < 40; ++k) {
            const int from = many(s - k) != nullptr ? s - k : s + k;
            const auto* cut = many(from);
            if (cut == nullptr) {
                continue;
            }
            for (std::size_t i = 0; k > 0 && i < cut->size(); ++i) {
                const V3 at = (*cut)[i]->at + w->u * (s - from);
                const int q = own.pixel(own.right(at), own.down(at));
                if (at.z > 0 && q >= 0 && own.front.data()[q] - own.depth(at) > 0.8) {
                    add(*(*cut)[i], at);
                    out.back().share = 0;
                }
            }
            break;
        }
    }
    return out;
}

/// The other zoom groups take skeleton and parts from the body of group 0: every cell copies the
/// closest spot there.
std::vector<Spot> follow(const Carving& body, const Body& like, double unit_px) {
    constexpr double kBox = 2;
    std::array<double, 3> lo{1e9, 1e9, 1e9}, hi{-1e9, -1e9, -1e9};
    const auto axes = [](V3 v) { return std::array{v.x, v.y, v.z}; };
    for (const Spot& s : like.spots) {
        for (std::size_t i = 0; i < 3; ++i) {
            lo[i] = std::min(lo[i], axes(s.at)[i]);
            hi[i] = std::max(hi[i], axes(s.at)[i]);
        }
    }
    std::array<int, 3> n{};
    for (std::size_t i = 0; i < 3; ++i) {
        lo[i] = std::floor(lo[i] / kBox);
        n[i] = static_cast<int>(std::floor(hi[i] / kBox) - lo[i]) + 1;
    }
    const auto box = [&](V3 v) {
        std::array<int, 3> b{};
        for (std::size_t i = 0; i < 3; ++i) {
            b[i] = static_cast<int>(std::floor(axes(v)[i] / kBox) - lo[i]);
        }
        return b;
    };
    // Every third spot is enough. A box's spots hang together in a chain.
    std::vector<std::int32_t> head(static_cast<std::size_t>(n[0]) * static_cast<std::size_t>(n[1]) *
                                       static_cast<std::size_t>(n[2]),
                                   -1);
    std::vector<std::int32_t> next(like.spots.size(), -1);
    for (std::size_t j = (like.spots.size() - 1) / 3 * 3;; j -= 3) {
        const auto [x, y, z] = box(like.spots[j].at);
        std::int32_t& first = head.data()[(x * n[1] + y) * n[2] + z];
        next[j] = first;
        first = static_cast<std::int32_t>(j);
        if (j == 0) {
            break;
        }
    }
    std::vector<Spot> out;
    for (const Cell& c : body.cells) {
        const V3 at = c.at * unit_px;
        const auto [bx, by, bz] = box(at);
        std::int32_t close = -1;
        double best = 1e9;
        for (int r = 1; r < 6 && close < 0; ++r) {
            for (int x = std::max(0, bx - r); x <= std::min(n[0] - 1, bx + r); ++x) {
                for (int y = std::max(0, by - r); y <= std::min(n[1] - 1, by + r); ++y) {
                    for (int z = std::max(0, bz - r); z <= std::min(n[2] - 1, bz + r); ++z) {
                        for (std::int32_t j = head.data()[(x * n[1] + y) * n[2] + z]; j >= 0;
                             j = next.data()[j]) {
                            const V3 q = like.spots.data()[j].at - at;
                            if (const double d = dot(q, q); d < best) {
                                best = d;
                                close = j;
                            }
                        }
                    }
                }
            }
        }
        const Spot& from = like.spots.data()[std::max(close, 0)];
        if (c.skin || from.share > 0.05) {
            Spot s;
            s.at = at;
            s.out = c.out;
            s.lit = c.lit;
            s.share = from.share;
            s.rgba = c.rgb;
            s.part = from.part;
            s.other = from.other;
            out.push_back(s);
        }
    }
    return out;
}

} // namespace

std::optional<Body> carve(const Sides& sides, const Picture& shadow, std::uint32_t kind,
                          std::size_t group, std::size_t ref, const Body* like) {
    Carving carving;
    if (ref >= 8 || group >= render::kGroups || !carving.run(sides, ref)) {
        return std::nullopt;
    }
    const double px = per_px(group);
    Body body;
    body.group = group;
    body.dx = carving.dx;
    body.dy = carving.dy;
    if (like != nullptr) {
        body.rig = like->rig;
        body.spots = follow(carving, *like, px);
    } else {
        for (Cell& c : carving.cells) {
            c.at = c.at * px; // shortcut: bind_skin() counts on group 0, where a pixel is a px0
        }
        std::optional<Weapon> weapon;
        if (const double r = weapon_radius(kind); r > 0) {
            weapon = find_weapon(carving.cells, kind, r);
        }
        body.rig = find_rig(carving.cells, weapon);
        body.spots = bind_skin(carving, body.rig, weapon);
    }
    // The carved body is a little fatter than the artists' model: spots outside the game's own
    // shadow cast none. Weapons are too thin for that test and always do.
    View dark;
    const bool shaded = load(shadow, ref, dark);
    dark.ax += body.dx;
    dark.ay += body.dy;
    for (Spot& s : body.spots) {
        const V3 at = s.at * (1 / px);
        s.dark = shaded &&
                 (s.part == kWeapon || dark.solid(dark.right(at) + kSunX * at.z,
                                                  dark.along(at) * kFlat + kSunY * at.z + dark.ay));
    }
    return body;
}

// ---------------------------------------------------------------- the land

Ground::Ground(double x, double y, int reach, const std::function<double(double, double)>& height,
               const std::function<Land(int, int)>& land) {
    const int x0 = static_cast<int>(std::floor(x)) - reach,
              y0 = static_cast<int>(std::floor(y)) - reach;
    x_ = (x - x0) * kTilePx;
    y_ = (y - y0) * kTilePx;
    across_ = 2 * reach + 1;
    const double here = height(x, y);
    bool rough = false;
    tiles_.reserve(static_cast<std::size_t>(across_) * static_cast<std::size_t>(across_));
    for (int ty = y0; ty < y0 + across_; ++ty) {
        for (int tx = x0; tx < x0 + across_; ++tx) {
            // Just inside the tile: the next one may lie higher.
            constexpr double kIn = 1e-3;
            Tile t;
            t.h = {height(tx + kIn, ty + kIn) - here, height(tx + 1 - kIn, ty + kIn) - here,
                   height(tx + kIn, ty + 1 - kIn) - here, height(tx + 1 - kIn, ty + 1 - kIn) - here,
                   height(tx + 0.5, ty + 0.5) - here};
            t.land = land(tx, ty);
            rough = rough || t.land != Land::Open ||
                    std::ranges::any_of(t.h, [](double h) { return std::abs(h) > 0.05; });
            tiles_.push_back(t);
        }
    }
    if (!rough) {
        tiles_.clear();
    }
}

Ground::Place Ground::find(double x, double y) const {
    const double tx = (x + x_) / kTilePx, ty = (y + y_) / kTilePx;
    const int ix = std::clamp(static_cast<int>(std::floor(tx)), 0, across_ - 1);
    const int iy = std::clamp(static_cast<int>(std::floor(ty)), 0, across_ - 1);
    return {tiles_.data() + iy * across_ + ix, std::clamp(tx - ix, 0.0, 1.0),
            std::clamp(ty - iy, 0.0, 1.0)};
}

double Ground::height(double x, double y) const {
    if (level()) {
        return 0;
    }
    const auto [tile, s, t] = find(x, y);
    const auto& h = tile->h; // a tile is four triangles around its middle
    if (t <= s && t <= 1 - s) {
        return h[0] + (h[1] - h[0]) * s + (2 * h[4] - h[0] - h[1]) * t;
    }
    if (t >= s && t >= 1 - s) {
        return h[2] + (h[3] - h[2]) * s + (2 * h[4] - h[2] - h[3]) * (1 - t);
    }
    return s >= t ? h[1] + (h[3] - h[1]) * t + (2 * h[4] - h[1] - h[3]) * (1 - s)
                  : h[0] + (h[2] - h[0]) * t + (2 * h[4] - h[0] - h[2]) * s;
}

std::array<double, 2> Ground::slope(double x, double y) const {
    if (level()) {
        return {0, 0};
    }
    // Over the size of a body rather than at a point, so that nothing jumps at an edge.
    constexpr double kSpan = 8;
    return {(height(x + kSpan, y) - height(x - kSpan, y)) / (2 * kSpan),
            (height(x, y + kSpan) - height(x, y - kSpan)) / (2 * kSpan)};
}

Land Ground::land(double x, double y) const {
    return level() ? Land::Open : find(x, y).tile->land;
}

// ---------------------------------------------------------------- the physics

namespace {

constexpr double kStep = 1.0 / 480;
// How heavy the joints are.
constexpr std::array<double, kJoints> kWeight{1.1, .8,  1.2, 1.2, 1.5, 1.5, .45, .45,
                                              .35, .35, .8,  .8,  .55, .55, .3,  .3};
constexpr std::size_t kFlesh = jWeaponA; // the joints before the weapon's

/// How a hit throws: `thrown` = how far the body ends from where it stood, in tiles; aim() finds
/// the push for it, starting at `push` px0 / s. `focus` = how much of the push lands around the
/// wound, between `low` and `high` of his height, instead of the whole body; `turn` and `flip` =
/// spin around the upright and head over heels; `tone` = seconds until the muscles have let go,
/// `grip` = until the hand has.
struct Blow {
    double thrown, push, lift, focus, low, high, turn, flip, tone, grip, bounce;
};
constexpr std::array<Blow, 3> kBlows{{
    {.45, 40, 8, .55, .62, .8, 1.2, 0, .3, .35, .05},
    {.85, 88, 58, .5, .6, .86, 3, .6, .17, .16, .12},
    {2.9, 172, 205, .25, .2, .6, 4.5, 6.5, .07, 0, .24},
}};

/// The axes of a body block, in columns: front, left and up along `u`, sideways towards `s`.
M3 axes(V3 u, V3 s) {
    const V3 a = unit(u), f = unit(cross(s, a)), l = cross(a, f);
    return {f.x, l.x, a.x, f.y, l.y, a.y, f.z, l.z, a.z};
}

V3 middle(const std::vector<V3>& p) {
    V3 sum;
    double mass = 0;
    for (std::size_t i = 0; i < kFlesh; ++i) {
        mass += kWeight[i];
        sum = sum + p[i] * kWeight[i];
    }
    return sum * (1 / mass);
}

} // namespace

void Fall::begin(std::span<const double> radius) {
    p_ = rest;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        radius_.push_back(std::min(radius[i], rest[i].z));
        // On a slope a foot may stand in the ground at first.
        sunk_.push_back(std::max(0.0, ground->height(p_[i].x, p_[i].y) + radius_[i] - p_[i].z));
    }
}

void Fall::land(const std::vector<V3>& old, double dt) {
    const double sunk = std::max(0.0, 1 - time_ / 0.3);
    for (std::size_t i = 0; i < p_.size(); ++i) {
        V3& p = p_[i];
        if (!ground->open(p.x, p.y) && ground->open(old[i].x, old[i].y)) { // along the wall
            if (ground->open(p.x, old[i].y)) {
                p.y = old[i].y;
            } else if (ground->open(old[i].x, p.y)) {
                p.x = old[i].x;
            } else {
                p.x = old[i].x;
                p.y = old[i].y;
            }
        }
        const double floor = ground->height(p.x, p.y) + radius_[i] - sunk_[i] * sunk;
        const double deep = floor - p.z, hard = v_[i].z;
        if (deep > 0) {
            p.z = floor;
            const double x = p.x - old[i].x, y = p.y - old[i].y, l = std::hypot(x, y);
            // Coulomb friction, and a little drag in the grass.
            const double grip = l > 0 ? std::min(1.0, 0.62 * deep / l + 1.2 * dt) : 0;
            p.x -= x * grip;
            p.y -= y * grip;
        }
        v_[i] = (p - old[i]) * ((1 - 0.25 * dt) / dt);
        if (deep > 0 && hard < -60) {
            v_[i].z = std::max(v_[i].z, -hard * bounce_);
        }
    }
}

void Fall::tick(double dt) {
    time_ += dt;
    bool moved = still_.empty();
    for (std::size_t i = 0; i < still_.size() && !moved; ++i) {
        moved = length(p_[i] - still_[i]) > 0.7;
    }
    if (moved) {
        still_ = p_;
        quiet_ = 0;
    } else {
        quiet_ += dt;
    }
    done_ = done_ || quiet_ > 0.15 || time_ > 4;
}

void Fall::run() {
    keep();
    while (!done_) {
        step(kStep);
        if (done_ || time_ * 1000 >= static_cast<double>(poses.size()) * kPoseMs - 1e-6) {
            keep();
        }
    }
}

Fall::Shown Fall::shown(double ms) const {
    const std::size_t last = poses.size() - 1;
    const double time = std::clamp(ms / kPoseMs + 1e-6, 0.0, static_cast<double>(last));
    const auto a = static_cast<std::size_t>(time);
    Shown out;
    out.pose = a >= last ? last : a / kPosesPerPicture * kPosesPerPicture;
    out.slide =
        mix(poses[a].root, poses[std::min(last, a + 1)].root, time - static_cast<double>(a)) -
        poses[out.pose].root;
    return out;
}

V3 Fall::place(const Pose& pose) const {
    const double x = at.x + pose.root.x - poses[0].root.x, y = at.y + pose.root.y - poses[0].root.y;
    return {x, y, ground->height(x, y)};
}

Ragdoll::Ragdoll(const Rig& rig, std::uint8_t dir16, Hit hit, V3 blow, std::uint32_t seed,
                 std::shared_ptr<const Ground> on, double gain, double up)
    : Fall(std::move(on)) {
    const Blow& h = kBlows[static_cast<std::size_t>(hit)];
    const double a = dir16 * 0.39269908169872414, c = std::cos(a), s = std::sin(a);
    turn_body = {-c, -s, 0, s, -c, 0, 0, 0, 1};
    for (std::size_t i = 0; i < (rig.armed ? std::size_t{kJoints} : std::size_t{kFlesh}); ++i) {
        rest.push_back(turn_body * rig.joint[i]);
    }
    begin(kRadius);
    bounce_ = h.bounce;
    tone_ = h.tone;
    grip_ = h.grip;

    Dice dice(seed);
    const auto vary = [&dice] { return 1 + 0.12 * (2 * dice() - 1); };
    dir = unit({blow.x, blow.y, 0});
    const double push = h.push * gain * vary(), lift = h.lift * vary() + up;
    wound = (h.low + (h.high - h.low) * dice()) * Rig::kTall;
    double turn = h.turn * (dice() < 0.5 ? -1 : 1);
    turn *= 0.4 + 0.6 * dice();
    double flip = h.flip * (dice() < 0.6 ? 1 : -0.8);
    flip *= 0.6 + 0.4 * dice();
    rest_mid_ = middle(rest);
    double share = 0, mass = 0;
    std::vector<double> near;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        const double off = (rest[i].z - wound) / 13;
        near.push_back(std::exp(-off * off));
        share += near[i] * kWeight[i];
        mass += kWeight[i];
    }
    const V3 spin = cross({0, 0, 1}, dir) * flip + V3{0, 0, turn};
    for (std::size_t i = 0; i < rest.size(); ++i) {
        const double f = push * (1 - h.focus + h.focus * near[i] * mass / share);
        v_.push_back(dir * f + V3{0, 0, lift} + cross(spin, rest[i] - rest_mid_));
    }

    const auto len = [this](std::size_t i, std::size_t j) { return length(rest[i] - rest[j]); };
    const auto rod = [&](std::size_t i, std::size_t j) {
        links_.push_back({i, j, len(i, j), len(i, j), 1, 0});
    };
    // The starting pose breaks no limit (that would push the body around). A limp body unfolds:
    // `open` is where `lo` goes.
    const auto range = [&](std::size_t i, std::size_t j, double lo, double hi, double k = 0.5,
                           double open = 0) {
        const double l = len(i, j), low = std::min(lo, l);
        links_.push_back({i, j, low, std::max(hi, l), k, std::max(0.0, open - low)});
    };
    rod(jHead, jNeck);
    rod(jNeck, jShoulderL);
    rod(jNeck, jShoulderR);
    rod(jShoulderL, jShoulderR);
    rod(jHipL, jHipR);
    for (const auto& [i, j] :
         {std::pair{jShoulderL, jHipL}, std::pair{jShoulderR, jHipR}, std::pair{jShoulderL, jHipR},
          std::pair{jShoulderR, jHipL}, std::pair{jNeck, jHipL}, std::pair{jNeck, jHipR}}) {
        range(i, j, len(i, j) * 0.93, len(i, j) * 1.02, 0.8);
    }
    for (const Joint i : {jShoulderL, jShoulderR}) {
        range(jHead, i, len(jHead, i) * 0.72, len(jHead, i) * 1.25);
    }
    for (const Joint i : {jHipL, jHipR}) {
        range(jHead, i, len(jHead, i) * 0.86, 1e9);
    }
    for (std::size_t k = 0; k < 2; ++k) {
        const std::size_t shoulder = jShoulderL + k, elbow = jElbowL + k, hand = jHandL + k;
        rod(shoulder, elbow);
        rod(elbow, hand);
        const double arm = len(shoulder, elbow) + len(elbow, hand);
        range(shoulder, hand, 6, arm * 0.985, 0.5, arm * 0.8);
    }
    for (std::size_t k = 0; k < 2; ++k) {
        const std::size_t hip = jHipL + k, knee = jKneeL + k, foot = jFootL + k;
        rod(hip, knee);
        rod(knee, foot);
        const double leg = len(hip, knee) + len(knee, foot);
        range(hip, foot, 9, leg * 0.99, 0.5, leg * 0.9);
        range(jHipR - k, knee, 8, 1e9, 0.3);
        range(jNeck, knee, 13, 1e9, 0.5, 27);
    }
    range(jKneeL, jKneeR, 5, 21);
    range(jFootL, jFootR, 4.5, 38);
    if (rig.armed) {
        rod(jWeaponA, jWeaponB);
        // The hand nearest to the weapon holds it until the grip opens.
        gap_ = 1e9;
        const V3 w = rest[jWeaponB] - rest[jWeaponA];
        for (const Joint hand : {jHandL, jHandR}) {
            const V3 q = rest[hand] - rest[jWeaponA];
            const double t = std::clamp(dot(q, w) / std::max(dot(w, w), 1e-9), 0.0, 1.0);
            if (const double off = length(q - w * t); off < gap_) {
                gap_ = off;
                along_ = t;
                hand_ = hand;
                if (h.grip > 0) {
                    held_by = hand;
                }
            }
        }
        weapon_dir_ = unit(w);
    }
    run();
}

/// Muscles: the dying body holds its stance for a moment, then goes limp.
void Ragdoll::stiffen(double dt) {
    const double tone = 1 - std::exp(-140 * std::exp(-3 * time_ / tone_) * dt);
    if (tone <= 1e-4) {
        return;
    }
    // The turn that lays the starting pose best over the body now (polar decomposition).
    const V3 mid = middle(p_);
    std::array<V3, 3> a{}; // columns
    for (std::size_t i = 0; i < kFlesh; ++i) {
        const V3 p = (p_[i] - mid) * kWeight[i], q = rest[i] - rest_mid_;
        a[0] = a[0] + p * q.x;
        a[1] = a[1] + p * q.y;
        a[2] = a[2] + p * q.z;
    }
    for (int it = 0; it < 3; ++it) {
        V3 w;
        double den = 1e-9;
        for (std::size_t c = 0; c < 3; ++c) {
            const V3 r{stance_[c], stance_[3 + c], stance_[6 + c]};
            w = w + cross(r, a[c]);
            den += dot(r, a[c]);
        }
        w = w * (1 / std::abs(den));
        const double angle = length(w);
        if (angle < 1e-7) {
            break;
        }
        const auto [x, y, z] = w * (1 / angle);
        const double s = std::sin(angle), c = std::cos(angle), o = 1 - c;
        stance_ = M3{c + x * x * o,     x * y * o - z * s, x * z * o + y * s,
                     x * y * o + z * s, c + y * y * o,     y * z * o - x * s,
                     x * z * o - y * s, y * z * o + x * s, c + z * z * o} *
                  stance_;
    }
    for (std::size_t i = 0; i < kFlesh; ++i) {
        p_[i] = mix(p_[i], mid + stance_ * (rest[i] - rest_mid_), tone);
    }
}

/// Knees bend forward only, thighs stop a little behind the back, arms stay outside the torso.
/// Every push has its counter-push, or the body would walk.
void Ragdoll::bend_right() {
    const V3 low = mix(p_[jHipL], p_[jHipR], 0.5), spine = p_[jNeck] - low;
    const V3 front = unit(cross(p_[jHipL] - p_[jHipR], spine));
    const auto bend = [&](std::size_t k) {
        return dot(p_[jKneeL + k] - mix(p_[jHipL + k], p_[jFootL + k], 0.5), front);
    };
    const auto back = [&](std::size_t k) { return dot(p_[jKneeL + k] - p_[jHipL + k], front); };
    if (!legs_) {
        legs_.emplace();
        for (std::size_t k = 0; k < 2; ++k) {
            (*legs_)[k] = {std::min(0.0, bend(k)), std::min(-5.0, back(k))};
        }
    }
    for (std::size_t k = 0; k < 2; ++k) {
        V3 &hip = p_[jHipL + k], &knee = p_[jKneeL + k], &foot = p_[jFootL + k];
        const double bends = bend(k), backs = back(k);
        if (const double f = ((*legs_)[k].bend - bends) * 0.25; f > 0) {
            knee = knee + front * f;
            hip = hip - front * (f * 0.35);
            foot = foot - front * (f * 0.5);
        }
        if (const double f = ((*legs_)[k].back - backs) * 0.25; f > 0) {
            knee = knee + front * f;
            hip = hip - front * (f * kWeight[jKneeL] / kWeight[jHipL]);
        }
    }
    const double tall = std::max(dot(spine, spine), 1e-9);
    const double core = kWeight[jNeck] + kWeight[jHipL] + kWeight[jHipR];
    for (const Joint i : {jElbowL, jElbowR, jHandL, jHandR}) {
        const V3 q = p_[i] - low, d = q - spine * std::clamp(dot(q, spine) / tall, 0.0, 1.0);
        const double l = length(d);
        if (l < 5.5 && l > 1e-3) {
            const V3 f = d * ((5.5 - l) * 0.1 / l);
            p_[i] = p_[i] + f;
            for (const Joint c : {jNeck, jHipL, jHipR}) {
                p_[c] = p_[c] - f * (kWeight[i] / core);
            }
        }
    }
}

void Ragdoll::hold_weapon() {
    if (hand_ == kJoints || time_ >= grip_) {
        return;
    }
    V3 &a = p_[jWeaponA], &b = p_[jWeaponB], &hand = p_[hand_];
    const double t = along_, m = kWeight[jWeaponA];
    const V3 d = mix(a, b, t) - hand;
    const double l = std::max(length(d), 1e-9);
    const double f =
        std::max(0.0, l - gap_) / l / (((1 - t) * (1 - t) + t * t) / m + 1 / kWeight[hand_]);
    a = a - d * (f * (1 - t) / m);
    b = b - d * (f * t / m);
    hand = hand + d * (f / kWeight[hand_]);
}

/// Flesh damps the shaking of the limbs against each other, not the flight.
void Ragdoll::damp(double dt) {
    const double much = std::min(1.0, (2.2 + 5 * std::min(1.0, time_ / 1.2)) * dt);
    const V3 vm = middle(v_), pm = middle(p_);
    double xx = 0, xy = 0, xz = 0, yy = 0, yz = 0, zz = 0; // inertia
    V3 l;
    for (std::size_t i = 0; i < kFlesh; ++i) {
        const V3 r = p_[i] - pm;
        const double m = kWeight[i];
        l = l + cross(r, v_[i]) * m;
        xx += m * (r.y * r.y + r.z * r.z);
        xy -= m * r.x * r.y;
        xz -= m * r.x * r.z;
        yy += m * (r.x * r.x + r.z * r.z);
        yz -= m * r.y * r.z;
        zz += m * (r.x * r.x + r.y * r.y);
    }
    const double c0 = yy * zz - yz * yz, c1 = xz * yz - xy * zz, c2 = xy * yz - xz * yy;
    const double det = xx * c0 + xy * c1 + xz * c2;
    if (det <= 1e-3) {
        return;
    }
    const double c3 = xy * xz - xx * yz;
    const V3 spin =
        V3{c0 * l.x + c1 * l.y + c2 * l.z, c1 * l.x + (xx * zz - xz * xz) * l.y + c3 * l.z,
           c2 * l.x + c3 * l.y + (xx * yy - xy * xy) * l.z} *
        (1 / det);
    for (std::size_t i = 0; i < kFlesh; ++i) {
        v_[i] = mix(v_[i], vm + cross(spin, p_[i] - pm), much);
    }
}

void Ragdoll::step(double dt) {
    const std::vector<V3> old = p_;
    for (std::size_t i = 0; i < p_.size(); ++i) {
        v_[i].z -= kGravity * dt;
        p_[i] = p_[i] + v_[i] * dt;
    }
    stiffen(dt);
    const double limp = std::clamp((time_ - tone_) / 0.7, 0.0, 1.0);
    for (const Link& link : links_) {
        const V3 d = p_[link.j] - p_[link.i];
        const double l = std::max(length(d), 1e-6), wide = link.lo + link.open * limp;
        const double want = l < link.lo   ? link.lo
                            : l > link.hi ? link.hi
                            : l < wide    ? l + (wide - l) * 0.02
                                          : l;
        const double wi = 1 / kWeight[link.i], wj = 1 / kWeight[link.j];
        const double f = link.k * (l - want) / l / (wi + wj);
        p_[link.i] = p_[link.i] + d * (f * wi);
        p_[link.j] = p_[link.j] - d * (f * wj);
    }
    bend_right();
    hold_weapon();
    land(old, dt);
    damp(dt);
    tick(dt);
}

void Ragdoll::keep() {
    Pose pose;
    struct Block {
        M3 chest, hips;
        V3 seat;
    };
    const auto block = [](const std::vector<V3>& q) {
        const V3 seat = mix(q[jHipL], q[jHipR], 0.5);
        const V3 up = mix(q[jShoulderL], q[jShoulderR], 0.5) - seat;
        return Block{axes(up, q[jShoulderL] - q[jShoulderR]), axes(up, q[jHipL] - q[jHipR]), seat};
    };
    const Block was = block(rest), now = block(p_);
    std::array<M3, kParts> turn{};
    const auto set = [&](std::uint8_t part, const M3& m, V3 from, V3 to) {
        turn[part] = m;
        pose.turn[part] = m * turn_body;
        pose.shift[part] = to - m * from;
    };
    set(kChest, now.chest * transpose(was.chest), rest[jNeck], p_[jNeck]);
    set(kHips, now.hips * transpose(was.hips), was.seat, now.seat);
    for (std::uint8_t part = 0; part < kWeapon; ++part) {
        if (part == kChest || part == kHips) {
            continue;
        }
        const Bone& bone = kBones[part];
        const M3& parent = turn[bone.parent];
        const V3 d = unit(parent * (rest[bone.b] - rest[bone.a])),
                 e = unit(p_[bone.b] - p_[bone.a]);
        set(part, between(d, e) * parent, rest[bone.a], p_[bone.a]);
    }
    if (p_.size() > kFlesh) {
        const V3 e = unit(p_[jWeaponB] - p_[jWeaponA]);
        weapon_turn_ = between(weapon_dir_, e) * weapon_turn_;
        weapon_dir_ = e;
        set(kWeapon, weapon_turn_, rest[jWeaponA], p_[jWeaponA]);
    }
    pose.root = now.seat;
    pose.t = time_;
    std::ranges::copy(p_, pose.joint.begin());
    poses.push_back(pose);
}

double Ragdoll::thrown() const {
    return dot(poses.back().root - poses.front().root, dir) / kTilePx;
}

Ragdoll Ragdoll::aim(const Rig& rig, std::uint8_t dir16, Hit hit, V3 blow, std::uint32_t seed,
                     std::shared_ptr<const Ground> ground) {
    const double usual = kBlows[static_cast<std::size_t>(hit)].thrown;
    double want = usual * (1 + 0.15 * (2 * Dice(seed + 77)() - 1));
    const V3 way = unit({blow.x, blow.y, 0});
    for (double far = 0; far < want + 0.4; far += 0.1) { // short of the next wall or the shore
        if (!ground->open(way.x * far * kTilePx, way.y * far * kTilePx)) {
            want = std::max(0.2, far - 0.5);
            break;
        }
    }
    const auto plain = ground->level() ? ground : std::make_shared<const Ground>();
    std::optional<Ragdoll> best;
    std::optional<std::pair<double, double>> last; // gain, throw
    double miss = 1e9, gain = 1, best_gain = 1, slope = usual;
    for (int i = 0; i < 6 && miss > 0.1 * want; ++i) {
        Ragdoll fall(rig, dir16, hit, blow, seed, plain, gain);
        const double got = fall.thrown();
        if (last && std::abs(gain - last->first) > 0.01) {
            slope =
                std::clamp((got - last->second) / (gain - last->first), 0.3 * usual, 2.5 * usual);
        }
        last = {gain, got};
        if (std::abs(got - want) < miss) {
            miss = std::abs(got - want);
            best = std::move(fall);
            best_gain = gain;
        }
        gain = std::clamp(gain + (want - got) / slope, 0.1, 4.0);
    }
    return ground->level() ? std::move(*best)
                           : Ragdoll(rig, dir16, hit, blow, seed, std::move(ground), best_gain);
}

// ---------------------------------------------------------------- the camera

namespace {

/// A picture that grows out of where its spots lie, anchored on the ground point.
struct Sheet {
    double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
    int w = 0, h = 0, ax = 0, ay = 0;

    void hold(double x, double y) {
        x0 = std::min(x0, x);
        y0 = std::min(y0, y);
        x1 = std::max(x1, x);
        y1 = std::max(y1, y);
    }
    void lay() {
        ax = static_cast<int>(std::ceil(-x0)) + 2;
        ay = static_cast<int>(std::ceil(-y0)) + 2;
        w = static_cast<int>(std::floor(x1)) + ax + 3;
        h = static_cast<int>(std::floor(y1)) + ay + 3;
    }
    [[nodiscard]] Picture print(const std::vector<std::uint32_t>& px) const {
        auto image = std::make_shared<render::Rgba>();
        image->width = static_cast<std::uint16_t>(w);
        image->height = static_cast<std::uint16_t>(h);
        image->pixels.reserve(4 * px.size());
        for (const std::uint32_t c : px) {
            for (const std::uint32_t shift : {0U, 8U, 16U, 24U}) {
                image->pixels.push_back(static_cast<std::uint8_t>(c >> shift));
            }
        }
        return {std::move(image), ax, ay};
    }
};

} // namespace

Sight sight(std::uint8_t rot) {
    // The game's quarter turns of the view (app::world_to_view_pt), then to the right and to the
    // front of it.
    const double c = std::array{1.0, 0.0, -1.0, 0.0}[rot & 3U] * kDiagonal;
    const double n = std::array{0.0, -1.0, 0.0, 1.0}[rot & 3U] * kDiagonal;
    return {{n - c, c + n, 0}, {c + n, c - n, 0}};
}

Photo photograph(const Body& body, const Pose& pose, V3 place, const Ground& ground,
                 std::uint8_t rot, std::span<const std::uint32_t> colours) {
    if (body.spots.empty()) {
        return {};
    }
    const double s = 1 / per_px(body.group);
    const Sight look = sight(rot);
    const auto right = [&](V3 v) { return dot(v, look.right); };
    const auto forward = [&](V3 v) { return dot(v, look.front); };
    const auto [rise_x, rise_y] = ground.slope(place.x, place.y);
    struct Seen {
        double x, y, depth, shade_x, shade_y, glow;
    };
    std::vector<Seen> seen;
    seen.reserve(body.spots.size());
    Sheet sheet, dark;
    for (const Spot& spot : body.spots) {
        V3 at = pose.where(spot.part, spot.at);
        if (spot.share > 0) {
            at = mix(at, pose.where(spot.other, spot.at), spot.share);
        }
        at = at - place;
        const double floor = at.x * rise_x + at.y * rise_y, z = std::max(at.z, floor) * s;
        const double x = right(at) * s, g = forward(at) * s, up = z - floor * s;
        const V3 out = pose.turn[spot.part] * V3{spot.out[0], spot.out[1], spot.out[2]};
        const Seen& e = seen.emplace_back(
            Seen{x, g * kFlat - z * kUp, g * kUp + z * kFlat, x + kSunX * up,
                 g * kFlat - floor * s * kUp + kSunY * up,
                 lamp(right(out), forward(out), out.z) / static_cast<double>(spot.lit)});
        sheet.hold(e.x, e.y);
        dark.hold(e.shade_x, e.shade_y);
    }
    sheet.lay();
    dark.lay();
    // The body's own pictures were cut with a shift of the anchor: put it back.
    const auto pixel = [&body](const Sheet& on, double x, double y) {
        return static_cast<std::size_t>(std::floor(y + on.ay + body.dy)) *
                   static_cast<std::size_t>(on.w) +
               static_cast<std::size_t>(std::floor(x + on.ax + body.dx));
    };
    const std::size_t area = static_cast<std::size_t>(sheet.w) * static_cast<std::size_t>(sheet.h);
    std::vector<double> front(area, -1e9);
    for (const Seen& e : seen) {
        double& f = front[pixel(sheet, e.x, e.y)];
        f = std::max(f, e.depth);
    }
    struct Sum {
        double r = 0, g = 0, b = 0, n = 0;
    };
    std::vector<Sum> sums(area); // the front layer, averaged: no flicker while the body turns
    for (std::size_t i = 0; i < seen.size(); ++i) {
        const Seen& e = seen[i];
        const std::size_t q = pixel(sheet, e.x, e.y);
        if (e.depth < front[q] - 0.75) {
            continue;
        }
        const std::uint32_t rgba = colours.empty() ? body.spots[i].rgba : colours[i];
        sums[q].r += e.glow * (rgba & 255U);
        sums[q].g += e.glow * (rgba >> 8U & 255U);
        sums[q].b += e.glow * (rgba >> 16U & 255U);
        ++sums[q].n;
    }
    std::vector<std::uint32_t> px(area);
    for (std::size_t q = 0; q < area; ++q) {
        const Sum& sum = sums[q];
        if (sum.n > 0) {
            const auto level = [&sum](double v) {
                return static_cast<std::uint32_t>(std::min(255.0, std::floor(v / sum.n + 0.5)));
            };
            px[q] = 0xff000000U | level(sum.b) << 16U | level(sum.g) << 8U | level(sum.r);
        }
    }
    std::vector<std::uint32_t> shade(static_cast<std::size_t>(dark.w) *
                                     static_cast<std::size_t>(dark.h));
    for (std::size_t i = 0; i < seen.size(); ++i) {
        if (body.spots[i].dark) {
            shade[pixel(dark, seen[i].shade_x, seen[i].shade_y)] = 0xff000000U;
        }
    }
    return {sheet.print(px), dark.print(shade)};
}

} // namespace anno::app::ragdoll
