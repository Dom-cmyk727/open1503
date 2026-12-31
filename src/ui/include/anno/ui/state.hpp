// Shared UI state, read-only HUD view model, and typed UI actions for OPEN1503.
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

#include <anno/formats/game_source.hpp>
#include <anno/net/lan_discovery.hpp>
#include <anno/net/session.hpp>
#include <anno/render/iso.hpp>
#include <anno/sim/command.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/ids.hpp>
#include <anno/sim/world_gen.hpp>
#include <anno/ui/i18n.hpp>

namespace anno::ui {

enum class AppScreen : std::uint8_t {
    MainMenu = 0,
    SingleplayerSetup = 1,
    ScenarioBrowser = 2,
    LoadGame = 3,
    MultiplayerHome = 4,
    MultiplayerLobby = 5,
    InGame = 6,
};

enum class InGameOverlay : std::uint8_t {
    None = 0,
    InGameMenu = 1,
    KontorPanel = 2,
    ShipPanel = 3,
    DiplomacyPanel = 4,
    StatisticsPanel = 5,
    TradeRoutePanel = 6,
    ResearchPanel = 7,
    ChroniclePanel = 8,
    MissionPanel = 9,
};

enum class InGameMenuTab : std::uint8_t {
    Game = 0,
    SaveLoad = 1,
    Multiplayer = 2,
    GraphicsWater = 3,
    Audio = 4,
    Controls = 5,
};

struct GraphicsSettings {
    render::WaterStyle water_style = render::WaterStyle::Enhanced;
    bool wave_simulation = true;
    bool river_flow = true;
    float river_gain = 1.0f;
    float ui_scale = 1.0f;
    bool fullscreen = false;
    bool show_fps = true;
    bool show_road_markers = true;
    bool any_side_road_access = false;
    bool ragdolls = true; ///< the hit throws a killed soldier down, and smashes ships
    bool blood = false;   ///< and the soldier bleeds and loses limbs; needs `ragdolls`
    int fps_limit = 0;    ///< frames per second at most; 0 = as fast as the display
    bool battery_saver = false; ///< Android, with a limit of 60: 30 while nobody touches the screen
    bool log_gpu_times = false; ///< Android: GPU time per drawing step and CPU time per stage in the log
    bool vibration = true; ///< Android: a short tick when a long press, a building or a demolition takes effect
    int render_percent = 100; ///< Android: the picture's size as a share of the screen's pixels
    /// 4-stage wildlife population setting (0=Less, 1=Faithful default, 2=More, 3=Very High).
    /// Editable only outside an active game (Main Menu / Settings / Endless Setup).
    std::uint8_t wildlife_density = 1u;
};

struct AudioSettings {
    float master = 0.85f;
    float music = 0.60f;
    float sfx = 0.85f;
    float speech = 0.95f;
    bool muted = false;
    std::uint32_t speech_category_mask = 0x7FFu;
};

struct SaveSlotInfo {
    std::filesystem::path path;
    std::string name;
    std::uint64_t bytes = 0;
    std::string modified_label;
    std::filesystem::file_time_type modified{};
};

struct ToastNotice {
    std::string text;
    std::uint64_t expires_ms = 0;
    bool is_error = false;
};

struct EventLogEntry {
    std::uint64_t game_seconds = 0;
    std::string text;
    bool is_alert = false;
};

struct ResearchItemInfo {
    std::uint32_t id = 0;
    std::uint8_t category = 0; // 0 Weapons, 1 Military, 2 Maritime, 3 Civilian
    std::string name;
    std::uint32_t cost_knowledge = 0;
    std::uint32_t cost_gold = 100;
    std::uint8_t pre1 = 0;
    std::string prereq_name;
    bool requires_university = false;
    bool prereqs_met = true;
    bool can_research = false;
    bool in_progress = false;
    int progress_pct = 0;
    std::uint8_t queue_pos = 0; // 0 = not queued, 1+ = 1-based position in player's queue
    bool researched = false;
    std::uint8_t pre2 = 0;
    std::string blocker_reason;
};

// --- Read-only snapshots fed into the In-Game HUD panels ---

struct CityGoodRow {
    sim::GoodsId id = 0;
    std::string name;
    std::uint32_t tons = 0;
    std::uint32_t buy_target = 0;
    std::uint32_t sell_above = 0;
    std::uint32_t price = 50;
    std::uint32_t buy_price = 0;
    std::uint32_t sell_price = 0;
    std::uint32_t buy_slot = sim::kAppendIndex;
    std::uint32_t sell_slot = sim::kAppendIndex;
};

struct CityHudInfo {
    sim::CityRef ref;
    std::string name;
    std::int64_t population = 0;
    std::uint32_t capacity_tons = 50;
    std::int64_t sales = 0;
    std::int64_t upkeep = 0;
    std::int64_t trade_sales = 0;
    std::int64_t trade_purchases = 0;
    std::int64_t civil_cost = 0;
    std::int64_t military_cost = 0;
    int avg_happiness_pct = 80;
    bool deny_build_materials = false;
    bool deny_tools = false;
    bool deny_wood = false;
    bool deny_bricks = false;
    bool deny_marble = false;
    std::int32_t center_x = 0;
    std::int32_t center_y = 0;
    std::optional<sim::BuildingId> kontor_id;
    std::uint32_t active_trade_orders = 0;
    std::uint32_t discovered_ores = 0;
    std::uint32_t total_ores = 0;
    std::int64_t knowledge = 0;
    std::int64_t knowledge_cap = 0;
    std::uint32_t active_research_id = 0;
    int active_research_pct = 0;
    bool has_small_shipyard = false;
    bool has_large_shipyard = false;
    bool has_fortress = false;
    // Per-ship-class unlock status: [0]=1502 Sm.Trade, [1]=1505 Md.Trade, [2]=1503 Lg.Trade,
    // [3]=1504 Sm.War, [4]=1506 Md.War, [5]=1501 Lg.War
    std::array<bool, 6> ship_research_ok = {true, false, false, false, false, false};
    std::vector<std::string> fertilities;
    std::vector<CityGoodRow> goods;
    bool buy_slots_full = false;
    bool sell_slots_full = false;
    std::uint32_t buy_slot_limit = 6u;
    std::uint32_t sell_slot_limit = 4u;
    std::uint32_t trade_revision = 0u;
};

struct ShipHoldRow {
    std::uint32_t hold_index = 0;
    sim::GoodsId goods = 0;
    std::string name;
    std::uint32_t tons = 0;
};

struct ShipCrewRow {
    sim::FigureId id;
    std::uint32_t kind = 0;
    std::uint32_t slot = 0;
    std::uint32_t hp = 100;
    std::uint32_t max_hp = 100;
    std::string name;
};

struct ShipHudInfo {
    sim::FigureId id;
    std::size_t group_size = 1; // how many ships are selected together with this one
    std::uint32_t kind = 0;
    std::string label;
    sim::PlayerId owner;
    std::string owner_name;
    std::uint8_t owner_colour = 0;
    bool is_own = false;
    bool owner_is_human = false;
    std::uint32_t hp = 100;
    std::uint32_t max_hp = 100;
    std::uint32_t max_holds = 4;
    std::uint32_t hold_capacity_tons = 50;
    std::uint32_t max_crew_slots = 2;
    std::uint32_t cannons = 0;
    std::uint32_t max_cannons = 0;
    std::uint32_t upkeep = 0;
    std::int32_t tile_x = 0;
    std::int32_t tile_y = 0;
    bool has_order = false;
    bool has_freight_route = false;
    bool freight_suspended = false;
    bool freight_failed = false;
    std::string freight_reject_reason;
    std::uint32_t freight_stop_index = 0;
    std::uint64_t freight_cycles = 0;
    std::vector<sim::FreightStop> route_stops;
    std::vector<sim::TileXY> route_stop_tiles;
    bool can_found = false;
    bool nearby_shipyard = false;
    bool nearby_kontor_is_own = false;
    std::optional<sim::BuildingId> nearby_kontor;
    std::optional<sim::IslandId> nearby_island;
    std::string nearby_city_name;
    std::string nearby_kontor_owner_name;
    std::vector<CityGoodRow> nearby_city_goods;
    std::vector<ShipHoldRow> holds;
    std::vector<ShipCrewRow> crew_units;
};

struct BuildCatalogEntry {
    sim::TypeId type;
    std::uint8_t category = 0; // 0 Public, 1 Roads, 2 Farms, 3 Craft, 4 Coast, 5 Mines, 6 Military, 7 Decor
    std::string name;
    bool unlocked = false;
    bool is_road = false;
    std::uint32_t gold = 0;
    std::uint32_t tools = 0;
    std::uint32_t wood = 0;
    std::uint32_t bricks = 0;
    std::uint32_t marble = 0;
    std::uint32_t upkeep = 0;
    std::uint8_t footprint_w = 1;
    std::uint8_t footprint_h = 1;
    std::uint32_t influence_radius = 0;
    std::string unlock_req;
};

struct HouseNeedBar {
    std::string name;
    int pct = 0; // 0..100 live fulfillment
    bool forced = true;
    bool is_public = false;
};

/// Food and hides credited to the selected lodge in the last game minute.
/// Output slot badges show true local lodge stock (0 t, direct deposit); city stock is kept here
/// for the hover tooltip.
struct HuntHudInfo {
    std::array<std::string, 2> rates;
    std::array<bool, 2> storage_full{};
    std::array<std::uint32_t, 2> city_storage_tons{};
};

struct BuildingHudInfo {
    sim::BuildingId id;
    sim::CityRef city;
    sim::TypeId type;
    std::string name;
    std::string category_label;
    sim::PlayerId owner;
    std::string owner_name;
    std::uint8_t owner_colour = 0;
    bool is_own = false;
    bool owner_is_human = false;
    std::int32_t tile_x = 0;
    std::int32_t tile_y = 0;
    std::uint8_t rotation = 0;
    std::uint8_t footprint_w = 1;
    std::uint8_t footprint_h = 1;
    std::uint32_t influence_radius = 0;
    std::uint32_t upkeep = 0;
    bool has_production = false;
    bool is_market_stand = false;
    bool can_auto_plant_fields = false;
    bool auto_plant_is_forester = false;
    std::uint32_t auto_plant_count = 0;
    std::int64_t auto_plant_cost_gold = 0;
    std::string auto_plant_tooltip;
    bool auto_plant_pending = false;
    bool can_toggle_pause = false;
    bool production_paused = false;
    int efficiency_pct = -1;  // 0..100 live efficiency for output line 0, -1 if N/A
    int efficiency_pct2 = -1; // 0..100 live efficiency for output line 1 (SmallFarm/Hunter/Weapons), -1 if N/A
    std::string status_badge;
    int burning_hp_pct = -1; // what is left of the walls while the building burns, else -1
    std::optional<HuntHudInfo> hunt;
    sim::GoodsId toggle_goods = 0;
    std::string input_summary;
    std::string output_summary;
    std::vector<std::pair<sim::GoodsId, std::uint32_t>> input_goods_tons;
    std::vector<std::pair<sim::GoodsId, std::uint32_t>> output_goods_tons;
    std::vector<std::string> input_goods_names;
    std::vector<std::string> output_goods_names;
    std::vector<std::uint32_t> market_stand_prices;
    std::uint8_t market_price_tier = 1; // 0=Low, 1=Normal, 2=High
    bool has_second_line = false;
    bool line2_paused = false;
    sim::GoodsId toggle_goods2 = 0;
    std::string line2_output_summary;
    bool is_house = false;
    std::uint32_t tier = 0;
    std::uint32_t residents = 0;
    std::uint32_t max_residents = 8;
    std::uint32_t tier_total_residents = 0;
    int mood_index = 2; // 0 Angry .. 4 Ecstatic
    std::string mood_label;
    std::string upgrade_status_text; // Next-tier readiness derived from sim::upgrade_scores (U-15)
    std::string coverage_summary;    // Consumer search radius vs reachable service providers (U-15)
    std::string needs_summary;
    std::vector<HouseNeedBar> need_bars;
    std::vector<std::pair<sim::GoodsId, int>> house_need_goods;
    std::vector<std::pair<sim::GoodsId, int>> house_infra_goods;
    std::vector<std::string> house_need_names;
    std::vector<std::string> house_infra_names;
    bool is_inn = false;
    std::uint32_t inn_alcohol_x10 = 0; // tenths of a ton (e.g. 25 == 2.5t)
    std::uint32_t inn_sales_revenue = 0;
    bool is_quarry = false;
    sim::GoodsId quarry_good = 43u; // 43 Bricks/Stone or 44 Marble
    std::uint32_t quarry_claimed_entrances = 0;
    std::uint32_t quarry_total_entrances = 0;
    bool is_shipyard = false;
    bool is_large_shipyard = false;
    std::uint32_t shipyard_wood_t = 0;
    std::uint32_t shipyard_cloth_t = 0;
    std::uint32_t shipyard_ropes_t = 0;
    std::uint32_t shipyard_cannons_t = 0;
    // Per-ship-class research unlock: [0]=1502 Sm.Trade, [1]=1505 Md.Trade, [2]=1503 Lg.Trade,
    // [3]=1504 Sm.War, [4]=1506 Md.War, [5]=1501 Lg.War
    std::array<bool, 6> shipyard_ship_researched = {true, false, false, false, false, false};
    std::uint32_t shipyard_build_kind = 0;    // 0 = idle, else active ship figure kind
    std::uint32_t shipyard_build_cannons = 0; // cannons configured on ship under construction
    int shipyard_build_pct = 0;               // 0..100 vertical amber->green build progress bar
    std::optional<sim::FigureId> docked_damaged_ship;
    int docked_ship_hp_pct = 100;
    bool is_castle = false;
    bool is_school_or_university = false;
    bool is_university = false;
    std::int64_t city_knowledge = 0;
    std::int64_t city_knowledge_cap = 0;
    std::string active_research_name;
    int active_research_pct = 0;
    std::uint32_t city_capacity_tons = 50;
    bool is_market_or_kontor = false;
    bool is_trade_partner_kontor = false;
    std::string foreign_city_name;
    std::vector<CityGoodRow> foreign_trade_goods;
    std::optional<sim::FigureId> nearby_own_ship;
    std::string nearby_own_ship_name;
    bool deny_build_materials = false;
    bool deny_tools = false;
    bool deny_wood = false;
    bool deny_bricks = false;
    bool deny_marble = false;
};

struct MinimapIslandBox {
    std::int32_t x0 = 0;
    std::int32_t y0 = 0;
    std::uint32_t w = 0;
    std::uint32_t h = 0;
    std::uint32_t climate = 2;
    std::optional<std::uint8_t> owner_colour;
};

struct MinimapMarker {
    float tx = 0.0f;
    float ty = 0.0f;
    std::uint8_t kind = 0; // 0 own ship, 1 other ship, 2 ore deposit, 3 city
    std::uint8_t colour = 0;
};

struct MinimapHudView {
    std::uint32_t world_w = 512;
    std::uint32_t world_h = 512;
    float cam_tx = 256.0f;
    float cam_ty = 256.0f;
    float view_tiles_w = 40.0f;
    float view_tiles_h = 26.0f;
    std::vector<MinimapIslandBox> islands;
    std::vector<MinimapMarker> markers;
};

struct DiplomacyPlayerRow {
    sim::PlayerId id;
    std::string name;
    std::uint32_t kind = 8; // 8 human, 12 AI, 14 natives, 15 pirates, 16 Venice
    std::uint8_t colour = 0;
    bool alive = true;
    bool ai_takeover = false;
    bool at_war = false;
    bool trade_pact = false;
    bool alliance = false;
    std::uint8_t attitude = 50;        // 0..100 target standing toward local player
    std::uint8_t outgoing_offers = 0;  // bitmask: 1=Peace, 2=Trade, 4=Alliance
    std::uint8_t incoming_offers = 0;  // bitmask: 1=Peace, 2=Trade, 4=Alliance
    std::string tribute;               // what a mission asks the local player to pay them, or empty
    bool can_pay_tribute = false;
};

struct MpHudView {
    bool active = false;
    net::SessionPhase phase = net::SessionPhase::Idle;
    bool is_host = false;
    std::uint8_t local_seat = 0;
    std::uint16_t epoch = 1;
    std::uint64_t current_turn = 0;
    std::uint32_t resync_count = 0;
    std::uint32_t host_migrations = 0;
    bool paused = false;
    std::uint32_t speed_percent = 100;
    std::uint32_t effective_speed_percent = 100;
    bool speed_governed = false;
    std::string local_endpoint_text;
    std::string last_error;
    net::LobbyConfig config;
    std::vector<net::LobbySeat> seats;
    std::vector<net::ChatMessage> chat_log;
    std::vector<net::LanGameListing> lan_games;
};

struct OwnShipSummary {
    sim::FigureId id;
    std::string label;
    int hp_pct = 100;
    std::uint8_t owner_colour = 0;
};

struct StatsGoodRow {
    sim::GoodsId goods_id = 0;
    std::string name;
    std::uint8_t category = 0; // 0=Raw/Construction, 1=Needs/Luxury, 2=Weapons/Military
    float stock_tons = 0.0f;
    std::uint32_t capacity_tons = 0;
    float prod_live_tpm = 0.0f;
    float prod_max_tpm = 0.0f;
    float cons_workshop_tpm = 0.0f;
    float cons_pop_tpm = 0.0f;
    float net_struct_tpm = 0.0f;   // Instantaneous live balance: prod_live - cons_workshop - cons_pop
    float net_observed_tpm = 0.0f;
    bool has_observed_rate = false;
    std::int8_t live_trend = 0;    // +1 rising, -1 falling, 0 steady
    float predicted_delta_tons = 0.0f; // Unconstrained flow over horizon (proj_rate * horizon_min)
    float predicted_stock_tons = 0.0f;
    float minutes_to_empty = -1.0f; // < 0 if not declining
    float minutes_to_full = -1.0f;  // < 0 if not rising
    std::uint32_t producer_count = 0;
    std::uint32_t blocked_input_count = 0;
    std::uint32_t blocked_full_count = 0;
    int avg_eff_pct = 0;
    float proj_rate_tpm = 0.0f;        // Blended forecast rate (t/min) used to compute horizon forecast
    float projected_delta_tons = 0.0f; // Capacity-clamped delta (predicted_stock_tons - stock_tons)
    float observed_window_sec = 0.0f;
};

struct StatsCityFinanceRow {
    sim::CityRef ref;
    std::string name;
    std::int64_t population = 0;
    std::uint32_t capacity_tons = 0;
    int happiness_pct = 100;
    std::int64_t sales = 0;
    std::int64_t trade_sales = 0;
    std::int64_t trade_purchases = 0;
    std::int64_t civil_upkeep = 0;
    std::int64_t military_upkeep = 0;
    std::int64_t net_balance = 0;
};

struct StatsNeedyHouse {
    sim::BuildingId id;
    std::string city_name;
    std::int32_t tile_x = 0;
    std::int32_t tile_y = 0;
    int happiness_pct = 100;
    sim::GoodsId missing_ware = 0;
    std::string missing_need;
};

struct StatsTierRow {
    std::uint8_t tier = 0; // 0=Pioneers .. 4=Aristocrats
    std::string label;
    std::uint32_t houses = 0;
    std::int64_t residents = 0;
    std::int64_t max_residents = 0;
    int avg_happiness_pct = 100;
    sim::GoodsId top_unmet_ware = 0;
    std::string top_unmet_need;
    std::uint32_t top_unmet_house_count = 0; // Exact count across ALL houses (independent of 32-cap)
    std::uint32_t total_needy_houses = 0;    // Total houses with any unmet need (uncapped)
    std::vector<StatsNeedyHouse> needy_houses;
};

struct StatsBuildingRow {
    sim::TypeId type{0};
    std::string name;
    std::uint32_t count = 0;
    std::uint32_t active = 0;
    std::uint32_t paused = 0;
    std::uint32_t blocked_input = 0;
    std::uint32_t blocked_full = 0;
    int avg_eff_pct = 100;
    std::int64_t upkeep_per_min = 0;
    sim::GoodsId output_goods_id = 0;
    std::string output_name;
    float live_output_tpm = 0.0f;
    sim::GoodsId output_goods_id2 = 0;
    std::string output_name2;
    float live_output_tpm2 = 0.0f;
    std::uint32_t blocked_local_full = 0;
    std::uint32_t blocked_warehouse_full = 0;
    std::string detail_tooltip;
};

struct StatsShipRow {
    sim::FigureId id;
    std::string label;
    std::uint32_t hp = 100;
    std::uint32_t max_hp = 100;
    float cargo_tons = 0.0f;
    std::string cargo_summary;
    std::vector<std::pair<sim::GoodsId, std::uint32_t>> cargo_items;
    std::string route_status; // Idle, Running, Suspended, Failed
    std::string route_stops;
    std::uint32_t completed_cycles = 0;
};

struct StatisticsHudView {
    bool populated = false;
    int city_filter = -1; // -1 = All Islands, 0..N-1 = specific island/city index
    std::uint32_t horizon_min = 5;
    std::uint64_t sampled_window_sec = 0;
    std::vector<std::string> city_names;

