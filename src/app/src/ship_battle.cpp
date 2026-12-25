// See ship_battle.hpp.
#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

#include <anno/app/ship_battle.hpp>

namespace anno::app::ragdoll {

namespace {

constexpr double kTurn = 2 * std::numbers::pi;
constexpr double kPicture = 1.0 / 30; ///< seconds: gas is moved on at least this often
constexpr double kBlind = 1;          ///< more at once than that, and there is no gas
constexpr std::array<double, 3> kFresh{188, 138, 82};
/// px0 of the lowest part of a hull that the game draws under water (SHIP_DRAFT in gpu.wgsl),
/// from where ShipModel::level lies.
constexpr double kDraft = 4;
/// px0 around the ship that are painted at most: to a side, up and down.
constexpr double kSide = 460, kHigh = 560, kLow = 300;
constexpr float kDeep = -1e8F; ///< depth of what lies under water: light falls on the sea there

int down(double v) {
    return static_cast<int>(std::floor(v));
}
std::size_t at(int v) {
    return static_cast<std::size_t>(v);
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

/// Ripples for foam and light on the water: a tile of soft noise, 0 .. 1.
constexpr int kNoise = 256;
float noise(int x, int y) {
    static const std::vector<float> tile = [] {
        std::vector<float> out(at(kNoise * kNoise));
        for (const auto& [cell, f] : {std::pair{16, 0.4}, std::pair{8, 0.3}, std::pair{4, 0.3}}) {
            for (int j = 0; j < kNoise; ++j) {
                for (int i = 0; i < kNoise; ++i) {
                    const double u = static_cast<double>(i) / cell, v = 2.0 * j / cell;
                    const int a = down(u), b = down(v), m = kNoise / cell;
                    const double s = smooth(0, 1, u - a), t = smooth(0, 1, v - b);
                    const auto h = [&](int p, int q) { return hash01(p % m, q % (2 * m), cell); };
                    out[at(j * kNoise + i)] += static_cast<float>(
                        f * ((h(a, b) * (1 - s) + h(a + 1, b) * s) * (1 - t) +
                             (h(a, b + 1) * (1 - s) + h(a + 1, b + 1) * s) * t));
                }
            }
        }
        return out;
    }();
    return tile[at((y & (kNoise - 1)) * kNoise + (x & (kNoise - 1)))];
}

/// A pixel's worth of colour, unless something nearer is there.
void dab(Canvas& on, double x, double y, double depth, std::array<double, 3> c, double a) {
    const int i = down(x), j = down(y);
    if (i < 0 || j < 0 || i >= on.w || j >= on.h) {
        return;
    }
    const std::size_t q = at(j * on.w + i);
    if (static_cast<double>(on.z[q]) <= depth) {
        on.lay(q, static_cast<float>(c[0]), static_cast<float>(c[1]), static_cast<float>(c[2]),
               static_cast<float>(a));
    }
}

} // namespace

void ShipBattle::Area::hold(double x, double y, double r) {
    x0 = std::min(x0, x - r);
    y0 = std::min(y0, y - r);
    x1 = std::max(x1, x + r);
    y1 = std::max(y1, y + r);
}

// ---- foam

bool ShipBattle::Foam::hold(int left, int top, int right, int bottom) {
    if (nx > 0 && left >= x0 && top >= y0 && right < x0 + nx && bottom < y0 + ny) {
        return true;
    }
    constexpr int kSpare = 24, kWidest = 520;
    if (nx > 0) {
        left = std::min(left, x0);
        top = std::min(top, y0);
        right = std::max(right, x0 + nx - 1);
        bottom = std::max(bottom, y0 + ny - 1);
    }
    left -= kSpare;
    top -= kSpare;
    const int wide = right + kSpare + 1 - left, high = bottom + kSpare + 1 - top;
    if (wide > kWidest || high > kWidest) {
        return false;
    }
    std::vector<float> to(at(wide * high));
    for (int y = 0; y < ny; ++y) {
        std::copy_n(f.begin() + y * nx, nx, to.begin() + (y + y0 - top) * wide + x0 - left);
    }
    f = std::move(to);
    x0 = left;
    y0 = top;
    nx = wide;
    ny = high;
    return true;
}

void ShipBattle::Foam::raise(int x, int y, float to) {
    if (x >= x0 && y >= y0 && x < x0 + nx && y < y0 + ny) {
        float& v = f[at((y - y0) * nx + x - x0)];
        v = std::max(v, to);
    }
}

void ShipBattle::Foam::fade(double dt) {
    const auto keep = static_cast<float>(std::exp(-dt * 0.62));
    const auto less = static_cast<float>(0.072 * dt);
    const auto spread = static_cast<float>(std::min(0.2, 1.2 * dt));
    bool any = false;
    std::vector<float> to(f.size());
    for (int y = 1; y < ny - 1; ++y) {
        for (int x = 1; x < nx - 1; ++x) {
            const std::size_t q = at(y * nx + x), up = q - at(nx), low = q + at(nx);
            const float around = f[q - 1] + f[q + 1] + f[up] + f[low];
            if (f[q] == 0 && around == 0) {
                continue;
            }
            to[q] = std::max(
                0.0F, (f[q] * (1 - spread) + around * spread / 4) * keep - less);
            any = any || to[q] > 0;
        }
    }
    f = std::move(to);
    if (!any) {
        *this = {};
    }
}

float ShipBattle::Foam::amount(double x, double y) const {
    const double u = x / Air::kCell - 0.5 - x0, v = y / Air::kCell - 0.5 - y0;
    if (u < 0 || v < 0 || u >= nx - 1 || v >= ny - 1) {
        return 0;
    }
    const int i = static_cast<int>(u), j = static_cast<int>(v);
    const auto s = static_cast<float>(u - i), t = static_cast<float>(v - j);
    const float* const o = f.data() + j * nx + i;
    return (o[0] + (o[1] - o[0]) * s) * (1 - t) + (o[nx] + (o[nx + 1] - o[nx]) * s) * t;
}

// ---- what happens

ShipBattle::ShipBattle(std::shared_ptr<const ShipModel> model, std::uint32_t seed, double now,
                       Place place)
    : hull_(std::move(model)), dice_(seed), sea_(hull_.model().level + kDraft), now_(now),
      place_(place), washed_(now) {}

void ShipBattle::set_holes(std::size_t count) {
    while (hull_.holes().size() > count) {
        hull_.mend();
    }
    while (hull_.holes().size() < count) {
        const V3 from{dice_() - 0.5, dice_() < 0.5 ? -1.0 : 1.0, 0};
        const Mark mark = aim(hull_.model(), 0, from, hull_.holes(), dice_);
        hull_.strike(mark, 9 + 4 * dice_(), 0, 0, kUnturned, {}, sea_, dice_, nullptr);
    }
}

V3 ShipBattle::out_of(V3 body) const {
    return heading(place_.dir16) * body + V3{place_.x, place_.y, 0};
}

ShipBattle::Seen ShipBattle::see(V3 p) const {
    const double near = front(p);
    return {dot(p, sight_.right), near * kFlat - p.z * kUp, near * kUp + p.z * kFlat};
}

std::size_t ShipBattle::facing(std::uint8_t rot) const {
    return static_cast<std::size_t>(std::lround(place_.dir16) + 4 * (rot & 3)) & 15U;
}

bool ShipBattle::quiet() const {
    const bool afloat = wreck_ && std::ranges::any_of(wreck_->parts, [](const Chunk& c) {
        return !c.body->over();
    });
    return !afloat && !guns_.box() && !smoke_.box() && foam_.nx == 0 && splinters_.empty() &&
           drops_.empty() && sparks_.empty() && lights_.empty() && rings_.empty() &&
           blasts_.empty() && jets_.empty() && wounds_.empty() && men_.empty() && loose_.empty();
}

void ShipBattle::run(double until, const Place& place, std::span<const Event> events) {
    const double start = now_, span = until - start;
    if (span <= 0) {
        return;
    }
    blind_ = span > kBlind;
    if (blind_) {
        guns_.clear();
        smoke_.clear();
        foam_ = {};
    }
    const Place from = place_;
    const double turn = std::remainder(place.dir16 - from.dir16, 16);
    const int pictures = blind_ ? 1 : std::max(1, static_cast<int>(std::ceil(span / kPicture - 0.01)));
    const int ticks = std::max(1, static_cast<int>(std::lround(span / pictures / kBodyStep)));
    const double dt = span / pictures / ticks;
    std::size_t next = 0;
    for (int i = 0; i < pictures; ++i) {
        for (int k = 1; k <= ticks; ++k) {
            const double u = static_cast<double>(i * ticks + k) / (pictures * ticks);
            now_ = start + span * u;
            if (!wreck_) {
                place_ = {from.x + (place.x - from.x) * u, from.y + (place.y - from.y) * u,
                          from.dir16 + turn * u, place.act};
            }
            for (; next < events.size() && events[next].t <= now_; ++next) {
                std::visit([this](const auto& what) { happen(what); }, events[next].what);
            }
            tick(dt);
        }
        smoke(span / pictures);
    }
    if (!wreck_) {
        place_.dir16 = std::fmod(place_.dir16 + 16, 16.0);
    }
}

void ShipBattle::look_from(std::uint8_t rot) {
    if (rot != rot_) { // the gas flows on the plane of the screen
        rot_ = rot;
        sight_ = sight(rot);
        guns_.clear();
        smoke_.clear();
        foam_ = {};
    }
}

void ShipBattle::puff(Air& air, V3 p, double r, Air::Gas gas, V3 v) {
    if (blind_) {
        return;
    }
    const Seen s = see(p), way = see(v);
    gas.vx += way.x;
    gas.vy += way.y;
    air.puff(s.x, s.y, r, gas);
}

void ShipBattle::wash(V3 p, double r, double strength) {
    if (blind_) {
        return;
    }
    const Seen s = see(p);
    constexpr double kCell = Air::kCell;
    const int x0 = down((s.x - r) / kCell), x1 = down((s.x + r) / kCell);
    const int y0 = down((s.y - r / 2) / kCell), y1 = down((s.y + r / 2) / kCell);
    if (!foam_.hold(x0 - 1, y0 - 1, x1 + 2, y1 + 2)) {
        return;
    }
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            const double d = std::hypot((x + 0.5) * kCell - s.x, 2 * ((y + 0.5) * kCell - s.y)) / r;
            foam_.raise(x, y, static_cast<float>(strength * std::max(0.0, 1 - d * d)));
        }
    }
}

