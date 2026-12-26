#include <algorithm>
#include <cstdint>
#include <set>

#include <doctest/doctest.h>

#include <anno/app/figure_layer.hpp>
#include <anno/app/golondrina.hpp>
#include <anno/app/mp_play_driver.hpp>
#include <anno/app/shipwreck.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/types.hpp>
#include <anno/test/game_dir.hpp>

TEST_CASE("La Golondrina has independent pennants, both sail poses and complete depth artwork") {
    using namespace anno;
    const auto& icon = app::golondrina_icon();
    CHECK(icon.width == 58);
    CHECK(icon.height == 58);
    std::set<std::uint32_t> indices;
    app::ragdoll::ShipArt art;
    for (std::size_t pose = 0; pose < art.size(); ++pose) {
        const auto sides = app::golondrina_facings(pose != 0, {255, 0, 0});
        REQUIRE(sides.size() == 16);
        for (std::size_t k = 0; k < sides.size(); ++k) {
            REQUIRE(sides[k].frames.size() == render::kGroups);
            for (std::size_t g = 0; g < render::kGroups; ++g) {
                const auto& frame = sides[k].frames[g];
                REQUIRE(frame.has_value());
                CHECK(frame->id.figure == sim::kGolondrinaKind);
                CHECK(indices.insert(frame->id.index).second);
                const auto& im = *frame->image;
                CHECK(im.pixels.size() == 4u * im.width * im.height);
                CHECK(im.z.size() == im.pixels.size() / 4u);
                CHECK(std::any_of(im.z.begin(), im.z.end(), [](auto z) { return z != 0; }));
                const auto& fh = frame->frame;
                CHECK(fh.anchor_x > 0);
                CHECK(fh.anchor_y > 0);
                CHECK(fh.anchor_x < im.width);
                CHECK(fh.anchor_y < im.height);
                art[pose][g][k] = {frame->image, fh.anchor_x, fh.anchor_y};
            }
        }
    }
    const auto blue = app::golondrina_facings(true, {0, 0, 255});
    CHECK(art[1][0][3].image->pixels != blue[3].frames[0]->image->pixels);
    CHECK(art[0][0][3].image->pixels != art[1][0][3].image->pixels);
    CHECK(app::ragdoll::ShipModel::make(sim::kGolondrinaKind, art) != nullptr);
}

TEST_CASE("La Golondrina uses the installed medium hull and sails 75% faster than the fleet") {
    using namespace anno;
    const auto dir = test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    app::GameSessionDriver driver(*dir);
    sim::EndlessGenParams ep;
    ep.seed = 42;
    ep.player_count = ep.human_count = 1;
    ep.map_size = sim::GenMapSize::Small;
    ep.allow_golondrina = true;
    REQUIRE(driver.start_endless(ep, false).ok());
    REQUIRE(driver.world()->allow_golondrina());
    const auto& types = driver.world()->types();
    const auto* fast = types.find_figure_type(sim::kGolondrinaKind);
    REQUIRE(fast != nullptr);
    REQUIRE(fast->nav.has_value());
    const auto* medium = types.find_figure_type(1505);
    REQUIRE(medium != nullptr);
    REQUIRE(medium->nav.has_value());
    CHECK(fast->hull_half_88 == medium->hull_half_88);
    CHECK(fast->nav->turn_step_q32 == medium->nav->turn_step_q32);
    std::uint32_t fastest = 0;
    for (std::uint32_t kind = 1501; kind <= 1508; ++kind) {
        const auto* original = types.find_figure_type(kind);
        REQUIRE(original != nullptr);
        REQUIRE(original->nav.has_value());
        fastest = std::max(fastest, original->nav->speed_q32);
    }
    CHECK(fastest == 206158432u);
    CHECK(fast->nav->speed_q32 * 4u == fastest * 7u);
    REQUIRE(driver.submit_command(sim::make_set_golondrina_cmd(false)));
    CHECK_FALSE(driver.build_game_hud_view(std::nullopt, 0, 60.0, true, true).allow_golondrina);
    CHECK(types.find_figure_type(sim::kGolondrinaKind) == fast);

    app::FigureLayer layer(*dir);
    app::LiveFigureSnapshot ship;
    ship.id = sim::FigureId{1};
    ship.kind = sim::kGolondrinaKind;
    ship.owner = driver.local_player();
    ship.dir16 = 3;
    ship.is_ship = ship.on_water = true;
    for (const auto pose : {app::FigureAction::Idle, app::FigureAction::Walk}) {
        ship.action = pose;
        const auto sprites = layer.build_sprites({ship}, std::nullopt, ship.owner, nullptr, 0);
        const auto it = std::find_if(sprites.begin(), sprites.end(), [](const auto& s) {
            return !s.frames.empty() && s.frames[0] && s.frames[0]->id.figure == sim::kGolondrinaKind;
        });
        REQUIRE(it != sprites.end());
        CHECK(it->frames[0]->id.index == (pose == app::FigureAction::Walk ? 57u : 9u));
    }
}
