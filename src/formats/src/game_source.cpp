#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <system_error>

#include <anno/formats/game_source.hpp>

#include "game_source_path.hpp"

namespace anno::formats {

namespace fs = std::filesystem;

fs::path detail::match_component(const fs::path& directory, const fs::path& name) {
    // Compare ASCII in the native character type so unrelated Unicode filenames do
    // not need to be representable in the process code page on Windows.
    auto fold = [](fs::path::string_type value) {
        for (auto& ch : value) {
            if (ch >= 'A' && ch <= 'Z') {
                ch = static_cast<fs::path::value_type>(ch + ('a' - 'A'));
            }
        }
        return value;
    };
    const auto wanted = fold(name.native());
    fs::path best;
    std::error_code ec;
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        const auto candidate = it->path().filename();
        if (candidate == name) {
            return it->path();
        }
        if (fold(candidate.native()) == wanted && (best.empty() || candidate < best.filename())) {
            best = it->path();
        }
    }
    return best;
}

namespace {

std::string path_utf8(const fs::path& p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::string ascii_lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string normalize_slashes(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c == '\\') {
            c = '/';
        }
    }
    return out;
}

bool exists_non_empty_file(const fs::path& p) {
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) {
        return false;
    }
    const auto sz = fs::file_size(p, ec);
    return !ec && sz > 16; // empty ANNO containers are 16 bytes
}

bool is_regular(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

bool is_dir(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p, ec);
}

std::string read_small_text(const fs::path& p) {
    std::error_code ec;
    std::string text;
    if (!fs::is_regular_file(p, ec)) {
        return text;
    }
    if (std::ifstream f(p, std::ios::binary); f) {
        char buf[4096];
        while (f.read(buf, sizeof buf) || f.gcount() > 0) {
            text.append(buf, static_cast<std::size_t>(f.gcount()));
            if (text.size() > 1024u * 1024u) {
                break;
            }
        }
    }
    return text;
}

// Resolves a '/'-separated relative path beneath `base` case-insensitively on case-sensitive
// filesystems (Linux), taking the fast exact-path route first with zero directory scans when the
// exact case matches or on case-insensitive filesystems.
fs::path resolve_ci(const fs::path& base, std::string_view rel) {
    fs::path cur = base;
    std::size_t pos = 0;
    while (pos < rel.size()) {
        const std::size_t slash = rel.find('/', pos);
        const std::string_view seg =
            (slash == std::string_view::npos) ? rel.substr(pos) : rel.substr(pos, slash - pos);
        pos = (slash == std::string_view::npos) ? rel.size() : slash + 1;
        if (seg.empty() || seg == "." || seg == "..") {
            continue;
        }
        const fs::path direct = cur / fs::path(seg);
        std::error_code ec;
        if (fs::exists(direct, ec)) {
            cur = direct;
            continue;
        }
        const auto matched = detail::match_component(cur, direct.filename());
        if (!matched.empty()) {
            cur = matched;
        } else {
            cur = direct;
            if (pos < rel.size()) {
                cur /= fs::path(rel.substr(pos));
            }
            break;
        }
    }
    return cur;
}

} // namespace

fs::path history_language_dir(const fs::path& game_dir) {
    const fs::path languages = resolve_ci(game_dir, "Languages");
    for (const char* lang : {"Eng", "Ger"}) {
        const auto path = resolve_ci(languages, lang);
        if (is_dir(path)) {
            return path;
        }
    }
    return languages / "Eng";
}

std::vector<fs::path> steam_library_paths(std::string_view vdf_text) {
    // libraryfolders.vdf is a KeyValues text file; every library is a block with a
    // `"path"  "<folder>"` line. Only those lines matter here.
    std::vector<fs::path> out;
    std::size_t pos = 0;
    while (pos < vdf_text.size()) {
        std::size_t end = vdf_text.find('\n', pos);
        if (end == std::string_view::npos) {
            end = vdf_text.size();
        }
        const std::string_view line = vdf_text.substr(pos, end - pos);
        pos = end + 1;
        // Quoted tokens of the line, unescaped.
        std::vector<std::string> tokens;
        for (std::size_t i = 0; i < line.size(); ++i) {
            if (line[i] != '"') {
                continue;
            }
            std::string token;
            for (++i; i < line.size() && line[i] != '"'; ++i) {
                if (line[i] == '\\' && i + 1 < line.size()) {
                    ++i;
                }
                token.push_back(line[i]);
            }
            tokens.push_back(std::move(token));
        }
        if (tokens.size() == 2 && ascii_lower(tokens[0]) == "path" && !tokens[1].empty()) {
            out.emplace_back(tokens[1]);
        }
    }
    return out;
}