/// Water thrown up where something falls in.
void ShipBattle::splash(V3 p, double strength) {
    const int count = static_cast<int>(std::ceil(14 + 90 * strength));
    for (int i = 0; i < count; ++i) {
        const double a = dice_() * kTurn, q = 3 * std::sqrt(dice_());
        const double out = (6 + 46 * strength) * dice_();
        const double up = (50 + 190 * strength) * (0.25 + 0.75 * std::pow(dice_(), 0.7));
        const double size = 0.6 + 1.1 * dice_(), late = 0.12 * dice_() * strength;
        drops_.push_back({{p.x + std::cos(a) * q, p.y + std::sin(a) * q, sea_},
                          {std::cos(a) * out, std::sin(a) * out, up},
                          size,
                          late});
    }
    rings_.push_back({p.x, p.y, 0, 0.35 + strength});
    wash({p.x, p.y, sea_}, 5 + 12 * strength, 0.5 + 0.5 * strength);
}

void ShipBattle::splinter(V3 p, V3 out, int count, double power,
                          std::span<const std::uint32_t> wood, double spread) {
    const auto off = [this](double from, double by) { return (dice_() - from) * by; };
    // In a long battle the sea would be full of them.
    count = static_cast<int>(std::ceil(count / (1 + static_cast<double>(splinters_.size()) / 500)));
    for (int i = 0; i < count; ++i) {
        const double a = off(0.5, 2 * spread), b = off(0.5, 2 * spread), c = off(0.25, 1.5 * spread);
        const double fast = dice_(), strong = dice_();
        Splinter s;
        s.v = unit(out + V3{a, b, c}) * (power * (0.25 + 1.2 * fast * strong));
        if (dice_() < 0.4 || wood.empty()) {
            const double f = 0.75 + 0.45 * dice_();
            for (std::size_t k = 0; k < 3; ++k) {
                s.rgb[k] = static_cast<float>(kFresh[k] * f);
            }
        } else {
            const std::uint32_t v =
                wood[static_cast<std::size_t>(dice_() * static_cast<double>(wood.size()))];
            s.rgb = {static_cast<float>(red(v)), static_cast<float>(green(v)),
                     static_cast<float>(blue(v))};
        }
        const double x = off(0.5, 7), y = off(0.5, 7), z = off(0.5, 7);
        s.x = p + V3{x, y, z};
        const double e = off(0.5, 1), f = off(0.5, 1), g = off(0.5, 1);
        s.along = unit({e, f, g});
        const double h = off(0.5, 26), j = off(0.5, 26), k = off(0.5, 26);
        s.spin = {h, j, k};
        const double l = dice_(), m = dice_();
        s.length = 1.3 + 8.5 * l * m;
        s.wet = 0;
        s.life = 2.5 + 5 * dice_();
        splinters_.push_back(s);
    }
}

