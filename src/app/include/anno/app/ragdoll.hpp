// Ragdolls out of the game's own pictures. Every frame of a soldier exists from 8 sides, drawn by
// one camera. carve() cuts the 3D body that explains the 8 pictures of the frame he is hit in,
// colours it from them and finds its limbs, Ragdoll lets the limbs fall, and photograph() takes the
// game's camera and sun to the result. So the first picture of a fall is the game's own, and all
// that follow show the same soldier. Ported from tools/ragdoll_showcase, where it was tuned.
//
// Units: px0 = pixels of zoom group 0; a tile is kTilePx of them long. Body axes: x forward, y
// left, z up, from the ground point the pictures stand on. World axes: the game's tile axes, from
// the spot where the soldier stood.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <anno/render/iso.hpp>

namespace anno::app::ragdoll {

inline constexpr double kTilePx = 59.396969619669989; // 84 / sqrt 2
/// How much of a height over the ground is seen on the screen: the camera looks down at 30 degrees.
inline constexpr double kUp = 0.86602540378443865;
inline constexpr double kFlat = 0.5;            ///< and of a way over it towards the viewer
inline constexpr double kGravity = 430.0;       // px0 / s2: the fall of the original death pictures
inline constexpr double kPoseMs = 1000.0 / 120; // a pose is kept this often
inline constexpr std::size_t kPosesPerPicture = 4; // pictures change at 30 Hz, places every frame

struct V3 {
    double x = 0, y = 0, z = 0;
};
constexpr V3 operator+(V3 a, V3 b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}
constexpr V3 operator-(V3 a, V3 b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}
constexpr V3 operator*(V3 a, double s) {
    return {a.x * s, a.y * s, a.z * s};
}
constexpr double dot(V3 a, V3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
constexpr V3 cross(V3 a, V3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
constexpr V3 mix(V3 a, V3 b, double u) {
    return a + (b - a) * u;
}
double length(V3 a);
V3 unit(V3 a);

using M3 = std::array<double, 9>; // rows
inline constexpr M3 kUnturned{1, 0, 0, 0, 1, 0, 0, 0, 1};
M3 operator*(const M3& a, const M3& b);
V3 operator*(const M3& m, V3 v);
M3 transpose(const M3& m);
/// The shortest turn from unit vector `a` to `b`.
M3 between(V3 a, V3 b);

/// The dice of one soldier: the same seed always falls the same way.
class Dice {
  public:
    explicit Dice(std::uint32_t seed) : a_(seed * 2654435761U) {}
    /// 0 .. 1
    double operator()();

  private:
    std::uint32_t a_;
};

enum Part : std::uint8_t {
    kHead,
    kChest,
    kHips,
    kArmL,
    kArmR,
    kForeL,
    kForeR,
    kThighL,
    kThighR,
    kShinL,
    kShinR,
    kWeapon,
    kParts
};
/// The points the physics moves; the last two are the ends of the weapon.
enum Joint : std::uint8_t {
    jHead,
    jNeck,
    jShoulderL,
    jShoulderR,
    jHipL,
    jHipR,
    jElbowL,
    jElbowR,
    jHandL,
    jHandR,
    jKneeL,
    jKneeR,
    jFootL,
    jFootR,
    jWeaponA,
    jWeaponB,
    kJoints
};

/// How thick the joints are, px0.
inline constexpr std::array<double, kJoints> kRadius{4.6, 3.6, 4,   4,   4.4, 4.4, 2.2, 2.2,
                                                     1.8, 1.8, 2.6, 2.6, 2.2, 2.2, .9,  .9};

/// A picture and the pixel of it that lies on the ground point.
struct Picture {
    std::shared_ptr<const render::Rgba> image;
    int ax = 0, ay = 0;
};
/// One frame of a soldier at one zoom group from all 8 sides.
using Sides = std::array<Picture, 8>;

/// The joints in the frame he is hit in: px0, body axes.
struct Rig {
    static constexpr double kTall = 50; ///< sole to crown without the hat
    std::array<V3, kJoints> joint{};
    bool armed = false; ///< there is a weapon, and its joints are set
};

/// A coloured spot of a body. `share` of it moves with the neighbouring part `other`.
struct Spot {
    V3 at;                      ///< px0, body axes
    std::array<float, 3> out{}; ///< which way the surface looks
    float lit = 1;              ///< the light it was painted in
    float share = 0;
    float wet = 9;          ///< 0 = at a wound, 1 = where the blood ends on the clothes
    std::uint32_t rgba = 0; ///< red in the lowest byte
    std::uint8_t part = 0, other = 0;
    bool dark = false; ///< casts a shadow
};

struct Body {
    std::size_t group = 0;
    double dx = 0, dy = 0; ///< the artists' anchors are this many pixels off
    Rig rig;
    std::vector<Spot> spots;
};

/// The body of a soldier of figure `kind` in the frame `sides` at zoom `group`. `ref` is the side
/// on the screen: its picture and its `shadow` are what photograph() reproduces. `like`, the body
/// of group 0, hands its skeleton to the other groups. Nothing if the pictures show no body.
[[nodiscard]] std::optional<Body> carve(const Sides& sides, const Picture& shadow,
                                        std::uint32_t kind, std::size_t group, std::size_t ref,
                                        const Body* like = nullptr);

/// What there is on a tile. What falls stays on the open ones; blood gets under the plants, too.
enum class Land : std::uint8_t { Open, Plants, Closed };

/// The land around the soldier: px0 above the spot where he stood. Level and open unless surveyed.
class Ground {
  public:
    Ground() = default;
    /// `reach` tiles each way around the place (x, y): `height` of a place in px0, `land` on a
    /// tile.
    Ground(double x, double y, int reach, const std::function<double(double, double)>& height,
           const std::function<Land(int, int)>& land);

    [[nodiscard]] double height(double x, double y) const;
    /// How much it rises per px0 along x and y.
    [[nodiscard]] std::array<double, 2> slope(double x, double y) const;
    [[nodiscard]] Land land(double x, double y) const;
    [[nodiscard]] bool open(double x, double y) const { return land(x, y) == Land::Open; }
    [[nodiscard]] bool level() const { return tiles_.empty(); }

  private:
    struct Tile {
        std::array<double, 5> h{}; ///< corners (0, 0), (1, 0), (0, 1), (1, 1) and the middle
        Land land = Land::Open;
    };
    struct Place {
        const Tile* tile;
        double s, t;
    };
    [[nodiscard]] Place find(double x, double y) const;

    double x_ = 0, y_ = 0; ///< px0 from the first tile's corner to the spot
    int across_ = 0;
    std::vector<Tile> tiles_; ///< empty = level and open
};

struct Pose {
    std::array<M3, kParts> turn{};  ///< body axes to world axes
    std::array<V3, kParts> shift{}; ///< added after the turn
    V3 root;                        ///< the hips
    double t = 0;                   ///< seconds since the hit
    std::array<V3, kJoints> joint{};

    [[nodiscard]] V3 where(std::uint8_t part, V3 q) const { return turn[part] * q + shift[part]; }
};

/// Something that falls. It has run to its end when it is made: a pose every kPoseMs until it lies.
class Fall {
  public:
    virtual ~Fall() = default;

    /// What to show `ms` after the hit: a pose, and how far it has slid on since.
    struct Shown {
        std::size_t pose = 0;
        V3 slide;
    };
    [[nodiscard]] Shown shown(double ms) const;
    /// The ground point the picture of a pose hangs on: moved along with the hips.
    [[nodiscard]] V3 place(const Pose& pose) const;

    std::shared_ptr<const Ground> ground;
    std::vector<Pose> poses;
    M3 turn_body = kUnturned; ///< body axes to world axes
    std::vector<V3> rest;     ///< the joints before the hit, in world axes
    V3 at;                    ///< what the first pose hangs on

  protected:
    explicit Fall(std::shared_ptr<const Ground> g) : ground(std::move(g)) {}
    Fall(const Fall&) = default;
    Fall(Fall&&) = default;
    Fall& operator=(const Fall&) = default;
    Fall& operator=(Fall&&) = default;

    /// Takes its place at `rest`, joints as thick as `radius`.
    void begin(std::span<const double> radius);
    void run();
    virtual void step(double dt) = 0;
    /// Keeps the present positions as a pose.
    virtual void keep() = 0;
    /// The ground stops the joints; gives the new speeds after a step from `old`.
    void land(const std::vector<V3>& old, double dt);
    /// Time goes on. At rest once nothing has moved a pixel for a while.
    void tick(double dt);

    std::vector<V3> p_, v_; ///< the joints and their speeds, px0 (/ s)
    double bounce_ = 0, time_ = 0;

  private:
    std::vector<double> radius_, sunk_;
    std::vector<V3> still_;
    double quiet_ = 0;
    bool done_ = false;
};

enum class Hit : std::uint8_t { Melee, Ranged, Cannon };

class Ragdoll final : public Fall {
  public:
    /// The fall of a soldier who looks in `dir16` and is hit along `dir` (world axes). It is run
    /// ahead of time and the push corrected until the throw is right for its class: a lunging
    /// soldier who would topple into the blow still falls away from it, and a melee blow always
    /// throws least and a cannon furthest.
    [[nodiscard]] static Ragdoll aim(const Rig& rig, std::uint8_t dir16, Hit hit, V3 dir,
                                     std::uint32_t seed, std::shared_ptr<const Ground> ground);

    /// How far the hips have travelled along the blow, in tiles.
    [[nodiscard]] double thrown() const;

    V3 dir;                         ///< of the blow, over the ground
    double wound = 0;               ///< how high it hit, px0
    std::optional<Joint> held_by{}; ///< the hand that keeps the weapon for a moment after the hit

    Ragdoll(const Rig& rig, std::uint8_t dir16, Hit hit, V3 blow, std::uint32_t seed,
            std::shared_ptr<const Ground> ground, double gain, double up = 0);

  private:
    struct Link {
        std::size_t i, j;
        double lo, hi, k, open;
    };
    struct Leg {
        double bend, back;
    };

    void step(double dt) override;
    void keep() override;
    void stiffen(double dt);
    void bend_right();
    void hold_weapon();
    void damp(double dt);

    double tone_ = 0, grip_ = 0;
    std::vector<Link> links_;
    std::size_t hand_ = kJoints; ///< it holds the weapon at `along_` of its length, `gap_` px0 off
    double along_ = 0, gap_ = 0;
    std::optional<std::array<Leg, 2>> legs_;
    V3 rest_mid_;
    M3 stance_ = kUnturned;
    V3 weapon_dir_;
    M3 weapon_turn_ = kUnturned;
};

struct Photo {
    Picture body, shadow;
};
/// `body` in `pose` as the game's camera sees it with the view turned by `rot` quarters, hung on
/// `place` (Fall::place). `colours` replaces those of the spots.
[[nodiscard]] Photo photograph(const Body& body, const Pose& pose, V3 place, const Ground& ground,
                               std::uint8_t rot, std::span<const std::uint32_t> colours = {});

inline constexpr double kAmbient = 1.2;
/// The light on a surface that looks to the screen's right, towards the viewer and up by this much.
[[nodiscard]] double lamp(double right, double front, double up);

/// Over the ground to the right of the screen and towards the viewer, in world axes, with the view
/// turned by `rot` quarters.
struct Sight {
    V3 right, front;
};
[[nodiscard]] Sight sight(std::uint8_t rot);
/// px0 per pixel of a zoom group.
[[nodiscard]] double per_px(std::size_t group);

} // namespace anno::app::ragdoll
