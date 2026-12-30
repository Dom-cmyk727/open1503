// What the parts of the computer-player engine share (ai_engine.cpp and the ai_*.cpp
// files): ids, tables, the city census and the helpers more than one part calls.
// Internal to src/sim.
#pragma once

#include <algorithm>
#include <array>
#include <cstdlib>
#include <limits>
#include <map>
#include <optional>
#include <tuple>
#include <variant>
#include <vector>

#include <anno/sim/ai_finance.hpp>
#include <anno/sim/ai_layout.hpp>
#include <anno/sim/ai_needs.hpp>
#include <anno/sim/build_availability.hpp>
#include <anno/sim/building.hpp>
#include <anno/sim/founding.hpp>
#include <anno/sim/founding_payment.hpp>
#include <anno/sim/freight_state.hpp>
#include <anno/sim/house_groups.hpp>
#include <anno/sim/house_transition.hpp>
#include <anno/sim/placement.hpp>
#include <anno/sim/resident.hpp>
#include <anno/sim/road_shape.hpp>
#include <anno/sim/route_world.hpp>
#include <anno/sim/ship.hpp>
#include <anno/sim/ship_cargo.hpp>
#include <anno/sim/site_checks.hpp>
#include <anno/sim/terrain_view.hpp>
#include <anno/sim/transport.hpp>
#include <anno/sim/walk_search.hpp>

#include "ai_engine.hpp"
#include "ai_tuning.hpp"

#include <anno/sim/mission_state.hpp>

namespace anno::sim::ai_detail {

enum : std::uint32_t {
    // Goods IDs (verified against goods_table.cpp)
    kGoodsIronOre = 1,
    kGoodsGold = 2,
    kGoodsSaltOre = 3,
    kGoodsGems = 4,
    kGoodsStone = 5,
    kGoodsMarbleRaw = 6,
    kGoodsWool = 9,
    kGoodsSugar = 10,
    kGoodsTobaccoRaw = 11,
    kGoodsMeat = 12,
    kGoodsGrain = 13,
    kGoodsFlour = 14,
    kGoodsIron = 15,
    kGoodsFlax = 16,
    kGoodsHops = 17,
    kGoodsHides = 18,
    kGoodsRopes = 19,
    kGoodsSilkRaw = 20,
    kGoodsIndigo = 21,
    kGoodsBlubber = 22,
    kGoodsCharcoal = 23,
    kGoodsFood = 26,
    kGoodsLeather = 27,
    kGoodsSalt = 28,
    kGoodsAlcohol = 29,
    kGoodsTobacco = 30,
    kGoodsSpices = 31,
    kGoodsHerbs = 32,
    kGoodsCloth = 33,
    kGoodsSilkCloth = 34,
    kGoodsLampOil = 35,
    kGoodsClothing = 36,
    kGoodsJewelry = 37,
    kGoodsPelts = 38,
    kGoodsWine = 39,
    kGoodsTools = 41,
    kGoodsWood = 42,
    kGoodsBricks = 43,
    kGoodsMarble = 44,
    kGoodsSword = 46,
    kGoodsBow = 47,
    kGoodsArmor = 50,
    kGoodsShipCannons = 53,

    // Crop fertility IDs (Island::crops, 0x38..0x47)
    kCropGrain = 56,
    kCropTobacco = 57,
    kCropSpices = 58,
    kCropFlax = 59,
    kCropSugar = 60,
    kCropCotton = 61,
    kCropWine = 62,
    kCropHops = 64,
    kCropSilk = 65,
    kCropIndigo = 66,
    kCropHerbs = 67,
    kCropGrass = 69,
    kCropTrees = 70,

    // Building Type IDs (verified against Anlagen.dat / buildings_inventory.md)
    kTypeForestTile = 104,
    kTypePioneerHouse = 501,
    kTypeIndigoCrop = 700,
    kTypeHempCrop = 704,
    kTypePotatoCrop = 708,
    kTypeGrainCrop = 712,
    kTypeWineCrop = 716,
    kTypeHopsCrop = 720,
    kTypeSugarCrop = 724,
    kTypeCottonCrop = 728,
    kTypeSpiceCrop = 732,
    kTypeTobaccoCrop = 736,
    kTypeSilkCrop = 740,
    kTypeHerbCrop = 744,

    kTypeForester = 801,
    kTypeStonemason = 804,
    kTypeHunter = 805,
    kTypeSheepFarm = 807,
    kTypeHempFarm = 808,
    kTypeSmallFarm = 809,
    kTypeFisher = 810,
    kTypeGrainFarm = 811,
    kTypeSpiceFarm = 812,
    kTypeTobaccoFarm = 813,
    kTypeSugarFarm = 814,
    kTypeHopsFarm = 815,
    kTypeSilkFarm = 817,
    kTypeIndigoFarm = 818,
    kTypeCottonFarm = 819,
    kTypeCattleFarm = 820,
    kTypeWhaler = 821,
    kTypeWinery = 822,
    kTypeHerbFarm = 823,
    kTypeFurTrapper = 824,

    kTypeWeaver = 1001,
    kTypeMill = 1002,
    kTypeBakery = 1004,
    kTypeWeavingMill = 1005,
    kTypeBowyer = 1006,
    kTypeTobaccoFactory = 1008,
    kTypeDyeWorks = 1009,
    kTypeGunsmith = 1012,
    kTypeDistillery = 1013,
    kTypeBrewery = 1014,
    kTypeSmelter = 1017,
    kTypeButcher = 1018,
    kTypeSmith = 1019,
    kTypeSmallShipyard = 1020,
    kTypeLargeShipyard = 1021,
    kTypeSaltWorks = 1022,
    kTypeTannery = 1023,
    kTypeTailor = 1027,
    kTypeWhaleOilFactory = 1028,
    kTypeArmorer = 1029,
    kTypeRopemaker = 1030,
    kTypeCharcoalBurner = 1035,
    kTypeWeaponSmithSmall = 1037,

