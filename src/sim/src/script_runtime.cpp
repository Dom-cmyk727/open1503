#include <algorithm>
#include <bit>
#include <limits>
#include <map>
#include <set>
#include <utility>

#include <anno/sim/building.hpp>
#include <anno/sim/create.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/hash.hpp>
#include <anno/sim/house_transition.hpp>
#include <anno/sim/script_runtime.hpp>
#include <anno/sim/ship.hpp>
namespace anno::sim {
bool city_stands(const City& city, const SimConfig& cfg) {
    const auto list = cfg.layout.roles.market_list;
    if (list >= city.index.lists.size())
        return false;
    const auto& slots = city.index.lists[list].slots;
    return std::any_of(slots.begin(), slots.end(), [](const auto& b) { return b.has_value(); });
}
namespace {

std::uint32_t parse_u32_digits(std::string_view s, std::uint32_t fallback = 0u) {
    if (s.empty()) {
        return fallback;
    }
    std::uint64_t val = 0;
    for (char c : s) {
        if (c < '0' || c > '9') {
            return fallback;
        }
        val = val * 10u + static_cast<std::uint64_t>(c - '0');
        if (val > 0xFFFFFFFFULL) {
            return 0xFFFFFFFFU;
        }
    }
    return static_cast<std::uint32_t>(val);
}

std::string upper_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return out;
}

auto compile_runtime(const ScriptRuntime& r, const TypeRegistry& types, const SimConfig& cfg,
                     bool extended) {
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
    return compile_script(r.source, {ids, cfg.player_slots, cfg.script_timers, goods, ns, extended},
                          r.limits);
}

GoodsId resolve_script_goods(const TypeRegistry& types, std::string_view name_raw) {
    const std::string name = upper_ascii(name_raw);
    if (name.empty() || name == "CLEAR" || name == "UNUSED") {
        return 0u;
    }
    const auto table = types.goods_table();
    for (std::size_t i = 1; i < table.size(); ++i) {
        if (upper_ascii(table[i].name) == name) {
            return static_cast<GoodsId>(i);
        }
    }
    // Common Anno 1503 script aliases / German ware names when registry uses slightly different labels.
    if (name == "EISENERZ") return 1u;
    if (name == "GOLD") return 2u;
    if (name == "SALZSTEIN") return 3u;
    if (name == "ZUCKER") return 10u;
    if (name == "EISEN") return 15u;
    if (name == "SEILE") return 19u;
    if (name == "NAHRUNG") return 26u;
    if (name == "SALZ") return 28u;
    if (name == "TABAKWAREN") return 30u;
    if (name == "GEWUERZE") return 31u;
    if (name == "HEILKRAEUTER") return 32u;
    if (name == "STOFFE" || name == "FLACHS") return 33u;
    if (name == "SCHMUCK") return 37u;
    if (name == "PELZE") return 38u;
    if (name == "WERKZEUG") return 41u;
    if (name == "HOLZ") return 42u;
    if (name == "ZIEGEL" || name == "STEIN") return 43u;
    if (name == "MAMOR" || name == "MARMOR") return 44u;
    if (name == "SCHWERT" || name == "SCHWERTER") return 46u;
    if (name == "RUESTUNG") return 50u;
    return 0u;
}

bool unit_matches_class(const TypeRegistry& types, const Figure& f, std::string_view cls_raw) {
    const auto* ft = types.find_figure_type(f.kind);
    if (!ft) {
        return false;
    }
    const std::string cls = upper_ascii(cls_raw);
    const bool is_land_mil = (ft->bewohntype >= 97u && ft->bewohntype <= 112u);
    if (cls.empty() || cls == "ALL") {
        return is_land_mil;
    }
    if (cls == "PIONIER") {
        return ft->bewohntype == 97u || f.kind == 717u || f.kind == 1500u;
    }
    if (cls == "BOGENSCHUETZE" || cls == "BOGEN") {
        return f.kind == 701u || ft->bewohntype == 100u;
    }
    if (cls == "SCHWERTKAEMPFER") {
        return f.kind == 704u || ft->bewohntype == 99u;
    }
    if (cls == "LANZENTRAEGER_LEICHT" || cls == "LANZENTRAEGER_SCHWER") {
        return f.kind == 700u || f.kind == 702u || ft->bewohntype == 102u;
    }
    if (cls == "ARMBRUST") {
        return f.kind == 709u;
    }
    if (cls == "MUSKETEN" || cls == "MUSKTIER") {
        return f.kind == 703u || f.kind == 708u;
    }
    if (cls == "REITER") {
        return f.kind == 705u || f.kind == 707u;
    }
    if (cls == "KATAPULT") {
        return f.kind == 706u;
    }
    if (cls == "KANONEN") {
        return f.kind == 710u;
    }
    if (cls == "MOERSER") {
        return f.kind == 711u;
    }
    if (cls == "BEDIENER") {
        return f.kind == 713u || ft->bewohntype == 107u;
    }
    if (cls == "MEDICUS") {
        return f.kind == 716u || ft->bewohntype == 106u;
    }
    return is_land_mil;
}

std::optional<std::uint32_t> inhabitant_tier_filter(std::string_view level_raw) {
    const std::string lv = upper_ascii(level_raw);
    if (lv.empty() || lv == "ALL") {
        return std::nullopt;
    }
    if (lv == "PIONIER" || lv == "PIONIERE") return 0u;
    if (lv == "SIEDLER") return 1u;
    if (lv == "BUERGER") return 2u;
    if (lv == "KAUFLEUTE") return 3u;
    if (lv == "ADEL" || lv == "ARISTOKRATEN") return 4u;
    return std::nullopt;
}

std::int32_t count_city_inhabitants(const City& city, const TypeRegistry& types,
                                    const SimConfig* cfg, std::optional<std::uint32_t> tier) {
    std::int32_t total = 0;
    for (const auto& list : city.index.lists) {
        for (const auto& slot : list.slots) {
            if (!slot) {
                continue;
            }
            const auto* house = std::get_if<House>(&slot->payload);
            if (!house) {
                continue;
            }
            if (tier.has_value() && cfg != nullptr) {
                const auto* bt = types.find(slot->type);
                const auto g = bt ? house_group(*cfg, bt->prodtype) : std::nullopt;
                if (!g || *g < *tier) {
                    continue;
                }
            }
            if (house->residents_64 > 0) {
                total += house->residents_64 >> 6;
            }
        }
    }
    return total;
}

struct NormalizedRect {
    std::int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    [[nodiscard]] bool contains(std::int32_t x, std::int32_t y) const {
        return x >= x0 && x <= x1 && y >= y0 && y <= y1;
    }
    [[nodiscard]] std::int32_t cx() const { return (x0 + x1) / 2; }
    [[nodiscard]] std::int32_t cy() const { return (y0 + y1) / 2; }
};

NormalizedRect normalize_area(const ScriptArea& a) {
    return {std::min(a.x0, a.x1), std::min(a.y0, a.y1), std::max(a.x0, a.x1),
            std::max(a.y0, a.y1)};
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
        staged_scenario.reset();
        staged_cmds.clear();
        staged_outcomes.clear();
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
    ScriptWorldContext* ext;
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
    std::optional<ScenarioScriptState> staged_scenario;
    std::vector<Command> staged_cmds;
    std::vector<std::pair<PlayerId, bool>> staged_outcomes;

    Host(PlayerTable& p, ScriptTimers& t, const TypeRegistry& registry,
         const std::vector<PlayerId>& b, const FigureRegistry* f, const WorldSettings* s,
         ScriptQueryStats& q, std::vector<SimEvent>* events, std::uint64_t tick,
         std::span<const std::optional<Island>> city_islands, ScriptWorldContext* ext_ctx)
        : output(events), event_tick(tick), islands(city_islands), figures(f), settings(s),
          stats(q), ext(ext_ctx), players(p), timers(t), types(registry), bindings(b) {}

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
        if (staged_scenario && ext && ext->scenario_state)
            *ext->scenario_state = std::move(*staged_scenario);
        if (ext && ext->outcomes)
            ext->outcomes->insert(ext->outcomes->end(), staged_outcomes.begin(),
                                  staged_outcomes.end());
        if (ext && ext->pending_commands) {
            for (auto& c : staged_cmds) {
                ext->pending_commands->push_back(std::move(c));
            }
        }
        clear();
    }
    void rollback() override { clear(); }

    Player* stage_player(PlayerId id) { return stage(id); }

    const Player* read_player(PlayerId id) const {
        if (auto it = staged.find(id); it != staged.end()) {
            return &it->second.value;
        }
        return players.find(id);
    }

    ScenarioScriptState* stage_scenario() {
        if (!ext || !ext->scenario_state)
            return nullptr;
        if (!staged_scenario)
            staged_scenario = *ext->scenario_state;
        return &*staged_scenario;
    }

    const ScenarioScriptState* read_scenario() const {
        if (staged_scenario)
            return &*staged_scenario;
        return ext ? ext->scenario_state : nullptr;
    }

