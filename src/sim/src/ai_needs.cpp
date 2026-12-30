// The computer players' needs and production chains in the improved AI mode (AI-ECO-1, AI-ECO-3).
// Part of the computer-player engine (ai_engine.cpp); ai_internal.hpp holds what the parts share.
// The mode as in the original never comes here.
#include <algorithm>

#include <anno/sim/ai_needs.hpp>
#include <anno/sim/building.hpp>
#include <anno/sim/freight_receipts.hpp>

#include "ai_internal.hpp"

namespace anno::sim {

std::uint32_t ai_detail::producer_line_rate(const BuildingType& bt, std::size_t line) {
    const auto nominal = line == 0u ? bt.prod.display_rate0 : bt.prod.display_rate1;
    if (bt.cls == RuntimeClass::Hunter && line < bt.output_goods.size()) {
        if (bt.output_goods[line] == kGoodsFood) {
            return std::min(nominal, kAiHunterActualFoodRate88);
        }
        if (bt.output_goods[line] == kGoodsHides) {
            return std::min(nominal, kAiHunterActualHidesRate88);
        }
    }
    if (bt.id.v == kTypeSheepFarm && line == 0u) {
        return std::min(nominal, kAiSheepActualWoolRate88);
    }
    return nominal;
}

namespace {

bool contains(std::span<const GoodsId> v, GoodsId g) {
    return std::find(v.begin(), v.end(), g) != v.end();
}

/// Whether `bt` makes `good` (a producer as ai_production_chain defines it); `line` gets the
/// output line that makes it.
bool makes(const BuildingType& bt, GoodsId good, std::size_t& line) {
    if (!bt.has_prod || bt.cost_gold == 0u || bt.cls == RuntimeClass::Market ||
        bt.cls == RuntimeClass::MarketCombi || bt.cls == RuntimeClass::MarketStall ||
        bt.cls == RuntimeClass::House) {
        return false;
    }
    for (std::size_t i = 0; i < bt.output_goods.size(); ++i) {
        if (bt.output_goods[i] == good) {
            line = i;
            // A field (a crop the farm plants) has no rate; a quarry neither, but its stonemason
            // works it.
            return (i == 0u ? bt.prod.display_rate0 : bt.prod.display_rate1) != 0u ||
                   bt.cls == RuntimeClass::Quarry;
        }
    }
    return false;
}

std::uint32_t working_cost(const BuildingType& bt) {
    using namespace ai_detail;
    return bt.running_cost.size() == kRunningCostValues ? bt.running_cost[kRunningCostWorking] : 0u;
}

/// Tons a minute (8.8) of input `j` that one building of `bt` takes while making `rate_88` on
/// output `line`. A small farm's lines each take their own input; every other producer's inputs
/// all feed its first line.
std::uint32_t input_use(const BuildingType& bt, std::size_t line, std::size_t j,
                        std::uint32_t rate_88) {
    const auto& out = bt.prod.output_per_step;
    const auto& in = bt.prod.input_per_step;
    if (line >= out.size() || j >= in.size() || out[line] == 0u) {
        return 0u;
    }
    return static_cast<std::uint32_t>(std::uint64_t{rate_88} * in[j] / out[line]);
}

struct ChainBuilder {
    const TypeRegistry& types;
    const AiChainUsable& usable;
    const AiChainExternal& external;
    std::vector<AiChainLink> links;
    std::vector<GoodsId> path; ///< the goods above, to refuse a cycle

    /// Appends the chain of `good` below `parent`; false when the good cannot be made.
    bool add(GoodsId good, std::int32_t parent, std::uint32_t parent_use, std::uint32_t depth) {
        if (depth > ai_detail::kAiChainMaxDepth || contains(path, good)) {
            return false;
        }
        struct Candidate {
            const BuildingType* bt;
            std::size_t line;
            std::uint64_t score;
        };
        std::vector<Candidate> candidates;
        bool any_producer = false;
        for (const BuildingType& bt : types.types()) {
            std::size_t line = 0;
            if (!makes(bt, good, line)) {
                continue;
            }
            any_producer = true;
            if (!usable(bt)) {
                continue;
            }
            // Rank producers on nominal display output for SheepFarm vs CottonFarm while still
            // sizing SheepFarm counts with its measured pasture yield (kAiSheepActualWoolRate88).
            const std::uint32_t score_rate =
                (bt.id.v == ai_detail::kTypeSheepFarm && line == 0u)
                    ? bt.prod.display_rate0
                    : ai_detail::producer_line_rate(bt, line);
            const std::uint64_t score =
                (std::uint64_t{score_rate} << ai_detail::kAiChainScoreShift) /
                (std::uint64_t{working_cost(bt)} + 1u);
            candidates.push_back(Candidate{&bt, line, score});
        }
        if (!any_producer) {
            return true; // a raw material: crops, fish, game
        }
        std::stable_sort(
            candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
                return a.score != b.score ? a.score > b.score : a.bt->id.v < b.bt->id.v;
            });
        path.push_back(good);
        for (const Candidate& c : candidates) {
            const std::size_t mark = links.size();
            const std::uint32_t rate = ai_detail::producer_line_rate(*c.bt, c.line);
            links.push_back(AiChainLink{c.bt->id, good, rate, parent, parent_use});
            const auto self = static_cast<std::int32_t>(mark);
            bool ok = true;
            for (std::size_t j = 0; j < c.bt->input_goods.size() && ok; ++j) {
                if (c.bt->prod.kind == BuildingClass::SmallFarm && j != c.line) {
                    continue;
                }
                ok = add(c.bt->input_goods[j], self, input_use(*c.bt, c.line, j, rate), depth + 1u);
            }
            if (ok) {
                path.pop_back();
                return true;
            }
            links.resize(mark);
        }
        path.pop_back();
        // Phase C.4: if a lower-level input cannot be produced locally on this island, allow it
        // when supplied externally by another owned city or warehouse stock.
        if (parent >= 0 && external && external(good)) {
            return true;
        }
        return false;
    }
};

} // namespace

std::vector<GoodsId> ai_stage_goods(const TypeRegistry& types, const SimConfig& cfg,
                                    std::uint32_t stage, std::span<const GoodsId> order) {
    const auto groups = types.house_groups();
    const auto derived = types.derived_groups();
    if (groups.empty() || derived.size() != groups.size()) {
        return {};
    }
    const auto last = std::min<std::size_t>(stage, groups.size() - 1u);
    std::vector<GoodsId> wanted;
    auto want = [&](GoodsId g) {
        if (g != 0u && !contains(wanted, g)) {
            wanted.push_back(g);
        }
    };
    for (std::size_t s = 0; s <= last; ++s) {
        const auto& needs = groups[s].needs;
        const std::size_t goods_end = std::min<std::size_t>(derived[s].goods_end, needs.size());
        for (std::size_t j = 0; j < goods_end; ++j) {
            want(needs[j].ware);
        }
    }
    for (const BuildingType& bt : types.types()) {
        if (bt.cls != RuntimeClass::House) {
            continue;
        }
        if (const auto grp = house_group(cfg, bt.prodtype); grp.has_value() && *grp == last) {
            for (const CostEntry& c : bt.cost_goods) {
                want(c.goods);
            }
        }
    }
    std::vector<GoodsId> result;
    result.reserve(wanted.size());
    for (const GoodsId g : order) {
        if (contains(wanted, g) && !contains(result, g)) {
            result.push_back(g);
        }
    }
    for (const GoodsId g : wanted) {
        if (!contains(result, g)) {
            result.push_back(g);
        }
    }
    return result;
}

std::vector<GoodsId> ai_stage_services(const TypeRegistry& types, const SimConfig& cfg,
                                       std::uint32_t stage, bool forced_only) {
    (void)cfg;
    const auto groups = types.house_groups();
    const auto derived = types.derived_groups();
    if (groups.empty() || derived.size() != groups.size()) {
        return {};
    }
    const auto s = std::min<std::size_t>(stage, groups.size() - 1u);
    const auto& needs = groups[s].needs;
    const std::size_t from = std::min<std::size_t>(derived[s].goods_end, needs.size());
    const std::size_t to = std::min<std::size_t>(derived[s].infra_end, needs.size());
    std::vector<GoodsId> out;
    for (std::size_t j = from; j < to; ++j) {
        if ((!forced_only || needs[j].force) && needs[j].ware != 0u &&
            !contains(out, needs[j].ware)) {
            out.push_back(needs[j].ware);
        }
    }
    return out;
}

std::vector<TypeId> ai_service_providers(const TypeRegistry& types, GoodsId service) {
    std::vector<const BuildingType*> found;
    for (const BuildingType& bt : types.types()) {
        if (bt.cost_gold == 0u || bt.cls == RuntimeClass::House ||
            !contains(bt.output_goods, service)) {
            continue;
        }
        found.push_back(&bt);
    }
    std::stable_sort(found.begin(), found.end(), [](const BuildingType* a, const BuildingType* b) {
        return a->cost_gold != b->cost_gold ? a->cost_gold < b->cost_gold : a->id.v < b->id.v;
    });
    std::vector<TypeId> out;
    out.reserve(found.size());
    for (const BuildingType* bt : found) {
        out.push_back(bt->id);
    }
    return out;
}

