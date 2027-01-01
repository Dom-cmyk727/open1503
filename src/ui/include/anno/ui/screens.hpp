// Complete OPEN1503 UI shell: Main Menu, Singleplayer Setup, Scenario Browser, Load Game,
// Multiplayer Home & Lobby, Brand-New In-Game Menu, and Playable In-Game HUD Panels.
#pragma once

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include <anno/assets/texture.hpp>
#include <anno/ui/canvas.hpp>
#include <anno/ui/state.hpp>

namespace anno::ui {

/// Optional icon resolver supplied by the app layer so anno_ui can draw native Anno 1503
/// goods, public-service, building, and ship sprites inside overlays without linking anno_app_core.
struct UiIconProvider {
    void* ctx = nullptr;
    const assets::Rgba* (*good_icon)(void* ctx, sim::GoodsId gid) = nullptr;
    const assets::Rgba* (*building_icon)(void* ctx, sim::TypeId tid) = nullptr;
    const assets::Rgba* (*ship_icon)(void* ctx) = nullptr;
};

struct UiRenderResult {
    std::vector<UiAction> actions;
    /// True when the UI wants to consume mouse/keyboard input (e.g., open menu/panel/chat/menu screen).
    bool captures_mouse = false;
    bool captures_keyboard = false;
    /// True if anything was drawn into the overlay (allows skipping GPU upload when idle & empty).
    bool any_drawn = false;
    /// Optional camera-jump target triggered by clicking a house in Population tier drill-down.
    std::optional<sim::TileXY> stats_jump_tile;
    std::optional<sim::BuildingId> stats_jump_building;
    /// Known conservative row range [first, end) touched by this call (toasts-only fast path).
    std::optional<std::pair<std::uint32_t, std::uint32_t>> changed_rows;
    /// Exact conservative row range [first, end) accumulated by UiCanvas across all drawn UI
    /// primitives (panels, shadows, text, toasts, and deferred tooltips).
    std::optional<std::pair<std::uint32_t, std::uint32_t>> drawn_rows;
    /// The text field that has the focus, in pixels of the target: a screen keyboard must not
    /// cover it.
    std::optional<Rect> typing_at;
};

/// Default usable-area centered geometry for the floating Kontor panel.
[[nodiscard]] Rect kontor_panel_default_rect(int canvas_w, int canvas_h, bool use_he_hud,
                                             float ui_scale = 1.0f);

/// Renders the active OPEN1503 UI screen or in-game overlays into `target` (must be pre-sized to
/// window dimensions; cleared to transparent at the start of the call) and processes `input`.
[[nodiscard]] UiRenderResult render_and_handle_ui(assets::Rgba& target, UiState& state,
                                                  const GameHudView& game, const MpHudView& mp,
                                                  const UiInput& input, std::uint64_t now_ms,
                                                  const UiIconProvider* icons = nullptr);

/// Scans `saves_dir` for `*.o153save` files and returns sorted metadata (newest first).
[[nodiscard]] std::vector<SaveSlotInfo> scan_save_slots(const std::filesystem::path& saves_dir);

/// Localized (EN/DE) gameplay effect description for research technology `id` (1..58).
[[nodiscard]] const char* research_effect_description(std::uint32_t id, bool german);

} // namespace anno::ui