    kTypeQuarryA = 1201,
    kTypeSaltMine = 1203,
    kTypeOreMine = 1205,
    kTypeQuarryB = 1208,

    kTypeMarket = 1301,
    kTypeKontor = 1302,
    kTypeMarketMid = 1303,
    kTypeKontorMid = 1304,
    kTypeKontorLarge = 1306,
    kTypeStandFoodSalt = 1310,
    kTypeStandJewelry = 1313,
    kTypeStandClothLeather = 1314,
    kTypeStandTobaccoSpice = 1315,
    kTypeStandWine = 1316,
    kTypeStandLampOil = 1317,
    kTypeStandClothing = 1318,
    kTypeChapel = 1320,
    kTypeChurch = 1325,
    kTypeTavern = 1335,
    kTypeLargeTavern = 1336,
    kTypeDoctor = 1337,
    kTypeCourthouse = 1339,
    kTypeSchool = 1346,
    kTypeFireBrigade = 1350,
    kTypeTheater = 1376,
    kTypeBathhouse = 1377,
    kTypeLibrary = 1378,
    kTypeUniversity = 1379,

    kTypeSmallFortress = 2220,
    kTypeMedFortress = 2221,
    kTypeCannonTower = 2229,
    kTypeGuardTower = 2230,
    kTypeWatchtower = 2246,

    kTypeCobbleRoad = 2500,
    kTypeDirtRoad = 2520,

    // Ship & Land Unit Figure IDs
    kFigLargeWarship = 1501,
    kFigSmallTrader = 1502,
    kFigLargeTrader = 1503,
    kFigSmallWarship = 1504,
    kFigMedTrader = 1505,
    kFigMedWarship = 1506,
    kFigPirate1 = 1507,
    kFigPirate2 = 1508,
    kFigPikeman = 700,
    kFigArcher = 701,
    kFigLancer = 702,
    kFigMusketeer = 703,
    kFigSwordsman = 704,
    kFigCavalry = 705,
    kFigCatapult = 706,
    kFigCrossbowman = 709,
    kFigFieldCannon = 710,
    kFigMortar = 711,
    kFigMedic = 716,
    kFigScout = 717,

    // Job codes (shared with enhanced_gameplay.cpp)
    kJobScoutPatrol = 0x3C,
    kJobSoldierPatrol = 0x3B,
};

/// Where a road joined to ONE market can be laid: BFS parents (-2 not reached, -1 root) over flat
/// free owned tiles inside that market's cart disc, rooted at the road net touching it and its free
/// rim. A cart walks roads only (OQ-103) and searches only its own market's disc (choose_source),
/// so a road joined to another market does not serve a producer outside that market's disc.
struct RoadReach {
    SearchArea area;
    TileRect ir{};
    std::int32_t w = 0;
    std::int32_t h = 0;
    std::vector<std::uint8_t> connected; ///< road tiles already joined to a market
    std::vector<std::int32_t> parent;
    std::vector<TileXY> market_perim;
    [[nodiscard]] std::int32_t lidx(std::int32_t wx, std::int32_t wy) const {
        const std::int32_t lx = wx - ir.x0;
        const std::int32_t ly = wy - ir.y0;
        return (lx < 0 || ly < 0 || lx >= w || ly >= h) ? -1 : ly * w + lx;
    }
    [[nodiscard]] bool reached(std::int32_t wx, std::int32_t wy) const {
        const std::int32_t li = lidx(wx, wy);
        return li >= 0 && parent[static_cast<std::size_t>(li)] != -2;
    }
};

/// Comprehensive live census of one AI city (derived purely from live World state).
class AiMemoryTurn;

struct CityCensus {
    CityRef ref;
    const Island* island = nullptr;
    const City* city = nullptr;
    const Building* kontor = nullptr;
    std::vector<const Building*> markets;
    std::vector<const Building*> houses;
    std::vector<const Building*> prod_buildings;
    std::vector<const Building*> service_buildings;
    std::vector<const Building*> farms_needing_crops;
    TileXY hub{0, 0};          // inland residential centroid
    TileXY grid_origin{0, 0};  // 5x5 residential block grid origin (mode 0)
    AiTownPlan town_plan{};    // fixed civic center + reserved plaza (Phase B, improved mode)
    std::uint32_t tier = 0;    // 0=Pioneer .. 4=Aristocrat
    std::uint32_t total_pop = 0;
    std::array<std::uint32_t, kAiHouseTiers> pop_by_tier{};
    std::array<std::uint32_t, kAiHouseTiers> houses_by_tier{};
    std::array<std::uint32_t, kAiHouseTiers> upgrade_ready_by_tier{};
    std::uint32_t owned_flat = 0;
    std::uint32_t free_flat = 0;
    std::uint32_t roads = 0;
    bool is_capital = false;
    /// The dirt-road reach per market, read once per census (find_best_placement, the road
    /// connector): every command of this decision applies later, so it stays valid while the
    /// census lives.
    mutable std::vector<RoadReach> dirt_reaches;
    mutable bool dirt_reach_read = false;
    /// Whether a road of `road_pass_type` may go on each island tile (-1 not read yet), shared
    /// by the overlapping market discs of `road_reach`; valid while the census lives, as above.
    mutable std::vector<std::int8_t> road_pass;
    mutable std::uint32_t road_pass_type = 0u;
    /// Improved mode only: tiles on `island` reachable on foot/cart from the city's Kontor
    /// (never crossing unbridged rivers or sheer cliff walls); built once in build_city_census.
    std::vector<std::uint8_t> kontor_land;
    /// The improved mode's memory while this city takes its build turn (ai_memory.cpp); null in
    /// the mode "as in the original" and for every other city.
    AiMemoryTurn* memory = nullptr;

