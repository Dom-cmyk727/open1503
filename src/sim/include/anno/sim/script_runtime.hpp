#pragma once
#include <memory>

#include <anno/sim/command.hpp>
#include <anno/sim/figure.hpp>
#include <anno/sim/ai_state.hpp>
#include <anno/sim/island.hpp>
#include <anno/sim/mission_state.hpp>
#include <anno/sim/permissions.hpp>
#include <anno/sim/production_ext.hpp>
#include <anno/sim/scenario_script_state.hpp>
#include <anno/sim/settings.hpp>
#include <anno/sim/tick.hpp>
#include <anno/sim/timers.hpp>
namespace anno::sim {
/// Mutable world resources exposed only to the extended BigBrother scenario VM.
struct ScriptWorldContext {
    FigureRegistry* figures = nullptr;
    std::vector<std::optional<Island>>* islands = nullptr;
    ScenarioScriptState* scenario_state = nullptr;
    AiProfileTable* ai_profiles = nullptr;
    FireState* fires = nullptr;
    const SimConfig* config = nullptr;
    const Rules* rules = nullptr;
    IdCounters* ids = nullptr;
    std::vector<Command>* pending_commands = nullptr;
    /// Every player's win (true) or loss; the scenario state keeps only the first.
    std::vector<std::pair<PlayerId, bool>>* outcomes = nullptr;
};
inline constexpr std::uint64_t kScriptSchema =
    0x00314b424e4f4345ULL; // "ECONBK1\0", checked city-booking candidate lineage
struct ScriptQueryStats {
    std::uint32_t slots = 0, inserted = 0, rows = 0, cells = 0, candidates = 0, crew = 0;
};
struct ScriptRuntime {
    std::string source;
    ScriptLimits limits;
    std::uint32_t policy = kScriptPolicy;
    ScriptState state;
    std::optional<std::string>
        asset_namespace;          // persisted content identity, no host absolute paths
    ScriptQueryStats query_stats; // derived diagnostic, never saved/hashed
    std::shared_ptr<const ScriptProgram> program; // derived once, never serialized
};
[[nodiscard]] formats::Result<ScriptRuntime, std::string>
prepare_script(std::string source, const TypeRegistry&, const PlayerTable&, const SimConfig&,
               ScriptLimits limits = {}, std::optional<std::string> asset_namespace = {},
               bool extended = false);
[[nodiscard]] std::uint64_t script_content_digest(const ScriptRuntime&);
// Native reload rebuilds immutable instructions, preserving and validating execution
// state/bindings.
[[nodiscard]] std::string restore_script(ScriptRuntime&, const TypeRegistry&, const PlayerTable&,
                                         const SimConfig&, bool extended = false);
[[nodiscard]] std::string validate_script(const ScriptRuntime&, const TypeRegistry&,
                                          const PlayerTable&, const SimConfig&);
/// The state behind the mission commands. Without it a script that uses one stops with a host fault.
struct ScriptMission {
    MissionState& state;
    AiProfileTable& profiles;
    const SimConfig& config;
    /// A city whose last warehouse or market is gone counts as destroyed. The enhanced rules shoot
    /// buildings down but keep the city's record, so an empty city slot alone never comes about.
    bool ruins_are_destroyed = false;
    /// Areas of the BEAMDOWN commands of this visit; the world places the ships.
    std::vector<ScriptArea> beamed_down{};
    std::vector<ScriptArea> beamed_up{}; ///< of the BEAMUP commands
    /// What the script ordered of named units and cities in this visit, for the world to carry out.
    std::vector<ScriptInstruction> orders{};
};
/// Whether a warehouse or market of the city still stands.
[[nodiscard]] bool city_stands(const City& city, const SimConfig& cfg);
bool advance_script(ScriptRuntime&, PlayerTable&, ScriptTimers&, const TypeRegistry&, std::uint32_t,
                    const FigureRegistry* = nullptr, const WorldSettings* = nullptr,
                    std::vector<SimEvent>* output = nullptr, std::uint64_t event_tick = 0,
                    std::span<const std::optional<Island>> islands = {},
                    ScriptMission* mission = nullptr, ScriptWorldContext* ext_ctx = nullptr);
} // namespace anno::sim