    std::optional<PlayerId> lookup_player(const ScriptProgram& prog, std::string_view raw) const {
        std::string key = upper_ascii(raw);
        if (const auto at = key.find('@'); at != std::string::npos) {
            key.resize(at);
        }
        for (std::size_t i = 0; i < prog.mappings.size() && i < bindings.size(); ++i) {
            if (upper_ascii(prog.mappings[i].name) == key) {
                return bindings[i];
            }
        }
        return std::nullopt;
    }

    const ScriptArea* lookup_area(const ScriptProgram& prog, std::string_view raw) const {
        const std::string key = upper_ascii(raw);
        for (const auto& a : prog.areas) {
            if (upper_ascii(a.name) == key) {
                return &a;
            }
        }
        return nullptr;
    }

    const ScriptCityObject* lookup_city_obj(const ScriptProgram& prog, std::string_view raw) const {
        const std::string key = upper_ascii(raw);
        for (const auto& o : prog.city_objects) {
            if (upper_ascii(o.name) == key) {
                return &o;
            }
        }
        return nullptr;
    }

    const ScriptUnitObject* lookup_fig_obj(const ScriptProgram& prog,
                                             std::string_view raw) const {
        const std::string key = upper_ascii(raw);
        for (const auto& o : prog.unit_objects) {
            if (upper_ascii(o.name) == key) {
                return &o;
            }
        }
        return nullptr;
    }

    const ScriptBuildingObject* lookup_bldg_obj(const ScriptProgram& prog,
                                                std::string_view raw) const {
        const std::string key = upper_ascii(raw);
        for (const auto& o : prog.building_objects) {
            if (upper_ascii(o.name) == key) {
                return &o;
            }
        }
        return nullptr;
    }

    const Figure* find_script_figure(std::uint32_t raw_id) const {
        if (!figures || raw_id >= figures->list.slots.size()) {
            return nullptr;
        }
        const auto& slot = figures->list.slots[raw_id];
        if (!slot || slot->expiry_stamp.has_value()) {
            return nullptr;
        }
        return &*slot;
    }

    Figure* find_script_figure_mut(std::uint32_t raw_id) const {
        if (!ext || !ext->figures || raw_id >= ext->figures->list.slots.size()) {
            return nullptr;
        }
        auto& slot = ext->figures->list.slots[raw_id];
        if (!slot || slot->expiry_stamp.has_value()) {
            return nullptr;
        }
        return &*slot;
    }

    const City* find_city_const(IslandId isl, CityNo cno) const {
        if (isl.v >= islands.size() || !islands[isl.v]) {
            return nullptr;
        }
        return islands[isl.v]->city(cno);
    }

    struct FoundBuilding {
        const Island* island = nullptr;
        const City* city = nullptr;
        const Building* building = nullptr;
    };

    FoundBuilding find_script_building(const ScriptBuildingObject& bo) const {
        for (const auto& isl_opt : islands) {
            if (!isl_opt) {
                continue;
            }
            const Island& isl = *isl_opt;
            if (!isl.tiles.contains(bo.x, bo.y)) {
                continue;
            }
            for (const auto& c_opt : isl.cities) {
                if (!c_opt) {
                    continue;
                }
                for (const auto& list : c_opt->index.lists) {
                    for (const auto& b_opt : list.slots) {
                        if (!b_opt || b_opt->type != bo.type) {
                            continue;
                        }
                        const auto* bt = types.find(b_opt->type);
                        const bool odd = (b_opt->rotation & 1u) != 0u;
                        const std::int32_t w =
                            bt ? static_cast<std::int32_t>(odd ? bt->height : bt->width) : 1;
                        const std::int32_t h =
                            bt ? static_cast<std::int32_t>(odd ? bt->width : bt->height) : 1;
                        if (bo.x >= b_opt->x && bo.x < b_opt->x + w && bo.y >= b_opt->y &&
                            bo.y < b_opt->y + h) {
                            return {&isl, &*c_opt, &*b_opt};
                        }
                    }
                }
            }
        }
        return {};
    }

    static bool relation_has_war(const Player* a, PlayerId b) {
        if (!a)
            return false;
        for (const auto& r : a->relations) {
            if (r.other == b) {
                return r.war != 0u;
            }
        }
        return false;
    }

    static void set_relation_state(Player& p, PlayerId other, std::int32_t val) {
        auto it = std::find_if(p.relations.begin(), p.relations.end(),
                               [&](const Relation& r) { return r.other == other; });
        if (it == p.relations.end()) {
            Relation row;
            row.other = other;
            it = p.relations.insert(
                std::lower_bound(p.relations.begin(), p.relations.end(), other,
                                 [](const Relation& r, PlayerId id) { return r.other < id; }),
                row);
        }
        if (val <= -100) {
            it->war = 1u;
            it->trade = 0u;
            it->milit = 0u;
        } else if (val == 0) {
            it->war = 0u;
            it->trade = 0u;
            it->milit = 0u;
        } else if (val > 0) {
            it->war = 0u;
            it->trade = 1u;
            if (val >= 60) {
                it->milit = 1u;
            }
        }
    }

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

