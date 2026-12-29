// The campaign's progress in the profile.
#include <filesystem>

#include <doctest/doctest.h>

#include <anno/app/campaign.hpp>
#include <anno/app/user_profile.hpp>
using namespace anno::app;
using anno::sim::CarriedUnit;
using anno::sim::ShipHold;

TEST_CASE("campaign: won missions and what they send on are kept in the profile") {
    CHECK(campaign_mission("a/S01_03_01.sze") == "S01_03_01");
    CHECK(campaign_mission("a/s01_03_01.SZE") == "S01_03_01");
    CHECK(campaign_mission("a/Single_01.sze").empty());
    CHECK(campaign_mission("").empty());

    const auto dir = std::filesystem::temp_directory_path() / "open1503_campaign_test" / "saves";
    std::filesystem::remove_all(dir.parent_path());
    std::filesystem::create_directories(dir);
    CHECK(campaign_won(dir).empty());
    CHECK(campaign_cargo(dir, "S01_02_01").empty());
    REQUIRE(save_profile_value(dir, "player_name", "Someone"));

    CarriedUnit ship{1501, 77, 0, 0, 0, 2, {ShipHold{42, 12800}, ShipHold{}}};
    CarriedUnit archer{701, 5, 1, 1, 0, 0, {}};
    REQUIRE(save_campaign_win(dir, "S01_03_01", {}));
    REQUIRE(save_campaign_win(dir, "S01_01_01", {ship, archer}));
    REQUIRE(save_campaign_win(dir, "S01_01_01", {ship, archer}));
    CHECK(campaign_won(dir) == std::vector<std::string>{"S01_01_01", "S01_03_01"});
    CHECK(campaign_cargo(dir, "S01_02_01") == std::vector<CarriedUnit>{ship, archer});
    CHECK(campaign_cargo(dir, "S01_01_01").empty());
    CHECK(campaign_cargo(dir, "").empty());
    CHECK(load_profile_value(dir, "player_name") == "Someone");
    std::filesystem::remove_all(dir.parent_path());

    const auto line = write_carried({ship, archer});
    for (const std::string bad : {"", "2 0", "1", "1 99999999", "1 1 1501", "1 1 -1 0 0 0 0 0 0",
                                  "1 1 1 1 1 0 0 0 0", "1 1 1 1 0 0 0 0 99999999"})
        CHECK(read_carried(bad).empty());
    for (std::size_t cut = 0; cut + 2 < line.size(); ++cut)
        (void)read_carried(std::string_view(line).substr(0, cut));
}
