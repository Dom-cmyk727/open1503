// Tuned Pirate AI (CPirateCompPlayer, CompLogic.dll):
// Hard spawn gate: strictly requires Citizens+ status (group >= 2) in a human player's city
// (when human players exist) — Pioneer/Settler towns NEVER trigger pirate spawns regardless of
// total population. Once unlocked, spawns are scarce and stochastically gated via deterministic
// 5-minute random roll windows + longer cooldowns so pirates do not appear immediately.
// Target acquisition: 41-tile scan radius, war-only (never Venetians), cargo gold value strictly
// above TYP threshold (empty/starting ships are never targeted), 60s pursuit abort, white-flag
// peaceful plunder within 11 tiles.
#include <anno/sim/scenario_script_state.hpp>

#include "ai_internal.hpp"

namespace anno::sim::ai_detail {

namespace {

struct PirateTypConfig {
    std::uint32_t spawn_cooldown_min;
    std::uint32_t min_match_min;
    std::uint32_t window_chance_pct; // per 5-minute deterministic roll window
    std::int32_t ship_thresh;
};

constexpr std::array<PirateTypConfig, 8> kPirateTyp = {{
    {45u, 30u, 10u, -1}, // TYP 0
    {40u, 28u, 10u, -1}, // TYP 1
    {35u, 25u, 12u, 18}, // TYP 2 (Mild — scarce & random post-Citizen spawns)
    {30u, 22u, 15u, 16}, // TYP 3
    {25u, 20u, 20u, 14}, // TYP 4
    {20u, 18u, 25u, 10}, // TYP 5 (Aggressive — still post-Citizen, unpredictable & scarce)
    {16u, 15u, 30u, 8},  // TYP 6
    {12u, 12u, 35u, 6},  // TYP 7
}};

std::uint32_t pirate_max_ships(std::uint32_t typ, std::int32_t human_ships,
                               std::int32_t citizen_cities) {
    if (typ >= kPirateTyp.size()) {
        return 1u;
    }
    if (typ == 6u) {
        return (human_ships > 8 || citizen_cities > 5) ? 2u : 1u;
    }
    if (typ == 7u) {
        return 1u + (human_ships > 6 ? 1u : 0u) + (citizen_cities > 5 ? 1u : 0u);
    }
    const auto& cfg = kPirateTyp[typ];
    return (cfg.ship_thresh >= 0 && human_ships > cfg.ship_thresh) ? 2u : 1u;
}

constexpr std::int32_t anno_approx_dist(std::int32_t ax, std::int32_t ay, std::int32_t bx,
                                        std::int32_t by) {
    const std::int32_t dx = ax >= bx ? (ax - bx) : (bx - ax);
    const std::int32_t dy = ay >= by ? (ay - by) : (by - ay);
    return (dx > dy) ? (dx + dy / 4) : (dy + dx / 4);
}

std::int32_t ship_cargo_gold(const TypeRegistry& types, const Figure& ship) {
    std::int64_t total = 0;
    for (const ShipHold& h : ship.holds) {
        if (h.goods == 0u || h.amount_88 < kTon) {
            continue;
        }
        const std::int64_t tons = static_cast<std::int64_t>(h.amount_88 / kTon);
        total += tons * static_cast<std::int64_t>(base_trade_price(types, h.goods, 0u));
    }
    return static_cast<std::int32_t>(std::min<std::int64_t>(total, INT32_MAX));
}

} // namespace

void run_pirate_ai(const TickContext& tc, const SerialWorld& sw, const WorldTileSource& wts,
                   const Player& pl, std::vector<Command>& out, AiTraceSink* trace) {
    const std::int32_t ww = static_cast<std::int32_t>(tc.settings.world_width);
    const std::int32_t wh = static_cast<std::int32_t>(tc.settings.world_height);
    const std::uint32_t typ = pirate_typ_of(pl);
    const std::int32_t min_cargo = pirate_min_cargo_gold(typ);
    const std::uint32_t now_sec = static_cast<std::uint32_t>(tc.tick / 500u);

    // 1. World counters for Citizen-gated pirate emergence:
    //    Strictly require Citizens+ status (house_group >= 2: Citizens, Merchants, or Aristocrats).
    //    Pioneer/Settler cities NEVER unlock pirates regardless of total population. When human
    //    players are present, require at least one human city to have reached Citizens status so
    //    an AI rushing Citizens never unleashes pirates early onto a Pioneer/Settler player.
    bool has_human_player = false;
    for (const auto& ps : sw.players().slots) {
        if (ps.has_value() && ps->state == PlayerState::Alive &&
            (ps->kind == 8u || ps->kind == 11u)) {
            has_human_player = true;
            break;
        }
    }
    std::int32_t citizen_cities = 0;
    bool human_has_citizens = false;
    std::uint64_t world_entropy =
        (static_cast<std::uint64_t>(ww) << 16) ^ static_cast<std::uint64_t>(wh) ^
        (static_cast<std::uint64_t>(tc.islands.count()) << 32);
    for (const auto& isl : sw.islands()) {
        if (!isl.has_value()) {
            continue;
        }
        world_entropy ^= (static_cast<std::uint64_t>(static_cast<std::uint32_t>(isl->tiles.x0()))
                          << 8) ^
                         static_cast<std::uint64_t>(static_cast<std::uint32_t>(isl->tiles.y0()));
        for (const auto& c : isl->cities) {
            if (!c.has_value()) {
                continue;
            }
            std::int64_t citizens_plus = 0;
            for (const auto& list : c->index.lists) {
                for (const auto& bs : list.slots) {
                    if (!bs.has_value()) {
                        continue;
                    }
                    if (const auto* h = std::get_if<House>(&bs->payload); h != nullptr) {
                        if (const BuildingType* bt = tc.types.find(bs->type); bt != nullptr) {
                            if (house_group(tc.cfg, bt->prodtype).value_or(0u) >= 2u) {
                                citizens_plus += h->e;
                            }
                        }
                    }
                }
            }
            if (citizens_plus > 0) {
                ++citizen_cities;
                if (const Player* op = sw.players().find(c->owner);
                    op != nullptr && (op->kind == 8u || op->kind == 11u)) {
                    human_has_citizens = true;
                }
            }
        }
    }
    const bool citizens_unlocked =
        citizen_cities >= 1 && (!has_human_player || human_has_citizens);

    std::int32_t human_ships = 0;
    std::uint32_t pirate_ships = 0u;
    for (const Slot si : sw.figures().ship_slots) {
        const auto& sl = sw.figures().list.slots[si];
        if (!sl.has_value() || sl->expiry_stamp.has_value() || sl->parent.valid() ||
            !sl->nav.has_value()) {
            continue;
        }
        if (sl->owner == pl.index) {
            ++pirate_ships;
        } else if (const Player* op = sw.players().find(sl->owner);
                   op != nullptr && (op->kind == 8u || op->kind == 11u)) {
            ++human_ships;
        }
    }

    // 2. Scarce, Random Post-Citizen Pirate Spawn Gate:
    //    Requires citizens_unlocked, minimum match duration, elapsed spawn cooldown, and a
    //    deterministic low-probability roll evaluated once per 5-minute window so pirates appear
    //    sporadically and unpredictably rather than immediately upon unlocking Citizens.
    const auto& tcfg = typ < kPirateTyp.size() ? kPirateTyp[typ] : kPirateTyp[2];
    const std::uint32_t max_ships = pirate_max_ships(typ, human_ships, citizen_cities);
    const std::uint32_t last_spawn_sec = pl.flags_a0 & kPirateLastSpawnSecMask;
    const std::uint32_t cd_sec = tcfg.spawn_cooldown_min * 60u;
    const std::uint32_t min_sec = tcfg.min_match_min * 60u;
    const std::uint32_t roll_bucket = now_sec / 300u; // 5-minute deterministic roll window
    const std::uint64_t spawn_roll =
        det_mix(pl.index.v, roll_bucket, world_entropy ^ 0x51A79E37ULL);
    const std::uint32_t spawn_elapsed = (now_sec - last_spawn_sec) & kPirateLastSpawnSecMask;
    if (citizens_unlocked && pirate_ships < max_ships && now_sec >= min_sec &&
        spawn_elapsed >= cd_sec && (spawn_roll % 100u) < tcfg.window_chance_pct) {
        const std::uint32_t edge =
            static_cast<std::uint32_t>(det_mix(pl.index.v, tc.tick, 0x51A7u) & 7u);
        out.push_back(Command{
            pl.index, make_pirate_action_cmd(PirateActionPayload{
                          PirateActionPayload::Kind::SpawnShip, {}, {}, edge | (typ << 8)})});
        emit_trace(trace, tc.tick, pl.index, CityRef{}, "pirate_spawn", typ,
                   static_cast<std::int32_t>(edge), citizen_cities, "citizen_random_gate");
    }

    // 3. Per-ship FSM: white-flag plunder, 60s pursuit timeout, 41-tile cargo-gated hunting, patrol.
    // Collect live ships once from ship_cells in deterministic slot order (avoids O(F^2) scans).
    std::vector<std::pair<Slot, const Figure*>> live_ships;
    for (const auto& [ck, ids] : sw.figures().ship_cells) {
        for (const FigureId fid : ids) {
            const auto sit = sw.figures().by_id.find(fid);
            if (sit == sw.figures().by_id.end()) {
                continue;
            }
            const Slot sl = sit->second;
            if (sl < sw.figures().list.slots.size() && sw.figures().list.slots[sl].has_value()) {
                const Figure& f = *sw.figures().list.slots[sl];
                if (!f.expiry_stamp.has_value() && !f.parent.valid() && f.nav.has_value()) {
                    live_ships.emplace_back(sl, &f);
                }
            }
        }
    }
    std::sort(live_ships.begin(), live_ships.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });

    for (const auto& [psl, pship_ptr] : live_ships) {
        const Figure& pship = *pship_ptr;
        if (pship.owner != pl.index ||
            (pship.state_word & tc.rules.nav.move_blocked_mask) != 0u) {
            continue;
        }
        const std::int32_t px0 = pship.pos.x >> kAiFixedPosTileShift;
        const std::int32_t py0 = pship.pos.y >> kAiFixedPosTileShift;
        const bool is_pursuing = (pship.home_counter & kPursuitActiveBit) != 0u;
        const std::uint32_t pursuit_sec = pship.home_counter & kPursuitSecMask;

        // A. White-flag peaceful plunder (HE 0): stationary pirate near stationary
        //    surrendered ship ((state_word & 0x0103) == 0x0100) within 11 tiles.
        if (!pship.nav->order.has_value()) {
            const Figure* surrender = nullptr;
            for (const auto& [tsl, tptr] : live_ships) {
                const Figure& tslot = *tptr;
                if (tslot.owner == pl.index || (tslot.state_word & 0x0103u) != 0x0100u) {
                    continue;
                }
                const std::int32_t tx = tslot.pos.x >> kAiFixedPosTileShift;
                const std::int32_t ty = tslot.pos.y >> kAiFixedPosTileShift;
                if (anno_approx_dist(px0, py0, tx, ty) > kPiratePlunderRadius) {
                    continue;
                }
                if (ship_cargo_gold(tc.types, tslot) > 0) {
                    surrender = &tslot;
                    break;
                }
            }
            if (surrender != nullptr) {
                out.push_back(Command{pl.index, make_pirate_action_cmd(PirateActionPayload{
                                                    PirateActionPayload::Kind::WhiteFlagPlunder,
                                                    pship.id, surrender->id, 0u})});
                emit_trace(trace, tc.tick, pl.index, CityRef{}, "pirate_plunder", surrender->kind,
                           surrender->pos.x >> kAiFixedPosTileShift,
                           surrender->pos.y >> kAiFixedPosTileShift, "white_flag");
                continue;
            }
        }

        // B. 60s (30,000-tick) pursuit abort timeout, modular 20-bit.
        if (is_pursuing && ((now_sec - pursuit_sec) & kPursuitSecMask) >= 60u) {
            out.push_back(Command{pl.index, make_pirate_action_cmd(PirateActionPayload{
                                                PirateActionPayload::Kind::SetPursuit, pship.id, {},
                                                0u})});
            if (pship.nav->order.has_value()) {
                out.push_back(Command{pl.index, StopCmd{pship.id}});
            }
            continue;
        }

        // C. Target Acquisition (HE 0): 41-tile radius, war enemies only (never
        //    Venetians), cargo gold strictly > min_cargo_gold[TYP].
        const bool attack_all =
            tc.scenario_script != nullptr &&
            std::find(tc.scenario_script->pirate_attack_all.begin(),
                      tc.scenario_script->pirate_attack_all.end(),
                      pl.index) != tc.scenario_script->pirate_attack_all.end();
        const Figure* prey = nullptr;
        std::int32_t best_dist = 1024;
        for (const auto& [tsl, tptr] : live_ships) {
            const Figure& tslot = *tptr;
            if (tslot.owner == pl.index || (tslot.state_word & 0x0002u) != 0u ||
                (tslot.state_word & kShipOnStocksState) != 0u) {
                continue;
            }
            const Player* op = sw.players().find(tslot.owner);
            if (op == nullptr || op->kind == 15u || op->kind == 16u) {
                continue; // Never attack pirates or Venetians
            }
            if (!attack_all && !players_at_war(sw.players(), pl.index, tslot.owner)) {
                continue;
            }
            const std::int32_t tx = tslot.pos.x >> kAiFixedPosTileShift;
            const std::int32_t ty = tslot.pos.y >> kAiFixedPosTileShift;
            const std::int32_t dist = anno_approx_dist(px0, py0, tx, ty);
            if (dist > kPirateScanRadius || dist >= best_dist) {
                continue;
            }
            if (!attack_all && ship_cargo_gold(tc.types, tslot) <= min_cargo) {
                continue; // Strict > required: empty/low-cargo ships are NEVER targeted!
            }
            best_dist = dist;
            prey = &tslot;
        }

        if (prey != nullptr) {
            const std::int32_t tx = prey->pos.x >> kAiFixedPosTileShift;
            const std::int32_t ty = prey->pos.y >> kAiFixedPosTileShift;
            // Destination hysteresis: skip re-ordering if prey moved <= 4 tiles from current goal
            if (pship.nav->order.has_value()) {
                const std::int32_t ox = pship.nav->order->target_x_q8 >> kAiFixedPosTileShift;
                const std::int32_t oy = pship.nav->order->target_y_q8 >> kAiFixedPosTileShift;
                if (anno_approx_dist(tx, ty, ox, oy) <= 4) {
                    continue;
                }
            }
            // Chase only when > 9 tiles away (HE 0); <= 9 is broadside/boarding range.
            if (best_dist > 9) {
                if (!is_pursuing) {
                    out.push_back(Command{pl.index, make_pirate_action_cmd(PirateActionPayload{
                                                        PirateActionPayload::Kind::SetPursuit,
                                                        pship.id, {},
                                                        kPursuitActiveBit | (now_sec & kPursuitSecMask)})});
                }
                const FixedPos goal =
                    find_naval_standoff_point(sw, wts, ww, wh, pship.id, pship.pos, prey->pos);
                out.push_back(Command{pl.index, MoveCmd{pship.id, goal.x, goal.y}});
                emit_trace(trace, tc.tick, pl.index, CityRef{}, "pirate_hunt", prey->owner.v,
                           goal.x >> kAiFixedPosTileShift, goal.y >> kAiFixedPosTileShift, "raid");
            }
            continue;
        }

        // D. Patrol (when idle): pre-placed early scenario pirates patrol their home sea corner
        //    until >= 3 qualifying cities exist; thereafter patrol open sea lanes deterministically.
        //    Hold station to fight broadside if an armed hostile warship is already in cannon range.
        if (!pship.nav->order.has_value()) {
            bool under_fire = false;
            for (const auto& [tsl, tptr] : live_ships) {
                const Figure& tslot = *tptr;
                if (tslot.owner == pl.index || tslot.cargo_88 == 0u ||
                    (tslot.state_word & kShipOnStocksState) != 0u ||
                    !players_at_war(sw.players(), pl.index, tslot.owner)) {
                    continue;
                }
                const std::int32_t tx = tslot.pos.x >> kAiFixedPosTileShift;
                const std::int32_t ty = tslot.pos.y >> kAiFixedPosTileShift;
                if (anno_approx_dist(px0, py0, tx, ty) <= 9) {
                    under_fire = true;
                    break;
                }
            }
            if (under_fire) {
                continue;
            }
            if (is_pursuing) {
                out.push_back(Command{pl.index, make_pirate_action_cmd(PirateActionPayload{
                                                    PirateActionPayload::Kind::SetPursuit, pship.id,
                                                    {}, 0u})});
            }
            const std::int32_t margin = kPirateBorderMarginTiles;
            const std::uint64_t h =
                det_mix(pship.id.v, tc.tick / kPiratePatrolPeriodTicks, 0x51A7u);
            std::int32_t px = margin;
            std::int32_t py = margin;
            if (!citizens_unlocked) {
                const std::int32_t span = std::max<std::int32_t>(
                    1, std::min(kPirateHomePatrolBoxTiles, std::min(ww, wh) - 2 * margin));
                const bool sw_corner = (px0 < ww / 2) && (py0 > wh / 2);
                const std::int32_t bx0 = sw_corner ? margin : std::max(margin, ww - margin - span);
                const std::int32_t by0 = sw_corner ? std::max(margin, wh - margin - span) : margin;
                px = bx0 + static_cast<std::int32_t>(h % static_cast<std::uint64_t>(span));
                py = by0 + static_cast<std::int32_t>((h >> 16) % static_cast<std::uint64_t>(span));
            } else {
                // Alternate between open-ocean sweeps and sea-lane patrols 28-36 tiles offshore
                // from active major-player harbours so pirates intercept shipping without entering
                // harbour cannon tower range (strictly gated by Citizens status & cargo_gold).
                std::vector<TileXY> harbours;
                if ((h & 1u) == 0u) {
                    for (std::uint32_t ii = 0u; ii < tc.islands.count(); ++ii) {
                        const Island* isl = sw.island(IslandId{ii});
                        if (isl == nullptr) {
                            continue;
                        }
                        for (const auto& c : isl->cities) {
                            if (!c.has_value() || !players_at_war(sw.players(), pl.index, c->owner)) {
                                continue;
                            }
                            const Player* op = sw.players().find(c->owner);
                            if (op == nullptr || op->kind == 14u || op->kind == 15u ||
                                op->kind == 16u) {
                                continue;
                            }
                            for (const auto& list : c->index.lists) {
                                for (const auto& bs : list.slots) {
                                    if (bs.has_value() && is_kontor_type(bs->type.v)) {
                                        harbours.push_back(TileXY{bs->x, bs->y});
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }
                if (!harbours.empty()) {
                    const TileXY kh = harbours[static_cast<std::size_t>((h >> 8) % harbours.size())];
                    static constexpr std::array<TileXY, 8> kOffs = {
                        {{32, 0}, {-32, 0}, {0, 32}, {0, -32}, {24, 24}, {-24, 24}, {24, -24}, {-24, -24}}};
                    const TileXY off = kOffs[static_cast<std::size_t>((h >> 24) & 7u)];
                    px = std::clamp<std::int32_t>(kh.x + off.x, margin, std::max(margin, ww - margin - 1));
                    py = std::clamp<std::int32_t>(kh.y + off.y, margin, std::max(margin, wh - margin - 1));
                } else {
                    px = margin + static_cast<std::int32_t>(
                                      h % static_cast<std::uint64_t>(std::max<int>(1, ww - 2 * margin)));
                    py = margin + static_cast<std::int32_t>(
                                      (h >> 16) %
                                      static_cast<std::uint64_t>(std::max<int>(1, wh - 2 * margin)));
                }
            }
            if (wts.tile_is_water(px, py)) {
                out.push_back(Command{
                    pl.index,
                    MoveCmd{pship.id,
                            static_cast<std::int32_t>(px * kAiTileUnits + kAiTileUnits / 2),
                            static_cast<std::int32_t>(py * kAiTileUnits + kAiTileUnits / 2)}});
            }
        }
    }
}

} // namespace anno::sim::ai_detail