    // Both are local to this immutable census. No outstanding order is inferred from last turn.
    mutable std::optional<bool> growth_funded;
    std::vector<std::pair<GoodsId, std::uint64_t>> project_cost_88;
    void plan_build(const BuildingType& type, std::uint32_t count = 1u);
    [[nodiscard]] std::uint32_t project_tons(GoodsId good) const;

    // Building counts by key types / roles
    std::uint32_t foresters = 0, hunters = 0, fishers = 0, small_farms = 0;
    std::uint32_t grain_farms = 0, mills = 0, bakeries = 0, cattle_farms = 0, butchers = 0;
    std::uint32_t sheep_farms = 0, cotton_farms = 0, weavers = 0, tanneries = 0;
    std::uint32_t hops_farms = 0, breweries = 0, sugar_farms = 0, distilleries = 0;
    std::uint32_t quarries = 0, stonemasons = 0, salt_mines = 0, salt_works = 0;
    std::uint32_t ore_mines = 0, smelters = 0, smiths = 0, charcoal = 0;
    std::uint32_t hemp_farms = 0, ropemakers = 0;
    std::uint32_t spice_farms = 0, tobacco_farms = 0, tobacco_factories = 0;
    std::uint32_t silk_farms = 0, indigo_farms = 0, dye_works = 0;
    std::uint32_t trappers = 0, tailors = 0, whalers = 0, whale_oil_factories = 0;
    std::uint32_t wineries = 0, herb_farms = 0;
    std::uint32_t shipyards = 0, large_shipyards = 0, fortresses = 0, towers = 0, weapon_smiths = 0;
    std::uint32_t schools = 0, universities = 0, libraries = 0;
    std::uint32_t fire_brigades = 0, doctors = 0;

