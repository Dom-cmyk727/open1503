// The supply routes between a computer player's own cities in the improved mode (AI-LOG-4): the
// pure planner of ai_supply.hpp and the AI pass that feeds it from the world and turns its choice
// into a freight route. The mode as in the original keeps its own routes (ai_fleet.cpp).
#include <algorithm>
#include <cstdlib>
#include <map>

#include <anno/sim/ai_needs.hpp>
#include <anno/sim/ai_supply.hpp>
#include <anno/sim/freight_receipts.hpp>
#include <anno/sim/production.hpp>
#include <anno/sim/transport.hpp>

#include "ai_internal.hpp"

namespace anno::sim {

std::uint32_t ai_supply_ships(std::uint32_t demand_88, std::uint32_t distance_tiles,
                              const AiSupplyShip& ship, std::uint32_t max_ships) {
    if (max_ships == 0u) {
        return 0u;
    }
    if (ship.capacity_88 == 0u || ship.tiles_per_minute_88 == 0u) {
        return 1u;
    }
    // Tons used over one round trip (8.8): demand a minute times the trip's minutes.
    const std::uint64_t trip_tons_88 = std::uint64_t{demand_88} * ai_detail::kAiLegsPerRoundTrip *
                                       distance_tiles * kTon / ship.tiles_per_minute_88;
    const std::uint64_t ships =
        trip_tons_88 / ship.capacity_88 + (trip_tons_88 % ship.capacity_88 != 0u ? 1u : 0u);
    return static_cast<std::uint32_t>(std::clamp<std::uint64_t>(ships, 1u, max_ships));
}

AiSupplyShip ai_supply_ship(const FigureType& type, std::size_t actual_holds) {
    if (!type.nav || type.capacity_88 < kTon) {
        return {0u, 0u, 0u};
    }
    const auto holds =
        static_cast<std::uint32_t>(std::min<std::size_t>(actual_holds, type.nav->hold_count_a));
    const auto speed = static_cast<std::uint32_t>(
        std::uint64_t{type.nav->speed_q32} *
            (ai_detail::kTicksPerMinute / ai_detail::kAiTicksPerStepperUnit) * kTon >>
        ai_detail::kAiQ32Bits);
    // Each transfer is rounded down in its own hold. Two half tons in separate holds do not fit
    // a one-ton freight action.
    return {std::uint64_t{holds} * (type.capacity_88 / kTon) * kTon, speed, holds};
}

namespace {

bool runs(std::span<const AiSupplyRoute> running, std::uint32_t from, std::uint32_t to,
          GoodsId good) {
    return std::any_of(running.begin(), running.end(), [&](const AiSupplyRoute& r) {
        return r.from == from && r.to == to && r.good == good;
    });
}

// A one-off order reserves this source's spare material until the shipment completes. Another
// outpost must use a different producer or wait for the remaining stock to be re-evaluated.
bool committed(std::span<const AiSupplyRoute> running, std::uint32_t source,
               const AiSupplyNeed& need) {
    return need.construction && std::any_of(running.begin(), running.end(), [&](const auto& r) {
               return r.from == source && r.good == need.good;
           });
}

bool need_met(std::span<const AiSupplyRoute> running, const AiSupplyNeed& need,
              const AiSupplyShip& ship, std::uint32_t distance, std::uint32_t max_ships) {
    std::uint32_t deficit = need.demand_88;
    std::uint32_t serving = 0u;
    std::uint32_t unspecified = 0u;
    for (const AiSupplyRoute& r : running) {
        if (r.to != need.city || r.good != need.good) {
            continue;
        }
        ++serving;
        if (need.construction || serving >= max_ships) {
            return true;
        }
        if (!r.rate_88) {
            ++unspecified;
        } else if (*r.rate_88 >= deficit) {
            return true;
        } else {
            deficit -= *r.rate_88;
        }
    }
    return unspecified >= ai_supply_ships(deficit, distance, ship, max_ships);
}

std::uint64_t hold_tons(const AiSupplyShip& ship) {
    return ship.holds == 0u ? 0u : ship.capacity_88 / ship.holds / kTon;
}

} // namespace

bool ai_pack_supply(const AiMultiSupplyRoute& plan, const AiSupplyShip& ship,
                    std::span<const AiSupplyCity> cities, std::span<const AiSupplyNeed> needs,
                    FreightStop& from, FreightStop& to) {
    const auto per_hold = hold_tons(ship);
    if (per_hold == 0u || plan.from >= cities.size() || plan.to >= cities.size()) {
        return false;
    }
    from.actions.clear();
    to.actions.clear();
    auto pack = [&](std::uint32_t source, std::uint32_t dest, std::span<const GoodsId> goods,
                    FreightStop& load, FreightStop& unload) {
        // Allocate whole holds in priority order, redistributing any a capped order cannot use.
        // Each pass either exhausts all holds or completes at least one good.
        struct Share {
            GoodsId good;
            std::uint64_t limit;
            std::uint64_t tons = 0;
        };
        std::vector<Share> shares;
        for (GoodsId good : goods) {
            std::uint32_t limit = UINT32_MAX;
            for (const auto& [g, stock] : cities[source].release_tons) {
                if (g == good) {
                    limit = stock;
                    break;
                }
            }
            for (const auto& n : needs) {
                if (n.city == dest && n.good == good) {
                    limit = std::min(limit, n.limit_tons);
                    break;
                }
            }
            if (limit != 0u) {
                shares.push_back({good, limit});
            }
        }
        std::uint64_t left = ship.holds;
        while (left != 0u) {
            const auto open = static_cast<std::uint64_t>(std::count_if(
                shares.begin(), shares.end(), [](const Share& s) { return s.tons < s.limit; }));
            if (open == 0u) {
                break;
            }
            const auto each = left / open;
            auto extra = left % open;
            for (Share& s : shares) {
                if (s.tons >= s.limit) {
                    continue;
                }
                const auto slots = each + (extra != 0u ? 1u : 0u);
                if (extra != 0u) {
                    --extra;
                }
                const auto added = std::min(s.limit - s.tons, slots * per_hold);
                s.tons += added;
                left -= (added + per_hold - 1u) / per_hold;
            }
        }
        for (const Share& s : shares) {
            if (s.tons != 0u) {
                load.actions.push_back({FreightDirection::LoadTarget, s.good, s.tons});
                unload.actions.push_back({FreightDirection::UnloadAmount, s.good, s.tons});
            }
        }
    };
    pack(plan.from, plan.to, plan.forward, from, to);
    const auto fwd = from.actions.size();
    pack(plan.to, plan.from, plan.backhaul, to, from);
    // At the first stop the backhaul must be unloaded before the outward leg can use the holds.
    std::rotate(from.actions.begin(), from.actions.begin() + static_cast<std::ptrdiff_t>(fwd),
                from.actions.end());
    return !from.actions.empty();
}

void ai_record_supply(std::vector<AiSupplyRoute>& running, const AiSupplyShip& ship,
                      std::uint32_t from, std::uint32_t to, const FreightStop& origin,
                      const FreightStop& destination) {
    const auto per_hold = hold_tons(ship);
    if (per_hold == 0u) {
        return;
    }
    const auto distance_88 = static_cast<std::uint64_t>(
        std::abs(std::int64_t{origin.dock_x_q8} - destination.dock_x_q8) +
        std::abs(std::int64_t{origin.dock_y_q8} - destination.dock_y_q8));
    auto record = [&](std::uint32_t src, std::uint32_t dst, const FreightStop& load,
                      const FreightStop& unload) {
        // The freight command normalises duplicate actions into the first entry plus zeroes.
        // A load without a matching unload occupies holds but supplies nothing.
        std::map<GoodsId, std::uint64_t> deliveries;
        for (const FreightAction& a : unload.actions) {
            if (a.direction == FreightDirection::UnloadAmount && a.tons > 0u) {
                deliveries.emplace(a.goods, a.tons);
            }
        }
        std::uint64_t free = ship.holds;
        for (const FreightAction& a : load.actions) {
            if (a.direction != FreightDirection::LoadTarget || a.tons == 0u || free == 0u) {
                continue;
            }
            const auto loaded = std::min(a.tons, free * per_hold);
            free -= (loaded + per_hold - 1u) / per_hold;
            const auto it = deliveries.find(a.goods);
            if (it == deliveries.end()) {
                continue;
            }
            const auto tons = std::min({loaded, it->second, std::uint64_t{UINT32_MAX} / kTon});
            deliveries.erase(it);
            AiSupplyRoute service{src, dst, a.goods};
            if (distance_88 != 0u && ship.tiles_per_minute_88 != 0u) {
                const auto rate = tons * kTon * ship.tiles_per_minute_88 /
                                  (distance_88 * ai_detail::kAiLegsPerRoundTrip);
                service.rate_88 =
                    static_cast<std::uint32_t>(std::min<std::uint64_t>(UINT32_MAX, rate));
            }
            running.push_back(service);
        }
    };
    record(from, to, origin, destination);
    record(to, from, destination, origin);
}

std::optional<AiSupplyRoute> ai_next_supply_route(std::span<const AiSupplyCity> cities,
                                                  std::span<const AiSupplyNeed> needs,
                                                  std::span<const AiSupplyRoute> running,
                                                  const AiSupplyShip& ship,
                                                  std::uint32_t max_ships) {
    auto serve = [&](const AiSupplyNeed& need) -> std::optional<AiSupplyRoute> {
        if (need.city >= cities.size() || need.limit_tons == 0u || hold_tons(ship) == 0u) {
            return std::nullopt;
        }
        const AiSupplyCity& to = cities[need.city];
        std::optional<std::uint32_t> best;
        std::uint32_t best_dist = 0;
        for (std::uint32_t k = 0; k < cities.size(); ++k) {
            const AiSupplyCity& from = cities[k];
            if (k == need.city || committed(running, k, need) ||
                std::find(from.surplus.begin(), from.surplus.end(), need.good) ==
                    from.surplus.end() ||
                runs(running, need.city, k, need.good)) {
                continue;
            }
            const auto dist = static_cast<std::uint32_t>(std::abs(from.dock_x - to.dock_x) +
                                                         std::abs(from.dock_y - to.dock_y));
            if (!best.has_value() || dist < best_dist) {
                best = k;
                best_dist = dist;
            }
        }
        if (!best.has_value()) {
            return std::nullopt;
        }
        if (need_met(running, need, ship, best_dist, max_ships)) {
            return std::nullopt;
        }
        return AiSupplyRoute{*best, need.city, need.good};
    };
    for (const bool emergencies : {true, false}) {
        for (const AiSupplyNeed& need : needs) {
            if (need.emergency != emergencies) {
                continue;
            }
            if (auto r = serve(need); r.has_value()) {
                return r;
            }
        }
    }
    return std::nullopt;
}

std::optional<AiMultiSupplyRoute>
ai_plan_multi_route(std::span<const AiSupplyCity> cities, std::span<const AiSupplyNeed> needs,
                    std::span<const AiSupplyRoute> running, const AiSupplyShip& ship,
                    std::uint32_t max_ships, std::uint32_t max_forward,
                    std::uint32_t max_backhaul) {
    max_forward = std::min(max_forward, ship.holds);
    max_backhaul = std::min(max_backhaul, ship.holds);
    if (max_forward == 0u) {
        return std::nullopt;
    }
    const auto first = ai_next_supply_route(cities, needs, running, ship, max_ships);
    if (!first.has_value()) {
        return std::nullopt;
    }
    AiMultiSupplyRoute plan;
    plan.from = first->from;
    plan.to = first->to;
    plan.forward.push_back(first->good);

    auto has_surplus = [&](std::uint32_t city_idx, GoodsId g) {
        return city_idx < cities.size() &&
               std::find(cities[city_idx].surplus.begin(), cities[city_idx].surplus.end(), g) !=
                   cities[city_idx].surplus.end();
    };
    const auto dist =
        static_cast<std::uint32_t>(std::abs(cities[plan.from].dock_x - cities[plan.to].dock_x) +
                                   std::abs(cities[plan.from].dock_y - cities[plan.to].dock_y));

    // Pack additional unmet goods moving from `plan.from` to `plan.to` (up to `max_forward`).
    for (const bool emergencies : {true, false}) {
        for (const AiSupplyNeed& n : needs) {
            if (plan.forward.size() >= max_forward) {
                break;
            }
            if (n.emergency != emergencies || n.city != plan.to ||
                std::find(plan.forward.begin(), plan.forward.end(), n.good) != plan.forward.end() ||
                !has_surplus(plan.from, n.good) || committed(running, plan.from, n) ||
                runs(running, plan.to, plan.from, n.good)) {
                continue;
            }
            if (n.limit_tons == 0u || need_met(running, n, ship, dist, max_ships)) {
                continue;
            }
            plan.forward.push_back(n.good);
        }
    }

    // Pack return backhaul goods moving from `plan.to` back to `plan.from` (e.g. Wood/Tools/Bricks
    // from the capital out to a young extraction colony).
    for (const bool emergencies : {true, false}) {
        for (const AiSupplyNeed& n : needs) {
            if (plan.backhaul.size() >= max_backhaul) {
                break;
            }
            if (n.emergency != emergencies || n.city != plan.from ||
                std::find(plan.forward.begin(), plan.forward.end(), n.good) != plan.forward.end() ||
                std::find(plan.backhaul.begin(), plan.backhaul.end(), n.good) !=
                    plan.backhaul.end() ||
                !has_surplus(plan.to, n.good) || committed(running, plan.to, n) ||
                runs(running, plan.from, plan.to, n.good)) {
                continue;
            }
            if (n.limit_tons == 0u || need_met(running, n, ship, dist, max_ships)) {
                continue;
            }
            plan.backhaul.push_back(n.good);
        }
    }
    return plan;
}

AiFleetTarget ai_fleet_target(std::uint32_t cities, std::uint32_t supply_ships,
                              std::uint32_t original_warships, bool in_debt, std::uint32_t spare,
                              std::uint32_t max_traders, std::uint32_t max_guards) {
    if (in_debt) {
        return {};
    }
    AiFleetTarget t;
    t.traders = std::min(max_traders, supply_ships + spare);
    t.warships =
        original_warships == 0u ? 0u : std::max(original_warships, std::min(cities, max_guards));
    return t;
}

} // namespace anno::sim

