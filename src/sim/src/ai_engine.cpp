// Deterministic In-Sim AI Engine modeled on GOG & HE CompLogic.dll:
//   - 12 authentic COMPPROFIL2 profiles (TYP, LAGER, HANDEL, TRANSPORT, PROZENTE, KAMPFTYP,
//     MAXSTADT, ZIELGRUPPE)
//   - CFullCompPlayer: home & secondary island colonization, exact dock-range cargo unloading &
//     loading, native AssignFreightRouteCmd inter-island supply routes, 37-item research order
//     , shipyard/fleet management, diplomatic evaluation, naval patrol/combat/repair
//   - CCityCompStadt (+0x14 waterfall): structured 5x5 residential blocks + road network (2520/2500),
//     uncovered-house centroid Market Stands & Public Services,
//     deficit-driven production chains (GoodsA_T0..T3) with fertility checks & automatic crop
//     planting, auto-prospecting & mines/quarries, Market territory expansion & warehouse upgrades
//   - CPirateCompPlayer: multi-ship fleet raiding, patrol, retreat & replacement
//   - CHandelCompPlayer: physical Venetian trade ship loop across active player Kontors
#include <anno/sim/scenario_script_state.hpp>

#include "ai_engine.hpp"
#include "ai_internal.hpp"

namespace anno::sim::ai_detail {

namespace {

// Exact 12 shipped COMPPROFIL2 profiles (Profiles/Texte/Profil01..12.htm)
static constexpr std::array<AiProfile, 12> kProfiles = {{
    {"Hagen V. Sayn", 0, 3, 3, 3, 25, 0, 4, 3},     // Profil01: The Trader
    {"Padre Boileau", 1, 3, 3, 3, 23, 1, 4, 3},     // Profil02: The Reluctant One
    {"Herzog Albrecht", 2, 3, 3, 3, 22, 5, 5, 3},   // Profil03: The Upstart
    {"Duke O Leech", 3, 2, 3, 3, 20, 7, 5, 3},      // Profil04: The Just One
    {"V. Neidhardt", 4, 2, 3, 1, 18, 4, 6, 3},      // Profil05: The Introvert
    {"De La Rouke", 5, 2, 3, 1, 18, 3, 6, 3},       // Profil06: The Timid One
    {"Compte Duvoir", 6, 1, 3, 1, 18, 11, 7, 3},    // Profil07: The Warrior
    {"Heinrich", 7, 1, 3, 1, 18, 15, 7, 3},         // Profil08: The Tactician
    {"Ramirez", 1, 1, 3, 1, 18, 2, 5, 3},           // Profil09: The Quiet One
    {"Kleinmuth", 3, 3, 3, 1, 20, 9, 6, 3},         // Profil10: The Jolly One
    {"Maximilian", 5, 2, 3, 3, 22, 5, 7, 3},        // Profil11: The Resentful One
    {"Niklas V. Salach", 7, 3, 3, 3, 22, 11, 5, 3}, // Profil12: The Reckless One
}};

} // namespace

const AiProfile& profile_for_player(const Player& pl, std::uint32_t world_seed) {
    const std::uint64_t h = det_mix(pl.index.v, world_seed, 0x1503A1u);
    return kProfiles[static_cast<std::size_t>(h % kProfiles.size())];
}

namespace {

const AiProfile& permuted_profile_for_player(const Player& pl, std::uint32_t world_seed) {
    // Deterministic Fisher-Yates permutation of the 12 profiles so up to 12 rivals on the same
    // map receive distinct personalities rather than hashing into duplicate entries (A5).
    std::array<std::size_t, kProfiles.size()> perm{};
    for (std::size_t i = 0; i < perm.size(); ++i) {
        perm[i] = i;
    }
    for (std::size_t i = perm.size(); i-- > 1u;) {
        const std::size_t j =
            static_cast<std::size_t>(det_mix(world_seed, i, kAiSeedMixPrime) % (i + 1u));
        std::swap(perm[i], perm[j]);
    }
    return kProfiles[perm[static_cast<std::size_t>(pl.index.v) % perm.size()]];
}

} // namespace

bool crossed_period(std::uint64_t tick, std::uint16_t prev_stamp, std::uint64_t period) {
    if (period == 0u || tick == 0u) {
        return false;
    }
    const std::uint64_t dt =
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(tick) - prev_stamp);
    if (dt == 0u) {
        return false;
    }
    if (dt >= period || dt > tick) {
        return true;
    }
    return (tick / period) != ((tick - dt) / period);
}

