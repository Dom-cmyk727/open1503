// See shipwreck.hpp.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numbers>
#include <set>

#include <anno/app/shipwreck.hpp>
#include <anno/sim/types.hpp>

namespace anno::app::ragdoll {

namespace {

constexpr double kHalf = 0.70710678118654752;
/// px0 per step of the depth byte, and where the middle of a step is; fitted by reprojection.
constexpr double kDepth = 2.2, kDepth0 = 0.5;
constexpr double kCell = 3; ///< px0: grid of the hull's inside
constexpr int kLayers = 50, kLowest = -6;
constexpr float kClear = std::numeric_limits<float>::quiet_NaN();
constexpr std::array<double, 3> kFresh{188, 138, 82}, kChar{30, 21, 15};

/// px0 the turning axis lies right of the anchor (fitted; else 0).
double axis_of(std::uint32_t kind) {
    return kind == 1501u ? 1.1 : kind == 1503u ? -1 : kind == 1504u ? 2.25 : 0;
}

/// Where the cannons look out, the same on both sides. Read off the pictures; the trading ships
/// carry none.
std::vector<V3> guns_of(std::uint32_t kind) {
    switch (kind) {
    case sim::kGolondrinaKind:
        return {{6, 30, 30}};
    case 1501u:
        return {{-67, 39, 27}, {-45, 41, 27}, {-22, 41, 27}, {0, 41, 27},  {22, 41, 27},
                {44, 39, 27},  {66, 35, 27},  {-55, 41, 12}, {-33, 41, 12}, {-11, 42, 11},
                {11, 42, 11},  {34, 42, 11},  {55, 39, 11}};
    case 1504u:
        return {{-25, 32, 29}, {-6, 31, 29}, {14, 31, 29}};
    case 1506u:
        return {{-80, 27, 38}, {-67, 32, 35}, {20, 40, 27}, {36, 34, 29},
                {53, 28, 30},  {25, 34, 48},  {41, 30, 49}};
    case 1507u:
        return {{-79, 30, 28}, {-62, 34, 26}, {-44, 36, 24}, {-25, 36, 22},
                {-7, 35, 21},  {13, 36, 21},  {31, 35, 22},  {51, 28, 26},
                {-77, 30, 52}, {-60, 33, 47}, {80, 25, 73}};
    case 1508u:
        return {{41, 25, 58}};
    default:
        return {};
    }
}

int down(double v) {
    return static_cast<int>(std::floor(v));
}
std::size_t index(int v) {
    return static_cast<std::size_t>(v);
}
double sign(double v) {
    return v < 0 ? -1 : 1;
}
double red(std::uint32_t c) {
    return c & 255U;
}
double green(std::uint32_t c) {
    return c >> 8U & 255U;
}
double blue(std::uint32_t c) {
    return c >> 16U & 255U;
}
std::uint32_t scaled(std::uint32_t c, double f) {
    return pack_rgb(red(c) * f, green(c) * f, blue(c) * f);
}
std::vector<std::uint32_t> pixels_of(const Picture& p) {
    std::vector<std::uint32_t> px(p.image->pixels.size() / 4);
    std::memcpy(px.data(), p.image->pixels.data(), px.size() * 4);
    for (std::uint32_t& c : px) {
        c = c >> 24U != 0 ? c | 0xff000000U : 0;
    }
    return px;
}

/// The turn by the vector `w` (radians).
M3 turn_by(V3 w) {
    const double l = length(w);
    if (l < 1e-9) {
        return kUnturned;
    }
    const auto [x, y, z] = w * (1 / l);
    const double s = std::sin(l), c = std::cos(l), o = 1 - c;
    return {c + x * x * o,     x * y * o - z * s, x * z * o + y * s,
            x * y * o + z * s, c + y * y * o,     y * z * o - x * s,
            x * z * o - y * s, y * z * o + x * s, c + z * z * o};
}
M3 square(const M3& r) {
    const V3 a = unit({r[0], r[3], r[6]}), b0{r[1], r[4], r[7]};
    const V3 b = unit(b0 - a * dot(a, b0)), c = cross(a, b);
    return {a.x, b.x, c.x, a.y, b.y, c.y, a.z, b.z, c.z};
}
V3 column(const M3& r, std::size_t k) {
    return {r[k], r[3 + k], r[6 + k]};
}
/// How far each pixel is from the anchor towards the viewer, freed of the byte's steps.
std::vector<float> depth_of(const render::Rgba& im) {
    const int w = im.width, h = im.height;
    std::vector<float> raw(index(w * h), kClear), out(index(w * h), kClear);
    for (std::size_t q = 0; q < raw.size(); ++q) {
        if (im.pixels[4 * q + 3] != 0) {
            raw[q] = static_cast<float>(-(static_cast<std::int8_t>(im.z[q]) + kDepth0) * kDepth);
        }
    }
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float m = raw[index(y * w + x)];
            if (std::isnan(m)) {
                continue;
            }
            float t = 0, n = 0;
            for (int j = std::max(0, y - 2); j <= std::min(h - 1, y + 2); ++j) {
                for (int i = std::max(0, x - 2); i <= std::min(w - 1, x + 2); ++i) {
                    const float v = raw[index(j * w + i)];
                    if (std::abs(v - m) < 4.6F) {
                        t += v;
                        ++n;
                    }
                }
            }
            out[index(y * w + x)] = t / n;
        }
    }
    return out;
}

ShipModel::Spots scan(std::uint32_t kind, const ShipSides& sides, std::size_t group) {
    ShipModel::Spots s;
    s.unit = per_px(group);
    s.ox = axis_of(kind) / s.unit;
    s.pictures = sides[group];
    const auto small = [](double v, double fine) {
        return static_cast<std::int16_t>(std::clamp(std::lround(v * fine), -32767L, 32767L));
    };
    for (std::size_t k = 0; k < 16; ++k) {
        const Picture& p = sides[group][k];
        const int w = p.image->width, h = p.image->height;
        s.depth[k] = depth_of(*p.image);
        const std::vector<float>& z = s.depth[k];
        const std::vector<std::uint32_t> px = pixels_of(p);
        const PictureAxes a = picture_axes(static_cast<double>(k));
        const auto at = [&](int x, int y, double o) -> double {
            if (x < 0 || y < 0 || x >= w || y >= h) {
                return kClear;
            }
            const double v = z[index(y * w + x)];
            return std::abs(v - o) < 7 ? v : kClear;
        };
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const std::uint32_t c = px[index(y * w + x)];
                if (c == 0) {
                    continue;
                }
                const double d = z[index(y * w + x)], r = (x + 0.5 - p.ax - s.ox) * s.unit;
                const double t = (y + 0.5 - p.ay) * s.unit, near = kFlat * t + kUp * d;
                const auto slope = [&](double from, double to) {
                    const bool f = !std::isnan(from), g = !std::isnan(to);
                    return (f && g ? (to - from) / 2 : f ? d - from : g ? to - d : 0) / s.unit;
                };
                const double gr = slope(at(x - 2, y, d), at(x + 2, y, d)) / 2;
                const double gs = slope(at(x, y - 2, d), at(x, y + 2, d)) / 2;
                const double l = std::sqrt(gr * gr + gs * gs + 1);
                const double nr = -gr / l, nn = (-gs * kFlat + kUp) / l;
                const double nu = (gs * kUp + kFlat) / l;
                s.at.push_back({small(r * a.rx + near * a.nx, ShipModel::Spots::kFine),
                                small(r * a.ry + near * a.ny, ShipModel::Spots::kFine),
                                small(kFlat * d - kUp * t, ShipModel::Spots::kFine)});
                s.out.push_back({static_cast<std::int8_t>(std::lround(127 * (nr * a.rx + nn * a.nx))),
                                 static_cast<std::int8_t>(std::lround(127 * (nr * a.ry + nn * a.ny))),
                                 static_cast<std::int8_t>(std::lround(127 * nu))});
                s.lit.push_back(static_cast<std::uint8_t>(
                    std::clamp(std::lround(lamp(nr, nn, nu) * ShipModel::Spots::kLit), 1L, 255L)));
                s.rgb.push_back(c);
            }
        }
        s.from[k + 1] = s.rgb.size();
    }
    return s;
}

} // namespace