    // Finance summary for selected scope
    std::int64_t gold = 0;
    std::int64_t sales_per_min = 0;
    std::int64_t trade_sales_per_min = 0;
    std::int64_t trade_purchases_per_min = 0;
    std::int64_t civil_upkeep_per_min = 0;
    std::int64_t military_upkeep_per_min = 0;
    std::int64_t player_upkeep_per_min = 0; // Empire-only. Never allocated to individual islands.
    std::int64_t operating_gold_per_min = 0; // Selected scope, excluding trades.
    std::int64_t net_gold_per_min = 0;
    std::int64_t empire_net_per_min = 0; // Always used for treasury forecast and debt limit.
    std::int64_t prev_net_gold_per_min = 0;
    std::int8_t gold_trend = 0; // +1 rising, -1 falling, 0 steady
    std::int8_t net_trend = 0;  // +1 improving vs window start, -1 worsening, 0 steady
    std::int64_t predicted_gold_delta = 0;
    std::int64_t predicted_gold_at_horizon = 0;
    float minutes_to_debt_limit = -1.0f;
    std::vector<float> gold_history;
    std::vector<float> net_balance_history;
    std::vector<StatsCityFinanceRow> city_finances;

    // Goods storage & horizon forecast
    std::vector<StatsGoodRow> goods;

