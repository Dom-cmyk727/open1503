// The killed soldiers on the screen: when they fall, what is drawn of them, and for how long.
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <optional>
#include <thread>
#include <vector>

#include <doctest/doctest.h>

#include <anno/app/fallen.hpp>
#include <anno/app/figure_layer.hpp>
#include <anno/app/gore.hpp>
#include <anno/app/view_rotate.hpp>
#include <anno/test/game_dir.hpp>

#include "../../sim/tests/battlefield.hpp"
#include "mannequin.hpp"

namespace app = anno::app;
namespace render = anno::render;
namespace sim = anno::sim;
using app::FigureAction;

namespace {

/// UnitFrameId::figure of what Fallen draws.
constexpr std::uint32_t kBodies = 0xFFF3u, kBlood = 0xFFF2u, kDrops = 0xFFF1u;
constexpr std::uint64_t kBladeMs = 150; ///< from the kill until it is seen

using Sprites = std::vector<render::UnitSprite>;

const render::UnitFrame& frame(const render::UnitSprite& sprite) {
    const auto f = std::ranges::find_if(sprite.frames, [](const auto& g) { return g.has_value(); });
    REQUIRE(f != sprite.frames.end());
    return **f;
}
Sprites only(const Sprites& all, std::uint32_t figure) {
    Sprites out;
    std::ranges::copy_if(all, std::back_inserter(out),
                         [&](const auto& s) { return frame(s).id.figure == figure; });
    return out;
}
/// The largest difference between two pictures on a black ground, in levels.
int difference(const render::UnitSprite& a, const render::UnitSprite& b) {
    const auto &p = frame(a).image->pixels, &q = frame(b).image->pixels;
    int most = p.size() == q.size() ? 0 : 255;
    for (std::size_t i = 0; most < 255 && i < p.size(); ++i) {
        const std::size_t alpha = i | 3u;
        most = std::max(most, i == alpha ? std::abs(p[i] - q[i])
                                         : std::abs(p[i] * p[alpha] - q[i] * q[alpha]) / 255);
    }
    return most;
}
app::ragdoll::Picture picture(const std::optional<render::UnitFrame>& f) {
    return f ? app::ragdoll::Picture{f->image, f->frame.anchor_x, f->frame.anchor_y}
             : app::ragdoll::Picture{};
}

/// A soldier of `victim_kind` has just been killed by one of `killer_kind`. The dolls of
/// mannequin.hpp stand in for the pictures of both.
struct Fight {
    explicit Fight(std::uint32_t killer_kind = 704u, std::int32_t range = 1,
                   std::uint32_t victim_kind = mannequin::kKind)
        : killer(battlefield::soldier(world, 1u, killer_kind, 24, 24, 5000u)),
          victim(battlefield::soldier(world, 2u, victim_kind, 24 + range, 24, 1u)) {
        world.advance(50u);
        for (const sim::SimEvent& ev : world.drain_events()) {
            if (ev.combat_vfx && ev.combat_vfx->victim.valid()) {
                kill = *ev.combat_vfx;
            }
        }
        REQUIRE(kill.victim == victim);
    }

    /// What is drawn of the dead `ms` after the kill.
    Sprites draw(std::uint64_t ms) {
        const app::Fallen::View view{nullptr, &world, rot, kStart + ms, std::nullopt, wait};
        fallen.update(view, view.ms + 5000u,
                      [&](std::uint32_t, std::uint8_t, const app::Fallen::Act& act, bool&) {
                          return std::optional(
                              mannequin::pictures(app::world_to_view_dir16(act.dir16, rot)));
                      });
        Sprites out;
        fallen.append(out, view);
        return out;
    }
    [[nodiscard]] app::LiveFigureSnapshot now(sim::FigureId id) const {
        for (const auto& f : app::FigureLayer::snapshot_world(world)) {
            if (f.id == id) {
                return f;
            }
        }
        FAIL("no such figure");
        return {};
    }
    void report() { fallen.report(kill, kStart); }

    static constexpr std::uint64_t kStart = 10000;
    sim::World world = battlefield::make();
    sim::FigureId killer, victim;
    sim::CombatVfxEvent kill;
    app::Fallen fallen;
    std::uint8_t rot = 0;
    bool wait = true;
};

} // namespace

