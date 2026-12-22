#pragma once

#include <anno/sim/tick.hpp>

namespace anno::sim {
bool hunt_walkable(const Island& isl, const TypeRegistry& types, const SimConfig& cfg,
                   std::int32_t x, std::int32_t y);
void tick_hunt(const TickContext& tc, SerialWorld& sw, Figure& fig, const Island& isl,
               const Building& lodge, const CityStock& stock);
void tick_fur_trapper_worker(const TickContext& tc, SerialWorld& sw, Figure& fig);
} // namespace anno::sim
