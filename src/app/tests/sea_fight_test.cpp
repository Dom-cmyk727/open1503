// Ships that fight on the screen: from what the simulation reports to what is drawn.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <vector>

#include <doctest/doctest.h>

#include <anno/app/figure_layer.hpp>
#include <anno/app/view_rotate.hpp>
#include <anno/test/game_dir.hpp>

#include "../../sim/tests/battlefield.hpp"

namespace app = anno::app;
namespace render = anno::render;
namespace sim = anno::sim;

namespace {

constexpr std::uint32_t kBattle = 0xFFF0u, kBall = 1539u, kKind = 1507u;
using Sprites = std::vector<render::UnitSprite>;

/// Two ships of the original beside each other, and a fight that nobody but the picture knows of.
struct Sea {
    explicit Sea(const std::filesystem::path& game) : layer(game) {
        for (std::uint32_t i = 0; i < 2; ++i) {
            app::LiveFigureSnapshot s;
            s.id = sim::FigureId{i + 1};
            s.kind = kKind;
            s.owner = sim::PlayerId{i + 1};
            s.colour = static_cast<std::uint8_t>(i + 1);
            s.pos = {static_cast<std::int32_t>(20 * 256 + i * 5 * 256), 20 * 256 + 60};
            s.dir16 = 4;
            s.is_ship = s.on_water = true;
            ships.push_back(s);
        }
    }
    /// The next picture, `ms` later.
    Sprites draw(std::uint64_t ms = 33) {
        now += ms;
        auto view = ships;
        for (auto& s : view) {
            const auto [x, y] = app::world_to_view_pt(
                s.pos.x / 256.0, s.pos.y / 256.0, static_cast<int>(world.settings().world_width),
                static_cast<int>(world.settings().world_height), rot);
            s.pos = {static_cast<std::int32_t>(std::lround(x * 256)),
                     static_cast<std::int32_t>(std::lround(y * 256))};
            s.dir16 = app::world_to_view_dir16(s.dir16, rot);
        }
        return layer.build_sprites(view, std::nullopt, sim::PlayerId{1}, nullptr, now, &world, 1.0f,
                                   0, rot);
    }
    void report(sim::CombatVfxKind kind, std::uint8_t shots = 4) {
        const sim::FixedPos from =
            kind == sim::CombatVfxKind::ShipSink ? ships[1].pos : ships[0].pos;
        const sim::CombatVfxEvent ev{kind, from, ships[1].pos, ships[0].dir16, shots};
        layer.push_combat_vfx({&ev, 1}, now);
    }
    /// Its picture at the zoom group shown.
    const render::UnitFrame* hull(const Sprites& all, std::size_t ship) const {
        const auto it = std::ranges::find(all, ship + 2u, &render::UnitSprite::figure_id);
        return it == all.end() ? nullptr : &*it->frames.at(layer.view_group);
    }

    sim::World world = battlefield::make();
    app::FigureLayer layer;
    std::vector<app::LiveFigureSnapshot> ships;
    std::uint64_t now = 10000;
    std::uint8_t rot = 0;
};

std::uint32_t figure(const render::UnitSprite& s) {
    const auto f = std::ranges::find_if(s.frames, [](const auto& g) { return g.has_value(); });
    return f == s.frames.end() ? 0 : (*f)->id.figure;
}
std::size_t count(const Sprites& all, std::uint32_t kind) {
    return static_cast<std::size_t>(std::ranges::count(all, kind, figure));
}
bool damaged(const render::UnitFrame* f) {
    REQUIRE(f != nullptr);
    return f->id.index >> 31U != 0;
}

} // namespace

