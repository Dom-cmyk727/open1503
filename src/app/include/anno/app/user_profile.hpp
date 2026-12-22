// Persistent local user profile (player name) stored beside OPEN1503 saves.
#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace anno::app {

/// Where games are saved when nothing else is asked for. Windows: "saves" in the working folder.
/// Other systems follow the XDG base directories: $XDG_DATA_HOME/open1503/saves, else
/// ~/.local/share/open1503/saves; "saves" only when neither variable is usable. The profile
/// (user_profile_path) sits beside it.
[[nodiscard]] inline std::filesystem::path default_saves_dir() {
#ifdef _WIN32
    return "saves";
#else
    // The specification ignores a relative XDG_DATA_HOME.
    if (const char* x = std::getenv("XDG_DATA_HOME"); x != nullptr && x[0] == '/') {
        return std::filesystem::path(x) / "open1503" / "saves";
    }
    if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
        return std::filesystem::path(home) / ".local" / "share" / "open1503" / "saves";
    }
    return "saves";
#endif
}

/// Returns true when `dir` exists (creating it if needed) and accepts creating a file.
[[nodiscard]] inline bool ensure_writable_saves_dir(const std::filesystem::path& dir) {
    if (dir.empty()) {
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec || !std::filesystem::is_directory(dir, ec)) {
        return false;
    }
    const auto probe = dir / ".open1503_write_probe";
    {
        std::ofstream ofs(probe, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            return false;
        }
    }
    std::filesystem::remove(probe, ec);
    return true;
}

/// Fallback writable saves location when the default relative "saves" folder cannot be written
/// (for instance on Windows when launched from a read-only working directory).
[[nodiscard]] inline std::filesystem::path fallback_saves_dir() {
#ifdef _WIN32
    if (const char* la = std::getenv("LOCALAPPDATA"); la != nullptr && la[0] != '\0') {
        return std::filesystem::path(la) / "open1503" / "saves";
    }
    if (const char* up = std::getenv("USERPROFILE"); up != nullptr && up[0] != '\0') {
        return std::filesystem::path(up) / "Documents" / "OPEN1503" / "saves";
    }
#endif
    std::error_code ec;
    const auto tmp = std::filesystem::temp_directory_path(ec);
    if (!ec && !tmp.empty()) {
        return tmp / "open1503_saves";
    }
    return "saves";
}

/// default_saves_dir(), created and write-checked; falls back to fallback_saves_dir() if the
/// default folder is not writable (e.g. launching from a read-only directory on Windows).
[[nodiscard]] inline std::filesystem::path prepared_saves_dir() {
    std::filesystem::path dir = default_saves_dir();
    if (ensure_writable_saves_dir(dir)) {
        return dir;
    }
    std::filesystem::path fb = fallback_saves_dir();
    if (fb != dir && ensure_writable_saves_dir(fb)) {
        std::fprintf(stderr, "open1503: saves folder %s is not writable; using %s\n",
                     dir.string().c_str(), fb.string().c_str());
        return fb;
    }
    std::fprintf(stderr, "open1503: cannot create writable saves folder %s\n",
                 dir.string().c_str());
    return dir;
}

