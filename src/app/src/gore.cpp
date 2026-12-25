// See gore.hpp.
#include <algorithm>
#include <cmath>
#include <numbers>

#include <anno/app/gore.hpp>

namespace anno::app::ragdoll {

namespace {

constexpr double kRound = 2 * std::numbers::pi;

/// The three kinds of hit. The first splash is made of `rays` of drops, up to `speed` px0 / s fast,
/// mostly along the blow (`along`), sideways like a blade (`across`), scattered (`wide`) and up;
/// `flow` = drops per second from the wound afterwards; `soak` = how far the blood spreads over
/// the clothes, `pool` = over the ground (px0); `bits` = scraps of flesh and cloth.
struct Splash {
    int least, most; // limbs that come off
    int rays;
    double speed, along, across, wide, up;
    double flow, soak, pool;
    int bits;
};
constexpr std::array<Splash, 3> kSplashes{{
    {1, 1, 24, 140, .5, 1, .4, 95, 130, 8, 19, 0},
    {0, 0, 18, 240, 1.2, 0, .3, 55, 100, 7, 20, 0},
    {1, 3, 48, 330, .7, 0, .9, 210, 140, 10, 24, 12},
}};
const Splash& splash(Hit hit) {
    return kSplashes[static_cast<std::size_t>(hit)];
}

// Red, green and blue: blood on the ground where it lies thick, what is added where it is thin,
// blood soaked into cloth and skin, drops in the air, flesh and bone.
constexpr V3 kThick{134, 9, 9}, kThin{70, 20, 14}, kCloth{122, 8, 8}, kDrop{166, 15, 12},
    kFlesh{178, 38, 32}, kBone{228, 206, 176};

/// A limb that can come off: its parts and joints from the cut on, how far along the first bone
/// that is, how thick it is there (px0), and how likely.
struct Limb {
    std::size_t parts;
    std::array<std::uint8_t, 2> part;
    std::array<Joint, 3> joint;
    double from, to, thick, melee, cannon;

    [[nodiscard]] bool has(std::uint8_t p) const {
        return p == part[0] || (parts > 1 && p == part[1]);
    }
    [[nodiscard]] bool has(Joint j) const {
        return std::find(joint.begin(), joint.begin() + parts + 1, j) != joint.begin() + parts + 1;
    }
};
constexpr std::array<Limb, 9> kLimbs{{
    {1, {kHead}, {jNeck, jHead}, .3, .45, 5.5, 1.3, .7},
    {2, {kArmL, kForeL}, {jShoulderL, jElbowL, jHandL}, .3, .7, 4, 1.5, 1},
    {1, {kForeL}, {jElbowL, jHandL}, .15, .5, 3.6, 1, .6},
    {2, {kThighL, kShinL}, {jHipL, jKneeL, jFootL}, .4, .8, 5.2, .5, 1.5},
    {1, {kShinL}, {jKneeL, jFootL}, .15, .5, 4.2, .5, 1},
    {2, {kArmR, kForeR}, {jShoulderR, jElbowR, jHandR}, .3, .7, 4, 1.5, 1},
    {1, {kForeR}, {jElbowR, jHandR}, .15, .5, 3.6, 1, .6},
    {2, {kThighR, kShinR}, {jHipR, jKneeR, jFootR}, .4, .8, 5.2, .5, 1.5},
    {1, {kShinR}, {jKneeR, jFootR}, .15, .5, 4.2, .5, 1},
}};

std::uint32_t pack(V3 c) {
    const auto level = [](double v) {
        return static_cast<std::uint32_t>(std::clamp(std::floor(v + 0.5), 0.0, 255.0));
    };
    return 0xff000000U | level(c.z) << 16U | level(c.y) << 8U | level(c.x);
}
V3 unpack(std::uint32_t c) {
    return {static_cast<double>(c & 255U), static_cast<double>(c >> 8U & 255U),
            static_cast<double>(c >> 16U & 255U)};
}
/// Smooth noise over the body, about -1 .. 1.
double ripple(V3 q, double seed) {
    return (std::sin(1.7 * q.x + seed) + std::sin(2.1 * q.y + 2 * seed) +
            std::sin(1.4 * q.z + 3 * seed)) /
           2;
}
/// The colour of cloth or skin under a layer of blood `w` thick.
std::uint32_t stained(std::uint32_t rgba, double w) {
    const V3 c = unpack(rgba);
    const double r = std::exp(-w), o = std::exp(-2.6 * w), own = 1 - std::exp(-1.3 * w);
    return pack({c.x * r + kCloth.x * own, c.y * o + kCloth.y * own, c.z * o + kCloth.z * own});
}

/// Which way `n` of a part points in a pose.
V3 facing(const Pose& pose, std::uint8_t part, V3 n) {
    return pose.turn[part] * n;
}

/// A limb that has come off, its joints from the cut on.
class Severed final : public Fall {
  public:
    Severed(const Ragdoll& fall, const Limb& limb, double along, V3 push, V3 spin)
        : Fall(fall.ground), limb_(limb) {
        const std::size_t count = limb.parts + 1;
        const auto was = [&](std::size_t i) { return fall.rest[limb.joint[i]]; };
        const auto speed = [&](std::size_t i) {
            const Joint j = limb.joint[i];
            return (fall.poses[1].joint[j] - fall.poses[0].joint[j]) * (1 / fall.poses[1].t);
        };
        turn_body = fall.turn_body;
        bounce_ = 0.2;
        std::vector<double> radius{2};
        rest.push_back(mix(was(0), was(1), along));
        for (std::size_t i = 1; i < count; ++i) {
            rest.push_back(was(i));
            radius.push_back(kRadius[limb.joint[i]]);
        }
        begin(radius);
        V3 mid;
        for (const V3 r : rest) {
            mid = mid + r * (1.0 / static_cast<double>(count));
        }
        for (std::size_t i = 0; i < count; ++i) {
            const V3 own = i > 0 ? speed(i) : mix(speed(0), speed(1), along);
            v_.push_back(own * 0.5 + push + cross(spin, rest[i] - mid));
        }
        at = {p_[0].x, p_[0].y, 0};
        for (std::size_t i = 1; i < count; ++i) {
            const double l = length(rest[i] - rest[i - 1]);
            links_.push_back({i - 1, i, l, l});
        }
        if (count > 2) {
            const double whole = links_[0].lo + links_[1].lo, now = length(rest[2] - rest[0]);
            links_.push_back({0, 2, std::min(now, 0.45 * whole), std::max(now, 0.98 * whole)});
        }
        way_ = unit(rest[1] - rest[0]);
        run();
    }

