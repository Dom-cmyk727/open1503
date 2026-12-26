// ROADS-3 / UI-ROADS-1 unit tests: variant deck determinism + preview/commit parity,
// road_variant_id property 0x32 (HEAD[11]) against synthetic and original Anlagen.dat data,
// plan_road_ghost prefix/blink/refusal logic, and DevInput/DevTool L-drag & cap behaviour.
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include <doctest/doctest.h>

#include <anno/app/dev_input.hpp>
#include <anno/app/dev_tool.hpp>
#include <anno/app/figure_layer.hpp>
#include <anno/app/mp_play_driver.hpp>
#include <anno/app/road_drag_ui.hpp>
#include <anno/sim/extension_context.hpp>
#include <anno/sim/road_drag.hpp>
#include <anno/sim/terrain_view.hpp>
#include <anno/sim/types.hpp>
#include <anno/sim_load/original_registry.hpp>
#include <anno/test/game_dir.hpp>

namespace app = anno::app;
namespace sim = anno::sim;

namespace {

sim::BuildingType make_road_type(sim::TypeId id, std::uint8_t head11 = 0) {
    sim::BuildingType t;
    t.id = id;
    t.prodtype = 193; // STRASSE
    t.flags_word = 0x4186;
    t.width = 1;
    t.height = 1;
    t.cost_gold = 5;
    t.head_raw.assign(56, 0);
    t.head_raw[11] = head11;
    t.head_raw[0x2f] = 0;
    t.head_raw[0x30] = 3;
    return t;
}

std::shared_ptr<const sim::TypeRegistry> variant_registry() {
    sim::TypeRegistry::Builder b;
    // Arbitrary non-2520 ids proving data-driven behavior via is_land_road + HEAD[11]:
    // base id 4100, count=4, step=2 -> 0x84 (step=(0x84>>6)=2, count=4).
    const std::uint8_t head11 = static_cast<std::uint8_t>((2U << 6) | 4U);
    b.add(make_road_type(sim::TypeId{4100}, head11));
    b.add(make_road_type(sim::TypeId{4102}, 0));
    b.add(make_road_type(sim::TypeId{4104}, 0));
    b.add(make_road_type(sim::TypeId{4106}, 0));

    sim::BuildingType house;
    house.id = sim::TypeId{9001};
    house.prodtype = 97;
    house.flags_word = 0x0084;
    house.width = 2;
    house.height = 2;
    b.add(house);

    auto res = b.build();
    REQUIRE_MESSAGE(res.ok(), (res.ok() ? std::string() : res.error()));
    return res.value();
}

} // namespace

TEST_CASE("road_variant_id: property 0x32 (HEAD byte 11) count & step on synthetic registry") {
    const auto reg = variant_registry();
    CHECK(app::road_variant_id(*reg, sim::TypeId{4100}, 0).v == 4100);
    CHECK(app::road_variant_id(*reg, sim::TypeId{4100}, 1).v == 4102);
    CHECK(app::road_variant_id(*reg, sim::TypeId{4100}, 2).v == 4104);
    CHECK(app::road_variant_id(*reg, sim::TypeId{4100}, 3).v == 4106);
    CHECK(app::road_variant_id(*reg, sim::TypeId{4100}, 4).v == 4100);
    // Single-variant type falls back cleanly to base id.
    CHECK(app::road_variant_id(*reg, sim::TypeId{4102}, 3).v == 4102);
}

TEST_CASE("road_variant_id: original Anlagen.dat 2520 (5 variants) and 2500 (4 variants)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const auto reg =
        anno::sim_load::load_original_registry(*dir, anno::sim_load::FigureEntries::Required);
    REQUIRE_MESSAGE(reg.types != nullptr, reg.error);
    for (std::uint8_t b = 0; b < 10; ++b) {
        CHECK(app::road_variant_id(*reg.types, sim::TypeId{2520}, b).v == 2520U + (b % 5U));
        CHECK(app::road_variant_id(*reg.types, sim::TypeId{2500}, b).v == 2500U + (b % 4U));
    }
}

