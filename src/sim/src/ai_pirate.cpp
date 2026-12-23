// Authentic HE Pirate AI (CPirateCompPlayer, CompLogic.dll).
// Hard spawn gate: >= 3 qualifying cities (Citizens > 20 || TotalPop > 280) + TYP cooldown;
// Target acquisition: 41-tile scan radius, war-only (never Venetians), cargo gold value strictly
// above TYP threshold (empty/starting ships are never targeted), 60s pursuit abort, white-flag
// peaceful plunder within 11 tiles.
#include "ai_internal.hpp"

namespace anno::sim::ai_detail {

namespace {

struct PirateTypConfig {
    std::uint32_t spawn_cooldown_min;
    std::int32_t ship_thresh;
};

constexpr std::array<PirateTypConfig, 8> kPirateTyp = {{
    {25u, -1}, // TYP 0
    {18u, -1}, // TYP 1
    {15u, 16}, // TYP 2 (Mild)
    {12u, 14}, // TYP 3
    {10u, 12}, // TYP 4
    {8u, 9},   // TYP 5 (Aggressive)
    {6u, 7},   // TYP 6
    {4u, 6},   // TYP 7
}};

std::uint32_t pirate_max_ships(std::uint32_t typ, std::int32_t human_ships,
                               std::int32_t qual_cities) {
    if (typ >= kPirateTyp.size()) {
        return 1u;
    }
    if (typ == 6u) {
        return (human_ships > 7 || qual_cities > 5) ? 2u : 1u;
    }
    if (typ == 7u) {
        return 1u + (human_ships > 6 ? 1u : 0u) + (qual_cities > 5 ? 1u : 0u);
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

    // 1. World counters for HE spawn gate (slot[14]): qualifying cities & human ship count.
    std::int32_t qual_cities = 0;
    for (const auto& isl : sw.islands()) {
        if (!isl.has_value()) {
            continue;
        }
        for (const auto& c : isl->cities) {
            if (!c.has_value()) {
                continue;
            }
            std::int64_t total_pop = 0;
            std::int64_t citizens = 0;
            for (const auto& list : c->index.lists) {
                for (const auto& bs : list.slots) {
                    if (!bs.has_value()) {
                        continue;
                    }
                    if (const auto* h = std::get_if<House>(&bs->payload); h != nullptr) {
                        total_pop += h->e;
                        if (const BuildingType* bt = tc.types.find(bs->type); bt != nullptr) {
                            if (house_group(tc.cfg, bt->prodtype).value_or(0u) == 2u) {
                                citizens += h->e;
                            }
                        }
                    }
                }
            }
            if (citizens > 20 || total_pop > 280) {
                ++qual_cities;
            }
        }
    }

    std::int32_t human_ships = 0;
    std::uint32_t pirate_ships = 0u;
    for (const auto& sl : sw.figures().list.slots) {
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

    // 2. Authentic HE Pirate Spawn Gate (slot[14]):
    //    qual_cities > 2, cooldown elapsed, pirate_ships < max_ships(typ, human_ships, qual_cities).
    const std::uint32_t max_ships = pirate_max_ships(typ, human_ships, qual_cities);
    const std::uint32_t last_spawn_sec = pl.flags_a0 & kPirateLastSpawnSecMask;
    const std::uint32_t cd_sec =
        (typ < kPirateTyp.size() ? kPirateTyp[typ].spawn_cooldown_min : 15u) * 60u;
    if (qual_cities > 2 && pirate_ships < max_ships && now_sec >= last_spawn_sec + cd_sec) {
        const std::uint32_t edge =
            static_cast<std::uint32_t>(det_mix(pl.index.v, tc.tick, 0x51A7u) & 7u);
        out.push_back(Command{
            pl.index, make_pirate_action_cmd(PirateActionPayload{
                          PirateActionPayload::Kind::SpawnShip, {}, {}, edge | (typ << 8)})});
        emit_trace(trace, tc.tick, pl.index, CityRef{}, "pirate_spawn", typ,
                   static_cast<std::int32_t>(edge), qual_cities, "he_gate");
    }

    // 3. Per-ship FSM: white-flag plunder, 60s pursuit timeout, 41-tile cargo-gated hunting, patrol.
    constexpr std::int32_t kPirateScanRadius = 41;
    constexpr std::int32_t kPiratePlunderRadius = 11;
    constexpr std::uint32_t kPursuitActiveBit = 0x100000u;
    constexpr std::uint32_t kPursuitSecMask = 0x0FFFFFu;

    for (const auto& pslot : sw.figures().list.slots) {
        if (!pslot.has_value() || pslot->expiry_stamp.has_value() || pslot->parent.valid() ||
            !pslot->nav.has_value() || pslot->owner != pl.index ||
            (pslot->state_word & tc.rules.nav.move_blocked_mask) != 0u) {
            continue;
        }
        const Figure& pship = *pslot;
        const std::int32_t px0 = pship.pos.x >> kAiFixedPosTileShift;
        const std::int32_t py0 = pship.pos.y >> kAiFixedPosTileShift;
        const bool is_pursuing = (pship.home_counter & kPursuitActiveBit) != 0u;
        const std::uint32_t pursuit_sec = pship.home_counter & kPursuitSecMask;

        // A. White-flag peaceful plunder (HE 0): stationary pirate near stationary
        //    surrendered ship ((state_word & 0x0103) == 0x0100) within 11 tiles.
        if (!pship.nav->order.has_value()) {
            const Figure* surrender = nullptr;
            for (const auto& tslot : sw.figures().list.slots) {
                if (!tslot.has_value() || tslot->expiry_stamp.has_value() ||
                    tslot->parent.valid() || !tslot->nav.has_value() || tslot->owner == pl.index) {
                    continue;
                }
                if ((tslot->state_word & 0x0103u) != 0x0100u) {
                    continue;
                }
                const std::int32_t tx = tslot->pos.x >> kAiFixedPosTileShift;
                const std::int32_t ty = tslot->pos.y >> kAiFixedPosTileShift;
                if (anno_approx_dist(px0, py0, tx, ty) > kPiratePlunderRadius) {
                    continue;
                }
                if (ship_cargo_gold(tc.types, *tslot) > 0) {
                    surrender = &*tslot;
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

        // B. 60s (30,000-tick) pursuit abort timeout (HE state 39 @ f).
        if (is_pursuing && now_sec >= pursuit_sec + 60u) {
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
        const Figure* prey = nullptr;
        std::int32_t best_dist = 1024;
        for (const auto& tslot : sw.figures().list.slots) {
            if (!tslot.has_value() || tslot->expiry_stamp.has_value() || tslot->parent.valid() ||
                !tslot->nav.has_value() || tslot->owner == pl.index ||
                (tslot->state_word & 0x0002u) != 0u) {
                continue;
            }
            const Player* op = sw.players().find(tslot->owner);
            if (op == nullptr || op->kind == 15u || op->kind == 16u) {
                continue; // Never attack pirates or Venetians
            }
            if (!players_at_war(sw.players(), pl.index, tslot->owner)) {
                continue;
            }
            const std::int32_t tx = tslot->pos.x >> kAiFixedPosTileShift;
            const std::int32_t ty = tslot->pos.y >> kAiFixedPosTileShift;
            const std::int32_t dist = anno_approx_dist(px0, py0, tx, ty);
            if (dist > kPirateScanRadius || dist >= best_dist) {
                continue;
            }
            if (ship_cargo_gold(tc.types, *tslot) <= min_cargo) {
                continue; // Strict > required: empty/low-cargo ships are NEVER targeted!
            }
            best_dist = dist;
            prey = &*tslot;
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
            for (const auto& tslot : sw.figures().list.slots) {
                if (!tslot.has_value() || tslot->expiry_stamp.has_value() ||
                    tslot->parent.valid() || !tslot->nav.has_value() ||
                    tslot->owner == pl.index || tslot->cargo_88 == 0u ||
                    !players_at_war(sw.players(), pl.index, tslot->owner)) {
                    continue;
                }
                const std::int32_t tx = tslot->pos.x >> kAiFixedPosTileShift;
                const std::int32_t ty = tslot->pos.y >> kAiFixedPosTileShift;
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
            if (qual_cities <= 2) {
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
                // harbour cannon tower range (still strictly gated by qual_cities > 2 & cargo_gold).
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