  private:
    struct Link {
        std::size_t i, j;
        double lo, hi;
    };

    void step(double dt) override {
        const std::vector<V3> old = p_;
        for (std::size_t i = 0; i < p_.size(); ++i) {
            v_[i].z -= kGravity * dt;
            p_[i] = p_[i] + v_[i] * dt;
        }
        for (int it = 0; it < 3; ++it) {
            for (const Link& link : links_) {
                const V3 d = p_[link.j] - p_[link.i];
                const double l = std::max(length(d), 1e-6);
                const V3 f = d * ((l - std::clamp(l, link.lo, link.hi)) / l / 2);
                p_[link.i] = p_[link.i] + f;
                p_[link.j] = p_[link.j] - f;
            }
        }
        land(old, dt);
        tick(dt);
    }
    void keep() override {
        Pose pose;
        M3 turn = kUnturned;
        for (std::size_t i = 0; i < limb_.parts; ++i) {
            const V3 now = unit(p_[i + 1] - p_[i]);
            turn = i > 0 ? between(unit(turn * (rest[i + 1] - rest[i])), now) * turn
                         : between(way_, now) * turn_;
            if (i == 0) {
                way_ = now;
                turn_ = turn;
            }
            pose.turn[limb_.part[i]] = turn * turn_body;
            pose.shift[limb_.part[i]] = p_[i] - turn * rest[i];
        }
        pose.root = p_[0];
        pose.t = time_;
        poses.push_back(pose);
    }

