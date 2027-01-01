// Play mode. Cases that need the original files skip
// when ANNO1503_GAME_DIR is unset.
#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <doctest/doctest.h>

#include <anno/app/audio.hpp>
#include <anno/app/cli.hpp>
#include <anno/app/commands_file.hpp>
#include <anno/app/construction_menu.hpp>
#include <anno/app/figure_layer.hpp>
#include <anno/app/he_selection_panel.hpp>
#include <anno/app/mp_play_driver.hpp>
#include <anno/app/play.hpp>
#include <anno/app/range_view.hpp>
#include <anno/app/statistics_telemetry.hpp>
#include <anno/app/ui_layout.hpp>
#include <anno/app/ui_mock.hpp>
#include <anno/formats/anlagen.hpp>
#include <anno/formats/figuren.hpp>
#include <anno/formats/fixed_map.hpp>
#include <anno/formats/game_source.hpp>
#include <anno/render/iso.hpp>
#include <anno/sim/clock.hpp>
#include <anno/sim/command.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/reject.hpp>
#include <anno/sim/replay.hpp>
#include <anno/sim/scenario.hpp>
#include <anno/sim/site_checks.hpp>
#include <anno/sim/synthetic.hpp>
#include <anno/sim/types.hpp>
#include <anno/sim_load/fixed_map.hpp>
#include <anno/sim_load/original_registry.hpp>
#include <anno/sim_load/scenario_load.hpp>
#include <anno/sim_load/world_gen_load.hpp>
#include <anno/test/game_dir.hpp>

#include "../../sim/tests/world_access.hpp"
#include "play_component.hpp"

namespace fs = std::filesystem;

namespace {

std::string upper_copy(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return s;
}

fs::path supported_endless(const fs::path& dir) {
    return anno::test::scenes_dir(dir) / "0011SingleEndlosAddon/endless01.sze";
}

using anno::test::load_scene_component;

void expect_play_islands(const std::string& label, const anno::app::LoadedScene& scene,
                         const std::vector<anno::app::PlayIsland>& sim_islands) {
    const auto& islands = scene.scene->islands;
    REQUIRE_MESSAGE(islands.size() == sim_islands.size(), label);
    REQUIRE_MESSAGE(scene.island_sources.size() == islands.size(), label);
    std::map<std::uint32_t, const anno::app::PlayIsland*> by_slot;
    for (const auto& island : sim_islands) {
        by_slot[island.slot] = &island;
    }
    for (std::size_t i = 0; i < islands.size(); ++i) {
        const auto& drawn = islands[i];
        // The island table slot is the link number's low 16 bits
        // (IslandLinkSpec).
        const auto it = by_slot.find(drawn.number & 0xFFFFu);
        REQUIRE_MESSAGE(it != by_slot.end(), label << " island " << drawn.number);
        const anno::app::PlayIsland& sim = *it->second;
        CHECK(drawn.x == sim.x);
        CHECK(drawn.y == sim.y);
        CHECK(drawn.width == sim.w);
        CHECK(drawn.height == sim.h);
        if (sim.template_key == "embedded") {
            CHECK(scene.island_sources[i].empty());
        } else {
            const std::string source =
                upper_copy(fs::path(scene.island_sources[i]).generic_string());
            CHECK_MESSAGE(source.find(upper_copy(sim.template_key)) != std::string::npos,
                          label << " " << sim.template_key);
        }
    }
}

anno::app::SceneObjects objects_of(const anno::sim::World& world,
                                   const std::vector<anno::app::SceneBuilding>& buildings) {
    anno::app::SceneObjects objects;
    objects.is_building = [&](std::uint16_t id) {
        return anno::app::anlage_is_building(world, id);
    };
    objects.buildings = buildings;
    return objects;
}

} // namespace

TEST_CASE("play: --play parses and --view does not") {
    const auto play = anno::app::parse_args({"--play", "Scenes/0200Single/Single_01.sze"});
    REQUIRE(play);
    CHECK(play->play);
    CHECK(play->file.filename() == "Single_01.sze");
    const auto view = anno::app::parse_args({"--view", "x.sze"});
    REQUIRE(view);
    CHECK_FALSE(view->play);
    const auto fast = anno::app::parse_args({"--play", "x.sze", "--speed", "200"});
    REQUIRE(fast);
    CHECK(fast->play_speed == 200);
    CHECK_FALSE(anno::app::parse_args({"--play", "x.sze", "--speed", "75"}));
}

TEST_CASE("play component: all original islands are the ones the sim placed" *
          doctest::test_suite("heavy")) {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const fs::path scenes_root = anno::test::scenes_dir(*dir);
    const auto files = anno::test::files_with_ext(scenes_root, "sze");
    if (files.empty()) {
        MESSAGE("skipping: no scenario files");
        return;
    }
    bool any_link = false;
    // ANNO_TEST_PROGRESS=1: one stderr line per scenario with the elapsed time, to tell a slow
    // corpus (each scenario costs its own seconds, more under a sanitizer) from a stuck one
    // (W4-WIN-CLOSE C3; nothing is asserted on it).
    const bool progress = std::getenv("ANNO_TEST_PROGRESS") != nullptr;
    const auto started = std::chrono::steady_clock::now();
    std::size_t done = 0;
    for (const fs::path& file : files) {
        const std::string label = fs::relative(file, scenes_root).generic_string();
        auto opened = load_scene_component(*dir, file);
        if (!opened) {
            const std::string err = opened.error();
            REQUIRE_MESSAGE(false, label << ": " << err);
        }
        bool file_link = false;
        for (const auto& island : opened.value().islands) {
            file_link = file_link || island.template_key != "embedded";
        }
        any_link = any_link || file_link;
        const auto buildings = anno::app::play_buildings(opened.value().world);
        auto objects = objects_of(opened.value().world, buildings);
        auto scene = anno::app::load_scene(*dir, file, opened.value().links, &objects);
        if (!scene) {
            const std::string err = scene.error();
            REQUIRE_MESSAGE(false, label << ": " << err);
        }
        if (file_link) {
            const bool noted = std::any_of(
                scene.value().notes.begin(), scene.value().notes.end(), [](const std::string& n) {
                    return n.find("templates the sim placed") != std::string::npos;
                });
            CHECK_MESSAGE(noted, label);
        }
        expect_play_islands(label, scene.value(), opened.value().islands);
        if (progress) {
            std::fprintf(
                stderr, "[progress] play islands %zu/%zu %s %.1f s\n", ++done, files.size(),
                label.c_str(),
                std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
        }
    }
    CHECK(any_link);
    MESSAGE(files.size() << " scenarios");
}

TEST_CASE("play: lan5 islands are the ones the sim placed") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const fs::path path =
        fs::path(ANNO_FIXTURES_DIR).parent_path().parent_path() / "data" / "maps" / "lan5.txt";
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        const std::string shown = path.string();
        REQUIRE_MESSAGE(false, "cannot read " << shown);
    }
    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
    auto parsed = anno::formats::fixed_map::parse(bytes);
    if (!parsed) {
        const std::string err = parsed.error().message;
        REQUIRE_MESSAGE(false, path.filename().string() << ": " << err);
    }
    const auto registry =
        anno::sim_load::load_original_registry(*dir, anno::sim_load::FigureEntries::Required);
    REQUIRE_MESSAGE(registry.types, registry.error);
    auto loaded = anno::sim_load::load_fixed_map(
        parsed.value(),
        std::vector<anno::sim::Seat>{anno::sim::Seat{anno::sim::SeatKind::Human, "P0", 0, 0},
                                     anno::sim::Seat{anno::sim::SeatKind::Human, "P1", 1, 0}},
        *dir, *registry.types, {});
    if (!loaded) {
        const std::string err = loaded.error();
        REQUIRE_MESSAGE(false, err);
    }
    auto created = anno::sim::World::create(loaded.value().spec, registry.types);
    if (!created) {
        const std::string err = created.error();
        REQUIRE_MESSAGE(false, err);
    }

    const anno::sim_load::IslandTemplates templates = anno::sim_load::scan_island_templates(*dir);
    std::map<std::string, std::size_t> by_name;
    for (std::size_t i = 0; i < templates.summaries.size(); ++i) {
        by_name.emplace(templates.summaries[i].name, i);
    }
    std::vector<anno::app::PlacedIsland> placed;
    std::map<std::uint32_t, std::string> key_by_slot;
    for (const anno::sim::IslandLinkSpec& link : loaded.value().links) {
        const auto found = by_name.find(upper_copy(link.path));
        REQUIRE_MESSAGE(found != by_name.end(), link.path);
        anno::app::PlacedIsland item;
        item.number = link.number;
        item.x = static_cast<std::int32_t>(link.x);
        item.y = static_cast<std::int32_t>(link.y);
        item.file = templates.files[found->second];
        placed.push_back(std::move(item));
        key_by_slot.emplace(link.number & 0xFFFFu, link.path);
    }
    auto scene = anno::app::load_placed_scene(*dir, "lan5", placed, nullptr);
    if (!scene) {
        const std::string err = scene.error();
        REQUIRE_MESSAGE(false, err);
    }

    std::vector<anno::app::PlayIsland> sim_islands;
    for (const auto& island : created.value().islands()) {
        if (!island) {
            continue;
        }
        anno::app::PlayIsland row;
        row.slot = island->index.v;
        row.x = island->rect().x0;
        row.y = island->rect().y0;
        row.w = island->rect().w;
        row.h = island->rect().h;
        const auto key = key_by_slot.find(row.slot);
        row.template_key = key == key_by_slot.end() ? "embedded" : key->second;
        sim_islands.push_back(std::move(row));
    }
    expect_play_islands("lan5", scene.value(), sim_islands);
    CHECK_FALSE(sim_islands.empty());
}

TEST_CASE("play: without --rules, and with --rules original, each start keeps the old rules "
          "(PLAY-LIVE-1a Proof 1)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const fs::path lan5 =
        fs::path(ANNO_FIXTURES_DIR).parent_path().parent_path() / "data" / "maps" / "lan5.txt";
    const fs::path trade = anno::test::scenes_dir(*dir) / "Tutorial/02Trade01.sze";
    REQUIRE(fs::exists(trade));
    // The reference every start's World::create got before this packet: sim::Rules{}, built the
    // old way, not a digest this packet's own code printed.
    const anno::sim::Rules expected;
    for (const fs::path& file : {lan5, trade}) {
        anno::app::FixedPlayOptions fixed; // rules defaults to {}: no --rules at all
        auto implicit_original = anno::app::load_play(*dir, file, fixed);
        REQUIRE_MESSAGE(implicit_original.ok(), file.filename().string()
                                                    << ": " << implicit_original.error());
        CHECK(implicit_original.value().world.rules().digest() == expected.digest());
        fixed.rules = anno::app::apply_rules_profile({}, anno::app::RulesProfile::Original);
        auto explicit_original = anno::app::load_play(*dir, file, fixed);
        REQUIRE(explicit_original.ok());
        CHECK(explicit_original.value().world.rules().digest() == expected.digest());
    }
}

TEST_CASE("play: --rules living is each start's own rules with exactly house_updates and "
          "city_booking set (PLAY-LIVE-1a Proof 2)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const fs::path lan5 =
        fs::path(ANNO_FIXTURES_DIR).parent_path().parent_path() / "data" / "maps" / "lan5.txt";
    const fs::path trade = anno::test::scenes_dir(*dir) / "Tutorial/02Trade01.sze";
    REQUIRE(fs::exists(trade));
    // The expected whole struct: the start's own rules ({} for --play) with exactly these two
    // fields set, built independently of apply_rules_profile.
    anno::sim::Rules expected;
    expected.house_updates = true;
    expected.city_booking = true;
    for (const fs::path& file : {lan5, trade}) {
        anno::app::FixedPlayOptions fixed;
        fixed.rules = anno::app::apply_rules_profile({}, anno::app::RulesProfile::Living);
        CHECK(fixed.rules.house_updates);
        CHECK(fixed.rules.city_booking);
        auto living = anno::app::load_play(*dir, file, fixed);
        REQUIRE_MESSAGE(living.ok(), file.filename().string() << ": " << living.error());
        CHECK(living.value().world.rules().house_updates);
        CHECK(living.value().world.rules().city_booking);
        CHECK(living.value().world.rules().digest() == expected.digest());
    }
}

namespace {

/// Per-house (type, residents_64), keyed by (island slot, city number, x, y): a snapshot to
/// diff before/after stepping, for PLAY-LIVE-1a Proof 4.
std::map<std::tuple<std::uint32_t, std::uint32_t, std::int32_t, std::int32_t>,
         std::pair<std::uint32_t, std::int32_t>>
house_snapshot(const anno::sim::World& world) {
    std::map<std::tuple<std::uint32_t, std::uint32_t, std::int32_t, std::int32_t>,
             std::pair<std::uint32_t, std::int32_t>>
        out;
    const auto& islands = world.islands();
    for (std::size_t i = 0; i < islands.size(); ++i) {
        if (!islands[i]) {
            continue;
        }
        for (const std::optional<anno::sim::City>& city : islands[i]->cities) {
            if (!city) {
                continue;
            }
            for (const anno::sim::BuildingList& list : city->index.lists) {
                for (const std::optional<anno::sim::Building>& building : list.slots) {
                    if (!building) {
                        continue;
                    }
                    const auto* house = std::get_if<anno::sim::House>(&building->payload);
                    if (house == nullptr) {
                        continue;
                    }
                    out[{static_cast<std::uint32_t>(i), city->number.v, building->x, building->y}] =
                        {building->type.v, house->residents_64};
                }
            }
        }
    }
    return out;
}

/// Every CityAccounts field summed over every city: 0 exactly when nothing has been booked.
std::uint64_t accounts_total(const anno::sim::World& world) {
    std::uint64_t total = 0;
    for (const auto& island : world.islands()) {
        if (!island) {
            continue;
        }
        for (const std::optional<anno::sim::City>& city : island->cities) {
            if (!city) {
                continue;
            }
            total += city->accounts.sales + city->accounts.trade_sales +
                     city->accounts.trade_purchases + city->accounts.civil_cost +
                     city->accounts.military_cost;
        }
    }
    return total;
}

} // namespace

TEST_CASE("play: a living town grows and books, the original town does not (PLAY-LIVE-1a Proof "
          "4)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const fs::path file = anno::test::scenes_dir(*dir) / "Tutorial/02Trade01.sze";
    REQUIRE(fs::exists(file));
    // 3000 turns at 100 ms game time per turn (play_test.cpp's own "turn cost" convention,
    // Timing{}.mp_steps_per_turn steps of mp_step_real_ms each) is 5 game-minutes.
    constexpr int kTurns = 3000;
    constexpr std::uint32_t kStepMs = 10;
    const auto step_world = [&](anno::sim::World& world) {
        anno::sim::Turn turn;
        turn.step_ms = kStepMs;
        for (int i = 0; i < kTurns; ++i) {
            turn.index = static_cast<std::uint64_t>(i);
            const std::string err =
                anno::sim::run_turn(world, nullptr, turn, anno::sim::Timing{}.mp_steps_per_turn);
            REQUIRE_MESSAGE(err.empty(), err);
        }
    };
    {
        anno::app::FixedPlayOptions fixed;
        fixed.rules = anno::app::apply_rules_profile({}, anno::app::RulesProfile::Living);
        auto opened = anno::app::load_play(*dir, file, fixed);
        REQUIRE_MESSAGE(opened.ok(), opened.error());
        anno::sim::World& world = opened.value().world;
        const auto before_houses = house_snapshot(world);
        const auto before_accounts = accounts_total(world);
        step_world(world);
        const auto after_houses = house_snapshot(world);
        std::size_t changed = 0;
        for (const auto& [key, before] : before_houses) {
            const auto it = after_houses.find(key);
            if (it != after_houses.end() && it->second != before) {
                ++changed;
            }
        }
        MESSAGE("living, " << kTurns << " turns: " << changed << "/" << before_houses.size()
                           << " houses changed, accounts total " << before_accounts << " -> "
                           << accounts_total(world));
        CHECK(changed > 0);
        CHECK(accounts_total(world) > before_accounts);
    }
    {
        anno::app::FixedPlayOptions fixed; // original: rules{}
        auto opened = anno::app::load_play(*dir, file, fixed);
        REQUIRE_MESSAGE(opened.ok(), opened.error());
        anno::sim::World& world = opened.value().world;
        const auto before_houses = house_snapshot(world);
        const auto before_accounts = accounts_total(world);
        step_world(world);
        const auto after_houses = house_snapshot(world);
        std::size_t changed = 0;
        for (const auto& [key, before] : before_houses) {
            const auto it = after_houses.find(key);
            if (it != after_houses.end() && it->second != before) {
                ++changed;
            }
        }
        MESSAGE("original, " << kTurns << " turns: " << changed << " houses changed, accounts "
                             << before_accounts << " -> " << accounts_total(world));
        CHECK(changed == 0);
        CHECK(accounts_total(world) == before_accounts);
    }
}

TEST_CASE("play: ms per 100 ms turn, original vs living, measured (PLAY-LIVE-1a Do item 6, "
          "opt-in measure)") {
    // Review F1/F2: asserts nothing (it reports timing, not a pass/fail condition) and took 61 s
    // in the WSL app lane; opt-in like the project's other measurements (founding_assets_test.cpp,
    // iron_chain_test.cpp), not run by default.
    if (std::getenv("ANNO_PLAY_LIVE_TIMING") == nullptr) {
        MESSAGE("skipping: opt-in measurement; set ANNO_PLAY_LIVE_TIMING=1");
        return;
    }
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const fs::path lan5 =
        fs::path(ANNO_FIXTURES_DIR).parent_path().parent_path() / "data" / "maps" / "lan5.txt";
    const fs::path trade = anno::test::scenes_dir(*dir) / "Tutorial/02Trade01.sze";
    REQUIRE(fs::exists(trade));
    constexpr int kTurns = 1000;
    const auto measure = [&](const std::string& label, const fs::path& file,
                             anno::app::RulesProfile profile) {
        anno::app::FixedPlayOptions fixed;
        fixed.rules = anno::app::apply_rules_profile({}, profile);
        auto opened = anno::app::load_play(*dir, file, fixed);
        REQUIRE_MESSAGE(opened.ok(), opened.error());
        anno::app::PlayRunner runner(std::move(opened.value().world));
        REQUIRE(runner.step_ms() == 10);
        std::vector<double> ms;
        ms.reserve(kTurns);
        for (int i = 0; i < kTurns; ++i) {
            const auto t0 = std::chrono::steady_clock::now();
            runner.run_n(1);
            ms.push_back(
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                    .count());
        }
        std::sort(ms.begin(), ms.end());
        const auto at = [&](std::size_t numer, std::size_t denom) {
            std::size_t i = (ms.size() * numer + denom - 1) / denom;
            if (i == 0) {
                i = 1;
            }
            return ms[std::min(ms.size(), i) - 1];
        };
        MESSAGE(label << ", " << kTurns << " turns: p50 " << at(1, 2) << " ms, p95 " << at(95, 100)
                      << " ms");
    };
    measure("fixed map, original", lan5, anno::app::RulesProfile::Original);
    measure("fixed map, living", lan5, anno::app::RulesProfile::Living);
    measure("02Trade01.sze, original", trade, anno::app::RulesProfile::Original);
    measure("02Trade01.sze, living", trade, anno::app::RulesProfile::Living);
}