void ShipBattle::ember(V3 p, int count, double power) {
    for (int i = 0; i < count; ++i) {
        const double a = dice_() - 0.5, b = dice_() - 0.5, c = dice_() * 0.9;
        const double fast = power * (0.3 + dice_()), l = dice_(), m = dice_();
        sparks_.push_back({p, unit({a, b, c}) * fast, 0, 0.5 + 1.7 * l * m});
    }
}

void ShipBattle::happen(const Fire& fire) {
    if (wreck_) {
        return;
    }
    const auto& [from, out] = fire;
    gun_side_ = front(out) * hull_.model().beam / 2;
    blasts_.push_back({0, 0.05, &guns_, from + out * 6, 5, 90,
                       {.heat = 0.8, .haze = 0.3, .swell = 10}, out * 330});
    blasts_.push_back(
        {0, 0.16, &guns_, from + out * 11, 7, 50, {.haze = 0.62, .swell = 8}, out * 190});
    lights_.push_back({from + out * 8, 0, 1.1, 32, 0.06});
    ember(from, 5, 90);
}

void ShipBattle::happen(const Struck& hit) {
    const V3 p = out_of(hit.at.p);
    if (wreck_) {
        splash(p, 0.6);
        return;
    }
    const ShipModel& model = hull_.model();
    const M3 turn = heading(place_.dir16);
    const V3 out = turn * hit.at.n;
    const std::size_t pic = facing(rot_);
    const double r = 9 + 4 * dice_();
    const std::vector<std::uint32_t> wood = hull_.wood(hit.at.p, r, pic, place_.act);
    if (hit.hole) {
        hull_.strike(hit.at, r, pic, place_.act, turn, {place_.x, place_.y, 0}, sea_, dice_,
                     &loose_);
    }
    splinter(p, out, 95 + static_cast<int>(dice_() * 40), 260, wood);
    // Some go through and out on the other side.
    splinter(p - out * (model.beam * 0.8), out * -1, 16, 170, wood, 0.6);
    ember(p, 14, 130);
    lights_.push_back({p + out * 6, 0, 1, 30, 0.07});
    blasts_.push_back({0, 0.07, &smoke_, p, 8, 130,
                       {.soot = 0.15, .haze = 0.85, .swell = 15, .rough = 1.9},
                       out * 90 + V3{0, 0, 23}});
    blasts_.push_back({0, 0.035, &smoke_, p, 6, 120, {.heat = 0.85, .swell = 10, .rough = 1.9},
                       out * 110});
    wounds_.push_back({hit.at.p, 0, 0.3 + dice_() * 0.7});
}

/// The powder goes up: the ship is torn apart in the middle.
void ShipBattle::happen(const End& end) {
    if (wreck_) {
        return;
    }
    const ShipModel& model = hull_.model();
    place_.dir16 = std::fmod(std::round(place_.dir16) + 16, 16.0);
    double cut = 0;
    for (const Hole& h : hull_.holes()) {
        cut += h.c.x / (2 * static_cast<double>(hull_.holes().size()));
    }
    cut = std::clamp(cut, model.aft * 0.3, model.fore * 0.3);
    const double big = std::sqrt((model.fore - model.aft) / 270);
    // The men first: they stand on the deck that breaks.
    overboard(end, static_cast<std::size_t>(std::lround(7 * big)));
    wreck_ = wreck(hull_, cut, facing(rot_), place_.act, heading(place_.dir16),
                   {place_.x, place_.y, 0}, sea_, static_cast<std::uint32_t>(dice_() * 1e9));
    hull_.rest();
    broken_for_ = 0;
    for (const Chunk& c : wreck_->parts) {
        c.body->v = c.body->v + end.drift;
    }
    wounds_.clear();
    const auto blast = [&](double late, double x, double z, double k) {
        const V3 p = out_of({x, 0, sea_ + z});
        // The powder bursts in many jets; together they make one fireball with billows.
        for (int i = 0; i < 34 * k + 6; ++i) {
            const double a = dice_() - 0.5, b = dice_() - 0.5, c = (dice_() - 0.15) * 1.3;
            const double l = dice_(), m = dice_(), fast = (250 + 720 * l * m + 150 * dice_()) * k;
            const double wait = late + 0.05 * dice_(), lasts = (0.14 + 0.34 * dice_()) * k;
            const double r = (9 + 14 * dice_()) * k, heat = 1.1 + 0.8 * dice_();
            jets_.push_back({-wait, lasts, p, unit({a, b, c}) * fast, r, heat});
        }
        blasts_.push_back({-late, late > 0 ? 0.02 : 0.09, &smoke_, p, 12 * k, 230 * k,
                           {.heat = 1.8, .soot = 0.3, .swell = 16, .rough = 1.6}, {}, k});
    };
    blast(0, cut, 24 * big, big);
    blast(0.16, cut + 34 * big, 26 * big, 0.55 * big);
    blast(0.3, cut - 40 * big, 28 * big, 0.62 * big);
    blast(0.62, cut - 8, 16 * big, 0.4 * big);
    for (int i = 0; i < 7; ++i) {
        const double a = dice_() * kTurn;
        const V3 p = out_of({cut + std::cos(a) * 26, std::sin(a) * (model.beam / 2 + 9), sea_});
        splash(p, 0.5 + 0.6 * dice_());
    }
}

