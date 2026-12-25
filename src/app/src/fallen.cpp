// See fallen.hpp.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <mutex>
#include <thread>

#include <anno/app/fallen.hpp>
#include <anno/app/figure_layer.hpp>
#include <anno/app/gore.hpp>
#include <anno/app/view_rotate.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/world.hpp>

namespace anno::app {

using ragdoll::kTilePx;
using ragdoll::V3;

namespace {

/// A blade comes down this long after the simulation counted the blow. Longer looks better, but the
/// killer turns to somebody else as soon as he has struck.
constexpr std::uint64_t kBladeMs = 150;
constexpr std::uint64_t kGoneMs = 5000; ///< the simulation takes the dead away after this long
constexpr double kFadeMs = 450;         ///< the last of it he fades away
/// The simulation's dead are looked at a little later than the clock says, so remember them longer.
constexpr std::uint64_t kForgetMs = kGoneMs + 1000;
constexpr std::uint64_t kLateMs = 700; ///< later than this he dies the way the original draws it
/// Who is killed while so many lie there, or so many have left their blood, dies that way, too.
constexpr std::ptrdiff_t kMostBodies = 64;
constexpr std::size_t kMostMen = 256;
constexpr std::size_t kMostDrops = 1500; ///< in the air at once; the finest are left out
constexpr double kStepMs = ragdoll::kPoseMs * ragdoll::kPosesPerPicture; ///< between two pictures
constexpr std::size_t kAhead = 15; ///< so many steps ahead of time they are made
/// UnitFrameId::figure of the bodies and limbs, the blood on the ground and the drops in the air.
constexpr std::uint32_t kBodies = 0xFFF3u, kBlood = 0xFFF2u, kDrops = 0xFFF1u;

/// px0 along the world's vertical per HEIGHT unit.
constexpr double kPxPerHeight =
    static_cast<double>(render::kHeightLift.num) / render::kHeightLift.den / ragdoll::kUp;

/// Soldiers on foot and gun crews. The riders, the machines and the unarmed die as ever.
bool falls_apart(std::uint32_t kind) {
    switch (kind) {
    case 700u:
    case 701u:
    case 702u:
    case 703u:
    case 704u:
    case 708u:
    case 709u:
    case 713u:
        return true;
    default:
        return false;
    }
}

/// How far into the attack of `kind` the blade is down, ms.
std::uint64_t blow_ms(std::uint32_t kind) {
    switch (kind) {
    case 702u:
        return 360;
    case 704u:
        return 330;
    case 713u:
        return 480;
    default:
        return 540;
    }
}

struct Way {
    double x, y;
};
Way tiles(sim::FixedPos p) {
    return {static_cast<double>(p.x) / 256.0, static_cast<double>(p.y) / 256.0};
}

std::uint64_t lands_after(const sim::CombatVfxEvent& kill) {
    const Way from = tiles(kill.from), to = tiles(kill.to);
    switch (kill.kind) {
    case sim::CombatVfxKind::KilledByBlade:
        return kBladeMs;
    case sim::CombatVfxKind::KilledByArrow:
        return kBowDrawMs + kArrowFlightMs;
    default:
        return ball_flight_ms(std::hypot(to.x - from.x, to.y - from.y));
    }
}

ragdoll::Hit hit_of(sim::CombatVfxKind kind) {
    return kind == sim::CombatVfxKind::KilledByBlade    ? ragdoll::Hit::Melee
           : kind == sim::CombatVfxKind::KilledByCannon ? ragdoll::Hit::Cannon
                                                        : ragdoll::Hit::Ranged;
}

/// Which way the blow throws a victim at (x, y), over the ground.
V3 push(const sim::CombatVfxEvent& kill, double x, double y) {
    const Way from = tiles(kill.from), to = tiles(kill.to);
    const V3 shot = ragdoll::unit({to.x - from.x, to.y - from.y, 0});
    V3 way = shot;
    if (std::hypot(x - to.x, y - to.y) > 0.1) {
        // He stood beside the one it was meant for: away from where it lands, a bit along its way.
        constexpr double kShort = 0.64;
        way = {x - to.x + shot.x * kShort, y - to.y + shot.y * kShort, 0};
    }
    return ragdoll::length(way) > 0.05 ? ragdoll::unit(way) : V3{1, 0, 0};
}

std::pair<double, double> to_view(const Fallen::View& view, double x, double y) {
    if ((view.rot & 3u) == 0u || view.world == nullptr) {
        return {x, y};
    }
    const auto& s = view.world->settings();
    return world_to_view_pt(x, y, static_cast<int>(s.world_width), static_cast<int>(s.world_height),
                            view.rot);
}

/// Near enough to the picture for some of him to be in it.
bool near(const Fallen::View& view, double x, double y) {
    if (!view.box) {
        return true;
    }
    constexpr double kMargin = 8;
    const auto [vx, vy] = to_view(view, x, y);
    const auto& b = *view.box;
    return vx > b[0] - kMargin && vy > b[1] - kMargin && vx < b[2] + kMargin && vy < b[3] + kMargin;
}

double height(const Fallen::View& view, double x, double y) {
    const auto [vx, vy] = to_view(view, x, y);
    const auto h = view.scene != nullptr
                       ? view.scene->walkable_height(static_cast<float>(vx), static_cast<float>(vy))
                       : std::nullopt;
    return h ? static_cast<double>(*h) : static_cast<double>(render::kSeaLevel);
}

/// Runs `job` now or on the side.
template <class Job> void run(bool wait, std::future<void>& slot, Job job) {
    if (wait) {
        job();
    } else {
        slot = std::async(std::launch::async, std::move(job));
    }
}

/// The picture to show `ms` after the hit.
std::size_t step_at(double ms) {
    return static_cast<std::size_t>(std::max(ms, 0.0) / kStepMs + 1e-6);
}

std::optional<render::UnitFrame> frame(const ragdoll::Picture& p, std::uint32_t figure,
                                       std::uint32_t index, std::uint32_t revision) {
    if (!p.image) {
        return std::nullopt;
    }
    render::UnitFrame f;
    f.frame.width = p.image->width;
    f.frame.height = p.image->height;
    f.frame.anchor_x = static_cast<std::int16_t>(p.ax);
    f.frame.anchor_y = static_cast<std::int16_t>(p.ay);
    f.image = p.image;
    f.id = {true, figure, index, render::UnitFrameId::kNoColour};
    f.revision = revision;
    return f;
}

/// A streak from the middle of a pixel to (dx, dy) from there: as much colour as it covers of each.
ragdoll::Picture streak(double dx, double dy, double radius, std::uint32_t rgba) {
    const double e = radius + 1, l = dx * dx + dy * dy;
    const int left = static_cast<int>(std::floor(std::min(dx, 0.0) - e));
    const int top = static_cast<int>(std::floor(std::min(dy, 0.0) - e));
    const int right = static_cast<int>(std::ceil(std::max(dx, 0.0) + e));
    const int bottom = static_cast<int>(std::ceil(std::max(dy, 0.0) + e));
    auto image = std::make_shared<render::Rgba>();
    image->width = static_cast<std::uint16_t>(right - left + 1);
    image->height = static_cast<std::uint16_t>(bottom - top + 1);
    for (int y = top; y <= bottom; ++y) {
        for (int x = left; x <= right; ++x) {
            const double u = l > 0 ? std::clamp((x * dx + y * dy) / l, 0.0, 1.0) : 0;
            const double a =
                std::clamp(std::max(radius, 0.5) + 0.5 - std::hypot(x - u * dx, y - u * dy), 0.0,
                           1.0) *
                std::min(1.0, 2 * radius);
            for (const std::uint32_t shift : {0U, 8U, 16U}) {
                image->pixels.push_back(static_cast<std::uint8_t>(rgba >> shift));
            }
            image->pixels.push_back(static_cast<std::uint8_t>(a * 255 + 0.5));
        }
    }
    return {std::move(image), -left, -top};
}

} // namespace

std::uint64_t ball_flight_ms(double tiles) {
    return static_cast<std::uint64_t>(std::clamp(230.0 + tiles * 40.0, 240.0, 560.0));
}

/// A ragdoll in the making. `ready` is set last; from then on nothing here changes.
struct Fallen::Making {
    std::atomic<bool> stop = false, ready = false;
    std::shared_ptr<const ragdoll::Ground> ground;
    std::array<std::optional<ragdoll::Body>, render::kGroups> bodies;
    std::optional<ragdoll::Ragdoll> fall;      ///< none: his pictures show no body, or he is gone
    std::shared_ptr<const ragdoll::Gore> gore; ///< none: he does not bleed
    std::array<std::vector<ragdoll::Body>, render::kGroups> pieces; ///< with `gore`
    std::size_t steps = 0;                                          ///< after which nothing changes