TEST_CASE("sea fight: shots open holes, repairs close them, a beaten ship blows up (game files)") {
    const auto game = anno::test::game_dir();
    if (!game) {
        MESSAGE("ANNO1503_GAME_DIR not set, skipped");
        return;
    }
    struct Case {
        std::size_t group;
        std::uint8_t rot;
    };
    for (const Case c : {Case{0, 0}, Case{1, 1}, Case{2, 3}}) {
        CAPTURE(c.group);
        Sea sea(*game);
        sea.layer.view_group = c.group;
        sea.rot = c.rot;
        const Sprites before = sea.draw();
        const auto whole = sea.hull(before, 1)->image;
        CHECK(count(before, kBattle) == 0);

        // A broadside: the target is hurt when the balls arrive, not before.
        sea.report(sim::CombatVfxKind::ShipBroadside);
        sea.ships[1].hp = 70;
        Sprites now = sea.draw();
        CHECK(sea.hull(now, 1)->image == whole);
        std::size_t balls = 0, smoke = 0, hurt_after = 0;
        for (std::size_t i = 1; i <= 60; ++i) {
            now = sea.draw();
            balls = std::max(balls, count(now, kBall));
            smoke = std::max(smoke, count(now, kBattle));
            CHECK_FALSE(damaged(sea.hull(now, 0)));
            if (hurt_after == 0 && damaged(sea.hull(now, 1))) {
                hurt_after = i * 33;
            }
        }
        CHECK(balls >= 3);
        CHECK(smoke >= 2);
        CHECK(hurt_after >= 300);
        CHECK(hurt_after <= 800);

        // The picture of a damaged ship is there at once when the view changes.
        const std::size_t group = sea.layer.view_group;
        sea.layer.view_group = (group + 1) % render::kGroups;
        CHECK(damaged(sea.hull(sea.draw(), 1)));
        sea.rot = (sea.rot + 1) & 3;
        CHECK(damaged(sea.hull(sea.draw(), 1)));
        sea.layer.view_group = group;
        sea.rot = c.rot;
        CHECK(damaged(sea.hull(sea.draw(), 1)));

        // Nothing is made twice, and in the end nothing at all.
        for (int i = 0; i < 40; ++i) {
            now = sea.draw(990);
        }
        CHECK(count(now, kBattle) == 0);
        const auto still = sea.hull(now, 1)->image;
        CHECK(sea.hull(sea.draw(), 1)->image == still);

        sea.ships[1].hp = 100;
        sea.draw();
        CHECK(sea.hull(sea.draw(), 1)->image == whole);

        // It is beaten while the last balls are still in the air: until it blows up it is there.
        sea.ships[1].hp = 5;
        sea.report(sim::CombatVfxKind::ShipBroadside);
        sea.report(sim::CombatVfxKind::ShipSink);
        sea.ships.pop_back();
        std::optional<std::size_t> gone;
        for (std::size_t i = 1; i <= 60; ++i) {
            now = sea.draw();
            const bool afloat = count(now, kKind) == 2;
            if (!afloat && !gone) {
                gone = i * 33;
                CHECK(count(now, kBattle) >= 1);
            }
            CHECK_FALSE((afloat && gone));
        }
        REQUIRE(gone.has_value());
        CHECK(*gone >= 500);
        CHECK(*gone <= 1300);
        // The wreck lies where the ship was.
        const auto [x, y] = app::world_to_view_pt(
            25, 20 + 60 / 256.0, static_cast<int>(sea.world.settings().world_width),
            static_cast<int>(sea.world.settings().world_height), sea.rot);
        CHECK(std::ranges::any_of(now, [x, y](const auto& s) {
            return figure(s) == kBattle && !s.lies_on && !s.decorative &&
                   std::hypot(s.x - x, s.y - y) < 1.5;
        }));
        // In the end it has gone down.
        for (int i = 0; i < 40; ++i) {
            now = sea.draw(990);
        }
        CHECK(count(now, kBattle) == 0);
        CHECK(count(now, kKind) == 1);
    }
}

TEST_CASE("sea fight: without ragdolls, and against buildings, all is as before (game files)") {
    const auto game = anno::test::game_dir();
    if (!game) {
        MESSAGE("ANNO1503_GAME_DIR not set, skipped");
        return;
    }
    Sea sea(*game);
    sea.layer.set_ragdolls(false, false);
    sea.draw();
    sea.ships[1].hp = 50;
    sea.report(sim::CombatVfxKind::ShipBroadside);
    std::size_t balls = 0;
    for (int i = 0; i < 40; ++i) {
        const Sprites now = sea.draw();
        balls = std::max(balls, count(now, kBall));
        CHECK(count(now, kBattle) == 0);
        CHECK_FALSE(damaged(sea.hull(now, 1)));
    }
    CHECK(balls >= 3);
    sea.report(sim::CombatVfxKind::ShipSink);
    sea.ships.pop_back();
    CHECK(count(sea.draw(), kKind) == 1);

    sea.layer.set_ragdolls(true, true);
    sea.draw();
    const sim::CombatVfxEvent at_house{sim::CombatVfxKind::ShipBroadside, sea.ships[0].pos,
                                       {30 * 256, 20 * 256}, 4u, 4u};
    sea.layer.push_combat_vfx({&at_house, 1}, sea.now);
    const Sprites now = sea.draw(200);
    CHECK(count(now, kBall) >= 1);
    CHECK(count(now, kBattle) == 0);
}

TEST_CASE("sea fight: a ship that was only out of view did not sink (game files)") {
    const auto game = anno::test::game_dir();
    if (!game) {
        MESSAGE("ANNO1503_GAME_DIR not set, skipped");
        return;
    }
    Sea sea(*game);
    sea.draw();
    sea.report(sim::CombatVfxKind::ShipSink);
    const auto away = sea.ships.back();
    sea.ships.pop_back();
    std::size_t blast = 0;
    for (int i = 0; i < 30; ++i) {
        blast = std::max(blast, count(sea.draw(), kBattle));
    }
    CHECK(blast > 0); // taken for the one that went down
    sea.ships.push_back(away);
    for (int i = 0; i < 10; ++i) {
        const Sprites now = sea.draw();
        CHECK(count(now, kBattle) == 0);
        CHECK(count(now, kKind) == 2);
        CHECK_FALSE(damaged(sea.hull(now, 1)));
    }
}
