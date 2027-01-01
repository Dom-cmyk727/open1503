// The computer players' tuning values. Each says what it follows from; a value marked "tuning"
// comes from the existing build order without a recorded derivation and is kept as is, so that
// the game stays the same. Such values are candidates for the measurement protocol
// . tools/ai/check_ai_constants.py keeps new ones documented.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace anno::sim::ai_detail {

/// Existing human-seat AI takeover bit in flags_a0 (enhanced_gameplay.cpp).
constexpr std::uint32_t kAiTemporaryController = 0x80000000u;
/// Tuning: test optional growth over two minutes and allow an extra quarter of a voyage for delays.
constexpr std::uint64_t kAiGrowthForecastMinutes = 2u;
constexpr std::uint64_t kAiArrivalDelayDivisor = 4u;

/// Simulation ticks per game minute (the clock runs 500 ticks per second).
constexpr std::uint64_t kTicksPerMinute = 30000u;
/// One computer-player pass per game second.
constexpr std::uint64_t kAiPassTicks = 500u;
/// Players take turns: a player acts on every 4th pass, so every 4 s.
constexpr std::uint64_t kAiTurnPasses = 4u;
/// Patrolling scouts look for ore every 5 s.
constexpr std::uint64_t kScoutOrePeriodTicks = 2500u;
/// Radius in tiles in which a patrolling scout finds ore: the same 8 tiles as the seam's check.
constexpr std::int32_t kScoutOreRadius = 8;
/// Trade lists are revised on every 5th turn of a player: every 20 s.
constexpr std::uint64_t kTradeListTurns = 5u;
/// Diplomacy is evaluated on every 30th turn of a player: every 120 s.
constexpr std::uint64_t kDiplomacyTurns = 30u;

/// Road tiles a city aims for: a base plus a share per house, capped. The cap follows the
/// road count of large computer cities in the original game (about 670 to 940 tiles); base and
/// share per house are tuning.
constexpr std::uint32_t kRoadTilesBase = 220u;
constexpr std::uint32_t kRoadTilesPerHouse = 14u;
constexpr std::uint32_t kRoadTilesMax = 750u;
/// Markets per city at most; large computer cities in the original game have 3 to 6.
constexpr std::uint32_t kMaxMarketsPerCity = 6u;
/// Tiles from a stonemason's centre to a quarry entrance within which its worker gets stone:
/// the worker walks only inside its radius-12 disc (mason.cpp), so a far or winding way leaves
/// it. In the 120-min audit every AI mason with a quarry 9+ tiles away never got any stone.
constexpr std::int32_t kMasonQuarryReach = 8;

/// A ship below this share of its hit points (percent) goes home for repair (tuning).
constexpr std::uint32_t kRepairHpPercent = 45u;
/// Improved mode: an armed warship actively fighting an enemy ship within cannon range stays in
/// the battle down to this HP share (percent) unless its opponent is even closer to sinking (tuning).
constexpr std::uint32_t kEngagedWarshipRetreatHpPercent = 25u;
/// A ship within this many tiles of its home dock counts as arrived for repair (tuning).
constexpr std::int64_t kDockArrivalTiles = 10;
/// Tiles within which a warship looks for a hostile ship to intercept (tuning).
constexpr std::int64_t kInterceptRadiusTiles = 220;
/// A fleet told to hold its fire still defends this far around its own cities.
constexpr std::int64_t kAiHoldFireRadiusTiles = 40;
/// A pirate ship below this share of its hit points (percent) retreats (tuning).
constexpr std::uint32_t kPirateRetreatHpPercent = 30u;
/// Tuning: Mild pirates patrol their home corner for 20 game minutes before raiding.
constexpr std::uint64_t kPirateGraceMildTicks = 20u * kTicksPerMinute;
/// Tuning: Aggressive pirates patrol their home corner for 10 game minutes before raiding.
constexpr std::uint64_t kPirateGraceAggressiveTicks = 10u * kTicksPerMinute;
/// Tuning: Mild pirates skip targets whose owner has founded no city yet during the first 30 min.
constexpr std::uint64_t kPirateMildNoCityGraceTicks = 30u * kTicksPerMinute;
/// Tuning: Mild pirates pursue targets within 180 tiles instead of hunting map-wide.
constexpr std::int64_t kPirateMildAggroRangeSq = (180LL * 256LL) * (180LL * 256LL);
/// Tuning: corner patrol box width (tiles) for pirates during their grace period.
constexpr std::int32_t kPirateHomePatrolBoxTiles = 96;
/// Tuning: minimum border margin (tiles) for pirate patrol and retreat waypoints.
constexpr std::int32_t kPirateBorderMarginTiles = 24;
/// Tuning: pirate patrol waypoint refresh period (30 game seconds).
constexpr std::uint64_t kPiratePatrolPeriodTicks = 15000u;

/// Trade ships a computer player builds at most: one per city plus one, up to this cap (tuning).
constexpr std::uint32_t kMaxTraderShips = 4u;
/// Gold a computer player keeps at least before it sends a colony expedition, unless the
/// trading post costs more (tuning).
constexpr std::int64_t kColonyExpeditionGold = 2200;
/// A colony ship sails once it carries this much wood and tools (tons) for the warehouse and the
/// first buildings (tuning).
constexpr std::uint32_t kColonyShipWood = 15u;
constexpr std::uint32_t kColonyShipTools = 8u;
/// An aggressive computer player declares war at the earliest after 40 game minutes.
constexpr std::uint64_t kWarEarliestTicks = 40u * kTicksPerMinute;

/// Improved mode only: after this many failures in a row (no site found, or the building did
/// not appear) a city leaves that need alone for a while (tuning).
constexpr std::uint32_t kAiLockAfterFails = 3u;
/// The first lock lasts this long; each further lock of the same need one step longer, up to
/// kAiLockMaxSteps steps (tuning).
constexpr std::uint64_t kAiLockTicks = 2u * kTicksPerMinute;
constexpr std::uint32_t kAiLockMaxSteps = 4u;

/// Improved mode only: how often each task area (AiDomain: city, research, trade, fleet,
/// diplomacy) gets a turn, in ticks. A player's turn comes every kAiPassTicks * kAiTurnPasses
/// ticks; trade and diplomacy keep the rhythm of the mode as in the original. Research and the
/// fleet act every other turn, so the city's build order gets the turns between (tuning).
constexpr std::uint64_t kAiTurnTicks = kAiPassTicks * kAiTurnPasses;
constexpr std::uint64_t kAiCityPeriodTicks = kAiTurnTicks;
constexpr std::uint64_t kAiResearchPeriodTicks = 2u * kAiTurnTicks;
constexpr std::uint64_t kAiTradePeriodTicks = kTradeListTurns * kAiTurnTicks;
constexpr std::uint64_t kAiFleetPeriodTicks = 2u * kAiTurnTicks;
constexpr std::uint64_t kAiDiplomacyPeriodTicks = kDiplomacyTurns * kAiTurnTicks;

/// The difficulty levels of the world setting prop2: 0 is the easiest, 3 the hardest, and
/// generated worlds use 2 (the scenarios hold 0 to 3).
constexpr std::uint8_t kAiDefaultDifficulty = 2u;
constexpr std::uint8_t kAiHardestDifficulty = 3u;
/// The city limit of a profile stays within the range the computer players accept (MAXSTADT
/// 0 to 8), and at least one city.
constexpr std::int32_t kAiMinCityLimit = 1;
constexpr std::int32_t kAiMaxCityLimit = 8;
/// Improved mode only: the difficulty changes the city limit of the profile by this many cities
/// (tuning; at least 1, at most 8)...
constexpr std::array<std::int32_t, 4> kAiCityLimitByDifficulty = {-2, -1, 0, 1};
/// ... gives the easiest level a slower build order ...
constexpr std::uint64_t kAiEasyCityPeriodTicks = 2u * kAiTurnTicks;
/// ... and lets research and the fleet act every turn on the hardest (tuning).
constexpr std::uint64_t kAiHardStrategyPeriodTicks = kAiTurnTicks;

/// One step of the gold subsidy: the amount a computer player gets when its gold is below.
struct AiSubsidyStep {
    std::int64_t below;
    std::int64_t amount;
};
/// The gold subsidy of the mode as in the original: a computer player (kind 12 or 13) with a
/// city gets, at its upkeep, the amount of the first step its gold is below. The steps follow
/// the original game's subsidy table: below 2 500 gold 1 375, below 5 000 gold 539.
constexpr std::array<AiSubsidyStep, 2> kAiSubsidySteps = {{{2500, 1375}, {5000, 539}}};
/// Whether the improved mode pays the subsidy as well. For now it does: without it the computer
/// players' cities lose 200 to 300 gold a minute, because their running costs exceed what the
/// inhabitants of the low stages buy, and a quarter of the computer players go bankrupt within
/// two hours (measurement, 3 maps x 4 phases x 120 min). The budget forecast counts the subsidy
/// as income. Set to false once the cities earn their keep.
constexpr bool kAiSubsidyInImprovedMode = true;