    bool ext_query(const ScriptProgram& prog, const ScriptExtQuery& q, ScriptWork& work,
                   std::int32_t& out) override {
        out = 0;
        if (!work.consume())
            return false;
        const SimConfig* cfg = ext ? ext->config : nullptr;

        if (q.subject == "AREA") {
            const ScriptArea* area = lookup_area(prog, q.name);
            if (!area) {
                return true;
            }
            const NormalizedRect rc = normalize_area(*area);
            if (q.query == "TOUCHED_BY_SHIP_FROM" || q.query == "SHIPCNT_FROM" ||
                q.query == "TOUCHED_BY_ANYSHIP") {
                std::optional<PlayerId> who;
                GoodsId req_good = 0u;
                std::uint32_t req_tons = 0u;
                if (q.query != "TOUCHED_BY_ANYSHIP") {
                    std::string ppart = q.arg;
                    if (const auto at = q.arg.find('@'); at != std::string::npos) {
                        ppart = q.arg.substr(0, at);
                        std::string gpart = q.arg.substr(at + 1);
                        req_tons = 1u;
                        if (const auto col = gpart.find(':'); col != std::string::npos) {
                            const auto n_str = gpart.substr(col + 1);
                            gpart.resize(col);
                            req_tons = parse_u32_digits(n_str, 1u);
                        }
                        req_good = resolve_script_goods(types, gpart);
                    }
                    who = lookup_player(prog, ppart);
                    if (!who) {
                        return true;
                    }
                }
                std::int32_t cnt = 0;
                if (figures) {
                    for (const auto& slot : figures->list.slots) {
                        if (!slot || slot->expiry_stamp || slot->parent.valid() ||
                            (slot->state_word & 0x2000u)) {
                            continue;
                        }
                        const auto* ft = types.find_figure_type(slot->kind);
                        if (!ft || (!ft->nav.has_value() &&
                                    (ft->bewohntype < 113u || ft->bewohntype > 128u))) {
                            continue;
                        }
                        if (who && slot->owner != *who) {
                            continue;
                        }
                        const std::int32_t fx = slot->pos.x >> 8;
                        const std::int32_t fy = slot->pos.y >> 8;
                        if (!rc.contains(fx, fy)) {
                            continue;
                        }
                        if (req_good != 0u) {
                            std::uint64_t tons = 0;
                            for (const auto& h : slot->holds) {
                                if (h.goods == req_good) {
                                    tons += h.amount_88 / 256u;
                                }
                            }
                            if (tons < req_tons) {
                                continue;
                            }
                        }
                        ++cnt;
                    }
                }
                out = (q.query == "SHIPCNT_FROM") ? cnt : (cnt > 0 ? 1 : 0);
                return true;
            }
            if (q.query == "TOUCHED_BY_SOLDIER_FROM" || q.query == "TOUCHED_BY_SOLDIERS_FROM" ||
                q.query == "SOLDIERCNT_FROM" || q.query == "TOUCHED_BY_ANYSOLDIER") {
                std::optional<PlayerId> who;
                if (q.query != "TOUCHED_BY_ANYSOLDIER") {
                    who = lookup_player(prog, q.arg);
                    if (!who) {
                        return true;
                    }
                }
                std::int32_t cnt = 0;
                if (figures) {
                    for (const auto& slot : figures->list.slots) {
                        if (!slot || slot->expiry_stamp || (slot->state_word & 0x2000u)) {
                            continue;
                        }
                        const auto* ft = types.find_figure_type(slot->kind);
                        if (!ft || ft->bewohntype < 97u || ft->bewohntype > 112u) {
                            continue;
                        }
                        if (who && slot->owner != *who) {
                            continue;
                        }
                        if (rc.contains(slot->pos.x >> 8, slot->pos.y >> 8)) {
                            ++cnt;
                        }
                    }
                }
                out = (q.query == "SOLDIERCNT_FROM") ? cnt : (cnt > 0 ? 1 : 0);
                return true;
            }
            if (q.query == "TOUCHED_BY_OBJECT") {
                if (const auto* fo = lookup_fig_obj(prog, q.arg)) {
                    if (const Figure* f = find_script_figure(fo->number);
                        f != nullptr && !(f->state_word & 0x2000u)) {
                        out = rc.contains(f->pos.x >> 8, f->pos.y >> 8) ? 1 : 0;
                    }
                } else if (const auto* bo = lookup_bldg_obj(prog, q.arg)) {
                    const auto fb = find_script_building(*bo);
                    if (fb.building) {
                        out = rc.contains(fb.building->x, fb.building->y) ? 1 : 0;
                    }
                }
                return true;
            }
            if (q.query == "TOUCHED_BY_CONSTRUCTION") {
                std::uint32_t req_type = 0u;
                std::optional<PlayerId> req_owner;
                std::string tpart = q.arg;
                if (const auto at = q.arg.find('@'); at != std::string::npos) {
                    tpart = q.arg.substr(0, at);
                    req_owner = lookup_player(prog, q.arg.substr(at + 1));
                }
                req_type = parse_u32_digits(tpart, 0u);
                for (const auto& isl_opt : islands) {
                    if (!isl_opt) {
                        continue;
                    }
                    const auto ir = isl_opt->rect();
                    if (ir.x0 + static_cast<std::int32_t>(ir.w) < rc.x0 || ir.x0 > rc.x1 ||
                        ir.y0 + static_cast<std::int32_t>(ir.h) < rc.y0 || ir.y0 > rc.y1) {
                        continue;
                    }
                    for (const auto& c_opt : isl_opt->cities) {
                        if (!c_opt || (req_owner && c_opt->owner != *req_owner)) {
                            continue;
                        }
                        for (const auto& list : c_opt->index.lists) {
                            for (const auto& b_opt : list.slots) {
                                if (!b_opt || b_opt->type.v != req_type) {
                                    continue;
                                }
                                const auto* bt = types.find(b_opt->type);
                                const bool odd = (b_opt->rotation & 1u) != 0u;
                                const std::int32_t bw =
                                    bt ? static_cast<std::int32_t>(odd ? bt->height : bt->width)
                                       : 1;
                                const std::int32_t bh =
                                    bt ? static_cast<std::int32_t>(odd ? bt->width : bt->height)
                                       : 1;
                                if (b_opt->x <= rc.x1 && b_opt->x + bw - 1 >= rc.x0 &&
                                    b_opt->y <= rc.y1 && b_opt->y + bh - 1 >= rc.y0) {
                                    out = 1;
                                    return true;
                                }
                            }
                        }
                    }
                }
                return true;
            }
            if (q.query == "TOUCHED_BY_ANYCITY") {
                for (const auto& isl_opt : islands) {
                    if (!isl_opt) {
                        continue;
                    }
                    for (const auto& c_opt : isl_opt->cities) {
                        if (!c_opt) {
                            continue;
                        }
                        for (const auto& list : c_opt->index.lists) {
                            for (const auto& b_opt : list.slots) {
                                if (!b_opt) {
                                    continue;
                                }
                                const auto* bt = types.find(b_opt->type);
                                const bool odd = (b_opt->rotation & 1u) != 0u;
                                const std::int32_t bw =
                                    bt ? static_cast<std::int32_t>(odd ? bt->height : bt->width)
                                       : 1;
                                const std::int32_t bh =
                                    bt ? static_cast<std::int32_t>(odd ? bt->width : bt->height)
                                       : 1;
                                if (b_opt->x <= rc.x1 && b_opt->x + bw - 1 >= rc.x0 &&
                                    b_opt->y <= rc.y1 && b_opt->y + bh - 1 >= rc.y0) {
                                    out = 1;
                                    return true;
                                }
                            }
                        }
                    }
                }
                return true;
            }
            if (q.query == "CONTAINS") {
                const GoodsId gid = resolve_script_goods(types, q.arg);
                std::int32_t total = 0;
                if (gid != 0u) {
                    if (figures) {
                        for (const auto& slot : figures->list.slots) {
                            if (!slot || slot->expiry_stamp || (slot->state_word & 0x2000u)) {
                                continue;
                            }
                            if (rc.contains(slot->pos.x >> 8, slot->pos.y >> 8)) {
                                for (const auto& h : slot->holds) {
                                    if (h.goods == gid) {
                                        total += static_cast<std::int32_t>(h.amount_88 / 256u);
                                    }
                                }
                            }
                        }
                    }
                } else if (figures) {
                    for (const auto& slot : figures->list.slots) {
                        if (!slot || slot->expiry_stamp || (slot->state_word & 0x2000u)) {
                            continue;
                        }
                        if (unit_matches_class(types, *slot, q.arg) &&
                            rc.contains(slot->pos.x >> 8, slot->pos.y >> 8)) {
                            ++total;
                        }
                    }
                }
                out = total;
                return true;
            }
            return true;
        }

        if (q.subject == "OBJECT") {
            if (q.query == "KILLED") {
                if (const auto* co = lookup_city_obj(prog, q.name)) {
                    const City* c = find_city_const(co->island, co->city);
                    bool has_b = false;
                    if (c) {
                        for (const auto& list : c->index.lists) {
                            for (const auto& b : list.slots) {
                                if (b) {
                                    has_b = true;
                                    break;
                                }
                            }
                            if (has_b)
                                break;
                        }
                    }
                    out = (!c || !has_b) ? 1 : 0;
                } else if (const auto* fo = lookup_fig_obj(prog, q.name)) {
                    out = find_script_figure(fo->number) == nullptr ? 1 : 0;
                } else if (const auto* bo = lookup_bldg_obj(prog, q.name)) {
                    out = find_script_building(*bo).building == nullptr ? 1 : 0;
                }
                return true;
            }
            if (q.query == "OWNER") {
                const auto want = lookup_player(prog, q.str_value);
                if (!want) {
                    return true;
                }
                if (const auto* co = lookup_city_obj(prog, q.name)) {
                    if (const City* c = find_city_const(co->island, co->city)) {
                        out = (c->owner == *want) ? 1 : 0;
                    }
                } else if (const auto* fo = lookup_fig_obj(prog, q.name)) {
                    if (const Figure* f = find_script_figure(fo->number)) {
                        out = (f->owner == *want) ? 1 : 0;
                    }
                } else if (const auto* bo = lookup_bldg_obj(prog, q.name)) {
                    if (const auto fb = find_script_building(*bo); fb.city) {
                        out = (fb.city->owner == *want) ? 1 : 0;
                    }
                }
                return true;
            }
            if (q.query == "HEALTH") {
                if (const auto* fo = lookup_fig_obj(prog, q.name)) {
                    if (const Figure* f = find_script_figure(fo->number)) {
                        if (f->nav.has_value()) {
                            const std::uint32_t cur = f->nav->health.value_or(0u);
                            const auto* ft = types.find_figure_type(f->kind);
                            const std::uint32_t mx =
                                (ft && ft->nav && ft->nav->max_hp > 0u) ? ft->nav->max_hp : 1000u;
                            out = static_cast<std::int32_t>(
                                std::min<std::uint64_t>(1000ULL, (std::uint64_t{cur} * 1000ULL) / mx));
                        } else {
                            out = static_cast<std::int32_t>(f->hp);
                        }
                    }
                } else if (const auto* bo = lookup_bldg_obj(prog, q.name)) {
                    if (const auto fb = find_script_building(*bo); fb.building) {
                        out = static_cast<std::int32_t>(building_current_hp(*fb.building, types));
                    }
                }
                return true;
            }
            if (q.query == "INHABITANTCOUNT") {
                if (const auto* co = lookup_city_obj(prog, q.name)) {
                    if (const City* c = find_city_const(co->island, co->city)) {
                        out = count_city_inhabitants(*c, types, cfg, inhabitant_tier_filter(q.arg));
                    }
                }
                return true;
            }
            if (q.query == "WARECOUNT") {
                const GoodsId gid = resolve_script_goods(types, q.arg);
                if (gid != 0u) {
                    if (const auto* co = lookup_city_obj(prog, q.name)) {
                        if (const City* c = find_city_const(co->island, co->city);
                            c && gid < c->stock.stock.size()) {
                            out = static_cast<std::int32_t>(c->stock.stock[gid] / 256u);
                        }
                    } else if (const auto* fo = lookup_fig_obj(prog, q.name)) {
                        if (const Figure* f = find_script_figure(fo->number)) {
                            for (const auto& h : f->holds) {
                                if (h.goods == gid) {
                                    out += static_cast<std::int32_t>(h.amount_88 / 256u);
                                }
                            }
                        }
                    }
                }
                return true;
            }
            if (q.query == "CONTAINS") {
                const GoodsId gid = resolve_script_goods(types, q.arg);
                if (const auto* fo = lookup_fig_obj(prog, q.name)) {
                    if (const Figure* ship = find_script_figure(fo->number)) {
                        if (gid != 0u) {
                            for (const auto& h : ship->holds) {
                                if (h.goods == gid) {
                                    out += static_cast<std::int32_t>(h.amount_88 / 256u);
                                }
                            }
                        } else if (figures) {
                            for (const auto& slot : figures->list.slots) {
                                if (slot && !slot->expiry_stamp && slot->parent == ship->id &&
                                    unit_matches_class(types, *slot, q.arg)) {
                                    ++out;
                                }
                            }
                        }
                    }
                } else if (const auto* co = lookup_city_obj(prog, q.name)) {
                    if (const City* c = find_city_const(co->island, co->city)) {
                        if (gid != 0u && gid < c->stock.stock.size()) {
                            out = static_cast<std::int32_t>(c->stock.stock[gid] / 256u);
                        }
                    }
                }
                return true;
            }
            return true;
        }

        if (q.subject == "PLAYER") {
            const auto who = lookup_player(prog, q.name);
            if (!who) {
                return true;
            }
            const Player* pl = read_player(*who);
            if (q.query == "DEAD") {
                if (!pl || pl->state == PlayerState::Defeated) {
                    out = 1;
                    return true;
                }
                bool any_city = false;
                for (const auto& isl_opt : islands) {
                    if (!isl_opt)
                        continue;
                    for (const auto& c_opt : isl_opt->cities) {
                        if (c_opt && c_opt->owner == *who) {
                            for (const auto& list : c_opt->index.lists) {
                                for (const auto& b : list.slots) {
                                    if (b) {
                                        any_city = true;
                                        break;
                                    }
                                }
                                if (any_city)
                                    break;
                            }
                        }
                        if (any_city)
                            break;
                    }
                    if (any_city)
                        break;
                }
                bool any_unit = false;
                if (!any_city && figures) {
                    for (const auto& slot : figures->list.slots) {
                        if (slot && !slot->expiry_stamp && slot->owner == *who &&
                            !(slot->state_word & 0x2000u)) {
                            const auto* ft = types.find_figure_type(slot->kind);
                            if (ft && (ft->nav.has_value() ||
                                       (ft->bewohntype >= 97u && ft->bewohntype <= 128u))) {
                                any_unit = true;
                                break;
                            }
                        }
                    }
                }
                out = (!any_city && !any_unit) ? 1 : 0;
                return true;
            }
            if (q.query == "INHABITANTCOUNT" || q.query == "INHABITANT_AMOUNT") {
                const auto tier =
                    q.query == "INHABITANT_AMOUNT" ? std::nullopt : inhabitant_tier_filter(q.arg);
                std::int32_t total = 0;
                for (const auto& isl_opt : islands) {
                    if (!isl_opt)
                        continue;
                    for (const auto& c_opt : isl_opt->cities) {
                        if (c_opt && c_opt->owner == *who) {
                            total += count_city_inhabitants(*c_opt, types, cfg, tier);
                        }
                    }
                }
                out = total;
                return true;
            }
            if (q.query == "WARECOUNT") {
                const GoodsId gid = resolve_script_goods(types, q.arg);
                if (gid != 0u) {
                    std::int64_t total = 0;
                    for (const auto& isl_opt : islands) {
                        if (!isl_opt)
                            continue;
                        for (const auto& c_opt : isl_opt->cities) {
                            if (c_opt && c_opt->owner == *who && gid < c_opt->stock.stock.size()) {
                                total += static_cast<std::int64_t>(c_opt->stock.stock[gid] / 256u);
                            }
                        }
                    }
                    if (figures) {
                        for (const auto& slot : figures->list.slots) {
                            if (slot && !slot->expiry_stamp && slot->owner == *who) {
                                for (const auto& h : slot->holds) {
                                    if (h.goods == gid) {
                                        total += static_cast<std::int64_t>(h.amount_88 / 256u);
                                    }
                                }
                            }
                        }
                    }
                    out = static_cast<std::int32_t>(
                        std::min<std::int64_t>(total, std::numeric_limits<std::int32_t>::max()));
                }
                return true;
            }
            if (q.query == "SHIPCNT") {
                std::int32_t cnt = 0;
                if (figures) {
                    for (const auto& slot : figures->list.slots) {
                        if (!slot || slot->expiry_stamp || slot->owner != *who ||
                            slot->parent.valid()) {
                            continue;
                        }
                        const auto* ft = types.find_figure_type(slot->kind);
                        if (ft && (ft->nav.has_value() ||
                                   (ft->bewohntype >= 113u && ft->bewohntype <= 128u))) {
                            ++cnt;
                        }
                    }
                }
                out = cnt;
                return true;
            }
            if (q.query == "SOLDIERCOUNT") {
                std::int32_t cnt = 0;
                if (figures) {
                    for (const auto& slot : figures->list.slots) {
                        if (!slot || slot->expiry_stamp || slot->owner != *who) {
                            continue;
                        }
                        if (unit_matches_class(types, *slot, q.arg)) {
                            ++cnt;
                        }
                    }
                }
                out = cnt;
                return true;
            }
            if (q.query == "WAR_STATUS" || q.query == "HANDELSPAKT_STATUS" ||
                q.query == "KRIEGSPAKT_STATUS") {
                const auto other = lookup_player(prog, q.arg);
                if (!other || !pl) {
                    return true;
                }
                const Player* po = read_player(*other);
                if (q.query == "WAR_STATUS") {
                    out = (relation_has_war(pl, *other) || relation_has_war(po, *who)) ? 1 : 0;
                } else {
                    for (const auto& r : pl->relations) {
                        if (r.other == *other) {
                            out = (q.query == "HANDELSPAKT_STATUS" ? r.trade : r.milit) != 0u ? 1
                                                                                              : 0;
                            break;
                        }
                    }
                }
                return true;
            }
            if (q.query == "BOUGHT" || q.query == "SOLD") {
                const auto* sc = read_scenario();
                if (!sc)
                    return true;
                std::optional<PlayerId> counterparty;
                GoodsId gid = 0u;
                if (const auto at = q.arg.find('@'); at != std::string::npos) {
                    counterparty = lookup_player(prog, q.arg.substr(0, at));
                    gid = resolve_script_goods(types, q.arg.substr(at + 1));
                } else {
                    gid = resolve_script_goods(types, q.arg);
                }
                std::uint64_t sum_88 = 0;
                for (const auto& wl : sc->ware_logs) {
                    const bool match =
                        q.query == "BOUGHT"
                            ? (wl.buyer == *who && (!counterparty || wl.seller == *counterparty))
                            : (wl.seller == *who && (!counterparty || wl.buyer == *counterparty));
                    if (match && (gid == 0u || wl.goods == gid)) {
                        sum_88 += wl.amount_88;
                    }
                }
                out = static_cast<std::int32_t>(sum_88 / 256u);
                return true;
            }
            if (q.query == "MAKES_PROFIT" || q.query == "MAKES_LOSS") {
                std::int64_t net = 0;
                for (const auto& isl_opt : islands) {
                    if (!isl_opt)
                        continue;
                    for (const auto& c_opt : isl_opt->cities) {
                        if (c_opt && c_opt->owner == *who) {
                            net += static_cast<std::int64_t>(c_opt->accounts.sales) +
                                   static_cast<std::int64_t>(c_opt->accounts.trade_sales) -
                                   static_cast<std::int64_t>(c_opt->accounts.civil_cost) -
                                   static_cast<std::int64_t>(c_opt->accounts.military_cost);
                        }
                    }
                }
                out = (q.query == "MAKES_PROFIT") ? (net > 0 ? 1 : 0) : (net < 0 ? 1 : 0);
                return true;
            }
            if (q.query == "PAID_TRIBUTE_TO") {
                const auto* sc = read_scenario();
                const auto demander = lookup_player(prog, q.arg);
                if (sc && demander) {
                    for (const auto& t : sc->tributes) {
                        if (t.demander == *demander && t.payer == *who && t.paid != 0u) {
                            out = 1;
                            break;
                        }
                    }
                }
                return true;
            }
            if (q.query == "SHIPLOST" || q.query == "SOLDIERLOST") {
                if (const auto* sc = read_scenario()) {
                    for (const auto& l : sc->losses) {
                        if (l.player == *who) {
                            out = static_cast<std::int32_t>(
                                q.query == "SHIPLOST" ? l.ships_lost : l.soldiers_lost);
                            break;
                        }
                    }
                }
                return true;
            }
            if (q.query == "MONEY" && pl) {
                out = static_cast<std::int32_t>(std::clamp<std::int64_t>(
                    pl->money, std::numeric_limits<std::int32_t>::min(),
                    std::numeric_limits<std::int32_t>::max()));
                return true;
            }
            if (q.query == "CONSTRUCTIONCOUNT" || q.query == "HAS_CONSTRUCTION") {
                const std::uint32_t req_type = parse_u32_digits(q.arg, 0u);
                std::int32_t cnt = 0;
                for (const auto& isl_opt : islands) {
                    if (!isl_opt)
                        continue;
                    for (const auto& c_opt : isl_opt->cities) {
                        if (!c_opt || c_opt->owner != *who)
                            continue;
                        for (const auto& list : c_opt->index.lists) {
                            for (const auto& b : list.slots) {
                                if (b && (req_type == 0u || b->type.v == req_type)) {
                                    ++cnt;
                                }
                            }
                        }
                    }
                }
                out = q.query == "HAS_CONSTRUCTION" ? (cnt > 0 ? 1 : 0) : cnt;
                return true;
            }
            return true;
        }
        return true;
    }

