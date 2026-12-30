// The computer players' research and city build order.
// Part of the computer-player engine (ai_engine.cpp); ai_internal.hpp holds what
// the parts share.
#include "ai_internal.hpp"

namespace anno::sim::ai_detail {

namespace {

// Exact 37-item AI research priority order from (excluding unused 26)
static constexpr std::array<std::uint32_t, 36> kResearchOrder = {
    49, 51, 33, 38, 1,  17, 4,  54, 3,  50, 34, 57, 6,  18, 2,  35, 55, 7,
    11, 8,  9,  36, 37, 56, 21, 12, 13, 19, 20, 22, 23, 24, 25, 53, 52, 5};

// Goods priority order by civilization tier (CompLogic.dll GoodsA_T0..T3)
static constexpr std::array<std::uint32_t, 9> kGoodsPriorityT0 = {
    kGoodsWood,    kGoodsFood,   kGoodsTools, kGoodsCloth, kGoodsAlcohol,
    kGoodsLeather, kGoodsBricks, kGoodsSalt,  kGoodsIron};

static constexpr std::array<std::uint32_t, 12> kGoodsPriorityT1 = {
    kGoodsFood,    kGoodsWood,   kGoodsTools, kGoodsBricks, kGoodsCloth,  kGoodsLeather,
    kGoodsAlcohol, kGoodsIron,   kGoodsTobacco, kGoodsSpices, kGoodsRopes, kGoodsSalt};

static constexpr std::array<std::uint32_t, 19> kGoodsPriorityT2 = {
    kGoodsFood,      kGoodsWood,     kGoodsTools,    kGoodsCloth,   kGoodsBricks,
    kGoodsAlcohol,   kGoodsIron,     kGoodsTobacco,  kGoodsSpices,  kGoodsLeather,
    kGoodsSalt,      kGoodsClothing, kGoodsLampOil,  kGoodsPelts,   kGoodsIndigo,
    kGoodsSilkCloth, kGoodsWine,     kGoodsHerbs,    kGoodsRopes};

} // namespace

std::span<const std::uint32_t> goods_priority(std::uint32_t tier) {
    /// The tables by tier; the tiers above the last table use the last.
    static constexpr std::array kTables{std::span<const std::uint32_t>{kGoodsPriorityT0},
                                        std::span<const std::uint32_t>{kGoodsPriorityT1},
                                        std::span<const std::uint32_t>{kGoodsPriorityT2}};
    return kTables[std::min<std::size_t>(tier, kTables.size() - 1u)];
}

/// Runs the exact 37-item CompLogic.dll research driver for an AI player.
/// Returns the gold spent (0 if no research was started).
std::int64_t run_ai_research(const TickContext& tc, const Player& pl,
                             const std::vector<CityCensus>& cities, AiMemoryTurn& memory,
                             std::vector<Command>& out, AiTraceSink* trace) {
    bool has_school = false;
    bool has_univ = false;
    std::uint32_t max_school_know_q8 = 0;
    std::uint32_t max_univ_know_q8 = 0;
    CityRef school_city{};
    CityRef univ_city{};
    for (const auto& cc : cities) {
        if (cc.city->active_research_id != 0u) {
            return 0; // Already researching in one city
        }
        if (cc.schools > 0u || cc.universities > 0u) {
            has_school = true;
            if (cc.city->knowledge_q8 >= max_school_know_q8) {
                max_school_know_q8 = cc.city->knowledge_q8;
                school_city = cc.ref;
            }
            if (cc.universities > 0u) {
                has_univ = true;
                if (cc.city->knowledge_q8 >= max_univ_know_q8) {
                    max_univ_know_q8 = cc.city->knowledge_q8;
                    univ_city = cc.ref;
                }
            }
        }
    }
    if (!has_school) {
        return 0;
    }
    auto try_start = [&](std::uint32_t rid, bool check_runway) -> std::int64_t {
        if (rid == 0u || rid >= pl.research.state.size() || pl.research.researched(rid)) {
            return 0;
        }
        const ResearchSpec* spec = find_research_spec(rid);
        if (spec == nullptr) {
            return 0;
        }
        if (spec->requires_university && !has_univ) {
            return 0;
        }
        if ((spec->pre1 != 0u && !pl.research.researched(spec->pre1)) ||
            (spec->pre2 != 0u && !pl.research.researched(spec->pre2))) {
            return 0;
        }
        const std::uint32_t need_know_q8 = std::uint32_t{spec->cost_knowledge} << 8;
        const std::uint32_t avail_know_q8 =
            spec->requires_university ? max_univ_know_q8 : max_school_know_q8;
        if (!pl.free_build &&
            (pl.money < static_cast<std::int64_t>(spec->cost_gold) + kAiResearchGoldCushion ||
             avail_know_q8 < need_know_q8)) {
            return 0;
        }
        if (check_runway && !pl.free_build &&
            !memory.fits(static_cast<std::int64_t>(spec->cost_gold), 0)) {
            return 0;
        }
        out.push_back(Command{pl.index, make_research_cmd({rid})});
        emit_trace(trace, tc.tick, pl.index, spec->requires_university ? univ_city : school_city,
                   "research", rid, 0, 0, spec->name);
        return static_cast<std::int64_t>(spec->cost_gold);
    };
    // Phase C.5: Goal-directed research in improved mode — prioritize prerequisites of buildings
    // and ships the empire currently wants, then fall back to kResearchOrder.
    if (tc.ai_improved) {
        std::vector<std::uint32_t> goals;
        auto push_with_prereqs = [&](auto&& self, std::uint32_t rid, std::uint32_t depth) -> void {
            if (rid == 0u || depth > kAiResearchPrereqMaxDepth ||
                rid >= pl.research.state.size() || pl.research.researched(rid)) {
                return;
            }
            if (const ResearchSpec* sp = find_research_spec(rid); sp != nullptr) {
                self(self, sp->pre1, depth + 1u);
                self(self, sp->pre2, depth + 1u);
            }
            if (std::find(goals.begin(), goals.end(), rid) == goals.end()) {
                goals.push_back(rid);
            }
        };
        const CityCensus& cap = cities[0];
        if (cap.houses.size() >= kAiStarterHousesBase && cap.fire_brigades == 0u) {
            push_with_prereqs(push_with_prereqs, kAiResearchFireBrigade, 0u);
        }
        if (cap.houses.size() >= kAiNextStageMinHouses && cap.doctors == 0u) {
            push_with_prereqs(push_with_prereqs, kAiResearchClinic, 0u);
        }
        if (cap.shipyards > 0u) {
            push_with_prereqs(push_with_prereqs, kAiResearchMedTrader, 0u);
            if (cap.large_shipyards > 0u || cap.tier >= kAiMerchantTier) {
                push_with_prereqs(push_with_prereqs, kAiResearchLargeTrader, 0u);
            }
            push_with_prereqs(push_with_prereqs, kAiResearchShipCannons, 0u);
        }
        if (cap.tier >= kAiSettlerTier) {
            push_with_prereqs(push_with_prereqs, kAiResearchWeavingMill, 0u);
        }
        if (cap.fortresses > 0u && (pl.free_build || pl.money >= 2000)) {
            push_with_prereqs(push_with_prereqs, 1u, 0u);  // Swordsman
            push_with_prereqs(push_with_prereqs, 4u, 0u);  // Archer
            push_with_prereqs(push_with_prereqs, 6u, 0u);  // Cavalry
            push_with_prereqs(push_with_prereqs, 9u, 0u);  // Crossbowman
        }
        if (cap.tier >= kAiCitizenTier) {
            push_with_prereqs(push_with_prereqs, kAiResearchDeepMine, 0u);
            if (cap.universities > 0u && cap.libraries == 0u) {
                push_with_prereqs(push_with_prereqs, kAiResearchLibrary, 0u);
            }
        }
        for (const std::uint32_t rid : goals) {
            if (const std::int64_t spent = try_start(rid, false); spent > 0) {
                return spent;
            }
        }
    }
    // In improved mode, optional fallback military techs wait until the capital reaches Citizens
    // with positive net cashflow and a 4,000g cushion so Bathhouse/University gold is never drained.
    if (tc.ai_improved &&
        (cities[0].tier < kAiCitizenTier || memory.budget().net_per_minute < 0 ||
         pl.money < kAiResearchOptionalMinGold)) {
        return 0;
    }
    for (const std::uint32_t rid : kResearchOrder) {
        if (const std::int64_t spent = try_start(rid, tc.ai_improved); spent > 0) {
            return spent;
        }
    }
    return 0;
}

/// Executes the `CCityCompStadt::+0x14` priority build waterfall for ONE AI city (emits at most 1
/// build/upgrade/prospect action per pass so expansion stays well-paced and zero-rejection!).
bool run_city_build_waterfall(const TickContext& tc, const SerialWorld& sw, const Player& pl,
                              const AiProfile& prof, const CityCensus& cc,
                              const std::vector<CityCensus>& all_cities,
                              std::vector<Command>& out, AiTraceSink* trace) {
    if ((!tc.ai_improved && cc.kontor == nullptr) ||
        (cc.kontor == nullptr && cc.markets.empty())) {
        return false;
    }
    const TileXY harbour =
        cc.kontor != nullptr ? TileXY{cc.kontor->x, cc.kontor->y} : cc.hub;
    const std::int64_t gold_res = (cc.houses.size() < 6u) ? 0 : 250;
    const std::uint32_t wood_t = cc.stock_tons(kGoodsWood);
    const std::uint32_t tools_t = cc.stock_tons(kGoodsTools);
    const std::uint32_t bricks_t = cc.stock_tons(kGoodsBricks);
    const std::uint32_t food_t = cc.stock_tons(kGoodsFood);
    const std::uint32_t house_cnt = static_cast<std::uint32_t>(cc.houses.size());

    // Reserve materials for pending house upgrades and unlocked tier monuments.
    // Phase C.2 (improved mode): derived directly from houses passing upgrade_scores plus any
    // unlocked missing tier monument (Church/School/University/Bathhouse/Theatre), replacing the
    // legacy fixed 4/2 reserves.
    std::uint32_t up_wood_res = 0u;
    std::uint32_t up_tools_res = 0u;
    std::uint32_t up_bricks_res = 0u;
    if (tc.ai_improved && cc.is_capital) {
        std::uint64_t hold_w88 = 0u, hold_t88 = 0u, hold_b88 = 0u;
        for (std::uint32_t g = 0u; g < kAiHouseUpgradeMaxTier; ++g) {
            const std::uint32_t ready =
                std::min(cc.upgrade_ready_by_tier[g], kAiUpgradeHoldMaxHouses);
            if (ready > 0u) {
                hold_w88 += std::uint64_t{ready} *
                            house_group_cost_88(tc.types, tc.cfg, g + 1u, kGoodsWood);
                hold_t88 += std::uint64_t{ready} *
                            house_group_cost_88(tc.types, tc.cfg, g + 1u, kGoodsTools);
                hold_b88 += std::uint64_t{ready} *
                            house_group_cost_88(tc.types, tc.cfg, g + 1u, kGoodsBricks);
            }
        }
        // Cap the house-upgrade Wood hold (8t) BEFORE adding any ready monument's Wood cost so
        // Pioneer->Settler upgrades never starve new builds while a ready Church still reserves 15t.
        hold_w88 = std::min<std::uint64_t>(
            hold_w88, std::uint64_t{kAiUpgradeHoldMaxWoodTons} * kTon);
        // Reserve materials for ONLY the highest-priority next unbuilt monument in tier order so
        // unlocking University (32t Bricks) does not starve Salt/Spices/Tobacco/LampOil chains.
        const auto monuments = std::to_array<std::uint32_t>(
            {kTypeChurch, kTypeSchool, kTypeUniversity, kTypeBathhouse, kTypeTheater});
        for (const std::uint32_t mid : monuments) {
            const BuildingType* mbt = tc.types.find(TypeId{mid});
            if (mbt == nullptr || !can_ai_build_type(tc, sw, pl, *mbt)) {
                continue;
            }
            const bool stands = std::any_of(
                cc.service_buildings.begin(), cc.service_buildings.end(), [&](const Building* b) {
                    return b->type.v == mid ||
                           (mid == kTypeSchool &&
                            (b->type.v == kAiUpgradeRewriteSchoolId ||
                             b->type.v == kTypeUniversity));
                });
            if (stands) {
                continue;
            }
            std::uint64_t mw = 0u, mt = 0u, mb = 0u, mm = 0u;
            for (const CostEntry& ce : mbt->cost_goods) {
                if (ce.goods == kGoodsWood) {
                    mw = ce.amount_88;
                } else if (ce.goods == kGoodsTools) {
                    mt = ce.amount_88;
                } else if (ce.goods == kGoodsBricks) {
                    mb = ce.amount_88;
                } else if (ce.goods == kGoodsMarble) {
                    mm = ce.amount_88;
                }
            }
            const bool gold_near =
                pl.free_build || pl.money >= static_cast<std::int64_t>(mbt->cost_gold) + gold_res;
            if (gold_near || bricks_t * kAiMonumentBrickHalfDiv >= mb / kTon) {
                hold_b88 = std::max<std::uint64_t>(hold_b88, mb);
            }
            // Reserve Wood/Tools for a monument only once Bricks, Marble, and Gold are already
            // on hand; holding 30w/25t while still short of Bricks deadlocks Food/Cloth chains.
            const bool monument_ready =
                bricks_t >= mb / kTon && cc.stock_tons(kGoodsMarble) >= mm / kTon && gold_near;
            // Only lock Wood for a monument once upgrading Pioneer houses are not actively eating
            // every 4t of Wood (or Wood has already cleared kAiMonumentHoldMinWoodTons), preventing
            // a 20-minute deadlock where neither houses nor the Church can build.
            const bool wood_hold_safe =
                cc.upgrade_ready_by_tier[0] == 0u || wood_t >= kAiMonumentHoldMinWoodTons;
            if (monument_ready) {
                if (wood_hold_safe) {
                    hold_w88 = std::max<std::uint64_t>(hold_w88, mw);
                }
                hold_t88 = std::max<std::uint64_t>(hold_t88, mt);
            }
            break;
        }
        up_wood_res = static_cast<std::uint32_t>(hold_w88 / kTon);
        up_tools_res = static_cast<std::uint32_t>(hold_t88 / kTon);
        up_bricks_res = static_cast<std::uint32_t>(hold_b88 / kTon);
    } else {
        up_wood_res = (cc.is_capital && house_cnt >= 6u && wood_t < 18u) ? 4u : 0u;
        up_tools_res = (cc.is_capital && house_cnt >= 6u && tools_t < 12u) ? 2u : 0u;
        if (cc.is_capital && cc.tier >= 1u && house_cnt >= 16u && bricks_t >= 18u) {
            if (const BuildingType* cbt = tc.types.find(TypeId{kTypeChurch});
                cbt != nullptr && can_ai_build_type(tc, sw, pl, *cbt)) {
                const auto unc = find_uncovered_houses_for_type(cc, tc, kTypeChurch, 0u, 22);
                if (unc.uncovered_count >= house_cnt) { // 0 churches built yet!
                    up_wood_res = std::max<std::uint32_t>(up_wood_res, 15u);
                    up_tools_res = std::max<std::uint32_t>(up_tools_res, 9u);
                }
            }
        }
    }

    // 0. Auto-prospect island ores in legacy mode; improved mode uses physical scout prospecting
    // (Phase A.9 fair play, handled in ai_fleet.cpp) whenever the player has a live scout, and
    // falls back here on original scenarios (e.g. Marquess) that give AI players no scout figure.
    const bool has_live_scout =
        tc.ai_improved &&
        std::any_of(sw.figures().non_wildlife_slots.begin(), sw.figures().non_wildlife_slots.end(),
                    [&](const Slot si) {
                        const auto& sl = sw.figures().list.slots[si];
                        return sl.has_value() && !sl->expiry_stamp.has_value() &&
                               sl->owner == pl.index && sl->kind == kFigScout;
                    });
    if ((!tc.ai_improved || !has_live_scout) &&
        island_has_undiscovered_ore(*cc.island, pl.index) &&
        (!cc.is_capital || house_cnt >= 8u || cc.tier >= 1u)) {
        out.push_back(Command{pl.index, make_prospect_ore_cmd({cc.island->index, 0, 0})});
        emit_trace(trace, tc.tick, pl.index, cc.ref, "prospect_ore", cc.island->index.v,
                   harbour.x, harbour.y, "discover_ores");
        return true;
    }

    // --- SECONDARY RESOURCE COLONY WATERFALL (lean extraction outpost!) ---
    if (!cc.is_capital) {
        if (tc.ai_improved) {
            // Phase C.4: data-driven empire export chains on secondary colonies (handles Spices,
            // Tobacco, Salt, Iron, Bricks, Marble, Silk, Indigo, Gold, Gems, Wine, Pelts, Blubber).
            if (cc.foresters < 1u && wood_t < kAiColonyWoodTargetTons &&
                try_build_one(cc, tc, sw, pl, kTypeForester, cc.hub, PlaceZone::Farm, 0, 0, 0,
                              "p6i_colony_wood", out, trace)) {
                return true;
            }
            if (try_connect_city_roads(cc, tc, sw, pl, kTypeDirtRoad, out, trace)) {
                return true;
            }
            if (run_colony_export_chains(cc, tc, sw, pl, all_cities, gold_res, out, trace)) {
                return true;
            }
            if (try_plant_farm_crops(cc, tc, sw, pl, out, trace)) {
                return true;
            }
            const bool need_ter = cc.memory != nullptr && cc.memory->has_build_lock(cc, tc.tick);
            const bool need_ore_mkt = colony_needs_ore_market(cc, tc, pl.index);
            const std::uint32_t mkt_cap =
                need_ore_mkt ? kAiColonyOreMaxMarkets : kAiColonyMaxMarkets;
            if (cc.markets.size() < mkt_cap &&
                (cc.markets.size() < kAiColonyBaseMarkets || need_ter || need_ore_mkt) &&
                try_build_one(cc, tc, sw, pl, kTypeMarket, cc.hub, PlaceZone::MarketExpand,
                              gold_res, 0, 0, "p6i_colony_market", out, trace)) {
                return true;
            }
            return false;
        }
        if (cc.foresters < 1u && wood_t < 20u &&
            try_build_one(cc, tc, sw, pl, kTypeForester, cc.hub, PlaceZone::Farm, 100, 0, 0,
                          "colony_wood", out, trace)) {
            return true;
        }
        if (island_has_ore(*cc.island, tc.types, true)) {
            if (cc.salt_mines < 1u &&
                try_build_one(cc, tc, sw, pl, kTypeSaltMine, cc.hub, PlaceZone::Mine, 200, 0, 0,
                              "colony_salt_mine", out, trace)) {
                return true;
            }
            if (cc.salt_mines > 0u && cc.salt_works < cc.salt_mines &&
                try_build_one(cc, tc, sw, pl, kTypeSaltWorks, cc.hub, PlaceZone::Workshop, 200, 0,
                              0, "colony_salt_works", out, trace)) {
                return true;
            }
        }
        if (island_has_ore(*cc.island, tc.types, false)) {
            if (cc.ore_mines < 1u &&
                try_build_one(cc, tc, sw, pl, kTypeOreMine, cc.hub, PlaceZone::Mine, 200, 0, 0,
                              "colony_ore_mine", out, trace)) {
                return true;
            }
            if (cc.ore_mines > 0u && cc.smelters < cc.ore_mines &&
                try_build_one(cc, tc, sw, pl, kTypeSmelter, cc.hub, PlaceZone::Workshop, 200, 0, 0,
                              "colony_smelter", out, trace)) {
                return true;
            }
        }
        if (island_has_crop(*cc.island, tc.types, kCropSpices) && cc.spice_farms < 2u &&
            try_build_one(cc, tc, sw, pl, kTypeSpiceFarm, cc.hub, PlaceZone::Farm, 200, 0, 0,
                          "colony_spices", out, trace)) {
            return true;
        }
        if (island_has_crop(*cc.island, tc.types, kCropTobacco)) {
            if (cc.tobacco_farms < 2u &&
                try_build_one(cc, tc, sw, pl, kTypeTobaccoFarm, cc.hub, PlaceZone::Farm, 200, 0, 0,
                              "colony_tobacco_farm", out, trace)) {
                return true;
            }
            if (cc.tobacco_farms > 0u && cc.tobacco_factories < 1u &&
                try_build_one(cc, tc, sw, pl, kTypeTobaccoFactory, cc.hub, PlaceZone::Workshop, 200,
                              0, 0, "colony_tobacco_factory", out, trace)) {
                return true;
            }
        }
        if (island_has_crop(*cc.island, tc.types, kCropSilk) && cc.silk_farms < 2u &&
            try_build_one(cc, tc, sw, pl, kTypeSilkFarm, cc.hub, PlaceZone::Farm, 200, 0, 0,
                          "colony_silk", out, trace)) {
            return true;
        }
        if (island_has_crop(*cc.island, tc.types, kCropIndigo) && cc.indigo_farms < 1u &&
            try_build_one(cc, tc, sw, pl, kTypeIndigoFarm, cc.hub, PlaceZone::Farm, 200, 0, 0,
                          "colony_indigo", out, trace)) {
            return true;
        }
        if (cc.silk_farms > 0u && cc.indigo_farms > 0u && cc.dye_works < 1u &&
            try_build_one(cc, tc, sw, pl, kTypeDyeWorks, cc.hub, PlaceZone::Workshop, 200, 0, 0,
                          "colony_dyeworks", out, trace)) {
            return true;
        }
        if (island_has_crop(*cc.island, tc.types, kCropWine) && cc.wineries < 2u &&
            try_build_one(cc, tc, sw, pl, kTypeWinery, cc.hub, PlaceZone::Farm, 200, 0, 0,
                          "colony_wine", out, trace)) {
            return true;
        }
        if (try_connect_city_roads(cc, tc, sw, pl, kTypeDirtRoad, out, trace)) {
            return true;
        }
        if (try_plant_farm_crops(cc, tc, sw, pl, out, trace)) {
            return true;
        }
        // Expand colony market if an ore deposit lies outside owned territory
        if (cc.markets.size() < 2u &&
            try_build_one(cc, tc, sw, pl, kTypeMarket, cc.hub, PlaceZone::MarketExpand, 400, 0, 0,
                          "colony_market_expand", out, trace)) {
            return true;
        }
        // Always pair an existing colony Quarry with a Stonemason even if Bricks were shipped in.
        if (cc.quarries > 0u && cc.stonemasons < cc.quarries &&
            try_build_one(cc, tc, sw, pl, kTypeStonemason, mason_target(cc, tc),
                          PlaceZone::Workshop, 250, 0, 0, "colony_stonemason", out, trace)) {
            return true;
        }
        // If colony needs Bricks for Spices/Tobacco/Silk/Wine plantations, quarry locally if possible!
        if (bricks_t < 8u &&
            (island_has_crop(*cc.island, tc.types, kCropSpices) || island_has_crop(*cc.island, tc.types, kCropTobacco) ||
             island_has_crop(*cc.island, tc.types, kCropSilk) || island_has_crop(*cc.island, tc.types, kCropWine))) {
            if (cc.quarries < 1u &&
                (try_build_one(cc, tc, sw, pl, kTypeQuarryA, cc.hub, PlaceZone::Quarry, 250, 0, 0,
                               "colony_quarry", out, trace) ||
                 try_build_one(cc, tc, sw, pl, kTypeQuarryB, cc.hub, PlaceZone::Quarry, 250, 0, 0,
                               "colony_quarry_b", out, trace))) {
                return true;
            }
        }
        return false;
    }

    // --- MAIN RESIDENTIAL CITY WATERFALL (CCityCompStadt:+0x14) ---

    // P1: Emergency Safety & Education at uncovered-house centroids
    auto house_target = [&](std::uint32_t tid) -> TileXY {
        const auto unc = find_uncovered_houses_for_type(cc, tc, tid, 0u, 22);
        return unc.uncovered_count > 0u ? unc.centroid : cc.hub;
    };
    if (house_cnt >= 8u && cc.fire_brigades < 1u &&
        try_build_one(cc, tc, sw, pl, kTypeFireBrigade, house_target(kTypeFireBrigade),
                      PlaceZone::PublicCenter, gold_res, 0, 0, "p1_fire_brigade", out, trace)) {
        return true;
    }
    if (!tc.ai_improved && house_cnt >= 10u && cc.schools < 2u) {
        const auto unc = find_uncovered_houses_for_type(cc, tc, kTypeSchool, 0u, 22);
        if ((cc.schools == 0u || unc.uncovered_count >= 6u) &&
            try_build_one(cc, tc, sw, pl, kTypeSchool,
                          unc.uncovered_count > 0u ? unc.centroid : cc.hub,
                          PlaceZone::PublicCenter, gold_res, 0, 0, "p1_school", out, trace)) {
            return true;
        }
    }
    // Improved mode: build 1 School at Settlers so knowledge accrues for Well -> Fire Brigade
    // and mid-game techs (matches real players and HE Settler AI).
    if (tc.ai_improved && cc.is_capital && cc.tier >= kAiSettlerTier && house_cnt >= 14u &&
        cc.schools == 0u && cc.universities == 0u &&
        try_build_one(cc, tc, sw, pl, kTypeSchool, house_target(kTypeSchool),
                      PlaceZone::PublicCenter, gold_res, 0, 0, "p1_school", out, trace)) {
        return true;
    }
    if (house_cnt >= 14u && cc.doctors < 1u &&
        try_build_one(cc, tc, sw, pl, kTypeDoctor, house_target(kTypeDoctor),
                      PlaceZone::PublicCenter, gold_res, 0, 0, "p1_doctor", out, trace)) {
        return true;
    }
    if (!tc.ai_improved && cc.tier >= 2u && house_cnt >= 22u && cc.universities < 1u &&
        try_build_one(cc, tc, sw, pl, kTypeUniversity, house_target(kTypeUniversity),
                      PlaceZone::PublicCenter, 500, 0, 0, "p1_university", out, trace)) {
        return true;
    }
    if (cc.tier >= 2u && cc.universities > 0u && cc.libraries < 1u &&
        try_build_one(cc, tc, sw, pl, kTypeLibrary, house_target(kTypeLibrary),
                      PlaceZone::PublicCenter, 500, 0, 0, "p1_library", out, trace)) {
        return true;
    }
    if (tc.ai_improved && cc.tier >= kAiCitizenTier && house_cnt >= kAiCourthouseMinHouses &&
        std::none_of(cc.service_buildings.begin(), cc.service_buildings.end(),
                     [](const Building* b) { return b->type.v == kTypeCourthouse; }) &&
        try_build_one(cc, tc, sw, pl, kTypeCourthouse, house_target(kTypeCourthouse),
                      PlaceZone::PublicCenter, gold_res, up_wood_res, up_tools_res, "p4_courthouse",
                      out, trace)) {
        return true;
    }

    // P2: Immediate Bootstrap Survival (legacy mode; improved mode computes the opening order from
    // starting cargo, demand model, and det_mix(player, seed, profile) below).
    if (!tc.ai_improved) {
        if (cc.foresters < 1u &&
            try_build_one(cc, tc, sw, pl, kTypeForester, cc.hub, PlaceZone::Farm, 0, 0, 0,
                          "p2_first_forester", out, trace)) {
            return true;
        }
        if ((cc.hunters + cc.fishers + cc.small_farms) < 1u) {
            if (try_build_one(cc, tc, sw, pl, kTypeHunter, cc.hub, PlaceZone::Farm, 0, 0, 0,
                              "p2_first_hunter", out, trace)) {
                return true;
            }
            if (try_build_one(cc, tc, sw, pl, kTypeFisher, harbour,
                              PlaceZone::Coast, 0, 0, 0, "p2_first_fisher", out, trace)) {
                return true;
            }
        }
    }
    // The connector applies the city road budget and checks for blocked producer entrances.
    const std::uint32_t cobble_brick_min =
        tc.ai_improved ? (up_bricks_res + kAiCobbleExtraBricks) : 25u;
    const std::uint32_t road_tid =
        (cc.tier >= 2u && bricks_t >= cobble_brick_min) ? kTypeCobbleRoad : kTypeDirtRoad;
    if (try_connect_city_roads(cc, tc, sw, pl, road_tid, out, trace)) {
        return true;
    }

    // Build the first Forester directly before p3_first_market (10t Wood) or stands drain starting
    // Wood below 4t, preventing 2t-Wood starter deadlocks on low-wood openings.
    if (tc.ai_improved && cc.foresters == 0u && wood_t < kAiFirstForesterMinWoodTons &&
        try_build_one(cc, tc, sw, pl, kTypeForester, cc.hub, PlaceZone::Farm, 0, 0, 0,
                      "p2_first_forester", out, trace)) {
        return true;
    }

    // The first expansion market before houses fill the Kontor's outer ring: P8 runs last, and
    // a capital still on one market at minute 10 ends far smaller (8-seed audit). In improved mode
    // (Phase B), place the Plaza Market Hall right inside the reserved civic core at civic_center
    // so its 24-tile disc claims the entire plaza and surrounding housing ring at minute 0-1.
    const std::uint32_t first_mkt_houses =
        (tc.ai_improved && cc.town_plan.valid()) ? kAiPlazaFirstMarketMinHouses : 6u;
    if (cc.markets.size() < 2u && house_cnt >= first_mkt_houses) {
        if (tc.ai_improved && cc.is_capital && cc.town_plan.valid() &&
            std::max(std::abs(cc.town_plan.civic_center.x - harbour.x),
                     std::abs(cc.town_plan.civic_center.y - harbour.y)) >= kAiPlazaMarketMinDist) {
            if (try_build_one(cc, tc, sw, pl, kTypeMarket, cc.town_plan.civic_center,
                              PlaceZone::PublicCenter, gold_res, 0, 0, "p3_first_market", out,
                              trace)) {
                return true;
            }
        }
        if (try_build_one(cc, tc, sw, pl, kTypeMarket, cc.hub, PlaceZone::MarketExpand, 350, 0, 0,
                          "p3_first_market", out, trace)) {
            return true;
        }
    }

    // P3: Market Stand Coverage at Uncovered-House Centroids
    auto ensure_stand = [&](std::uint32_t stand_tid, std::uint32_t min_houses,
                            const char* tag) -> bool {
        if (house_cnt < min_houses) {
            return false;
        }
        std::uint32_t existing = 0;
        for (const auto& list : cc.city->index.lists) {
            for (const auto& slot : list.slots) {
                if (slot.has_value() && slot->type.v == stand_tid) {
                    ++existing;
                }
            }
        }
        const std::uint32_t max_stands =
            tc.ai_improved
                ? std::max<std::uint32_t>(
                      kAiMinStandsCap,
                      (house_cnt + kAiHousesPerStandCap - 1u) / kAiHousesPerStandCap)
                : std::max<std::uint32_t>(3u, (house_cnt + 4u) / 5u);
        const std::int32_t stand_rad = tc.ai_improved ? kAiStandCoverRadius : 17;
        const auto unc = find_uncovered_houses_for_type(cc, tc, stand_tid, 0u, stand_rad);
        const std::uint32_t min_unc =
            (tc.ai_improved && existing > 0u) ? kAiStandMinUncovered : 1u;
        const bool rescue_stand =
            tc.ai_improved && existing < kAiMaxStandsPerKind &&
            unc.uncovered_count >= kAiStandMinUncovered &&
            (stand_tid == kTypeStandFoodSalt || stand_tid == kTypeStandClothLeather ||
             stand_tid == kTypeStandTobaccoSpice);
        if ((existing >= max_stands && !rescue_stand) || unc.uncovered_count < min_unc) {
            return false;
        }
        return try_build_one(cc, tc, sw, pl, stand_tid, unc.centroid, PlaceZone::StandCentroid,
                             gold_res, 0, 0, tag, out, trace, &unc, min_unc);
    };
    if (house_cnt >= 1u && ensure_stand(kTypeStandFoodSalt, 1u, "p3_stand_food")) {
        return true;
    }
    if (house_cnt >= 4u && ensure_stand(kTypeStandClothLeather, 4u, "p3_stand_cloth")) {
        return true;
    }
    if ((cc.tier >= 1u || house_cnt >= 12u) &&
        ensure_stand(kTypeStandTobaccoSpice, cc.tier >= 1u ? kAiStarterHousesBase : 10u,
                     "p3_stand_tobacco_spice")) {
        return true;
    }
    if (cc.tier >= 2u) {
        if (ensure_stand(kTypeStandLampOil, 14u, "p3_stand_lampoil")) {
            return true;
        }
        if (ensure_stand(kTypeStandClothing, 16u, "p3_stand_clothing")) {
            return true;
        }
        if (ensure_stand(kTypeStandWine, 18u, "p3_stand_wine")) {
            return true;
        }
    }
    if (cc.tier >= 3u && ensure_stand(kTypeStandJewelry, 24u, "p3_stand_jewelry")) {
        return true;
    }

    // P4: Public Service Coverage (legacy mode; improved mode runs data-driven run_need_services).
    if (!tc.ai_improved) {
        auto ensure_public = [&](std::uint32_t pub_tid, std::uint32_t alt_tid, std::uint32_t min_h,
                                 std::uint32_t extra_min_unc, const char* tag) -> bool {
            if (house_cnt < min_h) {
                return false;
            }
            std::uint32_t existing = 0;
            for (const auto& list : cc.city->index.lists) {
                for (const auto& slot : list.slots) {
                    if (slot.has_value() &&
                        (slot->type.v == pub_tid || (alt_tid != 0u && slot->type.v == alt_tid))) {
                        ++existing;
                    }
                }
            }
            const std::uint32_t max_pub = (pub_tid == kTypeChurch)
                                              ? std::min<std::uint32_t>(2u, 1u + house_cnt / 80u)
                                              : std::max<std::uint32_t>(2u, (house_cnt + 9u) / 10u);
            if (existing >= max_pub) {
                return false;
            }
            const std::uint32_t min_unc = (existing == 0u) ? 1u : extra_min_unc;
            const auto unc = find_uncovered_houses_for_type(cc, tc, pub_tid, alt_tid, 22);
            if (unc.uncovered_count < min_unc) {
                return false;
            }
            const std::uint32_t w_res = (existing == 0u) ? 0u : up_wood_res;
            const std::uint32_t t_res = (existing == 0u) ? 0u : up_tools_res;
            return try_build_one(cc, tc, sw, pl, pub_tid, unc.centroid, PlaceZone::PublicCenter,
                                 gold_res, w_res, t_res, tag, out, trace);
        };
        if (ensure_public(kTypeChapel, kTypeChurch, 4u, 5u, "p4_chapel")) {
            return true;
        }
        if (ensure_public(kTypeTavern, kTypeLargeTavern, 6u, 5u, "p4_tavern")) {
            return true;
        }
        if (cc.tier >= 1u && ensure_public(kTypeChurch, 0u, 16u, 6u, "p4_church")) {
            return true;
        }
        if (cc.tier >= 2u) {
            if (ensure_public(kTypeBathhouse, 0u, 18u, 6u, "p4_bathhouse")) {
                return true;
            }
            if (ensure_public(kTypeCourthouse, 0u, 20u, 6u, "p4_courthouse")) {
                return true;
            }
            if (ensure_public(kTypeTheater, 0u, 26u, 6u, "p4_theater")) {
                return true;
            }
        }
    }

    // Improved mode unified planner (Phase A.1-A.4): data-driven services, carrying-capacity
    // housing toward the next stage milestone, and demand-model chains with computed opening order.
    if (tc.ai_improved && cc.memory != nullptr) {
        if (run_need_services(cc, tc, sw, pl, gold_res, 0u, 0u, out, trace)) {
            return true;
        }
        const std::uint32_t seed_mix =
            tc.settings.world_width ^ (tc.islands.count() * kAiSeedMixPrime);
        const std::uint64_t open_style =
            prof.typ <= kAiProfileTraderTypMax
                ? 0u
                : (prof.typ >= kAiProfileWarlordTypMin
                       ? (kAiOpenStyleCount - 1u)
                       : (det_mix(pl.index.v, seed_mix, prof.typ) % kAiOpenStyleCount));
        const std::uint32_t food_src =
            cc.hunters + cc.fishers + cc.small_farms + cc.bakeries + cc.butchers;
        const bool wood_first_open =
            open_style == 0u && house_cnt < kAiStarterHousesBase &&
            cc.foresters < kAiOpenWoodFirstForesters;
        const bool food_first_open =
            open_style == 1u && house_cnt < kAiStarterHousesBase &&
            (cc.foresters < 1u || food_src < 1u);
        // Build the first Forester directly before spending the last starting Wood on houses or
        // Food (where Food runs ahead of Wood in run_need_chains and can drain Wood to 0t).
        if (cc.foresters == 0u && wood_t < kAiFirstForesterMinWoodTons &&
            try_build_one(cc, tc, sw, pl, kTypeForester, cc.hub, PlaceZone::Farm, 0, 0, 0,
                          "p2_first_forester", out, trace)) {
            return true;
        }
        if ((wood_first_open || food_first_open) &&
            run_need_chains(cc, tc, sw, pl, all_cities, gold_res, up_wood_res, up_tools_res,
                            up_bricks_res, out, trace)) {
            return true;
        }
        const std::uint32_t target_houses = city_target_houses(cc, tc, pl, prof);
        const std::uint32_t food_dem = effective_demand_88(cc, tc, pl, kGoodsFood);
        const CitySupply food_sup = city_supply(cc, tc, kGoodsFood);
        // Keep the starter allowance and early half-demand threshold. A paused or blocked
        // producer cannot qualify the next house, while a proven import or an already-full store
        // (where run_need_chains deliberately pauses building food producers) can supply it.
        const bool food_ok =
            house_cnt < kAiStarterHousesBase ||
            pause_store_at_least(cc, kGoodsFood, kAiSurplusQuarters) ||
            (food_t >= kAiHouseFoodCushionTons &&
             (food_sup.available_88 * kAiEarlyFoodSupplyFactor >= food_dem ||
              sustained_import(cc, tc, kGoodsFood)));
        const bool cloth_ok = house_cnt < kAiHouseClothCheckCount ||
                              cc.stock_tons(kGoodsCloth) >= kAiHouseClothCushionTons ||
                              (cc.tier < kAiSettlerTier &&
                               (city_supply(cc, tc, kGoodsCloth).available_88 > 0u ||
                                sustained_import(cc, tc, kGoodsCloth)));
        const TileXY house_anchor =
            (cc.is_capital && cc.town_plan.valid()) ? cc.town_plan.civic_center : cc.hub;
        // Phase C.1: Aristocrat houses (580) are placed directly once stage 22 (1,900 merchants)
        // unlocks AND Clothing, Jewellery, Wine + Church/Bathhouse/Theatre/Pavilion already cover
        // the town so placed aristocrats will not collapse.
        if (cc.is_capital && cc.houses_by_tier[kAiAristocratTier] < kAiAristocratMaxHouses) {
            const BuildingType* abt = tc.types.find(TypeId{kTypeAristocratHouse});
            const bool goods_ready = cc.stock_tons(kGoodsClothing) >= kAiAristocratMinGoodTons &&
                                     cc.stock_tons(kGoodsJewelry) >= kAiAristocratMinGoodTons &&
                                     cc.stock_tons(kGoodsWine) >= kAiAristocratMinGoodTons;
            auto has_svc = [&](std::uint32_t stid) {
                return std::any_of(cc.service_buildings.begin(), cc.service_buildings.end(),
                                   [&](const Building* b) { return b->type.v == stid; });
            };
            const bool svcs_ready = has_svc(kTypeChurch) && has_svc(kTypeBathhouse) &&
                                    has_svc(kTypeTheater) && has_svc(kTypePavilion);
            if (abt != nullptr && can_ai_build_type(tc, sw, pl, *abt) && goods_ready &&
                svcs_ready &&
                try_build_one(cc, tc, sw, pl, kTypeAristocratHouse, house_anchor,
                              PlaceZone::HouseGrid, gold_res, 0u, 0u, "p5_aristocrat_house", out,
                              trace)) {
                return true;
            }
        }
        // Once a second city exists, prioritize the capital's first Small Shipyard ahead of extra
        // houses so multi-island empires unlock Ropemakers and a 2nd freight ship promptly.
        if (cc.is_capital && cc.shipyards == 0u && all_cities.size() >= kAiSupplyRouteStops &&
            cc.tier >= kAiSettlerTier &&
            try_build_one(cc, tc, sw, pl, kTypeSmallShipyard, harbour, PlaceZone::Coast, gold_res,
                          0u, 0u, "p7_shipyard", out, trace)) {
            return true;
        }
        // Damp endless Pioneer house rebuild churn when Settler forced needs (Salt/Alcohol) are
        // completely empty so production chains & territory expansion run instead of rebuilding ruins.
        const bool settler_needs_stable =
            cc.tier < kAiSettlerTier || house_cnt < 16u ||
            ((cc.stock_tons(kGoodsSalt) > 0u || cc.salt_works > 0u) &&
             (cc.stock_tons(kGoodsAlcohol) > 0u || cc.breweries > 0u || cc.distilleries > 0u));
        if (house_cnt < target_houses && food_ok && cloth_ok && settler_needs_stable) {
            if (try_build_one(cc, tc, sw, pl, kTypePioneerHouse, house_anchor, PlaceZone::HouseGrid,
                              0, up_wood_res, 0, "p5_house", out, trace)) {
                return true;
            }
            const BuildingType* hbt = tc.types.find(TypeId{kTypePioneerHouse});
            const std::uint32_t house_wres =
                up_wood_res + (cc.memory != nullptr ? cc.memory->reserved_wood(cc.ref) : 0u);
            const bool house_locked =
                cc.memory != nullptr &&
                cc.memory->locked(cc, "p5_house", kTypePioneerHouse, tc.tick);
            const bool house_affordable =
                hbt != nullptr && !house_locked &&
                can_afford_type(pl, *cc.city, *hbt, 0, house_wres, 0);
            if (house_affordable &&
                (cc.free_flat < kAiMarketExpandFreeFlat || house_cnt < kAiStarterHousesBase) &&
                cc.markets.size() < kMaxMarketsPerCity &&
                try_build_one(cc, tc, sw, pl, kTypeMarket, cc.hub, PlaceZone::MarketExpand,
                              gold_res, 0, 0, "p5_market_for_houses", out, trace)) {
                return true;
            }
        }
        if (run_need_chains(cc, tc, sw, pl, all_cities, gold_res, up_wood_res, up_tools_res,
                            up_bricks_res, out, trace)) {
            return true;
        }
    } else {
        // Legacy mode: fixed P5 house ladder + legacy P6 production switch.
        const std::uint32_t food_src =
            cc.hunters + cc.fishers + cc.small_farms + cc.bakeries + cc.butchers;
        std::uint32_t desired_houses = 6u;
        if (cc.foresters >= 2u && food_src >= 2u &&
            (cc.weavers >= 1u || cc.stock_tons(kGoodsCloth) >= 4u) && food_t >= 8u) {
            desired_houses = 12u;
        }
        if (cc.foresters >= 2u && food_src >= 3u &&
            (cc.weavers >= 2u || cc.stock_tons(kGoodsCloth) >= 4u ||
             (house_cnt >= 12u && cc.weavers >= 1u)) &&
            food_t >= 8u) {
            desired_houses = 18u;
        }
        if (cc.tier >= 1u && food_t >= 12u) {
            desired_houses = 28u;
        }
        if (cc.tier >= 1u && house_cnt >= 26u && food_t >= 16u && cc.stock_tons(kGoodsCloth) >= 6u) {
            desired_houses = 36u;
        }
        if (cc.tier >= 2u && food_t >= 18u) {
            desired_houses = 48u + static_cast<std::uint32_t>(prof.zielgruppe) * 4u;
        }
        if (cc.tier >= 3u && food_t >= 22u) {
            desired_houses = 60u + static_cast<std::uint32_t>(prof.zielgruppe) * 6u;
        }
        if (house_cnt < desired_houses && (house_cnt < 6u || food_t >= 8u)) {
            if (try_build_one(cc, tc, sw, pl, kTypePioneerHouse, cc.hub, PlaceZone::HouseGrid, 100,
                              up_wood_res, 0, "p5_house", out, trace)) {
                return true;
            }
            // Out of flat 4x4 house sites inside current territory -> immediately claim new land!
            if (cc.markets.size() < kMaxMarketsPerCity &&
                try_build_one(cc, tc, sw, pl, kTypeMarket, cc.hub, PlaceZone::MarketExpand, 300, 0,
                              0, "p5_market_for_houses", out, trace)) {
                return true;
            }
        }

        // P6: Deficit-Driven Production Chain Waterfall (GoodsA_T0..T3)
        const std::uint32_t* prio_data = kGoodsPriorityT0.data();
        std::size_t prio_len = kGoodsPriorityT0.size();
        if (cc.tier >= 2u) {
            prio_data = kGoodsPriorityT2.data();
            prio_len = kGoodsPriorityT2.size();
        } else if (cc.tier >= 1u) {
            prio_data = kGoodsPriorityT1.data();
            prio_len = kGoodsPriorityT1.size();
        }

        for (std::size_t idx = 0; idx < prio_len; ++idx) {
        const GoodsId g = prio_data[idx];
        switch (g) {
        case kGoodsWood: {
            // HE Baron scales 3-4 Foresters early and 5-6 in mid-game so wood never starves!
            // Under 9 t (a tannery's 5 t plus the 4 t reserve) every dearer build starves; AI
            // cities sat there in 94% of minutes, so a short city gets two more foresters.
            const std::uint32_t wood_short = wood_t < 9u ? 2u : 0u;
            const std::uint32_t want_f = std::clamp<std::uint32_t>(
                3u + cc.total_pop / 90u + wood_short, 3u, 6u + wood_short);
            if (cc.foresters < want_f && (cc.foresters < 3u || wood_t < 24u)) {
                if (try_build_one(cc, tc, sw, pl, kTypeForester, cc.hub, PlaceZone::Farm, gold_res,
                                  0, 0, "p6_forester", out, trace)) {
                    return true;
                }
            }
            break;
        }
        case kGoodsFood: {
            // Scale by POPULATION (Settlers eat 2x Pioneers!), matching HE Baron's Cattle+Butcher &
            // Grain+Bakery buildout so Food NEVER collapses at 250-500+ pop!
            const std::uint32_t food_cap = cc.hunters + cc.fishers + cc.small_farms +
                                           cc.bakeries * 2u + cc.butchers * 2u;
            const std::uint32_t want_food =
                std::max<std::uint32_t>(3u, 2u + cc.total_pop / 24u);
            if (food_cap < want_food || food_t < 18u) {
                if (cc.hunters < std::min<std::uint32_t>(4u, 1u + house_cnt / 7u) &&
                    try_build_one(cc, tc, sw, pl, kTypeHunter, cc.hub, PlaceZone::Farm, gold_res,
                                  up_wood_res, up_tools_res, "p6_hunter", out, trace)) {
                    return true;
                }
                if (cc.small_farms < std::min<std::uint32_t>(7u, 1u + house_cnt / 4u) &&
                    try_build_one(cc, tc, sw, pl, kTypeSmallFarm, cc.hub, PlaceZone::Farm, gold_res,
                                  up_wood_res, up_tools_res, "p6_small_farm", out, trace)) {
                    return true;
                }
                if (cc.fishers < std::min<std::uint32_t>(3u, 1u + house_cnt / 10u) &&
                    try_build_one(cc, tc, sw, pl, kTypeFisher, harbour, PlaceZone::Coast, gold_res,
                                  up_wood_res, up_tools_res, "p6_fisher", out, trace)) {
                    return true;
                }
                // Settler+ Grain -> Mill -> Bakery chain
                if ((house_cnt >= 12u || cc.tier >= 1u) && island_has_crop(*cc.island, tc.types, kCropGrain)) {
                    if (cc.grain_farms < std::min<std::uint32_t>(4u, 2u + house_cnt / 14u) &&
                        cc.grain_farms <= cc.mills * 2u + 1u &&
                        try_build_one(cc, tc, sw, pl, kTypeGrainFarm, cc.hub, PlaceZone::Farm,
                                      gold_res, up_wood_res, up_tools_res, "p6_grain_farm", out,
                                      trace)) {
                        return true;
                    }
                    if (cc.grain_farms > 0u && cc.mills < (cc.grain_farms + 1u) / 2u &&
                        try_build_one(cc, tc, sw, pl, kTypeMill, cc.hub, PlaceZone::Workshop,
                                      gold_res, up_wood_res, up_tools_res, "p6_mill", out, trace)) {
                        return true;
                    }
                    if (cc.mills > 0u && cc.bakeries < cc.mills &&
                        try_build_one(cc, tc, sw, pl, kTypeBakery, cc.hub, PlaceZone::Workshop,
                                      gold_res, up_wood_res, up_tools_res, "p6_bakery", out,
                                      trace)) {
                        return true;
                    }
                }
                // Settler+ Cattle -> Butcher chain (scale up to 6 Cattle + 3 Butchers at 350+ pop!)
                if (cc.tier >= 1u || cc.total_pop >= 140u) {
                    if (cc.cattle_farms < std::min<std::uint32_t>(6u, 2u + cc.total_pop / 120u) &&
                        cc.cattle_farms <= cc.butchers * 2u + 1u &&
                        try_build_one(cc, tc, sw, pl, kTypeCattleFarm, cc.hub, PlaceZone::Farm,
                                      gold_res, up_wood_res, up_tools_res, "p6_cattle", out,
                                      trace)) {
                        return true;
                    }
                    if (cc.cattle_farms > 0u &&
                        cc.butchers < std::min<std::uint32_t>(3u, cc.cattle_farms) &&
                        try_build_one(cc, tc, sw, pl, kTypeButcher, cc.hub, PlaceZone::Workshop,
                                      gold_res, up_wood_res, up_tools_res, "p6_butcher", out,
                                      trace)) {
                        return true;
                    }
                }
            }
            break;
        }
        case kGoodsCloth: {
            // HE Baron scales 4 Sheep + 2 Weavers by 12-16 houses and 6-7 Sheep + 3 Weavers by 25-33!
            const std::uint32_t want_w =
                std::clamp<std::uint32_t>(1u + (house_cnt + 4u) / 10u, 1u, 4u);
            const std::uint32_t wool_src = cc.sheep_farms + cc.cotton_farms;
            const std::uint32_t w_tid =
                (pl.research.researched(50u) && bricks_t >= 8u) ? kTypeWeavingMill : kTypeWeaver;
            // Get the 1st Weaver running immediately after the 1st Sheep Farm so Cloth flows early!
            if (wool_src >= 1u && cc.weavers == 0u) {
                if (try_build_one(cc, tc, sw, pl, w_tid, cc.hub, PlaceZone::Workshop, gold_res,
                                  up_wood_res, up_tools_res, "p6_weaver", out, trace)) {
                    return true;
                }
            }
            if (wool_src < want_w * 2u && (wool_src < 2u || cc.stock_tons(kGoodsCloth) < 16u)) {
                const std::uint32_t src_tid =
                    (island_has_crop(*cc.island, tc.types, kCropCotton) && cc.island->climate >= 4u)
                        ? kTypeCottonFarm
                        : kTypeSheepFarm;
                if (try_build_one(cc, tc, sw, pl, src_tid, cc.hub, PlaceZone::Farm, gold_res,
                                  up_wood_res, up_tools_res, "p6_wool_farm", out, trace)) {
                    return true;
                }
            }
            if (wool_src > cc.weavers && cc.weavers < want_w &&
                (cc.weavers < 2u || cc.stock_tons(kGoodsCloth) < 16u)) {
                if (try_build_one(cc, tc, sw, pl, w_tid, cc.hub, PlaceZone::Workshop, gold_res,
                                  up_wood_res, up_tools_res, "p6_weaver", out, trace)) {
                    return true;
                }
            }
            break;
        }
        case kGoodsAlcohol: {
            if (house_cnt < 5u) {
                break;
            }
            const std::uint32_t alc_src = cc.small_farms + cc.breweries * 2u + cc.distilleries * 2u;
            const std::uint32_t want_alc = std::clamp<std::uint32_t>(2u + house_cnt / 12u, 2u, 5u);
            if (alc_src < want_alc || cc.stock_tons(kGoodsAlcohol) < 8u) {
                if (cc.small_farms < std::min<std::uint32_t>(4u, 1u + house_cnt / 6u) &&
                    try_build_one(cc, tc, sw, pl, kTypeSmallFarm, cc.hub, PlaceZone::Farm, gold_res,
                                  up_wood_res, up_tools_res, "p6_alc_smallfarm", out, trace)) {
                    return true;
                }
                if (island_has_crop(*cc.island, tc.types, kCropHops) && (cc.tier >= 1u || house_cnt >= 10u)) {
                    if (cc.hops_farms < std::min<std::uint32_t>(3u, want_alc) &&
                        try_build_one(cc, tc, sw, pl, kTypeHopsFarm, cc.hub, PlaceZone::Farm,
                                      gold_res, up_wood_res, up_tools_res, "p6_hops", out, trace)) {
                        return true;
                    }
                    if (cc.hops_farms > 0u && cc.breweries < cc.hops_farms &&
                        try_build_one(cc, tc, sw, pl, kTypeBrewery, cc.hub, PlaceZone::Workshop,
                                      gold_res, up_wood_res, up_tools_res, "p6_brewery", out,
                                      trace)) {
                        return true;
                    }
                } else if (island_has_crop(*cc.island, tc.types, kCropSugar) &&
                           (cc.tier >= 1u || house_cnt >= 10u)) {
                    if (cc.sugar_farms < std::min<std::uint32_t>(3u, want_alc) &&
                        try_build_one(cc, tc, sw, pl, kTypeSugarFarm, cc.hub, PlaceZone::Farm,
                                      gold_res, up_wood_res, up_tools_res, "p6_sugar", out,
                                      trace)) {
                        return true;
                    }
                    if (cc.sugar_farms > 0u && cc.distilleries < cc.sugar_farms &&
                        try_build_one(cc, tc, sw, pl, kTypeDistillery, cc.hub, PlaceZone::Workshop,
                                      gold_res, up_wood_res, up_tools_res, "p6_distillery", out,
                                      trace)) {
                        return true;
                    }
                }
            }
            break;
        }
        case kGoodsLeather: {
            if (house_cnt >= 4u && cc.hunters > 0u &&
                cc.tanneries < std::clamp<std::uint32_t>(1u + house_cnt / 20u, 1u, 2u)) {
                if (try_build_one(cc, tc, sw, pl, kTypeTannery, cc.hub, PlaceZone::Workshop,
                                  gold_res, up_wood_res, up_tools_res, "p6_tannery", out, trace)) {
                    return true;
                }
            }
            break;
        }
        case kGoodsBricks: {
            if (house_cnt < 6u) {
                break;
            }
            // Pair any existing idle Quarry with a Stonemason before building a second Quarry.
            if (cc.quarries > 0u && cc.stonemasons < cc.quarries &&
                try_build_one(cc, tc, sw, pl, kTypeStonemason, mason_target(cc, tc),
                              PlaceZone::Workshop, gold_res, up_wood_res, up_tools_res,
                              "p6_stonemason", out, trace)) {
                return true;
            }
            const std::uint32_t want_q = (cc.tier >= 2u && bricks_t < 15u) ? 2u : 1u;
            if (cc.quarries < want_q) {
                if (try_build_one(cc, tc, sw, pl, kTypeQuarryA, cc.hub, PlaceZone::Quarry, gold_res,
                                  up_wood_res, up_tools_res, "p6_quarry", out, trace) ||
                    try_build_one(cc, tc, sw, pl, kTypeQuarryB, cc.hub, PlaceZone::Quarry, gold_res,
                                  up_wood_res, up_tools_res, "p6_quarry_b", out, trace)) {
                    return true;
                }
            }
            break;
        }
        case kGoodsSalt: {
            if (house_cnt >= 8u && island_has_ore(*cc.island, tc.types, true)) {
                if (cc.salt_mines < 1u &&
                    try_build_one(cc, tc, sw, pl, kTypeSaltMine, cc.hub, PlaceZone::Mine, gold_res,
                                  up_wood_res, up_tools_res, "p6_salt_mine", out, trace)) {
                    return true;
                }
                if (cc.salt_mines > 0u && cc.salt_works < cc.salt_mines &&
                    try_build_one(cc, tc, sw, pl, kTypeSaltWorks, cc.hub, PlaceZone::Workshop,
                                  gold_res, up_wood_res, up_tools_res, "p6_salt_works", out,
                                  trace)) {
                    return true;
                }
            }
            break;
        }
        case kGoodsIron:
        case kGoodsTools: {
            if (house_cnt < 8u) {
                break;
            }
            if (island_has_ore(*cc.island, tc.types, false)) {
                if (cc.ore_mines < 1u &&
                    try_build_one(cc, tc, sw, pl, kTypeOreMine, cc.hub, PlaceZone::Mine, gold_res,
                                  up_wood_res, up_tools_res, "p6_ore_mine", out, trace)) {
                    return true;
                }
                if (cc.ore_mines > 0u && cc.smelters < 1u &&
                    try_build_one(cc, tc, sw, pl, kTypeSmelter, cc.hub, PlaceZone::Workshop,
                                  gold_res, up_wood_res, up_tools_res, "p6_smelter", out, trace)) {
                    return true;
                }
            }
            if ((cc.smelters > 0u || cc.stock_tons(kGoodsIron) >= 4u) && cc.smiths < 1u &&
                try_build_one(cc, tc, sw, pl, kTypeSmith, cc.hub, PlaceZone::Workshop, gold_res,
                              up_wood_res, up_tools_res, "p6_smith", out, trace)) {
                return true;
            }
            break;
        }
        case kGoodsRopes: {
            if (house_cnt >= 10u && island_has_crop(*cc.island, tc.types, kCropFlax)) {
                if (cc.hemp_farms < 1u &&
                    try_build_one(cc, tc, sw, pl, kTypeHempFarm, cc.hub, PlaceZone::Farm, gold_res,
                                  up_wood_res, up_tools_res, "p6_hemp", out, trace)) {
                    return true;
                }
                if (cc.hemp_farms > 0u && cc.ropemakers < 1u &&
                    try_build_one(cc, tc, sw, pl, kTypeRopemaker, cc.hub, PlaceZone::Workshop,
                                  gold_res, up_wood_res, up_tools_res, "p6_ropemaker", out,
                                  trace)) {
                    return true;
                }
            }
            break;
        }
        case kGoodsSpices: {
            if (cc.tier >= 1u && island_has_crop(*cc.island, tc.types, kCropSpices) && cc.spice_farms < 2u &&
                try_build_one(cc, tc, sw, pl, kTypeSpiceFarm, cc.hub, PlaceZone::Farm, gold_res,
                              up_wood_res, up_tools_res, "p6_spices", out, trace)) {
                return true;
            }
            break;
        }
        case kGoodsTobacco: {
            if (cc.tier >= 1u && island_has_crop(*cc.island, tc.types, kCropTobacco)) {
                if (cc.tobacco_farms < 2u &&
                    try_build_one(cc, tc, sw, pl, kTypeTobaccoFarm, cc.hub, PlaceZone::Farm,
                                  gold_res, up_wood_res, up_tools_res, "p6_tobacco_farm", out,
                                  trace)) {
                    return true;
                }
                if (cc.tobacco_farms > 0u && cc.tobacco_factories < 1u &&
                    try_build_one(cc, tc, sw, pl, kTypeTobaccoFactory, cc.hub, PlaceZone::Workshop,
                                  gold_res, up_wood_res, up_tools_res, "p6_tobacco_factory", out,
                                  trace)) {
                    return true;
                }
            }
            break;
        }
        case kGoodsLampOil: {
            if (cc.tier >= 2u && cc.island->climate <= 2u) {
                if (cc.whalers < 1u &&
                    try_build_one(cc, tc, sw, pl, kTypeWhaler, harbour, PlaceZone::Coast, gold_res,
                                  up_wood_res, up_tools_res, "p6_whaler", out, trace)) {
                    return true;
                }
                if (cc.whalers > 0u && cc.whale_oil_factories < 1u &&
                    try_build_one(cc, tc, sw, pl, kTypeWhaleOilFactory, cc.hub, PlaceZone::Workshop,
                                  gold_res, up_wood_res, up_tools_res, "p6_whaleoil", out, trace)) {
                    return true;
                }
            }
            break;
        }
        case kGoodsPelts:
        case kGoodsClothing: {
            if (cc.tier >= 2u) {
                if (cc.island->climate <= 2u && cc.trappers < 1u &&
                    try_build_one(cc, tc, sw, pl, kTypeFurTrapper, cc.hub, PlaceZone::Farm,
                                  gold_res, up_wood_res, up_tools_res, "p6_trapper", out, trace)) {
                    return true;
                }
                if ((cc.trappers > 0u || cc.stock_tons(kGoodsPelts) >= 2u) && cc.tailors < 1u &&
                    try_build_one(cc, tc, sw, pl, kTypeTailor, cc.hub, PlaceZone::Workshop,
                                  gold_res, up_wood_res, up_tools_res, "p6_tailor", out, trace)) {
                    return true;
                }
            }
            break;
        }
        case kGoodsSilkCloth: {
            if (cc.tier >= 2u && island_has_crop(*cc.island, tc.types, kCropSilk) &&
                island_has_crop(*cc.island, tc.types, kCropIndigo)) {
                if (cc.silk_farms < 1u &&
                    try_build_one(cc, tc, sw, pl, kTypeSilkFarm, cc.hub, PlaceZone::Farm, gold_res,
                                  up_wood_res, up_tools_res, "p6_silk", out, trace)) {
                    return true;
                }
                if (cc.indigo_farms < 1u &&
                    try_build_one(cc, tc, sw, pl, kTypeIndigoFarm, cc.hub, PlaceZone::Farm,
                                  gold_res, up_wood_res, up_tools_res, "p6_indigo", out, trace)) {
                    return true;
                }
                if (cc.silk_farms > 0u && cc.indigo_farms > 0u && cc.dye_works < 1u &&
                    try_build_one(cc, tc, sw, pl, kTypeDyeWorks, cc.hub, PlaceZone::Workshop,
                                  gold_res, up_wood_res, up_tools_res, "p6_dyeworks", out, trace)) {
                    return true;
                }
            }
            break;
        }
        case kGoodsWine: {
            if (cc.tier >= 2u && island_has_crop(*cc.island, tc.types, kCropWine) && cc.wineries < 1u &&
                try_build_one(cc, tc, sw, pl, kTypeWinery, cc.hub, PlaceZone::Farm, gold_res,
                              up_wood_res, up_tools_res, "p6_winery", out, trace)) {
                return true;
            }
            break;
        }
        case kGoodsHerbs: {
            if (cc.doctors > 0u && island_has_crop(*cc.island, tc.types, kCropHerbs) && cc.herb_farms < 1u &&
                try_build_one(cc, tc, sw, pl, kTypeHerbFarm, cc.hub, PlaceZone::Farm, gold_res,
                              up_wood_res, up_tools_res, "p6_herbs", out, trace)) {
                return true;
            }
            break;
        }
        default: break;
        }
        }
    }

    // P6b: Plant crop fields around all farms/plantations needing crops!
    if (try_plant_farm_crops(cc, tc, sw, pl, out, trace)) {
        return true;
    }

    // P7: Shipyard & Military Facilities (governed by KAMPFTYP).
    // In improved mode, wait until a 1-city economy has a real production base & cash cushion
    // (or already owns a 2nd city) before sinking materials & upkeep into a Shipyard + fleet.
    const bool shipyard_ready =
        tc.ai_improved
            ? (all_cities.size() >= kAiSupplyRouteStops ||
               (cc.tier >= 1u && house_cnt >= 20u && cc.prod_buildings.size() >= 8u &&
                pl.money >= 3000))
            : (cc.tier >= 1u || house_cnt >= 14u);
    if (shipyard_ready && cc.shipyards < 1u &&
        try_build_one(cc, tc, sw, pl, kTypeSmallShipyard, harbour, PlaceZone::Coast,
                      tc.ai_improved ? gold_res : 500, 0u, 0u, "p7_shipyard", out, trace)) {
        return true;
    }
    if (tc.ai_improved && cc.tier >= kAiMerchantTier && cc.large_shipyards < 1u &&
        try_build_one(cc, tc, sw, pl, kTypeLargeShipyard, harbour, PlaceZone::Coast,
                      kAiShipyardGoldReserve, up_wood_res, up_tools_res, "p7_large_shipyard", out,
                      trace)) {
        return true;
    }
    bool peacetime_mil_austerity = false;
    if (tc.ai_improved && cc.memory != nullptr && cc.memory->budget().net_per_minute < 0 &&
        (pl.money < kAiAusterityWeighGold || ai_debt_step(pl.money) >= AiDebtStep::Weigh)) {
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
        peacetime_mil_austerity = !at_war_rival;
    }
    if ((prof.kampftyp & 0x0Fu) != 0u && house_cnt >= 14u && !peacetime_mil_austerity &&
        (!tc.ai_improved || (cc.tier >= kAiSettlerTier && bricks_t >= up_bricks_res))) {
        if (cc.fortresses < 1u && (prof.kampftyp >= 5u || cc.tier >= 2u) &&
            try_build_one(cc, tc, sw, pl, kTypeSmallFortress, cc.hub, PlaceZone::Defense, 600,
                          tc.ai_improved ? up_wood_res : 0u, tc.ai_improved ? up_tools_res : 0u,
                          "p7_fortress", out, trace)) {
            return true;
        }
        const std::uint32_t want_towers = (prof.kampftyp >= 7u) ? 2u : 1u;
        if (cc.towers < want_towers &&
            try_build_one(cc, tc, sw, pl, kTypeWatchtower, harbour, PlaceZone::Defense, 400,
                          tc.ai_improved ? up_wood_res : 0u, tc.ai_improved ? up_tools_res : 0u,
                          "p7_watchtower", out, trace)) {
            return true;
        }
        // Phase E.4: military profiles reinforce the harbour with Guard Towers (2230) at Citizen
        // tier and upgrade to Cannon Towers (2229) once Field Cannon (21) is researched.
        if (tc.ai_improved && cc.tier >= kAiCitizenTier) {
            const AiProfileWeights pw = ai_profile_weights(prof);
            const std::uint32_t heavy_tid =
                pl.research.researched(21u) ? kTypeCannonTower : kTypeGuardTower;
            std::uint32_t heavy_towers = 0u;
            for (const auto& list : cc.city->index.lists) {
                for (const auto& sl : list.slots) {
                    if (sl.has_value() &&
                        (sl->type.v == kTypeCannonTower || sl->type.v == kTypeGuardTower)) {
                        ++heavy_towers;
                    }
                }
            }
            if (heavy_towers < pw.want_cannon_towers &&
                try_build_one(cc, tc, sw, pl, heavy_tid, harbour, PlaceZone::Defense, gold_res,
                              up_wood_res, up_tools_res, "p7_cannon_tower", out, trace)) {
                return true;
            }
        }
        if (cc.fortresses > 0u && cc.smelters > 0u && cc.weapon_smiths < 1u &&
            try_build_one(cc, tc, sw, pl, kTypeWeaponSmithSmall, cc.hub, PlaceZone::Workshop, 500,
                          tc.ai_improved ? up_wood_res : 0u, tc.ai_improved ? up_tools_res : 0u,
                          "p7_weapon_smith", out, trace)) {
            return true;
        }
    }

    // P8: Territory Expansion via Main Market (improved mode expands only when free
    // flat land runs low or a needed build in this city hit no_site for missing terrain/meadows).
    const std::uint32_t want_markets =
        tc.ai_improved ? 1u
                       : std::clamp<std::uint32_t>(1u + (house_cnt + 5u) / 7u, 1u,
                                                   kMaxMarketsPerCity);
    const bool need_site_territory =
        tc.ai_improved && cc.markets.size() < kAiMarketExpandLockCap && cc.memory != nullptr &&
        cc.memory->has_build_lock(cc, tc.tick);
    const bool need_quarry_territory =
        tc.ai_improved && cc.is_capital && cc.quarries == 0u && cc.stonemasons == 0u &&
        (cc.tier >= kAiSettlerTier || house_cnt >= 8u) && cc.island != nullptr &&
        island_has_mountain(*cc.island);
    if (cc.markets.size() < kMaxMarketsPerCity &&
        (cc.markets.size() < want_markets || cc.free_flat < kAiMarketExpandFreeFlat ||
         need_site_territory || need_quarry_territory)) {
        if (try_build_one(cc, tc, sw, pl, kTypeMarket, cc.hub, PlaceZone::MarketExpand, 350, 0, 0,
                          "p8_market_expand", out, trace)) {
            return true;
        }
    }
    const std::uint32_t cap_t = cc.city->stock.capacity / kTon;
    const std::uint32_t max_cap_t =
        tc.ai_improved
            ? (cc.tier >= kAiCitizenTier ? kAiMaxStorageCitizenTons : kAiMaxStorageSettlerTons)
            : 200u;
    const std::uint32_t wh_wood =
        tc.ai_improved ? (kAiWarehouseUpgradeWood + up_wood_res) : 18u;
    const std::uint32_t wh_tools =
        tc.ai_improved ? (kAiWarehouseUpgradeTools + up_tools_res) : 10u;
    const bool wh_budget_ok =
        !tc.ai_improved || cc.memory == nullptr || cc.memory->fits(kAiWarehouseUpgradeGold, 0);
    if ((tc.ai_improved || pl.free_build) && cc.kontor != nullptr && cap_t < max_cap_t &&
        house_cnt >= 12u &&
        (wood_t + 10u >= cap_t || food_t + 10u >= cap_t ||
         (!tc.ai_improved && cc.tier >= 2u)) &&
        (pl.free_build ||
         (pl.money >= kAiWarehouseUpgradeGold && wood_t >= wh_wood && tools_t >= wh_tools &&
          wh_budget_ok))) {
        out.push_back(Command{pl.index, make_upgrade_warehouse_cmd({cc.ref})});
        emit_trace(trace, tc.tick, pl.index, cc.ref, "upgrade_warehouse", cap_t + 50u,
                   cc.kontor->x, cc.kontor->y, "expand_storage");
        return true;
    }
    return false;
}

} // namespace anno::sim::ai_detail