    // Population & Growth
    std::int64_t scoped_population = 0;
    std::vector<StatsTierRow> tiers;

    // Production Chains & Buildings
    std::vector<StatsBuildingRow> buildings;

    // Fleet & Trade Routes
    std::vector<StatsShipRow> ships;
};

struct LandUnitHudInfo {
    sim::FigureId id;
    std::uint32_t kind = 0; // 717 = Scout, 718 = Pack Mule, 701..707 = Soldiers
    std::string name;
    std::string owner_name;
    std::uint8_t colour = 0;
    bool is_own = true;
    bool owner_is_human = false;
    bool is_scout = false;
    bool has_mule = false;
    bool can_build_markthaus = false;
    bool can_board_ship = false;
    sim::FigureId nearest_ship_id;
    std::uint32_t hp = 100;
    std::uint32_t max_hp = 100;
    std::int32_t tile_x = 0;
    std::int32_t tile_y = 0;
    std::array<ShipHoldRow, 2> holds{};
    std::string status_text;
};

/// A line of the quest log, in the order of the game's own text file.
struct MissionLine {
    enum class Mark : std::uint8_t { Text, Open, Done };
    std::string text;
    Mark mark = Mark::Text;
};

struct GameHudView {
    std::string edition_label = "Anno 1503 - History Edition";
    std::string map_name;
    std::uint64_t tick = 0;
    std::uint64_t game_seconds = 0;
    std::int64_t gold = 0;
    std::int64_t total_population = 0;
    std::uint32_t speed_percent = 100;
    bool paused = false;
    std::uint32_t local_player = 1;
    std::uint8_t camera_rotation = 0; // 0..3 (90 deg steps)
    double fps = 0.0;
    double fps_low = 0.0; // of the longest frame in the last half second
    bool gpu_active = false;
    bool enhanced_water_active = true;
    bool enhanced_rules = true;
    bool free_build = false;
    bool allow_golondrina = false;
    std::uint8_t wildlife_density = 1u;

