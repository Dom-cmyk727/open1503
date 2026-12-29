// The computer players' finances in the improved AI mode: the decisions as pure functions, so
// that they can be tested without a world. The AI pass (ai_finance.cpp) gathers their inputs
// and turns their answers into commands.
#pragma once

#include <cstdint>
#include <span>

#include <anno/sim/city_accounts.hpp>
#include <anno/sim/config.hpp>

namespace anno::sim {

/// AI-FIN-1: the tax column a computer player gives one of its cities.
/// - Shortly before bankruptcy (gold below the first step of the debt ladder) the highest column.
/// - Else, while the city lacks a good its inhabitants ask for, the lowest.
/// - Else the highest column less one step of reserve.
/// `tax_count` is the number of columns of the goods' tax table (at least 1).
[[nodiscard]] std::uint8_t ai_tax_column(std::int64_t money, bool shortage,
                                         std::uint32_t tax_count);

/// AI-FIN-2: the gold a player gains (or loses) per game minute, from its own statistics only:
/// the decayed sales and trade of its cities' accounts as the booking keeps them, less the
/// cities' running costs and the player's own upkeep (`player_upkeep`, upkeep_a + upkeep_b).
[[nodiscard]] std::int64_t ai_net_gold_per_minute(std::span<const CityAccounts* const> cities,
                                                  std::uint64_t player_upkeep,
                                                  const SimConfig& cfg);

/// Structural operating cashflow per game minute (decayed resident sales less city and player
/// upkeep, excluding lumpy one-off Venetian trade buys/sales) for budget & austerity stability.
[[nodiscard]] std::int64_t
ai_operating_gold_per_minute(std::span<const CityAccounts* const> cities,
                             std::uint64_t player_upkeep, const SimConfig& cfg);

/// AI-FIN-2: what a computer player's budget check knows on one turn.
struct AiBudget {
    std::int64_t money = 0;          ///< gold now
    std::int64_t net_per_minute = 0; ///< ai_net_gold_per_minute
    std::int64_t reserved = 0;       ///< gold held back for plans already under way
    /// Upkeeps per minute at which the player gets the gold subsidy (ai_subsidy_for_gold), 0
    /// when it gets none.
    std::uint32_t subsidy_upkeeps_per_minute = 0;
    /// Optional per-difficulty forecast horizon in minutes (0 = default 30 min, Phase E.6).
    std::uint32_t horizon_minutes = 0;
    /// Optional per-profile gold cushion override (0 = default kAiBudgetCushion, Phase E.1).
    std::int64_t cushion = 0;
};

/// AI-FIN-2: whether an expensive plan (ship, colony, expensive building) fits the budget: the
/// forecast gold, after the reservations and the plan's `cost`, stays above the cushion now,
/// when the plan starts to yield (`yield_minutes` from now) and 30 minutes from now, with the
/// plan's own `upkeep_per_minute` from its yield on. A player that gets the subsidy counts it as
/// income at every upkeep its forecast gold is below a step of the subsidy table.
[[nodiscard]] bool ai_budget_allows(const AiBudget& budget, std::int64_t cost,
                                    std::int64_t upkeep_per_minute, std::uint32_t yield_minutes);

/// AI-FIN-3: the steps of the debt ladder, by the player's gold.
enum class AiDebtStep : std::uint8_t {
    None,      ///< no debt worth acting on; switched-off lines may run again
    SwitchOff, ///< from 1 000 debt: switch off surplus production, dismiss surplus soldiers
    Weigh,     ///< from 5 000: also weigh switching off against demolishing
    Demolish,  ///< from 10 000: demolish what no city needs; if still losing, give up a city
};
[[nodiscard]] AiDebtStep ai_debt_step(std::int64_t money);

/// AI-FIN-3, step Weigh: whether demolishing a switched-off building beats keeping it. The
/// refund a game may be set up with (gameplay_rules.hpp) is not counted, so the building goes when
/// its idle running cost over the budget's horizon exceeds what building it again would cost.
[[nodiscard]] bool ai_demolish_beats_idle(std::int64_t idle_cost_per_minute,
                                          std::int64_t rebuild_gold);

/// AI-FIN-5: the stock buffer (tons) a trade-list entry of a consumer good aims at: what the city
/// uses over the round trip of its supply plus the safety time, at least the minimum and at most
/// the store. `use_per_minute_q8` is tons per minute in 8.8; `round_trip_ticks` the time between
/// two deliveries.
[[nodiscard]] std::uint32_t ai_trade_buffer_tons(std::uint64_t use_per_minute_q8,
                                                 std::uint64_t round_trip_ticks,
                                                 std::uint32_t capacity_tons);

} // namespace anno::sim
