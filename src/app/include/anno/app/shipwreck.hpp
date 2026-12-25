// Ships that get holes, break in two and sink. Every pixel of a ship's picture carries its distance
// from the camera, so the 16 pictures together are a true model of the ship: ShipModel reads it, Hull
// takes the damage, and wreck() breaks it into bodies that fly, float, flood and go down.
//
// Units and axes are those of ragdoll.hpp: px0, X forward, Y left, Z up from the anchor.
// Tried out in tools/ship_showcase.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <utility>
#include <vector>

#include <anno/app/ragdoll.hpp>
#include <anno/render/iso.hpp>

namespace anno::app::ragdoll {

/// A ship from its 16 sides at every zoom group.
using ShipSides = std::array<std::array<Picture, 16>, render::kGroups>;
/// With the sails furled [0] and set [1].
using ShipArt = std::array<ShipSides, 2>;

/// 0 .. 1, the same for the same numbers.
[[nodiscard]] double hash01(int a, int b = 0, int c = 0);
[[nodiscard]] double smooth(double a, double b, double v);
[[nodiscard]] std::uint32_t pack_rgb(double r, double g, double b);
/// Body axes to world axes for a ship that looks in `dir16` (fractions allowed).
[[nodiscard]] M3 heading(double dir16);
/// To the right of the screen and towards the viewer over the ground, per body X and Y, in the
/// picture `k` of 16.
struct PictureAxes {
    double rx, ry, nx, ny;
};
[[nodiscard]] PictureAxes picture_axes(double k);

class ShipModel {
  public:
    /// All pixels of the 16 pictures at one zoom group as coloured spots; those of picture k are
    /// from[k] .. from[k + 1].
    struct Spots {
        double unit = 1; ///< px0 per pixel
        double ox = 0;   ///< pixels the turning axis lies right of the anchor
        std::array<std::size_t, 17> from{};
        std::vector<std::array<std::int16_t, 3>> at;
        std::vector<std::array<std::int8_t, 3>> out;
        std::vector<std::uint8_t> lit;
        std::vector<std::uint32_t> rgb; ///< red in the lowest byte
        std::array<Picture, 16> pictures;
        /// How far each pixel is from the anchor towards the viewer, px0; NaN = clear.
        std::array<std::vector<float>, 16> depth;

        [[nodiscard]] std::size_t size() const { return rgb.size(); }
        [[nodiscard]] V3 where(std::size_t j) const {
            return {at[j][0] / kFine, at[j][1] / kFine, at[j][2] / kFine};
        }
        [[nodiscard]] V3 normal(std::size_t j) const {
            return {out[j][0] / 127.0, out[j][1] / 127.0, out[j][2] / 127.0};
        }
        [[nodiscard]] double light(std::size_t j) const { return lit[j] / kLit; }
        static constexpr double kFine = 32, kLit = 100;
    };
    /// Across the ship at X: how low and how high the hull reaches, and its sides at the bottom.
    struct Slice {
        double x, lo, hi, a, b;
    };
    struct Mast {
        double x, foot, top;
        std::size_t seen;
    };

    /// Nothing if the pictures are not those of a ship with depths.
    [[nodiscard]] static std::shared_ptr<const ShipModel> make(std::uint32_t kind,
                                                               const ShipArt& art);

    /// Made when first asked for, from any thread.
    [[nodiscard]] const Spots& spots(std::size_t act, std::size_t group) const;
    /// Whether no picture looks into this place.
    [[nodiscard]] bool solid(V3 p) const;
    [[nodiscard]] const Slice& slice(double x) const;
    /// Part of the hull or on it, not of the rigging.
    [[nodiscard]] bool in_hull(V3 p) const;
    [[nodiscard]] bool pole(V3 p) const;

