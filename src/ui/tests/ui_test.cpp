#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <anno/sim/types.hpp>
#include <anno/ui/screens.hpp>
#include <anno/ui/version.hpp>
#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <fstream>

using namespace anno::ui;

namespace {

std::size_t count_non_transparent(const anno::assets::Rgba& img) {
    std::size_t n = 0;
    for (std::size_t i = 3; i < img.pixels.size(); i += 4) {
        if (img.pixels[i] != 0) {
            ++n;
        }
    }
    return n;
}

} // namespace

TEST_CASE("ui: HE notification rows include every drawn pixel and exclude inactive panels") {
    for (const int width : {1280, 3840}) {
        anno::assets::Rgba target;
        target.width = static_cast<std::uint16_t>(width);
        target.height = 720;
        const auto stride = static_cast<std::size_t>(width) * 4;
        target.pixels.assign(stride * target.height, 0);
        UiState st;
        st.screen = AppScreen::InGame;
        st.use_he_hud = true;
        st.push_toast("Market ready", 100);
        st.push_toast("Shortage", 150, true);
        const auto shown = render_and_handle_ui(target, st, {}, {}, {}, 200);
        REQUIRE(shown.changed_rows);
        const auto [first, end] = *shown.changed_rows;
        REQUIRE(first < end);
        REQUIRE(end < target.height);
        CHECK(count_non_transparent(target) > 0);
        const auto clear = [](std::uint8_t v) { return v == 0; };
        CHECK(std::all_of(target.pixels.data(), target.pixels.data() + stride * first, clear));
        CHECK(std::all_of(target.pixels.data() + stride * end,
                          target.pixels.data() + target.pixels.size(), clear));
        const auto expired = render_and_handle_ui(target, st, {}, {}, {}, 6000);
        REQUIRE(expired.changed_rows);
        CHECK(expired.changed_rows->first == expired.changed_rows->second);
        MpHudView mp;
        mp.active = true;
        CHECK_FALSE(render_and_handle_ui(target, st, {}, mp, {}, 6001).changed_rows);
        st.overlay = InGameOverlay::InGameMenu;
        CHECK_FALSE(render_and_handle_ui(target, st, {}, {}, {}, 6002).changed_rows);
    }
}

TEST_CASE("ui: city and ship labels have the same glyphs in game data and UTF-8") {
    const std::string cp = "At Kr\xE4uzberg \xC4\xD6\xDC\xE4\xF6\xFC\xDF";
    const std::string utf = "At Kräuzberg ÄÖÜäöüß";
    CHECK(font_bytes(utf) == cp);
    CHECK(font_bytes(cp) == cp);
    CHECK(font_bytes("Kräuzberg", 3) == "Kr\xE4");
    CHECK(font_bytes("“Köln” – 2€") == "\x93K\xF6ln\x94 \x96 2\x80");
    CHECK(UiCanvas::measure_text(utf) == UiCanvas::measure_text(cp));
    CHECK(UiCanvas::measure_text(utf, 2) == static_cast<int>(cp.size()) * 16);

    auto label = [](std::string_view text) {
        anno::assets::Rgba image;
        image.width = 192;
        image.height = 14;
        image.pixels.assign(192 * 14 * 4, 0);
        UiCanvas(image).draw_text(0, 0, text, theme::kInk);
        return image;
    };
    CHECK(label(utf).pixels == label(cp).pixels);
    for (const char* glyph : {"Ä", "Ö", "Ü", "ä", "ö", "ü", "ß"}) {
        CHECK(count_non_transparent(label(glyph)) > 8u);
    }
    CHECK(label("ä").pixels != label("a").pixels);
    CHECK(label("ü").pixels != label("ö").pixels);
}

TEST_CASE("ui: moving a Kontor by its title moves hit testing and keeps the close button reachable") {
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(1280 * 720 * 4, 0);
    UiState st;
    st.screen = AppScreen::InGame;
    st.use_he_hud = true;
    st.overlay = InGameOverlay::KontorPanel;
    auto frame = [&](int x, int y, bool held, bool pressed = false) {
        UiInput in;
        in.mouse_x = x;
        in.mouse_y = y;
        in.mouse_down = held;
        in.mouse_clicked = pressed;
        return render_and_handle_ui(target, st, {}, {}, in, 10);
    };
    const Rect kp0 = kontor_panel_default_rect(1280, 720, true, 1.0f);
    const int gx = kp0.x + 100;
    const int gy = kp0.y + 16;
    CHECK(frame(gx, gy, true, true).captures_mouse);
    CHECK(frame(756, 86, true).captures_mouse);
    CHECK(frame(756, 86, false).captures_mouse);
    CHECK_FALSE(frame(gx, gy, false).captures_mouse);
    CHECK(frame(756, 86, false).captures_mouse);
    CHECK(frame(756, 86, true, true).captures_mouse);
    CHECK(frame(1600, 900, true).captures_mouse);
    CHECK(frame(1600, 900, false).captures_mouse);
    CHECK_FALSE(frame(620, 84, false).captures_mouse);
    // At the clamped bottom-right corner the top edge is y = 720 - 616.
    CHECK(frame(1262, 120, true, true).captures_mouse);
    CHECK(st.overlay == InGameOverlay::None);
    CHECK(st.dragging_panel == InGameOverlay::None);
    CHECK_FALSE(frame(1262, 120, false).captures_mouse);

    st.overlay = InGameOverlay::InGameMenu;
    CHECK(frame(350, 96, true, true).captures_keyboard);
    CHECK(frame(470, 132, true).captures_mouse);
    CHECK(frame(470, 132, false).captures_keyboard);
    const auto menu = st.panel_positions[static_cast<std::size_t>(InGameOverlay::InGameMenu)];
    REQUIRE(menu);
    CHECK(menu->x == 340);
    CHECK(menu->y == 116);
}

TEST_CASE("ui: all OPEN1503 screens and in-game menu tabs render cleanly and dispatch actions") {
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(static_cast<std::size_t>(target.width) * target.height * 4, 0);

    UiState st;
    GameHudView game;
    game.edition_label = "Anno 1503 - History Edition";
    game.gold = 42500;
    game.total_population = 128;
    game.game_seconds = 754;
    game.fps = 144.0;
    game.gpu_active = true;
    game.enhanced_water_active = true;
    CityHudInfo c0;
    c0.ref = anno::sim::CityRef{anno::sim::IslandId{1}, anno::sim::CityNo{1}};
    c0.name = "New Amsterdam";
    c0.population = 128;
    c0.capacity_tons = 100;
    c0.sales = 640;
    c0.upkeep = 310;
    c0.goods = {
        {42, "Wood", 45, 0, 20, 35},
        {41, "Tools", 18, 20, 0, 90},
        {12, "Food", 32, 0, 0, 40},
    };
    game.own_cities.push_back(c0);
    DiplomacyPlayerRow d1;
    d1.id = anno::sim::PlayerId{2};
    d1.name = "Lord Northburgh";
    d1.colour = 1;
    game.diplomacy.push_back(d1);

    ShipHudInfo sh;
    sh.id = anno::sim::FigureId{1};
    sh.kind = 1503;
    sh.label = "Flagship Santa Maria";
    sh.owner = anno::sim::PlayerId{1};
    sh.is_own = true;
    sh.hp = 72;
    sh.max_hp = 100;
    sh.can_found = true;
    sh.holds = {{0, 42, "Wood", 40}, {1, 41, "Tools", 25}};
    game.selected_ship = sh;

    MpHudView mp;
    mp.active = true;
    mp.is_host = true;
    mp.phase = anno::net::SessionPhase::Lobby;
    mp.local_endpoint_text = "192.168.1.10:15030";
    anno::net::LobbySeat s0;
    s0.seat_index = 0;
    s0.kind = anno::net::SeatKind::Human;
    s0.name = "Governor";
    s0.connected = true;
    s0.ready = true;
    anno::net::LobbySeat s1;
    s1.seat_index = 1;
    s1.kind = anno::net::SeatKind::Ai;
    s1.name = "AI Opponent";
    s1.colour = 1;
    mp.seats = {s0, s1};
    mp.chat_log.push_back({100, 0, "Governor", "Welcome to OPEN1503!"});

    UiInput idle;

    // 1. Main Menu
    st.screen = AppScreen::MainMenu;
    auto r = render_and_handle_ui(target, st, game, mp, idle, 1000);
    CHECK(r.any_drawn);
    CHECK(r.captures_mouse);
    CHECK(count_non_transparent(target) == static_cast<std::size_t>(target.width) * target.height);

    // 2. Singleplayer Setup + click Start button
    st.screen = AppScreen::SingleplayerSetup;
    r = render_and_handle_ui(target, st, game, mp, idle, 1100);
    CHECK(r.any_drawn);

    // 3. Scenario Browser
    st.screen = AppScreen::ScenarioBrowser;
    r = render_and_handle_ui(target, st, game, mp, idle, 1200);
    CHECK(r.any_drawn);

    // 4. Multiplayer Home
    st.screen = AppScreen::MultiplayerHome;
    r = render_and_handle_ui(target, st, game, mp, idle, 1300);
    CHECK(r.any_drawn);

    // 5. Multiplayer Lobby
    st.screen = AppScreen::MultiplayerLobby;
    r = render_and_handle_ui(target, st, game, mp, idle, 1400);
    CHECK(r.any_drawn);

    // 6. In-Game HUD + Ship Panel (click outside toolbar/panel -> does NOT capture map clicks!)
    st.screen = AppScreen::InGame;
    st.overlay = InGameOverlay::None;
    UiInput map_click;
    map_click.mouse_x = 900;
    map_click.mouse_y = 300;
    map_click.mouse_clicked = true;
    r = render_and_handle_ui(target, st, game, mp, map_click, 1500);
    CHECK(r.any_drawn);
    CHECK(!r.captures_mouse);

    // Clicking "Menu" button on top-left toolbar opens the brand-new In-Game Menu!
    UiInput menu_click;
    menu_click.mouse_x = 40;
    menu_click.mouse_y = 22;
    menu_click.mouse_clicked = true;
    r = render_and_handle_ui(target, st, game, mp, menu_click, 1600);
    CHECK(r.captures_mouse);
    CHECK(st.overlay == InGameOverlay::InGameMenu);

    // Render all 6 tabs of the Brand-New In-Game Menu
    for (int t = 0; t < 6; ++t) {
        st.menu_tab = static_cast<InGameMenuTab>(t);
        r = render_and_handle_ui(target, st, game, mp, idle,
                                 1700u + static_cast<std::uint64_t>(t) * 50u);
        CHECK(r.any_drawn);
        CHECK(r.captures_mouse);
    }

    // Kontor, Diplomacy, Statistics overlays
    for (auto ov : {InGameOverlay::KontorPanel, InGameOverlay::DiplomacyPanel,
                    InGameOverlay::StatisticsPanel}) {
        st.overlay = ov;
        r = render_and_handle_ui(target, st, game, mp, idle, 2000);
        CHECK(r.any_drawn);
    }

    // 7. Construction Drawer, Minimap Pan & Building Inspector interactions
    st.screen = AppScreen::InGame;
    st.overlay = InGameOverlay::None;
    st.build_drawer_open = true;
    game.build_catalog = {
        {anno::sim::TypeId{501}, 0, "Pioneer house", true, false, 0, 0, 3, 0, 0, 0, 2, 2, 0, {}},
        {anno::sim::TypeId{1301}, 0, "Small market", true, false, 250, 3, 7, 0, 0, 10, 3, 3, 18, {}},
        {anno::sim::TypeId{2520}, 1, "Dirt road", true, true, 5, 0, 0, 0, 0, 0, 1, 1, 0, {}},
    };
    game.minimap.world_w = 512;
    game.minimap.world_h = 512;
    game.minimap.islands.push_back({100, 100, 96, 96, 2, std::uint8_t{0}});
    game.selected_ship.reset();
    BuildingHudInfo bi;
    bi.id = anno::sim::BuildingId{42};
    bi.city = c0.ref;
    bi.type = anno::sim::TypeId{1022};
    bi.name = "Toolmaker's shop";
    bi.category_label = "Craft / Workshop";
    bi.is_own = true;
    bi.has_production = true;
    bi.toggle_goods = 41;
    bi.input_summary = "Iron (1 t), Wood (2 t)";
    bi.output_summary = "Tools (0 t)";
    game.selected_building = bi;

    // Click inside top-right minimap -> emits ActMinimapPan & captures mouse
    UiInput mm_click;
    mm_click.mouse_x = 1280 - 110;
    mm_click.mouse_y = 70;
    mm_click.mouse_clicked = true;
    r = render_and_handle_ui(target, st, game, mp, mm_click, 2100);
    CHECK(r.captures_mouse);
    bool got_pan = false;
    for (const auto& a : r.actions) {
        if (std::holds_alternative<ActMinimapPan>(a)) {
            got_pan = true;
        }
    }
    CHECK(got_pan);

    // Click first row of Construction Drawer -> emits ActArmBuild{501}
    UiInput build_click;
    build_click.mouse_x = 1280 - 120;
    build_click.mouse_y = 335;
    build_click.mouse_clicked = true;
    r = render_and_handle_ui(target, st, game, mp, build_click, 2200);
    CHECK(r.captures_mouse);
    bool got_arm = false;
    for (const auto& a : r.actions) {
        if (const auto* ab = std::get_if<ActArmBuild>(&a); ab != nullptr && ab->type.v == 501u) {
            got_arm = true;
        }
    }
    CHECK(got_arm);

    // XRGB compositor sanity check
    std::vector<std::uint32_t> xrgb(static_cast<std::size_t>(target.width) * target.height, 0);
    composite_rgba_over_xrgb(target, xrgb.data(), static_cast<int>(target.width),
                             static_cast<int>(target.height));
    std::size_t lit = 0;
    for (std::uint32_t px : xrgb) {
        if (px != 0) {
            ++lit;
        }
    }
    CHECK(lit > 10000);
}