    const Limb& limb_;
    std::vector<Link> links_;
    V3 way_; ///< of the first bone in the last pose, and its turn
    M3 turn_ = kUnturned;
};

} // namespace

Gore::Gore(const Ragdoll& fall, const Body& body, Hit hit, std::uint32_t seed)
    : ground_(fall.ground), hit_(hit), dice_(seed + 90210U), seed_(static_cast<double>(seed % 97U)),
      end_(fall.poses.back().t) {
    const Splash& s = splash(hit);
    const bool torn = hit == Hit::Cannon;
    const V3 blow = transpose(fall.turn_body) * fall.dir;
    const double side = dice_() < 0.5 ? -1 : 1;
    const V3 across = cross({0, 0, 1}, fall.dir) * side;

    pick(fall, body.rig, blow);
    for (const Cut& c : cuts_) { // cut off: aside, clear of the body; torn off: anywhere
        const V3 q = fall.turn_body * c.at;
        const double l = std::hypot(q.x, q.y);
        const V3 out = l > 3 ? V3{q.x / l, q.y / l, 0} : across, off = round();
        const double aside = torn ? some(20, 110) : some(45, 80);
        const double along = torn ? some(0, 80) : some(5, 40);
        const double up = torn ? some(50, 230) : some(80, 150);
        const V3 spin = round(torn ? 14 : 9);
        const V3 push = fall.dir * along + (out + (torn ? off : across * 0.3)) * aside;
        limbs.push_back(
            std::make_shared<Severed>(fall, kLimbs[c.limb], c.along, V3{push.x, push.y, up}, spin));
        const std::uint8_t part = kLimbs[c.limb].part[0];
        wounds_.push_back({0, part, c.at, c.out, 1, 1});
        wounds_.push_back({limbs.size(), part, c.at, c.out * -1, 0.35, 0.5});
    }
    if (cuts_.empty()) {
        pierce(fall, body, blow);
    }

    // The first splash: heavy drops stay near, fine ones fly far. A shot splashes where it comes
    // out.
    const std::size_t first = cuts_.empty() ? 1 : 0, count = std::max<std::size_t>(1, cuts_.size());
    for (int i = 0; i < s.rays + s.bits; ++i) {
        const Wound& w = wounds_[first + 2 * (static_cast<std::size_t>(i) % count)];
        const V3 out = round();
        const double ax = across.x * s.across * dice_(), ay = across.y * s.across * dice_();
        (void)dice_(); // the showcase drew a third
        const double x = fall.dir.x * s.along + ax + out.x * s.wide;
        const double y = fall.dir.y * s.along + ay + out.y * s.wide;
        const double l = std::max(std::hypot(x, y), 1e-9);
        const double fast = s.speed * (0.3 + 0.7 * dice_());
        const V3 speed{x / l * fast, y / l * fast, s.up * (dice_() * 1.3 - 0.15)};
        const V3 from = fall.poses[0].where(w.part, w.at) + out * 1.5;
        if (i >= s.rays) {
            scrap(from, speed, body);
            continue;
        }
        const double n = 6 + 6 * dice_();
        for (double k = dice_(); k < n; ++k) {
            const double u = k / n;
            const V3 off = round(9);
            drip(0, from, speed * (0.15 + 0.85 * u) + off,
                 0.2 + 0.8 * (1 - u) * std::pow(dice_(), 1.5));
        }
    }
    for (const Wound& w : wounds_) {
        bleed(w, w.piece > 0 ? *limbs[w.piece - 1] : static_cast<const Fall&>(fall));
    }
    std::ranges::stable_sort(stains, {}, &Blot::t);
}

V3 Gore::round(double n) {
    const double a = dice_() * kRound, z = 2 * dice_() - 1, r = std::sqrt(1 - z * z) * n;
    return {r * std::cos(a), r * std::sin(a), z * n};
}

/// Which limbs come off: likely those near the wound on the side of the blow. The hand that keeps
/// the weapon stays on.
void Gore::pick(const Ragdoll& fall, const Rig& rig, V3 blow) {
    const Splash& s = splash(hit_);
    struct Choice {
        Cut cut;
        double odds;
    };
    std::vector<Choice> left;
    for (std::size_t i = 0; i < kLimbs.size(); ++i) {
        const Limb& limb = kLimbs[i];
        const V3 a = rig.joint[limb.joint[0]], b = rig.joint[limb.joint[1]];
        const double along = some(limb.from, limb.to);
        const V3 at = mix(a, b, along), tilt = round(hit_ == Hit::Cannon ? 0.3 : 0.55);
        const double high = (at.z - fall.wound) / 24;
        const bool holds = fall.held_by && limb.has(*fall.held_by);
        left.push_back({{i, along, at, unit(unit(b - a) + tilt)},
                        holds ? 0
                              : (hit_ == Hit::Melee ? limb.melee : limb.cannon) *
                                    std::exp(-dot(at, blow) / 9 - high * high)});
    }
    for (int n = s.least + static_cast<int>((s.most - s.least + 1) * dice_()); n > 0; --n) {
        double sum = 0;
        for (const Choice& c : left) {
            sum += c.odds;
        }
        double spot = dice_() * sum;
        const auto it =
            std::ranges::find_if(left, [&spot](const Choice& c) { return (spot -= c.odds) < 0; });
        if (it == left.end()) {
            break;
        }
        cuts_.push_back(it->cut);
        const Limb& taken = kLimbs[it->cut.limb];
        std::erase_if(left, [&taken](const Choice& c) {
            const Limb& limb = kLimbs[c.cut.limb];
            return std::any_of(limb.joint.begin(), limb.joint.begin() + limb.parts + 1,
                               [&taken](Joint j) { return taken.has(j); });
        });
    }
}

/// Where a shot goes in and comes out: the skin at the height of the wound, farthest against and
/// along the blow.
void Gore::pierce(const Ragdoll& fall, const Body& body, V3 blow) {
    const auto& j = body.rig.joint;
    const double up = std::clamp((fall.wound / Rig::kTall - 0.5) / 0.29, 0.0, 1.0);
    const V3 mid = mix(mix(j[jHipL], j[jHipR], 0.5), mix(j[jShoulderL], j[jShoulderR], 0.5), up);
    std::array<double, 2> best{-1e9, -1e9};
    std::array<const Spot*, 2> at{&body.spots.front(), &body.spots.front()};
    for (const Spot& spot : body.spots) {
        if (spot.part != kChest && spot.part != kHips) {
            continue;
        }
        const V3 q = spot.at - mid;
        const double d = dot(q, blow), off = 2 * length(q - blow * d);
        for (std::size_t i = 0; i < 2; ++i) {
            if (const double far = (i > 0 ? d : -d) - off; far > best[i]) {
                best[i] = far;
                at[i] = &spot;
            }
        }
    }
    wounds_.push_back({0, at[0]->part, at[0]->at, blow * -1, 0.2, 0.35});
    wounds_.push_back({0, at[1]->part, at[1]->at, blow, 0.8, 1});
}

Gore::Hop Gore::hop(double t, V3 from, V3 speed) const {
    Hop h{t, t, from, speed, from, 0};
    double floor = ground_->height(from.x, from.y);
    for (int it = 0; it < (ground_->level() ? 1 : 4); ++it) { // closer to where it lands each time
        const double deep = std::max(0.0, from.z - floor);
        const double fly =
            (speed.z + std::sqrt(speed.z * speed.z + 2 * kGravity * deep)) / kGravity;
        h.lands = {from.x + speed.x * fly, from.y + speed.y * fly, 0};
        h.lands.z = floor = ground_->height(h.lands.x, h.lands.y);
        h.end = t + fly;
        h.down = kGravity * fly - speed.z;
    }
    return h;
}

void Gore::stain(const Blot& blot) {
    if (ground_->land(blot.x, blot.y) != Land::Closed) { // not on the water or in a wall
        stains.push_back(blot);
    }
}

/// A drop; its stain is longer the flatter it lands.
void Gore::drip(double t, V3 from, V3 speed, double radius) {
    const Hop h = hop(t, from, speed);
    const double b = 1.8 * radius;
    const double flat = std::hypot(1, std::hypot(speed.x, speed.y) / (h.down + 1));
    drops_.push_back({h, radius});
    stain({h.end, h.lands.x, h.lands.y, b * std::min(4.0, flat), b, std::atan2(speed.y, speed.x),
           0.9, 0.15});
}

/// A scrap of flesh, or of the uniform, that bounces once and stays.
void Gore::scrap(V3 from, V3 speed, const Body& body) {
    const Hop one = hop(0, from, speed);
    const Hop two = hop(one.end, one.lands, {0.35 * speed.x, 0.35 * speed.y, 0.3 * one.down});
    const auto bright = [](std::uint32_t c) {
        const V3 v = unpack(c);
        return std::max({v.x, v.y, v.z}) - std::min({v.x, v.y, v.z});
    };
    std::uint32_t cloth = 0; // his coat rather than his boots
    for (int i = 0; i < 4; ++i) {
        const auto at = static_cast<std::size_t>(dice_() * static_cast<double>(body.spots.size()));
        const std::uint32_t c = body.spots[at].rgba;
        cloth = i > 0 && bright(cloth) > bright(c) ? cloth : c;
    }
    const double radius = some(0.6, 1.2), turn = dice_() * kRound;
    const std::uint32_t rgba = dice_() < 0.3 ? stained(cloth, 0.3) : pack(kFlesh * some(0.8, 1.05));
    scraps_.push_back({{one, two}, radius, turn, rgba});
    for (const Hop& h : {one, two}) {
        stain({h.end, h.lands.x, h.lands.y, 2.6, 1.9, std::atan2(speed.y, speed.x), 0.8, 0.3});
    }
}

/// A wound on its way: spurts with every heartbeat, a smear that runs dry where it drags over the
/// ground, a pool where it ends.
void Gore::bleed(const Wound& w, const Fall& fall) {
    const auto& poses = fall.poses;
    const Splash& s = splash(hit_);
    const V3 end = poses.back().where(w.part, w.at);
    double due = 0, slid = 0;
    V3 last = poses[0].where(w.part, w.at);
    for (std::size_t i = 1; i < poses.size(); ++i) {
        const double t = poses[i].t, dt = t - poses[i - 1].t;
        const V3 q = poses[i].where(w.part, w.at), v = (q - last) * (1 / std::max(dt, 1e-3));
        const V3 out = facing(poses[i], w.part, w.out);
        const double pulse = std::max(0.0, std::sin(kRound * t / 0.42)), beat = pulse * pulse;
        for (due += s.flow * w.flow * dt * std::exp(-t / 0.8) * (0.3 + 1.6 * beat); due > 1;
             --due) {
            const double jet = (20 + 95 * beat) * (0.4 + 0.6 * dice_()) * std::exp(-t / 1.2);
            const V3 off = round(14);
            const double from = t - dt * dice_(), thick = dice_();
            drip(from, q, v * 0.7 + out * jet + off, 0.3 + 0.6 * thick * thick);
        }
        const double speed = std::hypot(v.x, v.y);
        if (q.z - ground_->height(q.x, q.y) < 5 && speed > 8) {
            slid += speed * dt;
            stain({t, q.x, q.y, 1.6 + speed * dt, 1.3 + 0.6 * w.flow, std::atan2(v.y, v.x),
                   (0.3 * w.flow + 0.08) * std::exp(-slid / 18), 0.25});
        }
        last = q;
    }
    std::size_t calm = poses.size() - 1;
    while (calm > 1 && length(poses[calm - 1].where(w.part, w.at) - end) < 6) {
        --calm;
    }
    const V3 way = facing(poses.back(), w.part, w.out);
    const double size = s.pool * w.pool * some(0.85, 1.15);
    for (int i = 0; i < 6; ++i) { // round blots that run into each other
        const double a = (i + dice_()) * kRound / 5;
        const double r = i > 0 ? size * some(0.4, 0.75) : 0;
        const double b = size * (i > 0 ? some(0.3, 0.65) : 0.75);
        const double t = poses[calm].t + (i > 0 ? some(0.25, 1.15) : 0);
        const Blot pool{t,
                        end.x + way.x * 3 + r * std::cos(a),
                        end.y + way.y * 3 + r * std::sin(a),
                        b * some(1, 1.3),
                        b,
                        a,
                        1.6,
                        0.12};
        if (ground_->land(pool.x, pool.y) != Land::Closed) {
            pools.push_back(pool);
        }
    }
}

std::vector<Body> Gore::pieces(const Body& body) const {
    const double unit_px = per_px(body.group), soak = splash(hit_).soak;
    const bool torn = hit_ == Hit::Cannon;
    std::vector<Body> out(1 + cuts_.size());
    for (Body& piece : out) {
        piece.group = body.group;
        piece.dx = body.dx;
        piece.dy = body.dy;
        piece.rig = body.rig;
    }
    const auto add = [&](std::size_t k, Spot spot) {
        for (const Wound& w : wounds_) {
            if (w.piece == k) {
                const double off = length(spot.at - w.at) + 1.5 * ripple(spot.at, seed_);
                spot.wet = std::min(
                    spot.wet, static_cast<float>(std::max(0.0, off) /
                                                 (k > 0 || spot.part == kWeapon ? 4.5 : soak)));
            }
        }
        out[k].spots.push_back(spot);
    };
    // How far beyond a cut a spot is; a cannonball leaves it ragged.
    const auto beyond = [&](const Cut& c, V3 q) {
        const double d = dot(q - c.at, c.out);
        return d + (torn ? 1.5 : 0) * ripple(q - c.out * d, seed_);
    };
    for (const Spot& spot : body.spots) {
        std::size_t k = 0;
        for (std::size_t i = 0; i < cuts_.size() && k == 0; ++i) {
            const Limb& limb = kLimbs[cuts_[i].limb];
            if (limb.has(spot.part) &&
                (spot.part != limb.part[0] || beyond(cuts_[i], spot.at) > 0)) {
                k = i + 1;
            }
        }
        Spot kept = spot;
        if (k > 0 && !kLimbs[cuts_[k - 1].limb].has(spot.other)) {
            kept.share = 0;
        }
        add(k, kept);
        for (std::size_t i = 0; i < cuts_.size(); ++i) {
            const Cut& c = cuts_[i];
            const Limb& limb = kLimbs[c.limb];
            if (spot.part != limb.part[0] || std::abs(beyond(c, spot.at)) > 0.8 * unit_px) {
                continue;
            }
            // Flesh and bone, spun from the skin around the cut to the middle.
            const V3 mid = c.at + c.out * dot(spot.at - c.at, c.out);
            const double r = length(spot.at - mid);
            if (r > limb.thick) {
                continue;
            }
            const int steps = static_cast<int>(std::ceil(r / (0.42 * unit_px)));
            for (int h = 0; h < steps; ++h) {
                const double u = static_cast<double>(h) / steps;
                const V3 at = mix(mid, spot.at, u);
                const bool bone = r * u < 0.24 * limb.thick;
                Spot face;
                face.lit = static_cast<float>(kAmbient + 0.45);
                face.part = face.other = spot.part;
                face.rgba =
                    bone ? pack(kBone) : pack(kFlesh * (0.8 + 0.35 * ripple(at * 1.7, seed_ + 5)));
                for (const std::size_t piece : {std::size_t{0}, i + 1}) {
                    const V3 way = c.out * (piece > 0 ? -1 : 1);
                    face.out = {static_cast<float>(way.x), static_cast<float>(way.y),
                                static_cast<float>(way.z)};
                    // Torn bones stick out.
                    face.at = piece == 0 && bone && torn ? at + c.out * 1.6 : at;
                    out[piece].spots.push_back(face);
                }
            }
        }
    }
    return out;
}

std::vector<std::uint32_t> Gore::colours(const Body& piece, double t) const {
    // It has spread as far as it will when the body lies still.
    const double u = 1.15 * (1 - std::exp(-3 * t / end_)) / (1 - std::exp(-3.0));
    std::vector<std::uint32_t> out;
    out.reserve(piece.spots.size());
    for (const Spot& spot : piece.spots) {
        const double w = (u - static_cast<double>(spot.wet)) * 3;
        out.push_back(w > 0 ? stained(spot.rgba, std::min(w, 1.6)) : spot.rgba);
    }
    return out;
}

void Gore::flying(double ms, std::vector<Fleck>& out) const {
    static const std::uint32_t kDropColour = pack(kDrop);
    const double t = ms / 1000;
    const auto on = [](const Hop& h, double at) {
        const double s = at - h.t;
        return h.from + h.speed * s - V3{0, 0, kGravity / 2 * s * s};
    };
    for (const Drop& d : drops_) {
        if (t > d.hop.t && t < d.hop.end) {
            out.push_back(
                {on(d.hop, t), on(d.hop, std::max(d.hop.t, t - 0.012)), d.radius, kDropColour});
        }
    }
    for (const Scrap& s : scraps_) { // tumbling until they lie
        if (t <= 0) {
            break;
        }
        const Hop& h = s.hops[t < s.hops[0].end ? 0 : 1];
        const bool lies = t >= h.end;
        const V3 at = lies ? h.lands + V3{0, 0, s.radius * 0.6} : on(h, t);
        const double a = s.turn + 13 * std::min(t, h.end), l = 2.2 * s.radius;
        const V3 way{l * std::cos(a), l * std::sin(a), lies ? 0 : l * std::sin(2 * a)};
        out.push_back({at, at + way, s.radius, s.rgba});
    }
}

// ---------------------------------------------------------------- the ground

namespace {

constexpr int kPatch = 64;     // pixels a tile is wide and high
constexpr double kSpreads = 7; // a pool grows for so many seconds
constexpr int kSeen = 16;      // a smaller change of a pixel can wait
constexpr double kFilm = 0.06; // thinner blood does not show

} // namespace

double Puddle::end(const Gore& gore) {
    double t = gore.stains.empty() ? 0 : gore.stains.back().t;
    for (const Gore::Blot& p : gore.pools) {
        t = std::max(t, p.t + kSpreads);
    }
    return t;
}

Puddle::Puddle(std::shared_ptr<const Gore> gore, std::shared_ptr<const Ground> ground,
               std::uint8_t rot, std::size_t group)
    : gore_(std::move(gore)), ground_(std::move(ground)), sight_(sight(rot)),
      scale_(1 / per_px(group)), end_(end(*gore_)) {
    double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    for (const auto* list : {&gore_->stains, &gore_->pools}) {
        for (const Gore::Blot& q : *list) {
            const auto [x, y] = spot(q.x, q.y);
            const double r = 1.6 * q.a * scale_ + 2;
            x0 = std::min(x0, x - r);
            y0 = std::min(y0, y - r);
            x1 = std::max(x1, x + r);
            y1 = std::max(y1, y + r);
        }
    }
    ax_ = static_cast<int>(std::ceil(-x0));
    ay_ = static_cast<int>(std::ceil(-y0));
    across_ = (ax_ + static_cast<int>(std::ceil(x1)) + kPatch) / kPatch;
    const int down = (ay_ + static_cast<int>(std::ceil(y1)) + kPatch) / kPatch;
    w_ = across_ * kPatch;
    h_ = down * kPatch;
    const std::size_t n = static_cast<std::size_t>(w_) * static_cast<std::size_t>(h_);
    thick_.resize(n);
    pooled_.resize(n);
    patches_.resize(static_cast<std::size_t>(across_) * static_cast<std::size_t>(down));
    for (const Gore::Blot& pool : gore_->pools) {
        Spread s{&pool, {}};
        reach(pool, false, [&s](std::size_t at, double edge, double far) {
            if (far < edge) {
                s.pixels.push_back({static_cast<std::uint32_t>(at), static_cast<float>(edge),
                                    static_cast<float>(far)});
            }
        });
        spreads_.push_back(std::move(s));
    }
}

/// The pixels from the soldier's spot to a place on the ground.
std::array<double, 2> Puddle::spot(double x, double y) const {
    const V3 q{x, y, 0};
    return {dot(q, sight_.right) * scale_,
            (dot(q, sight_.front) * kFlat - ground_->height(x, y) * kUp) * scale_};
}

/// Every pixel a blot may cover, once or, if `fine`, seen from six spots in it: each(pixel, how far
/// from the middle the blot goes that way, how far away the spot is), 1 = the plain ellipse.
template <class Each> Puddle::Box Puddle::reach(const Gore::Blot& q, bool fine, Each&& each) const {
    static constexpr std::array<std::array<double, 2>, 6> kFine{
        {{-.25, -.33}, {.25, -.33}, {-.25, 0}, {.25, 0}, {-.25, .33}, {.25, .33}}};
    static constexpr std::array<std::array<double, 2>, 1> kOnce{};
    const std::span<const std::array<double, 2>> looks =
        fine ? std::span<const std::array<double, 2>>(kFine) : kOnce;
    const auto [cx, cy] = spot(q.x, q.y);
    // A step over the ground seen on the screen, and back.
    auto [rise_x, rise_y] = ground_->slope(q.x, q.y);
    const V3 r = sight_.right;
    V3 d = sight_.front * kFlat - V3{rise_x, rise_y, 0} * kUp;
    double det = r.x * d.y - r.y * d.x;
    if (std::abs(det) < 0.15) { // hardly to be seen from here
        d = sight_.front * kFlat;
        det = r.x * d.y - r.y * d.x;
    }
    const double back = 1 / (det * scale_);
    const double c = std::cos(q.turn), s = std::sin(q.turn), f = 7 * q.x + 3 * q.y;
    const double far = 1.6 * q.a * scale_ + 1, high = 1.6 * q.a * scale_ * length(d) + 1;
    const Box box{std::max(0, static_cast<int>(std::floor(cx - far)) + ax_),
                  std::max(0, static_cast<int>(std::floor(cy - high)) + ay_),
                  std::min(w_ - 1, static_cast<int>(std::floor(cx + far)) + ax_),
                  std::min(h_ - 1, static_cast<int>(std::floor(cy + high)) + ay_)};
    for (int y = box.y0; y <= box.y1; ++y) {
        for (int x = box.x0; x <= box.x1; ++x) {
            for (const auto& [ox, oy] : looks) {
                const double dx = x - ax_ + 0.5 + ox - cx, dy = y - ay_ + 0.5 + oy - cy;
                const double gx = (d.y * dx - r.y * dy) * back, gy = (r.x * dy - d.x * dx) * back;
                const double u = (gx * c + gy * s) / q.a, v = (gy * c - gx * s) / q.b;
                const double l = std::hypot(u, v);
                double edge = 1; // it only has to be known near it
                if (l < 1 + 1.2 * q.wild && (!fine || l > 0.7 - 1.2 * q.wild)) {
                    const double e = std::atan2(v, u);
                    edge += q.wild * (0.5 * std::sin(2 * e + f) + 0.35 * std::sin(3 * e + 2 * f) +
                                      0.3 * std::sin(5 * e + 3 * f));
                }
                if (l < 1 + 1.2 * q.wild &&
                    (ground_->level() || ground_->land(q.x + gx, q.y + gy) != Land::Closed)) {
                    each(static_cast<std::size_t>(y) * static_cast<std::size_t>(w_) +
                             static_cast<std::size_t>(x),
                         edge, l);
                }
            }
        }
    }
    return box;
}

/// The tiles that show some of these pixels, or their neighbours' shine.
void Puddle::touch(const Box& box) {
    for (int y = std::max(0, box.y0 - 1) / kPatch; y <= std::min(h_ - 1, box.y1 + 1) / kPatch;
         ++y) {
        for (int x = std::max(0, box.x0 - 1) / kPatch; x <= std::min(w_ - 1, box.x1 + 1) / kPatch;
             ++x) {
            patches_[static_cast<std::size_t>(y * across_ + x)].changed = true;
        }
    }
}

void Puddle::soak(const Gore::Blot& q) {
    const double soft = 4 * std::max(1.0, q.b * scale_);
    touch(reach(q, true, [&](std::size_t at, double edge, double far) {
        if (far < edge) {
            thick_[at] += static_cast<float>(q.thick * std::min(1.0, (edge - far) * soft) / 6);
        }
    }));
}

/// The pools as they are at `t`.
void Puddle::spread(double t) {
    std::ranges::fill(pooled_, 0.0F);
    for (const Spread& s : spreads_) {
        if (t <= s.blot->t) {
            continue;
        }
        const double size = std::sqrt(1 - std::exp(-(t - s.blot->t) / 1.2));
        Box box{w_, h_, 0, 0};
        for (const Spread::Pixel& p : s.pixels) {
            const double deep = static_cast<double>(p.edge) - static_cast<double>(p.off) / size;
            if (deep > 0) {
                pooled_[p.at] += static_cast<float>(s.blot->thick * std::min(1.0, deep * 2.2));
                const int x = static_cast<int>(p.at) % w_, y = static_cast<int>(p.at) / w_;
                box = {std::min(box.x0, x), std::min(box.y0, y), std::max(box.x1, x),
                       std::max(box.y1, y)};
            }
        }
        if (box.x0 <= box.x1) {
            touch(box);
        }
    }
}

std::shared_ptr<const render::Rgba> Puddle::print(std::size_t tile) const {
    const int x0 = static_cast<int>(tile) % across_ * kPatch;
    const int y0 = static_cast<int>(tile) / across_ * kPatch;
    const auto wet = [this](int x, int y) {
        if (x < 0 || y < 0 || x >= w_ || y >= h_) {
            return 0.0;
        }
        const std::size_t at = static_cast<std::size_t>(y) * static_cast<std::size_t>(w_) +
                               static_cast<std::size_t>(x);
        return static_cast<double>(thick_[at]) + static_cast<double>(pooled_[at]);
    };
    auto image = std::make_shared<render::Rgba>();
    image->width = image->height = static_cast<std::uint16_t>(kPatch);
    image->pixels.resize(std::size_t{4} * kPatch * kPatch);
    auto* px = image->pixels.data();
    for (int y = y0; y < y0 + kPatch; ++y) {
        for (int x = x0; x < x0 + kPatch; ++x, px += 4) {
            const double h = wet(x, y) - kFilm;
            if (h <= 0) {
                continue;
            }
            // Thin blood is a red tint of the ground, thick blood dark and nearly opaque; its rim
            // shines where it faces the lamp.
            const double thin = std::exp(-0.8 * h);
            const double rim = std::clamp((wet(x - 1, y) - wet(x + 1, y)) * 0.68 +
                                              (wet(x, y - 1) - wet(x, y + 1)) * 0.53,
                                          0.0, 1.0) *
                               std::min(1.0, h) * 38;
            const std::uint32_t c = pack(kThick + kThin * thin + V3{1, 0.6, 0.6} * rim);
            px[0] = static_cast<std::uint8_t>(c);
            px[1] = static_cast<std::uint8_t>(c >> 8U);
            px[2] = static_cast<std::uint8_t>(c >> 16U);
            px[3] = static_cast<std::uint8_t>(255 * 0.88 * (1 - std::exp(-1.7 * h)) + 0.5);
        }
    }
    return image;
}

std::vector<Puddle::Tile> Puddle::flow(double t) {
    for (; next_ < gore_->stains.size() && gore_->stains[next_].t <= t; ++next_) {
        soak(gore_->stains[next_]);
    }
    if (std::ranges::any_of(
            gore_->pools, [&](const Gore::Blot& p) { return t > p.t && last_ < p.t + kSpreads; })) {
        spread(t);
    }
    last_ = t;
    const bool over = t >= end_;
    std::vector<Tile> out;
    for (std::size_t i = 0; i < patches_.size(); ++i) {
        Patch& patch = patches_[i];
        if (!patch.changed && !(over && patch.behind)) {
            continue;
        }
        patch.changed = false;
        auto now = print(i);
        int most = 0;
        for (std::size_t q = 0; q < now->pixels.size(); q += 4) {
            const auto& a = now->pixels;
            const int alpha = a[q + 3], before = patch.shown ? patch.shown->pixels[q + 3] : 0;
            most = std::max(most, std::abs(alpha - before));
            for (std::size_t k = q; k < q + 3 && patch.shown; ++k) {
                most =
                    std::max(most, std::abs(a[k] * alpha - patch.shown->pixels[k] * before) / 255);
            }
        }
        patch.behind = most > 0;
        if (most < (over ? 1 : kSeen)) {
            continue;
        }
        patch.behind = false;
        patch.shown = now;
        const int x0 = static_cast<int>(i) % across_ * kPatch - ax_;
        const int y0 = static_cast<int>(i) / across_ * kPatch - ay_;
        // The ground in the middle of the tile, found from the level spot there.
        const double x = (x0 + kPatch / 2) / scale_;
        V3 at;
        for (int it = 0; it < (ground_->level() ? 0 : 4); ++it) {
            const double near = ((y0 + kPatch / 2) / scale_ + at.z * kUp) / kFlat;
            at = sight_.right * x + sight_.front * near;
            at.z = ground_->height(at.x, at.y);
        }
        out.push_back({i, {std::move(now), -x0, -y0}, at.z});
    }
    return out;
}

} // namespace anno::app::ragdoll
