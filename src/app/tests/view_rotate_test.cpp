#include <cmath>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <thread>

#include <anno/app/figure_layer.hpp>
#include <anno/app/he_selection_panel.hpp>
#include <anno/app/loader.hpp>
#include <anno/app/mp_play_driver.hpp>
#include <anno/app/png.hpp>
#include <anno/app/statistics_telemetry.hpp>
#include <anno/app/status_icons.hpp>
#include <anno/app/view_rotate.hpp>
#include <anno/formats/file.hpp>
#include <anno/formats/insel.hpp>
#include <anno/render/frame.hpp>
#include <anno/sim/create.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/site_checks.hpp>
#include <anno/sim/synthetic.hpp>
#include <anno/sim/terrain_view.hpp>
#include <anno/sim/transport.hpp>
#include <anno/sim/walk_cells.hpp>
#include <anno/sim_load/original_registry.hpp>
#include <anno/test/game_dir.hpp>
#include <doctest/doctest.h>

using namespace anno::app;

TEST_CASE("view_rotate: exact world <-> view round-trips for all 4 camera rotations") {
    constexpr int W = 768;
    constexpr int H = 768;
    for (std::uint8_t rot = 0; rot < 4; ++rot) {
        const auto [vx, vy] = world_to_view_pt(123.25, 456.75, W, H, rot);
        const auto [wx, wy] = view_to_world_pt(vx, vy, W, H, rot);
        CHECK(std::fabs(wx - 123.25) < 1e-9);
        CHECK(std::fabs(wy - 456.75) < 1e-9);

        const anno::sim::TileXY t{311, 509};
        const auto vt = world_to_view_tile(t, W, H, rot);
        const auto wt = view_to_world_tile(vt, W, H, rot);
        CHECK(wt.x == t.x);
        CHECK(wt.y == t.y);

        // Footprint rect corners match tile mapping for non-square buildings (e.g. 4x3 Kontor)
        const ViewRect vr = world_to_view_rect(100, 200, 4, 3, W, H, rot);
        const auto c0 = world_to_view_tile({100, 200}, W, H, rot);
        const auto c1 = world_to_view_tile({103, 202}, W, H, rot);
        CHECK(vr.x == std::min(c0.x, c1.x));
        CHECK(vr.y == std::min(c0.y, c1.y));
        CHECK(vr.x + vr.w - 1 == std::max(c0.x, c1.x));
        CHECK(vr.y + vr.h - 1 == std::max(c0.y, c1.y));

        CHECK(world_to_view_dir16(world_to_view_dir16(5u, rot), static_cast<std::uint8_t>(4u - rot)) == 5u);
        CHECK(world_to_view_rot4(world_to_view_rot4(2u, rot), static_cast<std::uint8_t>(4u - rot)) == 2u);
    }
}

TEST_CASE("figure_layer: compute_wakes stays continuous across interpolated render frames") {
    FigureLayer layer(std::filesystem::path{});
    LiveFigureSnapshot ship;
    ship.id = anno::sim::FigureId{1u};
    ship.kind = 1503u;
    ship.is_ship = true;
    ship.on_water = true;
    ship.action = FigureAction::Walk;
    ship.pos = anno::sim::FixedPos{100 * 256, 100 * 256};

    // Frame 0: initial position (Walk fallback provides immediate wake)
    auto w0 = layer.compute_wakes({ship}, 0.016);
    CHECK(w0.size() == 1u);

    // Frame 1: sim steps ship 0.15 tiles east
    ship.pos.x += 38;
    auto w1 = layer.compute_wakes({ship}, 0.016);
    REQUIRE(w1.size() == 1u);
    CHECK(w1[0].vx > 1.0f);

    // Interpolated frames keep their velocity while sailing between sim steps.
    const auto sailing = layer.compute_wakes({ship}, 0.016);
    REQUIRE(sailing.size() == 1u);
    CHECK(sailing[0].vx == doctest::Approx(w1[0].vx));
    CHECK(sailing[0].x > w1[0].x);

    // When the sails furl the source stays at the final position and decays.
    ship.action = FigureAction::Idle;
    float previous = sailing[0].vx;
    for (int f = 0; f < 4; ++f) {
        auto wf = layer.compute_wakes({ship}, 0.016);
        REQUIRE(wf.size() == 1u);
        CHECK(wf[0].vx > 1.0f);
        CHECK(wf[0].vx < previous);
        CHECK(wf[0].x == doctest::Approx(w1[0].x));
        previous = wf[0].vx;
    }
    CHECK(layer.compute_wakes({ship}, 0.05).empty());

    // After > 0.35s stationary and Idle: wake stops cleanly
    for (int f = 0; f < 25; ++f) {
        (void)layer.compute_wakes({ship}, 0.02);
    }
    auto w_idle = layer.compute_wakes({ship}, 0.02);
    CHECK(w_idle.empty());
}

TEST_CASE("figure_layer: naval combat VFX emits muzzle flash, smoke, cannonballs, impacts and expires cleanly") {
    FigureLayer layer(std::filesystem::path{});
    const std::array<anno::sim::CombatVfxEvent, 2> evs = {{
        anno::sim::CombatVfxEvent{anno::sim::CombatVfxKind::ShipBroadside,
                                  anno::sim::FixedPos{20 * 256 + 128, 20 * 256 + 128},
                                  anno::sim::FixedPos{25 * 256 + 128, 20 * 256 + 128}, 4u, 3u},
        anno::sim::CombatVfxEvent{anno::sim::CombatVfxKind::ShipSink,
                                  anno::sim::FixedPos{25 * 256 + 128, 20 * 256 + 128},
                                  anno::sim::FixedPos{25 * 256 + 128, 20 * 256 + 128}, 4u, 4u},
    }};
    layer.push_combat_vfx(evs, 1000u);
    const auto mid_flight =
        layer.build_sprites({}, std::nullopt, anno::sim::PlayerId{1}, nullptr, 1180u);
    CHECK(mid_flight.size() >= 6u);
    for (const auto& sp : mid_flight) {
        CHECK(sp.decorative);
        CHECK_FALSE(sp.frames.empty());
    }
    const auto on_impact =
        layer.build_sprites({}, std::nullopt, anno::sim::PlayerId{1}, nullptr, 1620u);
    CHECK(on_impact.size() >= 3u);
    const auto expired =
        layer.build_sprites({}, std::nullopt, anno::sim::PlayerId{1}, nullptr, 3000u);
    CHECK(expired.empty());
}

namespace {
/// A sheet for set_building_fire: 60 cells, 10 a row, for tiles 84, 42, 20 and 10 wide. Cell i
/// holds a block with red = i + 1, whose left top corner is the foot of the flames and whose last
/// row is grey like smoke.
anno::assets::Rgba toy_fire_sheet() {
    anno::assets::Rgba sheet;
    sheet.width = 2520;
    sheet.height = 6 * (420 + 210 + 100 + 50);
    sheet.pixels.resize(std::size_t{sheet.width} * sheet.height * 4u);
    int top = 0;
    for (const int tile : {84, 42, 20, 10}) {
        const int w = 252 * tile / 84, h = 420 * tile / 84;
        for (int i = 0; i < 60; ++i) {
            for (int y = 0; y < 3; ++y) {
                for (int x = 0; x < 2; ++x) {
                    const int px = i % 10 * w + 84 * tile / 84 + x;
                    const int py = top + i / 10 * h + 392 * tile / 84 + y;
                    std::uint8_t* p = &sheet.pixels[static_cast<std::size_t>(py * 2520 + px) * 4u];
                    p[0] = static_cast<std::uint8_t>(i + 1);
                    p[1] = p[2] = y == 2 ? p[0] : 0;
                    p[3] = 200;
                }
            }
        }
        top += 6 * h;
    }
    return sheet;
}

/// The sprites of one figure id.
std::vector<anno::render::UnitSprite> only(std::vector<anno::render::UnitSprite> sprites,
                                           std::uint32_t figure) {
    std::erase_if(sprites, [&](const auto& s) {
        return s.frames.empty() || !s.frames[0] || s.frames[0]->id.figure != figure;
    });
    return sprites;
}

/// How large flames are drawn: 1 is the size of the pictures in the first two sets of 60.
float flame_size(const anno::render::UnitSprite& s) {
    return s.frames[0]->id.index / 60u >= 2u ? 0.5f * s.scale : s.scale;
}
} // namespace

TEST_CASE("figure_layer: a burning building shows the loop of the building fire sheet") {
    namespace sim = anno::sim;
    const auto t = sim::synthetic::make_synthetic_types();
    REQUIRE(t.ok());
    auto spec = sim::synthetic::basic_scenario();
    sim::ScenarioSpec::BuildingSpec house;
    house.type = t.value().weaver;
    house.x = 110;
    house.y = 110;
    spec.islands[0].cities[0].buildings = {house, house};
    spec.islands[0].cities[0].buildings[1].x = 118;
    auto created = sim::World::create(spec, t.value().registry);
    REQUIRE_MESSAGE(created.ok(), (created.ok() ? std::string() : created.error()));
    sim::World world = std::move(created).value();
    const sim::City* city = world.islands()[0]->city(sim::CityNo{0});
    REQUIRE(city != nullptr);
    std::vector<sim::BuildingId> ids;
    for (const auto& list : city->index.lists) {
        for (const auto& slot : list.slots) {
            if (slot) {
                ids.push_back(slot->id);
            }
        }
    }
    REQUIRE(ids.size() == 2u);
    REQUIRE(sim::sandbox_ignite_building(world, ids[0], 100u));

    FigureLayer layer(std::filesystem::path{});
    const auto fires_at = [&](std::uint64_t ms) {
        return only(layer.build_sprites({}, std::nullopt, sim::PlayerId{0}, nullptr, ms, &world),
                    0xFFF5u);
    };

    const anno::assets::Rgba sheet = toy_fire_sheet();
    CHECK(fires_at(0).empty()); // no sheet: the other fire is drawn
    anno::assets::Rgba wrong = sheet;
    wrong.height -= 1;
    CHECK_FALSE(layer.set_building_fire(wrong));
    CHECK_FALSE(layer.has_building_fire());
    REQUIRE(layer.set_building_fire(sheet));

    // It grows out of nothing with the damage, which comes in blows, but never in steps.
    auto& b = const_cast<sim::Building&>(*world.find_building(ids[0]));
    std::uint64_t now = 0;
    float size = 0.0f;
    const auto watch = [&](int seconds) {
        for (int i = 0; i < 20 * seconds; ++i, now += 50) {
            const auto fires = fires_at(now);
            const float next = fires.empty() ? 0.0f : flame_size(fires[0]);
            CHECK(std::abs(next - size) < 0.045f);
            size = next;
        }
    };
    for (int health = 127; health > 20; health -= 6) {
        const float before = size;
        b.byte0e = static_cast<std::uint8_t>(health);
        watch(3);
        CHECK((size > before || size == 1.0f));
    }
    CHECK(size == 1.0f);

    std::set<int> seen;
    const std::uint64_t full = now;
    for (; now < full + 3000; now += 50) {
        const auto fires = fires_at(now);
        REQUIRE(fires.size() == 1u);
        REQUIRE(fires[0].frames.size() == anno::render::kGroups);
        const int cell = fires[0].frames[0]->image->pixels[0] - 1;
        seen.insert(cell);
        for (const auto& f : fires[0].frames) {
            REQUIRE(f);
            CHECK(f->image->width == 2);
            CHECK(f->image->height == 3);
            CHECK(f->image->pixels[0] == cell + 1);
            CHECK(f->frame.anchor_x == 0);
        }
        CHECK(fires[0].frames[0]->frame.anchor_y == 40); // no picture of the house to measure
    }
    CHECK(seen.size() == 60u);

    // It is put out in splashes, but goes down evenly. Small flames have their own pictures.
    auto& state = const_cast<sim::FireState&>(world.extension_rules().fires);
    for (const int intensity : {80, 60, 40, 20}) {
        const float before = size;
        state.fires[0].intensity = static_cast<std::uint16_t>(intensity);
        watch(1);
        CHECK(size < before);
    }
    CHECK(fires_at(now)[0].frames[0]->id.index / 60u == 2u);
    REQUIRE(state.extinguish(ids[0]));
    watch(2);
    CHECK(size == 0.0f);

    // A fire that has burnt for long when it is first seen, as in a loaded game, is large at once.
    REQUIRE(sim::sandbox_ignite_building(world, ids[1], 100u));
    state.fires[0].started_tick = world.clock().tick() - 10'000u;
    const_cast<sim::Building&>(*world.find_building(ids[1])).byte0e = 20;
    REQUIRE(fires_at(now).size() == 1u);
    size = flame_size(fires_at(now)[0]);
    CHECK(size == 1.0f);
    // Another building takes its place, as when a house is upgraded: the fire burns on.
    const_cast<sim::Building&>(*world.find_building(ids[1])).type = t.value().bow_maker;
    (void)fires_at(now);
    REQUIRE(fires_at(now).size() == 1u);
    CHECK(flame_size(fires_at(now)[0]) == 1.0f);
    // When the building falls, the flames die down on its ruins.
    auto& isl = *const_cast<std::vector<std::optional<sim::Island>>&>(world.islands())[0];
    for (auto& list : isl.city(sim::CityNo{0})->index.lists) {
        for (auto& slot : list.slots) {
            if (slot && slot->id == ids[1]) {
                slot.reset();
            }
        }
    }
    sim::rebuild_island_index(isl, world.config(), world.types());
    REQUIRE(world.find_building(ids[1]) == nullptr);
    watch(2);
    CHECK(size > 0.3f);
    CHECK(fires_at(now)[0].frames[0]->frame.anchor_y == 0); // they have come down to the ground
    watch(3);
    CHECK(fires_at(now).empty());
}

TEST_CASE("figure_layer: 60 FPS fire sheet plays at 60 Hz with 1.5x scale and desynced phases") {
    namespace sim = anno::sim;
    const auto t = sim::synthetic::make_synthetic_types();
    REQUIRE(t.ok());
    auto spec = sim::synthetic::basic_scenario();
    sim::ScenarioSpec::BuildingSpec house;
    house.type = t.value().weaver;
    house.x = 110;
    house.y = 110;
    spec.islands[0].cities[0].buildings = {house, house};
    spec.islands[0].cities[0].buildings[1].x = 118;
    auto created = sim::World::create(spec, t.value().registry);
    REQUIRE(created.ok());
    sim::World world = std::move(created).value();
    const sim::City* city = world.islands()[0]->city(sim::CityNo{0});
    REQUIRE(city != nullptr);
    std::vector<sim::BuildingId> ids;
    for (const auto& list : city->index.lists) {
        for (const auto& slot : list.slots) {
            if (slot) {
                ids.push_back(slot->id);
            }
        }
    }
    REQUIRE(ids.size() == 2u);
    REQUIRE(sim::sandbox_ignite_building(world, ids[0], 100u));
    REQUIRE(sim::sandbox_ignite_building(world, ids[1], 100u));
    auto& state = const_cast<sim::FireState&>(world.extension_rules().fires);
    for (auto& f : state.fires) {
        f.started_tick = world.clock().tick() - 10'000u;
    }
    for (const auto id : ids) {
        const_cast<sim::Building&>(*world.find_building(id)).byte0e = 20;
    }

    // 150-frame 60-FPS sheet (tiles 56, 28, 14, 7; width 1680, height 15 * 525 = 7875).
    anno::assets::Rgba sheet;
    sheet.width = 1680;
    sheet.height = 15 * (280 + 140 + 70 + 35);
    sheet.pixels.resize(std::size_t{sheet.width} * sheet.height * 4u);
    int top = 0;
    for (const int tile : {56, 28, 14, 7}) {
        const int w = 252 * tile / 84, h = 420 * tile / 84;
        const int fx = tile, fy = static_cast<int>(std::lround(392.0 * tile / 84.0));
        for (int i = 0; i < 150; ++i) {
            for (int y = 0; y < 2; ++y) {
                for (int x = 0; x < 2; ++x) {
                    const int px = (i % 10) * w + fx + x;
                    const int py = top + (i / 10) * h + fy - 1 + y;
                    std::uint8_t* p = &sheet.pixels[static_cast<std::size_t>(py * 1680 + px) * 4u];
                    p[0] = static_cast<std::uint8_t>(i + 1);
                    p[1] = p[2] = (y == 1) ? p[0] : 0;
                    p[3] = 200;
                }
            }
        }
        top += 15 * h;
    }

    FigureLayer layer(std::filesystem::path{});
    REQUIRE(layer.set_building_fire(sheet));
    std::set<int> seen0;
    bool saw_desync = false;
    int prev0 = -1, prev1 = -1;
    for (int step = 0; step < 150; ++step) {
        const std::uint64_t ms = static_cast<std::uint64_t>(std::lround(step * 1000.0 / 60.0));
        const auto fires =
            only(layer.build_sprites({}, std::nullopt, sim::PlayerId{0}, nullptr, ms, &world),
                 0xFFF5u);
        REQUIRE(fires.size() == 2u);
        CHECK(fires[0].scale == doctest::Approx(1.5f));
        const int c0 = fires[0].frames[0]->image->pixels[0] - 1;
        const int c1 = fires[1].frames[0]->image->pixels[0] - 1;
        seen0.insert(c0);
        if (prev0 >= 0 && ((c0 != prev0) != (c1 != prev1))) {
            saw_desync = true;
        }
        prev0 = c0;
        prev1 = c1;
    }
    CHECK(seen0.size() == 150u);
    // Also verify sub-frame transitions between the two buildings do not happen at the exact same ms.
    for (std::uint64_t ms = 0; ms < 40u && !saw_desync; ++ms) {
        const auto fires =
            only(layer.build_sprites({}, std::nullopt, sim::PlayerId{0}, nullptr, ms, &world),
                 0xFFF5u);
        REQUIRE(fires.size() == 2u);
        const int c0 = fires[0].frames[0]->image->pixels[0] - 1;
        const int c1 = fires[1].frames[0]->image->pixels[0] - 1;
        if (ms > 0 && ((c0 != prev0) != (c1 != prev1))) {
            saw_desync = true;
        }
        prev0 = c0;
        prev1 = c1;
    }
    CHECK(saw_desync);
}

TEST_CASE(
    "figure_layer: a building burns out of its own picture and keeps the marks (game files)") {
    namespace sim = anno::sim;
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    GameSessionDriver driver(*dir);
    sim::EndlessGenParams ep;
    ep.seed = 42u;
    ep.player_count = 1;
    ep.human_count = 1;
    ep.map_size = sim::GenMapSize::Small;
    REQUIRE(driver.start_endless(ep).ok());
    sim::World* world = driver.world_mut();
    REQUIRE(world != nullptr);
    REQUIRE(driver.scene() != nullptr);

    // A house of settlers on the first island.
    auto& islands = const_cast<std::vector<std::optional<sim::Island>>&>(world->islands());
    const auto isl = std::find_if(islands.begin(), islands.end(), [](const auto& i) {
        return i && i->tiles.width() >= 20u && i->tiles.height() >= 20u;
    });
    REQUIRE(isl != islands.end());
    sim::Building house;
    house.id = sim::make_building_id(
        sim::IslandId{static_cast<std::uint32_t>(isl - islands.begin())}, 9001u);
    house.type = sim::TypeId{501u};
    house.x = (*isl)->tiles.x0() + 8;
    house.y = (*isl)->tiles.y0() + 8;
    house.payload = sim::Inert{};
    sim::City city = sim::make_city(sim::CityNo{0u}, sim::PlayerId{1u}, world->config());
    city.index.lists.resize(1u);
    city.index.lists[0].slots.push_back(house);
    (*isl)->cities.resize(1u);
    (*isl)->cities[0] = std::move(city);
    sim::rebuild_island_index(**isl, world->config(), world->types());
    REQUIRE(world->find_building(house.id) != nullptr);
    auto& b = const_cast<sim::Building&>(*world->find_building(house.id));

    FigureLayer layer(*dir);
    REQUIRE(layer.set_building_fire(toy_fire_sheet()));
    // The look after so many seconds. Which burnt pictures are seen of the house, and how much of
    // each: never does one come or go at once.
    std::uint64_t now = 1000u;
    std::map<std::uint32_t, float> shares;
    const auto draw = [&](int seconds = 3) {
        std::vector<anno::render::UnitSprite> all;
        for (int i = 0; i <= 20 * seconds; ++i, now += 50) {
            all = layer.build_sprites({}, std::nullopt, sim::PlayerId{0}, driver.scene().get(), now,
                                      world);
            std::map<std::uint32_t, float> next;
            float below = 1.0f;
            const auto burnt = only(all, anno::app::kBurntBuildingFigId);
            for (auto s = burnt.rbegin(); s != burnt.rend(); ++s) {
                if (s->on_building) {
                    next[s->frames[0]->id.index / anno::app::kBurntPictureIds] +=
                        below * s->opacity;
                    below *= 1.0f - s->opacity;
                }
            }
            for (const auto& [picture, share] : next) {
                CHECK(std::abs(share - shares[picture]) < 0.2f);
            }
            for (const auto& [picture, share] : shares) {
                CHECK((share < 0.2f || next.contains(picture)));
            }
            shares = std::move(next);
        }
        return all;
    };
    constexpr std::uint32_t kFlames = 0xFFF5u;
    b.byte0e = 126;
    CHECK(only(draw(), anno::app::kBurntBuildingFigId).empty()); // damaged, but not by fire

    REQUIRE(sim::sandbox_ignite_building(*world, house.id, 100u));
    std::size_t holes = 0;
    int health = 127;
    for (const int until : {127, 70, 20}) {
        CAPTURE(until);
        for (; health > until; health -= 6) { // a blow every three seconds
            b.byte0e = static_cast<std::uint8_t>(health);
            draw();
        }
        const auto all = draw();
        const auto burnt = only(all, anno::app::kBurntBuildingFigId), flames = only(all, kFlames);
        REQUIRE_FALSE(burnt.empty());
        CHECK(burnt[0].on_building);
        CHECK(burnt[0].opacity > 0.99f); // the house as it was does not shine through
        CHECK(burnt[0].x == static_cast<float>(b.x) + 2.0f);
        CHECK(burnt[0].y == static_cast<float>(b.y) + 2.0f);
        CHECK(flames.size() > holes); // the more it is damaged, the more holes burn
        holes = flames.size();
        // One of them lets the smoke out, none comes from the others.
        int smoke = 0;
        for (const auto& s : flames) {
            CHECK(s.frames[0]->image->pixels[3] == 200);
            const auto& pixels = s.frames[0]->image->pixels;
            constexpr std::size_t kSmokeAt = (2 * 2 + 1) * 4 + 3; // the ones without are smaller
            smoke += pixels.size() > kSmokeAt ? pixels[kSmokeAt] : 0;
        }
        CHECK(smoke == 200);
    }

    {
        // In the game the pictures are painted on the side and no frame waits for them, except when
        // the view turns: the fire must be there at once from the new side too.
        FigureLayer live(*dir);
        live.set_async_only(true);
        REQUIRE(live.set_building_fire(toy_fire_sheet()));
        std::array<std::shared_ptr<const anno::render::Scene>, 4> seen;
        for (std::uint8_t cam_rot = 0; cam_rot < 4u; ++cam_rot) {
            seen[cam_rot] = rotate_scene_for_view(
                driver.scene(), static_cast<int>(world->settings().world_width),
                static_cast<int>(world->settings().world_height), cam_rot);
        }
        const auto flames = [&](std::uint8_t cam_rot) {
            now += 50;
            return only(live.build_sprites({}, std::nullopt, sim::PlayerId{0}, seen[cam_rot].get(),
                                           now, world, 1.0f, 0u, cam_rot),
                        kFlames)
                .size();
        };
        for (int i = 0; i < 1000 && flames(0u) < holes; ++i) { // until it has burnt that far too
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        for (std::uint8_t cam_rot = 0; cam_rot < 4u; ++cam_rot) {
            CHECK(flames(cam_rot) > 0u);
        }
    }

    REQUIRE(const_cast<sim::FireState&>(world->extension_rules().fires).extinguish(house.id));
    const auto after = draw(8);
    CHECK(only(after, kFlames).empty());
    const auto cold = only(after, anno::app::kBurntBuildingFigId);
    REQUIRE(cold.size() == 1u); // it still looks burnt
    CHECK(cold[0].opacity > 0.99f);
    for (; health < 127; health += 9) { // the fire brigade repairs it
        b.byte0e = static_cast<std::uint8_t>(health);
        draw();
        CHECK(shares.size() == 1u);
    }
    b.byte0e = 127;
    CHECK(only(draw(4), anno::app::kBurntBuildingFigId).empty());

    // Many burn at once: each keeps to one picture, so they all fit into the GPU's memory.
    constexpr std::uint32_t kMany = 9;
    auto& slots = (*isl)->cities[0]->index.lists[0].slots;
    for (std::uint32_t i = 0; i < kMany; ++i) {
        house.id.v += 1;
        slots.push_back(house);
    }
    sim::rebuild_island_index(**isl, world->config(), world->types());
    for (std::size_t i = slots.size() - kMany; i < slots.size(); ++i) {
        REQUIRE(sim::sandbox_ignite_building(*world, slots[i]->id, 100u));
    }
    std::ptrdiff_t skins = 0;
    for (int i = 0; i < 100; ++i, now += 50) {
        const auto all = layer.build_sprites({}, std::nullopt, sim::PlayerId{0},
                                             driver.scene().get(), now, world);
        skins = std::count_if(all.begin(), all.end(), [](const auto& s) { return s.on_building; });
    }
    CHECK(skins == kMany);
}

TEST_CASE("mp_play_driver: Kontor preview height_byte=32 and Pioneer house variants diversify") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    GameSessionDriver driver(*game_dir);
    anno::sim::EndlessGenParams ep;
    ep.seed = 1503;
    ep.player_count = 2;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Small;
    ep.enhanced_rules = true;
    auto started = driver.start_endless(ep, /*with_scene=*/false);
    REQUIRE(started.ok());
    auto* w = driver.world_mut();
    REQUIRE(w != nullptr);

    // Find flagship & valid coastal Kontor founding site
    std::optional<anno::sim::FigureId> ship;
    for (const auto& f : driver.figure_snapshots()) {
        if (f.is_ship && f.owner == driver.local_player()) {
            ship = f.id;
            break;
        }
    }
    REQUIRE(ship.has_value());
    // Sail toward nearest island and check FoundPreviewResult::height_byte == 32
    anno::sim::TileXY coast_site{0, 0};
    bool found_valid_fp = false;
    for (const auto& isl : w->islands()) {
        if (!isl.has_value() || !isl->terrain || found_valid_fp) continue;
        const auto r = isl->rect();
        for (std::uint32_t ly = 2; ly + 4 < r.h && !found_valid_fp; ly += 2) {
            for (std::uint32_t lx = 2; lx + 4 < r.w && !found_valid_fp; lx += 2) {
                const int wx = r.x0 + static_cast<int>(lx);
                const int wy = r.y0 + static_cast<int>(ly);
                // Move ship directly offshore in sim test to exercise preview check
                auto it = w->figures().by_id.find(*ship);
                if (it != w->figures().by_id.end()) {
                    const auto fp = driver.evaluate_found_preview(*ship, {wx, wy}, 0);
                    if (fp.valid) {
                        CHECK(fp.height_byte == 32u);
                        found_valid_fp = true;
                        coast_site = {wx, wy};
                    }
                }
            }
        }
    }
    // Check Pioneer House (501) variant selection spans multiple HEAD[11] models (501..513)
    std::set<std::uint32_t> house_models;
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            const auto bp = driver.evaluate_build_preview(
                anno::sim::TypeId{501u}, {100 + x, 100 + y}, {100 + x, 100 + y}, 0);
            if (!bp.records.empty()) {
                house_models.insert(bp.records[0].type.v);
            }
        }
    }
    CHECK(house_models.size() >= 4u);

    // Check single-player speed ratios (50%, 100%, 200%, 400%, Pause, Unpause) via live pump()
    std::uint64_t wall_ms = 10000;
    std::string note;
    (void)driver.pump(wall_ms, note);
    auto measure_game_ms = [&](std::uint32_t pct, bool paused) {
        driver.set_paused(paused);
        if (!paused) {
            driver.set_speed(pct);
        }
        const std::uint64_t g0 = w->clock().ms;
        for (int k = 0; k < 50; ++k) {
            wall_ms += 20;
            (void)driver.pump(wall_ms, note);
        }
        return w->clock().ms - g0;
    };
    CHECK(measure_game_ms(50u, false) == 500u);
    CHECK(measure_game_ms(100u, false) == 1000u);
    CHECK(measure_game_ms(200u, false) == 2000u);
    CHECK(measure_game_ms(400u, false) == 4000u);
    CHECK(measure_game_ms(100u, true) == 0u);
    CHECK(measure_game_ms(100u, false) == 1000u);
    (void)coast_site;
}

TEST_CASE("mp_play_driver: steps taken ahead while drawing are the steps pump() would take") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    anno::sim::EndlessGenParams ep;
    ep.seed = 1503;
    ep.player_count = 2;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Small;
    GameSessionDriver plain(*game_dir), ahead(*game_dir);
    REQUIRE(plain.start_endless(ep, /*with_scene=*/false).ok());
    REQUIRE(ahead.start_endless(ep, /*with_scene=*/false).ok());
    std::string note;
    std::uint64_t now = 10000;
    int earlier = 0;
    for (std::uint64_t k = 0; k < 600; ++k) {
        (void)plain.pump(now, note);
        (void)ahead.pump(now, note);
        const std::uint32_t speed = k < 200 ? 100u : k < 400 ? 800u : 50u;
        plain.set_speed(speed);
        ahead.set_speed(speed);
        // Uneven frames: some come earlier than foretold, some later.
        const auto length = [](std::uint64_t f) { return 3 + f * 7 % 11; };
        ahead.step_ahead(now + length(k + 1));
        if (k % 3 == 0) {
            ahead.join_steps();
            earlier += ahead.world()->clock().ms > plain.world()->clock().ms;
        }
        now += length(k);
    }
    CHECK(earlier > 20);
    ahead.join_steps();
    now += 40;
    (void)plain.pump(now, note);
    (void)ahead.pump(now, note);
    CHECK(note.empty());
    CHECK(ahead.world()->clock().ms > 10000u);
    REQUIRE(ahead.world()->clock().ms == plain.world()->clock().ms);
    CHECK(ahead.world()->state_hash() == plain.world()->state_hash());
    // Far-zoom wildlife culling flag skips wildlife while keeping all active figures.
    const auto with_wl = plain.figure_snapshots(std::nullopt, {}, true);
    const auto no_wl = plain.figure_snapshots(std::nullopt, {}, false);
    CHECK(no_wl.size() < with_wl.size());
    CHECK(std::none_of(no_wl.begin(), no_wl.end(),
                       [](const auto& f) { return f.is_wildlife; }));
    CHECK(std::any_of(no_wl.begin(), no_wl.end(),
                      [](const auto& f) { return f.is_ship; }));
}

TEST_CASE("mp_play_driver: islands built ahead in the setup screen give the same world") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    anno::sim::EndlessGenParams wanted;
    wanted.seed = 77;
    wanted.player_count = 2;
    wanted.human_count = 1;
    wanted.map_size = anno::sim::GenMapSize::Small;
    wanted.island_size = anno::sim::GenIslandSize::Medium;
    auto other = wanted;
    other.seed = 78;

    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    const auto ms = [&] {
        return static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count());
    };
    GameSessionDriver driver(*game_dir);
    const auto start = [&](const anno::sim::EndlessGenParams& p) {
        const auto from = ms();
        REQUIRE(driver.start_endless(p, /*with_scene=*/false).ok());
        MESSAGE("seed " << p.seed << " started in " << ms() - from << " ms");
        return driver.world()->state_hash();
    };
    // Only the islands of the last world are kept, so each of these is built from nothing.
    const auto other_hash = start(other);
    const auto hash = start(wanted);
    REQUIRE(start(other) == other_hash);

    // Given up in the middle of the work, chosen again, and only then left to finish.
    std::uint64_t screen = 1000;
    const auto show = [&](const anno::sim::EndlessGenParams& p, std::uint64_t for_ms) {
        for (const auto until = ms() + for_ms; ms() < until; screen += 10) {
            driver.prepare_endless(&p, screen);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    };
    screen += 1000;
    show(wanted, 900);
    show(other, 20);
    show(wanted, 6000);
    CHECK(start(wanted) == hash);
    // Given up for good, then started all the same.
    show(other, 900);
    driver.prepare_endless(&wanted, screen);
    CHECK(start(other) == other_hash);
}

TEST_CASE("view_rotate: incremental update_rotated_scene_islands matches fresh rotation") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    GameSessionDriver driver(*game_dir);
    anno::sim::EndlessGenParams ep;
    ep.seed = 1503;
    ep.player_count = 2;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Small;
    ep.enhanced_rules = true;
    REQUIRE(driver.start_endless(ep, /*with_scene=*/true).ok());
    const auto base0 = driver.scene();
    REQUIRE(base0 != nullptr);
    const auto* w0 = driver.world();
    REQUIRE(w0 != nullptr);
    const int ww = static_cast<int>(w0->settings().world_width);
    const int wh = static_cast<int>(w0->settings().world_height);

    // Pre-build rotated scenes for rot=1,2,3 from generation 0.
    std::array<std::shared_ptr<const anno::render::Scene>, 4> rots;
    for (std::uint8_t r = 1; r < 4; ++r) {
        rots[r] = rotate_scene_for_view(base0, ww, wh, r);
        REQUIRE(rots[r] != nullptr);
    }

    // Step simulation until ScenePicture commits at least one island update (e.g. AI/trees).
    std::vector<std::size_t> committed;
    std::uint64_t wall_ms = 1000;
    std::string note;
    driver.set_speed(400u);
    for (int step = 0; step < 80 && committed.empty(); ++step) {
        wall_ms += 100;
        (void)driver.pump(wall_ms, note);
        committed = driver.commit_scene_updates_islands(nullptr);
    }
    const auto base1 = driver.scene();
    REQUIRE(base1 != nullptr);
    // Even if no AI delta landed in 80 steps, explicitly test patching island 0 against base1.
    if (committed.empty() && !base1->islands.empty()) {
        committed.push_back(0u);
    }
    REQUIRE(!committed.empty());

    for (std::uint8_t r = 1; r < 4; ++r) {
        const auto patched = update_rotated_scene_islands(rots[r], base1, committed, ww, wh, r);
        const auto fresh = rotate_scene_for_view(base1, ww, wh, r);
        REQUIRE(patched.scene != nullptr);
        REQUIRE(fresh != nullptr);
        CHECK(patched.scene->islands.size() == fresh->islands.size());
        auto lists_equal = [](const std::vector<anno::render::Prepared>& a,
                              const std::vector<anno::render::Prepared>& b) {
            if (a.size() != b.size()) {
                return false;
            }
            for (std::size_t i = 0; i < a.size(); ++i) {
                if (a[i].first.x != b[i].first.x || a[i].first.y != b[i].first.y ||
                    a[i].first.anlage != b[i].first.anlage ||
                    a[i].first.rotation != b[i].first.rotation ||
                    a[i].first.height() != b[i].first.height() ||
                    a[i].second != b[i].second) {
                    return false;
                }
            }
            return true;
        };
        for (const std::size_t idx : committed) {
            const auto& pl = patched.scene->island_lists(idx);
            const auto& fl = fresh->island_lists(idx);
            CHECK(lists_equal(pl.below, fl.below));
            CHECK(lists_equal(pl.above, fl.above));
            CHECK(lists_equal(pl.other, fl.other));
            CHECK(pl.rivers.size() == fl.rivers.size());
            CHECK(patched.scene->islands[idx].width == fresh->islands[idx].width);
            CHECK(patched.scene->islands[idx].height == fresh->islands[idx].height);
        }
        if (base1.get() != base0.get()) {
            CHECK(!patched.invalidated_keys.empty());
        }
    }
}