double hash01(int a, int b, int c) {
    std::uint32_t h = static_cast<std::uint32_t>(a) * 374761393U +
                      static_cast<std::uint32_t>(b) * 668265263U +
                      static_cast<std::uint32_t>(c) * 2147483642U;
    h = (h ^ h >> 13U) * 1274126177U;
    return (h ^ h >> 16U) / 4294967296.0;
}
double smooth(double a, double b, double v) {
    const double t = std::clamp((v - a) / (b - a), 0.0, 1.0);
    return t * t * (3 - 2 * t);
}
std::uint32_t pack_rgb(double r, double g, double b) {
    const auto level = [](double v) {
        return static_cast<std::uint32_t>(std::clamp(std::floor(v + 0.5), 0.0, 255.0));
    };
    return 0xff000000U | level(b) << 16U | level(g) << 8U | level(r);
}
M3 heading(double dir16) {
    const double a = dir16 * std::numbers::pi / 8, c = std::cos(a), s = std::sin(a);
    return {-c, -s, 0, s, -c, 0, 0, 0, 1};
}
PictureAxes picture_axes(double k) {
    const double a = k * std::numbers::pi / 8, c = std::cos(a), s = std::sin(a);
    return {(s + c) * kHalf, (s - c) * kHalf, (s - c) * kHalf, -(s + c) * kHalf};
}

// ---- the pictures as a model

std::shared_ptr<const ShipModel> ShipModel::make(std::uint32_t kind, const ShipArt& art) {
    for (const ShipSides& sides : art) {
        for (const auto& group : sides) {
            for (const Picture& p : group) {
                if (!p.image || p.image->width == 0 || p.image->height == 0 ||
                    p.image->z.size() * 4 != p.image->pixels.size()) {
                    return nullptr;
                }
            }
        }
    }
    const std::shared_ptr<ShipModel> model(new ShipModel(art));
    model->kind = kind;
    model->axis = axis_of(kind);
    for (std::size_t g = 0; g < render::kGroups; ++g) {
        constexpr int kEdge = 8;
        Room& room = model->room[g];
        for (const ShipSides& sides : art) {
            for (const Picture& p : sides[g]) {
                room.side = std::max({room.side, p.ax + kEdge, p.image->width - p.ax + kEdge});
                room.up = std::max(room.up, p.ay + kEdge);
                room.down = std::max(room.down, p.image->height - p.ay + kEdge);
            }
        }
    }
    model->look_inside();
    if (model->hull.size() < 8) {
        return nullptr;
    }
    model->find_masts();
    for (const V3 g : guns_of(kind)) {
        model->guns.push_back(g);
        model->guns.push_back({g.x, -g.y, g.z});
    }
    return model;
}

const ShipModel::Spots& ShipModel::spots(std::size_t act, std::size_t group) const {
    Kept& kept = kept_[act][group];
    std::call_once(kept.once, [&] { kept.spots = scan(kind, art_[act], group); });
    return kept.spots;
}

void ShipModel::look_inside() {
    const Spots& base = spots(0, 0);
    int widest = 0;
    for (const Picture& p : base.pictures) {
        widest = std::max({widest, p.ax, p.image->width - p.ax});
    }
    rx_ = static_cast<int>(std::ceil(widest / kCell));
    ry_ = static_cast<int>(std::ceil(70 / kCell));
    nx_ = 2 * rx_ + 1;
    ny_ = 2 * ry_ + 1;
    solid_.assign(index(nx_ * ny_ * kLayers), 0);
    std::array<PictureAxes, 16> axes{};
    for (std::size_t k = 0; k < 16; ++k) {
        axes[k] = picture_axes(static_cast<double>(k));
    }
    for (int ix = 0; ix < nx_; ++ix) {
        for (int iy = 0; iy < ny_; ++iy) {
            for (int iz = 0; iz < kLayers; ++iz) {
                const double x = (ix - rx_) * kCell, y = (iy - ry_) * kCell;
                const double z = (iz + kLowest) * kCell;
                const auto hidden = [&](std::size_t k) {
                    const PictureAxes& a = axes[k];
                    const Picture& p = base.pictures[k];
                    const double near = x * a.nx + y * a.ny;
                    const int sx = down(x * a.rx + y * a.ry + p.ax + base.ox);
                    const int sy = down(near * kFlat - z * kUp + p.ay);
                    return sx >= 0 && sy >= 0 && sx < p.image->width && sy < p.image->height &&
                           base.depth[k][index(sy * p.image->width + sx)] >
                               near * kUp + z * kFlat + 1;
                };
                std::size_t k = 0;
                while (k < 16 && hidden(k)) {
                    ++k;
                }
                solid_[index((ix * ny_ + iy) * kLayers + iz)] = k == 16 ? 1 : 0;
            }
        }
    }
    for (int ix = 0; ix < nx_; ++ix) {
        int lo = 0, hi = -1, left = 0, right = 0;
        for (int iz = 0; iz < kLayers; ++iz) {
            int a = -1, b = -1, n = 0;
            for (int iy = 0; iy < ny_; ++iy) {
                if (solid_[index((ix * ny_ + iy) * kLayers + iz)] != 0) {
                    a = a < 0 ? iy : a;
                    b = iy;
                    ++n;
                }
            }
            if (n < 4) {
                continue;
            }
            if (hi < 0) {
                lo = iz;
                left = a;
                right = b;
            }
            hi = iz;
        }
        if (hi >= 0) {
            hull.push_back({(ix - rx_) * kCell, (lo + kLowest) * kCell, (hi + kLowest) * kCell,
                            (left - ry_) * kCell, (right - ry_) * kCell});
        }
    }
    if (hull.empty()) {
        return;
    }
    aft = hull.front().x;
    fore = hull.back().x;
    std::vector<double> low;
    for (const Slice& s : hull) {
        low.push_back(s.lo);
        beam = std::max(beam, s.b - s.a);
    }
    std::ranges::nth_element(low, low.begin() + static_cast<std::ptrdiff_t>(low.size() / 2));
    level = low[low.size() / 2] + 2;
}

bool ShipModel::solid(V3 p) const {
    const auto cell = [](double v) { return down(v / kCell + 0.5); };
    const int ix = cell(p.x) + rx_, iy = cell(p.y) + ry_, iz = cell(p.z) - kLowest;
    return ix >= 0 && iy >= 0 && iz >= 0 && ix < nx_ && iy < ny_ && iz < kLayers &&
           solid_[index((ix * ny_ + iy) * kLayers + iz)] != 0;
}

const ShipModel::Slice& ShipModel::slice(double x) const {
    // They lie side by side as good as always, so the guess is hardly ever off.
    const double guess = std::clamp((x - aft) / kCell, 0.0, static_cast<double>(hull.size() - 1));
    auto k = static_cast<std::size_t>(guess + 0.5);
    while (k > 0 && std::abs(hull[k - 1].x - x) <= std::abs(hull[k].x - x)) {
        --k;
    }
    while (k + 1 < hull.size() && std::abs(hull[k + 1].x - x) < std::abs(hull[k].x - x)) {
        ++k;
    }
    return hull[k];
}

bool ShipModel::in_hull(V3 p) const {
    const double hi = slice(p.x).hi;
    if (p.x < aft - 14 || p.z < hi || (p.x > fore - 25 && p.z < hi + 22 + 0.5 * (p.x - fore))) {
        return true; // stern, sides, bowsprit
    }
    constexpr std::array<V3, 6> kUnder{
        {{0, 0, 0}, {0, 0, -9}, {0, 6, -4}, {0, -6, -4}, {6, 0, -4}, {-6, 0, -4}}};
    return std::ranges::any_of(kUnder, [&](V3 o) { return solid(p + o); });
}