std::vector<GoodsId> ai_service_inputs(const TypeRegistry& types, const SimConfig& cfg,
                                       std::uint32_t stage) {
    std::vector<GoodsId> out;
    for (std::uint32_t s = 0; s <= stage; ++s) {
        for (const GoodsId service : ai_stage_services(types, cfg, s, false)) {
            for (const TypeId id : ai_service_providers(types, service)) {
                const BuildingType* bt = types.find(id);
                for (const GoodsId g : bt->input_goods) {
                    if (g != 0u && !contains(out, g)) {
                        out.push_back(g);
                    }
                }
            }
        }
        if (s + 1u >= types.house_groups().size()) {
            break;
        }
    }
    return out;
}

std::vector<AiChainLink> ai_production_chain(const TypeRegistry& types, GoodsId good,
                                             const AiChainUsable& usable,
                                             const AiChainExternal& external) {
    ChainBuilder b{types, usable, external, {}, {}};
    if (!b.add(good, -1, 0u, 0u) || b.links.empty()) {
        return {};
    }
    return std::move(b.links);
}

std::uint32_t ai_resident_demand_88(const TypeRegistry& types, const SimConfig& cfg,
                                    std::span<const std::uint32_t> pop_by_tier,
                                    std::uint32_t stage_mask, GoodsId good) {
    const auto groups = types.house_groups();
    const auto derived = types.derived_groups();
    if (groups.empty() || derived.size() != groups.size() || good == 0u) {
        return 0u;
    }
    // Locate the inn's service ware and input good (e.g. WIRTSHAUS -> ALKOHOL) from data.
    GoodsId tavern_service = 0u;
    GoodsId tavern_input = 0u;
    for (const BuildingType& bt : types.types()) {
        if (bt.cls == RuntimeClass::Inn && !bt.output_goods.empty() && !bt.input_goods.empty()) {
            tavern_service = bt.output_goods[0];
            tavern_input = bt.input_goods[0];
            break;
        }
    }
    const auto goods_tbl = types.goods_table();
    std::uint64_t total_88 = 0u;
    const std::size_t ngrp = std::min(groups.size(), pop_by_tier.size());
    for (std::size_t g = 0; g < ngrp; ++g) {
        const std::uint32_t pop = pop_by_tier[g];
        if (pop == 0u) {
            continue;
        }
        const auto& needs = groups[g].needs;
        const std::size_t goods_end = std::min<std::size_t>(derived[g].goods_end, needs.size());
        const std::size_t infra_end = std::min<std::size_t>(derived[g].infra_end, needs.size());
        for (std::size_t j = 0; j < infra_end; ++j) {
            const HouseNeed& n = needs[j];
            const bool match = (j < goods_end)
                                   ? (n.ware == good)
                                   : (tavern_service != 0u && n.ware == tavern_service &&
                                      good == tavern_input);
            if (!match || n.menge == 0u) {
                continue;
            }
            if (n.ware < goods_tbl.size()) {
                const std::uint32_t bf = goods_tbl[n.ware].bau_first;
                if (bf < ai_detail::kAiStageBits && (stage_mask & (std::uint32_t{1} << bf)) == 0u) {
                    continue;
                }
            }
            const std::uint32_t e = pop * ai_detail::kAiHouseEPerResident;
            const std::int64_t fill_88 = house_demand(n.menge, e, 0u);
            if (fill_88 > 0) {
                total_88 += static_cast<std::uint64_t>(fill_88) *
                            ai_detail::kAiHouseDecayTicksPerMin / ai_detail::kAiHouseDecayDenom;
            }
        }
    }
    (void)cfg;
    return static_cast<std::uint32_t>(
        std::min<std::uint64_t>(total_88, std::numeric_limits<std::uint32_t>::max()));
}

std::vector<std::uint32_t> ai_chain_counts(std::span<const AiChainLink> chain,
                                           std::uint32_t demand_88) {
    auto enough = [](std::uint64_t need_88, std::uint32_t rate_88) -> std::uint32_t {
        if (rate_88 == 0u) {
            return 1u;
        }
        return static_cast<std::uint32_t>(
            std::max<std::uint64_t>(1u, (need_88 + rate_88 - 1u) / rate_88));
    };
    std::vector<std::uint32_t> counts(chain.size(), 0u);
    std::vector<std::uint64_t> need_out(chain.size(), 0u);
    for (std::size_t k = 0; k < chain.size(); ++k) {
        const AiChainLink& l = chain[k];
        if (l.parent < 0 || static_cast<std::size_t>(l.parent) >= k) {
            need_out[k] = demand_88;
        } else {
            const std::size_t p = static_cast<std::size_t>(l.parent);
            const AiChainLink& plink = chain[p];
            if (plink.rate_88 == 0u) {
                need_out[k] = std::uint64_t{counts[p]} * l.parent_use_88;
            } else {
                // Size inputs to the throughput the parent actually needs rather than 100% of a
                // rounded-up workshop (avoids building 3-6 sheep farms / hunters for 12 houses).
                const std::uint64_t cap = std::uint64_t{counts[p]} * plink.rate_88;
                const std::uint64_t flow = std::min(need_out[p], cap);
                need_out[k] = (flow * l.parent_use_88 + plink.rate_88 - 1u) / plink.rate_88;
            }
        }
        counts[k] = enough(need_out[k], l.rate_88);
    }
    return counts;
}

} // namespace anno::sim

