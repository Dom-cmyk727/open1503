// Deterministic integer-only Endless World Generator for 1..12 players.
// Produces an IslandLinkSpec list + player ship start positions; original resolve_scenario_links
// and place_island_links then populate every island from real .scp templates.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <anno/formats/result.hpp>
#include <anno/sim/gameplay_rules.hpp>
#include <anno/sim/config.hpp>
#include <anno/sim/extension_context.hpp>
#include <anno/sim/island_links.hpp>
#include <anno/sim/scenario_formats.hpp>

namespace anno::sim {

enum EndlessSlotBounds : std::uint32_t {
    kMaxEndlessPlayers = 12u,
    kLegacyNpcBaseSlot = 9u,
    kExtendedNpcBaseSlot = 17u,
};

/// Base player slot for Free Trader (+0), Pirates (+1), and up to 4 Native Tribes (+2..+5).
/// Keeps 1..8 player worlds bit-exact with legacy saves while giving 9..12 player worlds
/// collision-free slots well below `SimConfig::neutral_player` (31).
[[nodiscard]] constexpr std::uint32_t endless_npc_base_slot(std::uint32_t player_count) {
    return player_count > 8u ? kExtendedNpcBaseSlot : kLegacyNpcBaseSlot;
}

enum class GenMapSize : std::uint8_t { Small = 0, Medium = 1, Large = 2, Huge = 3 };
enum class GenIslandSize : std::uint8_t { Small = 0, Medium = 1, Large = 2, Huge = 3 };
enum class GenIslandDensity : std::uint8_t { Few = 0, Normal = 1, Many = 2 };
enum class GenResources : std::uint8_t { Scarce = 0, Regular = 1, Plenty = 2 };
enum class GenStartMode : std::uint8_t { Spread = 0, Together = 1 };
enum class GenPirates : std::uint8_t { None = 0, Mild = 1, Aggressive = 2 };

struct EndlessGenParams {
    std::uint32_t seed = 1503;
    /// Measurement phases: shifts the world's random draws (the scenario seed) without
    /// changing the map. 0 (the default) leaves the world exactly as before.
    std::uint32_t rng_offset = 0;
    std::uint32_t player_count = 4; // 1..12 competing parties (human + AI)
    std::uint32_t human_count = 1;
    std::vector<std::uint8_t> seat_is_ai; // size == player_count (0=human, 1=AI)
    std::vector<std::uint8_t> seat_colours;
    std::vector<std::string> seat_names;
    GenMapSize map_size = GenMapSize::Medium;
    GenIslandSize island_size = GenIslandSize::Medium;
    GenIslandDensity island_density = GenIslandDensity::Normal;
    GenResources resources = GenResources::Regular;
    GenStartMode start_mode = GenStartMode::Spread;
    GenPirates pirates = GenPirates::Mild;
    std::int64_t starting_gold = 40000;
    bool enhanced_rules = true;
    /// How the computer players play (ExtensionContext::ai_rules): 0 as in the original,
    /// 1 improved. Takes effect with enhanced_rules.
    std::uint8_t ai_mode = 0;
    /// Whether the gold subsidy is active in improved mode (ExtensionContext::ai_rules.subsidy).
    bool ai_subsidy = true;
    bool sandbox_mode = false;
    bool multiplayer = false;
    /// Optional QoL rule: roads touching ANY orthogonal side of a production/market building
    /// enable goods pickup and delivery (header tag 5 road_access_rules).
    bool any_side_road_access = false;
    bool allow_golondrina = false;
    /// 4-stage wildlife population setting (0=Less, 1=Faithful default, 2=More, 3=Very High).
    std::uint8_t wildlife_density = kWildlifeDensityFaithful;
    /// Accidents and the demolition refund.
    GameplayRules gameplay;
    /// AI difficulty, price level, ore.
    WorldChoices choices;
};

struct GeneratedEndlessSpec {
    LoadedScenario loaded; // ScenarioSpec + IslandLinkSpecs ready for resolve_scenario_links
    std::uint32_t world_edge = 1024;
    std::vector<TileXY> ship_starts; // world tiles of each competing player's start ship
    std::uint64_t layout_digest = 0;
};

/// Integer square root (exact floor(sqrt(n)), deterministic across all architectures).
[[nodiscard]] std::uint64_t isqrt_u64(std::uint64_t n);

/// Computes scaled world edge (divisible by 8) for `player_count` and `map_size`.
[[nodiscard]] std::uint32_t scaled_world_edge(std::uint32_t player_count, GenMapSize map_size);

/// Deterministically generates an endless world specification (players, links, raw/ore/treasure
/// budgets, starting ships with founding cargo) using only integer arithmetic.
[[nodiscard]] formats::Result<GeneratedEndlessSpec, std::string>
generate_endless_world(const EndlessGenParams& params, const TypeRegistry& types,
                       const SimConfig& config = {});

/// Returns OPEN1503's Enhanced Mode Rules and ExtensionContext (default ON in OPEN1503).
[[nodiscard]] Rules enhanced_mode_rules(std::vector<std::string> city_names = {});
[[nodiscard]] ExtensionContext enhanced_mode_extensions();

} // namespace anno::sim