/// Improved mode only: the debt ladder (AI-FIN-3). From this much debt a computer player
/// switches off production it has in surplus and dismisses surplus soldiers; its tax policy
/// raises the rates from the same point (tuning, the plan's first step).
constexpr std::int64_t kAiDebtStep1 = -1000;
/// From this much debt it also weighs switching off against demolishing ...
constexpr std::int64_t kAiDebtStep2 = -5000;
/// ... and from this much it demolishes what no city needs and, if still losing, gives up its
/// most expensive city, never the capital (the plan's steps, tuning).
constexpr std::int64_t kAiDebtStep3 = -10000;
/// A good is in surplus in a city when its store is at least three quarters full; a city needs it
/// while its store is less than half full; a switched-off line runs again once its store is less
/// than a quarter full (tuning).
constexpr std::uint32_t kAiSurplusQuarters = 3u;
constexpr std::uint32_t kAiNeedQuarters = 2u;
constexpr std::uint32_t kAiRestartQuarters = 1u;
constexpr std::uint32_t kQuartersPerStore = 4u;
/// The debt ladder sends at most this many switch, demolish or dismiss commands a finance turn,
/// so a city is not stripped at once (tuning).
constexpr std::uint32_t kAiDebtActionsPerTurn = 4u;
/// A Demolish command holds at most 8 190 tiles (command.hpp); a city given up sends one tile per
/// building, far fewer.
constexpr std::size_t kAiGiveUpMaxTiles = 8190u;
/// A player gives up a city only while it holds one besides the capital.
constexpr std::size_t kAiMinCitiesToGiveUp = 2u;
/// A city's trade list 1 is its sell list (list 0 the buy list, as the trade lists use them).
constexpr std::size_t kSellList = 1u;

/// Improved mode only: trade lists by stock buffer (AI-FIN-5). The free trader calls at a city
/// every 7 500 ticks (15 s, the gather period of enhanced_gameplay.cpp): the round trip of a
/// city's trade-list supply.
constexpr std::uint64_t kAiTraderVisitTicks = 7500u;
/// A buffer also covers two game minutes on top, for a missed call or a trader at war (tuning).
constexpr std::uint64_t kAiBufferSafetyTicks = 2u * kTicksPerMinute;
/// A buffer is at least this many tons, so a list entry never asks for nothing (tuning).
constexpr std::uint32_t kAiBufferMinTons = 4u;
/// An entry's amount rises when the buffer exceeds it by at least this many tons and falls when
/// the buffer is at most a half of it (tuning).
constexpr std::uint32_t kAiBufferStepTons = 2u;
constexpr std::uint32_t kAiBufferLowerDiv = 2u;
/// ... and only after five game minutes without a raise (tuning).
constexpr std::uint64_t kAiBufferHoldTicks = 5u * kTicksPerMinute;
/// The use per minute is read from what the inhabitants asked for since the last booking, once at
/// least half of the booking period has passed (shorter spans are too noisy).
constexpr std::uint32_t kAiUseMinShareOfPeriod = 2u;
/// Improved mode only: the tax policy keeps this many columns below the highest (one step of
/// reserve, so a city can still be squeezed shortly before bankruptcy).
constexpr std::uint32_t kAiTaxReserveSteps = 1u;
/// Improved mode only: a city lacks a good when its inhabitants asked for it since the last
/// booking and less than this many tons are in stock (tuning: an empty store).
constexpr std::uint32_t kAiTaxShortageTons = 1u;
/// Improved mode only: a city keeps its low rate this long after its last shortage: two
/// game minutes, so the rate does not flip back after each booking (tuning).
constexpr std::uint64_t kAiTaxHoldTicks = 2u * kTicksPerMinute;

/// A building type's running costs hold two values, idle and working (BuildingType::
/// running_cost); a plan's forecast uses the working one.
constexpr std::size_t kRunningCostValues = 2u;
constexpr std::size_t kRunningCostWorking = 1u;
/// Improved mode only: the budget check of expensive plans (AI-FIN-2). The forecast gold must
/// stay at least this cushion above zero (tuning: about a small building's cost)...
constexpr std::int64_t kAiBudgetCushion = 1000;
/// ... up to this horizon, the plan's 30 minutes ...
constexpr std::uint32_t kAiBudgetHorizonMinutes = 30u;
/// ... and a plan starts to yield this many minutes after it was ordered (tuning: a building
/// stands and works, a ship sails, within a few minutes).
constexpr std::uint32_t kAiPlanYieldMinutes = 5u;
/// A building that is no house, producer, market or warehouse counts as an expensive plan from
/// this cost on (tuning: above the cheap public buildings).
constexpr std::int64_t kAiExpensiveBuildingGold = 500;
/// An unspent reservation lapses after this long: ten game minutes, longer than an expedition
/// to load, sail and found a colony usually takes (tuning).
constexpr std::uint64_t kAiReservationTicks = 10u * kTicksPerMinute;

/// Improved mode only: the needs and production chains (AI-ECO-1, AI-ECO-3). A city plans for the
/// next stage's needs too once it has this many houses: the city build order's own mark for the
/// settler chains (tuning).
constexpr std::size_t kAiNextStageMinHouses = 12u;
/// The goods priority table that orders the needs: the fullest one, of the highest tier it has.
constexpr std::uint32_t kAiNeedOrderTier = 2u;
/// A chain is at most this many links deep: the deepest in the data, tools from iron from ore
/// and charcoal from wood, has four (tuning: room for a mod's longer chains).
constexpr std::uint32_t kAiChainMaxDepth = 6u;
/// A producer's score is its output per running cost, in this many fractional bits, so that
/// cheap producers with small rates still compare.
constexpr std::uint32_t kAiChainScoreShift = 16u;
/// Improved mode only: the maintenance pass clears at most this many tiles a turn, one command
/// (tuning: a row's stray fields at once, without a long command).
constexpr std::size_t kAiMaintenanceTilesPerTurn = 16u;
/// The production kind of a fisher in the data: a farm that goes on the coast.
constexpr std::string_view kAiFisherProdtype = "FISCHER";

/// Improved mode only: the supply routes between a player's own cities (AI-LOG-4). A route takes
/// at most this many ships per good: the plan's cap, so one shortage cannot bind the whole fleet.
constexpr std::uint32_t kAiMaxShipsPerGood = 4u;
/// A city is short of food in an emergency below this much in store: what a small town eats in
/// a few minutes (tuning). Such a need is served before every other.
constexpr std::uint32_t kAiFoodEmergencyTons = 10u;
/// A need whose demand the booking cannot tell yet counts as one ton a minute (8.8), so that it
/// still gets one ship.
constexpr std::uint32_t kAiSupplyMinDemand88 = 256u;
/// A ship's speed is given per stepper unit of this many ticks (the navigation's unit).
constexpr std::uint64_t kAiTicksPerStepperUnit = 5u;

/// Improved mode only: the colonies (AI-LOG-2). An island is a colony site from this side length
/// on, as the mode as in the original takes it.
constexpr std::uint32_t kAiColonyMinIslandSide = 48u;
/// The score an island gets for supplying the good, the same as in the mode as in the original;
/// the distance to the ship then decides between such islands.
constexpr std::int64_t kAiColonySupplyScore = 1500;
/// A city's inhabitants that never had a good are taken to ask for this many tons a minute of it
/// per hundred inhabitants, 8.8 (tuning: one ton a minute a hundred, the order of what a city
/// books of one good it has).
constexpr std::uint64_t kAiColonyDemandPer100Residents88 = 256u;
/// An island the player gave up is no colony site for 45 minutes (the plan's value).
constexpr std::uint64_t kAiAvoidLeftIslandTicks = 45u * kTicksPerMinute;

/// Improved mode only: exploring (AI-LOG-1). A ship looks at an unknown island from this far off
/// its edge: inside the 14 tiles from which a passing ship reveals an island.
constexpr std::int32_t kAiExploreOffshoreTiles = 6;
/// Ships keep this far from the map's edge, as the warships' patrol does.
constexpr std::int32_t kAiMapEdgeTiles = 5;

/// A round trip sails the distance there and back.
constexpr std::uint64_t kAiLegsPerRoundTrip = 2u;
/// A supply route has two stops: the city that sends and the city that receives.
constexpr std::size_t kAiSupplyRouteStops = 2u;
/// A ship's speed is q32: 32 fractional bits.
constexpr unsigned kAiQ32Bits = 32u;
/// The colony demand is given per hundred inhabitants.
constexpr std::uint64_t kAiResidentsPerHundred = 100u;

/// Improved mode only: the stage's services and food (AI-ECO-1). A city plans services once it
/// has this many houses: the build order's own mark for its first chapel.
constexpr std::size_t kAiServiceMinHouses = 4u;
/// A service building goes up once this many houses lack the service: the build order's mark
/// for a second chapel or inn.
constexpr std::uint32_t kAiServiceMinUncovered = 5u;
/// A service building whose data gives no action radius serves this far (tiles), the radius of
/// a chapel or inn in the data.
constexpr std::uint32_t kAiServiceDefaultReach = 20u;
/// Food is planned for this share of the demand, in percent, so that households fill up to the
/// next stage score and survive Citizen population jumps without overbuilding farms (tuning).
constexpr std::uint64_t kAiFoodMarginPercent = 130u;
/// Percent.
constexpr std::uint64_t kAiPercent = 100u;