std::vector<fs::path> unix_game_dir_candidates(const fs::path& home) {
    std::vector<fs::path> out;
    if (home.empty()) {
        return out;
    }
    // Every folder below `base` whose name starts with "anno 1503", sorted by name, so the
    // History Edition ("Anno 1503 - History Edition") and the GOG names ("Anno 1503 AD",
    // "ANNO 1503 A.D.") are all found.
    auto add_matches = [&out](const fs::path& base) {
        std::error_code ec;
        if (!is_dir(base)) {
            return;
        }
        std::vector<fs::path> found;
        for (const auto& e : fs::directory_iterator(base, ec)) {
            if (e.is_directory(ec) && ascii_lower(e.path().filename().string()).starts_with("anno 1503")) {
                found.push_back(e.path());
            }
        }
        std::sort(found.begin(), found.end());
        for (auto& f : found) {
            if (std::find(out.begin(), out.end(), f) == out.end()) {
                out.push_back(std::move(f));
            }
        }
    };
    // Inside one Wine prefix: GOG's default folder and Ubisoft Connect's games folder.
    auto add_prefix = [&add_matches](const fs::path& prefix) {
        const fs::path c = prefix / "drive_c";
        add_matches(c / "GOG Games");
        add_matches(c / "Program Files (x86)" / "GOG Galaxy" / "Games");
        add_matches(c / "Program Files (x86)" / "Ubisoft" / "Ubisoft Game Launcher" / "games");
        add_matches(c / "Program Files" / "Ubisoft" / "Ubisoft Game Launcher" / "games");
    };
    auto read_text = [](const fs::path& p) {
        std::error_code ec;
        std::string text;
        if (!fs::is_regular_file(p, ec)) {
            return text;
        }
        if (std::ifstream f(p, std::ios::binary); f) {
            char buf[4096];
            while (f.read(buf, sizeof buf) || f.gcount() > 0) {
                text.append(buf, static_cast<std::size_t>(f.gcount()));
            }
        }
        return text;
    };

    // 1. Steam (native or Flatpak): every library from libraryfolders.vdf, then the default one.
    std::vector<fs::path> steam_roots = {home / ".local" / "share" / "Steam", home / ".steam" / "steam",
                                         home / ".var" / "app" / "com.valvesoftware.Steam" /
                                             ".local" / "share" / "Steam"};
    std::vector<fs::path> libraries;
    for (const fs::path& root : steam_roots) {
        for (fs::path lib : steam_library_paths(read_text(root / "steamapps" / "libraryfolders.vdf"))) {
            if (std::find(libraries.begin(), libraries.end(), lib) == libraries.end()) {
                libraries.push_back(std::move(lib));
            }
        }
        if (std::find(libraries.begin(), libraries.end(), root) == libraries.end()) {
            libraries.push_back(root);
        }
    }
    for (const fs::path& lib : libraries) {
        add_matches(lib / "steamapps" / "common");
    }
    // 2. Heroic's and GOG's own game folders.
    add_matches(home / "Games" / "Heroic");
    add_matches(home / "GOG Games");
    add_matches(home / "Games");
    // 3. Wine prefixes: the default ~/.wine and Heroic's prefixes.
    add_prefix(home / ".wine");
    for (const fs::path& prefixes : {home / "Games" / "Heroic" / "Prefixes" / "default",
                                     home / "Games" / "Heroic" / "Prefixes"}) {
        std::error_code ec;
        if (!is_dir(prefixes)) {
            continue;
        }
        std::vector<fs::path> dirs;
        for (const auto& e : fs::directory_iterator(prefixes, ec)) {
            if (e.is_directory(ec)) {
                dirs.push_back(e.path());
            }
        }
        std::sort(dirs.begin(), dirs.end());
        for (const fs::path& d : dirs) {
            add_prefix(d);
        }
    }
    return out;
}

std::optional<fs::path> first_game_dir(const std::vector<fs::path>& candidates) {
    std::optional<fs::path> gog;
    for (const fs::path& p : candidates) {
        const auto opened = GameSource::open(p);
        if (!opened) {
            continue;
        }
        if (opened.value().is_history_edition()) {
            return p;
        }
        if (!gog) {
            gog = p;
        }
    }
    return gog;
}