bool players_at_war(const PlayerTable& players, PlayerId a, PlayerId b) {
    if (a == b) {
        return false;
    }
    const Player* pa = players.find(a);
    const Player* pb = players.find(b);
    if (pa == nullptr || pb == nullptr) {
        return false;
    }
    const Relation* ra = find_relation(*pa, b);
    const Relation* rb = find_relation(*pb, a);
    if (ra != nullptr || rb != nullptr) {
        return (ra != nullptr && ra->war != 0) || (rb != nullptr && rb->war != 0);
    }
    return (pa->kind == 15u && is_human_or_ai_kind(pb->kind)) ||
           (pb->kind == 15u && is_human_or_ai_kind(pa->kind));
}

std::uint32_t base_trade_price(const TypeRegistry& types, GoodsId goods, std::uint32_t climate) {
    if (const GoodsInfo* gi = types.goods(goods);
        gi != nullptr && gi->prices.has_value() && !gi->prices->climate.empty()) {
        const std::size_t ci = std::min<std::size_t>(climate, gi->prices->climate.size() - 1u);
        if (gi->prices->climate[ci] > 0u) {
            return gi->prices->climate[ci];
        }
    }
    return fallback_goods_price(goods);
}

void run_ai_pass(AiTraceSink* trace, const TickContext& tc, const SerialWorld& sw,
                 std::vector<Command>& out) {
    if (tc.settings.prop9 != 0u) {
        return; // Authentic AnnoWelt prop9 AI-disabled gate
    }
    const std::uint16_t prev_stamp = sw.players().stamp;
    if (!crossed_period(tc.tick, prev_stamp, kAiPassTicks)) {
        return;
    }
    // F5: bracket only active AI passes (after the 500-tick gate) so inactive ticks never dilute
    // active-pass timing statistics across 20ms vs 50ms cadences.
    struct ActivePassTimer {
        AiTraceSink* sink;
        std::uint64_t tick;
        ActivePassTimer(AiTraceSink* s, std::uint64_t t) : sink(s), tick(t) {
            if (sink != nullptr && sink->on_pass_begin != nullptr) {
                sink->on_pass_begin(sink->user, tick);
            }
        }
        ~ActivePassTimer() {
            if (sink != nullptr && sink->on_pass_end != nullptr) {
                sink->on_pass_end(sink->user, tick);
            }
        }
    } active_timer{trace, tc.tick};

    // 1. Patrolling scouts (kJobScoutPatrol) discover ore deposits near them every 5 s. The seam
    // (enhanced_ai_pass) runs the same check within the same radius every 250 ticks.
    if (crossed_period(tc.tick, prev_stamp, kScoutOrePeriodTicks) &&
        !sw.figures().combat_cells.empty()) {
        std::vector<std::pair<Slot, const Figure*>> scouts;
        for (const auto& [ck, ids] : sw.figures().combat_cells) {
            for (const FigureId fid : ids) {
                const auto sit = sw.figures().by_id.find(fid);
                if (sit == sw.figures().by_id.end()) {
                    continue;
                }
                const Slot sl = sit->second;
                if (sl < sw.figures().list.slots.size() && sw.figures().list.slots[sl].has_value()) {
                    const Figure& f = *sw.figures().list.slots[sl];
                    if (!f.expiry_stamp.has_value() && !f.parent.valid() &&
                        f.job == kJobScoutPatrol) {
                        scouts.emplace_back(sl, &f);
                    }
                }
            }
        }
        std::sort(scouts.begin(), scouts.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [sl, fslot] : scouts) {
            const std::int32_t sx = fslot->pos.x >> 8;
            const std::int32_t sy = fslot->pos.y >> 8;
            const auto iid = tc.islands.island_at(sx, sy);
            if (!iid) {
                continue;
            }
            const Island* isl = sw.island(*iid);
            if (isl == nullptr) {
                continue;
            }
            for (const OreObject& ore : isl->ore_objects) {
                if (std::binary_search(ore.discovered.begin(), ore.discovered.end(), fslot->owner)) {
                    continue;
                }
                const std::int32_t dx = ore.x - sx;
                const std::int32_t dy = ore.y - sy;
                if (dx * dx + dy * dy <= kScoutOreRadius * kScoutOreRadius) {
                    out.push_back(
                        Command{fslot->owner, make_prospect_ore_cmd({isl->index, sx, sy})});
                    break;
                }
            }
        }
    }

    const std::uint64_t cycle = tc.tick / kAiPassTicks;

    struct DuePlayer {
        const Player* pl = nullptr;
        bool is_pirate = false;
        bool is_venetian = false;
    };
    std::vector<DuePlayer> due_players;
    const std::uint32_t max_slots = tc.cfg.player_slots;
    for (std::uint32_t pslot = 0u; pslot < max_slots; ++pslot) {
        const Player* pl = sw.players().find(PlayerId{pslot});
        if (pl == nullptr || pl->state != PlayerState::Alive) {
            continue;
        }
        if (tc.scenario_script != nullptr && tc.scenario_script->is_ai_suspended(pl->index)) {
            continue;
        }
        const bool is_ai = (pl->kind == 12u || pl->kind == 13u) ||
                           ((pl->flags_a0 & 0x80000000u) != 0u);
        const bool is_pirate = (pl->kind == 15u);
        const bool is_venetian = (pl->kind == 16u);
        if (!is_ai && !is_pirate && !is_venetian) {
            continue;
        }
        // Players take turns: each acts every 4 s (kAiTurnPasses passes), for any step_ms.
        if ((cycle % kAiTurnPasses) != (pslot % kAiTurnPasses)) {
            continue;
        }
        due_players.push_back(DuePlayer{pl, is_pirate, is_venetian});
    }
    if (due_players.empty()) {
        return;
    }

    std::optional<WorldTileSource> local_wts;
    const WorldTileSource* wts_ptr = tc.world_tile_source;
    if (wts_ptr == nullptr) {
        const auto island_ptrs = collect_island_ptrs(tc, sw);
        local_wts.emplace(island_ptrs, tc.types,
                          static_cast<std::int32_t>(tc.settings.world_width),
                          static_cast<std::int32_t>(tc.settings.world_height),
                          ship_route_terrain_options(tc.rules.forestry_claim_hygiene));
        wts_ptr = &*local_wts;
    }
    const WorldTileSource& wts = *wts_ptr;

    auto plan_one_player = [&](const DuePlayer& dp, std::vector<Command>& dst_out,
                               LandPathPool* shared_land_paths) {
        const Player* pl = dp.pl;
        if (dp.is_pirate) {
            run_pirate_ai(tc, sw, wts, *pl, dst_out, trace);
            return;
        }
        if (dp.is_venetian) {
            run_free_trader_ai(tc, sw, wts, *pl, dst_out, trace);
            return;
        }

        // Full Computer Rival (CFullCompPlayer)
        std::uint32_t seed_mix = tc.settings.world_width ^ (tc.islands.count() * kAiSeedMixPrime);
        if (tc.ai_improved) {
            seed_mix ^= (tc.settings.world_height << kAiProfileMixShift);
            const std::uint32_t sample_n = std::min(tc.islands.count(), kAiProfileSampleIslands);
            for (std::uint32_t si = 0u; si < sample_n; ++si) {
                if (const Island* sisl = sw.island(IslandId{si}); sisl != nullptr) {
                    const TileRect sr = sisl->rect();
                    seed_mix ^= static_cast<std::uint32_t>(sr.x0) ^
                                (static_cast<std::uint32_t>(sr.y0) << kAiProfileMixShift);
                }
            }
        }
        // A scenario's profile for this player comes first, as in the original; otherwise one of
        // the built-in table (distinct permutation in improved mode, hash in legacy mode).
        AiProfile prof = tc.ai_improved ? permuted_profile_for_player(*pl, seed_mix)
                                        : profile_for_player(*pl, seed_mix);
        if (tc.ai_profiles != nullptr) {
            if (const AiProfileRecord* r = tc.ai_profiles->find(pl->index.v); r != nullptr) {
                prof.name = "";
                prof.typ = r->typ;
                prof.lager = r->lager;
                prof.handel = r->handel;
                prof.transport = r->transport;
                prof.prozente = r->prozente;
                prof.kampftyp = r->kampftyp;
                prof.max_stadt = r->max_stadt;
                prof.zielgruppe = r->zielgruppe;
            }
        }
        if (tc.ai_improved) {
            // The difficulty changes the city limit (improved mode only).
            const std::int32_t limit =
                static_cast<std::int32_t>(prof.max_stadt) +
                kAiCityLimitByDifficulty[std::min(tc.settings.prop2, kAiHardestDifficulty)];
            prof.max_stadt =
                static_cast<std::uint8_t>(std::clamp(limit, kAiMinCityLimit, kAiMaxCityLimit));
        }
        // The player's cities in island order; each census reads the world only, so they are
        // built on the host's threads when there are several.
        std::vector<std::pair<const Island*, const City*>> owned;
        for (std::uint32_t i = 0; i < tc.islands.count(); ++i) {
            const Island* isl = sw.island(IslandId{i});
            if (isl == nullptr) {
                continue;
            }
            for (const auto& c : isl->cities) {
                if (c.has_value() && c->owner == pl->index) {
                    owned.emplace_back(isl, &*c);
                }
            }
        }
        std::vector<CityCensus> cities(owned.size());
        std::vector<LandPathCache*> city_caches(owned.size(), nullptr);
        if (shared_land_paths != nullptr) {
            // Pre-size pool before any parallel_for; only hand out a slot when unique per island.
            for (const auto& [isl_p, _] : owned) {
                (void)shared_land_paths->for_island(isl_p->index);
            }
            for (std::size_t k = 0; k < owned.size(); ++k) {
                bool dup = false;
                for (std::size_t j = 0; j < k; ++j) {
                    if (owned[j].first->index == owned[k].first->index) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) {
                    city_caches[k] = &shared_land_paths->for_island(owned[k].first->index);
                }
            }
        }
        auto census = [&](std::uint64_t k) {
            cities[k] =
                build_city_census(tc, *owned[k].first, *owned[k].second, *pl, city_caches[k]);
        };
        if (tc.executor != nullptr && owned.size() > 1u) {
            parallel_for(*tc.executor, owned.size(), census);
        } else {
            for (std::uint64_t k = 0; k < owned.size(); ++k) {
                census(k);
            }
        }
        if (!cities.empty()) {
            // Capital = city with most houses (tiebreak: first city)
            std::size_t cap_idx = 0;
            for (std::size_t ci = 1; ci < cities.size(); ++ci) {
                if (cities[ci].houses.size() > cities[cap_idx].houses.size()) {
                    cap_idx = ci;
                }
            }
            if (cap_idx != 0u) {
                std::swap(cities[0], cities[cap_idx]);
            }
            cities[0].is_capital = true;
        }

        // The improved mode's memory for this turn (ai_memory.cpp); inactive as in the original.
        // Saved at the end of the turn, after the turn's other commands.
        AiMemoryTurn memory(tc, *pl, dst_out);
        if (memory.active()) {
            // The budget of expensive plans (AI-FIN-2), from the player's own accounts.
            std::vector<const CityAccounts*> accounts;
            accounts.reserve(cities.size());
            for (const CityCensus& cc : cities) {
                accounts.push_back(cc.city != nullptr ? &cc.city->accounts : nullptr);
            }
            const bool subsidised = !cities.empty() && tc.cfg.upkeep_period != 0u &&
                                    ai_subsidy_eligible(*pl, tc.ai_improved, tc.ai_subsidy);
            const AiProfileWeights pw = ai_profile_weights(prof);
            memory.set_budget(
                pl->money,
                ai_operating_gold_per_minute(accounts, std::uint64_t{pl->upkeep_a} + pl->upkeep_b,
                                             tc.cfg),
                subsidised ? static_cast<std::uint32_t>(kTicksPerMinute / tc.cfg.upkeep_period)
                           : 0u,
                tc.tick, pw.budget_cushion);
        }

        // In the improved mode each phase below runs on its own period (AiMemoryTurn::due);
        // as in the original, phases 1 to 3 run every turn.
        // Phase 1: Fleet, Founding, Unloading, Secondary Colonization & Freight Routes
        const bool fleet_due = memory.due(AiDomain::Fleet, tc.tick, true);
        if (fleet_due && tc.ai_improved && cities.size() > 1u) {
            prepare_colony_projects(cities, tc, sw, *pl, memory);
        }
        // Reuse the world's per-island land A* cache when running serially (avoids rebuilding
        // walkability and gives Commands::apply an instant route hit); parallel turns use local scratch.
        const bool fleet_spent = fleet_due &&
            run_ai_fleet_and_colonies(tc, sw, wts, *pl, prof, cities, memory, dst_out, trace,
                                      shared_land_paths);

        if (cities.empty()) {
            return;
        }

        // Emergency firebreak (0 gold, never starved by fleet/recruit turns or colony rotation):
        // demolish any burning building not covered by an active Fire Brigade to stop spread.
        if (tc.fires != nullptr && !tc.fires->fires.empty()) {
            for (const CityCensus& cc : cities) {
                if (cc.city == nullptr) {
                    continue;
                }
                auto brigade_covers = [&](const Building& b) -> bool {
                    for (const Building* sb : cc.service_buildings) {
                        if (sb->type.v != kTypeFireBrigade) {
                            continue;
                        }
                        const auto* in = std::get_if<Inert>(&sb->payload);
                        if (in != nullptr && !in->financial_active.value_or(true)) {
                            continue;
                        }
                        const std::int64_t dx = static_cast<std::int64_t>(b.x) - sb->x;
                        const std::int64_t dy = static_cast<std::int64_t>(b.y) - sb->y;
                        if (dx * dx + dy * dy <= 24LL * 24LL) {
                            return true;
                        }
                    }
                    return false;
                };
                for (const auto& list : cc.city->index.lists) {
                    for (const auto& slot : list.slots) {
                        if (!slot.has_value() || tc.fires->find(slot->id) == nullptr) {
                            continue;
                        }
                        if (is_kontor_type(slot->type.v) || slot->type.v == kTypeMarket ||
                            slot->type.v == kTypeMarketMid || brigade_covers(*slot)) {
                            continue;
                        }
                        dst_out.push_back(
                            Command{pl->index, DemolishCmd{cc.ref, {{slot->x, slot->y}}}});
                        emit_trace(trace, tc.tick, pl->index, cc.ref, "firebreak_demolish",
                                   slot->type.v, slot->x, slot->y, "stop_fire_spread");
                        break;
                    }
                }
            }
        }

        // Phase 2: Research (37-item CompLogic table; in improved mode research and city build
        // share a turn when both fit the budget/reservations, Phase A.7).
        const std::int64_t research_gold =
            (!fleet_spent && memory.due(AiDomain::Research, tc.tick, true))
                ? run_ai_research(tc, *pl, cities, memory, dst_out, trace)
                : 0;
        if (research_gold > 0 && memory.active()) {
            memory.spend(research_gold);
        }
        const bool research_spent = research_gold > 0;

        // Phase 3: City Build Waterfall. Improved mode alternates capital and colonies using
        // turn_idx / kAiCityTurnCapitalMod (immune to even-stride burst/pause phase lock where
        // turn_idx % 2 froze on 1 and starved the capital forever) and falls back to the other
        // city if the scheduled city had nothing to build this turn.
        const std::uint64_t turn_idx = cycle / kAiTurnPasses;
        std::size_t city_pick = static_cast<std::size_t>(turn_idx % cities.size());
        std::size_t alt_city = 0u;
        if (tc.ai_improved && cities.size() > 1u) {
            const std::uint64_t city_slot = turn_idx / kAiCityTurnCapitalMod;
            const std::size_t col_pick =
                1u + static_cast<std::size_t>((city_slot / kAiCityTurnCapitalMod) %
                                              (cities.size() - 1u));
            if ((city_slot % kAiCityTurnCapitalMod) == 0u) {
                city_pick = 0u;
                alt_city = col_pick;
            } else {
                city_pick = col_pick;
                alt_city = 0u;
            }
        }
        if (!fleet_spent && (tc.ai_improved || !research_spent) &&
            memory.due(AiDomain::City, tc.tick, true)) {
            auto run_one_city = [&](std::size_t idx) -> bool {
                if (tc.mission != nullptr && tc.mission->is_frozen(cities[idx].ref.island.v,
                                                                   cities[idx].ref.city.v)) {
                    return false;
                }
                if (memory.active()) {
                    cities[idx].memory = &memory;
                    memory.begin_city(cities[idx], tc, trace);
                    // Maintenance first, one island row a turn (AI-ECO-6); it costs nothing, so
                    // the build turn still follows.
                    (void)run_ai_maintenance(cities[idx], tc, *pl, memory.state().turns, dst_out,
                                             trace);
                }
                return run_city_build_waterfall(tc, sw, *pl, prof, cities[idx], cities, dst_out,
                                                trace);
            };
            if (!run_one_city(city_pick) && tc.ai_improved && cities.size() > 1u) {
                (void)run_one_city(alt_city);
            }
        }

        // Phase 4: trade lists, every 20 s (kTradeListTurns turns).
        if (memory.due(AiDomain::Trade, tc.tick,
                       ((cycle / kAiTurnPasses) % kTradeListTurns) == 0u)) {
            if (memory.active()) {
                cities[city_pick].memory = &memory;
            }
            const bool slot_changed =
                run_ai_trade_lists(tc, *pl, prof, cities[city_pick], dst_out, trace);
            // The improved mode's finances on the same period (AI-FIN).
            if (memory.active()) {
                run_ai_taxes(tc, *pl, cities, memory, dst_out, trace);
                run_ai_debt(tc, sw, *pl, prof, cities, memory, dst_out, trace);
                // Skip trade-buffer linking on the exact turn run_ai_trade_lists rewrote a slot so
                // SetTradeFlag never races a stale trade_lists entry (0x7c BadValue).
                if (!slot_changed) {
                    run_ai_trade_buffers(tc, *pl, cities[city_pick], memory, dst_out, trace);
                }
            }
        }

        // Phase 5: diplomacy, every 120 s (kDiplomacyTurns turns).
        if (memory.due(AiDomain::Diplomacy, tc.tick,
                       ((cycle / kAiTurnPasses) % kDiplomacyTurns) == 0u)) {
            run_ai_diplomacy(tc, sw, *pl, prof, cities, memory, dst_out, trace);
        }
    };

    // Pure read-only planning across due AI players: run concurrently on tc.executor when
    // multiple players share a cycle (e.g. rival + pirate/trader, or >8-player worlds), then
    // merge emitted commands strictly in ascending player-slot order.
    if (tc.executor != nullptr && trace == nullptr && due_players.size() > 1u) {
        std::vector<std::vector<Command>> per_out(due_players.size());
        std::vector<LandPathPool> fallback_pools;
        std::vector<LandPathPool>* pools = tc.parallel_land_paths;
        if (pools == nullptr) {
            fallback_pools.resize(due_players.size());
            pools = &fallback_pools;
        } else if (pools->size() < due_players.size()) {
            pools->resize(due_players.size());
        }
        parallel_for(*tc.executor, due_players.size(), [&](std::uint64_t k) {
            const std::size_t idx = static_cast<std::size_t>(k);
            plan_one_player(due_players[idx], per_out[idx], &(*pools)[idx]);
        });
        for (auto& cmds : per_out) {
            out.insert(out.end(), std::make_move_iterator(cmds.begin()),
                       std::make_move_iterator(cmds.end()));
        }
    } else {
        for (const DuePlayer& dp : due_players) {
            plan_one_player(dp, out, tc.land_paths);
        }
    }
}

} // namespace anno::sim::ai_detail