    std::uint32_t stock_tons(GoodsId g) const {
        if (city == nullptr || g >= city->stock.stock.size()) {
            return 0u;
        }
        return city->stock.stock[g] / kTon;
    }
};

/// The legacy player targets the cluster around the first uncovered house. Improved players
/// retain the uncovered centres so that a legal, possibly offset site can be scored exactly.
struct UncoveredResult {
    std::uint32_t uncovered_count = 0;
    TileXY centroid{0, 0};
    std::vector<TileXY> houses;
    std::int32_t reach = 0;
    void choose_district();
    [[nodiscard]] std::uint32_t covered_at(TileXY center) const;
};

enum class PlaceZone : std::uint8_t {
    HouseGrid,     // 5x5 modular residential block adjacent to street corridor
    StandCentroid, // 1x1 market stand right by residential houses/streets
    PublicCenter,  // Public service near uncovered-house centroid
    Workshop,      // Industry / craft near hub/Kontor, connected to roads
    Farm,          // Farm / plantation with wide open-soil / forest margin
    Coast,         // Fisherman / Whaler / Shipyard along owned shoreline
    Mine,          // Salt Mine / Ore Mine near discovered ore deposit
    Quarry,        // Quarry on owned mountain slope
    MarketExpand,  // Main Market on owned border expanding into fresh neutral land
    Defense,       // Watchtower / Fortress near harbor or city edge
};

/// Derived behavioral weights for all 12 COMPPROFIL2 personalities (Phase E.1).
/// Every field is computed purely from the 8 profile keys (`typ`, `lager`, `handel`, `transport`,
/// `prozente`, `kampftyp`, `max_stadt`, `zielgruppe`).
struct AiProfileWeights {
    std::int64_t budget_cushion = kAiBudgetCushion;
    std::int64_t first_colony_min_gold = kAiFirstColonyMinGold;
    std::uint32_t settler_house_bonus = 0u;
    std::uint32_t spare_traders = kAiSpareTraders;
    std::uint32_t want_warships = 0u;
    std::uint32_t want_cannon_towers = 0u;
    std::uint32_t loss_tolerance = 1u;
    std::uint32_t war_min_warships = kAiProfileWarMinShipsDefault;
    std::uint32_t sell_keep_tons = kAiSellKeepBaseTons;
    std::uint64_t grudge_ticks = kAiProfileGrudgeBaseMin * kTicksPerMinute;
    std::uint64_t trade_earliest_ticks = kAiProfileTradeEarliestBaseMin * kTicksPerMinute;
    std::int32_t peace_accept_trust = 0;
    std::int32_t trade_accept_trust = 0;
    std::int32_t alliance_accept_trust = kAiAllianceAcceptBaseTrust;
    std::int32_t trade_propose_trust = 0;
    bool peace_eager = false;
    bool foreign_trade_eager = true;
    bool can_declare_war = false;
};

// ai_core.cpp
AiProfileWeights ai_profile_weights(const AiProfile& prof);
std::uint32_t fallback_goods_price(GoodsId g);
void emit_trace(AiTraceSink* sink, std::uint64_t tick, PlayerId pl, CityRef city,
                const char* task, std::uint32_t detail_id = 0, std::int32_t x = 0,
                std::int32_t y = 0, const char* note = "");
std::uint64_t det_mix(std::uint64_t a, std::uint64_t b, std::uint64_t c);
bool is_human_or_ai_kind(std::uint32_t kind);
bool is_kontor_type(std::uint32_t tid);
bool is_market_type(std::uint32_t tid);
bool is_warship_kind(std::uint32_t kind);
/// Fair-knowledge visibility check (Phase E.3 / A6): whether `other_ship` lies within sight range
/// of any of `pl`'s own live ships or cities.
bool ship_sighted_by(const SerialWorld& sw, PlayerId pl, const std::vector<CityCensus>& my_cities,
                     const Figure& other_ship);
const Relation* find_relation(const Player& p, PlayerId other);
bool island_has_crop(const Island& isl, const TypeRegistry& types, GoodsId crop_good);
bool ore_is_salt(const TypeRegistry& types, const OreObject& ore);
bool ore_is_iron(const TypeRegistry& types, const OreObject& ore);
bool ore_is_gold(const TypeRegistry& types, const OreObject& ore);
bool ore_is_gems(const TypeRegistry& types, const OreObject& ore);
bool ore_matches_mine(const TypeRegistry& types, const OreObject& ore, const BuildingType& bt);
bool island_has_mountain(const Island& isl);
bool island_has_ore(const Island& isl, const TypeRegistry& types, bool salt);
bool island_has_undiscovered_ore(const Island& isl, PlayerId pl);
bool colony_needs_ore_market(const CityCensus& cc, const TickContext& tc, PlayerId owner);
std::vector<const Island*> collect_island_ptrs(const TickContext& tc, const SerialWorld& sw);
bool ship_in_warehouse_dock_range(const Island& island, const City& city, const Building& wh,
                                  const BuildingType& wht, const CargoRules& cargo,
                                  FixedPos ship_pos);
std::optional<TileXY> find_kontor_water_dock(const Island& island, const City& city,
                                             const Building& wh, const BuildingType& wht,
                                             const WorldTileSource& wts, const TypeRegistry& types,
                                             const CargoRules& cargo,
                                             const WorldSettings& settings, FixedPos prefer_near,
                                             bool use_prefer, const FigureRegistry* figures,
                                             FigureId ignore_ship,
                                             const std::vector<TileXY>* extra_occupied);
std::optional<TileXY> find_kontor_water_dock(const Island& island, const City& city,
                                             const Building& wh, const BuildingType& wht,
                                             const WorldTileSource& wts, const TickContext& tc,
                                             FixedPos prefer_near, bool use_prefer,
                                             const FigureRegistry* figures = nullptr,
                                             FigureId ignore_ship = {},
                                             const std::vector<TileXY>* extra_occupied = nullptr);
std::optional<TileXY> find_unfounded_shore_approach(const Island& island, std::int32_t orig_x,
                                                    std::int32_t orig_y, std::uint32_t fw,
                                                    std::uint32_t fh, const WorldTileSource& wts,
                                                    const TickContext& tc);
bool tile_has_any_building(const Island& isl, std::uint64_t idx);
PlacementParams make_ai_placement_params(const Rules& rules);
bool can_afford_type(const Player& pl, const City& city, const BuildingType& bt,
                     std::int64_t gold_reserve, std::uint32_t wood_reserve_t = 0,
                     std::uint32_t tools_reserve_t = 0);
bool is_any_road_type(const BuildingType& bt);
bool site_valid_for_build(const Island& isl, const City& city, const TickContext& tc,
                          const BuildingType& bt, std::int32_t x, std::int32_t y,
                          std::uint8_t rot);
bool tile_is_road(const Island& isl, const TypeRegistry& types, std::int32_t wx, std::int32_t wy);
bool footprint_touches_road(const Island& isl, const TypeRegistry& types, std::int32_t x,
                            std::int32_t y, std::uint32_t fw, std::uint32_t fh);
std::uint32_t count_forest_near(const Island& isl, const TypeRegistry& types, std::int32_t cx,
                                std::int32_t cy, std::int32_t rad,
                                std::optional<std::uint32_t> city_owner = std::nullopt,
                                std::uint32_t neutral_owner = 0u,
                                std::optional<TileRect> excl_fp = std::nullopt);
std::uint32_t count_grass_near(const Island& isl, const TypeRegistry& types, std::int32_t cx,
                               std::int32_t cy, std::int32_t rad,
                               std::optional<std::uint32_t> city_owner = std::nullopt,
                               std::uint32_t neutral_owner = 0u);

// ai_census.cpp
std::uint32_t crop_tile_for_farm(std::uint32_t farm_type);
std::uint32_t resolve_ai_crop_tile(const Island& isl, const TypeRegistry& types,
                                   std::uint32_t farm_type);
CityCensus build_city_census(const TickContext& tc, const Island& isl, const City& city,
                             const Player& pl, LandPathCache* cache = nullptr);
UncoveredResult find_uncovered_houses_for_type(const CityCensus& cc, const TickContext& tc,
                                               std::uint32_t supplier_tid,
                                               std::uint32_t alt_tid,
                                               std::int32_t max_cheb);

// ai_sites.cpp
TileXY mason_target(const CityCensus& cc, const TickContext& tc);
void build_kontor_land(CityCensus& cc, const TickContext& tc);
/// Improved mode: whether `bt` works a quarry (a stonemason: its input is a quarry's output).
bool works_a_quarry(const TypeRegistry& types, const BuildingType& bt);
/// Improved mode: where a stonemason of `mason` goes, by the city's quarries of its input, as
/// mason_target does for the brick stonemason.
TileXY mason_target_for(const CityCensus& cc, const TickContext& tc, const BuildingType& mason);
bool can_ai_build_type(const TickContext& tc, const SerialWorld& sw, const Player& pl,
                       const BuildingType& bt);
bool try_connect_city_roads(const CityCensus& cc, const TickContext& tc, const SerialWorld& sw,
                            const Player& pl, std::uint32_t road_tid, std::vector<Command>& out,
                            AiTraceSink* trace);
/// Same entrance rule as the road connector. A road beside a closed wall is insufficient.
bool producer_touches_road(const CityCensus& cc, const TickContext& tc, const Building& b);
bool try_plant_farm_crops(const CityCensus& cc, const TickContext& tc, const SerialWorld& sw,
                          const Player& pl, std::vector<Command>& out, AiTraceSink* trace);
bool try_build_one(const CityCensus& cc, const TickContext& tc, const SerialWorld& sw,
                   const Player& pl, std::uint32_t tid, TileXY target, PlaceZone zone,
                   std::int64_t gold_reserve, std::uint32_t wood_res_t, std::uint32_t tools_res_t,
                   const char* reason, std::vector<Command>& out, AiTraceSink* trace,
                   const UncoveredResult* district = nullptr, std::uint32_t min_covered = 0u);

// ai_trade.cpp
/// Material held back from automatic sales for the city's funded plans, in whole tonnes.
std::uint32_t sale_floor_tons(const CityCensus& cc, GoodsId good);
bool run_ai_trade_lists(const TickContext& tc, const Player& pl, const AiProfile& prof,
                        const CityCensus& cc, std::vector<Command>& out, AiTraceSink* trace);

// ai_fleet.cpp
/// Garrison soldiers the capital keeps (by KAMPFTYP; none without a fortress).
std::uint32_t wanted_garrison(const AiProfile& prof, const CityCensus& capital);
/// In the improved mode ships and colonies are expensive plans: `memory` checks their budget.
bool run_ai_fleet_and_colonies(const TickContext& tc, const SerialWorld& sw,
                               const WorldTileSource& wts, const Player& pl, const AiProfile& prof,
                               const std::vector<CityCensus>& cities, AiMemoryTurn& memory,
                               std::vector<Command>& out, AiTraceSink* trace,
                               LandPathPool* land_paths = nullptr);

// ai_city.cpp
std::int64_t run_ai_research(const TickContext& tc, const Player& pl,
                             const std::vector<CityCensus>& cities, AiMemoryTurn& memory,
                             std::vector<Command>& out, AiTraceSink* trace);
bool run_city_build_waterfall(const TickContext& tc, const SerialWorld& sw, const Player& pl,
                              const AiProfile& prof, const CityCensus& cc,
                              const std::vector<CityCensus>& all_cities,
                              std::vector<Command>& out, AiTraceSink* trace);

// ai_diplomacy.cpp
void run_ai_diplomacy(const TickContext& tc, const SerialWorld& sw, const Player& pl,
                      const AiProfile& prof, const std::vector<CityCensus>& my_cities,
                      AiMemoryTurn& memory, std::vector<Command>& out, AiTraceSink* trace);

// ai_pirate.cpp
void run_pirate_ai(const TickContext& tc, const SerialWorld& sw, const WorldTileSource& wts,
                   const Player& pl, std::vector<Command>& out, AiTraceSink* trace);

// ai_trader.cpp
void run_free_trader_ai(const TickContext& tc, const SerialWorld& sw, const WorldTileSource& wts,
                        const Player& pl, std::vector<Command>& out, AiTraceSink* trace);

// ai_finance.cpp (improved mode only)
/// AI-FIN-1: sets each city's tax column by ai_tax_column, with a command only on a change.
/// A lowered rate is held for a while (AiMemoryTurn::hold), so a booking does not flip it back.
void run_ai_taxes(const TickContext& tc, const Player& pl, const std::vector<CityCensus>& cities,
                  AiMemoryTurn& memory, std::vector<Command>& out, AiTraceSink* trace);

/// AI-FIN-3: the debt ladder (ai_debt_step): switches surplus production off and on again,
/// dismisses surplus soldiers, demolishes and, as the last step, gives up a city.
void run_ai_debt(const TickContext& tc, const SerialWorld& sw, const Player& pl,
                 const AiProfile& prof, const std::vector<CityCensus>& cities, AiMemoryTurn& memory,
                 std::vector<Command>& out, AiTraceSink* trace);

/// AI-FIN-5: sizes the city's trade-list entries of consumer goods to the stock buffer it uses
/// over the trader's round trip (ai_trade_buffer_tons) and links each good's warehouse setting
/// to its entry (SetTradeFlag).
// ai_needs.cpp
/// Improved mode: builds the next missing link of a production chain for the needs of the
/// city's stage (AI-ECO-1, AI-ECO-3); true when a building was ordered.
/// Improved mode: builds a service building (inn, chapel, church, school ...) where houses of
/// the city lack the services of their stage, or those the next stage needs (AI-ECO-1); true
/// when a command was given.
bool run_need_services(const CityCensus& cc, const TickContext& tc, const SerialWorld& sw,
                       const Player& pl, std::int64_t gold_res, std::uint32_t wood_res,
                       std::uint32_t tools_res, std::vector<Command>& out, AiTraceSink* trace);
bool run_need_chains(const CityCensus& cc, const TickContext& tc, const SerialWorld& sw,
                     const Player& pl, const std::vector<CityCensus>& all_cities,
                     std::int64_t gold_res, std::uint32_t wood_res, std::uint32_t tools_res,
                     std::uint32_t bricks_res, std::vector<Command>& out, AiTraceSink* trace);
/// Improved mode (Phase C.4): builds export production chains on a secondary resource colony
/// driven by empire-wide deficits (including split-island raw/intermediate inputs and bricks/marble).
bool run_colony_export_chains(const CityCensus& cc, const TickContext& tc, const SerialWorld& sw,
                              const Player& pl, const std::vector<CityCensus>& all_cities,
                              std::int64_t gold_res, std::vector<Command>& out, AiTraceSink* trace);
// ai_maintenance.cpp
/// Improved mode: looks over one row of the city's island (by `turn`) and clears the fields no
/// farm of the city harvests and the road pieces that lead nowhere (AI-ECO-6); true when a
/// command was given.
bool run_ai_maintenance(const CityCensus& cc, const TickContext& tc, const Player& pl,
                        std::uint64_t turn, std::vector<Command>& out, AiTraceSink* trace);
/// A producer has a full output awaiting collection, with room in the warehouse and no
/// pickup already reserved. Used to prioritise road repair, never to order a market by itself.
bool stalled_pickup(const CityCensus& cc, const Building& b, const BuildingType& bt,
                    const TickContext* tc = nullptr);
/// Installed supply sizes construction. Usable supply sizes imports and new demand.
struct CitySupply {
    std::uint64_t rate_88 = 0;
    std::uint32_t buildings = 0;
    std::uint64_t available_88 = 0; ///< tons/minute (8.8) excluding paused or stalled lines
    std::uint32_t blocked = 0; ///< unavailable lines, including switched-off production
};
/// Nominal per-line capacity used consistently for construction and restart decisions.
std::uint32_t producer_line_rate(const BuildingType& bt, std::size_t line);
/// Read only the producer and its city's stocks. No transport diagnostics are required.
void observe_supply(CitySupply& s, const CityCensus& cc, const TickContext& tc, const Building& b,
                    const BuildingType& bt, std::size_t line, GoodsId good, std::uint32_t rate_88);
/// Maximum whole-ton requirement of `good` for any unlocked, unbuilt stage monument (or
/// Aristocrat residence) in `cc`, clamped to warehouse capacity (ai_needs.cpp).
std::uint32_t ai_monument_material_floor_tons(const CityCensus& cc, const TickContext& tc,
                                              const Player& pl, GoodsId good);
/// What the city's own buildings make of `good` (ai_needs.cpp).
CitySupply city_supply(const CityCensus& cc, const TickContext& tc, GoodsId good);
/// Shortfall in whole tons for the current funded outpost stage. Zero for unrelated goods.
std::uint32_t colony_material_shortfall(const CityCensus& cc, const TickContext& tc, const Player& pl,
                                       GoodsId good);
void prepare_colony_projects(std::vector<CityCensus>& cities, const TickContext& tc,
                             const SerialWorld& sw, const Player& pl, AiMemoryTurn& memory);
std::uint32_t trader_limit(const std::vector<CityCensus>& cities, const TickContext& tc);

struct ExpectedDelivery {
    std::uint64_t in_ticks = 0;
    std::uint32_t amount_88 = 0;
};
/// Check the stock immediately before each arrival as well as the end of the planning period.
bool stock_covers_growth(std::uint32_t stock, std::uint32_t capacity, std::uint64_t net_use_88,
                         std::span<const ExpectedDelivery> arrivals);
bool sustained_import(const CityCensus& cc, const TickContext& tc, GoodsId good,
                      BuildingId source = {});
bool needs_bulk_import(const CityCensus& cc, const TickContext& tc, const Player& pl,
                       GoodsId good, std::uint32_t demand);
/// Tons a minute (8.8) of `good` the city's inhabitants asked for since its last booking; 0 until
/// enough of the booking period has passed to tell (ai_needs.cpp).
std::uint32_t city_demand_88(const CityCensus& cc, const TickContext& tc, GoodsId good);
/// Improved mode: unified demand (tons a minute, 8.8) combining resident Menge demand, live
/// booking demand, and construction/upgrade material demand (ai_needs.cpp).
std::uint32_t effective_demand_88(const CityCensus& cc, const TickContext& tc, const Player& pl,
                                  GoodsId good);
/// Improved mode: next population unlock milestone and carrying-capacity target house count
/// derived from the stage table (ai_needs.cpp).
std::uint32_t city_target_houses(const CityCensus& cc, const TickContext& tc, const Player& pl,
                                 const AiProfile& prof);
/// Improved mode: whether `good` is an ore-discovered check on an owned island.
bool ore_found_for_player(const Island& isl, const TickContext& tc, PlayerId pl,
                          const BuildingType& bt);
// ai_supply.cpp
/// Improved mode: gives `free_ship` (empty, idle) a consolidated multi-good route, or expands an
/// existing empty route between the same cities (Phase D.1); true when a route command was emitted.
bool run_supply_routes(const TickContext& tc, const WorldTileSource& wts, const Player& pl,
                       const std::vector<CityCensus>& cities,
                       const std::vector<const Figure*>& ships, const Figure* free_ship,
                       std::vector<Command>& out, AiTraceSink* trace,
                       const FigureRegistry* figures = nullptr);
/// Improved mode: returns the number of distinct supply ship routes currently needed by the empire.
std::uint32_t count_needed_supply_routes(const TickContext& tc, const WorldTileSource& wts,
                                         const Player& pl, const std::vector<CityCensus>& cities,
                                         const std::vector<const Figure*>& ships);
/// Whether every crop `bt` farms grows on the island (ai_needs.cpp).
bool crops_grow(const Island& isl, const TypeRegistry& types, const BuildingType& bt);
/// Whether the island has the ore/mountain/coast/land resource `bt` needs (Phase C.3).
bool resource_available_on(const Island& isl, const TickContext& tc, const BuildingType& bt,
                           std::optional<PlayerId> discovered_by = std::nullopt);
/// Whether the island has the ore a mine of `bt` needs (salt, iron, gold, gems).
bool ore_found(const Island& isl, const TickContext& tc, const BuildingType& bt);
/// Union of all goods needed across the empire's cities plus raw/intermediate inputs of their
/// chains (ai_needs.cpp).
std::vector<GoodsId> empire_supply_goods(const std::vector<CityCensus>& cities,
                                         const TickContext& tc);
/// Cost in 8.8 tons of `good` for one house of group `grp` (ai_needs.cpp).
std::uint64_t house_group_cost_88(const TypeRegistry& types, const SimConfig& cfg,
                                  std::uint32_t grp, GoodsId good);
/// The goods a city's inhabitants ask for at its stage, and at the next once it is large enough
/// to climb (ai_needs.cpp).
std::vector<GoodsId> city_goods(const CityCensus& cc, const TickContext& tc);
/// The building types the player can use in a chain on the island: it may build them, and the
/// island grows their crops and holds their ore. The lambda keeps references to its arguments.
AiChainUsable usable_on(const TickContext& tc, const SerialWorld& sw, const Player& pl,
                        const Island& isl);
// ai_colony.cpp
/// Improved mode: whether the player could found a colony on the island: open land without a
/// city, large enough, and not an island it left a short while ago (AI-LOG-2).
bool colony_island_open(const TickContext& tc, const Player& pl, const Island& isl,
                        const AiMemoryTurn& memory);
/// Improved mode: sends the idle `ship` to scout unexplored ocean sectors without peeking unseen
/// island rectangles (A6) or towards unseen islands in legacy mode; true when it did.
bool run_exploration(const TickContext& tc, const SerialWorld& sw, const WorldTileSource& wts,
                     const Player& pl, const Figure& ship, const std::vector<CityCensus>& cities,
                     AiMemoryTurn& memory, std::vector<Command>& out, AiTraceSink* trace);
/// Improved mode: whether a chain the player can use on the island makes `good`.
bool island_supplies(const TickContext& tc, const SerialWorld& sw, const Player& pl,
                     const Island& isl, GoodsId good);
/// Improved mode: the good the player's next colony is for, by what it is worth (AI-LOG-2); 0
/// when none is worth it. Held while the colony plan is under way.
GoodsId ai_colony_good(const TickContext& tc, const SerialWorld& sw, const Player& pl,
                       const std::vector<CityCensus>& cities, AiMemoryTurn& memory);
/// The goods priority table of a city tier (ai_city.cpp).
std::span<const std::uint32_t> goods_priority(std::uint32_t tier);

/// Whether a city's store of `g` is filled to at least `quarters` quarters (ai_finance.cpp).
bool store_at_least(const CityCensus& cc, GoodsId g, std::uint32_t quarters);
/// Warehouse fill check capped at one Kontor (kAiPauseCapTons = 50t, ai_finance.cpp).
bool pause_store_at_least(const CityCensus& cc, GoodsId g, std::uint32_t quarters);
void run_ai_trade_buffers(const TickContext& tc, const Player& pl, const CityCensus& cc,
                          AiMemoryTurn& memory, std::vector<Command>& out, AiTraceSink* trace);

/// Exact sim land-unit path check (enhanced_gameplay.cpp): returns the final tile reached by
/// `find_land_unit_path` when a route of >= 2 waypoints exists, else nullopt.
std::optional<TileXY> land_unit_path_end(const Island& isl, const TypeRegistry& types,
                                         const SimConfig& cfg, FixedPos start_pos,
                                         std::int32_t tx, std::int32_t ty,
                                         LandPathCache* cache = nullptr);

// ai_memory.cpp
/// One computer player's turn in the improved mode: holds its memory (AiPlayerState) for the
/// turn and, when the turn changed it, emits the AI's own command to save it. Inactive (no
/// memory, no command) in the mode "as in the original".
class AiMemoryTurn {
  public:
    AiMemoryTurn(const TickContext& tc, const Player& pl, std::vector<Command>& out);
    ~AiMemoryTurn();
    AiMemoryTurn(const AiMemoryTurn&) = delete;
    AiMemoryTurn& operator=(const AiMemoryTurn&) = delete;