TEST_CASE("RoadVariantDeck: deterministic per-index caching and post-commit reroll") {
    const auto reg = variant_registry();
    app::RoadVariantDeck deck;
    std::vector<sim::TypeId> first;
    for (std::size_t i = 0; i < 8; ++i) {
        first.push_back(deck.variant_for(*reg, sim::TypeId{4100}, i));
    }
    // Re-evaluating the same drag indices yields the exact same sequence.
    for (std::size_t i = 0; i < 8; ++i) {
        CHECK(deck.variant_for(*reg, sim::TypeId{4100}, i) == first[i]);
    }
    CHECK(deck.generation() == 0);
    deck.reroll();
    CHECK(deck.generation() == 1);
    bool any_diff = false;
    for (std::size_t i = 0; i < 8; ++i) {
        if (deck.variant_for(*reg, sim::TypeId{4100}, i) != first[i]) {
            any_diff = true;
        }
    }
    CHECK(any_diff);
}

TEST_CASE(
    "plan_road_ghost: valid prefix, unaffordable tail blink, refusal box, never radius/fert") {
    using app::GhostState;
    // Pending keeps previous state.
    const auto p0 = app::plan_road_ghost({true, false, 5, std::nullopt, GhostState::Hidden, false});
    CHECK(p0.state == GhostState::Hidden);
    CHECK_FALSE(p0.draw_refusal_box);
    CHECK_FALSE(p0.draw_radius);
    CHECK_FALSE(p0.draw_fertility);

    // Chrome hides immediately even with a valid verdict.
    const auto p_chrome = app::plan_road_ghost(
        {true, true, 5, sim::RoadPathCheck{5, 5, sim::Reject::None}, GhostState::Valid, false});
    CHECK(p_chrome.state == GhostState::Hidden);
    CHECK(p_chrome.draw_count == 0);
    CHECK_FALSE(p_chrome.draw_refusal_box);

    // Refused (valid_prefix == 0) -> Refused + refusal box only, zero sprites.
    const auto p_ref =
        app::plan_road_ghost({true, false, 5, sim::RoadPathCheck{0, 0, sim::Reject::Occupied},
                              GhostState::Valid, false});
    CHECK(p_ref.state == GhostState::Refused);
    CHECK(p_ref.draw_count == 0);
    CHECK(p_ref.draw_refusal_box);
    CHECK_FALSE(p_ref.draw_radius);
    CHECK_FALSE(p_ref.draw_fertility);

    // Partially affordable: phase 0 draws all valid_count; phase 1 draws only affordable_count.
    const sim::RoadPathCheck check{7, 4, sim::Reject::CannotAfford};
    const auto p_u0 = app::plan_road_ghost({true, false, 7, check, GhostState::Hidden, false});
    CHECK(p_u0.state == GhostState::Unaffordable);
    CHECK(p_u0.valid_count == 7);
    CHECK(p_u0.affordable_count == 4);
    CHECK(p_u0.draw_count == 7);
    CHECK_FALSE(p_u0.draw_refusal_box);

    const auto p_u1 = app::plan_road_ghost({true, false, 7, check, GhostState::Unaffordable, true});
    CHECK(p_u1.state == GhostState::Unaffordable);
    CHECK(p_u1.draw_count == 4);
    CHECK_FALSE(p_u1.draw_refusal_box);

    // All valid & affordable: never draws refusal box, radius, or fertility regardless of blink.
    const auto p_ok = app::plan_road_ghost(
        {true, false, 7, sim::RoadPathCheck{7, 7, sim::Reject::None}, GhostState::Hidden, true});
    CHECK(p_ok.state == GhostState::Valid);
    CHECK(p_ok.draw_count == 7);
    CHECK_FALSE(p_ok.draw_refusal_box);
    CHECK_FALSE(p_ok.draw_radius);
    CHECK_FALSE(p_ok.draw_fertility);
}