/// Improved mode only: a city besides the capital is judged once in this window (AI-LOG-3); one
/// that has neither grown nor produced by then is given up (tuning).
constexpr std::uint64_t kAiYoungCityWatchTicks = 30u * kTicksPerMinute;
/// A city with fewer inhabitants than this has not grown: a handful of pioneer houses (tuning).
constexpr std::uint32_t kAiStalledCityResidents = 40u;
/// Improved mode only: the fleet (AI-LOG-5). Traders kept free besides those on supply routes:
/// one for the next colony and one for the next route (tuning).
constexpr std::uint32_t kAiSpareTraders = 2u;
/// At most this many warships guard the player's cities, one each (tuning).
constexpr std::uint32_t kAiMaxGuardShips = 4u;
/// A ship takes cannons from a warehouse at most this many tiles away, squared, as the command
/// that mounts them allows.
constexpr std::int32_t kAiArmReachSq = 144;

/// Number of population tiers in BGruppen.dat (0 Pioneer .. 4 Aristocrat).
constexpr std::size_t kAiHouseTiers = 5u;
/// Highest house tier index that upgrades in place (0..2 -> 1..3; Aristocrat houses are placed).
constexpr std::uint32_t kAiHouseUpgradeMaxTier = 3u;
/// Stage bit width in City::stage_mask and Player::flags (population.md §10).
constexpr std::uint32_t kAiStageBits = 32u;
/// House::residents_64 stores 1/64 resident units (population.md §11.2).
constexpr std::int32_t kAiHouseResidentsShift = 64;
/// Steady-state E per resident in the house tick (population.md §11.2: E = residents * 128).
constexpr std::uint32_t kAiHouseEPerResident = 128u;
/// House tick runs every 2500 ticks (5 s) = 12 times per game minute (population.md §9).
constexpr std::uint64_t kAiHouseDecayTicksPerMin = 12u;
/// House stock decays by stock / 128 per 5 s house tick (population.md §9).
constexpr std::uint64_t kAiHouseDecayDenom = 128u;
/// Horizon in game minutes over which planned builds and ready house upgrades are amortized into
/// construction-material demand (matches the 30-minute budget horizon so cities build 2-3
/// Foresters and 1 Smith instead of 6 Foresters and 2 Smiths).
constexpr std::uint64_t kAiBuildMaterialHorizonMin = 30u;
/// Share of current-tier houses counted toward upcoming upgrade materials before every need is
/// ready, expressed as a divisor (1/4 of houses, tuning).
constexpr std::uint32_t kAiWoodUpgradeLookaheadDiv = 4u;
/// Baseline wood demand in 8.8 t/min (1.5 t/min) for roads, crop fields, and expansion (tuning).
constexpr std::uint64_t kAiBaseWoodDemand88 = 384u;
/// When a capital with at least kAiStarterHousesBase houses is wood-starved below this stock (6t),
/// floor Wood demand at 2.5 t/min (640 > 1 Forester's 524 display_rate0) so a non-wood-first opening
/// adds a second Forester instead of stalling at 0..2t Wood on Tavern/Church/colony timber (tuning).
constexpr std::uint32_t kAiWoodLowStockTons = 6u;
constexpr std::uint64_t kAiCapitalWoodFloor88 = 640u;
/// Sailcloth demand (1.0 t/min = 256) added while a city with a Shipyard holds less Cloth than a
/// Small Trader needs, so shipbuilding does not stall at 0t Cloth under steady consumption (tuning).
constexpr std::uint64_t kAiShipyardClothDemand88 = 256u;
/// Baseline ropes and herbs demand in 8.8 t/min (0.5 t/min) once a shipyard or clinic is active
/// (tuning).
constexpr std::uint32_t kAiAuxMaterialDemand88 = 128u;
/// Starter houses covered by post-Kontor founding wood cargo (6 * 3t = 18t of 38t, tuning).
constexpr std::uint32_t kAiStarterHousesBase = 6u;
/// Extra houses above a stage threshold's floor count at Tier 0 (4 -> 20 starter houses) and
/// Tier 1+ (4 -> 28 settler / 48 citizen floor, growing further on carrying_ok without dumping 26
/// raw Pioneer huts at once).
constexpr std::uint32_t kAiHouseMilestoneExtra = 4u;
constexpr std::uint32_t kAiHouseTierPad = 4u;
/// Upper bound below the 65000 sentinel rows at the end of StageRecord (stage_table).
constexpr std::uint32_t kAiSentinelStagePop = 10000u;
/// Maximum carrying-capacity house target in a Tier-1 settler city (38, fits inside Plaza #1's
/// single market-stand ring without spawning a second market/stand set) and Tier-2+ city (72,
/// room for 46+ merchant houses), plus stock cushions and incremental batch size (+4 houses) when
/// growing past the stage floor on surplus food/cloth (tuning, Phase A.3).
constexpr std::uint32_t kAiSettlerMaxHouses = 38u;
constexpr std::uint32_t kAiMaxCityHouses = 72u;
constexpr std::uint32_t kAiHouseGrowthFoodTons = 8u;
constexpr std::uint32_t kAiHouseGrowthClothTons = 3u;
constexpr std::uint32_t kAiHouseGrowthStep = 4u;
/// Maximum market count up to which a city expands territory automatically in response to a
/// no_site build lock (tuning: covers Kontor + 3 expansion discs for meadows/mountains).
constexpr std::uint32_t kAiMarketExpandLockCap = 4u;