namespace anno::sim::ai_detail {

namespace {

/// The city whose warehouse is `id`, or none.
std::optional<std::uint32_t> city_of_warehouse(const std::vector<CityCensus>& cities,
                                               BuildingId id) {
    for (std::uint32_t k = 0; k < cities.size(); ++k) {
        if (cities[k].kontor != nullptr && cities[k].kontor->id == id) {
            return k;
        }
    }
    return std::nullopt;
}

bool construction_material(GoodsId good) {
    return good == kGoodsWood || good == kGoodsTools || good == kGoodsBricks ||
           good == kGoodsMarble;
}

struct SupplyGraph {
    std::vector<AiSupplyCity> summary;
    std::vector<AiSupplyNeed> needs;
    std::vector<std::optional<TileXY>> docks;
    std::vector<AiSupplyRoute> running;
};

bool ship_is_empty(const Figure& s) {
    return std::none_of(s.holds.begin(), s.holds.end(),
                        [](const auto& h) { return h.amount_88 > 0u; });
}

// A backhaul may only unload on the second lap. Allow the initial positioning
// lap plus two missed deliveries, independent of sailing distance or game speed.
bool missed_deliveries(const TickContext& tc, const Figure& hull, BuildingId port, GoodsId good) {
    const auto cycles = hull.freight->completed_cycles;
    if (!tc.freight_receipts || cycles <= kAiMissedDeliveryLimit) {
        return false;
    }
    const auto& rows = tc.freight_receipts->entries;
    const auto key = std::tuple{port, good, hull.id};
    const auto it = std::lower_bound(rows.begin(), rows.end(), key,
        [](const FreightReceipt& row, const auto& k) { return row.key() < k; });
    return it == rows.end() || it->key() != key || it->generation != hull.freight_generation ||
           it->cycle < cycles - kAiMissedDeliveryLimit;
}

SupplyGraph build_supply_graph(const TickContext& tc, const WorldTileSource& wts, const Player& pl,
                               const std::vector<CityCensus>& cities,
                               const std::vector<const Figure*>& ships,
                               const FigureRegistry* figures = nullptr) {
    SupplyGraph g;
    g.summary.resize(cities.size());
    g.docks.resize(cities.size());
    const std::vector<GoodsId> all_goods = empire_supply_goods(cities, tc);

    // Precompute which cities need construction material backhaul or split-chain raw inputs.
    const AiChainUsable any_bt = [](const BuildingType&) { return true; };
    for (std::uint32_t k = 0; k < cities.size(); ++k) {
        const CityCensus& cc = cities[k];
        if (cc.kontor == nullptr || cc.city == nullptr || cc.island == nullptr) {
            continue;
        }
        const BuildingType* kt = tc.types.find(cc.kontor->type);
        if (kt == nullptr) {
            continue;
        }
        g.docks[k] = find_kontor_water_dock(*cc.island, *cc.city, *cc.kontor, *kt, wts, tc,
                                            FixedPos{0, 0}, false, figures);
        if (!g.docks[k].has_value()) {
            continue;
        }
        g.summary[k].dock_x = g.docks[k]->x;
        g.summary[k].dock_y = g.docks[k]->y;

        const bool is_colony = !cc.is_capital && cc.houses.empty();
        // Split-chain raw goods needed by this city's consumer goods even before the workshop is
        // built (so importing Silk/Indigo/Gold/Gems/Iron/Pelts/Blubber unlocks building the
        // workshop at the capital!).
        std::vector<GoodsId> wanted_inputs;
        if (!is_colony) {
            for (const GoodsId cg : city_goods(cc, tc)) {
                if (effective_demand_88(cc, tc, pl, cg) == 0u) {
                    continue;
                }
                for (const AiChainLink& link : ai_production_chain(tc.types, cg, any_bt)) {
                    if (link.good != cg && link.rate_88 > 0u &&
                        std::find(wanted_inputs.begin(), wanted_inputs.end(), link.good) ==
                            wanted_inputs.end()) {
                        wanted_inputs.push_back(link.good);
                    }
                }
            }
        }

        for (const GoodsId good : all_goods) {
            const bool is_build_mat = construction_material(good);
            const CitySupply have = city_supply(cc, tc, good);
            const auto stock = cc.stock_tons(good);
            const auto room = static_cast<std::uint32_t>(cc.city->stock.free_88(good) / kTon);
            if (is_colony) {
                if (is_build_mat) {
                    // Reserve the local project before considering exports. Only genuine
                    // producers may export spare bricks/marble, never a recent delivery.
                    auto shortage = colony_material_shortfall(cc, tc, pl, good);
                    if (!pl.free_build && !tc.rules.free_build_cheat &&
                        cc.project_cost_88.empty() && cc.prod_buildings.empty() &&
                        good != kGoodsMarble && stock < kAiColonyBackhaulNeedTons) {
                        shortage = std::max(shortage, kAiColonyBackhaulNeedTons - stock);
                    }
                    if (shortage > 0u && room > 0u) {
                        g.needs.push_back(
                            {k, good, kAiSupplyMinDemand88, false, std::min(room, shortage), true});
                    }
                    const auto keep = std::max(kAiColonyBackhaulNeedTons, cc.project_tons(good));
                    if (shortage > 0u || good == kGoodsWood || have.buildings == 0u ||
                        stock <= keep) {
                        continue;
                    }
                    g.summary[k].release_tons.emplace_back(good, stock - keep);
                }
                if (stock >= kAiColonyExportMinTons || (have.buildings > 0u && stock > 0u)) {
                    g.summary[k].surplus.push_back(good);
                }
                continue;
            }
            const std::uint32_t backhaul_min =
                good == kGoodsTools
                    ? kAiCapitalBackhaulToolsMinTons
                    : (good == kGoodsBricks ? kAiCapitalBackhaulBricksMinTons
                                            : kAiCapitalBackhaulSurplusTons);
            if (store_at_least(cc, good, kAiSurplusQuarters) ||
                (is_build_mat && stock >= backhaul_min)) {
                // A larger ship must not take the entire capital reserve in one order.
                auto keep = kAiBufferMinTons;
                if (good == kGoodsWood) {
                    keep = kAiColonyHomeKeepWood;
                } else if (good == kGoodsTools) {
                    keep = kAiColonyHomeKeepTools;
                } else if (good == kGoodsBricks) {
                    keep = kAiColonyHomeKeepBricks;
                } else if (good == kGoodsFood) {
                    keep = kAiFoodEmergencyTons;
                }
                if (cc.city->trade_lists.size() > 1u) {
                    for (const auto& sell : cc.city->trade_lists[1]) {
                        if (sell.goods == good) {
                            keep = std::max(keep, sell.amount_88 / kTon);
                        }
                    }
                }
                if (stock > keep) {
                    g.summary[k].surplus.push_back(good);
                    g.summary[k].release_tons.emplace_back(good, stock - keep);
                }
                continue;
            }
            if (room == 0u || store_at_least(cc, good, kAiNeedQuarters)) {
                continue;
            }
            std::uint32_t demand = effective_demand_88(cc, tc, pl, good);
            const bool is_wanted_input =
                std::find(wanted_inputs.begin(), wanted_inputs.end(), good) != wanted_inputs.end();
            if (demand == 0u && is_wanted_input) {
                demand = kAiSupplyMinDemand88;
            }
            if (demand == 0u) {
                continue;
            }
            if (have.available_88 >= demand) {
                continue;
            }
            demand -= static_cast<std::uint32_t>(have.available_88);
            g.needs.push_back(
                AiSupplyNeed{k, good, std::max<std::uint32_t>(demand, kAiSupplyMinDemand88),
                             good == kGoodsFood && stock < kAiFoodEmergencyTons, room});
        }
    }
    std::erase_if(g.needs, [&](const AiSupplyNeed& n) { return !g.docks[n.city].has_value(); });

    for (const Figure* s : ships) {
        if (!s->freight.has_value() || s->freight->status != FreightStatus::Running ||
            s->freight->stops.size() != kAiSupplyRouteStops) {
            continue;
        }
        const auto& stops = s->freight->stops;
        const auto c0 = city_of_warehouse(cities, stops[0].warehouse);
        const auto c1 = city_of_warehouse(cities, stops[1].warehouse);
        const auto* type = tc.types.find_figure_type(s->kind);
        if (c0 && c1 && type != nullptr) {
            const auto first = g.running.size();
            ai_record_supply(g.running, ai_supply_ship(*type, s->holds.size()), *c0, *c1, stops[0],
                             stops[1]);
            // A running order can skip empty pickups forever. Do not let an exhausted
            // source keep a healthy second port from answering the same shortage.
            if (s->freight->completed_cycles > kAiMissedDeliveryLimit && ship_is_empty(*s)) {
                const auto stale = [&](const AiSupplyRoute& r) {
                    const auto& spare = g.summary[r.from].surplus;
                    return std::find(spare.begin(), spare.end(), r.good) == spare.end() &&
                           missed_deliveries(tc, *s, cities[r.to].kontor->id, r.good);
                };
                const auto begin = g.running.begin() + static_cast<std::ptrdiff_t>(first);
                g.running.erase(std::remove_if(begin, g.running.end(), stale), g.running.end());
            }
        }
    }
    return g;
}

std::optional<AiMultiSupplyRoute> refresh_route(const TickContext& tc, const SupplyGraph& g,
                                                const std::vector<CityCensus>& cities,
                                                const Figure& hull, const AiSupplyShip& ship,
                                                std::uint32_t from, std::uint32_t to) {
    const auto& route = *hull.freight;
    AiMultiSupplyRoute plan{from, to, {}, {}};
    bool changed = false;
    auto has_surplus = [&](std::uint32_t city, GoodsId good) {
        const auto& spare = g.summary[city].surplus;
        return std::find(spare.begin(), spare.end(), good) != spare.end();
    };
    auto retain = [&](std::uint32_t source, std::uint32_t dest, const FreightStop& stop,
                      std::vector<GoodsId>& goods) {
        for (const FreightAction& a : stop.actions) {
            if (a.direction != FreightDirection::LoadTarget || a.tons == 0u) {
                continue;
            }
            // Drop completed or no longer funded construction orders. A mixed route keeps
            // carrying its exports, while a dedicated shuttle becomes available again.
            const bool populated = cities[source].is_capital || !cities[source].houses.empty();
            if (construction_material(a.goods) || populated ||
                missed_deliveries(tc, hull, cities[dest].kontor->id, a.goods)) {
                if (!has_surplus(source, a.goods)) {
                    changed = true;
                    continue;
                }
                for (const auto& [good, spare] : g.summary[source].release_tons) {
                    if (a.goods == good && a.tons > spare) {
                        changed = true;
                    }
                }
            }
            if (!cities[dest].is_capital && cities[dest].houses.empty() &&
                construction_material(a.goods)) {
                const auto n = std::find_if(g.needs.begin(), g.needs.end(), [&](const auto& need) {
                    return need.city == dest && need.good == a.goods && need.construction;
                });
                if (n == g.needs.end()) {
                    changed = true;
                    continue;
                }
                if (a.tons > n->limit_tons) {
                    changed = true;
                }
            }
            goods.push_back(a.goods);
        }
    };
    retain(from, to, route.stops[0], plan.forward);
    retain(to, from, route.stops[1], plan.backhaul);
    auto add = [&](std::uint32_t source, std::uint32_t dest, std::vector<GoodsId>& goods,
                   std::uint32_t max_goods, const AiSupplyNeed& n) {
        const auto good = n.good;
        if (goods.size() < std::min(max_goods, ship.holds) && has_surplus(source, good) &&
            !committed(g.running, source, n) &&
            !need_met(g.running, n, ship, 0u, kAiMaxShipsPerGood) &&
            !runs(g.running, source, dest, good) && !runs(g.running, dest, source, good) &&
            std::find(goods.begin(), goods.end(), good) == goods.end()) {
            goods.push_back(good);
            changed = true;
        }
    };
    for (const AiSupplyNeed& n : g.needs) {
        if (n.city == to) {
            add(from, to, plan.forward, kAiMaxFreightActionsPerStop, n);
        } else if (n.city == from) {
            add(to, from, plan.backhaul, kAiMaxBackhaulGoods, n);
        }
    }
    if (!changed) {
        return std::nullopt;
    }
    return plan;
}

FreightStop make_stop(const SupplyGraph& g, const std::vector<CityCensus>& cities,
                      std::uint32_t index) {
    const auto dock = tile_centre(*g.docks[index]);
    return {cities[index].kontor->id, dock.x, dock.y, {}};
}

FreightStop make_stop(const TickContext& tc, const WorldTileSource& wts, const SupplyGraph& g,
                      const std::vector<CityCensus>& cities, std::uint32_t index,
                      const FigureRegistry* figures, FigureId self_ship,
                      std::vector<TileXY>& used_docks) {
    TileXY d = *g.docks[index];
    const CityCensus& cc = cities[index];
    if (figures != nullptr && cc.island != nullptr && cc.city != nullptr && cc.kontor != nullptr) {
        if (const BuildingType* kt = tc.types.find(cc.kontor->type); kt != nullptr) {
            if (const auto clear = find_kontor_water_dock(*cc.island, *cc.city, *cc.kontor, *kt,
                                                          wts, tc, FixedPos{0, 0}, false, figures,
                                                          self_ship, &used_docks);
                clear.has_value()) {
                d = *clear;
            }
        }
    }
    used_docks.push_back(d);
    const auto dock = tile_centre(d);
    return {cc.kontor->id, dock.x, dock.y, {}};
}

bool emit_multi_route(const TickContext& tc, const WorldTileSource& wts, const Player& pl,
                      const SupplyGraph& g, const std::vector<CityCensus>& cities,
                      const std::vector<const Figure*>& ships, const Figure& ship,
                      const AiSupplyShip& spec, const AiMultiSupplyRoute& plan, const char* note,
                      std::vector<Command>& out, AiTraceSink* trace,
                      const FigureRegistry* figures) {
    std::vector<TileXY> used_docks;
    for (const Figure* other : ships) {
        if (other == nullptr || other->id == ship.id || !other->freight.has_value() ||
            other->freight->status != FreightStatus::Running) {
            continue;
        }
        for (const FreightStop& st : other->freight->stops) {
            used_docks.push_back(TileXY{st.dock_x_q8 >> 8, st.dock_y_q8 >> 8});
        }
    }
    AssignFreightRouteCmd cmd;
    cmd.ship = ship.id;
    cmd.stops.push_back(make_stop(tc, wts, g, cities, plan.from, figures, ship.id, used_docks));
    cmd.stops.push_back(make_stop(tc, wts, g, cities, plan.to, figures, ship.id, used_docks));
    if (!ai_pack_supply(plan, spec, g.summary, g.needs, cmd.stops[0], cmd.stops[1]) ||
        cmd.stops[0].actions.size() + cmd.stops[1].actions.size() > tc.rules.freight.max_actions) {
        return false;
    }
    out.push_back(Command{pl.index, std::move(cmd)});
    emit_trace(trace, tc.tick, pl.index, cities[plan.to].ref, "supply_route",
               plan.forward.empty() ? GoodsId{0} : plan.forward[0], used_docks[used_docks.size() - 2].x,
               used_docks[used_docks.size() - 2].y, note);
    return true;
}

} // namespace

bool run_supply_routes(const TickContext& tc, const WorldTileSource& wts, const Player& pl,
                       const std::vector<CityCensus>& cities,
                       const std::vector<const Figure*>& ships, const Figure* free_ship,
                       std::vector<Command>& out, AiTraceSink* trace,
                       const FigureRegistry* figures) {
    if (cities.size() < kAiSupplyRouteStops || tc.rules.freight.max_stops < kAiSupplyRouteStops) {
        return false;
    }
    const SupplyGraph g = build_supply_graph(tc, wts, pl, cities, ships, figures);
    for (const Figure* s : ships) {
        // Count inherited services, but never reassign their stops, quantities or clocks.
        if ((pl.flags_a0 & kAiTemporaryController) != 0u || !s->freight.has_value() ||
            s->freight->status != FreightStatus::Running ||
            s->freight->stops.size() != kAiSupplyRouteStops || !ship_is_empty(*s)) {
            continue;
        }
        const FigureType* ft = tc.types.find_figure_type(s->kind);
        const auto c0 = city_of_warehouse(cities, s->freight->stops[0].warehouse);
        const auto c1 = city_of_warehouse(cities, s->freight->stops[1].warehouse);
        if (ft == nullptr || !c0 || !c1 || !g.docks[*c0] || !g.docks[*c1]) {
            continue;
        }
        const auto spec = ai_supply_ship(*ft, s->holds.size());
        const auto plan = refresh_route(tc, g, cities, *s, spec, *c0, *c1);
        if (!plan) {
            continue;
        }
        if (plan->forward.empty() && plan->backhaul.empty()) {
            out.push_back(Command{pl.index, ControlFreightRouteCmd{s->id, FreightControl::Cancel}});
            emit_trace(trace, tc.tick, pl.index, cities[*c1].ref, "supply_route", 0u,
                       g.docks[*c0]->x, g.docks[*c0]->y, "release_shuttle");
            return true;
        }
        return emit_multi_route(tc, wts, pl, g, cities, ships, *s, spec, *plan,
                                "expand_multi_route", out, trace, figures);
    }
    if (free_ship == nullptr || free_ship->freight.has_value() || !ship_is_empty(*free_ship) ||
        g.needs.empty()) {
        return false;
    }
    const FigureType* ft = tc.types.find_figure_type(free_ship->kind);
    if (ft == nullptr || !ft->nav) {
        return false;
    }
    const auto spec = ai_supply_ship(*ft, free_ship->holds.size());
    const auto plan = ai_plan_multi_route(g.summary, g.needs, g.running, spec, kAiMaxShipsPerGood,
                                          kAiMaxFreightActionsPerStop, kAiMaxBackhaulGoods);
    return plan &&
           emit_multi_route(tc, wts, pl, g, cities, ships, *free_ship, spec, *plan,
                            plan->backhaul.empty() ? "own_city" : "multi_backhaul", out, trace,
                            figures);
}

std::uint32_t count_needed_supply_routes(const TickContext& tc, const WorldTileSource& wts,
                                         const Player& pl, const std::vector<CityCensus>& cities,
                                         const std::vector<const Figure*>& ships) {
    std::uint32_t running_ships = 0u;
    for (const Figure* s : ships) {
        if (s->freight.has_value() && s->freight->status == FreightStatus::Running) {
            ++running_ships;
        }
    }
    if (cities.size() < kAiSupplyRouteStops) {
        return running_ships;
    }
    const SupplyGraph g = build_supply_graph(tc, wts, pl, cities, ships);
    const FigureType* ft = tc.types.find_figure_type(kFigSmallTrader);
    if (ft == nullptr || !ft->nav || tc.rules.freight.max_stops < kAiSupplyRouteStops) {
        return running_ships;
    }
    const auto spec = ai_supply_ship(*ft, ft->nav->hold_count_a);
    // Predict the same per-leg payloads as the order emitter, up to the current empire limit.
    const auto limit = trader_limit(cities, tc);
    std::vector<AiSupplyRoute> sim_running = g.running;
    std::uint32_t extra = 0u;
    while (running_ships + extra < limit) {
        const auto plan =
            ai_plan_multi_route(g.summary, g.needs, sim_running, spec, kAiMaxShipsPerGood,
                                kAiMaxFreightActionsPerStop, kAiMaxBackhaulGoods);
        if (!plan.has_value()) {
            break;
        }
        auto origin = make_stop(g, cities, plan->from);
        auto destination = make_stop(g, cities, plan->to);
        if (!ai_pack_supply(*plan, spec, g.summary, g.needs, origin, destination) ||
            origin.actions.size() + destination.actions.size() > tc.rules.freight.max_actions) {
            break;
        }
        ai_record_supply(sim_running, spec, plan->from, plan->to, origin, destination);
        ++extra;
    }
    return running_ships + extra;
}

} // namespace anno::sim::ai_detail