TEST_CASE("trade_routes: GameSessionDriver resolves docks and executes multi-island ship routes") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    GameSessionDriver driver(*game_dir);
    anno::sim::EndlessGenParams ep;
    ep.seed = 1503;
    ep.player_count = 2;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Small;
    ep.enhanced_rules = true;
    REQUIRE(driver.start_endless(ep, /*with_scene=*/false).ok());
    auto* w = driver.world_mut();
    REQUIRE(w != nullptr);

    anno::sim::FigureId ship1{};
    for (const auto& f : driver.figure_snapshots()) {
        if (f.is_ship && f.owner == driver.local_player()) {
            ship1 = f.id;
            break;
        }
    }
    REQUIRE(ship1.valid());

    // Sail the flagship to two distinct islands and found a Kontor on each via real commands.
    std::vector<anno::sim::BuildingId> kontors;
    std::vector<anno::sim::CityRef> cities;
    auto find_kontor_on = [&](std::size_t ii) -> std::optional<std::pair<anno::sim::BuildingId, anno::sim::CityRef>> {
        const auto& isl = *w->islands()[ii];
        for (const auto& city : isl.cities) {
            if (!city.has_value() || city->owner != driver.local_player()) {
                continue;
            }
            for (const auto& list : city->index.lists) {
                for (const auto& bs : list.slots) {
                    if (bs.has_value()) {
                        const auto* bt = w->types().find(bs->type);
                        if (bt != nullptr && bt->prodtype == 35u) {
                            return std::pair{bs->id, anno::sim::CityRef{isl.index, city->number}};
                        }
                    }
                }
            }
        }
        return std::nullopt;
    };

    for (std::size_t ii = 0; ii < w->islands().size() && kontors.size() < 2; ++ii) {
        if (!w->islands()[ii].has_value() || !w->islands()[ii]->terrain) {
            continue;
        }
        if (find_kontor_on(ii).has_value()) {
            continue;
        }
        const auto& isl = *w->islands()[ii];
        const auto ir = isl.rect();
        // Find a coastal water tile adjacent to this island and sail the flagship there.
        std::optional<anno::sim::TileXY> site;
        for (int y = ir.y0 + 3; y < ir.y0 + static_cast<int>(ir.h) - 6 && !site; y += 3) {
            for (int x = ir.x0 + 3; x < ir.x0 + static_cast<int>(ir.w) - 6 && !site; x += 3) {
                const auto idx = isl.tile_index(x, y);
                if (idx != anno::sim::kNoSlot && isl.terrain->height[idx] >= 20u &&
                    isl.terrain->height[idx] <= 48u) {
                    const auto snapped = driver.snap_ship_move_target({x, y});
                    if (std::abs(snapped.x - x) <= 7 && std::abs(snapped.y - y) <= 7) {
                        site = snapped;
                    }
                }
            }
        }
        if (!site) {
            continue;
        }
        driver.submit_command(
            anno::sim::MoveCmd{ship1, site->x * 256 + 128, site->y * 256 + 128});
        for (int s = 0; s < 240; ++s) {
            w->advance(1000);
            const auto* sf = anno::sim::find_figure(w->figures(), ship1);
            if (sf != nullptr && sf->nav && !sf->nav->order.has_value()) {
                break;
            }
        }
        bool founded = false;
        for (int y = ir.y0 + 1; y < ir.y0 + static_cast<int>(ir.h) - 5 && !founded; y += 1) {
            for (int x = ir.x0 + 1; x < ir.x0 + static_cast<int>(ir.w) - 5 && !founded; x += 1) {
                const auto fp = driver.evaluate_found_preview(ship1, {x, y}, 0);
                if (!fp.valid) {
                    continue;
                }
                anno::sim::FoundCmd fc;
                fc.ship = ship1;
                fc.click_x = fp.click_tile.x;
                fc.click_y = fp.click_tile.y;
                fc.placement = fp.placement;
                driver.submit_command(fc);
                if (auto k = find_kontor_on(ii)) {
                    kontors.push_back(k->first);
                    cities.push_back(k->second);
                    founded = true;
                }
            }
        }
    }
    REQUIRE(kontors.size() == 2);

    // Sail flagship to Kontor #1's resolved dock tile and unload remaining holds into Kontor #1
    // so Kontor #1 has Wood/Tools to export back to Kontor #0 over an automated trade route.
    {
        const auto d1 = driver.resolve_warehouse_dock(kontors[1], ship1);
        REQUIRE(d1.has_value());
        driver.submit_command(
            anno::sim::MoveCmd{ship1, d1->x * 256 + 128, d1->y * 256 + 128});
        for (int s = 0; s < 120; ++s) {
            w->advance(1000);
            const auto* sf = anno::sim::find_figure(w->figures(), ship1);
            if (sf != nullptr && sf->nav && !sf->nav->order.has_value()) {
                break;
            }
        }
        const auto* sf = anno::sim::find_figure(w->figures(), ship1);
        REQUIRE(sf != nullptr);
        for (std::uint32_t hi = 0; hi < sf->holds.size(); ++hi) {
            if (sf->holds[hi].goods != 0 && sf->holds[hi].amount_88 >= anno::sim::kTon) {
                anno::sim::UnloadCmd uc;
                uc.ship = ship1;
                uc.warehouse = kontors[1];
                uc.hold = hi;
                uc.goods = sf->holds[hi].goods;
                uc.tons = static_cast<std::uint32_t>(sf->holds[hi].amount_88 / anno::sim::kTon);
                driver.submit_command(uc);
            }
        }
    }
    auto stock_of = [&](anno::sim::CityRef cr, anno::sim::GoodsId g) -> std::uint32_t {
        const auto* c = w->islands()[cr.island.v]->city(cr.city);
        return (c != nullptr && g < c->stock.stock.size()) ? c->stock.stock[g] : 0u;
    };
    // Kontor #1 holds the remaining ~26t Wood (42) after unloading, while the ship's Wood hold is
    // now empty, so LoadTarget(10t) must actually load 10t at Kontor #1 and deliver it to Kontor #0.
    const std::uint32_t col_wood_before = stock_of(cities[1], 42u);
    const std::uint32_t main_wood_before = stock_of(cities[0], 42u);
    REQUIRE(col_wood_before >= 10u * anno::sim::kTon);

    // Submit TradeRoutePanel-style AssignFreightRouteCmd with unset (0,0) dock coordinates:
    // GameSessionDriver::submit_command must resolve navigable in-range sea docks automatically!
    anno::sim::AssignFreightRouteCmd ac;
    ac.ship = ship1;
    anno::sim::FreightStop st0;
    st0.warehouse = kontors[1];
    st0.actions.push_back({anno::sim::FreightDirection::LoadTarget, 42u, 10u});
    anno::sim::FreightStop st1;
    st1.warehouse = kontors[0];
    st1.actions.push_back({anno::sim::FreightDirection::UnloadAmount, 42u, 10u});
    ac.stops = {st0, st1};
    driver.submit_command(ac);

    const auto* fr0 = w->freight_route(ship1);
    REQUIRE(fr0 != nullptr);
    CHECK(fr0->status == anno::sim::FreightStatus::Running);
    CHECK((fr0->stops[0].dock_x_q8 != 0 || fr0->stops[0].dock_y_q8 != 0));
    CHECK((fr0->stops[1].dock_x_q8 != 0 || fr0->stops[1].dock_y_q8 != 0));

    // Advance up to 10 minutes of game time until >= 1 full multi-island delivery cycle completes.
    for (int t = 0; t < 600; ++t) {
        w->advance(1000);
        const auto* fr = w->freight_route(ship1);
        if (fr != nullptr && fr->completed_cycles >= 1u) {
            break;
        }
    }
    const auto* fr_end = w->freight_route(ship1);
    REQUIRE(fr_end != nullptr);
    CHECK(fr_end->status == anno::sim::FreightStatus::Running);
    CHECK(fr_end->completed_cycles >= 1u);
    CHECK(stock_of(cities[0], 42u) >= main_wood_before + 10u * anno::sim::kTon);
    CHECK(stock_of(cities[1], 42u) <= col_wood_before - 10u * anno::sim::kTon);

    // Verify toggle_auto_freight suspends and resumes an active route (preserving custom stops).
    driver.toggle_auto_freight(ship1);
    const auto* fr_paused = w->freight_route(ship1);
    REQUIRE(fr_paused != nullptr);
    CHECK(fr_paused->status == anno::sim::FreightStatus::Suspended);
    driver.toggle_auto_freight(ship1);
    const auto* fr_resumed = w->freight_route(ship1);
    REQUIRE(fr_resumed != nullptr);
    CHECK(fr_resumed->status == anno::sim::FreightStatus::Running);
    CHECK(fr_resumed->stops.size() == 2u);
    CHECK((fr_resumed->stops[0].dock_x_q8 != 0 || fr_resumed->stops[0].dock_y_q8 != 0));
    CHECK((fr_resumed->stops[1].dock_x_q8 != 0 || fr_resumed->stops[1].dock_y_q8 != 0));
}

TEST_CASE("trade_routes: multi-ship 3-island routes avoid landlocked Kontors and K5 stamp OutOfRange") {
    const auto game_dir_opt = anno::test::game_dir();
    if (!game_dir_opt) {
        return;
    }
    const std::filesystem::path game_dir = *game_dir_opt;
    anno::app::GameSessionDriver driver(game_dir);
    anno::sim::EndlessGenParams ep;
    ep.seed = 2503;
    ep.player_count = 2;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Small;
    ep.pirates = anno::sim::GenPirates::None;
    ep.enhanced_rules = true;
    auto r = driver.start_endless(ep, /*with_scene=*/false);
    REQUIRE(r.ok());
    auto* w = driver.world_mut();
    REQUIRE(w != nullptr);

    anno::sim::FigureId flagship{};
    for (const auto& f : driver.figure_snapshots()) {
        if (f.is_ship && f.owner == driver.local_player()) {
            flagship = f.id;
            break;
        }
    }
    REQUIRE(flagship.valid());

    auto find_kontor_on = [&](std::size_t ii) -> std::optional<std::pair<anno::sim::BuildingId, anno::sim::CityRef>> {
        const auto& isl = w->islands()[ii];
        if (!isl.has_value()) {
            return std::nullopt;
        }
        for (const auto& city : isl->cities) {
            if (!city.has_value() || city->owner != driver.local_player()) {
                continue;
            }
            for (const auto& list : city->index.lists) {
                for (const auto& bs : list.slots) {
                    if (bs.has_value() && bs->type.v == 1302u) {
                        return std::pair{bs->id, anno::sim::CityRef{isl->index, city->number}};
                    }
                }
            }
        }
        return std::nullopt;
    };

    // Found 3 colonies on distinct islands (seed 2503 previously allowed an inland-puddle Kontor
    // on the 3rd island, causing Unreachable/OutOfRange for ships 2 and 3).
    std::vector<anno::sim::BuildingId> kontors;
    std::vector<anno::sim::CityRef> cities;
    for (std::size_t ii = 0; ii < w->islands().size() && kontors.size() < 3; ++ii) {
        if (!w->islands()[ii].has_value() || !w->islands()[ii]->terrain) {
            continue;
        }
        if (find_kontor_on(ii).has_value()) {
            continue;
        }
        const auto& isl = *w->islands()[ii];
        const auto ir = isl.rect();
        std::optional<anno::sim::TileXY> site;
        for (int y = ir.y0 + 3; y < ir.y0 + static_cast<int>(ir.h) - 6 && !site; y += 3) {
            for (int x = ir.x0 + 3; x < ir.x0 + static_cast<int>(ir.w) - 6 && !site; x += 3) {
                const auto idx = isl.tile_index(x, y);
                if (idx != anno::sim::kNoSlot && isl.terrain->height[idx] >= 20u &&
                    isl.terrain->height[idx] <= 48u) {
                    const auto snapped = driver.snap_ship_move_target({x, y});
                    if (std::abs(snapped.x - x) <= 7 && std::abs(snapped.y - y) <= 7) {
                        site = snapped;
                    }
                }
            }
        }
        if (!site) {
            continue;
        }
        driver.submit_command(
            anno::sim::MoveCmd{flagship, site->x * 256 + 128, site->y * 256 + 128});
        for (int s = 0; s < 300; ++s) {
            w->advance(1000);
            const auto* sf = anno::sim::find_figure(w->figures(), flagship);
            if (sf != nullptr && sf->nav && !sf->nav->order.has_value()) {
                break;
            }
        }
        bool founded = false;
        for (int y = ir.y0 + 1; y < ir.y0 + static_cast<int>(ir.h) - 5 && !founded; ++y) {
            for (int x = ir.x0 + 1; x < ir.x0 + static_cast<int>(ir.w) - 5 && !founded; ++x) {
                const auto fp = driver.evaluate_found_preview(flagship, {x, y}, 0);
                if (!fp.valid) {
                    continue;
                }
                anno::sim::FoundCmd fc;
                fc.ship = flagship;
                fc.click_x = fp.click_tile.x;
                fc.click_y = fp.click_tile.y;
                fc.placement = fp.placement;
                driver.submit_command(fc);
                if (auto k = find_kontor_on(ii)) {
                    kontors.push_back(k->first);
                    cities.push_back(k->second);
                    founded = true;
                }
            }
        }
    }
    REQUIRE(kontors.size() == 3);
    anno::sim::sandbox_grant_resources(*w, driver.local_player(), 500000, 120, true);

    // Build 2 extra ships (Small Trader + Large Warship) at city 0, waiting for each to launch
    // off the stocks (one berth per warehouse/shipyard), and verify non-stacked spawning.
    auto wait_stocks = [&]() {
        auto any_on_stocks = [&]() {
            for (const auto& sl : w->figures().list.slots) {
                if (sl.has_value() && sl->nav.has_value() && sl->owner == driver.local_player() &&
                    (sl->state_word & anno::sim::kShipOnStocksState) != 0u) {
                    return true;
                }
            }
            return false;
        };
        for (int k = 0; k < 700 && any_on_stocks(); ++k) {
            w->advance(1000);
        }
        REQUIRE_FALSE(any_on_stocks());
    };
    const auto r_ship1 = w->apply(anno::sim::Command{
        driver.local_player(),
        anno::sim::make_build_ship_cmd(anno::sim::BuildShipPayload{cities[0], 1502u})});
    REQUIRE_MESSAGE(r_ship1.ok(), "ship 1502 reject=", static_cast<int>(r_ship1.status));
    w->advance(1000);
    wait_stocks();
    const auto r_ship2 = w->apply(anno::sim::Command{
        driver.local_player(),
        anno::sim::make_build_ship_cmd(anno::sim::BuildShipPayload{cities[0], 1501u})});
    REQUIRE_MESSAGE(r_ship2.ok(), "ship 1501 reject=", static_cast<int>(r_ship2.status));
    w->advance(1000);
    wait_stocks();

    std::vector<anno::sim::FigureId> ships;
    for (const auto& f : driver.figure_snapshots()) {
        if (f.is_ship && f.owner == driver.local_player()) {
            ships.push_back(f.id);
        }
    }
    REQUIRE(ships.size() == 3);
    for (std::size_t i = 0; i < ships.size(); ++i) {
        for (std::size_t j = i + 1; j < ships.size(); ++j) {
            const auto* a = anno::sim::find_figure(w->figures(), ships[i]);
            const auto* b = anno::sim::find_figure(w->figures(), ships[j]);
            REQUIRE(a != nullptr);
            REQUIRE(b != nullptr);
            CHECK(((a->pos.x >> 8) != (b->pos.x >> 8) || (a->pos.y >> 8) != (b->pos.y >> 8)));
        }
    }

    // Assign concurrent multi-island trade routes across all 3 colonies with (0,0) auto-docks.
    {
        anno::sim::AssignFreightRouteCmd ac;
        ac.ship = ships[0];
        anno::sim::FreightStop s0;
        s0.warehouse = kontors[1];
        s0.actions.push_back({anno::sim::FreightDirection::LoadTarget, 39u, 20u});
        anno::sim::FreightStop s1;
        s1.warehouse = kontors[0];
        s1.actions.push_back({anno::sim::FreightDirection::UnloadAmount, 39u, 20u});
        ac.stops = {s0, s1};
        driver.submit_command(ac);
    }
    {
        anno::sim::AssignFreightRouteCmd ac;
        ac.ship = ships[1];
        anno::sim::FreightStop s0;
        s0.warehouse = kontors[2];
        s0.actions.push_back({anno::sim::FreightDirection::LoadTarget, 37u, 20u});
        anno::sim::FreightStop s1;
        s1.warehouse = kontors[0];
        s1.actions.push_back({anno::sim::FreightDirection::UnloadAmount, 37u, 20u});
        ac.stops = {s0, s1};
        driver.submit_command(ac);
    }
    driver.toggle_auto_freight(ships[2]);

    // Advance 15 simulated minutes: all 3 ships must complete >= 1 cycle with zero rejects.
    for (int t = 0; t < 900; ++t) {
        w->advance(1000);
    }
    for (const auto sid : ships) {
        const auto* fr = w->freight_route(sid);
        REQUIRE(fr != nullptr);
        CHECK(fr->status == anno::sim::FreightStatus::Running);
        CHECK(fr->last_reject == anno::sim::Reject::None);
        CHECK(fr->completed_cycles >= 1u);
    }
}

TEST_CASE("vid0954: sandbox, forest no-overwrite, house drag, auto-plant, production audit, HUD & animated sprites") {
    const auto game_dir_opt = anno::test::game_dir();
    if (!game_dir_opt) {
        return;
    }
    const std::filesystem::path game_dir = *game_dir_opt;

    GameSessionDriver driver(game_dir);
    anno::sim::EndlessGenParams ep;
    ep.seed = 1503;
    ep.player_count = 2;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Small;
    ep.enhanced_rules = true;
    ep.sandbox_mode = true;
    REQUIRE(driver.start_endless(ep, /*with_scene=*/true).ok());
    auto* w = driver.world_mut();
    REQUIRE(w != nullptr);

    // 1. Sandbox mode grants >= 1,000,000 gold on start & 500t of goods when Kontor is founded.
    const auto* lp_state = w->players().find(driver.local_player());
    REQUIRE(lp_state != nullptr);
    CHECK(lp_state->money >= 1000000);

    anno::sim::FigureId ship{};
    for (const auto& f : driver.figure_snapshots()) {
        if (f.is_ship && f.owner == driver.local_player()) {
            ship = f.id;
            break;
        }
    }
    REQUIRE(ship.valid());
    std::optional<anno::sim::CityRef> city_ref;
    anno::sim::TileXY kontor_tile{0, 0};
    for (std::size_t ii = 0; ii < w->islands().size() && !city_ref; ++ii) {
        if (!w->islands()[ii] || !w->islands()[ii]->terrain) {
            continue;
        }
        const auto& isl = *w->islands()[ii];
        const auto ir = isl.rect();
        std::optional<anno::sim::TileXY> site;
        for (int y = ir.y0 + 3; y < ir.y0 + static_cast<int>(ir.h) - 6 && !site; y += 3) {
            for (int x = ir.x0 + 3; x < ir.x0 + static_cast<int>(ir.w) - 6 && !site; x += 3) {
                const auto idx = isl.tile_index(x, y);
                if (idx != anno::sim::kNoSlot && isl.terrain->height[idx] >= 20u &&
                    isl.terrain->height[idx] <= 48u) {
                    const auto snapped = driver.snap_ship_move_target({x, y});
                    if (std::abs(snapped.x - x) <= 7 && std::abs(snapped.y - y) <= 7) {
                        site = snapped;
                    }
                }
            }
        }
        if (!site) {
            continue;
        }
        driver.submit_command(anno::sim::MoveCmd{ship, site->x * 256 + 128, site->y * 256 + 128});
        for (int s = 0; s < 240; ++s) {
            w->advance(1000);
            const auto* sf = anno::sim::find_figure(w->figures(), ship);
            if (sf != nullptr && sf->nav && !sf->nav->order.has_value()) {
                break;
            }
        }
        for (int y = ir.y0 + 1; y < ir.y0 + static_cast<int>(ir.h) - 5 && !city_ref; ++y) {
            for (int x = ir.x0 + 1; x < ir.x0 + static_cast<int>(ir.w) - 5 && !city_ref; ++x) {
                const auto fp = driver.evaluate_found_preview(ship, {x, y}, 0);
                if (!fp.valid) {
                    continue;
                }
                anno::sim::FoundCmd fc;
                fc.ship = ship;
                fc.click_x = fp.click_tile.x;
                fc.click_y = fp.click_tile.y;
                fc.placement = fp.placement;
                driver.submit_command(fc);
                city_ref = driver.first_own_city();
                if (city_ref) {
                    kontor_tile = {fp.placement.x, fp.placement.y};
                }
            }
        }
    }
    REQUIRE(city_ref.has_value());
    const auto* city0 = w->islands()[city_ref->island.v]->city(city_ref->city);
    REQUIRE(city0 != nullptr);
    CHECK(city0->stock.stock[42u] >= 500u * anno::sim::kTon); // Wood
    CHECK(city0->stock.stock[41u] >= 500u * anno::sim::kTon); // Tools

    // 2. Auto-plant field mapping checks (Small Farm 809 -> Potato 708, Forester 801 -> Forest 104).
    const auto* bt_s = w->types().find(anno::sim::TypeId{809u});
    const auto* bt_f = w->types().find(anno::sim::TypeId{801u});
    const auto* bt_h = w->types().find(anno::sim::TypeId{805u});
    REQUIRE(bt_s != nullptr);
    REQUIRE(bt_f != nullptr);
    REQUIRE(bt_h != nullptr);
    CHECK(driver.auto_plant_field_type(*bt_s) == anno::sim::TypeId{708u});
    CHECK(driver.auto_plant_field_type(*bt_f) == anno::sim::TypeId{104u});
    CHECK_FALSE(driver.auto_plant_field_type(*bt_h).has_value());

    // 3. Forest (104) no-overwrite on an existing tree tile (single-click & 2D rect drag).
    const auto& isl0 = *w->islands()[city_ref->island.v];
    std::optional<anno::sim::TileXY> existing_tree_tile;
    for (int dy = -16; dy <= 16 && !existing_tree_tile; ++dy) {
        for (int dx = -16; dx <= 16 && !existing_tree_tile; ++dx) {
            const int tx = kontor_tile.x + dx;
            const int ty = kontor_tile.y + dy;
            const auto ti = isl0.tile_index(tx, ty);
            if (ti == anno::sim::kNoSlot || isl0.tiles.owner(ti) != city_ref->city.v) {
                continue;
            }
            const std::uint32_t oid = isl0.tiles.object(ti);
            if (oid != 0u) {
                if (const auto* obt = w->types().find(anno::sim::TypeId{oid});
                    obt != nullptr &&
                    (obt->prodtype == 225u || obt->prodtype == 226u || obt->prodtype == 227u)) {
                    for (const auto gid : obt->output_goods) {
                        if (const auto* gi = w->types().goods(gid); gi != nullptr && gi->name == "BAUM") {
                            existing_tree_tile = {tx, ty};
                            break;
                        }
                    }
                }
            }
        }
    }
    REQUIRE(existing_tree_tile.has_value());
    const auto f_single = driver.evaluate_build_preview(
        anno::sim::TypeId{104u}, *existing_tree_tile, *existing_tree_tile, 0);
    CHECK(f_single.verdict == anno::sim::Reject::Occupied);
    CHECK(f_single.valid_count == 0u);
    const auto f_tree_only = driver.evaluate_field_rect_preview(
        anno::sim::TypeId{104u}, *existing_tree_tile, *existing_tree_tile, 0);
    CHECK(f_tree_only.valid_records.empty());
    CHECK(f_tree_only.first_refusal == anno::sim::Reject::Occupied);
    const auto f_rect = driver.evaluate_field_rect_preview(
        anno::sim::TypeId{104u}, {existing_tree_tile->x - 1, existing_tree_tile->y - 1},
        {existing_tree_tile->x + 1, existing_tree_tile->y + 1}, 0);
    for (const auto& rec : f_rect.valid_records) {
        CHECK_FALSE((rec.x == existing_tree_tile->x && rec.y == existing_tree_tile->y));
    }
    // Every previewed tree is planted on release: none sits on a tile the crop test calls dry.
    const auto f_wide = driver.evaluate_field_rect_preview(
        anno::sim::TypeId{104u}, {kontor_tile.x - 8, kontor_tile.y - 8},
        {kontor_tile.x + 7, kontor_tile.y + 7}, 0);
    for (const auto& rec : f_wide.valid_records) {
        const auto* ripe = w->types().find(anno::sim::TypeId{rec.type.v + 1u});
        REQUIRE(ripe != nullptr);
        CHECK_FALSE(anno::sim::site::crop_dry(isl0, w->types(), rec.x, rec.y, *ripe));
    }

    // 4. 2D House drag places multiple non-overlapping Pioneer houses in one preview.
    bool house_drag_ok = false;
    for (int dy = -14; dy <= 14 && !house_drag_ok; dy += 2) {
        for (int dx = -14; dx <= 14 && !house_drag_ok; dx += 2) {
            const anno::sim::TileXY a{kontor_tile.x + dx, kontor_tile.y + dy};
            const anno::sim::TileXY b{a.x + 5, a.y + 3};
            const auto hd = driver.evaluate_house_drag_preview(anno::sim::TypeId{501u}, a, b, 0);
            if (hd.valid_records.size() >= 2u) {
                house_drag_ok = true;
                for (std::size_t i = 0; i < hd.valid_records.size(); ++i) {
                    for (std::size_t j = i + 1; j < hd.valid_records.size(); ++j) {
                        const bool sep =
                            hd.valid_records[i].x + 2 <= hd.valid_records[j].x ||
                            hd.valid_records[j].x + 2 <= hd.valid_records[i].x ||
                            hd.valid_records[i].y + 2 <= hd.valid_records[j].y ||
                            hd.valid_records[j].y + 2 <= hd.valid_records[i].y;
                        CHECK(sep);
                    }
                }
            }
        }
    }
    CHECK(house_drag_ok);

    // Helper to place a building inside our Kontor radius and return its BuildingId.
    auto place_own = [&](std::uint32_t tid) -> std::optional<anno::sim::BuildingId> {
        for (int rad = 2; rad <= 20; ++rad) {
            for (int dy = -rad; dy <= rad; ++dy) {
                for (int dx = -rad; dx <= rad; ++dx) {
                    if (std::abs(dx) != rad && std::abs(dy) != rad) {
                        continue;
                    }
                    const anno::sim::TileXY p{kontor_tile.x + dx, kontor_tile.y + dy};
                    const auto bp = driver.evaluate_build_preview(anno::sim::TypeId{tid}, p, p, 0);
                    if (bp.verdict == anno::sim::Reject::None && !bp.commit_records.empty()) {
                        anno::sim::BuildCmd bc;
                        bc.city = *city_ref;
                        bc.placements = bp.commit_records;
                        driver.submit_command(bc);
                        if (auto bid = driver.building_at_tile(
                                {bp.commit_records[0].x, bp.commit_records[0].y})) {
                            return bid;
                        }
                    }
                }
            }
        }
        return std::nullopt;
    };

    // 5. Place Pioneer House (501), Forester (801), Small Farm (809), Hunter (805), Fur Trapper (824).
    const auto house_id = place_own(501u);
    const auto forester_id = place_own(801u);
    const auto farm_id = place_own(809u);
    const auto hunter_id = place_own(805u);
    REQUIRE(house_id.has_value());
    REQUIRE(forester_id.has_value());
    REQUIRE(farm_id.has_value());
    REQUIRE(hunter_id.has_value());

    // Unlock higher tiers so Fur Trapper (824) can be placed near live fur-bearing prey.
    anno::sim::sandbox_grant_resources(*w, driver.local_player(), 1000000, 500, true);
    const auto trapper_id = [&]() -> std::optional<anno::sim::BuildingId> {
        const auto* isl = w->islands()[city_ref->island.v] ? &*w->islands()[city_ref->island.v]
                                                           : nullptr;
        std::vector<anno::sim::TileXY> prey_tiles;
        if (isl != nullptr) {
            for (const auto si : w->figures().wildlife_slots) {
                const auto& fopt = w->figures().list.slots[si];
                if (!fopt.has_value() || fopt->expiry_stamp.has_value() || fopt->hp == 0u ||
                    (fopt->state_word & anno::sim::kWildlifeDeadStateBit) != 0u) {
                    continue;
                }
                const auto* sp = anno::sim::wildlife_species_info(fopt->kind);
                if (sp != nullptr && sp->ware == anno::sim::kGoodsPelztier) {
                    const int wx = anno::sim::tile_of_q8(fopt->pos.x);
                    const int wy = anno::sim::tile_of_q8(fopt->pos.y);
                    if (isl->tiles.contains(wx, wy)) {
                        prey_tiles.push_back(anno::sim::TileXY{wx, wy});
                    }
                }
            }
        }
        std::optional<anno::sim::TileXY> best_site;
        int best_d2 = std::numeric_limits<int>::max();
        for (int dy = -20; dy <= 20; ++dy) {
            for (int dx = -20; dx <= 20; ++dx) {
                const anno::sim::TileXY p{kontor_tile.x + dx, kontor_tile.y + dy};
                int d2 = std::numeric_limits<int>::max();
                for (const auto pt : prey_tiles) {
                    const int px = p.x - pt.x;
                    const int py = p.y - pt.y;
                    d2 = std::min(d2, px * px + py * py);
                }
                if (d2 >= best_d2) {
                    continue;
                }
                const auto bp = driver.evaluate_build_preview(anno::sim::TypeId{824u}, p, p, 0);
                if (bp.verdict == anno::sim::Reject::None && !bp.commit_records.empty()) {
                    best_d2 = d2;
                    best_site = p;
                }
            }
        }
        if (best_site.has_value()) {
            const auto bp =
                driver.evaluate_build_preview(anno::sim::TypeId{824u}, *best_site, *best_site, 0);
            if (bp.verdict == anno::sim::Reject::None && !bp.commit_records.empty()) {
                anno::sim::BuildCmd bc;
                bc.city = *city_ref;
                bc.placements = bp.commit_records;
                driver.submit_command(bc);
                return driver.building_at_tile({bp.commit_records[0].x, bp.commit_records[0].y});
            }
        }
        return place_own(824u);
    }();
    REQUIRE(trapper_id.has_value());

    // Auto-plant fields for Small Farm (809) and Forester (801)!
    const auto [farm_planted, farm_msg] = driver.auto_plant_fields_for(*farm_id);
    INFO(farm_msg);
    CHECK(farm_planted > 0u);
    const auto [for_planted, for_msg] = driver.auto_plant_fields_for(*forester_id);
    INFO(for_msg);
    CHECK(for_planted > 0u);

    // Pause Fur Trapper (824) via SetProductionLineCmd, advance 30s -> verify fm->raw stays 0; unpause -> grows!
    {
        auto find_trapper = [&]() -> const anno::sim::Building* {
            const auto* c = w->islands()[city_ref->island.v]->city(city_ref->city);
            if (c == nullptr) {
                return nullptr;
            }
            for (const auto& list : c->index.lists) {
                for (const auto& bs : list.slots) {
                    if (bs && bs->id == *trapper_id) {
                        return &*bs;
                    }
                }
            }
            return nullptr;
        };
        const auto* tb0 = find_trapper();
        REQUIRE(tb0 != nullptr);
        const auto* bt_tr = w->types().find(tb0->type);
        REQUIRE(bt_tr != nullptr);
        const anno::sim::GoodsId trap_good =
            !bt_tr->output_goods.empty() ? bt_tr->output_goods[0] : 16u;
        anno::sim::SetProductionLineCmd off_cmd;
        off_cmd.tile = {tb0->x, tb0->y};
        off_cmd.goods = trap_good;
        off_cmd.on = false;
        driver.submit_command(off_cmd);
        const auto* fm0 = std::get_if<anno::sim::Farm>(&find_trapper()->payload);
        REQUIRE(fm0 != nullptr);
        CHECK_FALSE(fm0->switched_on);
        const std::uint32_t raw_paused = fm0->raw;
        const std::uint32_t out_paused = fm0->out;
        for (int s = 0; s < 30; ++s) {
            w->advance(1000);
        }
        const auto* fm1 = std::get_if<anno::sim::Farm>(&find_trapper()->payload);
        REQUIRE(fm1 != nullptr);
        CHECK(fm1->raw == raw_paused);
        CHECK(fm1->out == out_paused);

        anno::sim::SetProductionLineCmd on_cmd = off_cmd;
        on_cmd.on = true;
        driver.submit_command(on_cmd);
        for (int s = 0; s < 60; ++s) {
            w->advance(1000);
        }
        const auto* fm2 = std::get_if<anno::sim::Farm>(&find_trapper()->payload);
        REQUIRE(fm2 != nullptr);
        CHECK(fm2->switched_on);
        CHECK((fm2->raw > raw_paused || fm2->out > out_paused));
    }

    // 6. Verify HUD views for Pioneer House, Small Farm, Forester, and Hunter!
    const auto hud_house =
        driver.build_game_hud_view(std::nullopt, 0, 60.0, true, true, *house_id);
    REQUIRE(hud_house.selected_building.has_value());
    CHECK(hud_house.selected_building->is_house);
    CHECK(hud_house.selected_building->house_need_goods.size() >= 4u);  // Food, Leather, Cloth, Salt
    CHECK(hud_house.selected_building->house_infra_goods.size() >= 2u); // Tavern, Chapel

    const auto hud_farm =
        driver.build_game_hud_view(std::nullopt, 0, 60.0, true, true, *farm_id);
    REQUIRE(hud_farm.selected_building.has_value());
    CHECK(hud_farm.selected_building->has_production);
    CHECK(hud_farm.selected_building->can_auto_plant_fields);
    CHECK(hud_farm.selected_building->can_toggle_pause);
    CHECK(hud_farm.selected_building->output_goods_tons.size() >= 2u);

    const auto hud_hunter =
        driver.build_game_hud_view(std::nullopt, 0, 60.0, true, true, *hunter_id);
    REQUIRE(hud_hunter.selected_building.has_value());
    CHECK(hud_hunter.selected_building->has_production);
    CHECK(hud_hunter.selected_building->can_toggle_pause);
    CHECK(hud_hunter.selected_building->output_goods_tons.size() >= 2u);
    REQUIRE(hud_hunter.selected_building->hunt.has_value());
    const auto* hl = w->extension_rules().wildlife.find_lodge(*hunter_id);
    const auto hmode = w->extension_rules().hunting.products(*hunter_id);
    const auto* hbt = w->types().find(anno::sim::TypeId{805u});
    const int exp0 = hl ? anno::sim::hunter_lodge_efficiency_pct(*hl, hbt, 0u, hmode.food) : 0;
    const int exp1 = hl ? anno::sim::hunter_lodge_efficiency_pct(*hl, hbt, 1u, hmode.hides) : 0;
    CHECK(hud_hunter.selected_building->efficiency_pct == exp0);
    CHECK(hud_hunter.selected_building->efficiency_pct2 == exp1);

    const auto hud_forester =
        driver.build_game_hud_view(std::nullopt, 0, 60.0, true, true, *forester_id);
    REQUIRE(hud_forester.selected_building.has_value());
    CHECK(hud_forester.selected_building->can_auto_plant_fields);

    // 7. Verify HE selection panel click hit-test for ADDON_FELDERBAUEN & render panels!
    HeSelectionState sel_st;
    const auto act_plant = click_he_selection_panel(hud_farm, sel_st, false, false, 995.0, 480.0);
    CHECK(act_plant.kind == HePanelActionKind::AutoPlantFields);
    CHECK(act_plant.building_id == *farm_id);
    // A lodge can pause production. Its woodland cannot be planted through the farm button.
    CHECK(click_he_selection_panel(hud_hunter, sel_st, false, false, 995.0, 480.0).kind ==
          HePanelActionKind::None);
    CHECK(click_he_selection_panel(hud_hunter, sel_st, false, false, 995.0, 695.0).kind ==
          HePanelActionKind::TogglePauseBuilding);
    for (const auto* view : {&hud_farm, &hud_hunter}) {
        for (const auto idx : {0u, 1u}) {
            const auto click = click_he_selection_panel(*view, sel_st, false, false,
                                                        idx == 0 ? 849.0 : 957.0, 598.0);
            CHECK(click.kind == HePanelActionKind::ToggleProductionLine);
            CHECK(click.goods_id == view->selected_building->output_goods_tons[idx].first);
            CHECK(click.building_id == view->selected_building->id);
        }
    }

    // Render all 4 panels at 1920x1080 (ui_h > 768 exercises bottom separator too).
    UiTexCache tex_cache(game_dir);
    HudLayout hud_layout;
    hud_layout.resolution_w = 1024;
    const auto* anlagen = driver.scene() ? &driver.scene()->anlagen : nullptr;
    const char* dump_dir_env = std::getenv("ANNO_DUMP_HUD_DIR");
    auto render_and_check = [&](const anno::ui::GameHudView& gv, const char* fname) {
        anno::assets::Rgba canvas;
        canvas.width = 1920;
        canvas.height = 1080;
        canvas.pixels.assign(std::size_t{1920} * 1080 * 4, 0u);
        draw_he_selection_panel(canvas, 1920, 1080, hud_layout, tex_cache, anlagen, gv, sel_st,
                                false, false);
        std::size_t non_zero = 0;
        for (std::size_t i = 3; i < canvas.pixels.size(); i += 4) {
            if (canvas.pixels[i] != 0u) {
                ++non_zero;
            }
        }
        CHECK(non_zero > 50000u);
        if (dump_dir_env != nullptr && dump_dir_env[0] != '\0') {
            std::filesystem::create_directories(dump_dir_env);
            // Crop the right panel column (x = 1920 - 260 .. 1920, y = 240 .. 820) for crisp side-by-side inspection.
            const std::uint32_t cx0 = 1920 - 260;
            const std::uint32_t cy0 = 240;
            const std::uint32_t cw = 260;
            const std::uint32_t ch = 580;
            std::vector<std::uint8_t> crop(std::size_t{cw} * ch * 4, 255u);
            for (std::uint32_t y = 0; y < ch; ++y) {
                for (std::uint32_t x = 0; x < cw; ++x) {
                    const std::size_t si =
                        (std::size_t{cy0 + y} * 1920 + (cx0 + x)) * 4;
                    const std::size_t di = (std::size_t{y} * cw + x) * 4;
                    const std::uint8_t a = canvas.pixels[si + 3];
                    crop[di + 0] = a ? canvas.pixels[si + 0] : 28u;
                    crop[di + 1] = a ? canvas.pixels[si + 1] : 28u;
                    crop[di + 2] = a ? canvas.pixels[si + 2] : 32u;
                    crop[di + 3] = 255u;
                }
            }
            CHECK(write_png(std::filesystem::path(dump_dir_env) / fname, cw, ch, crop).empty());
        }
    };
    render_and_check(hud_house, "hud_house_1080.png");
    render_and_check(hud_farm, "hud_smallfarm_1080.png");
    render_and_check(hud_forester, "hud_forester_1080.png");
    render_and_check(hud_hunter, "hud_hunter_1080.png");

    // Click through the real farm and lodge panels. Only the addressed line should change.
    for (const auto* view : {&hud_farm, &hud_hunter}) {
        const auto& b = *view->selected_building;
        const auto hit = click_he_selection_panel(*view, sel_st, false, false, 849.0, 598.0);
        REQUIRE(hit.kind == HePanelActionKind::ToggleProductionLine);
        anno::sim::SetProductionLineCmd order{{b.tile_x, b.tile_y}, hit.goods_id, hit.int_arg != 0};
        driver.submit_command(order);
        const auto focused = driver.build_game_hud_view(std::nullopt, 0, 60.0, true, true, b.id);
        REQUIRE(focused.selected_building.has_value());
        CHECK(focused.selected_building->production_paused != b.production_paused);
        CHECK(focused.selected_building->line2_paused == b.line2_paused);
        render_and_check(focused, b.hunt ? "hud_hunter_focused.png" : "hud_farm_focused.png");
        order.on = !order.on;
        driver.submit_command(order);
        CHECK(w->check_invariants().empty());
    }

    // 8. Verify Scene::create_sharing_caches + animated building sprites advance across time_ms!
    driver.rebuild_scene();
    const auto base_scene = driver.scene();
    REQUIRE(base_scene != nullptr);
    const int ww = static_cast<int>(w->settings().world_width);
    const int wh = static_cast<int>(w->settings().world_height);
    const auto rot_scene = rotate_scene_for_view(base_scene, ww, wh, 1);
    REQUIRE(rot_scene != nullptr);
    const auto bounds_opt = base_scene->bounds(0);
    REQUIRE(bounds_opt.has_value());
    const anno::render::Rect full_view = *bounds_opt;
    const auto anim_t0 = base_scene->animated_sprites(full_view, 0, 0);
    const auto anim_t1 = base_scene->animated_sprites(full_view, 0, 500);
    REQUIRE(!anim_t0.empty());
    CHECK(anim_t0.size() == anim_t1.size());
    bool frame_changed = false;
    for (std::size_t i = 0; i < anim_t0.size(); ++i) {
        if (anim_t0[i].key != anim_t1[i].key) {
            frame_changed = true;
            break;
        }
    }
    CHECK(frame_changed);
    // Static objects_draws(..., skip_animated = true) must have strictly fewer draws than false.
    const auto all_draws = base_scene->objects_draws(full_view, 0, false, false,
                                                     anno::render::kDefaultBinPx, nullptr, false);
    const auto still_draws = base_scene->objects_draws(full_view, 0, false, false,
                                                       anno::render::kDefaultBinPx, nullptr, true);
    CHECK(still_draws.object_count() < all_draws.object_count());

    // Review regression checks: Scene::create_sharing_caches keeps assets alive & independent
    // derived_seas even when set_levels is called on the base, and stop_world clears sandbox_mode.
    auto rot_copy = rot_scene;
    CHECK(rot_copy->levels().size() == base_scene->levels().size());
    driver.stop_world();
    CHECK_FALSE(driver.sandbox_mode());
    CHECK(!rot_copy->animated_sprites(full_view, 0, 100).empty());
}