    std::vector<CityHudInfo> own_cities;
    std::vector<std::pair<sim::BuildingId, std::string>> trade_partner_ports;
    std::vector<std::pair<sim::GoodsId, std::string>> trade_goods; ///< names in the game's language
    std::vector<OwnShipSummary> own_ships;
    std::vector<OwnShipSummary> own_units;
    std::size_t selected_city_idx = 0;
    std::optional<ShipHudInfo> selected_ship;
    std::optional<LandUnitHudInfo> selected_unit;
    std::optional<BuildingHudInfo> selected_building;
    std::vector<DiplomacyPlayerRow> diplomacy;
    std::uint32_t own_ship_count = 0;
    std::uint32_t own_building_count = 0;
    std::uint32_t active_route_count = 0;
    bool has_school = false;
    bool has_university = false;
    std::int64_t active_knowledge = 0;
    std::int64_t active_knowledge_cap = 0;
    std::uint32_t active_research_id = 0;
    int active_research_pct = 0;
    std::uint32_t researched_count = 0;
    std::vector<ResearchItemInfo> research_items;
    std::vector<std::string> active_shortages;
    bool local_player_defeated = false;
    bool local_player_bankrupt = false;
    bool local_player_victorious = false;
    std::vector<MissionLine> mission_lines; ///< empty without a quest log
    std::string campaign_mission; ///< the name of the campaign mission being played
    bool mission_over = false; ///< the scenario's script declared the victory or defeat
    bool at_war_any = false;