/// The crew goes overboard: ragdolls of the soldier deaths, thrown from the deck.
void ShipBattle::overboard(const End& end, std::size_t count) {
    if (end.crew.empty() || blind_) {
        return;
    }
    const ShipModel& model = hull_.model();
    for (std::size_t i = 0; i < count; ++i) {
        const ShipModel::Slice& s = model.slice((dice_() - 0.5) * 90);
        Man man;
        man.body = end.crew[i % end.crew.size()];
        man.at = out_of({s.x, (s.a + s.b) / 2 + (dice_() - 0.5) * 20, s.hi});
        const double drop = man.at.z - sea_ + 3;
        // Everywhere but at the spot itself the ground lies that much lower: the sea.
        const auto ground = std::make_shared<const Ground>(
            0.25, 0.25, 6,
            [drop](double x, double y) { return x == 0.25 && y == 0.25 ? drop : 0.0; },
            [](int, int) { return Land::Open; });
        const double a = dice_() * kTurn, gain = 0.5 + 0.6 * dice_(), up = 30 + 110 * dice_();
        const auto dir16 = static_cast<std::uint8_t>(2 * static_cast<int>(dice_() * 8));
        const auto seed = static_cast<std::uint32_t>(dice_() * 1e6);
        man.fall =
            std::make_shared<const Ragdoll>((*man.body)[0].rig, dir16, Hit::Cannon,
                                            V3{std::cos(a), std::sin(a), 0}, seed, ground, gain, up);
        men_.push_back(std::move(man));
    }
}

void ShipBattle::tick(double dt) {
    if (wreck_) {
        broken_for_ += dt;
        for (const Chunk& c : wreck_->parts) {
            c.body->step(dt, *this);
        }
    }
    for (std::size_t i = 0; i < blasts_.size(); ++i) {
        Blast& b = blasts_[i];
        const double old = b.t;
        b.t += dt;
        if (b.t < 0) {
            continue;
        }
        if (old <= 0 && b.burst > 0) {
            const double k = b.burst;
            lights_.push_back({b.at + V3{0, 0, 14}, 0, 2.4 * k, 90 * k, 0.2});
            ember(b.at, static_cast<int>(std::lround(90 * k)), 330 * k);
            rings_.push_back({b.at.x, b.at.y, 0, 2.2 * k});
            splinter(b.at, {0, 0, 0.5}, static_cast<int>(std::lround(130 * k)), 330 * k,
                     wreck_->wood, 1.2);
        }
        if (b.t <= b.lasts) {
            puff(*b.air, b.at, b.r + b.grow * b.t, b.gas, b.v);
        }
    }
    std::erase_if(blasts_, [](const Blast& b) { return b.t > b.lasts; });
    for (Jet& j : jets_) {
        j.t += dt;
        if (j.t < 0) {
            continue;
        }
        j.v = j.v * std::exp(-5.5 * dt);
        j.at = j.at + j.v * dt;
        j.at.z = std::max(j.at.z, sea_ - 6);
        if (const double u = j.t / j.lasts; u < 1) {
            puff(smoke_, j.at, j.r * (1 - 0.35 * u),
                 {.heat = j.heat * (1 - 0.25 * u), .soot = 0.25, .swell = 9, .rough = 1.3},
                 j.v * 0.6);
        }
    }
    std::erase_if(jets_, [](const Jet& j) { return j.t >= j.lasts; });
    for (const Chunk& c : loose_) {
        c.body->step(dt, *this);
    }
    std::erase_if(loose_, [](const Chunk& c) { return c.body->over(); });
    for (Man& m : men_) {
        m.t += dt;
        if (m.wet > 0) {
            m.wet += dt;
            continue;
        }
        const auto pose = std::min(static_cast<std::size_t>(m.t * 1000 / kPoseMs),
                                   m.fall->poses.size() - 1);
        const V3 hips = m.at + m.fall->poses[pose].root;
        if (hips.z < sea_ + 9 || pose + 1 == m.fall->poses.size()) {
            m.wet = 1e-3;
            splash(hips, 0.45);
        }
    }
    std::erase_if(men_, [](const Man& m) { return m.wet >= 5.5; });
    for (Splinter& s : splinters_) {
        if (s.wet > 0) {
            s.wet += dt;
            continue;
        }
        s.v.z -= kGravity * dt;
        s.v = s.v * std::exp(-1.1 * dt);
        s.x = s.x + s.v * dt;
        s.along = unit(s.along + cross(s.spin, s.along) * dt);
        if (s.x.z < sea_) {
            s.wet = 1e-3;
            s.x.z = sea_;
            s.along.z = 0;
            if (s.length > 3.5) {
                wash(s.x, 3, 0.45);
            }
        }
    }
    std::erase_if(splinters_, [](const Splinter& s) { return s.wet >= s.life; });
    std::erase_if(drops_, [&](Drop& d) {
        if (d.late > 0) {
            d.late -= dt;
            return false;
        }
        d.v.z -= kGravity * dt;
        d.v = d.v * std::exp(-1.2 * dt);
        d.x = d.x + d.v * dt;
        if (d.x.z >= sea_) {
            return false;
        }
        if (hash01(static_cast<int>(d.size * 1e6)) < 0.2) {
            wash(d.x, 3, 0.35);
        }
        return true;
    });
    std::erase_if(sparks_, [&](Spark& s) {
        s.t += dt;
        s.v.z -= kGravity * 0.45 * dt;
        s.v = s.v * std::exp(-1.6 * dt);
        s.x = s.x + s.v * dt;
        return s.t >= s.life || s.x.z <= sea_ - 12;
    });
    std::erase_if(lights_, [dt](Light& l) { return (l.t += dt) >= l.fade * 7; });
    std::erase_if(rings_, [dt](Ring& r) { return (r.t += dt) >= 3.2; });
}

/// Once per picture: what burns and smokes for longer, and the flow of it.
void ShipBattle::smoke(double dt) {
    std::optional<Air::Shore> shore;
    if (wreck_) {
        const Seen s = see({place_.x, place_.y, sea_});
        shore = {s.x, s.y + 6, 170};
        burn(dt);
    }
    std::erase_if(wounds_, [&](Wound& w) {
        w.t += dt;
        if (w.t < 3 && w.t > 0.08) {
            puff(smoke_, out_of(w.at), 3.2, {.haze = 0.3 * w.strength * (1 - w.t / 3), .vy = -14});
        }
        return w.t >= 3;
    });
    smoke_.step(dt, shore);
    guns_.step(dt);
}