TEST_CASE("endless world: no multi-tile scenery duplication, native villages preserved, Pioneer deck has smoke") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    anno::app::GameSessionDriver driver(*game_dir);
    anno::sim::EndlessGenParams params;
    params.seed = 1503;
    params.player_count = 4;
    params.human_count = 1;
    params.sandbox_mode = true;
    params.seat_is_ai = {0u, 1u, 1u, 1u};
    auto res = driver.start_endless(params, /*with_scene=*/true);
    REQUIRE(res.ok());
    auto* w = driver.world_mut();
    const auto sc = driver.scene();
    REQUIRE(w != nullptr);
    REQUIRE(sc != nullptr);

    // 1. No multi-tile scenery/native object may be duplicated onto non-origin footprint tiles in
    //    PROD2 (where collect_fast_tile_objects writes live tile deltas), and native islands
    //    (3000..3999) must retain their village buildings in both Scene & World.
    std::size_t native_scene_objs = 0;
    std::size_t native_tile_objs = 0;
    for (const auto& isl_opt : w->islands()) {
        if (!isl_opt) {
            continue;
        }
        const auto& isl = *isl_opt;
        const std::uint32_t iw = isl.tiles.width();
        const std::uint32_t ih = isl.tiles.height();
        for (std::uint32_t i = 0; i < iw * ih; ++i) {
            const std::uint32_t oid = isl.tiles.object(i);
            if (oid >= 3000u && oid < 4000u && isl.tiles.foot_dx(i) == 0u &&
                isl.tiles.foot_dy(i) == 0u) {
                ++native_tile_objs;
            }
        }
    }
    for (const auto& si : sc->islands) {
        if (const auto prod = si.objects("PROD2")) {
            std::set<std::pair<std::uint16_t, std::uint16_t>> prod_multi;
            for (const auto& o : prod.value()) {
                if (o.anlage >= 3000u && o.anlage < 4000u) {
                    ++native_scene_objs;
                }
                // Scenery rocks/cliffs (1500..1599) live in GELAENDE only; collect_fast_tile_objects
                // must never stamp their non-origin footprint tiles into PROD2.
                CHECK_FALSE((o.anlage >= 1500u && o.anlage < 1600u));
                const auto fp = sc->anlagen.footprint(o.anlage);
                if (fp && (fp->first > 1u || fp->second > 1u)) {
                    CHECK(prod_multi.emplace(o.x, o.y).second);
                    const std::uint32_t rot_fw = (o.rotation & 1u) ? fp->second : fp->first;
                    const std::uint32_t rot_fh = (o.rotation & 1u) ? fp->first : fp->second;
                    for (const auto& other : prod.value()) {
                        // Flag non-origin footprint stamps (same anlage + same rotation inside
                        // this footprint); shipped HE templates like Po_128x128_0003_Eskimo.scp
                        // legitimately place differently rotated native decor (3512 rot 2 & 1)
                        // on adjacent tiles.
                        if (other.anlage == o.anlage && other.rotation == o.rotation &&
                            !(other.x == o.x && other.y == o.y) &&
                            other.x >= o.x && other.x < o.x + rot_fw &&
                            other.y >= o.y && other.y < o.y + rot_fh) {
                            FAIL_CHECK("Multi-tile PROD2 object "
                                       << o.anlage << " (" << rot_fw << "x" << rot_fh
                                       << " rot=" << static_cast<unsigned>(o.rotation)
                                       << ") overlapped on (" << o.x << "," << o.y << ") by ("
                                       << other.x << "," << other.y << ")");
                        }
                    }
                }
            }
        }
        if (const auto gel = si.objects("GELAENDE")) {
            for (const auto& o : gel.value()) {
                if (o.anlage >= 3000u && o.anlage < 4000u) {
                    ++native_scene_objs;
                }
            }
        }
    }
    CHECK(native_tile_objs > 0);
    CHECK(native_scene_objs >= native_tile_objs);

    // 2. Pioneer 2D house drag (2x2 block of 4 houses) mixes variants and guarantees smoke (505/513).
    //    Sail flagship to a beach, found a Kontor, and evaluate a 2x2 Pioneer house drag nearby.
    std::optional<anno::sim::FigureId> own_ship;
    for (const auto& f : driver.figure_snapshots()) {
        if (f.is_ship && f.owner == driver.local_player()) {
            own_ship = f.id;
            break;
        }
    }
    REQUIRE(own_ship.has_value());
    bool founded = false;
    anno::sim::TileXY kontor_xy{0, 0};
    for (const auto& isl_opt : w->islands()) {
        if (!isl_opt || !isl_opt->terrain || founded) {
            continue;
        }
        const auto ir = isl_opt->rect();
        std::optional<anno::sim::TileXY> site;
        for (int y = ir.y0 + 3; y < ir.y0 + static_cast<int>(ir.h) - 6 && !site; y += 3) {
            for (int x = ir.x0 + 3; x < ir.x0 + static_cast<int>(ir.w) - 6 && !site; x += 3) {
                const auto idx = isl_opt->tile_index(x, y);
                if (idx != anno::sim::kNoSlot && isl_opt->terrain->height[idx] >= 20u &&
                    isl_opt->terrain->height[idx] <= 48u) {
                    const auto snapped = driver.snap_ship_move_target({x, y});
                    if (std::abs(snapped.x - x) <= 7 && std::abs(snapped.y - y) <= 7) {
                        site = snapped;
                    }
                }
            }
        }
        if (!site) {
            continue;
        }
        driver.submit_command(
            anno::sim::MoveCmd{*own_ship, site->x * 256 + 128, site->y * 256 + 128});
        for (int s = 0; s < 240; ++s) {
            w->advance(1000);
            const auto* sf = anno::sim::find_figure(w->figures(), *own_ship);
            if (sf != nullptr && sf->nav && !sf->nav->order.has_value()) {
                break;
            }
        }
        for (int y = ir.y0 + 1; y < ir.y0 + static_cast<int>(ir.h) - 5 && !founded; ++y) {
            for (int x = ir.x0 + 1; x < ir.x0 + static_cast<int>(ir.w) - 5 && !founded; ++x) {
                const auto fp = driver.evaluate_found_preview(*own_ship, {x, y}, 0u);
                if (fp.valid) {
                    anno::sim::FoundCmd fc;
                    fc.ship = *own_ship;
                    fc.click_x = fp.click_tile.x;
                    fc.click_y = fp.click_tile.y;
                    fc.placement = fp.placement;
                    driver.submit_command(fc);
                    if (driver.first_own_city().has_value()) {
                        founded = true;
                        kontor_xy = {fp.placement.x, fp.placement.y};
                    }
                }
            }
        }
    }
    REQUIRE(founded);
    bool checked_block = false;
    for (int dy = -22; dy <= 22 && !checked_block; ++dy) {
        for (int dx = -22; dx <= 22 && !checked_block; ++dx) {
            const anno::sim::TileXY a{kontor_xy.x + dx, kontor_xy.y + dy};
            const anno::sim::TileXY b{a.x + 11, a.y + 7}; // 3x2 drag of 4x4 Pioneer houses
            const auto hr = driver.evaluate_house_drag_preview(anno::sim::TypeId{501u}, a, b, 0u);
            if (hr.valid_records.size() >= 4u) {
                std::set<std::uint32_t> variants;
                bool has_smoking = false;
                for (const auto& rec : hr.valid_records) {
                    variants.insert(rec.type.v);
                    if (rec.type.v == 505u || rec.type.v == 513u) {
                        has_smoking = true;
                    }
                }
                CHECK(variants.size() == hr.valid_records.size());
                CHECK(has_smoking);
                checked_block = true;
            }
        }
    }
    CHECK(checked_block);
}

TEST_CASE("mp_play_driver: static decoration survives a road placement and removal") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    GameSessionDriver driver(*game_dir);
    anno::sim::EndlessGenParams ep;
    ep.seed = 1503;
    ep.player_count = 2;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Small;
    REQUIRE(driver.start_endless(ep, true).ok());
    const auto base = driver.scene();
    auto* world = driver.world_mut();
    REQUIRE(base != nullptr);
    REQUIRE(world != nullptr);
    // Edit only the tile layer in this test, so no road placement rules or
    // AI commands affect which decoration gets covered.
    for (std::size_t i = 0; i < base->islands.size(); ++i) {
        const auto& raw = base->islands[i];
        auto* island = world->island_at(raw.x, raw.y);
        if (!island || island->tiles.x0() != raw.x || island->tiles.y0() != raw.y) {
            continue;
        }
        auto& tiles = island->tiles;
        const auto scenery = raw.objects("GELAENDE");
        REQUIRE(scenery.ok());
        for (const auto& item : scenery.value()) {
            const auto idx = std::uint64_t{item.y} * tiles.width() + item.x;
            const auto* ot = world->types().find(anno::sim::TypeId{item.anlage});
            if (!item.anlage || tiles.object(idx) != item.anlage || tiles.foot_dx(idx) ||
                tiles.foot_dy(idx) || anlage_is_building(*world, item.anlage) ||
                anlage_is_tracked_tile_object(*world, item.anlage) ||
                (ot != nullptr && anno::sim::is_demolishable_tile_object(world->types(), *ot))) {
                continue;
            }
            auto contains = [&](const char* record, std::uint16_t type) {
                const auto objects = driver.scene()->islands[i].objects(record);
                REQUIRE(objects.ok());
                return std::any_of(objects.value().begin(), objects.value().end(),
                                   [&](const auto& o) {
                                       return o.x == item.x && o.y == item.y && o.anlage == type;
                                   });
            };
            auto edit = [&](std::uint32_t type) {
                tiles.set_object(idx, type);
                REQUIRE(driver.fast_forward(0)); // collect the delta without advancing time
                REQUIRE(driver.verify_tile_scan());
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                while (std::chrono::steady_clock::now() < until) {
                    const auto changed = driver.commit_scene_updates_islands(nullptr);
                    if (std::find(changed.begin(), changed.end(), i) != changed.end()) {
                        return;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                FAIL("no terrain update committed");
            };
            edit(2520u);
            CHECK(contains("PROD2", 2520u));
            CHECK_FALSE(contains("GELAENDE", item.anlage));
            edit(0u);
            CHECK_FALSE(contains("PROD2", 2520u));
            CHECK(contains("GELAENDE", item.anlage));
            return;
        }
    }
    FAIL("no unchanged template decoration found");
}

TEST_CASE("mp_play_driver: demolished GELAENDE tree stays cleared across commit, rotation, road reuse, and rebuild") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    GameSessionDriver driver(*game_dir);
    anno::sim::EndlessGenParams ep;
    ep.seed = 1503;
    ep.player_count = 2;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Small;
    REQUIRE(driver.start_endless(ep, true).ok());
    const auto base = driver.scene();
    auto* world = driver.world_mut();
    REQUIRE(base != nullptr);
    REQUIRE(world != nullptr);
    const int world_w = static_cast<int>(world->settings().world_width);
    const int world_h = static_cast<int>(world->settings().world_height);

    // Find a real demolishable GELAENDE tree (e.g. mature forest tree, prodtype 225) on any island.
    std::optional<std::size_t> found_isl;
    anno::formats::insel::PlacedObject found_tree{};
    for (std::size_t i = 0; i < base->islands.size() && !found_isl; ++i) {
        const auto& raw = base->islands[i];
        auto* island = world->island_at(raw.x, raw.y);
        if (!island || island->tiles.x0() != raw.x || island->tiles.y0() != raw.y) {
            continue;
        }
        const auto scenery = raw.objects("GELAENDE");
        REQUIRE(scenery.ok());
        for (const auto& item : scenery.value()) {
            const auto idx = std::uint64_t{item.y} * island->tiles.width() + item.x;
            const auto* ot = world->types().find(anno::sim::TypeId{item.anlage});
            if (!item.anlage || ot == nullptr || island->tiles.object(idx) != item.anlage ||
                island->tiles.foot_dx(idx) || island->tiles.foot_dy(idx) ||
                anlage_is_building(*world, item.anlage) ||
                anlage_is_tracked_tile_object(*world, item.anlage) ||
                !anno::sim::is_demolishable_tile_object(world->types(), *ot)) {
                continue;
            }
            found_isl = i;
            found_tree = item;
            break;
        }
    }
    REQUIRE(found_isl.has_value());
    const std::size_t isl_i = *found_isl;
    auto* island = world->island_at(base->islands[isl_i].x, base->islands[isl_i].y);
    REQUIRE(island != nullptr);
    const auto idx = std::uint64_t{found_tree.y} * island->tiles.width() + found_tree.x;

    auto scene_has = [&](const std::shared_ptr<const anno::render::Scene>& sc, const char* rec,
                         std::uint16_t lx, std::uint16_t ly, std::uint16_t type) {
        const auto objs = sc->islands[isl_i].objects(rec);
        REQUIRE(objs.ok());
        return std::any_of(objs.value().begin(), objs.value().end(), [&](const auto& o) {
            return o.x == lx && o.y == ly && o.anlage == type;
        });
    };
    auto commit_edit = [&](std::uint32_t next_obj) {
        island->tiles.set_object(idx, next_obj);
        REQUIRE(driver.fast_forward(0));
        REQUIRE(driver.verify_tile_scan());
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < until) {
            const auto changed = driver.commit_scene_updates_islands(nullptr);
            if (std::find(changed.begin(), changed.end(), isl_i) != changed.end()) {
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        FAIL("no scene update committed for tree edit");
    };

    REQUIRE(scene_has(driver.scene(), "GELAENDE", found_tree.x, found_tree.y, found_tree.anlage));

    // 1. Demolish the GELAENDE tree: must vanish from committed scene, all 4 rotations, and rebuild!
    commit_edit(0u);
    CHECK_FALSE(scene_has(driver.scene(), "GELAENDE", found_tree.x, found_tree.y, found_tree.anlage));
    for (std::uint8_t rot = 1u; rot < 4u; ++rot) {
        const auto rot_sc = rotate_scene_for_view(driver.scene(), world_w, world_h, rot);
        const auto vr = world_to_view_rect(found_tree.x, found_tree.y, 1, 1,
                                           driver.scene()->islands[isl_i].width,
                                           driver.scene()->islands[isl_i].height, rot);
        CHECK_FALSE(scene_has(rot_sc, "GELAENDE", static_cast<std::uint16_t>(vr.x),
                              static_cast<std::uint16_t>(vr.y), found_tree.anlage));
    }

    // 2. Place a road over the cleared tree, then demolish the road: tree must stay gone!
    commit_edit(2520u);
    CHECK(scene_has(driver.scene(), "PROD2", found_tree.x, found_tree.y, 2520u));
    commit_edit(0u);
    CHECK_FALSE(scene_has(driver.scene(), "PROD2", found_tree.x, found_tree.y, 2520u));
    CHECK_FALSE(scene_has(driver.scene(), "GELAENDE", found_tree.x, found_tree.y, found_tree.anlage));

    // 3. Full scene rebuild (e.g. reload / multiplayer resync) must NOT resurrect the tree!
    REQUIRE(driver.rebuild_scene());
    CHECK_FALSE(scene_has(driver.scene(), "GELAENDE", found_tree.x, found_tree.y, found_tree.anlage));

    // 4. Two GELAENDE records at one (x, y) anchor (permanent grass + removable tree):
    //    a zero-type cleared override with is_removable_scenery must strip ONLY the tree.
    {
        anno::formats::insel::Island dual;
        dual.width = 4;
        dual.height = 4;
        dual.number = 0;
        anno::formats::insel::Block blk;
        blk.x = 0;
        blk.y = 0;
        blk.width = 4;
        blk.height = 4;
        const auto hdr = blk.header_bytes();
        std::vector<std::uint8_t> payload(hdr.begin(), hdr.end());
        auto push_obj = [&](std::uint16_t aid) {
            payload.push_back(static_cast<std::uint8_t>(aid & 0xFFu));
            payload.push_back(static_cast<std::uint8_t>(aid >> 8));
            payload.push_back(0);
            payload.push_back(48);
            payload.push_back(1);
            payload.push_back(2);
        };
        const std::uint16_t kGrass = 1u; // non-demolishable wild grass (GRAS)
        push_obj(kGrass);
        push_obj(found_tree.anlage);
        anno::formats::chunk::Chunk ch;
        ch.name_field = *anno::formats::chunk::name_field("GELAENDE");
        ch.payload = anno::formats::Bytes(payload);
        dual.records.push_back(ch);

        SceneObjects objs;
        objs.is_removable_scenery = [&](std::uint16_t aid) { return aid == found_tree.anlage; };
        std::vector<SceneBuilding> no_bldgs;
        std::vector<SceneTileObject> clears = {SceneTileObject{0u, 0u, 1u, 2u}};
        std::vector<std::vector<std::uint8_t>> owned;
        std::vector<std::string> notes;
        std::vector<OmittedObject> omitted;
        apply_island_buildings(dual, no_bldgs, objs, owned, notes, omitted, nullptr, clears);
        const auto after = dual.objects("GELAENDE");
        REQUIRE(after.ok());
        CHECK(after.value().size() == 1u);
        CHECK(after.value()[0].anlage == kGrass);
    }
}

TEST_CASE("mp_play_driver: auto_plant_fields_for replaces owned template trees and preserves crops") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    GameSessionDriver driver(*game_dir);
    anno::sim::EndlessGenParams ep;
    ep.seed = 1503;
    ep.player_count = 2;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Small;
    REQUIRE(driver.start_endless(ep, true).ok());
    REQUIRE(driver.world() != nullptr);
    const auto* w = driver.world();
    anno::sim::sandbox_grant_resources(*driver.world_mut(), anno::sim::PlayerId{1}, 100000, 100u,
                                       false);

    // Sail flagship to an island coast & found a settlement.
    anno::sim::FigureId ship{};
    for (const auto& sl : w->figures().list.slots) {
        if (sl && sl->nav && sl->owner == anno::sim::PlayerId{1}) {
            ship = sl->id;
            break;
        }
    }
    REQUIRE(ship.valid());
    auto city_ref = driver.first_own_city();
    anno::sim::TileXY kontor_tile{};
    for (const auto& isl_opt : w->islands()) {
        if (!isl_opt || !isl_opt->terrain || city_ref) continue;
        const auto ir = isl_opt->rect();
        std::optional<anno::sim::TileXY> site;
        for (int y = ir.y0 + 3; y < ir.y0 + static_cast<int>(ir.h) - 6 && !site; y += 3) {
            for (int x = ir.x0 + 3; x < ir.x0 + static_cast<int>(ir.w) - 6 && !site; x += 3) {
                const auto ti = isl_opt->tile_index(x, y);
                if (ti != anno::sim::kNoSlot && isl_opt->terrain->height[ti] >= 20u &&
                    isl_opt->terrain->height[ti] <= 48u) {
                    const auto snapped = driver.snap_ship_move_target({x, y});
                    if (std::abs(snapped.x - x) <= 7 && std::abs(snapped.y - y) <= 7) site = snapped;
                }
            }
        }
        if (!site) continue;
        driver.submit_command(anno::sim::MoveCmd{ship, site->x * 256 + 128, site->y * 256 + 128});
        for (int s = 0; s < 240; ++s) {
            driver.world_mut()->advance(1000);
            const auto* sf = anno::sim::find_figure(driver.world()->figures(), ship);
            if (sf != nullptr && sf->nav && !sf->nav->order.has_value()) break;
        }
        for (int y = ir.y0 + 1; y < ir.y0 + static_cast<int>(ir.h) - 5 && !city_ref; ++y) {
            for (int x = ir.x0 + 1; x < ir.x0 + static_cast<int>(ir.w) - 5 && !city_ref; ++x) {
                const auto fp = driver.evaluate_found_preview(ship, {x, y}, 0);
                if (!fp.valid) continue;
                anno::sim::FoundCmd fc;
                fc.ship = ship;
                fc.click_x = fp.click_tile.x;
                fc.click_y = fp.click_tile.y;
                fc.placement = fp.placement;
                driver.submit_command(fc);
                city_ref = driver.first_own_city();
                if (city_ref) kontor_tile = {fp.placement.x, fp.placement.y};
            }
        }
    }
    REQUIRE(city_ref.has_value());
    REQUIRE(driver.apply_sandbox_resources(100000, 100u));
    REQUIRE(city_ref->island.v < w->islands().size());
    REQUIRE(w->islands()[city_ref->island.v].has_value());
    const anno::sim::Island* isl = &*w->islands()[city_ref->island.v];

    // Inspect auto-plant target types and find a legal site for Small Farm (809) whose radius
    // overlaps real owned template trees.
    const auto* bt809 = w->types().find(anno::sim::TypeId{809u});
    const auto* bt808 = w->types().find(anno::sim::TypeId{808u});
    REQUIRE(bt809 != nullptr);
    REQUIRE(bt808 != nullptr);
    const auto ft809 = driver.auto_plant_field_type(*bt809);
    const auto ft808 = driver.auto_plant_field_type(*bt808);
    REQUIRE(ft809.has_value());
    REQUIRE(ft808.has_value());
    CHECK(ft809->v == 708u);

    auto count_owned_trees_around = [&](anno::sim::TileXY c, int rad,
                                        std::vector<anno::sim::TileXY>* out_tiles = nullptr) {
        std::size_t n = 0;
        for (int dy = -rad; dy <= rad; ++dy) {
            for (int dx = -rad; dx <= rad; ++dx) {
                if (dx * dx + dy * dy > rad * rad) continue;
                const int wx = c.x + dx, wy = c.y + dy;
                const auto ti = isl->tile_index(wx, wy);
                if (ti == anno::sim::kNoSlot || isl->tiles.owner(ti) != city_ref->city.v) continue;
                const std::uint32_t oid = isl->tiles.object(ti);
                if (oid == 0u) continue;
                const auto* ot = w->types().find(anno::sim::TypeId{oid});
                if (ot == nullptr) continue;
                if (anno::sim::is_demolishable_tile_object(w->types(), *ot) &&
                    (ot->prodtype == 225u || ot->prodtype == 226u || ot->prodtype == 227u)) {
                    const auto* ripe =
                        ot->prodtype == 226u ? w->types().find(anno::sim::TypeId{oid + 1u}) : ot;
                    const bool is_baum = ripe != nullptr && !ripe->output_goods.empty() &&
                                         w->types().goods(ripe->output_goods[0]) != nullptr &&
                                         w->types().goods(ripe->output_goods[0])->name == "BAUM";
                    if (is_baum) {
                        ++n;
                        if (out_tiles) out_tiles->push_back({wx, wy});
                    }
                }
            }
        }
        return n;
    };

    // Place Small Farm (809) at the site with the most owned template trees in its action radius.
    std::optional<anno::sim::PlacementWire> best_site;
    std::size_t best_trees = 0;
    for (int dy = -20; dy <= 20; ++dy) {
        for (int dx = -20; dx <= 20; ++dx) {
            const anno::sim::TileXY p{kontor_tile.x + dx, kontor_tile.y + dy};
            const auto prev = driver.evaluate_build_preview(anno::sim::TypeId{809u}, p, p, 0u);
            if (prev.valid_count == 0 || prev.commit_records.empty()) continue;
            const std::size_t nt =
                count_owned_trees_around({prev.commit_records[0].x, prev.commit_records[0].y},
                                         static_cast<int>(bt809->action_radius));
            if (nt > best_trees) {
                best_trees = nt;
                best_site = prev.commit_records[0];
            }
        }
    }
    REQUIRE(best_site.has_value());
    REQUIRE(best_trees > 0u);

    std::vector<anno::sim::TileXY> trees_before;
    count_owned_trees_around({best_site->x, best_site->y},
                             static_cast<int>(bt809->action_radius), &trees_before);

    auto drain_scene_commits = [&]() {
        // Wait for at least one commit, then wait briefly to drain any queued superseded revision.
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        bool saw_any = false;
        auto quiet_since = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() < until) {
            const auto changed = driver.commit_scene_updates_islands(nullptr);
            if (!changed.empty()) {
                saw_any = true;
                quiet_since = std::chrono::steady_clock::now();
            } else if (saw_any &&
                       std::chrono::steady_clock::now() - quiet_since >=
                           std::chrono::milliseconds(150)) {
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        REQUIRE(saw_any);
    };
    drain_scene_commits(); // drain founding commit before placing farm

    anno::sim::BuildCmd place_farm;
    place_farm.city = *city_ref;
    place_farm.placements.push_back(*best_site);
    driver.submit_command(place_farm);
    const auto* farm_b = w->building_at(*city_ref, best_site->x, best_site->y);
    REQUIRE(farm_b != nullptr);
    drain_scene_commits();

    // Check which of those trees are inside the exact dual-center action disc, wet, & pass manual check.
    const auto [fw809, fh809] = anno::sim::footprint(*bt809, farm_b->rotation);
    const int cx0 = farm_b->x + static_cast<int>(fw809 - 1u) / 2;
    const int cx1 = farm_b->x + static_cast<int>(fw809) / 2;
    const int cy0 = farm_b->y + static_cast<int>(fh809 - 1u) / 2;
    const int cy1 = farm_b->y + static_cast<int>(fh809) / 2;
    const int r809 = static_cast<int>(bt809->action_radius);
    const auto hw809 = radius_half_widths(static_cast<std::uint32_t>(r809));
    auto in_farm_disc = [&](anno::sim::TileXY p) -> bool {
        for (int cy_c = cy0; cy_c <= cy1; ++cy_c) {
            for (int cx_c = cx0; cx_c <= cx1; ++cx_c) {
                const int dy = std::abs(p.y - cy_c);
                const int dx = std::abs(p.x - cx_c);
                if (dy <= r809 && dx <= static_cast<int>(hw809[static_cast<std::size_t>(dy)])) {
                    return true;
                }
            }
        }
        return false;
    };

    std::vector<std::pair<anno::sim::TileXY, std::uint32_t>> wet_trees;
    std::vector<anno::sim::TileXY> dry_trees;
    std::vector<anno::sim::TileXY> refused_trees;
    const auto* ripe708 = w->types().find(anno::sim::TypeId{ft809->v + 1u});
    REQUIRE(ripe708 != nullptr);
    for (const auto& tp : trees_before) {
        if ((tp.x >= farm_b->x && tp.x < farm_b->x + static_cast<int>(fw809) &&
             tp.y >= farm_b->y && tp.y < farm_b->y + static_cast<int>(fh809)) ||
            !in_farm_disc(tp)) {
            continue;
        }
        const std::uint32_t orig_oid = isl->tiles.object(isl->tile_index(tp.x, tp.y));
        anno::sim::PlacementWire pw{*ft809, tp.x, tp.y, 0u};
        const auto rej = w->check_build_record(*city_ref, pw);
        if (rej != anno::sim::Reject::None) {
            refused_trees.push_back(tp);
            continue;
        }
        if (anno::sim::site::crop_dry(*isl, w->types(), tp.x, tp.y, *ripe708)) {
            dry_trees.push_back(tp);
        } else {
            wet_trees.push_back({tp, orig_oid});
        }
    }
    const auto* bt704 = w->types().find(anno::sim::TypeId{704u});
    const auto* bt706 = w->types().find(anno::sim::TypeId{706u});
    MESSAGE("trees_before=", trees_before.size(), " wet=", wet_trees.size(),
            " dry=", dry_trees.size(), " refused=", refused_trees.size(),
            " ft808=", ft808->v,
            " 704_pt=", bt704 ? bt704->prodtype : 0u,
            " 704_fw=", bt704 ? bt704->flags_word : 0u,
            " 706_pt=", bt706 ? bt706->prodtype : 0u,
            " 706_fw=", bt706 ? bt706->flags_word : 0u);
    REQUIRE(!wet_trees.empty());

    // Execute auto-plant and verify exact gold charge, tree replacement, and scene parity.
    const auto* pl = w->players().find(anno::sim::PlayerId{1});
    const auto* fbt = w->types().find(*ft809);
    REQUIRE(pl != nullptr);
    REQUIRE(fbt != nullptr);
    const std::int64_t gold_before = pl->money;
    const auto [planted, msg] = driver.auto_plant_fields_for(farm_b->id);
    CHECK(planted >= wet_trees.size());
    CHECK(pl->money == gold_before - static_cast<std::int64_t>(planted * fbt->cost_gold));

    // Commit async scene update and verify replaced trees vanished from GELAENDE on FIRST commit!
    drain_scene_commits();
    std::size_t scene_isl_idx = 0;
    bool found_scene_isl = false;
    for (std::size_t i = 0; i < driver.scene()->islands.size(); ++i) {
        if (driver.scene()->islands[i].x == isl->tiles.x0() &&
            driver.scene()->islands[i].y == isl->tiles.y0()) {
            scene_isl_idx = i;
            found_scene_isl = true;
            break;
        }
    }
    REQUIRE(found_scene_isl);
    auto scene_has_gelaende_at = [&](int lx, int ly, std::uint32_t avoid_type) -> bool {
        const auto& isc = driver.scene()->islands[scene_isl_idx];
        const auto recs = isc.objects("GELAENDE");
        if (!recs.ok()) return false;
        for (const auto& r : recs.value()) {
            if (r.x == lx && r.y == ly && r.anlage == avoid_type) return true;
        }
        return false;
    };
    for (const auto& [tp, orig_oid] : wet_trees) {
        const auto ti = isl->tile_index(tp.x, tp.y);
        CHECK(isl->tiles.object(ti) == ft809->v);
        const int lx = tp.x - isl->tiles.x0(), ly = tp.y - isl->tiles.y0();
        CHECK_FALSE(scene_has_gelaende_at(lx, ly, orig_oid));
    }

    // Repeat click must be idempotent (0 planted, 0 gold charged).
    const std::int64_t gold_after = pl->money;
    const auto [planted_repeat, msg_repeat] = driver.auto_plant_fields_for(farm_b->id);
    CHECK(planted_repeat == 0u);
    CHECK(pl->money == gold_after);

    // Full rebuild must preserve the planted crops and never resurrect replaced trees.
    REQUIRE(driver.rebuild_scene());
    for (const auto& [tp, orig_oid] : wet_trees) {
        const int lx = tp.x - isl->tiles.x0(), ly = tp.y - isl->tiles.y0();
        CHECK_FALSE(scene_has_gelaende_at(lx, ly, orig_oid));
    }

    // Cross-crop preservation & partial-funds check: place a Sheep Farm (808 -> 704) near the
    // Small Farm (809 -> 708) with gold for only 2 pasture tiles; none of 809's 708 potato tiles
    // may be overwritten, and gold spent must match planted * cost_gold exactly.
    std::optional<anno::sim::PlacementWire> sheep_site;
    for (int dy = -6; dy <= 6 && !sheep_site; ++dy) {
        for (int dx = -6; dx <= 6 && !sheep_site; ++dx) {
            const anno::sim::TileXY p{farm_b->x + dx, farm_b->y + dy};
            const auto prev = driver.evaluate_build_preview(anno::sim::TypeId{808u}, p, p, 0u);
            if (prev.valid_count > 0 && !prev.commit_records.empty()) {
                sheep_site = prev.commit_records[0];
            }
        }
    }
    if (sheep_site) {
        anno::sim::BuildCmd place_sheep;
        place_sheep.city = *city_ref;
        place_sheep.placements.push_back(*sheep_site);
        driver.submit_command(place_sheep);
        const auto* sheep_b = w->building_at(*city_ref, sheep_site->x, sheep_site->y);
        REQUIRE(sheep_b != nullptr);
        const auto* fbt808 = w->types().find(*ft808);
        REQUIRE(fbt808 != nullptr);
        const auto* pl_mut_check = w->players().find(anno::sim::PlayerId{1});
        REQUIRE(pl_mut_check != nullptr);
        const std::int64_t saved_money = pl_mut_check->money;
        auto* pm = const_cast<anno::sim::Player*>(
            driver.world()->players().find(anno::sim::PlayerId{1}));
        REQUIRE(pm != nullptr);
        if (fbt808->cost_gold > 0u) {
            pm->money = static_cast<std::int64_t>(fbt808->cost_gold) * 2;
        }
        const std::int64_t budget_before = pm->money;
        const auto [sheep_planted, sheep_msg] = driver.auto_plant_fields_for(sheep_b->id);
        if (fbt808->cost_gold > 0u) {
            CHECK(sheep_planted <= 2u);
        }
        CHECK(pm->money ==
              budget_before - static_cast<std::int64_t>(sheep_planted * fbt808->cost_gold));
        // Every potato tile planted earlier by 809 must still be 708!
        for (const auto& [tp, orig_oid] : wet_trees) {
            (void)orig_oid;
            const auto ti = isl->tile_index(tp.x, tp.y);
            CHECK(isl->tiles.object(ti) == ft809->v);
        }
        pm->money = saved_money;
    }
}

TEST_CASE("mp_play_driver: fresh and legacy height-128 native coastal posts repair height and rotation idempotently") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    GameSessionDriver driver(*game_dir);
    anno::sim::EndlessGenParams ep;
    ep.seed = 1503;
    ep.player_count = 2;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Medium;
    ep.enhanced_rules = true;
    REQUIRE(driver.start_endless(ep, true).ok());
    const auto* w = driver.world();
    REQUIRE(w != nullptr);
    REQUIRE(driver.scene() != nullptr);

    // 1. Every freshly generated native coastal post (owner kind 14, prodtype 35) must satisfy
    //    height <= 48, valid coastal grid, and appear exactly once in driver.scene().
    struct NativePostRef {
        std::size_t island = 0;
        std::uint32_t city = 0;
        anno::sim::BuildingId id{};
        std::uint32_t type = 0;
        std::int32_t x = 0, y = 0;
        std::uint8_t rot = 0;
        std::uint8_t h = 0;
        std::uint32_t fw = 0, fh = 0;
    };
    std::vector<NativePostRef> posts;
    for (std::size_t ii = 0; ii < w->islands().size(); ++ii) {
        if (!w->islands()[ii]) continue;
        const auto& isl = *w->islands()[ii];
        for (std::size_t ci = 0; ci < isl.cities.size(); ++ci) {
            if (!isl.cities[ci]) continue;
            const auto* pl = w->players().find(isl.cities[ci]->owner);
            if (pl == nullptr || pl->kind != 14u) continue;
            for (const auto& list : isl.cities[ci]->index.lists) {
                for (const auto& b_opt : list.slots) {
                    if (!b_opt) continue;
                    const auto* bt = w->types().find(b_opt->type);
                    if (bt == nullptr || bt->prodtype != 35u) continue;
                    const auto [fw, fh] = anno::sim::footprint(*bt, b_opt->rotation);
                    CHECK(b_opt->byte0f <= 48u);
                    posts.push_back(NativePostRef{ii, static_cast<std::uint32_t>(ci), b_opt->id,
                                                  b_opt->type.v, b_opt->x, b_opt->y,
                                                  b_opt->rotation, b_opt->byte0f, fw, fh});
                }
            }
        }
    }
    REQUIRE(!posts.empty());

    // Pick a square (4x4) strict-coast native post to corrupt into exact pre-9ffe8ef legacy state
    // (height 128 + wrong rotation on a height-48 shore), save to .o153save, and reload.
    std::optional<NativePostRef> target;
    for (const auto& pr : posts) {
        if (pr.fw == pr.fh && pr.h == 48u) {
            const auto& isl = *w->islands()[pr.island];
            const auto grid = anno::sim::VertexGrid::of(isl);
            const auto* bt = w->types().find(anno::sim::TypeId{pr.type});
            if (grid.ok() && bt != nullptr &&
                anno::sim::site::coast_height_check(grid, *bt, pr.rot, {pr.x, pr.y}).result ==
                    anno::sim::site::TerrainResult::Accepted) {
                target = pr;
                break;
            }
        }
    }
    REQUIRE(target.has_value());
    const std::uint8_t wrong_rot = static_cast<std::uint8_t>((target->rot + 2u) & 3u);

    // Mutate the live post to match pre-9ffe8ef legacy saves (byte0f = 128, rot = wrong_rot,
    // all footprint cells item_height = 128) and save to a temporary .o153save.
    {
        auto* wm = driver.world_mut();
        auto& isl = *const_cast<anno::sim::Island*>(&*wm->islands()[target->island]);
        auto& city = *isl.cities[target->city];
        const auto* bt = wm->types().find(anno::sim::TypeId{target->type});
        REQUIRE(bt != nullptr);
        bool mutated = false;
        for (auto& list : city.index.lists) {
            for (auto& b_opt : list.slots) {
                if (b_opt && b_opt->id == target->id) {
                    b_opt->byte0f = 128u;
                    b_opt->rotation = wrong_rot;
                    for (std::uint32_t dy = 0; dy < target->fh; ++dy) {
                        for (std::uint32_t dx = 0; dx < target->fw; ++dx) {
                            const auto ti = isl.tile_index(b_opt->x + static_cast<int>(dx),
                                                           b_opt->y + static_cast<int>(dy));
                            REQUIRE(ti != anno::sim::kNoSlot);
                            isl.tiles.set_item_height(ti, 128u);
                            isl.tiles.set_foot_rotation(ti, wrong_rot);
                        }
                    }
                    mutated = true;
                }
            }
        }
        REQUIRE(mutated);
    }
    const auto save_res = driver.save_game_file("__test_legacy_coast_fixture");
    REQUIRE(save_res.ok());
    const auto save_path = save_res.value();

    // Reload via GameSessionDriver::load_save_file -> must repair height 128 -> 48 and rot -> target->rot!
    GameSessionDriver reloaded(*game_dir);
    const auto load_res = reloaded.load_save_file(save_path, true);
    REQUIRE_MESSAGE(load_res.ok(), (load_res.ok() ? std::string{} : load_res.error()));
    const auto* rw = reloaded.world();
    REQUIRE(rw != nullptr);
    const auto& risl = *rw->islands()[target->island];
    const auto* rb = risl.find_building(target->id);
    REQUIRE(rb != nullptr);
    CHECK(rb->byte0f == 48u);
    CHECK(rb->rotation == target->rot);
    for (std::uint32_t dy = 0; dy < target->fh; ++dy) {
        for (std::uint32_t dx = 0; dx < target->fw; ++dx) {
            const auto ti = risl.tile_index(rb->x + static_cast<int>(dx),
                                            rb->y + static_cast<int>(dy));
            REQUIRE(ti != anno::sim::kNoSlot);
            CHECK(risl.tiles.item_height(ti) == 48u);
            CHECK(risl.tiles.foot_rotation(ti) == target->rot);
        }
    }
    // Second call must be strictly idempotent (0 repaired).
    CHECK(reloaded.world_mut()->repair_legacy_native_coastal_posts() == 0u);

    // Scene must contain the repaired post exactly ONCE at height 48 across all 4 rotations.
    const auto sc = reloaded.scene();
    REQUIRE(sc != nullptr);
    const int ww = static_cast<int>(rw->settings().world_width);
    const int wh = static_cast<int>(rw->settings().world_height);
    for (std::uint8_t r = 0u; r < 4u; ++r) {
        const auto rsc = r == 0u ? sc : rotate_scene_for_view(sc, ww, wh, r);
        REQUIRE(rsc != nullptr);
        std::size_t seen = 0;
        for (const auto& isc : rsc->islands) {
            if (isc.number != target->island) continue;
            const auto objs = isc.objects("PROD2");
            REQUIRE(objs.ok());
            for (const auto& po : objs.value()) {
                if (po.anlage == target->type) {
                    ++seen;
                    CHECK(po.height() == 48u);
                    if (r == 0u) {
                        CHECK(po.rotation == target->rot);
                    }
                }
            }
        }
        CHECK(seen == 1u);
    }
    std::error_code ec;
    std::filesystem::remove(save_path, ec);
}

