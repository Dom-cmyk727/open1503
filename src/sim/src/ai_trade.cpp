// The computer players' trade lists.
// Part of the computer-player engine (ai_engine.cpp); ai_internal.hpp holds what
// the parts share.
#include "ai_internal.hpp"

namespace anno::sim::ai_detail {

namespace {

/// Checks whether a city has an open trade slot for `goods` in list `list_idx` (0=buy, 1=sell).
bool trade_list_has_good(const City& city, std::uint32_t list_idx, GoodsId g) {
    if (list_idx >= city.trade_lists.size()) {
        return false;
    }
    for (const TradeEntry& te : city.trade_lists[list_idx]) {
        if (te.goods == g) {
            return true;
        }
    }
    return false;
}

} // namespace

std::uint32_t sale_floor_tons(const CityCensus& cc, GoodsId good) {
    if (cc.city == nullptr) {
        return 0u;
    }
    // Protect at most one small trader bill at a capital with a shipyard. The emergency
    // reservation already includes the wood. Honour larger commitments independently.
    std::uint32_t keep = 0u;
    if (cc.memory != nullptr) {
        if (good == kGoodsWood) {
            keep = cc.memory->reserved_wood(cc.ref);
        } else if (good == kGoodsTools) {
            keep = cc.memory->reserved_tools(cc.ref);
        }
    }
    if (cc.is_capital && cc.shipyards > 0u) {
        if (good == kGoodsRopes) {
            keep = kAiSmallTraderRopes;
        } else if (good == kGoodsCloth) {
            keep = kAiSmallTraderCloth;
        } else if (good == kGoodsWood) {
            keep = std::max(keep, kAiSmallTraderWood);
        }
    }
    if (good == kGoodsWood && cc.is_capital && cc.tier >= kAiCitizenTier) {
        keep = std::max(keep, kAiSellKeepWoodCitizenTons);
    }
    return std::min(keep, cc.city->stock.capacity / kTon);
}

/// Manages active buy/sell warehouse trade lists (`GoodsB_T0..T3` + `LAGER` + `PROZENTE`).
bool run_ai_trade_lists(const TickContext& tc, const Player& pl, const AiProfile& prof,
                        const CityCensus& cc, std::vector<Command>& out, AiTraceSink* trace) {
    const City& city = *cc.city;
    if (city.trade_lists.size() < 2u) {
        return false;
    }
    const std::uint32_t lager_mult = std::clamp<std::uint32_t>(prof.lager, 1u, 3u);

    const bool bleeding_budget =
        tc.ai_improved && cc.memory != nullptr && cc.memory->budget().net_per_minute < 0;
    // A paused or persistently starved local chain cannot replace a passive import.
    const auto unavailable = [&](GoodsId g) { return city_supply(cc, tc, g).available_88 == 0u; };
    const bool lacks_salt =
        cc.salt_works == 0u || (tc.ai_improved && cc.is_capital && unavailable(kGoodsSalt));
    const bool preserve_sales = tc.ai_improved && (pl.flags_a0 & kAiTemporaryController) != 0u;
    // Keep recurring production decisions independent of a single merchant visit, but
    // include actual purchases when deciding whether to renew discretionary imports.
    // Give the trade statistics time to decay before reopening the same buy list.
    bool defer_luxuries = false;
    if (tc.ai_improved && cc.is_capital && !preserve_sales) {
        const CityAccounts* accounts[] = {&city.accounts};
        const auto cash = ai_net_gold_per_minute(accounts, std::uint64_t{pl.upkeep_a} + pl.upkeep_b,
                                                 tc.cfg);
        // A newly opened luxury slot can consume the remaining construction budget in
        // just a few visits. Preserve the same runway used for nonessential chains.
        defer_luxuries = city.accounts.trade_purchases > city.accounts.trade_sales && cash < 0 &&
                         pl.money + cash * kAiPlanYieldMinutes < kAiChainLuxuryFreeGold;
        if (cc.memory) {
            if (defer_luxuries) {
                cc.memory->hold(cc, kAiHoldLuxuryImports, tc.tick + kAiBufferHoldTicks);
            } else {
                defer_luxuries = cc.memory->held(cc, kAiHoldLuxuryImports, tc.tick);
            }
        }
    }

    // 0. Improved mode: clear stale or cash-draining buy slots! Once a city produces a good
    // locally, or treasury drops below the luxury/base floor, clearing the slot stops the
    // Venetian Free Trader from draining 400-600 g/min every 15 seconds into bankruptcy.
    if (tc.ai_improved && !city.trade_lists[0].empty()) {
        const std::vector<TradeEntry>& buy = city.trade_lists[0];
        for (std::uint32_t i = 0u; i < buy.size(); ++i) {
            const GoodsId g = buy[i].goods;
            if (g == 0u || (tc.mission != nullptr && tc.mission->offers_to_buy(pl.index, g))) {
                continue; // the scenario's script keeps this offer open
            }
            const bool is_lux = g == kGoodsSpices || g == kGoodsTobacco || g == kGoodsLampOil ||
                                g == kGoodsSilkCloth || g == kGoodsWine || g == kGoodsMarble;
            const std::uint32_t clear_tons =
                (g == kGoodsWood || g == kGoodsFood || g == kGoodsAlcohol)
                    ? kAiEmergencyBuyClearTons
                    : (g == kGoodsTools ? kAiToolsEmergencyTons : kAiStarvationBypassTons);
            const bool local_prod = !unavailable(g) &&
                                    (g == kGoodsBricks || cc.stock_tons(g) >= clear_tons);
            const bool emergency_tools =
                g == kGoodsTools && cc.stock_tons(kGoodsTools) < kAiToolsEmergencyTons;
            const bool survival_salt =
                g == kGoodsSalt && cc.is_capital &&
                (cc.tier >= kAiSettlerTier || cc.houses.size() >= kAiNextStageMinHouses) &&
                lacks_salt && pl.money >= 0;
            const bool low_cash_lux =
                is_lux && (defer_luxuries || pl.money < kAiClearLuxuryBuyGold ||
                           (bleeding_budget && pl.money < kAiAusteritySwitchGold));
            const bool low_cash_any =
                !emergency_tools && !survival_salt && pl.money < kAiClearAllBuyGold;
            const bool excess_material = defer_luxuries &&
                ((g == kGoodsTools && cc.stock_tons(g) >= kAiBuyToolsMinTons) ||
                 (g == kGoodsBricks && cc.stock_tons(g) >= kAiBuyToolsMinTons));
            const bool early_wine =
                g == kGoodsWine &&
                !(cc.tier >= kAiMerchantTier &&
                  cc.pop_by_tier[kAiMerchantTier] >= kAiAristocratPrepMerchants);
            if (local_prod || low_cash_lux || low_cash_any || early_wine || excess_material) {
                SetTradeSlotCmd clr;
                clr.city = cc.ref;
                clr.list = 0u;
                clr.index = i;
                clr.goods = 0u;
                clr.amount_88 = 0u;
                clr.price = 0u;
                out.push_back(Command{pl.index, clr});
                emit_trace(trace, tc.tick, pl.index, cc.ref, "trade_buy_clear", g, 0, 0,
                           local_prod ? "local_prod" : "cash_guard");
                return true;
            }
        }
    }
    // Raise existing offers before accepting another sale. Keep a higher existing floor.
    if (tc.ai_improved && !preserve_sales && !city.trade_lists[1].empty()) {
        const std::vector<TradeEntry>& sell = city.trade_lists[1];
        for (std::uint32_t i = 0u; i < sell.size(); ++i) {
            const std::uint32_t keep = sale_floor_tons(cc, sell[i].goods);
            if (sell[i].amount_88 < keep * kTon) {
                SetTradeSlotCmd upd;
                upd.city = cc.ref;
                upd.list = 1u;
                upd.index = i;
                upd.goods = sell[i].goods;
                upd.amount_88 = keep * kTon;
                upd.price = sell[i].price;
                out.push_back(Command{pl.index, upd});
                emit_trace(trace, tc.tick, pl.index, cc.ref, "trade_sell_slot", upd.goods,
                           static_cast<std::int32_t>(keep), static_cast<std::int32_t>(upd.price),
                           "project_floor");
                return true;
            }
        }
    }

    // 1. Buy list (list 0): acquire scarce essentials & non-local tier goods (up to 4 slots).
    // A full list hands a well-stocked slot to a deficit, else tools that run
    // out after the list filled are never bought and every build stalls (seed 105 p4).
    const std::int64_t buy_floor = tc.ai_improved ? kAiClearAllBuyGold : 1200;
    const bool need_survival_salt =
        tc.ai_improved && cc.is_capital &&
        (cc.tier >= kAiSettlerTier || cc.houses.size() >= kAiNextStageMinHouses) &&
        lacks_salt && cc.stock_tons(kGoodsSalt) < kAiSaltSurvivalTons &&
        pl.money > kAiSaltBuyMinGold;
    if ((prof.handel & 1u) != 0u &&
        (pl.money > buy_floor || need_survival_salt ||
         (tc.ai_improved && pl.money > kAiForeignBuyGoldCushion &&
          cc.stock_tons(kGoodsTools) < kAiToolsEmergencyTons))) {
        auto slot_for = [&]() -> std::optional<std::uint32_t> {
            const std::vector<TradeEntry>& list = city.trade_lists[0];
            if (list.size() < 4u) {
                return kAppendIndex;
            }
            // Well stocked = 3/4 of the slot's own target: stock levels off just under the target
            // (13 t of 14 for a LAGER-2 player), so a fixed tonnage never frees its slots.
            for (std::uint32_t i = 0; i < list.size(); ++i) {
                if (tc.mission != nullptr && tc.mission->offers_to_buy(pl.index, list[i].goods)) {
                    continue;
                }
                if (list[i].goods == 0u ||
                    cc.stock_tons(list[i].goods) * 4u >= (list[i].amount_88 / kTon) * 3u) {
                    return i;
                }
            }
            return std::nullopt;
        };
        auto consider_buy = [&](GoodsId g, std::uint32_t min_t, std::uint32_t want_t) -> bool {
            if (g >= city.stock.stock.size() || cc.stock_tons(g) >= min_t) {
                return false;
            }
            std::optional<std::uint32_t> index;
            if (trade_list_has_good(city, 0u, g)) {
                const bool is_build_mat =
                    (g == kGoodsTools || g == kGoodsBricks || g == kGoodsMarble);
                if (!tc.ai_improved || !is_build_mat) {
                    return false;
                }
                // Upgrade an existing construction-material buy slot in-place when Citizen+ targets
                // rise (e.g. Bricks 26-30t -> 36-42t, Tools 18-22t -> 34-38t for University/Theatre);
                // consumer goods stay managed by run_ai_trade_buffers so they never ping-pong.
                const std::vector<TradeEntry>& list = city.trade_lists[0];
                for (std::uint32_t i = 0u; i < list.size(); ++i) {
                    if (list[i].goods == g && list[i].amount_88 / kTon < want_t) {
                        index = i;
                        break;
                    }
                }
                if (!index) {
                    return false;
                }
            } else {
                index = slot_for();
                if (!index) {
                    return false;
                }
            }
            const std::uint32_t bp = base_trade_price(tc.types, g, cc.island->climate);
            const std::uint32_t offer =
                tc.ai_improved
                    ? std::max<std::uint32_t>(
                          kAiBuyOfferMinGold,
                          std::max<std::uint32_t>(
                              (bp * kAiBuyOfferMinPercent + kAiPercent - 1u) / kAiPercent,
                              (bp * (kAiPercent + prof.prozente / kAiBuyPricePercentDiv)) /
                                  kAiPercent))
                    : std::max<std::uint32_t>(10u, (bp * (100u + prof.prozente / 2u)) / 100u);
            SetTradeSlotCmd cmd;
            cmd.city = cc.ref;
            cmd.list = 0u;
            cmd.index = *index;
            cmd.goods = g;
            cmd.amount_88 = want_t * kTon;
            cmd.price = offer;
            out.push_back(Command{pl.index, cmd});
            emit_trace(trace, tc.tick, pl.index, cc.ref, "trade_buy_slot", g,
                       static_cast<std::int32_t>(want_t), static_cast<std::int32_t>(offer),
                       "deficit");
            return true;
        };

        const bool cash_pinched = bleeding_budget && pl.money < kAiAusteritySwitchGold;
        const bool needs_tools = tc.ai_improved && unavailable(kGoodsTools);
        const bool citizen_needs_tools =
            tc.ai_improved && cc.is_capital && cc.tier >= kAiCitizenTier && !cash_pinched &&
            !defer_luxuries && pl.money >= kAiChainLuxuryFreeGold && needs_tools;
        const bool settler_needs_tools =
            tc.ai_improved && cc.is_capital && cc.tier >= kAiSettlerTier && !cash_pinched &&
            !defer_luxuries && pl.money >= kAiBuySettlerLuxuryMinGold && needs_tools;
        const std::uint32_t tools_min =
            tc.ai_improved
                ? (citizen_needs_tools
                       ? kAiBuyToolsCitizenMinTons
                       : (settler_needs_tools ? kAiBuyToolsSettlerMinTons : kAiBuyToolsMinTons))
                : 12u;
        const std::uint32_t tools_want =
            tc.ai_improved
                ? (defer_luxuries
                       ? kAiBuyToolsMinTons
                       : (cash_pinched
                              ? kAiBuyToolsTargetTons
                              : ((citizen_needs_tools
                                      ? kAiBuyToolsCitizenTargetTons
                                      : (settler_needs_tools ? kAiBuyToolsSettlerTargetTons
                                                             : kAiBuyToolsTargetTons)) +
                                 lager_mult * kAiBuyLagerStepTons)))
                : (15u + lager_mult * 5u);
        const bool citizen_bricks_ok =
            cc.tier >= kAiCitizenTier && !cash_pinched && !defer_luxuries &&
            pl.money >= kAiChainLuxuryFreeGold;
        const std::uint32_t bricks_want =
            tc.ai_improved
                ? (cash_pinched || defer_luxuries
                       ? kAiBuyToolsMinTons
                       : ((citizen_bricks_ok ? kAiBuyBricksCitizenTargetTons
                                             : kAiBuyBricksTargetTons) +
                          lager_mult * kAiBuyLagerStepTons))
                : (12u + lager_mult * 4u);
        const std::uint32_t need_want =
            tc.ai_improved ? (kAiBuyNeedTargetTons + lager_mult * kAiBuyLagerStepTons)
                           : (8u + lager_mult * 3u);
        if (need_survival_salt && consider_buy(kGoodsSalt, kAiSaltSurvivalTons, need_want)) {
            return true;
        }
        if (pl.money <= buy_floor &&
            !(tc.ai_improved && pl.money > kAiForeignBuyGoldCushion &&
              cc.stock_tons(kGoodsTools) < kAiToolsEmergencyTons)) {
            return false;
        }
        // A working toolmaker only needs emergency cover. Use the same threshold as
        // the clear rule above so ordinary 4–5 tonne stocks do not churn a buy slot.
        const auto tools_trigger =
            tc.ai_improved && !needs_tools ? kAiToolsEmergencyTons : tools_min;
        if (consider_buy(kGoodsTools, tools_trigger, tools_want)) {
            return true;
        }
        // Emergency Wood/Food recovery: buy Wood ONLY when a capital has 0 Foresters (prevents
        // 2t-Wood starter deadlocks without turning 11g Venetian Wood into an early buying binge),
        // and buy Food when <2t with cash.
        if (tc.ai_improved && cc.is_capital) {
            if (cc.foresters == 0u &&
                consider_buy(kGoodsWood, kAiEmergencyWoodNoForesterMinTons,
                             kAiEmergencyWoodBuyTargetTons)) {
                return true;
            }
            if (consider_buy(kGoodsFood, kAiEmergencyFoodBuyMinTons,
                             kAiEmergencyFoodBuyTargetTons)) {
                return true;
            }
        }
        // Bricks come from a stonemason, and a quarry with no reachable mason makes none.
        const std::uint32_t bricks_min =
            tc.ai_improved
                ? (citizen_bricks_ok ? kAiBuyBricksCitizenMinTons : kAiBuyBricksMinTons)
                : 8u;
        const bool need_buy_bricks =
            tc.ai_improved ? unavailable(kGoodsBricks) : (cc.stonemasons == 0u);
        if (cc.is_capital && cc.houses.size() >= 6u && need_buy_bricks &&
            consider_buy(kGoodsBricks, std::min(bricks_min, bricks_want), bricks_want)) {
            return true;
        }
        // Salt is a settler need: a pioneer capital without salt works buys it or never upgrades.
        if (cc.is_capital && (cc.tier >= 1u || cc.houses.size() >= 8u) && lacks_salt &&
            consider_buy(kGoodsSalt, 4u, need_want)) {
            return true;
        }
        // A capital without a weaver (no pasture to feed sheep) gets its cloth by trade.
        if (cc.is_capital && cc.houses.size() >= 6u &&
            (cc.weavers == 0u || (tc.ai_improved && unavailable(kGoodsCloth))) &&
            consider_buy(kGoodsCloth, 4u, need_want)) {
            return true;
        }
        // Improved mode (A2): a capital without working Alcohol production (or with a Tavern and
        // empty Alcohol stock) imports Alcohol so the Tavern never stalls Pioneer -> Settler growth.
        if (tc.ai_improved && cc.is_capital && cc.houses.size() >= kAiBuyAlcoholMinHouses) {
            const bool no_alc_prod = unavailable(kGoodsAlcohol);
            const bool has_tavern = std::any_of(
                cc.service_buildings.begin(), cc.service_buildings.end(),
                [](const Building* b) {
                    return b->type.v == kTypeTavern || b->type.v == kTypeLargeTavern;
                });
            if (no_alc_prod && consider_buy(kGoodsAlcohol, kAiBuyAlcoholMinTons, need_want)) {
                return true;
            }
            if (has_tavern && cc.stock_tons(kGoodsAlcohol) < kAiBuyAlcoholEmergencyMinTons &&
                consider_buy(kGoodsAlcohol, kAiBuyAlcoholEmergencyMinTons,
                             kAiBuyAlcoholEmergencyTargetTons)) {
                return true;
            }
        }
        const bool has_church = std::any_of(
            cc.service_buildings.begin(), cc.service_buildings.end(),
            [](const Building* b) { return b->type.v == kTypeChurch; });
        const bool settler_lux_ok =
            !tc.ai_improved ||
            (!defer_luxuries && pl.money >= kAiBuySettlerLuxuryMinGold &&
             (has_church || cc.tier >= kAiCitizenTier));
        if (cc.is_capital && cc.tier >= 1u && settler_lux_ok) {
            if (cc.spice_farms == 0u && consider_buy(kGoodsSpices, 4u, need_want)) {
                return true;
            }
            if (cc.tobacco_factories == 0u && consider_buy(kGoodsTobacco, 4u, need_want)) {
                return true;
            }
        }
        const bool citizen_lux_ok =
            !tc.ai_improved ||
            (!defer_luxuries && pl.money >= kAiBuyCitizenLuxuryMinGold &&
             cc.houses_by_tier[kAiCitizenTier] >= kAiBuyCitizenLuxuryMinHouses);
        if (cc.is_capital && cc.tier >= 2u && citizen_lux_ok) {
            if (tc.ai_improved && city_supply(cc, tc, kGoodsMarble).buildings == 0u) {
                const std::uint32_t m_min = cc.tier >= kAiMerchantTier
                                                ? kAiBuyMarbleMerchantMinTons
                                                : kAiBuyMarbleMinTons;
                const std::uint32_t m_want = cc.tier >= kAiMerchantTier
                                                 ? kAiBuyMarbleMerchantTargetTons
                                                 : kAiBuyMarbleTargetTons;
                if (consider_buy(kGoodsMarble, m_min, m_want)) {
                    return true;
                }
            }
            if (cc.whale_oil_factories == 0u &&
                consider_buy(kGoodsLampOil, 3u, 6u + lager_mult * 2u)) {
                return true;
            }
            if (cc.dye_works == 0u && consider_buy(kGoodsSilkCloth, 3u, 6u + lager_mult * 2u)) {
                return true;
            }
            // Wine is an Aristocrat need (Group 4), not Citizen: only buy when staging Aristocrats.
            if ((!tc.ai_improved ||
                 (cc.tier >= kAiMerchantTier &&
                  cc.pop_by_tier[kAiMerchantTier] >= kAiAristocratPrepMerchants)) &&
                cc.wineries == 0u && consider_buy(kGoodsWine, 3u, 6u + lager_mult * 2u)) {
                return true;
            }
        }
    }

    // 2. Sell list (list 1): sell true surplus goods above reserve for steady gold income!
    if (!preserve_sales && city.trade_lists[1].size() < 4u && (prof.handel & 2u) != 0u) {
        const AiProfileWeights pw = ai_profile_weights(prof);
        const std::uint32_t keep_base =
            tc.ai_improved ? pw.sell_keep_tons : (16u + lager_mult * 6u);
        const std::uint32_t trigger_extra = tc.ai_improved ? kAiSellTriggerExtraTons : 10u;
        static constexpr std::array<GoodsId, 8> kSellCandidates = {
            kGoodsWood,    kGoodsFood,   kGoodsCloth,   kGoodsLeather,
            kGoodsAlcohol, kGoodsBricks, kGoodsSpices,  kGoodsTobacco};
        for (const GoodsId g : kSellCandidates) {
            if (g >= city.stock.stock.size() || trade_list_has_good(city, 1u, g)) {
                continue;
            }
            if (tc.ai_improved && g == kGoodsWood && cc.foresters == 0u) {
                continue; // never sell off starter Wood before establishing a Forester
            }
            const std::uint32_t eff_keep =
                tc.ai_improved ? std::max(keep_base, sale_floor_tons(cc, g)) : keep_base;
            if (cc.stock_tons(g) >= eff_keep + trigger_extra) {
                const std::uint32_t bp = base_trade_price(tc.types, g, cc.island->climate);
                const std::uint32_t ask =
                    tc.ai_improved
                        ? bp
                        : std::max<std::uint32_t>(8u, (bp * (100u - prof.prozente / 3u)) / 100u);
                SetTradeSlotCmd cmd;
                cmd.city = cc.ref;
                cmd.list = 1u;
                cmd.index = kAppendIndex;
                cmd.goods = g;
                cmd.amount_88 = eff_keep * kTon;
                cmd.price = ask;
                out.push_back(Command{pl.index, cmd});
                emit_trace(trace, tc.tick, pl.index, cc.ref, "trade_sell_slot", g,
                           static_cast<std::int32_t>(eff_keep), static_cast<std::int32_t>(ask),
                           "surplus");
                return true;
            }
        }
    }
    return false;
}

} // namespace anno::sim::ai_detail
