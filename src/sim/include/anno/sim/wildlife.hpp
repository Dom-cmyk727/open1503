// Authentic Anno 1503 History Edition sim wildlife, predator-prey ecology,
// and real bow-hunting Hunter (805) & Fur Trapper (824) runtime state.
// Integer-only deterministic arithmetic (lint_sim clean); sparse Islands tag 6
// (0 bytes in vanilla saves, preserving all vanilla/oracle hashes).
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <anno/sim/figure.hpp>
#include <anno/sim/ids.hpp>

namespace anno::sim {

struct Building;
struct BuildingType;
struct City;
struct Effects;
struct Island;
class SerialWorld;
struct SimConfig;
struct TickContext;
class TypeRegistry;
class WildlifeIndex;

inline constexpr GoodsId kGoodsFleischtier = 137u;
inline constexpr GoodsId kGoodsPelztier = 138u;
inline constexpr std::uint32_t kHunterFigureKindId = 108u;
inline constexpr std::uint32_t kJobHunterBow = 0x0Du;

// Wildlife timing & combat constants (verified against live HE binaries, tuned for lively
// hunting across all island sizes):
// - Wildlife spawn-slot repopulation cooldown after death: 48 s = 24,000 ticks (was 120 s).
// - Killed animal corpse linger before vanishing: 15 s = 7,500 ticks (property 0x23).
// - Hunter 108 bow reach: 32 / 8 = 4.0 tiles (1024 Q24.8), bow damage: 50 (FigurenHeader 108).
// - Predator sight: 56 / 8 = 7.0 tiles, attack damage: 170 (FigurenHeader 116..530).
inline constexpr std::uint64_t kWildlifeRespawnTicks = 24000u;
inline constexpr std::uint64_t kWildlifeCorpseTicks = 7500u;
inline constexpr std::int32_t kWildlifeHomeRadius = 7;
inline constexpr std::int32_t kHunterBowRangeQ8 = 4 * 256;
inline constexpr std::uint32_t kHunterBowDamage = 50u;
inline constexpr std::int32_t kPredatorSightTiles = 7;
inline constexpr std::uint32_t kPredatorDamage = 170u;
inline constexpr std::uint64_t kPredatorSatietyTicks = 90000u; // 180 s between predator kills
inline constexpr std::uint32_t kWildlifeDeadStateBit = 0x02u;
inline constexpr std::uint64_t kWildlifeSliceTicks = 10u; // 20 ms game time per wildlife slice
inline constexpr std::uint64_t kWildlifeSlices = 10u;     // 200 ms full cycle (5 Hz)

// 4-stage wildlife population multiplier (Header tag 7; default 1 = Faithful emits 0 bytes):
// 0 = Less (~0.5x), 1 = Faithful (1.0x authentic HE density), 2 = More (~1.5x), 3 = Very High (~2.0x).
enum WildlifeDensityLevel : std::uint8_t {
    kWildlifeDensityLess = 0u,
    kWildlifeDensityFaithful = 1u,
    kWildlifeDensityMore = 2u,
    kWildlifeDensityLush = 3u,
    kWildlifeDensityMax = 3u,
};

struct WildlifeSpeciesInfo {
    std::uint32_t kind = 0;
    bool is_predator = false;
    bool extended_prey = false; // 116, 126, 131, 201, 529 (not 503, 530)
    GoodsId ware = 0;           // 137 FLEISCHTIER, 138 PELZTIER, or 0 harmless/decorative
    std::uint16_t raw_88 = 0;   // LOGIC[0x11] << 8 (512, 768, or 1024)
    std::uint16_t max_hp = 40;
    std::uint16_t damage = 0;
};

[[nodiscard]] const WildlifeSpeciesInfo* wildlife_species_info(std::uint32_t kind) noexcept;
[[nodiscard]] std::uint32_t wildlife_climate_species(std::uint32_t climate,
                                                     std::uint32_t slot_0_to_31) noexcept;
[[nodiscard]] bool predator_hunts_prey(std::uint32_t predator_kind,
                                       std::uint32_t prey_kind) noexcept;

/// One 8x8-chunk forest spawn slot (authentic tHirschObject).
/// Sorted by (island, y, x).
struct WildlifeSpawn {
    IslandId island;
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::uint64_t ready_tick = 0;
    FigureId figure; // currently alive animal bound to this slot, or invalid when vacant
    friend bool operator==(const WildlifeSpawn&, const WildlifeSpawn&) = default;
};

/// Persistent runtime state for one live sim wildlife figure (sorted by figure).
struct WildlifeAgent {
    FigureId figure;
    IslandId island;
    std::int32_t home_x = 0;
    std::int32_t home_y = 0;
    FigureId prey; // predator's current chase target, or invalid
    std::uint64_t corpse_until = 0;
    std::uint64_t next_hunt_tick = 0;
    std::uint32_t attack_timer = 0;
    friend bool operator==(const WildlifeAgent&, const WildlifeAgent&) = default;
};

/// Authentic tProdJagdhaus (805) local state stored sparsely for enhanced Hunter lodges
/// (keeps base Building::payload = Inert untouched for vanilla/oracle save parity).
/// Sorted by lodge.
struct HunterLodgeState {
    BuildingId lodge;
    std::uint32_t raw = 0;                      // 8.8 raw game brought back (1 deer = 768)
    std::array<std::uint32_t, 2> out{0u, 0u};   // [0] Food (26), [1] Hides (18), cap 1024 each
    std::array<std::uint32_t, 2> reserved{0u, 0u}; // reserved by Market Carts / Tannery Carriers
    std::array<std::uint32_t, 2> activity{0u, 0u}; // 127/128 EMA per line (shift 11)
    std::uint32_t workers_out = 0;              // active JAEGER (108) figures out hunting (0 or 1)
    friend bool operator==(const HunterLodgeState&, const HunterLodgeState&) = default;
};

enum class HuntPhase : std::uint8_t {
    Approach = 0,
    Shoot = 1,
    ToCorpse = 2,
    Loot = 3,
    ReturnHome = 4
};

/// Active bow-hunting mission for a job 0x0d worker (shared by Hunter 805 & Fur Trapper 824).
/// Sorted by figure.
struct HunterMission {
    FigureId figure;
    FigureId prey;
    HuntPhase phase = HuntPhase::Approach;
    std::uint8_t repaths = 0;
    std::uint16_t timer = 0;
    friend bool operator==(const HunterMission&, const HunterMission&) = default;
};

/// Sparse Islands tag 6 extension ("wildlife"). Empty by default -> 0 bytes in vanilla saves.
struct WildlifeState {
    std::vector<IslandId> seeded_islands; // sorted unique
    std::vector<WildlifeSpawn> spawns;    // sorted by (island, y, x)
    std::vector<WildlifeAgent> agents;    // sorted by figure
    std::vector<HunterLodgeState> lodges; // sorted by lodge
    std::vector<HunterMission> missions;  // sorted by figure