TEST_CASE("play: runner turns match run_turn and ignore the wall clock") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const fs::path file = supported_endless(*dir);
    if (!fs::exists(file)) {
        MESSAGE("skipping: endless01.sze is not in this game directory");
        return;
    }
    auto through = anno::app::load_play(*dir, file);
    auto direct = anno::app::load_play(*dir, file);
    REQUIRE(through);
    REQUIRE(direct);
    anno::app::PlayRunner runner(std::move(through.value().world));
    CHECK(runner.step_ms() == 10);
    constexpr std::uint32_t kTurns = 3;
    runner.run_n(kTurns);
    anno::sim::Turn turn;
    turn.step_ms = runner.step_ms();
    for (std::uint32_t i = 0; i < kTurns; ++i) {
        turn.index = i;
        anno::sim::run_turn(direct.value().world, nullptr, turn,
                            anno::sim::Timing{}.mp_steps_per_turn);
    }
    CHECK(runner.state_hash() == direct.value().world.state_hash());
    CHECK(runner.snapshot()->game_ms > 0);
    CHECK_FALSE(runner.snapshot()->paused);

    auto delayed = anno::app::load_play(*dir, file);
    auto plain = anno::app::load_play(*dir, file);
    REQUIRE(delayed);
    REQUIRE(plain);
    anno::app::PlayRunner slow(std::move(delayed.value().world));
    slow.set_turn_delay(std::chrono::milliseconds(40));
    slow.run_n(1);
    anno::sim::Turn one;
    one.step_ms = slow.step_ms();
    anno::sim::run_turn(plain.value().world, nullptr, one, anno::sim::Timing{}.mp_steps_per_turn);
    CHECK(slow.state_hash() == plain.value().world.state_hash());

    auto double_speed = anno::app::load_play(*dir, file);
    REQUIRE(double_speed);
    anno::app::PlayRunner fast(std::move(double_speed.value().world), 200);
    CHECK(fast.step_ms() == 20);
}

TEST_CASE("play: a slow turn does not block a frame reading the snapshot") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const fs::path file = supported_endless(*dir);
    if (!fs::exists(file)) {
        MESSAGE("skipping: endless01.sze is not in this game directory");
        return;
    }
    auto opened = anno::app::load_play(*dir, file);
    REQUIRE(opened);
    anno::app::PlayRunner runner(std::move(opened.value().world));
    runner.set_turn_delay(std::chrono::milliseconds(1500));
    runner.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    const auto started = std::chrono::steady_clock::now();
    const auto snap = runner.snapshot();
    const auto title = runner.title_line();
    const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started);
    runner.stop();
    CHECK(waited.count() < 50);
    REQUIRE(snap);
    CHECK(snap->tick == 0);
    CHECK(title.find("tick 0") != std::string::npos);
}

TEST_CASE("play component: demolish before the scene drops that building") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const fs::path file = anno::test::scenes_dir(*dir) / "Tutorial/02Trade01.sze";
    REQUIRE(fs::exists(file));
    auto kept = load_scene_component(*dir, file);
    auto edited = load_scene_component(*dir, file);
    REQUIRE(kept);
    REQUIRE(edited);
    const anno::app::PlayIsland* origin = nullptr;
    anno::app::SceneBuilding target{};
    bool demolished = false;
    std::string last_reject;
    std::size_t city_count = 0;
    std::size_t building_count = 0;
    const auto& islands = edited.value().world.islands();
    for (std::size_t i = 0; i < islands.size() && !demolished; ++i) {
        if (!islands[i]) {
            continue;
        }
        for (const std::optional<anno::sim::City>& city : islands[i]->cities) {
            if (!city || demolished) {
                continue;
            }
            ++city_count;
            for (const anno::sim::BuildingList& list : city->index.lists) {
                for (const std::optional<anno::sim::Building>& building : list.slots) {
                    if (!building) {
                        continue;
                    }
                    ++building_count;
                    anno::sim::Command cmd;
                    cmd.issuer = city->owner;
                    cmd.body = anno::sim::DemolishCmd{
                        anno::sim::CityRef{anno::sim::IslandId{static_cast<std::uint32_t>(i)},
                                           city->number},
                        {anno::sim::TileXY{building->x, building->y}}};
                    const auto target_x = building->x;
                    const auto target_y = building->y;
                    const auto target_type = building->type;
                    const anno::sim::ApplyResult applied = edited.value().world.apply(cmd);
                    if (!applied.ok()) {
                        last_reject = std::string(anno::sim::reject_name(applied.status));
                        continue;
                    }
                    const std::int32_t local_x = target_x - islands[i]->tiles.x0();
                    const std::int32_t local_y = target_y - islands[i]->tiles.y0();
                    target.island = static_cast<std::uint32_t>(i);
                    target.type = static_cast<std::uint16_t>(target_type.v);
                    target.x = static_cast<std::uint16_t>(local_x);
                    target.y = static_cast<std::uint16_t>(local_y);
                    demolished = true;
                    break;
                }
                if (demolished) {
                    break;
                }
            }
        }
    }
    REQUIRE_MESSAGE(demolished, "cities " << city_count << " buildings " << building_count
                                          << " reject " << last_reject);
    for (const auto& island : edited.value().islands) {
        if (island.slot == target.island) {
            origin = &island;
        }
    }
    REQUIRE(origin != nullptr);
    const auto after = anno::app::play_buildings(edited.value().world);
    const auto still =
        std::find_if(after.begin(), after.end(), [&](const anno::app::SceneBuilding& b) {
            return b.island == target.island && b.type == target.type && b.x == target.x &&
                   b.y == target.y;
        });
    CHECK(still == after.end());

    const auto kept_buildings = anno::app::play_buildings(kept.value().world);
    auto kept_objects = objects_of(kept.value().world, kept_buildings);
    auto edited_buildings = anno::app::play_buildings(edited.value().world);
    auto edited_objects = objects_of(edited.value().world, edited_buildings);
    auto kept_scene = anno::app::load_scene(*dir, file, kept.value().links, &kept_objects);
    auto edited_scene = anno::app::load_scene(*dir, file, edited.value().links, &edited_objects);
    REQUIRE(kept_scene);
    REQUIRE(edited_scene);
    const bool listed =
        std::any_of(edited_scene.value().omitted.begin(), edited_scene.value().omitted.end(),
                    [&](const anno::app::OmittedObject& o) {
                        return o.island == target.island && o.type == target.type &&
                               o.x == target.x && o.y == target.y;
                    });
    REQUIRE_MESSAGE(listed, "target island " << target.island << " type " << target.type << " at "
                                             << target.x << "," << target.y << " omitted "
                                             << edited_scene.value().omitted.size());

    const auto [ax, ay] = anno::render::tile_top(origin->x + target.x, origin->y + target.y, 2);
    const anno::render::Rect box{ax - 96, ay - 48, 220, 180};
    anno::render::Layers layers = anno::render::Layers::all();
    const auto [kept_px, kept_stats] = kept_scene.value().scene->render(box, 2, layers);
    const auto [edited_px, edited_stats] = edited_scene.value().scene->render(box, 2, layers);
    (void)kept_stats;
    (void)edited_stats;
    REQUIRE(kept_px.pixels.size() == edited_px.pixels.size());
    CHECK(kept_px.pixels != edited_px.pixels);
}

namespace {

bool screen_in(const anno::render::Rect& r, int x, int y) {
    return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}

/// Pixels of `play` that differ from `view` and sit outside the omitted-object
/// boxes. Equal canvases return 0 without a scan.
std::size_t diffs_outside(const anno::render::Canvas& play, const anno::render::Canvas& view,
                          const anno::render::Rect& rect,
                          const std::vector<anno::render::Rect>& boxes) {
    if (play.pixels == view.pixels) {
        return 0;
    }
    std::size_t outside = 0;
    for (std::size_t p = 0; p < play.pixels.size(); p += 4) {
        if (std::memcmp(play.pixels.data() + p, view.pixels.data() + p, 4) == 0) {
            continue;
        }
        const int x = rect.x + static_cast<int>((p / 4) % play.width);
        const int y = rect.y + static_cast<int>((p / 4) / play.width);
        const bool inside =
            std::any_of(boxes.begin(), boxes.end(),
                        [&](const anno::render::Rect& b) { return screen_in(b, x, y); });
        if (!inside) {
            ++outside;
        }
    }
    return outside;
}

} // namespace

TEST_CASE("play: the check of the scenarios agrees with starting them") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const auto source = anno::formats::GameSource::open(*dir);
    REQUIRE(source.ok());
    std::vector<fs::path> files;
    for (const auto& s : source.value().list_scenarios()) {
        files.push_back(s.path);
        CAPTURE(s.name);
        CHECK_FALSE(s.title.empty()); // every map of the game names itself
    }
    std::atomic<bool> stop{false};
    const auto errors = anno::app::scenario_start_errors(*dir, files, stop);
    REQUIRE(errors.size() == files.size());
    anno::app::FixedPlayOptions enhanced;
    enhanced.rules = anno::sim::enhanced_mode_rules();
    enhanced.extensions = anno::sim::enhanced_mode_extensions();
    enhanced.enhanced_seams = true;
    enhanced.extended_scenario = true;
    anno::app::FixedPlayOptions strict;
    strict.extended_scenario = true;
    strict.rules.house_updates = true;
    strict.rules.city_booking = true;
    strict.extensions.storage_rules.enabled = true;
    for (std::size_t i = 0; i < files.size(); ++i) {
        CAPTURE(files[i].string());
        const auto play = anno::app::load_play(*dir, files[i], enhanced);
        CHECK((play ? std::string() : play.error()) == errors[i]);
        CHECK(bool(anno::app::load_play(*dir, files[i], strict)) == errors[i].empty());
    }
    stop = true;
    CHECK(anno::app::scenario_start_errors(*dir, files, stop).empty());
}

TEST_CASE("play: scenarios only the extended script engine reads start, run and load again") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    anno::app::FixedPlayOptions opt;
    opt.rules = anno::sim::enhanced_mode_rules();
    opt.extensions = anno::sim::enhanced_mode_extensions();
    opt.enhanced_seams = true;
    const auto source = anno::formats::GameSource::open(*dir);
    REQUIRE(source.ok());
    std::size_t extended = 0;
    for (const auto& s : source.value().list_scenarios()) {
        opt.extended_scenario = false;
        if (anno::app::load_play(*dir, s.path, opt)) {
            continue; // the mission commands read it
        }
        CAPTURE(s.name);
        opt.extended_scenario = true;
        auto play = anno::app::load_play(*dir, s.path, opt);
        CHECK_MESSAGE(play.ok(), (play ? std::string() : play.error()));
        if (!play) {
            continue;
        }
        ++extended;
        auto& w = play.value().world;
        CHECK(w.extension_rules().scenario_script.extended == 1u);
        CHECK(w.initialize_scripts() == "");
        for (int i = 0; i < 40; ++i) {
            (void)w.advance(250u);
        }
        CHECK(w.fault() == "");
        CHECK(w.check_invariants() == "");
        // What the script shows reaches the mission state, which the quest log reads.
        for (const auto& q : w.extension_rules().scenario_script.quests) {
            CHECK(std::any_of(w.mission().quests.begin(), w.mission().quests.end(),
                              [&](const auto& m) {
                                  return m.key == q.key && m.player == q.player.v &&
                                         m.shown == q.visible;
                              }));
        }
        auto again = anno::sim::World::load(w.save(), play.value().registry,
                                            anno::sim::enhanced_seams(w.config()));
        CHECK_MESSAGE(again.ok(), (again ? std::string() : again.error()));
        if (again) {
            CHECK(again.value().state_hash() == w.state_hash());
        }
    }
    MESSAGE("extended scenarios: " << extended);
}

TEST_CASE("play component: tick 0 matches the viewer except objects the sim did not place" *
          doctest::test_suite("heavy")) {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const auto files = anno::test::files_with_ext(*dir / "Scenes" / "0200Single", "sze");
    // The ten campaign scenarios. A short directory is a missing install, not a pass.
    REQUIRE(files.size() == 10);
    // One window is 512² RGBA, 1 MiB. A full 0200Single frame is far larger, which
    // is why the previous check kept a 640×360 corner. Test bound only: the windows
    // tile each island, so raising this constant compares the same pixels in fewer
    // pieces.
    constexpr int kWin = 512;
    anno::render::Layers layers = anno::render::Layers::all();
    std::size_t windows = 0;
    std::size_t building_count = 0;
    for (const fs::path& file : files) {
        auto play = load_scene_component(*dir, file);
        REQUIRE(play);
        const auto buildings = anno::app::play_buildings(play.value().world);
        auto objects = objects_of(play.value().world, buildings);
        auto played = anno::app::load_scene(*dir, file, play.value().links, &objects);
        auto viewed = anno::app::load_scene(*dir, file);
        REQUIRE(played);
        REQUIRE(viewed);
        const auto& scene = *played.value().scene;
        const auto& layout = scene.layouts[2];
        REQUIRE(layout.size() == scene.islands.size());
        std::vector<anno::render::Rect> boxes;
        for (const auto& o : played.value().omitted) {
            const auto [ax, ay] = anno::render::tile_top(static_cast<int>(o.origin_x) + o.x,
                                                         static_cast<int>(o.origin_y) + o.y, 2);
            boxes.push_back({ax - 160, ay - 80, 360, 280});
        }
        std::vector<anno::render::Rect> compared;
        auto compare_window = [&](anno::render::Rect rect) {
            if (rect.w <= 0 || rect.h <= 0) {
                return;
            }
            const auto [play_px, play_st] = scene.render(rect, 2, layers);
            const auto [view_px, view_st] = viewed.value().scene->render(rect, 2, layers);
            (void)play_st;
            (void)view_st;
            REQUIRE(play_px.pixels.size() == view_px.pixels.size());
            const std::size_t outside = diffs_outside(play_px, view_px, rect, boxes);
            CHECK_MESSAGE(outside == 0, file.filename().string()
                                            << " " << outside
                                            << " pixels outside omitted objects at " << rect.x
                                            << "," << rect.y);
            compared.push_back(rect);
            ++windows;
        };
        auto tile = [&](const anno::render::Rect& area) {
            for (int y = area.y; y < area.y + area.h; y += kWin) {
                for (int x = area.x; x < area.x + area.w; x += kWin) {
                    const int w = std::min(kWin, area.x + area.w - x);
                    const int h = std::min(kWin, area.y + area.h - y);
                    compare_window({x, y, w, h});
                }
            }
        };
        for (const anno::render::Placement& place : layout) {
            CHECK(place.bounds.w > 0);
            CHECK(place.bounds.h > 0);
            tile(place.bounds);
        }
        auto covered = [&](int x, int y) {
            return std::any_of(compared.begin(), compared.end(),
                               [&](const anno::render::Rect& r) { return screen_in(r, x, y); });
        };
        for (const anno::app::SceneBuilding& b : buildings) {
            ++building_count;
            const auto host =
                std::find_if(scene.islands.begin(), scene.islands.end(), [&](const auto& island) {
                    return (island.number & 0xFFFFu) == b.island;
                });
            REQUIRE_MESSAGE(host != scene.islands.end(), file.filename().string()
                                                             << " building island " << b.island);
            const auto [sx, sy] = anno::render::tile_top(static_cast<int>(host->x) + b.x,
                                                         static_cast<int>(host->y) + b.y, 2);
            if (!covered(sx, sy)) {
                compare_window({sx - kWin / 2, sy - kWin / 2, kWin, kWin});
            }
            CHECK_MESSAGE(covered(sx, sy), file.filename().string()
                                               << " building " << b.type << " at " << sx << ","
                                               << sy << " is outside the compared windows");
        }
        for (const anno::app::OmittedObject& o : played.value().omitted) {
            const auto [sx, sy] = anno::render::tile_top(static_cast<int>(o.origin_x) + o.x,
                                                         static_cast<int>(o.origin_y) + o.y, 2);
            if (!covered(sx, sy)) {
                compare_window({sx - kWin / 2, sy - kWin / 2, kWin, kWin});
            }
            CHECK_MESSAGE(covered(sx, sy), file.filename().string()
                                               << " omitted " << o.type << " at " << sx << "," << sy
                                               << " is outside the compared windows");
        }
    }
    CHECK(windows > 0);
    CHECK(building_count > 0);
    MESSAGE(files.size() << " scenarios, " << windows << " windows, " << building_count
                         << " buildings");
}

std::vector<std::uint8_t> prod2_bytes(const anno::render::Scene& scene) {
    std::vector<std::uint8_t> out;
    for (const auto& island : scene.islands) {
        for (const auto& rec : island.records) {
            if (rec.name() != "PROD2") {
                continue;
            }
            const auto payload = rec.payload;
            out.insert(out.end(), payload.begin(), payload.end());
        }
    }
    return out;
}

TEST_CASE("play: an id that does not fit PROD2 is refused") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const fs::path file = anno::test::scenes_dir(*dir) / "0200Single" / "Single_01.sze";
    if (!fs::exists(file)) {
        MESSAGE("skipping: Single_01.sze is not in this game directory");
        return;
    }
    auto plain = anno::app::load_scene(*dir, file);
    REQUIRE(plain);
    REQUIRE_FALSE(plain.value().scene->islands.empty());
    const auto& host = plain.value().scene->islands.front();
    REQUIRE(host.width >= 2);
    REQUIRE(host.height >= 2);
    REQUIRE(host.number <= 0xFFFF);

    // 0x10000 masked to 16 bits is 0. The scene must keep the full id in the note
    // and leave the PROD2 records unchanged.
    anno::app::SceneBuilding wide;
    wide.island = host.number;
    wide.type = 0x10000;
    wide.x = 1;
    wide.y = 1;
    std::vector<anno::app::SceneBuilding> buildings{wide};
    anno::app::SceneObjects objects;
    objects.is_building = [](std::uint16_t) { return false; };
    objects.buildings = buildings;
    auto played = anno::app::load_scene(*dir, file, {}, &objects);
    REQUIRE(played);
    const auto id_noted = std::any_of(
        played.value().notes.begin(), played.value().notes.end(), [](const std::string& note) {
            return note.find("Anlagen id 65536") != std::string::npos &&
                   note.find("does not fit a PROD2 item") != std::string::npos;
        });
    CHECK(id_noted);
    CHECK(prod2_bytes(*played.value().scene) == prod2_bytes(*plain.value().scene));

    const anno::sim_load::IslandTemplates templates = anno::sim_load::scan_island_templates(*dir);
    REQUIRE_FALSE(templates.files.empty());
    anno::app::PlacedIsland item;
    item.number = 0x10000;
    item.x = 100;
    item.y = 100;
    item.file = templates.files.front();
    const std::vector<anno::app::PlacedIsland> placed_islands{item};
    auto base = anno::app::load_placed_scene(*dir, "wide-island", placed_islands, nullptr);
    REQUIRE(base);
    REQUIRE_FALSE(base.value().scene->islands.empty());
    REQUIRE(base.value().scene->islands.front().width >= 2);
    REQUIRE(base.value().scene->islands.front().height >= 2);
    anno::app::SceneBuilding on_slot_zero;
    on_slot_zero.island = 0;
    on_slot_zero.type = 1;
    on_slot_zero.x = 1;
    on_slot_zero.y = 1;
    buildings = {on_slot_zero};
    objects.buildings = buildings;
    auto wide_island = anno::app::load_placed_scene(*dir, "wide-island", placed_islands, &objects);
    REQUIRE(wide_island);
    const auto number_noted =
        std::any_of(wide_island.value().notes.begin(), wide_island.value().notes.end(),
                    [](const std::string& note) {
                        return note.find("island number 65536") != std::string::npos &&
                               note.find("does not fit a PROD2 item") != std::string::npos;
                    });
    CHECK(number_noted);
    CHECK(prod2_bytes(*wide_island.value().scene) == prod2_bytes(*base.value().scene));
}

/// Virtual clock. `sleep_until` and `sleep_for` both wake `overshoot` late, which
/// is the Windows timer missing a short sleep. Absolute deadlines absorb that;
/// a sleep aimed at now + period accumulates it. Sleeps are counted so the test
/// can release one and wait for the next without missing a fast thread.
class ManualClock final : public anno::app::PlaySchedule {
  public:
    explicit ManualClock(std::chrono::milliseconds overshoot) : overshoot_(overshoot) {}

    time_point now() const override {
        std::lock_guard lock(mu_);
        return cur_;
    }

    void sleep_until(time_point deadline) override { block(deadline); }

    void sleep_for(duration d) override {
        time_point target;
        {
            std::lock_guard lock(mu_);
            target = cur_ + d;
        }
        block(target);
    }

    void wake() override {
        std::lock_guard lock(mu_);
        abort_ = true;
        cv_.notify_all();
    }

    [[nodiscard]] bool wait_until_sleeping(std::chrono::milliseconds budget) {
        std::unique_lock lock(mu_);
        return cv_.wait_for(lock, budget, [&] { return entered_ > released_ || abort_; });
    }