void ShipBattle::burn(double dt) {
    const ShipModel& model = hull_.model();
    const double t = broken_for_;
    const double power = (1 - smooth(4.5, 9, t)) * smooth(0.25, 0.7, t);
    for (int side = 0; side < 2 && power > 0; ++side) {
        const Half& half = *wreck_->halves[at(side)];
        const double s = side == 1 ? 1 : -1;
        const ShipModel::Slice& end = model.slice(half.near + s * 6);
        for (int i = 0; i < 4; ++i) {
            const V3 p = half.where({half.near + s * (2 + 12 * hash01(i, side, 5)),
                                     end.a + (end.b - end.a) * (0.15 + 0.7 * hash01(i, side, 6)),
                                     end.hi * (0.35 + 0.6 * hash01(i, side, 7))});
            if (p.z < sea_ + 2) {
                continue;
            }
            const double f = noise(i * 37 + side * 91, down(t * 30));
            puff(smoke_, p, 3 + 4 * f,
                 {.heat = power * (0.55 + 0.75 * f), .soot = 0.1 * power, .vy = -30});
            if (dice_() < 3 * dt * power) {
                ember(p, 1, 70);
            }
        }
    }
    for (const Chunk& c : wreck_->parts) {
        if (const auto* body = dynamic_cast<const Loose*>(c.body.get());
            body != nullptr && body->hot && body->wet == 0) {
            puff(smoke_, body->x, 3,
                 {.heat = 0.85 * std::exp(-t * 1.3), .soot = 0.3 * std::exp(-t * 0.9), .rough = 0.2});
        }
    }
    // Air comes up from below when the halves are gone.
    for (const auto& half : wreck_->halves) {
        if (half->x.z >= sea_ - 20 || half->x.z <= sea_ - 190 || dice_() >= 9 * dt) {
            continue;
        }
        const double along = (dice_() - 0.5) * half->far.x * 1.3;
        const V3 p = half->where(half->o + V3{along, 0, 0});
        const double x = (dice_() - 0.5) * 20, y = (dice_() - 0.5) * 20;
        wash({p.x + x, p.y + y, sea_}, 5 + 11 * dice_(), 0.8);
        if (dice_() < 0.4) {
            splash(p, 0.06);
        }
    }
}

// ---- the pictures

ShipBattle::Area ShipBattle::area() const {
    Area a;
    const auto hold = [&](V3 p, double r) {
        const Seen s = see(p);
        a.hold(s.x, s.y, r);
    };
    for (const Splinter& s : splinters_) {
        hold(s.x, s.length + 2);
    }
    for (const Drop& d : drops_) {
        hold(d.x, 3);
    }
    for (const Spark& s : sparks_) {
        hold(s.x, 5);
    }
    for (const Light& l : lights_) {
        hold(l.at, 2.6 * l.radius);
    }
    for (const Man& m : men_) {
        hold(m.at + m.fall->poses[std::min(static_cast<std::size_t>(m.t * 1000 / kPoseMs),
                                           m.fall->poses.size() - 1)]
                        .root,
             45);
    }
    for (const Chunk& c : loose_) {
        hold(c.body->x, c.reach + 3);
    }
    if (wreck_) {
        for (const Chunk& c : wreck_->parts) {
            if (!c.body->over()) {
                hold(c.body->x, c.reach + 3);
            }
        }
    }
    for (const Air* air : {&guns_, &smoke_}) {
        if (const auto b = air->box()) {
            a.hold(b->x0, b->y0, 0);
            a.hold(b->x1, b->y1, 0);
        }
    }
    return a;
}

Canvas ShipBattle::canvas(const Look& look, const Area& a, std::array<int, 2>& size) const {
    const Seen hung = see(look.anchor), here = see({place_.x, place_.y, 0});
    const double scale = per_px(look.group);
    const auto pixel = [&](double v, double from) { return down((v - from) / scale); };
    const int x0 = pixel(std::max(a.x0, here.x - kSide), hung.x) - 1;
    const int y0 = pixel(std::max(a.y0, here.y - kHigh), hung.y) - 1;
    const int x1 = pixel(std::min(a.x1, here.x + kSide), hung.x) + 2;
    const int y1 = pixel(std::min(a.y1, here.y + kLow), hung.y) + 2;
    if (x1 <= x0 || y1 <= y0) {
        return {scale, hung.x, hung.y, 0, 0, 0, 0};
    }
    constexpr int kSteps = 64; // so that the picture can be repainted where it is
    size[0] = std::max(size[0], (x1 - x0 + kSteps - 1) / kSteps * kSteps);
    size[1] = std::max(size[1], (y1 - y0 + kSteps - 1) / kSteps * kSteps);
    return {scale, hung.x, hung.y, x0, y0, size[0], size[1]};
}

ShipBattle::Pictures ShipBattle::paint(const Look& look) {
    look_from(look.rot);
    if (size_group_ != look.group) {
        size_group_ = look.group;
        battle_size_ = water_size_ = {};
    }
    Canvas on = canvas(look, area(), battle_size_);
    Pictures out;
    if (on.w > 0) {
        if (wreck_) {
            std::vector<const Chunk*> parts;
            for (const Chunk& c : wreck_->parts) {
                parts.push_back(&c);
            }
            draw_parts(on, look, parts, true);
        } else {
            draw_ship(on, look);
        }
        std::vector<const Chunk*> parts;
        for (const Chunk& c : loose_) {
            parts.push_back(&c);
        }
        draw_parts(on, look, parts, false);
        for (const Man& m : men_) {
            draw_man(on, look, m);
        }
        draw_small(on);
        draw_light(on);
        const double near = front({place_.x, place_.y, 0});
        guns_.paint(on, near + gun_side_, 1, 6);
        smoke_.paint(on, near, 0.8, 30);
        draw_glow(on);
        out.battle = on.picture();
    }
    out.water = draw_water(look);
    return out;
}

Picture ShipBattle::ship(const Look& look) {
    return hull_.picture(std::fmod(place_.dir16 + 4 * (look.rot & 3), 16.0), look.group,
                         place_.act);
}

/// What another sprite shows of the ship: it hides what is behind it.
void ShipBattle::draw_ship(Canvas& on, const Look& look) {
    const Hull::View& v = hull_.view(facing(look.rot), look.group, place_.act);
    const Seen s = see({place_.x, place_.y, 0});
    const int x0 = static_cast<int>(std::lround((s.x - on.ox) / on.unit)) - v.ax - on.x0;
    const int y0 = static_cast<int>(std::lround((s.y - on.oy) / on.unit)) - v.ay - on.y0;
    for (int y = std::max(0, -y0); y < std::min(v.h, on.h - y0); ++y) {
        for (int x = std::max(0, -x0); x < std::min(v.w, on.w - x0); ++x) {
            const std::size_t p = at(y * v.w + x), q = at((y + y0) * on.w + x + x0);
            if (v.px[p] != 0) {
                on.under[q] = v.px[p];
                on.z[q] = v.depth[p] + static_cast<float>(s.depth);
            }
        }
    }
}