    // Bottom status bar & interactive construction / minimap state
    std::uint32_t stock_tools = 0;
    std::uint32_t stock_wood = 0;
    std::uint32_t stock_bricks = 0;
    std::uint32_t stock_marble = 0;
    std::uint32_t stock_food = 0;
    std::int64_t net_balance = 0;
    std::int64_t debt_limit = -3000;
    std::vector<std::string> active_fertilities;
    std::vector<BuildCatalogEntry> build_catalog;
    std::optional<sim::TypeId> armed_build_type;
    bool demolish_armed = false;
    MinimapHudView minimap;
    std::optional<sim::TileXY> flagship_tile;
    StatisticsHudView stats;
};

// --- Actions emitted by the UI to the application shell ---

struct ActStartEndless {
    sim::EndlessGenParams params;
};
struct ActStartScenario {
    std::filesystem::path file;
    bool enhanced_rules = true;
    std::uint8_t ai_mode = 1;
    bool ai_subsidy = false;
    bool allow_golondrina = false;
    std::uint8_t wildlife_density = 1u;
};
struct ActLoadSave {
    std::filesystem::path file;
};
struct ActSaveGame {
    std::string slot_name;
};
struct ActQuickSave {};
struct ActQuickLoad {};
struct ActHostMp {
    std::uint16_t port = 15030;
    std::string player_name;
    net::LobbyConfig config;
};
struct ActJoinMp {
    std::string host_ip;
    std::uint16_t port = 15030;
    std::string player_name;
};
struct ActRefreshLan {};
struct ActLeaveMp {};
struct ActLobbyReady {
    bool ready = true;
};
struct ActLobbyColour {
    std::uint8_t colour = 0;
};
struct ActLobbySeatKind {
    std::uint8_t seat = 0;
    net::SeatKind kind = net::SeatKind::Open;
};
struct ActLobbyConfig {
    net::LobbyConfig config;
};
struct ActLobbyName {
    std::string name;
};
struct ActSetPlayerName {
    std::string name;
};
struct ActBrowseGameDir {};
struct ActSetGameDir {
    std::string path;
    bool confirmed = true;
};
struct ActCopyClipboard {
    std::string text;
};
struct ActPasteIp {};
struct ActLobbyStart {};
struct ActSendChat {
    std::string text;
};
struct ActSetPause {
    bool paused = false;
};
struct ActSetSpeed {
    std::uint32_t percent = 100;
};
struct ActApplyGraphics {
    GraphicsSettings settings;
};
struct ActApplyAudio {
    AudioSettings settings;
};
struct ActSimCommand {
    sim::Body body;
};
struct ActArmFounding {
    sim::FigureId ship;
};
struct ActArmBuild {
    sim::TypeId type;
};
struct ActCancelTool {};
struct ActToggleDemolish {};
struct ActMinimapPan {
    float tx = 0.0f;
    float ty = 0.0f;
};
struct ActZoomStep {
    int delta = 0;
};
struct ActJumpToShip {};
struct ActJumpToCity {
    std::size_t city_idx = 0;
};
struct ActToggleAutoFreight {
    sim::FigureId ship;
};
struct ActSmartAutoFillRoute {
    sim::FigureId ship;
};
struct ActRotateCamera {
    int delta = 1;
};
struct ActReturnToMainMenu {};
struct ActQuit {};

using UiAction =
    std::variant<ActStartEndless, ActStartScenario, ActLoadSave, ActSaveGame, ActQuickSave,
                 ActQuickLoad, ActHostMp, ActJoinMp, ActRefreshLan, ActLeaveMp, ActLobbyReady,
                 ActLobbyColour, ActLobbySeatKind, ActLobbyConfig, ActLobbyName, ActSetPlayerName,
                 ActBrowseGameDir, ActSetGameDir, ActCopyClipboard, ActPasteIp,
                 ActLobbyStart, ActSendChat, ActSetPause, ActSetSpeed, ActApplyGraphics,
                 ActApplyAudio, ActSimCommand, ActArmFounding, ActArmBuild, ActCancelTool,
                 ActToggleDemolish, ActMinimapPan, ActZoomStep, ActJumpToShip, ActJumpToCity,
                 ActToggleAutoFreight, ActSmartAutoFillRoute, ActRotateCamera,
                 ActReturnToMainMenu, ActQuit>;

/// A list being dragged: where it was taken, how far it was scrolled then, and whether by its bar.
struct ListGrab {
    int y = 0, scroll = 0;
    bool bar = false;
};

/// Mutable interactive UI state owned by the application shell.
struct UiState {
    AppScreen screen = AppScreen::MainMenu;
    InGameOverlay overlay = InGameOverlay::None;
    InGameMenuTab menu_tab = InGameMenuTab::Game;
    std::uint8_t controls_category = 0; // 0=Camera, 1=Build/Econ, 2=Units/Ships, 3=Game/Speed
    bool touch_controls = false; ///< the controls page then begins with the gestures
    bool touch_help = true;      ///< that page is shown instead of controls_category
    bool can_vibrate = false;    ///< the device can: the setting is offered
    // Floating windows remember their last moved position for the session. Untouched
    // windows keep their resolution-dependent defaults.
    struct PanelPosition {
        int x = 0, y = 0;
    };
    std::array<std::optional<PanelPosition>,
               static_cast<std::size_t>(InGameOverlay::MissionPanel) + 1> panel_positions{};
    /// Normalized [0, 1] position of the Kontor panel across available screen travel; persisted
    /// locally in user_profile.cfg on drag end and re-clamped across resizes and DPI changes.
    std::optional<std::pair<float, float>> kontor_norm_pos;
    bool kontor_pos_dirty = false;
    InGameOverlay dragging_panel = InGameOverlay::None;
    PanelPosition panel_grab{};
    /// When true in AppScreen::InGame, the 1:1 History Edition HUD owns the base chrome
    /// (right panel, construction menu, minimap, bottom status bar) and render_and_handle_ui
    /// composites only active overlays/panels/toasts without clearing `target`.
    bool use_he_hud = false;

