// The world's side of the mission commands: running the script and what it orders.
#pragma once
#include <string>
#include <vector>

#include <anno/sim/script.hpp>
#include <anno/sim/world.hpp>

namespace anno::sim {
struct MissionOps {
    /// One script visit, with the ships and trade offers it orders. False: the script faulted.
    static bool run_script(World& w, std::uint32_t arg, std::vector<SimEvent>& events);

  private:
    static void beam_down(World& w, const ScriptArea& area);
    static bool land_carried(World& w, PlayerId owner, const ScriptArea& area);
    static void beam_up(World& w, const ScriptArea& area);
    static void keep_offers(World& w);
    /// Finds the units and buildings the script names, once, before its first visit.
    static void find_objects(World& w);
    static void carry_out(World& w, const ScriptInstruction& order);
    static void show_unit(World& w, FigureId unit, bool visible);
    static void move_unit(World& w, FigureId unit, const ScriptArea& area);
    static void assign_unit(World& w, FigureId unit, PlayerId owner);
    /// Sails the ships of MOVE_UNIT on if they lost their order on the way.
    static void keep_moves(World& w);
};
} // namespace anno::sim