void ShipModel::find_masts() { // upright, thin and in the middle
    const Spots& base = spots(0, 0);
    std::map<int, std::set<int>> seen;
    for (std::size_t j = 0; j < base.size(); ++j) {
        const V3 p = base.where(j);
        if (std::abs(p.y) < 4) {
            seen[down(p.x / 3 + 0.5)].insert(down(p.z / 3 + 0.5));
        }
    }
    std::vector<Mast> found;
    for (const auto& [x, heights] : seen) {
        if (3 * x < aft || 3 * x > fore) {
            continue;
        }
        const int foot = down(slice(3 * x).hi / 3 + 0.5) + 3;
        int top = foot;
        std::size_t n = 0;
        for (int z = foot, miss = 0; miss < 6; ++z) {
            if (heights.contains(z)) {
                top = z;
                miss = 0;
                ++n;
            } else {
                ++miss;
            }
        }
        if (top - foot > 22) {
            found.push_back({3.0 * x, 3.0 * foot - 9, 3.0 * top, n});
        }
    }
    std::ranges::stable_sort(found, std::greater<>{}, &Mast::seen);
    for (const Mast& m : found) {
        if (masts.size() < 3 && std::ranges::all_of(masts, [&](const Mast& o) {
                return std::abs(o.x - m.x) > 28;
            })) {
            masts.push_back(m);
        }
    }
    std::ranges::sort(masts, {}, &Mast::x);
}

bool ShipModel::pole(V3 p) const {
    return std::ranges::any_of(masts, [&](const Mast& m) {
        return std::abs(p.x - m.x) < 6 && std::abs(p.y) < 6 && p.z > m.foot;
    });
}

Mark aim(const ShipModel& model, std::size_t act, V3 from, std::span<const Hole> holes,
         Dice& dice) {
    const ShipModel::Spots& s = model.spots(act, 0);
    const V3 v = unit({from.x, from.y, 0});
    const bool rig = dice() < 0.16;
    std::vector<V3> up;
    for (std::size_t g = 0; g < model.guns.size(); ++g) {
        const bool lost = std::ranges::any_of(
            holes, [&](const Hole& h) { return std::ranges::find(h.guns, g) != h.guns.end(); });
        if (!lost && model.guns[g].y * v.y > 0) {
            up.push_back(model.guns[g]);
        }
    }
    const V3* gun = nullptr;
    if (!rig && !up.empty() && dice() < 0.55) {
        gun = &up[static_cast<std::size_t>(dice() * static_cast<double>(up.size()))];
    }
    for (int i = 0; i < 4000; ++i) {
        const auto j = static_cast<std::size_t>(dice() * static_cast<double>(s.size()));
        const V3 p = s.where(j);
        if (p.x < model.aft + 12 || p.x > model.fore - 12 || p.z < 7 ||
            dot(s.normal(j), v) < (rig ? 0.1 : 0.55) ||
            (gun != nullptr && i < 3000 && std::hypot(p.x - gun->x, p.z - gun->z) > 9) ||
            model.in_hull(p) == rig || std::ranges::any_of(holes, [&](const Hole& h) {
                return length(h.c - p) < 1.3 * h.r;
            })) {
            continue;
        }
        return {p, v};
    }
    return {{0, v.y * model.beam / 2, 20}, v};
}

// ---- damage

void Pieces::put(V3 p, V3 n, double light, std::uint32_t c) {
    const auto f = [](V3 v) {
        return std::array{static_cast<float>(v.x), static_cast<float>(v.y),
                          static_cast<float>(v.z)};
    };
    at.push_back(f(p));
    out.push_back(f(n));
    lit.push_back(static_cast<float>(light));
    rgb.push_back(c);
}

namespace {

void put(Pieces& to, const ShipModel::Spots& s, std::size_t j, std::uint32_t c) {
    to.put(s.where(j), s.normal(j), s.light(j), c);
}

/// Spots that come off as one body, thrown with speed `v`.
Chunk come_off(Pieces pieces, const M3& turn, V3 place, V3 v, double spin, double level,
              Dice& dice) {
    auto body = std::make_shared<Loose>();
    const std::size_t n = pieces.size();
    const auto where = [&](std::size_t j) {
        return V3{pieces.at[j][0], pieces.at[j][1], pieces.at[j][2]};
    };
    for (std::size_t j = 0; j < n; ++j) {
        body->o = body->o + where(j) * (1 / static_cast<double>(n));
    }
    body->far = {1, 1, 1};
    double reach = 0;
    for (std::size_t j = 0; j < n; ++j) {
        const V3 d = where(j) - body->o;
        body->far = {std::max(body->far.x, std::abs(d.x)), std::max(body->far.y, std::abs(d.y)),
                     std::max(body->far.z, std::abs(d.z))};
        reach = std::max(reach, length(d));
    }
    body->x = turn * body->o + place;
    body->v = v;
    body->turn = turn;
    body->level = level;
    const double a = dice() - 0.5, b = dice() - 0.5, c = dice() - 0.5;
    body->w = V3{a, b, c} * spin;
    body->soak = 4 + 7 * dice();
    return {std::move(pieces), std::move(body), reach, false};
}

} // namespace

bool Hull::lost(std::size_t gun) const {
    return std::ranges::any_of(
        holes_, [&](const Hole& h) { return std::ranges::find(h.guns, gun) != h.guns.end(); });
}

Hull::Skin& Hull::skin(std::size_t act, std::size_t group) {
    const ShipModel::Spots& s = model_->spots(act, group);
    std::unique_ptr<Skin>& kept = skins_[act][group];
    if (!kept) {
        kept = std::make_unique<Skin>();
        kept->rgb = s.rgb;
        kept->gone.assign(s.size(), 0);
    }
    for (; kept->done < holes_.size(); ++kept->done) {
        bore(*kept, s, holes_[kept->done]);
    }
    return *kept;
}

/// How deep the spot lies in a hole: > 0 inside, 0 .. -1 scorched around it. Planks break one by
/// one, at different lengths.
double Hull::depth(const Hole& hole, V3 p) const {
    const V3 q = p - hole.c;
    const double d = std::sqrt(q.x * q.x / 2.1025 + q.y * q.y + q.z * q.z);
    const int row = down((p.z + 0.2 * p.y) / 2.4);
    const double deep =
        1 - d / (hole.r *
                 (0.62 + 0.62 * hash01(row, q.x > 0 ? 1 : 2, static_cast<int>(hole.seed))));
    // A mast is splintered, never cut into pieces that hang in the air.
    return deep > -0.2 && model_->pole(p) ? -0.2 : deep;
}

/// Iron of the cannon: the barrel with its muzzle, not the port around it.
bool Hull::barrel(V3 gun, V3 p, std::uint32_t rgba) const {
    if (p.y * sign(gun.y) < std::abs(gun.y) - 24 || std::abs(p.x - gun.x) > 7.5) {
        return false;
    }
    const double off = std::hypot(p.x - gun.x, p.z - gun.z);
    if (off < 5 || off > 7.5) {
        return off < 5;
    }
    const double r = red(rgba), b = blue(rgba), all = r + green(rgba) + b;
    return all < 80 || (all < 440 && b > 0.82 * r && b - r < 45);
}

void Hull::bore(Skin& skin, const ShipModel::Spots& s, const Hole& hole) const {
    const double reach = 2.2 * hole.r;
    const int seed = static_cast<int>(hole.seed);
    for (std::size_t j = 0; j < s.size(); ++j) {
        if (skin.gone[j] != 0) {
            continue;
        }
        const V3 p = s.where(j);
        for (const std::size_t g : hole.guns) {
            if (barrel(model_->guns[g], p, s.rgb[j])) {
                skin.gone[j] = 1;
            }
        }
        if (skin.gone[j] != 0 || std::abs(p.x - hole.c.x) > reach ||
            std::abs(p.y - hole.c.y) > reach || std::abs(p.z - hole.c.z) > reach) {
            continue;
        }
        const double d = depth(hole, p);
        const double grain = hash01(down(p.x / 5), down(p.z / 2.4), seed);
        if (d > 0) {
            if (!model_->solid(p - hole.n * 7)) {
                skin.gone[j] = 1;
                continue;
            }
            const double rib = std::abs(std::fmod(p.x + 500, 9)) < 1.6 ? 0.5 : 0;
            const double edge = d < 0.2 ? 1 - d / 0.2 : 0;
            const auto tone = [&](std::size_t i) {
                return kChar[i] * (0.7 + 0.6 * grain) * (1 + rib) +
                       (kFresh[i] * (0.6 + 0.5 * grain) - kChar[i]) * edge;
            };
            skin.rgb[j] = pack_rgb(tone(0), tone(1), tone(2));
        } else if (d > -0.7) {
            skin.rgb[j] = scaled(skin.rgb[j], 1 - 0.5 * (1 + d / 0.7) * (0.5 + 0.5 * grain));
        }
    }
}