TEST_CASE("ui: 2h-4h gaps - 1/5/10/50t ship cargo, multi-colony ledger, trade controls, house & inn") {
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(static_cast<std::size_t>(target.width) * target.height * 4, 0);

    UiState st;
    st.screen = AppScreen::InGame;
    st.overlay = InGameOverlay::None;

    GameHudView game;
    CityHudInfo c0;
    c0.ref = anno::sim::CityRef{anno::sim::IslandId{1}, anno::sim::CityNo{1}};
    c0.name = "Plantau";
    c0.population = 210;
    c0.sales = 189;
    c0.trade_sales = 140;
    c0.trade_purchases = 40;
    c0.civil_cost = 250;
    c0.military_cost = 60;
    c0.upkeep = 310;
    c0.goods = {
        {31, "Spices", 35, 0, 0, 55, 0, 0, anno::sim::kAppendIndex, anno::sim::kAppendIndex},
        {30, "Tobacco", 22, 20, 0, 55, 45, 0, 0u, anno::sim::kAppendIndex},
    };
    CityHudInfo c1 = c0;
    c1.ref = anno::sim::CityRef{anno::sim::IslandId{2}, anno::sim::CityNo{1}};
    c1.name = "Goldenstadt";
    c1.population = 84;
    game.own_cities = {c0, c1};

    // 1. G1: Docked ship 5t transfer selector + Load Spices -> LoadCmd{goods=31, tons=5}
    ShipHudInfo sh;
    sh.id = anno::sim::FigureId{7};
    sh.kind = 1503;
    sh.label = "Trading Vessel";
    sh.owner = anno::sim::PlayerId{1};
    sh.is_own = true;
    sh.nearby_kontor = anno::sim::BuildingId{99};
    sh.nearby_city_name = "Plantau";
    sh.nearby_city_goods = c0.goods;
    sh.holds = {{0, 31, "Spices", 12}};
    game.selected_ship = sh;

    MpHudView mp;
    // Ship panel top is 720 - 348 = 372; Qty row is y = 372 + 40 + 22 + 28 = 462; [5t] is x = 30 + 36 + 40 = 106
    UiInput click_5t;
    click_5t.mouse_x = 120;
    click_5t.mouse_y = 472;
    click_5t.mouse_clicked = true;
    auto r = render_and_handle_ui(target, st, game, mp, click_5t, 3000);
    CHECK(r.captures_mouse);
    CHECK(st.ship_transfer_tons == 5u);

    // Click first stocked good ("+Spices 35") at y = 462 + 26 = 488, x = 30 + 28 = 58..158
    UiInput click_load;
    click_load.mouse_x = 100;
    click_load.mouse_y = 498;
    click_load.mouse_clicked = true;
    r = render_and_handle_ui(target, st, game, mp, click_load, 3050);
    bool got_load_5t = false;
    for (const auto& act : r.actions) {
        if (const auto* sc = std::get_if<ActSimCommand>(&act)) {
            if (const auto* lc = std::get_if<anno::sim::LoadCmd>(&sc->body)) {
                if (lc->goods == 31u && lc->tons == 5u && lc->warehouse.v == 99u) {
                    got_load_5t = true;
                }
            }
        }
    }
    CHECK(got_load_5t);

    // 2. G2 + G3: Kontor panel multi-colony switcher + per-good custom trade 35t @ 55g + Clear
    st.overlay = InGameOverlay::KontorPanel;
    st.kontor_trade_tons = 35u;
    st.kontor_good_price[31u] = 55u;
    const Rect kp_g2 = kontor_panel_default_rect(static_cast<int>(target.width),
                                                 static_cast<int>(target.height), st.use_he_hud,
                                                 st.graphics.ui_scale);
    // Click second colony tab ("2:Goldenstad") at y = kp.y + 40, x = kp.x + 14 + 244
    UiInput click_col2;
    click_col2.mouse_x = kp_g2.x + 284;
    click_col2.mouse_y = kp_g2.y + 50;
    click_col2.mouse_clicked = true;
    r = render_and_handle_ui(target, st, game, mp, click_col2, 3100);
    CHECK(st.selected_city_idx == 1u);
    bool got_jump = false;
    for (const auto& act : r.actions) {
        if (const auto* jc = std::get_if<ActJumpToCity>(&act); jc && jc->city_idx == 1u) {
            got_jump = true;
        }
    }
    CHECK(got_jump);

    // Click Buy on row 0 (Spices) -> SetTradeSlotCmd with 35*256 and per-good price 55
    // Row 0 y: kp.y + 40 + 26 + 18 + 20 + 28 + 16 + 23 + 24 + 28 + 6 + 26 + 16 = kp.y + 271; Buy x = kp.x + 14 + 340
    UiInput click_buy;
    click_buy.mouse_x = kp_g2.x + 379;
    click_buy.mouse_y = kp_g2.y + 281;
    click_buy.mouse_clicked = true;
    r = render_and_handle_ui(target, st, game, mp, click_buy, 3150);
    bool got_buy = false;
    for (const auto& act : r.actions) {
        if (const auto* sc = std::get_if<ActSimCommand>(&act)) {
            if (const auto* ts = std::get_if<anno::sim::SetTradeSlotCmd>(&sc->body)) {
                if (ts->list == 0u && ts->goods == 31u && ts->amount_88 == 35u * anno::sim::kTon &&
                    ts->price == 55u) {
                    got_buy = true;
                }
            }
        }
    }
    CHECK(got_buy);

    // At the market's slot limit, block new orders and retain edits/clears of existing slots.
    game.own_cities[1].buy_slots_full = true;
    r = render_and_handle_ui(target, st, game, mp, click_buy, 3160);
    for (const auto& act : r.actions) {
        CHECK_FALSE(std::holds_alternative<ActSimCommand>(act));
    }
    click_buy.mouse_y += 25;
    r = render_and_handle_ui(target, st, game, mp, click_buy, 3170);
    bool got_edit = false;
    for (const auto& act : r.actions) {
        if (const auto* sc = std::get_if<ActSimCommand>(&act)) {
            if (const auto* ts = std::get_if<anno::sim::SetTradeSlotCmd>(&sc->body)) {
                got_edit = ts->list == 0u && ts->index == 0u && ts->goods == 30u;
            }
        }
    }
    CHECK(got_edit);

    // Click Clear on row 1 (Tobacco, which has active buy_slot = 0) at y = kp.y + 296, x = kp.x + 14 + 484
    UiInput click_clr;
    click_clr.mouse_x = kp_g2.x + 524;
    click_clr.mouse_y = kp_g2.y + 306;
    click_clr.mouse_clicked = true;
    r = render_and_handle_ui(target, st, game, mp, click_clr, 3200);
    bool got_clear = false;
    for (const auto& act : r.actions) {
        if (const auto* sc = std::get_if<ActSimCommand>(&act)) {
            if (const auto* ts = std::get_if<anno::sim::SetTradeSlotCmd>(&sc->body)) {
                if (ts->list == 0u && ts->index == 0u && ts->goods == 0u) {
                    got_clear = true;
                }
            }
        }
    }
    CHECK(got_clear);

    // 3. G4: Live House per-need bars + Tavern (Inn) inspector render cleanly
    st.overlay = InGameOverlay::None;
    game.selected_ship.reset();
    BuildingHudInfo house;
    house.id = anno::sim::BuildingId{50};
    house.city = c0.ref;
    house.name = "Settler house";
    house.category_label = "Residence";
    house.is_own = true;
    house.is_house = true;
    house.tier = 1;
    house.residents = 15;
    house.max_residents = 15;
    house.tier_total_residents = 162;
    house.mood_label = "Happy";
    house.need_bars = {{"Food", 96, true}, {"Cloth", 82, true}, {"Alcohol", 64, true},
                       {"Chapel", 100, true}};
    game.selected_building = house;
    r = render_and_handle_ui(target, st, game, mp, {}, 3250);
    CHECK(r.any_drawn);

    BuildingHudInfo inn;
    inn.id = anno::sim::BuildingId{51};
    inn.city = c0.ref;
    inn.name = "Tavern";
    inn.category_label = "Tavern";
    inn.is_own = true;
    inn.is_inn = true;
    inn.inn_alcohol_x10 = 45;
    inn.inn_sales_revenue = 60;
    inn.upkeep = 20;
    game.selected_building = inn;
    r = render_and_handle_ui(target, st, game, mp, {}, 3300);
    CHECK(r.any_drawn);
}

TEST_CASE("ui: 4h-6h gaps - multi-stop trade route editor, research tree, shipyard & chronicle") {
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(static_cast<std::size_t>(target.width) * target.height * 4, 0);

    UiState st;
    st.screen = AppScreen::InGame;
    st.push_toast("Shortage of Spices in Plantau!", 1000, true, 5000, 14500);

    GameHudView game;
    game.gold = 25000;
    game.active_knowledge = 800;
    game.active_knowledge_cap = 1200;
    game.has_school = true;
    game.has_university = true;
    game.active_shortages = {"Spices", "Tobacco"};
    game.research_items = {
        {49u, 3u, "Well (Fire Prevention)", 500u, 100u, 0u, "", false, true, true, false, 0, false},
        {51u, 3u, "Fire Brigade", 500u, 100u, 49u, "Well (Fire Prevention)", false, true, false,
         false, 0, true},
    };
    game.researched_count = 1u;

    CityHudInfo c0;
    c0.ref = anno::sim::CityRef{anno::sim::IslandId{1}, anno::sim::CityNo{1}};
    c0.name = "Plantau";
    c0.kontor_id = anno::sim::BuildingId{101};
    CityHudInfo c1;
    c1.ref = anno::sim::CityRef{anno::sim::IslandId{2}, anno::sim::CityNo{1}};
    c1.name = "Goldenstadt";
    c1.kontor_id = anno::sim::BuildingId{202};
    game.own_cities = {c0, c1};

    ShipHudInfo sh;
    sh.id = anno::sim::FigureId{7};
    sh.kind = 1503;
    sh.label = "Trading Vessel";
    sh.owner = anno::sim::PlayerId{1};
    sh.is_own = true;
    game.selected_ship = sh;

    MpHudView mp;

    // 1. H1: Trade Route Editor drafts 2 clean empty stops (no hardcoded 15t Spices) and emits
    // AssignFreightRouteCmd after adding a cargo order + clicking Apply.
    st.overlay = InGameOverlay::TradeRoutePanel;
    auto r = render_and_handle_ui(target, st, game, mp, {}, 4000);
    CHECK(r.any_drawn);
    CHECK(st.route_draft_stops.size() == 2u);
    CHECK(st.route_draft_stops[0].actions.empty());
    CHECK(st.route_draft_stops[1].actions.empty());
    // Add one Load order to Stop 1 so Apply & Start Route is enabled.
    st.route_draft_stops[0].actions.push_back(
        {anno::sim::FreightDirection::LoadTarget, 30u, 50u});
    // Panel is centered on 1280x720 (use_he_hud=false): px=320, py=66, pw=640, ph=588.
    // Apply button sits at x = 320 + 14 = 334 (w=206), y = 66 + 588 - 36 = 618 (h=26).
    UiInput apply_click;
    apply_click.mouse_x = 334 + 100;
    apply_click.mouse_y = 631;
    apply_click.mouse_clicked = true;
    r = render_and_handle_ui(target, st, game, mp, apply_click, 4050);
    bool got_assign = false;
    for (const auto& act : r.actions) {
        if (const auto* sc = std::get_if<ActSimCommand>(&act)) {
            if (const auto* ar = std::get_if<anno::sim::AssignFreightRouteCmd>(&sc->body)) {
                if (ar->ship.v == 7u && ar->stops.size() == 2u) {
                    got_assign = true;
                }
            }
        }
    }
    CHECK(got_assign);

    // 1b. Docked at own Kontor with leftover cargo: Unload All Now button emits UnloadCmd per hold.
    sh.nearby_kontor = anno::sim::BuildingId{10};
    sh.nearby_kontor_is_own = true;
    sh.holds = {ShipHoldRow{0u, 42u, "Wood", 10u}, ShipHoldRow{1u, 41u, "Tools", 15u}};
    game.selected_ship = sh;
    UiInput unload_click;
    unload_click.mouse_x = 334 + 216 + 70;
    unload_click.mouse_y = 631;
    unload_click.mouse_clicked = true;
    r = render_and_handle_ui(target, st, game, mp, unload_click, 4080);
    int unload_cmds = 0;
    for (const auto& act : r.actions) {
        if (const auto* sc = std::get_if<ActSimCommand>(&act)) {
            if (std::holds_alternative<anno::sim::UnloadCmd>(sc->body)) {
                ++unload_cmds;
            }
        }
    }
    CHECK(unload_cmds == 2);

    // 1c. Smart Auto-Fill emits ActSmartAutoFillRoute, and Resume Route auto-rebinds an upgraded
    // Kontor BuildingId on the same island instead of failing with NoBuildingAtTile.
    {
        UiInput af_click;
        af_click.mouse_x = 334 + 284 + 60;
        af_click.mouse_y = 66 + 42 + 20 + 12;
        af_click.mouse_clicked = true;
        const auto afr = render_and_handle_ui(target, st, game, mp, af_click, 4090);
        bool got_af = false;
        for (const auto& act : afr.actions) {
            if (const auto* af = std::get_if<ActSmartAutoFillRoute>(&act)) {
                got_af = (af->ship.v == 7u);
            }
        }
        CHECK(got_af);

        // Simulate a failed route whose Stop 1 references an old Kontor serial on Island 1 while
        // Island 1 now has Kontor BuildingId{101}.
        st.route_draft_ship.reset();
        sh.has_freight_route = true;
        sh.freight_failed = true;
        sh.freight_reject_reason = "Port missing";
        anno::sim::FreightStop dead0;
        dead0.warehouse = anno::sim::BuildingId{(std::uint64_t{1} << 32) | 99u};
        dead0.actions.push_back({anno::sim::FreightDirection::LoadTarget, 30u, 50u});
        anno::sim::FreightStop live1;
        live1.warehouse = anno::sim::BuildingId{202};
        live1.actions.push_back({anno::sim::FreightDirection::UnloadAmount, 30u, 50u});
        sh.route_stops = {dead0, live1};
        game.selected_ship = sh;
        UiInput res_btn;
        res_btn.mouse_x = 334 + 60;
        res_btn.mouse_y = 66 + 42 + 20 + 12;
        res_btn.mouse_clicked = true;
        const auto rr = render_and_handle_ui(target, st, game, mp, res_btn, 4095);
        bool got_rebind = false;
        for (const auto& act : rr.actions) {
            if (const auto* sc = std::get_if<ActSimCommand>(&act)) {
                if (const auto* ar = std::get_if<anno::sim::AssignFreightRouteCmd>(&sc->body)) {
                    got_rebind = (ar->stops.size() == 2u &&
                                  ar->stops[0].warehouse == anno::sim::BuildingId{101});
                }
            }
        }
        CHECK(got_rebind);
        sh.has_freight_route = false;
        sh.freight_failed = false;
        sh.freight_reject_reason.clear();
        sh.route_stops.clear();
        game.selected_ship = sh;
    }

    // 2. H2: Research Tree Panel renders branching decision tree & emits kWireResearch on node click
    st.overlay = InGameOverlay::ResearchPanel;
    st.research_category = 3u; // Civilian branch (49 Well -> 51 Fire Brigade)
    // Panel centered: 960x608 at (160, 56); Civilian col=0 row=0 card at (190, 194, 205, 92);
    // Research action button at bottom strip (196..389, 262..281).
    UiInput res_click;
    res_click.mouse_x = 292;
    res_click.mouse_y = 270;
    res_click.mouse_clicked = true;
    r = render_and_handle_ui(target, st, game, mp, res_click, 4100);
    CHECK(r.captures_mouse);
    bool got_research = false;
    for (const auto& act : r.actions) {
        if (const auto* sc = std::get_if<ActSimCommand>(&act)) {
            if (const auto* raw = std::get_if<anno::sim::LegacyRawCmd>(&sc->body)) {
                if (raw->type == anno::sim::kWireResearch && raw->payload.size() == 4) {
                    got_research = true;
                }
            }
        }
    }
    CHECK(got_research);

    // 2b. Clicking a locked research card emits an explicit error toast explaining why.
    {
        ResearchItemInfo locked;
        locked.id = 58u; // Courthouse (col 2, row 2)
        locked.category = 3u;
        locked.name = "Courthouse";
        locked.cost_knowledge = 30u;
        locked.cost_gold = 200u;
        locked.requires_university = true;
        locked.can_research = false;
        locked.blocker_reason = "Exceeds city Knowledge cap (30 needed, cap 25)";
        game.research_items.push_back(locked);
        st.toasts.clear();
        UiInput locked_click;
        locked_click.mouse_x = 190 + 2 * (205 + 26) + 80;
        locked_click.mouse_y = 194 + 2 * (92 + 24) + 50;
        locked_click.mouse_clicked = true;
        (void)render_and_handle_ui(target, st, game, mp, locked_click, 4120);
        REQUIRE(!st.toasts.empty());
        CHECK(st.toasts.back().is_error);
        CHECK(st.toasts.back().text.find("Knowledge cap") != std::string::npos);
    }

    // 2c. Trade Route Editor rotates cycle to start at docked loading stop instead of sailing empty.
    {
        st.overlay = InGameOverlay::TradeRoutePanel;
        st.route_draft_ship.reset();
        sh.holds.clear(); // ship is empty
        sh.nearby_kontor = anno::sim::BuildingId{20}; // docked at Stop 2 (c1)
        sh.nearby_kontor_is_own = true;
        anno::sim::FreightStop st0;
        st0.warehouse = anno::sim::BuildingId{10};
        st0.actions.push_back({anno::sim::FreightDirection::UnloadAmount, 31u, 50u});
        anno::sim::FreightStop st1;
        st1.warehouse = anno::sim::BuildingId{20};
        st1.actions.push_back({anno::sim::FreightDirection::LoadTarget, 31u, 50u});
        sh.route_stops = {st0, st1};
        game.selected_ship = sh;
        UiInput rot_apply_click;
        rot_apply_click.mouse_x = 334 + 100;
        rot_apply_click.mouse_y = 631;
        rot_apply_click.mouse_clicked = true;
        const auto ar = render_and_handle_ui(target, st, game, mp, rot_apply_click, 4140);
        bool rotated_ok = false;
        for (const auto& act : ar.actions) {
            if (const auto* sc = std::get_if<ActSimCommand>(&act)) {
                if (const auto* fc = std::get_if<anno::sim::AssignFreightRouteCmd>(&sc->body)) {
                    REQUIRE(fc->stops.size() == 2u);
                    rotated_ok = (fc->stops[0].warehouse == anno::sim::BuildingId{20} &&
                                  fc->stops[1].warehouse == anno::sim::BuildingId{10});
                }
            }
        }
        CHECK(rotated_ok);
    }

    // 3. H3: Dedicated Shipyard Inspector emits kWireBuildShip directly
    st.overlay = InGameOverlay::None;
    game.selected_ship.reset();
    BuildingHudInfo sy;
    sy.id = anno::sim::BuildingId{88};
    sy.city = c0.ref;
    sy.type = anno::sim::TypeId{1304};
    sy.name = "Small shipyard";
    sy.category_label = "Harbor / Coastal";
    sy.is_own = true;
    sy.is_shipyard = true;
    game.selected_building = sy;
    // Building inspector: top = 720 - 274 = 446; ship button 0 at y = 446 + 40 + 20 + 22 = 528, x = 30..244
    UiInput ship_click;
    ship_click.mouse_x = 120;
    ship_click.mouse_y = 540;
    ship_click.mouse_clicked = true;
    r = render_and_handle_ui(target, st, game, mp, ship_click, 4150);
    bool got_build_ship = false;
    for (const auto& act : r.actions) {
        if (const auto* sc = std::get_if<ActSimCommand>(&act)) {
            if (const auto* raw = std::get_if<anno::sim::LegacyRawCmd>(&sc->body)) {
                if (raw->type == anno::sim::kWireBuildShip) {
                    got_build_ship = true;
                }
            }
        }
    }
    CHECK(got_build_ship);

    // The optional fourth row shares the Medium Trader's research unlock.
    ship_click.mouse_y = 622;
    const auto commissions_golondrina = [&] {
        const auto expected = anno::sim::make_build_ship_cmd({c0.ref, anno::sim::kGolondrinaKind});
        const auto result = render_and_handle_ui(target, st, game, mp, ship_click, 4160);
        for (const auto& action : result.actions) {
            if (const auto* cmd = std::get_if<ActSimCommand>(&action)) {
                if (const auto* raw = std::get_if<anno::sim::LegacyRawCmd>(&cmd->body);
                    raw && raw->type == anno::sim::kWireBuildShip &&
                    raw->payload == std::get<anno::sim::LegacyRawCmd>(expected).payload) {
                    return true;
                }
            }
        }
        return false;
    };
    game.selected_building->shipyard_ship_researched[1] = true;
    CHECK_FALSE(commissions_golondrina());
    game.allow_golondrina = true;
    CHECK(commissions_golondrina());
    game.selected_building->shipyard_ship_researched[1] = false;
    CHECK_FALSE(commissions_golondrina());

    // 4. H4: Chronicle Panel renders recorded alerts cleanly
    st.overlay = InGameOverlay::ChroniclePanel;
    r = render_and_handle_ui(target, st, game, mp, {}, 4200);
    CHECK(r.any_drawn);
    CHECK(r.captures_mouse);
    CHECK(!st.event_log.empty());
}