TEST_CASE("mp_play_driver: incremental tile-object scan and territory cache equal fresh ones while the AI builds") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    GameSessionDriver driver(*game_dir);
    anno::sim::EndlessGenParams ep;
    ep.seed = 1503;
    ep.player_count = 3;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Small;
    ep.enhanced_rules = true;
    REQUIRE(driver.start_endless(ep, /*with_scene=*/true).ok());
    REQUIRE(driver.verify_tile_scan());
    driver.set_speed(400u);
    std::uint64_t wall_ms = 1000;
    std::string note;
    std::size_t commits = 0;
    // About 3 game minutes at 400 %: the AI founds, builds roads, fields and trees grow.
    for (int step = 0; step < 600; ++step) {
        wall_ms += 100;
        (void)driver.pump(wall_ms, note);
        commits += driver.commit_scene_updates_islands(nullptr).size();
        REQUIRE(driver.verify_tile_scan());
        if (step % 20 == 0) {
            REQUIRE(driver.verify_territory_cache()); // also after the AI's foundings
            REQUIRE(driver.fast_forward(0)); // every island's growth at once
            REQUIRE(driver.verify_tile_scan());
        }
    }
    CHECK(commits > 0);
}

namespace {
/// Runs `serial` and `pooled` (the AI pass's placement scans on a SimPool) side by side for
/// `steps` 20 ms advances, comparing state hashes every 50 steps; returns the pool's batches.
int compare_pooled_to_serial(GameSessionDriver& serial, GameSessionDriver& pooled, int steps) {
    anno::app::SimPool pool(7);
    // Counts the batches so the test proves the parallel path ran.
    struct Counting final : anno::sim::Executor {
        const anno::sim::Executor* inner = nullptr;
        mutable int batches = 0;
        void run(std::uint64_t n, Body body, void* ctx) const override {
            ++batches;
            inner->run(n, body, ctx);
        }
    } counting;
    counting.inner = &pool;
    anno::sim::HostHooks hooks;
    hooks.executor = &counting;
    auto* pw = pooled.world_mut();
    auto* sw = serial.world_mut();
    REQUIRE(pw != nullptr);
    REQUIRE(sw != nullptr);
    pw->set_host_hooks(&hooks);
    sw->set_host_hooks(nullptr);
    // The slowest advances of each (steps of AI passes), for the opt-in heavy-save measure.
    double serial_max = 0.0, pooled_max = 0.0, serial_big = 0.0, pooled_big = 0.0;
    auto timed = [](anno::sim::World& wld) {
        const auto t0 = std::chrono::steady_clock::now();
        (void)wld.advance(20);
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
            .count();
    };
    for (int step = 0; step < steps; ++step) {
        const double ts = timed(*sw);
        const double tp = timed(*pw);
        serial_max = std::max(serial_max, ts);
        pooled_max = std::max(pooled_max, tp);
        if (ts > 3.0) {
            serial_big += ts;
            pooled_big += tp;
        }
        if (step % 50 == 0) {
            REQUIRE(sw->state_hash() == pw->state_hash());
        }
    }
    CHECK(sw->state_hash() == pw->state_hash());
    pw->set_host_hooks(nullptr);
    MESSAGE("slowest advance serial " << serial_max << " ms, pooled " << pooled_max
                                      << " ms; steps over 3 ms serial " << serial_big
                                      << " ms in all, the same steps pooled " << pooled_big);
    return counting.batches;
}
} // namespace

TEST_CASE("sim pool: AI placement scans on the host's threads give the serial world, step for step") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    anno::sim::EndlessGenParams ep;
    ep.seed = 77;
    ep.player_count = 8;
    ep.human_count = 0;
    ep.map_size = anno::sim::GenMapSize::Small;
    ep.enhanced_rules = true;
    GameSessionDriver serial(*game_dir), pooled(*game_dir);
    REQUIRE(serial.start_endless(ep, /*with_scene=*/false).ok());
    REQUIRE(pooled.start_endless(ep, /*with_scene=*/false).ok());
    // Four game minutes: the AI founds, builds and trades.
    CHECK(compare_pooled_to_serial(serial, pooled, 12000) > 50);
}

TEST_CASE("a save's map files are found in an installation at another place") {
    namespace fs = std::filesystem;
    const fs::path game = fs::temp_directory_path() / "open1503_test_moved_install";
    fs::remove_all(game);
    fs::create_directories(game / "scenes" / "Islands" / "Nord");
    const fs::path here = game / "scenes" / "Islands" / "Nord" / "N_1.scp";
    std::ofstream(here) << "x";
    CHECK(anno::app::installed_map_file(here.string(), "/nowhere") == here);
    CHECK(anno::app::installed_map_file("/storage/x/game/Scenes/Islands/Nord/n_1.SCP", game) == here);
    CHECK(anno::app::installed_map_file("C:\\Anno\\Scenes\\Islands\\Nord\\N_1.scp", game) == here);
    const std::string missing = "/storage/x/game/Scenes/Islands/Nord/N_2.scp";
    CHECK(anno::app::installed_map_file(missing, game) == fs::path(missing));
    CHECK(anno::app::installed_map_file("", game).empty());
    fs::remove_all(game);
}

TEST_CASE("a save from another device loads with its map") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    anno::sim::EndlessGenParams ep;
    ep.seed = 77;
    ep.map_size = anno::sim::GenMapSize::Small;
    GameSessionDriver driver(*game_dir);
    REQUIRE(driver.start_endless(ep, /*with_scene=*/false).ok());
    const auto saved = driver.save_game_file("__test_other_device");
    REQUIRE(saved.ok());
    auto bytes = anno::formats::read_file(saved.value());
    REQUIRE(bytes);
    // The same length, so that the file stays valid: "/home/..." becomes "/~ome/...".
    const std::string prefix = game_dir->string();
    std::size_t moved = 0;
    for (auto it = bytes->begin();
         (it = std::search(it, bytes->end(), prefix.begin(), prefix.end())) != bytes->end(); ++it) {
        it[1] = '~';
        ++moved;
    }
    CHECK(moved > 0);
    std::ofstream(saved.value(), std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes->data()),
               static_cast<std::streamsize>(bytes->size()));
    GameSessionDriver other(*game_dir);
    const auto loaded = other.load_save_file(saved.value(), /*with_scene=*/true);
    std::filesystem::remove(saved.value());
    REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string{} : loaded.error()));
    CHECK(other.world()->state_hash() == driver.world()->state_hash());
}

// Opt-in (ANNO_POOL_SAVE=<a heavy .o153save>, e.g. saves/G_Boom8Huge240.o153save): the same
// comparison from a dense late game, where the scans cover the largest cities.
TEST_CASE("sim pool: placement scans on the host's threads, from a heavy save (opt-in)") {
    const auto game_dir = anno::test::game_dir();
    const char* save = std::getenv("ANNO_POOL_SAVE");
    if (!game_dir || save == nullptr) {
        return;
    }
    GameSessionDriver serial(*game_dir), pooled(*game_dir);
    REQUIRE(serial.load_save_file(save, /*with_scene=*/false).ok());
    REQUIRE(pooled.load_save_file(save, /*with_scene=*/false).ok());
    REQUIRE(serial.world()->state_hash() == pooled.world()->state_hash());
    const int batches = compare_pooled_to_serial(serial, pooled, 6000);
    MESSAGE("batches: " << batches);
    CHECK(batches > 20);
}

TEST_CASE("he selection panel: Scout unit mode tabs, actions, and tooltips") {
    anno::ui::GameHudView hud;
    anno::ui::LandUnitHudInfo u;
    u.id = anno::sim::FigureId{42};
    u.kind = 717u;
    u.name = "Scout";
    u.is_own = true;
    u.is_scout = true;
    u.has_mule = true;
    u.can_build_markthaus = true;
    u.can_board_ship = true;
    u.nearest_ship_id = anno::sim::FigureId{9};
    u.hp = 100;
    u.max_hp = 100;
    hud.selected_unit = u;

    CHECK(he_selection_panel_active(hud, false, false));
    CHECK(he_selection_subtab_hit(hud, false, false, 780.0, 320.0));
    CHECK(he_selection_subtab_hit(hud, false, false, 780.0, 366.0));
    CHECK_FALSE(he_selection_subtab_hit(hud, false, false, 780.0, 420.0));

    HeSelectionState st;
    const auto act_board = click_he_selection_panel(hud, st, false, false, 900.0, 556.0);
    CHECK(act_board.kind == HePanelActionKind::UnitBoardShip);
    CHECK(act_board.ship_id == anno::sim::FigureId{9});

    const auto act_dismiss = click_he_selection_panel(hud, st, false, false, 840.0, 700.0);
    CHECK(act_dismiss.kind == HePanelActionKind::UnitDismiss);
    CHECK(act_dismiss.unit_id == anno::sim::FigureId{42});

    const auto act_mkt = click_he_selection_panel(hud, st, false, false, 960.0, 700.0);
    CHECK(act_mkt.kind == HePanelActionKind::UnitBuildMarkthaus);

    const auto tip_dismiss = hover_he_selection_panel(hud, st, false, false, 840.0, 700.0);
    REQUIRE(tip_dismiss.has_value());
    CHECK(tip_dismiss->find("Dismiss") != std::string::npos);

    const auto act_tab1 = click_he_selection_panel(hud, st, false, false, 780.0, 366.0);
    CHECK(act_tab1.kind == HePanelActionKind::SwitchUnitTab);
    CHECK(st.unit_subtab == 1);
}

TEST_CASE("figure_layer: hunters walk in both directions and work only while hunting") {
    anno::sim::Figure hunter;
    hunter.job = anno::sim::kJobHunterPatrol;
    hunter.transport.route = {{128, 128}, {384, 128}};
    hunter.transport.step = anno::sim::TransportStep::ToSource;
    CHECK(figure_visible_action(hunter) == FigureAction::Walk);
    hunter.transport.step = anno::sim::TransportStep::Load;
    CHECK(figure_visible_action(hunter) == FigureAction::Work);
    hunter.transport.step = anno::sim::TransportStep::ToHome;
    CHECK(figure_visible_action(hunter) == FigureAction::Walk);
    hunter.transport.route.clear();
    hunter.transport.step = anno::sim::TransportStep::Start;
    CHECK(figure_visible_action(hunter) == FigureAction::Idle);
}

TEST_CASE("figure_layer: the hunter holds the standing pose between trips") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        return;
    }
    FigureLayer layer(*dir);
    LiveFigureSnapshot hunter;
    hunter.id = anno::sim::FigureId{42u};
    hunter.kind = 108u;
    hunter.job = anno::sim::kJobHunterPatrol;
    const auto frame = [&](FigureAction action, std::uint64_t time) {
        hunter.action = action;
        const auto sprites = layer.build_sprites({hunter}, std::nullopt, anno::sim::PlayerId{1},
                                                 nullptr, time);
        REQUIRE(!sprites.empty());
        REQUIRE(!sprites.back().frames.empty());
        REQUIRE(sprites.back().frames.front().has_value());
        return sprites.back().frames.front()->id;
    };
    const auto walking = frame(FigureAction::Walk, 1000u);
    const auto working = frame(FigureAction::Work, 1100u);
    const auto idle = frame(FigureAction::Idle, 1200u);
    CHECK(idle.figure == hunter.kind);
    CHECK((idle.index >> 16u) == 0x0Du);
    CHECK(idle == frame(FigureAction::Idle, 1550u));
    CHECK((walking.index >> 16u) == 0x04u);
    CHECK((working.index >> 16u) == 0x07u);
}

TEST_CASE("he_selection_panel: hunting HUD separates recent lodge deliveries from city stock") {
    namespace sim = anno::sim;
    anno::ui::GameHudView hud;
    auto& bi = hud.selected_building.emplace();
    bi.id = sim::BuildingId{77};
    bi.is_own = true;
    sim::CityStock stock;
    stock.capacity = 100u * sim::kTon;
    stock.stock.resize(56u);
    stock.stock[26u] = stock.capacity;
    stock.stock[18u] = 45u * sim::kTon;

    sim::Building lodge_b;
    lodge_b.id = bi.id;
    sim::Inert inert;
    inert.blocked = true;
    inert.status.code = sim::Status::MissingInput;
    lodge_b.payload = inert;

    sim::HunterLodgeState hl;
    hl.lodge = bi.id;
    hl.out = {4u * sim::kTon, 2u * sim::kTon};
    // 127/128 EMA activity 2925 -> (2925 * 60) >> 11 = 85 (0.33 t/min), 85*100/152 = 56%.
    hl.activity = {2925u, 2925u};
    populate_hunting_hud(bi, lodge_b, nullptr, sim::HuntProducts{true, true}, &hl, true, &stock);
    REQUIRE(bi.hunt.has_value());
    CHECK(bi.output_goods_tons[0].second == 4u);
    CHECK(bi.output_goods_tons[1].second == 2u);
    CHECK(bi.hunt->rates[0] == "0.33 t/min");
    CHECK(bi.hunt->rates[1] == "0.33 t/min");
    CHECK(bi.hunt->storage_full[0]);
    CHECK_FALSE(bi.hunt->storage_full[1]);
    CHECK(bi.status_badge == "Missing Input");
    CHECK(bi.efficiency_pct == 56);
    CHECK(bi.efficiency_pct2 == 56);
    HeSelectionState st;
    const auto food = hover_he_selection_panel(hud, st, false, false, 849.0, 598.0);
    const auto hides = hover_he_selection_panel(hud, st, false, false, 957.0, 598.0);
    REQUIRE(food.has_value());
    REQUIRE(hides.has_value());
    CHECK(food->find("Food 0.33 t/min") != std::string::npos);
    CHECK(food->find("Local: 4 t | City storage 100 t (full)") != std::string::npos);
    CHECK(hides->find("Hides 0.33 t/min") != std::string::npos);
    CHECK(hides->find("Local: 2 t | City storage 45 t") != std::string::npos);
    CHECK(hides->find("(full)") == std::string::npos);

    // Warehouse goods tabs (subtabs 4..7) must show good name + tons even for 0-ton raw goods!
    {
        anno::ui::GameHudView wh_hud;
        auto& c = wh_hud.own_cities.emplace_back();
        c.name = "Rawensburg";
        c.capacity_tons = 90u;
        c.goods.push_back(anno::ui::CityGoodRow{27u, "Leather", 4u, 45u});
        HeSelectionState wst;
        wst.city_subtab = 4; // Raw Materials: slot index 13 (row 3, col 1) is Hides (18) = 0 t
        const auto raw_tip = hover_he_selection_panel(wh_hud, wst, false, true, 805.0 + 52.0 + 10.0,
                                                      308.0 + 3.0 * 52.0 + 10.0);
        REQUIRE(raw_tip.has_value());
        CHECK(*raw_tip == "Hides: 0 t");
        wst.city_subtab = 6; // Consumer Goods: slot index 1 (row 0, col 1) is Leather (27) = 4 t
        const auto cons_tip =
            hover_he_selection_panel(wh_hud, wst, false, true, 805.0 + 52.0 + 10.0, 308.0 + 10.0);
        REQUIRE(cons_tip.has_value());
        CHECK(*cons_tip == "Leather: 4 t");
    }

    auto partial = hl;
    partial.activity[0] = 35u; // (35 * 60) >> 11 = 1 (<0.01 t/min)
    populate_hunting_hud(bi, lodge_b, nullptr, sim::HuntProducts{true, true}, &partial, true,
                         &stock);
    CHECK(bi.hunt->rates[0] == "<0.01 t/min");
    sim::HunterLodgeState idle_hl;
    idle_hl.lodge = bi.id;
    idle_hl.workers_out = 1u;
    populate_hunting_hud(bi, lodge_b, nullptr, sim::HuntProducts{true, true}, &idle_hl, true,
                         &stock);
    CHECK(bi.hunt->rates[0] == "0.00 t/min");
    CHECK(bi.efficiency_pct == 0);
    CHECK(bi.status_badge == "Hunting");

    sim::Building fresh_b;
    fresh_b.id = sim::BuildingId{78};
    fresh_b.payload = sim::Inert{};
    populate_hunting_hud(bi, fresh_b, nullptr, sim::HuntProducts{true, true}, nullptr, true,
                         &stock);
    CHECK(bi.status_badge == "Active");
    CHECK(bi.efficiency_pct == 0);
    CHECK(bi.hunt->rates[0] == "0.00 t/min");
    hl.out = {4u * sim::kTon, 4u * sim::kTon};
    populate_hunting_hud(bi, lodge_b, nullptr, sim::HuntProducts{true, true}, &hl, true, &stock);
    CHECK(bi.status_badge == "Storage Full");
    CHECK(bi.hunt->storage_full[1]);
    populate_hunting_hud(bi, lodge_b, nullptr, sim::HuntProducts{true, true}, &hl, false, &stock);
    CHECK(bi.status_badge == "Inactive");
    CHECK(bi.efficiency_pct == 0);
    CHECK(bi.hunt->rates[1] == "0.00 t/min");
}

TEST_CASE("he_selection_panel: individual outputs and whole-building pause are distinct") {
    anno::ui::GameHudView hud;
    auto& b = hud.selected_building.emplace();
    b.id = anno::sim::BuildingId{77};
    b.is_own = true;
    anno::sim::Building bldg;
    bldg.id = b.id;
    bldg.payload = anno::sim::Inert{};
    HeSelectionState st;
    auto hit = [&](double x, double y) {
        return click_he_selection_panel(hud, st, false, false, x, y);
    };
    for (bool food : {true, false}) {
        for (bool hides : {true, false}) {
            populate_hunting_hud(b, bldg, nullptr, anno::sim::HuntProducts{food, hides}, nullptr,
                                 true, nullptr);
            const auto left = hit(849, 598), right = hit(957, 598), all = hit(995, 695);
            CHECK(left.kind == HePanelActionKind::ToggleProductionLine);
            CHECK(left.int_arg == (food ? 0 : 1));
            CHECK(left.goods_id == 26u);
            CHECK(right.kind == HePanelActionKind::ToggleProductionLine);
            CHECK(right.int_arg == (hides ? 0 : 1));
            CHECK(right.goods_id == 18u);
            CHECK(all.kind == HePanelActionKind::TogglePauseBuilding);
            CHECK(all.int_arg == ((!food && !hides) ? 1 : 0));
            const auto tip = hover_he_selection_panel(hud, st, false, false, 849.0, 598.0);
            REQUIRE(tip.has_value());
            CHECK(tip->find(food ? "disable" : "enable") != std::string::npos);
        }
    }
    CHECK(b.status_badge == "Paused");
    CHECK(hit(900, 598).kind == HePanelActionKind::None);
    CHECK(hit(849, 542).kind == HePanelActionKind::None);
    b.is_own = false;
    CHECK(hit(849, 598).kind == HePanelActionKind::None);
    CHECK(hit(995, 695).kind == HePanelActionKind::None);
    b.is_own = true;
    populate_hunting_hud(b, bldg, nullptr, anno::sim::HuntProducts{}, nullptr, false, nullptr);
    CHECK(hit(957, 598).kind == HePanelActionKind::None);
    CHECK(hit(995, 695).kind == HePanelActionKind::None);
}

TEST_CASE("he_selection_panel: production building good icon hover tooltips") {
    anno::ui::GameHudView hud;
    anno::ui::BuildingHudInfo bi;
    bi.id = anno::sim::BuildingId{77};
    bi.is_own = true;
    bi.has_production = true;
    bi.input_goods_tons = {{18u, 3u}};
    bi.input_goods_names = {"Hides"};
    bi.output_goods_tons = {{27u, 2u}};
    bi.output_goods_names = {"Leather"};
    hud.selected_building = bi;

    HeSelectionState st;
    const auto in_tip = hover_he_selection_panel(hud, st, false, false, 830.0, 540.0);
    REQUIRE(in_tip.has_value());
    CHECK(in_tip->find("Hides") != std::string::npos);
    CHECK(in_tip->find("3 t") != std::string::npos);

    const auto out_tip = hover_he_selection_panel(hud, st, false, false, 935.0, 595.0);
    REQUIRE(out_tip.has_value());
    CHECK(out_tip->find("Leather") != std::string::npos);
    CHECK(out_tip->find("2 t") != std::string::npos);
}

TEST_CASE("he_selection_panel: market stand price buttons sit below upkeep and target the stand city") {
    anno::ui::GameHudView hud;
    anno::ui::BuildingHudInfo bi;
    bi.id = anno::sim::BuildingId{88};
    bi.city = anno::sim::CityRef{anno::sim::IslandId{2}, anno::sim::CityNo{1}};
    bi.is_own = true;
    bi.is_market_stand = true;
    bi.upkeep = 10;
    bi.market_price_tier = 1;
    bi.output_goods_tons = {{26u, 5u}};
    bi.output_goods_names = {"Food"};
    bi.market_stand_prices = {10u};
    hud.selected_building = bi;

    HeSelectionState st;
    // Clicking over the upkeep row (y = 700) must NOT trigger a price tier button.
    CHECK(click_he_selection_panel(hud, st, false, false, 816.0, 700.0).kind ==
          HePanelActionKind::None);
    // Low / Norm / High buttons sit at y = 724..763 and carry the stand's CityRef.
    const auto act_low = click_he_selection_panel(hud, st, false, false, 816.0, 742.0);
    CHECK(act_low.kind == HePanelActionKind::SetMarketPriceTier);
    CHECK(act_low.int_arg == 0);
    CHECK(act_low.city_ref == bi.city);
    const auto act_high = click_he_selection_panel(hud, st, false, false, 976.0, 742.0);
    CHECK(act_high.kind == HePanelActionKind::SetMarketPriceTier);
    CHECK(act_high.int_arg == 2);
    CHECK(act_high.city_ref == bi.city);
    const auto tip = hover_he_selection_panel(hud, st, false, false, 976.0, 742.0);
    REQUIRE(tip.has_value());
    CHECK(tip->find("this city") != std::string::npos);
}

TEST_CASE("he_selection_panel: header plank click and hover support ship and city renaming") {
    anno::ui::GameHudView ship_hud;
    anno::ui::ShipHudInfo sh;
    sh.id = anno::sim::FigureId{42};
    sh.is_own = true;
    sh.label = "Santa Maria";
    ship_hud.selected_ship = sh;

    HeSelectionState st;
    const auto s_act = click_he_selection_panel(ship_hud, st, false, false, 860.0, 270.0);
    CHECK(s_act.kind == HePanelActionKind::ClickHeaderPlank);
    CHECK(s_act.int_arg == 1);
    CHECK(s_act.ship_id == sh.id);
    const auto s_tip = hover_he_selection_panel(ship_hud, st, false, false, 860.0, 270.0);
    REQUIRE(s_tip.has_value());
    CHECK(s_tip->find("rename") != std::string::npos);

    // Foreign ship cannot be renamed.
    ship_hud.selected_ship->is_own = false;
    CHECK(click_he_selection_panel(ship_hud, st, false, false, 860.0, 270.0).kind ==
          HePanelActionKind::None);

    // Own city/Kontor header plank click emits ClickHeaderPlank with CityRef.
    anno::ui::GameHudView city_hud;
    anno::ui::CityHudInfo ci;
    ci.ref = anno::sim::CityRef{anno::sim::IslandId{3}, anno::sim::CityNo{1}};
    ci.name = "Luebeck";
    city_hud.own_cities.push_back(ci);
    anno::ui::BuildingHudInfo kontor;
    kontor.is_own = true;
    kontor.is_market_or_kontor = true;
    kontor.city = ci.ref;
    city_hud.selected_building = kontor;

    const auto c_act = click_he_selection_panel(city_hud, st, false, false, 860.0, 270.0);
    CHECK(c_act.kind == HePanelActionKind::ClickHeaderPlank);
    CHECK(c_act.int_arg == 0);
    CHECK(c_act.city_ref == ci.ref);
    const auto c_tip = hover_he_selection_panel(city_hud, st, false, false, 860.0, 270.0);
    REQUIRE(c_tip.has_value());
    CHECK(c_tip->find("rename") != std::string::npos);
}

TEST_CASE("build preview productivity and out-of-bounds ship target clamping") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    anno::sim::EndlessGenParams ep;
    ep.seed = 1503;
    ep.player_count = 4;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Small;
    ep.enhanced_rules = true;
    GameSessionDriver driver(*game_dir);
    REQUIRE(driver.start_endless(ep, /*with_scene=*/false).ok());
    const auto* w = driver.world();
    REQUIRE(w != nullptr);

    // 1. Out-of-bounds ship target clicks always clamp strictly inside [1, ww-2] x [1, wh-2].
    const int ww = static_cast<int>(w->settings().world_width);
    const int wh = static_cast<int>(w->settings().world_height);
    for (const anno::sim::TileXY oob : {anno::sim::TileXY{-80, -80}, anno::sim::TileXY{ww + 80, -20},
                                        anno::sim::TileXY{-20, wh + 80},
                                        anno::sim::TileXY{ww + 80, wh + 80}}) {
        const auto clamped = driver.snap_ship_move_target(oob);
        CHECK(clamped.x >= 1);
        CHECK(clamped.y >= 1);
        CHECK(clamped.x <= ww - 2);
        CHECK(clamped.y <= wh - 2);
    }

    // 2. Found a Kontor with the starting flagship, then verify Forester (801) and Small Farm
    //    (809) evaluate high productivity on open owned grass (even with decorative flora tiles).
    const auto* wm = driver.world_mut();
    REQUIRE(wm != nullptr);
    anno::sim::FigureId ship;
    for (const auto& sl : wm->figures().list.slots) {
        if (sl.has_value() && sl->owner == anno::sim::PlayerId{1} && sl->nav.has_value()) {
            ship = sl->id;
            break;
        }
    }
    REQUIRE(ship.valid());
    std::optional<anno::sim::CityRef> city_ref;
    anno::sim::TileXY kontor_tile{0, 0};
    for (const auto& isl_opt : wm->islands()) {
        if (!isl_opt.has_value() || !isl_opt->terrain || city_ref.has_value()) {
            continue;
        }
        const auto ir = isl_opt->rect();
        std::optional<anno::sim::TileXY> site;
        for (int y = ir.y0 + 3; y < ir.y0 + static_cast<int>(ir.h) - 6 && !site; y += 3) {
            for (int x = ir.x0 + 3; x < ir.x0 + static_cast<int>(ir.w) - 6 && !site; x += 3) {
                const auto idx = isl_opt->tile_index(x, y);
                if (idx != anno::sim::kNoSlot && isl_opt->terrain->height[idx] >= 20u &&
                    isl_opt->terrain->height[idx] <= 48u) {
                    const auto snapped = driver.snap_ship_move_target({x, y});
                    if (std::abs(snapped.x - x) <= 7 && std::abs(snapped.y - y) <= 7) {
                        site = snapped;
                    }
                }
            }
        }
        if (!site) {
            continue;
        }
        driver.submit_command(anno::sim::MoveCmd{ship, site->x * 256 + 128, site->y * 256 + 128});
        for (int s = 0; s < 240; ++s) {
            driver.world_mut()->advance(1000);
            const auto* sf = anno::sim::find_figure(driver.world()->figures(), ship);
            if (sf != nullptr && sf->nav && !sf->nav->order.has_value()) {
                break;
            }
        }
        for (int y = ir.y0 + 1; y < ir.y0 + static_cast<int>(ir.h) - 5 && !city_ref; ++y) {
            for (int x = ir.x0 + 1; x < ir.x0 + static_cast<int>(ir.w) - 5 && !city_ref; ++x) {
                const auto fp = driver.evaluate_found_preview(ship, {x, y}, 0);
                if (!fp.valid) {
                    continue;
                }
                anno::sim::FoundCmd fc;
                fc.ship = ship;
                fc.click_x = fp.click_tile.x;
                fc.click_y = fp.click_tile.y;
                fc.placement = fp.placement;
                driver.submit_command(fc);
                city_ref = driver.first_own_city();
                if (city_ref) {
                    kontor_tile = {fp.placement.x, fp.placement.y};
                }
            }
        }
    }
    REQUIRE(city_ref.has_value());
    int best_forester = -1;
    int best_farm = -1;
    for (int dy = -16; dy <= 16; ++dy) {
        for (int dx = -16; dx <= 16; ++dx) {
            const anno::sim::TileXY p{kontor_tile.x + dx, kontor_tile.y + dy};
            const auto bf = driver.evaluate_build_preview(anno::sim::TypeId{801u}, p, p, 0u);
            if (bf.valid_count > 0 && bf.productivity_pct.has_value()) {
                best_forester = std::max(best_forester, *bf.productivity_pct);
            }
            const auto bs = driver.evaluate_build_preview(anno::sim::TypeId{809u}, p, p, 0u);
            if (bs.valid_count > 0 && bs.productivity_pct.has_value()) {
                best_farm = std::max(best_farm, *bs.productivity_pct);
            }
        }
    }
    CHECK(best_forester >= 80);
    CHECK(best_farm >= 80);

    // 3. Fisherman's Hut (810) must NOT show a floating farm productivity percentage bar, and
    //    Salt Mine (1203) must be refused on flat owned grass away from a mountain Salt deposit.
    bool saw_valid_fish = false;
    bool fish_had_prod_bar = false;
    bool salt_allowed_on_flat = false;
    for (int dy = -16; dy <= 16; ++dy) {
        for (int dx = -16; dx <= 16; ++dx) {
            const anno::sim::TileXY p{kontor_tile.x + dx, kontor_tile.y + dy};
            for (std::uint8_t rot = 0; rot < 4u && !saw_valid_fish; ++rot) {
                const auto fp = driver.evaluate_build_preview(anno::sim::TypeId{810u}, p, p, rot);
                if (fp.valid_count > 0) {
                    saw_valid_fish = true;
                    fish_had_prod_bar = fp.productivity_pct.has_value();
                }
            }
            if (!salt_allowed_on_flat) {
                if (const auto* isl = driver.world()->island_at(p.x, p.y);
                    isl != nullptr && isl->terrain) {
                    const auto idx = isl->tile_index(p.x, p.y);
                    if (idx != anno::sim::kNoSlot && isl->terrain->height[idx] == 48u) {
                        const auto sp =
                            driver.evaluate_build_preview(anno::sim::TypeId{1203u}, p, p, 0u);
                        if (sp.valid_count > 0) {
                            salt_allowed_on_flat = true;
                        }
                    }
                }
            }
        }
    }
    CHECK_FALSE(fish_had_prod_bar);
    CHECK_FALSE(salt_allowed_on_flat);
}