/// Phase B town plan constants: pure-function civic center, registry-sized plaza, double-row
/// 8x16 housing blocks, and farm disc exclusion.
/// Pavilion building type id in Anlagen.dat (3x3, output PARK) included in plaza footprint budget.
constexpr std::uint32_t kTypePavilion = 1386u;
/// Flat terrain vertex height floor (32 = land level, placement.cpp).
constexpr std::uint8_t kAiTerrainFlatMinHeight = 32u;
/// Local terrain prefix-sum half-window (30 tiles) and max distance from Kontor (16 tiles —
/// well inside the Kontor's 24-tile ownership radius so Market #2 and the full plaza fit inside
/// territory even on Medium islands while separating the residential plaza inland from the harbour).
constexpr std::int32_t kAiCivicWindowRadius = 30;
constexpr std::int32_t kAiCivicMaxDist = 16;
constexpr std::int32_t kAiCivicScanStride = 2;
/// Half-side (18 tiles) of the 36x36 town housing disc scored around civic center candidates.
constexpr std::int32_t kAiCivicTownHalf = 18;
/// Scoring weights for flat plaza density (2x), mild Kontor proximity penalty (2), and inland
/// harbour-separation bonus (+150 once >= 12 tiles from Kontor) so the residential city splits
/// cleanly inland from the coastal harbour/industrial district on Large and Huge islands.
constexpr std::int64_t kAiCivicPlazaWeight = 2;
constexpr std::int64_t kAiCivicDistPenalty = 2;
constexpr std::int64_t kAiCivicMinHarbourDist = 12;
constexpr std::int64_t kAiCivicHarbourSepBonus = 150;
/// Plaza packing margin (120% of summed civic building footprints) leaving room for internal
/// avenues and aisles, 7 market stand kinds (1310, 1313..1318), and 2 internal East-West avenues.
constexpr std::uint32_t kAiPlazaAreaMarginPercent = 120u;
constexpr std::uint32_t kAiPlazaStandCount = 7u;
constexpr std::uint32_t kAiPlazaAvenueCount = 2u;
/// Minimum Kontor-to-civic-center distance (8 tiles) to place the Plaza Market Hall at civic
/// center (closer Kontors expand via MarketExpand instead); built once 2 houses exist.
constexpr std::int32_t kAiPlazaMarketMinDist = 8;
constexpr std::uint32_t kAiPlazaFirstMarketMinHouses = 2u;
/// Chebyshev radius (22 tiles) within which public buildings and stands pull into the primary
/// plaza; uncovered clusters further out build in their own secondary housing disc.
constexpr std::int32_t kAiPlazaPullRadius = 22;
/// Minimum footprint side (5 tiles) distinguishing grand civic monuments (Church 6x7, University
/// 8x8, Theatre 7x6, Bathhouse 5x6, Library 5x6) from civic-core buildings (<=4 tiles).
constexpr std::uint32_t kAiPlazaMonumentMinSide = 5u;
/// Placement score weights for plaza strip affinity (+2500), flush avenue alignment (+300),
/// center-of-plaza pull (8) for civic-core buildings/stands so radius-20 services stay centered,
/// and keeping small buildings/stands out of the North monument strip (-4000) (tuning).
constexpr std::int64_t kAiPlazaBandBonus = 2500;
constexpr std::int64_t kAiPlazaAvenueTouchBonus = 300;
constexpr std::int64_t kAiPlazaNorthCornerBonus = 300;
constexpr std::int64_t kAiPlazaCoreCenterWeight = 8;
constexpr std::int64_t kAiPlazaIntrudePenalty = 4000;
/// Double-row 8x8 housing block geometry (2x2 back-to-back 4x4 houses with 1-tile perimeter
/// streets -> period 9x9, 20.25 tiles/house vs 25 today; every house sits on a 2-street corner so
/// 100% of all 36 Pioneer..Merchant upgrade variants, including 520 and 541, open directly onto a
/// street).
constexpr std::int32_t kAiHouseFootprint = 4;
constexpr std::int32_t kAiHouseHalfOffset = 2;
constexpr std::int32_t kAiBlockCols = 2;
constexpr std::int32_t kAiBlockRows = 2;
constexpr std::int32_t kAiBlockPeriodX = 9;
constexpr std::int32_t kAiBlockPeriodY = 9;
/// Block grid search bounds around civic center (±5 blocks X/Y = ±45 tiles) so late-game
/// Merchant housing stays on the 9x9 double-row street grid instead of spilling into unaligned
/// farm-belt fallback blobs.
constexpr std::int32_t kAiBlockSearchX = 5;
constexpr std::int32_t kAiBlockSearchY = 5;
/// Width and height in blocks of the finite housing search, including the central block.
constexpr std::int32_t kAiTownBlocksX = kAiBlockSearchX + kAiBlockSearchX + 1;
constexpr std::int32_t kAiTownBlocksY = kAiBlockSearchY + kAiBlockSearchY + 1;
/// Housing block placement weights: distance weight (4), road adjacency (+60, breaks near-ties
/// without pulling houses out along distant farm roads), flat street edge (+120), and primary
/// radius-19 disc bonus (+2000) strictly inside Chapel/Tavern action_radius 20 so the first 35-45
/// houses need only one Plaza #1 set of stands, Chapel, and Tavern.
constexpr std::int64_t kAiHouseDistWeight = 4;
constexpr std::int64_t kAiHouseBlockRoadBonus = 60;
constexpr std::int64_t kAiHouseFlatStreetBonus = 120;
constexpr std::int64_t kAiHouseInfillBonus = 480;
constexpr std::int32_t kAiHousePrimaryDiscRadius = 19;
constexpr std::int64_t kAiHousePrimaryDiscBonus = 2000;
/// District separation: farms/foresters stay outside the residential disc (18 tiles from civic
/// center, extra inner-ring penalty inside 13 tiles) and away from houses using calibrated soft
/// penalties that preserve meadow/soil quality and prevent stacking farms into cramped coastal
/// corners; workshops cluster toward the harbour/industrial side (+300). Two-way house-grid
/// penalties keep new houses clear of Foresters/Farms without scattering streets.
constexpr std::int32_t kAiFarmMinCivicDist = 18;
constexpr std::int32_t kAiFarmInnerCivicDist = 13;
constexpr std::int64_t kAiFarmInsideDiscPenalty = 1500;
constexpr std::int64_t kAiFarmInnerRingPenalty = 1500;
constexpr std::int64_t kAiProdSideBonus = 300;
constexpr std::int32_t kAiForesterHouseClearance = 8;
constexpr std::int32_t kAiFarmHouseClearance = 7;
constexpr std::int32_t kAiWorkshopHouseClearance = 5;
constexpr std::int64_t kAiForesterNearHousePenalty = 1800;
constexpr std::int64_t kAiFarmNearHousePenalty = 1200;
constexpr std::int64_t kAiWorkshopNearHousePenalty = 1000;
constexpr std::int32_t kAiHouseForesterClearance = 7;
constexpr std::int32_t kAiHouseFarmClearance = 6;
constexpr std::int64_t kAiHouseNearForesterPenalty = 2500;
constexpr std::int64_t kAiHouseNearFarmPenalty = 1500;
constexpr std::int32_t kAiForesterSaplingHouseClearance = 6;
constexpr std::int32_t kAiForesterSaplingGrazerClearance = 5;
constexpr std::int64_t kAiProdMarketAwayBonus = 200;
constexpr std::int32_t kAiWorkshopMinCivicDist = 12;
constexpr std::int64_t kAiWorkshopInsideDiscPenalty = 1600;
/// Minimum markets (3: Kontor + Plaza Market + outer farm market) before redirecting Farms from
/// cc.hub to the furthest outer market (avoids cramming early Sheep Farms onto the Kontor coast).
constexpr std::size_t kAiFarmOuterMarketMin = 3u;
/// Civic center town-plan scoring weights: plaza flat-tile weight (12), 100% flat North monument
/// strip bonus (+3000, guarantees 8x8 University + 6x7 Church fit on flat ground instead of a
/// mountainside), harbour separation bonus (+1800), and distance penalty (40).
constexpr std::int64_t kAiCivicFlatNorthBonus = 3000;
/// Bonus (+1200) for house grid cells covered by an existing Food stand (within kAiStandCoverRadius)
/// so outer blocks stay within shopping range instead of starving and rebuilding repeatedly.
constexpr std::int64_t kAiHouseStandCoveredBonus = 1200;
/// Relaxed house clearance (2 tiles) when placing a city's very first Forester (0 foresters) on a
/// cramped rocky starter coast so early Wood production never deadlocks.
constexpr std::int32_t kAiFirstForesterMinClearance = 2;
/// Minimum scan radius (27 tiles) for large public monuments (Church/University/Bathhouse/Theatre);
/// improved mode widens up to the building's own action_radius (e.g. 35 for University).
constexpr std::int32_t kAiLargePublicMinScanRadius = 27;
/// Minimum Wood stock (16t) below which an opening city with 0 Foresters builds its first Forester
/// before p3_first_market spends 10t Wood, preventing a 2t-Wood starter deadlock.
constexpr std::uint32_t kAiFirstForesterMinWoodTons = 16u;
/// Tile safety margin subtracted from a Workshop's action_radius when requiring a Market/Kontor
/// inside its carrier search area so workshops never sit outside input-fetching range.
constexpr std::uint32_t kAiWorkshopCarrierMargin = 1u;
/// Four orthogonal building rotations (0..3) in Anno 1503.
constexpr std::uint8_t kAiRotCount = 4u;
/// Minimum food stock in tons before expanding beyond the starter houses (tuning: ~3 min buffer).
constexpr std::uint32_t kAiHouseFoodCushionTons = 6u;
/// Minimum cloth stock in tons when expanding past early pioneer houses without a weaver (tuning).
constexpr std::uint32_t kAiHouseClothCushionTons = 2u;
/// House count at which cloth supply is checked before further residential growth (tuning: 10
/// houses = 80 pioneers, tavern threshold).
constexpr std::uint32_t kAiHouseClothCheckCount = 10u;
/// Chebyshev radius in tiles for market stand coverage in improved mode (23 tiles, matching a
/// house's 24-tile data search_area / 28-tile enhanced shopping radius, so compact plazas serve
/// all inner blocks with 1 stand per kind while outer 2nd districts beyond 23 tiles get a 2nd).
constexpr std::int32_t kAiStandCoverRadius = 23;
/// House scaling divisor for extra stands (18) plus uncovered-house trigger (6): compact 35-45
/// house plazas keep 1 stand per kind (0 uncovered), while split-island districts with >=6 houses
/// beyond radius 19 get a 2nd stand instead of collapsing into ruins.
constexpr std::uint32_t kAiHousesPerStandCap = 18u;
constexpr std::uint32_t kAiMinStandsCap = 1u;
constexpr std::uint32_t kAiMaxStandsPerKind = 4u;
constexpr std::uint32_t kAiStandMinUncovered = 6u;
/// Minimum uncovered houses required before building a second copy of a standard service (10)
/// or an expensive monument with cost_gold >= 1000 (16: Church/University/Bathhouse/Theatre),
/// preventing duplicate 50-150 g/min upkeep monuments for a handful of outer huts.
constexpr std::uint32_t kAiServiceSecondMinUncovered = 10u;
constexpr std::uint32_t kAiMonumentSecondMinUncovered = 16u;
constexpr std::uint32_t kAiMonumentGoldThreshold = 1000u;
/// Unique grand civic monuments (University, Bathhouse, Theater) stay capped at 1 per city below
/// this house count to prevent duplicate 8x8 monuments in late-game suburbs.
constexpr std::size_t kAiMonumentSingleMaxHouses = 80u;
/// Opening order variants chosen by det_mix(player, seed, profile): 0 wood-first, 1 food-first,
/// 2 houses-first.
constexpr std::uint64_t kAiOpenStyleCount = 3u;
/// Wood-first opening builds this many foresters before houses (tuning: matches 38t starting wood).
constexpr std::uint32_t kAiOpenWoodFirstForesters = 2u;
/// Minimum flat free tiles below which improved mode places an expansion market (tuning: same 180
/// tile floor as the original build order).
constexpr std::uint32_t kAiMarketExpandFreeFlat = 180u;
/// Improved mode: minimum wood and food stock (tons) below which surplus pausing leaves lines on
/// (tuning: keeps upgrade/church wood and settler/citizen food satisfaction full).
constexpr std::uint32_t kAiMinPauseWoodTons = 20u;
constexpr std::uint32_t kAiMinPauseFoodTons = 24u;
/// Improved mode: internal O-28 upgrade-rewrite building ids (apply.cpp) not offered directly in
/// the human construction menu (data/ui/construction.txt).
constexpr std::uint32_t kAiUpgradeRewriteChapelId = 1321u;
constexpr std::uint32_t kAiUpgradeRewriteSchoolId = 1347u;
/// Improved mode turn schedule: capital takes every other city turn (modulo 2) while colonies
/// rotate on the odd turns.
constexpr std::uint64_t kAiCityTurnCapitalMod = 2u;
/// Improved mode fair play: after exploring this long without seeing a temperate or prairie
/// island, settle the best seen island (tuning).
constexpr std::uint64_t kAiCapitalExploreFallbackTicks = 5u * kTicksPerMinute;
/// Temperate (Nord, 2) and Prairie (3) island climates preferred for capital founding in world data.
constexpr std::uint32_t kAiTemperateClimate = 2u;
constexpr std::uint32_t kAiPrairieClimate = 3u;
/// Squared tile distance from a city dock within which a ship disembarks or boards its scout
/// (7 tiles squared = 49, safely inside kDisembarkAutoRangeTiles = 14 and kBoardRangeTiles = 12).
constexpr std::int64_t kAiScoutDisembarkRangeSq = 49;
/// Settler tier index (1) and Citizen tier index (2) in BGruppen.dat.
constexpr std::uint32_t kAiSettlerTier = 1u;
constexpr std::uint32_t kAiCitizenTier = 2u;
/// Gold cushion kept above a research project's cost, matching the original research driver.
constexpr std::int64_t kAiResearchGoldCushion = 400;
/// Minimum treasury (4,000g) before improved-mode cities spend gold on optional fallback military
/// research (kResearchOrder), so Citizen capitals save 1,600-2,500g for Bathhouse/University first.
constexpr std::int64_t kAiResearchOptionalMinGold = 4000;
/// Seed mixer prime constant matching ai_engine.cpp's seed_mix formula.
constexpr std::uint32_t kAiSeedMixPrime = 2654435761u;
/// Divisor (2) for checking food supply half-coverage while growing early houses (tuning).
constexpr std::uint64_t kAiEarlyFoodSupplyFactor = 2u;