TEST_CASE("Fallen: a victim goes on until the hit lands, then he is thrown from where he stands") {
    struct Case {
        std::uint32_t killer;
        std::int32_t range;
        std::uint64_t lands_ms;
    };
    for (const Case c : {Case{704u, 1, kBladeMs}, Case{701u, 5, 620u}, Case{710u, 5, 430u}}) {
        CAPTURE(c.killer);
        Fight fight(c.killer, c.range);
        fight.report();
        const app::LiveFigureSnapshot dead = fight.now(fight.victim);
        CHECK(dead.action == FigureAction::Die);
        for (const std::uint64_t ms : {std::uint64_t{0}, c.lands_ms - 1}) {
            CHECK(fight.draw(ms).empty());
            CHECK_FALSE(fight.fallen.fell(fight.victim));
            const auto alive = fight.fallen.act(dead, Fight::kStart + ms);
            REQUIRE(alive.has_value());
            CHECK(alive->action == dead.before_death);
            CHECK(alive->dir16 == dead.dir16);
        }
        const auto killer = fight.fallen.act(fight.now(fight.killer), Fight::kStart + 50);
        CHECK(killer.has_value() == (c.killer == 704u)); // only a blade has to meet the moment
        CHECK_FALSE(fight.fallen.fell(fight.killer));

        const Sprites hit = fight.draw(c.lands_ms);
        CHECK(fight.fallen.fell(fight.victim));
        REQUIRE(hit.size() == 1u);
        CHECK(hit[0].x == 24.5f + static_cast<float>(c.range));
        CHECK(hit[0].y == 24.5f);
        CHECK(hit[0].opacity == 1.0f);
        const Sprites later = fight.draw(c.lands_ms + 1500);
        REQUIRE(later.size() == 1u);
        CHECK(later[0].x > hit[0].x + 0.1f); // away from the killer
    }
}

TEST_CASE("Fallen: the first picture of a fall is the one he was hit in, however the view is "
          "turned") {
    for (std::uint8_t rot = 0; rot < 4; ++rot) {
        CAPTURE(rot);
        for (const bool blood : {false, true}) {
            Fight fight;
            fight.rot = rot;
            fight.fallen.set(true, blood);
            fight.report();
            const Sprites hit = fight.draw(kBladeMs);
            REQUIRE(hit.size() == 1u);
            const std::uint8_t dir16 = app::world_to_view_dir16(fight.now(fight.victim).dir16, rot);
            const app::FrameSides art = mannequin::pictures(dir16);
            REQUIRE(hit[0].frames.size() == render::kGroups);
            for (std::size_t g = 0; g < render::kGroups; ++g) {
                CHECK(mannequin::compare(picture(hit[0].frames[g]), art.sides[g][dir16 / 2u])
                          .exact());
                CHECK(picture(hit[0].shadows[g]).image != nullptr);
            }
        }
    }
}

TEST_CASE("Fallen: the bodies fade away after 5 seconds, the blood after 20") {
    Fight clean;
    CHECK_FALSE(clean.fallen.set(true, false)); // as it is from the start
    clean.report();
    CHECK(clean.draw(kBladeMs).size() == 1u);
    for (std::uint64_t ms = 200; ms < 5000; ms += 100) {
        const Sprites body = clean.draw(ms); // whole, and without a drop of blood
        REQUIRE(body.size() == 1u);
        CHECK(frame(body[0]).id.figure == kBodies);
        CHECK((body[0].opacity < 1.0f) == (ms > 4550));
    }
    CHECK(clean.draw(5000).empty());
    CHECK(clean.fallen.fell(clean.victim)); // the simulation may still know him
    CHECK(clean.draw(6000).empty());
    CHECK_FALSE(clean.fallen.fell(clean.victim));

    Fight bloody;
    CHECK(bloody.fallen.set(true, true));
    bloody.report();
    CHECK(bloody.draw(kBladeMs).size() == 1u);
    const Sprites soon = bloody.draw(kBladeMs + 100);
    CHECK(only(soon, kBodies).size() == 2u); // one limb is off
    CHECK_FALSE(only(soon, kDrops).empty());
    for (const std::uint64_t ms : {2000u, 5000u, 11000u, 15000u, 20000u}) {
        CAPTURE(ms);
        const Sprites all = bloody.draw(ms), ground = only(all, kBlood);
        CHECK(only(all, kBodies).size() == (ms < 5000 ? 2u : 0u));
        CHECK_FALSE(ground.empty());
        for (const render::UnitSprite& s : ground) {
            CHECK(s.lies_on.has_value());
            CHECK((s.opacity < 1.0f) == (ms > 11150));
            CHECK(s.opacity > 0.0f);
        }
    }
    CHECK(bloody.draw(kBladeMs + app::ragdoll::kBloodMs).empty());
}

TEST_CASE("Fallen: with ragdolls off, and for riders, nothing is drawn differently") {
    const auto as_ever = [](Fight& fight) {
        fight.report();
        for (const std::uint64_t ms : {0u, 100u, 200u, 1000u}) {
            CHECK(fight.draw(ms).empty());
            CHECK_FALSE(fight.fallen.fell(fight.victim));
            CHECK_FALSE(fight.fallen.act(fight.now(fight.victim), Fight::kStart + ms));
            CHECK_FALSE(fight.fallen.act(fight.now(fight.killer), Fight::kStart + ms));
        }
    };
    Fight off;
    CHECK(off.fallen.set(false, true));
    as_ever(off);
    Fight rider(704u, 1, 705u);
    as_ever(rider);

    Fight switched; // while he falls
    switched.report();
    CHECK(switched.draw(500).size() == 1u);
    CHECK(switched.fallen.set(false, false));
    as_ever(switched);
}