TEST_CASE("ui: 6h-8h gaps - warehouse upgrade, dual-line efficiency, house public split & shipyard repair") {
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(static_cast<std::size_t>(target.width) * target.height * 4, 0);

    UiState st;
    st.screen = AppScreen::InGame;
    GameHudView game;
    game.gold = 12000;

    CityHudInfo c0;
    c0.ref = anno::sim::CityRef{anno::sim::IslandId{1}, anno::sim::CityNo{1}};
    c0.name = "Plantau";
    c0.capacity_tons = 50;
    c0.has_fortress = true;
    c0.goods = {
        {41, "Tools", 10, 0, 0, 60, 0, 0, anno::sim::kAppendIndex, anno::sim::kAppendIndex},
        {42, "Wood", 46, 0, 0, 35, 0, 0, anno::sim::kAppendIndex, anno::sim::kAppendIndex},
    };
    game.own_cities = {c0};
    MpHudView mp;

    // 1. J2 + S-10/U-02: Kontor panel "+50t (350g,12w,5t)" emits kWireUpgradeWarehouse when
    // Enhanced & affordable, and disables cleanly when missing materials or in Parity play.
    st.overlay = InGameOverlay::KontorPanel;
    const Rect kp_j2 = kontor_panel_default_rect(static_cast<int>(target.width),
                                                 static_cast<int>(target.height), st.use_he_hud,
                                                 st.graphics.ui_scale);
    UiInput up_click;
    up_click.mouse_x = kp_j2.x + 404;
    up_click.mouse_y = kp_j2.y + 88;
    up_click.mouse_clicked = true;
    auto r = render_and_handle_ui(target, st, game, mp, up_click, 5000);
    bool got_upgrade = false;
    for (const auto& act : r.actions) {
        if (const auto* sc = std::get_if<ActSimCommand>(&act)) {
            if (const auto* raw = std::get_if<anno::sim::LegacyRawCmd>(&sc->body)) {
                if (raw->type == anno::sim::kWireUpgradeWarehouse && raw->payload.size() == 8) {
                    got_upgrade = true;
                }
            }
        }
    }
    CHECK(got_upgrade);

    // Missing tools (<5t) disables upgrade button (zero command emitted).
    game.own_cities[0].goods[0].tons = 4u;
    auto r_notools = render_and_handle_ui(target, st, game, mp, up_click, 5010);
    CHECK(r_notools.actions.empty());
    game.own_cities[0].goods[0].tons = 10u;

    // Parity mode disables paid warehouse upgrade button (zero command emitted).
    game.enhanced_rules = false;
    auto r_parity = render_and_handle_ui(target, st, game, mp, up_click, 5020);
    CHECK(r_parity.actions.empty());
    game.enhanced_rules = true;

    // 2. J3: Dual-line WeaponsWorkshop inspector shows efficiency + Line 2 Pause toggle
    st.overlay = InGameOverlay::None;
    BuildingHudInfo ww;
    ww.id = anno::sim::BuildingId{77};
    ww.city = c0.ref;
    ww.tile_x = 40;
    ww.tile_y = 50;
    ww.name = "Bowyer";
    ww.category_label = "Craft / Workshop";
    ww.is_own = true;
    ww.has_production = true;
    ww.efficiency_pct = 72;
    ww.status_badge = "Active";
    ww.toggle_goods = 47; // Bows
    ww.input_summary = "Wood (4 t)";
    ww.output_summary = "Bows (2 t)";
    ww.has_second_line = true;
    ww.toggle_goods2 = 48; // Crossbows
    ww.line2_output_summary = "Crossbows (1 t)";
    game.selected_building = ww;
    // Top = 446; y = 446 + 40 + 20 + 20(eff) + 19(in) + 22(out) = 567; Line 2 button x = 30 + 158 = 188..340
    UiInput l2_click;
    l2_click.mouse_x = 240;
    l2_click.mouse_y = 578;
    l2_click.mouse_clicked = true;
    r = render_and_handle_ui(target, st, game, mp, l2_click, 5050);
    bool got_l2 = false;
    for (const auto& act : r.actions) {
        if (const auto* sc = std::get_if<ActSimCommand>(&act)) {
            if (const auto* pc = std::get_if<anno::sim::SetProductionLineCmd>(&sc->body)) {
                if (pc->goods == 48u && !pc->on) {
                    got_l2 = true;
                }
            }
        }
    }
    CHECK(got_l2);

    // 3. J4: Merchant House inspector splits Goods + Public Service needs cleanly
    BuildingHudInfo mh;
    mh.id = anno::sim::BuildingId{78};
    mh.city = c0.ref;
    mh.name = "Merchant's house";
    mh.category_label = "Residence";
    mh.is_own = true;
    mh.is_house = true;
    mh.tier = 3;
    mh.residents = 42;
    mh.max_residents = 42;
    mh.tier_total_residents = 978;
    mh.mood_label = "Happy";
    mh.need_bars = {
        {"Food", 98, true, false},    {"Cloth", 90, true, false},   {"Salt", 85, true, false},
        {"Spices", 80, true, false},  {"Tobacco", 75, true, false}, {"Lamp Oil", 60, true, false},
        {"Tavern", 100, true, true},  {"Church", 100, true, true},  {"University", 95, true, true},
        {"Bathhouse", 0, true, true},
    };
    game.selected_building = mh;
    r = render_and_handle_ui(target, st, game, mp, {}, 5100);
    CHECK(r.any_drawn);

    // 4. J5: Shipyard inspector shows direct "Repair Docked Ship" button emitting kWireRepairShip
    BuildingHudInfo sy;
    sy.id = anno::sim::BuildingId{88};
    sy.city = c0.ref;
    sy.name = "Small shipyard";
    sy.category_label = "Harbor / Coastal";
    sy.is_own = true;
    sy.is_shipyard = true;
    sy.docked_damaged_ship = anno::sim::FigureId{19};
    sy.docked_ship_hp_pct = 55;
    game.selected_building = sy;
    // Repair button y = 446 + 40 + 20 + 22 + 28 + 28 + 28 = 612, x = 30..290
    UiInput rep_click;
    rep_click.mouse_x = 140;
    rep_click.mouse_y = 624;
    rep_click.mouse_clicked = true;
    r = render_and_handle_ui(target, st, game, mp, rep_click, 5150);
    bool got_rep = false;
    for (const auto& act : r.actions) {
        if (const auto* sc = std::get_if<ActSimCommand>(&act)) {
            if (const auto* raw = std::get_if<anno::sim::LegacyRawCmd>(&sc->body)) {
                if (raw->type == anno::sim::kWireRepairShip && raw->payload.size() == 8) {
                    got_rep = true;
                }
            }
        }
    }
    CHECK(got_rep);
}

TEST_CASE("ui: 8h-10h gaps - armed cost bar, per-material locks, castle inspector & match result modal") {
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(static_cast<std::size_t>(target.width) * target.height * 4, 0);

    UiState st;
    st.screen = AppScreen::InGame;
    GameHudView game;
    game.gold = 150; // Below Fire Brigade 200g -> triggers red NEED:Gold in bottom bar
    game.stock_wood = 1;
    game.stock_tools = 4;
    game.armed_build_type = anno::sim::TypeId{1335};
    game.build_catalog = {
        {anno::sim::TypeId{1335}, 0, "Fire brigade", true, false, 200, 4, 6, 0, 0, 15, 2, 2, 12, {}},
    };
    MpHudView mp;

    // 1. K1 + K2: Market inspector per-material Bricks lock emits SetTradeFlagCmd{mode=9, goods=43}
    BuildingHudInfo mkt;
    mkt.id = anno::sim::BuildingId{40};
    mkt.city = anno::sim::CityRef{anno::sim::IslandId{1}, anno::sim::CityNo{1}};
    mkt.name = "Kontor";
    mkt.category_label = "Market / Kontor";
    mkt.is_own = true;
    mkt.is_market_or_kontor = true;
    mkt.city_capacity_tons = 100;
    game.selected_building = mkt;
    // Top = 446; locks row y = 446 + 40 + 20 + 22 = 528; Bricks (3rd chip) x = 30 + 220 = 250..356
    UiInput lock_bricks;
    lock_bricks.mouse_x = 290;
    lock_bricks.mouse_y = 538;
    lock_bricks.mouse_clicked = true;
    auto r = render_and_handle_ui(target, st, game, mp, lock_bricks, 6000);
    bool got_bricks_lock = false;
    for (const auto& act : r.actions) {
        if (const auto* sc = std::get_if<ActSimCommand>(&act)) {
            if (const auto* tf = std::get_if<anno::sim::SetTradeFlagCmd>(&sc->body)) {
                if (tf->mode == 9u && tf->goods == 43u && tf->value > 0u) {
                    got_bricks_lock = true;
                }
            }
        }
    }
    CHECK(got_bricks_lock);

    // 2. K3: Dedicated Fortress/Castle inspector recruits Elite Musketeer (703)
    BuildingHudInfo castle;
    castle.id = anno::sim::BuildingId{41};
    castle.city = mkt.city;
    castle.name = "Small fortress";
    castle.category_label = "Military";
    castle.is_own = true;
    castle.is_castle = true;
    // Unlock Sword tech (id=1) so row-1 Swordsman button at y = 446 + 40 + 20 + 22 + 26 = 554..576 is enabled.
    ResearchItemInfo sword_tech;
    sword_tech.id = 1u;
    sword_tech.researched = true;
    game.research_items = {sword_tech};
    game.selected_building = castle;
    // Top = 446; row 1 (Swordsman): y = 446 + 40 + 20 + 22 + 26 = 554..576, x = 30..244
    UiInput elite_click;
    elite_click.mouse_x = 120;
    elite_click.mouse_y = 564;
    elite_click.mouse_clicked = true;
    r = render_and_handle_ui(target, st, game, mp, elite_click, 6050);
    bool got_elite = false;
    for (const auto& act : r.actions) {
        if (const auto* sc = std::get_if<ActSimCommand>(&act)) {
            if (const auto* raw = std::get_if<anno::sim::LegacyRawCmd>(&sc->body)) {
                if (raw->type == anno::sim::kWireRecruitSoldier && raw->payload.size() == 12) {
                    got_elite = true;
                }
            }
        }
    }
    CHECK(got_elite);

    // 3. K4: Bankruptcy / Victory modal captures input and dismisses cleanly on "Continue Sandbox"
    game.selected_building.reset();
    game.local_player_defeated = true;
    game.local_player_bankrupt = true;
    game.gold = -5200;
    // Modal rect: x=(1280-520)/2=380, y=(720-230)/2=245, h=230 -> bottom=475; Continue button x=404..552, y=421..453
    UiInput cont_click;
    cont_click.mouse_x = 460;
    cont_click.mouse_y = 436;
    cont_click.mouse_clicked = true;
    r = render_and_handle_ui(target, st, game, mp, cont_click, 6100);
    CHECK(r.captures_mouse);
    CHECK(st.match_result_dismissed);
}

TEST_CASE("ui: audio starts unmuted by default so intro video and menu music play") {
    const AudioSettings defaults;
    CHECK_FALSE(defaults.muted);
    const UiState st;
    CHECK_FALSE(st.audio.muted);
}

TEST_CASE("ui: startup name prompt, MainMenu & 5-player Lobby live name editing") {
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(1280u * 720u * 4u, 0);

    UiState st;
    st.screen = AppScreen::MainMenu;
    st.startup_name_prompt = true;
    st.startup_name_focused = true;
    st.mp_player_name = "Alex";
    GameHudView game;
    MpHudView mp;

    // 1. Typing in startup prompt + Enter confirms name & emits ActSetPlayerName
    UiInput type_in;
    type_in.text_chars = "15";
    type_in.key_enter = true;
    auto r = render_and_handle_ui(target, st, game, mp, type_in, 100);
    CHECK(r.any_drawn);
    CHECK(!st.startup_name_prompt);
    CHECK(st.mp_player_name == "Alex15");
    bool got_set_name = false;
    for (const auto& a : r.actions) {
        if (const auto* s = std::get_if<ActSetPlayerName>(&a); s != nullptr && s->name == "Alex15") {
            got_set_name = true;
        }
    }
    CHECK(got_set_name);

    // 2. MultiplayerHome defaults to 5-player host seats
    CHECK(st.mp_host_max_players == 5);
    st.screen = AppScreen::MultiplayerHome;
    r = render_and_handle_ui(target, st, game, mp, UiInput{}, 200);
    CHECK(r.any_drawn);

    // 3. 5-player MultiplayerLobby live rename emits ActLobbyName + ActSetPlayerName
    st.screen = AppScreen::MultiplayerLobby;
    mp.active = true;
    mp.is_host = false;
    mp.local_seat = 2;
    mp.config.max_players = 5;
    for (std::uint8_t i = 0; i < 5; ++i) {
        anno::net::LobbySeat s;
        s.seat_index = i;
        s.kind = anno::net::SeatKind::Human;
        s.connected = true;
        s.name = "Player_" + std::to_string(i + 1);
        s.colour = i;
        s.ready = (i == 0);
        mp.seats.push_back(s);
    }
    st.mp_lobby_name_draft = "SeaWolf";
    st.mp_lobby_name_focused = true;
    UiInput enter_in;
    enter_in.key_enter = true;
    r = render_and_handle_ui(target, st, game, mp, enter_in, 300);
    CHECK(r.any_drawn);
    bool got_lobby_name = false;
    for (const auto& a : r.actions) {
        if (const auto* ln = std::get_if<ActLobbyName>(&a); ln != nullptr && ln->name == "SeaWolf") {
            got_lobby_name = true;
        }
    }
    CHECK(got_lobby_name);
}