/// Broken pieces: every spot goes where its body is, turned in the light; below the water they
/// fade into it. `whole`: they are all that is left of the ship.
void ShipBattle::draw_parts(Canvas& on, const Look&, std::span<const Chunk* const> parts,
                            bool whole) {
    struct Part {
        const Chunk* c;
        std::vector<int> x, y;
        std::vector<float> z;
    };
    constexpr float kOwn = 2.5F; // what the game's own picture shows goes in front
    const auto w = on.w, h = on.h;
    double ex = hull_.model().axis / on.unit, ey = 0;
    if (whole) { // the game puts pictures on whole pixels
        const Seen s = see({place_.x, place_.y, 0});
        const double x = (s.x - on.ox) / on.unit, y = (s.y - on.oy) / on.unit;
        ex += std::round(x) - x;
        ey += std::round(y) - y;
    }
    std::vector<Part> draw;
    int x0 = w, x1 = 0, y0 = h, y1 = 0;
    for (const Chunk* c : parts) {
        const Body3& body = *c->body;
        const std::size_t n = c->pieces.size();
        if (body.over() || n == 0) {
            continue;
        }
        const M3 look = M3{sight_.right.x, sight_.right.y, 0, sight_.front.x,
                           sight_.front.y, 0, 0,              0,
                           1} *
                        body.turn;
        const V3 o{dot(body.x, sight_.right), front(body.x), body.x.z}, from = o - look * body.o;
        Part p{c, std::vector<int>(n), std::vector<int>(n), std::vector<float>(n)};
        int a = w, b = -1, e = h, d = -1;
        const double cx = -on.ox / on.unit - on.x0 + ex, cy = -on.oy / on.unit - on.y0 + ey;
        for (std::size_t j = 0; j < n; ++j) {
            const auto& q = c->pieces.at[j];
            const V3 s = look * V3{q[0], q[1], q[2]} + from;
            const int u = down(cx + s.x / on.unit);
            const int v = down(cy + (s.y * kFlat - s.z * kUp) / on.unit);
            p.x[j] = u;
            p.y[j] = v;
            p.z[j] = static_cast<float>(s.y * kUp + s.z * kFlat);
            a = std::min(a, u);
            b = std::max(b, u);
            e = std::min(e, v);
            d = std::max(d, v);
        }
        if (b < 0 || d < 0 || a >= w || e >= h) {
            continue;
        }
        x0 = std::min(x0, a);
        x1 = std::max(x1, b);
        y0 = std::min(y0, e);
        y1 = std::max(y1, d);
        draw.push_back(std::move(p));
    }
    x0 = std::max(1, x0);
    y0 = std::max(1, y0);
    x1 = std::min(w - 2, x1);
    y1 = std::min(h - 2, y1);
    if (draw.empty() || x0 > x1 || y0 > y1) {
        return;
    }
    struct Sum {
        float r = 0, g = 0, b = 0, n = 0;
    };
    // One more pixel around it all.
    const int wide = x1 - x0 + 3, high = y1 - y0 + 3;
    std::vector<float> near(at(wide * high), Canvas::kNothing);
    std::vector<Sum> sum(at(wide * high));
    const auto spot = [&](const Part& p, std::size_t j) {
        const int x = p.x[j], y = p.y[j];
        return x < x0 || y < y0 || x > x1 || y > y1 ? -1 : (y - y0 + 1) * wide + x - x0 + 1;
    };
    for (const Part& p : draw) {
        for (std::size_t j = 0; j < p.x.size(); ++j) {
            if (const int q = spot(p, j); q >= 0) {
                near[at(q)] =
                    std::max(near[at(q)], p.z[j] + (j < p.c->pieces.own ? kOwn : 0.0F));
            }
        }
    }
    const double t = whole ? broken_for_ : 9;
    const double burnt = whole ? 0.62 * smooth(0, 0.45, t) : 0, cut = whole ? wreck_->cut : 0;
    for (const Part& p : draw) {
        const Pieces& pieces = p.c->pieces;
        const Body3& body = *p.c->body;
        const auto* loose = dynamic_cast<const Loose*>(&body);
        const double glow = loose != nullptr && loose->hot
                                ? std::exp(-body.age * 1.5) * std::min(1.0, body.age * 20)
                                : 0;
        const auto dark = static_cast<float>(burnt * (p.c->hull ? 1 : 0.4));
        for (std::size_t j = 0; j < p.x.size(); ++j) {
            const int q = spot(p, j);
            const bool own = j < pieces.own;
            if (q < 0 || p.z[j] + (own ? kOwn : 0.0F) < near[at(q)] - 3.2F) {
                continue;
            }
            const auto& o = pieces.out[j];
            V3 out = body.turn * V3{o[0], o[1], o[2]};
            double f = 1;
            if (front(out) * kUp + out.z * kFlat < -0.12) { // the back of a plank or a sail
                out = out * -1;
                f = red(pieces.rgb[j]) > 165 ? 0.84 : 0.55;
            }
            f *= std::clamp(lamp(dot(out, sight_.right), front(out), out.z) /
                                static_cast<double>(pieces.lit[j]),
                            0.5, 1.7);
            if (dark > 0) {
                f *= 1 - static_cast<double>(dark) *
                             std::exp(-std::abs(static_cast<double>(pieces.at[j][0]) - cut) / 24);
            }
            const float weight = own ? 1.0F : 0.002F;
            Sum& s = sum[at(q)];
            s.r += weight * static_cast<float>(red(pieces.rgb[j]) * f + 190 * glow);
            s.g += weight * static_cast<float>(green(pieces.rgb[j]) * f + 78 * glow);
            s.b += weight * static_cast<float>(blue(pieces.rgb[j]) * f + 10 * glow);
            s.n += weight;
        }
    }
    const double deepen = smooth(0, 0.9, t);
    const std::array<int, 8> around{-1, 1, -wide, wide, -wide - 1, -wide + 1, wide - 1, wide + 1};
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            const int c = (y - y0 + 1) * wide + x - x0 + 1;
            const Sum& mid = sum[at(c)];
            float z = near[at(c)], weight = mid.n;
            std::array<float, 3> rgb{};
            const auto mean = [&](const auto& fits, float faint) {
                Sum all;
                float deep = 0, most = Canvas::kNothing;
                int count = 0;
                for (const int o : around) {
                    const Sum& s = sum[at(c + o)];
                    const float d = near[at(c + o)];
                    if (s.n == 0 || !fits(d)) {
                        continue;
                    }
                    const float k = s.n > 0.5F ? 1 : faint;
                    ++count;
                    all.n += k;
                    all.r += k * s.r / s.n;
                    all.g += k * s.g / s.n;
                    all.b += k * s.b / s.n;
                    deep += k * d;
                    most = std::max(most, d);
                }
                return std::tuple{all, count, deep / std::max(all.n, 1e-6F), most};
            };
            const auto take = [&](const Sum& s) { rgb = {s.r / s.n, s.g / s.n, s.b / s.n}; };
            bool filled = false;
            if (deepen > 0.02 && std::ranges::count_if(around, [&](int o) {
                                     return near[at(c + o)] > z + 5;
                                 }) > 4) {
                // A stretched surface lets one see what lies behind it.
                const auto [all, count, deep, most] =
                    mean([&](float d) { return d > z + 5; }, 0.2F);
                take(all);
                z = deep;
                weight = 1;
                filled = true;
            } else if (weight < 0.5F) {
                // Spots spread when a body turns: close the gaps with their neighbours.
                const auto [all, count, deep, most] =
                    mean([&](float d) { return d >= z - 4; }, 0.05F);
                if (weight > 0 ? all.n > 2.9F : count > 4 && deepen > 0.02) {
                    take(all);
                    z = weight > 0 ? z : most - 2;
                    filled = true;
                } else if (weight == 0) {
                    continue;
                }
            }
            if (!filled) {
                take(mid);
            }
            const std::size_t q = at(y * w + x);
            if (z <= on.z[q]) {
                continue;
            }
            const double deep = sea_ - (kFlat * static_cast<double>(z) - kUp * on.top(y));
            double a = 1;
            if (deep > 0) {
                // The ship's bottom comes into view little by little.
                const double seen = weight < 0.5F ? deepen : 1;
                a = 0.8 * std::exp(-deep / 15) * seen;
                rgb[0] *= static_cast<float>(1 - 0.45 * deepen * (1 - a));
                if (a < 0.02) {
                    continue;
                }
            }
            if (std::abs(deep) < 2.2 &&
                hash01(x + on.x0, y + on.y0, down(now_ * 9)) < 0.3 && !blind_) {
                foam_.raise(down(on.left(x) / Air::kCell), down(on.top(y) / Air::kCell),
                            static_cast<float>(whole ? 0.3 + 0.5 * std::exp(-t / 5) : 0.3));
            }
            on.z[q] = deep > 6 ? kDeep : z;
            on.lay(q, rgb[0], rgb[1], rgb[2], static_cast<float>(a));
        }
    }
}