    [[nodiscard]] const ragdoll::Fall& fall_of(std::size_t piece) const {
        return piece > 0 ? *gore->limbs[piece - 1] : static_cast<const ragdoll::Fall&>(*fall);
    }
    void tear(ragdoll::Hit how, std::uint32_t seed) {
        gore = std::make_shared<const ragdoll::Gore>(*fall, *bodies[0], how, seed);
        for (std::size_t g = 0; g < render::kGroups; ++g) {
            pieces[g] = gore->pieces(*bodies[g]);
        }
    }
    void count() {
        std::size_t last = fall->poses.size();
        for (std::size_t k = 0; gore && k < gore->limbs.size(); ++k) {
            last = std::max(last, gore->limbs[k]->poses.size());
        }
        steps = last / ragdoll::kPosesPerPicture + 1;
        if (gore) {
            steps = std::max(steps, step_at(1000 * ragdoll::Puddle::end(*gore)) + 1);
        }
    }
};

/// What is to be seen of a fall in one view, step by step, made a little ahead of time.
struct Fallen::Film {
    /// What looks different from here on.
    struct Step {
        struct Shot {
            std::size_t piece, pose;
            std::array<ragdoll::Photo, render::kGroups> photos;
        };
        std::size_t n = 0;
        std::vector<Shot> shots{};
        std::array<std::vector<ragdoll::Puddle::Tile>, render::kGroups> ground{};
    };
    std::uint8_t rot = 0;
    std::atomic<bool> stop = false;
    std::atomic<std::size_t> due = 0; ///< the step that is shown
    std::mutex gate;
    std::deque<Step> steps; ///< behind `gate`: made and not shown yet

