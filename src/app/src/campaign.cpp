#include <anno/app/campaign.hpp>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <sstream>

#include <anno/app/user_profile.hpp>

namespace anno::app {
namespace {

std::string cargo_key(std::string_view mission) {
    return "campaign_cargo_" + std::string(mission);
}

template <class T> bool number(std::istream& in, T& out) {
    std::string word;
    if (!(in >> word))
        return false;
    const auto [end, error] = std::from_chars(word.data(), word.data() + word.size(), out);
    return error == std::errc{} && end == word.data() + word.size();
}

} // namespace

std::string campaign_mission(const std::filesystem::path& scenario) {
    auto name = scenario.stem().string(); // S01_MM_PP
    if (name.size() != 9)
        return {};
    for (std::size_t i = 0; i < name.size(); ++i) {
        const char c = name[i];
        const bool fits = i == 0 ? c == 'S' || c == 's'
                          : i == 3 || i == 6 ? c == '_'
                                             : c >= '0' && c <= '9';
        if (!fits)
            return {};
    }
    name[0] = 'S';
    return name;
}

std::vector<std::string> campaign_won(const std::filesystem::path& saves_dir) {
    std::istringstream in(load_profile_value(saves_dir, "campaign_won").value_or(""));
    std::vector<std::string> out;
    for (std::string name; in >> name;)
        if (std::find(out.begin(), out.end(), name) == out.end())
            out.push_back(name);
    return out;
}

bool save_campaign_win(const std::filesystem::path& saves_dir, std::string_view mission,
                       const std::vector<sim::CarriedUnit>& carried) {
    auto won = campaign_won(saves_dir);
    bool ok = true;
    if (std::find(won.begin(), won.end(), mission) == won.end()) {
        won.emplace_back(mission);
        std::sort(won.begin(), won.end());
        std::string line;
        for (const auto& name : won)
            line += (line.empty() ? "" : " ") + name;
        ok = save_profile_value(saves_dir, "campaign_won", line);
    }
    if (carried.empty() || mission.size() != 9)
        return ok;
    // S01_01_01 sends to S01_02_01.
    int number = (mission[4] - '0') * 10 + (mission[5] - '0') + 1;
    if (number > 99)
        return ok;
    std::string next(mission);
    next[4] = static_cast<char>('0' + number / 10);
    next[5] = static_cast<char>('0' + number % 10);
    return save_profile_value(saves_dir, cargo_key(next), write_carried(carried)) && ok;
}

std::vector<sim::CarriedUnit> campaign_cargo(const std::filesystem::path& saves_dir,
                                             std::string_view mission) {
    if (mission.empty())
        return {};
    return read_carried(load_profile_value(saves_dir, cargo_key(mission)).value_or(""));
}

std::string write_carried(const std::vector<sim::CarriedUnit>& carried) {
    std::ostringstream out;
    out << "1 " << carried.size(); // the form of this text
    for (const auto& c : carried) {
        out << ' ' << c.kind << ' ' << c.health << ' ' << c.parent << ' ' << c.crew_slot << ' '
            << c.goods << ' ' << c.amount_88 << ' ' << c.holds.size();
        for (const auto& hold : c.holds)
            out << ' ' << hold.goods << ' ' << hold.amount_88;
    }
    return out.str();
}

std::vector<sim::CarriedUnit> read_carried(std::string_view text) {
    constexpr std::size_t kMost = 1024;
    std::istringstream in{std::string(text)};
    std::uint32_t form = 0;
    std::size_t count = 0;
    if (!number(in, form) || form != 1 || !number(in, count) || count > kMost)
        return {};
    std::vector<sim::CarriedUnit> out(count);
    for (std::size_t i = 0; i < count; ++i) {
        auto& c = out[i];
        std::size_t holds = 0;
        if (!number(in, c.kind) || !number(in, c.health) || !number(in, c.parent) ||
            !number(in, c.crew_slot) || !number(in, c.goods) || !number(in, c.amount_88) ||
            !number(in, holds) || holds > kMost || c.parent > i)
            return {};
        c.holds.resize(holds);
        for (auto& hold : c.holds)
            if (!number(in, hold.goods) || !number(in, hold.amount_88))
                return {};
    }
    return out;
}

} // namespace anno::app