void ShipBattle::draw_man(Canvas& on, const Look& look, const Man& man) const {
    const Fall::Shown shown = man.fall->shown((man.t - man.wet) * 1000);
    const Pose& pose = man.fall->poses[shown.pose];
    const V3 place = man.fall->place(pose);
    const Picture im =
        photograph((*man.body)[look.group], pose, place, *man.fall->ground, look.rot).body;
    if (!im.image) {
        return;
    }
    const Seen s = see(man.at + place + shown.slide);
    const double sunk = 9 * smooth(1.5, 5, man.wet), a = 1 - smooth(2, 5, man.wet);
    const int w = im.image->width, h = im.image->height;
    const int x0 = static_cast<int>(std::lround(on.column(s.x))) - im.ax;
    const int y0 = static_cast<int>(std::lround(on.row(s.y + sunk))) - im.ay;
    for (int y = std::max(0, -y0); y < std::min(h, on.h - y0); ++y) {
        for (int x = std::max(0, -x0); x < std::min(w, on.w - x0); ++x) {
            const std::uint8_t* const c = &im.image->pixels[4 * at(y * w + x)];
            const std::size_t q = at((y + y0) * on.w + x + x0);
            const double z = s.depth + (s.y - on.top(y + y0)) / kUp * kFlat + 6;
            if (c[3] == 0 || z < static_cast<double>(on.z[q])) {
                continue;
            }
            if (a > 0.9) {
                on.z[q] = static_cast<float>(z);
            }
            on.lay(q, c[0], c[1], c[2], static_cast<float>(a));
        }
    }
}

/// Splinters and drops.
void ShipBattle::draw_small(Canvas& on) const {
    const auto pixel = [&](V3 p) {
        const Seen s = see(p);
        return Seen{on.column(s.x), on.row(s.y), s.depth};
    };
    const bool close = on.unit < 1.5;
    const double thin = std::min(1.0, 1.6 / on.unit); // less than a pixel wide from afar
    for (const Splinter& s : splinters_) {
        const Seen p = pixel(s.x - s.along * s.length), e = pixel(s.x + s.along * s.length);
        const int n = std::max(
            1, static_cast<int>(std::ceil(std::max(std::abs(e.x - p.x), std::abs(e.y - p.y)))));
        const double a =
            thin * (s.wet > 0 ? 0.85 * (1 - smooth(s.life * 0.4, s.life, s.wet)) : 1);
        const auto tone = [&](double f) {
            return std::array{s.rgb[0] * f, s.rgb[1] * f, s.rgb[2] * f};
        };
        for (int i = 0; i <= n; ++i) {
            const double u = static_cast<double>(i) / n, x = p.x + (e.x - p.x) * u;
            const double y = p.y + (e.y - p.y) * u, z = p.depth + (e.depth - p.depth) * u + 3;
            dab(on, x, y, z, tone(0.75 + 0.5 * u), a);
            if (close && s.length > 4) {
                dab(on, x, y + 1, z, tone(0.55), a);
            }
        }
    }
    for (const Drop& d : drops_) {
        if (d.late > 0) {
            continue;
        }
        const Seen p = pixel(d.x);
        const double a = 0.3 + 0.3 * d.size;
        dab(on, p.x, p.y, p.depth + 2, {226, 238, 242}, a);
        if (close && d.size > 1.1) {
            dab(on, p.x + 1, p.y, p.depth + 2, {214, 230, 236}, a * 0.7);
            dab(on, p.x, p.y + 1, p.depth + 2, {200, 220, 228}, a * 0.7);
        }
    }
}

