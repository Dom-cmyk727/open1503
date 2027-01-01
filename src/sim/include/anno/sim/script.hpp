// SCRIPT1: compiled deterministic BIGBROTHER subset. No world/renderer access.
#pragma once
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <anno/formats/result.hpp>
#include <anno/sim/ids.hpp>
namespace anno::sim {
inline constexpr std::uint32_t kScriptPolicy = 2;
struct ScriptLimits {
    std::uint32_t source_bytes = 1048576, nodes = 65536, depth = 128, work = 100000;
    std::uint32_t asset_bytes = 4096; // configurable presentation-reference bound, hard65536
};
enum class ScriptContext : std::uint8_t {
    Missing,
    ExplicitNone,
    Pending,
    Ready,
    Unsupported,
    Fault
};
enum class ScriptFault : std::uint8_t { None, Budget, Host, InvalidState };
struct ScriptError {
    std::uint32_t offset = 0;
    std::string message;
};
struct ScriptEnvironment {
    std::span<const TypeId> types;
    std::uint32_t player_slots = 32, timer_count = 5;
    std::span<const std::string_view> goods_names{}; // registry order, index0 is UNUSED
    std::optional<std::string_view> asset_namespace{};
    bool extended = false; // full BigBrother scenario compiler/VM (keeps strict tests untouched)
};
struct ScriptMapping {
    std::string name;
    std::uint32_t slot = 0, offset = 0;
};
struct ScriptArea {
    std::string name;
    std::int32_t y0 = 0, x0 = 0, x1 = 0, y1 = 0;
    std::uint32_t offset = 0;
};
struct ScriptCityObject {
    std::string name;
    IslandId island;
    CityNo city;
};
/// OBJECT_FIGUR: a unit by its number on the map.
struct ScriptUnitObject {
    std::string name;
    std::uint32_t number = 0;
};
/// OBJECT_ANLAGE: a building by one of its tiles and its type.
struct ScriptBuildingObject {
    std::string name;
    std::int32_t x = 0, y = 0;
    TypeId type;
};
struct ScriptExtQuery {
    std::string subject; // "AREA", "OBJECT", "PLAYER"
    std::string name;    // uppercased target name
    std::string query;   // uppercased query verb
    std::string arg;     // optional uppercased string argument
    std::string str_value;
    bool has_str_value = false;
    std::uint32_t offset = 0;
};
struct ScriptExtArg {
    enum class Kind : std::uint8_t { Bool, Number, String } kind = Kind::String;
    std::string text;
    std::int32_t number = 0;
};
struct ScriptExtCall {
    std::string name; // uppercased action verb
    std::vector<ScriptExtArg> args;
    std::uint32_t offset = 0;
};
enum class ScriptQuery : std::uint8_t {
    Signal,
    Playtime,
    Timer,
    ShipTouch,
    SoldierTouch,
    CityKilled,
    Inhabitants, ///< PLAYER .. INHABITANTCOUNT
    PlayerDead,  ///< PLAYER .. DEAD
    Bought,      ///< PLAYER .. BOUGHT "SELLER@GOOD"
    WareCount,   ///< OBJECT .. WARECOUNT
    InhabitantsTotal, ///< PLAYER .. INHABITANT_AMOUNT, over all cities
    AtWar,            ///< PLAYER .. WAR_STATUS "OTHER"
    Profit,           ///< PLAYER .. MAKES_PROFIT
    ShipCount,        ///< PLAYER .. SHIPCNT
    SoldierCount,     ///< PLAYER .. SOLDIERCOUNT, index the figure type or kScriptAllLevels
    AreaSoldiers,     ///< AREA .. SOLDIERCNT_FROM
    AreaUnits,        ///< AREA .. CONTAINS a unit, other the figure type
    AreaGoods,        ///< AREA .. CONTAINS a good
    UnitKilled,       ///< OBJECT .. KILLED, index unit object
    BuildingKilled,   ///< OBJECT .. KILLED, index building object
    UnitHealth,       ///< OBJECT .. HEALTH, index unit object
    CityInhabitants,  ///< OBJECT .. INHABITANTCOUNT, index city object, other the level
    UnitTouch,        ///< AREA .. TOUCHED_BY_OBJECT, other unit object
    PaidTribute,      ///< PLAYER .. PAID_TRIBUTE_TO "OTHER"
    PlayerGoods,      ///< PLAYER .. WARECOUNT, in all cities
    BuildingOwner,    ///< OBJECT .. OWNER == "PLAYER", index building object
    ExtendedQuery
};
inline constexpr std::uint32_t kScriptAllLevels = 0xffffffffu;
enum class ScriptCompare : std::uint8_t { Truth, Equal, Less, Greater };
struct ScriptExpr {
    enum class Kind : std::uint8_t { Leaf, And, Or } kind = Kind::Leaf;
    ScriptQuery query = ScriptQuery::Signal;
    ScriptCompare compare = ScriptCompare::Truth;
    std::uint32_t index = 0, left = 0, right = 0, offset = 0;
    std::int32_t value = 0;
    std::uint32_t mapping = 0;
    std::uint32_t other = 0, goods = 0; ///< Bought: the seller's mapping; the good
};
enum class ScriptAction : std::uint8_t {
    Assign,
    Permission,
    PermissionAll,
    TimerSet,
    TimerStart,
    TimerStop,
    MoneyAdd,
    PlayWave,
    QuestShow,     ///< index player, other key, value shown
    QuestDraw,
    ShowText,      ///< index asset
    Outcome,       ///< index player, value 1 won, 0 lost
    GotoScreen,    ///< index x, other y, value zoom
    Diplomacy,     ///< index and other player, value the signed relation
    CombatProfile, ///< index player, value KAMPFTYP
    TradeLogClear, ///< index buyer, other seller, goods
    BuyOffer,      ///< index player, goods, value tons
    AttackArea,    ///< index player, other area
    BeamDown,      ///< index area
    MapAlert,      ///< index x, other y
    FreezeCity,    ///< index city object
    PlayVideo,     ///< index asset
    BeamUp,        ///< index area
    GotoUnit,      ///< index unit object, value zoom
    Tribute,       ///< index entry of `tributes`
    ShowUnit,      ///< index unit object, value visible
    MoveUnit,      ///< index unit object, other area
    AssignUnit,    ///< index unit object, other player
    GiveGoods,     ///< index city object, goods, value the signed tons
    ExtendedCall
};
struct ScriptInstruction {
    ScriptAction action = ScriptAction::Assign;
    std::uint32_t index = 0, value = 0, offset = 0;
    TypeId type;
    std::uint32_t other = 0, goods = 0;
};
struct ScriptTribute {
    std::uint32_t receiver = 0, payer = 0, gold = 0; // mappings
    std::uint32_t goods_a = 0, tons_a = 0, goods_b = 0, tons_b = 0;
};
struct ScriptIf {
    std::uint32_t condition = 0, offset = 0;
    std::vector<ScriptInstruction> yes, no;
};
struct ScriptProgram {
    std::string source;
    ScriptLimits limits;
    std::uint32_t policy = kScriptPolicy;
    std::vector<std::string> symbols;
    std::vector<std::uint8_t> initial;
    std::vector<ScriptMapping> mappings;
    std::vector<ScriptArea> areas;
    std::vector<ScriptCityObject> city_objects; // derived from source, never persisted
    std::vector<ScriptUnitObject> unit_objects;
    std::vector<ScriptBuildingObject> building_objects;
    std::vector<ScriptTribute> tributes;
    std::string asset_namespace;                // one normalized derived prefix per program
    std::vector<ScriptExtQuery> ext_queries;            // extended mode only
    std::vector<ScriptExtCall> ext_calls;               // extended mode only
    std::vector<std::string> assets; // relative names; total bytes bounded by source bytes
    std::vector<std::string> quest_keys; // upper case
    std::vector<ScriptExpr> expressions;
    std::vector<ScriptInstruction> init;
    std::vector<ScriptIf> branches;
    bool kernel_empty = true; // derived syntax fact; includes empty INIT/IF/SET presence
    bool extended = false;
};
struct ScriptState {
    ScriptContext context = ScriptContext::Missing;
    ScriptFault fault = ScriptFault::None;
    std::uint32_t cursor = 0, last_arg = 0, fault_offset = 0, last_work = 0;
    std::vector<std::uint8_t> signals;
    // Actual resolved player ids, in declaration order. Never rebound on native reload.
    std::vector<PlayerId> bindings;
};
struct ScriptWork {
    std::uint32_t remaining = 0, used = 0;
    bool exhausted = false;
    bool consume();
};
// Host stages only typed mutable state. Rollback is required after any refusal;
// all effects are visible to later instructions inside the same transaction.
struct ScriptHost {
    virtual ~ScriptHost() = default;
    virtual bool begin() = 0;
    virtual void commit() = 0;
    virtual void rollback() = 0;
    virtual bool permission(std::uint32_t mapping, TypeId, std::uint32_t value, bool all,
                            ScriptWork&) = 0;
    virtual bool timer(ScriptAction, std::uint32_t index, std::uint32_t value) = 0;
    virtual bool wave(std::string_view, std::string_view, std::uint32_t, ScriptWork&) {
        return false;
    }
    virtual bool money(std::uint32_t, std::int32_t) { return false; }
    virtual bool touch(const ScriptArea&, std::uint32_t, bool, ScriptWork&, bool&) { return false; }
    virtual bool city_killed(IslandId, CityNo, bool&) { return false; }
    /// The mission commands (QuestShow and later) and queries (Inhabitants and later).
    virtual bool mission_action(const ScriptProgram&, const ScriptInstruction&) { return false; }
    virtual bool mission_query(const ScriptProgram&, const ScriptExpr&, ScriptWork&,
                               std::int64_t&) {
        return false;
    }
    /// The visit ends here: the world has to carry out orders before the next condition is read.
    virtual bool ends_visit() const { return false; }
    virtual bool ext_query(const ScriptProgram&, const ScriptExtQuery&, ScriptWork&,
                           std::int32_t&) {
        return false;
    }
    virtual bool ext_action(const ScriptProgram&, const ScriptExtCall&, ScriptWork&) {
        return false;
    }
    virtual std::uint32_t timer_seconds(std::uint32_t index) const = 0;
};
[[nodiscard]] formats::Result<ScriptProgram, ScriptError>
compile_script(std::string source, const ScriptEnvironment&, ScriptLimits = {});
[[nodiscard]] ScriptState make_script_state(const ScriptProgram&);
[[nodiscard]] std::uint32_t script_visits(std::uint32_t arg, std::uint32_t count);
// Returns false on existing or newly recorded fault. Caller must stop world time.
bool visit_script(const ScriptProgram&, ScriptState&, std::uint32_t arg, ScriptHost&);
} // namespace anno::sim