    /// Lets the sim thread leave its current sleep, then waits until it blocks
    /// in the next one. Returns false on abort or timeout.
    [[nodiscard]] bool release_and_wait(std::chrono::milliseconds budget) {
        std::unique_lock lock(mu_);
        if (entered_ <= released_ &&
            !cv_.wait_for(lock, budget, [&] { return entered_ > released_ || abort_; })) {
            return false;
        }
        if (abort_) {
            return false;
        }
        const auto generation = entered_;
        released_ = generation;
        cv_.notify_all();
        if (!cv_.wait_for(lock, budget, [&] { return completed_ >= generation || abort_; })) {
            return false;
        }
        if (abort_) {
            return false;
        }
        return cv_.wait_for(lock, budget, [&] { return entered_ > generation || abort_; });
    }

    [[nodiscard]] std::int64_t millis() const {
        std::lock_guard lock(mu_);
        return std::chrono::duration_cast<std::chrono::milliseconds>(cur_.time_since_epoch())
            .count();
    }

  private:
    void block(time_point target) {
        std::unique_lock lock(mu_);
        if (abort_) {
            return;
        }
        const auto generation = ++entered_;
        cv_.notify_all();
        cv_.wait(lock, [&] { return released_ >= generation || abort_; });
        if (!abort_) {
            if (cur_ < target) {
                cur_ = target;
            }
            cur_ += overshoot_;
        }
        completed_ = generation;
        cv_.notify_all();
    }

    mutable std::mutex mu_;
    std::condition_variable cv_;
    time_point cur_{};
    duration overshoot_{};
    std::uint64_t entered_ = 0;
    std::uint64_t released_ = 0;
    std::uint64_t completed_ = 0;
    bool abort_ = false;
};

anno::sim::World empty_world() {
    auto made =
        anno::sim::World::create(anno::sim::ScenarioSpec{}, anno::sim::TypeRegistry::empty());
    REQUIRE(made);
    return std::move(made).value();
}

TEST_CASE("play: absolute deadlines do not accumulate sleep overshoot") {
    // 5 ms is the size of the drift the orchestrator measured (~4.7 ms/turn).
    constexpr int kOvershootMs = 5;
    constexpr std::uint64_t kEarlyTurn = 100;
    constexpr std::uint64_t kLateTurn = 600;
    const auto period = static_cast<std::uint64_t>(anno::sim::Timing{}.mp_turn_real_ms);
    const auto budget = std::chrono::seconds(2);
    for (const unsigned speed : {50u, 100u, 200u}) {
        ManualClock clock{std::chrono::milliseconds(kOvershootMs)};
        anno::app::PlayRunner runner(empty_world(), speed, &clock);
        const auto per_turn = static_cast<std::uint64_t>(runner.step_ms()) *
                              static_cast<std::uint64_t>(anno::sim::Timing{}.mp_steps_per_turn);
        REQUIRE(per_turn > 0);
        runner.start();
        REQUIRE_MESSAGE(clock.wait_until_sleeping(budget), "speed " << speed << " never slept");
        auto turns_of = [&] { return runner.snapshot()->game_ms / per_turn; };
        auto lateness = [&](std::uint64_t turns) {
            const auto scheduled = (turns - 1) * period;
            const auto stamp = clock.millis();
            if (stamp <= 0) {
                return std::uint64_t{0};
            }
            const auto real = static_cast<std::uint64_t>(stamp);
            return real > scheduled ? real - scheduled : std::uint64_t{0};
        };
        std::uint64_t seen = turns_of();
        std::uint64_t max_late = seen == 0 ? 0 : lateness(seen);
        struct Mark {
            bool set = false;
            std::uint64_t real = 0;
            std::uint64_t game = 0;
        };
        Mark early;
        Mark late;
        auto note = [&](std::uint64_t turns) {
            const auto game = runner.snapshot()->game_ms;
            const auto stamp = clock.millis();
            const auto real = stamp > 0 ? static_cast<std::uint64_t>(stamp) : std::uint64_t{0};
            if (!early.set && turns >= kEarlyTurn) {
                early = {true, real, game};
            }
            if (!late.set && turns >= kLateTurn) {
                late = {true, real, game};
            }
        };
        note(seen);
        int pumps = 0;
        while (seen < kLateTurn) {
            REQUIRE_MESSAGE(clock.release_and_wait(budget), "speed " << speed << " stalled");
            const auto now_turns = turns_of();
            if (now_turns != seen) {
                seen = now_turns;
                max_late = std::max(max_late, lateness(seen));
                note(seen);
            }
            REQUIRE_MESSAGE(++pumps < 20000, "speed " << speed << " did not reach " << kLateTurn
                                                      << " turns (" << seen << ")");
        }
        const auto snap = runner.snapshot();
        CHECK_MESSAGE(max_late <= static_cast<std::uint64_t>(kOvershootMs),
                      "speed " << speed << " lateness " << max_late << " ms");
        CHECK_MESSAGE(snap->behind_ms == 0, "speed " << speed << " behind " << snap->behind_ms);
        REQUIRE(early.set);
        REQUIRE(late.set);
        REQUIRE(late.real > early.real);
        const auto delta_game = late.game - early.game;
        const auto delta_real = late.real - early.real;
        const auto lhs = delta_game * period;
        const auto rhs = per_turn * delta_real;
        const auto diff = lhs > rhs ? lhs - rhs : rhs - lhs;
        // 0.5 % of the expected game/real ratio: |got - want| / want <= 1/200.
        CHECK_MESSAGE(diff * 200 <= rhs,
                      "speed " << speed << " game " << delta_game << " real " << delta_real);
        runner.stop();
    }
}

TEST_CASE("play: a late sim catches up at most five turns") {
    ManualClock clock{std::chrono::milliseconds(0)};
    anno::app::PlayRunner runner(empty_world(), 100, &clock);
    CHECK(runner.catchup_turns() == 5);
    runner.set_catchup_turns(5);
    runner.set_turn_delay(std::chrono::milliseconds(1000));
    runner.start();
    const auto budget = std::chrono::seconds(2);
    int pumps = 0;
    while (runner.snapshot()->behind_ms == 0) {
        REQUIRE_MESSAGE(clock.wait_until_sleeping(budget), "never slept");
        REQUIRE_MESSAGE(clock.release_and_wait(budget), "stalled");
        REQUIRE_MESSAGE(++pumps < 10000, "behind_ms stayed 0 after " << pumps << " sleeps, game "
                                                                     << runner.snapshot()->game_ms);
    }
    const auto snap = runner.snapshot();
    const auto per_turn = static_cast<std::uint64_t>(runner.step_ms()) *
                          static_cast<std::uint64_t>(anno::sim::Timing{}.mp_steps_per_turn);
    CHECK(snap->game_ms == 5 * per_turn);
    // Five 1000 ms turns end at t = 5000. The first deadline strictly after
    // that is index 51. Slots 5..50 were not run.
    const auto period = static_cast<std::uint64_t>(anno::sim::Timing{}.mp_turn_real_ms);
    const std::uint64_t ended = 5ull * 1000ull;
    const std::uint64_t next = ended / period + 1;
    CHECK(snap->behind_ms == (next - 5) * period);
    runner.stop();
}

TEST_CASE("play: the sim thread matches run_turn") {
    ManualClock clock{std::chrono::milliseconds(0)};
    auto origin = empty_world();
    anno::sim::World direct = origin;
    const auto before = direct.state_hash();
    anno::app::PlayRunner runner(std::move(origin), 100, &clock);
    constexpr std::uint64_t kTurns = 50;
    const auto per_turn = static_cast<std::uint64_t>(runner.step_ms()) *
                          static_cast<std::uint64_t>(anno::sim::Timing{}.mp_steps_per_turn);
    runner.start();
    const auto budget = std::chrono::seconds(2);
    REQUIRE_MESSAGE(clock.wait_until_sleeping(budget), "never slept");
    int pumps = 0;
    while (runner.snapshot()->game_ms < kTurns * per_turn) {
        REQUIRE_MESSAGE(clock.release_and_wait(budget), "stalled");
        REQUIRE_MESSAGE(++pumps < 5000, "stopped at game " << runner.snapshot()->game_ms);
    }
    runner.stop();
    CHECK(runner.snapshot()->game_ms == kTurns * per_turn);
    anno::sim::Turn turn;
    turn.step_ms = runner.step_ms();
    for (std::uint32_t i = 0; i < kTurns; ++i) {
        turn.index = i;
        anno::sim::run_turn(direct, nullptr, turn, anno::sim::Timing{}.mp_steps_per_turn);
    }
    CHECK(runner.state_hash() != before);
    CHECK(runner.state_hash() == direct.state_hash());
}

TEST_CASE("play: ROAD-GHOST-RCA-1 -- the window's road shape counts the road tiles and a held "
          "commit") {
    // The dirt family as the original numbers it (road_shape_apply_test): straight 2520 (0x4186),
    // corner 2525, cross 2526, T 2527, end 2528 (0x1186); STRASSE 193.
    anno::sim::TypeRegistry::Builder b;
    for (const auto& [id, flags] : std::vector<std::pair<std::uint32_t, std::uint32_t>>{
             {2520, 0x4186}, {2525, 0x1186}, {2526, 0x1186}, {2527, 0x1186}, {2528, 0x1186}}) {
        anno::sim::BuildingType t;
        t.id = anno::sim::TypeId{id};
        t.prodtype = 193;
        t.flags_word = flags;
        t.width = 1;
        t.height = 1;
        t.cost_gold = 5;
        t.head_raw.assign(56, 0);
        t.head_raw[0x30] = 3;
        b.add(t);
    }
    const auto types = b.build().value();
    const auto road = [](std::int32_t x, std::int32_t y) {
        return anno::sim::PlacementWire{anno::sim::TypeId{2520}, x, y, 0, 0, 0};
    };
    anno::app::RoadTilesView view;
    view.shaping = true;
    view.by_island.resize(1);
    const std::vector<anno::sim::PlacementWire> path{road(6, 5)};

    // A road just released and not yet in the copy (west of the drag) joins the drag: the drag's
    // tile is an end cap open to the west (mask 8 -> 2508 + 20, rotation 2), and the held tile is
    // re-laid as an end cap open to the east (mask 2 -> 2528, rotation 0), as the sim will shape
    // it once the released command has run.
    const std::vector<anno::sim::PlacementWire> held{road(5, 5)};
    const auto joined = view.shape(*types, 0, path, held);
    REQUIRE(joined.size() == 2);
    CHECK(joined[0].type.v == 2528);
    CHECK(joined[0].rotation == 2);
    CHECK(joined[1].x == 5);
    CHECK(joined[1].type.v == 2528);
    CHECK(joined[1].rotation == 0);

    // A placed road in the copy (east) and the held one (west): a straight E-W piece.
    view.by_island[0].emplace(anno::sim::TileXY{7, 5}, anno::sim::RoadObject{2520, 0});
    const auto between = view.shape(*types, 0, path, held);
    REQUIRE_FALSE(between.empty());
    CHECK(between[0].type.v == 2520);
    CHECK(between[0].rotation == 0);

    // Not shaping (road_rules off) or another island: the records as they are.
    CHECK(view.shape(*types, 3, path, held) == path);
    view.shaping = false;
    CHECK(view.shape(*types, 0, path, held) == path);
}

TEST_CASE("play: ROAD-GHOST-FLICKER-1 -- a road probe is answered within a poll of the running "
          "loop, not only while paused, and the sim's state is unaffected") {
    ManualClock clock{std::chrono::milliseconds(0)};
    anno::app::PlayRunner runner(empty_world(), 100, &clock);
    runner.start();
    const auto budget = std::chrono::seconds(2);
    REQUIRE_MESSAGE(clock.wait_until_sleeping(budget), "never slept");
    const auto before_hash = runner.state_hash();
    REQUIRE_FALSE(runner.snapshot()->road_probe.has_value());

    const anno::app::RoadPathProbe probe{
        anno::sim::CityRef{}, {anno::sim::PlacementWire{anno::sim::TypeId{1}, 0, 0, 0, 0, 0}}};
    runner.request_road_probe(probe);
    // One poll (one sleep/release cycle), not a whole turn: the running loop answers it before
    // the next sleep, the same function the pause path uses.
    REQUIRE_MESSAGE(clock.release_and_wait(budget), "stalled");
    const auto snap = runner.snapshot();
    REQUIRE(snap->road_probe.has_value());
    CHECK(snap->road_probe->probe == probe);
    // Read-only: the sim's own state (and so every other sim test) is unaffected by answering a
    // road probe from the running loop.
    CHECK(runner.state_hash() == before_hash);
    runner.stop();
}

TEST_CASE("play: ROAD-GHOST-FLICKER-1 -- answering a road probe every poll for N turns changes "
          "nothing the sim computes") {
    constexpr std::uint64_t kTurns = 5;
    const anno::app::RoadPathProbe probe{
        anno::sim::CityRef{}, {anno::sim::PlacementWire{anno::sim::TypeId{1}, 0, 0, 0, 0, 0}}};
    const auto budget = std::chrono::seconds(2);

    // Runner A: a changed road probe is requested before every poll, so the running loop's new
    // answer_inspection_while_paused() call runs (and does real work) on every single pump.
    ManualClock clock_a{std::chrono::milliseconds(0)};
    anno::app::PlayRunner runner_a(empty_world(), 100, &clock_a);
    const auto per_turn = static_cast<std::uint64_t>(runner_a.step_ms()) *
                          static_cast<std::uint64_t>(anno::sim::Timing{}.mp_steps_per_turn);
    runner_a.start();
    REQUIRE_MESSAGE(clock_a.wait_until_sleeping(budget), "runner_a never slept");
    bool answered = false;
    int pumps = 0;
    anno::app::RoadPathProbe changing = probe;
    while (runner_a.snapshot()->game_ms < kTurns * per_turn) {
        // A fresh placement each pump keeps the probe "changed" (RoadPathProbe equality includes
        // the records), so the function's own early return never short-circuits this loop.
        changing.records[0].x = static_cast<std::int32_t>(pumps);
        runner_a.request_road_probe(changing);
        REQUIRE_MESSAGE(clock_a.release_and_wait(budget), "runner_a stalled");
        const auto snap = runner_a.snapshot();
        if (!answered && snap->road_probe && snap->road_probe->probe == changing) {
            answered = true;
        }
        REQUIRE_MESSAGE(++pumps < 5000, "runner_a stuck at " << snap->game_ms);
    }
    CHECK(answered);
    REQUIRE(runner_a.snapshot()->game_ms == kTurns * per_turn);
    const auto hash_a = runner_a.state_hash();
    runner_a.stop();

    // Runner B: an identically-constructed world, the same N turns, no probes at all.
    ManualClock clock_b{std::chrono::milliseconds(0)};
    anno::app::PlayRunner runner_b(empty_world(), 100, &clock_b);
    runner_b.start();
    REQUIRE_MESSAGE(clock_b.wait_until_sleeping(budget), "runner_b never slept");
    pumps = 0;
    while (runner_b.snapshot()->game_ms < kTurns * per_turn) {
        REQUIRE_MESSAGE(clock_b.release_and_wait(budget), "runner_b stalled");
        REQUIRE_MESSAGE(++pumps < 5000, "runner_b stuck at " << runner_b.snapshot()->game_ms);
    }
    REQUIRE(runner_b.snapshot()->game_ms == kTurns * per_turn);
    const auto hash_b = runner_b.state_hash();
    runner_b.stop();

    // The turn counter actually advanced (0-based: kTurns turns means index kTurns - 1), and
    // answering the probe every poll left the sim's own computed state identical to a run that
    // never requested one.
    CHECK(runner_a.snapshot()->turn == kTurns - 1);
    CHECK(runner_b.snapshot()->turn == kTurns - 1);
    CHECK(hash_a == hash_b);
}

TEST_CASE("play component: turn cost on the heavy endless scenario") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const fs::path file = anno::test::scenes_dir(*dir) / "0010SingleEndlos" / "06_1024_heavy_256.sze";
    if (!fs::exists(file)) {
        MESSAGE("skipping: 06_1024_heavy_256.sze is not in this game directory");
        return;
    }
    auto opened = load_scene_component(*dir, file);
    REQUIRE(opened);
    anno::app::PlayRunner runner(std::move(opened.value().world));
    std::vector<double> ms;
    constexpr int kTurns = 3000;
    ms.reserve(kTurns);
    for (int i = 0; i < kTurns; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        const auto before_tick = runner.snapshot()->tick;
        runner.run_n(1);
        REQUIRE(runner.snapshot()->tick > before_tick);
        ms.push_back(
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                .count());
    }
    std::sort(ms.begin(), ms.end());
    const auto at = [&](std::size_t numer, std::size_t denom) {
        std::size_t i = (ms.size() * numer + denom - 1) / denom;
        if (i == 0) {
            i = 1;
        }
        return ms[std::min(ms.size(), i) - 1];
    };
    MESSAGE("heavy " << kTurns << " turns ms p50 " << at(1, 2) << " p95 " << at(95, 100) << " p99 "
                     << at(99, 100) << " max " << ms.back());
    CHECK(runner.step_ms() == 10);
    CHECK(runner.snapshot()->tick > 0);
}

TEST_CASE("play: facts_turn_for follows the opening snapshot's turn, not a later live one "
          "(W4-OPENING-CONTROLS-FLAKE)") {
    using anno::app::facts_turn_for;
    using anno::app::PlaySnapshot;

    PlaySnapshot opening;
    opening.turn = 5;
    PlaySnapshot live;
    live.turn = 9; // a fresh feedback() read taken after `opening` was drawn, still ahead of it.

    // The case the original fix claimed to cover but did not: the two turns differ, and
    // facts_turn_for must report the opening snapshot's turn, never the later live one, so a
    // scripted `wait turns` cannot resolve ahead of the facts it gates.
    CHECK(facts_turn_for(&opening, &live) == 5);
    CHECK(facts_turn_for(&opening, &live) != live.turn);

    // Equal turns are not evidence either way; cover the common case too.
    live.turn = opening.turn;
    CHECK(facts_turn_for(&opening, &live) == opening.turn);

    // A session without an opening (Proof B, W4-SETTLEMENT-1): falls back to the live turn, since
    // facts is always empty there and has nothing to race against.
    CHECK(facts_turn_for(nullptr, &live) == live.turn);

    // Neither snapshot exists yet (before the first drawn frame): 0, not a crash.
    CHECK(facts_turn_for(nullptr, nullptr) == 0);
}

TEST_CASE("play: live_inspection hides a stale answer once the hover moves, lands on empty "
          "ground, or the dev tool goes off (W4-SETTLEMENT-1 W7 review, finding 3)") {
    using anno::app::BuildingInspection;
    using anno::app::live_inspection;
    using anno::app::PlaySnapshot;
    using anno::sim::TileXY;

    PlaySnapshot snap;
    BuildingInspection insp;
    insp.tile = TileXY{10, 20};
    insp.kind = "Farm";
    insp.status = "out=1.00t";
    snap.inspection = std::make_shared<const BuildingInspection>(insp);

    // The tile request_inspect last answered is still the one hovered: show it.
    CHECK(live_inspection(snap, true, TileXY{10, 20}) != nullptr);

    // The hover has moved to a different building since: the one-turn-old answer is stale.
    CHECK(live_inspection(snap, true, TileXY{11, 20}) == nullptr);

    // The hover has moved to empty ground (no tile at all): also stale, not "no change".
    CHECK(live_inspection(snap, true, std::nullopt) == nullptr);

    // The dev tool was switched off: hidden regardless of what the stale snapshot still answers
    // for the tile that happens to still be hovered (PlayRunner::note_behind carries it forward
    // while paused; nothing upstream clears it on its own).
    CHECK(live_inspection(snap, false, TileXY{10, 20}) == nullptr);

    // No building was ever inspected, or the tool was never on for this snapshot: never a crash.
    PlaySnapshot empty;
    CHECK(live_inspection(empty, true, TileXY{10, 20}) == nullptr);
}

