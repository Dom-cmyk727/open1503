#include <algorithm>
#include <bit>
#include <map>
#include <set>
#include <utility>

#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/hash.hpp>
#include <anno/sim/house_transition.hpp>
#include <anno/sim/script_runtime.hpp>
namespace anno::sim {
bool city_stands(const City& city, const SimConfig& cfg) {
    const auto list = cfg.layout.roles.market_list;
    if (list >= city.index.lists.size())
        return false;
    const auto& slots = city.index.lists[list].slots;
    return std::any_of(slots.begin(), slots.end(), [](const auto& b) { return b.has_value(); });
}
namespace {
auto compile_runtime(const ScriptRuntime& r, const TypeRegistry& types, const SimConfig& cfg) {
    std::vector<TypeId> ids;
    ids.reserve(types.types().size());
    for (const auto& t : types.types())
        ids.push_back(t.id);
    std::vector<std::string_view> goods;
    for (const auto& g : types.goods_table())
        goods.push_back(g.name);
    std::optional<std::string_view> ns;
    if (r.asset_namespace)
        ns = *r.asset_namespace;
    return compile_script(r.source, {ids, cfg.player_slots, cfg.script_timers, goods, ns},
                          r.limits);
}
struct Host final : ScriptHost {
    std::vector<SimEvent>* output;
    std::uint64_t event_tick;
    std::vector<SimEvent> staged_events;
    bool wave(std::string_view asset_namespace, std::string_view relative, std::uint32_t offset,
              ScriptWork& work) override {
        if (!output)
            return false;
        const auto bytes = asset_namespace.size() + 1 + relative.size();
        for (std::size_t i = 0; i < bytes; ++i)
            if (!work.consume())
                return false;
        std::string asset;
        asset.reserve(bytes);
        asset.append(asset_namespace);
        asset.push_back('/');
        asset.append(relative);
        SimEvent e;
        e.kind = SimEventKind::ScriptWave;
        e.tick = event_tick;
        e.code = 317;
        e.wave = ScriptWave{std::move(asset), offset, WaveAudience::AllLocal};
        staged_events.push_back(std::move(e));
        return true;
    }
    std::span<const std::optional<Island>> islands;
    bool city_killed(IslandId island, CityNo city, bool& result) override {
        // Island::cities is the configured city ring (SimConfig::city_slots at creation).
        // SO-1b safe-domain decision: refuse rather than copy the original invalid read.
        if (island.v >= islands.size() || !islands[island.v] ||
            city.v >= islands[island.v]->cities.size())
            return false;
        const auto& slot = islands[island.v]->cities[city.v];
        result = !slot.has_value() ||
                 (mission && mission->ruins_are_destroyed && !city_stands(*slot, mission->config));
        return true;
    }
    ScriptMission* mission = nullptr;
    std::optional<MissionState> staged_mission;
    std::optional<AiProfileTable> staged_profiles;
    std::vector<ScriptArea> staged_beams, staged_beams_up;
    std::vector<ScriptInstruction> staged_orders;
    bool ends_visit() const override { return !staged_orders.empty(); }
    void clear() {
        staged_events.clear();
        staged.clear();
        staged_money.clear();
        staged_timers.reset();
        staged_mission.reset();
        staged_profiles.reset();
        staged_beams.clear();
        staged_beams_up.clear();
        staged_orders.clear();
    }
    /// The working copy of a player, with the money booked so far in this visit.
    Player* stage(PlayerId owner) {
        auto* player = players.find(owner);
        if (!player)
            return nullptr;
        auto it = staged.find(owner);
        if (it == staged.end()) {
            it = staged.emplace(owner, PlayerChange{*player, *player}).first;
            const auto money = staged_money.find(owner);
            if (money != staged_money.end()) {
                it->second.value.money = money->second.value;
                staged_money.erase(money);
            }
        }
        return &it->second.value;
    }
    bool emit(SimEventKind kind, std::int32_t x = 0, std::int32_t y = 0, std::uint32_t code = 0,
              PlayerId player = {}) {
        SimEvent e;
        e.kind = kind;
        e.tick = event_tick;
        e.x = x;
        e.y = y;
        e.code = code;
        e.player = player;
        staged_events.push_back(std::move(e));
        return true;
    }
    static Relation& relation(Player& player, PlayerId other) {
        auto it = std::lower_bound(player.relations.begin(), player.relations.end(), other,
                                   [](const Relation& r, PlayerId id) { return r.other < id; });
        if (it == player.relations.end() || it->other != other) {
            Relation fresh;
            fresh.other = other;
            it = player.relations.insert(it, fresh);
        }
        return *it;
    }
    /// War and the end of a war hold for both sides, as with the players' own diplomacy.
    bool diplomacy(PlayerId a, PlayerId b, std::int32_t value) {
        if (a == b || !players.find(a) || !players.find(b))
            return false;
        for (const auto& [one, other] : {std::pair{a, b}, std::pair{b, a}}) {
            auto& r = relation(*stage(one), other);
            if (value < 0) {
                r.war = 3; // the level the original's maps store
                r.trade = 0;
                r.milit = 0;
            } else
                r.war = 0;
        }
        return true;
    }
    bool mission_action(const ScriptProgram& p, const ScriptInstruction& i) override {
        if (!mission || !output)
            return false;
        if (i.action == ScriptAction::QuestDraw)
            return emit(SimEventKind::ScriptQuestLog);
        if (i.action == ScriptAction::GotoScreen)
            return emit(SimEventKind::ScriptCamera, std::bit_cast<std::int32_t>(i.index),
                        std::bit_cast<std::int32_t>(i.other), i.value);
        if (i.action == ScriptAction::ShowText || i.action == ScriptAction::PlayVideo) {
            emit(i.action == ScriptAction::ShowText ? SimEventKind::ScriptText
                                                    : SimEventKind::ScriptVideo);
            staged_events.back().wave =
                ScriptWave{p.assets[i.index], i.offset, WaveAudience::AllLocal};
            return true;
        }
        if (i.action == ScriptAction::MapAlert)
            return emit(SimEventKind::ScriptAlert, std::bit_cast<std::int32_t>(i.index),
                        std::bit_cast<std::int32_t>(i.other));
        if (i.action == ScriptAction::BeamUp) {
            staged_beams_up.push_back(p.areas[i.index]);
            return true;
        }
        if (i.action == ScriptAction::FreezeCity) {
            if (!staged_mission)
                staged_mission = mission->state;
            const auto& city = p.city_objects[i.index];
            staged_mission->freeze(city.island.v, city.city.v);
            return true;
        }
        if (i.action == ScriptAction::BeamDown) {
            staged_beams.push_back(p.areas[i.index]);
            return true;
        }
        if (i.action == ScriptAction::GotoUnit) {
            const auto* f = unit(i.index);
            return !f || emit(SimEventKind::ScriptCamera, f->pos.x / 256, f->pos.y / 256, i.value);
        }
        if (i.action == ScriptAction::Tribute) {
            const auto& t = p.tributes[i.index];
            if (t.receiver >= bindings.size() || t.payer >= bindings.size())
                return false;
            if (!staged_mission)
                staged_mission = mission->state;
            staged_mission->demand({bindings[t.receiver].v, bindings[t.payer].v, t.gold, t.goods_a,
                                    t.tons_a, t.goods_b, t.tons_b, 0});
            return true;
        }
        if (i.action >= ScriptAction::ShowUnit && i.action <= ScriptAction::GiveGoods) {
            staged_orders.push_back(i);
            return true;
        }
        if (i.index >= bindings.size())
            return false;
        const auto player = bindings[i.index];
        if (i.action == ScriptAction::Diplomacy)
            return i.other < bindings.size() &&
                   diplomacy(player, bindings[i.other], std::bit_cast<std::int32_t>(i.value));
        if (i.action == ScriptAction::CombatProfile) {
            if (!staged_profiles)
                staged_profiles = mission->profiles;
            auto& rows = staged_profiles->players;
            auto it = std::lower_bound(
                rows.begin(), rows.end(), player.v,
                [](const AiProfileRecord& row, std::uint32_t id) { return row.player < id; });
            if (it == rows.end() || it->player != player.v) {
                AiProfileRecord fresh;
                fresh.player = player.v;
                it = rows.insert(it, fresh);
            }
            it->kampftyp = static_cast<std::uint8_t>(i.value);
            return true;
        }
        if (!staged_mission)
            staged_mission = mission->state;
        auto& state = *staged_mission;
        switch (i.action) {
        case ScriptAction::QuestShow:
            state.show_quest(player.v, p.quest_keys[i.other], i.value != 0);
            return true;
        case ScriptAction::Outcome: state.finish(player.v, i.value != 0); return true;
        case ScriptAction::TradeLogClear:
            if (i.other >= bindings.size())
                return false;
            state.clear_trade(player.v, bindings[i.other].v, i.goods);
            return true;
        case ScriptAction::BuyOffer: state.offer(player.v, i.goods, i.value); return true;
        case ScriptAction::AttackArea: {
            const auto& a = p.areas[i.other];
            state.attack({player.v, a.x0, a.y0, a.x1, a.y1});
            return true;
        }
        default: return false;
        }
    }
    /// Of the player's largest city: the goals ask for "a city with" so many inhabitants.
    std::int64_t inhabitants(PlayerId player, std::uint32_t level, bool together = false) const {
        std::int64_t most = 0, all = 0;
        for (const auto& island : islands) {
            if (!island)
                continue;
            for (const auto& city : island->cities)
                if (city && city->owner == player) {
                    const auto here = residents_at_or_above(
                        mission->config, types, *city, level == kScriptAllLevels ? 0 : level);
                    most = std::max(most, here);
                    all += here;
                }
        }
        return together ? all : most;
    }
    /// The balance the city information shows: sales and trade less upkeep.
    bool makes_profit(PlayerId id) const {
        const auto* player = players.find(id);
        const auto& cfg = mission->config;
        if (!player || cfg.stat_decay_den == 0)
            return false;
        const auto shown = [&](std::uint64_t raw) {
            return static_cast<std::int64_t>(raw / cfg.stat_decay_den * cfg.upkeep_slices +
                                             raw % cfg.stat_decay_den * cfg.upkeep_slices /
                                                 cfg.stat_decay_den);
        };
        std::int64_t net = -static_cast<std::int64_t>(player->upkeep_a) - player->upkeep_b;
        for (const auto& island : islands) {
            if (!island)
                continue;
            for (const auto& city : island->cities)
                if (city && city->owner == id) {
                    const auto& a = city->accounts;
                    net += shown(a.sales) + shown(a.trade_sales) - shown(a.trade_purchases) -
                           static_cast<std::int64_t>(a.civil_cost) -
                           static_cast<std::int64_t>(a.military_cost);
                }
        }
        return net >= 0;
    }
    /// The figure itself or, on board, the ship that carries it.
    const Figure* carrier(const Figure& f) const {
        const auto* at = &f;
        for (int depth = 0; depth < 4 && at->parent.valid(); ++depth) {
            const auto* up = find_figure(*figures, at->parent);
            if (!up)
                break;
            at = up;
        }
        return at;
    }
    static bool inside(const ScriptArea& a, const Figure& f) {
        const auto x = f.pos.x / 256, y = f.pos.y / 256;
        return x >= std::min(a.x0, a.x1) && x < std::max(a.x0, a.x1) &&
               y >= std::min(a.y0, a.y1) && y < std::max(a.y0, a.y1);
    }
    /// Ships and soldiers: of a player, or in an area. The goods of an area are those on the ships
    /// and in the packs of the human players there.
    bool count_figures(const ScriptProgram& p, const ScriptExpr& e, ScriptWork& work,
                       std::int64_t& value) const {
        const bool in_area = e.query >= ScriptQuery::AreaSoldiers;
        if (!figures || (in_area ? e.index >= p.areas.size() : e.mapping >= bindings.size()) ||
            (e.query == ScriptQuery::AreaSoldiers && e.mapping >= bindings.size()))
            return false;
        std::uint64_t count = 0;
        for (const auto& slot : figures->list.slots) {
            if (!slot || slot->expiry_stamp)
                continue;
            if (!work.consume())
                return false;
            const auto& f = *slot;
            const auto* type = types.find_figure_type(f.kind);
            if (!type)
                continue;
            const bool soldier = type->bewohntype >= 97 && type->bewohntype <= 112 &&
                                 f.kind != 717u && f.kind != 718u; // scout and mule
            if (e.query == ScriptQuery::AreaUnits || e.query == ScriptQuery::AreaGoods) {
                const auto* owner = players.find(f.owner);
                if (!owner || (owner->kind != 8u && owner->kind != 11u))
                    continue;
            } else if (f.owner != bindings[e.mapping])
                continue;
            const auto& holder = *carrier(f);
            if (holder.expiry_stamp || (in_area && !inside(p.areas[e.index], holder)))
                continue; // the crew of a lost gun or ship goes with it
            if (e.query == ScriptQuery::ShipCount)
                count += f.nav ? 1u : 0u;
            else if (e.query == ScriptQuery::SoldierCount)
                count += (e.index == kScriptAllLevels ? soldier : f.kind == e.index) ? 1u : 0u;
            else if (e.query == ScriptQuery::AreaSoldiers)
                count += soldier && !f.parent.valid() ? 1u : 0u;
            else if (e.query == ScriptQuery::AreaUnits)
                count += f.kind == e.other ? 1u : 0u;
            else
                for (const auto& hold : f.holds)
                    count += hold.goods == e.goods ? hold.amount_88 : 0u;
        }
        value = static_cast<std::int64_t>(e.query == ScriptQuery::AreaGoods ? count / 256u : count);
        return true;
    }
    bool dead(PlayerId id) const {
        const auto* player = players.find(id);
        if (!player || player->state != PlayerState::Alive)
            return true;
        if (!mission->ruins_are_destroyed || !figures)
            return false;
        for (const auto& island : islands) {
            if (!island)
                continue;
            for (const auto& city : island->cities)
                if (city && city->owner == id &&
                    (city_stands(*city, mission->config) ||
                     (player->kind >= 14u && has_building(*city)))) // a village has no warehouse
                    return false;
        }
        for (const auto& slot : figures->list.slots)
            if (slot && slot->owner == id && slot->nav && !slot->expiry_stamp)
                return false;
        return true;
    }
    static bool has_building(const City& city) {
        for (const auto& list : city.index.lists)
            for (const auto& b : list.slots)
                if (b)
                    return true;
        return false;
    }
    /// Whether the named building stands in a city of the player.
    bool owns(PlayerId player, std::uint32_t index) const {
        if (index >= mission->state.buildings.size() || !mission->state.buildings[index].valid())
            return false;
        const auto id = mission->state.buildings[index];
        const auto island = island_of(id).v;
        if (island >= islands.size() || !islands[island])
            return false;
        const auto it = islands[island]->cache.by_id.find(id);
        const auto* city = it == islands[island]->cache.by_id.end()
                               ? nullptr
                               : islands[island]->city(it->second.city.city);
        return city && city->owner == player;
    }
    /// A named unit that still lives, on the map or hidden.
    const Figure* unit(std::uint32_t index) const {
        if (index >= mission->state.units.size() || !figures)
            return nullptr;
        const auto id = mission->state.units[index];
        const auto* f = find_figure(*figures, id);
        if (f && f->expiry_stamp)
            return nullptr;
        return f ? f : mission->state.hidden_unit(id);
    }
    bool object_query(const ScriptProgram& p, const ScriptExpr& e, std::int64_t& value) {
        const auto& state = mission->state;
        value = 0;
        if (e.query == ScriptQuery::UnitKilled) {
            // What the map never had cannot be lost.
            value = e.index < state.units.size() && state.units[e.index].valid() && !unit(e.index);
        } else if (e.query == ScriptQuery::BuildingKilled) {
            if (e.index < state.buildings.size() && state.buildings[e.index].valid()) {
                const auto id = state.buildings[e.index];
                const auto island = island_of(id).v;
                value = island >= islands.size() || !islands[island] ||
                        !islands[island]->find_building(id);
            }
        } else if (e.query == ScriptQuery::UnitHealth) {
            // A lost unit has no health to compare: neither "less" nor "more" holds.
            const auto* f = unit(e.index);
            const auto* type = f ? types.find_figure_type(f->kind) : nullptr;
            if (!f)
                value = e.compare == ScriptCompare::Less ? std::int64_t{0x7fffffff} : -1;
            else if (f->nav)
                value = f->nav->health.value_or(type && type->nav ? type->nav->max_hp : 0u);
            else
                value = f->hp;
        } else if (e.query == ScriptQuery::CityInhabitants) {
            const auto& object = p.city_objects[e.index];
            bool gone = false;
            if (!city_killed(object.island, object.city, gone))
                return false;
            const auto* city = islands[object.island.v]->city(object.city);
            if (city && !gone)
                value = residents_at_or_above(mission->config, types, *city,
                                              e.other == kScriptAllLevels ? 0 : e.other);
        } else {
            const auto* f = unit(e.other);
            value = f && !f->parent.valid() && !state.hidden_unit(f->id) &&
                    inside(p.areas[e.index], *f);
        }
        return true;
    }
    bool mission_query(const ScriptProgram& p, const ScriptExpr& e, ScriptWork& work,
                       std::int64_t& value) override {
        if (!mission || !work.consume())
            return false;
        if (e.query == ScriptQuery::WareCount) {
            const auto& object = p.city_objects[e.index];
            bool gone = false;
            if (!city_killed(object.island, object.city, gone))
                return false;
            const auto* city = islands[object.island.v]->city(object.city);
            value = !gone && city && e.goods < city->stock.stock.size()
                        ? static_cast<std::int64_t>(city->stock.stock[e.goods] / 256u)
                        : 0;
            return true;
        }
        if (e.query >= ScriptQuery::UnitKilled && e.query <= ScriptQuery::UnitTouch)
            return object_query(p, e, value);
        if (e.query >= ScriptQuery::ShipCount && e.query <= ScriptQuery::AreaGoods)
            return count_figures(p, e, work, value);
        if (e.mapping >= bindings.size())
            return false;
        const auto player = bindings[e.mapping];
        if (e.query == ScriptQuery::InhabitantsTotal)
            value = inhabitants(player, kScriptAllLevels, true);
        else if (e.query == ScriptQuery::Profit)
            value = makes_profit(player) ? 1 : 0;
        else if (e.query == ScriptQuery::AtWar && e.other < bindings.size())
            value = diplomacy_at_war(players, player, bindings[e.other]) ? 1 : 0;
        else if (e.query == ScriptQuery::PlayerGoods) {
            std::uint64_t raw = 0;
            for (const auto& island : islands) {
                if (!island)
                    continue;
                for (const auto& city : island->cities)
                    if (city && city->owner == player && e.goods < city->stock.stock.size())
                        raw += city->stock.stock[e.goods];
            }
            value = static_cast<std::int64_t>(raw / 256u);
        } else if (e.query == ScriptQuery::PaidTribute && e.other < bindings.size())
            value = mission->state.paid_tribute(player, bindings[e.other]) ? 1 : 0;
        else if (e.query == ScriptQuery::BuildingOwner)
            value = owns(player, e.index) ? 1 : 0;
        else if (e.query == ScriptQuery::Inhabitants)
            value = inhabitants(player, e.index);
        else if (e.query == ScriptQuery::PlayerDead)
            value = dead(player) ? 1 : 0;
        else if (e.query == ScriptQuery::Bought && e.other < bindings.size()) {
            const auto& state = staged_mission ? *staged_mission : mission->state;
            value = static_cast<std::int64_t>(std::min<std::uint64_t>(
                state.traded_tons(player.v, bindings[e.other].v, e.goods), 0x7fffffffu));
        } else
            return false;
        return true;
    }
    const FigureRegistry* figures;
    const WorldSettings* settings;
    ScriptQueryStats& stats;
    bool indexed = false;
    std::map<std::int32_t, std::map<std::int32_t, std::vector<const Figure*>>> cells;
    std::set<FigureId> crewed;
    bool touch(const ScriptArea& a, std::uint32_t mapping, bool ship, ScriptWork& work,
               bool& result) override {
        result = false;
        if (!figures || !settings || mapping >= bindings.size())
            return false;
        if (!indexed) {
            for (const auto& slot : figures->list.slots) {
                if (!work.consume())
                    return false;
                ++stats.slots;
                if (!slot)
                    continue;
                const auto& f = *slot;
                if (f.parent.valid() && f.crew_slot) {
                    if (!work.consume())
                        return false;
                    ++stats.crew;
                    crewed.insert(f.parent);
                }
                if (f.parent.valid() || f.expiry_stamp)
                    continue;
                const auto* type = types.find_figure_type(f.kind);
                if (!type || type->bewohntype < 97 || type->bewohntype > 128)
                    continue;
                if (!work.consume())
                    return false;
                ++stats.inserted;
                cells[f.pos.y / 256 / 16][f.pos.x / 256 / 16].push_back(&f);
            }
            indexed = true;
        }
        const auto end = [](std::int32_t hi, std::uint32_t dimension) {
            const auto wrapped = std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(hi) + 15u);
            return std::min<std::int64_t>(wrapped, dimension) / 16;
        };
        const auto x0 = std::max(a.x0, 0) / 16, y0 = std::max(a.y0, 0) / 16;
        const auto x1 = end(a.x1, settings->world_width), y1 = end(a.y1, settings->world_height);
        for (auto row = cells.lower_bound(y0); row != cells.end() && row->first < y1; ++row) {
            if (!work.consume())
                return false;
            ++stats.rows;
            for (auto cell = row->second.lower_bound(x0);
                 cell != row->second.end() && cell->first < x1; ++cell) {
                if (!work.consume())
                    return false;
                ++stats.cells;
                for (const auto* f : cell->second) {
                    if (!work.consume())
                        return false;
                    ++stats.candidates;
                    const auto kind = types.find_figure_type(f->kind)->bewohntype;
                    const auto x = f->pos.x / 256, y = f->pos.y / 256;
                    if (f->owner != bindings[mapping] || (f->state_word & 0x200e) ||
                        (ship ? kind < 113 || kind > 128 : kind < 97 || kind > 112) ||
                        (kind >= 108 && kind <= 112 && !crewed.contains(f->id)) || x < a.x0 ||
                        x >= a.x1 || y < a.y0 || y >= a.y1)
                        continue;
                    result = true;
                    return true;
                }
            }
        }
        return true;
    }
    PlayerTable& players;
    ScriptTimers& timers;
    const TypeRegistry& types;
    const std::vector<PlayerId>& bindings;
    // Targets are checked when staged. A script transaction cannot resize/remove player
    // slots; retain those references rather than repeating a nullable lookup at commit.
    struct PlayerChange {
        Player& target;
        Player value;
    };
    struct MoneyChange {
        Player& target;
        std::int64_t value;
    };
    std::map<PlayerId, PlayerChange> staged;
    std::map<PlayerId, MoneyChange> staged_money;
    std::optional<ScriptTimers> staged_timers;
    Host(PlayerTable& p, ScriptTimers& t, const TypeRegistry& registry,
         const std::vector<PlayerId>& b, const FigureRegistry* f, const WorldSettings* s,
         ScriptQueryStats& q, std::vector<SimEvent>* events, std::uint64_t tick,
         std::span<const std::optional<Island>> city_islands)
        : output(events), event_tick(tick), islands(city_islands), figures(f), settings(s),
          stats(q), players(p), timers(t), types(registry), bindings(b) {}
    bool begin() override {
        clear();
        return true;
    }
    void commit() override {
        if (output)
            for (auto& e : staged_events)
                output->push_back(std::move(e));
        for (auto& [id, change] : staged)
            change.target = std::move(change.value);
        for (const auto& [id, change] : staged_money)
            change.target.money = change.value;
        if (staged_timers)
            timers = std::move(*staged_timers);
        if (staged_mission)
            mission->state = std::move(*staged_mission);
        if (staged_profiles)
            mission->profiles = std::move(*staged_profiles);
        for (auto& area : staged_beams)
            mission->beamed_down.push_back(std::move(area));
        for (auto& area : staged_beams_up)
            mission->beamed_up.push_back(std::move(area));
        if (mission)
            for (const auto& order : staged_orders)
                mission->orders.push_back(order);
        clear();
    }
    void rollback() override { clear(); }
    bool permission(std::uint32_t mapping, TypeId id, std::uint32_t raw, bool all,
                    ScriptWork& work) override {
        if (mapping >= bindings.size())
            return false;
        auto* player = stage(bindings[mapping]);
        if (!player)
            return false;
        return all ? set_all_construction_permissions(*player, player->permissions, types, raw,
                                                      work)
                   : set_construction_permission(*player, player->permissions, types, id, raw);
    }
    bool money(std::uint32_t mapping, std::int32_t delta) override {
        if (mapping >= bindings.size())
            return false;
        const auto owner = bindings[mapping];
        auto* player = players.find(owner);
        if (!player)
            return false;
        if (auto it = staged.find(owner); it != staged.end()) {
            it->second.value.money = add_money_saturating(it->second.value.money, delta);
        } else {
            auto [entry, inserted] =
                staged_money.try_emplace(owner, MoneyChange{*player, player->money});
            (void)inserted;
            entry->second.value = add_money_saturating(entry->second.value, delta);
        }
        return true;
    }
    bool timer(ScriptAction action, std::uint32_t index, std::uint32_t value) override {
        if (index >= timers.counter.size() || index >= timers.active.size())
            return false;
        if (!staged_timers)
            staged_timers = timers;
        if (action == ScriptAction::TimerSet)
            staged_timers->counter[index] = value * 500u;
        else if (action == ScriptAction::TimerStart)
            staged_timers->active[index] = 1;
        else if (action == ScriptAction::TimerStop)
            staged_timers->active[index] = 0;
        else
            return false;
        return true;
    }
    std::uint32_t timer_seconds(std::uint32_t index) const override {
        const auto& current = staged_timers ? *staged_timers : timers;
        return index < current.counter.size() ? current.counter[index] / 500u : 0;
    }
};
} // namespace
formats::Result<ScriptRuntime, std::string>
prepare_script(std::string source, const TypeRegistry& types, const PlayerTable& players,
               const SimConfig& cfg, ScriptLimits limits,
               std::optional<std::string> asset_namespace) {
    ScriptRuntime r;
    r.source = std::move(source);
    r.limits = limits;
    r.asset_namespace = std::move(asset_namespace);
    auto program = compile_runtime(r, types, cfg);
    if (!program)
        return "script offset " + std::to_string(program.error().offset) + ": " +
               program.error().message;
    r.state = make_script_state(program.value());
    for (const auto& m : program.value().mappings) {
        PlayerId id{m.slot};
        if (!players.find(id))
            id = PlayerId{cfg.neutral_player};
        if (!players.find(id))
            return std::string("script mapping has no player or neutral fallback: ") + m.name;
        r.state.bindings.push_back(id);
    }
    r.program = std::make_shared<const ScriptProgram>(std::move(program).value());
    return r;
}
std::uint64_t script_content_digest(const ScriptRuntime& r) {
    StateHasher h;
    const auto text = [&](std::string_view value) {
        h.u64(value.size());
        for (const auto byte : value)
            h.u8(static_cast<std::uint8_t>(byte));
    };
    h.u32(r.policy);
    h.u32(r.limits.source_bytes);
    h.u32(r.limits.nodes);
    h.u32(r.limits.depth);
    h.u32(r.limits.work);
    h.u32(r.limits.asset_bytes);
    text(r.source);
    h.u8(r.asset_namespace ? 1 : 0);
    if (r.asset_namespace)
        text(*r.asset_namespace);
    return h.value();
}
std::string validate_script(const ScriptRuntime& r, const TypeRegistry& types,
                            const PlayerTable& players, const SimConfig& cfg) {
    const auto& s = r.state;
    if (r.policy != kScriptPolicy)
        return "script execution policy differs";
    if (r.limits.source_bytes == 0 || r.limits.source_bytes > 1048576 || r.limits.nodes == 0 ||
        r.limits.nodes > 65536 || r.limits.depth == 0 || r.limits.depth > 128 ||
        r.limits.work == 0 || r.limits.work > 10000000 || r.limits.asset_bytes == 0 ||
        r.limits.asset_bytes > 65536)
        return "invalid script limits";
    for (const auto& p : players.slots)
        if (p) {
            auto problem = validate_permissions(p->permissions, types);
            if (!problem.empty())
                return problem;
        }
    if (s.context == ScriptContext::Missing || s.context == ScriptContext::ExplicitNone) {
        if (r.asset_namespace || !r.source.empty() || r.program || !s.signals.empty() ||
            !s.bindings.empty() || s.cursor || s.last_arg || s.last_work ||
            s.fault != ScriptFault::None || s.fault_offset)
            return "script-free context carries execution state";
        return {};
    }
    if (s.context != ScriptContext::Pending && s.context != ScriptContext::Ready &&
        s.context != ScriptContext::Fault)
        return "unplayable script context";
    if (!r.program || r.program->source != r.source || r.program->policy != r.policy)
        return "script executable identity differs";
    const auto& p = *r.program;
    if (s.signals.size() != p.initial.size() || s.bindings.size() != p.mappings.size() ||
        s.cursor >= std::max<std::size_t>(1, p.branches.size()) || s.last_work > r.limits.work ||
        std::any_of(s.signals.begin(), s.signals.end(), [](auto b) { return b > 1; }))
        return "invalid script continuation";
    for (std::size_t i = 0; i < s.bindings.size(); ++i) {
        const auto id = s.bindings[i];
        if (id.v >= cfg.player_slots || !players.find(id) ||
            (id.v != p.mappings[i].slot && id.v != cfg.neutral_player))
            return "invalid script binding";
    }
    if (s.fault_offset > r.source.size() || (s.fault == ScriptFault::None && s.fault_offset != 0))
        return "invalid script fault location";
    if ((s.context == ScriptContext::Fault) != (s.fault != ScriptFault::None))
        return "invalid script fault state";
    if (s.context == ScriptContext::Pending &&
        (s.cursor || s.signals != p.initial || s.last_work || s.last_arg))
        return "invalid pending script state";
    return {};
}
std::string restore_script(ScriptRuntime& r, const TypeRegistry& types, const PlayerTable& players,
                           const SimConfig& cfg) {
    if (r.policy != kScriptPolicy)
        return "script execution policy differs";
    if (!r.source.empty()) {
        auto p = compile_runtime(r, types, cfg);
        if (!p)
            return "script offset " + std::to_string(p.error().offset) + ": " + p.error().message;
        r.program = std::make_shared<const ScriptProgram>(std::move(p).value());
    } else
        r.program.reset();
    return validate_script(r, types, players, cfg);
}
bool advance_script(ScriptRuntime& r, PlayerTable& players, ScriptTimers& timers,
                    const TypeRegistry& types, std::uint32_t arg, const FigureRegistry* figures,
                    const WorldSettings* settings, std::vector<SimEvent>* output,
                    std::uint64_t event_tick, std::span<const std::optional<Island>> islands,
                    ScriptMission* mission) {
    r.query_stats = {};
    if (!r.program)
        return r.state.context == ScriptContext::Missing ||
               r.state.context == ScriptContext::ExplicitNone;
    Host host(players, timers, types, r.state.bindings, figures, settings, r.query_stats, output,
              event_tick, islands);
    host.mission = mission;
    return visit_script(*r.program, r.state, arg, host);
}
} // namespace anno::sim
