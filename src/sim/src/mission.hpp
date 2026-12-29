// The world's side of the mission commands: running the script and what it orders.
#pragma once
#include <string>
#include <vector>

#include <anno/sim/world.hpp>

namespace anno::sim {
struct MissionOps {
    /// One script visit, with the ships and trade offers it orders. False: the script faulted.
    static bool run_script(World& w, std::uint32_t arg, std::vector<SimEvent>& events);

  private:
    static void beam_down(World& w, const ScriptArea& area);
    static void keep_offers(World& w);
};
} // namespace anno::sim