// --- Phase C + D.1: Ascent, Aristocrats, Resource Predicates & Multi-Good Freight Routes ---

/// Merchant tier index (3) and Aristocrat tier index (4) in BGruppen.dat.
constexpr std::uint32_t kAiMerchantTier = 3u;
constexpr std::uint32_t kAiAristocratTier = 4u;
/// Merchant population threshold (stage 21 unlocks Theatre/Pavilion, stage 19 unlocks Aristocrat
/// goods) at which a Merchant city begins staging Clothing, Jewellery, Wine, Theatre, and Pavilion
/// ahead of stage 22 (1,900 merchants).
constexpr std::uint32_t kAiAristocratPrepMerchants = 1200u;
/// Minimum stock (tons) of Clothing, Jewellery, and Wine required in the warehouse before placing
/// an Aristocrat house (580), preventing immediate collapse after placement (Phase C.1).
constexpr std::uint32_t kAiAristocratMinGoodTons = 4u;
/// Maximum Aristocrat houses placed per city in the initial aristocrat block before requiring
/// sustained supply expansion (tuning).
constexpr std::uint32_t kAiAristocratMaxHouses = 16u;
/// Maximum houses counted in the upgrade-material hold at once and maximum Wood tons held for
/// house upgrades (8t = 2 upgrading houses) so ongoing Pioneer->Settler upgrades never freeze all
/// new construction for 20 minutes; monument Wood hold engages once Wood >= 8t or no Tier-0
/// upgrades are draining every 4t immediately, and still reserves the monument's full Wood cost.
constexpr std::uint32_t kAiUpgradeHoldMaxHouses = 4u;
constexpr std::uint32_t kAiUpgradeHoldMaxWoodTons = 8u;
constexpr std::uint32_t kAiMonumentHoldMinWoodTons = 8u;
/// Extra brick cushion above the upgrade/monument hold before spending bricks on cobble roads
/// (Phase C.2).
constexpr std::uint32_t kAiCobbleExtraBricks = 16u;
/// FigureType::bewohntype value for mountain ore symbols (mine_source.cpp:44).
constexpr std::uint32_t kAiOreBewohnType = 145u;
/// Ore figure type IDs for Gold (1561) and Gems (1563) in FigurenHeader.dat (enhanced_gameplay.cpp).
constexpr std::uint32_t kAiOreTypeGold = 1561u;
constexpr std::uint32_t kAiOreTypeGems = 1563u;
/// Minimum terrain vertex elevation (64) required by placement.cpp:523 for mountain quarries/mines.
constexpr std::uint8_t kAiQuarryMountainHeight = 64u;
/// Maximum forward goods grouped per freight stop (original Anno 1503 UI allows 4 slots/stop).
constexpr std::uint32_t kAiMaxFreightActionsPerStop = 4u;
/// Maximum return backhaul goods (Wood/Tools/Bricks) packed on a colony-to-capital route.
constexpr std::uint32_t kAiMaxBackhaulGoods = 2u;
/// Minimum stock (tons) on a 0-house extraction colony before it exports a produced good (avoids
/// waiting for 3/4 warehouse capacity = 37.5t on a 50t colony Kontor).
constexpr std::uint32_t kAiColonyExportMinTons = 3u;
/// Give a recurring route one positioning lap plus this many missed calls before release.
constexpr std::uint64_t kAiMissedDeliveryLimit = 2u;
/// Stock threshold (tons) below which a secondary colony requests construction material backhaul
/// (Wood/Tools/Bricks) from the capital.
constexpr std::uint32_t kAiColonyBackhaulNeedTons = 12u;
/// Minimum stock (tons) the capital keeps before sending construction material backhaul to a colony
/// (lower thresholds for Tools and Bricks so young Spice/Tobacco/Salt colonies receive build mats
/// without waiting for 22t surplus at the capital).
constexpr std::uint32_t kAiCapitalBackhaulSurplusTons = 22u;
constexpr std::uint32_t kAiCapitalBackhaulToolsMinTons = 14u;
constexpr std::uint32_t kAiCapitalBackhaulBricksMinTons = 16u;
constexpr std::uint32_t kAiColonyHomeKeepBricks = 8u;
/// Strategic colony valuation (gold/min equivalent) for building materials (Bricks/Tools/Marble)
/// that residents do not buy directly via BGruppen prices but that gate monuments & upgrades.
constexpr std::uint32_t kAiStrategicMaterialPrice = 120u;
/// Minimum demand (8.8 tons/min) used when valuing a strategic material or split-chain raw colony
/// (1.5 t/min = 384).
constexpr std::uint32_t kAiStrategicColonyDemand88 = 384u;
/// Export colony wood buffer target (tons): keep 1 forester when local wood falls below this.
constexpr std::uint32_t kAiColonyWoodTargetTons = 20u;
/// Maximum markets a secondary extraction colony builds to reach inland ores/fields.
constexpr std::uint32_t kAiColonyMaxMarkets = 3u;
/// Expanded market cap for a secondary colony stepping inland toward a discovered ore deposit
/// (e.g. a Salt/Iron mountain 80-110 tiles from a coastal Kontor on a large/huge island).
constexpr std::uint32_t kAiColonyOreMaxMarkets = 6u;
/// Chebyshev radius within which a colony market covers a discovered ore deposit for mining.
constexpr std::int32_t kAiColonyOreCoverRadius = 20;
/// Smooth directional gradient bonus (base - slope * dist) guiding PlaceZone::MarketExpand
/// toward distant discovered unowned ore deposits beyond the immediate 24-tile claim bonus.
constexpr std::int64_t kAiMarketOreGradBase = 240;
constexpr std::int64_t kAiMarketOreGradSlope = 2;
/// Exact FigurenHeader.dat ship build requirements (gold, wood, cloth, ropes) matching
/// enhanced_gameplay.cpp ship_build_spec so AI ship orders never reject (0xf103).
constexpr std::int64_t kAiSmallTraderGold = 1500;
constexpr std::uint32_t kAiSmallTraderWood = 15u;
constexpr std::uint32_t kAiSmallTraderCloth = 8u;
constexpr std::uint32_t kAiSmallTraderRopes = 5u;
constexpr std::int64_t kAiMedTraderGold = 2500;
constexpr std::uint32_t kAiMedTraderWood = 25u;
constexpr std::uint32_t kAiMedTraderCloth = 10u;
constexpr std::uint32_t kAiMedTraderRopes = 7u;
constexpr std::int64_t kAiLargeTraderGold = 3500;
constexpr std::uint32_t kAiLargeTraderWood = 35u;
constexpr std::uint32_t kAiLargeTraderCloth = 15u;
constexpr std::uint32_t kAiLargeTraderRopes = 10u;
constexpr std::int64_t kAiSmallWarshipGold = 1500;
constexpr std::uint32_t kAiSmallWarshipWood = 15u;
constexpr std::uint32_t kAiSmallWarshipCloth = 8u;
constexpr std::uint32_t kAiSmallWarshipRopes = 5u;
constexpr std::int64_t kAiMedWarshipGold = 2500;
constexpr std::uint32_t kAiMedWarshipWood = 25u;
constexpr std::uint32_t kAiMedWarshipCloth = 10u;
constexpr std::uint32_t kAiMedWarshipRopes = 7u;
constexpr std::int64_t kAiLargeWarshipGold = 4000;
constexpr std::uint32_t kAiLargeWarshipWood = 40u;
constexpr std::uint32_t kAiLargeWarshipCloth = 15u;
constexpr std::uint32_t kAiLargeWarshipRopes = 10u;
/// Research IDs from Forschung.dat (enhanced_gameplay.cpp) used by goal-directed research & ships.
constexpr std::uint32_t kAiResearchMedTrader = 33u;
constexpr std::uint32_t kAiResearchMedWarship = 34u;
constexpr std::uint32_t kAiResearchLargeTrader = 35u;
constexpr std::uint32_t kAiResearchLargeWarship = 36u;
constexpr std::uint32_t kAiResearchShipCannons = 38u;
constexpr std::uint32_t kAiResearchWeavingMill = 50u;
constexpr std::uint32_t kAiResearchFireBrigade = 51u;
constexpr std::uint32_t kAiResearchClinic = 54u;
constexpr std::uint32_t kAiResearchLibrary = 55u;
constexpr std::uint32_t kAiResearchDeepMine = 57u;
/// Aristocrat house building type ID (580, stage 22, placed directly at 1,900 merchants).
constexpr std::uint32_t kTypeAristocratHouse = 580u;
/// Base number of markets a secondary colony expands to automatically (Kontor + 1 inland market)
/// before expanding further only on build locks.
constexpr std::uint32_t kAiColonyBaseMarkets = 2u;
/// Gold reserve held back before building a shipyard, matching legacy P7.
constexpr std::int64_t kAiShipyardGoldReserve = 500;
/// Maximum prerequisite chain depth walked by goal-directed research (Phase C.5).
constexpr std::uint32_t kAiResearchPrereqMaxDepth = 8u;