const Hull::View& Hull::view(std::size_t pic, std::size_t group, std::size_t act) {
    const std::array key{act, group, pic};
    if (const auto it = views_.find(key); it != views_.end()) {
        it->second.used = ++uses_;
        return it->second;
    }
    if (constexpr std::size_t kKept = 14; views_.size() >= kKept) {
        views_.erase(std::ranges::min_element(
            views_, {}, [](const auto& kept) { return kept.second.used; }));
    }
    View& v = views_[key];
    v.used = ++uses_;
    const ShipModel::Spots& s = model_->spots(act, group);
    const Picture& im = s.pictures[pic];
    const int w = v.w = im.image->width, h = v.h = im.image->height;
    v.ax = im.ax;
    v.ay = im.ay;
    v.depth = s.depth[pic];
    v.px = pixels_of(im);
    if (holes_.empty()) {
        return v;
    }
    const Skin& skin = this->skin(act, group);
    std::vector<std::uint32_t> hollow;
    std::vector<float> z(v.px.size(), kClear);
    for (std::size_t q = 0, j = s.from[pic]; q < v.px.size(); ++q) {
        if (v.px[q] == 0) {
            continue;
        }
        if (skin.gone[j] != 0) {
            v.px[q] = 0;
            z[q] = -1e9F;
            hollow.push_back(static_cast<std::uint32_t>(q));
        } else {
            v.px[q] = skin.rgb[j];
        }
        ++j;
    }
    if (hollow.empty()) {
        return v;
    }
    const PictureAxes a = picture_axes(static_cast<double>(pic));
    for (std::size_t j = 0; j < s.size(); ++j) {
        if (skin.gone[j] != 0) {
            continue;
        }
        const V3 p = s.where(j);
        const double near = p.x * a.nx + p.y * a.ny;
        const int x = down((p.x * a.rx + p.y * a.ry) / s.unit + v.ax + s.ox);
        const int y = down((near * kFlat - p.z * kUp) / s.unit + v.ay);
        if (x < 0 || y < 0 || x >= w || y >= h) {
            continue;
        }
        const std::size_t q = index(y * w + x);
        if (const auto d = static_cast<float>(near * kUp + p.z * kFlat); d > z[q]) {
            z[q] = d;
            v.px[q] = skin.rgb[j];
        }
    }
    const auto around = [&](std::uint32_t q, const auto& each) {
        const int x = static_cast<int>(q) % w, y = static_cast<int>(q) / w;
        for (int j = std::max(0, y - 1); j <= std::min(h - 1, y + 1); ++j) {
            for (int i = std::max(0, x - 1); i <= std::min(w - 1, x + 1); ++i) {
                each(index(j * w + i));
            }
        }
    };
    for (int round = 0; round < 3; ++round) { // spots of a turned picture leave gaps
        struct Add {
            std::uint32_t q, c;
            float d;
        };
        std::vector<Add> add;
        for (const std::uint32_t q : hollow) {
            if (v.px[q] != 0) {
                continue;
            }
            double n = 0, r = 0, g = 0, b = 0, d = 0;
            around(q, [&](std::size_t p) {
                if (z[p] > -1e8F) {
                    ++n;
                    r += red(v.px[p]);
                    g += green(v.px[p]);
                    b += blue(v.px[p]);
                    d += z[p];
                }
            });
            if (n > 2) {
                add.push_back({q, pack_rgb(r / n, g / n, b / n), static_cast<float>(d / n)});
            }
        }
        for (const Add& e : add) {
            v.px[e.q] = e.c;
            z[e.q] = e.d;
        }
    }
    for (const std::uint32_t q : hollow) {
        const double r = (static_cast<int>(q) % w + 0.5 - v.ax - s.ox) * s.unit;
        const double t = (static_cast<int>(q) / w + 0.5 - v.ay) * s.unit, d0 = v.depth[q];
        const auto at = [&](double d) {
            const double near = kFlat * t + kUp * d;
            return V3{r * a.rx + near * a.nx, r * a.ry + near * a.ny, kFlat * d - kUp * t};
        };
        double d = d0;
        while (d > d0 - 130 && !model_->solid(at(d))) {
            d -= 2;
        }
        const V3 p = at(d0);
        const bool inside = d > d0 - 130;
        if (v.px[q] != 0 && z[q] > (inside ? d : -1e8) - 4) {
            v.px[q] = scaled(v.px[q], z[q] > d0 - 12 ? 1 : 0.8);
            v.depth[q] = z[q];
        } else if (inside || p.z < model_->slice(p.x).hi) {
            const double f = 0.7 + 0.6 * hash01(down(p.x / 5), down(p.z / 2.4), 3);
            v.px[q] = pack_rgb(kChar[0] * f, kChar[1] * f, kChar[2] * f);
            v.depth[q] = static_cast<float>(inside ? d : d0 - 10);
        } else {
            v.px[q] = 0;
            v.depth[q] = kClear;
            continue;
        }
        v.filled.push_back(q);
    }
    return v;
}

std::vector<std::uint32_t> Hull::wood(V3 p, double r, std::size_t pic, std::size_t act) {
    const ShipModel::Spots& s = model_->spots(act, 0);
    std::vector<std::uint32_t> out;
    for (std::size_t j = s.from[pic]; j < s.from[pic + 1] && out.size() < 60; ++j) {
        if (length(s.where(j) - p) < r) {
            out.push_back(s.rgb[j]);
        }
    }
    return out;
}

void Hull::strike(Mark at, double r, std::size_t pic, std::size_t act, const M3& turn, V3 place,
                  double level, Dice& dice, std::vector<Chunk>* out) {
    const V3 p = at.p;
    Hole hole{p, at.n, model_->in_hull(p) ? r : 0.6 * r, // sails and ropes
              static_cast<std::uint32_t>(dice() * 1e6),
              {}};
    r = hole.r;
    for (std::size_t g = 0; g < model_->guns.size(); ++g) {
        // A cannon that is hit is torn out, barrel and all.
        const V3 gun = model_->guns[g];
        if (!lost(g) && gun.y * p.y >= 0 &&
            std::hypot((gun.x - p.x) / 1.3, gun.z - p.z) <= 1.25 * r + 3) {
            hole.guns.push_back(g);
        }
    }
    if (out != nullptr) {
        struct Seed {
            V3 c;
            Pieces pieces;
        };
        std::vector<Seed> seeds(5 + static_cast<std::size_t>(4 * dice()));
        for (Seed& s : seeds) {
            const double a = dice() - 0.5, b = dice() - 0.5, c = dice() - 0.5;
            s.c = p + V3{a, b, c} * (2 * r);
        }
        std::vector<Pieces> iron(hole.guns.size());
        const ShipModel::Spots& s = model_->spots(act, 0);
        const Skin& skin = this->skin(act, 0);
        for (const std::size_t side : {pic, (pic + 4) & 15U, (pic + 12) & 15U}) {
            for (std::size_t j = s.from[side]; j < s.from[side + 1]; ++j) {
                const V3 q = s.where(j);
                if (skin.gone[j] != 0) {
                    continue;
                }
                for (std::size_t k = 0; k < iron.size(); ++k) {
                    if (barrel(model_->guns[hole.guns[k]], q, s.rgb[j])) {
                        put(iron[k], s, j, s.rgb[j]);
                    }
                }
                if (std::abs(q.x - p.x) > 2 * r || std::abs(q.z - p.z) > 1.6 * r ||
                    depth(hole, q) <= 0.1) {
                    continue;
                }
                const auto far = [&](const Seed& e) {
                    const V3 d = q - e.c;
                    return d.x * d.x / 3.24 + d.y * d.y + d.z * d.z;
                };
                put(std::ranges::min_element(seeds, {}, far)->pieces, s, j, skin.rgb[j]);
            }
        }
        const V3 away = turn * at.n;
        const auto thrown = [&](double least, double more, double around, double up, double high) {
            const double a = dice(), b = dice(), c = dice(), d = dice() - 0.5, e = dice() - 0.5;
            const double f = dice() - 0.5, rise = up + high * dice();
            return V3{away.x * (least + more * a) + d * around,
                      away.y * (least + more * b) + e * around,
                      away.z * (least + more * c) + f * around + rise};
        };
        constexpr std::size_t kFewest = 8; // spots; less is not worth a body
        for (Pieces& gun : iron) {
            if (gun.size() > kFewest) {
                out->push_back(come_off(std::move(gun), turn, place, thrown(30, 70, 60, 60, 90), 7,
                                        level, dice));
                static_cast<Loose&>(*out->back().body).soak = 0.1;
            }
        }
        for (Seed& e : seeds) {
            if (e.pieces.size() > kFewest) {
                out->push_back(come_off(std::move(e.pieces), turn, place,
                                        thrown(50, 110, 90, 70, 150), 9, level, dice));
            }
        }
    }
    holes_.push_back(std::move(hole));
    views_.clear();
}