    [[nodiscard]] bool active() const { return active_; }
    [[nodiscard]] AiPlayerState& state() { return state_; }

    /// Before the city's build turn: closes the city's open tasks. A task whose building stands
    /// where it was ordered is done; any other was refused or lost.
    void begin_city(const CityCensus& cc, const TickContext& tc, AiTraceSink* trace);
    /// The city ordered a building for the need named by `reason` (a step of the build order).
    void placed(const CityCensus& cc, const char* reason, std::uint32_t type, std::int32_t x,
                std::int32_t y, std::uint64_t tick);
    /// Improved mode: whether the city leaves this need alone for now after repeated failures.
    [[nodiscard]] bool locked(const CityCensus& cc, const char* reason, std::uint32_t type,
                              std::uint64_t tick) const;
    /// Improved mode: whether any build need in this city is currently locked after site failures.
    [[nodiscard]] bool has_build_lock(const CityCensus& cc, std::uint64_t tick) const;
    /// The need found no site for its building.
    void no_site(const CityCensus& cc, const char* reason, std::uint32_t type, std::uint64_t tick);
    /// Improved mode: whether the task area is due on this turn; if so, its next turn is set one
    /// period ahead. `original_due` is the rhythm of the mode as in the original, used when the
    /// memory is inactive.
    [[nodiscard]] bool due(AiDomain domain, std::uint64_t tick, bool original_due);
    /// Improved mode: holds a decision of kind `kind` (AiHoldKind, about `type`) for the city
    /// until `until`.
    void hold(const CityCensus& cc, std::uint16_t kind, std::uint64_t until,
              std::uint32_t type = 0u);
    /// Improved mode: whether a quiet window of the decision has run out (the window is then
    /// closed); opens one of `length` ticks when none is open. `hold` restarts it.
    [[nodiscard]] bool window_passed(const CityCensus& cc, std::uint16_t kind, std::uint32_t type,
                                     std::uint64_t tick, std::uint64_t length);
    /// Improved mode: whether such a decision is held for the city at `tick`. A hold that has
    /// run out is dropped, so the memory does not keep it.
    [[nodiscard]] bool held(const CityCensus& cc, std::uint16_t kind, std::uint64_t tick);
    /// Improved mode: whether a city-scoped hold of `(kind, type)` is active at `tick`.
    [[nodiscard]] bool held_type(const CityCensus& cc, std::uint16_t kind, std::uint32_t type,
                                 std::uint64_t tick) const;

