// The computer players' fleet, colonies, expeditions and shipbuilding.
// Part of the computer-player engine (ai_engine.cpp); ai_internal.hpp holds what
// the parts share.
#include <anno/sim/ai_supply.hpp>
#include <anno/sim/figure_veto.hpp>
#include <anno/sim/wildlife.hpp>

#include "ai_internal.hpp"

namespace anno::sim::ai_detail {

namespace {

/// Evaluates missing non-local strategic goods (``) across all of an AI's
/// cities to decide what kind of secondary island to colonize next — only returning a good when
/// at least one unsettled colonizable island on the map actually supplies it!
GoodsId find_needed_colony_resource(const TickContext& tc, const SerialWorld& sw,
                                    const std::vector<CityCensus>& cities) {
    if (cities.empty()) {
        return 0u;
    }
    const TypeRegistry& types = tc.types;
    const std::uint32_t cap_tier = cities[0].tier;
    auto already_have_source = [&](GoodsId want_crop, bool check_salt, bool check_iron) -> bool {
        for (const auto& cc : cities) {
            if (check_salt && island_has_ore(*cc.island, types, true)) {
                return true;
            }
            if (check_iron && island_has_ore(*cc.island, types, false)) {
                return true;
            }
            if (want_crop != 0u && island_has_crop(*cc.island, types, want_crop)) {
                return true;
            }
        }
        return false;
    };
    auto unsettled_island_has = [&](GoodsId want_crop, bool check_salt, bool check_iron) -> bool {
        for (std::uint32_t i = 0; i < tc.islands.count(); ++i) {
            const Island* isl = sw.island(IslandId{i});
            if (isl == nullptr || !isl->terrain || isl->locked()) {
                continue;
            }
            const TileRect r = isl->rect();
            if (r.w < 48u || r.h < 48u) {
                continue;
            }
            bool settled = false;
            for (const auto& c : isl->cities) {
                if (c.has_value()) {
                    settled = true;
                    break;
                }
            }
            if (settled) {
                continue;
            }
            if (check_salt && island_has_ore(*isl, types, true)) {
                return true;
            }
            if (check_iron && island_has_ore(*isl, types, false)) {
                return true;
            }
            if (want_crop != 0u && island_has_crop(*isl, types, want_crop)) {
                return true;
            }
        }
        return false;
    };
    if (!already_have_source(0u, true, false) && unsettled_island_has(0u, true, false)) {
        return kGoodsSalt;
    }
    if (!already_have_source(0u, false, true) && unsettled_island_has(0u, false, true)) {
        return kGoodsIron;
    }
    if (!already_have_source(kCropSpices, false, false) &&
        unsettled_island_has(kCropSpices, false, false)) {
        return kGoodsSpices;
    }
    if (!already_have_source(kCropTobacco, false, false) &&
        unsettled_island_has(kCropTobacco, false, false)) {
        return kGoodsTobacco;
    }
    if (cap_tier >= 2u) {
        if (!already_have_source(kCropSilk, false, false) &&
            unsettled_island_has(kCropSilk, false, false)) {
            return kGoodsSilkCloth;
        }
        if (!already_have_source(kCropWine, false, false) &&
            unsettled_island_has(kCropWine, false, false)) {
            return kGoodsWine;
        }
    }
    return 0u;
}

/// Evaluates and picks the best unsettled island for founding either a capital (`want_good == 0`)
/// or a specialized resource colony (`want_good != 0`).
struct ColonyTarget {
    const Island* island = nullptr;
    std::int32_t click_x = 0, click_y = 0;
    std::int32_t orig_x = 0, orig_y = 0;
    std::uint8_t rot = 0;
    TileXY approach{0, 0};
};

/// Checks that no live unembarked figure vetoes founding a Kontor at `[ox, ox+fw) x [oy, oy+fh)`
/// (mirrors figure_veto.hpp path A hostile 16-tile range and path B hull overlap so FoundCmd
/// never spams Reject::FigureInTheWay).
bool founding_site_clear_of_figures(const TickContext& tc, const SerialWorld& sw, PlayerId owner,
                                    std::int32_t ox, std::int32_t oy, std::uint32_t fw,
                                    std::uint32_t fh) {
    const veto::Rules vrules{};
    const std::int32_t x0 = ox - kAiFoundFigureClearTiles;
    const std::int32_t y0 = oy - kAiFoundFigureClearTiles;
    const std::int32_t x1 = ox + static_cast<std::int32_t>(fw) + kAiFoundFigureClearTiles;
    const std::int32_t y1 = oy + static_cast<std::int32_t>(fh) + kAiFoundFigureClearTiles;
    const std::int32_t hx0 = ox - kAiFoundHostileClearTiles;
    const std::int32_t hy0 = oy - kAiFoundHostileClearTiles;
    const std::int32_t hx1 = ox + static_cast<std::int32_t>(fw) + kAiFoundHostileClearTiles;
    const std::int32_t hy1 = oy + static_cast<std::int32_t>(fh) + kAiFoundHostileClearTiles;
    const std::int32_t cx0 = figure_cell_of(std::min(x0, hx0) * 256);
    const std::int32_t cy0 = figure_cell_of(std::min(y0, hy0) * 256);
    const std::int32_t cx1 = figure_cell_of(std::max(x1, hx1) * 256 + 255);
    const std::int32_t cy1 = figure_cell_of(std::max(y1, hy1) * 256 + 255);
    for (std::int32_t cy = cy0; cy <= cy1; ++cy) {
        for (std::int32_t cx = cx0; cx <= cx1; ++cx) {
            const auto cit = sw.figures().figure_cells.find({cy, cx});
            if (cit == sw.figures().figure_cells.end()) {
                continue;
            }
            for (const FigureId fid : cit->second) {
                const Figure* sl = sw.find_figure(fid);
                if (sl == nullptr || sl->expiry_stamp.has_value() || sl->parent.valid()) {
                    continue;
                }
                // Mirror figure_veto.cpp:122: only query_kind_min..query_kind_max (97..128, ships &
                // land/military units) can veto founding. Wildlife, birds, and civilians never block!
                if (sl->job == kJobWildlife || wildlife_species_info(sl->kind) != nullptr) {
                    continue;
                }
                if ((sl->state_word & vrules.query_excluded_state) != 0u) {
                    continue;
                }
                if (const FigureType* ft = tc.types.find_figure_type(sl->kind);
                    ft != nullptr &&
                    (ft->bewohntype < vrules.query_kind_min ||
                     ft->bewohntype > vrules.query_kind_max)) {
                    continue;
                }
                const std::int32_t fx = tile_of_q8(sl->pos.x);
                const std::int32_t fy = tile_of_q8(sl->pos.y);
                if (fx >= x0 && fx <= x1 && fy >= y0 && fy <= y1) {
                    return false;
                }
                if (fx >= hx0 && fx <= hx1 && fy >= hy0 && fy <= hy1 && sl->owner != owner &&
                    players_at_war(sw.players(), owner, sl->owner)) {
                    return false;
                }
            }
        }
    }
    return true;
}

std::optional<ColonyTarget> select_colony_target(const TickContext& tc, const SerialWorld& sw,
                                                 const WorldTileSource& wts, const Player& pl,
                                                 const Figure& ship, GoodsId want_good,
                                                 const AiMemoryTurn& memory,
                                                 bool prefer_temperate = false) {
    const BuildingType* ktype = tc.types.find(TypeId{kTypeKontor});
    if (ktype == nullptr) {
        return std::nullopt;
    }
    // Original mode gathers rival ship positions so multiple AIs spread across islands; improved
    // mode uses only its own exploration knowledge (Phase A.9 fair play).
    std::vector<FixedPos> rival_ships;
    if (!tc.ai_improved) {
        for (const Slot si : sw.figures().ship_slots) {
            const auto& sl = sw.figures().list.slots[si];
            if (sl.has_value() && !sl->expiry_stamp.has_value() && sl->nav.has_value() &&
                sl->owner != pl.index) {
                const Player* op = sw.players().find(sl->owner);
                if (op != nullptr && is_human_or_ai_kind(op->kind)) {
                    rival_ships.push_back(sl->pos);
                }
            }
        }
    }

    const Island* best_isl = nullptr;
    std::int64_t best_isl_score = std::numeric_limits<std::int64_t>::min();

    for (std::uint32_t i = 0; i < tc.islands.count(); ++i) {
        const Island* isl = sw.island(IslandId{i});
        if (isl == nullptr || !isl->terrain || isl->locked()) {
            continue;
        }
        const TileRect r = isl->rect();
        if (r.w < 48u || r.h < 48u) {
            continue;
        }
        bool settled = false;
        for (const auto& c : isl->cities) {
            if (c.has_value()) {
                settled = true;
                break;
            }
        }
        if (settled) {
            continue;
        }

        std::int64_t score = 0;
        if (tc.ai_improved && want_good != 0u) {
            // Improved mode: any good the island's crops and ore can make, and no island the
            // player left a short while ago (AI-LOG-2).
            if (!colony_island_open(tc, pl, *isl, memory) ||
                !island_supplies(tc, sw, pl, *isl, want_good)) {
                continue;
            }
            score += kAiColonySupplyScore;
        } else if (want_good == 0u) {
            // Measure visible flat buildable land (stride 2), visible mountains (h >= 64 for
            // Quarries/Bricks), and rivers (2701..2707) — 100% fair fog-of-war terrain inspection.
            std::uint32_t flat_buildable_est = 0u;
            bool has_river = false;
            if (isl->terrain != nullptr && isl->terrain->height.size() >=
                                               static_cast<std::size_t>(r.w) * r.h) {
                const auto& hv = isl->terrain->height;
                const std::uint32_t step = (r.w >= 256u || r.h >= 256u) ? 4u : 2u;
                for (std::uint32_t ly = 1u; ly + 1u < r.h; ly += step) {
                    for (std::uint32_t lx = 1u; lx + 1u < r.w; lx += step) {
                        const std::size_t i00 = static_cast<std::size_t>(ly) * r.w + lx;
                        const std::uint8_t h0 = hv[i00];
                        if (h0 >= 32u && h0 <= 64u && (h0 & 15u) == 0u && hv[i00 + 1u] == h0 &&
                            hv[i00 + r.w] == h0 && hv[i00 + r.w + 1u] == h0) {
                            flat_buildable_est += step * step;
                        }
                        if (!has_river) {
                            const std::uint32_t oid =
                                isl->tiles.object(static_cast<Slot>(i00));
                            if (oid >= 2701u && oid <= 2707u) {
                                has_river = true;
                            }
                        }
                    }
                }
            } else {
                flat_buildable_est = (r.w * r.h) / 3u;
            }
            const bool has_mountain = island_has_mountain(*isl);
            if (tc.ai_improved) {
                // Fair play (Phase A.9): pick only from islands this player has seen; while early
                // exploration is active, hold out for a large temperate/prairie island with real
                // buildable flat space and mountains (never settle a tiny mountainless islet next
                // to huge empty temperate islands).
                if (!std::binary_search(isl->players_present.begin(), isl->players_present.end(),
                                        pl.index)) {
                    continue;
                }
                if (prefer_temperate && isl->climate != kAiTemperateClimate &&
                    isl->climate != kAiPrairieClimate) {
                    continue;
                }
                if (prefer_temperate && tc.settings.world_width >= 512u &&
                    (r.w < 128u || r.h < 128u || flat_buildable_est < 1800u || !has_mountain)) {
                    continue;
                }
            }
            // Capital island: strongly prefer temperate Nord (2) / Prairie (3), ample flat buildable
            // area (uncapped past 256 so Huge islands rank highest), mountains, and rivers.
            if (isl->climate == 2u) {
                score += 1200;
            } else if (isl->climate == 3u) {
                score += 1000;
            } else if (isl->climate == 4u) {
                score += 200;
            } else if (isl->climate == 1u) {
                score += 50;
            } else {
                score -= 1200; // Polar / Steppe / Desert poor for capital
            }
            score += static_cast<std::int64_t>(std::min<std::uint32_t>(r.w, 512u)) * 5;
            score += static_cast<std::int64_t>(std::min<std::uint32_t>(flat_buildable_est, 40000u)) /
                     10;
            if (has_mountain) {
                score += 900;
            } else {
                score -= 700;
            }
            if (has_river) {
                score += 200;
            }
            if (!tc.ai_improved) {
                if (island_has_ore(*isl, tc.types, true)) {
                    score += 250;
                }
                if (island_has_ore(*isl, tc.types, false)) {
                    score += 250;
                }
            }
        } else {
            // Secondary resource colony: MUST supply the needed resource!
            bool supplies = false;
            if (want_good == kGoodsSalt && island_has_ore(*isl, tc.types, true)) {
                supplies = true;
                score += 1500;
            } else if (want_good == kGoodsIron && island_has_ore(*isl, tc.types, false)) {
                supplies = true;
                score += 1500;
            } else if (want_good == kGoodsSpices && island_has_crop(*isl, tc.types, kCropSpices)) {
                supplies = true;
                score += 1500;
            } else if (want_good == kGoodsTobacco && island_has_crop(*isl, tc.types, kCropTobacco)) {
                supplies = true;
                score += 1500;
            } else if (want_good == kGoodsSilkCloth && island_has_crop(*isl, tc.types, kCropSilk)) {
                supplies = true;
                score += 1500;
            } else if (want_good == kGoodsWine && island_has_crop(*isl, tc.types, kCropWine)) {
                supplies = true;
                score += 1500;
            }
            if (!supplies) {
                continue;
            }
        }

        const std::int64_t cx = r.x0 + static_cast<std::int64_t>(r.w / 2);
        const std::int64_t cy = r.y0 + static_cast<std::int64_t>(r.h / 2);
        const std::int64_t dist =
            std::abs(cx - (ship.pos.x >> 8)) + std::abs(cy - (ship.pos.y >> 8));
        score -= (want_good == 0u) ? dist : (dist * 3);

        // Avoid racing a closer rival ship to the exact same island at game start
        if (want_good == 0u) {
            for (const FixedPos& rs : rival_ships) {
                const std::int64_t rdist =
                    std::abs(cx - (rs.x >> 8)) + std::abs(cy - (rs.y >> 8));
                if (rdist + 20 < dist) {
                    score -= 600;
                }
            }
        }
        if (score > best_isl_score) {
            best_isl_score = score;
            best_isl = isl;
        }
    }

    if (best_isl == nullptr) {
        return std::nullopt;
    }

    // Scan validated coastal Kontor sites with a guaranteed open-water approach dock!
    const TileRect r = best_isl->rect();
    const auto vgrid = VertexGrid::of(*best_isl);
    if (!vgrid.ok()) {
        return std::nullopt;
    }
    // The best site is the passing one nearest the ship (or nearest visible mountain terrain for
    // ore/quarry colonies, staying 100% within fog-of-war terrain geometry without peeking ore
    // positions), testing cheap height-filtered candidates in order and stopping at the first pass.
    const bool mountain_colony =
        tc.ai_improved &&
        (want_good == kGoodsSalt || want_good == kGoodsIron || want_good == kGoodsGold ||
         want_good == kGoodsGems || want_good == kGoodsBricks || want_good == kGoodsMarble);
    std::int64_t anchor_x = ship.pos.x >> 8;
    std::int64_t anchor_y = ship.pos.y >> 8;
    if (mountain_colony && best_isl->terrain != nullptr &&
        best_isl->terrain->height.size() >= static_cast<std::size_t>(r.w) * r.h) {
        std::int64_t mx = 0, my = 0, mc = 0;
        const auto& hv = best_isl->terrain->height;
        const std::uint32_t mstep = (r.w >= 256u || r.h >= 256u) ? 4u : 2u;
        for (std::uint32_t ly = 0; ly < r.h; ly += mstep) {
            for (std::uint32_t lx = 0; lx < r.w; lx += mstep) {
                if (hv[static_cast<std::size_t>(ly) * r.w + lx] >= kAiQuarryMountainHeight) {
                    mx += r.x0 + static_cast<std::int64_t>(lx);
                    my += r.y0 + static_cast<std::int64_t>(ly);
                    ++mc;
                }
            }
        }
        if (mc > 0) {
            anchor_x = mx / mc;
            anchor_y = my / mc;
        }
    }
    struct Cand {
        std::int64_t dist;
        std::int64_t ship_dist;
        std::int32_t wx, wy;
    };
    auto near_coast = [&](std::int32_t wx, std::int32_t wy) -> bool {
        // Reject deep inland flat tiles (h=32..48) before sorting and running 4-rotation coast
        // checks — on 448x448 continents this shrinks candidates from ~48k to ~400.
        static constexpr std::int32_t kOff[8][2] = {
            {-4, 0}, {4, 0}, {0, -4}, {0, 4}, {-6, 0}, {6, 0}, {0, -6}, {0, 6}};
        for (const auto& o : kOff) {
            const auto p = vgrid.at(wx + o[0], wy + o[1]);
            if (!p.has_value() || *p <= 20u) {
                return true;
            }
        }
        return false;
    };
    std::vector<Cand> cands;
    for (std::uint32_t ly = 2; ly + 4 < r.h; ly += 2) {
        for (std::uint32_t lx = 2; lx + 4 < r.w; lx += 2) {
            const std::int32_t wx = r.x0 + static_cast<std::int32_t>(lx);
            const std::int32_t wy = r.y0 + static_cast<std::int32_t>(ly);
            const auto vh = vgrid.at(wx, wy);
            if (!vh.has_value() || *vh < 8u || *vh > 48u || !near_coast(wx, wy)) {
                continue;
            }
            const std::int64_t sdist =
                std::abs(wx - (ship.pos.x >> 8)) + std::abs(wy - (ship.pos.y >> 8));
            const std::int64_t adist = std::abs(wx - anchor_x) + std::abs(wy - anchor_y);
            cands.push_back(Cand{mountain_colony ? (adist + sdist / 2) : sdist, sdist, wx, wy});
        }
    }
    std::stable_sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) {
        return a.dist != b.dist ? (a.dist < b.dist) : (a.ship_dist < b.ship_dist);
    });
    for (const Cand& c : cands) {
        for (std::uint8_t rot = 0; rot < 4u; ++rot) {
            const auto [fw, fh] = footprint(*ktype, rot);
            const auto orig = site::centred_origin(c.wx, c.wy, fw, fh);
            if (!site::footprint_inside(best_isl->tiles, orig, fw, fh)) {
                continue;
            }
            if (site::footprint_ownership(best_isl->tiles, tc.cfg.neutral_owner, orig, fw, fh) !=
                site::Ownership::AllNeutral) {
                continue;
            }
            if (site::footprint_occupancy(best_isl->tiles, tc.types, *ktype, orig, fw, fh) !=
                site::Compat::Compatible) {
                continue;
            }
            if (site::coast_height_check(vgrid, *ktype, rot, orig).result !=
                site::TerrainResult::Accepted) {
                continue;
            }
            if (!founding_site_clear_of_figures(tc, sw, pl.index, static_cast<std::int32_t>(orig.x),
                                                static_cast<std::int32_t>(orig.y), fw, fh)) {
                continue;
            }
            const auto approach = find_unfounded_shore_approach(
                *best_isl, static_cast<std::int32_t>(orig.x), static_cast<std::int32_t>(orig.y),
                fw, fh, wts, tc);
            if (!approach.has_value()) {
                continue;
            }
            return ColonyTarget{best_isl,
                                c.wx,
                                c.wy,
                                static_cast<std::int32_t>(orig.x),
                                static_cast<std::int32_t>(orig.y),
                                rot,
                                *approach};
        }
    }
    return std::nullopt;
}

} // namespace