namespace anno::sim::ai_detail {

CitySupply city_supply(const CityCensus& cc, const TickContext& tc, GoodsId good) {
    CitySupply s;
    for (const Building* b : cc.prod_buildings) {
        const BuildingType* bt = tc.types.find(b->type);
        std::size_t line = 0;
        if (bt != nullptr && makes(*bt, good, line)) {
            observe_supply(s, cc, tc, *b, *bt, line, good, producer_line_rate(*bt, line));
        }
    }
    return s;
}

std::uint32_t city_demand_88(const CityCensus& cc, const TickContext& tc, GoodsId good) {
    const City& city = *cc.city;
    const auto elapsed = static_cast<std::uint16_t>(tc.t - city.accounts.stamp);
    if (good < tc.cfg.billed_goods_first || good > tc.cfg.billed_goods_last ||
        good >= city.billed.size() || elapsed == 0u ||
        elapsed * kAiUseMinShareOfPeriod < tc.cfg.economy.period) {
        return 0u;
    }
    return static_cast<std::uint32_t>(std::uint64_t{city.billed[good]} * kTicksPerMinute / elapsed);
}

bool crops_grow(const Island& isl, const TypeRegistry& types, const BuildingType& bt) {
    if (bt.prod.kind != BuildingClass::Farm && bt.prod.kind != BuildingClass::SmallFarm) {
        return true;
    }
    auto crop_ok = [&](GoodsId g) {
        return g < kCropGrain || g > kCropTrees || island_has_crop(isl, types, g);
    };
    if (bt.prod.kind == BuildingClass::SmallFarm && !bt.input_goods.empty()) {
        // Dual-line SmallFarm: Potato->Alcohol (line 0) and Grass->Food (line 1) are independent.
        return std::any_of(bt.input_goods.begin(), bt.input_goods.end(), crop_ok);
    }
    return std::all_of(bt.input_goods.begin(), bt.input_goods.end(), crop_ok);
}

bool resource_available_on(const Island& isl, const TickContext& tc, const BuildingType& bt,
                           std::optional<PlayerId> discovered_by) {
    if (bt.cls == RuntimeClass::Mine) {
        for (const OreObject& o : isl.ore_objects) {
            if (!ore_matches_mine(tc.types, o, bt)) {
                continue;
            }
            if (!discovered_by.has_value() ||
                std::binary_search(o.discovered.begin(), o.discovered.end(), *discovered_by)) {
                return true;
            }
        }
        return false;
    }
    if (bt.cls == RuntimeClass::Quarry) {
        return island_has_mountain(isl);
    }
    if (bt.cls == RuntimeClass::Whaler) {
        // Whalers operate only on cold/northern islands (Polar=0, Tundra=1, Nord=2), matching
        // Anno 1503 climate rules (never on Prairie/Jungle/Steppe/Desert islands).
        if (isl.climate > 2u) {
            return false;
        }
        if (isl.terrain == nullptr || isl.terrain->height.empty()) {
            return true;
        }
        bool has_water = false;
        bool has_land = false;
        for (const std::uint8_t h : isl.terrain->height) {
            if (h == 0u) {
                has_water = true;
            } else if (h >= kAiTerrainFlatMinHeight) {
                has_land = true;
            }
            if (has_water && has_land) {
                return true;
            }
        }
        return false;
    }
    if (bt.cls == RuntimeClass::FurTrapper) {
        if (isl.climate > 2u) {
            return false;
        }
        if (isl.terrain == nullptr || isl.terrain->height.empty()) {
            return true;
        }
        // Fur Trapper needs woodland habitat (at least 3 huntable trees) to spawn pelts.
        std::uint32_t trees = 0u;
        const std::uint64_t n =
            static_cast<std::uint64_t>(isl.tiles.width()) * static_cast<std::uint64_t>(isl.tiles.height());
        for (std::uint64_t i = 0u; i < n; ++i) {
            const std::uint32_t oid = isl.tiles.object(static_cast<Slot>(i));
            if (oid != 0u && tc.types.crop_info(TypeId{oid}).is_tree) {
                if (++trees >= 3u) {
                    return true;
                }
            }
        }
        return false;
    }
    return true;
}

bool ore_found(const Island& isl, const TickContext& tc, const BuildingType& bt) {
    return resource_available_on(isl, tc, bt, std::nullopt);
}

bool ore_found_for_player(const Island& isl, const TickContext& tc, PlayerId pl,
                          const BuildingType& bt) {
    return resource_available_on(isl, tc, bt, pl);
}

bool stock_covers_growth(std::uint32_t stock, std::uint32_t capacity, std::uint64_t net_use_88,
                         std::span<const ExpectedDelivery> arrivals) {
    // Keep tick-scaled quantities throughout. Rounding independent intervals would penalise
    // routes with several short legs. Only count the next conservative arrival per ship.
    const std::uint64_t horizon = kAiGrowthForecastMinutes * kTicksPerMinute;
    const std::uint64_t cap = std::uint64_t{capacity} * kTicksPerMinute;
    std::uint64_t remaining = std::uint64_t{stock} * kTicksPerMinute;
    std::uint64_t at = 0;
    for (const auto& a : arrivals) {
        if (a.in_ticks > horizon) {
            break;
        }
        if (a.in_ticks < at || (net_use_88 && a.in_ticks - at > remaining / net_use_88)) {
            return false;
        }
        remaining -= net_use_88 * (a.in_ticks - at);
        remaining = std::min(cap, remaining + std::uint64_t{a.amount_88} * kTicksPerMinute);
        at = a.in_ticks;
    }
    return net_use_88 == 0 || horizon - at <= remaining / net_use_88;
}

namespace {
// A route edited, lost, suspended, or already late beyond the grace period cannot promise
// future supplies. Restrict credit to a pair of completed receipts at this player's own port.
template <typename Visitor>
void visit_imports(const CityCensus& cc, const TickContext& tc, GoodsId good, Visitor visit) {
    if (!tc.freight_receipts || !tc.serial || !tc.serial->figures || !cc.kontor || !cc.city) {
        return;
    }
    const auto& rows = tc.freight_receipts->entries;
    const auto port = cc.kontor->id;
    auto it = std::lower_bound(rows.begin(), rows.end(), std::pair{port, good},
        [](const FreightReceipt& r, auto key) { return std::pair{r.warehouse, r.good} < key; });
    for (; it != rows.end() && it->warehouse == port && it->good == good; ++it) {
        if (!it->previous_88 || it->last_tick > tc.tick || it->last_tick <= it->previous_tick) {
            continue;
        }
        const auto period = it->last_tick - it->previous_tick;
        if (period > kAiBudgetHorizonMinutes * kTicksPerMinute) {
            continue;
        }
        const auto conservative = period + period / kAiArrivalDelayDivisor;
        const auto age = tc.tick - it->last_tick;
        if (age >= conservative) {
            continue;
        }
        const Figure* ship = find_figure(*tc.serial->figures, it->ship);
        if (!ship || ship->owner != cc.city->owner || !ship->freight.has_value() ||
            ship->freight_generation != it->generation ||
            ship->freight->status != FreightStatus::Running ||
            ship->freight->stops.size() != kAiSupplyRouteStops) {
            continue;
        }
        const auto& stops = ship->freight->stops;
        const auto& origin = stops[0].warehouse == port ? stops[1] : stops[0];
        if (origin.warehouse == port ||
            !std::any_of(origin.actions.begin(), origin.actions.end(), [&](const FreightAction& a) {
                return a.direction == FreightDirection::LoadTarget && a.goods == good && a.tons > 0;
            })) {
            continue;
        }
        visit(origin.warehouse, ExpectedDelivery{conservative - age,
                                                std::min(it->last_88, it->previous_88)});
    }
}

bool growth_funded(const CityCensus& cc, const TickContext& tc, const Player& pl,
                   std::uint32_t incoming_tier) {
    if (!cc.city || cc.stock_tons(kGoodsFood) < kAiHouseGrowthFoodTons ||
        cc.stock_tons(kGoodsCloth) < kAiHouseGrowthClothTons) {
        return false;
    }
    auto population = cc.pop_by_tier;
    const auto groups = tc.types.house_groups();
    const auto tier = std::min<std::size_t>(incoming_tier, population.size() - 1u);
    if (tier >= groups.size()) {
        return false;
    }
    population[tier] += kAiHouseGrowthStep * static_cast<std::uint32_t>(groups[tier].wohnmax);
    const auto mask = cc.city->stage_mask | pl.flags;
    for (const GoodsId good : city_goods(cc, tc)) {
        // Use the residents' model here. Construction demand itself calls city_target_houses.
        const auto demand = ai_resident_demand_88(tc.types, tc.cfg, population, mask, good);
        if (!demand) {
            continue;
        }
        const auto supply = city_supply(cc, tc, good).available_88;
        if (supply >= demand ||
            pause_store_at_least(cc, good,
                                 good == kGoodsFood ? kAiSurplusQuarters : kAiNeedQuarters)) {
            continue;
        }
        std::vector<ExpectedDelivery> arrivals;
        visit_imports(cc, tc, good, [&](BuildingId, ExpectedDelivery a) { arrivals.push_back(a); });
        if (arrivals.empty() && (good == kGoodsFood || good == kGoodsCloth)) {
            return false;
        }
        std::sort(arrivals.begin(), arrivals.end(), [](const auto& a, const auto& b) {
            return a.in_ticks < b.in_ticks;
        });
        const auto& stock = cc.city->stock;
        if (good >= stock.stock.size() ||
            !stock_covers_growth(stock.stock[good], stock.capacity, demand - supply, arrivals)) {
            return false;
        }
    }
    return true;
}
} // namespace

bool sustained_import(const CityCensus& cc, const TickContext& tc, GoodsId good, BuildingId source) {
    bool found = false;
    visit_imports(cc, tc, good, [&](BuildingId from, ExpectedDelivery) {
        found |= !source.valid() || source == from;
    });
    return found;
}

std::uint32_t city_target_houses(const CityCensus& cc, const TickContext& tc, const Player& pl,
                                 const AiProfile& prof) {
    const auto groups = tc.types.house_groups();
    if (groups.empty() || cc.city == nullptr) {
        return kAiStarterHousesBase;
    }
    const std::uint32_t cur_grp =
        std::min<std::uint32_t>(cc.tier, static_cast<std::uint32_t>(groups.size() - 1u));
    // Target the top unlock milestone of the city's current tier (from StageRecord, skipping the
    // 65000 sentinel rows) so un-upgraded lower-tier houses cannot deadlock stage progression
    // (e.g. 240/360 settlers at Tier 1, 1100 citizens at Tier 2, 1900 merchants at Tier 3).
    std::uint32_t milestone_pop = 0u;
    for (const StageRecord& s : tc.types.stage_table()) {
        if (s.stage < kAiStageBits && s.group == cur_grp && s.count < kAiSentinelStagePop &&
            s.count > milestone_pop) {
            milestone_pop = s.count;
        }
    }
    const std::uint32_t wohnmax = std::max<std::uint32_t>(1u, groups[cur_grp].wohnmax);
    const std::uint32_t pad = cur_grp == 0u ? kAiHouseMilestoneExtra : kAiHouseTierPad;
    const std::uint32_t floor_houses = (milestone_pop + wohnmax - 1u) / wohnmax + pad;
    const std::uint32_t profile_extra =
        cc.tier >= kAiCitizenTier ? static_cast<std::uint32_t>(prof.zielgruppe) : 0u;
    std::uint32_t target = floor_houses + profile_extra;
    // Carrying-capacity growth past the stage floor once the city has reached Settlers (Phase A.3):
    // when local food and cloth production exceed steady-state demand and warehouse buffers hold,
    // keep growing smoothly to raise tax revenue and build the base for upper tiers.
    const std::uint32_t h_cnt = static_cast<std::uint32_t>(cc.houses.size());
    if (cc.tier >= kAiSettlerTier && cc.houses_by_tier[0] >= kAiMaxUnupgradedPioneers) {
        return std::min(target, h_cnt);
    }
    // The first citizen unlock can jump the stage goal from 28 to 48 houses.
    // Budget that wave as well, or the largest expansion bypasses the supply test.
    if (tc.ai_improved && cc.tier >= kAiCitizenTier && h_cnt < target &&
        h_cnt >= kAiNextStageMinHouses) {
        if (!cc.growth_funded.has_value()) {
            // These are new huts. Charge their first ascent during the short forecast,
            // keeping the actual higher-tier population in the demand calculation.
            cc.growth_funded = growth_funded(cc, tc, pl, kAiSettlerTier);
        }
        if (cc.growth_funded.value()) {
            return std::min({target, h_cnt + kAiHouseGrowthStep, kAiMaxCityHouses});
        }
        // A missing upper-tier luxury should not freeze a solvent town indefinitely.
        // Allow one infill house while staple buffers and a cash reserve above weigh-gold hold.
        const bool infill = pl.money >= kAiAusterityWeighGold &&
                            cc.stock_tons(kGoodsFood) >= kAiHouseFoodCushionTons &&
                            cc.stock_tons(kGoodsCloth) >= kAiHouseClothCushionTons &&
                            cc.stock_tons(kGoodsSalt) > 0u && cc.stock_tons(kGoodsAlcohol) > 0u;
        return std::min(h_cnt + (infill ? 1u : 0u), kAiMaxCityHouses);
    }
    if (cc.tier >= kAiSettlerTier && h_cnt >= target) {
        const AiProfileWeights pw = ai_profile_weights(prof);
        const std::uint32_t tier_cap =
            cc.tier >= kAiCitizenTier ? kAiMaxCityHouses
                                      : (kAiSettlerMaxHouses + pw.settler_house_bonus);
        if (h_cnt < tier_cap && !cc.growth_funded.has_value()) {
            cc.growth_funded = growth_funded(cc, tc, pl, cc.tier);
        }
        if (h_cnt < tier_cap && cc.growth_funded.value_or(false)) {
            target = std::min(tier_cap, h_cnt + kAiHouseGrowthStep);
        }
    }
    return std::clamp<std::uint32_t>(target, kAiStarterHousesBase, kAiMaxCityHouses);
}

std::uint64_t house_group_cost_88(const TypeRegistry& types, const SimConfig& cfg,
                                  std::uint32_t grp, GoodsId good) {
    for (const BuildingType& bt : types.types()) {
        if (bt.cls != RuntimeClass::House) {
            continue;
        }
        if (const auto hg = house_group(cfg, bt.prodtype); hg.has_value() && *hg == grp) {
            for (const CostEntry& ce : bt.cost_goods) {
                if (ce.goods == good) {
                    return ce.amount_88;
                }
            }
            return 0u;
        }
    }
    return 0u;
}

namespace {

/// Ongoing workshop consumption (tons/min in 8.8) of `good` across existing producers in `cc`.
std::uint64_t city_input_use_88(const CityCensus& cc, const TickContext& tc, GoodsId good) {
    std::uint64_t use = 0u;
    for (const Building* b : cc.prod_buildings) {
        const BuildingType* bt = tc.types.find(b->type);
        if (bt == nullptr || !bt->has_prod) {
            continue;
        }
        for (std::size_t j = 0; j < bt->input_goods.size(); ++j) {
            if (bt->input_goods[j] == good) {
                const std::uint32_t rate = bt->prod.display_rate0;
                use += input_use(*bt, 0u, j, rate);
            }
        }
    }
    return use;
}

/// Calls `fn(pbt)` for the cheapest unlocked folk-eligible provider of each unbuilt service
/// needed by `cc` (current tier, next-tier forced monuments once large enough, and Aristocrat
/// prep services once Merchants are established).
template <class Fn>
void visit_unbuilt_stage_monuments(const CityCensus& cc, const TickContext& tc, const Player& pl,
                                   Fn&& fn) {
    if (cc.city == nullptr) {
        return;
    }
    std::vector<GoodsId> services = ai_stage_services(tc.types, tc.cfg, cc.tier, false);
    auto append_unique = [&](const std::vector<GoodsId>& more) {
        for (const GoodsId s : more) {
            if (!contains(services, s)) {
                services.push_back(s);
            }
        }
    };
    if (cc.houses.size() >= kAiNextStageMinHouses) {
        append_unique(ai_stage_services(tc.types, tc.cfg, cc.tier + 1u, true));
    }
    if (tc.ai_improved && cc.tier >= kAiMerchantTier &&
        cc.pop_by_tier[kAiMerchantTier] >= kAiAristocratPrepMerchants) {
        append_unique(ai_stage_services(tc.types, tc.cfg, kAiAristocratTier, false));
    }
    const std::uint32_t mask = cc.city->stage_mask | pl.flags;
    for (const GoodsId svc : services) {
        bool have_svc = false;
        for (const Building* sb : cc.service_buildings) {
            if (const BuildingType* sbt = tc.types.find(sb->type);
                sbt != nullptr &&
                (contains(sbt->output_goods, svc) ||
                 (svc == 0x50u &&
                  (sbt->id.v == kAiUpgradeRewriteSchoolId || sbt->id.v == kTypeUniversity)))) {
                have_svc = true;
                break;
            }
        }
        if (have_svc) {
            continue;
        }
        for (const TypeId pid : ai_service_providers(tc.types, svc)) {
            const BuildingType* pbt = tc.types.find(pid);
            if (pbt == nullptr || pbt->id.v == kAiUpgradeRewriteChapelId ||
                pbt->id.v == kAiUpgradeRewriteSchoolId) {
                continue;
            }
            if (!pbt->permissions.folks.empty() &&
                std::find(pbt->permissions.folks.begin(), pbt->permissions.folks.end(), pl.volk) ==
                    pbt->permissions.folks.end()) {
                continue;
            }
            if (pbt->construction.stage >= kAiStageBits ||
                (mask & (std::uint32_t{1} << pbt->construction.stage)) == 0u) {
                continue;
            }
            if (tc.rules.enforce_research && pbt->research_id != 0u &&
                !pl.research.researched(pbt->research_id)) {
                continue;
            }
            fn(*pbt);
            break;
        }
    }
}

/// Construction and upgrade material demand (tons/min in 8.8) for wood, tools, bricks, marble,
/// plus ropes (when shipbuilding) and herbs (when clinics exist).
std::uint32_t ai_material_demand_88(const CityCensus& cc, const TickContext& tc, const Player& pl,
                                    GoodsId good) {
    if (good == kGoodsRopes) {
        return cc.shipyards > 0u ? kAiAuxMaterialDemand88 : 0u;
    }
    if (good == kGoodsHerbs) {
        return cc.doctors > 0u ? kAiAuxMaterialDemand88 : 0u;
    }
    if (good != kGoodsWood && good != kGoodsTools && good != kGoodsBricks &&
        good != kGoodsMarble) {
        return 0u;
    }
    if (good == kGoodsTools && city_supply(cc, tc, kGoodsTools).buildings == 0u) {
        const bool emergency =
            pl.money < kAiToolsLocalLowGold && cc.stock_tons(kGoodsTools) < kAiToolsEmergencyTons;
        const bool solvent =
            pl.money >= kAiToolsChainMinGold ||
            (cc.memory != nullptr && cc.memory->budget().net_per_minute >= 0);
        if (!emergency && (cc.tier < kAiCitizenTier || !solvent)) {
            return 0u;
        }
    }
    std::uint64_t planned_88 = 0u;
    // 1. Houses planned toward the next milestone (pioneer house build cost, capped to one batch
    // so jumping to Citizen tier does not build 7 Foresters at once).
    const std::uint32_t h_cnt = static_cast<std::uint32_t>(cc.houses.size());
    const AiProfile neutral{};
    const std::uint32_t target_h = city_target_houses(cc, tc, pl, neutral);
    if (target_h > h_cnt) {
        const std::uint32_t batch = std::min(target_h - h_cnt, kAiMaterialHouseLookahead);
        planned_88 += std::uint64_t{batch} * house_group_cost_88(tc.types, tc.cfg, 0u, good);
    }
    // 2. Houses passing the upgrade check (plus 1/4 lookahead of current houses) times next-tier
    // house upgrade cost, read directly from the house types.
    for (std::uint32_t g = 0u; g < kAiHouseUpgradeMaxTier; ++g) {
        const std::uint32_t lookahead = cc.houses_by_tier[g] / kAiWoodUpgradeLookaheadDiv;
        const std::uint32_t n = std::max(cc.upgrade_ready_by_tier[g], lookahead);
        if (n > 0u) {
            planned_88 += std::uint64_t{n} * house_group_cost_88(tc.types, tc.cfg, g + 1u, good);
        }
    }
    // 3. Unlocked tier services (including next-tier forced monuments) not yet built in this city.
    visit_unbuilt_stage_monuments(cc, tc, pl, [&](const BuildingType& pbt) {
        for (const CostEntry& ce : pbt.cost_goods) {
            if (ce.goods == good) {
                planned_88 += ce.amount_88;
            }
        }
    });
    std::uint64_t per_min_88 = (planned_88 + kAiBuildMaterialHorizonMin - 1u) /
                               kAiBuildMaterialHorizonMin;
    per_min_88 += city_input_use_88(cc, tc, good);
    if (good == kGoodsWood) {
        per_min_88 += kAiBaseWoodDemand88;
        if (cc.is_capital && cc.houses.size() >= kAiStarterHousesBase &&
            cc.stock_tons(kGoodsWood) < kAiWoodLowStockTons) {
            per_min_88 = std::max(per_min_88, kAiCapitalWoodFloor88);
        }
    }
    if (good == kGoodsTools) {
        per_min_88 = std::min<std::uint64_t>(per_min_88, kAiMaxToolsDemand88);
    }
    return static_cast<std::uint32_t>(
        std::min<std::uint64_t>(per_min_88, std::numeric_limits<std::uint32_t>::max()));
}

} // namespace

std::uint32_t ai_monument_material_floor_tons(const CityCensus& cc, const TickContext& tc,
                                              const Player& pl, GoodsId good) {
    if (cc.city == nullptr || cc.houses.empty() ||
        (good != kGoodsWood && good != kGoodsTools && good != kGoodsBricks &&
         good != kGoodsMarble)) {
        return 0u;
    }
    std::uint32_t need_t = 0u;
    auto take_costs = [&](const BuildingType& bt) {
        for (const CostEntry& ce : bt.cost_goods) {
            if (ce.goods == good) {
                need_t = std::max(need_t, ce.amount_88 / kTon);
            }
        }
    };
    visit_unbuilt_stage_monuments(cc, tc, pl, take_costs);
    if (cc.is_capital && cc.tier >= kAiMerchantTier &&
        cc.houses_by_tier[kAiAristocratTier] < kAiAristocratMaxHouses) {
        const BuildingType* abt = tc.types.find(TypeId{kTypeAristocratHouse});
        const std::uint32_t mask = cc.city->stage_mask | pl.flags;
        if (abt != nullptr && abt->construction.stage < kAiStageBits &&
            (mask & (std::uint32_t{1} << abt->construction.stage)) != 0u) {
            take_costs(*abt);
        }
    }
    return std::min(need_t, cc.city->stock.capacity / kTon);
}

std::uint32_t effective_demand_88(const CityCensus& cc, const TickContext& tc, const Player& pl,
                                  GoodsId good) {
    if (cc.city == nullptr) {
        return 0u;
    }
    if (good == kGoodsWood || good == kGoodsTools || good == kGoodsBricks ||
        good == kGoodsMarble || good == kGoodsRopes || good == kGoodsHerbs) {
        return ai_material_demand_88(cc, tc, pl, good);
    }
    const std::uint32_t mask = cc.city->stage_mask | pl.flags;
    // Steady-state resident Menge demand + downstream workshop consumption (e.g. Tailor using
    // Cloth). Avoids taking max() over city_demand_88, whose 4-second billing window extrapolates
    // single walker purchase bursts into 10x phantom demand spikes.
    std::uint64_t steady =
        std::uint64_t{ai_resident_demand_88(tc.types, tc.cfg, cc.pop_by_tier, mask, good)} +
        city_input_use_88(cc, tc, good);
    if (good == kGoodsCloth && cc.shipyards > 0u &&
        cc.stock_tons(kGoodsCloth) < kAiSmallTraderCloth) {
        steady += kAiShipyardClothDemand88;
    }
    if (steady > 0u) {
        return static_cast<std::uint32_t>(
            std::min<std::uint64_t>(steady, std::numeric_limits<std::uint32_t>::max()));
    }
    return city_demand_88(cc, tc, good);
}

std::vector<GoodsId> city_goods(const CityCensus& cc, const TickContext& tc) {
    // The current stage's needs; the next stage's too once the city is large enough to climb.
    std::uint32_t stage = cc.tier + (cc.houses.size() >= kAiNextStageMinHouses ? 1u : 0u);
    if (tc.ai_improved && cc.tier >= kAiMerchantTier &&
        cc.pop_by_tier[kAiMerchantTier] >= kAiAristocratPrepMerchants) {
        stage = std::max(stage, kAiAristocratTier);
    }
    std::vector<GoodsId> goods =
        ai_stage_goods(tc.types, tc.cfg, stage, goods_priority(kAiNeedOrderTier));
    // What the services take (an inn's alcohol) is a need of the houses as well.
    for (const GoodsId g : ai_service_inputs(tc.types, tc.cfg, stage)) {
        if (std::find(goods.begin(), goods.end(), g) == goods.end()) {
            goods.push_back(g);
        }
    }
    if (tc.ai_improved) {
        auto ensure = [&](GoodsId g) {
            if (std::find(goods.begin(), goods.end(), g) == goods.end()) {
                goods.push_back(g);
            }
        };
        // Wood, tools, bricks, marble (plus ropes for shipyards & herbs for clinics) are planned
        // through the same demand model once P6 is retired.
        ensure(kGoodsWood);
        if (cc.tier >= kAiSettlerTier || cc.houses.size() >= kAiStarterHousesBase) {
            ensure(kGoodsBricks);
            ensure(kGoodsTools);
        }
        if (cc.shipyards > 0u || cc.tier >= kAiSettlerTier) {
            ensure(kGoodsRopes);
        }
        if (cc.tier >= kAiCitizenTier) {
            ensure(kGoodsMarble);
        }
        if (cc.doctors > 0u) {
            ensure(kGoodsHerbs);
        }
    }
    return goods;
}

std::vector<GoodsId> empire_supply_goods(const std::vector<CityCensus>& cities,
                                         const TickContext& tc) {
    std::vector<GoodsId> goods;
    auto add = [&](GoodsId g) {
        if (g != 0u && std::find(goods.begin(), goods.end(), g) == goods.end()) {
            goods.push_back(g);
        }
    };
    const AiChainUsable any_bt = [](const BuildingType&) { return true; };
    for (const CityCensus& cc : cities) {
        if (cc.city == nullptr) {
            continue;
        }
        for (const GoodsId g : city_goods(cc, tc)) {
            add(g);
            for (const AiChainLink& link : ai_production_chain(tc.types, g, any_bt)) {
                if (link.good != g && link.rate_88 > 0u) {
                    add(link.good);
                }
            }
        }
    }
    add(kGoodsWood);
    add(kGoodsTools);
    add(kGoodsBricks);
    add(kGoodsMarble);
    return goods;
}

AiChainUsable usable_on(const TickContext& tc, const SerialWorld& sw, const Player& pl,
                        const Island& isl) {
    return [&tc, &sw, &pl, &isl](const BuildingType& bt) {
        return can_ai_build_type(tc, sw, pl, bt) && crops_grow(isl, tc.types, bt) &&
               resource_available_on(isl, tc, bt, std::nullopt);
    };
}

namespace {

/// Where and how a link's building is placed.
struct LinkSite {
    PlaceZone zone;
    TileXY target;
};

/// The food of a stage: the first need of its houses.
GoodsId stage_food(const TickContext& tc, std::uint32_t tier) {
    const auto groups = tc.types.house_groups();
    if (groups.empty()) {
        return 0u;
    }
    const auto& needs = groups[std::min<std::size_t>(tier, groups.size() - 1u)].needs;
    return needs.empty() ? GoodsId{0} : needs[0].ware;
}

LinkSite link_site(const CityCensus& cc, const TickContext& tc, const BuildingType& bt) {
    const TileXY harbour = cc.kontor != nullptr ? TileXY{cc.kontor->x, cc.kontor->y} : cc.hub;
    // Separate workshops from the residential district (aim at the harbour or furthest industrial
    // market). Redirect farms to an outer market only once 3+ markets exist so early Sheep/Small
    // Farms spread across all open meadows instead of cramming onto the cramped Kontor coast.
    TileXY workshop_hub = harbour;
    TileXY farm_hub = cc.hub;
    if (tc.ai_improved && cc.is_capital && cc.town_plan.valid()) {
        std::int32_t best_d =
            std::max(std::abs(harbour.x - cc.town_plan.civic_center.x),
                     std::abs(harbour.y - cc.town_plan.civic_center.y));
        std::size_t served_markets = 0u;
        for (const Building* m : cc.markets) {
            const BuildingType* mt = tc.types.find(m->type);
            if (mt == nullptr || cc.island == nullptr) {
                continue;
            }
            const auto [mw, mh] = footprint(*mt, m->rotation);
            // A market used only to raise the storage limit is a poor industrial anchor.
            if (!footprint_touches_road(*cc.island, tc.types, m->x, m->y, mw, mh)) {
                continue;
            }
            ++served_markets;
            const std::int32_t md =
                std::max(std::abs(m->x - cc.town_plan.civic_center.x),
                         std::abs(m->y - cc.town_plan.civic_center.y));
            if (md > best_d) {
                best_d = md;
                workshop_hub = TileXY{m->x, m->y};
            }
        }
        if (served_markets >= kAiFarmOuterMarketMin) {
            farm_hub = workshop_hub;
        }
    }
    switch (bt.cls) {
    case RuntimeClass::Mine:
        return {PlaceZone::Mine, cc.hub};
    case RuntimeClass::Quarry:
        return {PlaceZone::Quarry, cc.hub};
    case RuntimeClass::Whaler:
        return {PlaceZone::Coast, harbour};
    case RuntimeClass::Farm:
    case RuntimeClass::SmallFarm:
    case RuntimeClass::FurTrapper:
    case RuntimeClass::Hunter:
        if (bt.prod.prodtype == kAiFisherProdtype) {
            return {PlaceZone::Coast, harbour};
        }
        if (works_a_quarry(tc.types, bt)) {
            return {PlaceZone::Workshop, mason_target_for(cc, tc, bt)};
        }
        return {PlaceZone::Farm, tc.ai_improved ? farm_hub : cc.hub};
    default:
        return {PlaceZone::Workshop, tc.ai_improved ? workshop_hub : cc.hub};
    }
}

} // namespace

bool run_need_services(const CityCensus& cc, const TickContext& tc, const SerialWorld& sw,
                       const Player& pl, std::int64_t gold_res, std::uint32_t wood_res,
                       std::uint32_t tools_res, std::vector<Command>& out, AiTraceSink* trace) {
    if (cc.island == nullptr || cc.city == nullptr || cc.houses.size() < kAiServiceMinHouses) {
        return false;
    }
    // The services of the city's current tier, any lower tier that still has houses waiting to
    // climb (e.g. Pioneer houses needing a Chapel inside a Citizen city), and the mandatory
    // services of the next tier once large enough to climb.
    std::vector<GoodsId> services = ai_stage_services(tc.types, tc.cfg, cc.tier, false);
    auto append_unique = [&](const std::vector<GoodsId>& more) {
        for (const GoodsId s : more) {
            if (std::find(services.begin(), services.end(), s) == services.end()) {
                services.push_back(s);
            }
        }
    };
    for (std::uint32_t g = 0u; g < cc.tier && g < kAiHouseTiers; ++g) {
        if (cc.houses_by_tier[g] > 0u) {
            append_unique(ai_stage_services(tc.types, tc.cfg, g, false));
        }
    }
    if (cc.houses.size() >= kAiNextStageMinHouses) {
        append_unique(ai_stage_services(tc.types, tc.cfg, cc.tier + 1u, true));
    }
    if (tc.ai_improved && cc.tier >= kAiMerchantTier &&
        cc.pop_by_tier[kAiMerchantTier] >= kAiAristocratPrepMerchants) {
        append_unique(ai_stage_services(tc.types, tc.cfg, kAiAristocratTier, false));
    }
    for (const GoodsId service : services) {
        std::vector<TypeId> providers;
        for (const TypeId id : ai_service_providers(tc.types, service)) {
            const BuildingType* bt = tc.types.find(id);
            if (bt != nullptr && can_ai_build_type(tc, sw, pl, *bt)) {
                providers.push_back(id);
            }
        }
        if (providers.empty()) {
            continue;
        }
        const BuildingType* bt = tc.types.find(providers[0]);
        const auto reach = static_cast<std::int32_t>(
            bt->action_radius != 0u ? bt->action_radius : kAiServiceDefaultReach);
        std::uint32_t existing = 0u;
        for (const Building* sb : cc.service_buildings) {
            const BuildingType* sbt = tc.types.find(sb->type);
            if (sbt != nullptr &&
                (contains(sbt->output_goods, service) ||
                 (service == 0x50u &&
                  (sbt->id.v == kAiUpgradeRewriteSchoolId || sbt->id.v == kTypeUniversity)))) {
                ++existing;
            }
        }
        // Cap unique grand civic monuments (Church, University, Bathhouse, Theater) to 1 per
        // normal city so only truly island-spanning 80+-house cities justify a second Church.
        const bool unique_monument = providers[0].v == kTypeChurch ||
                                     providers[0].v == kTypeUniversity ||
                                     providers[0].v == kTypeBathhouse ||
                                     providers[0].v == kTypeTheater;
        if (unique_monument && existing >= 1u && cc.houses.size() < kAiMonumentSingleMaxHouses) {
            continue;
        }
        // Defer expensive monuments (Church, University, Bathhouse, Theatre) while a small town
        // still lacks basic Wood or Food capacity so civic upkeep never starves core farms.
        if (tc.ai_improved && bt->cost_gold >= kAiMonumentGoldThreshold &&
            cc.houses.size() < 28u &&
            (cc.foresters == 0u ||
             (cc.stock_tons(kGoodsFood) < 6u &&
              city_supply(cc, tc, kGoodsFood).available_88 == 0u))) {
            continue;
        }
        const UncoveredResult unc = find_uncovered_houses_for_type(
            cc, tc, providers[0].v, providers.size() > 1u ? providers[1].v : 0u, reach);
        const std::uint32_t second_min =
            bt->cost_gold >= kAiMonumentGoldThreshold ? kAiMonumentSecondMinUncovered
                                                      : kAiServiceSecondMinUncovered;
        const std::uint32_t min_unc = existing == 0u ? 1u : second_min;
        if (unc.uncovered_count < min_unc) {
            continue;
        }
        if (try_build_one(cc, tc, sw, pl, providers[0].v, unc.centroid, PlaceZone::PublicCenter,
                          gold_res, wood_res, tools_res, "p6i_service", out, trace, &unc, min_unc)) {
            return true;
        }
    }
    return false;
}

bool run_need_chains(const CityCensus& cc, const TickContext& tc, const SerialWorld& sw,
                     const Player& pl, const std::vector<CityCensus>& all_cities,
                     std::int64_t gold_res, std::uint32_t wood_res, std::uint32_t tools_res,
                     std::uint32_t bricks_res, std::vector<Command>& out, AiTraceSink* trace) {
    if (cc.island == nullptr || cc.city == nullptr ||
        (cc.houses.empty() && !tc.ai_improved)) {
        return false;
    }
    const std::vector<GoodsId> goods = city_goods(cc, tc);
    // On an owned city's island, mines require an ore already discovered by a scout, and quarries
    // require mountain terrain (Phase C.3).
    const AiChainUsable usable = [&tc, &sw, &pl, &cc](const BuildingType& bt) {
        return can_ai_build_type(tc, sw, pl, bt) && crops_grow(*cc.island, tc.types, bt) &&
               resource_available_on(*cc.island, tc, bt, pl.index);
    };
    // Phase C.4: an upstream input is externally supplied if held in stock here or produced/held
    // by another owned city in the empire (unlocks Dye Works, Goldsmith, Tailor, Toolmaker on the
    // capital from colony imports).
    const AiChainExternal external = [&cc, &tc, &all_cities](GoodsId in_g) {
        if (cc.stock_tons(in_g) > 0u) {
            return true;
        }
        for (const CityCensus& other : all_cities) {
            if (other.ref == cc.ref || other.city == nullptr) {
                continue;
            }
            if (city_supply(other, tc, in_g).buildings > 0u ||
                other.stock_tons(in_g) >= kAiColonyExportMinTons) {
                return true;
            }
        }
        return false;
    };
    const GoodsId food = stage_food(tc, cc.tier);
    for (const GoodsId good : goods) {
        // A city needs a good while its store of it is less than half full (as the debt ladder
        // reads it) and its own buildings make less than its inhabitants ask for. Food must fill
        // the households well enough for the next stage: the store three quarters full and a
        // margin over the demand (AI-ECO-1).
        const bool is_food = good == food;
        const std::uint32_t mon_floor =
            tc.ai_improved ? ai_monument_material_floor_tons(cc, tc, pl, good) : 0u;
        if (pause_store_at_least(cc, good, is_food ? kAiSurplusQuarters : kAiNeedQuarters) &&
            cc.stock_tons(good) >= mon_floor) {
            continue;
        }
        std::uint32_t demand = effective_demand_88(cc, tc, pl, good);
        if (demand == 0u) {
            continue;
        }
        if (is_food) {
            demand = static_cast<std::uint32_t>(std::uint64_t{demand} * kAiFoodMarginPercent /
                                                kAiPercent);
        }
        if ((is_food || good == kGoodsCloth) && cc.stock_tons(good) < kAiStockCrisisTons) {
            const auto crisis = static_cast<std::uint32_t>(
                std::uint64_t{demand} * kAiStockCrisisMarginPercent / kAiPercent);
            demand = std::max(demand, crisis);
        }
        const CitySupply have = city_supply(cc, tc, good);
        const std::vector<AiChainLink> chain =
            ai_production_chain(tc.types, good, usable, external);
        if (chain.empty()) {
            continue;
        }
        // Subtract output already provided by OTHER producer types with DIFFERENT inputs (e.g.
        // Hunters/SmallFarms making Food vs Bakery using Flour) so Bakery/Mill/Grain chains size
        // to the remaining gap, while producers sharing the same upstream input (e.g. Weaver 1001
        // and Weaving Mill 1005 both consuming Wool) still count toward scaling Sheep Farms!
        const BuildingType* head_bt = tc.types.find(chain[0].type);
        std::uint64_t other_rate_88 = 0u;
        std::uint64_t hunt_shortfall = 0u;
        bool uses_chain_head = false;
        for (const Building* b : cc.prod_buildings) {
            if (b->type == chain[0].type) {
                uses_chain_head = true;
                continue;
            }
            const BuildingType* pbt = tc.types.find(b->type);
            std::size_t line = 0u;
            if (pbt != nullptr && makes(*pbt, good, line)) {
                const bool shares_input =
                    head_bt != nullptr && !head_bt->input_goods.empty() &&
                    std::any_of(pbt->input_goods.begin(), pbt->input_goods.end(), [&](GoodsId g) {
                        return contains(head_bt->input_goods, g);
                    });
                if (shares_input) {
                    uses_chain_head = true;
                } else if (pbt->cls == RuntimeClass::Hunter) {
                    // A marginal wood should not prevent a bakery. Keep the nominal capacity
                    // when the chain itself calls for hunters so we don't flood it with lodges.
                    CitySupply hunter;
                    observe_supply(hunter, cc, tc, *b, *pbt, line, good,
                                   producer_line_rate(*pbt, line));
                    other_rate_88 += hunter.available_88;
                    hunt_shortfall += hunter.rate_88 - hunter.available_88;
                } else {
                    other_rate_88 += producer_line_rate(*pbt, line);
                }
            }
        }
        if (other_rate_88 >= demand) {
            continue;
        }
        const auto chain_demand = static_cast<std::uint32_t>(demand - other_rate_88);
        if (have.buildings > 0u && have.rate_88 >= demand + hunt_shortfall &&
            (chain.size() <= 1u || !uses_chain_head)) {
            continue;
        }
        // Never apply an upgrade/monument material hold against the producer of that material
        // itself, or against a starving consumer good (< 4t in warehouse).
        const bool is_mat = (good == kGoodsWood || good == kGoodsTools || good == kGoodsBricks ||
                             good == kGoodsMarble);
        const bool starving = !is_mat && cc.stock_tons(good) < kAiStarvationBypassTons;
        const bool bricks_bootstrap = good == kGoodsBricks && cc.stonemasons == 0u;
        const bool marble_bootstrap =
            good == kGoodsMarble && city_supply(cc, tc, kGoodsMarble).buildings == 0u;
        const std::uint32_t eff_wood_res =
            (good == kGoodsWood || starving || bricks_bootstrap || marble_bootstrap) ? 0u
                                                                                     : wood_res;
        const std::uint32_t eff_tools_res =
            (good == kGoodsTools || starving || bricks_bootstrap || marble_bootstrap) ? 0u
                                                                                      : tools_res;
        const std::uint32_t eff_bricks_res = (is_mat || starving) ? 0u : bricks_res;
        const std::vector<std::uint32_t> counts = ai_chain_counts(chain, chain_demand);
        std::vector<std::uint64_t> link_need(chain.size(), 0u);
        for (std::size_t k = 0; k < chain.size(); ++k) {
            const AiChainLink& l = chain[k];
            if (l.parent < 0 || static_cast<std::size_t>(l.parent) >= k) {
                link_need[k] = chain_demand;
            } else {
                const std::size_t p = static_cast<std::size_t>(l.parent);
                const AiChainLink& plink = chain[p];
                if (plink.rate_88 == 0u) {
                    link_need[k] = std::uint64_t{counts[p]} * l.parent_use_88;
                } else {
                    const std::uint64_t cap = std::uint64_t{counts[p]} * plink.rate_88;
                    const std::uint64_t flow = std::min(link_need[p], cap);
                    link_need[k] = (flow * l.parent_use_88 + plink.rate_88 - 1u) / plink.rate_88;
                }
            }
        }
        // The raw material first: a link is built once everything below it stands.
        // At k == 0, `s.rate_88` includes OTHER producer types of `good` (e.g. Hunters/SmallFarms
        // for Food, old Weavers for Cloth), so compare against total `demand` (not `chain_demand`
        // which already subtracted `other_rate_88`, or Bakeries/Weaving Mills/Breweries never build!).
        for (std::size_t k = chain.size(); k-- > 0;) {
            const AiChainLink& link = chain[k];
            const CitySupply s = city_supply(cc, tc, link.good);
            const std::uint64_t target_rate = (k == 0u) ? demand + hunt_shortfall : link_need[k];
            const bool short_of = link.rate_88 == 0u
                                      ? s.buildings < counts[k]
                                      : (s.buildings == 0u || s.rate_88 < target_rate);
            if (!short_of) {
                continue;
            }
            const BuildingType* bt = tc.types.find(link.type);
            if (bt == nullptr) {
                break;
            }
            // Cap Whalers to at most 2 per city so coastal docks never stack idle whaling boats.
            if (bt->cls == RuntimeClass::Whaler && cc.whalers >= 2u) {
                continue;
            }
            if (eff_bricks_res > 0u) {
                std::uint32_t brick_cost = 0u;
                for (const CostEntry& ce : bt->cost_goods) {
                    if (ce.goods == kGoodsBricks) {
                        brick_cost += ce.amount_88 / kTon;
                    }
                }
                if (brick_cost > 0u && cc.stock_tons(kGoodsBricks) < eff_bricks_res + brick_cost) {
                    break; // defer brick-costing non-material build while upgrades/monument wait
                }
            }
            const LinkSite site = link_site(cc, tc, *bt);
            if (try_build_one(cc, tc, sw, pl, link.type.v, site.target, site.zone, gold_res,
                              eff_wood_res, eff_tools_res, "p6i_chain", out, trace)) {
                return true;
            }
            // A full pasture must not strand the first weaver while wool accumulates.
            if (tc.ai_improved && k > 0u && link.good == kGoodsWool &&
                cc.weavers == 0u && s.buildings > 0u && cc.stock_tons(kGoodsWool) > 0u) {
                continue;
            }
            break; // this chain waits for its missing link; try the next good
        }
    }
    return false;
}

void CityCensus::plan_build(const BuildingType& type, std::uint32_t count) {
    for (const CostEntry& ce : type.cost_goods) {
        const auto cost = std::uint64_t{ce.amount_88} * count;
        auto it = std::find_if(project_cost_88.begin(), project_cost_88.end(),
                               [&](const auto& pair) { return pair.first == ce.goods; });
        if (it == project_cost_88.end()) {
            project_cost_88.emplace_back(ce.goods, cost);
        } else {
            it->second += cost;
        }
    }
}

std::uint32_t CityCensus::project_tons(GoodsId good) const {
    for (const auto& [g, cost] : project_cost_88) {
        if (g == good) {
            return static_cast<std::uint32_t>(std::min<std::uint64_t>(
                cost / kTon + (cost % kTon != 0u), UINT32_MAX));
        }
    }
    return 0u;
}

std::uint32_t colony_material_shortfall(const CityCensus& cc, const TickContext& tc,
                                       const Player& pl, GoodsId good) {
    if (!tc.ai_improved || pl.free_build || tc.rules.free_build_cheat || !cc.city ||
        cc.is_capital || good >= cc.city->stock.stock.size()) {
        return 0u;
    }
    for (const auto& [g, cost] : cc.project_cost_88) {
        if (g == good) {
            const auto stock = cc.city->stock.stock[g];
            if (cost <= stock) {
                return 0u;
            }
            const auto missing = cost - stock;
            return static_cast<std::uint32_t>(std::min<std::uint64_t>(
                missing / kTon + (missing % kTon != 0u), UINT32_MAX));
        }
    }
    return 0u;
}

bool needs_bulk_import(const CityCensus& cc, const TickContext& tc, const Player& pl,
                       GoodsId good, std::uint32_t demand) {
    if (!tc.ai_improved || !cc.is_capital || cc.tier < kAiCitizenTier ||
        !cc.kontor || !cc.owned_flat || cc.free_flat >= kAiMarketExpandFreeFlat ||
        pl.money < kAiFirstColonyMinGold || !demand ||
        (good != kGoodsFood && good != kGoodsCloth && good != kGoodsAlcohol) ||
        store_at_least(cc, good, kAiNeedQuarters)) {
        return false;
    }
    // A blocked pickup is a repair job, not justification for opening a duplicate chain.
    const auto have = city_supply(cc, tc, good);
    return have.blocked == 0u && have.rate_88 < demand;
}

namespace {
// The freight planner and construction waterfall use exactly the same order of candidate
// projects. A callback can inspect the next viable stage without issuing a build command.
template <typename Consider>
bool visit_colony_projects(const CityCensus& cc, const TickContext& tc, const SerialWorld& sw,
                           const Player& pl, const std::vector<CityCensus>& all_cities,
                           Consider consider) {
    if (cc.island == nullptr || cc.city == nullptr || all_cities.size() < kAiSupplyRouteStops) {
        return false;
    }
    const AiChainUsable local_usable = [&tc, &sw, &pl, &cc](const BuildingType& bt) {
        return can_ai_build_type(tc, sw, pl, bt) && crops_grow(*cc.island, tc.types, bt) &&
               resource_available_on(*cc.island, tc, bt, pl.index);
    };
    const AiChainUsable any_buildable = [&tc, &sw, &pl](const BuildingType& bt) {
        return can_ai_build_type(tc, sw, pl, bt);
    };
    // Gather export demand from all OTHER cities for goods they cannot fully make locally, plus
    // missing raw/intermediate inputs of split-island chains (SilkRaw, Indigo, Iron, Gold, Gems,
    // Pelts, Blubber) and strategic Bricks/Marble/Tools when needed elsewhere.
    struct ExportGoal {
        GoodsId good = 0u;
        std::uint64_t demand_88 = 0u;
        bool proven = false;
    };
    std::vector<ExportGoal> goals;
    auto add_goal = [&](GoodsId g, std::uint64_t dem, bool bulk = false, bool proven = false) {
        if (g == 0u || g == kGoodsWood || g == kGoodsLeather ||
            (!bulk && (g == kGoodsFood || g == kGoodsCloth)) ||
            g == kGoodsRopes || g == kGoodsHerbs || dem == 0u) {
            return;
        }
        for (ExportGoal& eg : goals) {
            if (eg.good == g) {
                eg.demand_88 += dem;
                eg.proven |= proven;
                return;
            }
        }
        goals.push_back(ExportGoal{g, dem, proven});
    };
    for (const CityCensus& other : all_cities) {
        if (other.ref == cc.ref || !other.city || !other.island || other.houses.empty()) {
            continue;
        }
        const AiChainUsable other_usable = [&tc, &sw, &pl, &other](const BuildingType& bt) {
            return can_ai_build_type(tc, sw, pl, bt) && crops_grow(*other.island, tc.types, bt) &&
                   resource_available_on(*other.island, tc, bt, pl.index);
        };
        for (const GoodsId g : city_goods(other, tc)) {
            const std::uint32_t dem = effective_demand_88(other, tc, pl, g);
            if (dem == 0u) {
                continue;
            }
            const CitySupply o_have = city_supply(other, tc, g);
            const bool o_can_make = !ai_production_chain(tc.types, g, other_usable).empty();
            const bool bulk = needs_bulk_import(other, tc, pl, g, dem);
            if (o_can_make && !bulk) {
                continue;
            }
            if (!ai_production_chain(tc.types, g, local_usable).empty()) {
                const bool proven = cc.kontor && sustained_import(other, tc, g, cc.kontor->id);
                if (bulk && !proven) {
                    // Pick just one pilot port, preferring a working supplier. City order is
                    // canonical after the capital swap. Do not copy the same chain everywhere.
                    const CityCensus* candidate = nullptr;
                    for (const CityCensus& c : all_cities) {
                        if (!c.kontor || c.is_capital || !c.houses.empty() || !c.island) {
                            continue;
                        }
                        if (city_supply(c, tc, g).buildings) {
                            candidate = &c;
                            break;
                        }
                        if (!candidate && !ai_production_chain(
                                tc.types, g, usable_on(tc, sw, pl, *c.island)).empty()) {
                            candidate = &c;
                        }
                    }
                    if (!candidate || candidate->ref != cc.ref) {
                        continue;
                    }
                }
                const std::uint64_t raw_gap =
                    o_have.available_88 < dem ? (dem - o_have.available_88) : kAiSupplyMinDemand88;
                const std::uint64_t gap =
                    other.stock_tons(g) < kAiStockCrisisTons
                        ? std::max<std::uint64_t>(
                              raw_gap * kAiStockCrisisMarginPercent / kAiPercent,
                              kAiSupplyMinDemand88 * 2u)
                        : raw_gap;
                add_goal(g, std::max<std::uint64_t>(gap, kAiSupplyMinDemand88), bulk, proven);
                continue;
            }
            // Split-island chain: check if this colony can produce any raw/intermediate input of `g`
            // that `other` cannot produce locally (e.g. SilkRaw, Indigo, Gold, Gems, Iron, Pelts).
            const std::vector<AiChainLink> full = ai_production_chain(tc.types, g, any_buildable);
            for (const AiChainLink& link : full) {
                if (link.good == g || link.rate_88 == 0u) {
                    continue;
                }
                if (ai_production_chain(tc.types, link.good, other_usable).empty() &&
                    !ai_production_chain(tc.types, link.good, local_usable).empty()) {
                    add_goal(link.good, std::max<std::uint64_t>(dem, kAiSupplyMinDemand88));
                }
            }
        }
        // Direct raw/intermediate inputs consumed by existing workshops on `other` (e.g. Raw
        // Tobacco for capital Tobacco Factories, SilkRaw/Indigo for Dye Works, SaltOre for Salt
        // Works) that `other` cannot produce locally: scale colony extraction to feed them!
        std::vector<GoodsId> seen_in;
        for (const Building* b : other.prod_buildings) {
            const BuildingType* bt = tc.types.find(b->type);
            if (bt == nullptr) {
                continue;
            }
            for (const GoodsId in_g : bt->input_goods) {
                if (in_g == 0u || std::find(seen_in.begin(), seen_in.end(), in_g) != seen_in.end()) {
                    continue;
                }
                seen_in.push_back(in_g);
                if (!ai_production_chain(tc.types, in_g, other_usable).empty() ||
                    ai_production_chain(tc.types, in_g, local_usable).empty()) {
                    continue;
                }
                const std::uint64_t use = city_input_use_88(other, tc, in_g);
                if (use > 0u) {
                    const bool proven =
                        cc.kontor && sustained_import(other, tc, in_g, cc.kontor->id);
                    const std::uint64_t eff_use =
                        other.stock_tons(in_g) < kAiStockCrisisTons
                            ? (use * kAiStockCrisisMarginPercent / kAiPercent)
                            : use;
                    add_goal(in_g, std::max<std::uint64_t>(eff_use, kAiSupplyMinDemand88), false,
                             proven);
                }
            }
        }
    }
    for (const ExportGoal& goal : goals) {
        if (store_at_least(cc, goal.good, kAiSurplusQuarters)) {
            continue;
        }
        const auto demand = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(goal.demand_88, std::numeric_limits<std::uint32_t>::max()));
        const std::vector<AiChainLink> chain =
            ai_production_chain(tc.types, goal.good, local_usable);
        if (chain.empty()) {
            continue;
        }
        const std::vector<std::uint32_t> counts = ai_chain_counts(chain, demand);
        std::vector<std::uint64_t> link_need(chain.size(), 0u);
        for (std::size_t k = 0; k < chain.size(); ++k) {
            const AiChainLink& l = chain[k];
            if (l.parent < 0 || static_cast<std::size_t>(l.parent) >= k) {
                link_need[k] = demand;
            } else {
                const std::size_t p = static_cast<std::size_t>(l.parent);
                const AiChainLink& plink = chain[p];
                if (plink.rate_88 == 0u) {
                    link_need[k] = std::uint64_t{counts[p]} * l.parent_use_88;
                } else {
                    const std::uint64_t cap = std::uint64_t{counts[p]} * plink.rate_88;
                    const std::uint64_t flow = std::min(link_need[p], cap);
                    link_need[k] = (flow * l.parent_use_88 + plink.rate_88 - 1u) / plink.rate_88;
                }
            }
        }
        for (std::size_t k = chain.size(); k-- > 0;) {
            const AiChainLink& link = chain[k];
            const CitySupply s = city_supply(cc, tc, link.good);
            const bool can_scale = goal.proven && ai_debt_step(pl.money) == AiDebtStep::None &&
                                   pl.money >= kAiColonyExpeditionMinGold && s.blocked == 0u &&
                                   !store_at_least(cc, link.good, kAiNeedQuarters);
            const auto limit = can_scale ? kAiProvenColonyMaxPerLink : kAiColonyMaxPerLink;
            const std::uint32_t capped = std::min(counts[k], limit);
            const bool short_of = s.buildings < capped &&
                                  (link.rate_88 == 0u || s.buildings == 0u ||
                                   s.rate_88 < link_need[k]);
            if (!short_of) {
                continue;
            }
            const BuildingType* bt = tc.types.find(link.type);
            if (bt == nullptr) {
                break;
            }
            // Cap Whalers to at most 2 per city so coastal docks never stack idle whaling boats.
            if (bt->cls == RuntimeClass::Whaler && cc.whalers >= 2u) {
                continue;
            }
            if (consider(*bt, capped - s.buildings, chain.front().type)) {
                return true;
            }
            break;
        }
    }
    return false;
}

} // namespace