void Hull::mend() {
    if (!holes_.empty()) {
        holes_.pop_back();
        views_.clear();
        skins_ = {};
    }
}

void Hull::rest() {
    views_.clear();
    skins_ = {};
}

Picture Hull::picture(double dir16, std::size_t group, std::size_t act) {
    const double whole = std::floor(dir16), f = dir16 - whole;
    const std::size_t pic = static_cast<std::size_t>(static_cast<int>(whole)) & 15U;
    if (f > 1e-4 && f < 0.9999) {
        return turned(pic, f, group, act);
    }
    const View& v = view(f < 0.5 ? pic : (pic + 1) & 15U, group, act);
    const ShipModel::Room& room = model_->room[group];
    auto image = std::make_shared<render::Rgba>();
    image->width = static_cast<std::uint16_t>(2 * room.side);
    image->height = static_cast<std::uint16_t>(room.up + room.down);
    image->pixels.resize(std::size_t{4} * image->width * image->height);
    for (int y = 0; y < v.h; ++y) {
        std::memcpy(&image->pixels[4 * index((y + room.up - v.ay) * image->width + room.side -
                                             v.ax)],
                    &v.px[index(y * v.w)], 4 * index(v.w));
    }
    return {std::move(image), room.side, room.up};
}

namespace {

/// One of the two pictures a ship is seen between, turned to where it looks: the hull, and `m`
/// further on the ropes and sails, which move in front of it and must not cut gaps into it.
struct Layers {
    std::vector<float> front, n;
    std::vector<std::array<float, 3>> rgb;
    std::vector<std::uint8_t> cloth;
};

} // namespace