/// Manages ship unloading, fleet construction, secondary colonization, native AssignFreightRouteCmd
/// inter-island supply routes, warship patrol/interception, and ship repair!
/// Returns true if a resource-spending command (Found, Repair, Load, BuildShip, Recruit) was emitted.
std::uint32_t wanted_garrison(const AiProfile& prof, const CityCensus& capital) {
    if (capital.fortresses == 0u || (prof.kampftyp & 0x0Fu) == 0u) {
        return 0u;
    }
    const std::uint32_t base = (prof.kampftyp >= 9u) ? 6u : ((prof.kampftyp >= 5u) ? 4u : 2u);
    return base + (capital.tier >= kAiCitizenTier ? 2u : 0u);
}

namespace {

/// AI-LOG-5, improved mode only: a warship lying within reach of one of the player's warehouses
/// that holds ship cannons mounts as many as it has room for.
void arm_warships(const TickContext& tc, const Player& pl, const std::vector<CityCensus>& cities,
                  const std::vector<const Figure*>& ships, std::vector<Command>& out,
                  AiTraceSink* trace) {
    for (const Figure* ship : ships) {
        if (!is_warship_kind(ship->kind) || ship->nav->order.has_value()) {
            continue;
        }
        const std::uint32_t room = ship_max_cannons(tc.types, ship->kind);
        if (ship->cargo_88 >= room) {
            continue;
        }
        const std::int32_t sx = tile_of_q8(ship->pos.x);
        const std::int32_t sy = tile_of_q8(ship->pos.y);
        for (const CityCensus& cc : cities) {
            if (cc.kontor == nullptr) {
                continue;
            }
            const std::int32_t dx = cc.kontor->x - sx;
            const std::int32_t dy = cc.kontor->y - sy;
            const std::uint32_t stock = cc.stock_tons(kGoodsShipCannons);
            if (dx * dx + dy * dy > kAiArmReachSq || stock == 0u) {
                continue;
            }
            const std::uint32_t mount = std::min(stock, room - ship->cargo_88);
            out.push_back(Command{
                pl.index, make_ship_cannons_cmd({ship->id, static_cast<std::int32_t>(mount)})});
            emit_trace(trace, tc.tick, pl.index, cc.ref, "arm_warship", mount, sx, sy, "");
            break;
        }
    }
}

bool island_has_undiscovered_ore(const Island& isl, PlayerId owner) {
    for (const OreObject& ore : isl.ore_objects) {
        if (!std::binary_search(ore.discovered.begin(), ore.discovered.end(), owner)) {
            return true;
        }
    }
    return false;
}

bool island_has_prospectable_ore(const CityCensus& cc, PlayerId owner, const AiMemoryTurn& memory,
                                 std::uint64_t tick) {
    if (cc.island == nullptr) {
        return false;
    }
    for (std::size_t oi = 0; oi < cc.island->ore_objects.size(); ++oi) {
        const OreObject& ore = cc.island->ore_objects[oi];
        if (!std::binary_search(ore.discovered.begin(), ore.discovered.end(), owner) &&
            !memory.held_type(cc, kAiHoldScoutOre, static_cast<std::uint32_t>(oi), tick)) {
            return true;
        }
    }
    return false;
}

bool ship_holds_empty(const Figure& ship) {
    for (const auto& h : ship.holds) {
        if (h.goods != 0u && h.amount_88 > 0u) {
            return false;
        }
    }
    return true;
}

bool ship_has_embarked_crew(const SerialWorld& sw, PlayerId owner, FigureId ship_id) {
    const auto it = sw.figures().children.find(ship_id);
    if (it == sw.figures().children.end()) {
        return false;
    }
    for (const FigureId cid : it->second) {
        const Figure* sl = sw.find_figure(cid);
        if (sl != nullptr && !sl->expiry_stamp.has_value() && sl->owner == owner) {
            return true;
        }
    }
    return false;
}

/// Phase A.9 fair-play prospecting: disembarks the player's scout at any owned island with
/// undiscovered mountain deposits, walks the scout along verified `find_land_unit_path` routes to
/// each reachable mountain (where the 100-tick sim rule auto-prospects within 8 tiles), and
/// re-boards it to prospect later colonies. Returns the ship id reserved for scout ferry duty
/// this turn (if any) so exploration/freight never overwrites a scout-ferry MoveCmd.
FigureId run_ai_scout_prospecting(const TickContext& tc, const SerialWorld& sw,
                                  const WorldTileSource& wts, const Player& pl,
                                  const std::vector<CityCensus>& cities,
                                  const std::vector<const Figure*>& ships, AiMemoryTurn& memory,
                                  std::vector<Command>& out, AiTraceSink* trace,
                                  LandPathPool* land_paths_pool) {
    const Figure* scout = nullptr;
    for (const Slot si : sw.figures().non_wildlife_slots) {
        const auto& sl = sw.figures().list.slots[si];
        if (sl.has_value() && !sl->expiry_stamp.has_value() && sl->owner == pl.index &&
            sl->kind == kFigScout) {
            scout = &*sl;
            break;
        }
    }
    if (scout == nullptr) {
        return FigureId{};
    }

    // Embarked scout: disembark when its carrier ship is near the first owned island needing
    // prospecting (skipping cliff-locked deposits held in kAiHoldScoutOre so we never ping-pong).
    if (scout->parent.valid()) {
        const CityCensus* need_city = nullptr;
        for (const CityCensus& cc : cities) {
            if (island_has_prospectable_ore(cc, pl.index, memory, tc.tick)) {
                need_city = &cc;
                break;
            }
        }
        if (need_city == nullptr || need_city->kontor == nullptr) {
            return FigureId{};
        }
        const Figure* carrier = nullptr;
        for (const Figure* s : ships) {
            if (s->id == scout->parent) {
                carrier = s;
                break;
            }
        }
        if (carrier == nullptr || carrier->freight.has_value()) {
            return FigureId{};
        }
        const BuildingType* ktype = tc.types.find(need_city->kontor->type);
        if (ktype == nullptr) {
            return FigureId{};
        }
        const auto dock = find_kontor_water_dock(*need_city->island, *need_city->city,
                                                 *need_city->kontor, *ktype, wts, tc, carrier->pos,
                                                 true);
        if (!dock.has_value()) {
            return FigureId{};
        }
        const std::int64_t dx = static_cast<std::int64_t>(tile_of_q8(carrier->pos.x)) - dock->x;
        const std::int64_t dy = static_cast<std::int64_t>(tile_of_q8(carrier->pos.y)) - dock->y;
        if (dx * dx + dy * dy <= kAiScoutDisembarkRangeSq) {
            out.push_back(Command{pl.index, make_disembark_scout_cmd({carrier->id, 0, 0})});
            emit_trace(trace, tc.tick, pl.index, need_city->ref, "disembark_scout",
                       need_city->island->index.v, dock->x, dock->y, "prospect");
            return carrier->id;
        }
        if (ship_holds_empty(*carrier)) {
            if (!carrier->nav->order.has_value()) {
                const FixedPos to = tile_centre(*dock);
                out.push_back(Command{pl.index, MoveCmd{carrier->id, to.x, to.y}});
                emit_trace(trace, tc.tick, pl.index, need_city->ref, "sail_scout_prospect",
                           need_city->island->index.v, dock->x, dock->y, "prospect");
            }
            return carrier->id;
        }
        return FigureId{};
    }

    // Disembarked scout: wait while walking.
    if (!scout->transport.route.empty() && scout->transport.next < scout->transport.route.size()) {
        return FigureId{};
    }

    const std::int32_t sx = tile_of_q8(scout->pos.x);
    const std::int32_t sy = tile_of_q8(scout->pos.y);
    const CityCensus* scout_city = nullptr;
    for (const CityCensus& cc : cities) {
        if (cc.island == nullptr) {
            continue;
        }
        const TileRect r = cc.island->rect();
        if (sx >= r.x0 && sy >= r.y0 && sx < r.x0 + static_cast<std::int32_t>(r.w) &&
            sy < r.y0 + static_cast<std::int32_t>(r.h)) {
            scout_city = &cc;
            break;
        }
    }

    LandPathCache local_land_paths;
    LandPathCache* land_paths =
        (scout_city != nullptr && land_paths_pool != nullptr)
            ? &land_paths_pool->for_island(scout_city->island->index)
            : &local_land_paths;

    // If the scout is on an owned island that still has a reachable undiscovered ore, walk to the
    // nearest one using the exact sim pathfinder (0 TerrainRefused rejects). Sort by distance first
    // so we stop on the very first reachable ore, and cap failed cliff-locked probes to 1 per turn
    // so unreachable deposits never cause multi-A* spikes on a single AI tick.
    if (scout_city != nullptr &&
        island_has_prospectable_ore(*scout_city, pl.index, memory, tc.tick)) {
        const std::int64_t ore_rad_sq = static_cast<std::int64_t>(kScoutOreRadius) * kScoutOreRadius;
        struct OreCand {
            std::int64_t d2 = 0;
            std::size_t oi = 0;
            const OreObject* ore = nullptr;
        };
        std::vector<OreCand> cands;
        cands.reserve(scout_city->island->ore_objects.size());
        for (std::size_t oi = 0; oi < scout_city->island->ore_objects.size(); ++oi) {
            const OreObject& ore = scout_city->island->ore_objects[oi];
            if (std::binary_search(ore.discovered.begin(), ore.discovered.end(), pl.index)) {
                continue;
            }
            const auto ore_key = static_cast<std::uint32_t>(oi);
            if (memory.held_type(*scout_city, kAiHoldScoutOre, ore_key, tc.tick)) {
                continue;
            }
            const std::int64_t odx = static_cast<std::int64_t>(ore.x) - sx;
            const std::int64_t ody = static_cast<std::int64_t>(ore.y) - sy;
            const std::int64_t d2 = odx * odx + ody * ody;
            if (d2 <= ore_rad_sq) {
                // Already within auto-prospect range; wait for the 100-tick discovery pass.
                return FigureId{};
            }
            cands.push_back(OreCand{d2, oi, &ore});
        }
        std::sort(cands.begin(), cands.end(), [](const OreCand& a, const OreCand& b) {
            return a.d2 != b.d2 ? a.d2 < b.d2 : a.oi < b.oi;
        });
        for (const OreCand& c : cands) {
            const OreObject& ore = *c.ore;
            const auto ore_key = static_cast<std::uint32_t>(c.oi);
            const auto end = land_unit_path_end(*scout_city->island, tc.types, tc.cfg, scout->pos,
                                                ore.x, ore.y, land_paths);
            if (!end.has_value() || (end->x == sx && end->y == sy)) {
                memory.hold(*scout_city, kAiHoldScoutOre, tc.tick + kAiAvoidLeftIslandTicks,
                            ore_key);
                return FigureId{};
            }
            const std::int64_t edx = static_cast<std::int64_t>(end->x) - ore.x;
            const std::int64_t edy = static_cast<std::int64_t>(end->y) - ore.y;
            if (edx * edx + edy * edy > ore_rad_sq) {
                memory.hold(*scout_city, kAiHoldScoutOre, tc.tick + kAiAvoidLeftIslandTicks,
                            ore_key);
                return FigureId{}; // cliff-locked deposit; hold and test next deposit on the next AI turn
            }
            out.push_back(Command{pl.index,
                                  make_move_land_unit_cmd({scout->id, end->x, end->y})});
            emit_trace(trace, tc.tick, pl.index, scout_city->ref, "move_scout_prospect",
                       ore.type, end->x, end->y, "ore");
            return FigureId{};
        }
    }

    // No reachable undiscovered ore remains on the scout's island: check if another owned island
    // still needs prospecting, and if so board an idle empty trader ship at this island's dock.
    bool other_needs_prospect = false;
    for (const CityCensus& cc : cities) {
        if (&cc != scout_city && island_has_prospectable_ore(cc, pl.index, memory, tc.tick)) {
            other_needs_prospect = true;
            break;
        }
    }
    if (!other_needs_prospect || scout_city == nullptr || scout_city->kontor == nullptr) {
        return FigureId{};
    }
    const BuildingType* ktype = tc.types.find(scout_city->kontor->type);
    if (ktype == nullptr) {
        return FigureId{};
    }
    const auto dock = find_kontor_water_dock(*scout_city->island, *scout_city->city,
                                             *scout_city->kontor, *ktype, wts, tc, scout->pos,
                                             true);
    if (!dock.has_value()) {
        return FigureId{};
    }
    const std::int64_t sdx = static_cast<std::int64_t>(sx) - dock->x;
    const std::int64_t sdy = static_cast<std::int64_t>(sy) - dock->y;
    if (sdx * sdx + sdy * sdy > kAiScoutDisembarkRangeSq) {
        const auto end = land_unit_path_end(*scout_city->island, tc.types, tc.cfg, scout->pos,
                                            dock->x, dock->y, land_paths);
        if (end.has_value() && (end->x != sx || end->y != sy)) {
            const std::int64_t ddx = static_cast<std::int64_t>(end->x) - dock->x;
            const std::int64_t ddy = static_cast<std::int64_t>(end->y) - dock->y;
            if (ddx * ddx + ddy * ddy <= kAiScoutDisembarkRangeSq) {
                out.push_back(
                    Command{pl.index, make_move_land_unit_cmd({scout->id, end->x, end->y})});
                emit_trace(trace, tc.tick, pl.index, scout_city->ref, "move_scout_board",
                           scout_city->island->index.v, end->x, end->y, "dock");
            }
        }
        return FigureId{};
    }
    for (const Figure* s : ships) {
        if (is_warship_kind(s->kind) || s->freight.has_value() || !ship_holds_empty(*s) ||
            ship_has_embarked_crew(sw, pl.index, s->id)) {
            continue;
        }
        const std::int64_t bdx = static_cast<std::int64_t>(tile_of_q8(s->pos.x)) - sx;
        const std::int64_t bdy = static_cast<std::int64_t>(tile_of_q8(s->pos.y)) - sy;
        if (bdx * bdx + bdy * bdy <= kAiScoutDisembarkRangeSq) {
            out.push_back(Command{pl.index, make_disembark_scout_cmd({s->id, 0, 0})});
            emit_trace(trace, tc.tick, pl.index, scout_city->ref, "board_scout",
                       scout_city->island->index.v, sx, sy, "prospect_colony");
            return s->id;
        }
        if (!s->nav->order.has_value()) {
            const FixedPos to = tile_centre(*dock);
            out.push_back(Command{pl.index, MoveCmd{s->id, to.x, to.y}});
            emit_trace(trace, tc.tick, pl.index, scout_city->ref, "sail_board_scout",
                       scout_city->island->index.v, dock->x, dock->y, "prospect_colony");
            return s->id;
        }
    }
    return FigureId{};
}

/// Phase D.2: sends an idle empty trader ship to purchase a scarce tier-blocking good from a
/// native settlement (kind 14) or a trade-agreement partner's Kontor on a seen island.
bool run_foreign_trade_trip(const TickContext& tc, const SerialWorld& sw,
                            const WorldTileSource& wts, const Player& pl,
                            const CityCensus& capital, const Figure& ship,
                            AiMemoryTurn& memory, std::vector<Command>& out, AiTraceSink* trace) {
    if (capital.city == nullptr || (!pl.free_build && pl.money <= kAiForeignBuyGoldCushion)) {
        return false;
    }
    const FigureType* ft = tc.types.find_figure_type(ship.kind);
    if (ft == nullptr || !ft->nav.has_value()) {
        return false;
    }
    const std::size_t hold_limit =
        std::min<std::size_t>(ship.holds.size(), ft->nav->hold_count_a);
    const std::uint32_t hold_cap_t =
        std::max<std::uint32_t>(1u, ft->capacity_88 / kTon);
    if (hold_limit == 0u) {
        return false;
    }
    std::vector<GoodsId> scarce;
    for (const GoodsId g : city_goods(capital, tc)) {
        if (g == kGoodsWood || g == kGoodsRopes || g == kGoodsHerbs) {
            continue;
        }
        if (g == kGoodsFood && capital.stock_tons(kGoodsFood) >= kAiFoodEmergencyTons) {
            continue;
        }
        if (capital.stock_tons(g) < kAiForeignBuyThresholdTons &&
            city_supply(capital, tc, g).available_88 == 0u) {
            scarce.push_back(g);
        }
    }
    if (scarce.empty()) {
        return false;
    }
    const std::int64_t sx = tile_of_q8(ship.pos.x);
    const std::int64_t sy = tile_of_q8(ship.pos.y);

    struct Offer {
        const Island* island = nullptr;
        const City* city = nullptr;
        const Building* kontor = nullptr;
        const BuildingType* ktype = nullptr;
        TileXY dock{0, 0};
        GoodsId good = 0u;
        std::uint32_t tons = 0u;
        std::int64_t total_cost = 0;
        std::int64_t dist = 0;
    };
    std::optional<Offer> best;

    for (std::uint32_t i = 0; i < tc.islands.count(); ++i) {
        const Island* isl = sw.island(IslandId{i});
        if (isl == nullptr || !isl->terrain ||
            !std::binary_search(isl->players_present.begin(), isl->players_present.end(),
                                pl.index)) {
            continue;
        }
        for (const auto& copt : isl->cities) {
            if (!copt.has_value() || copt->owner == pl.index ||
                copt->trade_lists.size() <= kSellList) {
                continue;
            }
            const Player* seller = sw.players().find(copt->owner);
            if (seller == nullptr || seller->state != PlayerState::Alive ||
                players_at_war(sw.players(), pl.index, seller->index)) {
                continue;
            }
            const bool is_native_or_ft =
                seller->kind == kAiNativePlayerKind || seller->kind == kAiFreeTraderPlayerKind;
            if (!is_native_or_ft) {
                const Relation* rel = find_relation(pl, seller->index);
                const Relation* srel = find_relation(*seller, pl.index);
                const bool has_trade =
                    (rel != nullptr && rel->trade != 0u) || (srel != nullptr && srel->trade != 0u);
                if (!has_trade) {
                    continue;
                }
            }
            const Building* kontor = nullptr;
            const BuildingType* ktype = nullptr;
            for (const auto& list : copt->index.lists) {
                for (const auto& slot : list.slots) {
                    if (slot.has_value() && is_kontor_type(slot->type.v)) {
                        kontor = &*slot;
                        ktype = tc.types.find(slot->type);
                        break;
                    }
                }
                if (kontor != nullptr) {
                    break;
                }
            }
            if (kontor == nullptr || ktype == nullptr) {
                continue;
            }
            const bool docked_here = ship_in_warehouse_dock_range(
                *isl, *copt, *kontor, *ktype, tc.rules.cargo, ship.pos);
            for (const GoodsId g : scarce) {
                if (g >= copt->stock.stock.size()) {
                    continue;
                }
                const std::uint32_t port_key = (i << kAiProfileMixShift) | g;
                if (tc.ai_improved &&
                    memory.player_holds(kAiHoldForeignEmpty, port_key, tc.tick)) {
                    continue;
                }
                const TradeEntry* te = nullptr;
                for (const TradeEntry& e : copt->trade_lists[kSellList]) {
                    if (e.goods == g && e.price > 0u) {
                        te = &e;
                        break;
                    }
                }
                if (te == nullptr) {
                    continue;
                }
                // A6 common info model: off-sight, plan from published trade offers only; verify
                // actual surplus above keep-floor once docked in warehouse range.
                std::uint32_t avail_t = kAiForeignBuyTargetTons;
                if (!tc.ai_improved || docked_here) {
                    if (copt->stock.stock[g] <= te->amount_88 + kTon) {
                        if (tc.ai_improved && docked_here) {
                            memory.hold_player(kAiHoldForeignEmpty, port_key,
                                               tc.tick + kAiForeignEmptyCooldownTicks);
                        }
                        continue;
                    }
                    avail_t = static_cast<std::uint32_t>(
                        (copt->stock.stock[g] - te->amount_88) / kTon);
                }
                std::uint32_t want_t =
                    std::min({avail_t, kAiForeignBuyTargetTons, hold_cap_t});
                if (!pl.free_build) {
                    const std::int64_t budget = pl.money - kAiForeignBuyGoldCushion;
                    if (budget < static_cast<std::int64_t>(te->price)) {
                        continue;
                    }
                    const auto afford_t = static_cast<std::uint32_t>(
                        budget / static_cast<std::int64_t>(te->price));
                    want_t = std::min(want_t, afford_t);
                }
                if (want_t == 0u) {
                    continue;
                }
                const std::int64_t cost =
                    static_cast<std::int64_t>(want_t) * static_cast<std::int64_t>(te->price);
                const auto dock = find_kontor_water_dock(*isl, *copt, *kontor, *ktype, wts, tc,
                                                         ship.pos, true);
                if (!dock.has_value()) {
                    continue;
                }
                const std::int64_t dist = std::abs(dock->x - sx) + std::abs(dock->y - sy);
                if (!best.has_value() || dist < best->dist) {
                    best = Offer{isl, &*copt, kontor, ktype, *dock, g, want_t, cost, dist};
                }
            }
        }
    }
    if (!best.has_value()) {
        return false;
    }
    if (ship_in_warehouse_dock_range(*best->island, *best->city, *best->kontor, *best->ktype,
                                     tc.rules.cargo, ship.pos)) {
        for (std::size_t hi = 0; hi < hold_limit; ++hi) {
            if (ship.holds[hi].goods == 0u && ship.holds[hi].amount_88 == 0u) {
                LoadCmd lc;
                lc.ship = ship.id;
                lc.warehouse = best->kontor->id;
                lc.hold = static_cast<std::uint32_t>(hi);
                lc.goods = best->good;
                lc.tons = best->tons;
                out.push_back(Command{pl.index, lc});
                memory.spend(best->total_cost);
                emit_trace(trace, tc.tick, pl.index, capital.ref, "foreign_trade_buy", best->good,
                           static_cast<std::int32_t>(best->tons),
                           static_cast<std::int32_t>(best->city->owner.v), "foreign_kontor");
                return true;
            }
        }
        return false;
    }
    const FixedPos to = tile_centre(best->dock);
    out.push_back(Command{pl.index, MoveCmd{ship.id, to.x, to.y}});
    emit_trace(trace, tc.tick, pl.index, capital.ref, "sail_foreign_trade", best->good,
               best->dock.x, best->dock.y, "foreign_kontor");
    return false;
}

} // namespace

