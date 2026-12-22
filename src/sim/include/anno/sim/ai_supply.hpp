// The supply routes between a computer player's own cities in the improved AI mode (AI-LOG-4):
// which city sends which good to which, and how many ships a route takes. Pure functions over a
// summary of the cities, so they can be tested without a world; the AI pass (ai_supply.cpp)
// builds the summary and turns the choice into a freight route.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <anno/sim/freight_state.hpp>
#include <anno/sim/ids.hpp>

namespace anno::sim {

struct FigureType;

/// A city as the route planner sees it: where its ships dock and what it has to spare.
struct AiSupplyCity {
    std::int32_t dock_x = 0, dock_y = 0; ///< the water tile its ships dock at
    std::vector<GoodsId> surplus;        ///< goods its store holds more of than it needs
    /// Optional per-good limit for a shipment after protecting local stock.
    std::vector<std::pair<GoodsId, std::uint32_t>> release_tons{};
};

/// A good a city lacks. `emergency` goes before every other need (food running out).
struct AiSupplyNeed {
    std::uint32_t city = 0; ///< index into the cities
    GoodsId good = 0;
    std::uint32_t demand_88 = 0; ///< tons a minute the city uses, 8.8
    bool emergency = false;
    std::uint32_t limit_tons = UINT32_MAX; ///< Receiving room or the actual project shortfall.
    bool construction = false; ///< A one-off delivery, never scale ships by consumption rate.
};

/// A route that carries `good` from one city to another (indices into the cities).
struct AiSupplyRoute {
    std::uint32_t from = 0, to = 0;
    GoodsId good = 0;
    /// Estimated delivered tons/min for this leg. Empty for an unallocated route.
    std::optional<std::uint32_t> rate_88{};
    friend bool operator==(const AiSupplyRoute&, const AiSupplyRoute&) = default;
};

/// What one ship of a route carries and how fast it sails.
struct AiSupplyShip {
    std::uint64_t capacity_88 = 0;         ///< tons one trip carries, 8.8
    std::uint32_t tiles_per_minute_88 = 0; ///< 8.8
    std::uint32_t holds = 1;               ///< Accessible holds, each accepting one good.
};

/// Use the same accessible prefix and whole-ton transfer units as the freight executor.
[[nodiscard]] AiSupplyShip ai_supply_ship(const FigureType& type, std::size_t actual_holds);

/// AI-LOG-4: the ships a route needs so that the goods one ship brings per round trip cover the
/// demand over that round trip; at least one, at most `max_ships`.
[[nodiscard]] std::uint32_t ai_supply_ships(std::uint32_t demand_88, std::uint32_t distance_tiles,
                                            const AiSupplyShip& ship, std::uint32_t max_ships);

/// AI-LOG-4: the next route to open, or none. The emergencies come first, then the other needs in
/// their order. A need is served from the nearest other city with the good to spare (ties: the
/// lower index), unless a route already carries the good the other way between the two cities
/// (no ships shuttling one good back and forth), and only while the routes that bring the good
/// to the city still leave demand unmet and the per-good ship limit allows another hull.
[[nodiscard]] std::optional<AiSupplyRoute>
ai_next_supply_route(std::span<const AiSupplyCity> cities, std::span<const AiSupplyNeed> needs,
                     std::span<const AiSupplyRoute> running, const AiSupplyShip& ship,
                     std::uint32_t max_ships);

/// Phase D.1: a consolidated multi-good route between two cities (indices into `cities`), carrying
/// up to `max_forward` needed goods from `from` to `to` and up to `max_backhaul` construction or
/// supply goods back from `to` to `from`.
struct AiMultiSupplyRoute {
    std::uint32_t from = 0, to = 0;
    std::vector<GoodsId> forward;
    std::vector<GoodsId> backhaul;
};

/// Phase D.1: picks the highest-priority unmet route via `ai_next_supply_route`, then packs
/// additional unmet goods moving between the same `(from, to)` pair (up to `max_forward`) and
/// optional return backhaul goods moving `to -> from` (up to `max_backhaul`).
[[nodiscard]] std::optional<AiMultiSupplyRoute>
ai_plan_multi_route(std::span<const AiSupplyCity> cities, std::span<const AiSupplyNeed> needs,
                    std::span<const AiSupplyRoute> running, const AiSupplyShip& ship,
                    std::uint32_t max_ships, std::uint32_t max_forward, std::uint32_t max_backhaul);

/// Allocate compatible holds, then set the two stops' actions (unload before load).
/// Stop identities and dock coordinates are supplied by the caller.
[[nodiscard]] bool ai_pack_supply(const AiMultiSupplyRoute& plan, const AiSupplyShip& ship,
                                  std::span<const AiSupplyCity> cities,
                                  std::span<const AiSupplyNeed> needs, FreightStop& from,
                                  FreightStop& to);

/// Count a ship once per delivered good, with the tonnage that fits the allocated holds.
void ai_record_supply(std::vector<AiSupplyRoute>& running, const AiSupplyShip& ship,
                      std::uint32_t from, std::uint32_t to, const FreightStop& origin,
                      const FreightStop& destination);

/// The ships a player keeps in the improved mode (AI-LOG-5).
struct AiFleetTarget {
    std::uint32_t traders = 0;
    std::uint32_t warships = 0;
};

/// AI-LOG-5: one trader for each supply route running plus `spare` free ones (at most
/// `max_traders`); one warship to guard each city, at most `max_guards`, for a player that keeps
/// warships at all (`original_warships`, the count of the mode as in the original, is the
/// least); no new ship while the player is in debt.
[[nodiscard]] AiFleetTarget ai_fleet_target(std::uint32_t cities, std::uint32_t supply_ships,
                                            std::uint32_t original_warships, bool in_debt,
                                            std::uint32_t spare, std::uint32_t max_traders,
                                            std::uint32_t max_guards);

} // namespace anno::sim
