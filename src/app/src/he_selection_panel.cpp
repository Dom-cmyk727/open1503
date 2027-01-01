#include <algorithm>
#include <array>
#include <string>

#include <anno/app/golondrina.hpp>
#include <anno/app/he_selection_panel.hpp>
#include <anno/app/view_rotate.hpp>
#include <anno/assets/figure.hpp>
#include <anno/sim/types.hpp>
#include <anno/ui/i18n.hpp>
#include <anno/ui/screens.hpp>

namespace anno::app {

namespace {

inline std::string trs(std::string_view en) { return std::string(ui::tr(en)); }

constexpr const char* kFenster = "toolgfx/fenster.tex";

// Unshifted GOG / HE-Eng fenster.inc ACCESS IDs
constexpr int kTexMainUntergrund = 4;
constexpr int kTexMaxPic = 5;            // MAX_PIC (245x524 embossed castle blank stone slate)
constexpr int kTexMainTabIdle[4] = {8, 9, 10, 11};
constexpr int kTexMainTabHelpSel = 14;
constexpr int kTexMainTabOptionsSel = 15;
constexpr int kTexPlankeKlein = 1018;
constexpr int kTexPlankeGross = 1019;
constexpr int kTexForschungTab = 1024;          // FORSCHUNGSTAB (5 x 2: idle/selected, 42x46)
constexpr int kTexWissenIcon = 1034;            // WISSENICON (50x50 scholar/knowledge)
constexpr int kTexForschungMil1 = 1035;         // FORSCHUNGMILITAR1 (13 color icons, IDs 1..13)
constexpr int kTexForschungMil1Grey = 1048;     // FORSCHUNGMILITAR1_GRAU
constexpr int kTexForschungMainBk = 1062;       // FORSCHUNG_MAINBK (245x468 Tab 0 status)
constexpr int kTexForschungTreeBk = 1063;       // FORSCHUNG_ZIVILBK (245x468 Tabs 1..4 trees)
constexpr int kTexForschungMil2 = 1064;         // FORSCHUNGMILITAR2 (9 color icons, IDs 17..25)
constexpr int kTexForschungMil2Grey = 1073;     // FORSCHUNGMILITAR2_GRAU
constexpr int kTexForschungShips = 1083;        // FORSCHUNGSCHIFFE (color icons, IDs 33..38)
constexpr int kTexForschungShipsGrey = 1092;    // FORSCHUNGSCHIFFE_GRAU
constexpr int kTexForschungCivil = 1102;        // FORSCHUNGZIVIL (color icons, IDs 49..58)
constexpr int kTexForschungCivilGrey = 1113;    // FORSCHUNGZIVIL_GRAU
constexpr int kTexForschungQuestion = 1125;     // FORSCHUNGFRAGEUNDX (1125=?, 1126=X)
constexpr int kTexForschungFrame = 1127;        // FORSCHUNGRAHMEN (48x48)
constexpr int kTexDipScrollUp = 1141;           // DIPLISTE_SCROLL_PFEILE up
constexpr int kTexDipScrollDown = 1143;         // DIPLISTE_SCROLL_PFEILE down
constexpr int kTexListPlateSmall = 1145;        // SCHATTENPLATTE_KLEIN (212x181, 6 rows)
constexpr int kTexOptionSliderMinus = 1470;     // OPTION_SLIDER minus cap
constexpr int kTexOptionSliderPlus = 1472;      // OPTION_SLIDER plus cap
constexpr int kTexOptionSliderTrack = 1474;     // OPTION_SLIDER track (159x32)
constexpr int kTexOptionHelp = 1488;            // OPTION_HELPPLAYER (1488=on, 1489=off)
constexpr int kTexOptionLoad = 1490;            // OPTION_LADEN (94x81)
constexpr int kTexOptionExit = 1492;            // OPTION_EXIT (1492=closed door, 1493=open door)
constexpr int kTexOptionMusicBtn = 1494;        // OPTION_MUSIKICONS (51x55)
constexpr int kTexOptionUnchecked = 1496;       // OPTION_HACKERL empty box
constexpr int kTexOptionCheck = 1497;           // OPTION_HACKERL gold check tick
constexpr int kTexOptionBgList = 1498;          // OPTION_BACKGROUND_LIST (245x467)
constexpr int kTexOptionBgSaveList = 1499;      // OPTION_BK_SAVELIST (245x467)
constexpr int kTexOptionSave = 1500;            // OPTION_SPEICHERN (94x83)
constexpr int kTexOptionDelete = 1502;          // OPTION_LOESCHEN (56x69)
constexpr int kTexOptionScrollUp = 1504;        // OPTION_SCROLLER up
constexpr int kTexOptionScrollDown = 1506;      // OPTION_SCROLLER down
constexpr int kTexOptionNamePlank = 1508;       // OPTION_EINGABEPLANKE (239x52)
constexpr int kTexTownEmblem = 1421; // GRNATIVESCHILDER + 0 (Town/Kontor emblem)
constexpr int kTexShipEmblem = 1422; // GRNATIVESCHILDER + 1
constexpr int kTexChooseWarenTab = 836; // CHOOSEWAREN_TAB (4 categories x 2)

constexpr int kTexCitySubtabBase = 661;  // VIEWINFOSTADTTAB (8 x 2)
constexpr int kTexCityBalanceBk = 677;   // STADT_BILANZ_BK
constexpr int kTexCityBuildStop = 678;   // VIEWINFOSTADTAUSBAUSTOP (678=allowed, 679=denied)
constexpr int kTexVkEkBk = 855;          // VKEK_HINTERGRUND
constexpr int kTexVkEkAddDel = 856;      // VKEK_HINZUFUEGEN_VERWERFEN_NEW
constexpr int kTexSlotEmpty = 871;       // VKEK_WARENFACH_LEER
constexpr int kTexWarenRahmen = 835;     // WARENRAHMEN

constexpr int kTexProdBk = 872;          // PROUDUKTION_HINTERGRUND
constexpr int kTexProdPauseRun = 874;    // PROUDUKTION_STILLLEGEN (Zzz + X = running)
constexpr int kTexProdPauseSleep = 875;  // PROUDUKTION_STILLLEGEN (glowing Zzz = paused)
constexpr int kTexProdDownArrow = 878;   // PROD_INLEFT (20x47 down arrow)
constexpr int kTexStandBar1 = 879;       // MARKTSTAND_RAHMEN_1
constexpr int kTexStandBar2 = 880;       // MARKTSTAND_RAHMEN_2
constexpr int kTexInArrowL = 1285;       // INPFEIL left
constexpr int kTexInArrowR = 1286;       // INPFEIL right
constexpr int kTexAutoPlantFields = 1578; // ADDON_FELDERBAUEN (47x79)

constexpr int kTexHousePlate = 883;      // WOHNHAUS_PLATTE
constexpr int kTexMoodPortraitBase[5] = {884, 889, 894, 899, 904}; // PIONIER..ARISTOKRATEN_LAUNE
constexpr int kTexInfraIconBase = 771;   // WARENICONS_INFRA (771..784 for goods 76..89)
constexpr int kTexRedCross = 882;        // WARENICONS_ROTESKREUZ (36x35 unavailable slot X)
constexpr int kTexGoldCoin = 881;        // PROUDUKTION_GOLDSTUECK (21x24)
constexpr int kTexShipCannon = 770;      // WARENICONS_WAFFEN[7] = Ship Cannons (good 53)
constexpr int kTexUnitIconBase = 803;    // WARENICONS_SOLDAT (803..824; 811=Scout, 814=Mule)
constexpr int kTexCannonMinus = 1269;    // WERFT_PFEILE down/minus (24x17)
constexpr int kTexCannonPlus = 1267;     // WERFT_PFEILE up/plus (24x17)
constexpr int kTexShipyardBk = 909;      // VIEWINFOSCHIFFWERF_BK (219x466)
constexpr int kTexShipyardLocked = 1253; // WERFT_SCHIFFICONS_FRAGEZEICHEN (66x66)
constexpr int kTexShipyardShip0 = 1254;  // WERFT_SCHIFFICONS (66x66, 6 ships x 2)
constexpr int kTexShipyardCannon = 1266; // WERFT_KANONENICON (65x50)
constexpr int kTexShipyardArrow = 1267;  // WERFT_PFEILE (24x17 x 4)
constexpr int kTexShipyardBuild = 1271;  // WERFT_SCHIFFBAUEN (54x56: 1271/1272 build, 1273/1274 cancel)

constexpr int kTexShipSubtabBase = 924;  // VIEWINFOSCHIFFTAB_ADD (8 x 2)
constexpr int kTexShipMainBk = 973;      // VIEWINFOSCHIFFMAIN_BK
constexpr int kTexShipSep = 981;         // VIEWINFOSCHIFFMAIN_SEPERATOR
constexpr int kTexMakeKontor = 982;      // MAKEKONTORICON (107x111)
constexpr int kTexThrowCargo = 984;      // MAKEKONTORICON+2 (80x96)
constexpr int kTexShipFightBk = 986;     // VIEWINFOSCHIFFKAMPF_BK
constexpr int kTexShipPatrol = 987;      // VIEWINFOSCHIFFKAMPF_ICONS
constexpr int kTexShipFlag = 989;
constexpr int kTexShipStop = 991;
constexpr int kTexShipSink = 993;
constexpr int kTexUnitDismiss = 1330;    // AUFLOESEN (77x56 authentic land-unit dismiss icon)
constexpr int kTexAmountBase = 995;      // VIEWINFOSCHIFF_MENGENBALL (4 x 2: 1/5/10/50)
constexpr int kTexUnloadArrow = 1003;    // VIEWINFOSCHIFF_MENGENPFEILE (DOWN = unload)
constexpr int kTexLoadArrow = 1004;      // VIEWINFOSCHIFF_MENGENPFEILE (UP = load)
constexpr int kTexListPlate = 1011;      // SCHATTENPLATTE
constexpr int kTexShipRepair = 1016;     // VIEWINFOSCHIFF_WERFTREPERATUR
constexpr int kTexListRow = 1129;        // DIPLISTE_UNTERGRUND
constexpr int kTexRoutePlate = 1202;     // ROUTE_SCHTEENPLATTE
constexpr int kTexRouteActive = 1208;    // ROUTEAKTIV
constexpr int kTexRouteSet = 1214;       // ROUTENPUNKT_SETZEN

constexpr std::array<std::uint8_t, 3> kWhite = {255, 255, 255};
constexpr std::array<std::uint8_t, 3> kGold = {255, 224, 128};
constexpr std::array<std::uint8_t, 3> kRed = {255, 134, 116};
constexpr std::array<std::uint8_t, 3> kGreen = {130, 240, 130};
constexpr std::array<std::uint8_t, 3> kMuted = {205, 200, 185};

bool in_rect(double px, double py, int x, int y, int w, int h) {
    return px >= x && py >= y && px < x + w && py < y + h;
}

void fill_rect_rgba(assets::Rgba& dst, int x, int y, int w, int h, std::uint8_t r, std::uint8_t g,
                    std::uint8_t b, std::uint8_t a = 255) {
    const int x0 = std::max(0, x);
    const int y0 = std::max(0, y);
    const int x1 = std::min(static_cast<int>(dst.width), x + w);
    const int y1 = std::min(static_cast<int>(dst.height), y + h);
    for (int py = y0; py < y1; ++py) {
        for (int px = x0; px < x1; ++px) {
            const std::size_t i =
                (static_cast<std::size_t>(py) * dst.width + static_cast<std::size_t>(px)) * 4;
            if (a == 255) {
                dst.pixels[i] = r;
                dst.pixels[i + 1] = g;
                dst.pixels[i + 2] = b;
                dst.pixels[i + 3] = 255;
            } else {
                const int inv = 255 - a;
                dst.pixels[i] = static_cast<std::uint8_t>((r * a + dst.pixels[i] * inv) / 255);
                dst.pixels[i + 1] =
                    static_cast<std::uint8_t>((g * a + dst.pixels[i + 1] * inv) / 255);
                dst.pixels[i + 2] =
                    static_cast<std::uint8_t>((b * a + dst.pixels[i + 2] * inv) / 255);
                dst.pixels[i + 3] = 255;
            }
        }
    }
}

void draw_vertical_fill_bar(assets::Rgba& dst, int x, int y, int h, int pct, bool green_mode,
                            bool show_empty_track = false) {
    const int clamped = std::clamp(pct, 0, 100);
    if (!green_mode && !show_empty_track && clamped <= 0) {
        return; // Empty warehouse/cargo slot shows clean icon + 0 with no fill bar (HE parity)
    }
    // 1px dark groove separating the fill bar from the good icon + dark trough background
    fill_rect_rgba(dst, x - 1, y, 1, h, 20, 14, 10, 225);
    fill_rect_rgba(dst, x, y, 5, h, 24, 18, 14, 225);
    const int inner_h = std::max(1, h - 2);
    const int fill_h = (clamped * inner_h + 50) / 100;
    if (fill_h <= 0) {
        if (show_empty_track) {
            // Unmet house need / public service at 0%: crisp bottom crimson tick on empty trough.
            fill_rect_rgba(dst, x + 1, y + h - 3, 3, 2, 212, 56, 48, 255);
        }
        return;
    }
    if (green_mode) {
        fill_rect_rgba(dst, x + 1, y + h - 1 - fill_h, 3, fill_h, 70, 208, 64, 255);
        return;
    }
    // Authentic HE bottom-to-top warehouse/cargo vertical gradient:
    // bright orange (254,111,5) at bottom -> red-orange (225,83,6) mid -> crimson (166,30,12) top.
    const int y_bot = y + h - 2;
    const int y_top = y_bot - fill_h + 1;
    for (int py = y_top; py <= y_bot; ++py) {
        const float t = (inner_h > 1)
                            ? std::clamp(static_cast<float>(y_bot - py) / static_cast<float>(inner_h - 1),
                                         0.0f, 1.0f)
                            : 0.0f;
        float rf = 0.0f, gf = 0.0f, bf = 0.0f;
        if (t <= 0.5f) {
            const float u = t * 2.0f;
            rf = 254.0f + (225.0f - 254.0f) * u;
            gf = 111.0f + (83.0f - 111.0f) * u;
            bf = 5.0f + (6.0f - 5.0f) * u;
        } else {
            const float u = (t - 0.5f) * 2.0f;
            rf = 225.0f + (166.0f - 225.0f) * u;
            gf = 83.0f + (30.0f - 83.0f) * u;
            bf = 6.0f + (12.0f - 6.0f) * u;
        }
        const auto r = static_cast<std::uint8_t>(std::lround(rf));
        const auto g = static_cast<std::uint8_t>(std::lround(gf));
        const auto b = static_cast<std::uint8_t>(std::lround(bf));
        // 5px chiseled column: bright left bevel, solid core, shaded right edge
        fill_rect_rgba(dst, x, py, 1, 1, static_cast<std::uint8_t>(std::min(255, int{r} + 18)),
                       static_cast<std::uint8_t>(std::min(255, int{g} + 16)), b, 255);
        fill_rect_rgba(dst, x + 1, py, 3, 1, r, g, b, 255);
        fill_rect_rgba(dst, x + 4, py, 1, 1, static_cast<std::uint8_t>((int{r} * 3) / 4),
                       static_cast<std::uint8_t>((int{g} * 3) / 4),
                       static_cast<std::uint8_t>((int{b} * 3) / 4), 255);
    }
}

void blit_tex(assets::Rgba& canvas, UiTexCache& cache, const char* file, int tid, int x, int y) {
    if (const assets::Rgba* sp = cache.decode(file, tid)) {
        blit_ui_rgba_over(canvas, *sp, x, y);
    }
}

void blit_scaled(assets::Rgba& canvas, const assets::Rgba* sp, int x, int y, int tw, int th,
                 bool dimmed) {
    if (sp == nullptr || sp->width == 0u || sp->height == 0u || tw <= 0 || th <= 0) {
        return;
    }
    const int sw = static_cast<int>(sp->width);
    const int sh = static_cast<int>(sp->height);
    const int cw = static_cast<int>(canvas.width);
    const int ch = static_cast<int>(canvas.height);
    for (int dy = 0; dy < th; ++dy) {
        const int py = y + dy;
        if (py < 0 || py >= ch) {
            continue;
        }
        const int sy = (dy * sh) / th;
        for (int dx = 0; dx < tw; ++dx) {
            const int px = x + dx;
            if (px < 0 || px >= cw) {
                continue;
            }
            const int sx = (dx * sw) / tw;
            const std::size_t si =
                (static_cast<std::size_t>(sy) * sp->width + static_cast<std::size_t>(sx)) * 4u;
            const std::uint8_t sa = sp->pixels[si + 3];
            if (sa == 0u) {
                continue;
            }
            int sr = sp->pixels[si];
            int sg = sp->pixels[si + 1];
            int sb = sp->pixels[si + 2];
            if (dimmed) {
                // Keep rich warm icon color (never wash out to monochrome grey); gently darken
                // so disabled buttons stay clearly readable and visually cohesive.
                sr = (sr * 176) >> 8;
                sg = (sg * 170) >> 8;
                sb = (sb * 158) >> 8;
            }
            const std::size_t di =
                (static_cast<std::size_t>(py) * canvas.width + static_cast<std::size_t>(px)) * 4u;
            const int a = sa;
            const int inv = 255 - a;
            canvas.pixels[di + 0] = static_cast<std::uint8_t>((sr * a + canvas.pixels[di + 0] * inv) / 255);
            canvas.pixels[di + 1] = static_cast<std::uint8_t>((sg * a + canvas.pixels[di + 1] * inv) / 255);
            canvas.pixels[di + 2] = static_cast<std::uint8_t>((sb * a + canvas.pixels[di + 2] * inv) / 255);
            canvas.pixels[di + 3] = 255u;
        }
    }
}

void blit_tex_scaled(assets::Rgba& canvas, UiTexCache& cache, const char* file, int tid, int x,
                     int y, int tw, int th, bool dimmed) {
    blit_scaled(canvas, cache.decode(file, tid), x, y, tw, th, dimmed);
}

void blit_tex_dimmed(assets::Rgba& canvas, UiTexCache& cache, const char* file, int tid, int x,
                     int y) {
    const assets::Rgba* sp = cache.decode(file, tid);
    if (sp == nullptr) {
        return;
    }
    const int sw = static_cast<int>(sp->width);
    const int sh = static_cast<int>(sp->height);
    const int dw = static_cast<int>(canvas.width);
    const int dh = static_cast<int>(canvas.height);
    for (int sy = 0; sy < sh; ++sy) {
        const int dy = y + sy;
        if (dy < 0 || dy >= dh) {
            continue;
        }
        for (int sx = 0; sx < sw; ++sx) {
            const int dx = x + sx;
            if (dx < 0 || dx >= dw) {
                continue;
            }
            const std::size_t si =
                (static_cast<std::size_t>(sy) * sp->width + static_cast<std::size_t>(sx)) * 4u;
            const std::uint8_t sa = sp->pixels[si + 3];
            if (sa == 0u) {
                continue;
            }
            // Desaturate and darken to match real HE's disabled/filtered shipyard icons
            const int lum =
                (int{sp->pixels[si]} * 77 + int{sp->pixels[si + 1]} * 150 + int{sp->pixels[si + 2]} * 29) >>
                8;
            const int sr = (int{sp->pixels[si]} + lum * 2) / 5;
            const int sg = (int{sp->pixels[si + 1]} + lum * 2) / 5;
            const int sb = (int{sp->pixels[si + 2]} + lum * 2) / 5;
            const std::size_t di =
                (static_cast<std::size_t>(dy) * canvas.width + static_cast<std::size_t>(dx)) * 4u;
            const int a = sa;
            const int inv = 255 - a;
            canvas.pixels[di + 0] = static_cast<std::uint8_t>((sr * a + canvas.pixels[di + 0] * inv) / 255);
            canvas.pixels[di + 1] = static_cast<std::uint8_t>((sg * a + canvas.pixels[di + 1] * inv) / 255);
            canvas.pixels[di + 2] = static_cast<std::uint8_t>((sb * a + canvas.pixels[di + 2] * inv) / 255);
            canvas.pixels[di + 3] = 255;
        }
    }
}

void blit_tex_art_dimmed(assets::Rgba& canvas, UiTexCache& cache, const char* file, int tid,
                         int x, int y) {
    const assets::Rgba* sp = cache.decode(file, tid);
    if (sp == nullptr) {
        return;
    }
    const int sw = static_cast<int>(sp->width);
    const int sh = static_cast<int>(sp->height);
    const int dw = static_cast<int>(canvas.width);
    const int dh = static_cast<int>(canvas.height);
    for (int sy = 0; sy < sh; ++sy) {
        const int dy = y + sy;
        if (dy < 0 || dy >= dh) continue;
        for (int sx = 0; sx < sw; ++sx) {
            const int dx = x + sx;
            if (dx < 0 || dx >= dw) continue;
            const std::size_t si =
                (static_cast<std::size_t>(sy) * sp->width + static_cast<std::size_t>(sx)) * 4u;
            if (sp->pixels[si + 3] == 0u) continue;
            const std::size_t di =
                (static_cast<std::size_t>(dy) * canvas.width + static_cast<std::size_t>(dx)) * 4u;
            const int sr = sp->pixels[si], sg = sp->pixels[si + 1], sb = sp->pixels[si + 2];
            const int dr = canvas.pixels[di], dg = canvas.pixels[di + 1], db = canvas.pixels[di + 2];
            if (std::abs(sr - dr) + std::abs(sg - dg) + std::abs(sb - db) < 42) {
                continue; // Leave matching olive-stone background pixels seamless
            }
            const int lum = (sr * 77 + sg * 150 + sb * 29) >> 8;
            canvas.pixels[di] = static_cast<std::uint8_t>((dr * 2 + lum) / 3);
            canvas.pixels[di + 1] = static_cast<std::uint8_t>((dg * 2 + lum) / 3);
            canvas.pixels[di + 2] = static_cast<std::uint8_t>((db * 2 + lum) / 3);
            canvas.pixels[di + 3] = 255u;
        }
    }
}

void draw_shipyard_progress_bar(assets::Rgba& dst, int x, int y, int h, int pct) {
    // Authentic HE bottom-to-top vertical amber -> lime-green construction progress bar
    const int clamped = std::clamp(pct, 0, 100);
    fill_rect_rgba(dst, x - 1, y, 1, h, 20, 14, 10, 235);
    fill_rect_rgba(dst, x, y, 5, h, 24, 18, 14, 235);
    const int inner_h = std::max(1, h - 2);
    const int fill_h = (clamped * inner_h + 50) / 100;
    if (fill_h <= 0) {
        return;
    }
    const int y_bot = y + h - 2;
    const int y_top = y_bot - fill_h + 1;
    for (int py = y_top; py <= y_bot; ++py) {
        const float t = (inner_h > 1)
                            ? std::clamp(static_cast<float>(y_bot - py) / static_cast<float>(inner_h - 1),
                                         0.0f, 1.0f)
                            : 0.0f;
        const auto r = static_cast<std::uint8_t>(std::lround(238.0f + (72.0f - 238.0f) * t));
        const auto g = static_cast<std::uint8_t>(std::lround(176.0f + (226.0f - 176.0f) * t));
        const auto b = static_cast<std::uint8_t>(std::lround(28.0f + (44.0f - 28.0f) * t));
        fill_rect_rgba(dst, x, py, 1, 1, static_cast<std::uint8_t>(std::min(255, int{r} + 16)),
                       static_cast<std::uint8_t>(std::min(255, int{g} + 16)), b, 255);
        fill_rect_rgba(dst, x + 1, py, 3, 1, r, g, b, 255);
        fill_rect_rgba(dst, x + 4, py, 1, 1, static_cast<std::uint8_t>((int{r} * 3) / 4),
                       static_cast<std::uint8_t>((int{g} * 3) / 4),
                       static_cast<std::uint8_t>((int{b} * 3) / 4), 255);
    }
}

struct ShipyardShipMeta {
    std::uint32_t kind = 0;
    const char* name = "";
    std::int64_t gold = 0;
    std::uint32_t wood_t = 0;
    std::uint32_t cloth_t = 0;
    std::uint32_t ropes_t = 0;
    std::uint32_t holds = 0;
    std::uint32_t troops = 0;
    std::uint32_t max_cannons = 0;
    std::uint32_t upkeep = 0;
    bool needs_large = false;
    int tex_offset = 0; // offset from kTexShipyardShip0 (1254)
    std::size_t research_slot = 0;
};

// Authentic Anno 1503 3x2 Shipyard Grid (costs, holds, troops, cannons, upkeep from FigurenHeader.dat):
// Row 0 (Trade): Small Trader (1502), Med Trader (1505), Large Trader (1503)
// Row 1 (War):   Small Warship (1504), Med Warship (1506), Large Warship (1501)
constexpr std::array<ShipyardShipMeta, 7> kShipyardShips = {{
    {1502u, "Small Trader", 1500, 15u, 8u, 5u, 4u, 2u, 0u, 10u, false, 0, 0},
    {1505u, "Medium Trader", 2500, 25u, 10u, 7u, 6u, 2u, 4u, 15u, false, 2, 1},
    {1503u, "Large Trader", 3500, 35u, 15u, 10u, 8u, 3u, 6u, 15u, true, 4, 2},
    {1504u, "Small Warship", 1500, 15u, 8u, 5u, 2u, 6u, 6u, 10u, false, 6, 3},
    {1506u, "Medium Warship", 2500, 25u, 10u, 7u, 3u, 8u, 8u, 15u, false, 8, 4},
    {1501u, "Large Warship", 4000, 40u, 15u, 10u, 4u, 12u, 12u, 25u, true, 10, 5},
    // Optional fourth trader, unlocked with the Medium Trader.
    {sim::kGolondrinaKind, "La Golondrina", 2500, 25u, 10u, 7u, 4u, 2u, 2u, 15u, false, -1, 1},
}};

const ShipyardShipMeta* find_shipyard_ship(std::uint32_t kind) {
    for (const auto& s : kShipyardShips) {
        if (s.kind == kind) {
            return &s;
        }
    }
    return nullptr;
}

// Preserve the two 66px rows and the cost card. Only the trader row is divided into
// four cells when enabled. Drawing, hover and clicks use the same integer boundaries.
struct ShipyardCell {
    int x, y, w;
};

constexpr ShipyardCell shipyard_cell(std::size_t index, bool expanded) {
    const int i = static_cast<int>(index);
    if (expanded && (i < 3 || i == 6)) {
        const int col = i == 6 ? 3 : i;
        const int left = col * 198 / 4;
        return {800 + left, 377, (col + 1) * 198 / 4 - left};
    }
    return {800 + i % 3 * 66, 377 + i / 3 * 66, 66};
}

const ShipyardShipMeta* shipyard_hit(bool expanded, double x, double y) {
    const std::size_t count = expanded ? kShipyardShips.size() : 6u;
    for (std::size_t i = 0; i < count; ++i) {
        const auto cell = shipyard_cell(i, expanded);
        if (in_rect(x, y, cell.x, cell.y, cell.w, 66)) {
            return &kShipyardShips[i];
        }
    }
    return nullptr;
}

bool valid_staging(const ui::GameHudView& hud, const ui::BuildingHudInfo& bi,
                   const HeSelectionState& st) {
    return st.shipyard_id == bi.id &&
           (hud.allow_golondrina || st.shipyard_staged_kind != sim::kGolondrinaKind);
}

void draw_help_tab_selected(assets::Rgba& canvas, UiTexCache& cache, int dx) {
    blit_tex(canvas, cache, kFenster, kTexMainTabIdle[0], 779 + dx, 181);
    blit_tex(canvas, cache, kFenster, kTexMainTabIdle[1], 840 + dx, 181);
    blit_tex(canvas, cache, kFenster, kTexMainTabHelpSel, 901 + dx, 181);
    blit_tex(canvas, cache, kFenster, kTexMainTabIdle[3], 962 + dx, 181);
}

void draw_panel_bottom_separator(assets::Rgba& canvas, int dx, int ui_h) {
    if (ui_h <= 768) {
        return;
    }
    // Crisp 2px carved stone groove at y=766..767 separating active panel from lower column filler
    fill_rect_rgba(canvas, 779 + dx, 766, 245, 1, 38, 30, 20, 215);
    fill_rect_rgba(canvas, 779 + dx, 767, 245, 1, 188, 176, 150, 165);
}

std::optional<int> infra_icon_tex_id(sim::GoodsId g) {
    if (g >= 76u && g <= 89u) {
        return kTexInfraIconBase + static_cast<int>(g - 76u);
    }
    return std::nullopt;
}

std::optional<int> unit_icon_tex_id(std::uint32_t fig_kind) {
    // Authentic WARENICONS_SOLDAT (803..824) mapping from fenster.inc
    switch (fig_kind) {
    case 700u: return kTexUnitIconBase + 0;  // 803 Pikeman
    case 704u: return kTexUnitIconBase + 1;  // 804 Swordsman
    case 701u: return kTexUnitIconBase + 2;  // 805 Archer
    case 702u: return kTexUnitIconBase + 3;  // 806 Lancer
    case 705u: return kTexUnitIconBase + 4;  // 807 Cavalry
    case 709u: return kTexUnitIconBase + 5;  // 808 Crossbowman
    case 708u: return kTexUnitIconBase + 6;  // 809 Marksman
    case 703u: return kTexUnitIconBase + 7;  // 810 Musketeer
    case 717u: return kTexUnitIconBase + 8;  // 811 Scout (ERKUNDER)
    case 713u: return kTexUnitIconBase + 9;  // 812 Crew
    case 716u: return kTexUnitIconBase + 10; // 813 Medic
    case 718u: return kTexUnitIconBase + 11; // 814 Pack Mule (ESEL)
    case 706u: return kTexUnitIconBase + 12; // 815 Catapult
    case 710u: return kTexUnitIconBase + 14; // 817 Field Cannon
    case 711u: return kTexUnitIconBase + 16; // 819 Mortar
    case 712u: return kTexUnitIconBase + 18; // 821 Siege Tower
    default: return kTexUnitIconBase + 8;
    }
}

void draw_foreign_owner_badge(assets::Rgba& dst, UiTexCache& cache, int x, int y, int w,
                              const std::string& owner_name, std::uint8_t colour_slot,
                              bool owner_is_human, const char* fallback_en,
                              const char* fallback_de) {
    const int h = 42;
    fill_rect_rgba(dst, x, y, w, h, 30, 23, 17, 236);
    fill_rect_rgba(dst, x, y, w, 1, 152, 122, 76, 245);
    fill_rect_rgba(dst, x, y + h - 1, w, 1, 152, 122, 76, 245);
    fill_rect_rgba(dst, x, y, 1, h, 152, 122, 76, 245);
    fill_rect_rgba(dst, x + w - 1, y, 1, h, 152, 122, 76, 245);
    const auto& pal = assets::figure::kExtendedPlayerColours;
    const auto rgb = pal[static_cast<std::size_t>(colour_slot) % pal.size()];
    // Faction color swatch with crisp border + non-color role cue distinguishing Human vs AI (Review #15).
    fill_rect_rgba(dst, x + 8, y + 8, 12, 12, 16, 12, 10, 255);
    fill_rect_rgba(dst, x + 9, y + 9, 10, 10, rgb[0], rgb[1], rgb[2], 255);
    const std::string role_tag =
        owner_is_human ? (ui::is_german() ? "[Spieler / Fremd]" : "[Player / Foreign]")
                       : (ui::is_german() ? "[KI / Fremd]" : "[AI / Foreign]");
    draw_ui_text_rgba(dst, cache, role_tag, x + 26, y + 5, false, 0, kGold, false, true);
    const std::string lbl = !owner_name.empty()
                                ? owner_name
                                : std::string(ui::is_german() ? fallback_de : fallback_en);
    draw_ui_text_in_rect_rgba(dst, cache, lbl, x + 8, y + 21, w - 16, 18, kWhite);
}

void draw_good_slot(assets::Rgba& canvas, UiTexCache& cache, int x, int y, sim::GoodsId gid,
                    std::optional<std::uint32_t> tons, std::optional<int> bar_pct = std::nullopt,
                    bool green_bar = false, bool framed = false, bool grey_icon = false,
                    bool show_empty_bar = false) {
    if (const auto tid = goods_icon_tex_id(gid)) {
        // WARENICONS_BEDARF (727..740) have native greyed counterparts at +14 (741..754);
        // other goods (Building Materials 755..758, Raw 685..705, Weapons 763..770) dim smoothly.
        if (grey_icon && *tid >= 727 && *tid <= 740) {
            blit_tex(canvas, cache, kFenster, *tid + 14, x, y);
        } else if (grey_icon) {
            blit_tex_dimmed(canvas, cache, kFenster, *tid, x, y);
        } else {
            blit_tex(canvas, cache, kFenster, *tid, x, y);
        }
    } else if (const auto itid = infra_icon_tex_id(gid)) {
        // WARENICONS_INFRA (771..784) have greyed counterparts at +14 (785..798).
        const int use_tid = grey_icon ? (*itid + 14) : *itid;
        blit_tex(canvas, cache, kFenster, use_tid, x, y);
    } else if (gid >= 96u && gid <= 117u) {
        // WARENICONS_SOLDAT (803..824) map 1:1 to military/siege unit goods 96..117.
        blit_tex(canvas, cache, kFenster, kTexUnitIconBase + static_cast<int>(gid - 96u), x, y);
    } else {
        blit_tex(canvas, cache, kFenster, kTexSlotEmpty, x, y);
    }
    if (framed) {
        blit_tex(canvas, cache, kFenster, kTexWarenRahmen, x, y);
    }
    if (bar_pct.has_value()) {
        draw_vertical_fill_bar(canvas, x + 42, y + 1, 45, *bar_pct, green_bar, show_empty_bar);
    }
    if (tons.has_value()) {
        // Round >=1000t to match bottom HUD fmt_mat (e.g. 4970t -> "5k", M-3) and place stock
        // digits on a compact dark backing at the bottom-left so "0" never clashes with bright icons.
        const std::string tlbl = (*tons >= 1000u)
                                     ? (std::to_string((*tons + 500u) / 1000u) + "k")
                                     : std::to_string(*tons);
        const int badge_w = std::clamp(static_cast<int>(tlbl.size()) * 9 + 6, 14, 38);
        fill_rect_rgba(canvas, x + 2, y + 30, badge_w, 15, 16, 12, 8, 176);
        draw_ui_text_rgba(canvas, cache, tlbl, x + 4, y + 29, false, 0, kWhite, false, true);
    }
}

const ui::CityHudInfo* active_city_for(const ui::GameHudView& hud) {
    if (hud.own_cities.empty()) {
        return nullptr;
    }
    if (hud.selected_building) {
        for (const auto& c : hud.own_cities) {
            if (c.ref == hud.selected_building->city) {
                return &c;
            }
        }
    }
    const std::size_t idx = std::min(hud.selected_city_idx, hud.own_cities.size() - 1);
    return &hud.own_cities[idx];
}

std::string warehouse_good_name(const ui::CityHudInfo* city, sim::GoodsId gid) {
    if (city != nullptr) {
        for (const auto& r : city->goods) {
            if (r.id == gid && !r.name.empty()) {
                return r.name;
            }
        }
    }
    struct Pair {
        sim::GoodsId id;
        const char* en;
        const char* de;
    };
    static constexpr Pair kNames[] = {
        {1, "Iron Ore", "Eisenerz"},       {2, "Gold Ore", "Golderz"},
        {3, "Rock Salt", "Steinsalz"},     {4, "Gems", "Edelsteine"},
        {9, "Wool", "Wolle"},              {10, "Sugar", "Zucker"},
        {11, "Raw Tobacco", "Rohtabak"},   {12, "Meat", "Fleisch"},
        {13, "Grain", "Getreide"},         {14, "Flour", "Mehl"},
        {15, "Iron", "Eisen"},             {16, "Flax", "Flachs"},
        {17, "Hops", "Hopfen"},            {18, "Hides", "Tierh\xC3\xA4ute"},
        {19, "Ropes", "Seile"},            {20, "Silk", "Seide"},
        {21, "Indigo", "Indigo"},          {22, "Blubber", "Walspeck"},
        {23, "Charcoal", "Holzkohle"},     {26, "Food", "Nahrung"},
        {27, "Leather", "Leder"},          {28, "Salt", "Salz"},
        {29, "Alcohol", "Alkohol"},        {30, "Tobacco", "Tabakwaren"},
        {31, "Spices", "Gew\xC3\xBCrze"},  {32, "Herbs", "Heilkr\xC3\xA4uter"},
        {33, "Cloth", "Stoffe"},           {34, "Silk Cloth", "Seidenstoffe"},
        {35, "Lamp Oil", "Lampen\xC3\xB6l"},{36, "Clothing", "Kleidung"},
        {37, "Jewelry", "Schmuck"},        {38, "Furs", "Pelze"},
        {39, "Wine", "Wein"},              {41, "Tools", "Werkzeug"},
        {42, "Wood", "Holz"},              {43, "Bricks", "Ziegel"},
        {44, "Marble", "Marmor"},          {46, "Swords", "Schwerter"},
        {47, "Bows", "B\xC3\xB6gen"},      {48, "Crossbows", "Armbr\xC3\xBCste"},
        {49, "Muskets", "Musketen"},       {50, "Armor", "R\xC3\xBCstungen"},
        {51, "Lances", "Lanzen"},          {52, "Axes", "\xC3\x84xte"},
        {53, "Cannons", "Kanonen"},
    };
    for (const auto& p : kNames) {
        if (p.id == gid) {
            return ui::is_german() ? p.de : p.en;
        }
    }
    return (ui::is_german() ? "Ware #" : "Good #") + std::to_string(gid);
}

std::uint32_t city_tons_of(const ui::CityHudInfo* city, sim::GoodsId gid) {
    if (city == nullptr) {
        return 0u;
    }
    for (const auto& r : city->goods) {
        if (r.id == gid) {
            return r.tons;
        }
    }
    return 0u;
}

const std::vector<sim::GoodsId>& warehouse_category_goods(int city_subtab) {
    // Authentic Anno 1503 warehouse stock tabs 4..7 (matches f_00h27m30s.jpg & ui-warehouse-trade.md)
    static const std::vector<sim::GoodsId> kRaw = {
        1, 2, 3, 4, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23};
    static const std::vector<sim::GoodsId> kBuild = {41, 42, 43, 44};
    static const std::vector<sim::GoodsId> kConsumer = {
        26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39};
    static const std::vector<sim::GoodsId> kWeapons = {46, 47, 48, 49, 50, 51, 52, 53};
    static const std::vector<sim::GoodsId> kEmpty;
    switch (city_subtab) {
    case 4:
        return kRaw;
    case 5:
        return kBuild;
    case 6:
        return kConsumer;
    case 7:
        return kWeapons;
    default:
        return kEmpty;
    }
}

enum class ActivePanelMode {
    None,
    Ship,
    Unit,
    CityKontor,
    ForeignKontor,
    House,
    Shipyard,
    SchoolResearch,
    Building
};

ActivePanelMode resolve_panel_mode(const ui::GameHudView& hud, bool construction_open,
                                   bool info_view_open) {
    if (construction_open) {
        return ActivePanelMode::None;
    }
    if (hud.selected_ship.has_value()) {
        return ActivePanelMode::Ship;
    }
    if (hud.selected_unit.has_value()) {
        return ActivePanelMode::Unit;
    }
    if (hud.selected_building.has_value()) {
        if (!hud.selected_building->is_own) {
            if (hud.selected_building->is_trade_partner_kontor) {
                return ActivePanelMode::ForeignKontor;
            }
            return ActivePanelMode::Building;
        }
        if (hud.selected_building->is_market_or_kontor) {
            return ActivePanelMode::CityKontor;
        }
        if (hud.selected_building->is_house) {
            return ActivePanelMode::House;
        }
        if (hud.selected_building->is_shipyard) {
            return ActivePanelMode::Shipyard;
        }
        if (hud.selected_building->is_school_or_university) {
            return ActivePanelMode::SchoolResearch;
        }
        return ActivePanelMode::Building;
    }
    if (info_view_open && !hud.own_cities.empty()) {
        return ActivePanelMode::CityKontor;
    }
    return ActivePanelMode::None;
}

struct ShipTab0Layout {
    std::uint32_t max_h = 4;
    std::uint32_t max_u = 2;
    int sep1_y = 358;
    int hp_y = 370;
    int unit_y0 = 392;
    int unit_pitch = 52;
};

ShipTab0Layout ship_tab0_layout(const ui::ShipHudInfo& sh) {
    ShipTab0Layout l;
    l.max_h = std::clamp<std::uint32_t>(sh.max_holds, 1u, 8u);
    l.max_u = std::min<std::uint32_t>(sh.max_crew_slots, 12u);
    const bool two_cargo_rows = (l.max_h > 4u);
    l.sep1_y = two_cargo_rows ? 412 : 358;
    l.hp_y = two_cargo_rows ? 424 : 370;
    l.unit_y0 = two_cargo_rows ? 446 : 392;
    l.unit_pitch = (l.max_u > 8u) ? 52 : 54;
    return l;
}

// Vertical layout anchor for Ship Tab 4 (1 row of 4 holds vs 2 rows of 4 holds).
int ship_tab4_bar_y(const ui::ShipHudInfo& sh) {
    return sh.holds.size() > 4u ? 416 : 362;
}

void draw_ship_panel(assets::Rgba& canvas, int dx, UiTexCache& cache, const ui::GameHudView& hud,
                     const ui::ShipHudInfo& sh, const HeSelectionState& st) {
    draw_help_tab_selected(canvas, cache, dx);
    blit_tex(canvas, cache, kFenster, kTexMainUntergrund, 779 + dx, 244);
    blit_tex(canvas, cache, kFenster, kTexPlankeGross, 783 + dx, 252);
    blit_tex(canvas, cache, kFenster, kTexShipEmblem, 980 + dx, 249);
    if (st.rename_active && st.rename_is_ship && st.rename_ship == sh.id) {
        fill_rect_rgba(canvas, 787 + dx, 256, 190, 26, 22, 16, 10, 235);
        fill_rect_rgba(canvas, 787 + dx, 256, 190, 1, 242, 206, 92, 255);
        fill_rect_rgba(canvas, 787 + dx, 281, 190, 1, 242, 206, 92, 255);
        fill_rect_rgba(canvas, 787 + dx, 256, 1, 26, 242, 206, 92, 255);
        fill_rect_rgba(canvas, 976 + dx, 256, 1, 26, 242, 206, 92, 255);
        draw_ui_text_rgba(canvas, cache, st.rename_draft + "_", 791 + dx, 261, false, 184, kGold);
    } else {
        draw_ui_text_rgba(canvas, cache,
                          sh.group_size > 1 ? sh.label + " +" + std::to_string(sh.group_size - 1)
                                            : sh.label,
                          788 + dx, 261, true, 192, kWhite);
    }

    if (!sh.is_own) {
        // Foreign vessel privacy: show only vessel name, hull integrity, and faction owner.
        blit_tex(canvas, cache, kFenster, kTexShipMainBk, 779 + dx, 301);
        const int hp_pct = sh.max_hp > 0
                               ? static_cast<int>(std::min<std::uint32_t>(100u, sh.hp * 100u / sh.max_hp))
                               : 100;
        draw_ui_text_rgba(canvas, cache,
                          (ui::is_german() ? "Rumpf: " : "Hull: ") + std::to_string(sh.hp) + "/" +
                              std::to_string(sh.max_hp),
                          806 + dx, 340, true, 206, hp_pct > 40 ? kWhite : kRed);
        fill_rect_rgba(canvas, 822 + dx, 366, 174, 10, 24, 18, 14, 235);
        fill_rect_rgba(canvas, 824 + dx, 368, (170 * hp_pct) / 100, 6,
                       hp_pct > 50 ? 64 : 228, hp_pct > 50 ? 204 : 112, 52, 255);
        blit_tex(canvas, cache, kFenster, kTexShipSep, 828 + dx, 396);
        draw_foreign_owner_badge(canvas, cache, 804 + dx, 412, 208, sh.owner_name, sh.owner_colour,
                                 sh.owner_is_human, "Foreign Vessel", "Fremdes Schiff");
        return;
    }

    const int tab = std::clamp(st.ship_subtab, 0, 7);

    if (tab == 0) {
        // S1: Authentic HE Ship Status (exact ship-class cargo holds & up to 12 troop slots —
        // zero red-X clutter, matching real HE Cortana 3c/8u & Monique 4c/12u!)
        blit_tex(canvas, cache, kFenster, kTexShipMainBk, 779 + dx, 301);
        const auto lay = ship_tab0_layout(sh);
        const std::uint32_t cap_t = std::max<std::uint32_t>(1u, sh.hold_capacity_tons);
        for (std::uint32_t i = 0; i < lay.max_h; ++i) {
            const int sx = 806 + dx + static_cast<int>(i % 4u) * 54;
            const int sy = 304 + static_cast<int>(i / 4u) * 54;
            if (i < sh.holds.size() && sh.holds[i].goods != 0 && sh.holds[i].tons > 0) {
                const int pct =
                    std::min(100, static_cast<int>((sh.holds[i].tons * 100u) / cap_t));
                draw_good_slot(canvas, cache, sx, sy, sh.holds[i].goods, sh.holds[i].tons, pct,
                               false, false);
            } else {
                blit_tex(canvas, cache, kFenster, kTexSlotEmpty, sx, sy);
            }
        }
        blit_tex(canvas, cache, kFenster, kTexShipSep, 828 + dx, lay.sep1_y);

        // Compact Hull integrity bar (spaced cleanly between cargo and troops)
        const int hp_pct = sh.max_hp > 0
                               ? static_cast<int>(std::min<std::uint32_t>(100u, sh.hp * 100u / sh.max_hp))
                               : 100;
        draw_ui_text_rgba(canvas, cache,
                          (ui::is_german() ? "LP " : "HP ") + std::to_string(sh.hp) + "/" +
                              std::to_string(sh.max_hp),
                          810 + dx, lay.hp_y, false, 0, hp_pct > 40 ? kWhite : kRed);
        fill_rect_rgba(canvas, 946 + dx, lay.hp_y + 6, 68, 10, 24, 18, 14, 235);
        fill_rect_rgba(canvas, 948 + dx, lay.hp_y + 8, (64 * hp_pct) / 100, 6,
                       hp_pct > 50 ? 64 : 228, hp_pct > 50 ? 204 : 112, 52, 255);

        // Authentic Unit / Crew Transport Grid (exact ship capacity: 2, 3, 6, 8, or 12 slots!)
        for (std::uint32_t i = 0; i < lay.max_u; ++i) {
            const int ux = 806 + dx + static_cast<int>(i % 4u) * 54;
            const int uy = lay.unit_y0 + static_cast<int>(i / 4u) * lay.unit_pitch;
            if (i < sh.crew_units.size()) {
                const auto& cu = sh.crew_units[i];
                if (const auto utid = unit_icon_tex_id(cu.kind)) {
                    blit_tex(canvas, cache, kFenster, *utid, ux, uy);
                } else {
                    blit_tex(canvas, cache, kFenster, kTexSlotEmpty, ux, uy);
                }
                const int upct =
                    cu.max_hp > 0 ? static_cast<int>(std::min<std::uint32_t>(100u, cu.hp * 100u / cu.max_hp))
                                  : 100;
                draw_vertical_fill_bar(canvas, ux + 44, uy + 2, 46, upct, true);
            } else {
                blit_tex(canvas, cache, kFenster, kTexSlotEmpty, ux, uy);
            }
        }
        if (lay.max_u <= 4u) {
            // Extra breathing room when ship has <=4 crew slots: show location/trade status cleanly
            const int info_y = lay.unit_y0 + 58;
            const bool de = ui::is_german();
            const std::string loc =
                sh.nearby_kontor.has_value()
                    ? ((de ? "Bei " : "At ") +
                       (sh.nearby_city_name.empty() ? std::string("Kontor") : sh.nearby_city_name))
                    : (sh.has_order
                           ? std::string(trs("Sailing"))
                           : (sh.nearby_island.has_value()
                                  ? std::string(de ? "Vor K\xC3\xBCste verankert"
                                                   : "Anchored off coast")
                                  : std::string(trs("Anchored at sea"))));
            draw_ui_text_rgba(
                canvas, cache,
                sh.has_freight_route
                    ? trs(sh.freight_failed ? "Route blocked"
                                            : (sh.freight_suspended ? "Route paused"
                                                                    : "Trade route active"))
                    : loc,
                806 + dx, info_y, true, 206, sh.nearby_kontor.has_value() ? kGreen : kMuted);
            if (lay.max_u > 0u) {
                const char* unit_hint =
                    sh.crew_units.empty() ? (de ? " [G] Bord" : " [G] Board")
                                          : (de ? " [G] Land" : " [G] Land");
                draw_ui_text_in_rect_rgba(
                    canvas, cache,
                    (de ? "Truppen: " : "Units: ") +
                        std::to_string(sh.crew_units.size()) + "/" + std::to_string(lay.max_u) +
                        unit_hint,
                    806 + dx, info_y + 20, 206, 20, kGold);
            }
        }
        blit_tex(canvas, cache, kFenster, kTexShipSep, 828 + dx, 554);

        // Authentic Cannon & Firepower row (y = 570..640) — single clear count, no duplicate overlay
        blit_tex(canvas, cache, kFenster, kTexShipCannon, 806 + dx, 572);
        if (sh.max_cannons == 0u) {
            blit_tex(canvas, cache, kFenster, kTexRedCross, 813 + dx, 579);
            draw_ui_text_rgba(canvas, cache, trs("Unarmed"), 864 + dx, 574, false, 0, kMuted);
            draw_ui_text_rgba(canvas, cache, trs("Merchant hull"), 864 + dx, 594, false, 0, kMuted);
        } else {
            const int fp_pct =
                sh.cannons == 0 ? 0 : static_cast<int>((sh.cannons * 100u) / sh.max_cannons);
            draw_ui_text_rgba(canvas, cache,
                              (ui::is_german() ? "Kanonen: " : "Cannons: ") +
                                  std::to_string(sh.cannons) + "/" +
                                  std::to_string(sh.max_cannons),
                              864 + dx, 574, false, 0, sh.cannons > 0 ? kWhite : kRed);
            draw_ui_text_rgba(canvas, cache,
                              (ui::is_german() ? "Kraft: " : "Power: ") + std::to_string(fp_pct) +
                                  "%",
                              864 + dx, 594, false, 0, sh.cannons > 0 ? kGold : kMuted);
            if (sh.is_own && (sh.nearby_shipyard || sh.nearby_kontor_is_own)) {
                blit_tex(canvas, cache, kFenster, kTexCannonMinus, 954 + dx, 614);
                blit_tex(canvas, cache, kFenster, kTexCannonPlus, 986 + dx, 614);
            }
        }
        if (sh.upkeep > 0u) {
            draw_ui_text_rgba(canvas, cache,
                              (ui::is_german() ? "Unterhalt: " : "Upkeep: ") +
                                  std::to_string(sh.upkeep) + "g",
                              806 + dx, 628, false, 146, kGold, false, true);
        }
        // All 12 troop slots fit directly inside the 3x4 unit grid above (HE Monique parity).

        if (sh.is_own) {
            blit_tex(canvas, cache, kFenster, kTexThrowCargo, 802 + dx, 660);
            blit_tex(canvas, cache, kFenster, kTexMakeKontor, 912 + dx, 649);
        }
    } else if (tab == 1) {
        // S2: Ship Behaviour (Stop, Flag, Patrol/Auto-Shuttle, Scuttle)
        const bool de = ui::is_german();
        blit_tex(canvas, cache, kFenster, kTexShipFightBk, 779 + dx, 301);
        blit_tex(canvas, cache, kFenster, kTexShipStop, 846 + dx, 401);
        blit_tex(canvas, cache, kFenster, kTexShipFlag, 835 + dx, 576);
        blit_tex(canvas, cache, kFenster, kTexShipPatrol + (sh.has_freight_route && !sh.freight_suspended ? 1 : 0),
                 839 + dx, 672);
        blit_tex(canvas, cache, kFenster, kTexShipSink, 935 + dx, 677);
        draw_ui_text_rgba(canvas, cache, de ? "Stopp / Patrouille" : "Stop / Patrol", 806 + dx,
                          326, true, 206, kGold);
    } else if (tab == 2) {
        // S3: Repair
        const bool de = ui::is_german();
        blit_tex(canvas, cache, kFenster, kTexShipMainBk, 779 + dx, 301);
        blit_tex(canvas, cache, kFenster, kTexShipRepair, 856 + dx, 380);
        draw_ui_text_rgba(canvas, cache,
                          (de ? "Rumpf: " : "Hull: ") + std::to_string(sh.hp) + " / " +
                              std::to_string(sh.max_hp),
                          806 + dx, 330, true, 206, kWhite);
        draw_ui_text_rgba(
            canvas, cache,
            sh.hp >= sh.max_hp
                ? (de ? "Rumpf voll intakt" : "Hull at full strength")
                : (sh.nearby_shipyard ? (de ? "Klick f\xC3\xBCr Werft-Reparatur"
                                            : "Click to repair at Shipyard")
                                      : (de ? "Nahe Werft reparieren"
                                            : "Sail near a Shipyard to repair")),
            806 + dx, 490, true, 206,
            sh.hp >= sh.max_hp ? kMuted : (sh.nearby_shipyard ? kGreen : kGold));
    } else if (tab == 3) {
        // S4: Load / Unload at own Kontor (1:1 match to Real HE he_tab4.png!)
        blit_tex(canvas, cache, kFenster, kTexShipMainBk, 779 + dx, 301);
        const std::size_t hold_slots = sh.holds.size() > 4u ? 8u : 4u;
        for (std::size_t i = 0; i < hold_slots; ++i) {
            const int sx = 806 + dx + static_cast<int>(i % 4u) * 54;
            const int sy = 304 + static_cast<int>(i / 4u) * 54;
            const bool sel = (st.ship_hold_sel == i);
            if (i < sh.holds.size() && sh.holds[i].goods != 0 && sh.holds[i].tons > 0) {
                draw_good_slot(canvas, cache, sx, sy, sh.holds[i].goods, sh.holds[i].tons,
                               std::min(100, static_cast<int>(sh.holds[i].tons * 2)), false, sel);
            } else {
                blit_tex(canvas, cache, kFenster, kTexSlotEmpty, sx, sy);
                if (sel) {
                    blit_tex(canvas, cache, kFenster, kTexWarenRahmen, sx, sy);
                }
            }
        }
        // Single horizontal control bar strictly inside x = 806..1020 (zero overlap on left subtabs):
        // [Unload DOWN] [1] [5] [10] [50] [Load UP]
        // VIEWINFOSCHIFF_MENGENBALL layout in fenster.tex: +0..+3 = {1,5,10,50} OFF, +4..+7 = ON!
        const int bar_y = ship_tab4_bar_y(sh);
        blit_tex(canvas, cache, kFenster, kTexUnloadArrow, 806 + dx, bar_y);
        static constexpr std::uint32_t kAmts[4] = {1u, 5u, 10u, 50u};
        static constexpr int kBallX[4] = {842, 880, 915, 950};
        static constexpr int kBallDy[4] = {8, 5, 4, 3};
        for (int i = 0; i < 4; ++i) {
            const bool on = (st.ship_load_amount == kAmts[i]);
            blit_tex(canvas, cache, kFenster, kTexAmountBase + i + (on ? 4 : 0), kBallX[i] + dx,
                     bar_y + kBallDy[i]);
        }
        blit_tex(canvas, cache, kFenster, kTexLoadArrow, 986 + dx, bar_y);

        const int plank_y = bar_y + 52;
        const int cat_y = plank_y + 48;
        const int grid_y = cat_y + 62;
        if (sh.nearby_kontor.has_value()) {
            const bool de = ui::is_german();
            blit_tex(canvas, cache, kFenster, kTexPlankeKlein, 804 + dx, plank_y);
            blit_tex(canvas, cache, kFenster, kTexTownEmblem, 976 + dx, plank_y - 8);
            const std::string plank_lbl =
                sh.nearby_kontor_is_own
                    ? (sh.nearby_city_name.empty() ? "Kontor" : sh.nearby_city_name)
                    : ((sh.nearby_city_name.empty() ? "Partner" : sh.nearby_city_name) +
                       (de ? " [HANDEL]" : " [TRADE]"));
            draw_ui_text_rgba(canvas, cache, plank_lbl, 808 + dx, plank_y + 10, true, 164,
                              sh.nearby_kontor_is_own ? kWhite : kGold);
            // CHOOSEWAREN_TAB layout in fenster.tex: +0..+3 = {Raw, Build, Consumer, Weapons} OFF, +4..+7 = ON!
            const int cat = std::clamp(st.ship_trade_cat, 0, 3);
            for (int c = 0; c < 4; ++c) {
                blit_tex(canvas, cache, kFenster, kTexChooseWarenTab + c + (c == cat ? 4 : 0),
                         804 + dx + c * 54, cat_y);
            }
            // Match warehouse_category_goods(4 + cat): 0=Raw, 1=Building, 2=Consumer, 3=Weapons
            const auto& cat_goods = warehouse_category_goods(4 + cat);
            auto find_nearby_good = [&](sim::GoodsId gid) -> const ui::CityGoodRow* {
                for (const auto& cg : sh.nearby_city_goods) {
                    if (cg.id == gid) {
                        return &cg;
                    }
                }
                return nullptr;
            };
            std::uint32_t nearby_cap = 50u;
            if (sh.nearby_kontor_is_own && sh.nearby_island.has_value()) {
                for (const auto& c : hud.own_cities) {
                    if (c.ref.island == *sh.nearby_island && c.capacity_tons > 0u) {
                        nearby_cap = c.capacity_tons;
                        break;
                    }
                }
            }
            const std::size_t max_vis = (sh.holds.size() > 4u) ? 12u : 16u;
            const std::size_t pages =
                std::max<std::size_t>(1u, (cat_goods.size() + max_vis - 1u) / max_vis);
            const std::size_t page = static_cast<std::size_t>(
                std::clamp(st.ship_trade_page, 0, static_cast<int>(pages) - 1));
            const std::size_t start_i = page * max_vis;
            for (std::size_t i = 0; i < max_vis && start_i + i < cat_goods.size(); ++i) {
                const sim::GoodsId gid = cat_goods[start_i + i];
                const int gx = 805 + dx + static_cast<int>(i % 4) * 52;
                const int gy = grid_y + static_cast<int>(i / 4) * 52;
                const ui::CityGoodRow* cg = find_nearby_good(gid);
                std::uint32_t t = cg != nullptr ? cg->tons : 0u;
                bool offered = true;
                bool for_sale = false;
                bool wanted = false;
                std::uint32_t trade_price = 0u;
                if (!sh.nearby_kontor_is_own) {
                    for_sale = (cg != nullptr && cg->sell_slot != sim::kAppendIndex &&
                                cg->tons > cg->sell_above);
                    wanted = (cg != nullptr && cg->buy_slot != sim::kAppendIndex);
                    t = for_sale ? (cg->tons - cg->sell_above) : 0u;
                    offered = for_sale || wanted;
                    if (for_sale && cg != nullptr) {
                        trade_price = cg->sell_price > 0u ? cg->sell_price : cg->price;
                    } else if (wanted && cg != nullptr) {
                        trade_price = cg->buy_price > 0u ? cg->buy_price : cg->price;
                    }
                }
                const std::optional<int> bar_pct =
                    (t > 0u) ? std::optional<int>(std::clamp(
                                   static_cast<int>((t * 100u) / nearby_cap), 1, 100))
                             : std::nullopt;
                draw_good_slot(canvas, cache, gx, gy, gid, t, bar_pct, false,
                               !sh.nearby_kontor_is_own && for_sale, !offered);
                if (!sh.nearby_kontor_is_own && offered && trade_price > 0u) {
                    const std::string pstr = std::to_string(trade_price) + "g";
                    const int pw = std::clamp(static_cast<int>(pstr.size()) * 7 + 6, 18, 42);
                    fill_rect_rgba(canvas, gx + 1, gy + 1, pw, 13, 18, 14, 10, 204);
                    draw_ui_text_rgba(canvas, cache, pstr, gx + 3, gy, false, pw - 2,
                                      for_sale ? kGreen : kGold, false, true);
                    if (wanted && !for_sale) {
                        fill_rect_rgba(canvas, gx, gy, 46, 2, 76, 198, 246, 235);
                        fill_rect_rgba(canvas, gx, gy + 45, 46, 2, 76, 198, 246, 235);
                    }
                }
            }
            if (pages > 1u) {
                const int py = 736;
                fill_rect_rgba(canvas, 805 + dx, py, 44, 24, 70, 52, 34, 235);
                draw_ui_text_in_rect_rgba(canvas, cache, "<", 805 + dx, py, 44, 24, kGold);
                fill_rect_rgba(canvas, 853 + dx, py, 108, 24, 48, 36, 26, 225);
                draw_ui_text_in_rect_rgba(canvas, cache,
                                          std::to_string(page + 1) + " / " + std::to_string(pages),
                                          853 + dx, py, 108, 24, kWhite);
                fill_rect_rgba(canvas, 965 + dx, py, 44, 24, 70, 52, 34, 235);
                draw_ui_text_in_rect_rgba(canvas, cache, ">", 965 + dx, py, 44, 24, kGold);
            }
        } else {
            const bool de = ui::is_german();
            draw_ui_text_rgba(canvas, cache,
                              de ? "Nahe eigenem oder" : "Sail near own or", 806 + dx, plank_y + 20,
                              true, 206, kMuted);
            draw_ui_text_rgba(canvas, cache,
                              de ? "Handelspartner-Kontor" : "trade-partner Kontor", 806 + dx,
                              plank_y + 46, true, 206, kMuted);
        }
    } else if (tab == 5) {
        // S6: Ship list (paginated 12/page so >12 ships remain reachable)
        blit_tex(canvas, cache, kFenster, kTexListPlate, 806 + dx, 320);
        constexpr std::size_t kPerPage = 12u;
        const std::size_t pages =
            std::max<std::size_t>(1u, (hud.own_ships.size() + kPerPage - 1u) / kPerPage);
        const std::size_t page = static_cast<std::size_t>(
            std::clamp(st.ship_list_page, 0, static_cast<int>(pages) - 1));
        const std::size_t start_i = page * kPerPage;
        for (std::size_t r = 0; r < kPerPage && start_i + r < hud.own_ships.size(); ++r) {
            const auto& os = hud.own_ships[start_i + r];
            const int ry = 320 + static_cast<int>(r) * 28;
            blit_tex(canvas, cache, kFenster, kTexListRow, 806 + dx, ry);
            draw_ui_text_rgba(canvas, cache, os.label, 814 + dx, ry + 3, false, 184,
                              os.id == sh.id ? kGold : kWhite);
            // Authentic HE slim vertical HP bar on the right end of each ship list row.
            const int hp = std::clamp(os.hp_pct, 0, 100);
            const int bh = 20;
            const int fh = (bh * hp) / 100;
            fill_rect_rgba(canvas, 1000 + dx, ry + 4, 4, bh, 22, 16, 12, 235);
            if (fh > 0) {
                fill_rect_rgba(canvas, 1001 + dx, ry + 4 + (bh - fh), 2, fh,
                               hp > 50 ? 64 : 232, hp > 50 ? 228 : 112, 54, 255);
            }
        }
        if (pages > 1u) {
            const int py = 666;
            fill_rect_rgba(canvas, 806 + dx, py, 44, 24, 70, 52, 34, 235);
            draw_ui_text_in_rect_rgba(canvas, cache, "<", 806 + dx, py, 44, 24, kGold);
            fill_rect_rgba(canvas, 854 + dx, py, 114, 24, 48, 36, 26, 225);
            draw_ui_text_in_rect_rgba(canvas, cache,
                                      std::to_string(page + 1) + " / " + std::to_string(pages),
                                      854 + dx, py, 114, 24, kWhite);
            fill_rect_rgba(canvas, 972 + dx, py, 44, 24, 70, 52, 34, 235);
            draw_ui_text_in_rect_rgba(canvas, cache, ">", 972 + dx, py, 44, 24, kGold);
        }
    } else if (tab == 7) {
        // S8: Trade Route — show real port names with active stop highlighted!
        blit_tex(canvas, cache, kFenster, kTexRoutePlate, 806 + dx, 321);
        auto stop_port_name = [&](sim::BuildingId wh, std::size_t idx) -> std::string {
            for (const auto& oc : hud.own_cities) {
                if (oc.kontor_id && *oc.kontor_id == wh) {
                    return oc.name;
                }
            }
            for (const auto& fp : hud.trade_partner_ports) {
                if (fp.first == wh) {
                    return fp.second;
                }
            }
            const sim::IslandId iid = sim::island_of(wh);
            if (iid.valid()) {
                for (const auto& oc : hud.own_cities) {
                    if (oc.ref.island == iid) {
                        return oc.name + " (!)";
                    }
                }
            }
            return "Stop " + std::to_string(idx + 1);
        };
        if (sh.route_stops.empty()) {
            blit_tex(canvas, cache, kFenster, kTexListRow, 806 + dx, 322);
            draw_ui_text_rgba(canvas, cache, trs("New entry"), 816 + dx, 325, false, 0, kWhite);
        } else {
            for (std::size_t i = 0; i < sh.route_stops.size() && i < 5; ++i) {
                const int ry = 322 + static_cast<int>(i) * 28;
                blit_tex(canvas, cache, kFenster, kTexListRow, 806 + dx, ry);
                const bool active_stop =
                    sh.has_freight_route && (i == static_cast<std::size_t>(sh.freight_stop_index));
                const std::string lbl = std::to_string(i + 1) + ". " +
                                        stop_port_name(sh.route_stops[i].warehouse, i);
                draw_ui_text_rgba(canvas, cache, lbl, 816 + dx, ry + 3, false, 188,
                                  active_stop ? kGold : kWhite);
            }
        }
        blit_tex(canvas, cache, kFenster, kTexRouteActive + (sh.has_freight_route && !sh.freight_suspended ? 1 : 0),
                 806 + dx, 476);
        blit_tex(canvas, cache, kFenster, kTexRouteSet, 924 + dx, 485);
        draw_ui_text_rgba(canvas, cache, trs("Click icon to edit"), 806 + dx, 540, true, 206, kMuted);
        // Compact route summary card below the action buttons so Tab 7 isn't blank stone.
        {
            const bool de_r = ui::is_german();
            fill_rect_rgba(canvas, 806 + dx, 566, 204, 108, 36, 28, 20, 185);
            fill_rect_rgba(canvas, 806 + dx, 566, 204, 1, 148, 122, 74, 210);
            fill_rect_rgba(canvas, 806 + dx, 673, 204, 1, 148, 122, 74, 210);
            std::string status_s =
                !sh.has_freight_route
                    ? (de_r ? "Status: Inaktiv" : "Status: No Route")
                    : (sh.freight_failed
                           ? (de_r ? "Status: Gestoppt (!)" : "Status: Failed (!)")
                           : (sh.freight_suspended
                                  ? (de_r ? "Status: Pausiert" : "Status: Paused")
                                  : (de_r ? "Status: Aktiv" : "Status: Running")));
            draw_ui_text_rgba(canvas, cache, status_s, 812 + dx, 574, false, 192,
                              sh.freight_failed
                                  ? kRed
                                  : (sh.has_freight_route && !sh.freight_suspended ? kGreen : kGold));
            if (sh.has_freight_route) {
                draw_ui_text_rgba(
                    canvas, cache,
                    (de_r ? "Zyklen: " : "Cycles: ") + std::to_string(sh.freight_cycles),
                    812 + dx, 598, false, 192, kWhite);
                const std::size_t si =
                    sh.route_stops.empty()
                        ? 0u
                        : std::min<std::size_t>(sh.freight_stop_index, sh.route_stops.size() - 1u);
                if (si < sh.route_stops.size() && !sh.route_stops[si].actions.empty()) {
                    const auto& a0 = sh.route_stops[si].actions[0];
                    const std::string gnm = warehouse_good_name(nullptr, a0.goods);
                    const std::string ord =
                        std::string(a0.direction == sim::FreightDirection::LoadTarget ? "L:" : "U:") +
                        std::to_string(a0.tons) + "t " + gnm;
                    draw_ui_text_rgba(canvas, cache, ord, 812 + dx, 622, false, 192, kGold);
                }
            }
            draw_ui_text_rgba(canvas, cache,
                              de_r ? "Taste [T]: Routen-Editor" : "Press [T]: Route Editor",
                              812 + dx, 648, false, 192, kMuted);
        }
    } else {
        // Tabs 4 / 6 (Sell ship / Buy ship)
        blit_tex(canvas, cache, kFenster, kTexShipMainBk, 779 + dx, 301);
        draw_ui_text_rgba(canvas, cache, tab == 4 ? "Sell Ship" : "Ships for Sale", 806 + dx, 340,
                          true, 206, kGold);
        draw_ui_text_rgba(canvas, cache, trs("No offers available"), 806 + dx, 386, true, 206,
                          kMuted);
    }
    for (int k = 0; k < 8; ++k) {
        const int tid = kTexShipSubtabBase + 2 * k + (k == tab ? 1 : 0);
        blit_tex(canvas, cache, kFenster, tid, 762 + dx, 303 + 46 * k);
    }
}

void draw_unit_panel(assets::Rgba& canvas, int dx, UiTexCache& cache,
                     const ui::LandUnitHudInfo& u, const HeSelectionState& st) {
    // 1:1 Anno 1503 History Edition Scout / Land Unit right-sidebar panel:
    // header plank ("Scout"), 2 protruding left sub-tabs (? Overview / -> Trade),
    // unit icon(s) + HP bar, 2 cargo slots, Dismiss skull, Build Markthaus, and Board Ship.
    draw_help_tab_selected(canvas, cache, dx);
    blit_tex(canvas, cache, kFenster, kTexMainUntergrund, 779 + dx, 244);
    blit_tex(canvas, cache, kFenster, kTexPlankeGross, 783 + dx, 252);
    draw_ui_text_rgba(canvas, cache, u.name, 788 + dx, 261, true, 226, kWhite);

    if (!u.is_own) {
        // Foreign land unit privacy: show only unit icon, health bar, and faction owner.
        blit_tex(canvas, cache, kFenster, kTexShipMainBk, 779 + dx, 301);
        if (const auto t1 = unit_icon_tex_id(u.kind)) {
            blit_tex(canvas, cache, kFenster, *t1, 882 + dx, 316);
        }
        const int hp_pct =
            u.max_hp > 0 ? static_cast<int>(std::min<std::uint32_t>(100u, u.hp * 100u / u.max_hp))
                         : 100;
        draw_ui_text_rgba(canvas, cache,
                          (ui::is_german() ? "Gesundheit: " : "Health: ") + std::to_string(u.hp) +
                              " / " + std::to_string(u.max_hp),
                          806 + dx, 376, true, 206, kWhite);
        fill_rect_rgba(canvas, 816 + dx, 396, 184, 8, 28, 22, 16, 235);
        const int fw = (hp_pct * 182 + 50) / 100;
        if (fw > 0) {
            fill_rect_rgba(canvas, 817 + dx, 397, fw, 6,
                           hp_pct > 50 ? 68 : 220, hp_pct > 25 ? 204 : 68, 56, 255);
        }
        blit_tex(canvas, cache, kFenster, kTexShipSep, 828 + dx, 418);
        draw_foreign_owner_badge(canvas, cache, 804 + dx, 432, 208, u.owner_name, u.colour,
                                 u.owner_is_human, "Foreign Unit", "Fremde Einheit");
        return;
    }

    const int tab = std::clamp(st.unit_subtab, 0, 1);
    if (tab == 0) {
        blit_tex(canvas, cache, kFenster, kTexShipMainBk, 779 + dx, 301);
        // Unit icon (Scout + Pack Mule pair side-by-side when mule is attached)
        const int icon_y = 312;
        if (u.is_scout && u.has_mule) {
            if (const auto t1 = unit_icon_tex_id(717u)) {
                blit_tex(canvas, cache, kFenster, *t1, 846 + dx, icon_y);
            }
            if (const auto t2 = unit_icon_tex_id(718u)) {
                blit_tex(canvas, cache, kFenster, *t2, 912 + dx, icon_y);
            }
        } else {
            if (const auto t1 = unit_icon_tex_id(u.kind)) {
                blit_tex(canvas, cache, kFenster, *t1, 882 + dx, icon_y);
            }
        }
        // Health bar
        const int hp_pct =
            u.max_hp > 0 ? static_cast<int>(std::min<std::uint32_t>(100u, u.hp * 100u / u.max_hp))
                         : 100;
        draw_ui_text_rgba(canvas, cache,
                          (ui::is_german() ? "Gesundheit: " : "Health: ") + std::to_string(u.hp) +
                              " / " + std::to_string(u.max_hp),
                          806 + dx, 364, true, 206, kWhite);
        fill_rect_rgba(canvas, 816 + dx, 388, 184, 8, 28, 22, 16, 235);
        const int fw = (hp_pct * 182 + 50) / 100;
        if (fw > 0) {
            fill_rect_rgba(canvas, 817 + dx, 389, fw, 6,
                           hp_pct > 50 ? 68 : 220, hp_pct > 25 ? 204 : 68, 56, 255);
        }
        blit_tex(canvas, cache, kFenster, kTexShipSep, 828 + dx, 404);

        // Authentic HE 2-slot Scout cargo hold row
        if (u.is_scout) {
            draw_ui_text_rgba(canvas, cache, trs("Pack Cargo"), 806 + dx, 414, true, 206, kGold);
            for (int i = 0; i < 2; ++i) {
                const int sx = 846 + dx + i * 64;
                const int sy = 434;
                const auto& h = u.holds[static_cast<std::size_t>(i)];
                if (h.goods != 0u && h.tons > 0u) {
                    const int pct = std::min(100, static_cast<int>(h.tons * 2u));
                    draw_good_slot(canvas, cache, sx, sy, h.goods, h.tons, pct, false, false);
                } else {
                    blit_tex(canvas, cache, kFenster, kTexSlotEmpty, sx, sy);
                }
            }
        }
        draw_ui_text_rgba(canvas, cache, u.status_text, 804 + dx, 502, true, 210, kMuted);

        // Quick "Board Ship (G)" button when near an owned ship
        if (u.is_own && u.can_board_ship) {
            fill_rect_rgba(canvas, 814 + dx, 540, 190, 32, 62, 46, 28, 240);
            fill_rect_rgba(canvas, 814 + dx, 540, 190, 1, 208, 168, 82, 255);
            fill_rect_rgba(canvas, 814 + dx, 571, 190, 1, 208, 168, 82, 255);
            draw_ui_text_rgba(canvas, cache, trs("Board Ship (G)"), 814 + dx, 548, true, 190, kGold);
        } else if (u.is_own && u.is_scout) {
            // Keep instruction well clear of the panel divider around y=546 (U-18)
            draw_ui_text_rgba(canvas, cache, trs("Walk near hills to prospect"), 804 + dx, 524, true,
                              210, kWhite);
        }

        if (u.is_own && u.is_scout) {
            for (int i = 0; i < 2; ++i) {
                const int bx = 814 + i * 98 + dx;
                fill_rect_rgba(canvas, bx, 584, 92, 32, 62, 46, 28, 240);
                fill_rect_rgba(canvas, bx, 584, 92, 1, 208, 168, 82, 255);
                fill_rect_rgba(canvas, bx, 615, 92, 1, 208, 168, 82, 255);
                draw_ui_text_rgba(canvas, cache,
                                  ui::is_german() ? (i == 0 ? "Laden" : "Entladen")
                                                  : (i == 0 ? "Load" : "Unload"),
                                  bx, 592, true, 92, kGold);
            }
        }

        // Bottom actions matching HE Scout panel: Dismiss (AUFLOESEN 1330) + Build Market House
        if (u.is_own) {
            blit_tex(canvas, cache, kFenster, kTexUnitDismiss, 804 + dx, 676);
            draw_ui_text_rgba(canvas, cache, trs("Dismiss"), 798 + dx, 738, true, 84, kMuted);
            if (u.can_build_markthaus) {
                blit_tex(canvas, cache, kFenster, kTexMakeKontor, 912 + dx, 649);
                draw_ui_text_rgba(canvas, cache,
                                  ui::is_german() ? "Markthaus [M]" : "Market [M]", 912 + dx, 738,
                                  true, 107, kGold);
            }
        }
    } else {
        // Tab 1: Auto Trade / Exploration Orders
        blit_tex(canvas, cache, kFenster, kTexRoutePlate, 781 + dx, 301);
        draw_ui_text_rgba(canvas, cache, trs("Scout Orders"), 806 + dx, 326, true, 206, kGold);
        draw_ui_text_rgba(canvas, cache, trs("RClick hills: Prospect"), 806 + dx, 364, true, 206,
                          kWhite);
        draw_ui_text_rgba(canvas, cache, trs("M: Build Market House"), 806 + dx, 392, true, 206,
                          kWhite);
        draw_ui_text_rgba(canvas, cache, trs("G: Board nearby ship"), 806 + dx, 420, true, 206,
                          kWhite);
    }

    // 2 authentic HE left sub-tabs: Tab 0 = Overview (?), Tab 1 = Trade/Orders (->)
    blit_tex(canvas, cache, kFenster, kTexShipSubtabBase + 0 + (tab == 0 ? 1 : 0), 762 + dx, 303);
    blit_tex(canvas, cache, kFenster, kTexShipSubtabBase + 14 + (tab == 1 ? 1 : 0), 762 + dx, 349);
}

void draw_city_panel(assets::Rgba& canvas, int dx, UiTexCache& cache, const ui::GameHudView& hud,
                     const ui::CityHudInfo* city, const HeSelectionState& st) {
    draw_help_tab_selected(canvas, cache, dx);
    blit_tex(canvas, cache, kFenster, kTexMainUntergrund, 779 + dx, 244);
    blit_tex(canvas, cache, kFenster, kTexPlankeGross, 783 + dx, 252);
    blit_tex(canvas, cache, kFenster, kTexTownEmblem, 980 + dx, 249);
    const std::string cname =
        (city != nullptr && !city->name.empty()) ? city->name : trs("Settlement");
    if (st.rename_active && !st.rename_is_ship && city != nullptr && st.rename_city == city->ref) {
        fill_rect_rgba(canvas, 787 + dx, 256, 190, 26, 22, 16, 10, 235);
        fill_rect_rgba(canvas, 787 + dx, 256, 190, 1, 242, 206, 92, 255);
        fill_rect_rgba(canvas, 787 + dx, 281, 190, 1, 242, 206, 92, 255);
        fill_rect_rgba(canvas, 787 + dx, 256, 1, 26, 242, 206, 92, 255);
        fill_rect_rgba(canvas, 976 + dx, 256, 1, 26, 242, 206, 92, 255);
        draw_ui_text_rgba(canvas, cache, st.rename_draft + "_", 791 + dx, 261, false, 184, kGold);
    } else {
        draw_ui_text_rgba(canvas, cache, cname, 788 + dx, 261, true, 192, kWhite);
    }

    const int tab = std::clamp(st.city_subtab, 0, 7);

    if (tab == 0) {
        // City Balance + Deny Building Materials toggle (matches f_00h23m45s.jpg)
        blit_tex(canvas, cache, kFenster, kTexCityBalanceBk, 779 + dx, 301);
        if (city != nullptr) {
            const std::int64_t bal =
                city->sales + city->trade_sales - city->civil_cost - city->trade_purchases -
                city->military_cost;
            const std::array<std::int64_t, 8> vals = {
                city->population,      city->sales,          city->civil_cost,
                city->trade_purchases > 0 ? -city->trade_purchases : city->trade_purchases,
                city->trade_sales,     city->military_cost,
                bal,                   city->knowledge};
            static constexpr std::array<int, 8> kRowY = {319, 349, 379, 409, 439, 469, 530, 629};
            for (std::size_t r = 0; r < 8; ++r) {
                const auto col = ((r == 3 || r == 6) && vals[r] < 0) ? kRed : kWhite;
                draw_ui_text_rgba(canvas, cache, std::to_string(vals[r]), 812 + dx, kRowY[r] - 2,
                                  false, 194, col, true);
            }
            blit_tex(canvas, cache, kFenster,
                     kTexCityBuildStop + (city->deny_build_materials ? 1 : 0), 858 + dx, 674);
            draw_ui_text_rgba(canvas, cache,
                              (ui::is_german() ? "Lager " : "Storage ") +
                                  std::to_string(city->capacity_tons) +
                                  (ui::is_german() ? " t pro Ware" : " t per good"),
                              805 + dx, 568, true, 206, kGold);
        } else {
            blit_tex(canvas, cache, kFenster, kTexCityBuildStop, 858 + dx, 674);
        }
    } else if (tab == 1) {
        // City List (paginated 12/page so >12 cities remain reachable)
        blit_tex(canvas, cache, kFenster, kTexListPlate, 806 + dx, 320);
        constexpr std::size_t kPerPage = 12u;
        const std::size_t pages =
            std::max<std::size_t>(1u, (hud.own_cities.size() + kPerPage - 1u) / kPerPage);
        const std::size_t page = static_cast<std::size_t>(
            std::clamp(st.city_list_page, 0, static_cast<int>(pages) - 1));
        const std::size_t start_i = page * kPerPage;
        for (std::size_t r = 0; r < kPerPage && start_i + r < hud.own_cities.size(); ++r) {
            const std::size_t i = start_i + r;
            const int ry = 320 + static_cast<int>(r) * 28;
            blit_tex(canvas, cache, kFenster, kTexListRow, 806 + dx, ry);
            const bool active = (city != nullptr && hud.own_cities[i].ref == city->ref);
            draw_ui_text_rgba(canvas, cache, hud.own_cities[i].name, 816 + dx, ry + 3, false, 0,
                              active ? kGold : kWhite);
            draw_ui_text_rgba(canvas, cache, std::to_string(hud.own_cities[i].population),
                              816 + dx, ry + 3, false, 188, kWhite, true);
        }
        if (pages > 1u) {
            const int py = 666;
            fill_rect_rgba(canvas, 806 + dx, py, 44, 24, 70, 52, 34, 235);
            draw_ui_text_in_rect_rgba(canvas, cache, "<", 806 + dx, py, 44, 24, kGold);
            fill_rect_rgba(canvas, 854 + dx, py, 114, 24, 48, 36, 26, 225);
            draw_ui_text_in_rect_rgba(canvas, cache,
                                      std::to_string(page + 1) + " / " + std::to_string(pages),
                                      854 + dx, py, 114, 24, kWhite);
            fill_rect_rgba(canvas, 972 + dx, py, 44, 24, 70, 52, 34, 235);
            draw_ui_text_in_rect_rgba(canvas, cache, ">", 972 + dx, py, 44, 24, kGold);
        }
    } else if (tab == 2 || tab == 3) {
        // S-09/U-19: Inline Buy/Sell trade order editor inside VKEK_HINTERGRUND (855 at 781+dx, 301)
        const bool is_buy = (tab == 3);
        const std::uint32_t list_id = is_buy ? 0u : 1u;
        const bool de = ui::is_german();
        const int bx = 781 + dx;
        const int by = 301;
        blit_tex(canvas, cache, kFenster, kTexVkEkBk, bx, by);
        const std::uint32_t slot_limit =
            city != nullptr
                ? std::clamp<std::uint32_t>(is_buy ? city->buy_slot_limit : city->sell_slot_limit,
                                            1u, 8u)
                : (is_buy ? 6u : 4u);
        std::vector<const ui::CityGoodRow*> active_orders;
        if (city != nullptr) {
            for (const auto& g : city->goods) {
                if ((!is_buy && g.sell_slot != sim::kAppendIndex) ||
                    (is_buy && g.buy_slot != sim::kAppendIndex)) {
                    active_orders.push_back(&g);
                }
            }
        }
        draw_ui_text_in_rect_rgba(
            canvas, cache,
            std::string(trs(is_buy ? "Buy Goods" : "Sell Goods")) + " (" +
                std::to_string(active_orders.size()) + "/" + std::to_string(slot_limit) + ")",
            bx + 25, by + 5, 204, 24, kGold);

        const bool draft_valid = city != nullptr && st.trade_draft.active &&
                                 st.trade_draft.city == city->ref &&
                                 st.trade_draft.list == list_id &&
                                 st.trade_draft.city_rev == city->trade_revision;
        const auto find_good_row = [&](sim::GoodsId gid) -> const ui::CityGoodRow* {
            if (city == nullptr || gid == 0u) return nullptr;
            for (const auto& g : city->goods) {
                if (g.id == gid) return &g;
            }
            return nullptr;
        };

        const ui::CityGoodRow* shown_row = nullptr;
        sim::GoodsId shown_gid = 0u;
        std::uint32_t shown_qty = 0u;
        std::uint32_t shown_price = 0u;
        if (draft_valid && !st.trade_draft.picking_good && st.trade_draft.goods_id != 0u) {
            shown_gid = st.trade_draft.goods_id;
            shown_row = find_good_row(shown_gid);
            shown_qty = st.trade_draft.amount_tons;
            shown_price = st.trade_draft.price;
        } else if (!draft_valid && !active_orders.empty()) {
            shown_row = active_orders[0];
            shown_gid = shown_row->id;
            shown_qty = is_buy ? shown_row->buy_target : shown_row->sell_above;
            shown_price = is_buy ? shown_row->buy_price : shown_row->sell_price;
        }

        const std::uint32_t raw_cap_t = (city != nullptr) ? city->capacity_tons : 0u;
        const std::uint32_t bar_cap_t = raw_cap_t > 0u ? raw_cap_t : 50u;
        if (shown_gid != 0u) {
            const std::uint32_t ref_p =
                shown_row != nullptr ? std::max<std::uint32_t>(1u, shown_row->price)
                                     : std::max<std::uint32_t>(1u, shown_price);
            const std::string gname =
                (shown_row != nullptr && !shown_row->name.empty())
                    ? shown_row->name
                    : warehouse_good_name(city, shown_gid);
            // Upper recessed box on VKEK_HINTERGRUND: clear right of baked barrel+crate (local x=70..229, y=40..59)
            draw_ui_text_in_rect_rgba(
                canvas, cache,
                gname + ": " + std::to_string(shown_qty) + " t",
                bx + 70, by + 40, 118, 20, kWhite);
            fill_rect_rgba(canvas, bx + 190, by + 41, 18, 18, 70, 52, 34, 245);
            fill_rect_rgba(canvas, bx + 210, by + 41, 18, 18, 70, 52, 34, 245);
            draw_ui_text_in_rect_rgba(canvas, cache, "-", bx + 190, by + 40, 18, 19, kGold);
            draw_ui_text_in_rect_rgba(canvas, cache, "+", bx + 210, by + 40, 18, 19, kGold);
            // Interactive tonnage slider aligned 1:1 over VKEK_HINTERGRUND's baked black groove
            // (local x=57..208, y=82..87) with fully opaque track so zero double-bar peeks through.
            const int tr_x = bx + 54;
            const int tr_y = by + 80;
            const int tr_w = 158;
            const int tr_h = 10;
            fill_rect_rgba(canvas, tr_x, tr_y, tr_w, tr_h, 28, 20, 14, 255);
            const float frac =
                raw_cap_t > 0u
                    ? std::clamp(static_cast<float>(shown_qty) / static_cast<float>(raw_cap_t),
                                 0.0f, 1.0f)
                    : 0.0f;
            const int fill_w = static_cast<int>(std::lround(frac * static_cast<float>(tr_w - 2)));
            if (fill_w > 0) {
                fill_rect_rgba(canvas, tr_x + 1, tr_y + 1, fill_w, tr_h - 2,
                               is_buy ? 68 : 204, is_buy ? 164 : 148, is_buy ? 74 : 46, 255);
            }
            const int mark_x = std::clamp(tr_x + 1 + fill_w - 2, tr_x, tr_x + tr_w - 5);
            fill_rect_rgba(canvas, mark_x, tr_y - 3, 5, tr_h + 6, 246, 214, 118, 255);
            // Lower recessed price box: clear right of baked gold coins (local x=94..229, y=123..142)
            fill_rect_rgba(canvas, bx + 92, by + 122, 20, 20, 70, 52, 34, 245);
            draw_ui_text_in_rect_rgba(canvas, cache, "-", bx + 92, by + 122, 20, 20, kGold);
            const bool p_edit = draft_valid && st.trade_draft.price_input_active;
            fill_rect_rgba(canvas, bx + 114, by + 122, 90, 20,
                           p_edit ? 48 : 30, p_edit ? 38 : 22, p_edit ? 22 : 16, 245);
            if (p_edit) {
                fill_rect_rgba(canvas, bx + 114, by + 122, 90, 1, 245, 206, 92, 255);
                fill_rect_rgba(canvas, bx + 114, by + 141, 90, 1, 245, 206, 92, 255);
            }
            const std::string p_lbl =
                p_edit ? (st.trade_draft.price_text + "_ g")
                       : (std::to_string(shown_price) + " g (" + std::to_string(ref_p) + ")");
            draw_ui_text_in_rect_rgba(canvas, cache, p_lbl, bx + 114, by + 122, 90, 20, kGold);
            fill_rect_rgba(canvas, bx + 206, by + 122, 20, 20, 70, 52, 34, 245);
            draw_ui_text_in_rect_rgba(canvas, cache, "+", bx + 206, by + 122, 20, 20, kGold);
            // Price band indicator centered cleanly inside the lower embossed stone plate (y=158..176)
            std::string band_txt;
            auto band_col = kMuted;
            if (is_buy) {
                if (shown_price * 100u <= ref_p * 80u) {
                    band_txt = de ? "<=80% Ref (kein H\xC3\xA4ndler)" : "<=80% Ref (no trader)";
                    band_col = kRed;
                } else if (shown_price >= ref_p) {
                    band_txt = de ? "Gutes Gebot (>=Ref)" : "Good bid (>=Ref)";
                    band_col = kGreen;
                } else {
                    band_txt = de ? "<Ref (Rest ab Ref)" : "<Ref (final ton >=Ref)";
                    band_col = kGold;
                }
            } else {
                if (shown_price * 100u >= ref_p * 120u) {
                    band_txt = de ? ">=120% Ref (zu teuer)" : ">=120% Ref (too high)";
                    band_col = kRed;
                } else if (shown_price <= ref_p) {
                    band_txt = de ? "G\xC3\xBCnstig (<=Ref)" : "Attractive (<=Ref)";
                    band_col = kGreen;
                } else {
                    band_txt = de ? "Hoch (<120% Ref)" : "High ask (<120% Ref)";
                    band_col = kGold;
                }
            }
            draw_ui_text_in_rect_rgba(canvas, cache, band_txt, bx + 44, by + 157, 174, 20, band_col);
        } else {
            draw_ui_text_in_rect_rgba(
                canvas, cache,
                draft_valid && st.trade_draft.picking_good
                    ? (de ? "Ware unten w\xC3\xA4hlen" : "Pick a good below")
                    : (de ? "Slot w\xC3\xA4hlen f\xC3\xBCr Auftrag" : "Click a slot to add order"),
                bx + 44, by + 154, 178, 22, kMuted);
        }

        if (draft_valid && st.trade_draft.picking_good) {
            // Inline 4-category good selector right inside the sidebar!
            static constexpr const char* kCatEn[4] = {"Raw", "Build", "Cons", "Wpn"};
            static constexpr const char* kCatDe[4] = {"Roh", "Bau", "Verbr", "Waff"};
            const int cat = std::clamp(st.trade_draft.pick_cat, 0, 3);
            for (int c = 0; c < 4; ++c) {
                const int cx = 800 + dx + c * 53;
                const bool act = (c == cat);
                fill_rect_rgba(canvas, cx, 476, 50, 20, act ? 124 : 54, act ? 90 : 40,
                               act ? 46 : 28, 240);
                draw_ui_text_in_rect_rgba(canvas, cache, de ? kCatDe[c] : kCatEn[c], cx, 476, 50,
                                          20, act ? kGold : kWhite);
            }
            const auto& goods = warehouse_category_goods(4 + cat);
            const std::size_t pages = std::max<std::size_t>(1u, (goods.size() + 11u) / 12u);
            const std::size_t page =
                static_cast<std::size_t>(std::clamp(st.trade_draft.pick_page, 0, static_cast<int>(pages) - 1));
            const std::size_t start_i = page * 12u;
            for (std::size_t i = 0; i < 12u && start_i + i < goods.size(); ++i) {
                const int gx = 802 + dx + static_cast<int>(i % 4) * 53;
                const int gy = 502 + static_cast<int>(i / 4) * 44;
                const sim::GoodsId gid = goods[start_i + i];
                const std::uint32_t tons = city_tons_of(city, gid);
                draw_good_slot(canvas, cache, gx, gy, gid, tons, std::nullopt, false, false);
            }
            if (pages > 1u) {
                fill_rect_rgba(canvas, 802 + dx, 640, 36, 26, 70, 52, 34, 235);
                draw_ui_text_in_rect_rgba(canvas, cache, "<", 802 + dx, 640, 36, 26, kGold);
                fill_rect_rgba(canvas, 842 + dx, 640, 126, 26, 76, 46, 36, 235);
                draw_ui_text_in_rect_rgba(
                    canvas, cache,
                    (de ? "Abbrechen " : "Cancel ") + std::to_string(page + 1) + "/" +
                        std::to_string(pages),
                    842 + dx, 640, 126, 26, kWhite);
                fill_rect_rgba(canvas, 972 + dx, 640, 36, 26, 70, 52, 34, 235);
                draw_ui_text_in_rect_rgba(canvas, cache, ">", 972 + dx, 640, 36, 26, kGold);
            } else {
                fill_rect_rgba(canvas, 802 + dx, 640, 206, 26, 76, 46, 36, 235);
                draw_ui_text_in_rect_rgba(canvas, cache, de ? "Abbrechen" : "Cancel Pick", 802 + dx,
                                          640, 206, 26, kWhite);
            }
        } else {
            // Trade slot grid up to city's real market_trade_slots limit (max 8 = 4x2)
            for (std::uint32_t i = 0; i < slot_limit; ++i) {
                const int sx = 802 + dx + static_cast<int>(i % 4) * 54;
                const int sy = 482 + static_cast<int>(i / 4) * 54;
                if (static_cast<std::size_t>(i) < active_orders.size()) {
                    const auto* g = active_orders[static_cast<std::size_t>(i)];
                    const std::uint32_t slot_id = is_buy ? g->buy_slot : g->sell_slot;
                    const bool is_sel =
                        (draft_valid && st.trade_draft.slot_index == slot_id) ||
                        (!draft_valid && i == 0);
                    const std::optional<int> bar_pct =
                        (g->tons > 0u) ? std::optional<int>(std::clamp(
                                             static_cast<int>((g->tons * 100u) / bar_cap_t), 1, 100))
                                       : std::nullopt;
                    draw_good_slot(canvas, cache, sx, sy, g->id, g->tons, bar_pct, false, is_sel);
                } else {
                    blit_tex(canvas, cache, kFenster, kTexSlotEmpty, sx, sy);
                    draw_ui_text_in_rect_rgba(canvas, cache, "+", sx, sy + 12, 50, 24, kMuted);
                }
            }
            if (draft_valid && st.trade_draft.goods_id != 0u) {
                fill_rect_rgba(canvas, 802 + dx, 602, 100, 28, 46, 102, 54, 240);
                draw_ui_text_in_rect_rgba(canvas, cache, de ? "Speichern" : "Apply", 802 + dx, 602,
                                          100, 28, kWhite);
                fill_rect_rgba(canvas, 908 + dx, 602, 100, 28, 118, 46, 40, 240);
                draw_ui_text_in_rect_rgba(canvas, cache, de ? "L\xC3\xB6schen" : "Delete", 908 + dx,
                                          602, 100, 28, kWhite);
            }
            fill_rect_rgba(canvas, 802 + dx, 640, 206, 26, 56, 46, 32, 235);
            draw_ui_text_in_rect_rgba(canvas, cache, de ? "Alle Waren (Kontor)..." : "Full Ledger...",
                                      802 + dx, 640, 206, 26, kGold);
            blit_tex(canvas, cache, kFenster, kTexVkEkAddDel, 956 + dx, 680);
        }
    } else {
        // Tabs 4..7: Authentic 4-column WARENICONS_* warehouse stock grids with BOTH numbers and
        // vertical stock fill bars (user preference + HE bar styling).
        const auto& goods = warehouse_category_goods(tab);
        const std::uint32_t cap_t =
            (city != nullptr && city->capacity_tons > 0u) ? city->capacity_tons : 50u;
        for (std::size_t i = 0; i < goods.size(); ++i) {
            const int gx = 805 + dx + static_cast<int>(i % 4) * 52;
            const int gy = 308 + static_cast<int>(i / 4) * 52;
            const std::uint32_t t = city_tons_of(city, goods[i]);
            const std::optional<int> bar_pct =
                (t > 0u) ? std::optional<int>(std::clamp(
                               static_cast<int>((t * 100u) / cap_t), 1, 100))
                         : std::nullopt;
            draw_good_slot(canvas, cache, gx, gy, goods[i], t, bar_pct);
        }
        if (city != nullptr) {
            draw_ui_text_rgba(canvas, cache,
                              (ui::is_german() ? "Lager: " : "Capacity: ") +
                                  std::to_string(city->capacity_tons) + " t",
                              805 + dx, 712, true, 206, kGold);
        }
    }
    for (int k = 0; k < 8; ++k) {
        const int tid = kTexCitySubtabBase + 2 * k + (k == tab ? 1 : 0);
        blit_tex(canvas, cache, kFenster, tid, 762 + dx, 303 + 46 * k);
    }
}

struct HouseGridLayout {
    int need_y0;
    int need_step;
    int infra_y0;
    int infra_step;
    int mood_y;
    int advance_y;
};

HouseGridLayout house_grid_layout(std::size_t infra_count) {
    if (infra_count > 4u) {
        // Citizen+ houses have 2 public-building rows: compact both grids so Mood & Advance sit
        // cleanly at the bottom below ALL icon rows without overlapping any bar or icon (M-5).
        return {480, 50, 594, 48, 702, 720};
    }
    return {486, 56, 665, 54, 724, 742};
}

void draw_house_panel(assets::Rgba& canvas, int dx, int ui_h, UiTexCache& cache,
                      const ui::BuildingHudInfo& bi) {
    draw_help_tab_selected(canvas, cache, dx);
    blit_tex(canvas, cache, kFenster, kTexMainUntergrund, 779 + dx, 244);
    blit_tex(canvas, cache, kFenster, kTexPlankeGross, 783 + dx, 252);
    draw_ui_text_rgba(canvas, cache, bi.name, 783 + dx, 261, true, 241, kWhite);

    blit_tex(canvas, cache, kFenster, kTexHousePlate, 780 + dx, 299);
    // Authentic fenster.tex bust portrait inside stone arch (PIONIER_LAUNE..ARISTOKRATEN_LAUNE)
    const int tier_idx = static_cast<int>(std::min<std::uint32_t>(bi.tier, 4u));
    const int mood_off = std::clamp(bi.mood_index, 0, 4);
    blit_tex(canvas, cache, kFenster, kTexMoodPortraitBase[tier_idx] + mood_off, 780 + dx, 299);
    // Two top-right built-in resident boxes on WOHNHAUS_PLATTE (exact clear text areas right of icons)
    draw_ui_text_in_rect_rgba(canvas, cache, std::to_string(bi.residents), 952 + dx, 312, 56, 20,
                              kWhite);
    draw_ui_text_in_rect_rgba(canvas, cache, std::to_string(bi.tier_total_residents), 952 + dx, 347,
                              56, 20, kWhite);

    const auto& needs = bi.house_need_goods;
    const auto& infras = bi.house_infra_goods;
    const auto gl = house_grid_layout(infras.size());
    // Consumer good needs (4-column authentic icons; always show gauge track & grey out at 0%)
    for (std::size_t i = 0; i < needs.size() && i < 8; ++i) {
        const int nx = 795 + dx + static_cast<int>(i % 4) * 54;
        const int ny = gl.need_y0 + static_cast<int>(i / 4) * gl.need_step;
        const int pct = std::clamp(needs[i].second, 0, 100);
        draw_good_slot(canvas, cache, nx, ny, needs[i].first, std::nullopt, pct, pct >= 70, false,
                       pct == 0, /*show_empty_bar=*/true);
    }
    // Public-service icons below divider using authentic WARENICONS_INFRA (771..784 / grey +14)
    for (std::size_t i = 0; i < infras.size() && i < 8; ++i) {
        const int sx = 795 + dx + static_cast<int>(i % 4) * 54;
        const int sy = gl.infra_y0 + static_cast<int>(i / 4) * gl.infra_step;
        const int pct = std::clamp(infras[i].second, 0, 100);
        draw_good_slot(canvas, cache, sx, sy, infras[i].first, std::nullopt, pct, pct >= 70, false,
                       pct == 0, /*show_empty_bar=*/true);
    }
    // Mood and next-tier readiness captions cleanly below all need & infra icon rows
    draw_ui_text_rgba(canvas, cache,
                      (ui::is_german() ? "Stimmung: " : "Mood: ") + bi.mood_label, 795 + dx,
                      gl.mood_y, true, 214,
                      bi.mood_index >= 3 ? kGreen : (bi.mood_index <= 1 ? kRed : kWhite));
    if (!bi.upgrade_status_text.empty()) {
        const bool ready = (bi.upgrade_status_text == "Ready to advance" ||
                            bi.upgrade_status_text == "Bereit zum Aufstieg");
        draw_ui_text_rgba(canvas, cache, bi.upgrade_status_text, 795 + dx, gl.advance_y, true, 214,
                          ready ? kGreen : kGold);
    }
    draw_panel_bottom_separator(canvas, dx, ui_h);
}

bool separate_outputs(const ui::BuildingHudInfo& bi) {
    // SmallFarm, Hunter, and WeaponsWorkshop (1006/1012/1036) have two independently switchable lines.
    return bi.has_production && bi.can_toggle_pause && bi.has_second_line &&
           bi.output_goods_tons.size() == 2 && bi.toggle_goods && bi.toggle_goods2 &&
           bi.toggle_goods != bi.toggle_goods2 &&
           bi.output_goods_tons[0].first == bi.toggle_goods &&
           bi.output_goods_tons[1].first == bi.toggle_goods2;
}

bool all_lines_paused(const ui::BuildingHudInfo& bi) {
    return bi.production_paused && (!bi.has_second_line || bi.line2_paused);
}

struct FortressUnitSpec {
    std::uint32_t kind;
    const char* name_en;
    const char* name_de;
    const char* cost_short;
    const char* tip_en;
    const char* tip_de;
    std::uint32_t req_res;
};

constexpr std::array<FortressUnitSpec, 15> kFortressUnits{{
    {717u, "Scout", "Kundsch", "50g+1T",
     "Scout + Mule (50g + 1t Tool): prospect hills & build Market Houses",
     "Kundschafter + Esel (50g + 1t Wkz): Berge erkunden & Markth\xC3\xA4user bauen", 0u},
    {700u, "Pikeman", "Spie\xC3\x9F" "er", "90g",
     "Pikeman (110g, 90g w/ 1t Wood): anti-cavalry starter unit",
     "Spie\xC3\x9Ftr\xC3\xA4ger (110g, 90g mit 1t Holz): stark gegen Kavallerie", 0u},
    {701u, "Archer", "Bogen", "150g",
     "Archer (240g, 150g w/ 1t Bow): long-range bowman",
     "Bogensch\xC3\xBCtze (240g, 150g mit 1t Bogen): Fernk\xC3\xA4mpfer", 4u},
    {704u, "Sword", "Schwert", "150g",
     "Swordsman (230g, 150g w/ 1t Sword): durable melee infantry",
     "Schwertk\xC3\xA4mpfer (230g, 150g mit 1t Schwert): Nahk\xC3\xA4mpfer", 1u},
    {702u, "Lancer", "Lanze", "150g",
     "Lancer (230g, 150g w/ 1t Lance): heavy anti-cavalry pike infantry",
     "Lanzenknecht (230g, 150g mit 1t Lanze): schwerer Reiterabwehr-K\xC3\xA4mpfer", 3u},
    {705u, "Cavalry", "Reiter", "200g",
     "Cavalry (300g, 200g w/ 1t Axe): fast shock horsemen",
     "Kavallerie (300g, 200g mit 1t Axt): schnelle Reiter", 6u},
    {709u, "Crossb.", "Armbr.", "200g",
     "Crossbowman (290g, 200g w/ 1t Crossbow): heavy ranged bolt troop",
     "Armbrustsch\xC3\xBCtze (290g, 200g mit 1t Armbrust)", 9u},
    {708u, "Marks.", "Sch\xC3\xBCtze", "220g",
     "Marksman (340g, 220g w/ 1t Musket): high-impact gunpowder rifleman",
     "Musketensch\xC3\xBCtze (340g, 220g mit 1t Muskete)", 12u},
    {703u, "Musket.", "Musket.", "190g",
     "Musketeer (310g, 190g w/ 1t Musket): elite heavy melee specialist",
     "Musketier (310g, 190g mit 1t Muskete): schwerer Elite-Nahk\xC3\xA4mpfer", 12u},
    {713u, "Crew", "Bedien.", "100g",
     "Artillery Crew (100g): operates siege engines",
     "Bedienung (100g): bedient Belagerungsger\xC3\xA4t", 0u},
    {716u, "Medic", "Medikus", "350g",
     "Medic (350g, -80g w/ Herbs): heals wounded troops in the field",
     "Medikus (350g, -80g mit Heilkr\xC3\xA4utern): heilt verwundete Einheiten", 54u},
    {706u, "Catapult", "Katapult", "300g",
     "Catapult (500g, 300g w/ Siege stock): long-range stone siege",
     "Katapult (500g, 300g aus Arsenal)", 2u},
    {712u, "S.Tower", "B.Turm", "700g",
     "Siege Tower (920g, 700g w/ Siege stock): armored wall assault engine",
     "Belagerungsturm (920g, 700g aus Arsenal)", 5u},
    {710u, "Cannon", "Kanone", "350g",
     "Field Cannon (600g, 350g w/ Siege stock): direct-fire artillery",
     "Feldkanone (600g, 350g aus Arsenal)", 21u},
    {711u, "Mortar", "M\xC3\xB6rser", "400g",
     "Mortar (700g, 400g w/ Siege stock): high-arc wide-splash artillery",
     "M\xC3\xB6rser (700g, 400g aus Arsenal)", 24u},
}};
constexpr int kFortressPages = 3;

bool fortress_unit_unlocked(const ui::GameHudView& game_hud, std::uint32_t req_res) {
    if (req_res == 0u || game_hud.free_build) return true;
    for (const auto& ri : game_hud.research_items) {
        if (ri.id == req_res) return ri.researched;
    }
    return false;
}

void draw_building_panel(assets::Rgba& canvas, int dx, int ui_h, UiTexCache& cache,
                         const formats::anlagen::AnlagenFile* anlagen,
                         const ui::GameHudView& game_hud, const ui::BuildingHudInfo& bi,
                         const HeSelectionState& sel_state) {
    draw_help_tab_selected(canvas, cache, dx);
    blit_tex(canvas, cache, kFenster, kTexMainUntergrund, 779 + dx, 244);
    blit_tex(canvas, cache, kFenster, kTexPlankeGross, 783 + dx, 252);
    draw_ui_text_rgba(canvas, cache, bi.name, 783 + dx, 261, true, 241, kWhite);

    // Authentic PROUDUKTION_HINTERGRUND (872) — includes 135x135 sunken preview box & coin frame!
    blit_tex(canvas, cache, kFenster, kTexProdBk, 779 + dx, 300);
    if (anlagen != nullptr) {
        draw_ui_building_preview_rgba(canvas, cache, *anlagen, bi.type,
                                      world_to_view_rot4(bi.rotation, game_hud.camera_rotation),
                                      834 + dx, 382, 135, 135);
    }
    if (!bi.is_own) {
        // Foreign building privacy: hide the baked-in upkeep coin frame (y >= 662) using matching
        // stone rows from kTexMainUntergrund so no bare coin icon is left orphaned on foreign panels.
        if (const assets::Rgba* stone = cache.decode(kFenster, kTexMainUntergrund)) {
            const int dst_x0 = 779 + dx;
            const int dst_y0 = 244;
            const int sw = static_cast<int>(stone->width);
            const int sh = static_cast<int>(stone->height);
            const int cw = static_cast<int>(canvas.width);
            const int ch = static_cast<int>(canvas.height);
            for (int py = 662; py < dst_y0 + sh && py < ch; ++py) {
                const int sy = py - dst_y0;
                if (sy < 0 || sy >= sh) continue;
                for (int sx = 0; sx < sw; ++sx) {
                    const int px = dst_x0 + sx;
                    if (px < 0 || px >= cw) continue;
                    const std::size_t si =
                        (static_cast<std::size_t>(sy) * stone->width + static_cast<std::size_t>(sx)) * 4u;
                    if (stone->pixels[si + 3] == 0u) continue;
                    const std::size_t di =
                        (static_cast<std::size_t>(py) * canvas.width + static_cast<std::size_t>(px)) * 4u;
                    canvas.pixels[di + 0] = stone->pixels[si + 0];
                    canvas.pixels[di + 1] = stone->pixels[si + 1];
                    canvas.pixels[di + 2] = stone->pixels[si + 2];
                    canvas.pixels[di + 3] = 255u;
                }
            }
        }
        draw_foreign_owner_badge(canvas, cache, 798 + dx, 548, 208, bi.owner_name, bi.owner_colour,
                                 bi.owner_is_human, "Foreign Building", "Fremdes Geb\xC3\xA4ude");
        draw_panel_bottom_separator(canvas, dx, ui_h);
        return;
    }
    // Authentic ADDON_FELDERBAUEN (1578) auto-plant fields / forest button right of preview box.
    // Use alpha-masked sprite dimming (!enabled) so the button never draws an opaque dark box
    // over the stone sidebar background.
    if (bi.is_own && bi.can_auto_plant_fields) {
        const auto br_ref = auto_plant_btn_rect(bi.auto_plant_is_forester);
        const int sx = br_ref.x + dx;
        const int sy = br_ref.y;
        const int sw = br_ref.w;
        const int sh = br_ref.h;
        const bool enabled = (bi.auto_plant_count > 0u) && !bi.auto_plant_pending;
        const int press_dy = (sel_state.sheaf_pressed && enabled) ? 1 : 0;
        if (bi.auto_plant_is_forester) {
            blit_tex_scaled(canvas, cache, kFenster, kTexSlotEmpty, sx, sy + press_dy, sw, sh,
                            !enabled);
            if (anlagen != nullptr && enabled) {
                // Draw authentic living green tree (105) instead of cut timber logs (42).
                draw_ui_building_preview_rgba(canvas, cache, *anlagen, sim::TypeId{105u}, 0u,
                                              sx + 4, sy + press_dy + 4, sw - 8, sh - 8);
            } else if (const auto wood_tid = goods_icon_tex_id(42u)) {
                blit_tex_scaled(canvas, cache, kFenster, *wood_tid, sx + 5, sy + press_dy + 5,
                                sw - 10, sh - 10, !enabled);
            }
            blit_tex_scaled(canvas, cache, kFenster, kTexWarenRahmen, sx, sy + press_dy, sw, sh,
                            !enabled);
        } else {
            if (!enabled) {
                // Clearly desaturated disabled state vs vibrant active button
                if (const assets::Rgba* sp = cache.decode(kFenster, kTexAutoPlantFields)) {
                    assets::Rgba tmp = *sp;
                    for (std::size_t pi = 0; pi + 3 < tmp.pixels.size(); pi += 4) {
                        if (tmp.pixels[pi + 3] == 0u) continue;
                        const int lum = (int{tmp.pixels[pi]} * 77 + int{tmp.pixels[pi + 1]} * 150 +
                                         int{tmp.pixels[pi + 2]} * 29) >>
                                        8;
                        tmp.pixels[pi + 0] = static_cast<std::uint8_t>((int{tmp.pixels[pi + 0]} + lum * 3) / 6);
                        tmp.pixels[pi + 1] = static_cast<std::uint8_t>((int{tmp.pixels[pi + 1]} + lum * 3) / 6);
                        tmp.pixels[pi + 2] = static_cast<std::uint8_t>((int{tmp.pixels[pi + 2]} + lum * 3) / 6);
                    }
                    blit_scaled(canvas, &tmp, sx, sy + press_dy, sw, sh, false);
                }
            } else {
                blit_tex_scaled(canvas, cache, kFenster, kTexAutoPlantFields, sx, sy + press_dy, sw,
                                sh, false);
                // Crisp subtle golden highlight frame when fertile tiles are ready to plant
                fill_rect_rgba(canvas, sx, sy + press_dy, sw, 1, 244, 210, 92, 220);
                fill_rect_rgba(canvas, sx, sy + press_dy + sh - 1, sw, 1, 244, 210, 92, 220);
                fill_rect_rgba(canvas, sx, sy + press_dy, 1, sh, 244, 210, 92, 220);
                fill_rect_rgba(canvas, sx + sw - 1, sy + press_dy, 1, sh, 244, 210, 92, 220);
            }
        }
        if (bi.auto_plant_pending) {
            fill_rect_rgba(canvas, sx, sy, sw, 2, 232, 178, 64, 240);
            fill_rect_rgba(canvas, sx, sy + sh - 2, sw, 2, 232, 178, 64, 240);
            fill_rect_rgba(canvas, sx, sy, 2, sh, 232, 178, 64, 240);
            fill_rect_rgba(canvas, sx + sw - 2, sy, 2, sh, 232, 178, 64, 240);
        } else if (sel_state.sheaf_hovered) {
            const std::uint8_t br = enabled ? 245 : 140;
            const std::uint8_t bg = enabled ? 204 : 120;
            const std::uint8_t bb = enabled ? 96 : 92;
            fill_rect_rgba(canvas, sx, sy, sw, 2, br, bg, bb, 245);
            fill_rect_rgba(canvas, sx, sy + sh - 2, sw, 2, br, bg, bb, 245);
            fill_rect_rgba(canvas, sx, sy, 2, sh, br, bg, bb, 245);
            fill_rect_rgba(canvas, sx + sw - 2, sy, 2, sh, br, bg, bb, 245);
        }
    }

    if (bi.is_market_stand) {
        // Matches f_00h22m00s.jpg (Cloth & leather stand / Food stand) 1:1!
        if (bi.output_goods_tons.size() >= 2) {
            blit_tex(canvas, cache, kFenster, kTexProdDownArrow, 839 + dx, 531);
            blit_tex(canvas, cache, kFenster, kTexProdDownArrow, 947 + dx, 531);
            draw_good_slot(canvas, cache, 824 + dx, 576, bi.output_goods_tons[0].first,
                           bi.output_goods_tons[0].second,
                           std::min(100, static_cast<int>(bi.output_goods_tons[0].second * 2)),
                           bi.output_goods_tons[0].second > 0);
            draw_good_slot(canvas, cache, 932 + dx, 576, bi.output_goods_tons[1].first,
                           bi.output_goods_tons[1].second,
                           std::min(100, static_cast<int>(bi.output_goods_tons[1].second * 2)),
                           bi.output_goods_tons[1].second > 0);
            blit_tex(canvas, cache, kFenster, kTexStandBar2, 812 + dx, 629);
            if (bi.market_stand_prices.size() >= 2) {
                draw_ui_text_rgba(canvas, cache, std::to_string(bi.market_stand_prices[0]),
                                  842 + dx, 634, true, 42, kWhite);
                draw_ui_text_rgba(canvas, cache, std::to_string(bi.market_stand_prices[1]),
                                  950 + dx, 634, true, 42, kWhite);
            }
        } else if (bi.output_goods_tons.size() == 1) {
            blit_tex(canvas, cache, kFenster, kTexProdDownArrow, 892 + dx, 531);
            draw_good_slot(canvas, cache, 877 + dx, 576, bi.output_goods_tons[0].first,
                           bi.output_goods_tons[0].second,
                           std::min(100, static_cast<int>(bi.output_goods_tons[0].second * 2)),
                           bi.output_goods_tons[0].second > 0);
            blit_tex(canvas, cache, kFenster, kTexStandBar1, 866 + dx, 629);
            if (!bi.market_stand_prices.empty()) {
                draw_ui_text_rgba(canvas, cache, std::to_string(bi.market_stand_prices[0]),
                                  894 + dx, 634, true, 42, kWhite);
            }
        }
        // Interactive 3-tier per-city price/coin selector (Low / Normal / High) positioned below the
        // built-in upkeep bar (y=690..722) and above the panel separator (y=766).
        if (bi.is_own) {
            static constexpr int kTierBtnX0 = 804;
            static constexpr int kTierBtnStep = 66;
            static constexpr int kTierBtnW = 60;
            static constexpr int kTierBtnY = 724;
            static constexpr int kTierBtnH = 40;
            static constexpr const char* kTierLbl[3] = {"Low", "Norm", "High"};
            for (int t = 0; t < 3; ++t) {
                const int bx = kTierBtnX0 + dx + t * kTierBtnStep;
                const int by = kTierBtnY;
                const bool active = (bi.market_price_tier == static_cast<std::uint8_t>(t));
                fill_rect_rgba(canvas, bx, by, kTierBtnW, kTierBtnH, active ? 72 : 34,
                               active ? 56 : 26, active ? 24 : 18, 235);
                fill_rect_rgba(canvas, bx, by, kTierBtnW, 1, active ? 228 : 112,
                               active ? 186 : 92, active ? 76 : 60, 255);
                fill_rect_rgba(canvas, bx, by + kTierBtnH - 1, kTierBtnW, 1, active ? 228 : 112,
                               active ? 186 : 92, active ? 76 : 60, 255);
                const int coins = t + 1;
                const int cx0 = bx + (kTierBtnW - (coins * 14 + 7)) / 2;
                for (int c = 0; c < coins; ++c) {
                    blit_tex(canvas, cache, kFenster, kTexGoldCoin, cx0 + c * 14, by + 1);
                }
                draw_ui_text_rgba(canvas, cache, trs(kTierLbl[t]), bx, by + 22, true, kTierBtnW,
                                  active ? kGold : kMuted);
            }
        }
    } else if (bi.hunt && bi.output_goods_tons.size() >= 2) {
        draw_ui_text_rgba(canvas, cache, trs(bi.status_badge), 800 + dx, 338, true, 206, kGold);
        for (std::size_t i = 0; i < 2; ++i) {
            const int cx = (i == 0 ? 849 : 957) + dx;
            const bool paused = (i == 0 ? bi.production_paused : bi.line2_paused);
            const int pct = paused ? 0 : (i == 0 ? bi.efficiency_pct : bi.efficiency_pct2);
            blit_tex(canvas, cache, kFenster, kTexProdDownArrow, cx - 10, 531);
            if (bi.hunt->storage_full[i]) {
                draw_ui_text_rgba(canvas, cache, trs("Full"), cx + (i == 0 ? -53 : 12), 546, true,
                                  41, kRed);
            }
            draw_good_slot(canvas, cache, cx - 25, 576, bi.output_goods_tons[i].first,
                           bi.output_goods_tons[i].second);
            draw_ui_text_rgba(canvas, cache, paused ? "0.00 t/min" : bi.hunt->rates[i], cx - 50,
                              629, true, 100, paused ? kMuted : kWhite);
            draw_ui_text_rgba(canvas, cache, std::to_string(pct) + "%", cx - 50, 652, true, 100,
                              (!paused && pct > 0) ? kWhite : kMuted);
        }
    } else if (bi.has_production) {
        const bool is_missing_cause =
            (bi.status_badge == "Missing Input" || bi.status_badge == "Needs pasture" ||
             bi.status_badge == "Needs grass pasture" || bi.status_badge == "Needs potatoes" ||
             bi.status_badge == "Needs potatoes / grass" || bi.status_badge == "Needs quarry" ||
             bi.status_badge == "Needs trees" || bi.status_badge == "Needs ripe crops" ||
             bi.status_badge == "Needs fish");
        if (!bi.status_badge.empty() && bi.status_badge != "Active") {
            const bool is_err = (is_missing_cause ||
                                 bi.status_badge == "Storage Full" ||
                                 bi.status_badge == "Depleted" ||
                                 bi.status_badge == "No Deposit" ||
                                 bi.status_badge == "No Water" ||
                                 bi.status_badge == "No Research" ||
                                 bi.status_badge == "Inaccessible");
            draw_ui_text_rgba(canvas, cache, trs(bi.status_badge), 800 + dx, 338, true, 206,
                              is_err ? kRed : kGold);
        }
        if (bi.type.v == 1038u) {
            draw_ui_text_rgba(canvas, cache,
                              ui::is_german() ? "Land-Artillerie (Festung)"
                                              : "Land Siege Artillery (Fortress)",
                              795 + dx, 314, true, 214, kGold);
        } else if (bi.type.v == 1012u) {
            draw_ui_text_rgba(canvas, cache,
                              ui::is_german() ? "Musketen & Schiffskanonen"
                                              : "Muskets & Ship Cannons",
                              795 + dx, 314, true, 214, kGold);
        }
        // Matches real HE production panels (Small Farm 2-output, Forester/Farm 1-output, Workshops)
        const bool has_inputs = !bi.input_goods_tons.empty();
        if (!has_inputs) {
            if (bi.output_goods_tons.size() >= 2) {
                blit_tex(canvas, cache, kFenster, kTexProdDownArrow, 839 + dx, 531);
                blit_tex(canvas, cache, kFenster, kTexProdDownArrow, 947 + dx, 531);
                draw_good_slot(canvas, cache, 824 + dx, 576, bi.output_goods_tons[0].first,
                               bi.output_goods_tons[0].second);
                draw_good_slot(canvas, cache, 932 + dx, 576, bi.output_goods_tons[1].first,
                               bi.output_goods_tons[1].second);
                if (bi.efficiency_pct >= 0) {
                    const auto col0 = bi.production_paused
                                          ? kMuted
                                          : (bi.efficiency_pct > 0 ? kWhite : kRed);
                    fill_rect_rgba(canvas, 825 + dx, 628, 48, 16, 18, 14, 10, 165);
                    draw_ui_text_rgba(canvas, cache, std::to_string(bi.efficiency_pct) + "%",
                                      814 + dx, 629, true, 70, col0);
                }
                const int eff2 = bi.efficiency_pct2 >= 0 ? bi.efficiency_pct2 : bi.efficiency_pct;
                if (eff2 >= 0) {
                    const auto col1 = bi.line2_paused ? kMuted : (eff2 > 0 ? kWhite : kRed);
                    fill_rect_rgba(canvas, 933 + dx, 628, 48, 16, 18, 14, 10, 165);
                    draw_ui_text_rgba(canvas, cache, std::to_string(eff2) + "%", 922 + dx, 629,
                                      true, 70, col1);
                }
            } else {
                blit_tex(canvas, cache, kFenster, kTexProdDownArrow, 892 + dx, 531);
                if (!bi.output_goods_tons.empty()) {
                    draw_good_slot(canvas, cache, 877 + dx, 576, bi.output_goods_tons[0].first,
                                   bi.output_goods_tons[0].second);
                }
                if (bi.efficiency_pct >= 0) {
                    const auto col = bi.production_paused
                                         ? kMuted
                                         : (bi.efficiency_pct > 0 ? kWhite : kRed);
                    const std::string pct_lbl =
                        (is_missing_cause && bi.efficiency_pct > 0)
                            ? ((ui::is_german() ? "Zuletzt " : "Recent ") +
                               std::to_string(bi.efficiency_pct) + "%")
                            : (std::to_string(bi.efficiency_pct) + "%");
                    draw_ui_text_rgba(canvas, cache, pct_lbl, 816 + dx, 629, true, 172, col);
                }
            }
        } else {
            if (bi.output_goods_tons.size() >= 2) {
                if (bi.input_goods_tons.size() == 1) {
                    draw_good_slot(canvas, cache, 877 + dx, 524, bi.input_goods_tons[0].first,
                                   bi.input_goods_tons[0].second);
                } else {
                    draw_good_slot(canvas, cache, 824 + dx, 524, bi.input_goods_tons[0].first,
                                   bi.input_goods_tons[0].second);
                    draw_good_slot(canvas, cache, 932 + dx, 524, bi.input_goods_tons[1].first,
                                   bi.input_goods_tons[1].second);
                }
                draw_good_slot(canvas, cache, 824 + dx, 582, bi.output_goods_tons[0].first,
                               bi.output_goods_tons[0].second);
                draw_good_slot(canvas, cache, 932 + dx, 582, bi.output_goods_tons[1].first,
                               bi.output_goods_tons[1].second);
                if (bi.efficiency_pct >= 0) {
                    const auto col0 = bi.production_paused
                                          ? kMuted
                                          : (bi.efficiency_pct > 0 ? kWhite : kRed);
                    draw_ui_text_rgba(canvas, cache, std::to_string(bi.efficiency_pct) + "%",
                                      814 + dx, 636, true, 70, col0);
                }
                const int eff2 = bi.efficiency_pct2 >= 0 ? bi.efficiency_pct2 : bi.efficiency_pct;
                if (eff2 >= 0) {
                    const auto col1 = bi.line2_paused ? kMuted : (eff2 > 0 ? kWhite : kRed);
                    draw_ui_text_rgba(canvas, cache, std::to_string(eff2) + "%", 922 + dx, 636,
                                      true, 70, col1);
                }
            } else {
                if (bi.input_goods_tons.size() == 1) {
                    draw_good_slot(canvas, cache, 814 + dx, 524, bi.input_goods_tons[0].first,
                                   bi.input_goods_tons[0].second);
                    blit_tex(canvas, cache, kFenster, kTexInArrowL, 866 + dx, 540);
                    if (!bi.output_goods_tons.empty()) {
                        draw_good_slot(canvas, cache, 916 + dx, 576, bi.output_goods_tons[0].first,
                                       bi.output_goods_tons[0].second);
                    }
                } else {
                    draw_good_slot(canvas, cache, 804 + dx, 524, bi.input_goods_tons[0].first,
                                   bi.input_goods_tons[0].second);
                    draw_good_slot(canvas, cache, 948 + dx, 524, bi.input_goods_tons[1].first,
                                   bi.input_goods_tons[1].second);
                    blit_tex(canvas, cache, kFenster, kTexInArrowL, 840 + dx, 558);
                    blit_tex(canvas, cache, kFenster, kTexInArrowR, 918 + dx, 558);
                    if (!bi.output_goods_tons.empty()) {
                        draw_good_slot(canvas, cache, 877 + dx, 582, bi.output_goods_tons[0].first,
                                       bi.output_goods_tons[0].second);
                    }
                }
                if (bi.efficiency_pct >= 0) {
                    const auto col = bi.production_paused
                                         ? kMuted
                                         : (bi.efficiency_pct > 0 ? kWhite : kRed);
                    draw_ui_text_rgba(canvas, cache, std::to_string(bi.efficiency_pct) + "%",
                                      852 + dx, 636, true, 100, col);
                }
            }
        }
    } else if (bi.is_quarry) {
        draw_ui_text_rgba(canvas, cache, trs(bi.status_badge), 800 + dx, 338, true, 206,
                          bi.quarry_claimed_entrances > 0u ? kGreen : kGold);
        draw_good_slot(canvas, cache, 877 + dx, 540, bi.quarry_good, std::nullopt);
        draw_ui_text_rgba(
            canvas, cache,
            ui::is_german() ? "Steinquelle (braucht Steinmetz)" : "Stone source (needs Mason)",
            792 + dx, 598, true, 222, kWhite);
        draw_ui_text_rgba(
            canvas, cache,
            (ui::is_german() ? "Zug\xC3\xA4nge: " : "Entrances: ") +
                std::to_string(bi.quarry_claimed_entrances) + " / " +
                std::to_string(bi.quarry_total_entrances) +
                (ui::is_german() ? " belegt" : " active"),
            792 + dx, 624, true, 222,
            bi.quarry_claimed_entrances > 0u ? kGold : kMuted);
    } else if (bi.is_inn) {
        draw_good_slot(canvas, cache, 877 + dx, 571, 29u, bi.inn_alcohol_x10 / 10u);
        draw_ui_text_rgba(canvas, cache, trs("Tavern stock"), 806 + dx, 624, true, 192, kGold);
    } else if (bi.is_castle) {
        // S-11/S-12/U-03/Review #8: Direct inline Fortress training panel (includes Pikeman 700)
        const bool de = ui::is_german();
        const int page = std::clamp(sel_state.fortress_page, 0, kFortressPages - 1);
        draw_ui_text_in_rect_rgba(
            canvas, cache,
            (de ? "Ausbildung (" : "Train Units (") + std::to_string(page + 1) + "/" +
                std::to_string(kFortressPages) + ")",
            794 + dx, 532, 152, 20, kGold);
        fill_rect_rgba(canvas, 952 + dx, 532, 56, 20, 70, 52, 34, 240);
        const int next_p = (page + 1) % kFortressPages;
        draw_ui_text_in_rect_rgba(canvas, cache, std::to_string(next_p + 1) + " >", 952 + dx, 532,
                                  56, 20, kGold);
        for (int i = 0; i < 6; ++i) {
            const std::size_t idx = static_cast<std::size_t>(page * 6 + i);
            if (idx >= kFortressUnits.size()) {
                break;
            }
            const auto& u = kFortressUnits[idx];
            const bool ok = fortress_unit_unlocked(game_hud, u.req_res);
            const int col = i % 2;
            const int row = i / 2;
            const int bx = 794 + dx + col * 108;
            const int by = 556 + row * 40;
            fill_rect_rgba(canvas, bx, by, 104, 36, ok ? 74 : 42, ok ? 56 : 36, ok ? 36 : 30, 240);
            fill_rect_rgba(canvas, bx + 1, by + 1, 102, 34, ok ? 104 : 52, ok ? 76 : 44,
                           ok ? 46 : 38, 245);
            if (const auto utid = unit_icon_tex_id(u.kind)) {
                fill_rect_rgba(canvas, bx + 2, by + 6, 24, 24, 32, 24, 18, 220);
                blit_tex_scaled(canvas, cache, kFenster, *utid, bx + 3, by + 7, 22, 22, !ok);
            }
            draw_ui_text_in_rect_rgba(canvas, cache, de ? u.name_de : u.name_en, bx + 28, by + 2, 74,
                                      16, ok ? kWhite : kMuted);
            draw_ui_text_in_rect_rgba(canvas, cache, ok ? u.cost_short : (de ? "[Forsch]" : "[Tech]"),
                                      bx + 28, by + 18, 74, 16, ok ? kGold : kMuted);
        }
    } else if (bi.is_shipyard || bi.is_school_or_university) {
        if (bi.is_school_or_university) {
            draw_ui_text_rgba(canvas, cache,
                              (ui::is_german() ? "Wissen: " : "Knowledge: ") +
                                  std::to_string(bi.city_knowledge) + " / " +
                                  std::to_string(bi.city_knowledge_cap),
                              802 + dx, 532, true, 200, kWhite);
            const int kpct =
                bi.city_knowledge_cap > 0
                    ? static_cast<int>(std::clamp<std::int64_t>(
                          (bi.city_knowledge * 100) / bi.city_knowledge_cap, 0, 100))
                    : 0;
            fill_rect_rgba(canvas, 816 + dx, 556, 172, 10, 24, 18, 14, 235);
            fill_rect_rgba(canvas, 818 + dx, 558, (168 * kpct) / 100, 6, 78, 172, 236, 255);
        }
        const char* lbl = bi.is_shipyard ? "Open Shipyard" : "Open Research";
        fill_rect_rgba(canvas, 816 + dx, 578, 172, 34, 66, 48, 32, 235);
        fill_rect_rgba(canvas, 818 + dx, 580, 168, 30, 114, 82, 48, 255);
        draw_ui_text_rgba(canvas, cache, trs(lbl), 816 + dx, 583, true, 172, kGold);
        if (bi.is_school_or_university && !bi.active_research_name.empty()) {
            draw_ui_text_rgba(canvas, cache,
                              bi.active_research_name + " " +
                                  std::to_string(bi.active_research_pct) + "%",
                              802 + dx, 620, true, 200, kGreen);
        } else if (bi.is_school_or_university && bi.city_knowledge_cap == 0) {
            draw_ui_text_rgba(canvas, cache,
                              ui::is_german() ? "Braucht 50 Siedler" : "Needs 50 Settlers",
                              802 + dx, 620, true, 200, kGold);
        }
    }

    // Keep an explicit switch separate from zero efficiency or a full warehouse.
    if (separate_outputs(bi)) {
        const int cross_y = bi.input_goods_tons.empty() ? 583 : 589;
        if (bi.production_paused) {
            blit_tex(canvas, cache, kFenster, kTexRedCross, 831 + dx, cross_y);
        }
        if (bi.line2_paused) {
            blit_tex(canvas, cache, kFenster, kTexRedCross, 939 + dx, cross_y);
        }
    }

    // Upkeep cost centered inside PROUDUKTION_HINTERGRUND's built-in coin bar
    draw_ui_text_rgba(canvas, cache, std::to_string(bi.upkeep), 842 + dx, 698, true, 90, kWhite);

    // Authentic Zzz pause/resume toggle button (874 running / 875 sleeping)
    if (bi.is_own && bi.has_production && bi.can_toggle_pause) {
        blit_tex(canvas, cache, kFenster,
                 all_lines_paused(bi) ? kTexProdPauseSleep : kTexProdPauseRun, 975 + dx, 672);
    }
    draw_panel_bottom_separator(canvas, dx, ui_h);
}

void draw_shipyard_panel(assets::Rgba& canvas, int dx, int ui_h, UiTexCache& cache,
                         const ui::GameHudView& hud, const ui::BuildingHudInfo& bi,
                         const HeSelectionState& st) {
    // Authentic 1:1 Anno 1503 HE Kleine Werft / Große Werft right-sidebar panel
    // PLUS user-requested clean lower cost & specs panel (solving HE's unreadable cursor text).
    draw_help_tab_selected(canvas, cache, dx);
    blit_tex(canvas, cache, kFenster, kTexMainUntergrund, 779 + dx, 244);
    blit_tex(canvas, cache, kFenster, kTexPlankeGross, 783 + dx, 252);
    blit_tex(canvas, cache, kFenster, kTexTownEmblem, 980 + dx, 249);
    draw_ui_text_rgba(canvas, cache,
                      bi.name.empty() ? trs(bi.is_large_shipyard ? "Large Shipyard" : "Small Shipyard")
                                      : bi.name,
                      788 + dx, 261, true, 192, kWhite);
    blit_tex(canvas, cache, kFenster, kTexShipyardBk, 792 + dx, 298);

    const std::uint32_t cap = std::max<std::uint32_t>(50u, bi.city_capacity_tons);
    auto stock_pct = [&](std::uint32_t t) -> int {
        return t == 0u ? 0 : std::clamp(static_cast<int>((t * 100u) / cap), 4, 100);
    };
    // Top 4 shipyard resource stock icons (Wood, Cloth, Ropes, Ship Cannons) with live tons & bars
    static constexpr std::array<sim::GoodsId, 4> kTopGoods = {42u, 33u, 19u, 53u};
    const std::array<std::uint32_t, 4> top_tons = {bi.shipyard_wood_t, bi.shipyard_cloth_t,
                                                   bi.shipyard_ropes_t, bi.shipyard_cannons_t};
    for (int i = 0; i < 4; ++i) {
        draw_good_slot(canvas, cache, 795 + dx + i * 54, 302, kTopGoods[static_cast<std::size_t>(i)],
                       top_tons[static_cast<std::size_t>(i)],
                       stock_pct(top_tons[static_cast<std::size_t>(i)]), false, false);
    }
    // Static golden ornamental divider beneath top 4 stock icons
    blit_tex(canvas, cache, kFenster, kTexShipSep, 814 + dx, 358);

    const bool building_active = (bi.shipyard_build_kind != 0u);
    const bool same_sy = valid_staging(hud, bi, st);
    const std::uint32_t staged_kind =
        building_active ? bi.shipyard_build_kind : (same_sy ? st.shipyard_staged_kind : 0u);
    const std::uint32_t staged_cannons =
        building_active ? bi.shipyard_build_cannons : (same_sy ? st.shipyard_staged_cannons : 0u);
    const bool de = ui::is_german();

    const std::size_t count = hud.allow_golondrina ? kShipyardShips.size() : 6u;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& sm = kShipyardShips[i];
        const auto cell = shipyard_cell(i, hud.allow_golondrina);
        const int gx = cell.x + dx;
        const int gy = cell.y;
        const bool locked = sm.needs_large && !bi.is_large_shipyard;
        const bool researched = bi.shipyard_ship_researched[sm.research_slot];
        const bool cannon_ok = (staged_cannons <= sm.max_cannons);
        const bool lit = !locked && !building_active && bi.is_own && researched && cannon_ok;
        const int tid = locked ? kTexShipyardLocked : kTexShipyardShip0 + sm.tex_offset;
        if (cell.w < 66) {
            if (sm.kind == sim::kGolondrinaKind) {
                fill_rect_rgba(canvas, gx, gy, cell.w, 49, 55, 33, 25);
                fill_rect_rgba(canvas, gx + 2, gy + 2, cell.w - 4, 45, 93, 34, 23);
                blit_scaled(canvas, &golondrina_icon(), gx + 2, gy + 2, cell.w - 4, 45, !lit);
            } else {
                blit_tex_scaled(canvas, cache, kFenster, tid, gx, gy, cell.w, 49, !lit && !locked);
            }
            static constexpr const char* labels_en[] = {"Small", "Med.", "Large", "Fast"};
            static constexpr const char* labels_de[] = {"Klein", "Mittel", "Gro\xC3\x9F", "Flink"};
            const auto label = (de ? labels_de : labels_en)[i == 6u ? 3u : i];
            fill_rect_rgba(canvas, gx, gy + 49, cell.w, 17, 30, 24, 18);
            draw_ui_text_in_rect_rgba(canvas, cache, label, gx + 2, gy + 49, cell.w - 4, 15,
                                      lit ? kGold : kMuted);
        } else if (lit || locked) {
            blit_tex(canvas, cache, kFenster, tid, gx, gy);
        } else {
            blit_tex_dimmed(canvas, cache, kFenster, tid, gx, gy);
        }
        if (!locked && !building_active && staged_kind == sm.kind) {
            fill_rect_rgba(canvas, gx, gy, cell.w, 2, 242, 206, 92, 255);
            fill_rect_rgba(canvas, gx, gy + 64, cell.w, 2, 242, 206, 92, 255);
            fill_rect_rgba(canvas, gx, gy, 2, 66, 242, 206, 92, 255);
            fill_rect_rgba(canvas, gx + cell.w - 2, gy, 2, 66, 242, 206, 92, 255);
        }
    }

