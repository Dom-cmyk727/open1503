// The computer players' needs and production chains in the improved AI mode, read from the game's
// data: what the inhabitants of a stage ask for (AI-ECO-1) and which buildings make a good, back
// to its raw material (AI-ECO-3). Pure functions over the type registry, so that they follow a
// mod's data and can be tested without a world. The AI pass (ai_needs.cpp) turns them into
// buildings.
#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include <anno/sim/config.hpp>
#include <anno/sim/ids.hpp>
#include <anno/sim/types.hpp>

namespace anno::sim {

/// AI-ECO-1: the goods the inhabitants of `stage` and of every stage below it ask for (their goods
/// needs, not the services), then the build goods of the houses of `stage`, each good once. The
/// goods named in `order` come first, in that order; the rest follow in the order of the data.
/// Empty for a registry without the population group table.
[[nodiscard]] std::vector<GoodsId> ai_stage_goods(const TypeRegistry& types, const SimConfig& cfg,
                                                  std::uint32_t stage,
                                                  std::span<const GoodsId> order);

/// AI-ECO-1: the goods the service buildings of `stage` and of every stage below it take: what a
/// house's service need (an inn, a chapel ...) can only be met with, such as the alcohol of an
/// inn. Each good once, in the order of the data.
[[nodiscard]] std::vector<GoodsId> ai_service_inputs(const TypeRegistry& types,
                                                     const SimConfig& cfg, std::uint32_t stage);

/// AI-ECO-1: the service needs (infrastructure) the houses of `stage` ask for; with
/// `forced_only`, only those a house must have to reach that stage.
[[nodiscard]] std::vector<GoodsId> ai_stage_services(const TypeRegistry& types,
                                                     const SimConfig& cfg, std::uint32_t stage,
                                                     bool forced_only);

/// AI-ECO-1: the building types that serve the service need `service`, cheapest first (ties: the
/// lower id): types with a build price, no house, with the service among their outputs.
[[nodiscard]] std::vector<TypeId> ai_service_providers(const TypeRegistry& types, GoodsId service);

/// AI-ECO-3: one link of a production chain.
struct AiChainLink {
    TypeId type;               ///< the building that makes `good`
    GoodsId good = 0;          ///< what it makes for the link above (or the city, at the top)
    std::uint32_t rate_88 = 0; ///< tons a minute one such building makes, 8.8; 0 when the data
                               ///< gives no rate (a quarry, which its stonemason works)
    std::int32_t parent = -1;  ///< the link it supplies, -1 for the top link
    std::uint32_t parent_use_88 = 0; ///< tons a minute one building of the parent takes, 8.8
};

/// AI-ECO-3: whether the caller can use a building type in a chain: it may build it, and the
/// island has what it needs (crops, ore).
using AiChainUsable = std::function<bool(const BuildingType&)>;

/// Phase C.4: whether an upstream input good is already supplied externally (imported from another
/// owned city or held in stock), so a workshop can run without building its raw source locally.
using AiChainExternal = std::function<bool(GoodsId)>;

/// AI-ECO-3: the chain that makes `good`, from the top link back to the raw material, each input
/// after the link that takes it. A producer of a good is a type with production data, a build
/// price, no market, stall or house, and the good among its outputs with a rate (or a quarry,
/// which its stonemason works). Of the usable producers whose own inputs have a usable chain, the
/// one with the most output per running cost wins (ties: the lower id). A good no type produces
/// is a raw material (crops, fish, game) and ends the chain; whether the island grows a crop is
/// for `usable` to say about the farm. When `external` is set, an input below the top link that
/// cannot be made locally still passes if `external(input)` holds (split-island empire chains).
/// Empty when the good cannot be made, or the chain would be deeper than the limit.
[[nodiscard]] std::vector<AiChainLink> ai_production_chain(const TypeRegistry& types, GoodsId good,
                                                           const AiChainUsable& usable,
                                                           const AiChainExternal& external = {});

/// AI-ECO-1: steady-state consumption (tons a minute, 8.8) of `good` from the city's current
/// residents by tier over unlocked need slots (reusing `house_demand`), including tavern alcohol.
[[nodiscard]] std::uint32_t ai_resident_demand_88(const TypeRegistry& types, const SimConfig& cfg,
                                                  std::span<const std::uint32_t> pop_by_tier,
                                                  std::uint32_t stage_mask, GoodsId good);

/// AI-ECO-3: how many buildings of each link make `demand_88` tons a minute of the top good, 8.8:
/// enough of the top link for the demand, and enough of every other link for the throughput the
/// link it supplies actually needs; at least one of each. A link without a rate counts one.
[[nodiscard]] std::vector<std::uint32_t> ai_chain_counts(std::span<const AiChainLink> chain,
                                                         std::uint32_t demand_88);

} // namespace anno::sim