    // These belong to the job while there is one.
    std::size_t next = 0;
    bool over = false;
    std::vector<std::optional<std::size_t>> shot; ///< the pose each piece was last pictured in
    std::vector<ragdoll::Puddle> puddles;         ///< by zoom group

    [[nodiscard]] bool wants() const { return !over && next <= due + kAhead / 2; }

    void shoot(const Making& m, Step& step) {
        if (!m.fall) {
            return;
        }
        // The first picture is the game's own, whole and unhurt.
        const bool hurt = m.gore && step.n > 0;
        const std::size_t count = hurt ? m.pieces[0].size() : 1;
        shot.resize(std::max(shot.size(), count));
        for (std::size_t k = 0; k < count; ++k) {
            const ragdoll::Fall& fall = m.fall_of(k);
            const std::size_t pose =
                std::min(step.n * ragdoll::kPosesPerPicture, fall.poses.size() - 1);
            if (std::exchange(shot[k], pose) == pose) {
                continue;
            }
            const ragdoll::Pose& p = fall.poses[pose];
            Step::Shot& out = step.shots.emplace_back(Step::Shot{k, pose, {}});
            for (std::size_t g = 0; g < render::kGroups; ++g) {
                const ragdoll::Body& body = hurt ? m.pieces[g][k] : *m.bodies[g];
                std::vector<std::uint32_t> colours;
                if (hurt) {
                    colours = m.gore->colours(body, p.t);
                }
                out.photos[g] =
                    ragdoll::photograph(body, p, fall.place(p), *m.ground, rot, colours);
            }
        }
    }
    void make(const Making& m) {
        next = std::max(next, due.load());
        Step step{next};
        shoot(m, step);
        if (m.gore) {
            for (std::size_t g = 0; g < render::kGroups; ++g) {
                if (puddles.size() == g) {
                    puddles.emplace_back(m.gore, m.ground, rot, g);
                }
                step.ground[g] = puddles[g].flow(static_cast<double>(next) * kStepMs / 1000);
            }
        }
        over = next++ >= m.steps;
        if (over) {
            puddles.clear();
        }
        const std::scoped_lock lock(gate);
        steps.push_back(std::move(step));
    }
    /// Goes on until it is far enough ahead.
    void roll(const Making& m) {
        while (!stop && !over && next <= due + kAhead) {
            make(m);
        }
    }
};

Fallen::Fallen() = default;
Fallen::~Fallen() {
    clear();
}

bool Fallen::set(bool ragdolls, bool blood) {
    if (ragdolls == ragdolls_ && blood == blood_) {
        return false;
    }
    clear();
    ragdolls_ = ragdolls;
    blood_ = blood;
    return true;
}

void Fallen::clear() {
    for (auto& [id, man] : men_) {
        leave(man);
    }
    men_.clear();
    swings_.clear();
}

void Fallen::leave(Man& man) {
    if (man.made) {
        man.made->stop = true;
    }
    if (man.film) {
        man.film->stop = true;
    }
    if (man.job.valid()) {
        leaving_.push_back(std::move(man.job));
    }
}

void Fallen::report(const sim::CombatVfxEvent& kill, std::uint64_t ms) {
    const auto lies = [&](const auto& man) { return ms < man.second.died_ms + kForgetMs; };
    if (!ragdolls_ || men_.size() >= kMostMen || std::ranges::count_if(men_, lies) >= kMostBodies) {
        return;
    }
    Man man;
    man.kill = kill;
    man.died_ms = ms;
    man.lands_ms = man.due_ms = ms + lands_after(kill);
    men_.try_emplace(kill.victim, std::move(man));
}

void Fallen::meet(const View& view, std::uint64_t now_ms) {
    std::vector<sim::FigureId> unknown;
    for (const auto& [id, man] : men_) {
        if (!man.met) {
            unknown.push_back(id);
        }
    }
    if (unknown.empty() || view.world == nullptr) {
        return;
    }
    // In an empty box there are only those asked for.
    for (const LiveFigureSnapshot& f :
         FigureLayer::snapshot_world(*view.world, std::array<double, 4>{0, 0, -1, -1}, unknown)) {
        Man& man = men_.at(f.id);
        if (f.action != FigureAction::Die || !falls_apart(f.kind)) {
            continue;
        }
        man.met = true;
        man.kind = f.kind;
        man.colour = f.colour;
        man.dir16 = f.dir16 & 15u;
        man.action = f.before_death;
        std::tie(man.x, man.y) =
            std::pair{static_cast<double>(f.pos.x) / 256.0, static_cast<double>(f.pos.y) / 256.0};
        man.ahead =
            static_cast<std::int64_t>(now_ms + f.id.v * 173u) - static_cast<std::int64_t>(view.ms);
        man.z = static_cast<float>(height(view, man.x, man.y));
        if (man.kill.attacker.valid() && man.kill.kind == sim::CombatVfxKind::KilledByBlade) {
            swings_[man.kill.attacker] = {man.lands_ms, man.kill.attacker_dir16};
        }
        for (man.seat = 0; std::ranges::any_of(men_, [&](const auto& other) {
                 return &other.second != &man && other.second.met && other.second.seat == man.seat;
             });) {
            ++man.seat;
        }
    }
    std::erase_if(men_, [](const auto& man) { return !man.second.met; });
}

bool Fallen::start(Man& man, const View& view, const Frames& frames, bool& never) {
    const Act hit{man.action, man.dir16,
                  static_cast<std::uint64_t>(static_cast<std::int64_t>(man.due_ms) + man.ahead)};
    std::optional<FrameSides> art = frames(man.kind, man.colour, hit, never);
    if (!art) {
        return false;
    }
    const ragdoll::Hit how = hit_of(man.kill.kind);
    auto ground = std::make_shared<const ragdoll::Ground>();
    if (view.scene != nullptr) {
        ground = std::make_shared<const ragdoll::Ground>(
            man.x, man.y, how == ragdoll::Hit::Cannon ? 7 : 4,
            [&](double x, double y) { return height(view, x, y) * kPxPerHeight; },
            [&](int x, int y) {
                using enum ragdoll::Land;
                return view.world == nullptr || sim::land_walkable(*view.world, x, y)   ? Open
                       : sim::land_walkable(*view.world, x, y, /*through_plants=*/true) ? Plants
                                                                                        : Closed;
            });
    }
    man.made = std::make_shared<Making>();
    man.made->ground = std::move(ground);
    man.film = std::make_shared<Film>();
    man.film->rot = view.rot;
    if (man.absent) { // he has been lying there
        man.film->due = step_at(static_cast<double>(view.ms - man.lands_ms));
    }
    run(view.wait, man.job,
        [m = man.made, film = man.film, art = std::move(*art), kind = man.kind, dir16 = man.dir16,
         how, bleeds = blood_, way = push(man.kill, man.x, man.y),
         ref = std::size_t{world_to_view_dir16(man.dir16, view.rot)} / 2,
         seed = static_cast<std::uint32_t>(man.kill.victim.v * 1000003u + man.died_ms)] {
            for (std::size_t g = 0; g < render::kGroups && !m->stop; ++g) {
                m->bodies[g] = ragdoll::carve(art.sides[g], art.shadow[g], kind, g, ref,
                                              g > 0 ? &*m->bodies[0] : nullptr);
                if (!m->bodies[g]) {
                    m->ready.store(true, std::memory_order_release);
                    return;
                }
            }
            if (m->stop) {
                return;
            }
            // `& 14`: there are pictures for every second direction only, and he falls as drawn.
            m->fall =
                ragdoll::Ragdoll::aim(m->bodies[0]->rig, dir16 & 14u, how, way, seed, m->ground);
            if (bleeds) {
                m->tear(how, seed);
            }
            m->count();
            film->make(*m);
            m->ready.store(true, std::memory_order_release);
            film->roll(*m);
        });
    return true;
}

void Fallen::follow(Man& man, const View& view) {
    if (man.made->fall && view.ms >= man.died_ms + kForgetMs) { // only the blood is left of him
        auto rest = std::make_shared<Making>();
        rest->ground = man.made->ground;
        rest->gore = man.made->gore;
        rest->steps = man.made->steps;
        man.made = std::move(rest);
        man.pieces.clear();
    }
    const std::size_t due = step_at(static_cast<double>(view.ms - std::min(view.ms, man.lands_ms)));
    if (man.film->rot != view.rot) {
        man.film->stop = true;
        if (man.job.valid()) {
            leaving_.push_back(std::move(man.job));
        }
        man.ground = {};
        auto film = std::make_shared<Film>();
        film->rot = view.rot;
        film->due = due;
        man.turned = true;
        // Freeing the old pictures takes a while, too.
        run(view.wait, man.job, [m = man.made, film, old = std::move(man.film)]() mutable {
            film->make(*m);
            old.reset();
        });
        man.film = std::move(film);
    }
    man.film->due = due;
}

void Fallen::update(const View& view, std::uint64_t now_ms, const Frames& frames) {
    static const auto kAtOnce =
        static_cast<std::ptrdiff_t>(std::clamp(std::thread::hardware_concurrency() / 2u, 2u, 6u));
    const auto done = [](const std::future<void>& job) {
        return job.valid() && job.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    };
    std::erase_if(leaving_, done);
    meet(view, now_ms);
    std::erase_if(swings_, [&](const auto& swing) {
        const sim::Figure* killer =
            view.world != nullptr ? sim::find_figure(view.world->figures(), swing.first) : nullptr;
        return killer == nullptr || killer->expiry_stamp.has_value() ||
               (view.ms > swing.second.lands_ms &&
                figure_visible_action(*killer) != FigureAction::Shoot);
    });
    const auto forget = [&](auto it) {
        leave(it->second);
        return men_.erase(it);
    };

    std::vector<std::pair<double, sim::FigureId>> wanting; ///< pictures, by when they are due
    std::ptrdiff_t at_work = 0;
    for (auto it = men_.begin(); it != men_.end();) {
        Man& man = it->second;
        if (view.ms >=
            std::max(man.died_ms + kForgetMs, blood_ ? man.lands_ms + ragdoll::kBloodMs : 0)) {
            it = forget(it);
            continue;
        }
        if (done(man.job)) {
            man.job = {};
        }
        if (near(view, man.x, man.y)) {
            if (!std::exchange(man.seen, true)) {
                man.absent = view.ms >= man.lands_ms;
            }
            if (man.landed) {
                follow(man, view);
            }
            if (!man.job.valid() && (!man.made || man.film->wants())) {
                wanting.emplace_back(static_cast<double>(man.lands_ms) +
                                         (man.made ? static_cast<double>(man.film->next) : 0) *
                                             kStepMs,
                                     it->first);
            }
        }
        at_work += man.job.valid() ? 1 : 0;
        ++it;
    }
    std::ranges::sort(wanting);
    for (const auto& [due_ms, id] : wanting) {
        if (at_work >= kAtOnce) {
            break;
        }
        const auto it = men_.find(id);
        Man& man = it->second;
        bool never = false;
        if (man.made) {
            run(view.wait, man.job, [m = man.made, film = man.film] { film->roll(*m); });
        } else if (!start(man, view, frames, never) && never) {
            forget(it);
            continue;
        }
        at_work += man.job.valid() ? 1 : 0;
    }

    for (auto it = men_.begin(); it != men_.end();) {
        Man& man = it->second;
        if (man.landed || view.ms < man.lands_ms || !man.seen) {
            ++it;
            continue;
        }
        const bool ready = man.made && man.made->ready.load(std::memory_order_acquire);
        if (ready ? !man.made->fall.has_value() : !man.absent && view.ms > man.lands_ms + kLateMs) {
            it = forget(it);
            continue;
        }
        if (ready) {
            man.landed = true;
            if (man.late) {
                man.lands_ms = view.ms;
            }
            follow(man, view);
        } else {
            man.late = !man.absent;
        }
        ++it;
    }
    // They were all started at once, and nobody is to be missing from the first picture.
    for (auto& [id, man] : men_) {
        if (std::exchange(man.turned, false) && man.job.valid()) {
            man.job.get();
        }
    }
}

std::optional<Fallen::Act> Fallen::act(const LiveFigureSnapshot& figure, std::uint64_t ms) const {
    if (const auto it = men_.find(figure.id); it != men_.end() && it->second.met) {
        const Man& man = it->second;
        return Act{man.action, man.dir16,
                   static_cast<std::uint64_t>(static_cast<std::int64_t>(std::min(ms, man.due_ms)) +
                                              man.ahead)};
    }
    if (const auto it = swings_.find(figure.id); it != swings_.end()) {
        const Swing& swing = it->second;
        const std::uint64_t down = blow_ms(figure.kind);
        return Act{FigureAction::Shoot, swing.dir16,
                   down + ms > swing.lands_ms ? down + ms - swing.lands_ms : 0};
    }
    return std::nullopt;
}

bool Fallen::fell(sim::FigureId id) const {
    const auto it = men_.find(id);
    return it != men_.end() && (it->second.landed || it->second.absent);
}

void Fallen::show(Man& man) {
    Film& film = *man.film;
    const std::scoped_lock lock(film.gate);
    for (; !film.steps.empty() && film.steps.front().n <= film.due; film.steps.pop_front()) {
        Film::Step& step = film.steps.front();
        for (Film::Step::Shot& shot : step.shots) {
            man.pieces.resize(std::max(man.pieces.size(), shot.piece + 1));
            man.pieces[shot.piece] = {std::move(shot.photos), shot.pose, ++pictures_};
        }
        for (std::size_t g = 0; g < render::kGroups; ++g) {
            for (ragdoll::Puddle::Tile& tile : step.ground[g]) {
                man.ground[g][tile.number] = {
                    std::move(tile.picture), man.z + static_cast<float>(tile.height / kPxPerHeight),
                    ++pictures_};
            }
        }
    }
}

void Fallen::append_ground(std::vector<render::UnitSprite>& out, const View& view, const Man& man) {
    const auto [x, y] = to_view(view, man.x, man.y);
    const double left =
        static_cast<double>(man.lands_ms + ragdoll::kBloodMs) - static_cast<double>(view.ms);
    for (std::size_t g = 0; g < render::kGroups; ++g) {
        for (const auto& [number, patch] : man.ground[g]) {
            render::UnitSprite& sp = out.emplace_back();
            sp.x = static_cast<float>(x);
            sp.y = static_cast<float>(y);
            sp.z = man.z;
            sp.lies_on = patch.height;
            sp.depth_test = true;
            sp.opacity = static_cast<float>(
                std::clamp(left / static_cast<double>(ragdoll::kSoakMs), 0.0, 1.0));
            sp.frames.resize(g + 1);
            sp.frames[g] =
                frame(patch.picture, kBlood, man.seat * 1024u + static_cast<std::uint32_t>(number),
                      patch.revision);
        }
    }
}

void Fallen::append_pieces(std::vector<render::UnitSprite>& out, const View& view, const Man& man,
                           float opacity) {
    const double ms = static_cast<double>(view.ms - std::min(view.ms, man.lands_ms));
    for (std::size_t k = 0; k < man.pieces.size(); ++k) {
        const Piece& piece = man.pieces[k];
        const ragdoll::Fall& fall = man.made->fall_of(k);
        const ragdoll::Fall::Shown now = fall.shown(ms);
        const ragdoll::Pose& pose = fall.poses[piece.pose];
        // The pictures change 30 times a second; in between, the last one moves on with him.
        const V3 at = fall.place(pose) + (fall.poses[now.pose].root + now.slide - pose.root);
        const auto [x, y] = to_view(view, man.x + at.x / kTilePx, man.y + at.y / kTilePx);
        render::UnitSprite& sp = out.emplace_back();
        sp.x = static_cast<float>(x);
        sp.y = static_cast<float>(y);
        sp.z = man.z + static_cast<float>(at.z / kPxPerHeight);
        sp.depth_test = true;
        sp.opacity = opacity;
        const std::uint32_t index = man.seat * 4u + static_cast<std::uint32_t>(k);
        for (const ragdoll::Photo& photo : piece.photos) {
            sp.frames.push_back(frame(photo.body, kBodies, index, piece.revision));
            sp.shadows.push_back(frame(photo.shadow, kBodies, index, piece.revision));
        }
    }
}

std::optional<render::UnitFrame> Fallen::drop(double dx, double dy, double radius,
                                              std::uint32_t rgba) {
    // Those that look nearly the same share a picture.
    const auto half = [](double v) { return std::clamp(std::lround(2 * v), -127L, 127L); };
    const long x = half(dx), y = half(dy), r = std::min(std::lround(10 * radius), 31L);
    if (r == 0) {
        return std::nullopt; // too fine to be seen from here
    }
    const std::uint32_t c = (rgba & 0xf8f8f8U) | 0x040404U;
    const std::uint64_t key =
        std::uint64_t{c} << 24U | static_cast<std::uint64_t>((x + 128) << 16 | (y + 128) << 8 | r);
    if (drops_.size() > 4096) {
        drops_.clear();
    }
    const auto [it, made] = drops_.try_emplace(key);
    if (made) {
        it->second = *frame(streak(static_cast<double>(x) / 2, static_cast<double>(y) / 2,
                                   static_cast<double>(r) / 10, c),
                            kDrops, ++drop_ids_, 0);
    }
    return it->second;
}

void Fallen::append(std::vector<render::UnitSprite>& out, const View& view) {
    struct InAir {
        const Man* man;
        float opacity;
        ragdoll::Gore::Fleck fleck;
    };
    std::vector<InAir> air;
    std::vector<ragdoll::Gore::Fleck> flecks;
    for (auto& [id, man] : men_) {
        if (!man.landed || !near(view, man.x, man.y)) {
            continue;
        }
        show(man);
        append_ground(out, view, man);
        const float opacity = static_cast<float>(std::clamp(
            (static_cast<double>(man.died_ms + kGoneMs) - static_cast<double>(view.ms)) / kFadeMs,
            0.0, 1.0));
        if (opacity <= 0) {
            continue;
        }
        append_pieces(out, view, man, opacity);
        if (man.made->gore) {
            flecks.clear();
            man.made->gore->flying(static_cast<double>(view.ms - std::min(view.ms, man.lands_ms)),
                                   flecks);
            for (const ragdoll::Gore::Fleck& fleck : flecks) {
                air.push_back({&man, opacity, fleck});
            }
        }
    }
    if (air.size() > kMostDrops) {
        std::ranges::nth_element(air, air.begin() + kMostDrops, std::greater<>{},
                                 [](const InAir& a) { return a.fleck.radius; });
        air.resize(kMostDrops);
    }
    const ragdoll::Sight look = ragdoll::sight(view.rot);
    for (const InAir& a : air) {
        const auto& [at, tail, radius, rgba] = a.fleck;
        const V3 way = tail - at;
        const double dx = ragdoll::dot(way, look.right);
        const double dy = ragdoll::dot(way, look.front) * ragdoll::kFlat - way.z * ragdoll::kUp;
        const auto [x, y] = to_view(view, a.man->x + at.x / kTilePx, a.man->y + at.y / kTilePx);
        render::UnitSprite& sp = out.emplace_back();
        sp.x = static_cast<float>(x);
        sp.y = static_cast<float>(y);
        sp.z = a.man->z + static_cast<float>(at.z / kPxPerHeight);
        sp.depth_test = true;
        sp.opacity = a.opacity;
        for (std::size_t g = 0; g < render::kGroups; ++g) {
            const double s = 1 / ragdoll::per_px(g);
            sp.frames.push_back(drop(dx * s, dy * s, radius * s, rgba));
        }
    }
}

} // namespace anno::app