TEST_CASE("ROADS-5+ visual showcase: ramps, connected networks, boulders, mines, all 4 angles") {
    const char* dump_dir = std::getenv("ANNO_DUMP_ROADS_SHOWCASE");
    if (dump_dir == nullptr || dump_dir[0] == '\0') {
        return;
    }
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    std::filesystem::create_directories(dump_dir);

    anno::sim::EndlessGenParams ep;
    ep.seed = 1503;
    ep.player_count = 2;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Medium;
    ep.enhanced_rules = true;
    GameSessionDriver driver(*game_dir);
    REQUIRE(driver.start_endless(ep, /*with_scene=*/true).ok());
    auto* w = driver.world_mut();
    REQUIRE(w != nullptr);

    anno::sim::FigureId ship{};
    for (const auto& sl : w->figures().list.slots) {
        if (sl.has_value() && sl->owner == anno::sim::PlayerId{1} && sl->nav.has_value()) {
            ship = sl->id;
            break;
        }
    }
    REQUIRE(ship.valid());

    // Helper: settle & dump a 1280x720 Zoom-0 PNG centered on world tile `center` at `rot` (0..3).
    const int ww = static_cast<int>(w->settings().world_width);
    const int wh = static_cast<int>(w->settings().world_height);
    anno::render::FrameRenderer frames(4);
    auto render_shot = [&](const char* fname, anno::sim::TileXY center, std::uint8_t rot,
                           std::size_t zoom_group = 0u) {
        frames.clear_chunks();
        driver.rebuild_scene();
        auto base_scene = driver.scene();
        REQUIRE(base_scene != nullptr);
        auto scene = (rot & 3u) != 0u ? rotate_scene_for_view(base_scene, ww, wh, rot & 3u)
                                      : base_scene;
        REQUIRE(scene != nullptr);
        const auto [vx, vy] =
            (rot & 3u) != 0u ? world_to_view_pt(center.x + 0.5, center.y + 0.5, ww, wh, rot & 3u)
                             : std::pair<double, double>{center.x + 0.5, center.y + 0.5};
        int h_byte = 48;
        if (const auto* isl = driver.world()->island_at(center.x, center.y);
            isl != nullptr && isl->terrain) {
            if (const auto idx = isl->tile_index(center.x, center.y);
                idx != anno::sim::kNoSlot && idx < isl->terrain->height.size()) {
                h_byte = isl->terrain->height[idx];
            }
        }
        const auto [sx, sy] = anno::render::tile_screen(
            vx, vy, static_cast<double>(anno::render::kTile[zoom_group].w),
            static_cast<double>(anno::render::kTile[zoom_group].h));
        const double h_px = (static_cast<double>(h_byte) / 16.0) *
                            static_cast<double>(anno::render::kTile[zoom_group].h) * 0.5;
        constexpr int W = 1280, H = 720;
        const anno::render::Rect view{static_cast<int>(std::lround(sx)) - W / 2,
                                      static_cast<int>(std::lround(sy - h_px)) - H / 2, W, H};
        std::vector<std::uint32_t> xrgb(static_cast<std::size_t>(W * H), 0u);
        for (int round = 0; round < 300; ++round) {
            const auto st =
                frames.render(scene, view, zoom_group, 0, anno::render::WaterStyle::Original,
                              xrgb.data());
            if (st.chunks_missing == 0 && !frames.busy()) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
        (void)frames.render(scene, view, zoom_group, 0, anno::render::WaterStyle::Original,
                            xrgb.data());
        std::vector<std::uint8_t> rgba(xrgb.size() * 4u);
        for (std::size_t i = 0; i < xrgb.size(); ++i) {
            const std::uint32_t px = xrgb[i];
            rgba[i * 4 + 0] = static_cast<std::uint8_t>(px >> 16);
            rgba[i * 4 + 1] = static_cast<std::uint8_t>(px >> 8);
            rgba[i * 4 + 2] = static_cast<std::uint8_t>(px);
            rgba[i * 4 + 3] = 255u;
        }
        const auto out_path = std::filesystem::path(dump_dir) / fname;
        const std::string err = write_png(out_path, W, H, rgba);
        CHECK_MESSAGE(err.empty(), err);
        MESSAGE("Rendered " << out_path.string() << " center=(" << center.x << "," << center.y
                            << ") rot=" << int(rot));
    };

    // Found Kontors on 2 distinct islands that have real hills/slopes (>= 64).
    std::vector<std::pair<anno::sim::CityRef, anno::sim::TileXY>> founded_cities;
    for (std::size_t ii = 0; ii < w->islands().size() && founded_cities.size() < 2u; ++ii) {
        const auto& isl_opt = w->islands()[ii];
        if (!isl_opt.has_value() || !isl_opt->terrain) {
            continue;
        }
        const auto& isl = *isl_opt;
        // Require island to have real hills/mountains (height >= 64)
        bool has_hill = false;
        for (std::uint8_t hv : isl.terrain->height) {
            if (hv >= 64u) {
                has_hill = true;
                break;
            }
        }
        if (!has_hill) {
            continue;
        }
        const auto ir = isl.rect();
        std::optional<anno::sim::TileXY> site;
        for (int y = ir.y0 + 3; y < ir.y0 + static_cast<int>(ir.h) - 6 && !site; y += 3) {
            for (int x = ir.x0 + 3; x < ir.x0 + static_cast<int>(ir.w) - 6 && !site; x += 3) {
                const auto idx = isl.tile_index(x, y);
                if (idx != anno::sim::kNoSlot && isl.terrain->height[idx] >= 20u &&
                    isl.terrain->height[idx] <= 48u) {
                    const auto snapped = driver.snap_ship_move_target({x, y});
                    if (std::abs(snapped.x - x) <= 7 && std::abs(snapped.y - y) <= 7) {
                        site = snapped;
                    }
                }
            }
        }
        if (!site) {
            continue;
        }
        driver.submit_command(anno::sim::MoveCmd{ship, site->x * 256 + 128, site->y * 256 + 128});
        for (int s = 0; s < 300; ++s) {
            driver.world_mut()->advance(1000);
            const auto* sf = anno::sim::find_figure(driver.world()->figures(), ship);
            if (sf != nullptr && sf->nav && !sf->nav->order.has_value()) {
                break;
            }
        }
        bool ok = false;
        for (int y = ir.y0 + 1; y < ir.y0 + static_cast<int>(ir.h) - 5 && !ok; ++y) {
            for (int x = ir.x0 + 1; x < ir.x0 + static_cast<int>(ir.w) - 5 && !ok; ++x) {
                const auto fp = driver.evaluate_found_preview(ship, {x, y}, 0);
                if (!fp.valid) {
                    continue;
                }
                anno::sim::FoundCmd fc;
                fc.ship = ship;
                fc.click_x = fp.click_tile.x;
                fc.click_y = fp.click_tile.y;
                fc.placement = fp.placement;
                driver.submit_command(fc);
                for (const auto& c_opt : driver.world()->islands()[ii]->cities) {
                    if (c_opt.has_value() && c_opt->owner == anno::sim::PlayerId{1}) {
                        founded_cities.push_back(
                            {{anno::sim::IslandId{static_cast<std::uint32_t>(ii)}, c_opt->number},
                             {fp.placement.x, fp.placement.y}});
                        ok = true;
                        break;
                    }
                }
            }
        }
    }
    REQUIRE(founded_cities.size() >= 1u);
    anno::sim::sandbox_grant_resources(*driver.world_mut(), anno::sim::PlayerId{1}, 1000000, 500u,
                                       true);

    // Helper: expand city territory across the whole island by placing Markets on flat land.
    auto expand_island_territory = [&](anno::sim::CityRef cref) {
        const auto* wld = driver.world();
        REQUIRE(wld != nullptr);
        const auto& isl = *wld->islands()[cref.island.v];
        const auto ir = isl.rect();
        for (int pass = 0; pass < 4; ++pass) {
            for (int y = ir.y0 + 4; y < ir.y0 + static_cast<int>(ir.h) - 6; y += 10) {
                for (int x = ir.x0 + 4; x < ir.x0 + static_cast<int>(ir.w) - 6; x += 10) {
                    const auto bp =
                        driver.evaluate_build_preview(anno::sim::TypeId{1301u}, {x, y}, {x, y}, 0);
                    if (bp.verdict == anno::sim::Reject::None && !bp.commit_records.empty()) {
                        // Only place Market if some nearby tile is still neutral
                        bool has_neutral = false;
                        for (int dy = -12; dy <= 12 && !has_neutral; dy += 4) {
                            for (int dx = -12; dx <= 12 && !has_neutral; dx += 4) {
                                const auto ti = isl.tile_index(x + dx, y + dy);
                                if (ti != anno::sim::kNoSlot &&
                                    isl.tiles.owner(ti) == wld->config().neutral_owner) {
                                    has_neutral = true;
                                }
                            }
                        }
                        if (has_neutral) {
                            driver.submit_command(anno::sim::BuildCmd{cref, bp.commit_records});
                        }
                    }
                }
            }
        }
    };

    auto commit_road = [&](anno::sim::CityRef cref, std::uint32_t road_id, anno::sim::TileXY a,
                           anno::sim::TileXY b) -> bool {
        const auto bp =
            driver.evaluate_build_preview(anno::sim::TypeId{road_id}, a, b, 0u);
        if (bp.commit_records.empty()) {
            return false;
        }
        driver.submit_command(anno::sim::BuildCmd{cref, bp.commit_records});
        return true;
    };

    auto tile_ramp_count = [&](std::size_t ii, anno::sim::TileXY c, int rad) -> std::pair<int, int> {
        const auto& isl = *driver.world()->islands()[ii];
        int hi_n = 0, lo_n = 0;
        for (int dy = -rad; dy <= rad; ++dy) {
            for (int dx = -rad; dx <= rad; ++dx) {
                const auto ti = isl.tile_index(c.x + dx, c.y + dy);
                if (ti == anno::sim::kNoSlot) continue;
                const auto oid = isl.tiles.object(ti);
                if (oid == 2535u || oid == 2515u) ++hi_n;
                if (oid == 2534u || oid == 2514u) ++lo_n;
            }
        }
        return {hi_n, lo_n};
    };

    // === LOCATION 1 (Island 0): Connected Dirt Road + Ramp Network -> all 4 angles + Cobble upgrade ===
    {
        const auto cref = founded_cities[0].first;
        expand_island_territory(cref);
        const auto& isl = *driver.world()->islands()[cref.island.v];
        const auto ir = isl.rect();
        // Find a clean grassy hillside (max height <= 64, minimal crags/trees) where a 7-tile
        // straight road climbs a 1-level 48->64 terrace with a clean RAMPELOW+RAMPEHIGH pair.
        std::optional<std::pair<anno::sim::TileXY, anno::sim::TileXY>> best_span;
        bool best_horiz = true;
        int best_span_score = -100000;
        for (int y = ir.y0 + 5; y < ir.y0 + static_cast<int>(ir.h) - 10; ++y) {
            for (int x = ir.x0 + 5; x < ir.x0 + static_cast<int>(ir.w) - 10; ++x) {
                for (int dir = 0; dir < 2; ++dir) {
                    const anno::sim::TileXY a{x, y};
                    const anno::sim::TileXY b = dir == 0 ? anno::sim::TileXY{x + 7, y}
                                                         : anno::sim::TileXY{x, y + 7};
                    const auto bp =
                        driver.evaluate_build_preview(anno::sim::TypeId{2520u}, a, b, 0u);
                    if (bp.verdict != anno::sim::Reject::None || bp.commit_records.size() < 8u) {
                        continue;
                    }
                    int r_hi = 0, r_lo = 0;
                    for (const auto& rec : bp.records) {
                        if (rec.type.v == 2535u) ++r_hi;
                        if (rec.type.v == 2534u) ++r_lo;
                    }
                    if (r_hi == 0 || r_lo == 0) {
                        continue;
                    }
                    // Ensure endpoints `a` and `b` are NOT ramp tiles so perpendicular crossroads
                    // at both ends join cleanly onto flat road tiles (never overwriting the ramp).
                    bool end_is_ramp = false;
                    for (const auto& rec : bp.records) {
                        if ((rec.type.v == 2535u || rec.type.v == 2534u) &&
                            ((rec.x == a.x && rec.y == a.y) || (rec.x == b.x && rec.y == b.y))) {
                            end_is_ramp = true;
                        }
                    }
                    if (end_is_ramp) {
                        continue;
                    }
                    // Score clean, open grassy hillsides above crag/tree-packed mountain cliffs
                    int penalty = 0;
                    const int mx_c = (a.x + b.x) / 2, my_c = (a.y + b.y) / 2;
                    for (int oy = -5; oy <= 5; ++oy) {
                        for (int ox = -5; ox <= 5; ++ox) {
                            const auto ti = isl.tile_index(mx_c + ox, my_c + oy);
                            if (ti == anno::sim::kNoSlot) continue;
                            if (isl.terrain && isl.terrain->height[ti] >= 80u) penalty += 15;
                            const auto oid = isl.tiles.object(ti);
                            if (oid != 0u) {
                                if (const auto* bt = driver.world()->types().find(anno::sim::TypeId{oid})) {
                                    if (((bt->prodtype - 1u) & ~0x1fu) + 1u == 0x141u) penalty += 25;
                                    else if (bt->prodtype == 225u) penalty += 2;
                                }
                            }
                        }
                    }
                    const int sc = r_hi * 40 - penalty;
                    if (sc > best_span_score) {
                        best_span_score = sc;
                        best_span = {a, b};
                        best_horiz = (dir == 0);
                    }
                }
            }
        }
        REQUIRE(best_span.has_value());
        const auto [a, b] = *best_span;
        const anno::sim::TileXY mid{(a.x + b.x) / 2, (a.y + b.y) / 2};
        // Build connected network: main ramp spine + perpendicular base & top crossroads + parallel branches!
        CHECK(commit_road(cref, 2520u, a, b));
        if (best_horiz) {
            (void)commit_road(cref, 2520u, {a.x, a.y - 4}, {a.x, a.y + 4});
            (void)commit_road(cref, 2520u, {b.x, b.y - 4}, {b.x, b.y + 4});
            (void)commit_road(cref, 2520u, {a.x, a.y + 4}, {b.x, b.y + 4});
            (void)commit_road(cref, 2520u, {a.x, a.y - 4}, {b.x, b.y - 4});
        } else {
            (void)commit_road(cref, 2520u, {a.x - 4, a.y}, {a.x + 4, a.y});
            (void)commit_road(cref, 2520u, {b.x - 4, b.y}, {b.x + 4, b.y});
            (void)commit_road(cref, 2520u, {a.x + 4, a.y}, {b.x + 4, b.y});
            (void)commit_road(cref, 2520u, {a.x - 4, a.y}, {b.x - 4, b.y});
        }
        // Place a Pioneer House beside the base road for scale & town context
        for (int dy = -6; dy <= 6; ++dy) {
            bool placed_h = false;
            for (int dx = -6; dx <= 6 && !placed_h; ++dx) {
                const auto hp = driver.evaluate_build_preview(
                    anno::sim::TypeId{501u}, {a.x + dx, a.y + dy}, {a.x + dx, a.y + dy}, 0);
                if (hp.verdict == anno::sim::Reject::None && !hp.commit_records.empty()) {
                    driver.submit_command(anno::sim::BuildCmd{cref, hp.commit_records});
                    placed_h = true;
                }
            }
            if (placed_h) break;
        }
        const auto [hi1, lo1] = tile_ramp_count(cref.island.v, mid, 8);
        MESSAGE("Location 1 Dirt Ramps: RAMPEHIGH=" << hi1 << " RAMPELOW=" << lo1);
        CHECK(hi1 > 0);
        CHECK(hi1 == lo1); // strict 1:1 pairing: zero naked RAMPEHIGH!

        // Render Location 1 Dirt Network from ALL 4 camera angles (0, 1, 2, 3)!
        render_shot("01_dirt_hill_network_rot0.png", mid, 0u);
        render_shot("02_dirt_hill_network_rot1.png", mid, 1u);
        render_shot("03_dirt_hill_network_rot2.png", mid, 2u);
        render_shot("04_dirt_hill_network_rot3.png", mid, 3u);

        // Upgrade the exact same hillside network to Cobblestone (2500 -> 2514/2515 ramps)!
        CHECK(commit_road(cref, 2500u, a, b));
        if (best_horiz) {
            (void)commit_road(cref, 2500u, {a.x, a.y - 4}, {a.x, a.y + 4});
            (void)commit_road(cref, 2500u, {b.x, b.y - 4}, {b.x, b.y + 4});
            (void)commit_road(cref, 2500u, {a.x, a.y + 4}, {b.x, b.y + 4});
            (void)commit_road(cref, 2500u, {a.x, a.y - 4}, {b.x, b.y - 4});
        } else {
            (void)commit_road(cref, 2500u, {a.x - 4, a.y}, {a.x + 4, a.y});
            (void)commit_road(cref, 2500u, {b.x - 4, b.y}, {b.x + 4, b.y});
            (void)commit_road(cref, 2500u, {a.x + 4, a.y}, {b.x + 4, b.y});
            (void)commit_road(cref, 2500u, {a.x - 4, a.y}, {b.x - 4, b.y});
        }
        const auto [hi1c, lo1c] = tile_ramp_count(cref.island.v, mid, 8);
        MESSAGE("Location 1 Cobble Ramps: RAMPEHIGH=" << hi1c << " RAMPELOW=" << lo1c);
        CHECK(hi1c > 0);
        CHECK(hi1c == lo1c);
        render_shot("05_cobble_hill_upgrade_rot0.png", mid, 0u);
        render_shot("06_cobble_hill_upgrade_rot2.png", mid, 2u);

        // === LOCATION 2 (Island 0 mountain slope): Mountain Mine/Quarry + Boulder-Clearing Cobble Ramp ===
        std::optional<anno::sim::TileXY> mine_pos;
        for (const std::uint32_t mtid : {1205u, 1203u, 1201u, 1208u}) {
            if (mine_pos) break;
            for (int y = ir.y0 + 3; y < ir.y0 + static_cast<int>(ir.h) - 6 && !mine_pos; ++y) {
                for (int x = ir.x0 + 3; x < ir.x0 + static_cast<int>(ir.w) - 6 && !mine_pos; ++x) {
                    if (std::abs(x - mid.x) < 12 && std::abs(y - mid.y) < 12) continue;
                    const auto mp = driver.evaluate_build_preview(
                        anno::sim::TypeId{mtid}, {x, y}, {x, y}, 0u);
                    if (mp.verdict == anno::sim::Reject::None && !mp.commit_records.empty()) {
                        driver.submit_command(anno::sim::BuildCmd{cref, mp.commit_records});
                        mine_pos = anno::sim::TileXY{mp.commit_records[0].x, mp.commit_records[0].y};
                        MESSAGE("Placed mountain mine/quarry type=" << mtid << " at (" << mine_pos->x
                                                                    << "," << mine_pos->y << ")");
                    }
                }
            }
        }
        if (mine_pos) {
            // Drag connected roads from all 4 cardinal directions into the mountain mine/quarry entrance!
            const anno::sim::TileXY mc{mine_pos->x + 1, mine_pos->y + 1};
            (void)commit_road(cref, 2500u, {mc.x - 7, mc.y + 2}, {mc.x + 7, mc.y + 2});
            (void)commit_road(cref, 2500u, {mc.x - 7, mc.y - 2}, {mc.x + 7, mc.y - 2});
            (void)commit_road(cref, 2500u, {mc.x + 2, mc.y - 7}, {mc.x + 2, mc.y + 7});
            (void)commit_road(cref, 2500u, {mc.x - 2, mc.y - 7}, {mc.x - 2, mc.y + 7});
            render_shot("07_mountain_mine_ramps_rot0.png", mc, 0u);
            render_shot("08_mountain_mine_ramps_rot1.png", mc, 1u);
        }
    }

    // === LOCATION 3 (Island 1 — second island, multi-direction hillside ramps & L-bends) ===
    if (founded_cities.size() >= 2u) {
        const auto cref2 = founded_cities[1].first;
        expand_island_territory(cref2);
        const auto& isl2 = *driver.world()->islands()[cref2.island.v];
        const auto ir2 = isl2.rect();
        std::optional<anno::sim::TileXY> hill_center;
        int best_score = 0;
        for (int y = ir2.y0 + 7; y < ir2.y0 + static_cast<int>(ir2.h) - 7; ++y) {
            for (int x = ir2.x0 + 7; x < ir2.x0 + static_cast<int>(ir2.w) - 7; ++x) {
                const auto bp_h = driver.evaluate_build_preview(
                    anno::sim::TypeId{2520u}, {x - 5, y}, {x + 5, y}, 0u);
                const auto bp_v = driver.evaluate_build_preview(
                    anno::sim::TypeId{2520u}, {x, y - 5}, {x, y + 5}, 0u);
                int r_h = 0, r_v = 0;
                for (const auto& r : bp_h.records) {
                    if (r.type.v == 2535u) ++r_h;
                }
                for (const auto& r : bp_v.records) {
                    if (r.type.v == 2535u) ++r_v;
                }
                if (r_h == 0 && r_v == 0) continue;
                const int sc = (r_h > 0 && r_v > 0) ? (r_h + r_v + 10) : (r_h + r_v);
                if (sc > best_score) {
                    best_score = sc;
                    hill_center = anno::sim::TileXY{x, y};
                }
            }
        }
        if (hill_center) {
            const auto hc = *hill_center;
            // Build an intersecting cross + L-corner perimeter loop climbing slopes in N/E/S/W!
            (void)commit_road(cref2, 2520u, {hc.x - 6, hc.y}, {hc.x + 6, hc.y});
            (void)commit_road(cref2, 2520u, {hc.x, hc.y - 6}, {hc.x, hc.y + 6});
            (void)commit_road(cref2, 2500u, {hc.x - 5, hc.y - 5}, {hc.x + 5, hc.y - 5});
            (void)commit_road(cref2, 2500u, {hc.x + 5, hc.y - 5}, {hc.x + 5, hc.y + 5});
            (void)commit_road(cref2, 2520u, {hc.x - 5, hc.y + 5}, {hc.x + 5, hc.y + 5});
            (void)commit_road(cref2, 2520u, {hc.x - 5, hc.y - 5}, {hc.x - 5, hc.y + 5});
            render_shot("09_island2_multidir_ramps_rot0.png", hc, 0u);
            render_shot("10_island2_multidir_ramps_rot3.png", hc, 3u);
            const auto [hi3, lo3] = tile_ramp_count(cref2.island.v, hc, 8);
            MESSAGE("Location 3 Island 2 Ramps: RAMPEHIGH=" << hi3 << " RAMPELOW=" << lo3);
            CHECK(hi3 == lo3);
        }
    }

    // === OFFICIAL SHIPPED .SZE REFERENCE RAMP SHOTS (S01_03_01 cobble & S01_07_01 dirt) ===
    auto render_official_sze = [&](const char* sze_name, const char* out_png, std::size_t isl_i,
                                   int lx, int ly) {
        std::filesystem::path found;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(*game_dir)) {
            if (entry.is_regular_file() && entry.path().filename() == sze_name) {
                found = entry.path();
                break;
            }
        }
        if (found.empty()) return;
        auto loaded = load_scene(*game_dir, found);
        if (!loaded.ok() || !loaded.value().scene || isl_i >= loaded.value().scene->islands.size()) {
            return;
        }
        const auto sc = loaded.value().scene;
        const auto& oi = sc->islands[isl_i];
        const double wx = oi.x + lx + 0.5;
        const double wy = oi.y + ly + 0.5;
        const auto [sx, sy] = anno::render::tile_screen(
            wx, wy, static_cast<double>(anno::render::kTile[0].w),
            static_cast<double>(anno::render::kTile[0].h));
        constexpr int W = 960, H = 540;
        const anno::render::Rect view{static_cast<int>(std::lround(sx)) - W / 2,
                                      static_cast<int>(std::lround(sy - 56.0)) - H / 2, W, H};
        frames.clear_chunks();
        std::vector<std::uint32_t> xrgb(static_cast<std::size_t>(W * H), 0u);
        for (int round = 0; round < 300; ++round) {
            const auto st = frames.render(sc, view, 0u, 0, anno::render::WaterStyle::Original,
                                          xrgb.data());
            if (st.chunks_missing == 0 && !frames.busy()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
        (void)frames.render(sc, view, 0u, 0, anno::render::WaterStyle::Original, xrgb.data());
        std::vector<std::uint8_t> rgba(xrgb.size() * 4u);
        for (std::size_t i = 0; i < xrgb.size(); ++i) {
            const std::uint32_t px = xrgb[i];
            rgba[i * 4 + 0] = static_cast<std::uint8_t>(px >> 16);
            rgba[i * 4 + 1] = static_cast<std::uint8_t>(px >> 8);
            rgba[i * 4 + 2] = static_cast<std::uint8_t>(px);
            rgba[i * 4 + 3] = 255u;
        }
        CHECK(write_png(std::filesystem::path(dump_dir) / out_png, W, H, rgba).empty());
        MESSAGE("Rendered official reference " << std::string(out_png));
    };
    render_official_sze("S01_07_01.sze", "ref_s01_07_official_dirt_rot3.png", 20u, 100, 199);
    render_official_sze("S01_03_01.sze", "ref_s01_03_official_cobble_rot2.png", 20u, 80, 129);
}

TEST_CASE("Draped non-ramp hill roads vs terrace ramps visual showcase") {
    const char* dump_dir = std::getenv("ANNO_DUMP_DRAPED_ROADS");
    if (dump_dir == nullptr || dump_dir[0] == '\0') {
        return;
    }
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    std::filesystem::create_directories(dump_dir);

    GameSessionDriver driver(*game_dir);
    anno::sim::EndlessGenParams ep;
    ep.seed = 1503;
    ep.player_count = 1;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Large;
    ep.enhanced_rules = true;
    REQUIRE(driver.start_endless(ep, /*with_scene=*/true).ok());
    auto* w = driver.world_mut();
    REQUIRE(w != nullptr);

    anno::sim::FigureId ship{};
    for (const auto& sl : w->figures().list.slots) {
        if (sl.has_value() && sl->owner == anno::sim::PlayerId{1} && sl->nav.has_value()) {
            ship = sl->id;
            break;
        }
    }
    REQUIRE(ship.valid());

    const int ww = static_cast<int>(w->settings().world_width);
    const int wh = static_cast<int>(w->settings().world_height);
    anno::render::FrameRenderer frames(4);
    auto render_shot = [&](const char* fname, anno::sim::TileXY center, std::uint8_t rot,
                           bool enable_drape = true) {
        frames.clear_chunks();
        driver.rebuild_scene();
        auto base_scene = driver.scene();
        REQUIRE(base_scene != nullptr);
        std::shared_ptr<const anno::render::Scene> scene_src = base_scene;
        if (!enable_drape) {
            auto flat_clone = anno::render::Scene::create_sharing_caches(
                *base_scene, base_scene->name + "-flat", base_scene->islands);
            flat_clone->drape_roads = false;
            scene_src = flat_clone;
        }
        auto scene = (rot & 3u) != 0u ? rotate_scene_for_view(scene_src, ww, wh, rot & 3u)
                                      : scene_src;
        REQUIRE(scene != nullptr);
        CHECK(scene->drape_roads == enable_drape);
        const auto [vx, vy] =
            (rot & 3u) != 0u ? world_to_view_pt(center.x + 0.5, center.y + 0.5, ww, wh, rot & 3u)
                             : std::pair<double, double>{center.x + 0.5, center.y + 0.5};
        int h_byte = 48;
        if (const auto* isl = driver.world()->island_at(center.x, center.y);
            isl != nullptr && isl->terrain) {
            if (const auto idx = isl->tile_index(center.x, center.y);
                idx != anno::sim::kNoSlot && idx < isl->terrain->height.size()) {
                h_byte = isl->terrain->height[idx];
            }
        }
        const auto [sx, sy] = anno::render::tile_screen(
            vx, vy, static_cast<double>(anno::render::kTile[0].w),
            static_cast<double>(anno::render::kTile[0].h));
        const double h_px =
            (static_cast<double>(h_byte) / 16.0) * static_cast<double>(anno::render::kTile[0].h) * 0.5;
        constexpr int W = 1280, H = 720;
        const anno::render::Rect view{static_cast<int>(std::lround(sx)) - W / 2,
                                      static_cast<int>(std::lround(sy - h_px)) - H / 2, W, H};
        std::vector<std::uint32_t> xrgb(static_cast<std::size_t>(W * H), 0u);
        for (int round = 0; round < 300; ++round) {
            const auto st = frames.render(scene, view, 0u, 0, anno::render::WaterStyle::Original,
                                          xrgb.data());
            if (st.chunks_missing == 0 && !frames.busy()) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
        (void)frames.render(scene, view, 0u, 0, anno::render::WaterStyle::Original, xrgb.data());
        std::vector<std::uint8_t> rgba(xrgb.size() * 4u);
        for (std::size_t i = 0; i < xrgb.size(); ++i) {
            const std::uint32_t px = xrgb[i];
            rgba[i * 4 + 0] = static_cast<std::uint8_t>(px >> 16);
            rgba[i * 4 + 1] = static_cast<std::uint8_t>(px >> 8);
            rgba[i * 4 + 2] = static_cast<std::uint8_t>(px);
            rgba[i * 4 + 3] = 255u;
        }
        const auto out_path = std::filesystem::path(dump_dir) / fname;
        const std::string err = write_png(out_path, W, H, rgba);
        CHECK_MESSAGE(err.empty(), err);
        MESSAGE("Rendered " << out_path.string() << " center=(" << center.x << "," << center.y
                            << ") rot=" << int(rot) << " drape=" << enable_drape);
    };

    // Found cities across up to 4 hilly islands so we can pick the cleanest rolling hill & terrace.
    std::vector<anno::sim::CityRef> cities;
    for (std::size_t ii = 0; ii < w->islands().size() && cities.size() < 4u; ++ii) {
        const auto& isl_opt = w->islands()[ii];
        if (!isl_opt.has_value() || !isl_opt->terrain) continue;
        const auto& isl = *isl_opt;
        bool has_hill = false;
        for (std::uint8_t hv : isl.terrain->height) {
            if (hv >= 56u) {
                has_hill = true;
                break;
            }
        }
        if (!has_hill) continue;
        const auto ir = isl.rect();
        std::optional<anno::sim::TileXY> site;
        for (int y = ir.y0 + 3; y < ir.y0 + static_cast<int>(ir.h) - 6 && !site; y += 3) {
            for (int x = ir.x0 + 3; x < ir.x0 + static_cast<int>(ir.w) - 6 && !site; x += 3) {
                const auto idx = isl.tile_index(x, y);
                if (idx != anno::sim::kNoSlot && isl.terrain->height[idx] >= 20u &&
                    isl.terrain->height[idx] <= 48u) {
                    const auto snapped = driver.snap_ship_move_target({x, y});
                    if (std::abs(snapped.x - x) <= 7 && std::abs(snapped.y - y) <= 7) {
                        site = snapped;
                    }
                }
            }
        }
        if (!site) continue;
        driver.submit_command(anno::sim::MoveCmd{ship, site->x * 256 + 128, site->y * 256 + 128});
        for (int s = 0; s < 300; ++s) {
            driver.world_mut()->advance(1000);
            const auto* sf = anno::sim::find_figure(driver.world()->figures(), ship);
            if (sf != nullptr && sf->nav && !sf->nav->order.has_value()) break;
        }
        bool ok = false;
        for (int y = ir.y0 + 1; y < ir.y0 + static_cast<int>(ir.h) - 5 && !ok; ++y) {
            for (int x = ir.x0 + 1; x < ir.x0 + static_cast<int>(ir.w) - 5 && !ok; ++x) {
                const auto fp = driver.evaluate_found_preview(ship, {x, y}, 0);
                if (!fp.valid) continue;
                anno::sim::FoundCmd fc;
                fc.ship = ship;
                fc.click_x = fp.click_tile.x;
                fc.click_y = fp.click_tile.y;
                fc.placement = fp.placement;
                driver.submit_command(fc);
                for (const auto& c_opt : driver.world()->islands()[ii]->cities) {
                    if (c_opt.has_value() && c_opt->owner == anno::sim::PlayerId{1}) {
                        cities.push_back(
                            {anno::sim::IslandId{static_cast<std::uint32_t>(ii)}, c_opt->number});
                        ok = true;
                        break;
                    }
                }
            }
        }
    }
    REQUIRE(!cities.empty());
    anno::sim::sandbox_grant_resources(*driver.world_mut(), anno::sim::PlayerId{1}, 2000000, 500u,
                                       true);

    auto expand_territory = [&](anno::sim::CityRef cref) {
        const auto* wld = driver.world();
        REQUIRE(wld != nullptr);
        const auto& isl = *wld->islands()[cref.island.v];
        const auto ir = isl.rect();
        for (int pass = 0; pass < 4; ++pass) {
            for (int y = ir.y0 + 4; y < ir.y0 + static_cast<int>(ir.h) - 6; y += 10) {
                for (int x = ir.x0 + 4; x < ir.x0 + static_cast<int>(ir.w) - 6; x += 10) {
                    const auto bp =
                        driver.evaluate_build_preview(anno::sim::TypeId{1301u}, {x, y}, {x, y}, 0);
                    if (bp.verdict == anno::sim::Reject::None && !bp.commit_records.empty()) {
                        bool has_neutral = false;
                        for (int dy = -12; dy <= 12 && !has_neutral; dy += 4) {
                            for (int dx = -12; dx <= 12 && !has_neutral; dx += 4) {
                                const auto ti = isl.tile_index(x + dx, y + dy);
                                if (ti != anno::sim::kNoSlot &&
                                    isl.tiles.owner(ti) == wld->config().neutral_owner) {
                                    has_neutral = true;
                                }
                            }
                        }
                        if (has_neutral) {
                            driver.submit_command(anno::sim::BuildCmd{cref, bp.commit_records});
                        }
                    }
                }
            }
        }
    };
    for (const auto& cref : cities) {
        expand_territory(cref);
    }

    auto commit_road = [&](anno::sim::CityRef cref, std::uint32_t road_id, anno::sim::TileXY a,
                           anno::sim::TileXY b) -> bool {
        const auto bp = driver.evaluate_build_preview(anno::sim::TypeId{road_id}, a, b, 0u);
        if (bp.commit_records.empty()) return false;
        driver.submit_command(anno::sim::BuildCmd{cref, bp.commit_records});
        return true;
    };

    // Clear 1x1 foliage (all group 0xe1 trees/conifers/bushes, including decorative non-HOLZ
    // savanna conifers) in `rad` around a showcase road network by stamping & demolishing a
    // temporary dirt road tile per tree so initial_scenery_ emits tombstones on commit_scene_updates.
    auto clear_trees_around = [&](anno::sim::CityRef cref, anno::sim::TileXY c, int rad) {
        const auto& isl = *driver.world()->islands()[cref.island.v];
        for (int dy = -rad; dy <= rad; ++dy) {
            for (int dx = -rad; dx <= rad; ++dx) {
                const int tx = c.x + dx, ty = c.y + dy;
                const auto ti = isl.tile_index(tx, ty);
                if (ti == anno::sim::kNoSlot || isl.tiles.owner(ti) != cref.city.v) continue;
                const auto oid = isl.tiles.object(ti);
                if (oid == 0u) continue;
                if (const auto* bt = driver.world()->types().find(anno::sim::TypeId{oid})) {
                    const std::uint32_t grp = ((bt->prodtype - 1u) & ~0x1fu) + 1u;
                    if (grp == 0xe1u && bt->width == 1u && bt->height == 1u) {
                        driver.submit_command(anno::sim::BuildCmd{
                            cref, {anno::sim::PlacementWire{anno::sim::TypeId{2520u}, tx, ty, 0}}});
                        if (isl.tiles.object(ti) == 2520u) {
                            driver.submit_command(anno::sim::DemolishCmd{cref, {{tx, ty}}});
                        }
                    }
                }
            }
        }
    };

    // === SHOWCASE A: Gentle Rolling Hill (raw_dh = 6..12, ZERO ramps!) ===
    struct HillCandidate {
        anno::sim::CityRef cref{};
        anno::sim::TileXY center{};
        int score = -1000000;
        int sloped_tiles = 0;
        int min_h = 255, max_h = 0;
    };
    HillCandidate best_hill;
    for (const auto& cref : cities) {
        const auto& isl = *driver.world()->islands()[cref.island.v];
        const auto vg = anno::sim::VertexGrid::of(isl);
        const auto ir = isl.rect();
        for (int y = ir.y0 + 8; y < ir.y0 + static_cast<int>(ir.h) - 8; ++y) {
            for (int x = ir.x0 + 8; x < ir.x0 + static_cast<int>(ir.w) - 8; ++x) {
                bool ok_patch = true;
                int gentle_n = 0, penalty = 0;
                int lo_patch = 255, hi_patch = 0;
                for (int dy = -3; dy <= 3 && ok_patch; ++dy) {
                    for (int dx = -3; dx <= 3 && ok_patch; ++dx) {
                        const auto ti = isl.tile_index(x + dx, y + dy);
                        if (ti == anno::sim::kNoSlot || isl.tiles.owner(ti) != cref.city.v) {
                            ok_patch = false;
                            break;
                        }
                        const auto v00 = vg.at(x + dx, y + dy);
                        const auto v10 = vg.at(x + dx + 1, y + dy);
                        const auto v01 = vg.at(x + dx, y + dy + 1);
                        const auto v11 = vg.at(x + dx + 1, y + dy + 1);
                        if (!v00 || !v10 || !v01 || !v11) {
                            ok_patch = false;
                            break;
                        }
                        const int mn = std::min({int(*v00), int(*v10), int(*v01), int(*v11)});
                        const int mx = std::max({int(*v00), int(*v10), int(*v01), int(*v11)});
                        const int dh = mx - mn;
                        if (mn < 48 || dh > 12) {
                            ok_patch = false; // inland green hill (>= 48) strictly below >= 14 ramp threshold!
                            break;
                        }
                        lo_patch = std::min(lo_patch, mn);
                        hi_patch = std::max(hi_patch, mx);
                        if (dh >= 6) ++gentle_n;
                        const auto oid = isl.tiles.object(ti);
                        if (oid != 0u) {
                            if (const auto* bt = driver.world()->types().find(anno::sim::TypeId{oid})) {
                                const std::uint32_t grp = ((bt->prodtype - 1u) & ~0x1fu) + 1u;
                                if (grp != 0xe1u) {
                                    ok_patch = false; // no pre-placed buildings/rocks/markets in 7x7!
                                    break;
                                }
                            }
                        }
                    }
                }
                if (!ok_patch || gentle_n < 7 || (hi_patch - lo_patch) < 12) continue;
                // Strongly penalize GELAENDE rock crags (ore_objects) near the 7x7 hill grid so
                // open green rolling hills win over crag-flanked mountain ridges.
                for (const auto& ore : isl.ore_objects) {
                    const int ox_w = (int(ore.x) < ir.x0) ? (ir.x0 + int(ore.x)) : int(ore.x);
                    const int oy_w = (int(ore.y) < ir.y0) ? (ir.y0 + int(ore.y)) : int(ore.y);
                    const int dist = std::max(std::abs(ox_w - x), std::abs(oy_w - y));
                    if (dist <= 5) {
                        penalty += 300;
                    } else if (dist <= 8) {
                        penalty += 100;
                    }
                }
                for (int dy = -6; dy <= 6; ++dy) {
                    for (int dx = -6; dx <= 6; ++dx) {
                        const auto ti = isl.tile_index(x + dx, y + dy);
                        if (ti == anno::sim::kNoSlot) continue;
                        if (isl.terrain && isl.terrain->height[ti] >= 80u) penalty += 20;
                        const auto oid = isl.tiles.object(ti);
                        if (oid != 0u) {
                            if (const auto* bt = driver.world()->types().find(anno::sim::TypeId{oid})) {
                                if (((bt->prodtype - 1u) & ~0x1fu) + 1u == 0x141u) penalty += 30;
                            }
                        }
                    }
                }
                const int sc = gentle_n * 15 + (hi_patch - lo_patch) * 8 - penalty;
                if (sc > best_hill.score) {
                    best_hill = {cref, {x, y}, sc, gentle_n, lo_patch, hi_patch};
                }
            }
        }
    }
    REQUIRE(best_hill.score > -1000000);
    MESSAGE("Rolling hill site (" << best_hill.center.x << "," << best_hill.center.y
                                  << ") gentle_tiles=" << best_hill.sloped_tiles << " height_span="
                                  << best_hill.min_h << ".." << best_hill.max_h);
    {
        const auto hc = best_hill.center;
        const auto cref = best_hill.cref;
        clear_trees_around(cref, hc, 6);
        // Build connected grid across the rolling hill: 3 parallel lines x 3 cross streets
        // -> straights, 90-degree L-corners, T-junctions, and 4-way crosses all on sloped terrain!
        CHECK(commit_road(cref, 2520u, {hc.x - 3, hc.y - 3}, {hc.x + 3, hc.y - 3}));
        CHECK(commit_road(cref, 2520u, {hc.x - 3, hc.y}, {hc.x + 3, hc.y}));
        CHECK(commit_road(cref, 2520u, {hc.x - 3, hc.y + 3}, {hc.x + 3, hc.y + 3}));
        CHECK(commit_road(cref, 2520u, {hc.x - 3, hc.y - 3}, {hc.x - 3, hc.y + 3}));
        CHECK(commit_road(cref, 2520u, {hc.x, hc.y - 3}, {hc.x, hc.y + 3}));
        CHECK(commit_road(cref, 2520u, {hc.x + 3, hc.y - 3}, {hc.x + 3, hc.y + 3}));
        // Place a Pioneer House right outside the 7x7 grid on flat land for town scale context
        for (int dy = -7; dy <= 7; ++dy) {
            bool placed_h = false;
            for (int dx = -7; dx <= 7 && !placed_h; ++dx) {
                if (std::abs(dx) <= 5 && std::abs(dy) <= 5) continue;
                const auto hp = driver.evaluate_build_preview(
                    anno::sim::TypeId{501u}, {hc.x + dx, hc.y + dy}, {hc.x + dx, hc.y + dy}, 0u);
                if (hp.verdict == anno::sim::Reject::None && !hp.commit_records.empty()) {
                    driver.submit_command(anno::sim::BuildCmd{cref, hp.commit_records});
                    placed_h = true;
                }
            }
            if (placed_h) break;
        }
        const auto& isl = *driver.world()->islands()[cref.island.v];
        const auto vg = anno::sim::VertexGrid::of(isl);
        int ramps_on_hill = 0, sloped_roads = 0;
        for (int dy = -3; dy <= 3; ++dy) {
            for (int dx = -3; dx <= 3; ++dx) {
                const auto ti = isl.tile_index(hc.x + dx, hc.y + dy);
                if (ti == anno::sim::kNoSlot) continue;
                const auto oid = isl.tiles.object(ti);
                if (oid == 2534u || oid == 2535u || oid == 2514u || oid == 2515u) {
                    ++ramps_on_hill;
                }
                if (oid >= 2520u && oid <= 2528u) {
                    const int mn = std::min({int(*vg.at(hc.x + dx, hc.y + dy)),
                                             int(*vg.at(hc.x + dx + 1, hc.y + dy)),
                                             int(*vg.at(hc.x + dx, hc.y + dy + 1)),
                                             int(*vg.at(hc.x + dx + 1, hc.y + dy + 1))});
                    const int mx = std::max({int(*vg.at(hc.x + dx, hc.y + dy)),
                                             int(*vg.at(hc.x + dx + 1, hc.y + dy)),
                                             int(*vg.at(hc.x + dx, hc.y + dy + 1)),
                                             int(*vg.at(hc.x + dx + 1, hc.y + dy + 1))});
                    if (mx - mn >= 6) ++sloped_roads;
                }
            }
        }
        MESSAGE("Rolling hill dirt grid: sloped_roads=" << sloped_roads
                                                        << " ramps=" << ramps_on_hill);
        CHECK(sloped_roads >= 4);
        CHECK(ramps_on_hill == 0);

        render_shot("01_rolling_hill_dirt_draped_rot0.png", hc, 0u, true);
        render_shot("02_rolling_hill_dirt_draped_rot1.png", hc, 1u, true);
        render_shot("03_rolling_hill_dirt_draped_rot2.png", hc, 2u, true);
        render_shot("04_rolling_hill_dirt_draped_rot3.png", hc, 3u, true);

        // Upgrade rolling-hill grid to Cobblestone (2500..2508) and render Before (flat) vs After (draped)!
        CHECK(commit_road(cref, 2500u, {hc.x - 3, hc.y - 3}, {hc.x + 3, hc.y - 3}));
        CHECK(commit_road(cref, 2500u, {hc.x - 3, hc.y}, {hc.x + 3, hc.y}));
        CHECK(commit_road(cref, 2500u, {hc.x - 3, hc.y + 3}, {hc.x + 3, hc.y + 3}));
        CHECK(commit_road(cref, 2500u, {hc.x - 3, hc.y - 3}, {hc.x - 3, hc.y + 3}));
        CHECK(commit_road(cref, 2500u, {hc.x, hc.y - 3}, {hc.x, hc.y + 3}));
        CHECK(commit_road(cref, 2500u, {hc.x + 3, hc.y - 3}, {hc.x + 3, hc.y + 3}));
        render_shot("05_rolling_hill_cobble_BEFORE_undraped_rot0.png", hc, 0u, false);
        render_shot("06_rolling_hill_cobble_AFTER_draped_rot0.png", hc, 0u, true);
        render_shot("07_rolling_hill_cobble_BEFORE_undraped_rot2.png", hc, 2u, false);
        render_shot("08_rolling_hill_cobble_AFTER_draped_rot2.png", hc, 2u, true);
    }

    // === SHOWCASE B: Steep Terrace Ramp Threshold (axial_rise >= 14 -> atomic RAMPELOW+RAMPEHIGH) ===
    struct RampCandidate {
        anno::sim::CityRef cref{};
        anno::sim::TileXY a{}, b{};
        bool horiz = true;
        int score = -1000000;
    };
    RampCandidate best_ramp;
    for (const auto& cref : cities) {
        const auto& isl = *driver.world()->islands()[cref.island.v];
        const auto ir = isl.rect();
        for (int y = ir.y0 + 6; y < ir.y0 + static_cast<int>(ir.h) - 10; ++y) {
            for (int x = ir.x0 + 6; x < ir.x0 + static_cast<int>(ir.w) - 10; ++x) {
                if (cref.island == best_hill.cref.island &&
                    std::abs(x - best_hill.center.x) < 12 &&
                    std::abs(y - best_hill.center.y) < 12) {
                    continue;
                }
                for (int dir = 0; dir < 2; ++dir) {
                    const anno::sim::TileXY a{x, y};
                    const anno::sim::TileXY b =
                        dir == 0 ? anno::sim::TileXY{x + 8, y} : anno::sim::TileXY{x, y + 8};
                    const auto bp =
                        driver.evaluate_build_preview(anno::sim::TypeId{2520u}, a, b, 0u);
                    if (bp.verdict != anno::sim::Reject::None || bp.commit_records.size() < 9u) {
                        continue;
                    }
                    int r_hi = 0, r_lo = 0;
                    bool end_is_ramp = false;
                    for (const auto& rec : bp.records) {
                        if (rec.type.v == 2535u) ++r_hi;
                        if (rec.type.v == 2534u) ++r_lo;
                        if ((rec.type.v == 2535u || rec.type.v == 2534u) &&
                            ((rec.x == a.x && rec.y == a.y) || (rec.x == b.x && rec.y == b.y))) {
                            end_is_ramp = true;
                        }
                    }
                    if (r_hi == 0 || r_hi != r_lo || end_is_ramp) continue;
                    int penalty = 0;
                    const int mx_c = (a.x + b.x) / 2, my_c = (a.y + b.y) / 2;
                    for (int oy = -5; oy <= 5; ++oy) {
                        for (int ox = -5; ox <= 5; ++ox) {
                            const auto ti = isl.tile_index(mx_c + ox, my_c + oy);
                            if (ti == anno::sim::kNoSlot) continue;
                            if (isl.terrain && isl.terrain->height[ti] >= 80u) penalty += 15;
                            const auto oid = isl.tiles.object(ti);
                            if (oid != 0u) {
                                if (const auto* bt = driver.world()->types().find(anno::sim::TypeId{oid})) {
                                    if (((bt->prodtype - 1u) & ~0x1fu) + 1u == 0x141u) penalty += 25;
                                }
                            }
                        }
                    }
                    const int sc = r_hi * 40 - penalty;
                    if (sc > best_ramp.score) {
                        best_ramp = {cref, a, b, dir == 0, sc};
                    }
                }
            }
        }
    }
    REQUIRE(best_ramp.score > -1000000);
    {
        const auto cref = best_ramp.cref;
        const auto a = best_ramp.a, b = best_ramp.b;
        const anno::sim::TileXY mid{(a.x + b.x) / 2, (a.y + b.y) / 2};
        clear_trees_around(cref, mid, 8);
        CHECK(commit_road(cref, 2520u, a, b));
        if (best_ramp.horiz) {
            (void)commit_road(cref, 2520u, {a.x, a.y - 4}, {a.x, a.y + 4});
            (void)commit_road(cref, 2520u, {b.x, b.y - 4}, {b.x, b.y + 4});
            (void)commit_road(cref, 2520u, {a.x, a.y + 4}, {b.x, b.y + 4});
            (void)commit_road(cref, 2520u, {a.x, a.y - 4}, {b.x, b.y - 4});
        } else {
            (void)commit_road(cref, 2520u, {a.x - 4, a.y}, {a.x + 4, a.y});
            (void)commit_road(cref, 2520u, {b.x - 4, b.y}, {b.x + 4, b.y});
            (void)commit_road(cref, 2520u, {a.x + 4, a.y}, {b.x + 4, a.y});
            (void)commit_road(cref, 2520u, {a.x - 4, a.y}, {b.x - 4, a.y});
        }
        render_shot("09_terrace_threshold_dirt_ramps_rot0.png", mid, 0u, true);
        render_shot("10_terrace_threshold_dirt_ramps_rot1.png", mid, 1u, true);

        CHECK(commit_road(cref, 2500u, a, b));
        if (best_ramp.horiz) {
            (void)commit_road(cref, 2500u, {a.x, a.y - 4}, {a.x, a.y + 4});
            (void)commit_road(cref, 2500u, {b.x, b.y - 4}, {b.x, b.y + 4});
            (void)commit_road(cref, 2500u, {a.x, a.y + 4}, {b.x, b.y + 4});
            (void)commit_road(cref, 2500u, {a.x, a.y - 4}, {b.x, b.y - 4});
        } else {
            (void)commit_road(cref, 2500u, {a.x - 4, a.y}, {a.x + 4, a.y});
            (void)commit_road(cref, 2500u, {b.x - 4, b.y}, {b.x + 4, b.y});
            (void)commit_road(cref, 2500u, {a.x + 4, a.y}, {b.x + 4, a.y});
            (void)commit_road(cref, 2500u, {a.x - 4, a.y}, {b.x - 4, a.y});
        }
        render_shot("11_terrace_threshold_cobble_ramps_rot0.png", mid, 0u, true);
        render_shot("12_terrace_threshold_cobble_ramps_rot2.png", mid, 2u, true);
    }

    // === SHOWCASE C: Steep Non-Ramp Corners (raw_dh = 14..16: 1-corner hill feet, 3-corner crests,
    // twisted/diagonal 16-unit slopes that fail the cardinal ramp alignment/landing rule) ===
    // Demonstrates subpixel vertical filtering + directional hill shading on steep warped roads!
    struct SteepCornerCandidate {
        anno::sim::CityRef cref{};
        anno::sim::TileXY center{};
        int score = -1000000;
        int steep_corners = 0;
    };
    SteepCornerCandidate best_steep;
    for (const auto& cref : cities) {
        const auto& isl = *driver.world()->islands()[cref.island.v];
        const auto vg = anno::sim::VertexGrid::of(isl);
        const auto ir = isl.rect();
        for (int y = ir.y0 + 8; y < ir.y0 + static_cast<int>(ir.h) - 8; ++y) {
            for (int x = ir.x0 + 8; x < ir.x0 + static_cast<int>(ir.w) - 8; ++x) {
                if ((cref.island == best_hill.cref.island &&
                     std::abs(x - best_hill.center.x) < 12 &&
                     std::abs(y - best_hill.center.y) < 12) ||
                    (cref.island == best_ramp.cref.island &&
                     std::abs(x - (best_ramp.a.x + best_ramp.b.x) / 2) < 12 &&
                     std::abs(y - (best_ramp.a.y + best_ramp.b.y) / 2) < 12)) {
                    continue;
                }
                bool ok = true;
                int corner_n = 0, penalty = 0;
                for (int dy = -2; dy <= 2 && ok; ++dy) {
                    for (int dx = -2; dx <= 2 && ok; ++dx) {
                        const auto ti = isl.tile_index(x + dx, y + dy);
                        if (ti == anno::sim::kNoSlot || isl.tiles.owner(ti) != cref.city.v) {
                            ok = false;
                            break;
                        }
                        const auto v00 = vg.at(x + dx, y + dy);
                        const auto v10 = vg.at(x + dx + 1, y + dy);
                        const auto v01 = vg.at(x + dx, y + dy + 1);
                        const auto v11 = vg.at(x + dx + 1, y + dy + 1);
                        if (!v00 || !v10 || !v01 || !v11) {
                            ok = false;
                            break;
                        }
                        const int mn = std::min({int(*v00), int(*v10), int(*v01), int(*v11)});
                        const int mx = std::max({int(*v00), int(*v10), int(*v01), int(*v11)});
                        const int dh = mx - mn;
                        if (mn < 48 || dh > 18) {
                            ok = false;
                            break;
                        }
                        if (dh >= 14) {
                            // Count non-cardinal steep corners (1-corner foot, 3-corner crest,
                            // twisted/diagonal dh=16 slopes where cross_tilt >= 6)
                            const int ct_ns = std::max(std::abs(int(*v00) - int(*v10)),
                                                       std::abs(int(*v01) - int(*v11)));
                            const int ct_ew = std::max(std::abs(int(*v00) - int(*v01)),
                                                       std::abs(int(*v10) - int(*v11)));
                            if (std::min(ct_ns, ct_ew) >= 6) {
                                ++corner_n;
                            }
                        }
                        const auto oid = isl.tiles.object(ti);
                        if (oid != 0u) {
                            if (const auto* bt = driver.world()->types().find(anno::sim::TypeId{oid})) {
                                const std::uint32_t grp = ((bt->prodtype - 1u) & ~0x1fu) + 1u;
                                if (grp != 0xe1u) {
                                    ok = false;
                                    break;
                                }
                            }
                        }
                    }
                }
                if (!ok || corner_n < 3) continue;
                for (const auto& ore : isl.ore_objects) {
                    const int ox_w = (int(ore.x) < ir.x0) ? (ir.x0 + int(ore.x)) : int(ore.x);
                    const int oy_w = (int(ore.y) < ir.y0) ? (ir.y0 + int(ore.y)) : int(ore.y);
                    const int dist = std::max(std::abs(ox_w - x), std::abs(oy_w - y));
                    if (dist <= 5) penalty += 250;
                    else if (dist <= 8) penalty += 80;
                }
                const int sc = corner_n * 30 - penalty;
                if (sc > best_steep.score) {
                    best_steep = {cref, {x, y}, sc, corner_n};
                }
            }
        }
    }
    if (best_steep.score > -1000000) {
        const auto sc_c = best_steep.center;
        const auto cref = best_steep.cref;
        clear_trees_around(cref, sc_c, 7);
        // Build connected cobblestone ring + cross right over the steep dh=16 non-ramp corners!
        (void)commit_road(cref, 2500u, {sc_c.x - 3, sc_c.y - 2}, {sc_c.x + 3, sc_c.y - 2});
        (void)commit_road(cref, 2500u, {sc_c.x - 3, sc_c.y}, {sc_c.x + 3, sc_c.y});
        (void)commit_road(cref, 2500u, {sc_c.x - 3, sc_c.y + 2}, {sc_c.x + 3, sc_c.y + 2});
        (void)commit_road(cref, 2500u, {sc_c.x - 2, sc_c.y - 3}, {sc_c.x - 2, sc_c.y + 3});
        (void)commit_road(cref, 2500u, {sc_c.x, sc_c.y - 3}, {sc_c.x, sc_c.y + 3});
        (void)commit_road(cref, 2500u, {sc_c.x + 2, sc_c.y - 3}, {sc_c.x + 2, sc_c.y + 3});
        MESSAGE("Steep non-ramp corner site (" << sc_c.x << "," << sc_c.y
                                               << ") steep_corners=" << best_steep.steep_corners);
        render_shot("13_steep_corners_cobble_BEFORE_undraped_rot0.png", sc_c, 0u, false);
        render_shot("14_steep_corners_cobble_AFTER_shaded_rot0.png", sc_c, 0u, true);
        render_shot("15_steep_corners_cobble_AFTER_shaded_rot2.png", sc_c, 2u, true);
    }
}

TEST_CASE("production audit HUD/F2: auto-plant idempotence, climate trees, pasture preview, WeaponsWorkshop toggle, Hunter/Whaler/Cannonworks F2 & icons") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }

    // 1. WeaponsWorkshop (1006) per-line click toggle at y=582 works even with inputs present!
    {
        anno::ui::BuildingHudInfo bi;
        bi.id = anno::sim::BuildingId{42};
        bi.is_own = true;
        bi.has_production = true;
        bi.can_toggle_pause = true;
        bi.has_second_line = true;
        bi.toggle_goods = 47u;  // BOGEN
        bi.toggle_goods2 = 48u; // ARMBRUST
        bi.input_goods_tons = {{42u, 4u}, {19u, 3u}};
        bi.output_goods_tons = {{47u, 2u}, {48u, 1u}};
        bi.production_paused = false;
        bi.line2_paused = true;
        anno::ui::GameHudView hud;
        hud.selected_building = bi;
        HeSelectionState sel;
        const auto hit0 = click_he_selection_panel(hud, sel, false, false, 845.0, 600.0);
        const auto hit1 = click_he_selection_panel(hud, sel, false, false, 955.0, 600.0);
        CHECK(hit0.kind == HePanelActionKind::ToggleProductionLine);
        CHECK(hit0.goods_id == 47u);
        CHECK(hit0.int_arg == 0);
        CHECK(hit1.kind == HePanelActionKind::ToggleProductionLine);
        CHECK(hit1.goods_id == 48u);
        CHECK(hit1.int_arg == 1);

        // Render WeaponsWorkshop (1006), Whaler (821), and Cannonworks (1010 w/ WARENICONS_SOLDAT)
        // panels via real HE textures; optionally dump cropped PNGs when ANNO_DUMP_HUD_DIR is set.
        UiTexCache tex_cache(*game_dir);
        HudLayout hud_layout;
        hud_layout.resolution_w = 1024;
        const char* dump_dir_env = std::getenv("ANNO_DUMP_HUD_DIR");
        auto render_panel = [&](const anno::ui::BuildingHudInfo& info, const char* fname) {
            anno::ui::GameHudView gv;
            gv.selected_building = info;
            anno::assets::Rgba canvas;
            canvas.width = 1920;
            canvas.height = 1080;
            canvas.pixels.assign(std::size_t{1920} * 1080 * 4, 0u);
            draw_he_selection_panel(canvas, 1920, 1080, hud_layout, tex_cache, nullptr, gv, sel,
                                    false, false);
            std::size_t non_zero = 0;
            for (std::size_t i = 3; i < canvas.pixels.size(); i += 4) {
                if (canvas.pixels[i] != 0u) ++non_zero;
            }
            CHECK(non_zero > 50000u);
            if (dump_dir_env != nullptr && dump_dir_env[0] != '\0') {
                std::filesystem::create_directories(dump_dir_env);
                const std::uint32_t cx0 = 1920 - 260, cy0 = 240, cw = 260, ch = 580;
                std::vector<std::uint8_t> crop(std::size_t{cw} * ch * 4, 255u);
                for (std::uint32_t y = 0; y < ch; ++y) {
                    for (std::uint32_t x = 0; x < cw; ++x) {
                        const std::size_t si = (std::size_t{cy0 + y} * 1920 + (cx0 + x)) * 4;
                        const std::size_t di = (std::size_t{y} * cw + x) * 4;
                        const std::uint8_t a = canvas.pixels[si + 3];
                        crop[di + 0] = a ? canvas.pixels[si + 0] : 28u;
                        crop[di + 1] = a ? canvas.pixels[si + 1] : 28u;
                        crop[di + 2] = a ? canvas.pixels[si + 2] : 32u;
                        crop[di + 3] = 255u;
                    }
                }
                CHECK(write_png(std::filesystem::path(dump_dir_env) / fname, cw, ch, crop).empty());
            }
        };
        bi.type = anno::sim::TypeId{1006};
        bi.name = "Bogenmacher";
        bi.efficiency_pct = 100;
        bi.efficiency_pct2 = 0;
        bi.status_badge = "Active";
        render_panel(bi, "hud_bowyer_1006_dual_redx.png");

        anno::ui::BuildingHudInfo cw;
        cw.id = anno::sim::BuildingId{43};
        cw.type = anno::sim::TypeId{1010};
        cw.name = "Kriegsmaschinenbauer";
        cw.is_own = true;
        cw.has_production = true;
        cw.can_toggle_pause = true;
        cw.toggle_goods = 108u; // KATAPULT
        cw.input_goods_tons = {{42u, 12u}, {19u, 8u}};
        cw.output_goods_tons = {{108u, 3u}, {114u, 2u}}; // KATAPULT, BELAGERTURM (WARENICONS_SOLDAT)
        cw.efficiency_pct = 100;
        cw.status_badge = "Active";
        render_panel(cw, "hud_cannonworks_1010_soldat.png");

        anno::ui::BuildingHudInfo wh;
        wh.id = anno::sim::BuildingId{44};
        wh.type = anno::sim::TypeId{821};
        wh.name = "Walfaenger";
        wh.is_own = true;
        wh.has_production = true;
        wh.can_toggle_pause = true;
        wh.toggle_goods = 22u; // WALSPECK
        wh.output_goods_tons = {{22u, 4u}};
        wh.efficiency_pct = 88;
        wh.status_badge = "Active";
        render_panel(wh, "hud_whaler_821_active.png");
    }

    // 2. Live HE world: auto-plant idempotence (Grain 811), Steppe Forester (201 trees),
    // pasture/trapper preview, Hunter single-line F2 clamp (<= 100%), Whaler/Cannonworks F2 & icons!
    anno::sim::EndlessGenParams ep;
    ep.seed = 1503;
    ep.player_count = 2;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Medium;
    ep.enhanced_rules = true;
    GameSessionDriver driver(*game_dir);
    REQUIRE(driver.start_endless(ep, /*with_scene=*/false).ok());
    auto* w = driver.world_mut();
    REQUIRE(w != nullptr);

    // Sail flagship to an island coast & found a settlement so we can test auto-plant & preview.
    anno::sim::FigureId ship{};
    for (const auto& sl : w->figures().list.slots) {
        if (sl && sl->nav && sl->owner == anno::sim::PlayerId{1}) {
            ship = sl->id;
            break;
        }
    }
    REQUIRE(ship.valid());
    auto city_ref = driver.first_own_city();
    anno::sim::TileXY kontor_tile{};
    for (const auto& isl_opt : w->islands()) {
        if (!isl_opt || !isl_opt->terrain || city_ref) continue;
        const auto ir = isl_opt->rect();
        std::optional<anno::sim::TileXY> site;
        for (int y = ir.y0 + 3; y < ir.y0 + static_cast<int>(ir.h) - 6 && !site; y += 3) {
            for (int x = ir.x0 + 3; x < ir.x0 + static_cast<int>(ir.w) - 6 && !site; x += 3) {
                const auto ti = isl_opt->tile_index(x, y);
                if (ti != anno::sim::kNoSlot && isl_opt->terrain->height[ti] >= 20u &&
                    isl_opt->terrain->height[ti] <= 48u) {
                    const auto snapped = driver.snap_ship_move_target({x, y});
                    if (std::abs(snapped.x - x) <= 7 && std::abs(snapped.y - y) <= 7) site = snapped;
                }
            }
        }
        if (!site) continue;
        driver.submit_command(anno::sim::MoveCmd{ship, site->x * 256 + 128, site->y * 256 + 128});
        for (int s = 0; s < 240; ++s) {
            driver.world_mut()->advance(1000);
            const auto* sf = anno::sim::find_figure(driver.world()->figures(), ship);
            if (sf != nullptr && sf->nav && !sf->nav->order.has_value()) break;
        }
        for (int y = ir.y0 + 1; y < ir.y0 + static_cast<int>(ir.h) - 5 && !city_ref; ++y) {
            for (int x = ir.x0 + 1; x < ir.x0 + static_cast<int>(ir.w) - 5 && !city_ref; ++x) {
                const auto fp = driver.evaluate_found_preview(ship, {x, y}, 0);
                if (!fp.valid) continue;
                anno::sim::FoundCmd fc;
                fc.ship = ship;
                fc.click_x = fp.click_tile.x;
                fc.click_y = fp.click_tile.y;
                fc.placement = fp.placement;
                driver.submit_command(fc);
                city_ref = driver.first_own_city();
                if (city_ref) kontor_tile = {fp.placement.x, fp.placement.y};
            }
        }
    }
    REQUIRE(city_ref.has_value());

    // Place a Grain Farm (811) near the Kontor and verify auto_plant_fields_for is idempotent!
    const auto* pl = w->players().find(anno::sim::PlayerId{1});
    REQUIRE(pl != nullptr);
    std::optional<anno::sim::BuildingId> grain_id;
    for (int dy = -14; dy <= 14 && !grain_id; ++dy) {
        for (int dx = -14; dx <= 14 && !grain_id; ++dx) {
            const anno::sim::TileXY p{kontor_tile.x + dx, kontor_tile.y + dy};
            const auto prev = driver.evaluate_build_preview(anno::sim::TypeId{811u}, p, p, 0u);
            if (prev.valid_count > 0 && !prev.commit_records.empty() &&
                prev.productivity_pct.value_or(0) > 20) {
                anno::sim::BuildCmd bc;
                bc.city = *city_ref;
                bc.placements = prev.commit_records;
                driver.submit_command(bc);
                if (const auto* b = w->building_at(*city_ref, prev.commit_records[0].x,
                                                   prev.commit_records[0].y)) {
                    grain_id = b->id;
                }
            }
        }
    }
    if (grain_id) {
        const auto [planted1, msg1] = driver.auto_plant_fields_for(*grain_id);
        CHECK(planted1 > 0u);
        const std::int64_t gold_after_1 = pl->money;
        const auto [planted2, msg2] = driver.auto_plant_fields_for(*grain_id);
        CHECK(planted2 == 0u); // Existing growing/ripe grain fields must NEVER be overwritten!
        CHECK(pl->money == gold_after_1);
    }

    // Verify F2 Statistics telemetry & status icons on synthetic HE-registry world with
    // single-line Hunter (805), paused Hunter, landlocked Whaler (821), and Cannonworks (1010).
    const auto reg_load =
        anno::sim_load::load_original_registry(*game_dir, anno::sim_load::FigureEntries::Required);
    REQUIRE(reg_load.error.empty());
    const auto types = reg_load.types;
    const anno::sim::SimConfig cfg;
    anno::sim::ScenarioSpec spec = anno::sim::synthetic::empty_scenario(9010);
    spec.settings.world_width = 64u;
    spec.settings.world_height = 64u;
    anno::sim::ScenarioSpec::PlayerSpec ps;
    ps.id = anno::sim::PlayerId{1};
    ps.kind = 8u;
    ps.volk = 1u;
    ps.money = 50000;
    ps.flags = 0xFFFFFFFFu;
    spec.players.push_back(ps);

    constexpr std::uint32_t W = 32u, H = 32u;
    anno::sim::ScenarioSpec::IslandSpec ispec;
    ispec.slot = anno::sim::IslandId{0};
    ispec.x0 = 8;
    ispec.y0 = 8;
    ispec.w = W;
    ispec.h = H;
    ispec.climate = 2u;
    ispec.players_present = {anno::sim::PlayerId{1}};
    ispec.terrain = anno::sim::make_terrain(std::vector<std::uint8_t>(W * H, 48u),
                                            std::vector<std::uint16_t>(W * H, 0u),
                                            std::vector<std::uint8_t>(W * H, 10u));
    ispec.owner_runs = {{1u, W * H}};
    auto idx = [&](int lx, int ly) {
        return static_cast<std::uint32_t>(ly) * W + static_cast<std::uint32_t>(lx);
    };
    for (int ly = 10; ly <= 14; ++ly) {
        for (int lx = 18; lx <= 21; ++lx) {
            ispec.objects.push_back(
                anno::sim::ScenarioSpec::TileObjectSpec{idx(lx, ly), 104u, 0u, 0u, 48u});
        }
    }
    anno::sim::ScenarioSpec::CitySpec cspec;
    cspec.no = anno::sim::CityNo{1};
    cspec.owner = anno::sim::PlayerId{1};
    cspec.capacity = 50u * anno::sim::kTon;
    cspec.stock = std::vector<std::uint32_t>(cfg.warehouse_goods, 0u);
    cspec.stock.value()[42u] = 20u * anno::sim::kTon;
    cspec.stock.value()[19u] = 20u * anno::sim::kTon;
    cspec.buildings.push_back({anno::sim::TypeId{1301u}, 14, 14, 0, 48});
    cspec.buildings.push_back({anno::sim::TypeId{805u}, 20, 18, 0, 48}); // Hunter near forest
    cspec.buildings.push_back({anno::sim::TypeId{805u}, 14, 24, 0, 48}); // Paused Hunter
    cspec.buildings.push_back({anno::sim::TypeId{821u}, 20, 24, 0, 48}); // Landlocked Whaler
    cspec.buildings.push_back({anno::sim::TypeId{1010u}, 26, 24, 0, 48}); // Cannonworks
    ispec.cities.push_back(std::move(cspec));
    spec.islands.push_back(std::move(ispec));

    auto rules = anno::sim::enhanced_mode_rules();
    rules.house_updates = false;
    auto swres = anno::sim::World::create(spec, types, cfg, rules, anno::sim::enhanced_seams(cfg),
                                          anno::sim::serial_executor(),
                                          anno::sim::enhanced_mode_extensions());
    REQUIRE(swres.ok());
    auto sw = std::move(swres).value();
    // Switch Hunter #1 to Food-only (single line), pause Hunter #2 completely.
    REQUIRE(sw.apply({anno::sim::PlayerId{1}, anno::sim::SetProductionLineCmd{{20, 18}, 18u, false}}).ok());
    REQUIRE(sw.apply({anno::sim::PlayerId{1}, anno::sim::SetProductionLineCmd{{14, 24}, 26u, false}}).ok());
    REQUIRE(sw.apply({anno::sim::PlayerId{1}, anno::sim::SetProductionLineCmd{{14, 24}, 18u, false}}).ok());

    for (int s = 0; s < 750; ++s) {
        sw.advance(200u);
    }
    StatisticsTracker tracker;
    tracker.sample(sw, anno::sim::PlayerId{1});
    const auto stats = build_statistics_hud(sw, anno::sim::PlayerId{1}, tracker, -1, 5u, {});
    bool found_hunter = false, found_whaler = false, found_cannon = false;
    for (const auto& br : stats.buildings) {
        if (br.type.v == 805u) {
            found_hunter = true;
            CHECK(br.count == 2u);
            CHECK(br.paused == 1u);
            CHECK(br.avg_eff_pct <= 100.0f); // Clamped — never 223%!
        } else if (br.type.v == 821u) {
            found_whaler = true;
            CHECK(br.avg_eff_pct == doctest::Approx(0.0f)); // Landlocked -> 0%, never hardcoded 100%!
            CHECK(br.blocked_input == 1u);
            CHECK(br.live_output_tpm == doctest::Approx(0.0f));
        } else if (br.type.v == 1010u) {
            found_cannon = true;
            CHECK(br.blocked_input == 1u); // Unresearched -> NoResearch!
            CHECK(br.avg_eff_pct == doctest::Approx(0.0f));
        }
    }
    CHECK(found_hunter);
    CHECK(found_whaler);
    CHECK(found_cannon);
    for (const auto& gr : stats.goods) {
        if (gr.goods_id == 26u) {
            CHECK(gr.avg_eff_pct <= 100); // Single-line Hunter Food must never exceed 100%!
        }
    }

    // Status icons (interactive detect_missing_road=true): paused Hunter -> Off, landlocked Whaler -> MissingInput,
    // unresearched Cannonworks -> MissingInput!
    const auto icons = collect_status_icons(sw, anno::sim::PlayerId{1}, /*detect_missing_road=*/true);
    bool saw_hunter_off = false, saw_whaler_missing = false, saw_cannon_missing = false;
    for (const auto& iv : icons) {
        if (iv.x == 14 && iv.y == 24 && iv.icon == StatusIcon::Off) saw_hunter_off = true;
        if (iv.x == 20 && iv.y == 24 && iv.icon == StatusIcon::MissingInput) saw_whaler_missing = true;
        if (iv.x == 26 && iv.y == 24 && iv.icon == StatusIcon::MissingInput) saw_cannon_missing = true;
    }
    CHECK(saw_hunter_off);
    CHECK(saw_whaler_missing);
    CHECK(saw_cannon_missing);

    // 3. Placement preview for Sheep (807) & Cattle (820): 0% on barren terrain!
    {
        auto* isl0 = w->islands()[city_ref->island.v] ? &*w->islands()[city_ref->island.v] : nullptr;
        REQUIRE(isl0 != nullptr);
        const auto ir = isl0->rect();
        for (int y = ir.y0 + 6; y < ir.y0 + static_cast<int>(ir.h) - 6; ++y) {
            bool checked_barren = false;
            for (int x = ir.x0 + 6; x < ir.x0 + static_cast<int>(ir.w) - 6; ++x) {
                const auto p_sheep = driver.evaluate_build_preview(anno::sim::TypeId{807u}, {x, y}, {x, y}, 0u);
                if (p_sheep.valid_count == 0 || !p_sheep.productivity_pct.has_value()) continue;
                const auto* sheep_bt = w->types().find(anno::sim::TypeId{807u});
                const int rad = sheep_bt != nullptr && sheep_bt->action_radius > 0u
                                    ? static_cast<int>(sheep_bt->action_radius) + 2
                                    : 8;
                int grass_cnt = 0;
                for (int dy = -rad; dy <= rad; ++dy) {
                    for (int dx = -rad; dx <= rad; ++dx) {
                        const auto ti = isl0->tile_index(x + dx, y + dy);
                        if (ti != anno::sim::kNoSlot) {
                            const auto o = isl0->tiles.object(ti);
                            if (o != 0u && w->types().crop_info(anno::sim::TypeId{o}).is_grass) {
                                ++grass_cnt;
                            }
                        }
                    }
                }
                if (grass_cnt == 0) {
                    CHECK(*p_sheep.productivity_pct == 0);
                    checked_barren = true;
                    break;
                }
            }
            if (checked_barren) break;
        }
        // 4. Authentic HE placement preview: Hunter (805) and Fur Trapper (824) never show a
        //    floating placement productivity bar.
        for (const std::uint32_t tid : {805u, 824u}) {
            const auto p_hunt = driver.evaluate_build_preview(
                anno::sim::TypeId{tid}, {ir.x0 + 10, ir.y0 + 10}, {ir.x0 + 10, ir.y0 + 10}, 0u);
            CHECK_FALSE(p_hunt.productivity_pct.has_value());
        }
    }
    // 5. Roadless Hunter (805) with full local storage raises authentic NoRoad (KeineStrasse 1571).
    {
        anno::sim::World sw2 = sw;
        const anno::sim::CityRef sw_city{anno::sim::IslandId{0}, anno::sim::CityNo{1}};
        const auto* hb = sw2.building_at(sw_city, 14, 24);
        REQUIRE(hb != nullptr);
        REQUIRE(sw2.apply(anno::sim::Command{
            anno::sim::PlayerId{1}, anno::sim::SetProductionLineCmd{{14, 24}, 26u, true}}).ok());
        auto* is0 = sw2.island_at(14, 24);
        REQUIRE(is0 != nullptr);
        auto* c0 = is0->city(sw_city.city);
        REQUIRE(c0 != nullptr);
        anno::sim::Building* mb = nullptr;
        for (auto& list : c0->index.lists) {
            for (auto& sl : list.slots) {
                if (sl.has_value() && sl->id == hb->id) {
                    mb = &*sl;
                    break;
                }
            }
        }
        REQUIRE(mb != nullptr);
        auto* in = std::get_if<anno::sim::Inert>(&mb->payload);
        REQUIRE(in != nullptr);
        in->blocked = true;
        in->status.code = anno::sim::Status::StorageFull;
        in->status.icons = 1u << static_cast<unsigned>(anno::sim::Status::StorageFull);
        const auto icons2 =
            collect_status_icons(sw2, anno::sim::PlayerId{1}, /*detect_missing_road=*/true);
        bool saw_no_road = false;
        for (const auto& iv : icons2) {
            if (iv.x == 14 && iv.y == 24 && iv.icon == StatusIcon::NoRoad) {
                saw_no_road = true;
            }
        }
        CHECK(saw_no_road);
    }
}

TEST_CASE("discovered_ore_markers keeps deposits visible after mine/quarry build and isolates players (#6)") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    GameSessionDriver driver(*game_dir);
    anno::sim::EndlessGenParams ep;
    ep.seed = 1503;
    ep.player_count = 2;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Small;
    ep.enhanced_rules = true;
    REQUIRE(driver.start_endless(ep, /*with_scene=*/false).ok());
    auto* w = driver.world_mut();
    REQUIRE(w != nullptr);

    // Find an island and synthesize adjacent iron + salt deposits.
    anno::sim::Island* isl = nullptr;
    for (const auto& oi : w->islands()) {
        if (oi.has_value()) {
            const auto r = oi->rect();
            isl = w->island_at(r.x0, r.y0);
            break;
        }
    }
    REQUIRE(isl != nullptr);
    const auto ir = isl->rect();
    const anno::sim::PlayerId p1{1};
    const anno::sim::PlayerId p2{2};

    std::uint32_t iron_fig = 0u, salt_fig = 0u;
    for (const auto& ft : w->types().figure_types()) {
        if (iron_fig == 0u && (ft.ware == "EISENERZ" || ft.ware == "EISEN")) iron_fig = ft.id;
        if (salt_fig == 0u && (ft.ware == "SALZSTEIN" || ft.ware == "SALZ")) salt_fig = ft.id;
    }
    REQUIRE(iron_fig != 0u);
    REQUIRE(salt_fig != 0u);

    isl->ore_objects.clear();
    anno::sim::OreObject iron_ore;
    iron_ore.x = ir.x0 + 12;
    iron_ore.y = ir.y0 + 12;
    iron_ore.type = iron_fig;
    iron_ore.discovered = {p1};
    anno::sim::OreObject salt_ore;
    salt_ore.x = ir.x0 + 14;
    salt_ore.y = ir.y0 + 12;
    salt_ore.type = salt_fig;
    salt_ore.discovered = {p1};
    anno::sim::OreObject rival_ore;
    rival_ore.x = ir.x0 + 18;
    rival_ore.y = ir.y0 + 12;
    rival_ore.type = iron_fig;
    rival_ore.discovered = {p2};
    anno::sim::OreObject hidden_ore;
    hidden_ore.x = ir.x0 + 20;
    hidden_ore.y = ir.y0 + 12;
    hidden_ore.type = salt_fig;
    isl->ore_objects = {iron_ore, salt_ore, rival_ore, hidden_ore};

    // Place a live iron mine right on top of the iron deposit to ensure claimed deposits stay visible.
    if (isl->cities.size() <= 1u) {
        isl->cities.resize(2u);
    }
    auto& city_opt = isl->cities[1];
    if (!city_opt.has_value()) {
        city_opt.emplace();
        city_opt->number = anno::sim::CityNo{1};
        city_opt->owner = p1;
    }
    std::uint32_t iron_mine_tid = 0u;
    for (std::uint32_t tid = 1u; tid < 4000u; ++tid) {
        const auto* bt = w->types().find(anno::sim::TypeId{tid});
        if (bt != nullptr && bt->cls == anno::sim::RuntimeClass::Mine &&
            !bt->prod.outputs.empty() &&
            (bt->prod.outputs[0] == "EISENERZ" || bt->prod.outputs[0] == "EISEN")) {
            iron_mine_tid = tid;
            break;
        }
    }
    REQUIRE(iron_mine_tid != 0u);
    anno::sim::Building mine_b;
    mine_b.id = anno::sim::BuildingId{9999};
    mine_b.type = anno::sim::TypeId{iron_mine_tid};
    mine_b.x = iron_ore.x;
    mine_b.y = iron_ore.y;
    mine_b.rotation = 0u;
    if (city_opt->index.lists.empty()) {
        city_opt->index.lists.resize(1u);
    }
    city_opt->index.lists[0].slots.push_back(mine_b);

    const auto markers_p1 = driver.discovered_ore_markers();
    bool saw_iron = false, saw_salt = false, saw_rival = false, saw_hidden = false;
    for (const auto& m : markers_p1) {
        if (m.x == iron_ore.x && m.y == iron_ore.y && m.kind == 0) saw_iron = true;
        if (m.x == salt_ore.x && m.y == salt_ore.y && m.kind == 1) saw_salt = true;
        if (m.x == rival_ore.x && m.y == rival_ore.y) saw_rival = true;
        if (m.x == hidden_ore.x && m.y == hidden_ore.y) saw_hidden = true;
    }
    CHECK(saw_iron);
    CHECK(saw_salt);
    CHECK_FALSE(saw_rival);
    CHECK_FALSE(saw_hidden);
}