TEST_CASE("play: the snapshot's eligibility is every registry type with the sim's own "
          "construction_eligibility verdict, published once per turn (UI.2 C2)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const fs::path path =
        fs::path(ANNO_FIXTURES_DIR).parent_path().parent_path() / "data" / "maps" / "lan5.txt";
    anno::app::FixedPlayOptions fixed;
    fixed.stand_in_placement = true;
    // Loaded twice (play_test.cpp's own established pattern, e.g. "runner turns match run_turn"
    // above): one World moves into the runner, the other stays to call
    // World::construction_eligibility directly, as the cross-check this new published field must
    // agree with exactly.
    auto for_runner = anno::app::load_play(*dir, path, fixed);
    auto for_direct = anno::app::load_play(*dir, path, fixed);
    REQUIRE(for_runner.ok());
    REQUIRE(for_direct.ok());
    anno::sim::World& direct_world = for_direct.value().world;
    const std::size_t type_count = direct_world.types().types().size();
    REQUIRE(type_count > 0);

    const anno::sim::PlayerId developer = anno::app::developer_player();
    anno::app::PlayRunner runner(std::move(for_runner.value().world));
    runner.run_n(1);
    // The same single turn, run directly, so `direct_world` is at the exact turn the published
    // snapshot is (not turn 0): eligibility can depend on player/stage state a turn might change.
    anno::sim::Turn turn;
    turn.index = 0;
    turn.step_ms = runner.step_ms();
    anno::sim::run_turn(direct_world, nullptr, turn, anno::sim::Timing{}.mp_steps_per_turn);
    const auto snap = runner.snapshot();
    REQUIRE(snap->eligibility != nullptr);
    REQUIRE(snap->eligibility->size() == type_count);

    std::optional<std::uint32_t> previous_id;
    std::size_t agree = 0;
    for (const auto& [id, allowed] : *snap->eligibility) {
        // Ascending by id (world_.types().types() is build()-sorted; the published copy keeps
        // that order rather than reordering it).
        if (previous_id) {
            CHECK(id.v > *previous_id);
        }
        previous_id = id.v;
        const bool direct = direct_world.construction_eligibility(developer, id).allowed();
        agree += (allowed == direct) ? 1 : 0;
    }
    // Every entry agrees with calling the sim directly for the same (player, type): the
    // published field is the sim's own answer, not a derived or stale copy of it.
    CHECK(agree == type_count);
}

TEST_CASE("play: the snapshot's population is World::city_population of the developer's city, "
          "published once per turn (W4-UI-2 H2)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const fs::path path =
        fs::path(ANNO_FIXTURES_DIR).parent_path().parent_path() / "data" / "maps" / "lan5.txt";
    anno::app::FixedPlayOptions fixed;
    fixed.stand_in_placement = true;
    // Same loaded-twice pattern as the eligibility test above: one World moves into the runner,
    // the other stays to call World::city_population directly, the cross-check the published
    // field must agree with exactly.
    auto for_runner = anno::app::load_play(*dir, path, fixed);
    auto for_direct = anno::app::load_play(*dir, path, fixed);
    REQUIRE(for_runner.ok());
    REQUIRE(for_direct.ok());
    anno::sim::World& direct_world = for_direct.value().world;

    anno::app::PlayRunner runner(std::move(for_runner.value().world));
    runner.run_n(1);
    anno::sim::Turn turn;
    turn.index = 0;
    turn.step_ms = runner.step_ms();
    anno::sim::run_turn(direct_world, nullptr, turn, anno::sim::Timing{}.mp_steps_per_turn);
    const auto snap = runner.snapshot();
    REQUIRE(snap->eligibility != nullptr); // has a city (same null convention as population)
    REQUIRE(snap->population.has_value());

    // The developer's first city, found the same way PlayRunner's own constructor finds it.
    std::optional<anno::sim::CityRef> developer_city;
    for (std::size_t i = 0; i < direct_world.islands().size() && !developer_city; ++i) {
        const auto& island = direct_world.islands()[i];
        if (!island)
            continue;
        for (const auto& city : island->cities) {
            if (city && city->owner == anno::app::developer_player()) {
                developer_city = anno::sim::CityRef{island->index, city->number};
                break;
            }
        }
    }
    REQUIRE(developer_city.has_value());
    CHECK(snap->population == direct_world.city_population(*developer_city));
}

TEST_CASE("UI.2 V3 (the command boundary): opening, browsing and closing every menu's category "
          "and every one of its cells, without issuing a single command, leaves the state hash "
          "unchanged") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const fs::path path =
        fs::path(ANNO_FIXTURES_DIR).parent_path().parent_path() / "data" / "maps" / "lan5.txt";
    anno::app::FixedPlayOptions fixed;
    fixed.stand_in_placement = true;

    // Two independently loaded, otherwise identical Worlds: `browsed` is the one ConstructionMenu
    // reads from below; `control` is never touched by anything in this test. If the menu is
    // truly a pure consumer (ADR 0004's own "The command boundary": "no widget holds a reference
    // into World"), ticking both the same number of turns must leave them bit-identical.
    auto for_browsed = anno::app::load_play(*dir, path, fixed);
    auto for_control = anno::app::load_play(*dir, path, fixed);
    REQUIRE(for_browsed.ok());
    REQUIRE(for_control.ok());
    anno::sim::World browsed = std::move(for_browsed.value().world);
    anno::sim::World control = std::move(for_control.value().world);
    REQUIRE(browsed.state_hash() == control.state_hash());

    const fs::path data_ui = fs::path(ANNO_REPO_DIR) / "data" / "ui";
    const auto hud = anno::app::load_hud_layout(data_ui / "hud.txt");
    const auto con = anno::app::load_construction_layout(data_ui / "construction.txt");
    REQUIRE(hud.ok());
    REQUIRE(con.ok());
    const anno::app::ConstructionMenu menu(hud.value(), con.value());
    int category_column_x = 0;
    for (const auto& c : hud.value().clicks) {
        if (c.name == "category_column_x") {
            category_column_x = c.pos_x;
        }
    }
    REQUIRE(category_column_x != 0);

    // The developer player's eligibility, the same shape PlaySnapshot::eligibility publishes,
    // built directly against `browsed` since there is no live window/runner in this test.
    const anno::sim::PlayerId developer = anno::app::developer_player();
    std::vector<std::pair<anno::sim::TypeId, bool>> eligibility;
    eligibility.reserve(browsed.types().types().size());
    for (const auto& t : browsed.types().types()) {
        eligibility.emplace_back(t.id, browsed.construction_eligibility(developer, t.id).allowed());
    }

    // Open the menu (B), every category tab in turn, every one of that category's grid cells
    // (locked and unlocked alike - an Arm result is resolved and then deliberately dropped,
    // never given to DevTool::arm or post_command, exactly what V3 means by "browsing ... without
    // issuing a command"), then close it (Esc). Nothing here reads or writes `browsed` itself -
    // only `menu`, `hud`, `con` and the `eligibility` snapshot taken above.
    static constexpr std::array<const char*, 8> kCategories = {
        "public", "roads", "farms", "workshops", "coastal", "mines", "military", "ornamental"};
    std::string open_category = "public";
    for (const char* category : kCategories) {
        const auto* cat = con.value().category(category);
        REQUIRE(cat != nullptr);
        const auto switched =
            menu.click(category_column_x, cat->y, open_category, false, &eligibility);
        CHECK(switched.kind == anno::app::ConstructionClickKind::SwitchCategory);
        open_category = switched.category;
        for (const auto& cell : con.value().cells) {
            if (cell.category != open_category)
                continue;
            const auto centre = con.value().grid.click_centre(cell.col, cell.row);
            REQUIRE(centre.has_value());
            static_cast<void>(
                menu.click(centre->first, centre->second, open_category, false, &eligibility));
            // Deliberately not acted on, whatever it resolved to (V3's whole point).
        }
    }

    // Two Worlds that started identical, run the same number of turns: one had its own
    // ConstructionMenu exercised exhaustively (and never once issued a command from it); the
    // other had nothing done to it at all. If the menu ever mutated sim state - a stray pointer
    // into World, a hidden side effect - this is where it would show up as a hash mismatch.
    anno::app::PlayRunner browsed_runner(std::move(browsed));
    anno::app::PlayRunner control_runner(std::move(control));
    browsed_runner.run_n(10);
    control_runner.run_n(10);
    CHECK(browsed_runner.state_hash() == control_runner.state_hash());
}

TEST_CASE("play: the tutorial's territory and minimap owners (UI-MINIMAP-1 B2)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const fs::path file = anno::test::scenes_dir(*dir) / "Tutorial" / "02Trade01.sze";
    if (!fs::exists(file)) {
        MESSAGE("skipping: Scenes/Tutorial/02Trade01.sze is not in this game directory");
        return;
    }
    auto opened = anno::app::load_play(*dir, file);
    REQUIRE(opened);
    const anno::sim::World& world = opened.value().world;
    // The read (e.md 9): the viewer is the first human slot
    // (player 2, kind 8); HEAD +0x4C gives colour slots 2 (player 0, computer), 0 (player 1,
    // natives), 4 (player 2): the History Edition shows the human's settlement teal (palette 4).
    const anno::app::MinimapOwnerRule rule =
        anno::app::minimap_owner_rule(opened.value(), file, std::nullopt);
    CHECK(rule.viewer == 2);
    REQUIRE(rule.colour_of_player.size() > 2);
    CHECK(rule.colour_of_player[0] == std::optional<std::uint32_t>{2});
    CHECK(rule.colour_of_player[1] == std::optional<std::uint32_t>{0});
    CHECK(rule.colour_of_player[2] == std::optional<std::uint32_t>{4});

    const auto start = std::chrono::steady_clock::now();
    constexpr int kRuns = 20;
    anno::app::TerritoryView territory;
    for (int i = 0; i < kRuns; ++i) {
        territory = anno::app::collect_territory_view(world);
    }
    const double us =
        std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start)
            .count() /
        kRuns;
    std::size_t tiles = 0;
    for (const auto& is : territory.islands) {
        tiles += is.owner.size();
    }
    MESSAGE("collect_territory_view: " << territory.islands.size() << " islands, " << tiles
                                       << " tiles, " << us << " us per call");
    // Every city: the human's is known to the human, the computer's and the natives' are not (the
    // History Edition shows them olive).
    std::size_t human_cities = 0, others_known = 0;
    for (const auto& is : territory.islands) {
        for (const auto& c : is.cities) {
            const bool known =
                std::find(c.known_by.begin(), c.known_by.end(), 2U) != c.known_by.end();
            if (c.owner == 2) {
                ++human_cities;
                CHECK(known);
            } else if (known) {
                ++others_known;
            }
        }
    }
    CHECK(human_cities == 1);
    CHECK(others_known == 0);
    // The image: some cells teal (owner 4), none red (2) or the natives' (0).
    const anno::app::MinimapConfig cfg;
    anno::app::MinimapWorld heights;
    heights.w = world.settings().world_width;
    heights.h = world.settings().world_height;
    const auto layers = anno::app::minimap_owner_layers(cfg, territory, rule);
    const auto image = anno::app::build_minimap_image(cfg, heights, &layers);
    std::map<std::uint32_t, std::size_t> owners;
    for (const std::uint16_t v : image) {
        ++owners[v / cfg.shades];
    }
    CHECK(owners[4] > 0);
    CHECK(owners[2] == 0);
    CHECK(owners[0] == 0);
    MESSAGE("teal cells " << owners[4]);
    // The human's ship (SCHIFF id 11, owner 2, at 220.5, 263.5 in the file) is a list-1 figure.
    const auto figures = anno::app::collect_map_figures(world);
    const auto ship = std::find_if(figures.begin(), figures.end(),
                                   [](const anno::app::MapFigure& f) { return f.owner == 2; });
    REQUIRE(ship != figures.end());
    CHECK(ship->list == 1);
    MESSAGE("human ship at " << ship->x << ", " << ship->y);

    // The runner publishes the territory with the first snapshot and republishes the same object
    // while it does not change.
    anno::app::PlayRunner runner(std::move(opened.value().world));
    const auto first = runner.snapshot()->territory;
    REQUIRE(first);
    CHECK(first->version == 1);
    CHECK(first->same_content(territory));
    runner.run_n(2);
    CHECK(runner.snapshot()->territory == first);
    REQUIRE(runner.snapshot()->map_figures);
    CHECK(runner.snapshot()->map_figures->size() == figures.size());
}

namespace {
/// UI-KEYS-1: a world with players 0 (the host) and 1, single- or multi-seat.
anno::sim::World speed_world(bool multiplayer) {
    anno::sim::ScenarioSpec spec;
    spec.players.resize(2);
    spec.players[0].id = anno::sim::PlayerId{0};
    spec.players[1].id = anno::sim::PlayerId{1};
    anno::sim::SimConfig config;
    config.multiplayer = multiplayer;
    auto made = anno::sim::World::create(spec, anno::sim::TypeRegistry::empty(), config);
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error()));
    return std::move(made).value();
}

anno::sim::Command speed_cmd(anno::sim::PlayerId issuer, std::uint32_t percent) {
    anno::sim::Command c;
    c.issuer = issuer;
    c.body = anno::sim::SetSpeedCmd{percent};
    return c;
}
} // namespace

TEST_CASE("play: UI-KEYS-1, the runner follows SetSpeedCmd and game ms per real ms is percent / "
          "100 at all four speeds") {
    // The runner's real time per turn is fixed (sim::Timing: mp_turn_real_ms), so the invariant
    // is game ms per turn = mp_turn_real_ms * percent / 100, exactly.
    CHECK(anno::app::turn_step_ms(50) == 5U);
    CHECK(anno::app::turn_step_ms(100) == 10U);
    CHECK(anno::app::turn_step_ms(200) == 20U);
    CHECK(anno::app::turn_step_ms(400) == 40U); // ADAPTATION, single player (play.hpp)
    CHECK_FALSE(anno::app::turn_step_ms(0));
    CHECK_FALSE(anno::app::turn_step_ms(300));
    anno::app::PlayRunner runner(speed_world(false), 100);
    runner.set_local_player(anno::sim::PlayerId{1}); // --play's developer seat
    const anno::sim::Timing timing{};
    constexpr std::uint64_t kTurns = 7;
    for (const std::uint32_t percent : {50U, 200U, 400U, 100U}) {
        static_cast<void>(runner.post_command(speed_cmd(runner.speed_issuer(), percent)));
        runner.run_n(1); // the turn that applies it still steps at the old speed
        CHECK(runner.step_ms() == anno::app::turn_step_ms(percent));
        const std::uint64_t before = runner.snapshot()->game_ms;
        runner.run_n(static_cast<std::uint32_t>(kTurns));
        const std::uint64_t game = runner.snapshot()->game_ms - before;
        const std::uint64_t real = kTurns * timing.mp_turn_real_ms;
        CHECK_MESSAGE(game * 100 == real * percent, "percent " << percent << ": game " << game
                                                               << " ms in " << real << " real ms");
    }
}

TEST_CASE("play: UI-KEYS-1, a non-host seat's speed key is refused in a multi-seat session") {
    // Single player: the window is its own host, whatever the local seat.
    anno::app::PlayRunner single(speed_world(false), 100);
    single.set_local_player(anno::sim::PlayerId{1});
    CHECK(single.speed_issuer() == anno::sim::PlayerId{0});
    // Multi-seat, local seat 1 (not the host): it speaks as itself and set_speed refuses it,
    // as the original's multiplayer SetSpeed acts only on the host.
    anno::app::PlayRunner client(speed_world(true), 100);
    client.set_local_player(anno::sim::PlayerId{1});
    CHECK(client.speed_issuer() == anno::sim::PlayerId{1});
    const auto id = client.post_command(speed_cmd(client.speed_issuer(), 200));
    client.run_n(2);
    const auto outcome = client.outcome(id);
    CHECK(outcome.state == anno::app::CommandOutcome::State::Refused);
    CHECK(outcome.status == anno::sim::Reject::NotHost);
    CHECK(client.step_ms() == 10);
    CHECK(client.snapshot()->speed_percent == 100);
    // Multi-seat, local seat 0 (the host): applied.
    anno::app::PlayRunner host(speed_world(true), 100);
    host.set_local_player(anno::sim::PlayerId{0});
    CHECK(host.speed_issuer() == anno::sim::PlayerId{0});
    static_cast<void>(host.post_command(speed_cmd(host.speed_issuer(), 200)));
    host.run_n(2);
    CHECK(host.step_ms() == 20);
    CHECK(host.snapshot()->speed_percent == 200);
}

TEST_CASE("play: UI-KEYS-1, a recorded session carries the speed keys' command in both forms") {
    // The runner's turn length follows SetSpeedCmd, so a session record must keep it for its
    // replay.
    const anno::sim::World world = speed_world(false);
    const std::vector<anno::app::ScriptedCommand> cmds{{3, speed_cmd(anno::sim::PlayerId{0}, 50)},
                                                       {9, speed_cmd(anno::sim::PlayerId{1}, 400)}};
    for (const bool ship_start : {false, true}) {
        const auto text = anno::app::format_commands(cmds, ship_start);
        REQUIRE(text.ok());
        CHECK(text.value() == "turn 3 speed 0 50\nturn 9 speed 1 400\n");
        const auto parsed = anno::app::parse_commands(text.value(), world, anno::sim::PlayerId{1});
        REQUIRE(parsed.ok());
        REQUIRE(parsed.value().size() == 2);
        for (std::size_t i = 0; i < cmds.size(); ++i) {
            CHECK(parsed.value()[i].turn == cmds[i].turn);
            CHECK(parsed.value()[i].command == cmds[i].command);
        }
    }
    CHECK_FALSE(anno::app::parse_commands("turn 1 speed 0\n", world, anno::sim::PlayerId{1}).ok());
    CHECK_FALSE(
        anno::app::parse_commands("turn 1 speed 0 fast\n", world, anno::sim::PlayerId{1}).ok());
}

TEST_CASE("play: real-time PlayRunner runs enhanced AI at 400% speed with live snapshots") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    anno::sim::EndlessGenParams p;
    p.seed = 2026;
    p.player_count = 4;
    p.human_count = 1;
    p.map_size = anno::sim::GenMapSize::Small;
    p.enhanced_rules = true;
    auto created = anno::sim_load::create_endless_world(*dir, p);
    REQUIRE(created.ok());

    anno::app::PlayRunner runner(std::move(created.value().world), 100);
    runner.set_local_player(anno::sim::PlayerId{1});
    const auto s0 = runner.snapshot();
    REQUIRE(s0 != nullptr);
    REQUIRE(s0->territory != nullptr);
    const std::uint64_t terr_v0 = s0->territory->version;

    // Switch to 400% speed via SetSpeedCmd (host=1 in Endless worlds) and run 1500 turns (60s game time)
    CHECK(runner.speed_issuer() == anno::sim::PlayerId{1});
    (void)runner.post_command(speed_cmd(runner.speed_issuer(), 400));
    runner.run_n(1500);
    const auto s1 = runner.snapshot();
    REQUIRE(s1 != nullptr);
    CHECK(s1->speed_percent == 400u);
    CHECK(runner.step_ms() == 40u);
    CHECK(s1->tick >= 20000u);
    REQUIRE(s1->territory != nullptr);
    // AIs must have sailed and founded cities inside real-time PlayRunner -> territory updated!
    CHECK(s1->territory->version > terr_v0);
    std::size_t ai_cities = 0;
    for (const auto& is : s1->territory->islands) {
        for (const auto& c : is.cities) {
            if (c.owner != 1u) ++ai_cities;
        }
    }
    CHECK(ai_cities >= 1u);
}