// --- Phase D.2: Foreign & Native Trade Trips ---

/// Stock threshold (tons) below which an idle trader runs a purchase trip to a native settlement
/// or trade-agreement partner's Kontor for a scarce tier-blocking good.
constexpr std::uint32_t kAiForeignBuyThresholdTons = 6u;
/// Target purchase lot (tons) per foreign trade trip (bounded by seller surplus and ship hold).
constexpr std::uint32_t kAiForeignBuyTargetTons = 15u;
/// Minimum treasury cushion kept after a foreign purchase so trade trips never cause debt.
constexpr std::int64_t kAiForeignBuyGoldCushion = 1200;
/// Player kind codes for Native settlements (14) and Venetian Free Trader (16) from player.hpp.
constexpr std::uint32_t kAiNativePlayerKind = 14u;
constexpr std::uint32_t kAiFreeTraderPlayerKind = 16u;
/// Squared tile distance (14^2 = 196) from a Kontor/Shipyard required by kWireRepairShip.
constexpr std::int64_t kAiRepairRangeSq = 196;
/// Tile clearance margins matching figure_veto.hpp (3-tile hull clearance for any live figure,
/// 16-tile hostility clearance for enemy ships/units) so FoundCmd never hits FigureInTheWay (34).
constexpr std::int32_t kAiFoundFigureClearTiles = 3;
constexpr std::int32_t kAiFoundHostileClearTiles = 16;
/// Lean buy-slot targets (tons) in improved mode so Venetian trade purchases do not drain cash
/// reserves while keeping enough Tools at Settler+ capitals for Church (9t) and colony
/// expeditions (8t ship + 4t home) and enough Bricks on mountainless capitals for Church (20b)
/// and University (32b).
constexpr std::uint32_t kAiBuyToolsMinTons = 6u;
constexpr std::uint32_t kAiBuyToolsTargetTons = 10u;
constexpr std::uint32_t kAiBuyToolsSettlerMinTons = 12u;
constexpr std::uint32_t kAiBuyToolsSettlerTargetTons = 16u;
/// Citizen+ Tools buy targets (28t/32t + lager*2 = 34-38t) covering University (25t), Bathhouse
/// (20t), and Theatre (35t) so capitals without local Toolmakers never deadlock at 22t Tools.
constexpr std::uint32_t kAiBuyToolsCitizenMinTons = 28u;
constexpr std::uint32_t kAiBuyToolsCitizenTargetTons = 32u;
constexpr std::uint32_t kAiBuyBricksMinTons = 22u;
constexpr std::uint32_t kAiBuyBricksCitizenMinTons = 34u;
constexpr std::uint32_t kAiBuyBricksTargetTons = 24u;
constexpr std::uint32_t kAiBuyBricksCitizenTargetTons = 36u;
/// Citizen/Merchant Marble buy targets covering Bathhouse (10m), Library (12m), Pavilion (3m),
/// and Theatre (20m) when the capital has no local Marble Stonemason.
constexpr std::uint32_t kAiBuyMarbleMinTons = 12u;
constexpr std::uint32_t kAiBuyMarbleTargetTons = 16u;
constexpr std::uint32_t kAiBuyMarbleMerchantMinTons = 22u;
constexpr std::uint32_t kAiBuyMarbleMerchantTargetTons = 26u;
/// Mandatory Citizen survival Salt buy floor: keep buying lean Salt down to 200g and never clear
/// the Salt buy slot while solvent (>= 0g), preventing Citizen->Settler collapse cascades.
constexpr std::uint32_t kAiSaltSurvivalTons = 4u;
constexpr std::int64_t kAiSaltBuyMinGold = 200;
/// Wood sell keep-floor at Citizen+ tier (34t > University's 30t Wood cost) so the Venetian
/// trader never sells a Citizen capital's University Wood down to 22-28t.
constexpr std::uint32_t kAiSellKeepWoodCitizenTons = 34u;
constexpr std::uint32_t kAiBuyNeedTargetTons = 6u;
constexpr std::uint32_t kAiBuyLagerStepTons = 2u;
/// Minimum combined capital+ship Wood (22t = 15t ship + 7t home) and Tools (12t = 8t ship + 4t
/// home) to load a colony expedition in improved mode (keeps 4t Tools at home instead of 8t so
/// Settler capitals buying Tools can launch their first resource colony).
constexpr std::uint32_t kAiColonyMinTotalWood = 22u;
constexpr std::uint32_t kAiColonyMinTotalTools = 12u;
constexpr std::uint32_t kAiColonyHomeKeepWood = 6u;
constexpr std::uint32_t kAiColonyHomeKeepTools = 4u;
/// Warehouse upgrade storage caps and costs in improved mode (100t at Settler, 150t at Citizen+)
/// so cities do not spend 2,700g + 54w + 30t upgrading to 240t while saving for a Church.
constexpr std::uint32_t kAiMaxStorageSettlerTons = 100u;
constexpr std::uint32_t kAiMaxStorageCitizenTons = 150u;
constexpr std::int64_t kAiWarehouseUpgradeGold = 900;
constexpr std::uint32_t kAiWarehouseUpgradeWood = 18u;
constexpr std::uint32_t kAiWarehouseUpgradeTools = 10u;
/// When a city's warehouse stock of a consumer good drops below kAiStockCrisisTons (2t), real
/// producer yield (e.g. Hunters yielding ~68% of display_rate0 or crops between harvests) is
/// lagging nominal display_rate0: scale target demand to kAiStockCrisisMarginPercent (125%) so
/// empty-stock cities add one producer without over-building 6 farms at once, and bypass
/// upgrade/monument wood/tools holds while stock is below kAiStarvationBypassTons (4t).
constexpr std::uint32_t kAiStockCrisisTons = 2u;
constexpr std::uint64_t kAiStockCrisisMarginPercent = 125u;
constexpr std::uint32_t kAiStarvationBypassTons = 4u;
/// Effective warehouse capacity ceiling (50t = one Kontor) used by surplus/debt line pausing so
/// multi-market capitals do not hoard 120+ tons of Tools/Wood while running negative cashflow.
constexpr std::uint32_t kAiPauseCapTons = 50u;
/// Even when a good is on the city's sell list, pause production once stock overflows past this
/// ceiling (55t) so unsold surplus (e.g. 105t Alcohol) does not drain upkeep indefinitely.
constexpr std::uint32_t kAiSellOverflowTons = 55u;
/// Proactive austerity ladder in improved mode (normal/hard; Easy tolerates waste until debt),
/// anchored ABOVE Anno 1503's authentic bankruptcy game-over threshold (-3,000g / 5-min grace) so
/// bleeding cities pause excess lines (< +6,000g), demolish paused redundant producers and idle
/// peacetime military (< +1,500g), and shed losing colonies (< -500g) well before bankruptcy.
constexpr std::int64_t kAiAusteritySwitchGold = 6000;
constexpr std::int64_t kAiAusterityWeighGold = 1500;
constexpr std::int64_t kAiAusterityDemolishGold = -500;
/// Minimum Foresters kept on a developed capital (>= kAiCapitalKeepWoodMinHouses houses) during
/// debt demolition so recovering cities never lose their Wood supply.
constexpr std::uint32_t kAiDebtMinCapitalForesters = 2u;
constexpr std::size_t kAiCapitalKeepWoodMinHouses = 12u;
/// Minimum treasury (12,000g) for extra expansion colonies beyond the core ascent cap, and the
/// lean solvency floor (3,500g, well above kAiAusterityWeighGold) + city cap (4 = capital + 3
/// specialized resource colonies: e.g. Salt, Spices, Tobacco/Silk/Wine) so Settler/Citizen
/// empires sitting on the 5k subsidy floor are never permanently frozen at 2 cities.
constexpr std::int64_t kAiFirstColonyMinGold = 12000;
constexpr std::int64_t kAiColonyExpeditionMinGold = 3500;
constexpr std::size_t kAiEssentialColonyCap = 4u;
/// Extended essential colony cap once a capital reaches Citizen tier (5 = capital + up to 4
/// specialized colonies for Salt, Spices, Tobacco, and Merchant luxuries like Silk/Lamp Oil/Wine).
constexpr std::size_t kAiCitizenEssentialColonyCap = 5u;
/// Maximum buildings per chain link on a secondary extraction colony so outposts stay lean
/// (1-2 Spice/Tobacco farms + 1 factory, ~50 g/min instead of 200 g/min).
constexpr std::uint32_t kAiColonyMaxPerLink = 2u;
/// Tuning: unlock longer chains and one more ship per established trading partner, only
/// after two successful visits on the same live route. Retain a finite search bound.
constexpr std::uint32_t kAiProvenColonyMaxPerLink = 12u;
constexpr std::uint32_t kAiEstablishedFleetMax = 12u;
/// Maximum future houses (8) amortized at once into Wood/Bricks material demand so jumping to
/// Citizen tier (target 72 houses) does not build 7 Foresters at once.
constexpr std::uint32_t kAiMaterialHouseLookahead = 8u;
/// Minimum Chebyshev tile spacing between grazing farms (Sheep/Cattle/SmallFarm: 7 tiles, and
/// also clear of Foresters so pine replanting never destroys pasture grass) and forest farms
/// (Forester/Hunter: 6 tiles), with strong penalties (-1600 / -600) so farms spread across meadows.
constexpr std::int32_t kAiGrazerMinSpacing = 7;
constexpr std::int64_t kAiGrazerOverlapPenalty = 1600;
constexpr std::int32_t kAiForestFarmMinSpacing = 6;
constexpr std::int64_t kAiForestFarmOverlapPenalty = 600;
/// Exact Anlagen.dat / symmetric rate: 4 trips/min * 38 = 152 (0.59 t/min).
constexpr std::uint32_t kAiHunterActualFoodRate88 = 152u;
/// Same symmetric delivery window for Hides (152 = 0.59375 t/min).
constexpr std::uint32_t kAiHunterActualHidesRate88 = 152u;
/// Authentic minimum 3x3 tree habitat cluster size (4 trees).
constexpr std::uint32_t kAiHunterMinTrees = 4u;
/// Actual sustained Wool output (8.8 tons/min) of a Sheep Farm (807) measured by
/// cloth_canary_test.cpp on original data (3,203 units over 10 min across 2 farms = 160 vs
/// display_rate0 = 281), so Cloth planning sizes enough Sheep Farms to keep Cloth in stock.
constexpr std::uint32_t kAiSheepActualWoolRate88 = 160u;
/// Luxury Venetian buy gates and buy-slot cleanup thresholds in improved mode: clear any buy slot
/// once the city produces that good locally (and is not starving), clear luxury buys below 2,500g
/// (open >= 4,500g / 5,500g, compatible with both 5k-subsidy and unsubsidized play), and clear
/// non-emergency Tools/Bricks buys below 1,500g. Buy offer minimum 106% (Venetian accepts >= 105%).
constexpr std::int64_t kAiBuySettlerLuxuryMinGold = 4500;
constexpr std::int64_t kAiBuyCitizenLuxuryMinGold = 4800;
constexpr std::int64_t kAiClearLuxuryBuyGold = 2500;
constexpr std::int64_t kAiClearAllBuyGold = 1500;
constexpr std::uint32_t kAiBuyCitizenLuxuryMinHouses = 6u;
constexpr std::uint32_t kAiBuyOfferMinPercent = 106u;
/// Minimum gold/ton offer (11g) matching enhanced_gameplay.cpp Free Trader floor so cheap goods
/// like Wood (base 8g -> 9g at 106%) are never silently rejected during emergency recovery.
constexpr std::uint32_t kAiBuyOfferMinGold = 11u;
constexpr std::uint32_t kAiBuyPricePercentDiv = 4u;
constexpr std::uint32_t kAiSellKeepBaseTons = 22u;
constexpr std::uint32_t kAiSellTriggerExtraTons = 6u;
/// Production chain builds bypass the 30-min runway check for vital staples (Food/Cloth/Wood/
/// Wool/Grain/Flour/Hides/Leather) above kAiChainFreeSpendGold (1,000g) when stock is below
/// kAiChainStapleFreeStockTons (8t) or solvent, and for luxury/industrial chains above
/// kAiChainLuxuryFreeGold (15,000g), curbing runaway 700+ g/min mid-game upkeep bloat.
constexpr std::int64_t kAiChainFreeSpendGold = 1000;
constexpr std::int64_t kAiChainLuxuryFreeGold = 15000;
constexpr std::uint32_t kAiChainStapleFreeStockTons = 8u;
constexpr std::size_t kAiStarterProdCount = 6u;
/// In debt (money < kAiDebtStep1), pause surplus lines once stock reaches 2/4 (25t) of the base
/// warehouse cap, and trim excess-capacity producers (active supply > steady demand + this
/// building's rate) with clean hysteresis: wake at <4t/3t, pause at >=8t/5t (or blocked output).
constexpr std::uint32_t kAiDebtPauseQuarters = 2u;
constexpr std::uint32_t kAiDebtExcessStapleMinTons = 8u;
constexpr std::uint32_t kAiDebtExcessOtherMinTons = 5u;
constexpr std::uint32_t kAiDebtKeepWoodTons = 12u;
constexpr std::uint32_t kAiDebtRestartStapleTons = 4u;
constexpr std::uint32_t kAiDebtRestartOtherTons = 3u;
/// Defer building the expensive Iron Mine + Charcoal + Ore Smelter + Toolmaker chain (~105 g/min)
/// until Citizen tier AND solvent (money >= kAiToolsChainMinGold or net_per_minute >= 0) unless in
/// a low-gold Tools emergency; cap Tools material demand at kAiMaxToolsDemand88 (480 < 512, 1 Smith).
constexpr std::int64_t kAiToolsLocalLowGold = 1500;
constexpr std::int64_t kAiToolsChainMinGold = 12000;
constexpr std::uint32_t kAiToolsEmergencyTons = 4u;
constexpr std::uint64_t kAiMaxToolsDemand88 = 480u;
/// Pause laying down more Pioneer houses once a Settler+ city already has this many un-upgraded
/// Pioneer houses waiting to ascend (prevents 26-Pioneer-hut bursts without capping city growth).
constexpr std::uint32_t kAiMaxUnupgradedPioneers = 14u;
/// Minimum houses (24) in a Citizen+ city before placing a Courthouse (1339, +8% sales integrity
/// bonus in enhanced_gameplay.cpp:687, self-funding at Citizen tax scale).
constexpr std::size_t kAiCourthouseMinHouses = 24u;