TEST_CASE("DevInput road L-drag: data-driven, L-path, cap, preview==commit, stays armed") {
    const auto reg = variant_registry();
    const sim::TypeId road_id{4100};
    const sim::TypeId house_id{9001};
    sim::RoadRules rr;
    rr.enabled = 1;
    rr.drag_cap = 10;
    app::DevInput input(reg, {house_id, road_id}, sim::CityRef{sim::IslandId{0}, sim::CityNo{0}},
                        sim::PlayerId{1}, rr);
    CHECK(input.arm(road_id));
    CHECK(input.land_road_selected());
    CHECK(input.road_drag_active());

    // Hover before press gives 1-tile preview.
    const auto single = input.road_preview_placements({10, 20});
    REQUIRE(single.size() == 1);
    CHECK(single[0].x == 10);
    CHECK(single[0].y == 20);

    // Tie drag (|dx| == |dy| == 2): y first, 5 tiles; preview variants match commit variants.
    CHECK(input.handle({app::DevEvent::Kind::Press, {10, 20}}).empty());
    CHECK(input.handle({app::DevEvent::Kind::Move, {12, 22}}).empty());
    const auto preview = input.road_preview_placements({12, 22});
    REQUIRE(preview.size() == 5);
    CHECK(sim::TileXY{preview[0].x, preview[0].y} == sim::TileXY{10, 20});
    CHECK(sim::TileXY{preview[1].x, preview[1].y} == sim::TileXY{10, 21});
    CHECK(sim::TileXY{preview[2].x, preview[2].y} == sim::TileXY{10, 22});
    CHECK(sim::TileXY{preview[3].x, preview[3].y} == sim::TileXY{11, 22});
    CHECK(sim::TileXY{preview[4].x, preview[4].y} == sim::TileXY{12, 22});

    const auto cmds = input.handle({app::DevEvent::Kind::Release, {12, 22}});
    REQUIRE(cmds.size() == 1);
    const auto& build = std::get<sim::BuildCmd>(cmds[0].body);
    REQUIRE(build.placements.size() == preview.size());
    for (std::size_t i = 0; i < preview.size(); ++i) {
        CHECK(build.placements[i] == preview[i]);
    }
    CHECK(input.selected() == road_id); // stays armed
    CHECK(input.variant_generation() == 1);

    // Custom cap = 10 cuts a 21-tile drag to 10 tiles cleanly without local refusal.
    CHECK(input.handle({app::DevEvent::Kind::Press, {10, 20}}).empty());
    const auto capped = input.road_preview_placements({30, 20});
    CHECK(capped.size() == 10);
    const auto cmds_cap = input.handle({app::DevEvent::Kind::Release, {30, 20}});
    REQUIRE(cmds_cap.size() == 1);
    CHECK(std::get<sim::BuildCmd>(cmds_cap[0].body).placements.size() == 10);
}

TEST_CASE("field_drag_rect: 2D square/rectangle drag, reverse drag, and max_side clamping") {
    const auto single = app::field_drag_rect({10, 20}, {10, 20});
    CHECK(single.x0 == 10);
    CHECK(single.y0 == 20);
    CHECK(single.w == 1);
    CHECK(single.h == 1);
    REQUIRE(single.tiles.size() == 1);
    CHECK(single.tiles[0] == sim::TileXY{10, 20});

    // Reverse drag (end < start on both axes) builds exact 3x2 rectangle in painter's order.
    const auto rev = app::field_drag_rect({12, 21}, {10, 20});
    CHECK(rev.x0 == 10);
    CHECK(rev.y0 == 20);
    CHECK(rev.w == 3);
    CHECK(rev.h == 2);
    REQUIRE(rev.tiles.size() == 6);
    CHECK(rev.tiles.front() == sim::TileXY{10, 20});
    CHECK(rev.tiles.back() == sim::TileXY{12, 21});

    // Clamping to max_side = 5 keeps start anchored and limits extent to 5x5.
    const auto clamped = app::field_drag_rect({10, 10}, {50, -30}, 5);
    CHECK(clamped.x0 == 10);
    CHECK(clamped.y0 == 6);
    CHECK(clamped.w == 5);
    CHECK(clamped.h == 5);
    CHECK(clamped.tiles.size() == 25);
}