/// A ship that looks between the pictures `pic` and `pic` + 1.
Picture Hull::turned(std::size_t pic, double f, std::size_t group, std::size_t act) {
    const ShipModel::Spots& spots = model_->spots(act, group);
    const double unit = spots.unit, ox = spots.ox;
    const ShipModel::Room& room = model_->room[group];
    const int w = 2 * room.side, h = room.up + room.down, m = w * h;
    const auto late = static_cast<float>(smooth(0.25, 0.75, f));
    const std::array<float, 2> share{1 - late, late};
    const std::array<float, 2> known{static_cast<float>(smooth(0, 0.12, 1 - f)),
                                     static_cast<float>(smooth(0, 0.12, f))};
    const std::array<int, 8> around{-1, 1, -w, w, -w - 1, -w + 1, w - 1, w + 1};
    std::array<Layers, 2> pair;
    for (std::size_t side = 0; side < 2; ++side) {
        const std::size_t from = (pic + side) & 15U;
        auto& v = const_cast<View&>(view(from, group, act)); // its `rig` is made here
        const int n = v.w * v.h;
        const double t = (f - static_cast<double>(side)) * std::numbers::pi / 8;
        const double c = std::cos(t), s = std::sin(t);
        const PictureAxes g = picture_axes(static_cast<double>(from));
        const auto px = [&](int q) { return q >= 0 && q < n && v.px[index(q)] != 0; };
        if (v.rig.empty()) {
            v.rig.assign(index(n), 0);
            v.cloth.assign(index(n), 0);
            for (int q = 0; q < n; ++q) {
                if (!px(q)) {
                    continue;
                }
                const double r = (q % v.w + 0.5 - v.ax - ox) * unit;
                const double o = (q / v.w + 0.5 - v.ay) * unit, d = v.depth[index(q)];
                const double near = kFlat * o + kUp * d;
                v.rig[index(q)] = model_->in_hull({r * g.rx + near * g.nx, r * g.ry + near * g.ny,
                                                   kFlat * d - kUp * o})
                                      ? 0
                                      : 1;
            }
            for (int q = 0; q < n; ++q) {
                const auto whole = [&](int e) { return px(q + e); };
                v.cloth[index(q)] = v.rig[index(q)] != 0 && whole(1) && whole(-1) &&
                                            whole(v.w) && whole(-v.w) && whole(v.w + 1) &&
                                            whole(v.w - 1) && whole(1 - v.w) && whole(-1 - v.w)
                                        ? 1
                                        : 0;
            }
        }
        Layers& out = pair[side];
        out.front.assign(index(2 * m), -1e9F);
        out.n.assign(index(2 * m), 0);
        out.rgb.assign(index(2 * m), {});
        out.cloth.assign(index(m), 0);
        struct Dot {
            int p, q;
            float deep, off;
        };
        std::vector<Dot> dots;
        dots.reserve(4 * (spots.from[from + 1] - spots.from[from]));
        const auto slope = [&](int a, int b) {
            if (a < 0 || b >= n) {
                return 0.0;
            }
            const double d = v.depth[index(b)] - v.depth[index(a)];
            return std::abs(d) < 8 ? d / 2 : 0.0; // NaN: 0, too
        };
        for (int q = 0; q < n; ++q) {
            if (v.px[index(q)] == 0) {
                continue;
            }
            const double d = v.depth[index(q)], gx = slope(q - 1, q + 1);
            const double gy = slope(q - v.w, q + v.w);
            for (unsigned i = 0; i < 4; ++i) { // four spots for every pixel leave no gaps
                const double ex = (i & 1U) != 0 ? 0.25 : -0.25, ey = (i & 2U) != 0 ? 0.25 : -0.25;
                const double r = (q % v.w + 0.5 + ex - v.ax - ox) * unit;
                const double o = (q / v.w + 0.5 + ey - v.ay) * unit, e = d + gx * ex + gy * ey;
                const double near = kFlat * o + kUp * e, z = kFlat * e - kUp * o;
                const double n2 = near * c + r * s;
                const double a = room.side + ox + (r * c - near * s) / unit;
                const double b = room.up + (n2 * kFlat - z * kUp) / unit;
                const int x = down(a), y = down(b);
                if (x < 0 || y < 0 || x >= w || y >= h) {
                    continue;
                }
                const int p = y * w + x + v.rig[index(q)] * m;
                const auto l = static_cast<float>(n2 * kUp + z * kFlat);
                dots.push_back(
                    {p, q, l, static_cast<float>(std::hypot(a - x - 0.5, b - y - 0.5))});
                out.front[index(p)] = std::max(out.front[index(p)], l);
            }
        }
        std::vector<float> best(index(2 * m), 9.0F);
        for (const Dot& e : dots) {
            const std::size_t p = index(e.p);
            if (e.deep < out.front[p] - 3) {
                continue;
            }
            ++out.n[p];
            if (v.cloth[index(e.q)] != 0) {
                out.cloth[p - index(m)] = 1;
            }
            if (e.off < best[p]) { // the nearest spot, not the mean: as crisp as the picture itself
                best[p] = e.off;
                const std::uint32_t k = v.px[index(e.q)];
                out.rgb[p] = {static_cast<float>(k & 255U), static_cast<float>(k >> 8U & 255U),
                              static_cast<float>(k >> 16U & 255U)};
            }
        }
        for (int y = 2; y < h - 2; ++y) { // a sail that moves off another one opens no slit
            for (int x = 2; x < w - 2; ++x) {
                const int p = y * w + x;
                if (out.n[index(p + m)] != 0) {
                    continue;
                }
                for (const int e : {1, w, w + 1, w - 1}) {
                    const auto sail = [&](int step) {
                        return out.cloth[index(p + step)] == 1       ? p + step
                               : out.cloth[index(p + 2 * step)] == 1 ? p + 2 * step
                                                                     : 0;
                    };
                    const int l = sail(-e), k = l != 0 ? sail(e) : 0;
                    if (k == 0) {
                        continue;
                    }
                    const std::size_t o =
                        index(out.front[index(l + m)] < out.front[index(k + m)] ? l + m : k + m);
                    out.rgb[index(p + m)] = out.rgb[o];
                    out.n[index(p + m)] = out.n[o];
                    out.front[index(p + m)] = out.front[o];
                    out.cloth[index(p)] = 2;
                    break;
                }
            }
        }
    }
    struct Mix {
        float r = 0, g = 0, b = 0, n = 0;
    };
    std::vector<Mix> mix(index(m));
    std::vector<float> z(index(m), -1e9F), edge(index(m), 1.0F);
    for (std::size_t p = 0; p < mix.size(); ++p) {
        // The hull: what either picture knows of it, the nearer surface first.
        for (std::size_t i = 0; i < 2; ++i) {
            const Layers& e = pair[i];
            if (e.n[p] == 0) {
                continue;
            }
            const float k =
                (share[i] + 0.002F) * (pair[1 - i].front[p] > e.front[p] + 8 ? 0.03F : 1.0F);
            mix[p].r += k * e.rgb[p][0];
            mix[p].g += k * e.rgb[p][1];
            mix[p].b += k * e.rgb[p][2];
            mix[p].n += k;
            z[p] = std::max(z[p], e.front[p]);
        }
    }
    const auto inside = [&](const auto& each) {
        for (int y = 1; y < h - 1; ++y) {
            for (int x = 1; x < w - 1; ++x) {
                each(y * w + x);
            }
        }
    };
    inside([&](int p) { // an outline that only one picture has comes and goes with that picture
        const std::size_t i = pair[0].n[index(p)] != 0 ? 0 : 1;
        if (pair[i].n[index(p)] == 0 || pair[1 - i].n[index(p)] != 0 || known[i] == 1) {
            return;
        }
        const auto k = std::ranges::count_if(
            around, [&](int o) { return pair[1 - i].n[index(p + o)] != 0; });
        if (k < 5) {
            edge[index(p)] = known[i];
        }
    });
    for (Mix& e : mix) {
        if (e.n > 0) {
            e = {e.r / e.n, e.g / e.n, e.b / e.n, 1};
        }
    }
    for (int round = 0; round < 3; ++round) {
        std::vector<std::pair<int, std::array<float, 4>>> add;
        inside([&](int p) {
            if (mix[index(p)].n != 0) {
                return;
            }
            float k = 0, r = 0, g = 0, b = 0, d = 0;
            for (const int o : around) {
                if (const Mix& e = mix[index(p + o)]; e.n != 0) {
                    ++k;
                    r += e.r;
                    g += e.g;
                    b += e.b;
                    d += z[index(p + o)];
                }
            }
            if (k > 4) {
                add.push_back({p, {r / k, g / k, b / k, d / k}});
            }
        });
        for (const auto& [p, e] : add) {
            mix[index(p)] = {e[0], e[1], e[2], 1};
            z[index(p)] = e[3];
        }
    }
    auto image = std::make_shared<render::Rgba>();
    image->width = static_cast<std::uint16_t>(w);
    image->height = static_cast<std::uint16_t>(h);
    image->pixels.resize(4 * index(m));
    for (std::size_t p = 0; p < mix.size(); ++p) {
        Mix all; // times its opacity `n`
        float deep = -1e9F;
        if (mix[p].n != 0) {
            const float k = edge[p];
            all = {mix[p].r * k, mix[p].g * k, mix[p].b * k, k};
            deep = k > 0.5F ? z[p] : deep;
        }
        Mix rig;
        const std::size_t q = p + index(m);
        for (std::size_t i = 0; i < 2; ++i) {
            const Layers& e = pair[i];
            if (e.n[q] == 0 || e.front[q] <= deep - 1) {
                continue;
            }
            const float s = e.cloth[p] != 0
                                ? std::max(share[i], pair[1 - i].cloth[p] != 0 ? 0 : known[i])
                                : share[i] * std::min(1.0F, e.n[q] / 2.2F);
            rig.r += s * e.rgb[q][0];
            rig.g += s * e.rgb[q][1];
            rig.b += s * e.rgb[q][2];
            rig.n += s;
        }
        if (rig.n > 1) {
            rig = {rig.r / rig.n, rig.g / rig.n, rig.b / rig.n, 1};
        }
        all = {all.r * (1 - rig.n) + rig.r, all.g * (1 - rig.n) + rig.g,
               all.b * (1 - rig.n) + rig.b, all.n * (1 - rig.n) + rig.n};
        if (all.n < 1.0F / 255) {
            continue;
        }
        const auto level = [](float v) {
            return static_cast<std::uint8_t>(std::clamp(v + 0.5F, 0.0F, 255.0F));
        };
        image->pixels[4 * p] = level(all.r / all.n);
        image->pixels[4 * p + 1] = level(all.g / all.n);
        image->pixels[4 * p + 2] = level(all.b / all.n);
        image->pixels[4 * p + 3] = level(all.n * 255);
    }
    return {std::move(image), room.side, room.up};
}

// ---- bodies

void Body3::rotate(double dt) {
    turn = square(turn_by(w * dt) * turn);
}

void Loose::step(double dt, Water& sea) {
    age += dt;
    const double under = std::clamp(0.5 - (x.z - level) / 5, 0.0, 1.0);
    v.z -= kGravity * dt;
    v = v * std::exp(-0.25 * dt);
    if (under > 0) {
        if (wet == 0) {
            wet = age;
            const double size = std::max({far.x, far.y, far.z});
            sea.splash({x.x, x.y, level},
                       std::min(1.0, size / 26) * std::clamp(-v.z / 200, 0.15, 1.0));
        }
        const double lift = 2 * (1 - 0.52 * smooth(soak, soak + 3, age - wet));
        v.z += kGravity * lift * under * dt;
        v = v * std::exp(-under * dt * 4.5);
        w = w * std::exp(-under * dt * 5);
        // It lies down flat: its thinnest side turns up.
        const std::size_t thin = far.x <= far.y && far.x <= far.z ? 0 : far.y <= far.z ? 1 : 2;
        const V3 up = column(turn, thin);
        w = w + cross(up * sign(up.z), {0, 0, 1}) * (22 * under * dt);
    }
    x = x + v * dt;
    rotate(dt);
}

void Half::begin() {
    // 1 / inertia of a block.
    give_ = {3 / (far.y * far.y + far.z * far.z), 3 / (far.z * far.z + far.x * far.x),
             3 / (far.x * far.x + far.y * far.y)};
    double t = 0;
    for (const Sample& s : samples) {
        t += std::clamp(0.5 - (x.z - level + (turn * s.r).z) / 12, 0.0, 1.0);
    }
    t = std::max(t, 1.0);
    lift_ = kGravity / t;
    // Full of water it is a little heavier than the sea.
    drink_ = 1 - 0.72 * t / static_cast<double>(samples.size());
}