    GraphicsSettings graphics;
    AudioSettings audio;
    UiLanguage language = UiLanguage::English;
    bool active_help = true;
    std::vector<std::string> music_tracks;
    std::vector<bool> music_track_enabled;

    // Singleplayer Endless Setup fields (improved AI, no subsidy by default after Phase C gate)
    sim::EndlessGenParams endless_params = [] {
        sim::EndlessGenParams ep;
        ep.ai_mode = 1;
        ep.ai_subsidy = false;
        return ep;
    }();
    std::optional<std::uint8_t> sp_player_colour; // Required banner colour (0..11) before starting

    // Scenario Browser fields
    std::vector<formats::ScenarioEntry> scenarios;
    /// Beside each scenario why it does not start, "" if it does; empty until that is known.
    std::vector<std::string> scenario_errors;
    int scenario_scroll = 0;
    int scenario_tab = -1; // which kind of scenario the list shows; -1 = the first there is
    std::optional<ListGrab> scenario_grab; // the list of scenarios is being dragged
    int scenario_selected = 0;
    std::vector<std::string> campaign_won; // names of the missions
    /// The first campaign mission not won yet, or the one after `after`; none at the end.
    [[nodiscard]] std::optional<std::size_t> next_mission(std::string_view after = {}) const;
    bool scenario_enhanced_rules = true;
    std::uint8_t scenario_ai_mode = 1;
    bool scenario_ai_subsidy = false;
    bool scenario_allow_golondrina = false;