Result<GameSource, std::string> GameSource::open(const fs::path& dir, std::string language) {
    if (!is_dir(dir)) {
        return std::string("game directory does not exist: ") + path_utf8(dir);
    }
    if (language.empty()) {
        if (const char* env_lang = std::getenv("OPEN1503_LANG");
            env_lang != nullptr && *env_lang != '\0') {
            std::string low(env_lang);
            std::transform(low.begin(), low.end(), low.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (low == "de" || low == "ger" || low == "deu" || low == "german" ||
                low == "deutsch") {
                language = "Ger";
            } else if (low == "en" || low == "eng" || low == "english") {
                language = "Eng";
            } else {
                language = env_lang;
            }
        }
    }
    const auto languages = resolve_ci(dir, "Languages");
    if (is_regular(resolve_ci(dir, "Anlagen.addon")) && is_dir(languages)) {
        GameSource gs;
        gs.root = dir;
        gs.edition = GameEdition::HistoryEdition;
        if (!language.empty() && is_dir(resolve_ci(languages, language))) {
            gs.language = std::move(language);
        } else {
            gs.language = path_utf8(history_language_dir(dir).filename());
        }
        gs.he_fenster_localized =
            exists_non_empty_file(resolve_ci(dir, "Languages/" + gs.language + "/ToolGfx/fenster.tex"));
        return gs;
    }
    if (is_regular(resolve_ci(dir, "Anlagen.dat"))) {
        GameSource gs;
        gs.root = dir;
        gs.edition = GameEdition::GogClassicAddon;
        gs.language = language.empty() ? std::string("Eng") : std::move(language);
        return gs;
    }
    return std::string("unrecognised Anno 1503 directory (expected Anlagen.addon + Languages/ "
                       "for History Edition, or Anlagen.dat for GOG): ") +
           path_utf8(dir);
}

std::vector<fs::path> GameSource::detect_all_game_dirs() {
    std::vector<fs::path> candidates;
    auto push_if_dir = [&](const fs::path& p) {
        if (!p.empty() && is_dir(p)) {
            candidates.push_back(p);
        }
    };
    auto check_env = [&](const char* name) {
        if (const char* v = std::getenv(name); v != nullptr && *v != '\0') {
            push_if_dir(fs::path(v));
        }
    };
    check_env("OPEN1503_GAME_DIR");
    check_env("ANNO1503_GAME_DIR");

#ifdef _WIN32
    auto add_steam_root = [&](const fs::path& steam_root) {
        if (!is_dir(steam_root)) {
            return;
        }
        const fs::path common = steam_root / "steamapps" / "common";
        push_if_dir(common / "Anno 1503 - History Edition");
        for (const fs::path& lib :
             steam_library_paths(read_small_text(steam_root / "steamapps" / "libraryfolders.vdf"))) {
            const fs::path lc = lib / "steamapps" / "common";
            push_if_dir(lc / "Anno 1503 - History Edition");
            if (is_dir(lc)) {
                std::error_code ec;
                for (fs::directory_iterator it(lc, ec), end; !ec && it != end; it.increment(ec)) {
                    if (it->is_directory(ec) &&
                        ascii_lower(path_utf8(it->path().filename())).starts_with("anno 1503")) {
                        candidates.push_back(it->path());
                    }
                }
            }
        }
    };
    add_steam_root("C:/Program Files (x86)/Steam");
    add_steam_root("C:/Program Files/Steam");
    for (char drv = 'C'; drv <= 'Z'; ++drv) {
        const std::string root = std::string(1, drv) + ":/";
        std::error_code ec;
        if (!fs::is_directory(root, ec) || ec) {
            continue;
        }
        if (drv != 'C') {
            add_steam_root(fs::path(root + "Steam"));
            add_steam_root(fs::path(root + "Program Files (x86)/Steam"));
        }
        push_if_dir(fs::path(root + "SteamLibrary/steamapps/common/Anno 1503 - History Edition"));
        push_if_dir(fs::path(
            root + "Program Files (x86)/Ubisoft/Ubisoft Game Launcher/games/Anno 1503 - History Edition"));
        push_if_dir(fs::path(
            root + "Program Files/Ubisoft/Ubisoft Game Launcher/games/Anno 1503 - History Edition"));
        push_if_dir(fs::path(
            root + "Ubisoft/Ubisoft Game Launcher/games/Anno 1503 - History Edition"));
        push_if_dir(fs::path(root + "Games/Anno 1503 - History Edition"));
        push_if_dir(fs::path(root + "GOG Games/ANNO 1503"));
        push_if_dir(fs::path(root + "GOG Games/Anno 1503"));
        push_if_dir(fs::path(root + "GOG Games/Anno 1503 - History Edition"));
        push_if_dir(fs::path(root + "Program Files (x86)/GOG Galaxy/Games/ANNO 1503"));
        push_if_dir(fs::path(root + "Program Files (x86)/GOG Galaxy/Games/Anno 1503"));
        push_if_dir(fs::path(root + "anno1503/game/app"));
    }
    push_if_dir("game/app");
#else
    if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
        auto unix_cands = unix_game_dir_candidates(fs::path(home));
        candidates.insert(candidates.end(), unix_cands.begin(), unix_cands.end());
    }
    push_if_dir("game/app");
#endif

    std::vector<fs::path> he_dirs;
    std::vector<fs::path> gog_dirs;
    std::vector<std::string> seen;
    for (const fs::path& p : candidates) {
        const auto opened = open(p);
        if (!opened) {
            continue;
        }
        std::error_code ec;
        const fs::path canon = fs::weakly_canonical(p, ec);
        const std::string key = ascii_lower(path_utf8(ec ? p : canon));
        if (std::find(seen.begin(), seen.end(), key) != seen.end()) {
            continue;
        }
        seen.push_back(key);
        if (opened.value().is_history_edition()) {
            he_dirs.push_back(p);
        } else {
            gog_dirs.push_back(p);
        }
    }
    he_dirs.insert(he_dirs.end(), gog_dirs.begin(), gog_dirs.end());
    return he_dirs;
}

