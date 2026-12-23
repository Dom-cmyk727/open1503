// One play scene, GPU against the CPU path, on the RTX 4090 and on the Radeon iGPU when present.
// The windowed play-versus-view check lives in the app tests; this one names
// the adapter the compositor actually opened.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <doctest/doctest.h>

#include <anno/app/figure_layer.hpp>
#include <anno/app/mp_play_driver.hpp>
#include <anno/app/play.hpp>
#include <anno/app/png.hpp>
#include <anno/app/view_rotate.hpp>
#include <anno/render/frame.hpp>
#include <anno/render/gpu.hpp>
#include <anno/render/wgpu.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/terrain_view.hpp>
#include <anno/sim/walk_cells.hpp>
#include <anno/sim/walk_search.hpp>
#include <anno/test/game_dir.hpp>

namespace {

#ifdef _WIN32
void set_env(const char* key, const char* value) {
    _putenv_s(key, value);
}
#else
void set_env(const char* key, const char* value) {
    if (value[0] == '\0') {
        unsetenv(key);
    } else {
        setenv(key, value, 1);
    }
}
#endif

/// Largest per-channel difference between a CPU frame (0RGB words) and a GPU
/// read-back (RGBA bytes). Same bound as the frame-digest GPU cases: 1.
int channel_delta(const std::vector<std::uint32_t>& cpu, const std::vector<std::uint8_t>& gpu_px) {
    int max = 0;
    for (std::size_t i = 0; i < cpu.size(); ++i) {
        for (std::size_t k = 0; k < 3; ++k) {
            const int c = static_cast<int>((cpu[i] >> (16 - 8 * k)) & 0xFF);
            max = std::max(max, std::abs(c - int{gpu_px[4 * i + k]}));
        }
    }
    return max;
}

} // namespace