    std::uint32_t kind = 0;
    std::vector<Slice> hull; ///< from the stern to the bow
    double aft = 0, fore = 0;
    double axis = 0;  ///< px0 its turning axis lies right of the anchor on the screen
    double level = 0; ///< where the drawn hull ends
    double beam = 0;
    std::vector<Mast> masts;
    std::vector<V3> guns; ///< the muzzles, on both sides
    /// Pixels around the anchor that hold every picture at a zoom group: left and right, above,
    /// below.
    struct Room {
        int side, up, down;
    };
    std::array<Room, render::kGroups> room{};

  private:
    explicit ShipModel(const ShipArt& art) : art_(art) {}
    void look_inside();
    void find_masts();
    struct Kept {
        std::once_flag once;
        Spots spots;
    };

    ShipArt art_;
    mutable std::array<std::array<Kept, render::kGroups>, 2> kept_;
    int rx_ = 0, ry_ = 0, nx_ = 0, ny_ = 0;
    std::vector<std::uint8_t> solid_;
};

/// Where a shot meets a ship, in body axes, and where it came from.
struct Mark {
    V3 p, n;
};

struct Hole {
    V3 c, n;
    double r = 0;
    std::uint32_t seed = 0;
    std::vector<std::size_t> guns; ///< torn out with it
};

/// A spot of the side that looks along `from` (body axes). The gun deck draws the fire; some shots
/// go into the rigging.
[[nodiscard]] Mark aim(const ShipModel& model, std::size_t act, V3 from, std::span<const Hole> holes,
                       Dice& dice);

/// Coloured spots that move together. The first `own` of them fill the picture on the screen.
struct Pieces {
    std::vector<std::array<float, 3>> at, out;
    std::vector<float> lit;
    std::vector<std::uint32_t> rgb;
    std::size_t own = 0;

    [[nodiscard]] std::size_t size() const { return rgb.size(); }
    void put(V3 p, V3 n, double light, std::uint32_t c);
};

/// The water that a body falls into.
class Water {
  public:
    virtual void splash(V3 at, double strength) = 0;

  protected:
    ~Water() = default;
};

inline constexpr double kBodyStep = 1.0 / 240;

/// Something that moves on its own.
struct Body3 {
    V3 x, v, w;          ///< px0, px0 / s, radians / s, in world axes
    V3 o;                ///< the point of the ship that is at x
    M3 turn = kUnturned; ///< body axes to world axes
    V3 far;              ///< half its size along the body axes
    double level = 0;    ///< of the sea
    double age = 0;

    Body3() = default;
    Body3(const Body3&) = default;
    Body3& operator=(const Body3&) = default;
    virtual ~Body3() = default;
    virtual void step(double dt, Water& sea) = 0;
    /// Whether it is gone for good.
    [[nodiscard]] virtual bool over() const = 0;
    [[nodiscard]] V3 where(V3 p) const { return turn * (p - o) + x; }

  protected:
    void rotate(double dt);
};

/// A loose piece: flies, splashes, floats flat, takes on water and goes down.
struct Loose final : Body3 {
    double wet = 0, soak = 0; ///< seconds: when it fell in, and how long it floats
    bool hot = false;         ///< it burns while it flies
    void step(double dt, Water& sea) override;
    [[nodiscard]] bool over() const override { return x.z < level - 34; }
};

/// One half of a broken hull: floats on its samples, and the water comes in from the break.
struct Half final : Body3 {
    struct Sample {
        V3 r;
        double far;
    };
    std::vector<Sample> samples;
    double slow = 1, list = 0;
    double near = 0, end = 0; ///< body X of the break and of the other end
    bool fore = false, slammed = false;
    /// Once all is set: how much it carries.
    void begin();
    void step(double dt, Water& sea) override;
    [[nodiscard]] bool over() const override { return x.z < level - far.x - 60; }