/// Emergency capital buy thresholds for Wood (0t -> 8t, or <6t when 0 Foresters so a city stuck
/// at 2t Wood can afford its 4t Forester) and Food (<2t -> 10t), cleared at 6t.
constexpr std::uint32_t kAiEmergencyWoodBuyMinTons = 1u;
constexpr std::uint32_t kAiEmergencyWoodNoForesterMinTons = 6u;
constexpr std::uint32_t kAiEmergencyWoodBuyTargetTons = 8u;
constexpr std::uint32_t kAiEmergencyFoodBuyMinTons = 2u;
constexpr std::uint32_t kAiEmergencyFoodBuyTargetTons = 10u;
constexpr std::uint32_t kAiEmergencyBuyClearTons = 6u;

/// Phase E.1 — Profile weight derivation constants for all 12 COMPPROFIL2 personalities.
/// `transport` (0..3, undecoded in original CompLogic): documented here as inter-island logistics
/// reserve (high >= 3 keeps 2 spare traders and runs foreign-trade trips eagerly; <= 1 keeps 1).
/// `prozente` (5..30, undecoded in original CompLogic): documented here as fiscal caution & trade
/// margin scaling (20 = neutral; each point shifts the budget cushion by 5% within 70%..140%).
constexpr std::uint32_t kAiProfileTypMax = 7u;
constexpr std::int64_t kAiProzenteNeutral = 20;
constexpr std::int64_t kAiProzenteCushionStepPct = 5;
constexpr std::int64_t kAiProzenteCushionMinPct = 70;
constexpr std::int64_t kAiProzenteCushionMaxPct = 140;
constexpr std::int64_t kAiProfileColonyGoldBase = 15000;
constexpr std::int64_t kAiProfileColonyGoldTypStep = 900;
constexpr std::uint32_t kAiProfileHouseBonusStep = 2u;
constexpr std::uint32_t kAiProfileTraderTypMax = 2u;
constexpr std::uint32_t kAiProfileWarlordTypMin = 6u;
constexpr std::uint32_t kAiProfileTransportHigh = 3u;
constexpr std::uint32_t kAiProfileSpareTradersLow = 1u;
constexpr std::uint32_t kAiProfileSpareTradersHigh = 2u;
constexpr std::uint32_t kAiProfileKampfWarshipMed = 4u;
constexpr std::uint32_t kAiProfileKampfWarshipHigh = 9u;
constexpr std::uint32_t kAiProfileKampfCannonTowerMin = 5u;
constexpr std::uint32_t kAiProfileKampfCannonTowerTwo = 11u;
constexpr std::uint32_t kAiProfileWarshipsLow = 1u;
constexpr std::uint32_t kAiProfileWarshipsMed = 2u;
constexpr std::uint32_t kAiProfileWarshipsHigh = 3u;
constexpr std::uint32_t kAiProfileLossTolLow = 1u;
constexpr std::uint32_t kAiProfileLossTolMed = 2u;
constexpr std::uint32_t kAiProfileLossTolHigh = 3u;
constexpr std::uint64_t kAiProfileGrudgeBaseMin = 15u;
constexpr std::uint64_t kAiProfileGrudgeTypStepMin = 4u;
constexpr std::uint64_t kAiProfileTradeEarliestBaseMin = 4u;
constexpr std::uint64_t kAiProfileTradeEarliestTypStepMin = 3u;
constexpr std::uint32_t kAiProfileWarMinShipsDefault = 2u;

