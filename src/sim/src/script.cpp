#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <set>
#include <tuple>
#include <utility>

#include <anno/formats/bigbrother.hpp>
#include <anno/sim/script.hpp>
namespace anno::sim {
namespace {
namespace bb = formats::bigbrother;
std::string upper(std::string_view s) {
    std::string out(s);
    for (auto& c : out)
        if (c >= 'a' && c <= 'z')
            c = static_cast<char>(c - 'a' + 'A');
    return out;
}
bool relative_asset(std::string_view path) {
    if (path.empty() || path.front() == '/' || path.back() == '/')
        return false;
    std::size_t from = 0;
    for (std::size_t i = 0; i <= path.size(); ++i) {
        if (i < path.size() &&
            (static_cast<unsigned char>(path[i]) < 32 || path[i] == 127 || path[i] == ':'))
            return false;
        if (i == path.size() || path[i] == '/') {
            const auto part = path.substr(from, i - from);
            if (part.empty() || part == "." || part == "..")
                return false;
            from = i + 1;
        }
    }
    return true;
}
std::string portable(std::string_view path) {
    std::string out(path);
    std::replace(out.begin(), out.end(), '\\', '/');
    return out;
}
struct Compiler {
    ScriptProgram p;
    const ScriptEnvironment& env;
    ScriptError error;
    std::uint32_t nodes = 0;
    bool fail(std::size_t at, std::string message) {
        if (error.message.empty())
            error = {static_cast<std::uint32_t>(at), std::move(message)};
        return false;
    }
    bool node(std::size_t at) {
        return ++nodes <= p.limits.nodes || fail(at, "program node limit");
    }
    std::optional<std::uint32_t> symbol(std::string_view name) const {
        for (std::size_t i = 0; i < p.symbols.size(); ++i)
            if (p.symbols[i] == name)
                return static_cast<std::uint32_t>(i);
        return std::nullopt;
    }
    std::optional<std::int32_t> number(std::string_view s, std::size_t at) {
        auto n = bb::to_integer(s);
        if (!n || *n < std::numeric_limits<std::int32_t>::min() ||
            *n > std::numeric_limits<std::int32_t>::max()) {
            fail(at, "expected signed32 integer");
            return std::nullopt;
        }
        return static_cast<std::int32_t>(*n);
    }
    std::optional<std::uint32_t> boolean(const bb::Value& v, std::size_t at) {
        if (v.kind != bb::ValueKind::Bool) {
            fail(at, "expected Boolean");
            return std::nullopt;
        }
        auto s = upper(v.text);
        if (s == "TRUE")
            return 1;
        if (s == "FALSE")
            return 0;
        fail(at, "expected TRUE/FALSE");
        return std::nullopt;
    }
    std::optional<std::uint32_t> mapping(std::string_view name, std::size_t at) {
        name = name.substr(0, name.find('@'));
        for (std::size_t i = 0; i < p.mappings.size(); ++i)
            if (p.mappings[i].offset < at && upper(p.mappings[i].name) == upper(name))
                return static_cast<std::uint32_t>(i);
        fail(at, "unknown player mapping: " + std::string(name));
        return std::nullopt;
    }
    std::optional<std::uint32_t> area(std::string_view name, std::size_t at) {
        for (std::size_t i = 0; i < p.areas.size(); ++i)
            if (p.areas[i].offset < at && upper(p.areas[i].name) == upper(name))
                return static_cast<std::uint32_t>(i);
        fail(at, "unknown area: " + std::string(name));
        return std::nullopt;
    }
    std::optional<std::uint32_t> good(std::string_view name, std::size_t at) {
        for (std::size_t i = 1; i < env.goods_names.size(); ++i)
            if (upper(env.goods_names[i]) == upper(name))
                return static_cast<std::uint32_t>(i);
        fail(at, "unknown good: " + std::string(name));
        return std::nullopt;
    }
    /// The inhabitant levels in the order of the house groups (Data/BGruppen.dat).
    std::optional<std::uint32_t> level(std::string_view name, std::size_t at) {
        static constexpr std::string_view kLevels[]{"PIONIER", "SIEDLER", "BUERGER", "KAUFLEUTE",
                                                    "ADEL"};
        const auto wanted = upper(name);
        if (wanted == "ALL")
            return kScriptAllLevels;
        for (std::uint32_t i = 0; i < std::size(kLevels); ++i)
            if (kLevels[i] == wanted)
                return i;
        fail(at, "unknown inhabitant level: " + std::string(name));
        return std::nullopt;
    }
    /// The figure type of a unit name.
    static std::optional<std::uint32_t> unit(std::string_view name) {
        static constexpr std::pair<std::string_view, std::uint32_t> kUnits[]{
            {"BOGENSCHUETZE", 701},    {"SPIESSTRAEGER", 702}, {"MUSKETENSCHUETZE", 703},
            {"SCHWERTKAEMPFER", 704},  {"KAVALERIE", 705},     {"KATAPULT", 706},
            {"ARMBRUSTSCHUETZE", 709}, {"KANONEN", 710},       {"MOERSER", 711},
            {"BEDIENER", 713},         {"MEDICUS", 716},       {"PIONIER", 717}};
        for (const auto& [n, kind] : kUnits)
            if (n == upper(name))
                return kind;
        return std::nullopt;
    }
    std::optional<std::uint32_t> city_object(std::string_view name, std::size_t at) {
        for (std::size_t i = 0; i < p.city_objects.size(); ++i)
            if (upper(p.city_objects[i].name) == upper(name))
                return static_cast<std::uint32_t>(i);
        fail(at, "unknown city object: " + std::string(name));
        return std::nullopt;
    }
    template <class T>
    static std::optional<std::uint32_t> named(const std::vector<T>& objects,
                                              std::string_view name) {
        for (std::size_t i = 0; i < objects.size(); ++i)
            if (upper(objects[i].name) == upper(name))
                return static_cast<std::uint32_t>(i);
        return std::nullopt;
    }
    std::optional<std::uint32_t> unit_object(std::string_view name, std::size_t at) {
        const auto found = named(p.unit_objects, name);
        if (!found)
            fail(at, "unknown unit object: " + std::string(name));
        return found;
    }
    /// What a script asks of a named unit, building or city. nullopt: not one of these queries.
    std::optional<bool> object_query(const bb::Primary& l, ScriptExpr& e) {
        const auto subject = upper(l.subject), query = upper(l.query);
        const bool object = subject == "OBJECT", bare = !l.arg && !l.value;
        const auto index = [](std::uint32_t& out, std::optional<std::uint32_t> v) {
            if (v)
                out = *v;
            return v.has_value();
        };
        const auto compared = [&] {
            if (!l.value || l.value->kind != bb::ValueKind::Number)
                return fail(l.offset, "expected a number to compare with");
            const auto n = number(l.value->text, l.offset);
            if (!n)
                return false;
            e.value = *n;
            e.compare = l.op == "=="  ? ScriptCompare::Equal
                        : l.op == "<" ? ScriptCompare::Less
                                      : ScriptCompare::Greater;
            return true;
        };
        if (object && query == "KILLED" && bare) {
            if (const auto unit = named(p.unit_objects, l.name)) {
                e.query = ScriptQuery::UnitKilled;
                e.index = *unit;
                return true;
            }
            if (const auto building = named(p.building_objects, l.name)) {
                e.query = ScriptQuery::BuildingKilled;
                e.index = *building;
                return true;
            }
            return std::nullopt; // a city
        }
        if (object && query == "OWNER" && !l.arg && l.op == "==" && l.value &&
            l.value->kind == bb::ValueKind::String) {
            const auto building = named(p.building_objects, l.name);
            if (!building)
                return fail(l.offset, "unknown building object: " + l.name);
            e.query = ScriptQuery::BuildingOwner;
            e.index = *building;
            return index(e.mapping, mapping(l.value->contents(), l.offset));
        }
        if (object && query == "HEALTH" && !l.arg) {
            e.query = ScriptQuery::UnitHealth;
            return index(e.index, unit_object(l.name, l.offset)) && compared();
        }
        if (object && query == "INHABITANTCOUNT" && l.arg) {
            e.query = ScriptQuery::CityInhabitants;
            return index(e.index, city_object(l.name, l.offset)) &&
                   index(e.other, level(*l.arg, l.offset)) && compared();
        }
        if (subject == "AREA" && query == "TOUCHED_BY_OBJECT" && l.arg && !l.value) {
            e.query = ScriptQuery::UnitTouch;
            return index(e.index, area(l.name, l.offset)) &&
                   index(e.other, unit_object(*l.arg, l.offset));
        }
        if (subject == "PLAYER" && query == "WARECOUNT" && l.arg) {
            e.query = ScriptQuery::PlayerGoods;
            return index(e.mapping, mapping(l.name, l.offset)) &&
                   index(e.goods, good(*l.arg, l.offset)) && compared();
        }
        if (subject == "PLAYER" && query == "PAID_TRIBUTE_TO" && l.arg && !l.value) {
            e.query = ScriptQuery::PaidTribute;
            return index(e.mapping, mapping(l.name, l.offset)) &&
                   index(e.other, mapping(*l.arg, l.offset));
        }
        return std::nullopt;
    }
    /// The queries that count something of a player or an area, and WAR_STATUS and MAKES_PROFIT.
    /// nullopt: not one of them.
    std::optional<bool> count_query(const bb::Primary& l, ScriptExpr& e) {
        const auto subject = upper(l.subject), query = upper(l.query);
        const bool of_player = subject == "PLAYER", of_area = subject == "AREA";
        bool compared = true, argument = true;
        if (of_player && query == "INHABITANT_AMOUNT") {
            e.query = ScriptQuery::InhabitantsTotal;
            argument = false;
        } else if (of_player && query == "SHIPCNT") {
            e.query = ScriptQuery::ShipCount;
            argument = false;
        } else if (of_player && query == "MAKES_PROFIT") {
            e.query = ScriptQuery::Profit;
            argument = compared = false;
        } else if (of_player && query == "WAR_STATUS") {
            e.query = ScriptQuery::AtWar;
            compared = false;
        } else if (of_player && query == "SOLDIERCOUNT")
            e.query = ScriptQuery::SoldierCount;
        else if (of_area && query == "SOLDIERCNT_FROM")
            e.query = ScriptQuery::AreaSoldiers;
        else if (of_area && query == "CONTAINS")
            e.query = ScriptQuery::AreaGoods;
        else
            return std::nullopt;
        if (l.arg.has_value() != argument || l.value.has_value() != compared ||
            (compared && l.value->kind != bb::ValueKind::Number))
            return fail(l.offset, "unsupported query: " + bb::describe(l));
        if (compared) {
            const auto n = number(l.value->text, l.offset);
            if (!n)
                return false;
            e.value = *n;
            e.compare = l.op == "=="  ? ScriptCompare::Equal
                        : l.op == "<" ? ScriptCompare::Less
                                      : ScriptCompare::Greater;
        }
        const auto set = [](std::uint32_t& out, const std::optional<std::uint32_t>& v) {
            if (v)
                out = *v;
            return v.has_value();
        };
        if (of_player ? !set(e.mapping, mapping(l.name, l.offset))
                      : !set(e.index, area(l.name, l.offset)))
            return false;
        if (e.query == ScriptQuery::AtWar)
            return set(e.other, mapping(*l.arg, l.offset));
        if (e.query == ScriptQuery::AreaSoldiers)
            return set(e.mapping, mapping(*l.arg, l.offset));
        if (e.query == ScriptQuery::SoldierCount) {
            const auto kind = upper(*l.arg) == "ALL" ? std::optional{kScriptAllLevels}
                                                     : unit(*l.arg);
            return set(e.index, kind) || fail(l.offset, "unknown unit: " + *l.arg);
        }
        if (e.query == ScriptQuery::AreaGoods) {
            if (const auto kind = unit(*l.arg)) {
                e.query = ScriptQuery::AreaUnits;
                e.other = *kind;
                return true;
            }
            return set(e.goods, good(*l.arg, l.offset));
        }
        return true;
    }
    /// The commands of quest log, story, diplomacy and outcome. nullopt: not one of them.
    std::optional<bool> mission_statement(const std::string& name, const bb::Call& c,
                                          std::size_t at, ScriptInstruction& i) {
        // One letter per argument: s a string, n a number, b TRUE/FALSE.
        const auto args = [&](std::string_view kinds) {
            bool same = c.args.size() == kinds.size();
            for (std::size_t k = 0; same && k < kinds.size(); ++k)
                same = c.args[k].kind == (kinds[k] == 's'   ? bb::ValueKind::String
                                          : kinds[k] == 'n' ? bb::ValueKind::Number
                                                            : bb::ValueKind::Bool);
            return same || fail(at, name + " argument types/count");
        };
        const auto text = [&](std::size_t k) { return c.args[k].contents(); };
        const auto set = [](std::uint32_t& out, const std::optional<std::uint32_t>& v) {
            if (v)
                out = *v;
            return v.has_value();
        };
        const auto signed_number = [&](std::size_t k, std::uint32_t& out) {
            const auto n = number(c.args[k].text, at);
            if (n)
                out = std::bit_cast<std::uint32_t>(*n);
            return n.has_value();
        };
        if (name == "QUESTLOG_SHOW") {
            i.action = ScriptAction::QuestShow;
            if (!args("ssb") || !set(i.index, mapping(text(0), at)) ||
                !set(i.value, boolean(c.args[2], at)))
                return false;
            auto key = upper(text(1));
            if (key.empty() || key.size() > 256)
                return fail(at, "invalid quest log key");
            const auto found = std::find(p.quest_keys.begin(), p.quest_keys.end(), key);
            i.other = static_cast<std::uint32_t>(found - p.quest_keys.begin());
            if (found == p.quest_keys.end())
                p.quest_keys.push_back(std::move(key));
            return true;
        }
        if (name == "QUESTLOG_DRAW") {
            i.action = ScriptAction::QuestDraw;
            return args("");
        }
        if (name == "SHOWTEXT" || name == "SHOWMESSAGE") {
            i.action = ScriptAction::ShowText;
            if (!args("s"))
                return false;
            auto asset = portable(text(0));
            if (!relative_asset(asset) || asset.size() > p.limits.asset_bytes)
                return fail(at, "invalid relative text asset");
            i.index = static_cast<std::uint32_t>(p.assets.size());
            p.assets.push_back(std::move(asset));
            return true;
        }
        if (name == "WON" || name == "LOST") {
            i.action = ScriptAction::Outcome;
            i.value = name == "WON" ? 1u : 0u;
            // What the number of the second form means is not known; it does not change who wins.
            return (c.args.size() == 2 ? args("sn") : args("s")) &&
                   set(i.index, mapping(text(0), at));
        }
        if (name == "MINIMAP_ALERT") {
            i.action = ScriptAction::MapAlert;
            return args("nn") && signed_number(0, i.index) && signed_number(1, i.other);
        }
        if (name == "FREEZE_CITY") {
            i.action = ScriptAction::FreezeCity;
            return args("s") && set(i.index, city_object(text(0), at));
        }
        if (name == "PLAYVIDEO") {
            i.action = ScriptAction::PlayVideo;
            if (!args("s"))
                return false;
            auto asset = portable(text(0));
            if (!relative_asset(asset) || asset.size() > p.limits.asset_bytes)
                return fail(at, "invalid relative movie asset");
            i.index = static_cast<std::uint32_t>(p.assets.size());
            p.assets.push_back(std::move(asset));
            return true;
        }
        if (name == "GOTO_SCREEN") {
            i.action = ScriptAction::GotoScreen;
            if (c.args.size() == 2 && c.args[0].kind == bb::ValueKind::String) {
                i.action = ScriptAction::GotoUnit;
                if (!args("sn") || !set(i.index, unit_object(text(0), at)) ||
                    !signed_number(1, i.value))
                    return false;
                return i.value <= 3u || fail(at, "GOTO_SCREEN zoom must be 0..3");
            }
            if (!args("nnn") || !signed_number(0, i.index) || !signed_number(1, i.other) ||
                !signed_number(2, i.value))
                return false;
            return i.value <= 3u || fail(at, "GOTO_SCREEN zoom must be 0..3");
        }
        if (name == "SET_DIPLOMACY") {
            i.action = ScriptAction::Diplomacy;
            if (!args("ssn") || !set(i.index, mapping(text(0), at)) ||
                !set(i.other, mapping(text(1), at)) || !signed_number(2, i.value))
                return false;
            // Negative values are war, 0 and above peace.
            const auto value = std::bit_cast<std::int32_t>(i.value);
            return (value >= -128 && value <= 127) ||
                   fail(at, "SET_DIPLOMACY value must be -128..127");
        }
        if (name == "SET_PROFILE") {
            i.action = ScriptAction::CombatProfile;
            if (c.args.size() == 3 && c.args[1].kind == bb::ValueKind::String &&
                upper(text(1)) != "COMPCAPS_KAMPFTYP")
                return fail(at, "unsupported SET_PROFILE parameter: " + std::string(text(1)));
            if (!args("ssn") || !set(i.index, mapping(text(0), at)) || !signed_number(2, i.value))
                return false;
            return i.value <= 15u || fail(at, "COMPCAPS_KAMPFTYP must be 0..15");
        }
        if (name == "SETWARELOG") {
            i.action = ScriptAction::TradeLogClear;
            if (!args("ssss") || !set(i.index, mapping(text(0), at)) ||
                !set(i.other, mapping(text(1), at)) || !set(i.goods, good(text(2), at)))
                return false;
            return upper(text(3)) == "CLEAR" || fail(at, "unsupported SETWARELOG operation");
        }
        if (name == "SET_FOR_BUY") {
            i.action = ScriptAction::BuyOffer;
            if (!args("ssn") || !set(i.goods, good(text(0), at)) ||
                !set(i.index, mapping(text(1), at)) || !signed_number(2, i.value))
                return false;
            return (i.value >= 1u && i.value <= 100000u) || fail(at, "SET_FOR_BUY amount");
        }
        if (name == "ATTACK_AREA") {
            i.action = ScriptAction::AttackArea;
            return args("ss") && set(i.index, mapping(text(0), at)) &&
                   set(i.other, area(text(1), at));
        }
        if (name == "BEAMDOWN") {
            i.action = ScriptAction::BeamDown;
            return args("s") && set(i.index, area(text(0), at));
        }
        if (name == "BEAMUP") {
            i.action = ScriptAction::BeamUp;
            return args("s") && set(i.index, area(text(0), at));
        }
        if (name == "SET_UNIT_VISIBLE") {
            i.action = ScriptAction::ShowUnit;
            return args("sb") && set(i.index, unit_object(text(0), at)) &&
                   set(i.value, boolean(c.args[1], at));
        }
        if (name == "MOVE_UNIT") {
            i.action = ScriptAction::MoveUnit;
            return args("ss") && set(i.index, unit_object(text(0), at)) &&
                   set(i.other, area(text(1), at));
        }
        if (name == "ASSIGN_OBJECT") {
            i.action = ScriptAction::AssignUnit;
            return args("ss") && set(i.index, unit_object(text(0), at)) &&
                   set(i.other, mapping(text(1), at));
        }
        if (name == "CHEAT") {
            i.action = ScriptAction::GiveGoods;
            if (!args("ssn") || !set(i.index, city_object(text(0), at)) ||
                !set(i.goods, good(text(1), at)) || !signed_number(2, i.value))
                return false;
            const auto tons = std::bit_cast<std::int32_t>(i.value);
            return (tons >= -100000 && tons <= 100000) || fail(at, "CHEAT amount");
        }
        if (name == "SETTRIBUTE") {
            i.action = ScriptAction::Tribute;
            ScriptTribute t;
            if (!args("ssnsnsn") || !set(t.receiver, mapping(text(0), at)) ||
                !set(t.payer, mapping(text(1), at)) || !signed_number(2, t.gold))
                return false;
            for (const auto& [k, goods, tons] :
                 {std::tuple{std::size_t{3}, &t.goods_a, &t.tons_a}, {5, &t.goods_b, &t.tons_b}}) {
                if (upper(text(k)) == "CLEAR")
                    continue;
                if (!set(*goods, good(text(k), at)) || !signed_number(k + 1, *tons))
                    return false;
            }
            if (t.gold > 0x7fffffffu || t.tons_a > 100000u || t.tons_b > 100000u)
                return fail(at, "SETTRIBUTE amount");
            i.index = static_cast<std::uint32_t>(p.tributes.size());
            p.tributes.push_back(t);
            return true;
        }
        return std::nullopt;
    }
    bool statement(const bb::Statement& st, std::vector<ScriptInstruction>& out) {
        const auto at = bb::offset_of(st);
        if (!node(at))
            return false;
        ScriptInstruction i;
        i.offset = static_cast<std::uint32_t>(at);
        if (const auto* a = std::get_if<bb::Assign>(&st)) {
            auto s = symbol(a->name);
            auto b = boolean(a->value, at);
            if (!s)
                return fail(at, "unknown signal: " + a->name);
            if (!b)
                return false;
            i.index = *s;
            i.value = *b;
        } else {
            const auto& c = std::get<bb::Call>(st);
            const auto name = upper(c.name);
            if (name == "SETCONSTRUCTION_DRAWSTATE" || name == "SETCONSTRUCTION_DRAWSTATE_ALL") {
                const bool all = name == "SETCONSTRUCTION_DRAWSTATE_ALL";
                if (c.args.size() != (all ? 2u : 3u) || c.args[0].kind != bb::ValueKind::String)
                    return fail(at, "permission action argument types/count");
                std::string lookup(c.args[0].contents());
                lookup.resize(lookup.find('@') == std::string::npos ? lookup.size()
                                                                    : lookup.find('@'));
                auto mapped =
                    std::find_if(p.mappings.begin(), p.mappings.end(), [&](const auto& m) {
                        return m.offset < at && upper(m.name) == upper(lookup);
                    });
                if (mapped == p.mappings.end())
                    return fail(at, "unknown player mapping: " + lookup);
                i.index = static_cast<std::uint32_t>(mapped - p.mappings.begin());
                i.action = all ? ScriptAction::PermissionAll : ScriptAction::Permission;
                if (!all) {
                    if (c.args[1].kind != bb::ValueKind::String)
                        return fail(at, "expected quoted type id");
                    auto n = bb::to_integer(c.args[1].contents());
                    if (!n || *n < 0 ||
                        static_cast<std::uint64_t>(*n) >= std::numeric_limits<std::uint32_t>::max())
                        return fail(at, "invalid type id");
                    i.type = TypeId{static_cast<std::uint32_t>(*n)};
                    if (std::find(env.types.begin(), env.types.end(), i.type) == env.types.end())
                        return fail(at, "unknown construction type");
                }
                auto b = boolean(c.args.back(), at);
                if (!b)
                    return false;
                i.value = *b;
            } else if (name == "PLAYWAVE") {
                if (c.args.size() != 1 || c.args[0].kind != bb::ValueKind::String)
                    return fail(at, "wave action requires one quoted asset");
                if (!env.asset_namespace)
                    return fail(at, "wave action requires scenario asset namespace");
                auto asset = portable(c.args[0].contents());
                if (!relative_asset(asset))
                    return fail(at, "invalid relative wave asset");
                if (p.asset_namespace.size() + 1 + asset.size() > p.limits.asset_bytes)
                    return fail(at, "wave asset reference exceeds limit");
                i.action = ScriptAction::PlayWave;
                i.index = static_cast<std::uint32_t>(p.assets.size());
                p.assets.push_back(std::move(asset));
            } else if (name == "MONEY_ADD") {
                if (c.args.size() != 2 || c.args[0].kind != bb::ValueKind::String ||
                    c.args[1].kind != bb::ValueKind::Number)
                    return fail(at, "money action argument types/count");
                auto lookup = std::string(c.args[0].contents());
                lookup.resize(lookup.find('@') == std::string::npos ? lookup.size()
                                                                    : lookup.find('@'));
                auto mapped =
                    std::find_if(p.mappings.begin(), p.mappings.end(), [&](const auto& m) {
                        return m.offset < at && upper(m.name) == upper(lookup);
                    });
                if (mapped == p.mappings.end())
                    return fail(at, "unknown player mapping: " + lookup);
                auto amount = number(c.args[1].text, at);
                if (!amount)
                    return false;
                i.action = ScriptAction::MoneyAdd;
                i.index = static_cast<std::uint32_t>(mapped - p.mappings.begin());
                i.value = std::bit_cast<std::uint32_t>(*amount);
            } else if (name == "TIMER_SET" || name == "TIMER_START" || name == "TIMER_STOP") {
                const bool set = name == "TIMER_SET";
                if (c.args.size() != (set ? 2u : 1u) || c.args[0].kind != bb::ValueKind::Number)
                    return fail(at, "timer action argument types/count");
                auto n = number(c.args[0].text, at);
                if (!n || *n < 0 || static_cast<std::uint32_t>(*n) >= env.timer_count)
                    return fail(at, "timer index out of range");
                i.index = static_cast<std::uint32_t>(*n);
                i.action = set                     ? ScriptAction::TimerSet
                           : name == "TIMER_START" ? ScriptAction::TimerStart
                                                   : ScriptAction::TimerStop;
                if (set) {
                    if (c.args[1].kind != bb::ValueKind::Number)
                        return fail(at, "expected timer seconds");
                    auto seconds = number(c.args[1].text, at);
                    if (!seconds)
                        return false;
                    i.value = static_cast<std::uint32_t>(*seconds);
                }
            } else if (env.extended) {
                static constexpr std::array<std::string_view, 38> kExtActions{
                    "QUESTLOG_SHOW",   "QUESTLOG_DRAW",       "SHOWTEXT",
                    "SHOWMESSAGE",     "PLAYVIDEO",           "MINIMAP_ALERT",
                    "GOTO_SCREEN",     "WON",                 "LOST",
                    "SET_DIPLOMACY",   "ADD_DIPLOMACY",       "SET_UNIT_VISIBLE",
                    "ASSIGN_OBJECT",   "ASSIGN_ALL_SOLDIERS", "ASSIGN_ALL_SHIPS",
                    "ATTACK_AREA",     "ATTACK_OBJECT",       "MOVE_UNIT",
                    "WAKEUP",          "FREEZE_CITY",         "SET_PROFILE",
                    "SET_FOR_BUY",     "SET_FOR_SELL",        "SETWARELOG",
                    "SETTRIBUTE",      "CHEAT",               "ADD_HEALTH",
                    "SUB_HEALTH",      "ADD_SCORE",           "SET_PIONIER_ITEM",
                    "BEAMUP",          "BEAMDOWN",            "KILLPLAYER",
                    "DISASTER_AT",     "MONEY_SET",           "UPGRADE_ENABLE",
                    "SET_REBELLION",   "CAMERA_MEMORY"};
                const bool known =
                    std::find(kExtActions.begin(), kExtActions.end(), name) != kExtActions.end() ||
                    name == "CAMERA_RECALL";
                if (!known)
                    return fail(at, "unsupported action: " + name);
                ScriptExtCall call;
                call.name = name;
                call.offset = static_cast<std::uint32_t>(at);
                call.args.reserve(c.args.size());
                for (const auto& arg_v : c.args) {
                    ScriptExtArg ea;
                    if (arg_v.kind == bb::ValueKind::Bool) {
                        ea.kind = ScriptExtArg::Kind::Bool;
                        auto b = boolean(arg_v, at);
                        if (!b)
                            return false;
                        ea.number = static_cast<std::int32_t>(*b);
                        ea.text = upper(arg_v.text);
                    } else if (arg_v.kind == bb::ValueKind::Number) {
                        ea.kind = ScriptExtArg::Kind::Number;
                        auto n = number(arg_v.text, at);
                        if (!n)
                            return false;
                        ea.number = *n;
                        ea.text = arg_v.text;
                    } else {
                        ea.kind = ScriptExtArg::Kind::String;
                        ea.text = std::string(arg_v.contents());
                    }
                    call.args.push_back(std::move(ea));
                }
                if (name == "QUESTLOG_SHOW" && call.args.size() >= 2u) {
                    const auto key = upper(call.args[1].text);
                    if (std::find(p.quest_keys.begin(), p.quest_keys.end(), key) ==
                        p.quest_keys.end())
                        p.quest_keys.push_back(key);
                }
                i.action = ScriptAction::ExtendedCall;
                i.index = static_cast<std::uint32_t>(p.ext_calls.size());
                p.ext_calls.push_back(std::move(call));
            } else if (const auto mission = mission_statement(name, c, at, i)) {
                if (!*mission)
                    return false;
            } else
                return fail(at, "unsupported action: " + name);
        }
        out.push_back(i);
        return true;
    }
    bool block(const std::vector<bb::Statement>& statements, const std::set<std::size_t>& lost,
               std::vector<ScriptInstruction>& out) {
        for (const auto& s : statements)
            if (!lost.contains(bb::offset_of(s)) && !statement(s, out))
                return false;
        return true;
    }
    std::optional<std::uint32_t> expr(const bb::Grouped& g, std::uint32_t depth) {
        if (depth > p.limits.depth || !node(g.leaf ? g.leaf->offset : 0)) {
            fail(0, "expression depth/node limit");
            return std::nullopt;
        }
        ScriptExpr e;
        if (g.leaf) {
            const auto& l = *g.leaf;
            e.offset = static_cast<std::uint32_t>(l.offset);
            if (!l.subject.empty()) {
                if (!env.extended) {
                    const auto query = upper(l.query);
                    if (const auto counted = count_query(l, e)) {
                        if (!*counted)
                            return std::nullopt;
                        p.expressions.push_back(e);
                        return static_cast<std::uint32_t>(p.expressions.size() - 1);
                    }
                    if (const auto asked = object_query(l, e)) {
                        if (!*asked)
                            return std::nullopt;
                        p.expressions.push_back(e);
                        return static_cast<std::uint32_t>(p.expressions.size() - 1);
                    }
                    if (upper(l.subject) == "OBJECT" && query == "KILLED" && !l.arg && !l.value) {
                        auto object =
                            std::find_if(p.city_objects.begin(), p.city_objects.end(),
                                         [&](const auto& o) { return upper(o.name) == upper(l.name); });
                        if (object == p.city_objects.end()) {
                            fail(l.offset, "unknown city object: " + l.name);
                            return std::nullopt;
                        }
                        e.query = ScriptQuery::CityKilled;
                        e.index = static_cast<std::uint32_t>(object - p.city_objects.begin());
                        p.expressions.push_back(e);
                        return static_cast<std::uint32_t>(p.expressions.size() - 1);
                    }
                    if (upper(l.subject) == "PLAYER" && query == "DEAD" && !l.arg && !l.value) {
                        const auto player = mapping(l.name, l.offset);
                        if (!player)
                            return std::nullopt;
                        e.query = ScriptQuery::PlayerDead;
                        e.mapping = *player;
                        p.expressions.push_back(e);
                        return static_cast<std::uint32_t>(p.expressions.size() - 1);
                    }
                    const bool inhabitants =
                        upper(l.subject) == "PLAYER" && query == "INHABITANTCOUNT";
                    const bool bought = upper(l.subject) == "PLAYER" && query == "BOUGHT";
                    const bool wares = upper(l.subject) == "OBJECT" && query == "WARECOUNT";
                    if ((inhabitants || bought || wares) && l.arg && l.value &&
                        l.value->kind == bb::ValueKind::Number) {
                        const auto n = number(l.value->text, l.offset);
                        if (!n)
                            return std::nullopt;
                        e.value = *n;
                        e.compare = l.op == "=="  ? ScriptCompare::Equal
                                    : l.op == "<" ? ScriptCompare::Less
                                                  : ScriptCompare::Greater;
                        std::optional<std::uint32_t> goods, player;
                        if (wares) {
                            const auto object = std::find_if(
                                p.city_objects.begin(), p.city_objects.end(),
                                [&](const auto& o) { return upper(o.name) == upper(l.name); });
                            if (object == p.city_objects.end()) {
                                fail(l.offset, "unknown city object: " + l.name);
                                return std::nullopt;
                            }
                            e.query = ScriptQuery::WareCount;
                            e.index = static_cast<std::uint32_t>(object - p.city_objects.begin());
                            goods = good(*l.arg, l.offset);
                        } else {
                            player = mapping(l.name, l.offset);
                            if (!player)
                                return std::nullopt;
                            e.mapping = *player;
                        }
                        if (inhabitants) {
                            const auto group = level(*l.arg, l.offset);
                            if (!group)
                                return std::nullopt;
                            e.query = ScriptQuery::Inhabitants;
                            e.index = *group;
                        } else if (bought) {
                            const auto cut = l.arg->find('@');
                            if (cut == std::string::npos) {
                                fail(l.offset, "BOUGHT requires player@good");
                                return std::nullopt;
                            }
                            const auto seller = mapping(*l.arg, l.offset);
                            goods = good(std::string_view(*l.arg).substr(cut + 1), l.offset);
                            if (!seller)
                                return std::nullopt;
                            e.query = ScriptQuery::Bought;
                            e.other = *seller;
                        }
                        if (!inhabitants) {
                            if (!goods)
                                return std::nullopt;
                            e.goods = *goods;
                        }
                        p.expressions.push_back(e);
                        return static_cast<std::uint32_t>(p.expressions.size() - 1);
                    }
                    if (upper(l.subject) != "AREA" || !l.arg || l.value ||
                        (query != "TOUCHED_BY_SHIP_FROM" && query != "TOUCHED_BY_SOLDIER_FROM" &&
                         query != "TOUCHED_BY_SOLDIERS_FROM")) {
                        fail(l.offset, "unsupported query: " + bb::describe(l));
                        return std::nullopt;
                    }
                    auto area = std::find_if(p.areas.begin(), p.areas.end(), [&](const auto& a) {
                        return a.offset < l.offset && upper(a.name) == upper(l.name);
                    });
                    const auto goods =
                        std::find_if(env.goods_names.begin(), env.goods_names.end(),
                                     [&](auto name) { return upper(name) == upper(*l.arg); });
                    if (l.arg->find_first_of("@:") != std::string::npos ||
                        (goods != env.goods_names.end() && goods != env.goods_names.begin())) {
                        fail(l.offset, "unsupported area cargo qualifier");
                        return std::nullopt;
                    }
                    auto mapping =
                        std::find_if(p.mappings.begin(), p.mappings.end(), [&](const auto& m) {
                            return m.offset < l.offset && upper(m.name) == upper(*l.arg);
                        });
                    if (area == p.areas.end() || mapping == p.mappings.end()) {
                        fail(l.offset, "unknown area or player mapping");
                        return std::nullopt;
                    }
                    e.query = query == "TOUCHED_BY_SHIP_FROM" ? ScriptQuery::ShipTouch
                                                              : ScriptQuery::SoldierTouch;
                    e.index = static_cast<std::uint32_t>(area - p.areas.begin());
                    e.mapping = static_cast<std::uint32_t>(mapping - p.mappings.begin());
                    p.expressions.push_back(e);
                    return static_cast<std::uint32_t>(p.expressions.size() - 1);
                }
                const auto subj = upper(l.subject);
                const auto query = upper(l.query);
                // Extended mode: validate all shipped AREA / OBJECT / PLAYER queries.
                static constexpr std::array<std::string_view, 11> kAreaQueries{
                    "TOUCHED_BY_SHIP_FROM",  "TOUCHED_BY_SOLDIER_FROM",
                    "TOUCHED_BY_SOLDIERS_FROM", "TOUCHED_BY_OBJECT",
                    "TOUCHED_BY_CONSTRUCTION",  "TOUCHED_BY_ANYCITY",
                    "TOUCHED_BY_ANYSHIP",    "TOUCHED_BY_ANYSOLDIER",
                    "CONTAINS",              "SHIPCNT_FROM",
                    "SOLDIERCNT_FROM"};
                static constexpr std::array<std::string_view, 6> kObjQueries{
                    "KILLED", "OWNER", "HEALTH", "INHABITANTCOUNT", "WARECOUNT", "CONTAINS"};
                static constexpr std::array<std::string_view, 19> kPlayerQueries{
                    "DEAD",               "INHABITANTCOUNT",   "INHABITANT_AMOUNT",
                    "WARECOUNT",          "SHIPCNT",           "SOLDIERCOUNT",
                    "WAR_STATUS",         "HANDELSPAKT_STATUS","KRIEGSPAKT_STATUS",
                    "BOUGHT",             "SOLD",              "MAKES_PROFIT",
                    "MAKES_LOSS",         "PAID_TRIBUTE_TO",   "SHIPLOST",
                    "SOLDIERLOST",        "MONEY",             "CONSTRUCTIONCOUNT",
                    "HAS_CONSTRUCTION"};
                const bool ok_q =
                    (subj == "AREA" &&
                     std::find(kAreaQueries.begin(), kAreaQueries.end(), query) !=
                         kAreaQueries.end()) ||
                    (subj == "OBJECT" &&
                     std::find(kObjQueries.begin(), kObjQueries.end(), query) !=
                         kObjQueries.end()) ||
                    (subj == "PLAYER" &&
                     std::find(kPlayerQueries.begin(), kPlayerQueries.end(), query) !=
                         kPlayerQueries.end());
                if (!ok_q) {
                    fail(l.offset, "unsupported query: " + bb::describe(l));
                    return std::nullopt;
                }
                ScriptExtQuery eq;
                eq.subject = subj;
                eq.name = upper(l.name);
                eq.query = query;
                if (l.arg)
                    eq.arg = upper(*l.arg);
                eq.offset = static_cast<std::uint32_t>(l.offset);
                if (l.value) {
                    if (l.value->kind == bb::ValueKind::String) {
                        eq.has_str_value = true;
                        eq.str_value = upper(l.value->contents());
                        e.compare = ScriptCompare::Truth;
                    } else if (l.value->kind == bb::ValueKind::Bool) {
                        auto b = boolean(*l.value, l.offset);
                        if (!b)
                            return std::nullopt;
                        e.value = static_cast<std::int32_t>(*b);
                        e.compare = ScriptCompare::Equal;
                    } else {
                        auto n = number(l.value->text, l.offset);
                        if (!n)
                            return std::nullopt;
                        e.value = *n;
                        e.compare = l.op == "=="  ? ScriptCompare::Equal
                                    : l.op == "<" ? ScriptCompare::Less
                                                  : ScriptCompare::Greater;
                    }
                } else {
                    e.compare = ScriptCompare::Truth;
                }
                e.query = ScriptQuery::ExtendedQuery;
                e.index = static_cast<std::uint32_t>(p.ext_queries.size());
                p.ext_queries.push_back(std::move(eq));
                p.expressions.push_back(e);
                return static_cast<std::uint32_t>(p.expressions.size() - 1);
            }
            const auto token = upper(l.name);
            const auto suffix = token.starts_with("TIMER_") ? std::string_view(token).substr(6)
                                                            : std::string_view{};
            const auto timer = bb::to_integer(suffix);
            const bool timer_builtin = timer && *timer >= 0 &&
                                       static_cast<std::uint64_t>(*timer) < env.timer_count &&
                                       std::to_string(*timer) == suffix;
            if (token == "PLAYTIME")
                e.query = ScriptQuery::Playtime;
            else if (timer_builtin) {
                e.query = ScriptQuery::Timer;
                e.index = static_cast<std::uint32_t>(*timer);
            } else if (auto signal = symbol(l.name))
                e.index = *signal;
            else {
                fail(l.offset, "unknown signal/query: " + l.name);
                return std::nullopt;
            }
            if (l.value) {
                if (e.query == ScriptQuery::Signal) {
                    if (l.op != "==") {
                        fail(l.offset, "Boolean comparison requires ==");
                        return std::nullopt;
                    }
                    auto b = boolean(*l.value, l.offset);
                    if (!b)
                        return std::nullopt;
                    e.value = static_cast<std::int32_t>(*b);
                } else {
                    if (l.value->kind != bb::ValueKind::Number) {
                        fail(l.offset, "numeric comparison required");
                        return std::nullopt;
                    }
                    auto n = number(l.value->text, l.offset);
                    if (!n)
                        return std::nullopt;
                    e.value = *n;
                }
                e.compare = l.op == "=="  ? ScriptCompare::Equal
                            : l.op == "<" ? ScriptCompare::Less
                                          : ScriptCompare::Greater;
            } else if (e.query != ScriptQuery::Signal) {
                fail(l.offset, "numeric query requires comparison");
                return std::nullopt;
            }
        } else {
            e.kind =
                g.connective == bb::Connective::And ? ScriptExpr::Kind::And : ScriptExpr::Kind::Or;
            auto a = expr(g.operands[0], depth + 1);
            if (!a)
                return std::nullopt;
            auto b = expr(g.operands[1], depth + 1);
            if (!b)
                return std::nullopt;
            e.left = *a;
            e.right = *b;
        }
        p.expressions.push_back(e);
        return static_cast<std::uint32_t>(p.expressions.size() - 1);
    }
};
struct Evaluation {
    bool truth = false, suppressed = false, ok = true;
};
Evaluation eval(const ScriptProgram& p, const ScriptState& s, std::uint32_t n, ScriptHost& host,
                ScriptWork& w) {
    if (!w.consume())
        return {false, false, false};
    const auto& e = p.expressions[n];
    if (e.kind != ScriptExpr::Kind::Leaf) {
        auto a = eval(p, s, e.left, host, w);
        if (!a.ok)
            return a;
        if (e.kind == ScriptExpr::Kind::And && !a.truth)
            return {false, true, true};
        auto b = eval(p, s, e.right, host, w);
        if (!b.ok)
            return b;
        return {e.kind == ScriptExpr::Kind::And ? a.truth && b.truth : a.truth || b.truth, false,
                true};
    }
    if (e.query == ScriptQuery::ShipTouch || e.query == ScriptQuery::SoldierTouch) {
        bool result = false;
        const bool ok =
            host.touch(p.areas[e.index], e.mapping, e.query == ScriptQuery::ShipTouch, w, result);
        return {result, false, ok};
    }
    if (e.query == ScriptQuery::CityKilled) {
        const auto& object = p.city_objects[e.index];
        bool result = false;
        const bool ok = host.city_killed(object.island, object.city, result);
        return {result, false, ok};
    }
    std::int64_t value = 0;
    if (e.query == ScriptQuery::ExtendedQuery) {
        std::int32_t answer = 0;
        if (!host.ext_query(p, p.ext_queries[e.index], w, answer))
            return {false, false, false};
        value = answer;
    } else if (e.query >= ScriptQuery::Inhabitants) {
        if (!host.mission_query(p, e, w, value))
            return {false, false, false};
    } else {
        value = e.query == ScriptQuery::Signal     ? s.signals[e.index]
                : e.query == ScriptQuery::Playtime ? std::bit_cast<std::int32_t>(s.last_arg) / 500
                                                   : static_cast<std::int32_t>(
                                                         host.timer_seconds(e.index));
    }
    bool b = false;
    switch (e.compare) {
    case ScriptCompare::Truth:
        b = value != 0;
        break;
    case ScriptCompare::Equal:
        b = value == e.value;
        break;
    case ScriptCompare::Less:
        b = value < e.value;
        break;
    case ScriptCompare::Greater:
        b = value > e.value;
        break;
    }
    return {b, false, true};
}
} // namespace
formats::Result<ScriptProgram, ScriptError>
compile_script(std::string source, const ScriptEnvironment& env, ScriptLimits limits) {
    if (limits.source_bytes == 0 || limits.source_bytes > 1048576 ||
        source.size() > limits.source_bytes || limits.nodes == 0 || limits.nodes > 65536 ||
        limits.depth == 0 || limits.depth > 128 || limits.work == 0 || limits.work > 10000000 ||
        limits.asset_bytes == 0 || limits.asset_bytes > 65536)
        return ScriptError{0, "invalid script limits/source size"};
    if (env.asset_namespace &&
        (env.asset_namespace->size() > 65536 || !relative_asset(portable(*env.asset_namespace))))
        return ScriptError{0, "invalid scenario asset namespace"};
    // Normalize only grammar keywords, preserving symbol/string bytes and offsets.
    const formats::ByteBuffer original_bytes(source.begin(), source.end());
    auto tokens = bb::lex(original_bytes);
    if (!tokens)
        return ScriptError{static_cast<std::uint32_t>(tokens.error().offset),
                           tokens.error().text()};
    std::string grammar = source;
    const std::set<std::string> keywords{"SET", "IF", "THEN", "ELSE", "INITBLOCK", "TRUE", "FALSE"};
    std::set<std::string> sections;
    for (const auto& token : tokens.value()) {
        auto name = upper(token.text);
        if (token.kind == bb::TokenKind::Section) {
            if (!sections.insert(name).second)
                return ScriptError{static_cast<std::uint32_t>(token.offset),
                                   "duplicate script section: " + name};
            grammar.replace(token.offset, token.text.size(), name);
        } else if (token.kind == bb::TokenKind::Name && keywords.contains(name))
            grammar.replace(token.offset, token.text.size(), name);
    }
    for (const auto& section : bb::known_sections())
        if (!sections.contains(std::string(section.name)))
            return ScriptError{0, "missing required script section: " + std::string(section.name)};
    const formats::ByteBuffer grammar_bytes(grammar.begin(), grammar.end());
    auto ast = bb::parse(
        grammar_bytes, {.max_condition_depth = limits.depth, .allow_duplicate_object_names = true});
    if (!ast)
        return ScriptError{static_cast<std::uint32_t>(ast.error().offset), ast.error().text()};
    Compiler c{{}, env, {}, 0};
    c.p.source = std::move(source);
    c.p.limits = limits;
    c.p.extended = env.extended;
    if (env.asset_namespace)
        c.p.asset_namespace = portable(*env.asset_namespace);
    const auto& a = ast.value();
    c.p.kernel_empty = a.kernel.empty();
    for (const auto& section : a.sections)
        if (section.kind == bb::SectionKind::Unknown)
            c.fail(0, "unsupported section: " + section.name);
    for (const auto& object : a.objects) {
        if (!c.node(object.offset))
            break;
        const auto kind = upper(object.kind);
        if ((kind == "OBJECT_FIGUR" && object.numbers.size() == 1) ||
            (kind == "OBJECT_ANLAGE" && object.numbers.size() == 3)) {
            std::int32_t n[3]{};
            bool ok = true;
            for (std::size_t i = 0; ok && i < object.numbers.size(); ++i) {
                const auto value = c.number(object.numbers[i], object.offset);
                ok = value && (*value >= 0 || c.fail(object.offset, "negative object number"));
                n[i] = value.value_or(0);
            }
            if (!ok)
                break;
            if (kind == "OBJECT_FIGUR")
                c.p.unit_objects.push_back({object.name, static_cast<std::uint32_t>(n[0])});
            else
                c.p.building_objects.push_back(
                    {object.name, n[0], n[1], TypeId{static_cast<std::uint32_t>(n[2])}});
            continue;
        }
        if (upper(object.kind) != "OBJECT_STADT" || object.numbers.size() != 1) {
            c.fail(object.offset, "unsupported object definition: " + object.kind);
            break;
        }
        auto value = c.number(object.numbers.front(), object.offset);
        if (!value)
            break;
        // AnnoScene 0x100236b6: low-word store; 0x100118a7/0x100118bc: byte pair.
        const auto packed = static_cast<std::uint32_t>(*value) & 0xffffu;
        c.p.city_objects.push_back({object.name, IslandId{packed & 0xffu}, CityNo{packed >> 8}});
    }
    for (const auto& area : a.areas) {
        if (!c.node(area.offset) || area.corners.size() != 4) {
            c.fail(area.offset, "area requires four signed32 endpoints");
            break;
        }
        ScriptArea out;
        out.name = area.name;
        out.offset = static_cast<std::uint32_t>(area.offset);
        std::int32_t* endpoints[]{&out.y0, &out.x0, &out.x1, &out.y1};
        for (std::size_t i = 0; i < 4; ++i) {
            auto value = c.number(area.corners[i], area.offset);
            if (value)
                *endpoints[i] = *value;
        }
        c.p.areas.push_back(std::move(out));
    }
    c.p.symbols.push_back("SCHUETTIINITSIG");
    c.p.initial.push_back(1);
    for (const auto& m : a.players) {
        if (!c.node(m.offset))
            break;
        auto slot = c.number(m.slot, m.offset);
        if (!slot || *slot < 0 || static_cast<std::uint32_t>(*slot) >= env.player_slots) {
            c.fail(m.offset, "mapped player slot out of range");
            break;
        }
        c.p.mappings.push_back(
            {m.name, static_cast<std::uint32_t>(*slot), static_cast<std::uint32_t>(m.offset)});
    }
    std::set<std::size_t> lost;
    for (const auto& r : bb::read_on(a)) {
        if (!r.end)
            c.fail(bb::offset_of(*r.statement), "unterminated read-on statement");
        for (const auto* statement : r.lost)
            lost.insert(bb::offset_of(*statement));
    }
    for (const auto& item : a.kernel) {
        if (!c.error.message.empty())
            break;
        if (const auto* set = std::get_if<bb::Assign>(&item)) {
            if (!c.node(set->offset))
                break;
            if (c.symbol(set->name)) {
                c.fail(set->offset, "duplicate signal: " + set->name);
                break;
            }
            auto value = c.boolean(set->value, set->offset);
            if (!value)
                break;
            c.p.symbols.push_back(set->name);
            c.p.initial.push_back(static_cast<std::uint8_t>(*value));
        } else if (const auto* init = std::get_if<bb::InitBlock>(&item)) {
            if (!c.block(init->body, lost, c.p.init))
                break;
        } else {
            const auto& iff = std::get<bb::If>(item);
            ScriptIf i;
            i.offset = static_cast<std::uint32_t>(iff.offset);
            auto condition = c.expr(bb::grouped(iff.condition), 1);
            if (!condition)
                break;
            i.condition = *condition;
            if (!c.node(iff.offset) || !c.block(iff.then_block, lost, i.yes) ||
                !c.block(iff.else_block, lost, i.no))
                break;
            c.p.branches.push_back(std::move(i));
        }
    }
    for (const auto& signal : a.signals) {
        auto s = c.symbol(signal.name);
        if (!s) {
            c.fail(signal.offset, "unknown restored signal: " + signal.name);
            break;
        }
        c.p.initial[*s] = signal.value ? 1 : 0;
    }
    if (!c.error.message.empty())
        return std::move(c.error);
    return std::move(c.p);
}
bool ScriptWork::consume() {
    if (remaining == 0) {
        exhausted = true;
        return false;
    }
    --remaining;
    ++used;
    return true;
}
ScriptState make_script_state(const ScriptProgram& p) {
    ScriptState s;
    s.context = ScriptContext::Pending;
    s.signals = p.initial;
    return s;
}
std::uint32_t script_visits(std::uint32_t arg, std::uint32_t count) {
    const auto n = std::bit_cast<std::int32_t>(arg * count + 125u);
    const auto q = n / 250;
    return q < 0 || static_cast<std::uint32_t>(q) > count ? count : static_cast<std::uint32_t>(q);
}
bool visit_script(const ScriptProgram& p, ScriptState& state, std::uint32_t arg, ScriptHost& host) {
    if (state.context == ScriptContext::Missing || state.context == ScriptContext::ExplicitNone)
        return true;
    if (state.context == ScriptContext::Fault || state.context == ScriptContext::Unsupported)
        return false;
    const bool pending = state.context == ScriptContext::Pending;
    auto invalid = [&] {
        state.context = ScriptContext::Fault;
        state.fault = ScriptFault::InvalidState;
        state.last_arg = arg;
        return false;
    };
    if (p.policy != kScriptPolicy || state.signals.size() != p.symbols.size() ||
        state.bindings.size() != p.mappings.size() ||
        (!p.branches.empty() && state.cursor >= p.branches.size()) ||
        (p.branches.empty() && state.cursor != 0) ||
        std::any_of(state.signals.begin(), state.signals.end(), [](auto b) { return b > 1; }))
        return invalid();
    const auto count = script_visits(arg, static_cast<std::uint32_t>(p.branches.size()));
    if (!pending && count == 0) {
        state.last_arg = arg;
        state.last_work = 0;
        return true;
    }
    auto staged = state;
    staged.last_arg = arg;
    ScriptWork work{p.limits.work, 0};
    ScriptFault fault = ScriptFault::Host;
    std::uint32_t offset = 0;
    if (!host.begin()) {
        host.rollback();
        state.last_arg = arg;
        state.last_work = 0;
        state.context = ScriptContext::Fault;
        state.fault = fault;
        return false;
    }
    auto block = [&](const auto& instructions) {
        for (const auto& i : instructions) {
            offset = i.offset;
            if (!work.consume()) {
                fault = ScriptFault::Budget;
                return false;
            }
            if (i.action == ScriptAction::Assign)
                staged.signals[i.index] = static_cast<std::uint8_t>(i.value);
            else if (i.action == ScriptAction::Permission ||
                     i.action == ScriptAction::PermissionAll) {
                if (!host.permission(i.index, i.type, i.value,
                                     i.action == ScriptAction::PermissionAll, work)) {
                    fault = work.exhausted ? ScriptFault::Budget : ScriptFault::Host;
                    return false;
                }
            } else if (i.action == ScriptAction::PlayWave) {
                if (!host.wave(p.asset_namespace, p.assets[i.index], i.offset, work)) {
                    fault = work.exhausted ? ScriptFault::Budget : ScriptFault::Host;
                    return false;
                }
            } else if (i.action == ScriptAction::MoneyAdd) {
                if (!host.money(i.index, std::bit_cast<std::int32_t>(i.value)))
                    return false;
            } else if (i.action == ScriptAction::ExtendedCall) {
                if (!host.ext_action(p, p.ext_calls[i.index], work)) {
                    fault = work.exhausted ? ScriptFault::Budget : ScriptFault::Host;
                    return false;
                }
            } else if (i.action >= ScriptAction::QuestShow) {
                if (!host.mission_action(p, i))
                    return false;
            } else if (!host.timer(i.action, i.index, i.value))
                return false;
        }
        return true;
    };
    bool ok = true;
    if (pending) {
        if (staged.signals[0] != 0)
            ok = block(p.init);
        staged.signals[0] = 0;
        staged.context = ScriptContext::Ready;
    }
    for (std::uint32_t k = 0; ok && k < count && !host.ends_visit(); ++k) {
        const auto& i = p.branches[staged.cursor];
        offset = i.offset;
        if (!work.consume()) {
            fault = ScriptFault::Budget;
            ok = false;
            break;
        }
        auto e = eval(p, staged, i.condition, host, work);
        if (!e.ok) {
            fault = work.exhausted ? ScriptFault::Budget : ScriptFault::Host;
            ok = false;
            break;
        }
        if (!e.suppressed)
            ok = block(e.truth ? i.yes : i.no);
        if (ok)
            staged.cursor = (staged.cursor + 1) % static_cast<std::uint32_t>(p.branches.size());
    }
    if (!ok) {
        host.rollback();
        state.context = ScriptContext::Fault;
        state.fault = fault;
        state.fault_offset = offset;
        state.last_arg = arg;
        state.last_work = work.used;
        return false;
    }
    host.commit();
    staged.last_work = work.used;
    state = std::move(staged);
    return true;
}
} // namespace anno::sim