    /// Improved mode: holds a decision of the player as a whole (not of one city) about `type`
    /// until `until`.
    void hold_player(std::uint16_t kind, std::uint32_t type, std::uint64_t until);
    /// Improved mode: whether the player holds the decision about `type` at `tick`.
    [[nodiscard]] bool player_holds(std::uint16_t kind, std::uint32_t type,
                                    std::uint64_t tick) const;
    /// Improved mode: what the player's decision of kind `kind` is about at `tick`, if one is held.
    [[nodiscard]] std::optional<std::uint32_t> player_held(std::uint16_t kind,
                                                           std::uint64_t tick) const;
    /// Ends the player's decisions of kind `kind`.
    void release_player(std::uint16_t kind);

    /// Improved mode (AI-FIN-2): the turn's budget, set once the player's cities are counted.
    /// Reservations that lapsed by `tick` are dropped.
    void set_budget(std::int64_t money, std::int64_t net_per_minute,
                    std::uint32_t subsidy_upkeeps_per_minute, std::uint64_t tick,
                    std::int64_t cushion_override = 0);
    [[nodiscard]] std::uint8_t difficulty() const { return difficulty_; }
    /// Layout 3 per-rival diplomatic memory (Phase E.2): creates entry if absent, upgrading layout.
    [[nodiscard]] AiRelationMemory& relation_memory(std::uint32_t other);
    [[nodiscard]] const AiRelationMemory* find_relation_memory(std::uint32_t other) const;
    /// Whether an expensive plan fits the budget (ai_budget_allows); always true when the memory
    /// is inactive. `spend` counts a plan that was ordered against the rest of the turn.
    [[nodiscard]] bool fits(std::int64_t cost, std::int64_t upkeep_per_minute) const;
    [[nodiscard]] const AiBudget& budget() const { return budget_; }
    void spend(std::int64_t cost);
    /// Reserves gold and goods for a plan under way, in place of its earlier reservation.
    void reserve(AiPlanKind plan, CityRef city, std::int64_t gold, std::uint32_t wood,
                 std::uint32_t tools, std::uint64_t until);
    /// The plan spent what it reserved.
    void settle(AiPlanKind plan);
    [[nodiscard]] bool reserved(AiPlanKind plan) const;
    /// Gold held back from the player's other building.
    [[nodiscard]] std::int64_t reserved_gold() const;
    /// Wood and tools (tons) held back in the stock of `city`.
    [[nodiscard]] std::uint32_t reserved_wood(CityRef city) const;
    [[nodiscard]] std::uint32_t reserved_tools(CityRef city) const;