  private:
    V3 give_;
    double lift_ = 0, drink_ = 0;
};

/// A mast with its yards and sails that still hangs on a half by its foot: leans, falls over and
/// drags along.
struct Falling final : Body3 {
    std::shared_ptr<const Half> half;
    double tall = 0, snaps = 0;
    bool hit = false;
    void step(double dt, Water& sea) override;
    [[nodiscard]] bool over() const override { return half->over(); }
};

struct Chunk {
    Pieces pieces;
    std::shared_ptr<Body3> body;
    double reach = 0; ///< from body->x to its farthest spot, px0
    bool hull = false;
};

/// The ship as it is drawn, with the damage on it.
class Hull {
  public:
    struct View {
        int w = 0, h = 0, ax = 0, ay = 0;
        std::vector<std::uint32_t> px; ///< 0 = clear
        std::vector<float> depth;
        std::vector<std::uint32_t> filled;     ///< pixels that show what lies behind a hole
        std::vector<std::uint8_t> rig, cloth;  ///< for turned()
        std::size_t used = 0;
    };
    explicit Hull(std::shared_ptr<const ShipModel> model) : model_(std::move(model)) {}

    [[nodiscard]] const ShipModel& model() const { return *model_; }
    [[nodiscard]] const std::vector<Hole>& holes() const { return holes_; }
    [[nodiscard]] bool lost(std::size_t gun) const;

    /// Picture `pic` with the damage on it. Through a hole one sees what the other pictures know to
    /// lie behind it, or the dark inside; never the sea, unless there is only air behind.
    const View& view(std::size_t pic, std::size_t group, std::size_t act);
    /// The same as the game draws it, always as large as the model's room. `dir16` between two
    /// pictures: both are turned to where the ship looks, and the one gives way to the other.
    [[nodiscard]] Picture picture(double dir16, std::size_t group, std::size_t act);

    /// Opens a hole of about `r` px0. What it knocks out, thrown from a ship that stands at `place`
    /// turned by `turn` and shows picture `pic`, comes back as flying bodies. Without `out` it has
    /// happened long ago.
    void strike(Mark at, double r, std::size_t pic, std::size_t act, const M3& turn, V3 place,
                double level, Dice& dice, std::vector<Chunk>* out);
    /// Closes the last hole.
    void mend();
    /// Colours of what a shot at `p` knocks off.
    [[nodiscard]] std::vector<std::uint32_t> wood(V3 p, double r, std::size_t pic, std::size_t act);
    /// Forgets the pictures kept for another time.
    void rest();

  private:
    friend struct Breaking;
    struct Skin {
        std::vector<std::uint32_t> rgb;
        std::vector<std::uint8_t> gone;
        std::size_t done = 0;
    };
    Skin& skin(std::size_t act, std::size_t group);
    [[nodiscard]] double depth(const Hole& hole, V3 p) const;
    [[nodiscard]] bool barrel(V3 gun, V3 p, std::uint32_t rgba) const;
    void bore(Skin& skin, const ShipModel::Spots& spots, const Hole& hole) const;
    [[nodiscard]] Picture turned(std::size_t pic, double f, std::size_t group, std::size_t act);

    std::shared_ptr<const ShipModel> model_;
    std::vector<Hole> holes_;
    std::array<std::array<std::unique_ptr<Skin>, render::kGroups>, 2> skins_;
    std::map<std::array<std::size_t, 3>, View> views_;
    std::size_t uses_ = 0;
};

/// What is left of a ship that has blown up.
struct Wreck {
    std::vector<Chunk> parts;
    std::array<std::shared_ptr<Half>, 2> halves; ///< the stern and the bow
    double cut = 0;                              ///< body X of the break
    std::vector<std::uint32_t> wood;
};
/// Breaks the ship in two around body X = `cut`. `place`, `turn` and `pic` as for Hull::strike();
/// the pieces fill exactly the picture that is on the screen. The sea lies at `level`.
[[nodiscard]] Wreck wreck(Hull& hull, double cut, std::size_t pic, std::size_t act, const M3& turn,
                          V3 place, double level, std::uint32_t seed);

} // namespace anno::app::ragdoll
