// The computer players' finances in the improved AI mode (AI-FIN-1 to AI-FIN-5).
// Part of the computer-player engine (ai_engine.cpp); ai_internal.hpp holds what
// the parts share. The mode as in the original never comes here.
#include <anno/sim/ai_finance.hpp>
#include <anno/sim/enhanced_gameplay.hpp>

#include "ai_internal.hpp"

namespace anno::sim {

std::uint8_t ai_tax_column(std::int64_t money, bool shortage, std::uint32_t tax_count) {
    using namespace ai_detail;
    const std::uint32_t top = tax_count == 0u ? 0u : tax_count - 1u;
    if (money < kAiDebtStep1) {
        return static_cast<std::uint8_t>(top);
    }
    if (shortage) {
        return 0u;
    }
    return static_cast<std::uint8_t>(top > kAiTaxReserveSteps ? top - kAiTaxReserveSteps : 0u);
}

std::int64_t ai_net_gold_per_minute(std::span<const CityAccounts* const> cities,
                                    std::uint64_t player_upkeep, const SimConfig& cfg) {
    using namespace ai_detail;
    if (cfg.economy.period == 0u || cfg.upkeep_period == 0u || cfg.upkeep_slices == 0u ||
        cfg.stat_decay_den == 0u || cfg.stat_decay_num > cfg.stat_decay_den) {
        return 0;
    }
    // In a steady state the booking's decay takes off what one booking adds, so the decayed
    // totals times (den - num) / den are the amounts per booking.
    const auto share = static_cast<std::int64_t>(cfg.stat_decay_den - cfg.stat_decay_num);
    const auto den = static_cast<std::int64_t>(cfg.stat_decay_den);
    std::int64_t per_booking = 0;
    for (const CityAccounts* a : cities) {
        if (a == nullptr) {
            continue;
        }
        const auto flow = static_cast<std::int64_t>(a->sales) +
                          static_cast<std::int64_t>(a->trade_sales) -
                          static_cast<std::int64_t>(a->trade_purchases);
        per_booking += flow * share / den;
        per_booking -=
            static_cast<std::int64_t>((a->civil_cost + a->military_cost) / cfg.upkeep_slices);
    }
    const auto bookings = static_cast<std::int64_t>(kTicksPerMinute / cfg.economy.period);
    const auto upkeeps = static_cast<std::int64_t>(kTicksPerMinute / cfg.upkeep_period);
    return per_booking * bookings -
           static_cast<std::int64_t>(player_upkeep / cfg.upkeep_slices) * upkeeps;
}

std::int64_t ai_operating_gold_per_minute(std::span<const CityAccounts* const> cities,
                                          std::uint64_t player_upkeep, const SimConfig& cfg) {
    using namespace ai_detail;
    if (cfg.economy.period == 0u || cfg.upkeep_period == 0u || cfg.upkeep_slices == 0u ||
        cfg.stat_decay_den == 0u || cfg.stat_decay_num > cfg.stat_decay_den) {
        return 0;
    }
    const auto share = static_cast<std::int64_t>(cfg.stat_decay_den - cfg.stat_decay_num);
    const auto den = static_cast<std::int64_t>(cfg.stat_decay_den);
    std::int64_t per_booking = 0;
    for (const CityAccounts* a : cities) {
        if (a == nullptr) {
            continue;
        }
        per_booking += static_cast<std::int64_t>(a->sales) * share / den;
        per_booking -=
            static_cast<std::int64_t>((a->civil_cost + a->military_cost) / cfg.upkeep_slices);
    }
    const auto bookings = static_cast<std::int64_t>(kTicksPerMinute / cfg.economy.period);
    const auto upkeeps = static_cast<std::int64_t>(kTicksPerMinute / cfg.upkeep_period);
    return per_booking * bookings -
           static_cast<std::int64_t>(player_upkeep / cfg.upkeep_slices) * upkeeps;
}

bool ai_budget_allows(const AiBudget& budget, std::int64_t cost, std::int64_t upkeep_per_minute,
                      std::uint32_t yield_minutes) {
    using namespace ai_detail;
    const std::uint32_t horizon =
        budget.horizon_minutes != 0u ? budget.horizon_minutes : kAiBudgetHorizonMinutes;
    const std::int64_t cushion = budget.cushion != 0 ? budget.cushion : kAiBudgetCushion;
    const std::int64_t after = budget.money - budget.reserved - cost;
    const auto yield = static_cast<std::int64_t>(std::min(yield_minutes, horizon));
    const auto rest = static_cast<std::int64_t>(horizon) - yield;
    const std::int64_t at_yield = after + budget.net_per_minute * yield;
    const std::int64_t at_horizon = at_yield + (budget.net_per_minute - upkeep_per_minute) * rest;
    if (after < cushion) {
        return false;
    }
    if (budget.subsidy_upkeeps_per_minute == 0u) {
        return at_yield >= cushion && at_horizon >= cushion;
    }
    // With the subsidy, walk the forecast upkeep by upkeep: the subsidy is paid at every
    // upkeep whose gold is below a step of its table.
    const auto per_minute = static_cast<std::int64_t>(budget.subsidy_upkeeps_per_minute);
    const std::int64_t yield_upkeeps = yield * per_minute;
    const std::int64_t horizon_upkeeps = static_cast<std::int64_t>(horizon) * per_minute;
    std::int64_t subsidy = 0;
    for (std::int64_t k = 1; k <= horizon_upkeeps; ++k) {
        const std::int64_t plan_upkeep =
            k > yield_upkeeps ? upkeep_per_minute * (k - yield_upkeeps) : 0;
        const std::int64_t gold =
            after + (budget.net_per_minute * k - plan_upkeep) / per_minute + subsidy;
        subsidy += ai_subsidy_for_gold(gold);
        if ((k == yield_upkeeps || k == horizon_upkeeps) &&
            gold + ai_subsidy_for_gold(gold) < cushion) {
            return false;
        }
    }
    return true;
}

AiDebtStep ai_debt_step(std::int64_t money) {
    using namespace ai_detail;
    if (money < kAiDebtStep3) {
        return AiDebtStep::Demolish;
    }
    if (money < kAiDebtStep2) {
        return AiDebtStep::Weigh;
    }
    if (money < kAiDebtStep1) {
        return AiDebtStep::SwitchOff;
    }
    return AiDebtStep::None;
}

bool ai_demolish_beats_idle(std::int64_t idle_cost_per_minute, std::int64_t rebuild_gold) {
    return idle_cost_per_minute * static_cast<std::int64_t>(ai_detail::kAiBudgetHorizonMinutes) >
           rebuild_gold;
}

std::uint32_t ai_trade_buffer_tons(std::uint64_t use_per_minute_q8, std::uint64_t round_trip_ticks,
                                   std::uint32_t capacity_tons) {
    using namespace ai_detail;
    const std::uint64_t lead = round_trip_ticks + kAiBufferSafetyTicks;
    const std::uint64_t q8 = use_per_minute_q8 * lead;
    const std::uint64_t tons = (q8 + kTicksPerMinute * kTon - 1u) / (kTicksPerMinute * kTon);
    const std::uint32_t low = std::min(kAiBufferMinTons, capacity_tons);
    return static_cast<std::uint32_t>(
        std::clamp<std::uint64_t>(tons, low, std::max(low, capacity_tons)));
}

} // namespace anno::sim

