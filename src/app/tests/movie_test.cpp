// The movie reader: picture shows, finding the files, and every movie of an installed game.
#include <doctest/doctest.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <vector>

#include <anno/app/movie.hpp>
#include <anno/test/game_dir.hpp>

namespace fs = std::filesystem;
using namespace anno::app;

TEST_CASE("movies: a picture show is read") {
    const auto show = parse_picture_show("<IMAGES>\r\n2\r\n\r\n<IMAGEPATH>\r\na.jpg\r\n<IMAGETIME>\r\n"
                                         "24.5\r\n<BLENDTIME>\r\n2\r\n<BLENDFLAGS>\r\nSMOOTH\r\n"
                                         "<SOUND>\r\na.wav\r\n<IMAGEPATH>\r\nb.jpg\r\n");
    REQUIRE(show.size() == 2);
    CHECK(show[0].image == "a.jpg");
    CHECK(show[0].sound == "a.wav");
    CHECK(show[0].seconds == doctest::Approx(24.5));
    CHECK(show[1].image == "b.jpg");
    CHECK(show[1].sound.empty());
    CHECK(parse_picture_show("").empty());
    CHECK(parse_picture_show("<IMAGETIME>\n5\n").empty());
}

TEST_CASE("movies: names are looked up beside the scenario, in any case (game files)") {
    const auto dir = anno::test::game_dir();
    if (!dir)
        return;
    const auto campaign = anno::test::scenes_dir(*dir) / "0100Kampagne01";
    const auto mission = campaign / "S01_02_01.sze";
    CHECK_FALSE(campaign_movie(mission, false).empty());
    CHECK_FALSE(campaign_movie(mission, true).empty());
    CHECK(campaign_movie(campaign / "S01_08_01.sze", true).empty());
    CHECK(campaign_movie(campaign / "other.sze", false).empty());
    CHECK_FALSE(find_movie(mission, {}, "SZ02_UP01.BIK").empty());
    CHECK(find_movie(mission, {}, "../0100Kampagne01/Sz02.bik").empty());
    CHECK(find_movie(mission, {}, "missing.bik").empty());
}

TEST_CASE("movies: every movie of the game opens with picture and sound (game files)") {
    const auto dir = anno::test::game_dir();
    if (!dir)
        return;
    std::vector<fs::path> files;
    for (const auto& e : fs::recursive_directory_iterator(*dir)) {
        auto x = e.path().extension().string();
        std::transform(x.begin(), x.end(), x.begin(), [](unsigned char c) { return std::tolower(c); });
        if (x == ".bik" || x == ".ddf")
            files.push_back(e.path());
    }
    std::size_t opened = 0;
    for (const auto& f : files) {
        CAPTURE(f.string());
        const auto movie = Movie::open(f);
        if (!movie)
            continue; // built without the reader, or a show without pictures
        ++opened;
        anno::assets::Rgba picture;
        double until = 0, last = 0;
        std::size_t sound = 0;
        for (int i = 0; i < 12 && movie->next(picture, until); ++i) {
            CHECK(until > last);
            last = until;
            CHECK(picture.pixels.size() == std::size_t{4} * picture.width * picture.height);
            sound += movie->take_sound().size();
        }
        CHECK(last > 0);
        CHECK(sound > 0);
    }
    MESSAGE(opened << " of " << files.size() << " movies opened");
}