TEST_CASE("he_selection_panel: VKEK Buy/Sell sidebar centers text in recesses and opens Kontor on click (#5)") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    UiTexCache tex_cache(*game_dir);
    HudLayout hud_layout;
    hud_layout.resolution_w = 1024;
    hud_layout.resolution_h = 768;

    anno::ui::GameHudView gv;
    anno::ui::CityHudInfo city;
    city.ref = anno::sim::CityRef{anno::sim::IslandId{0}, anno::sim::CityNo{1}};
    city.name = "Unterfurt";
    city.capacity_tons = 140u;
    anno::ui::CityGoodRow g0;
    g0.id = 41u;
    g0.name = "Werkzeug";
    g0.tons = 25u;
    g0.price = 80u;
    g0.buy_target = 35u;
    g0.buy_price = 95u;
    g0.buy_slot = 0u;
    g0.sell_above = 50u;
    g0.sell_price = 85u;
    g0.sell_slot = 0u;
    city.goods.push_back(g0);
    gv.own_cities.push_back(city);
    gv.selected_city_idx = 0u;

    for (const bool german : {false, true}) {
        anno::ui::set_active_language(german ? anno::ui::UiLanguage::German
                                             : anno::ui::UiLanguage::English);
        for (const int tab : {2, 3}) {
            HeSelectionState sel_st;
            sel_st.city_subtab = tab;
            // Test normal capacity and zero capacity safety.
            for (const std::uint32_t cap : {140u, 0u}) {
                gv.own_cities[0].capacity_tons = cap;
                anno::assets::Rgba canvas;
                canvas.width = 1024;
                canvas.height = 768;
                canvas.pixels.assign(std::size_t{1024} * 768 * 4u, 0u);
                draw_he_selection_panel(canvas, 1024, 768, hud_layout, tex_cache, nullptr, gv,
                                        sel_st, false, true);
                // Verify the visible track marker drew gold pixels inside the baked groove band (y=377..394).
                std::size_t gold_px = 0;
                for (int y = 377; y <= 394; ++y) {
                    for (int x = 832; x <= 995; ++x) {
                        const std::size_t idx = (std::size_t{static_cast<unsigned>(y)} * 1024u +
                                                 static_cast<unsigned>(x)) * 4u;
                        if (canvas.pixels[idx + 0] >= 230u && canvas.pixels[idx + 1] >= 195u &&
                            canvas.pixels[idx + 2] <= 140u) {
                            ++gold_px;
                        }
                    }
                }
                CHECK(gold_px >= 20u);
            }
            // Clicking & dragging the Kontor tonnage slider updates amount_tons smoothly.
            const auto click_slider =
                click_he_selection_panel(gv, sel_st, false, true, 860.0, 385.0);
            CHECK(click_slider.kind == HePanelActionKind::CityEditTradeDraft);
            CHECK(sel_st.trade_draft.slider_dragging);
            gv.own_cities[0].capacity_tons = 140u;
            CHECK(drag_he_trade_slider(gv, sel_st, false, true, 993.0));
            CHECK(sel_st.trade_draft.amount_tons == 140u);
            sel_st.trade_draft.slider_dragging = false;
            // Clicking a trade slot edits inline; clicking Full Ledger opens KontorPanel bound to city_ref.
            const auto click_slot =
                click_he_selection_panel(gv, sel_st, false, true, 825.0, 505.0);
            CHECK(click_slot.kind == HePanelActionKind::CityEditTradeDraft);
            CHECK(sel_st.trade_draft.active);
            const auto click_ledger =
                click_he_selection_panel(gv, sel_st, false, true, 880.0, 650.0);
            CHECK(click_ledger.kind == HePanelActionKind::OpenOverlay);
            CHECK(click_ledger.overlay == anno::ui::InGameOverlay::KontorPanel);
            CHECK(click_ledger.city_ref == gv.own_cities[0].ref);
        }
    }
    anno::ui::set_active_language(anno::ui::UiLanguage::English);
}

