// See hot_air.hpp.
#include <algorithm>
#include <cmath>
#include <numbers>

#include <anno/app/hot_air.hpp>

namespace anno::app::ragdoll {

namespace {

constexpr int kSpare = 48;    ///< cells of air around the gas, so that nothing stops at a border
constexpr int kWidest = 560;  ///< cells: the window never gets larger
constexpr float kFaint = 0.006F;

int down(double v) {
    return static_cast<int>(std::floor(v));
}
std::size_t at(int v) {
    return static_cast<std::size_t>(v);
}
float smooth01(float t) {
    t = std::clamp(t, 0.0F, 1.0F);
    return t * t * (3 - 2 * t);
}

/// A tile of swirls stirs the hot gas; it is what gives the flames their tongues.
constexpr int kTile = 128;
const std::vector<float>& eddies() {
    static const std::vector<float> tile = [] {
        struct Wave {
            double a, b, f, g;
        };
        std::array<Wave, 40> waves{};
        for (std::size_t i = 0; i < waves.size(); ++i) {
            const auto r = [i](int q) {
                const double v = std::sin(static_cast<double>(i) * 127.1 + q * 311.7) * 43758.5453;
                return v - std::floor(v);
            };
            const double a = std::round(r(1) * 22 - 11), b = std::round(r(2) * 22 - 11);
            waves[i] = {a, b, r(3) * 6.28, 1 / (1.5 + std::hypot(a, b))};
        }
        std::vector<float> out;
        out.reserve(at(kTile * kTile));
        for (int y = 0; y < kTile; ++y) {
            for (int x = 0; x < kTile; ++x) {
                double v = 0;
                for (const auto& [a, b, f, g] : waves) {
                    v += g * std::sin((a * x + b * y) / kTile * 2 * std::numbers::pi + f);
                }
                out.push_back(static_cast<float>(v));
            }
        }
        return out;
    }();
    return tile;
}
/// Cells of the tile repeat.
constexpr int wrap(int v) {
    return v & (kTile - 1);
}

} // namespace

// ---- the canvas

Canvas::Canvas(double scale, double x, double y, int left, int top, int wide, int high)
    : unit(scale), ox(x), oy(y), x0(left), y0(top), w(wide), h(high), px(at(wide * high)),
      z(at(wide * high), kNothing), under(at(wide * high)) {}

std::array<float, 3> Canvas::seen(std::size_t q) const {
    const std::uint32_t c = under[q] != 0 ? under[q] : 0xff625840U; // the sea, more or less
    const Pixel& p = px[q];
    const float k = 1 - p.a;
    return {p.r + k * static_cast<float>(c & 255U), p.g + k * static_cast<float>(c >> 8U & 255U),
            p.b + k * static_cast<float>(c >> 16U & 255U)};
}

Picture Canvas::picture() const {
    auto image = std::make_shared<render::Rgba>();
    image->width = static_cast<std::uint16_t>(w);
    image->height = static_cast<std::uint16_t>(h);
    image->pixels.resize(4 * px.size());
    bool any = false;
    for (std::size_t q = 0; q < px.size(); ++q) {
        const auto& [r, g, b, a] = px[q];
        // Light that is added needs some opacity to be seen.
        const float o = std::min(1.0F, std::max(a, std::max({r, g, b}) / 255));
        const auto level = [](float v) {
            return static_cast<std::uint8_t>(std::clamp(v + 0.5F, 0.0F, 255.0F));
        };
        if (level(255 * o) == 0) {
            continue;
        }
        any = true;
        image->pixels[4 * q] = level(r / o);
        image->pixels[4 * q + 1] = level(g / o);
        image->pixels[4 * q + 2] = level(b / o);
        image->pixels[4 * q + 3] = level(255 * o);
    }
    return any ? Picture{std::move(image), -x0, -y0} : Picture{};
}

// ---- the gas

bool Air::hold(int x0, int y0, int x1, int y1) {
    constexpr int kEdge = 4;
    if (nx_ > 0 && x0 >= x0_ + kEdge && y0 >= y0_ + kEdge && x1 < x0_ + nx_ - kEdge &&
        y1 < y0_ + ny_ - kEdge) {
        return true;
    }
    if (box_) {
        x0 = std::min(x0, (*box_)[0]);
        y0 = std::min(y0, (*box_)[1]);
        x1 = std::max(x1, (*box_)[2]);
        y1 = std::max(y1, (*box_)[3]);
    }
    x0 -= kSpare;
    y0 -= kSpare;
    const int nx = x1 + kSpare + 1 - x0, ny = y1 + kSpare + 1 - y0;
    if (nx > kWidest || ny > kWidest) {
        return false;
    }
    for (Field* f : {&u_, &v_, &p_, &swell_, &heat_, &soot_, &haze_}) {
        Field to(at(nx * ny));
        const int left = std::max(x0, x0_), right = std::min(x0 + nx, x0_ + nx_);
        for (int y = std::max(y0, y0_); y < std::min(y0 + ny, y0_ + ny_) && left < right; ++y) {
            std::copy_n(f->begin() + (y - y0_) * nx_ + left - x0_, right - left,
                        to.begin() + (y - y0) * nx + left - x0);
        }
        *f = std::move(to);
    }
    for (Field* f : {&a_, &b_, &c_, &curl_}) {
        f->assign(at(nx * ny), 0.0F);
    }
    x0_ = x0;
    y0_ = y0;
    nx_ = nx;
    ny_ = ny;
    return true;
}

void Air::clear() {
    box_.reset();
    nx_ = ny_ = 0;
    for (Field* f : {&u_, &v_, &p_, &swell_, &heat_, &soot_, &haze_, &a_, &b_, &c_, &curl_}) {
        *f = {};
    }
}

std::optional<Air::Box> Air::box() const {
    if (!box_) {
        return std::nullopt;
    }
    const auto& [x0, y0, x1, y1] = *box_;
    return Box{x0 * kCell, y0 * kCell, (x1 + 1) * kCell, (y1 + 1) * kCell};
}

void Air::puff(double x, double y, double r, const Gas& gas) {
    const double cx = x / kCell - 0.5, cy = y / kCell - 0.5, wide = std::max(r / kCell, 0.8);
    const int x0 = down(cx - wide), y0 = down(cy - wide);
    const int x1 = down(cx + wide) + 1, y1 = down(cy + wide) + 1;
    if (!hold(x0, y0, x1, y1)) {
        return;
    }
    const std::vector<float>& eddy = eddies();
    const double k = 9 / std::max(wide, 4.0);
    const int o = down(time_ * 53);
    const auto raise = [](float& v, double to) { v = std::max(v, static_cast<float>(to)); };
    for (int j = y0; j <= y1; ++j) {
        for (int i = x0; i <= x1; ++i) {
            const double n = eddy[at(wrap(down(j * k) + o) * kTile + wrap(down(i * k) + 2 * o))];
            const double d = std::hypot(i - cx, j - cy) / wide + gas.rough * 0.45 * n;
            if (d >= 1) {
                continue;
            }
            const double f =
                std::min(1.0, 2.2 * (1 - d)) * (1 + gas.rough * 0.3 * (n - 0.4));
            const std::size_t q = at((j - y0_) * nx_ + i - x0_);
            raise(heat_[q], gas.heat * f);
            raise(soot_[q], gas.soot * f);
            raise(haze_[q], gas.haze * f);
            if (gas.vx != 0 || gas.vy != 0) {
                const auto push = static_cast<float>(std::clamp(f * 0.6, 0.0, 1.0));
                u_[q] += (static_cast<float>(gas.vx / kCell) - u_[q]) * push;
                v_[q] += (static_cast<float>(gas.vy / kCell) - v_[q]) * push;
            }
            raise(swell_[q], gas.swell * f);
        }
    }
    if (!box_) {
        box_ = {x0, y0, x1, y1};
    } else {
        auto& b = *box_;
        b = {std::min(b[0], x0), std::min(b[1], y0), std::max(b[2], x1), std::max(b[3], y1)};
    }
}

void Air::step(double seconds, const std::optional<Shore>& shore) {
    time_ += seconds;
    if (!box_) {
        return;
    }
    constexpr int kReach = 14; // so far around the gas the air moves with it
    hold((*box_)[0] - kReach, (*box_)[1] - kReach, (*box_)[2] + kReach, (*box_)[3] + kReach);
    const int nx = nx_, ny = ny_;
    const int x0 = std::max(2, (*box_)[0] - kReach - x0_);
    const int y0 = std::max(2, (*box_)[1] - kReach - y0_);
    const int x1 = std::min(nx - 3, (*box_)[2] + kReach - x0_);
    const int y1 = std::min(ny - 3, (*box_)[3] + kReach - y0_);
    if (x0 > x1 || y0 > y1) {
        clear();
        return;
    }
    const std::vector<float>& eddy = eddies();
    const auto dt = static_cast<float>(seconds);
    constexpr auto k = static_cast<float>(1 / kCell);
    constexpr float wind = 13 * k;
    const int drift = down(time_ * 9);
    float* const u = u_.data();
    float* const v = v_.data();
    float* const p = p_.data();
    const auto each = [&](const auto& cell) {
        for (int j = y0; j <= y1; ++j) {
            for (int i = x0, q = j * nx + x0; i <= x1; ++i, ++q) {
                cell(i, j, q);
            }
        }
    };
    // Hot gas rises, swirls stay alive, the hottest is stirred.
    each([&, curl = curl_.data()](int, int, int q) {
        curl[q] = (v[q + 1] - v[q - 1] - u[q + nx] + u[q - nx]) / 2;
    });
    each([&, curl = curl_.data(), heat = heat_.data(), soot = soot_.data(),
          haze = haze_.data()](int i, int j, int q) {
        const float h = heat[q], m = std::min(1.0F, h + soot[q] + haze[q]);
        if (m < 0.004F) {
            u[q] *= 1 - 2 * dt;
            v[q] *= 1 - 2 * dt;
            return;
        }
        const float gx = (std::abs(curl[q + 1]) - std::abs(curl[q - 1])) / 2;
        const float gy = (std::abs(curl[q + nx]) - std::abs(curl[q - nx])) / 2;
        const float l = std::sqrt(gx * gx + gy * gy) + 1e-3F, w = curl[q] * 3.2F * m;
        const int ey = wrap((j + y0_) * 3 + drift * 5), ex = wrap((i + x0_) * 3 + drift * 2);
        const float stir = (210 * std::min(h, 1.2F) + 85 * m) * k;
        const float dx =
            eddy[at(ey * kTile + wrap(ex + 1))] - eddy[at(ey * kTile + wrap(ex - 1))];
        const float dy =
            eddy[at(wrap(ey + 1) * kTile + ex)] - eddy[at(wrap(ey - 1) * kTile + ex)];
        u[q] += dt * (gy / l * w + dy * stir + (wind - u[q]) * 0.5F * m);
        v[q] += dt * (-gx / l * w - dx * stir -
                      (430 * std::min(h, 1.3F) + 26 * (soot[q] + haze[q])) * k - v[q] * 0.35F);
    });
    if (shore) {
        const double level = shore->y / kCell - y0_;
        const double left = (shore->x - shore->reach) / kCell - x0_;
        const double right = (shore->x + shore->reach) / kCell - x0_;
        for (int j = std::max(y0, down(level)); j <= y1; ++j) {
            const auto floor = static_cast<float>(std::clamp(1 - 0.12 * (j - level), 0.0, 1.0));
            for (int i = std::max(x0, down(left)); i <= x1 && i <= right; ++i) {
                if (float& w = v[j * nx + i]; w > 0) {
                    w *= floor;
                }
            }
        }
    }
    // No gas is lost: pressure, warm from the last step.
    float* const c = c_.data();
    each([&, swell = swell_.data()](int, int, int q) {
        c[q] = (u[q + 1] - u[q - 1] + v[q + nx] - v[q - nx]) / 2 - swell[q];
    });
    for (int round = 0; round < 16; ++round) {
        for (int red = 0; red < 2; ++red) {
            for (int j = y0; j <= y1; ++j) {
                for (int i = x0 + ((x0 + j + red) & 1), q = j * nx + i; i <= x1; i += 2, q += 2) {
                    p[q] += 1.72F * ((p[q - 1] + p[q + 1] + p[q - nx] + p[q + nx] - c[q]) / 4 -
                                     p[q]);
                }
            }
        }
    }
    each([&, swell = swell_.data()](int, int, int q) {
        u[q] -= (p[q + 1] - p[q - 1]) / 2;
        v[q] -= (p[q + nx] - p[q - nx]) / 2;
        swell[q] = 0;
    });
    // Everything moves along.
    const auto back = [&](Field& to, const Field& from) {
        for (int j = y0; j <= y1; ++j) {
            std::copy_n(from.begin() + j * nx + x0, x1 - x0 + 1, to.begin() + j * nx + x0);
        }
    };
    const auto move = [&](const Field& field, Field& out, bool sharp) {
        const float* const f = field.data();
        each([&, to = out.data()](int i, int j, int q) {
            const float x = std::clamp(static_cast<float>(i) - dt * u[q], 1.0F,
                                       static_cast<float>(nx - 3));
            const float y = std::clamp(static_cast<float>(j) - dt * v[q], 1.0F,
                                       static_cast<float>(ny - 3));
            const int left = static_cast<int>(x), top = static_cast<int>(y);
            const float s = x - static_cast<float>(left), t = y - static_cast<float>(top);
            const float* const o = f + top * nx + left;
            const float a = o[0], b = o[1], d = o[nx], e = o[nx + 1];
            if (!sharp) {
                to[q] = (a + (b - a) * s) * (1 - t) + (d + (e - d) * s) * t;
                return;
            }
            if (a == 0 && b == 0 && d == 0 && e == 0) {
                to[q] = 0;
                return;
            }
            // Cubic along both axes, kept between the neighbours.
            const auto cubic = [](float l, float m, float n, float r, float w) {
                return m + 0.5F * w *
                               (n - l + w * (2 * l - 5 * m + 4 * n - r + w * (3 * (m - n) + r - l)));
            };
            const auto row = [&](const float* r) { return cubic(r[-1], r[0], r[1], r[2], s); };
            to[q] = std::clamp(cubic(row(o - nx), row(o), row(o + nx), row(o + 2 * nx), t),
                               std::min({a, b, d, e}), std::max({a, b, d, e}));
        });
    };
    move(v_, b_, false);
    move(u_, a_, false);
    back(v_, b_);
    back(u_, a_);
    for (Field* f : {&heat_, &soot_, &haze_}) {
        move(*f, a_, true);
        back(*f, a_);
    }
    // Fire cools fast while it is bright, and what cools turns to soot. Smoke thins out.
    int bx = nx, by = ny, ex = -1, ey = -1;
    each([&, heat = heat_.data(), soot = soot_.data(), haze = haze_.data()](int i, int j, int q) {
        const float h = heat[q];
        const float n = eddy[at(wrap((j + y0_) * 5 + drift) * kTile + wrap((i + x0_) * 5))];
        const float cool = std::min(h, dt * (0.75F + 0.95F * h + 0.4F * h * h) *
                                           std::clamp(1 + 0.55F * n, 0.3F, 2.2F));
        heat[q] = h - cool;
        soot[q] = std::max(0.0F, soot[q] * (1 - 0.55F * dt) +
                                     (h > 0.1F && h < 0.62F ? cool * 0.75F : 0) - 0.03F * dt);
        haze[q] = std::max(0.0F, haze[q] * (1 - 1.1F * dt) - 0.03F * dt);
        if (heat[q] + soot[q] + haze[q] > kFaint) {
            bx = std::min(bx, i);
            ex = std::max(ex, i);
            by = std::min(by, j);
            ey = std::max(ey, j);
        }
    });
    if (ex < 0) {
        clear();
        return;
    }
    box_ = {bx + x0_, by + y0_, ex + x0_, ey + y0_};
}

void Air::paint(Canvas& canvas, double near, double most, double soft) const {
    if (!box_) {
        return;
    }
    const int nx = nx_;
    const int x0 = std::max(2, (*box_)[0] - 6 - x0_), y0 = std::max(2, (*box_)[1] - 6 - y0_);
    const int x1 = std::min(nx - 3, (*box_)[2] + 6 - x0_);
    const int y1 = std::min(ny_ - 3, (*box_)[3] + 6 - y0_);
    // Light falls on the smoke from the upper right, as on everything in the game, and from the
    // fire inside it.
    Field dense(heat_.size()), fire(heat_.size());
    for (int j = y0; j <= y1; ++j) {
        for (std::size_t q = at(j * nx + x0); q <= at(j * nx + x1); ++q) {
            dense[q] = soot_[q] + haze_[q];
            fire[q] = std::max(0.0F, heat_[q] - 0.2F);
        }
    }
    const auto blur = [&](Field& field, int rounds, float rate) {
        float* const f = field.data();
        for (int n = 0; n < rounds; ++n) {
            for (int j = y0; j <= y1; ++j) {
                for (int q = j * nx + x0 + 1; q <= j * nx + x1; ++q) {
                    f[q] += (f[q - 1] - f[q]) * rate;
                }
                for (int q = j * nx + x1 - 1; q >= j * nx + x0; --q) {
                    f[q] += (f[q + 1] - f[q]) * rate;
                }
            }
            for (int j = y0 + 1; j <= y1; ++j) {
                for (int q = j * nx + x0; q <= j * nx + x1; ++q) {
                    f[q] += (f[q - nx] - f[q]) * rate;
                }
            }
            for (int j = y1 - 1; j >= y0; --j) {
                for (int q = j * nx + x0; q <= j * nx + x1; ++q) {
                    f[q] += (f[q + nx] - f[q]) * rate;
                }
            }
        }
    };
    blur(dense, 1, 0.55F);
    blur(fire, 2, 0.82F);
    const auto cells = [](double place, int first) { return place / kCell - 0.5 - first; };
    const auto from = [](double pixel) { return std::max(0, down(pixel)); };
    const int left = from(canvas.column((x0 + x0_) * kCell));
    const int top = from(canvas.row((y0 + y0_) * kCell));
    for (int y = top; y < canvas.h; ++y) {
        const double cy = cells(canvas.top(y), y0_);
        if (cy < y0) {
            continue;
        }
        if (cy >= y1) {
            break;
        }
        const int j = static_cast<int>(cy);
        const auto t = static_cast<float>(cy - j);
        for (int x = left; x < canvas.w; ++x) {
            const double cx = cells(canvas.left(x), x0_);
            if (cx < x0) {
                continue;
            }
            if (cx >= x1) {
                break;
            }
            const int i = static_cast<int>(cx), o = j * nx + i;
            const auto s = static_cast<float>(cx - i);
            const auto mix = [&](const Field& field, int e) {
                const float* const f = field.data() + e;
                return (f[0] + (f[1] - f[0]) * s) * (1 - t) +
                       (f[nx] + (f[nx + 1] - f[nx]) * s) * t;
            };
            const float dark = mix(soot_, o), light = mix(haze_, o), h = mix(heat_, o);
            if (dark + light + h < 0.008F) {
                continue;
            }
            const std::size_t q = at(y * canvas.w + x);
            float front = 1;
            if (const float z = canvas.z[q]; z > -1e8F) {
                const double off = kFlat * canvas.top(y) + kUp * static_cast<double>(z) - near;
                front = 1 - static_cast<float>(most) *
                                smooth01(static_cast<float>((off + 6) / (soft + 6)));
            }
            if (front <= 0) {
                continue;
            }
            // The hottest gas hides what is in it; elsewhere the wreck shows through where it is
            // nearer.
            const float see = front + (1 - front) * std::clamp(1.5F * h - 0.35F, 0.0F, 1.0F);
            const float smoke = (1 - std::exp(-1.5F * dark - 1.7F * light)) * see;
            const float ahead = mix(dense, std::max(0, o + 2 - 3 * nx));
            const float side = std::clamp(0.7F + 2.4F * (mix(dense, o) - ahead), 0.3F, 1.35F);
            const float glow = mix(fire, o), pale = light / (dark + light + 1e-4F);
            canvas.lay(q, (84 + 118 * pale) * side + 250 * glow,
                       (79 + 112 * pale) * side + 104 * glow, (75 + 104 * pale) * side + 26 * glow,
                       smoke);
            if (h > 0.1F) {
                // Billows: bright where the gas is hotter than around it, dark red in the folds.
                const float hot =
                    h + 1.15F * (h - 0.2F - glow) * std::clamp(1.6F - 0.6F * h, 0.3F, 1.0F);
                const float w = std::clamp((hot - 0.22F) / 0.6F, 0.0F, 1.0F);
                const float white = std::clamp((hot - 0.8F) / 0.7F, 0.0F, 1.0F);
                canvas.lay(q, 96 + 172 * w, 22 + 126 * w + 102 * white,
                           10 + 26 * w + 165 * white * white,
                           smooth01((h - 0.1F) / 0.3F) * see * 0.97F);
            }
        }
    }
}

} // namespace anno::app::ragdoll