/// The scene comparison on the adapter whose name contains `adapter_name` (the adapter is pinned by
/// name, not by the default: a Radeon run is a Radeon result, never the RTX one).
static void play_gpu_matches_cpu(const char* adapter_name) {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const auto adapters = anno::render::gpu::list_adapters();
    if (!anno::render::gpu::pick_adapter(adapter_name, adapters)) {
        std::string names;
        for (const auto& adapter : adapters) {
            if (!names.empty()) {
                names += "; ";
            }
            names += adapter.name;
        }
        // This test is pinned to one named adapter (the owner's RTX 4090 or Radeon iGPU), not
        // the machine's default device. A host with a GPU under a different name (WSL's
        // lavapipe, CI runners) is a missing *named* adapter, not a missing GPU: a skip even
        // under ANNO_REQUIRE_GPU (GATE-1c item 2). A host with no adapter at all (`adapters`
        // empty) is the "no GPU at all" case ANNO_REQUIRE_GPU keeps failing on, same as
        // headless_context() below failing once a named adapter is confirmed present but no
        // context can be opened for it.
        if (adapters.empty() && std::getenv("ANNO_REQUIRE_GPU") != nullptr) {
            FAIL("no GPU device at all (ANNO_REQUIRE_GPU is set)");
        }
        MESSAGE("skipping: no GPU device (no adapter named " << std::string(adapter_name)
                                                             << ", among: " << names << ")");
        return;
    }
    const char* previous = std::getenv("ANNO_GPU_ADAPTER");
    const std::string saved = previous != nullptr ? previous : "";
    set_env("ANNO_GPU_ADAPTER", adapter_name);
    auto ctx = anno::render::gpu::headless_context();
    set_env("ANNO_GPU_ADAPTER", saved.c_str());
    if (!ctx) {
        if (std::getenv("ANNO_REQUIRE_GPU") != nullptr) {
            FAIL("no GPU device (ANNO_REQUIRE_GPU is set): " << ctx.error());
        }
        MESSAGE("skipping: no GPU device: " << ctx.error());
        return;
    }
    MESSAGE("adapter " << ctx.value().name);
    CHECK(ctx.value().name.find(adapter_name) != std::string::npos);

    // Single_01.sze is refused by the strict play-mode loader (review 2026-11-07,
    // MAIN-REALFILES-1 A2(a)). endless03.sze is one of the 11 original files that
    // load through load_play, measured at 180 buildings across 12 islands — the
    // densest of the 11, chosen so the largest placement in layout[2] below has
    // real building content for the CPU-vs-GPU comparison.
    const auto file = *dir / "Scenes" / "0011SingleEndlosAddon" / "endless03.sze";
    auto play = anno::app::load_play(*dir, file);
    REQUIRE(play);
    const auto buildings = anno::app::play_buildings(play.value().world);
    anno::app::SceneObjects objects;
    objects.is_building = [&](std::uint16_t id) {
        return anno::app::anlage_is_building(play.value().world, id);
    };
    objects.buildings = buildings;
    auto scene = anno::app::load_scene(*dir, file, play.value().links, &objects);
    REQUIRE(scene);
    const auto& drawn = *scene.value().scene;
    const auto& layout = drawn.layouts[2];
    REQUIRE_FALSE(layout.empty());
    const anno::render::Placement* largest = &layout.front();
    for (const anno::render::Placement& place : layout) {
        if (place.bounds.w * place.bounds.h > largest->bounds.w * largest->bounds.h) {
            largest = &place;
        }
    }
    constexpr int kW = 640;
    constexpr int kH = 360;
    const anno::render::Rect view{largest->bounds.x + largest->bounds.w / 2 - kW / 2,
                                  largest->bounds.y + largest->bounds.h / 2 - kH / 2, kW, kH};

    anno::render::gpu::GpuLimits limits;
    limits.uploads_per_frame = static_cast<std::size_t>(-1);
    auto made =
        anno::render::gpu::GpuFrame::create(ctx.value(), WGPUTextureFormat_RGBA8Unorm, limits);
    REQUIRE(made);
    auto target = made.value()->offscreen_target(kW, kH);
    anno::render::FrameRenderer cpu(4);
    anno::render::FrameRenderer on_gpu(4, false);
    std::vector<std::uint32_t> cpu_px(static_cast<std::size_t>(kW) * kH);
    cpu.render(drawn, view, 2, 0, anno::render::WaterStyle::Original, cpu_px.data());
    const auto stats = made.value()->render(
        on_gpu, drawn, view, 2, 0, anno::render::WaterStyle::Original, target.second.get());
    CHECK(stats.chunks_missing == 0);
    const auto gpu_px = made.value()->read_back(target.first.get(), kW, kH);
    REQUIRE(gpu_px.size() == cpu_px.size() * 4);
    const int delta = channel_delta(cpu_px, gpu_px);
    CHECK(delta <= 1);
    CHECK(made.value()->errors() == 0);
    MESSAGE("endless03 group 2 " << kW << "x" << kH << " max channel delta " << delta << " on "
                                 << ctx.value().name);
}

TEST_CASE("play: GPU matches the CPU path on one scene") {
    play_gpu_matches_cpu("RTX 4090");
}

TEST_CASE("play: GPU matches the CPU path on one scene, on the Radeon iGPU") {
    play_gpu_matches_cpu("Radeon");
}