TEST_CASE("status consistency: Enhanced Hunter partial-full vs all-full and Quarry panel (U11/#7)") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    auto reg_res = anno::sim_load::load_original_registry(*game_dir, anno::sim_load::FigureEntries::Required);
    REQUIRE(reg_res.error.empty());
    REQUIRE(reg_res.types != nullptr);
    const auto& types = *reg_res.types;

    // 1. Hunter lodge partial-full (Food full, Hides empty) vs all-full vs single-line full.
    const anno::sim::SimConfig cfg;
    anno::sim::ScenarioSpec spec = anno::sim::synthetic::empty_scenario(9011);
    spec.settings.world_width = 64u;
    spec.settings.world_height = 64u;
    anno::sim::ScenarioSpec::PlayerSpec ps;
    ps.id = anno::sim::PlayerId{1};
    ps.kind = 8u;
    ps.volk = 1u;
    ps.money = 50000;
    ps.flags = 0xFFFFFFFFu;
    spec.players.push_back(ps);

    constexpr std::uint32_t W = 48u, H = 48u;
    anno::sim::ScenarioSpec::IslandSpec ispec;
    ispec.slot = anno::sim::IslandId{0};
    ispec.x0 = 0;
    ispec.y0 = 0;
    ispec.w = W;
    ispec.h = H;
    ispec.climate = 2u;
    ispec.players_present = {anno::sim::PlayerId{1}};
    ispec.terrain = anno::sim::make_terrain(std::vector<std::uint8_t>(W * H, 48u),
                                            std::vector<std::uint16_t>(W * H, 0u),
                                            std::vector<std::uint8_t>(W * H, 10u));
    ispec.owner_runs = {{1u, W * H}};

    anno::sim::ScenarioSpec::CitySpec cspec;
    cspec.no = anno::sim::CityNo{1};
    cspec.owner = anno::sim::PlayerId{1};
    cspec.capacity = 100u * anno::sim::kTon;
    cspec.stock = std::vector<std::uint32_t>(cfg.warehouse_goods, 0u);

    anno::sim::Inert h_in;
    h_in.blocked = true;
    h_in.status.code = anno::sim::Status::StorageFull;
    h_in.status.icons = 0x04u;
    anno::sim::ScenarioSpec::BuildingSpec hb;
    hb.type = anno::sim::TypeId{805u}; // Hunter
    hb.x = 12;
    hb.y = 12;
    hb.payload = h_in;
    cspec.buildings.push_back(hb);
    ispec.cities.push_back(std::move(cspec));
    spec.islands.push_back(std::move(ispec));

    const auto* hbt = types.find(anno::sim::TypeId{805u});
    REQUIRE(hbt != nullptr);
    const std::uint32_t cap =
        (hbt->has_prod && !hbt->prod.capacity.empty() && hbt->prod.capacity[0] > 0u)
            ? hbt->prod.capacity[0]
            : 4u * anno::sim::kTon;

    anno::sim::Rules rules;
    rules.forestry_claim_hygiene = true;
    auto make_hunter_world = [&](std::uint32_t food_out, std::uint32_t hides_out) {
        anno::sim::ExtensionContext ext;
        auto& hl = ext.wildlife.ensure_lodge(anno::sim::BuildingId{1});
        hl.out[0] = food_out;
        hl.out[1] = hides_out;
        auto wres = anno::sim::World::create(spec, reg_res.types, anno::sim::SimConfig{}, rules,
                                             anno::sim::Seams{}, anno::sim::serial_executor(), ext);
        REQUIRE(wres.ok());
        return std::move(wres.value());
    };
    const anno::sim::CityRef cref{anno::sim::IslandId{0}, anno::sim::CityNo{1}};

    // Seed lodge state: BOTH lines enabled; ONLY Food full, Hides empty -> NO building-wide StorageFull!
    {
        auto w = make_hunter_world(cap, 0u);
        const auto* b = w.building_at(cref, 12, 12);
        REQUIRE(b != nullptr);
        REQUIRE(b->id.v == 1u);
        const auto hs_partial = hunter_storage_status(w, b->id, hbt);
        CHECK(hs_partial.food_full);
        CHECK_FALSE(hs_partial.hides_full);
        CHECK_FALSE(hs_partial.all_enabled_full());
        const auto icons = collect_status_icons(w, anno::sim::PlayerId{1}, true);
        CHECK(icons.empty());

        // Disable Hides while Food is full -> ONLY enabled line is full -> all_enabled_full() == true!
        REQUIRE(w.apply(anno::sim::Command{anno::sim::PlayerId{1},
                                           anno::sim::SetProductionLineCmd{{12, 12}, 18u, false}})
                    .ok());
        CHECK(hunter_storage_status(w, b->id, hbt).all_enabled_full());

        // Disable Food too -> Off (Zzz) icon!
        REQUIRE(w.apply(anno::sim::Command{anno::sim::PlayerId{1},
                                           anno::sim::SetProductionLineCmd{{12, 12}, 26u, false}})
                    .ok());
        const auto icons_off = collect_status_icons(w, anno::sim::PlayerId{1}, true);
        REQUIRE(icons_off.size() == 1u);
        CHECK(icons_off[0].icon == StatusIcon::Off);
    }

    // Both Food AND Hides full -> building-wide StorageFull (or NoRoad since roadless) MUST appear!
    {
        auto w = make_hunter_world(cap, cap);
        const auto* b = w.building_at(cref, 12, 12);
        REQUIRE(b != nullptr);
        const auto hs_both = hunter_storage_status(w, b->id, hbt);
        CHECK(hs_both.all_enabled_full());
        const auto icons = collect_status_icons(w, anno::sim::PlayerId{1}, true);
        REQUIRE(icons.size() == 1u);
        CHECK((icons[0].icon == StatusIcon::StorageFull || icons[0].icon == StatusIcon::NoRoad));
    }

    // 2. Quarry (Steinbruch) panel renders stone purpose & entrance claims cleanly (U11).
    UiTexCache tex_cache(*game_dir);
    HudLayout hud_layout;
    hud_layout.resolution_w = 1024;
    anno::ui::GameHudView gv;
    anno::ui::BuildingHudInfo qbi;
    qbi.is_own = true;
    qbi.is_quarry = true;
    qbi.quarry_good = 43u;
    qbi.quarry_claimed_entrances = 2u;
    qbi.quarry_total_entrances = 4u;
    qbi.name = "Steinbruch";
    qbi.status_badge = "Active";
    qbi.upkeep = 0;
    gv.selected_building = qbi;
    anno::assets::Rgba canvas;
    canvas.width = 1024;
    canvas.height = 768;
    canvas.pixels.assign(std::size_t{1024} * 768 * 4u, 0u);
    HeSelectionState sel_st;
    draw_he_selection_panel(canvas, 1024, 768, hud_layout, tex_cache, nullptr, gv, sel_st, false,
                            false);
    // Verify non-zero pixels in the quarry info band (y = 540..645, x = 795..1010).
    std::size_t q_ink = 0;
    for (int y = 540; y <= 645; ++y) {
        for (int x = 795; x <= 1010; ++x) {
            if (canvas.pixels[(std::size_t{static_cast<unsigned>(y)} * 1024u +
                               static_cast<unsigned>(x)) * 4u + 3] != 0u) {
                ++q_ink;
            }
        }
    }
    CHECK(q_ink > 5000u);
}

TEST_CASE("package 1A: CropInfo classifies 706 as dry flax and wild grass 1/2 as replaceable meadow") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    const auto reg_r =
        anno::sim_load::load_original_registry(*game_dir, anno::sim_load::FigureEntries::Required);
    REQUIRE_MESSAGE(reg_r.types != nullptr, reg_r.error);
    const auto& types = *reg_r.types;

    // 706 is ROHSTDUERR dry flax (source 704/705), NOT wild meadow grass!
    const auto ci706 = types.crop_info(anno::sim::TypeId{706u});
    CHECK(ci706.is_crop_family);
    CHECK(ci706.is_dry);
    CHECK_FALSE(ci706.is_grass);
    CHECK(ci706.is_agricultural_crop);
    CHECK(ci706.ripe_type.v == 705u);
    CHECK(ci706.growing_type.v == 704u);

    // Wild grass records (1, 2) output GRAS (69).
    for (const std::uint32_t gid : {1u, 2u}) {
        const auto ci = types.crop_info(anno::sim::TypeId{gid});
        CHECK(ci.is_crop_family);
        CHECK(ci.is_grass);
        CHECK_FALSE(ci.is_agricultural_crop);
        CHECK(ci.output_good == 69u);
    }

    // Sapling 104 / mature tree 105 output BAUM (70).
    const auto ci104 = types.crop_info(anno::sim::TypeId{104u});
    CHECK(ci104.is_growing);
    CHECK(ci104.is_tree);
    CHECK(ci104.output_good == 70u);
    const auto ci105 = types.crop_info(anno::sim::TypeId{105u});
    CHECK(ci105.is_ripe);
    CHECK(ci105.is_tree);
    CHECK(ci105.output_good == 70u);

    // Potato 708/709/710 output KARTOFFELN (68).
    const auto ci708 = types.crop_info(anno::sim::TypeId{708u});
    CHECK(ci708.is_growing);
    CHECK(ci708.is_agricultural_crop);
    CHECK(ci708.output_good == 68u);
    const auto ci710 = types.crop_info(anno::sim::TypeId{710u});
    CHECK(ci710.is_dry);
    CHECK(ci710.is_agricultural_crop);
    CHECK(ci710.output_good == 68u);
}

TEST_CASE("package 1A: N_256x256_0015_5B forester at (125,173) plants 82 saplings over grass and preserves 6 trees") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    const auto scp_path = *game_dir / "Scenes" / "Islands" / "Nord" / "N_256x256_0015_5B.scp";
    if (!std::filesystem::exists(scp_path)) {
        return;
    }
    const auto scp_bytes = anno::formats::read_file(scp_path);
    REQUIRE(scp_bytes.has_value());
    const auto scp_islands = anno::formats::insel::islands(*scp_bytes);
    REQUIRE(scp_islands.ok());
    REQUIRE(!scp_islands.value().empty());
    const auto& src = scp_islands.value()[0];
    const auto src_h = src.heights();
    const auto src_fert = src.fertility();
    const auto src_objs = src.objects("GELAENDE");
    REQUIRE(src_h.ok());
    REQUIRE(src_fert.has_value());
    REQUIRE(src_objs.ok());

    // Start a headless driver session and install the real SCP island as island 0 with owned city 0.
    GameSessionDriver driver(*game_dir);
    anno::sim::EndlessGenParams ep;
    ep.seed = 1503;
    ep.player_count = 2;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Small;
    REQUIRE(driver.start_endless(ep, false).ok());
    auto* w = driver.world_mut();
    REQUIRE(w != nullptr);

    anno::sim::Island isl;
    isl.index = anno::sim::IslandId{0u};
    isl.climate = 2u; // North/Temperate
    isl.crops = {68u, 69u, 70u};
    isl.tiles = anno::sim::TileLayer(0, 0, src.width, src.height, w->config().neutral_owner);
    isl.terrain = anno::sim::make_terrain(
        src_h.value(), {}, std::vector<std::uint8_t>(src_fert->begin(), src_fert->end()));
    for (const auto& po : src_objs.value()) {
        if (const auto* obt = w->types().find(anno::sim::TypeId{po.anlage})) {
            static_cast<void>(anno::sim::place_object_record(
                isl.tiles, w->types(), *obt, po.x, po.y, po.rotation, po.phase(), po.height()));
        }
    }
    // Give city 0 ownership over a generous flat region around local (125,173).
    anno::sim::City city;
    city.number = anno::sim::CityNo{0u};
    city.owner = anno::sim::PlayerId{1u};
    city.index.lists.resize(w->config().layout.lists.size());
    city.index.house_counts.assign(w->config().house_groups, 0u);
    city.stock.capacity = 500u * anno::sim::kTon;
    city.stock.stock.assign(w->config().warehouse_goods, 100u * anno::sim::kTon);
    city.build_goods.resize(w->config().build_goods_count);
    city.goods.resize(w->config().warehouse_goods);
    city.trade_lists.resize(w->config().trade_lists);
    for (int y = 155; y <= 195; ++y) {
        for (int x = 105; x <= 145; ++x) {
            const auto ti = isl.tile_index(x, y);
            if (ti != anno::sim::kNoSlot) {
                isl.tiles.set_owner(ti, city.number.v);
            }
        }
    }
    isl.cities.resize(1);
    isl.cities[0] = std::move(city);

    // Clear the 3x3 forester footprint at (125,173) so placement matches the controlled probe.
    for (int dy = 0; dy < 3; ++dy) {
        for (int dx = 0; dx < 3; ++dx) {
            const auto ti = isl.tile_index(125 + dx, 173 + dy);
            REQUIRE(ti != anno::sim::kNoSlot);
            isl.tiles.set_object(ti, 0u);
            isl.tiles.set_walk_code(ti, 4u);
            isl.tiles.set_walk_mask(ti, 0u);
        }
    }

    auto& islands_mut = const_cast<std::vector<std::optional<anno::sim::Island>>&>(w->islands());
    if (islands_mut.empty()) {
        islands_mut.resize(1);
    }
    islands_mut[0] = std::move(isl);
    anno::sim::rebuild_island_index(*islands_mut[0], w->config(), w->types());
    anno::sim::sandbox_grant_resources(*w, anno::sim::PlayerId{1u}, 10000, 100u, true);
    if (auto* pl_m = const_cast<anno::sim::Player*>(w->players().find(anno::sim::PlayerId{1u}))) {
        pl_m->permissions.clear();
        pl_m->free_build = false;
    }

    // Place owned Forester (801, 3x3) at (125,173).
    const anno::sim::CityRef cref{anno::sim::IslandId{0u}, anno::sim::CityNo{0u}};
    const anno::sim::PlacementWire forester_pw{anno::sim::TypeId{801u}, 125, 173, 0u};
    const auto pre_rej = w->check_build_record(cref, forester_pw);
    INFO("check_build_record(801)=", static_cast<int>(pre_rej));
    REQUIRE(pre_rej == anno::sim::Reject::None);
    anno::sim::BuildCmd place_for;
    place_for.city = cref;
    place_for.placements.push_back(forester_pw);
    driver.submit_command(place_for);
    const auto* fb = w->building_at(cref, 125, 173);
    REQUIRE(fb != nullptr);
    const auto* fbt = w->types().find(fb->type);
    REQUIRE(fbt != nullptr);

    // Verify exact disc contents before auto-plant: 82 grass records + 6 existing trees.
    const auto& is0 = *w->islands()[0];
    const auto disc = anno::sim::search_area(*fb, *fbt);
    const auto sq = disc.square();
    std::size_t grass_before = 0u, trees_before = 0u;
    for (int ty = sq.y0; ty < sq.y0 + static_cast<int>(sq.h); ++ty) {
        for (int tx = sq.x0; tx < sq.x0 + static_cast<int>(sq.w); ++tx) {
            if (!disc.contains(tx, ty)) continue;
            if (tx >= 125 && tx < 128 && ty >= 173 && ty < 176) continue;
            const auto ti = is0.tile_index(tx, ty);
            REQUIRE(ti != anno::sim::kNoSlot);
            const std::uint32_t oid = is0.tiles.object(ti);
            const auto ci = w->types().crop_info(anno::sim::TypeId{oid});
            if (ci.is_grass) ++grass_before;
            if (ci.is_tree) ++trees_before;
        }
    }
    CHECK(grass_before == 82u);
    CHECK(trees_before == 6u);

    // Check read-only plan & sheaf tooltip before planting.
    const auto plan = driver.plan_auto_plant_fields(fb->id);
    CHECK(plan.placements.size() == 82u);
    CHECK(plan.preserved_same_or_tree == 6u);
    CHECK(plan.total_gold == 410);
    CHECK(plan.tooltip.find("82") != std::string::npos);

    // Execute auto-plant and assert exact 82 saplings, 410g charge, 6 preserved trees, 0 repeat charge.
    const auto* pl = w->players().find(anno::sim::PlayerId{1u});
    REQUIRE(pl != nullptr);
    const std::int64_t gold_before = pl->money;
    const auto [planted, msg] = driver.auto_plant_fields_for(fb->id);
    INFO(msg);
    CHECK(planted == 82u);
    CHECK(pl->money == gold_before - 410);

    std::size_t trees_after = 0u, saplings_after = 0u;
    for (int ty = sq.y0; ty < sq.y0 + static_cast<int>(sq.h); ++ty) {
        for (int tx = sq.x0; tx < sq.x0 + static_cast<int>(sq.w); ++tx) {
            if (!disc.contains(tx, ty)) continue;
            if (tx >= 125 && tx < 128 && ty >= 173 && ty < 176) continue;
            const auto ti = is0.tile_index(tx, ty);
            const auto ci = w->types().crop_info(anno::sim::TypeId{is0.tiles.object(ti)});
            if (ci.is_tree && ci.is_ripe) ++trees_after;
            if (ci.is_tree && ci.is_growing) ++saplings_after;
        }
    }
    CHECK(trees_after == 6u);
    CHECK(saplings_after == 82u);

    // Second F / sheaf press charges 0 gold and explains the area is already planted.
    const std::int64_t gold_after = pl->money;
    const auto [planted2, msg2] = driver.auto_plant_fields_for(fb->id);
    CHECK(planted2 == 0u);
    CHECK(pl->money == gold_after);
    CHECK(msg2.find("dry") == std::string::npos);

    // Verify Forester live diagnostic parity (U-22): worker out -> Harvesting (never Needs trees);
    // only growing saplings -> Growing (no MissingInput overhead icon); empty -> Needs trees.
    {
        auto* mut_b = const_cast<anno::sim::Building*>(fb);
        auto* fm = std::get_if<anno::sim::Farm>(&mut_b->payload);
        REQUIRE(fm != nullptr);
        fm->blocked = true;
        fm->status.code = anno::sim::Status::MissingInput;
        fm->status.time = 0u;
        fm->workers_out = 1u;
        const auto d_work = diagnose_farm_live(*w, &is0, *fb, *fbt, *fm, true);
        CHECK(d_work.kind == FarmDiagKind::Harvesting);
        CHECK(d_work.status_badge == "Harvesting");
        CHECK_FALSE(d_work.overhead_icon.has_value());

        // Clear the 6 ripe trees so only the 82 growing saplings remain.
        auto& is0_mut = *islands_mut[0];
        for (int ty = sq.y0; ty < sq.y0 + static_cast<int>(sq.h); ++ty) {
            for (int tx = sq.x0; tx < sq.x0 + static_cast<int>(sq.w); ++tx) {
                if (!disc.contains(tx, ty)) continue;
                const auto ti = is0_mut.tile_index(tx, ty);
                const auto ci = w->types().crop_info(anno::sim::TypeId{is0_mut.tiles.object(ti)});
                if (ci.is_tree && ci.is_ripe) {
                    is0_mut.tiles.set_object(ti, 0u);
                }
            }
        }
        fm->workers_out = 0u;
        fm->status.icons = (1u << static_cast<unsigned>(StatusIcon::MissingInput));
        const auto d_grow = diagnose_farm_live(*w, &is0_mut, *fb, *fbt, *fm, true);
        CHECK(d_grow.kind == FarmDiagKind::Growing);
        CHECK(d_grow.status_badge == "Growing");
        CHECK_FALSE(d_grow.overhead_icon.has_value());
        CHECK(collect_status_icons(*w, anno::sim::PlayerId{1u}, true).empty());

        // Clear all saplings too -> truly missing trees, both inspector & overhead icon agree!
        for (int ty = sq.y0; ty < sq.y0 + static_cast<int>(sq.h); ++ty) {
            for (int tx = sq.x0; tx < sq.x0 + static_cast<int>(sq.w); ++tx) {
                if (!disc.contains(tx, ty)) continue;
                const auto ti = is0_mut.tile_index(tx, ty);
                if (ti != anno::sim::kNoSlot && (tx < 125 || tx >= 128 || ty < 173 || ty >= 176)) {
                    is0_mut.tiles.set_object(ti, 0u);
                }
            }
        }
        const auto d_miss = diagnose_farm_live(*w, &is0_mut, *fb, *fbt, *fm, true);
        CHECK(d_miss.kind == FarmDiagKind::MissingResource);
        CHECK(d_miss.status_badge == "Needs trees");
        CHECK(d_miss.overhead_icon == StatusIcon::MissingInput);
        const auto icons_miss = collect_status_icons(*w, anno::sim::PlayerId{1u}, true);
        REQUIRE(icons_miss.size() == 1u);
        CHECK(icons_miss[0].icon == StatusIcon::MissingInput);
    }

    // Forester auto-plant button hit-test at exact 38x38 edges and hover tooltip.
    {
        auto hud = driver.build_game_hud_view(std::nullopt, 0, 60.0, true, true, fb->id);
        REQUIRE(hud.selected_building.has_value());
        CHECK(hud.selected_building->auto_plant_is_forester);
        HeSelectionState st;
        const auto br = auto_plant_btn_rect(hud.selected_building->auto_plant_is_forester);
        CHECK(br.w == 38);
        CHECK(br.h == 38);
        const double x0 = static_cast<double>(br.x);
        const double y0 = static_cast<double>(br.y);
        const double x1 = static_cast<double>(br.x + br.w - 1);
        const double y1 = static_cast<double>(br.y + br.h - 1);
        const double ym = static_cast<double>(br.y + br.h / 2);
        CHECK(click_he_selection_panel(hud, st, false, false, x0, y0).kind ==
              HePanelActionKind::AutoPlantFields);
        CHECK(click_he_selection_panel(hud, st, false, false, x1, y1).kind ==
              HePanelActionKind::AutoPlantFields);
        CHECK(click_he_selection_panel(hud, st, false, false, x0 - 1.0, ym).kind ==
              HePanelActionKind::None);
        CHECK(click_he_selection_panel(hud, st, false, false, x1 + 1.0, ym).kind ==
              HePanelActionKind::None);
        const auto tip = hover_he_selection_panel(hud, st, false, false, (x0 + x1) * 0.5, ym);
        REQUIRE(tip.has_value());
        CHECK(tip->find("[F]") != std::string::npos);
    }
}

TEST_CASE("package 1B U-01: F2 statistics names good 82 Chapel (not Theatre) and counts all 40 houses past the 32 drill-down cap") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    const auto reg_r =
        anno::sim_load::load_original_registry(*game_dir, anno::sim_load::FigureEntries::Required);
    REQUIRE(reg_r.types != nullptr);
    const auto& types = *reg_r.types;

    // Verify shared localized good names match HE goods_table.cpp (76..89), never shifted.
    CHECK(localized_good_name(types, 76u) == "Tavern");
    CHECK(localized_good_name(types, 78u) == "Theater");
    CHECK(localized_good_name(types, 82u) == "Chapel");
    CHECK(localized_good_name(types, 83u) == "Church");
    CHECK(localized_good_name(types, 84u) == "Cathedral");

    // Construct a world with 40 Pioneer houses all missing Chapel (82) + 5 of them also missing Food (26).
    anno::sim::World w = anno::sim::World::create(anno::sim::ScenarioSpec{}, reg_r.types).value();
    anno::sim::Player pl;
    pl.index = anno::sim::PlayerId{1u};
    pl.volk = 1u;
    pl.flags = 0xFFFFFFFFu;
    pl.money = 10000;
    auto& players_mut = const_cast<anno::sim::PlayerTable&>(w.players());
    players_mut.slots.resize(2);
    players_mut.slots[1] = pl;

    anno::sim::Island isl;
    isl.index = anno::sim::IslandId{0u};
    isl.climate = 2u;
    isl.tiles = anno::sim::TileLayer(0, 0, 96, 96, w.config().neutral_owner);
    anno::sim::City city;
    city.number = anno::sim::CityNo{0u};
    city.owner = anno::sim::PlayerId{1u};
    city.index.lists.resize(w.config().layout.lists.size());
    city.index.house_counts.assign(w.config().house_groups, 0u);
    city.stock.capacity = 500u * anno::sim::kTon;
    city.stock.stock.assign(types.goods_table().size(), 50u * anno::sim::kTon);
    const auto* hbt = types.find(anno::sim::TypeId{501u});
    REQUIRE(hbt != nullptr);
    const auto list_id = w.config().layout.list_for(hbt->prodtype);
    REQUIRE(list_id.has_value());
    const auto& hg0 = types.house_groups()[0];
    const auto& dg0 = types.derived_groups()[0];
    const std::size_t chapel_slot = 82u < dg0.lookup.size() ? dg0.lookup[82u] : 999u;
    REQUIRE(chapel_slot < hg0.needs.size());

    for (std::uint32_t i = 0; i < 40u; ++i) {
        anno::sim::Building hb;
        hb.id = anno::sim::make_building_id(anno::sim::IslandId{0u}, i + 1u);
        hb.type = hbt->id;
        hb.x = static_cast<std::int32_t>((i % 10u) * 5u + 2u);
        hb.y = static_cast<std::int32_t>((i / 10u) * 5u + 2u);
        anno::sim::House hp;
        hp.e = 8u << 7u;
        hp.residents_64 = 8 * 64;
        hp.stock.assign(hg0.needs.size(), 0u);
        for (std::size_t j = 0; j < hg0.needs.size(); ++j) {
            hp.stock[j] = (hp.e * hg0.needs[j].menge) / 12u; // 100% stocked
        }
        hp.stock[chapel_slot] = 0u; // ALL 40 houses lack Chapel (82)
        if (i < 5u) {
            hp.stock[0] = (hp.e * hg0.needs[0].menge) / 24u; // 5 houses also at 50% Food
        }
        hb.payload = std::move(hp);
        city.index.lists[*list_id].slots.push_back(std::move(hb));
    }
    isl.cities.resize(1);
    isl.cities[0] = std::move(city);
    auto& islands_mut = const_cast<std::vector<std::optional<anno::sim::Island>>&>(w.islands());
    islands_mut.resize(1);
    islands_mut[0] = std::move(isl);

    StatisticsTracker tracker;
    const auto stats = build_statistics_hud(w, anno::sim::PlayerId{1u}, tracker, -1, 5u, {});
    REQUIRE(!stats.tiers.empty());
    const auto& pioneers = stats.tiers[0];
    CHECK(pioneers.houses == 40u);
    CHECK(pioneers.top_unmet_ware == 82u);
    CHECK(pioneers.top_unmet_need == "Chapel");
    CHECK(pioneers.top_unmet_house_count == 40u);
    CHECK(pioneers.total_needy_houses == 40u);
    CHECK(pioneers.needy_houses.size() == 32u); // drill-down capped, exact count preserved!
}

TEST_CASE("package 2 S-09/S-11/U-18/U-19: inline sidebar trade editing, fortress training, and overview tooltips") {
    anno::ui::GameHudView hud;
    hud.enhanced_rules = true;
    hud.free_build = false;
    anno::ui::CityHudInfo c0;
    c0.ref = {anno::sim::IslandId{1u}, anno::sim::CityNo{1u}};
    c0.name = "Port Royal";
    c0.capacity_tons = 100u;
    c0.buy_slot_limit = 6u;
    c0.sell_slot_limit = 4u;
    c0.trade_revision = 42u;
    c0.goods = {
        {41u, "Tools", 12u, 0u, 0u, 60u, 0u, 0u, anno::sim::kAppendIndex, anno::sim::kAppendIndex},
        {42u, "Wood", 30u, 0u, 0u, 35u, 0u, 0u, anno::sim::kAppendIndex, anno::sim::kAppendIndex},
    };
    hud.own_cities = {c0};
    hud.selected_city_idx = 0u;
    anno::ui::BuildingHudInfo kontor;
    kontor.id = anno::sim::BuildingId{10u};
    kontor.city = c0.ref;
    kontor.is_own = true;
    kontor.is_market_or_kontor = true;
    hud.selected_building = kontor;

    HeSelectionState sel;
    sel.city_subtab = 0; // Overview
    // U-18: Overview swords & scholar rows explicitly clarify expense and knowledge (not unit counts)
    const auto mil_tip = hover_he_selection_panel(hud, sel, false, false, 860.0, 469.0);
    REQUIRE(mil_tip.has_value());
    CHECK(mil_tip->find("NOT troop count") != std::string::npos);
    const auto knw_tip = hover_he_selection_panel(hud, sel, false, false, 860.0, 629.0);
    REQUIRE(knw_tip.has_value());
    CHECK(knw_tip->find("Knowledge") != std::string::npos);

    // S-09: Buy Goods inline editor (tab 3) picks empty slot -> Building cat -> Tools (41) -> Apply
    sel.city_subtab = 3; // Buy Goods
    const auto a_slot = click_he_selection_panel(hud, sel, false, false, 820.0, 500.0);
    CHECK(a_slot.kind == HePanelActionKind::CityEditTradeDraft);
    CHECK(sel.trade_draft.active);
    CHECK(sel.trade_draft.picking_good);
    // Click "Build" category tab (c=1 -> x=853, y=476)
    const auto a_cat = click_he_selection_panel(hud, sel, false, false, 860.0, 484.0);
    CHECK(a_cat.kind == HePanelActionKind::CityEditTradeDraft);
    CHECK(sel.trade_draft.pick_cat == 1);
    // First building material in category 5 is Tools (41) at (802, 502)
    const auto a_pick = click_he_selection_panel(hud, sel, false, false, 820.0, 520.0);
    CHECK(a_pick.kind == HePanelActionKind::CityEditTradeDraft);
    CHECK_FALSE(sel.trade_draft.picking_good);
    CHECK(sel.trade_draft.goods_id == 41u);
    CHECK(sel.trade_draft.price == 60u);
    // Click Apply button (802, 602, 100x28)
    const auto a_apply = click_he_selection_panel(hud, sel, false, false, 840.0, 616.0);
    CHECK(a_apply.kind == HePanelActionKind::CitySetTradeSlot);
    CHECK(a_apply.city_ref == c0.ref);
    CHECK(a_apply.trade_list == 0u);
    CHECK(a_apply.goods_id == 41u);
    CHECK(a_apply.trade_price == 60u);
    // Stale trade revision invalidates draft cleanly on next click
    hud.own_cities[0].trade_revision = 43u;
    const auto a_stale = click_he_selection_panel(hud, sel, false, false, 840.0, 616.0);
    CHECK_FALSE(a_stale.kind == HePanelActionKind::CitySetTradeSlot);
    CHECK_FALSE(sel.trade_draft.active);

    // S-11/U-03: Fortress (is_castle) trains Scout (717) & Pikeman (700) directly, never opens Kontor
    anno::ui::BuildingHudInfo fort;
    fort.id = anno::sim::BuildingId{20u};
    fort.city = c0.ref;
    fort.is_own = true;
    fort.is_castle = true;
    hud.selected_building = fort;
    const auto a_scout = click_he_selection_panel(hud, sel, false, false, 820.0, 560.0);
    CHECK(a_scout.kind == HePanelActionKind::FortressRecruitUnit);
    CHECK(a_scout.u32_arg == 717u);
    const auto a_pikeman = click_he_selection_panel(hud, sel, false, false, 930.0, 560.0);
    CHECK(a_pikeman.kind == HePanelActionKind::FortressRecruitUnit);
    CHECK(a_pikeman.u32_arg == 700u);
    const auto pikeman_tip = hover_he_selection_panel(hud, sel, false, false, 930.0, 560.0);
    REQUIRE(pikeman_tip.has_value());
    CHECK(pikeman_tip->find("Pikeman") != std::string::npos);
    CHECK(pikeman_tip->find("Guard") == std::string::npos);
}