    // Bottom third of tex_909's 198x198 grey frame (800..998, 510..575): Clean Ship Specs & Cost Card
    {
        const int bx = 800 + dx;
        const int by = 510;
        const int bw = 198;
        const int bh = 65;
        fill_rect_rgba(canvas, bx, by, bw, bh, 30, 24, 18, 236);
        fill_rect_rgba(canvas, bx, by, bw, 1, 158, 128, 76, 255);
        const bool hovering = st.shipyard_hover_kind != 0u &&
                              (hud.allow_golondrina || st.shipyard_hover_kind != sim::kGolondrinaKind);
        const std::uint32_t inspect_kind = hovering ? st.shipyard_hover_kind : staged_kind;
        if (const auto* ism = find_shipyard_ship(inspect_kind)) {
            const bool locked_tier = ism->needs_large && !bi.is_large_shipyard;
            const bool locked_res = !locked_tier && !bi.shipyard_ship_researched[ism->research_slot];
            const bool showing_active =
                building_active && !hovering && ism->kind == bi.shipyard_build_kind;
            if (showing_active) {
                draw_ui_text_in_rect_rgba(
                    canvas, cache,
                    std::string(de ? "Bau: " : "Build: ") + trs(ism->name),
                    bx + 2, by + 2, bw - 4, 16, kGreen);
                draw_ui_text_in_rect_rgba(
                    canvas, cache,
                    std::to_string(bi.shipyard_build_pct) + "%  (" +
                        std::to_string(bi.shipyard_build_cannons) +
                        (de ? " Kanonen)" : " cannons)"),
                    bx + 2, by + 18, bw - 4, 15, kWhite);
                fill_rect_rgba(canvas, bx + 10, by + 35, bw - 20, 8, 20, 16, 12, 245);
                fill_rect_rgba(canvas, bx + 12, by + 37,
                               ((bw - 24) * std::clamp(bi.shipyard_build_pct, 0, 100)) / 100, 4,
                               86, 218, 62, 255);
                draw_ui_text_in_rect_rgba(canvas, cache, trs("Click basket to cancel"),
                                          bx + 2, by + 47, bw - 4, 15, kMuted);
            } else {
                const auto title_col = (locked_tier || locked_res) ? kRed : kGold;
                std::string title = trs(ism->name);
                if (locked_tier) {
                    title += de ? " [Gr.Werft]" : " [Lg.SY]";
                } else if (locked_res) {
                    title += de ? " [Forsch.]" : " [Tech]";
                }
                draw_ui_text_in_rect_rgba(canvas, cache, title, bx + 2, by + 1, bw - 4, 16,
                                          title_col);
                draw_ui_text_rgba(canvas, cache, "Gold:" + std::to_string(ism->gold), bx + 6,
                                  by + 17, false, 0, hud.gold >= ism->gold ? kWhite : kRed);
                draw_ui_text_rgba(canvas, cache,
                                  (de ? "Holz:" : "Wood:") + std::to_string(ism->wood_t) + "t",
                                  bx + 104, by + 17, false, 0,
                                  bi.shipyard_wood_t >= ism->wood_t ? kWhite : kRed);
                draw_ui_text_rgba(canvas, cache,
                                  (de ? "Stoff:" : "Cloth:") + std::to_string(ism->cloth_t) + "t",
                                  bx + 6, by + 32, false, 0,
                                  bi.shipyard_cloth_t >= ism->cloth_t ? kWhite : kRed);
                draw_ui_text_rgba(canvas, cache,
                                  (de ? "Seile:" : "Ropes:") + std::to_string(ism->ropes_t) + "t",
                                  bx + 104, by + 32, false, 0,
                                  bi.shipyard_ropes_t >= ism->ropes_t ? kWhite : kRed);
                const std::string spec_line =
                    (de ? "Fracht:" : "Cargo:") + std::to_string(ism->holds) +
                    (de ? " Trup:" : " Units:") + std::to_string(ism->troops) +
                    " -" + std::to_string(ism->upkeep) + "g";
                draw_ui_text_in_rect_rgba(canvas, cache, spec_line, bx + 2, by + 48, bw - 4, 16,
                                          kGold);
            }
        } else {
            draw_ui_text_in_rect_rgba(canvas, cache, trs("Select a ship class above"), bx + 2,
                                      by + 12, bw - 4, 18, kGold);
            draw_ui_text_in_rect_rgba(canvas, cache, trs("Hover any ship to view costs"), bx + 2,
                                      by + 34, bw - 4, 18, kWhite);
        }
    }

