// Lightweight UI localization (English / German) for custom OPEN1503 UI chrome.
// Matches the active Anno 1503 installation language (Ger / Eng) while keeping unit tests English by default.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace anno::ui {

enum class UiLanguage : std::uint8_t {
    English = 0,
    German = 1,
};

/// Returns the active UI language for custom chrome (defaults to English).
[[nodiscard]] UiLanguage active_language();

/// Sets the active UI language for custom chrome.
void set_active_language(UiLanguage lang);

/// True when custom UI chrome is currently rendered in German.
[[nodiscard]] inline bool is_german() { return active_language() == UiLanguage::German; }

/// Parses a language tag ("de", "ger", "german", "deutsch" -> German; otherwise English).
[[nodiscard]] UiLanguage parse_language_code(std::string_view code);

/// Detects English vs German from GameSource::language ("Ger"/"Eng") and, for GOG/ambiguous
/// installs, inspects Texte.dat for German Anno 1503 strings.
[[nodiscard]] UiLanguage detect_game_language(std::string_view gs_language,
                                              const std::filesystem::path& texte_path = {});

/// Translates an exact English UI-chrome label into `lang` (returns `en` verbatim if English or unmapped).
[[nodiscard]] std::string_view tr(UiLanguage lang, std::string_view en);

/// Translates an exact English UI-chrome label using `active_language()`.
[[nodiscard]] inline std::string_view tr(std::string_view en) {
    return tr(active_language(), en);
}

/// A message in the active language: translated as a whole, or its known beginning ("Load failed: ")
/// with the rest as it is; else unchanged.
[[nodiscard]] std::string tr_message(std::string text);

/// The German for a text of the original's English Texte.dat (building names, banner texts), in
/// Windows-1252 as that file is; `english` itself when unknown.
[[nodiscard]] std::string original_text(std::string_view english);

} // namespace anno::ui
