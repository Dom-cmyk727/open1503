// UnloadCmd and LoadCmd (see ship_cargo.hpp).
#include <algorithm>
#include <cstdlib>
#include <cstddef>
#include <cstdint>
#include <string>

#include <anno/sim/building.hpp>
#include <anno/sim/figure_veto.hpp>
#include <anno/sim/island.hpp>
#include <anno/sim/ship_cargo.hpp>
#include <anno/sim/world.hpp>

namespace anno::sim {

namespace {

ApplyResult refuse(Reject r) {
    ApplyResult out;
    out.status = r;
    return out;
}

/// 0 when `p` lies in [lo, lo + length - 1], else the distance to the nearer edge tile.
std::int64_t axis_distance(std::int64_t p, std::int64_t lo, std::int64_t length) {
    const std::int64_t hi = lo + length - 1;
    if (p >= lo && p <= hi) {
        return 0;
    }
    return std::min(p < lo ? lo - p : p - lo, p < hi ? hi - p : p - hi);
}

/// Whether `city_number` owns one of the tiles of the disc outline around the ship tile (tx, ty)
/// (the unload's and the load's test, section 5: 24 reads).
bool city_owns_outline_tile(const Island& island, std::uint32_t city_number, std::int64_t tx,
                            std::int64_t ty, const CargoRules& cargo) {
    const std::vector<std::uint32_t>& half = cargo.dock_half_widths;
    for (std::size_t k = 0; k < half.size(); ++k) {
        const std::int64_t wk = half[k], kk = static_cast<std::int64_t>(k);
        const std::int64_t xs[4] = {tx - wk, tx + wk, tx - wk, tx + wk};
        const std::int64_t ys[4] = {ty - kk, ty - kk, ty + kk, ty + kk};
        for (int i = 0; i < 4; ++i) {
            if (xs[i] < INT32_MIN || xs[i] > INT32_MAX || ys[i] < INT32_MIN || ys[i] > INT32_MAX) {
                continue;
            }
            const Slot idx = island.tile_index(static_cast<std::int32_t>(xs[i]),
                                               static_cast<std::int32_t>(ys[i]));
            if (idx != kNoSlot && island.tiles.owner(idx) == city_number) {
                return true;
            }
        }
    }
    return false;
}

bool foreign_trade_allowed(const World& w, PlayerId ship_owner, PlayerId city_owner) {
    if (ship_owner == city_owner) {
        return true;
    }
    const Player* sp = w.players().find(ship_owner);
    const Player* cp = w.players().find(city_owner);
    if (sp == nullptr || cp == nullptr || sp->state != PlayerState::Alive ||
        cp->state != PlayerState::Alive) {
        return false;
    }
    auto find_rel = [](const Player& p, PlayerId other) -> const Relation* {
        auto it = std::lower_bound(p.relations.begin(), p.relations.end(), other,
                                   [](const Relation& r, PlayerId id) { return r.other < id; });
        return (it != p.relations.end() && it->other == other) ? &*it : nullptr;
    };
    const Relation* rs = find_rel(*sp, city_owner);
    const Relation* rc = find_rel(*cp, ship_owner);
    const bool at_war = (rs != nullptr && rs->war != 0u) || (rc != nullptr && rc->war != 0u) ||
                        (rs == nullptr && rc == nullptr &&
                         (sp->kind == 15u || cp->kind == 15u));
    if (at_war) {
        return false;
    }
    if (cp->kind == 16u || cp->kind == 14u || sp->kind == 16u) {
        return true;
    }
    return (rs != nullptr && rs->trade != 0u) || (rc != nullptr && rc->trade != 0u);
}

const TradeEntry* find_trade_entry(const City& city, std::size_t list_idx, GoodsId goods) {
    if (list_idx >= city.trade_lists.size()) {
        return nullptr;
    }
    for (const TradeEntry& e : city.trade_lists[list_idx]) {
        if (e.goods == goods && e.price > 0u) {
            return &e;
        }
    }
    return nullptr;
}

std::int64_t climate_base_price(const World& w, std::uint32_t climate, GoodsId goods) {
    if (const GoodsInfo* gi = w.types().goods(goods);
        gi != nullptr && gi->prices.has_value() && !gi->prices->climate.empty()) {
        const std::size_t ci = std::min<std::size_t>(climate, gi->prices->climate.size() - 1u);
        if (gi->prices->climate[ci] > 0) {
            return static_cast<std::int64_t>(gi->prices->climate[ci]);
        }
        if (gi->prices->climate[0] > 0) {
            return static_cast<std::int64_t>(gi->prices->climate[0]);
        }
    }
    return 25;
}

void nudge_trade_attitude(Player* partner, PlayerId trader) {
    if (partner == nullptr) {
        return;
    }
    auto it = std::lower_bound(partner->relations.begin(), partner->relations.end(), trader,
                               [](const Relation& r, PlayerId id) { return r.other < id; });
    if (it == partner->relations.end() || it->other != trader) {
        Relation fresh;
        fresh.other = trader;
        it = partner->relations.insert(it, fresh);
    }
    const std::uint32_t def_att = (partner->kind == 16u) ? 65u : (partner->kind == 14u ? 55u : 50u);
    const std::uint32_t cur_att = (it->credit & 0xFFu) != 0u ? ((it->credit & 0xFFu) - 1u) : def_att;
    if (cur_att < 80u) {
        it->credit = static_cast<std::uint16_t>((it->credit & 0xFF00u) |
                                                static_cast<std::uint16_t>(cur_att + 2u));
    }
}

} // namespace

std::uint64_t ShipCargo::amount_88(std::uint32_t tons, std::uint64_t hold_amount_88,
                                   std::uint64_t free_88) {
    return std::min({std::uint64_t{tons} * 256, hold_amount_88, free_88});
}

bool ShipCargo::footprint_in_range(std::int64_t tx, std::int64_t ty, std::int64_t x0,
                                   std::int64_t y0, std::int64_t w, std::int64_t h,
                                   const CargoRules& rules) {
    const std::vector<std::uint32_t>& half = rules.dock_half_widths;
    if (half.empty()) {
        return false;
    }
    const std::int64_t dy = axis_distance(ty, y0, h);
    if (dy >= static_cast<std::int64_t>(half.size())) {
        return false; // dy > radius
    }
    const std::int64_t dx = axis_distance(tx, x0, w);
    return dx <= static_cast<std::int64_t>(half[static_cast<std::size_t>(dy)]);
}

CargoDestination ShipCargo::destination(const World& w, const Figure& ship, BuildingId warehouse,
                                        bool range) {
    const auto bad = [](Reject r) { return CargoDestination{r, {}}; };
    const auto island_id = island_of(warehouse);
    if (!island_id.valid() || island_id.v >= w.islands().size() || !w.islands()[island_id.v])
        return bad(Reject::NoBuildingAtTile);
    const auto& island = *w.islands()[island_id.v];
    const auto* building = island.find_building(warehouse);
    if (building == nullptr)
        return bad(Reject::NoBuildingAtTile);
    const auto* type = w.types().find(building->type);
    const auto& cargo = w.rules().cargo;
    const auto key = island.cache.by_id.find(warehouse);
    if (key == island.cache.by_id.end())
        return bad(Reject::NoBuildingAtTile);
    const auto* city = island.city(key->second.city.city);
    if (city == nullptr)
        return bad(Reject::UnknownCity);
    const auto* city_owner = w.players().find(city->owner);
    // Inland Native Tribes (e.g. Mongols in S01_01_01 / S01_05_01, Indians in S01_09_01) have
    // only prodtype 34 Native Markets and no coastal prodtype 35 Kontor. In enhanced/scenario mode,
    // allow trading with their Native Market from a ship anchored off that island's coast.
    bool inland_native_market = false;
    if ((w.rules().forestry_claim_hygiene || w.extension_rules().scenario_script.extended != 0u) &&
        type != nullptr && type->prodtype == 34u && city_owner != nullptr &&
        city_owner->kind == 14u) {
        bool has_pt35 = false;
        for (const auto& l : city->index.lists) {
            for (const auto& sl : l.slots) {
                if (sl.has_value()) {
                    const auto* sbt = w.types().find(sl->type);
                    if (sbt != nullptr && sbt->prodtype == 35u) {
                        has_pt35 = true;
                        break;
                    }
                }
            }
            if (has_pt35) break;
        }
        inland_native_market = !has_pt35;
    }
    if (type == nullptr || (!inland_native_market &&
                            !std::binary_search(cargo.warehouse_prodtypes.begin(),
                                                cargo.warehouse_prodtypes.end(), type->prodtype)))
        return bad(Reject::NotAWarehouse);
    if (city->owner != ship.owner && !foreign_trade_allowed(w, ship.owner, city->owner))
        return bad(Reject::NotCityOwner);
    if (range) {
        std::int64_t tx = ship.pos.x >> 8, ty = ship.pos.y >> 8;
        // Where many ships dock, one on a trade route ends a few tiles beside its dock: it still
        // counts as being there.
        if (ship.freight.has_value() && ship.freight->phase >= FreightPhase::Wait) {
            const auto& stop = ship.freight->stops[ship.freight->stop_index];
            const std::int64_t dx = stop.dock_x_q8 >> 8, dy = stop.dock_y_q8 >> 8;
            const std::int64_t near = 4;
            if (stop.warehouse == warehouse && std::abs(dx - tx) <= near &&
                std::abs(dy - ty) <= near) {
                tx = dx;
                ty = dy;
            }
        }
        if (inland_native_market) {
            // Ship must be anchored within 6 tiles of any land tile on the native tribe's island.
            const std::int32_t ix0 = island.tiles.x0();
            const std::int32_t iy0 = island.tiles.y0();
            const std::int32_t iw = static_cast<std::int32_t>(island.tiles.width());
            const std::int32_t ih = static_cast<std::int32_t>(island.tiles.height());
            bool near_shore = false;
            if (tx >= ix0 - 6 && tx < ix0 + iw + 6 && ty >= iy0 - 6 && ty < iy0 + ih + 6 &&
                island.terrain) {
                const std::int32_t x_lo = std::max<std::int32_t>(ix0, static_cast<std::int32_t>(tx) - 6);
                const std::int32_t x_hi = std::min<std::int32_t>(ix0 + iw - 1, static_cast<std::int32_t>(tx) + 6);
                const std::int32_t y_lo = std::max<std::int32_t>(iy0, static_cast<std::int32_t>(ty) - 6);
                const std::int32_t y_hi = std::min<std::int32_t>(iy0 + ih - 1, static_cast<std::int32_t>(ty) + 6);
                for (std::int32_t wy = y_lo; wy <= y_hi && !near_shore; ++wy) {
                    const std::size_t row =
                        static_cast<std::size_t>(wy - iy0) * static_cast<std::size_t>(iw);
                    for (std::int32_t wx = x_lo; wx <= x_hi; ++wx) {
                        if (island.terrain->height[row + static_cast<std::size_t>(wx - ix0)] >= 16u) {
                            near_shore = true;
                            break;
                        }
                    }
                }
            }
            if (!near_shore)
                return bad(Reject::OutOfRange);
        } else {
            const auto [fw, fh] = footprint(*type, building->rotation);
            if (!footprint_in_range(tx, ty, building->x, building->y, fw, fh, cargo) ||
                !city_owns_outline_tile(island, city->number.v, tx, ty, cargo))
                return bad(Reject::OutOfRange);
        }
    }
    return {Reject::None, key->second.city};
}

ApplyResult ShipCargo::unload(World& w, const Command& command, const UnloadCmd& cmd,
                              const InAdvance*) {
    const TypeRegistry& types = *w.types_;
    const veto::Rules vrules; // the ship class is the founding command's (BEWOHNTYPE 113)
    // Step 0 (the issuer is a known player) is Commands::apply's. 1: the request.
    if (cmd.tons == 0) {
        return refuse(Reject::BadValue);
    }
    // 2-4: the ship.
    const Figure* ship = find_figure(w.figures_, cmd.ship);
    if (ship == nullptr) {
        return refuse(Reject::UnknownFigure);
    }
    const FigureType* ship_type = types.find_figure_type(ship->kind);
    if (ship_type == nullptr || ship_type->bewohntype != vrules.ship_kind) {
        return refuse(Reject::NotAShip);
    }
    if (ship->owner != command.issuer) {
        return refuse(Reject::NotShipOwner);
    }
    const auto dest = destination(w, *ship, cmd.warehouse, true);
    if (dest.status != Reject::None)
        return refuse(dest.status);
    City* city = w.islands_[dest.city.island.v]->city(dest.city.city);
    // 9: the hold index, below the cargo hold count. With navigation facts that is hold_count_a
    // only (original: valid cargo indices end at a - 1; hold_count_b is not a transfer
    // bound, MAP-CARGO-3 C1); it is also capped by the holds the figure actually carries. A type
    // without navigation facts has no hold count: the established fallback is the carried holds
    // (an adaptation, not an original rule; the load refuses such a type with NoCargoFacts).
    std::size_t hold_limit = ship->holds.size();
    if (ship_type->nav.has_value()) {
        hold_limit = static_cast<std::size_t>(
            std::min<std::uint64_t>(hold_limit, ship_type->nav->hold_count_a));
    }
    if (cmd.hold >= hold_limit) {
        return refuse(Reject::BadIndex);
    }
    // 10-11: the goods.
    if (cmd.goods == 0 || cmd.goods >= city->stock.stock.size()) {
        return refuse(Reject::UnsupportedGoods);
    }
    const ShipHold& hold = ship->holds[cmd.hold];
    if (hold.goods != cmd.goods || hold.amount_88 == 0) {
        return refuse(Reject::HoldGoodsMismatch);
    }
    // 12: room in the store (plus foreign buyer offer cap & solvency check when selling abroad).
    std::uint64_t room = city->stock.free_88(cmd.goods);
    if (room == 0) {
        return refuse(Reject::StockFull);
    }
    std::int64_t foreign_unit_price = 0;
    if (city->owner != ship->owner) {
        const Player* buyer = w.players_.find(city->owner);
        const bool is_native_or_venice = (buyer != nullptr && (buyer->kind == 14u || buyer->kind == 16u));
        const TradeEntry* buy_entry = find_trade_entry(*city, 0u, cmd.goods);
        if (buy_entry != nullptr) {
            const std::uint64_t cur = city->stock.stock[cmd.goods];
            if (cur >= buy_entry->amount_88) {
                return refuse(Reject::StockFull);
            }
            room = std::min(room, static_cast<std::uint64_t>(buy_entry->amount_88) - cur);
            foreign_unit_price = static_cast<std::int64_t>(buy_entry->price);
        } else if (!is_native_or_venice) {
            // Human/AI partners only buy goods explicitly listed on their Buy list (trade_lists[0]).
            return refuse(Reject::StockFull);
        } else {
            foreign_unit_price =
                climate_base_price(w, w.islands_[dest.city.island.v]->climate, cmd.goods);
        }
        // Never allow dumping cargo into another player's Kontor to bankrupt them.
        if (buyer != nullptr && buyer->kind != 16u && !buyer->free_build && foreign_unit_price > 0) {
            if (buyer->money < foreign_unit_price) {
                return refuse(Reject::CannotAfford);
            }
            const std::uint64_t max_affordable_88 =
                static_cast<std::uint64_t>(buyer->money / foreign_unit_price) * 256u;
            room = std::min(room, max_affordable_88);
            if (room < 256u) {
                return refuse(Reject::CannotAfford);
            }
        }
        // Foreign sales settle strictly in whole tons so gold and cargo always match exactly.
        room = (room / 256u) * 256u;
        if (room == 0u) {
            return refuse(Reject::StockFull);
        }
    }
    // The plan: x > 0 because tons, the hold amount and the room are all non-zero.
    const std::uint64_t x = amount_88(cmd.tons, hold.amount_88, room);

    // Allocate result storage before the shared stock commit. Automatic callers
    // can advance their saved cursor immediately after this returns, with no
    // intervening allocation between the goods effect and its canonical cursor.
    ApplyResult out;
    RecordResult rr;
    rr.building = cmd.warehouse;
    rr.transferred_88 = x;
    out.records.push_back(rr);

    // Commit: nothing below can fail. The credit is the exact planned amount (refused otherwise,
    // before the hold is touched), then the hold is debited by exactly that amount.
    if (city->owner != ship->owner) {
        w.extensions_.mission.record_trade(city->owner, ship->owner, cmd.goods, x);
        const std::int64_t total_gold = static_cast<std::int64_t>(x / 256) * foreign_unit_price;
        if (Player* seller = w.players_.find(ship->owner); seller != nullptr) {
            seller->money = add_money_saturating(seller->money, total_gold);
        }
        if (Player* buyer = w.players_.find(city->owner); buyer != nullptr) {
            if (buyer->kind != 16u && !buyer->free_build) {
                buyer->money = add_money_saturating(buyer->money, -total_gold);
            }
            nudge_trade_attitude(buyer, ship->owner);
        }
        if (total_gold > 0) {
            const std::uint64_t ug = static_cast<std::uint64_t>(total_gold);
            const std::uint64_t umax = std::numeric_limits<std::uint64_t>::max();
            if (ug <= umax - city->accounts.trade_purchases) {
                city->accounts.trade_purchases += ug;
            }
        }
        w.extensions_.scenario_script.record_ware_trade(
            city->owner, ship->owner, cmd.goods, static_cast<std::uint32_t>(x));
    }
    if (!city->stock.credit(cmd.goods, x)) {
        return refuse(Reject::AtomicAbort); // unreachable: x <= room
    }
    ShipHold& debited = find_figure(w.figures_, cmd.ship)->holds[cmd.hold];
    debited.amount_88 -= x;
    if (debited.amount_88 == 0) {
        debited.goods = 0; // the emptied-hold normal form
    }
    return out;
}

std::optional<std::size_t> ShipCargo::resolve_hold(const std::vector<ShipHold>& holds,
                                                   std::size_t limit, std::uint32_t capacity_88,
                                                   std::size_t preferred, GoodsId goods) {
    const auto room_of = [capacity_88](const ShipHold& h) -> std::uint64_t {
        return h.amount_88 >= capacity_88 ? 0 : std::uint64_t{capacity_88} - h.amount_88;
    };
    if (preferred < holds.size() && holds[preferred].goods == goods &&
        room_of(holds[preferred]) >= 256) {
        return preferred;
    }
    std::optional<std::size_t> candidate;
    std::uint64_t best = 0;
    for (std::size_t k = 0; k < std::min(limit, holds.size()); ++k) {
        const ShipHold& h = holds[k];
        if (h.goods == 0 && h.amount_88 == 0) {
            if (!candidate.has_value()) {
                candidate = k;
            }
        } else if (h.goods == goods) {
            const std::uint64_t room = room_of(h);
            if (room > 0 && best < room) {
                best = room;
                candidate = k;
            }
        }
    }
    return candidate;
}

ApplyResult ShipCargo::load(World& w, const Command& command, const LoadCmd& cmd,
                            const InAdvance* ctx) {
    return load_impl(w, command, cmd, ctx, std::nullopt);
}

ApplyResult ShipCargo::load_impl(World& w, const Command& command, const LoadCmd& cmd,
                                 const InAdvance*, std::optional<std::size_t> resolved) {
    const TypeRegistry& types = *w.types_;
    const veto::Rules vrules; // the ship class is the founding command's (BEWOHNTYPE 113)
    // Step 0 (the issuer is a known player) is Commands::apply's. 1: the request.
    if (cmd.tons == 0) {
        return refuse(Reject::BadValue);
    }
    // 2-4: the ship.
    const Figure* ship = find_figure(w.figures_, cmd.ship);
    if (ship == nullptr) {
        return refuse(Reject::UnknownFigure);
    }
    const FigureType* ship_type = types.find_figure_type(ship->kind);
    if (ship_type == nullptr || ship_type->bewohntype != vrules.ship_kind) {
        return refuse(Reject::NotAShip);
    }
    if (ship->owner != command.issuer) {
        return refuse(Reject::NotShipOwner);
    }
    const auto dest = destination(w, *ship, cmd.warehouse, true);
    if (dest.status != Reject::None)
        return refuse(dest.status);
    City* city = w.islands_[dest.city.island.v]->city(dest.city.city);
    // 9: the cargo facts. A type without navigation facts has no hold count: refused, not guessed.
    if (!ship_type->nav.has_value()) {
        return refuse(Reject::NoCargoFacts);
    }
    // 10: the preferred hold lies below the cargo hold count (hold_count_a only, not _b).
    const std::size_t limit = static_cast<std::size_t>(
        std::min<std::uint64_t>(ship->holds.size(), ship_type->nav->hold_count_a));
    if (cmd.hold >= limit) {
        return refuse(Reject::BadIndex);
    }
    // 11: the goods.
    if (cmd.goods == 0 || cmd.goods >= city->stock.stock.size()) {
        return refuse(Reject::UnsupportedGoods);
    }
    // 12-14: the plan, from the live hold and store, before any write.
    const std::uint32_t capacity = ship_type->capacity_88;
    const std::optional<std::size_t> chosen =
        resolved ? resolved : resolve_hold(ship->holds, limit, capacity, cmd.hold, cmd.goods);
    if (!chosen.has_value()) {
        return refuse(Reject::HoldsFull);
    }
    if (*chosen >= limit ||
        (ship->holds[*chosen].goods != cmd.goods &&
         !(ship->holds[*chosen].goods == 0 && ship->holds[*chosen].amount_88 == 0)))
        return refuse(Reject::HoldGoodsMismatch);
    const std::uint64_t held = ship->holds[*chosen].amount_88;
    const std::uint64_t room = held >= capacity ? 0 : std::uint64_t{capacity} - held;
    if (room == 0) {
        return refuse(Reject::HoldsFull);
    }
    std::uint64_t available = std::uint64_t{city->stock.stock[cmd.goods]} / 256 * 256;
    std::int64_t foreign_unit_price = 0;
    if (city->owner != ship->owner) {
        const Player* seller = w.players_.find(city->owner);
        const bool is_native_or_venice =
            (seller != nullptr && (seller->kind == 14u || seller->kind == 16u));
        const TradeEntry* sell_entry = find_trade_entry(*city, 1u, cmd.goods);
        if (sell_entry != nullptr) {
            const std::uint64_t cur = city->stock.stock[cmd.goods];
            if (cur <= sell_entry->amount_88) {
                return refuse(Reject::StockShort);
            }
            available = ((cur - sell_entry->amount_88) / 256u) * 256u;
            foreign_unit_price = static_cast<std::int64_t>(sell_entry->price);
        } else if (!is_native_or_venice) {
            // Human/AI partners only sell goods explicitly offered on their Sell list (trade_lists[1]).
            return refuse(Reject::StockShort);
        } else {
            foreign_unit_price =
                climate_base_price(w, w.islands_[dest.city.island.v]->climate, cmd.goods);
        }
    }
    if (available == 0) {
        return refuse(Reject::StockShort);
    }
    const std::uint64_t x = amount_88(cmd.tons, room, available); // > 0: all three are non-zero
    std::int64_t foreign_cost = 0;
    if (city->owner != ship->owner) {
        foreign_cost = static_cast<std::int64_t>(x / 256) * foreign_unit_price;
        const Player* buyer = w.players_.find(ship->owner);
        if (buyer != nullptr && !buyer->free_build && !w.rules_.free_build_cheat &&
            buyer->money < foreign_cost) {
            return refuse(Reject::CannotAfford);
        }
    }

    // Allocate result storage before the shared stock commit. Automatic callers
    // can advance their saved cursor immediately after this returns, with no
    // intervening allocation between the goods effect and its canonical cursor.
    ApplyResult out;
    RecordResult rr;
    rr.building = cmd.warehouse;
    rr.transferred_88 = x;
    out.records.push_back(rr);

    // Commit: nothing below can fail. The debit is the exact planned amount (refused before the
    // hold is touched), then the hold is credited by exactly that amount; held + x <= capacity.
    if (city->owner != ship->owner) {
        w.extensions_.mission.record_trade(ship->owner, city->owner, cmd.goods, x);
    }
    if (city->owner != ship->owner && foreign_cost > 0) {
        if (Player* buyer = w.players_.find(ship->owner);
            buyer != nullptr && !buyer->free_build && !w.rules_.free_build_cheat) {
            buyer->money = add_money_saturating(buyer->money, -foreign_cost);
        }
        if (Player* seller = w.players_.find(city->owner); seller != nullptr) {
            seller->money = add_money_saturating(seller->money, foreign_cost);
            nudge_trade_attitude(seller, ship->owner);
        }
        const std::uint64_t ug = static_cast<std::uint64_t>(foreign_cost);
        const std::uint64_t umax = std::numeric_limits<std::uint64_t>::max();
        if (ug <= umax - city->accounts.trade_sales) {
            city->accounts.trade_sales += ug;
        }
        w.extensions_.scenario_script.record_ware_trade(
            ship->owner, city->owner, cmd.goods, static_cast<std::uint32_t>(x));
    }
    if (!city->stock.debit(cmd.goods, x)) {
        return refuse(Reject::AtomicAbort); // unreachable: x <= floor_T(stock)
    }
    ShipHold& credited = find_figure(w.figures_, cmd.ship)->holds[*chosen];
    credited.goods = cmd.goods;
    credited.amount_88 = held + x;
    return out;
}

} // namespace anno::sim