    // Authentic baked maroon Order + Connector + Cannon row of tex_909 (screen y=597..663)
    const int ox = 817 + dx;
    const int oy = 597;
    if (staged_kind == sim::kGolondrinaKind) {
        blit_ui_rgba_over(canvas, golondrina_icon(), ox + 4, oy + 4);
    } else if (const auto* active_sm = find_shipyard_ship(staged_kind)) {
        blit_tex(canvas, cache, kFenster, kTexShipyardShip0 + active_sm->tex_offset, ox, oy);
    }
    if (building_active) {
        draw_shipyard_progress_bar(canvas, ox + 59, oy + 2, 62, bi.shipyard_build_pct);
    }

    // tex_1266 (WERFT_KANONENICON 65x50) has baked 15px left connector + 50x50 maroon cannon box:
    // blitting at (882+dx, 605) overlays tex_909's baked connector & right maroon box 1:1.
    const auto* staged_sm = find_shipyard_ship(staged_kind);
    const std::uint32_t max_c_bar =
        (staged_sm != nullptr && staged_sm->max_cannons > 0u) ? staged_sm->max_cannons : 12u;
    const int cx = 882 + dx;
    const int cy = 605;
    if (!building_active && bi.is_own && staged_cannons > 0u) {
        blit_tex(canvas, cache, kFenster, kTexShipyardCannon, cx, cy);
        const int cpct = std::clamp(static_cast<int>((staged_cannons * 100u) / max_c_bar), 5, 100);
        draw_vertical_fill_bar(canvas, cx + 58, cy + 2, 46, cpct, false);
    } else {
        blit_tex_dimmed(canvas, cache, kFenster, kTexShipyardCannon, cx, cy);
    }

