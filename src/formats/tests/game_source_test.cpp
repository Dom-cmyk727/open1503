#include <atomic>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include <doctest/doctest.h>

#include <anno/formats/game_source.hpp>

#include "../src/game_source_path.hpp"

namespace fs = std::filesystem;
using anno::formats::GameSource;

namespace {

/// A fresh, empty folder under the system's temporary folder, removed again at scope exit.
struct TempTree {
    fs::path root;
    TempTree() {
        static std::atomic<int> counter{0};
        root = fs::temp_directory_path() /
               ("anno_game_source_test_" + std::to_string(std::random_device{}()) + "_" +
                std::to_string(counter++));
        fs::remove_all(root);
        fs::create_directories(root);
    }
    ~TempTree() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    TempTree(const TempTree&) = delete;
    TempTree& operator=(const TempTree&) = delete;
};

void touch(const fs::path& file, std::string_view text = "0123456789abcdefXYZ") {
    fs::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary);
    out << text;
}

/// A History Edition skeleton: Anlagen.addon plus a Languages folder.
void make_history_edition(const fs::path& dir) {
    touch(dir / "Anlagen.addon");
    fs::create_directories(dir / "Languages");
}

} // namespace

TEST_CASE("game source: steam_library_paths reads every path of libraryfolders.vdf") {
    const std::string vdf = "\"libraryfolders\"\n"
                            "{\n"
                            "\t\"0\"\n"
                            "\t{\n"
                            "\t\t\"path\"\t\t\"/home/someone/.local/share/Steam\"\n"
                            "\t\t\"label\"\t\t\"\"\n"
                            "\t\t\"apps\"\n"
                            "\t\t{\n"
                            "\t\t\t\"1234\"\t\t\"5678\"\n"
                            "\t\t}\n"
                            "\t}\n"
                            "\t\"1\"\n"
                            "\t{\n"
                            "\t\t\"PATH\"\t\t\"/mnt/games/Steam Library\"\n"
                            "\t}\n"
                            "\t\"2\"\n"
                            "\t{\n"
                            "\t\t\"path\"\t\t\"D:\\\\SteamLibrary\"\n"
                            "\t}\n"
                            "}\n";
    const auto paths = anno::formats::steam_library_paths(vdf);
    REQUIRE(paths.size() == 3);
    CHECK(paths[0] == fs::path("/home/someone/.local/share/Steam"));
    CHECK(paths[1] == fs::path("/mnt/games/Steam Library"));
    CHECK(paths[2] == fs::path("D:\\SteamLibrary"));
    CHECK(anno::formats::steam_library_paths("").empty());
    CHECK(anno::formats::steam_library_paths("\"path\"").empty());
}

TEST_CASE("game source: unix_game_dir_candidates finds Steam, Heroic and Wine prefix installs") {
    TempTree t;
    const fs::path home = t.root / "home";
    const fs::path extra_lib = t.root / "games" / "SteamLibrary";
    // A second Steam library, listed in libraryfolders.vdf, holds the History Edition.
    // generic_string() avoids unescaped Windows backslashes being eaten by VDF unescaping.
    touch(home / ".local" / "share" / "Steam" / "steamapps" / "libraryfolders.vdf",
          "\"libraryfolders\"\n{\n\t\"0\"\n\t{\n\t\t\"path\"\t\t\"" + extra_lib.generic_string() +
              "\"\n\t}\n}\n");
    const fs::path steam_he = extra_lib / "steamapps" / "common" / "Anno 1503 - History Edition";
    fs::create_directories(steam_he);
    // Heroic's GOG folder, a Ubisoft install in a Heroic prefix, a GOG install in ~/.wine.
    const fs::path heroic_gog = home / "Games" / "Heroic" / "Anno 1503 AD";
    fs::create_directories(heroic_gog);
    const fs::path ubi = home / "Games" / "Heroic" / "Prefixes" / "default" / "Ubisoft Connect" /
                         "drive_c" / "Program Files (x86)" / "Ubisoft" / "Ubisoft Game Launcher" /
                         "games" / "Anno 1503 - History Edition";
    fs::create_directories(ubi);
    const fs::path wine_gog = home / ".wine" / "drive_c" / "GOG Games" / "ANNO 1503 A.D.";
    fs::create_directories(wine_gog);
    // Not an Anno 1503 folder.
    fs::create_directories(home / "Games" / "Heroic" / "Anno 1602 AD");

    const auto found = anno::formats::unix_game_dir_candidates(home);
    REQUIRE(found.size() == 4);
    CHECK(found[0] == steam_he);
    CHECK(found[1] == heroic_gog);
    // Windows strips trailing dots on directory creation, so compare by filesystem identity.
    CHECK(fs::equivalent(found[2], wine_gog));
    CHECK(found[3] == ubi);
    CHECK(anno::formats::unix_game_dir_candidates(t.root / "nobody").empty());
    CHECK(anno::formats::unix_game_dir_candidates(fs::path()).empty());
}

