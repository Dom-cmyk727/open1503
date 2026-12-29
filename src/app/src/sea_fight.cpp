// See sea_fight.hpp.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <thread>

#include <anno/app/figure_layer.hpp>
#include <anno/app/sea_fight.hpp>
#include <anno/render/iso.hpp>

#include "fight_view.hpp"

namespace anno::app {

using ragdoll::kTilePx;
using ragdoll::ShipBattle;
using ragdoll::V3;

namespace {

/// UnitFrameId::figure of the pictures of a battle. Those of a damaged ship keep its own kind, as
/// the sea draws a waterline on ships only, with numbers FigureLayer::decode_anim does not give.
constexpr std::uint32_t kBattle = 0xFFF0u, kDamaged = 1u << 31u;
constexpr std::uint32_t kSailor = 713;
constexpr double kNear = 1.2;              ///< tiles from where a ship is said to be
constexpr std::uint64_t kLatelyMs = 1500;  ///< so long after it was drawn a ship counts as seen
constexpr std::uint64_t kLateMs = 2500;    ///< what could not be drawn until then is not
constexpr std::uint64_t kRestMs = 10000;   ///< without anything to do
constexpr std::uint64_t kSunkMs = 12000;   ///< enough for wreck breakup without lingering ghosts
constexpr std::uint64_t kForgetMs = 600000;
constexpr double kStagger = 0.075;     ///< s between the guns of a broadside
constexpr double kTurnTime = 0.09;     ///< s for a 16th
constexpr double kPictureTime = 0.022; ///< s; at 60 pictures a second every other one is new

double seconds(std::uint64_t ms) {
    return static_cast<double>(ms) / 1000;
}
double to_world(double dir16, std::uint8_t rot) {
    return std::fmod(dir16 - 4 * (rot & 3) + 16, 16.0);
}
V3 on(const ShipBattle::Place& ship, V3 body) {
    return ragdoll::heading(ship.dir16) * body + V3{ship.x, ship.y, 0};
}
bool lost(const std::vector<ragdoll::Hole>& holes, std::size_t gun) {
    return std::ranges::any_of(
        holes, [gun](const auto& h) { return std::ranges::find(h.guns, gun) != h.guns.end(); });
}
/// How many holes a ship has for the hit points it has lost.
std::size_t holes_due(std::uint32_t hp, std::uint32_t max_hp, const ragdoll::ShipModel& model) {
    if (hp >= max_hp) {
        return 0;
    }
    const double lost = 1 - static_cast<double>(hp) / static_cast<double>(max_hp);
    return static_cast<std::size_t>(std::ceil(lost * (6 + (model.fore - model.aft) / 20)));
}

} // namespace

struct SeaFight::Stage {
    explicit Stage(ShipBattle made) : battle(std::move(made)) {}

    // What the next job is to do.
    double until = 0;
    ShipBattle::Place place;
    std::vector<ShipBattle::Event> events;
    std::optional<std::size_t> holes;

    ShipBattle battle;
    Shown shown; ///< `look`, `x` and `y` are for the next job

