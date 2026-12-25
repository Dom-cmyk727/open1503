// Blood and gore for the ragdolls (ragdoll.hpp): an option of its own that leaves the fall itself
// untouched. All of it is worked out from a finished fall: the limbs that come off (a blade cuts
// off one, a cannonball tears off one to three, a shot none) and how they fly, every drop and where
// it lands, the smears of a wound that drags over the ground, and the pools. Units and axes are
// those of ragdoll.hpp. Ported from tools/ragdoll_showcase, where it was tuned.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include <anno/app/ragdoll.hpp>

namespace anno::app::ragdoll {

/// How long the blood stays on the ground after the hit, the last of it soaking away, in ms.
inline constexpr std::uint64_t kBloodMs = 20000, kSoakMs = 9000;

class Gore {
  public:
    /// All the blood of `fall`, made with the same `seed`. `body`, his at zoom group 0, shows where
    /// the wound is.
    Gore(const Ragdoll& fall, const Body& body, Hit hit, std::uint32_t seed);

    /// What `body` comes apart into: the rest of him, then one piece for each of `limbs`. The cuts
    /// are closed with flesh and bone.
    [[nodiscard]] std::vector<Body> pieces(const Body& body) const;
    /// The colours of a piece `t` seconds after the hit, for photograph(): the blood spreads.
    [[nodiscard]] std::vector<std::uint32_t> colours(const Body& piece, double t) const;

    /// A drop or a scrap: where it is, where its other end is, how thick it is and its colour.
    struct Fleck {
        V3 at, tail;
        double radius = 0;
        std::uint32_t rgba = 0;
    };
    /// Appends what is in the air `ms` after the hit, and the scraps on the ground.
    void flying(double ms, std::vector<Fleck>& out) const;

    /// They fly, bounce and come to rest by themselves.
    std::vector<std::shared_ptr<const Fall>> limbs;

    /// A blot on the ground that appears at `t` seconds: an ellipse, `a` by `b`, with a wild edge.
    struct Blot {
        double t = 0, x = 0, y = 0;
        double a = 0, b = 0, turn = 0;
        double thick = 0, wild = 0;
    };
    std::vector<Blot> stains; ///< in the order they appear
    std::vector<Blot> pools;  ///< these spread

  private:
    /// Where a limb came off.
    struct Cut {
        std::size_t limb = 0; ///< in the table of all that can
        double along = 0;     ///< how far down its first bone
        V3 at, out;           ///< body axes; `out` points away from the body
    };
    struct Wound {
        std::size_t piece = 0; ///< 0 = his body, then the limbs
        std::uint8_t part = 0;
        V3 at, out;                ///< body axes
        double flow = 0, pool = 0; ///< its share of what drips and of what collects
    };
    /// A flight and where it ends.
    struct Hop {
        double t = 0, end = 0;
        V3 from, speed, lands;
        double down = 0; ///< how fast it comes down
    };
    struct Drop {
        Hop hop;
        double radius = 0;
    };
    struct Scrap {
        std::array<Hop, 2> hops;
        double radius = 0, turn = 0;
        std::uint32_t rgba = 0;
    };

    [[nodiscard]] V3 round(double n = 1);
    [[nodiscard]] double some(double lo, double hi) { return lo + (hi - lo) * dice_(); }
    void pick(const Ragdoll& fall, const Rig& rig, V3 blow);
    void pierce(const Ragdoll& fall, const Body& body, V3 blow);
    [[nodiscard]] Hop hop(double t, V3 from, V3 speed) const;
    void stain(const Blot& blot);
    void drip(double t, V3 from, V3 speed, double radius);
    void scrap(V3 from, V3 speed, const Body& body);
    void bleed(const Wound& wound, const Fall& fall);

    std::shared_ptr<const Ground> ground_;
    Hit hit_;
    Dice dice_; ///< never the fall's own
    double seed_, end_;
    std::vector<Cut> cuts_;
    std::vector<Wound> wounds_;
    std::vector<Drop> drops_;
    std::vector<Scrap> scraps_;
};

/// The blood on the ground as one view shows it at one zoom group. It goes on step by step.
class Puddle {
  public:
    Puddle(std::shared_ptr<const Gore> gore, std::shared_ptr<const Ground> ground, std::uint8_t rot,
           std::size_t group);

    /// A tile of the picture; all of them hang on the spot where the soldier stood.
    struct Tile {
        std::size_t number = 0;
        Picture picture;
        double height = 0; ///< of the ground in its middle, px0
    };
    /// Goes on to `t` seconds after the hit. Returns the tiles that look different now.
    [[nodiscard]] std::vector<Tile> flow(double t);
    /// Nothing changes after this many seconds.
    [[nodiscard]] static double end(const Gore& gore);

  private:
    struct Spread {
        const Gore::Blot* blot;
        struct Pixel {
            std::uint32_t at;
            float edge, off; ///< how far from the middle the blot goes that way, and this pixel is
        };
        std::vector<Pixel> pixels;
    };
    struct Box {
        int x0, y0, x1, y1;
    };
    struct Patch {
        bool changed = false; ///< since it was last looked at
        bool behind = false;  ///< the picture is a little out of date
        std::shared_ptr<const render::Rgba> shown;
    };

    [[nodiscard]] std::array<double, 2> spot(double x, double y) const;
    template <class Each> Box reach(const Gore::Blot& blot, bool fine, Each&& each) const;
    void touch(const Box& box);
    void soak(const Gore::Blot& stain);
    void spread(double t);
    [[nodiscard]] std::shared_ptr<const render::Rgba> print(std::size_t tile) const;

    std::shared_ptr<const Gore> gore_;
    std::shared_ptr<const Ground> ground_;
    Sight sight_;
    double scale_;
    double end_, last_ = -1;
    int ax_ = 0, ay_ = 0, w_ = 0, h_ = 0, across_ = 0; ///< `across_` tiles in a row
    std::vector<float> thick_, pooled_;
    std::size_t next_ = 0; ///< stain
    std::vector<Spread> spreads_;
    std::vector<Patch> patches_;
};

} // namespace anno::app::ragdoll