namespace anno::sim::ai_detail {

// Whether a city's store of `g` is filled to at least `quarters` quarters.
bool store_at_least(const CityCensus& cc, GoodsId g, std::uint32_t quarters) {
    const City& c = *cc.city;
    return g < c.stock.stock.size() && std::uint64_t{c.stock.stock[g]} * kQuartersPerStore >=
                                           std::uint64_t{c.stock.capacity} * quarters;
}

/// Warehouse fill check capped at one Kontor (kAiPauseCapTons = 50t) so multi-market capitals
/// pause surplus workshops at 25t/37.5t instead of hoarding 120+ tons while in debt.
bool pause_store_at_least(const CityCensus& cc, GoodsId g, std::uint32_t quarters) {
    const City& c = *cc.city;
    const std::uint32_t eff_cap = std::min(c.stock.capacity, kAiPauseCapTons * kTon);
    return g < c.stock.stock.size() &&
           std::uint64_t{c.stock.stock[g]} * kQuartersPerStore >=
               std::uint64_t{eff_cap} * quarters;
}

namespace {

/// Whether production line `index` of a building is switched on; nullopt for a building
/// without lines.
std::optional<bool> line_switched_on(const Payload& payload, std::size_t index) {
    return std::visit(
        [&](const auto& p) -> std::optional<bool> {
            using T = std::decay_t<decltype(p)>;
            if constexpr (std::is_same_v<T, Workshop> || std::is_same_v<T, Farm> ||
                          std::is_same_v<T, Mine>) {
                return p.switched_on;
            } else if constexpr (std::is_same_v<T, WeaponsWorkshop> ||
                                 std::is_same_v<T, SmallFarm>) {
                if (index < p.line_on.size()) {
                    return static_cast<bool>(p.line_on[index]);
                }
                return std::nullopt;
            } else {
                return std::nullopt;
            }
        },
        payload);
}

/// What sells stays: a good on the city's sell list (trade list 1).
bool city_sells(const City& city, GoodsId g) {
    if (city.trade_lists.size() <= kSellList) {
        return false;
    }
    return std::any_of(city.trade_lists[kSellList].begin(), city.trade_lists[kSellList].end(),
                       [&](const TradeEntry& e) { return e.goods == g; });
}

/// What a running freight route loads at this city's warehouse stays running (Phase A.5).
bool city_exports_by_route(const SerialWorld& sw, PlayerId owner, const CityCensus& cc, GoodsId g) {
    if (cc.kontor == nullptr) {
        return false;
    }
    for (const Slot si : sw.figures().non_wildlife_slots) {
        const auto& sl = sw.figures().list.slots[si];
        if (!sl.has_value() || sl->expiry_stamp.has_value() || sl->owner != owner ||
            !sl->freight.has_value() || sl->freight->status != FreightStatus::Running) {
            continue;
        }
        for (const FreightStop& st : sl->freight->stops) {
            if (st.warehouse != cc.kontor->id) {
                continue;
            }
            for (const FreightAction& a : st.actions) {
                if (a.goods == g && a.tons != 0u && a.direction == FreightDirection::LoadTarget) {
                    return true;
                }
            }
        }
    }
    return false;
}

/// A colony exporting to the empire via an active freight route (with real stock or strategic
/// producers) or holding the sole strategic producer of a capital need is never demolished for
/// local upkeep loss (its tax return is booked at the capital).
bool city_is_vital_colony(const SerialWorld& sw, PlayerId owner, const CityCensus& cap,
                          const CityCensus& col) {
    const bool has_strategic_prod =
        (col.salt_works > 0u && cap.salt_works == 0u) ||
        (col.salt_mines > 0u && cap.salt_mines == 0u) ||
        (col.smelters > 0u && cap.smelters == 0u) ||
        (col.ore_mines > 0u && cap.ore_mines == 0u) ||
        (col.spice_farms > 0u && cap.spice_farms == 0u) ||
        (col.tobacco_farms > 0u && cap.tobacco_farms == 0u) ||
        (col.tobacco_factories > 0u && cap.tobacco_factories == 0u) ||
        (col.silk_farms > 0u && cap.silk_farms == 0u) ||
        (col.indigo_farms > 0u && cap.indigo_farms == 0u) ||
        (col.dye_works > 0u && cap.dye_works == 0u) ||
        (col.wineries > 0u && cap.wineries == 0u) ||
        (col.whalers > 0u && cap.whalers == 0u);
    if (has_strategic_prod) {
        return true;
    }
    if (col.kontor != nullptr && col.city != nullptr) {
        for (const Slot si : sw.figures().non_wildlife_slots) {
            const auto& sl = sw.figures().list.slots[si];
            if (!sl.has_value() || sl->expiry_stamp.has_value() || sl->owner != owner ||
                !sl->freight.has_value() || sl->freight->status != FreightStatus::Running) {
                continue;
            }
            for (const FreightStop& st : sl->freight->stops) {
                if (st.warehouse != col.kontor->id) {
                    continue;
                }
                for (const FreightAction& a : st.actions) {
                    if (a.direction != FreightDirection::LoadTarget || a.tons == 0u) {
                        continue;
                    }
                    if (col.stock_tons(a.goods) >= kAiColonyExportMinTons) {
                        return true;
                    }
                    for (const auto& h : sl->holds) {
                        if (h.goods == a.goods && h.amount_88 > 0u) {
                            return true;
                        }
                    }
                }
            }
        }
    }
    return false;
}

/// Gold a city loses per minute: its running costs less its decayed sales and trade.
std::int64_t city_loss_per_minute(const TickContext& tc, const City& city) {
    const CityAccounts* acc[] = {&city.accounts};
    return -ai_net_gold_per_minute(acc, 0u, tc.cfg);
}

} // namespace

void run_ai_taxes(const TickContext& tc, const Player& pl, const std::vector<CityCensus>& cities,
                  AiMemoryTurn& memory, std::vector<Command>& out, AiTraceSink* trace) {
    (void)memory;
    const std::uint32_t tax_count = tc.cfg.economy.tax_count;
    // In vanilla mode tax columns carry no mood penalty so the top column dominates; in Enhanced
    // Mode high market prices penalize citizen mood (-1), so AI defaults to Normal (1).
    const std::uint8_t want =
        (tc.rules.forestry_claim_hygiene && tax_count >= 3u)
            ? std::uint8_t{1u}
            : static_cast<std::uint8_t>(tax_count == 0u ? 0u : tax_count - 1u);
    for (const CityCensus& cc : cities) {
        if (cc.city == nullptr) {
            continue;
        }
        const std::uint32_t now =
            tc.city_taxes == nullptr
                ? tc.settings.prop10
                : tc.city_taxes->column_for(cc.ref.island.v, cc.ref.city.v, pl.index.v,
                                            tc.settings.prop10, tax_count);
        if (want == now) {
            continue;
        }
        out.push_back(Command{pl.index, make_set_city_tax_cmd({cc.ref, want})});
        emit_trace(trace, tc.tick, pl.index, cc.ref, "tax_rate", want,
                   static_cast<std::int32_t>(now), 0, "");
    }
}

namespace {

/// Gives up the city `cc`: all its buildings go, and its island is no colony site for a while
/// (AI-LOG-2).
void give_up_city(const TickContext& tc, const Player& pl, const CityCensus& cc,
                  AiMemoryTurn& memory, std::vector<Command>& out, AiTraceSink* trace,
                  const char* what) {
    DemolishCmd all{cc.ref, {}};
    for (const auto& list : cc.city->index.lists) {
        for (const auto& b : list.slots) {
            if (b.has_value() && all.tiles.size() < kAiGiveUpMaxTiles) {
                all.tiles.push_back(TileXY{b->x, b->y});
            }
        }
    }
    if (all.tiles.empty()) {
        return;
    }
    emit_trace(trace, tc.tick, pl.index, cc.ref, what, static_cast<std::uint32_t>(all.tiles.size()),
               0, 0, "");
    memory.hold_player(kAiHoldAvoidIsland, cc.ref.island.v, tc.tick + kAiAvoidLeftIslandTicks);
    out.push_back(Command{pl.index, std::move(all)});
}

/// AI-LOG-3, improved mode only: a city besides the capital that has neither grown nor produced
/// anything by the end of its window (and is not a vital depot) is given up, one a turn.
void give_up_stalled_city(const TickContext& tc, const SerialWorld& sw, const Player& pl,
                          const std::vector<CityCensus>& cities, AiMemoryTurn& memory,
                          std::vector<Command>& out, AiTraceSink* trace) {
    for (std::size_t i = 1; i < cities.size(); ++i) {
        const CityCensus& cc = cities[i];
        if (cc.city == nullptr ||
            !memory.window_passed(cc, kAiHoldYoungCity, 0u, tc.tick, kAiYoungCityWatchTicks)) {
            continue;
        }
        if (city_is_vital_colony(sw, pl.index, cities[0], cc)) {
            continue;
        }
        if (cc.total_pop < kAiStalledCityResidents && cc.prod_buildings.empty()) {
            give_up_city(tc, pl, cc, memory, out, trace, "give_up_stalled_city");
            return;
        }
    }
}

} // namespace

void run_ai_debt(const TickContext& tc, const SerialWorld& sw, const Player& pl,
                 const AiProfile& prof, const std::vector<CityCensus>& cities, AiMemoryTurn& memory,
                 std::vector<Command>& out, AiTraceSink* trace) {
    if (tc.ai_improved) {
        give_up_stalled_city(tc, sw, pl, cities, memory, out, trace);
    }
    AiDebtStep step = ai_debt_step(pl.money);
    // Proactive austerity in improved mode (normal/hard; Easy tolerates waste until debt):
    // Anno 1503 declares permanent PlayerState::Bankrupt 5 min after crossing -3,000g, so act
    // while still alive: pause excess (< +6,000g), demolish paused redundancy & idle peacetime
    // military (< +1,500g), and shed losing colonies (< -500g) whenever operating cashflow < 0.
    const bool bleeding = memory.active() && memory.budget().net_per_minute < 0;
    if (tc.ai_improved && bleeding && memory.difficulty() > 0u) {
        if (pl.money < kAiAusterityDemolishGold) {
            step = AiDebtStep::Demolish;
        } else if (pl.money < kAiAusterityWeighGold && step < AiDebtStep::Weigh) {
            step = AiDebtStep::Weigh;
        } else if (pl.money < kAiAusteritySwitchGold && step == AiDebtStep::None) {
            step = AiDebtStep::SwitchOff;
        }
    }
    std::uint32_t actions = 0;
    auto room = [&] { return actions < kAiDebtActionsPerTurn; };
    for (const CityCensus& cc : cities) {
        if (cc.city == nullptr) {
            continue;
        }
        // A stalled line cannot cover for another producer. A line we are about to
        // restart still gets its full projected rate to avoid a burst of wake-ups.
        const auto usable_rate = [&](const Building& b, const BuildingType& bt, std::size_t i) {
            CitySupply output;
            observe_supply(output, cc, tc, b, bt, i, bt.output_goods[i], producer_line_rate(bt, i));
            return output.available_88;
        };
        // Track per-good active supply (rate + building count), total producer count, and active-
        // only downstream input use (excluding paused workshops) so austerity trims redundant
        // upstream farms (e.g. 10 Sheep Farms feeding 0 active Weavers) without stripping the last
        // core producer of a staple chain.
        const std::size_t ngoods = cc.city->stock.stock.size();
        std::vector<std::uint64_t> active_rate(ngoods, 0u);
        std::vector<std::uint32_t> active_cnt(ngoods, 0u);
        std::vector<std::uint32_t> total_cnt(ngoods, 0u);
        std::vector<std::uint64_t> active_in_use(ngoods, 0u);
        std::vector<std::uint64_t> need_cache(ngoods, 0u);
        std::vector<std::uint8_t> need_read(ngoods, 0u);
        for (const Building* b : cc.prod_buildings) {
            const BuildingType* bt = tc.types.find(b->type);
            if (bt == nullptr) {
                continue;
            }
            bool line0_on = false;
            for (std::size_t i = 0; i < bt->output_goods.size(); ++i) {
                const std::optional<bool> on = line_switched_on(b->payload, i);
                if (!on.has_value()) {
                    break;
                }
                const GoodsId g = bt->output_goods[i];
                if (g < ngoods) {
                    ++total_cnt[g];
                    if (*on) {
                        active_rate[g] += usable_rate(*b, *bt, i);
                        ++active_cnt[g];
                    }
                }
                if (i == 0u && *on) {
                    line0_on = true;
                }
            }
            if (line0_on && bt->has_prod && !bt->prod.output_per_step.empty() &&
                bt->prod.output_per_step[0] > 0u) {
                const std::uint64_t out0 = bt->prod.output_per_step[0];
                const std::uint64_t rate0 = bt->prod.display_rate0;
                for (std::size_t j = 0; j < bt->input_goods.size() && j < bt->prod.input_per_step.size(); ++j) {
                    const GoodsId ig = bt->input_goods[j];
                    if (ig < ngoods) {
                        active_in_use[ig] += rate0 * bt->prod.input_per_step[j] / out0;
                    }
                }
            }
        }
        const std::uint32_t mask = cc.city->stage_mask | pl.flags;
        auto good_need_88 = [&](GoodsId g) -> std::uint64_t {
            if (g >= ngoods) {
                return 0u;
            }
            if (need_read[g] == 0u) {
                need_read[g] = 1u;
                std::uint64_t dem = 0u;
                const bool is_mat = (g == kGoodsWood || g == kGoodsTools || g == kGoodsBricks ||
                                     g == kGoodsMarble || g == kGoodsRopes || g == kGoodsHerbs);
                if (g == kGoodsWood && step != AiDebtStep::None &&
                    cc.stock_tons(kGoodsWood) >= kAiDebtKeepWoodTons) {
                    dem = 0u; // in austerity/debt with >= 12t Wood, 1 active Forester suffices
                } else if (is_mat) {
                    dem = effective_demand_88(cc, tc, pl, g);
                } else {
                    dem = std::uint64_t{ai_resident_demand_88(tc.types, tc.cfg, cc.pop_by_tier,
                                                              mask, g)} +
                          active_in_use[g];
                    if (g == kGoodsFood) {
                        dem = dem * kAiFoodMarginPercent / kAiPercent;
                    }
                }
                need_cache[g] = dem;
            }
            return need_cache[g];
        };
        for (const Building* b : cc.prod_buildings) {
            const BuildingType* bt = tc.types.find(b->type);
            if (bt == nullptr || !room()) {
                continue;
            }
            for (std::size_t i = 0; i < bt->output_goods.size() && room(); ++i) {
                const GoodsId g = bt->output_goods[i];
                const std::optional<bool> on = line_switched_on(b->payload, i);
                if (!on.has_value()) {
                    break;
                }
                const std::uint64_t my_rate =
                    *on ? usable_rate(*b, *bt, i) : producer_line_rate(*bt, i);
                const std::uint32_t pause_q =
                    step == AiDebtStep::None ? kAiSurplusQuarters : kAiDebtPauseQuarters;
                // Selling only keeps a line running while out of debt and below the overflow cap
                // (prevents 105t unsold Alcohol piles draining upkeep while bankrupt).
                const bool protected_sell = step == AiDebtStep::None && city_sells(*cc.city, g) &&
                                            cc.stock_tons(g) < kAiSellOverflowTons;
                const bool exported = city_exports_by_route(sw, pl.index, cc, g);
                // Keep construction-material lines running up to an unlocked unbuilt monument's
                // cost (e.g. University 32t Bricks / 30t Wood / 25t Tools, Theatre 35t Tools /
                // 20t Marble) even when SwitchOff caps other goods at 25t.
                const std::uint32_t mon_floor_t =
                    tc.ai_improved ? ai_monument_material_floor_tons(cc, tc, pl, g) : 0u;
                const bool need_monument_mat =
                    mon_floor_t > 0u && cc.stock_tons(g) < mon_floor_t;
                const bool surplus = !need_monument_mat &&
                                     pause_store_at_least(cc, g, pause_q) && !protected_sell &&
                                     !exported;
                const bool staple =
                    (g == kGoodsFood || g == kGoodsCloth || g == kGoodsSalt || g == kGoodsWood);
                const std::uint32_t excess_min_t =
                    staple ? kAiDebtExcessStapleMinTons : kAiDebtExcessOtherMinTons;
                const std::uint32_t restart_t =
                    staple ? kAiDebtRestartStapleTons : kAiDebtRestartOtherTons;
                const std::uint64_t need_88 = good_need_88(g);
                // Restart a paused line when stock dips low, but in austerity/debt only wake ONE
                // line at a time while active supply lags demand (prevents 6-farm ping-pong).
                const bool low_stock =
                    need_monument_mat ||
                    (step == AiDebtStep::None
                         ? !pause_store_at_least(cc, g, kAiRestartQuarters)
                         : (cc.stock_tons(g) < restart_t));
                const bool needs_wakeup =
                    step == AiDebtStep::None || (g < ngoods && active_rate[g] < need_88) ||
                    (g < ngoods && active_cnt[g] == 0u && need_monument_mat) ||
                    (g < ngoods && active_rate[g] == 0u &&
                     cc.stock_tons(g) < kAiStarvationBypassTons);
                const bool toggle_held =
                    tc.ai_improved && memory.held_type(cc, kAiHoldDebtLineToggle, g, tc.tick);
                const bool starvation_emerg =
                    !*on && staple && g < ngoods && active_rate[g] == 0u &&
                    cc.stock_tons(g) < kAiStockCrisisTons;
                if (!*on && low_stock && needs_wakeup && (!toggle_held || starvation_emerg)) {
                    out.push_back(
                        Command{pl.index, SetProductionLineCmd{{b->x, b->y}, g, true}});
                    emit_trace(trace, tc.tick, pl.index, cc.ref, "debt_line_on", b->type.v, b->x,
                               b->y, "");
                    if (tc.ai_improved) {
                        memory.hold(cc, kAiHoldDebtLineToggle, tc.tick + kAiDebtLineDwellTicks, g);
                    }
                    if (g < ngoods) {
                        active_rate[g] += my_rate;
                        ++active_cnt[g];
                    }
                    ++actions;
                    continue;
                }
                if (step == AiDebtStep::None) {
                    // Phase A.5: pause surplus lines even out of debt when pausing saves upkeep
                    // (working > idle) and stock is above floor; always keep at least one active
                    // wood and one active food line running so builds and residents never starve.
                    const bool saves_upkeep =
                        bt->running_cost.size() == kRunningCostValues &&
                        bt->running_cost[kRunningCostWorking] > bt->running_cost[0];
                    const bool keep_one =
                        (g == kGoodsWood && g < ngoods && active_cnt[g] <= 1u) ||
                        (g == kGoodsFood && g < ngoods && active_cnt[g] <= 1u);
                    const bool floor_ok =
                        !keep_one &&
                        (g != kGoodsWood || cc.stock_tons(kGoodsWood) >= kAiMinPauseWoodTons) &&
                        (g != kGoodsFood || cc.stock_tons(kGoodsFood) >= kAiMinPauseFoodTons);
                    if (*on && !toggle_held && surplus && saves_upkeep && floor_ok) {
                        out.push_back(
                            Command{pl.index, SetProductionLineCmd{{b->x, b->y}, g, false}});
                        emit_trace(trace, tc.tick, pl.index, cc.ref, "surplus_line_off", b->type.v,
                                   b->x, b->y, "");
                        if (tc.ai_improved) {
                            memory.hold(cc, kAiHoldDebtLineToggle, tc.tick + kAiDebtLineDwellTicks,
                                        g);
                        }
                        if (g < ngoods) {
                            active_rate[g] = active_rate[g] > my_rate ? active_rate[g] - my_rate : 0u;
                            if (active_cnt[g] > 0u) {
                                --active_cnt[g];
                            }
                        }
                        ++actions;
                    }
                    continue;
                }
                // Austerity/debt excess-capacity check: when bleeding cash, pause redundant
                // producers whose active peers already cover steady demand (with strict hysteresis
                // between restart_t and excess_min_t plus a 90s per-good dwell cooldown), and at
                // step >= Weigh demolish paused redundant or road-orphaned producers.
                const bool core_chain =
                    staple || g == kGoodsLeather || g == kGoodsWool || g == kGoodsHides ||
                    g == kGoodsGrain || g == kGoodsFlour || g == kGoodsMeat;
                // A missing input or a busy cart is not grounds to demolish the last
                // supplier. Only consider an actual inaccessible backlog redundant.
                const bool orphaned_dead =
                    tc.ai_improved && cc.island != nullptr && g < ngoods && total_cnt[g] > 1u &&
                    stalled_pickup(cc, *b, *bt, &tc) && !producer_touches_road(cc, tc, *b);
                const bool excess_active =
                    tc.ai_improved && bleeding && !exported && g < ngoods &&
                    (orphaned_dead ||
                     ((active_cnt[g] > 1u ||
                       (!staple && !need_monument_mat && need_88 == 0u)) &&
                      active_rate[g] >= need_88 + my_rate &&
                      (cc.stock_tons(g) >= excess_min_t || need_88 == 0u)));
                const std::uint32_t min_keep_cnt =
                    (g == kGoodsWood && cc.is_capital &&
                     cc.houses.size() >= kAiCapitalKeepWoodMinHouses)
                        ? kAiDebtMinCapitalForesters
                        : 1u;
                const bool colony_protected = !cc.is_capital && step != AiDebtStep::Demolish;
                const bool excess_idle =
                    tc.ai_improved && bleeding && !exported && !colony_protected && g < ngoods &&
                    bt->cls != RuntimeClass::Mine && bt->cls != RuntimeClass::Quarry &&
                    (orphaned_dead ||
                     ((total_cnt[g] > min_keep_cnt ||
                       (!core_chain && !need_monument_mat && need_88 == 0u)) &&
                      (active_cnt[g] >= 1u || (!need_monument_mat && need_88 == 0u)) &&
                      active_rate[g] >= need_88));
                if (*on) {
                    if ((!surplus && !excess_active) ||
                        (toggle_held && !orphaned_dead && step != AiDebtStep::Demolish)) {
                        continue;
                    }
                    out.push_back(Command{pl.index, SetProductionLineCmd{{b->x, b->y}, g, false}});
                    emit_trace(trace, tc.tick, pl.index, cc.ref, "debt_line_off", b->type.v, b->x,
                               b->y, orphaned_dead ? "orphaned" : (surplus ? "" : "excess_cap"));
                    if (tc.ai_improved) {
                        memory.hold(cc, kAiHoldDebtLineToggle, tc.tick + kAiDebtLineDwellTicks, g);
                    }
                    if (g < ngoods) {
                        active_rate[g] = active_rate[g] > my_rate ? active_rate[g] - my_rate : 0u;
                        if (active_cnt[g] > 0u) {
                            --active_cnt[g];
                        }
                    }
                    ++actions;
                    continue;
                }
                if (step == AiDebtStep::SwitchOff || (!surplus && !excess_idle)) {
                    continue;
                }
                // For dual-line buildings (SmallFarm), only demolish once ALL lines are off.
                bool all_lines_off = true;
                for (std::size_t li = 0; li < bt->output_goods.size(); ++li) {
                    if (const auto lon = line_switched_on(b->payload, li);
                        lon.has_value() && *lon) {
                        all_lines_off = false;
                        break;
                    }
                }
                if (!all_lines_off) {
                    continue;
                }
                // Switched off and still in surplus/excess: demolish when that beats idle upkeep,
                // or from the last step when no other city needs the good either.
                const auto idle = bt->running_cost.size() == kRunningCostValues
                                      ? static_cast<std::int64_t>(bt->running_cost[0])
                                      : std::int64_t{0};
                bool needed = false;
                for (const CityCensus& other : cities) {
                    if (&other != &cc && other.city != nullptr &&
                        !store_at_least(other, g, kAiNeedQuarters)) {
                        needed = true;
                    }
                }
                if (excess_idle ||
                    ai_demolish_beats_idle(idle, static_cast<std::int64_t>(bt->cost_gold)) ||
                    (step == AiDebtStep::Demolish && !needed)) {
                    out.push_back(Command{pl.index, DemolishCmd{cc.ref, {{b->x, b->y}}}});
                    emit_trace(trace, tc.tick, pl.index, cc.ref, "debt_demolish", b->type.v, b->x,
                               b->y,
                               excess_idle ? "excess_cap" : (needed ? "idle_cost" : "unneeded"));
                    if (tc.ai_improved) {
                        memory.hold(cc, kAiHoldDebtDemolish, tc.tick + kAiLockTicks, b->type.v);
                    }
                    for (const GoodsId og : bt->output_goods) {
                        if (og < ngoods && total_cnt[og] > 0u) {
                            --total_cnt[og];
                        }
                    }
                    ++actions;
                    break;
                }
            }
        }
    }
    if (step == AiDebtStep::None || cities.empty()) {
        return;
    }

    // Garrison soldiers beyond what the capital keeps go home.
    const std::uint32_t keep = wanted_garrison(prof, cities[0]);
    std::uint32_t soldiers = 0;
    for (const Slot si : sw.figures().non_wildlife_slots) {
        if (!room()) {
            break;
        }
        const auto& sl = sw.figures().list.slots[si];
        if (sl.has_value() && !sl->expiry_stamp.has_value() && !sl->nav.has_value() &&
            !sl->parent.valid() && sl->owner == pl.index && sl->job == kJobSoldierPatrol) {
            if (++soldiers > keep) {
                out.push_back(Command{pl.index, make_dismiss_unit_cmd({sl->id})});
                emit_trace(trace, tc.tick, pl.index, cities[0].ref, "debt_dismiss", sl->kind, 0, 0,
                           "");
                ++actions;
            }
        }
    }

    // In improved-mode peacetime austerity (step >= Weigh), demolish non-revenue military overhead
    // (Watchtowers, Cannon Towers, Fortresses, Weapon Smiths) so bleeding economies stop burning
    // pure defense upkeep while at peace with all human/AI rivals.
    if (tc.ai_improved && bleeding && step >= AiDebtStep::Weigh && room()) {
        bool at_war_rival = false;
        for (const Relation& r : pl.relations) {
            if (r.war != 0) {
                const Player* op = sw.players().find(r.other);
                if (op != nullptr && op->state == PlayerState::Alive &&
                    is_human_or_ai_kind(op->kind)) {
                    at_war_rival = true;
                    break;
                }
            }
        }
        if (!at_war_rival) {
            // Also scuttle excess idle peacetime ships (keeping at least 1 trader) so a bleeding
            // 1-city AI doesn't sink to bankruptcy paying upkeep for 4 idle ships parked offshore.
            std::uint32_t live_traders = 0u;
            for (const Slot si : sw.figures().non_wildlife_slots) {
                const auto& sl = sw.figures().list.slots[si];
                if (sl.has_value() && !sl->expiry_stamp.has_value() && sl->nav.has_value() &&
                    sl->owner == pl.index && !is_warship_kind(sl->kind)) {
                    ++live_traders;
                }
            }
            for (const Slot si : sw.figures().non_wildlife_slots) {
                if (!room()) {
                    break;
                }
                const auto& sl = sw.figures().list.slots[si];
                if (!sl.has_value() || sl->expiry_stamp.has_value() || !sl->nav.has_value() ||
                    sl->owner != pl.index || sl->parent.valid() || sl->freight.has_value() ||
                    sl->nav->order.has_value()) {
                    continue;
                }
                const bool is_ws = is_warship_kind(sl->kind);
                if (!is_ws && live_traders <= std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(cities.size()))) {
                    continue;
                }
                const bool empty_holds = std::all_of(
                    sl->holds.begin(), sl->holds.end(),
                    [](const ShipHold& h) { return h.amount_88 == 0u; });
                const auto cit = sw.figures().children.find(sl->id);
                const bool no_crew = (cit == sw.figures().children.end() || cit->second.empty());
                if (!empty_holds || !no_crew) {
                    continue;
                }
                out.push_back(Command{pl.index, make_dismiss_unit_cmd({sl->id})});
                emit_trace(trace, tc.tick, pl.index, cities[0].ref, "debt_scuttle_ship", sl->kind,
                           0, 0, is_ws ? "idle_warship" : "excess_trader");
                if (!is_ws && live_traders > 0u) {
                    --live_traders;
                }
                ++actions;
            }
            for (const CityCensus& cc : cities) {
                if (cc.city == nullptr || !room()) {
                    continue;
                }
                for (const auto& list : cc.city->index.lists) {
                    for (const auto& slot : list.slots) {
                        if (!slot.has_value() || !room()) {
                            continue;
                        }
                        const std::uint32_t tid = slot->type.v;
                        const bool mil = (tid == kTypeWatchtower || tid == kTypeGuardTower ||
                                          tid == kTypeCannonTower || tid == kTypeSmallFortress ||
                                          tid == kTypeMedFortress || tid == kTypeWeaponSmithSmall);
                        if (!mil) {
                            continue;
                        }
                        out.push_back(
                            Command{pl.index, DemolishCmd{cc.ref, {{slot->x, slot->y}}}});
                        emit_trace(trace, tc.tick, pl.index, cc.ref, "debt_demolish", tid,
                                   slot->x, slot->y, "peacetime_mil");
                        memory.hold(cc, kAiHoldDebtDemolish, tc.tick + kAiLockTicks, tid);
                        ++actions;
                        break;
                    }
                }
            }
        }
    }