/// Phase E.2 & E.3 — Interactive diplomacy, saved trust/grudge memory, and fair ship sight range.
/// Fixed-point shift (8 fractional bits = 256 sub-tile units per world tile, FixedPos).
constexpr unsigned kAiFixedPosTileShift = 8u;
/// 40 tiles matches a ship/city fog-of-war observation disc so diplomacy never counts unseen ships.
constexpr std::int32_t kAiShipSightRangeTiles = 40;
constexpr std::int32_t kAiRelTrustMin = -100;
constexpr std::int32_t kAiRelTrustMax = 100;
constexpr std::int32_t kAiRelAttitudeNeutral = 50;
constexpr std::int32_t kAiBetrayalTrustPenalty = 35;
constexpr std::int32_t kAiWarTrustPenalty = 15;
constexpr std::int32_t kAiCancelTrustPenalty = 15;
constexpr std::int32_t kAiTradeTrustGainPerTurn = 2;
constexpr std::int32_t kAiTradeTrustCap = 40;
constexpr std::int64_t kAiWarSolventGold = 2500;
constexpr std::int64_t kAiWarTreasuryOverrideGold = 50000;
constexpr std::int64_t kAiPeaceLowGold = 1200;
constexpr std::uint32_t kAiPeaceTributeGold = 500u;
constexpr std::int32_t kAiPeaceAcceptWarlordTrust = 35;
constexpr std::int32_t kAiPeaceAcceptTraderTrust = -25;
constexpr std::int32_t kAiTradeAcceptBaseTrust = -15;
constexpr std::int32_t kAiTradeAcceptTypStep = 5;
constexpr std::int32_t kAiAllianceAcceptBaseTrust = 25;
constexpr std::int32_t kAiAllianceAcceptTypStep = 4;
constexpr std::int32_t kAiTradeProposeBaseTrust = -16;
constexpr std::int32_t kAiTradeProposeTypStep = 4;
constexpr std::int32_t kAiAllianceProposeTrust = 35;
/// Cooldown after proposing trade or alliance to a rival so declined offers are not spammed every
/// 2-minute diplomacy turn (tuning).
constexpr std::uint64_t kAiDiplomacyOfferCooldownTicks = 20u * kTicksPerMinute;
constexpr std::int32_t kAiWarMaxTrust = 20;
constexpr std::uint8_t kAiRelFlagWar = 0x01u;
constexpr std::uint8_t kAiRelFlagTrade = 0x02u;
constexpr std::uint8_t kAiRelFlagMilit = 0x04u;
constexpr unsigned kAiRelShipsShift = 3u;
constexpr std::uint8_t kAiRelShipsMask = 0x1Fu;

/// Phase E.4 — Naval war, harbour blockade, escort, and AttackMove open-water validation.
/// Matches enhanced_gameplay.cpp kWireAttackMove water search (2..7 tiles) and cannon range (8).
constexpr std::uint32_t kAiBlockadeMinFleet = 2u;
constexpr std::int32_t kAiAttackMoveWaterSearchMin = 2;
constexpr std::int32_t kAiAttackMoveWaterSearchMax = 7;
constexpr std::int32_t kAiNavalCannonRangeTiles = 8;
constexpr std::int32_t kAiEscortMaxDistTiles = 10;

/// Naval approach tuning. Try the five-tile ring first, then nearby rings in this
/// fixed order. Keep destinations two tiles from the edge and hull centres three apart.
constexpr std::array kAiStandoffRadii{5, 4, 6, 7, 3, 2};
constexpr std::int32_t kAiStandoffEdgeTiles = 2;
/// Squared fixed-position distances. Stop within six tiles and resume the approach
/// beyond seven, so ships near the boundary do not alternate move and stop orders.
constexpr std::int64_t kAiTileUnits = 1LL << kAiFixedPosTileShift;
constexpr std::int64_t kAiHullClearSq = (3 * kAiTileUnits) * (3 * kAiTileUnits);
constexpr std::int64_t kAiStandoffStopSq = (6 * kAiTileUnits) * (6 * kAiTileUnits);
constexpr std::int64_t kAiStandoffCloseInSq = (7 * kAiTileUnits) * (7 * kAiTileUnits);

/// Phase E.5 & E.6 — Deterministic human burst/pause city cadence (4 brisk builds at 2200 ticks
/// followed by an 8000-tick pause -> 3360 avg, preserving early gold/tools runway)
/// and non-cheating Easy difficulty delays & shorter budget forecast horizon (15 min vs 30 min).
constexpr std::uint64_t kAiCityBurstCycleLen = 5u;
constexpr std::uint64_t kAiCityBurstPeriodTicks = 2200u;
constexpr std::uint64_t kAiCityPausePeriodTicks = 8000u;
constexpr std::uint32_t kAiEasyBudgetHorizonMin = 15u;
constexpr std::uint64_t kAiEasyTradePeriodTicks = 15000u;
constexpr std::uint64_t kAiEasyDiplomacyPeriodTicks = 90000u;

/// Review A1-A4 fixes: expanded road-reach BFS cap for multi-market islands, minimum 90s dwell
/// between production-line toggles (eliminating 20s fishery thrashing), monument upkeep/brick
/// gating, passive Alcohol buy thresholds, and peacetime solvency gates.
constexpr std::size_t kAiRoadReachMaxTiles = 4096u;
/// Producer placement tuning. A lost living crop costs four extra approach tiles.
/// The placement score penalises each approach tile by twelve points.
constexpr std::int32_t kFieldDetour = 4;
constexpr std::int64_t kSpurPenalty = 12;
/// The low nibble represents soil quality (site::crop_dry).
constexpr std::uint8_t kSoilMask = 0x0Fu;
/// Odd rotations swap width and height, even rotations preserve them.
constexpr std::uint8_t kFootprintVariants = 2u;
/// Tuning. Retain the existing per-command cap for field planting.
constexpr std::uint32_t kPlantBatch = 6u;
constexpr std::uint64_t kAiDebtLineDwellTicks = 45000u;
constexpr std::int64_t kAiMonumentHighUpkeep = 30;
constexpr std::size_t kAiBuyAlcoholMinHouses = 6u;
constexpr std::uint32_t kAiBuyAlcoholMinTons = 4u;
constexpr std::uint32_t kAiBuyAlcoholEmergencyMinTons = 2u;
constexpr std::uint32_t kAiBuyAlcoholEmergencyTargetTons = 6u;
constexpr std::int64_t kAiSoldierRecruitGold = 500;
constexpr std::int64_t kAiSoldierUpkeepPerMin = 10;
constexpr std::uint64_t kAiMonumentBrickHalfDiv = 2u;

/// Review A5-A7 fixes: decline-memory trust delta and exponential backoff cap, fog-blind ocean
/// sector scouting geometry, foreign empty-port cooldown, war cap, and profile-mix parameters.
constexpr std::int32_t kAiDeclineReopenTrustDelta = 10;
constexpr std::uint32_t kAiDeclineBackoffMaxShift = 3u;
constexpr std::uint8_t kAiDeclineMaxCount = 8u;
constexpr std::uint64_t kAiForeignEmptyCooldownTicks = 6u * kTicksPerMinute;
constexpr std::int32_t kAiExploreSectorTiles = 128;
constexpr std::int32_t kAiExploreSeenRadiusTiles = 48;
constexpr std::uint64_t kAiExploreCursorTicks = 120u * kTicksPerMinute;
constexpr std::uint64_t kAiExploreResweepTicks = 30u * kTicksPerMinute;
constexpr std::uint32_t kAiExploreWaterProbeStep = 4u;
constexpr std::uint32_t kAiExploreWaterProbeMax = 24u;
constexpr std::uint32_t kAiMaxConcurrentWars = 2u;
constexpr unsigned kAiProfileMixShift = 16u;
constexpr std::uint32_t kAiProfileSampleIslands = 4u;

/// B14: ship docking berth spread around Kontor piers (penalize tiles within this Chebyshev
/// distance of another ship's position or target so AI/trader ships fan out along the dock arc).
constexpr std::int32_t kAiDockShipClearTiles = 3;
constexpr std::int64_t kAiDockOccupiedPenalty = 1200;

/// Pirate AI target acquisition, white-flag plunder radius, and pursuit-timer bit packing
/// Pirate controller timing and state thresholds.
constexpr std::int32_t kPirateScanRadius = 41;
constexpr std::int32_t kPiratePlunderRadius = 11;
constexpr std::uint32_t kPursuitActiveBit = 0x100000u;
constexpr std::uint32_t kPursuitSecMask = 0x0FFFFFu;

} // namespace anno::sim::ai_detail