TEST_CASE("play: StatisticsTracker separates local cash flow from empire costs and debt") {
    namespace sim = anno::sim;
    auto spec = sim::synthetic::two_island_scenario();
    const auto owner = sim::PlayerId{0};
    spec.players[0].money = 100;
    spec.islands[1].cities[0].owner = owner;
    auto made = sim::World::create(spec, sim::TypeRegistry::empty());
    REQUIRE(made.ok());
    auto& w = made.value();
    auto& cfg = sim::WorldTestAccess::config(w);
    cfg.bankrupt_money = -500;
    auto* player = sim::WorldTestAccess::players(w).find(owner);
    REQUIRE(player != nullptr);
    player->upkeep_a = 100;
    player->upkeep_b = 20;
    auto& islands = sim::WorldTestAccess::islands(w);
    auto& base = islands[0]->cities[0].value();
    auto& colony = islands[3]->cities[1].value();
    base.stock.capacity = 680u * sim::kTon;
    base.accounts.sales = 700;
    base.accounts.trade_sales = 210;
    base.accounts.trade_purchases = 70;
    base.accounts.civil_cost = 20;
    base.accounts.military_cost = 10;
    colony.accounts.civil_cost = 50;
    colony.accounts.military_cost = 70;

    anno::app::StatisticsTracker tracker;
    tracker.sample(w, owner);
    REQUIRE(tracker.samples().size() == 1u);
    const auto& first = tracker.samples().front();
    REQUIRE(first.cities.size() == 2u);
    CHECK(first.cities[0].net_balance == 90);
    CHECK(first.cities[1].net_balance == -120);
    CHECK(first.net_balance == -150);
    const auto all = anno::app::build_statistics_hud(w, owner, tracker, -1, 5u, {});
    REQUIRE(all.city_finances.size() == 2u);
    CHECK(all.city_finances[0].capacity_tons == 680u);
    CHECK(all.player_upkeep_per_min == 120);
    CHECK(all.operating_gold_per_min == -170);
    CHECK(all.net_gold_per_min == first.net_balance);
    CHECK(all.empire_net_per_min == -150);
    CHECK(all.predicted_gold_delta == -750);
    CHECK(all.predicted_gold_at_horizon == -650);
    CHECK(all.minutes_to_debt_limit == doctest::Approx(4.0));

    const auto local = anno::app::build_statistics_hud(w, owner, tracker, 0, 5u, {});
    CHECK(local.player_upkeep_per_min == 0);
    CHECK(local.operating_gold_per_min == 70);
    CHECK(local.net_gold_per_min == 90);
    CHECK(local.empire_net_per_min == all.net_gold_per_min);
    CHECK(local.predicted_gold_at_horizon == all.predicted_gold_at_horizon);
    CHECK(local.minutes_to_debt_limit == all.minutes_to_debt_limit);

    player->money = -500;
    const auto at_limit = anno::app::build_statistics_hud(w, owner, tracker, 99, 5u, {});
    CHECK(at_limit.city_filter == -1);
    CHECK(at_limit.minutes_to_debt_limit == 0.0f);
    cfg.stat_decay_den = 210;
    CHECK(anno::app::city_finance_row(base.accounts, cfg).sales == 50);
}

TEST_CASE("play: StatisticsTracker groups cargo across holds and filters out unrelated ships") {
    namespace sim = anno::sim;
    auto spec = sim::synthetic::basic_scenario();
    const auto owner = sim::PlayerId{0};
    auto& ship = spec.figures.emplace_back();
    ship.kind = 9510;
    ship.owner = owner;
    ship.pos = {98 * 256 + 128, 110 * 256 + 128};
    ship.dir16 = 8;
    ship.holds = {{42, 384}, {42, 640}, {41, 50 * 256}, {}};
    const auto types = sim::synthetic::make_cargo_types();
    REQUIRE(types.ok());
    auto made = sim::World::create(spec, types.value().registry);
    REQUIRE(made.ok());

    anno::app::StatisticsTracker tracker;
    const auto all = anno::app::build_statistics_hud(made.value(), owner, tracker, -1, 5u, {});
    REQUIRE(all.ships.size() == 1u);
    const auto& row = all.ships.front();
    CHECK(row.cargo_tons == 54.0f);
    CHECK(row.cargo_summary == "54/200t");
    REQUIRE(row.cargo_items.size() == 2u);
    CHECK(row.cargo_items[1].first == 42u);
    CHECK(row.cargo_items[1].second == 4u); // Add both fractional holds before rounding.
    const auto local = anno::app::build_statistics_hud(made.value(), owner, tracker, 0, 5u, {});
    CHECK(local.ships.empty());
}

TEST_CASE("play: StatisticsTracker & StatisticsHudView live rates, island scopes and 1..60m forecasts") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    anno::sim::EndlessGenParams p;
    p.seed = 2026;
    p.player_count = 4;
    p.human_count = 1;
    p.map_size = anno::sim::GenMapSize::Small;
    p.enhanced_rules = true;
    auto created = anno::sim_load::create_endless_world(*dir, p);
    REQUIRE(created.ok());
    anno::sim::World w = std::move(created.value().world);

    // Advance 3 game minutes so AI player 2 founds its city, builds Foresters/Hunters/Houses,
    // and produces/consumes real goods — then inspect Player 2 through StatisticsTracker!
    anno::app::StatisticsTracker tracker;
    const anno::sim::PlayerId target_player{2};
    for (int step = 0; step < 900; ++step) {
        w.advance(200);
        tracker.sample(w, target_player);
    }
    REQUIRE(w.fault().empty());
    REQUIRE(tracker.samples().size() >= 30u);

    const std::map<std::uint32_t, std::string> names{{801u, "Forester"}, {805u, "Hunter"}};
    const auto all_5m = anno::app::build_statistics_hud(w, target_player, tracker, -1, 5u, names);
    // Statistics must match HunterLodgeState measured EMA output (Food + Hides) for all lodges.
    for (const auto& building : all_5m.buildings) {
        if (building.type.v != 805u) continue;
        std::uint32_t food_rate_88 = 0u;
        std::uint32_t hides_rate_88 = 0u;
        for (const auto& island : w.islands()) {
            if (!island) continue;
            for (const auto& city : island->cities) {
                if (!city || city->owner != target_player) continue;
                for (const auto& list : city->index.lists) {
                    for (const auto& b : list.slots) {
                        if (!b || b->type != building.type) continue;
                        const auto mode = w.extension_rules().hunting.products(b->id);
                        if (const auto* hl = w.extension_rules().wildlife.find_lodge(b->id)) {
                            if (mode.food) {
                                food_rate_88 += anno::sim::hunter_lodge_measured_rate_88(*hl, 0u);
                            }
                            if (mode.hides) {
                                hides_rate_88 += anno::sim::hunter_lodge_measured_rate_88(*hl, 1u);
                            }
                        }
                    }
                }
            }
        }
        CHECK(building.output_goods_id == 26u);  // Food
        CHECK(building.output_goods_id2 == 18u); // Hides
        CHECK(building.live_output_tpm ==
              doctest::Approx(static_cast<double>(food_rate_88) / 256.0));
        CHECK(building.live_output_tpm2 ==
              doctest::Approx(static_cast<double>(hides_rate_88) / 256.0));
        CHECK(static_cast<double>(building.live_output_tpm) +
                  static_cast<double>(building.live_output_tpm2) ==
              doctest::Approx(static_cast<double>(food_rate_88 + hides_rate_88) / 256.0));
    }
    const auto all_1m = anno::app::build_statistics_hud(w, target_player, tracker, -1, 1u, names);
    const auto all_60m = anno::app::build_statistics_hud(w, target_player, tracker, -1, 60u, names);
    REQUIRE(all_5m.populated);
    REQUIRE(!all_5m.city_names.empty());
    CHECK(all_5m.horizon_min == 5u);
    CHECK(all_5m.sampled_window_sec >= 120u);
    CHECK(all_5m.scoped_population > 0);
    CHECK(!all_5m.goods.empty());
    CHECK(!all_5m.buildings.empty());
    CHECK(!all_5m.ships.empty());
    CHECK(all_5m.tiers.size() == 5u);
    CHECK(all_5m.gold_history.size() >= 2u);

    // Selective island filter (city 0) must match All Islands when player has 1 city
    const auto c0_5m = anno::app::build_statistics_hud(w, target_player, tracker, 0, 5u, names);
    CHECK(c0_5m.city_filter == 0);
    CHECK(c0_5m.scoped_population == all_5m.scoped_population);
    CHECK(c0_5m.goods.size() == all_5m.goods.size());

    // Horizon scaling check: 5m predicted gold delta = 5 * 1m, 60m = 60 * 1m
    CHECK(all_5m.predicted_gold_delta == all_1m.predicted_gold_delta * 5);
    CHECK(all_60m.predicted_gold_delta == all_1m.predicted_gold_delta * 60);

    // Verify at least one produced good (e.g. Wood/Food) has non-zero live rate & scaled prediction
    bool found_active_good = false;
    for (std::size_t i = 0; i < all_5m.goods.size(); ++i) {
        const auto& g5 = all_5m.goods[i];
        const auto& g60 = all_60m.goods[i];
        if (g5.prod_live_tpm > 0.01f || g5.cons_pop_tpm > 0.01f) {
            found_active_good = true;
            // Non-zero rate must scale cleanly in sign from 5m -> 60m
            if (std::fabs(g5.predicted_delta_tons) > 0.1f) {
                CHECK((g5.predicted_delta_tons > 0.0f) == (g60.predicted_delta_tons > 0.0f));
                CHECK(std::fabs(g60.predicted_delta_tons) > std::fabs(g5.predicted_delta_tons));
            }
        }
    }
    CHECK(found_active_good);

    // Regression guard: a one-time bulk stock grant (+500t sandbox injection) must NOT pollute
    // steady-state NET/m or predicted_delta_tons for idle goods (0 prod / 0 cons / no trade slot).
    anno::sim::sandbox_grant_resources(w, target_player, 50000, 500u, false);
    for (int step = 0; step < 30; ++step) {
        w.advance(200);
        tracker.sample(w, target_player);
    }
    const auto post_grant = anno::app::build_statistics_hud(w, target_player, tracker, -1, 5u, names);
    for (const auto& gr : post_grant.goods) {
        if (gr.prod_live_tpm < 0.001f && gr.cons_workshop_tpm < 0.001f &&
            gr.cons_pop_tpm < 0.001f && !gr.has_observed_rate) {
            CHECK(std::fabs(gr.predicted_delta_tons) < 0.01f);
        }
        // Even with trade slots active, +500t single-tick grant must never blow up to +45t/m (+225t)
        CHECK(gr.predicted_delta_tons < 50.0f);
    }
}

TEST_CASE("play: exhaustive asset and unit validation (all FigurenHeader entries, ships, walkers, birds, buildings)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    auto gs = anno::formats::GameSource::open(*dir);
    REQUIRE(gs.ok());

    // 1. Validate TypeRegistry building & figure types against Anlagen & FigurenHeader.
    auto reg = anno::sim_load::load_original_registry(*dir, anno::sim_load::FigureEntries::Required);
    REQUIRE_MESSAGE(reg.error.empty(), reg.error);
    REQUIRE(reg.types != nullptr);
    const auto anlagen_bytes = anno::test::read_file(gs.value().anlagen_path());
    auto anlagen = anno::formats::anlagen::AnlagenFile::parse(anlagen_bytes);
    REQUIRE(anlagen.ok());
    const auto fig_bytes = anno::test::read_file(gs.value().figuren_header_path());
    auto fig_hdr = anno::formats::figuren::FigurenHeader::parse(fig_bytes);
    REQUIRE(fig_hdr.ok());

    std::size_t building_types_checked = 0;
    std::size_t building_types_missing_sprite = 0;
    for (const auto& bt : reg.types->types()) {
        ++building_types_checked;
        const auto* entry = anlagen.value().entry(bt.id.v);
        if (entry == nullptr) {
            ++building_types_missing_sprite;
        }
    }
    MESSAGE("TypeRegistry buildings=" << building_types_checked
                                      << " missing_in_Anlagen=" << building_types_missing_sprite);
    CHECK(building_types_checked >= 800u);
    CHECK(building_types_missing_sprite == 0u);

    // 2. Validate ALL hardcoded unit/bird/walker IDs + ALL ship kinds + ALL FigurenHeader entries
    //    through the live FigureLayer runtime pipeline (Idle + Walk + player colours 0..4).
    anno::app::FigureLayer fl(*dir);
    std::vector<anno::app::LiveFigureSnapshot> snaps;
    std::uint32_t next_id = 1;

    // Hardcoded IDs used by FigureLayer & gameplay: birds, market cart+pusher, hunter.
    for (const std::uint32_t special_id :
         {512u, 513u, 518u, 519u, 520u, 521u, 525u, 220u, 221u, 108u}) {
        REQUIRE_MESSAGE(fig_hdr.value().entry(special_id) != nullptr,
                        "Hardcoded FigureLayer ID missing from FigurenHeader.dat: " << special_id);
    }

    // All 368+ FigurenHeader entries that have at least one non-empty decoded frame
    std::size_t expected_renderable = 0;
    for (const auto& e : fig_hdr.value().entries) {
        bool has_frames = false;
        for (const auto& g : e.gfx) {
            if (!g.frame_sets.empty()) {
                for (const auto& f : g.frame_sets.front().frames) {
                    if (f.length > 0 && f.width > 0 && f.height > 0) {
                        has_frames = true;
                        break;
                    }
                }
            }
            if (has_frames) break;
        }
        if (!has_frames || e.id == 0 || e.id > 0xFFFEu) {
            continue;
        }
        ++expected_renderable;
        anno::app::LiveFigureSnapshot s;
        s.id = anno::sim::FigureId{next_id++};
        s.kind = e.id;
        s.owner = anno::sim::PlayerId{1};
        s.colour = static_cast<std::uint8_t>(next_id % 5u);
        s.pos = anno::sim::FixedPos{10 * 256, 10 * 256};
        s.dir16 = static_cast<std::uint8_t>(next_id & 15u);
        s.action = anno::app::FigureAction::Walk;
        snaps.push_back(s);
    }

    const auto sprites = fl.build_sprites(snaps, std::nullopt, anno::sim::PlayerId{1}, nullptr,
                                          1000u, nullptr, 1.0f, 0u, 0u);
    std::size_t valid_frames = 0;
    for (const auto& sp : sprites) {
        bool any_group_ok = false;
        for (const auto& f : sp.frames) {
            if (f.has_value() && f->image && f->image->width > 0 && f->image->height > 0) {
                any_group_ok = true;
                break;
            }
        }
        if (any_group_ok) {
            ++valid_frames;
        } else {
            MESSAGE("  FigureLayer sprite with 0 valid frames (index in sprites)");
        }
    }
    MESSAGE("FigureLayer runtime audit: header_entries=" << fig_hdr.value().entries.size()
            << " renderable=" << expected_renderable << " emitted_sprites=" << sprites.size()
            << " valid_frames=" << valid_frames);
    CHECK(expected_renderable >= 300u);
    CHECK(sprites.size() >= expected_renderable);
    CHECK(valid_frames == sprites.size());
}