    // Up / Down cannon spinner arrows (WERFT_PFEILE 24x17) in open olive-stone space right of cannon box
    const bool arrows_active =
        !building_active && bi.is_own && (staged_sm == nullptr || staged_sm->max_cannons > 0u);
    if (arrows_active) {
        blit_tex(canvas, cache, kFenster, kTexCannonPlus, 953 + dx, 608);
        blit_tex(canvas, cache, kFenster, kTexCannonMinus, 953 + dx, 634);
    } else {
        blit_tex_dimmed(canvas, cache, kFenster, kTexCannonPlus, 953 + dx, 608);
        blit_tex_dimmed(canvas, cache, kFenster, kTexCannonMinus, 953 + dx, 634);
    }
    const std::string c_prefix = de ? "Kanonen: " : "Cannons: ";
    const std::string cannon_lbl =
        (staged_sm != nullptr)
            ? (c_prefix + std::to_string(staged_cannons) + "/" +
               std::to_string(staged_sm->max_cannons))
            : (c_prefix + std::to_string(staged_cannons) + "/12");
    draw_ui_text_in_rect_rgba(canvas, cache, cannon_lbl, 878 + dx, 661, 126, 18,
                              staged_cannons > 0u ? kGold : kMuted);

    // Build Hammer (1271) & Cancel Basket (1273) placed over tex_909's plain bottom olive-stone area
    // (screen y=684..740) so opaque stone tiles blend cleanly without chopping the maroon boxes!
    bool can_start_build = false;
    std::string missing_hint;
    if (!building_active && bi.is_own && staged_sm != nullptr) {
        const bool tier_ok = !staged_sm->needs_large || bi.is_large_shipyard;
        const bool res_ok = bi.shipyard_ship_researched[staged_sm->research_slot];
        const bool afford = hud.gold >= staged_sm->gold && bi.shipyard_wood_t >= staged_sm->wood_t &&
                            bi.shipyard_cloth_t >= staged_sm->cloth_t &&
                            bi.shipyard_ropes_t >= staged_sm->ropes_t &&
                            bi.shipyard_cannons_t >= staged_cannons &&
                            staged_cannons <= staged_sm->max_cannons;
        can_start_build = tier_ok && res_ok && afford;
        if (!can_start_build) {
            if (!tier_ok) {
                missing_hint = de ? "Braucht Gro\xC3\x9F""e Werft" : "Needs Large Shipyard";
            } else if (!res_ok) {
                missing_hint = de ? "Erst erforschen (U)" : "Research required (U)";
            } else if (hud.gold < staged_sm->gold) {
                missing_hint = (de ? "Fehlt: " : "Need: ") +
                               std::to_string(staged_sm->gold - hud.gold) + "g";
            } else if (bi.shipyard_wood_t < staged_sm->wood_t) {
                missing_hint = (de ? "Fehlt: " : "Need: ") +
                               std::to_string(staged_sm->wood_t - bi.shipyard_wood_t) +
                               (de ? "t Holz" : "t Wood");
            } else if (bi.shipyard_cloth_t < staged_sm->cloth_t) {
                missing_hint = (de ? "Fehlt: " : "Need: ") +
                               std::to_string(staged_sm->cloth_t - bi.shipyard_cloth_t) +
                               (de ? "t Stoffe" : "t Cloth");
            } else if (bi.shipyard_ropes_t < staged_sm->ropes_t) {
                missing_hint = (de ? "Fehlt: " : "Need: ") +
                               std::to_string(staged_sm->ropes_t - bi.shipyard_ropes_t) +
                               (de ? "t Seile" : "t Ropes");
            } else if (bi.shipyard_cannons_t < staged_cannons) {
                missing_hint = (de ? "Fehlt: " : "Need: ") +
                               std::to_string(staged_cannons - bi.shipyard_cannons_t) +
                               (de ? " Kanonen" : " Cannons");
            }
        }
    }
    const bool can_cancel = bi.is_own && (building_active || staged_kind != 0u);
    if (can_start_build) {
        blit_tex(canvas, cache, kFenster, kTexShipyardBuild, 823 + dx, 684);
        // Subtle gold highlight frame around the monochrome steel hammer when build is ready
        fill_rect_rgba(canvas, 823 + dx, 684, 54, 2, 242, 206, 92, 235);
        fill_rect_rgba(canvas, 823 + dx, 738, 54, 2, 242, 206, 92, 235);
        fill_rect_rgba(canvas, 823 + dx, 684, 2, 56, 242, 206, 92, 235);
        fill_rect_rgba(canvas, 875 + dx, 684, 2, 56, 242, 206, 92, 235);
    } else {
        blit_tex_art_dimmed(canvas, cache, kFenster, kTexShipyardBuild, 823 + dx, 684);
    }
    if (can_cancel) {
        blit_tex(canvas, cache, kFenster, kTexShipyardBuild + 2, 923 + dx, 684);
    } else {
        blit_tex_art_dimmed(canvas, cache, kFenster, kTexShipyardBuild + 2, 923 + dx, 684);
    }
    if (!missing_hint.empty()) {
        draw_ui_text_in_rect_rgba(canvas, cache, missing_hint, 796 + dx, 744, 208, 18, kRed);
    }
    draw_panel_bottom_separator(canvas, dx, ui_h);
}

// --- Authentic 5-tab HE School / University right-sidebar research menu ---
struct SidebarTechPos {
    std::uint32_t id = 0;
    int col = 0; // 0..2
    int row = 0; // 0..5
};

constexpr std::array<SidebarTechPos, 38> kSidebarTechLayout = {{
    // Tab 1: Weapons Production (cat 0, IDs 1..13) — top-to-bottom 3-col tree
    {1, 1, 0},
    {2, 0, 1}, {3, 1, 1}, {4, 2, 1},
    {5, 0, 2}, {6, 1, 2}, {7, 2, 2},
    {8, 1, 3}, {11, 2, 3},
    {9, 0, 4}, {10, 1, 4},
    {12, 1, 5}, {13, 2, 5},
    // Tab 2: Military Enhancements (cat 1, IDs 17..25) — exact HE Video 4 layout
    {17, 0, 0}, {18, 2, 0},
    {19, 0, 1}, {20, 2, 1},
    {21, 1, 2},
    {22, 0, 3}, {23, 2, 3},
    {24, 2, 4},
    {25, 2, 5},
    // Tab 3: Maritime Research (cat 2, IDs 33..38) — exact HE Video 4 two-chain layout
    {38, 0, 0},
    {34, 0, 1}, {33, 2, 1},
    {36, 0, 2}, {35, 2, 2},
    {37, 2, 3},
    // Tab 4: Civilian Research (cat 3, IDs 49..58) — matching HE Video 4 layout
    {50, 0, 0}, {49, 1, 0}, {53, 2, 0},
    {51, 1, 1}, {52, 2, 1},
    {54, 0, 3}, {55, 1, 3}, {58, 2, 3},
    {56, 0, 4}, {57, 2, 4},
}};

std::pair<int, int> research_node_xy(int col, int row) {
    // 3 centered columns of native 50x50 icons inside x 804..1024 (12px tab clearance, 18px gaps),
    // 6 rows inside y 308..698 (24px above footer at y=722).
    return {816 + col * 68, 308 + row * 68};
}

std::optional<std::pair<int, int>> research_node_pos(std::uint32_t tech_id) {
    for (const auto& p : kSidebarTechLayout) {
        if (p.id == tech_id) {
            return research_node_xy(p.col, p.row);
        }
    }
    return std::nullopt;
}

int research_icon_tex_id(std::uint32_t tech_id, bool grey) {
    if (tech_id >= 1u && tech_id <= 13u) {
        // Verified against HE FORSCHUNGMILITAR1 sprite sheet: offset 8 is Fire Arrows (ID 11),
        // offset 9 is Crossbow Range (ID 10), offset 10 is Crossbow (ID 9).
        int off = static_cast<int>(tech_id - 1u);
        if (tech_id == 9u) off = 10;
        else if (tech_id == 11u) off = 8;
        return (grey ? kTexForschungMil1Grey : kTexForschungMil1) + off;
    }
    if (tech_id >= 17u && tech_id <= 25u) {
        return (grey ? kTexForschungMil2Grey : kTexForschungMil2) + static_cast<int>(tech_id - 17u);
    }
    if (tech_id >= 33u && tech_id <= 38u) {
        // Verified against HE FORSCHUNGSCHIFFE sprite sheet: offset 0 is Ship Cannons (ID 38),
        // offsets 1..5 are Med Trader (33), Med Warship (34), Lg Trader (35), Lg Warship (36),
        // Reinforced Hull (37).
        const int off = (tech_id == 38u) ? 0 : static_cast<int>(tech_id - 32u);
        return (grey ? kTexForschungShipsGrey : kTexForschungShips) + off;
    }
    if (tech_id >= 49u && tech_id <= 58u) {
        return (grey ? kTexForschungCivilGrey : kTexForschungCivil) +
               static_cast<int>(tech_id - 49u);
    }
    return kTexForschungQuestion;
}

const ui::ResearchItemInfo* find_research_item(const ui::GameHudView& hud, std::uint32_t id) {
    for (const auto& ri : hud.research_items) {
        if (ri.id == id) {
            return &ri;
        }
    }
    return nullptr;
}

struct TreeSeg {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool lit = false;
};

void draw_school_research_panel(assets::Rgba& canvas, int dx, int ui_h, UiTexCache& cache,
                                const formats::anlagen::AnlagenFile* anlagen,
                                const ui::GameHudView& hud, const ui::BuildingHudInfo& bi,
                                const HeSelectionState& st) {
    draw_help_tab_selected(canvas, cache, dx);
    blit_tex(canvas, cache, kFenster, kTexMainUntergrund, 779 + dx, 244);
    blit_tex(canvas, cache, kFenster, kTexPlankeGross, 783 + dx, 252);
    const bool de = ui::is_german();
    const bool is_univ = (bi.is_university || bi.type.v == 1379u || bi.type.v == 1347u);
    const std::string title =
        !bi.name.empty() ? bi.name : (is_univ ? (de ? "Hochschule" : "University")
                                              : (de ? "Schule" : "School"));
    draw_ui_text_rgba(canvas, cache, title, 783 + dx, 261, true, 241, kWhite);

    const int tab = std::clamp(st.research_subtab, 0, 4);
    if (tab == 0) {
        // Tab 0: Forschungsstatus (scholar portrait, building thumbnail inside frame, active slot,
        // knowledge bar, and centered gold coin + upkeep readout).
        blit_tex(canvas, cache, kFenster, kTexForschungMainBk, 779 + dx, 301);
        blit_tex(canvas, cache, kFenster, kTexWissenIcon, 877 + dx, 314);
        if (anlagen != nullptr) {
            draw_ui_building_preview_rgba(canvas, cache, *anlagen, bi.type,
                                          world_to_view_rot4(bi.rotation, hud.camera_rotation),
                                          836 + dx, 388, 132, 132);
        }
        // Active research slot cleanly below FORSCHUNG_MAINBK's preview bezel (y=533)
        const int slot_x = 877 + dx;
        const int slot_y = 540;
        const std::uint32_t act_id = hud.active_research_id;
        if (act_id != 0u) {
            blit_tex(canvas, cache, kFenster, research_icon_tex_id(act_id, false), slot_x, slot_y);
            blit_tex(canvas, cache, kFenster, kTexForschungFrame, slot_x + 1, slot_y + 1);
            const std::string active_lbl =
                !bi.active_research_name.empty()
                    ? (bi.active_research_name + " " + std::to_string(bi.active_research_pct) + "%")
                    : (std::to_string(hud.active_research_pct) + "%");
            draw_ui_text_in_rect_rgba(canvas, cache, active_lbl, 796 + dx, 594, 210, 18, kGreen);
            const int pct = std::clamp(
                !bi.active_research_name.empty() ? bi.active_research_pct : hud.active_research_pct,
                0, 100);
            fill_rect_rgba(canvas, 816 + dx, 612, 170, 8, 22, 16, 12, 235);
            fill_rect_rgba(canvas, 818 + dx, 614, (166 * pct) / 100, 4, 82, 224, 72, 255);
        } else {
            blit_tex(canvas, cache, kFenster, kTexForschungQuestion, slot_x, slot_y);
            if (bi.city_knowledge_cap == 0) {
                draw_ui_text_in_rect_rgba(canvas, cache,
                                          de ? "Braucht 50 Siedler" : "Needs 50 Settlers",
                                          796 + dx, 594, 210, 18, kGold);
            } else {
                draw_ui_text_in_rect_rgba(canvas, cache,
                                          de ? "Links Kategorie w\xC3\xA4hlen"
                                             : "Pick category tab on left",
                                          796 + dx, 594, 210, 18, kMuted);
            }
        }
        // Compact Knowledge readout + fill bar
        draw_ui_text_rgba(canvas, cache,
                          (de ? "Wissen: " : "Knowledge: ") + std::to_string(bi.city_knowledge) +
                              " / " + std::to_string(bi.city_knowledge_cap),
                          802 + dx, 630, true, 200, kWhite);
        const int kpct =
            bi.city_knowledge_cap > 0
                ? static_cast<int>(std::clamp<std::int64_t>(
                      (bi.city_knowledge * 100) / bi.city_knowledge_cap, 0, 100))
                : 0;
        fill_rect_rgba(canvas, 816 + dx, 654, 170, 8, 22, 16, 12, 235);
        fill_rect_rgba(canvas, 818 + dx, 656, (166 * kpct) / 100, 4, 78, 172, 236, 255);
        // Centered coin icon + upkeep cost (FORSCHUNG_MAINBK has no baked coin bar)
        blit_tex(canvas, cache, kFenster, kTexGoldCoin, 864 + dx, 686);
        draw_ui_text_rgba(canvas, cache, std::to_string(bi.upkeep), 892 + dx, 688, false, 70,
                          kWhite);
    } else {
        // Tabs 1..4: Top-to-bottom authentic HE tech tree directly in the right sidebar
        blit_tex(canvas, cache, kFenster, kTexForschungTreeBk, 779 + dx, 301);
        const std::uint8_t cat = static_cast<std::uint8_t>(tab - 1);
        // 1. Collect orthogonal connector segments and render in two passes (outlines then fills)
        //    so T-junctions and corners merge seamlessly with zero dark notch artifacts.
        std::vector<TreeSeg> segs;
        for (const auto& ri : hud.research_items) {
            if (ri.category != cat || ri.pre1 == 0u) {
                continue;
            }
            const auto p_xy = research_node_pos(ri.pre1);
            const auto c_xy = research_node_pos(ri.id);
            if (!p_xy || !c_xy) {
                continue;
            }
            const auto* parent = find_research_item(hud, ri.pre1);
            const bool lit = (parent != nullptr && parent->researched);
            if (p_xy->second == c_xy->second) {
                // Same-row dependency (e.g. 9->10, 12->13): direct horizontal bridge between tiles.
                const int lx = std::min(p_xy->first, c_xy->first) + dx + 50;
                const int rx = std::max(p_xy->first, c_xy->first) + dx;
                const int cy = p_xy->second + 25;
                segs.push_back({lx, cy, rx, cy, lit});
            } else {
                const int px = p_xy->first + dx + 25;
                const int py = p_xy->second + 50;
                const int cx = c_xy->first + dx + 25;
                const int cy = c_xy->second;
                if (px == cx) {
                    segs.push_back({px, py, cx, cy, lit});
                } else {
                    const int mid_y = (py + cy) / 2;
                    segs.push_back({px, py, px, mid_y, lit});
                    segs.push_back({px, mid_y, cx, mid_y, lit});
                    segs.push_back({cx, mid_y, cx, cy, lit});
                }
            }
        }
        // Pass 1: 5px dark outline for all segments
        for (const auto& s : segs) {
            const int lx = std::min(s.x0, s.x1);
            const int rx = std::max(s.x0, s.x1);
            const int ty = std::min(s.y0, s.y1);
            const int by = std::max(s.y0, s.y1);
            fill_rect_rgba(canvas, lx - 2, ty - 2, (rx - lx) + 5, (by - ty) + 5, 24, 20, 16, 225);
        }
        // Pass 2: 3px colored core (unlit grey first, then bright green on top at shared hubs)
        for (int lit_pass = 0; lit_pass < 2; ++lit_pass) {
            const bool want_lit = (lit_pass == 1);
            const std::uint8_t lr = want_lit ? 84u : 138u;
            const std::uint8_t lg = want_lit ? 228u : 130u;
            const std::uint8_t lb = want_lit ? 72u : 118u;
            for (const auto& s : segs) {
                if (s.lit != want_lit) continue;
                const int lx = std::min(s.x0, s.x1);
                const int rx = std::max(s.x0, s.x1);
                const int ty = std::min(s.y0, s.y1);
                const int by = std::max(s.y0, s.y1);
                fill_rect_rgba(canvas, lx - 1, ty - 1, (rx - lx) + 3, (by - ty) + 3, lr, lg, lb,
                               255);
            }
        }
        // 2. Research nodes at native 50x50 resolution (authentic color / grey / '?' / 'X' states)
        for (const auto& ri : hud.research_items) {
            if (ri.category != cat) {
                continue;
            }
            const auto xy = research_node_pos(ri.id);
            if (!xy) {
                continue;
            }
            const int nx = xy->first + dx;
            const int ny = xy->second;
            const bool blocked_univ = (ri.requires_university && !is_univ && !ri.researched);
            if (ri.researched) {
                blit_tex(canvas, cache, kFenster, research_icon_tex_id(ri.id, false), nx, ny);
                fill_rect_rgba(canvas, nx, ny, 50, 2, 84, 228, 72, 255);
                fill_rect_rgba(canvas, nx, ny + 48, 50, 2, 84, 228, 72, 255);
                fill_rect_rgba(canvas, nx, ny, 2, 50, 84, 228, 72, 255);
                fill_rect_rgba(canvas, nx + 48, ny, 2, 50, 84, 228, 72, 255);
            } else if (ri.in_progress) {
                blit_tex(canvas, cache, kFenster, research_icon_tex_id(ri.id, false), nx, ny);
                fill_rect_rgba(canvas, nx, ny, 50, 2, 246, 210, 96, 255);
                fill_rect_rgba(canvas, nx, ny + 48, 50, 2, 246, 210, 96, 255);
                fill_rect_rgba(canvas, nx, ny, 2, 50, 246, 210, 96, 255);
                fill_rect_rgba(canvas, nx + 48, ny, 2, 50, 246, 210, 96, 255);
                const int pct = std::clamp(ri.progress_pct, 0, 100);
                fill_rect_rgba(canvas, nx + 4, ny + 41, 42, 5, 20, 14, 10, 240);
                fill_rect_rgba(canvas, nx + 5, ny + 42, (40 * pct) / 100, 3, 84, 228, 72, 255);
            } else if (ri.queue_pos > 0u) {
                blit_tex(canvas, cache, kFenster, research_icon_tex_id(ri.id, false), nx, ny);
                fill_rect_rgba(canvas, nx, ny, 50, 2, 76, 198, 246, 255);
                fill_rect_rgba(canvas, nx, ny + 48, 50, 2, 76, 198, 246, 255);
                fill_rect_rgba(canvas, nx, ny, 2, 50, 76, 198, 246, 255);
                fill_rect_rgba(canvas, nx + 48, ny, 2, 50, 76, 198, 246, 255);
                fill_rect_rgba(canvas, nx + 2, ny + 32, 24, 16, 18, 34, 52, 232);
                draw_ui_text_rgba(canvas, cache, "#" + std::to_string(ri.queue_pos), nx + 4,
                                  ny + 31, false, 22, {152, 232, 255}, false, true);
            } else if (blocked_univ) {
                // Authentic HE 'X' icon when University-only tech is viewed inside a School
                blit_tex(canvas, cache, kFenster, kTexForschungQuestion + 1, nx, ny);
            } else if (!ri.prereqs_met) {
                // Authentic HE '?' icon when prerequisite tech is not yet researched
                blit_tex(canvas, cache, kFenster, kTexForschungQuestion, nx, ny);
            } else {
                // Researchable / prerequisite met: native 50x50 greyscale tech sprite
                blit_tex(canvas, cache, kFenster, research_icon_tex_id(ri.id, true), nx, ny);
                if (ri.can_research) {
                    fill_rect_rgba(canvas, nx, ny, 50, 1, 242, 206, 92, 210);
                    fill_rect_rgba(canvas, nx, ny + 49, 50, 1, 242, 206, 92, 210);
                    fill_rect_rgba(canvas, nx, ny, 1, 50, 242, 206, 92, 210);
                    fill_rect_rgba(canvas, nx + 49, ny, 1, 50, 242, 206, 92, 210);
                }
            }
        }
        // Compact footer inside y=722..760 showing Knowledge & active research without clutter
        fill_rect_rgba(canvas, 792 + dx, 722, 218, 38, 30, 24, 18, 228);
        fill_rect_rgba(canvas, 792 + dx, 722, 218, 1, 162, 134, 82, 255);
        const std::string kn_line = (de ? "Wissen: " : "Knowledge: ") +
                                    std::to_string(bi.city_knowledge) + "/" +
                                    std::to_string(bi.city_knowledge_cap);
        draw_ui_text_in_rect_rgba(canvas, cache, kn_line, 796 + dx, 724, 210, 16, kGold);
        const std::string foot =
            !bi.active_research_name.empty()
                ? (bi.active_research_name + " " + std::to_string(bi.active_research_pct) + "%")
                : (is_univ ? (de ? "Hochschule: alle Techs" : "University: all techs")
                           : (de ? "[X] braucht Hochschule" : "[X] needs University"));
        draw_ui_text_in_rect_rgba(canvas, cache, foot, 796 + dx, 741, 210, 17,
                                  !bi.active_research_name.empty() ? kGreen : kMuted);
    }

    // 5 authentic left-edge vertical research tabs (FORSCHUNGSTAB 1024..1033)
    for (int i = 0; i < 5; ++i) {
        blit_tex(canvas, cache, kFenster, kTexForschungTab + i * 2 + (i == tab ? 1 : 0), 762 + dx,
                 303 + i * 46);
    }
    draw_panel_bottom_separator(canvas, dx, ui_h);
}

void draw_foreign_kontor_panel(assets::Rgba& canvas, int dx, int ui_h, UiTexCache& cache,
                               const ui::BuildingHudInfo& bi) {
    const bool de = ui::is_german();
    draw_help_tab_selected(canvas, cache, dx);
    blit_tex(canvas, cache, kFenster, kTexMainUntergrund, 779 + dx, 244);
    blit_tex(canvas, cache, kFenster, kTexPlankeGross, 783 + dx, 252);
    blit_tex(canvas, cache, kFenster, kTexTownEmblem, 980 + dx, 249);
    const std::string title =
        !bi.foreign_city_name.empty() ? bi.foreign_city_name
                                      : (!bi.owner_name.empty() ? bi.owner_name : bi.name);
    draw_ui_text_rgba(canvas, cache, title, 788 + dx, 261, true, 190, kGold);

    draw_foreign_owner_badge(canvas, cache, 796 + dx, 304, 212, bi.owner_name, bi.owner_colour,
                             bi.owner_is_human, "Trade Partner", "Handelspartner");

    std::vector<const ui::CityGoodRow*> offers;
    std::vector<const ui::CityGoodRow*> wants;
    for (const auto& r : bi.foreign_trade_goods) {
        if (r.sell_slot != sim::kAppendIndex) {
            offers.push_back(&r);
        }
        if (r.buy_slot != sim::kAppendIndex) {
            wants.push_back(&r);
        }
    }

    draw_ui_text_rgba(canvas, cache, de ? "Verkauft (Kaufen):" : "Offers (Buy):", 798 + dx, 356,
                      false, 210, kGreen, false, true);
    for (int i = 0; i < 4; ++i) {
        const int sx = 800 + dx + i * 52;
        const int sy = 378;
        if (i < static_cast<int>(offers.size())) {
            const auto& r = *offers[static_cast<std::size_t>(i)];
            const std::uint32_t avail = r.tons > r.sell_above ? (r.tons - r.sell_above) : 0u;
            const std::uint32_t price = r.sell_price > 0u ? r.sell_price : r.price;
            draw_good_slot(canvas, cache, sx, sy, r.id, avail, std::nullopt, false, avail > 0u,
                           avail == 0u);
            draw_ui_text_rgba(canvas, cache, std::to_string(price) + "g/t", sx - 2, sy + 49, true,
                              50, avail > 0u ? kGold : kMuted, false, true);
        } else {
            blit_tex(canvas, cache, kFenster, kTexSlotEmpty, sx, sy);
        }
    }

    draw_ui_text_rgba(canvas, cache, de ? "Kauft an (Verkaufen):" : "Buys (Sell):", 798 + dx, 456,
                      false, 210, {146, 224, 255}, false, true);
    for (int i = 0; i < 4; ++i) {
        const int sx = 800 + dx + i * 52;
        const int sy = 478;
        if (i < static_cast<int>(wants.size())) {
            const auto& r = *wants[static_cast<std::size_t>(i)];
            const std::uint32_t need = r.buy_target > r.tons ? (r.buy_target - r.tons) : r.buy_target;
            const std::uint32_t price = r.buy_price > 0u ? r.buy_price : r.price;
            draw_good_slot(canvas, cache, sx, sy, r.id, need, std::nullopt, false, true, false);
            draw_ui_text_rgba(canvas, cache, std::to_string(price) + "g/t", sx - 2, sy + 49, true,
                              50, kGold, false, true);
        } else {
            blit_tex(canvas, cache, kFenster, kTexSlotEmpty, sx, sy);
        }
    }

    if (offers.empty() && wants.empty()) {
        draw_ui_text_rgba(canvas, cache,
                          de ? "Derzeit keine Handelswaren" : "No goods offered currently",
                          796 + dx, 558, true, 212, kMuted, false, true);
    }

    if (bi.nearby_own_ship.has_value()) {
        const std::string ship_lbl =
            (de ? "Schiff vor Ort: " : "Ship in range: ") + bi.nearby_own_ship_name;
        draw_ui_text_rgba(canvas, cache, ship_lbl, 796 + dx, 588, true, 212, kGreen, false, true);
        fill_rect_rgba(canvas, 804 + dx, 616, 196, 36, 48, 34, 22, 240);
        fill_rect_rgba(canvas, 804 + dx, 616, 196, 1, 214, 182, 102, 255);
        fill_rect_rgba(canvas, 804 + dx, 651, 196, 1, 214, 182, 102, 255);
        fill_rect_rgba(canvas, 804 + dx, 616, 1, 36, 214, 182, 102, 255);
        fill_rect_rgba(canvas, 999 + dx, 616, 1, 36, 214, 182, 102, 255);
        fill_rect_rgba(canvas, 806 + dx, 618, 192, 32, 68, 114, 58, 255);
        draw_ui_text_rgba(canvas, cache, de ? "Handelsmen\xC3\xBC \xC3\xB6""ffnen" : "Open Trade Menu",
                          806 + dx, 623, true, 192, kWhite, false, true);
    } else {
        fill_rect_rgba(canvas, 796 + dx, 594, 212, 54, 34, 26, 18, 228);
        fill_rect_rgba(canvas, 796 + dx, 594, 212, 1, 152, 122, 76, 235);
        fill_rect_rgba(canvas, 796 + dx, 647, 212, 1, 152, 122, 76, 235);
        draw_ui_text_rgba(canvas, cache,
                          de ? "Kein eigenes Schiff nahe" : "No own ship in range", 800 + dx, 601,
                          true, 204, kGold, false, true);
        draw_ui_text_rgba(canvas, cache,
                          de ? "Rechtsklick mit Schiff = Handel" : "Right-click with ship to trade",
                          800 + dx, 622, true, 204, kWhite, false, true);
    }
    draw_panel_bottom_separator(canvas, dx, ui_h);
}

} // namespace