void prepare_colony_projects(std::vector<CityCensus>& cities, const TickContext& tc,
                             const SerialWorld& sw, const Player& pl, AiMemoryTurn& memory) {
    for (CityCensus& cc : cities) {
        cc.project_cost_88.clear();
        if (!cc.kontor || cc.is_capital || !cc.houses.empty() || !cc.city || !cc.island) {
            continue;
        }
        std::int64_t gold = 0;
        std::int64_t upkeep = 0;
        auto fund = [&](const BuildingType& bt, std::uint32_t n) {
            const auto price = std::int64_t{bt.cost_gold} * n;
            const auto cost = std::int64_t{working_cost(bt)} * n;
            const bool solvent_ascent =
                ai_debt_step(pl.money) == AiDebtStep::None &&
                pl.money >= kAiAusterityWeighGold + gold + price;
            if (gold + price > pl.money ||
                (!memory.fits(gold + price, upkeep + cost) && !solvent_ascent)) {
                return false;
            }
            gold += price;
            upkeep += cost;
            cc.plan_build(bt, n);
            return true;
        };
        auto support = [&](std::uint32_t type) {
            if (const auto* bt = tc.types.find(TypeId{type});
                bt && can_ai_build_type(tc, sw, pl, *bt)) {
                fund(*bt, 1u);
            }
        };
        if (!cc.foresters && cc.stock_tons(kGoodsWood) < kAiColonyWoodTargetTons) {
            support(kTypeForester);
        }
        const bool need_ore_mkt = colony_needs_ore_market(cc, tc, pl.index);
        const std::uint32_t mkt_cap =
            need_ore_mkt ? kAiColonyOreMaxMarkets : kAiColonyMaxMarkets;
        if (cc.markets.size() < kAiColonyBaseMarkets ||
            (cc.markets.size() < mkt_cap && (memory.has_build_lock(cc, tc.tick) || need_ore_mkt))) {
            support(kTypeMarket);
        }
        visit_colony_projects(cc, tc, sw, pl, cities,
            [&](const BuildingType& next, std::uint32_t count, TypeId finished) {
                const auto n = std::min(count, kAiColonyMaxPerLink);
                if (!fund(next, n) && (n == 1u || !fund(next, 1u))) {
                    return false;
                }
                if (finished != next.id && std::none_of(cc.prod_buildings.begin(),
                    cc.prod_buildings.end(), [&](const Building* b) { return b->type == finished; })) {
                    support(finished.v);
                }
                return true;
            });
    }
}

bool run_colony_export_chains(const CityCensus& cc, const TickContext& tc, const SerialWorld& sw,
                              const Player& pl, const std::vector<CityCensus>& all_cities,
                              std::int64_t gold_res, std::vector<Command>& out,
                              AiTraceSink* trace) {
    return visit_colony_projects(cc, tc, sw, pl, all_cities,
        [&](const BuildingType& bt, std::uint32_t, TypeId) {
            const LinkSite site = link_site(cc, tc, bt);
            return try_build_one(cc, tc, sw, pl, bt.id.v, site.target, site.zone, gold_res,
                                 0u, 0u, "p6i_colony_chain", out, trace);
        });
}

} // namespace anno::sim::ai_detail