TEST_CASE("FigureLayer: position interpolation and Start/empty-ToHome roof-flicker filtering") {
    const auto mid = app::interpolated_figure_pos({10.0f, 20.0f}, {11.0f, 21.0f}, 0.5f);
    CHECK(mid.first == doctest::Approx(10.5f));
    CHECK(mid.second == doctest::Approx(20.5f));
    // Clamp alpha outside [0, 1] and snap across teleports (> 2 tiles).
    const auto clamped = app::interpolated_figure_pos({10.0f, 20.0f}, {11.0f, 20.0f}, 2.5f);
    CHECK(clamped.first == doctest::Approx(11.0f));
    const auto snap = app::interpolated_figure_pos({10.0f, 20.0f}, {15.0f, 20.0f}, 0.25f);
    CHECK(snap.first == doctest::Approx(15.0f));
    CHECK(snap.second == doctest::Approx(20.0f));

    // Verify figure_visible_action hides idle Start / empty-route ToHome workers, shows active ones.
    auto make_fig = [&](std::uint32_t id, std::uint32_t job) {
        sim::Figure f;
        f.id = sim::FigureId{id};
        f.kind = 210u;
        f.owner = sim::PlayerId{1};
        f.job = job;
        f.pos = sim::FixedPos{10 * 256, 10 * 256};
        return f;
    };
    sim::Figure f_start = make_fig(1, 0x05u);
    f_start.harvest = sim::HarvestState{};
    f_start.harvest->step = sim::HarvestStep::Start;
    sim::Figure f_empty_home = make_fig(2, 0x05u);
    f_empty_home.harvest = sim::HarvestState{};
    f_empty_home.harvest->step = sim::HarvestStep::ToHome;
    sim::Figure f_walking = make_fig(3, 0x05u);
    f_walking.harvest = sim::HarvestState{};
    f_walking.harvest->step = sim::HarvestStep::ToTree;
    sim::Figure f_scout = make_fig(4, 0x3Cu);
    f_scout.transport.step = sim::TransportStep::ToSource;
    f_scout.transport.route.push_back(sim::FixedPos{11 * 256, 10 * 256});

    CHECK_FALSE(app::figure_visible_action(f_start).has_value());
    CHECK_FALSE(app::figure_visible_action(f_empty_home).has_value());
    CHECK(app::figure_visible_action(f_walking) == std::optional{app::FigureAction::Walk});
    CHECK(app::figure_visible_action(f_scout) == std::optional{app::FigureAction::Walk});
}

TEST_CASE("FigureLayer: round-robin 100ms ship steps glide smoothly across 20ms sim_gen ticks") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        return;
    }
    app::FigureLayer layer(*dir);
    app::LiveFigureSnapshot ship;
    ship.id = sim::FigureId{42};
    ship.kind = 1505u;
    ship.owner = sim::PlayerId{1};
    ship.is_ship = true;
    ship.on_water = true;
    ship.action = app::FigureAction::Walk;
    ship.pos = sim::FixedPos{100 * 256, 100 * 256};

    // Initial tick at t=1000ms establishes baseline at x=100.0
    auto s0 = layer.build_sprites({ship}, std::nullopt, sim::PlayerId{1}, nullptr, 1000, nullptr, 1.0f, 1);
    REQUIRE(!s0.empty());
    CHECK(s0.back().x == doctest::Approx(100.0f));

    // At t=1100ms ship steps +0.4 tiles in the sim (sim_gen=2) -> starts 100ms smooth glide
    ship.pos = sim::FixedPos{100 * 256 + 102, 100 * 256};
    auto s1 = layer.build_sprites({ship}, std::nullopt, sim::PlayerId{1}, nullptr, 1100, nullptr, 0.0f, 2);
    REQUIRE(!s1.empty());
    CHECK(s1.back().x == doctest::Approx(100.0f));

    // At t=1140ms (sim_gen=4, ship pos unchanged by scheduler round-robin!) ship MUST keep gliding!
    auto s2 = layer.build_sprites({ship}, std::nullopt, sim::PlayerId{1}, nullptr, 1140, nullptr, 0.0f, 4);
    REQUIRE(!s2.empty());
    CHECK(s2.back().x > 100.10f);
    CHECK(s2.back().x < 100.30f);

    // At t=1210ms (past the 1.08x anti-stall glide cushion = 108ms) glide reaches destination cleanly
    auto s3 = layer.build_sprites({ship}, std::nullopt, sim::PlayerId{1}, nullptr, 1210, nullptr, 0.0f, 6);
    REQUIRE(!s3.empty());
    CHECK(s3.back().x == doctest::Approx(100.0f + 102.0f / 256.0f));
}