  private:
    std::vector<Command>& out_;
    PlayerId issuer_;
    bool active_ = false;
    std::uint8_t difficulty_ = kAiDefaultDifficulty; ///< world setting prop2
    AiPlayerState state_;
    AiPlayerState before_;
    AiBudget budget_;        ///< this turn's, reservations not included
    std::int64_t spent_ = 0; ///< plans ordered on this turn
};

/// Picks an open-water combat standoff point ~5 tiles from `target_pos` that stays clear of other
/// live ship hulls so attacking warships & pirates pull up into broadside range without overlapping.
inline FixedPos find_naval_standoff_point(const SerialWorld& sw, const WorldTileSource& wts,
                                          std::int32_t ww, std::int32_t wh, FigureId self_id,
                                          FixedPos self_pos, FixedPos target_pos,
                                          std::int32_t preferred_rad = kAiStandoffRadii.front()) {
    const std::int32_t tx = target_pos.x >> kAiFixedPosTileShift;
    const std::int32_t ty = target_pos.y >> kAiFixedPosTileShift;
    auto radii = kAiStandoffRadii;
    radii.front() = preferred_rad;
    auto ship_crowded = [&](std::int32_t qx, std::int32_t qy) -> bool {
        for (const Slot si : sw.figures().ship_slots) {
            const auto& sl = sw.figures().list.slots[si];
            if (!sl.has_value() || sl->expiry_stamp.has_value() || sl->parent.valid() ||
                !sl->nav.has_value() || sl->id == self_id) {
                continue;
            }
            const std::int64_t dx = static_cast<std::int64_t>(sl->pos.x) - qx;
            const std::int64_t dy = static_cast<std::int64_t>(sl->pos.y) - qy;
            if (dx * dx + dy * dy < kAiHullClearSq) {
                return true;
            }
        }
        return false;
    };
    for (const bool require_clear : {true, false}) {
        for (const int rad : radii) {
            std::int32_t best_wx = tx;
            std::int32_t best_wy = ty;
            std::int64_t best_d2 = std::numeric_limits<std::int64_t>::max();
            for (int oy = -rad; oy <= rad; ++oy) {
                for (int ox = -rad; ox <= rad; ++ox) {
                    const int r2 = ox * ox + oy * oy;
                    if (r2 > rad * rad || r2 < (rad - 1) * (rad - 1)) {
                        continue;
                    }
                    const std::int32_t wx = tx + ox;
                    const std::int32_t wy = ty + oy;
                    if (wx < kAiStandoffEdgeTiles || wy < kAiStandoffEdgeTiles ||
                        wx + kAiStandoffEdgeTiles >= ww || wy + kAiStandoffEdgeTiles >= wh) {
                        continue;
                    }
                    if (!wts.tile_is_water(wx, wy)) {
                        continue;
                    }
                    const auto [qx, qy] = tile_centre({wx, wy});
                    if (require_clear && ship_crowded(qx, qy)) {
                        continue;
                    }
                    const std::int64_t sdx = static_cast<std::int64_t>(qx) - self_pos.x;
                    const std::int64_t sdy = static_cast<std::int64_t>(qy) - self_pos.y;
                    const std::int64_t sd2 = sdx * sdx + sdy * sdy;
                    if (sd2 < best_d2) {
                        best_d2 = sd2;
                        best_wx = wx;
                        best_wy = wy;
                    }
                }
            }
            if (best_d2 < std::numeric_limits<std::int64_t>::max()) {
                return tile_centre({best_wx, best_wy});
            }
        }
    }
    return target_pos;
}

} // namespace anno::sim::ai_detail
