// OPEN1503 Enhanced Gameplay Layer: deterministic Diplomacy, Shipbuilding, Military Recruitment,
// Naval Combat, Wildlife/Hunter/Whaler economy closure, Autonomous Free Trader, and In-Sim AI
// (works identically across all multiplayer peers via sim::Seams + 0xF100..0xF105 wire commands).
#pragma once

#include <climits>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include <anno/sim/ai_state.hpp>
#include <anno/sim/apply.hpp>
#include <anno/sim/command.hpp>
#include <anno/sim/config.hpp>
#include <anno/sim/figure.hpp>
#include <anno/sim/seams.hpp>

namespace anno::sim {

class World;
struct Island;
// Woodland capacity for a prospective lodge, before competition and travel delays.
[[nodiscard]] int hunting_site_percent(const Island& isl, const TypeRegistry& types,
                                       const SimConfig& cfg, std::int32_t x, std::int32_t y,
                                       const BuildingType* bt = nullptr,
                                       std::uint8_t rotation = 0u);
struct Player;
struct PlayerTable;

/// Player::flags_a0 bit marking an Aggressive pirate faction (GenPirates::Aggressive).
/// Serialized and hashed in Player::flags_a0 (bit 31 is kAiTemporaryController).
inline constexpr std::uint32_t kPirateAggressiveFlag = 0x40000000u;
/// Packed Pirate state in Player::flags_a0 (kind == 15):
/// bits 0..19 = last spawn game-second (tick / 500), bits 20..23 = explicit TYP+1 (0 = default: 5 if aggressive else 2).
inline constexpr std::uint32_t kPirateLastSpawnSecMask = 0x000FFFFFu;
inline constexpr unsigned kPirateTypShift = 20u;
inline constexpr std::uint32_t kPirateTypMask = 0x00F00000u;
/// Packed Venetian Free Trader state in Player::flags_a0 (kind == 16):
/// bits 8..15 = Tools(41) pool tons, bits 16..23 = Iron(15) pool tons, bits 24..27 = non-human visit counter.
inline constexpr unsigned kVenToolsPoolShift = 8u;
inline constexpr unsigned kVenIronPoolShift = 16u;
inline constexpr unsigned kVenNonHumanVisitsShift = 24u;

/// Returns authentic HE CompLogic Pirate TYP (0..7) from Player::flags_a0 (Mild=2, Aggressive=5).
[[nodiscard]] inline std::uint32_t pirate_typ_from_flags(std::uint32_t flags_a0) {
    const std::uint32_t enc = (flags_a0 & kPirateTypMask) >> kPirateTypShift;
    if (enc > 0u && enc <= 8u) {
        return enc - 1u;
    }
    return (flags_a0 & kPirateAggressiveFlag) != 0u ? 5u : 2u;
}

[[nodiscard]] std::uint32_t pirate_typ_of(const Player& pl);

/// Authentic HE CompLogic Pirate minimum target cargo gold value by TYP 0..7 (d..77e).
[[nodiscard]] inline std::int32_t pirate_min_cargo_gold(std::uint32_t typ) {
    static constexpr std::int32_t kTable[8] = {4000, 3500, 3000, 2500, 2000, 1500, 1000, 500};
    return typ < 8u ? kTable[typ] : 5000;
}

/// OPEN1503 enhanced command wire tags (carried in LegacyRawCmd so kCommandWireVersion=1
/// and existing replay/codec fixtures remain 100% intact).
enum EnhancedWireType : std::uint16_t {
    kWireEnhancedFirst = 0xF100,
    kWireDiplomacy = 0xF100,
    kWireBuildShip = 0xF101,
    kWireRecruitSoldier = 0xF102,
    kWireRepairShip = 0xF103,
    kWireSetAiTakeover = 0xF104,
    kWireAttackMove = 0xF105,
    kWireProspectOre = 0xF106,
    kWireResearch = 0xF107,
    kWireUpgradeWarehouse = 0xF108,
    kWireDisembarkScout = 0xF109,
    kWireMoveLandUnit = 0xF10A,
    kWireDiscoverIsland = 0xF10B,
    kWireShipCannons = 0xF10C,
    kWireSetPriceTier = 0xF10D,
    kWireDismissUnit = 0xF10E,
    /// AI-STATE-1: a computer player's new memory (AiPlayerState). Accepted only from the
    /// computer-player pass inside an advance (InAdvance::ai).
    kWireAiState = 0xF10F,
    /// AI-FIN-1: a city's own tax column (SetCityTaxPayload), from the city's owner.
    kWireSetCityTax = 0xF110,
    kWireStartShipBuild = 0xF111,
    kWireCancelShipBuild = 0xF112,
    kWireFinishShipBuild = 0xF113,
    kWireRenameCity = 0xF114,
    kWireRenameShip = 0xF115,
    /// Authentic HE Free Trader (CHandelCompPlayer) & Pirate (CPirateCompPlayer) AI-only actions.
    kWireTraderAction = 0xF116,
    kWirePirateAction = 0xF117,
    /// Toggle optional any-side building road connection rule (header tag 5 road_access_rules).
    kWireSetRoadAccess = 0xF118,
    kWireSetGolondrina = 0xF119,
    /// Loads or unloads a scout standing on land.
    kWireScoutCargo = 0xF11A,
    kWireEnhancedLast = kWireScoutCargo,
};

/// Enhanced gameplay land-figure job codes (shared by sim, figure layer, minimap & app controls).
enum EnhancedFigureJob : std::uint32_t {
    kJobFirefighter = 0x20u, // Authentic ROUTETYPE::LOESCH (32), Figure 145 (Feuerwehr)
    kJobScoutMule = 0x3Au,
    kJobSoldierPatrol = 0x3Bu,
    kJobScoutPatrol = 0x3Cu,
    kJobHunterPatrol = 0x3Du,
    kJobWildlife = 0x3Eu,
    kJobWhalerBoat = 0x3Fu,
};
/// TransportState::wait of a scout or soldier that holds its place instead of wandering.
enum : std::uint32_t { kManualMoveSentinel = 0xFFFF0000u };

/// Default service & overlay radius (tiles) for Fire Brigades (1350, whose Anlagen HEAD radius is 0).
inline constexpr std::uint32_t kFireBrigadeServiceRadius = 40u;

enum class DiplomacyKind : std::uint8_t {
    DeclareWar = 1,
    ProposePeace = 2,
    TradeAgreement = 3,
    Alliance = 4,
    SendTribute = 5,
    CancelTreaty = 6,
    DeclineOffer = 7,
    PayTribute = 8, ///< all of what a scenario's script asks (MissionTribute)
};

inline constexpr std::uint8_t kDiplomacyOfferPeace = 0x01u;
inline constexpr std::uint8_t kDiplomacyOfferTrade = 0x02u;
inline constexpr std::uint8_t kDiplomacyOfferAlliance = 0x04u;

/// Returns `observer`'s current diplomatic standing/attitude (0..100) toward `target`, packed in
/// `Relation::credit` low byte (0 = uninitialized default: 50 Neutral, 65 Venice, 55 Natives, 15 Pirates).
[[nodiscard]] std::uint8_t diplomacy_attitude(const Player& observer, const Player& target);

/// Returns outgoing pending treaty offer bitmask (`kDiplomacyOffer*`) from `from` toward `target`.
[[nodiscard]] std::uint8_t diplomacy_pending_offers(const Player& from, PlayerId target);

/// Returns ships lost by `victim` to `killer` during their current war (improved mode, bits 11..15).
[[nodiscard]] std::uint8_t diplomacy_war_ship_losses(const Player& victim, PlayerId killer);

/// Symmetric war check (respects explicit `Relation::war` and default Pirate hostility).
[[nodiscard]] bool diplomacy_at_war(const PlayerTable& players, PlayerId a, PlayerId b);

struct DiplomacyPayload {
    PlayerId target;
    DiplomacyKind kind = DiplomacyKind::TradeAgreement;
    std::uint32_t gold = 0;
};

struct BuildShipPayload {
    CityRef city;
    std::uint32_t figure_kind = 1503; // 1501=SmallTrade, 1502=LargeTrade, 1503=Explorer, 1504=Warship
};

struct StartShipBuildPayload {
    CityRef city;
    BuildingId shipyard;
    std::uint32_t figure_kind = 1502;
    std::uint32_t cannons = 0;
};

struct CancelShipBuildPayload {
    CityRef city;
    BuildingId shipyard;
};

struct RecruitSoldierPayload {
    CityRef city;
    std::uint32_t figure_kind = 700; // soldier figure type (700 = Pikeman)
    BuildingId fortress{};           // optional explicit Fortress/Academy/Siege Works ID
};

struct RepairShipPayload {
    FigureId ship;
};

struct SetAiTakeoverPayload {
    PlayerId player;
    bool ai_enabled = false;
    /// 0/1 = release/enable AI takeover (legacy bool), 2 = ActivateHuman (JIP converts AI/Open
    /// slot to human kind=8), 3 = HostChanged (MP host migration updates World::config_.host_player).
    std::uint8_t mode = 0;
};

struct ProspectOrePayload {
    IslandId island;
    std::int32_t x = 0;
    std::int32_t y = 0;
};

struct ResearchPayload {
    std::uint32_t research_id = 0;
};

struct UpgradeWarehousePayload {
    CityRef city;
};

struct DisembarkScoutPayload {
    FigureId ship;
    std::int32_t target_x = 0;
    std::int32_t target_y = 0;
};

struct MoveLandUnitPayload {
    FigureId unit;
    std::int32_t target_x = 0;
    std::int32_t target_y = 0;
};

struct DiscoverIslandPayload {
    IslandId island;
};

struct ShipCannonsPayload {
    FigureId ship;
    std::int32_t delta = 0; // +1 mount cannon from nearby Kontor, -1 unmount to Kontor
};

struct SetPriceTierPayload {
    std::uint8_t tier = 1; // 0 = Low, 1 = Normal, 2 = High (WorldSettings::prop10)
};

struct DismissUnitPayload {
    FigureId unit;
};

/// Ship attack / coastal bombardment command (kWireAttackMove = 0xF105).
/// mode = 0: attack hostile ship/unit/building at (target_x, target_y) (pursue if > 8 tiles).
/// mode = 1: force-bombard tile (target_x, target_y) (clears blocking trees/buildings in range).
/// mode = 2: internal sim automatic coastal building bombardment pulse.
struct AttackMovePayload {
    FigureId ship;
    std::int32_t target_x = 0;
    std::int32_t target_y = 0;
    std::uint8_t mode = 0;
};

/// Result of deterministic integer 3D ballistic line-of-sight check.
struct CannonLosResult {
    bool clear = true;
    TileXY blocker_tile{0, 0};
    std::uint32_t blocker_object = 0;
};

/// AI-FIN-1: the tax column of one city (0 low, 1 normal, 2 high: the columns of the goods' tax
/// table), or CityTaxTable::kClear to book it with the world's column again.
struct SetCityTaxPayload {
    CityRef city;
    std::uint8_t column = 1;
};

struct RenameCityPayload {
    CityRef city;
    std::string name;
};

struct RenameShipPayload {
    FigureId ship;
    std::string name;
};

/// What a ship of a figure kind costs at the shipyard, and the cannons it is launched with.
struct ShipCost {
    std::int64_t gold = 0;
    std::uint32_t wood_tons = 0;
    std::uint32_t cloth_tons = 0;
    std::uint32_t cannons = 0;
};
[[nodiscard]] ShipCost ship_cost(std::uint32_t kind);

/// A ship on the stocks: built, paid for, and blocked (the bit is one of the move-blocked mask's)
/// until its build time has passed. Each shipyard of a city holds one.
inline constexpr std::uint32_t kShipOnStocksState = 0x2000u;
/// Ticks a ship takes to build for each gold coin it costs: a small trader three minutes, a large
/// warship eight (tuning).
inline constexpr std::uint32_t kShipBuildTicksPerGold = 60u;
/// The ticks a ship of a figure kind spends on the stocks.
[[nodiscard]] std::uint32_t ship_build_ticks(std::uint32_t kind);

/// Authentic Anno 1503 maximum mounted cannons for a ship figure kind (FigurenHeader LOGIC[0x26]).
[[nodiscard]] std::uint32_t ship_max_cannons(const TypeRegistry& types, std::uint32_t kind);

/// Authentic Anno 1503 ship cannon DPS per second (300 dmg/shot,
/// cooldown = 1.5*f0 for 1 cannon, 2*f0/cannons for >=2 cannons; 0 cannons = unarmed).
[[nodiscard]] std::uint32_t ship_cannon_dps(const TypeRegistry& types, std::uint32_t kind,
                                            std::uint32_t mounted_cannons,
                                            bool has_ship_cannons_tech = false,
                                            bool def_reinforced_hull = false,
                                            std::uint32_t defender_max_hp = 10000u);

/// Research-aware land unit combat stats & max HP (used by live combat, recruitment, and tests).
struct LandUnitCombatStats {
    std::int32_t range_tiles = 1;
    std::uint32_t dmg = 40;
    bool ranged = false;
    std::int32_t range_q8 = 192;
    std::int32_t min_range_q8 = 0;
    std::uint32_t cooldown_ticks = 750;
    std::int32_t splash_radius_q8 = 0;
    std::uint32_t upkeep = 2;
    bool high_arc = false;
    bool can_damage_buildings = false;
    bool can_damage_ships = false;
};
[[nodiscard]] LandUnitCombatStats land_unit_combat_stats(std::uint32_t kind, std::uint32_t job,
                                                         const Player* owner);
[[nodiscard]] std::uint32_t land_unit_max_hp(std::uint32_t kind, const Player* owner);
[[nodiscard]] std::uint32_t land_unit_upkeep(std::uint32_t kind);
[[nodiscard]] std::uint32_t land_counter_percent(std::uint32_t attacker_kind,
                                                 std::uint32_t defender_kind);
[[nodiscard]] std::uint32_t land_armor_mitigation(std::uint32_t dmg, std::uint32_t defender_kind,
                                                  const Player* defender_owner);

/// Decodes Anlagen HEAD[0x14..0x17] f32 object_height to terrain height units (1.0 -> 16, int-only).
[[nodiscard]] std::uint32_t building_object_height_q4(const BuildingType& bt);

/// Returns a building's current hit points (uses Building::byte0e: >=128 undamaged = max_hp,
/// 1..127 = damaged ratio).
[[nodiscard]] std::uint32_t building_current_hp(const Building& b, const TypeRegistry& types);

/// Deterministic integer 3D parabolic line-of-sight test matching:
/// marches 1/3-tile sub-cells and blocks flat cannonballs (arc_peak_h=10) on hills, trees, and
/// intervening buildings whose walk_mask is occupied and terrain_h + object_height >= arc_h.
[[nodiscard]] CannonLosResult check_cannon_los(const World& world, FixedPos from,
                                               std::int32_t from_h, FixedPos to, std::int32_t to_h,
                                               std::int32_t arc_peak_h,
                                               BuildingId ignore_target_building,
                                               TileXY ignore_target_tile);

/// Whether land units can stand on world tile (wx, wy): no sea, cliff, rock, tree or building.
/// `through_plants`: or could if nothing grew there.
[[nodiscard]] bool land_walkable(const World& world, std::int32_t wx, std::int32_t wy,
                                 bool through_plants = false);

/// Authentic Anno 1503 research technology entry ( + AnnoGame.dll).
struct ResearchSpec {
    std::uint32_t id = 0;
    std::uint8_t category = 0; // 0 Weapons, 1 Military, 2 Maritime, 3 Civilian
    const char* name = "";
    std::uint16_t cost_knowledge = 0; // whole Knowledge points (x256 in City::knowledge_q8)
    std::uint16_t cost_gold = 0;
    std::uint8_t pre1 = 0; // prerequisite research id (0 = none)
    std::uint8_t pre2 = 0;
    bool requires_university = false;
    bool initial_researchable = false;
};

/// Full 39-entry Anno 1503 research catalog.
[[nodiscard]] std::span<const ResearchSpec> research_catalog();
[[nodiscard]] const ResearchSpec* find_research_spec(std::uint32_t id);
/// Updates bit 0 (researchable) on `player.research.state` for every entry whose prerequisites are met.
void sync_research_unlocks(Player& player);

/// AI-FIN-4: whether a player gets the gold subsidy at all: computer players (kind 12 or 13) that
/// do not build for free, in the mode as in the original and, while kAiSubsidyInImprovedMode
/// holds, in the improved mode.
[[nodiscard]] bool ai_subsidy_eligible(const Player& player, bool ai_improved,
                                       bool ai_subsidy = true);
/// AI-FIN-4: the subsidy an eligible player gets at an upkeep with `money` gold: the amount of
/// the first step of the subsidy table its gold is below, 0 above all of them.
[[nodiscard]] std::int64_t ai_subsidy_for_gold(std::int64_t money);
/// AI-FIN-4: the gold subsidy a computer player gets at its upkeep, 0 when none is due. The
/// caller still checks that the player has a city.
[[nodiscard]] std::int64_t ai_subsidy_amount(const Player& player, bool ai_improved,
                                             bool ai_subsidy = true);

// Typed builders creating wire-serializable sim::Body commands for singleplayer & multiplayer!
[[nodiscard]] Body make_diplomacy_cmd(const DiplomacyPayload& p);
[[nodiscard]] Body make_build_ship_cmd(const BuildShipPayload& p);
[[nodiscard]] Body make_recruit_soldier_cmd(const RecruitSoldierPayload& p);
[[nodiscard]] Body make_repair_ship_cmd(const RepairShipPayload& p);
[[nodiscard]] Body make_set_ai_takeover_cmd(const SetAiTakeoverPayload& p);
[[nodiscard]] Body make_prospect_ore_cmd(const ProspectOrePayload& p);
[[nodiscard]] Body make_research_cmd(const ResearchPayload& p);
[[nodiscard]] Body make_upgrade_warehouse_cmd(const UpgradeWarehousePayload& p);
[[nodiscard]] Body make_disembark_scout_cmd(const DisembarkScoutPayload& p);
[[nodiscard]] Body make_move_land_unit_cmd(const MoveLandUnitPayload& p);
[[nodiscard]] Body make_discover_island_cmd(const DiscoverIslandPayload& p);
[[nodiscard]] Body make_ship_cannons_cmd(const ShipCannonsPayload& p);
[[nodiscard]] Body make_set_price_tier_cmd(const SetPriceTierPayload& p);
/// Building materials for main markets, from or back to a ship or warehouse in reach.
[[nodiscard]] Body make_scout_cargo_cmd(FigureId scout, bool load);
[[nodiscard]] Body make_dismiss_unit_cmd(const DismissUnitPayload& p);
[[nodiscard]] Body make_attack_move_cmd(const AttackMovePayload& p);
[[nodiscard]] Body make_start_ship_build_cmd(const StartShipBuildPayload& p);
[[nodiscard]] Body make_cancel_ship_build_cmd(const CancelShipBuildPayload& p);
[[nodiscard]] Body make_set_city_tax_cmd(const SetCityTaxPayload& p);
/// AI-STATE-1: replaces the issuer's entry in the ai_state table with `state` (an entry equal to
/// a fresh AiPlayerState for that player removes it, so the table stays canonical).
[[nodiscard]] Body make_ai_state_cmd(const AiPlayerState& state);
struct TraderActionPayload {
    enum class Kind : std::uint8_t {
        PoolAccrual = 0,
        DockedTrade = 1,
        SpawnShip = 2,
        SetPort = 3,
    };
    Kind kind = Kind::PoolAccrual;
    FigureId ship;
    CityRef city;
    std::uint32_t aux = 0;
};

struct PirateActionPayload {
    enum class Kind : std::uint8_t {
        SpawnShip = 0,
        WhiteFlagPlunder = 1,
        SetPursuit = 2,
    };
    Kind kind = Kind::SpawnShip;
    FigureId ship;
    FigureId target;
    std::uint32_t aux = 0;
};

[[nodiscard]] Body make_rename_city_cmd(const RenameCityPayload& p);
[[nodiscard]] Body make_rename_ship_cmd(const RenameShipPayload& p);
[[nodiscard]] Body make_trader_action_cmd(const TraderActionPayload& p);
[[nodiscard]] Body make_pirate_action_cmd(const PirateActionPayload& p);
[[nodiscard]] Body make_set_road_access_cmd(bool any_side);
/// Host command to enable or disable new La Golondrina orders.
[[nodiscard]] Body make_set_golondrina_cmd(bool enabled);
/// Settle an active scenario tribute demand to `demander` (deducting gold and goods).

/// Parses and executes an enhanced command (0xF100..0xF119) inside World::apply.
[[nodiscard]] ApplyResult apply_enhanced_command(World& world, const Command& cmd,
                                                 const LegacyRawCmd& raw);

/// Optional non-state diagnostic record emitted by the in-sim AI when an `AiTraceSink` is attached
/// (measurement only, never sim state, never hashed or saved).
struct AiTraceRecord {
    std::uint64_t tick = 0;
    PlayerId player;
    CityRef city;
    const char* task = "";
    std::uint32_t detail_id = 0;
    std::int32_t x = 0;
    std::int32_t y = 0;
    const char* note = "";
};

struct AiTraceSink {
    void (*emit)(void* user, const AiTraceRecord& rec) = nullptr;
    void (*on_pass_begin)(void* user, std::uint64_t tick) = nullptr;
    void (*on_pass_end)(void* user, std::uint64_t tick) = nullptr;
    void* user = nullptr;
};

/// Returns a Seams table wired with OPEN1503's deterministic Enhanced Gameplay systems
/// (Wildlife/Hunter/Whaler/FreeTrader city pass, Naval Combat figure tick, Defeat check, In-Sim AI).
[[nodiscard]] Seams enhanced_seams(const SimConfig& cfg = {});
/// Overload attaching an optional non-state AI trace observer (never hashed or saved).
[[nodiscard]] Seams enhanced_seams(const SimConfig& cfg, AiTraceSink* ai_trace);

/// Headless/testing sandbox grant: sets `player` gold to at least `gold`, expands warehouse
/// capacity on every city owned by `player`, and stocks goods to at least `tons_each` tons.
/// Only used by headless playthrough verification harnesses (never exposed in multiplayer).
void sandbox_grant_resources(World& world, PlayerId player, std::int64_t gold,
                             std::uint32_t tons_each, bool unlock_all_stages = false);

/// Headless/testing helper: zeroes all city stocks and ship holds owned by `player` so
/// subsequent production-chain & trade-route measurements reflect 100% real output.
void sandbox_clear_stocks(World& world, PlayerId player);

/// Headless/testing helper: ignites a burnable building directly (used by fire disaster tests).
bool sandbox_ignite_building(World& world, BuildingId building, std::uint16_t intensity = 100u);

} // namespace anno::sim
