// The sea battles on the screen: what the simulation tells about shots and beaten ships becomes
// balls that fly from one ship to the other, holes in the hull, and wrecks that go down
// (ship_battle.hpp). Only pictures: the simulation knows nothing of it.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <anno/app/fallen.hpp>
#include <anno/app/ship_battle.hpp>

namespace anno::app {

class SeaFight {
  public:
    using View = Fallen::View;
    /// Fetch pictures. Nothing while they are still being read; `never` is set if there are none.
    struct Art {
        std::function<std::optional<ragdoll::ShipArt>(std::uint32_t kind, std::uint8_t colour,
                                                      bool& never)>
            ship;
        std::function<std::optional<FrameSides>(std::uint8_t colour, bool& never)> sailor;
    };
    struct Ball {
        struct At {
            float x, y; ///< view tiles
            float up;   ///< pixels of zoom group 0 over the sea
        };
        At now, before;
        std::uint64_t ms; ///< since it was fired
    };

    SeaFight();
    ~SeaFight();
    SeaFight(const SeaFight&) = delete;
    SeaFight& operator=(const SeaFight&) = delete;

    /// Without it everything is drawn as before. Returns whether that is new.
    bool set(bool on);
    void clear();

    /// Shots and beaten ships. False: it is not between ships that were seen lately. A tower's shot
    /// at a ship is drawn as ever, but for where it hits.
    bool report(const sim::CombatVfxEvent& event);

    // For every picture of the game, in this order:
    void update(const View& view);
    /// A ship that is about to be drawn, looking in `dir16` of the view: shows its damage.
    void dress(render::UnitSprite& sprite, const LiveFigureSnapshot& ship, std::uint8_t dir16,
               bool sails, const View& view);
    /// Ships the simulation has taken away and that have not blown up yet.
    void append_ships(std::vector<render::UnitSprite>& out, const View& view);
    void append(std::vector<render::UnitSprite>& out, const View& view, const Art& art);
    [[nodiscard]] std::vector<Ball> balls(const View& view) const;

  private:
    struct Stage;
    /// The last pictures of a battle, and what they show.
    struct Shown {
        double now = 0;
        ragdoll::ShipBattle::Look look;
        float x = 0, y = 0; ///< the view tile they hang on
        ragdoll::ShipBattle::Pictures pictures;
        ragdoll::Picture ship; ///< with its damage; none if it has none
        double dir16 = 0;      ///< of `ship`
        std::size_t act = 0;
        std::vector<ragdoll::Hole> holes;
        bool broken = false, quiet = true;
        std::uint32_t revision = 0;
    };
    struct Yard {
        std::shared_ptr<const ragdoll::ShipModel> ship; ///< none: its pictures do not do
        std::shared_ptr<const ragdoll::Sailor> sailor;
    };
    struct Building {
        std::future<Yard> job;
        std::optional<Yard> yard;
        std::uint64_t used_ms = 0;
    };
    /// A ship as it was last drawn.
    struct Seen {
        std::uint32_t kind = 0, hp = 0, max_hp = 0;
        std::uint8_t colour = 0;
        ragdoll::ShipBattle::Place place; ///< px0 from the corner of the world
        ragdoll::V3 v;                    ///< px0 / s
        std::uint64_t ms = 0;
        render::UnitSprite sprite;            ///< without damage
        std::optional<std::uint64_t> sunk_ms; ///< says the simulation
    };
    struct Fight {
        std::shared_ptr<const ragdoll::ShipModel> model;
        std::shared_ptr<const ragdoll::Sailor> sailor;
        std::shared_ptr<Stage> stage; ///< belongs to the job while one is `working`
        std::future<void> job;
        bool working = false;
        Shown shown;
        std::vector<ragdoll::ShipBattle::Event> events; ///< for the next job
        std::size_t holes = 0;                          ///< when all of that has happened
        bool patch = false; ///< the next job is to bring it to `holes` without a shot
        std::uint32_t seat = 0;
        std::optional<double> ends; ///< when it blows up, s
        bool ended = false, rested = false;
        std::uint64_t busy_ms = 0; ///< when there was last something to do
    };
    struct Pending {
        sim::CombatVfxEvent event;
        sim::FigureId at;
        std::optional<sim::FigureId> from; ///< none: a tower
        std::uint64_t ms = 0;
        std::uint32_t hp = 0; ///< of `at` before
        bool gone = false; ///< a beaten ship: `at` is the one that is missing since
    };
    struct Shot {
        std::optional<sim::FigureId> from; ///< none: a tower, that draws its own
        sim::FigureId at;
        double start = 0, flight = 0; ///< s
        double along = 0;             ///< px0 from the middle of the ship: which gun
        bool misses = false;
        ragdoll::V3 a, b; ///< where it leaves, and where it falls into the sea
        std::optional<ragdoll::Mark> mark;
    };

    [[nodiscard]] std::optional<sim::FigureId> find(sim::FixedPos at) const;
    /// Nothing while it is being built.
    const Yard* yard(const Seen& seen, const View& view, const Art& art);
    /// The fight of a ship. A new one begins with the damage that goes with `hp`.
    Fight& fight(sim::FigureId id, std::uint32_t hp, const Yard& yard, const View& view);
    /// Has what was reported happen. False if it has to wait for a yard.
    bool resolve(const Pending& pending, const View& view, const Art& art);
    /// Fires what is due, and lets it strike.
    void fly(const View& view);
    [[nodiscard]] ragdoll::V3 where(const Shot& shot, double t) const;
    void show_damage(render::UnitSprite& sprite, sim::FigureId id, const View& view) const;
    static void start(Fight& fight, const Seen& seen, const View& view);
    static void finish(Fight& fight, bool wait);
    void tidy(const View& view);

    bool on_ = true;
    std::map<sim::FigureId, Seen> seen_;
    std::map<sim::FigureId, Fight> fights_; ///< of ships that are in `seen_`
    std::map<std::pair<std::uint32_t, std::uint8_t>, Building> yards_;
    std::vector<Pending> pending_;
    std::vector<Shot> shots_;
    ragdoll::Dice dice_{1503};
    std::uint32_t seats_ = 0;
    // Of the last picture:
    std::uint64_t last_ms_ = 0;
    std::size_t group_ = 0;
    std::uint8_t rot_ = 0;
};

} // namespace anno::app
