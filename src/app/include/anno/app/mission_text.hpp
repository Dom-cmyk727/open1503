// The texts of a scenario's quest log and story, read from the HTML files beside it in the
// installed game.
#pragma once
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace anno::app {

struct MissionTextEntry {
    enum class Mark : std::uint8_t { Text, Open, Done };
    std::string key; ///< the row's anchor in upper case, empty without one
    std::string text; ///< UTF-8, one line
    Mark mark = Mark::Text; ///< the picture before a goal: an empty box or a ticked one
    bool hidden = false;    ///< marked ***HIDE***: not shown until the script shows it
};

/// The table rows of a text file (Windows-1252); a file without a table is one entry.
[[nodiscard]] std::vector<MissionTextEntry> parse_mission_text(std::string_view html);

/// The file `name` in `dir` in any letter case; empty if there is none.
[[nodiscard]] std::filesystem::path find_mission_file(const std::filesystem::path& dir,
                                                      std::string_view name);

/// What SHOWTEXT(name) shows; empty if the file is missing.
[[nodiscard]] std::string load_story_text(const std::filesystem::path& scenario,
                                          std::string_view name);

/// The quest log of a scenario: of the text files beside it the one with most of the script's keys.
[[nodiscard]] std::vector<MissionTextEntry> load_quest_log(const std::filesystem::path& scenario,
                                                           std::span<const std::string> keys);

} // namespace anno::app
