// 1:1 Anno 1503 History Edition right-side selection panels for OPEN1503:
// renders authentic History Edition panels inside the right stone column (x = ui_w - 245) for
// selected Production buildings, Market Stands, Pioneer/Settler/Citizen Houses, Kontor/City Info
// (all 8 sub-tabs incl. live WARENICONS_* warehouse grids), and Ships (all 8 sub-tabs incl. cargo
// holds, MAKEKONTORICON Found Kontor, Load/Unload, Behaviour, Repair, Ship List, Trade Route).
#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include <anno/app/ui_layout.hpp>
#include <anno/app/ui_mock.hpp>
#include <anno/assets/texture.hpp>
#include <anno/formats/anlagen.hpp>
#include <anno/sim/ids.hpp>
#include <anno/ui/state.hpp>

namespace anno::app {

// Shared geometry for the ADDON_FELDERBAUEN (1578) auto-plant button right of the 135x135
// building portrait frame (834..969) in the 1024x768 reference right column: slightly compact
// and shifted right so it clears the stone portrait bezel with clean margin.
inline constexpr int kAutoPlantBtnX = 978;
inline constexpr int kAutoPlantBtnY = 450;
inline constexpr int kAutoPlantBtnW = 40;
inline constexpr int kAutoPlantBtnH = 68;

struct AutoPlantBtnRect {
    int x = kAutoPlantBtnX;
    int y = kAutoPlantBtnY;
    int w = kAutoPlantBtnW;
    int h = kAutoPlantBtnH;
};

[[nodiscard]] inline constexpr AutoPlantBtnRect auto_plant_btn_rect(bool is_forester) noexcept {
    if (is_forester) {
        return {kAutoPlantBtnX + 1, kAutoPlantBtnY + 15, 38, 38};
    }
    return {kAutoPlantBtnX, kAutoPlantBtnY, kAutoPlantBtnW, kAutoPlantBtnH};
}

struct HeSelectionState {
    int ship_subtab = 0;                 // 0..7 (VIEWINFOSCHIFFTAB_ADD)
    int city_subtab = 0;                 // 0..7 (VIEWINFOSTADTTAB)
    int last_goods_subtab = 4;
    int unit_subtab = 0;                 // 0=Overview (?), 1=Trade/Explore (->)
    int research_subtab = 0;             // 0=Status (?), 1=Weapons, 2=Military, 3=Maritime, 4=Civilian
    int ship_trade_cat = 1;              // 0=Raw, 1=Building, 2=Consumer, 3=Weapons
    int ship_trade_page = 0;             // pagination for >12/16 goods in Ship Tab 3
    int ship_list_page = 0;              // pagination for >12 ships in Ship Tab 5
    int city_list_page = 0;              // pagination for >12 cities in City Tab 1
    std::uint32_t ship_hold_sel = 0;
    std::uint32_t ship_load_amount = 10; // 1, 5, 10, or 50 tons
    // Authentic HE in-sidebar Shipyard staging state (resets when switching shipyards)
    sim::BuildingId shipyard_id;
    std::uint32_t shipyard_staged_kind = 0;    // 0 = none, else ship figure kind
    std::uint32_t shipyard_staged_cannons = 0; // 0..12 pre-build cannons (dims incapable hulls)
    std::uint32_t shipyard_hover_kind = 0;     // hovered ship for lower cost section
    bool sheaf_hovered = false;                // hovered ADDON_FELDERBAUEN (1578) auto-plant button
    bool sheaf_pressed = false;                // pressed state for auto-plant button
    int fortress_page = 0;                     // 0..1 page in inline Fortress training panel
    // S-09/U-19: inline City Kontor sidebar Buy/Sell trade draft keyed by (city, list, slot, rev).
    struct InlineTradeDraft {
        bool active = false;
        bool picking_good = false;
        bool price_input_active = false;
        bool slider_dragging = false;
        int pick_cat = 0; // 0=Raw, 1=Building, 2=Consumer, 3=Weapons
        int pick_page = 0;
        sim::CityRef city;
        std::uint32_t list = 0;       // 0 = Buy (tab 3), 1 = Sell (tab 2)
        std::uint32_t slot_index = 0; // sim trade_lists index or kAppendIndex
        std::uint32_t city_rev = 0;   // city.trade_revision when draft was opened
        sim::GoodsId goods_id = 0;
        std::uint32_t amount_tons = 10;
        std::uint32_t price = 50;
        std::string price_text;
        /// Review #6: Single routine finalizing typed price text for Apply, Enter, and focus loss.
        void finalize_price_input() {
            if (!price_input_active) {
                return;
            }
            if (!price_text.empty()) {
                std::uint32_t acc = 0u;
                bool any_digit = false;
                for (char ch : price_text) {
                    if (ch >= '0' && ch <= '9') {
                        any_digit = true;
                        acc = std::min<std::uint32_t>(
                            9999u, acc * 10u + static_cast<std::uint32_t>(ch - '0'));
                    }
                }
                if (any_digit) {
                    price = std::clamp<std::uint32_t>(acc, 1u, 999u);
                }
            }
            price_input_active = false;
            price_text.clear();
        }
        void clear() {
            active = false;
            picking_good = false;
            price_input_active = false;
            slider_dragging = false;
            pick_page = 0;
            goods_id = 0;
            price_text.clear();
        }
    };
    InlineTradeDraft trade_draft;
    // U4: inline header-plank rename edit state (double-click own ship or city nameplate)
    bool rename_active = false;
    bool rename_is_ship = false;
    sim::CityRef rename_city;
    sim::FigureId rename_ship;
    std::string rename_draft;
    void cancel_rename() {
        rename_active = false;
        rename_draft.clear();
    }
};

enum class HePanelActionKind : std::uint8_t {
    None = 0,
    SwitchShipTab,
    SwitchCityTab,
    SwitchUnitTab,
    SwitchResearchTab,
    StartResearch,
    TogglePauseBuilding,
    ToggleProductionLine,
    AutoPlantFields,
    ToggleBuildStop,
    ArmFoundKontor,
    ShipUnloadAllOrOverboard,
    ShipSelectHold,
    ShipSetLoadAmount,
    ShipSelectTradeCat,
    ShipUnloadHold,
    ShipLoadGood,
    ShipStop,
    ShipToggleShuttle,
    ShipRepair,
    ShipToggleDisembarkScout,
    ShipAdjustCannons,
    ShipyardStageShip,
    ShipyardAdjustCannons,
    ShipyardStartBuild,
    ShipyardCancelBuild,
    UnitDismiss,
    UnitBuildMarkthaus,
    UnitBoardShip,
    UnitLoadCargo,   // int_arg 1 load, 0 unload
    SetMarketPriceTier,
    SelectShipById,
    FocusCityByIndex,
    OpenOverlay,
    ClickHeaderPlank,
    CityEditTradeDraft,
    CitySetTradeSlot,
    FortressRecruitUnit,
    FortressSwitchPage,
};

struct HePanelAction {
    HePanelActionKind kind = HePanelActionKind::None;
    int int_arg = 0;
    std::uint32_t u32_arg = 0;
    sim::FigureId ship_id;
    sim::FigureId unit_id;
    sim::BuildingId building_id;
    sim::CityRef city_ref;
    sim::GoodsId goods_id = 0;
    std::uint32_t trade_list = 0;
    std::uint32_t trade_slot = 0;
    std::uint32_t trade_tons = 0;
    std::uint32_t trade_price = 0;
    ui::InGameOverlay overlay = ui::InGameOverlay::None;
    std::string feedback_toast;
    bool feedback_is_error = false;
};

/// Maps an authentic Anno 1503 `sim::GoodsId` to its unshifted GOG/HE-Eng `fenster.tex`
/// `WARENICONS_*` texture ID (685..705 raw, 727..740 consumer, 755..758 building, 763..770 weapons).
[[nodiscard]] std::optional<int> goods_icon_tex_id(sim::GoodsId g);

/// True when a selection panel (ship, building, or Kontor/city info) owns the right column.
[[nodiscard]] bool he_selection_panel_active(const ui::GameHudView& hud_view, bool construction_open,
                                             bool info_view_open);

/// True when reference-space `(rx, ry)` lies inside the active selection panel's left sub-tab column.
[[nodiscard]] bool he_selection_subtab_hit(const ui::GameHudView& hud_view, bool construction_open,
                                           bool info_view_open, double rx, double ry);

/// Draws the authentic 1:1 History Edition right-side panel for the currently selected ship,
/// building, market stand, house, or Kontor/city onto `canvas` (at `ui_w x ui_h` reference layer).
void draw_he_selection_panel(assets::Rgba& canvas, int ui_w, int ui_h, const HudLayout& hud,
                             UiTexCache& cache, const formats::anlagen::AnlagenFile* anlagen,
                             const ui::GameHudView& game_hud, const HeSelectionState& sel_state,
                             bool construction_open, bool info_view_open);

/// Handles a left click at reference coordinates `(rx, ry)` inside the active HE selection panel.
[[nodiscard]] HePanelAction click_he_selection_panel(const ui::GameHudView& game_hud,
                                                     HeSelectionState& sel_state,
                                                     bool construction_open, bool info_view_open,
                                                     double rx, double ry);

/// Updates an active Kontor Buy/Sell tonnage slider drag at reference coordinate `rx`.
/// Returns true if the draft tonnage changed.
bool drag_he_trade_slider(const ui::GameHudView& game_hud, HeSelectionState& sel_state,
                          bool construction_open, bool info_view_open, double rx);

/// Returns the ship figure kind currently hovered in the Shipyard grid, or 0.
[[nodiscard]] std::uint32_t
hover_shipyard_grid_kind(const ui::GameHudView& game_hud, bool construction_open,
                         bool info_view_open, double rx, double ry);

/// Returns a hover tooltip string when `(rx, ry)` hovers a House need/service icon, Ship
/// cargo/crew/cannon slot, Market Stand good/price control, or School/University research node.
[[nodiscard]] std::optional<std::string>
hover_he_selection_panel(const ui::GameHudView& game_hud, const HeSelectionState& sel_state,
                         bool construction_open, bool info_view_open, double rx, double ry);

/// Interactive state for the right-hand HE `Datenplaner` (player) and `Optionen` (options) views.
struct HeSidebarMenuState {
    int planner_scroll = 0;
    int options_scroll = 0;
    int selected_save_idx = -1;
    bool save_input_active = false;
    std::string save_name_draft = "Colony_1";
    bool menu_exit_hovered = false;
    bool music_slider_dragging = false;
    bool speech_slider_dragging = false;
};

enum class HeSidebarActionKind : std::uint8_t {
    None = 0,
    OpenOverlay,
    OpenOptionsSettings,
    ToggleActiveHelp,
    OpenExitMenu,
    SelectShipById,
    FocusCityByIndex,
    LoadSaveByIndex,
    SaveGameByName,
    DeleteSaveByIndex,
    ToggleMusicTrack,
    NextMusicTrack,
    SetMusicVolume,
    ToggleSpeechCategory,
    SetSpeechVolume,
    ScrollChanged,
    SelectSaveRow,
    FocusSaveInput,
};

struct HeSidebarAction {
    HeSidebarActionKind kind = HeSidebarActionKind::None;
    int int_arg = 0;
    float float_arg = 0.0f;
    sim::FigureId ship_id;
    ui::InGameOverlay overlay = ui::InGameOverlay::None;
    std::string text_arg;
};

/// Draws the inline HE right-sidebar content for `Datenplaner` (`player` subtabs 0..4),
/// `Optionen` (`options` subtabs 0..4), or the collapsed embossed stone slate (`MAX_PIC`).
void draw_he_sidebar_view(assets::Rgba& canvas, int ui_w, int ui_h, const HudLayout& hud,
                          UiTexCache& cache, const std::string& view_name, int subtab,
                          bool collapsed, const ui::GameHudView& game_hud,
                          const ui::UiState& ui_state, const HeSidebarMenuState& menu_state);

/// Handles a left click at reference `(rx, ry)` inside `Datenplaner` or `Optionen` sidebar pages.
[[nodiscard]] HeSidebarAction click_he_sidebar_view(const std::string& view_name, int subtab,
                                                    bool collapsed, const ui::GameHudView& game_hud,
                                                    const ui::UiState& ui_state,
                                                    HeSidebarMenuState& menu_state, double rx,
                                                    double ry);

/// Returns a hover tooltip string for `Datenplaner` / `Optionen` sidebar items and buttons.
[[nodiscard]] std::optional<std::string> hover_he_sidebar_view(const std::string& view_name,
                                                               int subtab, bool collapsed,
                                                               const ui::GameHudView& game_hud,
                                                               const ui::UiState& ui_state,
                                                               double rx, double ry);

/// Updates an active music or speech volume slider drag inside `Optionen` tabs 3..4.
[[nodiscard]] bool drag_he_sidebar_slider(const std::string& view_name, int subtab,
                                          const HeSidebarMenuState& menu_state, double rx,
                                          float& out_volume);

/// Scrolls the active scrollable list in the right-hand HE UI panel (Diplomacy, Cities, Ships,
/// Load/Save, Music, Ship/City lists, Trade picker, Fortress units). `wheel_y > 0` scrolls up.
[[nodiscard]] bool scroll_he_panel_wheel(const std::string& view_name, int subtab, bool collapsed,
                                         bool construction_open, bool info_view_open,
                                         const ui::GameHudView& game_hud,
                                         const ui::UiState& ui_state, HeSelectionState& sel_state,
                                         HeSidebarMenuState& menu_state, int wheel_y);

} // namespace anno::app