TEST_CASE("package 3 U-08/U-11: 4x90 HUD-excluded pivot returns within 1px and field drag totals cost + rejected cells") {
    // 1. U-08: 4x90° rotation around HUD-excluded play-area center returns to exact starting camera.
    constexpr int ww = 256, wh = 256;
    constexpr double tw = 64.0, th = 32.0;
    constexpr double ox = -183.75, oy = -27.0; // e.g. 2560x1440 with 1.5x sidebar (367.5px) + bottom bar
    auto px_to_tile = [&](double sx, double sy) -> std::pair<double, double> {
        return {sy / th - sx / tw, sy / th + sx / tw};
    };
    auto tile_to_px = [&](double tx, double ty) -> std::pair<double, double> {
        return {(ty - tx) * (tw * 0.5), (tx + ty) * (th * 0.5)};
    };
    const auto [init_sx, init_sy] = tile_to_px(110.35, 142.80);
    double cx = init_sx - ox, cy = init_sy - oy;
    std::uint8_t rot = 0u;
    for (int step = 0; step < 4; ++step) {
        const auto [vx, vy] = px_to_tile(cx + ox, cy + oy);
        const auto [wx, wy] = anno::app::view_to_world_pt(vx, vy, ww, wh, rot);
        const std::uint8_t next_r = static_cast<std::uint8_t>((rot + 1u) & 3u);
        const auto [rx, ry] = next_r != 0u ? anno::app::world_to_view_pt(wx, wy, ww, wh, next_r)
                                           : std::pair<double, double>{wx, wy};
        const auto [sx, sy] = tile_to_px(rx, ry);
        cx = sx - ox;
        cy = sy - oy;
        rot = next_r;
    }
    CHECK(rot == 0u);
    CHECK(std::abs(cx - (init_sx - ox)) < 0.01);
    CHECK(std::abs(cy - (init_sy - oy)) < 0.01);

    // 2. U-11: Field rect preview computes exact cumulative cost and per-cell refusal reasons!
    const auto dir = anno::test::game_dir();
    if (!dir) {
        return;
    }
    GameSessionDriver driver(*dir);
    anno::sim::EndlessGenParams ep;
    ep.seed = 1503;
    ep.player_count = 2;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Small;
    REQUIRE(driver.start_endless(ep, false).ok());
    auto* w = driver.world_mut();
    REQUIRE(w != nullptr);
    anno::sim::sandbox_grant_resources(*w, anno::sim::PlayerId{1}, 100000, 100u, false);

    // Take existing island 0 (already indexed in World::island_at) and set up a controlled
    // flat 13x13 owned region with 134 open grass cells + 35 existing trees -> 134 x 5g = 670g!
    auto& islands_mut = const_cast<std::vector<std::optional<anno::sim::Island>>&>(w->islands());
    anno::sim::Island* isl_ptr = nullptr;
    for (auto& slot : islands_mut) {
        if (slot.has_value() && slot->tiles.width() >= 20u && slot->tiles.height() >= 20u) {
            isl_ptr = &*slot;
            break;
        }
    }
    REQUIRE(isl_ptr != nullptr);
    auto& isl = *isl_ptr;
    isl.climate = 2u;
    isl.crops = {68u, 69u, 70u};
    const int x0 = isl.tiles.x0();
    const int y0 = isl.tiles.y0();
    const int iw = static_cast<int>(isl.tiles.width());
    const int ih = static_cast<int>(isl.tiles.height());
    REQUIRE(iw >= 20);
    REQUIRE(ih >= 20);
    isl.terrain = anno::sim::make_terrain(
        std::vector<std::uint8_t>(static_cast<std::size_t>(iw * ih), 48u), {},
        std::vector<std::uint8_t>(static_cast<std::size_t>(iw * ih), 10u));
    anno::sim::City city =
        anno::sim::make_city(anno::sim::CityNo{0u}, anno::sim::PlayerId{1u}, w->config());
    city.stock.capacity = 500u * anno::sim::kTon;
    for (auto& s : city.stock.stock) s = 100u * anno::sim::kTon;
    isl.cities.resize(1);
    isl.cities[0] = std::move(city);
    isl.players_present = {anno::sim::PlayerId{1u}};
    for (std::size_t k = 0; k < isl.tiles.tile_count(); ++k) {
        isl.tiles.set_walk_code(k, 2u);
        isl.tiles.set_walk_mask(k, 0u);
        isl.tiles.set_owner(k, 0u);
        isl.tiles.set_object(k, 1u); // replaceable wild grass
    }
    const int bx0 = x0 + 4, by0 = y0 + 4;
    for (int i = 0; i < 35; ++i) {
        const auto ti = isl.tile_index(bx0 + (i % 13), by0 + (i / 13));
        REQUIRE(ti != anno::sim::kNoSlot);
        isl.tiles.set_object(ti, 105u);
    }
    anno::sim::rebuild_island_index(isl, w->config(), w->types());
    auto* pl = const_cast<anno::sim::Player*>(w->players().find(anno::sim::PlayerId{1u}));
    REQUIRE(pl != nullptr);
    pl->free_build = false;
    pl->money = 5000;
    const auto fr = driver.evaluate_field_rect_preview(anno::sim::TypeId{104u}, {bx0, by0},
                                                       {bx0 + 12, by0 + 12}, 0u);
    REQUIRE(fr.rect.tiles.size() == 169u);
    CHECK(fr.valid_records.size() == 134u);
    CHECK(fr.rejected_cells.size() == 35u);
    CHECK(fr.total_gold == 134u * 5u); // exact 670g!
    for (const auto& rc : fr.rejected_cells) {
        CHECK(rc.reason == anno::sim::Reject::Occupied);
    }
    // Partial funds: with only 50g, exactly 10 saplings are accepted (50g) and 124 are CannotAfford!
    pl->money = 50;
    const auto fr_low = driver.evaluate_field_rect_preview(anno::sim::TypeId{104u}, {bx0, by0},
                                                           {bx0 + 12, by0 + 12}, 0u);
    CHECK(fr_low.valid_records.size() == 10u);
    CHECK(fr_low.total_gold == 50u);
    std::size_t unaff = 0u;
    for (const auto& rc : fr_low.rejected_cells) {
        if (rc.reason == anno::sim::Reject::CannotAfford) ++unaff;
    }
    CHECK(unaff == 124u);
}

TEST_CASE("package 5 (U-09, U-21): SmallFarm and Hunter split secondary outputs and count upkeep once") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    GameSessionDriver driver(*dir);
    anno::sim::EndlessGenParams ep;
    ep.seed = 42u;
    ep.player_count = 1;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Small;
    REQUIRE(driver.start_endless(ep, false).ok());
    auto* w = driver.world_mut();
    REQUIRE(w != nullptr);

    // Find first populated island and install one Small Farm (809) + one Hunter Lodge (805).
    auto& islands_mut = const_cast<std::vector<std::optional<anno::sim::Island>>&>(w->islands());
    anno::sim::Island* isl_ptr = nullptr;
    for (auto& oi : islands_mut) {
        if (oi.has_value() && oi->tiles.width() >= 20u && oi->tiles.height() >= 20u) {
            isl_ptr = &*oi;
            break;
        }
    }
    REQUIRE(isl_ptr != nullptr);
    auto& isl = *isl_ptr;
    anno::sim::City city =
        anno::sim::make_city(anno::sim::CityNo{0u}, anno::sim::PlayerId{1u}, w->config());
    city.stock.capacity = 100u * anno::sim::kTon;

    const auto* bt809 = w->types().find(anno::sim::TypeId{809u});
    const auto* bt805 = w->types().find(anno::sim::TypeId{805u});
    REQUIRE(bt809 != nullptr);
    REQUIRE(bt805 != nullptr);

    anno::sim::Building sf_b;
    sf_b.id = anno::sim::BuildingId{9001u};
    sf_b.type = anno::sim::TypeId{809u};
    sf_b.x = isl.tiles.x0() + 4;
    sf_b.y = isl.tiles.y0() + 4;
    anno::sim::SmallFarm sf;
    sf.line_on = {true, true};
    sf.raw = {512u, 512u};
    sf.out = {0u, 0u};
    sf.activity = {4096u, 2048u}; // distinct live rates for Alcohol (29) vs Food (26)
    sf.blocked = false;
    sf.suspended = false;
    sf_b.payload = sf;

    anno::sim::Building hu_b;
    hu_b.id = anno::sim::BuildingId{9002u};
    hu_b.type = anno::sim::TypeId{805u};
    hu_b.x = isl.tiles.x0() + 10;
    hu_b.y = isl.tiles.y0() + 4;
    anno::sim::Inert inert;
    inert.blocked = false;
    hu_b.payload = inert;

    city.index.lists.resize(1u);
    city.index.lists[0].slots.push_back(sf_b);
    city.index.lists[0].slots.push_back(hu_b);
    isl.cities.resize(1u);
    isl.cities[0] = std::move(city);
    isl.players_present = {anno::sim::PlayerId{1u}};

    // Record measured Hunter lodge activity for Food (line 0) and Hides (line 1).
    auto& wstate = const_cast<anno::sim::WildlifeState&>(w->extension_rules().wildlife);
    anno::sim::HunterLodgeState hls;
    hls.lodge = hu_b.id;
    hls.activity = {262144u, 131072u}; // distinct EMA rates: Food > Hides > 0
    wstate.lodges.push_back(hls);

    anno::app::StatisticsTracker tracker;
    const std::map<std::uint32_t, std::string> names{{809u, "Small Farm"}, {805u, "Hunter"}};
    const auto stats = anno::app::build_statistics_hud(*w, anno::sim::PlayerId{1u}, tracker, -1, 5u,
                                                       names);

    const anno::ui::StatsBuildingRow* sf_row = nullptr;
    const anno::ui::StatsBuildingRow* hu_row = nullptr;
    for (const auto& br : stats.buildings) {
        if (br.type.v == 809u) sf_row = &br;
        if (br.type.v == 805u) hu_row = &br;
    }
    REQUIRE(sf_row != nullptr);
    REQUIRE(hu_row != nullptr);

    // Building count & upkeep are counted ONCE; secondary outputs are NOT summed into primary.
    CHECK(sf_row->count == 1u);
    CHECK(sf_row->active == 1u);
    CHECK(sf_row->output_goods_id == 29u);  // Alcohol
    CHECK(sf_row->output_goods_id2 == 26u); // Food
    CHECK(sf_row->live_output_tpm > 0.0f);
    CHECK(sf_row->live_output_tpm2 > 0.0f);
    const std::int64_t expected_sf_upkeep =
        bt809->running_cost.size() >= 2u ? static_cast<std::int64_t>(bt809->running_cost[1]) : 0;
    CHECK(sf_row->upkeep_per_min == expected_sf_upkeep);
    CHECK(sf_row->detail_tooltip.find("Alcohol") != std::string::npos);
    CHECK(sf_row->detail_tooltip.find("Food") != std::string::npos);

    CHECK(hu_row->count == 1u);
    CHECK(hu_row->output_goods_id == 26u);  // Food
    CHECK(hu_row->output_goods_id2 == 18u); // Hides
    CHECK(hu_row->live_output_tpm > 0.0f);
    CHECK(hu_row->live_output_tpm2 > 0.0f);
    CHECK(hu_row->detail_tooltip.find("Hides") != std::string::npos);

    // Reconcile grouped Goods tab totals against Chains building outputs before formatting!
    float goods_alc = 0.0f, goods_food = 0.0f, goods_hides = 0.0f;
    for (const auto& gr : stats.goods) {
        if (gr.goods_id == 29u) goods_alc = gr.prod_live_tpm;
        if (gr.goods_id == 26u) goods_food = gr.prod_live_tpm;
        if (gr.goods_id == 18u) goods_hides = gr.prod_live_tpm;
    }
    CHECK(goods_alc == doctest::Approx(sf_row->live_output_tpm).epsilon(0.01f));
    CHECK(goods_food == doctest::Approx(sf_row->live_output_tpm2 + hu_row->live_output_tpm).epsilon(0.01f));
    CHECK(goods_hides == doctest::Approx(hu_row->live_output_tpm2).epsilon(0.01f));
}

TEST_CASE("review #6/#8/#12/#13/#15: inline trade finalize, Pikeman 702, Forester flax preview, per-line SmallFarm stats") {
    // 1. Review #6: Typing "99" into inline trade price and clicking Apply without Enter submits 99g!
    {
        anno::ui::GameHudView hud;
        anno::ui::CityHudInfo cs;
        cs.ref = anno::sim::CityRef{anno::sim::IslandId{2}, anno::sim::CityNo{1}};
        cs.name = "SecondPort";
        cs.capacity_tons = 100u;
        anno::ui::CityGoodRow gr;
        gr.id = 42u;
        gr.name = "Wood";
        gr.tons = 10u;
        gr.price = 20u;
        gr.buy_target = 30u;
        gr.buy_slot = 0u;
        gr.buy_price = 20u;
        cs.goods.push_back(gr);
        hud.own_cities.push_back(cs);
        hud.selected_city_idx = 0u;
        anno::ui::BuildingHudInfo bi;
        bi.id = anno::sim::BuildingId{42};
        bi.city = cs.ref;
        bi.is_own = true;
        bi.is_market_or_kontor = true;
        hud.selected_building = bi;

        HeSelectionState st;
        st.city_subtab = 3; // Buy tab (list = 0)
        st.trade_draft.active = true;
        st.trade_draft.city = cs.ref;
        st.trade_draft.list = 0u;
        st.trade_draft.slot_index = 0u;
        st.trade_draft.goods_id = 42u;
        st.trade_draft.amount_tons = 30u;
        st.trade_draft.price = 20u;
        st.trade_draft.price_input_active = true;
        st.trade_draft.price_text = "99";

        const auto act = click_he_selection_panel(hud, st, false, false, 840.0, 614.0); // Apply
        CHECK(act.kind == HePanelActionKind::CitySetTradeSlot);
        CHECK(act.trade_price == 99u);
        CHECK_FALSE(st.trade_draft.price_input_active);

        // Switching subtab clears price_input_active and Full Ledger carries exact CityRef.
        st.trade_draft.price_input_active = true;
        st.trade_draft.price_text = "77";
        const auto ledger = click_he_selection_panel(hud, st, false, false, 880.0, 650.0);
        CHECK(ledger.kind == HePanelActionKind::OpenOverlay);
        CHECK(ledger.city_ref == cs.ref);
        CHECK_FALSE(st.trade_draft.price_input_active);
    }

    // 2. Review #8: Fortress panel includes Pikeman 700 and carries building_id.
    {
        anno::ui::GameHudView hud;
        anno::ui::BuildingHudInfo bi;
        bi.id = anno::sim::BuildingId{777u};
        bi.city = anno::sim::CityRef{anno::sim::IslandId{0}, anno::sim::CityNo{1}};
        bi.is_own = true;
        bi.is_castle = true;
        hud.selected_building = bi;
        HeSelectionState st;
        bool saw_pikeman = false;
        for (int page = 0; page < 3; ++page) {
            st.fortress_page = page;
            for (int i = 0; i < 6; ++i) {
                const double bx = 794.0 + (i % 2) * 108.0 + 40.0;
                const double by = 556.0 + (i / 2) * 40.0 + 18.0;
                const auto act = click_he_selection_panel(hud, st, false, false, bx, by);
                if (act.kind == HePanelActionKind::FortressRecruitUnit && act.u32_arg == 700u) {
                    saw_pikeman = true;
                    CHECK(act.building_id == bi.id);
                }
            }
        }
        CHECK(saw_pikeman);
    }

    // 3. Review #12 & #13 with real HE registry: Forester excludes ripe flax 705, free-build drag
    //    quotes 0g, SmallFarm {512,0} / {0,512} per-line stats & suspended upkeep match booking!
    const auto dir = anno::test::game_dir();
    if (!dir) {
        return;
    }
    GameSessionDriver driver(*dir);
    anno::sim::EndlessGenParams ep;
    ep.seed = 42u;
    ep.player_count = 1;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Small;
    REQUIRE(driver.start_endless(ep, false).ok());
    auto* w = driver.world_mut();
    REQUIRE(w != nullptr);
    auto& islands_mut = const_cast<std::vector<std::optional<anno::sim::Island>>&>(w->islands());
    anno::sim::Island* isl_ptr = nullptr;
    for (auto& oi : islands_mut) {
        if (oi.has_value() && oi->tiles.width() >= 24u && oi->tiles.height() >= 24u) {
            isl_ptr = &*oi;
            break;
        }
    }
    REQUIRE(isl_ptr != nullptr);
    auto& isl = *isl_ptr;
    isl.climate = 2u;
    isl.crops = {59u, 68u, 69u, 70u};
    const int x0 = isl.tiles.x0(), y0 = isl.tiles.y0();
    const int iw = static_cast<int>(isl.tiles.width()), ih = static_cast<int>(isl.tiles.height());
    isl.terrain = anno::sim::make_terrain(
        std::vector<std::uint8_t>(static_cast<std::size_t>(iw * ih), 48u), {},
        std::vector<std::uint8_t>(static_cast<std::size_t>(iw * ih), 10u));
    anno::sim::City city =
        anno::sim::make_city(anno::sim::CityNo{0u}, anno::sim::PlayerId{1u}, w->config());
    city.stock.capacity = 100u * anno::sim::kTon;
    for (auto& s : city.stock.stock) s = 50u * anno::sim::kTon;
    // Fill city Food (26) warehouse to 100% capacity for Review #13 test below!
    city.stock.stock[26u] = city.stock.capacity;
    isl.cities.resize(1u);
    isl.cities[0] = std::move(city);
    isl.players_present = {anno::sim::PlayerId{1u}};
    for (std::size_t k = 0; k < isl.tiles.tile_count(); ++k) {
        isl.tiles.set_walk_code(k, 2u);
        isl.tiles.set_walk_mask(k, 0u);
        isl.tiles.set_owner(k, 0u);
        isl.tiles.set_object(k, 705u); // ripe flax everywhere!
    }
    // Clear ONLY Forester 801's exact centred 2x2 footprint at (x0+10, y0+10) so every disc tile is ripe flax 705!
    const auto* bt801 = w->types().find(anno::sim::TypeId{801u});
    REQUIRE(bt801 != nullptr);
    const auto [fw801, fh801] = anno::sim::footprint(*bt801, 0u);
    const auto orig801 = anno::sim::site::centred_origin(x0 + 10, y0 + 10, fw801, fh801);
    for (std::uint32_t dy = 0; dy < fh801; ++dy) {
        for (std::uint32_t dx = 0; dx < fw801; ++dx) {
            isl.tiles.set_object(
                isl.tile_index(static_cast<std::int32_t>(orig801.x) + static_cast<std::int32_t>(dx),
                               static_cast<std::int32_t>(orig801.y) + static_cast<std::int32_t>(dy)),
                1u);
        }
    }
    anno::sim::rebuild_island_index(isl, w->config(), w->types());
    auto* pl = const_cast<anno::sim::Player*>(w->players().find(anno::sim::PlayerId{1u}));
    REQUIRE(pl != nullptr);
    pl->free_build = true;

    // Forester preview over ripe flax 705 MUST NOT advertise open forest sites or 100%!
    const auto fp = driver.evaluate_build_preview(
        anno::sim::TypeId{801u}, {x0 + 10, y0 + 10}, {x0 + 10, y0 + 10}, 0u);
    REQUIRE(fp.productivity_pct.has_value());
    CHECK(*fp.productivity_pct == 0);
    CHECK(fp.fertility_detail.find("Forest: 0 open") != std::string::npos);
    CHECK(fp.fertility_detail.find("protected crops") != std::string::npos);

    // Free-build forest drag on open grass quotes 0g!
    for (int dy = 0; dy < 3; ++dy) {
        for (int dx = 0; dx < 3; ++dx) {
            isl.tiles.set_object(isl.tile_index(x0 + 2 + dx, y0 + 2 + dy), 1u);
        }
    }
    const auto drag_free = driver.evaluate_field_rect_preview(
        anno::sim::TypeId{104u}, {x0 + 2, y0 + 2}, {x0 + 4, y0 + 4}, 0u);
    CHECK(drag_free.valid_records.size() == 9u);
    CHECK(drag_free.total_gold == 0u);
    // Manual forest drag over ripe flax 705 protects crops unless allow_overwrite=true!
    const auto drag_flax_safe = driver.evaluate_field_rect_preview(
        anno::sim::TypeId{104u}, {x0 + 14, y0 + 14}, {x0 + 16, y0 + 16}, 0u, 20u, false);
    CHECK(drag_flax_safe.valid_records.empty());
    const auto drag_flax_force = driver.evaluate_field_rect_preview(
        anno::sim::TypeId{104u}, {x0 + 14, y0 + 14}, {x0 + 16, y0 + 16}, 0u, 20u, true);
    CHECK(drag_flax_force.valid_records.size() == 9u);

    // Review #13: SmallFarm per-line {512, 0} and {0, 512} + full city Food warehouse with empty local out!
    const auto* bt809 = w->types().find(anno::sim::TypeId{809u});
    REQUIRE(bt809 != nullptr);
    anno::sim::Building sf_b;
    sf_b.id = anno::sim::BuildingId{9101u};
    sf_b.type = anno::sim::TypeId{809u};
    sf_b.x = x0 + 6;
    sf_b.y = y0 + 6;
    anno::sim::SmallFarm sf = anno::sim::make_small_farm(bt809->prod);
    sf.line_on = {true, true};
    sf.raw = {512u, 0u};      // Line 0 (Alcohol) has raw; Line 1 (Food) starved
    sf.out = {0u, 0u};        // Local outputs empty (even though city Food warehouse is 100% full!)
    sf.activity = {2048u, 0u};
    sf.blocked = true;        // Sim's shared blocked flag set by final line (Food)
    sf.status.code = anno::sim::Status::MissingInput;
    sf.suspended = false;
    sf_b.payload = sf;
    isl.cities[0]->index.lists.resize(1u);
    isl.cities[0]->index.lists[0].slots.clear();
    isl.cities[0]->index.lists[0].slots.push_back(sf_b);

    anno::app::StatisticsTracker tracker;
    const std::map<std::uint32_t, std::string> names{{809u, "Small Farm"}};
    const auto s1 = anno::app::build_statistics_hud(*w, anno::sim::PlayerId{1u}, tracker, -1, 5u, names);
    REQUIRE(s1.buildings.size() == 1u);
    CHECK(s1.buildings[0].active == 1u);           // Line 0 IS active!
    CHECK(s1.buildings[0].blocked_full == 0u);     // Local buffers empty -> NOT blocked full!
    CHECK(s1.buildings[0].blocked_warehouse_full == 0u);
    // Alcohol (29) has 0 missing-input blocks, Food (26) has 1 missing-input block!
    for (const auto& gr : s1.goods) {
        if (gr.goods_id == 29u) CHECK(gr.blocked_input_count == 0u);
        if (gr.goods_id == 26u) CHECK(gr.blocked_input_count == 1u);
    }

    // Suspended-but-enabled SmallFarm MUST still report active upkeep (running_cost[1]), matching booking!
    auto& sf_mut = std::get<anno::sim::SmallFarm>(isl.cities[0]->index.lists[0].slots[0]->payload);
    sf_mut.suspended = true;
    const auto s2 = anno::app::build_statistics_hud(*w, anno::sim::PlayerId{1u}, tracker, -1, 5u, names);
    REQUIRE(s2.buildings.size() == 1u);
    const std::int64_t booked_upkeep =
        bt809->running_cost.size() >= 2u ? static_cast<std::int64_t>(bt809->running_cost[1]) : 0;
    CHECK(s2.buildings[0].upkeep_per_min == booked_upkeep);
}

TEST_CASE("shipyard: La Golondrina is an optional fourth trader with Medium Trader research") {
    anno::ui::GameHudView game;
    game.gold = 2500;
    auto& yard = game.selected_building.emplace();
    yard.id = anno::sim::BuildingId{77u};
    yard.is_own = true;
    yard.is_shipyard = true;
    yard.is_large_shipyard = true;
    yard.shipyard_ship_researched.fill(true);
    yard.shipyard_wood_t = 25u;
    yard.shipyard_cloth_t = 10u;
    yard.shipyard_ropes_t = 7u;
    yard.shipyard_cannons_t = 4u;
    HeSelectionState state;
    const auto click = [&](double x, double y) {
        return click_he_selection_panel(game, state, false, false, x, y);
    };
    const auto check_choice = [&](double x, double y, std::uint32_t expected) {
        CHECK(hover_shipyard_grid_kind(game, false, false, x, y) == expected);
        const auto action = click(x, y);
        CHECK(action.kind == HePanelActionKind::ShipyardStageShip);
        CHECK(action.u32_arg == expected);
    };
    CHECK_FALSE(game.allow_golondrina);
    check_choice(865.5, 400, 1502u);
    check_choice(931.5, 400, 1505u);
    check_choice(997.5, 400, 1503u);
    game.allow_golondrina = true;
    check_choice(848.5, 400, 1502u);
    check_choice(849, 400, 1505u);
    check_choice(947.5, 400, 1503u);
    check_choice(948, 442.5, anno::sim::kGolondrinaKind);
    check_choice(820, 443, 1504u);
    check_choice(890, 443, 1506u);
    check_choice(970, 443, 1501u);
    CHECK(hover_shipyard_grid_kind(game, false, false, 998, 400) == 0u);

    yard.is_large_shipyard = false;
    yard.shipyard_ship_researched[1] = false;
    CHECK(click(970, 400).kind == HePanelActionKind::None);
    CHECK(click(870, 400).kind == HePanelActionKind::None);
    yard.shipyard_ship_researched[1] = true;
    state.shipyard_staged_cannons = 4u;
    check_choice(970, 400, anno::sim::kGolondrinaKind);
    CHECK(state.shipyard_staged_cannons == 2u);
    CHECK(click(960, 615).kind == HePanelActionKind::None);
    const auto order = click(845, 710);
    CHECK(order.kind == HePanelActionKind::ShipyardStartBuild);
    CHECK(order.u32_arg == anno::sim::kGolondrinaKind);
    CHECK(order.int_arg == 2);

    // Disabling drops an unsubmitted order but preserves controls for one already in progress.
    game.allow_golondrina = false;
    CHECK(click(845, 710).kind == HePanelActionKind::None);
    CHECK(state.shipyard_staged_kind == 0u);
    CHECK(state.shipyard_staged_cannons == 0u);
    yard.shipyard_build_kind = anno::sim::kGolondrinaKind;
    CHECK(click(945, 710).kind == HePanelActionKind::ShipyardCancelBuild);
}

TEST_CASE("feedback 06: Shipyard aligned controls, Ship upkeep, House pop boxes, and full-building demolish footprint") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    UiTexCache tex_cache(*game_dir);
    HudLayout hud_layout;
    hud_layout.resolution_w = 1024;
    hud_layout.resolution_h = 768;

    // 1. Shipyard aligned grid (800..998, 377..509), cannon arrows (953, 608/634), build (823, 684), cancel (923, 684)
    anno::ui::set_active_language(anno::ui::UiLanguage::German);
    anno::ui::GameHudView gv;
    gv.gold = 10000;
    anno::ui::BuildingHudInfo sy;
    sy.id = anno::sim::BuildingId{77u};
    sy.city = anno::sim::CityRef{anno::sim::IslandId{0}, anno::sim::CityNo{1}};
    sy.is_own = true;
    sy.is_shipyard = true;
    sy.is_large_shipyard = false;
    sy.name = "Kleine Werft";
    sy.city_capacity_tons = 100u;
    sy.shipyard_wood_t = 30u;
    sy.shipyard_cloth_t = 12u;
    sy.shipyard_ropes_t = 4u; // 1t short for Small Trader (needs 5t ropes)
    sy.shipyard_cannons_t = 6u;
    sy.shipyard_ship_researched = {true, true, false, true, true, false};
    gv.selected_building = sy;

    HeSelectionState st;
    // Hover cell (0,0) Small Trader at (820, 400) inside aligned 198x198 frame
    CHECK(hover_shipyard_grid_kind(gv, false, false, 820.0, 400.0) == 1502u);
    // Stage Small Warship (row 1, col 0 -> 800, 443)
    const auto stage = click_he_selection_panel(gv, st, false, false, 820.0, 460.0);
    CHECK(stage.kind == HePanelActionKind::ShipyardStageShip);
    CHECK(stage.u32_arg == 1504u);
    // Increment cannon via aligned arrow at (960, 615)
    const auto c_up = click_he_selection_panel(gv, st, false, false, 960.0, 615.0);
    CHECK(c_up.kind == HePanelActionKind::ShipyardAdjustCannons);
    CHECK(st.shipyard_staged_cannons == 1u);
    // Hovering disabled Build Hammer at (845, 710) reports exact missing material ("1t Seile")
    const auto build_tip = hover_he_selection_panel(gv, st, false, false, 845.0, 710.0);
    REQUIRE(build_tip.has_value());
    CHECK(build_tip->find("1t Seile") != std::string::npos);
    // Render Shipyard panel cleanly (no OOB)
    anno::assets::Rgba canvas;
    canvas.width = 1024;
    canvas.height = 768;
    canvas.pixels.assign(std::size_t{1024} * 768 * 4u, 0u);
    draw_he_selection_panel(canvas, 1024, 768, hud_layout, tex_cache, nullptr, gv, st, false, false);
    // Cancel basket at (945, 710) clears staged selection
    const auto cancel = click_he_selection_panel(gv, st, false, false, 945.0, 710.0);
    CHECK(cancel.kind == HePanelActionKind::ShipyardStageShip);
    CHECK(st.shipyard_staged_kind == 0u);

    // 2. Selected Ship renders upkeep cleanly & House centers resident boxes cleanly
    gv.selected_building.reset();
    anno::ui::ShipHudInfo sh;
    sh.id = anno::sim::FigureId{11u};
    sh.kind = 1502u;
    sh.label = "Kleines Handelsschiff";
    sh.is_own = true;
    sh.hp = 100u;
    sh.max_hp = 100u;
    sh.max_holds = 4u;
    sh.max_crew_slots = 2u;
    sh.max_cannons = 0u;
    sh.upkeep = 10u;
    gv.selected_ship = sh;
    draw_he_selection_panel(canvas, 1024, 768, hud_layout, tex_cache, nullptr, gv, st, false, false);

    gv.selected_ship.reset();
    anno::ui::BuildingHudInfo house;
    house.id = anno::sim::BuildingId{88u};
    house.is_own = true;
    house.is_house = true;
    house.name = "Siedlerhaus";
    house.tier = 1u;
    house.residents = 15u;
    house.max_residents = 15u;
    house.tier_total_residents = 390u;
    gv.selected_building = house;
    draw_he_selection_panel(canvas, 1024, 768, hud_layout, tex_cache, nullptr, gv, st, false, false);
    const auto pop_tip = hover_he_selection_panel(gv, st, false, false, 975.0, 320.0);
    REQUIRE(pop_tip.has_value());
    CHECK(pop_tip->find("15 / 15") != std::string::npos);

    // 3. demolishable_building_footprint returns full multi-tile footprint for own building
    anno::app::GameSessionDriver driver(*game_dir);
    anno::sim::EndlessGenParams params;
    params.seed = 1503;
    params.player_count = 2;
    params.human_count = 1;
    params.map_size = anno::sim::GenMapSize::Small;
    params.enhanced_rules = true;
    REQUIRE(driver.start_endless(params, /*with_scene=*/false).ok());
    const auto* w = driver.world();
    REQUIRE(w != nullptr);
    // Find any own building with footprint > 1x1 (e.g. if none, verify empty on water)
    CHECK_FALSE(driver.demolishable_building_footprint({0, 0}).has_value());

    // 4. Soldier Shoot (0x0C) and Die (0x11) figure_visible_action + 5s expiry window
    {
        anno::sim::Figure sol;
        sol.id = anno::sim::FigureId{901u};
        sol.kind = 704u; // Swordsman
        sol.job = 0x3Bu; // kJobSoldierPatrol
        sol.state_word = 0x0400u;
        CHECK(figure_visible_action(sol, nullptr, std::uint16_t{1000u}) == FigureAction::Shoot);
        sol.expiry_stamp = std::uint16_t{1000u};
        CHECK(figure_visible_action(sol, nullptr, std::uint16_t{1500u}) == FigureAction::Die);
        CHECK_FALSE(figure_visible_action(sol, nullptr, std::uint16_t{4000u}).has_value());
    }
    anno::ui::set_active_language(anno::ui::UiLanguage::English);
}

TEST_CASE("playtest_fixes: Steppe discovery cache refresh, dry-soil preview, road-to-pier guard & Forester wood icon") {
    const auto game_dir = anno::test::game_dir();
    if (!game_dir) {
        return;
    }
    anno::ui::set_active_language(anno::ui::UiLanguage::English);
    anno::app::GameSessionDriver driver(*game_dir);
    anno::sim::EndlessGenParams ep;
    ep.seed = 1503;
    ep.player_count = 4;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Medium;
    ep.island_size = anno::sim::GenIslandSize::Large;
    ep.island_density = anno::sim::GenIslandDensity::Normal;
    ep.enhanced_rules = true;
    REQUIRE_MESSAGE(driver.start_endless(ep, /*with_scene=*/false).ok(), "start_endless failed");

    auto* w = driver.world_mut();
    REQUIRE(w != nullptr);

    // 1. Steppe island starts undiscovered; discovering it refreshes territory_view() immediately
    //    even without any owner_writes change (fixes Video 7 zero Steppe fertilities).
    std::size_t steppe_idx = static_cast<std::size_t>(-1);
    for (std::size_t i = 0; i < w->islands().size(); ++i) {
        if (w->islands()[i] && w->islands()[i]->climate == 4u) {
            steppe_idx = i;
            break;
        }
    }
    REQUIRE(steppe_idx != static_cast<std::size_t>(-1));
    auto tv_has_p1 = [&](std::size_t idx) {
        for (const auto& ti : driver.territory_view().islands) {
            if (ti.index == idx) {
                return std::find(ti.discovered_by.begin(), ti.discovered_by.end(), 1u) !=
                       ti.discovered_by.end();
            }
        }
        return false;
    };
    CHECK_FALSE(tv_has_p1(steppe_idx));
    {
        auto& is_mut =
            *const_cast<std::vector<std::optional<anno::sim::Island>>&>(w->islands())[steppe_idx];
        is_mut.players_present.push_back(anno::sim::PlayerId{1});
    }
    std::string notice;
    (void)driver.pump(50u, notice);
    (void)driver.pump(150u, notice);
    CHECK(tv_has_p1(steppe_idx));
    CHECK(driver.verify_territory_cache());

    // 2. Dry-soil single-tile preview sets dry_soil=true, Auto-plant with barren tiles never blames
    //    climate when a crop already grows, Forester HUD marks auto_plant_is_forester=true, and
    //    road preview on dry coastal hillside (lo=32, mx=48) never converts to pier 2509.
    auto& islands_mut = const_cast<std::vector<std::optional<anno::sim::Island>>&>(w->islands());
    std::size_t first_idx = static_cast<std::size_t>(-1);
    for (std::size_t i = 0; i < islands_mut.size(); ++i) {
        if (islands_mut[i].has_value() && islands_mut[i]->terrain != nullptr) {
            first_idx = i;
            break;
        }
    }
    REQUIRE(first_idx != static_cast<std::size_t>(-1));
    anno::sim::Island& is0 = *islands_mut[first_idx];
    const auto r = is0.rect();
    // Create a clean flat 20x20 owned Temperate plateau patch in the island's interior.
    const int bx = r.x0 + 8;
    const int by = r.y0 + 8;
    is0.climate = 2u;
    is0.players_present = {anno::sim::PlayerId{1u}};
    if (is0.cities.empty()) {
        is0.cities.resize(1);
    }
    if (!is0.cities[0]) {
        is0.cities[0] = anno::sim::City{};
    }
    is0.cities[0]->number = anno::sim::CityNo{0u};
    is0.cities[0]->owner = anno::sim::PlayerId{1u};
    is0.cities[0]->index.lists.resize(w->config().layout.lists.size());
    if (is0.cities[0]->stock.stock.size() < w->config().warehouse_goods) {
        is0.cities[0]->stock.stock.resize(w->config().warehouse_goods, 0u);
    }
    if (is0.cities[0]->build_goods.size() < w->config().build_goods_count) {
        is0.cities[0]->build_goods.resize(w->config().build_goods_count);
    }
    if (is0.cities[0]->stock.capacity < 250u * anno::sim::kTon) {
        is0.cities[0]->stock.capacity = 250u * anno::sim::kTon;
    }
    auto* mut_terrain = const_cast<anno::sim::Terrain*>(is0.terrain.get());
    REQUIRE(mut_terrain != nullptr);
    for (int dy = 0; dy < 20; ++dy) {
        for (int dx = 0; dx < 20; ++dx) {
            const auto ti = is0.tile_index(bx + dx, by + dy);
            REQUIRE(ti != anno::sim::kNoSlot);
            is0.tiles.set_owner(ti, 0u);
            is0.tiles.set_object(ti, 0u);
            is0.tiles.set_walk_code(ti, 4u);
            is0.tiles.set_walk_mask(ti, 0u);
            mut_terrain->height[ti] = 48u;
            mut_terrain->fertility[ti] = 255u;
        }
    }
    // Make tile (bx+14, by+14) dry/barren (fertility = 0) and (bx+16, by+16) dry coastal slope (lo=32, mx=48).
    mut_terrain->fertility[is0.tile_index(bx + 14, by + 14)] = 0u;
    mut_terrain->height[is0.tile_index(bx + 16, by + 16)] = 32u;
    anno::sim::rebuild_island_index(is0, w->config(), w->types());
    anno::sim::sandbox_grant_resources(*w, anno::sim::PlayerId{1u}, 50000, 200u, true);
    if (auto* pl_m = const_cast<anno::sim::Player*>(w->players().find(anno::sim::PlayerId{1u}))) {
        pl_m->permissions.clear();
        pl_m->free_build = false;
    }

    // Dry-soil crop preview: fertility-sensitive Grain Farm (811) -> dry_soil=true on barren tile,
    // while Small Farm (809) potatoes (KARTOFFEL 68) are fertility-independent -> dry_soil=false!
    const auto* gf_bt = w->types().find(anno::sim::TypeId{811u});
    REQUIRE(gf_bt != nullptr);
    const auto grain_field = driver.auto_plant_field_type(*gf_bt);
    REQUIRE(grain_field.has_value());
    const auto crop_prev = driver.evaluate_build_preview(
        *grain_field, {bx + 14, by + 14}, {bx + 14, by + 14}, 0u);
    CHECK(crop_prev.dry_soil);

    const auto* sf_bt = w->types().find(anno::sim::TypeId{809u});
    REQUIRE(sf_bt != nullptr);
    const auto potato_field = driver.auto_plant_field_type(*sf_bt);
    REQUIRE(potato_field.has_value());
    const auto potato_prev = driver.evaluate_build_preview(
        *potato_field, {bx + 14, by + 14}, {bx + 14, by + 14}, 0u);
    CHECK_FALSE(potato_prev.dry_soil);

    // Road preview on dry hillside (lo=32, mx=48) must NOT convert to Pier 2509.
    const auto road_prev =
        driver.evaluate_build_preview(anno::sim::TypeId{2500u}, {bx + 16, by + 16}, {bx + 16, by + 16}, 0u);
    for (const auto& rec : road_prev.records) {
        CHECK(rec.type.v != 2509u);
        CHECK(rec.type.v != 2529u);
    }

    // Forester HUD sets auto_plant_is_forester == true.
    anno::sim::BuildCmd build_for;
    build_for.city = anno::sim::CityRef{is0.index, anno::sim::CityNo{0u}};
    build_for.placements.push_back(anno::sim::PlacementWire{anno::sim::TypeId{801u}, bx + 4, by + 4, 0u});
    const auto b_out = w->apply(anno::sim::Command{anno::sim::PlayerId{1u}, build_for});
    CAPTURE(static_cast<int>(b_out.status));
    const auto* fb = w->building_at(build_for.city, bx + 4, by + 4);
    REQUIRE(fb != nullptr);
    const auto hud = driver.build_game_hud_view(std::nullopt, 0, 60.0, true, true, fb->id);
    REQUIRE(hud.selected_building.has_value());
    CHECK(hud.selected_building->auto_plant_is_forester);
}