TEST_CASE("ui: finances can reach the last colony in a 12-island empire") {
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(1280u * 720u * 4u, 0);
    UiState st;
    st.screen = AppScreen::InGame;
    st.overlay = InGameOverlay::StatisticsPanel;
    st.stats_tab = 1u;
    GameHudView game;
    game.stats.populated = true;
    for (int i = 0; i < 12; ++i) {
        game.stats.city_names.push_back("Island " + std::to_string(i + 1));
        auto& row = game.stats.city_finances.emplace_back();
        row.name = game.stats.city_names.back();
    }
    UiInput click;
    click.mouse_x = 1140;
    click.mouse_y = 82;
    click.mouse_clicked = true;
    (void)render_and_handle_ui(target, st, game, {}, click, 100u);
    CHECK(st.stats_first_city == 4);
    click.mouse_x = 1040;
    (void)render_and_handle_ui(target, st, game, {}, click, 200u);
    CHECK(st.stats_city_filter == 11);
    UiInput wheel;
    wheel.mouse_x = 200;
    wheel.mouse_y = 520;
    wheel.wheel_y = -2;
    (void)render_and_handle_ui(target, st, game, {}, wheel, 300u);
    CHECK(st.stats_scroll == 2);
}

TEST_CASE("ui: detailed Statistics Menu defaults to 5m horizon and renders all 5 tabs") {
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(1280u * 720u * 4u, 0);

    UiState st;
    st.screen = AppScreen::InGame;
    st.overlay = InGameOverlay::StatisticsPanel;
    CHECK(st.stats_horizon_minutes() == 5u);

    GameHudView game;
    game.gold = 24500;
    game.total_population = 320;
    game.stats.populated = true;
    game.stats.horizon_min = 5;
    game.stats.sampled_window_sec = 300;
    game.stats.city_names = {"New Haven", "Spice Cove"};
    game.stats.gold = 24500;
    game.stats.net_gold_per_min = 180;
    game.stats.predicted_gold_delta = 900;
    game.stats.predicted_gold_at_horizon = 25400;
    game.stats.gold_history = {23000.0f, 23400.0f, 23900.0f, 24500.0f};
    game.stats.net_balance_history = {120.0f, 150.0f, 170.0f, 180.0f};
    game.stats.goods.push_back(StatsGoodRow{42, "Wood", 0, 32.5f, 70, 2.40f, 2.80f, 0.50f, 0.0f,
                                            1.90f, 1.85f, true, 1, 9.4f, 41.9f, -1.0f, 19.7f, 3, 0,
                                            0, 86});
    game.stats.goods.push_back(StatsGoodRow{26, "Food", 1, 14.0f, 70, 1.20f, 1.60f, 0.0f, 3.28f,
                                            -2.08f, -2.10f, true, -1, -10.4f, 3.6f, 6.7f, -1.0f, 2,
                                            0, 0, 75});
    StatsTierRow t0{0, "Pioneers", 8, 64, 64, 98, 0, "", 0, 0, {}};
    StatsTierRow t1{1, "Settlers", 16, 240, 240, 82, 42, "Church", 1, 1,
                    {StatsNeedyHouse{anno::sim::BuildingId{77}, "New Haven", 112, 88, 62, 26,
                                     "Church"}}};
    game.stats.tiers = {t0, t1};
    game.stats.buildings.push_back(StatsBuildingRow{anno::sim::TypeId{801}, "Forester", 3, 3, 0, 0,
                                                    0, 86, 15, 42, "Wood", 2.4f});
    game.stats.buildings.push_back(StatsBuildingRow{anno::sim::TypeId{809}, "Small Farm", 1, 1, 0,
                                                    0, 0, 90, 20, 29, "Alcohol", 0.40f, 26, "Food",
                                                    0.35f, 0, 0, "Small Farm dual output"});
    game.stats.ships.push_back(StatsShipRow{anno::sim::FigureId{1}, "Ship #1", 100, 100, 24.0f,
                                            "24/200t", {{42, 24}}, "Running",
                                            "Spice Cove -> New Haven", 3});

    struct MockIcons {
        anno::assets::Rgba img;
        int good_calls = 0;
        int bldg_calls = 0;
        int ship_calls = 0;
    } mi;
    mi.img.width = 16;
    mi.img.height = 16;
    mi.img.pixels.assign(16u * 16u * 4u, 220u);
    UiIconProvider icons;
    icons.ctx = &mi;
    icons.good_icon = [](void* ctx, anno::sim::GoodsId) -> const anno::assets::Rgba* {
        auto* m = static_cast<MockIcons*>(ctx);
        ++m->good_calls;
        return &m->img;
    };
    icons.building_icon = [](void* ctx, anno::sim::TypeId) -> const anno::assets::Rgba* {
        auto* m = static_cast<MockIcons*>(ctx);
        ++m->bldg_calls;
        return &m->img;
    };
    icons.ship_icon = [](void* ctx) -> const anno::assets::Rgba* {
        auto* m = static_cast<MockIcons*>(ctx);
        ++m->ship_calls;
        return &m->img;
    };

    MpHudView mp;
    for (std::uint8_t tab = 0; tab < 5u; ++tab) {
        st.stats_tab = tab;
        const auto r =
            render_and_handle_ui(target, st, game, mp, UiInput{}, 500u + tab * 20u, &icons);
        CHECK(r.any_drawn);
        CHECK(r.captures_mouse);
    }
    CHECK(mi.good_calls > 0);
    CHECK(mi.bldg_calls > 0);
    CHECK(mi.ship_calls > 0);

    // Tab 2 interactive house-in-need drill-down: click Settlers tier to expand, then click house
    st.stats_tab = 2u;
    UiInput click_tier;
    click_tier.mouse_x = 200;
    click_tier.mouse_y = 250;
    click_tier.mouse_clicked = true;
    (void)render_and_handle_ui(target, st, game, mp, click_tier, 700u, &icons);
    CHECK(st.stats_expanded_tier == 1);

    UiInput click_house;
    click_house.mouse_x = 200;
    click_house.mouse_y = 304;
    click_house.mouse_clicked = true;
    const auto jr = render_and_handle_ui(target, st, game, mp, click_house, 720u, &icons);
    REQUIRE(jr.stats_jump_tile.has_value());
    CHECK(jr.stats_jump_tile->x == 112);
    CHECK(jr.stats_jump_tile->y == 88);
    REQUIRE(jr.stats_jump_building.has_value());
    CHECK(jr.stats_jump_building->v == 77u);
    CHECK(st.overlay == InGameOverlay::None);

    // Check all 6 horizon presets (1, 5, 10, 15, 30, 60)
    const std::array<std::uint32_t, 6> expected_h{1u, 5u, 10u, 15u, 30u, 60u};
    for (std::uint8_t hi = 0; hi < 6u; ++hi) {
        st.stats_horizon_idx = hi;
        CHECK(st.stats_horizon_minutes() == expected_h[hi]);
    }

    // Tab 0 clickable column header sorting toggles active sort column & direction.
    st.overlay = InGameOverlay::StatisticsPanel;
    st.stats_tab = 0u;
    st.stats_goods_sort = 0u;
    st.stats_goods_sort_asc = true;
    UiInput click_hdr;
    click_hdr.mouse_x = 95;
    click_hdr.mouse_y = 200;
    click_hdr.mouse_clicked = true;
    (void)render_and_handle_ui(target, st, game, mp, click_hdr, 740u, &icons);
    CHECK(st.stats_goods_sort == 2u);
    CHECK(st.stats_goods_sort_asc);
    (void)render_and_handle_ui(target, st, game, mp, click_hdr, 760u, &icons);
    CHECK(st.stats_goods_sort == 2u);
    CHECK_FALSE(st.stats_goods_sort_asc);

    // Categorized F1 Controls menu renders cleanly across all 4 categories.
    st.overlay = InGameOverlay::InGameMenu;
    st.menu_tab = InGameMenuTab::Controls;
    for (std::uint8_t cat = 0; cat < 4u; ++cat) {
        st.controls_category = cat;
        const auto cr = render_and_handle_ui(target, st, game, mp, UiInput{}, 800u + cat * 20u);
        CHECK(cr.any_drawn);
    }
    // By touch, the gestures are the first of five pages.
    st.touch_controls = true;
    const auto page = [&] {
        target.pixels.assign(target.pixels.size(), 0);
        (void)render_and_handle_ui(target, st, game, mp, UiInput{}, 900u);
        return target.pixels;
    };
    const auto gestures = page();
    st.touch_help = false;
    CHECK(page() != gestures);
    st.touch_help = true;
    CHECK(page() == gestures);
}

TEST_CASE("ui: the text field with the focus tells where it is") {
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(static_cast<std::size_t>(target.width) * target.height * 4, 0);
    UiState st;
    st.max_zoom = 1.0f;
    st.startup_name_prompt = true;
    st.startup_name_focused = true;
    const auto plain = render_and_handle_ui(target, st, {}, {}, UiInput{}, 10).typing_at;
    REQUIRE(plain.has_value());
    CHECK(plain->x > 0);
    CHECK(plain->bottom() < 720);
    st.startup_name_prompt = false;
    st.startup_name_focused = false;
    CHECK_FALSE(render_and_handle_ui(target, st, {}, {}, UiInput{}, 20).typing_at.has_value());
}

TEST_CASE("ui U8: save slot sanitizer, clickable save rows, and case-insensitive overwrite guard") {
    CHECK(sanitize_save_slot_name("My Colony! #1") == "My_Colony_1");
    CHECK(sanitize_save_slot_name("   !!!") == "Colony");

    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(static_cast<std::size_t>(target.width) * target.height * 4, 0);

    UiState st;
    st.screen = AppScreen::InGame;
    st.overlay = InGameOverlay::InGameMenu;
    st.menu_tab = InGameMenuTab::SaveLoad;
    st.save_name_input = "colony_1"; // case-insensitive collision with Colony_1
    st.saves = {
        {std::filesystem::path("saves/Colony_1.o153save"), "Colony_1", 4096u, "2026-12-16 18:00"},
        {std::filesystem::path("saves/Backup_2.o153save"), "Backup_2", 8192u, "2026-12-16 17:00"},
    };
    GameHudView game;
    MpHudView mp;

    // 1280x720 menu geometry: p=(260,80,760,560), body=(280,160,720,424), x=302, bw=676, y=178.
    // Save Now button: (860, 177, 118, 30).
    UiInput click_save;
    click_save.mouse_x = 910;
    click_save.mouse_y = 192;
    click_save.mouse_clicked = true;
    auto r1 = render_and_handle_ui(target, st, game, mp, click_save, 1000);
    CHECK(st.save_overwrite_pending == "colony_1");
    CHECK(r1.actions.empty()); // must NOT overwrite without confirmation

    // Confirm Overwrite button inside warning strip: warn=(302,216,676,32), btn=(754,220,140,24).
    UiInput click_confirm;
    click_confirm.mouse_x = 820;
    click_confirm.mouse_y = 232;
    click_confirm.mouse_clicked = true;
    auto r2 = render_and_handle_ui(target, st, game, mp, click_confirm, 1050);
    CHECK(st.save_overwrite_pending.empty());
    bool got_save = false;
    for (const auto& a : r2.actions) {
        if (const auto* s = std::get_if<ActSaveGame>(&a); s != nullptr && s->slot_name == "colony_1") {
            got_save = true;
        }
    }
    CHECK(got_save);

    // Click second save row ("Backup_2") at y=284..314 -> populates save_name_input without loading.
    UiInput click_row1;
    click_row1.mouse_x = 450;
    click_row1.mouse_y = 298;
    click_row1.mouse_clicked = true;
    auto r3 = render_and_handle_ui(target, st, game, mp, click_row1, 1100);
    CHECK(st.save_name_input == "Backup_2");
    CHECK(r3.actions.empty());
}

TEST_CASE("ui U9: German localization translates custom chrome with umlauts and keeps English default") {
    // Default state stays English so existing tests and English installs are unchanged.
    UiState st;
    CHECK(st.language == UiLanguage::English);
    CHECK(tr(UiLanguage::English, "MAIN MENU") == "MAIN MENU");
    CHECK(tr(UiLanguage::German, "MAIN MENU") == "HAUPTMEN\xC3\x9C");
    CHECK(tr(UiLanguage::German, "Load Saved Game") == "Spielstand laden");
    CHECK(tr(UiLanguage::German, "Goods & Forecast") == "Waren & Prognose");
    CHECK(tr(UiLanguage::German, "Population") == "Bev\xC3\xB6lkerung");
    CHECK(tr(UiLanguage::German, "Low") == "Niedrig");
    CHECK(tr(UiLanguage::German, "Double-click to rename ship") ==
          "Doppelklick zum Umbenennen des Schiffs");
    // Unmapped user strings (city/ship/save names) pass through verbatim.
    CHECK(tr(UiLanguage::German, "My Custom Colony") == "My Custom Colony");

    CHECK(parse_language_code("de") == UiLanguage::German);
    CHECK(parse_language_code("Ger") == UiLanguage::German);
    CHECK(parse_language_code("Eng") == UiLanguage::English);
    CHECK(detect_game_language("Ger") == UiLanguage::German);
    CHECK(detect_game_language("Eng") == UiLanguage::English);

    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(static_cast<std::size_t>(target.width) * target.height * 4, 0);
    GameHudView game;
    MpHudView mp;

    // Render Main Menu & Settings in German, then click Language cycle button to switch back.
    st.language = UiLanguage::German;
    st.screen = AppScreen::MainMenu;
    st.overlay = InGameOverlay::InGameMenu;
    st.menu_tab = InGameMenuTab::GraphicsWater;
    (void)render_and_handle_ui(target, st, game, mp, UiInput{}, 100);
    CHECK(active_language() == UiLanguage::German);
    CHECK(count_non_transparent(target) > 50000u);

    // Language cycle button in 1280x720 Settings Water/Gfx tab:
    // p=(220,80,840,560), body=(240,160,800,424), x=262, bw=756, y=178+32+32+36+36+36+32+8+32+36=458.
    UiInput click_lang;
    click_lang.mouse_x = 450;
    click_lang.mouse_y = 472;
    click_lang.mouse_clicked = true;
    (void)render_and_handle_ui(target, st, game, mp, click_lang, 150);
    CHECK(st.language == UiLanguage::English);
    CHECK(active_language() == UiLanguage::English);
}

TEST_CASE("ui: a click on the frame rate in the main menu opens the graphics options") {
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(static_cast<std::size_t>(target.width) * target.height * 4, 0);
    UiState st;
    GameHudView game;
    MpHudView mp;
    st.screen = AppScreen::MainMenu;
    game.fps = 60.0;
    UiInput click;
    click.mouse_x = 1280 - 96 + 41;
    click.mouse_y = 26;
    click.mouse_clicked = true;
    st.graphics.show_fps = false;
    (void)render_and_handle_ui(target, st, game, mp, click, 100);
    CHECK(st.overlay == InGameOverlay::None);
    st.graphics.show_fps = true;
    (void)render_and_handle_ui(target, st, game, mp, click, 150);
    CHECK(st.overlay == InGameOverlay::InGameMenu);
    CHECK(st.menu_tab == InGameMenuTab::GraphicsWater);
}

TEST_CASE("ui: the options menu switches ragdolls on and off, and blood only along with them") {
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(static_cast<std::size_t>(target.width) * target.height * 4, 0);
    UiState st;
    st.screen = AppScreen::InGame;
    st.overlay = InGameOverlay::InGameMenu;
    st.menu_tab = InGameMenuTab::GraphicsWater;
    const auto click_at = [&](int x, int y) {
        UiInput in;
        in.mouse_x = x;
        in.mouse_y = y;
        in.mouse_clicked = true;
        const auto res = render_and_handle_ui(target, st, GameHudView{}, MpHudView{}, in, 100);
        return std::ranges::any_of(res.actions, [&](const auto& action) {
            const auto* apply = std::get_if<ActApplyGraphics>(&action);
            return apply != nullptr && apply->settings.ragdolls == st.graphics.ragdolls &&
                   apply->settings.blood == st.graphics.blood;
        });
    };
    CHECK(st.graphics.ragdolls);
    CHECK_FALSE(st.graphics.blood);
    // Both are in the last row: from the bottom up, the first whose left half switches something.
    constexpr int kRagdolls = 400, kBlood = 700;
    int row = 580;
    while (row > 200 && st.graphics.ragdolls) {
        (void)click_at(kRagdolls, row -= 10);
    }
    REQUIRE_FALSE(st.graphics.ragdolls);
    const auto click = [&](int x) { return click_at(x, row); };

    CHECK(click(kRagdolls));
    CHECK(st.graphics.ragdolls);
    CHECK(click(kBlood));
    CHECK(st.graphics.blood);
    CHECK(click(kRagdolls));
    CHECK_FALSE(st.graphics.ragdolls);
    CHECK_FALSE(click(kBlood)); // not there now, and as it was when it comes back
    CHECK(st.graphics.blood);
    CHECK(click(kRagdolls));
    CHECK(st.graphics.ragdolls);
}

