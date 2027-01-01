#include <algorithm>
#include <array>
#include <cstdlib>
#include <limits>
#include <queue>

#include "ai_engine.hpp"
#include "ai_tuning.hpp"
#include "hunting_internal.hpp"

#include <anno/formats/bytes.hpp>
#include <anno/sim/building.hpp>
#include <anno/sim/city_booking.hpp>
#include <anno/sim/create.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/founding.hpp>
#include <anno/sim/harvest.hpp>
#include <anno/sim/house_transition.hpp>
#include <anno/sim/market_storage.hpp>
#include <anno/sim/production_ext.hpp>
#include <anno/sim/resident_job.hpp>
#include <anno/sim/route_world.hpp>
#include <anno/sim/ship.hpp>
#include <anno/sim/ship_cargo.hpp>
#include <anno/sim/ship_orders.hpp>
#include <anno/sim/ship_step.hpp>
#include <anno/sim/site_checks.hpp>
#include <anno/sim/territory.hpp>
#include <anno/sim/terrain_view.hpp>
#include <anno/sim/tick.hpp>
#include <anno/sim/transport.hpp>
#include <anno/sim/walk_cells.hpp>
#include <anno/sim/wildlife.hpp>
#include <anno/sim/world.hpp>

namespace anno::sim {

namespace {

void push_u32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
}

void push_u64(std::vector<std::uint8_t>& out, std::uint64_t v) {
    push_u32(out, static_cast<std::uint32_t>(v & 0xFFFFFFFFu));
    push_u32(out, static_cast<std::uint32_t>((v >> 32) & 0xFFFFFFFFu));
}

// Authentic Anno 1503 goods IDs (verified against goods_table.cpp)
enum : std::uint32_t {
    kGoodsIron = 15,
    kGoodsRopes = 19,
    kGoodsBlubber = 22,
    kGoodsCharcoal = 23,
    kGoodsLeather = 27,
    kGoodsHerbs = 32,
    kGoodsCloth = 33,
    kGoodsLampOil = 35,
    kGoodsPelts = 38,
    kGoodsTools = 41,
    kGoodsWood = 42,
    kGoodsSwords = 46,
    kGoodsBows = 47,
    kGoodsCrossbows = 48,
    kGoodsMuskets = 49,
    kGoodsArmor = 50,
    kGoodsLances = 51,
    kGoodsAxes = 52,
    kGoodsShipCannons = 53,
    kGoodsCatapult = 108,
    kGoodsFieldCannon = 110,
    kGoodsMortar = 112,
    kGoodsSiegeTower = 114,
    kResearchWeaponForging1 = 1,
    kResearchCatapult = 2,
    kResearchWeaponForging2 = 3,
    kResearchBowyer = 4,
    kResearchSiegeEngine = 5,
    kResearchCavalry = 6,
    kResearchHardenedArrowheads = 7,
    kResearchFeatheredShafts = 8,
    kResearchCrossbow = 9,
    kResearchCrossbowRange = 10,
    kResearchFireArrows = 11,
    kResearchMusket = 12,
    kResearchWheellock = 13,
    kResearchInfantryArmor1 = 17,
    kResearchCavalryArmor1 = 18,
    kResearchInfantryArmor2 = 19,
    kResearchCavalryArmor2 = 20,
    kResearchFieldCannon = 21,
    kResearchStandardizedCaliber = 22,
    kResearchExplosiveShells = 23,
    kResearchMortar = 24,
    kResearchMortarPowder = 25,
    kResearchMedTrader = 33,
    kResearchMedWarship = 34,
    kResearchLargeTrader = 35,
    kResearchLargeWarship = 36,
    kResearchReinforcedHull = 37,
    kResearchShipCannons = 38,
    kResearchWell = 49,
    kResearchDeepWell = 52,
    kResearchMedicus = 54,
    kResearchRapidHealing = 56,
    kTypePioneerHouse = 501,
    kTypeForester = 801,
    kTypeHunter = 805,
    kTypeSheepFarm = 807,
    kTypeWeaver = 1001,
    kTypeWarMachineBuilder = 1010,
    kTypeSmallShipyard = 1020,
    kTypeLargeShipyard = 1021,
    kTypeCannonFoundry = 1038,
    kTypeMarket = 1301,
    kTypeKontor = 1302,
    kTypeDoctor = 1337,
    kTypeCourthouse = 1339,
    kTypeWell = 1341,
    kTypeDeepWell = 1342,
    kTypeFireBrigade = 1350,
    kTypeCannonTower = 2229,
    kTypeGuardTower = 2230,
    kTypeWatchtower = 2246,
    kShipCannonRangeTiles = 8,
    kShipDeckHeight = 48,
    kShipCannonArcPeak = 10,
    kSoldierAttackStateBit = 0x0400u,
    /// Set for the crew of a ship in an original scenario; the script conditions skip such units.
    kAboardStateBits = 0x0088u,
};

// Pure integer decode of IEEE-754 f32 at Anlagen HEAD[0x14..0x17] scaled by 16 (1.0 -> 16).
std::uint32_t decode_f32_q4(std::uint32_t bits) {
    if ((bits & 0x80000000u) != 0u) {
        return 0u;
    }
    const std::uint32_t exp_raw = (bits >> 23) & 0xFFu;
    if (exp_raw == 0u || exp_raw == 0xFFu) {
        return 0u;
    }
    const std::int32_t exp = static_cast<std::int32_t>(exp_raw) - 127;
    const std::uint64_t sig = (std::uint64_t{1} << 23) | (bits & 0x7FFFFFu);
    const std::int32_t shift = exp - 19;
    std::uint64_t val = 0u;
    if (shift >= 0) {
        val = (shift >= 32) ? 255u : (sig << shift);
    } else {
        const std::int32_t rshift = -shift;
        if (rshift < 40) {
            val = (sig + (std::uint64_t{1} << (rshift - 1))) >> rshift;
        }
    }
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(val, 255u));
}

bool is_tree_or_forest_prodtype(std::uint32_t prodtype) {
    // Exact Anlagen.addon PRODTYPE numbers (types.cpp:86): ROHSTOFF=225, ROHSTWACHS=226, ROHSTDUERR=227.
    return prodtype == 225u || prodtype == 226u || prodtype == 227u;
}

bool is_defensive_tower_type(const BuildingType& bt) {
    return bt.cls == RuntimeClass::Tower || bt.cls == RuntimeClass::CannonTower ||
           bt.id.v == kTypeCannonTower || bt.id.v == kTypeGuardTower ||
           bt.id.v == kTypeWatchtower;
}

// Lookup terrain height (in raw terrain units: sea=32, flat coast=48, terrace=64) at world tile.
std::int32_t terrain_height_at_tile(const Island& isl, std::int32_t wx, std::int32_t wy) {
    const Slot idx = isl.tile_index(wx, wy);
    if (idx == kNoSlot) {
        return 32;
    }
    if (isl.terrain != nullptr && idx < isl.terrain->height.size()) {
        const std::uint8_t th = isl.terrain->height[static_cast<std::size_t>(idx)];
        return th > 0u ? static_cast<std::int32_t>(th) : 32;
    }
    const std::uint8_t ih = isl.tiles.item_height(idx);
    return ih > 0u ? static_cast<std::int32_t>(ih) : 48;
}

// Deterministic integer 3D parabolic line-of-sight check matching:
// marches 1/3-tile sub-cells and blocks flat cannonballs on hills, trees, and intervening buildings.
template <class IslandLookup>
CannonLosResult check_cannon_los_core(IslandLookup&& lookup_island, const TypeRegistry& types,
                                      FixedPos from, std::int32_t from_h, FixedPos to,
                                      std::int32_t to_h, std::int32_t arc_peak_h,
                                      BuildingId ignore_target_building,
                                      TileXY ignore_target_tile) {
    CannonLosResult res;
    // Convert Q24.8 positions into 1/3-tile sub-cell integer coordinates.
    const std::int64_t sx0 = (static_cast<std::int64_t>(from.x) * 3LL) / 256LL;
    const std::int64_t sy0 = (static_cast<std::int64_t>(from.y) * 3LL) / 256LL;
    const std::int64_t sx1 = (static_cast<std::int64_t>(to.x) * 3LL) / 256LL;
    const std::int64_t sy1 = (static_cast<std::int64_t>(to.y) * 3LL) / 256LL;
    const std::int64_t dx = sx1 - sx0;
    const std::int64_t dy = sy1 - sy0;
    const std::int64_t steps = std::max(std::llabs(dx), std::llabs(dy));
    if (steps <= 2) {
        return res;
    }
    const std::int32_t from_tx = static_cast<std::int32_t>(from.x >> 8);
    const std::int32_t from_ty = static_cast<std::int32_t>(from.y >> 8);
    const std::int32_t to_tx = static_cast<std::int32_t>(to.x >> 8);
    const std::int32_t to_ty = static_cast<std::int32_t>(to.y >> 8);

    for (std::int64_t step = 2; step < steps; ++step) {
        const std::int64_t cx = sx0 + (dx * step + (dx >= 0 ? steps / 2 : -steps / 2)) / steps;
        const std::int64_t cy = sy0 + (dy * step + (dy >= 0 ? steps / 2 : -steps / 2)) / steps;
        const std::int32_t tx = static_cast<std::int32_t>(cx >= 0 ? (cx / 3) : ((cx - 2) / 3));
        const std::int32_t ty = static_cast<std::int32_t>(cy >= 0 ? (cy / 3) : ((cy - 2) / 3));
        if ((tx == from_tx && ty == from_ty) || (tx == to_tx && ty == to_ty)) {
            continue;
        }
        if (tx == ignore_target_tile.x && ty == ignore_target_tile.y) {
            continue;
        }
        const Island* isl = lookup_island(tx, ty);
        if (isl == nullptr) {
            continue;
        }
        const Slot idx = isl->tile_index(tx, ty);
        if (idx == kNoSlot) {
            continue;
        }
        // Parabolic trajectory height at `step`: chord + 4 * peak * t * (1 - t).
        const std::int64_t chord_h =
            from_h + ((static_cast<std::int64_t>(to_h) - from_h) * step) / steps;
        const std::int64_t para_h =
            (4LL * static_cast<std::int64_t>(arc_peak_h) * step * (steps - step)) /
            (steps * steps);
        const std::int64_t arc_h = chord_h + para_h;

        const std::int32_t th = terrain_height_at_tile(*isl, tx, ty);
        // Ignore target building's own footprint tiles.
        if (ignore_target_building.valid()) {
            const auto b_it = isl->cache.by_id.find(ignore_target_building);
            if (b_it != isl->cache.by_id.end()) {
                if (const Building* tb = isl->find_building(ignore_target_building); tb != nullptr) {
                    if (const BuildingType* tbt = types.find(tb->type); tbt != nullptr) {
                        const auto [fw, fh] = footprint(*tbt, tb->rotation);
                        if (tx >= tb->x && tx < tb->x + static_cast<std::int32_t>(fw) &&
                            ty >= tb->y && ty < tb->y + static_cast<std::int32_t>(fh)) {
                            continue;
                        }
                    }
                }
            }
        }
        // 1. Terrain hills / cliffs rising above the cannonball arc block the shot.
        if (th > arc_h) {
            res.clear = false;
            res.blocker_tile = TileXY{tx, ty};
            res.blocker_object = isl->tiles.object(idx);
            return res;
        }
        // 2. Intervening trees and buildings with occupied 3x3 walk_mask block the shot
        //    whenever terrain_height + object_height >= arc_height.
        const std::uint32_t obj = isl->tiles.object(idx);
        if (obj == 0u) {
            continue;
        }
        const BuildingType* bt = types.find(TypeId{obj});
        if (bt == nullptr || (bt->flags_word & kRoadFlag) != 0u) {
            continue;
        }
        const std::uint32_t sub_u = static_cast<std::uint32_t>(cx - static_cast<std::int64_t>(tx) * 3);
        const std::uint32_t sub_v = static_cast<std::uint32_t>(cy - static_cast<std::int64_t>(ty) * 3);
        const std::uint16_t wm = isl->tiles.walk_mask(idx);
        const bool sub_blocked =
            (wm != 0u) ? ((wm & (std::uint16_t{1} << (sub_v * 3u + sub_u))) != 0u)
                       : (bt->walk_mask.empty() &&
                          (bt->walk_class == 2u || is_tree_or_forest_prodtype(bt->prodtype)));
        if (!sub_blocked) {
            continue;
        }
        std::uint32_t obs_h = building_object_height_q4(*bt);
        if (obs_h == 0u && bt->head_raw.size() < 0x18u) {
            obs_h = is_tree_or_forest_prodtype(bt->prodtype) ? 16u : 32u;
        }
        if (obs_h > 0u && static_cast<std::int64_t>(th) + static_cast<std::int64_t>(obs_h) >= arc_h) {
            res.clear = false;
            res.blocker_tile = TileXY{tx, ty};
            res.blocker_object = obj;
            return res;
        }
    }
    return res;
}

CannonLosResult check_cannon_los_sw(const TickContext& tc, const SerialWorld& sw, FixedPos from,
                                    std::int32_t from_h, FixedPos to, std::int32_t to_h,
                                    std::int32_t arc_peak_h, BuildingId ignore_target_building,
                                    TileXY ignore_target_tile) {
    auto lookup = [&](std::int32_t tx, std::int32_t ty) -> const Island* {
        const auto iid = tc.islands.island_at(tx, ty);
        return iid ? sw.island(*iid) : nullptr;
    };
    return check_cannon_los_core(lookup, tc.types, from, from_h, to, to_h, arc_peak_h,
                                 ignore_target_building, ignore_target_tile);
}

std::uint32_t ship_reload_f0_tenths(std::uint32_t kind) {
    // Exact FigurenHeader.dat LOGIC.f0 values (in tenths of a second) verified from HE.
    switch (kind) {
    case 1501u: return 71u; // Large Warship (7.1s)
    case 1502u: return 60u; // Small Trading Ship (6.0s, 0 cannons)
    case 1503u: return 80u; // Large Trading Ship (8.0s)
    case 1504u: return 75u; // Small Warship (7.5s)
    case kGolondrinaKind:
    case 1505u: return 80u; // Medium Trading Ship (8.0s)
    case 1506u: return 72u; // Medium Warship (7.2s)
    case 1507u: return 80u; // Large Pirate Ship (8.0s)
    case 1508u: return 80u; // Small Pirate Ship (8.0s)
    default: return 75u;
    }
}

struct ShipBuildSpec {
    std::int64_t gold = 1500;
    std::uint32_t wood_t = 15;
    std::uint32_t cloth_t = 8;
    std::uint32_t ropes_t = 5;
    std::uint32_t req_research = 0;
    bool needs_large_shipyard = false;
    std::uint32_t ai_init_cannons = 0;
    bool player_buildable = false;
};

ShipBuildSpec ship_build_spec(std::uint32_t kind) {
    // Exact FigurenHeader.dat build costs & requirements verified from HE.
    switch (kind) {
    case 1502u: return {1500, 15u, 8u, 5u, 0u, false, 0u, true};                     // Small Trader
    case kGolondrinaKind:
    case 1505u: return {2500, 25u, 10u, 7u, kResearchMedTrader, false, 0u, true};    // Med Trader
    case 1503u: return {3500, 35u, 15u, 10u, kResearchLargeTrader, true, 0u, true};  // Large Trader
    case 1504u: return {1500, 15u, 8u, 5u, 0u, false, 2u, true};                     // Small Warship
    case 1506u: return {2500, 25u, 10u, 7u, kResearchMedWarship, false, 3u, true};   // Med Warship
    case 1501u: return {4000, 40u, 15u, 10u, kResearchLargeWarship, true, 4u, true}; // Large Warship
    default: return {2000, 20u, 10u, 5u, 0u, false, 0u, false};
    }
}

const Relation* find_relation(const Player& p, PlayerId other) {
    auto it = std::lower_bound(p.relations.begin(), p.relations.end(), other,
                               [](const Relation& r, PlayerId id) { return r.other < id; });
    if (it != p.relations.end() && it->other == other) {
        return &*it;
    }
    return nullptr;
}

Relation& find_or_insert_relation(Player& p, PlayerId other) {
    auto it = std::lower_bound(p.relations.begin(), p.relations.end(), other,
                               [](const Relation& r, PlayerId id) { return r.other < id; });
    if (it != p.relations.end() && it->other == other) {
        return *it;
    }
    Relation fresh;
    fresh.other = other;
    return *p.relations.insert(it, fresh);
}

std::uint8_t default_diplomacy_attitude(std::uint32_t observer_kind, std::uint32_t target_kind) {
    if (observer_kind == 15u || target_kind == 15u) {
        return 15u; // Pirates start hostile
    }
    if (observer_kind == 16u || target_kind == 16u) {
        return 65u; // Venetians start trade-friendly
    }
    if (observer_kind == 14u || target_kind == 14u) {
        return 55u; // Natives start cautiously welcoming
    }
    return 50u;
}

std::uint8_t read_rel_attitude(const Relation* r, std::uint32_t observer_kind,
                               std::uint32_t target_kind) {
    if (r != nullptr && (r->credit & 0xFFu) != 0u) {
        return static_cast<std::uint8_t>(std::min<std::uint32_t>((r->credit & 0xFFu) - 1u, 100u));
    }
    return default_diplomacy_attitude(observer_kind, target_kind);
}

void write_rel_attitude(Relation& r, std::int32_t att) {
    const std::uint8_t clamped = static_cast<std::uint8_t>(std::clamp(att, 0, 100));
    r.credit = static_cast<std::uint16_t>((r.credit & 0xFF00u) | static_cast<std::uint16_t>(clamped + 1u));
}

std::uint8_t read_rel_offers(const Relation* r) {
    return r != nullptr ? static_cast<std::uint8_t>((r->credit >> 8) & 0x07u) : 0u;
}

void set_rel_offer_bits(Relation& r, std::uint8_t mask) {
    r.credit = static_cast<std::uint16_t>(r.credit | (static_cast<std::uint16_t>(mask & 0x07u) << 8));
}

void clear_rel_offer_bits(Relation& r, std::uint8_t mask) {
    r.credit = static_cast<std::uint16_t>(r.credit & ~(static_cast<std::uint16_t>(mask & 0x07u) << 8));
}

std::uint8_t read_rel_war_losses(const Relation* r) {
    return r != nullptr ? static_cast<std::uint8_t>((r->credit >> 11) & 0x1Fu) : 0u;
}

void clear_rel_war_losses(Relation& r) {
    r.credit = static_cast<std::uint16_t>(r.credit & 0x07FFu);
}

bool is_human_or_ai_kind(std::uint32_t kind) {
    return kind == 8u || kind == 11u || kind == 12u || kind == 13u;
}

bool players_at_war(const PlayerTable& players, PlayerId a, PlayerId b) {
    return ai_detail::players_at_war(players, a, b);
}

/// True if `owner` is at war with at least one other alive faction (humans, AI, Natives, Pirates).
bool has_any_land_war_enemy(const PlayerTable& players, PlayerId owner) {
    for (const auto& ps : players.slots) {
        if (!ps.has_value() || ps->index == owner || ps->state != PlayerState::Alive) {
            continue;
        }
        if (players_at_war(players, owner, ps->index)) {
            return true;
        }
    }
    return false;
}

/// Deterministically visits every live non-parented land combat/scout unit in the 16-tile
/// `combat_cells` neighborhood within `range_tiles` of `center`, ordered by registry slot index
/// so distance tie-breaking is bit-identical to scanning `figures().list.slots`.
template <class Fn>
void for_each_nearby_combat_unit(const FigureRegistry& reg, FixedPos center,
                                 std::int32_t range_tiles, Fn&& fn) {
    if (reg.combat_cells.empty()) {
        return;
    }
    const std::int32_t span = (std::max<std::int32_t>(0, range_tiles) + 15) / 16 + 1;
    const std::int32_t cx0 = figure_cell_of(center.x);
    const std::int32_t cz0 = figure_cell_of(center.y);
    std::vector<std::pair<Slot, const Figure*>> hits;
    for (std::int32_t dz = -span; dz <= span; ++dz) {
        const std::int32_t cz = cz0 + dz;
        if (cz < 0) {
            continue;
        }
        for (std::int32_t dx = -span; dx <= span; ++dx) {
            const std::int32_t cx = cx0 + dx;
            if (cx < 0) {
                continue;
            }
            const auto cit = reg.combat_cells.find({cz, cx});
            if (cit == reg.combat_cells.end()) {
                continue;
            }
            for (const FigureId fid : cit->second) {
                const auto sit = reg.by_id.find(fid);
                if (sit == reg.by_id.end()) {
                    continue;
                }
                const Slot slot = sit->second;
                if (slot >= reg.list.slots.size() || !reg.list.slots[slot].has_value()) {
                    continue;
                }
                const Figure& f = *reg.list.slots[slot];
                if (!f.nav.has_value() && !f.parent.valid() && !f.expiry_stamp.has_value() &&
                    f.hp > 0u && (f.job == kJobSoldierPatrol || f.job == kJobScoutPatrol)) {
                    hits.emplace_back(slot, &f);
                }
            }
        }
    }
    if (hits.size() > 1u) {
        std::sort(hits.begin(), hits.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
    }
    for (const auto& [slot, f] : hits) {
        if (!fn(*f)) {
            return;
        }
    }
}

/// Deterministically visits every live navigating ship in the 3x3 16-tile `ship_cells`
/// neighborhood around `center` (O(1) spatial query instead of O(F) full-registry scan).
template <class Fn>
void for_each_nearby_ship(const FigureRegistry& reg, FixedPos center, Fn&& fn) {
    const std::int32_t cx0 = figure_cell_of(center.x);
    const std::int32_t cz0 = figure_cell_of(center.y);
    for (std::int32_t dz = -1; dz <= 1; ++dz) {
        const std::int32_t cz = cz0 + dz;
        if (cz < 0) {
            continue;
        }
        for (std::int32_t dx = -1; dx <= 1; ++dx) {
            const std::int32_t cx = cx0 + dx;
            if (cx < 0) {
                continue;
            }
            const auto cit = reg.ship_cells.find({cz, cx});
            if (cit == reg.ship_cells.end()) {
                continue;
            }
            for (const FigureId sid : cit->second) {
                const Figure* ship = find_figure(reg, sid);
                if (ship != nullptr && ship->nav.has_value() && !ship->parent.valid() &&
                    !ship->expiry_stamp.has_value() &&
                    (ship->state_word & kShipOnStocksState) == 0u) {
                    if (!fn(*ship)) {
                        return;
                    }
                }
            }
        }
    }
}

// --- 0. Enhanced Placement Hook: Markets, Kontors & Watchtowers/Fortresses Claim Territory ---
void enhanced_on_placed(void* /*ctx*/, const TickContext& tc, Island& island, City& city,
                        Building& b, Effects& /*fx*/) {
    const BuildingType* bt = tc.types.find(b.type);
    if (bt == nullptr) {
        return;
    }
    // Well / Deep Well placement (PRODTYPE 65 BRUNNEN): immediately recover any
    // withered agricultural crop tiles (ROHSTDUERR 227 -> id - 2) in the new Well's irrigation
    // radius that are now hydrated by site::crop_dry().
    if (bt->prodtype == 65u) {
        std::int64_t rad = std::max<std::int64_t>(bt->action_radius, 8);
        if (bt->research_id == kResearchDeepWell) {
            rad = std::max<std::int64_t>(rad, 12);
        }
        const auto [fw, fh] = footprint(*bt, b.rotation);
        const std::int64_t cx = static_cast<std::int64_t>(b.x) + static_cast<std::int64_t>(fw / 2u);
        const std::int64_t cy = static_cast<std::int64_t>(b.y) + static_cast<std::int64_t>(fh / 2u);
        const std::int64_t r2 = rad * rad;
        for (std::int64_t dy = -rad; dy <= rad; ++dy) {
            for (std::int64_t dx = -rad; dx <= rad; ++dx) {
                if (dx * dx + dy * dy > r2) {
                    continue;
                }
                const std::int64_t wx = cx + dx;
                const std::int64_t wy = cy + dy;
                const Slot ti = island.tile_index(static_cast<std::int32_t>(wx),
                                                  static_cast<std::int32_t>(wy));
                if (ti == kNoSlot) {
                    continue;
                }
                const std::uint32_t oid = island.tiles.object(ti);
                if (oid < 2u) {
                    continue;
                }
                const BuildingType* cur_bt = tc.types.find(TypeId{oid});
                if (cur_bt == nullptr || cur_bt->prodtype != 227u) {
                    continue;
                }
                const BuildingType* healthy_bt = tc.types.find(TypeId{oid - 2u});
                if (healthy_bt == nullptr ||
                    (healthy_bt->prodtype != 226u && healthy_bt->prodtype != 225u)) {
                    continue;
                }
                const bool in_drought = site::tile_in_drought(island, wx, wy, tc.cfg.chunk_edge);
                if (!site::crop_dry(island, tc.types, wx, wy, *healthy_bt, in_drought)) {
                    island.tiles.set_object(ti, oid - 2u);
                    island.tiles.set_phase(ti, static_cast<std::uint8_t>(island.tiles.phase(ti) & 0x80u));
                }
            }
        }
        return;
    }
    // Mountain Mines & Quarries claim a tight 2-tile apron around their footprint so roads/ramps
    // can always connect right up to their downhill entrance even at the edge of city territory.
    // Also clean stale OR'd walk_mask bits on their own open ramp/apron tiles (overlay bit 0x10
    // preserves prior 0x1ff masks from replaced bushes) and clear impassable scrub bushes or 1x1
    // foothill boulders sitting squarely on their downhill door tiles so off-road Stonemasons and
    // carriers never need a road just to bulldoze a bush blocking the entrance.
    if (bt->cls == RuntimeClass::Mine || bt->cls == RuntimeClass::Quarry) {
        const auto [fw, fh] = footprint(*bt, b.rotation);
        const territory::Footprint fp{b.x, b.y, fw, fh};
        static_cast<void>(
            territory::claim_neutral_disc(island.tiles, tc.cfg.neutral_owner, city.number.v, fp, 2u, 2u));
        static_cast<void>(
            territory::claim_neutral_rect(island.tiles, tc.cfg.neutral_owner, city.number.v, fp));
        const auto is_1x1_rock = [](const BuildingType& t) {
            const std::uint32_t grp = ((t.prodtype - 1u) & ~0x1fu) + 1u;
            return grp == 0x141u && t.width == 1u && t.height == 1u;
        };
        const std::uint16_t b_wc = walk_code(*bt, b.rotation);
        for (std::uint32_t dy = 0u; dy < fh; ++dy) {
            for (std::uint32_t dx = 0u; dx < fw; ++dx) {
                const std::uint16_t own_mask = walk_mask(*bt, dx, dy, b.rotation);
                if (own_mask == 0x1ffu) {
                    continue;
                }
                const Slot ti = island.tile_index(b.x + static_cast<std::int32_t>(dx),
                                                  b.y + static_cast<std::int32_t>(dy));
                if (ti == kNoSlot) {
                    continue;
                }
                const std::uint32_t oid = island.tiles.object(ti);
                if (oid == bt->id.v) {
                    island.tiles.set_walk_mask(ti, own_mask);
                } else if (oid != 0u) {
                    const BuildingType* obt = tc.types.find(TypeId{oid});
                    if (obt != nullptr && is_1x1_rock(*obt)) {
                        island.tiles.set_object(ti, bt->id.v);
                        island.tiles.set_foot_dx(ti, static_cast<std::uint16_t>(dx));
                        island.tiles.set_foot_dy(ti, static_cast<std::uint16_t>(dy));
                        island.tiles.set_foot_rotation(ti, b.rotation);
                        island.tiles.set_foot_anchor(ti, 0u);
                        island.tiles.set_phase(ti, 0u);
                        island.tiles.set_item_height(ti, b.byte0f);
                        island.tiles.set_walk_code(ti, b_wc);
                        island.tiles.set_walk_mask(ti, own_mask);
                    }
                }
            }
        }
        for (const TileXY dt : collect_door_tiles(*bt, b.x, b.y, b.rotation)) {
            const Slot ti = island.tile_index(dt.x, dt.y);
            if (ti == kNoSlot || (island.tiles.walk_mask(ti) & 0x1ffu) != 0x1ffu) {
                continue;
            }
            const std::uint32_t oid = island.tiles.object(ti);
            if (oid == 0u) {
                continue;
            }
            const BuildingType* obt = tc.types.find(TypeId{oid});
            if (obt == nullptr || tc.cfg.layout.list_for(obt->prodtype).has_value()) {
                continue;
            }
            const bool blocking_bush = (obt->flags_word & 0x20u) != 0u && obt->output_goods.empty();
            if (blocking_bush || is_1x1_rock(*obt)) {
                std::vector<std::uint64_t> door_cleared;
                clear_object_record(island.tiles, tc.types, dt.x, dt.y, &door_cleared);
                restore_building_tiles_after_clear(island, tc.types, door_cleared);
            }
        }
        return;
    }
    if (bt->action_radius == 0u) {
        return;
    }
    const bool claims_territory = (bt->prodtype >= 33u && bt->prodtype <= 35u) ||
                                  is_fortress_building(*bt) ||
                                  bt->cls == RuntimeClass::Market ||
                                  bt->cls == RuntimeClass::MarketCombi ||
                                  bt->cls == RuntimeClass::Tower ||
                                  bt->cls == RuntimeClass::CannonTower;
    if (!claims_territory) {
        return;
    }
    const auto [fw, fh] = footprint(*bt, b.rotation);
    const territory::Footprint fp{b.x, b.y, fw, fh};
    const std::uint32_t rad = std::min<std::uint32_t>(bt->action_radius, 64u);
    static_cast<void>(territory::claim_neutral_disc(island.tiles, tc.cfg.neutral_owner,
                                                    city.number.v, fp, rad, rad));
    static_cast<void>(
        territory::claim_neutral_rect(island.tiles, tc.cfg.neutral_owner, city.number.v, fp));
    // Also discover any ore deposits inside the newly claimed territory (+6 tile reveal rim)
    const std::int64_t cx = static_cast<std::int64_t>(b.x) + static_cast<std::int64_t>(fw / 2);
    const std::int64_t cy = static_cast<std::int64_t>(b.y) + static_cast<std::int64_t>(fh / 2);
    const std::int64_t r2 = static_cast<std::int64_t>(rad + 6u) * static_cast<std::int64_t>(rad + 6u);
    for (OreObject& ore : island.ore_objects) {
        const std::int64_t dx = static_cast<std::int64_t>(ore.x) - cx;
        const std::int64_t dy = static_cast<std::int64_t>(ore.y) - cy;
        if (dx * dx + dy * dy <= r2) {
            auto it = std::lower_bound(ore.discovered.begin(), ore.discovered.end(), city.owner);
            if (it == ore.discovered.end() || *it != city.owner) {
                ore.discovered.insert(it, city.owner);
            }
        }
    }
    // Pre-storage_rules saves keep the legacy ID-based floor. New worlds update storage
    // on count changes in the command path, including zero-radius markets and removals.
    if (tc.market_storage)
        return;
    auto is_market_or_kontor_id = [](std::uint32_t id) {
        return id == kTypeMarket || id == 1303u || id == 1305u || id == kTypeKontor ||
               id == 1304u || id == 1306u;
    };
    if (is_market_or_kontor_id(b.type.v)) {
        std::uint32_t market_count = 0;
        for (const auto& list : city.index.lists) {
            for (const auto& slot : list.slots) {
                if (slot.has_value() && is_market_or_kontor_id(slot->type.v)) {
                    ++market_count;
                }
            }
        }
        const std::uint32_t extra_markets = market_count > 1u ? (market_count - 1u) : 0u;
        const std::uint32_t target_cap = (50u + extra_markets * 20u) * kTon;
        if (city.stock.capacity < target_cap) {
            city.stock.capacity = target_cap;
        }
    }
}

// Authentic drought tile sweep: withers agricultural
// crops (226/225 -> +2 ROHSTDUERR 227) on expanding strips when site::crop_dry(..., true) holds,
// and recovers them (227 -> -2) on retreating strips. Wells protect crops inside their radius
// via site::crop_dry's authentic x2/3 * x133/100 modifier (vs x55/128 without a Well).
void enhanced_drought_tiles(void* /*ctx*/, const TickContext& tc, Island& island,
                            const DroughtStrip& strip, Effects& /*fx*/) {
    if (!tc.rules.forestry_claim_hygiene || strip.step != 0u || strip.rect.w == 0u ||
        strip.rect.h == 0u) {
        return;
    }
    const std::int64_t x0 = strip.rect.x0;
    const std::int64_t y0 = strip.rect.y0;
    const std::int64_t x1 = x0 + static_cast<std::int64_t>(strip.rect.w);
    const std::int64_t y1 = y0 + static_cast<std::int64_t>(strip.rect.h);
    for (std::int64_t wy = y0; wy < y1; ++wy) {
        for (std::int64_t wx = x0; wx < x1; ++wx) {
            const Slot ti =
                island.tile_index(static_cast<std::int32_t>(wx), static_cast<std::int32_t>(wy));
            if (ti == kNoSlot) {
                continue;
            }
            const std::uint32_t oid = island.tiles.object(ti);
            if (oid == 0u) {
                continue;
            }
            const BuildingType* cur_bt = tc.types.find(TypeId{oid});
            if (cur_bt == nullptr) {
                continue;
            }
            if (strip.expanding) {
                if (cur_bt->prodtype != 226u && cur_bt->prodtype != 225u) {
                    continue;
                }
                const BuildingType* dry_bt = tc.types.find(TypeId{oid + 2u});
                if (dry_bt == nullptr || dry_bt->prodtype != 227u) {
                    continue;
                }
                if (site::crop_dry(island, tc.types, wx, wy, *cur_bt, true)) {
                    island.tiles.set_object(ti, oid + 2u);
                    island.tiles.set_phase(
                        ti, static_cast<std::uint8_t>(island.tiles.phase(ti) & 0x80u));
                }
            } else {
                if (cur_bt->prodtype != 227u || oid < 2u) {
                    continue;
                }
                const BuildingType* healthy_bt = tc.types.find(TypeId{oid - 2u});
                if (healthy_bt == nullptr ||
                    (healthy_bt->prodtype != 226u && healthy_bt->prodtype != 225u)) {
                    continue;
                }
                if (!site::crop_dry(island, tc.types, wx, wy, *healthy_bt, false)) {
                    island.tiles.set_object(ti, oid - 2u);
                    island.tiles.set_phase(
                        ti, static_cast<std::uint8_t>(island.tiles.phase(ti) & 0x80u));
                }
            }
        }
    }
}

// --- 1. Enhanced City Pass: Wildlife/Hunter/Trapper/Whaler + Free Trader + Market Storage ---
std::uint64_t det_mix(std::uint64_t a, std::uint64_t b, std::uint64_t c);

void enhanced_city_pass(void* /*ctx*/, const TickContext& tc, Island& island, City& city,
                        Effects& fx) {
    if (!ai_detail::crossed_period(tc.tick, city.tick_stamp, 500u)) {
        return;
    }

    struct BrigadePost {
        std::int32_t cx = 0;
        std::int32_t cy = 0;
        std::int32_t radius = static_cast<std::int32_t>(kFireBrigadeServiceRadius);
    };
    std::uint32_t market_count = 0;
    std::uint32_t wells = 0;
    std::uint32_t deep_wells = 0;
    std::uint32_t fire_brigades = 0;
    std::uint32_t courthouses = 0;
    std::uint32_t total_pop = 0;
    bool has_settler_plus = false;
    std::vector<BrigadePost> active_brigades;
    std::vector<const Building*> burn_candidates;
    std::vector<const Building*> house_burn_candidates;
    std::vector<const Building*> burning_blds;
    const bool gather_tick = ai_detail::crossed_period(tc.tick, city.tick_stamp, 7500u);
    for (auto& list : city.index.lists) {
        for (auto& slot : list.slots) {
            if (!slot.has_value()) {
                continue;
            }
            const BuildingType* bt = tc.types.find(slot->type);
            if (bt != nullptr) {
                if (const auto* h = std::get_if<House>(&slot->payload); h != nullptr) {
                    total_pop += h->e;
                    if (house_group(tc.cfg, bt->prodtype).value_or(0u) >= 1u) {
                        has_settler_plus = true;
                    }
                }
                if (bt->cls == RuntimeClass::Market || bt->cls == RuntimeClass::MarketCombi) {
                    ++market_count;
                } else if (is_siege_works_building(*bt)) {
                    if (gather_tick) {
                        tick_cannonworks_building(tc, island, city, *slot, *bt, fx);
                    }
                } else if (slot->type.v == kTypeWell ||
                           (bt->prodtype == 65u && bt->research_id != kResearchDeepWell)) {
                    ++wells;
                } else if (slot->type.v == kTypeDeepWell ||
                           (bt->prodtype == 65u && bt->research_id == kResearchDeepWell)) {
                    ++deep_wells;
                } else if (bt->cls == RuntimeClass::FireBrigade ||
                           slot->type.v == kTypeFireBrigade) {
                    ++fire_brigades;
                    const auto* in = std::get_if<Inert>(&slot->payload);
                    if (in == nullptr || in->financial_active.value_or(true)) {
                        const auto [fw, fh] = footprint(*bt, slot->rotation);
                        active_brigades.push_back(BrigadePost{
                            slot->x + static_cast<std::int32_t>(fw / 2u),
                            slot->y + static_cast<std::int32_t>(fh / 2u),
                            static_cast<std::int32_t>(
                                std::max(bt->action_radius, kFireBrigadeServiceRadius))});
                    }
                } else if (slot->type.v == kTypeCourthouse || bt->prodtype == 76u) {
                    ++courthouses;
                }
                if (bt->can_burn != 0u && bt->max_hp > 0u &&
                    bt->cls != RuntimeClass::Market && bt->cls != RuntimeClass::MarketCombi &&
                    bt->cls != RuntimeClass::FireBrigade && slot->type.v != kTypeFireBrigade &&
                    slot->type.v != kTypeKontor && slot->type.v != kTypeMarket) {
                    burn_candidates.push_back(&*slot);
                    // Authentic Anno 1503 rule: random fires ONLY break out spontaneously on
                    // residential houses (they may then spread to adjacent production/public buildings).
                    if (std::holds_alternative<House>(slot->payload) ||
                        bt->cls == RuntimeClass::House) {
                        house_burn_candidates.push_back(&*slot);
                    }
                }
            } else if (slot->type.v == kTypeMarket || slot->type.v == kTypeKontor) {
                ++market_count;
            }
            if (tc.fires != nullptr && tc.fires->find(slot->id) != nullptr) {
                burning_blds.push_back(&*slot);
            }
        }
    }
    // Legacy Enhanced save compatibility. Reapplying this floor in a stepped world would
    // overwrite both the recorded scenario capacity and the result of a demolition.
    if (!tc.market_storage) {
        const std::uint32_t extra_markets = market_count > 1u ? (market_count - 1u) : 0u;
        const std::uint32_t target_cap = (50u + extra_markets * 20u) * kTon;
        if (city.stock.capacity < target_cap) {
            city.stock.capacity = target_cap;
        }
    }

    // Authentic gathering & civic effects every 15s (7500 ticks = 4x/min):
    // - Hunter (805): real forest hunting & return deliveries in tick_hunt().
    // - Fur Trapper (824): real woodland trapper worker (job 0x0d) in tick_fur_trapper_worker().
    // - Whaler (821): real ocean-sailing whaler boat (1511, kJobWhalerBoat) in tick_whaler_boat().
    // - Cannonworks (1010/1038): real SiegeArsenalState crafting above via tick_cannonworks_building().
    // - Wells (1341/1342): real irrigation in site::crop_dry() & grow_chunk() + Fire Brigade boost below.
    if (gather_tick) {
        const bool has_deep_well = (deep_wells > 0u);
        const std::uint32_t repair_step =
            fire_brigades > 0
                ? (fire_brigades * (has_deep_well ? 9u : (wells > 0 ? 6u : 3u)))
                : 0u;
        if (repair_step > 0) {
            for (auto& list : city.index.lists) {
                for (auto& slot : list.slots) {
                    if (!slot.has_value()) continue;
                    if (slot->byte0e > 0u && slot->byte0e < 127u) {
                        slot->byte0e = static_cast<std::uint8_t>(
                            std::min<std::uint32_t>(127u, slot->byte0e + repair_step));
                    }
                }
            }
        }
        // Courthouse (ID 58): +8% civic treasury integrity bonus (curbs theft/tax leakage).
        // `city.accounts.sales` is a 104/105 EMA (7x per-minute sales) and gather_tick fires 4x/min,
        // so scale by 8 / (100 * 7 * 4) = 8 / 2800 and book into `sales` so net balance matches gold.
        if (courthouses > 0 && tc.players.present(city.owner) && city.accounts.sales > 0) {
            const std::uint64_t bonus_u =
                std::max<std::uint64_t>(1u, (city.accounts.sales * 8u) / 2800u);
            fx.money.push_back(MoneyDelta{city.owner, static_cast<std::int64_t>(bonus_u)});
            city.accounts.sales += bonus_u;
        }
    }

    // Authentic Settler+ city fires: spontaneous outbreaks (post-10m grace, Settler+ towns only),
    // slow HP-respecting burn damage, orthogonal-only probabilistic adjacent spread (at most 1 new
    // ignition per city per 6s cycle; blocked by 2-tile firebreak or active firefighter dousing),
    // and real road-dispatched Fire Brigade firefighters (kJobFirefighter / FIG 145).
    if (tc.fires != nullptr) {
        auto bldg_center = [&](const Building& b, const BuildingType* bt) -> TileXY {
            if (bt == nullptr) {
                return {b.x, b.y};
            }
            const auto [fw, fh] = footprint(*bt, b.rotation);
            return {b.x + static_cast<std::int32_t>(fw / 2u),
                    b.y + static_cast<std::int32_t>(fh / 2u)};
        };
        auto covered_by_brigade = [&](TileXY c) -> bool {
            for (const BrigadePost& bp : active_brigades) {
                const std::int64_t dx = static_cast<std::int64_t>(c.x) - bp.cx;
                const std::int64_t dy = static_cast<std::int64_t>(c.y) - bp.cy;
                if (dx * dx + dy * dy <=
                    static_cast<std::int64_t>(bp.radius) * static_cast<std::int64_t>(bp.radius)) {
                    return true;
                }
            }
            return false;
        };
        auto emit_fire_notice = [&](const Building& b) {
            SimEvent ev;
            ev.kind = SimEventKind::Notice;
            ev.tick = tc.tick;
            ev.player = city.owner;
            ev.building = b.id;
            ev.code = 0xF1AEu;
            ev.x = b.x;
            ev.y = b.y;
            fx.ui.push_back(ev);
        };

        bool city_spread_this_tick = false;
        std::vector<BuildingId> newly_ignited;
        for (const Building* b : burning_blds) {
            const BuildingFire* f = tc.fires->find(b->id);
            if (f == nullptr || tc.tick < f->last_tick + 1500u) {
                continue;
            }
            const BuildingType* bt = tc.types.find(b->type);
            // If a firefighter is actively dousing this building (intensity < 100), it is
            // contained: suppress fire spread and reduce burn damage while being extinguished.
            const bool being_fought = (f->intensity < 100u);
            // A fire that is no longer fought grows back, and then burns and spreads again.
            fx.fire_actions.push_back(FireAction{
                FireAction::Kind::Update, b->id,
                being_fought ? static_cast<std::uint16_t>(std::min(100, f->intensity + 10))
                             : f->intensity});
            if (bt != nullptr && bt->max_hp > 0u && !being_fought) {
                // Slow, HP-respecting burn (~66s for Pioneer houses, ~80-95s for sturdy stone/
                // public buildings) so the player has real time to respond or cut a firebreak.
                const std::uint32_t div = (bt->max_hp >= 5000u) ? 28u : 22u;
                const std::uint32_t dmg = std::max<std::uint32_t>(1u, bt->max_hp / div);
                fx.combat_effects.push_back(
                    CombatEffect{CombatEffect::Kind::DamageBuilding, {}, b->id, {}, dmg});
            }
            // Gradual orthogonal-only spread: wait >= 10s (5000 ticks) after ignition, evaluate
            // every 6s (3000 ticks), max 1 new ignition per city per cycle. Orthogonal distance
            // gap == 0 (touching) or gap == 1 (across 1-tile street); NEVER diagonal-only jumps
            // and NEVER gap >= 2 (demolishing 1 building guarantees a solid firebreak).
            if (bt != nullptr && !being_fought && !city_spread_this_tick &&
                tc.tick >= f->started_tick + 5000u) {
                const std::uint64_t age = tc.tick - f->started_tick;
                if (((age / 1500u) % 2u) == 1u) {
                    const auto [fw, fh] = footprint(*bt, b->rotation);
                    const std::int32_t bx0 = b->x;
                    const std::int32_t by0 = b->y;
                    const std::int32_t bx1 = b->x + static_cast<std::int32_t>(fw);
                    const std::int32_t by1 = b->y + static_cast<std::int32_t>(fh);

                    struct SpreadCand {
                        const Building* bldg = nullptr;
                        std::int32_t gap = 99;
                    };
                    std::vector<SpreadCand> near_touch;
                    std::vector<SpreadCand> near_street;
                    for (const Building* cand : burn_candidates) {
                        if (cand->id == b->id || tc.fires->find(cand->id) != nullptr ||
                            std::find(newly_ignited.begin(), newly_ignited.end(), cand->id) !=
                                newly_ignited.end()) {
                            continue;
                        }
                        const BuildingType* cbt = tc.types.find(cand->type);
                        if (cbt == nullptr) {
                            continue;
                        }
                        const auto [cw, ch] = footprint(*cbt, cand->rotation);
                        const std::int32_t cx0 = cand->x;
                        const std::int32_t cy0 = cand->y;
                        const std::int32_t cx1 = cand->x + static_cast<std::int32_t>(cw);
                        const std::int32_t cy1 = cand->y + static_cast<std::int32_t>(ch);
                        const std::int32_t gx =
                            (cx1 <= bx0) ? (bx0 - cx1) : ((bx1 <= cx0) ? (cx0 - bx1) : -1);
                        const std::int32_t gy =
                            (cy1 <= by0) ? (by0 - cy1) : ((by1 <= cy0) ? (cy0 - by1) : -1);
                        // Require orthogonal overlap on at least one axis (gx < 0 XOR gy < 0).
                        if (gx >= 0 && gy >= 0) {
                            continue; // Diagonal corner only — never jump diagonally!
                        }
                        const std::int32_t gap = std::max(gx, gy);
                        if (gap == 0) {
                            near_touch.push_back(SpreadCand{cand, 0});
                        } else if (gap == 1) {
                            near_street.push_back(SpreadCand{cand, 1});
                        }
                    }
                    const auto& pool = !near_touch.empty() ? near_touch : near_street;
                    if (!pool.empty()) {
                        const std::uint64_t roll =
                            det_mix(b->id.v, tc.tick / 3000u, 0x5A3E1503ULL);
                        const std::uint32_t chance = (pool[0].gap == 0) ? 45u : 18u;
                        if ((roll % 100u) < chance) {
                            const Building* spread_target =
                                pool[static_cast<std::size_t>((roll >> 8) % pool.size())].bldg;
                            newly_ignited.push_back(spread_target->id);
                            city_spread_this_tick = true;
                            fx.fire_actions.push_back(
                                FireAction{FireAction::Kind::Ignite, spread_target->id, 100u});
                            // Throttle spread notices so multi-building fires don't spam banners.
                            if (((tc.tick / 12500u) != (f->started_tick / 12500u)) ||
                                burning_blds.size() <= 1u) {
                                emit_fire_notice(*spread_target);
                            }
                        }
                    }
                }
            }
        }

        // Spontaneous fire outbreak: Settler+ major cities only, after 10m grace period,
        // strictly originating on residential Houses (never spontaneously on workshops/farms/booths).
        const std::uint32_t pkind = tc.players.kind(city.owner);
        const bool is_major = (pkind == 8u || pkind == 11u || pkind == 12u);
        const std::uint32_t outbreak_odds = fire_outbreak_odds(tc.gameplay.fires);
        if (outbreak_odds != 0u && gather_tick && burning_blds.empty() && has_settler_plus && total_pop >= 40u &&
            is_major && !house_burn_candidates.empty() && tc.tick >= 300000u &&
            !tc.settings.city_events_off() && !tc.rules.free_build_cheat) {
            const std::uint64_t roll =
                det_mix(island.index.v, city.number.v, (tc.tick / 7500u) ^ 0xF1AE1503ULL);
            if ((roll % outbreak_odds) == 0u) {
                const Building* pick = house_burn_candidates
                    [static_cast<std::size_t>((roll >> 8) % house_burn_candidates.size())];
                const TileXY pc = bldg_center(*pick, tc.types.find(pick->type));
                const bool protected_fire = covered_by_brigade(pc);
                if (!protected_fire || ((roll >> 24) % 5u) == 0u) {
                    fx.fire_actions.push_back(FireAction{FireAction::Kind::Ignite, pick->id, 100u});
                    emit_fire_notice(*pick);
                }
            }
        }
    }

    // Native settlement (kind == 14) evergreen trade economy: gently replenish native specialty
    // sell goods (trade_lists[1], up to 35t) and gradually consume European goods bought by natives
    // (trade_lists[0]) so player & AI trade routes with tribes stay active all game.
    // Note: Free Trader commerce is no longer timer-based here; Venetian vessels physically dock
    // and execute the authentic HE 7-stage trade pipeline via ai_trader.cpp -> kWireTraderAction.
    if (gather_tick && tc.players.kind(city.owner) == 14u) {
        if (ai_detail::crossed_period(tc.tick, city.tick_stamp, 15000u)) {
            if (city.trade_lists.size() > 1u) {
                const std::uint32_t cap_t = std::min<std::uint32_t>(city.stock.capacity, 35u * kTon);
                for (const TradeEntry& te : city.trade_lists[1]) {
                    if (te.goods != 0u && te.goods < city.stock.stock.size() &&
                        city.stock.stock[te.goods] < cap_t) {
                        (void)city.stock.add(te.goods, kTon);
                    }
                }
            }
            if (!city.trade_lists.empty()) {
                for (const TradeEntry& te : city.trade_lists[0]) {
                    if (te.goods != 0u && te.goods < city.stock.stock.size() &&
                        city.stock.stock[te.goods] >= kTon) {
                        city.stock.stock[te.goods] -= kTon;
                    }
                }
            }
        }
    }
}

// --- 2. Enhanced Figure Tick: Workers, Civilians, Wildlife, Hunter/Scout/Soldier & Naval ---
std::int64_t det_isqrt64(std::int64_t n) {
    if (n <= 0) return 0;
    std::uint64_t x = static_cast<std::uint64_t>(n);
    std::uint64_t r = 0;
    std::uint64_t bit = std::uint64_t{1} << 62;
    while (bit > x) bit >>= 2;
    while (bit != 0) {
        if (x >= r + bit) {
            x -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return static_cast<std::int64_t>(r);
}

enum class WanderRole : std::uint8_t { Wildlife, Hunter, Scout, Soldier };

std::uint8_t dir16_from_delta(std::int64_t dx, std::int64_t dy) {
    if (dx == 0 && dy == 0) {
        return 0u;
    }
    // Pure integer 16-direction compass: dir16 0=(-x,0), 4=(0,+y), 8=(+x,0), 12=(0,-y).
    const std::int64_t u = -dx;
    const std::int64_t v = dy;
    const std::uint64_t au = static_cast<std::uint64_t>(u < 0 ? -u : u);
    const std::uint64_t av = static_cast<std::uint64_t>(v < 0 ? -v : v);
    std::uint8_t s = 4u;
    if (av * 1000ULL < au * 199ULL) {
        s = 0u;
    } else if (av * 1000ULL < au * 668ULL) {
        s = 1u;
    } else if (av * 1000ULL < au * 1497ULL) {
        s = 2u;
    } else if (av * 1000ULL < au * 5027ULL) {
        s = 3u;
    }
    if (u >= 0 && v >= 0) {
        return s;
    }
    if (u < 0 && v >= 0) {
        return static_cast<std::uint8_t>(8u - s);
    }
    if (u < 0 && v < 0) {
        return static_cast<std::uint8_t>(8u + s);
    }
    return static_cast<std::uint8_t>((16u - s) & 15u);
}

std::uint64_t det_mix(std::uint64_t a, std::uint64_t b, std::uint64_t c) {
    std::uint64_t x = a * 0x9E3779B97F4A7C15ULL ^ (b + 0xBF58476D1CE4E5B9ULL) ^ (c << 17);
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

bool tile_walkable_land(const Island& isl, const TypeRegistry& types, const SimConfig& cfg,
                        std::int32_t wx, std::int32_t wy, bool avoid_roads, bool strict_inland,
                        bool through_plants = false, bool allow_forest = false) {
    const TileRect r = isl.rect();
    const std::int32_t pad = strict_inland ? 3 : 1;
    if (wx < r.x0 + pad || wy < r.y0 + pad ||
        wx + pad >= r.x0 + static_cast<std::int32_t>(r.w) ||
        wy + pad >= r.y0 + static_cast<std::int32_t>(r.h)) {
        return false;
    }
    const Slot idx = isl.tile_index(wx, wy);
    if (idx == kNoSlot) {
        return false;
    }
    const auto grid = VertexGrid::of(isl);
    if (grid.ok()) {
        // Reject steep mountain cliffs & rocky vertical slopes (hi - lo > 16): flat/gently-sloping
        // mountain passes & rocky plateaus (height 64, 80, 96+ with hi - lo <= 16) stay walkable
        // for Scouts & Soldiers; wildlife (strict_inland) still stays off elevated mountain ridges.
        const auto h00 = grid.at(wx, wy);
        const auto h10 = grid.at(wx + 1, wy);
        const auto h01 = grid.at(wx, wy + 1);
        const auto h11 = grid.at(wx + 1, wy + 1);
        if (!h00 || !h10 || !h01 || !h11) {
            return false;
        }
        const std::uint8_t lo_h = std::min({*h00, *h10, *h01, *h11});
        const std::uint8_t hi_h = std::max({*h00, *h10, *h01, *h11});
        // Wildlife (strict_inland) stays on flat lowland (slope <= 16, height < 64).
        // Land units (Scout/Soldiers) walk gentle hills and elevated mountain passes (slope <= 36:
        // original .isd 2-step ramps can encode 95->128 = 33) while still blocked by steep cliffs.
        const unsigned max_slope = strict_inland ? 16u : 36u;
        if (static_cast<unsigned>(hi_h - lo_h) > max_slope) {
            return false;
        }
        if (strict_inland && hi_h >= 64u) {
            return false;
        }
        if (!strict_inland) {
            const std::uint32_t deck_oid = isl.tiles.object(idx);
            const bool is_bridge_or_pier =
                (deck_oid >= 2509u && deck_oid <= 2519u) ||
                (deck_oid >= 2529u && deck_oid <= 2537u) ||
                (deck_oid >= 3955u && deck_oid <= 3998u);
            // Authentic water closure: 4-corner mean >= 32 (and no sea corner 0),
            // allowing units onto dry pebble beaches adjacent to h=16 shallow water, plus bridges/piers.
            const unsigned mean_h =
                (static_cast<unsigned>(*h00) + static_cast<unsigned>(*h10) +
                 static_cast<unsigned>(*h01) + static_cast<unsigned>(*h11)) /
                4u;
            if (!is_bridge_or_pier && (mean_h < 32u || lo_h == 0u)) {
                return false;
            }
        } else {
            const std::int32_t lo = -1;
            const std::int32_t hi = 2;
            for (std::int32_t dy = lo; dy <= hi; ++dy) {
                for (std::int32_t dx = lo; dx <= hi; ++dx) {
                    const auto vh = grid.at(wx + dx, wy + dy);
                    if (!vh.has_value() || *vh < 32u) {
                        return false;
                    }
                    if (*vh >= 80u) {
                        return false; // stay off jagged high-mountain ridges
                    }
                    // Keep wildlife off coastal sand beaches (32) right next to shallow water.
                    if (dx >= 0 && dx <= 1 && dy >= 0 && dy <= 1 && *vh < 34u) {
                        for (std::int32_t sy = -2; sy <= 2; ++sy) {
                            for (std::int32_t sx = -2; sx <= 2; ++sx) {
                                const auto sh = grid.at(wx + sx, wy + sy);
                                if (!sh.has_value() || *sh < 28u) {
                                    return false;
                                }
                            }
                        }
                    }
                }
            }
        }
        if (strict_inland) {
            // Stay clear of rocky mountain spires (height >= 64) and their immediate apron.
            for (std::int32_t dy = -1; dy <= 2; ++dy) {
                for (std::int32_t dx = -1; dx <= 2; ++dx) {
                    if (const auto mvh = grid.at(wx + dx, wy + dy); mvh && *mvh >= 64u) {
                        return false;
                    }
                }
            }
        }
    } else if (isl.terrain && idx < isl.terrain->height.size() && isl.terrain->height[idx] < 32u) {
        return false;
    }
    const std::uint32_t cur_obj = isl.tiles.object(idx);
    const BuildingType* cur_bt = cur_obj != 0u ? types.find(TypeId{cur_obj}) : nullptr;
    const bool cur_is_plant =
        cur_bt != nullptr &&
        (cur_bt->prodtype == 225u || cur_bt->prodtype == 226u || cur_bt->prodtype == 227u);
    const bool bypass_walk_mask = through_plants || (allow_forest && cur_is_plant);
    const std::uint16_t wc = isl.tiles.walk_code(idx);
    // Roads (Anlagen 2500-2537) have walk_code == 0 and are walkable when !avoid_roads.
    if ((!bypass_walk_mask && ((isl.tiles.walk_mask(idx) & 0x1ffu) == 0x1ffu || wc == 3u)) ||
        (avoid_roads && wc == 0u)) {
        return false;
    }
    const std::int32_t rpad = strict_inland ? 2 : 0;
    for (std::int32_t ry = -rpad; ry <= rpad; ++ry) {
        for (std::int32_t rx = -rpad; rx <= rpad; ++rx) {
            const Slot nidx = isl.tile_index(wx + rx, wy + ry);
            if (nidx == kNoSlot) {
                return false;
            }
            const std::uint32_t nobj = isl.tiles.object(nidx);
            if (nobj >= 2701u && nobj <= 2707u) {
                return false; // river, waterfall, or river mouth
            }
            const std::uint16_t nwc = isl.tiles.walk_code(nidx);
            if ((!bypass_walk_mask && nwc == 3u) || (avoid_roads && nwc == 0u)) {
                return false;
            }
        }
    }
    if (strict_inland) {
        // Keep wildlife 4 tiles clear of town courtyards/building footprints and 1 tile clear of roads.
        for (std::int32_t by = -4; by <= 4; ++by) {
            for (std::int32_t bx = -4; bx <= 4; ++bx) {
                const Slot bidx = isl.tile_index(wx + bx, wy + by);
                if (bidx == kNoSlot) {
                    continue;
                }
                const std::uint32_t bobj = isl.tiles.object(bidx);
                if (bobj == 0u) {
                    continue;
                }
                if (const BuildingType* bbt = types.find(TypeId{bobj}); bbt != nullptr) {
                    if (cfg.layout.list_for(bbt->prodtype).has_value()) {
                        return false;
                    }
                    if (avoid_roads && std::abs(bx) <= 1 && std::abs(by) <= 1 &&
                        (bbt->flags_word & kRoadFlag) != 0u) {
                        return false;
                    }
                }
            }
        }
    }
    const std::uint32_t obj = isl.tiles.object(idx);
    if (obj != 0u) {
        const BuildingType* bt = types.find(TypeId{obj});
        if (bt != nullptr) {
            if (cfg.layout.list_for(bt->prodtype).has_value()) {
                return false; // real building footprint
            }
            // Block solid mountain rocks, cliffs, boulders, ore crags, and fortification walls
            // (FELSEN 321, KLIPPE 322, STEIN 323, ROHSTSPEZ 324, walls/fences 201/257/258).
            if (bt->prodtype == 321u || bt->prodtype == 322u || bt->prodtype == 323u ||
                bt->prodtype == 324u || bt->prodtype == 201u || bt->prodtype == 257u ||
                bt->prodtype == 258u) {
                return false;
            }
            if (avoid_roads && (bt->flags_word & kRoadFlag) != 0u) {
                return false;
            }
        }
    }
    return true;
}

bool tile_walkable_for_wildlife(const Island& isl, const TickContext& tc, std::int32_t wx,
                                std::int32_t wy, bool avoid_roads, bool strict_inland = true) {
    return tile_walkable_land(isl, tc.types, tc.cfg, wx, wy, avoid_roads, strict_inland);
}

// Finds a walkable land tile immediately outside building `b`'s footprint (rings 1..6) so
// spawned or unstuck hunters never start trapped inside a 3x3 lodge footprint.
std::optional<std::pair<std::int32_t, std::int32_t>>
find_walkable_perimeter_tile(const Island& isl, const TickContext& tc, const Building& b) {
    const BuildingType* bt = tc.types.find(b.type);
    const auto [fw, fh] = bt != nullptr ? footprint(*bt, b.rotation)
                                        : std::pair<std::uint32_t, std::uint32_t>{1u, 1u};
    const std::int32_t x0 = b.x;
    const std::int32_t y0 = b.y;
    const std::int32_t x1 = b.x + static_cast<std::int32_t>(fw) - 1;
    const std::int32_t y1 = b.y + static_cast<std::int32_t>(fh) - 1;
    for (std::int32_t rad = 1; rad <= 6; ++rad) {
        for (std::int32_t wy = y0 - rad; wy <= y1 + rad; ++wy) {
            for (std::int32_t wx = x0 - rad; wx <= x1 + rad; ++wx) {
                if (wx >= x0 && wx <= x1 && wy >= y0 && wy <= y1) {
                    continue;
                }
                if (tile_walkable_for_wildlife(isl, tc, wx, wy, false, false)) {
                    return std::pair<std::int32_t, std::int32_t>{wx, wy};
                }
            }
        }
    }
    return std::nullopt;
}

/// Deterministic integer A* pathfinder for player-controlled land units (Scout, Soldiers).
/// Walks roads (cost 10), open ground & mountain passes (cost 20, height >= 32, slope <= 32),
/// and routes cleanly around steep mountain cliffs, water, rivers, and buildings.
std::vector<FixedPos> find_land_unit_path(const Island& isl, const TypeRegistry& types,
                                          const SimConfig& cfg, FixedPos start_pos,
                                          std::int32_t req_gx, std::int32_t req_gy,
                                          LandPathCache* cache = nullptr) {
    const TileRect r = isl.rect();
    if (r.w == 0u || r.h == 0u) {
        return {};
    }
    const std::int32_t sx =
        std::clamp(tile_of_q8(start_pos.x), r.x0, r.x0 + static_cast<std::int32_t>(r.w) - 1);
    const std::int32_t sy =
        std::clamp(tile_of_q8(start_pos.y), r.y0, r.y0 + static_cast<std::int32_t>(r.h) - 1);
    std::int32_t gx = std::clamp(req_gx, r.x0, r.x0 + static_cast<std::int32_t>(r.w) - 1);
    std::int32_t gy = std::clamp(req_gy, r.y0, r.y0 + static_cast<std::int32_t>(r.h) - 1);
    const std::int32_t clamped_gx = gx;
    const std::int32_t clamped_gy = gy;

    // Caller-owned generational scratch + 64-entry deterministic route cache (never mutates
    // const Island&; keyed on walk_writes() + incremental dirty 8x8 chunks so tree/crop phase
    // updates never thrash the cache).
    LandPathCache local_cache;
    LandPathCache& lp = (cache != nullptr) ? *cache : local_cache;
    const std::size_t w = r.w;
    const std::size_t h = r.h;
    const std::size_t total = w * h;
    const std::uint64_t walk_w = isl.tiles.walk_writes();
    const std::uint64_t bldg_rev = isl.cache.building_revision;
    const std::uint64_t types_n = static_cast<std::uint64_t>(types.types().size());
    const auto& ws = isl.tiles.walk_stamps();
    const bool geometry_changed = lp.island_id != isl.index.v || lp.grid_w != r.w ||
                                  lp.grid_h != r.h || lp.types_count != types_n ||
                                  lp.walk_kind.size() != total;
    if (geometry_changed) {
        lp.island_id = isl.index.v;
        lp.grid_w = r.w;
        lp.grid_h = r.h;
        lp.types_count = types_n;
        lp.walk_writes = walk_w;
        lp.building_revision = bldg_rev;
        lp.search_gen = 0u;
        lp.route_gen = 1u;
        lp.g_score.assign(total, 0u);
        lp.parent.assign(total, 0u);
        lp.visited_gen.assign(total, 0u);
        lp.closed_gen.assign(total, 0u);
        lp.walk_kind.assign(total, -1);
        lp.chunk_walk_stamps = ws;
        lp.routes.assign(64u, LandRouteEntry{});
    } else if (lp.walk_writes != walk_w || lp.building_revision != bldg_rev) {
        const std::uint32_t edge = isl.tiles.chunk_edge();
        if (lp.building_revision != bldg_rev || lp.chunk_walk_stamps.size() != ws.size() ||
            edge == 0u) {
            std::fill(lp.walk_kind.begin(), lp.walk_kind.end(), std::int8_t{-1});
            lp.chunk_walk_stamps = ws;
        } else {
            const std::uint32_t cx_n = (r.w + edge - 1u) / edge;
            for (std::size_t ci = 0; ci < ws.size(); ++ci) {
                if (lp.chunk_walk_stamps[ci] == ws[ci]) {
                    continue;
                }
                lp.chunk_walk_stamps[ci] = ws[ci];
                const std::uint32_t c_col = static_cast<std::uint32_t>(ci % cx_n);
                const std::uint32_t c_row = static_cast<std::uint32_t>(ci / cx_n);
                const std::size_t x0 = static_cast<std::size_t>(c_col) * edge;
                const std::size_t y0 = static_cast<std::size_t>(c_row) * edge;
                const std::size_t x1 = std::min(x0 + edge, w);
                const std::size_t y1 = std::min(y0 + edge, h);
                for (std::size_t py = y0; py < y1; ++py) {
                    std::fill(lp.walk_kind.begin() + static_cast<std::ptrdiff_t>(py * w + x0),
                              lp.walk_kind.begin() + static_cast<std::ptrdiff_t>(py * w + x1),
                              std::int8_t{-1});
                }
            }
        }
        lp.walk_writes = walk_w;
        lp.building_revision = bldg_rev;
        if (++lp.route_gen == 0u) {
            lp.route_gen = 1u;
            for (auto& re : lp.routes) {
                re.valid_gen = 0u;
            }
        }
    }
    if (lp.routes.size() < 64u) {
        lp.routes.assign(64u, LandRouteEntry{});
    }
    const std::uint32_t route_hash =
        (static_cast<std::uint32_t>(sx) * 73856093u) ^
        (static_cast<std::uint32_t>(sy) * 19349663u) ^
        (static_cast<std::uint32_t>(clamped_gx) * 83492791u) ^
        (static_cast<std::uint32_t>(clamped_gy) * 2654435761u);
    LandRouteEntry& rslot = lp.routes[route_hash & 63u];
    if (rslot.valid_gen == lp.route_gen && rslot.sx == sx && rslot.sy == sy &&
        rslot.gx == clamped_gx && rslot.gy == clamped_gy) {
        if (rslot.waypoints.empty()) {
            return {};
        }
        std::vector<FixedPos> out;
        out.reserve(rslot.waypoints.size() + 1u);
        out.push_back(start_pos);
        for (const TileXY& wp : rslot.waypoints) {
            out.push_back(FixedPos{wp.x * 256 + 128, wp.y * 256 + 128});
        }
        return out;
    }

    auto to_idx = [&](std::int32_t wx, std::int32_t wy) -> std::size_t {
        return static_cast<std::size_t>(wy - r.y0) * w + static_cast<std::size_t>(wx - r.x0);
    };
    auto raw_cell_kind = [&](std::int32_t wx, std::int32_t wy) -> std::int8_t {
        if (wx < r.x0 || wy < r.y0 || wx >= r.x0 + static_cast<std::int32_t>(w) ||
            wy >= r.y0 + static_cast<std::int32_t>(h)) {
            return 0;
        }
        const std::size_t idx = to_idx(wx, wy);
        if (lp.walk_kind[idx] != -1) {
            return lp.walk_kind[idx];
        }
        if (!tile_walkable_land(isl, types, cfg, wx, wy, /*avoid_roads=*/false,
                                /*strict_inland=*/false, /*through_plants=*/false,
                                /*allow_forest=*/true)) {
            lp.walk_kind[idx] = 0;
            return 0;
        }
        const Slot ti = isl.tile_index(wx, wy);
        const std::uint32_t oid = ti != kNoSlot ? isl.tiles.object(ti) : 0u;
        const BuildingType* bt = oid != 0u ? types.find(TypeId{oid}) : nullptr;
        const bool is_road =
            (ti != kNoSlot && isl.tiles.walk_code(ti) == 0u) ||
            (bt != nullptr &&
             (bt->walk_class == 1u || (bt->flags_word & kRoadFlag) != 0u || bt->prodtype == 198u));
        lp.walk_kind[idx] = is_road ? 2 : 1;
        return lp.walk_kind[idx];
    };
    auto walkable = [&](std::int32_t wx, std::int32_t wy) -> bool {
        return raw_cell_kind(wx, wy) != 0;
    };

    auto store_route = [&](const std::vector<TileXY>& wps) {
        rslot.sx = sx;
        rslot.sy = sy;
        rslot.gx = clamped_gx;
        rslot.gy = clamped_gy;
        rslot.valid_gen = lp.route_gen;
        rslot.waypoints = wps;
    };

    // If the clicked target is on water, a steep ore peak, or a building, snap to the nearest
    // walkable land / mountain-pass tile (so clicking a ship walks to the beach, and clicking a
    // mountain peak walks right up the pass next to the ore deposit).
    if (!walkable(gx, gy)) {
        std::optional<TileXY> best;
        std::int64_t best_score = std::numeric_limits<std::int64_t>::max();
        for (int rad = 1; rad <= 18 && !best; ++rad) {
            for (int dy = -rad; dy <= rad; ++dy) {
                for (int dx = -rad; dx <= rad; ++dx) {
                    if (std::max(std::abs(dx), std::abs(dy)) != rad) {
                        continue;
                    }
                    const std::int32_t cx = gx + dx;
                    const std::int32_t cy = gy + dy;
                    if (!walkable(cx, cy)) {
                        continue;
                    }
                    const std::int64_t d2_goal =
                        static_cast<std::int64_t>(dx) * dx + static_cast<std::int64_t>(dy) * dy;
                    const std::int64_t d2_start =
                        static_cast<std::int64_t>(cx - sx) * (cx - sx) +
                        static_cast<std::int64_t>(cy - sy) * (cy - sy);
                    const std::int64_t score = d2_goal * 1024 + d2_start;
                    if (score < best_score) {
                        best_score = score;
                        best = TileXY{cx, cy};
                    }
                }
            }
        }
        if (!best) {
            store_route({});
            return {};
        }
        gx = best->x;
        gy = best->y;
    }

    if (sx == gx && sy == gy) {
        const std::vector<TileXY> wps = {TileXY{gx, gy}};
        store_route(wps);
        return {start_pos, FixedPos{gx * 256 + 128, gy * 256 + 128}};
    }

    const std::size_t start_idx = to_idx(sx, sy);
    const std::size_t goal_idx = to_idx(gx, gy);

    const std::uint32_t kInf = 0x3FFFFFFFu;
    if (++lp.search_gen == 0u) {
        lp.search_gen = 1u;
        std::fill(lp.visited_gen.begin(), lp.visited_gen.end(), 0u);
        std::fill(lp.closed_gen.begin(), lp.closed_gen.end(), 0u);
    }
    const std::uint32_t gen = lp.search_gen;
    auto cell_kind = [&](std::int32_t wx, std::int32_t wy) -> std::int8_t {
        if (wx < r.x0 || wy < r.y0 || wx >= r.x0 + static_cast<std::int32_t>(w) ||
            wy >= r.y0 + static_cast<std::int32_t>(h)) {
            return 0;
        }
        if (to_idx(wx, wy) == start_idx) {
            return 1;
        }
        return raw_cell_kind(wx, wy);
    };

    auto heuristic = [&](std::int32_t wx, std::int32_t wy) -> std::uint32_t {
        const std::uint32_t adx = static_cast<std::uint32_t>(std::abs(gx - wx));
        const std::uint32_t ady = static_cast<std::uint32_t>(std::abs(gy - wy));
        const std::uint32_t mn = std::min(adx, ady);
        // Scale close to open-ground step cost (20/28) so open meadows expand a thin beam instead
        // of a 12k-node Dijkstra disc, while roads (10/14) still pull routes strongly onto streets.
        return 18u * (adx + ady) - 11u * mn;
    };

    struct Node {
        std::uint32_t f;
        std::uint32_t idx;
        bool operator>(const Node& o) const {
            return f != o.f ? f > o.f : idx > o.idx;
        }
    };
    std::priority_queue<Node, std::vector<Node>, std::greater<Node>> open;
    lp.visited_gen[start_idx] = gen;
    lp.g_score[start_idx] = 0u;
    lp.parent[start_idx] = kInf;
    open.push(Node{heuristic(sx, sy), static_cast<std::uint32_t>(start_idx)});

    static constexpr std::array<std::pair<std::int32_t, std::int32_t>, 8> kDirs = {{
        {1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {1, -1}, {-1, 1}, {-1, -1},
    }};

    std::size_t best_idx = start_idx;
    std::uint32_t best_h = heuristic(sx, sy);
    std::uint32_t pops = 0u;
    const std::uint32_t kMaxPops = 12000u;

    while (!open.empty() && pops < kMaxPops) {
        const Node cur = open.top();
        open.pop();
        if (lp.closed_gen[cur.idx] == gen) {
            continue;
        }
        lp.closed_gen[cur.idx] = gen;
        ++pops;

        const std::int32_t cx = r.x0 + static_cast<std::int32_t>(cur.idx % w);
        const std::int32_t cy = r.y0 + static_cast<std::int32_t>(cur.idx / w);
        const std::uint32_t ch = heuristic(cx, cy);
        if (ch < best_h) {
            best_h = ch;
            best_idx = cur.idx;
        }
        if (cur.idx == goal_idx) {
            best_idx = goal_idx;
            break;
        }

        const std::uint32_t cur_g = lp.g_score[cur.idx];
        for (const auto& [ddx, ddy] : kDirs) {
            const std::int32_t nx = cx + ddx;
            const std::int32_t ny = cy + ddy;
            const std::int8_t nk = cell_kind(nx, ny);
            if (nk == 0) {
                continue;
            }
            const bool diag = (ddx != 0 && ddy != 0);
            if (diag && (cell_kind(cx + ddx, cy) == 0 || cell_kind(cx, cy + ddy) == 0)) {
                continue; // prevent corner-cutting across steep cliffs or buildings
            }
            const std::size_t nidx = to_idx(nx, ny);
            if (lp.closed_gen[nidx] == gen) {
                continue;
            }
            const std::uint32_t step = (nk == 2) ? (diag ? 14u : 10u) : (diag ? 28u : 20u);
            const std::uint32_t ng = cur_g + step;
            const std::uint32_t old_g = (lp.visited_gen[nidx] == gen) ? lp.g_score[nidx] : kInf;
            if (ng < old_g) {
                lp.visited_gen[nidx] = gen;
                lp.g_score[nidx] = ng;
                lp.parent[nidx] = cur.idx;
                open.push(Node{ng + heuristic(nx, ny), static_cast<std::uint32_t>(nidx)});
            }
        }
    }

    if (best_idx == start_idx) {
        store_route({});
        return {};
    }
    std::vector<TileXY> rev;
    for (std::size_t cur = best_idx; cur != start_idx && cur < total; cur = lp.parent[cur]) {
        rev.push_back(TileXY{r.x0 + static_cast<std::int32_t>(cur % w),
                             r.y0 + static_cast<std::int32_t>(cur / w)});
        if (lp.parent[cur] == kInf) {
            break;
        }
    }
    std::reverse(rev.begin(), rev.end());
    if (rev.empty()) {
        store_route({});
        return {};
    }
    // Compress collinear tiles so routes stay short while following every corner cleanly.
    std::vector<TileXY> wps;
    wps.reserve(rev.size());
    std::vector<FixedPos> out;
    out.reserve(rev.size() + 1);
    out.push_back(start_pos);
    std::int32_t prev_x = sx;
    std::int32_t prev_y = sy;
    for (std::size_t i = 0; i < rev.size(); ++i) {
        const bool last = (i + 1 == rev.size());
        const std::int32_t dx0 = rev[i].x - prev_x;
        const std::int32_t dy0 = rev[i].y - prev_y;
        const bool turn =
            last || ((rev[i + 1].x - rev[i].x) != dx0 || (rev[i + 1].y - rev[i].y) != dy0);
        if (turn) {
            wps.push_back(rev[i]);
            out.push_back(FixedPos{rev[i].x * 256 + 128, rev[i].y * 256 + 128});
        }
        prev_x = rev[i].x;
        prev_y = rev[i].y;
    }
    store_route(wps);
    return out;
}

// Exact Anno 1503 land unit classification & combat rules.
// Unit IDs: 700 Pikeman, 701 Archer, 702 Lancer, 703 Musketeer (heavy sword+musket),
// 704 Swordsman, 705 Cavalry, 706 Catapult, 708 Marksman, 709 Crossbowman, 710 Cannon,
// 711 Mortar, 712 Siege Tower, 713 Crew, 716 Medic, 717 Scout (+ 718 Pack Mule).
bool is_cavalry_unit_kind(std::uint32_t kind) {
    return kind == 705u;
}

bool is_infantry_unit_kind(std::uint32_t kind) {
    return kind == 700u || kind == 701u || kind == 702u || kind == 704u || kind == 709u;
}

bool is_lance_unit_kind(std::uint32_t kind) {
    return kind == 700u || kind == 702u;
}

std::uint32_t compute_land_counter_percent(std::uint32_t atk_kind, std::uint32_t def_kind) {
    if (is_lance_unit_kind(atk_kind) && def_kind == 705u) {
        return 118u; // Pikeman / Lancer vs Cavalry: +18%
    }
    if (atk_kind == 705u) {
        if (is_lance_unit_kind(def_kind)) {
            return 82u; // Cavalry vs Pikeman / Lancer: -18%
        }
        if (def_kind == 717u || def_kind == 704u || def_kind == 701u || def_kind == 709u ||
            def_kind == 708u || def_kind == 716u || def_kind == 713u) {
            return 110u; // Cavalry vs Scout/Swordsman/Archer/Crossbow/Marksman/Medic/Crew: +10%
        }
    }
    if (atk_kind == 703u) {
        if (def_kind == 704u || is_lance_unit_kind(def_kind) || def_kind == 716u ||
            def_kind == 713u) {
            return 110u; // Musketeer vs Swordsman/Pikeman/Lancer/Medic/Crew: +10%
        }
    }
    return 100u;
}

std::uint32_t compute_land_unit_upkeep(std::uint32_t kind) {
    switch (kind) {
    case 713u: case 717u: return 1u;
    case 700u: case 701u: case 702u: case 704u: case 708u: case 709u: return 2u;
    case 705u: return 3u;
    case 703u: return 4u;
    case 706u: case 710u: case 711u: case 716u: return 5u;
    case 712u: return 10u;
    default: return 0u;
    }
}

/// The recruitable unit that natives, pirates and the persons of the missions fight like: the one
/// of the same BEWOHNTYPE (FigurenHeader.dat).
std::uint32_t fights_like(std::uint32_t kind) {
    switch (kind) {
    case 251u: case 310u: case 385u: case 388u: case 397u: case 607u:
    case 800u: case 801u: case 802u: case 817u: case 818u: return 704u; // swordsman
    case 339u: return 701u;            // archer
    case 373u: return 702u;            // lancer
    case 345u: case 383u: return 705u; // cavalry
    case 609u: return 708u;            // marksman
    default: return kind;
    }
}

LandUnitCombatStats compute_land_combat_stats(std::uint32_t kind, std::uint32_t job,
                                              const Player* owner) {
    const auto has = [&](std::uint32_t rid) {
        return owner != nullptr && owner->research.researched(rid);
    };
    LandUnitCombatStats s;
    s.upkeep = compute_land_unit_upkeep(kind);
    if (job == kJobScoutPatrol || kind == 717u) {
        s.range_tiles = 1;
        s.range_q8 = 128;
        s.dmg = 30u;
        s.cooldown_ticks = 750u; // 1.50s
        s.upkeep = 1u;
        return s;
    }
    switch (fights_like(kind)) {
    case 700u: // Pikeman
        s.range_tiles = 1; s.range_q8 = 192; s.dmg = 40u; s.cooldown_ticks = 750u;
        return s;
    case 701u: { // Archer (ID 7 Hardened Arrowheads, ID 8 Feathered Shafts, ID 11 Fire Arrows)
        s.range_tiles = 8 + (has(kResearchFeatheredShafts) ? 1 : 0);
        s.range_q8 = s.range_tiles * 256;
        s.dmg = has(kResearchHardenedArrowheads) ? ((70u * 140u) / 128u) : 70u;
        s.ranged = true;
        s.high_arc = true;
        s.cooldown_ticks = 700u; // 1.40s
        s.can_damage_ships = true;
        s.can_damage_buildings = has(kResearchFireArrows);
        return s;
    }
    case 702u: // Lancer
        s.range_tiles = 1; s.range_q8 = 224; s.dmg = 170u; s.cooldown_ticks = 1250u;
        return s;
    case 703u: // Musketeer (heavy sword + musket melee specialist)
        s.range_tiles = 1; s.range_q8 = 192; s.dmg = 140u; s.cooldown_ticks = 850u;
        return s;
    case 704u: // Swordsman
        s.range_tiles = 1; s.range_q8 = 224; s.dmg = 80u; s.cooldown_ticks = 650u;
        return s;
    case 705u: // Cavalry
        s.range_tiles = 1; s.range_q8 = 192; s.dmg = 80u; s.cooldown_ticks = 500u;
        return s;
    case 706u: // Catapult
        s.range_tiles = 10; s.range_q8 = 2560; s.min_range_q8 = 768;
        s.dmg = 450u; s.cooldown_ticks = 4500u; s.splash_radius_q8 = 256;
        s.ranged = true; s.high_arc = true;
        s.can_damage_buildings = true; s.can_damage_ships = true;
        return s;
    case 708u: // Marksman (Rifleman; ID 13 Wheellock +1 range)
        s.range_tiles = 7 + (has(kResearchWheellock) ? 1 : 0);
        s.range_q8 = s.range_tiles * 256;
        s.dmg = 200u; s.cooldown_ticks = 1500u;
        s.ranged = true; s.high_arc = false; s.can_damage_ships = true;
        return s;
    case 709u: // Crossbowman (ID 10 Crossbow Range +1 range)
        s.range_tiles = 8 + (has(kResearchCrossbowRange) ? 1 : 0);
        s.range_q8 = s.range_tiles * 256;
        s.dmg = 90u; s.cooldown_ticks = 650u;
        s.ranged = true; s.high_arc = false; s.can_damage_ships = true;
        return s;
    case 710u: // Field Cannon (ID 22 Standardized Caliber +1 range, ID 23 Explosive Shells 1.5t splash)
        s.range_tiles = 9 + (has(kResearchStandardizedCaliber) ? 1 : 0);
        s.range_q8 = s.range_tiles * 256;
        s.min_range_q8 = 512;
        s.dmg = 400u; s.cooldown_ticks = 2000u;
        s.splash_radius_q8 = has(kResearchExplosiveShells) ? 384 : 128;
        s.ranged = true; s.high_arc = false;
        s.can_damage_buildings = true; s.can_damage_ships = true;
        return s;
    case 711u: // Mortar (ID 25 Mortar Powder +1 range)
        s.range_tiles = 10 + (has(kResearchMortarPowder) ? 1 : 0);
        s.range_q8 = s.range_tiles * 256;
        s.min_range_q8 = 768;
        s.dmg = 600u; s.cooldown_ticks = 3500u; s.splash_radius_q8 = 512;
        s.ranged = true; s.high_arc = true;
        s.can_damage_buildings = true; s.can_damage_ships = true;
        return s;
    case 712u: // Siege Tower (armored wall/gate assault tower; 0 unit dmg)
        s.range_tiles = 1; s.range_q8 = 256; s.dmg = 0u; s.cooldown_ticks = 500u;
        s.can_damage_buildings = true;
        return s;
    case 713u: // Crew
        s.range_tiles = 1; s.range_q8 = 224; s.dmg = 30u; s.cooldown_ticks = 750u;
        return s;
    case 716u: // Medic (non-combatant field healer)
        s.range_tiles = 6; s.range_q8 = 6 * 256; s.dmg = 0u; s.cooldown_ticks = 1400u;
        return s;
    default:
        s.range_tiles = 1; s.range_q8 = 192; s.dmg = 30u; s.cooldown_ticks = 750u;
        return s;
    }
}

std::uint32_t compute_land_unit_max_hp(std::uint32_t kind, const Player* /*owner*/) {
    switch (kind) {
    case 700u: return 500u;  // Pikeman
    case 701u: return 520u;  // Archer
    case 702u: return 1050u; // Lancer
    case 703u: return 1500u; // Musketeer
    case 704u: return 900u;  // Swordsman
    case 705u: return 1100u; // Cavalry
    case 706u: return 1100u; // Catapult
    case 708u: return 600u;  // Marksman
    case 709u: return 550u;  // Crossbowman
    case 710u: return 1100u; // Field Cannon
    case 711u: return 1100u; // Mortar
    case 712u: return 3000u; // Siege Tower
    case 713u: return 700u;  // Crew
    case 716u: return 350u;  // Medic
    case 717u: return 350u;  // Scout
    case 718u: return 400u;  // Pack Mule
    // Natives, pirates and the persons of the missions (FigurenHeader.dat).
    case 251u: return 200u;
    case 346u: return 40u;
    case 339u: case 373u: return 600u;
    case 397u: return 700u;
    case 383u: case 609u: return 800u;
    case 385u: case 801u: return 900u;
    case 310u: case 388u: case 800u: case 817u: return 1000u;
    case 802u: return 1050u;
    case 345u: return 1100u;
    case 607u: return 1300u;
    case 818u: return 1800u;
    default: return 350u;
    }
}

std::uint32_t apply_land_armor_mitigation(std::uint32_t dmg, std::uint32_t def_kind,
                                          const Player* def_owner) {
    if (dmg == 0u || def_owner == nullptr) {
        return dmg;
    }
    if (is_infantry_unit_kind(def_kind)) {
        if (def_owner->research.researched(kResearchInfantryArmor2)) {
            return std::max<std::uint32_t>(1u, (dmg * 108u) / 128u);
        }
        if (def_owner->research.researched(kResearchInfantryArmor1)) {
            return std::max<std::uint32_t>(1u, (dmg * 115u) / 128u);
        }
    } else if (is_cavalry_unit_kind(def_kind)) {
        if (def_owner->research.researched(kResearchCavalryArmor2)) {
            return std::max<std::uint32_t>(1u, (dmg * 108u) / 128u);
        }
        if (def_owner->research.researched(kResearchCavalryArmor1)) {
            return std::max<std::uint32_t>(1u, (dmg * 115u) / 128u);
        }
    }
    return dmg;
}

// 9-ring artillery splash falloff in 1/128ths indexed by min(8, dist_q8 * 8 / splash_radius_q8).
std::uint32_t apply_splash_falloff(std::uint32_t base_dmg, std::int64_t dist_q8,
                                   std::int32_t splash_radius_q8) {
    static constexpr std::array<std::uint32_t, 9> kSplashFalloff = {
        128u, 128u, 100u, 75u, 55u, 40u, 30u, 15u, 0u};
    if (splash_radius_q8 <= 0 || dist_q8 < 0) {
        return 0u;
    }
    const std::size_t idx = static_cast<std::size_t>(
        std::min<std::int64_t>(8LL, (dist_q8 * 8LL) / static_cast<std::int64_t>(splash_radius_q8)));
    return (base_dmg * kSplashFalloff[idx]) / 128u;
}

bool tile_grants_fortification_cover(const Island* isl, const TypeRegistry& types, std::int32_t tx,
                                     std::int32_t ty) {
    if (isl == nullptr) {
        return false;
    }
    const Slot ti = isl->tile_index(tx, ty);
    if (ti == kNoSlot) {
        return false;
    }
    const std::uint32_t oid = isl->tiles.object(ti);
    if (oid == 0u) {
        return false;
    }
    const BuildingType* bt = types.find(TypeId{oid});
    if (bt == nullptr) {
        return false;
    }
    return bt->cls == RuntimeClass::Tower || bt->cls == RuntimeClass::CannonTower ||
           (oid >= 2229u && oid <= 2255u);
}

bool is_wall_or_gate_building(const BuildingType& bt) {
    return bt.id.v == 2233u || bt.id.v == 2234u || bt.id.v == 2240u || bt.id.v == 2249u ||
           bt.prodtype == 132u || bt.prodtype == 133u;
}

enum : std::int32_t {
    kDisembarkAutoRangeTiles = 14,
    kDisembarkTargetRangeTiles = 14,
    kBoardRangeTiles = 16,
};

bool segment_walkable_for_wildlife(const Island& isl, const TickContext& tc, std::int32_t x0,
                                   std::int32_t y0, std::int32_t x1, std::int32_t y1,
                                   bool avoid_roads, bool strict_inland = true) {
    const std::int32_t steps = std::max(std::abs(x1 - x0), std::abs(y1 - y0));
    if (steps <= 0) {
        return tile_walkable_for_wildlife(isl, tc, x1, y1, avoid_roads, strict_inland);
    }
    // Sample at 2x resolution in Q24.8 space so diagonal segments cannot clip an unwalkable corner.
    const std::int32_t samples = steps * 2;
    const std::int64_t sx0 = static_cast<std::int64_t>(x0) * 256 + 128;
    const std::int64_t sy0 = static_cast<std::int64_t>(y0) * 256 + 128;
    const std::int64_t dx = static_cast<std::int64_t>(x1 - x0) * 256;
    const std::int64_t dy = static_cast<std::int64_t>(y1 - y0) * 256;
    // Consecutive samples often fall on the same tile; a tile's answer does not change within
    // the walk, so each tile is checked once.
    std::int32_t last_tx = 0;
    std::int32_t last_ty = 0;
    bool have_last = false;
    for (std::int32_t s = 1; s <= samples; ++s) {
        const std::int32_t qx = static_cast<std::int32_t>(sx0 + (dx * s) / samples);
        const std::int32_t qy = static_cast<std::int32_t>(sy0 + (dy * s) / samples);
        const std::int32_t tx = tile_of_q8(qx);
        const std::int32_t ty = tile_of_q8(qy);
        if (have_last && tx == last_tx && ty == last_ty) {
            continue;
        }
        if (!tile_walkable_for_wildlife(isl, tc, tx, ty, avoid_roads, strict_inland)) {
            return false;
        }
        last_tx = tx;
        last_ty = ty;
        have_last = true;
    }
    return true;
}

const Island* island_containing_pos(const TickContext& tc, const SerialWorld& sw, FixedPos pos) {
    const std::int32_t tx = tile_of_q8(pos.x);
    const std::int32_t ty = tile_of_q8(pos.y);
    for (std::uint32_t i = 0; i < tc.islands.count(); ++i) {
        const Island* isl = sw.island(IslandId{i});
        if (isl != nullptr && isl->tiles.contains(tx, ty)) {
            return isl;
        }
    }
    return nullptr;
}

void tick_wandering_figure(const TickContext& tc, SerialWorld& sw, Figure& fig, WanderRole role) {
    if (fig.expiry_stamp.has_value()) {
        fig.stamp = static_cast<std::uint16_t>(tc.t);
        return;
    }
    const std::uint64_t ticks =
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(tc.t) - fig.stamp);
    if (ticks == 0) {
        return;
    }
    fig.stamp = static_cast<std::uint16_t>(tc.t);
    const FigureType* ft = tc.types.find_figure_type(fig.kind);
    const bool is_wildlife = (role == WanderRole::Wildlife);
    const std::uint32_t speed = (ft != nullptr && ft->speed_q24 > 0)
                                    ? std::max<std::uint32_t>(8000u, (ft->speed_q24 * 3u) / 4u)
                                    : (is_wildlife ? 14000u : 20000u);

    // If a building, road, river or coast encroaches on a wildlife animal (or its active path),
    // relocate it strictly to clear inland wilderness (radius up to 48) or retire it if no
    // wilderness remains — never relax strict_inland near buildings or shoreline.
    if (is_wildlife) {
        if (const Island* cur_isl = island_containing_pos(tc, sw, fig.pos); cur_isl != nullptr) {
            const std::int32_t cx = tile_of_q8(fig.pos.x);
            const std::int32_t cy = tile_of_q8(fig.pos.y);
            if (!tile_walkable_for_wildlife(*cur_isl, tc, cx, cy, true, true)) {
                bool moved = false;
                for (std::int32_t r = 1; r <= 48 && !moved; ++r) {
                    for (std::int32_t dy = -r; dy <= r && !moved; ++dy) {
                        for (std::int32_t dx = -r; dx <= r && !moved; ++dx) {
                            if (std::abs(dx) != r && std::abs(dy) != r) {
                                continue;
                            }
                            if (tile_walkable_for_wildlife(*cur_isl, tc, cx + dx, cy + dy, true,
                                                           true)) {
                                fig.pos = FixedPos{(cx + dx) * 256 + 128, (cy + dy) * 256 + 128};
                                fig.transport.route.clear();
                                fig.transport.next = 0;
                                fig.transport.along = 0;
                                fig.transport.step = TransportStep::Load;
                                fig.transport.wait = 0;
                                moved = true;
                            }
                        }
                    }
                }
                if (!moved) {
                    (void)sw.end_figure(fig, tc.t);
                    return;
                }
            } else if (fig.transport.step == TransportStep::ToSource &&
                       !fig.transport.route.empty()) {
                const FixedPos& dest = fig.transport.route.back();
                if (!segment_walkable_for_wildlife(*cur_isl, tc, cx, cy, tile_of_q8(dest.x),
                                                   tile_of_q8(dest.y), true, true)) {
                    fig.transport.route.clear();
                    fig.transport.next = 0;
                    fig.transport.along = 0;
                    fig.transport.step = TransportStep::Load;
                    fig.transport.wait = 0;
                }
            }
        }
    }

    TransportState& tr = fig.transport;
    if (tr.step == TransportStep::ToSource && !tr.route.empty()) {
        const FixedPos prev = fig.pos;
        const auto rest = walk_ticks(fig.pos, WalkRef{tr.route, tr.next, tr.along}, ticks, speed);
        if (is_wildlife && fig.pos != prev) {
            if (const Island* step_isl = island_containing_pos(tc, sw, fig.pos);
                step_isl == nullptr ||
                !tile_walkable_for_wildlife(*step_isl, tc, tile_of_q8(fig.pos.x),
                                             tile_of_q8(fig.pos.y), true, true)) {
                fig.pos = prev;
                tr.route.clear();
                tr.next = 0;
                tr.along = 0;
                tr.step = TransportStep::Load;
                tr.wait = 0;
                return;
            }
        }
        if (fig.pos != prev) {
            fig.dir16 = dir16_from_delta(static_cast<std::int64_t>(fig.pos.x) - prev.x,
                                         static_cast<std::int64_t>(fig.pos.y) - prev.y);
        }
        if (!rest.has_value()) {
            return;
        }
        // Arrived at waypoint: graze / pause briefly
        const std::uint64_t h = det_mix(fig.id.v, tc.t, static_cast<std::uint64_t>(fig.pos.x));
        tr.step = TransportStep::Load;
        if (tr.wait == kManualMoveSentinel) {
            // Player-ordered Scout/Soldier stays at its destination instead of wandering away.
            tr.step = TransportStep::Load;
            return;
        }
        if (role == WanderRole::Scout) {
            tr.wait = static_cast<std::uint32_t>(400u + (h % 500u));
        } else if (role == WanderRole::Soldier) {
            tr.wait = static_cast<std::uint32_t>(900u + (h % 900u));
        } else if (role == WanderRole::Hunter) {
            tr.wait = static_cast<std::uint32_t>(600u + (h % 900u));
        } else {
            tr.wait = static_cast<std::uint32_t>(1100u + (h % 2400u));
        }
        return;
    }

    if (tr.wait == kManualMoveSentinel) {
        return;
    }
    if (tr.wait > ticks) {
        tr.wait = static_cast<std::uint32_t>(tr.wait - ticks);
        return;
    }
    tr.wait = 0;

    // For a hunter patrol, bind/leash to its home lodge and retire cleanly if demolished.
    const Island* isl = island_containing_pos(tc, sw, fig.pos);
    std::int32_t cur_x = tile_of_q8(fig.pos.x);
    std::int32_t cur_y = tile_of_q8(fig.pos.y);
    if (isl == nullptr) {
        tr.step = TransportStep::Load;
        tr.wait = 2000u;
        return;
    }
    std::int32_t anchor_x = cur_x;
    std::int32_t anchor_y = cur_y;
    bool has_anchor = false;
    if (tr.target.valid()) {
        const Building* home_b = sw.find_building(tr.target);
        if (home_b == nullptr) {
            if (role == WanderRole::Hunter) {
                (void)sw.end_figure(fig, tc.t);
                return;
            }
        } else if (role == WanderRole::Hunter || role == WanderRole::Soldier) {
            if (const auto perim = find_walkable_perimeter_tile(*isl, tc, *home_b)) {
                anchor_x = perim->first;
                anchor_y = perim->second;
            } else {
                anchor_x = home_b->x;
                anchor_y = home_b->y;
            }
            has_anchor = true;
        }
    }

    // Unstick hunters/soldiers standing inside an unwalkable building footprint (e.g. legacy saves).
    if (!is_wildlife && !tile_walkable_for_wildlife(*isl, tc, cur_x, cur_y, false, false)) {
        std::optional<std::pair<std::int32_t, std::int32_t>> rescue;
        if (has_anchor && tile_walkable_for_wildlife(*isl, tc, anchor_x, anchor_y, false, false)) {
            rescue = std::pair<std::int32_t, std::int32_t>{anchor_x, anchor_y};
        } else {
            for (std::int32_t rad = 1; rad <= 6 && !rescue.has_value(); ++rad) {
                for (std::int32_t wy = cur_y - rad; wy <= cur_y + rad && !rescue.has_value(); ++wy) {
                    for (std::int32_t wx = cur_x - rad; wx <= cur_x + rad; ++wx) {
                        if (tile_walkable_for_wildlife(*isl, tc, wx, wy, false, false)) {
                            rescue = std::pair<std::int32_t, std::int32_t>{wx, wy};
                            break;
                        }
                    }
                }
            }
        }
        if (rescue.has_value()) {
            cur_x = rescue->first;
            cur_y = rescue->second;
            fig.pos = FixedPos{cur_x * 256 + 128, cur_y * 256 + 128};
        }
    }

    const std::int32_t max_step =
        (role == WanderRole::Scout) ? 10 : ((role == WanderRole::Soldier) ? 4 : ((role == WanderRole::Hunter) ? 7 : 6));
    const std::int32_t leash = (role == WanderRole::Soldier) ? 9 : 11;
    for (std::uint64_t attempt = 0; attempt < 10; ++attempt) {
        const std::uint64_t h =
            det_mix(fig.id.v, tc.t + attempt * 97u, static_cast<std::uint64_t>(cur_x * 131 + cur_y));
        const std::uint64_t span = static_cast<std::uint64_t>(2 * max_step + 1);
        std::int32_t dx = static_cast<std::int32_t>((h & 0xFu) % span) - max_step;
        std::int32_t dy = static_cast<std::int32_t>(((h >> 8) & 0xFu) % span) - max_step;
        if (std::abs(dx) + std::abs(dy) < 2) {
            dx = (h & 1u) ? 2 : -2;
        }
        // Gently pull hunters/garrison soldiers back toward their home radius (with detour jitter on retries).
        if (has_anchor) {
            const std::int32_t dist_x = (cur_x + dx) - anchor_x;
            const std::int32_t dist_y = (cur_y + dy) - anchor_y;
            if (dist_x * dist_x + dist_y * dist_y > leash * leash) {
                const std::int32_t jx =
                    attempt == 0 ? 0 : static_cast<std::int32_t>((h >> 16) % 5u) - 2;
                const std::int32_t jy =
                    attempt == 0 ? 0 : static_cast<std::int32_t>((h >> 20) % 5u) - 2;
                dx = std::clamp(anchor_x - cur_x + jx, -max_step, max_step);
                dy = std::clamp(anchor_y - cur_y + jy, -max_step, max_step);
            }
        }
        const std::int32_t gx = cur_x + dx;
        const std::int32_t gy = cur_y + dy;
        if (!segment_walkable_for_wildlife(*isl, tc, cur_x, cur_y, gx, gy, is_wildlife, is_wildlife)) {
            continue;
        }
        const FixedPos goal{gx * 256 + 128, gy * 256 + 128};
        tr.route.clear();
        tr.route.push_back(fig.pos);
        tr.route.push_back(goal);
        tr.next = 1;
        tr.along = 0;
        tr.step = TransportStep::ToSource;
        fig.dir16 = dir16_from_delta(static_cast<std::int64_t>(goal.x) - fig.pos.x,
                                     static_cast<std::int64_t>(goal.y) - fig.pos.y);
        return;
    }
    tr.step = TransportStep::Load;
    tr.wait = 1500u;
}

void enhanced_figure_tick(void* /*ctx*/, const TickContext& tc, SerialWorld& sw, Figure& fig) {
    // Embarked crew goes down immediately when its parent ship sinks (prevents dangling live crew).
    if (fig.parent.valid()) {
        if (!fig.expiry_stamp.has_value()) {
            const Figure* par = sw.find_figure(fig.parent);
            if (par == nullptr || par->expiry_stamp.has_value()) {
                (void)sw.end_figure(fig, tc.t);
            }
        }
        return;
    }
    // A ship on the stocks does nothing until its build time has passed.
    if (fig.nav.has_value() && (fig.state_word & kShipOnStocksState) != 0u) {
        if (static_cast<std::uint32_t>(tc.tick) - fig.born >= ship_build_ticks(fig.kind)) {
            fig.state_word &= ~kShipOnStocksState;
        }
        return;
    }
    // Dispatch ALL standard land workers, harvest workers, fishers, farm animals, market carts,
    // workshop/inn carriers, house civilians, scouts, and garrison soldiers!
    if (!fig.nav.has_value() && !fig.parent.valid()) {
        const FixedPos before = fig.pos;
        bool handled = false;
        if (fig.harvest.has_value()) {
            handled = harvest_tick(tc, sw, fig);
        } else if (resident_runs_job(fig.job)) {
            handled = resident_tick(tc, sw, fig);
        } else if (transport_runs_job(fig.job)) {
            handled = transport_tick(tc, sw, fig);
        } else if (fig.job == kJobWildlife) {
            tick_wildlife_agent(tc, sw, fig);
            return;
        } else if (fig.job == kJobHunterPatrol) {
            // Retire legacy patrol hunters from older saves so authentic 0x0d bow hunters take over.
            (void)sw.end_figure(fig, tc.t);
            return;
        } else if (fig.job == 0x0Du) {
            tick_hunter_worker(tc, sw, fig);
            return;
        } else if (fig.job == kJobWhalerBoat) {
            tick_whaler_boat(tc, sw, fig);
            return;
        } else if (fig.job == kJobFirefighter) {
            // Authentic Fire Brigade firefighter (ROUTETYPE::LOESCH / Figure 145):
            // sprints along roads to burning buildings within the Fire Brigade's action_radius,
            // plays its 0x0c dousing animation while reducing fire intensity, chains to additional
            // fires in range, then walks back home and enters the Fire Brigade.
            const std::uint16_t dt =
                static_cast<std::uint16_t>(static_cast<std::uint16_t>(tc.t) - fig.stamp);
            if (dt == 0u) {
                return;
            }
            fig.stamp = static_cast<std::uint16_t>(tc.t);
            const Island* isl = island_containing_pos(tc, sw, fig.pos);
            const Building* home_b = fig.home.valid() ? sw.find_building(fig.home) : nullptr;
            if (isl == nullptr || home_b == nullptr) {
                (void)sw.end_figure(fig, tc.t);
                return;
            }
            const BuildingType* home_bt = tc.types.find(home_b->type);
            const auto [hfw, hfh] = home_bt != nullptr
                                        ? footprint(*home_bt, home_b->rotation)
                                        : std::pair<std::uint32_t, std::uint32_t>{3u, 3u};
            const std::int32_t hcx = home_b->x + static_cast<std::int32_t>(hfw / 2u);
            const std::int32_t hcy = home_b->y + static_cast<std::int32_t>(hfh / 2u);
            const std::int32_t hrad = static_cast<std::int32_t>(std::max(
                home_bt != nullptr ? home_bt->action_radius : 0u, kFireBrigadeServiceRadius));
            const FigureType* ft = tc.types.find_figure_type(fig.kind);
            const std::uint32_t speed =
                (ft != nullptr && ft->speed_q24 > 0u) ? ft->speed_q24 : 0x58u;

            auto dist_to_footprint = [&](const Building& b, std::int32_t tx,
                                         std::int32_t ty) -> std::int32_t {
                const BuildingType* bbt = tc.types.find(b.type);
                const auto [bfw, bfh] = bbt != nullptr
                                            ? footprint(*bbt, b.rotation)
                                            : std::pair<std::uint32_t, std::uint32_t>{2u, 2u};
                const std::int32_t dx =
                    (tx < b.x) ? (b.x - tx)
                               : ((tx >= b.x + static_cast<std::int32_t>(bfw))
                                      ? (tx - (b.x + static_cast<std::int32_t>(bfw) - 1))
                                      : 0);
                const std::int32_t dy =
                    (ty < b.y) ? (b.y - ty)
                               : ((ty >= b.y + static_cast<std::int32_t>(bfh))
                                      ? (ty - (b.y + static_cast<std::int32_t>(bfh) - 1))
                                      : 0);
                return std::max(dx, dy);
            };

            // Every fire in service range, the nearest to the firefighter first.
            struct FireInRange {
                const Building* bldg = nullptr;
                std::int32_t dist = 0; // tiles from the firefighter to its walls
                std::int64_t d2 = 0;
            };
            auto fires_in_range = [&]() -> std::vector<FireInRange> {
                std::vector<FireInRange> found;
                if (tc.fires == nullptr) {
                    return found;
                }
                const std::int32_t px = tile_of_q8(fig.pos.x);
                const std::int32_t py = tile_of_q8(fig.pos.y);
                for (const BuildingFire& bf : tc.fires->fires) {
                    const Building* cb = sw.find_building(bf.building);
                    if (cb == nullptr) {
                        continue;
                    }
                    const BuildingType* cbt = tc.types.find(cb->type);
                    const auto [cfw, cfh] = cbt != nullptr
                                                ? footprint(*cbt, cb->rotation)
                                                : std::pair<std::uint32_t, std::uint32_t>{2u, 2u};
                    const TileXY c{cb->x + static_cast<std::int32_t>(cfw / 2u),
                                   cb->y + static_cast<std::int32_t>(cfh / 2u)};
                    const std::int64_t hdx = static_cast<std::int64_t>(c.x) - hcx;
                    const std::int64_t hdy = static_cast<std::int64_t>(c.y) - hcy;
                    if (hdx * hdx + hdy * hdy > static_cast<std::int64_t>(hrad) * hrad) {
                        continue;
                    }
                    const std::int64_t fdx = static_cast<std::int64_t>(c.x) - px;
                    const std::int64_t fdy = static_cast<std::int64_t>(c.y) - py;
                    found.push_back({cb, dist_to_footprint(*cb, px, py), fdx * fdx + fdy * fdy});
                }
                std::stable_sort(found.begin(), found.end(),
                                 [](const FireInRange& a, const FireInRange& b) {
                                     return a.dist != b.dist ? a.dist < b.dist : a.d2 < b.d2;
                                 });
                return found;
            };

            // Walks to `dst`, or as near as the ground allows. Fails unless that brings him nearer
            // and to within `max_end` tiles of its walls: a way that ends where he stands is none.
            auto route_to_building = [&](const Building& dst, TransportStep next_step,
                                         std::int32_t max_end) -> bool {
                const BuildingType* dbt = tc.types.find(dst.type);
                const auto [dfw, dfh] = dbt != nullptr
                                            ? footprint(*dbt, dst.rotation)
                                            : std::pair<std::uint32_t, std::uint32_t>{2u, 2u};
                const std::int32_t fx = tile_of_q8(fig.pos.x);
                const std::int32_t fy = tile_of_q8(fig.pos.y);
                // Collect walkable perimeter tiles directly adjacent (Chebyshev == 1) to `dst`'s
                // footprint, prioritizing road tiles & shortest distance to the firefighter so he
                // walks straight up to the burning facade instead of stopping behind other houses!
                struct StandCand {
                    TileXY tile;
                    bool is_road = false;
                    std::int64_t score = 0;
                };
                std::vector<StandCand> stands;
                for (std::int32_t ty = dst.y - 1; ty <= dst.y + static_cast<std::int32_t>(dfh);
                     ++ty) {
                    for (std::int32_t tx = dst.x - 1; tx <= dst.x + static_cast<std::int32_t>(dfw);
                         ++tx) {
                        if (tx >= dst.x && tx < dst.x + static_cast<std::int32_t>(dfw) &&
                            ty >= dst.y && ty < dst.y + static_cast<std::int32_t>(dfh)) {
                            continue;
                        }
                        if (!tile_walkable_land(*isl, tc.types, tc.cfg, tx, ty, false, false)) {
                            continue;
                        }
                        const bool is_corner =
                            (tx == dst.x - 1 || tx == dst.x + static_cast<std::int32_t>(dfw)) &&
                            (ty == dst.y - 1 || ty == dst.y + static_cast<std::int32_t>(dfh));
                        const Slot ti = isl->tile_index(tx, ty);
                        const bool is_rd = (ti != kNoSlot && isl->tiles.walk_code(ti) == 0u);
                        const std::int64_t d2 =
                            static_cast<std::int64_t>(tx - fx) * (tx - fx) +
                            static_cast<std::int64_t>(ty - fy) * (ty - fy);
                        // Strongly prefer orthogonal road tiles, then orthogonal open tiles, then corners.
                        const std::int64_t pen =
                            (is_rd ? 0LL : 40LL) + (is_corner ? 25LL : 0LL) + d2;
                        stands.push_back(StandCand{TileXY{tx, ty}, is_rd, pen});
                    }
                }
                std::sort(stands.begin(), stands.end(), [](const StandCand& a, const StandCand& b) {
                    if (a.score != b.score) return a.score < b.score;
                    if (a.tile.y != b.tile.y) return a.tile.y < b.tile.y;
                    return a.tile.x < b.tile.x;
                });
                std::vector<FixedPos> best_path;
                std::int32_t best_end = dist_to_footprint(dst, fx, fy);
                auto consider = [&](std::int32_t tx, std::int32_t ty) {
                    LandPathCache* lp =
                        tc.land_paths ? &tc.land_paths->for_island(isl->index) : nullptr;
                    auto cand = find_land_unit_path(*isl, tc.types, tc.cfg, fig.pos, tx, ty, lp);
                    if (cand.size() < 2u) {
                        return;
                    }
                    const std::int32_t end = dist_to_footprint(dst, tile_of_q8(cand.back().x),
                                                               tile_of_q8(cand.back().y));
                    if (end < best_end) {
                        best_end = end;
                        best_path = std::move(cand);
                    }
                };
                const std::size_t tries = std::min<std::size_t>(stands.size(), 3u);
                for (std::size_t i = 0u; i < tries && best_end > 1; ++i) {
                    if (stands[i].tile.x == fx && stands[i].tile.y == fy) {
                        fig.transport.route.clear();
                        fig.transport.next = 0u;
                        fig.transport.along = 0u;
                        fig.transport.step = next_step;
                        fig.transport.wait = 0u;
                        return true;
                    }
                    consider(stands[i].tile.x, stands[i].tile.y);
                }
                if (best_path.empty()) {
                    consider(dst.x + static_cast<std::int32_t>(dfw / 2u),
                             dst.y + static_cast<std::int32_t>(dfh / 2u));
                }
                if (best_path.empty() || best_end > max_end) {
                    return false;
                }
                fig.transport.route = std::move(best_path);
                fig.transport.next = 1u;
                fig.transport.along = 0u;
                fig.transport.step = next_step;
                fig.transport.wait = 0u;
                return true;
            };

            // Tiles from the firefighter to the walls: where he stops, and how far the water goes.
            constexpr std::int32_t kNearEnough = 3, kHoseReach = 6;
            constexpr std::int32_t kAnywhere = 1 << 20;
            TransportState& tr = fig.transport;
            auto face_and_douse = [&](const Building& b) {
                const BuildingType* bbt = tc.types.find(b.type);
                const auto [bfw, bfh] = bbt != nullptr
                                            ? footprint(*bbt, b.rotation)
                                            : std::pair<std::uint32_t, std::uint32_t>{2u, 2u};
                fig.dir16 = dir16_from_delta(static_cast<std::int64_t>(b.x) * 256 +
                                                 static_cast<std::int64_t>(bfw) * 128 - fig.pos.x,
                                             static_cast<std::int64_t>(b.y) * 256 +
                                                 static_cast<std::int64_t>(bfh) * 128 - fig.pos.y);
                tr.target = b.id;
                tr.route.clear();
                tr.next = 0u;
                tr.along = 0u;
                tr.step = TransportStep::Load;
                tr.wait = 0u;
            };
            // Takes on one fire: from here when it is near enough or cannot be approached any further
            // (houses inside a closed block), otherwise by walking up to it.
            auto engage = [&](const Building& b) -> bool {
                const std::int32_t d =
                    dist_to_footprint(b, tile_of_q8(fig.pos.x), tile_of_q8(fig.pos.y));
                if (d > kNearEnough && route_to_building(b, TransportStep::ToSource, kHoseReach)) {
                    tr.target = b.id;
                    return true;
                }
                if (d > kHoseReach) {
                    return false;
                }
                face_and_douse(b);
                return true;
            };
            auto engage_nearest = [&]() -> bool {
                const auto found = fires_in_range();
                for (std::size_t i = 0; i < std::min<std::size_t>(found.size(), 4u); ++i) {
                    if (engage(*found[i].bldg)) {
                        return true;
                    }
                }
                return false;
            };
            auto go_home = [&]() {
                tr.target = BuildingId{};
                if (!route_to_building(*home_b, TransportStep::ToHome, kAnywhere)) {
                    (void)sw.end_figure(fig, tc.t);
                }
            };
            const Building* tb = tr.target.valid() ? sw.find_building(tr.target) : nullptr;
            const BuildingFire* bf =
                (tb != nullptr && tc.fires != nullptr) ? tc.fires->find(tb->id) : nullptr;

            if (tr.step == TransportStep::Start) {
                // Looks for a way out every two seconds while no fire in range can be reached.
                if (tr.wait == 0u && ((bf != nullptr && engage(*tb)) || engage_nearest())) {
                    return;
                }
                if (fires_in_range().empty()) {
                    (void)sw.end_figure(fig, tc.t);
                    return;
                }
                tr.wait = tr.wait + dt >= 1000u ? 0u : tr.wait + dt;
                return;
            }
            if (tr.step == TransportStep::ToSource) {
                if (bf == nullptr) {
                    if (!engage_nearest()) {
                        go_home();
                    }
                    return;
                }
                if (!tr.route.empty()) {
                    const FixedPos prev = fig.pos;
                    const auto rest =
                        walk_ticks(fig.pos, WalkRef{tr.route, tr.next, tr.along}, dt, speed);
                    if (fig.pos != prev) {
                        fig.dir16 = dir16_from_delta(static_cast<std::int64_t>(fig.pos.x) - prev.x,
                                                     static_cast<std::int64_t>(fig.pos.y) - prev.y);
                        // Stops at the first burning building near enough, whichever it was
                        // that he had set out for.
                        const auto found = fires_in_range();
                        if (!found.empty() && found[0].dist < kNearEnough) {
                            face_and_douse(*found[0].bldg);
                            return;
                        }
                    }
                    if (!rest.has_value()) {
                        return;
                    }
                }
                face_and_douse(*tb);
                return;
            }
            if (tr.step == TransportStep::Load) {
                if (bf == nullptr ||
                    dist_to_footprint(*tb, tile_of_q8(fig.pos.x), tile_of_q8(fig.pos.y)) >
                        kHoseReach) {
                    if (!engage_nearest()) {
                        go_home();
                    }
                    return;
                }
                tr.wait += dt;
                if (tr.wait >= 500u) {
                    tr.wait -= 500u;
                    // Check for nearby Well (1341) or Deep Well (1342) within 14 tiles of the
                    // Fire Brigade or burning building for faster extinguishing.
                    bool near_well = false;
                    bool near_deep_well = false;
                    const IslandAuraCache& auras = isl->cache.auras;
                    if (auras.valid && auras.revision == isl->cache.building_revision) {
                        for (const auto& wi : auras.wells) {
                            if (wi.owner != fig.owner) continue;
                            const std::int64_t d1x = static_cast<std::int64_t>(wi.x) - hcx;
                            const std::int64_t d1y = static_cast<std::int64_t>(wi.y) - hcy;
                            const std::int64_t d2x = static_cast<std::int64_t>(wi.x) - tb->x;
                            const std::int64_t d2y = static_cast<std::int64_t>(wi.y) - tb->y;
                            if (d1x * d1x + d1y * d1y <= 14 * 14 ||
                                d2x * d2x + d2y * d2y <= 14 * 14) {
                                if (wi.deep) near_deep_well = true;
                                else near_well = true;
                            }
                        }
                    } else {
                        for (const auto& city_opt : isl->cities) {
                            if (!city_opt.has_value() || city_opt->owner != fig.owner) continue;
                            for (const auto& bl : city_opt->index.lists) {
                                for (const auto& bsl : bl.slots) {
                                    if (!bsl.has_value()) continue;
                                    const BuildingType* wbt = tc.types.find(bsl->type);
                                    const bool is_dw =
                                        bsl->type.v == kTypeDeepWell ||
                                        (wbt != nullptr && wbt->prodtype == 65u &&
                                         wbt->research_id == kResearchDeepWell);
                                    const bool is_w =
                                        !is_dw && (bsl->type.v == kTypeWell ||
                                                   (wbt != nullptr && wbt->prodtype == 65u));
                                    if (!is_w && !is_dw) continue;
                                    const std::int64_t d1x =
                                        static_cast<std::int64_t>(bsl->x) - hcx;
                                    const std::int64_t d1y =
                                        static_cast<std::int64_t>(bsl->y) - hcy;
                                    const std::int64_t d2x =
                                        static_cast<std::int64_t>(bsl->x) - tb->x;
                                    const std::int64_t d2y =
                                        static_cast<std::int64_t>(bsl->y) - tb->y;
                                    if (d1x * d1x + d1y * d1y <= 14 * 14 ||
                                        d2x * d2x + d2y * d2y <= 14 * 14) {
                                        if (is_dw) near_deep_well = true;
                                        else near_well = true;
                                    }
                                }
                            }
                        }
                    }
                    const std::uint16_t ext =
                        static_cast<std::uint16_t>(20u + (near_deep_well ? 20u : (near_well ? 12u : 0u)));
                    const std::uint16_t next_int =
                        bf->intensity > ext ? static_cast<std::uint16_t>(bf->intensity - ext) : 0u;
                    sw.fx.fire_actions.push_back(FireAction{
                        next_int == 0u ? FireAction::Kind::Extinguish : FireAction::Kind::Update,
                        tb->id, next_int});
                }
                return;
            }
            if (tr.step == TransportStep::ToHome) {
                // If another fire erupts while walking back, divert within a second.
                tr.wait += dt;
                if (tr.wait >= 500u) {
                    tr.wait = 0u;
                    if (engage_nearest()) {
                        return;
                    }
                }
                if (!tr.route.empty()) {
                    const FixedPos prev = fig.pos;
                    const auto rest =
                        walk_ticks(fig.pos, WalkRef{tr.route, tr.next, tr.along}, dt, speed);
                    if (fig.pos != prev) {
                        fig.dir16 = dir16_from_delta(static_cast<std::int64_t>(fig.pos.x) - prev.x,
                                                     static_cast<std::int64_t>(fig.pos.y) - prev.y);
                    }
                    if (!rest.has_value()) {
                        return;
                    }
                }
                (void)sw.end_figure(fig, tc.t);
                return;
            }
            (void)sw.end_figure(fig, tc.t);
            return;
        } else if (fig.job == kJobScoutMule) {
            // Paired pack mule (718): automatically trails ~1.2 tiles behind its Scout (717) using
            // strictly deterministic integer arithmetic (zero floats in src/sim/).
            // Paired Scout FigureId is stored in (home_counter, cargo_88) so fig.home stays empty.
            const FigureId scout_id{static_cast<std::uint64_t>(fig.home_counter) |
                                    (static_cast<std::uint64_t>(fig.cargo_88) << 32)};
            const Figure* scout = nullptr;
            if (auto it = sw.figures().by_id.find(scout_id);
                it != sw.figures().by_id.end() && it->second < sw.figures().list.slots.size() &&
                sw.figures().list.slots[it->second].has_value()) {
                scout = &*sw.figures().list.slots[it->second];
            }
            if (scout != nullptr && !scout->parent.valid() && !scout->expiry_stamp.has_value()) {
                const std::int64_t dx = static_cast<std::int64_t>(scout->pos.x) - fig.pos.x;
                const std::int64_t dy = static_cast<std::int64_t>(scout->pos.y) - fig.pos.y;
                const std::int64_t dist_sq = dx * dx + dy * dy;
                const std::int64_t kFollowDist = 300; // ~1.17 tiles in Q24.8
                if (dist_sq > kFollowDist * kFollowDist) {
                    const std::uint16_t dt =
                        static_cast<std::uint16_t>(static_cast<std::uint16_t>(tc.t) - fig.stamp);
                    fig.stamp = static_cast<std::uint16_t>(tc.t);
                    const std::int64_t len = std::max<std::int64_t>(1, det_isqrt64(dist_sq));
                    const std::int64_t step = std::min<std::int64_t>(
                        static_cast<std::int64_t>(dt) * 2,
                        std::max<std::int64_t>(1, len - kFollowDist + 16));
                    const std::int32_t step_x = static_cast<std::int32_t>((dx * step) / len);
                    const std::int32_t step_y = static_cast<std::int32_t>((dy * step) / len);
                    const Island* misl = island_containing_pos(tc, sw, fig.pos);
                    auto mule_ok = [&](std::int32_t px, std::int32_t py) -> bool {
                        if (misl == nullptr) {
                            return true;
                        }
                        return tile_walkable_land(*misl, tc.types, tc.cfg, tile_of_q8(px),
                                                  tile_of_q8(py), false, false);
                    };
                    if (mule_ok(fig.pos.x + step_x, fig.pos.y + step_y)) {
                        fig.pos.x += step_x;
                        fig.pos.y += step_y;
                    } else if (step_x != 0 && mule_ok(fig.pos.x + step_x, fig.pos.y)) {
                        fig.pos.x += step_x;
                    } else if (step_y != 0 && mule_ok(fig.pos.x, fig.pos.y + step_y)) {
                        fig.pos.y += step_y;
                    } else if (!mule_ok(fig.pos.x, fig.pos.y)) {
                        // Only slide when recovering from an unwalkable edge/beach spawn tile.
                        fig.pos.x += step_x;
                        fig.pos.y += step_y;
                    } else if (misl != nullptr) {
                        // Route around solid rock/cliff obstacles instead of clipping through them.
                        LandPathCache* lp =
                            tc.land_paths ? &tc.land_paths->for_island(misl->index) : nullptr;
                        const auto detour = find_land_unit_path(
                            *misl, tc.types, tc.cfg, fig.pos, tile_of_q8(scout->pos.x),
                            tile_of_q8(scout->pos.y), lp);
                        if (detour.size() >= 2u) {
                            const std::int64_t ddx =
                                static_cast<std::int64_t>(detour[1].x) - fig.pos.x;
                            const std::int64_t ddy =
                                static_cast<std::int64_t>(detour[1].y) - fig.pos.y;
                            const std::int64_t dlen = det_isqrt64(ddx * ddx + ddy * ddy);
                            if (dlen > 0) {
                                const std::int64_t dstep = std::min(step, dlen);
                                fig.pos.x += static_cast<std::int32_t>((ddx * dstep) / dlen);
                                fig.pos.y += static_cast<std::int32_t>((ddy * dstep) / dlen);
                            }
                        }
                    }
                    fig.dir16 = dir16_from_delta(dx, dy);
                    fig.transport.step = TransportStep::ToSource;
                    fig.transport.route.clear();
                    fig.transport.route.push_back(fig.pos);
                    fig.transport.next = 1u;
                    fig.transport.along = 0u;
                } else {
                    fig.stamp = static_cast<std::uint16_t>(tc.t);
                    fig.transport.step = TransportStep::Load;
                    fig.transport.route.clear();
                    fig.transport.next = 0u;
                    fig.transport.along = 0u;
                }
            } else {
                fig.stamp = static_cast<std::uint16_t>(tc.t);
                fig.transport.route.clear();
                fig.transport.next = 0u;
                fig.transport.along = 0u;
            }
            return;
        } else if (fig.job == kJobScoutPatrol || fig.job == kJobSoldierPatrol) {
            if (!fig.expiry_stamp.has_value()) {
                const std::uint16_t dt_u16 =
                    static_cast<std::uint16_t>(static_cast<std::uint16_t>(tc.t) - fig.stamp);
                const std::uint32_t dt = static_cast<std::uint32_t>(dt_u16);
                const Player* my_pl = sw.players().find(fig.owner);
                const LandUnitCombatStats my_stats =
                    compute_land_combat_stats(fig.kind, fig.job, my_pl);
                if (fig.cargo_88 > dt) {
                    fig.cargo_88 -= dt;
                } else {
                    fig.cargo_88 = 0u;
                }
                const std::uint32_t anim_hold = std::min<std::uint32_t>(my_stats.cooldown_ticks, 450u);
                if (fig.cargo_88 == 0u ||
                    (my_stats.cooldown_ticks > anim_hold &&
                     fig.cargo_88 < my_stats.cooldown_ticks - anim_hold) ||
                    fig.transport.step == TransportStep::ToSource) {
                    fig.state_word &= ~kSoldierAttackStateBit;
                }

                const Island* uisl = island_containing_pos(tc, sw, fig.pos);
                const std::int32_t my_h =
                    (uisl != nullptr ? terrain_height_at_tile(*uisl, tile_of_q8(fig.pos.x),
                                                              tile_of_q8(fig.pos.y))
                                     : 48) +
                    8;

                // 1. Field Medic (716): actively heals one wounded friendly land unit every 2.8s.
                if (fig.kind == 716u && fig.cargo_88 == 0u) {
                    const std::int64_t mrange_sq =
                        (static_cast<std::int64_t>(my_stats.range_q8)) *
                        (static_cast<std::int64_t>(my_stats.range_q8));
                    const Figure* patient = nullptr;
                    bool patient_urgent = false;
                    std::uint32_t best_ratio = 101u;
                    std::int64_t best_pd2 = mrange_sq + 1LL;
                    const std::int32_t medic_range_tiles =
                        static_cast<std::int32_t>((my_stats.range_q8 + 255) / 256);
                    for_each_nearby_combat_unit(
                        sw.figures(), fig.pos, medic_range_tiles, [&](const Figure& cand) {
                            if (cand.id == fig.id || cand.owner != fig.owner) {
                                return true;
                            }
                            const std::uint32_t smax = compute_land_unit_max_hp(cand.kind, my_pl);
                            if (cand.hp >= smax) {
                                return true;
                            }
                            const std::int64_t mdx =
                                static_cast<std::int64_t>(cand.pos.x) - fig.pos.x;
                            const std::int64_t mdy =
                                static_cast<std::int64_t>(cand.pos.y) - fig.pos.y;
                            const std::int64_t md2 = mdx * mdx + mdy * mdy;
                            if (md2 > mrange_sq) {
                                return true;
                            }
                            const std::uint32_t ratio =
                                (cand.hp * 100u) / std::max<std::uint32_t>(1u, smax);
                            const bool urgent = (ratio < 60u);
                            if (patient == nullptr || (urgent && !patient_urgent) ||
                                (urgent == patient_urgent &&
                                 (ratio < best_ratio ||
                                  (ratio == best_ratio && md2 < best_pd2)))) {
                                patient = &cand;
                                patient_urgent = urgent;
                                best_ratio = ratio;
                                best_pd2 = md2;
                            }
                            return true;
                        });
                    if (patient != nullptr) {
                        const std::uint32_t pmax = compute_land_unit_max_hp(patient->kind, my_pl);
                        std::uint32_t heal = std::max<std::uint32_t>(1u, pmax / 16u);
                        if (my_pl != nullptr && my_pl->research.researched(kResearchRapidHealing)) {
                            heal *= 2u;
                        }
                        sw.fx.combat_effects.push_back(CombatEffect{
                            CombatEffect::Kind::HealFigure, patient->id, BuildingId{}, fig.owner, heal});
                        fig.dir16 = dir16_from_delta(
                            static_cast<std::int64_t>(patient->pos.x) - fig.pos.x,
                            static_cast<std::int64_t>(patient->pos.y) - fig.pos.y);
                        fig.cargo_88 = my_stats.cooldown_ticks;
                        fig.state_word |= kSoldierAttackStateBit;
                    }
                }

                // 2. Attacker-centric land combat: every unit strikes independently on its own
                //    exact cooldown (eliminating focus-fire shielding and 10Hz damage spray).
                const bool at_war_with_any = has_any_land_war_enemy(sw.players(), fig.owner);
                const Figure* chase_enemy = nullptr;
                std::int64_t chase_d2 = (12LL * 256LL) * (12LL * 256LL) + 1LL;
                bool engaged_this_tick = false;
                if (at_war_with_any && fig.kind != 716u) {
                    const std::int64_t eff_range_q8 =
                        my_stats.ranged ? static_cast<std::int64_t>(my_stats.range_q8)
                                        : std::max<std::int64_t>(384LL,
                                                                 static_cast<std::int64_t>(my_stats.range_q8) + 192LL);
                    const std::int64_t eff_range_sq = eff_range_q8 * eff_range_q8;
                    const std::int64_t min_range_sq =
                        static_cast<std::int64_t>(my_stats.min_range_q8) *
                        static_cast<std::int64_t>(my_stats.min_range_q8);
                    const std::int64_t aggro_range_q8 = std::max<std::int64_t>(12LL * 256LL, eff_range_q8);
                    const std::int64_t aggro_range_sq = aggro_range_q8 * aggro_range_q8;
                    const std::int32_t arc_peak = my_stats.high_arc ? 40 : 10;

                    const Figure* target_unit = nullptr;
                    std::int64_t target_unit_d2 = eff_range_sq + 1LL;
                    if (my_stats.dmg > 0u) {
                        const std::int32_t scan_tiles =
                            static_cast<std::int32_t>((aggro_range_q8 + 255LL) / 256LL);
                        for_each_nearby_combat_unit(
                            sw.figures(), fig.pos, scan_tiles, [&](const Figure& cand) {
                                if (cand.id == fig.id ||
                                    !players_at_war(sw.players(), fig.owner, cand.owner)) {
                                    return true;
                                }
                                const std::int64_t dx =
                                    static_cast<std::int64_t>(cand.pos.x) - fig.pos.x;
                                const std::int64_t dy =
                                    static_cast<std::int64_t>(cand.pos.y) - fig.pos.y;
                                if (dx < -aggro_range_q8 || dx > aggro_range_q8 ||
                                    dy < -aggro_range_q8 || dy > aggro_range_q8) {
                                    return true;
                                }
                                const std::int64_t d2 = dx * dx + dy * dy;
                                if (d2 <= aggro_range_sq && d2 < chase_d2) {
                                    chase_d2 = d2;
                                    chase_enemy = &cand;
                                }
                                if (d2 > eff_range_sq || d2 < min_range_sq ||
                                    d2 >= target_unit_d2) {
                                    return true;
                                }
                                if (my_stats.ranged) {
                                    const Island* tisl = island_containing_pos(tc, sw, cand.pos);
                                    const std::int32_t th =
                                        (tisl != nullptr ? terrain_height_at_tile(
                                                               *tisl, tile_of_q8(cand.pos.x),
                                                               tile_of_q8(cand.pos.y))
                                                         : 48) +
                                        8;
                                    if (!check_cannon_los_sw(tc, sw, fig.pos, my_h, cand.pos, th,
                                                             arc_peak, BuildingId{},
                                                             TileXY{INT32_MIN, INT32_MIN})
                                             .clear) {
                                        return true;
                                    }
                                }
                                target_unit_d2 = d2;
                                target_unit = &cand;
                                return true;
                            });
                    }

                    const CombatVfxKind weapon = !my_stats.ranged   ? CombatVfxKind::KilledByBlade
                                                 : fig.kind == 706u ? CombatVfxKind::KilledByStone
                                                 : my_stats.splash_radius_q8 > 0
                                                     ? CombatVfxKind::KilledByCannon
                                                     : CombatVfxKind::KilledByArrow;
                    auto apply_land_hit = [&](const Figure& victim, std::uint32_t raw_dmg) {
                        if (raw_dmg == 0u) {
                            return;
                        }
                        const Player* def_pl = sw.players().find(victim.owner);
                        std::uint32_t d =
                            (raw_dmg * compute_land_counter_percent(fig.kind, victim.kind)) / 100u;
                        const Island* visl = island_containing_pos(tc, sw, victim.pos);
                        if (tile_grants_fortification_cover(visl, tc.types, tile_of_q8(victim.pos.x),
                                                            tile_of_q8(victim.pos.y))) {
                            d = (d * 80u) / 100u;
                        }
                        d = apply_land_armor_mitigation(std::max<std::uint32_t>(1u, d), victim.kind,
                                                        def_pl);
                        sw.fx.combat_effects.push_back(CombatEffect{
                            CombatEffect::Kind::DamageFigure, victim.id, BuildingId{}, fig.owner, d,
                            CombatVfxEvent{weapon, fig.pos, target_unit->pos, fig.dir16, 1u,
                                           victim.id, fig.id}});
                    };

                    if (target_unit != nullptr) {
                        engaged_this_tick = true;
                        fig.dir16 = dir16_from_delta(
                            static_cast<std::int64_t>(target_unit->pos.x) - fig.pos.x,
                            static_cast<std::int64_t>(target_unit->pos.y) - fig.pos.y);
                        if (fig.cargo_88 == 0u) {
                            apply_land_hit(*target_unit, my_stats.dmg);
                            if (my_stats.splash_radius_q8 > 0) {
                                const std::int64_t srad = my_stats.splash_radius_q8;
                                const std::int64_t srad_sq = srad * srad;
                                const std::int32_t srad_tiles =
                                    static_cast<std::int32_t>((srad + 255LL) / 256LL);
                                for_each_nearby_combat_unit(
                                    sw.figures(), target_unit->pos, srad_tiles,
                                    [&](const Figure& sp) {
                                        if (sp.id == target_unit->id || sp.id == fig.id ||
                                            !players_at_war(sw.players(), fig.owner, sp.owner)) {
                                            return true;
                                        }
                                        const std::int64_t sdx =
                                            static_cast<std::int64_t>(sp.pos.x) -
                                            target_unit->pos.x;
                                        const std::int64_t sdy =
                                            static_cast<std::int64_t>(sp.pos.y) -
                                            target_unit->pos.y;
                                        const std::int64_t sd2 = sdx * sdx + sdy * sdy;
                                        if (sd2 <= srad_sq) {
                                            const std::uint32_t sdmg = apply_splash_falloff(
                                                my_stats.dmg, det_isqrt64(sd2),
                                                my_stats.splash_radius_q8);
                                            apply_land_hit(sp, sdmg);
                                        }
                                        return true;
                                    });
                            }
                            if (my_stats.ranged) {
                                SimEvent vev;
                                vev.kind = SimEventKind::CombatVfx;
                                vev.tick = tc.tick;
                                vev.player = fig.owner;
                                vev.figure = fig.id;
                                vev.combat_vfx = CombatVfxEvent{
                                    my_stats.splash_radius_q8 > 0 ? CombatVfxKind::TowerCannon
                                                                  : CombatVfxKind::HunterArrow,
                                    fig.pos, target_unit->pos, fig.dir16, 1u};
                                sw.fx.ui.push_back(vev);
                            }
                            fig.cargo_88 = my_stats.cooldown_ticks;
                            fig.state_word |= kSoldierAttackStateBit;
                            if (fig.transport.step == TransportStep::ToSource &&
                                fig.transport.wait != kManualMoveSentinel) {
                                fig.transport.route.clear();
                                fig.transport.next = 0u;
                                fig.transport.along = 0u;
                                fig.transport.step = TransportStep::Load;
                            }
                        }
                    } else if (fig.cargo_88 == 0u && my_stats.can_damage_ships &&
                               my_stats.dmg > 0u) {
                        const Figure* target_ship = nullptr;
                        std::int64_t best_sd2 = eff_range_sq + 1LL;
                        for_each_nearby_ship(sw.figures(), fig.pos, [&](const Figure& sh) {
                            if (!players_at_war(sw.players(), fig.owner, sh.owner)) {
                                return true;
                            }
                            const std::int64_t sdx = static_cast<std::int64_t>(sh.pos.x) - fig.pos.x;
                            const std::int64_t sdy = static_cast<std::int64_t>(sh.pos.y) - fig.pos.y;
                            const std::int64_t sd2 = sdx * sdx + sdy * sdy;
                            if (sd2 > eff_range_sq || sd2 < min_range_sq || sd2 >= best_sd2) {
                                return true;
                            }
                            if (!check_cannon_los_sw(tc, sw, fig.pos, my_h, sh.pos, kShipDeckHeight,
                                                     arc_peak, BuildingId{},
                                                     TileXY{INT32_MIN, INT32_MIN})
                                     .clear) {
                                return true;
                            }
                            best_sd2 = sd2;
                            target_ship = &sh;
                            return true;
                        });
                        if (target_ship != nullptr) {
                            engaged_this_tick = true;
                            const Player* sh_pl = sw.players().find(target_ship->owner);
                            std::uint32_t sdmg = my_stats.dmg;
                            if (sh_pl != nullptr &&
                                sh_pl->research.researched(kResearchReinforcedHull)) {
                                sdmg = std::max<std::uint32_t>(1u, (sdmg * 96u) / 128u);
                            }
                            sw.fx.combat_effects.push_back(CombatEffect{
                                CombatEffect::Kind::DamageShip, target_ship->id, BuildingId{},
                                fig.owner, sdmg});
                            fig.dir16 = dir16_from_delta(
                                static_cast<std::int64_t>(target_ship->pos.x) - fig.pos.x,
                                static_cast<std::int64_t>(target_ship->pos.y) - fig.pos.y);
                            SimEvent vev;
                            vev.kind = SimEventKind::CombatVfx;
                            vev.tick = tc.tick;
                            vev.player = fig.owner;
                            vev.figure = fig.id;
                            vev.combat_vfx = CombatVfxEvent{
                                my_stats.splash_radius_q8 > 0 ? CombatVfxKind::TowerCannon
                                                              : CombatVfxKind::HunterArrow,
                                fig.pos, target_ship->pos, fig.dir16, 1u};
                            sw.fx.ui.push_back(vev);
                            fig.cargo_88 = my_stats.cooldown_ticks;
                            fig.state_word |= kSoldierAttackStateBit;
                        }
                    }

                    // 2b. Siege engines (Catapult 706, Cannon 710, Mortar 711), Siege Towers (712
                    //     vs walls/gates), and Fire-Arrow Archers (701 + ID 11 vs burnable buildings)
                    //     attack hostile buildings, towers, walls, and gates in range!
                    if (!engaged_this_tick && fig.cargo_88 == 0u && my_stats.can_damage_buildings &&
                        uisl != nullptr) {
                        const std::int32_t my_tx = tile_of_q8(fig.pos.x);
                        const std::int32_t my_ty = tile_of_q8(fig.pos.y);
                        const std::int32_t scan_r = my_stats.range_tiles + 4;
                        const Building* target_b = nullptr;
                        FixedPos target_bpos{};
                        std::int64_t best_bd2 = eff_range_sq + 1LL;
                        bool best_last = false;
                        for (const auto& city : uisl->cities) {
                            if (!city.has_value() ||
                                !players_at_war(sw.players(), fig.owner, city->owner)) {
                                continue;
                            }
                            for (const auto& list : city->index.lists) {
                                for (const auto& bs : list.slots) {
                                    if (!bs.has_value() || std::abs(bs->x - my_tx) > scan_r ||
                                        std::abs(bs->y - my_ty) > scan_r) {
                                        continue;
                                    }
                                    const BuildingType* bt = tc.types.find(bs->type);
                                    if (bt == nullptr || (bt->flags_word & kRoadFlag) != 0u ||
                                        bt->max_hp == 0u ||
                                        (tc.mission != nullptr && tc.mission->spares(bs->id))) {
                                        continue;
                                    }
                                    if (fig.kind == 712u && !is_wall_or_gate_building(*bt)) {
                                        continue;
                                    }
                                    if (fig.kind == 701u &&
                                        (is_wall_or_gate_building(*bt) ||
                                         bt->cls == RuntimeClass::CannonTower ||
                                         bt->cls == RuntimeClass::Tower)) {
                                        continue; // Fire arrows target burnable non-stone structures
                                    }
                                    const auto [fw, fh] = footprint(*bt, bs->rotation);
                                    const FixedPos bpos{
                                        bs->x * 256 + static_cast<std::int32_t>(fw) * 128,
                                        bs->y * 256 + static_cast<std::int32_t>(fh) * 128};
                                    // Measure distance to nearest point of building footprint so
                                    // adjacent Siege Towers / Cannons always connect cleanly.
                                    const std::int32_t bx0 = bs->x * 256;
                                    const std::int32_t by0 = bs->y * 256;
                                    const std::int32_t bx1 = (bs->x + static_cast<std::int32_t>(fw)) * 256;
                                    const std::int32_t by1 = (bs->y + static_cast<std::int32_t>(fh)) * 256;
                                    const std::int64_t cx = std::clamp<std::int64_t>(fig.pos.x, bx0, bx1);
                                    const std::int64_t cy = std::clamp<std::int64_t>(fig.pos.y, by0, by1);
                                    const std::int64_t bdx = cx - fig.pos.x;
                                    const std::int64_t bdy = cy - fig.pos.y;
                                    const std::int64_t bd2 = bdx * bdx + bdy * bdy;
                                    // A warehouse or main market weak enough to be taken over comes
                                    // last: there is time to build over it.
                                    const bool last =
                                        bt->prodtype >= 33u && bt->prodtype <= 35u &&
                                        std::uint64_t{building_current_hp(*bs, tc.types)} * 4u <=
                                            bt->max_hp;
                                    if (bd2 > eff_range_sq || bd2 < min_range_sq ||
                                        (target_b != nullptr && last && !best_last) ||
                                        (last == best_last && bd2 >= best_bd2)) {
                                        continue;
                                    }
                                    if (my_stats.ranged) {
                                        const std::int32_t bh =
                                            terrain_height_at_tile(*uisl, bs->x, bs->y) +
                                            static_cast<std::int32_t>(
                                                building_object_height_q4(*bt) / 2u);
                                        if (!check_cannon_los_sw(tc, sw, fig.pos, my_h, bpos, bh,
                                                                 arc_peak, bs->id,
                                                                 TileXY{INT32_MIN, INT32_MIN})
                                                 .clear) {
                                            continue;
                                        }
                                    }
                                    best_bd2 = bd2;
                                    best_last = last;
                                    target_b = &*bs;
                                    target_bpos = bpos;
                                }
                            }
                        }
                        if (target_b != nullptr) {
                            engaged_this_tick = true;
                            const std::uint32_t bdmg = (fig.kind == 712u) ? 120u : my_stats.dmg;
                            sw.fx.combat_effects.push_back(CombatEffect{
                                CombatEffect::Kind::DamageBuilding, FigureId{}, target_b->id,
                                fig.owner, bdmg});
                            fig.dir16 = dir16_from_delta(
                                static_cast<std::int64_t>(target_bpos.x) - fig.pos.x,
                                static_cast<std::int64_t>(target_bpos.y) - fig.pos.y);
                            if (my_stats.ranged) {
                                SimEvent vev;
                                vev.kind = SimEventKind::CombatVfx;
                                vev.tick = tc.tick;
                                vev.player = fig.owner;
                                vev.figure = fig.id;
                                vev.combat_vfx = CombatVfxEvent{
                                    my_stats.splash_radius_q8 > 0 ? CombatVfxKind::TowerCannon
                                                                  : CombatVfxKind::HunterArrow,
                                    fig.pos, target_bpos, fig.dir16, 1u};
                                sw.fx.ui.push_back(vev);
                            }
                            fig.cargo_88 = my_stats.cooldown_ticks;
                            fig.state_word |= kSoldierAttackStateBit;
                        } else if (fig.kind == 711u && uisl != nullptr) {
                            // Mortars (kind 711) can blast destructible rockfall boulders
                            // (prodtype 321 with max_hp > 0, e.g. oid 1603 in Campaign S01_06_01).
                            const std::int32_t fx = tile_of_q8(fig.pos.x);
                            const std::int32_t fy = tile_of_q8(fig.pos.y);
                            std::optional<TileXY> best_rock;
                            std::int64_t best_rd2 = 7LL * 7LL + 1LL;
                            for (std::int32_t rdy = -7; rdy <= 7; ++rdy) {
                                for (std::int32_t rdx = -7; rdx <= 7; ++rdx) {
                                    const std::int64_t d2 =
                                        static_cast<std::int64_t>(rdx) * rdx +
                                        static_cast<std::int64_t>(rdy) * rdy;
                                    if (d2 == 0 || d2 >= best_rd2) {
                                        continue;
                                    }
                                    const Slot rti = uisl->tile_index(fx + rdx, fy + rdy);
                                    if (rti == kNoSlot) {
                                        continue;
                                    }
                                    const std::uint32_t roid = uisl->tiles.object(rti);
                                    if (roid == 0u) {
                                        continue;
                                    }
                                    const BuildingType* rbt = tc.types.find(TypeId{roid});
                                    if (rbt != nullptr && rbt->prodtype == 321u &&
                                        rbt->max_hp > 0u) {
                                        best_rd2 = d2;
                                        best_rock = TileXY{fx + rdx, fy + rdy};
                                    }
                                }
                            }
                            if (best_rock.has_value()) {
                                engaged_this_tick = true;
                                const FixedPos rpos{best_rock->x * 256 + 128,
                                                    best_rock->y * 256 + 128};
                                fig.dir16 = dir16_from_delta(
                                    static_cast<std::int64_t>(rpos.x) - fig.pos.x,
                                    static_cast<std::int64_t>(rpos.y) - fig.pos.y);
                                sw.fx.tile_edits.push_back(TileEdit{
                                    TileEdit::Kind::Cut, uisl->index, *best_rock, fig.id});
                                SimEvent vev;
                                vev.kind = SimEventKind::CombatVfx;
                                vev.tick = tc.tick;
                                vev.player = fig.owner;
                                vev.figure = fig.id;
                                vev.combat_vfx = CombatVfxEvent{
                                    CombatVfxKind::TowerCannon, fig.pos, rpos, fig.dir16, 2u};
                                sw.fx.ui.push_back(vev);
                                fig.cargo_88 = my_stats.cooldown_ticks;
                                fig.state_word |= kSoldierAttackStateBit;
                            }
                        }
                    }
                }

                // 3. Coastal ship bombardment & Medicus Clinic (1337) radius-bound healing (1.0s cadence).
                if (ai_detail::crossed_period(tc.tick, fig.stamp, 500u)) {
                    std::uint32_t naval_dmg = 0u;
                    FixedPos naval_from = fig.pos;
                    const std::int64_t ship_range_sq =
                        (static_cast<std::int64_t>(kShipCannonRangeTiles) * 256LL) *
                        (static_cast<std::int64_t>(kShipCannonRangeTiles) * 256LL);
                    for_each_nearby_ship(sw.figures(), fig.pos, [&](const Figure& sship) {
                        if (!players_at_war(sw.players(), fig.owner, sship.owner)) {
                            return true;
                        }
                        const std::uint32_t mounted =
                            std::min(sship.cargo_88, ship_max_cannons(tc.types, sship.kind));
                        if (mounted == 0u) {
                            return true;
                        }
                        const std::int64_t sdx = static_cast<std::int64_t>(sship.pos.x) - fig.pos.x;
                        const std::int64_t sdy = static_cast<std::int64_t>(sship.pos.y) - fig.pos.y;
                        if (sdx * sdx + sdy * sdy > ship_range_sq) {
                            return true;
                        }
                        const auto los = check_cannon_los_sw(
                            tc, sw, sship.pos, kShipDeckHeight, fig.pos, my_h,
                            kShipCannonArcPeak, BuildingId{}, TileXY{INT32_MIN, INT32_MIN});
                        if (!los.clear) {
                            return true;
                        }
                        const Player* spl = sw.players().find(sship.owner);
                        std::uint32_t hit = std::max<std::uint32_t>(20u, mounted * 20u);
                        if (spl != nullptr && spl->research.researched(kResearchShipCannons)) {
                            hit = (hit * 135u) / 100u;
                        }
                        hit = apply_land_armor_mitigation(hit, fig.kind, my_pl);
                        naval_dmg += hit;
                        naval_from = sship.pos;
                        return true;
                    });
                    if (naval_dmg > 0u) {
                        if (fig.hp <= naval_dmg) {
                            sw.fx.combat_effects.push_back(CombatEffect{
                                CombatEffect::Kind::DamageFigure, fig.id, BuildingId{}, PlayerId{},
                                naval_dmg,
                                CombatVfxEvent{CombatVfxKind::KilledByCannon, naval_from, fig.pos,
                                               0u, 1u, fig.id, FigureId{}}});
                            fig.stamp = static_cast<std::uint16_t>(tc.t);
                            return;
                        }
                        fig.hp -= naval_dmg;
                    }
                    // Clinic (1337, ID 54) radius-bounded passive recovery & own-city slow recovery.
                    const std::uint32_t umax = compute_land_unit_max_hp(fig.kind, my_pl);
                    if (!engaged_this_tick && naval_dmg == 0u && fig.hp > 0u && fig.hp < umax &&
                        uisl != nullptr) {
                        bool in_clinic_radius = false;
                        bool in_own_city = false;
                        const std::int32_t utx = tile_of_q8(fig.pos.x);
                        const std::int32_t uty = tile_of_q8(fig.pos.y);
                        for (const auto& copt : uisl->cities) {
                            if (!copt.has_value() || copt->owner != fig.owner) continue;
                            in_own_city = true;
                            for (const auto& bl : copt->index.lists) {
                                for (const auto& bs : bl.slots) {
                                    if (!bs.has_value()) continue;
                                    const BuildingType* bbt = tc.types.find(bs->type);
                                    if (bs->type.v == kTypeDoctor ||
                                        (bbt != nullptr && bbt->cls == RuntimeClass::Doctor)) {
                                        const std::int32_t rad =
                                            (bbt != nullptr && bbt->action_radius > 0u)
                                                ? static_cast<std::int32_t>(bbt->action_radius)
                                                : 24;
                                        const std::int32_t ddx = bs->x - utx;
                                        const std::int32_t ddy = bs->y - uty;
                                        if (ddx * ddx + ddy * ddy <= rad * rad) {
                                            in_clinic_radius = true;
                                            break;
                                        }
                                    }
                                }
                                if (in_clinic_radius) break;
                            }
                        }
                        std::uint32_t heal =
                            in_clinic_radius ? std::max<std::uint32_t>(1u, umax / 32u)
                                             : (in_own_city ? std::max<std::uint32_t>(1u, umax / 64u)
                                                            : 0u);
                        if (heal > 0u && my_pl != nullptr &&
                            my_pl->research.researched(kResearchRapidHealing)) {
                            heal *= 2u;
                        }
                        if (heal > 0u) {
                            fig.hp = std::min<std::uint32_t>(umax, fig.hp + heal);
                        }
                    }
                }

                // 4. Close into engagement range when an enemy is spotted and we aren't already in range.
                const std::int64_t min_chase_sq =
                    static_cast<std::int64_t>(my_stats.min_range_q8) *
                    static_cast<std::int64_t>(my_stats.min_range_q8);
                if (!engaged_this_tick && chase_enemy != nullptr && chase_d2 > min_chase_sq &&
                    fig.job == kJobSoldierPatrol && my_stats.dmg > 0u &&
                    fig.transport.step != TransportStep::ToSource &&
                    ai_detail::crossed_period(tc.tick, fig.stamp, 50u)) {
                    const std::int64_t edx = static_cast<std::int64_t>(chase_enemy->pos.x) - fig.pos.x;
                    const std::int64_t edy = static_cast<std::int64_t>(chase_enemy->pos.y) - fig.pos.y;
                    if (uisl != nullptr) {
                        LandPathCache* lp =
                            tc.land_paths ? &tc.land_paths->for_island(uisl->index) : nullptr;
                        auto path = find_land_unit_path(*uisl, tc.types, tc.cfg, fig.pos,
                                                        tile_of_q8(chase_enemy->pos.x),
                                                        tile_of_q8(chase_enemy->pos.y), lp);
                        if (path.size() >= 2u) {
                            fig.transport.route = std::move(path);
                            fig.transport.next = 1u;
                            fig.transport.along = 0u;
                            fig.transport.step = TransportStep::ToSource;
                            fig.transport.wait = 0u;
                            fig.dir16 = dir16_from_delta(edx, edy);
                        }
                    }
                }
            }
            tick_wandering_figure(
                tc, sw, fig, fig.job == kJobScoutPatrol ? WanderRole::Scout : WanderRole::Soldier);
            return;
        }
        if (handled && fig.pos != before) {
            fig.dir16 = dir16_from_delta(static_cast<std::int64_t>(fig.pos.x) - before.x,
                                         static_cast<std::int64_t>(fig.pos.y) - before.y);
        }
        // Watchdog: prevent unhandled land workers (e.g. FurTrapper 0x0d without harvest state) or
        // genuinely stalled market carts/carriers (zero-speed type or >6 min without completing a
        // single trip) from freezing forever and locking their home building's figure counter.
        if (!fig.expiry_stamp.has_value()) {
            const std::uint32_t age = static_cast<std::uint32_t>(tc.t - fig.born);
            const auto* wft = tc.types.find_figure_type(fig.kind);
            const bool zero_speed_cart =
                transport_runs_job(fig.job) && (wft == nullptr || wft->speed_q24 == 0u);
            if ((!handled && age >= 5000u) ||
                (transport_runs_job(fig.job) && (zero_speed_cart || age >= 180000u))) {
                if (fig.transport.reserved_88 > 0u) {
                    if (const Building* tb = sw.find_building(fig.transport.target);
                        tb != nullptr) {
                        const BuildingType* tbt = tc.types.find(tb->type);
                        if (tbt != nullptr) {
                            const std::uint32_t line =
                                (tbt->output_goods.size() > 1u &&
                                 fig.cargo_goods == tbt->output_goods[1])
                                    ? 1u
                                    : 0u;
                            sw.fx.store_deltas.push_back(StoreDelta{
                                tb->id, StoreDelta::Store::Reserved, line,
                                -std::int64_t{fig.transport.reserved_88}});
                        }
                    }
                    fig.transport.reserved_88 = 0u;
                }
                (void)sw.end_figure(fig, tc.t);
            }
        }
        return;
    }
    if (!fig.nav.has_value() || fig.parent.valid()) {
        return;
    }
    const auto* ft = tc.types.find_figure_type(fig.kind);
    // Soft runtime ship-to-ship hull separation so ships never overlap or sail through each other.
    {
        const std::int64_t self_half =
            (ft != nullptr && ft->hull_half_88.has_value() && *ft->hull_half_88 > 0)
                ? *ft->hull_half_88
                : 448LL;
        std::int64_t push_x = 0;
        std::int64_t push_y = 0;
        std::int64_t max_overlap = 0;
        bool dest_occupied_by_stationary = false;
        const bool has_order = fig.nav->order.has_value();
        const std::int64_t ord_x = has_order ? fig.nav->order->target_x_q8 : 0LL;
        const std::int64_t ord_y = has_order ? fig.nav->order->target_y_q8 : 0LL;
        const std::int64_t self_ord_d2 =
            has_order ? ((static_cast<std::int64_t>(fig.pos.x) - ord_x) *
                             (static_cast<std::int64_t>(fig.pos.x) - ord_x) +
                         (static_cast<std::int64_t>(fig.pos.y) - ord_y) *
                             (static_cast<std::int64_t>(fig.pos.y) - ord_y))
                      : 0LL;
        for_each_nearby_ship(sw.figures(), fig.pos, [&](const Figure& other) {
            if (other.id == fig.id || (other.state_word & kShipOnStocksState) != 0u) {
                return true;
            }
            const auto* oft = tc.types.find_figure_type(other.kind);
            const std::int64_t other_half =
                (oft != nullptr && oft->hull_half_88.has_value() && *oft->hull_half_88 > 0)
                    ? *oft->hull_half_88
                    : 448LL;
            const std::int64_t min_sep =
                std::max<std::int64_t>(720LL, ((self_half + other_half) * 90LL) / 100LL);
            if (has_order && self_ord_d2 <= (3LL * 256LL) * (3LL * 256LL) && other.nav.has_value() &&
                !other.nav->order.has_value() && other.nav->nodes.empty()) {
                const std::int64_t odx = static_cast<std::int64_t>(other.pos.x) - ord_x;
                const std::int64_t ody = static_cast<std::int64_t>(other.pos.y) - ord_y;
                if (odx * odx + ody * ody < min_sep * min_sep) {
                    dest_occupied_by_stationary = true;
                }
            }
            std::int64_t dx = static_cast<std::int64_t>(fig.pos.x) - other.pos.x;
            std::int64_t dy = static_cast<std::int64_t>(fig.pos.y) - other.pos.y;
            const std::int64_t d2 = dx * dx + dy * dy;
            if (d2 >= min_sep * min_sep) {
                return true;
            }
            if (d2 == 0) {
                // Deterministic tie-break when two hulls sit on the exact same coordinate.
                dx = (fig.id.v < other.id.v) ? -256LL : 256LL;
                dy = (fig.id.v & 1u) ? 128LL : -128LL;
            }
            const std::int64_t d2_pos = std::max<std::int64_t>(1LL, dx * dx + dy * dy);
            std::uint64_t rx = static_cast<std::uint64_t>(d2_pos);
            std::uint64_t rr = 0;
            std::uint64_t rbit = std::uint64_t{1} << 62;
            while (rbit > rx) rbit >>= 2;
            while (rbit != 0) {
                if (rx >= rr + rbit) {
                    rx -= rr + rbit;
                    rr = (rr >> 1) + rbit;
                } else {
                    rr >>= 1;
                }
                rbit >>= 2;
            }
            const std::int64_t dist = static_cast<std::int64_t>(rr);
            const std::int64_t overlap = min_sep - dist;
            if (overlap > max_overlap) {
                max_overlap = overlap;
            }
            const std::int64_t div_d = std::max<std::int64_t>(1LL, dist);
            push_x += (dx * overlap) / div_d;
            push_y += (dy * overlap) / div_d;
            // Deterministic starboard passing bias when two moving ships meet head-on.
            if (has_order && other.nav.has_value() && other.nav->order.has_value()) {
                push_x += (-dy * overlap) / (4LL * div_d);
                push_y += (dx * overlap) / (4LL * div_d);
            }
            return true;
        });
        const bool freight_active =
            fig.freight.has_value() && fig.freight->status == FreightStatus::Running;
        const bool freight_sailing = freight_active && fig.freight->phase == FreightPhase::Sailing;
        const bool freight_docked = freight_active && !freight_sailing &&
                                    fig.freight->phase != FreightPhase::NeedLeg;
        // Never push a moored freight ship off its stop dock during Wait/Scan/Transfer/CompleteStop,
        // nor push an arriving freight ship back off its occupied dock tile (prevents Reject::OutOfRange).
        if (max_overlap > 0 && (push_x != 0 || push_y != 0) &&
            !freight_docked && !(freight_sailing && dest_occupied_by_stationary)) {
            auto isqrt64 = [](std::int64_t v) -> std::int64_t {
                if (v <= 0) return 0;
                std::uint64_t x = static_cast<std::uint64_t>(v);
                std::uint64_t r = 0;
                std::uint64_t bit = std::uint64_t{1} << 62;
                while (bit > x) bit >>= 2;
                while (bit != 0) {
                    if (x >= r + bit) {
                        x -= r + bit;
                        r = (r >> 1) + bit;
                    } else {
                        r >>= 1;
                    }
                    bit >>= 2;
                }
                return static_cast<std::int64_t>(r);
            };
            const std::int64_t plen = isqrt64(push_x * push_x + push_y * push_y);
            const std::int64_t dt_ms = std::clamp<std::int64_t>(tc.dt_ms, 10LL, 250LL);
            const std::int64_t max_step = std::clamp<std::int64_t>((48LL * dt_ms) / 50LL, 8LL, 96LL);
            const std::int64_t step_q8 =
                std::clamp<std::int64_t>((max_overlap * dt_ms) / 150LL, 6LL, max_step);
            const std::int32_t sx_q8 =
                static_cast<std::int32_t>((push_x * step_q8) / std::max<std::int64_t>(1LL, plen));
            const std::int32_t sy_q8 =
                static_cast<std::int32_t>((push_y * step_q8) / std::max<std::int64_t>(1LL, plen));
            const std::int32_t nx = fig.pos.x + sx_q8;
            const std::int32_t ny = fig.pos.y + sy_q8;
            const std::int32_t ntx = tile_of_q8(nx);
            const std::int32_t nty = tile_of_q8(ny);
            const std::int32_t ww = static_cast<std::int32_t>(tc.settings.world_width);
            const std::int32_t wh = static_cast<std::int32_t>(tc.settings.world_height);
            if (ntx >= 2 && nty >= 2 && ntx + 2 < ww && nty + 2 < wh) {
                // O(1) point query matching WorldTileSource::tile_is_water (avoids rebuilding
                // a full-map 64 KB WorldTileSource on every overlapping ship tick).
                const bool clearance = tc.rules.forestry_claim_hygiene;
                auto island_at_pt = [&](std::int32_t px, std::int32_t pz) -> const Island* {
                    const auto iid = tc.islands.island_at(px, pz);
                    return iid ? sw.island(*iid) : nullptr;
                };
                auto point_is_water = [&](std::int32_t px, std::int32_t pz) -> bool {
                    const Island* pisl = island_at_pt(px, pz);
                    if (pisl != nullptr) {
                        const VertexGrid pgrid = VertexGrid::of(*pisl);
                        if (pgrid.ok()) {
                            const auto pv = [&](std::int32_t vx, std::int32_t vz) {
                                return std::uint32_t{pgrid.at(vx, vz).value_or(0)};
                            };
                            const std::uint32_t sum = pv(px, pz) + pv(px + 1, pz) +
                                                      pv(px, pz + 1) + pv(px + 1, pz + 1);
                            if ((sum >> 2) > 19u) {
                                return false;
                            }
                        }
                        const Slot pidx = pisl->tiles.index_of(px, pz);
                        if (pidx != kNoSlot) {
                            const std::uint32_t pobj = pisl->tiles.object(pidx);
                            if (pobj != 0u) {
                                if (const BuildingType* pbt = tc.types.find(TypeId{pobj});
                                    pbt != nullptr) {
                                    if (clearance && is_ship_blocking_building(*pbt)) {
                                        return false;
                                    }
                                    const std::uint32_t f32 =
                                        pbt->head_raw.size() >= 0x18u
                                            ? (static_cast<std::uint32_t>(pbt->head_raw[0x14]) |
                                               (static_cast<std::uint32_t>(pbt->head_raw[0x15]) << 8) |
                                               (static_cast<std::uint32_t>(pbt->head_raw[0x16]) << 16) |
                                               (static_cast<std::uint32_t>(pbt->head_raw[0x17]) << 24))
                                            : 0u;
                                    if (object_tile_blocks(
                                            object_height_units(f32),
                                            std::uint32_t{pisl->tiles.item_height(pidx)})) {
                                        return false;
                                    }
                                }
                            }
                        }
                    }
                    if (clearance) {
                        for (std::int32_t dz = -1; dz <= 1; ++dz) {
                            for (std::int32_t dx = -1; dx <= 1; ++dx) {
                                if (dx == 0 && dz == 0) {
                                    continue;
                                }
                                const std::int32_t bx = px + dx;
                                const std::int32_t bz = pz + dz;
                                if (bx < 0 || bz < 0 || bx >= ww || bz >= wh) {
                                    continue;
                                }
                                const Island* bisl =
                                    (pisl != nullptr && pisl->tiles.contains(bx, bz))
                                        ? pisl
                                        : island_at_pt(bx, bz);
                                if (bisl == nullptr) {
                                    continue;
                                }
                                const Slot bidx = bisl->tiles.index_of(bx, bz);
                                if (bidx == kNoSlot) {
                                    continue;
                                }
                                const std::uint32_t bobj = bisl->tiles.object(bidx);
                                if (bobj == 0u) {
                                    continue;
                                }
                                const BuildingType* bbt = tc.types.find(TypeId{bobj});
                                if (bbt == nullptr) {
                                    continue;
                                }
                                if (is_ship_blocking_building(*bbt)) {
                                    return false;
                                }
                                if (bbt->cls != RuntimeClass::Plain) {
                                    const VertexGrid bgrid = VertexGrid::of(*bisl);
                                    if (bgrid.ok()) {
                                        const auto bv = [&](std::int32_t vx, std::int32_t vz) {
                                            return std::uint32_t{bgrid.at(vx, vz).value_or(0)};
                                        };
                                        const std::uint32_t bsum =
                                            bv(bx, bz) + bv(bx + 1, bz) + bv(bx, bz + 1) +
                                            bv(bx + 1, bz + 1);
                                        if ((bsum >> 2) <= 19u) {
                                            return false;
                                        }
                                    }
                                }
                            }
                        }
                    }
                    return true;
                };
                if (point_is_water(ntx, nty)) {
                    // The planned way is a list of steps from where the ship was. Pushed to another
                    // tile it would lead past the target or over land: plan it again from here.
                    if (fig.nav->order && fig.nav->order->routed &&
                        (ntx != tile_of_q8(fig.pos.x) || nty != tile_of_q8(fig.pos.y))) {
                        fig.nav->order->routed = false;
                        fig.nav->nodes.clear();
                        fig.nav->seg = NavSegment{NavSegKind::Idle, 0u, 100u, kNavIdleSpeedQ32, 0u};
                        fig.nav->res24[0] = fig.nav->res24[1] = 0u;
                    }
                    fig.nav->pos_u[0] += static_cast<std::int64_t>(sx_q8) * kNavPosUnitsPerQ8;
                    fig.nav->pos_u[1] += static_cast<std::int64_t>(sy_q8) * kNavPosUnitsPerQ8;
                    fig.pos.x = nx;
                    fig.pos.y = ny;
                    // Keep embarked crew positions synced with the separated hull.
                    std::vector<FigureId> cstack;
                    const auto push_crew = [&](FigureId parent) {
                        const auto cit = sw.figures().children.find(parent);
                        if (cit != sw.figures().children.end()) {
                            for (auto c = cit->second.rbegin(); c != cit->second.rend(); ++c) {
                                cstack.push_back(*c);
                            }
                        }
                    };
                    push_crew(fig.id);
                    while (!cstack.empty()) {
                        const FigureId cid = cstack.back();
                        cstack.pop_back();
                        sw.fx.figure_moves.push_back(FigureMove{cid, fig.pos});
                        push_crew(cid);
                    }
                }
            }
        }
        // If our target berth is already occupied by a moored ship and we're alongside it, settle
        // cleanly here instead of oscillating back and forth onto the occupied tile.
        // Never raw-reset nav->order on a freight ship: FreightRoutes owns the order invariant
        // (FreightRoutes::validate requires order while Sailing) and awaits ShipArrived.
        if (!fig.freight.has_value() && dest_occupied_by_stationary && max_overlap > 0 &&
            fig.nav->order.has_value()) {
            fig.nav->order.reset();
            fig.nav->ticket.reset();
            fig.nav->nodes.clear();
            fig.nav->seg = NavSegment{NavSegKind::Idle, 0u, 100u, kNavIdleSpeedQ32,
                                      kNavIdleSpeedQ32 * kNavScale};
            fig.nav->res24[0] = fig.nav->res24[1] = 0u;
        }
    }
    // Step-size-independent 1.0s (500-tick) cadence via fig.stamp: works cleanly whether
    // World::advance runs at 16ms, 100ms, or 500ms per step!
    const std::uint16_t nav_elapsed =
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(tc.t) - fig.stamp);
    if (nav_elapsed < 500u) {
        return;
    }
    fig.stamp = static_cast<std::uint16_t>(tc.t);
    const std::uint32_t max_hp =
        (ft != nullptr && ft->nav.has_value() && ft->nav->max_hp > 0) ? ft->nav->max_hp : 100u;
    if (!fig.nav->health.has_value()) {
        fig.nav->health = max_hp;
    }

    const std::int64_t kCannonRangeQ8 = static_cast<std::int64_t>(kShipCannonRangeTiles) * 256LL;
    const std::int64_t kCannonRangeSq = kCannonRangeQ8 * kCannonRangeQ8;
    const Player* def_pl = sw.players().find(fig.owner);
    const bool def_hull =
        def_pl != nullptr && def_pl->research.researched(kResearchReinforcedHull);
    const std::uint32_t my_mounted =
        std::min(fig.cargo_88, ship_max_cannons(tc.types, fig.kind));

    bool in_combat = false;
    std::uint32_t total_dmg = 0u;
    std::array<std::uint32_t, 32> dmg_by_attacker{};
    std::optional<FixedPos> nearest_hostile_pos;
    std::int64_t nearest_hostile_d2 = kCannonRangeSq + 1LL;
    auto record_dmg = [&](PlayerId attacker, std::uint32_t d) {
        total_dmg += d;
        if (attacker.valid() && attacker.v < dmg_by_attacker.size()) {
            dmg_by_attacker[attacker.v] += d;
        }
    };
    auto broadside_facing = [](std::uint8_t cur_d, std::int64_t tdx, std::int64_t tdy) {
        const std::uint8_t b = dir16_from_delta(tdx, tdy);
        const std::uint8_t bs1 = static_cast<std::uint8_t>((b + 4u) & 15u);
        const std::uint8_t bs2 = static_cast<std::uint8_t>((b + 12u) & 15u);
        auto ang_dist = [](std::uint8_t a, std::uint8_t c) {
            const int d = (static_cast<int>(c) - static_cast<int>(a)) & 15;
            return std::min(d, 16 - d);
        };
        return ang_dist(cur_d & 15u, bs1) <= ang_dist(cur_d & 15u, bs2) ? bs1 : bs2;
    };
    // 1. Ship-vs-Ship naval combat (O(1) spatial 3x3 ship_cells lookup; all focusing warships fire).
    for_each_nearby_ship(sw.figures(), fig.pos, [&](const Figure& other) {
        if (other.id == fig.id) {
            return true;
        }
        if (!players_at_war(sw.players(), fig.owner, other.owner)) {
            return true;
        }
        // Authentic HE CPirateCompPlayer: pirates never fire broadsides at white-flag ships
        // (they plunder them peacefully) or at unarmed vessels below their TYP cargo threshold.
        const Player* atk = sw.players().find(other.owner);
        if (atk != nullptr && atk->kind == 15u) {
            if ((fig.state_word & 0x0100u) != 0u) {
                return true;
            }
            if (my_mounted == 0u) {
                std::int64_t cargo_gold = 0;
                for (const ShipHold& h : fig.holds) {
                    if (h.goods != 0u && h.amount_88 >= kTon) {
                        cargo_gold += static_cast<std::int64_t>(h.amount_88 / kTon) *
                                      static_cast<std::int64_t>(
                                          ai_detail::base_trade_price(tc.types, h.goods, 0u));
                    }
                }
                if (cargo_gold <= pirate_min_cargo_gold(pirate_typ_of(*atk))) {
                    return true;
                }
            }
        }
        const std::int64_t dx = static_cast<std::int64_t>(other.pos.x) - fig.pos.x;
        const std::int64_t dy = static_cast<std::int64_t>(other.pos.y) - fig.pos.y;
        const std::int64_t d2 = dx * dx + dy * dy;
        if (d2 > kCannonRangeSq) {
            return true;
        }
        // 3D LOS check: ships cannot fire through islands, hills, trees, or coastal buildings!
        if (!check_cannon_los_sw(tc, sw, other.pos, kShipDeckHeight, fig.pos, kShipDeckHeight,
                                 kShipCannonArcPeak, BuildingId{}, TileXY{INT32_MIN, INT32_MIN})
                 .clear) {
            return true;
        }
        if (d2 < nearest_hostile_d2) {
            nearest_hostile_d2 = d2;
            nearest_hostile_pos = other.pos;
        }
        // Authentic: 0 cannons -> unarmed; DPS scales with mounted cannons!
        const std::uint32_t max_c = ship_max_cannons(tc.types, other.kind);
        const std::uint32_t mounted = std::min(other.cargo_88, max_c);
        if (mounted == 0u) {
            return true;
        }
        in_combat = true;
        const bool atk_tech = atk != nullptr && atk->research.researched(kResearchShipCannons);
        record_dmg(other.owner,
                   ship_cannon_dps(tc.types, other.kind, mounted, atk_tech, def_hull, max_hp));
        // Emit visual broadside cannonball/muzzle volley telemetry (non-hashed UI event).
        SimEvent vev;
        vev.kind = SimEventKind::CombatVfx;
        vev.tick = tc.tick;
        vev.player = other.owner;
        vev.figure = other.id;
        vev.combat_vfx = CombatVfxEvent{
            CombatVfxKind::ShipBroadside, other.pos, fig.pos, other.dir16,
            static_cast<std::uint8_t>(std::clamp<std::uint32_t>((mounted + 2u) / 3u, 1u, 4u))};
        sw.fx.ui.push_back(vev);
        return true;
    });
    // Orient stationary armed ships broadside toward their nearest engaged hostile target!
    if (my_mounted > 0u && nearest_hostile_pos.has_value() &&
        (!fig.nav->order.has_value() || fig.nav->seg.kind == NavSegKind::Idle)) {
        fig.dir16 = broadside_facing(
            fig.dir16, static_cast<std::int64_t>(nearest_hostile_pos->x) - fig.pos.x,
            static_cast<std::int64_t>(nearest_hostile_pos->y) - fig.pos.y);
    }

    // 2. Check if an enemy defensive tower is in range (pauses passive Shipyard hull repair;
    //    actual single-target cooldown-gated tower fire runs in enhanced_wildlife_player_pass).
    if (!in_combat) {
        const std::int32_t stx = tile_of_q8(fig.pos.x);
        const std::int32_t sty = tile_of_q8(fig.pos.y);
        for (std::uint32_t i = 0; i < tc.islands.count() && !in_combat; ++i) {
            const Island* isl = sw.island(IslandId{i});
            if (isl == nullptr) {
                continue;
            }
            const TileRect ir = isl->rect();
            if (stx < ir.x0 - 12 || stx > ir.x0 + static_cast<std::int32_t>(ir.w) + 12 ||
                sty < ir.y0 - 12 || sty > ir.y0 + static_cast<std::int32_t>(ir.h) + 12) {
                continue;
            }
            for (const auto& city : isl->cities) {
                if (!city.has_value() || !players_at_war(sw.players(), fig.owner, city->owner)) {
                    continue;
                }
                for (const auto& list : city->index.lists) {
                    for (const auto& bs : list.slots) {
                        if (!bs.has_value() || std::abs(bs->x - stx) > 13 ||
                            std::abs(bs->y - sty) > 13) {
                            continue;
                        }
                        const BuildingType* bt = tc.types.find(bs->type);
                        if (bt == nullptr || !is_defensive_tower_type(*bt)) {
                            continue;
                        }
                        const std::int32_t trange =
                            (bs->type.v == kTypeCannonTower || bt->cls == RuntimeClass::CannonTower)
                                ? 12
                                : 10;
                        const auto [fw, fh] = footprint(*bt, bs->rotation);
                        const FixedPos tpos{bs->x * 256 + static_cast<std::int32_t>(fw) * 128,
                                            bs->y * 256 + static_cast<std::int32_t>(fh) * 128};
                        const std::int64_t tdx = static_cast<std::int64_t>(tpos.x) - fig.pos.x;
                        const std::int64_t tdy = static_cast<std::int64_t>(tpos.y) - fig.pos.y;
                        if (tdx * tdx + tdy * tdy <=
                            (static_cast<std::int64_t>(trange) * 256LL) *
                                (static_cast<std::int64_t>(trange) * 256LL)) {
                            in_combat = true;
                            break;
                        }
                    }
                    if (in_combat) break;
                }
                if (in_combat) break;
            }
        }
    }

    if (total_dmg > 0u) {
        if (tc.mission != nullptr) {
            total_dmg = *fig.nav->health -
                        tc.mission->health_after(fig.id, *fig.nav->health, total_dmg);
        }
        if (*fig.nav->health <= total_dmg) {
            *fig.nav->health = 0;
            // A7: attribute the ship loss directly to the highest-damage killer in improved mode
            // so concurrent wars never cross-contaminate war_losses and replacements do not hide it.
            if (tc.ai_improved) {
                PlayerId top_killer{};
                std::uint32_t top_dmg = 0u;
                for (std::uint32_t pid = 0u; pid < dmg_by_attacker.size(); ++pid) {
                    if (dmg_by_attacker[pid] > top_dmg && PlayerId{pid} != fig.owner) {
                        top_dmg = dmg_by_attacker[pid];
                        top_killer = PlayerId{pid};
                    }
                }
                if (top_killer.valid()) {
                    sw.fx.war_ship_losses.push_back(WarShipLoss{fig.owner, top_killer});
                }
            }
            SimEvent ev;
            ev.kind = SimEventKind::Notice;
            ev.tick = tc.tick;
            ev.player = fig.owner;
            ev.code = 0x514Bu;
            ev.x = tile_of_q8(fig.pos.x);
            ev.y = tile_of_q8(fig.pos.y);
            sw.fx.ui.push_back(ev);
            SimEvent sev;
            sev.kind = SimEventKind::CombatVfx;
            sev.tick = tc.tick;
            sev.player = fig.owner;
            sev.figure = fig.id;
            sev.combat_vfx = CombatVfxEvent{CombatVfxKind::ShipSink, fig.pos, fig.pos, fig.dir16, 4u};
            sw.fx.ui.push_back(sev);
            (void)sw.end_figure(fig, tc.t);
            return;
        }
        *fig.nav->health -= total_dmg;
        // Emit lightweight volley notice for cannon audio feedback (throttled per 2s).
        if ((tc.tick % 1000u) < 500u) {
            bool pirate_attacker = false;
            for (std::uint32_t pid = 0u; pid < dmg_by_attacker.size(); ++pid) {
                if (dmg_by_attacker[pid] > 0u) {
                    if (const Player* apl = sw.players().find(PlayerId{pid});
                        apl != nullptr && apl->kind == 15u) {
                        pirate_attacker = true;
                        break;
                    }
                }
            }
            SimEvent cev;
            cev.kind = SimEventKind::Notice;
            cev.tick = tc.tick;
            cev.player = fig.owner;
            cev.code = 0x514Au;
            cev.x = tile_of_q8(fig.pos.x);
            cev.y = tile_of_q8(fig.pos.y);
            cev.order_id = pirate_attacker ? 1u : 0u;
            sw.fx.ui.push_back(cev);
        }
    }

    // Authentic Shipyard passive out-of-combat repair (within 12 tiles of a friendly Shipyard).
    if (!in_combat && *fig.nav->health < max_hp) {
        const std::int32_t tx = fig.pos.x / 256;
        const std::int32_t ty = fig.pos.y / 256;
        bool near_shipyard = false;
        for (std::uint32_t i = 0; i < tc.islands.count() && !near_shipyard; ++i) {
            const Island* isl = sw.island(IslandId{i});
            if (isl == nullptr) {
                continue;
            }
            const TileRect r = isl->rect();
            if (tx < r.x0 - 14 || tx > r.x0 + static_cast<std::int32_t>(r.w) + 14 ||
                ty < r.y0 - 14 || ty > r.y0 + static_cast<std::int32_t>(r.h) + 14) {
                continue;
            }
            for (const auto& c : isl->cities) {
                if (!c.has_value() || c->owner != fig.owner) {
                    continue;
                }
                for (const auto& list : c->index.lists) {
                    for (const auto& bs : list.slots) {
                        if (!bs.has_value() ||
                            (bs->type.v != kTypeSmallShipyard && bs->type.v != kTypeLargeShipyard)) {
                            continue;
                        }
                        const std::int32_t dx = bs->x - tx;
                        const std::int32_t dy = bs->y - ty;
                        if (dx * dx + dy * dy <= 144) {
                            near_shipyard = true;
                            break;
                        }
                    }
                    if (near_shipyard) break;
                }
                if (near_shipyard) break;
            }
        }
        if (near_shipyard) {
            const std::uint32_t heal = std::max<std::uint32_t>(2u, max_hp / 40u);
            *fig.nav->health = std::min(max_hp, *fig.nav->health + heal);
        }
    }
}

// --- 3b. Enhanced Wildlife & Hunter Patrol Population Pass ---
// Exact 7x32 climate wildlife species probability table from AnnoWelt.dll VA
// (0=Polar, 1=Tundra, 2=Nord, 3=Praerie, 4=Dschungel, 5=Steppe, 6=Desert).
// In Nord (2), Deer/Stag (501/504/502/505/503) dominate while Brown Bear (131) is rare (1/32 = 3.1%).
void check_player_defeat_now(const TickContext& tc, SerialWorld& sw, Player& player) {
    if (player.state != PlayerState::Alive || !is_human_or_ai_kind(player.kind)) {
        return;
    }
    bool has_city = false;
    for (std::uint32_t i = 0; i < tc.islands.count(); ++i) {
        const Island* isl = sw.island(IslandId{i});
        if (isl == nullptr) {
            continue;
        }
        for (const auto& c : isl->cities) {
            if (c.has_value() && c->owner == player.index) {
                has_city = true;
                break;
            }
        }
        if (has_city) {
            break;
        }
    }
    bool has_ship = false;
    for (const auto& [ck, sids] : sw.figures().ship_cells) {
        for (const FigureId sid : sids) {
            const Figure* sf = find_figure(sw.figures(), sid);
            if (sf != nullptr && !sf->expiry_stamp.has_value() && sf->owner == player.index &&
                sf->nav.has_value()) {
                has_ship = true;
                break;
            }
        }
        if (has_ship) {
            break;
        }
    }
    if (!has_city && !has_ship) {
        player.state = PlayerState::Defeated;
        // Enhanced Mode: grant Triumphal Arch (bit 29, INFRA_STUFE_TRIUMPH -> 2780) to surviving
        // rival players when an opponent is defeated.
        if (tc.rules.forestry_claim_hygiene && tc.serial != nullptr &&
            tc.serial->players != nullptr) {
            for (auto& slot : tc.serial->players->slots) {
                if (slot.has_value() && slot->index != player.index &&
                    slot->state == PlayerState::Alive && is_human_or_ai_kind(slot->kind)) {
                    slot->flags |= (std::uint32_t{1} << 29);
                }
            }
        }
        SimEvent ev;
        ev.kind = SimEventKind::Notice;
        ev.tick = tc.tick;
        ev.player = player.index;
        ev.code = 0xDEADu;
        sw.fx.ui.push_back(ev);
    }
}

void enhanced_wildlife_player_pass(void* /*ctx*/, const TickContext& tc, SerialWorld& sw,
                                   Player& player) {
    if (player.state != PlayerState::Alive) {
        return;
    }
    // Defensive Towers (2229 Cannon Tower, 2230 Guard Tower, 2246 Watchtower): fire at ONE
    // hostile land unit or ship per authentic reload cooldown with 3D LOS and splash damage.
    if (has_any_land_war_enemy(sw.players(), player.index)) {
        auto visit_tower = [&](const Island& isl, const Building& b) {
            const BuildingType* bt = tc.types.find(b.type);
            if (bt == nullptr || !is_defensive_tower_type(*bt)) {
                return;
            }
            const bool is_cannon =
                (b.type.v == kTypeCannonTower || bt->cls == RuntimeClass::CannonTower);
            const std::uint32_t cooldown = is_cannon ? 1162u : 700u;
            const auto* tin = std::get_if<Inert>(&b.payload);
            const std::uint16_t tlast = tin != nullptr ? tin->last : 0u;
            const std::uint16_t elapsed =
                static_cast<std::uint16_t>(static_cast<std::uint16_t>(tc.t) - tlast);
            if (elapsed < cooldown) {
                return;
            }
            const std::int32_t trange = is_cannon ? 12 : 10;
            const std::int64_t trange_q8 = static_cast<std::int64_t>(trange) * 256LL;
            const std::int64_t trange_sq = trange_q8 * trange_q8;
            const auto [fw, fh] = footprint(*bt, b.rotation);
            const FixedPos tpos{b.x * 256 + static_cast<std::int32_t>(fw) * 128,
                                b.y * 256 + static_cast<std::int32_t>(fh) * 128};
            const std::int32_t tower_h =
                terrain_height_at_tile(isl, b.x, b.y) +
                static_cast<std::int32_t>(std::max<std::uint32_t>(
                    48u, building_object_height_q4(*bt)));
            // Plunging arrow volley from Guard/Watchtowers clears an adjacent shoreline Kontor;
            // flat cannonballs from Cannon Towers keep low ballistic trajectory (12).
            const std::int32_t arc_peak = is_cannon ? 12 : 48;

            const Figure* best_target = nullptr;
            bool best_is_ship = false;
            std::int64_t best_d2 = trange_sq + 1LL;

            // Scan hostile land units in range via O(1) spatial combat_cells.
            for_each_nearby_combat_unit(sw.figures(), tpos, trange, [&](const Figure& cand) {
                if (!players_at_war(sw.players(), player.index, cand.owner)) {
                    return true;
                }
                const std::int64_t dx = static_cast<std::int64_t>(cand.pos.x) - tpos.x;
                const std::int64_t dy = static_cast<std::int64_t>(cand.pos.y) - tpos.y;
                if (dx < -trange_q8 || dx > trange_q8 || dy < -trange_q8 || dy > trange_q8) {
                    return true;
                }
                const std::int64_t d2 = dx * dx + dy * dy;
                if (d2 > trange_sq || d2 >= best_d2) {
                    return true;
                }
                const Island* uisl = island_containing_pos(tc, sw, cand.pos);
                const std::int32_t uh =
                    (uisl != nullptr ? terrain_height_at_tile(*uisl, tile_of_q8(cand.pos.x),
                                                              tile_of_q8(cand.pos.y))
                                     : 48) +
                    8;
                if (!check_cannon_los_sw(tc, sw, tpos, tower_h, cand.pos, uh, arc_peak, b.id,
                                         TileXY{INT32_MIN, INT32_MIN})
                         .clear) {
                    return true;
                }
                best_d2 = d2;
                best_target = &cand;
                best_is_ship = false;
                return true;
            });

            // Scan hostile ships in range.
            for_each_nearby_ship(sw.figures(), tpos, [&](const Figure& sh) {
                if (!players_at_war(sw.players(), player.index, sh.owner)) {
                    return true;
                }
                const std::int64_t dx = static_cast<std::int64_t>(sh.pos.x) - tpos.x;
                const std::int64_t dy = static_cast<std::int64_t>(sh.pos.y) - tpos.y;
                const std::int64_t d2 = dx * dx + dy * dy;
                if (d2 > trange_sq || d2 >= best_d2) {
                    return true;
                }
                if (!check_cannon_los_sw(tc, sw, tpos, tower_h, sh.pos, kShipDeckHeight, arc_peak,
                                         b.id, TileXY{INT32_MIN, INT32_MIN})
                         .clear) {
                    return true;
                }
                best_d2 = d2;
                best_target = &sh;
                best_is_ship = true;
                return true;
            });

            if (best_target == nullptr) {
                return;
            }
            sw.fx.combat_effects.push_back(CombatEffect{
                CombatEffect::Kind::StampBuilding, FigureId{}, b.id, player.index,
                static_cast<std::uint32_t>(static_cast<std::uint16_t>(tc.t))});
            if (best_is_ship) {
                const auto* sft = tc.types.find_figure_type(best_target->kind);
                const std::uint32_t smax =
                    (sft != nullptr && sft->nav.has_value() && sft->nav->max_hp > 0u)
                        ? sft->nav->max_hp
                        : 1000u;
                std::uint32_t tdmg = is_cannon ? 1000u : 250u;
                if (smax < 1000u) {
                    tdmg = std::max<std::uint32_t>(1u, (tdmg * smax) / 10000u);
                }
                if (const Player* def_pl = sw.players().find(best_target->owner);
                    def_pl != nullptr && def_pl->research.researched(kResearchReinforcedHull)) {
                    tdmg = std::max<std::uint32_t>(1u, (tdmg * 96u) / 128u);
                }
                sw.fx.combat_effects.push_back(CombatEffect{
                    CombatEffect::Kind::DamageShip, best_target->id, b.id, player.index, tdmg});
            } else {
                const std::uint32_t base_dmg =
                    is_cannon
                        ? 1000u
                        : (player.research.researched(kResearchHardenedArrowheads)
                               ? ((70u * 140u) / 128u)
                               : 70u);
                auto hit_unit = [&](const Figure& v, std::uint32_t raw) {
                    if (raw == 0u) return;
                    const Player* vpl = sw.players().find(v.owner);
                    const std::uint32_t d = apply_land_armor_mitigation(raw, v.kind, vpl);
                    sw.fx.combat_effects.push_back(CombatEffect{
                        CombatEffect::Kind::DamageFigure, v.id, b.id, player.index, d,
                        CombatVfxEvent{is_cannon ? CombatVfxKind::KilledByCannon
                                                 : CombatVfxKind::KilledByArrow,
                                       tpos, best_target->pos, 0u, 1u, v.id, FigureId{}}});
                };
                hit_unit(*best_target, base_dmg);
                if (is_cannon) {
                    const std::int32_t tower_splash_q8 = 384; // 1.5 tiles
                    const std::int64_t tower_splash_sq =
                        static_cast<std::int64_t>(tower_splash_q8) * tower_splash_q8;
                    for_each_nearby_combat_unit(
                        sw.figures(), best_target->pos, 2, [&](const Figure& sp) {
                            if (sp.id == best_target->id ||
                                !players_at_war(sw.players(), player.index, sp.owner)) {
                                return true;
                            }
                            const std::int64_t sdx =
                                static_cast<std::int64_t>(sp.pos.x) - best_target->pos.x;
                            const std::int64_t sdy =
                                static_cast<std::int64_t>(sp.pos.y) - best_target->pos.y;
                            const std::int64_t sd2 = sdx * sdx + sdy * sdy;
                            if (sd2 <= tower_splash_sq) {
                                hit_unit(sp, apply_splash_falloff(base_dmg, det_isqrt64(sd2),
                                                                  tower_splash_q8));
                            }
                            return true;
                        });
                }
            }
            SimEvent tev;
            tev.kind = SimEventKind::CombatVfx;
            tev.tick = tc.tick;
            tev.player = player.index;
            tev.building = b.id;
            tev.combat_vfx = CombatVfxEvent{
                (is_cannon || best_is_ship) ? CombatVfxKind::TowerCannon
                                            : CombatVfxKind::HunterArrow,
                tpos, best_target->pos, 0u, static_cast<std::uint8_t>(is_cannon ? 2u : 1u)};
            sw.fx.ui.push_back(tev);
        };
        for (std::uint32_t i = 0; i < tc.islands.count(); ++i) {
            const Island* isl = sw.island(IslandId{i});
            if (isl == nullptr) {
                continue;
            }
            const IslandAuraCache& a = isl->cache.auras;
            if (a.valid && a.revision == isl->cache.building_revision) {
                for (const BuildingKey& bk : a.towers) {
                    const City* c = isl->city(bk.city.city);
                    if (c == nullptr || c->owner != player.index ||
                        bk.list >= c->index.lists.size() ||
                        bk.slot >= c->index.lists[bk.list].slots.size() ||
                        !c->index.lists[bk.list].slots[bk.slot].has_value()) {
                        continue;
                    }
                    visit_tower(*isl, *c->index.lists[bk.list].slots[bk.slot]);
                }
            } else {
                for (const auto& city : isl->cities) {
                    if (!city.has_value() || city->owner != player.index) {
                        continue;
                    }
                    for (const auto& list : city->index.lists) {
                        for (const auto& bs : list.slots) {
                            if (bs.has_value()) {
                                visit_tower(*isl, *bs);
                            }
                        }
                    }
                }
            }
        }
    }
    if (!is_human_or_ai_kind(player.kind)) {
        return;
    }
    // Periodic defeat check on each player's own upkeep cadence (fires reliably regardless of
    // step_ms or round-robin player_table_tick order, and only after initial tick > 0).
    const bool upkeep_due =
        tc.tick >= tc.cfg.upkeep_period &&
        static_cast<std::uint16_t>(tc.t - player.upkeep_stamp) >= tc.cfg.upkeep_period;
    if (upkeep_due && tc.islands.count() > 0u) {
        check_player_defeat_now(tc, sw, player);
        if (player.state != PlayerState::Alive) {
            return;
        }
        // Authentic GOG/HE CompLogic.dll AI treasury stabilization:
        // computer rivals (kind 12/13) with active settlements receive periodic upkeep relief
        // (`539g` / `1375g` from CompLogic's difficulty table) when gold drops below reserve so
        // mid/late-game Settler/Citizen supply chains never freeze in permanent debt.
        // The amounts are the table in ai_tuning.hpp; whether the improved mode pays it too is
        // kAiSubsidyInImprovedMode (AI-FIN-4).
        if (const std::int64_t relief =
                ai_subsidy_amount(player, tc.ai_improved, tc.ai_subsidy);
            relief > 0) {
            bool has_city = false;
            for (std::uint32_t i = 0; i < tc.islands.count() && !has_city; ++i) {
                if (const Island* isl = sw.island(IslandId{i}); isl != nullptr) {
                    for (const auto& c : isl->cities) {
                        if (c.has_value() && c->owner == player.index) {
                            has_city = true;
                            break;
                        }
                    }
                }
            }
            if (has_city) {
                sw.fx.money.push_back(MoneyDelta{player.index, relief});
            }
        }
    }

    // Run world-wide spawns once per world cycle on the lowest alive human/AI slot.
    for (std::uint32_t p = 0; p < player.index.v; ++p) {
        if (const Player* earlier = sw.players().find(PlayerId{p});
            earlier != nullptr && earlier->state == PlayerState::Alive &&
            is_human_or_ai_kind(earlier->kind)) {
            return;
        }
    }

    // Dispatch animated road-following firefighters (kJobFirefighter / FIG 145) immediately
    // whenever any building is burning (must NOT wait for the 60s upkeep cadence!).
    if (tc.fires != nullptr && !tc.fires->fires.empty()) {
        std::vector<BuildingId> active_ff_homes;
        std::vector<BuildingId> claimed_fires;
        for (const Slot fi : sw.figures().non_wildlife_slots) {
            const auto& f = sw.figures().list.slots[fi];
            if (!f || f->expiry_stamp || f->job != kJobFirefighter) {
                continue;
            }
            if (f->home.valid()) {
                active_ff_homes.push_back(f->home);
            }
            if (f->transport.target.valid()) {
                claimed_fires.push_back(f->transport.target);
            }
        }
        auto resolve_ff_kind = [&](const BuildingType& bt) -> std::uint32_t {
            if (bt.has_prod) {
                for (const std::uint32_t fid : bt.prod.figure_ids) {
                    if (fid != 0u && tc.types.find_figure_type(fid) != nullptr) {
                        return fid;
                    }
                }
            }
            for (const auto& ft : tc.types.figure_types()) {
                if (ft.route == 32u) {
                    return ft.id;
                }
            }
            return 145u;
        };
        auto find_brigade_road_door = [&](const Island& isl, const Building& b,
                                          const BuildingType& bt) -> std::optional<TileXY> {
            const auto [fw, fh] = footprint(bt, b.rotation);
            for (std::int32_t ty = b.y - 1; ty <= b.y + static_cast<std::int32_t>(fh); ++ty) {
                for (std::int32_t tx = b.x - 1; tx <= b.x + static_cast<std::int32_t>(fw); ++tx) {
                    const bool on_edge =
                        (tx == b.x - 1 || tx == b.x + static_cast<std::int32_t>(fw) ||
                         ty == b.y - 1 || ty == b.y + static_cast<std::int32_t>(fh));
                    const bool is_corner =
                        (tx == b.x - 1 || tx == b.x + static_cast<std::int32_t>(fw)) &&
                        (ty == b.y - 1 || ty == b.y + static_cast<std::int32_t>(fh));
                    if (!on_edge || is_corner) {
                        continue;
                    }
                    const Slot ti = isl.tile_index(tx, ty);
                    if (ti == kNoSlot) {
                        continue;
                    }
                    const std::uint32_t oid = isl.tiles.object(ti);
                    const BuildingType* obt = oid != 0u ? tc.types.find(TypeId{oid}) : nullptr;
                    const bool is_rd =
                        isl.tiles.walk_code(ti) == 0u ||
                        (obt != nullptr &&
                         (obt->walk_class == 1u || (obt->flags_word & kRoadFlag) != 0u ||
                          obt->prodtype == 194u || obt->prodtype == 195u ||
                          obt->prodtype == 198u || obt->prodtype == 199u ||
                          obt->prodtype == 200u));
                    if (is_rd) {
                        return TileXY{tx, ty};
                    }
                }
            }
            return std::nullopt;
        };
        std::vector<std::uint32_t> fire_islands;
        fire_islands.reserve(tc.fires->fires.size());
        for (const BuildingFire& bf : tc.fires->fires) {
            const IslandId iid = island_of(bf.building);
            if (iid.valid() && iid.v < tc.islands.count()) {
                fire_islands.push_back(iid.v);
            }
        }
        std::sort(fire_islands.begin(), fire_islands.end());
        fire_islands.erase(std::unique(fire_islands.begin(), fire_islands.end()),
                           fire_islands.end());
        auto process_brigade = [&](const Island& isl, const City& c, const Building& b) {
            const BuildingType* bt = tc.types.find(b.type);
            if (bt == nullptr ||
                (bt->cls != RuntimeClass::FireBrigade && b.type.v != kTypeFireBrigade)) {
                return;
            }
            if (const auto* in = std::get_if<Inert>(&b.payload);
                in != nullptr && !in->financial_active.value_or(true)) {
                return;
            }
            // One alone (the original's number) puts houses out more slowly than a
            // fire in a dense town sets new ones alight.
            const std::size_t max_ff = 2u;
            const std::size_t cur_ff = static_cast<std::size_t>(
                std::count(active_ff_homes.begin(), active_ff_homes.end(), b.id));
            if (cur_ff >= max_ff) {
                return;
            }
            const auto road_door = find_brigade_road_door(isl, b, *bt);
            if (!road_door.has_value()) {
                return; // Authentic rule: Fire Brigade must connect to a road!
            }
            const auto [fw, fh] = footprint(*bt, b.rotation);
            const std::int32_t bcx = b.x + static_cast<std::int32_t>(fw / 2u);
            const std::int32_t bcy = b.y + static_cast<std::int32_t>(fh / 2u);
            const std::int32_t brad = static_cast<std::int32_t>(
                std::max(bt->action_radius, kFireBrigadeServiceRadius));
            const Building* pick_fire = nullptr;
            std::int64_t best_d2 = std::numeric_limits<std::int64_t>::max();
            for (const BuildingFire& bf : tc.fires->fires) {
                if (island_of(bf.building) != isl.index) {
                    continue;
                }
                const Building* fb = sw.find_building(bf.building);
                if (fb == nullptr) {
                    continue;
                }
                const BuildingType* fbt = tc.types.find(fb->type);
                const auto [ffw, ffh] =
                    fbt != nullptr ? footprint(*fbt, fb->rotation)
                                   : std::pair<std::uint32_t, std::uint32_t>{2u, 2u};
                const std::int32_t fcx = fb->x + static_cast<std::int32_t>(ffw / 2u);
                const std::int32_t fcy = fb->y + static_cast<std::int32_t>(ffh / 2u);
                const std::int64_t dx = static_cast<std::int64_t>(fcx) - bcx;
                const std::int64_t dy = static_cast<std::int64_t>(fcy) - bcy;
                const std::int64_t d2 = dx * dx + dy * dy;
                if (d2 > static_cast<std::int64_t>(brad) * brad) {
                    continue;
                }
                const bool already_claimed =
                    std::find(claimed_fires.begin(), claimed_fires.end(), fb->id) !=
                    claimed_fires.end();
                const std::int64_t score = d2 + (already_claimed ? 100000LL : 0LL);
                if (score < best_d2) {
                    best_d2 = score;
                    pick_fire = fb;
                }
            }
            if (pick_fire == nullptr) {
                return;
            }
            SpawnRequest s;
            s.owner = c.owner;
            s.home = b.id;
            s.figure_kind = resolve_ff_kind(*bt);
            s.job = kJobFirefighter;
            s.patrol_target = pick_fire->id;
            s.pos = FixedPos{road_door->x * 256 + 128, road_door->y * 256 + 128};
            sw.fx.spawns.push_back(s);
            active_ff_homes.push_back(b.id);
            claimed_fires.push_back(pick_fire->id);
        };
        for (const std::uint32_t i : fire_islands) {
            const Island* isl = sw.island(IslandId{i});
            if (isl == nullptr) {
                continue;
            }
            const IslandAuraCache& auras = isl->cache.auras;
            if (auras.valid && auras.revision == isl->cache.building_revision) {
                for (const BuildingKey& bk : auras.fire_brigades) {
                    const City* c = isl->city(bk.city.city);
                    if (c == nullptr || bk.list >= c->index.lists.size() ||
                        bk.slot >= c->index.lists[bk.list].slots.size() ||
                        !c->index.lists[bk.list].slots[bk.slot].has_value()) {
                        continue;
                    }
                    process_brigade(*isl, *c, *c->index.lists[bk.list].slots[bk.slot]);
                }
            } else {
                for (const auto& c : isl->cities) {
                    if (!c.has_value()) {
                        continue;
                    }
                    for (const auto& list : c->index.lists) {
                        for (const auto& bslot : list.slots) {
                            if (bslot.has_value()) {
                                process_brigade(*isl, *c, *bslot);
                            }
                        }
                    }
                }
            }
        }
    }

    // Decorative land wildlife is rendered client-side in FigureLayer (viewport-culled & habitat-
    // cached) for zero lockstep sim / state_hash / save overhead in high-player late-game MP.
    if (!upkeep_due) {
        return;
    }

    // Ensure each Whaler (821) has a real ocean-sailing whaling boat (1511).
    // Hunter (805) & Fur Trapper (824) dispatch their own authentic job 0x0d bow hunters in
    // driver.cpp + scheduler.cpp when live huntable wildlife is in reach.
    std::vector<BuildingId> occupied_whalers;
    for (const Slot fi : sw.figures().non_wildlife_slots) {
        const auto& f = sw.figures().list.slots[fi];
        if (!f || f->expiry_stamp || !f->transport.target.valid()) {
            continue;
        }
        if (f->job == kJobWhalerBoat) {
            occupied_whalers.push_back(f->transport.target);
        }
    }
    std::sort(occupied_whalers.begin(), occupied_whalers.end());
    auto process_whaler = [&](const City& c, const Building& b) {
        const BuildingType* bt = tc.types.find(b.type);
        if (bt == nullptr || bt->cls != RuntimeClass::Whaler) {
            return;
        }
        const std::uint32_t wkind =
            (bt->has_prod && !bt->prod.figure_ids.empty() && bt->prod.figure_ids[0] != 0u)
                ? bt->prod.figure_ids[0]
                : 1511u;
        if (std::binary_search(occupied_whalers.begin(), occupied_whalers.end(), b.id)) {
            return;
        }
        SpawnRequest s;
        s.owner = c.owner;
        s.figure_kind = wkind;
        s.job = kJobWhalerBoat;
        s.patrol_target = b.id;
        s.pos = FixedPos{b.x * 256 + 128, b.y * 256 + 128};
        sw.fx.spawns.push_back(s);
    };
    for (std::uint32_t i = 0; i < tc.islands.count(); ++i) {
        const Island* isl = sw.island(IslandId{i});
        if (isl == nullptr) {
            continue;
        }
        const IslandAuraCache& auras = isl->cache.auras;
        if (auras.valid && auras.revision == isl->cache.building_revision) {
            for (const BuildingKey& bk : auras.whalers) {
                const City* c = isl->city(bk.city.city);
                if (c == nullptr || bk.list >= c->index.lists.size() ||
                    bk.slot >= c->index.lists[bk.list].slots.size() ||
                    !c->index.lists[bk.list].slots[bk.slot].has_value()) {
                    continue;
                }
                process_whaler(*c, *c->index.lists[bk.list].slots[bk.slot]);
            }
        } else {
            for (const auto& c : isl->cities) {
                if (!c.has_value()) {
                    continue;
                }
                for (const auto& list : c->index.lists) {
                    for (const auto& bslot : list.slots) {
                        if (bslot.has_value()) {
                            process_whaler(*c, *bslot);
                        }
                    }
                }
            }
        }
    }
}

// --- 3. Defeat check (runs immediately when player_tick dispatches defeat_pending) ---
void enhanced_defeat_pass(void* /*ctx*/, const TickContext& tc, SerialWorld& sw, Player& player) {
    check_player_defeat_now(tc, sw, player);
}

// --- 4. Deterministic In-Sim AI (CFullCompPlayer, CCityCompStadt, Pirates, Free Trader) ---
// Plus deterministic Scout radius-8 mountain ore prospecting & moving-ship radius-14 island discovery.
void enhanced_ai_pass(void* ctx, const TickContext& tc, const SerialWorld& sw,
                      std::vector<Command>& out) {
    // 0. Complete or clean up active timed Shipyard construction orders deterministically.
    for (const ShipyardBuildOrder& ord : sw.shipyard_orders()) {
        const bool gone = (sw.find_building(ord.shipyard) == nullptr);
        if (gone || tc.tick >= ord.start_tick + ord.total_ticks) {
            LegacyRawCmd raw;
            raw.type = kWireFinishShipBuild;
            push_u32(raw.payload, ord.city.island.v);
            push_u32(raw.payload, ord.city.city.v);
            push_u64(raw.payload, ord.shipyard.v);
            out.push_back(Command{ord.owner, raw});
        }
    }
    // 1. Disembarked Scouts (717 / kJobScoutPatrol) automatically discover mountain ores within
    //    radius 8 tiles (flags=7, radius=8). O(scouts) via combat_cells.
    if ((tc.tick % 100u) == 0u && !sw.figures().combat_cells.empty()) {
        std::vector<std::pair<Slot, const Figure*>> scouts;
        for (const auto& [ck, ids] : sw.figures().combat_cells) {
            for (const FigureId fid : ids) {
                const auto sit = sw.figures().by_id.find(fid);
                if (sit == sw.figures().by_id.end()) {
                    continue;
                }
                const Slot sl = sit->second;
                if (sl < sw.figures().list.slots.size() && sw.figures().list.slots[sl].has_value()) {
                    const Figure& f = *sw.figures().list.slots[sl];
                    if (!f.parent.valid() && !f.expiry_stamp.has_value() &&
                        (f.kind == 717u || f.job == kJobScoutPatrol)) {
                        scouts.emplace_back(sl, &f);
                    }
                }
            }
        }
        std::sort(scouts.begin(), scouts.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [sl, fslot] : scouts) {
            const Island* isl = island_containing_pos(tc, sw, fslot->pos);
            if (isl == nullptr || isl->ore_objects.empty()) {
                continue;
            }
            const std::int32_t sx = tile_of_q8(fslot->pos.x);
            const std::int32_t sy = tile_of_q8(fslot->pos.y);
            bool any_new = false;
            for (const OreObject& ore : isl->ore_objects) {
                const std::int32_t dx = ore.x - sx;
                const std::int32_t dy = ore.y - sy;
                if (dx * dx + dy * dy <= 8 * 8) {
                    if (!std::binary_search(ore.discovered.begin(), ore.discovered.end(),
                                            fslot->owner)) {
                        any_new = true;
                        break;
                    }
                }
            }
            if (any_new) {
                out.push_back(Command{fslot->owner,
                                      make_prospect_ore_cmd(
                                          ProspectOrePayload{isl->index, sx, sy})});
            }
        }
    }
    // 2. Ships and disembarked Scouts discover islands within radius 14 tiles
    //    (reveals crop fertilities & cities, never unprospected mountain ores).
    //    O(ships + scouts) via ship_cells + combat_cells.
    if ((tc.tick % 500u) == 0u) {
        std::vector<std::pair<Slot, const Figure*>> discoverers;
        for (const auto& [ck, ids] : sw.figures().ship_cells) {
            for (const FigureId fid : ids) {
                const auto sit = sw.figures().by_id.find(fid);
                if (sit == sw.figures().by_id.end()) {
                    continue;
                }
                const Slot sl = sit->second;
                if (sl < sw.figures().list.slots.size() && sw.figures().list.slots[sl].has_value()) {
                    const Figure& f = *sw.figures().list.slots[sl];
                    if (!f.parent.valid() && !f.expiry_stamp.has_value() && f.nav.has_value()) {
                        discoverers.emplace_back(sl, &f);
                    }
                }
            }
        }
        for (const auto& [ck, ids] : sw.figures().combat_cells) {
            for (const FigureId fid : ids) {
                const auto sit = sw.figures().by_id.find(fid);
                if (sit == sw.figures().by_id.end()) {
                    continue;
                }
                const Slot sl = sit->second;
                if (sl < sw.figures().list.slots.size() && sw.figures().list.slots[sl].has_value()) {
                    const Figure& f = *sw.figures().list.slots[sl];
                    if (!f.parent.valid() && !f.expiry_stamp.has_value() &&
                        (f.kind == 717u || f.job == kJobScoutPatrol)) {
                        discoverers.emplace_back(sl, &f);
                    }
                }
            }
        }
        std::sort(discoverers.begin(), discoverers.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [sl, fslot] : discoverers) {
            const std::int32_t sx = tile_of_q8(fslot->pos.x);
            const std::int32_t sy = tile_of_q8(fslot->pos.y);
            for (std::uint32_t i = 0; i < tc.islands.count(); ++i) {
                const Island* isl = sw.island(IslandId{i});
                if (isl == nullptr) {
                    continue;
                }
                const bool on_island = std::binary_search(
                    isl->players_present.begin(), isl->players_present.end(), fslot->owner);
                bool any_unknown_city = false;
                if (on_island) {
                    for (const auto& c_opt : isl->cities) {
                        if (c_opt && !std::binary_search(c_opt->player_mask.begin(),
                                                         c_opt->player_mask.end(), fslot->owner)) {
                            any_unknown_city = true;
                            break;
                        }
                    }
                    if (!any_unknown_city) {
                        continue;
                    }
                }
                const TileRect r = isl->rect();
                if (r.w == 0u || r.h == 0u) {
                    continue;
                }
                const std::int32_t cx = std::clamp(sx, r.x0, r.x0 + static_cast<std::int32_t>(r.w) - 1);
                const std::int32_t cy = std::clamp(sy, r.y0, r.y0 + static_cast<std::int32_t>(r.h) - 1);
                const std::int32_t dx = sx - cx;
                const std::int32_t dy = sy - cy;
                if (dx * dx + dy * dy <= 14 * 14) {
                    out.push_back(Command{fslot->owner,
                                          make_discover_island_cmd(DiscoverIslandPayload{isl->index})});
                }
            }
        }
    }
    // 3. Automatic Ship-vs-Building coastal bombardment (every 500 ticks = 1.0s) +
    //    close-in bridge for frozen ai_engine.cpp warships stalled between 8..11 tiles.
    if ((tc.tick % 500u) == 0u && !sw.figures().ship_cells.empty()) {
        const std::int64_t range_sq =
            (static_cast<std::int64_t>(kShipCannonRangeTiles) * 256LL) *
            (static_cast<std::int64_t>(kShipCannonRangeTiles) * 256LL);
        std::vector<std::pair<Slot, const Figure*>> live_ships;
        for (const auto& [ck, ids] : sw.figures().ship_cells) {
            for (const FigureId fid : ids) {
                const auto sit = sw.figures().by_id.find(fid);
                if (sit == sw.figures().by_id.end()) {
                    continue;
                }
                const Slot sl = sit->second;
                if (sl < sw.figures().list.slots.size() && sw.figures().list.slots[sl].has_value()) {
                    const Figure& f = *sw.figures().list.slots[sl];
                    if (f.nav.has_value() && !f.parent.valid() && !f.expiry_stamp.has_value() &&
                        (f.state_word & kShipOnStocksState) == 0u) {
                        live_ships.emplace_back(sl, &f);
                    }
                }
            }
        }
        std::sort(live_ships.begin(), live_ships.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [sl, fslot] : live_ships) {
            const std::uint32_t mounted =
                std::min(fslot->cargo_88, ship_max_cannons(tc.types, fslot->kind));
            if (mounted == 0u) {
                continue;
            }
            // If an AI/pirate warship is idle at 8..11 tiles from a war-enemy ship, close into 8t!
            const Player* spl = sw.players().find(fslot->owner);
            const bool is_ai_ship =
                spl != nullptr && (spl->kind != 8u || (spl->flags_a0 & 0x80000000u) != 0u);
            if (is_ai_ship && !fslot->freight.has_value()) {
                const std::int64_t hi_sq = (11LL * 256LL) * (11LL * 256LL);
                const std::int64_t stop_sq = (6LL * 256LL) * (6LL * 256LL);
                for_each_nearby_ship(sw.figures(), fslot->pos, [&](const Figure& tship) {
                    if (tship.id == fslot->id) {
                        return true;
                    }
                    if (!players_at_war(sw.players(), fslot->owner, tship.owner)) {
                        return true;
                    }
                    const std::int64_t dx =
                        static_cast<std::int64_t>(tship.pos.x) - fslot->pos.x;
                    const std::int64_t dy =
                        static_cast<std::int64_t>(tship.pos.y) - fslot->pos.y;
                    const std::int64_t d2 = dx * dx + dy * dy;
                    if (fslot->nav->order.has_value()) {
                        if (d2 <= stop_sq) {
                            const std::int64_t odx =
                                static_cast<std::int64_t>(fslot->nav->order->target_x_q8) -
                                tship.pos.x;
                            const std::int64_t ody =
                                static_cast<std::int64_t>(fslot->nav->order->target_y_q8) -
                                tship.pos.y;
                            if (odx * odx + ody * ody <= stop_sq) {
                                out.push_back(Command{fslot->owner, StopCmd{fslot->id}});
                                return false;
                            }
                        }
                        return true;
                    }
                    if (d2 > range_sq && d2 <= hi_sq) {
                        out.push_back(Command{
                            fslot->owner,
                            make_attack_move_cmd(AttackMovePayload{
                                fslot->id, tile_of_q8(tship.pos.x), tile_of_q8(tship.pos.y), 0u})});
                        return false;
                    }
                    return true;
                });
            }
            // Scan hostile coastal buildings within 8 tiles; bombard closest target with clear LOS!
            const std::int32_t sx = tile_of_q8(fslot->pos.x);
            const std::int32_t sy = tile_of_q8(fslot->pos.y);
            const Building* best_b = nullptr;
            bool best_is_tower = false;
            std::int64_t best_d2 = range_sq + 1LL;
            for (std::uint32_t i = 0; i < tc.islands.count(); ++i) {
                const Island* isl = sw.island(IslandId{i});
                if (isl == nullptr) {
                    continue;
                }
                const TileRect ir = isl->rect();
                if (sx < ir.x0 - 10 || sx > ir.x0 + static_cast<std::int32_t>(ir.w) + 10 ||
                    sy < ir.y0 - 10 || sy > ir.y0 + static_cast<std::int32_t>(ir.h) + 10) {
                    continue;
                }
                for (const auto& city : isl->cities) {
                    if (!city.has_value() ||
                        !players_at_war(sw.players(), fslot->owner, city->owner)) {
                        continue;
                    }
                    for (const auto& list : city->index.lists) {
                        for (const auto& bs : list.slots) {
                            if (!bs.has_value() || std::abs(bs->x - sx) > 11 ||
                                std::abs(bs->y - sy) > 11) {
                                continue;
                            }
                            const BuildingType* bt = tc.types.find(bs->type);
                            if (bt == nullptr || (bt->flags_word & kRoadFlag) != 0u ||
                                bt->max_hp == 0u) {
                                continue;
                            }
                            const auto [fw, fh] = footprint(*bt, bs->rotation);
                            const FixedPos bpos{bs->x * 256 + static_cast<std::int32_t>(fw) * 128,
                                                bs->y * 256 + static_cast<std::int32_t>(fh) * 128};
                            const std::int64_t bdx =
                                static_cast<std::int64_t>(bpos.x) - fslot->pos.x;
                            const std::int64_t bdy =
                                static_cast<std::int64_t>(bpos.y) - fslot->pos.y;
                            const std::int64_t bd2 = bdx * bdx + bdy * bdy;
                            if (bd2 > range_sq) {
                                continue;
                            }
                            const bool is_tw = is_defensive_tower_type(*bt);
                            if (best_b != nullptr && (best_is_tower && !is_tw)) {
                                continue;
                            }
                            if (best_b != nullptr && (best_is_tower == is_tw) && bd2 >= best_d2) {
                                continue;
                            }
                            const std::int32_t bh =
                                terrain_height_at_tile(*isl, bs->x, bs->y) +
                                static_cast<std::int32_t>(building_object_height_q4(*bt) / 2u);
                            if (!check_cannon_los_sw(tc, sw, fslot->pos, kShipDeckHeight, bpos, bh,
                                                     kShipCannonArcPeak, bs->id,
                                                     TileXY{INT32_MIN, INT32_MIN})
                                     .clear) {
                                continue;
                            }
                            best_b = &*bs;
                            best_is_tower = is_tw;
                            best_d2 = bd2;
                        }
                    }
                }
            }
            if (best_b != nullptr) {
                // Target the footprint tile closest to the ship (not top-left corner) so 5x4
                // Kontors & Shipyards within 8 tiles of their center never fail kWireAttackMove!
                std::int32_t hit_tx = best_b->x;
                std::int32_t hit_ty = best_b->y;
                if (const BuildingType* bbt = tc.types.find(best_b->type); bbt != nullptr) {
                    const auto [bfw, bfh] = footprint(*bbt, best_b->rotation);
                    const std::int32_t sx_t = tile_of_q8(fslot->pos.x);
                    const std::int32_t sy_t = tile_of_q8(fslot->pos.y);
                    hit_tx = std::clamp(sx_t, best_b->x,
                                        best_b->x + std::max<std::int32_t>(1, static_cast<std::int32_t>(bfw)) - 1);
                    hit_ty = std::clamp(sy_t, best_b->y,
                                        best_b->y + std::max<std::int32_t>(1, static_cast<std::int32_t>(bfh)) - 1);
                }
                out.push_back(Command{fslot->owner,
                                      make_attack_move_cmd(
                                          AttackMovePayload{fslot->id, hit_tx, hit_ty, 2u})});
            }
        }
    }
    auto* sink = static_cast<AiTraceSink*>(ctx);
    ai_detail::run_ai_pass(sink, tc, sw, out);
}

} // namespace

bool hunt_walkable(const Island& isl, const TypeRegistry& types, const SimConfig& cfg,
                   std::int32_t x, std::int32_t y) {
    return tile_walkable_land(isl, types, cfg, x, y, false, false);
}

bool ai_subsidy_eligible(const Player& player, bool ai_improved, bool ai_subsidy) {
    if (ai_improved && (!ai_detail::kAiSubsidyInImprovedMode || !ai_subsidy)) {
        return false;
    }
    return (player.kind == 12u || player.kind == 13u) && !player.free_build;
}

std::int64_t ai_subsidy_for_gold(std::int64_t money) {
    for (const auto& step : ai_detail::kAiSubsidySteps) {
        if (money < step.below) {
            return step.amount;
        }
    }
    return 0;
}

std::int64_t ai_subsidy_amount(const Player& player, bool ai_improved, bool ai_subsidy) {
    return ai_subsidy_eligible(player, ai_improved, ai_subsidy) ? ai_subsidy_for_gold(player.money)
                                                                : 0;
}

struct EnhancedCommands {
    static Reject spawn_ship_at_harbor(World& w, const Island& isl, PlayerId owner,
                                       std::uint32_t ship_kind, const FigureType& ft,
                                       std::size_t hold_slots, std::uint32_t init_cannons,
                                       const Building* harbor, bool on_stocks = false) {
        const TileRect r = isl.rect();
        std::int32_t sx = std::max<std::int32_t>(4, r.x0 - 4);
        std::int32_t sy = r.y0 + static_cast<std::int32_t>(r.h / 2);
        if (harbor != nullptr) {
            const WorldTileSource nav_wts(
                w, ship_route_terrain_options(w.rules_.forestry_claim_hygiene));
            auto tile_is_deep_water = [&](std::int32_t wx, std::int32_t wy) -> bool {
                if (wx < 2 || wy < 2 ||
                    wx + 2 >= static_cast<std::int32_t>(w.settings_.world_width) ||
                    wy + 2 >= static_cast<std::int32_t>(w.settings_.world_height)) {
                    return false;
                }
                if (!nav_wts.tile_is_water(wx, wy)) {
                    return false;
                }
                const Island* oi = w.island_at(wx, wy);
                if (oi == nullptr) {
                    return true;
                }
                const auto og = VertexGrid::of(*oi);
                if (og.ok()) {
                    for (int oy = 0; oy <= 1; ++oy) {
                        for (int ox = 0; ox <= 1; ++ox) {
                            if (og.at(wx + ox, wy + oy).value_or(0u) != 0u) {
                                return false;
                            }
                        }
                    }
                    return true;
                }
                const Slot ti = oi->tile_index(wx, wy);
                return ti == kNoSlot || !oi->terrain || oi->terrain->height[ti] == 0u;
            };
            auto near_existing_ship = [&](std::int32_t wx, std::int32_t wy, int min_sep) -> bool {
                for (const Slot si : w.figures_.non_wildlife_slots) {
                    const auto& sl = w.figures_.list.slots[si];
                    if (!sl.has_value() || sl->expiry_stamp.has_value() || sl->parent.valid() ||
                        !sl->nav.has_value()) {
                        continue;
                    }
                    const std::int32_t fx = sl->pos.x >> 8;
                    const std::int32_t fy = sl->pos.y >> 8;
                    if (std::max(std::abs(fx - wx), std::abs(fy - wy)) <= min_sep) {
                        return true;
                    }
                }
                return false;
            };
            auto reaches_open_ocean = [&](std::int32_t ox, std::int32_t oy) -> bool {
                static constexpr int kBx4[4] = {1, 0, -1, 0};
                static constexpr int kBy4[4] = {0, 1, 0, -1};
                std::vector<std::pair<std::int32_t, std::int32_t>> q;
                q.reserve(256);
                q.push_back({ox, oy});
                for (std::size_t head = 0; head < q.size() && q.size() < 256; ++head) {
                    const auto [qx, qy] = q[head];
                    if (w.island_at(qx, qy) == nullptr) {
                        return true;
                    }
                    for (int d = 0; d < 4; ++d) {
                        const std::int32_t nx = qx + kBx4[d];
                        const std::int32_t ny = qy + kBy4[d];
                        if (!nav_wts.tile_is_water(nx, ny)) {
                            continue;
                        }
                        bool seen = false;
                        for (const auto& v : q) {
                            if (v.first == nx && v.second == ny) {
                                seen = true;
                                break;
                            }
                        }
                        if (!seen) {
                            q.push_back({nx, ny});
                        }
                    }
                }
                return false;
            };
            const std::int32_t hx0 = harbor->x;
            const std::int32_t hy0 = harbor->y;
            std::int32_t hx1 = harbor->x + 1;
            std::int32_t hy1 = harbor->y + 1;
            if (const BuildingType* hbt = w.types_->find(harbor->type); hbt != nullptr) {
                const auto [hfw, hfh] = footprint(*hbt, harbor->rotation);
                hx1 = harbor->x + static_cast<std::int32_t>(std::max(1u, hfw));
                hy1 = harbor->y + static_cast<std::int32_t>(std::max(1u, hfh));
            }
            bool found_water = false;
            for (int pass = 0; pass < 3 && !found_water; ++pass) {
                const int margin = (pass == 0) ? 1 : 0;
                const int min_sep = (pass == 0) ? 3 : (pass == 1 ? 2 : 0);
                const int max_dist = (pass == 0) ? 14 : 18;
                // Measure Chebyshev distance from the harbor footprint box (not its centre!) so
                // large shipyards/Kontors always launch ships cleanly >= 2 tiles offshore.
                for (int d_fp = 2; d_fp <= max_dist && !found_water; ++d_fp) {
                    const std::int32_t y_lo = hy0 - d_fp;
                    const std::int32_t y_hi = (hy1 - 1) + d_fp;
                    const std::int32_t x_lo = hx0 - d_fp;
                    const std::int32_t x_hi = (hx1 - 1) + d_fp;
                    for (std::int32_t cy = y_lo; cy <= y_hi && !found_water; ++cy) {
                        for (std::int32_t cx = x_lo; cx <= x_hi && !found_water; ++cx) {
                            const std::int32_t dx_box =
                                cx < hx0 ? (hx0 - cx) : (cx >= hx1 ? (cx - (hx1 - 1)) : 0);
                            const std::int32_t dy_box =
                                cy < hy0 ? (hy0 - cy) : (cy >= hy1 ? (cy - (hy1 - 1)) : 0);
                            if (std::max(dx_box, dy_box) != d_fp) {
                                continue;
                            }
                            if (near_existing_ship(cx, cy, min_sep)) {
                                continue;
                            }
                            bool clear = true;
                            for (int my = -margin; my <= margin && clear; ++my) {
                                for (int mx = -margin; mx <= margin && clear; ++mx) {
                                    if (!tile_is_deep_water(cx + mx, cy + my)) {
                                        clear = false;
                                    }
                                }
                            }
                            if (clear && (pass == 2 || reaches_open_ocean(cx, cy))) {
                                sx = cx;
                                sy = cy;
                                found_water = true;
                            }
                        }
                    }
                }
            }
        }
        Figure fig;
        fig.id = FigureId{w.ids_.next_figure++};
        fig.kind = ship_kind;
        fig.owner = owner;
        fig.pos = FixedPos{sx * 256 + 128, sy * 256 + 128};
        fig.born = static_cast<std::uint32_t>(w.clock_.tick());
        fig.stamp = static_cast<std::uint16_t>(w.clock_.tick());
        fig.holds.resize(hold_slots);
        fig.cargo_88 = init_cannons;
        if (on_stocks) {
            // On the stocks until its build time has passed (enhanced_figure_tick launches it).
            fig.state_word = kShipOnStocksState;
            if (harbor != nullptr) {
                fig.transport.target = harbor->id;
            }
        }
        NavMotion nm = make_nav_motion(fig.pos, static_cast<std::uint16_t>(w.clock_.tick()));
        const std::uint32_t base_hp = ft.nav->max_hp > 0 ? ft.nav->max_hp : 100u;
        nm.health = base_hp;
        fig.nav = std::move(nm);
        if (add_figure(w.figures_, std::move(fig), w.config_, w.rules_) == kNoSlot) {
            return Reject::BadValue;
        }
        SimEvent ev;
        ev.kind = SimEventKind::Notice;
        ev.tick = w.clock_.tick();
        ev.player = owner;
        ev.code = 0x5110u; // "A new ship sails under your flag."
        w.host_events_.push(ev);
        return Reject::None;
    }

    static ApplyResult apply(World& w, const Command& cmd, const LegacyRawCmd& raw) {
        ApplyResult res;
        const auto bytes = std::span<const std::uint8_t>(raw.payload);

        if (raw.type == kWireDiplomacy) {
            if (bytes.size() != 9) {
                res.status = Reject::BadValue;
                return res;
            }
            const PlayerId target{formats::u32_le(bytes, 0)};
            const auto kind = static_cast<DiplomacyKind>(bytes[4]);
            const std::uint32_t gold = formats::u32_le(bytes, 5);
            if (target == cmd.issuer) {
                res.status = Reject::BadValue;
                return res;
            }
            Player* a = w.players_.find(cmd.issuer);
            Player* b = w.players_.find(target);
            if (a == nullptr || b == nullptr) {
                res.status = Reject::UnknownIssuer;
                return res;
            }
            if (a->state != PlayerState::Alive || b->state != PlayerState::Alive) {
                res.status = Reject::Unsupported;
                return res;
            }
            Relation& ra = find_or_insert_relation(*a, target);
            Relation& rb = find_or_insert_relation(*b, cmd.issuer);
            // Initialize attitude defaults in credit low byte if unset.
            const std::uint8_t att_a = read_rel_attitude(&ra, a->kind, b->kind);
            const std::uint8_t att_b = read_rel_attitude(&rb, b->kind, a->kind);
            write_rel_attitude(ra, att_a);
            write_rel_attitude(rb, att_b);

            auto push_notice = [&](PlayerId who, std::uint32_t code) {
                SimEvent ev;
                ev.kind = SimEventKind::Notice;
                ev.tick = w.clock().tick();
                ev.player = who;
                ev.code = code;
                ev.order_id = (who == cmd.issuer ? target.v : cmd.issuer.v);
                w.host_events_.push(ev);
            };
            const bool a_is_human = (a->kind == 8u || a->kind == 11u);
            const bool b_is_human = (b->kind == 8u || b->kind == 11u);
            const bool b_is_ai = (b->kind == 12u || b->kind == 13u);
            auto count_warships = [&](PlayerId pid) -> std::uint32_t {
                std::uint32_t n = 0;
                for (const auto& sl : w.figures_.list.slots) {
                    if (sl.has_value() && !sl->expiry_stamp.has_value() && sl->nav.has_value() &&
                        sl->owner == pid &&
                        (sl->kind == 1501u || sl->kind == 1504u || sl->kind == 1506u ||
                         sl->kind == 1507u || sl->kind == 1508u)) {
                        ++n;
                    }
                }
                return n;
            };
            const bool currently_at_war = players_at_war(w.players_, cmd.issuer, target);

            switch (kind) {
            case DiplomacyKind::DeclareWar:
                ra.war = 1;
                ra.trade = 0;
                ra.milit = 0;
                rb.war = 1;
                rb.trade = 0;
                rb.milit = 0;
                clear_rel_offer_bits(ra, 0x07u);
                clear_rel_offer_bits(rb, 0x07u);
                write_rel_attitude(ra, static_cast<std::int32_t>(att_a) - 25);
                write_rel_attitude(rb, static_cast<std::int32_t>(att_b) - 30);
                push_notice(cmd.issuer, 0xD101u);
                push_notice(target, 0xD101u);
                break;

            case DiplomacyKind::ProposePeace: {
                if (gold > 0u && a->money < static_cast<std::int64_t>(gold)) {
                    res.status = Reject::CannotAfford;
                    return res;
                }
                if (!currently_at_war) {
                    ra.war = 0;
                    rb.war = 0;
                    clear_rel_offer_bits(ra, kDiplomacyOfferPeace);
                    clear_rel_offer_bits(rb, kDiplomacyOfferPeace);
                    break;
                }
                const bool b_already_offered = (read_rel_offers(&rb) & kDiplomacyOfferPeace) != 0u;
                bool accept_now = false;
                if (b_already_offered) {
                    accept_now = true;
                } else if (b_is_human || (b_is_ai && w.extensions_.ai_rules.mode != 0u)) {
                    // Queue pending offer for human targets or improved-mode AI (Phase E.2).
                    set_rel_offer_bits(ra, kDiplomacyOfferPeace);
                    push_notice(target, 0xD112u);
                    if (a_is_human) {
                        push_notice(cmd.issuer, 0xD115u);
                    }
                    break;
                } else if (b->kind == 15u) {
                    // Pirates accept peace (with optional tribute strengthening standing).
                    accept_now = true;
                } else if (b->kind == 14u || b->kind == 16u) {
                    accept_now = (att_b >= 25u || gold >= 500u);
                } else if (b_is_ai) {
                    const std::uint32_t b_ships = count_warships(target);
                    const std::uint32_t a_ships = count_warships(cmd.issuer);
                    accept_now = (att_b >= 35u) || (b_ships == 0u) || (b_ships < a_ships) ||
                                 (b->money < 1500) || (gold >= 1000u);
                } else {
                    accept_now = true;
                }
                if (!accept_now) {
                    push_notice(cmd.issuer, 0xD120u);
                    break;
                }
                if (gold > 0u) {
                    a->money = add_money_saturating(a->money, -static_cast<std::int64_t>(gold));
                    b->money = add_money_saturating(b->money, static_cast<std::int64_t>(gold));
                }
                ra.war = 0;
                rb.war = 0;
                clear_rel_offer_bits(ra, kDiplomacyOfferPeace);
                clear_rel_offer_bits(rb, kDiplomacyOfferPeace);
                clear_rel_war_losses(ra);
                clear_rel_war_losses(rb);
                const std::int32_t bonus = 15 + static_cast<std::int32_t>(std::min<std::uint32_t>(gold / 100u, 15u));
                write_rel_attitude(rb, std::max<std::int32_t>(40, static_cast<std::int32_t>(att_b) + bonus));
                write_rel_attitude(ra, std::max<std::int32_t>(40, static_cast<std::int32_t>(att_a) + 10));
                push_notice(cmd.issuer, 0xD102u);
                push_notice(target, 0xD102u);
                break;
            }

            case DiplomacyKind::TradeAgreement: {
                if (b->kind == 15u || a->kind == 15u) {
                    res.status = Reject::Unsupported;
                    return res; // Pirates do not sign Trade Agreements
                }
                if (currently_at_war) {
                    push_notice(cmd.issuer, 0xD120u);
                    break; // Must make peace before signing a Trade Agreement
                }
                if (ra.trade != 0u && rb.trade != 0u) {
                    break;
                }
                const bool b_already_offered = (read_rel_offers(&rb) & kDiplomacyOfferTrade) != 0u;
                bool accept_now = false;
                if (b_already_offered) {
                    accept_now = true;
                } else if (b_is_human || (b_is_ai && w.extensions_.ai_rules.mode != 0u)) {
                    set_rel_offer_bits(ra, kDiplomacyOfferTrade);
                    push_notice(target, 0xD113u);
                    if (a_is_human) {
                        push_notice(cmd.issuer, 0xD115u);
                    }
                    break;
                } else if (b->kind == 14u || b->kind == 16u) {
                    accept_now = true;
                } else if (b_is_ai) {
                    accept_now = (att_b >= 40u);
                } else {
                    accept_now = true;
                }
                if (!accept_now) {
                    push_notice(cmd.issuer, 0xD120u);
                    break;
                }
                ra.war = 0;
                ra.trade = 1;
                rb.war = 0;
                rb.trade = 1;
                clear_rel_offer_bits(ra, kDiplomacyOfferTrade);
                clear_rel_offer_bits(rb, kDiplomacyOfferTrade);
                write_rel_attitude(rb, static_cast<std::int32_t>(att_b) + 8);
                write_rel_attitude(ra, static_cast<std::int32_t>(att_a) + 8);
                push_notice(cmd.issuer, 0xD103u);
                push_notice(target, 0xD103u);
                break;
            }

            case DiplomacyKind::Alliance: {
                // Authentic Anno 1503: only competing human/AI governors form military alliances.
                if (!is_human_or_ai_kind(a->kind) || !is_human_or_ai_kind(b->kind)) {
                    res.status = Reject::Unsupported;
                    return res;
                }
                if (currently_at_war) {
                    push_notice(cmd.issuer, 0xD120u);
                    break;
                }
                if (ra.milit != 0u && rb.milit != 0u) {
                    break;
                }
                const bool b_already_offered =
                    (read_rel_offers(&rb) & kDiplomacyOfferAlliance) != 0u;
                bool accept_now = false;
                if (b_already_offered) {
                    accept_now = true;
                } else if (b_is_human || (b_is_ai && w.extensions_.ai_rules.mode != 0u)) {
                    set_rel_offer_bits(ra, kDiplomacyOfferAlliance);
                    push_notice(target, 0xD114u);
                    if (a_is_human) {
                        push_notice(cmd.issuer, 0xD115u);
                    }
                    break;
                } else if (b_is_ai) {
                    // AI requires an active Trade Agreement and strong standing (>= 70) for Alliance.
                    accept_now = (ra.trade != 0u || rb.trade != 0u) && (att_b >= 70u);
                } else {
                    accept_now = true;
                }
                if (!accept_now) {
                    push_notice(cmd.issuer, 0xD120u);
                    break;
                }
                ra.war = 0;
                ra.trade = 1;
                ra.milit = 1;
                rb.war = 0;
                rb.trade = 1;
                rb.milit = 1;
                clear_rel_offer_bits(ra, kDiplomacyOfferTrade | kDiplomacyOfferAlliance);
                clear_rel_offer_bits(rb, kDiplomacyOfferTrade | kDiplomacyOfferAlliance);
                write_rel_attitude(rb, static_cast<std::int32_t>(att_b) + 12);
                write_rel_attitude(ra, static_cast<std::int32_t>(att_a) + 12);
                push_notice(cmd.issuer, 0xD104u);
                push_notice(target, 0xD104u);
                break;
            }

            case DiplomacyKind::SendTribute: {
                if (gold == 0 || a->money < static_cast<std::int64_t>(gold)) {
                    res.status = Reject::CannotAfford;
                    return res;
                }
                a->money = add_money_saturating(a->money, -static_cast<std::int64_t>(gold));
                b->money = add_money_saturating(b->money, static_cast<std::int64_t>(gold));
                const std::int32_t gain =
                    static_cast<std::int32_t>(std::clamp<std::uint32_t>(gold / 40u, 1u, 25u));
                write_rel_attitude(rb, static_cast<std::int32_t>(att_b) + gain);
                push_notice(cmd.issuer, 0xD105u);
                push_notice(target, 0xD105u);
                break;
            }

            case DiplomacyKind::PayTribute: {
                const auto* owed = w.extensions_.mission.owed(cmd.issuer, target);
                if (owed == nullptr) {
                    res.status = Reject::BadValue;
                    return res;
                }
                auto due = *owed;
                // The goods may lie in several of the player's cities.
                const auto each_city = [&](auto&& visit) {
                    for (auto& island : w.islands_) {
                        if (!island) continue;
                        for (auto& city : island->cities) {
                            if (city && city->owner == cmd.issuer) visit(*city);
                        }
                    }
                };
                if (due.goods_a != 0u && due.goods_a == due.goods_b) {
                    due.tons_a += due.tons_b;
                    due.tons_b = 0;
                }
                const std::pair<GoodsId, std::uint32_t> goods[]{{due.goods_a, due.tons_a},
                                                                {due.goods_b, due.tons_b}};
                bool enough = a->money >= static_cast<std::int64_t>(due.gold);
                for (const auto& [good, tons] : goods) {
                    std::uint64_t have = 0;
                    each_city([&](const City& city) {
                        if (good < city.stock.stock.size()) have += city.stock.stock[good];
                    });
                    enough = enough && have >= std::uint64_t{tons} * 256u;
                }
                if (!enough) {
                    res.status = Reject::CannotAfford;
                    return res;
                }
                a->money = add_money_saturating(a->money, -static_cast<std::int64_t>(due.gold));
                b->money = add_money_saturating(b->money, static_cast<std::int64_t>(due.gold));
                for (const auto& [good, tons] : goods) {
                    std::uint32_t left = tons * 256u;
                    each_city([&](City& city) {
                        if (left == 0u || good >= city.stock.stock.size()) return;
                        const auto part =
                            static_cast<std::uint32_t>(std::min<std::uint64_t>(left, city.stock.stock[good]));
                        city.stock.stock[good] -= part;
                        left -= part;
                    });
                }
                due = *owed;
                due.paid = 1u;
                w.extensions_.mission.demand(due);
                write_rel_attitude(rb, static_cast<std::int32_t>(att_b) + 25);
                push_notice(cmd.issuer, 0xD108u);
                push_notice(target, 0xD108u);
                break;
            }

            case DiplomacyKind::CancelTreaty: {
                if (ra.milit != 0u || rb.milit != 0u) {
                    ra.milit = 0;
                    rb.milit = 0;
                    write_rel_attitude(rb, static_cast<std::int32_t>(att_b) - 10);
                    push_notice(cmd.issuer, 0xD106u);
                    push_notice(target, 0xD106u);
                } else if (ra.trade != 0u || rb.trade != 0u) {
                    ra.trade = 0;
                    rb.trade = 0;
                    write_rel_attitude(rb, static_cast<std::int32_t>(att_b) - 10);
                    push_notice(cmd.issuer, 0xD106u);
                    push_notice(target, 0xD106u);
                } else {
                    // Withdraw any pending outgoing offers cleanly.
                    clear_rel_offer_bits(ra, 0x07u);
                }
                break;
            }

            case DiplomacyKind::DeclineOffer: {
                clear_rel_offer_bits(rb, 0x07u);
                clear_rel_offer_bits(ra, 0x07u);
                push_notice(target, 0xD107u);
                break;
            }

            default:
                res.status = Reject::BadValue;
                return res;
            }
            return res;
        }

        if (raw.type == kWireAiState) {
            ReadArchive a(bytes);
            AiPlayerState next;
            ai_player_fields(a, next);
            if (a.failed() || a.remaining() != 0 || !validate_ai_player_state(next).empty() ||
                next.player != cmd.issuer.v) {
                res.status = Reject::BadValue;
                return res;
            }
            if (w.players_.find(cmd.issuer) == nullptr) {
                res.status = Reject::UnknownIssuer;
                return res;
            }
            auto& table = w.extensions_.ai_state.players;
            auto at = std::lower_bound(
                table.begin(), table.end(), next.player,
                [](const AiPlayerState& p, std::uint32_t player) { return p.player < player; });
            AiPlayerState fresh;
            fresh.player = next.player;
            if (next == fresh) {
                if (at != table.end() && at->player == next.player) {
                    table.erase(at);
                }
            } else if (at != table.end() && at->player == next.player) {
                *at = std::move(next);
            } else {
                table.insert(at, std::move(next));
            }
            return res;
        }

        if (raw.type == kWireSetAiTakeover) {
            if (bytes.size() != 5) {
                res.status = Reject::BadValue;
                return res;
            }
            const PlayerId target{formats::u32_le(bytes, 0)};
            const std::uint8_t mode = bytes[4];
            // Only the target player itself or the configured host player (with fallback to slot 1
            // only when host_player has no player slot, e.g. generated Endless worlds) may toggle
            // AI takeover, and only for human/AI player slots (never Natives/Pirates/Free Trader).
            const bool host_authorized =
                (cmd.issuer == w.config_.host_player) ||
                (w.players_.find(w.config_.host_player) == nullptr && cmd.issuer == PlayerId{1});
            if (cmd.issuer != target && !host_authorized) {
                res.status = Reject::NotCityOwner;
                return res;
            }
            Player* p = w.players_.find(target);
            if (p == nullptr) {
                res.status = Reject::UnknownIssuer;
                return res;
            }
            if (!is_human_or_ai_kind(p->kind)) {
                res.status = Reject::Unsupported;
                return res;
            }
            if (mode == 3u) {
                // MP deterministic host migration: advance authoritative host_player slot.
                if (!w.config_.multiplayer) {
                    res.status = Reject::Unsupported;
                    return res;
                }
                w.config_.host_player = target;
            } else if (mode == 2u) {
                // JIP ActivateHuman: convert Open/AI slot (kind 12/13) into human (kind 8).
                p->kind = 8u;
                p->flags_a0 &= ~0x80000000u;
            } else if (mode != 0u) {
                p->flags_a0 |= 0x80000000u;
            } else {
                p->flags_a0 &= ~0x80000000u;
            }
            return res;
        }

        if (raw.type == kWireBuildShip) {
            if (bytes.size() != 12) {
                res.status = Reject::BadValue;
                return res;
            }
            const CityRef cref{IslandId{formats::u32_le(bytes, 0)},
                               CityNo{formats::u32_le(bytes, 4)}};
            const std::uint32_t ship_kind = formats::u32_le(bytes, 8);
            if (ship_kind == kGolondrinaKind && !w.allow_golondrina()) {
                res.status = Reject::Unsupported;
                return res;
            }
            if (!cref.island.valid() || cref.island.v >= w.islands_.size() ||
                !w.islands_[cref.island.v].has_value()) {
                res.status = Reject::UnknownIsland;
                return res;
            }
            Island& isl = *w.islands_[cref.island.v];
            City* city = isl.city(cref.city);
            if (city == nullptr) {
                res.status = Reject::UnknownCity;
                return res;
            }
            Player* pl = w.players_.find(cmd.issuer);
            if (pl == nullptr) {
                res.status = Reject::UnknownIssuer;
                return res;
            }
            const auto* ft = w.types_->find_figure_type(ship_kind);
            if (ft == nullptr || !ft->nav.has_value()) {
                res.status = Reject::UnknownType;
                return res;
            }
            // Venetian Free Trader (kind 16, CHandelCompPlayer): scenarios may start with 0 ships;
            // allow spawning up to 2 ready-to-sail trading vessels offshore of a harbor anchor.
            if (pl->kind == 16u) {
                std::uint32_t ven_ships = 0u;
                for (const auto& sl : w.figures_.list.slots) {
                    if (sl.has_value() && !sl->expiry_stamp.has_value() && !sl->parent.valid() &&
                        sl->nav.has_value() && sl->owner == cmd.issuer) {
                        ++ven_ships;
                    }
                }
                if (ven_ships >= 2u) {
                    res.status = Reject::Occupied;
                    return res;
                }
                const Building* harbor = nullptr;
                for (const auto& list : city->index.lists) {
                    for (const auto& bs : list.slots) {
                        if (bs.has_value() &&
                            (bs->type.v == 1302u || bs->type.v == 1304u || bs->type.v == 1306u)) {
                            harbor = &*bs;
                            break;
                        }
                    }
                    if (harbor != nullptr) {
                        break;
                    }
                }
                const std::size_t hold_slots =
                    (ft->nav->hold_count_a > 0u) ? static_cast<std::size_t>(ft->nav->hold_count_a)
                                                 : 4u;
                const std::uint32_t init_cannons =
                    std::min<std::uint32_t>(2u, ship_max_cannons(*w.types_, ship_kind));
                res.status = spawn_ship_at_harbor(w, isl, cmd.issuer, ship_kind, *ft, hold_slots,
                                                  init_cannons, harbor, /*on_stocks=*/false);
                return res;
            }
            if (city->owner != cmd.issuer) {
                res.status = Reject::NotCityOwner;
                return res;
            }
            // Authentic Anno 1503 ship classes (verified directly against FigurenHeader.dat):
            // 1502 Small Trader (4h, 2u, 0c), 1505 Med Trader (6h, 2u, 4c), 1503 Large Trader (8h, 3u, 6c),
            // 1504 Small Warship (2h, 6u, 6c), 1506 Med Warship (3h, 8u, 8c), 1501 Large Warship (4h, 12u, 12c).
            const ShipBuildSpec spec = ship_build_spec(ship_kind);
            const bool free_mode = pl->free_build || w.rules_.free_build_cheat;
            const bool is_human = (pl->kind == 8u && (pl->flags_a0 & 0x80000000u) == 0u);
            if (!spec.player_buildable && !free_mode) {
                res.status = Reject::Unsupported;
                return res;
            }
            bool has_small_sy = false;
            bool has_large_sy = false;
            std::uint32_t berths = 0u;
            for (const auto& list : city->index.lists) {
                for (const auto& bs : list.slots) {
                    if (!bs.has_value()) {
                        continue;
                    }
                    if (bs->type.v == kTypeSmallShipyard) {
                        has_small_sy = true;
                        ++berths;
                    } else if (bs->type.v == kTypeLargeShipyard) {
                        has_large_sy = true;
                        ++berths;
                    }
                }
            }
            if (is_human && !free_mode) {
                // Authentic HE Shipyard tier & Maritime Research gates for human players.
                if (spec.needs_large_shipyard ? !has_large_sy : (!has_small_sy && !has_large_sy)) {
                    res.status = Reject::NoBuildingAtTile;
                    return res;
                }
                if (spec.req_research != 0u && !pl->research.researched(spec.req_research)) {
                    res.status = Reject::NotResearched;
                    return res;
                }
            }
            // A shipyard builds one ship at a time per city: count only on-stocks ships belonging
            // to this city (via transport.target or fallback proximity for legacy saves).
            auto ship_belongs_to_city = [&](const Figure& sh) -> bool {
                if (sh.transport.target.valid()) {
                    return isl.find_building(sh.transport.target) != nullptr &&
                           isl.cache.by_id.at(sh.transport.target).city == cref;
                }
                const std::int32_t sx = tile_of_q8(sh.pos.x);
                const std::int32_t sy = tile_of_q8(sh.pos.y);
                for (const auto& list : city->index.lists) {
                    for (const auto& bs : list.slots) {
                        if (!bs.has_value()) continue;
                        if (bs->type.v == kTypeSmallShipyard || bs->type.v == kTypeLargeShipyard ||
                            bs->type.v == 1302u || bs->type.v == 1304u || bs->type.v == 1306u) {
                            const std::int32_t dx = bs->x - sx;
                            const std::int32_t dy = bs->y - sy;
                            if (dx * dx + dy * dy <= 24 * 24) {
                                return true;
                            }
                        }
                    }
                }
                return false;
            };
            std::uint32_t on_stocks = 0u;
            for (const auto& sl : w.figures_.list.slots) {
                if (sl.has_value() && sl->owner == cmd.issuer && sl->nav.has_value() &&
                    !sl->expiry_stamp.has_value() && (sl->state_word & kShipOnStocksState) != 0u &&
                    ship_belongs_to_city(*sl)) {
                    ++on_stocks;
                }
            }
            for (const auto& ord : w.shipyard_orders_) {
                if (ord.owner == cmd.issuer && ord.city == cref) {
                    ++on_stocks;
                }
            }
            if (on_stocks >= std::max(berths, 1u)) {
                res.status = Reject::Occupied;
                return res;
            }
            // Preserve frozen ai_engine.cpp compatibility for AI players (AI checks slightly lower
            // gold/wood on 1501 and has no ropes or post-build kWireShipCannons routine).
            std::int64_t ship_gold = spec.gold;
            std::uint32_t ship_wood = spec.wood_t * kTon;
            std::uint32_t ship_cloth = spec.cloth_t * kTon;
            const auto trader = [](std::uint32_t kind) {
                return kind == 1502u || kind == 1503u || kind == 1505u ||
                       kind == kGolondrinaKind;
            };
            const bool improved_trader = !is_human && w.ai_improved() && trader(ship_kind);
            std::uint32_t ship_ropes = (is_human || improved_trader) ? spec.ropes_t * kTon : 0u;
            // The emergency small trader is the planner's one recovery exception. A pending
            // launch or queued trader already covers it. Ordinary Improved traders pay in full.
            if (improved_trader && ship_kind == 1502u && kGoodsRopes < city->stock.stock.size() &&
                city->stock.stock[kGoodsRopes] < ship_ropes &&
                std::none_of(w.figures_.list.slots.begin(), w.figures_.list.slots.end(),
                    [&](const auto& f) {
                        return f && f->owner == cmd.issuer && !f->expiry_stamp && trader(f->kind);
                    }) &&
                std::none_of(w.shipyard_orders_.begin(), w.shipyard_orders_.end(),
                    [&](const auto& order) {
                        return order.owner == cmd.issuer && trader(order.ship_kind);
                    })) {
                ship_ropes = 0u;
            }
            if (!is_human && ship_kind == 1501u) {
                ship_gold = 3900;
                ship_wood = 35u * kTon;
            }
            const std::size_t hold_slots =
                (ft->nav->hold_count_a > 0u) ? static_cast<std::size_t>(ft->nav->hold_count_a) : 4u;
            // Authentic HE: human-built ships launch with 0 cannons (armed from KANONESHIP stock).
            // Frozen AI never calls kWireShipCannons so AI warships launch with baseline armament.
            std::uint32_t init_cannons =
                is_human ? 0u : std::min(spec.ai_init_cannons, ship_max_cannons(*w.types_, ship_kind));
            if (!free_mode) {
                if (pl->money < ship_gold ||
                    (kGoodsWood < city->stock.stock.size() &&
                     city->stock.stock[kGoodsWood] < ship_wood) ||
                    (kGoodsCloth < city->stock.stock.size() &&
                     city->stock.stock[kGoodsCloth] < ship_cloth) ||
                    (ship_ropes > 0u && kGoodsRopes < city->stock.stock.size() &&
                     city->stock.stock[kGoodsRopes] < ship_ropes)) {
                    res.status = Reject::CannotAfford;
                    return res;
                }
            }
            const Building* harbor = nullptr;
            for (const auto& list : city->index.lists) {
                for (const auto& bs : list.slots) {
                    if (!bs.has_value()) {
                        continue;
                    }
                    if (bs->type.v == 1020u || bs->type.v == 1021u) {
                        harbor = &*bs; // Shipyard takes priority
                        break;
                    }
                    if (harbor == nullptr &&
                        (bs->type.v == 1302u || bs->type.v == 1304u || bs->type.v == 1306u)) {
                        harbor = &*bs;
                    }
                }
                if (harbor != nullptr && (harbor->type.v == 1020u || harbor->type.v == 1021u)) {
                    break;
                }
            }
            res.status = spawn_ship_at_harbor(w, isl, cmd.issuer, ship_kind, *ft, hold_slots,
                                              init_cannons, harbor, /*on_stocks=*/true);
            if (res.status == Reject::None && !free_mode) {
                pl->money -= ship_gold;
                if (kGoodsWood < city->stock.stock.size()) {
                    city->stock.stock[kGoodsWood] -= ship_wood;
                }
                if (kGoodsCloth < city->stock.stock.size()) {
                    city->stock.stock[kGoodsCloth] -= ship_cloth;
                }
                if (ship_ropes > 0u && kGoodsRopes < city->stock.stock.size()) {
                    city->stock.stock[kGoodsRopes] -= ship_ropes;
                }
            }
            return res;
        }

        if (raw.type == kWireStartShipBuild) {
            if (bytes.size() != 24) {
                res.status = Reject::BadValue;
                return res;
            }
            const CityRef cref{IslandId{formats::u32_le(bytes, 0)},
                               CityNo{formats::u32_le(bytes, 4)}};
            const BuildingId sy_id{static_cast<std::uint64_t>(formats::u32_le(bytes, 8)) |
                                   (static_cast<std::uint64_t>(formats::u32_le(bytes, 12)) << 32)};
            const std::uint32_t ship_kind = formats::u32_le(bytes, 16);
            if (ship_kind == kGolondrinaKind && !w.allow_golondrina()) {
                res.status = Reject::Unsupported;
                return res;
            }
            const std::uint32_t req_cannons = formats::u32_le(bytes, 20);
            if (!cref.island.valid() || cref.island.v >= w.islands_.size() ||
                !w.islands_[cref.island.v].has_value()) {
                res.status = Reject::UnknownIsland;
                return res;
            }
            Island& isl = *w.islands_[cref.island.v];
            City* city = isl.city(cref.city);
            if (city == nullptr) {
                res.status = Reject::UnknownCity;
                return res;
            }
            if (city->owner != cmd.issuer) {
                res.status = Reject::NotCityOwner;
                return res;
            }
            Player* pl = w.players_.find(cmd.issuer);
            if (pl == nullptr) {
                res.status = Reject::UnknownIssuer;
                return res;
            }
            const auto sy_kit = isl.cache.by_id.find(sy_id);
            const Building* sy_b =
                (sy_kit != isl.cache.by_id.end() && sy_kit->second.city == cref)
                    ? isl.find_building(sy_id)
                    : nullptr;
            if (sy_b == nullptr ||
                (sy_b->type.v != kTypeSmallShipyard && sy_b->type.v != kTypeLargeShipyard)) {
                res.status = Reject::NoBuildingAtTile;
                return res;
            }
            // One active ship order per Shipyard at a time per city.
            std::uint32_t city_berths = 0u;
            for (const auto& list : city->index.lists) {
                for (const auto& bs : list.slots) {
                    if (bs.has_value() &&
                        (bs->type.v == kTypeSmallShipyard || bs->type.v == kTypeLargeShipyard)) {
                        ++city_berths;
                    }
                }
            }
            std::uint32_t city_busy = 0u;
            for (const auto& existing : w.shipyard_orders_) {
                if (existing.shipyard == sy_id) {
                    res.status = Reject::Occupied;
                    return res;
                }
                if (existing.owner == cmd.issuer && existing.city == cref) {
                    ++city_busy;
                }
            }
            for (const auto& sl : w.figures_.list.slots) {
                if (sl.has_value() && sl->owner == cmd.issuer && sl->nav.has_value() &&
                    !sl->expiry_stamp.has_value() && (sl->state_word & kShipOnStocksState) != 0u) {
                    const bool in_city =
                        sl->transport.target.valid()
                            ? (isl.cache.by_id.contains(sl->transport.target) &&
                               isl.cache.by_id.at(sl->transport.target).city == cref)
                            : ((std::abs(tile_of_q8(sl->pos.x) - sy_b->x) <= 24) &&
                               (std::abs(tile_of_q8(sl->pos.y) - sy_b->y) <= 24));
                    if (in_city) {
                        ++city_busy;
                    }
                }
            }
            if (city_busy >= std::max(city_berths, 1u)) {
                res.status = Reject::Occupied;
                return res;
            }
            const auto* ft = w.types_->find_figure_type(ship_kind);
            if (ft == nullptr || !ft->nav.has_value()) {
                res.status = Reject::UnknownType;
                return res;
            }
            const ShipBuildSpec spec = ship_build_spec(ship_kind);
            const bool free_mode = pl->free_build || w.rules_.free_build_cheat;
            if (!spec.player_buildable && !free_mode) {
                res.status = Reject::Unsupported;
                return res;
            }
            if (spec.needs_large_shipyard && sy_b->type.v != kTypeLargeShipyard) {
                res.status = Reject::NoBuildingAtTile;
                return res;
            }
            if (!free_mode && spec.req_research != 0u &&
                !pl->research.researched(spec.req_research)) {
                res.status = Reject::NotResearched;
                return res;
            }
            const std::uint32_t max_c = ship_max_cannons(*w.types_, ship_kind);
            if (req_cannons > max_c) {
                res.status = Reject::BadValue;
                return res;
            }
            const std::int64_t ship_gold = free_mode ? 0 : spec.gold;
            const std::uint32_t ship_wood = free_mode ? 0u : (spec.wood_t * kTon);
            const std::uint32_t ship_cloth = free_mode ? 0u : (spec.cloth_t * kTon);
            const std::uint32_t ship_ropes = free_mode ? 0u : (spec.ropes_t * kTon);
            const std::uint32_t ship_cannons = free_mode ? 0u : (req_cannons * kTon);
            if (!free_mode) {
                if (pl->money < ship_gold ||
                    (kGoodsWood < city->stock.stock.size() &&
                     city->stock.stock[kGoodsWood] < ship_wood) ||
                    (kGoodsCloth < city->stock.stock.size() &&
                     city->stock.stock[kGoodsCloth] < ship_cloth) ||
                    (kGoodsRopes < city->stock.stock.size() &&
                     city->stock.stock[kGoodsRopes] < ship_ropes) ||
                    (ship_cannons > 0u && kGoodsShipCannons < city->stock.stock.size() &&
                     city->stock.stock[kGoodsShipCannons] < ship_cannons)) {
                    res.status = Reject::CannotAfford;
                    return res;
                }
                pl->money -= ship_gold;
                if (kGoodsWood < city->stock.stock.size()) {
                    city->stock.stock[kGoodsWood] -= ship_wood;
                }
                if (kGoodsCloth < city->stock.stock.size()) {
                    city->stock.stock[kGoodsCloth] -= ship_cloth;
                }
                if (kGoodsRopes < city->stock.stock.size()) {
                    city->stock.stock[kGoodsRopes] -= ship_ropes;
                }
                if (ship_cannons > 0u && kGoodsShipCannons < city->stock.stock.size()) {
                    city->stock.stock[kGoodsShipCannons] -= ship_cannons;
                }
            }
            const std::uint32_t duration_ticks =
                (ship_kind == 1502u || ship_kind == 1504u)
                    ? 10000u
                    : ((ship_kind == 1505u || ship_kind == 1506u || ship_kind == kGolondrinaKind)
                           ? 15000u
                           : 20000u);
            ShipyardBuildOrder ord;
            ord.shipyard = sy_id;
            ord.city = cref;
            ord.owner = cmd.issuer;
            ord.ship_kind = ship_kind;
            ord.cannons = req_cannons;
            ord.start_tick = w.clock_.tick();
            ord.total_ticks = duration_ticks;
            ord.paid_gold = ship_gold;
            ord.paid_wood = ship_wood;
            ord.paid_cloth = ship_cloth;
            ord.paid_ropes = ship_ropes;
            ord.paid_cannons = ship_cannons;
            w.shipyard_orders_.push_back(ord);
            return res;
        }

        if (raw.type == kWireCancelShipBuild || raw.type == kWireFinishShipBuild) {
            if (bytes.size() != 16) {
                res.status = Reject::BadValue;
                return res;
            }
            const BuildingId sy_id{static_cast<std::uint64_t>(formats::u32_le(bytes, 8)) |
                                   (static_cast<std::uint64_t>(formats::u32_le(bytes, 12)) << 32)};
            auto it = std::find_if(w.shipyard_orders_.begin(), w.shipyard_orders_.end(),
                                   [&](const ShipyardBuildOrder& o) { return o.shipyard == sy_id; });
            if (it == w.shipyard_orders_.end()) {
                res.status = Reject::NoBuildingAtTile;
                return res;
            }
            if (it->owner != cmd.issuer) {
                res.status = Reject::NotCityOwner;
                return res;
            }
            const ShipyardBuildOrder ord = *it;
            // Resolve island/city strictly from the authoritative order, never wire cref.
            Island* isl = (ord.city.island.valid() && ord.city.island.v < w.islands_.size() &&
                           w.islands_[ord.city.island.v].has_value())
                              ? &*w.islands_[ord.city.island.v]
                              : nullptr;
            City* city = (isl != nullptr) ? isl->city(ord.city.city) : nullptr;
            Player* pl = w.players_.find(ord.owner);
            auto refund_order = [&]() {
                if (pl != nullptr) {
                    pl->money += ord.paid_gold;
                }
                if (city != nullptr) {
                    if (ord.paid_wood > 0u && kGoodsWood < city->stock.stock.size()) {
                        (void)city->stock.add(kGoodsWood, ord.paid_wood);
                    }
                    if (ord.paid_cloth > 0u && kGoodsCloth < city->stock.stock.size()) {
                        (void)city->stock.add(kGoodsCloth, ord.paid_cloth);
                    }
                    if (ord.paid_ropes > 0u && kGoodsRopes < city->stock.stock.size()) {
                        (void)city->stock.add(kGoodsRopes, ord.paid_ropes);
                    }
                    if (ord.paid_cannons > 0u && kGoodsShipCannons < city->stock.stock.size()) {
                        (void)city->stock.add(kGoodsShipCannons, ord.paid_cannons);
                    }
                }
            };
            if (raw.type == kWireCancelShipBuild) {
                w.shipyard_orders_.erase(it);
                refund_order();
                return res;
            }
            // kWireFinishShipBuild: either shipyard was demolished (refund) or build completed!
            const Building* sy_b = (isl != nullptr) ? isl->find_building(sy_id) : nullptr;
            if (sy_b == nullptr) {
                w.shipyard_orders_.erase(it);
                refund_order();
                return res;
            }
            if (w.clock_.tick() < ord.start_tick + ord.total_ticks) {
                res.status = Reject::BadValue;
                return res;
            }
            const auto* ft = w.types_->find_figure_type(ord.ship_kind);
            if (ft == nullptr || !ft->nav.has_value()) {
                w.shipyard_orders_.erase(it);
                refund_order();
                return res;
            }
            const std::size_t hold_slots =
                (ft->nav->hold_count_a > 0u) ? static_cast<std::size_t>(ft->nav->hold_count_a) : 4u;
            w.shipyard_orders_.erase(it);
            res.status = spawn_ship_at_harbor(w, *isl, ord.owner, ord.ship_kind, *ft, hold_slots,
                                              ord.cannons, sy_b);
            return res;
        }

        if (raw.type == kWireRepairShip) {
            if (bytes.size() != 8) {
                res.status = Reject::BadValue;
                return res;
            }
            const FigureId sid{static_cast<std::uint64_t>(formats::u32_le(bytes, 0)) |
                               (static_cast<std::uint64_t>(formats::u32_le(bytes, 4)) << 32)};
            Figure* fig = find_figure(w.figures_, sid);
            if (fig == nullptr || !fig->nav.has_value()) {
                res.status = Reject::BadIndex;
                return res;
            }
            if (fig->owner != cmd.issuer) {
                res.status = Reject::NotCityOwner;
                return res;
            }
            const auto* ft = w.types_->find_figure_type(fig->kind);
            const std::uint32_t max_hp =
                (ft != nullptr && ft->nav.has_value() && ft->nav->max_hp > 0) ? ft->nav->max_hp
                                                                              : 100u;
            Player* pl = w.players_.find(cmd.issuer);
            if (pl == nullptr) {
                res.status = Reject::UnknownIssuer;
                return res;
            }
            const std::uint32_t cur_hp = fig->nav->health.value_or(max_hp);
            if (cur_hp >= max_hp) {
                return res;
            }
            const bool free_mode = pl->free_build || w.rules_.free_build_cheat;
            const bool is_human = (pl->kind == 8u && (pl->flags_a0 & 0x80000000u) == 0u);
            // Require ship within 14 tiles of a friendly Shipyard (Kontor fallback for frozen AI).
            const std::int32_t shx = tile_of_q8(fig->pos.x);
            const std::int32_t shy = tile_of_q8(fig->pos.y);
            City* repair_city = nullptr;
            std::int32_t best_d2 = 197;
            for (auto& iopt : w.islands_) {
                if (!iopt.has_value()) continue;
                for (auto& copt : iopt->cities) {
                    if (!copt.has_value() || copt->owner != cmd.issuer) continue;
                    for (const auto& list : copt->index.lists) {
                        for (const auto& bs : list.slots) {
                            if (!bs.has_value()) continue;
                            const bool is_sy =
                                bs->type.v == kTypeSmallShipyard || bs->type.v == kTypeLargeShipyard;
                            const bool is_kt =
                                bs->type.v == 1302u || bs->type.v == 1304u || bs->type.v == 1306u;
                            if (!is_sy && (is_human || !is_kt)) continue;
                            const std::int32_t dx = bs->x - shx;
                            const std::int32_t dy = bs->y - shy;
                            const std::int32_t d2 = dx * dx + dy * dy;
                            if (d2 <= 196 && d2 < best_d2) {
                                best_d2 = d2;
                                repair_city = &*copt;
                            }
                        }
                    }
                }
            }
            if (!free_mode && repair_city == nullptr) {
                res.status = Reject::OutOfRange;
                return res;
            }
            const std::int64_t cost = std::max<std::int64_t>(
                50, (static_cast<std::int64_t>(max_hp - cur_hp) * 500) /
                        static_cast<std::int64_t>(max_hp));
            const std::uint32_t wood_need =
                is_human
                    ? std::max<std::uint32_t>(
                          1u, static_cast<std::uint32_t>((std::uint64_t{max_hp - cur_hp} * 10u) /
                                                         std::max<std::uint32_t>(1u, max_hp))) *
                          kTon
                    : 0u;
            if (!free_mode) {
                if (pl->money < cost ||
                    (wood_need > 0u && repair_city != nullptr &&
                     kGoodsWood < repair_city->stock.stock.size() &&
                     repair_city->stock.stock[kGoodsWood] < wood_need)) {
                    res.status = Reject::CannotAfford;
                    return res;
                }
                pl->money -= cost;
                if (wood_need > 0u && repair_city != nullptr &&
                    kGoodsWood < repair_city->stock.stock.size()) {
                    repair_city->stock.stock[kGoodsWood] -= wood_need;
                }
            }
            fig->nav->health = max_hp;
            return res;
        }

        if (raw.type == kWireAttackMove) {
            if (bytes.size() != 17) {
                res.status = Reject::BadValue;
                return res;
            }
            const FigureId sid{static_cast<std::uint64_t>(formats::u32_le(bytes, 0)) |
                               (static_cast<std::uint64_t>(formats::u32_le(bytes, 4)) << 32)};
            const std::int32_t tx = static_cast<std::int32_t>(formats::u32_le(bytes, 8));
            const std::int32_t ty = static_cast<std::int32_t>(formats::u32_le(bytes, 12));
            const std::uint8_t mode = bytes[16];
            Figure* ship = find_figure(w.figures_, sid);
            if (ship == nullptr || ship->expiry_stamp.has_value()) {
                res.status = Reject::UnknownFigure;
                return res;
            }
            if (ship->owner != cmd.issuer) {
                res.status = Reject::NotShipOwner;
                return res;
            }
            // Land unit Attack-Move: pathfind toward (tx, ty) without locking kManualMoveSentinel
            // so the unit automatically engages hostile units, ships, or buildings along the way.
            if (!ship->nav.has_value()) {
                if (ship->parent.valid() ||
                    (ship->job != kJobSoldierPatrol && ship->job != kJobScoutPatrol)) {
                    res.status = Reject::BadValue;
                    return res;
                }
                const Island* isl = w.island_at(tile_of_q8(ship->pos.x), tile_of_q8(ship->pos.y));
                if (isl == nullptr) {
                    res.status = Reject::OutOfIsland;
                    return res;
                }
                auto route = find_land_unit_path(*isl, *w.types_, w.config_, ship->pos, tx, ty,
                                                 &w.land_paths_.for_island(isl->index));
                if (route.size() < 2u) {
                    // Already at or adjacent to target tile (e.g. siege unit targeting a building):
                    // face the target and stay ready to fire.
                    ship->dir16 = dir16_from_delta(
                        static_cast<std::int64_t>(tx * 256 + 128) - ship->pos.x,
                        static_cast<std::int64_t>(ty * 256 + 128) - ship->pos.y);
                    ship->transport.wait = 0u;
                    return res;
                }
                ship->transport.route = std::move(route);
                ship->transport.next = 1u;
                ship->transport.along = 0u;
                ship->transport.step = TransportStep::ToSource;
                ship->transport.wait = 0u;
                ship->stamp = static_cast<std::uint16_t>(w.clock_.tick());
                const FixedPos& first_wp = ship->transport.route[1];
                ship->dir16 = dir16_from_delta(static_cast<std::int64_t>(first_wp.x) - ship->pos.x,
                                               static_cast<std::int64_t>(first_wp.y) - ship->pos.y);
                return res;
            }
            const std::uint32_t mounted =
                std::min(ship->cargo_88, ship_max_cannons(*w.types_, ship->kind));
            if (mounted == 0u) {
                res.status = Reject::Unsupported;
                return res;
            }
            const FixedPos target_pos{tx * 256 + 128, ty * 256 + 128};
            const std::int64_t dx = static_cast<std::int64_t>(target_pos.x) - ship->pos.x;
            const std::int64_t dy = static_cast<std::int64_t>(target_pos.y) - ship->pos.y;
            const std::int64_t range_sq =
                (static_cast<std::int64_t>(kShipCannonRangeTiles) * 256LL) *
                (static_cast<std::int64_t>(kShipCannonRangeTiles) * 256LL);
            // Resolve island & hostile building BEFORE checking range so large footprints (e.g.
            // 5x4 Kontor) test range against their center/nearest tile instead of only top-left.
            Island* tisl = nullptr;
            for (auto& iopt : w.islands_) {
                if (iopt.has_value() && iopt->tiles.contains(tx, ty)) {
                    tisl = &*iopt;
                    break;
                }
            }
            Building* target_b = nullptr;
            BuildingKey target_key{};
            FixedPos eff_target_pos = target_pos;
            std::int32_t eff_target_h = kShipDeckHeight;
            if (tisl != nullptr) {
                for (auto& copt : tisl->cities) {
                    if (!copt.has_value()) continue;
                    for (std::uint32_t li = 0; li < copt->index.lists.size() && target_b == nullptr;
                         ++li) {
                        for (std::uint32_t si = 0; si < copt->index.lists[li].slots.size(); ++si) {
                            auto& bs = copt->index.lists[li].slots[si];
                            if (!bs.has_value()) continue;
                            const BuildingType* bt = w.types_->find(bs->type);
                            if (bt == nullptr) continue;
                            const auto [fw, fh] = footprint(*bt, bs->rotation);
                            if (tx >= bs->x && tx < bs->x + static_cast<std::int32_t>(fw) &&
                                ty >= bs->y && ty < bs->y + static_cast<std::int32_t>(fh)) {
                                if (players_at_war(w.players_, cmd.issuer, copt->owner)) {
                                    target_b = &*bs;
                                    target_key =
                                        BuildingKey{CityRef{tisl->index, copt->number}, li, si};
                                    eff_target_pos = FixedPos{
                                        bs->x * 256 + static_cast<std::int32_t>(fw) * 128,
                                        bs->y * 256 + static_cast<std::int32_t>(fh) * 128};
                                    eff_target_h =
                                        terrain_height_at_tile(*tisl, bs->x, bs->y) +
                                        static_cast<std::int32_t>(
                                            building_object_height_q4(*bt) / 2u);
                                }
                                break;
                            }
                        }
                    }
                }
            }
            const std::int64_t edx = static_cast<std::int64_t>(eff_target_pos.x) - ship->pos.x;
            const std::int64_t edy = static_cast<std::int64_t>(eff_target_pos.y) - ship->pos.y;
            const bool in_range =
                (dx * dx + dy * dy <= range_sq) || (edx * edx + edy * edy <= range_sq);
            auto find_standoff_water = [&](bool require_los) -> std::pair<std::int32_t, std::int32_t> {
                const WorldTileSource nav_wts(
                    w, ship_route_terrain_options(w.rules_.forestry_claim_hygiene));
                auto crowded = [&](std::int32_t qx, std::int32_t qy) {
                    for (const auto& sl : w.figures_.list.slots) {
                        if (!sl.has_value() || sl->expiry_stamp.has_value() ||
                            sl->parent.valid() || !sl->nav.has_value() || sl->id == sid) {
                            continue;
                        }
                        const std::int64_t cdx = static_cast<std::int64_t>(sl->pos.x) - qx;
                        const std::int64_t cdy = static_cast<std::int64_t>(sl->pos.y) - qy;
                        if (cdx * cdx + cdy * cdy < ai_detail::kAiHullClearSq) {
                            return true;
                        }
                    }
                    return false;
                };
                static constexpr std::array<int, 6> kRadii = {5, 4, 6, 7, 3, 2};
                const std::int32_t anchor_x = tile_of_q8(eff_target_pos.x);
                const std::int32_t anchor_y = tile_of_q8(eff_target_pos.y);
                for (int pass = 0; pass < (require_los ? 3 : 2); ++pass) {
                    const bool want_los = require_los && (pass == 0 || pass == 1);
                    const bool req_clear = (pass == 0);
                    for (const int rad : kRadii) {
                        std::int32_t best_wx = anchor_x;
                        std::int32_t best_wy = anchor_y;
                        std::int64_t best_d2 = std::numeric_limits<std::int64_t>::max();
                        for (int oy = -rad; oy <= rad; ++oy) {
                            for (int ox = -rad; ox <= rad; ++ox) {
                                const int r2 = ox * ox + oy * oy;
                                if (r2 > rad * rad || r2 < (rad - 1) * (rad - 1)) continue;
                                const std::int32_t wx = anchor_x + ox;
                                const std::int32_t wy = anchor_y + oy;
                                if (wx < 2 || wy < 2 ||
                                    wx + 2 >= static_cast<std::int32_t>(w.settings_.world_width) ||
                                    wy + 2 >= static_cast<std::int32_t>(w.settings_.world_height)) {
                                    continue;
                                }
                                if (!nav_wts.tile_is_water(wx, wy)) continue;
                                const std::int32_t qx = wx * 256 + 128;
                                const std::int32_t qy = wy * 256 + 128;
                                if (req_clear && crowded(qx, qy)) continue;
                                if (want_los && target_b != nullptr &&
                                    !check_cannon_los(w, FixedPos{qx, qy}, kShipDeckHeight,
                                                      eff_target_pos, eff_target_h,
                                                      kShipCannonArcPeak, target_b->id,
                                                      TileXY{INT32_MIN, INT32_MIN})
                                         .clear) {
                                    continue;
                                }
                                const std::int64_t sdx = static_cast<std::int64_t>(qx) - ship->pos.x;
                                const std::int64_t sdy = static_cast<std::int64_t>(qy) - ship->pos.y;
                                const std::int64_t sd2 = sdx * sdx + sdy * sdy;
                                if (sd2 < best_d2) {
                                    best_d2 = sd2;
                                    best_wx = wx;
                                    best_wy = wy;
                                }
                            }
                        }
                        if (best_d2 < std::numeric_limits<std::int64_t>::max()) {
                            return {best_wx, best_wy};
                        }
                    }
                }
                return {anchor_x, anchor_y};
            };
            auto orient_broadside = [&](FixedPos toward) {
                const std::uint8_t b = dir16_from_delta(
                    static_cast<std::int64_t>(toward.x) - ship->pos.x,
                    static_cast<std::int64_t>(toward.y) - ship->pos.y);
                const std::uint8_t bs1 = static_cast<std::uint8_t>((b + 4u) & 15u);
                const std::uint8_t bs2 = static_cast<std::uint8_t>((b + 12u) & 15u);
                auto ang_dist = [](std::uint8_t a, std::uint8_t c) {
                    const int d = (static_cast<int>(c) - static_cast<int>(a)) & 15;
                    return std::min(d, 16 - d);
                };
                ship->dir16 =
                    ang_dist(ship->dir16 & 15u, bs1) <= ang_dist(ship->dir16 & 15u, bs2) ? bs1 : bs2;
            };
            if (!in_range) {
                if (mode == 2u) {
                    res.status = Reject::OutOfRange;
                    return res;
                }
                // Sail to a clean ~5-tile clear-LOS broadside standoff water tile around target!
                const auto [best_wx, best_wy] = find_standoff_water(target_b != nullptr);
                MoveCmd mc{sid, best_wx * 256 + 128, best_wy * 256 + 128};
                return ShipOrders::move(w, Command{cmd.issuer, mc}, mc, nullptr);
            }
            // Target is within 8-tile cannon range: check 3D LOS and apply bombardment!
            if (tisl == nullptr) {
                // Open-water naval target already within 8-tile cannon range: back off if too
                // close (< 3.2 tiles) or hold position and swing broadside toward the enemy ship.
                if (dx * dx + dy * dy < (820LL * 820LL)) {
                    const auto [best_wx, best_wy] = find_standoff_water(false);
                    MoveCmd mc{sid, best_wx * 256 + 128, best_wy * 256 + 128};
                    return ShipOrders::move(w, Command{cmd.issuer, mc}, mc, nullptr);
                }
                if (ship->nav->order.has_value()) {
                    (void)ShipOrders::stop(w, Command{cmd.issuer, StopCmd{sid}}, StopCmd{sid},
                                           nullptr);
                }
                orient_broadside(target_pos);
                return res;
            }
            const Player* atk = w.players_.find(cmd.issuer);
            const bool atk_tech = atk != nullptr && atk->research.researched(kResearchShipCannons);
            const std::uint32_t dmg =
                ship_cannon_dps(*w.types_, ship->kind, mounted, atk_tech, false, 10000u);
            if (target_b != nullptr) {
                const BuildingType* bt = w.types_->find(target_b->type);
                if (bt == nullptr || bt->max_hp == 0u) {
                    res.status = Reject::Unsupported;
                    return res;
                }
                const FixedPos bpos = eff_target_pos;
                const std::int32_t bh = eff_target_h;
                const auto los = check_cannon_los(w, ship->pos, kShipDeckHeight, bpos, bh,
                                                  kShipCannonArcPeak, target_b->id,
                                                  TileXY{INT32_MIN, INT32_MIN});
                if (!los.clear) {
                    res.status = Reject::OutOfRange; // LOS blocked by tree/building/hill
                    return res;
                }
                if (!ship->nav->order.has_value() || ship->nav->seg.kind == NavSegKind::Idle) {
                    orient_broadside(bpos);
                }
                // Enforce 1.0s (500-tick) bombardment reload cooldown via unused ship transport.wait
                // so rapid clicking cannot fire unbounded instant volleys.
                const std::uint32_t now_tick32 = static_cast<std::uint32_t>(w.clock_.tick());
                if (ship->transport.wait != 0u &&
                    static_cast<std::uint32_t>(now_tick32 - (ship->transport.wait - 1u)) < 500u) {
                    return res;
                }
                ship->transport.wait = (now_tick32 + 1u == 0u) ? 1u : (now_tick32 + 1u);
                {
                    SimEvent vev;
                    vev.kind = SimEventKind::CombatVfx;
                    vev.tick = w.clock_.tick();
                    vev.player = ship->owner;
                    vev.figure = ship->id;
                    vev.combat_vfx = CombatVfxEvent{
                        CombatVfxKind::ShipBroadside, ship->pos, bpos, ship->dir16,
                        static_cast<std::uint8_t>(std::clamp<std::uint32_t>((mounted + 2u) / 3u, 1u, 4u))};
                    w.host_events_.push(vev);
                }
                const std::uint32_t cur_hp = building_current_hp(*target_b, *w.types_);
                City* def_city = tisl->city(target_key.city.city);
                if (def_city == nullptr) {
                    return res;
                }
                const PlayerId def_owner = def_city->owner;
                const std::int32_t dest_x = target_b->x;
                const std::int32_t dest_y = target_b->y;
                const BuildingId dest_bid = target_b->id;
                if (cur_hp <= dmg) {
                    if (remove_building(w.config_, w.rules_, *w.types_, w.players_, *tisl,
                                        target_key, std::nullopt, false) &&
                        w.extensions_.storage_rules.enabled &&
                        target_key.list == w.config_.layout.roles.market_list) {
                        if (City* c_upd = tisl->city(target_key.city.city); c_upd != nullptr) {
                            update_market_storage(*c_upd, w.config_, *w.types_, false);
                        }
                    }
                    SimEvent ev;
                    ev.kind = SimEventKind::Notice;
                    ev.tick = w.clock_.tick();
                    ev.player = def_owner;
                    ev.building = dest_bid;
                    ev.x = dest_x;
                    ev.y = dest_y;
                    ev.code = 0x514Cu;
                    w.host_events_.push(ev);
                } else {
                    const std::uint32_t rem = cur_hp - dmg;
                    const std::uint32_t scaled =
                        std::max<std::uint32_t>(1u, (rem * 127u + bt->max_hp - 1u) / bt->max_hp);
                    target_b->byte0e = static_cast<std::uint8_t>(std::min<std::uint32_t>(127u, scaled));
                }
                return res;
            }
            // Force-bombard (mode == 1): clear blocking coastal tree/tile object in clear LOS!
            if (mode == 1u) {
                const Slot idx = tisl->tile_index(tx, ty);
                if (idx != kNoSlot && tisl->tiles.object(idx) != 0u) {
                    const BuildingType* obt = w.types_->find(TypeId{tisl->tiles.object(idx)});
                    if (obt != nullptr && is_tree_or_forest_prodtype(obt->prodtype)) {
                        const std::int32_t th = terrain_height_at_tile(*tisl, tx, ty) + 8;
                        const auto los = check_cannon_los(w, ship->pos, kShipDeckHeight, target_pos,
                                                          th, kShipCannonArcPeak, BuildingId{},
                                                          TileXY{tx, ty});
                        if (!los.clear) {
                            res.status = Reject::OutOfRange;
                            return res;
                        }
                        tisl->tiles.set_object(idx, 0u);
                        tisl->tiles.set_walk_mask(idx, 0u);
                        tisl->tiles.set_walk_code(idx, 2u);
                        tisl->tiles.set_phase(idx, 0u);
                        return res;
                    }
                }
            }
            return res;
        }

        if (raw.type == kWireRecruitSoldier) {
            if (bytes.size() != 12 && bytes.size() != 20) {
                res.status = Reject::BadValue;
                return res;
            }
            const CityRef cref{IslandId{formats::u32_le(bytes, 0)},
                               CityNo{formats::u32_le(bytes, 4)}};
            const std::uint32_t unit_kind = formats::u32_le(bytes, 8);
            BuildingId explicit_fortress{};
            if (bytes.size() == 20) {
                explicit_fortress.v = static_cast<std::uint64_t>(formats::u32_le(bytes, 12)) |
                                      (static_cast<std::uint64_t>(formats::u32_le(bytes, 16)) << 32);
            }
            if (!cref.island.valid() || cref.island.v >= w.islands_.size() ||
                !w.islands_[cref.island.v].has_value()) {
                res.status = Reject::UnknownIsland;
                return res;
            }
            Island& isl = *w.islands_[cref.island.v];
            City* city = isl.city(cref.city);
            if (city == nullptr) {
                res.status = Reject::UnknownCity;
                return res;
            }
            if (city->owner != cmd.issuer) {
                res.status = Reject::NotCityOwner;
                return res;
            }
            Player* pl = w.players_.find(cmd.issuer);
            if (pl == nullptr) {
                res.status = Reject::UnknownIssuer;
                return res;
            }
            const bool is_scout = (unit_kind == 717u);
            const bool free_mode = pl->free_build || w.rules_.free_build_cheat;
            // Research gate + weapon/war-machine consumption for all authentic recruitable kinds.
            std::uint32_t req_res = 0u;
            std::int64_t unit_gold = 150;
            std::int64_t stock_discount = 0;
            GoodsId weapon_good = 0u;
            std::uint32_t unit_tools = 0u;
            bool is_siege_unit = false;
            bool known_kind = true;
            switch (unit_kind) {
            case 717u: unit_gold = 50; unit_tools = 1u * kTon; break; // Scout (+ Pack Mule 718)
            case 700u: unit_gold = 110; weapon_good = kGoodsWood; stock_discount = 20; break; // Pikeman (90g w/ Wood)
            case 701u: req_res = kResearchBowyer; unit_gold = 240; weapon_good = kGoodsBows; stock_discount = 90; break; // Archer (150g w/ Bow)
            case 702u: req_res = kResearchWeaponForging2; unit_gold = 230; weapon_good = kGoodsLances; stock_discount = 80; break; // Lancer (150g w/ Lance)
            case 703u: req_res = kResearchMusket; unit_gold = 310; weapon_good = kGoodsMuskets; stock_discount = 120; break; // Musketeer (190g w/ Musket)
            case 704u: req_res = kResearchWeaponForging1; unit_gold = 230; weapon_good = kGoodsSwords; stock_discount = 80; break; // Swordsman (150g w/ Sword)
            case 705u: req_res = kResearchCavalry; unit_gold = 300; weapon_good = kGoodsAxes; stock_discount = 100; break; // Cavalry (200g w/ Axe)
            case 706u: req_res = kResearchCatapult; unit_gold = 500; weapon_good = kGoodsCatapult; stock_discount = 200; is_siege_unit = true; break; // Catapult (300g w/ Siege)
            case 708u: req_res = kResearchMusket; unit_gold = 340; weapon_good = kGoodsMuskets; stock_discount = 120; break; // Marksman (220g w/ Musket)
            case 709u: req_res = kResearchCrossbow; unit_gold = 290; weapon_good = kGoodsCrossbows; stock_discount = 90; break; // Crossbowman (200g w/ Crossbow)
            case 710u: req_res = kResearchFieldCannon; unit_gold = 600; weapon_good = kGoodsFieldCannon; stock_discount = 250; is_siege_unit = true; break; // Cannon (350g w/ Siege)
            case 711u: req_res = kResearchMortar; unit_gold = 700; weapon_good = kGoodsMortar; stock_discount = 300; is_siege_unit = true; break; // Mortar (400g w/ Siege)
            case 712u: req_res = kResearchSiegeEngine; unit_gold = 920; weapon_good = kGoodsSiegeTower; stock_discount = 220; is_siege_unit = true; break; // Siege Tower (700g w/ Siege)
            case 713u: unit_gold = 100; break; // Crew
            case 716u: req_res = kResearchMedicus; unit_gold = 350; weapon_good = kGoodsHerbs; stock_discount = 80; break; // Medic
            default: known_kind = false; break;
            }
            if (!known_kind) {
                res.status = Reject::UnknownType;
                return res;
            }
            if (!free_mode && req_res != 0u && !pl->research.researched(req_res)) {
                res.status = Reject::NotResearched;
                return res;
            }
            // Require a real owned Fortress (2220/2221/2223), or a Siege Workshop (1010/1038) for
            // siege engines, outside free-build sandbox mode.
            const TileRect r = isl.rect();
            std::int32_t ax = r.x0 + static_cast<std::int32_t>(r.w / 2);
            std::int32_t ay = r.y0 + static_cast<std::int32_t>(r.h / 2);
            BuildingId home_bid{};
            const Building* home_b = nullptr;
            bool has_fortress = false;
            auto is_facility_for_unit = [&](std::uint32_t tid) {
                if (tid == 2220u || tid == 2221u || tid == 2223u) {
                    return true;
                }
                if (is_siege_unit && (tid == kTypeWarMachineBuilder || tid == kTypeCannonFoundry)) {
                    return true;
                }
                if (const BuildingType* tbt = w.types_->find(TypeId{tid}); tbt != nullptr) {
                    return is_fortress_building(*tbt) ||
                           (is_siege_unit && is_siege_works_building(*tbt));
                }
                return false;
            };
            if (explicit_fortress.valid()) {
                for (const auto& list : city->index.lists) {
                    for (const auto& bslot : list.slots) {
                        if (bslot.has_value() && bslot->id == explicit_fortress) {
                            if (is_facility_for_unit(bslot->type.v) || free_mode) {
                                home_b = &*bslot;
                                home_bid = bslot->id;
                                ax = bslot->x;
                                ay = bslot->y;
                                has_fortress = is_facility_for_unit(bslot->type.v);
                            }
                            break;
                        }
                    }
                    if (home_b != nullptr) {
                        break;
                    }
                }
                if (home_b == nullptr) {
                    res.status = Reject::NoBuildingAtTile;
                    return res;
                }
            } else {
                int best_prio = -1;
                for (const auto& list : city->index.lists) {
                    for (const auto& bslot : list.slots) {
                        if (!bslot.has_value()) {
                            continue;
                        }
                        const std::uint32_t tid = bslot->type.v;
                        int prio = -1;
                        if (is_facility_for_unit(tid)) {
                            prio = (is_siege_unit && (tid == kTypeWarMachineBuilder ||
                                                      tid == kTypeCannonFoundry))
                                       ? 4
                                       : 3;
                            has_fortress = true;
                        } else if (free_mode) {
                            if (tid == kTypeMarket) {
                                prio = 2; // Sandbox fallback only
                            } else if (tid == kTypeKontor || tid == 1304u || tid == 1306u) {
                                prio = 1;
                            } else {
                                prio = 0;
                            }
                        }
                        if (prio > best_prio) {
                            best_prio = prio;
                            ax = bslot->x;
                            ay = bslot->y;
                            home_bid = bslot->id;
                            home_b = &*bslot;
                        }
                    }
                }
            }
            if (!has_fortress && !free_mode) {
                res.status = Reject::NoBuildingAtTile;
                return res;
            }
            const bool use_weapon_stock =
                !free_mode && weapon_good != 0u && weapon_good < city->stock.stock.size() &&
                city->stock.stock[weapon_good] >= kTon;
            const bool use_siege_arsenal =
                !free_mode && weapon_good >= city->stock.stock.size() &&
                w.extensions_.siege_arsenal.stock_of(cref, weapon_good) > 0u;
            const bool use_weapon = use_weapon_stock || use_siege_arsenal;
            if (use_weapon) {
                unit_gold = std::max<std::int64_t>(50, unit_gold - stock_discount);
            }
            if (!free_mode) {
                if (pl->money < unit_gold ||
                    (unit_tools > 0 && kGoodsTools < city->stock.stock.size() &&
                     city->stock.stock[kGoodsTools] < unit_tools)) {
                    res.status = Reject::CannotAfford;
                    return res;
                }
            }
            // Validate reachable dry walkable spawn tile BEFORE charging or allocating!
            std::uint32_t rank_idx = 0;
            std::vector<TileXY> occupied;
            for (const auto& fslot : w.figures_.list.slots) {
                if (!fslot.has_value() || fslot->expiry_stamp.has_value() ||
                    fslot->nav.has_value() || fslot->owner != cmd.issuer) {
                    continue;
                }
                if (fslot->job == kJobScoutPatrol || fslot->job == kJobSoldierPatrol) {
                    ++rank_idx;
                    occupied.push_back(TileXY{tile_of_q8(fslot->pos.x), tile_of_q8(fslot->pos.y)});
                }
            }
            // Validate a CONNECTED walkable exit reachable from the facility's exterior perimeter
            // (Review #8: never teleport a unit over walls to a disconnected pocket 16 tiles away).
            std::int32_t spawn_x = ax;
            std::int32_t spawn_y = ay;
            bool found_tile = false;
            auto is_crowded = [&](std::int32_t wx, std::int32_t wy) -> bool {
                for (const TileXY& o : occupied) {
                    if (std::abs(o.x - wx) + std::abs(o.y - wy) < 2) {
                        return true;
                    }
                }
                return false;
            };
            const BuildingType* home_bt =
                (home_b != nullptr) ? w.types_->find(home_b->type) : nullptr;
            std::vector<TileXY> seeds;
            if (home_b != nullptr && home_bt != nullptr) {
                for (const TileXY& dt :
                     collect_door_tiles(*home_bt, home_b->x, home_b->y, home_b->rotation)) {
                    if (tile_walkable_land(isl, *w.types_, w.config_, dt.x, dt.y, false, false)) {
                        seeds.push_back(dt);
                    }
                }
                const auto [fw, fh] = footprint(*home_bt, home_b->rotation);
                for (std::int32_t dy = -1; dy <= static_cast<std::int32_t>(fh); ++dy) {
                    for (std::int32_t dx = -1; dx <= static_cast<std::int32_t>(fw); ++dx) {
                        if (dx >= 0 && dx < static_cast<std::int32_t>(fw) && dy >= 0 &&
                            dy < static_cast<std::int32_t>(fh)) {
                            continue;
                        }
                        if ((dx == -1 || dx == static_cast<std::int32_t>(fw)) &&
                            (dy == -1 || dy == static_cast<std::int32_t>(fh))) {
                            continue; // orthogonal perimeter only so walls cannot be corner-cut
                        }
                        const TileXY p{home_b->x + dx, home_b->y + dy};
                        if (tile_walkable_land(isl, *w.types_, w.config_, p.x, p.y, false, false) &&
                            std::find(seeds.begin(), seeds.end(), p) == seeds.end()) {
                            seeds.push_back(p);
                        }
                    }
                }
            } else if (free_mode) {
                if (tile_walkable_land(isl, *w.types_, w.config_, ax, ay, false, false)) {
                    seeds.push_back(TileXY{ax, ay});
                }
            }
            // Bounded deterministic BFS over connected walkable land tiles (max 8 steps).
            std::queue<std::pair<TileXY, int>> q;
            std::vector<TileXY> visited;
            visited.reserve(128u);
            auto mark_visit = [&](TileXY p) -> bool {
                if (std::find(visited.begin(), visited.end(), p) != visited.end()) {
                    return false;
                }
                visited.push_back(p);
                return true;
            };
            for (const TileXY& s : seeds) {
                if (mark_visit(s)) {
                    q.push({s, 0});
                }
            }
            std::optional<TileXY> fallback_connected;
            static constexpr std::array<std::pair<int, int>, 4> kCard{{{1, 0}, {-1, 0}, {0, 1}, {0, -1}}};
            while (!q.empty() && !found_tile && visited.size() < 256u) {
                const auto [cur, dist] = q.front();
                q.pop();
                if (!fallback_connected) {
                    fallback_connected = cur;
                }
                if (!is_crowded(cur.x, cur.y)) {
                    spawn_x = cur.x;
                    spawn_y = cur.y;
                    found_tile = true;
                    break;
                }
                if (dist >= 8) {
                    continue;
                }
                for (const auto& [dx, dy] : kCard) {
                    const TileXY nb{cur.x + dx, cur.y + dy};
                    if (!tile_walkable_land(isl, *w.types_, w.config_, nb.x, nb.y, false, false)) {
                        continue;
                    }
                    if (mark_visit(nb)) {
                        q.push({nb, dist + 1});
                    }
                }
            }
            if (!found_tile && fallback_connected) {
                spawn_x = fallback_connected->x;
                spawn_y = fallback_connected->y;
                found_tile = true;
            }
            if (!found_tile) {
                res.status = Reject::TerrainRefused;
                return res;
            }
            // Transactional allocation: create figure (+ paired Pack Mule 718 for Scout 717)
            // BEFORE charging resources so failed allocation never consumes gold or goods.
            const std::uint64_t saved_next_figure = w.ids_.next_figure;
            const FigureId main_id{w.ids_.next_figure++};
            Figure fig;
            fig.id = main_id;
            fig.kind = unit_kind;
            fig.owner = cmd.issuer;
            fig.job = is_scout ? kJobScoutPatrol : kJobSoldierPatrol;
            fig.dir16 = 4u;
            fig.pos = FixedPos{spawn_x * 256 + 128, spawn_y * 256 + 128};
            fig.hp = compute_land_unit_max_hp(unit_kind, pl);
            fig.born = static_cast<std::uint32_t>(w.clock_.tick());
            fig.stamp = static_cast<std::uint16_t>(w.clock_.tick());
            fig.transport.target = home_bid;
            fig.transport.step = TransportStep::Load;
            fig.transport.wait = 400u + (rank_idx % 6u) * 200u;
            if (add_figure(w.figures_, std::move(fig), w.config_, w.rules_) == kNoSlot) {
                w.ids_.next_figure = saved_next_figure;
                res.status = Reject::BadValue;
                return res;
            }
            bool spawned_mule = false;
            if (is_scout && w.types_->find_figure_type(718u) != nullptr) {
                Figure mule;
                mule.id = FigureId{w.ids_.next_figure++};
                mule.kind = 718u;
                mule.owner = cmd.issuer;
                mule.job = kJobScoutMule;
                mule.dir16 = 4u;
                mule.pos = FixedPos{spawn_x * 256 + 48, spawn_y * 256 + 48};
                mule.hp = compute_land_unit_max_hp(718u, pl);
                mule.born = static_cast<std::uint32_t>(w.clock_.tick());
                mule.stamp = static_cast<std::uint16_t>(w.clock_.tick());
                mule.home = BuildingId{};
                mule.home_counter = static_cast<std::uint32_t>(main_id.v & 0xFFFFFFFFu);
                mule.cargo_88 = static_cast<std::uint32_t>(main_id.v >> 32);
                mule.transport.step = TransportStep::Load;
                if (add_figure(w.figures_, std::move(mule), w.config_, w.rules_) == kNoSlot) {
                    (void)remove_figure(w.figures_, main_id);
                    w.ids_.next_figure = saved_next_figure;
                    res.status = Reject::BadValue;
                    return res;
                }
                spawned_mule = true;
            }
            // All figures committed cleanly: now deduct exact gold, tools, weapons & armor.
            if (!free_mode) {
                pl->money -= unit_gold;
                if (unit_tools > 0 && kGoodsTools < city->stock.stock.size()) {
                    city->stock.stock[kGoodsTools] -= unit_tools;
                }
                if (use_weapon_stock) {
                    city->stock.stock[weapon_good] -= kTon;
                } else if (use_siege_arsenal) {
                    static_cast<void>(w.extensions_.siege_arsenal.consume(cref, weapon_good, 1u));
                }
            }
            SimEvent ev;
            ev.kind = SimEventKind::Notice;
            ev.tick = w.clock_.tick();
            ev.player = cmd.issuer;
            ev.building = home_bid;
            ev.figure = main_id;
            ev.x = spawn_x;
            ev.y = spawn_y;
            ev.order_id = spawned_mule ? 1u : 0u;
            ev.code = 0x5111u; // Unit recruited
            w.host_events_.push(ev);
            return res;
        }

        if (raw.type == kWireProspectOre) {
            if (bytes.size() != 12) {
                res.status = Reject::BadValue;
                return res;
            }
            const IslandId iid{formats::u32_le(bytes, 0)};
            const std::int32_t px = static_cast<std::int32_t>(formats::u32_le(bytes, 4));
            const std::int32_t py = static_cast<std::int32_t>(formats::u32_le(bytes, 8));
            const bool radius_limited = (px != 0 || py != 0);
            if (!iid.valid() || iid.v >= w.islands_.size() || !w.islands_[iid.v].has_value()) {
                res.status = Reject::UnknownIsland;
                return res;
            }
            Island& isl = *w.islands_[iid.v];
            std::uint32_t found_iron = 0;
            std::uint32_t found_salt = 0;
            std::uint32_t found_gold = 0;
            std::uint32_t found_gems = 0;
            std::uint32_t found_marble = 0;
            std::optional<TileXY> iron_xy, salt_xy, gold_xy, gems_xy, marble_xy;
            for (OreObject& ore : isl.ore_objects) {
                if (radius_limited) {
                    const std::int32_t dx = ore.x - px;
                    const std::int32_t dy = ore.y - py;
                    if (dx * dx + dy * dy > 8 * 8) {
                        continue;
                    }
                }
                auto it = std::lower_bound(ore.discovered.begin(), ore.discovered.end(), cmd.issuer);
                if (it != ore.discovered.end() && *it == cmd.issuer) {
                    continue;
                }
                ore.discovered.insert(it, cmd.issuer);
                const auto* ft = w.types_->find_figure_type(ore.type);
                const std::string_view ware = (ft != nullptr) ? std::string_view(ft->ware) : "";
                if (ware.find("SALZ") != std::string_view::npos || ore.type == 1562u ||
                    ore.type == 1538u) {
                    if (!salt_xy) salt_xy = TileXY{ore.x, ore.y};
                    ++found_salt;
                } else if (ware.find("EDELSTEIN") != std::string_view::npos || ore.type == 1563u) {
                    if (!gems_xy) gems_xy = TileXY{ore.x, ore.y};
                    ++found_gems;
                } else if (ware.find("MAMOR") != std::string_view::npos ||
                           ware.find("MARMOR") != std::string_view::npos || ore.type == 1564u) {
                    if (!marble_xy) marble_xy = TileXY{ore.x, ore.y};
                    ++found_marble;
                } else if (ware.find("GOLD") != std::string_view::npos || ore.type == 1561u) {
                    if (!gold_xy) gold_xy = TileXY{ore.x, ore.y};
                    ++found_gold;
                } else {
                    if (!iron_xy) iron_xy = TileXY{ore.x, ore.y};
                    ++found_iron;
                }
            }
            const std::uint32_t found_any =
                found_iron + found_salt + found_gold + found_gems + found_marble;
            auto emit_ore_notice = [&](std::uint32_t code, std::optional<TileXY> spot) {
                SimEvent ev;
                ev.kind = SimEventKind::Notice;
                ev.tick = w.clock_.tick();
                ev.player = cmd.issuer;
                ev.code = code;
                ev.x = spot ? spot->x : px;
                ev.y = spot ? spot->y : py;
                w.host_events_.push(ev);
            };
            if (found_any > 0u) {
                if (found_iron > 0u) emit_ore_notice(0x0AE1u, iron_xy);
                if (found_salt > 0u) emit_ore_notice(0x0AE2u, salt_xy);
                if (found_gold > 0u) emit_ore_notice(0x0AE3u, gold_xy);
                if (found_gems > 0u) emit_ore_notice(0x0AE4u, gems_xy);
                if (found_marble > 0u) emit_ore_notice(0x0AE5u, marble_xy);
            } else {
                emit_ore_notice(0x0AE0u, std::nullopt);
            }
            return res;
        }

        if (raw.type == kWireShipCannons) {
            if (bytes.size() != 12) {
                res.status = Reject::BadValue;
                return res;
            }
            const FigureId ship_id{static_cast<std::uint64_t>(formats::u32_le(bytes, 0)) |
                                   (static_cast<std::uint64_t>(formats::u32_le(bytes, 4)) << 32)};
            const std::int32_t delta = static_cast<std::int32_t>(formats::u32_le(bytes, 8));
            if (delta == 0 || delta < -64 || delta > 64) {
                res.status = Reject::BadValue;
                return res;
            }
            auto sit = w.figures_.by_id.find(ship_id);
            if (sit == w.figures_.by_id.end() || sit->second >= w.figures_.list.slots.size() ||
                !w.figures_.list.slots[sit->second].has_value()) {
                res.status = Reject::UnknownFigure;
                return res;
            }
            Figure& ship = *w.figures_.list.slots[sit->second];
            if (ship.owner != cmd.issuer || !ship.nav.has_value() ||
                ship.expiry_stamp.has_value()) {
                res.status = Reject::BadValue;
                return res;
            }
            const std::uint32_t max_c = ship_max_cannons(*w.types_, ship.kind);
            if (max_c == 0u) {
                res.status = Reject::Unsupported;
                return res;
            }
            // Locate nearest friendly Shipyard (HE primary) or Kontor within 12 tiles of the ship
            // (preferring one with cannon stock when arming, or free storage space when disarming).
            const GoodsId kShipCannonGood = kGoodsShipCannons; // KANONESHIP
            const std::int32_t shx = tile_of_q8(ship.pos.x);
            const std::int32_t shy = tile_of_q8(ship.pos.y);
            City* dock_city = nullptr;
            std::int32_t best_d2 = 145;
            bool best_ready = false;
            for (auto& iopt : w.islands_) {
                if (!iopt.has_value()) continue;
                for (auto& copt : iopt->cities) {
                    if (!copt.has_value() || copt->owner != cmd.issuer) continue;
                    std::int32_t city_d2 = 145;
                    for (const auto& list : copt->index.lists) {
                        for (const auto& bs : list.slots) {
                            if (bs.has_value() &&
                                (bs->type.v == kTypeSmallShipyard ||
                                 bs->type.v == kTypeLargeShipyard ||
                                 bs->type.v == 1302u || bs->type.v == 1304u ||
                                 bs->type.v == 1306u)) {
                                const std::int32_t dx = bs->x - shx;
                                const std::int32_t dy = bs->y - shy;
                                const std::int32_t d2 = dx * dx + dy * dy;
                                if (d2 <= 144 && d2 < city_d2) {
                                    city_d2 = d2;
                                }
                            }
                        }
                    }
                    if (city_d2 <= 144) {
                        const bool ready =
                            (delta > 0)
                                ? (kShipCannonGood < copt->stock.stock.size() &&
                                   copt->stock.stock[kShipCannonGood] >= kTon)
                                : (copt->stock.free_88(kShipCannonGood) >= kTon);
                        if (dock_city == nullptr || (ready && !best_ready) ||
                            (ready == best_ready && city_d2 < best_d2)) {
                            dock_city = &*copt;
                            best_d2 = city_d2;
                            best_ready = ready;
                        }
                    }
                }
            }
            if (dock_city == nullptr) {
                res.status = Reject::UnknownCity;
                return res;
            }
            if (delta > 0) {
                if (ship.cargo_88 >= max_c) {
                    res.status = Reject::BadValue;
                    return res;
                }
                const std::uint32_t want =
                    std::min<std::uint32_t>(static_cast<std::uint32_t>(delta), max_c - ship.cargo_88);
                const bool free_arm = w.rules_.free_build_cheat ||
                                      (w.players_.find(cmd.issuer) != nullptr &&
                                       w.players_.find(cmd.issuer)->free_build);
                if (!free_arm) {
                    if (kShipCannonGood >= dock_city->stock.stock.size() ||
                        dock_city->stock.stock[kShipCannonGood] < want * kTon) {
                        res.status = Reject::CannotAfford;
                        return res;
                    }
                    dock_city->stock.stock[kShipCannonGood] -= want * kTon;
                }
                ship.cargo_88 += want;
            } else {
                if (ship.cargo_88 == 0u) {
                    res.status = Reject::BadValue;
                    return res;
                }
                const std::uint32_t abs_delta = 0u - static_cast<std::uint32_t>(delta);
                const std::uint32_t free_tons =
                    static_cast<std::uint32_t>(dock_city->stock.free_88(kShipCannonGood) / kTon);
                const std::uint32_t drop =
                    std::min<std::uint32_t>(std::min<std::uint32_t>(abs_delta, ship.cargo_88),
                                            free_tons);
                if (drop == 0u) {
                    res.status = Reject::BadValue;
                    return res;
                }
                ship.cargo_88 -= drop;
                (void)dock_city->stock.add(kShipCannonGood, drop * kTon);
            }
            return res;
        }

        if (raw.type == kWireSetCityTax) {
            // AI-FIN-1: the owner sets (or clears) one city's tax column. Entries of cities
            // that are gone or changed hands are dropped on the way, so the table stays small.
            if (bytes.size() != 9) {
                res.status = Reject::BadValue;
                return res;
            }
            const CityRef cref{IslandId{formats::u32_le(bytes, 0)},
                               CityNo{formats::u32_le(bytes, 4)}};
            const std::uint8_t column = bytes[8];
            if (column != CityTaxTable::kClear && column >= w.config_.economy.tax_count) {
                res.status = Reject::BadValue;
                return res;
            }
            if (!cref.island.valid() || cref.island.v >= w.islands_.size() ||
                !w.islands_[cref.island.v].has_value()) {
                res.status = Reject::UnknownIsland;
                return res;
            }
            const City* city = w.islands_[cref.island.v]->city(cref.city);
            if (city == nullptr) {
                res.status = Reject::UnknownCity;
                return res;
            }
            if (city->owner != cmd.issuer) {
                res.status = Reject::NotCityOwner;
                return res;
            }
            auto& table = w.extensions_.city_taxes;
            std::erase_if(table.cities, [&](const CityTax& e) {
                if (e.island >= w.islands_.size() || !w.islands_[e.island].has_value()) {
                    return true;
                }
                const City* c = w.islands_[e.island]->city(CityNo{e.city});
                return c == nullptr || c->owner.v != e.owner;
            });
            if (column != CityTaxTable::kClear &&
                table.find(cref.island.v, cref.city.v) == nullptr &&
                table.cities.size() >= kCityTaxesMaxEntries) {
                res.status = Reject::ListFull;
                return res;
            }
            table.set(cref.island.v, cref.city.v, cmd.issuer.v, column);
            return res;
        }

        if (raw.type == kWireSetRoadAccess || raw.type == kWireSetGolondrina) {
            if (bytes.size() != 1 || bytes[0] > 1u) {
                res.status = Reject::BadValue;
                return res;
            }
            if (w.config_.multiplayer && cmd.issuer != w.config_.host_player) {
                res.status = Reject::UnknownIssuer;
                return res;
            }
            if (raw.type == kWireSetGolondrina) {
                w.extensions_.golondrina.enabled = bytes[0];
            } else {
                w.extensions_.road_access_rules.any_side = bytes[0];
            }
            return res;
        }

        if (raw.type == kWireRenameCity) {
            if (bytes.size() < 9) {
                res.status = Reject::BadValue;
                return res;
            }
            const CityRef cref{IslandId{formats::u32_le(bytes, 0)},
                               CityNo{formats::u32_le(bytes, 4)}};
            const std::size_t nlen = bytes[8];
            if (bytes.size() != 9 + nlen) {
                res.status = Reject::BadValue;
                return res;
            }
            std::string raw_name;
            raw_name.reserve(nlen);
            for (std::size_t i = 0; i < nlen; ++i) {
                raw_name.push_back(static_cast<char>(bytes[9 + i]));
            }
            const std::string clean = sanitize_custom_name(raw_name);
            if (clean.empty()) {
                res.status = Reject::BadValue;
                return res;
            }
            if (!cref.island.valid() || cref.island.v >= w.islands_.size() ||
                !w.islands_[cref.island.v].has_value()) {
                res.status = Reject::UnknownIsland;
                return res;
            }
            City* city = w.islands_[cref.island.v]->city(cref.city);
            if (city == nullptr) {
                res.status = Reject::UnknownCity;
                return res;
            }
            if (city->owner != cmd.issuer) {
                res.status = Reject::NotCityOwner;
                return res;
            }
            city->name = clean;
            return res;
        }

        if (raw.type == kWireRenameShip) {
            if (bytes.size() < 9) {
                res.status = Reject::BadValue;
                return res;
            }
            const FigureId sid{static_cast<std::uint64_t>(formats::u32_le(bytes, 0)) |
                               (static_cast<std::uint64_t>(formats::u32_le(bytes, 4)) << 32)};
            const std::size_t nlen = bytes[8];
            if (bytes.size() != 9 + nlen) {
                res.status = Reject::BadValue;
                return res;
            }
            std::string raw_name;
            raw_name.reserve(nlen);
            for (std::size_t i = 0; i < nlen; ++i) {
                raw_name.push_back(static_cast<char>(bytes[9 + i]));
            }
            const std::string clean = sanitize_custom_name(raw_name);
            if (clean.empty()) {
                res.status = Reject::BadValue;
                return res;
            }
            Figure* ship = find_figure(w.figures_, sid);
            if (ship == nullptr || ship->expiry_stamp.has_value() || !ship->nav.has_value()) {
                res.status = Reject::UnknownFigure;
                return res;
            }
            if (ship->owner != cmd.issuer) {
                res.status = Reject::NotShipOwner;
                return res;
            }
            auto& table = w.extensions_.figure_names;
            std::erase_if(table.figures, [&](const FigureName& e) {
                const Figure* f = find_figure(w.figures_, FigureId{e.figure});
                return f == nullptr || f->expiry_stamp.has_value();
            });
            if (table.find(sid.v) == nullptr && table.figures.size() >= kFigureNamesMaxEntries) {
                res.status = Reject::ListFull;
                return res;
            }
            table.set(sid.v, clean);
            return res;
        }

        if (raw.type == kWireSetPriceTier) {
            const bool is_host = (cmd.issuer.v == 0u) || (cmd.issuer == w.config_.host_player);
            if (bytes.size() != 1 || !is_host) {
                res.status = Reject::BadValue;
                return res;
            }
            const std::uint32_t tier = bytes[0];
            if (tier >= w.config_.economy.tax_count) {
                res.status = Reject::BadValue;
                return res;
            }
            w.settings_.prop10 = tier;
            return res;
        }

        if (raw.type == kWireDiscoverIsland) {
            if (bytes.size() != 4) {
                res.status = Reject::BadValue;
                return res;
            }
            const IslandId iid{formats::u32_le(bytes, 0)};
            if (!iid.valid() || iid.v >= w.islands_.size() || !w.islands_[iid.v].has_value()) {
                res.status = Reject::UnknownIsland;
                return res;
            }
            Island& isl = *w.islands_[iid.v];
            auto it = std::lower_bound(isl.players_present.begin(), isl.players_present.end(),
                                       cmd.issuer);
            if (it == isl.players_present.end() || *it != cmd.issuer) {
                isl.players_present.insert(it, cmd.issuer);
            }
            for (auto& c_opt : isl.cities) {
                if (!c_opt) {
                    continue;
                }
                auto cit = std::lower_bound(c_opt->player_mask.begin(), c_opt->player_mask.end(),
                                            cmd.issuer);
                if (cit == c_opt->player_mask.end() || *cit != cmd.issuer) {
                    c_opt->player_mask.insert(cit, cmd.issuer);
                }
            }
            return res;
        }

        if (raw.type == kWireDisembarkScout) {
            if (bytes.size() != 16) {
                res.status = Reject::BadValue;
                return res;
            }
            const FigureId ship_id{static_cast<std::uint64_t>(formats::u32_le(bytes, 0)) |
                                   (static_cast<std::uint64_t>(formats::u32_le(bytes, 4)) << 32)};
            const std::int32_t tx = static_cast<std::int32_t>(formats::u32_le(bytes, 8));
            const std::int32_t ty = static_cast<std::int32_t>(formats::u32_le(bytes, 12));
            auto sit = w.figures_.by_id.find(ship_id);
            if (sit == w.figures_.by_id.end() || sit->second >= w.figures_.list.slots.size() ||
                !w.figures_.list.slots[sit->second].has_value()) {
                res.status = Reject::UnknownFigure;
                return res;
            }
            Figure& ship = *w.figures_.list.slots[sit->second];
            if (ship.owner != cmd.issuer || !ship.nav.has_value() ||
                ship.expiry_stamp.has_value()) {
                res.status = Reject::BadValue;
                return res;
            }
            Figure* scout = nullptr;
            Figure* mule = nullptr;
            std::vector<Figure*> embarked_soldiers;
            for (const Slot si : w.figures_.non_wildlife_slots) {
                auto& slot = w.figures_.list.slots[si];
                if (!slot || slot->expiry_stamp.has_value() || slot->owner != cmd.issuer ||
                    slot->parent != ship_id) {
                    continue;
                }
                if (slot->kind == 717u && scout == nullptr) {
                    scout = &*slot;
                } else if (slot->kind != 718u) {
                    embarked_soldiers.push_back(&*slot);
                }
            }
            if (scout != nullptr || !embarked_soldiers.empty()) {
                if (scout != nullptr) {
                    for (const Slot si : w.figures_.non_wildlife_slots) {
                        auto& slot = w.figures_.list.slots[si];
                        if (slot && !slot->expiry_stamp.has_value() && slot->kind == 718u &&
                            slot->parent == scout->id) {
                            mule = &*slot;
                            break;
                        }
                    }
                }
                const std::int32_t ship_tx = tile_of_q8(ship.pos.x);
                const std::int32_t ship_ty = tile_of_q8(ship.pos.y);
                std::int32_t sx = ship_tx;
                std::int32_t sy = ship_ty;
                if (tx != 0 || ty != 0) {
                    const std::int64_t rdx = static_cast<std::int64_t>(tx) - ship_tx;
                    const std::int64_t rdy = static_cast<std::int64_t>(ty) - ship_ty;
                    if (rdx * rdx + rdy * rdy >
                        kDisembarkTargetRangeTiles * kDisembarkTargetRangeTiles) {
                        res.status = Reject::BadValue;
                        return res;
                    }
                    sx = tx;
                    sy = ty;
                }
                auto find_shore_spot = [&](std::int32_t center_x, std::int32_t center_y,
                                           int max_rad, bool strict_walk) -> std::optional<TileXY> {
                    for (int rad = 0; rad <= max_rad; ++rad) {
                        for (int dy = -rad; dy <= rad; ++dy) {
                            for (int dx = -rad; dx <= rad; ++dx) {
                                if (std::max(std::abs(dx), std::abs(dy)) != rad) {
                                    continue;
                                }
                                if (dx * dx + dy * dy > max_rad * max_rad) {
                                    continue;
                                }
                                const std::int32_t cx = center_x + dx;
                                const std::int32_t cy = center_y + dy;
                                const Island* isl = w.island_at(cx, cy);
                                if (isl == nullptr) {
                                    continue;
                                }
                                if (strict_walk) {
                                    if (tile_walkable_land(*isl, *w.types_, w.config_, cx, cy,
                                                           false, false)) {
                                        return TileXY{cx, cy};
                                    }
                                    continue;
                                }
                                const auto vg = VertexGrid::of(*isl);
                                if (!vg.ok()) {
                                    continue;
                                }
                                const auto h = vg.at(cx, cy);
                                const Slot ti = isl->tile_index(cx, cy);
                                if (h && *h >= 32u && ti != kNoSlot &&
                                    (isl->tiles.walk_mask(ti) & 0x1ffu) != 0x1ffu &&
                                    isl->tiles.walk_code(ti) != 3u) {
                                    return TileXY{cx, cy};
                                }
                            }
                        }
                    }
                    return std::nullopt;
                };
                std::optional<TileXY> land_spot =
                    find_shore_spot(sx, sy, kDisembarkAutoRangeTiles, true);
                if (!land_spot) {
                    land_spot = find_shore_spot(sx, sy, kDisembarkAutoRangeTiles, false);
                }
                if (!land_spot) {
                    res.status = Reject::TerrainRefused;
                    return res;
                }
                if (scout != nullptr) {
                    const Player* spl = w.players_.find(scout->owner);
                    const FigureIndexKey scout_before = capture_figure_index_key(*scout);
                    if (scout->hp == 0u) {
                        scout->hp = compute_land_unit_max_hp(scout->kind, spl);
                    }
                    scout->parent = FigureId{};
                    scout->state_word &= ~kAboardStateBits;
                    scout->crew_slot.reset();
                    scout->job = kJobScoutPatrol;
                    scout->pos = FixedPos{land_spot->x * 256 + 128, land_spot->y * 256 + 128};
                    scout->stamp = static_cast<std::uint16_t>(w.clock_.tick());
                    scout->transport.step = TransportStep::Load;
                    scout->transport.wait = kManualMoveSentinel;
                    scout->transport.route.clear();
                    scout->transport.next = 0u;
                    scout->transport.along = 0u;
                    sync_figure_index(w.figures_, *scout, scout_before);
                    if (mule != nullptr) {
                        const FigureIndexKey mule_before = capture_figure_index_key(*mule);
                        if (mule->hp == 0u) {
                            mule->hp = compute_land_unit_max_hp(mule->kind, spl);
                        }
                        mule->parent = FigureId{};
                        mule->state_word &= ~kAboardStateBits;
                        mule->job = kJobScoutMule;
                        mule->home = BuildingId{};
                        mule->home_counter = static_cast<std::uint32_t>(scout->id.v & 0xFFFFFFFFu);
                        mule->cargo_88 = static_cast<std::uint32_t>(scout->id.v >> 32);
                        mule->pos = FixedPos{land_spot->x * 256 + 48, land_spot->y * 256 + 48};
                        mule->stamp = static_cast<std::uint16_t>(w.clock_.tick());
                        mule->transport.step = TransportStep::Load;
                        mule->transport.route.clear();
                        mule->transport.next = 0u;
                        mule->transport.along = 0u;
                        sync_figure_index(w.figures_, *mule, mule_before);
                    }
                }
                // Collect distinct walkable land tiles around land_spot so >4 disembarked
                // soldiers spread cleanly on dry walkable ground rather than spilling into water.
                std::vector<TileXY> landing_tiles;
                landing_tiles.push_back(*land_spot);
                if (const Island* lisl = w.island_at(land_spot->x, land_spot->y); lisl != nullptr) {
                    if (lisl->index.v < w.islands_.size() && w.islands_[lisl->index.v].has_value()) {
                        Island& mut_isl = *w.islands_[lisl->index.v];
                        auto pit = std::lower_bound(mut_isl.players_present.begin(),
                                                    mut_isl.players_present.end(), cmd.issuer);
                        if (pit == mut_isl.players_present.end() || *pit != cmd.issuer) {
                            mut_isl.players_present.insert(pit, cmd.issuer);
                        }
                        for (auto& c_opt : mut_isl.cities) {
                            if (!c_opt) continue;
                            auto cit = std::lower_bound(c_opt->player_mask.begin(),
                                                        c_opt->player_mask.end(), cmd.issuer);
                            if (cit == c_opt->player_mask.end() || *cit != cmd.issuer) {
                                c_opt->player_mask.insert(cit, cmd.issuer);
                            }
                        }
                    }
                    for (int rad = 1; rad <= 4 && landing_tiles.size() < embarked_soldiers.size(); ++rad) {
                        for (int dy = -rad; dy <= rad && landing_tiles.size() < embarked_soldiers.size(); ++dy) {
                            for (int dx = -rad; dx <= rad && landing_tiles.size() < embarked_soldiers.size(); ++dx) {
                                if (std::max(std::abs(dx), std::abs(dy)) != rad) continue;
                                const TileXY cand{land_spot->x + dx, land_spot->y + dy};
                                if (tile_walkable_land(*lisl, *w.types_, w.config_, cand.x, cand.y,
                                                       false, false)) {
                                    landing_tiles.push_back(cand);
                                }
                            }
                        }
                    }
                }
                std::size_t spread = 0u;
                for (Figure* sold : embarked_soldiers) {
                    const FigureIndexKey sold_before = capture_figure_index_key(*sold);
                    const TileXY dst = landing_tiles[spread % landing_tiles.size()];
                    const std::int32_t sub = static_cast<std::int32_t>(spread / landing_tiles.size());
                    const std::int32_t ox = ((sub % 2) * 64) - 32;
                    const std::int32_t oy = (((sub / 2) % 2) * 64) - 32;
                    ++spread;
                    if (sold->hp == 0u) {
                        sold->hp = compute_land_unit_max_hp(sold->kind, w.players_.find(sold->owner));
                    }
                    sold->parent = FigureId{};
                    sold->state_word &= ~kAboardStateBits;
                    sold->crew_slot.reset();
                    sold->job = kJobSoldierPatrol;
                    sold->pos = FixedPos{dst.x * 256 + 128 + ox, dst.y * 256 + 128 + oy};
                    sold->stamp = static_cast<std::uint16_t>(w.clock_.tick());
                    sold->transport.step = TransportStep::Load;
                    sold->transport.wait = kManualMoveSentinel;
                    sold->transport.route.clear();
                    sold->transport.next = 0u;
                    sold->transport.along = 0u;
                    sync_figure_index(w.figures_, *sold, sold_before);
                }
                return res;
            }
            const std::int32_t shx = tile_of_q8(ship.pos.x);
            const std::int32_t shy = tile_of_q8(ship.pos.y);
            const std::int64_t board_d2 =
                static_cast<std::int64_t>(kBoardRangeTiles) * kBoardRangeTiles;
            std::int64_t best_scout_d2 = board_d2 + 1LL;
            for (const Slot si : w.figures_.non_wildlife_slots) {
                auto& slot = w.figures_.list.slots[si];
                if (!slot || slot->expiry_stamp.has_value() || slot->owner != cmd.issuer ||
                    slot->parent.valid() || slot->kind != 717u) {
                    continue;
                }
                const std::int64_t dx = static_cast<std::int64_t>(tile_of_q8(slot->pos.x)) - shx;
                const std::int64_t dy = static_cast<std::int64_t>(tile_of_q8(slot->pos.y)) - shy;
                const std::int64_t d2 = dx * dx + dy * dy;
                if (d2 <= board_d2 && d2 < best_scout_d2) {
                    best_scout_d2 = d2;
                    scout = &*slot;
                }
            }
            std::vector<Figure*> nearby_soldiers;
            for (const Slot si : w.figures_.non_wildlife_slots) {
                auto& slot = w.figures_.list.slots[si];
                if (!slot || slot->expiry_stamp.has_value() || slot->owner != cmd.issuer ||
                    slot->parent.valid() || slot->nav.has_value() ||
                    slot->job != kJobSoldierPatrol) {
                    continue;
                }
                const std::int64_t dx = static_cast<std::int64_t>(tile_of_q8(slot->pos.x)) - shx;
                const std::int64_t dy = static_cast<std::int64_t>(tile_of_q8(slot->pos.y)) - shy;
                if (dx * dx + dy * dy <= board_d2) {
                    nearby_soldiers.push_back(&*slot);
                }
            }
            if (scout == nullptr && nearby_soldiers.empty()) {
                res.status = Reject::UnknownFigure;
                return res;
            }
            std::uint8_t next_slot = 0u;
            if (scout != nullptr) {
                for (const Slot si : w.figures_.non_wildlife_slots) {
                    auto& slot = w.figures_.list.slots[si];
                    if (slot && !slot->expiry_stamp.has_value() && slot->kind == 718u) {
                        const std::uint64_t linked =
                            static_cast<std::uint64_t>(slot->home_counter) |
                            (static_cast<std::uint64_t>(slot->cargo_88) << 32);
                        if (linked == scout->id.v) {
                            mule = &*slot;
                            break;
                        }
                    }
                }
                const FigureIndexKey scout_before = capture_figure_index_key(*scout);
                scout->parent = ship_id;
                scout->crew_slot = next_slot++;
                scout->job = 0u;
                scout->pos = ship.pos;
                scout->transport.step = TransportStep::Start;
                scout->transport.wait = 0u;
                scout->transport.route.clear();
                scout->transport.next = 0u;
                scout->transport.along = 0u;
                sync_figure_index(w.figures_, *scout, scout_before);
                if (mule != nullptr) {
                    const FigureIndexKey mule_before = capture_figure_index_key(*mule);
                    mule->parent = scout->id;
                    mule->job = 0u;
                    mule->home = BuildingId{};
                    mule->home_counter = 0u;
                    mule->cargo_88 = 0u;
                    mule->pos = ship.pos;
                    mule->transport.step = TransportStep::Start;
                    mule->transport.wait = 0u;
                    mule->transport.route.clear();
                    mule->transport.next = 0u;
                    mule->transport.along = 0u;
                    sync_figure_index(w.figures_, *mule, mule_before);
                }
            }
            const auto* ship_ft = w.types_->find_figure_type(ship.kind);
            const std::uint32_t max_crew_slots =
                (ship_ft != nullptr && ship_ft->nav.has_value() && ship_ft->nav->hold_count_b > 0u)
                    ? ship_ft->nav->hold_count_b
                    : 3u;
            for (Figure* sold : nearby_soldiers) {
                if (next_slot >= max_crew_slots) {
                    break;
                }
                const FigureIndexKey sold_before = capture_figure_index_key(*sold);
                sold->parent = ship_id;
                sold->crew_slot = next_slot++;
                sold->job = 0u;
                sold->pos = ship.pos;
                sold->transport.step = TransportStep::Start;
                sold->transport.wait = 0u;
                sold->transport.route.clear();
                sold->transport.next = 0u;
                sold->transport.along = 0u;
                sync_figure_index(w.figures_, *sold, sold_before);
            }
            return res;
        }

        if (raw.type == kWireMoveLandUnit) {
            if (bytes.size() != 16) {
                res.status = Reject::BadValue;
                return res;
            }
            const FigureId unit_id{static_cast<std::uint64_t>(formats::u32_le(bytes, 0)) |
                                   (static_cast<std::uint64_t>(formats::u32_le(bytes, 4)) << 32)};
            const std::int32_t tx = static_cast<std::int32_t>(formats::u32_le(bytes, 8));
            const std::int32_t ty = static_cast<std::int32_t>(formats::u32_le(bytes, 12));
            auto uit = w.figures_.by_id.find(unit_id);
            if (uit == w.figures_.by_id.end() || uit->second >= w.figures_.list.slots.size() ||
                !w.figures_.list.slots[uit->second].has_value()) {
                res.status = Reject::UnknownFigure;
                return res;
            }
            Figure& unit = *w.figures_.list.slots[uit->second];
            const bool movable_unit = (unit.kind == 717u || unit.job == kJobScoutPatrol ||
                                       unit.job == kJobSoldierPatrol);
            if (unit.owner != cmd.issuer || unit.expiry_stamp.has_value() ||
                unit.nav.has_value() || unit.parent.valid() || !movable_unit) {
                res.status = Reject::BadValue;
                return res;
            }
            const Island* isl = w.island_at(tile_of_q8(unit.pos.x), tile_of_q8(unit.pos.y));
            if (isl == nullptr) {
                res.status = Reject::OutOfIsland;
                return res;
            }
            const TileRect r = isl->rect();
            if (r.w == 0u || r.h == 0u) {
                res.status = Reject::OutOfIsland;
                return res;
            }
            auto route = find_land_unit_path(*isl, *w.types_, w.config_, unit.pos, tx, ty,
                                             &w.land_paths_.for_island(isl->index));
            if (route.size() < 2u) {
                res.status = Reject::TerrainRefused;
                return res;
            }
            unit.transport.route = std::move(route);
            unit.transport.next = 1u;
            unit.transport.along = 0u;
            unit.transport.step = TransportStep::ToSource;
            unit.transport.wait = kManualMoveSentinel;
            unit.stamp = static_cast<std::uint16_t>(w.clock_.tick());
            const FixedPos& first_wp = unit.transport.route[1];
            unit.dir16 = dir16_from_delta(static_cast<std::int64_t>(first_wp.x) - unit.pos.x,
                                          static_cast<std::int64_t>(first_wp.y) - unit.pos.y);
            return res;
        }

        if (raw.type == kWireResearch) {
            if (bytes.size() != 4) {
                res.status = Reject::BadValue;
                return res;
            }
            const std::uint32_t rid = formats::u32_le(bytes, 0);
            Player* pl = w.players_.find(cmd.issuer);
            if (pl == nullptr) {
                res.status = Reject::UnknownIssuer;
                return res;
            }
            if (rid == 0 || rid >= pl->research.state.size()) {
                res.status = Reject::BadIndex;
                return res;
            }
            const ResearchSpec* spec = find_research_spec(rid);
            if (spec == nullptr) {
                res.status = Reject::BadIndex;
                return res;
            }
            if (pl->research.researched(rid)) {
                return res; // Already researched (idempotent)
            }
            auto reconcile_player_costs = [&]() {
                for (auto& iopt : w.islands_) {
                    if (!iopt.has_value()) continue;
                    for (auto& copt : iopt->cities) {
                        if (!copt.has_value() || copt->owner != cmd.issuer) continue;
                        std::uint64_t civil = 0u;
                        std::uint64_t military = 0u;
                        bool ok = true;
                        for (const auto& list : copt->index.lists) {
                            for (const auto& slot : list.slots) {
                                if (!slot.has_value()) continue;
                                const BuildingType* bt = w.types_->find(slot->type);
                                if (bt == nullptr) continue;
                                const auto bc = building_cost(*w.types_, *bt, *slot, pl);
                                if (!bc.ok()) {
                                    ok = false;
                                    break;
                                }
                                if (bc.value().kind == 1u) {
                                    civil += bc.value().amount;
                                } else {
                                    military += bc.value().amount;
                                }
                            }
                            if (!ok) break;
                        }
                        if (ok) {
                            copt->accounts.civil_cost = civil;
                            copt->accounts.military_cost = military;
                        }
                    }
                }
            };
            if (pl->free_build || w.rules_.free_build_cheat) {
                pl->research.state[rid] |= 0x03u;
                if (rid < pl->research.progress.size()) {
                    pl->research.progress[rid] = 0x0A00u;
                }
                sync_research_unlocks(*pl);
                reconcile_player_costs();
                SimEvent ev;
                ev.kind = SimEventKind::Notice;
                ev.tick = w.clock_.tick();
                ev.player = cmd.issuer;
                ev.code = 0xAE50u;
                w.host_events_.push(ev);
                return res;
            }
            // Clicking an already-queued tech cancels it (plus any queued techs depending on it)
            // and refunds both gold and city knowledge cleanly.
            auto& rq = w.extensions_.research_queue.entries;
            auto owned_queue_entry = [&](const QueuedResearch& qe) -> City* {
                if (qe.island.v >= w.islands_.size() || !w.islands_[qe.island.v].has_value()) {
                    return nullptr;
                }
                Island& qisl = *w.islands_[qe.island.v];
                if (qe.city.v >= qisl.cities.size() || !qisl.cities[qe.city.v].has_value()) {
                    return nullptr;
                }
                City& qc = *qisl.cities[qe.city.v];
                return qc.owner == cmd.issuer ? &qc : nullptr;
            };
            bool already_queued_own = false;
            for (const auto& qe : rq) {
                if (qe.research_id == rid && owned_queue_entry(qe) != nullptr) {
                    already_queued_own = true;
                    break;
                }
            }
            if (already_queued_own) {
                std::vector<std::uint8_t> cancel_ids{static_cast<std::uint8_t>(rid)};
                bool grew = true;
                while (grew) {
                    grew = false;
                    for (const auto& qe : rq) {
                        if (owned_queue_entry(qe) == nullptr) continue;
                        if (std::find(cancel_ids.begin(), cancel_ids.end(), qe.research_id) !=
                            cancel_ids.end()) {
                            continue;
                        }
                        const ResearchSpec* dep = find_research_spec(qe.research_id);
                        if (dep != nullptr &&
                            ((dep->pre1 != 0 &&
                              std::find(cancel_ids.begin(), cancel_ids.end(), dep->pre1) !=
                                  cancel_ids.end()) ||
                             (dep->pre2 != 0 &&
                              std::find(cancel_ids.begin(), cancel_ids.end(), dep->pre2) !=
                                  cancel_ids.end()))) {
                            cancel_ids.push_back(qe.research_id);
                            grew = true;
                        }
                    }
                }
                std::vector<QueuedResearch> kept;
                kept.reserve(rq.size());
                for (const auto& qe : rq) {
                    City* qc = owned_queue_entry(qe);
                    if (qc != nullptr &&
                        std::find(cancel_ids.begin(), cancel_ids.end(), qe.research_id) !=
                            cancel_ids.end()) {
                        if (const ResearchSpec* cs = find_research_spec(qe.research_id)) {
                            pl->money += cs->cost_gold;
                            const std::uint32_t ref_k = std::uint32_t{cs->cost_knowledge} << 8;
                            qc->knowledge_q8 = std::min(
                                qc->knowledge_cap_q8 > 0u ? qc->knowledge_cap_q8
                                                          : (qc->knowledge_q8 + ref_k),
                                qc->knowledge_q8 + ref_k);
                        }
                    } else {
                        kept.push_back(qe);
                    }
                }
                rq = std::move(kept);
                return res;
            }

            // Prerequisites are satisfied if already researched, currently researching, OR already
            // queued ahead in one of this player's cities.
            auto prereq_ready = [&](std::uint8_t pre) -> bool {
                if (pre == 0u || pl->research.researched(pre)) {
                    return true;
                }
                if (!w.rules_.forestry_claim_hygiene) {
                    return false;
                }
                for (const auto& isl : w.islands_) {
                    if (!isl.has_value()) continue;
                    for (const auto& c : isl->cities) {
                        if (c.has_value() && c->owner == cmd.issuer &&
                            c->active_research_id == pre) {
                            return true;
                        }
                    }
                }
                for (const auto& qe : rq) {
                    if (qe.research_id == pre && owned_queue_entry(qe) != nullptr) {
                        return true;
                    }
                }
                return false;
            };
            if (!prereq_ready(spec->pre1) || !prereq_ready(spec->pre2)) {
                res.status = Reject::BadValue;
                return res;
            }
            const std::int64_t cost_gold = spec->cost_gold;
            const std::uint32_t need_know_q8 = std::uint32_t{spec->cost_knowledge} << 8;
            bool any_facility = false;
            bool any_idle = false;
            City* best_idle = nullptr;
            IslandId best_idle_isl{};
            City* best_busy = nullptr;
            IslandId best_busy_isl{};
            std::size_t best_busy_qlen = 1000u;
            for (auto& isl : w.islands_) {
                if (!isl.has_value()) {
                    continue;
                }
                for (auto& c : isl->cities) {
                    if (!c.has_value() || c->owner != cmd.issuer) {
                        continue;
                    }
                    if (c->active_research_id == rid) {
                        return res; // Already in progress in this city
                    }
                    bool city_school = false;
                    bool city_univ = false;
                    for (const auto& list : c->index.lists) {
                        for (const auto& bs : list.slots) {
                            if (!bs.has_value()) {
                                continue;
                            }
                            const BuildingType* bt = w.types_->find(bs->type);
                            if ((bt != nullptr && bt->prodtype == 72u) || bs->type.v == 1346u) {
                                city_school = true;
                            } else if ((bt != nullptr && bt->prodtype == 73u) ||
                                       bs->type.v == 1379u) {
                                city_univ = true;
                            }
                        }
                    }
                    const bool city_ok =
                        spec->requires_university ? city_univ : (city_school || city_univ);
                    if (!city_ok) {
                        continue;
                    }
                    any_facility = true;
                    if (c->active_research_id == 0) {
                        any_idle = true;
                        if (best_idle == nullptr || c->knowledge_q8 > best_idle->knowledge_q8) {
                            best_idle = &*c;
                            best_idle_isl = isl->index;
                        }
                    } else if (w.rules_.forestry_claim_hygiene) {
                        std::size_t qlen = 0u;
                        for (const auto& qe : rq) {
                            if (qe.island == isl->index && qe.city == c->number) {
                                ++qlen;
                            }
                        }
                        const bool has_k = (c->knowledge_q8 >= need_know_q8);
                        const bool prev_has_k =
                            (best_busy != nullptr && best_busy->knowledge_q8 >= need_know_q8);
                        if (best_busy == nullptr || (has_k && !prev_has_k) ||
                            (has_k == prev_has_k &&
                             (qlen < best_busy_qlen ||
                              (qlen == best_busy_qlen &&
                               c->knowledge_q8 > best_busy->knowledge_q8)))) {
                            best_busy = &*c;
                            best_busy_isl = isl->index;
                            best_busy_qlen = qlen;
                        }
                    }
                }
            }
            if (!any_facility) {
                res.status = Reject::BadValue;
                return res;
            }
            // Prefer an idle city with enough knowledge, else queue in a busy city with enough
            // knowledge (or fallback to best_idle/best_busy to return InsufficientKnowledge).
            const bool prereqs_done_now =
                (spec->pre1 == 0 || pl->research.researched(spec->pre1)) &&
                (spec->pre2 == 0 || pl->research.researched(spec->pre2));
            City* chosen = nullptr;
            IslandId chosen_isl{};
            bool must_queue = !prereqs_done_now;
            if (!must_queue && best_idle != nullptr && best_idle->knowledge_q8 >= need_know_q8) {
                chosen = best_idle;
                chosen_isl = best_idle_isl;
            } else if (best_busy != nullptr && best_busy->knowledge_q8 >= need_know_q8) {
                chosen = best_busy;
                chosen_isl = best_busy_isl;
                must_queue = true;
            } else if (best_idle != nullptr) {
                chosen = best_idle;
                chosen_isl = best_idle_isl;
            } else if (best_busy != nullptr) {
                chosen = best_busy;
                chosen_isl = best_busy_isl;
                must_queue = true;
            }
            if (chosen == nullptr || (!w.rules_.forestry_claim_hygiene && !any_idle)) {
                res.status = Reject::BadValue;
                return res;
            }
            if (pl->money < cost_gold) {
                res.status = Reject::CannotAfford;
                return res;
            }
            if (chosen->knowledge_q8 < need_know_q8) {
                res.status = Reject::InsufficientKnowledge;
                return res;
            }
            pl->money -= cost_gold;
            chosen->knowledge_q8 -= need_know_q8;
            if (w.rules_.forestry_claim_hygiene) {
                if (must_queue || chosen->active_research_id != 0) {
                    rq.push_back(QueuedResearch{chosen_isl, chosen->number,
                                                static_cast<std::uint8_t>(rid)});
                    SimEvent ev;
                    ev.kind = SimEventKind::Notice;
                    ev.tick = w.clock_.tick();
                    ev.player = cmd.issuer;
                    ev.code = 0xAE4Fu;
                    ev.x = static_cast<std::int32_t>(rid);
                    w.host_events_.push(ev);
                    return res;
                }
                chosen->active_research_id = static_cast<std::uint8_t>(rid);
                chosen->research_stamp = static_cast<std::uint16_t>(w.clock_.tick());
                if (rid < pl->research.progress.size()) {
                    pl->research.progress[rid] = 0u;
                }
                SimEvent ev;
                ev.kind = SimEventKind::Notice;
                ev.tick = w.clock_.tick();
                ev.player = cmd.issuer;
                ev.code = 0xAE4Fu; // Research started (5.0s timer via tick_city_research)
                w.host_events_.push(ev);
            } else {
                pl->research.state[rid] |= 0x03u;
                if (rid < pl->research.progress.size()) {
                    pl->research.progress[rid] = 0x0A00u;
                }
                sync_research_unlocks(*pl);
                reconcile_player_costs();
                SimEvent ev;
                ev.kind = SimEventKind::Notice;
                ev.tick = w.clock_.tick();
                ev.player = cmd.issuer;
                ev.code = 0xAE50u;
                w.host_events_.push(ev);
            }
            return res;
        }

        if (raw.type == kWireUpgradeWarehouse) {
            if (bytes.size() != 8) {
                res.status = Reject::BadValue;
                return res;
            }
            const CityRef cref{IslandId{formats::u32_le(bytes, 0)},
                               CityNo{formats::u32_le(bytes, 4)}};
            if (!cref.island.valid() || cref.island.v >= w.islands_.size() ||
                !w.islands_[cref.island.v].has_value()) {
                res.status = Reject::UnknownIsland;
                return res;
            }
            Island& isl = *w.islands_[cref.island.v];
            City* city = isl.city(cref.city);
            if (city == nullptr) {
                res.status = Reject::UnknownCity;
                return res;
            }
            if (city->owner != cmd.issuer) {
                res.status = Reject::NotCityOwner;
                return res;
            }
            Player* pl = w.players_.find(cmd.issuer);
            if (pl == nullptr) {
                res.status = Reject::UnknownIssuer;
                return res;
            }
            // Reject paid warehouse shortcut in strict Parity play (S-10): Classic/Parity relies
            // on the HE market-building count table; Enhanced retains the transparent paid option.
            const bool free_mode = pl->free_build || w.rules_.free_build_cheat;
            if (!w.rules_.forestry_claim_hygiene && !free_mode) {
                res.status = Reject::BadValue;
                return res;
            }
            constexpr std::uint32_t kMaxWarehouseCap = 500u * kTon;
            if (city->stock.capacity >= kMaxWarehouseCap) {
                res.status = Reject::BadValue;
                return res;
            }
            // Matches HE Nova Warehouse upgrade cost (350g + 12t Wood + 5t Tools)
            const std::int64_t up_gold = 350;
            const std::uint32_t up_wood = 12u * kTon;
            const std::uint32_t up_tools = 5u * kTon;
            if (!free_mode) {
                if (pl->money < up_gold ||
                    (kGoodsWood < city->stock.stock.size() &&
                     city->stock.stock[kGoodsWood] < up_wood) ||
                    (kGoodsTools < city->stock.stock.size() &&
                     city->stock.stock[kGoodsTools] < up_tools)) {
                    res.status = Reject::CannotAfford;
                    return res;
                }
                pl->money -= up_gold;
                if (kGoodsWood < city->stock.stock.size()) {
                    city->stock.stock[kGoodsWood] -= up_wood;
                }
                if (kGoodsTools < city->stock.stock.size()) {
                    city->stock.stock[kGoodsTools] -= up_tools;
                }
            }
            const std::uint32_t cap_before_t = city->stock.capacity / kTon;
            city->stock.capacity = std::min(kMaxWarehouseCap, city->stock.capacity + 50u * kTon);
            const std::uint32_t cap_after_t = city->stock.capacity / kTon;
            const std::uint32_t delta_t =
                cap_after_t > cap_before_t ? (cap_after_t - cap_before_t) : 0u;
            SimEvent ev;
            ev.kind = SimEventKind::Notice;
            ev.tick = w.clock_.tick();
            ev.player = cmd.issuer;
            ev.x = static_cast<std::int32_t>(delta_t);
            ev.y = static_cast<std::int32_t>(cap_after_t);
            ev.order_id = free_mode ? 0u : static_cast<std::uint64_t>(up_gold);
            ev.code = 0xAE54u; // Warehouse expanded (actual delta_t / cap_after_t / paid gold)
            w.host_events_.push(ev);
            return res;
        }

        if (raw.type == kWireScoutCargo) {
            // The scout's load for main markets, from or to the nearest own ship in reach, else an
            // own warehouse or main market on the island.
            if (bytes.size() != 9 || bytes[8] > 1u) {
                res.status = Reject::BadValue;
                return res;
            }
            const FigureId id{static_cast<std::uint64_t>(formats::u32_le(bytes, 0)) |
                              (static_cast<std::uint64_t>(formats::u32_le(bytes, 4)) << 32)};
            Figure* scout = find_figure(w.figures_, id);
            if (scout == nullptr) {
                res.status = Reject::UnknownFigure;
                return res;
            }
            const BuildingType* market = w.types_->find(TypeId{kTypeMarket});
            if (scout->owner != cmd.issuer || !Founding::is_landed_scout(*scout) ||
                market == nullptr) {
                res.status = Reject::BadValue;
                return res;
            }
            const std::int64_t reach = std::int64_t{kDisembarkAutoRangeTiles} * 256;
            Figure* ship = nullptr;
            std::int64_t best = reach * reach + 1;
            for (auto& slot : w.figures_.list.slots) {
                if (!slot || slot->owner != cmd.issuer || !slot->nav || slot->expiry_stamp) {
                    continue;
                }
                const std::int64_t dx = std::int64_t{slot->pos.x} - scout->pos.x;
                const std::int64_t dy = std::int64_t{slot->pos.y} - scout->pos.y;
                if (dx * dx + dy * dy < best) {
                    best = dx * dx + dy * dy;
                    ship = &*slot;
                }
            }
            City* city = nullptr;
            const std::int32_t sx = tile_of_q8(scout->pos.x), sy = tile_of_q8(scout->pos.y);
            if (Island* isl = w.island_at(sx, sy); isl != nullptr && ship == nullptr) {
                for (auto& c : isl->cities) {
                    if (!c || c->owner != cmd.issuer) {
                        continue;
                    }
                    for (const auto& b : c->index.lists[w.config_.layout.roles.market_list].slots) {
                        if (b && std::abs(b->x - sx) <= kDisembarkAutoRangeTiles &&
                            std::abs(b->y - sy) <= kDisembarkAutoRangeTiles) {
                            city = &*c;
                        }
                    }
                }
            }
            if (ship == nullptr && city == nullptr) {
                res.status = Reject::OutOfRange;
                return res;
            }
            std::uint64_t moved = 0;
            const auto put = [](std::vector<ShipHold>& holds, GoodsId goods, std::uint64_t amount,
                                bool grow) {
                for (const bool same : {true, false}) {
                    for (ShipHold& h : holds) {
                        if (same ? (h.goods == goods && h.amount_88 > 0u) : h.amount_88 == 0u) {
                            h.goods = goods;
                            const std::uint64_t room =
                                std::uint64_t{50u} * kTon - std::min<std::uint64_t>(
                                                                std::uint64_t{50u} * kTon, h.amount_88);
                            const auto n = std::min(amount, room);
                            h.amount_88 += n;
                            amount -= n;
                            if (h.amount_88 == 0u) {
                                h.goods = 0;
                            }
                            if (amount == 0u) {
                                return amount;
                            }
                        }
                    }
                }
                if (grow) {
                    holds.push_back({goods, amount});
                    amount = 0;
                }
                return amount;
            };
            if (bytes[8] == 1u) {
                // Enough for five main markets.
                for (const CostEntry& cost : market->cost_goods) {
                    std::uint64_t have = 0;
                    for (const ShipHold& h : scout->holds) {
                        have += h.goods == cost.goods ? h.amount_88 : 0u;
                    }
                    const std::uint64_t full = std::uint64_t{cost.amount_88} * 5u;
                    std::uint64_t want = full > have ? full - have : 0u;
                    std::uint64_t got = 0;
                    if (ship != nullptr) {
                        for (ShipHold& h : ship->holds) {
                            if (h.goods == cost.goods && want > got) {
                                const auto n = std::min(h.amount_88, want - got);
                                h.amount_88 -= n;
                                got += n;
                                if (h.amount_88 == 0u) {
                                    h.goods = 0;
                                }
                            }
                        }
                    } else {
                        got = std::min<std::uint64_t>(want, city->stock.stock[cost.goods]);
                        city->stock.stock[cost.goods] -= static_cast<std::uint32_t>(got);
                    }
                    if (got > 0u) {
                        static_cast<void>(put(scout->holds, cost.goods, got, true));
                        moved += got;
                    }
                }
            } else {
                for (ShipHold& h : scout->holds) {
                    if (h.amount_88 == 0u) {
                        continue;
                    }
                    std::uint64_t left = 0;
                    if (ship != nullptr) {
                        left = put(ship->holds, h.goods, h.amount_88, false);
                    } else {
                        const auto n = std::min<std::uint64_t>(h.amount_88, city->stock.free_88(h.goods));
                        static_cast<void>(city->stock.credit(h.goods, n));
                        left = h.amount_88 - n;
                    }
                    moved += h.amount_88 - left;
                    h.amount_88 = left;
                    if (left == 0u) {
                        h.goods = 0;
                    }
                }
            }
            if (moved == 0u) {
                res.status = bytes[8] == 1u ? Reject::StockShort : Reject::HoldsFull;
            }
            return res;
        }

        if (raw.type == kWireDismissUnit) {
            if (bytes.size() != 8) {
                res.status = Reject::BadValue;
                return res;
            }
            const FigureId unit_id{static_cast<std::uint64_t>(formats::u32_le(bytes, 0)) |
                                   (static_cast<std::uint64_t>(formats::u32_le(bytes, 4)) << 32)};
            auto uit = w.figures_.by_id.find(unit_id);
            if (uit == w.figures_.by_id.end() || uit->second >= w.figures_.list.slots.size() ||
                !w.figures_.list.slots[uit->second].has_value()) {
                res.status = Reject::UnknownFigure;
                return res;
            }
            const Figure& u = *w.figures_.list.slots[uit->second];
            const bool land_dismissible =
                !u.nav.has_value() && !u.parent.valid() &&
                (u.job == kJobScoutPatrol || u.job == kJobSoldierPatrol);
            bool ship_dismissible = false;
            if (u.nav.has_value() && !u.parent.valid() && !u.freight.has_value()) {
                const bool empty_holds = std::all_of(
                    u.holds.begin(), u.holds.end(),
                    [](const ShipHold& h) { return h.amount_88 == 0u; });
                const auto cit = w.figures_.children.find(u.id);
                const bool no_crew = (cit == w.figures_.children.end() || cit->second.empty());
                ship_dismissible = empty_holds && no_crew;
            }
            if (u.owner != cmd.issuer || u.expiry_stamp.has_value() ||
                (!land_dismissible && !ship_dismissible)) {
                res.status = Reject::BadValue;
                return res;
            }
            FigureId paired_mule;
            if (u.kind == 717u) {
                for (const auto& slot : w.figures_.list.slots) {
                    if (slot && !slot->expiry_stamp.has_value() && slot->kind == 718u) {
                        const std::uint64_t linked =
                            static_cast<std::uint64_t>(slot->home_counter) |
                            (static_cast<std::uint64_t>(slot->cargo_88) << 32);
                        if (linked == unit_id.v) {
                            paired_mule = slot->id;
                            break;
                        }
                    }
                }
            }
            // The crew of a war machine goes with it.
            if (const auto crew = w.figures_.children.find(unit_id);
                crew != w.figures_.children.end()) {
                for (const FigureId child : std::vector<FigureId>(crew->second)) {
                    (void)remove_figure(w.figures_, child);
                }
            }
            (void)remove_figure(w.figures_, unit_id);
            if (paired_mule.valid()) {
                (void)remove_figure(w.figures_, paired_mule);
            }
            return res;
        }

        if (raw.type == kWireTraderAction) {
            if (bytes.size() != 21) {
                res.status = Reject::BadValue;
                return res;
            }
            const auto kind = static_cast<TraderActionPayload::Kind>(bytes[0]);
            const FigureId ship_id{static_cast<std::uint64_t>(formats::u32_le(bytes, 1)) |
                                   (static_cast<std::uint64_t>(formats::u32_le(bytes, 5)) << 32)};
            const CityRef cref{IslandId{formats::u32_le(bytes, 9)}, CityNo{formats::u32_le(bytes, 13)}};
            const std::uint32_t aux = formats::u32_le(bytes, 17);
            Player* ven = w.players_.find(cmd.issuer);
            if (ven == nullptr || ven->kind != 16u || ven->state != PlayerState::Alive) {
                res.status = Reject::UnknownIssuer;
                return res;
            }
            auto get_pool = [](std::uint32_t f, unsigned shift) -> std::uint32_t {
                return (f >> shift) & 0xFFu;
            };
            auto set_pool = [](std::uint32_t& f, unsigned shift, std::uint32_t val) {
                f = (f & ~(0xFFu << shift)) | (std::min<std::uint32_t>(val, 255u) << shift);
            };
            auto ship_free_for = [](const Figure& sh, GoodsId g) -> std::uint32_t {
                std::uint32_t free_t = 0u;
                for (const ShipHold& h : sh.holds) {
                    if (h.goods == 0u || h.amount_88 == 0u) {
                        free_t += 40u;
                    } else if (h.goods == g && h.amount_88 < 40u * kTon) {
                        free_t += static_cast<std::uint32_t>((40u * kTon - h.amount_88) / kTon);
                    }
                }
                return free_t;
            };
            auto add_ship_cargo = [](Figure& sh, GoodsId g, std::uint32_t tons) -> std::uint32_t {
                std::uint32_t rem = tons;
                for (ShipHold& h : sh.holds) {
                    if (rem == 0u) break;
                    if (h.goods == g && h.amount_88 < 40u * kTon) {
                        const std::uint32_t room =
                            static_cast<std::uint32_t>((40u * kTon - h.amount_88) / kTon);
                        const std::uint32_t take = std::min(rem, room);
                        h.amount_88 += static_cast<std::uint64_t>(take) * kTon;
                        rem -= take;
                    }
                }
                for (ShipHold& h : sh.holds) {
                    if (rem == 0u) break;
                    if (h.goods == 0u || h.amount_88 == 0u) {
                        const std::uint32_t take = std::min<std::uint32_t>(rem, 40u);
                        h.goods = g;
                        h.amount_88 = static_cast<std::uint64_t>(take) * kTon;
                        rem -= take;
                    }
                }
                return tons - rem;
            };
            auto take_ship_cargo = [](Figure& sh, GoodsId g, std::uint32_t tons) -> std::uint32_t {
                std::uint32_t rem = tons;
                for (ShipHold& h : sh.holds) {
                    if (rem == 0u) break;
                    if (h.goods == g && h.amount_88 >= kTon) {
                        const std::uint32_t avail = static_cast<std::uint32_t>(h.amount_88 / kTon);
                        const std::uint32_t take = std::min(rem, avail);
                        h.amount_88 -= static_cast<std::uint64_t>(take) * kTon;
                        if (h.amount_88 == 0u) h.goods = 0u;
                        rem -= take;
                    }
                }
                return tons - rem;
            };
            auto count_ship_cargo = [](const Figure& sh, GoodsId g) -> std::uint32_t {
                std::uint32_t total = 0u;
                for (const ShipHold& h : sh.holds) {
                    if (h.goods == g) total += static_cast<std::uint32_t>(h.amount_88 / kTon);
                }
                return total;
            };

            if (kind == TraderActionPayload::Kind::PoolAccrual) {
                // HE CHandelCompPlayer::slot[14] treasury floor + tier histogram pool accrual
                if (ven->money < 6467) {
                    ven->money = add_money_saturating(ven->money, 1375);
                }
                std::array<std::uint32_t, 5> tier_players{};
                for (const auto& ps : w.players_.slots) {
                    if (!ps.has_value() || ps->state != PlayerState::Alive) continue;
                    if (ps->kind == 14u || ps->kind == 15u || ps->kind == 16u) continue;
                    const std::uint32_t f = ps->flags;
                    const std::uint32_t tier = ((f >> 5) & 1u) + ((f >> 12) & 1u) +
                                               ((f >> 18) & 1u) + ((f >> 24) & 1u);
                    ++tier_players[std::min<std::uint32_t>(tier, 4u)];
                }
                std::uint32_t tools_pool = get_pool(ven->flags_a0, kVenToolsPoolShift);
                std::uint32_t iron_pool = get_pool(ven->flags_a0, kVenIronPoolShift);
                if (tools_pool < 47u) {
                    tools_pool += 5u * tier_players[0] + 7u * tier_players[1] + 4u * tier_players[2];
                }
                if (iron_pool < 29u) {
                    iron_pool += 2u * tier_players[1] + 3u * tier_players[2] + 2u * tier_players[3];
                }
                set_pool(ven->flags_a0, kVenToolsPoolShift, tools_pool);
                set_pool(ven->flags_a0, kVenIronPoolShift, iron_pool);
                return res;
            }

            if (kind == TraderActionPayload::Kind::SetPort) {
                Figure* sh = find_figure(w.figures_, ship_id);
                if (sh == nullptr || sh->owner != cmd.issuer || !sh->nav.has_value()) {
                    res.status = Reject::UnknownFigure;
                    return res;
                }
                sh->home_counter = aux;
                return res;
            }

            if (kind == TraderActionPayload::Kind::SpawnShip) {
                if (aux == kGolondrinaKind && !w.allow_golondrina()) {
                    res.status = Reject::Unsupported;
                    return res;
                }
                std::uint32_t ven_ships = 0u;
                for (const auto& sl : w.figures_.list.slots) {
                    if (sl.has_value() && !sl->expiry_stamp.has_value() && !sl->parent.valid() &&
                        sl->nav.has_value() && sl->owner == cmd.issuer) {
                        ++ven_ships;
                    }
                }
                if (ven_ships >= 5u) {
                    res.status = Reject::Occupied;
                    return res;
                }
                const auto* ft = w.types_->find_figure_type(aux);
                if (ft == nullptr || !ft->nav.has_value()) {
                    res.status = Reject::UnknownType;
                    return res;
                }
                const WorldTileSource nav_wts(
                    w, ship_route_terrain_options(w.rules_.forestry_claim_hygiene));
                const std::int32_t ww = static_cast<std::int32_t>(w.settings_.world_width);
                const std::int32_t wh = static_cast<std::int32_t>(w.settings_.world_height);
                std::int32_t sx = std::clamp<std::int32_t>(8, 4, std::max(5, ww - 5));
                std::int32_t sy = std::clamp<std::int32_t>(8, 4, std::max(5, wh - 5));
                bool found = false;
                for (int r = 0; r <= 24 && !found; ++r) {
                    for (int dy = -r; dy <= r && !found; ++dy) {
                        for (int dx = -r; dx <= r && !found; ++dx) {
                            if (std::max(std::abs(dx), std::abs(dy)) != r) continue;
                            const std::int32_t cx = sx + dx;
                            const std::int32_t cy = sy + dy;
                            if (cx < 4 || cy < 4 || cx + 4 >= ww || cy + 4 >= wh) continue;
                            if (nav_wts.tile_is_water(cx, cy) && w.island_at(cx, cy) == nullptr) {
                                sx = cx;
                                sy = cy;
                                found = true;
                            }
                        }
                    }
                }
                const std::size_t hold_slots =
                    ft->nav->hold_count_a > 0u ? static_cast<std::size_t>(ft->nav->hold_count_a) : 6u;
                const std::uint32_t init_cannons =
                    std::min<std::uint32_t>(2u, ship_max_cannons(*w.types_, aux));
                if (!found && cref.island.v < w.islands_.size() && w.islands_[cref.island.v]) {
                    const Island& isl = *w.islands_[cref.island.v];
                    const City* c = isl.city(cref.city);
                    const Building* harbor = nullptr;
                    if (c != nullptr) {
                        for (const auto& list : c->index.lists) {
                            for (const auto& bs : list.slots) {
                                if (bs.has_value() &&
                                    (bs->type.v == 1302u || bs->type.v == 1304u || bs->type.v == 1306u)) {
                                    harbor = &*bs;
                                    break;
                                }
                            }
                            if (harbor != nullptr) break;
                        }
                    }
                    res.status = spawn_ship_at_harbor(w, isl, cmd.issuer, aux, *ft, hold_slots,
                                                      init_cannons, harbor, /*on_stocks=*/false);
                    return res;
                }
                Figure fig;
                fig.id = FigureId{w.ids_.next_figure++};
                fig.kind = aux;
                fig.owner = cmd.issuer;
                fig.pos = FixedPos{sx * 256 + 128, sy * 256 + 128};
                fig.born = static_cast<std::uint32_t>(w.clock_.tick());
                fig.stamp = static_cast<std::uint16_t>(w.clock_.tick());
                fig.holds.resize(hold_slots);
                std::uint32_t tools_pool = get_pool(ven->flags_a0, kVenToolsPoolShift);
                if (tools_pool > 0u) {
                    const std::uint32_t seed_t = std::min<std::uint32_t>(tools_pool, 12u);
                    fig.holds[0] = ShipHold{41u, seed_t * kTon};
                    set_pool(ven->flags_a0, kVenToolsPoolShift, tools_pool - seed_t);
                }
                fig.cargo_88 = init_cannons;
                NavMotion nm = make_nav_motion(fig.pos, static_cast<std::uint16_t>(w.clock_.tick()));
                nm.health = ft->nav->max_hp > 0u ? ft->nav->max_hp : 100u;
                fig.nav = std::move(nm);
                if (add_figure(w.figures_, std::move(fig), w.config_, w.rules_) == kNoSlot) {
                    res.status = Reject::BadValue;
                }
                return res;
            }

            if (kind == TraderActionPayload::Kind::DockedTrade) {
                Figure* sh = find_figure(w.figures_, ship_id);
                if (sh == nullptr || sh->owner != cmd.issuer || !sh->nav.has_value()) {
                    res.status = Reject::UnknownFigure;
                    return res;
                }
                if (cref.island.v >= w.islands_.size() || !w.islands_[cref.island.v].has_value()) {
                    res.status = Reject::UnknownCity;
                    return res;
                }
                Island& isl = *w.islands_[cref.island.v];
                City* city = isl.city(cref.city);
                if (city == nullptr) {
                    res.status = Reject::UnknownCity;
                    return res;
                }
                Player* partner = w.players_.find(city->owner);
                if (partner == nullptr || partner->state != PlayerState::Alive ||
                    partner->kind == 14u || partner->kind == 15u ||
                    diplomacy_at_war(w.players_, cmd.issuer, city->owner)) {
                    res.status = Reject::BadValue;
                    return res;
                }
                // U-06 / Review #7: Authoritative arrival + full dock-range validation — ship must
                // hold an unconsumed matching arrival key for this port, be stationary, and satisfy
                // BOTH footprint range AND city-owned berth outline (`ship_in_warehouse_dock_range`).
                const std::uint16_t expected_key = static_cast<std::uint16_t>(
                    (((cref.island.v + 1u) & 0xFFu) << 8) | (cref.city.v & 0xFFu));
                const std::uint16_t active_key =
                    static_cast<std::uint16_t>(sh->home_counter & 0xFFFFu);
                if (active_key != expected_key || sh->nav->order.has_value()) {
                    res.status = Reject::BadValue;
                    return res;
                }
                bool in_kontor_range = false;
                for (const auto& list : city->index.lists) {
                    for (const auto& bs : list.slots) {
                        if (!bs.has_value() ||
                            (bs->type.v != 1302u && bs->type.v != 1304u && bs->type.v != 1306u)) {
                            continue;
                        }
                        if (const auto* wht = w.types_->find(bs->type)) {
                            if (ai_detail::ship_in_warehouse_dock_range(
                                    isl, *city, *bs, *wht, w.rules_.cargo, sh->pos)) {
                                in_kontor_range = true;
                                break;
                            }
                        }
                    }
                    if (in_kontor_range) {
                        break;
                    }
                }
                if (!in_kontor_range) {
                    res.status = Reject::BadValue;
                    return res;
                }

                // Stage 1: Global demand scan across all other non-Native/non-Pirate cities (HE 0)
                const std::size_t ngoods = city->stock.stock.size();
                std::vector<std::uint32_t> wanted_tons(ngoods, 0u);
                for (const auto& oisl : w.islands_) {
                    if (!oisl.has_value()) continue;
                    for (const auto& oc : oisl->cities) {
                        if (!oc.has_value()) continue;
                        if (oisl->index == cref.island && oc->number == cref.city) continue;
                        const Player* op = w.players_.find(oc->owner);
                        if (op == nullptr || op->kind == 14u || op->kind == 15u ||
                            diplomacy_at_war(w.players_, cmd.issuer, oc->owner)) {
                            continue;
                        }
                        if (oc->trade_lists.empty()) continue;
                        for (const TradeEntry& te : oc->trade_lists[0]) {
                            if (te.goods == 0u || te.goods >= ngoods || te.price == 0u) continue;
                            const std::uint32_t cur = oc->stock.stock[te.goods];
                            if (cur >= te.amount_88) continue;
                            const std::uint32_t deficit = (te.amount_88 - cur) / kTon;
                            if (deficit < 3u) continue;
                            const std::uint64_t bp =
                                ai_detail::base_trade_price(*w.types_, te.goods, oisl->climate);
                            if (static_cast<std::uint64_t>(te.price) * 100u <= bp * 80u) continue;
                            const std::uint32_t w_city = std::min<std::uint32_t>(
                                23u, static_cast<std::uint32_t>(
                                         (static_cast<std::uint64_t>(deficit) * te.price) /
                                         std::max<std::uint64_t>(1u, bp)));
                            wanted_tons[te.goods] += w_city;
                        }
                    }
                }

                struct TradeLeg {
                    GoodsId g = 0u;
                    std::uint32_t tons = 0u;
                    std::uint64_t gold = 0u;
                    bool player_sold = false;
                };
                std::vector<TradeLeg> trade_legs;
                const std::uint64_t u64_max = std::numeric_limits<std::uint64_t>::max();
                auto record_leg = [&](GoodsId g, std::uint32_t tons, std::uint64_t gold,
                                      bool player_sold) {
                    for (TradeLeg& leg : trade_legs) {
                        if (leg.g == g && leg.player_sold == player_sold) {
                            leg.tons += tons;
                            leg.gold += gold;
                            return;
                        }
                    }
                    trade_legs.push_back(TradeLeg{g, tons, gold, player_sold});
                };

                // Authentic Venetian merchant staple assortment (Hides, Wool, Leather, Cloth, Wood,
                // Bricks, Salt, Alcohol, Tobacco, Spices) so Free Traders relieve real trade
                // bottlenecks when players offer fair/above-average prices, even if no AI has excess.
                static constexpr std::array<GoodsId, 10> kVenMerchantStaples = {
                    18u, 9u, 27u, 33u, 42u, 43u, 28u, 29u, 30u, 31u};
                auto is_ven_staple = [&](GoodsId g) -> bool {
                    return std::find(kVenMerchantStaples.begin(), kVenMerchantStaples.end(), g) !=
                           kVenMerchantStaples.end();
                };

                // Stage 2: SELL cargo from ship to foreign Kontor BUY offers (HE 0)
                if (!city->trade_lists.empty()) {
                    for (const TradeEntry& te : city->trade_lists[0]) {
                        const std::uint64_t bp =
                            ai_detail::base_trade_price(*w.types_, te.goods, isl.climate);
                        std::uint32_t onboard = count_ship_cargo(*sh, te.goods);
                        bool wholesale_supply = false;
                        // If a player posts an active BUY offer at >= base price for a Venetian
                        // merchant staple (e.g. Hides 18, Wool 9, Leather 27, Cloth 33) and this
                        // vessel didn't already carry it (e.g. from an earlier voyage/save),
                        // allow a deterministic moderate merchant consignment per visit!
                        if (onboard == 0u && is_ven_staple(te.goods) && te.price >= bp &&
                            ship_free_for(*sh, te.goods) > 0u) {
                            const std::uint64_t mroll = det_mix(
                                sh->id.v ^ (static_cast<std::uint64_t>(isl.index.v) << 16),
                                static_cast<std::uint64_t>(city->number.v) ^
                                    (static_cast<std::uint64_t>(te.goods) << 8),
                                (w.clock().tick() / 30000u) ^ 0x7E4E1503ULL);
                            // Higher price (>100% base) increases merchant availability (70%..90%).
                            const std::uint32_t avail_pct =
                                (static_cast<std::uint64_t>(te.price) * 100u >= bp * 115u) ? 90u
                                                                                           : 72u;
                            if ((mroll % 100u) < avail_pct) {
                                onboard = std::min<std::uint32_t>(
                                    ship_free_for(*sh, te.goods),
                                    static_cast<std::uint32_t>(6u + ((mroll >> 8) % 10u)));
                                wholesale_supply = true;
                            }
                        }
                        const std::uint32_t qty = ai_detail::free_trader_buy_quote_tons(
                            *city, *partner, onboard, te, bp);
                        if (qty == 0u) continue;
                        const std::uint32_t taken =
                            wholesale_supply ? qty : take_ship_cargo(*sh, te.goods, qty);
                        if (taken == 0u) continue;
                        city->stock.stock[te.goods] += taken * kTon;
                        const std::uint64_t cost =
                            static_cast<std::uint64_t>(taken) * static_cast<std::uint64_t>(te.price);
                        if (!partner->free_build) {
                            partner->money = add_money_saturating(partner->money, -static_cast<std::int64_t>(cost));
                        }
                        ven->money = add_money_saturating(ven->money, static_cast<std::int64_t>(cost));
                        if (cost <= u64_max - city->accounts.trade_purchases) {
                            city->accounts.trade_purchases += cost;
                        }
                        record_leg(te.goods, taken, cost, /*player_sold=*/false);
                    }
                }

                // Stage 3: BUY goods from foreign Kontor SELL offers for relay (HE 0)
                if (city->trade_lists.size() > 1u) {
                    for (const TradeEntry& te : city->trade_lists[1]) {
                        if (te.goods == 0u || te.goods >= ngoods || te.price == 0u) continue;
                        if (wanted_tons[te.goods] < 4u) continue;
                        const std::uint32_t cur = city->stock.stock[te.goods];
                        if (cur <= te.amount_88) continue;
                        const std::uint32_t surplus = (cur - te.amount_88) / kTon;
                        if (surplus == 0u) continue;
                        const std::uint64_t bp =
                            ai_detail::base_trade_price(*w.types_, te.goods, isl.climate);
                        if (static_cast<std::uint64_t>(te.price) * 100u >= bp * 120u) {
                            continue; // Strictly < 120% base price required
                        }
                        const std::uint32_t free_h = ship_free_for(*sh, te.goods);
                        if (free_h == 0u) continue;
                        const std::uint32_t raw_q =
                            std::min({surplus, wanted_tons[te.goods], free_h});
                        // Inverse price elasticity
                        std::uint32_t qty = std::min<std::uint32_t>(
                            surplus, static_cast<std::uint32_t>(
                                         (static_cast<std::uint64_t>(raw_q) * bp) /
                                         std::max<std::uint64_t>(1u, te.price)));
                        if (ven->money < static_cast<std::int64_t>(te.price)) {
                            qty = 0u;
                        } else {
                            qty = std::min<std::uint32_t>(
                                qty, static_cast<std::uint32_t>(ven->money / te.price));
                        }
                        if (qty == 0u) continue;
                        const std::uint32_t loaded = add_ship_cargo(*sh, te.goods, qty);
                        if (loaded == 0u) continue;
                        city->stock.stock[te.goods] -= loaded * kTon;
                        const std::uint64_t rev =
                            static_cast<std::uint64_t>(loaded) * static_cast<std::uint64_t>(te.price);
                        partner->money = add_money_saturating(partner->money, static_cast<std::int64_t>(rev));
                        ven->money = add_money_saturating(ven->money, -static_cast<std::int64_t>(rev));
                        if (rev <= u64_max - city->accounts.trade_sales) {
                            city->accounts.trade_sales += rev;
                        }
                        record_leg(te.goods, loaded, rev, /*player_sold=*/true);
                    }
                }

                // Stage 4: Inject Tools (41) & Iron (15) from Venetian pools onto ship (HE state 1)
                {
                    std::uint32_t num_ven_ships = 0u;
                    for (const auto& sl : w.figures_.list.slots) {
                        if (sl.has_value() && !sl->expiry_stamp.has_value() && !sl->parent.valid() &&
                            sl->nav.has_value() && sl->owner == cmd.issuer) {
                            ++num_ven_ships;
                        }
                    }
                    bool ven_has_city = false;
                    for (const auto& oisl : w.islands_) {
                        if (!oisl.has_value()) continue;
                        for (const auto& oc : oisl->cities) {
                            if (oc.has_value() && oc->owner == cmd.issuer) {
                                ven_has_city = true;
                                break;
                            }
                        }
                    }
                    const std::uint32_t div =
                        std::max<std::uint32_t>(1u, (ven_has_city ? 2u : 1u) * num_ven_ships);
                    std::uint32_t tools_pool = get_pool(ven->flags_a0, kVenToolsPoolShift);
                    std::uint32_t iron_pool = get_pool(ven->flags_a0, kVenIronPoolShift);
                    const std::uint32_t tools_q = tools_pool / div;
                    const std::uint32_t iron_q = iron_pool / div;
                    if (tools_q > 0u) {
                        const std::uint32_t free_t = ship_free_for(*sh, 41u);
                        if (free_t > 23u) {
                            const std::uint32_t loaded =
                                add_ship_cargo(*sh, 41u, std::min(tools_q, free_t));
                            tools_pool -= std::min(tools_pool, loaded);
                        }
                    }
                    if (iron_q > 0u) {
                        const std::uint32_t free_i = ship_free_for(*sh, 15u);
                        if (free_i > 27u) {
                            const std::uint32_t loaded =
                                add_ship_cargo(*sh, 15u, std::min(iron_q, free_i));
                            iron_pool -= std::min(iron_pool, loaded);
                        }
                    }
                    set_pool(ven->flags_a0, kVenToolsPoolShift, tools_pool);
                    set_pool(ven->flags_a0, kVenIronPoolShift, iron_pool);
                    // Stage 4B: Stock up to 2 globally demanded merchant staples (Hides, Wool,
                    // Leather, Cloth, Salt, etc.) into spare holds for upcoming port visits.
                    std::uint32_t stocked_kinds = 0u;
                    const std::uint64_t epoch = w.clock().tick() / 30000u;
                    for (std::size_t si = 0u;
                         si < kVenMerchantStaples.size() && stocked_kinds < 2u; ++si) {
                        const GoodsId g = kVenMerchantStaples
                            [(si + static_cast<std::size_t>(epoch + sh->id.v)) %
                             kVenMerchantStaples.size()];
                        if (g >= ngoods) continue;
                        std::uint32_t dem = wanted_tons[g];
                        if (!city->trade_lists.empty()) {
                            for (const TradeEntry& te : city->trade_lists[0]) {
                                if (te.goods == g && city->stock.stock[g] < te.amount_88) {
                                    dem += (te.amount_88 - city->stock.stock[g]) / kTon;
                                }
                            }
                        }
                        if (dem < 3u || count_ship_cargo(*sh, g) >= 12u) continue;
                        const std::uint32_t free_g = ship_free_for(*sh, g);
                        if (free_g < 6u) continue;
                        const std::uint32_t load_q =
                            std::min<std::uint32_t>({free_g, dem, 14u});
                        if (add_ship_cargo(*sh, g, load_q) > 0u) {
                            ++stocked_kinds;
                        }
                    }
                }

                // Stage 5: Economic-Aid Rescue BUY (HE 0 + 0)
                if (city->trade_lists.size() > 1u) {
                    const std::uint32_t diff =
                        w.settings_.prop10 == 0u ? 2u : (w.settings_.prop10 == 1u ? 1u : 0u);
                    const std::uint32_t pf = partner->flags;
                    const int tier_idx = (pf <= 0x10u) ? 0
                                         : (pf <= 0x800u) ? 1
                                         : (pf <= 0x20000u) ? 2
                                         : (pf <= 0x800000u) ? 3
                                                             : 4;
                    static constexpr int kAidBase[3][5] = {
                        {2, 1, 0, 0, 0}, // Hard
                        {4, 3, 2, 1, 0}, // Medium
                        {5, 4, 3, 2, 1}, // Easy
                    };
                    int aid_level = kAidBase[diff][tier_idx];
                    if (partner->money <= 0) {
                        aid_level += (diff == 2u ? 2 : 1);
                    }
                    const std::int64_t net_bal =
                        static_cast<std::int64_t>(city->accounts.sales) -
                        static_cast<std::int64_t>(city->accounts.civil_cost +
                                                  city->accounts.military_cost);
                    if (net_bal < -60 && diff > 0u) {
                        aid_level += (diff == 2u ? 2 : 1);
                    }
                    if (aid_level > 0) {
                        static constexpr std::uint32_t kAidMaxTons[8] = {5,  10, 20, 25,
                                                                         30, 35, 40, 50};
                        const std::uint32_t max_t =
                            kAidMaxTons[std::min<int>(aid_level, 7)];
                        for (const TradeEntry& te : city->trade_lists[1]) {
                            if (te.goods == 0u || te.goods >= ngoods || te.price == 0u) continue;
                            const std::uint32_t cur = city->stock.stock[te.goods];
                            if (cur <= te.amount_88) continue;
                            const std::uint32_t surplus = (cur - te.amount_88) / kTon;
                            if (surplus == 0u) continue;
                            const std::uint64_t bp =
                                ai_detail::base_trade_price(*w.types_, te.goods, isl.climate);
                            if (static_cast<std::uint64_t>(te.price) * 100u > bp * 120u) {
                                continue;
                            }
                            const std::uint32_t free_h = ship_free_for(*sh, te.goods);
                            if (free_h == 0u) continue;
                            const std::uint32_t raw_q = std::min({surplus, max_t, free_h});
                            std::uint32_t qty = std::min<std::uint32_t>(
                                surplus, static_cast<std::uint32_t>(
                                             (static_cast<std::uint64_t>(raw_q) * bp) /
                                             std::max<std::uint64_t>(1u, te.price)));
                            if (ven->money < static_cast<std::int64_t>(te.price)) {
                                qty = 0u;
                            } else {
                                qty = std::min<std::uint32_t>(
                                    qty, static_cast<std::uint32_t>(ven->money / te.price));
                            }
                            if (qty == 0u) continue;
                            const std::uint32_t loaded = add_ship_cargo(*sh, te.goods, qty);
                            if (loaded == 0u) continue;
                            city->stock.stock[te.goods] -= loaded * kTon;
                            const std::uint64_t rev = static_cast<std::uint64_t>(loaded) *
                                                      static_cast<std::uint64_t>(te.price);
                            partner->money =
                                add_money_saturating(partner->money, static_cast<std::int64_t>(rev));
                            ven->money =
                                add_money_saturating(ven->money, -static_cast<std::int64_t>(rev));
                            if (rev <= u64_max - city->accounts.trade_sales) {
                                city->accounts.trade_sales += rev;
                            }
                            record_leg(te.goods, loaded, rev, /*player_sold=*/true);
                        }
                    }
                }

                // Stage 6: Excess Cargo Decay (HE state 5: jettison unrequested non-Tools/Iron holds)
                for (ShipHold& h : sh->holds) {
                    if (h.goods == 0u || h.goods == 15u || h.goods == 41u || h.amount_88 < kTon) {
                        continue;
                    }
                    if (h.goods < ngoods && wanted_tons[h.goods] <= 4u) {
                        const std::uint32_t tons = static_cast<std::uint32_t>(h.amount_88 / kTon);
                        const std::uint32_t drop = (tons <= 25u) ? tons : (tons / 2u);
                        h.amount_88 -= static_cast<std::uint64_t>(drop) * kTon;
                        if (h.amount_88 == 0u) h.goods = 0u;
                    }
                }

                // Update prev_port = this port, clear cur_port = 0 so ship departs on next pass,
                // and update anti-human-starvation visit counter.
                const std::uint16_t this_key = static_cast<std::uint16_t>(
                    (((cref.island.v + 1u) & 0xFFu) << 8) | (cref.city.v & 0xFFu));
                sh->home_counter = static_cast<std::uint32_t>(this_key) << 16;
                const bool is_human =
                    (partner->kind == 8u || partner->kind == 11u) &&
                    (partner->flags_a0 & 0x80000000u) == 0u;
                std::uint32_t nhv = (ven->flags_a0 >> kVenNonHumanVisitsShift) & 0xFu;
                nhv = is_human ? 0u : std::min<std::uint32_t>(15u, nhv + 1u);
                ven->flags_a0 =
                    (ven->flags_a0 & ~(0xFu << kVenNonHumanVisitsShift)) |
                    (nhv << kVenNonHumanVisitsShift);

                for (const TradeLeg& leg : trade_legs) {
                    SimEvent ev;
                    ev.kind = SimEventKind::Notice;
                    ev.tick = w.clock_.tick();
                    ev.player = city->owner;
                    ev.figure = sh->id;
                    ev.code = 0x7A0Eu;
                    ev.x = leg.player_sold ? static_cast<std::int32_t>(leg.g)
                                           : -static_cast<std::int32_t>(leg.g);
                    ev.y = static_cast<std::int32_t>(leg.tons);
                    ev.order_id = leg.gold;
                    w.host_events_.push(ev);
                }
                return res;
            }
            res.status = Reject::BadValue;
            return res;
        }

        if (raw.type == kWirePirateAction) {
            if (bytes.size() != 21) {
                res.status = Reject::BadValue;
                return res;
            }
            const auto kind = static_cast<PirateActionPayload::Kind>(bytes[0]);
            const FigureId ship_id{static_cast<std::uint64_t>(formats::u32_le(bytes, 1)) |
                                   (static_cast<std::uint64_t>(formats::u32_le(bytes, 5)) << 32)};
            const FigureId target_id{static_cast<std::uint64_t>(formats::u32_le(bytes, 9)) |
                                     (static_cast<std::uint64_t>(formats::u32_le(bytes, 13)) << 32)};
            const std::uint32_t aux = formats::u32_le(bytes, 17);
            Player* pir = w.players_.find(cmd.issuer);
            if (pir == nullptr || pir->kind != 15u || pir->state != PlayerState::Alive) {
                res.status = Reject::UnknownIssuer;
                return res;
            }

            if (kind == PirateActionPayload::Kind::SetPursuit) {
                Figure* sh = find_figure(w.figures_, ship_id);
                if (sh == nullptr || sh->owner != cmd.issuer || !sh->nav.has_value()) {
                    res.status = Reject::UnknownFigure;
                    return res;
                }
                sh->home_counter = aux;
                return res;
            }

            if (kind == PirateActionPayload::Kind::WhiteFlagPlunder) {
                Figure* psh = find_figure(w.figures_, ship_id);
                Figure* vsh = find_figure(w.figures_, target_id);
                if (psh == nullptr || vsh == nullptr || psh->owner != cmd.issuer ||
                    !psh->nav.has_value() || !vsh->nav.has_value() ||
                    (vsh->state_word & 0x0103u) != 0x0100u) {
                    res.status = Reject::BadValue;
                    return res;
                }
                for (ShipHold& vh : vsh->holds) {
                    if (vh.goods == 0u || vh.amount_88 < kTon) continue;
                    std::uint32_t rem = static_cast<std::uint32_t>(vh.amount_88 / kTon);
                    for (ShipHold& ph : psh->holds) {
                        if (rem == 0u) break;
                        if (ph.goods == vh.goods && ph.amount_88 < 40u * kTon) {
                            const std::uint32_t take = std::min<std::uint32_t>(
                                rem, static_cast<std::uint32_t>((40u * kTon - ph.amount_88) / kTon));
                            ph.amount_88 += static_cast<std::uint64_t>(take) * kTon;
                            vh.amount_88 -= static_cast<std::uint64_t>(take) * kTon;
                            rem -= take;
                        }
                    }
                    for (ShipHold& ph : psh->holds) {
                        if (rem == 0u) break;
                        if (ph.goods == 0u || ph.amount_88 == 0u) {
                            const std::uint32_t take = std::min<std::uint32_t>(rem, 40u);
                            ph.goods = vh.goods;
                            ph.amount_88 = static_cast<std::uint64_t>(take) * kTon;
                            vh.amount_88 -= static_cast<std::uint64_t>(take) * kTon;
                            rem -= take;
                        }
                    }
                    if (vh.amount_88 == 0u) vh.goods = 0u;
                }
                return res;
            }

            if (kind == PirateActionPayload::Kind::SpawnShip) {
                if (pir->money < 3193) {
                    pir->money = add_money_saturating(pir->money, 1937);
                }
                const std::uint32_t edge = aux & 7u;
                const std::uint32_t typ = (aux >> 8) & 7u;
                const std::uint32_t pfig =
                    w.types_->find_figure_type(1508u) != nullptr
                        ? 1508u
                        : (w.types_->find_figure_type(1507u) != nullptr ? 1507u : 1504u);
                const auto* ft = w.types_->find_figure_type(pfig);
                if (ft == nullptr || !ft->nav.has_value()) {
                    res.status = Reject::UnknownType;
                    return res;
                }
                const std::int32_t ww = static_cast<std::int32_t>(w.settings_.world_width);
                const std::int32_t wh = static_cast<std::int32_t>(w.settings_.world_height);
                const std::int32_t edges[8][2] = {
                    {std::min(96, ww - 8), 6},
                    {ww - 8, wh - 6},
                    {8, 6},
                    {ww - 6, std::min(96, wh - 8)},
                    {6, std::min(96, wh - 8)},
                    {std::min(96, ww - 8), wh - 6},
                    {ww - 8, 8},
                    {8, wh - 6},
                };
                const WorldTileSource nav_wts(
                    w, ship_route_terrain_options(w.rules_.forestry_claim_hygiene));
                std::int32_t sx = std::clamp<std::int32_t>(edges[edge][0], 4, std::max(5, ww - 5));
                std::int32_t sy = std::clamp<std::int32_t>(edges[edge][1], 4, std::max(5, wh - 5));
                bool found = false;
                for (int r = 0; r <= 32 && !found; ++r) {
                    for (int dy = -r; dy <= r && !found; ++dy) {
                        for (int dx = -r; dx <= r && !found; ++dx) {
                            if (std::max(std::abs(dx), std::abs(dy)) != r) continue;
                            const std::int32_t cx = sx + dx;
                            const std::int32_t cy = sy + dy;
                            if (cx < 4 || cy < 4 || cx + 4 >= ww || cy + 4 >= wh) continue;
                            if (nav_wts.tile_is_water(cx, cy) && w.island_at(cx, cy) == nullptr) {
                                sx = cx;
                                sy = cy;
                                found = true;
                            }
                        }
                    }
                }
                if (!found) {
                    res.status = Reject::TerrainRefused;
                    return res;
                }
                Figure fig;
                fig.id = FigureId{w.ids_.next_figure++};
                fig.kind = pfig;
                fig.owner = cmd.issuer;
                fig.pos = FixedPos{sx * 256 + 128, sy * 256 + 128};
                fig.born = static_cast<std::uint32_t>(w.clock_.tick());
                fig.stamp = static_cast<std::uint16_t>(w.clock_.tick());
                const std::size_t hold_slots =
                    ft->nav->hold_count_a > 0u ? static_cast<std::size_t>(ft->nav->hold_count_a) : 4u;
                fig.holds.resize(hold_slots);
                fig.cargo_88 =
                    std::min<std::uint32_t>(4u + 2u * typ, ship_max_cannons(*w.types_, pfig));
                NavMotion nm = make_nav_motion(fig.pos, static_cast<std::uint16_t>(w.clock_.tick()));
                nm.health = ft->nav->max_hp > 0u ? ft->nav->max_hp : 100u;
                fig.nav = std::move(nm);
                if (add_figure(w.figures_, std::move(fig), w.config_, w.rules_) == kNoSlot) {
                    res.status = Reject::BadValue;
                    return res;
                }
                const std::uint32_t now_sec =
                    static_cast<std::uint32_t>(w.clock_.tick() / 500u) & kPirateLastSpawnSecMask;
                pir->flags_a0 = (pir->flags_a0 & ~kPirateLastSpawnSecMask) | now_sec;
                return res;
            }
            res.status = Reject::BadValue;
            return res;
        }

        res.status = Reject::Unsupported;
        return res;
    }

    static void grant_resources(World& w, PlayerId player, std::int64_t gold,
                                std::uint32_t tons_each, bool unlock_all_stages) {
        Player* pl = w.players_.find(player);
        if (pl == nullptr) {
            return;
        }
        if (pl->money < gold) {
            pl->money = gold;
        }
        if (unlock_all_stages) {
            pl->flags |= 0xFFFFFFFFu;
            pl->free_build = true;
            for (std::uint8_t& rs : pl->research.state) {
                rs |= 3u;
            }
        }
        const std::uint32_t target_cap = std::max<std::uint32_t>(400u, tons_each + 50u) * kTon;
        const std::uint32_t target_amt = tons_each * kTon;
        for (auto& isl : w.islands_) {
            if (!isl.has_value()) {
                continue;
            }
            for (auto& c : isl->cities) {
                if (!c.has_value() || c->owner != player) {
                    continue;
                }
                if (c->stock.capacity < target_cap) {
                    c->stock.capacity = target_cap;
                }
                if (unlock_all_stages) {
                    c->stage_mask |= 0xFFFFFFFFu;
                }
                for (std::size_t g = 1; g < c->stock.stock.size(); ++g) {
                    if (c->stock.stock[g] < target_amt) {
                        c->stock.stock[g] = target_amt;
                    }
                }
            }
        }
    }

    static void clear_stocks(World& w, PlayerId player) {
        for (auto& isl : w.islands_) {
            if (!isl.has_value()) {
                continue;
            }
            for (auto& c : isl->cities) {
                if (!c.has_value() || c->owner != player) {
                    continue;
                }
                std::fill(c->stock.stock.begin(), c->stock.stock.end(), 0u);
            }
        }
        for (auto& sl : w.figures_.list.slots) {
            if (!sl.has_value() || sl->owner != player || !sl->nav.has_value()) {
                continue;
            }
            for (auto& h : sl->holds) {
                h.goods = 0;
                h.amount_88 = 0;
            }
        }
    }

    static bool ignite_building(World& w, BuildingId building, std::uint16_t intensity) {
        const IslandId iid = island_of(building);
        if (!iid.valid() || iid.v >= w.islands_.size() || !w.islands_[iid.v].has_value()) {
            return false;
        }
        const Building* b = w.islands_[iid.v]->find_building(building);
        if (b == nullptr) {
            return false;
        }
        return w.extensions_.fires.ignite(building, w.clock_.tick(), intensity);
    }
};

// Authentic Anno 1503 research table ( +).
constexpr std::array<ResearchSpec, 38> kResearchCatalog = {{
    // Category 0: Weapons production (1..13)
    {1, 0, "Weapon Forging I", 7, 100, 0, 0, false, true},
    {2, 0, "Catapult", 15, 200, 1, 0, false, false},
    {3, 0, "Weapon Forging II", 10, 200, 1, 0, false, false},
    {4, 0, "Bowyer", 8, 120, 1, 0, false, false},
    {5, 0, "Siege Engine", 5, 100, 2, 0, false, false},
    {6, 0, "Cavalry", 7, 100, 3, 0, false, false},
    {7, 0, "Hardened Arrowheads", 10, 250, 4, 0, false, false},
    {8, 0, "Feathered Shafts", 10, 250, 7, 0, false, false},
    {9, 0, "Crossbow", 15, 150, 8, 0, false, false},
    {10, 0, "Crossbow Range", 20, 150, 9, 0, false, false},
    {11, 0, "Fire Arrows", 20, 250, 7, 0, false, false},
    {12, 0, "Musket", 30, 500, 10, 0, true, false},
    {13, 0, "Wheellock", 40, 500, 12, 0, true, false},
    // Category 1: Military enhancements (17..25)
    {17, 1, "Infantry Armor I", 25, 100, 0, 0, false, true},
    {18, 1, "Cavalry Armor I", 25, 100, 0, 0, false, true},
    {19, 1, "Infantry Armor II", 50, 300, 17, 0, false, false},
    {20, 1, "Cavalry Armor II", 50, 300, 18, 0, false, false},
    {21, 1, "Field Cannon", 60, 1000, 0, 0, true, true},
    {22, 1, "Standardized Caliber", 70, 1500, 21, 0, true, false},
    {23, 1, "Explosive Shells", 80, 1800, 21, 0, true, false},
    {24, 1, "Mortar", 80, 1200, 23, 0, true, false},
    {25, 1, "Mortar Powder", 100, 2000, 24, 0, true, false},
    // Category 2: Maritime technologies (33..38; prerequisites listed before dependents)
    {33, 2, "Medium Trading Vessel", 25, 400, 0, 0, false, true},
    {38, 2, "Ship Cannons", 18, 300, 0, 0, false, true},
    {34, 2, "Medium Warship", 40, 600, 38, 0, false, false},
    {35, 2, "Large Trading Vessel", 50, 800, 33, 0, false, false},
    {36, 2, "Large Warship", 60, 1000, 34, 0, false, false},
    {37, 2, "Reinforced Ship Hull", 70, 1000, 35, 0, true, false},
    // Category 3: Civilian research (49..58)
    {49, 3, "Well", 5, 50, 0, 0, false, true},
    {50, 3, "Large Weaver's Hut", 20, 300, 0, 0, false, true},
    {51, 3, "Fire Brigade", 5, 50, 49, 0, false, false},
    {52, 3, "Deep Well", 20, 200, 49, 0, true, false},
    {53, 3, "Stone Bridge", 30, 200, 0, 0, false, false},
    {54, 3, "Medicus", 50, 200, 0, 0, false, true},
    {55, 3, "Library", 60, 2000, 0, 0, true, true},
    {56, 3, "Rapid Healing", 60, 500, 54, 0, true, false},
    {57, 3, "Deep Ore Mine", 40, 500, 0, 0, false, true},
    {58, 3, "Courthouse", 30, 200, 0, 0, true, true},
}};

std::span<const ResearchSpec> research_catalog() {
    return kResearchCatalog;
}

const ResearchSpec* find_research_spec(std::uint32_t id) {
    for (const ResearchSpec& s : kResearchCatalog) {
        if (s.id == id) {
            return &s;
        }
    }
    return nullptr;
}

void sync_research_unlocks(Player& player) {
    //  (PlayerResearch::slot_+0x18): mark bit 0 (researchable) for every
    // entry whose prerequisites (pre1, pre2) have bit 1 (researched) set.
    for (const ResearchSpec& s : kResearchCatalog) {
        if (s.id >= player.research.state.size()) {
            continue;
        }
        if ((player.research.state[s.id] & 0x01u) != 0u) {
            continue;
        }
        const bool ok1 = (s.pre1 == 0) || player.research.researched(s.pre1);
        const bool ok2 = (s.pre2 == 0) || player.research.researched(s.pre2);
        if (ok1 && ok2) {
            player.research.state[s.id] |= 0x01u;
        }
    }
}

std::uint8_t diplomacy_attitude(const Player& observer, const Player& target) {
    return read_rel_attitude(find_relation(observer, target.index), observer.kind, target.kind);
}

std::uint8_t diplomacy_pending_offers(const Player& from, PlayerId target) {
    return read_rel_offers(find_relation(from, target));
}

std::uint8_t diplomacy_war_ship_losses(const Player& victim, PlayerId killer) {
    return read_rel_war_losses(find_relation(victim, killer));
}

bool diplomacy_at_war(const PlayerTable& players, PlayerId a, PlayerId b) {
    return players_at_war(players, a, b);
}

Body make_diplomacy_cmd(const DiplomacyPayload& p) {
    LegacyRawCmd raw;
    raw.type = kWireDiplomacy;
    push_u32(raw.payload, p.target.v);
    raw.payload.push_back(static_cast<std::uint8_t>(p.kind));
    push_u32(raw.payload, p.gold);
    return raw;
}

Body make_build_ship_cmd(const BuildShipPayload& p) {
    LegacyRawCmd raw;
    raw.type = kWireBuildShip;
    push_u32(raw.payload, p.city.island.v);
    push_u32(raw.payload, p.city.city.v);
    push_u32(raw.payload, p.figure_kind);
    return raw;
}

Body make_recruit_soldier_cmd(const RecruitSoldierPayload& p) {
    LegacyRawCmd raw;
    raw.type = kWireRecruitSoldier;
    push_u32(raw.payload, p.city.island.v);
    push_u32(raw.payload, p.city.city.v);
    push_u32(raw.payload, p.figure_kind);
    if (p.fortress.valid()) {
        push_u64(raw.payload, p.fortress.v);
    }
    return raw;
}

Body make_repair_ship_cmd(const RepairShipPayload& p) {
    LegacyRawCmd raw;
    raw.type = kWireRepairShip;
    push_u64(raw.payload, p.ship.v);
    return raw;
}

Body make_set_ai_takeover_cmd(const SetAiTakeoverPayload& p) {
    LegacyRawCmd raw;
    raw.type = kWireSetAiTakeover;
    push_u32(raw.payload, p.player.v);
    const std::uint8_t byte_mode = p.mode != 0u ? p.mode : (p.ai_enabled ? 1u : 0u);
    raw.payload.push_back(byte_mode);
    return raw;
}

Body make_prospect_ore_cmd(const ProspectOrePayload& p) {
    LegacyRawCmd raw;
    raw.type = kWireProspectOre;
    push_u32(raw.payload, p.island.v);
    push_u32(raw.payload, static_cast<std::uint32_t>(p.x));
    push_u32(raw.payload, static_cast<std::uint32_t>(p.y));
    return raw;
}

Body make_research_cmd(const ResearchPayload& p) {
    LegacyRawCmd raw;
    raw.type = kWireResearch;
    push_u32(raw.payload, p.research_id);
    return raw;
}

Body make_upgrade_warehouse_cmd(const UpgradeWarehousePayload& p) {
    LegacyRawCmd raw;
    raw.type = kWireUpgradeWarehouse;
    push_u32(raw.payload, p.city.island.v);
    push_u32(raw.payload, p.city.city.v);
    return raw;
}

Body make_disembark_scout_cmd(const DisembarkScoutPayload& p) {
    LegacyRawCmd raw;
    raw.type = kWireDisembarkScout;
    push_u64(raw.payload, p.ship.v);
    push_u32(raw.payload, static_cast<std::uint32_t>(p.target_x));
    push_u32(raw.payload, static_cast<std::uint32_t>(p.target_y));
    return raw;
}

Body make_move_land_unit_cmd(const MoveLandUnitPayload& p) {
    LegacyRawCmd raw;
    raw.type = kWireMoveLandUnit;
    push_u64(raw.payload, p.unit.v);
    push_u32(raw.payload, static_cast<std::uint32_t>(p.target_x));
    push_u32(raw.payload, static_cast<std::uint32_t>(p.target_y));
    return raw;
}

ShipCost ship_cost(std::uint32_t kind) {
    // Authentic Anno 1503 ship classes (verified directly against FigurenHeader.dat):
    // 1502 Small Trader (4h, 2u, 0c), 1505 Med Trader (6h, 2u, 4c), 1503 Large Trader (8h, 3u, 6c),
    // 1504 Small Warship (2h, 6u, 6c), 1506 Med Warship (3h, 8u, 8c), 1501 Large Warship (4h, 12u,
    // 12c).
    switch (kind) {
    case 1502u:
        return {1500, 15u, 8u, 0u};
    case 1503u:
        return {3500, 35u, 15u, 0u};
    case 1504u:
        return {1500, 15u, 8u, 2u};
    case kGolondrinaKind:
    case 1505u:
        return {2500, 25u, 10u, 0u};
    case 1506u:
        return {2500, 25u, 10u, 3u};
    case 1501u:
        return {4000, 40u, 15u, 4u};
    default:
        return {1800, 20u, 10u, 0u};
    }
}

std::uint32_t ship_build_ticks(std::uint32_t kind) {
    return static_cast<std::uint32_t>(ship_cost(kind).gold) * kShipBuildTicksPerGold;
}

std::uint32_t ship_max_cannons(const TypeRegistry& types, std::uint32_t kind) {
    if (kind == kGolondrinaKind) {
        return 2u;
    }
    if (const UnitImportFacts* uif = types.unit_import_facts(kind); uif != nullptr) {
        return uif->other_crew;
    }
    switch (kind) {
    case 1501u: return 12u; // Large Warship
    case 1502u: return 0u;  // Small Trading Ship (unarmed)
    case 1503u: return 6u;  // Large Trading Ship
    case 1504u: return 6u;  // Small Warship
    case 1505u: return 4u;  // Medium Trading Ship
    case 1506u: return 8u;  // Medium Warship
    case 1507u: return 8u;  // Large Pirate Ship
    case 1508u: return 6u;  // Small Pirate Ship
    default: return 0u;
    }
}

std::uint32_t ship_cannon_dps(const TypeRegistry& types, std::uint32_t kind,
                              std::uint32_t mounted_cannons, bool has_ship_cannons_tech,
                              bool def_reinforced_hull, std::uint32_t defender_max_hp) {
    const std::uint32_t max_c = ship_max_cannons(types, kind);
    const std::uint32_t mounted = std::min(mounted_cannons, max_c);
    if (mounted == 0u) {
        return 0u;
    }
    // Scaled 3x in the numerator over the single-ball 2*f0 trickle so 8..12-cannon broadsides
    // resolve in ~15-31s (instead of 67-93s+) while keeping exact linearity across cannon counts.
    constexpr std::uint32_t kShipCannonDpsScaleNum = 3u;
    constexpr std::uint32_t kShipCannonDpsScaleDen = 1u;
    const std::uint32_t f0_t = std::max<std::uint32_t>(10u, ship_reload_f0_tenths(kind));
    std::uint32_t dps =
        (mounted == 1u)
            ? ((2000u * kShipCannonDpsScaleNum) / (f0_t * kShipCannonDpsScaleDen))
            : ((1500u * mounted * kShipCannonDpsScaleNum) / (f0_t * kShipCannonDpsScaleDen));
    if (defender_max_hp > 0u && defender_max_hp < 1000u) {
        dps = std::max<std::uint32_t>(1u, (dps * defender_max_hp) / 10000u);
    }
    if (has_ship_cannons_tech) {
        dps = (dps * 135u) / 100u;
    }
    if (def_reinforced_hull) {
        dps = std::max<std::uint32_t>(1u, (dps * 96u) / 128u);
    }
    return std::max<std::uint32_t>(1u, dps);
}

LandUnitCombatStats land_unit_combat_stats(std::uint32_t kind, std::uint32_t job,
                                           const Player* owner) {
    return compute_land_combat_stats(kind, job, owner);
}

std::uint32_t land_unit_max_hp(std::uint32_t kind, const Player* owner) {
    return compute_land_unit_max_hp(kind, owner);
}

std::uint32_t land_unit_upkeep(std::uint32_t kind) {
    return compute_land_unit_upkeep(kind);
}

std::uint32_t land_counter_percent(std::uint32_t attacker_kind, std::uint32_t defender_kind) {
    return compute_land_counter_percent(attacker_kind, defender_kind);
}

std::uint32_t land_armor_mitigation(std::uint32_t dmg, std::uint32_t defender_kind,
                                    const Player* defender_owner) {
    return apply_land_armor_mitigation(dmg, defender_kind, defender_owner);
}

std::uint32_t building_object_height_q4(const BuildingType& bt) {
    if (bt.head_raw.size() < 0x18u) {
        return 0u;
    }
    const std::uint32_t bits = formats::u32_le(bt.head_raw, 0x14u);
    return decode_f32_q4(bits);
}

std::uint32_t building_current_hp(const Building& b, const TypeRegistry& types) {
    const BuildingType* bt = types.find(b.type);
    const std::uint32_t max_hp = (bt != nullptr && bt->max_hp > 0u) ? bt->max_hp : 1000u;
    if (b.byte0e >= 128u) {
        return max_hp;
    }
    return (max_hp * static_cast<std::uint32_t>(b.byte0e)) / 127u;
}

CannonLosResult check_cannon_los(const World& world, FixedPos from, std::int32_t from_h,
                                 FixedPos to, std::int32_t to_h, std::int32_t arc_peak_h,
                                 BuildingId ignore_target_building, TileXY ignore_target_tile) {
    auto lookup = [&](std::int32_t tx, std::int32_t ty) -> const Island* {
        return world.island_at(tx, ty);
    };
    return check_cannon_los_core(lookup, world.types(), from, from_h, to, to_h, arc_peak_h,
                                 ignore_target_building, ignore_target_tile);
}

bool land_walkable(const World& world, std::int32_t wx, std::int32_t wy, bool through_plants) {
    const Island* isl = world.island_at(wx, wy);
    return isl != nullptr &&
           tile_walkable_land(*isl, world.types(), world.config(), wx, wy, /*avoid_roads=*/false,
                              /*strict_inland=*/false, through_plants);
}

Body make_discover_island_cmd(const DiscoverIslandPayload& p) {
    LegacyRawCmd raw;
    raw.type = kWireDiscoverIsland;
    push_u32(raw.payload, p.island.v);
    return raw;
}

Body make_ship_cannons_cmd(const ShipCannonsPayload& p) {
    LegacyRawCmd raw;
    raw.type = kWireShipCannons;
    push_u64(raw.payload, p.ship.v);
    push_u32(raw.payload, static_cast<std::uint32_t>(p.delta));
    return raw;
}

Body make_set_price_tier_cmd(const SetPriceTierPayload& p) {
    LegacyRawCmd raw;
    raw.type = kWireSetPriceTier;
    raw.payload.push_back(p.tier);
    return raw;
}

Body make_set_city_tax_cmd(const SetCityTaxPayload& p) {
    LegacyRawCmd raw;
    raw.type = kWireSetCityTax;
    push_u32(raw.payload, p.city.island.v);
    push_u32(raw.payload, p.city.city.v);
    raw.payload.push_back(p.column);
    return raw;
}

Body make_rename_city_cmd(const RenameCityPayload& p) {
    LegacyRawCmd raw;
    raw.type = kWireRenameCity;
    push_u32(raw.payload, p.city.island.v);
    push_u32(raw.payload, p.city.city.v);
    const std::string clean = sanitize_custom_name(p.name);
    raw.payload.push_back(static_cast<std::uint8_t>(clean.size()));
    raw.payload.insert(raw.payload.end(), clean.begin(), clean.end());
    return raw;
}

Body make_rename_ship_cmd(const RenameShipPayload& p) {
    LegacyRawCmd raw;
    raw.type = kWireRenameShip;
    push_u64(raw.payload, p.ship.v);
    const std::string clean = sanitize_custom_name(p.name);
    raw.payload.push_back(static_cast<std::uint8_t>(clean.size()));
    raw.payload.insert(raw.payload.end(), clean.begin(), clean.end());
    return raw;
}

Body make_set_road_access_cmd(bool any_side) {
    LegacyRawCmd raw;
    raw.type = kWireSetRoadAccess;
    raw.payload.push_back(any_side ? 1u : 0u);
    return raw;
}

Body make_set_golondrina_cmd(bool enabled) {
    LegacyRawCmd raw;
    raw.type = kWireSetGolondrina;
    raw.payload.push_back(enabled ? 1u : 0u);
    return raw;
}

Body make_scout_cargo_cmd(FigureId scout, bool load) {
    LegacyRawCmd raw;
    raw.type = kWireScoutCargo;
    push_u64(raw.payload, scout.v);
    raw.payload.push_back(load ? 1u : 0u);
    return raw;
}

Body make_dismiss_unit_cmd(const DismissUnitPayload& p) {
    LegacyRawCmd raw;
    raw.type = kWireDismissUnit;
    push_u64(raw.payload, p.unit.v);
    return raw;
}

Body make_attack_move_cmd(const AttackMovePayload& p) {
    LegacyRawCmd raw;
    raw.type = kWireAttackMove;
    push_u64(raw.payload, p.ship.v);
    push_u32(raw.payload, static_cast<std::uint32_t>(p.target_x));
    push_u32(raw.payload, static_cast<std::uint32_t>(p.target_y));
    raw.payload.push_back(p.mode);
    return raw;
}

Body make_start_ship_build_cmd(const StartShipBuildPayload& p) {
    LegacyRawCmd raw;
    raw.type = kWireStartShipBuild;
    push_u32(raw.payload, p.city.island.v);
    push_u32(raw.payload, p.city.city.v);
    push_u64(raw.payload, p.shipyard.v);
    push_u32(raw.payload, p.figure_kind);
    push_u32(raw.payload, p.cannons);
    return raw;
}

Body make_cancel_ship_build_cmd(const CancelShipBuildPayload& p) {
    LegacyRawCmd raw;
    raw.type = kWireCancelShipBuild;
    push_u32(raw.payload, p.city.island.v);
    push_u32(raw.payload, p.city.city.v);
    push_u64(raw.payload, p.shipyard.v);
    return raw;
}

Body make_ai_state_cmd(const AiPlayerState& state) {
    LegacyRawCmd raw;
    raw.type = kWireAiState;
    WriteArchive a;
    ai_player_fields(a, state);
    raw.payload = a.take();
    return raw;
}

std::uint32_t pirate_typ_of(const Player& pl) {
    return pirate_typ_from_flags(pl.flags_a0);
}

Body make_trader_action_cmd(const TraderActionPayload& p) {
    LegacyRawCmd raw;
    raw.type = kWireTraderAction;
    raw.payload.push_back(static_cast<std::uint8_t>(p.kind));
    push_u64(raw.payload, p.ship.v);
    push_u32(raw.payload, p.city.island.v);
    push_u32(raw.payload, p.city.city.v);
    push_u32(raw.payload, p.aux);
    return raw;
}

Body make_pirate_action_cmd(const PirateActionPayload& p) {
    LegacyRawCmd raw;
    raw.type = kWirePirateAction;
    raw.payload.push_back(static_cast<std::uint8_t>(p.kind));
    push_u64(raw.payload, p.ship.v);
    push_u64(raw.payload, p.target.v);
    push_u32(raw.payload, p.aux);
    return raw;
}

ApplyResult apply_enhanced_command(World& world, const Command& cmd, const LegacyRawCmd& raw) {
    return EnhancedCommands::apply(world, cmd, raw);
}

Seams enhanced_seams(const SimConfig& cfg) {
    return enhanced_seams(cfg, nullptr);
}

Seams enhanced_seams(const SimConfig& cfg, AiTraceSink* ai_trace) {
    Seams s = Seams::sized_for(cfg);
    if (s.city_pass.size() > 5) {
        s.city_pass[5] = Seam<Seams::CityPass>{"open1503_city_econ_v1", &enhanced_city_pass, nullptr};
    }
    s.on_placed = Seam<Seams::PlaceHook>{"open1503_territory_v1", &enhanced_on_placed, nullptr};
    s.drought_tiles = Seam<Seams::DroughtTiles>{"open1503_drought_v1", &enhanced_drought_tiles, nullptr};
    s.wildlife_sweep =
        Seam<Seams::ChunkPass>{"open1503_wildlife_sweep_v1", &enhanced_wildlife_sweep, nullptr};
    s.figure_tick = Seam<Seams::FigureTick>{"open1503_combat_v1", &enhanced_figure_tick, nullptr};
    s.player_groups =
        Seam<Seams::PlayerPass>{"open1503_wildlife_v1", &enhanced_wildlife_player_pass, nullptr};
    s.defeat = Seam<Seams::PlayerPass>{"open1503_defeat_v1", &enhanced_defeat_pass, nullptr};
    s.ai = Seam<Seams::Ai>{"open1503_ai_v1", &enhanced_ai_pass, ai_trace};
    return s;
}

void sandbox_grant_resources(World& world, PlayerId player, std::int64_t gold,
                             std::uint32_t tons_each, bool unlock_all_stages) {
    EnhancedCommands::grant_resources(world, player, gold, tons_each, unlock_all_stages);
}

void sandbox_clear_stocks(World& world, PlayerId player) {
    EnhancedCommands::clear_stocks(world, player);
}

bool sandbox_ignite_building(World& world, BuildingId building, std::uint16_t intensity) {
    return EnhancedCommands::ignite_building(world, building, intensity);
}

namespace ai_detail {

std::optional<TileXY> land_unit_path_end(const Island& isl, const TypeRegistry& types,
                                         const SimConfig& cfg, FixedPos start_pos,
                                         std::int32_t tx, std::int32_t ty,
                                         LandPathCache* cache) {
    const auto route = find_land_unit_path(isl, types, cfg, start_pos, tx, ty, cache);
    if (route.size() < 2u) {
        return std::nullopt;
    }
    return TileXY{tile_of_q8(route.back().x), tile_of_q8(route.back().y)};
}

} // namespace ai_detail

} // namespace anno::sim