    [[nodiscard]] bool is_seeded(IslandId island) const;
    [[nodiscard]] const WildlifeAgent* find_agent(FigureId fig) const;
    [[nodiscard]] WildlifeAgent* find_agent_mut(FigureId fig);
    [[nodiscard]] const HunterLodgeState* find_lodge(BuildingId lodge) const;
    [[nodiscard]] HunterLodgeState* find_lodge_mut(BuildingId lodge);
    [[nodiscard]] HunterLodgeState& ensure_lodge(BuildingId lodge);
    [[nodiscard]] const HunterMission* find_mission(FigureId fig) const;
    [[nodiscard]] HunterMission* find_mission_mut(FigureId fig);

    void mark_seeded(IslandId island);
    void upsert_agent(const WildlifeAgent& agent);
    void erase_agent(FigureId fig);
    void upsert_mission(const HunterMission& mission);
    void erase_mission(FigureId fig);
    void release_spawn_for_figure(FigureId fig, std::uint64_t ready_tick);
    /// O(log N) release when the bound spawn's home coordinates are known (falls back to scan).
    void release_spawn_at(IslandId island, std::int32_t x, std::int32_t y, FigureId fig,
                          std::uint64_t ready_tick);

    [[nodiscard]] std::string validate() const;
    friend bool operator==(const WildlifeState&, const WildlifeState&) = default;
};

/// Authentic AnnoWelt.dll tProdJagdhaus efficiency helpers (127/128 EMA, >> 11, nominal 152).
[[nodiscard]] std::uint32_t hunter_lodge_measured_rate_88(const HunterLodgeState& lodge,
                                                          std::size_t line) noexcept;
[[nodiscard]] int hunter_lodge_efficiency_pct(const HunterLodgeState& lodge,
                                              const BuildingType* bt, std::size_t line,
                                              bool line_on) noexcept;

/// Deferred mutations to World::extensions_.wildlife merged in Scheduler::merge().
struct WildlifeOp {
    enum class Kind : std::uint8_t {
        MarkSeeded,
        SeedIsland,
        SyncChunk,
        UpsertAgent,
        DamageWildlife,
        ConsumeCorpse,
        UpsertMission,
        EraseMission,
        HunterStep,
        HunterFinish
    };
    Kind kind = Kind::MarkSeeded;
    IslandId island;
    std::int32_t cx = 0;
    std::int32_t cy = 0;
    std::vector<TileXY> chunk_slots;
    WildlifeAgent agent;
    HunterMission mission;
    FigureId figure;
    FigureId target;
    std::uint32_t amount = 0;
    bool flag = false; // DamageWildlife: is_predator_kill; HunterStep: want_dispatch
    BuildingId lodge;
    CityRef city;
    PlayerId owner;
    FixedPos pos;
    std::uint32_t raw = 0;
    std::array<std::uint32_t, 2> out{0u, 0u};
    std::array<std::uint32_t, 2> activity{0u, 0u};
    std::uint32_t figure_kind = kHunterFigureKindId;
    std::int32_t radius = 8;
};

/// Walkability predicate for sim wildlife (avoid_roads=true) and bow hunters (avoid_roads=false).
/// Mature forest trees (BAUM) remain walkable so animals & hunters weave naturally through woods.
[[nodiscard]] bool wildlife_tile_walkable(const Island& isl, const TypeRegistry& types,
                                          const SimConfig& cfg, std::int32_t wx, std::int32_t wy,
                                          bool avoid_roads);

/// Finds nearest live, reachable, unclaimed wildlife figure on `isl` matching `want_ware`
/// (137 FLEISCHTIER or 138 PELZTIER) within `radius_tiles` of `origin`.
[[nodiscard]] std::optional<FigureId> find_nearest_huntable_prey(
    const Island& isl, const TypeRegistry& types, const SimConfig& cfg,
    const FigureRegistry& figs, const WildlifeState& ws, FixedPos origin, TileXY start_tile,
    std::int32_t radius_tiles, GoodsId want_ware, WildlifeIndex* idx = nullptr);

/// Where a hunter can step out of the building on tiles (x0, y0)..(x1, y1), inclusive: one walkable
/// tile for every stretch of its surroundings that hangs together, row by row. The first alone may
/// be a dead end between other buildings while the woods lie on the other side.
[[nodiscard]] std::vector<TileXY> lodge_doorsteps(const Island& isl, const TypeRegistry& types,
                                                  const SimConfig& cfg, std::int32_t x0,
                                                  std::int32_t y0, std::int32_t x1,
                                                  std::int32_t y1);

/// Seam callback wired into Seams::wildlife_sweep in enhanced_seams().
void enhanced_wildlife_sweep(void* ctx, const TickContext& tc, Island& island, std::uint32_t cx,
                             std::uint32_t cy, Effects& fx);

/// Live wildlife & predator tick (called for fig.job == kJobWildlife).
void tick_wildlife_agent(const TickContext& tc, SerialWorld& sw, Figure& fig);

/// The tick of an animal that only goes on resting: true when nothing else was to do. It has no
/// effects, so most of a large world's animals cost next to nothing (satiated predators also rest).
[[nodiscard]] bool rest_wildlife(std::uint64_t tick, std::uint32_t t, Figure& fig,
                                 const WildlifeState* ws = nullptr,
                                 WildlifeIndex* idx = nullptr);

/// Authentic tProdJagdhaus (805) 500-tick building step (called from driver.cpp in enhanced mode).
void tick_hunter_lodge(const TickContext& tc, Island& island, City& city, Building& b,
                       const BuildingType& type, Effects& fx);

/// Shared authentic 5-step bow-hunting worker AI (job 0x0d) for Hunter (805) & Fur Trapper (824).
void tick_hunter_worker(const TickContext& tc, SerialWorld& sw, Figure& fig);

} // namespace anno::sim