std::optional<fs::path> GameSource::detect_default_game_dir() {
    auto all = detect_all_game_dirs();
    if (!all.empty()) {
        return all.front();
    }
    return std::nullopt;
}

fs::path GameSource::anlagen_path() const {
    return resolve_ci(root, is_history_edition() ? "Anlagen.addon" : "Anlagen.dat");
}

fs::path GameSource::figuren_header_path() const { return resolve_ci(root, "FigurenHeader.dat"); }

fs::path GameSource::annowelt_path() const { return resolve_ci(root, "AnnoWelt.dll"); }

fs::path GameSource::texte_path() const {
    if (is_history_edition()) {
        const fs::path lang_file = resolve_ci(root, "Languages/" + language + "/Texte.dat");
        if (is_regular(lang_file)) {
            return lang_file;
        }
        const fs::path shared_lang = resolve_ci(root, "Languages/Texte.dat");
        if (is_regular(shared_lang)) {
            return shared_lang;
        }
    }
    return resolve_ci(root, "Texte.dat");
}

fs::path GameSource::data_path(std::string_view rel) const {
    return resolve_ci(root, "Data/" + normalize_slashes(rel));
}

fs::path GameSource::textures_path(std::string_view rel) const {
    return resolve_ci(root, "Textures/" + normalize_slashes(rel));
}

fs::path GameSource::toolgfx_path(std::string_view rel) const {
    const std::string norm = normalize_slashes(rel);
    const std::string low = ascii_lower(norm);

    if (is_history_edition()) {
        // In HE, ToolGfx/statusbar.tex and statusbar.inc are empty 16-byte containers;
        // the real bar lives in ToolGfx/statusbaraddon.tex/.inc.
        if (low == "statusbar.tex") {
            const fs::path addon = resolve_ci(root, "ToolGfx/statusbaraddon.tex");
            if (exists_non_empty_file(addon)) {
                return addon;
            }
        } else if (low == "statusbar.inc") {
            const fs::path addon = resolve_ci(root, "ToolGfx/statusbaraddon.inc");
            if (exists_non_empty_file(addon)) {
                return addon;
            }
        }
        // HE stores localized ToolGfx assets under Languages/<lang>/ToolGfx/ and fonts (.zei)
        // directly under Languages/<lang>/.
        const fs::path lang_toolgfx =
            resolve_ci(root, "Languages/" + language + "/ToolGfx/" + norm);
        if (exists_non_empty_file(lang_toolgfx)) {
            return lang_toolgfx;
        }
        const fs::path lang_root = resolve_ci(root, "Languages/" + language + "/" + norm);
        if (exists_non_empty_file(lang_root)) {
            return lang_root;
        }
    }
    return resolve_ci(root, "ToolGfx/" + norm);
}