std::optional<int> goods_icon_tex_id(sim::GoodsId g) {
    if (g >= 1u && g <= 6u) {
        return 685 + static_cast<int>(g - 1u);
    }
    if (g >= 9u && g <= 23u) {
        return 691 + static_cast<int>(g - 9u);
    }
    if (g >= 26u && g <= 39u) {
        return 727 + static_cast<int>(g - 26u);
    }
    if (g >= 41u && g <= 44u) {
        return 755 + static_cast<int>(g - 41u);
    }
    if (g >= 46u && g <= 53u) {
        return 763 + static_cast<int>(g - 46u);
    }
    return std::nullopt;
}

bool he_selection_panel_active(const ui::GameHudView& hud_view, bool construction_open,
                               bool info_view_open) {
    return resolve_panel_mode(hud_view, construction_open, info_view_open) != ActivePanelMode::None;
}

bool he_selection_subtab_hit(const ui::GameHudView& hud_view, bool construction_open,
                             bool info_view_open, double rx, double ry) {
    const auto mode = resolve_panel_mode(hud_view, construction_open, info_view_open);
    if (mode == ActivePanelMode::Unit) {
        return in_rect(rx, ry, 762, 303, 42, 2 * 46);
    }
    if (mode == ActivePanelMode::SchoolResearch) {
        return in_rect(rx, ry, 762, 303, 42, 5 * 46);
    }
    if (mode != ActivePanelMode::Ship && mode != ActivePanelMode::CityKontor) {
        return false;
    }
    return in_rect(rx, ry, 762, 303, 42, 8 * 46);
}

void draw_he_selection_panel(assets::Rgba& canvas, int ui_w, int ui_h, const HudLayout& hud,
                             UiTexCache& cache, const formats::anlagen::AnlagenFile* anlagen,
                             const ui::GameHudView& game_hud, const HeSelectionState& sel_state,
                             bool construction_open, bool info_view_open) {
    const auto mode = resolve_panel_mode(game_hud, construction_open, info_view_open);
    if (mode == ActivePanelMode::None) {
        return;
    }
    const int dx = ui_w - hud.resolution_w;
    switch (mode) {
    case ActivePanelMode::Ship:
        draw_ship_panel(canvas, dx, cache, game_hud, *game_hud.selected_ship, sel_state);
        draw_panel_bottom_separator(canvas, dx, ui_h);
        break;
    case ActivePanelMode::Unit:
        draw_unit_panel(canvas, dx, cache, *game_hud.selected_unit, sel_state);
        draw_panel_bottom_separator(canvas, dx, ui_h);
        break;
    case ActivePanelMode::CityKontor:
        draw_city_panel(canvas, dx, cache, game_hud, active_city_for(game_hud), sel_state);
        draw_panel_bottom_separator(canvas, dx, ui_h);
        break;
    case ActivePanelMode::ForeignKontor:
        draw_foreign_kontor_panel(canvas, dx, ui_h, cache, *game_hud.selected_building);
        break;
    case ActivePanelMode::House:
        draw_house_panel(canvas, dx, ui_h, cache, *game_hud.selected_building);
        break;
    case ActivePanelMode::Shipyard:
        draw_shipyard_panel(canvas, dx, ui_h, cache, game_hud, *game_hud.selected_building,
                            sel_state);
        break;
    case ActivePanelMode::SchoolResearch:
        draw_school_research_panel(canvas, dx, ui_h, cache, anlagen, game_hud,
                                   *game_hud.selected_building, sel_state);
        break;
    case ActivePanelMode::Building:
        draw_building_panel(canvas, dx, ui_h, cache, anlagen, game_hud, *game_hud.selected_building,
                            sel_state);
        break;
    case ActivePanelMode::None:
        break;
    }
    if (mode != ActivePanelMode::Ship && mode != ActivePanelMode::Unit &&
        game_hud.selected_building && game_hud.selected_building->burning_hp_pct >= 0) {
        // On every building's panel, right under its name: what the fire has left of it.
        const int pct = game_hud.selected_building->burning_hp_pct;
        fill_rect_rgba(canvas, 796 + dx, 291, 214, 20, 30, 12, 8, 255);
        fill_rect_rgba(canvas, 797 + dx, 292, 212 * pct / 100, 18, 168, 44, 20, 255);
        draw_ui_text_in_rect_rgba(canvas, cache, trs("On fire!") + "  " + std::to_string(pct) + "%",
                                  796 + dx, 291, 214, 20, kWhite);
    }
}