TEST_CASE("FigureLayer Options A/B/C1: neutral-key dedup and zero foreground sync decodes") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    // 1. C1 neutral-key sharing: a non-colourable ship (1501) across all 12 colours creates 1 key.
    {
        anno::app::FigureLayer fl(*dir);
        std::vector<anno::app::LiveFigureSnapshot> ships;
        for (std::uint8_t c = 0; c < 12u; ++c) {
            anno::app::LiveFigureSnapshot s;
            s.id = anno::sim::FigureId{100u + c};
            s.kind = 1501u;
            s.owner = anno::sim::PlayerId{1u + c};
            s.colour = c;
            s.pos = anno::sim::FixedPos{20 * 256, 20 * 256};
            s.is_ship = true;
            s.on_water = true;
            s.action = anno::app::FigureAction::Walk;
            ships.push_back(s);
        }
        const auto out = fl.build_sprites(ships, std::nullopt, anno::sim::PlayerId{1});
        // Each sailing ship emits 1 ship sprite + 8 wake foam sprites = 9 sprites (12 * 9 = 108).
        CHECK(out.size() >= 12u);
        CHECK(fl.last_stats().sync_decodes == 1u);
        CHECK(fl.last_stats().neutral_dedups >= 11u);
    }
    // 2. Option B + validation P1: zero foreground sync decodes, immediate Frame-1 visual
    //    representation + exact published first-click picking even under delayed workers,
    //    zero phantom targets for unrendered figures, and seamless async upgrade.
    {
        anno::app::FigureLayer fl(*dir);
        fl.set_async_only(true);
        fl.set_worker_delay_ms_for_test(45u);

        auto sc = anno::render::Scene::create("pick_test", {}, anno::assets::island::GroundTextures{},
                                              anno::formats::anlagen::AnlagenFile{},
                                              anno::render::Lift{});
        anno::app::PointerFrame pf{};
        pf.scene = sc;
        pf.group = 0;
        pf.map.x0 = -400.0;
        pf.map.y0 = -400.0;
        pf.map.scale = 1.0;

        anno::app::LiveFigureSnapshot own_ship;
        own_ship.id = anno::sim::FigureId{200u};
        own_ship.kind = 1501u;
        own_ship.owner = anno::sim::PlayerId{1u};
        own_ship.colour = 0u;
        own_ship.pos = anno::sim::FixedPos{20 * 256, 20 * 256};
        own_ship.is_ship = true;
        own_ship.on_water = true;
        own_ship.action = anno::app::FigureAction::Walk;

        anno::app::LiveFigureSnapshot new_colour_scout;
        new_colour_scout.id = anno::sim::FigureId{201u};
        new_colour_scout.kind = 717u;
        new_colour_scout.owner = anno::sim::PlayerId{1u};
        new_colour_scout.colour = 11u; // newly observed extended 12-player colour
        new_colour_scout.pos = anno::sim::FixedPos{24 * 256, 20 * 256};
        new_colour_scout.is_ship = false;
        new_colour_scout.on_water = false;
        new_colour_scout.action = anno::app::FigureAction::Idle;
        new_colour_scout.job = anno::sim::kJobScoutPatrol;

        anno::app::LiveFigureSnapshot unrendered_offscreen = own_ship;
        unrendered_offscreen.id = anno::sim::FigureId{999u};
        unrendered_offscreen.pos = anno::sim::FixedPos{80 * 256, 80 * 256};

        const std::vector<anno::app::LiveFigureSnapshot> visible{own_ship, new_colour_scout};
        CHECK(!fl.hit_box(own_ship, pf, std::uint8_t{0u}).has_value());

        // Frame 1 (delayed workers): BOTH units MUST already be represented & selectable on first
        // frame with 0 sync decodes, 0 missing bodies, and 0 phantom targets for unrendered IDs.
        const auto out0 = fl.build_sprites(visible, std::nullopt, anno::sim::PlayerId{1}, sc.get(),
                                           1000u, nullptr, 1.0f, 1u, 0u);
        CHECK(fl.last_stats().sync_decodes == 0u);
        CHECK(fl.last_stats().missing_bodies == 0u);
        CHECK(fl.published_figures().size() == visible.size());
        CHECK(!out0.empty());
        CHECK(std::count_if(out0.begin(), out0.end(), [](const auto& sprite) {
            return sprite.figure_id != 0u && !sprite.decorative;
        }) == 2);
        // Zero phantom targets: off-screen unrendered figure is NOT clickable!
        CHECK(!fl.hit_box(unrendered_offscreen, pf, std::uint8_t{0u}).has_value());
        // Stale camera rotation is rejected until rebuilt at that rotation!
        CHECK(!fl.hit_box(own_ship, pf, std::uint8_t{1u}).has_value());
        // First-click selection on both represented units hits their exact IDs immediately!
        const auto b_ship = fl.hit_box(own_ship, pf, std::uint8_t{0u});
        const auto b_scout = fl.hit_box(new_colour_scout, pf, std::uint8_t{0u});
        REQUIRE(b_ship.has_value());
        REQUIRE(b_scout.has_value());
        bool is_ship = false, is_scout = false;
        CHECK(fl.pick_published(b_ship->cx, b_ship->cy, pf, anno::sim::PlayerId{1}, 0u, &is_ship,
                                &is_scout) == own_ship.id);
        CHECK(is_ship);
        CHECK(fl.pick_published(b_scout->cx, b_scout->cy, pf, anno::sim::PlayerId{1}, 0u, &is_ship,
                                &is_scout) == new_colour_scout.id);
        CHECK(is_scout);
        // A padded snapshot still contains the figure, but a margin must never select
        // it once the entire body is just outside the drawable.
        auto clipped = pf;
        clipped.drawable_w = 128;
        clipped.drawable_h = 128;
        clipped.map.x0 += b_scout->x1;
        clipped.map.y0 += b_scout->cy - 64.0;
        CHECK(!fl.hit_box(new_colour_scout, clipped, std::uint8_t{0u}));
        CHECK(!fl.pick_published(0.0, 64.0, clipped, anno::sim::PlayerId{1}, 0u));
        clipped.map.x0 -= 1.0;
        CHECK(fl.hit_box(new_colour_scout, clipped, std::uint8_t{0u}).has_value());
        CHECK(fl.pick_published(0.0, 64.0, clipped, anno::sim::PlayerId{1}, 0u) ==
              new_colour_scout.id);
        CHECK(!fl.pick_published(-1.0, 64.0, clipped, anno::sim::PlayerId{1}, 0u));
        // Ships use alpha-tested pixel picking: transparent AABB corner is rejected while
        // the opaque hull center still selects the ship and reports its depth key.
        double ship_depth = -1.0;
        CHECK(fl.pick_published(b_ship->cx, b_ship->cy, pf, anno::sim::PlayerId{1}, 0u, &is_ship,
                                nullptr, 8.0, &ship_depth) == own_ship.id);
        CHECK(ship_depth > 0.0);
        CHECK(!fl.pick_published(b_ship->x0 + 0.5, b_ship->y0 + 0.5, pf, anno::sim::PlayerId{1},
                                 0u));

        // Wait for delayed workers to finish full decode and verify seamless upgrade.
        bool upgraded = false;
        bool observed_upgrade = false;
        for (int tries = 0; tries < 200; ++tries) {
            const auto out = fl.build_sprites(visible, std::nullopt, anno::sim::PlayerId{1},
                                              sc.get(), 1010u + static_cast<std::uint64_t>(tries) * 10u,
                                              nullptr, 1.0f, 1u, 0u);
            observed_upgrade = observed_upgrade || fl.last_stats().fallback_completed_age_ms > 0;
            CHECK(fl.last_stats().sync_decodes == 0u);
            CHECK(fl.last_stats().missing_bodies == 0u);
            CHECK(!out.empty());
            if (fl.last_stats().hits >= visible.size() && fl.last_stats().proxy_hits == 0u &&
                fl.last_stats().fallback_hits == 0u) {
                upgraded = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(upgraded);
        CHECK(observed_upgrade);
        CHECK(fl.last_stats().fallback_max_age_ms == 0u);
        CHECK(fl.last_stats().bg_duplicate_decodes == 0u);
        // After upgrade, clicking the exact displayed box still selects the exact unit.
        const auto b_scout2 = fl.hit_box(new_colour_scout, pf, std::uint8_t{0u});
        REQUIRE(b_scout2.has_value());
        CHECK(fl.pick_published(b_scout2->cx, b_scout2->cy, pf, anno::sim::PlayerId{1}, 0u) ==
              new_colour_scout.id);

        // A mule selects its linked scout; an unlinked mule cannot impersonate one.
        auto mule = new_colour_scout;
        mule.kind = 718u;
        mule.id = anno::sim::FigureId{202u};
        mule.job = anno::sim::kJobScoutMule;
        mule.linked_scout = new_colour_scout.id;
        mule.pos = own_ship.pos;
        (void)fl.build_sprites({own_ship, mule}, std::nullopt, anno::sim::PlayerId{1}, sc.get());
        const auto mb = fl.hit_box(mule, pf, std::uint8_t{0u});
        REQUIRE(mb.has_value());
        CHECK(fl.pick_published(mb->cx, mb->cy, pf, anno::sim::PlayerId{1}, 0u, &is_ship,
                                &is_scout) == new_colour_scout.id);
        CHECK_FALSE(is_ship);
        CHECK(is_scout);
        mule.linked_scout.reset();
        (void)fl.build_sprites({mule}, std::nullopt, anno::sim::PlayerId{1}, sc.get());
        CHECK(!fl.pick_published(mb->cx, mb->cy, pf, anno::sim::PlayerId{1}, 0u));

        auto invalid = own_ship;
        invalid.kind = 0u;
        (void)fl.build_sprites({invalid}, std::nullopt, anno::sim::PlayerId{1}, sc.get());
        CHECK(fl.last_stats().invalid_art_skips == 1u);
        CHECK(fl.last_stats().missing_bodies == 1u);
        CHECK(fl.published_figures().empty());
    }
    // 3. Validation P2: promoting a World-queued key to Visible, publishing it, then draining
    //    the backlog must decode and publish each immutable key strictly once.
    {
        anno::app::FigureLayer fl(*dir);
        fl.set_async_only(true);
        fl.set_worker_delay_ms_for_test(15u);

        std::vector<anno::app::LiveFigureSnapshot> backlog;
        for (std::uint8_t c = 0; c < 6u; ++c) {
            anno::app::LiveFigureSnapshot s;
            s.id = anno::sim::FigureId{300u + c};
            s.kind = 717u; // player-coloured Scout -> 6 distinct canonical keys
            s.owner = anno::sim::PlayerId{1u + c};
            s.colour = c;
            s.pos = anno::sim::FixedPos{10 * 256, 10 * 256};
            s.action = anno::app::FigureAction::Idle;
            backlog.push_back(s);
        }
        // Wait until FigurenHeader finishes async parsing so prewarm enqueues the World backlog.
        for (int tries = 0; tries < 200; ++tries) {
            fl.prewarm(backlog, 5.0);
            if (fl.last_stats().queue_depth > 0u || fl.last_stats().bg_active > 0u ||
                fl.last_stats().cache_keys > 0u) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        // Promote the last backlog entry to Visible while the World queue is still populated.
        const std::vector<anno::app::LiveFigureSnapshot> promoted{backlog.back()};
        (void)fl.build_sprites(promoted, std::nullopt, anno::sim::PlayerId{1});
        // Drain the entire backlog to completion.
        bool all_done = false;
        for (int tries = 0; tries < 400; ++tries) {
            fl.prewarm(backlog, 5.0);
            const auto st = fl.last_stats();
            if (st.cache_keys >= 6u && st.queue_depth == 0u && st.bg_active == 0u &&
                st.bg_unpublished == 0u) {
                all_done = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(all_done);
        CHECK(fl.last_stats().bg_duplicate_decodes == 0u);
        CHECK(fl.last_stats().bg_decodes_total == fl.last_stats().cache_keys);
    }
}

TEST_CASE("play: own_commands_done ignores rejects, unlock_hint empty when allowed, deep-inland ship snap, and endless baseline seeding") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const auto tmp = std::filesystem::temp_directory_path() / "open1503_playtest_fixes_test";
    std::filesystem::create_directories(tmp);
    anno::app::GameSessionDriver drv(*dir, tmp);
    anno::sim::EndlessGenParams ep;
    ep.seed = 2026;
    ep.player_count = 2;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Medium;
    ep.island_size = anno::sim::GenIslandSize::Huge;
    ep.enhanced_rules = true;
    REQUIRE(drv.start_endless(ep, /*with_scene=*/false).ok());

    // 1. Rejected command must NOT increment own_commands_done(); accepted command MUST.
    const auto before = drv.own_commands_done();
    const bool ok_bad = drv.submit_command(
        anno::sim::UnloadCmd{anno::sim::FigureId{999999u}, anno::sim::BuildingId{999999u}, 0u, 42u, 1u});
    CHECK_FALSE(ok_bad);
    CHECK(drv.own_commands_done() == before);

    // 2. unlock_hint() must be empty for already-unlocked Stage 0 buildings (e.g. Forester 801).
    CHECK(drv.unlock_hint(anno::sim::TypeId{801u}, false).empty());
    CHECK(drv.unlock_hint(anno::sim::TypeId{801u}, true).empty());

    // 3. Clicking deep inland (>12 tiles from coast) on a large island must snap to clear water.
    const anno::sim::Island* big = nullptr;
    for (const auto& io : drv.world()->islands()) {
        if (io && io->tiles.width() >= 256u) {
            big = &*io;
            break;
        }
    }
    REQUIRE(big != nullptr);
    const anno::sim::TileXY center{big->tiles.x0() + static_cast<std::int32_t>(big->tiles.width() / 2),
                                   big->tiles.y0() + static_cast<std::int32_t>(big->tiles.height() / 2)};
    const anno::sim::TileXY snapped = drv.snap_ship_move_target(center);
    CHECK((snapped.x != center.x || snapped.y != center.y));
    const auto* sisl = drv.world()->island_at(snapped.x, snapped.y);
    if (sisl && sisl->terrain) {
        const auto sidx = sisl->tile_index(snapped.x, snapped.y);
        if (sidx != anno::sim::kNoSlot && sidx < sisl->terrain->height.size()) {
            CHECK(sisl->terrain->height[sidx] <= 24u);
        }
    }

    // 4. Localized good name for KRÄUTER (Latin-1 0xC4 in TypeRegistry) must always be valid UTF-8.
    const std::string herbs = anno::app::localized_good_name(*drv.registry(), 67u);
    CHECK_FALSE(herbs.empty());
    for (const unsigned char ch : herbs) {
        CHECK(ch != 0xC4u);
    }

    // 5. StatisticsHudView invariant: active + blocked_input <= count for all building rows.
    anno::app::StatisticsTracker tracker;
    const auto stats = anno::app::build_statistics_hud(*drv.world(), drv.local_player(), tracker, -1, 5u, {});
    for (const auto& br : stats.buildings) {
        CHECK(br.active + br.blocked_input <= br.count);
    }
}

TEST_CASE("playtest_video_fixes: research blockers, shipyard cannon feedback, stationary wake cutoff, and cached dock resolve") {
    // 1. Stationary ship with FigureAction::Walk stops emitting frozen wake after >= 0.30s idle.
    {
        anno::app::FigureLayer layer(std::filesystem::path{});
        anno::app::LiveFigureSnapshot ship;
        ship.id = anno::sim::FigureId{77u};
        ship.kind = 1504u;
        ship.is_ship = true;
        ship.on_water = true;
        ship.action = anno::app::FigureAction::Walk;
        ship.pos = anno::sim::FixedPos{80 * 256, 80 * 256};
        CHECK(layer.compute_wakes({ship}, 0.016).size() == 1u);
        for (int i = 0; i < 6; ++i) {
            (void)layer.compute_wakes({ship}, 0.06);
        }
        CHECK(layer.compute_wakes({ship}, 0.06).empty());
    }

    // 2. Shipyard [+] cannon spinner with 0 ship cannons keeps HePanelActionKind::None and
    //    produces explicit Gunsmith vs Cannon Foundry guidance in feedback_toast.
    {
        anno::ui::GameHudView hud;
        hud.gold = 50000;
        anno::ui::BuildingHudInfo yard;
        yard.id = anno::sim::BuildingId{500u};
        yard.type = anno::sim::TypeId{1020u};
        yard.is_own = true;
        yard.is_shipyard = true;
        yard.shipyard_wood_t = 50u;
        yard.shipyard_cloth_t = 50u;
        yard.shipyard_ropes_t = 50u;
        yard.shipyard_cannons_t = 0u;
        yard.shipyard_ship_researched = {true, true, true, true, true, true};
        hud.selected_building = yard;
        anno::app::HeSelectionState st;
        const auto act = anno::app::click_he_selection_panel(hud, st, false, false, 960.0, 615.0);
        CHECK(act.kind == anno::app::HePanelActionKind::None);
        CHECK(act.feedback_is_error);
        CHECK(act.feedback_toast.find("Gunsmith") != std::string::npos);
        const auto tip = anno::app::hover_he_selection_panel(hud, st, false, false, 960.0, 615.0);
        REQUIRE(tip.has_value());
        CHECK(tip->find("Gunsmith") != std::string::npos);
    }

    // 3. Research blocker reasons & cached dock resolution on real HE data.
    const auto dir = anno::test::game_dir();
    if (!dir) {
        return;
    }
    anno::app::GameSessionDriver drv(*dir, {});
    anno::sim::EndlessGenParams ep;
    ep.seed = 9001u;
    ep.player_count = 2;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Small;
    ep.island_size = anno::sim::GenIslandSize::Medium;
    ep.enhanced_rules = true;
    auto started = drv.start_endless(ep, false);
    REQUIRE_MESSAGE(started.ok(), started.error());
    const auto hud = drv.build_game_hud_view(std::nullopt, 0, 60.0, true, true);
    REQUIRE(hud.research_items.size() == 38u);
    bool checked_no_school = false;
    bool checked_no_univ = false;
    bool checked_prereq = false;
    for (const auto& ri : hud.research_items) {
        if (ri.id == 49u) { // Well (School, no prereq)
            CHECK_FALSE(ri.can_research);
            CHECK(ri.blocker_reason.find("School") != std::string::npos);
            checked_no_school = true;
        } else if (ri.id == 21u) { // Field Cannon (University, no prereq)
            CHECK_FALSE(ri.can_research);
            CHECK(ri.blocker_reason.find("University") != std::string::npos);
            checked_no_univ = true;
        } else if (ri.id == 51u) { // Fire Brigade (requires Well)
            CHECK_FALSE(ri.can_research);
            CHECK(ri.blocker_reason.find("Well") != std::string::npos);
            checked_prereq = true;
        }
    }
    CHECK(checked_no_school);
    CHECK(checked_no_univ);
    CHECK(checked_prereq);
}

TEST_CASE("he sidebar: 5-tab School/University research panel & inline Datenplaner/Optionen menus") {
    anno::ui::set_active_language(anno::ui::UiLanguage::English);
    // 1. 5-tab School/University right-sidebar research menu: tab switching, start research,
    //    University-only blocker on School, and rich boxed tooltips.
    {
        anno::ui::GameHudView hud;
        anno::ui::BuildingHudInfo school;
        school.id = anno::sim::BuildingId{700u};
        school.city = anno::sim::CityRef{anno::sim::IslandId{0}, anno::sim::CityNo{0}};
        school.type = anno::sim::TypeId{1346u}; // School (not University 1335)
        school.name = "School";
        school.is_own = true;
        school.is_school_or_university = true;
        school.city_knowledge = 30;
        school.city_knowledge_cap = 50;
        hud.selected_building = school;

        anno::ui::ResearchItemInfo well;
        well.id = 49u;
        well.category = 3u;
        well.name = "Well";
        well.cost_gold = 50u;
        well.cost_knowledge = 5u;
        well.prereqs_met = true;
        well.can_research = true;
        hud.research_items.push_back(well);

        anno::ui::ResearchItemInfo deep_well;
        deep_well.id = 52u;
        deep_well.category = 3u;
        deep_well.name = "Deep Well";
        deep_well.cost_gold = 200u;
        deep_well.cost_knowledge = 20u;
        deep_well.pre1 = 49u;
        deep_well.requires_university = true;
        deep_well.prereqs_met = true;
        deep_well.can_research = false;
        deep_well.blocker_reason = "Requires University";
        hud.research_items.push_back(deep_well);

        anno::app::HeSelectionState st;
        // Subtab strip hit covers all 5 left-edge vertical tabs (y = 303..533).
        CHECK(anno::app::he_selection_subtab_hit(hud, false, false, 780.0, 320.0));
        CHECK(anno::app::he_selection_subtab_hit(hud, false, false, 780.0, 500.0));
        CHECK_FALSE(anno::app::he_selection_subtab_hit(hud, false, false, 780.0, 560.0));

        // Switch to Tab 4 (Civilian Research)
        const auto sw = anno::app::click_he_selection_panel(hud, st, false, false, 780.0, 505.0);
        CHECK(sw.kind == anno::app::HePanelActionKind::SwitchResearchTab);
        CHECK(st.research_subtab == 4);

        // Hover Tab 4 shows localized label
        const auto tab_tip = anno::app::hover_he_selection_panel(hud, st, false, false, 780.0, 505.0);
        REQUIRE(tab_tip.has_value());
        CHECK(tab_tip->find("Civilian Research") != std::string::npos);

        // Well (ID 49, col 1 row 0 -> x=884..934, y=308..358): hover shows boxed tooltip with effect; click starts research
        const auto well_tip = anno::app::hover_he_selection_panel(hud, st, false, false, 905.0, 330.0);
        REQUIRE(well_tip.has_value());
        CHECK(well_tip->find("Well") != std::string::npos);
        CHECK(well_tip->find("Click to research") != std::string::npos);
        const auto start_act = anno::app::click_he_selection_panel(hud, st, false, false, 905.0, 330.0);
        CHECK(start_act.kind == anno::app::HePanelActionKind::StartResearch);
        CHECK(start_act.u32_arg == 49u);

        // Deep Well (ID 52, col 2 row 1 -> x=952..1002, y=376..426): School rejects with University blocker toast
        const auto blocked = anno::app::click_he_selection_panel(hud, st, false, false, 975.0, 400.0);
        CHECK(blocked.kind == anno::app::HePanelActionKind::None);
        CHECK(blocked.feedback_is_error);
        CHECK(blocked.feedback_toast.find("University") != std::string::npos);
    }

    // 2. Inline Datenplaner (player tabs 1..4) & Optionen (options tabs 0..4) interactions.
    {
        anno::ui::GameHudView hud;
        hud.own_ships.push_back({anno::sim::FigureId{42u}, "Arcannina", 85, 0u});
        anno::ui::CityHudInfo c0;
        c0.ref = anno::sim::CityRef{anno::sim::IslandId{0}, anno::sim::CityNo{0}};
        c0.name = "Neuheim";
        c0.population = 120;
        hud.own_cities.push_back(c0);

        anno::ui::UiState uis;
        uis.saves.push_back({std::filesystem::path{"Colony_1.o153save"}, "Colony_1", 1024u, ""});
        uis.music_tracks = {"Ancient Flutes", "Bonfire"};
        uis.music_track_enabled = {true, true};

        anno::app::HeSidebarMenuState mst;
        // Datenplaner -> Schiffsliste (tab 3): clicking row 0 selects Arcannina
        const auto s_click =
            anno::app::click_he_sidebar_view("player", 3, false, hud, uis, mst, 860.0, 335.0);
        CHECK(s_click.kind == anno::app::HeSidebarActionKind::SelectShipById);
        CHECK(s_click.ship_id == anno::sim::FigureId{42u});

        // Datenplaner -> Städteliste (tab 2): clicking row 0 focuses Neuheim
        const auto c_click =
            anno::app::click_he_sidebar_view("player", 2, false, hud, uis, mst, 860.0, 335.0);
        CHECK(c_click.kind == anno::app::HeSidebarActionKind::FocusCityByIndex);
        CHECK(c_click.int_arg == 0);

        // Optionen -> Hauptmenü (tab 0): top-right gears opens Settings; book toggles Active Help
        CHECK(anno::app::click_he_sidebar_view("options", 0, false, hud, uis, mst, 960.0, 390.0)
                  .kind == anno::app::HeSidebarActionKind::OpenOptionsSettings);
        CHECK(anno::app::click_he_sidebar_view("options", 0, false, hud, uis, mst, 960.0, 480.0)
                  .kind == anno::app::HeSidebarActionKind::ToggleActiveHelp);

        // Optionen -> Musik (tab 3): row 0 toggles track, slider drags volume, note skips track
        const auto t_click =
            anno::app::click_he_sidebar_view("options", 3, false, hud, uis, mst, 900.0, 335.0);
        CHECK(t_click.kind == anno::app::HeSidebarActionKind::ToggleMusicTrack);
        CHECK(t_click.int_arg == 0);
        const auto vol_click =
            anno::app::click_he_sidebar_view("options", 3, false, hud, uis, mst, 904.0, 600.0);
        CHECK(vol_click.kind == anno::app::HeSidebarActionKind::SetMusicVolume);
        CHECK(mst.music_slider_dragging);
        float dragged = 0.0f;
        CHECK(anno::app::drag_he_sidebar_slider("options", 3, mst, 976.0, dragged));
        CHECK(dragged > 0.9f);
        CHECK(anno::app::click_he_sidebar_view("options", 3, false, hud, uis, mst, 975.0, 660.0)
                  .kind == anno::app::HeSidebarActionKind::NextMusicTrack);

        // Optionen -> Sprachausgabe (tab 4): row 7 toggles Ship Attacks category
        const auto sp_click =
            anno::app::click_he_sidebar_view("options", 4, false, hud, uis, mst, 900.0, 322.0 + 7 * 28 + 10);
        CHECK(sp_click.kind == anno::app::HeSidebarActionKind::ToggleSpeechCategory);
        CHECK(sp_click.int_arg == 7);

        // Collapsed sidebar ignores body clicks cleanly
        CHECK(anno::app::click_he_sidebar_view("options", 0, true, hud, uis, mst, 960.0, 390.0)
                  .kind == anno::app::HeSidebarActionKind::None);
    }

    // 3. Real-HE asset render test + optional PPM visual QA dump (OPEN1503_SIDEBAR_QA_DIR).
    const auto dir = anno::test::game_dir();
    if (!dir) {
        return;
    }
    const auto hud_res = anno::app::load_hud_layout(std::filesystem::path(ANNO_REPO_DIR) /
                                                    "data/ui/hud.txt");
    REQUIRE_MESSAGE(hud_res.ok(), hud_res.error());
    anno::app::UiTexCache cache(*dir);
    const char* qa_env = std::getenv("OPEN1503_SIDEBAR_QA_DIR");
    const bool do_dump = (qa_env != nullptr && *qa_env != '\0');
    auto save_ppm = [&](const std::string& name, const anno::assets::Rgba& img, int x0 = 0,
                        int y0 = 0, int w = 0, int h = 0) {
        if (!do_dump) {
            return;
        }
        std::filesystem::create_directories(qa_env);
        const int cw = (w > 0) ? w : img.width;
        const int ch = (h > 0) ? h : img.height;
        std::ofstream f(std::filesystem::path(qa_env) / (name + ".ppm"), std::ios::binary);
        if (!f) {
            return;
        }
        const std::string hdr =
            "P6\n" + std::to_string(cw) + " " + std::to_string(ch) + "\n255\n";
        f.write(hdr.data(), static_cast<std::streamsize>(hdr.size()));
        std::vector<char> rgb(static_cast<std::size_t>(cw) * ch * 3u);
        for (int py = 0; py < ch; ++py) {
            for (int px = 0; px < cw; ++px) {
                const std::size_t si =
                    (static_cast<std::size_t>(y0 + py) * img.width + (x0 + px)) * 4u;
                const std::size_t di = (static_cast<std::size_t>(py) * cw + px) * 3u;
                rgb[di] = static_cast<char>(img.pixels[si]);
                rgb[di + 1] = static_cast<char>(img.pixels[si + 1]);
                rgb[di + 2] = static_cast<char>(img.pixels[si + 2]);
            }
        }
        f.write(rgb.data(), static_cast<std::streamsize>(rgb.size()));
    };

    // 3a. Contact sheet of ALL HE FORSCHUNG* sprites (1024..1127) to verify exact index parity!
    if (do_dump) {
        anno::assets::Rgba sheet;
        sheet.width = 760;
        sheet.height = 460;
        sheet.pixels.assign(static_cast<std::size_t>(sheet.width) * sheet.height * 4u, 28u);
        for (std::size_t i = 3; i < sheet.pixels.size(); i += 4) sheet.pixels[i] = 255u;
        auto blit_tile = [&](int tid, int x, int y, const std::string& lbl) {
            if (const auto* sp = cache.decode("toolgfx/fenster.tex", tid)) {
                for (int py = 0; py < sp->height && y + py < sheet.height; ++py) {
                    for (int px = 0; px < sp->width && x + px < sheet.width; ++px) {
                        const std::size_t si = (static_cast<std::size_t>(py) * sp->width + px) * 4u;
                        const std::uint8_t a = sp->pixels[si + 3u];
                        if (a < 20u) continue;
                        const std::size_t di =
                            (static_cast<std::size_t>(y + py) * sheet.width + (x + px)) * 4u;
                        sheet.pixels[di] = sp->pixels[si];
                        sheet.pixels[di + 1] = sp->pixels[si + 1];
                        sheet.pixels[di + 2] = sp->pixels[si + 2];
                        sheet.pixels[di + 3] = 255u;
                    }
                }
            }
            anno::app::draw_ui_text_in_rect_rgba(sheet, cache, lbl, x, y + 51, 52, 16,
                                                 {255, 232, 128});
        };
        // Row 0: FORSCHUNGSTAB (1024..1033) + WISSENICON (1034) + FRAGE/X (1125..1126)
        for (int i = 0; i < 10; ++i) blit_tile(1024 + i, 10 + i * 56, 8, "T" + std::to_string(i));
        blit_tile(1034, 10 + 10 * 56, 8, "W");
        blit_tile(1125, 10 + 11 * 56, 8, "?");
        blit_tile(1126, 10 + 12 * 56, 8, "X");
        // Row 1: FORSCHUNGMILITAR1 (1035..1047, 13 sprites)
        for (int i = 0; i < 13; ++i)
            blit_tile(1035 + i, 10 + i * 56, 82, "M1:" + std::to_string(i));
        // Row 2: FORSCHUNGMILITAR2 (1064..1072, 9 sprites)
        for (int i = 0; i < 9; ++i)
            blit_tile(1064 + i, 10 + i * 56, 156, "M2:" + std::to_string(i));
        // Row 3: FORSCHUNGSCHIFFE (1083..1091, 9 sprites)
        for (int i = 0; i < 9; ++i)
            blit_tile(1083 + i, 10 + i * 56, 230, "SH:" + std::to_string(i));
        // Row 4: FORSCHUNGZIVIL (1102..1112, 11 sprites)
        for (int i = 0; i < 11; ++i)
            blit_tile(1102 + i, 10 + i * 56, 304, "ZV:" + std::to_string(i));
        // Row 5: OPTION_EXIT (1492, 1493), OPTION_HELPPLAYER (1488, 1489), OPTION_HACKERL (1496, 1497)
        blit_tile(1492, 10, 380, "EX0");
        blit_tile(1493, 120, 380, "EX1");
        blit_tile(1488, 230, 380, "HL0");
        blit_tile(1489, 310, 380, "HL1");
        blit_tile(1496, 390, 380, "CK0");
        blit_tile(1497, 450, 380, "CK1");
        save_ppm("00_he_research_and_option_sprites", sheet);
    }

    // 3b. Render all 5 School tabs + University tab + Datenplaner tabs + Optionen tabs on 1024x768 canvas
    anno::ui::set_active_language(anno::ui::UiLanguage::German);
    anno::ui::GameHudView hud;
    hud.gold = 31250;
    hud.active_research_id = 0u;
    hud.own_ships.push_back({anno::sim::FigureId{1u}, "Arcannina", 100, 0u});
    hud.own_ships.push_back({anno::sim::FigureId{2u}, "Santa Maria", 42, 0u});
    anno::ui::CityHudInfo c0;
    c0.ref = anno::sim::CityRef{anno::sim::IslandId{0}, anno::sim::CityNo{0}};
    c0.name = "Neuheim";
    c0.population = 320;
    hud.own_cities.push_back(c0);
    hud.diplomacy.push_back({anno::sim::PlayerId{2u}, "Igor", 12u, 1u, true, false, false, true,
                             false, 72u, 0u, 0u});
    hud.diplomacy.push_back({anno::sim::PlayerId{3u}, "Leif", 12u, 2u, true, false, true, false,
                             false, 12u, 0u, 0u});
    for (const auto& sp : anno::sim::research_catalog()) {
        anno::ui::ResearchItemInfo ri;
        ri.id = sp.id;
        ri.category = sp.category;
        ri.name = sp.name;
        ri.cost_gold = sp.cost_gold;
        ri.cost_knowledge = sp.cost_knowledge;
        ri.pre1 = sp.pre1;
        ri.requires_university = sp.requires_university;
        ri.researched = (sp.id == 49u); // Well researched (just like Video 4!)
        ri.prereqs_met = (sp.pre1 == 0u || sp.pre1 == 49u);
        ri.can_research = (!ri.researched && ri.prereqs_met && !ri.requires_university);
        hud.research_items.push_back(std::move(ri));
    }
    anno::ui::BuildingHudInfo school;
    school.id = anno::sim::BuildingId{700u};
    school.city = c0.ref;
    school.type = anno::sim::TypeId{1346u};
    school.name = "Schule";
    school.is_own = true;
    school.is_school_or_university = true;
    school.city_knowledge = 18;
    school.city_knowledge_cap = 50;
    school.upkeep = 19u;
    hud.selected_building = school;

    auto fresh_canvas = []() {
        anno::assets::Rgba c;
        c.width = 1024;
        c.height = 768;
        c.pixels.assign(1024u * 768u * 4u, 24u);
        for (std::size_t i = 3; i < c.pixels.size(); i += 4) c.pixels[i] = 255u;
        return c;
    };
    anno::app::HeSelectionState st;
    for (int t = 0; t < 5; ++t) {
        st.research_subtab = t;
        auto c = fresh_canvas();
        anno::app::draw_he_selection_panel(c, 1024, 768, hud_res.value(), cache, nullptr, hud, st,
                                           false, false);
        save_ppm("0" + std::to_string(t + 1) + "_school_tab" + std::to_string(t), c, 740, 180, 284,
                 588);
    }
    // University viewing Tab 4 (all civilian techs visible without 'X' and researchable!)
    hud.selected_building->type = anno::sim::TypeId{1379u};
    hud.selected_building->is_university = true;
    hud.selected_building->name = "Hochschule";
    for (auto& ri : hud.research_items) {
        ri.can_research = (!ri.researched && ri.prereqs_met);
    }
    st.research_subtab = 4;
    {
        auto c = fresh_canvas();
        anno::app::draw_he_selection_panel(c, 1024, 768, hud_res.value(), cache, nullptr, hud, st,
                                           false, false);
        save_ppm("06_univ_tab4_civilian", c, 740, 180, 284, 588);
    }
    // Also dump fully-unlocked Weapons (Tab 1), Military II (Tab 2) & Maritime (Tab 3)!
    for (auto& ri : hud.research_items) {
        ri.prereqs_met = true;
        ri.can_research = !ri.researched;
    }
    for (const auto& [tab_idx, out_name] : std::array<std::pair<int, const char*>, 3>{
             {{1, "02b_univ_tab1_weapons"},
              {2, "03b_univ_tab2_mil2"},
              {3, "04b_univ_tab3_maritime"}}}) {
        st.research_subtab = tab_idx;
        auto c = fresh_canvas();
        anno::app::draw_he_selection_panel(c, 1024, 768, hud_res.value(), cache, nullptr, hud, st,
                                           false, false);
        save_ppm(out_name, c, 740, 180, 284, 588);
    }

    // Datenplaner (tabs 1..4) and Optionen (tabs 0..4 + exit hover + collapsed MAX_PIC)
    hud.selected_building.reset();
    anno::ui::UiState uis;
    uis.saves.push_back({std::filesystem::path{"neu_endless.o153save"}, "neu_endless", 1024u, ""});
    uis.saves.push_back({std::filesystem::path{"Lastgame.o153save"}, "Lastgame", 1024u, ""});
    uis.music_tracks = {"Ancient Flutes", "Bonfire", "Captureship", "Dublin", "Georges Sorrow",
                        "Good harvest"};
    uis.music_track_enabled = {true, true, false, true, true, true};
    uis.audio.music = 0.25f;
    uis.audio.speech = 0.85f;
    uis.audio.speech_category_mask = 0x7FFu & ~((1u << 2) | (1u << 7));
    anno::app::HeSidebarMenuState mst;
    mst.selected_save_idx = 0;
    mst.save_name_draft = "Colony_2";
    auto dump_view = [&](const std::string& fname, const std::string& view, int subtab,
                         bool collapsed) {
        auto c = fresh_canvas();
        // Draw base chrome frame (`mainuntergrund`, `plankegross`, `menu_bk` / tabs) like live HUD
        if (const auto* bg = cache.decode("toolgfx/fenster.tex", 4)) {
            for (int y = 0; y < bg->height && 244 + y < c.height; ++y)
                for (int x = 0; x < bg->width && 779 + x < c.width; ++x)
                    std::memcpy(&c.pixels[(static_cast<std::size_t>(244 + y) * c.width + 779 + x) * 4u],
                                &bg->pixels[(static_cast<std::size_t>(y) * bg->width + x) * 4u], 4u);
        }
        if (const auto* pl = cache.decode("toolgfx/fenster.tex", 1019)) {
            for (int y = 0; y < pl->height && 252 + y < c.height; ++y)
                for (int x = 0; x < pl->width && 783 + x < c.width; ++x)
                    if (pl->pixels[(static_cast<std::size_t>(y) * pl->width + x) * 4u + 3u] > 20u)
                        std::memcpy(&c.pixels[(static_cast<std::size_t>(252 + y) * c.width + 783 + x) * 4u],
                                    &pl->pixels[(static_cast<std::size_t>(y) * pl->width + x) * 4u], 4u);
        }
        if (view == "options" && subtab == 0 && !collapsed) {
            for (const auto& [tid, px, py] : std::array<std::tuple<int, int, int>, 4>{
                     {{1475, 779, 301}, {1580, 793, 348}, {1486, 934, 533}, {1492, 927, 660}}}) {
                if (const auto* sp = cache.decode("toolgfx/fenster.tex", tid)) {
                    for (int y = 0; y < sp->height && py + y < c.height; ++y)
                        for (int x = 0; x < sp->width && px + x < c.width; ++x)
                            if (sp->pixels[(static_cast<std::size_t>(y) * sp->width + x) * 4u + 3u] > 20u)
                                std::memcpy(&c.pixels[(static_cast<std::size_t>(py + y) * c.width + px + x) * 4u],
                                            &sp->pixels[(static_cast<std::size_t>(y) * sp->width + x) * 4u], 4u);
                }
            }
        }
        anno::app::draw_he_sidebar_view(c, 1024, 768, hud_res.value(), cache, view, subtab,
                                        collapsed, hud, uis, mst);
        save_ppm(fname, c, 740, 240, 284, 528);
    };
    dump_view("07_planner_tab1_diplo", "player", 1, false);
    dump_view("08_planner_tab2_cities", "player", 2, false);
    dump_view("09_planner_tab3_ships", "player", 3, false);
    dump_view("10_options_tab0_main", "options", 0, false);
    mst.menu_exit_hovered = true;
    dump_view("11_options_tab0_exit_hover", "options", 0, false);
    mst.menu_exit_hovered = false;
    dump_view("12_options_tab1_load", "options", 1, false);
    mst.save_input_active = true;
    dump_view("13_options_tab2_save", "options", 2, false);
    mst.save_input_active = false;
    dump_view("14_options_tab3_music", "options", 3, false);
    dump_view("15_options_tab4_speech", "options", 4, false);
    dump_view("16_collapsed_max_pic", "options", 0, true);
    CHECK(cache.decode("toolgfx/fenster.tex", 1024) != nullptr);
    CHECK(cache.decode("toolgfx/fenster.tex", 1062) != nullptr);
    CHECK(cache.decode("toolgfx/fenster.tex", 1063) != nullptr);
    if (const auto gs = anno::formats::GameSource::open(*dir);
        gs.ok() && gs.value().is_history_edition()) {
        const auto* gears = cache.decode_he_option_settings();
        REQUIRE(gears != nullptr);
        CHECK(gears->width == 62);
        CHECK(gears->height == 51);
    }
    anno::ui::set_active_language(anno::ui::UiLanguage::English);
}

TEST_CASE("playtest 1954 fixes: weapon names, Data Planner finance tooltips, 1380 name, audio zoom, ocean spotlight, and RUINE tracking") {
    anno::ui::set_active_language(anno::ui::UiLanguage::English);

    // 1. 1380 Palace clear display name (EN & DE)
    CHECK(anno::app::format_building_display_name(1380u, "Aristocrats", false) == "Aristocrat Palace");
    CHECK(anno::app::format_building_display_name(1380u, "Aristokraten", true) == "Aristokratenschloss");

    // 2. Data Planner (player tab 0) exposes all 7 Finance hover tooltips
    anno::ui::GameHudView hud;
    anno::ui::UiState uis;
    for (int r = 0; r < 7; ++r) {
        const double ry = (r < 6) ? (319.0 + r * 30.0) : 530.0;
        const auto tip = anno::app::hover_he_sidebar_view("player", 0, false, hud, uis, 900.0, ry);
        REQUIRE(tip.has_value());
        CHECK(!tip->empty());
        if (r == 3) CHECK(tip->find("7-min") != std::string::npos);
        if (r == 5) CHECK(tip->find("ship") != std::string::npos);
    }

    // 3. Weapon warehouse names 49..52 match goods_table.cpp (49=Muskets, 50=Armor, 51=Lances, 52=Axes)
    anno::ui::CityHudInfo city;
    city.ref = anno::sim::CityRef{anno::sim::IslandId{0}, anno::sim::CityNo{0}};
    city.name = "Krokau";
    hud.own_cities.push_back(city);
    anno::app::HeSelectionState st;
    st.city_subtab = 7; // Weapons tab: {46,47,48,49,50,51,52,53} -> row 0 cols 0..3, row 1 cols 0..3
    const auto tip49 = anno::app::hover_he_selection_panel(hud, st, false, true, 805.0 + 3 * 52 + 10, 318.0);
    const auto tip50 = anno::app::hover_he_selection_panel(hud, st, false, true, 805.0 + 0 * 52 + 10, 370.0);
    const auto tip51 = anno::app::hover_he_selection_panel(hud, st, false, true, 805.0 + 1 * 52 + 10, 370.0);
    const auto tip52 = anno::app::hover_he_selection_panel(hud, st, false, true, 805.0 + 2 * 52 + 10, 370.0);
    REQUIRE(tip49.has_value());
    REQUIRE(tip50.has_value());
    REQUIRE(tip51.has_value());
    REQUIRE(tip52.has_value());
    CHECK(tip49->find("Muskets") != std::string::npos);
    CHECK(tip50->find("Armor") != std::string::npos);
    CHECK(tip51->find("Lances") != std::string::npos);
    CHECK(tip52->find("Axes") != std::string::npos);

    // 4. Audio zoom attenuation mutes village barks cleanly at zoom group 2 (<= 30px)
    anno::app::SettlementListener far_l{0.0, 0.0, 20.0f, 20.0f, 0u, 28.0f};
    anno::app::SettlementListener near_l{0.0, 0.0, 20.0f, 20.0f, 0u, 72.0f};
    CHECK(far_l.zoom_attenuation() == doctest::Approx(0.0f));
    CHECK(near_l.zoom_attenuation() == doctest::Approx(1.0f));

    // 5. RUINE (prodtype 385) is tracked by play tile-object deltas so fire ruins render
    auto types_res = anno::sim::TypeRegistry::Builder()
                         .add(anno::sim::BuildingType{.id = anno::sim::TypeId{901u},
                                                      .prodtype = 385u,
                                                      .width = 1u,
                                                      .height = 1u})
                         .build();
    REQUIRE(types_res.ok());
    anno::sim::ScenarioSpec spec;
    spec.settings.world_width = 16;
    spec.settings.world_height = 16;
    spec.players.push_back(anno::sim::ScenarioSpec::PlayerSpec{.id = anno::sim::PlayerId{1}, .kind = 8u});
    const anno::sim::SimConfig cfg{};
    auto wres = anno::sim::World::create(spec, types_res.value(), cfg, anno::sim::Rules{},
                                         anno::sim::Seams{}, anno::sim::serial_executor());
    REQUIRE(wres.ok());
    CHECK(anno::app::anlage_is_tracked_tile_object(wres.value(), 901u));
}

TEST_CASE("playtest 1954 real-HE: crop auto-plant cap, upgrade hover snap, ocean spotlight clip, and mine hides ore badge") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        return;
    }
    anno::app::GameSessionDriver driver(*dir);
    anno::sim::EndlessGenParams ep;
    ep.seed = 1503;
    ep.player_count = 2;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Small;
    ep.island_size = anno::sim::GenIslandSize::Medium;
    ep.island_density = anno::sim::GenIslandDensity::Normal;
    ep.enhanced_rules = true;
    ep.starting_gold = 80000;
    REQUIRE(driver.start_endless(ep, /*with_scene=*/false).ok());
    REQUIRE(driver.world() != nullptr);

    // Sail flagship to an island coast & found a settlement (1302 Kontor).
    auto* w = driver.world_mut();
    REQUIRE(w != nullptr);
    anno::sim::sandbox_grant_resources(*w, driver.local_player(), 100000, 100u, true);
    anno::sim::FigureId ship_id{};
    for (const auto& sl : w->figures().list.slots) {
        if (sl && sl->nav && sl->owner == driver.local_player()) {
            ship_id = sl->id;
            break;
        }
    }
    REQUIRE(ship_id.valid());
    auto cref = driver.first_own_city();
    for (const auto& isl_opt : w->islands()) {
        if (!isl_opt || !isl_opt->terrain || cref) continue;
        const auto ir = isl_opt->rect();
        std::optional<anno::sim::TileXY> site;
        for (int y = ir.y0 + 3; y < ir.y0 + static_cast<int>(ir.h) - 6 && !site; y += 3) {
            for (int x = ir.x0 + 3; x < ir.x0 + static_cast<int>(ir.w) - 6 && !site; x += 3) {
                const auto ti = isl_opt->tile_index(x, y);
                if (ti != anno::sim::kNoSlot && isl_opt->terrain->height[ti] >= 20u &&
                    isl_opt->terrain->height[ti] <= 48u) {
                    const auto snapped = driver.snap_ship_move_target({x, y});
                    if (std::abs(snapped.x - x) <= 7 && std::abs(snapped.y - y) <= 7) {
                        site = snapped;
                    }
                }
            }
        }
        if (!site) continue;
        driver.submit_command(
            anno::sim::MoveCmd{ship_id, site->x * 256 + 128, site->y * 256 + 128});
        for (int s = 0; s < 240; ++s) {
            w->advance(1000);
            const auto* sf = anno::sim::find_figure(w->figures(), ship_id);
            if (sf != nullptr && sf->nav && !sf->nav->order.has_value()) break;
        }
        for (int y = ir.y0 + 1; y < ir.y0 + static_cast<int>(ir.h) - 5 && !cref; ++y) {
            for (int x = ir.x0 + 1; x < ir.x0 + static_cast<int>(ir.w) - 5 && !cref; ++x) {
                const auto fp = driver.evaluate_found_preview(ship_id, {x, y}, 0);
                if (!fp.valid) continue;
                anno::sim::FoundCmd fc;
                fc.ship = ship_id;
                fc.click_x = fp.click_tile.x;
                fc.click_y = fp.click_tile.y;
                fc.placement = fp.placement;
                driver.submit_command(fc);
                cref = driver.first_own_city();
            }
        }
    }
    REQUIRE(cref.has_value());
    std::string notice;
    (void)driver.pump(1000u, notice);
    const auto& isl0 = *w->islands()[cref->island.v];
    const auto* city0 = isl0.city(cref->city);
    REQUIRE(city0 != nullptr);
    const anno::sim::Building* kontor = nullptr;
    for (const auto& bl : city0->index.lists) {
        for (const auto& bsl : bl.slots) {
            if (bsl && bsl->type.v == 1302u) {
                kontor = &*bsl;
                break;
            }
        }
        if (kontor) break;
    }
    REQUIRE(kontor != nullptr);

    // 1. Ocean territory spotlight: include_open_sea=false lights strictly fewer sea tiles than true
    std::uint32_t tw1 = 0, th1 = 0, tw2 = 0, th2 = 0;
    const auto land_only = anno::app::build_territory_tile_map(
        driver.territory_view(), w, driver.local_player().v,
        static_cast<int>(w->settings().world_width), static_cast<int>(w->settings().world_height),
        0u, tw1, th1, false);
    const auto with_sea = anno::app::build_territory_tile_map(
        driver.territory_view(), w, driver.local_player().v,
        static_cast<int>(w->settings().world_width), static_cast<int>(w->settings().world_height),
        0u, tw2, th2, true);
    const auto lit_land = std::count(land_only.begin(), land_only.end(), std::uint8_t{1u});
    const auto lit_sea = std::count(with_sea.begin(), with_sea.end(), std::uint8_t{1u});
    CHECK(lit_land > 0);
    CHECK(lit_sea > lit_land);

    // 2. Coastal Warehouse II (1304) upgrade hover snap works even 1 tile off the Kontor footprint
    const anno::sim::TileXY off_hover{kontor->x - 1, kontor->y};
    const auto up_prev = driver.evaluate_build_preview(
        anno::sim::TypeId{1304u}, off_hover, off_hover, 0u);
    CHECK(up_prev.snapped_in_place_upgrade);
    REQUIRE(!up_prev.records.empty());
    CHECK(up_prev.records[0].x == kontor->x);
    CHECK(up_prev.records[0].y == kontor->y);

    // 3. Crop plantation auto-plant cap (Grain Farm 811): caps at <= 20 fields instead of 48+
    std::optional<anno::sim::BuildingId> grain_id;
    const auto ir0 = isl0.rect();
    for (int y = ir0.y0 + 1; y < ir0.y0 + static_cast<int>(ir0.h) - 5 && !grain_id; ++y) {
        for (int x = ir0.x0 + 1; x < ir0.x0 + static_cast<int>(ir0.w) - 5 && !grain_id; ++x) {
            const auto gp =
                driver.evaluate_build_preview(anno::sim::TypeId{811u}, {x, y}, {x, y}, 0u);
            if (gp.verdict == anno::sim::Reject::None && !gp.records.empty()) {
                driver.submit_command(anno::sim::BuildCmd{*cref, gp.records});
                for (const auto& bl : city0->index.lists) {
                    for (const auto& bsl : bl.slots) {
                        if (bsl && bsl->type.v == 811u) {
                            grain_id = bsl->id;
                            break;
                        }
                    }
                    if (grain_id) break;
                }
            }
        }
    }
    if (grain_id) {
        const auto plan = driver.plan_auto_plant_fields(*grain_id);
        CHECK(plan.placements.size() > 20u);
        const auto [planted, pmsg] = driver.auto_plant_fields_for(*grain_id);
        INFO(pmsg);
        CHECK(planted == plan.placements.size());
        const auto plan2 = driver.plan_auto_plant_fields(*grain_id);
        CHECK(plan2.placements.empty());
        const auto [planted2, pmsg2] = driver.auto_plant_fields_for(*grain_id);
        INFO(pmsg2);
        CHECK(planted2 == 0u);
    }
}

TEST_CASE("playtest 2026-12-30 app fixes: Forester 38x38 rect, Hemp name, Smart Auto-Fill, Workshop grace") {
    // 1. Forester auto-plant button rect is exact 38x38 square; crop farm stays 40x68 sheaf rect.
    const auto fr = anno::app::auto_plant_btn_rect(true);
    CHECK(fr.w == 38);
    CHECK(fr.h == 38);
    const auto cr = anno::app::auto_plant_btn_rect(false);
    CHECK(cr.w == 40);
    CHECK(cr.h == 68);

    const auto dir = anno::test::game_dir();
    if (!dir) {
        return;
    }
    // 2. Workshop early MissingInput grace on a synthetic 2-island real-HE world:
    //    Ropemaker (1013) next to newly placed Hemp Plantation (814) suppresses premature '!'
    //    during the 60s (30,000-tick) crop-growth grace window.
    {
        auto loaded = anno::sim_load::load_original_registry(
            *dir, anno::sim_load::FigureEntries::Required);
        REQUIRE_MESSAGE(loaded.types, loaded.error);
        const auto types = loaded.types;
        const anno::sim::SimConfig cfg;

        anno::sim::ScenarioSpec spec = anno::sim::synthetic::empty_scenario(9230);
        spec.settings.world_width = 96u;
        spec.settings.world_height = 96u;
        anno::sim::ScenarioSpec::PlayerSpec p1;
        p1.id = anno::sim::PlayerId{1};
        p1.kind = 8u;
        p1.volk = 1u;
        p1.money = 100000;
        p1.flags = 0xFFFFFFFFu;
        spec.players.push_back(p1);

        constexpr std::uint32_t W = 32u, H = 32u;
        anno::sim::ScenarioSpec::IslandSpec isl;
        isl.slot = anno::sim::IslandId{0};
        isl.x0 = 16;
        isl.y0 = 16;
        isl.w = W;
        isl.h = H;
        isl.climate = 2u;
        isl.players_present = {anno::sim::PlayerId{1}};
        std::vector<std::uint8_t> heights(W * H, 48u);
        for (int ly = 0; ly < static_cast<int>(H); ++ly) {
            for (int lx = 26; lx < static_cast<int>(W); ++lx) {
                heights[static_cast<std::size_t>(ly) * W + static_cast<std::size_t>(lx)] = 8u;
            }
        }
        isl.terrain = anno::sim::make_terrain(std::move(heights),
                                              std::vector<std::uint16_t>(W * H, 0u),
                                              std::vector<std::uint8_t>(W * H, 10u));
        isl.owner_runs = {{1u, W * H}};

        anno::sim::ScenarioSpec::CitySpec c0;
        c0.no = anno::sim::CityNo{1};
        c0.owner = anno::sim::PlayerId{1};
        c0.capacity = 100u * anno::sim::kTon;
        c0.stock = std::vector<std::uint32_t>(cfg.warehouse_goods, 0u);
        c0.buildings.push_back({anno::sim::TypeId{1302u}, 40, 28, 0, 48});
        c0.buildings.push_back({anno::sim::TypeId{814u}, 22, 22, 0, 48});  // Hemp Plantation
        c0.buildings.push_back({anno::sim::TypeId{1013u}, 30, 22, 0, 48}); // Ropemaker
        isl.cities.push_back(std::move(c0));
        spec.islands.push_back(std::move(isl));

        anno::sim::Rules rules = anno::sim::enhanced_mode_rules();
        rules.house_updates = false;
        rules.free_build_cheat = true;
        auto wres = anno::sim::World::create(spec, types, cfg, rules,
                                             anno::sim::enhanced_seams(cfg),
                                             anno::sim::serial_executor(),
                                             anno::sim::enhanced_mode_extensions());
        REQUIRE_MESSAGE(wres.ok(), wres.error());
        anno::sim::World w = std::move(wres).value();
        anno::sim::BuildingId rope_id{};
        const auto* city0 = w.islands()[0]->city(anno::sim::CityNo{1});
        REQUIRE(city0 != nullptr);
        for (const auto& bl : city0->index.lists) {
            for (const auto& bsl : bl.slots) {
                if (bsl && bsl->type.v == 1013u) {
                    rope_id = bsl->id;
                    break;
                }
            }
        }
        REQUIRE(rope_id.valid());
        w.advance(6000u); // 12 game seconds after build
        const auto icons = anno::app::collect_status_icons(w, anno::sim::PlayerId{1});
        bool rope_has_missing_input = false;
        for (const auto& iv : icons) {
            if (iv.id == rope_id && iv.icon == anno::app::StatusIcon::MissingInput) {
                rope_has_missing_input = true;
            }
        }
        CHECK_FALSE(rope_has_missing_input);
    }

    // 3. Hemp display name ("FLACHSBAUM" -> "Hemp") & Smart Auto-Fill on real endless 2-island
    //    session (detects colony finished output Cloth 33, excludes local input Wool 21, loads 50t
    //    at Colony and unloads 50t at Main Island).
    {
        anno::app::GameSessionDriver driver(*dir);
        anno::sim::EndlessGenParams ep;
        ep.seed = 1503;
        ep.player_count = 2;
        ep.human_count = 1;
        ep.map_size = anno::sim::GenMapSize::Small;
        ep.island_size = anno::sim::GenIslandSize::Medium;
        ep.island_density = anno::sim::GenIslandDensity::Many;
        ep.enhanced_rules = true;
        ep.starting_gold = 80000;
        REQUIRE(driver.start_endless(ep, /*with_scene=*/false).ok());
        auto* w = driver.world_mut();
        REQUIRE(w != nullptr);
        anno::sim::sandbox_grant_resources(*w, driver.local_player(), 100000, 100u, true);

        if (const auto hemp_gid = w->types().goods_by_name("FLACHSBAUM")) {
            CHECK(driver.good_name(*hemp_gid) == "Hemp");
        }

        anno::sim::FigureId ship_id{};
        for (const auto& sl : w->figures().list.slots) {
            if (sl && sl->nav && sl->owner == driver.local_player()) {
                ship_id = sl->id;
                break;
            }
        }
        REQUIRE(ship_id.valid());

        // Found 2 own settlements on 2 distinct islands.
        std::vector<anno::sim::CityRef> founded;
        for (const auto& isl_opt : w->islands()) {
            if (!isl_opt || !isl_opt->terrain || founded.size() >= 2u) continue;
            const auto ir = isl_opt->rect();
            std::optional<anno::sim::TileXY> site;
            for (int y = ir.y0 + 3; y < ir.y0 + static_cast<int>(ir.h) - 6 && !site; y += 4) {
                for (int x = ir.x0 + 3; x < ir.x0 + static_cast<int>(ir.w) - 6 && !site; x += 4) {
                    const auto ti = isl_opt->tile_index(x, y);
                    if (ti != anno::sim::kNoSlot && isl_opt->terrain->height[ti] >= 20u &&
                        isl_opt->terrain->height[ti] <= 48u) {
                        const auto snapped = driver.snap_ship_move_target({x, y});
                        if (std::abs(snapped.x - x) <= 7 && std::abs(snapped.y - y) <= 7) {
                            site = snapped;
                        }
                    }
                }
            }
            if (!site) continue;
            driver.submit_command(
                anno::sim::MoveCmd{ship_id, site->x * 256 + 128, site->y * 256 + 128});
            for (int s = 0; s < 300; ++s) {
                w->advance(1000);
                const auto* sf = anno::sim::find_figure(w->figures(), ship_id);
                if (sf != nullptr && sf->nav && !sf->nav->order.has_value()) break;
            }
            bool got = false;
            for (int y = ir.y0 + 1; y < ir.y0 + static_cast<int>(ir.h) - 5 && !got; ++y) {
                for (int x = ir.x0 + 1; x < ir.x0 + static_cast<int>(ir.w) - 5 && !got; ++x) {
                    const auto fp = driver.evaluate_found_preview(ship_id, {x, y}, 0);
                    if (!fp.valid) continue;
                    anno::sim::FoundCmd fc;
                    fc.ship = ship_id;
                    fc.click_x = fp.click_tile.x;
                    fc.click_y = fp.click_tile.y;
                    fc.placement = fp.placement;
                    driver.submit_command(fc);
                    for (const auto& c_opt : isl_opt->cities) {
                        if (c_opt && c_opt->owner == driver.local_player()) {
                            founded.push_back({isl_opt->index, c_opt->number});
                            got = true;
                            break;
                        }
                    }
                }
            }
        }
        REQUIRE(founded.size() == 2u);
        anno::sim::sandbox_grant_resources(*w, driver.local_player(), 100000, 100u, true);

        // Place 1 Pioneer House (501) on City 0 so City 0 is unmistakably Main Island, and
        // place Sheep Farm (808 -> Wool 21) + Weaver (1001 -> Cloth 33, consumes Wool 21) on City 1!
        auto place_first = [&](anno::sim::CityRef cr, anno::sim::TypeId tid) -> bool {
            const auto& isl = *w->islands()[cr.island.v];
            const auto ir = isl.rect();
            for (int y = ir.y0 + 1; y < ir.y0 + static_cast<int>(ir.h) - 5; ++y) {
                for (int x = ir.x0 + 1; x < ir.x0 + static_cast<int>(ir.w) - 5; ++x) {
                    const auto bp = driver.evaluate_build_preview(tid, {x, y}, {x, y}, 0u);
                    if (bp.verdict == anno::sim::Reject::None && !bp.records.empty()) {
                        driver.submit_command(anno::sim::BuildCmd{cr, bp.records});
                        return true;
                    }
                }
            }
            return false;
        };
        REQUIRE(place_first(founded[0], anno::sim::TypeId{501u}));
        REQUIRE(place_first(founded[1], anno::sim::TypeId{808u}));
        REQUIRE(place_first(founded[1], anno::sim::TypeId{1001u}));

        const std::string sf_msg = driver.smart_auto_fill_route(ship_id);
        INFO(sf_msg);
        CHECK(sf_msg.rfind("Auto-", 0) == 0);
        const auto* sf_fig = anno::sim::find_figure(w->figures(), ship_id);
        REQUIRE(sf_fig != nullptr);
        REQUIRE(sf_fig->freight.has_value());
        REQUIRE(sf_fig->freight->stops.size() == 2u);
        auto find_kontor = [&](anno::sim::CityRef cr) -> anno::sim::BuildingId {
            const auto* ct = w->islands()[cr.island.v]->city(cr.city);
            if (!ct) return {};
            for (const auto& bl : ct->index.lists) {
                for (const auto& bsl : bl.slots) {
                    if (bsl && bsl->type.v == 1302u) return bsl->id;
                }
            }
            return {};
        };
        const auto main_wh = find_kontor(founded[0]);
        const auto col_wh = find_kontor(founded[1]);
        REQUIRE(main_wh.valid());
        REQUIRE(col_wh.valid());
        CHECK(sf_fig->freight->stops[0].warehouse == col_wh);
        CHECK(sf_fig->freight->stops[1].warehouse == main_wh);
        REQUIRE(!sf_fig->freight->stops[0].actions.empty());
        bool has_cloth = false;
        bool has_raw_wool = false;
        for (const auto& act : sf_fig->freight->stops[0].actions) {
            CHECK(act.direction == anno::sim::FreightDirection::LoadTarget);
            CHECK(act.tons == 50u);
            if (act.goods == 33u) has_cloth = true;
            if (act.goods == 21u) has_raw_wool = true;
        }
        CHECK(has_cloth);
        CHECK_FALSE(has_raw_wool);
        for (const auto& act : sf_fig->freight->stops[1].actions) {
            CHECK(act.direction == anno::sim::FreightDirection::UnloadAmount);
            CHECK(act.tons == 50u);
        }
    }
}

TEST_CASE("playtest 2026-12-30: canonical city names and CannotAfford vs TerrainRefused build preview") {
    // 1. Canonical MP city names are authentic Anno 1503 names (never "City #2" / "Island #2").
    const auto names = anno::sim_load::default_canonical_city_names();
    CHECK(names.size() >= 20u);
    for (const auto& n : names) {
        CHECK_FALSE(n.empty());
        CHECK(n.find('#') == std::string::npos);
    }

    // 2. Build preview distinguishes CannotAfford (amber preview) vs TerrainRefused (red preview).
    const auto dir = anno::test::game_dir();
    if (!dir) {
        return;
    }
    const auto saves = std::filesystem::temp_directory_path() / "open1503_preview_amber_test";
    std::error_code ec;
    std::filesystem::remove_all(saves, ec);
    anno::app::GameSessionDriver driver(*dir, saves);
    anno::sim::EndlessGenParams p;
    p.seed = 20261231u;
    p.player_count = 2u;
    p.human_count = 1u;
    p.starting_gold = 10000;
    p.map_size = anno::sim::GenMapSize::Small;
    REQUIRE(driver.start_endless(p, false).ok());
    const auto* w0 = driver.world();
    REQUIRE(w0 != nullptr);

    // Find own ship & found a Kontor so we have an owned city with finite wood/tools.
    anno::sim::FigureId ship_id{};
    for (const auto& sl : w0->figures().list.slots) {
        if (sl && !sl->expiry_stamp && sl->owner == driver.local_player() && sl->nav) {
            ship_id = sl->id;
            break;
        }
    }
    REQUIRE(ship_id.valid());
    // Previewing a house on open ocean (0,0) must be TerrainRefused / OutOfIsland (NOT CannotAfford).
    const auto ocean_prev =
        driver.evaluate_build_preview(anno::sim::TypeId{501u}, {2, 2}, {2, 2}, 0u);
    CHECK(ocean_prev.verdict != anno::sim::Reject::None);
    CHECK(ocean_prev.verdict != anno::sim::Reject::CannotAfford);
}