TEST_CASE("FigureLayer: a figure glides when a frame covers several sim steps, and snaps only when it was hidden") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        return;
    }
    app::FigureLayer layer(*dir);
    app::LiveFigureSnapshot ship;
    ship.id = sim::FigureId{42};
    ship.kind = 1505u;
    ship.owner = sim::PlayerId{1};
    ship.is_ship = true;
    ship.on_water = true;
    ship.action = app::FigureAction::Walk;
    ship.pos = sim::FixedPos{100 * 256, 100 * 256};
    const auto x_at = [&](std::uint64_t ms, std::uint64_t gen) {
        const auto s =
            layer.build_sprites({ship}, std::nullopt, sim::PlayerId{1}, nullptr, ms, nullptr, 0.0f, gen);
        REQUIRE(!s.empty());
        return s.back().x;
    };
    CHECK(x_at(1000, 1) == doctest::Approx(100.0f));
    // A slow frame: three steps at once. The figure starts from where it was drawn.
    ship.pos = sim::FixedPos{101 * 256, 100 * 256};
    CHECK(x_at(1060, 4) == doctest::Approx(100.0f));
    const float mid = x_at(1090, 6);
    CHECK(mid > 100.1f);
    CHECK(mid < 100.9f);
    // Not drawn at step 8 (inside a building), somewhere else at step 10: no glide.
    (void)layer.build_sprites({}, std::nullopt, sim::PlayerId{1}, nullptr, 1130, nullptr, 0.0f, 8);
    ship.pos = sim::FixedPos{105 * 256, 100 * 256};
    CHECK(x_at(1170, 10) == doctest::Approx(105.0f));
}