TEST_CASE("ui: deferred tooltips, Kontor per-good price editing, toast dedup, and SP chat suppression") {
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(static_cast<std::size_t>(target.width) * target.height * 4, 0);

    // 1. UiCanvas::set_tooltip records on hover and draw_deferred_tooltip paints & clears cleanly.
    {
        UiCanvas c(target);
        c.clear();
        UiInput hi;
        hi.mouse_x = 1260;
        hi.mouse_y = 705;
        c.set_tooltip(Rect{1240, 690, 40, 30}, hi, "Line one\nLine two clamped inside viewport");
        CHECK(!c.pending_tooltip().empty());
        c.draw_deferred_tooltip(hi);
        CHECK(c.pending_tooltip().empty());
        CHECK(count_non_transparent(target) > 500u);
    }

    // 2. UiState::push_toast deduplicates identical active toasts in place.
    UiState st;
    st.push_toast("Duplicate alert", 1000, false, 5000, 10);
    st.push_toast("Duplicate alert", 1500, false, 5000, 10);
    st.push_toast("Duplicate alert", 2000, true, 5000, 10);
    REQUIRE(st.toasts.size() == 1u);
    CHECK(st.toasts.front().expires_ms == 7000u);
    CHECK(st.toasts.front().is_error);

    // 3. Per-good inline +/- editing in Kontor updates staged price & active order immediately.
    GameHudView game;
    CityHudInfo c0;
    c0.ref = anno::sim::CityRef{anno::sim::IslandId{0}, anno::sim::CityNo{1}};
    c0.name = "Unterfurt";
    c0.capacity_tons = 100;
    CityGoodRow r0;
    r0.id = 42u;
    r0.name = "Wood";
    r0.tons = 30u;
    r0.price = 25u; // Ref price = 25g
    CityGoodRow r1;
    r1.id = 41u;
    r1.name = "Tools";
    r1.tons = 10u;
    r1.price = 80u;
    r1.buy_target = 20u;
    r1.buy_price = 80u;
    r1.buy_slot = 0u;
    c0.goods = {r0, r1};
    game.own_cities.push_back(c0);

    st.screen = AppScreen::InGame;
    st.use_he_hud = true;
    st.overlay = InGameOverlay::KontorPanel;
    MpHudView mp;
    mp.active = false;

    const Rect kp = kontor_panel_default_rect(static_cast<int>(target.width),
                                              static_cast<int>(target.height), st.use_he_hud,
                                              st.graphics.ui_scale);
    // Row 0 y (1 city, no multi-colony strip): kp.y + 40 + 18 + 20 + 28 + 16 + 23 + 24 + 28 + 6 + 26 + 16 = kp.y + 245
    // Inline [+] button at x = kp.x + 14 + 312 = kp.x + 326..kp.x + 348
    UiInput click_plus0;
    click_plus0.mouse_x = kp.x + 336;
    click_plus0.mouse_y = kp.y + 256;
    click_plus0.mouse_clicked = true;
    auto res0 = render_and_handle_ui(target, st, game, mp, click_plus0, 3000);
    CHECK(st.kontor_good_price[42u] == 30u); // 25 + 5
    CHECK(res0.actions.empty());             // no active order on Wood -> staged only

    // Shift+Click [+] advances staged price by +25g (30 -> 55g)
    UiInput shift_plus0 = click_plus0;
    shift_plus0.shift_down = true;
    (void)render_and_handle_ui(target, st, game, mp, shift_plus0, 3050);
    CHECK(st.kontor_good_price[42u] == 55u);

    // Row 1 (Tools, active buy_slot=0 @ 80g) inline [-] at x = kp.x + 14 + 250 = kp.x + 264..kp.x + 286
    UiInput click_minus1;
    click_minus1.mouse_x = kp.x + 274;
    click_minus1.mouse_y = kp.y + 280;
    click_minus1.mouse_clicked = true;
    auto res1 = render_and_handle_ui(target, st, game, mp, click_minus1, 3100);
    bool got_live_price_update = false;
    for (const auto& a : res1.actions) {
        if (const auto* sc = std::get_if<ActSimCommand>(&a)) {
            if (const auto* ts = std::get_if<anno::sim::SetTradeSlotCmd>(&sc->body)) {
                if (ts->list == 0u && ts->index == 0u && ts->goods == 41u && ts->price == 75u) {
                    got_live_price_update = true;
                }
            }
        }
    }
    CHECK(got_live_price_update);

    // 4. SP chat bar never renders when !mp.active even if in_game_chat_open was toggled.
    st.overlay = InGameOverlay::None;
    st.in_game_chat_open = true;
    target.pixels.assign(static_cast<std::size_t>(target.width) * target.height * 4, 0);
    (void)render_and_handle_ui(target, st, game, mp, UiInput{}, 9000);
    CHECK(count_non_transparent(target) == 0u);
}

TEST_CASE("ui: UiCanvas drawn_rows bounds every pixel of floating Kontor and Statistics panels") {
    anno::assets::Rgba target;
    target.width = 1920;
    target.height = 1080;
    const std::size_t stride = std::size_t{target.width} * 4u;
    target.pixels.assign(stride * target.height, 0u);

    UiState st;
    st.screen = AppScreen::InGame;
    st.use_he_hud = true;
    st.overlay = InGameOverlay::KontorPanel;

    GameHudView game;
    CityHudInfo city;
    city.ref = anno::sim::CityRef{anno::sim::IslandId{0}, anno::sim::CityNo{1}};
    city.name = "Unterfurt";
    city.capacity_tons = 140u;
    CityGoodRow gr;
    gr.id = 42u;
    gr.name = "Holz";
    gr.tons = 25u;
    gr.price = 8u;
    city.goods.push_back(gr);
    game.own_cities.push_back(city);

    const auto res = render_and_handle_ui(target, st, game, {}, {}, 1000);
    REQUIRE(res.drawn_rows.has_value());
    const auto [y0, y1] = *res.drawn_rows;
    CHECK(y0 < y1);
    CHECK(y0 > 0u);
    CHECK(y1 < target.height);
    const auto is_zero = [](std::uint8_t v) { return v == 0u; };
    CHECK(std::all_of(target.pixels.data(), target.pixels.data() + y0 * stride, is_zero));
    CHECK(std::all_of(target.pixels.data() + y1 * stride,
                      target.pixels.data() + target.pixels.size(), is_zero));

    // Also verify F2 StatisticsPanel damage bounds cover every drawn pixel cleanly.
    target.pixels.assign(stride * target.height, 0u);
    st.overlay = InGameOverlay::StatisticsPanel;
    game.stats.populated = true;
    game.stats.gold = 12345;
    game.stats.horizon_min = 5u;
    StatsGoodRow sg;
    sg.goods_id = 42u;
    sg.name = "Holz";
    sg.stock_tons = 25.0f;
    sg.capacity_tons = 140u;
    sg.net_struct_tpm = 1.5f;
    sg.predicted_delta_tons = 7.5f;
    sg.predicted_stock_tons = 32.5f;
    game.stats.goods.push_back(sg);
    const auto sres = render_and_handle_ui(target, st, game, {}, {}, 1100);
    REQUIRE(sres.drawn_rows.has_value());
    const auto [sy0, sy1] = *sres.drawn_rows;
    CHECK(sy0 < sy1);
    CHECK(sy0 > 0u);
    CHECK(sy1 < target.height);
    CHECK(std::all_of(target.pixels.data(), target.pixels.data() + sy0 * stride, is_zero));
    CHECK(std::all_of(target.pixels.data() + sy1 * stride,
                      target.pixels.data() + target.pixels.size(), is_zero));
}

TEST_CASE("ui: Kontor default centering, drag normalized persistence, resize clamp, and 1g cheap-good step") {
    // 1. Default centered rect inside usable playfield (excluding HE sidebar on right).
    const Rect r1080 = kontor_panel_default_rect(1920, 1080, true, 1.0f);
    CHECK(r1080.x > 400);
    CHECK(r1080.x + r1080.w < 1920 - 252);
    CHECK(r1080.y > 150);
    const Rect r4k = kontor_panel_default_rect(3840, 2160, true, 1.52f);
    CHECK(r4k.x > 1200);
    CHECK(r4k.x + r4k.w < 3840 - 380);
    CHECK(r4k.y > 600);

    // 2. Drag Kontor title bar -> release saves normalized position and sets dirty flag;
    //    resizing the viewport keeps it clamped in-bounds.
    anno::assets::Rgba target;
    target.width = 1920;
    target.height = 1080;
    target.pixels.assign(std::size_t{target.width} * target.height * 4u, 0u);

    UiState st;
    st.screen = AppScreen::InGame;
    st.use_he_hud = true;
    st.language = UiLanguage::German;
    st.overlay = InGameOverlay::KontorPanel;

    GameHudView game;
    CityHudInfo c0;
    c0.ref = anno::sim::CityRef{anno::sim::IslandId{0}, anno::sim::CityNo{1}};
    c0.name = "Unterfurt";
    c0.capacity_tons = 140u;
    CityGoodRow wood;
    wood.id = 42u;
    wood.name = "Holz";
    wood.tons = 25u;
    wood.price = 8u; // Cheap good (<=15g): 1g fine step, 5g Shift step
    c0.goods.push_back(wood);
    game.own_cities.push_back(c0);

    // Cheap good inline [-] reduces 8g -> 7g, [+] raises 7g -> 8g, Shift+[+] raises 8g -> 13g.
    UiInput click_minus;
    click_minus.mouse_x = r1080.x + 274;
    click_minus.mouse_y = r1080.y + 256;
    click_minus.mouse_clicked = true;
    (void)render_and_handle_ui(target, st, game, {}, click_minus, 1000);
    CHECK(st.kontor_good_price[42u] == 7u);

    UiInput click_plus;
    click_plus.mouse_x = r1080.x + 336;
    click_plus.mouse_y = r1080.y + 256;
    click_plus.mouse_clicked = true;
    (void)render_and_handle_ui(target, st, game, {}, click_plus, 1050);
    CHECK(st.kontor_good_price[42u] == 8u);

    click_plus.shift_down = true;
    (void)render_and_handle_ui(target, st, game, {}, click_plus, 1100);
    CHECK(st.kontor_good_price[42u] == 13u);

    // Drag Kontor title bar to near bottom-right, then release.
    UiInput drag_start;
    drag_start.mouse_x = r1080.x + 120;
    drag_start.mouse_y = r1080.y + 16;
    drag_start.mouse_clicked = true;
    drag_start.mouse_down = true;
    (void)render_and_handle_ui(target, st, game, {}, drag_start, 1200);
    CHECK(st.dragging_panel == InGameOverlay::KontorPanel);

    UiInput drag_move;
    drag_move.mouse_x = 1700;
    drag_move.mouse_y = 950;
    drag_move.mouse_down = true;
    (void)render_and_handle_ui(target, st, game, {}, drag_move, 1250);

    UiInput drag_end;
    drag_end.mouse_x = 1700;
    drag_end.mouse_y = 950;
    drag_end.mouse_down = false;
    (void)render_and_handle_ui(target, st, game, {}, drag_end, 1300);
    CHECK(st.dragging_panel == InGameOverlay::None);
    REQUIRE(st.kontor_norm_pos.has_value());
    CHECK(st.kontor_pos_dirty);
    CHECK(st.kontor_norm_pos->first > 0.7f);
    CHECK(st.kontor_norm_pos->second > 0.7f);

    // Reopen on a smaller 1024x768 viewport: panel stays clamped fully inside target bounds.
    anno::assets::Rgba small_t;
    small_t.width = 1024;
    small_t.height = 768;
    small_t.pixels.assign(std::size_t{small_t.width} * small_t.height * 4u, 0u);
    const auto small_res = render_and_handle_ui(small_t, st, game, {}, {}, 1400);
    REQUIRE(small_res.drawn_rows.has_value());
    CHECK(small_res.drawn_rows->second <= small_t.height);
}

TEST_CASE("ui: Reichsstatistik row-hover exact boundaries (U1) and forecast arithmetic/tooltips (U5)") {
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(std::size_t{1280} * 720 * 4u, 0u);

    UiState st;
    st.screen = AppScreen::InGame;
    st.use_he_hud = true;
    st.language = UiLanguage::German;
    st.overlay = InGameOverlay::StatisticsPanel;
    st.stats_tab = 0u;
    st.stats_goods_sort = 2u; // Name ascending -> deterministic row order
    st.stats_goods_sort_asc = true;

    GameHudView game;
    game.stats.populated = true;
    game.stats.horizon_min = 5u;
    game.stats.sampled_window_sec = 90u;

    // Row 0: Nahrung (full 140.0/140, +1.0 t/m -> clamped delta +0.0t, endpoint 140.0t)
    StatsGoodRow food;
    food.goods_id = 26u;
    food.name = "Nahrung";
    food.stock_tons = 140.0f;
    food.capacity_tons = 140u;
    food.prod_live_tpm = 2.0f;
    food.cons_pop_tpm = 1.0f;
    food.net_struct_tpm = 1.0f;
    food.proj_rate_tpm = 1.0f;
    food.predicted_delta_tons = 5.0f;
    food.projected_delta_tons = 0.0f;
    food.predicted_stock_tons = 140.0f;

    // Row 1: Salz (almost full 139.2/140, +1.6 t/m -> clamped delta +0.8t, endpoint 140.0t, <1m ETA)
    StatsGoodRow salt;
    salt.goods_id = 28u;
    salt.name = "Salz";
    salt.stock_tons = 139.2f;
    salt.capacity_tons = 140u;
    salt.prod_live_tpm = 1.6f;
    salt.net_struct_tpm = 1.6f;
    salt.proj_rate_tpm = 1.6f;
    salt.predicted_delta_tons = 8.0f;
    salt.projected_delta_tons = 0.8f;
    salt.predicted_stock_tons = 140.0f;
    salt.minutes_to_full = 0.5f;

    // Row 2: Werkzeug (32.4/140, +8.8t -> 41.2t; observed disagrees in sign to test tooltip)
    StatsGoodRow tools;
    tools.goods_id = 41u;
    tools.name = "Werkzeug";
    tools.stock_tons = 32.4f;
    tools.capacity_tons = 140u;
    tools.prod_live_tpm = 1.76f;
    tools.net_struct_tpm = 1.76f;
    tools.has_observed_rate = true;
    tools.observed_window_sec = 90.0f;
    tools.net_observed_tpm = -0.50f;
    tools.proj_rate_tpm = 1.76f;
    tools.predicted_delta_tons = 8.8f;
    tools.projected_delta_tons = 8.8f;
    tools.predicted_stock_tons = 41.2f;

    game.stats.goods = {food, salt, tools};

    // Derive exact panel geometry used by render_statistics_panel at 1280x720:
    // pw = clamp(1280-48, 860, 1180) = 1180, ph = clamp(720-48, 540, 760) = 672
    // p = {(1280-1180)/2 = 50, max(28, (720-672)/2) = 28, 1180, 672}
    // Check exact row_h=26 (fill h=24, 2px gap): scan for the first row's y via hover highlight.
    auto pixel_is_hover = [&](int px, int py) {
        const std::size_t idx = (std::size_t{static_cast<unsigned>(py)} * 1280u +
                                 static_cast<unsigned>(px)) * 4u;
        return target.pixels[idx + 0] == 252u && target.pixels[idx + 1] == 240u &&
               target.pixels[idx + 2] == 207u;
    };
    int row0_y = -1;
    for (int probe_y = 140; probe_y < 280; ++probe_y) {
        UiInput in;
        in.mouse_x = 120;
        in.mouse_y = probe_y;
        (void)render_and_handle_ui(target, st, game, {}, in, 2000);
        if (pixel_is_hover(120, probe_y)) {
            row0_y = probe_y;
            break;
        }
    }
    REQUIRE(row0_y > 0);
    // Row 0 spans [row0_y, row0_y + 23]; 2px gap is [row0_y + 24, row0_y + 25]; Row 1 starts row0_y + 26.
    auto check_hover_at = [&](int py, bool expect_row0, bool expect_row1) {
        UiInput in;
        in.mouse_x = 120;
        in.mouse_y = py;
        (void)render_and_handle_ui(target, st, game, {}, in, 2050);
        CHECK(pixel_is_hover(120, row0_y + 1) == expect_row0);
        CHECK(pixel_is_hover(120, row0_y + 27) == expect_row1);
    };
    check_hover_at(row0_y, true, false);        // first px of row 0
    check_hover_at(row0_y + 23, true, false);   // last px of row 0
    check_hover_at(row0_y + 24, false, false);  // 2px gap pixel 0
    check_hover_at(row0_y + 25, false, false);  // 2px gap pixel 1
    check_hover_at(row0_y + 26, false, true);   // first px of row 1
    check_hover_at(row0_y + 49, false, true);   // last px of row 1
}

