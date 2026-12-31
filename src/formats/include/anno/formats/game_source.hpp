// Edition-neutral game file resolver (ADR 0005): supports Steam Anno 1503 - History Edition
// (first-class) and GOG Anno 1503 A.D. 2.0.0.5 identically.
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <anno/formats/result.hpp>

namespace anno::formats {

enum class GameEdition {
    HistoryEdition,
    GogClassicAddon,
};

struct ScenarioEntry {
    std::string category; // e.g. "0010SingleEndlos", "0500MultiEndlos", "0200Single", "0700Multi"
    std::string name;     // stem
    std::string title;    // localized official title from SZE ALIASNAME/NAME (empty -> use name)
    std::filesystem::path path;
    bool multiplayer = false;
    bool endless = false;
};

/// `<game_dir>/Languages/<language>`: the folder of a History Edition install that holds its
/// localized Scenes/, ToolGfx/ and Texte.dat. <language> is the one GameSource::open picks when
/// none is asked for: Eng if present, else Ger. Code that falls back from `<game_dir>/Scenes/...`
/// to the localized copy uses this instead of a fixed "Eng", so a German install is found too.
[[nodiscard]] std::filesystem::path history_language_dir(const std::filesystem::path& game_dir);

/// The library folders a Steam `libraryfolders.vdf` lists (its `"path"` values), in file order.
/// Escaped backslashes are unescaped. Unreadable or empty text gives no folders.
[[nodiscard]] std::vector<std::filesystem::path> steam_library_paths(std::string_view vdf_text);

/// Folders where an Anno 1503 install may sit on a Linux or other non-Windows home, best first:
/// the Steam libraries (`steamapps/common/Anno 1503*`), Heroic's and GOG's game folders, and the
/// GOG and Ubisoft folders inside Wine prefixes (`~/.wine` and Heroic's prefixes).
/// Only folders that exist and whose name starts with "Anno 1503" (any case) are returned; whether
/// one holds the game is for GameSource::open to say. `home` is the user's home folder.
[[nodiscard]] std::vector<std::filesystem::path>
unix_game_dir_candidates(const std::filesystem::path& home);

/// The first of `candidates` that holds a History Edition, else the first that holds the GOG
/// game, else nothing: the History Edition is preferred wherever it sits in the list.
[[nodiscard]] std::optional<std::filesystem::path>
first_game_dir(const std::vector<std::filesystem::path>& candidates);

struct GameSource {
    std::filesystem::path root;
    GameEdition edition = GameEdition::GogClassicAddon;
    std::string language = "Eng"; // "Eng" or "Ger" on History Edition
    bool he_fenster_localized = false;

    /// Opens and classifies a game directory. Refuses unknown folders with a clear message.
    /// Empty `language` honours OPEN1503_LANG ("de"/"Ger" or "en"/"Eng") before defaulting to Eng/Ger.
    [[nodiscard]] static Result<GameSource, std::string>
    open(const std::filesystem::path& dir, std::string language = {});

    /// Auto-detects all valid installed Anno 1503 directories (History Edition first, then GOG),
    /// checking env vars, Steam libraryfolders.vdf, Ubisoft Connect, GOG, and local folders.
    [[nodiscard]] static std::vector<std::filesystem::path> detect_all_game_dirs();

    /// Auto-detects an installed Anno 1503 directory: OPEN1503_GAME_DIR and ANNO1503_GAME_DIR
    /// first, then the usual install folders (Steam/Ubisoft/GOG paths on Windows,
    /// unix_game_dir_candidates() elsewhere), then a local game/app.
    [[nodiscard]] static std::optional<std::filesystem::path> detect_default_game_dir();

    [[nodiscard]] bool is_history_edition() const {
        return edition == GameEdition::HistoryEdition;
    }

    /// Canonical 921-entry add-on buildings file: Anlagen.addon (HE) or Anlagen.dat (GOG).
    [[nodiscard]] std::filesystem::path anlagen_path() const;
    [[nodiscard]] std::filesystem::path figuren_header_path() const;
    [[nodiscard]] std::filesystem::path annowelt_path() const;
    /// Language-resolved Texte.dat (Languages/<lang>/Texte.dat on HE, root Texte.dat on GOG).
    [[nodiscard]] std::filesystem::path texte_path() const;
    [[nodiscard]] std::filesystem::path data_path(std::string_view rel) const;
    [[nodiscard]] std::filesystem::path textures_path(std::string_view rel) const;
    /// Resolves ToolGfx/ and font (.zei) paths, handling HE Languages/<lang>/ and
    /// statusbar.tex -> statusbaraddon.tex mapping.
    [[nodiscard]] std::filesystem::path toolgfx_path(std::string_view rel) const;
    /// Resolves any game-dir-relative path (e.g. "toolgfx/fenster.tex", "toolgfx/MainSmall.zei").
    [[nodiscard]] std::filesystem::path resolve_relative(std::string_view rel) const;
    [[nodiscard]] std::filesystem::path islands_root() const;
    [[nodiscard]] std::vector<std::filesystem::path> scenes_roots() const;
    /// Resolves a scenario relative path against all scene roots (e.g. "0010SingleEndlos/endless01.sze").
    [[nodiscard]] std::optional<std::filesystem::path> resolve_scene(std::string_view rel) const;
    /// Discovers all .sze scenarios (singleplayer, endless, multiplayer) across all scene roots.
    [[nodiscard]] std::vector<ScenarioEntry> list_scenarios() const;
    [[nodiscard]] std::filesystem::path music_root() const;
    [[nodiscard]] std::filesystem::path samples_root() const;
    [[nodiscard]] std::filesystem::path speech_root() const;
    [[nodiscard]] std::filesystem::path videos_root() const;

    /// Maps a GOG UI texture ID (as stored in data/ui/*.txt) to the active edition's texture ID.
    /// On GOG this is identity; on HE it applies the verified fenster.tex / statusbaraddon.tex shifts.
    [[nodiscard]] int remap_gog_ui_tex_id(std::string_view rel_path, int gog_id) const;
};

} // namespace anno::formats
