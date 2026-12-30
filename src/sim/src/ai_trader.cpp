// Authentic HE Free Trader (CHandelCompPlayer, CompLogic.dll).
// Physical ship-based trading: fleet scales 1..5 with qualifying cities (pop > 33),
// Tools (41) & Iron (15) supply pools accrue every 11,500 ticks from the world tier histogram,
// and ships run the 7-stage docked pipeline on arrival at coastal Kontors.
#include "ai_internal.hpp"

namespace anno::sim::ai_detail {

namespace {

std::uint16_t encode_port_key(CityRef c) {
    return static_cast<std::uint16_t>((((c.island.v + 1u) & 0xFFu) << 8) | (c.city.v & 0xFFu));
}

std::int64_t city_total_pop(const City& c) {
    std::int64_t pop = 0;
    for (const auto& list : c.index.lists) {
        for (const auto& bs : list.slots) {
            if (!bs.has_value()) {
                continue;
            }
            if (const auto* h = std::get_if<House>(&bs->payload); h != nullptr) {
                pop += h->e;
            }
        }
    }
    return pop;
}

std::uint32_t he_target_ships(std::uint32_t qual_cities) {
    if (qual_cities == 0u) return 0u;
    if (qual_cities <= 2u) return 1u;
    if (qual_cities <= 5u) return 2u;
    if (qual_cities <= 8u) return 3u;
    if (qual_cities <= 10u) return 4u;
    return 5u;
}

} // namespace

void run_free_trader_ai(const TickContext& tc, const SerialWorld& sw, const WorldTileSource& wts,
                        const Player& pl, std::vector<Command>& out, AiTraceSink* trace) {
    // 1. Periodic 11,500-tick Tools/Iron pool accrual & treasury floor (HE slot[14]).
    const std::uint64_t prev_t = tc.tick > 2000u ? (tc.tick - 2000u) : 0u;
    if (tc.tick == 2000u || (tc.tick / 11500u) != (prev_t / 11500u)) {
        out.push_back(Command{pl.index, make_trader_action_cmd(TraderActionPayload{
                                            TraderActionPayload::Kind::PoolAccrual, {}, {}, 0u})});
    }

    // 2. Collect all peaceful player coastal Kontor docks & qualifying cities (pop > 33).
    struct PortDock {
        CityRef city;
        TileXY dock;
        const Island* isl = nullptr;
        const City* cptr = nullptr;
        const Player* owner_pl = nullptr;
        const Building* kontor = nullptr;
        const BuildingType* kt = nullptr;
        std::uint32_t climate = 0;
        bool is_human = false;
        std::uint16_t key = 0;
    };
    std::vector<PortDock> ports;
    std::uint32_t qual_cities = 0u;
    bool any_human_port = false;

    for (std::uint32_t i = 0; i < tc.islands.count(); ++i) {
        const Island* isl = sw.island(IslandId{i});
        if (isl == nullptr) {
            continue;
        }
        for (const auto& c : isl->cities) {
            if (!c.has_value() || c->owner == pl.index ||
                players_at_war(sw.players(), pl.index, c->owner)) {
                continue;
            }
            const Player* owner_pl = sw.players().find(c->owner);
            if (owner_pl == nullptr || owner_pl->state != PlayerState::Alive) {
                continue;
            }
            const bool is_major =
                (owner_pl->kind == 8u || owner_pl->kind == 11u || owner_pl->kind == 12u);
            if (!is_major) {
                continue; // Skip Natives (14) & Pirates (15)
            }
            if (city_total_pop(*c) > 33) {
                ++qual_cities;
            }
            const Building* kontor = nullptr;
            for (const auto& list : c->index.lists) {
                for (const auto& bs : list.slots) {
                    if (bs.has_value() && is_kontor_type(bs->type.v)) {
                        kontor = &*bs;
                        break;
                    }
                }
                if (kontor != nullptr) {
                    break;
                }
            }
            if (kontor == nullptr) {
                continue;
            }
            const BuildingType* kt = tc.types.find(kontor->type);
            if (kt == nullptr) {
                continue;
            }
            if (const auto dock = find_kontor_water_dock(*isl, *c, *kontor, *kt, wts, tc,
                                                         FixedPos{0, 0}, false, &sw.figures());
                dock.has_value()) {
                const bool human =
                    (owner_pl->kind == 8u || owner_pl->kind == 11u) &&
                    (owner_pl->flags_a0 & 0x80000000u) == 0u;
                if (human) {
                    any_human_port = true;
                }
                const CityRef cref{isl->index, c->number};
                ports.push_back(PortDock{cref, *dock, isl, &*c, owner_pl, kontor, kt, isl->climate,
                                         human, encode_port_key(cref)});
            }
        }
    }
    if (ports.empty()) {
        return;
    }

    // Collect active Venetian ships and their currently targeted port keys (anti-dogpile).
    std::vector<const Figure*> ships;
    std::vector<std::uint16_t> claimed_keys;
    for (const Slot si : sw.figures().ship_slots) {
        const auto& sl = sw.figures().list.slots[si];
        if (!sl.has_value() || sl->expiry_stamp.has_value() || sl->parent.valid() ||
            !sl->nav.has_value() || sl->owner != pl.index) {
            continue;
        }
        ships.push_back(&*sl);
        const std::uint16_t ck = static_cast<std::uint16_t>(sl->home_counter & 0xFFFFu);
        if (ck != 0u) {
            claimed_keys.push_back(ck);
        }
    }

    const std::uint32_t non_human_visits = (pl.flags_a0 >> kVenNonHumanVisitsShift) & 0xFu;
    const bool force_human = (non_human_visits > 3u && any_human_port);
    const std::int32_t ww = static_cast<std::int32_t>(tc.settings.world_width);
    const std::int32_t wh = static_cast<std::int32_t>(tc.settings.world_height);
    // Review #7: Track berths & ports claimed earlier in this same AI pass so two idle
    // Free Traders are never dispatched to the identical dock tile simultaneously.
    std::vector<TileXY> reserved_docks;
    std::vector<std::uint16_t> reserved_port_keys;

    for (std::size_t si = 0; si < ships.size(); ++si) {
        const Figure& ship = *ships[si];
        if ((ship.state_word & tc.rules.nav.move_blocked_mask) != 0u) {
            continue;
        }
        if (ship.nav->order.has_value()) {
            continue; // Still sailing
        }
        const std::uint16_t cur_key = static_cast<std::uint16_t>(ship.home_counter & 0xFFFFu);
        const std::uint16_t prev_key = static_cast<std::uint16_t>((ship.home_counter >> 16) & 0xFFFFu);
        const std::int32_t sx = ship.pos.x >> kAiFixedPosTileShift;
        const std::int32_t sy = ship.pos.y >> kAiFixedPosTileShift;

        // A. If stationary at our targeted Kontor dock (authoritative footprint + owned outline
        //    check shared with DockedTrade, Review #7), run trade once!
        if (cur_key != 0u) {
            const PortDock* docked_port = nullptr;
            for (const PortDock& pd : ports) {
                if (pd.key == cur_key && pd.isl != nullptr && pd.cptr != nullptr &&
                    pd.kontor != nullptr && pd.kt != nullptr) {
                    if (ship_in_warehouse_dock_range(*pd.isl, *pd.cptr, *pd.kontor, *pd.kt,
                                                     tc.rules.cargo, ship.pos)) {
                        docked_port = &pd;
                    }
                    break;
                }
            }
            if (docked_port != nullptr) {
                reserved_docks.push_back(TileXY{sx, sy});
                reserved_port_keys.push_back(cur_key);
                out.push_back(Command{
                    pl.index,
                    make_trader_action_cmd(TraderActionPayload{
                        TraderActionPayload::Kind::DockedTrade, ship.id, docked_port->city, 0u})});
                emit_trace(trace, tc.tick, pl.index, docked_port->city, "venetian_dock_trade",
                           ship.kind, sx, sy, "he_pipeline");
                continue; // Pause one pass at pier, then depart on next AI cycle
            }
        }

        // B. Single-port map: sail offshore on a visible voyage before returning to the same pier.
        if (ports.size() == 1u && prev_key == ports[0].key) {
            const std::int64_t dx = sx - ports[0].dock.x;
            const std::int64_t dy = sy - ports[0].dock.y;
            if (dx * dx + dy * dy <= 14 * 14) {
                const std::uint64_t h = det_mix(ship.id.v, tc.tick, 0x7ADAu);
                const std::int32_t ox = (h & 1u) ? 55 : -55;
                const std::int32_t oy = ((h >> 1) & 1u) ? 55 : -55;
                const std::int32_t wx = std::clamp<std::int32_t>(sx + ox, 8, std::max(9, ww - 9));
                const std::int32_t wy = std::clamp<std::int32_t>(sy + oy, 8, std::max(9, wh - 9));
                if (wts.tile_is_water(wx, wy)) {
                    out.push_back(Command{pl.index, make_trader_action_cmd(TraderActionPayload{
                                                        TraderActionPayload::Kind::SetPort, ship.id,
                                                        CityRef{}, 0u})});
                    out.push_back(Command{pl.index, MoveCmd{ship.id, wx * 256 + 128, wy * 256 + 128}});
                    continue;
                }
            }
        }

        // C. Select next port (HE 0 / 0: trade score, anti-ping-pong >> 2,
        //    anti-dogpile exclusion, anti-human-starvation gate).
        auto other_targets = [&](std::uint16_t key) -> bool {
            for (const std::uint16_t rk : reserved_port_keys) {
                if (rk == key) {
                    return true;
                }
            }
            for (std::size_t oi = 0; oi < ships.size(); ++oi) {
                if (oi == si) {
                    continue;
                }
                if (static_cast<std::uint16_t>(ships[oi]->home_counter & 0xFFFFu) == key) {
                    return true;
                }
            }
            return false;
        };

        const PortDock* best_port = nullptr;
        std::int64_t best_score = -1;
        // Pass 0: honor both human-priority and anti-dogpile (other_targets).
        // Pass 1: relax human-priority ONLY while keeping anti-dogpile enforced so two Free
        //         Traders never dogpile the same Kontor back-to-back when other ports exist.
        // Pass 2: final fallback if every port in the world is already targeted.
        for (int pass = 0; pass < 3 && best_port == nullptr; ++pass) {
            const bool enforce_human = (pass == 0);
            const bool enforce_spread = (pass < 2);
            for (std::size_t pi = 0; pi < ports.size(); ++pi) {
                const PortDock& pd = ports[pi];
                if (enforce_human && force_human && !pd.is_human) {
                    continue;
                }
                if (enforce_spread && other_targets(pd.key)) {
                    continue;
                }
                std::int64_t score = 10; // baseline visit score
                if (pd.cptr != nullptr && pd.owner_pl != nullptr) {
                    // S-05: Shared executable trade quote (excludes 0-ton residual demands!)
                    if (!pd.cptr->trade_lists.empty()) {
                        for (const TradeEntry& te : pd.cptr->trade_lists[0]) {
                            const std::uint32_t bp = base_trade_price(tc.types, te.goods, pd.climate);
                            std::uint32_t onboard = 0u;
                            for (const ShipHold& h : ship.holds) {
                                if (h.goods == te.goods) {
                                    onboard += static_cast<std::uint32_t>(h.amount_88 / kTon);
                                }
                            }
                            const std::uint32_t qty = free_trader_buy_quote_tons(
                                *pd.cptr, *pd.owner_pl, onboard, te, bp);
                            if (qty > 0u) {
                                score += static_cast<std::int64_t>(qty) *
                                         static_cast<std::int64_t>(te.price);
                            }
                        }
                    }
                    // Buy match score (port sell list -> relay / aid)
                    if (pd.cptr->trade_lists.size() > 1u) {
                        for (const TradeEntry& te : pd.cptr->trade_lists[1]) {
                            if (te.goods == 0u || te.goods >= pd.cptr->stock.stock.size() ||
                                te.price == 0u) {
                                continue;
                            }
                            const std::uint32_t bp = base_trade_price(tc.types, te.goods, pd.climate);
                            if (static_cast<std::uint64_t>(te.price) * 100u >=
                                static_cast<std::uint64_t>(bp) * 120u) {
                                continue;
                            }
                            const std::uint32_t cur = pd.cptr->stock.stock[te.goods];
                            if (cur > te.amount_88) {
                                const std::uint32_t surplus =
                                    std::min<std::uint32_t>(20u, (cur - te.amount_88) / kTon);
                                score += static_cast<std::int64_t>(surplus) *
                                         static_cast<std::int64_t>(te.price) / 2;
                            }
                        }
                    }
                }
                // Anti-ping-pong: quarter score of previous port (HE 9: sar eax, 2)
                if (pd.key == prev_key && ports.size() > 1u) {
                    score >>= 2;
                }
                // Small deterministic rotation tie-breaker across ports
                score += static_cast<std::int64_t>(
                    ((pi + si + static_cast<std::size_t>(tc.tick / 15000u)) % ports.size() == 0u)
                        ? 5
                        : 0);
                if (score > best_score) {
                    best_score = score;
                    best_port = &pd;
                }
            }
        }
        if (best_port != nullptr) {
            TileXY dest_dock = best_port->dock;
            // U-06 / Review #7: Ignore the arriving ship itself while avoiding berths already
            // claimed by earlier ships in this same AI pass.
            if (best_port->isl != nullptr && best_port->cptr != nullptr &&
                best_port->kontor != nullptr && best_port->kt != nullptr) {
                if (const auto own_dock = find_kontor_water_dock(
                        *best_port->isl, *best_port->cptr, *best_port->kontor, *best_port->kt, wts,
                        tc, ship.pos, true, &sw.figures(), ship.id, &reserved_docks)) {
                    dest_dock = *own_dock;
                }
            }
            const bool dock_collision = std::any_of(
                reserved_docks.begin(), reserved_docks.end(), [&](const TileXY& rd) {
                    return std::max(std::abs(rd.x - dest_dock.x), std::abs(rd.y - dest_dock.y)) < 1;
                });
            if (dock_collision) {
                continue; // Wait for berth to clear rather than dispatching two ships to one tile
            }
            reserved_docks.push_back(dest_dock);
            reserved_port_keys.push_back(best_port->key);
            const std::uint32_t next_hc =
                (static_cast<std::uint32_t>(prev_key) << 16) | best_port->key;
            out.push_back(Command{pl.index, make_trader_action_cmd(TraderActionPayload{
                                                TraderActionPayload::Kind::SetPort, ship.id,
                                                best_port->city, next_hc})});
            out.push_back(Command{
                pl.index,
                MoveCmd{ship.id, dest_dock.x * 256 + 128, dest_dock.y * 256 + 128}});
            emit_trace(trace, tc.tick, pl.index, best_port->city, "venetian_visit", ship.kind,
                       dest_dock.x, dest_dock.y, "trade_circuit");
        }
    }

    // 3. Fleet scaling: HE target_ships(qual_cities) in 1..5 (min 1 once any Kontor exists).
    const std::uint32_t want_ships = std::max<std::uint32_t>(1u, he_target_ships(qual_cities));
    if (ships.size() < want_ships && tc.tick >= 1500u) {
        const std::uint32_t ven_fig =
            tc.types.find_figure_type(kFigMedTrader) != nullptr ? kFigMedTrader : kFigSmallTrader;
        if (const FigureType* vft = tc.types.find_figure_type(ven_fig);
            vft != nullptr && vft->nav.has_value()) {
            const CityRef anchor = ports[0].city;
            out.push_back(Command{pl.index, make_trader_action_cmd(TraderActionPayload{
                                                TraderActionPayload::Kind::SpawnShip, {}, anchor,
                                                ven_fig})});
            emit_trace(trace, tc.tick, pl.index, anchor, "venetian_spawn", ven_fig, 0, 0,
                       "free_trader");
        }
    }
}

} // namespace anno::sim::ai_detail