TEST_CASE("ui: main menu backdrop re-renders on language change and intro skip translates (U14)") {
    anno::assets::Rgba en_img, de_img;
    en_img.width = de_img.width = 1280;
    en_img.height = de_img.height = 720;
    en_img.pixels.assign(std::size_t{1280} * 720 * 4u, 0u);
    de_img.pixels.assign(std::size_t{1280} * 720 * 4u, 0u);
    GameHudView game;
    game.edition_label = "Anno 1503 - History Edition";

    UiState st;
    st.screen = AppScreen::MainMenu;
    st.language = UiLanguage::English;
    (void)render_and_handle_ui(en_img, st, game, {}, {}, 100);
    CHECK(tr("Click or press Esc to skip") == "Click or press Esc to skip");

    st.language = UiLanguage::German;
    (void)render_and_handle_ui(de_img, st, game, {}, {}, 100);
    CHECK(tr("Click or press Esc to skip") != "Click or press Esc to skip");
    // Footer band (last 28 rows) must differ once German locale invalidates the cached backdrop.
    const std::size_t footer_off = std::size_t{720 - 28} * 1280u * 4u;
    CHECK(std::memcmp(en_img.pixels.data() + footer_off, de_img.pixels.data() + footer_off,
                      en_img.pixels.size() - footer_off) != 0);
    set_active_language(UiLanguage::English);
}

TEST_CASE("ui: La Golondrina is opt-in per world and only the host can change it in multiplayer") {
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(std::size_t{1280} * 720 * 4u, 0u);
    UiState st;
    GameHudView game;
    MpHudView mp;
    const auto click = [&](int x, int y) {
        UiInput in;
        in.mouse_x = x;
        in.mouse_y = y;
        in.mouse_clicked = true;
        return render_and_handle_ui(target, st, game, mp, in, 100);
    };

    SUBCASE("New Endless and scenario setup") {
        st.screen = AppScreen::SingleplayerSetup;
        st.sp_player_colour = 0;
        CHECK_FALSE(st.endless_params.allow_golondrina);
        (void)click(180, 548);
        CHECK(st.endless_params.allow_golondrina);
        const auto start = click(580, 648);
        REQUIRE(start.actions.size() == 1);
        REQUIRE(std::holds_alternative<ActStartEndless>(start.actions.front()));
        CHECK(std::get<ActStartEndless>(start.actions.front()).params.allow_golondrina);

        st.screen = AppScreen::ScenarioBrowser;
        st.scenarios.emplace_back();
        CHECK_FALSE(st.scenario_allow_golondrina);
        (void)click(485, 596);
        const auto play = click(850, 596);
        REQUIRE(play.actions.size() == 1);
        REQUIRE(std::holds_alternative<ActStartScenario>(play.actions.front()));
        CHECK(std::get<ActStartScenario>(play.actions.front()).allow_golondrina);
    }

    SUBCASE("Lobby rules") {
        st.screen = AppScreen::MultiplayerLobby;
        st.mp_lobby_settings_tab = 1u;
        mp.active = true;
        mp.is_host = false;
        CHECK_FALSE(mp.config.allow_golondrina);
        CHECK(click(1020, 478).actions.empty());
        mp.is_host = true;
        const auto change = click(1020, 478);
        REQUIRE(change.actions.size() == 1);
        REQUIRE(std::holds_alternative<ActLobbyConfig>(change.actions.front()));
        CHECK(std::get<ActLobbyConfig>(change.actions.front()).config.allow_golondrina);
    }

    SUBCASE("Game menu uses the current world value, including after loading a save") {
        st.screen = AppScreen::InGame;
        st.overlay = InGameOverlay::InGameMenu;
        st.menu_tab = InGameMenuTab::Game;
        for (bool multiplayer : {false, true}) {
            mp.active = multiplayer;
            mp.is_host = multiplayer;
            for (bool enabled : {false, true}) {
                game.allow_golondrina = enabled;
                const auto toggle = click(490, 380);
                REQUIRE(toggle.actions.size() == 1);
                const auto* cmd = std::get_if<ActSimCommand>(&toggle.actions.front());
                REQUIRE(cmd != nullptr);
                const auto* raw = std::get_if<anno::sim::LegacyRawCmd>(&cmd->body);
                REQUIRE(raw != nullptr);
                CHECK(raw->type == anno::sim::kWireSetGolondrina);
                REQUIRE(raw->payload.size() == 1);
                CHECK(raw->payload.front() == (enabled ? 0u : 1u));
            }
        }
        mp.is_host = false;
        CHECK(click(490, 380).actions.empty());
    }
}

TEST_CASE("ui: reworked Multiplayer Home/Lobby tabs and road settings render cleanly at 1024x768 and 1280x720") {
    for (const auto [w, h] : {std::pair{1024, 768}, std::pair{1280, 720}}) {
        anno::assets::Rgba target;
        target.width = static_cast<std::uint16_t>(w);
        target.height = static_cast<std::uint16_t>(h);
        target.pixels.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u, 0u);
        UiState st;
        GameHudView game;
        MpHudView mp;
        mp.active = true;
        mp.is_host = true;
        mp.local_seat = 0;
        mp.local_endpoint_text = "192.168.1.10:15030";
        mp.config.any_side_road_access = true;
        for (std::uint8_t i = 0; i < 5; ++i) {
            anno::net::LobbySeat s;
            s.seat_index = i;
            s.kind = i == 0 ? anno::net::SeatKind::Human
                            : (i < 3 ? anno::net::SeatKind::Ai : anno::net::SeatKind::Open);
            s.name = i == 0 ? "HostGov" : ("AI Baron " + std::to_string(i));
            s.colour = i;
            s.ready = (i == 0);
            mp.seats.push_back(s);
        }

        // MultiplayerHome
        st.screen = AppScreen::MultiplayerHome;
        CHECK(render_and_handle_ui(target, st, game, mp, UiInput{}, 100).any_drawn);

        // MultiplayerLobby Tab 0 (World & Map) & Tab 1 (Rules & Gameplay) — Host & Client
        st.screen = AppScreen::MultiplayerLobby;
        for (bool is_host : {true, false}) {
            mp.is_host = is_host;
            for (const std::uint8_t tab : {std::uint8_t{0u}, std::uint8_t{1u}, std::uint8_t{2u}}) {
                st.mp_lobby_settings_tab = tab;
                CHECK(render_and_handle_ui(target, st, game, mp, UiInput{}, 200).any_drawn);
            }
        }

        // Settings Water / Gfx tab with both new road checkboxes
        st.screen = AppScreen::InGame;
        st.overlay = InGameOverlay::InGameMenu;
        st.menu_tab = InGameMenuTab::GraphicsWater;
        st.graphics.show_road_markers = false;
        st.graphics.any_side_road_access = true;
        CHECK(render_and_handle_ui(target, st, game, mp, UiInput{}, 300).any_drawn);
    }

    // Version string stamped by CMake and non-empty
    CHECK(std::string_view(kAppVersion).size() >= 2u);
    CHECK(kAppVersion[0] == 'v');

    // Clipboard copy/paste & ip:port auto-split in text_field / Multiplayer Home / Lobby
    {
        std::string ip = "127.0.0.1";
        std::string port = "15030";
        split_ip_and_port("  192.168.1.42:15044 \r\n", ip, port);
        CHECK(ip == "192.168.1.42");
        CHECK(port == "15044");

        // Clicking an unfocused field selects all; Ctrl+V immediately replaces existing text.
        anno::assets::Rgba target;
        target.width = 400;
        target.height = 120;
        target.pixels.assign(static_cast<std::size_t>(target.width) * target.height * 4u, 0u);
        UiCanvas c(target);
        bool focused = false;
        bool sel_all = false;
        c.set_text_select_all(&sel_all);
        std::string val = "127.0.0.1";
        const Rect fld{40, 40, 220, 28};
        UiInput click_in;
        click_in.mouse_x = 80;
        click_in.mouse_y = 54;
        click_in.mouse_clicked = true;
        (void)c.text_field(fld, val, "IP", focused, click_in, 64);
        CHECK(focused);
        CHECK(sel_all);

        UiInput paste_in;
        paste_in.paste_text = " 10.0.0.88\n";
        CHECK(c.text_field(fld, val, "IP", focused, paste_in, 64));
        CHECK(val == "10.0.0.88");
        CHECK_FALSE(sel_all);

        UiInput copy_in;
        copy_in.key_copy = true;
        (void)c.text_field(fld, val, "IP", focused, copy_in, 64);
        CHECK(c.take_copy_request() == "10.0.0.88");

        UiInput cut_in;
        cut_in.key_cut = true;
        CHECK(c.text_field(fld, val, "IP", focused, cut_in, 64));
        CHECK(val.empty());
        CHECK(c.take_copy_request() == "10.0.0.88");
    }
}

TEST_CASE("ui: Continue in the main menu loads the newest save") {
    const auto dir = std::filesystem::temp_directory_path() / "open1503_continue_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto now = std::filesystem::file_time_type::clock::now();
    const std::string long_name(80, 'W');
    int age = 2; // seconds apart: the label shows only minutes
    for (const std::string& name : {std::string("A"), long_name, std::string("Imported")}) {
        const auto file = dir / (name + (name == "Imported" ? ".sav" : ".o153save"));
        std::ofstream(file) << "x";
        std::filesystem::last_write_time(file, now - std::chrono::seconds(age--));
    }
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(std::size_t{1280} * 720 * 4u, 0u);
    UiState st;
    st.screen = AppScreen::MainMenu;
    st.startup_name_prompt = false;
    st.game_source_choice = false; // as on Android
    UiInput click;
    click.mouse_x = 640;
    click.mouse_y = 720 / 2 - 255 - 24 + 96 + 46 + 38 + 19;
    click.mouse_clicked = true;
    st.saves = scan_save_slots(dir);
    REQUIRE(st.saves.size() == 3u);
    CHECK(st.saves[0].name == "Imported");
    const auto res = render_and_handle_ui(target, st, {}, {}, click, 100);
    REQUIRE(res.actions.size() == 1u);
    REQUIRE(std::holds_alternative<ActLoadSave>(res.actions[0]));
    CHECK(std::get<ActLoadSave>(res.actions[0]).file == dir / (long_name + ".o153save"));
    CHECK(st.screen == AppScreen::MainMenu);

    st.saves.clear(); // without a save the menu is as before
    click.mouse_y = 720 / 2 - 255 + 96 + 46 + 38 + 19;
    CHECK(render_and_handle_ui(target, st, {}, {}, click, 200).actions.empty());
    CHECK(st.screen == AppScreen::SingleplayerSetup);
    std::filesystem::remove_all(dir);
}

TEST_CASE("ui: a zoomed canvas leaves no gaps, clips in units and reports pixel rows") {
    anno::assets::Rgba img;
    img.width = 101;
    img.height = 61;
    img.pixels.assign(std::size_t{101} * 61 * 4u, 0u);
    UiCanvas c(img, 1.0f, 1.7f);
    for (int y = 0; y < c.height(); ++y) {
        for (int x = 0; x < c.width(); ++x) {
            c.fill_rect(Rect{x, y, 1, 1}, theme::kInk);
        }
    }
    CHECK(count_non_transparent(img) == std::size_t{101} * 61);
    CHECK(c.dirty_rows() == std::pair{0u, 61u});
    img.pixels.assign(img.pixels.size(), 0u);
    UiCanvas d(img, 1.0f, 2.0f);
    d.set_clip(Rect{5, 5, 10, 10});
    d.fill_rect(Rect{0, 0, 12, 100}, theme::kInk);
    CHECK(count_non_transparent(img) == 14u * 20u);
    CHECK(d.dirty_rows() == std::pair{10u, 30u});
}

TEST_CASE("ui: enlarged menus take clicks where they are drawn, and long lists of saves scroll") {
    anno::assets::Rgba target; // a phone
    target.width = 2400;
    target.height = 1080;
    target.pixels.assign(std::size_t{2400} * 1080 * 4u, 0u);
    UiState st;
    st.startup_name_prompt = false;
    st.max_zoom = 2.75f;
    for (int i = 1; i <= 25; ++i) {
        SaveSlotInfo s;
        s.name = "Save " + std::to_string(i);
        s.path = s.name + ".o153save";
        st.saves.push_back(s);
    }
    std::uint64_t ms = 100;
    const auto at = [&](float zoom, int x, int y, bool clicked, bool down) {
        UiInput in;
        in.mouse_x = static_cast<int>(static_cast<float>(x) * zoom);
        in.mouse_y = static_cast<int>(static_cast<float>(y) * zoom);
        in.mouse_clicked = clicked;
        in.mouse_down = down;
        return render_and_handle_ui(target, st, {}, {}, in, ms += 16);
    };
    // Main menu: 576 units high, so everything is 1.875 times its size.
    st.screen = AppScreen::MainMenu;
    auto res = at(1.875f, 640, 8 + 84 + 40 + 38 + 16, true, true);
    REQUIRE(res.actions.size() == 1u);
    CHECK(std::get<ActLoadSave>(res.actions[0]).file == "Save 1.o153save");

    // Load screen: 528 units high; the rows start at 84 and are 38 apart.
    const float z = 1080.0f / 528.0f;
    const int mid = static_cast<int>(std::ceil(2400.0f / z)) / 2;
    st.screen = AppScreen::LoadGame;
    (void)at(z, mid - 200, 84 + 38 * 6, true, true); // drag the rows up by four
    (void)at(z, mid - 200, 84 + 38 * 2, false, true);
    (void)at(z, mid - 200, 84 + 38 * 2, false, false);
    CHECK(st.save_scroll == 4);
    (void)at(z, mid - 200, 84, false, false); // released: moving on changes nothing
    CHECK(st.save_scroll == 4);
    (void)at(z, mid + 280, 84 + 330, true, true); // the end of the scroll bar
    CHECK(st.save_scroll == 25 - 9);
    (void)at(z, mid, 84, false, false);
    res = at(z, mid + 200, 84 + 38 * 8 + 16, true, true); // "Load" in the last row
    REQUIRE(res.actions.size() == 1u);
    CHECK(std::get<ActLoadSave>(res.actions[0]).file == "Save 25.o153save");

    st.saves.resize(3); // fewer saves than rows: back to the start, no bar
    (void)at(z, mid, 84, false, false);
    CHECK(st.save_scroll == 0);
}

TEST_CASE("The list of scenarios scrolls by dragging, by its bar and by wheel, a tap chooses") {
    using namespace anno::ui;
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(std::size_t{1280} * 720 * 4u, 0u);
    UiState st;
    st.startup_name_prompt = false;
    st.screen = AppScreen::ScenarioBrowser;
    st.scenarios.resize(50);
    st.scenario_selected = 0;
    std::uint64_t ms = 100;
    const auto at = [&](int x, int y, bool clicked, bool down, int wheel = 0) {
        UiInput in;
        in.mouse_x = x;
        in.mouse_y = y;
        in.mouse_clicked = clicked;
        in.mouse_down = down;
        in.wheel_y = wheel;
        (void)render_and_handle_ui(target, st, {}, {}, in, ms += 16);
    };
    // The panel starts at (290, 90), so the 13 rows of 28 units start at y 144.
    const auto row_y = [](int row) { return 144 + 28 * row + 13; };
    at(500, row_y(10), true, true);
    at(500, row_y(4), false, true);
    CHECK(st.scenario_scroll == 6);
    at(500, row_y(4), false, false);
    CHECK(st.scenario_scroll == 6);
    CHECK(st.scenario_selected == 0); // dragging chose nothing

    at(500, row_y(3), true, true);
    CHECK(st.scenario_selected == 0);
    at(500, row_y(3), false, false);
    CHECK(st.scenario_selected == 6 + 3);
    at(500, row_y(5), true, false); // pressed and released within one frame
    CHECK(st.scenario_selected == 6 + 5);

    at(955, row_y(12), true, true); // the end of the bar
    at(955, row_y(12), false, false);
    CHECK(st.scenario_scroll == 50 - 13);
    CHECK(st.scenario_selected == 6 + 5);
    at(500, row_y(2), false, false, 4);
    CHECK(st.scenario_scroll < 50 - 13);

    st.scenarios.resize(5); // all fit: no bar, and pressing is enough
    at(500, row_y(2), true, true);
    CHECK(st.scenario_scroll == 0);
    CHECK(st.scenario_selected == 2);

    const auto play = [&] {
        UiInput in;
        in.mouse_x = 850;
        in.mouse_y = 596;
        in.mouse_clicked = true;
        return render_and_handle_ui(target, st, {}, {}, in, ms += 16).actions.size();
    };
    CHECK(play() == 1u); // not known yet
    st.scenario_errors = {"", "", "unsupported action", "", ""};
    CHECK(play() == 0u);
    at(500, row_y(3), true, true);
    CHECK(play() == 1u);
    if (const char* dir = std::getenv("OPEN1503_UI_DUMP_DIR")) {
        st.scenarios.resize(50);
        st.scenario_errors.assign(50, "");
        for (std::size_t i : {1u, 3u, 4u, 8u}) {
            st.scenario_errors[i] = "unsupported action";
        }
        for (std::size_t i = 0; i < st.scenarios.size(); ++i) {
            st.scenarios[i].category = "0100Example";
            st.scenarios[i].name = "Mission " + std::to_string(i + 1);
        }
        for (const bool german : {false, true}) {
            st.language = german ? UiLanguage::German : UiLanguage::English;
            set_active_language(st.language);
            at(500, row_y(2), false, false);
            std::ofstream out(std::string(dir) + (german ? "/08_scenarios_de.ppm"
                                                        : "/08_scenarios_en.ppm"),
                              std::ios::binary);
            out << "P6\n1280 720\n255\n";
            for (std::size_t i = 0; i < target.pixels.size(); i += 4) {
                out.write(reinterpret_cast<const char*>(&target.pixels[i]), 3);
            }
        }
        set_active_language(UiLanguage::English);
    }
}

