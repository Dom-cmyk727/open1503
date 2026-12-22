// HE city storage (+0xbc). Quantities are per good, in 8.8 tons.
#pragma once

#include <algorithm>
#include <cstdint>

#include <anno/sim/city.hpp>
#include <anno/sim/types.hpp>

namespace anno::sim {

/// Equivalent to the HE lookup for counts 0..124, including both runs of paired levels.
/// The two irregular end steps are 890 and 900. More markets do not extend the curve.
[[nodiscard]] constexpr std::uint32_t market_capacity_88(std::uint32_t count) {
    if (count == 0u)
        return 0u;
    if (count <= 5u)
        return (30u + 20u * count) * kTon;
    if (count <= 17u)
        return (80u + 10u * count) * kTon;
    if (count <= 26u)
        return (250u + 10u * ((count - 17u) / 2u)) * kTon;
    if (count <= 48u)
        return (30u + 10u * count) * kTon;
    if (count <= 122u)
        return (510u + 10u * ((count - 48u) / 2u)) * kTon;
    return (count == 123u ? 890u : 900u) * kTon;
}

/// The same configured list used for the market group in the simulation. Retail stalls are
/// separate. Using the group avoids diverging ID lists for upgraded markets and custom content.
[[nodiscard]] inline bool is_storage_market(const BuildingType& type, const SimConfig& cfg) {
    return cfg.layout.list_for(type.prodtype) == cfg.layout.roles.market_list;
}

/// Preview one addition or removal in a world with storage_rules enabled. An in-place market
/// upgrade does not change the count and should show the existing city.stock.capacity.
[[nodiscard]] std::uint32_t projected_market_capacity_88(const City& city, const SimConfig& cfg,
                                                         bool adding);

/// Active trade slots depend on the highest INFRAMIN among surviving markets. The vectors
/// contain only the slots the scenario or player has actually created.
[[nodiscard]] std::uint32_t market_trade_slots(const City& city, const SimConfig& cfg,
                                                const TypeRegistry& types, std::uint32_t list);

/// Called once after a successful change of market count. Scenario import, load and in-place
/// upgrades must not pass through this path.
void update_market_storage(City& city, const SimConfig& cfg, const TypeRegistry& types, bool added);

} // namespace anno::sim
