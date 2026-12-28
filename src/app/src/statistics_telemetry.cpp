#include <anno/app/statistics_telemetry.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <set>

#include <anno/app/balance_rows.hpp>
#include <anno/app/status_icons.hpp>
#include <anno/sim/house_transition.hpp>
#include <anno/ui/i18n.hpp>

namespace anno::app {

namespace {

constexpr float kTonF = 256.0f;

std::string friendly_good_name(sim::GoodsId g, const sim::TypeRegistry& types) {
    if (g == 0u) {
        return {};
    }
    const auto* gi = types.goods(g);
    if (gi == nullptr || gi->name.empty() || gi->name == "UNUSED") {
        return {};
    }
    return localized_good_name(types, g);
}

std::uint8_t good_category(sim::GoodsId g) {
    if (g >= 46u && g <= 53u) {
        return 2u; // Military/Weapons
    }
    if (g >= 26u && g <= 39u) {
        return 1u; // Needs/Luxury
    }
    return 0u; // Raw/Construction
}

const char* tier_label(std::uint8_t t) {
    const bool de = ui::is_german();
    switch (t) {
    case 0: return de ? "Pioniere" : "Pioneers";
    case 1: return de ? "Siedler" : "Settlers";
    case 2: return de ? "B\xC3\xBCrger" : "Citizens";
    case 3: return de ? "Kaufleute" : "Merchants";
    case 4: return de ? "Aristokraten" : "Aristocrats";
    default: return de ? "Bewohner" : "Residents";
    }
}

} // namespace

std::string city_display_name(const sim::Island& isl, const sim::City& city, std::size_t idx) {
    if (!city.name.empty()) {
        std::string s(city.name.begin(), city.name.end());
        while (!s.empty() && s.back() == '\0') {
            s.pop_back();
        }
        if (!s.empty()) {
            return s;
        }
    }
    return (ui::is_german() ? "Insel #" : "Island #") + std::to_string(isl.index.v + 1) + " (C" +
           std::to_string(idx + 1) + ")";
}

ui::StatsCityFinanceRow city_finance_row(const sim::CityAccounts& a, const sim::SimConfig& cfg) {
    // Same per-city truncation as the live HE status page. The enhanced economy books a sale
    // as a credit, a purchase as a debit and both property buckets once (city_booking.cpp).
    const auto shown = [&](std::uint64_t raw) {
        return displayed_booking_stat(raw, cfg.upkeep_slices, cfg.stat_decay_den).value_or(0);
    };
    ui::StatsCityFinanceRow row;
    row.sales = shown(a.sales);
    row.trade_sales = shown(a.trade_sales);
    row.trade_purchases = shown(a.trade_purchases);
    row.civil_upkeep = static_cast<std::int64_t>(a.civil_cost);
    row.military_upkeep = static_cast<std::int64_t>(a.military_cost);
    row.net_balance = row.sales + row.trade_sales - row.trade_purchases - row.civil_upkeep -
                      row.military_upkeep;
    return row;
}

void StatisticsTracker::sample(const sim::World& w, sim::PlayerId player) {
    const std::uint64_t now_sec = w.clock().game_seconds();
    if (has_sampled_ && now_sec < last_sample_sec_) {
        clear();
    }
    if (has_sampled_ && now_sec < last_sample_sec_ + kSampleIntervalSec) {
        return;
    }
    has_sampled_ = true;
    last_sample_sec_ = now_sec;

    Sample s;
    s.game_seconds = now_sec;
    if (const auto* pl = w.players().find(player); pl != nullptr) {
        s.gold = pl->money;
        s.net_balance = -player_unit_upkeep(*pl);
    }
    for (const auto& oi : w.islands()) {
        if (!oi.has_value()) {
            continue;
        }
        for (const auto& oc : oi->cities) {
            if (!oc.has_value() || oc->owner != player) {
                continue;
            }
            CitySample cs;
            cs.ref = sim::CityRef{oi->index, oc->number};
            std::int64_t pop = 0;
            for (const auto& list : oc->index.lists) {
                for (const auto& sl : list.slots) {
                    if (!sl.has_value()) {
                        continue;
                    }
                    if (const auto* h = std::get_if<sim::House>(&sl->payload)) {
                        pop += static_cast<std::int64_t>(h->residents_64 / 64);
                    }
                }
            }
            cs.population = pop;
            cs.net_balance = city_finance_row(oc->accounts, w.config()).net_balance;
            cs.stock_88 = oc->stock.stock;
            s.total_pop += pop;
            s.net_balance += cs.net_balance;
            s.cities.push_back(std::move(cs));
        }
    }
    samples_.push_back(std::move(s));
    while (samples_.size() > kMaxSamples) {
        samples_.pop_front();
    }
}

ui::StatisticsHudView
build_statistics_hud(const sim::World& w, sim::PlayerId player, const StatisticsTracker& tracker,
                     int city_filter, std::uint32_t horizon_min,
                     const std::map<std::uint32_t, std::string>& building_names) {
    ui::StatisticsHudView out;
    out.populated = true;
    out.horizon_min = std::clamp<std::uint32_t>(horizon_min, 1u, 60u);

    const auto* pl = w.players().find(player);
    out.gold = pl != nullptr ? pl->money : 0;
    const std::uint32_t player_flags = pl != nullptr ? pl->flags : 0u;
    const bool enhanced = w.rules().forestry_claim_hygiene;

    struct OwnCityPtr {
        sim::CityRef ref;
        const sim::Island* isl = nullptr;
        const sim::City* city = nullptr;
        std::string name;
    };
    std::vector<OwnCityPtr> own_cities;
    for (const auto& oi : w.islands()) {
        if (!oi.has_value()) {
            continue;
        }
        for (const auto& oc : oi->cities) {
            if (!oc.has_value() || oc->owner != player) {
                continue;
            }
            const std::string cname = city_display_name(*oi, *oc, own_cities.size());
            out.city_names.push_back(cname);
            own_cities.push_back(OwnCityPtr{sim::CityRef{oi->index, oc->number}, &*oi, &*oc, cname});
        }
    }

    if (city_filter < 0 || city_filter >= static_cast<int>(own_cities.size())) {
        city_filter = -1;
    }
    out.city_filter = city_filter;
    const auto unit_cost = pl != nullptr ? player_unit_upkeep(*pl) : 0;
    out.empire_net_per_min = -unit_cost;
    out.player_upkeep_per_min = city_filter < 0 ? unit_cost : 0;

    const std::size_t n_goods = w.config().warehouse_goods;
    struct GoodAccum {
        std::uint64_t stock_88 = 0;
        std::uint32_t capacity_tons = 0;
        double prod_live_tpm = 0.0;
        double prod_max_tpm = 0.0;
        double cons_wshp_tpm = 0.0;
        double cons_pop_tpm = 0.0;
        std::uint32_t prod_cnt = 0;
        std::uint32_t blk_in = 0;
        std::uint32_t blk_full = 0;
        double eff_sum = 0.0;
    };
    std::vector<GoodAccum> gacc(n_goods);

    // Per-tier accumulators
    struct TierAccum {
        std::uint32_t houses = 0;
        std::int64_t residents = 0;
        std::int64_t max_residents = 0;
        std::int64_t happy_sum = 0;
        std::uint32_t happy_cnt = 0;
        std::map<sim::GoodsId, std::pair<double, std::uint32_t>> need_score; // ware -> {sum_pct, cnt}
        std::map<sim::GoodsId, std::uint32_t> unmet_house_count;
        std::uint32_t total_needy_houses = 0;
        std::vector<ui::StatsNeedyHouse> needy_houses;
    };
    std::array<TierAccum, 5> tacc{};

    // Building type accumulators
    struct BldgAccum {
        sim::TypeId type{0};
        std::uint32_t count = 0;
        std::uint32_t active = 0;
        std::uint32_t paused = 0;
        std::uint32_t blk_in = 0;
        std::uint32_t blk_full = 0;
        std::uint32_t blk_local_full = 0;
        std::uint32_t blk_wh_full = 0;
        double eff_sum = 0.0;
        std::uint32_t eff_cnt = 0;
        std::int64_t upkeep = 0;
        sim::GoodsId out_good = 0;
        double live_tpm = 0.0;
        sim::GoodsId out_good2 = 0;
        double live_tpm2 = 0.0;
    };
    std::map<std::uint32_t, BldgAccum> bacc;

    const auto& types = w.types();
    const auto groups_h = types.house_groups();
    const auto derived_h = types.derived_groups();
    const auto pop_roles = types.population_roles();

    for (std::size_t ci_idx = 0; ci_idx < own_cities.size(); ++ci_idx) {
        const auto& oc = own_cities[ci_idx];
        const sim::City& city = *oc.city;
        const bool in_scope = (city_filter < 0 || city_filter == static_cast<int>(ci_idx));

        // City-level finances (always collect city_finances table; sum into header only if in_scope)
        auto cfr = city_finance_row(city.accounts, w.config());
        cfr.ref = oc.ref;
        cfr.name = oc.name;
        cfr.capacity_tons = city.stock.capacity / 256u;
        out.empire_net_per_min += cfr.net_balance;

        std::int64_t city_happy_sum = 0;
        std::uint32_t city_happy_cnt = 0;

        if (in_scope) {
            const std::uint32_t cap_t = city.stock.capacity / 256u;
            for (std::size_t g = 0; g < n_goods && g < city.stock.stock.size(); ++g) {
                gacc[g].stock_88 += city.stock.stock[g];
                gacc[g].capacity_tons += cap_t;
            }
            out.sales_per_min += cfr.sales;
            out.trade_sales_per_min += cfr.trade_sales;
            out.trade_purchases_per_min += cfr.trade_purchases;
            out.civil_upkeep_per_min += cfr.civil_upkeep;
            out.military_upkeep_per_min += cfr.military_upkeep;
        }

        for (const auto& list : city.index.lists) {
            for (const auto& sl : list.slots) {
                if (!sl.has_value()) {
                    continue;
                }
                const auto* bt = types.find(sl->type);
                if (bt == nullptr) {
                    continue;
                }

                // Houses: count population, tier stats, happiness & live consumption
                if (const auto* hh = std::get_if<sim::House>(&sl->payload)) {
                    const std::int64_t res = static_cast<std::int64_t>(hh->residents_64 / 64);
                    cfr.population += res;
                    const auto hgrp = sim::house_group(w.config(), bt->prodtype);
                    const std::uint32_t tier = std::min<std::uint32_t>(hgrp.value_or(0u), 4u);
                    if (in_scope) {
                        out.scoped_population += res;
                        auto& ta = tacc[tier];
                        ++ta.houses;
                        ta.residents += res;
                        if (tier < groups_h.size()) {
                            ta.max_residents += groups_h[tier].wohnmax;
                        }
                    }
                    if (hh->e > 0 && tier < groups_h.size() && tier < derived_h.size()) {
                        const auto& hg = groups_h[tier];
                        const auto& dg = derived_h[tier];
                        std::int64_t need_sum = 0;
                        std::uint32_t need_n = 0;
                        double house_worst_pct = 99.0;
                        sim::GoodsId house_worst_ware = 0;
                        for (std::size_t j = 0; j < hg.needs.size() && j < hh->stock.size(); ++j) {
                            const auto& nd = hg.needs[j];
                            if (nd.menge == 0) {
                                continue;
                            }
                            const auto* gi = types.goods(nd.ware);
                            const std::uint32_t stg = gi != nullptr ? gi->bau_first : 0u;
                            if (stg < 32u && ((player_flags >> stg) & 1u) == 0u) {
                                continue;
                            }
                            const std::int64_t denom =
                                std::max<std::int64_t>(1, static_cast<std::int64_t>(hh->e) * nd.menge);
                            const std::int64_t sc =
                                std::clamp<std::int64_t>((1536LL * hh->stock[j]) / denom, 0, 128);
                            const double pct = static_cast<double>(sc) * (100.0 / 128.0);
                            if (nd.force) {
                                need_sum += static_cast<std::int64_t>(pct);
                                ++need_n;
                            }
                            if (pct < house_worst_pct) {
                                house_worst_pct = pct;
                                house_worst_ware = nd.ware;
                            }
                            if (in_scope) {
                                auto& ns = tacc[tier].need_score[nd.ware];
                                ns.first += pct;
                                ++ns.second;
                                if (pct < 85.0) {
                                    ++tacc[tier].unmet_house_count[nd.ware];
                                }

                                // Exact live good consumption (t/min): house decays stock/128 every 5s
                                // (12 steps/min), 16 house-units per 1 city-8.8 unit -> stock / 43690.67
                                if (j < dg.goods_end && nd.ware < n_goods) {
                                    gacc[nd.ware].cons_pop_tpm +=
                                        static_cast<double>(hh->stock[j]) / 43690.6667;
                                } else if (nd.ware == pop_roles.tavern_goods &&
                                           pop_roles.tavern_alias_goods < n_goods) {
                                    gacc[pop_roles.tavern_alias_goods].cons_pop_tpm +=
                                        static_cast<double>(hh->stock[j]) / 43690.6667;
                                }
                            }
                        }
                        if (need_n > 0) {
                            const std::int64_t h_pct = need_sum / static_cast<std::int64_t>(need_n);
                            city_happy_sum += h_pct;
                            ++city_happy_cnt;
                            if (in_scope) {
                                tacc[tier].happy_sum += h_pct;
                                ++tacc[tier].happy_cnt;
                                if (house_worst_ware != 0 && (house_worst_pct < 85.0 || h_pct < 85)) {
                                    ++tacc[tier].total_needy_houses;
                                    ui::StatsNeedyHouse nh;
                                    nh.id = sl->id;
                                    nh.city_name = oc.name;
                                    nh.tile_x = sl->x + static_cast<std::int32_t>(
                                                            bt != nullptr ? bt->width / 2u : 1u);
                                    nh.tile_y = sl->y + static_cast<std::int32_t>(
                                                            bt != nullptr ? bt->height / 2u : 1u);
                                    nh.happiness_pct = static_cast<int>(h_pct);
                                    nh.missing_ware = house_worst_ware;
                                    if (const std::string gn = friendly_good_name(house_worst_ware, types);
                                        !gn.empty()) {
                                        nh.missing_need = gn;
                                    } else if (const auto* gi = types.goods(house_worst_ware)) {
                                        nh.missing_need = gi->name;
                                    }
                                    tacc[tier].needy_houses.push_back(std::move(nh));
                                }
                            }
                        }
                    }
                    continue;
                }

                if (!in_scope) {
                    continue;
                }

                // Production buildings & workshops — count each distinct building & upkeep ONCE
                // while keeping secondary outputs and local-vs-warehouse blockage explicit (U-09).
                auto wh_full_for = [&](sim::GoodsId og) -> bool {
                    return og > 0u && og < city.stock.stock.size() && city.stock.capacity > 0u &&
                           city.stock.stock[og] >= city.stock.capacity;
                };
                auto add_bldg = [&](bool is_active, bool is_paused, bool blk_in, bool blk_local,
                                    bool blk_wh, double eff_pct, double live_out_tpm,
                                    sim::GoodsId primary_out, double live_out_tpm2 = 0.0,
                                    sim::GoodsId secondary_out = 0u,
                                    std::optional<bool> billed_active = std::nullopt) {
                    auto& ba = bacc[bt->id.v];
                    ba.type = bt->id;
                    ++ba.count;
                    const bool blk_full = blk_local || blk_wh;
                    if (is_active) ++ba.active;
                    if (is_paused) ++ba.paused;
                    if (blk_in) ++ba.blk_in;
                    if (blk_full) ++ba.blk_full;
                    if (blk_local) ++ba.blk_local_full;
                    if (blk_wh) ++ba.blk_wh_full;
                    ba.eff_sum += eff_pct;
                    ++ba.eff_cnt;
                    ba.out_good = primary_out;
                    ba.live_tpm += live_out_tpm;
                    if (secondary_out != 0u) {
                        ba.out_good2 = secondary_out;
                        ba.live_tpm2 += live_out_tpm2;
                    }
                    // Review #13: match city_booking.cpp building_cost() — enabled buildings
                    // pay active running_cost[1] even while suspended.
                    const bool charge_active = billed_active.value_or(!is_paused);
                    if (bt->running_cost.size() >= 2u) {
                        ba.upkeep += static_cast<std::int64_t>(
                            charge_active ? bt->running_cost[1] : bt->running_cost[0]);
                    } else if (bt->running_cost.size() == 1u) {
                        ba.upkeep += static_cast<std::int64_t>(bt->running_cost[0]);
                    }
                };

                if (const auto* ws = std::get_if<sim::Workshop>(&sl->payload)) {
                    const bool paused = !ws->switched_on || ws->suspended;
                    const bool blk_in = !paused && ws->blocked && ws->status.code == sim::Status::MissingInput;
                    const std::uint32_t cap0 =
                        (bt->has_prod && !bt->prod.capacity.empty()) ? bt->prod.capacity[0] : 0u;
                    const bool blk_full = !paused && cap0 > 0u && !ws->out.empty() && ws->out[0] >= cap0;
                    const sim::GoodsId og = !bt->output_goods.empty() ? bt->output_goods[0] : 0u;
                    const bool blk_wh = blk_full && wh_full_for(og);
                    const bool blk_loc = blk_full && !blk_wh;
                    const double max_out =
                        bt->has_prod
                            ? (static_cast<double>(sim::production_nominal_rate_88(bt->prod, 0u)) /
                               kTonF)
                            : 0.0;
                    const std::uint32_t act = !ws->activity.empty() ? ws->activity[0] : 0u;
                    const double live_out =
                        paused ? 0.0
                               : std::min(max_out, (static_cast<double>(act) / 1024.0) * 60.0 / kTonF);
                    const double ratio = (max_out > 1e-6) ? std::clamp(live_out / max_out, 0.0, 1.0) : 0.0;
                    if (og > 0 && og < n_goods) {
                        gacc[og].prod_live_tpm += live_out;
                        gacc[og].prod_max_tpm += max_out;
                        ++gacc[og].prod_cnt;
                        if (blk_in) ++gacc[og].blk_in;
                        if (blk_full) ++gacc[og].blk_full;
                        gacc[og].eff_sum += ratio * 100.0;
                    }
                    if (!paused && bt->has_prod) {
                        for (std::size_t i = 0;
                             i < bt->input_goods.size() && i < bt->prod.input_per_step.size(); ++i) {
                            const sim::GoodsId ig = bt->input_goods[i];
                            if (ig > 0 && ig < n_goods) {
                                const double max_in =
                                    static_cast<double>(bt->prod.input_per_step[i]) * 60.0 / kTonF;
                                gacc[ig].cons_wshp_tpm += max_in * ratio;
                            }
                        }
                    }
                    add_bldg(!paused && !blk_in && !blk_full, paused, blk_in, blk_loc, blk_wh,
                             ratio * 100.0, live_out, og, 0.0, 0u, ws->switched_on);
                } else if (const auto* ww = std::get_if<sim::WeaponsWorkshop>(&sl->payload)) {
                    const bool paused = ww->suspended;
                    const bool blk_in = !paused && ww->blocked && ww->status.code == sim::Status::MissingInput;
                    const bool any_line_switched = std::any_of(
                        ww->line_on.begin(), ww->line_on.end(), [](bool x) { return x; });
                    double tot_live = 0.0, tot_max = 0.0;
                    sim::GoodsId primary = !bt->output_goods.empty() ? bt->output_goods[0] : 0u;
                    sim::GoodsId secondary = bt->output_goods.size() >= 2u ? bt->output_goods[1] : 0u;
                    double live0 = 0.0, live1 = 0.0;
                    bool any_wh_full = false, any_loc_full = false, any_line_active = false;
                    std::size_t n_working = 0;
                    for (std::size_t j = 0; j < ww->out.size() && j < bt->output_goods.size(); ++j) {
                        const bool on = (j < ww->line_on.size() ? ww->line_on[j] : true) &&
                                        (j < ww->unlocked.size() ? ww->unlocked[j] : true);
                        if (on) ++n_working;
                    }
                    const double share = n_working > 0u ? (1.0 / static_cast<double>(n_working)) : 0.0;
                    for (std::size_t j = 0; j < ww->out.size() && j < bt->output_goods.size(); ++j) {
                        const sim::GoodsId og = bt->output_goods[j];
                        if (og == 0 || og >= n_goods) {
                            continue;
                        }
                        const bool on = !paused &&
                                        (j < ww->line_on.size() ? ww->line_on[j] : true) &&
                                        (j < ww->unlocked.size() ? ww->unlocked[j] : true);
                        const double max_o =
                            (on && bt->has_prod)
                                ? (static_cast<double>(sim::production_nominal_rate_88(bt->prod, j)) *
                                   share / kTonF)
                                : 0.0;
                        const std::uint32_t act = j < ww->activity.size() ? ww->activity[j] : 0u;
                        const double live_o =
                            !on ? 0.0
                                : std::min(max_o, (static_cast<double>(act) / 2048.0) * 60.0 / kTonF);
                        const std::uint32_t cap_j =
                            (bt->has_prod && j < bt->prod.capacity.size() && bt->prod.capacity[j] > 0u)
                                ? bt->prod.capacity[j]
                                : ((bt->has_prod && !bt->prod.capacity.empty())
                                       ? bt->prod.capacity[0]
                                       : 0u);
                        const bool loc_full_j = on && cap_j > 0u && ww->out[j] >= cap_j;
                        const bool wh_full_j = loc_full_j && wh_full_for(og);
                        if (loc_full_j && !wh_full_j) any_loc_full = true;
                        if (wh_full_j) any_wh_full = true;
                        if (on && !loc_full_j && !blk_in) any_line_active = true;
                        gacc[og].prod_live_tpm += live_o;
                        gacc[og].prod_max_tpm += max_o;
                        if (on) {
                            ++gacc[og].prod_cnt;
                            if (blk_in) ++gacc[og].blk_in;
                            if (loc_full_j) ++gacc[og].blk_full;
                            gacc[og].eff_sum +=
                                (max_o > 1e-6) ? std::clamp(live_o / max_o, 0.0, 1.0) * 100.0 : 0.0;
                        }
                        if (j == 0u) live0 = live_o;
                        else if (j == 1u) live1 = live_o;
                        tot_live += live_o;
                        tot_max += max_o;
                    }
                    const double ratio = (tot_max > 1e-6) ? std::clamp(tot_live / tot_max, 0.0, 1.0) : 0.0;
                    if (!paused && n_working > 0u && bt->has_prod) {
                        for (std::size_t i = 0;
                             i < bt->input_goods.size() && i < bt->prod.input_per_step.size(); ++i) {
                            const sim::GoodsId ig = bt->input_goods[i];
                            if (ig > 0 && ig < n_goods) {
                                const double max_in =
                                    static_cast<double>(bt->prod.input_per_step[i]) * 60.0 / kTonF;
                                gacc[ig].cons_wshp_tpm += max_in * ratio;
                            }
                        }
                    }
                    add_bldg(any_line_active, paused || n_working == 0u,
                             blk_in, any_loc_full, any_wh_full, ratio * 100.0,
                             secondary != 0u ? live0 : tot_live, primary, live1, secondary,
                             any_line_switched);
                } else if (const auto* fm = std::get_if<sim::Farm>(&sl->payload)) {
                    const bool paused = !fm->switched_on || fm->suspended;
                    const auto fdiag = diagnose_farm_live(w, oc.isl, *sl, *bt, *fm, false);
                    const bool blk_in = !paused &&
                                        (fdiag.kind == FarmDiagKind::MissingResource ||
                                         fdiag.kind == FarmDiagKind::Inaccessible ||
                                         fdiag.kind == FarmDiagKind::Reserved);
                    const std::uint32_t cap0 =
                        (bt->has_prod && !bt->prod.capacity.empty()) ? bt->prod.capacity[0] : 0u;
                    const bool blk_full = !paused && cap0 > 0u && fm->out >= cap0;
                    const sim::GoodsId og = !bt->output_goods.empty() ? bt->output_goods[0] : 0u;
                    const bool blk_wh = blk_full && wh_full_for(og);
                    const bool blk_loc = blk_full && !blk_wh;
                    const double max_out =
                        bt->has_prod
                            ? (static_cast<double>(sim::production_nominal_rate_88(bt->prod, 0u)) /
                               kTonF)
                            : 0.0;
                    const double live_out =
                        paused ? 0.0
                               : std::min(max_out, (static_cast<double>(fm->activity) / 4096.0) * 60.0 / kTonF);
                    const double ratio = (max_out > 1e-6) ? std::clamp(live_out / max_out, 0.0, 1.0) : 0.0;
                    if (og > 0 && og < n_goods) {
                        gacc[og].prod_live_tpm += live_out;
                        gacc[og].prod_max_tpm += max_out;
                        ++gacc[og].prod_cnt;
                        if (blk_in) ++gacc[og].blk_in;
                        if (blk_full) ++gacc[og].blk_full;
                        gacc[og].eff_sum += ratio * 100.0;
                    }
                    add_bldg(!paused && !blk_in && !blk_full, paused, blk_in, blk_loc, blk_wh,
                             ratio * 100.0, live_out, og, 0.0, 0u, fm->switched_on);
                } else if (const auto* sf = std::get_if<sim::SmallFarm>(&sl->payload)) {
                    // Review #13: evaluate each SmallFarm output line independently from its own
                    // raw stock, local buffer (production.cpp uses capacity[0] for all lines), and
                    // on-flag instead of sharing the final line's sf->blocked across both goods.
                    const bool any_on = std::any_of(sf->line_on.begin(), sf->line_on.end(),
                                                    [](bool x) { return x; });
                    const bool paused = !any_on || sf->suspended;
                    double tot_live = 0.0, tot_max = 0.0;
                    const sim::GoodsId primary = !bt->output_goods.empty() ? bt->output_goods[0] : 0u;
                    const sim::GoodsId secondary = bt->output_goods.size() >= 2u ? bt->output_goods[1] : 0u;
                    double live0 = 0.0, live1 = 0.0;
                    bool any_active_line = false;
                    bool any_missing_in = false;
                    bool any_loc_full = false;
                    bool any_wh_full = false;
                    const std::uint32_t shared_cap =
                        (bt->has_prod && !bt->prod.capacity.empty()) ? bt->prod.capacity[0] : 0u;
                    for (std::size_t j = 0; j < sf->out.size() && j < bt->output_goods.size(); ++j) {
                        const sim::GoodsId og = bt->output_goods[j];
                        if (og == 0 || og >= n_goods) continue;
                        const bool on = !paused && (j < sf->line_on.size() ? sf->line_on[j] : true);
                        const double max_o =
                            (on && bt->has_prod)
                                ? (static_cast<double>(sim::production_nominal_rate_88(bt->prod, j)) /
                                   kTonF)
                                : 0.0;
                        const std::uint32_t act = j < sf->activity.size() ? sf->activity[j] : 0u;
                        const double live_o =
                            !on ? 0.0
                                : std::min(max_o, (static_cast<double>(act) / 4096.0) * 60.0 / kTonF);
                        const std::uint32_t cap_j =
                            (bt->has_prod && j < bt->prod.capacity.size() && bt->prod.capacity[j] > 0u)
                                ? bt->prod.capacity[j]
                                : shared_cap;
                        const bool loc_full_j = on && cap_j > 0u && sf->out[j] >= cap_j;
                        const std::uint32_t need_j =
                            (bt->has_prod && j < bt->prod.input_per_step.size())
                                ? bt->prod.input_per_step[j]
                                : 0u;
                        const std::uint32_t raw_j = j < sf->raw.size() ? sf->raw[j] : 0u;
                        const std::uint32_t q_j =
                            (need_j == 0u) ? 128u : ((raw_j << 7) / need_j);
                        const bool missing_in_j =
                            on && !loc_full_j && q_j < 64u &&
                            (max_o <= 1e-6 || live_o < max_o * 0.5);
                        const bool wh_full_j = loc_full_j && wh_full_for(og);
                        if (on && !loc_full_j && !missing_in_j) any_active_line = true;
                        if (missing_in_j) any_missing_in = true;
                        if (loc_full_j && !wh_full_j) any_loc_full = true;
                        if (wh_full_j) any_wh_full = true;
                        gacc[og].prod_live_tpm += live_o;
                        gacc[og].prod_max_tpm += max_o;
                        if (on) {
                            ++gacc[og].prod_cnt;
                            if (missing_in_j) ++gacc[og].blk_in;
                            if (loc_full_j) ++gacc[og].blk_full;
                            gacc[og].eff_sum +=
                                (max_o > 1e-6) ? std::clamp(live_o / max_o, 0.0, 1.0) * 100.0 : 0.0;
                        }
                        if (j == 0u) live0 = live_o;
                        else if (j == 1u) live1 = live_o;
                        tot_live += live_o;
                        tot_max += max_o;
                    }
                    const double ratio = (tot_max > 1e-6) ? std::clamp(tot_live / tot_max, 0.0, 1.0) : 0.0;
                    const bool bldg_blk_in = !any_active_line && any_missing_in;
                    add_bldg(any_active_line, paused, bldg_blk_in, !any_active_line && any_loc_full,
                             !any_active_line && any_wh_full, ratio * 100.0, live0, primary, live1,
                             secondary, any_on);
                } else if (const auto* mn = std::get_if<sim::Mine>(&sl->payload)) {
                    const bool paused = !mn->switched_on;
                    const bool blk_in = !paused && mn->blocked && mn->status.code == sim::Status::MissingInput;
                    const std::uint32_t cap0 =
                        (bt->has_prod && !bt->prod.capacity.empty()) ? bt->prod.capacity[0] : 0u;
                    const bool blk_full = !paused && cap0 > 0u && mn->out >= cap0;
                    const sim::GoodsId og = !bt->output_goods.empty() ? bt->output_goods[0] : 0u;
                    const bool blk_wh = blk_full && wh_full_for(og);
                    const bool blk_loc = blk_full && !blk_wh;
                    const double max_out =
                        bt->has_prod
                            ? (static_cast<double>(sim::production_nominal_rate_88(bt->prod, 0u)) /
                               kTonF)
                            : 0.0;
                    const double live_out =
                        paused ? 0.0
                               : std::min(max_out, (static_cast<double>(mn->activity) / 1024.0) * 60.0 / kTonF);
                    const double ratio = (max_out > 1e-6) ? std::clamp(live_out / max_out, 0.0, 1.0) : 0.0;
                    if (og > 0 && og < n_goods) {
                        gacc[og].prod_live_tpm += live_out;
                        gacc[og].prod_max_tpm += max_out;
                        ++gacc[og].prod_cnt;
                        if (blk_in) ++gacc[og].blk_in;
                        if (blk_full) ++gacc[og].blk_full;
                        gacc[og].eff_sum += ratio * 100.0;
                    }
                    add_bldg(!paused && !blk_in && !blk_full, paused, blk_in, blk_loc, blk_wh,
                             ratio * 100.0, live_out, og, 0.0, 0u, mn->switched_on);
                } else if (enhanced && bt->cls == sim::RuntimeClass::Hunter) {
                    const auto hs = hunter_storage_status(w, sl->id, bt);
                    const auto* hl = w.extension_rules().wildlife.find_lodge(sl->id);
                    const auto* inert = std::get_if<sim::Inert>(&sl->payload);
                    const bool paused = !hs.any_enabled();
                    const bool no_game = !paused && inert != nullptr && inert->blocked &&
                                         inert->status.code == sim::Status::MissingInput &&
                                         (hl == nullptr || hl->workers_out == 0u);
                    const std::uint32_t r0 =
                        (hl && hs.food_on) ? sim::hunter_lodge_measured_rate_88(*hl, 0u) : 0u;
                    const std::uint32_t r1 =
                        (hl && hs.hides_on) ? sim::hunter_lodge_measured_rate_88(*hl, 1u) : 0u;
                    const int p0 =
                        hl ? sim::hunter_lodge_efficiency_pct(*hl, bt, 0u, hs.food_on) : 0;
                    const int p1 =
                        hl ? sim::hunter_lodge_efficiency_pct(*hl, bt, 1u, hs.hides_on) : 0;
                    const bool f0 = hs.food_full;
                    const bool f1 = hs.hides_full;
                    auto line = [&](sim::GoodsId id, bool enabled, std::uint32_t rate_88,
                                    double maximum, bool is_full, int pct) {
                        if (!enabled || id >= n_goods || maximum <= 1e-6) return;
                        auto& good = gacc[id];
                        good.prod_live_tpm += static_cast<double>(rate_88) / kTonF;
                        good.prod_max_tpm += maximum / kTonF;
                        ++good.prod_cnt;
                        if (is_full) ++good.blk_full;
                        if (no_game) ++good.blk_in;
                        good.eff_sum += static_cast<double>(std::clamp(pct, 0, 100));
                    };
                    const double nom_88 =
                        bt->has_prod
                            ? static_cast<double>(sim::production_nominal_rate_88(bt->prod, 0u))
                            : 152.0;
                    const double max_88 = nom_88 > 1e-6 ? nom_88 : 152.0;
                    line(26u, hs.food_on, r0, max_88, f0, p0);
                    line(18u, hs.hides_on, r1, max_88, f1, p1);
                    const bool full = hs.all_enabled_full();
                    const int enabled_lines = (hs.food_on ? 1 : 0) + (hs.hides_on ? 1 : 0);
                    const double avg_eff =
                        enabled_lines > 0
                            ? static_cast<double>((hs.food_on ? p0 : 0) + (hs.hides_on ? p1 : 0)) /
                                  static_cast<double>(enabled_lines)
                            : 0.0;
                    add_bldg(!paused && !no_game && !full && (r0 > 0u || r1 > 0u),
                             paused, no_game, false, full, avg_eff,
                             static_cast<double>(r0) / kTonF, 26u,
                             static_cast<double>(r1) / kTonF, 18u);
                } else if (enhanced && bt->cls == sim::RuntimeClass::Whaler) {
                    const auto* inert = std::get_if<sim::Inert>(&sl->payload);
                    const bool active = inert == nullptr || inert->financial_active.value_or(true);
                    const sim::GoodsId og = !bt->output_goods.empty() ? bt->output_goods[0] : 22u;
                    const std::uint32_t nom_88 =
                        bt->has_prod ? sim::production_nominal_rate_88(bt->prod, 0u) : 512u;
                    const auto wr = w.extension_rules().whaling.report(sl->id, w.clock().tick(),
                                                                       nom_88, active);
                    const bool paused = !active;
                    const bool no_water = !paused && wr.status == sim::WhalerStatus::NoWater;
                    const bool full = !paused && wr.status == sim::WhalerStatus::StorageFull;
                    const double live_tpm = static_cast<double>(wr.blubber_88) / kTonF;
                    const double max_tpm =
                        static_cast<double>(nom_88 > 0u ? nom_88 : 512u) / kTonF;
                    const double eff_pct = static_cast<double>(std::min(100u, wr.pct));
                    if (og > 0u && og < n_goods) {
                        gacc[og].prod_live_tpm += live_tpm;
                        gacc[og].prod_max_tpm += max_tpm;
                        ++gacc[og].prod_cnt;
                        if (no_water) ++gacc[og].blk_in;
                        if (full) ++gacc[og].blk_full;
                        gacc[og].eff_sum += eff_pct;
                    }
                    add_bldg(!paused && !no_water && !full, paused, no_water, false, full, eff_pct,
                             live_tpm, og);
                } else if (enhanced && sim::is_siege_works_building(*bt)) {
                    const auto* inert = std::get_if<sim::Inert>(&sl->payload);
                    const bool active = inert == nullptr || inert->financial_active.value_or(true);
                    const auto cr =
                        w.extension_rules().siege_arsenal.report(sl->id, w.clock().tick(), active);
                    const bool paused = !active;
                    const bool blk_in =
                        !paused && (cr.status == sim::CannonworksStatus::MissingInput ||
                                    cr.status == sim::CannonworksStatus::NoResearch);
                    const bool blk_full = !paused && cr.status == sim::CannonworksStatus::StorageFull;
                    if (!paused && cr.crafted_60s > 0u) {
                        for (const sim::GoodsId ig : bt->input_goods) {
                            if (ig > 0u && ig < n_goods) {
                                gacc[ig].cons_wshp_tpm += static_cast<double>(cr.crafted_60s);
                            }
                        }
                    }
                    const sim::GoodsId primary =
                        !bt->output_goods.empty() ? bt->output_goods[0] : 0u;
                    add_bldg(!paused && !blk_in && !blk_full, paused, blk_in, false, blk_full,
                             static_cast<double>(std::min(100u, cr.pct)),
                             static_cast<double>(cr.crafted_60s), primary);
                }
            }
        }

        cfr.happiness_pct =
            city_happy_cnt > 0 ? static_cast<int>(city_happy_sum / static_cast<std::int64_t>(city_happy_cnt))
                               : 100;
        out.city_finances.push_back(std::move(cfr));
    }

    out.operating_gold_per_min = out.sales_per_min - out.civil_upkeep_per_min -
                                 out.military_upkeep_per_min - out.player_upkeep_per_min;
    out.net_gold_per_min = out.operating_gold_per_min + out.trade_sales_per_min -
                           out.trade_purchases_per_min;

    // Gold is shared by every island. Filtering a city's income must never alter the projected
    // treasury or when the empire reaches the debt limit. Bankruptcy has a separate grace period.
    constexpr auto lo = std::numeric_limits<std::int64_t>::min();
    constexpr auto hi = std::numeric_limits<std::int64_t>::max();
    const auto horizon = static_cast<std::int64_t>(out.horizon_min);
    const auto rate = out.empire_net_per_min;
    out.predicted_gold_delta = rate > hi / horizon ? hi : rate < lo / horizon ? lo : rate * horizon;
    const auto delta = out.predicted_gold_delta;
    out.predicted_gold_at_horizon = std::clamp(out.gold, delta < 0 ? lo - delta : lo,
                                               delta > 0 ? hi - delta : hi) + delta;
    if (out.gold <= w.config().bankrupt_money) {
        out.minutes_to_debt_limit = 0.0f;
    } else if (rate < 0) {
        const auto room = static_cast<double>(out.gold) - static_cast<double>(w.config().bankrupt_money);
        out.minutes_to_debt_limit = static_cast<float>(room / -static_cast<double>(rate));
    }

    // Extract rolling history over selected horizon window for observed rates + sparklines
    const auto& samps = tracker.samples();
    const StatisticsTracker::Sample* old_samp = nullptr;
    const StatisticsTracker::Sample* cur_samp = !samps.empty() ? &samps.back() : nullptr;
    if (cur_samp != nullptr && samps.size() >= 2u) {
        const std::uint64_t want_sec =
            cur_samp->game_seconds > static_cast<std::uint64_t>(out.horizon_min) * 60u
                ? (cur_samp->game_seconds - static_cast<std::uint64_t>(out.horizon_min) * 60u)
                : 0u;
        old_samp = &samps.front();
        for (const auto& s : samps) {
            if (s.game_seconds >= want_sec) {
                old_samp = &s;
                break;
            }
        }
        if (old_samp != nullptr && cur_samp->game_seconds > old_samp->game_seconds) {
            out.sampled_window_sec = cur_samp->game_seconds - old_samp->game_seconds;
        }
        // Build up to 36 sparkline points across the selected horizon window
        std::vector<const StatisticsTracker::Sample*> win;
        for (const auto& s : samps) {
            if (s.game_seconds >= want_sec) {
                win.push_back(&s);
            }
        }
        if (win.size() < 2u) {
            for (const auto& s : samps) {
                win.push_back(&s);
            }
        }
        const std::size_t stride = std::max<std::size_t>(1u, win.size() / 36u);
        for (std::size_t i = 0; i < win.size(); i += stride) {
            out.gold_history.push_back(static_cast<float>(win[i]->gold));
            std::int64_t nb = win[i]->net_balance;
            if (city_filter >= 0 && static_cast<std::size_t>(city_filter) < own_cities.size()) {
                nb = 0;
                const auto want_ref = own_cities[static_cast<std::size_t>(city_filter)].ref;
                for (const auto& cs : win[i]->cities) {
                    if (cs.ref == want_ref) {
                        nb = cs.net_balance;
                        break;
                    }
                }
            }
            out.net_balance_history.push_back(static_cast<float>(nb));
        }
        // Live finance trend indicators (current vs earlier window sample).
        if (!out.gold_history.empty()) {
            const float g0 = out.gold_history.front();
            const float g1 = static_cast<float>(out.gold);
            out.gold_trend = (g1 > g0 + 0.5f) ? 1 : (g1 < g0 - 0.5f ? -1 : 0);
        }
        if (!out.net_balance_history.empty()) {
            out.prev_net_gold_per_min = static_cast<std::int64_t>(std::llround(out.net_balance_history.front()));
            out.net_trend = (out.net_gold_per_min > out.prev_net_gold_per_min)
                                ? 1
                                : (out.net_gold_per_min < out.prev_net_gold_per_min ? -1 : 0);
        }
    }
    if (out.gold_history.empty() && out.empire_net_per_min != 0) {
        out.gold_trend = out.empire_net_per_min > 0 ? 1 : -1;
    }

    auto sample_stock_88 = [&](const StatisticsTracker::Sample& s, sim::GoodsId g) -> std::uint64_t {
        std::uint64_t sum = 0;
        for (const auto& cs : s.cities) {
            if (city_filter >= 0 && static_cast<std::size_t>(city_filter) < own_cities.size()) {
                if (cs.ref != own_cities[static_cast<std::size_t>(city_filter)].ref) {
                    continue;
                }
            }
            if (g < cs.stock_88.size()) {
                sum += cs.stock_88[g];
            }
        }
        return sum;
    };

    auto sample_city_count = [&](const StatisticsTracker::Sample& s) -> std::size_t {
        if (city_filter >= 0 && static_cast<std::size_t>(city_filter) < own_cities.size()) {
            const auto want_ref = own_cities[static_cast<std::size_t>(city_filter)].ref;
            for (const auto& cs : s.cities) {
                if (cs.ref == want_ref) return 1u;
            }
            return 0u;
        }
        return s.cities.size();
    };

    // Track which goods have live external flows (active ship freight routes or Kontor trade slots)
    std::vector<bool> has_external_flow(n_goods, false);
    for (std::size_t idx = 0; idx < own_cities.size(); ++idx) {
        if (city_filter >= 0 && static_cast<int>(idx) != city_filter) {
            continue;
        }
        const auto& ci = own_cities[idx];
        if (ci.city->trade_lists.size() >= 2u) {
            for (const auto& sl : ci.city->trade_lists[0]) {
                if (sl.goods > 0u && sl.goods < n_goods && sl.amount_88 > 0u) {
                    has_external_flow[sl.goods] = true;
                }
            }
            for (const auto& sl : ci.city->trade_lists[1]) {
                if (sl.goods > 0u && sl.goods < n_goods && sl.amount_88 > 0u) {
                    has_external_flow[sl.goods] = true;
                }
            }
        }
    }
    const auto port_in_scope = [&](sim::BuildingId warehouse) {
        if (city_filter < 0) return true;
        const auto& oc = own_cities[static_cast<std::size_t>(city_filter)];
        return sim::island_of(warehouse) == oc.ref.island &&
               oc.city->find_building(*oc.isl, warehouse) != nullptr;
    };
    for (const auto& sl : w.figures().list.slots) {
        if (!sl.has_value() || sl->expiry_stamp.has_value() || sl->owner != player ||
            !sl->nav.has_value() || !sl->freight.has_value() ||
            sl->freight->status != sim::FreightStatus::Running) {
            continue;
        }
        for (const auto& st : sl->freight->stops) {
            if (!port_in_scope(st.warehouse)) continue;
            for (const auto& act : st.actions) {
                if (act.tons > 0u && act.goods > 0u && act.goods < n_goods) {
                    has_external_flow[act.goods] = true;
                }
            }
        }
    }

    // Collect window samples for steady-state observed rate calculation (filtering out one-time
    // impulses like initial Kontor founding, sandbox grants, or huge bulk unloads > 4t in 5s!).
    std::vector<const StatisticsTracker::Sample*> rate_win;
    if (cur_samp != nullptr && old_samp != nullptr) {
        const std::uint64_t start_s = old_samp->game_seconds;
        for (const auto& s : samps) {
            if (s.game_seconds >= start_s) {
                rate_win.push_back(&s);
            }
        }
    }
    const double horizon_d = static_cast<double>(out.horizon_min);

    for (sim::GoodsId g = 1; g < n_goods; ++g) {
        const std::string gname = friendly_good_name(g, types);
        if (gname.empty()) {
            continue;
        }
        const auto& a = gacc[g];
        ui::StatsGoodRow row;
        row.goods_id = g;
        row.name = gname;
        row.category = good_category(g);
        row.stock_tons = static_cast<float>(a.stock_88) / kTonF;
        row.capacity_tons = a.capacity_tons;
        row.prod_live_tpm = static_cast<float>(a.prod_live_tpm);
        row.prod_max_tpm = static_cast<float>(a.prod_max_tpm);
        row.cons_workshop_tpm = static_cast<float>(a.cons_wshp_tpm);
        row.cons_pop_tpm = static_cast<float>(a.cons_pop_tpm);
        row.net_struct_tpm = static_cast<float>(a.prod_live_tpm - a.cons_wshp_tpm - a.cons_pop_tpm);
        row.live_trend = (row.net_struct_tpm > 0.005f) ? 1 : (row.net_struct_tpm < -0.005f ? -1 : 0);

        const bool has_recurring_driver =
            (a.prod_live_tpm > 1e-4 || a.cons_wshp_tpm > 1e-4 || a.cons_pop_tpm > 1e-4 ||
             has_external_flow[g]);

        double steady_dt_sec = 0.0;
        double steady_delta_t = 0.0;
        for (std::size_t k = 1; k < rate_win.size(); ++k) {
            const auto& prev = *rate_win[k - 1];
            const auto& curr = *rate_win[k];
            if (curr.game_seconds <= prev.game_seconds) continue;
            if (sample_city_count(curr) != sample_city_count(prev)) continue;
            const double dt = static_cast<double>(curr.game_seconds - prev.game_seconds);
            const double d_tons =
                (static_cast<double>(sample_stock_88(curr, g)) -
                 static_cast<double>(sample_stock_88(prev, g))) / kTonF;
            // Ignore single-interval bulk impulses (> 4t in <= 10s = sandbox grant / Kontor founding /
            // building construction burst / manual unload) so idle goods never show bogus +45 t/m.
            if (dt <= 10.0 && std::fabs(d_tons) > 4.0) continue;
            steady_dt_sec += dt;
            steady_delta_t += d_tons;
        }
        const bool has_obs = (has_recurring_driver && steady_dt_sec >= 30.0);
        row.has_observed_rate = has_obs;
        row.observed_window_sec = static_cast<float>(steady_dt_sec);
        if (has_obs) {
            row.net_observed_tpm = static_cast<float>(steady_delta_t / (steady_dt_sec / 60.0));
        }
        const double blend_w =
            has_obs ? (0.45 * std::clamp((steady_dt_sec / 60.0) / std::min(horizon_d, 5.0), 0.0, 1.0))
                    : 0.0;
        const double proj_rate =
            has_obs ? ((1.0 - blend_w) * static_cast<double>(row.net_struct_tpm) +
                       blend_w * static_cast<double>(row.net_observed_tpm))
                    : static_cast<double>(row.net_struct_tpm);
        row.proj_rate_tpm = static_cast<float>(proj_rate);
        row.predicted_delta_tons = static_cast<float>(proj_rate * horizon_d);
        row.predicted_stock_tons = std::clamp(
            row.stock_tons + row.predicted_delta_tons, 0.0f,
            row.capacity_tons > 0u ? static_cast<float>(row.capacity_tons) : 9999.0f);
        row.projected_delta_tons = row.predicted_stock_tons - row.stock_tons;
        if (proj_rate < -0.005 && row.stock_tons > 0.01f) {
            row.minutes_to_empty = static_cast<float>(row.stock_tons / (-proj_rate));
        } else if (proj_rate > 0.005 && row.capacity_tons > 0u &&
                   row.stock_tons < static_cast<float>(row.capacity_tons)) {
            row.minutes_to_full = static_cast<float>(
                (static_cast<float>(row.capacity_tons) - row.stock_tons) / proj_rate);
        }
        row.producer_count = a.prod_cnt;
        row.blocked_input_count = a.blk_in;
        row.blocked_full_count = a.blk_full;
        row.avg_eff_pct = a.prod_cnt > 0u ? static_cast<int>(std::lround(a.eff_sum / a.prod_cnt)) : 0;
        out.goods.push_back(std::move(row));
    }

    // Population tiers (Pioneers .. Aristocrats)
    for (std::uint8_t t = 0; t < 5u; ++t) {
        ui::StatsTierRow tr;
        tr.tier = t;
        tr.label = tier_label(t);
        tr.houses = tacc[t].houses;
        tr.residents = tacc[t].residents;
        tr.max_residents = tacc[t].max_residents;
        tr.avg_happiness_pct =
            tacc[t].happy_cnt > 0u
                ? static_cast<int>(tacc[t].happy_sum / static_cast<std::int64_t>(tacc[t].happy_cnt))
                : 100;
        double worst_pct = 99.0;
        sim::GoodsId worst_w = 0;
        for (const auto& [ware, sc] : tacc[t].need_score) {
            if (sc.second == 0) continue;
            const double avg = sc.first / sc.second;
            if (avg < worst_pct) {
                worst_pct = avg;
                worst_w = ware;
            }
        }
        if (worst_w != 0 && worst_pct < 85.0) {
            tr.top_unmet_ware = worst_w;
            if (const std::string gn = friendly_good_name(worst_w, types); !gn.empty()) {
                tr.top_unmet_need = gn;
            } else if (const auto* gi = types.goods(worst_w)) {
                tr.top_unmet_need = gi->name;
            }
            if (auto uit = tacc[t].unmet_house_count.find(worst_w);
                uit != tacc[t].unmet_house_count.end()) {
                tr.top_unmet_house_count = uit->second;
            }
        }
        tr.total_needy_houses = tacc[t].total_needy_houses;
        auto& nhs = tacc[t].needy_houses;
        std::sort(nhs.begin(), nhs.end(), [](const ui::StatsNeedyHouse& a, const ui::StatsNeedyHouse& b) {
            if (a.happiness_pct != b.happiness_pct) return a.happiness_pct < b.happiness_pct;
            return a.id.v < b.id.v;
        });
        if (nhs.size() > 32u) {
            nhs.resize(32u);
        }
        tr.needy_houses = std::move(nhs);
        out.tiers.push_back(std::move(tr));
    }

    // Production chains & buildings summary
    for (const auto& [tid, ba] : bacc) {
        ui::StatsBuildingRow br;
        br.type = ba.type;
        if (auto it = building_names.find(tid); it != building_names.end() && !it->second.empty()) {
            br.name = it->second;
        } else {
            br.name = "Building #" + std::to_string(tid);
        }
        br.count = ba.count;
        br.active = ba.active;
        br.paused = ba.paused;
        br.blocked_input = ba.blk_in;
        br.blocked_full = ba.blk_full;
        br.blocked_local_full = ba.blk_local_full;
        br.blocked_warehouse_full = ba.blk_wh_full;
        br.avg_eff_pct =
            ba.eff_cnt > 0u ? static_cast<int>(std::lround(ba.eff_sum / ba.eff_cnt)) : 100;
        br.upkeep_per_min = ba.upkeep;
        br.output_goods_id = ba.out_good;
        if (const std::string gn = friendly_good_name(ba.out_good, types); !gn.empty()) {
            br.output_name = gn;
        }
        br.live_output_tpm = static_cast<float>(ba.live_tpm);
        br.output_goods_id2 = ba.out_good2;
        if (ba.out_good2 != 0u) {
            if (const std::string gn2 = friendly_good_name(ba.out_good2, types); !gn2.empty()) {
                br.output_name2 = gn2;
            }
            br.live_output_tpm2 = static_cast<float>(ba.live_tpm2);
        }
        {
            const bool de = ui::is_german();
            char buf[384];
            if (br.output_goods_id2 != 0u) {
                std::snprintf(
                    buf, sizeof(buf),
                    de ? "%s (%u Betriebe: %u aktiv jetzt, %u pausiert)\n"
                         "Ausgabe/m: %.2ft %s + %.2ft %s | Auslastung (zuletzt): %d%%"
                       : "%s (%u buildings: %u working now, %u paused)\n"
                         "Output/m: %.2ft %s + %.2ft %s | Recent utilization: %d%%",
                    br.name.c_str(), br.count, br.active, br.paused, br.live_output_tpm,
                    br.output_name.c_str(), br.live_output_tpm2, br.output_name2.c_str(),
                    br.avg_eff_pct);
            } else {
                std::snprintf(
                    buf, sizeof(buf),
                    de ? "%s (%u Betriebe: %u aktiv jetzt, %u pausiert)\n"
                         "Ausgabe/m: %.2ft %s | Auslastung (zuletzt): %d%%"
                       : "%s (%u buildings: %u working now, %u paused)\n"
                         "Output/m: %.2ft %s | Recent utilization: %d%%",
                    br.name.c_str(), br.count, br.active, br.paused, br.live_output_tpm,
                    br.output_name.c_str(), br.avg_eff_pct);
            }
            br.detail_tooltip = buf;
            if (br.blocked_input > 0u || br.blocked_local_full > 0u ||
                br.blocked_warehouse_full > 0u) {
                char blk[192];
                std::snprintf(
                    blk, sizeof(blk),
                    de ? "\nBlockiert: %u ohne Rohstoff, %u lokales Lager voll, %u Stadtlager voll"
                       : "\nBlocked: %u missing input, %u local buffer full, %u warehouse full",
                    br.blocked_input, br.blocked_local_full, br.blocked_warehouse_full);
                br.detail_tooltip += blk;
            }
        }
        out.buildings.push_back(std::move(br));
    }
    std::sort(out.buildings.begin(), out.buildings.end(),
              [](const ui::StatsBuildingRow& a, const ui::StatsBuildingRow& b) {
                  const std::uint32_t ab = a.blocked_input + a.blocked_full;
                  const std::uint32_t bb = b.blocked_input + b.blocked_full;
                  if (ab != bb) return ab > bb;
                  return a.count > b.count;
              });

    // Fleet & Active Trade Routes
    std::map<sim::BuildingId, std::string> wh_to_city;
    for (const auto& oc : own_cities) {
        for (const auto& list : oc.city->index.lists) {
            for (const auto& sl : list.slots) {
                if (sl.has_value() &&
                    (sl->type.v == 1302u || sl->type.v == 1304u || sl->type.v == 1306u)) {
                    wh_to_city[sl->id] = oc.name;
                }
            }
        }
    }
    for (const auto& slot : w.figures().list.slots) {
        if (!slot.has_value() || !slot->nav.has_value() || slot->expiry_stamp.has_value() ||
            slot->owner != player) {
            continue;
        }
        const auto* fr = w.freight_route(slot->id);
        if (city_filter >= 0 &&
            (!fr || std::none_of(fr->stops.begin(), fr->stops.end(), [&](const auto& stop) {
                return port_in_scope(stop.warehouse);
            }))) {
            continue;
        }
        ui::StatsShipRow sr;
        sr.id = slot->id;
        sr.label = "Ship #" + std::to_string(slot->id.v);
        const auto* ft = types.find_figure_type(slot->kind);
        sr.max_hp = (ft != nullptr && ft->nav.has_value() && ft->nav->max_hp > 0) ? ft->nav->max_hp : 100u;
        sr.hp = slot->nav->health.value_or(sr.max_hp);
        // A hold's capacity is not the whole ship. Sum occupied holds by good before rounding
        // so an eight-hold consignment is still legible and never truncated by the icon column.
        const bool known_capacity = ft && ft->nav.has_value();
        const auto usable = known_capacity
            ? std::min<std::size_t>(slot->holds.size(), ft->nav->hold_count_a)
            : slot->holds.size();
        std::map<sim::GoodsId, std::uint64_t> cargo;
        std::uint64_t loaded = 0;
        for (std::size_t i = 0; i < usable; ++i) {
            const auto& h = slot->holds[i];
            if (h.goods != 0u && h.amount_88 > 0u) {
                cargo[h.goods] += h.amount_88;
                loaded += h.amount_88;
            }
        }
        sr.cargo_tons = static_cast<float>(loaded) / kTonF;
        for (const auto& [good, qty] : cargo) {
            sr.cargo_items.emplace_back(good, static_cast<std::uint32_t>(qty / sim::kTon));
        }
        sr.cargo_summary = std::to_string(loaded / sim::kTon);
        if (known_capacity) {
            const auto capacity = std::uint64_t{ft->capacity_88} * usable;
            sr.cargo_summary += "/" + std::to_string(capacity / sim::kTon);
        }
        sr.cargo_summary += "t";
        if (fr != nullptr) {
            if (fr->status == sim::FreightStatus::Running) {
                sr.route_status = "Running";
            } else if (fr->status == sim::FreightStatus::Suspended) {
                sr.route_status = "Suspended";
            } else {
                sr.route_status = "Failed";
            }
            sr.completed_cycles = static_cast<std::uint32_t>(fr->completed_cycles);
            std::string stops_s;
            for (std::size_t si = 0; si < fr->stops.size(); ++si) {
                if (si > 0) stops_s += " -> ";
                auto wit = wh_to_city.find(fr->stops[si].warehouse);
                stops_s += (wit != wh_to_city.end()) ? wit->second : ("Port " + std::to_string(si + 1));
            }
            sr.route_stops = stops_s;
        } else {
            sr.route_status = "Idle";
            sr.route_stops = "-";
        }
        out.ships.push_back(std::move(sr));
    }

    return out;
}

} // namespace anno::app