HePanelAction click_he_selection_panel(const ui::GameHudView& game_hud, HeSelectionState& sel_state,
                                       bool construction_open, bool info_view_open, double rx,
                                       double ry) {
    HePanelAction out;
    const auto mode = resolve_panel_mode(game_hud, construction_open, info_view_open);
    if (mode == ActivePanelMode::None) {
        return out;
    }

    if (mode == ActivePanelMode::Ship) {
        const auto& sh = *game_hud.selected_ship;
        if (!sh.is_own) {
            return out;
        }
        if (in_rect(rx, ry, 783, 252, 197, 48)) {
            out.kind = HePanelActionKind::ClickHeaderPlank;
            out.ship_id = sh.id;
            out.int_arg = 1;
            return out;
        }
        // 8 left sub-tabs
        for (int k = 0; k < 8; ++k) {
            if (in_rect(rx, ry, 762, 303 + 46 * k, 42, 46)) {
                sel_state.ship_subtab = k;
                out.kind = HePanelActionKind::SwitchShipTab;
                out.int_arg = k;
                return out;
            }
        }
        const int tab = std::clamp(sel_state.ship_subtab, 0, 7);
        if (tab == 0 && sh.is_own) {
            // Clicking any active unit/crew slot lands/boards Scout+Mule right from the ship panel!
            const auto lay = ship_tab0_layout(sh);
            for (std::uint32_t i = 0; i < lay.max_u; ++i) {
                const int ux = 806 + static_cast<int>(i % 4u) * 54;
                const int uy = lay.unit_y0 + static_cast<int>(i / 4u) * lay.unit_pitch;
                if (in_rect(rx, ry, ux, uy, 50, 50)) {
                    out.kind = HePanelActionKind::ShipToggleDisembarkScout;
                    out.ship_id = sh.id;
                    return out;
                }
            }
            // Cannon - / + buttons when docked at own Shipyard or own Kontor
            if (sh.max_cannons > 0u && (sh.nearby_shipyard || sh.nearby_kontor_is_own)) {
                if (in_rect(rx, ry, 954, 610, 26, 24)) {
                    out.kind = HePanelActionKind::ShipAdjustCannons;
                    out.ship_id = sh.id;
                    out.int_arg = -1;
                    return out;
                }
                if (in_rect(rx, ry, 986, 610, 26, 24)) {
                    out.kind = HePanelActionKind::ShipAdjustCannons;
                    out.ship_id = sh.id;
                    out.int_arg = +1;
                    return out;
                }
            }
            if (in_rect(rx, ry, 912, 649, 107, 111)) {
                out.kind = HePanelActionKind::ArmFoundKontor;
                out.ship_id = sh.id;
                return out;
            }
            if (in_rect(rx, ry, 802, 660, 80, 96)) {
                out.kind = HePanelActionKind::ShipUnloadAllOrOverboard;
                out.ship_id = sh.id;
                return out;
            }
        } else if (tab == 1 && sh.is_own) {
            if (in_rect(rx, ry, 846, 401, 59, 69)) {
                out.kind = HePanelActionKind::ShipStop;
                out.ship_id = sh.id;
                return out;
            }
            if (in_rect(rx, ry, 839, 672, 84, 65)) {
                out.kind = HePanelActionKind::ShipToggleShuttle;
                out.ship_id = sh.id;
                return out;
            }
        } else if (tab == 2 && sh.is_own) {
            if (in_rect(rx, ry, 840, 370, 140, 120)) {
                out.kind = HePanelActionKind::ShipRepair;
                out.ship_id = sh.id;
                return out;
            }
        } else if (tab == 3 && sh.is_own) {
            const std::size_t hold_slots = sh.holds.size() > 4u ? 8u : 4u;
            for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(hold_slots); ++i) {
                const int hx = 806 + static_cast<int>(i % 4u) * 54;
                const int hy = 304 + static_cast<int>(i / 4u) * 54;
                if (in_rect(rx, ry, hx, hy, 50, 50)) {
                    sel_state.ship_hold_sel = i;
                    out.kind = HePanelActionKind::ShipSelectHold;
                    out.u32_arg = i;
                    return out;
                }
            }
            const int bar_y = ship_tab4_bar_y(sh);
            // Unload selected hold arrow (left of 1/5/10/50)
            if (in_rect(rx, ry, 806, bar_y, 36, 46)) {
                out.kind = HePanelActionKind::ShipUnloadHold;
                out.ship_id = sh.id;
                out.u32_arg = sel_state.ship_hold_sel;
                return out;
            }
            // Amount selector 1 / 5 / 10 / 50
            static constexpr std::uint32_t kAmts[4] = {1u, 5u, 10u, 50u};
            static constexpr int kBallX[4] = {842, 880, 915, 950};
            static constexpr int kBallW[4] = {38, 35, 35, 36};
            for (int i = 0; i < 4; ++i) {
                if (in_rect(rx, ry, kBallX[i], bar_y + 2, kBallW[i], 42)) {
                    sel_state.ship_load_amount = kAmts[i];
                    out.kind = HePanelActionKind::ShipSetLoadAmount;
                    out.u32_arg = kAmts[i];
                    return out;
                }
            }
            // Load UP arrow (right of 1/5/10/50) -> loads more of active hold's good
            if (in_rect(rx, ry, 986, bar_y, 36, 46) && sh.nearby_kontor.has_value()) {
                const std::uint32_t hidx = sel_state.ship_hold_sel;
                if (hidx < sh.holds.size() && sh.holds[hidx].goods != 0) {
                    out.kind = HePanelActionKind::ShipLoadGood;
                    out.ship_id = sh.id;
                    out.goods_id = sh.holds[hidx].goods;
                    out.u32_arg = sel_state.ship_load_amount;
                    return out;
                }
            }
            // 4 CHOOSEWAREN_TAB category filter tabs + Kontor warehouse goods grid
            if (sh.nearby_kontor.has_value()) {
                const int cat_y = bar_y + 100;
                const int grid_y = cat_y + 62;
                for (int c = 0; c < 4; ++c) {
                    if (in_rect(rx, ry, 804 + c * 54, cat_y, 54, 58)) {
                        sel_state.ship_trade_cat = c;
                        sel_state.ship_trade_page = 0;
                        out.kind = HePanelActionKind::ShipSelectTradeCat;
                        out.int_arg = c;
                        return out;
                    }
                }
                const int cat = std::clamp(sel_state.ship_trade_cat, 0, 3);
                const auto& cat_goods = warehouse_category_goods(4 + cat);
                const std::size_t max_vis = (sh.holds.size() > 4u) ? 12u : 16u;
                const std::size_t pages =
                    std::max<std::size_t>(1u, (cat_goods.size() + max_vis - 1u) / max_vis);
                const std::size_t page = static_cast<std::size_t>(
                    std::clamp(sel_state.ship_trade_page, 0, static_cast<int>(pages) - 1));
                if (pages > 1u) {
                    if (in_rect(rx, ry, 805, 736, 44, 24)) {
                        sel_state.ship_trade_page =
                            (static_cast<int>(page) + static_cast<int>(pages) - 1) %
                            static_cast<int>(pages);
                        out.kind = HePanelActionKind::ShipSelectTradeCat;
                        out.int_arg = cat;
                        return out;
                    }
                    if (in_rect(rx, ry, 965, 736, 44, 24)) {
                        sel_state.ship_trade_page =
                            (static_cast<int>(page) + 1) % static_cast<int>(pages);
                        out.kind = HePanelActionKind::ShipSelectTradeCat;
                        out.int_arg = cat;
                        return out;
                    }
                }
                const std::size_t start_i = page * max_vis;
                for (std::size_t i = 0; i < max_vis && start_i + i < cat_goods.size(); ++i) {
                    const int gx = 805 + static_cast<int>(i % 4) * 52;
                    const int gy = grid_y + static_cast<int>(i / 4) * 52;
                    if (in_rect(rx, ry, gx, gy, 50, 50)) {
                        out.kind = HePanelActionKind::ShipLoadGood;
                        out.ship_id = sh.id;
                        out.goods_id = cat_goods[start_i + i];
                        out.u32_arg = sel_state.ship_load_amount;
                        return out;
                    }
                }
            }
        } else if (tab == 5) {
            constexpr std::size_t kPerPage = 12u;
            const std::size_t pages =
                std::max<std::size_t>(1u, (game_hud.own_ships.size() + kPerPage - 1u) / kPerPage);
            const std::size_t page = static_cast<std::size_t>(
                std::clamp(sel_state.ship_list_page, 0, static_cast<int>(pages) - 1));
            if (pages > 1u) {
                if (in_rect(rx, ry, 806, 666, 44, 24)) {
                    sel_state.ship_list_page =
                        (static_cast<int>(page) + static_cast<int>(pages) - 1) %
                        static_cast<int>(pages);
                    out.kind = HePanelActionKind::SwitchShipTab;
                    out.int_arg = 5;
                    return out;
                }
                if (in_rect(rx, ry, 972, 666, 44, 24)) {
                    sel_state.ship_list_page =
                        (static_cast<int>(page) + 1) % static_cast<int>(pages);
                    out.kind = HePanelActionKind::SwitchShipTab;
                    out.int_arg = 5;
                    return out;
                }
            }
            const std::size_t start_i = page * kPerPage;
            for (std::size_t r = 0; r < kPerPage && start_i + r < game_hud.own_ships.size(); ++r) {
                if (in_rect(rx, ry, 806, 320 + static_cast<int>(r) * 28, 210, 28)) {
                    out.kind = HePanelActionKind::SelectShipById;
                    out.ship_id = game_hud.own_ships[start_i + r].id;
                    return out;
                }
            }
        } else if (tab == 7 && sh.is_own) {
            if (in_rect(rx, ry, 806, 476, 53, 50)) {
                out.kind = HePanelActionKind::ShipToggleShuttle;
                out.ship_id = sh.id;
                return out;
            }
            if (in_rect(rx, ry, 924, 485, 60, 44) || in_rect(rx, ry, 806, 321, 213, 151)) {
                out.kind = HePanelActionKind::OpenOverlay;
                out.overlay = ui::InGameOverlay::TradeRoutePanel;
                return out;
            }
        }
        return out;
    }

    if (mode == ActivePanelMode::Unit && game_hud.selected_unit) {
        const auto& u = *game_hud.selected_unit;
        if (!u.is_own) {
            return out;
        }
        for (int k = 0; k < 2; ++k) {
            if (in_rect(rx, ry, 762, 303 + 46 * k, 42, 46)) {
                sel_state.unit_subtab = k;
                out.kind = HePanelActionKind::SwitchUnitTab;
                out.int_arg = k;
                return out;
            }
        }
        const int tab = std::clamp(sel_state.unit_subtab, 0, 1);
        if (tab == 0 && u.is_own) {
            if (u.can_board_ship && in_rect(rx, ry, 814, 540, 190, 32)) {
                out.kind = HePanelActionKind::UnitBoardShip;
                out.ship_id = u.nearest_ship_id;
                out.unit_id = u.id;
                return out;
            }
            if (u.is_scout) {
                for (int i = 0; i < 2; ++i) {
                    if (in_rect(rx, ry, 814 + i * 98, 584, 92, 32)) {
                        out.kind = HePanelActionKind::UnitLoadCargo;
                        out.unit_id = u.id;
                        out.int_arg = i == 0 ? 1 : 0;
                        return out;
                    }
                }
            }
            if (in_rect(rx, ry, 800, 660, 82, 92)) {
                out.kind = HePanelActionKind::UnitDismiss;
                out.unit_id = u.id;
                return out;
            }
            if (u.can_build_markthaus && in_rect(rx, ry, 912, 649, 107, 111)) {
                out.kind = HePanelActionKind::UnitBuildMarkthaus;
                out.unit_id = u.id;
                return out;
            }
        }
        return out;
    }

    if (mode == ActivePanelMode::ForeignKontor && game_hud.selected_building) {
        const auto& bi = *game_hud.selected_building;
        if (bi.nearby_own_ship.has_value() &&
            (in_rect(rx, ry, 804, 616, 196, 36) || in_rect(rx, ry, 800, 378, 208, 48) ||
             in_rect(rx, ry, 800, 478, 208, 48))) {
            out.kind = HePanelActionKind::SelectShipById;
            out.ship_id = *bi.nearby_own_ship;
            out.int_arg = 3; // Open directly on Ship Tab 4 (Trade / Load-Unload)
            return out;
        }
        return out;
    }

    if (mode == ActivePanelMode::CityKontor) {
        const auto* city = active_city_for(game_hud);
        if (city != nullptr && in_rect(rx, ry, 783, 252, 197, 48)) {
            out.kind = HePanelActionKind::ClickHeaderPlank;
            out.city_ref = city->ref;
            out.int_arg = 0;
            return out;
        }
        for (int k = 0; k < 8; ++k) {
            if (in_rect(rx, ry, 762, 303 + 46 * k, 42, 46)) {
                // Review #6: Finalize/clear price text focus whenever leaving the trade editor.
                sel_state.trade_draft.finalize_price_input();
                sel_state.city_subtab = k;
                if (k >= 4) {
                    sel_state.last_goods_subtab = k;
                }
                out.kind = HePanelActionKind::SwitchCityTab;
                out.int_arg = k;
                return out;
            }
        }
        const int tab = std::clamp(sel_state.city_subtab, 0, 7);
        if (tab == 0 && city != nullptr && in_rect(rx, ry, 858, 674, 112, 60)) {
            out.kind = HePanelActionKind::ToggleBuildStop;
            out.city_ref = city->ref;
            out.int_arg = city->deny_build_materials ? 0 : 1;
            return out;
        }
        if (tab == 1) {
            constexpr std::size_t kPerPage = 12u;
            const std::size_t pages =
                std::max<std::size_t>(1u, (game_hud.own_cities.size() + kPerPage - 1u) / kPerPage);
            const std::size_t page = static_cast<std::size_t>(
                std::clamp(sel_state.city_list_page, 0, static_cast<int>(pages) - 1));
            if (pages > 1u) {
                if (in_rect(rx, ry, 806, 666, 44, 24)) {
                    sel_state.city_list_page =
                        (static_cast<int>(page) + static_cast<int>(pages) - 1) %
                        static_cast<int>(pages);
                    out.kind = HePanelActionKind::SwitchCityTab;
                    out.int_arg = 1;
                    return out;
                }
                if (in_rect(rx, ry, 972, 666, 44, 24)) {
                    sel_state.city_list_page =
                        (static_cast<int>(page) + 1) % static_cast<int>(pages);
                    out.kind = HePanelActionKind::SwitchCityTab;
                    out.int_arg = 1;
                    return out;
                }
            }
            const std::size_t start_i = page * kPerPage;
            for (std::size_t r = 0; r < kPerPage && start_i + r < game_hud.own_cities.size(); ++r) {
                if (in_rect(rx, ry, 806, 320 + static_cast<int>(r) * 28, 210, 28)) {
                    out.kind = HePanelActionKind::FocusCityByIndex;
                    out.int_arg = static_cast<int>(start_i + r);
                    return out;
                }
            }
        }
        if ((tab == 2 || tab == 3) && city != nullptr) {
            const bool is_buy = (tab == 3);
            const std::uint32_t list_id = is_buy ? 0u : 1u;
            const std::uint32_t slot_limit =
                std::clamp<std::uint32_t>(is_buy ? city->buy_slot_limit : city->sell_slot_limit,
                                          1u, 8u);
            auto& d = sel_state.trade_draft;
            if (d.active &&
                (d.city != city->ref || d.list != list_id || d.city_rev != city->trade_revision)) {
                d.clear();
            }
            std::vector<const ui::CityGoodRow*> active_orders;
            for (const auto& g : city->goods) {
                if ((!is_buy && g.sell_slot != sim::kAppendIndex) ||
                    (is_buy && g.buy_slot != sim::kAppendIndex)) {
                    active_orders.push_back(&g);
                }
            }
            auto ensure_draft_from_first = [&]() {
                if (!d.active && !active_orders.empty()) {
                    const auto* g0 = active_orders[0];
                    d.active = true;
                    d.picking_good = false;
                    d.price_input_active = false;
                    d.city = city->ref;
                    d.list = list_id;
                    d.slot_index = is_buy ? g0->buy_slot : g0->sell_slot;
                    d.city_rev = city->trade_revision;
                    d.goods_id = g0->id;
                    d.amount_tons = is_buy ? g0->buy_target : g0->sell_above;
                    d.price = is_buy ? g0->buy_price : g0->sell_price;
                }
            };
            const int bx = 781;
            const int by = 301;
            const std::uint32_t cap_t = std::max<std::uint32_t>(1u, city->capacity_tons);

            // Upper controls: tonnage +/-, slider track (with drag latch), price -/box/+
            if (in_rect(rx, ry, bx + 190, by + 40, 18, 20)) {
                ensure_draft_from_first();
                if (d.active && !d.picking_good && d.goods_id != 0u) {
                    d.finalize_price_input();
                    d.amount_tons = d.amount_tons > 5u ? (d.amount_tons - 5u) : 0u;
                    out.kind = HePanelActionKind::CityEditTradeDraft;
                    return out;
                }
            }
            if (in_rect(rx, ry, bx + 210, by + 40, 18, 20)) {
                ensure_draft_from_first();
                if (d.active && !d.picking_good && d.goods_id != 0u) {
                    d.finalize_price_input();
                    d.amount_tons = std::min<std::uint32_t>(cap_t, d.amount_tons + 5u);
                    out.kind = HePanelActionKind::CityEditTradeDraft;
                    return out;
                }
            }
            if (in_rect(rx, ry, bx + 50, by + 75, 166, 20)) {
                ensure_draft_from_first();
                if (d.active && !d.picking_good && d.goods_id != 0u) {
                    d.finalize_price_input();
                    d.slider_dragging = true;
                    const double frac =
                        std::clamp((rx - static_cast<double>(bx + 54)) / 158.0, 0.0, 1.0);
                    d.amount_tons = static_cast<std::uint32_t>(
                        std::lround(frac * static_cast<double>(cap_t)));
                    out.kind = HePanelActionKind::CityEditTradeDraft;
                    return out;
                }
            }
            if (in_rect(rx, ry, bx + 92, by + 122, 20, 20)) {
                ensure_draft_from_first();
                if (d.active && !d.picking_good && d.goods_id != 0u) {
                    d.finalize_price_input();
                    const std::uint32_t step = (d.price <= 15u) ? 1u : 5u;
                    d.price = d.price > step ? (d.price - step) : 1u;
                    out.kind = HePanelActionKind::CityEditTradeDraft;
                    return out;
                }
            }
            if (in_rect(rx, ry, bx + 206, by + 122, 20, 20)) {
                ensure_draft_from_first();
                if (d.active && !d.picking_good && d.goods_id != 0u) {
                    d.finalize_price_input();
                    const std::uint32_t step = (d.price <= 15u) ? 1u : 5u;
                    d.price = std::min<std::uint32_t>(999u, d.price + step);
                    out.kind = HePanelActionKind::CityEditTradeDraft;
                    return out;
                }
            }
            if (in_rect(rx, ry, bx + 114, by + 122, 90, 20)) {
                ensure_draft_from_first();
                if (d.active && !d.picking_good && d.goods_id != 0u) {
                    d.price_input_active = true;
                    d.price_text = std::to_string(d.price);
                    out.kind = HePanelActionKind::CityEditTradeDraft;
                    return out;
                }
            }

            // Good picker mode (paginated over full tradable catalog, Review #6)
            if (d.active && d.picking_good) {
                for (int c = 0; c < 4; ++c) {
                    if (in_rect(rx, ry, 800 + c * 53, 476, 50, 20)) {
                        d.pick_cat = c;
                        d.pick_page = 0;
                        out.kind = HePanelActionKind::CityEditTradeDraft;
                        return out;
                    }
                }
                const auto& goods = warehouse_category_goods(4 + std::clamp(d.pick_cat, 0, 3));
                const std::size_t pages = std::max<std::size_t>(1u, (goods.size() + 11u) / 12u);
                const std::size_t page = static_cast<std::size_t>(
                    std::clamp(d.pick_page, 0, static_cast<int>(pages) - 1));
                const std::size_t start_i = page * 12u;
                for (std::size_t i = 0; i < 12u && start_i + i < goods.size(); ++i) {
                    const int gx = 802 + static_cast<int>(i % 4) * 53;
                    const int gy = 502 + static_cast<int>(i / 4) * 44;
                    if (in_rect(rx, ry, gx, gy, 50, 44)) {
                        const sim::GoodsId picked = goods[start_i + i];
                        std::uint32_t ref_p = 50u;
                        std::uint32_t existing_slot = sim::kAppendIndex;
                        std::uint32_t existing_qty = std::min<std::uint32_t>(20u, cap_t);
                        for (const auto& cg : city->goods) {
                            if (cg.id == picked) {
                                ref_p = std::max<std::uint32_t>(1u, cg.price);
                                existing_slot = is_buy ? cg.buy_slot : cg.sell_slot;
                                if (existing_slot != sim::kAppendIndex) {
                                    existing_qty = is_buy ? cg.buy_target : cg.sell_above;
                                    ref_p = is_buy ? cg.buy_price : cg.sell_price;
                                }
                                break;
                            }
                        }
                        d.picking_good = false;
                        d.price_input_active = false;
                        d.goods_id = picked;
                        if (existing_slot != sim::kAppendIndex) {
                            d.slot_index = existing_slot;
                        }
                        d.amount_tons = existing_qty;
                        d.price = ref_p;
                        out.kind = HePanelActionKind::CityEditTradeDraft;
                        return out;
                    }
                }
                if (pages > 1u) {
                    if (in_rect(rx, ry, 802, 640, 36, 26)) {
                        d.pick_page = (static_cast<int>(page) + static_cast<int>(pages) - 1) %
                                      static_cast<int>(pages);
                        out.kind = HePanelActionKind::CityEditTradeDraft;
                        return out;
                    }
                    if (in_rect(rx, ry, 972, 640, 36, 26)) {
                        d.pick_page = (static_cast<int>(page) + 1) % static_cast<int>(pages);
                        out.kind = HePanelActionKind::CityEditTradeDraft;
                        return out;
                    }
                    if (in_rect(rx, ry, 842, 640, 126, 26)) {
                        d.clear();
                        out.kind = HePanelActionKind::CityEditTradeDraft;
                        return out;
                    }
                } else if (in_rect(rx, ry, 802, 640, 206, 26)) {
                    d.clear();
                    out.kind = HePanelActionKind::CityEditTradeDraft;
                    return out;
                }
                return out;
            }

            // Slot grid clicks: select active slot OR start picking for an empty slot
            for (std::uint32_t i = 0; i < slot_limit; ++i) {
                const int sx = 802 + static_cast<int>(i % 4) * 54;
                const int sy = 482 + static_cast<int>(i / 4) * 54;
                if (in_rect(rx, ry, sx, sy, 50, 50)) {
                    d.finalize_price_input();
                    d.active = true;
                    d.city = city->ref;
                    d.list = list_id;
                    d.city_rev = city->trade_revision;
                    if (static_cast<std::size_t>(i) < active_orders.size()) {
                        const auto* g = active_orders[static_cast<std::size_t>(i)];
                        d.picking_good = false;
                        d.slot_index = is_buy ? g->buy_slot : g->sell_slot;
                        d.goods_id = g->id;
                        d.amount_tons = is_buy ? g->buy_target : g->sell_above;
                        d.price = is_buy ? g->buy_price : g->sell_price;
                    } else {
                        d.picking_good = true;
                        d.pick_page = 0;
                        d.slot_index = sim::kAppendIndex;
                        d.goods_id = 0u;
                    }
                    out.kind = HePanelActionKind::CityEditTradeDraft;
                    return out;
                }
            }

            // Apply / Delete buttons when a draft is active (Review #6: finalize typed price!)
            if (d.active && d.goods_id != 0u) {
                if (in_rect(rx, ry, 802, 602, 100, 28)) {
                    d.finalize_price_input();
                    out.kind = HePanelActionKind::CitySetTradeSlot;
                    out.city_ref = city->ref;
                    out.goods_id = d.goods_id;
                    out.trade_list = list_id;
                    out.trade_slot = d.slot_index;
                    out.trade_tons = std::min<std::uint32_t>(cap_t, d.amount_tons);
                    out.trade_price = std::clamp<std::uint32_t>(d.price, 1u, 999u);
                    return out;
                }
                if (in_rect(rx, ry, 908, 602, 100, 28) || in_rect(rx, ry, 956, 680, 56, 56)) {
                    d.finalize_price_input();
                    if (d.slot_index != sim::kAppendIndex) {
                        out.kind = HePanelActionKind::CitySetTradeSlot;
                        out.city_ref = city->ref;
                        out.goods_id = 0u; // clear slot
                        out.trade_list = list_id;
                        out.trade_slot = d.slot_index;
                    } else {
                        d.clear();
                        out.kind = HePanelActionKind::CityEditTradeDraft;
                    }
                    return out;
                }
            }
            if (in_rect(rx, ry, 802, 640, 206, 26)) {
                d.finalize_price_input();
                out.kind = HePanelActionKind::OpenOverlay;
                out.city_ref = city->ref;
                out.overlay = ui::InGameOverlay::KontorPanel;
                return out;
            }
        }
        return out;
    }

    if (mode == ActivePanelMode::SchoolResearch && game_hud.selected_building) {
        const auto& bi = *game_hud.selected_building;
        const bool de = ui::is_german();
        const bool is_univ = (bi.is_university || bi.type.v == 1379u || bi.type.v == 1347u);
        for (int i = 0; i < 5; ++i) {
            if (in_rect(rx, ry, 762, 303 + i * 46, 42, 46)) {
                sel_state.research_subtab = i;
                out.kind = HePanelActionKind::SwitchResearchTab;
                out.int_arg = i;
                return out;
            }
        }
        const int tab = std::clamp(sel_state.research_subtab, 0, 4);
        if (tab >= 1 && tab <= 4) {
            const std::uint8_t cat = static_cast<std::uint8_t>(tab - 1);
            for (const auto& ri : game_hud.research_items) {
                if (ri.category != cat) {
                    continue;
                }
                const auto xy = research_node_pos(ri.id);
                if (!xy || !in_rect(rx, ry, xy->first, xy->second, 50, 50)) {
                    continue;
                }
                if (ri.researched) {
                    out.feedback_toast =
                        ri.name + (de ? ": bereits erforscht." : ": already researched.");
                    return out;
                }
                if (ri.in_progress) {
                    out.feedback_toast =
                        ri.name + (de ? ": wird derzeit erforscht (" : ": currently researching (") +
                        std::to_string(ri.progress_pct) + "%).";
                    return out;
                }
                if (ri.queue_pos > 0u) {
                    out.kind = HePanelActionKind::StartResearch;
                    out.u32_arg = ri.id;
                    out.city_ref = bi.city;
                    out.feedback_toast =
                        ri.name + (de ? ": aus Warteschlange entfernt (erstattet)."
                                      : ": removed from research queue (refunded).");
                    return out;
                }
                if (ri.requires_university && !is_univ) {
                    out.feedback_toast =
                        ri.name + (de ? ": Ben\xC3\xB6tigt eine Hochschule!"
                                      : ": Requires a University!");
                    out.feedback_is_error = true;
                    return out;
                }
                if (ri.can_research) {
                    out.kind = HePanelActionKind::StartResearch;
                    out.u32_arg = ri.id;
                    out.city_ref = bi.city;
                    return out;
                }
                out.feedback_toast =
                    !ri.blocker_reason.empty()
                        ? (ri.name + ": " + ri.blocker_reason)
                        : (ri.name + (de ? ": Forschung derzeit nicht m\xC3\xB6glich."
                                         : ": Cannot start research yet."));
                out.feedback_is_error = true;
                return out;
            }
        }
        return out;
    }

    if (mode == ActivePanelMode::Shipyard && game_hud.selected_building) {
        const auto& bi = *game_hud.selected_building;
        if (!bi.is_own) {
            return out;
        }
        if (!valid_staging(game_hud, bi, sel_state)) {
            sel_state.shipyard_id = bi.id;
            sel_state.shipyard_staged_kind = 0u;
            sel_state.shipyard_staged_cannons = 0u;
        }
        const bool building_active = (bi.shipyard_build_kind != 0u);
        if (!building_active) {
            if (const auto* sm = shipyard_hit(game_hud.allow_golondrina, rx, ry)) {
                if ((sm->needs_large && !bi.is_large_shipyard) ||
                    !bi.shipyard_ship_researched[sm->research_slot]) {
                    return out;
                }
                sel_state.shipyard_staged_kind = sm->kind;
                sel_state.shipyard_staged_cannons =
                    std::min(sel_state.shipyard_staged_cannons, sm->max_cannons);
                out.kind = HePanelActionKind::ShipyardStageShip;
                out.u32_arg = sm->kind;
                return out;
            }
            // Cannon + / - spinner clicks (WERFT_PFEILE beside right maroon box)
            const auto* staged_sm = find_shipyard_ship(sel_state.shipyard_staged_kind);
            const std::uint32_t max_c =
                (staged_sm != nullptr) ? staged_sm->max_cannons : 12u;
            if (in_rect(rx, ry, 950, 605, 30, 24)) {
                if (sel_state.shipyard_staged_cannons < max_c &&
                    sel_state.shipyard_staged_cannons < bi.shipyard_cannons_t) {
                    ++sel_state.shipyard_staged_cannons;
                    if (staged_sm != nullptr &&
                        sel_state.shipyard_staged_cannons > staged_sm->max_cannons) {
                        sel_state.shipyard_staged_kind = 0u;
                    }
                    out.kind = HePanelActionKind::ShipyardAdjustCannons;
                    out.int_arg = static_cast<int>(sel_state.shipyard_staged_cannons);
                    return out;
                }
                const bool de_msg = ui::is_german();
                out.feedback_is_error = true;
                if (bi.shipyard_cannons_t == 0u) {
                    out.feedback_toast =
                        de_msg
                            ? "Keine Schiffskanonen im Lager! Erforsche 'Schiffskanonen' (U) & baue einen B\xC3\xBC""chsenmacher (Kanonengie\xC3\x9F""erei baut Feldkanonen)."
                            : "No Ship Cannons in city storage! Research 'Ship Cannons' (U) & build a Gunsmith (Cannon Foundry makes land Field Cannons).";
                } else if (sel_state.shipyard_staged_cannons >= max_c && staged_sm != nullptr) {
                    out.feedback_toast =
                        de_msg
                            ? ("Dieser Schiffstyp tr\xC3\xA4gt maximal " + std::to_string(max_c) + " Kanonen.")
                            : ("Selected hull holds at most " + std::to_string(max_c) + " cannons.");
                } else {
                    out.feedback_toast =
                        de_msg
                            ? ("Nur " + std::to_string(bi.shipyard_cannons_t) + " Schiffskanonen im Stadtlager.")
                            : ("Only " + std::to_string(bi.shipyard_cannons_t) + " Ship Cannons in city storage.");
                }
                return out;
            }
            if (in_rect(rx, ry, 950, 631, 30, 24)) {
                if (sel_state.shipyard_staged_cannons > 0u) {
                    --sel_state.shipyard_staged_cannons;
                    out.kind = HePanelActionKind::ShipyardAdjustCannons;
                    out.int_arg = static_cast<int>(sel_state.shipyard_staged_cannons);
                    return out;
                }
            }
            // Build button (crossed hammer/chisel, 823, 684, 54x56)
            if (in_rect(rx, ry, 823, 684, 54, 56) && staged_sm != nullptr) {
                const bool tier_ok = !staged_sm->needs_large || bi.is_large_shipyard;
                const bool res_ok = bi.shipyard_ship_researched[staged_sm->research_slot];
                if (tier_ok && res_ok && sel_state.shipyard_staged_cannons <= staged_sm->max_cannons) {
                    out.kind = HePanelActionKind::ShipyardStartBuild;
                    out.city_ref = bi.city;
                    out.building_id = bi.id;
                    out.u32_arg = staged_sm->kind;
                    out.int_arg = static_cast<int>(sel_state.shipyard_staged_cannons);
                    return out;
                }
            }
        }
        // Cancel button (woven basket, 923, 684, 54x56): cancels active build OR clears staged selection
        if (in_rect(rx, ry, 923, 684, 54, 56)) {
            if (building_active) {
                out.kind = HePanelActionKind::ShipyardCancelBuild;
                out.city_ref = bi.city;
                out.building_id = bi.id;
                return out;
            }
            if (sel_state.shipyard_staged_kind != 0u || sel_state.shipyard_staged_cannons != 0u) {
                sel_state.shipyard_staged_kind = 0u;
                sel_state.shipyard_staged_cannons = 0u;
                out.kind = HePanelActionKind::ShipyardStageShip;
                out.u32_arg = 0u;
                return out;
            }
        }
        return out;
    }

    if (mode == ActivePanelMode::Building && game_hud.selected_building) {
        const auto& bi = *game_hud.selected_building;
        const auto ap_r = auto_plant_btn_rect(bi.auto_plant_is_forester);
        if (bi.is_own && bi.can_auto_plant_fields &&
            in_rect(rx, ry, ap_r.x, ap_r.y, ap_r.w, ap_r.h)) {
            out.kind = HePanelActionKind::AutoPlantFields;
            out.building_id = bi.id;
            return out;
        }
        if (bi.is_own && separate_outputs(bi)) {
            const int out_y = bi.input_goods_tons.empty() ? 576 : 582;
            const bool first = in_rect(rx, ry, 824, out_y, 50, 50);
            if (first || in_rect(rx, ry, 932, out_y, 50, 50)) {
                out.kind = HePanelActionKind::ToggleProductionLine;
                out.building_id = bi.id;
                out.goods_id = first ? bi.toggle_goods : bi.toggle_goods2;
                out.int_arg = (first ? bi.production_paused : bi.line2_paused) ? 1 : 0;
                return out;
            }
        }
        if (bi.is_own && bi.has_production && bi.can_toggle_pause &&
            in_rect(rx, ry, 975, 672, 44, 72)) {
            out.kind = HePanelActionKind::TogglePauseBuilding;
            out.building_id = bi.id;
            out.goods_id = bi.toggle_goods;
            out.int_arg = all_lines_paused(bi) ? 1 : 0; // 1 = resume all, 0 = pause all
            return out;
        }
        if (bi.is_own && bi.is_market_stand) {
            for (int t = 0; t < 3; ++t) {
                if (in_rect(rx, ry, 804 + t * 66, 724, 60, 40)) {
                    out.kind = HePanelActionKind::SetMarketPriceTier;
                    out.city_ref = bi.city;
                    out.int_arg = t;
                    return out;
                }
            }
        }
        if (bi.is_own && bi.is_castle) {
            if (in_rect(rx, ry, 952, 532, 56, 20)) {
                sel_state.fortress_page = (sel_state.fortress_page + 1) % kFortressPages;
                out.kind = HePanelActionKind::FortressSwitchPage;
                out.int_arg = sel_state.fortress_page;
                return out;
            }
            const int page = std::clamp(sel_state.fortress_page, 0, kFortressPages - 1);
            for (int i = 0; i < 6; ++i) {
                const std::size_t idx = static_cast<std::size_t>(page * 6 + i);
                if (idx >= kFortressUnits.size()) {
                    break;
                }
                const int col = i % 2;
                const int row = i / 2;
                const int bx = 794 + col * 108;
                const int by = 556 + row * 40;
                if (in_rect(rx, ry, bx, by, 104, 36)) {
                    const auto& u = kFortressUnits[idx];
                    if (fortress_unit_unlocked(game_hud, u.req_res)) {
                        out.kind = HePanelActionKind::FortressRecruitUnit;
                        out.city_ref = bi.city;
                        out.building_id = bi.id;
                        out.u32_arg = u.kind;
                        return out;
                    }
                }
            }
        } else if (bi.is_own && in_rect(rx, ry, 816, 578, 172, 34)) {
            if (bi.is_shipyard) {
                out.kind = HePanelActionKind::OpenOverlay;
                out.overlay = ui::InGameOverlay::KontorPanel;
                return out;
            }
            if (bi.is_school_or_university) {
                out.kind = HePanelActionKind::OpenOverlay;
                out.overlay = ui::InGameOverlay::ResearchPanel;
                return out;
            }
        }
    }
    return out;
}