    void play() {
        if (holes) {
            battle.set_holes(*holes);
        }
        if (battle.quiet()) { // nobody has seen the time go by
            battle.run((events.empty() ? until : std::min(until, events.front().t)) - 0.001, place,
                       {});
        }
        battle.run(until, place, events);
        shown.now = until;
        shown.pictures = battle.paint(shown.look);
        shown.holes = battle.holes();
        shown.broken = battle.broken();
        shown.quiet = battle.quiet();
        shown.dir16 = place.dir16;
        shown.act = place.act;
        shown.ship =
            shown.broken || shown.holes.empty() ? ragdoll::Picture{} : battle.ship(shown.look);
        ++shown.revision;
    }
};

SeaFight::SeaFight() = default;
SeaFight::~SeaFight() = default;

bool SeaFight::set(bool on) {
    if (on == on_) {
        return false;
    }
    clear();
    on_ = on;
    return true;
}

void SeaFight::clear() {
    pending_.clear();
    shots_.clear();
    fights_.clear(); // waits for the jobs
    yards_.clear();  // waits for any yard build jobs & releases cached ship models
    seen_.clear();
    last_ms_ = 0;
}

// ---- what is reported

std::optional<sim::FigureId> SeaFight::find(sim::FixedPos at) const {
    const Way p = tiles(at);
    std::optional<sim::FigureId> best;
    double nearest = kNear;
    for (const auto& [id, ship] : seen_) {
        const auto made = yards_.find({ship.kind, ship.colour});
        const bool never = made != yards_.end() && made->second.yard && !made->second.yard->ship;
        const double d = std::hypot(ship.place.x / kTilePx - p.x, ship.place.y / kTilePx - p.y);
        if (d < nearest && !ship.sunk_ms && !never && ship.ms + kLatelyMs > last_ms_) {
            nearest = d;
            best = id;
        }
    }
    return best;
}

bool SeaFight::report(const sim::CombatVfxEvent& event) {
    using enum sim::CombatVfxKind;
    const bool ship = event.kind == ShipBroadside;
    if (!on_ || (!ship && event.kind != ShipSink && event.kind != TowerCannon)) {
        return false;
    }
    const auto at = find(event.to);
    const auto from = ship ? find(event.from) : std::nullopt;
    if (!at || (ship && (!from || from == at))) {
        return false;
    }
    pending_.push_back({event, *at, from, last_ms_, seen_.at(*at).hp});
    return true;
}

const SeaFight::Yard* SeaFight::yard(const Seen& seen, const View& view, const Art& art) {
    Building& b = yards_[{seen.kind, seen.colour}];
    b.used_ms = view.ms;
    if (!b.yard && !b.job.valid()) {
        bool never = false, nobody = false;
        auto ship = art.ship(seen.kind, seen.colour, never);
        auto sailor = art.sailor(seen.colour, nobody);
        if (never) {
            b.yard = Yard{};
        } else if (ship && (sailor || nobody)) {
            b.job = std::async(
                std::launch::async,
                [kind = seen.kind, ship = std::move(*ship), sailor = std::move(sailor)] {
                    Yard made{ragdoll::ShipModel::make(kind, ship), nullptr};
                    for (std::size_t act = 0; made.ship && act < ship.size(); ++act) {
                        (void)made.ship->spots(act, 0); // aim() needs them, on the drawing thread
                    }
                    auto man = std::make_shared<ragdoll::Sailor>();
                    for (std::size_t g = 0; sailor && g < render::kGroups; ++g) {
                        auto body = ragdoll::carve(sailor->sides[g], sailor->shadow[g], kSailor, g,
                                                   0, g > 0 ? man->data() : nullptr);
                        if (!body) {
                            return made;
                        }
                        (*man)[g] = std::move(*body);
                    }
                    if (sailor) {
                        made.sailor = std::move(man);
                    }
                    return made;
                });
        }
    }
    if (b.job.valid() &&
        (view.wait || b.job.wait_for(std::chrono::seconds(0)) == std::future_status::ready)) {
        b.yard = b.job.get();
    }
    return b.yard ? &*b.yard : nullptr;
}

SeaFight::Fight* SeaFight::fight(sim::FigureId id, std::uint32_t hp, const Yard& yard,
                                 const View& view) {
    constexpr std::size_t kMaxActiveFights = 12u;
    if (!fights_.contains(id) && fights_.size() >= kMaxActiveFights) {
        // Evict the oldest idle/non-working fight so fleet clashes stay bounded in RAM and threads.
        auto victim = fights_.end();
        for (auto it = fights_.begin(); it != fights_.end(); ++it) {
            if (!it->second.working &&
                (victim == fights_.end() || it->second.busy_ms < victim->second.busy_ms)) {
                victim = it;
            }
        }
        if (victim == fights_.end()) {
            return nullptr;
        }
        fights_.erase(victim);
    }
    const auto [it, made] = fights_.try_emplace(id);
    Fight& f = it->second;
    if (made) {
        const Seen& seen = seen_.at(id);
        f.model = yard.ship;
        f.sailor = yard.sailor;
        f.stage = std::make_shared<Stage>(ShipBattle(
            f.model, static_cast<std::uint32_t>(id.v * 1000003U), seconds(view.ms), seen.place));
        f.seat = ++seats_;
        f.holes = holes_due(hp, seen.max_hp, *f.model);
        f.patch = f.holes > 0;
    }
    f.busy_ms = view.ms;
    return &f;
}

bool SeaFight::resolve(const Pending& p, const View& view, const Art& art) {
    if (!seen_.contains(p.at) || (p.from && !seen_.contains(*p.from))) {
        return true;
    }
    const bool sinks = p.event.kind == sim::CombatVfxKind::ShipSink;
    if (sinks && !p.gone) {
        return false;
    }
    const Yard* const target = yard(seen_.at(p.at), view, art);
    const Yard* const source = p.from ? yard(seen_.at(*p.from), view, art) : target;
    if (target == nullptr || source == nullptr) {
        return false;
    }
    if (!target->ship || !source->ship) {
        return true;
    }
    const double now = seconds(view.ms);
    Fight* fp = fight(p.at, p.hp, *target, view);
    if (fp == nullptr) {
        return true;
    }
    Fight& f = *fp;
    if (sinks) {
        double ends = now + 0.35;
        for (const Shot& s : shots_) {
            if (s.at == p.at) {
                ends = std::max(ends, s.start + s.flight + 0.12);
            }
        }
        f.ends = ends;
        return true;
    }
    if (p.from) {
        (void)fight(*p.from, seen_.at(*p.from).hp, *source, view);
    }
    const Way a = tiles(p.event.from), b = tiles(p.event.to);
    const int count = std::clamp<int>(p.event.shots, 1, 4);
    for (int i = 0; i < count; ++i) {
        Shot s;
        s.from = p.from;
        s.at = p.at;
        s.start = now + i * kStagger;
        s.flight = seconds(ball_flight_ms(std::hypot(a.x - b.x, a.y - b.y)));
        s.along = count == 1 ? 0 : (-0.52 + 1.04 * i / (count - 1)) * kTilePx;
        s.misses = count > 1 && i == count - 1; // as FigureLayer::append_combat_vfx draws a tower's
        s.a = {a.x * kTilePx, a.y * kTilePx, 0};
        if (s.from || !s.misses) {
            shots_.push_back(s);
        }
    }
    return true;
}

// ---- the shots

V3 SeaFight::where(const Shot& s, double t) const {
    const V3 b = s.misses ? s.b : on(seen_.at(s.at).place, s.mark->p); // the target sails on
    const double u = std::clamp((t - s.start) / s.flight, 0.0, 1.0);
    const double peak =
        std::clamp(16 + 4.5 * std::hypot(b.x - s.a.x, b.y - s.a.y) / kTilePx, 18.0, 52.0);
    return ragdoll::mix(s.a, b, u) + V3{0, 0, peak * 2 * u * (1 - u) / ragdoll::kUp};
}

void SeaFight::fly(const View& view) {
    const double now = seconds(view.ms);
    std::erase_if(shots_, [&](Shot& s) {
        const auto target = fights_.find(s.at);
        if (target == fights_.end()) {
            return true;
        }
        if (now < s.start) {
            return false;
        }
        const Seen& ship = seen_.at(s.at);
        Fight& f = target->second;
        if (!s.mark) {
            if (s.from) {
                const auto source = fights_.find(*s.from);
                if (source == fights_.end() || source->second.ended) {
                    return true;
                }
                // It leaves the nearest cannon that still stands; without one it is fired all the
                // same.
                Fight& by = source->second;
                const ShipBattle::Place& place = seen_.at(*s.from).place;
                const ragdoll::M3 turn = ragdoll::heading(place.dir16);
                const double side =
                    dot(turn * V3{0, 1, 0}, V3{ship.place.x - place.x, ship.place.y - place.y, 0}) > 0
                        ? 1
                        : -1;
                V3 gun{s.along, side * by.model->beam / 2, by.model->level + 16};
                double off = std::numeric_limits<double>::max();
                for (std::size_t i = 0; i < by.model->guns.size(); ++i) {
                    const V3 g = by.model->guns[i];
                    if (g.y * side > 0 && std::abs(g.x - s.along) < off && !lost(by.shown.holes, i)) {
                        off = std::abs(g.x - s.along);
                        gun = g;
                    }
                }
                s.a = on(place, gun);
                by.events.push_back({s.start, ShipBattle::Fire{s.a, turn * V3{0, side, 0}}});
            }
            const V3 back = ragdoll::transpose(ragdoll::heading(ship.place.dir16)) *
                            V3{s.a.x - ship.place.x, s.a.y - ship.place.y, 0};
            s.mark = aim(*f.model, ship.place.act, back, f.shown.holes, dice_);
            s.b = on(ship.place, {(dice_() - 0.5) * 120,
                                  std::copysign(f.model->beam / 2 + 20, s.mark->n.y),
                                  f.model->level});
        }
        const double lands = s.start + s.flight;
        if (now < lands) {
            return false;
        }
        if (s.misses) {
            f.events.push_back({lands, ShipBattle::Miss{s.b}});
            return true;
        }
        const bool hole = f.holes < holes_due(ship.sunk_ms ? 0 : ship.hp, ship.max_hp, *f.model);
        f.holes += hole ? 1U : 0U;
        f.events.push_back({lands, ShipBattle::Struck{*s.mark, hole}});
        return true;
    });
}

std::vector<SeaFight::Ball> SeaFight::balls(const View& view) const {
    std::vector<Ball> out;
    const double now = seconds(view.ms);
    for (const Shot& s : shots_) {
        if (!s.from || !s.mark) {
            continue;
        }
        const auto at = [&](double t) {
            const V3 p = where(s, t);
            const auto [x, y] = to_view(view, p.x / kTilePx, p.y / kTilePx);
            return Ball::At{static_cast<float>(x), static_cast<float>(y),
                            static_cast<float>(p.z * ragdoll::kUp)};
        };
        out.push_back({at(now), at(now - 0.12 * s.flight),
                       static_cast<std::uint64_t>(std::max(0.0, 1000 * (now - s.start)))});
    }
    return out;
}

// ---- the pictures

void SeaFight::start(Fight& f, const Seen& seen, const View& view) {
    Stage& s = *f.stage;
    s.until = seconds(view.ms);
    s.place = seen.place;
    s.events = std::exchange(f.events, {});
    std::ranges::stable_sort(s.events, {}, &ShipBattle::Event::t);
    s.holes = f.patch ? std::optional(f.holes) : std::nullopt;
    f.patch = false;
    // Pictures that hang on a corner of a tile stay whole pixels when they are drawn. In front of
    // the ship, so that they are drawn after it.
    const auto [vx, vy] = to_view(view, seen.place.x / kTilePx, seen.place.y / kTilePx);
    const double x = std::ceil(vx - 1e-6), y = std::ceil(vy - 1e-6);
    const auto [wx, wy] = from_view(view, x, y);
    s.shown.look = {view.group, static_cast<std::uint8_t>(view.rot & 3),
                    {wx * kTilePx, wy * kTilePx, 0}};
    s.shown.x = static_cast<float>(x);
    s.shown.y = static_cast<float>(y);
    f.busy_ms = view.ms;
    f.working = true;
    f.rested = false;
    run(view.wait, f.job, [stage = f.stage] { stage->play(); });
}

void SeaFight::finish(Fight& f, bool wait) {
    if (!f.working) {
        return;
    }
    if (f.job.valid()) {
        if (!wait && f.job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return;
        }
        f.job.get();
    }
    f.working = false;
    f.shown = f.stage->shown;
}

void SeaFight::update(const View& view) {
    if (!on_) {
        return;
    }
    if (view.ms + 1000 < last_ms_) { // another game
        clear();
    }
    last_ms_ = view.ms;
    const auto rot = static_cast<std::uint8_t>(view.rot & 3);
    const bool turned = view.group != group_ || rot != rot_;
    group_ = view.group;
    rot_ = rot;
    for (auto& [id, f] : fights_) {
        finish(f, turned);
    }
    if (turned) { // the old pictures do not fit: without waiting the damage would flicker
        static const std::size_t kBatch =
            std::clamp<std::size_t>(std::thread::hardware_concurrency() / 2, 2, 6);
        std::vector<Fight*> started;
        for (auto& [id, f] : fights_) {
            const Seen& s = seen_.at(id);
            if ((!f.shown.quiet || f.shown.ship.image) &&
                near(view, s.place.x / kTilePx, s.place.y / kTilePx)) {
                start(f, s, view);
                started.push_back(&f);
                if (started.size() >= kBatch) {
                    for (Fight* sf : started) {
                        finish(*sf, true);
                    }
                    started.clear();
                }
            }
        }
        for (Fight* sf : started) {
            finish(*sf, true);
        }
    }
    tidy(view);
}

void SeaFight::tidy(const View& view) {
    const auto since = [&view](std::uint64_t ms) { return view.ms - std::min(view.ms, ms); };
    std::erase_if(fights_, [&](auto& entry) {
        Fight& f = entry.second;
        const std::uint64_t idle = since(f.busy_ms);
        if (f.working) {
            return false;
        }
        if (f.ended) {
            return (f.shown.broken && f.shown.quiet) || idle > kSunkMs;
        }
        if (idle > kRestMs && !f.rested) {
            f.stage->battle.rest();
            f.rested = true;
        }
        return idle > kRestMs && (f.holes == 0 || since(seen_.at(entry.first).ms) > kForgetMs);
    });
    std::erase_if(seen_, [&](const auto& entry) {
        return since(entry.second.ms) > kRestMs && !fights_.contains(entry.first);
    });
    std::erase_if(yards_, [&](const auto& entry) {
        return since(entry.second.used_ms) > kForgetMs && !entry.second.job.valid();
    });
}

void SeaFight::show_damage(render::UnitSprite& sprite, sim::FigureId id, const View& view) const {
    const auto it = fights_.find(id);
    if (it == fights_.end()) {
        return;
    }
    const Fight& f = it->second;
    const std::size_t g = f.shown.look.group;
    if (!f.shown.ship.image || g != view.group || f.shown.look.rot != (view.rot & 3)) {
        return;
    }
    sprite.frames.resize(std::max(sprite.frames.size(), g + 1));
    sprite.frames[g] =
        frame(f.shown.ship, seen_.at(id).kind,
              kDamaged | f.seat << 2U | static_cast<std::uint32_t>(g), f.shown.revision);
}

void SeaFight::dress(render::UnitSprite& sprite, const LiveFigureSnapshot& ship,
                     std::uint8_t dir16, bool sails, const View& view) {
    if (!on_) {
        return;
    }
    const auto [it, first] = seen_.try_emplace(ship.id);
    Seen& s = it->second;
    const double dt = seconds(view.ms - std::min(view.ms, s.ms));
    const auto [x, y] = from_view(view, sprite.x, sprite.y);
    const double dir = to_world(dir16, view.rot);
    ShipBattle::Place at{x * kTilePx, y * kTilePx, dir, sails ? std::size_t{1} : std::size_t{0}};
    const bool anew = first || dt > 1;
    if (anew) {
        s.v = {};
    } else {
        // The game turns it picture by picture; with damage it turns evenly.
        const double most = dt / kTurnTime;
        at.dir16 = std::fmod(s.place.dir16 +
                                 std::clamp(std::remainder(dir - s.place.dir16, 16), -most, most) +
                                 16,
                             16.0);
        if (dt > 0) {
            const V3 way{at.x - s.place.x, at.y - s.place.y, 0};
            s.v = ragdoll::mix(s.v, way * (1 / dt), std::min(1.0, 4 * dt));
        }
    }
    s.kind = ship.kind;
    s.colour = ship.colour;
    s.hp = ship.hp;
    s.max_hp = ship.max_hp;
    s.place = at;
    s.ms = view.ms;
    if (s.sunk_ms) { // it was only out of view, and another one sank
        fights_.erase(ship.id);
        s.sunk_ms.reset();
    }
    s.sprite = sprite;
    if (const auto f = fights_.find(ship.id); f != fights_.end()) {
        // What happened to it out of sight, and what has been repaired.
        const std::size_t due = holes_due(s.hp, s.max_hp, *f->second.model);
        if (due < f->second.holes || (anew && due != f->second.holes)) {
            f->second.holes = due;
            f->second.patch = true;
        }
    }
    show_damage(sprite, ship.id, view);
}

void SeaFight::append_ships(std::vector<render::UnitSprite>& out, const View& view) {
    for (Pending& p : pending_) {
        if (p.event.kind != sim::CombatVfxKind::ShipSink || p.gone) {
            continue;
        }
        double nearest = kNear;
        const Way at = tiles(p.event.to);
        for (const auto& [id, s] : seen_) {
            const double d = std::hypot(s.place.x / kTilePx - at.x, s.place.y / kTilePx - at.y);
            if (s.ms != view.ms && s.ms + kLatelyMs > view.ms && !s.sunk_ms && d < nearest) {
                nearest = d;
                p.at = id;
                p.gone = true;
            }
        }
        if (p.gone) {
            seen_.at(p.at).sunk_ms = view.ms;
        }
    }
    for (auto& [id, s] : seen_) {
        if (!s.sunk_ms || view.ms > *s.sunk_ms + kLateMs) {
            continue;
        }
        if (const auto f = fights_.find(id); f != fights_.end() && f->second.shown.broken) {
            continue;
        }
        const double dt = seconds(view.ms - std::min(view.ms, s.ms));
        s.place.x += s.v.x * dt;
        s.place.y += s.v.y * dt;
        s.ms = view.ms;
        const auto [x, y] = to_view(view, s.place.x / kTilePx, s.place.y / kTilePx);
        render::UnitSprite& sprite = out.emplace_back(s.sprite);
        sprite.x = static_cast<float>(x);
        sprite.y = static_cast<float>(y);
        sprite.figure_id = 0; // nobody can pick it any more
        show_damage(sprite, id, view);
    }
}

void SeaFight::append(std::vector<render::UnitSprite>& out, const View& view, const Art& art) {
    if (!on_) {
        return;
    }
    std::erase_if(pending_, [&](const Pending& p) {
        return resolve(p, view, art) || view.ms > p.ms + kLateMs;
    });
    for (const auto& [id, s] : seen_) { // those that were damaged before anybody looked
        if (s.ms == view.ms && s.hp < s.max_hp && !fights_.contains(id) &&
            std::ranges::count(pending_, id, &Pending::at) == 0) {
            if (const Yard* const y = yard(s, view, art); y != nullptr && y->ship) {
                (void)fight(id, s.hp, *y, view);
            }
        }
    }
    fly(view);

    const double now = seconds(view.ms);
    std::vector<std::pair<double, sim::FigureId>> due;
    std::size_t jobs = 0;
    for (auto& [id, f] : fights_) {
        const Seen& s = seen_.at(id);
        if (f.ends && now >= *f.ends && !f.ended) {
            f.ended = true;
            f.events.push_back({*f.ends, ShipBattle::End{s.v, {}}});
            if (f.sailor) {
                std::get<ShipBattle::End>(f.events.back().what).crew.push_back(f.sailor);
            }
        }
        if (f.working) {
            ++jobs;
            continue;
        }
        const bool ship_moved =
            f.shown.ship.image &&
            (f.shown.dir16 != s.place.dir16 || f.shown.act != s.place.act ||
             f.shown.look.group != view.group || f.shown.look.rot != (view.rot & 3));
        const bool news = !f.events.empty() || f.patch;
        if ((news || ((!f.shown.quiet || ship_moved) && now - f.shown.now >= kPictureTime)) &&
            near(view, s.place.x / kTilePx, s.place.y / kTilePx)) {
            due.emplace_back(f.shown.now, id);
        }
    }
    static const std::size_t kMostJobs =
        std::clamp<std::size_t>(std::thread::hardware_concurrency() / 2, 2, 6);
    std::ranges::sort(due); // the one that has waited longest first
    for (const auto& [last, id] : due) {
        if (jobs >= kMostJobs && !view.wait) {
            break;
        }
        start(fights_.at(id), seen_.at(id), view);
        ++jobs;
    }

    const auto g = view.group;
    for (const auto& [id, f] : fights_) {
        if (f.shown.look.group != g || f.shown.look.rot != (view.rot & 3)) {
            continue;
        }
        const auto show = [&](const ragdoll::Picture& picture, std::uint32_t which) {
            if (!picture.image) {
                return;
            }
            render::UnitSprite& sprite = out.emplace_back();
            sprite.x = f.shown.x;
            sprite.y = f.shown.y;
            sprite.depth_test = true;
            if (which == 1) {
                sprite.lies_on = static_cast<float>(render::kSeaLevel);
            }
            sprite.frames.resize(g + 1);
            sprite.frames[g] = frame(picture, kBattle,
                                     f.seat << 3U | which << 2U | static_cast<std::uint32_t>(g),
                                     f.shown.revision);
        };
        show(f.shown.pictures.water, 1);
        show(f.shown.pictures.battle, 0);
    }
}

} // namespace anno::app
