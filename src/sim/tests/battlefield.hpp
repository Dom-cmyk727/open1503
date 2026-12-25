// Two players at war on an island of their own: synthetic types and terrain only. For
// kill_event_test.cpp and the app's fallen_test.cpp.
#pragma once

#include <algorithm>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include <doctest/doctest.h>

#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/synthetic.hpp>
#include <anno/sim/world.hpp>
#include <anno/sim/world_gen.hpp>

#include "ship_helpers.hpp"
#include "world_access.hpp"

namespace battlefield {

using namespace anno::sim;

/// The middle of a tile.
constexpr FixedPos at(std::int32_t x, std::int32_t y) {
    return FixedPos{x * 256 + 128, y * 256 + 128};
}

inline constexpr std::uint32_t kCannonTower = 2229u, kWarship = 1504u;

/// They are at war on an island of 40 x 40 tiles at (16, 16), its last 12 rows under water.
inline World make(bool tower = false) {
    std::shared_ptr<const TypeRegistry> types = ship_test::nav_ship_registry(kWarship);
    if (tower) {
        TypeRegistry::Builder b;
        b.walk_tables(synthetic_walk_tables());
        for (const BuildingType& t : types->types()) {
            b.add(t);
        }
        b.add_plain(TypeId{kCannonTower}, 97);
        auto built = b.build();
        REQUIRE(built);
        types = built.value();
    }
    constexpr std::uint32_t kSize = 40u;
    ScenarioSpec spec = synthetic::empty_scenario(1503);
    spec.settings.world_width = 96u;
    spec.settings.world_height = 96u;
    ScenarioSpec::IslandSpec isl;
    isl.slot = IslandId{0};
    isl.x0 = 16;
    isl.y0 = 16;
    isl.w = kSize;
    isl.h = kSize;
    std::vector<std::uint8_t> height(kSize * kSize, 48u);
    std::fill(height.end() - 12 * kSize, height.end(), std::uint8_t{8});
    isl.terrain = make_terrain(std::move(height), std::vector<std::uint16_t>(kSize * kSize, 0u),
                               std::vector<std::uint8_t>(kSize * kSize, 10u));
    isl.owner_runs.push_back({1u, kSize * kSize});
    for (std::uint32_t id = 1u; id <= 2u; ++id) {
        ScenarioSpec::PlayerSpec p;
        p.id = PlayerId{id};
        p.kind = 8u;
        p.money = 100000;
        p.flags = 0xFFFFFFFFu;
        spec.players.push_back(p);
        isl.players_present.push_back(p.id);
    }
    ScenarioSpec::CitySpec city;
    city.no = CityNo{1};
    city.owner = PlayerId{1};
    if (tower) {
        city.buildings.push_back(ScenarioSpec::BuildingSpec{TypeId{kCannonTower}, 30, 24, 0, 48});
    }
    isl.cities.push_back(std::move(city));
    spec.islands.push_back(std::move(isl));
    Rules rules = enhanced_mode_rules();
    rules.house_updates = false;
    const SimConfig cfg;
    auto made = World::create(spec, types, cfg, rules, enhanced_seams(cfg), serial_executor(),
                              enhanced_mode_extensions());
    REQUIRE_MESSAGE(made.ok(), made.error());
    World w = std::move(made).value();
    REQUIRE(w.apply(Command{PlayerId{1},
                            make_diplomacy_cmd({PlayerId{2}, DiplomacyKind::DeclareWar, 0u})})
                .ok());
    return w;
}

/// He holds his position and strikes or shoots at whom he can reach.
inline FigureId soldier(World& w, std::uint32_t owner, std::uint32_t kind, std::int32_t x,
                        std::int32_t y, std::uint32_t hp) {
    Figure f;
    f.id = FigureId{WorldTestAccess::ids(w).next_figure++};
    f.kind = kind;
    f.owner = PlayerId{owner};
    f.job = kJobSoldierPatrol;
    f.pos = at(x, y);
    f.hp = hp;
    f.born = static_cast<std::uint32_t>(w.clock().tick());
    f.stamp = static_cast<std::uint16_t>(w.clock().tick());
    f.transport.step = TransportStep::Load;
    f.transport.wait = 0xFFFF0000u; // hold the position
    const FigureId id = f.id;
    REQUIRE(add_figure(WorldTestAccess::figures(w), std::move(f), w.config(), w.rules()) !=
            kNoSlot);
    return id;
}

} // namespace battlefield