[[nodiscard]] inline std::string sanitize_profile_name(std::string_view raw) {
    std::string out;
    out.reserve(std::min<std::size_t>(raw.size(), 24u));
    for (const char ch : raw) {
        const unsigned char u = static_cast<unsigned char>(ch);
        if (u >= 0x20u && u <= 0x7Eu) {
            out.push_back(ch);
            if (out.size() >= 24u) {
                break;
            }
        }
    }
    while (!out.empty() && out.front() == ' ') {
        out.erase(out.begin());
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

[[nodiscard]] inline std::filesystem::path user_profile_path(const std::filesystem::path& saves_dir) {
    std::filesystem::path base = saves_dir.has_parent_path() ? saves_dir.parent_path() : saves_dir;
    if (base.empty()) {
        base = ".";
    }
    return base / "open1503_profile.cfg";
}

/// The value of `key=` in the profile, if present.
[[nodiscard]] inline std::optional<std::string>
load_profile_value(const std::filesystem::path& saves_dir, std::string_view key) {
    std::ifstream in(user_profile_path(saves_dir));
    std::string line;
    while (in && std::getline(in, line)) {
        if (line.size() > key.size() && line.compare(0, key.size(), key) == 0 &&
            line[key.size()] == '=') {
            return line.substr(key.size() + 1);
        }
    }
    return std::nullopt;
}

/// Sets `key=value` in the profile, keeping its other lines.
inline bool save_profile_value(const std::filesystem::path& saves_dir, std::string_view key,
                               std::string_view value) {
    const auto p = user_profile_path(saves_dir);
    std::vector<std::string> lines;
    {
        std::ifstream in(p);
        std::string line;
        while (in && std::getline(in, line)) {
            const bool same = line.size() > key.size() && line.compare(0, key.size(), key) == 0 &&
                              line[key.size()] == '=';
            if (!same && !line.empty()) {
                lines.push_back(std::move(line));
            }
        }
    }
    lines.push_back(std::string(key) + "=" + std::string(value));
    std::error_code ec;
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path(), ec);
    }
    std::ofstream out(p, std::ios::trunc);
    for (const auto& l : lines) {
        out << l << '\n';
    }
    return out.good();
}

[[nodiscard]] inline std::optional<std::string>
load_saved_player_name(const std::filesystem::path& saves_dir) {
    const auto v = load_profile_value(saves_dir, "player_name");
    if (!v) {
        return std::nullopt;
    }
    std::string clean = sanitize_profile_name(*v);
    return clean.empty() ? std::nullopt : std::optional<std::string>(std::move(clean));
}

inline bool save_player_name(const std::filesystem::path& saves_dir, std::string_view name) {
    const std::string clean = sanitize_profile_name(name);
    return !clean.empty() && save_profile_value(saves_dir, "player_name", clean);
}

/// Parses a normalized panel position `"<nx>,<ny>"` where both coordinates are finite and in [0, 1].
[[nodiscard]] inline std::optional<std::pair<float, float>>
parse_normalized_panel_pos(std::string_view raw) {
    const std::size_t comma = raw.find(',');
    if (comma == std::string_view::npos || comma == 0 || comma + 1 >= raw.size() ||
        raw.find(',', comma + 1) != std::string_view::npos) {
        return std::nullopt;
    }
    auto parse_unit = [](std::string_view tok) -> std::optional<float> {
        while (!tok.empty() && std::isspace(static_cast<unsigned char>(tok.front()))) {
            tok.remove_prefix(1);
        }
        while (!tok.empty() && std::isspace(static_cast<unsigned char>(tok.back()))) {
            tok.remove_suffix(1);
        }
        if (tok.empty() || tok.size() > 24) {
            return std::nullopt;
        }
        int dots = 0;
        for (const char ch : tok) {
            if (ch == '.') {
                if (++dots > 1) return std::nullopt;
            } else if (!std::isdigit(static_cast<unsigned char>(ch))) {
                return std::nullopt;
            }
        }
        const std::string s(tok);
        char* end = nullptr;
        const float v = std::strtof(s.c_str(), &end);
        if (end != s.c_str() + s.size() || !std::isfinite(v) || v < 0.0f || v > 1.0f) {
            return std::nullopt;
        }
        return v;
    };
    const auto nx = parse_unit(raw.substr(0, comma));
    const auto ny = parse_unit(raw.substr(comma + 1));
    if (!nx || !ny) {
        return std::nullopt;
    }
    return std::pair<float, float>{*nx, *ny};
}

/// Formats a normalized panel position in [0, 1] with a locale-independent decimal point.
[[nodiscard]] inline std::string format_normalized_panel_pos(float nx, float ny) {
    const auto fmt_unit = [](float v) {
        const float c = std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.5f;
        const int ten_k = static_cast<int>(std::lround(c * 10000.0f));
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%d.%04d", ten_k / 10000, ten_k % 10000);
        return std::string(buf);
    };
    return fmt_unit(nx) + "," + fmt_unit(ny);
}

} // namespace anno::app
