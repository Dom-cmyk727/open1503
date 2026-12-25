// What happens to one ship in a sea battle, and the pictures of it: its cannons flash and smoke,
// what hits it smashes wood out of the hull, and when it is beaten the powder goes up, it breaks in
// two and sinks. Tried out in tools/ship_showcase.
//
// Places are px0 along the game's tile axes from a point the caller picks and keeps, Z up from the
// anchors of the ships; times are seconds.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include <anno/app/hot_air.hpp>
#include <anno/app/shipwreck.hpp>

namespace anno::app::ragdoll {

/// The same man at every zoom group.
using Sailor = std::array<Body, render::kGroups>;

class ShipBattle final : private Water {
  public:
    struct Place {
        double x = 0, y = 0;
        double dir16 = 0;    ///< in the world
        std::size_t act = 0; ///< 1: under sail
    };
    /// One of its cannons goes off.
    struct Fire {
        V3 from, out;
    };
    struct Struck {
        Mark at;
        bool hole; ///< else it only splinters
    };
    /// A ball falls into the sea.
    struct Miss {
        V3 at;
    };
    /// It blows up. It was moving at `drift`, px0 / s.
    struct End {
        V3 drift;
        std::vector<std::shared_ptr<const Sailor>> crew; ///< what its men look like
    };
    struct Event {
        double t;
        std::variant<Fire, Struck, Miss, End> what;
    };

    ShipBattle(std::shared_ptr<const ShipModel> model, std::uint32_t seed, double now, Place place);

    /// Goes on to `until`, when it is at `place`. The events come in order of time.
    void run(double until, const Place& place, std::span<const Event> events);
    /// Holes from another day, or closed again: so many there are then.
    void set_holes(std::size_t count);
    /// Lets go of what it can make again: nothing has been happening for a while.
    void rest() { hull_.rest(); }

    [[nodiscard]] double now() const { return now_; }
    [[nodiscard]] const std::vector<Hole>& holes() const { return hull_.holes(); }
    [[nodiscard]] bool broken() const { return wreck_.has_value(); }
    /// Nothing is moving any more; a wreck has gone down.
    [[nodiscard]] bool quiet() const;

    struct Look {
        std::size_t group = 0;
        std::uint8_t rot = 0; ///< quarters the view is turned by
        V3 anchor;            ///< what the pictures of the battle hang on: a corner of a tile
    };
    struct Pictures {
        Picture water;  ///< rings and foam on the sea
        Picture battle; ///< everything else but the ship itself, unless it is broken
    };
    [[nodiscard]] Pictures paint(const Look& look);
    /// The ship with its holes.
    [[nodiscard]] Picture ship(const Look& look);

  private:
    struct Splinter {
        V3 x, v, along, spin;
        double length;
        std::array<float, 3> rgb;
        double wet, life;
    };
    struct Drop {
        V3 x, v;
        double size, late;
    };
    struct Spark {
        V3 x, v;
        double t, life;
    };
    struct Light {
        V3 at;
        double t, strength, radius, fade;
    };
    struct Ring {
        double x, y, t, strength;
    };
    /// Gas that comes out of a place for a while.
    struct Blast {
        double t, lasts;
        Air* air;
        V3 at;
        double r, grow;
        Air::Gas gas;
        V3 v;
        double burst = 0; ///< > 0: the powder itself, that strong
    };
    /// Burning gas that flies.
    struct Jet {
        double t, lasts;
        V3 at, v;
        double r, heat;
    };
    struct Wound {
        V3 at;
        double t, strength;
    };
    struct Man {
        std::shared_ptr<const Ragdoll> fall;
        std::shared_ptr<const Sailor> body;
        V3 at;
        double t = 0, wet = 0;
    };
    /// White water, in cells of the screen's plane.
    struct Foam {
        int x0 = 0, y0 = 0, nx = 0, ny = 0;
        std::vector<float> f;
        bool hold(int left, int top, int right, int bottom);
        void fade(double dt);
        void raise(int x, int y, float to);
        [[nodiscard]] float amount(double x, double y) const;
    };
    /// A place on the plane of the screen, and how near it is.
    struct Seen {
        double x, y, depth;
    };
    /// The part of the screen that is painted, px0.
    struct Area {
        double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
        void hold(double x, double y, double r);
    };

    void splash(V3 at, double strength) override;
    [[nodiscard]] V3 out_of(V3 body) const; ///< the ship's axes to the world
    [[nodiscard]] Seen see(V3 p) const;
    [[nodiscard]] double front(V3 p) const { return dot(p, sight_.front); }
    [[nodiscard]] std::size_t facing(std::uint8_t rot) const;

    void tick(double dt);
    void smoke(double dt);
    void burn(double dt);
    void happen(const Fire& fire);
    void happen(const Struck& hit);
    void happen(const Miss& miss) { splash(miss.at, 1); }
    void happen(const End& end);
    void overboard(const End& end, std::size_t count);
    void puff(Air& air, V3 p, double r, Air::Gas gas, V3 v = {});
    void wash(V3 at, double r, double strength);
    void splinter(V3 at, V3 out, int count, double power, std::span<const std::uint32_t> wood,
                  double spread = 0.8);
    void ember(V3 at, int count, double power);
    void look_from(std::uint8_t rot);

    [[nodiscard]] Area area() const;
    [[nodiscard]] Canvas canvas(const Look& look, const Area& area, std::array<int, 2>& size) const;
    void draw_ship(Canvas& on, const Look& look);
    void draw_parts(Canvas& on, const Look& look, std::span<const Chunk* const> parts, bool whole);
    void draw_man(Canvas& on, const Look& look, const Man& man) const;
    void draw_small(Canvas& on) const;
    void draw_light(Canvas& on) const;
    void draw_glow(Canvas& on) const;
    [[nodiscard]] Picture draw_water(const Look& look);

    Hull hull_;
    Dice dice_;
    double sea_ = 0; ///< Z of the water
    double now_ = 0;
    Place place_;
    Sight sight_ = sight(0);
    std::uint8_t rot_ = 0;
    bool blind_ = false; ///< so much time passes at once that there is no gas to be seen of it

    Air guns_, smoke_;
    double gun_side_ = 0; ///< px0 the smoke of its cannons is nearer than its middle
    Foam foam_;
    std::vector<Splinter> splinters_;
    std::vector<Drop> drops_;
    std::vector<Spark> sparks_;
    std::vector<Light> lights_;
    std::vector<Ring> rings_;
    std::vector<Blast> blasts_;
    std::vector<Jet> jets_;
    std::vector<Wound> wounds_;
    std::vector<Man> men_;
    std::vector<Chunk> loose_;
    std::optional<Wreck> wreck_;
    double broken_for_ = 0; ///< seconds
    double washed_ = 0;     ///< when the water was last painted
    std::array<int, 2> battle_size_{}, water_size_{}; ///< pixels; they only grow
    std::size_t size_group_ = 0;
};

} // namespace anno::app::ragdoll