bool drag_he_trade_slider(const ui::GameHudView& game_hud, HeSelectionState& sel_state,
                          bool construction_open, bool info_view_open, double rx) {
    auto& d = sel_state.trade_draft;
    if (!d.slider_dragging || !d.active || d.picking_good || d.goods_id == 0u) {
        return false;
    }
    if (resolve_panel_mode(game_hud, construction_open, info_view_open) !=
        ActivePanelMode::CityKontor) {
        d.slider_dragging = false;
        return false;
    }
    const ui::CityHudInfo* city = active_city_for(game_hud);
    if (city == nullptr || city->ref != d.city) {
        d.slider_dragging = false;
        return false;
    }
    const std::uint32_t cap_t = std::max<std::uint32_t>(1u, city->capacity_tons);
    const double frac = std::clamp((rx - static_cast<double>(781 + 54)) / 158.0, 0.0, 1.0);
    const std::uint32_t next_tons =
        static_cast<std::uint32_t>(std::lround(frac * static_cast<double>(cap_t)));
    if (next_tons == d.amount_tons) {
        return false;
    }
    d.amount_tons = next_tons;
    return true;
}

std::uint32_t hover_shipyard_grid_kind(const ui::GameHudView& game_hud, bool construction_open,
                                       bool info_view_open, double rx, double ry) {
    if (resolve_panel_mode(game_hud, construction_open, info_view_open) !=
        ActivePanelMode::Shipyard) {
        return 0u;
    }
    const auto* sm = shipyard_hit(game_hud.allow_golondrina, rx, ry);
    return sm != nullptr ? sm->kind : 0u;
}

std::optional<std::string>
hover_he_selection_panel(const ui::GameHudView& game_hud, const HeSelectionState& sel_state,
                         bool construction_open, bool info_view_open, double rx, double ry) {
    const auto mode = resolve_panel_mode(game_hud, construction_open, info_view_open);
    const bool de = ui::is_german();
    if (mode == ActivePanelMode::SchoolResearch && game_hud.selected_building) {
        const auto& bi = *game_hud.selected_building;
        const bool is_univ = (bi.is_university || bi.type.v == 1379u || bi.type.v == 1347u);
        static constexpr const char* kTabDe[5] = {
            "Forschungsstatus", "Waffenproduktion", "Milit\xC3\xA4rische Erweiterungen",
            "Marineforschung", "Zivile Forschung"};
        static constexpr const char* kTabEn[5] = {
            "Research Status", "Weapons Production", "Military Enhancements",
            "Maritime Research", "Civilian Research"};
        for (int i = 0; i < 5; ++i) {
            if (in_rect(rx, ry, 762, 303 + i * 46, 42, 46)) {
                return std::string(de ? kTabDe[i] : kTabEn[i]);
            }
        }
        const int tab = std::clamp(sel_state.research_subtab, 0, 4);
        if (tab == 0) {
            if (in_rect(rx, ry, 800, 626, 204, 40)) {
                return de ? "Wissen (Forschungspunkte) dieser Stadt — Kapazit\xC3\xA4t steigt mit Bev\xC3\xB6lkerungsstufe & Bibliothek"
                          : "City Knowledge (research points) — cap rises with population tier & Library";
            }
            return std::nullopt;
        }
        const std::uint8_t cat = static_cast<std::uint8_t>(tab - 1);
        for (const auto& ri : game_hud.research_items) {
            if (ri.category != cat) {
                continue;
            }
            const auto xy = research_node_pos(ri.id);
            if (!xy || !in_rect(rx, ry, xy->first, xy->second, 50, 50)) {
                continue;
            }
            std::string tip = ri.name + " (" + std::to_string(ri.cost_gold) + "g, " +
                              std::to_string(ri.cost_knowledge) + (de ? " Wi)" : " Kn)");
            const char* eff = ui::research_effect_description(ri.id, de);
            if (eff != nullptr && *eff != '\0') {
                tip += " — ";
                tip += eff;
            }
            if (ri.researched) {
                tip += de ? " [Erforscht]" : " [Researched]";
            } else if (ri.in_progress) {
                tip += " [" + std::to_string(ri.progress_pct) + "%]";
            } else if (ri.requires_university && !is_univ) {
                tip += de ? " [Ben\xC3\xB6tigt Hochschule]" : " [Requires University]";
            } else if (!ri.blocker_reason.empty()) {
                tip += " [" + ri.blocker_reason + "]";
            } else if (ri.can_research) {
                tip += de ? " [Klicken zum Erforschen]" : " [Click to research]";
            }
            return tip;
        }
        return std::nullopt;
    }
    if (mode == ActivePanelMode::House && game_hud.selected_building) {
        const auto& bi = *game_hud.selected_building;
        if (!bi.is_own) {
            return std::nullopt;
        }
        if (in_rect(rx, ry, 780, 299, 160, 175)) {
            std::string tip = (de ? "Stimmung: " : "Mood: ") + bi.mood_label;
            if (!bi.upgrade_status_text.empty()) {
                tip += " | " + bi.upgrade_status_text;
            }
            if (!bi.coverage_summary.empty()) {
                tip += " | " + bi.coverage_summary;
            }
            return tip;
        }
        if (in_rect(rx, ry, 950, 310, 62, 24)) {
            return (de ? "Bewohner in diesem Haus: " : "Residents in this house: ") +
                   std::to_string(bi.residents) + " / " + std::to_string(bi.max_residents);
        }
        if (in_rect(rx, ry, 950, 345, 62, 24)) {
            return (de ? "Bewohner dieser Stufe insgesamt: " : "Total residents at this tier: ") +
                   std::to_string(bi.tier_total_residents);
        }
        const auto gl = house_grid_layout(bi.house_infra_goods.size());
        for (std::size_t i = 0; i < bi.house_need_goods.size() && i < 8; ++i) {
            const int nx = 795 + static_cast<int>(i % 4) * 54;
            const int ny = gl.need_y0 + static_cast<int>(i / 4) * gl.need_step;
            if (in_rect(rx, ry, nx, ny, 50, 50)) {
                const std::string name =
                    i < bi.house_need_names.size() ? bi.house_need_names[i]
                                                   : (de ? "Ware" : "Good");
                const int pct = std::clamp(bi.house_need_goods[i].second, 0, 100);
                return name + ": " + std::to_string(pct) +
                       (de ? "% des Bedarfs gedeckt" : "% of demand stocked");
            }
        }
        for (std::size_t i = 0; i < bi.house_infra_goods.size() && i < 8; ++i) {
            const int sx = 795 + static_cast<int>(i % 4) * 54;
            const int sy = gl.infra_y0 + static_cast<int>(i / 4) * gl.infra_step;
            if (in_rect(rx, ry, sx, sy, 50, 50)) {
                const std::string name =
                    i < bi.house_infra_names.size() ? bi.house_infra_names[i]
                                                    : (de ? "\xC3\x96""ffentl. Geb\xC3\xA4ude"
                                                          : "Public Building");
                const int pct = std::clamp(bi.house_infra_goods[i].second, 0, 100);
                return name + ": " + std::to_string(pct) +
                       (de ? (pct > 0 ? "% abgedeckt (in Reichweite)"
                                      : "% abgedeckt (fehlt oder au\xC3\x9F""er Reichweite)")
                           : (pct > 0 ? "% covered (in range)"
                                      : "% covered (missing or out of range)"));
            }
        }
        return std::nullopt;
    }
    if (mode == ActivePanelMode::Ship && game_hud.selected_ship) {
        const auto& sh = *game_hud.selected_ship;
        if (!sh.is_own) {
            return std::nullopt;
        }
        if (!sel_state.rename_active && in_rect(rx, ry, 783, 252, 197, 48)) {
            return trs("Double-click to rename ship");
        }
        const int stab = std::clamp(sel_state.ship_subtab, 0, 7);
        if (stab == 3 && sh.nearby_kontor.has_value()) {
            const int bar_y = ship_tab4_bar_y(sh);
            const int grid_y = bar_y + 162;
            const int cat = std::clamp(sel_state.ship_trade_cat, 0, 3);
            const auto& cat_goods = warehouse_category_goods(4 + cat);
            const std::size_t max_vis = (sh.holds.size() > 4u) ? 12u : 16u;
            const std::size_t pages =
                std::max<std::size_t>(1u, (cat_goods.size() + max_vis - 1u) / max_vis);
            const std::size_t page = static_cast<std::size_t>(
                std::clamp(sel_state.ship_trade_page, 0, static_cast<int>(pages) - 1));
            const std::size_t start_i = page * max_vis;
            for (std::size_t i = 0; i < max_vis && start_i + i < cat_goods.size(); ++i) {
                const int gx = 805 + static_cast<int>(i % 4) * 52;
                const int gy = grid_y + static_cast<int>(i / 4) * 52;
                if (in_rect(rx, ry, gx, gy, 50, 50)) {
                    const sim::GoodsId gid = cat_goods[start_i + i];
                    std::uint32_t t = 0u;
                    for (const auto& cg : sh.nearby_city_goods) {
                        if (cg.id == gid) {
                            t = sh.nearby_kontor_is_own
                                    ? cg.tons
                                    : (cg.sell_slot != sim::kAppendIndex && cg.tons > cg.sell_above
                                           ? cg.tons - cg.sell_above
                                           : 0u);
                            break;
                        }
                    }
                    return warehouse_good_name(active_city_for(game_hud), gid) + ": " +
                           std::to_string(t) + "t";
                }
            }
            return std::nullopt;
        }
        if (stab != 0) {
            return std::nullopt;
        }
        const auto lay = ship_tab0_layout(sh);
        for (std::uint32_t i = 0; i < lay.max_h; ++i) {
            const int sx = 806 + static_cast<int>(i % 4u) * 54;
            const int sy = 304 + static_cast<int>(i / 4u) * 54;
            if (in_rect(rx, ry, sx, sy, 50, 50)) {
                if (i < sh.holds.size() && sh.holds[i].goods != 0 && sh.holds[i].tons > 0) {
                    return sh.holds[i].name + ": " + std::to_string(sh.holds[i].tons) + "t / " +
                           std::to_string(sh.hold_capacity_tons) + "t";
                }
                return (de ? "Leerer Laderaum (0 / " : "Empty cargo hold (0 / ") +
                       std::to_string(sh.hold_capacity_tons) + "t)";
            }
        }
        for (std::uint32_t i = 0; i < lay.max_u; ++i) {
            const int ux = 806 + static_cast<int>(i % 4u) * 54;
            const int uy = lay.unit_y0 + static_cast<int>(i / 4u) * lay.unit_pitch;
            if (in_rect(rx, ry, ux, uy, 50, 50)) {
                if (i < sh.crew_units.size()) {
                    return sh.crew_units[i].name;
                }
                return (de ? "Freier Truppenplatz (" : "Empty unit slot (") +
                       std::to_string(sh.crew_units.size()) + "/" + std::to_string(lay.max_u) +
                       (de ? ") - Klick oder [G] zum Einschiffen"
                           : ") - Click or [G] to board");
            }
        }
        if (in_rect(rx, ry, 806, 570, 206, 62)) {
            if (sh.max_cannons == 0u) {
                return de ? "Unbewaffnetes Schiff: kann keine Kanonen tragen (0 Feuerkraft)"
                          : "Unarmed vessel: cannot carry ship cannons (0 firepower)";
            }
            const int fp = static_cast<int>((sh.cannons * 100u) / sh.max_cannons);
            return (de ? "Kanonen: " : "Cannons: ") + std::to_string(sh.cannons) + " / " +
                   std::to_string(sh.max_cannons) +
                   (de ? (" (Feuerkraft: " + std::to_string(fp) +
                          "%) - Am Kontor anlegen zum Best\xC3\xBC""cken")
                       : (" (Firepower: " + std::to_string(fp) +
                          "%) - Dock at Kontor to arm/disarm"));
        }
        return std::nullopt;
    }
    if (mode == ActivePanelMode::CityKontor) {
        const auto* city = active_city_for(game_hud);
        if (city != nullptr && !sel_state.rename_active && in_rect(rx, ry, 783, 252, 197, 48)) {
            return trs("Double-click to rename settlement");
        }
        static constexpr const char* kTabEn[8] = {
            "Overview", "Settlements", "Sell Goods", "Buy Goods",
            "Raw Materials", "Building Materials", "Consumer Goods", "Weapons"};
        static constexpr const char* kTabDe[8] = {
            "\xC3\x9C""bersicht", "Siedlungen", "Verkaufen", "Einkaufen",
            "Rohstoffe", "Baumaterialien", "Verbrauchsg\xC3\xBCter", "Waffen"};
        for (int k = 0; k < 8; ++k) {
            if (in_rect(rx, ry, 762, 303 + 46 * k, 32, 42)) {
                return std::string(ui::is_german() ? kTabDe[k] : kTabEn[k]);
            }
        }
        const int tab = std::clamp(sel_state.city_subtab, 0, 7);
        if (tab == 0 && city != nullptr) {
            // U-18/U-19: Accurate Overview tooltips (specifically clarifying Military upkeep & Knowledge!)
            static constexpr std::array<int, 8> kRowY = {319, 349, 379, 409, 439, 469, 530, 629};
            static constexpr const char* kRowEn[8] = {
                "Total settlement population",
                "Market stall sales income (gold/min)",
                "Civil building upkeep expense (gold/min)",
                "Trade purchases outflow (7-min rolling avg, gold/min)",
                "Trade sales revenue (7-min rolling avg, gold/min)",
                "Settlement military building upkeep (gold/min) - NOT troop count",
                "Net settlement balance (gold/min)",
                "Research Knowledge points - NOT unit count"};
            static constexpr const char* kRowDe[8] = {
                "Gesamtbev\xC3\xB6lkerung dieser Siedlung",
                "Einnahmen durch Marktverk\xC3\xA4ufe (Gold/Min)",
                "Unterhalt ziviler Geb\xC3\xA4ude (Gold/Min)",
                "Ausgaben f\xC3\xBCr Wareneinkauf (7-Min-Schnitt, Gold/Min)",
                "Einnahmen aus Warenverkauf (7-Min-Schnitt, Gold/Min)",
                "Milit\xC3\xA4rgeb\xC3\xA4ude-Unterhalt (Gold/Min) - NICHT Truppenanzahl",
                "Netto-Bilanz dieser Siedlung (Gold/Min)",
                "Forschungspunkte (Wissen) - NICHT Truppenanzahl"};
            for (std::size_t r = 0; r < 8; ++r) {
                if (in_rect(rx, ry, 782, kRowY[r] - 6, 234, 26)) {
                    return std::string(de ? kRowDe[r] : kRowEn[r]);
                }
            }
            if (in_rect(rx, ry, 858, 674, 112, 60)) {
                return city->deny_build_materials
                           ? (de ? "Baumaterialien gesperrt (Klick: f\xC3\xBCr Aufstiege freigeben)"
                                 : "Building materials locked (click to allow house upgrades)")
                           : (de ? "Baumaterialien frei (Klick: f\xC3\xBCr Aufstiege sperren)"
                                 : "Building materials allowed (click to hold back upgrades)");
            }
        } else if (tab >= 4 && tab <= 7) {
            const auto& goods = warehouse_category_goods(tab);
            for (std::size_t i = 0; i < goods.size(); ++i) {
                const int gx = 805 + static_cast<int>(i % 4) * 52;
                const int gy = 308 + static_cast<int>(i / 4) * 52;
                if (in_rect(rx, ry, gx, gy, 50, 50)) {
                    return warehouse_good_name(city, goods[i]) + ": " +
                           std::to_string(city_tons_of(city, goods[i])) + " t";
                }
            }
        } else if ((tab == 2 || tab == 3) && city != nullptr) {
            const bool is_buy = (tab == 3);
            const std::uint32_t list_id = is_buy ? 0u : 1u;
            const std::uint32_t slot_limit =
                std::clamp<std::uint32_t>(is_buy ? city->buy_slot_limit : city->sell_slot_limit,
                                          1u, 8u);
            if (in_rect(rx, ry, 781 + 50, 301 + 75, 166, 20)) {
                return de ? "Menge per Klick oder Ziehen einstellen"
                          : "Click or drag to adjust trade tonnage";
            }
            if (in_rect(rx, ry, 781 + 114, 301 + 122, 90, 20)) {
                return de ? "Klick f\xC3\xBCr genaue Preiseingabe (Enter best\xC3\xA4tigt, Esc bricht ab)"
                          : "Click to type exact price (Enter confirms, Esc cancels)";
            }
            std::vector<const ui::CityGoodRow*> active_orders;
            for (const auto& g : city->goods) {
                if ((!is_buy && g.sell_slot != sim::kAppendIndex) ||
                    (is_buy && g.buy_slot != sim::kAppendIndex)) {
                    active_orders.push_back(&g);
                }
            }
            const bool picking = sel_state.trade_draft.active &&
                                 sel_state.trade_draft.picking_good &&
                                 sel_state.trade_draft.city == city->ref &&
                                 sel_state.trade_draft.list == list_id;
            if (!picking) {
                for (std::uint32_t i = 0; i < slot_limit; ++i) {
                    const int sx = 802 + static_cast<int>(i % 4) * 54;
                    const int sy = 482 + static_cast<int>(i / 4) * 54;
                    if (in_rect(rx, ry, sx, sy, 50, 50)) {
                        if (static_cast<std::size_t>(i) < active_orders.size()) {
                            const auto* g = active_orders[static_cast<std::size_t>(i)];
                            const std::uint32_t qty = is_buy ? g->buy_target : g->sell_above;
                            const std::uint32_t pr = is_buy ? g->buy_price : g->sell_price;
                            return warehouse_good_name(city, g->id) + " (" +
                                   std::to_string(g->tons) + "t) | " +
                                   (is_buy ? (de ? "Ziel " : "Target ")
                                           : (de ? "Ab " : "Above ")) +
                                   std::to_string(qty) + "t @ " + std::to_string(pr) +
                                   "g (Ref " + std::to_string(g->price) + "g)";
                        }
                        return de ? "Freier Handelsplatz: Klicken um Ware auszuw\xC3\xA4hlen"
                                  : "Empty trade slot: click to choose a good";
                    }
                }
                if (in_rect(rx, ry, 802, 640, 206, 26)) {
                    return de ? "Vollst\xC3\xA4ndige Kontor-Handelsliste \xC3\xB6""ffnen"
                              : "Open full multi-good Kontor trade ledger";
                }
            }
        }
        return std::nullopt;
    }
    if (mode == ActivePanelMode::Shipyard && game_hud.selected_building) {
        const auto& bi = *game_hud.selected_building;
        if (const auto* sm = shipyard_hit(game_hud.allow_golondrina, rx, ry);
            sm != nullptr && sm->kind == sim::kGolondrinaKind) {
            if (!bi.shipyard_ship_researched[sm->research_slot]) {
                return de ? "Zuerst das mittlere Handelsschiff erforschen (U)"
                          : "Research the Medium Trader first (U)";
            }
            return de ? "200 t, max. 2 Kanonen. Leer 75 % schneller als das gro\xC3\x9F""e Handelsschiff."
                      : "200 t, up to 2 cannons. 75% faster than the Large Trader when empty.";
        }
        // Top 4 material stock icons hover -> exact warehouse tons
        static constexpr const char* kMatNamesEn[4] = {
            "Wood", "Cloth", "Ropes", "Ship Cannons (Gunsmith)"};
        static constexpr const char* kMatNamesDe[4] = {
            "Holz", "Stoffe", "Seile", "Schiffskanonen (B\xC3\xBC""chsenmacher)"};
        const auto& kMatNames = ui::is_german() ? kMatNamesDe : kMatNamesEn;
        const std::array<std::uint32_t, 4> mat_t = {bi.shipyard_wood_t, bi.shipyard_cloth_t,
                                                    bi.shipyard_ropes_t, bi.shipyard_cannons_t};
        for (int i = 0; i < 4; ++i) {
            if (in_rect(rx, ry, 795 + i * 54, 302, 50, 50)) {
                return std::string(kMatNames[i]) +
                       (ui::is_german() ? " im Stadtlager: " : " in city storage: ") +
                       std::to_string(mat_t[static_cast<std::size_t>(i)]) + "t";
            }
        }
        if (in_rect(rx, ry, 823, 684, 54, 56)) {
            if (bi.shipyard_build_kind != 0u) {
                return trs("Ship construction in progress");
            }
            const bool same_sy = valid_staging(game_hud, bi, sel_state);
            const auto* sm = same_sy ? find_shipyard_ship(sel_state.shipyard_staged_kind) : nullptr;
            if (sm != nullptr) {
                std::string miss;
                auto add_m = [&](const std::string& p) {
                    if (!miss.empty()) miss += ", ";
                    miss += p;
                };
                if (game_hud.gold < sm->gold) {
                    add_m(std::to_string(sm->gold - game_hud.gold) + "g");
                }
                if (bi.shipyard_wood_t < sm->wood_t) {
                    add_m(std::to_string(sm->wood_t - bi.shipyard_wood_t) +
                          (de ? "t Holz" : "t Wood"));
                }
                if (bi.shipyard_cloth_t < sm->cloth_t) {
                    add_m(std::to_string(sm->cloth_t - bi.shipyard_cloth_t) +
                          (de ? "t Stoffe" : "t Cloth"));
                }
                if (bi.shipyard_ropes_t < sm->ropes_t) {
                    add_m(std::to_string(sm->ropes_t - bi.shipyard_ropes_t) +
                          (de ? "t Seile" : "t Ropes"));
                }
                if (bi.shipyard_cannons_t < sel_state.shipyard_staged_cannons) {
                    add_m(std::to_string(sel_state.shipyard_staged_cannons - bi.shipyard_cannons_t) +
                          (de ? " Kanonen" : " Cannons"));
                }
                if (!miss.empty()) {
                    return (de ? "Fehlt f\xC3\xBCr Bau: " : "Missing for build: ") + miss;
                }
            }
            return trs("Commission staged ship");
        }
        if (in_rect(rx, ry, 923, 684, 54, 56)) {
            return trs(bi.shipyard_build_kind != 0u ? "Cancel construction and refund resources"
                                                    : "Clear staged ship order");
        }
        if (in_rect(rx, ry, 950, 605, 30, 24)) {
            if (bi.shipyard_cannons_t == 0u) {
                return de ? "Keine Schiffskanonen im Lager (B\xC3\xBC""chsenmacher nach Forschung 'Schiffskanonen')"
                          : "No Ship Cannons in storage (built by Gunsmith after researching 'Ship Cannons')";
            }
            return de ? "1 Schiffskanone hinzuf\xC3\xBCgen (blendet kleinere R\xC3\xBCmpfe aus)"
                      : "Add 1 Ship Cannon to ship order (dims hulls with lower capacity)";
        }
        if (in_rect(rx, ry, 950, 631, 30, 24)) {
            return de ? "1 Kanone entfernen" : "Remove 1 cannon from ship order";
        }
        return std::nullopt;
    }
    if (mode == ActivePanelMode::Unit && game_hud.selected_unit &&
        std::clamp(sel_state.unit_subtab, 0, 1) == 0) {
        const auto& u = *game_hud.selected_unit;
        if (!u.is_own) {
            return std::nullopt;
        }
        if (in_rect(rx, ry, 800, 660, 82, 92)) {
            return (de ? "Entlassen: " : "Dismiss ") + u.name;
        }
        if (u.can_build_markthaus && in_rect(rx, ry, 912, 649, 107, 111)) {
            return de ? "Markthaus bauen (M)" : "Build Market House (M)";
        }
        if (u.can_board_ship && in_rect(rx, ry, 814, 540, 190, 32)) {
            return de ? "Nahes Schiff betreten (G)" : "Board nearby ship (G)";
        }
        if (u.is_scout) {
            for (int i = 0; i < 2; ++i) {
                if (in_rect(rx, ry, 846 + i * 64, 434, 50, 50)) {
                    const auto& h = u.holds[static_cast<std::size_t>(i)];
                    if (h.goods != 0u && h.tons > 0u) {
                        return h.name + ": " + std::to_string(h.tons) + "t";
                    }
                    return de ? "Freier Packplatz (0 / 50t)" : "Empty pack slot (0 / 50t)";
                }
            }
        }
        return std::nullopt;
    }
    if (mode == ActivePanelMode::Building && game_hud.selected_building) {
        const auto& bi = *game_hud.selected_building;
        if (!bi.is_own) {
            return std::nullopt;
        }
        const auto ap_r = auto_plant_btn_rect(bi.auto_plant_is_forester);
        if (bi.is_own && bi.can_auto_plant_fields &&
            in_rect(rx, ry, ap_r.x, ap_r.y, ap_r.w, ap_r.h)) {
            if (!bi.auto_plant_tooltip.empty()) {
                return bi.auto_plant_tooltip;
            }
            return de ? "Felder / Wald automatisch anlegen [F]"
                      : "Auto-plant fields / forest [F]";
        }
        if (bi.is_market_stand) {
            auto stand_tip = [&](std::size_t i) -> std::string {
                const std::string gname =
                    (i < bi.output_goods_names.size() && !bi.output_goods_names[i].empty())
                        ? bi.output_goods_names[i]
                        : warehouse_good_name(nullptr, bi.output_goods_tons[i].first);
                const std::uint32_t p =
                    i < bi.market_stand_prices.size() ? bi.market_stand_prices[i] : 0u;
                if (anno::ui::is_german()) {
                    return gname + " | Stadtlager: " +
                           std::to_string(bi.output_goods_tons[i].second) + " t | Verkaufspreis: " +
                           std::to_string(p) + "g";
                }
                return gname + " | City storage: " +
                       std::to_string(bi.output_goods_tons[i].second) + "t | Sale price: " +
                       std::to_string(p) + "g";
            };
            if (bi.output_goods_tons.size() >= 2) {
                for (std::size_t i = 0; i < 2; ++i) {
                    if (in_rect(rx, ry, i == 0 ? 824 : 932, 576, 50, 50)) {
                        return stand_tip(i);
                    }
                }
            } else if (bi.output_goods_tons.size() == 1 && in_rect(rx, ry, 877, 576, 50, 50)) {
                return stand_tip(0);
            }
            if (bi.is_own) {
                static constexpr const char* kTierDesc[3] = {
                    "Low market prices for this city: less revenue, happier citizens (+1 mood)",
                    "Normal market prices for this city: balanced revenue and citizen mood",
                    "High market prices for this city: more revenue, unhappier citizens (-1 mood)"};
                for (int t = 0; t < 3; ++t) {
                    if (in_rect(rx, ry, 804 + t * 66, 724, 60, 40)) {
                        return trs(kTierDesc[t]);
                    }
                }
            }
        } else if (bi.has_production) {
            if (bi.is_own && bi.can_toggle_pause && in_rect(rx, ry, 975, 672, 44, 72)) {
                return trs(all_lines_paused(bi) ? "Resume all production" : "Pause all production");
            }
            auto in_tip = [&](std::size_t idx) -> std::string {
                const std::string name =
                    idx < bi.input_goods_names.size() && !bi.input_goods_names[idx].empty()
                        ? bi.input_goods_names[idx]
                        : ("Good #" + std::to_string(bi.input_goods_tons[idx].first));
                return name + ": " + std::to_string(bi.input_goods_tons[idx].second) +
                       (anno::ui::is_german() ? " t (Rohstoff)" : " t (Input)");
            };
            auto out_tip = [&](std::size_t idx) -> std::string {
                const std::string name =
                    idx < bi.output_goods_names.size() && !bi.output_goods_names[idx].empty()
                        ? bi.output_goods_names[idx]
                        : ("Good #" + std::to_string(bi.output_goods_tons[idx].first));
                const bool line_off = (idx == 0 ? bi.production_paused : bi.line2_paused);
                const std::string hint =
                    bi.is_own && separate_outputs(bi)
                        ? (anno::ui::is_german()
                               ? (line_off ? " - Klick zum Aktivieren"
                                           : " - Klick zum Deaktivieren")
                               : (line_off ? " - Click to enable" : " - Click to disable"))
                        : "";
                if (bi.hunt && idx < bi.hunt->rates.size()) {
                    const std::uint32_t lt = bi.output_goods_tons[idx].second;
                    const std::uint32_t ct = bi.hunt->city_storage_tons[idx];
                    if (anno::ui::is_german()) {
                        return name + " " + bi.hunt->rates[idx] + " | Lokal: " +
                               std::to_string(lt) + " t | Stadtlager: " + std::to_string(ct) +
                               " t" + (bi.hunt->storage_full[idx] ? " (voll)" : "") + hint;
                    }
                    return name + " " + bi.hunt->rates[idx] + " | Local: " +
                           std::to_string(lt) + " t | City storage " + std::to_string(ct) + " t" +
                           (bi.hunt->storage_full[idx] ? " (full)" : "") + hint;
                }
                return name + ": " + std::to_string(bi.output_goods_tons[idx].second) +
                       (anno::ui::is_german() ? " t (Lager im Geb\xC3\xA4ude)" : " t (Output)") +
                       hint;
            };
            const bool has_inputs = !bi.input_goods_tons.empty();
            if (!has_inputs) {
                if (bi.output_goods_tons.size() >= 2) {
                    if (in_rect(rx, ry, 824, 576, 50, 50)) return out_tip(0);
                    if (in_rect(rx, ry, 932, 576, 50, 50)) return out_tip(1);
                } else if (bi.output_goods_tons.size() == 1 && in_rect(rx, ry, 877, 576, 50, 50)) {
                    return out_tip(0);
                }
            } else if (bi.output_goods_tons.size() >= 2) {
                if (bi.input_goods_tons.size() == 1) {
                    if (in_rect(rx, ry, 877, 524, 50, 50)) return in_tip(0);
                } else if (bi.input_goods_tons.size() >= 2) {
                    if (in_rect(rx, ry, 824, 524, 50, 50)) return in_tip(0);
                    if (in_rect(rx, ry, 932, 524, 50, 50)) return in_tip(1);
                }
                if (in_rect(rx, ry, 824, 582, 50, 50)) return out_tip(0);
                if (in_rect(rx, ry, 932, 582, 50, 50)) return out_tip(1);
            } else {
                if (bi.input_goods_tons.size() == 1) {
                    if (in_rect(rx, ry, 814, 524, 50, 50)) return in_tip(0);
                    if (!bi.output_goods_tons.empty() && in_rect(rx, ry, 916, 576, 50, 50)) {
                        return out_tip(0);
                    }
                } else if (bi.input_goods_tons.size() >= 2) {
                    if (in_rect(rx, ry, 804, 524, 50, 50)) return in_tip(0);
                    if (in_rect(rx, ry, 948, 524, 50, 50)) return in_tip(1);
                    if (!bi.output_goods_tons.empty() && in_rect(rx, ry, 877, 582, 50, 50)) {
                        return out_tip(0);
                    }
                }
            }
        } else if (bi.is_castle) {
            const int page = std::clamp(sel_state.fortress_page, 0, kFortressPages - 1);
            for (int i = 0; i < 6; ++i) {
                const std::size_t idx = static_cast<std::size_t>(page * 6 + i);
                if (idx >= kFortressUnits.size()) {
                    break;
                }
                const int col = i % 2;
                const int row = i / 2;
                const int bx = 794 + col * 108;
                const int by = 556 + row * 40;
                if (in_rect(rx, ry, bx, by, 104, 36)) {
                    const auto& u = kFortressUnits[idx];
                    std::string tip = de ? u.tip_de : u.tip_en;
                    if (!fortress_unit_unlocked(game_hud, u.req_res)) {
                        tip += de ? " [Erst in Schule/Hochschule (U) erforschen]"
                                  : " [Research in School/University (U) first]";
                    }
                    return tip;
                }
            }
        } else if (bi.is_inn) {
            if (in_rect(rx, ry, 877, 571, 50, 50)) {
                return (de ? "Alkohol: " : "Alcohol: ") + std::to_string(bi.inn_alcohol_x10 / 10u) +
                       (de ? " t (Wirtshauslager)" : "t (Tavern stock)");
            }
        }
    }
    return std::nullopt;
}

namespace {

constexpr std::array<const char*, 11> kSpeechCatDe = {
    "Katastrophen", "Belohnungsbauten", "Einwohnerzahl",  "Bed\xC3\xBCrfnisse",
    "Volksstimmung", "Handelspartner",   "Routen",         "Schiff Attacken",
    "Schiff Meldung", "Soldat Attacken", "Soldat Meldung"};
constexpr std::array<const char*, 11> kSpeechCatEn = {
    "Disasters",       "Reward Buildings", "Population",      "Needs",
    "Happiness",       "Trade Partners",   "Trade Routes",    "Ship Attacks",
    "Ship Reports",    "Soldier Attacks",  "Soldier Reports"};

std::array<std::uint8_t, 3> player_text_rgb(std::uint8_t colour_slot) {
    const auto& pal = assets::figure::kExtendedPlayerColours;
    const auto rgb = pal[colour_slot % pal.size()];
    // Lift very dark player colours slightly so faction-coloured row text stays crisp on slate.
    return {static_cast<std::uint8_t>(std::min<int>(255, rgb[0] + 44)),
            static_cast<std::uint8_t>(std::min<int>(255, rgb[1] + 44)),
            static_cast<std::uint8_t>(std::min<int>(255, rgb[2] + 44))};
}

void draw_he_volume_slider(assets::Rgba& canvas, UiTexCache& cache, int x, int y, float val) {
    const float clamped = std::clamp(val, 0.0f, 1.0f);
    blit_tex(canvas, cache, kFenster, kTexOptionSliderMinus, x - 24, y - 3);
    blit_tex(canvas, cache, kFenster, kTexOptionSliderTrack, x, y);
    blit_tex(canvas, cache, kFenster, kTexOptionSliderPlus, x + 159, y - 3);
    const int fill_w = static_cast<int>(std::lround(clamped * 155.0f));
    if (fill_w > 0) {
        fill_rect_rgba(canvas, x + 2, y + 10, fill_w, 6, 224, 186, 86, 225);
    }
    const int kx = x + 3 + static_cast<int>(std::lround(clamped * 143.0f));
    fill_rect_rgba(canvas, kx, y + 4, 10, 20, 186, 152, 92, 255);
    fill_rect_rgba(canvas, kx + 1, y + 5, 8, 18, 240, 214, 146, 255);
}

} // namespace