    // The last step: still losing gold, the player gives up the city that loses the most, never
    // the capital (cities[0]); all its buildings go.
    std::vector<const CityAccounts*> accounts;
    for (const CityCensus& cc : cities) {
        accounts.push_back(cc.city != nullptr ? &cc.city->accounts : nullptr);
    }
    if (step != AiDebtStep::Demolish || cities.size() < kAiMinCitiesToGiveUp ||
        ai_operating_gold_per_minute(accounts, std::uint64_t{pl.upkeep_a} + pl.upkeep_b, tc.cfg) >=
            0) {
        return;
    }
    const CityCensus* worst = nullptr;
    std::int64_t worst_loss = 0;
    for (std::size_t i = 1; i < cities.size(); ++i) {
        if (cities[i].city == nullptr ||
            city_is_vital_colony(sw, pl.index, cities[0], cities[i])) {
            continue;
        }
        const std::int64_t loss = city_loss_per_minute(tc, *cities[i].city);
        if (loss > worst_loss) {
            worst_loss = loss;
            worst = &cities[i];
        }
    }
    if (worst == nullptr) {
        return;
    }
    give_up_city(tc, pl, *worst, memory, out, trace, "debt_give_up_city");
}

void run_ai_trade_buffers(const TickContext& tc, const Player& pl, const CityCensus& cc,
                          AiMemoryTurn& memory, std::vector<Command>& out, AiTraceSink* trace) {
    const City& city = *cc.city;
    const auto elapsed = static_cast<std::uint16_t>(tc.t - city.accounts.stamp);
    if (city.trade_lists.size() <= kSellList || tc.cfg.economy.period == 0u ||
        elapsed * kAiUseMinShareOfPeriod < tc.cfg.economy.period) {
        return;
    }
    const std::uint32_t capacity_tons = city.stock.capacity / kTon;
    std::uint32_t sent = 0;
    for (std::uint32_t list = 0; list <= kSellList; ++list) {
        if (list == kSellList && tc.ai_improved && (pl.flags_a0 & kAiTemporaryController) != 0u) {
            continue;
        }
        const std::vector<TradeEntry>& entries = city.trade_lists[list];
        for (std::uint32_t i = 0; i < entries.size() && sent < kAiDebtActionsPerTurn; ++i) {
            const TradeEntry& e = entries[i];
            if (e.goods < tc.cfg.billed_goods_first || e.goods > tc.cfg.billed_goods_last ||
                e.goods >= city.billed.size() ||
                (list != kSellList && tc.mission != nullptr &&
                 tc.mission->offers_to_buy(pl.index, e.goods))) {
                continue;
            }
            // Steady-state tons a minute in 8.8 (Phase A.1 demand model): avoids 4-second
            // billing burst spikes that cranked buy/sell buffers to full warehouse capacity.
            const std::uint64_t use = effective_demand_88(cc, tc, pl, e.goods);
            const std::uint32_t floor =
                list == kSellList && tc.ai_improved ? sale_floor_tons(cc, e.goods) : 0u;
            const std::uint32_t buffer =
                std::max(floor, ai_trade_buffer_tons(use, kAiTraderVisitTicks, capacity_tons));
            const std::uint32_t now = e.amount_88 / kTon;
            // Raised at once; lowered only once the buffer stayed at half or less for a quiet
            // window: the inhabitants ask in bursts, and a buffer too large costs less than an
            // empty store.
            const bool raise = buffer >= now + kAiBufferStepTons;
            if (raise) {
                memory.hold(cc, kAiHoldBuffer, tc.tick + kAiBufferHoldTicks, e.goods);
            }
            const bool lower =
                !raise && buffer * kAiBufferLowerDiv <= now &&
                memory.window_passed(cc, kAiHoldBuffer, e.goods, tc.tick, kAiBufferHoldTicks);
            if (raise || lower) {
                SetTradeSlotCmd cmd;
                cmd.city = cc.ref;
                cmd.list = list;
                cmd.index = i;
                cmd.goods = e.goods;
                cmd.amount_88 = buffer * kTon;
                cmd.price = e.price;
                out.push_back(Command{pl.index, cmd});
                emit_trace(trace, tc.tick, pl.index, cc.ref, "trade_buffer", e.goods,
                           static_cast<std::int32_t>(buffer), static_cast<std::int32_t>(now),
                           list == kSellList ? "sell" : "buy");
                ++sent;
            }
            // A good's warehouse setting that names no entry is linked to this one, as the trade
            // menu links it (a good on both lists keeps the link it has).
            if (e.goods < city.goods.size() && city.goods[e.goods].list_index < 0 &&
                sent < kAiDebtActionsPerTurn) {
                out.push_back(
                    Command{pl.index,
                            SetTradeFlagCmd{cc.ref, static_cast<std::uint16_t>(list), e.goods, i}});
                ++sent;
            }
        }
    }
}

} // namespace anno::sim::ai_detail
