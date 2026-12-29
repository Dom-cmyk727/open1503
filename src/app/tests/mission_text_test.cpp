#include <doctest/doctest.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <tuple>

#include <anno/app/mission_text.hpp>
#include <anno/app/mp_play_driver.hpp>
#include <anno/test/game_dir.hpp>
#include <anno/ui/screens.hpp>
using anno::app::MissionTextEntry;

TEST_CASE("mission text: rows, marks, hidden entries and Windows-1252") {
    const auto e = anno::app::parse_mission_text(
        "<html><head><title>T</title></head><table><tr><td><p><a name=\"goal_1\">#1*</a></p></td>"
        "<td><p><![if !vml]><img width=19 height=12\n src=\"image001.gif\"><![endif]>Build\n  a "
        "\xfc-city\x85</p></td></tr>"
        "<TR><TD><a name=\"Goal_2\">#2*</a><p>***HIDE***</p></TD><TD><img width=19 height=18 "
        "src=\"image002.gif\">Done &amp; over</TD></TR>"
        "<tr><td>story</td><td>Text&nbsp;only</td></tr></table>");
    REQUIRE(e.size() == 3);
    CHECK(e[0].key == "GOAL_1");
    CHECK(e[0].text == "Build a \xc3\xbc-city...");
    CHECK(e[0].mark == MissionTextEntry::Mark::Open);
    CHECK_FALSE(e[0].hidden);
    CHECK(e[1].key == "GOAL_2");
    CHECK(e[1].text == "Done & over");
    CHECK(e[1].mark == MissionTextEntry::Mark::Done);
    CHECK(e[1].hidden);
    CHECK(e[2].key.empty());
    CHECK(e[2].mark == MissionTextEntry::Mark::Text);
    CHECK(anno::app::parse_mission_text("<head>x</head><p>plain</p>").at(0).text == "plain");
    CHECK(anno::app::parse_mission_text("<a name=\"x").size() <= 1);
    CHECK(anno::app::parse_mission_text("").empty());
}

TEST_CASE("mission text: campaign mission 2 finds its quest log and story (game files)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const auto scenario = *dir / "Scenes" / "0100Kampagne01" / "S01_02_01.sze";
    const std::vector<std::string> keys{"SZENARIO02_100060", "SZENARIO02_100061"};
    const auto log = anno::app::load_quest_log(scenario, keys);
    const auto open = std::find_if(log.begin(), log.end(), [&](auto& e) { return e.key == keys[0]; });
    const auto done = std::find_if(log.begin(), log.end(), [&](auto& e) { return e.key == keys[1]; });
    REQUIRE(open != log.end());
    REQUIRE(done != log.end());
    CHECK(open->mark == MissionTextEntry::Mark::Open);
    CHECK_FALSE(open->hidden);
    CHECK(done->mark == MissionTextEntry::Mark::Done);
    CHECK(done->hidden);
    CHECK_FALSE(anno::app::load_story_text(scenario, "CAMPAIGN01_02_03.HTM").empty());
    CHECK(anno::app::load_story_text(scenario, "NOT_THERE.HTM").empty());
}