void draw_he_sidebar_view(assets::Rgba& canvas, int ui_w, int ui_h, const HudLayout& hud,
                          UiTexCache& cache, const std::string& view_name, int subtab,
                          bool collapsed, const ui::GameHudView& game_hud,
                          const ui::UiState& ui_state, const HeSidebarMenuState& menu_state) {
    const int dx = ui_w - hud.resolution_w;
    const bool de = ui::is_german();

    if (collapsed) {
        // Authentic HE collapsed right sidebar: clean blank embossed stone slate (MAINUNTERGRUND;
        // note MAX_PIC id 5 contains the Max Design developer photo easter egg).
        blit_tex(canvas, cache, kFenster, kTexMainUntergrund, 779 + dx, 244);
        draw_panel_bottom_separator(canvas, dx, ui_h);
        return;
    }

    auto draw_banner_title = [&](const std::string& title) {
        blit_tex(canvas, cache, kFenster, kTexPlankeGross, 783 + dx, 252);
        if (view_name == "player") {
            blit_tex(canvas, cache, kFenster, 1407, 982 + dx, 249);
            draw_ui_text_rgba(canvas, cache, title, 788 + dx, 261, true, 192, kWhite);
        } else {
            draw_ui_text_rgba(canvas, cache, title, 783 + dx, 261, true, 241, kWhite);
        }
    };

    if (view_name == "player") {
        draw_banner_title(de ? "Datenplaner" : "Player Info");
        if (subtab == 1) {
            // Diplomatiestatus: 6-row SCHATTENPLATTE_KLEIN (1145) + faction-colored rows + stance
            blit_tex(canvas, cache, kFenster, kTexListPlateSmall, 804 + dx, 319);
            blit_tex(canvas, cache, kFenster, kTexDipScrollUp, 871 + dx, 300);
            blit_tex(canvas, cache, kFenster, kTexDipScrollDown, 871 + dx, 498);
            constexpr int kRows = 6;
            const int max_scr = std::max(0, static_cast<int>(game_hud.diplomacy.size()) - kRows);
            const int scr = std::clamp(menu_state.planner_scroll, 0, max_scr);
            for (int r = 0; r < kRows && scr + r < static_cast<int>(game_hud.diplomacy.size()); ++r) {
                const auto& dp = game_hud.diplomacy[static_cast<std::size_t>(scr + r)];
                const int ry = 320 + r * 28;
                blit_tex(canvas, cache, kFenster, kTexListRow, 806 + dx, ry);
                const auto col = dp.alive ? player_text_rgb(dp.colour) : kMuted;
                draw_ui_text_rgba(canvas, cache, dp.name, 814 + dx, ry + 3, false, 122, col);
                const bool has_trade = dp.trade_pact || dp.kind == 14u || dp.kind == 16u;
                const char* st_txt = !dp.alive     ? (de ? "Besiegt" : "Out")
                                     : dp.at_war   ? (de ? "Krieg" : "War")
                                     : dp.alliance ? (de ? "B\xC3\xBCndnis" : "Ally")
                                     : has_trade   ? (de ? "Handel" : "Trade")
                                                   : (de ? "Frieden" : "Peace");
                const auto st_col =
                    dp.at_war ? kRed : (dp.alliance || has_trade ? kGreen : kWhite);
                draw_ui_text_rgba(canvas, cache, st_txt, 814 + dx, ry + 3, false, 188, st_col, true);
            }
            fill_rect_rgba(canvas, 808 + dx, 540, 204, 34, 48, 34, 22, 240);
            fill_rect_rgba(canvas, 808 + dx, 540, 204, 1, 214, 182, 102, 255);
            fill_rect_rgba(canvas, 808 + dx, 573, 204, 1, 214, 182, 102, 255);
            fill_rect_rgba(canvas, 808 + dx, 540, 1, 34, 214, 182, 102, 255);
            fill_rect_rgba(canvas, 1011 + dx, 540, 1, 34, 214, 182, 102, 255);
            fill_rect_rgba(canvas, 810 + dx, 542, 200, 30, 106, 76, 44, 255);
            draw_ui_text_rgba(canvas, cache, de ? "Diplomatie \xC3\xB6""ffnen" : "Open Diplomacy",
                              808 + dx, 545, true, 204, kGold);
        } else if (subtab == 2) {
            // Städteliste: full 14-row SCHATTENPLATTE (1011) with aligned down-scroll arrow below
            blit_tex(canvas, cache, kFenster, kTexListPlate, 806 + dx, 320);
            blit_tex(canvas, cache, kFenster, kTexDipScrollUp, 871 + dx, 300);
            blit_tex(canvas, cache, kFenster, kTexDipScrollDown, 871 + dx, 715);
            constexpr int kRows = 14;
            const int max_scr = std::max(0, static_cast<int>(game_hud.own_cities.size()) - kRows);
            const int scr = std::clamp(menu_state.planner_scroll, 0, max_scr);
            if (game_hud.own_cities.empty()) {
                draw_ui_text_rgba(canvas, cache, de ? "Keine Siedlung" : "No settlements",
                                  806 + dx, 360, true, 210, kMuted);
            }
            for (int r = 0; r < kRows && scr + r < static_cast<int>(game_hud.own_cities.size()); ++r) {
                const std::size_t ci = static_cast<std::size_t>(scr + r);
                const auto& oc = game_hud.own_cities[ci];
                const int ry = 320 + r * 28;
                blit_tex(canvas, cache, kFenster, kTexListRow, 806 + dx, ry);
                draw_ui_text_rgba(canvas, cache, oc.name, 814 + dx, ry + 3, false, 142,
                                  ci == game_hud.selected_city_idx ? kGold : kWhite);
                draw_ui_text_rgba(canvas, cache, std::to_string(oc.population), 814 + dx, ry + 3,
                                  false, 188, kWhite, true);
            }
        } else if (subtab == 3) {
            // Schiffsliste: full 14-row SCHATTENPLATTE (1011), faction-colored names + inset HP bar
            blit_tex(canvas, cache, kFenster, kTexListPlate, 806 + dx, 320);
            blit_tex(canvas, cache, kFenster, kTexDipScrollUp, 871 + dx, 300);
            blit_tex(canvas, cache, kFenster, kTexDipScrollDown, 871 + dx, 715);
            constexpr int kRows = 14;
            const int max_scr = std::max(0, static_cast<int>(game_hud.own_ships.size()) - kRows);
            const int scr = std::clamp(menu_state.planner_scroll, 0, max_scr);
            for (int r = 0; r < kRows && scr + r < static_cast<int>(game_hud.own_ships.size()); ++r) {
                const auto& os = game_hud.own_ships[static_cast<std::size_t>(scr + r)];
                const int ry = 320 + r * 28;
                blit_tex(canvas, cache, kFenster, kTexListRow, 806 + dx, ry);
                draw_ui_text_rgba(canvas, cache, os.label, 814 + dx, ry + 3, false, 180,
                                  player_text_rgb(os.owner_colour));
                const int hp = std::clamp(os.hp_pct, 0, 100);
                const int bh = 20;
                const int fh = (bh * hp) / 100;
                fill_rect_rgba(canvas, 1000 + dx, ry + 4, 4, bh, 22, 16, 12, 235);
                if (fh > 0) {
                    fill_rect_rgba(canvas, 1001 + dx, ry + 4 + (bh - fh), 2, fh,
                                   hp > 50 ? 64 : 232, hp > 50 ? 228 : 112, 54, 255);
                }
            }
        } else if (subtab == 4) {
            // Schiff kaufen / Handelsrouten
            blit_tex(canvas, cache, kFenster, kTexListPlateSmall, 804 + dx, 319);
            draw_ui_text_rgba(canvas, cache,
                              (de ? "Aktive Routen: " : "Active Routes: ") +
                                  std::to_string(game_hud.active_route_count),
                              806 + dx, 356, true, 206, kWhite);
            draw_ui_text_rgba(canvas, cache,
                              (de ? "Eigene Schiffe: " : "Own Ships: ") +
                                  std::to_string(game_hud.own_ship_count),
                              806 + dx, 384, true, 206, kMuted);
            fill_rect_rgba(canvas, 808 + dx, 434, 204, 34, 48, 34, 22, 240);
            fill_rect_rgba(canvas, 808 + dx, 434, 204, 1, 214, 182, 102, 255);
            fill_rect_rgba(canvas, 808 + dx, 467, 204, 1, 214, 182, 102, 255);
            fill_rect_rgba(canvas, 808 + dx, 434, 1, 34, 214, 182, 102, 255);
            fill_rect_rgba(canvas, 1011 + dx, 434, 1, 34, 214, 182, 102, 255);
            fill_rect_rgba(canvas, 810 + dx, 436, 200, 30, 106, 76, 44, 255);
            draw_ui_text_rgba(canvas, cache, de ? "Handelsrouten (T)" : "Trade Routes (T)",
                              808 + dx, 439, true, 204, kGold);
        }
        draw_panel_bottom_separator(canvas, dx, ui_h);
        return;
    }

    if (view_name == "options") {
        if (subtab == 0) {
            draw_banner_title(de ? "Optionen" : "Options");
            // Authentic HE transparent gears OPTION_GAMESETTINGS (raw id 1492) at (938, 372),
            // falling back to a wood-framed Settings button on GOG where 1492 is absent.
            if (const auto* gears = cache.decode_he_option_settings()) {
                blit_scaled(canvas, gears, 938 + dx, 372, gears->width, gears->height, false);
            } else {
                fill_rect_rgba(canvas, 926 + dx, 374, 84, 34, 48, 34, 22, 235);
                fill_rect_rgba(canvas, 926 + dx, 374, 84, 1, 214, 182, 102, 255);
                fill_rect_rgba(canvas, 926 + dx, 407, 84, 1, 214, 182, 102, 255);
                fill_rect_rgba(canvas, 926 + dx, 374, 1, 34, 214, 182, 102, 255);
                fill_rect_rgba(canvas, 1009 + dx, 374, 1, 34, 214, 182, 102, 255);
                fill_rect_rgba(canvas, 928 + dx, 376, 80, 30, 106, 76, 44, 255);
                draw_ui_text_in_rect_rgba(canvas, cache, de ? "Optionen" : "Settings", 928 + dx,
                                          380, 80, 22, kGold);
            }
            // Active Help book toggle reflects current state (1488=on, 1489=off with X)
            blit_tex(canvas, cache, kFenster, kTexOptionHelp + (ui_state.active_help ? 0 : 1),
                     936 + dx, 455);
            // Authentic HE hover swap: closed wooden door (1492) -> swung-open doorway (1493)
            blit_tex(canvas, cache, kFenster,
                     kTexOptionExit + (menu_state.menu_exit_hovered ? 1 : 0), 927 + dx, 660);
        } else if (subtab == 1) {
            // Spiel laden ("Laden")
            draw_banner_title(de ? "Laden" : "Load");
            blit_tex(canvas, cache, kFenster, kTexOptionBgSaveList, 779 + dx, 301);
            blit_tex(canvas, cache, kFenster, kTexOptionScrollUp, 868 + dx, 303);
            blit_tex(canvas, cache, kFenster, kTexOptionScrollDown, 871 + dx, 494);
            constexpr int kRows = 6;
            const int max_scr = std::max(0, static_cast<int>(ui_state.saves.size()) - kRows);
            const int scr = std::clamp(menu_state.options_scroll, 0, max_scr);
            for (int r = 0; r < kRows && scr + r < static_cast<int>(ui_state.saves.size()); ++r) {
                const int idx = scr + r;
                const int ry = 331 + r * 26;
                const bool sel = (idx == menu_state.selected_save_idx);
                if (sel) {
                    fill_rect_rgba(canvas, 811 + dx, ry, 198, 24, 96, 72, 36, 220);
                }
                draw_ui_text_rgba(canvas, cache, ui_state.saves[static_cast<std::size_t>(idx)].name,
                                  816 + dx, ry + 2, false, 188, sel ? kGold : kWhite);
            }
            const bool can_load = menu_state.selected_save_idx >= 0 &&
                                  menu_state.selected_save_idx < static_cast<int>(ui_state.saves.size());
            if (can_load) {
                blit_tex(canvas, cache, kFenster, kTexOptionLoad, 916 + dx, 605);
            } else {
                blit_tex_art_dimmed(canvas, cache, kFenster, kTexOptionLoad, 916 + dx, 605);
            }
        } else if (subtab == 2) {
            // Spiel speichern ("Speichern")
            draw_banner_title(de ? "Speichern" : "Save");
            blit_tex(canvas, cache, kFenster, kTexOptionBgSaveList, 779 + dx, 301);
            blit_tex(canvas, cache, kFenster, kTexOptionScrollUp, 868 + dx, 303);
            blit_tex(canvas, cache, kFenster, kTexOptionScrollDown, 871 + dx, 494);
            constexpr int kRows = 6;
            const int max_scr = std::max(0, static_cast<int>(ui_state.saves.size()) - kRows);
            const int scr = std::clamp(menu_state.options_scroll, 0, max_scr);
            for (int r = 0; r < kRows && scr + r < static_cast<int>(ui_state.saves.size()); ++r) {
                const int idx = scr + r;
                const int ry = 331 + r * 26;
                const bool sel = (idx == menu_state.selected_save_idx);
                if (sel) {
                    fill_rect_rgba(canvas, 811 + dx, ry, 198, 24, 96, 72, 36, 220);
                }
                draw_ui_text_rgba(canvas, cache, ui_state.saves[static_cast<std::size_t>(idx)].name,
                                  816 + dx, ry + 2, false, 188, sel ? kGold : kWhite);
            }
            // Authentic wooden save-name entry plank (OPTION_EINGABEPLANKE 1508 at 785, 553)
            blit_tex(canvas, cache, kFenster, kTexOptionNamePlank, 785 + dx, 553);
            const std::string shown_name = menu_state.save_input_active
                                               ? (menu_state.save_name_draft + "_")
                                               : menu_state.save_name_draft;
            draw_ui_text_rgba(canvas, cache, shown_name, 804 + dx, 563, true, 200,
                              menu_state.save_input_active ? kGold : kWhite);
            const bool can_save = !menu_state.save_name_draft.empty();
            const bool can_del = menu_state.selected_save_idx >= 0 &&
                                 menu_state.selected_save_idx < static_cast<int>(ui_state.saves.size());
            if (can_del) {
                blit_tex(canvas, cache, kFenster, kTexOptionDelete, 816 + dx, 616);
            } else {
                blit_tex_art_dimmed(canvas, cache, kFenster, kTexOptionDelete, 816 + dx, 616);
            }
            if (can_save) {
                blit_tex(canvas, cache, kFenster, kTexOptionSave, 916 + dx, 608);
            } else {
                blit_tex_art_dimmed(canvas, cache, kFenster, kTexOptionSave, 916 + dx, 608);
            }
        } else if (subtab == 3) {
            // Musik: scrollable 6-row track list aligned to OPTION_BACKGROUND_LIST's baked plate
            draw_banner_title(de ? "Musik" : "Music");
            blit_tex(canvas, cache, kFenster, kTexOptionBgList, 779 + dx, 301);
            blit_tex(canvas, cache, kFenster, kTexOptionScrollUp, 868 + dx, 303);
            blit_tex(canvas, cache, kFenster, kTexOptionScrollDown, 871 + dx, 494);
            constexpr int kRows = 6;
            const int n_tracks = static_cast<int>(ui_state.music_tracks.size());
            const int max_scr = std::max(0, n_tracks - kRows);
            const int scr = std::clamp(menu_state.options_scroll, 0, max_scr);
            if (n_tracks == 0) {
                draw_ui_text_rgba(canvas, cache, de ? "Keine Musiktitel" : "No music tracks",
                                  806 + dx, 370, true, 206, kMuted);
            }
            for (int r = 0; r < kRows && scr + r < n_tracks; ++r) {
                const std::size_t ti = static_cast<std::size_t>(scr + r);
                const int ry = 322 + r * 28;
                blit_tex(canvas, cache, kFenster, kTexListRow, 806 + dx, ry);
                const bool on = ti >= ui_state.music_track_enabled.size() ||
                                ui_state.music_track_enabled[ti];
                draw_ui_text_rgba(canvas, cache, ui_state.music_tracks[ti], 814 + dx, ry + 3, false,
                                  170, on ? kWhite : kMuted);
                blit_tex(canvas, cache, kFenster, on ? kTexOptionCheck : kTexOptionUnchecked,
                         989 + dx, ry + (on ? 5 : 7));
            }
            draw_he_volume_slider(canvas, cache, 825 + dx, 585, ui_state.audio.music);
            blit_tex(canvas, cache, kFenster, kTexOptionMusicBtn, 954 + dx, 635);
        } else if (subtab == 4) {
            // Sprachausgabe: exact 11 authentic HE voice notification categories + slider
            draw_banner_title(de ? "Sprachausgabe" : "Voice Output");
            blit_tex(canvas, cache, kFenster, kTexOptionBgList, 779 + dx, 301);
            for (int i = 0; i < 11; ++i) {
                const int ry = 322 + i * 28;
                blit_tex(canvas, cache, kFenster, kTexListRow, 806 + dx, ry);
                const bool on = (ui_state.audio.speech_category_mask & (1u << i)) != 0u;
                draw_ui_text_rgba(canvas, cache, de ? kSpeechCatDe[i] : kSpeechCatEn[i], 814 + dx,
                                  ry + 3, false, 170, on ? kWhite : kMuted);
                blit_tex(canvas, cache, kFenster, on ? kTexOptionCheck : kTexOptionUnchecked,
                         989 + dx, ry + (on ? 5 : 7));
            }
            draw_he_volume_slider(canvas, cache, 825 + dx, 655, ui_state.audio.speech);
        }
        // Redraw the 5 left vertical OPTION_TABS on top of OPTION_BACKGROUND_LIST / save-list
        // plates (matching data/ui/hud.txt Z-order and draw_kontor_panel) so list backgrounds
        // never occlude the left sub-tab strip.
        for (int k = 0; k < 5; ++k) {
            const int tid = 1476 + 2 * k + (k == subtab ? 1 : 0);
            blit_tex(canvas, cache, kFenster, tid, 762 + dx, 303 + 46 * k);
        }
        draw_panel_bottom_separator(canvas, dx, ui_h);
    }
}

HeSidebarAction click_he_sidebar_view(const std::string& view_name, int subtab, bool collapsed,
                                      const ui::GameHudView& game_hud, const ui::UiState& ui_state,
                                      HeSidebarMenuState& menu_state, double rx, double ry) {
    HeSidebarAction out;
    if (collapsed) {
        return out;
    }
    if (view_name == "player") {
        if (subtab == 1) {
            constexpr int kRows = 6;
            const int max_scr = std::max(0, static_cast<int>(game_hud.diplomacy.size()) - kRows);
            if (in_rect(rx, ry, 871, 300, 87, 20)) {
                menu_state.planner_scroll = std::max(0, menu_state.planner_scroll - 1);
                out.kind = HeSidebarActionKind::ScrollChanged;
                return out;
            }
            if (in_rect(rx, ry, 871, 498, 84, 25)) {
                menu_state.planner_scroll = std::min(max_scr, menu_state.planner_scroll + 1);
                out.kind = HeSidebarActionKind::ScrollChanged;
                return out;
            }
            if (in_rect(rx, ry, 808, 540, 204, 34) || in_rect(rx, ry, 806, 320, 210, kRows * 28)) {
                out.kind = HeSidebarActionKind::OpenOverlay;
                out.overlay = ui::InGameOverlay::DiplomacyPanel;
                return out;
            }
        } else if (subtab == 2) {
            constexpr int kRows = 14;
            const int max_scr = std::max(0, static_cast<int>(game_hud.own_cities.size()) - kRows);
            const int scr = std::clamp(menu_state.planner_scroll, 0, max_scr);
            if (in_rect(rx, ry, 871, 300, 87, 20)) {
                menu_state.planner_scroll = std::max(0, scr - 1);
                out.kind = HeSidebarActionKind::ScrollChanged;
                return out;
            }
            if (in_rect(rx, ry, 871, 715, 84, 25)) {
                menu_state.planner_scroll = std::min(max_scr, scr + 1);
                out.kind = HeSidebarActionKind::ScrollChanged;
                return out;
            }
            for (int r = 0; r < kRows && scr + r < static_cast<int>(game_hud.own_cities.size()); ++r) {
                if (in_rect(rx, ry, 806, 320 + r * 28, 210, 28)) {
                    out.kind = HeSidebarActionKind::FocusCityByIndex;
                    out.int_arg = scr + r;
                    return out;
                }
            }
        } else if (subtab == 3) {
            constexpr int kRows = 14;
            const int max_scr = std::max(0, static_cast<int>(game_hud.own_ships.size()) - kRows);
            const int scr = std::clamp(menu_state.planner_scroll, 0, max_scr);
            if (in_rect(rx, ry, 871, 300, 87, 20)) {
                menu_state.planner_scroll = std::max(0, scr - 1);
                out.kind = HeSidebarActionKind::ScrollChanged;
                return out;
            }
            if (in_rect(rx, ry, 871, 715, 84, 25)) {
                menu_state.planner_scroll = std::min(max_scr, scr + 1);
                out.kind = HeSidebarActionKind::ScrollChanged;
                return out;
            }
            for (int r = 0; r < kRows && scr + r < static_cast<int>(game_hud.own_ships.size()); ++r) {
                if (in_rect(rx, ry, 806, 320 + r * 28, 210, 28)) {
                    out.kind = HeSidebarActionKind::SelectShipById;
                    out.ship_id = game_hud.own_ships[static_cast<std::size_t>(scr + r)].id;
                    return out;
                }
            }
        } else if (subtab == 4) {
            if (in_rect(rx, ry, 808, 434, 204, 34)) {
                out.kind = HeSidebarActionKind::OpenOverlay;
                out.overlay = ui::InGameOverlay::TradeRoutePanel;
                return out;
            }
        }
        return out;
    }

    if (view_name == "options") {
        if (subtab == 0) {
            if (in_rect(rx, ry, 793, 348, 94, 82)) {
                out.kind = HeSidebarActionKind::OpenOverlay;
                out.overlay = ui::InGameOverlay::StatisticsPanel;
                return out;
            }
            if (in_rect(rx, ry, 926, 366, 84, 66)) {
                out.kind = HeSidebarActionKind::OpenOptionsSettings;
                return out;
            }
            if (in_rect(rx, ry, 936, 455, 64, 55)) {
                out.kind = HeSidebarActionKind::ToggleActiveHelp;
                return out;
            }
            if (in_rect(rx, ry, 934, 533, 69, 61)) {
                out.kind = HeSidebarActionKind::OpenOverlay;
                out.overlay = ui::InGameOverlay::StatisticsPanel;
                return out;
            }
            if (in_rect(rx, ry, 927, 660, 92, 100)) {
                out.kind = HeSidebarActionKind::OpenExitMenu;
                return out;
            }
        } else if (subtab == 1 || subtab == 2) {
            constexpr int kRows = 6;
            const int max_scr = std::max(0, static_cast<int>(ui_state.saves.size()) - kRows);
            const int scr = std::clamp(menu_state.options_scroll, 0, max_scr);
            if (in_rect(rx, ry, 868, 303, 87, 20)) {
                menu_state.options_scroll = std::max(0, scr - 1);
                out.kind = HeSidebarActionKind::ScrollChanged;
                return out;
            }
            if (in_rect(rx, ry, 871, 494, 84, 25)) {
                menu_state.options_scroll = std::min(max_scr, scr + 1);
                out.kind = HeSidebarActionKind::ScrollChanged;
                return out;
            }
            for (int r = 0; r < kRows && scr + r < static_cast<int>(ui_state.saves.size()); ++r) {
                if (in_rect(rx, ry, 811, 331 + r * 26, 198, 26)) {
                    menu_state.selected_save_idx = scr + r;
                    menu_state.save_name_draft =
                        ui_state.saves[static_cast<std::size_t>(scr + r)].name;
                    menu_state.save_input_active = false;
                    out.kind = HeSidebarActionKind::SelectSaveRow;
                    out.int_arg = scr + r;
                    return out;
                }
            }
            if (subtab == 1 && in_rect(rx, ry, 916, 605, 94, 81) &&
                menu_state.selected_save_idx >= 0 &&
                menu_state.selected_save_idx < static_cast<int>(ui_state.saves.size())) {
                out.kind = HeSidebarActionKind::LoadSaveByIndex;
                out.int_arg = menu_state.selected_save_idx;
                return out;
            }
            if (subtab == 2) {
                if (in_rect(rx, ry, 785, 553, 239, 52)) {
                    menu_state.save_input_active = true;
                    out.kind = HeSidebarActionKind::FocusSaveInput;
                    return out;
                }
                menu_state.save_input_active = false;
                if (in_rect(rx, ry, 916, 608, 94, 83) && !menu_state.save_name_draft.empty()) {
                    out.kind = HeSidebarActionKind::SaveGameByName;
                    out.text_arg = menu_state.save_name_draft;
                    return out;
                }
                if (in_rect(rx, ry, 816, 616, 56, 69) && menu_state.selected_save_idx >= 0 &&
                    menu_state.selected_save_idx < static_cast<int>(ui_state.saves.size())) {
                    out.kind = HeSidebarActionKind::DeleteSaveByIndex;
                    out.int_arg = menu_state.selected_save_idx;
                    return out;
                }
            }
        } else if (subtab == 3) {
            constexpr int kRows = 6;
            const int n_tracks = static_cast<int>(ui_state.music_tracks.size());
            const int max_scr = std::max(0, n_tracks - kRows);
            const int scr = std::clamp(menu_state.options_scroll, 0, max_scr);
            if (in_rect(rx, ry, 868, 303, 87, 20)) {
                menu_state.options_scroll = std::max(0, scr - 1);
                out.kind = HeSidebarActionKind::ScrollChanged;
                return out;
            }
            if (in_rect(rx, ry, 871, 494, 84, 25)) {
                menu_state.options_scroll = std::min(max_scr, scr + 1);
                out.kind = HeSidebarActionKind::ScrollChanged;
                return out;
            }
            for (int r = 0; r < kRows && scr + r < n_tracks; ++r) {
                if (in_rect(rx, ry, 806, 322 + r * 28, 210, 28)) {
                    out.kind = HeSidebarActionKind::ToggleMusicTrack;
                    out.int_arg = scr + r;
                    return out;
                }
            }
            if (in_rect(rx, ry, 801, 582, 24, 35)) {
                out.kind = HeSidebarActionKind::SetMusicVolume;
                out.float_arg = std::max(0.0f, ui_state.audio.music - 0.10f);
                return out;
            }
            if (in_rect(rx, ry, 984, 582, 24, 35)) {
                out.kind = HeSidebarActionKind::SetMusicVolume;
                out.float_arg = std::min(1.0f, ui_state.audio.music + 0.10f);
                return out;
            }
            if (in_rect(rx, ry, 825, 585, 159, 32)) {
                menu_state.music_slider_dragging = true;
                out.kind = HeSidebarActionKind::SetMusicVolume;
                out.float_arg = static_cast<float>(std::clamp((rx - 827.0) / 155.0, 0.0, 1.0));
                return out;
            }
            if (in_rect(rx, ry, 954, 635, 51, 55)) {
                out.kind = HeSidebarActionKind::NextMusicTrack;
                return out;
            }
        } else if (subtab == 4) {
            for (int i = 0; i < 11; ++i) {
                if (in_rect(rx, ry, 806, 322 + i * 28, 210, 28)) {
                    out.kind = HeSidebarActionKind::ToggleSpeechCategory;
                    out.int_arg = i;
                    return out;
                }
            }
            if (in_rect(rx, ry, 801, 652, 24, 35)) {
                out.kind = HeSidebarActionKind::SetSpeechVolume;
                out.float_arg = std::max(0.0f, ui_state.audio.speech - 0.10f);
                return out;
            }
            if (in_rect(rx, ry, 984, 652, 24, 35)) {
                out.kind = HeSidebarActionKind::SetSpeechVolume;
                out.float_arg = std::min(1.0f, ui_state.audio.speech + 0.10f);
                return out;
            }
            if (in_rect(rx, ry, 825, 655, 159, 32)) {
                menu_state.speech_slider_dragging = true;
                out.kind = HeSidebarActionKind::SetSpeechVolume;
                out.float_arg = static_cast<float>(std::clamp((rx - 827.0) / 155.0, 0.0, 1.0));
                return out;
            }
        }
    }
    return out;
}

std::optional<std::string> hover_he_sidebar_view(const std::string& view_name, int subtab,
                                                 bool collapsed, const ui::GameHudView&,
                                                 const ui::UiState& ui_state, double rx,
                                                 double ry) {
    if (collapsed) {
        return std::nullopt;
    }
    const bool de = ui::is_german();
    if (view_name == "player" && subtab == 0) {
        static constexpr std::array<int, 7> kPRowY = {319, 349, 379, 409, 439, 469, 530};
        static constexpr const char* kPRowEn[7] = {
            "Total empire population across all own settlements",
            "Total market stall sales income (gold/min)",
            "Total civil building upkeep expense (gold/min)",
            "Empire trade purchases outflow (7-min rolling avg, gold/min)",
            "Empire trade sales revenue (7-min rolling avg, gold/min)",
            "Total military, ship & unit upkeep expense (gold/min)",
            "Net empire balance (gold/min)"};
        static constexpr const char* kPRowDe[7] = {
            "Gesamtbev\xC3\xB6lkerung aller eigenen Siedlungen",
            "Gesamteinnahmen durch Marktverk\xC3\xA4ufe (Gold/Min)",
            "Unterhalt aller zivilen Geb\xC3\xA4ude (Gold/Min)",
            "Ausgaben f\xC3\xBCr Wareneinkauf (7-Min-Schnitt, Gold/Min)",
            "Einnahmen aus Warenverkauf (7-Min-Schnitt, Gold/Min)",
            "Unterhalt f\xC3\xBCr Milit\xC3\xA4r, Schiffe & Truppen (Gold/Min)",
            "Netto-Bilanz deines Reichs (Gold/Min)"};
        for (std::size_t r = 0; r < 7; ++r) {
            if (in_rect(rx, ry, 782, kPRowY[r] - 6, 234, 26)) {
                return std::string(de ? kPRowDe[r] : kPRowEn[r]);
            }
        }
    }
    if (view_name == "options") {
        if (subtab == 0) {
            if (in_rect(rx, ry, 793, 348, 94, 82)) {
                return de ? "Spieler Statistik (F2)" : "Player Statistics (F2)";
            }
            if (in_rect(rx, ry, 926, 366, 84, 66)) {
                return de ? "Optionen (Grafik & Einstellungen)" : "Options (Graphics & Settings)";
            }
            if (in_rect(rx, ry, 936, 455, 64, 55)) {
                return ui_state.active_help
                           ? (de ? "Aktive Hilfe ein" : "Active Help On")
                           : (de ? "Aktive Hilfe aus" : "Active Help Off");
            }
            if (in_rect(rx, ry, 934, 533, 69, 61)) {
                return de ? "Bewertung & Bilanz" : "Rating & Balance";
            }
            if (in_rect(rx, ry, 927, 660, 92, 100)) {
                return de ? "Beenden (Esc)" : "Exit / In-Game Menu (Esc)";
            }
        } else if (subtab == 1 && in_rect(rx, ry, 916, 605, 94, 81)) {
            return de ? "Ausgew\xC3\xA4hlten Spielstand laden" : "Load selected savegame";
        } else if (subtab == 2) {
            if (in_rect(rx, ry, 916, 608, 94, 83)) {
                return de ? "Spiel speichern" : "Save game";
            }
            if (in_rect(rx, ry, 816, 616, 56, 69)) {
                return de ? "Spielstand l\xC3\xB6schen" : "Delete saved game";
            }
        } else if (subtab == 3 && in_rect(rx, ry, 954, 635, 51, 55)) {
            return de ? "N\xC3\xA4""chstes Musikst\xC3\xBC""ck abspielen" : "Play next music track";
        }
    }
    return std::nullopt;
}

bool drag_he_sidebar_slider(const std::string& view_name, int subtab,
                            const HeSidebarMenuState& menu_state, double rx, float& out_volume) {
    if (view_name != "options") {
        return false;
    }
    if (subtab == 3 && menu_state.music_slider_dragging) {
        out_volume = static_cast<float>(std::clamp((rx - 827.0) / 155.0, 0.0, 1.0));
        return true;
    }
    if (subtab == 4 && menu_state.speech_slider_dragging) {
        out_volume = static_cast<float>(std::clamp((rx - 827.0) / 155.0, 0.0, 1.0));
        return true;
    }
    return false;
}

bool scroll_he_panel_wheel(const std::string& view_name, int subtab, bool collapsed,
                           bool construction_open, bool info_view_open,
                           const ui::GameHudView& game_hud, const ui::UiState& ui_state,
                           HeSelectionState& sel_state, HeSidebarMenuState& menu_state,
                           int wheel_y) {
    if (collapsed || wheel_y == 0) {
        return false;
    }
    const int step = wheel_y > 0 ? -1 : 1; // wheel up -> scroll toward top (index 0)
    const auto mode = resolve_panel_mode(game_hud, construction_open, info_view_open);
    if (mode == ActivePanelMode::Ship && game_hud.selected_ship && game_hud.selected_ship->is_own) {
        const int tab = std::clamp(sel_state.ship_subtab, 0, 7);
        if (tab == 3 && game_hud.selected_ship->nearby_kontor.has_value()) {
            const auto& cat_goods =
                warehouse_category_goods(4 + std::clamp(sel_state.ship_trade_cat, 0, 3));
            const std::size_t per_page = game_hud.selected_ship->holds.size() > 4u ? 8u : 12u;
            const int max_p = std::max(0, static_cast<int>((cat_goods.size() + per_page - 1u) / per_page) - 1);
            const int next = std::clamp(sel_state.ship_trade_page + step, 0, max_p);
            if (next != sel_state.ship_trade_page) {
                sel_state.ship_trade_page = next;
                return true;
            }
            return false;
        }
        if (tab == 5) {
            constexpr std::size_t kPerPage = 12u;
            const int max_p = std::max(0, static_cast<int>((game_hud.own_ships.size() + kPerPage - 1u) / kPerPage) - 1);
            const int next = std::clamp(sel_state.ship_list_page + step, 0, max_p);
            if (next != sel_state.ship_list_page) {
                sel_state.ship_list_page = next;
                return true;
            }
            return false;
        }
        return false;
    }
    if (mode == ActivePanelMode::CityKontor) {
        const int tab = std::clamp(sel_state.city_subtab, 0, 7);
        if (tab == 1) {
            constexpr std::size_t kPerPage = 12u;
            const int max_p = std::max(0, static_cast<int>((game_hud.own_cities.size() + kPerPage - 1u) / kPerPage) - 1);
            const int next = std::clamp(sel_state.city_list_page + step, 0, max_p);
            if (next != sel_state.city_list_page) {
                sel_state.city_list_page = next;
                return true;
            }
            return false;
        }
        if ((tab == 2 || tab == 3) && sel_state.trade_draft.active &&
            sel_state.trade_draft.picking_good) {
            const auto& cat_goods =
                warehouse_category_goods(4 + std::clamp(sel_state.trade_draft.pick_cat, 0, 3));
            constexpr std::size_t kPerPage = 12u;
            const int max_p = std::max(0, static_cast<int>((cat_goods.size() + kPerPage - 1u) / kPerPage) - 1);
            const int next = std::clamp(sel_state.trade_draft.pick_page + step, 0, max_p);
            if (next != sel_state.trade_draft.pick_page) {
                sel_state.trade_draft.pick_page = next;
                return true;
            }
            return false;
        }
        return false;
    }
    if (mode == ActivePanelMode::Building && game_hud.selected_building &&
        game_hud.selected_building->is_own && game_hud.selected_building->is_castle) {
        const int next = std::clamp(sel_state.fortress_page + step, 0, kFortressPages - 1);
        if (next != sel_state.fortress_page) {
            sel_state.fortress_page = next;
            return true;
        }
        return false;
    }
    if (mode != ActivePanelMode::None) {
        return false;
    }
    if (view_name == "player") {
        int max_scr = 0;
        if (subtab == 1) {
            max_scr = std::max(0, static_cast<int>(game_hud.diplomacy.size()) - 6);
        } else if (subtab == 2) {
            max_scr = std::max(0, static_cast<int>(game_hud.own_cities.size()) - 14);
        } else if (subtab == 3) {
            max_scr = std::max(0, static_cast<int>(game_hud.own_ships.size()) - 14);
        } else {
            return false;
        }
        const int next = std::clamp(menu_state.planner_scroll + step, 0, max_scr);
        if (next != menu_state.planner_scroll) {
            menu_state.planner_scroll = next;
            return true;
        }
        return false;
    }
    if (view_name == "options") {
        int max_scr = 0;
        if (subtab == 1) {
            max_scr = std::max(0, static_cast<int>(ui_state.saves.size()) - 7);
        } else if (subtab == 2) {
            max_scr = std::max(0, static_cast<int>(ui_state.saves.size()) - 5);
        } else if (subtab == 3) {
            max_scr = std::max(0, static_cast<int>(ui_state.music_tracks.size()) - 6);
        } else {
            return false;
        }
        const int next = std::clamp(menu_state.options_scroll + step, 0, max_scr);
        if (next != menu_state.options_scroll) {
            menu_state.options_scroll = next;
            return true;
        }
        return false;
    }
    return false;
}

} // namespace anno::app
