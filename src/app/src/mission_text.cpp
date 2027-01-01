#include <anno/app/mission_text.hpp>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iterator>

namespace anno::app {
namespace fs = std::filesystem;
namespace {
constexpr std::uintmax_t kMaxFile = 1u << 20;

std::string upper(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'a' && c <= 'z')
            c = static_cast<char>(c - 'a' + 'A');
    return out;
}

void put_utf8(std::string& out, unsigned cp) {
    // The interface's font has no typographic signs.
    switch (cp) {
    case 0x91: case 0x92: case 0x2018: case 0x2019: out += '\''; return;
    case 0x93: case 0x94: case 0x84: case 0x201c: case 0x201d: case 0x201e: out += '"'; return;
    case 0x96: case 0x97: case 0x2013: case 0x2014: out += '-'; return;
    case 0x85: case 0x2026: out += "..."; return;
    case 0xa0: out += ' '; return;
    default: break;
    }
    if (cp < 0x80u)
        out += static_cast<char>(cp);
    else if (cp >= 0xa0u && cp < 0x800u) {
        out += static_cast<char>(0xc0u | (cp >> 6));
        out += static_cast<char>(0x80u | (cp & 0x3fu));
    }
}

/// The text between the tags, in one line.
std::string plain(std::string_view html) {
    std::string raw;
    for (std::size_t i = 0; i < html.size();) {
        if (html[i] == '<') {
            const auto end = html.find('>', i);
            const auto tag = upper(html.substr(i, end == html.npos ? html.npos : end - i));
            if (tag.starts_with("<BR") || tag.starts_with("<P") || tag.starts_with("</P"))
                raw += ' ';
            i = end == html.npos ? html.size() : end + 1;
        } else if (html[i] == '&') {
            const auto end = html.find(';', i);
            const auto name = end == html.npos || end - i > 8 ? std::string_view{}
                                                             : html.substr(i + 1, end - i - 1);
            unsigned cp = 0;
            if (name.starts_with('#'))
                cp = static_cast<unsigned>(std::strtoul(std::string(name.substr(1)).c_str(), nullptr, 10));
            else {
                static constexpr std::pair<std::string_view, unsigned> kNames[]{
                    {"nbsp", 0xa0}, {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'},
                    {"auml", 0xe4}, {"ouml", 0xf6}, {"uuml", 0xfc}, {"Auml", 0xc4},
                    {"Ouml", 0xd6}, {"Uuml", 0xdc}, {"szlig", 0xdf}};
                for (const auto& [n, c] : kNames)
                    if (n == name)
                        cp = c;
            }
            if (cp == 0) {
                raw += '&';
                ++i;
            } else {
                put_utf8(raw, cp);
                i = end + 1;
            }
        } else {
            put_utf8(raw, static_cast<unsigned char>(html[i++]));
        }
    }
    std::string out;
    for (const char c : raw) {
        const bool space = static_cast<unsigned char>(c) <= ' ';
        if (!space)
            out += c;
        else if (!out.empty() && out.back() != ' ')
            out += ' ';
    }
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out;
}

/// The number after `name=` or the text in quotes after it, within one tag.
std::string attribute(std::string_view tag, std::string_view name) {
    const auto at = upper(tag).find(std::string(name) + "=");
    if (at == std::string::npos)
        return {};
    auto from = at + name.size() + 1;
    const bool quoted = from < tag.size() && tag[from] == '"';
    from += quoted ? 1 : 0;
    const auto to = tag.find_first_of(quoted ? "\"" : " \t\r\n>", from);
    return std::string(tag.substr(from, to == tag.npos ? tag.npos : to - from));
}

std::string_view tag_at(std::string_view html, const std::string& folded, std::string_view open) {
    const auto at = folded.find(open);
    if (at == std::string::npos)
        return {};
    const auto end = html.find('>', at);
    return html.substr(at, end == html.npos ? html.npos : end - at + 1);
}

std::string read_file(const fs::path& file) {
    std::error_code ec;
    if (file.empty() || fs::file_size(file, ec) > kMaxFile || ec)
        return {};
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
} // namespace

std::vector<MissionTextEntry> parse_mission_text(std::string_view html) {
    std::vector<MissionTextEntry> out;
    const auto folded = upper(html);
    for (auto at = folded.find("<TR"); at != std::string::npos;) {
        const auto next = folded.find("<TR", at + 3);
        const auto row = html.substr(at, next == std::string::npos ? html.npos : next - at);
        const auto row_folded = folded.substr(at, row.size());
        at = next;
        MissionTextEntry e;
        e.key = upper(attribute(tag_at(row, row_folded, "<A NAME"), "NAME"));
        e.hidden = row_folded.find("***HIDE***") != std::string::npos;
        if (const auto img = tag_at(row, row_folded, "<IMG"); !img.empty()) {
            // The small box is 12 high and with its tick 18; the large pictures are told apart by
            // their file, of which the second is the finished one.
            const auto height = attribute(img, "HEIGHT");
            const bool done = height == "18" ||
                              (height != "12" && attribute(img, "SRC").find("002.") != std::string::npos);
            e.mark = done ? MissionTextEntry::Mark::Done : MissionTextEntry::Mark::Open;
        }
        const auto cell = row_folded.rfind("<TD");
        const auto end = row_folded.find("</TR", cell == std::string::npos ? 0 : cell);
        if (cell != std::string::npos)
            e.text = plain(row.substr(cell, end == std::string::npos ? row.npos : end - cell));
        if (!e.text.empty())
            out.push_back(std::move(e));
    }
    if (out.empty()) {
        const auto body = folded.find("</HEAD>");
        MissionTextEntry e;
        e.text = plain(html.substr(body == std::string::npos ? 0 : body));
        if (!e.text.empty())
            out.push_back(std::move(e));
    }
    return out;
}

fs::path find_mission_file(const fs::path& dir, std::string_view name) {
    const auto wanted = upper(name);
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const auto u8 = it->path().filename().u8string();
        if (upper({reinterpret_cast<const char*>(u8.data()), u8.size()}) == wanted)
            return it->path();
    }
    return {};
}

std::string load_story_text(const fs::path& scenario, std::string_view name) {
    std::string out;
    for (const auto& e : parse_mission_text(read_file(find_mission_file(scenario.parent_path(), name)))) {
        if (!out.empty())
            out += '\n';
        out += e.text;
    }
    return out;
}

std::vector<MissionTextEntry> load_quest_log(const fs::path& scenario,
                                             std::span<const std::string> keys) {
    std::vector<fs::path> files;
    std::error_code ec;
    if (!keys.empty())
        for (fs::directory_iterator it(scenario.parent_path(), ec), end; !ec && it != end;
             it.increment(ec))
            if (upper(it->path().extension().string()) == ".HTM")
                files.push_back(it->path());
    std::sort(files.begin(), files.end());
    std::vector<MissionTextEntry> best;
    std::ptrdiff_t most = 0;
    for (const auto& file : files) {
        auto entries = parse_mission_text(read_file(file));
        const auto known = std::count_if(entries.begin(), entries.end(), [&](const auto& e) {
            return !e.key.empty() && std::find(keys.begin(), keys.end(), e.key) != keys.end();
        });
        if (known > most) {
            most = known;
            best = std::move(entries);
        }
    }
    return best;
}
} // namespace anno::app
