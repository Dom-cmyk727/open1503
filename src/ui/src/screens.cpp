#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <iomanip>
#include <sstream>

#include <anno/sim/types.hpp>
#include <anno/ui/screens.hpp>
#include <anno/ui/version.hpp>

namespace anno::ui {

namespace {

std::string format_gold(std::int64_t g) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(g));
    return buf;
}

std::string format_time_hms(std::uint64_t seconds) {
    const std::uint64_t h = seconds / 3600;
    const std::uint64_t m = (seconds / 60) % 60;
    const std::uint64_t s = seconds % 60;
    char buf[32];
    if (h > 0) {
        std::snprintf(buf, sizeof(buf), "%llu:%02llu:%02llu", static_cast<unsigned long long>(h),
                      static_cast<unsigned long long>(m), static_cast<unsigned long long>(s));
    } else {
        std::snprintf(buf, sizeof(buf), "%02llu:%02llu", static_cast<unsigned long long>(m),
                      static_cast<unsigned long long>(s));
    }
    return buf;
}

std::uint16_t parse_port_or(const std::string& s, std::uint16_t fallback) {
    if (s.empty()) {
        return fallback;
    }
    char* end = nullptr;
    const unsigned long v = std::strtoul(s.c_str(), &end, 10);
    if (end == s.c_str() || v == 0 || v > 65535) {
        return fallback;
    }
    return static_cast<std::uint16_t>(v);
}

const char* map_size_name(sim::GenMapSize m) {
    switch (m) {
    case sim::GenMapSize::Small:
        return "Small";
    case sim::GenMapSize::Medium:
        return "Medium";
    case sim::GenMapSize::Large:
        return "Large";
    case sim::GenMapSize::Huge:
        return "Huge";
    }
    return "Medium";
}

const char* island_size_name(sim::GenIslandSize s) {
    switch (s) {
    case sim::GenIslandSize::Small:
        return "Small";
    case sim::GenIslandSize::Medium:
        return "Medium";
    case sim::GenIslandSize::Large:
        return "Large";
    case sim::GenIslandSize::Huge:
        return "Huge";
    }
    return "Medium";
}

const char* resources_name(sim::GenResources r) {
    switch (r) {
    case sim::GenResources::Scarce:
        return "Scarce";
    case sim::GenResources::Regular:
        return "Regular (HE)";
    case sim::GenResources::Plenty:
        return "Plenty";
    }
    return "Regular (HE)";
}

const char* island_density_name(sim::GenIslandDensity d) {
    switch (d) {
    case sim::GenIslandDensity::Few:
        return "Few";
    case sim::GenIslandDensity::Normal:
        return "Normal";
    case sim::GenIslandDensity::Many:
        return "Many";
    }
    return "Normal";
}

const char* start_mode_name(sim::GenStartMode s) {
    return s == sim::GenStartMode::Together ? "Together (Fleet)" : "Spread (Islands)";
}

const char* pirates_name(sim::GenPirates p) {
    switch (p) {
    case sim::GenPirates::None:
        return "Off";
    case sim::GenPirates::Mild:
        return "Active (Mild)";
    case sim::GenPirates::Aggressive:
        return "Aggressive";
    }
    return "Active";
}

const char* fire_level_name(std::uint8_t level) {
    switch (level) {
    case sim::kFiresOff:
        return "Off";
    case sim::kFiresRare:
        return "Rare";
    case sim::kFiresFrequent:
        return "Frequent";
    default:
        return "Normal";
    }
}

const char* ai_difficulty_name(std::uint8_t level) {
    static constexpr std::array<const char*, 4> kNames = {"Very Easy", "Easy", "Normal", "Hard"};
    return kNames[std::min<std::size_t>(level, 3u)];
}

const char* price_level_name(std::uint8_t level) {
    static constexpr std::array<const char*, 3> kNames = {"Low", "Normal", "High"};
    return kNames[std::min<std::size_t>(level, 2u)];
}

std::string refund_name(std::uint8_t percent) {
    return percent == 0u ? std::string(tr("None")) : std::to_string(percent) + "%";
}

/// The next choice in steps of 25 %, around from 100 % to none (and back with `up` false).
std::uint8_t step_refund(std::uint8_t percent, bool up) {
    return static_cast<std::uint8_t>((percent / 25u + (up ? 1u : 4u)) % 5u * 25u);
}

// 4-stage Wildlife Density labels:
//   0 = Less (0.5x), 1 = Faithful (1.0x default), 2 = More (1.5x), 3 = Lush (2.0x).
const char* wildlife_density_name(std::uint8_t level) {
    static constexpr std::array<const char*, 4> kStages = {"Less", "Faithful", "More", "Lush"};
    return kStages[level <= 3u ? level : 1u];
}

const char* seat_kind_name(net::SeatKind k) {
    switch (k) {
    case net::SeatKind::Human:
        return "Human";
    case net::SeatKind::Ai:
        return "AI Opponent";
    case net::SeatKind::Open:
        return "Open Slot";
    }
    return "Open";
}

Color chat_text_color(std::uint8_t seat) {
    if (seat == 0xFF) {
        return theme::kGoldBright;
    }
    const Color base = theme::kPlayerColors[seat % theme::kPlayerColors.size()];
    return Color{static_cast<std::uint8_t>(std::min(255, base.r + (255 - base.r) * 45 / 100)),
                 static_cast<std::uint8_t>(std::min(255, base.g + (255 - base.g) * 45 / 100)),
                 static_cast<std::uint8_t>(std::min(255, base.b + (255 - base.b) * 45 / 100)), 255};
}

void draw_world_preview_panel(UiCanvas& c, Rect panel, const sim::EndlessGenParams& ep) {
    c.draw_parchment_panel(panel, "WORLD PREVIEW");
    struct CacheKey {
        std::uint32_t seed = 0;
        std::uint32_t players = 0;
        std::uint8_t map_sz = 0, isl_sz = 0, isl_den = 0, res = 0, start = 0, pir = 0;
        bool enhanced = true;
        bool operator==(const CacheKey&) const = default;
    };
    const CacheKey key{ep.seed,
                       ep.player_count,
                       static_cast<std::uint8_t>(ep.map_size),
                       static_cast<std::uint8_t>(ep.island_size),
                       static_cast<std::uint8_t>(ep.island_density),
                       static_cast<std::uint8_t>(ep.resources),
                       static_cast<std::uint8_t>(ep.start_mode),
                       static_cast<std::uint8_t>(ep.pirates),
                       ep.enhanced_rules};
    static CacheKey cached_key{};
    static bool has_cache = false;
    static sim::GeneratedEndlessSpec cached_spec;
    if (!has_cache || !(cached_key == key)) {
        sim::TypeRegistry::Builder tb;
        if (auto reg = tb.build(); reg.ok()) {
            if (auto gen = sim::generate_endless_world(ep, *reg.value()); gen.ok()) {
                cached_spec = std::move(gen).value();
                cached_key = key;
                has_cache = true;
            }
        }
    }
    const int pad = 16;
    const int map_side = std::min(panel.w - pad * 2, panel.h - 140);
    const Rect map_r{panel.x + (panel.w - map_side) / 2, panel.y + 44, map_side, map_side};
    c.fill_gradient_v(map_r, Color{18, 52, 86, 255}, Color{10, 34, 62, 255});
    c.stroke_rect(map_r, theme::kGoldBorder, 2);

    static constexpr Color kClimateCol[7] = {
        {215, 232, 245, 255}, // 0 Polar
        {138, 166, 134, 255}, // 1 Tundra
        {78, 152, 68, 255},   // 2 Nord
        {146, 174, 72, 255},  // 3 Prairie
        {42, 136, 78, 255},   // 4 Jungle
        {182, 162, 82, 255},  // 5 Steppe
        {214, 188, 114, 255}, // 6 Desert
    };
    std::uint32_t huge_cnt = 0;
    std::uint32_t giant_cnt = 0;
    if (has_cache && cached_spec.world_edge > 0) {
        const double inv = 1.0 / static_cast<double>(cached_spec.world_edge);
        for (const auto& lk : cached_spec.loaded.links) {
            if (lk.w >= 320u) {
                ++giant_cnt;
            }
            if (lk.w >= 256u) {
                ++huge_cnt;
            }
            const int ix = map_r.x + 4 + static_cast<int>(lk.x * inv * (map_r.w - 8));
            const int iy = map_r.y + 4 + static_cast<int>(lk.y * inv * (map_r.h - 8));
            const int iw = std::max(4, static_cast<int>(lk.w * inv * (map_r.w - 8)));
            const int ih = std::max(4, static_cast<int>(lk.h * inv * (map_r.h - 8)));
            const Color ic = kClimateCol[lk.climate < 7 ? lk.climate : 2];
            // Keep shallow-water halo + inset landmass strictly inside each island's bounding box
            // so adjacent islands never visually touch or overlap in the world preview.
            const int pad_in = (iw >= 8 && ih >= 8) ? std::max(1, std::min(iw, ih) / 10) : 0;
            c.fill_rect(Rect{ix, iy, iw, ih}, Color{44, 114, 146, 150});
            const Rect land_r{ix + pad_in, iy + pad_in, std::max(2, iw - pad_in * 2),
                              std::max(2, ih - pad_in * 2)};
            c.fill_rect(land_r, ic);
            c.stroke_rect(land_r, Color{36, 62, 34, 210}, 1);
        }
        // Start ship markers
        for (std::size_t si = 0; si < cached_spec.ship_starts.size(); ++si) {
            const auto& sp = cached_spec.ship_starts[si];
            const int sx = map_r.x + 4 + static_cast<int>(sp.x * inv * (map_r.w - 8));
            const int sy = map_r.y + 4 + static_cast<int>(sp.y * inv * (map_r.h - 8));
            const Color sc = theme::kPlayerColors[si % theme::kPlayerColors.size()];
            c.fill_rect(Rect{sx - 3, sy - 3, 7, 7}, Color{10, 12, 16, 255});
            c.fill_rect(Rect{sx - 2, sy - 2, 5, 5}, sc);
        }
    }
    int iy = map_r.bottom() + 12;
    const int ix = panel.x + 16;
    char sbuf[128];
    std::snprintf(sbuf, sizeof(sbuf), is_german() ? "Welt: %ux%u Felder" : "World: %ux%u tiles",
                  has_cache ? cached_spec.world_edge : 1024u,
                  has_cache ? cached_spec.world_edge : 1024u);
    c.draw_text(ix, iy, sbuf, theme::kInk);
    iy += 18;
    if (giant_cnt > 0u) {
        std::snprintf(sbuf, sizeof(sbuf),
                      is_german() ? "Inseln: %zu (%u Riesig, %u Gro\xC3\x9F)"
                                  : "Islands: %zu (%u Huge, %u Large)",
                      has_cache ? cached_spec.loaded.links.size() : std::size_t{0}, giant_cnt,
                      huge_cnt - giant_cnt);
    } else {
        std::snprintf(sbuf, sizeof(sbuf),
                      is_german() ? "Inseln: %zu (%u Gro\xC3\x9F)" : "Islands: %zu (%u Large)",
                      has_cache ? cached_spec.loaded.links.size() : std::size_t{0}, huge_cnt);
    }
    c.draw_text(ix, iy, sbuf, theme::kInk);
    iy += 18;
    const char* rshort =
        ep.resources == sim::GenResources::Scarce
            ? (is_german() ? "Knapp" : "Scarce")
            : (ep.resources == sim::GenResources::Plenty ? (is_german() ? "Reichlich" : "Plenty")
                                                         : (is_german() ? "Normal" : "Regular"));
    std::snprintf(sbuf, sizeof(sbuf),
                  is_german() ? "Rohstoffe: %s (%u Sp.)" : "Resources: %s (%up)", rshort,
                  ep.player_count);
    c.draw_text(ix, iy, sbuf, theme::kInkMuted);
    iy += 18;
    c.draw_text(ix, iy, tr("Dots=Ships | N=Polar S=Desert"), theme::kInkMuted);
}

// Cached menu backdrop released on entering InGame (saves ~33 MB at 4K).
assets::Rgba g_cached_menu_bg;
std::string g_cached_menu_edition;
bool g_cached_menu_german = false;
float g_cached_menu_zoom = 1.0f;

void release_menu_backdrop_cache() {
    if (!g_cached_menu_bg.pixels.empty()) {
        g_cached_menu_bg = {};
        g_cached_menu_bg.pixels.shrink_to_fit();
        g_cached_menu_edition.clear();
    }
}

void draw_maritime_backdrop(UiCanvas& c, std::uint64_t now_ms, std::string_view edition_label) {
    const int W = c.width();
    const int H = c.height();
    const bool de = is_german();
    if (g_cached_menu_bg.width != c.target().width || g_cached_menu_bg.height != c.target().height ||
        g_cached_menu_zoom != c.zoom() || g_cached_menu_edition != edition_label || g_cached_menu_german != de) {
        g_cached_menu_bg.width = c.target().width;
        g_cached_menu_bg.height = c.target().height;
        g_cached_menu_bg.pixels.resize(c.target().pixels.size());
        g_cached_menu_zoom = c.zoom();
        g_cached_menu_edition = std::string(edition_label);
        g_cached_menu_german = de;
        UiCanvas bc(g_cached_menu_bg, 1.0f, c.zoom());
        bc.fill_gradient_v(Rect{0, 0, W, H}, theme::kMenuBgTop, theme::kMenuBgBot);
        const int sea_y = H * 2 / 3;
        bc.fill_gradient_v(Rect{0, sea_y, W, H - sea_y}, Color{18, 48, 76, 255},
                           Color{8, 22, 38, 255});
        bc.fill_rect(Rect{0, 0, W, 6}, theme::kTimberDark);
        bc.fill_rect(Rect{0, 6, W, 2}, theme::kGoldBorder);
        bc.fill_rect(Rect{0, H - 28, W, 28}, Color{12, 18, 28, 255});
        bc.fill_rect(Rect{0, H - 28, W, 1}, theme::kGoldBorder);
        bc.draw_text(16, H - 21,
                     std::string("OPEN1503 ") + kAppVersion + std::string(tr("  |  Source: ")) +
                         g_cached_menu_edition,
                     theme::kGoldBorder, 1, false);
        const std::string_view right_lbl = tr("Enhanced Water + Lockstep MP");
        const int right_w = UiCanvas::measure_text(right_lbl, 1);
        bc.draw_text(std::max(16, W - right_w - 16), H - 21, right_lbl, theme::kCreamText, 1,
                     false);
    }
    c.copy_opaque_rgba(g_cached_menu_bg);
    // Subtle animated sun-sparkle shimmer bands along the bottom sea band
    const int sea_y = H * 2 / 3;
    const double t = static_cast<double>(now_ms) * 0.0012;
    for (int i = 0; i < 18; ++i) {
        const int y = sea_y + 10 + i * ((H - sea_y) / 18);
        if (y >= H - 30) {
            break;
        }
        const int wave_x = static_cast<int>(std::sin(t + i * 0.7) * 60.0);
        const int bar_w = 180 + (i % 4) * 90;
        const int x = (W / 2 - bar_w / 2) + wave_x + ((i % 3) - 1) * 180;
        c.fill_rect(Rect{x, y, bar_w, 2}, Color{150, 212, 232, 34});
    }
}

void draw_title_banner(UiCanvas& c, int cx, int y) {
    const Rect crest{cx - 280, y, 560, 82};
    c.fill_gradient_v(crest, theme::kTimberMid, theme::kTimberDark);
    c.stroke_rect(crest, theme::kGoldBright, 2);
    c.stroke_rect(Rect{crest.x + 5, crest.y + 5, crest.w - 10, crest.h - 10}, theme::kGoldBorder,
                  1);
    c.draw_text_centered(Rect{crest.x, crest.y + 10, crest.w, 34}, "OPEN 1503", theme::kGoldBright,
                         2, true);
    c.draw_text_centered(Rect{crest.x, crest.y + 52, crest.w, 20},
                         tr("THE NEW WORLD  -  ENHANCED EDITION"), theme::kCreamText, 1, true);
}

std::pair<std::uint32_t, std::uint32_t>
draw_toasts(UiCanvas& c, UiState& state, std::uint64_t now_ms) {
    state.prune_toasts(now_ms);
    if (state.toasts.empty()) {
        return {0u, 0u};
    }
    const int tscale = c.width() >= 2200 ? 2 : 1;
    const int bar_h = 24 * tscale + 8;
    const int pad_x = 18 * tscale;
    int y = tscale > 1 ? 64 : 54;
    const int first = y;
    const int cx = c.width() / 2;
    for (const auto& t : state.toasts) {
        const int tw = std::min(c.width() - 40,
                                std::max(260 * tscale, UiCanvas::measure_text(t.text, tscale) + pad_x * 2));
        const Rect r{cx - tw / 2, y, tw, bar_h};
        c.fill_rounded_panel(r, t.is_error ? Color{144, 24, 22, 246} : Color{24, 38, 56, 240},
                             t.is_error ? Color{255, 112, 96, 255} : theme::kGoldBright, 2);
        c.draw_text_centered(r, t.text, Color{255, 248, 232, 255}, tscale, true);
        y += bar_h + 8;
    }
    const int rows = static_cast<int>(c.target().height);
    return {static_cast<std::uint32_t>(std::min(c.edge(first), rows)),
            static_cast<std::uint32_t>(std::min(c.edge(y - 8), rows))};
}

void render_main_menu(UiCanvas& c, UiState& st, const GameHudView& game, const UiInput& in,
                      std::uint64_t now_ms, UiRenderResult& out) {
    draw_maritime_backdrop(c, now_ms, game.edition_label);
    const int W = c.width();
    const int H = c.height();
    if (st.overlay == InGameOverlay::InGameMenu) {
        // Keep the maritime backdrop cleanly dimmed when Settings is open so neither the
        // Main Menu panel nor the title banner pokes out around the Settings modal (even at 614p).
        c.fill_rect(Rect{0, 0, W, H}, theme::kBackdrop);
        return;
    }
    const int cx = W / 2;
    // The newest save, to go on with; imported .sav files are left to the list.
    const auto newest = std::find_if(st.saves.begin(), st.saves.end(), [](const SaveSlotInfo& s) {
        return s.path.extension() == ".o153save";
    });
    const bool has_newest = newest != st.saves.end();
    const bool compact = (H < (has_newest ? 720 : 690) + (st.game_source_choice ? 48 : 0));
    const int bh = compact ? 33 : 38;
    const int gap = compact ? 7 : 10;
    const int extra = has_newest ? bh + gap : 0;
    const int top_y = compact ? 8 : std::max(24, H / 2 - 255 - extra / 2);
    draw_title_banner(c, cx, top_y);

    const int panel_w = 476;
    const int panel_h = (compact ? 356 : 398) + extra + (st.game_source_choice ? bh + gap : 0);
    const Rect panel{cx - panel_w / 2, top_y + (compact ? 84 : 96), panel_w, panel_h};
    c.draw_parchment_panel(panel, "MAIN MENU");

    int by = panel.y + (compact ? 38 : 44);
    const int bx = panel.x + 28;
    const int bw = panel.w - 56;

    const bool menu_enabled = !st.game_source_prompt && !st.startup_name_prompt &&
                              st.overlay == InGameOverlay::None;
    // Editable Player Name right on the Main Menu (persists across sessions; gated behind modal)
    c.draw_text(bx, by + 7, tr("Governor:"), theme::kInk);
    if (!menu_enabled) {
        st.main_name_focused = false;
        UiInput dummy{};
        (void)c.text_field(Rect{bx + 96, by, bw - 96, 28}, st.mp_player_name, "Enter your name...",
                           st.main_name_focused, dummy, 24);
    } else {
        const bool main_name_was_focused = st.main_name_focused;
        const bool name_changed =
            c.text_field(Rect{bx + 96, by, bw - 96, 28}, st.mp_player_name, "Enter your name...",
                         st.main_name_focused, in, 24);
        if (name_changed || (main_name_was_focused && in.key_enter)) {
            if (in.key_enter) {
                st.main_name_focused = false;
            }
            out.actions.push_back(ActSetPlayerName{st.mp_player_name});
        }
    }
    by += 38;
    if (extra != 0) {
        std::string label = std::string(tr("Continue")) + ": " + newest->name;
        if (UiCanvas::measure_text(label, 1) > bw - 16) {
            while (UiCanvas::measure_text(label + "...", 1) > bw - 16) {
                while ((static_cast<unsigned char>(label.back()) & 0xC0u) == 0x80u) {
                    label.pop_back(); // the rest of a UTF-8 character
                }
                label.pop_back();
            }
            label += "...";
        }
        if (c.button(Rect{bx, by, bw, bh}, label, in, menu_enabled, theme::kAccentGreen)) {
            out.actions.push_back(ActLoadSave{newest->path});
        }
        by += bh + gap;
    }
    if (c.button(Rect{bx, by, bw, bh}, "New Endless Game (Enhanced)", in, menu_enabled,
                 theme::kAccentGreen)) {
        st.endless_params.allow_golondrina = false;
        st.endless_params.wildlife_density = st.graphics.wildlife_density;
        st.sp_setup_rules = false;
        st.screen = AppScreen::SingleplayerSetup;
    }
    by += bh + gap;
    if (c.button(Rect{bx, by, bw, bh}, "Multiplayer (LAN / Direct IP)", in, menu_enabled,
                 theme::kAccentBlue)) {
        st.screen = AppScreen::MultiplayerHome;
        out.actions.push_back(ActRefreshLan{});
    }
    by += bh + gap;
    if (c.button(Rect{bx, by, bw, bh}, "Scenarios & Campaigns", in, menu_enabled)) {
        st.scenario_allow_golondrina = false;
        st.screen = AppScreen::ScenarioBrowser;
    }
    by += bh + gap;
    if (c.button(Rect{bx, by, bw, bh}, "Load Saved Game", in, menu_enabled)) {
        st.screen = AppScreen::LoadGame;
    }
    by += bh + gap;
    if (c.button(Rect{bx, by, bw, bh}, "Graphics, Water & Audio Settings", in, menu_enabled)) {
        st.overlay = InGameOverlay::InGameMenu;
        st.menu_tab = InGameMenuTab::GraphicsWater;
    }
    by += bh + gap;
    if (st.game_source_choice) {
        if (c.button(Rect{bx, by, bw, bh}, "Anno 1503 Game Folder (HE / GOG)", in, menu_enabled)) {
            st.game_source_prompt = true;
            st.game_source_first_start = false;
            st.game_source_path_draft = st.game_source_current_path;
            st.game_source_path_focused = false;
        }
        by += bh + gap;
    }
    by += 4;
    if (c.button(Rect{bx, by, bw, bh}, "Exit to Desktop", in, menu_enabled, theme::kAccentRed)) {
        out.actions.push_back(ActQuit{});
    }

    // First-start & Main-Menu Anno 1503 (HE / GOG) Game Folder Selection modal
    if (st.game_source_prompt) {
        c.fill_rect(Rect{0, 0, W, H}, theme::kBackdrop);
        const int mw = std::min(W - 32, 640);
        const int det_rows = static_cast<int>(std::min<std::size_t>(st.detected_game_dirs.size(), 3u));
        const int mh = 256 + (det_rows > 0 ? (26 + det_rows * 30) : 0);
        const Rect modal{cx - mw / 2, std::max(24, (H - mh) / 2), mw, mh};
        c.draw_parchment_panel(modal, "ANNO 1503 GAME FOLDER (HE / GOG)");

        int my = modal.y + 44;
        const int mx = modal.x + 22;
        const int cw = modal.w - 44;
        c.draw_text(mx, my,
                    tr("Select your Anno 1503 History Edition (Steam/Ubisoft) or GOG folder:"),
                    theme::kInk);
        my += 24;

        if (det_rows > 0) {
            c.draw_text(mx, my, tr("Auto-detected installations:"), theme::kInkMuted);
            my += 20;
            for (int i = 0; i < det_rows; ++i) {
                const auto& det = st.detected_game_dirs[static_cast<std::size_t>(i)];
                const bool active = (st.game_source_path_draft == det.path);
                std::string lbl = det.label + "  -  " + det.path;
                const int max_chars = std::max(16, (cw - 20) / 8);
                if (static_cast<int>(lbl.size()) > max_chars) {
                    lbl = lbl.substr(0, static_cast<std::size_t>(max_chars - 3)) + "...";
                }
                if (c.button(Rect{mx, my, cw, 26}, lbl, in, true,
                             active ? theme::kAccentBlue : theme::kButtonNorm)) {
                    st.game_source_path_draft = det.path;
                }
                my += 30;
            }
            my += 6;
        }

        c.draw_text(mx, my, tr("Game directory path:"), theme::kInk);
        my += 20;
        const int browse_w = 132;
        const int field_w = std::max(160, cw - browse_w - 10);
        const bool was_foc = st.game_source_path_focused;
        (void)c.text_field(Rect{mx, my, field_w, 32}, st.game_source_path_draft,
                           "C:/.../Anno 1503 - History Edition", st.game_source_path_focused, in,
                           260);
        if (c.button(Rect{mx + field_w + 10, my, browse_w, 32}, "Browse...", in, true,
                     theme::kAccentBlue)) {
            st.game_source_path_focused = false;
            out.actions.push_back(ActBrowseGameDir{});
        }
        my += 42;

        // Live validation badge
        const Rect sbox{mx, my, cw, 34};
        c.fill_rect(sbox, st.game_source_draft_valid ? Color{36, 68, 38, 225}
                                                     : Color{84, 30, 26, 225});
        c.stroke_rect(sbox, st.game_source_draft_valid ? theme::kAccentGreen : theme::kAccentRed, 1);
        std::string smsg = st.game_source_status_msg;
        if (smsg.empty()) {
            smsg = st.game_source_draft_valid
                       ? (is_german() ? "G\xC3\xBCltiges Anno-1503-Verzeichnis erkannt."
                                      : "Valid Anno 1503 installation folder detected.")
                       : (is_german() ? "Bitte ein g\xC3\xBCltiges Anno-1503-Verzeichnis w\xC3\xA4hlen."
                                      : "Please select a valid Anno 1503 HE or GOG folder.");
        }
        const int smax = std::max(16, (cw - 24) / 8);
        if (static_cast<int>(smsg.size()) > smax) {
            std::size_t cut = static_cast<std::size_t>(smax - 3);
            while (cut > 0 && (static_cast<unsigned char>(smsg[cut]) & 0xC0u) == 0x80u) {
                --cut;
            }
            smsg = smsg.substr(0, cut) + "...";
        }
        c.draw_text_centered(sbox, smsg,
                             st.game_source_draft_valid ? Color{210, 252, 206, 255}
                                                        : Color{255, 214, 206, 255},
                             1, true);

        const int fy = modal.bottom() - 50;
        if (!st.game_source_first_start) {
            if (c.button(Rect{mx, fy, 130, 34}, "Cancel", in)) {
                st.game_source_prompt = false;
                st.game_source_path_focused = false;
            }
        } else if (!st.game_source_draft_valid) {
            if (c.button(Rect{mx, fy, 160, 34}, "Continue Later", in)) {
                st.game_source_prompt = false;
                st.game_source_path_focused = false;
            }
        }
        const bool confirm_click =
            c.button(Rect{modal.right() - 212, fy, 190, 34}, "Confirm & Load", in,
                     st.game_source_draft_valid, theme::kAccentGreen);
        if ((confirm_click || (was_foc && in.key_enter)) && st.game_source_draft_valid) {
            out.actions.push_back(ActSetGameDir{st.game_source_path_draft, true});
            st.game_source_prompt = false;
            st.game_source_first_start = false;
            st.game_source_path_focused = false;
        }
    }

    // First-launch Startup Player Name Prompt modal
    if (!st.game_source_prompt && st.startup_name_prompt) {
        c.fill_rect(Rect{0, 0, W, H}, theme::kBackdrop);
        const Rect modal{cx - 230, H / 2 - 110, 460, 220};
        c.draw_parchment_panel(modal, "WELCOME TO OPEN1503");
        c.draw_text(modal.x + 24, modal.y + 52,
                    tr("Enter your Governor name (you can change it in the"), theme::kInk);
        c.draw_text(modal.x + 24, modal.y + 70, tr("main menu or the multiplayer lobby):"), theme::kInk);
        const bool was_foc = st.startup_name_focused;
        c.text_field(Rect{modal.x + 24, modal.y + 100, modal.w - 48, 32}, st.mp_player_name,
                     "Governor", st.startup_name_focused, in, 24);
        const bool confirm_click = c.button(
            Rect{modal.right() - 184, modal.bottom() - 52, 160, 36}, "Confirm Name", in, true,
            theme::kAccentGreen);
        const bool skip_click = c.button(Rect{modal.x + 24, modal.bottom() - 52, 150, 36},
                                         "Use Default", in);
        if (confirm_click || (was_foc && in.key_enter)) {
            if (st.mp_player_name.empty()) {
                st.mp_player_name = "Governor";
            }
            out.actions.push_back(ActSetPlayerName{st.mp_player_name});
            st.startup_name_prompt = false;
            st.startup_name_focused = false;
        } else if (skip_click) {
            if (st.mp_player_name.empty()) {
                st.mp_player_name = "Governor";
            }
            out.actions.push_back(ActSetPlayerName{st.mp_player_name});
            st.startup_name_prompt = false;
            st.startup_name_focused = false;
        }
    }
}

/// The endless setup's second page: accidents, demolition refund, AI difficulty, prices and ore.
void draw_sp_rules(UiCanvas& c, sim::EndlessGenParams& ep, Rect area, int rh, const UiInput& in) {
    int y = area.y;
    const auto row = [&](const char* label, const std::string& value, const char* hint,
                         bool enabled) {
        c.draw_text(area.x, y + (rh - 14) / 2, tr(label), enabled ? theme::kInk : theme::kInkMuted);
        const int step = c.stepper(Rect{area.x + 236, y, area.w - 236, rh}, value, in, enabled);
        c.draw_text(area.x, y + rh + 6, tr(hint), theme::kInkMuted);
        y += rh + 44;
        return step;
    };
    auto& g = ep.gameplay;
    if (const int d = row("Fires:", ep.enhanced_rules ? fire_level_name(g.fires) : "Off",
            ep.enhanced_rules ? "How often a fire breaks out in towns with settlers or higher."
                              : "Fires need the Enhanced Gameplay Mode.",
            ep.enhanced_rules);
        d != 0) {
        g.fires = static_cast<std::uint8_t>((g.fires + (d > 0 ? 1u : 3u)) % 4u);
    }
    if (row("Droughts:", g.droughts != 0u ? "On" : "Off",
            "Now and then a drought dries out the fields of an island.", true) != 0) {
        g.droughts = g.droughts != 0u ? 0u : 1u;
    }
    if (const int d = row("Demolition Refund:", refund_name(g.demolish_refund),
            "Share of gold and materials. Less if damaged, nothing while on fire.", true);
        d != 0) {
        g.demolish_refund = step_refund(g.demolish_refund, d > 0);
    }
    auto& w = ep.choices;
    const bool improved_ai = ep.enhanced_rules && ep.ai_mode != 0u;
    if (const int d = row("AI Difficulty:", ai_difficulty_name(w.ai_difficulty),
            improved_ai ? "Harder opponents found more towns and act faster."
                        : "Only the improved AI knows difficulty levels.",
            improved_ai);
        d != 0) {
        w.ai_difficulty = static_cast<std::uint8_t>((w.ai_difficulty + (d > 0 ? 1u : 3u)) % 4u);
    }
    if (const int d = row("Market Prices at Start:", price_level_name(w.prices),
            "High prices bring more gold, low ones please the residents.", true);
        d != 0) {
        w.prices = static_cast<std::uint8_t>((w.prices + (d > 0 ? 1u : 2u)) % 3u);
    }
    if (row("Ore Deposits:", w.endless_ore != 0u ? "Endless" : "Limited",
            "Limited deposits run out; then the mine needs another one.", true) != 0) {
        w.endless_ore = w.endless_ore != 0u ? 0u : 1u;
    }
}

void render_sp_setup(UiCanvas& c, UiState& st, const GameHudView& game, const UiInput& in,
                     std::uint64_t now_ms, UiRenderResult& out) {
    draw_maritime_backdrop(c, now_ms, game.edition_label);
    const int cx = c.width() / 2;
    const int cy = c.height() / 2;
    const bool compact = (c.height() < 680);
    const bool show_preview = (c.width() >= 1020);
    const int preview_w = show_preview ? 360 : 0;
    const int total_w = 620 + (show_preview ? (16 + preview_w) : 0);
    const int ph = compact ? std::min(c.height() - 42, 572) : 640;
    const int py = compact ? std::max(6, (c.height() - 30 - ph) / 2) : std::max(12, cy - 320);
    const Rect p{cx - total_w / 2, py, 620, ph};
    c.draw_parchment_panel(p, "NEW ENDLESS GAME SETUP");

    auto& ep = st.endless_params;
    if (show_preview) {
        const Rect prev_r{p.right() + 16, p.y, preview_w, p.h};
        draw_world_preview_panel(c, prev_r, ep);
    }

    int y = p.y + (compact ? 38 : 46);
    const int x = p.x + 28;
    const int rw = p.w - 56;
    const int rh = compact ? 22 : 26;
    const int step = compact ? 28 : 33;
    const int extra_gap = compact ? 2 : 4;

    if (st.sp_setup_rules) {
        draw_sp_rules(c, ep, Rect{x, y + 8, rw, p.bottom() - y}, rh, in);
    } else {
        // Mandatory Player Banner Colour Picker (12 distinct banner colours)
        static constexpr const char* kBannerNamesEn[12] = {"Blue",   "Red",    "Yellow", "Teal",
                                                           "Orange", "Green",  "Purple", "White",
                                                           "Crimson","Indigo", "Gold",   "Coral"};
        static constexpr const char* kBannerNamesDe[12] = {"Blau",   "Rot",    "Gelb",   "T\xC3\xBCrkis",
                                                           "Orange", "Gr\xC3\xBCn", "Violett", "Wei\xC3\x9F",
                                                           "Karmin", "Indigo", "Gold",   "Koralle"};
        const auto& kBannerNames = is_german() ? kBannerNamesDe : kBannerNamesEn;
        constexpr std::uint8_t kNumCols = static_cast<std::uint8_t>(theme::kPlayerColors.size());
        const std::string col_hdr =
            st.sp_player_colour
                ? (std::string(is_german() ? "Wappenfarbe: " : "Banner Colour: ") +
                   kBannerNames[*st.sp_player_colour % kNumCols])
                : std::string(tr("Banner Colour (Required):"));
        c.draw_text(x, y + 6, col_hdr, st.sp_player_colour ? theme::kInk : theme::kAccentRed);
        const int sw_x0 = x + 236;
        for (std::uint8_t ci = 0; ci < kNumCols; ++ci) {
            const Rect sr{sw_x0 + static_cast<int>(ci) * 26, y + 2, 22, 24};
            const bool sel = (st.sp_player_colour.has_value() && *st.sp_player_colour == ci);
            const bool hov = sr.contains(in.mouse_x, in.mouse_y);
            c.fill_rect(sr, theme::kPlayerColors[ci]);
            c.stroke_rect(sr, sel ? theme::kGoldBright : (hov ? theme::kCreamText : theme::kTimberDark),
                          sel ? 3 : 1);
            if (sel) {
                c.draw_text_centered(sr, "*", ci == 2 || ci == 7 ? theme::kInk : theme::kCreamText);
            }
            if (hov && in.mouse_clicked) {
                st.sp_player_colour = ci;
            }
        }
        y += step + extra_gap;

        const std::string parties =
            std::to_string(ep.player_count) +
            (is_german() ? " Spieler (1 Mensch + " : " Players (1 Human + ") +
            std::to_string(ep.player_count > 0 ? ep.player_count - 1 : 0) +
            (is_german() ? " KI)" : " AI)");
        if (const int d = c.stepper_row(Rect{x, y, rw, rh}, "Total Parties (1-12):", parties, in);
            d != 0) {
            const std::uint32_t most = sim::kMaxEndlessPlayers;
            ep.player_count = d > 0 ? ep.player_count % most + 1u
                                    : (ep.player_count > 1u ? ep.player_count - 1u : most);
            ep.human_count = 1;
        }
        y += step;
        // A row with "<" and ">" through the first `count` values of an enum, around at both ends.
        const auto choice = [&]<class E>(const char* label, const char* name, E& value, int count) {
            const int d = c.stepper_row(Rect{x, y, rw, rh}, label, name, in);
            value = static_cast<E>((static_cast<int>(value) + d + count) % count);
            y += step;
        };
        choice("World Size:", map_size_name(ep.map_size), ep.map_size, 4);
        choice("Island Size:", island_size_name(ep.island_size), ep.island_size, 4);
        choice("Island Density:", island_density_name(ep.island_density), ep.island_density, 3);
        choice("Resources:", resources_name(ep.resources), ep.resources, 3);
        choice("Fleet Start Mode:", start_mode_name(ep.start_mode), ep.start_mode, 2);
        choice("Pirates:", pirates_name(ep.pirates), ep.pirates, 3);
        static constexpr std::array<std::int64_t, 3> kTreasuries{20000, 40000, 80000};
        if (const int d = c.stepper_row(Rect{x, y, rw, rh}, "Starting Treasury:",
                                        format_gold(ep.starting_gold) + " Gold", in);
            d != 0) {
            const int at = ep.starting_gold < 40000 ? 0 : (ep.starting_gold < 80000 ? 1 : 2);
            ep.starting_gold = kTreasuries[static_cast<std::size_t>((at + d + 3) % 3)];
        }
        y += step;
        if (c.cycle_button(Rect{x, y, rw, rh}, "World Seed:",
                           std::to_string(ep.seed) +
                               (is_german() ? "  (Klick f. Zufall)" : "  (Click to Randomize)"),
                           in)) {
            ep.seed = static_cast<std::uint32_t>((ep.seed * 1664525u + 1013904223u) ^
                                                 static_cast<std::uint32_t>(now_ms));
        }
        y += step + extra_gap;
        const int right_col_x = x + rw / 2 + 4;
        const int right_col_w = rw - (rw / 2 + 4);
        c.checkbox(Rect{x, y, rw / 2 - 4, rh}, "Enhanced Gameplay Mode", ep.enhanced_rules, in);
        bool enh_water = (st.graphics.water_style == render::WaterStyle::Enhanced);
        if (c.checkbox(Rect{right_col_x, y, right_col_w, rh}, "Enhanced Water Graphics", enh_water,
                       in)) {
            st.graphics.water_style =
                enh_water ? render::WaterStyle::Enhanced : render::WaterStyle::Original;
            out.actions.push_back(ActApplyGraphics{st.graphics});
        }
        y += step + extra_gap;
        c.draw_text(x, y + (rh - 14) / 2, tr("AI:"), theme::kInk);
        if (c.button(Rect{x + 36, y + 2, 148, rh - 4},
                     ep.ai_mode != 0u ? "Improved" : "Classic", in)) {
            ep.ai_mode = ep.ai_mode != 0u ? 0u : 1u;
        }
        if (ep.ai_mode != 0u) {
            c.checkbox(Rect{right_col_x, y, right_col_w, rh}, "AI Gold Bonus (Subsidy)",
                       ep.ai_subsidy, in);
        }
        y += step + extra_gap;
        c.checkbox(Rect{x, y, rw / 2 - 4, rh}, "Any-Side Road Access", ep.any_side_road_access, in);
        c.checkbox(Rect{right_col_x, y, right_col_w, rh},
                   is_german() ? "Sandbox-Modus (10M Gold + 5k)" : "Sandbox Mode (10M Gold + 5k)",
                   ep.sandbox_mode, in);
        y += step + extra_gap;
        c.checkbox(Rect{x, y, rw, rh}, "Allow La Golondrina construction", ep.allow_golondrina, in);
        c.draw_text(x + 28, y + rh, tr("Fast, lightly armed trader for long routes."), theme::kInkMuted);
        y += rh + (compact ? 16 : 20);
        if (const int d = c.stepper_row(Rect{x, y, rw, rh}, "Wildlife Density:",
                                        wildlife_density_name(ep.wildlife_density), in);
            d != 0) {
            ep.wildlife_density = static_cast<std::uint8_t>((ep.wildlife_density + 4 + d) % 4);
        }
    }

    const int fy = p.bottom() - (compact ? 42 : 50);
    const int fbh = compact ? 30 : 36;
    if (c.button(Rect{x, fy, 150, fbh}, "< Back", in)) {
        st.screen = AppScreen::MainMenu;
    }
    if (c.button(Rect{x + 158, fy, 166, fbh}, st.sp_setup_rules ? "World & Map" : "More Rules...",
                 in, true, theme::kAccentBlue)) {
        st.sp_setup_rules = !st.sp_setup_rules;
    }
    const bool colour_ready = st.sp_player_colour.has_value();
    if (c.button(Rect{p.right() - 260, fy, 232, fbh},
                 colour_ready ? "Set Sail! (Start)" : "Select Banner Colour First", in,
                 colour_ready, colour_ready ? theme::kAccentGreen : theme::kButtonNorm)) {
        ep.human_count = 1;
        ep.seat_is_ai.assign(ep.player_count, 1u);
        ep.seat_is_ai[0] = 0u;
        ep.seat_colours.clear();
        const std::uint8_t chosen =
            static_cast<std::uint8_t>(*st.sp_player_colour % theme::kPlayerColors.size());
        ep.seat_colours.push_back(chosen);
        for (std::uint8_t ci = 0;
             ci < theme::kPlayerColors.size() && ep.seat_colours.size() < ep.player_count; ++ci) {
            if (ci != chosen) {
                ep.seat_colours.push_back(ci);
            }
        }
        ep.seat_names.clear();
        ep.seat_names.push_back(st.mp_player_name.empty() ? "Governor" : st.mp_player_name);
        out.actions.push_back(ActStartEndless{ep});
    }
}

/// Scrolls a list of `count` rows by wheel, by dragging the rows and by its bar. Returns the width
/// the bar takes from the rows, 0 when all of them fit.
int list_scroll(UiCanvas& c, const UiInput& in, Rect list, int row_h, int count, int& scroll,
                std::optional<ListGrab>& grab) {
    const int visible = std::max(1, list.h / row_h);
    const int max_scroll = std::max(0, count - visible);
    constexpr int kBarW = 26;
    const Rect bar{list.right() - kBarW + 4, list.y, kBarW - 4, list.h};
    if (!in.mouse_down || max_scroll == 0) {
        grab.reset();
    }
    if (max_scroll > 0) {
        const int thumb_h = std::max(28, bar.h * visible / count);
        const int travel = std::max(1, bar.h - thumb_h);
        if (list.contains(in.mouse_x, in.mouse_y)) {
            scroll -= in.wheel_y;
            if (in.mouse_clicked && in.mouse_down) {
                grab = {in.mouse_y, scroll, bar.contains(in.mouse_x, in.mouse_y)};
            }
        }
        if (grab && grab->bar) {
            scroll = ((in.mouse_y - bar.y - thumb_h / 2) * max_scroll + travel / 2) / travel;
        } else if (grab) {
            scroll = grab->scroll + (grab->y - in.mouse_y) / row_h;
        }
        scroll = std::clamp(scroll, 0, max_scroll);
        c.fill_rect(bar, theme::kParchmentDark);
        c.stroke_rect(bar, theme::kTimberLight, 1);
        c.fill_rect(Rect{bar.x + 2, bar.y + travel * scroll / max_scroll, bar.w - 4, thumb_h},
                    theme::kButtonHover);
        return kBarW;
    }
    scroll = 0;
    return 0;
}

int save_list_scroll(UiCanvas& c, UiState& st, const UiInput& in, Rect list, int row_h) {
    return list_scroll(c, in, list, row_h, static_cast<int>(st.saves.size()), st.save_scroll,
                       st.save_grab);
}

/// A mission of the campaign: its files are "S01_01_01" and on.
bool is_mission(const formats::ScenarioEntry& s) {
    return s.category.find("Kampagne") != std::string::npos && s.name.size() == 9 &&
           s.name.compare(0, 1, "S") == 0 && s.name[3] == '_' && s.name[6] == '_';
}

/// The tabs of the list of scenarios.
constexpr std::array<const char*, 5> kScenarioTabs = {"Campaign", "Scenarios", "Endless Maps",
                                                      "Tutorial", "Multiplayer"};
int scenario_tab_of(const formats::ScenarioEntry& s) {
    return is_mission(s)                                        ? 0
           : s.multiplayer                                      ? 4
           : s.category.find("Tutorial") != std::string::npos ? 3
           : s.endless                                          ? 2
                                                                : 1;
}
/// "3.  Helter-Skelter": the name the map gives itself, else its file's.
std::string scenario_label(const formats::ScenarioEntry& s) {
    const auto& name = s.title.empty() ? s.name : s.title;
    return is_mission(s) ? std::to_string((s.name[4] - '0') * 10 + s.name[5] - '0') + ".  " + name
                         : name;
}

} // namespace

std::optional<std::size_t> UiState::next_mission(std::string_view after) const {
    bool passed = after.empty();
    for (std::size_t i = 0; i < scenarios.size(); ++i) {
        const auto& s = scenarios[i];
        if (!is_mission(s))
            continue;
        if (passed && (!after.empty() || std::find(campaign_won.begin(), campaign_won.end(),
                                                   s.name) == campaign_won.end()))
            return i;
        passed = passed || s.name == after;
    }
    return std::nullopt;
}

namespace {
ActStartScenario start_scenario(const UiState& st, std::size_t idx) {
    return ActStartScenario{st.scenarios[idx].path,       st.scenario_enhanced_rules,
                            st.scenario_ai_mode,          st.scenario_ai_subsidy,
                            st.scenario_allow_golondrina, st.graphics.wildlife_density};
}

void render_scenario_browser(UiCanvas& c, UiState& st, const GameHudView& game, const UiInput& in,
                             std::uint64_t now_ms, UiRenderResult& out) {
    draw_maritime_backdrop(c, now_ms, game.edition_label);
    const int cx = c.width() / 2;
    const int cy = c.height() / 2;
    const Rect p{cx - 350, std::max(24, cy - 270), 700, 540};
    c.draw_parchment_panel(p, "SCENARIOS & HISTORY EDITION MAPS");

    // One tab for each kind there is.
    std::array<int, kScenarioTabs.size()> counts{};
    for (const auto& s : st.scenarios) {
        ++counts[static_cast<std::size_t>(scenario_tab_of(s))];
    }
    const auto tabs = std::count_if(counts.begin(), counts.end(), [](int n) { return n > 0; });
    const auto next = st.next_mission();
    const auto open_tab = [&](int tab) {
        st.scenario_tab = tab;
        st.scenario_grab.reset();
        const auto first = std::find_if(st.scenarios.begin(), st.scenarios.end(), [&](const auto& s) {
            return scenario_tab_of(s) == tab;
        });
        st.scenario_selected = tab == 0 && next ? static_cast<int>(*next)
                                                : static_cast<int>(first - st.scenarios.begin());
        // The next mission stands in view (list_scroll keeps this within the list).
        const auto above = std::count_if(st.scenarios.begin(),
                                         st.scenarios.begin() + st.scenario_selected,
                                         [&](const auto& s) { return scenario_tab_of(s) == tab; });
        st.scenario_scroll = std::max(0, static_cast<int>(above) - 4);
    };
    if (tabs > 0 && (st.scenario_tab < 0 || counts[static_cast<std::size_t>(st.scenario_tab)] == 0)) {
        open_tab(static_cast<int>(
            std::find_if(counts.begin(), counts.end(), [](int n) { return n > 0; }) -
            counts.begin()));
    }
    const int tabs_h = tabs > 1 ? 34 : 0;
    if (tabs > 1) {
        const int tab_w = (p.w - 48) / static_cast<int>(tabs);
        int tx = p.x + 24;
        for (int tab = 0; tab < static_cast<int>(counts.size()); ++tab) {
            const auto t = static_cast<std::size_t>(tab);
            if (counts[t] == 0) {
                continue;
            }
            if (c.button(Rect{tx, p.y + 50, tab_w - 4, 30}, kScenarioTabs[t], in, true,
                         tab == st.scenario_tab ? theme::kAccentBlue : theme::kButtonNorm)) {
                open_tab(tab);
            }
            tx += tab_w;
        }
    }
    std::vector<int> shown; // the entries of the tab
    for (std::size_t i = 0; i < st.scenarios.size(); ++i) {
        if (scenario_tab_of(st.scenarios[i]) == st.scenario_tab) {
            shown.push_back(static_cast<int>(i));
        }
    }
    const bool campaign = st.scenario_tab == 0 && !shown.empty();
    const Rect list_box{p.x + 24, p.y + 52 + tabs_h, p.w - 48, (campaign ? 336 : 376) - tabs_h};
    c.fill_rect(list_box, theme::kParchmentDeep);
    c.stroke_rect(list_box, theme::kTimberLight, 1);

    const int visible_rows = list_box.h / 28;
    const Rect rows{list_box.x + 2, list_box.y + 2, list_box.w - 4, visible_rows * 28};
    const auto held = st.scenario_grab;
    const int bar_w = list_scroll(c, in, rows, 28, static_cast<int>(shown.size()),
                                  st.scenario_scroll, st.scenario_grab);
    // A row is chosen when the finger leaves it without having scrolled, so that dragging the list
    // chooses nothing. A tap within one frame, or in a list that fits, counts at once.
    std::optional<int> tapped_y;
    if (in.mouse_clicked && !st.scenario_grab) {
        tapped_y = in.mouse_y;
    } else if (held && !held->bar && !in.mouse_down && held->scroll == st.scenario_scroll) {
        tapped_y = held->y;
    }

    const auto starts = [&](int idx) {
        const auto i = static_cast<std::size_t>(idx);
        return i >= st.scenario_errors.size() || st.scenario_errors[i].empty();
    };
    const auto start = [&](std::size_t idx) {
        out.actions.push_back(start_scenario(st, idx));
    };
    if (campaign) {
        const auto label = next ? std::string(tr("Continue campaign")) + ":  " + scenario_label(st.scenarios[*next])
                                : std::string(tr("Campaign completed"));
        if (c.button(Rect{p.x + 24, list_box.bottom() + 6, p.w - 48, 32}, label, in,
                     next && starts(static_cast<int>(*next)), theme::kAccentGreen)) {
            start(*next);
        }
    }
    const int options_y = list_box.bottom() + (campaign ? 50 : 10);
    if (st.scenarios.empty()) {
        c.draw_text_centered(list_box, "No .sze scenarios found in game directory.", theme::kInkMuted);
    } else {
        for (int i = 0; i < visible_rows; ++i) {
            if (st.scenario_scroll + i >= static_cast<int>(shown.size())) {
                break;
            }
            const int idx = shown[static_cast<std::size_t>(st.scenario_scroll + i)];
            const auto& sc = st.scenarios[static_cast<std::size_t>(idx)];
            const Rect row{rows.x, rows.y + i * 28, rows.w - bar_w, 26};
            if (tapped_y && row.contains(held ? row.x : in.mouse_x, *tapped_y)) {
                st.scenario_selected = idx;
            }
            const bool sel = (idx == st.scenario_selected);
            const bool hov = row.contains(in.mouse_x, in.mouse_y);
            if (sel) {
                c.fill_rect(row, theme::kTimberMid);
            } else if (hov) {
                c.fill_rect(row, Color{198, 178, 138, 255});
            }
            const std::string label = scenario_label(sc);
            const Color ink = !starts(idx) ? (sel ? theme::kParchmentDark : theme::kInkMuted)
                                           : (sel ? theme::kGoldBright : theme::kInk);
            c.draw_text(row.x + 10, row.y + 6, label, ink, 1, sel);
            const bool won = is_mission(sc) && std::find(st.campaign_won.begin(), st.campaign_won.end(),
                                                         sc.name) != st.campaign_won.end();
            const auto mark = !starts(idx)                                     ? tr("not playable yet")
                              : won                                            ? tr("won")
                              : next && *next == static_cast<std::size_t>(idx) ? tr("next")
                                                                               : std::string_view{};
            if (!mark.empty()) {
                c.draw_text(row.right() - 10 - c.measure_text(mark), row.y + 6, mark,
                            won && !sel ? theme::kAccentGreen : ink);
            }
        }
    }

    c.checkbox(Rect{p.x + 24, options_y, 290, 28},
               "Enable Enhanced Rules", st.scenario_enhanced_rules, in);
    if (st.scenario_enhanced_rules) {
        if (c.cycle_button(Rect{p.x + 324, options_y, 170, 28}, "AI:",
                           st.scenario_ai_mode != 0u ? "Improved" : "Classic", in)) {
            st.scenario_ai_mode = st.scenario_ai_mode != 0u ? 0u : 1u;
        }
        if (st.scenario_ai_mode != 0u) {
            c.checkbox(Rect{p.x + 502, options_y, 114, 28}, "AI Bonus",
                       st.scenario_ai_subsidy, in);
        }
    }

    const int fy = p.bottom() - 52;
    if (c.button(Rect{p.x + 24, fy, 140, 36}, "< Back", in)) {
        st.screen = AppScreen::MainMenu;
    }
    c.checkbox(Rect{p.x + 185, fy + 4, 280, 28}, "Allow La Golondrina",
               st.scenario_allow_golondrina, in);
    const bool has_sel =
        st.scenario_selected >= 0 &&
        st.scenario_selected < static_cast<int>(st.scenarios.size()) &&
        starts(st.scenario_selected);
    if (c.button(Rect{p.right() - 224, fy, 200, 36}, "Play Scenario", in, has_sel,
                 theme::kAccentGreen)) {
        start(static_cast<std::size_t>(st.scenario_selected));
    }
}

void render_load_screen(UiCanvas& c, UiState& st, const GameHudView& game, const UiInput& in,
                        std::uint64_t now_ms, UiRenderResult& out) {
    draw_maritime_backdrop(c, now_ms, game.edition_label);
    const int cx = c.width() / 2;
    const int cy = c.height() / 2;
    const Rect p{cx - 320, std::max(24, cy - 250), 640, 500};
    c.draw_parchment_panel(p, "LOAD SAVED GAME");

    const Rect list_box{p.x + 24, p.y + 52, p.w - 48, 368};
    c.fill_rect(list_box, theme::kParchmentDeep);
    c.stroke_rect(list_box, theme::kTimberLight, 1);

    if (st.saves.empty()) {
        c.draw_text_centered(list_box, "No saved games in saves/ folder yet.", theme::kInkMuted);
    } else {
        constexpr int kRowH = 38;
        const Rect rows{list_box.x + 8, list_box.y + 8, list_box.w - 16, 9 * kRowH};
        const int bar_w = save_list_scroll(c, st, in, rows, kRowH);
        int y = rows.y;
        for (std::size_t i = static_cast<std::size_t>(st.save_scroll);
             i < st.saves.size() && y + 34 < list_box.bottom(); ++i) {
            const auto& s = st.saves[i];
            const Rect row{rows.x, y, rows.w - bar_w, 32};
            c.fill_rect(row, theme::kParchment);
            c.stroke_rect(row, theme::kTimberLight, 1);
            char info[128];
            std::snprintf(info, sizeof(info), "%s  (%llu KB)  %s", s.name.c_str(),
                          static_cast<unsigned long long>((s.bytes + 1023) / 1024),
                          s.modified_label.c_str());
            c.draw_text(row.x + 10, row.y + 9, info, theme::kInk);
            if (c.button(Rect{row.right() - 96, row.y + 3, 88, 26}, "Load", in, true,
                         theme::kAccentGreen)) {
                out.actions.push_back(ActLoadSave{s.path});
            }
            y += kRowH;
        }
    }

    if (c.button(Rect{p.x + 24, p.bottom() - 52, 140, 36}, "< Back", in)) {
        st.screen = AppScreen::MainMenu;
    }
}

void render_mp_home(UiCanvas& c, UiState& st, const GameHudView& game, const MpHudView& mp,
                    const UiInput& in, std::uint64_t now_ms, UiRenderResult& out) {
    draw_maritime_backdrop(c, now_ms, game.edition_label);
    const int cx = c.width() / 2;
    const int cy = c.height() / 2;
    const int pw = std::min(c.width() - 32, 860);
    const int ph = std::min(c.height() - 32, 600);
    const Rect p{cx - pw / 2, std::max(16, cy - ph / 2), pw, ph};
    c.draw_parchment_panel(p, "MULTIPLAYER  -  LAN & DIRECT IP (UDP LOCKSTEP)");

    const int x = p.x + 22;
    const int w = p.w - 44;
    int y = p.y + 46;

    // 1. Governor Profile & Network Port Bar
    const Rect prof_bar{x, y, w, 46};
    c.fill_rect(prof_bar, theme::kParchmentDeep);
    c.stroke_rect(prof_bar, theme::kTimberLight, 1);
    c.draw_text(prof_bar.x + 12, prof_bar.y + 16, tr("Governor Name:"), theme::kInk);
    const int name_x = prof_bar.x + 162;
    const bool mp_name_was_foc = st.mp_name_focused;
    if (c.text_field(Rect{name_x, prof_bar.y + 9, 218, 28}, st.mp_player_name, "Governor",
                     st.mp_name_focused, in, 24) ||
        (mp_name_was_foc && in.key_enter)) {
        if (in.key_enter) {
            st.mp_name_focused = false;
        }
        out.actions.push_back(ActSetPlayerName{st.mp_player_name});
    }
    const int port_lbl_x = name_x + 234;
    c.draw_text(port_lbl_x, prof_bar.y + 16, tr("UDP Port:"), theme::kInk);
    c.text_field(Rect{port_lbl_x + 86, prof_bar.y + 9, 82, 28}, st.mp_port_str, "15030",
                 st.mp_port_focused, in, 5);
    const char* net_badge = mp.phase == net::SessionPhase::Connecting
                                ? (is_german() ? "Verbinde..." : "Connecting...")
                            : mp.phase == net::SessionPhase::CatchingUp
                                ? (is_german() ? "Snapshot l\xC3\xA4" "dt..." : "Syncing JIP...")
                                : (is_german() ? "UDP Bereit" : "UDP Ready");
    const Color badge_col = (mp.phase == net::SessionPhase::Connecting ||
                             mp.phase == net::SessionPhase::CatchingUp)
                                ? theme::kAccentBlue
                                : theme::kAccentGreen;
    const Rect nbadge{prof_bar.right() - 144, prof_bar.y + 10, 132, 26};
    c.fill_rect(nbadge, Color{badge_col.r, badge_col.g, badge_col.b, 32});
    c.stroke_rect(nbadge, badge_col, 1);
    c.draw_text_centered(nbadge, net_badge, badge_col);

    // 2. Two Clear Side-by-Side Action Cards: Host New Match | Join Direct IP
    y = prof_bar.bottom() + 14;
    const int gap = 16;
    const int card_w = (w - gap) / 2;
    const int card_h = 152;
    const Rect host_card{x, y, card_w, card_h};
    const Rect join_card{x + card_w + gap, y, w - card_w - gap, card_h};

    // Left Card: Host a New Match (with quick bidirectional steppers for Seats & World Size)
    c.fill_rect(host_card, theme::kParchmentDeep);
    c.stroke_rect(host_card, theme::kTimberLight, 1);
    c.fill_rect(Rect{host_card.x + 1, host_card.y + 1, host_card.w - 2, 26}, theme::kTimberMid);
    c.draw_text(host_card.x + 12, host_card.y + 6, tr("HOST A NEW MATCH"), theme::kGoldBright);

    auto draw_home_stepper = [&](int ry, const char* label, const std::string& val,
                                 bool& dec, bool& inc) {
        c.draw_text(host_card.x + 12, ry + 7, tr(label), theme::kInk);
        const int ctl_w = 184;
        const int cx0 = host_card.right() - 12 - ctl_w;
        dec = c.button(Rect{cx0, ry, 28, 28}, "<", in);
        const Rect vbox{cx0 + 30, ry, ctl_w - 60, 28};
        c.fill_rect(vbox, theme::kParchment);
        c.stroke_rect(vbox, theme::kTimberLight, 1);
        c.draw_text_centered(vbox, val, theme::kInk);
        inc = c.button(Rect{vbox.right() + 2, ry, 28, 28}, ">", in);
    };

    bool dec_seats = false, inc_seats = false;
    draw_home_stepper(host_card.y + 36, "Seats (2-12):",
                      std::to_string(st.mp_host_max_players) +
                          (is_german() ? " Spieler" : " Players"),
                      dec_seats, inc_seats);
    if (dec_seats) {
        st.mp_host_max_players =
            st.mp_host_max_players > 2u
                ? static_cast<std::uint8_t>(st.mp_host_max_players - 1u)
                : static_cast<std::uint8_t>(net::kMaxLobbySeats);
    } else if (inc_seats) {
        st.mp_host_max_players =
            st.mp_host_max_players < net::kMaxLobbySeats
                ? static_cast<std::uint8_t>(st.mp_host_max_players + 1u)
                : 2u;
    }

    bool dec_map = false, inc_map = false;
    draw_home_stepper(host_card.y + 70, "World Size:",
                      std::string(tr(map_size_name(st.endless_params.map_size))), dec_map, inc_map);
    if (dec_map) {
        st.endless_params.map_size = static_cast<sim::GenMapSize>(
            (static_cast<int>(st.endless_params.map_size) + 3) % 4);
    } else if (inc_map) {
        st.endless_params.map_size = static_cast<sim::GenMapSize>(
            (static_cast<int>(st.endless_params.map_size) + 1) % 4);
    }

    if (c.button(Rect{host_card.x + 12, host_card.bottom() - 42, host_card.w - 24, 32},
                 "Host New Match", in, true, theme::kAccentGreen)) {
        net::LobbyConfig cfg;
        cfg.host_name = st.mp_player_name.empty() ? "Host" : st.mp_player_name;
        cfg.max_players = std::clamp<std::uint8_t>(
            st.mp_host_max_players, 2u, static_cast<std::uint8_t>(net::kMaxLobbySeats));
        cfg.map_seed = st.endless_params.seed;
        cfg.map_size = static_cast<std::uint8_t>(st.endless_params.map_size);
        cfg.island_size = static_cast<std::uint8_t>(st.endless_params.island_size);
        cfg.island_qty = static_cast<std::uint8_t>(st.endless_params.island_density);
        cfg.resources = static_cast<std::uint8_t>(st.endless_params.resources);
        cfg.start_mode = st.endless_params.start_mode == sim::GenStartMode::Together
                             ? net::StartMode::Together
                             : net::StartMode::Spread;
        cfg.pirates =
            static_cast<net::PirateLevel>(static_cast<std::uint8_t>(st.endless_params.pirates) % 3);
        cfg.starting_gold = st.endless_params.starting_gold;
        cfg.enhanced_rules = st.endless_params.enhanced_rules;
        cfg.allow_jip = true;
        cfg.any_side_road_access = st.endless_params.any_side_road_access;
        cfg.wildlife_density = st.graphics.wildlife_density;
        cfg.gameplay = st.endless_params.gameplay;
        cfg.choices = st.endless_params.choices;
        out.actions.push_back(ActHostMp{parse_port_or(st.mp_port_str, 15030), cfg.host_name, cfg});
    }

    // Right Card: Join by Direct IP
    c.fill_rect(join_card, theme::kParchmentDeep);
    c.stroke_rect(join_card, theme::kTimberLight, 1);
    c.fill_rect(Rect{join_card.x + 1, join_card.y + 1, join_card.w - 2, 26}, theme::kTimberMid);
    c.draw_text(join_card.x + 12, join_card.y + 6, tr("JOIN BY DIRECT IP"), theme::kGoldBright);

    c.draw_text(join_card.x + 12, join_card.y + 38, tr("Host IP / Address:"), theme::kInk);
    const bool ip_was_foc = st.mp_ip_focused;
    const int paste_w = 84;
    if (c.text_field(Rect{join_card.x + 12, join_card.y + 58, join_card.w - 24 - paste_w - 6, 28},
                     st.mp_join_ip, "e.g. 192.168.1.10 or 127.0.0.1", st.mp_ip_focused, in, 96)) {
        split_ip_and_port(st.mp_join_ip, st.mp_join_ip, st.mp_port_str);
    }
    if (c.button(Rect{join_card.right() - 12 - paste_w, join_card.y + 58, paste_w, 28}, "Paste",
                 in)) {
        out.actions.push_back(ActPasteIp{});
    }
    c.draw_text(join_card.x + 12, join_card.y + 92,
                is_german() ? "Nutzt den UDP-Port oben (Standard: 15030)"
                            : "Uses the UDP Port above (default: 15030)",
                theme::kInkMuted);
    const bool join_click =
        c.button(Rect{join_card.x + 12, join_card.bottom() - 42, join_card.w - 24, 32},
                 "Join Direct IP", in, true, theme::kAccentBlue);
    if (join_click || (ip_was_foc && in.key_enter && !st.mp_join_ip.empty())) {
        st.mp_ip_focused = false;
        split_ip_and_port(st.mp_join_ip, st.mp_join_ip, st.mp_port_str);
        out.actions.push_back(ActJoinMp{st.mp_join_ip, parse_port_or(st.mp_port_str, 15030),
                                        st.mp_player_name.empty() ? "Player" : st.mp_player_name});
    }

    // 3. Local Network (LAN) Discovery Card
    y = host_card.bottom() + 14;
    const int footer_top = p.bottom() - 56;
    const Rect lan_box{x, y, w, std::max(120, footer_top - y - 10)};
    c.fill_rect(lan_box, theme::kParchmentDeep);
    c.stroke_rect(lan_box, theme::kTimberLight, 1);
    c.fill_rect(Rect{lan_box.x + 1, lan_box.y + 1, lan_box.w - 2, 30}, theme::kTimberMid);
    c.draw_text(lan_box.x + 12, lan_box.y + 8, tr("LOCAL NETWORK (LAN) GAMES"), theme::kGoldBright);
    if (c.button(Rect{lan_box.right() - 186, lan_box.y + 4, 178, 24}, "Refresh LAN", in)) {
        out.actions.push_back(ActRefreshLan{});
    }

    // Structured LAN Column Headers (spaced for full IPv4:port + German Join button)
    const int hdr_y = lan_box.y + 36;
    const int col_host = lan_box.x + 16;
    const int col_map = lan_box.x + 168;
    const int col_seats = lan_box.x + 368;
    const int col_state = lan_box.x + 434;
    const int col_addr = lan_box.x + 536;
    c.draw_text(col_host, hdr_y, "HOST", theme::kInkMuted);
    c.draw_text(col_map, hdr_y, is_german() ? "KARTE" : "MAP", theme::kInkMuted);
    c.draw_text(col_seats, hdr_y, is_german() ? "SPIELER" : "SEATS", theme::kInkMuted);
    c.draw_text(col_state, hdr_y, is_german() ? "STATUS" : "STATE", theme::kInkMuted);
    c.draw_text(col_addr, hdr_y, is_german() ? "ADRESSE" : "ADDRESS", theme::kInkMuted);
    c.draw_divider(lan_box.x + 8, hdr_y + 17, lan_box.w - 16);

    if (mp.lan_games.empty()) {
        const Rect empty_r{lan_box.x + 8, hdr_y + 24, lan_box.w - 16,
                           std::max(32, lan_box.bottom() - hdr_y - 32)};
        c.draw_text_centered(
            empty_r,
            is_german()
                ? "Suche auf UDP 15031 nach LAN-Hosts... (oder oben Hosten / Direkt-IP)"
                : "Listening on UDP 15031 for LAN hosts... (or Host / Join Direct IP above)",
            theme::kInkMuted);
    } else {
        int ry = hdr_y + 24;
        const Color kLiveAmber{166, 92, 12, 255};
        for (const auto& g : mp.lan_games) {
            if (ry + 34 > lan_box.bottom() - 4) {
                break;
            }
            const Rect row{lan_box.x + 8, ry, lan_box.w - 16, 32};
            c.fill_rect(row, theme::kParchment);
            c.stroke_rect(row, theme::kTimberLight, 1);
            c.draw_text(col_host, row.y + 9, g.host_name.substr(0, 17), theme::kInk);
            c.draw_text(col_map, row.y + 9, g.map_name.substr(0, 23), theme::kInk);
            char pbuf[24];
            std::snprintf(pbuf, sizeof(pbuf), "%u / %u", g.current_players, g.max_players);
            c.draw_text(col_seats, row.y + 9, pbuf, theme::kInk);
            c.draw_text(col_state, row.y + 9,
                        g.in_progress ? (is_german() ? "L\xC3\x84UFT (JIP)" : "LIVE (JIP)")
                                      : "LOBBY",
                        g.in_progress ? kLiveAmber : theme::kAccentGreen);
            c.draw_text(col_addr, row.y + 9, g.host_endpoint.to_string(), theme::kInkMuted);
            if (c.button(Rect{row.right() - 104, row.y + 3, 96, 26}, "Join", in, true,
                         theme::kAccentBlue)) {
                out.actions.push_back(ActJoinMp{
                    g.host_endpoint.ip_string(), g.host_endpoint.port,
                    st.mp_player_name.empty() ? "Player" : st.mp_player_name});
            }
            ry += 36;
        }
    }

    // 4. Footer: Back + Live Status
    const int fy = p.bottom() - 48;
    if (c.button(Rect{x, fy, 140, 34}, "< Back", in)) {
        out.actions.push_back(ActLeaveMp{});
        st.screen = AppScreen::MainMenu;
    }
    if (!mp.last_error.empty()) {
        c.draw_text(x + 158, fy + 10, "Status: " + mp.last_error, theme::kAccentRed);
    } else if (mp.phase == net::SessionPhase::Connecting) {
        c.draw_text(x + 158, fy + 10,
                    is_german() ? "Verbinde zum Host..." : "Connecting to host...",
                    theme::kAccentBlue);
    } else if (mp.phase == net::SessionPhase::CatchingUp) {
        c.draw_text(x + 158, fy + 10,
                    is_german()
                        ? "Trete laufender Partie bei (lade Spielstand-Snapshot)..."
                        : "Joining match in progress (downloading authoritative snapshot)...",
                    theme::kAccentBlue);
    }
}

void render_mp_lobby(UiCanvas& c, UiState& st, const GameHudView& game, const MpHudView& mp,
                     const UiInput& in, std::uint64_t now_ms, UiRenderResult& out) {
    draw_maritime_backdrop(c, now_ms, game.edition_label);
    const int cx = c.width() / 2;
    const int cy = c.height() / 2;
    const bool show_preview = (c.width() >= 1290);
    const int prev_w = show_preview ? 320 : 0;
    const bool compact_lobby = (c.height() < 710);
    const int main_w = std::min(c.width() - (show_preview ? (prev_w + 38) : 24), 940);
    const int main_h = std::min(c.height() - (compact_lobby ? 48 : 24), 680);
    const int total_w = main_w + (show_preview ? (14 + prev_w) : 0);
    const int lobby_y =
        compact_lobby ? std::max(8, (c.height() - 30 - main_h) / 2) : std::max(10, cy - main_h / 2);
    const Rect p{cx - total_w / 2, lobby_y, main_w, main_h};
    const std::string ep_suffix =
        mp.local_endpoint_text.empty() ? std::string{} : ("  -  " + mp.local_endpoint_text);
    c.draw_parchment_panel(
        p, mp.is_host
               ? ((is_german() ? "MEHRSPIELER-LOBBY (HOST)" : "MULTIPLAYER LOBBY (HOST)") +
                  ep_suffix)
               : ((is_german() ? "MEHRSPIELER-LOBBY (VERBUNDEN)"
                               : "MULTIPLAYER LOBBY (CONNECTED)") +
                  ep_suffix));
    if (!mp.local_endpoint_text.empty() &&
        c.button(Rect{p.right() - 124, p.y + 8, 114, 24}, "Copy IP", in, true,
                 theme::kAccentBlue)) {
        out.actions.push_back(ActCopyClipboard{mp.local_endpoint_text});
    }

    net::LobbyConfig cfg = mp.config;
    const bool de = is_german();

    // Live World Preview Panel (right of lobby when viewport allows)
    if (show_preview) {
        sim::EndlessGenParams preview_ep;
        preview_ep.seed = cfg.map_seed;
        preview_ep.player_count =
            std::clamp<std::uint32_t>(cfg.max_players, 2u, sim::kMaxEndlessPlayers);
        preview_ep.map_size = static_cast<sim::GenMapSize>(cfg.map_size % 4u);
        preview_ep.island_size = static_cast<sim::GenIslandSize>(cfg.island_size % 4u);
        preview_ep.island_density = static_cast<sim::GenIslandDensity>(cfg.island_qty % 3u);
        preview_ep.resources = static_cast<sim::GenResources>(cfg.resources % 3u);
        preview_ep.start_mode = cfg.start_mode == net::StartMode::Together
                                    ? sim::GenStartMode::Together
                                    : sim::GenStartMode::Spread;
        preview_ep.pirates =
            static_cast<sim::GenPirates>(static_cast<std::uint8_t>(cfg.pirates) % 3u);
        draw_world_preview_panel(c, Rect{p.right() + 14, p.y, prev_w, p.h}, preview_ep);
    }

    // 1. Top At-a-Glance Match Summary Strip (always visible to BOTH Host and Clients!)
    const Rect sum_bar{p.x + 18, p.y + 42, p.w - 36, 28};
    c.fill_rect(sum_bar, theme::kTimberDark);
    c.stroke_rect(sum_bar, theme::kGoldBorder, 1);
    const std::string summary_txt =
        std::string(tr(map_size_name(static_cast<sim::GenMapSize>(cfg.map_size % 4u)))) +
        (de ? " Welt  |  Insel: " : " World  |  Islands: ") +
        std::string(tr(island_size_name(static_cast<sim::GenIslandSize>(cfg.island_size % 4u)))) +
        (de ? "  |  Piraten: " : "  |  Pirates: ") +
        std::string(tr(pirates_name(
            static_cast<sim::GenPirates>(static_cast<std::uint8_t>(cfg.pirates) % 3u)))) +
        "  |  " + format_gold(cfg.starting_gold) + "g  |  " +
        (cfg.enhanced_rules ? (de ? "Erweitert" : "Enhanced") : "Original") +
        (cfg.any_side_road_access
             ? (de ? "  |  Stra\xC3\x9F""en: Alle Seiten" : "  |  Any-Side Roads")
             : "") +
        (cfg.sandbox_mode ? "  |  Sandbox" : "");
    c.draw_text_centered(sum_bar, summary_txt, theme::kCreamText);

    const int cols_y = sum_bar.bottom() + 10;
    const int chat_h = 122;
    const int footer_h = 48;
    const int cols_h = std::max(260, p.bottom() - footer_h - chat_h - 14 - cols_y);
    const int col_gap = 14;
    const int left_w = (p.w - 36 - col_gap) / 2;
    const int right_w = p.w - 36 - col_gap - left_w;

    // 2. Left Column: Players & Seats Card
    const Rect left{p.x + 18, cols_y, left_w, cols_h};
    c.fill_rect(left, theme::kParchmentDeep);
    c.stroke_rect(left, theme::kTimberLight, 1);
    c.fill_rect(Rect{left.x + 1, left.y + 1, left.w - 2, 26}, theme::kTimberMid);

    std::size_t cnt_human = 0, cnt_ai = 0, cnt_open = 0, cnt_ready = 0;
    for (const auto& s : mp.seats) {
        if (s.kind == net::SeatKind::Human) {
            ++cnt_human;
            if (s.ready) ++cnt_ready;
        } else if (s.kind == net::SeatKind::Ai) {
            ++cnt_ai;
        } else {
            ++cnt_open;
        }
    }
    char seat_hdr[96];
    std::snprintf(seat_hdr, sizeof(seat_hdr),
                  de ? "SPIELER & PL\xC3\x84TZE  (%zu Mensch, %zu KI, %zu Offen)"
                     : "PLAYERS & SEATS  (%zu Human, %zu AI, %zu Open)",
                  cnt_human, cnt_ai, cnt_open);
    c.draw_text(left.x + 10, left.y + 6, seat_hdr, theme::kGoldBright);

    const int row_x0 = left.x + 8;
    const int row_w0 = left.w - 16;
    const int col_num_x = row_x0 + 6;
    const int col_sw_x = row_x0 + 32;
    const int col_name_x = row_x0 + 78;
    const int role_w = 122;
    const int status_w = 66;
    const int col_st_x = row_x0 + row_w0 - status_w - 6;
    const int col_role_x = col_st_x - role_w - 6;
    c.draw_text(col_num_x, left.y + 32, "#", theme::kInkMuted);
    c.draw_text(col_sw_x - 6, left.y + 32, de ? "FARBE" : "COL", theme::kInkMuted);
    c.draw_text(col_name_x, left.y + 32, "NAME", theme::kInkMuted);
    c.draw_text(col_role_x + 4, left.y + 32, de ? "ROLLE" : "ROLE", theme::kInkMuted);
    c.draw_text(col_st_x + 6, left.y + 32, "STATUS", theme::kInkMuted);
    c.draw_divider(left.x + 8, left.y + 48, left.w - 16);

    Rect local_swatch_rect{};
    std::uint8_t local_cur_colour = 0;
    UiInput hover_only;
    hover_only.mouse_x = in.mouse_x;
    hover_only.mouse_y = in.mouse_y;
    const UiInput base_in = st.mp_colour_picker_open ? hover_only : in;

    const int name_bar_h = 46;
    const int seats_avail_h = std::max(120, left.h - 54 - name_bar_h - 6);
    const std::size_t n_seats = std::min<std::size_t>(mp.seats.size(), net::kMaxLobbySeats);
    const int row_stride = n_seats > 0 ? std::clamp(seats_avail_h / static_cast<int>(n_seats), 22, 34) : 30;
    const int row_h = std::max(20, row_stride - 3);
    const int text_yoff = std::max(3, (row_h - 14) / 2);

    int ry = left.y + 52;
    const Color kWaitAmber{166, 92, 12, 255};
    for (std::size_t i = 0; i < n_seats; ++i) {
        const auto& s = mp.seats[i];
        const Rect row{row_x0, ry, row_w0, row_h};
        const bool is_me = (s.seat_index == mp.local_seat);
        c.fill_rect(row, is_me ? Color{245, 232, 198, 255} : theme::kParchment);
        c.stroke_rect(row, is_me ? theme::kGoldBorder : theme::kParchmentDeep, 1);

        c.draw_text(col_num_x, row.y + text_yoff, "#" + std::to_string(s.seat_index + 1),
                    is_me ? theme::kInk : theme::kInkMuted);

        const int sw_h = std::min(20, row_h - 4);
        const Rect sw{col_sw_x, row.y + (row_h - sw_h) / 2, 22, sw_h};
        c.fill_rect(sw, theme::kPlayerColors[s.colour % theme::kPlayerColors.size()]);
        c.stroke_rect(sw, is_me ? theme::kGoldBright : theme::kTimberDark, is_me ? 2 : 1);
        if (is_me) {
            local_swatch_rect = sw;
            local_cur_colour = static_cast<std::uint8_t>(s.colour % theme::kPlayerColors.size());
            if (!st.mp_colour_picker_open && sw.contains(in.mouse_x, in.mouse_y) &&
                in.mouse_clicked) {
                st.mp_colour_picker_open = true;
            }
        }

        const std::string disp_name =
            s.kind == net::SeatKind::Open
                ? std::string(de ? "(Offener Platz)" : "(Open Slot)")
                : s.name.substr(0, 15);
        c.draw_text(col_name_x, row.y + text_yoff, disp_name,
                    s.kind == net::SeatKind::Open ? theme::kInkMuted : theme::kInk);

        // Role button (Host toggles Open <-> AI Opponent cleanly on non-human seats)
        const Rect role_r{col_role_x, row.y + 1, role_w, row_h - 2};
        if (mp.is_host && s.seat_index != mp.local_seat && s.kind != net::SeatKind::Human) {
            if (c.button(role_r, seat_kind_name(s.kind), base_in)) {
                const net::SeatKind next =
                    (s.kind == net::SeatKind::Open) ? net::SeatKind::Ai : net::SeatKind::Open;
                out.actions.push_back(ActLobbySeatKind{s.seat_index, next});
            }
        } else {
            std::string role_lbl =
                s.kind == net::SeatKind::Human
                    ? (s.seat_index == 0 ? "Host" : std::string(tr("Human")))
                    : std::string(tr(seat_kind_name(s.kind)));
            if (s.kind == net::SeatKind::Human && s.ping_ms > 0u) {
                role_lbl += " " + std::to_string(s.ping_ms) + "ms";
            }
            c.draw_text(role_r.x + 4, row.y + text_yoff, role_lbl, theme::kInk);
        }

        // Status pill
        const Rect st_r{col_st_x, row.y + 2, status_w, row_h - 4};
        const char* status = s.kind == net::SeatKind::Human
                                 ? (s.ready ? (de ? "BEREIT" : "READY") : (de ? "WARTET" : "WAIT"))
                             : (s.kind == net::SeatKind::Ai ? "BOT" : "-");
        const Color scol = s.kind == net::SeatKind::Human
                               ? (s.ready ? theme::kAccentGreen : kWaitAmber)
                               : theme::kInkMuted;
        if (s.kind == net::SeatKind::Human) {
            c.fill_rect(st_r, Color{scol.r, scol.g, scol.b, 32});
            c.stroke_rect(st_r, scol, 1);
        }
        c.draw_text_centered(st_r, status, scol);
        ry += row_stride;
    }

    // Local Player Profile Footer inside Left Card (Name + Apply + Pick Colour button)
    if (!st.mp_lobby_name_focused) {
        if (mp.local_seat < mp.seats.size() && !mp.seats[mp.local_seat].name.empty()) {
            st.mp_lobby_name_draft = mp.seats[mp.local_seat].name;
        } else if (st.mp_lobby_name_draft.empty()) {
            st.mp_lobby_name_draft = st.mp_player_name;
        }
    }
    const int nby = left.bottom() - name_bar_h;
    c.draw_divider(left.x + 8, nby, left.w - 16);
    const int nry = nby + 10;
    const int btn_col_w = 120;
    const int btn_app_w = 112;
    const int fld_w = std::max(96, left.w - 20 - btn_col_w - btn_app_w - 12);
    const bool lnf_was = st.mp_lobby_name_focused;
    c.text_field(Rect{left.x + 10, nry, fld_w, 28}, st.mp_lobby_name_draft, "Governor",
                 st.mp_lobby_name_focused, base_in, 24);
    const bool apply_name = c.button(Rect{left.x + 10 + fld_w + 6, nry, btn_app_w, 28}, "Apply",
                                     base_in, true, theme::kAccentBlue);
    if ((apply_name || (lnf_was && in.key_enter)) && !st.mp_lobby_name_draft.empty()) {
        st.mp_lobby_name_focused = false;
        st.mp_player_name = st.mp_lobby_name_draft;
        out.actions.push_back(ActLobbyName{st.mp_lobby_name_draft});
        out.actions.push_back(ActSetPlayerName{st.mp_lobby_name_draft});
    }
    const Rect pick_col_btn{left.right() - 10 - btn_col_w, nry, btn_col_w, 28};
    if (c.button(pick_col_btn, "Pick Colour", base_in)) {
        st.mp_colour_picker_open = !st.mp_colour_picker_open;
    }

    // 3. Right Column: Categorized Match & World Settings Card (Intuitive Steppers & Toggles!)
    const Rect right{left.right() + col_gap, cols_y, right_w, cols_h};
    c.fill_rect(right, theme::kParchmentDeep);
    c.stroke_rect(right, theme::kTimberLight, 1);
    c.fill_rect(Rect{right.x + 1, right.y + 1, right.w - 2, 26}, theme::kTimberMid);
    c.draw_text(right.x + 12, right.y + 6, tr("MATCH & WORLD SETTINGS"), theme::kGoldBright);
    const std::string_view perm_badge = mp.is_host ? tr("HOST CONTROLS") : tr("VIEW ONLY");
    const Color perm_col = mp.is_host ? Color{162, 238, 174, 255} : theme::kCreamText;
    c.draw_text(right.right() - 12 - UiCanvas::measure_text(perm_badge), right.y + 6, perm_badge,
                perm_col);

    // Tabs: World & Map (0) | Rules & Gameplay (1) | More Rules (2)
    const int tab_y = right.y + 32;
    static constexpr std::array<const char*, 3> kTabs = {"World & Map", "Rules & Gameplay",
                                                         "More Rules"};
    const int tab_w = (right.w - 16) / 3;
    for (int i = 0; i < 3; ++i) {
        const auto tab = static_cast<std::uint8_t>(i);
        if (c.tab_button(Rect{right.x + 8 + i * tab_w, tab_y, tab_w - 2, 28},
                         kTabs[static_cast<std::size_t>(i)], st.mp_lobby_settings_tab == tab,
                         base_in)) {
            st.mp_lobby_settings_tab = tab;
        }
    }

    bool cfg_changed = false;
    const int sx = right.x + 12;
    const int sw = right.w - 24;
    const int body_y0 = tab_y + 36;
    const int body_avail = std::max(210, right.bottom() - body_y0 - 8);
    const int row_pitch = std::clamp(body_avail / 8, 24, 42);
    const int ctl_h = std::min(30, row_pitch - 6);
    const int ctl_w = std::min(206, sw / 2 + 12);

    auto draw_setting_stepper = [&](int row_i, const char* label, const std::string& val,
                                    bool enabled, bool& dec, bool& inc) {
        dec = false;
        inc = false;
        const int y0 = body_y0 + row_i * row_pitch;
        const Rect bg{sx, y0, sw, ctl_h + 2};
        c.fill_rect(bg, (row_i & 1) ? theme::kParchment : Color{234, 222, 194, 255});
        c.stroke_rect(bg, theme::kParchmentDeep, 1);
        c.draw_text(bg.x + 10, bg.y + (bg.h - 14) / 2, tr(label),
                    enabled ? theme::kInk : theme::kInkMuted);
        const int cx0 = bg.right() - 6 - ctl_w;
        if (mp.is_host && enabled) {
            dec = c.button(Rect{cx0, bg.y + 2, 28, bg.h - 4}, "<", base_in);
            const Rect vbox{cx0 + 30, bg.y + 2, ctl_w - 60, bg.h - 4};
            c.fill_rect(vbox, theme::kParchmentDeep);
            c.stroke_rect(vbox, theme::kTimberLight, 1);
            c.draw_text_centered(vbox, val, theme::kInk);
            inc = c.button(Rect{vbox.right() + 2, bg.y + 2, 28, bg.h - 4}, ">", base_in);
        } else {
            const Rect vbox{cx0, bg.y + 2, ctl_w, bg.h - 4};
            c.fill_rect(vbox, theme::kParchmentDeep);
            c.stroke_rect(vbox, theme::kTimberLight, 1);
            c.draw_text_centered(vbox, val, enabled ? theme::kInk : theme::kInkMuted);
        }
    };

    auto draw_setting_toggle = [&](int row_i, const char* label, bool& val, bool enabled) -> bool {
        const int y0 = body_y0 + row_i * row_pitch;
        const Rect bg{sx, y0, sw, ctl_h + 2};
        c.fill_rect(bg, (row_i & 1) ? theme::kParchment : Color{234, 222, 194, 255});
        c.stroke_rect(bg, theme::kParchmentDeep, 1);
        c.draw_text(bg.x + 10, bg.y + (bg.h - 14) / 2, tr(label),
                    enabled ? theme::kInk : theme::kInkMuted);
        const int pill_w = 104;
        const Rect pill{bg.right() - 6 - pill_w, bg.y + 2, pill_w, bg.h - 4};
        const char* state_lbl = val ? (de ? "AN" : "ON") : (de ? "AUS" : "OFF");
        const Color col = !enabled ? theme::kButtonNorm
                                   : (val ? theme::kAccentGreen : theme::kTimberMid);
        if (mp.is_host && enabled) {
            if (c.button(pill, state_lbl, base_in, true, col)) {
                val = !val;
                return true;
            }
        } else {
            c.fill_rect(pill, Color{col.r, col.g, col.b, 60});
            c.stroke_rect(pill, col, 1);
            c.draw_text_centered(pill, state_lbl, enabled ? theme::kInk : theme::kInkMuted);
        }
        return false;
    };

    if (st.mp_lobby_settings_tab == 0u) {
        // Tab 0: World & Map (7 clear bidirectional steppers + Randomize Seed)
        bool dec = false, inc = false;
        draw_setting_stepper(0, "Max Seats", std::to_string(cfg.max_players), true, dec, inc);
        if (dec) {
            cfg.max_players = cfg.max_players > 2u
                                  ? static_cast<std::uint8_t>(cfg.max_players - 1u)
                                  : static_cast<std::uint8_t>(net::kMaxLobbySeats);
            cfg_changed = true;
        } else if (inc) {
            cfg.max_players = cfg.max_players < net::kMaxLobbySeats
                                  ? static_cast<std::uint8_t>(cfg.max_players + 1u)
                                  : 2u;
            cfg_changed = true;
        }

        draw_setting_stepper(
            1, "World Size",
            std::string(tr(map_size_name(static_cast<sim::GenMapSize>(cfg.map_size % 4)))), true,
            dec, inc);
        if (dec || inc) {
            cfg.map_size = static_cast<std::uint8_t>((cfg.map_size + (inc ? 1 : 3)) % 4);
            cfg_changed = true;
        }

        draw_setting_stepper(
            2, "Island Size",
            std::string(tr(island_size_name(static_cast<sim::GenIslandSize>(cfg.island_size % 4)))),
            true, dec, inc);
        if (dec || inc) {
            cfg.island_size = static_cast<std::uint8_t>((cfg.island_size + (inc ? 1 : 3)) % 4);
            cfg_changed = true;
        }

        draw_setting_stepper(
            3, "Island Density",
            std::string(
                tr(island_density_name(static_cast<sim::GenIslandDensity>(cfg.island_qty % 3)))),
            true, dec, inc);
        if (dec || inc) {
            cfg.island_qty = static_cast<std::uint8_t>((cfg.island_qty + (inc ? 1 : 2)) % 3);
            cfg_changed = true;
        }

        draw_setting_stepper(
            4, "Resources",
            std::string(tr(resources_name(static_cast<sim::GenResources>(cfg.resources % 3)))),
            true, dec, inc);
        if (dec || inc) {
            cfg.resources = static_cast<std::uint8_t>((cfg.resources + (inc ? 1 : 2)) % 3);
            cfg_changed = true;
        }

        draw_setting_stepper(
            5, "Fleet Start",
            std::string(tr(start_mode_name(cfg.start_mode == net::StartMode::Together
                                               ? sim::GenStartMode::Together
                                               : sim::GenStartMode::Spread))),
            true, dec, inc);
        if (dec || inc) {
            cfg.start_mode = cfg.start_mode == net::StartMode::Spread ? net::StartMode::Together
                                                                      : net::StartMode::Spread;
            cfg_changed = true;
        }

        // Row 6: World Seed display + Randomize button
        const int y6 = body_y0 + 6 * row_pitch;
        const Rect bg6{sx, y6, sw, ctl_h + 2};
        c.fill_rect(bg6, Color{234, 222, 194, 255});
        c.stroke_rect(bg6, theme::kParchmentDeep, 1);
        c.draw_text(bg6.x + 10, bg6.y + (bg6.h - 14) / 2, tr("World Seed"), theme::kInk);
        const int cx0 = bg6.right() - 6 - ctl_w;
        if (mp.is_host) {
            const Rect sbox{cx0, bg6.y + 2, ctl_w - 76, bg6.h - 4};
            c.fill_rect(sbox, theme::kParchmentDeep);
            c.stroke_rect(sbox, theme::kTimberLight, 1);
            c.draw_text_centered(sbox, std::to_string(cfg.map_seed), theme::kInk);
            if (c.button(Rect{sbox.right() + 4, bg6.y + 2, 72, bg6.h - 4}, "Random", base_in,
                         true, theme::kAccentBlue)) {
                cfg.map_seed = static_cast<std::uint32_t>((cfg.map_seed * 1664525u + 1013904223u) ^
                                                          static_cast<std::uint32_t>(now_ms));
                cfg_changed = true;
            }
        } else {
            const Rect sbox{cx0, bg6.y + 2, ctl_w, bg6.h - 4};
            c.fill_rect(sbox, theme::kParchmentDeep);
            c.stroke_rect(sbox, theme::kTimberLight, 1);
            c.draw_text_centered(sbox, std::to_string(cfg.map_seed), theme::kInk);
        }

        // Row 7: Wildlife Density stepper matching Rows 0..5 (host-editable in lobby, read-only for clients)
        draw_setting_stepper(7, "Wildlife Density",
                             std::string(tr(wildlife_density_name(cfg.wildlife_density))), true,
                             dec, inc);
        if (dec || inc) {
            cfg.wildlife_density =
                static_cast<std::uint8_t>((cfg.wildlife_density + (inc ? 1u : 3u)) % 4u);
            cfg_changed = true;
        }
    } else if (st.mp_lobby_settings_tab == 2u) {
        auto& g = cfg.gameplay;
        bool dec = false, inc = false;
        draw_setting_stepper(
            0, "Fires", std::string(tr(cfg.enhanced_rules ? fire_level_name(g.fires) : "Off")),
            cfg.enhanced_rules, dec, inc);
        if (dec || inc) {
            g.fires = static_cast<std::uint8_t>((g.fires + (inc ? 1u : 3u)) % 4u);
            cfg_changed = true;
        }
        bool droughts = g.droughts != 0u;
        if (draw_setting_toggle(1, "Droughts", droughts, true)) {
            g.droughts = droughts ? 1u : 0u;
            cfg_changed = true;
        }
        draw_setting_stepper(2, "Demolition Refund", refund_name(g.demolish_refund), true, dec, inc);
        if (dec || inc) {
            g.demolish_refund = step_refund(g.demolish_refund, inc);
            cfg_changed = true;
        }
        auto& w = cfg.choices;
        draw_setting_stepper(3, "AI Difficulty", std::string(tr(ai_difficulty_name(w.ai_difficulty))),
                             cfg.enhanced_rules && cfg.ai_mode != 0u, dec, inc);
        if (dec || inc) {
            w.ai_difficulty = static_cast<std::uint8_t>((w.ai_difficulty + (inc ? 1u : 3u)) % 4u);
            cfg_changed = true;
        }
        draw_setting_stepper(4, "Market Prices at Start", std::string(tr(price_level_name(w.prices))),
                             true, dec, inc);
        if (dec || inc) {
            w.prices = static_cast<std::uint8_t>((w.prices + (inc ? 1u : 2u)) % 3u);
            cfg_changed = true;
        }
        bool endless_ore = w.endless_ore != 0u;
        if (draw_setting_toggle(5, "Endless Ore Deposits", endless_ore, true)) {
            w.endless_ore = endless_ore ? 1u : 0u;
            cfg_changed = true;
        }
    } else {
        // Tab 1: Rules & Gameplay
        bool dec = false, inc = false;
        draw_setting_stepper(
            0, "Pirates",
            std::string(tr(pirates_name(
                static_cast<sim::GenPirates>(static_cast<std::uint8_t>(cfg.pirates) % 3)))),
            true, dec, inc);
        if (dec || inc) {
            cfg.pirates = static_cast<net::PirateLevel>(
                (static_cast<std::uint8_t>(cfg.pirates) + (inc ? 1 : 2)) % 3);
            cfg_changed = true;
        }

        draw_setting_stepper(1, "Starting Treasury", format_gold(cfg.starting_gold) + "g", true,
                             dec, inc);
        if (dec || inc) {
            static constexpr std::array<std::int64_t, 4> kGolds{20000, 40000, 60000, 80000};
            std::size_t gi = 1;
            for (std::size_t k = 0; k < kGolds.size(); ++k) {
                if (cfg.starting_gold <= kGolds[k]) {
                    gi = k;
                    break;
                }
            }
            gi = (gi + (inc ? 1u : (kGolds.size() - 1u))) % kGolds.size();
            cfg.starting_gold = kGolds[gi];
            cfg_changed = true;
        }

        draw_setting_stepper(2, "Ruleset",
                             cfg.enhanced_rules ? (de ? "Erweitert" : "Enhanced") : "Original",
                             true, dec, inc);
        if (dec || inc) {
            cfg.enhanced_rules = !cfg.enhanced_rules;
            cfg_changed = true;
        }

        draw_setting_stepper(3, "AI Behaviour",
                             cfg.ai_mode != 0u ? (de ? "Verbessert" : "Improved")
                                               : (de ? "Klassisch" : "Classic"),
                             true, dec, inc);
        if (dec || inc) {
            cfg.ai_mode = cfg.ai_mode != 0u ? 0u : 1u;
            cfg_changed = true;
        }

        if (draw_setting_toggle(4, "AI Gold Bonus", cfg.ai_subsidy, cfg.ai_mode != 0u)) {
            cfg_changed = true;
        }
        if (draw_setting_toggle(5, "Any-Side Roads", cfg.any_side_road_access, true)) {
            cfg_changed = true;
        }

        // Row 6: Compact side-by-side JIP & Sandbox toggle pills
        const int y6 = body_y0 + 6 * row_pitch;
        const int left_hw = (sw - 8) / 2 + 8;
        const int right_hw = sw - 8 - left_hw;
        auto draw_half_toggle = [&](int hx, int hw, const char* lbl, bool& val) -> bool {
            const Rect bg{hx, y6, hw, ctl_h + 2};
            c.fill_rect(bg, Color{234, 222, 194, 255});
            c.stroke_rect(bg, theme::kParchmentDeep, 1);
            c.draw_text(bg.x + 8, bg.y + (bg.h - 14) / 2, tr(lbl), theme::kInk);
            const Rect pill{bg.right() - 50, bg.y + 2, 46, bg.h - 4};
            const char* sl = val ? (de ? "AN" : "ON") : (de ? "AUS" : "OFF");
            const Color col = val ? theme::kAccentGreen : theme::kTimberMid;
            if (mp.is_host) {
                if (c.button(pill, sl, base_in, true, col)) {
                    val = !val;
                    return true;
                }
            } else {
                c.fill_rect(pill, Color{col.r, col.g, col.b, 60});
                c.stroke_rect(pill, col, 1);
                c.draw_text_centered(pill, sl, theme::kInk);
            }
            return false;
        };
        if (draw_half_toggle(sx, left_hw, "Join-In-Progress", cfg.allow_jip)) {
            cfg_changed = true;
        }
        if (draw_half_toggle(sx + left_hw + 8, right_hw, "Sandbox Mode", cfg.sandbox_mode)) {
            cfg_changed = true;
        }
        if (draw_setting_toggle(7, "Allow La Golondrina", cfg.allow_golondrina, true)) {
            cfg_changed = true;
        }
    }

    if (mp.is_host && cfg_changed) {
        out.actions.push_back(ActLobbyConfig{cfg});
    }

    // 4. Bottom: Lobby Chat
    const Rect chat_box{p.x + 18, left.bottom() + 10, p.w - 36, chat_h};
    c.fill_rect(chat_box, theme::kChatBg);
    c.stroke_rect(chat_box, theme::kGoldBorder, 1);

    const std::size_t max_lines = 4;
    const std::size_t start_i =
        mp.chat_log.size() > max_lines ? mp.chat_log.size() - max_lines : 0;
    int cy_line = chat_box.y + 8;
    for (std::size_t i = start_i; i < mp.chat_log.size(); ++i) {
        const auto& m = mp.chat_log[i];
        c.draw_text(chat_box.x + 10, cy_line, m.sender_name + ": " + m.text,
                    chat_text_color(m.sender_seat), 1, true);
        cy_line += 19;
    }

    const Rect chat_in{chat_box.x + 6, chat_box.bottom() - 32, chat_box.w - 102, 26};
    c.text_field(chat_in, st.mp_chat_input,
                 de ? "Chatnachricht eingeben und Enter dr\xC3\xBC""cken..."
                    : "Type chat message and press Enter...",
                 st.mp_chat_focused, base_in, 120);
    const bool send_click =
        c.button(Rect{chat_in.right() + 6, chat_in.y, 84, 26}, "Send", base_in);
    if ((send_click || (st.mp_chat_focused && in.key_enter)) && !st.mp_chat_input.empty()) {
        out.actions.push_back(ActSendChat{st.mp_chat_input});
        st.mp_chat_input.clear();
    }

    // 5. Footer: Leave Lobby | Ready Status / Error | Launch Match / Mark Ready
    const int fy = p.bottom() - 44;
    if (c.button(Rect{p.x + 18, fy, 150, 34}, "Leave Lobby", base_in, true, theme::kAccentRed)) {
        out.actions.push_back(ActLeaveMp{});
        st.screen = AppScreen::MultiplayerHome;
    }

    if (!mp.last_error.empty()) {
        c.draw_text(p.x + 184, fy + 10, mp.last_error, theme::kAccentRed);
    } else {
        char rbuf[64];
        std::snprintf(rbuf, sizeof(rbuf),
                      de ? "%zu / %zu Spieler bereit" : "%zu / %zu Players Ready", cnt_ready,
                      cnt_human);
        c.draw_text_centered(Rect{p.x + 180, fy, p.w - 430, 34}, rbuf, theme::kInkMuted);
    }

    bool local_ready = false;
    if (mp.local_seat < mp.seats.size()) {
        local_ready = mp.seats[mp.local_seat].ready;
    }
    if (!mp.is_host) {
        if (c.button(Rect{p.right() - 270, fy, 252, 34},
                     local_ready ? "Ready! (Click to Unready)" : "Mark Ready", base_in, true,
                     local_ready ? Color{162, 110, 18, 255} : theme::kAccentGreen)) {
            out.actions.push_back(ActLobbyReady{!local_ready});
        }
    } else {
        const bool all_ready = (cnt_human > 0u && cnt_ready >= cnt_human);
        if (c.button(Rect{p.right() - 238, fy, 220, 34}, "Launch Match!", base_in, true,
                     all_ready ? theme::kAccentGreen : Color{138, 108, 44, 255})) {
            out.actions.push_back(ActLobbyStart{});
        }
    }

    // Floating Non-Colliding 12-Colour Picker Popup (rendered last so it floats cleanly above all)
    if (st.mp_colour_picker_open) {
        const int anchor_x = local_swatch_rect.w > 0 ? local_swatch_rect.x : pick_col_btn.x;
        const int anchor_y =
            local_swatch_rect.w > 0 ? (local_swatch_rect.bottom() + 4) : (pick_col_btn.y - 100);
        const Rect pop{std::clamp(anchor_x, p.x + 12, p.right() - 260),
                       std::clamp(anchor_y, p.y + 44, p.bottom() - 108), 248, 96};
        c.fill_rect(pop, theme::kParchment);
        c.stroke_rect(pop, theme::kGoldBright, 2);
        c.draw_text(pop.x + 8, pop.y + 6,
                    de ? "Freie Wappenfarbe w\xC3\xA4hlen (1-12):" : "Select Available Colour (1-12):",
                    theme::kInk);
        const bool clicked_inside = pop.contains(in.mouse_x, in.mouse_y);
        constexpr std::uint8_t kNumCols = static_cast<std::uint8_t>(theme::kPlayerColors.size());
        for (std::uint8_t ci = 0; ci < kNumCols; ++ci) {
            const int col = ci % 6;
            const int row_i = ci / 6;
            const Rect sr{pop.x + 12 + col * 38, pop.y + 26 + row_i * 32, 30, 26};
            bool taken = false;
            for (const auto& s : mp.seats) {
                if (s.seat_index != mp.local_seat && s.kind != net::SeatKind::Open &&
                    (s.colour % kNumCols) == ci) {
                    taken = true;
                    break;
                }
            }
            const bool is_cur = (ci == local_cur_colour);
            const bool hov = sr.contains(in.mouse_x, in.mouse_y);
            const Color fill = taken ? Color{static_cast<std::uint8_t>(theme::kPlayerColors[ci].r / 3),
                                             static_cast<std::uint8_t>(theme::kPlayerColors[ci].g / 3),
                                             static_cast<std::uint8_t>(theme::kPlayerColors[ci].b / 3),
                                             200}
                                     : theme::kPlayerColors[ci];
            c.fill_rect(sr, fill);
            c.stroke_rect(sr,
                          is_cur ? theme::kGoldBright
                                 : (hov && !taken ? theme::kCreamText : theme::kTimberDark),
                          is_cur ? 2 : 1);
            const Color fg = (ci == 2 || ci == 7) ? theme::kInk : theme::kCreamText;
            if (taken) {
                c.draw_text_centered(sr, "X", theme::kAccentRed);
            } else if (is_cur) {
                c.draw_text_centered(sr, "*", fg);
            } else {
                c.draw_text_centered(sr, std::to_string(ci + 1), fg);
            }
            if (!taken && hov && in.mouse_clicked) {
                out.actions.push_back(ActLobbyColour{ci});
                st.mp_colour_picker_open = false;
            }
        }
        if (in.mouse_clicked && !clicked_inside &&
            !local_swatch_rect.contains(in.mouse_x, in.mouse_y) &&
            !pick_col_btn.contains(in.mouse_x, in.mouse_y)) {
            st.mp_colour_picker_open = false;
        }
    }
}

Rect positioned_panel(const UiCanvas& c, const UiState& st, InGameOverlay overlay, Rect p) {
    const int max_x = std::max(0, c.width() - p.w);
    const int max_y = std::max(0, c.height() - p.h);
    if (const auto& pos = st.panel_positions[static_cast<std::size_t>(overlay)]) {
        p.x = std::clamp(pos->x, 0, max_x);
        p.y = std::clamp(pos->y, 0, max_y);
    } else if (overlay == InGameOverlay::KontorPanel && st.kontor_norm_pos.has_value()) {
        const float nx = std::clamp(st.kontor_norm_pos->first, 0.0f, 1.0f);
        const float ny = std::clamp(st.kontor_norm_pos->second, 0.0f, 1.0f);
        p.x = std::clamp(static_cast<int>(std::lround(nx * static_cast<float>(max_x))), 0, max_x);
        p.y = std::clamp(static_cast<int>(std::lround(ny * static_cast<float>(max_y))), 0, max_y);
    }
    return p;
}

Rect draggable_panel(const UiCanvas& c, UiState& st, const UiInput& in, Rect bounds) {
    const Rect p = positioned_panel(c, st, st.overlay, bounds);
    // Leave the close button at the right end of the wooden title bar clickable.
    const Rect title{p.x + 4, p.y + 4, p.w - 36, 34};
    if (in.mouse_clicked && in.mouse_down && title.contains(in.mouse_x, in.mouse_y)) {
        st.dragging_panel = st.overlay;
        st.panel_grab = {in.mouse_x - p.x, in.mouse_y - p.y};
    }
    if (st.dragging_panel == st.overlay) {
        st.panel_positions[static_cast<std::size_t>(st.overlay)] =
            UiState::PanelPosition{in.mouse_x - st.panel_grab.x, in.mouse_y - st.panel_grab.y};
        return positioned_panel(c, st, st.overlay, bounds);
    }
    return p;
}

void render_ingame_menu(UiCanvas& c, UiState& st, const GameHudView& game, const MpHudView& mp,
                        const UiInput& in, UiRenderResult& out) {
    const int W = c.width();
    const int H = c.height();
    const int mw = std::min(W - 40, 840);
    const int mh = std::min(H - 40, 560);
    const Rect p = draggable_panel(c, st, in, {(W - mw) / 2, (H - mh) / 2, mw, mh});
    // Use a tight drop shadow around the modal rather than a full-screen 3.69M-pixel CPU fill so
    // opening the In-Game Menu doesn't force full-framebuffer copy/hash/upload every frame.
    c.fill_rect(Rect{p.x - 10, p.y - 8, p.w + 20, p.h + 18}, Color{10, 8, 6, 155});
    const bool in_game = (st.screen == AppScreen::InGame);
    c.draw_parchment_panel(p, in_game ? "OPEN 1503  -  IN-GAME MENU" : "OPEN 1503  -  SETTINGS");

    // 6 clean top tabs (hide/disable Game & Save/Load when opened from Main Menu)
    static constexpr const char* kTabNames[6] = {"Game", "Save / Load", "Multiplayer",
                                                 "Water / Gfx", "Audio", "Controls"};
    if (!in_game &&
        (st.menu_tab == InGameMenuTab::Game || st.menu_tab == InGameMenuTab::SaveLoad)) {
        st.menu_tab = InGameMenuTab::GraphicsWater;
    }
    const int tab_y = p.y + 42;
    const int tab_w = (p.w - 28) / 6;
    for (int i = 0; i < 6; ++i) {
        const bool tab_ok = in_game || (i >= 2);
        const Rect tr_rect{p.x + 14 + i * tab_w, tab_y, tab_w - 2, 30};
        if (tab_ok) {
            if (c.tab_button(tr_rect, kTabNames[i], static_cast<int>(st.menu_tab) == i, in)) {
                st.menu_tab = static_cast<InGameMenuTab>(i);
            }
        } else {
            c.fill_rect(tr_rect, Color{48, 38, 28, 140});
            c.stroke_rect(tr_rect, theme::kTimberLight, 1);
            c.draw_text_centered(tr_rect, tr(kTabNames[i]), theme::kInkMuted);
        }
    }

    const Rect body{p.x + 20, tab_y + 38, p.w - 40, p.bottom() - (tab_y + 38) - 56};
    c.fill_rect(body, theme::kParchment);
    c.stroke_rect(body, theme::kTimberLight, 1);

    int y = body.y + 18;
    const int x = body.x + 22;
    const int bw = body.w - 44;

    switch (st.menu_tab) {
    case InGameMenuTab::Game: {
        const int cx = body.x + body.w / 2;
        const int btn_w = 320;
        const int bx = cx - btn_w / 2;
        if (st.screen == AppScreen::InGame) {
            if (c.button(Rect{bx, y, btn_w, 38}, "Resume Game (Esc)", in, true,
                         theme::kAccentGreen)) {
                st.overlay = InGameOverlay::None;
            }
            y += 48;
            if (c.button(Rect{bx, y, btn_w, 34}, "Quick Save (F10)", in)) {
                out.actions.push_back(ActQuickSave{});
                st.overlay = InGameOverlay::None;
            }
            y += 42;
            if (c.button(Rect{bx, y, btn_w, 34}, "Quick Load (F9)", in, !mp.active)) {
                out.actions.push_back(ActQuickLoad{});
                st.overlay = InGameOverlay::None;
            }
            y += 48;
            const int sx0 = cx - 280;
            c.draw_text(sx0, y + 6, tr("Speed:"), theme::kInk);
            const bool can_speed = (!mp.active || mp.is_host);
            if (c.button(Rect{sx0 + 58, y, 92, 28}, "Pause (P)", in, can_speed,
                         game.paused ? theme::kAccentAmber : theme::kButtonNorm)) {
                out.actions.push_back(ActSetPause{!game.paused});
            }
            if (c.button(Rect{sx0 + 156, y, 92, 28}, "100% (F5)", in, can_speed,
                         game.speed_percent == 100 ? theme::kAccentBlue : theme::kButtonNorm)) {
                out.actions.push_back(ActSetSpeed{100});
            }
            if (c.button(Rect{sx0 + 254, y, 92, 28}, "200% (F6)", in, can_speed,
                         game.speed_percent == 200 ? theme::kAccentBlue : theme::kButtonNorm)) {
                out.actions.push_back(ActSetSpeed{200});
            }
            if (c.button(Rect{sx0 + 352, y, 92, 28}, "400% (F7)", in, can_speed,
                         game.speed_percent == 400 ? theme::kAccentBlue : theme::kButtonNorm)) {
                out.actions.push_back(ActSetSpeed{400});
            }
            if (c.button(Rect{sx0 + 450, y, 96, 28}, "800% (F8)", in, can_speed && !mp.active,
                         game.speed_percent == 800 ? theme::kAccentBlue : theme::kButtonNorm)) {
                out.actions.push_back(ActSetSpeed{800});
            }
            y += 50;
            bool allow_golondrina = game.allow_golondrina;
            if (c.checkbox(Rect{bx, y, btn_w, 28}, "Allow La Golondrina construction",
                           allow_golondrina, mp.active && !mp.is_host ? UiInput{} : in)) {
                out.actions.push_back(ActSimCommand{sim::make_set_golondrina_cmd(allow_golondrina)});
            }
            if (mp.active && !mp.is_host) {
                c.draw_text(bx + btn_w + 8, y + 7, tr("Host only"), theme::kInkMuted);
            }
            y += 42;
            int menu_x = bx, menu_w = btn_w;
            if (!game.mission_lines.empty()) { // beside it: a small screen has no room for a row
                menu_w = (btn_w - 8) / 2;
                menu_x = bx + menu_w + 8;
                if (c.button(Rect{bx, y, menu_w, 34}, "Mission Goals (J)", in, true,
                             theme::kAccentBlue)) {
                    st.overlay = InGameOverlay::MissionPanel;
                    st.mission_scroll = 0;
                }
            }
            if (c.button(Rect{menu_x, y, menu_w, 34},
                         menu_x == bx ? "Return to Main Menu" : "Main Menu", in, true,
                         theme::kAccentAmber)) {
                out.actions.push_back(ActReturnToMainMenu{});
            }
            y += 44;
        }
        if (c.button(Rect{bx, y, btn_w, 36}, "Exit to Desktop", in, true, theme::kAccentRed)) {
            out.actions.push_back(ActQuit{});
        }
        break;
    }

    case InGameMenuTab::SaveLoad: {
        auto ci_eq = [](std::string_view a, std::string_view b) -> bool {
            if (a.size() != b.size()) {
                return false;
            }
            for (std::size_t i = 0; i < a.size(); ++i) {
                const auto ca = static_cast<unsigned char>(a[i]);
                const auto cb = static_cast<unsigned char>(b[i]);
                const unsigned char la = (ca >= 'A' && ca <= 'Z') ? static_cast<unsigned char>(ca + 32) : ca;
                const unsigned char lb = (cb >= 'A' && cb <= 'Z') ? static_cast<unsigned char>(cb + 32) : cb;
                if (la != lb) {
                    return false;
                }
            }
            return true;
        };
        c.draw_text(x, y + 6, tr("Save Slot Name:"), theme::kInk);
        c.text_field(Rect{x + 130, y, bw - 260, 28}, st.save_name_input, "Colony_1",
                     st.save_name_focused, in, 36);
        const std::string clean_slot = sanitize_save_slot_name(st.save_name_input);
        if (!st.save_overwrite_pending.empty() && !ci_eq(st.save_overwrite_pending, clean_slot)) {
            st.save_overwrite_pending.clear();
        }
        const bool save_enter =
            st.screen == AppScreen::InGame && !st.save_name_input.empty() && in.key_enter;
        const bool save_clicked =
            c.button(Rect{body.right() - 140, y - 1, 118, 30}, "Save Now", in,
                     st.screen == AppScreen::InGame && !st.save_name_input.empty(),
                     theme::kAccentGreen);
        if (save_clicked || save_enter) {
            bool collides = false;
            for (const auto& s : st.saves) {
                if (ci_eq(s.name, clean_slot)) {
                    collides = true;
                    break;
                }
            }
            if (collides) {
                st.save_overwrite_pending = clean_slot;
            } else {
                st.save_overwrite_pending.clear();
                st.save_name_focused = false;
                out.actions.push_back(ActSaveGame{clean_slot});
            }
        }
        y += 38;
        if (!st.save_overwrite_pending.empty()) {
            const Rect warn{x, y, bw, 32};
            c.fill_rect(warn, Color{92, 34, 24, 235});
            c.stroke_rect(warn, theme::kAccentAmber, 1);
            c.draw_text(warn.x + 8, warn.y + 9,
                        std::string(is_german() ? "\"" : "Overwrite \"") +
                            st.save_overwrite_pending +
                            (is_german() ? "\" \xC3\xBC""berschreiben?" : "\"?"),
                        theme::kGoldBright);
            if (c.button(Rect{warn.right() - 270, warn.y + 4, 156, 24}, "Confirm Overwrite", in,
                         st.screen == AppScreen::InGame, theme::kAccentRed)) {
                out.actions.push_back(ActSaveGame{st.save_overwrite_pending});
                st.save_overwrite_pending.clear();
            }
            if (c.button(Rect{warn.right() - 108, warn.y + 4, 102, 24}, "Cancel", in)) {
                st.save_overwrite_pending.clear();
            }
            y += 38;
        }
        c.draw_divider(x, y, bw);
        y += 12;
        c.draw_text(x, y, tr("Existing Saves (click row to select slot):"), theme::kInk);
        y += 22;
        if (st.saves.empty()) {
            c.draw_text(x, y + 12, tr("No saves found yet."), theme::kInkMuted);
        } else {
            const Rect list_r{x, y, bw, std::max(34, body.bottom() - 10 - y)};
            constexpr int kRowH = 34;
            const int bar_w = save_list_scroll(c, st, in, list_r, kRowH);
            c.set_clip(list_r);
            int ry = list_r.y;
            for (int si = st.save_scroll;
                 si < static_cast<int>(st.saves.size()) && ry + 30 <= list_r.bottom() + 2; ++si) {
                const auto& s = st.saves[static_cast<std::size_t>(si)];
                const Rect row{list_r.x, ry, list_r.w - bar_w, 30};
                const Rect load_btn{row.right() - 88, row.y + 3, 82, 24};
                const bool selected = ci_eq(s.name, clean_slot);
                const bool hovered =
                    row.contains(in.mouse_x, in.mouse_y) && !load_btn.contains(in.mouse_x, in.mouse_y);
                c.fill_rect(row, selected ? Color{244, 224, 172, 255}
                                          : (hovered ? Color{236, 224, 194, 255}
                                                     : theme::kParchmentDark));
                c.stroke_rect(row, selected ? theme::kAccentAmber : theme::kTimberLight, 1);
                char info[128];
                std::snprintf(info, sizeof(info), "%s  (%llu KB)  %s", s.name.c_str(),
                              static_cast<unsigned long long>((s.bytes + 1023) / 1024),
                              s.modified_label.c_str());
                c.draw_text(row.x + 8, row.y + 8, info, theme::kInk);
                if (c.button(load_btn, "Load", in, !mp.active, theme::kAccentBlue)) {
                    out.actions.push_back(ActLoadSave{s.path});
                    st.save_overwrite_pending.clear();
                    st.overlay = InGameOverlay::None;
                } else if (hovered && in.mouse_clicked) {
                    st.save_name_input = s.name;
                    st.save_overwrite_pending.clear();
                }
                ry += kRowH;
            }
            c.clear_clip();
        }
        break;
    }

    case InGameMenuTab::Multiplayer: {
        if (!mp.active) {
            c.draw_text(x, y, tr("Not currently in a multiplayer match."), theme::kInk);
            y += 28;
            c.draw_text(x, y,
                        tr("Return to the Main Menu -> Multiplayer to host or join a LAN/IP game."),
                        theme::kInkMuted);
            if (c.button(Rect{x, y + 36, 220, 34}, "Open Multiplayer Lobby", in, true,
                         theme::kAccentBlue)) {
                out.actions.push_back(ActReturnToMainMenu{});
                st.screen = AppScreen::MultiplayerHome;
                st.overlay = InGameOverlay::None;
            }
        } else {
            char hdr[160];
            std::snprintf(hdr, sizeof(hdr),
                          "Role: %s  |  Epoch: %u  |  Turn: %llu  |  Resyncs: %u  |  Migrations: %u",
                          mp.is_host ? "HOST" : "CLIENT", mp.epoch,
                          static_cast<unsigned long long>(mp.current_turn), mp.resync_count,
                          mp.host_migrations);
            c.draw_text(x, y, hdr, theme::kInk);
            y += 22;
            c.draw_text(x, y, "Endpoint: " + mp.local_endpoint_text, theme::kInkMuted);
            y += 24;
            c.draw_divider(x, y, bw);
            y += 10;
            for (const auto& s : mp.seats) {
                if (s.kind == net::SeatKind::Open) {
                    continue;
                }
                if (y + 26 > body.bottom() - 48) {
                    break;
                }
                c.fill_rect(Rect{x, y + 2, 16, 16},
                            theme::kPlayerColors[s.colour % theme::kPlayerColors.size()]);
                char row[160];
                const char* sync = s.ai_takeover ? "AI TAKEOVER"
                                   : (s.synced ? "SYNCED" : "RESYNCING");
                std::snprintf(row, sizeof(row), "Seat %u  %-16s  %s  Ping: %ums  [%s]",
                              s.seat_index + 1, s.name.c_str(),
                              s.kind == net::SeatKind::Ai ? "AI" : (s.connected ? "ONLINE" : "DROP"),
                              s.ping_ms, sync);
                c.draw_text(x + 24, y + 3, row, theme::kInk);
                y += 24;
            }
            if (c.button(Rect{x, body.bottom() - 42, 180, 32}, "Disconnect Match", in, true,
                         theme::kAccentRed)) {
                out.actions.push_back(ActLeaveMp{});
                out.actions.push_back(ActReturnToMainMenu{});
            }
        }
        break;
    }

    case InGameMenuTab::GraphicsWater: {
        bool changed = false;
        auto& g = st.graphics;
        bool enh = (g.water_style == render::WaterStyle::Enhanced);
        if (c.checkbox(Rect{x, y, bw, 28},
                       "Enhanced Water Graphics (Real-Time Waves, Breakers & Sun Sparkle)", enh,
                       in)) {
            g.water_style = enh ? render::WaterStyle::Enhanced : render::WaterStyle::Original;
            changed = true;
        }
        y += 32;
        if (c.checkbox(Rect{x, y, bw, 28}, "GPU Coastal Wave Simulation (Shallow-Water Solver)",
                       g.wave_simulation, in)) {
            changed = true;
        }
        y += 32;
        if (c.checkbox(Rect{x, y, bw, 28}, "Enhanced Flowing Rivers & Rapids", g.river_flow, in)) {
            changed = true;
        }
        y += 36;
        char gbuf[24];
        std::snprintf(gbuf, sizeof(gbuf), "%.2fx", g.river_gain);
        if (c.slider(Rect{x, y, bw, 28}, "River Flow Speed:", g.river_gain, 0.25f, 2.5f, in,
                     gbuf)) {
            changed = true;
        }
        y += 34;
        char ubuf[24];
        std::snprintf(ubuf, sizeof(ubuf), "%.2fx", std::min(g.ui_scale, st.max_ui_scale));
        if (c.slider(Rect{x, y, bw, 28}, "Interface Scale:", g.ui_scale, 1.0f, st.max_ui_scale, in,
                     ubuf)) {
            changed = true;
        }
        y += 34;
#ifdef __ANDROID__ // always fullscreen there
        if (c.checkbox(Rect{x, y, bw / 2, 28}, "Log Drawing Times", g.log_gpu_times, in)) {
            changed = true;
        }
#else
        if (c.checkbox(Rect{x, y, bw / 2, 28}, "Fullscreen Window", g.fullscreen, in)) {
            changed = true;
        }
#endif
        if (c.checkbox(Rect{x + bw / 2, y, bw / 2, 28}, "Show FPS & Telemetry", g.show_fps, in)) {
            changed = true;
        }
        y += 32;
        c.draw_divider(x, y, bw);
        y += 8;
        if (c.checkbox(Rect{x, y, bw, 28}, "Show Road Connection Markers on Buildings",
                       g.show_road_markers, in)) {
            changed = true;
        }
        y += 32;
        if (c.checkbox(Rect{x, y, bw, 28}, "Any-Side Building Road Access (Production Buildings)",
                       g.any_side_road_access, in)) {
            changed = true;
        }
        y += 36;
        if (c.cycle_button(Rect{x, y, bw / 2 - 12, 28}, "Language:",
                           st.language == UiLanguage::German ? "Deutsch" : "English", in)) {
            st.language = (st.language == UiLanguage::German) ? UiLanguage::English
                                                              : UiLanguage::German;
            set_active_language(st.language);
        }
        char perf[128];
        std::snprintf(perf, sizeof(perf),
                      is_german() ? "%s | %.0f FPS | Wasser: %s"
                                  : "%s | %.0f FPS | Water: %s",
                      game.gpu_active ? "WebGPU" : "CPU", game.fps,
                      game.enhanced_water_active ? (is_german() ? "Verbessert" : "Enhanced")
                                                 : "Original");
        const int perf_min_x = x + bw / 2 - 12;
        const int perf_w = UiCanvas::measure_text(perf);
        const int perf_x = std::max(perf_min_x, x + bw - perf_w - 6);
        c.set_clip(Rect{perf_min_x, y, bw - (bw / 2 - 12), 28});
        c.draw_text(perf_x, y + 7, perf, theme::kInkMuted);
        c.clear_clip();
        y += 34;
        if (c.checkbox(Rect{x, y, bw / 2, 28}, "Ragdoll Physics for Soldiers & Ships", g.ragdolls,
                       in)) {
            changed = true;
        }
        if (g.ragdolls &&
            c.checkbox(Rect{x + bw / 2, y, bw / 2, 28}, "Blood & Gore", g.blood, in)) {
            changed = true;
        }
        y += 32;
        if (in_game) {
            const std::string lbl = std::string(tr("Wildlife Density:"));
            const int split = std::clamp(UiCanvas::measure_text(lbl) + 12,
                                         std::min((bw / 2 - 12) * 34 / 100, 190),
                                         std::min((bw / 2 - 12) / 2, 190));
            c.draw_text(x, y + 7, lbl, theme::kInkMuted);
            const Rect ro{x + split, y, (bw / 2 - 12) - split, 28};
            c.fill_rect(ro, theme::kParchmentDeep);
            c.stroke_rect(ro, theme::kTimberLight, 1);
            c.draw_text_centered(ro, tr(wildlife_density_name(game.wildlife_density)),
                                 theme::kInkMuted);
            c.draw_text(x + bw / 2, y + 7, tr("(New game only)"), theme::kInkMuted);
        } else {
            if (const int d = c.stepper_row(Rect{x, y, bw / 2 - 12, 28}, "Wildlife Density:",
                                            wildlife_density_name(g.wildlife_density), in);
                d != 0) {
                g.wildlife_density = static_cast<std::uint8_t>((g.wildlife_density + 4 + d) % 4);
                st.endless_params.wildlife_density = g.wildlife_density;
                changed = true;
            }
            c.draw_text(x + bw / 2, y + 7, tr("(Default for new games)"), theme::kInkMuted);
        }
        y += 34;
        const bool saver = g.battery_saver && g.fps_limit == 60;
        const std::string limit =
            saver             ? std::string(is_german() ? "Akku sparen (60/30)" : "Battery Saver (60/30)")
            : g.fps_limit > 0 ? std::to_string(g.fps_limit) + " FPS"
                              : std::string(is_german() ? "Aus" : "Off");
        if (c.cycle_button(Rect{x, y, bw / 2 - 12, 28},
                           is_german() ? "Bildrate:" : "Frame Limit:", limit, in)) {
#ifdef __ANDROID__
            const bool save_next = g.fps_limit == 60 && !saver;
#else
            const bool save_next = false;
#endif
            if (!save_next) {
                g.fps_limit = g.fps_limit == 0 ? 60 : (g.fps_limit > 30 ? 30 : 0);
            }
            g.battery_saver = save_next;
            changed = true;
        }
#ifdef __ANDROID__
        if (c.cycle_button(Rect{x + bw / 2, y, bw / 2, 28},
                           is_german() ? "Aufl\xC3\xB6sung:" : "Resolution:",
                           std::to_string(g.render_percent) + "%", in)) {
            g.render_percent = g.render_percent > 75   ? 75
                               : g.render_percent > 60 ? 60
                               : g.render_percent > 50 ? 50
                                                       : 100;
            changed = true;
        }
#endif

        if (changed) {
            out.actions.push_back(ActApplyGraphics{g});
        }
        break;
    }

    case InGameMenuTab::Audio: {
        bool changed = false;
        auto& a = st.audio;
        if (c.checkbox(Rect{x, y, bw, 30}, "Mute All Audio", a.muted, in)) {
            changed = true;
        }
        y += 42;
        if (c.slider(Rect{x, y, bw, 32}, "Master Volume:", a.master, 0.0f, 1.0f, in)) {
            changed = true;
        }
        y += 42;
        if (c.slider(Rect{x, y, bw, 32}, "Music Volume:", a.music, 0.0f, 1.0f, in)) {
            changed = true;
        }
        y += 42;
        if (c.slider(Rect{x, y, bw, 32}, "Sound Effects (SFX):", a.sfx, 0.0f, 1.0f, in)) {
            changed = true;
        }
        y += 42;
        if (c.slider(Rect{x, y, bw, 32}, "Speech & Voices:", a.speech, 0.0f, 1.0f, in)) {
            changed = true;
        }
        if (changed) {
            out.actions.push_back(ActApplyAudio{a});
        }
        y += 50;
        if (st.can_vibrate &&
            c.checkbox(Rect{x, y, bw, 30},
                       is_german() ? "Vibrieren beim Bauen, Abrei\xC3\x9F" "en und langen Dr\xC3\xBC" "cken"
                                   : "Vibrate when Building, Demolishing and Pressing Long",
                       st.graphics.vibration, in)) {
            out.actions.push_back(ActApplyGraphics{st.graphics});
        }
        break;
    }

    case InGameMenuTab::Controls: {
        static constexpr const char* kCatNames[4] = {
            "Camera & View", "Build & Economy", "Units & Ships", "Game & Speed"};
        const std::uint8_t cur_cat = st.controls_category % 4u;
        // By touch, the gestures come first; the keys stay for a tablet with a keyboard.
        const int first = st.touch_controls ? 96 : 0;
        const bool gestures = st.touch_controls && st.touch_help;
        const int cw = (bw - first) / 4;
        if (st.touch_controls && c.tab_button(Rect{x, y, first - 4, 26}, "Touch", gestures, in)) {
            st.touch_help = true;
        }
        for (std::uint8_t ci = 0; ci < 4u; ++ci) {
            if (c.tab_button(Rect{x + first + ci * cw, y, cw - 4, 26}, kCatNames[ci],
                             !gestures && cur_cat == ci, in)) {
                st.controls_category = ci;
                st.touch_help = false;
            }
        }
        y += 34;
        c.draw_text(x, y,
                    gestures ? (is_german() ? "Diese Seite findest du jederzeit im Men\xC3\xBC unter Steuerung"
                                            : "You find this page at any time in the menu under Controls")
                             : tr("Hotkey Reference (F1 to toggle  |  Esc to close)"),
                    theme::kInkMuted);
        y += 22;
        c.draw_divider(x, y, bw);
        y += 10;

        struct HotkeyRow {
            const char* key_en;
            const char* key_de;
            const char* desc_en;
            const char* desc_de;
        };
        static constexpr HotkeyRow kCat0[] = {
            {"WASD / Arrows", "WASD / Pfeile",
             "Pan camera across the island (hold Shift for 2.5x speed)",
             "Kamera bewegen (Umschalt halten für 2,5x Tempo)"},
            {"Right-Mouse Drag", "Rechtsklick ziehen",
             "Drag map freely with the mouse or click the minimap",
             "Karte mit der Maus ziehen oder Minikarte anklicken"},
            {"Mouse Wheel / + -", "Mausrad / + -",
             "Smooth continuous zoom in / out (Home resets to 1:1)",
             "Stufenlos hinein-/herauszoomen (Pos1 für 1:1-Ansicht)"},
            {"Q / E", "Q / E",
             "Rotate camera 90° left / right",
             "Kamera um 90° nach links / rechts drehen"},
            {"F3", "F3",
             "Toggle Enhanced Water vs. Classic History Edition Water",
             "Verbesserte Wassergrafik / Original-Wasser umschalten"},
            {"Shift + F1", "Umschalt + F1",
             "Toggle FPS & frame-time telemetry overlay",
             "FPS- & Telemetrie-Anzeige ein-/ausschalten"},
        };
        static constexpr HotkeyRow kCat1[] = {
            {"B", "B",
             "Open / close Construction Menu (8 categories)",
             "Baumenü öffnen / schließen (8 Kategorien)"},
            {"R / , / . / MClick", "R / , / . / MKlick",
             "Rotate building ghost before placement",
             "Gebäude vor dem Platzieren drehen"},
            {"Drag Left-Click", "Linksklick ziehen",
             "Drag-build roads, crop fields, fences, or houses",
             "Straßen, Felder, Zäune oder Häuser am Stück ziehen"},
            {"F", "F",
             "Auto-fill crop fields or forest around selected farm / forester",
             "Felder oder Wald um gewählte Farm / Forsthaus anlegen"},
            {"X", "X",
             "Demolish tool (click building or drag area for roads/crops/trees)",
             "Abriss-Werkzeug (Gebäude klicken oder Bereich ziehen)"},
            {"K / C", "K / C",
             "Open Kontor Ledger (warehouse goods, buy/sell, shipyard)",
             "Kontor-Übersicht öffnen (Lager, Handel, Werft)"},
            {"T", "T",
             "Open Trade Route Editor (multi-stop ports & cargo)",
             "Handelsrouten-Editor öffnen (Häfen & Ladung)"},
            {"U", "U",
             "Open Research Tree (School & University technologies)",
             "Forschungsbaum öffnen (Schule & Hochschule)"},
        };
        static constexpr HotkeyRow kCat2[] = {
            {"F4", "F4",
             "Cycle through your ships and center camera",
             "Durch eigene Schiffe schalten und Kamera zentrieren"},
            {"Right-Click Water", "Rechtsklick Wasser",
             "Sail selected ship(s) to target point or engage enemy ships",
             "Gewählte(s) Schiff(e) steuern oder Gegner angreifen"},
            {"G", "G",
             "Land Scout & Pack Mule from ship / board nearby ship",
             "Kundschafter anlanden oder an Bord eines Schiffs gehen"},
            {"M", "M",
             "Order selected Scout to build a Market House on unclaimed land",
             "Gewählten Kundschafter ein Markthaus errichten lassen"},
            {"Right-Click Hills", "Rechtsklick Hügel",
             "Send selected Scout to prospect mountains for ore deposits",
             "Kundschafter zum Suchen nach Erzvorkommen senden"},
            {"Left-Drag Box", "Links-Rahmen ziehen",
             "Box-select multiple ships or land units",
             "Mehrere Schiffe oder Landeinheiten auswählen"},
        };
        static constexpr HotkeyRow kCat3[] = {
            {"F1", "F1",
             "Open / close this Hotkey Reference",
             "Diese Tastenbelegung öffnen / schließen"},
            {"F2 / Tab", "F2 / Tab",
             "Open Empire Statistics (Goods, Forecast, Finances, Chains)",
             "Reichsstatistik öffnen (Waren, Prognosen, Finanzen, Ketten)"},
            {"P", "P",
             "Pause / resume game simulation",
             "Spielsimulation pausieren / fortsetzen"},
            {"F5 / F6 / F7 / F8", "F5 / F6 / F7 / F8",
             "Game speed: 1x (100%) / 2x (200%) / 4x (400%) / 8x (800%)",
             "Spieltempo: 1x (100%) / 2x (200%) / 4x (400%) / 8x (800%)"},
            {"F10 / F9", "F10 / F9",
             "Quick Save / Quick Load current match",
             "Schnellspeichern / Schnellladen"},
            {"F11 / L", "F11 / L",
             "Diplomacy & Treaties (F11)  |  Event Chronicle Log (L)",
             "Diplomatie & Verträge (F11)  |  Ereignis-Chronik (L)"},
            {"Enter / Esc", "Enter / Esc",
             "Multiplayer Chat (Enter)  |  Cancel Tool / Pause Menu (Esc)",
             "Mehrspieler-Chat (Enter)  |  Abbrechen / Menü (Esc)"},
            {"F12", "F12",
             "Sandbox Grant (+10M Gold & +5000t Goods in Singleplayer)",
             "Sandbox-Vorrat (+10 Mio. Gold & +5000t Waren im Einzelspieler)"},
        };

        static constexpr HotkeyRow kTouch[] = {
            {"Tap", "Tippen",
             "Select; while placing a building, put its preview there",
             "Auswählen; beim Bauen die Vorschau dorthin setzen"},
            {"Drag", "Ziehen",
             "Move the map; with the tool chosen, draw roads and fields",
             "Karte bewegen; mit dem Werkzeug Straßen und Felder ziehen"},
            {"Two Fingers", "Zwei Finger",
             "Zoom in and out, and move the map with any tool",
             "Zoomen, und die Karte mit jedem Werkzeug bewegen"},
            {"Hold on the Map", "Karte halten",
             "Send selected ships and units there, attack; or cancel",
             "Gewählte Schiffe und Einheiten schicken, angreifen; abbrechen"},
            {"Hold a Button", "Knopf halten",
             "Explains what the button or symbol is for",
             "Erklärt, wofür der Knopf oder das Symbol da ist"},
            {"Drag the Preview", "Vorschau ziehen",
             "Take the building along; the buttons beside it rotate and build",
             "Gebäude mitnehmen; die Knöpfe daneben drehen und bauen"},
            {"Demolish", "Abreißen",
             "Tap or drag to mark, then confirm with the button",
             "Durch Tippen oder Ziehen markieren, dann bestätigen"},
            {"Left Edge", "Linker Rand",
             "Select with a box, next ship, land or board, market house",
             "Rahmen-Auswahl, nächstes Schiff, an Land/Bord, Markthaus"},
            {"Top Left", "Oben links",
             "Statistics, pause, and the speed (each tap changes it)",
             "Statistik, Pause und Tempo (jedes Tippen ändert es)"},
            {"Back", "Zurück",
             "Put the tool away, close a window, open the menu",
             "Werkzeug weglegen, Fenster schließen, Menü öffnen"},
        };

        const HotkeyRow* rows = kCat0;
        std::size_t n_rows = std::size(kCat0);
        if (gestures) {
            rows = kTouch;
            n_rows = std::size(kTouch);
        } else if (cur_cat == 1u) {
            rows = kCat1;
            n_rows = std::size(kCat1);
        } else if (cur_cat == 2u) {
            rows = kCat2;
            n_rows = std::size(kCat2);
        } else if (cur_cat == 3u) {
            rows = kCat3;
            n_rows = std::size(kCat3);
        }
        const bool de = is_german();
        const int key_w = 176;
        for (std::size_t i = 0; i < n_rows; ++i) {
            const Rect rr{x, y, bw, 28};
            c.fill_rect(rr, (i & 1u) ? theme::kParchment : Color{234, 224, 198, 255});
            const Rect kr{x + 4, y + 3, key_w - 8, 22};
            c.fill_rect(kr, theme::kTimberDark);
            c.stroke_rect(kr, theme::kGoldBorder, 1);
            c.draw_text_centered(kr, de ? rows[i].key_de : rows[i].key_en, theme::kGoldBright, 1,
                                 true);
            c.draw_text(x + key_w + 8, y + 7, de ? rows[i].desc_de : rows[i].desc_en, theme::kInk);
            y += 30;
        }
        break;
    }
    }

    // Close button in footer
    if (c.button(Rect{p.right() - 160, p.bottom() - 46, 140, 32}, "Close (Esc)", in)) {
        st.overlay = InGameOverlay::None;
    }
}

Rect kontor_panel_rect(const UiCanvas& c, bool use_he_hud) {
    return kontor_panel_default_rect(c.width(), c.height(), use_he_hud, c.scale() / c.zoom());
}

Rect trade_route_panel_rect(const UiCanvas& c, bool use_he_hud) {
    const int pw = std::min(640, std::max(360, c.width() - 32));
    const int ph = std::min(std::max(220, c.height() - 96), 588);
    const int sidebar_w =
        (use_he_hud && c.width() >= 960)
            ? std::min(c.width() / 3,
                       static_cast<int>(std::lround(252.0f * std::clamp(c.scale(), 1.0f, 3.0f))))
            : 0;
    const int usable_w = std::max(pw, c.width() - sidebar_w);
    const int px = std::clamp((usable_w - pw) / 2, 0, std::max(0, c.width() - pw));
    const int py = std::clamp((c.height() - ph) / 2, 0, std::max(0, c.height() - ph));
    return Rect{px, py, pw, ph};
}

Rect ship_panel_rect(const UiCanvas& c, bool docked) {
    const int h = docked ? 310 : 238;
    return Rect{16, c.height() - h - 38, 496, h};
}

Rect building_inspector_rect(const UiCanvas& c) { return Rect{16, c.height() - 274, 468, 236}; }

void render_kontor_panel(UiCanvas& c, UiState& st, const GameHudView& game, const UiInput& in,
                         UiRenderResult& out) {
    const Rect p = draggable_panel(c, st, in, kontor_panel_rect(c, st.use_he_hud));
    c.draw_parchment_panel(p, "KONTOR  -  WAREHOUSE, LEDGER & SHIPYARD");
    if (c.button(Rect{p.right() - 30, p.y + 4, 26, 24}, "X", in, true, theme::kAccentRed)) {
        st.overlay = InGameOverlay::None;
        return;
    }

    if (game.own_cities.empty()) {
        c.draw_text_centered(p, tr("Found a Kontor with your flagship first!"), theme::kInkMuted);
    } else {
        const std::size_t ci = std::min(st.selected_city_idx, game.own_cities.size() - 1);
        st.selected_city_idx = ci;
        const auto& city = game.own_cities[ci];
        int y = p.y + 40;
        const int x = p.x + 14;
        const int inner_w = p.w - 28;

        // Multi-colony switcher strip when player owns 2+ settlements (G2)
        if (game.own_cities.size() > 1) {
            const std::size_t shown = std::min<std::size_t>(4, game.own_cities.size());
            const int tab_w = (inner_w - 64) / static_cast<int>(shown);
            for (std::size_t i = 0; i < shown; ++i) {
                const bool active = (i == ci);
                const std::string lbl =
                    std::to_string(i + 1) + ":" + font_bytes(game.own_cities[i].name, 10);
                if (c.button(Rect{x + static_cast<int>(i) * tab_w, y, tab_w - 4, 22}, lbl, in, true,
                             active ? theme::kAccentBlue : theme::kButtonNorm)) {
                    st.selected_city_idx = i;
                    st.kontor_scroll = 0;
                    out.actions.push_back(ActJumpToCity{i});
                }
            }
            if (c.button(Rect{p.right() - 72, y, 58, 22}, "Jump", in, true, theme::kAccentGreen)) {
                out.actions.push_back(ActJumpToCity{ci});
            }
            y += 26;
        }

        const bool de = is_german();
        char hdr[160];
        std::snprintf(hdr, sizeof(hdr),
                      de ? "%s | Einw:%lld (%d%%) | Lager:%ut | Erz:%u/%u"
                         : "%s | Pop:%lld (%d%%) | Cap:%ut | Ore:%u/%u",
                      font_bytes(city.name, 14).c_str(), static_cast<long long>(city.population),
                      std::clamp(city.avg_happiness_pct, 0, 100), city.capacity_tons,
                      city.discovered_ores, city.total_ores);
        c.draw_text(x, y, hdr, theme::kInk);
        c.set_tooltip(Rect{x, y, inner_w, 16}, in,
                      de ? "Siedlungs\xC3\xBC""bersicht: Einwohner (Zufriedenheit), Lagerkapazit\xC3\xA4t je Ware, entdeckte/gesamte Erzvorkommen."
                         : "Settlement summary: population (happiness), storage capacity per good, discovered/total ore deposits.");
        y += 18;

        // City Financial Ledger line (G2: Sales, Trade net, Civil/Military Upkeep, Balance)
        const std::int64_t trade_net = city.trade_sales - city.trade_purchases;
        const std::int64_t city_net = city.sales + trade_net - city.upkeep;
        char fin[160];
        std::snprintf(fin, sizeof(fin),
                      de ? "Verk:+%lld  Hdl:%+lld  Kost:-%lld(M:%lld)  Netto:%+lld"
                         : "Sales:+%lld  Trd:%+lld  Up:-%lld(M:%lld)  Net:%+lld",
                      static_cast<long long>(city.sales), static_cast<long long>(trade_net),
                      static_cast<long long>(city.upkeep),
                      static_cast<long long>(city.military_cost),
                      static_cast<long long>(city_net));
        c.draw_text(x, y, fin, city_net >= 0 ? theme::kAccentGreen : theme::kAccentRed);
        c.set_tooltip(Rect{x, y, inner_w, 18}, in,
                      de ? "Stadtbilanz pro Minute: Marktverk\xC3\xA4ufe + Handelsbilanz - Geb\xC3\xA4ude-/Milit\xC3\xA4rkosten = Netto."
                         : "City balance per minute: market sales + net trade - civil & military upkeep = net.");
        y += 20;

        // City controls: Deny Building Material toggle + Prospect Ore/Salt + Upgrade Warehouse +50t (J2)
        const Rect r_bmat{x, y, 180, 24};
        if (c.button(r_bmat,
                     city.deny_build_materials ? "Build Mat: DENIED" : "Build Mat: ALLOWED", in,
                     true,
                     city.deny_build_materials ? theme::kAccentRed : theme::kAccentGreen)) {
            sim::SetTradeFlagCmd tf;
            tf.city = city.ref;
            tf.mode = 9; // BuildGoods reserve setting (city +0x5d4)
            tf.goods = 42; // Wood
            tf.value = city.deny_build_materials ? 0u : (999u * sim::kTon);
            out.actions.push_back(ActSimCommand{tf});
        }
        c.set_tooltip(r_bmat, in,
                      de ? "Erlaubt oder sperrt Baumaterialien (Holz, Werkzeuge, Ziegel, Marmor) f\xC3\xBCr Hausaufstiege."
                         : "Allow or block residents from using building materials for house upgrades.");
        const Rect r_prosp{x + 186, y, 174, 24};
        if (c.button(r_prosp, "Prospect Ore", in, true, theme::kAccentAmber)) {
            out.actions.push_back(ActSimCommand{
                sim::make_prospect_ore_cmd({city.ref.island, city.center_x, city.center_y})});
        }
        c.set_tooltip(r_prosp, in,
                      de ? "Sucht nach unentdeckten Erz-, Salz- und Marmorvorkommen auf dieser Insel."
                         : "Survey this island for undiscovered ore, salt, and marble deposits.");
        const Rect r_upg{x + 366, y, 186, 24};
        std::uint32_t city_wood_t = 0u;
        std::uint32_t city_tools_t = 0u;
        for (const auto& cg : city.goods) {
            if (cg.id == 42u) city_wood_t = cg.tons;
            if (cg.id == 41u) city_tools_t = cg.tons;
        }
        const bool storage_shortcut_allowed = game.enhanced_rules || game.free_build;
        const std::uint32_t next_cap_t = std::min<std::uint32_t>(500u, city.capacity_tons + 50u);
        const std::uint32_t delta_cap_t =
            next_cap_t > city.capacity_tons ? (next_cap_t - city.capacity_tons) : 0u;
        const bool can_afford_upg =
            game.free_build || (game.gold >= 350 && city_wood_t >= 12u && city_tools_t >= 5u);
        const bool can_upg = storage_shortcut_allowed && delta_cap_t > 0u && can_afford_upg;
        if (storage_shortcut_allowed) {
            const std::string upg_lbl =
                delta_cap_t > 0u
                    ? ("+" + std::to_string(delta_cap_t) + "t (350g,12w,5t)")
                    : std::string(de ? "Lager max (500t)" : "Storage max (500t)");
            if (c.button(r_upg, upg_lbl, in, can_upg,
                         can_upg ? theme::kAccentBlue : theme::kButtonNorm)) {
                out.actions.push_back(
                    ActSimCommand{sim::make_upgrade_warehouse_cmd({city.ref})});
            }
            std::string utip;
            if (delta_cap_t == 0u) {
                utip = de ? "Maximale Lagerkapazit\xC3\xA4t (500t je Ware) erreicht."
                          : "Maximum storage capacity (500t per good) already reached.";
            } else {
                utip = (de ? "Erweitert Lagerkapazit\xC3\xA4t je Ware: "
                           : "Expand per-good storage: ") +
                       std::to_string(city.capacity_tons) + "t -> " + std::to_string(next_cap_t) +
                       (de ? "t. Kosten: 350g, 12t Holz, 5t Werkzeuge."
                           : "t. Cost: 350g, 12t Wood, 5t Tools.");
                if (!can_afford_upg) {
                    utip += de ? " Fehlt:" : " Missing:";
                    if (game.gold < 350) utip += de ? " Gold" : " Gold";
                    if (city_wood_t < 12u) utip += de ? " Holz" : " Wood";
                    if (city_tools_t < 5u) utip += de ? " Werkzeuge" : " Tools";
                }
            }
            c.set_tooltip(r_upg, in, std::move(utip));
        } else {
            (void)c.button(r_upg, de ? "Markth\xC3\xA4user = Lager" : "Markets = Storage", in, false,
                           theme::kButtonNorm);
            c.set_tooltip(r_upg, in,
                          de ? "Klassik-Regeln: Zus\xC3\xA4tzliche Markth\xC3\xA4user erweitern das Stadtlager (50/70/90/... t)."
                             : "Parity rules: build additional Market Houses to expand city storage (50/70/90/... t).");
        }
        y += 28;

        // All 6 Authentic HE Ship Classes (Gold + Wood + Cloth + Ropes; requires Shipyard & Research)
        const bool any_sy = city.has_small_shipyard || city.has_large_shipyard;
        const bool lg_sy = city.has_large_shipyard;
        c.draw_text(x, y,
                    tr(lg_sy ? "SHIPYARD (Large Shipyard Ready):"
                             : (any_sy ? "SHIPYARD (Small Shipyard - Large needed for Lg. ships):"
                                       : "SHIPYARD (Build a Small or Large Shipyard first):")),
                    theme::kInkMuted);
        y += 16;
        struct ShipBtn {
            std::uint32_t kind;
            const char* short_en;
            const char* short_de;
            const char* price;
            bool need_large;
            std::size_t idx;
        };
        static constexpr ShipBtn kShips[] = {
            {1502u, "Sm.Trade", "Kl.Handel", "1500g", false, 0},
            {1505u, "Md.Trade", "Mt.Handel", "2500g", false, 1},
            {1503u, "Lg.Trade", "Gr.Handel", "3500g", true, 2},
            {1504u, "Sm.War", "Kl.Krieg", "1500g", false, 3},
            {1506u, "Md.War", "Mt.Krieg", "2500g", false, 4},
            {1501u, "Lg.War", "Gr.Krieg", "4000g", true, 5},
            {sim::kGolondrinaKind, "Golondrina", "Golondrina", "2500g", false, 1},
        };
        const bool de_sy = de;
        for (int row = 0; row < 2; ++row) {
            const bool expanded = row == 0 && game.allow_golondrina;
            const int columns = expanded ? 4 : 3;
            const int pitch = expanded ? 139 : 186;
            for (int col = 0; col < columns; ++col) {
                const auto& sb = kShips[col == 3 ? 6 : row * 3 + col];
                const bool sy_ok = sb.need_large ? lg_sy : any_sy;
                const bool res_ok = city.ship_research_ok[sb.idx];
                const bool ok = sy_ok && res_ok;
                const char* sn = de_sy ? sb.short_de : sb.short_en;
                std::string lbl = std::string(sn) + " " + sb.price;
                if (!sy_ok) {
                    lbl = std::string(sn) +
                          (sb.need_large ? (de_sy ? " [Gr.W]" : " [Lg.SY]")
                                         : (de_sy ? " [Werft]" : " [SY]"));
                } else if (!res_ok) {
                    lbl = std::string(sn) + (de_sy ? " [Forsch]" : " [Tech]");
                }
                if (expanded && !ok) {
                    // Locked buttons have a detailed tooltip. Keep the narrower labels legible.
                    lbl = sn;
                }
                const Rect sbr{x + col * pitch, y, pitch - 6, 20};
                if (c.button(sbr, lbl, in, ok, ok ? theme::kAccentBlue : theme::kButtonNorm)) {
                    out.actions.push_back(ActSimCommand{sim::make_build_ship_cmd({city.ref, sb.kind})});
                }
                std::string stip;
                if (!sy_ok) {
                    stip = de_sy ? (sb.need_large ? "Gesperrt: Ben\xC3\xB6tigt eine Gro\xC3\x9F""e Werft auf dieser Insel."
                                                  : "Gesperrt: Ben\xC3\xB6tigt eine Kleine oder Gro\xC3\x9F""e Werft.")
                                 : (sb.need_large ? "Locked: Requires a Large Shipyard on this island."
                                                  : "Locked: Requires a Small or Large Shipyard.");
                } else if (sb.kind == sim::kGolondrinaKind && !res_ok) {
                    stip = de_sy ? "Zuerst das mittlere Handelsschiff erforschen (U)"
                                 : "Research the Medium Trader first (U)";
                } else if (!res_ok) {
                    stip = de_sy ? "Gesperrt: Schiffsklasse erst in Schule/Hochschule (U) erforschen."
                                 : "Locked: Research this ship class in a School/University (U) first.";
                } else if (sb.kind == sim::kGolondrinaKind) {
                    stip = de_sy ? "La Golondrina (2500g, 25t Holz, 10t Stoffe, 7t Seile)"
                                 : "La Golondrina (2500g, 25t Wood, 10t Cloth, 7t Ropes)";
                } else {
                    stip = std::string(sn) + " (" + sb.price +
                           (de_sy ? " + Holz, Stoffe, Seile): Schiff in Auftrag geben."
                                  : " + Wood, Cloth, Ropes): Commission this vessel.");
                }
                c.set_tooltip(sbr, in, std::move(stip));
            }
            y += (row == 0) ? 23 : 24;
        }
        const bool can_train = city.has_fortress || game.free_build;
        const Rect r_scout{x, y, 272, 22};
        const std::string scout_lbl =
            can_train ? std::string(de ? "Kundschafter (50g + 1t Wkz)"
                                       : "Train Scout + Donkey (50g+1T)")
                      : std::string(de ? "Kundschafter [Festung]" : "Scout [Needs Fortress]");
        if (c.button(r_scout, scout_lbl, in, can_train,
                     can_train ? theme::kAccentGreen : theme::kButtonNorm)) {
            out.actions.push_back(ActSimCommand{sim::make_recruit_soldier_cmd({city.ref, 717u})});
        }
        c.set_tooltip(r_scout, in,
                      can_train
                          ? (de ? "Bildet einen Kundschafter samt Packesel (50g + 1t Werkzeug) in Ihrer Festung aus."
                                : "Train a Scout + Pack Mule (50g + 1t Tool) at your Fortress.")
                          : (de ? "Gesperrt: Ben\xC3\xB6tigt eine Kleine Festung in dieser Siedlung (Einheiten werden in der Festung ausgebildet)."
                                : "Locked: Requires a Small Fortress in this settlement (train units at your Fortress)."));
        const Rect r_archer{x + 280, y, 272, 22};
        const std::string archer_lbl =
            can_train ? std::string(de ? "Spie\xC3\x9Ftr\xC3\xA4ger (90g / Holz)"
                                       : "Train Pikeman (90g / Wood)")
                      : std::string(de ? "Spie\xC3\x9Ftr\xC3\xA4ger [Festung]" : "Pikeman [Needs Fortress]");
        if (c.button(r_archer, archer_lbl, in, can_train,
                     can_train ? theme::kAccentBlue : theme::kButtonNorm)) {
            out.actions.push_back(ActSimCommand{sim::make_recruit_soldier_cmd({city.ref, 700u})});
        }
        c.set_tooltip(r_archer, in,
                      can_train
                          ? (de ? "Bildet einen Spie\xC3\x9Ftr\xC3\xA4ger (110g, 90g mit 1t Holz) in Ihrer Festung aus."
                                : "Train a Pikeman (110g, 90g with 1t Wood in stock) at your Fortress.")
                          : (de ? "Gesperrt: Ben\xC3\xB6tigt eine Kleine Festung in dieser Siedlung."
                                : "Locked: Requires a Small Fortress in this settlement."));
        y += 28;
        c.draw_divider(x, y, inner_w);
        y += 6;

        // Adjustable Passive Free-Trader Order Controls (target tonnage + per-good unit prices below)
        c.draw_text(x, y + 4, tr("Qty:"), theme::kInkMuted);
        static constexpr std::uint32_t kTradeQtys[4] = {10u, 20u, 35u, 50u};
        static constexpr const char* kTradeQtyLbl[4] = {"10t", "20t", "35t", "50t"};
        int qx = x + (de ? 50 : 36);
        for (int qi = 0; qi < 4; ++qi) {
            const Rect qr{qx, y, 40, 22};
            if (c.button(qr, kTradeQtyLbl[qi], in, true,
                         st.kontor_trade_tons == kTradeQtys[qi] ? theme::kAccentBlue
                                                                : theme::kButtonNorm)) {
                st.kontor_trade_tons = kTradeQtys[qi];
            }
            c.set_tooltip(qr, in,
                          de ? "Handelsmenge: Kauf f\xC3\xBCllt bis zu dieser Menge auf; Verkauf beh\xC3\xA4lt sie als Reserve."
                             : "Order tonnage: Buy fills stock up to this amount; Sell keeps it as reserve.");
            qx += 43;
        }
        const int goods_area_h = std::max(52, (p.bottom() - 38) - (y + 44));
        const int vis_rows = std::max(1, goods_area_h / 25);
        const int max_scroll = std::max(0, static_cast<int>(city.goods.size()) - vis_rows);
        if (p.contains(in.mouse_x, in.mouse_y) && in.wheel_y != 0) {
            st.kontor_scroll -= in.wheel_y * 2;
        }
        const Rect r_up{p.right() - 88, y, 38, 22};
        const int hint_x = qx + 8;
        const int hint_avail = std::max(0, (r_up.x - 8) - hint_x);
        const char* hint_long = de ? "Ref=Markt | +/- Preis" : "Ref=Market | +/- Price";
        const char* hint_short = de ? "Ref=Markt | +/-" : "Ref=Mkt | +/-";
        const char* hint_txt =
            (c.measure_text(hint_long) <= hint_avail)
                ? hint_long
                : (c.measure_text(hint_short) <= hint_avail ? hint_short : "Ref | +/-");
        if (hint_avail >= c.measure_text(hint_txt)) {
            c.draw_text(hint_x, y + 4, hint_txt, theme::kInkMuted);
            c.set_tooltip(Rect{hint_x, y, hint_avail, 22}, in,
                          de ? "Ref = Marktpreis je Ware. +/- passt den Handelspreis sofort an (1g bei g\xC3\xBCnstigen Waren <=15g, sonst 5g; Shift: 5g/25g)."
                             : "Ref = market reference price per good. +/- updates order prices live (1g step for cheap goods <=15g, else 5g; Shift: 5g/25g).");
        }
        if (c.button(r_up, "Up", in, st.kontor_scroll > 0)) {
            st.kontor_scroll -= 3;
        }
        c.set_tooltip(r_up, in, de ? "Warenliste nach oben scrollen (auch Mausrad)." : "Scroll goods list up (or use mouse wheel).");
        const Rect r_dn{p.right() - 46, y, 38, 22};
        if (c.button(r_dn, "Dn", in, st.kontor_scroll < max_scroll)) {
            st.kontor_scroll += 3;
        }
        c.set_tooltip(r_dn, in, de ? "Warenliste nach unten scrollen (auch Mausrad)." : "Scroll goods list down (or use mouse wheel).");
        st.kontor_scroll = std::clamp(st.kontor_scroll, 0, max_scroll);
        y += 26;

        // Column headers aligned pixel-exact to the row layout below.
        c.draw_text(x, y, de ? "WARE" : "GOOD", theme::kInkMuted);
        c.draw_text(x + 74, y, de ? "LAG." : "STK", theme::kInkMuted);
        c.draw_text(x + 140, y, de ? "AUFTRAG" : "ORDER", theme::kInkMuted);
        c.draw_text(x + 214, y, "REF", theme::kInkMuted);
        c.draw_text(x + 266, y, de ? "PREIS" : "PRICE", theme::kInkMuted);
        c.draw_text(x + 340, y, de ? "FREIER H\xC3\x84NDLER" : "FREE TRADER", theme::kInkMuted);
        y += 16;

        for (std::size_t idx = static_cast<std::size_t>(st.kontor_scroll); idx < city.goods.size();
             ++idx) {
            if (y + 24 > p.bottom() - 38) {
                break;
            }
            const auto& g = city.goods[idx];
            const std::uint32_t ref_price = std::max<std::uint32_t>(1u, g.price);
            const std::uint32_t min_buy_ok = (ref_price * 80u) / 100u + 1u;   // strictly > 80% base
            const std::uint32_t max_sell_ok = (ref_price * 120u) / 100u;      // <= 120% base

            const bool cheap_good = (ref_price <= 15u);
            const std::uint32_t min_price = cheap_good ? 1u : 5u;
            const std::uint32_t step_norm = cheap_good ? 1u : 5u;
            const std::uint32_t step_shift = cheap_good ? 5u : 25u;

            const bool has_buy = (g.buy_slot != sim::kAppendIndex && g.buy_target > 0);
            const bool has_sell = (g.sell_slot != sim::kAppendIndex);
            auto& staged_price = st.kontor_good_price[g.id];
            if (staged_price == 0u) {
                staged_price = std::clamp<std::uint32_t>(ref_price, min_price, 500u);
            }
            const std::uint32_t disp_price =
                has_buy ? g.buy_price : (has_sell ? g.sell_price : staged_price);

            // Draw UTF-8 good name and stock at fixed glyph columns so 2-byte umlauts never misalign.
            c.draw_text(x, y + 4, font_bytes(g.name, 9), theme::kInk);
            char qty_buf[24];
            if (g.tons >= 1000u) {
                const std::uint32_t whole = g.tons / 1000u;
                const std::uint32_t tenths = (g.tons % 1000u) / 100u;
                if (tenths == 0u) {
                    std::snprintf(qty_buf, sizeof(qty_buf), "%3uk", whole);
                } else {
                    std::snprintf(qty_buf, sizeof(qty_buf), "%u.%uk", whole, tenths);
                }
            } else {
                std::snprintf(qty_buf, sizeof(qty_buf), "%3ut", g.tons);
            }
            c.draw_text(x + 74, y + 4, qty_buf, theme::kInk);

            // J2: Warehouse fill bar vs city storage cap (green -> amber at full cap, red when low)
            const float cap_frac =
                city.capacity_tons > 0
                    ? std::clamp(static_cast<float>(g.tons) /
                                     static_cast<float>(city.capacity_tons),
                                 0.0f, 1.0f)
                    : 0.0f;
            const Color fill_col = cap_frac <= 0.15f
                                       ? theme::kAccentRed
                                       : (cap_frac >= 0.95f ? theme::kAccentAmber
                                                            : theme::kAccentGreen);
            c.draw_progress_bar(Rect{x + 110, y + 6, 24, 10}, cap_frac, fill_col);
            {
                char gtip[256];
                std::snprintf(gtip, sizeof(gtip),
                              de ? "%s: %ut / %ut im Lager\nMarktpreis (Ref): %ug/t\nFreier H\xC3\xA4ndler verkauft ab %ug | kauft bis %ug"
                                 : "%s: %ut / %ut in storage\nMarket price (Ref): %ug/t\nFree Trader sells at >=%ug | buys at <=%ug",
                              g.name.c_str(), g.tons, city.capacity_tons, ref_price, min_buy_ok,
                              max_sell_ok);
                c.set_tooltip(Rect{x, y, 138, 22}, in, gtip);
            }

            // High-contrast ink palette tuned for legibility on light parchment rows.
            static constexpr Color kParchGreen{24, 106, 42, 255};
            static constexpr Color kParchAmber{144, 82, 12, 255};
            static constexpr Color kParchRed{158, 34, 28, 255};
            std::string order_txt = "-";
            Color order_col = theme::kInkMuted;
            if (has_buy) {
                order_txt = (de ? "K" : "B") + std::to_string(g.buy_target) + "@" +
                            std::to_string(g.buy_price);
                order_col = (g.buy_price >= ref_price)
                                ? kParchGreen
                                : (g.buy_price * 100u > ref_price * 80u ? kParchAmber : kParchRed);
            } else if (has_sell) {
                order_txt = (de ? "V" : "S") + std::to_string(g.sell_above) + "@" +
                            std::to_string(g.sell_price);
                order_col = (g.sell_price <= ref_price)
                                ? kParchGreen
                                : (g.sell_price * 100u <= ref_price * 120u ? kParchAmber
                                                                           : kParchRed);
            }
            c.draw_text(x + 140, y + 4, order_txt.substr(0, 9), order_col);
            if (has_buy || has_sell) {
                char otip[256];
                if (has_buy) {
                    const bool ok_band = g.buy_price * 100u > ref_price * 80u;
                    std::snprintf(otip, sizeof(otip),
                                  de ? "Aktiver Kaufauftrag: Bis %ut f\xC3\xBCr %ug/t.\n%s"
                                     : "Active Buy Order: Fill to %ut at %ug/t.\n%s",
                                  g.buy_target, g.buy_price,
                                  ok_band ? (de ? "Freier H\xC3\xA4ndler akzeptiert diesen Preis."
                                                : "Free Trader will deliver at this price.")
                                          : (de ? "Preis zu niedrig (<=80% Marktpreis): Freier H\xC3\xA4ndler liefert nicht!"
                                                : "Price too low (<=80% market): Free Trader will refuse!"));
                } else {
                    const bool ok_band = g.sell_price * 100u <= ref_price * 120u;
                    std::snprintf(otip, sizeof(otip),
                                  de ? "Aktiver Verkaufsauftrag: \xC3\x9C""berschuss \xC3\xBC""ber %ut f\xC3\xBCr %ug/t.\n%s"
                                     : "Active Sell Order: Sell surplus above %ut at %ug/t.\n%s",
                                  g.sell_above, g.sell_price,
                                  ok_band ? (de ? "Freier H\xC3\xA4ndler kauft zu diesem Preis."
                                                : "Free Trader will buy at this price.")
                                          : (de ? "Preis zu hoch (>120% Marktpreis): Freier H\xC3\xA4ndler kauft nicht!"
                                                : "Price too high (>120% market): Free Trader will refuse!"));
                }
                c.set_tooltip(Rect{x + 140, y, 72, 22}, in, otip);
            }

            // Per-good market reference price & inline editable price (- / value / +)
            char ref_buf[16];
            std::snprintf(ref_buf, sizeof(ref_buf), "%3ug", ref_price);
            c.draw_text(x + 212, y + 4, ref_buf, theme::kInkMuted);
            c.set_tooltip(Rect{x + 212, y, 36, 22}, in,
                          de ? ("Marktpreis (Referenz) f\xC3\xBCr " + g.name + ": " +
                                std::to_string(ref_price) + " Gold/t.")
                             : ("Market reference price for " + g.name + ": " +
                                std::to_string(ref_price) + " Gold/t."));

            auto apply_row_price = [&](std::uint32_t new_p) {
                staged_price = new_p;
                if (has_buy) {
                    sim::SetTradeSlotCmd cmd;
                    cmd.city = city.ref;
                    cmd.list = 0;
                    cmd.index = g.buy_slot;
                    cmd.goods = g.id;
                    cmd.amount_88 = g.buy_target * sim::kTon;
                    cmd.price = new_p;
                    out.actions.push_back(ActSimCommand{cmd});
                } else if (has_sell) {
                    sim::SetTradeSlotCmd cmd;
                    cmd.city = city.ref;
                    cmd.list = 1;
                    cmd.index = g.sell_slot;
                    cmd.goods = g.id;
                    cmd.amount_88 = g.sell_above * sim::kTon;
                    cmd.price = new_p;
                    out.actions.push_back(ActSimCommand{cmd});
                }
            };
            const std::uint32_t pstep = in.shift_down ? step_shift : step_norm;
            const Rect r_pminus{x + 250, y + 1, 22, 21};
            if (c.button(r_pminus, "-", in, disp_price > min_price)) {
                apply_row_price(disp_price > min_price + pstep ? (disp_price - pstep) : min_price);
            }
            char pbuf[16];
            std::snprintf(pbuf, sizeof(pbuf), "%ug", disp_price);
            const Rect r_pval{x + 273, y + 1, 38, 21};
            c.draw_text_centered(r_pval, pbuf, (has_buy || has_sell) ? order_col : theme::kInk);
            const Rect r_pplus{x + 312, y + 1, 22, 21};
            if (c.button(r_pplus, "+", in, disp_price < 500u)) {
                apply_row_price(std::min<std::uint32_t>(500u, disp_price + pstep));
            }
            {
                char ptip[256];
                std::snprintf(ptip, sizeof(ptip),
                              de ? "Handelspreis f\xC3\xBCr %s: %ug/t (Ref: %ug/t)\n+/- \xC3\xA4ndert um %ug (Shift: %ug; aktualisiert Auftrag sofort)."
                                 : "Trade price for %s: %ug/t (Ref: %ug/t)\n+/- adjusts by %ug (Shift: %ug; updates active order immediately).",
                              g.name.c_str(), disp_price, ref_price, step_norm, step_shift);
                c.set_tooltip(Rect{x + 250, y, 84, 22}, in, ptip);
            }

            const bool can_buy = !city.buy_slots_full || g.buy_slot != sim::kAppendIndex;
            const bool can_sell = !city.sell_slots_full || g.sell_slot != sim::kAppendIndex;
            const Rect r_buy{x + 340, y + 1, 68, 21};
            if (c.button(r_buy, can_buy ? "Buy" : "Buy full", in, can_buy, theme::kAccentGreen)) {
                sim::SetTradeSlotCmd cmd;
                cmd.city = city.ref;
                cmd.list = 0; // Buy list
                cmd.index = g.buy_slot;
                cmd.goods = g.id;
                cmd.amount_88 = st.kontor_trade_tons * sim::kTon;
                cmd.price = disp_price;
                out.actions.push_back(ActSimCommand{cmd});
            }
            c.set_tooltip(
                r_buy, in,
                can_buy
                    ? (de ? ("Kaufen: F\xC3\xBCllt " + g.name + " bis auf " +
                             std::to_string(st.kontor_trade_tons) + "t f\xC3\xBCr " +
                             std::to_string(disp_price) + "g/t auf (Freier H\xC3\xA4ndler liefert ab " +
                             std::to_string(min_buy_ok) + "g).")
                          : ("Buy: Fill " + g.name + " up to " +
                             std::to_string(st.kontor_trade_tons) + "t at " +
                             std::to_string(disp_price) + "g/t (Free Trader sells at >=" +
                             std::to_string(min_buy_ok) + "g)."))
                    : (de ? "Alle Kauf-Pl\xC3\xA4tze dieses Kontors sind belegt."
                          : "All buy order slots in this Kontor are full."));

            const Rect r_sell{x + 412, y + 1, 68, 21};
            if (c.button(r_sell, can_sell ? "Sell" : "Sell full", in, can_sell,
                         theme::kAccentAmber)) {
                sim::SetTradeSlotCmd cmd;
                cmd.city = city.ref;
                cmd.list = 1; // Sell list
                cmd.index = g.sell_slot;
                cmd.goods = g.id;
                cmd.amount_88 = st.kontor_trade_tons * sim::kTon;
                cmd.price = disp_price;
                out.actions.push_back(ActSimCommand{cmd});
            }
            c.set_tooltip(
                r_sell, in,
                can_sell
                    ? (de ? ("Verkaufen: Verkauft \xC3\x9C""berschuss \xC3\xBC""ber " +
                             std::to_string(st.kontor_trade_tons) + "t Reserve f\xC3\xBCr " +
                             std::to_string(disp_price) + "g/t (Freier H\xC3\xA4ndler kauft bis " +
                             std::to_string(max_sell_ok) + "g).")
                          : ("Sell: Sell surplus above " +
                             std::to_string(st.kontor_trade_tons) + "t reserve at " +
                             std::to_string(disp_price) + "g/t (Free Trader buys up to " +
                             std::to_string(max_sell_ok) + "g)."))
                    : (de ? "Alle Verkaufs-Pl\xC3\xA4tze dieses Kontors sind belegt."
                          : "All sell order slots in this Kontor are full."));

            const bool has_order =
                (g.buy_slot != sim::kAppendIndex || g.sell_slot != sim::kAppendIndex);
            const Rect r_clr{x + 484, y + 1, 68, 21};
            if (c.button(r_clr, "Clear", in, has_order, theme::kAccentRed)) {
                if (g.buy_slot != sim::kAppendIndex) {
                    out.actions.push_back(
                        ActSimCommand{sim::SetTradeSlotCmd{city.ref, 0u, g.buy_slot, 0u, 0u, 0u}});
                }
                if (g.sell_slot != sim::kAppendIndex) {
                    out.actions.push_back(
                        ActSimCommand{sim::SetTradeSlotCmd{city.ref, 1u, g.sell_slot, 0u, 0u, 0u}});
                }
            }
            c.set_tooltip(r_clr, in,
                          has_order ? (de ? ("Entfernt den aktiven Handelsauftrag f\xC3\xBCr " + g.name + ".")
                                          : ("Clear the active trade order for " + g.name + "."))
                                    : (de ? "Kein aktiver Handelsauftrag f\xC3\xBCr diese Ware."
                                          : "No active trade order for this good."));
            y += 25;
        }
    }

    if (c.button(Rect{p.right() - 138, p.bottom() - 34, 124, 24}, "Close (K)", in)) {
        st.overlay = InGameOverlay::None;
    }
}

void render_ship_panel(UiCanvas& c, UiState& st, const GameHudView& game, const UiInput& in,
                       UiRenderResult& out) {
    if (!game.selected_ship) {
        return;
    }
    const auto& s = *game.selected_ship;
    const bool docked = s.is_own && s.nearby_kontor.has_value();
    const Rect p = ship_panel_rect(c, docked);
    std::string hdr = s.label + (s.is_own ? " (Your Fleet)" : " (Foreign Vessel)");
    const int hdr_max_w = std::max(80, p.w - 32);
    if (c.measure_text(hdr, 1) > hdr_max_w) {
        std::size_t len = hdr.size();
        while (len > 0 && c.measure_text(hdr.substr(0, len) + "...", 1) > hdr_max_w) {
            --len;
            while (len > 0 && (static_cast<unsigned char>(hdr[len]) & 0xC0u) == 0x80u) {
                --len;
            }
        }
        hdr = hdr.substr(0, len) + "...";
    }
    c.draw_parchment_panel(p, hdr);

    int y = p.y + 40;
    const int x = p.x + 14;
    const int inner_w = p.w - 28;
    c.draw_text(x, y, "Hull Integrity:", theme::kInk);
    const float hp_frac =
        s.max_hp > 0 ? static_cast<float>(s.hp) / static_cast<float>(s.max_hp) : 1.0f;
    c.draw_progress_bar(Rect{x + 124, y, 250, 16}, hp_frac,
                        hp_frac > 0.4f ? theme::kAccentGreen : theme::kAccentRed);
    char hp_txt[32];
    std::snprintf(hp_txt, sizeof(hp_txt), "%3d%%", static_cast<int>(std::lround(hp_frac * 100.0f)));
    c.draw_text(x + 382, y + 1, hp_txt, theme::kInk);
    y += 22;

    // Action rows for own ship (Found, Repair, Prospect, Auto-Shuttle, Stop)
    if (s.is_own) {
        if (c.button(Rect{x, y, 110, 24}, "Found Kontor", in, s.can_found, theme::kAccentGreen)) {
            out.actions.push_back(ActArmFounding{s.id});
        }
        if (c.button(Rect{x + 114, y, 86, 24}, "Repair", in, s.hp < s.max_hp, theme::kAccentBlue)) {
            out.actions.push_back(ActSimCommand{sim::make_repair_ship_cmd({s.id})});
        }
        if (c.button(Rect{x + 204, y, 114, 24}, "Prospect Ore", in, s.nearby_island.has_value(),
                     theme::kAccentAmber)) {
            out.actions.push_back(ActSimCommand{
                sim::make_prospect_ore_cmd({*s.nearby_island, s.tile_x, s.tile_y})});
        }
        if (c.button(Rect{x + 322, y, 146, 24},
                     s.has_freight_route ? (s.freight_suspended ? "Route: PAUSED" : "Route: ACTIVE")
                                         : "Trade Route (T)",
                     in, !game.own_cities.empty() || s.has_freight_route,
                     s.has_freight_route
                         ? (s.freight_suspended ? theme::kAccentAmber : theme::kAccentGreen)
                         : theme::kButtonNorm)) {
            st.overlay = InGameOverlay::TradeRoutePanel;
        }
        y += 28;
        if (s.nearby_kontor) {
            // G1: 1t / 5t / 10t / 50t Transfer Quantity Selector + Docked Kontor label
            c.draw_text(x, y + 4, "Qty:", theme::kInkMuted);
            static constexpr std::uint32_t kShipQtys[4] = {1u, 5u, 10u, 50u};
            static constexpr const char* kShipQtyLbl[4] = {"1t", "5t", "10t", "50t"};
            int qx = x + 36;
            for (int qi = 0; qi < 4; ++qi) {
                const int bw = qi < 2 ? 36 : 42;
                if (c.button(Rect{qx, y, bw, 22}, kShipQtyLbl[qi], in, true,
                             st.ship_transfer_tons == kShipQtys[qi] ? theme::kAccentBlue
                                                                    : theme::kButtonNorm)) {
                    st.ship_transfer_tons = kShipQtys[qi];
                }
                qx += bw + 4;
            }
            const std::string dock_lbl =
                "Port: " + (s.nearby_city_name.empty() ? std::string("Kontor")
                                                       : font_bytes(s.nearby_city_name, 18));
            c.draw_text(qx + 8, y + 4, dock_lbl, theme::kInk);
            y += 26;

            // Load buttons for stocked goods in docked Kontor (all goods supported, paged 4 at a time)
            std::vector<CityGoodRow> loadable;
            for (const auto& g : s.nearby_city_goods) {
                if (g.tons > 0) {
                    loadable.push_back(g);
                }
            }
            if (loadable.empty()) {
                loadable = {{42, "Wood", 0}, {41, "Tools", 0}, {43, "Bricks", 0}, {26, "Food", 0}};
            }
            const int max_sg = std::max(0, static_cast<int>(loadable.size()) - 4);
            st.ship_goods_scroll = std::clamp(st.ship_goods_scroll, 0, max_sg);

            if (c.button(Rect{x, y, 24, 22}, "<", in, st.ship_goods_scroll > 0)) {
                st.ship_goods_scroll = std::max(0, st.ship_goods_scroll - 2);
            }
            int lx = x + 28;
            for (int i = 0; i < 4; ++i) {
                const std::size_t idx = static_cast<std::size_t>(st.ship_goods_scroll + i);
                if (idx >= loadable.size()) {
                    break;
                }
                const auto& g = loadable[idx];
                const std::uint32_t req =
                    g.tons > 0 ? std::min(st.ship_transfer_tons, g.tons) : st.ship_transfer_tons;
                const std::string blbl = "+" + g.name.substr(0, 7) + " " + std::to_string(g.tons);
                if (c.button(Rect{lx, y, 100, 22}, blbl, in, g.tons > 0 || s.nearby_city_goods.empty(),
                             theme::kAccentBlue)) {
                    sim::LoadCmd lc;
                    lc.ship = s.id;
                    lc.warehouse = *s.nearby_kontor;
                    lc.hold = 0;
                    lc.goods = g.id;
                    lc.tons = std::max<std::uint32_t>(1u, req);
                    out.actions.push_back(ActSimCommand{lc});
                }
                lx += 104;
            }
            if (c.button(Rect{p.right() - 38, y, 24, 22}, ">", in, st.ship_goods_scroll < max_sg)) {
                st.ship_goods_scroll = std::min(max_sg, st.ship_goods_scroll + 2);
            }
            y += 26;
        } else if (s.has_order) {
            if (c.button(Rect{x, y, 118, 22}, "Stop Sailing", in)) {
                out.actions.push_back(ActSimCommand{sim::StopCmd{s.id}});
            }
            y += 26;
        }
    }

    if (!s.is_own) {
        c.draw_divider(x, y, inner_w);
        y += 10;
        const std::string owner_lbl =
            !s.owner_name.empty()
                ? s.owner_name
                : std::string(is_german() ? "Fremdes Schiff" : "Foreign Vessel");
        c.draw_text(x, y,
                    std::string(is_german() ? "Eigent\xC3\xBCmer: " : "Owner: ") + owner_lbl,
                    theme::kInkMuted);
        return;
    }

    c.draw_divider(x, y, inner_w);
    y += 6;
    c.draw_text(x, y, "Cargo Holds:", theme::kInkMuted);
    y += 18;

    for (const auto& h : s.holds) {
        if (y + 22 > p.bottom() - 8) {
            break;
        }
        char buf[64];
        std::snprintf(buf, sizeof(buf), "Hold %u: %-14s %3u t", h.hold_index + 1,
                      h.tons > 0 ? h.name.substr(0, 14).c_str() : "(Empty)", h.tons);
        c.draw_text(x, y + 3, buf, h.tons > 0 ? theme::kInk : theme::kInkMuted);
        if (s.is_own && s.nearby_kontor && h.tons > 0) {
            const std::uint32_t step_tons = std::min(st.ship_transfer_tons, h.tons);
            char ulbl[24];
            std::snprintf(ulbl, sizeof(ulbl), "-%ut", step_tons);
            if (c.button(Rect{p.right() - 144, y, 66, 20}, ulbl, in, true, theme::kAccentAmber)) {
                sim::UnloadCmd uc;
                uc.ship = s.id;
                uc.warehouse = *s.nearby_kontor;
                uc.hold = h.hold_index;
                uc.goods = h.goods;
                uc.tons = step_tons;
                out.actions.push_back(ActSimCommand{uc});
            }
            if (c.button(Rect{p.right() - 74, y, 60, 20}, "All", in)) {
                sim::UnloadCmd uc;
                uc.ship = s.id;
                uc.warehouse = *s.nearby_kontor;
                uc.hold = h.hold_index;
                uc.goods = h.goods;
                uc.tons = h.tons;
                out.actions.push_back(ActSimCommand{uc});
            }
        }
        y += 22;
    }
}

void render_building_inspector(UiCanvas& c, UiState& st, const GameHudView& game, const UiInput& in,
                               UiRenderResult& out) {
    if (!game.selected_building) {
        return;
    }
    const auto& b = *game.selected_building;
    const Rect p = building_inspector_rect(c);
    c.draw_parchment_panel(p, b.name + "  [" + b.category_label + "]");

    int y = p.y + 40;
    const int x = p.x + 14;
    if (!b.is_own) {
        const std::string owner_lbl =
            !b.owner_name.empty()
                ? b.owner_name
                : std::string(is_german() ? "Fremde Partei" : "Foreign Faction");
        c.draw_text(x, y,
                    std::string(is_german() ? "Eigent\xC3\xBCmer: " : "Owner: ") + owner_lbl,
                    theme::kInkMuted);
        return;
    }
    char pos_buf[96];
    std::snprintf(pos_buf, sizeof(pos_buf), "Tile (%d, %d)  |  Size %ux%u  |  Upkeep: %u g",
                  b.tile_x, b.tile_y, b.footprint_w, b.footprint_h, b.upkeep);
    c.draw_text(x, y, pos_buf, theme::kInkMuted);
    y += 20;

    auto production_buttons = [&] {
        if (!b.is_own || !b.toggle_goods)
            return;
        const int lines = b.has_second_line && b.toggle_goods2 ? 2 : 1;
        for (int i = 0; i < lines; ++i) {
            const bool paused = i == 0 ? b.production_paused : b.line2_paused;
            const char* product = lines == 1 ? "Production"
                : b.hunt ? (i == 0 ? "Food" : "Hides") : (i == 0 ? "Line 1" : "Line 2");
            const std::string label = std::string(paused ? "Resume " : "Pause ") + product;
            if (c.button(Rect{x + i * 158, y, lines == 1 ? 186 : 152, 24}, label, in, true,
                         paused ? theme::kAccentGreen : theme::kAccentAmber)) {
                sim::SetProductionLineCmd pc;
                pc.tile = sim::TileXY{b.tile_x, b.tile_y};
                pc.goods = i == 0 ? b.toggle_goods : b.toggle_goods2;
                pc.on = paused;
                out.actions.push_back(ActSimCommand{pc});
            }
        }
    };

    if (b.is_house) {
        static constexpr const char* kTierNames[] = {"Pioneers", "Settlers", "Citizens",
                                                     "Merchants", "Aristocrats"};
        const char* tname = kTierNames[std::min<std::uint32_t>(b.tier, 4u)];
        char hbuf[140];
        if (b.tier_total_residents > 0) {
            std::snprintf(hbuf, sizeof(hbuf), "%s  |  Pop: %u/%u (Town %u)  |  %s", tname,
                          b.residents, b.max_residents, b.tier_total_residents,
                          b.mood_label.c_str());
        } else {
            std::snprintf(hbuf, sizeof(hbuf), "%s  |  Pop: %u/%u  |  Mood: %s", tname, b.residents,
                          b.max_residents, b.mood_label.c_str());
        }
        c.draw_text(x, y, hbuf, theme::kInk);
        y += 22;

        // G4 + J4: Split Goods vs Public Service needs so Citizen/Merchant/Aristocrat houses never clip public buildings
        if (!b.need_bars.empty()) {
            std::vector<const HouseNeedBar*> goods_bars;
            std::vector<const HouseNeedBar*> pub_bars;
            for (const auto& nb : b.need_bars) {
                if (nb.is_public) {
                    pub_bars.push_back(&nb);
                } else {
                    goods_bars.push_back(&nb);
                }
            }
            const int col_w = 214;
            const std::size_t max_goods = pub_bars.empty() ? 8u : 6u;
            const std::size_t shown = std::min(max_goods, goods_bars.size());
            const int row_step = pub_bars.empty() ? 22 : 20;
            for (std::size_t i = 0; i < shown; ++i) {
                const auto& nb = *goods_bars[i];
                const int col = static_cast<int>(i % 2);
                const int row = static_cast<int>(i / 2);
                const int cx = x + col * (col_w + 12);
                const int cy = y + row * row_step;
                c.draw_text(cx, cy + 2, nb.name.substr(0, 10),
                            nb.forced ? theme::kInk : theme::kInkMuted);
                const Color bar_col = nb.pct >= 75 ? theme::kAccentGreen
                                                   : (nb.pct >= 35 ? theme::kAccentAmber
                                                                   : theme::kAccentRed);
                c.draw_progress_bar(Rect{cx + 88, cy + 3, 82, 12},
                                    static_cast<float>(std::clamp(nb.pct, 0, 100)) / 100.0f,
                                    bar_col);
                char ptxt[12];
                std::snprintf(ptxt, sizeof(ptxt), "%3d%%", std::clamp(nb.pct, 0, 100));
                c.draw_text(cx + 174, cy + 2, ptxt, theme::kInk);
            }
            if (!pub_bars.empty()) {
                const int py = y + static_cast<int>((shown + 1) / 2) * row_step + 4;
                c.draw_text(x, py + 3, "Pub:", theme::kInkMuted);
                int px = x + 36;
                for (std::size_t pi = 0; pi < std::min<std::size_t>(5, pub_bars.size()); ++pi) {
                    const auto& pb = *pub_bars[pi];
                    const Color pc = pb.pct >= 60 ? theme::kAccentGreen
                                                  : (pb.pct >= 25 ? theme::kAccentAmber
                                                                  : theme::kAccentRed);
                    const Rect chip{px, py, 78, 18};
                    c.fill_rect(chip, pc);
                    c.stroke_rect(chip, theme::kTimberDark, 1);
                    char plbl[20];
                    std::snprintf(plbl, sizeof(plbl), "%.4s %d%%", pb.name.c_str(),
                                  std::clamp(pb.pct, 0, 100));
                    c.draw_text_centered(chip, plbl, theme::kCreamText);
                    px += 82;
                }
            }
        } else {
            c.draw_text(x, y, "Needs: " + b.needs_summary, theme::kInkMuted);
        }
    } else if (b.is_inn) {
        // G4: Tavern (sim::Inn) inspector matching Hours 2-4 video (Alcohol stock, Sales, Upkeep)
        char ibuf[128];
        std::snprintf(ibuf, sizeof(ibuf), "Alcohol Stock: %u.%u t  |  Sales Volume: %u",
                      b.inn_alcohol_x10 / 10u, b.inn_alcohol_x10 % 10u, b.inn_sales_revenue);
        c.draw_text(x, y, ibuf, theme::kInk);
        y += 24;
        c.draw_text(x, y + 1, "Tavern Reserve:", theme::kInkMuted);
        const float fill = std::clamp(static_cast<float>(b.inn_alcohol_x10) / 100.0f, 0.0f, 1.0f);
        c.draw_progress_bar(Rect{x + 132, y, 220, 16}, fill,
                            fill >= 0.25f ? theme::kAccentGreen : theme::kAccentAmber);
        y += 24;
        c.draw_text(x, y, "Supplies Settlers & Citizens with Alcohol & Mood.", theme::kInkMuted);
    } else if (b.hunt) {
        c.draw_text(x, y, b.status_badge + "  |  Last 60 s", theme::kInk);
        for (std::size_t i = 0; i < 2; ++i) {
            y += 20;
            const auto& summary = i == 0 ? b.output_summary : b.line2_output_summary;
            const int pct = i == 0 ? b.efficiency_pct : b.efficiency_pct2;
            c.draw_text(x, y, summary + "  " + std::to_string(pct) + "%" +
                                  (b.hunt->storage_full[i] ? "  Storage full" : ""),
                        theme::kInk);
        }
        y += 22;
        if (b.can_toggle_pause)
            production_buttons();
    } else if (b.has_production) {
        // J3: Production Efficiency % + Live Status Badge + Dual-Line Toggle (f_06h10m45s)
        if (b.efficiency_pct >= 0) {
            const int eff = std::clamp(b.efficiency_pct, 0, 100);
            c.draw_text(x, y + 1, "Eff:", theme::kInkMuted);
            const Color ecol = eff >= 65 ? theme::kAccentGreen
                                         : (eff >= 25 ? theme::kAccentAmber : theme::kAccentRed);
            c.draw_progress_bar(Rect{x + 36, y + 1, 130, 14}, static_cast<float>(eff) / 100.0f,
                                ecol);
            char ebuf[96];
            if (b.has_second_line && b.efficiency_pct2 >= 0) {
                std::snprintf(ebuf, sizeof(ebuf), "%3d%% / %3d%%  [%s]", eff,
                              std::clamp(b.efficiency_pct2, 0, 100),
                              b.status_badge.empty() ? "Active" : b.status_badge.c_str());
            } else {
                std::snprintf(ebuf, sizeof(ebuf), "%3d%%  [%s]", eff,
                              b.status_badge.empty() ? "Active" : b.status_badge.c_str());
            }
            const Color stc = (b.status_badge == "Missing Input" || b.status_badge == "Storage Full")
                                  ? theme::kAccentRed
                                  : (b.production_paused ? theme::kAccentAmber : theme::kInk);
            c.draw_text(x + 174, y + 1, ebuf, stc);
            y += 20;
        }
        if (!b.input_summary.empty()) {
            c.draw_text(x, y, "Inputs: " + b.input_summary.substr(0, 46), theme::kInk);
            y += 19;
        }
        std::string out_line = "Out: " + b.output_summary;
        if (b.has_second_line && !b.line2_output_summary.empty()) {
            out_line += "  |  " + b.line2_output_summary;
        }
        c.draw_text(x, y, out_line.substr(0, 52), theme::kInk);
        y += 22;
        production_buttons();
    } else if (b.is_shipyard) {
        // H3 + J5: Dedicated Shipyard Inspector + Direct Docked Ship Repair (f_04h28m00s / f_06h24m15s)
        c.draw_text(x, y, "Commission Vessels (Gold + Wood + Cloth + Ropes):", theme::kInk);
        y += 20;
        if (b.is_own) {
            if (c.button(Rect{x, y, 214, 24}, "Small Trade (1500g, 0c)", in, true,
                         theme::kAccentBlue)) {
                out.actions.push_back(ActSimCommand{sim::make_build_ship_cmd({b.city, 1502u})});
            }
            if (c.button(Rect{x + 222, y, 214, 24}, "Small Warship (1500g, 6c)", in, true,
                         theme::kAccentBlue)) {
                out.actions.push_back(ActSimCommand{sim::make_build_ship_cmd({b.city, 1504u})});
            }
            y += 28;
            if (c.button(Rect{x, y, 214, 24}, "Med Trade (2500g, 4c, R33)", in, true,
                         theme::kAccentBlue)) {
                out.actions.push_back(ActSimCommand{sim::make_build_ship_cmd({b.city, 1505u})});
            }
            if (c.button(Rect{x + 222, y, 214, 24}, "Med Warship (2500g, 8c, R34)", in, true,
                         theme::kAccentBlue)) {
                out.actions.push_back(ActSimCommand{sim::make_build_ship_cmd({b.city, 1506u})});
            }
            y += 28;
            if (c.button(Rect{x, y, 214, 24}, "Large Trade (3500g, 6c, R35)", in, true,
                         theme::kAccentBlue)) {
                out.actions.push_back(ActSimCommand{sim::make_build_ship_cmd({b.city, 1503u})});
            }
            if (c.button(Rect{x + 222, y, 214, 24}, "Large Warship (4000g, 12c, R36)", in, true,
                         theme::kAccentBlue)) {
                out.actions.push_back(ActSimCommand{sim::make_build_ship_cmd({b.city, 1501u})});
            }
            y += 28;
            if (game.allow_golondrina) {
                if (c.button(Rect{x, y, 436, 24}, "La Golondrina (2500g, 2c, R33)", in,
                             b.shipyard_ship_researched[1], theme::kAccentBlue)) {
                    out.actions.push_back(ActSimCommand{
                        sim::make_build_ship_cmd({b.city, sim::kGolondrinaKind})});
                }
                y += 28;
            }
            if (b.docked_damaged_ship.has_value()) {
                char rep_lbl[48];
                std::snprintf(rep_lbl, sizeof(rep_lbl), "Repair Docked Ship (%d%% HP)",
                              std::clamp(b.docked_ship_hp_pct, 0, 99));
                if (c.button(Rect{x, y, 260, 26}, rep_lbl, in, true, theme::kAccentGreen)) {
                    out.actions.push_back(
                        ActSimCommand{sim::make_repair_ship_cmd({*b.docked_damaged_ship})});
                }
            } else {
                c.draw_text(x, y + 4, game.allow_golondrina
                                          ? (is_german() ? "Stapellauf vor dem Hafen."
                                                         : "New ships launch off this harbor.")
                                          : "New ships launch directly off this island's harbor.",
                            theme::kInkMuted);
            }
        }
    } else if (b.is_castle) {
        // K3: Dedicated Fortress / Castle Inspector — all researched military & siege units
        c.draw_text(x, y, "Garrison Recruitment (Weapons/War Machines cut gold cost):", theme::kInk);
        y += 22;
        if (b.is_own) {
            auto has_res = [&](std::uint32_t rid) -> bool {
                if (rid == 0u) return true;
                for (const auto& ri : game.research_items) {
                    if (ri.id == rid) return ri.researched;
                }
                return false;
            };
            struct UnitBtn {
                std::uint32_t kind;
                const char* label;
                std::uint32_t req_res;
            };
            static constexpr UnitBtn kUnits[] = {
                {717u, "Scout (50g+1T)", 0u},
                {700u, "Pikeman (90g)", 0u},
                {704u, "Swordsman (150g)", 1u},
                {701u, "Archer (150g)", 4u},
                {702u, "Lancer (150g)", 3u},
                {705u, "Cavalry (200g)", 6u},
                {709u, "Crossbow (200g)", 9u},
                {708u, "Marksman (220g)", 12u},
                {703u, "Musketeer (190g)", 12u},
                {716u, "Medic (350g)", 54u},
                {706u, "Catapult (300g)", 2u},
                {712u, "Siege Twr (700g)", 5u},
                {710u, "Fld.Cannon (350g)", 21u},
                {711u, "Mortar (400g)", 24u},
            };
            for (std::size_t i = 0; i < std::size(kUnits); ++i) {
                const int col = static_cast<int>(i % 2);
                const int row = static_cast<int>(i / 2);
                const auto& ub = kUnits[i];
                const bool unlocked = has_res(ub.req_res);
                const std::string lbl =
                    unlocked ? std::string(ub.label) : (std::string(ub.label) + " [Tech]");
                if (c.button(Rect{x + col * 220, y + row * 26, 214, 22}, lbl, in, unlocked,
                             unlocked ? theme::kAccentBlue : theme::kButtonNorm)) {
                    out.actions.push_back(
                        ActSimCommand{sim::make_recruit_soldier_cmd({b.city, ub.kind})});
                }
            }
            y += 7 * 26 + 4;
        }
    } else if (b.is_school_or_university) {
        // H2: School / University Research Tree entry (f_05h57m45s)
        char rbuf[96];
        std::snprintf(rbuf, sizeof(rbuf), "Empire Technologies Researched: %u / %zu",
                      game.researched_count, game.research_items.size());
        c.draw_text(x, y, rbuf, theme::kInk);
        y += 24;
        if (b.is_own) {
            if (c.button(Rect{x, y, 240, 28}, "Open Research Tech Tree (U)", in, true,
                         theme::kAccentGreen)) {
                st.overlay = InGameOverlay::ResearchPanel;
            }
            y += 34;
            c.draw_text(x, y,
                        game.has_university
                            ? "University active: Civic, Ship & Military tiers unlocked."
                            : "School active: Tier-1 techs available (Build Univ. for Tier-2).",
                        theme::kInkMuted);
        }
    } else if (b.is_market_or_kontor) {
        char cap_buf[128];
        std::snprintf(cap_buf, sizeof(cap_buf), "Storage Cap: %u t  |  Reserve Locks (Click to Toggle):",
                      b.city_capacity_tons);
        c.draw_text(x, y, cap_buf, theme::kInk);
        y += 22;
        if (b.is_own) {
            // K2: Individual per-material reserve toggles (Tools/Wood/Bricks/Marble, f_09h43m15s)
            struct MatLock {
                sim::GoodsId gid;
                const char* lbl;
                bool denied;
            };
            const MatLock locks[4] = {
                {41u, "Tools", b.deny_tools},
                {42u, "Wood", b.deny_wood},
                {43u, "Bricks", b.deny_bricks},
                {44u, "Marble", b.deny_marble},
            };
            int lx = x;
            for (const auto& ml : locks) {
                const std::string txt = std::string(ml.denied ? "LOCK:" : "OK:") + ml.lbl;
                if (c.button(Rect{lx, y, 106, 22}, txt, in, true,
                             ml.denied ? theme::kAccentRed : theme::kAccentGreen)) {
                    sim::SetTradeFlagCmd tf;
                    tf.city = b.city;
                    tf.mode = 9;
                    tf.goods = ml.gid;
                    tf.value = ml.denied ? 0u : (999u * sim::kTon);
                    out.actions.push_back(ActSimCommand{tf});
                }
                lx += 110;
            }
            y += 28;
            if (c.button(Rect{x, y, 166, 26}, "Open Kontor Trade", in, true, theme::kAccentBlue)) {
                st.overlay = InGameOverlay::KontorPanel;
            }
            if (game.enhanced_rules || game.free_build) {
                std::uint32_t cw = 0u, ct = 0u;
                for (const auto& oc : game.own_cities) {
                    if (oc.ref == b.city) {
                        for (const auto& cg : oc.goods) {
                            if (cg.id == 42u) cw = cg.tons;
                            if (cg.id == 41u) ct = cg.tons;
                        }
                        break;
                    }
                }
                const std::uint32_t next_c = std::min<std::uint32_t>(500u, b.city_capacity_tons + 50u);
                const std::uint32_t delta_c =
                    next_c > b.city_capacity_tons ? (next_c - b.city_capacity_tons) : 0u;
                const bool afford = game.free_build || (game.gold >= 350 && cw >= 12u && ct >= 5u);
                const bool can_up = delta_c > 0u && afford;
                const std::string ulbl =
                    delta_c > 0u ? ("Upgrade +" + std::to_string(delta_c) + "t (350g, 12w, 5t)")
                                 : std::string("Storage Max (500t)");
                if (c.button(Rect{x + 174, y, 256, 26}, ulbl, in, can_up,
                             can_up ? theme::kAccentGreen : theme::kButtonNorm)) {
                    out.actions.push_back(
                        ActSimCommand{sim::make_upgrade_warehouse_cmd({b.city})});
                }
            }
        }
    }

    // Demolish button (bottom-right of inspector)
    if (b.is_own) {
        if (c.button(Rect{p.right() - 134, p.bottom() - 36, 120, 26}, "Demolish", in, true,
                     theme::kAccentRed)) {
            sim::DemolishCmd dc;
            dc.city = b.city;
            dc.tiles.push_back(sim::TileXY{b.tile_x, b.tile_y});
            out.actions.push_back(ActSimCommand{dc});
        }
    }
}

Rect minimap_card_rect(const UiCanvas& c) { return Rect{c.width() - 224, 8, 216, 178}; }

Rect construction_drawer_rect(const UiCanvas& c) {
    const int top = 192;
    const int avail = std::max(220, c.height() - top - 38);
    return Rect{c.width() - 284, top, 276, std::min(avail, 488)};
}

void render_minimap_card(UiCanvas& c, const GameHudView& game, const UiInput& in,
                         UiRenderResult& out) {
    const Rect card = minimap_card_rect(c);
    c.draw_timber_bar(card);
    const Rect map_r{card.x + 8, card.y + 8, card.w - 16, 132};
    c.fill_rect(map_r, Color{18, 56, 94, 245});
    c.stroke_rect(map_r, theme::kGoldBorder, 1);

    const float ww = static_cast<float>(std::max<std::uint32_t>(1, game.minimap.world_w));
    const float wh = static_cast<float>(std::max<std::uint32_t>(1, game.minimap.world_h));
    auto world_to_mm = [&](float tx, float ty) -> std::pair<int, int> {
        // Isometric diamond orientation matching main world camera: u ~ (ty - tx), v ~ (tx + ty)
        const float nx = tx / ww;
        const float ny = ty / wh;
        const float sx = 0.5f + (ny - nx) * 0.48f;
        const float sy = (nx + ny) * 0.48f + 0.02f;
        return {map_r.x + static_cast<int>(sx * static_cast<float>(map_r.w)),
                map_r.y + static_cast<int>(sy * static_cast<float>(map_r.h))};
    };

    // Climate colors matching Polar/Tundra/North/Prairie/Jungle/Steppe/Desert
    static constexpr Color kClimateCol[7] = {
        {215, 228, 238, 255}, {148, 166, 130, 255}, {84, 146, 62, 255}, {118, 162, 66, 255},
        {54, 128, 52, 255},   {176, 152, 82, 255},  {206, 174, 102, 255}};

    for (const auto& isl : game.minimap.islands) {
        const float cx = static_cast<float>(isl.x0) + static_cast<float>(isl.w) * 0.5f;
        const float cy = static_cast<float>(isl.y0) + static_cast<float>(isl.h) * 0.5f;
        const auto [px, py] = world_to_mm(cx, cy);
        const int rw = std::max(
            5, static_cast<int>((static_cast<float>(isl.w) / ww) * static_cast<float>(map_r.w) * 0.65f));
        const int rh = std::max(
            4, static_cast<int>((static_cast<float>(isl.h) / wh) * static_cast<float>(map_r.h) * 0.65f));
        const Rect ir{std::clamp(px - rw / 2, map_r.x + 1, map_r.right() - 2),
                      std::clamp(py - rh / 2, map_r.y + 1, map_r.bottom() - 2),
                      std::min(rw, map_r.right() - std::clamp(px - rw / 2, map_r.x + 1, map_r.right() - 2) - 1),
                      std::min(rh, map_r.bottom() - std::clamp(py - rh / 2, map_r.y + 1, map_r.bottom() - 2) - 1)};
        c.fill_rect(ir, kClimateCol[isl.climate % 7u]);
        if (isl.owner_colour) {
            c.stroke_rect(ir, theme::kPlayerColors[*isl.owner_colour % theme::kPlayerColors.size()], 2);
        }
    }

    // Markers (ships, cities, discovered ores)
    for (const auto& m : game.minimap.markers) {
        const auto [mx, my] = world_to_mm(m.tx, m.ty);
        if (!map_r.contains(mx, my)) {
            continue;
        }
        Color mc = theme::kCreamText;
        int sz = 3;
        if (m.kind == 0) {
            mc = Color{110, 255, 130, 255}; // own ship
            sz = 4;
        } else if (m.kind == 1) {
            mc = theme::kPlayerColors[m.colour % theme::kPlayerColors.size()]; // foreign ship
            sz = 3;
        } else if (m.kind == 2) {
            mc = theme::kGoldBright; // discovered ore
            sz = 3;
        } else {
            mc = theme::kPlayerColors[m.colour % theme::kPlayerColors.size()];
            sz = 4;
        }
        c.fill_rect(Rect{mx - sz / 2, my - sz / 2, sz, sz}, mc);
    }

    // Camera viewport box
    const auto [vx, vy] = world_to_mm(game.minimap.cam_tx, game.minimap.cam_ty);
    const int vw =
        std::clamp(static_cast<int>((game.minimap.view_tiles_w / ww) * static_cast<float>(map_r.w) * 1.4f),
                   12, map_r.w - 4);
    const int vh =
        std::clamp(static_cast<int>((game.minimap.view_tiles_h / wh) * static_cast<float>(map_r.h) * 1.4f),
                   8, map_r.h - 4);
    c.stroke_rect(Rect{std::clamp(vx - vw / 2, map_r.x + 1, map_r.right() - vw - 1),
                       std::clamp(vy - vh / 2, map_r.y + 1, map_r.bottom() - vh - 1), vw, vh},
                  theme::kCreamText, 1);

    // Click or drag inside minimap -> pan camera
    if ((in.mouse_clicked || in.mouse_down) && map_r.contains(in.mouse_x, in.mouse_y)) {
        const float sx = static_cast<float>(in.mouse_x - map_r.x) / static_cast<float>(map_r.w);
        const float sy = static_cast<float>(in.mouse_y - map_r.y) / static_cast<float>(map_r.h);
        const float a = (sx - 0.5f) / 0.48f;   // ny - nx
        const float b = (sy - 0.02f) / 0.48f;  // nx + ny
        const float nx = std::clamp((b - a) * 0.5f, 0.0f, 1.0f);
        const float ny = std::clamp((b + a) * 0.5f, 0.0f, 1.0f);
        out.actions.push_back(ActMinimapPan{nx * ww, ny * wh});
    }

    // Quick-jump & zoom buttons row below minimap
    const int by = map_r.bottom() + 6;
    if (c.button(Rect{card.x + 8, by, 54, 24}, "Ship", in, game.flagship_tile.has_value(),
                 theme::kAccentBlue)) {
        out.actions.push_back(ActJumpToShip{});
    }
    if (c.button(Rect{card.x + 66, by, 62, 24}, "Colony", in, !game.own_cities.empty(),
                 theme::kAccentGreen)) {
        out.actions.push_back(ActJumpToCity{game.selected_city_idx});
    }
    if (c.button(Rect{card.x + 132, by, 36, 24}, "+", in)) {
        out.actions.push_back(ActZoomStep{1});
    }
    if (c.button(Rect{card.x + 172, by, 36, 24}, "-", in)) {
        out.actions.push_back(ActZoomStep{-1});
    }
}

void render_construction_drawer(UiCanvas& c, UiState& st, const GameHudView& game,
                                const UiInput& in, UiRenderResult& out) {
    const Rect p = construction_drawer_rect(c);
    c.draw_parchment_panel(p, "CONSTRUCTION MENU");

    static constexpr const char* kCatShort[8] = {"Pub", "Rd", "Frm", "Crf",
                                                 "Cst", "Min", "Mil", "Dec"};
    int tx = p.x + 8;
    const int ty = p.y + 38;
    for (std::uint8_t k = 0; k < 8; ++k) {
        const Rect tr{tx + (k % 4) * 65, ty + (k / 4) * 24, 62, 22};
        if (c.button(tr, kCatShort[k], in, true,
                     st.build_category == k ? theme::kAccentBlue : theme::kButtonNorm)) {
            st.build_category = k;
            st.build_scroll = 0;
        }
    }

    // Tool controls row: Rotate, Demolish Pickaxe, Cancel
    const int tool_y = ty + 52;
    if (c.button(Rect{p.x + 8, tool_y, 82, 24}, "Rotate R", in)) {
        out.actions.push_back(ActRotateCamera{1});
    }
    if (c.button(Rect{p.x + 94, tool_y, 92, 24}, game.demolish_armed ? "DEMOLISH!" : "Demolish X",
                 in, true, game.demolish_armed ? theme::kAccentRed : theme::kButtonNorm)) {
        out.actions.push_back(ActToggleDemolish{});
    }
    if (c.button(Rect{p.x + 190, tool_y, 78, 24}, "Cancel", in,
                 game.armed_build_type.has_value() || game.demolish_armed)) {
        out.actions.push_back(ActCancelTool{});
    }

    int y = tool_y + 30;
    c.draw_divider(p.x + 8, y, p.w - 16);
    y += 6;

    // Collect items in active category
    std::vector<const BuildCatalogEntry*> items;
    for (const auto& e : game.build_catalog) {
        if (e.category == st.build_category) {
            items.push_back(&e);
        }
    }
    if (p.contains(in.mouse_x, in.mouse_y) && in.wheel_y != 0) {
        st.build_scroll = std::clamp(st.build_scroll - in.wheel_y * 2, 0,
                                     std::max(0, static_cast<int>(items.size()) - 5));
    }

    if (items.empty()) {
        c.draw_text(p.x + 12, y + 12,
                    game.own_cities.empty() ? "Found a Kontor first to build!"
                                            : "No buildings in category.",
                    theme::kInkMuted);
    } else {
        for (std::size_t idx = static_cast<std::size_t>(st.build_scroll); idx < items.size();
             ++idx) {
            if (y + 42 > p.bottom() - 8) {
                break;
            }
            const auto& e = *items[idx];
            const bool armed = game.armed_build_type && *game.armed_build_type == e.type;
            const Rect row{p.x + 8, y, p.w - 16, 38};
            const Color bg = armed ? theme::kAccentGreen
                                   : (e.unlocked ? theme::kParchmentDark : Color{180, 170, 152, 220});
            c.fill_rect(row, bg);
            c.stroke_rect(row, armed ? theme::kGoldBright : theme::kTimberLight, armed ? 2 : 1);

            const std::string title =
                e.unlocked ? e.name.substr(0, 26) : ("[Locked] " + e.name.substr(0, 17));
            c.draw_text(row.x + 6, row.y + 4, title,
                        armed ? theme::kCreamText : (e.unlocked ? theme::kInk : theme::kInkMuted));

            char cbuf[96];
            if (!e.unlocked && !e.unlock_req.empty()) {
                std::snprintf(cbuf, sizeof(cbuf), "%s", e.unlock_req.c_str());
            } else {
                std::snprintf(cbuf, sizeof(cbuf), "%ug %uw %ut %ub  up:%u", e.gold, e.wood, e.tools,
                              e.bricks, e.upkeep);
            }
            c.draw_text(row.x + 6, row.y + 20, cbuf,
                        armed ? theme::kGoldBright : theme::kInkMuted);

            if (e.unlocked && in.mouse_clicked && row.contains(in.mouse_x, in.mouse_y)) {
                out.actions.push_back(ActArmBuild{e.type});
            }
            y += 42;
        }
    }
}

void render_bottom_status_bar(UiCanvas& c, const GameHudView& game) {
    const Rect bar{0, c.height() - 30, c.width(), 30};
    c.draw_timber_bar(bar);

    char res_txt[240];
    std::snprintf(res_txt, sizeof(res_txt), "Empire %lldg (%+lld/m)  Pop %lld",
                  static_cast<long long>(game.gold), static_cast<long long>(game.net_balance),
                  static_cast<long long>(game.total_population));
    std::string resources = res_txt;
    if (!game.own_cities.empty()) {
        const auto& city =
            game.own_cities[std::min(game.selected_city_idx, game.own_cities.size() - 1)];
        const bool compact = bar.w < 1100;
        std::string city_lbl = font_bytes(city.name);
        const std::size_t city_lim = compact ? 12u : 18u;
        if (city_lbl.size() > city_lim) {
            std::size_t cut = city_lim - 3u;
            while (cut > 0 && (static_cast<unsigned char>(city_lbl[cut]) & 0xC0u) == 0x80u) {
                --cut;
            }
            city_lbl = city_lbl.substr(0, cut) + "...";
        }
        std::snprintf(res_txt, sizeof(res_txt),
                      compact ? "  |  %s  Cap %ut  T%u W%u B%u M%u F%u"
                              : "  |  %s  Cap %ut  Tools %u  Wood %u  Bricks %u  Marble %u  Food %u",
                      city_lbl.c_str(), city.capacity_tons, game.stock_tools, game.stock_wood,
                      game.stock_bricks, game.stock_marble, game.stock_food);
        resources += res_txt;
    }

    std::string right_note;
    Color note_col = theme::kCreamText;
    if (game.demolish_armed) {
        right_note = "DEMOLISH MODE (Click building/road, Esc/RClick cancel)";
        note_col = theme::kAccentRed;
    } else if (game.armed_build_type) {
        // K1: Live armed building cost preview + red affordability check (f_09h42m15s / f_10h02m15s)
        const BuildCatalogEntry* armed_e = nullptr;
        for (const auto& e : game.build_catalog) {
            if (e.type == *game.armed_build_type) {
                armed_e = &e;
                break;
            }
        }
        if (armed_e != nullptr) {
            std::string miss;
            auto chk = [&](bool lacking, const char* lbl) {
                if (lacking) {
                    if (!miss.empty()) {
                        miss += ",";
                    }
                    miss += lbl;
                }
            };
            chk(game.gold < static_cast<std::int64_t>(armed_e->gold), "Gold");
            chk(game.stock_tools < armed_e->tools, "Tools");
            chk(game.stock_wood < armed_e->wood, "Wood");
            chk(game.stock_bricks < armed_e->bricks, "Bricks");
            chk(game.stock_marble < armed_e->marble, "Marble");
            char bcost[160];
            std::snprintf(bcost, sizeof(bcost), "Build %s: %ug %ut %uw %ub%s%s",
                          armed_e->name.substr(0, 16).c_str(), armed_e->gold, armed_e->tools,
                          armed_e->wood, armed_e->bricks, miss.empty() ? "" : " [NEED:",
                          miss.empty() ? "" : (miss + "]").c_str());
            right_note = bcost;
            note_col = miss.empty() ? theme::kAccentGreen : theme::kAccentRed;
        } else {
            right_note = "BUILD MODE (Click/Drag on island, R rotate, Esc/RClick cancel)";
        }
    } else if (game.gold < 0) {
        right_note = "Debt limit " + std::to_string(game.debt_limit) + "g";
        note_col = theme::kAccentRed;
    } else if (!game.active_shortages.empty()) {
        note_col = theme::kAccentAmber;
        right_note = "! Shortage: ";
        for (std::size_t i = 0; i < std::min<std::size_t>(3, game.active_shortages.size()); ++i) {
            if (i > 0) {
                right_note += ", ";
            }
            right_note += game.active_shortages[i];
        }
    } else if (!game.active_fertilities.empty()) {
        right_note = "Fertilities: ";
        for (std::size_t i = 0; i < std::min<std::size_t>(4, game.active_fertilities.size()); ++i) {
            if (i > 0) {
                right_note += ", ";
            }
            right_note += game.active_fertilities[i];
        }
    }
    // On small windows use two lines rather than overwriting the local inventory with a warning.
    const bool two_lines = !right_note.empty() &&
        UiCanvas::measure_text(resources) + UiCanvas::measure_text(right_note) + 32 > bar.w;
    c.draw_text(10, bar.y + (two_lines ? 0 : 8), resources,
                game.gold < 0 ? theme::kAccentRed : theme::kGoldBright, 1, true);
    if (!right_note.empty()) {
        const int rw = UiCanvas::measure_text(right_note);
        c.draw_text(two_lines ? 10 : bar.right() - rw - 12, bar.y + (two_lines ? 14 : 8),
                    right_note, note_col, 1, true);
    }
}

void render_diplomacy_panel(UiCanvas& c, UiState& st, const GameHudView& game, const UiInput& in,
                            UiRenderResult& out) {
    const int W = c.width();
    const int H = c.height();
    const bool de = is_german();
    const int pw = std::min(W - 32, 820);
    const Rect p = draggable_panel(c, st, in, {(W - pw) / 2, std::max(54, (H - 460) / 2), pw, 460});
    c.draw_parchment_panel(p, "DIPLOMACY  &  TREATIES");

    int y = p.y + 46;
    const int x = p.x + 16;
    if (game.diplomacy.empty()) {
        c.draw_text_centered(p, tr("No other factions discovered yet."), theme::kInkMuted);
    } else {
        using DipRow = decltype(game.diplomacy)::value_type;
        std::vector<const DipRow*> visible;
        for (const auto& d : game.diplomacy) {
            if (d.id.v != game.local_player) {
                visible.push_back(&d);
            }
        }
        const int max_rows = std::max(1, (p.bottom() - 48 - y) / 38);
        if (p.contains(in.mouse_x, in.mouse_y) && in.wheel_y != 0) {
            st.diplomacy_scroll -= in.wheel_y * 2;
        }
        const int max_scroll = std::max(0, static_cast<int>(visible.size()) - max_rows);
        st.diplomacy_scroll = std::clamp(st.diplomacy_scroll, 0, max_scroll);
        if (max_scroll > 0) {
            const int track_y = p.y + 46;
            const int track_h = std::max(32, p.bottom() - 52 - track_y);
            const Rect track{p.right() - 12, track_y, 6, track_h};
            c.fill_rect(track, Color{42, 32, 22, 180});
            const int thumb_h = std::max(
                18, (track_h * max_rows) / std::max(1, static_cast<int>(visible.size())));
            const int thumb_y =
                track_y + ((track_h - thumb_h) * st.diplomacy_scroll) / std::max(1, max_scroll);
            c.fill_rect(Rect{track.x, thumb_y, track.w, thumb_h}, theme::kGoldBorder);
        }
        for (int vi = st.diplomacy_scroll; vi < static_cast<int>(visible.size()); ++vi) {
            if (y + 38 > p.bottom() - 48) {
                break;
            }
            const auto& d = *visible[static_cast<std::size_t>(vi)];
            const Rect row{x, y, p.w - 32, 36};
            c.fill_rect(row, theme::kParchmentDark);
            c.stroke_rect(row, d.incoming_offers != 0 ? theme::kAccentGreen : theme::kTimberLight, 1);
            const Color swatch = (d.kind == 15u)   ? Color{46, 36, 38, 255}
                                 : (d.kind == 14u) ? Color{156, 108, 48, 255}
                                                   : theme::kPlayerColors[d.colour % theme::kPlayerColors.size()];
            c.fill_rect(Rect{row.x + 6, row.y + 9, 16, 18}, swatch);
            const char* role_tag = (d.kind == 14u)   ? (de ? "Volk" : "Native")
                                   : (d.kind == 15u) ? (de ? "Pirat" : "Pirate")
                                   : (d.kind == 16u) ? (de ? "Venedig" : "Venice")
                                   : (d.kind == 12u) ? (de ? "KI" : "AI")
                                                     : (de ? "Spieler" : "Player");
            std::string short_nm = d.name;
            if (short_nm.size() > 16u) {
                std::size_t cut = 13u;
                while (cut > 0u && (static_cast<unsigned char>(short_nm[cut]) & 0xC0u) == 0x80u) {
                    --cut;
                }
                short_nm = short_nm.substr(0, cut) + "...";
            }
            const std::string name_line = short_nm + " [" + role_tag + "]";
            c.draw_text(row.x + 28, row.y + 5, name_line, theme::kInk);

            // Standing / Attitude bar (0..100) right below faction name
            const Rect bar_bg{row.x + 28, row.y + 22, 160, 7};
            c.fill_rect(bar_bg, Color{38, 30, 22, 220});
            const int fill_w = (bar_bg.w * std::min<int>(100, d.attitude)) / 100;
            const Color bar_col = d.attitude >= 65 ? theme::kAccentGreen
                                  : (d.attitude >= 35 ? theme::kAccentAmber : theme::kAccentRed);
            if (fill_w > 0) {
                c.fill_rect(Rect{bar_bg.x, bar_bg.y, fill_w, bar_bg.h}, bar_col);
            }
            char att_txt[16];
            std::snprintf(att_txt, sizeof(att_txt), "%u", static_cast<unsigned>(d.attitude));
            c.draw_text(bar_bg.right() + 6, row.y + 18, att_txt, theme::kInkMuted);

            const char* st_lbl = !d.alive ? (de ? "BESIEGT" : "DEFEATED")
                                 : (d.at_war ? (de ? "KRIEG" : "WAR")
                                             : (d.alliance ? (de ? "B\xC3\x9CNDNIS" : "ALLY")
                                                           : (d.trade_pact || d.kind == 14u ||
                                                                      d.kind == 16u
                                                                  ? (de ? "HANDEL" : "TRADE")
                                                                  : "NEUTRAL")));
            const Color sc = d.at_war ? theme::kAccentRed
                             : (d.alliance ? theme::kAccentGreen
                                           : (d.trade_pact ? theme::kAccentBlue : theme::kInk));
            c.draw_text(row.x + 258, row.y + 11, st_lbl, sc);

            const bool can_trade_treaty = d.alive && !d.at_war && d.kind != 15u;
            const bool can_ally =
                d.alive && !d.at_war && (d.kind == 8u || d.kind == 11u || d.kind == 12u || d.kind == 13u);
            int bx = row.x + 344;

            if (d.alive && d.incoming_offers != 0u) {
                const sim::DiplomacyKind accept_kind =
                    (d.incoming_offers & sim::kDiplomacyOfferPeace) != 0u
                        ? sim::DiplomacyKind::ProposePeace
                        : ((d.incoming_offers & sim::kDiplomacyOfferAlliance) != 0u
                               ? sim::DiplomacyKind::Alliance
                               : sim::DiplomacyKind::TradeAgreement);
                const char* accept_lbl =
                    accept_kind == sim::DiplomacyKind::ProposePeace
                        ? "Accept Peace"
                        : (accept_kind == sim::DiplomacyKind::Alliance ? "Accept Ally"
                                                                       : "Accept Trade");
                if (c.button(Rect{bx, row.y + 6, 148, 24}, accept_lbl, in, true,
                             theme::kAccentGreen)) {
                    out.actions.push_back(
                        ActSimCommand{sim::make_diplomacy_cmd({d.id, accept_kind, 0})});
                }
                if (c.button(Rect{bx + 154, row.y + 6, 94, 24}, "Decline", in, true,
                             theme::kAccentRed)) {
                    out.actions.push_back(ActSimCommand{
                        sim::make_diplomacy_cmd({d.id, sim::DiplomacyKind::DeclineOffer, 0})});
                }
                bx += 254;
            } else {
                if (d.at_war) {
                    const bool peace_pending =
                        (d.outgoing_offers & sim::kDiplomacyOfferPeace) != 0u;
                    if (c.button(Rect{bx, row.y + 6, 86, 24}, peace_pending ? "Sent.." : "Peace",
                                 in, d.alive && !peace_pending, theme::kAccentGreen)) {
                        out.actions.push_back(ActSimCommand{
                            sim::make_diplomacy_cmd({d.id, sim::DiplomacyKind::ProposePeace, 0})});
                    }
                } else {
                    if (c.button(Rect{bx, row.y + 6, 86, 24}, "War", in, d.alive,
                                 theme::kAccentRed)) {
                        out.actions.push_back(ActSimCommand{
                            sim::make_diplomacy_cmd({d.id, sim::DiplomacyKind::DeclareWar, 0})});
                    }
                }
                bx += 92;
                if (d.trade_pact || d.alliance) {
                    if (c.button(Rect{bx, row.y + 6, 92, 24}, "Break Pact", in, d.alive,
                                 theme::kAccentAmber)) {
                        out.actions.push_back(ActSimCommand{
                            sim::make_diplomacy_cmd({d.id, sim::DiplomacyKind::CancelTreaty, 0})});
                    }
                } else {
                    const bool trade_pending =
                        (d.outgoing_offers & sim::kDiplomacyOfferTrade) != 0u;
                    if (c.button(Rect{bx, row.y + 6, 92, 24}, trade_pending ? "Sent.." : "Trade",
                                 in, can_trade_treaty && !trade_pending && d.kind != 14u &&
                                         d.kind != 16u,
                                 theme::kAccentBlue)) {
                        out.actions.push_back(ActSimCommand{
                            sim::make_diplomacy_cmd({d.id, sim::DiplomacyKind::TradeAgreement, 0})});
                    }
                }
                bx += 98;
                const bool ally_pending =
                    (d.outgoing_offers & sim::kDiplomacyOfferAlliance) != 0u;
                if (d.tribute.empty() && c.button(Rect{bx, row.y + 6, 86, 24}, ally_pending ? "Sent.." : "Ally", in,
                             can_ally && !d.alliance && !ally_pending, theme::kAccentGreen)) {
                    out.actions.push_back(ActSimCommand{
                        sim::make_diplomacy_cmd({d.id, sim::DiplomacyKind::Alliance, 0})});
                }
                bx += 92;
            }
            if (!d.tribute.empty()) {
                // A mission's demand takes the place of the alliance and the gift.
                const int left = row.x + 344 + 92 + 98;
                if (c.button(Rect{left, row.y + 6, row.right() - 6 - left, 24},
                             (de ? "Zahlen: " : "Pay: ") + d.tribute, in,
                             d.alive && d.can_pay_tribute, theme::kAccentAmber)) {
                    out.actions.push_back(ActSimCommand{
                        sim::make_diplomacy_cmd({d.id, sim::DiplomacyKind::PayTribute, 0})});
                }
            } else if (c.button(Rect{row.right() - 82, row.y + 6, 76, 24}, "+500g", in,
                         d.alive && game.gold >= 500, theme::kAccentAmber)) {
                out.actions.push_back(ActSimCommand{
                    sim::make_diplomacy_cmd({d.id, sim::DiplomacyKind::SendTribute, 500})});
            }
            y += 42;
        }
    }

    if (c.button(Rect{p.right() - 146, p.bottom() - 42, 130, 28}, "Close (F11)", in)) {
        st.overlay = InGameOverlay::None;
    }
}

void render_trade_route_panel(UiCanvas& c, UiState& st, const GameHudView& game, const UiInput& in,
                              std::uint64_t now_ms, UiRenderResult& out,
                              const UiIconProvider* icons) {
    const bool de = is_german();
    const Rect p = draggable_panel(c, st, in, trade_route_panel_rect(c, st.use_he_hud));
    c.draw_parchment_panel(p, de ? "HANDELSROUTE" : "TRADE ROUTE");
    if (c.button(Rect{p.right() - 30, p.y + 4, 26, 24}, "X", in, true, theme::kAccentRed)) {
        st.overlay = InGameOverlay::None;
        return;
    }

    // Collect owned Kontors available as ports
    struct PortOpt {
        sim::BuildingId wh;
        sim::IslandId island;
        std::string name;
    };
    std::vector<PortOpt> ports;
    for (const auto& city : game.own_cities) {
        if (city.kontor_id.has_value()) {
            ports.push_back({*city.kontor_id, city.ref.island, city.name});
        }
    }
    for (const auto& fp : game.trade_partner_ports) {
        ports.push_back({fp.first, sim::island_of(fp.first), fp.second});
    }
    auto port_exists = [&](sim::BuildingId wh) -> bool {
        for (const auto& po : ports) {
            if (po.wh == wh) {
                return true;
            }
        }
        return false;
    };
    auto live_island_port = [&](sim::BuildingId wh) -> const PortOpt* {
        const sim::IslandId iid = sim::island_of(wh);
        if (!iid.valid()) {
            return nullptr;
        }
        for (const auto& po : ports) {
            if (po.island == iid) {
                return &po;
            }
        }
        return nullptr;
    };
    auto port_name_of = [&](sim::BuildingId wh) -> std::string {
        for (const auto& po : ports) {
            if (po.wh == wh) {
                return po.name;
            }
        }
        if (const auto* rep = live_island_port(wh)) {
            return rep->name + (de ? " (neu)" : " (rebuilt)");
        }
        return de ? "Kontor fehlt" : "Port missing";
    };

    auto good_name = [&](sim::GoodsId gid) -> std::string {
        for (const auto& [id, name] : game.trade_goods) {
            if (id == gid) {
                return name;
            }
        }
        return "G" + std::to_string(gid);
    };
    auto good_icon = [&](int ix, int iy, int size, sim::GoodsId gid) {
        if (icons != nullptr && icons->good_icon != nullptr) {
            if (const assets::Rgba* picture = icons->good_icon(icons->ctx, gid)) {
                c.blit_rgba_scaled(Rect{ix, iy, size, size}, *picture);
            }
        }
    };
    auto make_empty_draft = [&]() {
        std::vector<sim::FreightStop> empty_stops;
        if (ports.size() >= 2) {
            sim::FreightStop s0;
            s0.warehouse = ports[0].wh;
            sim::FreightStop s1;
            s1.warehouse = ports[1].wh;
            empty_stops = {std::move(s0), std::move(s1)};
        }
        return empty_stops;
    };

    const int x = p.x + 14;
    const int inner_w = p.w - 28;
    int y = p.y + 42;

    if (!game.selected_ship || !game.selected_ship->is_own) {
        c.draw_text_centered(p, de ? "Eigenes Schiff auswählen, um seine Handelsroute festzulegen."
                                : "Select one of your own ships to configure its trade route.",
                             theme::kInkMuted);
    } else if (ports.size() < 2 && !game.selected_ship->has_freight_route) {
        c.draw_text_centered(p, de ? "Eine Route braucht 2 Kontore (eigene oder von Handelspartnern)."
                                : "Found at least 2 Kontors (or sign a Trade Treaty) to create a route.",
                             theme::kInkMuted);
    } else {
        const auto& s = *game.selected_ship;
        // Sync draft when switching ships or first open (never populate fake Spices orders)
        if (!st.route_draft_ship || *st.route_draft_ship != s.id) {
            st.route_draft_ship = s.id;
            st.route_scroll = 0;
            st.route_good_open = false;
            st.route_draft_stops = s.route_stops;
            if (st.route_draft_stops.empty()) {
                st.route_draft_stops = make_empty_draft();
            }
        }

        // Ship & Route Status Header + Pause / Cancel / Smart Auto-Fill / Add Stop
        char hdr[192];
        if (s.has_freight_route) {
            const char* rstat =
                s.freight_failed      ? (de ? "GESTOPPT" : "STOPPED")
                : s.freight_suspended ? (de ? "PAUSE" : "PAUSED")
                                      : (de ? "AKTIV" : "RUNNING");
            if (s.freight_failed && !s.freight_reject_reason.empty()) {
                std::snprintf(hdr, sizeof(hdr), "%s  |  %s: %s (%u/%zu)",
                              s.label.c_str(), rstat, s.freight_reject_reason.c_str(),
                              s.freight_stop_index + 1u,
                              std::max<std::size_t>(1, s.route_stops.size()));
            } else {
                std::snprintf(hdr, sizeof(hdr), de ? "%s  |  %s (Halt %u/%zu, Rundfahrten: %llu)"
                                 : "%s  |  %s (Stop %u/%zu, Cycles: %llu)",
                              s.label.c_str(), rstat, s.freight_stop_index + 1u,
                              std::max<std::size_t>(1, s.route_stops.size()),
                              static_cast<unsigned long long>(s.freight_cycles));
            }
        } else {
            std::snprintf(hdr, sizeof(hdr), de ? "%s  |  Noch keine Route (%zu Halte im Entwurf)"
                                 : "%s  |  No Active Route (Drafting %zu Stops)",
                          s.label.c_str(), st.route_draft_stops.size());
        }
        c.draw_text(x, y, hdr,
                    s.freight_failed ? theme::kAccentRed
                                     : (s.has_freight_route ? theme::kAccentGreen : theme::kInk));
        y += 20;

        const Rect btn_resume{x, y, 134, 24};
        const Rect btn_cancel{x + 142, y, 134, 24};
        const Rect btn_autofill{x + 284, y, 158, 24};
        const Rect btn_addstop{x + 450, y, inner_w - 450, 24};
        const bool is_resume = (s.freight_suspended || s.freight_failed);
        if (c.button(btn_resume, is_resume ? (de ? "Fortsetzen" : "Resume Route")
                                           : (de ? "Pause" : "Pause Route"), in,
                     s.has_freight_route,
                     is_resume ? theme::kAccentGreen : theme::kAccentAmber)) {
            if (is_resume) {
                // First check if the user already repaired the draft stops in the editor.
                bool draft_valid = st.route_draft_stops.size() >= 2;
                bool draft_has_act = false;
                bool draft_diff = (st.route_draft_stops.size() != s.route_stops.size());
                for (std::size_t k = 0; k < st.route_draft_stops.size(); ++k) {
                    if (!port_exists(st.route_draft_stops[k].warehouse)) {
                        draft_valid = false;
                    }
                    if (!st.route_draft_stops[k].actions.empty()) {
                        draft_has_act = true;
                    }
                    if (!draft_diff && st.route_draft_stops[k].warehouse != s.route_stops[k].warehouse) {
                        draft_diff = true;
                    }
                }
                if (draft_valid && draft_has_act && draft_diff) {
                    sim::AssignFreightRouteCmd ac;
                    ac.ship = s.id;
                    ac.stops = st.route_draft_stops;
                    out.actions.push_back(ActSimCommand{ac});
                    st.route_draft_ship.reset();
                } else {
                    // Check if any live route stop's Kontor was upgraded/rebuilt or destroyed.
                    std::vector<sim::FreightStop> rebound = s.route_stops;
                    bool any_missing = false;
                    bool any_rebound = false;
                    std::size_t first_dead_stop = 0;
                    std::string rebound_city;
                    for (std::size_t k = 0; k < rebound.size(); ++k) {
                        if (!port_exists(rebound[k].warehouse)) {
                            if (const auto* rep = live_island_port(rebound[k].warehouse)) {
                                rebound[k].warehouse = rep->wh;
                                rebound[k].dock_x_q8 = 0;
                                rebound[k].dock_y_q8 = 0;
                                any_rebound = true;
                                rebound_city = rep->name;
                            } else {
                                if (!any_missing) {
                                    first_dead_stop = k + 1u;
                                }
                                any_missing = true;
                            }
                        }
                    }
                    if (any_missing) {
                        st.push_toast(
                            de ? ("Halt " + std::to_string(first_dead_stop) +
                                  ": Kontor fehlt. Anderen Hafen w\xC3\xA4hlen, dann \"Route starten\".")
                               : ("Stop " + std::to_string(first_dead_stop) +
                                  ": the warehouse is gone. Pick another port, then \"Apply & Start Route\"."),
                            now_ms, true, 6500, game.game_seconds);
                    } else if (any_rebound) {
                        sim::AssignFreightRouteCmd ac;
                        ac.ship = s.id;
                        ac.stops = std::move(rebound);
                        out.actions.push_back(ActSimCommand{ac});
                        st.route_draft_ship.reset();
                        st.push_toast(
                            (de ? "Route neu verbunden mit Kontor: "
                                : "Rebound route to rebuilt/upgraded Kontor: ") +
                                rebound_city,
                            now_ms, false, 4500, game.game_seconds);
                    } else {
                        sim::ControlFreightRouteCmd cc;
                        cc.ship = s.id;
                        cc.control = sim::FreightControl::Resume;
                        out.actions.push_back(ActSimCommand{cc});
                    }
                }
            } else {
                sim::ControlFreightRouteCmd cc;
                cc.ship = s.id;
                cc.control = sim::FreightControl::Suspend;
                out.actions.push_back(ActSimCommand{cc});
            }
        }
        c.set_tooltip(btn_resume, in,
                      is_resume
                          ? (de ? "Pausierte oder fehlgeschlagene Route fortsetzen (verbindet aufgewertete Kontore automatisch neu)"
                                : "Resume a paused or failed route (auto-rebinds upgraded/rebuilt Kontors)")
                          : (de ? "Aktive Handelsroute pausieren"
                                : "Pause the active trade route"));
        if (c.button(btn_cancel, de ? "Aufheben" : "Cancel Route", in, s.has_freight_route,
                     theme::kAccentRed)) {
            sim::ControlFreightRouteCmd cc;
            cc.ship = s.id;
            cc.control = sim::FreightControl::Cancel;
            out.actions.push_back(ActSimCommand{cc});
            st.route_draft_ship = s.id;
            st.route_draft_stops = make_empty_draft();
        }
        c.set_tooltip(btn_cancel, in,
                      de ? "Aktive Route abbrechen und leeren Entwurf erstellen"
                         : "Cancel the active route and reset to a clean empty draft");
        if (c.button(btn_autofill, de ? "Automatisch" : "Smart Auto-Fill", in, ports.size() >= 2, theme::kAccentBlue)) {
            out.actions.push_back(ActSmartAutoFillRoute{s.id});
            st.route_draft_ship.reset();
        }
        c.set_tooltip(
            btn_autofill, in,
            de ? "Erkennt produzierte Waren der Kolonie-Insel, l\xC3\xA4""dt je 50t und entl\xC3\xA4""dt sie auf der Hauptinsel (erster Kontor)"
               : "Detects goods produced on this colony island, loads 50t of each, and unloads 50t at your main island (first Kontor)");
        if (c.button(btn_addstop, de ? "+ Halt" : "+ Add Stop", in,
                     st.route_draft_stops.size() < 8 && !ports.empty(), theme::kAccentGreen)) {
            sim::FreightStop ns;
            ns.warehouse = ports[st.route_draft_stops.size() % ports.size()].wh;
            st.route_draft_stops.push_back(std::move(ns));
            st.route_scroll = static_cast<int>(st.route_draft_stops.size()); // show it
        }
        c.set_tooltip(btn_addstop, in,
                      de ? "Weiteren Hafen zur Route hinzuf\xC3\xBCgen (max. 8)"
                         : "Append another port stop to this route (up to 8)");
        y += 30;
        c.draw_divider(x, y, inner_w);
        y += 6;

        // The good and the amount that "Load" and "Unload" add
        const std::size_t n_goods = game.trade_goods.size();
        const sim::GoodsId pick_good = st.route_good;
        c.draw_text(x, y + 6, de ? "Ware:" : "Good:", theme::kInkMuted);
        if (c.button(Rect{x + 48, y, 174, 26}, good_name(pick_good), in, true,
                     st.route_good_open ? theme::kAccentBlue : theme::kButtonNorm)) {
            st.route_good_open = !st.route_good_open;
        }
        good_icon(x + 51, y + 3, 20, pick_good);
        c.draw_text(x + 236, y + 6, de ? "Menge:" : "Qty:", theme::kInkMuted);
        const auto tons_button = [&](int bx, const char* label, int by) {
            if (c.button(Rect{bx, y, 38, 26}, label, in)) {
                st.route_tons = static_cast<std::uint32_t>(
                    std::clamp(static_cast<int>(st.route_tons) + by, 1, 500));
            }
        };
        tons_button(x + 290, "-10", -10);
        tons_button(x + 332, "-1", -1);
        c.draw_text_centered(Rect{x + 372, y, 54, 26}, std::to_string(st.route_tons) + " t",
                             theme::kInk);
        tons_button(x + 428, "+1", 1);
        tons_button(x + 470, "+10", 10);
        y += 32;

        constexpr int kCardH = 98;
        const Rect list{x, y, inner_w, std::max(1, (p.bottom() - 44 - y) / kCardH) * kCardH};
        if (st.route_good_open && n_goods > 0) {
            const int columns = 4, cell_w = inner_w / columns;
            const int rows = static_cast<int>((n_goods + 3u) / 4u);
            const int cell_h = std::clamp((p.bottom() - 44 - y) / rows, 18, 36);
            for (std::size_t gi = 0; gi < n_goods; ++gi) {
                const Rect cell{x + static_cast<int>(gi % 4u) * cell_w,
                                y + static_cast<int>(gi / 4u) * cell_h, cell_w - 4, cell_h - 3};
                if (c.button(cell, "", in, true,
                             game.trade_goods[gi].first == st.route_good ? theme::kAccentBlue : theme::kButtonNorm)) {
                    st.route_good = game.trade_goods[gi].first;
                    st.route_good_open = false;
                }
                const int size = std::min(24, cell.h - 2);
                good_icon(cell.x + 4, cell.y + (cell.h - size) / 2, size, game.trade_goods[gi].first);
                c.draw_text(cell.x + 32, cell.y + (cell.h - 14) / 2,
                            font_bytes(game.trade_goods[gi].second, 12), theme::kCreamText);
            }
        } else {
            const int bar_w = list_scroll(c, in, list, kCardH,
                                          static_cast<int>(st.route_draft_stops.size()),
                                          st.route_scroll, st.route_grab);
            const int visible = list.h / kCardH;
            for (int row = 0; row < visible; ++row) {
                const auto si = static_cast<std::size_t>(st.route_scroll + row);
                if (si >= st.route_draft_stops.size()) {
                    break;
                }
                auto& stop = st.route_draft_stops[si];
                const Rect card{x, list.y + row * kCardH, inner_w - bar_w, kCardH - 6};
                c.fill_rect(card, theme::kParchmentDark);
                const bool stop_missing = !port_exists(stop.warehouse);
                c.stroke_rect(card, stop_missing ? theme::kAccentRed : theme::kTimberLight,
                              stop_missing ? 2 : 1);
                c.draw_text(card.x + 8, card.y + 9, std::to_string(si + 1) + ".",
                            stop_missing ? theme::kAccentRed : theme::kInk);
                if (const int step = c.stepper(Rect{card.x + 28, card.y + 4, 204, 24},
                                               font_bytes(port_name_of(stop.warehouse), 12), in,
                                               !ports.empty());
                    step != 0) {
                    const auto n = ports.size();
                    std::size_t at = step > 0 ? n - 1 : 0; // a port that is gone: start at the first
                    for (std::size_t pi = 0; pi < n; ++pi) {
                        if (ports[pi].wh == stop.warehouse) {
                            at = pi;
                            break;
                        }
                    }
                    stop.warehouse = ports[(at + n + (step > 0 ? 1 : n - 1)) % n].wh;
                    stop.dock_x_q8 = 0;
                    stop.dock_y_q8 = 0;
                }
                if (c.button(Rect{card.x + 236, card.y + 4, 22, 24}, "^", in, si > 0)) {
                    std::swap(stop, st.route_draft_stops[si - 1]);
                    break;
                }
                if (c.button(Rect{card.x + 260, card.y + 4, 22, 24}, "v", in,
                             si + 1 < st.route_draft_stops.size())) {
                    std::swap(stop, st.route_draft_stops[si + 1]);
                    break;
                }
                const bool room = stop.actions.size() < 8;
                if (c.button(Rect{card.x + 286, card.y + 4, 66, 24}, de ? "+ Laden" : "+ Load", in,
                             room, theme::kAccentGreen)) {
                    stop.actions.push_back(sim::FreightAction{sim::FreightDirection::LoadTarget,
                                                              pick_good, st.route_tons});
                }
                if (c.button(Rect{card.x + 354, card.y + 4, 90, 24},
                             de ? "+ Entladen" : "+ Unload", in, room, theme::kAccentAmber)) {
                    stop.actions.push_back(sim::FreightAction{sim::FreightDirection::UnloadAmount,
                                                              pick_good, st.route_tons});
                }
                // The orders, 4 beside each other; a click removes one.
                const int chip_w = (card.w - 12) / 4;
                for (std::size_t ai = 0; ai < stop.actions.size(); ++ai) {
                    const Rect chip{card.x + 6 + static_cast<int>(ai % 4u) * chip_w,
                                    card.y + 32 + static_cast<int>(ai / 4u) * 29, chip_w - 4, 27};
                    const auto& act = stop.actions[ai];
                    const bool load = act.direction == sim::FreightDirection::LoadTarget;
                    if (chip.bottom() > card.bottom()) {
                        break;
                    }
                    if (c.button(chip, "", in, true,
                                 load ? theme::kAccentGreen : theme::kAccentAmber)) {
                        stop.actions.erase(stop.actions.begin() + static_cast<std::ptrdiff_t>(ai));
                        break;
                    }
                    good_icon(chip.x + 3, chip.y + 3, 21, act.goods);
                    c.draw_text(chip.x + 28, chip.y + 7,
                                font_bytes((load ? "+" : "-") + std::to_string(act.tons) + "t " +
                                               good_name(act.goods),
                                           static_cast<std::size_t>(std::max(4, (chip.w - 32) / 8))),
                                theme::kCreamText);
                }
                if (stop.actions.empty()) {
                    c.draw_text(card.x + 10, card.y + 42,
                                de ? "Noch keine Waren: Laden oder Entladen antippen"
                                   : "No goods yet: press Load or Unload",
                                theme::kInkMuted);
                }
                if (c.button(Rect{card.right() - 30, card.y + 4, 26, 24}, "X", in,
                             st.route_draft_stops.size() > 2, theme::kAccentRed)) {
                    st.route_draft_stops.erase(st.route_draft_stops.begin() +
                                               static_cast<std::ptrdiff_t>(si));
                    break;
                }
            }
        }

        // Apply Route button (emits real AssignFreightRouteCmd)
        bool has_action = false;
        for (const auto& stop : st.route_draft_stops) {
            if (!stop.actions.empty()) {
                has_action = true;
                break;
            }
        }
        auto draft_uses_good = [&](sim::GoodsId g) {
            for (const auto& stop : st.route_draft_stops) {
                for (const auto& act : stop.actions) {
                    if (act.goods == g) {
                        return true;
                    }
                }
            }
            return false;
        };
        std::uint32_t leftover_holds = 0u;
        bool has_any_cargo = false;
        for (const auto& h : s.holds) {
            if (h.goods != 0u && h.tons > 0u) {
                has_any_cargo = true;
                if (!draft_uses_good(h.goods)) {
                    ++leftover_holds;
                }
            }
        }
        const bool can_apply = st.route_draft_stops.size() >= 2 && has_action;
        const Rect btn_apply{x, p.bottom() - 36, 206, 26};
        if (c.button(btn_apply, de ? "Route starten" : "Apply & Start Route", in, can_apply,
                     theme::kAccentGreen)) {
            sim::AssignFreightRouteCmd ac;
            ac.ship = s.id;
            ac.stops = st.route_draft_stops;
            // If the ship is already docked at a later stop that loads cargo while stop 0 has
            // nothing onboard to unload, rotate the cycle so the ship loads immediately here
            // instead of sailing away empty across the map!
            if (s.nearby_kontor.has_value() && !ac.stops.empty() &&
                ac.stops[0].warehouse != *s.nearby_kontor) {
                auto ship_has_good = [&](sim::GoodsId g) {
                    for (const auto& h : s.holds) {
                        if (h.goods == g && h.tons > 0u) return true;
                    }
                    return false;
                };
                bool stop0_actionable = false;
                for (const auto& act : ac.stops[0].actions) {
                    if (act.direction == sim::FreightDirection::LoadTarget ||
                        ship_has_good(act.goods)) {
                        stop0_actionable = true;
                        break;
                    }
                }
                if (!stop0_actionable) {
                    for (std::size_t k = 1; k < ac.stops.size(); ++k) {
                        if (ac.stops[k].warehouse == *s.nearby_kontor) {
                            const bool has_load = std::any_of(
                                ac.stops[k].actions.begin(), ac.stops[k].actions.end(),
                                [](const sim::FreightAction& a) {
                                    return a.direction == sim::FreightDirection::LoadTarget;
                                });
                            if (has_load) {
                                std::rotate(ac.stops.begin(),
                                            ac.stops.begin() + static_cast<std::ptrdiff_t>(k),
                                            ac.stops.end());
                                const bool de_msg = is_german();
                                st.push_toast(
                                    (de_msg ? "Route startet direkt am aktuellen Hafen: "
                                            : "Route started at docked port: ") +
                                        port_name_of(ac.stops[0].warehouse),
                                    now_ms, false, 4500, game.game_seconds);
                                break;
                            }
                        }
                    }
                }
            }
            out.actions.push_back(ActSimCommand{ac});
            st.route_draft_ship.reset();
        }
        // Only show [Unload All Now] when docked with leftover non-route cargo or when the route
        // is inactive/paused/failed, preventing 1-2s flashes as active route ships pass a Kontor.
        const bool show_unload_btn =
            s.nearby_kontor.has_value() && s.nearby_kontor_is_own &&
            (leftover_holds > 0u ||
             (has_any_cargo && (!s.has_freight_route || s.freight_suspended || s.freight_failed)));
        const Rect btn_unload{x + 216, p.bottom() - 36, 146, 26};
        if (show_unload_btn) {
            if (c.button(btn_unload, de ? "Alles entladen" : "Unload All Now", in, true,
                         theme::kAccentAmber)) {
                for (const auto& h : s.holds) {
                    if (h.goods != 0u && h.tons > 0u) {
                        out.actions.push_back(ActSimCommand{sim::UnloadCmd{
                            s.id, *s.nearby_kontor, h.hold_index, h.goods, h.tons}});
                    }
                }
            }
            c.set_tooltip(btn_unload, in,
                          de ? "Alle geladenen Waren sofort in diesen eigenen Kontor entladen"
                             : "Immediately unload all cargo onboard into this own Kontor");
        } else if (leftover_holds > 0u) {
            char lbuf[64];
            std::snprintf(lbuf, sizeof(lbuf), "%s",
                          de ? "Übrige Ladung wird geleert" : "Leftover cargo is cleared");
            c.draw_text(x + 218, p.bottom() - 28, lbuf, Color{126, 62, 10, 255});
        }
    }

    if (c.button(Rect{p.right() - 108, p.bottom() - 36, 94, 26}, de ? "Zu (T)" : "Close (T)", in)) {
        st.overlay = InGameOverlay::None;
    }
}

const char* research_effect_desc(std::uint32_t id, bool de) {
    switch (id) {
    // Weapons (1..13)
    case 1:
        return de ? "Schaltet Schwertschmiede & Schwertk\xC3\xA4mpfer (Nahkampf-Infanterie) frei."
                  : "Unlocks Swordsmith & Swordsman (durable melee infantry) at the Fortress.";
    case 2:
        return de ? "Schaltet Belagerungswerkstatt & Katapult (Fern-Belagerung gegen Geb\xC3\xA4ude) frei."
                  : "Unlocks Siege Works & Catapult (long-range stone siege vs. buildings/walls).";
    case 3:
        return de ? "Schaltet Waffenschmiede (Lanzen/\xC3\x84xte) & Lanzenknecht (stark gegen Reiter) frei."
                  : "Unlocks Weaponsmith (Lances/Axes) & Lancer (heavy anti-cavalry infantry).";
    case 4:
        return de ? "Schaltet Bogenmacher & Bogensch\xC3\xBCtze (Fernkampf-Infanterie) frei."
                  : "Unlocks Bowyer & Archer (ranged bow infantry) at the Fortress.";
    case 5:
        return de ? "Schaltet Belagerungsturm (gepanzerter Sturmangriff auf Mauern & T\xC3\xBCrme) frei."
                  : "Unlocks Siege Tower (armored assault engine against walls & towers).";
    case 6:
        return de ? "Schaltet Kavallerie (schnelle Reiter mit \xC3\x84xten gegen Fernk\xC3\xA4mpfer) frei."
                  : "Unlocks Cavalry (fast shock horsemen armed with Axes, strong vs. ranged).";
    case 7:
        return de ? "Erh\xC3\xB6ht Schaden von Bogensch\xC3\xBCtzen, Wacht\xC3\xBCrmen & J\xC3\xA4gern (+10% Pfeilschaden)."
                  : "Boosts Archer & Watchtower/Guard Tower arrow damage (+10% piercing power).";
    case 8:
        return de ? "Erh\xC3\xB6ht Reichweite von Bogensch\xC3\xBCtzen (+1 Feld Fernkampfreichweite)."
                  : "Increases Archer firing range (+1 tile bow reach in land combat).";
    case 9:
        return de ? "Schaltet Armbrust-Produktion & Armbrustsch\xC3\xBCtze (hoher R\xC3\xBCstungsdurchschlag) frei."
                  : "Unlocks Crossbow production & Crossbowman (heavy armor-piercing bolts).";
    case 10:
        return de ? "Erh\xC3\xB6ht Reichweite von Armbrustsch\xC3\xBCtzen (+1 Feld Schussreichweite)."
                  : "Increases Crossbowman firing range (+1 tile bolt reach in land combat).";
    case 11:
        return de ? "Bogensch\xC3\xBCtzen richten Bonusschaden gegen Geb\xC3\xA4ude & Schiffe an (Brandpfeile)."
                  : "Archers deal bonus fire damage against enemy buildings & ships.";
    case 12:
        return de ? "Schaltet Musketen beim B\xC3\xBC""chsenmacher sowie Musketiere & Sch\xC3\xBCtzen frei."
                  : "Unlocks Muskets at the Gunsmith, plus Marksman & Musketeer elite troops.";
    case 13:
        return de ? "Schnelleres Nachladen (-20% Ladezeit) f\xC3\xBCr Musketensch\xC3\xBCtzen."
                  : "Faster reload (-20% cooldown) for gunpowder Marksmen in land battles.";
    // Military (17..25)
    case 17:
        return de ? "Schaltet R\xC3\xBCstungsschmiede frei; +15% R\xC3\xBCstungsschutz f\xC3\xBCr alle Infanterie."
                  : "Unlocks Armorer; grants +15% damage mitigation to all Infantry units.";
    case 18:
        return de ? "+15% R\xC3\xBCstungsschutz & h\xC3\xB6here Lebenspunkte f\xC3\xBCr alle Kavallerie-Einheiten."
                  : "Grants +15% armor mitigation & bonus HP to all Cavalry units.";
    case 19:
        return de ? "Schwere Infanterie-Plattenr\xC3\xBCstung (+30% Gesamtschutz & mehr HP f\xC3\xBCr Infanterie)."
                  : "Heavy Infantry plate armor (+30% total damage reduction & extra HP).";
    case 20:
        return de ? "Schwere Kavallerie-R\xC3\xBCstung (+30% Gesamtschutz & mehr HP f\xC3\xBCr Reiter)."
                  : "Heavy Cavalry barding (+30% total damage reduction & extra HP).";
    case 21:
        return de ? "Schaltet Kanonengie\xC3\x9F""erei & Feldkanonen (Land-Artillerie; Schiffskanonen: B\xC3\xBC""chsenmacher)."
                  : "Unlocks Cannon Foundry & Field Cannon (land siege; for ship cannons, build Gunsmith).";
    case 22:
        return de ? "+20% Schaden & h\xC3\xB6here Treffsicherheit f\xC3\xBCr Feldkanonen & Kanonent\xC3\xBCrme."
                  : "+20% cannon firepower & accuracy for Field Cannons and Cannon Towers.";
    case 23:
        return de ? "Explosivgeschosse: erh\xC3\xB6ht Fl\xC3\xA4""chenschaden (Splash) von Feldkanonen & M\xC3\xB6rsern."
                  : "Explosive shells: widens blast splash damage for Field Cannons & Mortars.";
    case 24:
        return de ? "Schaltet M\xC3\xB6rser in Kanonengie\xC3\x9F""erei & Festung (Steilfeuer \xC3\xBC""ber Mauern/H\xC3\xBCgel) frei."
                  : "Unlocks Mortar at Cannon Foundry & Fortress (high-arc artillery over walls/hills).";
    case 25:
        return de ? "+25% Reichweite & Explosionsschaden f\xC3\xBCr M\xC3\xB6rser-Artillerie."
                  : "+25% blast damage & extended bombardment range for Mortars.";
    // Maritime (33..38)
    case 33:
        return de ? "Schaltet Mittleres Handelsschiff (4 Lader\xC3\xA4ume, 200t, 4 Kanonen) in der Werft frei."
                  : "Unlocks Medium Trading Vessel (4 holds, 200t, up to 4 cannons) at Shipyard.";
    case 34:
        return de ? "Schaltet Mittleres Kriegsschiff (8 Kanonen, hohe Panzerung) in der Werft frei."
                  : "Unlocks Medium Warship (up to 8 cannons, strong hull) at the Shipyard.";
    case 35:
        return de ? "Schaltet Gro\xC3\x9F""es Handelsschiff (6 Lader\xC3\xA4ume, 300t, 6 Kanonen) in Gro\xC3\x9F""er Werft frei."
                  : "Unlocks Large Trading Vessel (6 holds, 300t, 6 cannons) at Large Shipyard.";
    case 36:
        return de ? "Schaltet Gro\xC3\x9F""es Kriegsschiff (12 Kanonen, Flaggschiff) in Gro\xC3\x9F""er Werft frei."
                  : "Unlocks Large Warship (up to 12 cannons, flagship hull) at Large Shipyard.";
    case 37:
        return de ? "Verst\xC3\xA4rkter Rumpf: alle eigenen Schiffe erleiden -25% Schaden durch Kanonen & T\xC3\xBCrme."
                  : "Reinforced hulls: all own ships take -25% damage from ship & tower fire.";
    case 38:
        return de ? "Schaltet B\xC3\xBC""chsenmacher (Schiffskanonen f\xC3\xBCr Werft/Schiffe) & +15% Schiffskanonen-Kraft frei."
                  : "Unlocks Gunsmith (produces Ship Cannons for Shipyards/ships) & +15% naval firepower.";
    // Civilian (49..58)
    case 49:
        return de ? "Schaltet Brunnen frei (verringert Brandgefahr in umliegenden Geb\xC3\xA4uden)."
                  : "Unlocks Well (reduces fire risk for surrounding city buildings).";
    case 50:
        return de ? "Schaltet Gro\xC3\x9F""e Weberei frei (doppelte Stoff-Produktion auf einem Grundst\xC3\xBC""ck)."
                  : "Unlocks Large Weaver's Hut (double Cloth output per building footprint).";
    case 51:
        return de ? "Schaltet Feuerwehr frei (entsendet automatisch L\xC3\xB6""schtrupps zu brennenden Geb\xC3\xA4uden)."
                  : "Unlocks Fire Brigade (auto-dispatches firefighters to extinguish city fires).";
    case 52:
        return de ? "Schaltet Tiefbrunnen frei (gro\xC3\x9F""er Brandschutz-Radius von 12 Feldern)."
                  : "Unlocks Deep Well (wide 12-tile fire-prevention radius across dense districts).";
    case 53:
        return de ? "Schaltet Steinbr\xC3\xBC""cke frei (dauerhafte, belastbare Fluss\xC3\xBC""berquerung f\xC3\xBCr Stra\xC3\x9F""en)."
                  : "Unlocks Stone Bridge (durable stone river crossing for city roads & carts).";
    case 54:
        return de ? "Schaltet Medikus-Geb\xC3\xA4ude (heilt Seuchen) & Feld-Medikus in der Festung frei."
                  : "Unlocks Medicus clinic (cures city plagues) & Field Medic at the Fortress.";
    case 55:
        return de ? "Schaltet Bibliothek frei (+10% max. Wissens-Kapazit\xC3\xA4t pro Bibliothek in der Stadt!)."
                  : "Unlocks Library (+10% max Knowledge cap per Library — needed for 60+ Kn techs!).";
    case 56:
        return de ? "Verdoppelt die Heilgeschwindigkeit von Medikus-H\xC3\xA4usern & Feld-Medizi."
                  : "Doubles healing speed for Medicus clinics and Field Medics in combat.";
    case 57:
        return de ? "Schaltet Tiefes Erzbergwerk frei (h\xC3\xB6here Erzf\xC3\xB6rderung & tieferer Vorrat)."
                  : "Unlocks Deep Ore Mine (higher iron/gold extraction output & deeper reserves).";
    case 58:
        return de ? "Schaltet Gerichtshof frei (senkt Kriminalit\xC3\xA4t & st\xC3\xA4rkt Zufriedenheit in der Stadt)."
                  : "Unlocks Courthouse (reduces crime & stabilizes happiness in large cities).";
    default:
        return de ? "Schaltet neue Geb\xC3\xA4ude, Einheiten oder Verbesserungen frei."
                  : "Unlocks new buildings, units, or empire-wide upgrades.";
    }
}

void render_research_panel(UiCanvas& c, UiState& st, const GameHudView& game, const UiInput& in,
                           std::uint64_t now_ms, UiRenderResult& out) {
    const int W = c.width();
    const int H = c.height();
    const bool de = is_german();
    const int pw = std::min(W - 32, 960);
    const int ph = std::min(H - 48, 608);
    const Rect p = draggable_panel(c, st, in, {(W - pw) / 2, std::max(28, (H - ph) / 2), pw, ph});
    c.draw_parchment_panel(p, de ? "SCHULE & HOCHSCHULE  -  FORSCHUNGSBAUM"
                                 : "SCHOOL & UNIVERSITY  -  TECHNOLOGY RESEARCH TREE");

    const int x = p.x + 18;
    const int bw = p.w - 36;
    int y = p.y + 40;

    char st_hdr[256];
    std::snprintf(
        st_hdr, sizeof(st_hdr),
        de ? "Wissen: %lld/%lld  |  [S] Schule: %s  |  [HS] Hochschule: %s  |  Fertig: %u/%zu  |  Gold: %lld"
           : "Knowledge: %lld/%lld  |  [S] School: %s  |  [U] Univ: %s  |  Done: %u/%zu  |  Gold: %lld",
        static_cast<long long>(game.active_knowledge),
        static_cast<long long>(game.active_knowledge_cap),
        game.has_school ? (de ? "Ja" : "Yes") : (de ? "Nein" : "No"),
        game.has_university ? (de ? "Ja" : "Yes") : (de ? "Nein" : "No"), game.researched_count,
        game.research_items.size(), static_cast<long long>(game.gold));
    c.draw_text(x, y, st_hdr, theme::kInk);
    y += 22;

    static constexpr const char* kTechTabsEn[4] = {"Weapons", "Military", "Maritime", "Civilian"};
    static constexpr const char* kTechTabsDe[4] = {"Waffen", "Milit\xC3\xA4r", "Seefahrt",
                                                   "Zivil"};
    const std::uint8_t cur_tab = st.research_category % 4u;
    const int tw = bw / 4;
    for (std::uint8_t ti = 0; ti < 4; ++ti) {
        if (c.tab_button(Rect{x + ti * tw, y, tw - 4, 26},
                         de ? kTechTabsDe[ti] : kTechTabsEn[ti], cur_tab == ti, in)) {
            st.research_category = ti;
        }
    }
    y += 32;

    // Visual branching decision-tree area + expanded 3-line bottom detail strip (effect + blockers).
    const Rect tree_box{x, y, bw, p.bottom() - 114 - y};
    c.fill_rect(tree_box, Color{216, 204, 178, 225});
    c.stroke_rect(tree_box, theme::kTimberLight, 1);

    struct TreeNode {
        const ResearchItemInfo* item = nullptr;
        int col = 0;
        int row = 0;
        Rect rect{};
    };
    std::vector<TreeNode> nodes;
    for (const auto& item : game.research_items) {
        if (item.category == cur_tab) {
            nodes.push_back(TreeNode{&item, 0, 0, {}});
        }
    }
    auto find_node = [&](std::uint32_t tid) -> const TreeNode* {
        for (const auto& n : nodes) {
            if (n.item->id == tid) {
                return &n;
            }
        }
        return nullptr;
    };

    // Assign clean explicit tree grid slots (col, row) per category so every branch, fork, and
    // downstream unlock reads left-to-right like a classic Anno 1503 research tree with zero
    // overlapping lines. Unknown/modded IDs fall back automatically by prerequisite depth.
    int max_cols = 4;
    int max_rows = 4;
    if (cur_tab == 0u) {
        // Weapons (13 techs): root 1 branches into Siege (2->5), Cavalry (3->6), and Ranged
        // (4->7 -> Fire Arrows 11 + Feathered 8->Crossbow 9->Range 10->Musket 12->Wheellock 13).
        max_cols = 6;
        max_rows = 4;
        for (auto& n : nodes) {
            switch (n.item->id) {
            case 1:  n.col = 0; n.row = 1; break;
            case 2:  n.col = 1; n.row = 0; break;
            case 5:  n.col = 2; n.row = 0; break;
            case 3:  n.col = 1; n.row = 1; break;
            case 6:  n.col = 2; n.row = 1; break;
            case 4:  n.col = 1; n.row = 2; break;
            case 7:  n.col = 2; n.row = 2; break;
            case 11: n.col = 3; n.row = 1; break;
            case 8:  n.col = 1; n.row = 3; break;
            case 9:  n.col = 2; n.row = 3; break;
            case 10: n.col = 3; n.row = 3; break;
            case 12: n.col = 4; n.row = 3; break;
            case 13: n.col = 5; n.row = 3; break;
            default: n.col = 4; n.row = 0; break;
            }
        }
    } else if (cur_tab == 1u) {
        // Military (9 techs): 3 branches (Infantry Armor, Cavalry Armor, Field Cannon -> Cal/Mortar)
        max_cols = 4;
        max_rows = 4;
        for (auto& n : nodes) {
            switch (n.item->id) {
            case 17: n.col = 0; n.row = 0; break;
            case 19: n.col = 1; n.row = 0; break;
            case 18: n.col = 0; n.row = 1; break;
            case 20: n.col = 1; n.row = 1; break;
            case 21: n.col = 0; n.row = 2; break;
            case 22: n.col = 1; n.row = 2; break;
            case 23: n.col = 1; n.row = 3; break;
            case 24: n.col = 2; n.row = 3; break;
            case 25: n.col = 3; n.row = 3; break;
            default: n.col = 3; n.row = 0; break;
            }
        }
    } else if (cur_tab == 2u) {
        // Maritime (6 techs): 2 clean 3-stage shipbuilding chains
        max_cols = 3;
        max_rows = 2;
        for (auto& n : nodes) {
            switch (n.item->id) {
            case 33: n.col = 0; n.row = 0; break;
            case 35: n.col = 1; n.row = 0; break;
            case 37: n.col = 2; n.row = 0; break;
            case 38: n.col = 0; n.row = 1; break;
            case 34: n.col = 1; n.row = 1; break;
            case 36: n.col = 2; n.row = 1; break;
            default: n.col = 2; n.row = 1; break;
            }
        }
    } else {
        // Civilian (10 techs): left side shows branching trees (Well -> Fire Brigade / Deep Well;
        // Medicus -> Rapid Healing); right side packs standalone civil unlocks cleanly.
        max_cols = 4;
        max_rows = 3;
        for (auto& n : nodes) {
            switch (n.item->id) {
            case 49: n.col = 0; n.row = 0; break; // Well
            case 51: n.col = 1; n.row = 0; break; // Fire Brigade
            case 52: n.col = 1; n.row = 1; break; // Deep Well [U]
            case 54: n.col = 0; n.row = 2; break; // Medicus
            case 56: n.col = 1; n.row = 2; break; // Rapid Healing [U]
            case 50: n.col = 2; n.row = 0; break; // Large Weaver's Hut
            case 53: n.col = 3; n.row = 0; break; // Stone Bridge
            case 57: n.col = 2; n.row = 1; break; // Deep Ore Mine
            case 55: n.col = 3; n.row = 1; break; // Library [U]
            case 58: n.col = 2; n.row = 2; break; // Courthouse [U]
            default: n.col = 3; n.row = 2; break;
            }
        }
    }

    // Fallback placement for any unmapped/synthetic tech IDs so two unknown IDs never overlap.
    {
        std::vector<bool> occ(static_cast<std::size_t>(max_cols * max_rows), false);
        for (auto& n : nodes) {
            if (n.col >= 0 && n.col < max_cols && n.row >= 0 && n.row < max_rows) {
                const std::size_t slot = static_cast<std::size_t>(n.row * max_cols + n.col);
                if (!occ[slot]) {
                    occ[slot] = true;
                } else {
                    for (int r = 0; r < max_rows; ++r) {
                        for (int col = 0; col < max_cols; ++col) {
                            const std::size_t alt = static_cast<std::size_t>(r * max_cols + col);
                            if (!occ[alt]) {
                                n.col = col;
                                n.row = r;
                                occ[alt] = true;
                                r = max_rows;
                                break;
                            }
                        }
                    }
                }
            }
        }
    }

    const int pad_x = 12;
    const int pad_y = (cur_tab == 3u) ? 24 : 14;
    const int col_gap = (max_cols >= 6) ? 14 : 26;
    const int row_gap = (max_rows >= 4) ? 16 : 24;
    const int cell_w = std::max(108, (tree_box.w - 2 * pad_x - (max_cols - 1) * col_gap) / max_cols);
    const int cell_h =
        std::clamp((tree_box.h - pad_y - 12 - (max_rows - 1) * row_gap) / max_rows, 62, 92);
    const int grid_total_h = max_rows * cell_h + (max_rows - 1) * row_gap;
    const int top_y = tree_box.y + pad_y + std::max(0, (tree_box.h - pad_y - 12 - grid_total_h) / 2);

    if (cur_tab == 3u) {
        const int sep_x = tree_box.x + pad_x + 2 * cell_w + col_gap + col_gap / 2;
        c.draw_line(sep_x, tree_box.y + 8, sep_x, tree_box.bottom() - 8, Color{150, 134, 108, 180});
        c.draw_text(tree_box.x + pad_x, tree_box.y + 6,
                    de ? "Abh\xC3\xA4ngige Zweige" : "Research Branches", theme::kInkMuted);
        c.draw_text(sep_x + 12, tree_box.y + 6,
                    de ? "Einzeltechnologien" : "Standalone Unlocks", theme::kInkMuted);
    }

    for (auto& n : nodes) {
        n.rect = Rect{tree_box.x + pad_x + n.col * (cell_w + col_gap),
                      top_y + n.row * (cell_h + row_gap), cell_w, cell_h};
    }

    // 1. Draw branch connector lines BEFORE cards so cards sit cleanly on top.
    auto draw_thick_line = [&](int x0, int y0, int x1, int y1, Color col) {
        c.draw_line(x0, y0, x1, y1, col);
        if (y0 == y1) {
            c.draw_line(x0, y0 + 1, x1, y1 + 1, col);
        } else {
            c.draw_line(x0 + 1, y0, x1 + 1, y1, col);
        }
    };
    auto draw_arrow_right = [&](int tx, int ty, Color col) {
        c.draw_line(tx - 5, ty - 4, tx, ty, col);
        c.draw_line(tx - 5, ty + 4, tx, ty, col);
        c.draw_line(tx - 5, ty - 3, tx - 1, ty, col);
        c.draw_line(tx - 5, ty + 3, tx - 1, ty, col);
    };
    auto draw_arrow_down = [&](int tx, int ty, Color col) {
        c.draw_line(tx - 4, ty - 5, tx, ty, col);
        c.draw_line(tx + 4, ty - 5, tx, ty, col);
        c.draw_line(tx - 3, ty - 5, tx, ty - 1, col);
        c.draw_line(tx + 3, ty - 5, tx, ty - 1, col);
    };
    for (const auto& child : nodes) {
        for (const std::uint8_t pid : {child.item->pre1, child.item->pre2}) {
            if (pid == 0u) {
                continue;
            }
            const TreeNode* parent = find_node(pid);
            if (parent == nullptr) {
                continue;
            }
            const Color lcol = parent->item->researched
                                   ? (child.item->researched ? theme::kAccentGreen
                                                             : Color{52, 128, 62, 255})
                                   : (parent->item->in_progress ? Color{186, 134, 32, 255}
                                                                : Color{92, 74, 54, 240});
            const int cy = child.rect.y + child.rect.h / 2;
            const int py = parent->rect.y + parent->rect.h / 2;
            if (child.col > parent->col) {
                const int px = parent->rect.right();
                const int cx = child.rect.x;
                const int mid_x = px + (cx - px) / 2;
                draw_thick_line(px, py, mid_x, py, lcol);
                if (py != cy) {
                    draw_thick_line(mid_x, py, mid_x, cy, lcol);
                }
                draw_thick_line(mid_x, cy, cx - 2, cy, lcol);
                draw_arrow_right(cx - 1, cy, lcol);
            } else {
                // Row-wrapped continuation (e.g. Hardened Arrowheads -> Feathered Shafts):
                // drop from parent's bottom-center across the row gap cleanly into child's top-center!
                const int px = parent->rect.x + parent->rect.w / 2;
                const int py_bot = parent->rect.bottom();
                const int cx_mid = child.rect.x + child.rect.w / 2;
                const int mid_y = py_bot + (child.rect.y - py_bot) / 2;
                draw_thick_line(px, py_bot, px, mid_y, lcol);
                draw_thick_line(px, mid_y, cx_mid, mid_y, lcol);
                draw_thick_line(cx_mid, mid_y, cx_mid, child.rect.y - 2, lcol);
                draw_arrow_down(cx_mid, child.rect.y - 1, lcol);
            }
        }
    }

    // 2. Render interactive tech cards & track hovered card for the bottom detail strip.
    const ResearchItemInfo* hovered = nullptr;
    for (const auto& n : nodes) {
        const auto& item = *n.item;
        const Rect& r = n.rect;
        const bool is_hov = r.contains(in.mouse_x, in.mouse_y);
        if (is_hov) {
            hovered = &item;
        }
        const bool has_bldg =
            item.requires_university ? game.has_university : (game.has_school || game.has_university);
        const Color bg =
            item.researched
                ? Color{200, 224, 188, 252}
                : (item.in_progress
                       ? Color{234, 220, 176, 252}
                       : (item.queue_pos > 0u
                              ? Color{202, 224, 236, 252}
                              : (item.can_research ? Color{238, 228, 204, 252}
                                                   : Color{196, 186, 166, 245})));
        const Color bd = is_hov ? Color{214, 164, 48, 255}
                                : (item.researched
                                       ? theme::kAccentGreen
                                       : ((item.in_progress || item.queue_pos > 0u)
                                              ? theme::kAccentBlue
                                              : theme::kTimberLight));
        c.fill_rect(r, bg);
        c.stroke_rect(r, bd, is_hov ? 2 : 1);

        // Compact [U] / [S] badge at top-right so University requirement is NEVER hidden!
        const char* bldg_tag = item.requires_university ? (de ? "HS" : "U") : (de ? "S" : "S");
        const Rect tag_r{r.right() - 22, r.y + 4, 18, 14};
        c.fill_rect(tag_r, has_bldg ? Color{72, 114, 72, 230} : Color{154, 56, 46, 235});
        c.draw_text_centered(tag_r, bldg_tag, Color{255, 248, 232, 255}, 1, false);

        // Tech name wrapped cleanly up to 2 lines inside card width (leaving space for badge).
        const int name_max_w = r.w - 30;
        std::string line1 = item.name;
        std::string line2;
        if (c.measure_text(line1) > name_max_w) {
            std::size_t best_sp = std::string::npos;
            for (std::size_t i = 0; i < line1.size(); ++i) {
                if (line1[i] == ' ' && c.measure_text(line1.substr(0, i)) <= name_max_w) {
                    best_sp = i;
                }
            }
            if (best_sp != std::string::npos) {
                line2 = line1.substr(best_sp + 1);
                line1 = line1.substr(0, best_sp);
            }
        }
        c.draw_text(r.x + 6, r.y + 5, line1, theme::kInk);
        if (!line2.empty()) {
            c.draw_text(r.x + 6, r.y + 18, line2, theme::kInk);
        }

        // Bottom strip inside card: status / progress bar / clickable research button.
        const Rect act_r{r.x + 6, r.bottom() - 24, r.w - 12, 19};
        if (item.researched) {
            c.fill_rect(act_r, Color{172, 206, 158, 230});
            c.draw_text_centered(act_r, de ? "ERFORSCHT" : "RESEARCHED", theme::kAccentGreen);
        } else if (item.in_progress) {
            c.fill_rect(act_r, Color{184, 174, 146, 255});
            const int fill_w = (act_r.w * std::clamp(item.progress_pct, 0, 100)) / 100;
            if (fill_w > 0) {
                c.fill_rect(Rect{act_r.x, act_r.y, fill_w, act_r.h}, Color{72, 132, 186, 235});
            }
            c.stroke_rect(act_r, theme::kAccentBlue, 1);
            char plbl[32];
            std::snprintf(plbl, sizeof(plbl), "%d%%", item.progress_pct);
            c.draw_text_centered(act_r, plbl, Color{255, 250, 238, 255}, 1, true);
        } else if (item.queue_pos > 0u) {
            char qlbl[40];
            std::snprintf(qlbl, sizeof(qlbl), de ? "#%u Warteschlange (X)" : "#%u Queued (Cancel)",
                          static_cast<unsigned>(item.queue_pos));
            if (c.button(act_r, qlbl, in, true, theme::kAccentBlue)) {
                out.actions.push_back(ActSimCommand{sim::make_research_cmd({item.id})});
            }
        } else {
            char blbl[40];
            std::snprintf(blbl, sizeof(blbl), de ? "%u Wi / %ug" : "%u Kn / %ug",
                          item.cost_knowledge, item.cost_gold);
            if (c.button(act_r, blbl, in, item.can_research, theme::kAccentBlue)) {
                out.actions.push_back(ActSimCommand{sim::make_research_cmd({item.id})});
            } else if (!item.can_research && in.mouse_clicked && r.contains(in.mouse_x, in.mouse_y) &&
                       !item.blocker_reason.empty()) {
                st.push_toast(item.name + ": " + item.blocker_reason, now_ms, true, 5500,
                              game.game_seconds);
            }
        }
    }

    // 3. Expanded 3-line bottom detail bar: prerequisites, concrete gameplay benefit/effect,
    // and exact red blocker reason (if locked) or downstream unlocks!
    const Rect info_r{x, p.bottom() - 106, bw, 62};
    c.fill_rect(info_r, theme::kParchmentDark);
    c.stroke_rect(info_r, theme::kTimberLight, 1);
    if (hovered != nullptr) {
        std::string reqs;
        if (!hovered->prereq_name.empty()) {
            reqs = hovered->prereq_name;
        }
        const char* fac = hovered->requires_university ? (de ? "Hochschule" : "University")
                                                       : (de ? "Schule" : "School");
        if (!reqs.empty()) {
            reqs += " + ";
        }
        reqs += fac;

        std::string unlocks;
        for (const auto& other : game.research_items) {
            if (other.pre1 == hovered->id || other.pre2 == hovered->id) {
                if (!unlocks.empty()) {
                    unlocks += ", ";
                }
                unlocks += other.name;
            }
        }
        char line_top[256];
        std::snprintf(line_top, sizeof(line_top),
                      de ? "%s  —  Kosten: %u Wissen, %u Gold  |  Ben\xC3\xB6tigt: %s"
                         : "%s  —  Cost: %u Knowledge, %u Gold  |  Requires: %s",
                      hovered->name.c_str(), hovered->cost_knowledge, hovered->cost_gold,
                      reqs.c_str());
        c.draw_text(info_r.x + 10, info_r.y + 5, line_top, theme::kInk);
        const std::string eff = std::string(de ? "Effekt: " : "Effect: ") +
                                research_effect_desc(hovered->id, de);
        c.draw_text(info_r.x + 10, info_r.y + 23, eff, theme::kTimberDark);
        if (!hovered->researched && !hovered->in_progress && !hovered->can_research &&
            !hovered->blocker_reason.empty()) {
            c.draw_text(info_r.x + 10, info_r.y + 42,
                        (de ? "Blockiert: " : "Locked: ") + hovered->blocker_reason,
                        theme::kAccentRed);
        } else if (!unlocks.empty()) {
            c.draw_text(info_r.x + 10, info_r.y + 42,
                        (de ? "Folge-Technologien: " : "Leads to: ") + unlocks,
                        hovered->researched ? theme::kAccentGreen : theme::kInkMuted);
        } else if (hovered->pre1 == 0u && hovered->pre2 == 0u) {
            c.draw_text(info_r.x + 10, info_r.y + 42,
                        de ? "Einzeltechnologie (keine Vorg\xC3\xA4nger-Technologie n\xC3\xB6tig)"
                           : "Standalone unlock (no prerequisite technology)",
                        hovered->researched ? theme::kAccentGreen : theme::kInkMuted);
        } else {
            c.draw_text(info_r.x + 10, info_r.y + 42,
                        de ? "Abschluss-Verbesserung dieses Forschungszweigs"
                           : "Final upgrade in this research branch",
                        hovered->researched ? theme::kAccentGreen : theme::kInkMuted);
        }
    } else {
        c.draw_text(info_r.x + 10, info_r.y + 6,
                    de ? "Fahre \xC3\xBC""ber eine Technologie f\xC3\xBCr Effekt, Kosten und genaue Voraussetzungen."
                       : "Hover any technology node to see its gameplay effect, cost, and exact requirements.",
                    theme::kInk);
        c.draw_text(info_r.x + 10, info_r.y + 24,
                    de ? "Wissens-Limit steigt mit h\xC3\xB6heren Bev\xC3\xB6lkerungsstufen (Siedler 25, B\xC3\xBCrger 50-70, Kaufleute 90) & Bibliotheken (+10%)."
                       : "Knowledge cap grows with population tier (Settlers 25, Citizens 50-70, Merchants 90) & Libraries (+10% each).",
                    theme::kInkMuted);
        c.draw_text(info_r.x + 10, info_r.y + 42,
                    de ? "Abzeichen: [S] = Schule  |  [HS] = Hochschule (gr\xC3\xBCn = vorhanden, rot = fehlt)  |  Gesperrte Karte anklicken f\xC3\xBCr Grund."
                       : "Badges: [S] = School  |  [U] = University (green = built, red = required)  |  Click any locked tech to see why.",
                    theme::kInkMuted);
    }

    if (c.button(Rect{p.right() - 142, p.bottom() - 36, 124, 26}, "Close (U)", in)) {
        st.overlay = InGameOverlay::None;
    }
}

void render_chronicle_panel(UiCanvas& c, UiState& st, const UiInput& in) {
    const int W = c.width();
    const int H = c.height();
    const Rect p = draggable_panel(c, st, in, {(W - 640) / 2, std::max(54, (H - 420) / 2), 640, 420});
    c.draw_parchment_panel(p, "EMPIRE CHRONICLE  &  ADVISOR ALERTS");

    const Rect list_r{p.x + 18, p.y + 46, p.w - 36, p.h - 102};
    c.fill_rect(list_r, theme::kParchmentDeep);
    c.stroke_rect(list_r, theme::kTimberLight, 1);

    const int vis = std::max(1, list_r.h / 24);
    const int max_s = std::max(0, static_cast<int>(st.event_log.size()) - vis);
    if (list_r.contains(in.mouse_x, in.mouse_y) && in.wheel_y != 0) {
        st.chronicle_scroll -= in.wheel_y * 2;
    }
    st.chronicle_scroll = std::clamp(st.chronicle_scroll, 0, max_s);

    if (st.event_log.empty()) {
        c.draw_text_centered(list_r, "No chronicle events recorded yet.", theme::kInkMuted);
    } else {
        int y = list_r.y + 6;
        for (std::size_t i = static_cast<std::size_t>(st.chronicle_scroll);
             i < st.event_log.size() && y + 22 <= list_r.bottom(); ++i) {
            const auto& e = st.event_log[i];
            const std::string line = "[" + format_time_hms(e.game_seconds) + "]  " + e.text;
            c.draw_text(list_r.x + 10, y, line.substr(0, 72),
                        e.is_alert ? theme::kAccentRed : theme::kInk);
            y += 24;
        }
    }

    if (c.button(Rect{p.right() - 116, p.bottom() - 42, 98, 28}, "Close (L)", in)) {
        st.overlay = InGameOverlay::None;
    }
}

/// The text in lines that fit `width`; a line break in it stays.
std::vector<std::string> wrap_text(std::string_view text, int width) {
    std::vector<std::string> out;
    std::string line;
    std::size_t at = 0;
    while (at <= text.size()) {
        const auto end = std::min(text.find_first_of(" \n", at), text.size());
        const std::string word(text.substr(at, end - at));
        const std::string longer = line.empty() ? word : line + " " + word;
        if (!line.empty() && UiCanvas::measure_text(longer) > width) {
            out.push_back(std::move(line));
            line = word;
        } else {
            line = longer;
        }
        if (end == text.size() || text[end] == '\n') {
            out.push_back(std::move(line));
            line.clear();
        }
        at = end + 1;
    }
    return out;
}

/// The quest log: the task's texts and its goals, each with a box that is ticked when reached.
void render_mission_panel(UiCanvas& c, UiState& st, const GameHudView& game, const UiInput& in) {
    const int w = std::min(c.width() - 24, 640), h = std::min(c.height() - 24, 440);
    const Rect p = draggable_panel(c, st, in, {(c.width() - w) / 2, (c.height() - h) / 2, w, h});
    c.draw_parchment_panel(p, "MISSION GOALS");
    const Rect area{p.x + 18, p.y + 46, p.w - 36, p.h - 102};
    c.fill_rect(area, theme::kParchmentDeep);
    c.stroke_rect(area, theme::kTimberLight, 1);
    constexpr int kLineH = 20, kBox = 14, kIndent = 30, kBarRoom = 40;
    struct Line {
        std::string text;
        MissionLine::Mark mark = MissionLine::Mark::Text;
        bool first = false;
    };
    std::vector<Line> lines;
    for (const auto& m : game.mission_lines) {
        const int indent = m.mark == MissionLine::Mark::Text ? 0 : kIndent;
        bool first = true;
        for (auto& t : wrap_text(m.text, area.w - kBarRoom - indent)) {
            lines.push_back({std::move(t), m.mark, first});
            first = false;
        }
        lines.push_back({});
    }
    const Rect rows{area.x + 4, area.y + 6, area.w - 8, area.h - 12};
    (void)list_scroll(c, in, rows, kLineH, static_cast<int>(lines.size()), st.mission_scroll,
                      st.mission_grab);
    if (lines.empty()) {
        c.draw_text_centered(area, "This game has no mission goals.", theme::kInkMuted);
    }
    int y = rows.y;
    for (std::size_t i = static_cast<std::size_t>(st.mission_scroll);
         i < lines.size() && y + kLineH <= rows.bottom(); ++i, y += kLineH) {
        const auto& l = lines[i];
        const bool done = l.mark == MissionLine::Mark::Done;
        const int x = rows.x + 6 + (l.mark == MissionLine::Mark::Text ? 0 : kIndent);
        if (l.first && l.mark != MissionLine::Mark::Text) {
            const Rect box{rows.x + 10, y + 1, kBox, kBox};
            c.stroke_rect(box, theme::kInk, 1);
            if (done) {
                c.fill_rect(Rect{box.x + 3, box.y + 3, box.w - 6, box.h - 6}, theme::kAccentGreen);
            }
        }
        c.draw_text(x, y, l.text, done ? theme::kInkMuted : theme::kInk);
    }
    if (c.button(Rect{p.right() - 144, p.bottom() - 42, 126, 28}, "Close (J)", in)) {
        st.overlay = InGameOverlay::None;
    }
}

/// A story text of the scenario; the next one follows when it is closed.
void render_story_text(UiCanvas& c, UiState& st, const UiInput& in) {
    const int w = std::min(c.width() - 24, 560);
    constexpr int kLineH = 20;
    const auto lines = wrap_text(st.mission_texts.front(), w - 60);
    const int room = std::max(1, (c.height() - 24 - 120) / kLineH);
    const int shown = std::min(static_cast<int>(lines.size()), room);
    const int h = 120 + shown * kLineH;
    const Rect p{(c.width() - w) / 2, (c.height() - h) / 2, w, h};
    c.draw_parchment_panel(p, "MESSAGE");
    const Rect rows{p.x + 26, p.y + 54, p.w - 48, shown * kLineH};
    (void)list_scroll(c, in, rows, kLineH, static_cast<int>(lines.size()), st.mission_scroll,
                      st.mission_grab);
    for (int i = 0; i < shown; ++i) {
        c.draw_text(rows.x, rows.y + i * kLineH,
                    lines[static_cast<std::size_t>(st.mission_scroll + i)], theme::kInk);
    }
    if (c.button(Rect{p.x + (p.w - 140) / 2, p.bottom() - 46, 140, 32}, "OK", in, true,
                 theme::kAccentGreen)) {
        st.mission_texts.erase(st.mission_texts.begin());
        st.mission_scroll = 0;
    }
}

void render_statistics_panel(UiCanvas& c, UiState& st, const GameHudView& game, const UiInput& in,
                             UiRenderResult& out, const UiIconProvider* icons) {
    const int W = c.width();
    const int H = c.height();
    const int pw = std::clamp(W - 48, 860, 1180);
    const int ph = std::clamp(H - 48, 540, 760);
    const Rect p = draggable_panel(c, st, in, {(W - pw) / 2, std::max(28, (H - ph) / 2), pw, ph});
    c.draw_parchment_panel(p, "EMPIRE STATISTICS  -  STORAGE, PREDICTIONS & FINANCES (F2 / TAB)");

    auto draw_good_ico = [&](int ix, int iy, int sz, sim::GoodsId gid) {
        if (icons != nullptr && icons->good_icon != nullptr && gid != 0u) {
            if (const assets::Rgba* sp = icons->good_icon(icons->ctx, gid)) {
                c.blit_rgba_scaled(Rect{ix, iy, sz, sz}, *sp);
            }
        }
    };
    auto draw_bldg_ico = [&](int ix, int iy, int sz, sim::TypeId tid) {
        if (icons != nullptr && icons->building_icon != nullptr && tid.v != 0u) {
            if (const assets::Rgba* sp = icons->building_icon(icons->ctx, tid)) {
                c.blit_rgba_scaled(Rect{ix, iy, sz, sz}, *sp);
            }
        }
    };
    auto draw_ship_ico = [&](int ix, int iy, int sz) {
        if (icons != nullptr && icons->ship_icon != nullptr) {
            if (const assets::Rgba* sp = icons->ship_icon(icons->ctx)) {
                c.blit_rgba_scaled(Rect{ix, iy, sz, sz}, *sp);
            }
        }
    };
    auto trend_sym = [](std::int8_t tr) -> const char* {
        return tr > 0 ? "^" : (tr < 0 ? "v" : "=");
    };
    auto trend_col = [](std::int8_t tr) -> Color {
        return tr > 0 ? theme::kAccentGreen : (tr < 0 ? theme::kAccentRed : theme::kInkMuted);
    };
    auto draw_labeled_chart = [&](Rect r, std::span<const float> vals, bool zero_split,
                                  std::uint32_t h_min, const char* unit_suffix) {
        c.fill_rect(r, theme::kParchment);
        c.stroke_rect(r, theme::kTimberLight, 1);
        const int pad_l = 58, pad_r = 8, pad_t = 8, pad_b = 18;
        const Rect plot{r.x + pad_l, r.y + pad_t, std::max(40, r.w - pad_l - pad_r),
                        std::max(28, r.h - pad_t - pad_b)};
        c.fill_rect(plot, Color{246, 238, 218, 255});
        c.stroke_rect(plot, theme::kParchmentDeep, 1);
        if (vals.size() < 2u) {
            c.draw_text_centered(plot, tr("Collecting history..."), theme::kInkMuted);
            return;
        }
        float lo = vals.front(), hi = vals.front();
        for (float v : vals) {
            lo = std::min(lo, v);
            hi = std::max(hi, v);
        }
        if (zero_split) {
            lo = std::min(lo, 0.0f);
            hi = std::max(hi, 0.0f);
        }
        if (hi - lo < 1.0f) {
            hi += 1.0f;
            lo -= 1.0f;
        }
        const float span = hi - lo;
        auto y_of = [&](float v) {
            const float f = std::clamp((v - lo) / span, 0.0f, 1.0f);
            return plot.bottom() - 2 - static_cast<int>(f * static_cast<float>(plot.h - 4));
        };
        // Subtle horizontal gridlines
        for (int g = 1; g <= 2; ++g) {
            const int gy = plot.y + (plot.h * g) / 3;
            c.draw_line(plot.x + 1, gy, plot.right() - 2, gy, Color{224, 212, 186, 255});
        }
        const int y_base = zero_split ? y_of(0.0f) : (plot.bottom() - 2);
        if (zero_split) {
            c.draw_line(plot.x + 1, y_base, plot.right() - 2, y_base, Color{110, 96, 78, 255});
        }
        const std::size_t n = vals.size();
        const std::size_t pw_span = static_cast<std::size_t>(std::max(1, plot.w - 3));
        for (std::size_t i = 0; i + 1 < n; ++i) {
            const int x0 = plot.x + 1 + static_cast<int>((i * pw_span) / (n - 1));
            const int x1 = plot.x + 1 + static_cast<int>(((i + 1) * pw_span) / (n - 1));
            const int y0 = y_of(vals[i]);
            const int y1 = y_of(vals[i + 1]);
            const bool pos = !zero_split || ((vals[i] + vals[i + 1]) * 0.5f >= 0.0f);
            const Color fill_c =
                !zero_split ? Color{44, 108, 168, 56}
                            : (pos ? Color{48, 152, 68, 68} : Color{188, 52, 48, 68});
            const Color line_c =
                !zero_split ? theme::kAccentBlue
                            : (pos ? theme::kAccentGreen : theme::kAccentRed);
            for (int px = x0; px <= x1; ++px) {
                const float t = (x1 > x0) ? static_cast<float>(px - x0) / static_cast<float>(x1 - x0)
                                          : 0.0f;
                const int py = static_cast<int>(
                    std::lround(static_cast<float>(y0) + static_cast<float>(y1 - y0) * t));
                const int fy0 = std::min(py, y_base);
                const int fy1 = std::max(py, y_base);
                if (fy1 > fy0) {
                    c.fill_rect(Rect{px, fy0, 1, fy1 - fy0}, fill_c);
                }
            }
            c.draw_line(x0, y0, x1, y1, line_c);
            c.draw_line(x0, std::max(plot.y + 1, y0 - 1), x1, std::max(plot.y + 1, y1 - 1), line_c);
        }
        // Y-axis labels (max, 0 if split, min) and X-axis labels
        char b_hi[24], b_lo[24], b_xmin[16];
        std::snprintf(b_hi, sizeof(b_hi), "%.0f%s", hi, unit_suffix);
        std::snprintf(b_lo, sizeof(b_lo), "%.0f%s", lo, unit_suffix);
        std::snprintf(b_xmin, sizeof(b_xmin), "-%um", h_min);
        c.draw_text(r.x + 4, plot.y - 2, b_hi, theme::kInkMuted);
        c.draw_text(r.x + 4, plot.bottom() - 12, b_lo, theme::kInkMuted);
        if (zero_split && y_base > plot.y + 14 && y_base < plot.bottom() - 14) {
            c.draw_text(r.x + 4, y_base - 6, "0", theme::kInk);
        }
        c.draw_text(plot.x, plot.bottom() + 2, b_xmin, theme::kInkMuted);
        c.draw_text(plot.right() - 26, plot.bottom() + 2, tr("Now"), theme::kInkMuted);
    };

    const auto& s = game.stats;
    const int x = p.x + 18;
    const int bw = p.w - 36;
    int y = p.y + 42;

    // 1. Island Scope Selector (All Islands | Selective Island #1..#N)
    const std::string_view scope_lbl = tr("Scope:");
    c.draw_text(x, y + 5, scope_lbl, theme::kInk);
    int sx = x + std::max(56, UiCanvas::measure_text(scope_lbl) + 10);
    const int all_btn_w = std::max(108, UiCanvas::measure_text(tr("All Islands")) + 20);
    if (c.button(Rect{sx, y, all_btn_w, 24}, "All Islands", in, true,
                 st.stats_city_filter < 0 ? theme::kAccentBlue : theme::kButtonNorm)) {
        st.stats_city_filter = -1;
        st.stats_scroll = 0;
    }
    sx += all_btn_w + 4;
    const std::size_t n_cities = s.populated ? s.city_names.size() : game.own_cities.size();
    const int room = p.right() - 18 - sx;
    const bool paged = static_cast<int>(n_cities) > room / 108;
    const int visible = std::max(1, (room - (paged ? 60 : 0)) / 108);
    const int max_first = std::max(0, static_cast<int>(n_cities) - visible);
    st.stats_first_city = std::clamp(st.stats_first_city, 0, max_first);
    if (paged) {
        if (c.button(Rect{sx, y, 26, 24}, "<", in, st.stats_first_city > 0)) {
            st.stats_first_city = std::max(0, st.stats_first_city - visible);
        }
        sx += 30;
        if (c.button(Rect{sx + visible * 108, y, 26, 24}, ">", in,
                     st.stats_first_city < max_first)) {
            st.stats_first_city = std::min(max_first, st.stats_first_city + visible);
        }
    }
    const auto end_city =
        std::min(n_cities, static_cast<std::size_t>(st.stats_first_city + visible));
    for (std::size_t ci = static_cast<std::size_t>(st.stats_first_city); ci < end_city; ++ci) {
        const std::string lbl =
            font_bytes(s.populated ? s.city_names[ci] : game.own_cities[ci].name, 12);
        const bool sel = (st.stats_city_filter == static_cast<int>(ci));
        if (c.button(Rect{sx, y, 104, 24}, lbl, in, true,
                     sel ? theme::kAccentBlue : theme::kButtonNorm)) {
            st.stats_city_filter = static_cast<int>(ci);
            st.stats_scroll = 0;
        }
        sx += 108;
    }
    y += 30;

    // 2. Prediction Horizon Selector (1m | 5m default | 10m | 15m | 30m | 60m) + Live Summary
    static constexpr const char* kHorLabels[6] = {"1m", "5m", "10m", "15m", "30m", "60m"};
    const std::string_view pred_lbl = tr("Predict:");
    c.draw_text(x, y + 5, pred_lbl, theme::kInk);
    int hx = x + std::max(68, UiCanvas::measure_text(pred_lbl) + 12);
    for (std::uint8_t hi = 0; hi < 6u; ++hi) {
        const bool active = (st.stats_horizon_idx == hi);
        if (c.button(Rect{hx, y, 48, 24}, kHorLabels[hi], in, true,
                     active ? theme::kAccentGreen : theme::kButtonNorm)) {
            st.stats_horizon_idx = hi;
        }
        hx += 52;
    }
    const std::uint32_t hmin = st.stats_horizon_minutes();
    const std::int64_t live_net = s.populated ? s.empire_net_per_min : game.net_balance;
    const std::int64_t pred_gold_d =
        s.populated ? s.predicted_gold_delta : live_net * static_cast<std::int64_t>(hmin);
    const std::int8_t live_gold_dir = live_net > 0 ? 1 : (live_net < 0 ? -1 : 0);
    const bool de_stats = is_german();
    char hdr_sum[180];
    std::snprintf(hdr_sum, sizeof(hdr_sum),
                  "%s %lldg  %s %+lld/m  +%um %+lldg  |  %s %lld",
                  de_stats ? "Reich" : "Empire",
                  static_cast<long long>(s.populated ? s.gold : game.gold),
                  trend_sym(live_gold_dir), static_cast<long long>(live_net), hmin,
                  static_cast<long long>(pred_gold_d),
                  s.populated && s.city_filter >= 0
                      ? (de_stats ? "Stadt-Einw." : "Local pop")
                      : (de_stats ? "Einw." : "Pop"),
                  static_cast<long long>(s.populated ? s.scoped_population : game.total_population));
    c.draw_text(hx + 10, y + 5, hdr_sum, theme::kInk);
    y += 32;

    // 3. Five Main Tabs
    static constexpr const char* kStatTabs[5] = {
        "Goods & Forecast", "Finances", "Population", "Production Chains", "Fleet & Routes"};
    const std::uint8_t cur_tab = st.stats_tab % 5u;
    const int tw = bw / 5;
    for (std::uint8_t ti = 0; ti < 5u; ++ti) {
        if (c.tab_button(Rect{x + ti * tw, y, tw - 4, 26}, kStatTabs[ti], cur_tab == ti, in)) {
            st.stats_tab = ti;
            st.stats_scroll = 0;
        }
    }
    y += 32;

    const Rect body{x, y, bw, p.bottom() - 48 - y};
    c.fill_rect(body, theme::kParchmentDeep);
    c.stroke_rect(body, theme::kTimberLight, 1);

    if (cur_tab == 0u) {
        // --- TAB 0: GOODS STORAGE, LIVE TREND & HORIZON FORECAST ---
        int ty = body.y + 6;
        static constexpr const char* kSortLbl[8] = {
            "Sort: Deficit", "Sort: Stock", "Sort: Name", "Sort: Prod",
            "Sort: Cons", "Sort: Forecast", "Sort: Projected", "Sort: Status"};
        static constexpr bool kDefaultAsc[8] = {true, false, true, false, false, true, false, true};
        const std::uint8_t cur_sort = st.stats_goods_sort % 8u;
        if (c.button(Rect{body.x + 8, ty, 134, 22}, kSortLbl[cur_sort], in)) {
            st.stats_goods_sort = static_cast<std::uint8_t>((cur_sort + 1u) % 3u);
            st.stats_goods_sort_asc = kDefaultAsc[st.stats_goods_sort];
        }
        if (c.button(Rect{body.x + 148, ty, 178, 22},
                     st.stats_only_active_goods ? "Filter: Active Flow" : "Filter: All Goods", in)) {
            st.stats_only_active_goods = !st.stats_only_active_goods;
            st.stats_scroll = 0;
        }
        char win_buf[128];
        std::snprintf(win_buf, sizeof(win_buf),
                      de_stats ? "NETTO/m = PROD - VERBR (^ hoch / v runter) | PROG +%um (%llus)"
                               : "LIVE/m = net (PROD - CONS) (^ up / v down) | PRED +%um (%llus)",
                      hmin, static_cast<unsigned long long>(s.sampled_window_sec));
        c.draw_text(body.x + 334, ty + 4, win_buf, theme::kInkMuted);
        ty += 26;

        const int table_w = std::max(780, body.w - 20);
        const int cx_good = body.x + 10;
        const int cx_stock = cx_good + (table_w * 20) / 100;
        const int cx_live = cx_good + (table_w * 37) / 100;
        const int cx_prod = cx_good + (table_w * 49) / 100;
        const int cx_cons = cx_good + (table_w * 59) / 100;
        const int cx_pred = cx_good + (table_w * 69) / 100;
        const int cx_proj = cx_good + (table_w * 80) / 100;
        const int cx_stat = cx_good + (table_w * 89) / 100;
        char pred_hdr[24];
        std::snprintf(pred_hdr, sizeof(pred_hdr), "%s %um", de_stats ? "PROG" : "PRED", hmin);
        auto col_hdr = [&](int cx_col, int next_cx, std::string_view lbl, std::uint8_t sort_id,
                           const char* tip_en = nullptr, const char* tip_de = nullptr) {
            const Rect hr{cx_col - 3, ty - 2, std::max(36, next_cx - cx_col - 2), 18};
            const bool active = (cur_sort == sort_id);
            const bool hov = hr.contains(in.mouse_x, in.mouse_y);
            if (hov || active) {
                c.fill_rect(hr, active ? Color{220, 206, 174, 255} : Color{236, 224, 198, 255});
            }
            if (hov && (tip_en != nullptr || tip_de != nullptr)) {
                c.set_tooltip(hr, in, de_stats && tip_de ? tip_de : (tip_en ? tip_en : ""));
            }
            if (hov && in.mouse_clicked) {
                if (active) {
                    st.stats_goods_sort_asc = !st.stats_goods_sort_asc;
                } else {
                    st.stats_goods_sort = sort_id;
                    st.stats_goods_sort_asc = kDefaultAsc[sort_id];
                }
            }
            std::string txt(lbl);
            if (active) {
                txt += st.stats_goods_sort_asc ? " ^" : " v";
            }
            c.draw_text(cx_col, ty, txt, active ? theme::kAccentBlue : theme::kInk);
        };
        col_hdr(cx_good, cx_stock, tr("GOOD"), 2u);
        col_hdr(cx_stock, cx_live, tr("STOCK / CAP"), 1u);
        col_hdr(cx_live, cx_prod, tr("LIVE/m"), 0u,
                "Structural net rate at current tick (PROD/m - CONS/m).",
                "Struktureller Nettofluss zum aktuellen Tick (PROD/m - VERBR/m).");
        col_hdr(cx_prod, cx_cons, tr("PROD/m"), 3u);
        col_hdr(cx_cons, cx_pred, tr("CONS/m"), 4u);
        col_hdr(cx_pred, cx_proj, pred_hdr, 5u,
                "Blended forecast over selected horizon (includes up to 45% observed flow after 30s, clamped to capacity).",
                "Mischprognose f\xC3\xBCr den gew\xC3\xA4hlten Horizont (bis zu 45% beobachteter Fluss ab 30s, auf Lager begrenzt).");
        col_hdr(cx_proj, cx_stat, tr("PROJ"), 6u,
                "Projected stock at horizon end (current stock + displayed change).",
                "Erwarteter Bestand am Horizontende (Bestand + angezeigte \xC3\x84nderung).");
        col_hdr(cx_stat, body.right() - 6, tr("STATUS"), 7u);
        ty += 18;
        c.draw_divider(body.x + 6, ty, body.w - 12);
        ty += 4;

        std::vector<const StatsGoodRow*> rows;
        rows.reserve(s.goods.size());
        for (const auto& gr : s.goods) {
            const bool has_flow =
                gr.prod_live_tpm > 0.005f || gr.cons_workshop_tpm > 0.005f ||
                gr.cons_pop_tpm > 0.005f || std::fabs(gr.predicted_delta_tons) > 0.05f ||
                gr.producer_count > 0u || gr.blocked_input_count > 0u ||
                gr.blocked_full_count > 0u;
            if (st.stats_only_active_goods && !has_flow) {
                continue;
            }
            rows.push_back(&gr);
        }
        if (rows.empty() && st.stats_only_active_goods) {
            // Early game before any producer/consumer: fall back to stocked goods.
            for (const auto& gr : s.goods) {
                if (gr.stock_tons > 0.05f) {
                    rows.push_back(&gr);
                }
            }
        }
        auto status_rank = [&](const StatsGoodRow& gr) -> int {
            const float ct = gr.cons_workshop_tpm + gr.cons_pop_tpm;
            if (gr.stock_tons < 0.01f && ct > 0.005f) return 0;
            if (gr.blocked_input_count > 0u) return 1;
            if (gr.minutes_to_empty > 0.0f && gr.minutes_to_empty <= static_cast<float>(hmin)) return 2;
            if (gr.minutes_to_empty > 0.0f && gr.minutes_to_empty <= static_cast<float>(hmin * 2u)) return 3;
            if (gr.blocked_full_count > 0u) return 4;
            if (gr.minutes_to_full > 0.0f && gr.minutes_to_full <= static_cast<float>(hmin)) return 5;
            return 6;
        };
        const bool asc = st.stats_goods_sort_asc;
        const std::uint8_t sort_col = st.stats_goods_sort % 8u;
        std::sort(rows.begin(), rows.end(), [&](const StatsGoodRow* a, const StatsGoodRow* b) {
            auto cmp_f = [&](float av, float bv) -> int {
                if (std::fabs(av - bv) <= 0.005f) return 0;
                return av < bv ? -1 : 1;
            };
            int c0 = 0;
            switch (sort_col) {
            case 0u:
                c0 = cmp_f(a->net_struct_tpm, b->net_struct_tpm);
                if (c0 == 0) c0 = cmp_f(a->predicted_delta_tons, b->predicted_delta_tons);
                break;
            case 1u:
                c0 = cmp_f(a->stock_tons, b->stock_tons);
                break;
            case 2u:
                c0 = a->name < b->name ? -1 : (a->name > b->name ? 1 : 0);
                break;
            case 3u:
                c0 = cmp_f(a->prod_live_tpm, b->prod_live_tpm);
                break;
            case 4u:
                c0 = cmp_f(a->cons_workshop_tpm + a->cons_pop_tpm,
                           b->cons_workshop_tpm + b->cons_pop_tpm);
                break;
            case 5u:
                c0 = cmp_f(a->predicted_delta_tons, b->predicted_delta_tons);
                break;
            case 6u:
                c0 = cmp_f(a->predicted_stock_tons, b->predicted_stock_tons);
                break;
            case 7u: {
                const int ra = status_rank(*a);
                const int rb = status_rank(*b);
                c0 = ra < rb ? -1 : (ra > rb ? 1 : 0);
                break;
            }
            default:
                break;
            }
            if (c0 != 0) {
                return asc ? (c0 < 0) : (c0 > 0);
            }
            return a->name < b->name;
        });

        const Rect list_r{body.x + 4, ty, body.w - 8, body.bottom() - ty - 4};
        const int row_h = 26;
        const int vis = std::max(1, list_r.h / row_h);
        const int max_scroll = std::max(0, static_cast<int>(rows.size()) - vis);
        if (list_r.contains(in.mouse_x, in.mouse_y) && in.wheel_y != 0) {
            st.stats_scroll = std::clamp(st.stats_scroll - in.wheel_y * 2, 0, max_scroll);
        }
        st.stats_scroll = std::clamp(st.stats_scroll, 0, max_scroll);

        c.set_clip(list_r);
        if (rows.empty()) {
            c.draw_text_centered(list_r,
                                 tr("Found a settlement to track live island storage & predictions."),
                                 theme::kInkMuted);
        } else {
            int ry = list_r.y;
            for (int i = st.stats_scroll;
                 i < static_cast<int>(rows.size()) && ry + row_h <= list_r.bottom() + 2; ++i) {
                const StatsGoodRow& gr = *rows[static_cast<std::size_t>(i)];
                const Rect rr{list_r.x, ry, list_r.w - 8, row_h - 2};
                const bool hover_good = rr.contains(in.mouse_x, in.mouse_y);
                c.fill_rect(rr, hover_good ? Color{252, 240, 207, 255} :
                            ((i & 1) ? theme::kParchment : Color{234, 224, 198, 255}));

                const float cons_tot = gr.cons_workshop_tpm + gr.cons_pop_tpm;
                const float live_net_g = gr.net_struct_tpm;
                const float disp_stock = std::round(gr.stock_tons * 10.0f) / 10.0f;
                const float disp_proj = std::round(gr.predicted_stock_tons * 10.0f) / 10.0f;
                const float disp_delta = disp_proj - disp_stock;
                const float proj_rate =
                    gr.proj_rate_tpm != 0.0f
                        ? gr.proj_rate_tpm
                        : (hmin > 0u ? gr.predicted_delta_tons / static_cast<float>(hmin) : 0.0f);
                const bool at_cap_full =
                    (gr.capacity_tons > 0u &&
                     disp_stock >= static_cast<float>(gr.capacity_tons) - 0.05f &&
                     proj_rate > 0.005f);

                const std::int8_t g_tr = gr.live_trend;
                char eta_buf[24] = "OK";
                Color status_col = theme::kInkMuted;
                if (gr.stock_tons < 0.01f && cons_tot > 0.005f) {
                    std::snprintf(eta_buf, sizeof(eta_buf), de_stats ? "LEER" : "EMPTY");
                    status_col = theme::kAccentRed;
                } else if (gr.blocked_input_count > 0u) {
                    std::snprintf(eta_buf, sizeof(eta_buf),
                                  de_stats ? "OHNE(%u)" : "NO IN(%u)", gr.blocked_input_count);
                    status_col = theme::kAccentRed;
                } else if (gr.minutes_to_empty > 0.0f && gr.minutes_to_empty <= static_cast<float>(hmin)) {
                    if (gr.minutes_to_empty < 1.0f) {
                        std::snprintf(eta_buf, sizeof(eta_buf), de_stats ? "LEER <1m" : "EMPTY <1m");
                    } else {
                        std::snprintf(eta_buf, sizeof(eta_buf),
                                      de_stats ? "LEER %.0fm" : "EMPTY %.0fm", gr.minutes_to_empty);
                    }
                    status_col = theme::kAccentRed;
                } else if (gr.minutes_to_empty > 0.0f && gr.minutes_to_empty <= static_cast<float>(hmin * 2u)) {
                    std::snprintf(eta_buf, sizeof(eta_buf),
                                  de_stats ? "KNAPP %.0fm" : "LOW %.0fm", gr.minutes_to_empty);
                    status_col = theme::kAccentAmber;
                } else if (gr.blocked_full_count > 0u) {
                    std::snprintf(eta_buf, sizeof(eta_buf),
                                  de_stats ? "VOLL(%u)" : "FULL(%u)", gr.blocked_full_count);
                    status_col = theme::kAccentAmber;
                } else if (at_cap_full) {
                    std::snprintf(eta_buf, sizeof(eta_buf), de_stats ? "LAGER VOLL" : "CAP FULL");
                    status_col = theme::kAccentBlue;
                } else if (gr.minutes_to_full > 0.0f && gr.minutes_to_full <= static_cast<float>(hmin)) {
                    if (gr.minutes_to_full < 1.0f) {
                        std::snprintf(eta_buf, sizeof(eta_buf), de_stats ? "VOLL <1m" : "CAP <1m");
                    } else {
                        std::snprintf(eta_buf, sizeof(eta_buf),
                                      de_stats ? "VOLL %.0fm" : "CAP %.0fm", gr.minutes_to_full);
                    }
                    status_col = theme::kAccentBlue;
                }

                // Authentic Stocks goods icon (20x20) + name
                draw_good_ico(cx_good, ry + 2, 20, gr.goods_id);
                c.draw_text(cx_good + 24, ry + 5, font_bytes(gr.name, 16), theme::kInk);

                // Mini horizontal stock fill bar + stock/cap numbers at matching 0.1t precision
                // so displayed stock + displayed change == displayed projected endpoint (U5).
                const float fill_f =
                    gr.capacity_tons > 0u
                        ? std::clamp(gr.stock_tons / static_cast<float>(gr.capacity_tons), 0.0f, 1.0f)
                        : 0.0f;
                const Color bar_c = fill_f >= 0.85f ? theme::kAccentGreen
                                                    : (fill_f >= 0.25f ? theme::kAccentAmber
                                                                       : theme::kAccentRed);
                c.draw_progress_bar(Rect{cx_stock, ry + 7, 42, 10}, fill_f, bar_c);
                char b_stock[24], b_prod[20], b_cons[20], b_live[24], pred_txt[24], proj_txt[24];
                std::snprintf(b_stock, sizeof(b_stock), "%.1f/%u", disp_stock, gr.capacity_tons);
                std::snprintf(b_prod, sizeof(b_prod),
                              gr.prod_live_tpm > 0.005f ? "+%.2f" : "%.2f", gr.prod_live_tpm);
                std::snprintf(b_cons, sizeof(b_cons), cons_tot > 0.005f ? "-%.2f" : "%.2f",
                              cons_tot);
                std::snprintf(b_live, sizeof(b_live), "%s %+.2f", trend_sym(g_tr), live_net_g);
                std::snprintf(pred_txt, sizeof(pred_txt), "%+.1ft", disp_delta);
                std::snprintf(proj_txt, sizeof(proj_txt), "%.1ft", disp_proj);
                const Color pcol = (disp_delta > 0.05f)
                                       ? theme::kAccentGreen
                                       : (disp_delta < -0.05f ? theme::kAccentRed
                                                              : theme::kInkMuted);
                c.draw_text(cx_stock + 48, ry + 5, b_stock, theme::kInk);
                c.draw_text(cx_live, ry + 5, b_live, trend_col(g_tr));
                c.draw_text(cx_prod, ry + 5, b_prod,
                            gr.prod_live_tpm > 0.005f ? theme::kAccentGreen : theme::kInkMuted);
                c.draw_text(cx_cons, ry + 5, b_cons,
                            cons_tot > 0.005f ? theme::kAccentRed : theme::kInkMuted);
                c.draw_text(cx_pred, ry + 5, pred_txt, pcol);
                c.draw_text(cx_proj, ry + 5, proj_txt, theme::kInk);
                c.draw_text(cx_stat, ry + 5, eta_buf, status_col);
                if (hover_good) {
                    char tip[512];
                    const float free_t =
                        std::max(0.0f, static_cast<float>(gr.capacity_tons) - disp_stock);
                    std::string s_tip;
                    std::snprintf(
                        tip, sizeof(tip),
                        de_stats
                            ? "%s: %.1ft / %ut (%.1ft frei)\nStruktur (NETTO/m): %+.2f t/m (Prod +%.2f, Verbr -%.2f)"
                            : "%s: %.1ft / %ut (%.1ft free)\nStructural (LIVE/m): %+.2f t/m (Prod +%.2f, Cons -%.2f)",
                        gr.name.c_str(), disp_stock, gr.capacity_tons, free_t, live_net_g,
                        gr.prod_live_tpm, cons_tot);
                    s_tip = tip;
                    if (gr.has_observed_rate) {
                        std::snprintf(
                            tip, sizeof(tip),
                            de_stats ? "\nBeobachtet (%.0fs): %+.2f t/m | Prognose: %+.2f t/m"
                                     : "\nObserved (%.0fs): %+.2f t/m | Forecast: %+.2f t/m",
                            gr.observed_window_sec, gr.net_observed_tpm, proj_rate);
                        s_tip += tip;
                        if ((live_net_g > 0.01f && gr.net_observed_tpm < -0.01f) ||
                            (live_net_g < -0.01f && gr.net_observed_tpm > 0.01f)) {
                            s_tip += de_stats
                                         ? "\nVorzeichenwechsel durch Handel, Transport oder Abholung."
                                         : "\nSign differs from structure due to trade, transit, or pickup.";
                        }
                    }
                    if (std::fabs(gr.predicted_delta_tons - disp_delta) > 0.15f) {
                        std::snprintf(
                            tip, sizeof(tip),
                            de_stats ? "\nUnbegrenzter Fluss (%um): %+.1ft (durch Lager begrenzt)"
                                     : "\nUnconstrained flow (%um): %+.1ft (clamped by capacity)",
                            hmin, gr.predicted_delta_tons);
                        s_tip += tip;
                    }
                    if (gr.blocked_input_count > 0u || gr.blocked_full_count > 0u) {
                        std::snprintf(
                            tip, sizeof(tip),
                            de_stats ? "\nBetriebe: %u ohne Rohstoff, %u lokales Lager voll"
                                     : "\nProducers: %u missing input, %u local storage full",
                            gr.blocked_input_count, gr.blocked_full_count);
                        s_tip += tip;
                    }
                    c.set_tooltip(rr, in, std::move(s_tip));
                }
                ry += row_h;
            }
        }
        c.clear_clip();
    } else if (cur_tab == 1u) {
        // --- TAB 1: STRUCTURED VISUAL FINANCES & ECONOMY ---
        const int fx = body.x + 12;
        const int fw = body.w - 24;
        int fy = body.y + 10;

        // 1. Three Structured Visual KPI Cards (Income | Expenses | Net & Forecast)
        const int gap = 10;
        const int card_w = (fw - 2 * gap) / 3;
        const int card_h = 108;
        const std::int64_t tot_in = s.sales_per_min + s.trade_sales_per_min;
        const std::int64_t tot_out =
            s.civil_upkeep_per_min + s.military_upkeep_per_min + s.trade_purchases_per_min +
            s.player_upkeep_per_min;
        const float max_flow =
            static_cast<float>(std::max<std::int64_t>({1, tot_in, tot_out}));

        // Card 1: Income
        const Rect c1{fx, fy, card_w, card_h};
        c.fill_rect(c1, theme::kParchment);
        c.fill_rect(Rect{c1.x, c1.y, c1.w, 4}, theme::kAccentGreen);
        c.stroke_rect(c1, theme::kTimberLight, 1);
        c.draw_text(c1.x + 10, c1.y + 10, tr("LIVE INCOME"), theme::kInk);
        {
            char b[48];
            std::snprintf(b, sizeof(b), "%s +%lld g/m", tot_in > 0 ? "^" : "=",
                          static_cast<long long>(tot_in));
            c.draw_text(c1.right() - 10 - c.measure_text(b), c1.y + 10, b, theme::kAccentGreen);
        }
        c.draw_progress_bar(Rect{c1.x + 10, c1.y + 30, c1.w - 20, 10},
                            static_cast<float>(tot_in) / max_flow, theme::kAccentGreen);
        {
            char l1[64], l2[64];
            std::snprintf(l1, sizeof(l1),
                          de_stats ? "B\xC3\xBCrgerverk.:   +%lld g/m" : "Citizen Sales:   +%lld g/m",
                          static_cast<long long>(s.sales_per_min));
            std::snprintf(l2, sizeof(l2),
                          de_stats ? "Handelsverk.:  +%lld g/m" : "Trade Sales:     +%lld g/m",
                          static_cast<long long>(s.trade_sales_per_min));
            c.draw_text(c1.x + 10, c1.y + 48, l1, theme::kInk);
            c.draw_text(c1.x + 10, c1.y + 68, l2, theme::kInkMuted);
            char operating[64];
            std::snprintf(operating, sizeof(operating),
                          de_stats ? "Ohne Handel    %+lld g/m" : "Net excl. trade  %+lld g/m",
                          static_cast<long long>(s.operating_gold_per_min));
            c.draw_text(c1.x + 10, c1.y + 86, operating,
                        s.operating_gold_per_min >= 0 ? theme::kAccentGreen : theme::kAccentRed);
        }
        if (c1.contains(in.mouse_x, in.mouse_y)) {
            c.set_tooltip(
                c1, in,
                de_stats
                    ? "Gegl\xC3\xA4ttete Einnahmen (Zerfall 104/105 alle ~4s): +B\xC3\xBCrgerverk\xC3\xA4ufe +Handelsverk\xC3\xA4ufe."
                    : "Smoothed receipts (104/105 decay ~every 4s): +Citizen Sales +Trade Sales.");
        }

        // Card 2: Expenses
        const Rect c2{fx + card_w + gap, fy, card_w, card_h};
        c.fill_rect(c2, theme::kParchment);
        c.fill_rect(Rect{c2.x, c2.y, c2.w, 4}, theme::kAccentRed);
        c.stroke_rect(c2, theme::kTimberLight, 1);
        c.draw_text(c2.x + 10, c2.y + 10, tr("LIVE EXPENSES"), theme::kInk);
        {
            char b[48];
            std::snprintf(b, sizeof(b), "%s -%lld g/m", tot_out > 0 ? "v" : "=",
                          static_cast<long long>(tot_out));
            c.draw_text(c2.right() - 10 - c.measure_text(b), c2.y + 10, b, theme::kAccentRed);
        }
        c.draw_progress_bar(Rect{c2.x + 10, c2.y + 30, c2.w - 20, 10},
                            static_cast<float>(tot_out) / max_flow, theme::kAccentRed);
        {
            char l1[64], l2[64], l3[64];
            std::snprintf(l1, sizeof(l1),
                          de_stats ? "Zivilunterhalt: -%lld g/m" : "Civil Upkeep:    -%lld g/m",
                          static_cast<long long>(s.civil_upkeep_per_min));
            std::snprintf(l2, sizeof(l2),
                          de_stats ? "Milit\xC3\xA4r:        -%lld g/m" : "Military Upkeep: -%lld g/m",
                          static_cast<long long>(s.military_upkeep_per_min));
            std::snprintf(l3, sizeof(l3),
                          de_stats ? "Handelseink.:   -%lld g/m" : "Trade Purchases: -%lld g/m",
                          static_cast<long long>(s.trade_purchases_per_min));
            c.draw_text(c2.x + 10, c2.y + 42, l1, theme::kInk);
            c.draw_text(c2.x + 10, c2.y + 58, l2, theme::kInkMuted);
            c.draw_text(c2.x + 10, c2.y + 74, l3, theme::kInkMuted);
            if (s.city_filter < 0) {
                char units[64];
                std::snprintf(units, sizeof(units),
                              de_stats ? "Flotte & Truppen -%lld g/m" : "Fleet & units    -%lld g/m",
                              static_cast<long long>(s.player_upkeep_per_min));
                c.draw_text(c2.x + 10, c2.y + 90, units, theme::kInkMuted);
            } else {
                c.draw_text(c2.x + 10, c2.y + 90, tr("Fleet & units in empire only"), theme::kInkMuted);
            }
        }
        if (c2.contains(in.mouse_x, in.mouse_y)) {
            c.set_tooltip(
                c2, in,
                de_stats
                    ? "Aktueller Unterhalt (-Zivil -Milit\xC3\xA4r -Flotte/Truppen) + gegl\xC3\xA4ttete Handelseink\xC3\xA4ufe (104/105 alle ~4s)."
                    : "Instant upkeep (-Civil -Military -Fleet/Units) + smoothed trade purchases (104/105 ~every 4s).");
        }

        // Card 3: Net Balance & Horizon Forecast
        const Rect c3{fx + (card_w + gap) * 2, fy, fw - (card_w + gap) * 2, card_h};
        const Color net_accent = s.net_gold_per_min >= 0 ? theme::kAccentGreen : theme::kAccentRed;
        c.fill_rect(c3, theme::kParchment);
        c.fill_rect(Rect{c3.x, c3.y, c3.w, 4}, net_accent);
        c.stroke_rect(c3, theme::kTimberLight, 1);
        const std::string scope = s.city_filter >= 0 &&
                static_cast<std::size_t>(s.city_filter) < s.city_names.size()
            ? font_bytes(s.city_names[static_cast<std::size_t>(s.city_filter)], 20)
            : std::string(tr("Empire"));
        c.draw_text(c3.x + 10, c3.y + 10, (de_stats ? "NETTO / " : "NET  /  ") + scope, theme::kInk);
        {
            char b_net[64], b_tr[64], b_fc[64], b_rw[64];
            const std::int8_t cur_dir =
                s.net_gold_per_min > 0 ? 1 : (s.net_gold_per_min < 0 ? -1 : 0);
            std::snprintf(b_net, sizeof(b_net),
                          de_stats ? "Bilanz:   %s %+lld g/m" : "Live Net: %s %+lld g/m",
                          trend_sym(cur_dir), static_cast<long long>(s.net_gold_per_min));
            const std::int64_t trend_d = s.net_gold_per_min - s.prev_net_gold_per_min;
            std::snprintf(b_tr, sizeof(b_tr),
                          de_stats ? "Trend:    %s %+lld vs -%um" : "Trend:    %s %+lld vs -%um",
                          trend_sym(s.net_trend), static_cast<long long>(trend_d), hmin);
            std::snprintf(b_fc, sizeof(b_fc),
                          de_stats ? "Reich in %um: %lld g" : "Empire in %um  %lld g", hmin,
                          static_cast<long long>(s.predicted_gold_at_horizon));
            c.draw_text(c3.x + 10, c3.y + 30, b_net, net_accent);
            c.draw_text(c3.x + 10, c3.y + 48, b_tr, trend_col(s.net_trend));
            c.draw_text(c3.x + 10, c3.y + 66, b_fc, theme::kAccentBlue);
            if (s.minutes_to_debt_limit > 0.0f) {
                std::snprintf(b_rw, sizeof(b_rw),
                              de_stats ? "Schuldenlimit in %.1f Min."
                                       : "Empire debt limit in %.1f min",
                              s.minutes_to_debt_limit);
                c.draw_text(c3.x + 10, c3.y + 84, b_rw, theme::kAccentRed);
            } else if (s.minutes_to_debt_limit == 0.0f) {
                c.draw_text(c3.x + 10, c3.y + 84, tr("Empire debt limit reached"), theme::kAccentRed);
            } else {
                c.draw_text(c3.x + 10, c3.y + 84, tr("Empire cash flow stable or up"),
                            theme::kAccentGreen);
            }
        }
        fy += card_h + 12;

        // 2. Two Labeled Charts with Gridlines, Y-Axis Scale & Explicit Zero-Line
        const int ch_w = (fw - 12) / 2;
        const int ch_h = std::clamp(body.h - 272, 50, 112);
        {
            char h_gold[64], h_net[64];
            std::snprintf(h_gold, sizeof(h_gold),
                          de_stats ? "Schatzkammer  (%s %lld g)" : "Empire treasury  (%s %lld g)",
                          trend_sym(s.gold_trend), static_cast<long long>(s.gold));
            std::snprintf(h_net, sizeof(h_net),
                          de_stats ? "Bilanzverlauf  (%s %+lld g/m)"
                                   : "Net Balance History  (%s %+lld g/m)",
                          trend_sym(s.net_trend), static_cast<long long>(s.net_gold_per_min));
            c.draw_text(fx, fy, h_gold, theme::kInk);
            c.draw_text(fx + ch_w + 12, fy, h_net, theme::kInk);
        }
        fy += 18;
        draw_labeled_chart(Rect{fx, fy, ch_w, ch_h}, s.gold_history, false, hmin, "g");
        draw_labeled_chart(Rect{fx + ch_w + 12, fy, fw - ch_w - 12, ch_h}, s.net_balance_history,
                           true, hmin, "");
        fy += ch_h + 12;
        c.draw_divider(fx, fy, fw);
        fy += 8;

        // 3. Per-City Finance Table (properly aligned columns + per-cell semantic colors)
        const int cx_city = fx + 6;
        const int cx_pop = fx + (fw * 22) / 100;
        const int cx_cap = fx + (fw * 31) / 100;
        const int cx_hap = fx + (fw * 40) / 100;
        const int cx_sal = fx + (fw * 49) / 100;
        const int cx_trd = fx + (fw * 60) / 100;
        const int cx_civ = fx + (fw * 70) / 100;
        const int cx_mil = fx + (fw * 80) / 100;
        const int cx_netc = fx + (fw * 90) / 100;
        c.draw_text(cx_city, fy, tr("ISLAND / CITY"), theme::kInk);
        c.draw_text(cx_pop, fy, tr("POP"), theme::kInk);
        c.draw_text(cx_cap, fy, tr("CAP"), theme::kInk);
        c.draw_text(cx_hap, fy, tr("HAPPY"), theme::kInk);
        c.draw_text(cx_sal, fy, tr("SALES"), theme::kInk);
        c.draw_text(cx_trd, fy, tr("TRADE"), theme::kInk);
        c.draw_text(cx_civ, fy, tr("CIVIL"), theme::kInk);
        c.draw_text(cx_mil, fy, tr("MILIT"), theme::kInk);
        c.draw_text(cx_netc, fy, tr("NET/m"), theme::kInk);
        fy += 18;
        c.draw_divider(fx, fy, fw);
        fy += 4;
        const int footer = body.bottom() - 24;
        const int visible_rows = std::max(0, (footer - fy) / 22);
        const int rows_total = static_cast<int>(s.city_finances.size());
        const int max_scroll = std::max(0, rows_total - visible_rows);
        if (body.contains(in.mouse_x, in.mouse_y)) {
            st.stats_scroll -= in.wheel_y;
        }
        st.stats_scroll = std::clamp(st.stats_scroll, 0, max_scroll);
        for (int i = st.stats_scroll; i < std::min(rows_total, st.stats_scroll + visible_rows); ++i) {
            const auto ci = static_cast<std::size_t>(i);
            const auto& cf = s.city_finances[ci];
            c.fill_rect(Rect{fx, fy, fw, 20},
                        (ci & 1) ? theme::kParchment : Color{234, 224, 198, 255});
            const std::int64_t tnet = cf.trade_sales - cf.trade_purchases;
            char bp[16], bc[16], bh[16], bs[20], bt[20], bcv[20], bml[20], bn[20];
            std::snprintf(bp, sizeof(bp), "%lld", static_cast<long long>(cf.population));
            std::snprintf(bc, sizeof(bc), "%ut", cf.capacity_tons);
            std::snprintf(bh, sizeof(bh), "%d%%", cf.happiness_pct);
            std::snprintf(bs, sizeof(bs), "+%lld", static_cast<long long>(cf.sales));
            std::snprintf(bt, sizeof(bt), "%+lld", static_cast<long long>(tnet));
            std::snprintf(bcv, sizeof(bcv), "-%lld", static_cast<long long>(cf.civil_upkeep));
            std::snprintf(bml, sizeof(bml), "-%lld", static_cast<long long>(cf.military_upkeep));
            std::snprintf(bn, sizeof(bn), "%+lld", static_cast<long long>(cf.net_balance));
            const Color hap_c = cf.happiness_pct >= 75
                                    ? theme::kAccentGreen
                                    : (cf.happiness_pct >= 50 ? theme::kAccentAmber
                                                              : theme::kAccentRed);
            c.draw_text(cx_city, fy + 3, font_bytes(cf.name, 18), theme::kInk);
            c.draw_text(cx_pop, fy + 3, bp, theme::kInk);
            c.draw_text(cx_cap, fy + 3, bc, theme::kInkMuted);
            c.draw_text(cx_hap, fy + 3, bh, hap_c);
            c.draw_text(cx_sal, fy + 3, bs, cf.sales > 0 ? theme::kAccentGreen : theme::kInkMuted);
            c.draw_text(cx_trd, fy + 3, bt,
                        tnet > 0 ? theme::kAccentGreen
                                 : (tnet < 0 ? theme::kAccentRed : theme::kInkMuted));
            c.draw_text(cx_civ, fy + 3, bcv,
                        cf.civil_upkeep > 0 ? theme::kAccentRed : theme::kInkMuted);
            c.draw_text(cx_mil, fy + 3, bml,
                        cf.military_upkeep > 0 ? theme::kAccentRed : theme::kInkMuted);
            c.draw_text(cx_netc, fy + 3, bn,
                        cf.net_balance >= 0 ? theme::kAccentGreen : theme::kAccentRed);
            fy += 22;
        }
        c.draw_divider(fx, footer, fw);
        c.draw_text(cx_city, footer + 4, tr("EMPIRE TOTAL"), theme::kInk);
        if (max_scroll > 0 && visible_rows > 0) {
            char rows[64];
            std::snprintf(rows, sizeof(rows), "Scroll  %d-%d / %d", st.stats_scroll + 1,
                          st.stats_scroll + visible_rows, rows_total);
            c.draw_text(cx_pop, footer + 4, rows, theme::kInkMuted);
        }
        c.draw_text(cx_trd, footer + 4, tr("Incl. fleet & units"), theme::kInkMuted);
        char total[32];
        std::snprintf(total, sizeof(total), "%+lld", static_cast<long long>(s.empire_net_per_min));
        c.draw_text(cx_netc, footer + 4, total,
                    s.empire_net_per_min >= 0 ? theme::kAccentGreen : theme::kAccentRed);
    } else if (cur_tab == 2u) {
        // --- TAB 2: POPULATION & INTERACTIVE HOUSE-IN-NEED DRILL-DOWN ---
        int py = body.y + 10;
        const int px = body.x + 14;
        const int pw2 = body.w - 28;
        c.draw_text(px, py,
                    tr("CIVILIZATION TIER (Click to inspect houses)   HOUSES   RESIDENTS    HAPPINESS       TOP UNMET NEED"),
                    theme::kInk);
        py += 20;
        c.draw_divider(px, py, pw2);
        py += 8;

        for (const auto& tr : s.tiers) {
            const bool expanded = (st.stats_expanded_tier == static_cast<int>(tr.tier));
            const bool clickable = tr.houses > 0u;
            const Rect rr{px, py, pw2, 34};
            const bool hov = clickable && rr.contains(in.mouse_x, in.mouse_y);
            c.fill_rect(rr, expanded ? Color{248, 240, 212, 255}
                                     : (hov ? Color{244, 234, 206, 255} : theme::kParchment));
            c.stroke_rect(rr, expanded ? theme::kAccentBlue : theme::kTimberLight, expanded ? 2 : 1);
            if (hov && in.mouse_clicked) {
                st.stats_expanded_tier = expanded ? -1 : static_cast<int>(tr.tier);
                st.stats_tier_scroll = 0;
            }
            const char* arrow = !clickable ? " " : (expanded ? "v" : ">");
            char b_tier[48], b_cnt[48], b_res[48];
            std::snprintf(b_tier, sizeof(b_tier), "%s %s", arrow, tr.label.c_str());
            std::snprintf(b_cnt, sizeof(b_cnt), "%u", tr.houses);
            std::snprintf(b_res, sizeof(b_res), "%lld / %lld", static_cast<long long>(tr.residents),
                          static_cast<long long>(tr.max_residents));
            c.draw_text(rr.x + 8, rr.y + 9, b_tier, clickable ? theme::kInk : theme::kInkMuted);
            c.draw_text(rr.x + (pw2 * 36) / 100, rr.y + 9, b_cnt, theme::kInk);
            c.draw_text(rr.x + (pw2 * 44) / 100, rr.y + 9, b_res, theme::kInk);

            const Rect bar_r{rr.x + (pw2 * 57) / 100, rr.y + 9, 100, 16};
            if (tr.houses > 0u) {
                const Color bcol = tr.avg_happiness_pct >= 75
                                       ? theme::kAccentGreen
                                       : (tr.avg_happiness_pct >= 45 ? theme::kAccentAmber
                                                                     : theme::kAccentRed);
                c.draw_progress_bar(bar_r, static_cast<float>(tr.avg_happiness_pct) / 100.0f, bcol);
                c.draw_text(bar_r.right() + 8, rr.y + 9, std::to_string(tr.avg_happiness_pct) + "%",
                            theme::kInk);
            } else {
                c.draw_progress_bar(bar_r, 0.0f, theme::kInkMuted);
                c.draw_text(bar_r.right() + 8, rr.y + 9, "-", theme::kInkMuted);
            }

            const int ux = rr.x + (pw2 * 73) / 100;
            if (tr.houses == 0u) {
                c.draw_text(ux, rr.y + 9, anno::ui::tr("No houses"), theme::kInkMuted);
            } else if (tr.top_unmet_need.empty() && tr.needy_houses.empty()) {
                c.draw_text(ux, rr.y + 9, anno::ui::tr("All needs met"), theme::kAccentGreen);
            } else {
                int tx_u = ux;
                if (tr.top_unmet_ware != 0u) {
                    draw_good_ico(ux, rr.y + 7, 20, tr.top_unmet_ware);
                    tx_u += 24;
                }
                std::string need_lbl =
                    tr.top_unmet_need.empty() ? std::string(anno::ui::tr("Low happy")) : tr.top_unmet_need;
                const std::uint32_t shown_cnt =
                    tr.top_unmet_house_count > 0u
                        ? tr.top_unmet_house_count
                        : (tr.total_needy_houses > 0u
                               ? tr.total_needy_houses
                               : static_cast<std::uint32_t>(tr.needy_houses.size()));
                if (shown_cnt > 0u) {
                    need_lbl += " (" + std::to_string(shown_cnt) + ")";
                }
                c.draw_text(tx_u, rr.y + 9, need_lbl, theme::kAccentRed);
            }
            py += 40;

            // Expanded drill-down sub-panel: list houses in need & jump camera on click!
            if (expanded) {
                const int avail_h = std::max(72, std::min(184, body.bottom() - py - 10));
                const Rect sub{px + 14, py - 2, pw2 - 28, avail_h};
                c.fill_rect(sub, Color{242, 232, 206, 255});
                c.stroke_rect(sub, theme::kAccentBlue, 1);
                if (tr.needy_houses.empty()) {
                    c.draw_text_centered(
                        sub,
                        anno::ui::tr("Every house in this tier has all needs & service ranges met!"),
                        theme::kAccentGreen);
                } else {
                    const int srow_h = 24;
                    const int svis = std::max(1, (sub.h - 22) / srow_h);
                    const int smax =
                        std::max(0, static_cast<int>(tr.needy_houses.size()) - svis);
                    if (sub.contains(in.mouse_x, in.mouse_y) && in.wheel_y != 0) {
                        st.stats_tier_scroll =
                            std::clamp(st.stats_tier_scroll - in.wheel_y * 2, 0, smax);
                    }
                    st.stats_tier_scroll = std::clamp(st.stats_tier_scroll, 0, smax);
                    c.draw_text(sub.x + 8, sub.y + 4,
                                anno::ui::tr("Houses in need (click a house to jump camera directly to it):"),
                                theme::kInkMuted);
                    const Rect slist{sub.x + 4, sub.y + 20, sub.w - 8, sub.h - 24};
                    c.set_clip(slist);
                    int sy = slist.y;
                    for (int hi = st.stats_tier_scroll;
                         hi < static_cast<int>(tr.needy_houses.size()) &&
                         sy + srow_h <= slist.bottom() + 2;
                         ++hi) {
                        const auto& nh = tr.needy_houses[static_cast<std::size_t>(hi)];
                        const Rect hr{slist.x, sy, slist.w - 4, srow_h - 2};
                        const bool hhov = hr.contains(in.mouse_x, in.mouse_y);
                        c.fill_rect(hr, hhov ? Color{216, 228, 244, 255}
                                             : ((hi & 1) ? theme::kParchment
                                                         : Color{234, 224, 198, 255}));
                        char hbuf[96];
                        std::snprintf(hbuf, sizeof(hbuf), "%s  (%d, %d)",
                                      font_bytes(nh.city_name, 14).c_str(), nh.tile_x, nh.tile_y);
                        c.draw_text(hr.x + 8, hr.y + 4, hbuf, theme::kInk);
                        c.draw_text(hr.x + (hr.w * 34) / 100, hr.y + 4,
                                    (de_stats ? "Zufr. " : "Happy ") +
                                        std::to_string(nh.happiness_pct) + "%",
                                    nh.happiness_pct >= 60 ? theme::kAccentAmber : theme::kAccentRed);
                        const int mx_u = hr.x + (hr.w * 52) / 100;
                        int mx_t = mx_u;
                        if (nh.missing_ware != 0u) {
                            draw_good_ico(mx_u, hr.y + 2, 18, nh.missing_ware);
                            mx_t += 22;
                        }
                        c.draw_text(mx_t, hr.y + 4,
                                    (de_stats ? "Fehlt: " : "Missing: ") + nh.missing_need,
                                    theme::kAccentRed);
                        c.draw_text(hr.right() - 88, hr.y + 4, anno::ui::tr("[Jump ->]"),
                                    theme::kAccentBlue);
                        if (hhov && in.mouse_clicked) {
                            out.stats_jump_tile = sim::TileXY{nh.tile_x, nh.tile_y};
                            out.stats_jump_building = nh.id;
                            st.overlay = InGameOverlay::None;
                        }
                        sy += srow_h;
                    }
                    c.clear_clip();
                }
                py += avail_h + 6;
            }
        }
    } else if (cur_tab == 3u) {
        // --- TAB 3: PRODUCTION CHAINS & BUILDING HEALTH (BUILDING + GOODS ICONS) ---
        int cy = body.y + 10;
        const int cx2 = body.x + 10;
        const int tw3 = std::max(780, body.w - 20);
        const int c_bldg = cx2;
        const int c_cnt = cx2 + (tw3 * 25) / 100;
        const int c_act = cx2 + (tw3 * 30) / 100;
        const int c_pau = cx2 + (tw3 * 36) / 100;
        const int c_nin = cx2 + (tw3 * 42) / 100;
        const int c_ful = cx2 + (tw3 * 49) / 100;
        const int c_eff = cx2 + (tw3 * 55) / 100;
        const int c_upk = cx2 + (tw3 * 63) / 100;
        const int c_out = cx2 + (tw3 * 72) / 100;
        c.draw_text(c_bldg, cy, tr("BUILDING TYPE"), theme::kInk);
        c.draw_text(c_cnt, cy, tr("CNT"), theme::kInk);
        c.draw_text(c_act, cy, tr("ACT"), theme::kInk);
        c.draw_text(c_pau, cy, tr("PAU"), theme::kInk);
        c.draw_text(c_nin, cy, tr("NO-IN"), theme::kInk);
        c.draw_text(c_ful, cy, tr("FULL"), theme::kInk);
        c.draw_text(c_eff, cy, tr("EFF%"), theme::kInk);
        c.draw_text(c_upk, cy, tr("UPKEEP"), theme::kInk);
        c.draw_text(c_out, cy, tr("OUTPUT/m"), theme::kInk);
        if (Rect{c_act, cy - 2, c_pau - c_act, 18}.contains(in.mouse_x, in.mouse_y)) {
            c.set_tooltip(Rect{c_act, cy - 2, c_pau - c_act, 18}, in,
                          de_stats ? "Gerade aktiv arbeitende Betriebe (ohne pausierte/blockierte)."
                                   : "Facilities working right now (excludes paused and blocked).");
        } else if (Rect{c_ful, cy - 2, c_eff - c_ful, 18}.contains(in.mouse_x, in.mouse_y)) {
            c.set_tooltip(Rect{c_ful, cy - 2, c_eff - c_ful, 18}, in,
                          de_stats ? "Blockiert durch volles lokales Lager oder volles Stadtlager."
                                   : "Blocked by local output buffer full or city warehouse full.");
        } else if (Rect{c_eff, cy - 2, c_upk - c_eff, 18}.contains(in.mouse_x, in.mouse_y)) {
            c.set_tooltip(Rect{c_eff, cy - 2, c_upk - c_eff, 18}, in,
                          de_stats ? "Durchschnittliche Auslastung \xC3\xBC""ber j\xC3\xBCngste Arbeitszyklen."
                                   : "Recent utilization averaged across facilities (can decay after blockage).");
        }
        cy += 20;
        c.draw_divider(cx2, cy, body.w - 20);
        cy += 4;
        const Rect list_r{body.x + 4, cy, body.w - 8, body.bottom() - cy - 4};
        const int row_h = 26;
        const int vis = std::max(1, list_r.h / row_h);
        const int max_s = std::max(0, static_cast<int>(s.buildings.size()) - vis);
        if (list_r.contains(in.mouse_x, in.mouse_y) && in.wheel_y != 0) {
            st.stats_scroll = std::clamp(st.stats_scroll - in.wheel_y * 2, 0, max_s);
        }
        st.stats_scroll = std::clamp(st.stats_scroll, 0, max_s);
        c.set_clip(list_r);
        int ry = list_r.y;
        for (int i = st.stats_scroll;
             i < static_cast<int>(s.buildings.size()) && ry + row_h <= list_r.bottom() + 2; ++i) {
            const auto& br = s.buildings[static_cast<std::size_t>(i)];
            const Rect rr{list_r.x, ry, list_r.w - 8, row_h - 2};
            const bool hov_b = rr.contains(in.mouse_x, in.mouse_y);
            c.fill_rect(rr, hov_b ? Color{252, 240, 207, 255}
                                  : ((i & 1) ? theme::kParchment : Color{234, 224, 198, 255}));
            const Color row_col = (br.blocked_input > 0u)
                                      ? theme::kAccentRed
                                      : (br.blocked_full > 0u ? theme::kAccentAmber : theme::kInk);
            // Authentic Build Menu building thumbnail (20x20) + name
            draw_bldg_ico(c_bldg, ry + 2, 20, br.type);
            c.draw_text(c_bldg + 24, ry + 5, br.name.substr(0, 20), row_col);
            c.draw_text(c_cnt, ry + 5, std::to_string(br.count), theme::kInk);
            c.draw_text(c_act, ry + 5, std::to_string(br.active),
                        br.active > 0u ? theme::kAccentGreen : theme::kInkMuted);
            c.draw_text(c_pau, ry + 5, std::to_string(br.paused),
                        br.paused > 0u ? theme::kAccentAmber : theme::kInkMuted);
            c.draw_text(c_nin, ry + 5, std::to_string(br.blocked_input),
                        br.blocked_input > 0u ? theme::kAccentRed : theme::kInkMuted);
            c.draw_text(c_ful, ry + 5, std::to_string(br.blocked_full),
                        br.blocked_full > 0u ? theme::kAccentAmber : theme::kInkMuted);
            c.draw_text(c_eff, ry + 5, std::to_string(br.avg_eff_pct) + "%",
                        br.avg_eff_pct >= 75 ? theme::kAccentGreen
                                             : (br.avg_eff_pct >= 40 ? theme::kAccentAmber
                                                                     : theme::kAccentRed));
            char b_up[24], b_out[48];
            std::snprintf(b_up, sizeof(b_up), "-%lldg", static_cast<long long>(br.upkeep_per_min));
            c.draw_text(c_upk, ry + 5, b_up,
                        br.upkeep_per_min > 0 ? theme::kAccentRed : theme::kInkMuted);
            int ox = c_out;
            if (br.output_goods_id != 0u) {
                draw_good_ico(ox, ry + 3, 18, br.output_goods_id);
                ox += 21;
            }
            if (br.output_goods_id2 != 0u) {
                std::snprintf(b_out, sizeof(b_out), "%.2ft", br.live_output_tpm);
                c.draw_text(ox, ry + 5, b_out, theme::kInk);
                ox += c.measure_text(b_out) + 8;
                draw_good_ico(ox, ry + 3, 18, br.output_goods_id2);
                ox += 21;
                std::snprintf(b_out, sizeof(b_out), "%.2ft", br.live_output_tpm2);
                c.draw_text(ox, ry + 5, b_out, theme::kInk);
            } else {
                std::snprintf(b_out, sizeof(b_out), "%.2ft %s", br.live_output_tpm,
                              br.output_name.substr(0, 12).c_str());
                c.draw_text(ox, ry + 5, b_out, theme::kInk);
            }
            if (hov_b && !br.detail_tooltip.empty()) {
                c.set_tooltip(rr, in, br.detail_tooltip);
            }
            ry += row_h;
        }
        c.clear_clip();
    } else {
        // --- TAB 4: FLEET & TRADE ROUTES (SHIP + CARGO GOODS ICONS) ---
        int fy = body.y + 10;
        const int fx = body.x + 10;
        const int tw4 = std::max(780, body.w - 20);
        const int c_ship = fx;
        const int c_hp = fx + (tw4 * 15) / 100;
        const int c_cargo = fx + (tw4 * 29) / 100;
        const int c_stat = fx + (tw4 * 62) / 100;
        const int c_cyc = fx + (tw4 * 74) / 100;
        const int c_stp = fx + (tw4 * 80) / 100;
        c.draw_text(c_ship, fy, tr(s.city_filter < 0 ? "SHIP" : "CALLING HERE"), theme::kInk);
        c.draw_text(c_hp, fy, tr("HP"), theme::kInk);
        c.draw_text(c_cargo, fy, tr("CARGO / CAP"), theme::kInk);
        c.draw_text(c_stat, fy, tr("ROUTE STATUS"), theme::kInk);
        c.draw_text(c_cyc, fy, tr("CYC"), theme::kInk);
        c.draw_text(c_stp, fy, tr("STOPS"), theme::kInk);
        if (Rect{c_cyc, fy - 2, c_stp - c_cyc, 18}.contains(in.mouse_x, in.mouse_y)) {
            c.set_tooltip(Rect{c_cyc, fy - 2, c_stp - c_cyc, 18}, in,
                          de_stats ? "Abgeschlossene Rundfahrten dieser Handelsroute."
                                   : "Completed round-trip freight cycles on this route.");
        }
        fy += 20;
        c.draw_divider(fx, fy, body.w - 20);
        fy += 6;
        const int fleet_rows = static_cast<int>(s.ships.size());
        const int visible_rows = std::max(1, (body.bottom() - fy - 4) / 28);
        if (body.contains(in.mouse_x, in.mouse_y)) {
            st.stats_scroll -= in.wheel_y;
        }
        st.stats_scroll = std::clamp(st.stats_scroll, 0, std::max(0, fleet_rows - visible_rows));
        for (int i = st.stats_scroll; i < std::min(fleet_rows, st.stats_scroll + visible_rows); ++i) {
            const auto si = static_cast<std::size_t>(i);
            const auto& sr = s.ships[si];
            c.fill_rect(Rect{fx, fy, body.w - 20, 26},
                        (si & 1) ? theme::kParchment : Color{234, 224, 198, 255});
            draw_ship_ico(c_ship + 2, fy + 3, 20);
            c.draw_text(c_ship + 26, fy + 6, sr.label.substr(0, 12), theme::kInk);
            char b_hp[24];
            std::snprintf(b_hp, sizeof(b_hp), "%u/%u", sr.hp, sr.max_hp);
            c.draw_text(c_hp, fy + 6, b_hp,
                        sr.hp * 2 >= sr.max_hp ? theme::kAccentGreen : theme::kAccentRed);
            c.draw_text(c_cargo, fy + 6, sr.cargo_summary, theme::kInk);
            if (!sr.cargo_items.empty()) {
                int cx_c = c_cargo + c.measure_text(sr.cargo_summary) + 10;
                const int max_cx = c_stat - 12;
                for (const auto& [gid, tons] : sr.cargo_items) {
                    const std::string tstr = std::to_string(tons) + "t";
                    if (cx_c + 20 + c.measure_text(tstr) > max_cx) break;
                    draw_good_ico(cx_c, fy + 4, 18, gid);
                    c.draw_text(cx_c + 20, fy + 6, tstr, theme::kInk);
                    cx_c += 26 + c.measure_text(tstr);
                }
            }
            const Color scol = (sr.route_status == "Running")
                                   ? theme::kAccentGreen
                                   : (sr.route_status == "Failed" ? theme::kAccentRed : theme::kInk);
            c.draw_text(c_stat, fy + 6, tr(sr.route_status), scol);
            c.draw_text(c_cyc, fy + 6, std::to_string(sr.completed_cycles), theme::kInk);
            c.draw_text(c_stp, fy + 6, sr.route_stops.substr(0, 22), theme::kInkMuted);
            fy += 28;
        }
        if (s.ships.empty()) {
            c.draw_text_centered(body,
                                 tr(s.city_filter < 0 ? "No ships in fleet."
                                                      : "No routes call at this settlement."),
                                 theme::kInkMuted);
        }
    }

    if (c.button(Rect{p.right() - 190, p.bottom() - 40, 172, 28}, "Close (F2/Tab)", in)) {
        st.overlay = InGameOverlay::None;
    }
}

void render_ingame_hud(UiCanvas& c, UiState& st, const GameHudView& game, const MpHudView& mp,
                       const UiInput& in, std::uint64_t now_ms, UiRenderResult& out,
                       const UiIconProvider* icons) {
    const Rect bar{8, 8, 868, 34};
    const InGameOverlay overlay_before = st.overlay;
    const auto over_panel = [&](InGameOverlay overlay) {
        if (overlay != InGameOverlay::KontorPanel && overlay != InGameOverlay::TradeRoutePanel) {
            return false;
        }
        const auto bounds = overlay == InGameOverlay::KontorPanel
                                ? kontor_panel_rect(c, st.use_he_hud)
                                : trade_route_panel_rect(c, st.use_he_hud);
        return positioned_panel(c, st, overlay, bounds).contains(in.mouse_x, in.mouse_y);
    };
    const bool panel_input = over_panel(overlay_before) || st.dragging_panel != InGameOverlay::None;
    const bool modal_open = (overlay_before == InGameOverlay::InGameMenu ||
                             overlay_before == InGameOverlay::DiplomacyPanel ||
                             overlay_before == InGameOverlay::StatisticsPanel ||
                             overlay_before == InGameOverlay::ResearchPanel ||
                             overlay_before == InGameOverlay::ChroniclePanel ||
                             overlay_before == InGameOverlay::MissionPanel);
    if (!st.use_he_hud) {
        // Legacy OPEN1503 Enhanced HUD Toolbar (retained for anno_ui_tests)
        const UiInput idle{};
        const UiInput& hud_input = modal_open || panel_input ? idle : in;
        c.draw_timber_bar(bar);

        int bx = bar.x + 6;
        const int by = bar.y + 4;
        if (c.button(Rect{bx, by, 58, 26}, "Menu", hud_input, true, theme::kButtonNorm)) {
            st.overlay = (st.overlay == InGameOverlay::InGameMenu) ? InGameOverlay::None
                                                                   : InGameOverlay::InGameMenu;
            st.menu_tab = InGameMenuTab::Game;
        }
        bx += 62;
        if (c.button(Rect{bx, by, 68, 26}, "Build B", hud_input, true,
                     st.build_drawer_open ? theme::kAccentGreen : theme::kButtonNorm)) {
            st.build_drawer_open = !st.build_drawer_open;
        }
        bx += 72;
        if (c.button(Rect{bx, by, 64, 26}, "Kontor", hud_input, true,
                     st.overlay == InGameOverlay::KontorPanel ? theme::kAccentBlue
                                                              : theme::kButtonNorm)) {
            st.overlay = (st.overlay == InGameOverlay::KontorPanel) ? InGameOverlay::None
                                                                    : InGameOverlay::KontorPanel;
        }
        bx += 68;
        if (c.button(Rect{bx, by, 58, 26}, "Tech U", hud_input, true,
                     st.overlay == InGameOverlay::ResearchPanel ? theme::kAccentBlue
                                                                : theme::kButtonNorm)) {
            st.overlay = (st.overlay == InGameOverlay::ResearchPanel)
                             ? InGameOverlay::None
                             : InGameOverlay::ResearchPanel;
        }
        bx += 62;
        if (c.button(Rect{bx, by, 80, 26}, "Diplomacy", hud_input, true,
                     st.overlay == InGameOverlay::DiplomacyPanel ? theme::kAccentBlue
                                                                 : theme::kButtonNorm)) {
            st.overlay = (st.overlay == InGameOverlay::DiplomacyPanel)
                             ? InGameOverlay::None
                             : InGameOverlay::DiplomacyPanel;
        }
        bx += 84;
        if (c.button(Rect{bx, by, 54, 26}, "Stats", hud_input, true,
                     st.overlay == InGameOverlay::StatisticsPanel ? theme::kAccentBlue
                                                                  : theme::kButtonNorm)) {
            st.overlay = (st.overlay == InGameOverlay::StatisticsPanel)
                             ? InGameOverlay::None
                             : InGameOverlay::StatisticsPanel;
        }
        bx += 58;
        const Color log_tint =
            st.overlay == InGameOverlay::ChroniclePanel
                ? theme::kAccentBlue
                : (!game.active_shortages.empty() ? theme::kAccentAmber : theme::kButtonNorm);
        if (c.button(Rect{bx, by, 52, 26}, "Log L", hud_input, true, log_tint)) {
            st.overlay = (st.overlay == InGameOverlay::ChroniclePanel)
                             ? InGameOverlay::None
                             : InGameOverlay::ChroniclePanel;
        }
        bx += 56;
        if (c.button(Rect{bx, by, 26, 26}, "<R", hud_input)) {
            out.actions.push_back(ActRotateCamera{-1});
        }
        bx += 29;
        if (c.button(Rect{bx, by, 26, 26}, "R>", hud_input)) {
            out.actions.push_back(ActRotateCamera{1});
        }
        bx += 32;

        // Live Time, Speed & FPS Pill
        char pill[160];
        if (st.graphics.show_fps) {
            std::snprintf(pill, sizeof(pill), "%s %u%% %.0ffps %s",
                          format_time_hms(game.game_seconds).c_str(),
                          game.paused ? 0u : game.speed_percent, game.fps,
                          game.enhanced_water_active ? "Water:ENH" : "Water:ORIG");
        } else {
            std::snprintf(pill, sizeof(pill), "%s  %u%%",
                          format_time_hms(game.game_seconds).c_str(),
                          game.paused ? 0u : game.speed_percent);
        }
        c.draw_text(bx + 4, by + 6, pill, theme::kGoldBright, 1, true);

        if (!modal_open) {
            render_minimap_card(c, game, hud_input, out);
            if (st.build_drawer_open) {
                render_construction_drawer(c, st, game, hud_input, out);
            }
        }
        render_bottom_status_bar(c, game);
    }

    Rect mp_pill_rect{0, 0, 0, 0};
    if (mp.active) {
        const Rect mp_pill{st.use_he_hud ? 12 : (bar.right() + 8), 8, mp.speed_governed ? 226 : 162,
                           28};
        mp_pill_rect = mp_pill;
        c.draw_timber_bar(mp_pill);
        const char* status = "OK";
        Color scol = theme::kAccentGreen;
        if (mp.phase == net::SessionPhase::Disconnected) {
            status = "DISC";
            scol = theme::kAccentRed;
        } else if (mp.phase == net::SessionPhase::Resyncing) {
            status = "SYNC";
            scol = theme::kAccentAmber;
        } else if (mp.phase == net::SessionPhase::CatchingUp) {
            status = "JOIN";
            scol = theme::kAccentAmber;
        } else if (mp.speed_governed) {
            scol = theme::kAccentAmber;
        }
        char mtxt[96];
        if (mp.speed_governed) {
            std::snprintf(mtxt, sizeof(mtxt), "MP %s %u%%/%u%% T%llu", status,
                          mp.effective_speed_percent, mp.speed_percent,
                          static_cast<unsigned long long>(mp.current_turn));
        } else {
            std::snprintf(mtxt, sizeof(mtxt), "MP %s T%llu", status,
                          static_cast<unsigned long long>(mp.current_turn));
        }
        c.draw_text_centered(mp_pill, mtxt, scol, 1, true);
    }

    // Fallback UI centered modal Pause overlay when HE HUD is disabled
    if (!st.use_he_hud && game.paused && st.overlay == InGameOverlay::None) {
        out.captures_mouse = true;
        c.fill_rect(Rect{0, 0, c.width(), c.height()}, Color{0, 0, 0, 120});
        const Rect pm{(c.width() - 360) / 2, (c.height() - 160) / 2, 360, 160};
        c.draw_parchment_panel(pm, "GAME PAUSED");
        c.draw_text_centered(Rect{pm.x, pm.y + 52, pm.w, 28},
                             "Simulation paused. Map input is locked.", theme::kInk);
        const bool can_unpause = (!mp.active || mp.is_host);
        if (c.button(Rect{pm.x + 80, pm.y + 98, 200, 36}, "Continue Game (P)", in, can_unpause,
                     theme::kAccentGreen)) {
            out.actions.push_back(ActSetPause{false});
        }
    }

    // Bottom-left MP Chat feed & input bar (multiplayer only — never shown in singleplayer)
    Rect chat_input_rect{0, 0, 0, 0};
    if (mp.active) {
        const int chat_w = 420;
        // In 1:1 HE HUD mode the selection panel sits on the right column, so keep chat anchored
        // cleanly at bottom-left without jumping vertically when selecting ships or buildings.
        const int chat_y =
            c.height() -
            ((!st.use_he_hud && (game.selected_ship || game.selected_building)) ? 450 : 190);
        const std::size_t show_n = std::min<std::size_t>(5, mp.chat_log.size());
        if (show_n > 0) {
            const Rect feed{16, chat_y, chat_w, static_cast<int>(show_n) * 18 + 12};
            c.fill_rect(feed, theme::kChatBg);
            int ly = feed.y + 6;
            for (std::size_t i = mp.chat_log.size() - show_n; i < mp.chat_log.size(); ++i) {
                const auto& m = mp.chat_log[i];
                Color mc = theme::kGoldBright;
                if (m.sender_seat != 0xFF) {
                    std::size_t cidx = m.sender_seat % theme::kPlayerColors.size();
                    for (const auto& seat : mp.seats) {
                        if (seat.seat_index == m.sender_seat) {
                            cidx = seat.colour % theme::kPlayerColors.size();
                            break;
                        }
                    }
                    mc = chat_text_color(static_cast<std::uint8_t>(cidx));
                }
                c.draw_text(feed.x + 8, ly, m.sender_name + ": " + m.text, mc, 1, true);
                ly += 18;
            }
        }
        if (st.in_game_chat_open) {
            st.mp_chat_focused = true;
            const Rect ib{16, chat_y + static_cast<int>(show_n) * 18 + 16, chat_w, 28};
            chat_input_rect = ib;
            c.text_field(ib, st.mp_chat_input, "Chat (Enter to send, Esc to cancel)...",
                         st.mp_chat_focused, in, 120);
            if (in.key_enter) {
                if (!st.mp_chat_input.empty()) {
                    out.actions.push_back(ActSendChat{st.mp_chat_input});
                    st.mp_chat_input.clear();
                }
                st.in_game_chat_open = false;
                st.mp_chat_focused = false;
            } else if (in.key_escape) {
                st.in_game_chat_open = false;
                st.mp_chat_focused = false;
            }
        }
    }

    // Auto-show fallback Ship Panel or Building Inspector ONLY when the 1:1 HE right-side panel
    // is not active (in 1:1 HE mode all buildings, houses, Kontors, and ships render authentically
    // inside the History Edition right stone column!).
    const bool show_ship_panel =
        (!st.use_he_hud && st.overlay == InGameOverlay::None && game.selected_ship.has_value());
    const bool show_bldg_panel =
        (!st.use_he_hud && st.overlay == InGameOverlay::None && !show_ship_panel &&
         game.selected_building.has_value());
    if (show_ship_panel) {
        render_ship_panel(c, st, game, in, out);
    } else if (show_bldg_panel) {
        render_building_inspector(c, st, game, in, out);
    }

    // Active floating gameplay panels / In-Game Menu modal
    if (st.overlay == InGameOverlay::KontorPanel) {
        render_kontor_panel(c, st, game, in, out);
    } else if (st.overlay == InGameOverlay::TradeRoutePanel) {
        render_trade_route_panel(c, st, game, in, now_ms, out, icons);
    } else if (st.overlay == InGameOverlay::ResearchPanel) {
        render_research_panel(c, st, game, in, now_ms, out);
    } else if (st.overlay == InGameOverlay::ChroniclePanel) {
        render_chronicle_panel(c, st, in);
    } else if (st.overlay == InGameOverlay::MissionPanel) {
        render_mission_panel(c, st, game, in);
    } else if (st.overlay == InGameOverlay::DiplomacyPanel) {
        render_diplomacy_panel(c, st, game, in, out);
    } else if (st.overlay == InGameOverlay::StatisticsPanel) {
        render_statistics_panel(c, st, game, in, out, icons);
    } else if (st.overlay == InGameOverlay::InGameMenu) {
        render_ingame_menu(c, st, game, mp, in, out);
    }

    // K4: Victory / Defeat / Bankruptcy End-of-Match Modal Overlay (f_09h23m45s)
    const bool show_match_result = st.result_open(game);
    const bool show_story = st.story_open();
    if (show_story) {
        render_story_text(c, st, in);
    }
    if (show_match_result) {
        const Rect mr{(c.width() - 520) / 2, (c.height() - 230) / 2, 520, 230};
        const std::string title =
            game.mission_over
                ? (game.local_player_victorious ? "MISSION ACCOMPLISHED" : "MISSION FAILED")
            : game.local_player_victorious
                ? "VICTORY  -  EMPIRE TRIUMPHANT!"
                : (game.local_player_bankrupt ? "BANKRUPTCY  -  TREASURY INSOLVENT"
                                              : "DEFEAT  -  COLONY LOST");
        c.draw_parchment_panel(mr, title);
        const std::string body_msg =
            game.mission_over ? (game.local_player_victorious ? "You have reached all goals."
                                                              : "You have lost this mission.")
            : game.local_player_victorious
                ? "All rival governors have fallen. Your empire rules the archipelago!"
                : (game.local_player_bankrupt
                       ? "Your coffers fell below -3000g past the grace period and creditors seized your colonies."
                       : "Your last settlement and flagship have been lost.");
        c.draw_text_centered(Rect{mr.x + 20, mr.y + 56, mr.w - 40, 32}, body_msg,
                             game.local_player_victorious ? theme::kAccentGreen : theme::kAccentRed);
        char stats[128];
        std::snprintf(stats, sizeof(stats), "Time: %s  |  Population: %lld  |  Treasury: %lldg",
                      format_time_hms(game.game_seconds).c_str(),
                      static_cast<long long>(game.total_population),
                      static_cast<long long>(game.gold));
        c.draw_text_centered(Rect{mr.x + 20, mr.y + 96, mr.w - 40, 24}, stats, theme::kInk);

        if (c.button(Rect{mr.x + 24, mr.bottom() - 54, 148, 32}, "Continue Sandbox", in, true,
                     theme::kAccentGreen)) {
            st.match_result_dismissed = true;
        }
        const auto after = game.mission_over && game.local_player_victorious &&
                                   !game.campaign_mission.empty()
                               ? st.next_mission(game.campaign_mission)
                               : std::nullopt;
        if (after) {
            if (c.button(Rect{mr.x + 186, mr.bottom() - 54, 148, 32}, "Next Mission", in, true,
                         theme::kAccentBlue)) {
                out.actions.push_back(start_scenario(st, *after));
            }
        } else if (c.button(Rect{mr.x + 186, mr.bottom() - 54, 148, 32}, "Load Saved Game", in, true,
                            theme::kAccentBlue)) {
            st.match_result_dismissed = true;
            st.overlay = InGameOverlay::InGameMenu;
            st.menu_tab = InGameMenuTab::SaveLoad;
        }
        if (c.button(Rect{mr.x + 348, mr.bottom() - 54, 148, 32}, "Main Menu", in, true,
                     theme::kAccentRed)) {
            st.match_result_dismissed = false;
            out.actions.push_back(ActReturnToMainMenu{});
        }
    }

    // Determine input capture accurately so clicks on the map pass straight through!
    if (modal_open || show_match_result || show_story) {
        out.captures_mouse = true;
        out.captures_keyboard = true;
    } else {
        if (!st.use_he_hud) {
            const Rect bottom_bar{0, c.height() - 30, c.width(), 30};
            out.captures_mouse = bar.contains(in.mouse_x, in.mouse_y) ||
                                 minimap_card_rect(c).contains(in.mouse_x, in.mouse_y) ||
                                 bottom_bar.contains(in.mouse_x, in.mouse_y);
            if (st.build_drawer_open) {
                out.captures_mouse =
                    out.captures_mouse ||
                    construction_drawer_rect(c).contains(in.mouse_x, in.mouse_y);
            }
        }
        out.captures_mouse = out.captures_mouse || panel_input || over_panel(st.overlay) ||
                             (mp_pill_rect.w > 0 && mp_pill_rect.contains(in.mouse_x, in.mouse_y)) ||
                             (chat_input_rect.w > 0 &&
                              chat_input_rect.contains(in.mouse_x, in.mouse_y));
        if (show_ship_panel) {
            const bool docked =
                game.selected_ship->is_own && game.selected_ship->nearby_kontor.has_value();
            out.captures_mouse =
                out.captures_mouse || ship_panel_rect(c, docked).contains(in.mouse_x, in.mouse_y);
        } else if (show_bldg_panel) {
            out.captures_mouse = out.captures_mouse ||
                                 building_inspector_rect(c).contains(in.mouse_x, in.mouse_y);
        }
        out.captures_keyboard = st.in_game_chat_open || st.save_name_focused;
    }
    (void)now_ms;
}

/// As large as allowed, while the screen shown keeps the units its fixed layout needs.
float view_zoom(const assets::Rgba& target, const UiState& st) {
    int w = 900, h = 600; // panels in the game adapt to the height
    switch (st.screen) {
    case AppScreen::MainMenu: h = 576; break;
    case AppScreen::SingleplayerSetup: h = 656; break;
    case AppScreen::ScenarioBrowser: h = 568; break;
    case AppScreen::LoadGame: h = 528; break;
    case AppScreen::MultiplayerHome: h = 632; break;
    case AppScreen::MultiplayerLobby: w = 964; h = 704; break;
    case AppScreen::InGame: break;
    }
    if (st.overlay == InGameOverlay::InGameMenu) {
        h = std::max(h, 600);
    }
    const float fits = std::min(static_cast<float>(target.width) / static_cast<float>(w),
                                static_cast<float>(target.height) / static_cast<float>(h));
    return std::max(1.0f, std::min(st.max_zoom, fits));
}

} // namespace

const char* research_effect_description(std::uint32_t id, bool german) {
    return research_effect_desc(id, german);
}

UiRenderResult render_and_handle_ui(assets::Rgba& target, UiState& state, const GameHudView& game,
                                    const MpHudView& mp, const UiInput& window_input,
                                    std::uint64_t now_ms, const UiIconProvider* icons) {
    UiRenderResult res;
    if (target.width == 0 || target.height == 0) {
        return res;
    }
    set_active_language(state.language);
    const float zoom = view_zoom(target, state);
    UiCanvas canvas(target, state.graphics.ui_scale, zoom);
    UiInput input = window_input;
    if (zoom != 1.0f) {
        const auto unit = [zoom](int v) {
            return static_cast<int>(std::floor(static_cast<float>(v) / zoom));
        };
        input.mouse_x = unit(input.mouse_x);
        input.mouse_y = unit(input.mouse_y);
    }
    canvas.set_text_select_all(&state.text_select_all);
    // The HE HUD is already in the target. Without panels, MP chrome or a match
    // result, the notification stack is the only part of the window we touch.
    const bool toasts_only = state.screen == AppScreen::InGame && state.use_he_hud &&
                             state.overlay == InGameOverlay::None && !mp.active &&
                             !state.story_open() && !state.result_open(game);
    if (state.dragging_panel != state.overlay || input.mouse_clicked) {
        state.dragging_panel = InGameOverlay::None;
    }
    // Non-InGame menus paint an opaque full-screen backdrop; only clear on fallback InGame HUD.
    if (state.screen == AppScreen::InGame && !state.use_he_hud) {
        canvas.clear();
    }

    if (state.screen != AppScreen::InGame) {
        res.captures_mouse = true;
        res.captures_keyboard = true;
        res.any_drawn = true;
        const UiInput bg_in = (state.overlay != InGameOverlay::None) ? UiInput{} : input;
        switch (state.screen) {
        case AppScreen::MainMenu:
            render_main_menu(canvas, state, game, bg_in, now_ms, res);
            break;
        case AppScreen::SingleplayerSetup:
            render_sp_setup(canvas, state, game, bg_in, now_ms, res);
            break;
        case AppScreen::ScenarioBrowser:
            render_scenario_browser(canvas, state, game, bg_in, now_ms, res);
            break;
        case AppScreen::LoadGame:
            render_load_screen(canvas, state, game, bg_in, now_ms, res);
            break;
        case AppScreen::MultiplayerHome:
            render_mp_home(canvas, state, game, mp, bg_in, now_ms, res);
            break;
        case AppScreen::MultiplayerLobby:
            render_mp_lobby(canvas, state, game, mp, bg_in, now_ms, res);
            break;
        case AppScreen::InGame:
            break;
        }
        // Settings modal reachable from Main Menu too!
        if (state.overlay == InGameOverlay::InGameMenu) {
            render_ingame_menu(canvas, state, game, mp, input, res);
        }
        if (state.graphics.show_fps && game.fps > 0.0) {
            char fbuf[32];
            std::snprintf(fbuf, sizeof(fbuf), "%.0f FPS", game.fps);
            const Rect fp{canvas.width() - 96, 14, 82, 24};
            canvas.fill_rect(fp, Color{34, 26, 18, 235});
            canvas.stroke_rect(fp, theme::kGoldBorder, 1);
            canvas.draw_text_centered(fp, fbuf, theme::kGoldBright, 1, true);
            if (input.mouse_clicked && state.overlay == InGameOverlay::None &&
                !state.startup_name_prompt && fp.contains(input.mouse_x, input.mouse_y)) {
                state.overlay = InGameOverlay::InGameMenu;
                state.menu_tab = InGameMenuTab::GraphicsWater;
            }
        }
    } else {
        release_menu_backdrop_cache();
        res.any_drawn = true;
        render_ingame_hud(canvas, state, game, mp, input, now_ms, res, icons);
    }

    if (!input.mouse_down) {
        if (state.dragging_panel == InGameOverlay::KontorPanel) {
            constexpr std::size_t kKontorIdx = static_cast<std::size_t>(InGameOverlay::KontorPanel);
            if (const auto& pos = state.panel_positions[kKontorIdx]) {
                const Rect base = kontor_panel_rect(canvas, state.use_he_hud);
                const int max_x = std::max(0, canvas.width() - base.w);
                const int max_y = std::max(0, canvas.height() - base.h);
                const int cx = std::clamp(pos->x, 0, max_x);
                const int cy = std::clamp(pos->y, 0, max_y);
                const float nx = max_x > 0 ? static_cast<float>(cx) / static_cast<float>(max_x)
                                           : 0.5f;
                const float ny = max_y > 0 ? static_cast<float>(cy) / static_cast<float>(max_y)
                                           : 0.5f;
                state.kontor_norm_pos = std::pair<float, float>{nx, ny};
                state.panel_positions[kKontorIdx].reset();
                state.kontor_pos_dirty = true;
            }
        }
        state.dragging_panel = InGameOverlay::None;
    }
    if (auto copied = canvas.take_copy_request(); !copied.empty()) {
        res.actions.push_back(ActCopyClipboard{std::move(copied)});
    }
    const auto toast_rows = draw_toasts(canvas, state, now_ms);
    if (toasts_only) {
        res.changed_rows = toast_rows;
    }
    canvas.draw_deferred_tooltip(input);
    res.drawn_rows = canvas.dirty_rows();
    res.typing_at = canvas.typing_at();
    return res;
}

Rect kontor_panel_default_rect(int canvas_w, int canvas_h, bool use_he_hud, float ui_scale) {
    const int pw = std::min(580, std::max(320, canvas_w - 32));
    const int ph = std::min(std::max(220, canvas_h - 96), 616);
    const int sidebar_w =
        (use_he_hud && canvas_w >= 960)
            ? std::min(canvas_w / 3,
                       static_cast<int>(std::lround(252.0f * std::clamp(ui_scale, 0.25f, 3.0f))))
            : 0;
    const int usable_w = std::max(pw, canvas_w - sidebar_w);
    const int px = std::clamp((usable_w - pw) / 2, 0, std::max(0, canvas_w - pw));
    const int py = std::clamp((canvas_h - ph) / 2, 0, std::max(0, canvas_h - ph));
    return Rect{px, py, pw, ph};
}

std::vector<SaveSlotInfo> scan_save_slots(const std::filesystem::path& saves_dir) {
    std::vector<SaveSlotInfo> out;
    std::error_code ec;
    if (!std::filesystem::exists(saves_dir, ec)) {
        return out;
    }
    for (const auto& entry : std::filesystem::directory_iterator(saves_dir, ec)) {
        if (!entry.is_regular_file(ec)) {
            continue;
        }
        const auto ext = entry.path().extension().string();
        if (ext != ".o153save" && ext != ".sav") {
            continue;
        }
        SaveSlotInfo info;
        info.path = entry.path();
        info.name = entry.path().stem().string();
        info.bytes = entry.file_size(ec);
        auto ftime = entry.last_write_time(ec);
        info.modified = ftime;
        auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
            ftime - std::filesystem::file_time_type::clock::now() +
            std::chrono::system_clock::now());
        const std::time_t tt = std::chrono::system_clock::to_time_t(sctp);
        std::tm tm_buf{};
#ifdef _WIN32
        localtime_s(&tm_buf, &tt);
#else
        localtime_r(&tt, &tm_buf);
#endif
        char tbuf[64];
        std::snprintf(tbuf, sizeof(tbuf), "%04d-%02d-%02d %02d:%02d", tm_buf.tm_year + 1900,
                      tm_buf.tm_mon + 1, tm_buf.tm_mday, tm_buf.tm_hour, tm_buf.tm_min);
        info.modified_label = tbuf;
        out.push_back(std::move(info));
    }
    std::sort(out.begin(), out.end(), [](const SaveSlotInfo& a, const SaveSlotInfo& b) {
        return a.modified > b.modified;
    });
    return out;
}

} // namespace anno::ui