TEST_CASE("mission text: campaign mission 2 through the game driver, saved and loaded (game files)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const auto saves = std::filesystem::temp_directory_path() / "open1503_mission_test";
    std::filesystem::create_directories(saves);
    anno::app::GameSessionDriver drv(*dir, saves);
    const auto scenario = *dir / "Scenes" / "0100Kampagne01" / "S01_02_01.sze";
    const auto started = drv.start_scenario(scenario, true, false);
    REQUIRE_MESSAGE(started.ok(), (started.ok() ? "" : started.error()));
    const auto view = [&] { return drv.build_game_hud_view({}, 0, 60.0, false, false); };
    (void)drv.drain_sim_notices();
    const auto events = drv.drain_mission_events();
    CHECK(std::count_if(events.begin(), events.end(), [](const auto& e) {
              return e.story.empty() && !e.camera && e.zoom == 0 && e.movie.empty();
          }) == 1);
    CHECK(std::count_if(events.begin(), events.end(), [](const auto& e) { return e.zoom == 2; }) == 1);
    const auto game = view();
    CHECK_FALSE(game.mission_over);
    CHECK_FALSE(game.local_player_victorious);
    CHECK_FALSE(game.local_player_defeated);
    CHECK(std::count_if(game.mission_lines.begin(), game.mission_lines.end(), [](const auto& l) {
              return l.mark == anno::ui::MissionLine::Mark::Open;
          }) >= 3);
    CHECK(std::none_of(game.mission_lines.begin(), game.mission_lines.end(), [](const auto& l) {
        return l.mark == anno::ui::MissionLine::Mark::Done;
    }));

    if (const char* out_dir = std::getenv("OPEN1503_UI_DUMP_DIR")) {
        for (const auto [w, h, name] : {std::tuple{1280u, 720u, "desktop"}, {800u, 480u, "small"}}) {
            anno::assets::Rgba target;
            target.width = w;
            target.height = h;
            anno::ui::UiState st;
            st.screen = anno::ui::AppScreen::InGame;
            st.use_he_hud = true;
            const auto shot = [&](const std::string& what, const anno::ui::GameHudView& g) {
                target.pixels.assign(static_cast<std::size_t>(w) * h * 4, 90);
                (void)anno::ui::render_and_handle_ui(target, st, g, {}, {}, 1000);
                std::ofstream out(std::string(out_dir) + "/mission_" + what + "_" + name + ".ppm",
                                  std::ios::binary);
                out << "P6\n" << w << " " << h << "\n255\n";
                for (std::size_t i = 0; i < target.pixels.size(); i += 4)
                    out.write(reinterpret_cast<const char*>(&target.pixels[i]), 3);
            };
            st.overlay = anno::ui::InGameOverlay::MissionPanel;
            shot("goals", game);
            st.overlay = anno::ui::InGameOverlay::InGameMenu;
            shot("menu", game);
            st.overlay = anno::ui::InGameOverlay::None;
            st.mission_texts = {anno::app::load_story_text(scenario, "CAMPAIGN01_02_03.HTM")};
            shot("story", game);
            st.mission_texts.clear();
            auto over = game;
            over.mission_over = over.local_player_victorious = true;
            shot("won", over);
        }
    }

    const auto saved = drv.save_game_file("mission");
    REQUIRE_MESSAGE(saved.ok(), (saved.ok() ? "" : saved.error()));
    anno::app::GameSessionDriver other(*dir, saves);
    REQUIRE(other.load_save_file(saved.value(), false).ok());
    const auto loaded = other.build_game_hud_view({}, 0, 60.0, false, false);
    REQUIRE(loaded.mission_lines.size() == game.mission_lines.size());
    for (std::size_t i = 0; i < loaded.mission_lines.size(); ++i)
        CHECK(loaded.mission_lines[i].text == game.mission_lines[i].text);
    std::filesystem::remove(saved.value());
}

TEST_CASE("mission text: mission 4's demands can be paid in the diplomacy window (game files)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const auto saves = std::filesystem::temp_directory_path() / "open1503_mission_test";
    std::filesystem::create_directories(saves);
    anno::app::GameSessionDriver drv(*dir, saves);
    const auto started =
        drv.start_scenario(*dir / "Scenes" / "0100Kampagne01" / "S01_04_01.sze", true, false);
    REQUIRE_MESSAGE(started.ok(), (started.ok() ? "" : started.error()));
    auto game = drv.build_game_hud_view({}, 0, 60.0, false, false);
    const auto row = [&](std::uint32_t id) -> anno::ui::DiplomacyPlayerRow& {
        return *std::find_if(game.diplomacy.begin(), game.diplomacy.end(),
                             [&](const auto& d) { return d.id.v == id; });
    };
    CHECK(row(1).tribute.find("10000") == 0);
    CHECK(row(2).tribute.find("50t ") == 0);
    CHECK(row(2).tribute.size() > 4); // the good has a name
    CHECK(row(3).tribute.empty());

    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    anno::ui::UiState st;
    st.screen = anno::ui::AppScreen::InGame;
    st.use_he_hud = true;
    st.overlay = anno::ui::InGameOverlay::DiplomacyPanel;
    const auto click = [&] {
        target.pixels.assign(std::size_t{1280} * 720 * 4, 90);
        anno::ui::UiInput in;
        in.mouse_x = 900;
        in.mouse_y = 194; // the button in the first row
        in.mouse_clicked = true;
        return anno::ui::render_and_handle_ui(target, st, game, {}, in, 1000).actions.size();
    };
    row(1).can_pay_tribute = false;
    CHECK(click() == 0);
    row(1).can_pay_tribute = true;
    CHECK(click() == 1);
    if (const char* out_dir = std::getenv("OPEN1503_UI_DUMP_DIR")) {
        std::ofstream out(std::string(out_dir) + "/tribute.ppm", std::ios::binary);
        out << "P6\n1280 720\n255\n";
        for (std::size_t i = 0; i < target.pixels.size(); i += 4)
            out.write(reinterpret_cast<const char*>(&target.pixels[i]), 3);
    }
}