TEST_CASE("unit movement on draped hill roads and terrace ramps: sim routing and GPU visual audit") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    auto ctx = anno::render::gpu::headless_context();
    if (!ctx) {
        MESSAGE("skipping: no GPU device: " << ctx.error());
        return;
    }

    anno::app::GameSessionDriver driver(*dir);
    anno::sim::EndlessGenParams ep;
    ep.seed = 1503;
    ep.player_count = 1;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Large;
    ep.enhanced_rules = true;
    REQUIRE(driver.start_endless(ep, /*with_scene=*/true).ok());
    auto* w = driver.world_mut();
    REQUIRE(w != nullptr);

    // 1. Audit road / ramp / pier / bridge walk metadata directly from live TypeRegistry.
    for (const std::uint32_t tid :
         {2500u, 2501u, 2520u, 2521u, 2514u, 2515u, 2534u, 2535u, 2509u, 2529u,
          2510u, 2511u, 2530u, 2531u, 2536u, 2537u}) {
        const auto* bt = w->types().find(anno::sim::TypeId{tid});
        if (bt == nullptr) continue;
        const std::uint16_t wc = anno::sim::walk_code(*bt, 0u);
        const std::uint16_t wm = anno::sim::walk_mask(*bt, 0u, 0u, 0u);
        std::ostringstream oss;
        oss << "type=" << tid << " prod=" << bt->prodtype
            << " flags=0x" << std::hex << bt->flags_word << std::dec
            << " roadFlag=" << ((bt->flags_word & anno::sim::kRoadFlag) != 0u)
            << " walk_class=" << int(bt->walk_class)
            << " wc=0x" << std::hex << wc << std::dec << "(" << wc << ")"
            << " wm=0x" << std::hex << wm << std::dec;
        MESSAGE(oss.str());
    }

    // Found cities on hilly islands (same seed=1503 setup as view_rotate_test).
    anno::sim::FigureId ship{};
    for (const auto& sl : w->figures().list.slots) {
        if (sl.has_value() && sl->owner == anno::sim::PlayerId{1} && sl->nav.has_value()) {
            ship = sl->id;
            break;
        }
    }
    REQUIRE(ship.valid());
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
        bool founded = false;
        for (int y = ir.y0 + 1; y < ir.y0 + static_cast<int>(ir.h) - 5 && !founded; ++y) {
            for (int x = ir.x0 + 1; x < ir.x0 + static_cast<int>(ir.w) - 5 && !founded; ++x) {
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
                        cities.push_back(anno::sim::CityRef{
                            anno::sim::IslandId{static_cast<std::uint32_t>(ii)}, c_opt->number});
                        founded = true;
                        break;
                    }
                }
            }
        }
    }
    REQUIRE(!cities.empty());
    anno::sim::sandbox_grant_resources(*driver.world_mut(), anno::sim::PlayerId{1}, 2000000, 500u,
                                       true);
    for (const auto& cref : cities) {
        const auto& isl = *driver.world()->islands()[cref.island.v];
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
                                    isl.tiles.owner(ti) == driver.world()->config().neutral_owner) {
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
    }

    auto commit_road = [&](anno::sim::CityRef cref, std::uint32_t road_id, anno::sim::TileXY a,
                           anno::sim::TileXY b) -> bool {
        const auto bp = driver.evaluate_build_preview(anno::sim::TypeId{road_id}, a, b, 0u);
        if (bp.verdict != anno::sim::Reject::None || bp.commit_records.empty()) {
            return false;
        }
        driver.submit_command(anno::sim::BuildCmd{cref, bp.commit_records});
        return true;
    };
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

    // Locate the rolling hill site & terrace ramp site on our founded cities.
    anno::sim::CityRef hill_cref{};
    anno::sim::TileXY hill_c{887, 571};
    bool has_hill_site = false;
    anno::sim::CityRef ramp_cref{};
    anno::sim::TileXY ramp_a{}, ramp_b{};
    bool ramp_horiz = true;
    bool has_ramp_site = false;

    for (const auto& cref : cities) {
        const auto& isl = *driver.world()->islands()[cref.island.v];
        const auto ir = isl.rect();
        // Dynamically locate a rolling-hill cross site (non-zero terrain height variance, 0 ramps).
        for (int y = ir.y0 + 8; y < ir.y0 + static_cast<int>(ir.h) - 8 && !has_hill_site; y += 2) {
            for (int x = ir.x0 + 8; x < ir.x0 + static_cast<int>(ir.w) - 8 && !has_hill_site; x += 2) {
                const auto ti = isl.tile_index(x, y);
                if (ti == anno::sim::kNoSlot || !isl.terrain || isl.terrain->height[ti] < 52u) {
                    continue;
                }
                const auto bph = driver.evaluate_build_preview(
                    anno::sim::TypeId{2500u}, {x - 3, y}, {x + 3, y}, 0u);
                const auto bpv = driver.evaluate_build_preview(
                    anno::sim::TypeId{2500u}, {x, y - 3}, {x, y + 3}, 0u);
                if (bph.verdict != anno::sim::Reject::None || bph.commit_records.size() < 7u ||
                    bpv.verdict != anno::sim::Reject::None || bpv.commit_records.size() < 7u) {
                    continue;
                }
                bool any_ramp = false;
                for (const auto& rec : bph.records) {
                    if (rec.type.v == 2514u || rec.type.v == 2515u) any_ramp = true;
                }
                for (const auto& rec : bpv.records) {
                    if (rec.type.v == 2514u || rec.type.v == 2515u) any_ramp = true;
                }
                if (!any_ramp) {
                    hill_cref = cref;
                    hill_c = {x, y};
                    has_hill_site = true;
                }
            }
        }
        for (int y = ir.y0 + 6; y < ir.y0 + static_cast<int>(ir.h) - 10 && !has_ramp_site; ++y) {
            for (int x = ir.x0 + 6; x < ir.x0 + static_cast<int>(ir.w) - 10 && !has_ramp_site; ++x) {
                if (has_hill_site && cref.island == hill_cref.island &&
                    std::abs(x - hill_c.x) < 12 && std::abs(y - hill_c.y) < 12) {
                    continue;
                }
                for (int d = 0; d < 2 && !has_ramp_site; ++d) {
                    const anno::sim::TileXY a{x, y};
                    const anno::sim::TileXY b =
                        d == 0 ? anno::sim::TileXY{x + 8, y} : anno::sim::TileXY{x, y + 8};
                    const auto bp =
                        driver.evaluate_build_preview(anno::sim::TypeId{2520u}, a, b, 0u);
                    if (bp.verdict != anno::sim::Reject::None || bp.commit_records.size() < 9u) {
                        continue;
                    }
                    int r_hi = 0, r_lo = 0;
                    bool end_ramp = false;
                    for (const auto& rec : bp.records) {
                        if (rec.type.v == 2535u) ++r_hi;
                        if (rec.type.v == 2534u) ++r_lo;
                        if ((rec.type.v == 2535u || rec.type.v == 2534u) &&
                            ((rec.x == a.x && rec.y == a.y) || (rec.x == b.x && rec.y == b.y))) {
                            end_ramp = true;
                        }
                    }
                    if (r_hi == 1 && r_lo == 1 && !end_ramp) {
                        ramp_cref = cref;
                        ramp_a = a;
                        ramp_b = b;
                        ramp_horiz = (d == 0);
                        has_ramp_site = true;
                    }
                }
            }
        }
    }
    REQUIRE(has_hill_site);
    REQUIRE(has_ramp_site);

    // Build rolling-hill cobble road cross (draped, 0 ramps).
    clear_trees_around(hill_cref, hill_c, 6);
    CHECK(commit_road(hill_cref, 2500u, {hill_c.x - 3, hill_c.y}, {hill_c.x + 3, hill_c.y}));
    CHECK(commit_road(hill_cref, 2500u, {hill_c.x, hill_c.y - 3}, {hill_c.x, hill_c.y + 3}));

    // Build terrace cobble road with paired RAMPELOW (2514) + RAMPEHIGH (2515).
    const anno::sim::TileXY ramp_mid{(ramp_a.x + ramp_b.x) / 2, (ramp_a.y + ramp_b.y) / 2};
    clear_trees_around(ramp_cref, ramp_mid, 7);
    CHECK(commit_road(ramp_cref, 2500u, ramp_a, ramp_b));

    // Identify the exact RAMPELOW (2514) and RAMPEHIGH (2515) tiles on the terrace line.
    const auto& risl = *driver.world()->islands()[ramp_cref.island.v];
    anno::sim::TileXY rlo_tile{}, rhi_tile{};
    bool found_rlo = false, found_rhi = false;
    for (int step = 0; step <= 8; ++step) {
        const anno::sim::TileXY p{ramp_a.x + (ramp_horiz ? step : 0),
                                  ramp_a.y + (ramp_horiz ? 0 : step)};
        const auto ti = risl.tile_index(p.x, p.y);
        if (ti == anno::sim::kNoSlot) continue;
        const auto oid = risl.tiles.object(ti);
        if (oid == 2514u) {
            rlo_tile = p;
            found_rlo = true;
        } else if (oid == 2515u) {
            rhi_tile = p;
            found_rhi = true;
        }
    }
    REQUIRE(found_rlo);
    REQUIRE(found_rhi);
    MESSAGE("Terrace cobble ramp: line=(" << ramp_a.x << "," << ramp_a.y << ")->(" << ramp_b.x
            << "," << ramp_b.y << ") RAMPELOW=(" << rlo_tile.x << "," << rlo_tile.y
            << ") RAMPEHIGH=(" << rhi_tile.x << "," << rhi_tile.y << ")");

    // 2. Test REAL SIM ROUTING across RAMPELOW+RAMPEHIGH and draped hill for Carts, Residents, and Soldiers/Scouts!
    const auto& tables = driver.world()->types().walk_tables();
    REQUIRE(tables != nullptr);
    auto check_walk_search = [&](const char* label, const anno::sim::Island& isl,
                                 anno::sim::TileXY start_t, anno::sim::TileXY goal_t,
                                 std::uint32_t layer, anno::sim::WalkCellMode mode) {
        const anno::sim::TileRect box{std::min(start_t.x, goal_t.x) - 4,
                                      std::min(start_t.y, goal_t.y) - 4,
                                      static_cast<std::uint32_t>(std::abs(goal_t.x - start_t.x) + 9),
                                      static_cast<std::uint32_t>(std::abs(goal_t.y - start_t.y) + 9)};
        anno::sim::WalkCells cells(isl, driver.world()->types(), *tables, box, 4, std::nullopt, mode);
        const std::array starts{anno::sim::WalkPoint{start_t, 1, 1}};
        const std::array goals{anno::sim::WalkPoint{goal_t, 1, 1}};
        const auto res = anno::sim::search(cells, *tables, layer, starts, goals,
                                           [](const anno::sim::SearchVisit&) {
                                               return anno::sim::SearchDecision{
                                                   anno::sim::GoalAction::Stop, true};
                                           });
        MESSAGE("WalkSearch [" << label << "] complete=" << res.complete
                << " selected=" << res.selected.has_value()
                << " route_len=" << res.route.size()
                << " err=" << res.error);
        CHECK(res.complete);
        CHECK(res.selected.has_value());
        CHECK(!res.route.empty());
    };
    // Layer 0 = Residents/Pedestrians, Layer 1 = Market Carts/Carriers!
    check_walk_search("Resident across cobble ramp (up)", risl, ramp_a, ramp_b, 0u,
                      anno::sim::WalkCellMode::ResidentEnhanced);
    check_walk_search("Resident across cobble ramp (down)", risl, ramp_b, ramp_a, 0u,
                      anno::sim::WalkCellMode::ResidentEnhanced);
    check_walk_search("MarketCart across cobble ramp (up)", risl, ramp_a, ramp_b, 1u,
                      anno::sim::WalkCellMode::Land);
    check_walk_search("MarketCart across cobble ramp (down)", risl, ramp_b, ramp_a, 1u,
                      anno::sim::WalkCellMode::Land);

    const auto& hisl = *driver.world()->islands()[hill_cref.island.v];
    check_walk_search("Resident across draped hill", hisl, {hill_c.x - 3, hill_c.y},
                      {hill_c.x + 3, hill_c.y}, 0u, anno::sim::WalkCellMode::ResidentEnhanced);
    check_walk_search("MarketCart across draped hill", hisl, {hill_c.x - 3, hill_c.y},
                      {hill_c.x + 3, hill_c.y}, 1u, anno::sim::WalkCellMode::Land);

    // 3. Real WebGPU GpuFrame visual rendering + obj_depth clipping measurement!
    driver.rebuild_scene();
    auto base_scene = driver.scene();
    REQUIRE(base_scene != nullptr);

    anno::app::FigureLayer fl(*dir);
    anno::render::gpu::GpuLimits limits;
    limits.uploads_per_frame = static_cast<std::size_t>(-1);
    auto made =
        anno::render::gpu::GpuFrame::create(ctx.value(), WGPUTextureFormat_RGBA8Unorm, limits);
    REQUIRE(made);
    auto& gpu_frame = *made.value();
    constexpr int W = 960, H = 540;
    auto target = gpu_frame.offscreen_target(W, H);
    anno::render::FrameRenderer fr(4, false);

    const int ww = static_cast<int>(driver.world()->settings().world_width);
    const int wh = static_cast<int>(driver.world()->settings().world_height);
    const char* dump_dir = std::getenv("ANNO_DUMP_UNIT_ROADS");
    if (dump_dir != nullptr && dump_dir[0] != '\0') {
        std::filesystem::create_directories(dump_dir);
    }

    auto make_snap = [&](std::uint64_t id, std::uint32_t kind, float wx, float wy,
                         std::uint8_t dir16, std::uint32_t job = 0u) {
        anno::app::LiveFigureSnapshot s;
        s.id = anno::sim::FigureId{id};
        s.kind = kind;
        s.owner = anno::sim::PlayerId{1};
        s.colour = 0u;
        s.pos = anno::sim::FixedPos{static_cast<std::int32_t>(std::lround(wx * 256.0f)),
                                    static_cast<std::int32_t>(std::lround(wy * 256.0f))};
        s.dir16 = dir16;
        s.action = anno::app::FigureAction::Walk;
        s.job = job;
        return s;
    };

    auto render_gpu_shot = [&](const char* fname, anno::sim::TileXY center, std::uint8_t rot,
                               const std::vector<anno::app::LiveFigureSnapshot>& world_figs,
                               std::uint64_t now_ms, bool force_no_depth = false)
        -> std::vector<std::uint8_t> {
        fr.clear_chunks();
        gpu_frame.reset_chunks();
        auto scene = (rot & 3u) != 0u ? anno::app::rotate_scene_for_view(base_scene, ww, wh, rot & 3u)
                                      : base_scene;
        REQUIRE(scene != nullptr);

        // Rotate snapshots into view space the same way play_window.cpp does.
        std::vector<anno::app::LiveFigureSnapshot> vfigs = world_figs;
        if ((rot & 3u) != 0u) {
            for (auto& f : vfigs) {
                const auto [vx, vy] = anno::app::world_to_view_pt(
                    static_cast<double>(f.pos.x) / 256.0, static_cast<double>(f.pos.y) / 256.0,
                    ww, wh, rot & 3u);
                f.pos.x = static_cast<std::int32_t>(std::lround(vx * 256.0));
                f.pos.y = static_cast<std::int32_t>(std::lround(vy * 256.0));
                f.dir16 = anno::app::world_to_view_dir16(f.dir16, rot & 3u);
            }
        }
        auto sprites = fl.build_sprites(vfigs, std::span<const anno::sim::FigureId>{},
                                        anno::sim::PlayerId{1}, scene.get(), now_ms, nullptr, 1.0f,
                                        0u, rot & 3u);
        if (force_no_depth) {
            for (auto& sp : sprites) {
                sp.depth_test = false;
            }
        }

        const auto [vx, vy] =
            (rot & 3u) != 0u
                ? anno::app::world_to_view_pt(center.x + 0.5, center.y + 0.5, ww, wh, rot & 3u)
                : std::pair<double, double>{center.x + 0.5, center.y + 0.5};
        const float ch_h = scene->ground_height(static_cast<float>(vx), static_cast<float>(vy))
                               .value_or(48.0f);
        const auto [sx, sy] = anno::render::tile_screen(
            vx, vy, static_cast<double>(anno::render::kTile[0].w),
            static_cast<double>(anno::render::kTile[0].h));
        const double h_px =
            (static_cast<double>(ch_h) / 16.0) * static_cast<double>(anno::render::kTile[0].h) * 0.5;
        const anno::render::Rect view{static_cast<int>(std::lround(sx)) - W / 2,
                                      static_cast<int>(std::lround(sy - h_px)) - H / 2, W, H};

        for (int round = 0; round < 300; ++round) {
            const auto st = gpu_frame.render(fr, *scene, view, 0u, 0,
                                             anno::render::WaterStyle::Original,
                                             target.second.get(), nullptr, {}, sprites);
            if (st.chunks_missing == 0 && !fr.busy()) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
        (void)gpu_frame.render(fr, *scene, view, 0u, 0, anno::render::WaterStyle::Original,
                               target.second.get(), nullptr, {}, sprites);
        auto px = gpu_frame.read_back(target.first.get(), W, H);
        if (dump_dir != nullptr && dump_dir[0] != '\0' && fname != nullptr) {
            const auto out_path = std::filesystem::path(dump_dir) / fname;
            CHECK(anno::app::write_png(out_path, W, H, px).empty());
            MESSAGE("Rendered GPU shot " << out_path.string() << " sprites=" << sprites.size());
        }
        return px;
    };

    // Measure GPU obj_depth clipping on paired cobble ramp!
    // Heading along the ramp from RAMPELOW -> RAMPEHIGH:
    const float ux = static_cast<float>(rhi_tile.x - rlo_tile.x);
    const float uy = static_cast<float>(rhi_tile.y - rlo_tile.y);
    // dir16: 0=(-x,0), 4=(0,+y), 8=(+x,0), 12=(0,-y)
    const std::uint8_t up_dir = (ux > 0) ? 8u : (ux < 0) ? 0u : (uy > 0) ? 4u : 12u;
    const std::uint8_t dn_dir = static_cast<std::uint8_t>((up_dir + 8u) & 15u);

    // Verify continuous walkable_height across RAMPELOW -> RAMPEHIGH (lo -> lo+8 -> lo+16):
    {
        const float bx = static_cast<float>(rlo_tile.x) + 0.5f;
        const float by = static_cast<float>(rlo_tile.y) + 0.5f;
        const float h_entry = base_scene->walkable_height(bx - ux * 0.49f, by - uy * 0.49f).value_or(0.0f);
        const float h_seam_lo = base_scene->walkable_height(bx + ux * 0.49f, by + uy * 0.49f).value_or(0.0f);
        const float h_seam_hi = base_scene->walkable_height(bx + ux * 0.51f, by + uy * 0.51f).value_or(0.0f);
        const float h_raw_seam = base_scene->ground_height(bx + ux * 0.49f, by + uy * 0.49f).value_or(0.0f);
        const float h_exit = base_scene->walkable_height(bx + ux * 1.49f, by + uy * 1.49f).value_or(0.0f);
        MESSAGE("Ramp elevation profile: entry=" << h_entry << " seam_lo=" << h_seam_lo
                << " seam_hi=" << h_seam_hi << " (raw_terrain_seam=" << h_raw_seam
                << ") exit=" << h_exit);
        CHECK(std::fabs(h_seam_lo - h_seam_hi) < 0.5f);
        CHECK(h_seam_lo > h_raw_seam + 6.5f);
        CHECK(h_exit > h_entry + 14.5f);
    }

    auto ramp_figs_at = [&](float t_off) {
        std::vector<anno::app::LiveFigureSnapshot> figs;
        // Soldier (703), Scout (717) + Mule (718), Market Cart (220 + auto pusher 221), Civilian (203)
        // Spread along the 9-tile ramp line so units occupy flat base, RAMPELOW, RAMPEHIGH, and upper plateau!
        const float bx = static_cast<float>(rlo_tile.x) + 0.5f;
        const float by = static_cast<float>(rlo_tile.y) + 0.5f;
        figs.push_back(make_snap(101, 703u, bx + ux * (t_off - 0.1f), by + uy * (t_off - 0.1f),
                                 up_dir, 0x3Bu)); // Soldier climbing ramp
        figs.push_back(make_snap(102, 717u, bx + ux * (t_off + 1.0f), by + uy * (t_off + 1.0f),
                                 up_dir, 0x3Cu)); // Scout cresting RAMPEHIGH
        figs.push_back(make_snap(103, 718u, bx + ux * (t_off + 0.35f), by + uy * (t_off + 0.35f),
                                 up_dir, 0x3Au)); // Pack Mule right on RAMPEHIGH
        figs.push_back(make_snap(104, 220u, bx + ux * (t_off - 1.3f), by + uy * (t_off - 1.3f),
                                 up_dir)); // Market Cart + Pusher climbing RAMPELOW
        figs.push_back(make_snap(105, 203u, bx + ux * (2.6f - t_off), by + uy * (2.6f - t_off),
                                 dn_dir)); // Civilian walking downhill toward ramp
        return figs;
    };

    const auto px_f0 = render_gpu_shot("04_cobble_ramp_units_f0.png", rhi_tile, 0u,
                                       ramp_figs_at(0.25f), 0u, false);
    const auto px_f1_depth = render_gpu_shot("05_cobble_ramp_units_f1_mid.png", rhi_tile, 0u,
                                             ramp_figs_at(0.75f), 250u, false);
    const auto px_f1_nodepth = render_gpu_shot("06_cobble_ramp_units_f1_NO_DEPTH.png", rhi_tile,
                                               0u, ramp_figs_at(0.75f), 250u, true);
    (void)render_gpu_shot("07_cobble_ramp_units_f2_crest.png", rhi_tile, 0u,
                          ramp_figs_at(1.35f), 500u, false);
    (void)render_gpu_shot("08_cobble_ramp_units_f1_rot2.png", rhi_tile, 2u,
                          ramp_figs_at(0.75f), 250u, false);

    // Count exact pixel differences between depth_test=true and depth_test=false on the ramp!
    std::size_t ramp_clipped_px = 0;
    for (std::size_t i = 0; i < px_f1_depth.size(); i += 4) {
        if (std::abs(int(px_f1_depth[i + 0]) - int(px_f1_nodepth[i + 0])) > 2 ||
            std::abs(int(px_f1_depth[i + 1]) - int(px_f1_nodepth[i + 1])) > 2 ||
            std::abs(int(px_f1_depth[i + 2]) - int(px_f1_nodepth[i + 2])) > 2) {
            ++ramp_clipped_px;
        }
    }
    MESSAGE("GPU obj_depth_view clipped pixels on ramp units (depth=true vs depth=false): "
            << ramp_clipped_px);
    CHECK(ramp_clipped_px == 0);

    // Also render 3 sequential frames on the rolling draped hill!
    for (int f = 0; f < 3; ++f) {
        const float off = -2.0f + float(f) * 1.15f;
        std::vector<anno::app::LiveFigureSnapshot> hfigs;
        hfigs.push_back(make_snap(201, 703u, float(hill_c.x) + 0.5f + off,
                                  float(hill_c.y) + 0.5f, 8u, 0x3Bu)); // Soldier E
        hfigs.push_back(make_snap(202, 220u, float(hill_c.x) + 0.5f + off - 1.35f,
                                  float(hill_c.y) + 0.5f, 8u)); // Market Cart + Pusher E
        hfigs.push_back(make_snap(203, 717u, float(hill_c.x) + 0.5f,
                                  float(hill_c.y) + 0.5f + off - 0.5f, 4u, 0x3Cu)); // Scout S
        hfigs.push_back(make_snap(204, 718u, float(hill_c.x) + 0.5f,
                                  float(hill_c.y) + 0.5f + off - 1.35f, 4u, 0x3Au)); // Mule S
        hfigs.push_back(make_snap(205, 205u, float(hill_c.x) + 0.5f,
                                  float(hill_c.y) + 0.5f - off + 0.4f, 12u)); // Settler Civilian N
        const std::string fn = "0" + std::to_string(f + 1) + "_rolling_hill_units_f" +
                               std::to_string(f) + ".png";
        (void)render_gpu_shot(fn.c_str(), hill_c, 0u, hfigs, static_cast<std::uint64_t>(f * 240),
                              false);
    }
    CHECK(gpu_frame.errors() == 0);
}