fs::path GameSource::resolve_relative(std::string_view rel) const {
    const std::string norm = normalize_slashes(rel);
    const std::string low = ascii_lower(norm);
    if (low == "anlagen.dat") {
        return anlagen_path();
    }
    if (low == "texte.dat") {
        return texte_path();
    }
    if (low.starts_with("toolgfx/")) {
        return toolgfx_path(norm.substr(8));
    }
    if (low.starts_with("data/")) {
        return data_path(norm.substr(5));
    }
    if (low.starts_with("textures/")) {
        return textures_path(norm.substr(9));
    }
    return resolve_ci(root, norm);
}

fs::path GameSource::islands_root() const { return resolve_ci(root, "Scenes/Islands"); }

std::vector<fs::path> GameSource::scenes_roots() const {
    std::vector<fs::path> out;
    if (is_history_edition()) {
        const fs::path lang_scenes = resolve_ci(root, "Languages/" + language + "/Scenes");
        if (is_dir(lang_scenes)) {
            out.push_back(lang_scenes);
        }
    }
    const fs::path root_scenes = resolve_ci(root, "Scenes");
    if (is_dir(root_scenes)) {
        out.push_back(root_scenes);
    }
    return out;
}

std::optional<fs::path> GameSource::resolve_scene(std::string_view rel) const {
    const std::string norm = normalize_slashes(rel);
    for (const fs::path& base : scenes_roots()) {
        const fs::path candidate = resolve_ci(base, norm);
        if (is_regular(candidate)) {
            return candidate;
        }
    }
    return std::nullopt;
}

std::vector<ScenarioEntry> GameSource::list_scenarios() const {
    std::vector<ScenarioEntry> out;
    std::vector<std::string> seen;
    for (const fs::path& base : scenes_roots()) {
        std::error_code ec;
        for (fs::recursive_directory_iterator it(base, fs::directory_options::skip_permission_denied,
                                                 ec);
             !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            std::error_code fe;
            if (!it->is_regular_file(fe)) {
                continue;
            }
            const fs::path p = it->path();
            if (ascii_lower(p.extension().string()) != ".sze") {
                continue;
            }
            const fs::path rel = fs::relative(p, base, fe);
            if (fe) {
                continue;
            }
            const std::string key = ascii_lower(rel.generic_string());
            if (std::find(seen.begin(), seen.end(), key) != seen.end()) {
                continue;
            }
            seen.push_back(key);
            ScenarioEntry entry;
            entry.category = rel.parent_path().generic_string();
            entry.name = p.stem().string();
            entry.path = p;
            // Fast header peek (<=512 bytes): extract official localized scenario title from NAME
            // chunk inside ALIASNAME (CP1252 -> UTF-8) without parsing the whole .sze.
            if (std::ifstream f(p, std::ios::binary); f) {
                char hdr[512];
                f.read(hdr, sizeof(hdr));
                const std::size_t got = static_cast<std::size_t>(f.gcount());
                const std::string_view sv(hdr, got);
                const std::size_t np = sv.find("NAME\0\0\0", 0, 7);
                if (np != std::string_view::npos && np + 12u < got) {
                    const std::uint8_t slen = static_cast<std::uint8_t>(hdr[np + 7]);
                    const std::size_t start = np + 11u;
                    const std::size_t avail = std::min<std::size_t>(slen, got - start);
                    std::string utf8;
                    for (std::size_t k = 0; k < avail && hdr[start + k] != '\0'; ++k) {
                        const unsigned char ch = static_cast<unsigned char>(hdr[start + k]);
                        if (ch < 0x80u) {
                            utf8.push_back(static_cast<char>(ch));
                        } else if (ch == 0x91u || ch == 0x92u) {
                            utf8.push_back('\'');
                        } else if (ch == 0x93u || ch == 0x94u) {
                            utf8.push_back('"');
                        } else if (ch == 0x96u || ch == 0x97u) {
                            utf8.push_back('-');
                        } else {
                            utf8.push_back(static_cast<char>(0xC0u | (ch >> 6)));
                            utf8.push_back(static_cast<char>(0x80u | (ch & 0x3Fu)));
                        }
                    }
                    if (!utf8.empty() && utf8.rfind("[#", 0) != 0) {
                        entry.title = std::move(utf8);
                    }
                }
            }
            const std::string cat_low = ascii_lower(entry.category);
            entry.multiplayer = cat_low.find("multi") != std::string::npos;
            entry.endless = cat_low.find("endlos") != std::string::npos;
            out.push_back(std::move(entry));
        }
    }
    auto cat_rank = [](const std::string& cat) -> int {
        const std::string low = ascii_lower(cat);
        if (low.find("kampagne") != std::string::npos) return 0;
        if (low == "0200single") return 1;
        if (low == "0201singleaddon") return 2;
        if (low.find("tutorial") != std::string::npos) return 3;
        if (low.find("singleendlos") != std::string::npos) return 4;
        if (low.find("multi") != std::string::npos) return 5;
        return 6;
    };
    std::sort(out.begin(), out.end(), [&](const ScenarioEntry& a, const ScenarioEntry& b) {
        const int ra = cat_rank(a.category);
        const int rb = cat_rank(b.category);
        if (ra != rb) {
            return ra < rb;
        }
        if (a.category != b.category) {
            return a.category < b.category;
        }
        return ascii_lower(a.name) < ascii_lower(b.name);
    });
    return out;
}

