// The computer players' colonies in the improved mode (AI-LOG-2): the pure valuation of
// ai_colony.hpp and the AI pass that picks the good a player founds its next colony for, from the
// data and the player's cities. The mode as in the original keeps its fixed order (ai_fleet.cpp).
#include <algorithm>
#include <array>
#include <numeric>

#include <anno/sim/ai_colony.hpp>
#include <anno/sim/production.hpp>
#include <anno/sim/transport.hpp>

#include "ai_internal.hpp"

namespace anno::sim {

std::int64_t ai_colony_value(const AiColonyOption& option) {
    // The booking charges the price per ton of what the inhabitants took (8.8 tons).
    const auto income =
        static_cast<std::int64_t>(std::uint64_t{option.demand_88} * option.price / kTon);
    return income - option.upkeep;
}

std::optional<GoodsId> ai_best_colony(std::span<const AiColonyOption> options) {
    std::optional<GoodsId> best;
    std::int64_t best_value = 0;
    for (const AiColonyOption& o : options) {
        const std::int64_t v = ai_colony_value(o);
        if (v > best_value) {
            best = o.good;
            best_value = v;
        }
    }
    return best;
}

} // namespace anno::sim

namespace anno::sim::ai_detail {

namespace {

/// Gold a ton the inhabitants of an island of `climate` pay for `good`: its price there and the
/// tax of the world's tax column. 0 when the data gives no price.
std::uint32_t good_price(const TickContext& tc, GoodsId good, std::uint32_t climate) {
    const GoodsInfo* info = tc.types.goods(good);
    if (info == nullptr || !info->prices.has_value() || climate >= info->prices->climate.size()) {
        return 0u;
    }
    const std::uint32_t tax =
        tc.settings.prop10 < info->prices->tax.size() ? info->prices->tax[tc.settings.prop10] : 0u;
    return info->prices->climate[climate] + tax;
}

/// Gold a minute a building of `type` costs while it works.
std::int64_t working_cost(const TickContext& tc, TypeId type) {
    const BuildingType* bt = tc.types.find(type);
    return bt != nullptr && bt->running_cost.size() == kRunningCostValues
               ? static_cast<std::int64_t>(bt->running_cost[kRunningCostWorking])
               : 0;
}

} // namespace

bool colony_island_open(const TickContext& tc, const Player& pl, const Island& isl,
                        const AiMemoryTurn& memory) {
    if (!isl.terrain || isl.locked()) {
        return false;
    }
    const TileRect r = isl.rect();
    if (r.w < kAiColonyMinIslandSide || r.h < kAiColonyMinIslandSide) {
        return false;
    }
    if (std::any_of(isl.cities.begin(), isl.cities.end(),
                    [](const auto& c) { return c.has_value(); })) {
        return false;
    }
    // The player knows only the islands it has seen (AI-LOG-1).
    return std::binary_search(isl.players_present.begin(), isl.players_present.end(), pl.index) &&
           !memory.player_holds(kAiHoldAvoidIsland, isl.index.v, tc.tick);
}

std::vector<AiChainLink> island_chain(const TickContext& tc, const SerialWorld& sw,
                                      const Player& pl, const Island& isl, GoodsId good) {
    return ai_production_chain(tc.types, good, usable_on(tc, sw, pl, isl));
}

GoodsId ai_colony_good(const TickContext& tc, const SerialWorld& sw, const Player& pl,
                       const std::vector<CityCensus>& cities, AiMemoryTurn& memory) {
    if (cities.empty() || cities[0].island == nullptr) {
        return 0u;
    }
    // One colony decision at a time: the good chosen holds while its plan is under way.
    if (const auto held = memory.player_held(kAiHoldColonyGood, tc.tick); held.has_value()) {
        return *held;
    }
    const BuildingType* kontor = tc.types.find(TypeId{kTypeKontor});
    const std::int64_t kontor_cost = kontor != nullptr ? working_cost(tc, kontor->id) : 0;
    const std::uint32_t climate = cities[0].island->climate;

    // The goods the player's inhabitants ask for, in the order of the first city that asks.
    std::vector<GoodsId> goods;
    std::vector<std::vector<GoodsId>> asks(cities.size());
    for (std::size_t k = 0; k < cities.size(); ++k) {
        if (cities[k].city == nullptr) {
            continue;
        }
        asks[k] = city_goods(cities[k], tc);
        for (const GoodsId g : asks[k]) {
            if (std::find(goods.begin(), goods.end(), g) == goods.end()) {
                goods.push_back(g);
            }
        }
    }

    const AiChainUsable any_buildable = [&tc, &sw, &pl](const BuildingType& bt) {
        return can_ai_build_type(tc, sw, pl, bt);
    };
    auto any_city_can_make = [&](GoodsId target_g) {
        // A mature, space-constrained capital may know a chain without having room to
        // supply it. Prefer reusing an existing outpost over launching a new expedition.
        const auto& home = cities.front();
        const bool bulk = (target_g == kGoodsFood || target_g == kGoodsAlcohol ||
                           target_g == kGoodsCloth) &&
                          needs_bulk_import(home, tc, pl, target_g,
                                            effective_demand_88(home, tc, pl, target_g));
        return std::any_of(cities.begin(), cities.end(), [&](const CityCensus& cc) {
            if (cc.is_capital && target_g == kGoodsBricks && cc.quarries == 0u &&
                cc.stonemasons == 0u && cc.markets.size() >= kAiMarketExpandLockCap &&
                memory.has_build_lock(cc, tc.tick)) {
                return false;
            }
            return !(cc.is_capital && bulk) && cc.island != nullptr && cc.city != nullptr &&
                   (store_at_least(cc, target_g, kAiSurplusQuarters) ||
                    !island_chain(tc, sw, pl, *cc.island, target_g).empty());
        });
    };
    std::vector<AiColonyOption> options;
    auto consider_target = [&](GoodsId target_g, GoodsId priced_as, std::uint32_t demand_88) {
        if (target_g == 0u || any_city_can_make(target_g)) {
            return;
        }
        std::vector<AiChainLink> chain;
        for (std::uint32_t i = 0; i < tc.islands.count() && chain.empty(); ++i) {
            const Island* isl = sw.island(IslandId{i});
            if (isl != nullptr && colony_island_open(tc, pl, *isl, memory)) {
                chain = island_chain(tc, sw, pl, *isl, target_g);
            }
        }
        if (chain.empty()) {
            return;
        }
        std::uint32_t price = good_price(tc, priced_as, climate);
        const bool is_strategic =
            (target_g == kGoodsBricks || target_g == kGoodsTools || target_g == kGoodsIron ||
             target_g == kGoodsMarble || target_g == kGoodsSalt || target_g == kGoodsSpices ||
             target_g == kGoodsTobacco || target_g == kGoodsLampOil || target_g == kGoodsBlubber ||
             target_g == kGoodsSilkCloth || target_g == kGoodsSilkRaw || target_g == kGoodsIndigo ||
             target_g == kGoodsClothing || target_g == kGoodsPelts || target_g == kGoodsJewelry ||
             target_g == kGoodsGold || target_g == kGoodsGems || target_g == kGoodsWine);
        if (price == 0u || is_strategic) {
            price = std::max(price, kAiStrategicMaterialPrice);
        }
        const std::uint32_t eff_dem =
            is_strategic ? std::max(demand_88, kAiStrategicColonyDemand88) : demand_88;
        const std::vector<std::uint32_t> counts = ai_chain_counts(chain, eff_dem);
        std::int64_t upkeep = kontor_cost;
        for (std::size_t k = 0; k < chain.size(); ++k) {
            upkeep += working_cost(tc, chain[k].type) * counts[k];
        }
        options.push_back(AiColonyOption{target_g, eff_dem, price, upkeep});
    };
    for (const GoodsId g : goods) {
        if (any_city_can_make(g)) {
            continue;
        }
        std::uint64_t demand = 0;
        for (std::size_t k = 0; k < cities.size(); ++k) {
            if (std::find(asks[k].begin(), asks[k].end(), g) == asks[k].end()) {
                continue;
            }
            const std::uint32_t eff = effective_demand_88(cities[k], tc, pl, g);
            demand += std::max<std::uint64_t>(eff, std::uint64_t{cities[k].total_pop} *
                                                       kAiColonyDemandPer100Residents88 /
                                                       kAiResidentsPerHundred);
        }
        const auto demand_88 = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(demand, std::numeric_limits<std::uint32_t>::max()));
        const std::size_t before = options.size();
        consider_target(g, g, demand_88);
        // Phase C.4: if no single island can make `g` end-to-end (split-island chains like Silk +
        // Indigo -> Silk Cloth, Gold + Gems -> Jewellery, Pelts + Cloth -> Clothing), evaluate any
        // missing raw/intermediate link that a seen island can produce!
        if (options.size() == before) {
            for (const AiChainLink& link : ai_production_chain(tc.types, g, any_buildable)) {
                if (link.good != g && link.rate_88 > 0u) {
                    consider_target(link.good, g, std::max(demand_88, kAiStrategicColonyDemand88));
                }
            }
        }
    }
    const std::optional<GoodsId> best = ai_best_colony(options);
    if (!best.has_value()) {
        return 0u;
    }
    memory.hold_player(kAiHoldColonyGood, *best, tc.tick + kAiReservationTicks);
    return *best;
}