    bool ext_action(const ScriptProgram& prog, const ScriptExtCall& call,
                    ScriptWork& work) override {
        if (!work.consume())
            return false;
        const std::string& act = call.name;
        auto* sc = stage_scenario();

        if (act == "QUESTLOG_SHOW") {
            if (sc && call.args.size() >= 3u) {
                const auto who = lookup_player(prog, call.args[0].text).value_or(PlayerId{0});
                const std::string key = upper_ascii(call.args[1].text);
                const std::uint8_t vis = call.args[2].number != 0 ? 1u : 0u;
                bool updated = false;
                for (auto& q : sc->quests) {
                    if (q.player == who && q.key == key) {
                        q.visible = vis;
                        updated = true;
                        break;
                    }
                }
                if (!updated && sc->quests.size() < 1024u) {
                    sc->quests.push_back({who, key, vis});
                }
                ++sc->quest_draw_seq;
            }
            return true;
        }
        if (act == "QUESTLOG_DRAW") {
            if (sc) {
                ++sc->quest_draw_seq;
            }
            return true;
        }
        if (act == "SHOWTEXT" || act == "SHOWMESSAGE") {
            if (sc && !call.args.empty()) {
                sc->last_text_file = call.args[0].text;
                sc->last_text_kind = act == "SHOWTEXT" ? 0u : 1u;
                ++sc->text_seq;
                emit(SimEventKind::ScriptText);
                staged_events.back().wave =
                    ScriptWave{call.args[0].text, call.offset, WaveAudience::AllLocal};
            }
            return true;
        }
        if (act == "PLAYVIDEO") {
            if (!call.args.empty()) {
                emit(SimEventKind::ScriptVideo);
                staged_events.back().wave =
                    ScriptWave{call.args[0].text, call.offset, WaveAudience::AllLocal};
            }
            return true;
        }
        if (act == "MINIMAP_ALERT") {
            if (sc && call.args.size() >= 2u) {
                sc->alert_x = call.args[0].number;
                sc->alert_y = call.args[1].number;
                ++sc->alert_seq;
            }
            return true;
        }
        if (act == "GOTO_SCREEN") {
            if (sc) {
                if (call.args.size() >= 3u && call.args[0].kind == ScriptExtArg::Kind::Number) {
                    sc->goto_x = call.args[0].number;
                    sc->goto_y = call.args[1].number;
                    sc->goto_zoom =
                        static_cast<std::uint8_t>(std::clamp(call.args[2].number, 0, 3));
                    ++sc->goto_seq;
                } else if (call.args.size() >= 2u &&
                           call.args[0].kind == ScriptExtArg::Kind::String) {
                    const std::uint8_t z =
                        static_cast<std::uint8_t>(std::clamp(call.args[1].number, 0, 3));
                    if (const auto* area = lookup_area(prog, call.args[0].text)) {
                        const auto rc = normalize_area(*area);
                        sc->goto_x = rc.cx();
                        sc->goto_y = rc.cy();
                        sc->goto_zoom = z;
                        ++sc->goto_seq;
                    } else if (const auto* fo = lookup_fig_obj(prog, call.args[0].text)) {
                        if (const Figure* f = find_script_figure(fo->number)) {
                            sc->goto_x = f->pos.x >> 8;
                            sc->goto_y = f->pos.y >> 8;
                            sc->goto_zoom = z;
                            ++sc->goto_seq;
                        }
                    } else if (const auto* bo = lookup_bldg_obj(prog, call.args[0].text)) {
                        sc->goto_x = bo->x;
                        sc->goto_y = bo->y;
                        sc->goto_zoom = z;
                        ++sc->goto_seq;
                    } else if (const auto* co = lookup_city_obj(prog, call.args[0].text)) {
                        if (co->island.v < islands.size() && islands[co->island.v]) {
                            const auto r = islands[co->island.v]->rect();
                            sc->goto_x = r.x0 + static_cast<std::int32_t>(r.w / 2);
                            sc->goto_y = r.y0 + static_cast<std::int32_t>(r.h / 2);
                            sc->goto_zoom = z;
                            ++sc->goto_seq;
                        }
                    }
                }
            }
            return true;
        }
        if (act == "WON" || act == "LOST") {
            if (!call.args.empty()) {
                if (const auto who = lookup_player(prog, call.args[0].text)) {
                    staged_outcomes.emplace_back(*who, act == "WON");
                }
            }
            if (sc && sc->outcome == 0u && !call.args.empty()) {
                sc->outcome = (act == "WON") ? 1u : 2u;
                sc->outcome_player = lookup_player(prog, call.args[0].text).value_or(PlayerId{0});
                sc->outcome_code =
                    call.args.size() >= 2u ? static_cast<std::uint32_t>(call.args[1].number) : 0u;
            }
            return true;
        }
        if (act == "ADD_SCORE") {
            if (sc && call.args.size() >= 2u) {
                sc->bonus_score += call.args[1].number;
            }
            return true;
        }
        if (act == "SET_DIPLOMACY" || act == "ADD_DIPLOMACY") {
            if (call.args.size() >= 3u) {
                const auto a = lookup_player(prog, call.args[0].text);
                const auto b = lookup_player(prog, call.args[1].text);
                const std::int32_t val = call.args[2].number;
                if (a && b && *a != *b) {
                    if (Player* pa = stage_player(*a)) {
                        set_relation_state(*pa, *b, val);
                    }
                    if (Player* pb = stage_player(*b)) {
                        set_relation_state(*pb, *a, val);
                    }
                }
            }
            return true;
        }
        if (act == "SET_UNIT_VISIBLE") {
            if (call.args.size() >= 2u && ext && ext->figures) {
                const bool visible = call.args[1].number != 0;
                if (const auto* fo = lookup_fig_obj(prog, call.args[0].text)) {
                    if (Figure* f = find_script_figure_mut(fo->number)) {
                        if (visible) {
                            f->state_word &= ~0x2000u;
                        } else {
                            f->state_word |= 0x2000u;
                        }
                    }
                } else if (const auto who = lookup_player(prog, call.args[0].text)) {
                    for (auto& slot : ext->figures->list.slots) {
                        if (slot && !slot->expiry_stamp && slot->owner == *who) {
                            if (visible) {
                                slot->state_word &= ~0x2000u;
                            } else {
                                slot->state_word |= 0x2000u;
                            }
                        }
                    }
                }
            }
            return true;
        }
        if (act == "ASSIGN_OBJECT") {
            if (call.args.size() >= 2u) {
                const auto target = lookup_player(prog, call.args[1].text);
                if (!target)
                    return true;
                auto add_unique_player = [](std::vector<PlayerId>& vec, PlayerId id) {
                    auto it = std::lower_bound(vec.begin(), vec.end(), id);
                    if (it == vec.end() || *it != id) {
                        vec.insert(it, id);
                    }
                };
                auto assign_figure_tree = [&](Figure& root, PlayerId new_owner) {
                    root.owner = new_owner;
                    if (!ext || !ext->figures) {
                        return;
                    }
                    std::vector<FigureId> stack{root.id};
                    while (!stack.empty()) {
                        const FigureId pid = stack.back();
                        stack.pop_back();
                        const auto cit = ext->figures->children.find(pid);
                        if (cit == ext->figures->children.end()) {
                            continue;
                        }
                        for (const FigureId cid : cit->second) {
                            if (Figure* cf = find_figure(*ext->figures, cid)) {
                                cf->owner = new_owner;
                                stack.push_back(cid);
                            }
                        }
                    }
                };
                if (const auto* fo = lookup_fig_obj(prog, call.args[0].text)) {
                    if (Figure* f = find_script_figure_mut(fo->number);
                        f != nullptr && !f->parent.valid()) {
                        assign_figure_tree(*f, *target);
                    }
                } else if (const auto* co = lookup_city_obj(prog, call.args[0].text)) {
                    if (ext && ext->islands && co->island.v < ext->islands->size() &&
                        (*ext->islands)[co->island.v]) {
                        Island& isl = *(*ext->islands)[co->island.v];
                        if (City* c = isl.city(co->city)) {
                            c->owner = *target;
                            add_unique_player(c->player_mask, *target);
                            add_unique_player(isl.players_present, *target);
                        }
                    }
                } else if (const auto* bo = lookup_bldg_obj(prog, call.args[0].text)) {
                    if (const auto fb = find_script_building(*bo); fb.island && fb.city && ext &&
                                                                   ext->islands) {
                        const auto iid = fb.island->index.v;
                        const auto cid = fb.city->number;
                        if (iid < ext->islands->size() && (*ext->islands)[iid]) {
                            Island& isl = *(*ext->islands)[iid];
                            if (City* c = isl.city(cid)) {
                                c->owner = *target;
                                add_unique_player(c->player_mask, *target);
                                add_unique_player(isl.players_present, *target);
                            }
                        }
                    }
                }
            }
            return true;
        }
        if (act == "ASSIGN_ALL_SOLDIERS" || act == "ASSIGN_ALL_SHIPS") {
            if (call.args.size() >= 2u && ext && ext->figures) {
                const auto from = lookup_player(prog, call.args[0].text);
                const auto to = lookup_player(prog, call.args[1].text);
                if (from && to) {
                    const bool ships = (act == "ASSIGN_ALL_SHIPS");
                    for (auto& slot : ext->figures->list.slots) {
                        if (!slot || slot->expiry_stamp || slot->owner != *from ||
                            slot->parent.valid())
                            continue;
                        const auto* ft = types.find_figure_type(slot->kind);
                        if (!ft)
                            continue;
                        const bool is_ship = ft->nav.has_value() ||
                                             (ft->bewohntype >= 113u && ft->bewohntype <= 128u);
                        const bool is_sold = ft->bewohntype >= 97u && ft->bewohntype <= 112u;
                        if ((ships && is_ship) || (!ships && is_sold)) {
                            slot->owner = *to;
                            std::vector<FigureId> stack{slot->id};
                            while (!stack.empty()) {
                                const FigureId pid = stack.back();
                                stack.pop_back();
                                const auto cit = ext->figures->children.find(pid);
                                if (cit == ext->figures->children.end()) {
                                    continue;
                                }
                                for (const FigureId cid : cit->second) {
                                    if (Figure* cf = find_figure(*ext->figures, cid)) {
                                        cf->owner = *to;
                                        stack.push_back(cid);
                                    }
                                }
                            }
                        }
                    }
                }
            }
            return true;
        }
        if (act == "MOVE_UNIT") {
            if (call.args.size() >= 2u) {
                const auto* fo = lookup_fig_obj(prog, call.args[0].text);
                const auto* area = lookup_area(prog, call.args[1].text);
                if (fo && area) {
                    if (const Figure* f = find_script_figure(fo->number)) {
                        const auto rc = normalize_area(*area);
                        if (f->nav.has_value()) {
                            MoveCmd mc;
                            mc.ship = f->id;
                            mc.target_x_q8 = rc.cx() * 256 + 128;
                            mc.target_y_q8 = rc.cy() * 256 + 128;
                            staged_cmds.push_back(Command{f->owner, mc});
                        } else {
                            staged_cmds.push_back(Command{
                                f->owner, make_move_land_unit_cmd({f->id, rc.cx(), rc.cy()})});
                        }
                    }
                }
            }
            return true;
        }
        if (act == "ATTACK_AREA" || act == "ATTACK_OBJECT") {
            if (call.args.size() >= 2u && figures) {
                const auto who = lookup_player(prog, call.args[0].text);
                std::optional<TileXY> target_tile;
                if (act == "ATTACK_AREA") {
                    if (const auto* area = lookup_area(prog, call.args[1].text)) {
                        const auto rc = normalize_area(*area);
                        target_tile = TileXY{rc.cx(), rc.cy()};
                    }
                } else {
                    if (const auto* bo = lookup_bldg_obj(prog, call.args[1].text)) {
                        target_tile = TileXY{bo->x, bo->y};
                    } else if (const auto* fo = lookup_fig_obj(prog, call.args[1].text)) {
                        if (const Figure* tf = find_script_figure(fo->number)) {
                            target_tile = TileXY{tf->pos.x >> 8, tf->pos.y >> 8};
                        }
                    } else if (const auto* co = lookup_city_obj(prog, call.args[1].text)) {
                        if (const City* tc = find_city_const(co->island, co->city)) {
                            for (const auto& list : tc->index.lists) {
                                for (const auto& b : list.slots) {
                                    if (b) {
                                        target_tile = TileXY{b->x, b->y};
                                        break;
                                    }
                                }
                                if (target_tile)
                                    break;
                            }
                        }
                    }
                }
                if (who && target_tile) {
                    std::uint32_t dispatched = 0u;
                    const std::uint32_t cap =
                        (act == "ATTACK_OBJECT" && call.args.size() >= 3u &&
                         call.args[2].number > 0)
                            ? static_cast<std::uint32_t>(call.args[2].number)
                            : 24u;
                    for (const auto& slot : figures->list.slots) {
                        if (dispatched >= cap)
                            break;
                        if (!slot || slot->expiry_stamp || slot->owner != *who ||
                            slot->parent.valid() || (slot->state_word & 0x2000u)) {
                            continue;
                        }
                        const auto* ft = types.find_figure_type(slot->kind);
                        if (!ft)
                            continue;
                        if (slot->nav.has_value() && slot->cargo_88 > 0u) {
                            staged_cmds.push_back(Command{
                                *who, make_attack_move_cmd(
                                          {slot->id, target_tile->x, target_tile->y, 0u})});
                            ++dispatched;
                        } else if (ft->bewohntype >= 98u && ft->bewohntype <= 112u) {
                            staged_cmds.push_back(Command{
                                *who, make_move_land_unit_cmd(
                                          {slot->id, target_tile->x, target_tile->y})});
                            ++dispatched;
                        }
                    }
                }
            }
            return true;
        }
        if (act == "WAKEUP") {
            if (!call.args.empty()) {
                if (const auto who = lookup_player(prog, call.args[0].text)) {
                    if (ext && ext->figures) {
                        for (auto& slot : ext->figures->list.slots) {
                            if (slot && !slot->expiry_stamp && slot->owner == *who) {
                                slot->state_word &= ~0x2000u;
                            }
                        }
                    }
                    if (sc) {
                        std::erase(sc->suspended_ai, *who);
                    }
                    if (ext && ext->ai_profiles) {
                        for (auto& prof : ext->ai_profiles->players) {
                            if (prof.player == who->v && prof.kampftyp == 0u) {
                                prof.kampftyp = 1u;
                            }
                        }
                    }
                } else if (const auto* fo = lookup_fig_obj(prog, call.args[0].text)) {
                    if (Figure* f = find_script_figure_mut(fo->number)) {
                        f->state_word &= ~0x2000u;
                    }
                }
            }
            return true;
        }
        if (act == "FREEZE_CITY") {
            if (sc && !call.args.empty()) {
                if (const auto* co = lookup_city_obj(prog, call.args[0].text)) {
                    const CityRef ref{co->island, co->city};
                    if (!sc->is_city_frozen(ref) && sc->frozen_cities.size() < 256u) {
                        sc->frozen_cities.push_back(ref);
                    }
                }
            }
            return true;
        }
        if (act == "SET_PROFILE") {
            if (call.args.size() >= 3u) {
                if (const auto who = lookup_player(prog, call.args[0].text)) {
                    const std::string key = upper_ascii(call.args[1].text);
                    const std::int32_t val = call.args[2].number;
                    if (sc && key == "COMPCAPS_SUSPEND") {
                        if (val != 0) {
                            if (!sc->is_ai_suspended(*who) && sc->suspended_ai.size() < 64u) {
                                sc->suspended_ai.push_back(*who);
                            }
                        } else {
                            std::erase(sc->suspended_ai, *who);
                        }
                    } else if (sc && key == "COMPCAPS_PIRATEATTACKALL") {
                        if (val != 0) {
                            if (std::find(sc->pirate_attack_all.begin(),
                                          sc->pirate_attack_all.end(),
                                          *who) == sc->pirate_attack_all.end() &&
                                sc->pirate_attack_all.size() < 64u) {
                                sc->pirate_attack_all.push_back(*who);
                            }
                        } else {
                            std::erase(sc->pirate_attack_all, *who);
                        }
                    }
                    if (ext && ext->ai_profiles) {
                        for (auto& prof : ext->ai_profiles->players) {
                            if (prof.player == who->v) {
                                if (key == "COMPCAPS_KAMPFTYP") {
                                    prof.kampftyp =
                                        static_cast<std::uint8_t>(std::clamp(val, 0, 5));
                                } else if (key == "COMPCAPS_MAXSTADT") {
                                    prof.max_stadt =
                                        static_cast<std::uint8_t>(std::clamp(val, 0, 20));
                                } else if (key == "COMPCAPS_ZIELGRUPPE") {
                                    prof.zielgruppe =
                                        static_cast<std::uint8_t>(std::clamp(val, 0, 4));
                                } else if (key == "COMPCAPS_HANDEL") {
                                    prof.handel =
                                        static_cast<std::uint8_t>(std::clamp(val, 0, 3));
                                } else if (key == "COMPCAPS_TRANSPORT") {
                                    prof.transport =
                                        static_cast<std::uint8_t>(std::clamp(val, 0, 3));
                                }
                            }
                        }
                    }
                }
            }
            return true;
        }
        if (act == "SET_FOR_BUY" || act == "SET_FOR_SELL") {
            if (call.args.size() >= 3u && ext && ext->islands) {
                const GoodsId gid = resolve_script_goods(types, call.args[0].text);
                const auto who = lookup_player(prog, call.args[1].text);
                const std::uint32_t tons =
                    static_cast<std::uint32_t>(std::clamp(call.args[2].number, 1, 500));
                if (gid != 0u && who) {
                    const std::size_t list_idx = (act == "SET_FOR_BUY") ? 0u : 1u;
                    for (auto& isl_opt : *ext->islands) {
                        if (!isl_opt)
                            continue;
                        for (auto& c_opt : isl_opt->cities) {
                            if (!c_opt || c_opt->owner != *who ||
                                c_opt->trade_lists.size() <= list_idx ||
                                gid >= c_opt->goods.size()) {
                                continue;
                            }
                            auto& lst = c_opt->trade_lists[list_idx];
                            std::size_t slot_idx = lst.size();
                            for (std::size_t i = 0; i < lst.size(); ++i) {
                                if (lst[i].goods == gid) {
                                    slot_idx = i;
                                    break;
                                }
                            }
                            if (slot_idx == lst.size()) {
                                for (std::size_t i = 0; i < lst.size(); ++i) {
                                    if (lst[i].goods == 0u) {
                                        slot_idx = i;
                                        break;
                                    }
                                }
                            }
                            if (slot_idx < lst.size()) {
                                lst[slot_idx].goods = gid;
                                lst[slot_idx].amount_88 = tons * 256u;
                                if (lst[slot_idx].price == 0u)
                                    lst[slot_idx].price = 40u;
                                c_opt->goods[gid].buy = (list_idx == 1u);
                                c_opt->goods[gid].list_index = static_cast<std::int32_t>(slot_idx);
                            } else if (lst.size() < 6u) {
                                TradeEntry te;
                                te.goods = gid;
                                te.amount_88 = tons * 256u;
                                te.price = 40u;
                                lst.push_back(te);
                                c_opt->goods[gid].buy = (list_idx == 1u);
                                c_opt->goods[gid].list_index = static_cast<std::int32_t>(slot_idx);
                            }
                        }
                    }
                }
            }
            return true;
        }
        if (act == "SETWARELOG") {
            if (sc && call.args.size() >= 3u) {
                const auto buyer = lookup_player(prog, call.args[0].text);
                const auto seller = lookup_player(prog, call.args[1].text);
                const GoodsId gid = resolve_script_goods(types, call.args[2].text);
                if (buyer && seller && gid != 0u) {
                    bool found = false;
                    for (auto& wl : sc->ware_logs) {
                        if (wl.buyer == *buyer && wl.seller == *seller && wl.goods == gid) {
                            wl.amount_88 = 0u;
                            found = true;
                            break;
                        }
                    }
                    if (!found && sc->ware_logs.size() < 256u) {
                        sc->ware_logs.push_back({*buyer, *seller, gid, 0u});
                    }
                }
            }
            return true;
        }
        if (act == "SETTRIBUTE") {
            if (sc && call.args.size() >= 7u) {
                const auto demander = lookup_player(prog, call.args[0].text);
                const auto payer = lookup_player(prog, call.args[1].text);
                if (demander && payer) {
                    ScenarioTribute tr;
                    tr.demander = *demander;
                    tr.payer = *payer;
                    tr.gold = static_cast<std::uint32_t>(std::max(0, call.args[2].number));
                    tr.good1 = resolve_script_goods(types, call.args[3].text);
                    tr.tons1 = static_cast<std::uint32_t>(std::max(0, call.args[4].number));
                    tr.good2 = resolve_script_goods(types, call.args[5].text);
                    tr.tons2 = static_cast<std::uint32_t>(std::max(0, call.args[6].number));
                    tr.paid = 0u;
                    bool found = false;
                    for (auto& existing : sc->tributes) {
                        if (existing.demander == *demander && existing.payer == *payer) {
                            existing = tr;
                            found = true;
                            break;
                        }
                    }
                    if (!found && sc->tributes.size() < 64u) {
                        sc->tributes.push_back(tr);
                    }
                }
            }
            return true;
        }
        if (act == "CHEAT") {
            if (call.args.size() >= 3u && ext && ext->islands) {
                const auto* co = lookup_city_obj(prog, call.args[0].text);
                const GoodsId gid = resolve_script_goods(types, call.args[1].text);
                const std::uint32_t tons =
                    static_cast<std::uint32_t>(std::clamp(call.args[2].number, 0, 500));
                if (co && gid != 0u && tons > 0u && co->island.v < ext->islands->size() &&
                    (*ext->islands)[co->island.v]) {
                    if (City* c = (*ext->islands)[co->island.v]->city(co->city);
                        c && gid < c->stock.stock.size()) {
                        const std::uint64_t room = c->stock.free_88(gid);
                        const std::uint64_t add = std::min<std::uint64_t>(room, tons * 256ULL);
                        if (add > 0u) {
                            static_cast<void>(c->stock.credit(gid, add));
                        }
                    }
                }
            }
            return true;
        }
        if (act == "ADD_HEALTH" || act == "SUB_HEALTH") {
            if (call.args.size() >= 2u && ext && ext->figures) {
                const std::int32_t delta =
                    act == "ADD_HEALTH" ? call.args[1].number : -call.args[1].number;
                auto apply_hp = [&](Figure& f) {
                    const auto* ft = types.find_figure_type(f.kind);
                    if (f.nav.has_value() && ft && ft->nav) {
                        const std::int64_t cur = static_cast<std::int64_t>(
                            f.nav->health.value_or(ft->nav->max_hp));
                        f.nav->health = static_cast<std::uint32_t>(
                            std::clamp<std::int64_t>(cur + delta, 1, ft->nav->max_hp));
                    } else {
                        const auto* uif = types.unit_import_facts(f.kind);
                        const std::int64_t mx = uif ? uif->max_hp : 100;
                        f.hp = static_cast<std::uint32_t>(
                            std::clamp<std::int64_t>(static_cast<std::int64_t>(f.hp) + delta, 1, mx));
                    }
                };
                if (const auto* fo = lookup_fig_obj(prog, call.args[0].text)) {
                    if (Figure* f = find_script_figure_mut(fo->number)) {
                        apply_hp(*f);
                    }
                } else if (const auto who = lookup_player(prog, call.args[0].text)) {
                    for (auto& slot : ext->figures->list.slots) {
                        if (slot && !slot->expiry_stamp && slot->owner == *who) {
                            apply_hp(*slot);
                        }
                    }
                }
            }
            return true;
        }
        if (act == "SET_PIONIER_ITEM") {
            if (sc && call.args.size() >= 3u) {
                const auto who = lookup_player(prog, call.args[0].text).value_or(PlayerId{0});
                const std::uint32_t item = static_cast<std::uint32_t>(std::max(0, call.args[1].number));
                const std::uint8_t on = call.args[2].number != 0 ? 1u : 0u;
                bool found = false;
                for (auto& pi : sc->pionier_items) {
                    if (pi.player == who && pi.item_id == item) {
                        pi.active = on;
                        found = true;
                        break;
                    }
                }
                if (!found && sc->pionier_items.size() < 128u) {
                    sc->pionier_items.push_back({who, item, on});
                }
            }
            return true;
        }
        if (act == "KILLPLAYER") {
            if (!call.args.empty()) {
                if (const auto who = lookup_player(prog, call.args[0].text)) {
                    if (Player* p = stage_player(*who)) {
                        p->state = PlayerState::Defeated;
                    }
                    if (ext && ext->figures) {
                        Effects end_fx;
                        for (auto& slot : ext->figures->list.slots) {
                            if (slot && !slot->expiry_stamp && slot->owner == *who) {
                                end_figure(*ext->figures, *slot,
                                           static_cast<std::uint32_t>(event_tick), end_fx);
                            }
                        }
                    }
                    if (ext && ext->islands && ext->config && ext->rules) {
                        for (auto& isl_opt : *ext->islands) {
                            if (!isl_opt) {
                                continue;
                            }
                            std::vector<BuildingKey> doomed;
                            for (const auto& c_opt : isl_opt->cities) {
                                if (!c_opt || c_opt->owner != *who) {
                                    continue;
                                }
                                for (std::uint32_t li = 0; li < c_opt->index.lists.size(); ++li) {
                                    const auto& slots = c_opt->index.lists[li].slots;
                                    for (std::uint32_t si = 0; si < slots.size(); ++si) {
                                        if (slots[si].has_value()) {
                                            doomed.push_back(BuildingKey{
                                                CityRef{isl_opt->index, c_opt->number}, li, si});
                                        }
                                    }
                                }
                            }
                            for (const BuildingKey& key : doomed) {
                                (void)remove_building(*ext->config, *ext->rules, types, players,
                                                      *isl_opt, key, std::nullopt, true);
                            }
                        }
                    }
                }
            }
            return true;
        }
        if (act == "DISASTER_AT") {
            if (call.args.size() >= 3u && ext && ext->fires) {
                const std::int32_t dx = call.args[0].number;
                const std::int32_t dy = call.args[1].number;
                const std::string kind = upper_ascii(call.args[2].text);
                const bool heavy = (kind == "VULCAN" || kind == "EARTHQUAKE");
                const std::int32_t radius = heavy ? 10 : 6;
                const std::uint8_t intensity = heavy ? 200u : 140u;
                for (const auto& isl_opt : islands) {
                    if (!isl_opt || !isl_opt->tiles.contains(dx, dy)) {
                        continue;
                    }
                    for (const auto& c_opt : isl_opt->cities) {
                        if (!c_opt)
                            continue;
                        for (const auto& list : c_opt->index.lists) {
                            for (const auto& b_opt : list.slots) {
                                if (!b_opt)
                                    continue;
                                const auto* bt = types.find(b_opt->type);
                                if (!bt || bt->can_burn == 0u)
                                    continue;
                                if (std::abs(b_opt->x - dx) <= radius &&
                                    std::abs(b_opt->y - dy) <= radius) {
                                    ext->fires->ignite(b_opt->id, event_tick, intensity);
                                    if (output) {
                                        SimEvent ev;
                                        ev.kind = SimEventKind::CombatVfx;
                                        ev.tick = event_tick;
                                        const FixedPos fp{b_opt->x * 256 + 128,
                                                          b_opt->y * 256 + 128};
                                        ev.combat_vfx = CombatVfxEvent{
                                            CombatVfxKind::BuildingFire, fp, fp, 0u, 2u};
                                        staged_events.push_back(std::move(ev));
                                    }
                                }
                            }
                        }
                    }
                }
            }
            return true;
        }
        if (act == "MONEY_SET") {
            if (call.args.size() >= 2u) {
                if (const auto who = lookup_player(prog, call.args[0].text)) {
                    if (Player* p = stage_player(*who)) {
                        p->money = call.args[1].number;
                    }
                }
            }
            return true;
        }
        if (act == "BEAMDOWN") {
            // Reveal any sleeping/hidden units inside the target arrival area, and if the human
            // player arrives with no cities or ships (standalone Campaign Mission 2 S01_02_01),
            // spawn a provisioned arrival flagship on open water inside the area.
            if (!call.args.empty() && ext && ext->figures) {
                if (const auto* area = lookup_area(prog, call.args[0].text)) {
                    const auto rc = normalize_area(*area);
                    for (auto& slot : ext->figures->list.slots) {
                        if (slot && !slot->expiry_stamp &&
                            rc.contains(slot->pos.x >> 8, slot->pos.y >> 8)) {
                            slot->state_word &= ~0x2000u;
                        }
                    }
                    // Check if primary human player (slot 0 or first kind 8/11) needs arrival ship.
                    PlayerId human = PlayerId{0};
                    bool found_human = false;
                    for (const auto& ps : players.slots) {
                        if (ps && ps->kind == 8u) {
                            human = ps->index;
                            found_human = true;
                            break;
                        }
                    }
                    if (!found_human) {
                        for (const auto& ps : players.slots) {
                            if (ps && ps->kind == 11u) {
                                human = ps->index;
                                found_human = true;
                                break;
                            }
                        }
                    }
                    if (found_human && ext->ids && ext->config && ext->rules) {
                        bool has_ship_or_city = false;
                        for (const auto& slot : ext->figures->list.slots) {
                            if (slot && !slot->expiry_stamp && slot->owner == human &&
                                slot->nav.has_value()) {
                                has_ship_or_city = true;
                                break;
                            }
                        }
                        if (!has_ship_or_city) {
                            for (const auto& isl : islands) {
                                if (!isl) continue;
                                for (const auto& c : isl->cities) {
                                    if (c && c->owner == human) {
                                        has_ship_or_city = true;
                                        break;
                                    }
                                }
                                if (has_ship_or_city) break;
                            }
                        }
                        if (!has_ship_or_city) {
                            auto is_open_water = [&](std::int32_t tx, std::int32_t ty) -> bool {
                                if (settings && (tx < 2 || ty < 2 ||
                                                 tx >= static_cast<std::int32_t>(
                                                           settings->world_width) - 2 ||
                                                 ty >= static_cast<std::int32_t>(
                                                           settings->world_height) - 2)) {
                                    return false;
                                }
                                for (const auto& isl : islands) {
                                    if (isl && isl->tiles.contains(tx, ty)) {
                                        return false;
                                    }
                                }
                                return true;
                            };
                            std::int32_t sx = rc.cx(), sy = rc.cy();
                            if (!is_open_water(sx, sy)) {
                                bool found_w = false;
                                for (std::int32_t rad = 1; rad <= 40 && !found_w; ++rad) {
                                    for (std::int32_t dy = -rad; dy <= rad && !found_w; dy += 2) {
                                        for (std::int32_t dx = -rad; dx <= rad && !found_w;
                                             dx += 2) {
                                            if (is_open_water(rc.cx() + dx, rc.cy() + dy)) {
                                                sx = rc.cx() + dx;
                                                sy = rc.cy() + dy;
                                                found_w = true;
                                            }
                                        }
                                    }
                                }
                            }
                            const std::uint32_t ship_kind =
                                types.find_figure_type(1503u) ? 1503u : 1502u;
                            if (const auto* ft = types.find_figure_type(ship_kind);
                                ft && ft->nav) {
                                Figure ship;
                                ship.id = FigureId{ext->ids->next_figure++};
                                ship.kind = ship_kind;
                                ship.owner = human;
                                ship.pos = FixedPos{sx * 256 + 128, sy * 256 + 128};
                                ship.dir16 = 4u;
                                ship.nav = make_nav_motion(
                                    ship.pos, static_cast<std::uint16_t>(event_tick));
                                ship.nav->health = ft->nav->max_hp;
                                const std::uint32_t holds_n =
                                    std::max<std::uint32_t>(4u, ft->nav->hold_count_a);
                                ship.holds.assign(holds_n, {0u, 0u});
                                ship.holds[0] = {42u, 30u * 256u}; // 30t Wood
                                ship.holds[1] = {41u, 25u * 256u}; // 25t Tools
                                ship.holds[2] = {26u, 20u * 256u}; // 20t Food
                                ship.holds[3] = {43u, 15u * 256u}; // 15t Bricks
                                const FigureId ship_id = ship.id;
                                const FixedPos ship_pos = ship.pos;
                                const Slot s_slot = add_figure(*ext->figures, std::move(ship),
                                                               *ext->config, *ext->rules);
                                if (s_slot != kNoSlot && types.find_figure_type(717u)) {
                                    Figure scout;
                                    scout.id = FigureId{ext->ids->next_figure++};
                                    scout.kind = 717u;
                                    scout.owner = human;
                                    scout.parent = ship_id;
                                    scout.crew_slot = 0u;
                                    scout.pos = ship_pos;
                                    scout.state_word = 0x88u;
                                    scout.hp = 100u;
                                    static_cast<void>(add_figure(*ext->figures, std::move(scout),
                                                                 *ext->config, *ext->rules));
                                }
                            }
                        }
                    }
                }
            }
            return true;
        }
        // BEAMUP, UPGRADE_ENABLE, SET_REBELLION, CAMERA_MEMORY, CAMERA_RECALL: safe no-op.
        return true;
    }
};
} // namespace
formats::Result<ScriptRuntime, std::string>
prepare_script(std::string source, const TypeRegistry& types, const PlayerTable& players,
               const SimConfig& cfg, ScriptLimits limits,
               std::optional<std::string> asset_namespace, bool extended) {
    ScriptRuntime r;
    r.source = std::move(source);
    r.limits = limits;
    r.asset_namespace = std::move(asset_namespace);
    auto program = compile_runtime(r, types, cfg, extended);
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
                           const SimConfig& cfg, bool extended) {
    if (r.policy != kScriptPolicy)
        return "script execution policy differs";
    if (!r.source.empty()) {
        auto p = compile_runtime(r, types, cfg, extended);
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
                    ScriptMission* mission, ScriptWorldContext* ext_ctx) {
    r.query_stats = {};
    if (!r.program)
        return r.state.context == ScriptContext::Missing ||
               r.state.context == ScriptContext::ExplicitNone;
    Host host(players, timers, types, r.state.bindings, figures, settings, r.query_stats, output,
              event_tick, islands, ext_ctx);
    host.mission = mission;
    return visit_script(*r.program, r.state, arg, host);
}
} // namespace anno::sim