    // Save / Load fields
    std::vector<SaveSlotInfo> saves;
    std::string save_name_input = "Colony_1";
    bool save_name_focused = false;
    int save_scroll = 0;
    std::optional<ListGrab> save_grab; // the list of saves is being dragged
    /// Largest enlargement of menus and panels, for touch screens; each uses what fits it.
    float max_zoom = 1.0f;
    /// Upper end of the interface scale slider (the History Edition's 2.0; Android: what fits).
    float max_ui_scale = 2.0f;
    std::string save_overwrite_pending;
    int diplomacy_scroll = 0;

    // Player Name, Startup Prompt, Multiplayer Home & Lobby fields
    std::string mp_player_name = "Governor";
    bool mp_name_focused = false;
    bool main_name_focused = false;
    bool startup_name_prompt = false;
    bool startup_name_focused = false;
    // First-start & Main-Menu Anno 1503 (HE / GOG) game folder selector
    struct DetectedGameDir {
        std::string path;
        std::string label;
    };
    bool game_source_prompt = false;
    bool game_source_choice = true; ///< the menu offers to choose the game folder
    bool game_source_first_start = false;
    bool game_source_path_focused = false;
    bool game_source_draft_valid = false;
    std::string game_source_path_draft;
    std::string game_source_current_path;
    std::string game_source_status_msg;
    std::vector<DetectedGameDir> detected_game_dirs;
    std::string mp_lobby_name_draft;
    bool mp_lobby_name_focused = false;
    bool mp_colour_picker_open = false;
    bool sp_setup_rules = false; ///< endless setup: the second page
    std::uint8_t mp_lobby_settings_tab = 0; // 0 = World & Map, 1 = Rules & Gameplay, 2 = More Rules
    std::uint8_t mp_host_max_players = 5; // 5-player LAN ready by default
    std::string mp_join_ip = "127.0.0.1";
    bool mp_ip_focused = false;
    bool text_select_all = false;
    std::string mp_port_str = "15030";
    bool mp_port_focused = false;
    std::string mp_chat_input;
    bool mp_chat_focused = false;
    bool in_game_chat_open = false;

    // Kontor trade, multi-colony selection, ship cargo transfer & construction drawer state
    std::size_t selected_city_idx = 0;
    int kontor_scroll = 0;
    std::uint32_t kontor_trade_tons = 20;
    std::uint32_t kontor_trade_price = 45;
    std::unordered_map<std::uint32_t, std::uint32_t> kontor_good_price;
    std::uint32_t ship_transfer_tons = 10; // 1, 5, 10, 50
    int ship_goods_scroll = 0;
    bool build_drawer_open = false;
    std::uint8_t build_category = 0;
    int build_scroll = 0;

    // Trade Route Editor, Research & Chronicle Log state (H1, H2, H4)
    std::optional<sim::FigureId> route_draft_ship;
    std::vector<sim::FreightStop> route_draft_stops;
    sim::GoodsId route_good = 31; // spices
    std::uint32_t route_tons = 10;
    int route_scroll = 0;
    std::optional<ListGrab> route_grab; // the list of stops is being dragged
    bool route_good_open = false;       // the goods are shown to choose from
    std::uint8_t research_category = 0;
    int chronicle_scroll = 0;
    std::deque<EventLogEntry> event_log;
    bool match_result_dismissed = false;
    std::vector<std::string> mission_texts; ///< story texts still to be read, the first is open
    int mission_scroll = 0;
    std::optional<ListGrab> mission_grab;
    /// The first story text is on the screen (panels cover it).
    [[nodiscard]] bool story_open() const {
        return !mission_texts.empty() && overlay == InGameOverlay::None;
    }
    /// The result of the match is on the screen, after the last story text.
    [[nodiscard]] bool result_open(const GameHudView& game) const {
        return (game.local_player_victorious || game.local_player_defeated) &&
               !match_result_dismissed && mission_texts.empty() && overlay == InGameOverlay::None;
    }

