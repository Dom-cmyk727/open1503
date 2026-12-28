#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <stdexcept>

#include <anno/formats/game_source.hpp>
#include <anno/test/game_dir.hpp>

namespace anno::test {

std::optional<std::filesystem::path> game_dir() {
    const char* dir = std::getenv("OPEN1503_GAME_DIR");
    if (dir == nullptr || *dir == '\0') {
        dir = std::getenv("ANNO1503_GAME_DIR");
    }
    if (dir == nullptr || *dir == '\0') {
        return std::nullopt;
    }
    const std::filesystem::path path(dir);
    if (const std::string problem = game_dir_problem(path); !problem.empty()) {
        throw std::runtime_error("ANNO1503_GAME_DIR=" + path.string() + ": " + problem +
                                 ". Point it at the installed game (the folder with "
                                 "Anlagen.addon or Anlagen.dat), or unset it to skip the game-file tests.");
    }
    return path;
}

std::string game_dir_problem(const std::filesystem::path& dir) {
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) {
        return "the folder does not exist";
    }
    if (!std::filesystem::is_directory(dir, ec)) {
        return "not a folder";
    }
    if (std::filesystem::is_regular_file(dir / "Anlagen.addon", ec) ||
        std::filesystem::is_regular_file(dir / "Anlagen.dat", ec)) {
        return {};
    }
    // Installers sometimes add a folder level; name it.
    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
        if (e.is_directory(ec) &&
            (std::filesystem::is_regular_file(e.path() / "Anlagen.addon", ec) ||
             std::filesystem::is_regular_file(e.path() / "Anlagen.dat", ec))) {
            return "no Anlagen.dat here, but in " + e.path().string();
        }
    }
    return "no Anlagen.dat: not the game folder";
}

namespace {
bool iequal(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; };
               return lower(x) == lower(y);
           });
}

std::filesystem::path resolve_he_dir(const std::filesystem::path& dir) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (fs::is_directory(dir, ec)) {
        return dir;
    }
    std::vector<fs::path> parts;
    for (const auto& p : dir) {
        parts.push_back(p);
    }
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (iequal(parts[i].string(), "Scenes") || iequal(parts[i].string(), "ToolGfx")) {
            fs::path base, rel;
            for (std::size_t j = 0; j < i; ++j) base /= parts[j];
            for (std::size_t j = i; j < parts.size(); ++j) rel /= parts[j];
            const fs::path he_try = anno::formats::history_language_dir(base) / rel;
            if (fs::is_directory(he_try, ec)) {
                return he_try;
            }
        }
    }
    return dir;
}
} // namespace

std::vector<std::filesystem::path> files_with_ext(const std::filesystem::path& dir,
                                                  std::string_view ext) {
    const std::filesystem::path target = resolve_he_dir(dir);
    std::vector<std::filesystem::path> out;
    for (const auto& e : std::filesystem::recursive_directory_iterator(target)) {
        if (!e.is_regular_file()) {
            continue;
        }
        const std::string x = e.path().extension().string();
        if (x.size() > 1 && iequal(std::string_view(x).substr(1), ext)) {
            out.push_back(e.path());
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::filesystem::path scenes_dir(const std::filesystem::path& game_dir) {
    std::error_code ec;
    const std::filesystem::path he = anno::formats::history_language_dir(game_dir) / "Scenes";
    if (std::filesystem::is_directory(he, ec)) {
        return he;
    }
    return game_dir / "Scenes";
}

bool is_history_edition(const std::filesystem::path& game_dir) {
    std::error_code ec;
    return std::filesystem::is_regular_file(game_dir / "Anlagen.addon", ec) ||
           std::filesystem::is_directory(anno::formats::history_language_dir(game_dir) / "Scenes",
                                         ec);
}

std::vector<std::uint8_t> read_file(const std::filesystem::path& path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path resolved = path;
    // History Edition ships base Anlagen.dat alongside the 921-entry add-on Anlagen.addon
    // (which corresponds to GOG 2.0.0.5's Anlagen.dat).
    if (iequal(resolved.filename().string(), "Anlagen.dat")) {
        const fs::path addon = resolved.parent_path() / "Anlagen.addon";
        if (fs::is_regular_file(addon, ec)) {
            resolved = addon;
        }
    }
    if (!fs::is_regular_file(resolved, ec)) {
        // History Edition places localized Scenes/, ToolGfx/, and Texte.dat under Languages/<lang>/.
        std::vector<fs::path> parts;
        for (const auto& p : resolved) {
            parts.push_back(p);
        }
        for (std::size_t i = 0; i < parts.size(); ++i) {
            const std::string seg = parts[i].string();
            if (iequal(seg, "Scenes") || iequal(seg, "ToolGfx") || iequal(seg, "Texte.dat")) {
                fs::path base;
                for (std::size_t j = 0; j < i; ++j) {
                    base /= parts[j];
                }
                fs::path rel;
                for (std::size_t j = i; j < parts.size(); ++j) {
                    rel /= parts[j];
                }
                const fs::path he_try = anno::formats::history_language_dir(base) / rel;
                if (fs::is_regular_file(he_try, ec)) {
                    resolved = he_try;
                    break;
                }
                if (iequal(resolved.filename().string(), "statusbar.tex")) {
                    const fs::path sb = he_try.parent_path() / "statusbaraddon.tex";
                    if (fs::is_regular_file(sb, ec)) {
                        resolved = sb;
                        break;
                    }
                    const fs::path sb2 = resolved.parent_path() / "statusbaraddon.tex";
                    if (fs::is_regular_file(sb2, ec)) {
                        resolved = sb2;
                        break;
                    }
                }
            }
        }
    }
    std::ifstream in(resolved, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

} // namespace anno::test
