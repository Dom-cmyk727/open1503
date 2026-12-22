// The computer players' colonies in the improved AI mode (AI-LOG-2): what a colony for a good is
// worth, and which good a player founds its next colony for. Pure functions over a summary of
// the options, so they can be tested without a world; the AI pass (ai_colony.cpp) builds the
// options from the data and the player's cities.
#pragma once

#include <cstdint>
#include <optional>
#include <span>

#include <anno/sim/ids.hpp>

namespace anno::sim {

/// A good the player's cities lack and an island it knows could supply.
struct AiColonyOption {
    GoodsId good = 0;
    std::uint32_t demand_88 = 0; ///< tons a minute the player's inhabitants would take, 8.8
    std::uint32_t price = 0;     ///< gold a ton they pay: the good's price and tax
    std::int64_t upkeep = 0;     ///< gold a minute the colony's warehouse and chain cost
};

/// AI-LOG-2: gold a minute a colony for the option brings: what the inhabitants pay for the good
/// less what the colony costs to run.
[[nodiscard]] std::int64_t ai_colony_value(const AiColonyOption& option);

/// AI-LOG-2: the good of the option worth the most, if any is worth more than nothing (ties: the
/// first option).
[[nodiscard]] std::optional<GoodsId> ai_best_colony(std::span<const AiColonyOption> options);

} // namespace anno::sim
