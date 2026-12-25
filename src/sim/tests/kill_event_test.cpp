// Who killed a soldier, and with what (CombatVfxKind::KilledBy...): what the app needs to let the
// fallen be thrown by the blow. Synthetic types and terrain only.
#include <cstdint>
#include <vector>

#include <doctest/doctest.h>

#include "battlefield.hpp"

using namespace anno::sim;
using battlefield::at, battlefield::soldier;

namespace {

/// The kills reported in the next `ms`.
std::vector<CombatVfxEvent> kills(World& w, std::uint32_t ms = 50u) {
    for (; ms > 0u; ms -= 50u) {
        w.advance(50u);
    }
    std::vector<CombatVfxEvent> out;
    for (const SimEvent& ev : w.drain_events()) {
        if (ev.kind == SimEventKind::CombatVfx && ev.combat_vfx.has_value() &&
            ev.combat_vfx->victim.valid()) {
            CHECK(ev.figure == ev.combat_vfx->victim);
            out.push_back(*ev.combat_vfx);
        }
    }
    return out;
}

} // namespace

TEST_CASE("a killed soldier is reported once, with the weapon, the killer and the shot") {
    struct Case {
        std::uint32_t kind;
        std::int32_t range;
        CombatVfxKind weapon;
    };
    for (const Case c :
         {Case{704u, 1, CombatVfxKind::KilledByBlade}, Case{701u, 5, CombatVfxKind::KilledByArrow},
          Case{708u, 5, CombatVfxKind::KilledByArrow}, Case{706u, 5, CombatVfxKind::KilledByStone},
          Case{710u, 5, CombatVfxKind::KilledByCannon}}) {
        CAPTURE(c.kind);
        World w = battlefield::make();
        const FigureId killer = soldier(w, 1u, c.kind, 24, 24, 5000u);
        const FigureId victim = soldier(w, 2u, 704u, 24 + c.range, 24, 1u);
        const auto got = kills(w);
        REQUIRE(got.size() == 1u);
        CHECK(got[0] == CombatVfxEvent{c.weapon, at(24, 24), at(24 + c.range, 24),
                                       find_figure(w.figures(), killer)->dir16, 1u, victim,
                                       killer});
        CHECK(find_figure(w.figures(), victim)->expiry_stamp.has_value());
        CHECK(w.fault().empty());
    }
}

TEST_CASE("a splash reports each of its dead, all with the point it was aimed at") {
    World w = battlefield::make();
    Player* gunner = WorldTestAccess::players(w).find(PlayerId{1});
    REQUIRE(gunner != nullptr);
    gunner->research.state.assign(64, 0x03u); // explosive shells: 1.5 tiles around the target
    soldier(w, 1u, 710u, 24, 24, 5000u);
    const FigureId aimed_at = soldier(w, 2u, 704u, 29, 24, 1u);
    const FigureId beside = soldier(w, 2u, 704u, 30, 24, 1u);
    soldier(w, 2u, 704u, 29, 25, 5000u); // hurt, not killed
    const auto got = kills(w);
    REQUIRE(got.size() == 2u);
    CHECK(got[0].victim == aimed_at);
    CHECK(got[1].victim == beside);
    for (const CombatVfxEvent& kill : got) {
        CHECK(kill.kind == CombatVfxKind::KilledByCannon);
        CHECK(kill.to == at(29, 24));
    }
}

TEST_CASE("two deadly hits in the same moment are one death, a wound is none") {
    World w = battlefield::make();
    soldier(w, 1u, 704u, 24, 24, 5000u);
    soldier(w, 1u, 704u, 26, 24, 5000u);
    const FigureId victim = soldier(w, 2u, 704u, 25, 24, 1u);
    const auto got = kills(w);
    REQUIRE(got.size() == 1u);
    CHECK(got[0].victim == victim);

    World unhurt = battlefield::make();
    soldier(unhurt, 1u, 704u, 24, 24, 5000u);
    soldier(unhurt, 2u, 704u, 25, 24, 5000u);
    CHECK(kills(unhurt).empty());
}

TEST_CASE("cannon towers and ships off the coast report their kills without a killer figure") {
    World w = battlefield::make(true);
    const FigureId by_tower = soldier(w, 2u, 704u, 34, 24, 1u);
    auto got = kills(w, 3000u); // it reloads for 1162 ticks of 2 ms
    REQUIRE(got.size() == 1u);
    CHECK(got[0].kind == CombatVfxKind::KilledByCannon);
    CHECK(got[0].victim == by_tower);
    CHECK_FALSE(got[0].attacker.valid());
    CHECK(got[0].to == at(34, 24));

    World coast = battlefield::make();
    Figure ship;
    ship.id = FigureId{WorldTestAccess::ids(coast).next_figure++};
    ship.kind = battlefield::kWarship;
    ship.owner = PlayerId{1};
    ship.pos = at(30, 48);
    ship.cargo_88 = 12u;
    ship.nav = make_nav_motion(ship.pos, 0u);
    ship.nav->health = 6000u;
    REQUIRE(add_figure(WorldTestAccess::figures(coast), ship, coast.config(), coast.rules()) !=
            kNoSlot);
    const FigureId by_ship = soldier(coast, 2u, 704u, 30, 42, 1u);
    got = kills(coast, 1500u);
    REQUIRE(got.size() == 1u);
    CHECK(got[0].kind == CombatVfxKind::KilledByCannon);
    CHECK(got[0].victim == by_ship);
    CHECK_FALSE(got[0].attacker.valid());
    CHECK(got[0].to == at(30, 42));
}