void Half::step(double dt, Water& sea) {
    age += dt;
    V3 force{0, 0, -kGravity}, torque;
    const auto count = static_cast<double>(samples.size());
    double deep = 0;
    for (const Sample& s : samples) {
        const V3 r = turn * s.r;
        const double in = std::clamp(0.5 - (x.z - level + r.z) / 12, 0.0, 1.0);
        if (in == 0) {
            continue;
        }
        deep += in;
        const double flood =
            drink_ * smooth((0.3 + 10 * s.far) * slow, (4 + 11 * s.far) * slow, age);
        const V3 f = (v + cross(w, r)) * (-7 * in / count) + V3{0, 0, lift_ * in * (1 - flood)};
        force = force + f;
        torque = torque + cross(r, f);
    }
    // Ballast keeps it upright; a list builds up as the water shifts to one side.
    const double over = std::atan2(turn[7], turn[8]), spin = dot(column(turn, 0), w);
    V3 a = transpose(turn) * torque;
    a.x = a.x * give_.x - 6 * (over - list * smooth(1, 9, age)) - 1.6 * spin;
    a.y = a.y * give_.y - 1.4 * (fore ? 1 : -1) * smooth(2, 6, age) * (1 - smooth(11, 15, age));
    a.z *= give_.z;
    if (v.z < -28 && deep > 0.3 * count && !slammed) {
        slammed = true;
        sea.splash({x.x, x.y, level}, 1.3);
    }
    v = v + force * dt;
    w = (w + turn * a * dt) * std::exp(-0.35 * dt);
    x = x + v * dt;
    rotate(dt);
}

void Falling::step(double dt, Water& sea) {
    age += dt;
    const V3 foot = half->where(o), axis = column(turn, 2), want = column(half->turn, 2);
    const bool holds = age < snaps;
    const double top = foot.z - level + axis.z * tall * 0.7;
    const double floats = std::clamp(-top / 14, 0.0, 1.0);
    w = w + (cross(axis, want) * (holds ? 60 : 1.2) +
             cross(axis, {0, 0, -1}) * (1.5 * kGravity / tall * 0.55 * (1 - floats)) +
             cross(axis, {0, 0, 1}) * (floats * 5 * (1 - half->age / 30)) -
             (w - half->w) * (holds ? 9 : 0.5 + 5 * floats)) *
                dt;
    if (floats > 0 && !hit) {
        hit = true;
        const V3 at = foot + axis * (tall * 0.7);
        sea.splash({at.x, at.y, level}, 0.9);
    }
    rotate(dt);
    x = foot;
}

// ---- the end of a ship

namespace {

constexpr double kGap = 15; ///< px0 of hull on each side of the break that is blown to pieces

/// Names of what a ship breaks into; from kChunk on the shards of the middle.
enum : std::size_t { kAft, kFore, kTop, kStump, kMast0, kChunk = kMast0 + 3, kNames = kChunk + 34 };

} // namespace

struct Breaking {
    Hull& hull;
    const ShipModel& model;
    Dice dice;
    double cut;
    struct Pole : ShipModel::Mast {
        bool fore, main;
    };
    std::vector<Pole> masts;
    double crack = 0;
    struct Seed {
        V3 c;
        std::size_t name;
    };
    std::vector<Seed> seeds;
    std::array<Pieces, kNames> parts;

    Breaking(Hull& h, double at, std::uint32_t seed)
        : hull(h), model(h.model()), dice(seed * 7 + 3), cut(at) {
        for (const ShipModel::Mast& m : model.masts) {
            masts.push_back({m, m.x > cut, false});
        }
        if (const auto main = std::ranges::min_element(
                masts, {}, [&](const Pole& m) { return std::abs(m.x - cut); });
            main != masts.end()) {
            main->main = true;
            crack = main->foot + (main->top - main->foot) * (0.4 + 0.15 * dice());
        }
        for (std::size_t name = kChunk; name < kNames; ++name) {
            const ShipModel::Slice& s = model.slice(cut + (dice() - 0.5) * 3 * kGap);
            const double y = s.a + (s.b - s.a) * dice(), z = s.lo + (s.hi - s.lo + 6) * dice();
            seeds.push_back({{s.x, y, z}, name});
        }
    }

    /// Where the planks tear: long and short ends side by side.
    [[nodiscard]] static double jag(double y, double z, int side) {
        const double a = hash01(down(z / 2.6), side, 11), b = hash01(down(y / 3), side, 23);
        return kGap * (0.25 + 0.75 * a) + (a > 0.82 ? 16 : 0) + 7 * b +
               5 * std::sin(z / 9 + 2 * side);
    }

    [[nodiscard]] std::size_t name(V3 p) const {
        const bool pole = std::ranges::any_of(masts, [&](const Pole& m) { // breaks off at the deck
            return std::abs(p.x - m.x) < 7 && std::abs(p.y) < 7 && p.z > m.foot + 4;
        });
        if (masts.empty() || (!pole && model.in_hull(p))) {
            const double d = p.x - cut;
            if (d > jag(p.y, p.z, 1)) {
                return kFore;
            }
            if (d < -jag(p.y, p.z, 0)) {
                return kAft;
            }
            return std::ranges::min_element(seeds, {}, [&](const Seed& s) {
                       const V3 q = p - s.c;
                       return q.x * q.x / 3.61 + q.y * q.y + q.z * q.z;
                   })->name;
        }
        const auto m = std::ranges::min_element(
            masts, {}, [&](const Pole& o) { return std::abs(o.x - p.x); });
        if (m->main) {
            return p.z > crack + 4 * hash01(down(p.x / 2), down(p.y / 2)) ? kTop : kStump;
        }
        return kMast0 + static_cast<std::size_t>(m - masts.begin());
    }

    /// All spots of the ship go to the part they belong to.
    void share_out(std::size_t me, std::size_t act) {
        const ShipModel::Spots& s = model.spots(act, 0);
        const PictureAxes a = picture_axes(static_cast<double>(me));
        const Hull::View& v = hull.view(me, 0, act);
        const Hull::Skin& skin = hull.skin(act, 0);
        for (std::size_t n = 0; n < 8; ++n) {
            const std::size_t pic = (me + 2 * n) & 15U;
            if (n == 1) { // what is seen through the holes
                for (const std::uint32_t q : v.filled) {
                    const double r = static_cast<int>(q) % v.w + 0.5 - v.ax - s.ox;
                    const double t = static_cast<int>(q) / v.w + 0.5 - v.ay, d = v.depth[q];
                    const double near = kFlat * t + kUp * d;
                    const V3 p{r * a.rx + near * a.nx, r * a.ry + near * a.ny,
                               kFlat * d - kUp * t};
                    Pieces& to = parts[name(p)];
                    to.put(p, {kUp * a.nx, kUp * a.ny, kFlat}, lamp(0, kUp, kFlat), v.px[q]);
                    to.own = to.size();
                }
            }
            for (std::size_t j = s.from[pic]; j < s.from[pic + 1]; ++j) {
                if (skin.gone[j] != 0) {
                    continue;
                }
                const V3 p = s.where(j);
                if (n > 0) {
                    // Nothing may stick out of the picture on the screen, or the ship would jump
                    // when it breaks.
                    const double near = p.x * a.nx + p.y * a.ny;
                    const int x = down(p.x * a.rx + p.y * a.ry + v.ax + s.ox);
                    const int y = down(near * kFlat - p.z * kUp + v.ay);
                    if (x < 0 || y < 0 || x >= v.w || y >= v.h ||
                        !(near * kUp + p.z * kFlat < s.depth[me][index(y * v.w + x)] + 1.5)) {
                        continue;
                    }
                }
                const std::size_t to = name(p);
                if (n > 0 && to != kFore && to != kAft && n != 4) {
                    continue; // shards and rigging are one layer thick
                }
                put(parts[to], s, j, skin.rgb[j]);
                if (n == 0) {
                    parts[to].own = parts[to].size();
                }
            }
        }
    }

    void dab(Pieces& to, V3 p, V3 n, const std::array<double, 3>& c, double f) const {
        to.put(p, n, lamp(0, kUp, kFlat), pack_rgb(c[0] * f, c[1] * f, c[2] * f));
    }

