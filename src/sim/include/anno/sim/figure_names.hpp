// Custom names a player assigned to ships/figures, saved with the world (figures extension tag 1,
// "figure_names"). Empty by default so unmodified worlds write 0 bytes and keep their state hash.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <anno/sim/archive.hpp>

namespace anno::sim {

/// Maximum entries accepted in figure_names (far above any fleet size in a full game).
inline constexpr std::uint32_t kFigureNamesMaxEntries = 4096u;
/// Maximum byte length of a custom city or ship name.
inline constexpr std::size_t kMaxCustomNameLen = 32u;

/// Strips control bytes, trims surrounding spaces, and clamps to kMaxCustomNameLen bytes.
[[nodiscard]] inline std::string sanitize_custom_name(std::string_view raw) {
    std::string out;
    out.reserve(std::min(raw.size(), kMaxCustomNameLen));
    for (char c : raw) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x20u || u == 0x7Fu) {
            continue;
        }
        if (out.size() >= kMaxCustomNameLen) {
            break;
        }
        out.push_back(c);
    }
    while (!out.empty() && out.front() == ' ') {
        out.erase(out.begin());
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

struct FigureName {
    std::uint64_t figure = 0;
    std::string name;
    friend bool operator==(const FigureName&, const FigureName&) = default;
};

struct FigureNameTable {
    std::vector<FigureName> figures; ///< strictly ascending by figure id

    friend bool operator==(const FigureNameTable& a, const FigureNameTable& b) {
        if (a.figures.size() != b.figures.size()) {
            return false;
        }
        for (std::size_t i = 0; i < a.figures.size(); ++i) {
            if (!(a.figures[i] == b.figures[i])) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] const FigureName* find(std::uint64_t figure) const {
        for (const auto& f : figures) {
            if (f.figure == figure) {
                return &f;
            }
        }
        return nullptr;
    }

    [[nodiscard]] std::string_view name_of(std::uint64_t figure) const {
        if (const auto* f = find(figure); f != nullptr) {
            return f->name;
        }
        return {};
    }

    /// Sets (non-empty) or clears (empty) a figure's custom name, preserving ascending id order.
    void set(std::uint64_t figure, std::string name) {
        auto it = figures.begin();
        while (it != figures.end() && it->figure < figure) {
            ++it;
        }
        const bool found = it != figures.end() && it->figure == figure;
        if (name.empty()) {
            if (found) {
                figures.erase(it);
            }
            return;
        }
        if (found) {
            it->name = std::move(name);
        } else {
            figures.insert(it, FigureName{figure, std::move(name)});
        }
    }
};

template <class A, class T> void figure_name_fields(A& a, T& entry) {
    a.u64(entry.figure);
    a.str(entry.name);
}

[[nodiscard]] inline std::string validate_figure_name_table(const FigureNameTable& t) {
    if (t.figures.size() > kFigureNamesMaxEntries) {
        return "figure_names has too many entries";
    }
    for (std::size_t i = 0; i < t.figures.size(); ++i) {
        const auto& f = t.figures[i];
        if (f.figure == 0u) {
            return "figure_names entry has invalid figure id 0";
        }
        if (f.name.empty() || f.name.size() > kMaxCustomNameLen) {
            return "figure_names entry name length out of range";
        }
        if (i != 0 && f.figure <= t.figures[i - 1].figure) {
            return "figure_names entries must be strictly ascending";
        }
    }
    return {};
}

} // namespace anno::sim