TEST_CASE(
    "Fallen: a turn of the view shows everybody at once, and turning back the same as before") {
    Fight fight(710u, 5);
    fight.fallen.set(true, true);
    fight.report();
    static_cast<void>(fight.draw(430));
    for (const std::uint64_t ms : {1000u, 3000u, 9000u}) {
        CAPTURE(ms);
        const Sprites before = fight.draw(ms);
        for (const std::uint8_t rot : std::array<std::uint8_t, 4>{1, 2, 3, 0}) {
            CAPTURE(rot);
            fight.rot = rot;
            const Sprites turned = fight.draw(ms);
            CHECK(only(turned, kBodies).size() == only(before, kBodies).size());
            CHECK(only(turned, kDrops).size() == only(before, kDrops).size());
            CHECK_FALSE(only(turned, kBlood).empty());
        }
        const Sprites after = fight.draw(ms);
        REQUIRE(after.size() == before.size());
        for (std::size_t i = 0; i < after.size(); ++i) {
            CHECK(after[i].x == before[i].x);
            CHECK(after[i].y == before[i].y);
            CHECK(difference(after[i], before[i]) < 16); // blood waits with smaller changes
        }
    }
}

TEST_CASE("Fallen: what is made on the side is the same as what the picture waits for") {
    Fight waits, goes_on;
    for (Fight* fight : {&waits, &goes_on}) {
        fight->fallen.set(true, true);
        fight->report();
    }
    goes_on.wait = false;
    const auto pixels = [](const Sprites& all) {
        std::vector<std::vector<std::uint8_t>> out;
        for (const render::UnitSprite& s : all) {
            out.push_back(frame(s).image->pixels);
        }
        return out;
    };
    for (const std::uint64_t ms : {kBladeMs, kBladeMs + 400, std::uint64_t{2500}}) {
        CAPTURE(ms);
        const Sprites want = waits.draw(ms);
        bool same = false;
        for (int i = 0; i < 2000 && !same; ++i) {
            same = pixels(goes_on.draw(ms)) == pixels(want);
            std::this_thread::sleep_for(std::chrono::milliseconds(same ? 0 : 5));
        }
        CHECK(same);
    }
    waits.rot = goes_on.rot = 1; // nobody may be missing for a moment when the view turns
    CHECK(pixels(goes_on.draw(2500)) == pixels(waits.draw(2500)));
    goes_on.fallen.clear(); // while the rest is being made
    CHECK(goes_on.draw(2600).empty());
}

TEST_CASE(
    "figure_layer: a killed soldier falls out of the game's own picture of him (game files)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    app::FigureLayer falling(*dir), dying(*dir);
    dying.set_ragdolls(false, false);
    for (const std::uint32_t kind : {700u, 701u, 702u, 703u, 704u, 708u, 709u, 713u}) {
        CAPTURE(kind);
        falling.clear_ambient_cache(); // the next world begins
        sim::World world = battlefield::make();
        battlefield::soldier(world, 1u, 704u, 24, 24, 5000u);
        const sim::FigureId victim = battlefield::soldier(world, 2u, kind, 25, 25, 1u);
        app::FigureLayer untold(*dir); // it never hears of the kill
        const auto draw = [&](app::FigureLayer& layer) {
            return layer.build_sprites(app::FigureLayer::snapshot_world(world), std::nullopt,
                                       sim::PlayerId{1}, nullptr, world.clock().tick() * 2u,
                                       &world);
        };
        const auto of_victim = [&](const Sprites& all) {
            return std::ranges::find(all, victim.v + 1u, &render::UnitSprite::figure_id);
        };
        std::optional<render::UnitSprite> before, first;
        for (int ms = 0; ms < 1000; ms += 10) {
            world.advance(10u);
            std::vector<sim::CombatVfxEvent> events;
            for (const sim::SimEvent& ev : world.drain_events()) {
                if (ev.combat_vfx) {
                    events.push_back(*ev.combat_vfx);
                }
            }
            falling.push_combat_vfx(events, world.clock().tick() * 2u);
            dying.push_combat_vfx(events, world.clock().tick() * 2u);
            const Sprites now = draw(falling), as_ever = draw(dying), quiet = draw(untold);
            REQUIRE(as_ever.size() == quiet.size());
            for (std::size_t i = 0; i < quiet.size(); ++i) {
                CHECK(as_ever[i].x == quiet[i].x);
                CHECK(as_ever[i].y == quiet[i].y);
                CHECK(frame(as_ever[i]).image->pixels == frame(quiet[i]).image->pixels);
            }
            const Sprites bodies = only(now, kBodies);
            if (const auto it = of_victim(now); it != now.end()) {
                CHECK(bodies.empty());
                before = *it;
            } else if (!first) {
                REQUIRE(bodies.size() == 1u);
                first = bodies[0];
            }
        }
        REQUIRE(before.has_value());
        REQUIRE(first.has_value());
        CHECK(first->x == before->x);
        CHECK(first->y == before->y);
        CHECK(first->z == before->z.value_or(render::kSeaLevel)); // there is no scene
        for (std::size_t g = 0; g < render::kGroups; ++g) {
            CAPTURE(g);
            CHECK(
                mannequin::compare(picture(first->frames[g]), picture(before->frames[g])).exact());
            CHECK(mannequin::compare(picture(first->shadows[g]), picture(before->shadows[g]))
                      .overlap() > 0.7);
        }
    }
}
