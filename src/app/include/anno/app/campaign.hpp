// The campaign's progress, kept in the profile: which missions are won, and the ships that sail on
// from one mission to the next.
#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <anno/sim/mission_state.hpp>

namespace anno::app {

/// "S01_03_01" for a campaign mission's file, empty for any other scenario.
[[nodiscard]] std::string campaign_mission(const std::filesystem::path& scenario);

/// The names of the missions won so far.
[[nodiscard]] std::vector<std::string> campaign_won(const std::filesystem::path& saves_dir);

/// Notes a won mission and what it sends to the next one (nothing keeps what an earlier win sent).
bool save_campaign_win(const std::filesystem::path& saves_dir, std::string_view mission,
                       const std::vector<sim::CarriedUnit>& carried);

/// What the mission before sent to this one.
[[nodiscard]] std::vector<sim::CarriedUnit> campaign_cargo(const std::filesystem::path& saves_dir,
                                                           std::string_view mission);

/// The carried units as one line of text, and back; empty if any of it cannot be read.
[[nodiscard]] std::string write_carried(const std::vector<sim::CarriedUnit>& carried);
[[nodiscard]] std::vector<sim::CarriedUnit> read_carried(std::string_view text);

} // namespace anno::app