    // Detailed In-Game Statistics Menu state (F2 / Tab)
    std::uint8_t stats_tab = 0; // 0=Goods & Forecast, 1=Finances, 2=Population, 3=Chains, 4=Fleet
    int stats_city_filter = -1; // -1=All Islands, 0..N-1=selective island
    int stats_first_city = 0; // First visible island button on the scope strip.
    std::uint8_t stats_horizon_idx = 1; // 0=1m, 1=5m (default), 2=10m, 3=15m, 4=30m, 5=60m
    std::uint8_t stats_goods_sort = 0;  // 0=Net, 1=Stock, 2=Name, 3=Prod, 4=Cons, 5=Pred, 6=Proj, 7=Status
    bool stats_goods_sort_asc = true;   // Sort direction for active Goods column
    bool stats_only_active_goods = true;
    int stats_scroll = 0;
    int stats_expanded_tier = -1; // -1 = collapsed, 0..4 = expanded civilization tier breakdown
    int stats_tier_scroll = 0;

    [[nodiscard]] std::uint32_t stats_horizon_minutes() const {
        static constexpr std::array<std::uint32_t, 6> kHorizons{1u, 5u, 10u, 15u, 30u, 60u};
        return kHorizons[stats_horizon_idx % kHorizons.size()];
    }

    // Toast banners
    std::deque<ToastNotice> toasts;

    void push_log(std::uint64_t game_sec, std::string text, bool is_alert = false) {
        event_log.push_front(EventLogEntry{game_sec, std::move(text), is_alert});
        while (event_log.size() > 64) {
            event_log.pop_back();
        }
    }

    void push_toast(std::string text, std::uint64_t now_ms, bool is_error = false,
                    std::uint64_t duration_ms = 5000, std::uint64_t game_sec = 0) {
        text = tr_message(std::move(text));
        if (event_log.empty() || event_log.front().text != text ||
            event_log.front().game_seconds != game_sec) {
            push_log(game_sec, text, is_error);
        }
        // Replace existing speed toast in-place instead of stacking duplicates when tapping F5-F8.
        if (text.rfind("Game speed:", 0) == 0 || text.rfind("Spieltempo:", 0) == 0) {
            for (auto& existing : toasts) {
                if (existing.text.rfind("Game speed:", 0) == 0 ||
                    existing.text.rfind("Spieltempo:", 0) == 0) {
                    existing.text = std::move(text);
                    existing.expires_ms = now_ms + duration_ms;
                    existing.is_error = is_error;
                    return;
                }
            }
        }
        // Deduplicate any identical active toast by refreshing its expiry in place.
        for (auto& existing : toasts) {
            if (existing.text == text && existing.expires_ms > now_ms) {
                existing.expires_ms = now_ms + duration_ms;
                existing.is_error = is_error;
                return;
            }
        }
        toasts.push_back(ToastNotice{std::move(text), now_ms + duration_ms, is_error});
        while (toasts.size() > 5) {
            toasts.pop_front();
        }
    }

    void prune_toasts(std::uint64_t now_ms) {
        std::erase_if(toasts, [now_ms](const ToastNotice& t) { return t.expires_ms <= now_ms; });
    }
};

/// Shared save-slot sanitizer used by both the Save/Load UI collision check and the file writer.
[[nodiscard]] inline std::string sanitize_save_slot_name(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '_' || c == '-' || c == ' ') {
            out.push_back(c == ' ' ? '_' : c);
        }
    }
    while (!out.empty() && out.front() == '_') {
        out.erase(out.begin());
    }
    while (!out.empty() && out.back() == '_') {
        out.pop_back();
    }
    return out.empty() ? "Colony" : out;
}

/// Trims whitespace/control chars from a pasted or typed IP/host string and, if a trailing
/// `:port` (1..65535) is present on an IPv4/hostname, splits it into `ip_out` and `port_out`.
inline void split_ip_and_port(std::string_view raw, std::string& ip_out, std::string& port_out) {
    std::string clean;
    clean.reserve(raw.size());
    for (char c : raw) {
        if (static_cast<unsigned char>(c) >= 0x20 && static_cast<unsigned char>(c) <= 0x7E) {
            clean.push_back(c);
        }
    }
    while (!clean.empty() && clean.front() == ' ') {
        clean.erase(clean.begin());
    }
    while (!clean.empty() && clean.back() == ' ') {
        clean.pop_back();
    }
    if (clean.empty()) {
        return;
    }
    const std::size_t colon = clean.find(':');
    if (colon != std::string::npos && colon > 0u && clean.find(':', colon + 1u) == std::string::npos) {
        const std::string_view psv = std::string_view(clean).substr(colon + 1u);
        if (!psv.empty() && psv.size() <= 5u) {
            unsigned long pv = 0;
            bool digits = true;
            for (char c : psv) {
                if (c < '0' || c > '9') {
                    digits = false;
                    break;
                }
                pv = pv * 10ul + static_cast<unsigned long>(c - '0');
            }
            if (digits && pv >= 1ul && pv <= 65535ul) {
                ip_out = clean.substr(0, colon);
                port_out = std::string(psv);
                return;
            }
        }
    }
    ip_out = std::move(clean);
}

} // namespace anno::ui
