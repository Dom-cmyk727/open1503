#include "mission.hpp"

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <utility>

#include <anno/sim/apply.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/building.hpp>
#include <anno/sim/figure.hpp>
#include <anno/sim/route_world.hpp>
#include <anno/sim/ship.hpp>
#include <anno/sim/ship_orders.hpp>
#include <anno/sim/script_runtime.hpp>

namespace anno::sim {
namespace {
constexpr GoodsId kWood = 42, kTools = 41, kFood = 26;
constexpr std::uint32_t kLargeWarship = 1501, kLargeTrader = 1503;
constexpr std::uint32_t kArcher = 701, kSwordsman = 704, kScout = 717, kMule = 718;

/// The water tile nearest to the middle of the area with room for a ship.
std::optional<TileXY> ship_place(const World& w, const ScriptArea& a, bool keep_apart = true) {
    const WorldTileSource tiles(w,
                                ship_route_terrain_options(w.rules().forestry_claim_hygiene));
    const auto width = static_cast<std::int32_t>(w.settings().world_width);
    const auto height = static_cast<std::int32_t>(w.settings().world_height);
    // The far edges are outside the area.
    const std::int32_t x0 = std::clamp(a.x0, 4, width - 5);
    const std::int32_t y0 = std::clamp(a.y0, 4, height - 5);
    const std::int32_t x1 = std::clamp(keep_apart ? a.x1 : a.x1 - 1, 4, width - 5);
    const std::int32_t y1 = std::clamp(keep_apart ? a.y1 : a.y1 - 1, 4, height - 5);
    const auto free = [&](std::int32_t x, std::int32_t y) {
        for (std::int32_t dy = -2; dy <= 2; ++dy)
            for (std::int32_t dx = -2; dx <= 2; ++dx)
                if (!tiles.tile_is_water(x + dx, y + dy))
                    return false;
        for (const auto& f : w.figures().list.slots)
            if (keep_apart && f && f->nav && !f->expiry_stamp &&
                std::max(std::abs(f->pos.x / 256 - x), std::abs(f->pos.y / 256 - y)) <= 3)
                return false;
        return true;
    };
    const std::int32_t mx = x0 + (x1 - x0) / 2, my = y0 + (y1 - y0) / 2;
    std::optional<TileXY> best;
    std::int64_t best_d = 0;
    for (std::int32_t y = y0; y <= y1; ++y) {
        for (std::int32_t x = x0; x <= x1; ++x) {
            const std::int64_t dx = x - mx, dy = y - my, d = dx * dx + dy * dy;
            if ((!best || d < best_d) && free(x, y)) {
                best = TileXY{x, y};
                best_d = d;
            }
        }
    }
    return best;
}
} // namespace

/// BEAMUP takes along the human player's ships in the area with load, cannons and all aboard. They
/// also stay here, for those who play on. Units standing on land are not taken: whether the original
/// does is unknown.
void MissionOps::beam_up(World& w, const ScriptArea& area) {
    auto& carried = w.extensions_.mission.carried;
    carried.clear();
    const auto x0 = std::min(area.x0, area.x1), x1 = std::max(area.x0, area.x1);
    const auto y0 = std::min(area.y0, area.y1), y1 = std::max(area.y0, area.y1);
    std::vector<FigureId> from; // of each entry
    const auto take = [&](const Figure& f, std::uint32_t parent) {
        CarriedUnit c;
        c.kind = f.kind;
        c.health = f.nav ? f.nav->health.value_or(0u) : f.hp;
        c.parent = parent;
        c.crew_slot = f.crew_slot ? *f.crew_slot + 1u : 0u;
        c.goods = f.cargo_goods;
        c.amount_88 = f.cargo_88;
        c.holds = f.holds;
        carried.push_back(std::move(c));
        from.push_back(f.id);
    };
    for (const auto& f : w.figures_.list.slots) {
        const auto* owner = f ? w.players_.find(f->owner) : nullptr;
        const auto x = f ? f->pos.x / 256 : 0, y = f ? f->pos.y / 256 : 0;
        if (owner && (owner->kind == 8u || owner->kind == 11u) && f->nav && !f->expiry_stamp &&
            !f->parent.valid() && x >= x0 && x < x1 && y >= y0 && y < y1)
            take(*f, 0);
    }
    for (std::size_t i = 0; i < from.size(); ++i) {
        const auto aboard = w.figures_.children.find(from[i]);
        if (aboard == w.figures_.children.end())
            continue;
        for (const auto id : aboard->second)
            if (const auto* f = find_figure(w.figures_, id); f && !f->expiry_stamp)
                take(*f, static_cast<std::uint32_t>(i + 1));
    }
    if (carried.size() > kMissionMaxRows)
        carried.clear();
}

/// Puts the carried ships on the water of the area. What this world does not know is left out.
/// False: not one ship arrived.
bool MissionOps::land_carried(World& w, PlayerId owner, const ScriptArea& area) {
    const auto carried = std::exchange(w.extensions_.mission.carried, {});
    const auto now = w.clock_.tick();
    std::vector<FigureId> landed(carried.size());
    bool any = false;
    for (std::size_t i = 0; i < carried.size(); ++i) {
        const auto& c = carried[i];
        const auto* type = w.types_->find_figure_type(c.kind);
        const bool ship = c.parent == 0;
        if (!type || ship != type->nav.has_value() || (!ship && !landed[c.parent - 1].valid()))
            continue;
        Figure f;
        f.kind = c.kind;
        f.owner = owner;
        f.born = static_cast<std::uint32_t>(now);
        f.stamp = static_cast<std::uint16_t>(now);
        if (w.types_->goods(c.goods)) {
            f.cargo_goods = c.goods;
            f.cargo_88 = c.amount_88;
        }
        for (const auto& hold : c.holds)
            f.holds.push_back(hold.amount_88 > 0 && w.types_->goods(hold.goods) ? hold : ShipHold{});
        if (ship) {
            auto place = ship_place(w, area);
            if (!place)
                place = ship_place(w, area, false);
            if (!place)
                continue;
            f.pos = FixedPos{place->x * 256 + 128, place->y * 256 + 128};
            f.holds.resize(type->nav->hold_count_a);
            for (auto& hold : f.holds)
                hold.amount_88 = std::min<std::uint64_t>(hold.amount_88, type->capacity_88);
            f.cargo_goods = 0;
            f.cargo_88 = std::min(c.amount_88, ship_max_cannons(*w.types_, c.kind));
            const auto full = type->nav->max_hp > 0 ? type->nav->max_hp : 100u;
            f.nav = make_nav_motion(f.pos, f.stamp);
            f.nav->health = std::clamp(c.health, 1u, full);
        } else {
            const auto& parent = *find_figure(w.figures_, landed[c.parent - 1]);
            f.pos = parent.pos;
            f.parent = parent.id;
            if (c.crew_slot > 0)
                f.crew_slot = c.crew_slot - 1u;
            f.hp = std::clamp(c.health, 1u, std::max(land_unit_max_hp(c.kind, nullptr), 1u));
        }
        f.id = FigureId{w.ids_.next_figure++};
        const auto id = f.id;
        if (add_figure(w.figures_, std::move(f), w.config_, w.rules_) == kNoSlot)
            continue;
        landed[i] = id;
        any = any || ship;
    }
    return any;
}

/// BEAMDOWN lands what BEAMUP took along at the end of the mission before. A mission started on its
/// own has nothing to land, so its human player gets what mission 1 asks for before it can be won:
/// 4 archers, 4 swordsmen, 50 t wood, 100 t tools and 50 t food.
void MissionOps::beam_down(World& w, const ScriptArea& area) {
    const Player* human = nullptr;
    for (const auto& p : w.players_.slots)
        if (p && (p->kind == 8u || p->kind == 11u)) {
            human = &*p;
            break;
        }
    if (human && !w.extensions_.mission.carried.empty() && land_carried(w, human->index, area))
        return;
    const auto place = ship_place(w, area);
    std::uint32_t kind = kLargeWarship; // the one ship with crew room for all of them
    const auto* type = w.types_->find_figure_type(kind);
    if (!type || !type->nav)
        type = w.types_->find_figure_type(kind = kLargeTrader);
    if (!human || !place || !type || !type->nav)
        return;
    const auto stamp = static_cast<std::uint16_t>(w.clock_.tick());
    const auto figure = [&](std::uint32_t figure_kind) {
        Figure f;
        f.id = FigureId{w.ids_.next_figure++};
        f.kind = figure_kind;
        f.owner = human->index;
        f.pos = FixedPos{place->x * 256 + 128, place->y * 256 + 128};
        f.born = static_cast<std::uint32_t>(w.clock_.tick());
        f.stamp = stamp;
        return f;
    };
    Figure ship = figure(kind);
    const auto ship_id = ship.id;
    ship.holds.resize(type->nav->hold_count_a);
    std::size_t hold = 0;
    for (auto [goods, tons] : {std::pair{kWood, 50u}, std::pair{kTools, 100u}, std::pair{kFood, 50u}})
        while (tons > 0 && hold < ship.holds.size() && w.types_->goods(goods)) {
            const auto part = std::min(tons, std::max(type->capacity_88 / 256u, 1u));
            ship.holds[hold++] = ShipHold{goods, part * 256u};
            tons -= part;
        }
    ship.cargo_88 = std::min<std::uint32_t>(2u, ship_max_cannons(*w.types_, kind));
    ship.nav = make_nav_motion(ship.pos, stamp);
    ship.nav->health = type->nav->max_hp > 0 ? type->nav->max_hp : 100u;
    if (add_figure(w.figures_, std::move(ship), w.config_, w.rules_) == kNoSlot)
        return;
    std::uint32_t slot = 0;
    const auto board = [&](std::uint32_t crew, FigureId parent, bool in_slot) -> FigureId {
        if (!w.types_->find_figure_type(crew) || (in_slot && slot >= type->nav->hold_count_b))
            return {};
        Figure f = figure(crew);
        const auto id = f.id;
        f.parent = parent;
        if (in_slot)
            f.crew_slot = slot++;
        f.hp = land_unit_max_hp(crew, nullptr);
        return add_figure(w.figures_, std::move(f), w.config_, w.rules_) == kNoSlot ? FigureId{}
                                                                                    : id;
    };
    if (const auto scout = board(kScout, ship_id, true); scout.valid())
        board(kMule, scout, false);
    for (int i = 0; i < 4; ++i) {
        board(kArcher, ship_id, true);
        board(kSwordsman, ship_id, true);
    }
}

void MissionOps::find_objects(World& w) {
    const auto& program = *w.script_.program;
    auto& state = w.extensions_.mission;
    for (const auto& object : program.unit_objects) {
        const auto& slots = w.figures_.list.slots;
        const bool there = object.number < slots.size() && slots[object.number];
        state.units.push_back(there ? slots[object.number]->id : FigureId{});
    }
    for (const auto& e : program.expressions)
        if (e.kind == ScriptExpr::Kind::Leaf && e.query == ScriptQuery::UnitHealth &&
            e.compare == ScriptCompare::Less && e.value > 0 && state.units[e.index].valid())
            state.watches.push_back({state.units[e.index], static_cast<std::uint32_t>(e.value)});
    for (const auto& object : program.building_objects) {
        // The place is a tile of the building; a few maps name one just beside it.
        const auto* type = w.types_->find(object.type);
        BuildingId best{};
        std::int32_t best_d = 4;
        for (const auto& island : w.islands_) {
            if (!island || !type)
                continue;
            for (const auto& city : island->cities) {
                if (!city)
                    continue;
                for (const auto& list : city->index.lists) {
                    for (const auto& b : list.slots) {
                        if (!b || b->type != object.type)
                            continue;
                        const auto [bw, bh] = footprint(*type, b->rotation);
                        const auto beside = [](std::int32_t at, std::int32_t from,
                                               std::uint32_t size) {
                            return std::max({from - at, 0,
                                             at - (from + static_cast<std::int32_t>(size) - 1)});
                        };
                        const auto d =
                            std::max(beside(object.x, b->x, bw), beside(object.y, b->y, bh));
                        if (d < best_d) {
                            best = b->id;
                            best_d = d;
                        }
                    }
                }
            }
        }
        state.buildings.push_back(best);
    }
    for (const auto& e : program.expressions)
        if (e.kind == ScriptExpr::Kind::Leaf && e.query == ScriptQuery::BuildingOwner &&
            state.buildings[e.index].valid() && !state.spares(state.buildings[e.index]))
            state.spared.push_back(state.buildings[e.index]);
}

/// A hidden unit is taken off the map with everything aboard: nobody sees, hits or orders it.
void MissionOps::show_unit(World& w, FigureId unit, bool visible) {
    auto& hidden = w.extensions_.mission.hidden;
    if (visible) {
        const auto first = std::find_if(hidden.begin(), hidden.end(),
                                        [&](const Figure& f) { return f.id == unit; });
        if (first == hidden.end())
            return;
        std::vector<FigureId> group{unit};
        for (auto it = first; it != hidden.end();) {
            const bool member = it->id == unit ||
                                std::find(group.begin(), group.end(), it->parent) != group.end();
            if (!member) {
                ++it;
                continue;
            }
            group.push_back(it->id);
            Figure f = std::move(*it);
            it = hidden.erase(it);
            f.stamp = static_cast<std::uint16_t>(w.clock_.tick());
            if (f.nav)
                f.nav = [&] {
                    auto nav = make_nav_motion(f.pos, f.stamp);
                    nav.health = f.nav->health;
                    return nav;
                }();
            static_cast<void>(add_figure(w.figures_, std::move(f), w.config_, w.rules_));
        }
        return;
    }
    const auto* root = find_figure(w.figures_, unit);
    if (!root || root->expiry_stamp || root->parent.valid() || root->home.valid())
        return;
    if (root->nav && root->nav->ticket)
        note_ticket(w.figures_, root->nav->ticket, std::nullopt);
    std::vector<FigureId> group{unit};
    for (std::size_t i = 0; i < group.size(); ++i)
        for (const auto& f : w.figures_.list.slots)
            if (f && f->parent == group[i])
                group.push_back(f->id);
    for (const auto id : group) {
        auto* f = find_figure(w.figures_, id);
        if (f->nav) {
            f->nav->ticket.reset();
            f->nav->order.reset();
        }
        f->freight.reset();
        if (auto taken = remove_figure(w.figures_, id))
            hidden.push_back(std::move(*taken));
    }
}

void MissionOps::move_unit(World& w, FigureId unit, const ScriptArea& area) {
    const auto* f = find_figure(w.figures_, unit);
    if (!f || f->expiry_stamp || f->parent.valid())
        return;
    const auto owner = f->owner;
    if (!f->nav) {
        static_cast<void>(Commands::apply(
            w,
            Command{owner, make_move_land_unit_cmd({unit, area.x0 + (area.x1 - area.x0) / 2,
                                                    area.y0 + (area.y1 - area.y0) / 2})},
            nullptr));
        return;
    }
    const auto* player = w.players_.find(owner);
    auto& moves = w.extensions_.mission.moves;
    std::erase_if(moves, [&](const MissionMove& m) { return m.ship == unit; });
    if (player && (player->kind == 8u || player->kind == 11u)) {
        if (const auto to = ship_place(w, area, false))
            static_cast<void>(ShipOrders::move(
                w, Command{owner, {}}, MoveCmd{unit, to->x * 256 + 128, to->y * 256 + 128},
                nullptr));
        return;
    }
    // The old order goes first, so that the ship turns to the new place at once.
    static_cast<void>(ShipOrders::stop_route(w, Command{owner, {}}, StopCmd{unit}, nullptr));
    moves.push_back({unit, area.x0, area.y0, area.x1, area.y1, 0});
}

void MissionOps::keep_moves(World& w) {
    for (auto& m : w.extensions_.mission.moves) {
        const auto* f = find_figure(w.figures_, m.ship);
        if (!f || f->expiry_stamp || !f->nav || f->nav->order || w.clock_.tick() < m.retry)
            continue;
        const auto x = f->pos.x / 256, y = f->pos.y / 256;
        if (x >= m.x0 && x < m.x1 && y >= m.y0 && y < m.y1)
            continue;
        m.retry = w.clock_.tick() + 2500u; // 5 s
        ScriptArea area;
        area.x0 = m.x0;
        area.y0 = m.y0;
        area.x1 = m.x1;
        area.y1 = m.y1;
        if (const auto to = ship_place(w, area, false))
            static_cast<void>(ShipOrders::move(
                w, Command{f->owner, {}}, MoveCmd{m.ship, to->x * 256 + 128, to->y * 256 + 128},
                nullptr));
    }
}

void MissionOps::assign_unit(World& w, FigureId unit, PlayerId owner) {
    auto& mission = w.extensions_.mission;
    std::erase_if(mission.moves, [&](const MissionMove& m) { return m.ship == unit; });
    std::vector<FigureId> group{unit};
    for (std::size_t i = 0; i < group.size(); ++i) {
        for (const auto& f : w.figures_.list.slots)
            if (f && f->parent == group[i])
                group.push_back(f->id);
        for (const auto& f : mission.hidden)
            if (f.parent == group[i])
                group.push_back(f.id);
    }
    for (const auto id : group) {
        if (auto* f = find_figure(w.figures_, id)) {
            const auto before = capture_figure_index_key(*f);
            f->owner = owner;
            f->freight.reset();
            sync_figure_index(w.figures_, *f, before);
        }
        for (auto& f : mission.hidden)
            if (f.id == id)
                f.owner = owner;
    }
}

void MissionOps::carry_out(World& w, const ScriptInstruction& order) {
    const auto& program = *w.script_.program;
    if (order.action == ScriptAction::GiveGoods) {
        const auto& object = program.city_objects[order.index];
        if (object.island.v >= w.islands_.size() || !w.islands_[object.island.v])
            return;
        auto* city = w.islands_[object.island.v]->city(object.city);
        if (!city || order.goods >= city->stock.stock.size())
            return;
        auto& stock = city->stock.stock[order.goods];
        const auto change = std::int64_t{std::bit_cast<std::int32_t>(order.value)} * 256;
        const auto most = std::max<std::int64_t>(stock, city->stock.capacity);
        stock = static_cast<std::uint32_t>(
            std::clamp<std::int64_t>(std::int64_t{stock} + change, 0, most));
        return;
    }
    const auto& units = w.extensions_.mission.units;
    if (order.index >= units.size() || !units[order.index].valid())
        return;
    const auto unit = units[order.index];
    if (order.action == ScriptAction::ShowUnit)
        show_unit(w, unit, order.value != 0u);
    else if (order.action == ScriptAction::MoveUnit)
        move_unit(w, unit, program.areas[order.other]);
    else if (order.action == ScriptAction::AssignUnit)
        assign_unit(w, unit, w.script_.state.bindings[order.other]);
}

/// Keeps the goods the script ordered on the buy lists of the player's cities.
void MissionOps::keep_offers(World& w) {
    for (const auto& offer : w.extensions_.mission.offers) {
        for (auto& island : w.islands_) {
            if (!island)
                continue;
            for (auto& city : island->cities) {
                if (!city || city->owner.v != offer.player || city->trade_lists.empty())
                    continue;
                auto& list = city->trade_lists[0];
                const auto listed = std::find_if(list.begin(), list.end(), [&](const auto& e) {
                    return e.goods == offer.goods;
                });
                if (listed != list.end() && listed->price > 0 &&
                    listed->amount_88 >= offer.tons * 256u)
                    continue;
                std::uint32_t price = 25;
                if (const auto* info = w.types_->goods(offer.goods);
                    info && info->prices && !info->prices->climate.empty())
                    price = static_cast<std::uint32_t>(std::max<std::int64_t>(
                        1, info->prices->climate[std::min<std::size_t>(
                               island->climate, info->prices->climate.size() - 1)]));
                const TradeEntry entry{offer.goods, offer.tons * 256u, price};
                const auto unused = std::find_if(list.begin(), list.end(),
                                                 [](const auto& e) { return e.goods == 0; });
                if (listed != list.end())
                    *listed = entry;
                else if (unused != list.end())
                    *unused = entry;
                else
                    list.push_back(entry);
            }
        }
    }
}

void MissionOps::take_over(World& w, const ScenarioScriptState& before,
                           std::vector<SimEvent>& events) {
    const auto& now = w.extensions_.scenario_script;
    auto& mission = w.extensions_.mission;
    const auto emit = [&](SimEventKind kind, std::int32_t x = 0, std::int32_t y = 0,
                          std::uint32_t code = 0) {
        SimEvent e;
        e.kind = kind;
        e.tick = w.clock_.tick();
        e.x = x;
        e.y = y;
        e.code = code;
        events.push_back(std::move(e));
    };
    if (now.quests != before.quests)
        for (const auto& q : now.quests)
            if (!q.key.empty())
                mission.show_quest(q.player.v, q.key, q.visible != 0u);
    if (now.tributes != before.tributes)
        for (const auto& t : now.tributes)
            if (std::find(before.tributes.begin(), before.tributes.end(), t) ==
                before.tributes.end())
                mission.demand({t.demander.v, t.payer.v, t.gold, t.good1, t.tons1, t.good2, t.tons2,
                                t.paid});
    if (now.goto_seq != before.goto_seq)
        emit(SimEventKind::ScriptCamera, now.goto_x, now.goto_y, now.goto_zoom);
    if (now.alert_seq != before.alert_seq)
        emit(SimEventKind::ScriptAlert, now.alert_x, now.alert_y);
    if (now.quest_draw_seq != before.quest_draw_seq)
        emit(SimEventKind::ScriptQuestLog);
}

bool MissionOps::run_script(World& w, std::uint32_t arg, std::vector<SimEvent>& events) {
    if (w.extensions_.scenario_script.extended != 0u) {
        auto& state = w.extensions_.scenario_script;
        // The player pays a tribute through the mission state.
        for (auto& t : state.tributes)
            if (t.paid == 0u && w.extensions_.mission.paid_tribute(t.payer, t.demander))
                t.paid = 1u;
        const auto before = state;
        std::vector<Command> commands;
        std::vector<std::pair<PlayerId, bool>> outcomes;
        ScriptWorldContext world{&w.figures_, &w.islands_, &state, &w.extensions_.ai_profiles,
                                 &w.extensions_.fires, &w.config_, &w.rules_, &w.ids_, &commands,
                                 &outcomes};
        if (!advance_script(w.script_, w.players_, w.timers_, *w.types_, arg, &w.figures_,
                            &w.settings_, &events, w.clock_.tick(), w.islands_, nullptr, &world))
            return false;
        for (const auto& command : commands)
            static_cast<void>(Commands::apply(w, command, nullptr));
        for (const auto& [player, won] : outcomes)
            w.extensions_.mission.finish(player.v, won);
        if (!(state == before))
            take_over(w, before, events);
        return true;
    }
    ScriptMission mission{w.extensions_.mission, w.extensions_.ai_profiles, w.config_,
                          w.rules_.forestry_claim_hygiene, {}, {}};
    if (w.script_.program && w.script_.state.context == ScriptContext::Pending &&
        w.extensions_.mission.units.empty() && w.extensions_.mission.buildings.empty())
        find_objects(w);
    if (!advance_script(w.script_, w.players_, w.timers_, *w.types_, arg, &w.figures_,
                        &w.settings_, &events, w.clock_.tick(), w.islands_, &mission))
        return false;
    for (const auto& area : mission.beamed_down)
        beam_down(w, area);
    for (const auto& area : mission.beamed_up)
        beam_up(w, area);
    for (const auto& order : mission.orders)
        carry_out(w, order);
    if (!w.extensions_.mission.moves.empty())
        keep_moves(w);
    if (!w.extensions_.mission.offers.empty())
        keep_offers(w);
    return true;
}
} // namespace anno::sim