TEST_CASE("game source: a German History Edition resolves its scenarios under Languages/Ger") {
    TempTree t;
    const fs::path he = t.root / "Anno 1503 - History Edition";
    make_history_edition(he);
    touch(he / "Languages" / "Ger" / "Scenes" / "0200Single" / "Single_01.sze");
    fs::create_directories(he / "Scenes" / "Islands");

    CHECK(anno::formats::history_language_dir(he) == he / "Languages" / "Ger");
    const auto opened = GameSource::open(he);
    REQUIRE(opened);
    CHECK(opened.value().is_history_edition());
    CHECK(opened.value().language == "Ger");
    const auto scene = opened.value().resolve_scene("0200Single/Single_01.sze");
    REQUIRE(scene);
    CHECK(*scene == he / "Languages" / "Ger" / "Scenes" / "0200Single" / "Single_01.sze");

    // English wins when both are installed; with neither, the English path is named.
    fs::create_directories(he / "Languages" / "Eng");
    CHECK(anno::formats::history_language_dir(he) == he / "Languages" / "Eng");
    CHECK(anno::formats::history_language_dir(t.root / "empty") ==
          t.root / "empty" / "Languages" / "Eng");
}

TEST_CASE("game source: first_game_dir prefers the History Edition over GOG") {
    TempTree t;
    const fs::path gog = t.root / "Anno 1503 AD";
    touch(gog / "Anlagen.dat");
    const fs::path he = t.root / "Anno 1503 - History Edition";
    make_history_edition(he);
    const fs::path other = t.root / "Anno 1503 empty";
    fs::create_directories(other);

    CHECK(anno::formats::first_game_dir({other, gog, he}) == he);
    CHECK(anno::formats::first_game_dir({other, gog}) == gog);
    CHECK_FALSE(anno::formats::first_game_dir({other}).has_value());
    CHECK_FALSE(anno::formats::first_game_dir({}).has_value());
}

TEST_CASE("game source: case-insensitive toolgfx/font lookup resolves MainSmall.zei on Linux") {
    TempTree t;
    const fs::path he = t.root / "Anno 1503 - History Edition";
    make_history_edition(he);
    const fs::path he_font = he / "Languages" / "Ger" / "ToolGfx" / "MainSmall.zei";
    touch(he_font, "ZEI_HEADER_AND_GLYPH_PAYLOAD_DATA");
    const auto he_gs = GameSource::open(he, "Ger");
    REQUIRE(he_gs);
    const fs::path got_he = he_gs.value().resolve_relative("toolgfx/mainsmall.zei");
    CHECK(fs::is_regular_file(got_he));
    CHECK(fs::equivalent(got_he, he_font));
#ifndef _WIN32
    CHECK(got_he.filename() == "MainSmall.zei");
#endif

    const fs::path gog = t.root / "Anno 1503 AD";
    touch(gog / "Anlagen.dat");
    const fs::path gog_font = gog / "ToolGfx" / "MainSmall.zei";
    touch(gog_font, "ZEI_HEADER_AND_GLYPH_PAYLOAD_DATA");
    const auto gog_gs = GameSource::open(gog);
    REQUIRE(gog_gs);
    const fs::path got_gog = gog_gs.value().toolgfx_path("mainsmall.zei");
    CHECK(fs::is_regular_file(got_gog));
    CHECK(fs::equivalent(got_gog, gog_font));
#ifndef _WIN32
    CHECK(got_gog.filename() == "MainSmall.zei");
#endif
}

TEST_CASE("game source: exercise the case fallback even on a case-insensitive filesystem") {
    TempTree t;
    using anno::formats::detail::match_component;
    const auto he = t.root / "Game";
    const auto lang = he / "lAnGuAgEs" / "gER";
    const auto font = lang / "MainSmall.ZeI";
    const auto scene = lang / "sCenes" / "EpisOde" / "Test.SZE";
    touch(he / "ANLAGEN.AddOn");
    touch(font);
    touch(scene);
    // Call the production directory scan directly: Windows normally finds this via exists().
    const auto languages = match_component(he, "Languages");
    REQUIRE(languages == lang.parent_path());
    REQUIRE(match_component(languages, "ger") == lang);
    CHECK(match_component(lang, "mainsmall.zei") == font);
    CHECK(match_component(lang, "missing.zei").empty());
    CHECK(match_component(lang / "missing", "font.zei").empty());
    const auto src = GameSource::open(he, "Ger");
    REQUIRE(src);
    CHECK(fs::equivalent(src.value().resolve_relative("ToolGfx\\mainsmall.zei"), font));
    CHECK(fs::equivalent(anno::formats::history_language_dir(he), lang));
    const auto found = src.value().resolve_scene("episode/test.sze");
    REQUIRE(found.has_value());
    CHECK(fs::equivalent(*found, scene));
    if (!fs::exists(lang / "mainsmall.zei")) {
        // Case twins can coexist on Linux. Exact spelling takes priority and an ambiguous
        // fold has a reproducible winner regardless of the directory enumeration order.
        touch(lang / "MAiNSmall.ZEI");
        CHECK(src.value().toolgfx_path("MainSmall.ZeI") == font);
        CHECK(src.value().toolgfx_path("mainsmall.zei") == lang / "MAiNSmall.ZEI");
    }
}