fs::path GameSource::music_root() const { return resolve_ci(root, "Music"); }

fs::path GameSource::samples_root() const {
    if (is_history_edition()) {
        const fs::path lang = resolve_ci(root, "Languages/" + language + "/Samples");
        if (is_dir(lang)) {
            return lang;
        }
    }
    return resolve_ci(root, "Samples");
}

fs::path GameSource::speech_root() const {
    if (is_history_edition()) {
        const fs::path lang = resolve_ci(root, "Languages/" + language + "/Speech");
        if (is_dir(lang)) {
            return lang;
        }
    }
    return resolve_ci(root, "Speech");
}

fs::path GameSource::videos_root() const {
    if (is_history_edition()) {
        const fs::path lang = resolve_ci(root, "Languages/" + language + "/Videos");
        if (is_dir(lang)) {
            return lang;
        }
    }
    return resolve_ci(root, "Videos");
}

int GameSource::remap_gog_ui_tex_id(std::string_view rel_path, int gog_id) const {
    if (!is_history_edition()) {
        return gog_id;
    }
    const std::string low = ascii_lower(normalize_slashes(rel_path));
    if (low.ends_with("fenster.tex")) {
        // Languages/<lang>/ToolGfx/fenster.tex carries the unshifted 218-name / 1606-texture
        // layout (identical IDs to GOG 2.0.0.5); only root ToolGfx/fenster.tex inserts 6 extra
        // widescreen textures (+5 / +4 / +6). Checked once in open() against relative path so
        // parent install folders named "Languages" never false-match and no per-ID stat() runs.
        if (he_fenster_localized || low.find("languages/") != std::string::npos) {
            return gog_id;
        }
        // Verified root HE ToolGfx/fenster.tex shift table:
        //   GOG 2..5       -> +0 (WELTKARTE, MAINUNTERGRUND, MAX_PIC)
        //   GOG 6..824     -> +5 (STATUSBAR..THUMBNAIL*..ABRISSICON..; 6 HE widescreen entries added)
        //   GOG 825..1487  -> +4 (PLANKEGROSS etc.)
        //   GOG 1488..1605 -> +6 (OPTION_GAMESETTINGS inserted at 1492)
        if (gog_id >= 1488 && gog_id <= 1605) {
            return gog_id + 6;
        }
        if (gog_id >= 825 && gog_id <= 1487) {
            return gog_id + 4;
        }
        if (gog_id >= 6 && gog_id <= 824) {
            return gog_id + 5;
        }
        return gog_id;
    }
    if (low.ends_with("statusbar.tex")) {
        // HE statusbar.tex is empty; mapped to statusbaraddon.tex where ids >= 36 shift by +1
        // (STATUSBAR_BAUMAT 36->37, STATUSBAR_ROSHTOFFE 40->41, STATUSBAR_GELDSYMBOL 52->53,
        // STATUSBAR_EINWOHNER 53->54).
        return gog_id >= 36 ? (gog_id + 1) : gog_id;
    }
    return gog_id;
}

} // namespace anno::formats