TEST_CASE("FigureLayer: viewport-culled ambient wildlife herds, flocked birds, clearance, and snapshot culling") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        return;
    }
    app::GameSessionDriver driver(*dir);
    sim::EndlessGenParams p;
    p.seed = 1503;
    p.player_count = 2;
    p.human_count = 1;
    p.map_size = sim::GenMapSize::Small;
    p.enhanced_rules = true;
    REQUIRE(driver.start_endless(p).ok());
    REQUIRE(driver.world() != nullptr);
    REQUIRE(driver.scene() != nullptr);
    const sim::World& world = *driver.world();
    const anno::render::Scene* scene = driver.scene().get();

    // 1. Verify viewport-culled snapshot_world drops off-screen figures while preserving keep_ids.
    const auto all_snaps = app::FigureLayer::snapshot_world(world);
    REQUIRE(!all_snaps.empty());
    const sim::FigureId kept_id = all_snaps.front().id;
    const std::array<sim::FigureId, 1> keep_one{kept_id};
    const auto culled_snaps = app::FigureLayer::snapshot_world(
        world, std::array<double, 4>{-100.0, -100.0, -50.0, -50.0}, keep_one);
    REQUIRE(culled_snaps.size() == 1u);
    CHECK(culled_snaps.front().id == kept_id);

    // 2. Pick the first populated island and verify rich client-side ambient wildlife + bird flocks.
    const sim::Island* test_isl = nullptr;
    for (const auto& isl_opt : world.islands()) {
        if (isl_opt.has_value() && isl_opt->rect().w >= 24u && isl_opt->rect().h >= 24u) {
            test_isl = &*isl_opt;
            break;
        }
    }
    REQUIRE(test_isl != nullptr);
    const sim::TileRect r = test_isl->rect();

    app::FigureLayer layer(*dir);
    // Strict off-screen view_box emits ZERO ambient sprites (O(1) island-AABB early-out).
    layer.view_box = std::array<double, 4>{-500.0, -500.0, -450.0, -450.0};
    const auto empty_sprites =
        layer.build_sprites({}, std::nullopt, sim::PlayerId{1}, scene, 1000u, &world, 1.0f, 1u, 0u);
    CHECK(empty_sprites.empty());

    // Advance 1 step so authoritative sim wildlife seeds every forested 8x8 chunk on tick 1.
    REQUIRE(driver.world_mut() != nullptr);
    (void)driver.world_mut()->advance(100);

    // Island view_box emits real sim wildlife + ambient bird flocks (without duplicate client-side
    // land herds), and every grounded land animal sits where wildlife_tile_walkable() lets it roam:
    // dry land below the bare rock (32 <= h <= 80, slope <= 16) clear of water, cliffs, roads, and rivers.
    layer.view_box = std::array<double, 4>{
        static_cast<double>(r.x0) - 2.0, static_cast<double>(r.y0) - 2.0,
        static_cast<double>(r.x0 + r.w) + 2.0, static_cast<double>(r.y0 + r.h) + 2.0};
    const auto snaps_t0 = app::FigureLayer::snapshot_world(world, layer.view_box);
    const auto sp_t0 = layer.build_sprites(snaps_t0, std::nullopt, sim::PlayerId{1}, scene, 1000u,
                                           &world, 1.0f, 1u, 0u);
    for (int step = 0; step < 25; ++step) {
        (void)driver.world_mut()->advance(200);
    }
    const auto snaps_t1 = app::FigureLayer::snapshot_world(world, layer.view_box);
    const auto sp_t1 = layer.build_sprites(snaps_t1, std::nullopt, sim::PlayerId{1}, scene, 6000u,
                                           &world, 1.0f, 2u, 0u);

    std::size_t land_animals = 0;
    std::size_t birds = 0;
    int terrain_violations = 0;
    const auto vg = sim::VertexGrid::of(*test_isl);
    for (const auto& sp : sp_t0) {
        if (sp.depth_test && sp.z.has_value() && !sp.decorative) {
            ++land_animals;
            const int tx = static_cast<int>(std::floor(sp.x));
            const int ty = static_cast<int>(std::floor(sp.y));
            if (test_isl->tiles.contains(tx, ty) && vg.ok()) {
                const auto h00 = vg.at(tx, ty);
                const auto h10 = vg.at(tx + 1, ty);
                const auto h01 = vg.at(tx, ty + 1);
                const auto h11 = vg.at(tx + 1, ty + 1);
                if (!h00 || !h10 || !h01 || !h11) {
                    ++terrain_violations;
                } else {
                    const int lo = std::min({*h00, *h10, *h01, *h11});
                    const int hi = std::max({*h00, *h10, *h01, *h11});
                    if (lo < 32 || hi > 80 || (hi - lo) > 16) {
                        ++terrain_violations;
                    }
                }
            }
        } else if (!sp.depth_test && sp.z.has_value()) {
            ++birds;
        }
    }
    CHECK(land_animals >= 10u);
    CHECK(birds >= 15u);
    CHECK(terrain_violations == 0);
    // Verify smooth motion over 5s (positions advance continuously).
    REQUIRE(sp_t0.size() > 0u);
    REQUIRE(sp_t1.size() > 0u);
    bool any_moved = false;
    const std::size_t n_cmp = std::min(sp_t0.size(), sp_t1.size());
    for (std::size_t i = 0; i < n_cmp; ++i) {
        if (std::abs(sp_t0[i].x - sp_t1[i].x) > 0.05f || std::abs(sp_t0[i].y - sp_t1[i].y) > 0.05f) {
            any_moved = true;
            break;
        }
    }
    CHECK(any_moved);

    // 3. Cache invalidation after editing an island keeps clearance intact.
    layer.invalidate_island(test_isl->index.v);
    const auto sp_after = layer.build_sprites(snaps_t1, std::nullopt, sim::PlayerId{1}, scene,
                                              6000u, &world, 1.0f, 2u, 0u);
    CHECK(sp_after.size() == sp_t1.size());

    // 4. Pause-aware ambient clock: once sim tick > 0, holding tick constant while wall-clock
    //    `now_ms` advances keeps ambient herds & birds frozen (no movement while paused).
    REQUIRE(driver.world_mut() != nullptr);
    (void)driver.world_mut()->advance(500); // tick = 500 (1000 ms sim time)
    const auto sp_p0 =
        layer.build_sprites({}, std::nullopt, sim::PlayerId{1}, scene, 1000u, &world, 1.0f, 2u, 0u);
    const auto sp_p1 =
        layer.build_sprites({}, std::nullopt, sim::PlayerId{1}, scene, 5000u, &world, 1.0f, 2u, 0u);
    REQUIRE(sp_p0.size() == sp_p1.size());
    for (std::size_t i = 0; i < sp_p0.size(); ++i) {
        CHECK(sp_p0[i].x == doctest::Approx(sp_p1[i].x));
        CHECK(sp_p0[i].y == doctest::Approx(sp_p1[i].y));
    }
}