TEST_CASE("German messages and names of the original's English Texte.dat") {
    using namespace anno::ui;
    set_active_language(UiLanguage::English);
    CHECK(tr_message("Load failed: no file") == "Load failed: no file");
    set_active_language(UiLanguage::German);
    CHECK(tr_message("Load failed: no file") == "Laden fehlgeschlagen: no file");
    CHECK(tr_message("Units boarding ship.") == "Einheiten gehen an Bord.");
    CHECK(tr_message("something else") == "something else");
    UiState st;
    st.push_toast("Units boarding ship.", 0);
    REQUIRE(st.toasts.size() == 1);
    CHECK(st.toasts.front().text == "Einheiten gehen an Bord.");
    set_active_language(UiLanguage::English);
    // Windows-1252, as the file and the original's fonts are; its doubled and trailing spaces.
    CHECK(original_text("Hunting lodge") == "Jagdh\xFCtte");
    CHECK(original_text("Large shipyard") == "Gro\xDF" "e Werft");
    CHECK(original_text("Damaged  market building") == original_text("Damaged market building"));
    CHECK(original_text("Gold mine ") == "Goldmine");
    CHECK(original_text("no such name") == "no such name");
}

TEST_CASE("ui: Main Menu settings modal blocks click-through and prune_toasts is non-FIFO") {
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(static_cast<std::size_t>(target.width) * target.height * 4u, 0u);

    UiState st;
    st.screen = AppScreen::MainMenu;
    st.overlay = InGameOverlay::InGameMenu;
    st.menu_tab = InGameMenuTab::GraphicsWater;
    GameHudView game;
    MpHudView mp;

    // Click right on Main Menu's "Exit to Desktop" button region while Settings modal is open.
    UiInput click;
    click.mouse_x = 1280 / 2;
    click.mouse_y = 720 / 2 + 190;
    click.mouse_clicked = true;
    auto r = render_and_handle_ui(target, st, game, mp, click, 1000);
    bool emitted_quit = false;
    for (const auto& act : r.actions) {
        if (std::holds_alternative<ActQuit>(act)) {
            emitted_quit = true;
        }
    }
    CHECK_FALSE(emitted_quit);

    // Long toast at front must not prevent shorter toast behind it from expiring.
    st.push_toast("Long notice", 1000, false, 12000);
    st.push_toast("Short notice", 1000, false, 2000);
    REQUIRE(st.toasts.size() == 2u);
    st.prune_toasts(4000);
    REQUIRE(st.toasts.size() == 1u);
    CHECK(st.toasts.front().text == "Long notice");
}

TEST_CASE("ui: 4-stage wildlife density bar defaults to Faithful, editable outside game, locked in-game") {
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(std::size_t{1280} * 720 * 4u, 0u);
    UiState st;
    GameHudView game;
    MpHudView mp;
    const auto click = [&](int x, int y) {
        UiInput in;
        in.mouse_x = x;
        in.mouse_y = y;
        in.mouse_clicked = true;
        return render_and_handle_ui(target, st, game, mp, in, 200);
    };

    // 1. Defaults to Faithful (1) everywhere.
    CHECK(st.graphics.wildlife_density == 1u);
    CHECK(st.endless_params.wildlife_density == 1u);

    // 2. Main Menu no longer exposes a Wildlife control below Exit to Desktop.
    st.screen = AppScreen::MainMenu;
    st.overlay = InGameOverlay::None;
    {
        const auto r_below = click(640, 601);
        CHECK(st.graphics.wildlife_density == 1u);
        CHECK(r_below.actions.empty());
    }

    // 3. Settings modal from Main Menu (!in_game) cycles Wildlife Density (matching Language:).
    // Settings 1280x720: p=(220,80,840,560), body=(240,160,800,344), x=262, bw=756.
    // Wildlife cycle_button at (262, 528, 366, 28) -> button right half around x=480, y=542.
    st.screen = AppScreen::MainMenu;
    st.overlay = InGameOverlay::InGameMenu;
    st.menu_tab = InGameMenuTab::GraphicsWater;
    {
        const auto r2 = click(605, 542);
        CHECK(st.graphics.wildlife_density == 2u);
        CHECK(st.endless_params.wildlife_density == 2u);
        CHECK(std::ranges::any_of(r2.actions, [](const auto& a) {
            const auto* g = std::get_if<ActApplyGraphics>(&a);
            return g != nullptr && g->settings.wildlife_density == 2u;
        }));
    }

    // 4. Inside an active game (AppScreen::InGame), Settings Wildlife Density is strictly read-only.
    st.screen = AppScreen::InGame;
    st.overlay = InGameOverlay::InGameMenu;
    st.menu_tab = InGameMenuTab::GraphicsWater;
    game.wildlife_density = 1u;
    for (int sx : {380, 480, 560}) {
        const auto locked_r = click(sx, 542);
        CHECK(st.graphics.wildlife_density == 2u);
        CHECK(locked_r.actions.empty());
    }

    // 5. Endless Setup uses matching dark-brown cycle_button and propagates to ActStartEndless.
    // 1280x720 SP Setup: p=(142,40,620,640), x=170, rw=564, wildlife cycle_button y=581..611.
    st.screen = AppScreen::SingleplayerSetup;
    st.overlay = InGameOverlay::None;
    st.sp_player_colour = 0u;
    st.endless_params.wildlife_density = 1u;
    (void)click(710, 597); // Faithful (1) -> More (2)
    (void)click(710, 597); // More (2) -> Lush (3)
    CHECK(st.endless_params.wildlife_density == 3u);
    const auto start = click(580, 648);
    REQUIRE(start.actions.size() == 1u);
    REQUIRE(std::holds_alternative<ActStartEndless>(start.actions.front()));
    CHECK(std::get<ActStartEndless>(start.actions.front()).params.wildlife_density == 3u);

    // 5b. "<" and ">" beside the number of parties, around at both ends (row y=123..149).
    st.endless_params.player_count = 2u;
    (void)click(710, 136);
    CHECK(st.endless_params.player_count == 3u);
    (void)click(550, 136); // the number itself is no button
    CHECK(st.endless_params.player_count == 3u);
    (void)click(390, 136);
    (void)click(390, 136);
    CHECK(st.endless_params.player_count == 1u);
    (void)click(390, 136);
    CHECK(st.endless_params.player_count == anno::sim::kMaxEndlessPlayers);
    (void)click(710, 136);
    CHECK(st.endless_params.player_count == 1u);

    // The rows below work alike, 33 apart: once forward, then twice back.
    {
        using namespace anno::sim;
        auto& ep = st.endless_params;
        const EndlessGenParams def = ep;
        const auto click_rows = [&](int x) {
            for (int row = 1; row <= 7; ++row) {
                (void)click(x, 136 + 33 * row);
            }
        };
        click_rows(710);
        CHECK(ep.map_size == GenMapSize::Large);
        CHECK(ep.island_size == GenIslandSize::Large);
        CHECK(ep.island_density == GenIslandDensity::Many);
        CHECK(ep.resources == GenResources::Plenty);
        CHECK(ep.start_mode == GenStartMode::Together);
        CHECK(ep.pirates == GenPirates::Aggressive);
        CHECK(ep.starting_gold == 80000);
        click_rows(390);
        click_rows(390);
        CHECK(ep.map_size == GenMapSize::Small);
        CHECK(ep.island_size == GenIslandSize::Small);
        CHECK(ep.island_density == GenIslandDensity::Few);
        CHECK(ep.resources == GenResources::Scarce);
        CHECK(ep.start_mode == GenStartMode::Together);
        CHECK(ep.pirates == GenPirates::None);
        CHECK(ep.starting_gold == 20000);
        click_rows(390); // around from the first to the last
        CHECK(ep.map_size == GenMapSize::Huge);
        CHECK(ep.pirates == GenPirates::Aggressive);
        CHECK(ep.starting_gold == 80000);
        ep = def;
    }

    // 5c. The setup's second page: fires, droughts and the demolition refund.
    CHECK(st.endless_params.gameplay == anno::sim::GameplayRules{});
    (void)click(410, 648);
    REQUIRE(st.sp_setup_rules);
    (void)click(710, 107);
    (void)click(710, 177);
    (void)click(710, 247);
    const anno::sim::GameplayRules chosen{anno::sim::kFiresFrequent, 0u, 25u};
    CHECK(st.endless_params.gameplay == chosen);
    const anno::sim::WorldChoices usual{2u, 1u, 0u};
    CHECK(st.endless_params.choices == usual);
    (void)click(710, 317);
    (void)click(430, 387);
    (void)click(710, 457);
    const anno::sim::WorldChoices picked{st.endless_params.ai_mode != 0u ? std::uint8_t{3u}
                                                                         : std::uint8_t{2u},
                                         0u, 1u};
    CHECK(st.endless_params.choices == picked);
    st.endless_params.enhanced_rules = false; // no fires and no improved AI there
    (void)click(710, 107);
    (void)click(710, 317);
    CHECK(st.endless_params.gameplay == chosen);
    CHECK(st.endless_params.choices == picked);
    st.endless_params.enhanced_rules = true;
    (void)click(430, 247); // "<" goes back: none, then around to everything
    (void)click(430, 247);
    CHECK(st.endless_params.gameplay.demolish_refund == 100u);
    (void)click(710, 247);
    (void)click(710, 247);
    CHECK(st.endless_params.gameplay == chosen);
    const auto start_rules = click(580, 648);
    REQUIRE(start_rules.actions.size() == 1u);
    CHECK(std::get<ActStartEndless>(start_rules.actions.front()).params.gameplay == chosen);
    CHECK(std::get<ActStartEndless>(start_rules.actions.front()).params.choices == picked);
    (void)click(410, 648);
    CHECK_FALSE(st.sp_setup_rules);

    // 6. MP Lobby Tab 0 Row 7 uses matching [ < ] Value [ > ] stepper: clients cannot edit;
    //    host clicks '>' button (right edge of row 7) to increment and emit ActLobbyConfig.
    st.screen = AppScreen::MultiplayerLobby;
    st.mp_lobby_settings_tab = 0u;
    mp.active = true;
    mp.config.wildlife_density = 1u;
    mp.is_host = false;
    CHECK(click(1070, 478).actions.empty());
    mp.is_host = true;
    const auto mp_chg = click(1070, 478);
    REQUIRE(mp_chg.actions.size() == 1u);
    REQUIRE(std::holds_alternative<ActLobbyConfig>(mp_chg.actions.front()));
    CHECK(std::get<ActLobbyConfig>(mp_chg.actions.front()).config.wildlife_density == 2u);

    // 7. Render all 5 wildlife-bar screens in EN & DE at 1280x720 (1.0x / 1080p@1.5x) and
    //    1092x614 (768p@1.25x) to verify zero crashes/clipping; optionally dump PPMs for visual QA.
    const char* dump_dir = std::getenv("OPEN1503_UI_DUMP_DIR");
    auto dump_ppm = [&](const std::string& name, const anno::assets::Rgba& img) {
        if (dump_dir == nullptr || *dump_dir == '\0') {
            return;
        }
        std::filesystem::create_directories(dump_dir);
        std::ofstream f(std::filesystem::path(dump_dir) / (name + ".ppm"), std::ios::binary);
        if (!f) {
            return;
        }
        const std::string hdr =
            "P6\n" + std::to_string(img.width) + " " + std::to_string(img.height) + "\n255\n";
        f.write(hdr.data(), static_cast<std::streamsize>(hdr.size()));
        std::vector<char> rgb(static_cast<std::size_t>(img.width) * img.height * 3u);
        for (std::size_t i = 0; i < static_cast<std::size_t>(img.width) * img.height; ++i) {
            rgb[i * 3u + 0u] = static_cast<char>(img.pixels[i * 4u + 0u]);
            rgb[i * 3u + 1u] = static_cast<char>(img.pixels[i * 4u + 1u]);
            rgb[i * 3u + 2u] = static_cast<char>(img.pixels[i * 4u + 2u]);
        }
        f.write(rgb.data(), static_cast<std::streamsize>(rgb.size()));
    };
    for (const UiLanguage lang : {UiLanguage::English, UiLanguage::German}) {
        const std::string ltag = (lang == UiLanguage::German) ? "de" : "en";
        for (const auto [vw, vh] :
             std::array<std::pair<std::uint16_t, std::uint16_t>, 2>{{{1280u, 720u}, {1092u, 614u}}}) {
            anno::assets::Rgba fb;
            fb.width = vw;
            fb.height = vh;
            fb.pixels.assign(static_cast<std::size_t>(vw) * vh * 4u, 0u);
            const std::string rtag =
                ltag + "_" + std::to_string(vw) + "x" + std::to_string(vh);

            UiState s;
            s.language = lang;
            s.graphics.wildlife_density = 1u;
            s.endless_params.wildlife_density = 2u;
            s.sp_player_colour = 0u;
            GameHudView g;
            g.wildlife_density = 1u;
            MpHudView m;
            m.active = true;
            m.is_host = true;
            m.config.wildlife_density = 3u;
            anno::net::LobbySeat hs{};
            hs.seat_index = 0;
            hs.kind = anno::net::SeatKind::Human;
            hs.name = "Governor";
            hs.colour = 0;
            hs.connected = true;
            hs.ready = true;
            m.seats.push_back(std::move(hs));

            s.screen = AppScreen::MainMenu;
            s.overlay = InGameOverlay::None;
            CHECK(render_and_handle_ui(fb, s, g, m, UiInput{}, 300).any_drawn);
            dump_ppm("01_main_" + rtag, fb);

            s.overlay = InGameOverlay::InGameMenu;
            s.menu_tab = InGameMenuTab::GraphicsWater;
            CHECK(render_and_handle_ui(fb, s, g, m, UiInput{}, 300).any_drawn);
            dump_ppm("02_settings_main_" + rtag, fb);

            s.screen = AppScreen::InGame;
            std::fill(fb.pixels.begin(), fb.pixels.end(), std::uint8_t{28u});
            CHECK(render_and_handle_ui(fb, s, g, m, UiInput{}, 300).any_drawn);
            dump_ppm("03_settings_ingame_locked_" + rtag, fb);

            s.screen = AppScreen::SingleplayerSetup;
            s.overlay = InGameOverlay::None;
            CHECK(render_and_handle_ui(fb, s, g, m, UiInput{}, 300).any_drawn);
            dump_ppm("04_endless_setup_" + rtag, fb);
            s.sp_setup_rules = true;
            CHECK(render_and_handle_ui(fb, s, g, m, UiInput{}, 300).any_drawn);
            dump_ppm("04b_endless_setup_rules_" + rtag, fb);

            s.screen = AppScreen::MultiplayerLobby;
            s.mp_lobby_settings_tab = 0u;
            CHECK(render_and_handle_ui(fb, s, g, m, UiInput{}, 300).any_drawn);
            dump_ppm("05_mp_lobby_" + rtag, fb);

            s.mp_lobby_settings_tab = 2u;
            CHECK(render_and_handle_ui(fb, s, g, m, UiInput{}, 300).any_drawn);
            dump_ppm("05b_mp_lobby_accidents_" + rtag, fb);
            s.mp_lobby_settings_tab = 0u;

            m.is_host = false;
            CHECK(render_and_handle_ui(fb, s, g, m, UiInput{}, 300).any_drawn);
            dump_ppm("06_mp_lobby_client_" + rtag, fb);
        }
    }
    set_active_language(UiLanguage::English);
}