    /// What no picture shows: the broken ends with their decks and ribs, and the ship's bottom.
    void close() {
        for (const int side : {0, 1}) {
            Pieces& to = parts[side == 1 ? kFore : kAft];
            const double s = side == 1 ? 1 : -1;
            const ShipModel::Slice& at = model.slice(cut + s * kGap);
            for (double y = at.a - 6; y <= at.b + 6; ++y) {
                for (double z = at.lo - 14; z <= at.hi + 8; ++z) {
                    const double x = cut + s * jag(y, z, side);
                    const auto inside = [&](double dy, double dz) {
                        const double q = (y + dy - (at.a + at.b) / 2) / ((at.b - at.a) / 2);
                        return model.solid({x + s * 2, y + dy, z + dz}) ||
                               (z + dz < at.lo + 2 && std::hypot(q, (z + dz - at.lo) / 14) < 1);
                    };
                    if (!inside(0, 0)) {
                        continue;
                    }
                    const bool shell =
                        !inside(4, 0) || !inside(-4, 0) || !inside(0, 4) || !inside(0, -4);
                    const bool deck = std::fmod(z - at.lo + 100, 15) < 2.2;
                    const bool rib = std::fmod(y + 200, 13) < 1.8 && hash01(down(y / 13), side) > 0.35;
                    const double grain = 0.75 + 0.5 * hash01(down(y), down(z), side);
                    const double back = shell || deck ? 2 * hash01(down(y / 2), down(z / 2))
                                        : rib         ? 5
                                                      : 11 + 8 * hash01(down(y / 6), down(z / 5));
                    const V3 p{x + s * back, y, z}, n{-s * 0.9, 0, 0.44};
                    if (shell || deck) {
                        dab(to, p, n, kFresh, grain * (z < at.lo ? 0.6 : 0.95));
                    } else if (rib) {
                        dab(to, p, n, kFresh, 0.5 * grain);
                    } else {
                        dab(to, p, n, kChar, 1.1 * grain);
                    }
                }
            }
        }
        for (const ShipModel::Slice& s : model.hull) {
            const double w = (s.b - s.a) / 2, deep = 15 * std::min(1.0, w / 18);
            const int steps = static_cast<int>(std::ceil(std::numbers::pi * std::max(w, deep)));
            if (std::abs(s.x - cut) < kGap * 0.8) {
                continue;
            }
            for (int dx = 0; dx < static_cast<int>(kCell); ++dx) {
                for (int i = 0; i <= steps; ++i) {
                    const double a = std::numbers::pi * i / steps;
                    const double g = 0.8 + 0.35 * hash01(i / 3, down((s.x + dx) / 17)) -
                                     (i % 4 == 0 ? 0.2 : 0);
                    dab(parts[s.x > cut ? kFore : kAft],
                        {s.x + dx, (s.a + s.b) / 2 + w * std::cos(a), s.lo + 2 - deep * std::sin(a)},
                        {0, std::cos(a), -std::sin(a)}, {82, 66, 44}, g);
                }
            }
        }
    }

    std::shared_ptr<Half> half(bool fore, const M3& turn, V3 place, double level) {
        const double s = fore ? 1 : -1, end = fore ? model.fore : model.aft;
        const double gap = std::min(kGap, std::max(0.0, std::abs(end - cut) * 0.45));
        const double near = cut + s * gap;
        const double span = std::max(1.0, std::abs(end - near));
        std::vector<ShipModel::Slice> mine;
        double mid = 0, all = 0, hi = 0;
        for (const ShipModel::Slice& q : model.hull) {
            if (fore ? q.x > near : q.x < near) {
                const double m = std::max(0.0, level + 6 - q.lo) * (q.b - q.a + 4);
                mid += m * q.x;
                all += m;
                hi = std::max(hi, q.hi);
                mine.push_back(q);
            }
        }
        mid = (all > 1e-6) ? (mid / all) : (0.5 * (near + end)); // it floats level at first
        auto h = std::make_shared<Half>();
        h->o = {mid, 0, level - 9};
        for (std::size_t k = 0; k < mine.size(); k += 4) {
            const ShipModel::Slice& q = mine[k];
            for (int y = -1; y <= 1; ++y) {
                for (double z = q.lo - 10; z < q.hi; z += 9) {
                    h->samples.push_back(
                        {{q.x - mid, (q.a + q.b) / 2 + y * (q.b - q.a) / 3, z - h->o.z},
                         std::clamp(std::abs(q.x - near) / span, 0.0, 1.0)});
                }
            }
        }
        // The blast lifts the broken ends; they come down hard and drink.
        const V3 f = turn * V3{s, 0, 0}, over = turn * V3{0, s, 0};
        h->x = turn * h->o + place;
        h->turn = turn;
        h->level = level;
        h->far = {std::abs(end - near) / 2, model.beam / 2, hi / 2 + 8};
        h->v = {f.x * 34, f.y * 34, 46};
        h->w = over * -0.3 + column(turn, 0) * ((dice() - 0.5) * 0.5);
        h->slow = 1 + 0.25 * dice();
        h->list = (dice() < 0.5 ? -1 : 1) * (0.2 + 0.35 * dice());
        h->fore = fore;
        h->near = near;
        h->end = end;
        h->begin();
        return h;
    }
};

Wreck wreck(Hull& hull, double cut, std::size_t pic, std::size_t act, const M3& turn, V3 place,
            double level, std::uint32_t seed) {
    Breaking b(hull, cut, seed);
    const ShipModel& model = hull.model();
    Dice& dice = b.dice;
    b.share_out(pic, act);
    b.close();
    Wreck out;
    out.cut = cut;
    const auto add = [&](std::size_t name, std::shared_ptr<Body3> body) {
        double reach = 0;
        for (const auto& p : b.parts[name].at) {
            reach = std::max(reach, length(V3{p[0], p[1], p[2]} - body->o));
        }
        const bool of_hull = name == kAft || name == kFore;
        out.parts.push_back({std::move(b.parts[name]), std::move(body), reach, of_hull});
    };
    for (const std::size_t name : {kAft, kFore}) {
        out.halves[name] = b.half(name == kFore, turn, place, level);
        add(name, out.halves[name]);
    }
    const auto fling = [&](std::size_t name, V3 v, double spin, double soak, bool hot = false) {
        if (b.parts[name].size() < 6) {
            return;
        }
        out.parts.push_back(
            come_off(std::move(b.parts[name]), turn, place, v, spin, level, dice));
        auto& body = static_cast<Loose&>(*out.parts.back().body);
        body.soak = soak;
        body.hot = hot;
    };
    for (std::size_t i = 0; i < b.masts.size(); ++i) {
        const Breaking::Pole& m = b.masts[i];
        const double s = dice() < 0.5 ? -1 : 1;
        if (m.main) {
            // The mast next to the break is blown out in two pieces, the others stay on their half
            // for a while.
            const V3 side = turn * V3{0.3 * (dice() - 0.5), s, 0};
            fling(kTop, {side.x * 70, side.y * 70, 235}, 2.2, 7);
            fling(kStump, {side.x * -45, side.y * -45, 165}, 4, 5);
            continue;
        }
        if (b.parts[kMast0 + i].size() == 0) {
            continue;
        }
        auto body = std::make_shared<Falling>();
        body->half = out.halves[m.fore ? 1 : 0];
        body->o = {m.x, 0, m.foot};
        body->turn = turn;
        body->level = level;
        body->w = cross({0, 0, 1}, turn * V3{0, s, 0}) * 0.35;
        body->tall = m.top - m.foot;
        body->snaps = 0.5 + 2.6 * dice();
        body->x = body->half->where(body->o);
        add(kMast0 + i, std::move(body));
    }
    for (const Breaking::Seed& s : b.seeds) {
        const double a = dice() - 0.5, up = 0.25 + dice(), power = 130 + 230 * dice();
        const V3 d = turn * unit({(s.c.x - cut) / 20 + a, s.c.y / 24, up});
        const double e = dice() - 0.5, f = dice() - 0.5, g = dice() - 0.5;
        const double soak = 3 + 8 * dice();
        fling(s.name, d * power + V3{e, f, g} * 40, 13, soak, dice() < 0.45);
    }
    const ShipModel::Spots& spots = model.spots(act, 0);
    const double hi = model.slice(cut).hi + 8;
    for (int i = 0; i < 400; ++i) {
        const auto j = static_cast<std::size_t>(dice() * static_cast<double>(spots.size()));
        if (const V3 p = spots.where(j); std::abs(p.x - cut) < 50 && p.z < hi) {
            out.wood.push_back(spots.rgb[j]);
        }
    }
    return out;
}

} // namespace anno::app::ragdoll