bool run_exploration(const TickContext& tc, const SerialWorld& sw, const WorldTileSource& wts,
                     const Player& pl, const Figure& ship, const std::vector<CityCensus>& cities,
                     AiMemoryTurn& memory, std::vector<Command>& out, AiTraceSink* trace) {
    const std::int32_t sx = tile_of_q8(ship.pos.x);
    const std::int32_t sy = tile_of_q8(ship.pos.y);
    const auto width = static_cast<std::int32_t>(tc.settings.world_width);
    const auto height = static_cast<std::int32_t>(tc.settings.world_height);
    if (tc.ai_improved) {
        // A6 common info model: never peek unseen islands' rectangles; sweep a deterministic
        // outward spiral over a map-covering sector grid, advancing a saved cursor so ships
        // cover the whole archipelago without oscillating on empty ocean rings.
        const std::int32_t ax =
            (!cities.empty() && cities[0].kontor != nullptr) ? cities[0].kontor->x : sx;
        const std::int32_t ay =
            (!cities.empty() && cities[0].kontor != nullptr) ? cities[0].kontor->y : sy;
        std::vector<TileRect> seen_rects;
        for (std::uint32_t i = 0; i < tc.islands.count(); ++i) {
            const Island* isl = sw.island(IslandId{i});
            if (isl != nullptr && isl->terrain &&
                std::binary_search(isl->players_present.begin(), isl->players_present.end(),
                                   pl.index)) {
                seen_rects.push_back(isl->rect());
            }
        }
        auto near_seen = [&](std::int32_t wx, std::int32_t wy) {
            for (const TileRect& r : seen_rects) {
                const std::int32_t x0 = r.x0 - kAiExploreSeenRadiusTiles;
                const std::int32_t y0 = r.y0 - kAiExploreSeenRadiusTiles;
                const std::int32_t x1 =
                    r.x0 + static_cast<std::int32_t>(r.w) + kAiExploreSeenRadiusTiles;
                const std::int32_t y1 =
                    r.y0 + static_cast<std::int32_t>(r.h) + kAiExploreSeenRadiusTiles;
                if (wx >= x0 && wx <= x1 && wy >= y0 && wy <= y1) {
                    return true;
                }
            }
            return std::abs(wx - sx) + std::abs(wy - sy) < kAiExploreSeenRadiusTiles;
        };
        auto nearest_water = [&](std::int32_t cx, std::int32_t cy) -> std::optional<TileXY> {
            const auto in_bounds = [&](std::int32_t x, std::int32_t y) {
                return x >= kAiMapEdgeTiles && y >= kAiMapEdgeTiles &&
                       x < width - kAiMapEdgeTiles && y < height - kAiMapEdgeTiles;
            };
            if (in_bounds(cx, cy) && wts.tile_is_water(cx, cy)) {
                return TileXY{cx, cy};
            }
            for (std::int32_t rad = static_cast<std::int32_t>(kAiExploreWaterProbeStep);
                 rad <= static_cast<std::int32_t>(kAiExploreWaterProbeMax);
                 rad += static_cast<std::int32_t>(kAiExploreWaterProbeStep)) {
                const auto probes = std::to_array<TileXY>(
                    {{cx + rad, cy}, {cx - rad, cy}, {cx, cy + rad}, {cx, cy - rad}});
                for (const TileXY& p : probes) {
                    if (in_bounds(p.x, p.y) && wts.tile_is_water(p.x, p.y)) {
                        return p;
                    }
                }
            }
            return std::nullopt;
        };
        const std::int32_t span_x = std::max(1, width - kAiMapEdgeTiles - kAiMapEdgeTiles);
        const std::int32_t span_y = std::max(1, height - kAiMapEdgeTiles - kAiMapEdgeTiles);
        const std::int32_t cols = std::max(1, span_x / kAiExploreSectorTiles);
        const std::int32_t rows = std::max(1, span_y / kAiExploreSectorTiles);
        std::vector<TileXY> sectors;
        sectors.reserve(static_cast<std::size_t>(cols) * static_cast<std::size_t>(rows));
        for (std::int32_t r = 0; r < rows; ++r) {
            const std::int32_t y0 = kAiMapEdgeTiles + (r * span_y) / rows;
            const std::int32_t y1 = kAiMapEdgeTiles + ((r + 1) * span_y) / rows;
            const std::int32_t cy = std::midpoint(y0, y1);
            for (std::int32_t c = 0; c < cols; ++c) {
                const std::int32_t x0 = kAiMapEdgeTiles + (c * span_x) / cols;
                const std::int32_t x1 = kAiMapEdgeTiles + ((c + 1) * span_x) / cols;
                sectors.push_back(TileXY{std::midpoint(x0, x1), cy});
            }
        }
        const bool mirror = (pl.index.v & 1u) != 0u;
        std::sort(sectors.begin(), sectors.end(), [&](const TileXY& a, const TileXY& b) {
            const std::int32_t dxa = mirror ? (ax - a.x) : (a.x - ax);
            const std::int32_t dya = a.y - ay;
            const std::int32_t dxb = mirror ? (ax - b.x) : (b.x - ax);
            const std::int32_t dyb = b.y - ay;
            const std::int32_t ra =
                std::max(std::abs(dxa), std::abs(dya)) / kAiExploreSectorTiles;
            const std::int32_t rb =
                std::max(std::abs(dxb), std::abs(dyb)) / kAiExploreSectorTiles;
            if (ra != rb) {
                return ra < rb;
            }
            const int ha = (dya < 0 || (dya == 0 && dxa < 0)) ? 1 : 0;
            const int hb = (dyb < 0 || (dyb == 0 && dxb < 0)) ? 1 : 0;
            if (ha != hb) {
                return ha < hb;
            }
            const std::int64_t cross =
                static_cast<std::int64_t>(dxa) * dyb - static_cast<std::int64_t>(dya) * dxb;
            if (cross != 0) {
                return cross > 0;
            }
            const std::int32_t da = std::abs(dxa) + std::abs(dya);
            const std::int32_t db = std::abs(dxb) + std::abs(dyb);
            if (da != db) {
                return da < db;
            }
            return (a.y != b.y) ? (a.y < b.y) : (a.x < b.x);
        });
        auto return_home_if_far = [&]() -> bool {
            if (cities.empty() || cities[0].kontor == nullptr || cities[0].island == nullptr ||
                cities[0].city == nullptr) {
                return false;
            }
            if (std::abs(sx - cities[0].kontor->x) + std::abs(sy - cities[0].kontor->y) <=
                kAiExploreSeenRadiusTiles) {
                return false;
            }
            const BuildingType* kt = tc.types.find(cities[0].kontor->type);
            if (kt == nullptr) {
                return false;
            }
            const auto dock = find_kontor_water_dock(*cities[0].island, *cities[0].city,
                                                     *cities[0].kontor, *kt, wts, tc, ship.pos,
                                                     true);
            if (!dock.has_value()) {
                return false;
            }
            const FixedPos to = tile_centre(*dock);
            out.push_back(Command{pl.index, MoveCmd{ship.id, to.x, to.y}});
            emit_trace(trace, tc.tick, pl.index, cities[0].ref, "explore", 0u, dock->x, dock->y,
                       "return_home");
            return true;
        };
        const std::size_t total = sectors.size();
        const std::uint32_t cursor = memory.player_held(kAiHoldExploreSector, tc.tick).value_or(0u);
        if (cursor >= total) {
            return return_home_if_far();
        }
        std::optional<TileXY> best;
        std::size_t chosen = total;
        for (std::size_t i = cursor; i < total; ++i) {
            if (near_seen(sectors[i].x, sectors[i].y)) {
                continue;
            }
            if (const auto wp = nearest_water(sectors[i].x, sectors[i].y); wp.has_value()) {
                best = wp;
                chosen = i;
                break;
            }
        }
        memory.release_player(kAiHoldExploreSector);
        if (!best.has_value()) {
            memory.hold_player(kAiHoldExploreSector, static_cast<std::uint32_t>(total),
                               tc.tick + kAiExploreResweepTicks);
            return return_home_if_far();
        }
        const std::size_t next_idx = chosen + 1u;
        const std::uint64_t hold_ticks =
            (next_idx >= total) ? kAiExploreResweepTicks : kAiExploreCursorTicks;
        memory.hold_player(kAiHoldExploreSector, static_cast<std::uint32_t>(next_idx),
                           tc.tick + hold_ticks);
        const FixedPos to = tile_centre(*best);
        out.push_back(Command{pl.index, MoveCmd{ship.id, to.x, to.y}});
        emit_trace(trace, tc.tick, pl.index, CityRef{}, "explore", 0u, best->x, best->y,
                   "scout_sector");
        return true;
    }
    std::optional<TileXY> best;
    std::int64_t best_dist = 0;
    std::uint32_t best_island = 0;
    for (std::uint32_t i = 0; i < tc.islands.count(); ++i) {
        const Island* isl = sw.island(IslandId{i});
        if (isl == nullptr || !isl->terrain || isl->locked() ||
            std::binary_search(isl->players_present.begin(), isl->players_present.end(),
                               pl.index)) {
            continue;
        }
        const TileRect r = isl->rect();
        if (r.w == 0u || r.h == 0u) {
            continue;
        }
        // Open water just off the middle of a side or a corner of the island: close enough that
        // passing it reveals the island.
        const std::int32_t m = kAiExploreOffshoreTiles;
        const std::int32_t x0 = r.x0 - m;
        const std::int32_t y0 = r.y0 - m;
        const std::int32_t x1 = r.x0 + static_cast<std::int32_t>(r.w) - 1 + m;
        const std::int32_t y1 = r.y0 + static_cast<std::int32_t>(r.h) - 1 + m;
        const std::int32_t xm = std::midpoint(x0, x1);
        const std::int32_t ym = std::midpoint(y0, y1);
        const auto spots = std::to_array<TileXY>(
            {{xm, y0}, {x1, ym}, {xm, y1}, {x0, ym}, {x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}});
        for (const TileXY& p : spots) {
            if (p.x < kAiMapEdgeTiles || p.y < kAiMapEdgeTiles || p.x >= width - kAiMapEdgeTiles ||
                p.y >= height - kAiMapEdgeTiles || !wts.tile_is_water(p.x, p.y)) {
                continue;
            }
            const std::int64_t d = std::abs(p.x - sx) + std::abs(p.y - sy);
            if (!best.has_value() || d < best_dist) {
                best = p;
                best_dist = d;
                best_island = i;
            }
        }
    }
    if (!best.has_value()) {
        return false;
    }
    const FixedPos to = tile_centre(*best);
    out.push_back(Command{pl.index, MoveCmd{ship.id, to.x, to.y}});
    emit_trace(trace, tc.tick, pl.index, CityRef{}, "explore", best_island, best->x, best->y,
               "unknown_island");
    return true;
}

bool island_supplies(const TickContext& tc, const SerialWorld& sw, const Player& pl,
                     const Island& isl, GoodsId good) {
    return !island_chain(tc, sw, pl, isl, good).empty();
}

} // namespace anno::sim::ai_detail