/// Fire light on hulls, sails and water; and sparks.
void ShipBattle::draw_light(Canvas& on) const {
    for (const Light& l : lights_) {
        const double k =
            l.strength * std::min(1.0, l.t * 90 + 0.3) * std::exp(-l.t / l.fade);
        if (k < 0.02) {
            continue;
        }
        const Seen c = see(l.at);
        const double reach = 3.2 * l.radius, near = front(l.at), r2 = l.radius * l.radius;
        const int x0 = std::max(0, down(on.column(c.x - reach)));
        const int y0 = std::max(0, down(on.row(c.y - reach)));
        const int x1 = std::min(on.w - 1, down(on.column(c.x + reach)));
        const int y1 = std::min(on.h - 1, down(on.row(c.y + reach)));
        for (int y = y0; y <= y1; ++y) {
            const double sy = on.top(y), dy = sy - c.y;
            for (int x = x0; x <= x1; ++x) {
                const std::size_t q = at(y * on.w + x);
                const double z = on.z[q], sx = on.left(x), dx = sx - c.x;
                double d = 0, f = 1.5;
                if (on.z[q] > kDeep) {
                    const double n = kFlat * sy + kUp * z - near;
                    const double u = kFlat * z - kUp * sy - l.at.z;
                    d = (dx * dx + n * n + u * u) / r2;
                } else {
                    d = (dx * dx + dy * dy * 3) / r2;
                    f = 0.35 + 1.1 * static_cast<double>(
                                         noise(down(sx) + down(now_ * 40), down(sy) * 2));
                }
                const auto e = static_cast<float>(k * f * (1 / (1 + 2.2 * d) - 0.055));
                if (e > 0) {
                    const auto [r, g, b] = on.seen(q);
                    on.shine(q, e * (0.85F * r + 34), e * (0.52F * g + 15), e * (0.2F * b + 3));
                }
            }
        }
    }
    for (const Spark& s : sparks_) {
        const double u = s.t / s.life, a = 1 - u * u;
        const Seen p = see(s.x), e = see(s.x - s.v * 0.012);
        dab(on, on.column(p.x), on.row(p.y), p.depth + 8, {255, 225 - 130 * u, 130 - 110 * u}, a);
        dab(on, on.column(e.x), on.row(e.y), p.depth + 8, {255, 150 - 70 * u, 40}, a * 0.5);
    }
}

/// The flash itself blinds for a moment.
void ShipBattle::draw_glow(Canvas& on) const {
    for (const Light& l : lights_) {
        const double k =
            l.strength * std::min(1.0, l.t * 90 + 0.3) * std::exp(-l.t / (l.fade * 0.55));
        if (k < 0.02) {
            continue;
        }
        const Seen c = see(l.at);
        const double reach = 2.4 * l.radius;
        for (int y = std::max(0, down(on.row(c.y - reach)));
             y <= std::min(on.h - 1, down(on.row(c.y + reach))); ++y) {
            for (int x = std::max(0, down(on.column(c.x - reach)));
                 x <= std::min(on.w - 1, down(on.column(c.x + reach))); ++x) {
                const double d = std::hypot(on.left(x) - c.x, on.top(y) - c.y) / reach;
                if (d < 1) {
                    const auto e = static_cast<float>(k * (1 - d) * (1 - d) * (1 - d));
                    on.shine(at(y * on.w + x), 190 * e, 150 * e, 85 * e);
                }
            }
        }
    }
}

Picture ShipBattle::draw_water(const Look& look) {
    foam_.fade(std::clamp(now_ - std::exchange(washed_, now_), 0.0, 0.2));
    const auto radius = [](const Ring& r) { return 10 + 62 * r.t * std::sqrt(r.strength); };
    const auto width = [](const Ring& r) { return (5 + 9 * r.t) * std::sqrt(r.strength); };
    Area a;
    if (foam_.nx > 0) {
        constexpr double kCell = Air::kCell;
        a.hold(foam_.x0 * kCell, foam_.y0 * kCell, 0);
        a.hold((foam_.x0 + foam_.nx) * kCell, (foam_.y0 + foam_.ny) * kCell, 0);
    }
    for (const Ring& r : rings_) {
        const Seen s = see({r.x, r.y, sea_});
        const double out = radius(r) + 3 * width(r);
        a.hold(s.x - out, s.y - out / 2, 0);
        a.hold(s.x + out, s.y + out / 2, 0);
    }
    Canvas on = canvas(look, a, water_size_);
    if (on.w == 0) {
        return {};
    }
    // Rings run outwards and tilt the light on the water.
    std::vector<float> tilt(on.px.size());
    for (const Ring& r : rings_) {
        const double high =
            13 * r.strength * std::exp(-r.t * 1.7) * std::min(1.0, r.t * 12);
        if (high < 0.5) {
            continue;
        }
        const Seen s = see({r.x, r.y, sea_});
        const double far = radius(r), wide = width(r), out = far + 3 * wide;
        for (int y = std::max(0, down(on.row(s.y - out / 2)));
             y <= std::min(on.h - 1, down(on.row(s.y + out / 2))); ++y) {
            for (int x = std::max(0, down(on.column(s.x - out)));
                 x <= std::min(on.w - 1, down(on.column(s.x + out))); ++x) {
                const double dx = on.left(x) - s.x, dy = 2 * (on.top(y) - s.y);
                const double d = std::sqrt(dx * dx + dy * dy), u = (d - far) / wide;
                if (std::abs(u) < 3) {
                    tilt[at(y * on.w + x)] -= static_cast<float>(
                        high * u * std::exp(-u * u) * 2.3 *
                        ((-dx * 0.5 + dy * 0.8) / (d + 1) * 0.5 + 0.8));
                }
            }
        }
    }
    const int drift = down(now_ * 5);
    for (int y = 0; y < on.h; ++y) {
        const double sy = on.top(y);
        for (int x = 0; x < on.w; ++x) {
            const std::size_t q = at(y * on.w + x);
            if (const float v = tilt[q]; v > 0) {
                on.shine(q, v, v * 1.05F, v * 1.05F);
            } else if (v < 0) {
                on.lay(q, 0, 0, 0, std::min(0.6F, -v / 90));
            }
            const double sx = on.left(x), f = foam_.amount(sx, sy);
            if (f > 0.02) {
                const double a1 = 0.85 * smooth(0.62 - 0.75 * f, 1.02 - 0.62 * f,
                                                noise(down(sx) + drift, down(sy)));
                on.lay(q, 205, 224, 228, static_cast<float>(a1));
            }
        }
    }
    return on.picture();
}

} // namespace anno::app::ragdoll