TEST_CASE("ui: mission goals, story texts one after another, then the result") {
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(static_cast<std::size_t>(target.width) * target.height * 4, 0);
    UiState st;
    st.screen = AppScreen::InGame;
    st.use_he_hud = true;
    GameHudView game;
    MpHudView mp;
    std::string longer;
    for (int i = 0; i < 400; ++i) {
        longer += "word ";
    }
    game.mission_lines = {{"The task", MissionLine::Mark::Text},
                          {"Build a city", MissionLine::Mark::Open},
                          {longer, MissionLine::Mark::Done}};
    st.overlay = InGameOverlay::MissionPanel;
    auto r = render_and_handle_ui(target, st, game, mp, {}, 100);
    CHECK(r.captures_mouse);
    UiInput wheel;
    wheel.mouse_x = 640;
    wheel.mouse_y = 360;
    wheel.wheel_y = -3;
    (void)render_and_handle_ui(target, st, game, mp, wheel, 200);
    CHECK(st.mission_scroll == 3);
    UiInput close;
    close.mouse_clicked = true;
    close.mouse_x = 640 + 320 - 60; // the panel is 640 x 440 in the middle
    close.mouse_y = 360 + 220 - 28;
    (void)render_and_handle_ui(target, st, game, mp, close, 300);
    CHECK(st.overlay == InGameOverlay::None);

    st.mission_scroll = 0;
    st.mission_texts = {"First", "Second"};
    game.mission_over = game.local_player_victorious = true;
    UiInput ok;
    ok.mouse_clicked = true;
    ok.mouse_x = 640;
    ok.mouse_y = 360 + 70 - 30; // one line of text: 140 high
    for (const std::size_t left : {std::size_t{1}, std::size_t{0}}) {
        CHECK(st.story_open());
        CHECK_FALSE(st.result_open(game));
        r = render_and_handle_ui(target, st, game, mp, ok, 400);
        CHECK(r.captures_mouse);
        REQUIRE(st.mission_texts.size() == left);
    }
    CHECK(st.result_open(game));
    r = render_and_handle_ui(target, st, game, mp, {}, 500);
    CHECK(r.captures_mouse);
}

TEST_CASE("The campaign goes on with the next mission, and any mission can be chosen") {
    using namespace anno::ui;
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(std::size_t{1280} * 720 * 4u, 0u);
    UiState st;
    st.startup_name_prompt = false;
    st.screen = AppScreen::ScenarioBrowser;
    st.scenarios.resize(4);
    for (std::size_t i = 0; i < 4; ++i) {
        st.scenarios[i].category = i == 0 ? "0010SingleEndlos" : "0100Kampagne01";
        st.scenarios[i].name = i == 0 ? "first" : "S01_0" + std::to_string(i) + "_01";
        st.scenarios[i].path = st.scenarios[i].name + ".sze";
        st.scenarios[i].endless = i == 0;
    }
    CHECK(st.next_mission() == 1u);
    st.campaign_won = {"S01_01_01", "S01_03_01"};
    CHECK(st.next_mission() == 2u);
    CHECK(st.next_mission("S01_02_01") == 3u);
    CHECK_FALSE(st.next_mission("S01_03_01"));

    std::uint64_t ms = 100;
    GameHudView game;
    const auto click = [&](int x, int y) {
        UiInput in;
        in.mouse_x = x;
        in.mouse_y = y;
        in.mouse_clicked = true;
        in.mouse_down = true;
        std::string started;
        for (const auto& act : render_and_handle_ui(target, st, game, {}, in, ms += 16).actions)
            if (const auto* s = std::get_if<ActStartScenario>(&act))
                started = s->file.string();
        return started;
    };
    CHECK(click(640, 142 + 336 + 20) == "S01_02_01.sze"); // continue
    CHECK(st.scenario_tab == 0);
    CHECK(st.scenario_selected == 2); // the next mission
    CHECK(click(500, 144 + 34 + 28 * 2 + 13).empty());
    CHECK(st.scenario_selected == 3); // won already, still free to choose
    (void)click(800, 90 + 65); // the second tab
    CHECK(st.scenario_tab == 2);
    CHECK(st.scenario_selected == 0);
    CHECK(click(890, 90 + 540 - 34) == "first.sze");
    (void)click(400, 90 + 65);
    (void)click(500, 144 + 34 + 28 * 2 + 13);
    CHECK(click(890, 90 + 540 - 34) == "S01_03_01.sze");
    st.campaign_won = {"S01_01_01", "S01_02_01", "S01_03_01"};
    CHECK_FALSE(st.next_mission());
    CHECK(click(640, 142 + 336 + 20).empty());

    st.screen = AppScreen::InGame;
    game.mission_over = game.local_player_victorious = true;
    game.campaign_mission = "S01_02_01";
    CHECK(click(640, 360 + 115 - 38) == "S01_03_01.sze"); // the next one from the result
    game.campaign_mission = "S01_03_01";
    CHECK(click(640, 360 + 115 - 38).empty()); // the last one offers the saved games
    CHECK(st.overlay == InGameOverlay::InGameMenu);
}

TEST_CASE("The trade route window: ports both ways, goods to choose from, every stop in reach") {
    using namespace anno::ui;
    using namespace anno::sim;
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(std::size_t{1280} * 720 * 4u, 0u);
    UiState st;
    st.startup_name_prompt = false;
    st.screen = AppScreen::InGame;
    st.overlay = InGameOverlay::TradeRoutePanel;
    GameHudView game;
    for (std::uint32_t i = 0; i < 3; ++i) {
        CityHudInfo city;
        city.ref = CityRef{IslandId{i}, CityNo{1}};
        city.name = "City " + std::to_string(i + 1);
        city.kontor_id = BuildingId{101 + i};
        game.own_cities.push_back(city);
    }
    ShipHudInfo ship;
    ship.id = FigureId{7};
    ship.is_own = true;
    ship.label = "Trader";
    game.selected_ship = ship;
    game.trade_goods = {{31u, "Gew\xC3\xBCrze"}, {30u, "Tabak"}};
    std::uint64_t ms = 100;
    const auto click = [&](int x, int y, int wheel = 0) {
        UiInput in;
        in.mouse_x = x;
        in.mouse_y = y;
        in.mouse_clicked = in.mouse_down = wheel == 0;
        in.wheel_y = wheel;
        auto r = render_and_handle_ui(target, st, game, {}, in, ms += 16);
        (void)render_and_handle_ui(target, st, game, {}, {}, ms += 16);
        return r;
    };
    (void)click(5, 700);
    REQUIRE(st.route_draft_stops.size() == 2);
    // The panel is at (320, 66), 640 x 588; the goods row at y 164, the stops from y 196 on.
    const int x = 334, goods_y = 66 + 42 + 20 + 30 + 6 + 13, list_y = goods_y - 13 + 32;
    CHECK(st.route_draft_stops[0].warehouse.v == 101);
    (void)click(x + 28 + 10, list_y + 16);
    CHECK(st.route_draft_stops[0].warehouse.v == 103); // back from the first to the last
    (void)click(x + 28 + 190, list_y + 16);
    CHECK(st.route_draft_stops[0].warehouse.v == 101);

    (void)click(x + 100, goods_y);
    CHECK(st.route_good_open);
    (void)click(x + 153 + 20, goods_y + 32); // the second good, tobacco
    CHECK_FALSE(st.route_good_open);
    CHECK(st.route_tons == 10);
    (void)click(x + 480, goods_y);
    (void)click(x + 340, goods_y);
    CHECK(st.route_tons == 19);
    (void)click(x + 300, list_y + 16);
    REQUIRE(st.route_draft_stops[0].actions.size() == 1);
    CHECK(st.route_draft_stops[0].actions[0].goods == 30);
    CHECK(st.route_draft_stops[0].actions[0].tons == 19);
    (void)click(x + 20, list_y + 45); // a click on an order removes it
    CHECK(st.route_draft_stops[0].actions.empty());

    (void)click(x + 270, list_y + 16); // "v": the first stop becomes the second
    CHECK(st.route_draft_stops[1].warehouse.v == 101);
    (void)click(x + 246, list_y + 98 + 16); // "^": and back
    CHECK(st.route_draft_stops[0].warehouse.v == 101);

    for (int i = 0; i < 6; ++i)
        (void)click(x + 460, 66 + 42 + 20 + 12);
    REQUIRE(st.route_draft_stops.size() == 8);
    CHECK(st.route_scroll == 4); // the new stop is shown
    (void)click(x + 300, list_y + 3 * 98 + 16);
    CHECK(st.route_draft_stops[7].actions.size() == 1);
    (void)click(x + 200, list_y + 100, 9);
    CHECK(st.route_scroll == 0);
    const auto r = click(x + 100, 66 + 588 - 23);
    REQUIRE(r.actions.size() == 1);
    const auto* sent = std::get_if<ActSimCommand>(&r.actions[0]);
    REQUIRE(sent != nullptr);
    CHECK(std::get<AssignFreightRouteCmd>(sent->body).stops.size() == 8);
}

TEST_CASE("ui: game folder selector, scenario browser/HUD, research queue badges, ellipsis & right-panel scroll") {
    set_active_language(UiLanguage::English);
    anno::assets::Rgba target;
    target.width = 1280;
    target.height = 720;
    target.pixels.assign(1280u * 720u * 4u, 24u);

    const char* dump_dir = std::getenv("OPEN1503_UI_DUMP_DIR");
    auto dump_ppm = [&](const std::string& name, const anno::assets::Rgba& img) {
        if (dump_dir == nullptr || *dump_dir == '\0') {
            return;
        }
        std::filesystem::create_directories(dump_dir);
        std::ofstream f(std::filesystem::path(dump_dir) / (name + ".ppm"), std::ios::binary);
        if (!f) return;
        const std::string hdr =
            "P6\n" + std::to_string(img.width) + " " + std::to_string(img.height) + "\n255\n";
        f.write(hdr.data(), static_cast<std::streamsize>(hdr.size()));
        std::vector<char> rgb(static_cast<std::size_t>(img.width) * img.height * 3u);
        for (std::size_t i = 0; i < static_cast<std::size_t>(img.width) * img.height; ++i) {
            rgb[i * 3u + 0u] = static_cast<char>(img.pixels[i * 4u + 0u]);
            rgb[i * 3u + 1u] = static_cast<char>(img.pixels[i * 4u + 1u]);
            rgb[i * 3u + 2u] = static_cast<char>(img.pixels[i * 4u + 2u]);
        }
        f.write(rgb.data(), static_cast<std::streamsize>(rgb.size()));
    };

    UiState st;
    GameHudView game;
    MpHudView mp;

    // 1. First-start Game Folder Selector modal renders cleanly with detected HE/GOG installs.
    st.screen = AppScreen::MainMenu;
    st.game_source_prompt = true;
    st.game_source_first_start = true;
    st.game_source_draft_valid = true;
    st.game_source_path_draft = "C:\\Program Files (x86)\\Ubisoft\\Anno 1503 - History Edition";
    st.detected_game_dirs = {
        {"C:\\Program Files (x86)\\Ubisoft\\Anno 1503 - History Edition", "History Edition (Ubisoft)"},
        {"E:\\Anno1503\\game\\app", "GOG Classic"}};
    auto r_src = render_and_handle_ui(target, st, game, mp, UiInput{}, 100);
    CHECK(r_src.any_drawn);
    CHECK(r_src.captures_mouse);
    dump_ppm("qa_01_game_source_modal", target);
    st.game_source_prompt = false;

    // 2. Scenario Browser with category tabs & Campaign / Singleplayer entries.
    st.screen = AppScreen::ScenarioBrowser;
    st.scenarios = {
        {"0100Kampagne01", "S01_01_01", "Campaign 1: Discovery", "Scenes/S01_01_01.sze", false, false},
        {"0200Single", "single30", "The Pirate Cove", "Scenes/single30.sze", false, false},
        {"0005Tutorial", "01Discover01", "Discovery Tutorial", "Scenes/01Discover01.sze", false, false}};
    std::fill(target.pixels.begin(), target.pixels.end(), std::uint8_t{20u});
    auto r_scen = render_and_handle_ui(target, st, game, mp, UiInput{}, 200);
    CHECK(r_scen.any_drawn);
    dump_ppm("qa_02_scenario_browser", target);

    // 3. Long city/ship ellipsis.
    st.screen = AppScreen::InGame;
    st.overlay = InGameOverlay::None;
    CityHudInfo cinfo;
    cinfo.ref = anno::sim::CityRef{anno::sim::IslandId{0}, anno::sim::CityNo{1}};
    cinfo.name = "Supercalifragilisticexpialidocious Harbour Settlement of New Amsterdam";
    cinfo.knowledge = 50;
    cinfo.knowledge_cap = 60;
    game.own_cities = {cinfo};
    ShipHudInfo sinfo;
    sinfo.id = anno::sim::FigureId{1};
    sinfo.kind = 1503;
    sinfo.label = "The Unbelievably Long Flagship Name That Must Truncate With Ellipsis";
    sinfo.owner = anno::sim::PlayerId{0};
    sinfo.is_own = true;
    game.selected_ship = sinfo;
    std::fill(target.pixels.begin(), target.pixels.end(), std::uint8_t{28u});
    auto r_hud = render_and_handle_ui(target, st, game, mp, UiInput{}, 300);
    CHECK(r_hud.any_drawn);
    dump_ppm("qa_03_long_names", target);

    // 4. Research Panel with active item + queued items (#1, #2) renders cleanly.
    st.overlay = InGameOverlay::ResearchPanel;
    st.research_category = 3u;
    game.research_items.clear();
    {
        ResearchItemInfo r0;
        r0.id = 49u; r0.category = 3u; r0.name = "Well"; r0.cost_knowledge = 10u; r0.cost_gold = 100u;
        r0.in_progress = true; r0.progress_pct = 55;
        ResearchItemInfo r1;
        r1.id = 51u; r1.category = 3u; r1.name = "Fire Brigade"; r1.cost_knowledge = 15u; r1.cost_gold = 200u;
        r1.can_research = true; r1.queue_pos = 1u;
        ResearchItemInfo r2;
        r2.id = 54u; r2.category = 3u; r2.name = "Hospital"; r2.cost_knowledge = 20u; r2.cost_gold = 350u;
        r2.can_research = true; r2.queue_pos = 2u;
        game.research_items = {r0, r1, r2};
    }
    std::fill(target.pixels.begin(), target.pixels.end(), std::uint8_t{28u});
    auto r_res = render_and_handle_ui(target, st, game, mp, UiInput{}, 400);
    CHECK(r_res.any_drawn);
    CHECK(r_res.captures_mouse);
    dump_ppm("qa_04_research_queue_badges", target);

    // 5. Diplomacy panel renders Mongolen + [Break Pact] + scrollbar & scrolls on mouse wheel.
    st.overlay = InGameOverlay::DiplomacyPanel;
    st.diplomacy_scroll = 0;
    game.diplomacy.clear();
    for (int i = 2; i <= 18; ++i) {
        DiplomacyPlayerRow dr;
        dr.id = anno::sim::PlayerId{static_cast<std::uint32_t>(i)};
        dr.name = (i == 2) ? "Mongolen" : ("Governor #" + std::to_string(i));
        dr.kind = (i == 2) ? 14u : 12u;
        dr.trade_pact = (i == 2 || i == 3);
        game.diplomacy.push_back(dr);
    }
    std::fill(target.pixels.begin(), target.pixels.end(), std::uint8_t{28u});
    auto r_dip0 = render_and_handle_ui(target, st, game, mp, UiInput{}, 495);
    CHECK(r_dip0.any_drawn);
    dump_ppm("qa_05_diplomacy_panel", target);

    UiInput wheel_in;
    wheel_in.mouse_x = 640;
    wheel_in.mouse_y = 360;
    wheel_in.wheel_y = -2;
    auto r_dip = render_and_handle_ui(target, st, game, mp, wheel_in, 500);
    CHECK(r_dip.any_drawn);
    CHECK(r_dip.captures_mouse);
    CHECK(st.diplomacy_scroll > 0);
}