std::uint32_t trader_limit(const std::vector<CityCensus>& cities, const TickContext& tc) {
    std::uint32_t limit = kMaxTraderShips;
    if (!tc.ai_improved || cities.size() < kAiSupplyRouteStops ||
        cities.front().tier < kAiCitizenTier || !tc.freight_receipts) {
        return limit;
    }
    const auto goods = city_goods(cities.front(), tc);
    for (const auto& c : cities) {
        if (!c.is_capital && c.kontor && std::any_of(goods.begin(), goods.end(), [&](GoodsId g) {
                return sustained_import(cities.front(), tc, g, c.kontor->id);
            })) {
            if (++limit >= kAiEstablishedFleetMax) {
                break;
            }
        }
    }
    return limit;
}

bool run_ai_fleet_and_colonies(const TickContext& tc, const SerialWorld& sw,
                               const WorldTileSource& wts, const Player& pl, const AiProfile& prof,
                               const std::vector<CityCensus>& cities, AiMemoryTurn& memory,
                               std::vector<Command>& out, AiTraceSink* trace,
                               LandPathPool* land_paths) {
    // Gather all live ships belonging to this AI
    std::vector<const Figure*> ships;
    std::uint32_t trader_ships = 0;
    std::uint32_t war_ships = 0;
    std::uint32_t freight_ships = 0;
    std::uint32_t on_stocks = 0;
    for (const Slot si : sw.figures().non_wildlife_slots) {
        const auto& sl = sw.figures().list.slots[si];
        if (!sl.has_value() || sl->expiry_stamp.has_value() || sl->parent.valid() ||
            !sl->nav.has_value() || sl->owner != pl.index) {
            continue;
        }
        if (tc.mission != nullptr && tc.mission->leads(sl->id)) {
            continue; // the scenario's script steers it
        }
        if ((sl->state_word & tc.rules.nav.move_blocked_mask) != 0u) {
            // A ship on the stocks counts for the fleet, but cannot sail yet.
            if ((sl->state_word & kShipOnStocksState) != 0u) {
                ++(is_warship_kind(sl->kind) ? war_ships : trader_ships);
                ++on_stocks;
            }
            continue;
        }
        ships.push_back(&*sl);
        if (sl->freight.has_value() && sl->freight->status == FreightStatus::Running) {
            ++freight_ships;
        }
        if (is_warship_kind(sl->kind)) {
            ++war_ships;
        } else {
            ++trader_ships;
        }
    }
    for (const auto& ord : sw.shipyard_orders()) {
        if (ord.owner == pl.index) {
            ++(is_warship_kind(ord.ship_kind) ? war_ships : trader_ships);
            ++on_stocks;
        }
    }

    // --- CASE A: 0 Cities yet -> Explore, Sail to Best Temperate Island & Found Capital Kontor ---
    if (cities.empty()) {
        if (ships.empty()) {
            return false;
        }
        const BuildingType* ktype = tc.types.find(TypeId{kTypeKontor});
        if (ktype == nullptr) {
            return false;
        }
        const Figure* flagship = nullptr;
        for (const Figure* s : ships) {
            if (payment::prepare(s->holds, pl.money, *ktype).ok()) {
                flagship = s;
                break;
            }
        }
        if (flagship == nullptr) {
            return false;
        }
        auto target = select_colony_target(
            tc, sw, wts, pl, *flagship, 0u, memory,
            tc.ai_improved && tc.tick < kAiCapitalExploreFallbackTicks);
        if (tc.ai_improved && !target.has_value()) {
            if (!flagship->nav->order.has_value() &&
                !run_exploration(tc, sw, wts, pl, *flagship, cities, memory, out, trace)) {
                target = select_colony_target(tc, sw, wts, pl, *flagship, 0u, memory, false);
            }
        }
        if (!target.has_value()) {
            return false;
        }
        if (site::within_range(target->click_x, target->click_y, flagship->pos)) {
            FoundCmd fc;
            fc.ship = flagship->id;
            fc.click_x = target->click_x;
            fc.click_y = target->click_y;
            fc.placement.type = TypeId{kTypeKontor};
            fc.placement.x = target->orig_x;
            fc.placement.y = target->orig_y;
            fc.placement.rotation = target->rot;
            out.push_back(Command{pl.index, fc});
            emit_trace(trace, tc.tick, pl.index, CityRef{}, "found_capital", kTypeKontor,
                       target->orig_x, target->orig_y, "initial_kontor");
            return true;
        } else if (!flagship->nav->order.has_value()) {
            out.push_back(Command{pl.index,
                                  MoveCmd{flagship->id, target->approach.x * 256 + 128,
                                          target->approach.y * 256 + 128}});
            emit_trace(trace, tc.tick, pl.index, CityRef{}, "sail_to_found", target->island->index.v,
                       target->approach.x, target->approach.y, "approach_capital");
        }
        return false;
    }

    const CityCensus& capital = cities[0];
    const BuildingType* cap_ktype =
        capital.kontor != nullptr ? tc.types.find(capital.kontor->type) : nullptr;
    const auto cap_dock =
        (capital.kontor != nullptr && cap_ktype != nullptr)
            ? find_kontor_water_dock(*capital.island, *capital.city, *capital.kontor, *cap_ktype,
                                     wts, tc, FixedPos{0, 0}, false, &sw.figures())
            : std::nullopt;

    // The good the next colony is for: in the improved mode by its worth (AI-LOG-2), else by
    // the original's fixed order.
    // The warehouse alone is cheap. A further outpost also needs the first working
    // chain and a ship. Apply this check before earmarking cargo, and let an already
    // funded expedition finish even if the capital has since paid for its supplies.
    // Allow core specialized resource colonies (up to essential_colony_cap: 4 at Settler, 5 at
    // Citizen+) while solvent above kAiColonyExpeditionMinGold so capitals can secure Salt,
    // Spices, Tobacco, and Merchant luxuries; extra expansion colonies require profile gold + surplus.
    const AiProfileWeights pw = ai_profile_weights(prof);
    const std::size_t essential_colony_cap =
        capital.tier >= kAiCitizenTier ? kAiCitizenEssentialColonyCap : kAiEssentialColonyCap;
    const bool past_essential_colonies = cities.size() >= essential_colony_cap;
    const bool defer_colony =
        tc.ai_improved && cities.size() > 1u && !pl.free_build && !tc.rules.free_build_cheat &&
        !memory.reserved(kAiPlanColony) &&
        (ai_debt_step(pl.money) != AiDebtStep::None ||
         (past_essential_colonies
              ? (pl.money < pw.first_colony_min_gold || memory.budget().net_per_minute < 0)
              : pl.money < kAiColonyExpeditionMinGold));
    const GoodsId need_col = !tc.ai_improved ? find_needed_colony_resource(tc, sw, cities)
                              : defer_colony ? 0u : ai_colony_good(tc, sw, pl, cities, memory);

    // --- CASE B: Unload / Repair / Combat / Freight on every live ship ---
    const auto has_attack_water_near = [&](std::int32_t tx, std::int32_t ty) -> bool {
        const std::int32_t ww = static_cast<std::int32_t>(tc.settings.world_width);
        const std::int32_t wh = static_cast<std::int32_t>(tc.settings.world_height);
        for (std::int32_t rad = kAiAttackMoveWaterSearchMin; rad <= kAiAttackMoveWaterSearchMax;
             ++rad) {
            for (std::int32_t oy = -rad; oy <= rad; ++oy) {
                for (std::int32_t ox = -rad; ox <= rad; ++ox) {
                    if (ox * ox + oy * oy > rad * rad) {
                        continue;
                    }
                    const std::int32_t wx = tx + ox;
                    const std::int32_t wy = ty + oy;
                    if (wx >= kAiAttackMoveWaterSearchMin && wy >= kAiAttackMoveWaterSearchMin &&
                        wx + kAiAttackMoveWaterSearchMin < ww &&
                        wy + kAiAttackMoveWaterSearchMin < wh && wts.tile_is_water(wx, wy)) {
                        return true;
                    }
                }
            }
        }
        return false;
    };
    std::vector<const Figure*> free_traders;
    const Figure* free_colony_ship = nullptr;
    std::uint32_t warship_ord = 0u;
    // A scenario's ATTACK_AREA names the target; until the script allows sea fights (the low two bits
    // of KAMPFTYP) the fleet with such an order only defends its own cities.
    const MissionAttack* attack = tc.mission != nullptr ? tc.mission->attack_of(pl.index) : nullptr;
    const bool hold_fire = attack != nullptr && (prof.kampftyp & 3u) == 0u;
    const auto near_own_city = [&](const Figure& f) {
        return std::any_of(cities.begin(), cities.end(), [&](const CityCensus& cc) {
            const std::int64_t dx = (f.pos.x >> kAiFixedPosTileShift) - cc.hub.x;
            const std::int64_t dy = (f.pos.y >> kAiFixedPosTileShift) - cc.hub.y;
            return dx * dx + dy * dy <= kAiHoldFireRadiusTiles * kAiHoldFireRadiusTiles;
        });
    };
    for (const Figure* ship : ships) {
        // B1. Damaged ship repair at home harbor!
        const FigureType* ft = tc.types.find_figure_type(ship->kind);
        const std::uint32_t max_hp =
            (ft != nullptr && ft->nav.has_value() && ft->nav->max_hp > 0u) ? ft->nav->max_hp : 100u;
        const std::uint32_t cur_hp = ship->nav->health.value_or(max_hp);
        std::uint32_t retreat_pct = kRepairHpPercent;
        bool hold_for_kill = false;
        if (tc.ai_improved && is_warship_kind(ship->kind) && ship->cargo_88 > 0u) {
            const std::int64_t engage_sq =
                (static_cast<std::int64_t>(kAiNavalCannonRangeTiles + 2) * 256LL) *
                (static_cast<std::int64_t>(kAiNavalCannonRangeTiles + 2) * 256LL);
            const std::uint32_t my_pct = (cur_hp * 100u) / std::max<std::uint32_t>(1u, max_hp);
            for (const Slot osi : sw.figures().non_wildlife_slots) {
                const auto& osl = sw.figures().list.slots[osi];
                if (!osl.has_value() || osl->expiry_stamp.has_value() || osl->parent.valid() ||
                    !osl->nav.has_value() || !players_at_war(sw.players(), pl.index, osl->owner)) {
                    continue;
                }
                const std::int64_t edx = static_cast<std::int64_t>(osl->pos.x) - ship->pos.x;
                const std::int64_t edy = static_cast<std::int64_t>(osl->pos.y) - ship->pos.y;
                if (edx * edx + edy * edy <= engage_sq) {
                    retreat_pct = kEngagedWarshipRetreatHpPercent;
                    const FigureType* eft = tc.types.find_figure_type(osl->kind);
                    const std::uint32_t emax =
                        (eft != nullptr && eft->nav.has_value() && eft->nav->max_hp > 0u)
                            ? eft->nav->max_hp
                            : 100u;
                    const std::uint32_t ecur = osl->nav->health.value_or(emax);
                    const std::uint32_t epct = (ecur * 100u) / std::max<std::uint32_t>(1u, emax);
                    if (epct < my_pct && my_pct >= 15u) {
                        hold_for_kill = true; // finish off a nearly sunk enemy rather than fleeing
                    }
                    break;
                }
            }
        }
        if (!hold_for_kill && cur_hp * 100u < max_hp * retreat_pct && cap_dock.has_value()) {
            const std::int64_t rx =
                (tc.ai_improved && capital.kontor != nullptr) ? capital.kontor->x : cap_dock->x;
            const std::int64_t ry =
                (tc.ai_improved && capital.kontor != nullptr) ? capital.kontor->y : cap_dock->y;
            const std::int64_t dx = (ship->pos.x >> 8) - rx;
            const std::int64_t dy = (ship->pos.y >> 8) - ry;
            const std::int64_t max_d2 =
                tc.ai_improved ? kAiRepairRangeSq : (kDockArrivalTiles * kDockArrivalTiles);
            if (dx * dx + dy * dy <= max_d2) {
                if (pl.money >= 600 || pl.free_build) {
                    out.push_back(Command{pl.index, make_repair_ship_cmd({ship->id})});
                    emit_trace(trace, tc.tick, pl.index, capital.ref, "repair_ship", ship->kind,
                               cap_dock->x, cap_dock->y, "low_hp");
                    return true;
                }
            } else if (!ship->nav->order.has_value() && !ship->freight.has_value()) {
                out.push_back(Command{
                    pl.index, MoveCmd{ship->id, cap_dock->x * 256 + 128, cap_dock->y * 256 + 128}});
                emit_trace(trace, tc.tick, pl.index, capital.ref, "retreat_repair", ship->kind,
                           cap_dock->x, cap_dock->y, "low_hp");
            }
            continue;
        }

        // B2. Recover failed freight routes cleanly
        if (ship->freight.has_value()) {
            if (ship->freight->status == FreightStatus::Failed &&
                (pl.flags_a0 & kAiTemporaryController) == 0u) {
                out.push_back(Command{pl.index, ControlFreightRouteCmd{ship->id, FreightControl::Cancel}});
                emit_trace(trace, tc.tick, pl.index, capital.ref, "cancel_failed_freight",
                           static_cast<std::uint32_t>(ship->freight->last_reject), 0, 0, "recover");
            }
            continue;
        }

        // B3. Warship patrol, interception, harbour blockade, and route escort (Phase E.4)
        if (is_warship_kind(ship->kind)) {
            if ((ship->state_word & tc.rules.nav.move_blocked_mask) != 0u) {
                continue;
            }
            const std::uint32_t my_war_idx = warship_ord++;
            const bool armed = ship->cargo_88 > 0u;
            const Figure* hostile = nullptr;
            std::int64_t best_d2 =
                (kInterceptRadiusTiles * 256LL) * (kInterceptRadiusTiles * 256LL);
            for (const Slot osi : sw.figures().non_wildlife_slots) {
                const auto& osl = sw.figures().list.slots[osi];
                if (!osl.has_value() || osl->expiry_stamp.has_value() || osl->parent.valid() ||
                    !osl->nav.has_value() || osl->owner == pl.index) {
                    continue;
                }
                if (!players_at_war(sw.players(), pl.index, osl->owner)) {
                    continue;
                }
                // A6 common info model: in improved mode, warships only intercept hostile ships
                // actually sighted within fog-of-war observation range of own ships or cities.
                if (tc.ai_improved && !ship_sighted_by(sw, pl.index, cities, *osl)) {
                    continue;
                }
                if (hold_fire && !near_own_city(*osl)) {
                    continue;
                }
                const std::int64_t dx = static_cast<std::int64_t>(osl->pos.x) - ship->pos.x;
                const std::int64_t dy = static_cast<std::int64_t>(osl->pos.y) - ship->pos.y;
                const std::int64_t d2 = dx * dx + dy * dy;
                if (d2 < best_d2) {
                    best_d2 = d2;
                    hostile = &*osl;
                }
            }
            if (hostile != nullptr) {
                const std::int32_t htx = hostile->pos.x >> kAiFixedPosTileShift;
                const std::int32_t hty = hostile->pos.y >> kAiFixedPosTileShift;
                if (best_d2 <= kAiStandoffStopSq && ship->nav->order.has_value()) {
                    const std::int64_t odx =
                        static_cast<std::int64_t>(ship->nav->order->target_x_q8) - hostile->pos.x;
                    const std::int64_t ody =
                        static_cast<std::int64_t>(ship->nav->order->target_y_q8) - hostile->pos.y;
                    if (odx * odx + ody * ody <= kAiStandoffStopSq) {
                        out.push_back(Command{pl.index, StopCmd{ship->id}});
                    }
                } else if (tc.ai_improved && armed && has_attack_water_near(htx, hty)) {
                    out.push_back(Command{
                        pl.index, make_attack_move_cmd(AttackMovePayload{ship->id, htx, hty, 0u})});
                    emit_trace(trace, tc.tick, pl.index, capital.ref, "warship_attack_move",
                               hostile->owner.v, htx, hty, "engage_ship");
                } else if (best_d2 > kAiStandoffCloseInSq && !ship->nav->order.has_value()) {
                    const FixedPos goal = find_naval_standoff_point(
                        sw, wts, static_cast<std::int32_t>(tc.settings.world_width),
                        static_cast<std::int32_t>(tc.settings.world_height), ship->id, ship->pos,
                        hostile->pos);
                    out.push_back(Command{pl.index, MoveCmd{ship->id, goal.x, goal.y}});
                    emit_trace(trace, tc.tick, pl.index, capital.ref, "warship_intercept",
                               hostile->owner.v, goal.x >> kAiFixedPosTileShift,
                               goal.y >> kAiFixedPosTileShift, "engage");
                }
                continue;
            }
            // Improved mode: when at war with a surplus fleet (>= 2 warships), send extra armed
            // warships to blockade/bombard a seen enemy harbour; keep the first warship on home
            // defence or escorting an active trade route.
            if (tc.ai_improved && armed && !ship->nav->order.has_value()) {
                if (war_ships >= kAiBlockadeMinFleet && my_war_idx > 0u && !hold_fire) {
                    const Building* enemy_kontor = nullptr;
                    bool found_ordered = false;
                    std::int64_t best_kd2 = std::numeric_limits<std::int64_t>::max();
                    for (std::uint32_t ii = 0u; ii < tc.islands.count(); ++ii) {
                        const Island* isl = sw.island(IslandId{ii});
                        if (isl == nullptr) {
                            continue;
                        }
                        const TileRect ir = isl->rect();
                        const bool ordered =
                            attack != nullptr && attack->x0 < ir.x0 + static_cast<std::int32_t>(ir.w) &&
                            attack->x1 >= ir.x0 &&
                            attack->y0 < ir.y0 + static_cast<std::int32_t>(ir.h) &&
                            attack->y1 >= ir.y0;
                        if ((found_ordered && !ordered) ||
                            (!ordered && !std::binary_search(isl->players_present.begin(),
                                                             isl->players_present.end(),
                                                             pl.index))) {
                            continue;
                        }
                        for (const auto& copt : isl->cities) {
                            if (!copt.has_value() || copt->owner == pl.index ||
                                !players_at_war(sw.players(), pl.index, copt->owner)) {
                                continue;
                            }
                            const Player* epl = sw.players().find(copt->owner);
                            if (epl == nullptr || !is_human_or_ai_kind(epl->kind)) {
                                continue;
                            }
                            for (const auto& list : copt->index.lists) {
                                for (const auto& bsl : list.slots) {
                                    if (!bsl.has_value() || !is_kontor_type(bsl->type.v)) {
                                        continue;
                                    }
                                    if (!has_attack_water_near(bsl->x, bsl->y)) {
                                        continue;
                                    }
                                    const std::int64_t dx =
                                        static_cast<std::int64_t>(bsl->x) -
                                        (ship->pos.x >> kAiFixedPosTileShift);
                                    const std::int64_t dy =
                                        static_cast<std::int64_t>(bsl->y) -
                                        (ship->pos.y >> kAiFixedPosTileShift);
                                    const std::int64_t kd2 = dx * dx + dy * dy;
                                    if (kd2 < best_kd2 || (ordered && !found_ordered)) {
                                        best_kd2 = kd2;
                                        found_ordered = ordered;
                                        enemy_kontor = &*bsl;
                                    }
                                }
                            }
                        }
                    }
                    if (enemy_kontor != nullptr) {
                        const std::int64_t range2 =
                            static_cast<std::int64_t>(kAiNavalCannonRangeTiles) *
                            kAiNavalCannonRangeTiles;
                        if (best_kd2 > range2) {
                            out.push_back(Command{
                                pl.index,
                                make_attack_move_cmd(AttackMovePayload{
                                    ship->id, enemy_kontor->x, enemy_kontor->y, 0u})});
                            emit_trace(trace, tc.tick, pl.index, capital.ref, "warship_blockade",
                                       enemy_kontor->type.v, enemy_kontor->x, enemy_kontor->y,
                                       "harbour_blockade");
                        }
                        continue;
                    }
                }
                // A7: Escort an active freight ship ONLY when at war with a rival faction (not in
                // peacetime with zero active threat).
                bool at_war_rival = false;
                for (const Relation& r : pl.relations) {
                    if (r.war != 0u) {
                        const Player* op = sw.players().find(r.other);
                        if (op != nullptr && op->state == PlayerState::Alive &&
                            is_human_or_ai_kind(op->kind)) {
                            at_war_rival = true;
                            break;
                        }
                    }
                }
                if (at_war_rival && freight_ships > 0u) {
                    const Figure* escort_target = nullptr;
                    for (const Figure* s : ships) {
                        if (s->freight.has_value() &&
                            s->freight->status == FreightStatus::Running) {
                            escort_target = s;
                            break;
                        }
                    }
                    if (escort_target != nullptr) {
                        const std::int64_t edx =
                            (escort_target->pos.x >> kAiFixedPosTileShift) -
                            (ship->pos.x >> kAiFixedPosTileShift);
                        const std::int64_t edy =
                            (escort_target->pos.y >> kAiFixedPosTileShift) -
                            (ship->pos.y >> kAiFixedPosTileShift);
                        if (edx * edx + edy * edy >
                            static_cast<std::int64_t>(kAiEscortMaxDistTiles) *
                                kAiEscortMaxDistTiles) {
                            out.push_back(Command{
                                pl.index,
                                MoveCmd{ship->id, escort_target->pos.x, escort_target->pos.y}});
                            emit_trace(trace, tc.tick, pl.index, capital.ref, "warship_escort",
                                       escort_target->kind,
                                       escort_target->pos.x >> kAiFixedPosTileShift,
                                       escort_target->pos.y >> kAiFixedPosTileShift,
                                       "route_escort");
                            continue;
                        }
                    }
                }
            }
            if (!ship->nav->order.has_value() && cap_dock.has_value()) {
                // Gentle patrol near capital harbor
                const std::uint64_t h = det_mix(ship->id.v, tc.tick / 15000u, pl.index.v);
                const std::int32_t px = std::clamp<std::int32_t>(
                    cap_dock->x + static_cast<std::int32_t>(h % 17u) - 8, 4,
                    static_cast<std::int32_t>(tc.settings.world_width) - 5);
                const std::int32_t py = std::clamp<std::int32_t>(
                    cap_dock->y + static_cast<std::int32_t>((h >> 8) % 17u) - 8, 4,
                    static_cast<std::int32_t>(tc.settings.world_height) - 5);
                if (wts.tile_is_water(px, py)) {
                    out.push_back(
                        Command{pl.index, MoveCmd{ship->id, px * 256 + 128, py * 256 + 128}});
                }
            }
            continue;
        }

        // B4. Trader ship: check if carrying cargo that should be unloaded at nearest owned Kontor
        // (unless ship is actively loading or sailing on a colony-founding expedition!)
        std::uint32_t cargo_wood = 0, cargo_tools = 0, cargo_bricks = 0, cargo_other = 0,
                      cargo_total = 0;
        for (const auto& h : ship->holds) {
            const std::uint32_t t = static_cast<std::uint32_t>(h.amount_88 / kTon);
            cargo_total += t;
            if (h.goods == kGoodsWood) {
                cargo_wood += t;
            } else if (h.goods == kGoodsTools) {
                cargo_tools += t;
            } else if (h.goods == kGoodsBricks) {
                cargo_bricks += t;
            } else if (t > 0u) {
                cargo_other += t;
            }
        }

        // Check if this ship is near a secondary colony that needs wood/tools/bricks unloaded, OR
        // if this is the initial capital unload right after founding.
        const CityCensus* unload_city = &capital;
        std::int64_t nearest_city_d2 = std::numeric_limits<std::int64_t>::max();
        for (const auto& cc : cities) {
            if (cc.kontor == nullptr) {
                continue;
            }
            const std::int64_t dx = static_cast<std::int64_t>(cc.kontor->x) * 256 - ship->pos.x;
            const std::int64_t dy = static_cast<std::int64_t>(cc.kontor->y) * 256 - ship->pos.y;
            const std::int64_t d2 = dx * dx + dy * dy;
            if (d2 < nearest_city_d2) {
                nearest_city_d2 = d2;
                unload_city = &cc;
            }
        }

        const GoodsId need_col_check = need_col;
        // Gate secondary colonization on Settlers (`capital.tier >= 1u`) so the capital finishes
        // Chapel/Tavern & upgrades before exporting Wood/Tools/Bricks to colonies!
        const bool want_expand_colony =
            (cities.size() < prof.max_stadt) && (capital.tier >= 1u) && (need_col_check != 0u);
        const bool ship_is_colony_expedition =
            want_expand_colony && (cargo_other == 0u) &&
            ((cargo_wood >= 15u && cargo_tools >= 8u) ||
             (unload_city == &capital &&
              (cargo_wood > 0u || cargo_tools > 0u || (!tc.ai_improved && cargo_bricks > 0u)) &&
              capital.stock_tons(kGoodsWood) + cargo_wood >=
                  (tc.ai_improved ? kAiColonyMinTotalWood : 24u) &&
              capital.stock_tons(kGoodsTools) + cargo_tools >=
                  (tc.ai_improved ? kAiColonyMinTotalTools : 14u)));

        if (cargo_total > 0u && !ship_is_colony_expedition && unload_city->kontor != nullptr) {
            const BuildingType* uktype = tc.types.find(unload_city->kontor->type);
            if (uktype != nullptr) {
                if (ship_in_warehouse_dock_range(*unload_city->island, *unload_city->city,
                                                 *unload_city->kontor, *uktype, tc.rules.cargo,
                                                 ship->pos)) {
                    // Guaranteed in range! Unload first hold with room in warehouse!
                    const std::size_t hold_limit =
                        (ft != nullptr && ft->nav.has_value())
                            ? std::min<std::size_t>(ship->holds.size(), ft->nav->hold_count_a)
                            : ship->holds.size();
                    for (std::size_t hi = 0; hi < hold_limit; ++hi) {
                        const auto& h = ship->holds[hi];
                        if (h.goods == 0u || h.amount_88 < kTon) {
                            continue;
                        }
                        const std::uint64_t room = unload_city->city->stock.free_88(h.goods);
                        if (room < kTon) {
                            continue;
                        }
                        UnloadCmd uc;
                        uc.ship = ship->id;
                        uc.warehouse = unload_city->kontor->id;
                        uc.hold = static_cast<std::uint32_t>(hi);
                        uc.goods = h.goods;
                        uc.tons = static_cast<std::uint32_t>(
                            std::min<std::uint64_t>(h.amount_88, room) / kTon);
                        out.push_back(Command{pl.index, uc});
                        emit_trace(trace, tc.tick, pl.index, unload_city->ref, "unload_cargo",
                                   h.goods, static_cast<std::int32_t>(uc.tons),
                                   static_cast<std::int32_t>(hi), "kontor_dock");
                        break;
                    }
                    continue;
                }
                // Sail directly to the exact verified water dock tile!
                if (!ship->nav->order.has_value()) {
                    if (const auto dock = find_kontor_water_dock(
                            *unload_city->island, *unload_city->city, *unload_city->kontor, *uktype,
                            wts, tc, ship->pos, true, &sw.figures(), ship->id);
                        dock.has_value()) {
                        out.push_back(Command{
                            pl.index, MoveCmd{ship->id, dock->x * 256 + 128, dock->y * 256 + 128}});
                        emit_trace(trace, tc.tick, pl.index, unload_city->ref, "sail_to_dock",
                                   ship->kind, dock->x, dock->y, "unload");
                    }
                }
                continue;
            }
        }

        free_traders.push_back(ship);
    }

    const FigureId scout_ferry_ship =
        tc.ai_improved
            ? run_ai_scout_prospecting(tc, sw, wts, pl, cities, ships, memory, out, trace,
                                       land_paths)
            : FigureId{};
    for (const Figure* ft_ship : free_traders) {
        if (!scout_ferry_ship.valid() || ft_ship->id != scout_ferry_ship) {
            free_colony_ship = ft_ship;
            break;
        }
    }

    // --- CASE C: Assign Native Inter-Island Freight Routes for Secondary Colonies! ---
    bool free_ship_empty = true;
    if (free_colony_ship != nullptr) {
        for (const auto& h : free_colony_ship->holds) {
            if (h.goods != 0u && h.amount_88 > 0u) {
                free_ship_empty = false;
                break;
            }
        }
    }
    // Improved mode: multi-good routes between any two of the player's cities (also expands
    // existing empty routes in place when a new good becomes ready on the same pair, Phase D.1).
    const Figure* route_ship =
        (free_colony_ship != nullptr && free_ship_empty &&
         !free_colony_ship->nav->order.has_value())
            ? free_colony_ship
            : nullptr;
    if (tc.ai_improved && cities.size() >= kAiSupplyRouteStops &&
        run_supply_routes(tc, wts, pl, cities, ships, route_ship, out, trace, &sw.figures())) {
        return false;
    }
    if (!tc.ai_improved && free_colony_ship != nullptr && free_ship_empty && cities.size() >= 2u &&
        cap_dock.has_value() && capital.kontor != nullptr) {
        // Check if any secondary colony lacks an active freight ship hauling its goods to capital!
        for (std::size_t ci = 1; ci < cities.size(); ++ci) {
            const CityCensus& col = cities[ci];
            if (col.kontor == nullptr) {
                continue;
            }
            bool already_served = false;
            for (const Figure* s : ships) {
                if (!s->freight.has_value() || s->freight->status != FreightStatus::Running) {
                    continue;
                }
                for (const auto& st : s->freight->stops) {
                    if (st.warehouse == col.kontor->id) {
                        already_served = true;
                        break;
                    }
                }
                if (already_served) {
                    break;
                }
            }
            if (already_served) {
                continue;
            }
            // Collect colony's primary export goods
            std::vector<GoodsId> exports;
            if (col.salt_works > 0u || col.stock_tons(kGoodsSalt) > 0u) {
                exports.push_back(kGoodsSalt);
            }
            if (col.smelters > 0u || col.stock_tons(kGoodsIron) > 0u) {
                exports.push_back(kGoodsIron);
            }
            if (col.spice_farms > 0u || col.stock_tons(kGoodsSpices) > 0u) {
                exports.push_back(kGoodsSpices);
            }
            if (col.tobacco_factories > 0u || col.stock_tons(kGoodsTobacco) > 0u) {
                exports.push_back(kGoodsTobacco);
            }
            if (col.dye_works > 0u || col.stock_tons(kGoodsSilkCloth) > 0u) {
                exports.push_back(kGoodsSilkCloth);
            }
            if (col.wineries > 0u || col.stock_tons(kGoodsWine) > 0u) {
                exports.push_back(kGoodsWine);
            }
            if (exports.empty()) {
                continue;
            }
            const BuildingType* col_kt = tc.types.find(col.kontor->type);
            if (col_kt == nullptr) {
                continue;
            }
            const auto col_dock =
                find_kontor_water_dock(*col.island, *col.city, *col.kontor, *col_kt, wts, tc,
                                       FixedPos{0, 0}, false, &sw.figures(), free_colony_ship->id);
            if (!col_dock.has_value()) {
                continue;
            }
            AssignFreightRouteCmd fcmd;
            fcmd.ship = free_colony_ship->id;
            FreightStop stop_col;
            stop_col.warehouse = col.kontor->id;
            stop_col.dock_x_q8 = col_dock->x * 256 + 128;
            stop_col.dock_y_q8 = col_dock->y * 256 + 128;
            FreightStop stop_cap;
            stop_cap.warehouse = capital.kontor->id;
            stop_cap.dock_x_q8 = cap_dock->x * 256 + 128;
            stop_cap.dock_y_q8 = cap_dock->y * 256 + 128;
            for (const GoodsId eg : exports) {
                stop_col.actions.push_back(FreightAction{FreightDirection::LoadTarget, eg, 20u});
                stop_cap.actions.push_back(FreightAction{FreightDirection::UnloadAmount, eg, 20u});
            }
            fcmd.stops.push_back(std::move(stop_col));
            fcmd.stops.push_back(std::move(stop_cap));
            out.push_back(Command{pl.index, std::move(fcmd)});
            emit_trace(trace, tc.tick, pl.index, col.ref, "assign_freight_route", exports[0],
                       col_dock->x, col_dock->y, "colony_to_capital");
            return false;
        }
    }

    // --- CASE D: Secondary Resource Colony Founding Expedition (``) ---
    const BuildingType* kontor_bt = tc.types.find(TypeId{kTypeKontor});
    // Improved mode: a colony is an expensive plan; once it fits the budget, the warehouse's gold
    // and the wood and tools the ship still lacks are reserved until it is founded (AI-FIN-2).
    const auto colony_gold =
        kontor_bt != nullptr ? static_cast<std::int64_t>(kontor_bt->cost_gold) : 0;
    const auto colony_upkeep =
        kontor_bt != nullptr && kontor_bt->running_cost.size() == kRunningCostValues
            ? static_cast<std::int64_t>(kontor_bt->running_cost[kRunningCostWorking])
            : 0;
    const bool ascent_colony_essential =
        tc.ai_improved &&
        cities.size() < std::min<std::size_t>(prof.max_stadt, essential_colony_cap) &&
        ai_debt_step(pl.money) == AiDebtStep::None &&
        pl.money >= kAiColonyExpeditionMinGold;
    if (free_colony_ship != nullptr && kontor_bt != nullptr && need_col != 0u &&
        cities.size() < prof.max_stadt && (capital.tier >= 1u) &&
        pl.money >= std::max<std::int64_t>(kColonyExpeditionGold, colony_gold) &&
        (ascent_colony_essential || memory.reserved(kAiPlanColony) ||
         memory.fits(colony_gold, colony_upkeep))) {
        std::uint32_t ship_wood = 0, ship_tools = 0, ship_bricks = 0;
        for (const auto& h : free_colony_ship->holds) {
            if (h.goods == kGoodsWood) {
                ship_wood += static_cast<std::uint32_t>(h.amount_88 / kTon);
            } else if (h.goods == kGoodsTools) {
                ship_tools += static_cast<std::uint32_t>(h.amount_88 / kTon);
            } else if (h.goods == kGoodsBricks) {
                ship_bricks += static_cast<std::uint32_t>(h.amount_88 / kTon);
            }
        }
        const bool col_needs_bricks =
            (need_col == kGoodsSpices || need_col == kGoodsTobacco ||
             need_col == kGoodsSilkCloth || need_col == kGoodsSilkRaw ||
             need_col == kGoodsIndigo || need_col == kGoodsWine);
        const bool bricks_ready =
            !col_needs_bricks || ship_bricks >= 10u || capital.stock_tons(kGoodsBricks) < 14u;
        const auto target =
            select_colony_target(tc, sw, wts, pl, *free_colony_ship, need_col, memory);
        if (target.has_value()) {
            memory.reserve(kAiPlanColony, capital.ref, colony_gold,
                           ship_wood < kColonyShipWood ? kColonyShipWood - ship_wood : 0u,
                           ship_tools < kColonyShipTools ? kColonyShipTools - ship_tools : 0u,
                           tc.tick + kAiReservationTicks);
        }
        if (!target.has_value()) {
            // No reachable coastal site for this resource right now: do not load cargo!
        } else if (ship_wood >= kColonyShipWood && ship_tools >= kColonyShipTools && bricks_ready &&
                   payment::prepare(free_colony_ship->holds, pl.money, *kontor_bt).ok()) {
            // Ready to sail & found the colony!
            if (site::within_range(target->click_x, target->click_y, free_colony_ship->pos)) {
                FoundCmd fc;
                fc.ship = free_colony_ship->id;
                fc.click_x = target->click_x;
                fc.click_y = target->click_y;
                fc.placement.type = TypeId{kTypeKontor};
                fc.placement.x = target->orig_x;
                fc.placement.y = target->orig_y;
                fc.placement.rotation = target->rot;
                out.push_back(Command{pl.index, fc});
                emit_trace(trace, tc.tick, pl.index, CityRef{}, "found_colony", need_col,
                           target->orig_x, target->orig_y, "resource_colony");
                memory.settle(kAiPlanColony);
                memory.release_player(kAiHoldColonyGood);
                memory.spend(colony_gold);
                return true;
            } else if (!free_colony_ship->nav->order.has_value()) {
                out.push_back(Command{
                    pl.index, MoveCmd{free_colony_ship->id, target->approach.x * 256 + 128,
                                      target->approach.y * 256 + 128}});
                emit_trace(trace, tc.tick, pl.index, CityRef{}, "sail_colony_expedition",
                           need_col, target->approach.x, target->approach.y, "resource_island");
            }
            return false;
        } else if (capital.kontor != nullptr && cap_ktype != nullptr && cap_dock.has_value() &&
                   capital.stock_tons(kGoodsWood) + ship_wood >=
                       (tc.ai_improved ? kAiColonyMinTotalWood : 26u) &&
                   capital.stock_tons(kGoodsTools) + ship_tools >=
                       (tc.ai_improved ? kAiColonyMinTotalTools : 16u)) {
            // Dock at capital & load founding materials (16t Wood + 8-10t Tools + 12t Bricks for
            // Spice/Tobacco/Silk/Wine plantations!), keeping home reserve!
            if (ship_in_warehouse_dock_range(*capital.island, *capital.city, *capital.kontor,
                                             *cap_ktype, tc.rules.cargo, free_colony_ship->pos)) {
                const FigureType* ft = tc.types.find_figure_type(free_colony_ship->kind);
                const std::size_t hold_limit =
                    (ft != nullptr && ft->nav.has_value())
                        ? std::min<std::size_t>(free_colony_ship->holds.size(),
                                                ft->nav->hold_count_a)
                        : free_colony_ship->holds.size();
                const std::uint32_t hold_cap_88 =
                    (ft != nullptr && ft->capacity_88 > 0u) ? ft->capacity_88 : (50u * kTon);
                GoodsId load_g = kGoodsTools;
                std::uint32_t target_t = 10u;
                std::uint32_t have_on_ship = ship_tools;
                std::uint32_t min_keep = tc.ai_improved ? kAiColonyHomeKeepTools : 8u;
                if (ship_wood < 15u) {
                    load_g = kGoodsWood;
                    target_t = 16u;
                    have_on_ship = ship_wood;
                    if (tc.ai_improved) {
                        min_keep = kAiColonyHomeKeepWood;
                    }
                } else if (ship_tools < 8u) {
                    load_g = kGoodsTools;
                    target_t = tc.ai_improved ? kColonyShipTools : 10u;
                    have_on_ship = ship_tools;
                } else {
                    load_g = kGoodsBricks;
                    target_t = 12u;
                    have_on_ship = ship_bricks;
                    min_keep = 4u;
                }
                const std::uint32_t need_t =
                    target_t > have_on_ship ? (target_t - have_on_ship) : 0u;
                const std::uint32_t avail_t = capital.stock_tons(load_g);
                const std::uint32_t spare_t = (avail_t > min_keep) ? (avail_t - min_keep) : 0u;
                const std::uint32_t load_t = std::min(need_t, spare_t);
                if (load_t == 0u) {
                    return false;
                }
                for (std::size_t hi = 0; hi < hold_limit; ++hi) {
                    const auto& h = free_colony_ship->holds[hi];
                    if ((h.goods == 0u && load_t * kTon <= hold_cap_88) ||
                        (h.goods == load_g && h.amount_88 + load_t * kTon <= hold_cap_88)) {
                        LoadCmd lc;
                        lc.ship = free_colony_ship->id;
                        lc.warehouse = capital.kontor->id;
                        lc.hold = static_cast<std::uint32_t>(hi);
                        lc.goods = load_g;
                        lc.tons = load_t;
                        out.push_back(Command{pl.index, lc});
                        emit_trace(trace, tc.tick, pl.index, capital.ref, "load_colony_cargo",
                                   load_g, static_cast<std::int32_t>(load_t),
                                   static_cast<std::int32_t>(hi), "expedition");
                        return true;
                    }
                }
            } else if (!free_colony_ship->nav->order.has_value()) {
                out.push_back(Command{
                    pl.index, MoveCmd{free_colony_ship->id, cap_dock->x * 256 + 128,
                                      cap_dock->y * 256 + 128}});
                emit_trace(trace, tc.tick, pl.index, capital.ref, "dock_for_expedition", need_col,
                           cap_dock->x, cap_dock->y, "load_materials");
                return false;
            }
        }
    }

    // Improved mode (Phase D.2 & E.1): an idle empty ship buys scarce tier-blocking goods from
    // native settlements or trade-agreement partners before sailing off to explore.
    if (tc.ai_improved && pw.foreign_trade_eager && free_colony_ship != nullptr &&
        free_ship_empty && !free_colony_ship->nav->order.has_value() &&
        run_foreign_trade_trip(tc, sw, wts, pl, capital, *free_colony_ship, memory, out, trace)) {
        return true;
    }

    // Improved mode: any genuinely idle empty non-freight ship charts unseen islands right from
    // Pioneer tier (discovers colony/mountain sites and rivals instead of parking idle at dock).
    // Do not send the expedition vessel off to explore across the map while kAiPlanColony is
    // reserved waiting for loading materials at the capital (use a 2nd idle trader if available).
    const Figure* explore_ship = free_colony_ship;
    if (tc.ai_improved && memory.reserved(kAiPlanColony)) {
        explore_ship = nullptr;
        for (const Figure* ft_ship : free_traders) {
            if (ft_ship != free_colony_ship &&
                (!scout_ferry_ship.valid() || ft_ship->id != scout_ferry_ship) &&
                !ft_ship->nav->order.has_value() &&
                std::all_of(ft_ship->holds.begin(), ft_ship->holds.end(),
                            [](const auto& h) { return h.goods == 0u || h.amount_88 == 0u; })) {
                explore_ship = ft_ship;
                break;
            }
        }
    }
    if (tc.ai_improved && explore_ship != nullptr &&
        (explore_ship != free_colony_ship || free_ship_empty) &&
        !explore_ship->nav->order.has_value()) {
        (void)run_exploration(tc, sw, wts, pl, *explore_ship, cities, memory, out, trace);
    }

    // --- CASE E: Shipbuilding & Garrison Recruitment (when Shipyard / Fortress exists!) ---
    const TileXY tr_pos =
        (capital.kontor != nullptr) ? TileXY{capital.kontor->x, capital.kontor->y} : capital.hub;
    if (tc.ai_improved) {
        arm_warships(tc, pl, cities, ships, out, trace);
    }
    // The shipyards build one ship each at a time: no order while every berth is taken.
    if (capital.shipyards > 0u && on_stocks < capital.shipyards) {
        std::uint32_t want_traders = std::min<std::uint32_t>(
            kMaxTraderShips, 1u + static_cast<std::uint32_t>(cities.size()));
        std::uint32_t want_warships =
            (prof.kampftyp >= 9u)
                ? 3u
                : ((prof.kampftyp >= 4u) ? 2u : ((prof.kampftyp >= 1u) ? 1u : 0u));
        std::uint32_t needed_routes = 0u;
        if (tc.ai_improved) {
            // Phase D.1 & E.1: derive fleet targets from the supply graph + profile weights.
            // Keep warships gated on kAiAusteritySwitchGold while bleeding, but allow trading ships
            // down to kAiAusterityWeighGold + SmallTrader cost so 1-ship empires can add a 2nd
            // freight/colony vessel instead of stalling permanently with their sole ship on 1 route.
            needed_routes = count_needed_supply_routes(tc, wts, pl, cities, ships);
            const bool bleeding = memory.active() && memory.budget().net_per_minute < 0;
            const bool trader_austerity =
                ai_debt_step(pl.money) != AiDebtStep::None ||
                (bleeding && pl.money < kAiAusterityWeighGold + kAiSmallTraderGold);
            const bool warship_austerity =
                ai_debt_step(pl.money) != AiDebtStep::None ||
                (bleeding && pl.money < kAiAusteritySwitchGold);
            bool at_war_rival_f = false;
            for (const Relation& r : pl.relations) {
                if (r.war != 0) {
                    const Player* op = sw.players().find(r.other);
                    if (op != nullptr && op->state == PlayerState::Alive &&
                        is_human_or_ai_kind(op->kind)) {
                        at_war_rival_f = true;
                        break;
                    }
                }
            }
            const bool one_city_peace = cities.size() <= 1u && !at_war_rival_f;
            const std::uint32_t eff_spare =
                one_city_peace ? std::min<std::uint32_t>(pw.spare_traders, 1u) : pw.spare_traders;
            const std::uint32_t eff_warships =
                warship_austerity
                    ? 0u
                    : (one_city_peace
                           ? (capital.tier < 2u ? 0u
                                                : std::min<std::uint32_t>(pw.want_warships, 1u))
                           : pw.want_warships);
            const AiFleetTarget target =
                ai_fleet_target(static_cast<std::uint32_t>(cities.size()),
                                std::max(freight_ships, needed_routes),
                                eff_warships, trader_austerity,
                                eff_spare, trader_limit(cities, tc), kAiMaxGuardShips);
            want_traders = target.traders;
            want_warships = target.warships;
        }
        const bool emergency_replace = tc.ai_improved && trader_ships == 0u;
        const bool essential_trader =
            emergency_replace ||
            (tc.ai_improved && trader_ships < want_traders &&
             cities.size() >= kAiSupplyRouteStops && ai_debt_step(pl.money) == AiDebtStep::None &&
             pl.money >= kAiAusterityWeighGold + kAiSmallTraderGold);
        if (trader_ships < want_traders || essential_trader) {
            std::uint32_t skind = kFigSmallTrader;
            std::int64_t sgold = tc.ai_improved ? kAiSmallTraderGold : 2000;
            std::uint32_t swood = tc.ai_improved ? kAiSmallTraderWood : 18u;
            std::uint32_t scloth = tc.ai_improved ? kAiSmallTraderCloth : 12u;
            // Only a 0-ship emergency replacement may launch short of ropes (matching
            // enhanced_gameplay.cpp's BuildShipCmd waiver).
            std::uint32_t sropes =
                (tc.ai_improved && !emergency_replace) ? kAiSmallTraderRopes : 0u;
            if (tc.ai_improved && capital.large_shipyards > 0u &&
                pl.research.researched(kAiResearchLargeTrader) &&
                (pl.free_build ||
                 (pl.money >= kAiLargeTraderGold &&
                  capital.stock_tons(kGoodsWood) >= kAiLargeTraderWood &&
                  capital.stock_tons(kGoodsCloth) >= kAiLargeTraderCloth &&
                  capital.stock_tons(kGoodsRopes) >= kAiLargeTraderRopes))) {
                skind = kFigLargeTrader;
                sgold = kAiLargeTraderGold;
                swood = kAiLargeTraderWood;
                scloth = kAiLargeTraderCloth;
                sropes = kAiLargeTraderRopes;
            } else if (pl.research.researched(kAiResearchMedTrader) &&
                       (!tc.ai_improved ||
                        (pl.money >= kAiMedTraderGold &&
                         capital.stock_tons(kGoodsWood) >= kAiMedTraderWood &&
                         capital.stock_tons(kGoodsCloth) >= kAiMedTraderCloth &&
                         capital.stock_tons(kGoodsRopes) >= kAiMedTraderRopes))) {
                skind = kFigMedTrader;
                sgold = tc.ai_improved ? kAiMedTraderGold : 2400;
                swood = tc.ai_improved ? kAiMedTraderWood : 24u;
                scloth = tc.ai_improved ? kAiMedTraderCloth : 14u;
                sropes = tc.ai_improved ? kAiMedTraderRopes : 0u;
            }
            const FigureType* sft = tc.types.find_figure_type(skind);
            if (sft != nullptr && sft->nav.has_value() &&
                (pl.free_build ||
                 (pl.money >= sgold && capital.stock_tons(kGoodsWood) >= swood &&
                  capital.stock_tons(kGoodsCloth) >= scloth &&
                  capital.stock_tons(kGoodsRopes) >= sropes &&
                  (essential_trader || memory.fits(sgold, 0))))) {
                memory.settle(kAiPlanShip);
                memory.spend(sgold);
                out.push_back(Command{pl.index, make_build_ship_cmd({capital.ref, skind})});
                emit_trace(trace, tc.tick, pl.index, capital.ref, "build_ship", skind, tr_pos.x,
                           tr_pos.y, "trader");
                return true;
            }
            if (tc.ai_improved && trader_ships == 0u) {
                // Hold back Wood/Gold from city spending while replacing a lost sole vessel.
                memory.reserve(kAiPlanShip, capital.ref, kAiSmallTraderGold, kAiSmallTraderWood, 0u,
                               tc.tick + kAiReservationTicks);
            }
        } else if (tc.ai_improved && trader_ships > 0u) {
            memory.settle(kAiPlanShip);
        }
        if (war_ships < want_warships && (capital.tier >= 1u || prof.kampftyp >= 9u)) {
            std::uint32_t wkind = kFigSmallWarship;
            std::int64_t wgold = tc.ai_improved ? kAiSmallWarshipGold : 2600;
            std::uint32_t wwood = tc.ai_improved ? kAiSmallWarshipWood : 25u;
            std::uint32_t wcloth = tc.ai_improved ? kAiSmallWarshipCloth : 15u;
            std::uint32_t wropes = tc.ai_improved ? kAiSmallWarshipRopes : 0u;
            if ((!tc.ai_improved ||
                 (capital.large_shipyards > 0u &&
                  (pl.free_build ||
                   (pl.money >= kAiLargeWarshipGold &&
                    capital.stock_tons(kGoodsWood) >= kAiLargeWarshipWood &&
                    capital.stock_tons(kGoodsCloth) >= kAiLargeWarshipCloth &&
                    capital.stock_tons(kGoodsRopes) >= kAiLargeWarshipRopes)))) &&
                pl.research.researched(kAiResearchLargeWarship)) {
                wkind = kFigLargeWarship;
                wgold = tc.ai_improved ? kAiLargeWarshipGold : 3900;
                wwood = tc.ai_improved ? kAiLargeWarshipWood : 35u;
                wcloth = tc.ai_improved ? kAiLargeWarshipCloth : 20u;
                wropes = tc.ai_improved ? kAiLargeWarshipRopes : 0u;
            } else if (pl.research.researched(kAiResearchMedWarship) &&
                       (!tc.ai_improved || pl.free_build ||
                        (pl.money >= kAiMedWarshipGold &&
                         capital.stock_tons(kGoodsWood) >= kAiMedWarshipWood &&
                         capital.stock_tons(kGoodsCloth) >= kAiMedWarshipCloth &&
                         capital.stock_tons(kGoodsRopes) >= kAiMedWarshipRopes))) {
                wkind = kFigMedWarship;
                wgold = tc.ai_improved ? kAiMedWarshipGold : 3200;
                wwood = tc.ai_improved ? kAiMedWarshipWood : 30u;
                wcloth = tc.ai_improved ? kAiMedWarshipCloth : 18u;
                wropes = tc.ai_improved ? kAiMedWarshipRopes : 0u;
            }
            const FigureType* wft = tc.types.find_figure_type(wkind);
            if (wft != nullptr && wft->nav.has_value() &&
                (pl.free_build ||
                 (pl.money >= wgold && capital.stock_tons(kGoodsWood) >= wwood &&
                  capital.stock_tons(kGoodsCloth) >= wcloth &&
                  capital.stock_tons(kGoodsRopes) >= wropes && memory.fits(wgold, 0)))) {
                memory.spend(wgold);
                out.push_back(Command{pl.index, make_build_ship_cmd({capital.ref, wkind})});
                emit_trace(trace, tc.tick, pl.index, capital.ref, "build_ship", wkind, tr_pos.x,
                           tr_pos.y, "warship");
                return true;
            }
        }
    }

    // Recruit balanced combined-arms garrison if Fortress exists (per KAMPFTYP).
    if (capital.fortresses > 0u && (prof.kampftyp & 0x0Fu) != 0u) {
        std::uint32_t soldiers = 0, melee = 0, ranged = 0, cavalry = 0, siege = 0, medics = 0;
        for (const Slot si : sw.figures().non_wildlife_slots) {
            const auto& sl = sw.figures().list.slots[si];
            if (!sl.has_value() || sl->expiry_stamp.has_value() || sl->nav.has_value() ||
                sl->owner != pl.index || sl->job != kJobSoldierPatrol) {
                continue;
            }
            ++soldiers;
            switch (sl->kind) {
            case kFigArcher:
            case kFigCrossbowman:
            case kFigMusketeer: ++ranged; break;
            case kFigCavalry: ++cavalry; break;
            case kFigCatapult:
            case kFigFieldCannon:
            case kFigMortar: ++siege; break;
            case kFigMedic: ++medics; break;
            default: ++melee; break;
            }
        }
        const std::uint32_t want_soldiers = wanted_garrison(prof, capital);
        if (soldiers < want_soldiers &&
            (pl.free_build ||
             (pl.money >= 1500 &&
              (!tc.ai_improved || memory.fits(kAiSoldierRecruitGold, kAiSoldierUpkeepPerMin))))) {
            bool has_siege_works = false;
            if (capital.city != nullptr) {
                for (const Building* pb : capital.prod_buildings) {
                    if (pb->type.v == 1010u || pb->type.v == 1038u) {
                        has_siege_works = true;
                        break;
                    }
                }
            }
            const bool fb = pl.free_build;
            const auto has_tech = [&](std::uint32_t rid) { return fb || pl.research.researched(rid); };
            const std::uint32_t best_melee =
                has_tech(1u) ? kFigSwordsman : (has_tech(3u) ? kFigLancer : kFigPikeman);
            const std::uint32_t best_ranged =
                has_tech(12u) ? kFigMusketeer
                              : (has_tech(9u) ? kFigCrossbowman
                                              : (has_tech(4u) ? kFigArcher : 0u));
            const std::uint32_t best_siege =
                (fb || has_siege_works)
                    ? (has_tech(21u) ? kFigFieldCannon
                                     : (has_tech(24u) ? kFigMortar
                                                      : (has_tech(2u) ? kFigCatapult : 0u)))
                    : 0u;
            std::uint32_t recruit_kind = best_melee;
            if (soldiers >= 6u && medics < (soldiers + 7u) / 8u && has_tech(54u) &&
                (fb || pl.money >= 1800)) {
                recruit_kind = kFigMedic;
            } else if (best_siege != 0u && siege * 10u < soldiers + 1u &&
                       (fb || pl.money >= 2200)) {
                recruit_kind = best_siege;
            } else if (has_tech(6u) && cavalry * 6u < soldiers + 1u &&
                       (fb || pl.money >= 1800)) {
                recruit_kind = kFigCavalry;
            } else if (best_ranged != 0u && ranged * 3u < soldiers + 1u) {
                recruit_kind = best_ranged;
            }
            out.push_back(Command{pl.index, make_recruit_soldier_cmd({capital.ref, recruit_kind})});
            emit_trace(trace, tc.tick, pl.index, capital.ref, "recruit_soldier", recruit_kind,
                       tr_pos.x, tr_pos.y, "garrison");
            return true;
        }
    }
    return false;
}

} // namespace anno::sim::ai_detail
