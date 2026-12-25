// The soldiers killed in battle. The simulation counts a hit the moment somebody strikes or shoots;
// the picture shows it when the blade or the shot arrives. Until then the victim goes on as he was,
// and then he falls as a ragdoll (ragdoll.hpp) and bleeds (gore.hpp) if the player wants to see it.
// Only pictures: the simulation knows nothing of it.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include <anno/app/ragdoll.hpp>
#include <anno/render/scene.hpp>
#include <anno/sim/ids.hpp>
#include <anno/sim/tick.hpp>

namespace anno::sim {
class World;
}

namespace anno::app {

enum class FigureAction : std::uint8_t;
struct LiveFigureSnapshot;

/// An arrow is drawn to leave the bow this long after the simulation counted the hit, and to fly
/// for so long, in ms of the game's clock.
inline constexpr std::uint64_t kBowDrawMs = 240, kArrowFlightMs = 380;
/// How long a cannonball is drawn to fly over that many tiles.
[[nodiscard]] std::uint64_t ball_flight_ms(double tiles);

/// One frame of a soldier from all 8 sides at every zoom group, with the shadow he casts there on
/// the screen.
struct FrameSides {
    std::array<ragdoll::Sides, render::kGroups> sides;
    std::array<ragdoll::Picture, render::kGroups> shadow;
};

class Fallen {
  public:
    /// The picture of the game that is being made.
    struct View {
        const render::Scene* scene = nullptr;
        const sim::World* world = nullptr;
        std::uint8_t rot = 0;
        std::uint64_t ms = 0;                     ///< the game's clock
        std::optional<std::array<double, 4>> box; ///< the view tiles it shows; unset: all
        bool wait = true; ///< for the ragdolls to be made, instead of having it done on the side
        std::size_t group = 0; ///< the zoom group it is made for
    };
    /// What a figure is doing, and for how long already.
    struct Act {
        FigureAction action{};
        std::uint8_t dir16 = 0; ///< in the world
        std::uint64_t ms = 0;
    };
    /// Fetches the frame that an act has come to. Nothing while it is still being read; `never` is
    /// set if it cannot be.
    using Frames = std::function<std::optional<FrameSides>(std::uint32_t kind, std::uint8_t colour,
                                                           const Act& act, bool& never)>;

    Fallen();
    ~Fallen();
    Fallen(const Fallen&) = delete;
    Fallen& operator=(const Fallen&) = delete;

    /// Without ragdolls everybody dies the way the original draws it, and nobody bleeds. Returns
    /// whether that is new.
    bool set(bool ragdolls, bool blood);
    void clear();

    /// A kill (CombatVfxKind::KilledBy...) counted at `ms` of the game's clock.
    void report(const sim::CombatVfxEvent& kill, std::uint64_t ms);
    /// Prepares what the next picture needs. `now_ms` is the clock the animations run by.
    void update(const View& view, std::uint64_t now_ms, const Frames& frames);
    /// How `figure` is to be drawn: a victim lives on until the blow lands, and the blade of his
    /// killer comes down on that moment. Nothing: as the simulation says.
    [[nodiscard]] std::optional<Act> act(const LiveFigureSnapshot& figure, std::uint64_t ms) const;
    /// Whether append() draws the dead `id`, or he is not to be seen yet.
    [[nodiscard]] bool fell(sim::FigureId id) const;
    void append(std::vector<render::UnitSprite>& out, const View& view);

  private:
    struct Making;
    struct Film;
    /// The body, what is left of it, or a limb.
    struct Piece {
        std::array<ragdoll::Photo, render::kGroups> photos;
        std::size_t pose = 0; ///< in which it was pictured
        std::uint32_t revision = 0;
    };
    /// Blood on the ground.
    struct Patch {
        ragdoll::Picture picture;
        float height = 0;
        std::uint32_t revision = 0;
    };
    struct Man {
        sim::CombatVfxEvent kill;
        std::uint64_t died_ms = 0;  ///< when the simulation counted the hit
        std::uint64_t lands_ms = 0; ///< when it is drawn to arrive
        // What he was then, known from the first picture after it.
        bool met = false;
        std::uint32_t kind = 0;
        std::uint8_t colour = 0, dir16 = 0;
        FigureAction action{};
        double x = 0, y = 0;      ///< world tiles
        std::int64_t ahead = 0;   ///< how far his animation is ahead of the game's clock
        std::uint64_t due_ms = 0; ///< `lands_ms` as first planned: the frame he is hit in
        // How his fall is coming along.
        float z = 0;            ///< HEIGHT of the ground he stood on
        std::uint32_t seat = 0; ///< tells his pictures from those of the others
        bool seen = false;      ///< he has been on the screen since
        bool late = false;      ///< the blow has landed and he still stands there
        bool absent = false;    ///< the blow had landed before he came on the screen
        bool landed = false;
        bool turned = false; ///< `job` makes the first step of the film from another side
        std::shared_ptr<Making> made;
        std::shared_ptr<Film> film;
        std::future<void> job; ///< that makes one of the two
        // What is shown of him now.
        std::vector<Piece> pieces;
        std::array<std::map<std::size_t, Patch>, render::kGroups> ground; ///< by tile
    };
    struct Swing {
        std::uint64_t lands_ms = 0;
        std::uint8_t dir16 = 0;
    };

    void meet(const View& view, std::uint64_t now_ms);
    /// Has the ragdoll made; false if its pictures are not there yet.
    bool start(Man& man, const View& view, const Frames& frames, bool& never);
    /// Keeps the film of a man who has fallen in step with the view. Sets `turned`.
    void follow(Man& man, const View& view);
    /// Takes the pictures that are due from the film.
    void show(Man& man);
    /// Stops what is being made for him.
    void leave(Man& man);
    void append_ground(std::vector<render::UnitSprite>& out, const View& view, const Man& man);
    void append_pieces(std::vector<render::UnitSprite>& out, const View& view, const Man& man,
                       float opacity);
    /// A drop that has come this way in the last moment, `radius` thick: pixels.
    std::optional<render::UnitFrame> drop(double dx, double dy, double radius, std::uint32_t rgba);

    bool ragdolls_ = true, blood_ = false;
    std::map<sim::FigureId, Man> men_;
    std::map<sim::FigureId, Swing> swings_;                      ///< by the killer
    std::vector<std::future<void>> leaving_;                     ///< stopped, and soon done
    std::uint32_t pictures_ = 0;                                 ///< shown so far
    std::unordered_map<std::uint64_t, render::UnitFrame> drops_; ///< by how they look
    std::uint32_t drop_ids_ = 0;
};

} // namespace anno::app
