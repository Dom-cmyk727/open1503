#include <algorithm>
#include <cmath>
#include <climits>
#include <queue>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>

#include <anno/app/loader.hpp>
#include <anno/app/status_icons.hpp>
#include <anno/sim/harvest.hpp>
#include <anno/sim/mason.hpp>
#include <anno/sim/placement.hpp>
#include <anno/sim/tick.hpp>
#include <anno/sim/transport.hpp>
#include <anno/sim/walk_cells.hpp>
#include <anno/sim/walk_search.hpp>

namespace anno::app {

namespace {

/// Whether a payload has production switches, and whether every one of them is off. The switch
/// helper receives the OR of a two-line building's lines, so
/// the Zzz shows only when no line runs.
std::optional<bool> all_switched_off(const sim::Payload& payload) {
    return std::visit(
        [](const auto& p) -> std::optional<bool> {
            using P = std::decay_t<decltype(p)>;
            if constexpr (std::is_same_v<P, sim::Workshop> || std::is_same_v<P, sim::Farm> ||
                          std::is_same_v<P, sim::Mine>) {
                return !p.switched_on;
            } else if constexpr (std::is_same_v<P, sim::WeaponsWorkshop> ||
                                 std::is_same_v<P, sim::SmallFarm>) {
                if (p.line_on.empty()) {
                    return std::nullopt;
                }
                return std::none_of(p.line_on.begin(), p.line_on.end(), [](bool on) { return on; });
            } else {
                return std::nullopt;
            }
        },
        payload);
}

/// The StatusTracker of a production payload, null for the classes without icons.
const sim::StatusTracker* tracker_of(const sim::Payload& payload) {
    return std::visit(
        [](const auto& p) -> const sim::StatusTracker* {
            using P = std::decay_t<decltype(p)>;
            if constexpr (std::is_same_v<P, sim::Workshop> || std::is_same_v<P, sim::Farm> ||
                          std::is_same_v<P, sim::Mine> || std::is_same_v<P, sim::WeaponsWorkshop> ||
                          std::is_same_v<P, sim::SmallFarm>) {
                return &p.status;
            } else {
                return nullptr;
            }
        },
        payload);
}

bool needs_road_connection(sim::RuntimeClass cls) {
    // Verified against 0 (921-building audit): Quarries are harvested
    // off-road by Layer-2 Stonemasons and never use roads or report status; Whalers buffer output.
    switch (cls) {
    case sim::RuntimeClass::Workshop:
    case sim::RuntimeClass::DualWorkshop:
    case sim::RuntimeClass::WeaponsWorkshop:
    case sim::RuntimeClass::Farm:
    case sim::RuntimeClass::SmallFarm:
    case sim::RuntimeClass::Hunter:
    case sim::RuntimeClass::FurTrapper:
    case sim::RuntimeClass::Mine:
    case sim::RuntimeClass::Whaler:
        return true;
    default:
        return false;
    }
}

/// 0: StorageFull only becomes NoRoad when NO Market Cart
/// (Layer 3) AND NO in-range Layer-0 consumer (Workshop/DualWorkshop/WeaponsWorkshop/Inn) in the
/// same city accepts the producer's output good(s) off-road (e.g., Mine -> Smelter/SaltWorks,
/// Sheep -> Weaver, SmallFarm Alcohol -> Tavern).
bool has_in_range_layer0_consumer(const sim::City& city, const sim::TypeRegistry& types,
                                  const sim::Building& producer,
                                  const sim::BuildingType& prod_bt) {
    if (prod_bt.output_goods.empty()) {
        return false;
    }
    const auto [pfw, pfh] = sim::footprint(prod_bt, producer.rotation);
    for (const sim::BuildingList& list : city.index.lists) {
        for (const std::optional<sim::Building>& slot : list.slots) {
            if (!slot || slot->id == producer.id) {
                continue;
            }
            const sim::BuildingType* cbt = types.find(slot->type);
            if (cbt == nullptr || cbt->action_radius == 0u || cbt->input_goods.empty()) {
                continue;
            }
            const bool is_layer0_consumer =
                cbt->cls == sim::RuntimeClass::Workshop ||
                cbt->cls == sim::RuntimeClass::DualWorkshop ||
                cbt->cls == sim::RuntimeClass::WeaponsWorkshop ||
                cbt->cls == sim::RuntimeClass::Inn;
            if (!is_layer0_consumer) {
                continue;
            }
            bool matches_output = false;
            for (const sim::GoodsId og : prod_bt.output_goods) {
                if (og == 0u) continue;
                if (std::find(cbt->input_goods.begin(), cbt->input_goods.end(), og) !=
                    cbt->input_goods.end()) {
                    matches_output = true;
                    break;
                }
            }
            if (!matches_output) {
                continue;
            }
            const sim::SearchArea carea = sim::search_area(*slot, *cbt, false);
            for (std::uint32_t dy = 0; dy < pfh; ++dy) {
                for (std::uint32_t dx = 0; dx < pfw; ++dx) {
                    if (carea.contains(producer.x + static_cast<std::int32_t>(dx),
                                       producer.y + static_cast<std::int32_t>(dy))) {
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

/// Computes the per-tile road reachability mask on `island` from all Market/Kontor buildings
/// belonging to `city` (4-connected BFS across Layer-3 cart-passable tiles).
std::vector<std::uint8_t>
build_city_road_mask(const sim::Island& island, const sim::City& city,
                     const sim::TypeRegistry& types, bool& has_market,
                     std::span<const sim::TileXY> extra_roads = {}) {
    return build_city_cart_road_reach(island, city, types, has_market, extra_roads);
}

} // namespace

bool building_uses_market_cart_road(const sim::BuildingType& bt) {
    if (bt.cls == sim::RuntimeClass::Market || bt.cls == sim::RuntimeClass::MarketCombi) {
        return true;
    }
    return needs_road_connection(bt.cls);
}

bool building_connected_to_road(const sim::Island& island, const std::vector<std::uint8_t>& reach,
                                const sim::Building& b, const sim::BuildingType& bt,
                                bool any_side_road_access) {
    // Use either all orthogonal perimeter tiles (when any_side_road_access is ON) or exact
    // subcell-flooded door connection tiles (S-04 classic HE rule).
    const auto doors = any_side_road_access
                           ? sim::collect_any_side_door_tiles(bt, b.x, b.y, b.rotation)
                           : sim::collect_door_tiles(bt, b.x, b.y, b.rotation);
    if (!doors.empty()) {
        for (const sim::TileXY& dt : doors) {
            const auto ti = island.tile_index(dt.x, dt.y);
            if (ti != sim::kNoSlot && ti < reach.size() && reach[ti] != 0u) {
                return true;
            }
        }
        return false;
    }
    static constexpr int kDx[5] = {0, 1, -1, 0, 0};
    static constexpr int kDy[5] = {0, 0, 0, 1, -1};
    const auto [fw, fh] = sim::footprint(bt, b.rotation);
    for (std::uint32_t dy = 0; dy < fh; ++dy) {
        for (std::uint32_t dx = 0; dx < fw; ++dx) {
            const std::int32_t wx = b.x + static_cast<std::int32_t>(dx);
            const std::int32_t wy = b.y + static_cast<std::int32_t>(dy);
            for (int d = 0; d < 5; ++d) {
                const auto ti = island.tile_index(wx + kDx[d], wy + kDy[d]);
                if (ti != sim::kNoSlot && ti < reach.size() && reach[ti] != 0u) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool building_door_has_any_road(const sim::Island& island, const sim::TypeRegistry& types,
                                const sim::Building& b, const sim::BuildingType& bt,
                                bool any_side_road_access) {
    auto is_road_at = [&](std::int32_t wx, std::int32_t wy) -> bool {
        const auto ti = island.tile_index(wx, wy);
        if (ti == sim::kNoSlot) {
            return false;
        }
        const std::uint32_t oid = island.tiles.object(ti);
        if (oid == 0u) {
            return false;
        }
        const sim::BuildingType* obt = types.find(sim::TypeId{oid});
        if (obt == nullptr) {
            return false;
        }
        return obt->walk_class == 1u || (obt->flags_word & sim::kRoadFlag) != 0u ||
               sim::is_land_road(*obt) || sim::is_road_ramp(*obt) || sim::is_road_pier(*obt) ||
               obt->prodtype == 194u || obt->prodtype == 195u || obt->prodtype == 198u ||
               obt->prodtype == 199u || obt->prodtype == 200u ||
               obt->cls == sim::RuntimeClass::Market ||
               obt->cls == sim::RuntimeClass::MarketCombi;
    };
    const auto doors = any_side_road_access
                           ? sim::collect_any_side_door_tiles(bt, b.x, b.y, b.rotation)
                           : sim::collect_door_tiles(bt, b.x, b.y, b.rotation);
    if (!doors.empty()) {
        for (const sim::TileXY& dt : doors) {
            if (is_road_at(dt.x, dt.y)) {
                return true;
            }
        }
        return false;
    }
    static constexpr int kDx[5] = {0, 1, -1, 0, 0};
    static constexpr int kDy[5] = {0, 0, 0, 1, -1};
    const auto [fw, fh] = sim::footprint(bt, b.rotation);
    for (std::uint32_t dy = 0; dy < fh; ++dy) {
        for (std::uint32_t dx = 0; dx < fw; ++dx) {
            const std::int32_t wx = b.x + static_cast<std::int32_t>(dx);
            const std::int32_t wy = b.y + static_cast<std::int32_t>(dy);
            for (int d = 0; d < 5; ++d) {
                if (is_road_at(wx + kDx[d], wy + kDy[d])) {
                    return true;
                }
            }
        }
    }
    return false;
}

std::vector<std::uint8_t>
build_city_cart_road_reach(const sim::Island& island, const sim::City& city,
                           const sim::TypeRegistry& types, bool& has_market,
                           std::span<const sim::TileXY> extra_roads) {
    const auto r = island.rect();
    const std::size_t n = static_cast<std::size_t>(r.w) * static_cast<std::size_t>(r.h);
    std::vector<std::uint8_t> reach(n, 0u);
    has_market = false;
    if (n == 0u) {
        return reach;
    }

    std::vector<std::uint8_t> extra_mask;
    if (!extra_roads.empty()) {
        extra_mask.assign(n, 0u);
        for (const sim::TileXY& er : extra_roads) {
            const auto ti = island.tile_index(er.x, er.y);
            if (ti != sim::kNoSlot && ti < n) {
                extra_mask[ti] = 1u;
            }
        }
    }

    const auto& walk_tables = types.walk_tables();
    auto is_road_tile = [&](std::int32_t wx, std::int32_t wy) -> bool {
        const auto ti = island.tile_index(wx, wy);
        if (ti == sim::kNoSlot || ti >= n) {
            return false;
        }
        if (!extra_mask.empty() && extra_mask[ti] != 0u) {
            return true;
        }
        const std::uint32_t oid = island.tiles.object(ti);
        if (oid == 0u) {
            return false;
        }
        const sim::BuildingType* obt = types.find(sim::TypeId{oid});
        if (obt == nullptr) {
            return false;
        }
        if (sim::is_river_object(*obt)) {
            return false; // Unbridged rivers & waterfalls never carry carts
        }
        if (obt->walk_class == 1u || (obt->flags_word & sim::kRoadFlag) != 0u ||
            sim::is_land_road(*obt) || sim::is_road_pier(*obt) || sim::is_road_ramp(*obt) ||
            sim::is_road_bridge(*obt)) {
            return true;
        }
        // HE Layer-3 Market Cart (fig 220) also traverses Wooden/Stone Bridges (2516-2519,
        // 2536-2537), Marketplaces (2550/2551), Cobblestone/Ornamental Squares (2552, 2566-2569),
        // Flower Bed (2564), and Open City Gates (2235/2236) (0).
        if (obt->prodtype == 194u || obt->prodtype == 198u || oid == 2235u || oid == 2236u ||
            oid == 2550u || oid == 2551u || oid == 2552u || oid == 2564u ||
            (oid >= 2566u && oid <= 2569u)) {
            return true;
        }
        if (walk_tables && obt->walk_class != 2u) {
            if (sim::admission(*walk_tables, 3u, island.tiles.walk_code(ti)) != 0u) {
                return true;
            }
        }
        return false;
    };

    static constexpr int kDx[4] = {1, -1, 0, 0};
    static constexpr int kDy[4] = {0, 0, 1, -1};
    // Per-market bounded BFS matching cart search_area (Review #11): an isolated road stub or a
    // road reaching past every market's cart range is NEVER marked reachable.
    std::vector<std::uint8_t> local_vis(n, 0u);
    std::vector<std::size_t> touched;
    touched.reserve(512u);
    std::vector<std::pair<std::int32_t, std::int32_t>> q;
    q.reserve(512u);

    for (const sim::BuildingList& list : city.index.lists) {
        for (const std::optional<sim::Building>& b : list.slots) {
            if (!b) {
                continue;
            }
            const sim::BuildingType* bt = types.find(b->type);
            if (bt == nullptr ||
                (bt->cls != sim::RuntimeClass::Market && bt->cls != sim::RuntimeClass::MarketCombi)) {
                continue;
            }
            has_market = true;
            const sim::SearchArea area = sim::search_area(*b, *bt, false);
            q.clear();
            std::size_t q_head = 0u;
            const auto [fw, fh] = sim::footprint(*bt, b->rotation);
            for (std::uint32_t dy = 0; dy < fh; ++dy) {
                for (std::uint32_t dx = 0; dx < fw; ++dx) {
                    const std::int32_t wx = b->x + static_cast<std::int32_t>(dx);
                    const std::int32_t wy = b->y + static_cast<std::int32_t>(dy);
                    if (const auto ti = island.tile_index(wx, wy); ti != sim::kNoSlot && ti < n) {
                        reach[ti] = 1u;
                        if (local_vis[ti] == 0u) {
                            local_vis[ti] = 1u;
                            touched.push_back(ti);
                        }
                    }
                    for (int d = 0; d < 4; ++d) {
                        const std::int32_t nx = wx + kDx[d];
                        const std::int32_t ny = wy + kDy[d];
                        if (!area.contains(nx, ny)) {
                            continue;
                        }
                        const auto nti = island.tile_index(nx, ny);
                        if (nti != sim::kNoSlot && nti < n && local_vis[nti] == 0u &&
                            is_road_tile(nx, ny)) {
                            local_vis[nti] = 1u;
                            touched.push_back(nti);
                            reach[nti] = 1u;
                            q.emplace_back(nx, ny);
                        }
                    }
                }
            }
            while (q_head < q.size()) {
                const auto [cx, cy] = q[q_head++];
                for (int d = 0; d < 4; ++d) {
                    const std::int32_t nx = cx + kDx[d];
                    const std::int32_t ny = cy + kDy[d];
                    if (!area.contains(nx, ny)) {
                        continue;
                    }
                    const auto nti = island.tile_index(nx, ny);
                    if (nti != sim::kNoSlot && nti < n && local_vis[nti] == 0u &&
                        is_road_tile(nx, ny)) {
                        local_vis[nti] = 1u;
                        touched.push_back(nti);
                        reach[nti] = 1u;
                        q.emplace_back(nx, ny);
                    }
                }
            }
            for (const std::size_t idx : touched) {
                local_vis[idx] = 0u;
            }
            touched.clear();
        }
    }
    return reach;
}

HunterStorageStatus hunter_storage_status_of(const sim::HuntProducts& mode,
                                             const sim::HunterLodgeState* hl,
                                             const sim::BuildingType* bt) {
    HunterStorageStatus out;
    out.food_on = mode.food;
    out.hides_on = mode.hides;
    out.has_lodge_state = (hl != nullptr);
    const std::uint32_t cap =
        (bt != nullptr && bt->has_prod && !bt->prod.capacity.empty() && bt->prod.capacity[0] > 0u)
            ? bt->prod.capacity[0]
            : 4u * sim::kTon;
    if (hl != nullptr) {
        out.food_full = hl->out[0] >= cap;
        out.hides_full = hl->out[1] >= cap;
    }
    return out;
}

HunterStorageStatus hunter_storage_status(const sim::World& world, sim::BuildingId id,
                                          const sim::BuildingType* bt) {
    return hunter_storage_status_of(world.extension_rules().hunting.products(id),
                                    world.extension_rules().wildlife.find_lodge(id), bt);
}

FarmLiveDiagnostic diagnose_farm_live(const sim::World& world, const sim::Island* island,
                                      const sim::Building& b, const sim::BuildingType& bt,
                                      const sim::Farm& fm, bool icons_allowed) {
    FarmLiveDiagnostic out;
    if (!fm.switched_on) {
        out.kind = FarmDiagKind::Paused;
        out.status_badge = "Paused";
        if (icons_allowed) {
            out.overhead_icon = StatusIcon::Off;
        }
        return out;
    }
    if (fm.suspended) {
        out.kind = FarmDiagKind::Suspended;
        out.status_badge = "Suspended";
        return out;
    }
    const std::uint32_t cap =
        (bt.has_prod && !bt.prod.capacity.empty()) ? bt.prod.capacity[0] : 0u;
    const std::uint32_t need =
        (bt.has_prod && !bt.prod.input_per_step.empty()) ? bt.prod.input_per_step[0] : 0u;
    if (cap > 0u && fm.out >= cap) {
        out.kind = FarmDiagKind::StorageFull;
        out.status_badge = "Storage Full";
        if (island != nullptr && building_uses_market_cart_road(bt)) {
            const bool any_side = world.any_side_road_access();
            if (!building_door_has_any_road(*island, world.types(), b, bt, any_side)) {
                out.status_badge = any_side ? "No Road Connection" : "No Road at Entrance";
            } else {
                const sim::City* city = nullptr;
                for (const auto& c : island->cities) {
                    if (c && c->find_building(*island, b.id) != nullptr) {
                        city = &*c;
                        break;
                    }
                }
                if (city != nullptr) {
                    bool has_mkt = false;
                    const auto reach =
                        build_city_cart_road_reach(*island, *city, world.types(), has_mkt);
                    if (!has_mkt || !building_connected_to_road(*island, reach, b, bt, any_side)) {
                        out.status_badge = "Outside Market Range";
                    }
                }
            }
        }
        if (icons_allowed) {
            const std::uint16_t elapsed = static_cast<std::uint16_t>(
                static_cast<std::uint16_t>(world.clock().tick()) - fm.status.time);
            if ((fm.status.icons & (1u << static_cast<unsigned>(StatusIcon::StorageFull))) != 0u ||
                (fm.blocked && fm.status.code == sim::Status::StorageFull && elapsed >= 5000u)) {
                out.overhead_icon = StatusIcon::StorageFull;
            }
        }
        return out;
    }
    const bool has_raw = (need == 0u) || ((fm.raw << 7u) / need >= 64u);
    if (fm.workers_out > 0u) {
        out.kind = FarmDiagKind::Harvesting;
        out.status_badge = has_raw ? "Active" : "Harvesting";
        return out;
    }
    if (has_raw) {
        out.kind = FarmDiagKind::Active;
        out.status_badge = "Active";
        return out;
    }

    auto missing_label = [&]() -> std::string {
        if (bt.has_prod) {
            const auto& pt = bt.prod.prodtype;
            if (pt == "SCHAFFARM" || pt == "WEIDETIER") return "Needs pasture";
            if (pt == "STEINMETZ") return "Needs quarry";
            if (pt == "FISCHER") return "Needs fish";
            if (!bt.prod.outputs.empty() && bt.prod.outputs[0] == "HOLZ") return "Needs trees";
            if (pt == "PLANTAGE") return "Needs ripe crops";
        }
        return "Missing Input";
    };

    const bool is_land_gatherer =
        (bt.cls == sim::RuntimeClass::Farm) && ((bt.flags_word & 0x7000u) != 0x2000u) &&
        !bt.input_goods.empty() && bt.action_radius > 0u && island != nullptr;
    const bool is_stonemason = is_land_gatherer && bt.has_prod && bt.prod.prodtype == "STEINMETZ";
    if (is_stonemason) {
        const sim::GoodsId want = bt.input_goods[0];
        const auto area = sim::search_area(b, bt);
        const sim::TileRect sq = area.square();
        const auto it = island->cache.by_id.find(b.id);
        if (it != island->cache.by_id.end()) {
            std::vector<sim::BuildingId> ids;
            world.rect_query(it->second.city, sq, sim::kMasonMask, ids);
            for (const sim::BuildingId qid : ids) {
                if (qid == b.id) {
                    continue;
                }
                const sim::Building* qb = world.find_building(qid);
                const sim::BuildingType* qt = qb != nullptr ? world.types().find(qb->type) : nullptr;
                if (qt == nullptr || !sim::mason_output_matches(*qt, want)) {
                    continue;
                }
                const auto* qr = std::get_if<sim::Quarry>(&qb->payload);
                const auto pts = sim::entrance_walk_points(*qb, *qt);
                for (std::size_t i = 0; i < pts.size(); ++i) {
                    if (!area.contains(pts[i].tile.x, pts[i].tile.y)) {
                        continue;
                    }
                    if (qr != nullptr && i < qr->claims.size() && qr->claims[i] != 0u) {
                        ++out.mature_claimed;
                    } else {
                        ++out.mature_unclaimed;
                    }
                }
            }
        }
    } else if (is_land_gatherer) {
        const sim::GoodsId want = bt.input_goods[0];
        const bool skip_uncut = world.rules().forestry_skip_uncuttable;
        const auto [fw, fh] = sim::footprint(bt, b.rotation);
        const auto disc = sim::search_disc({b.x, b.y}, fw, fh, bt.action_radius, false);
        const sim::TileRect sq = disc.square();
        const std::int32_t x_end = sq.x0 + static_cast<std::int32_t>(sq.w);
        const std::int32_t y_end = sq.y0 + static_cast<std::int32_t>(sq.h);
        for (std::int32_t ty = sq.y0; ty < y_end; ++ty) {
            for (std::int32_t tx = sq.x0; tx < x_end; ++tx) {
                if (!disc.contains(tx, ty)) {
                    continue;
                }
                const sim::Slot ti = island->tile_index(tx, ty);
                if (ti == sim::kNoSlot) {
                    continue;
                }
                const std::uint32_t oid = island->tiles.object(ti);
                if (oid == 0u) {
                    continue;
                }
                if (sim::harvest_candidate_type(world.types(), oid, want, skip_uncut)) {
                    if (island->tiles.claimed(ti)) {
                        ++out.mature_claimed;
                    } else {
                        ++out.mature_unclaimed;
                    }
                } else {
                    const sim::CropInfo ci = world.types().crop_info(sim::TypeId{oid});
                    if (ci.is_growing && ci.output_good == want) {
                        ++out.growing_count;
                    }
                }
            }
        }
    }

    const bool blocked_missing = fm.blocked && fm.status.code == sim::Status::MissingInput;
    const bool icon_tripped =
        (fm.status.icons & (1u << static_cast<unsigned>(StatusIcon::MissingInput))) != 0u;
    const std::uint16_t elapsed = static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(world.clock().tick()) - fm.status.time);
    const bool recently_active =
        bt.has_prod && sim::production_efficiency_pct(bt.prod, fm.activity, true, 0u) > 0;

    if (!blocked_missing && !icon_tripped) {
        out.kind = FarmDiagKind::Active;
        out.status_badge = "Active";
        return out;
    }

    if (is_land_gatherer) {
        if (out.mature_unclaimed > 0u) {
            // Mature unclaimed resource exists in radius; only report Inaccessible after sustained
            // failure to dispatch/reach a target (never flicker between trips).
            if (icon_tripped || (!recently_active && elapsed >= 25000u)) {
                out.kind = FarmDiagKind::Inaccessible;
                out.status_badge = "Inaccessible";
                if (icons_allowed) {
                    out.overhead_icon = StatusIcon::MissingInput;
                }
            } else {
                out.kind = FarmDiagKind::Active;
                out.status_badge = "Active";
            }
            return out;
        }
        if (out.mature_claimed > 0u) {
            out.kind = FarmDiagKind::Reserved;
            out.status_badge = "Reserved";
            if (icons_allowed && icon_tripped) {
                out.overhead_icon = StatusIcon::MissingInput;
            }
            return out;
        }
        if (out.growing_count > 0u) {
            out.kind = FarmDiagKind::Growing;
            out.status_badge = "Growing";
            return out;
        }
    }

    out.kind = FarmDiagKind::MissingResource;
    out.status_badge = missing_label();
    if (icons_allowed && (icon_tripped || (!recently_active && elapsed >= 25000u))) {
        out.overhead_icon = StatusIcon::MissingInput;
    }
    return out;
}

std::optional<StatusIcon> status_icon_of(const sim::Payload& payload, bool icons_allowed) {
    if (!icons_allowed) {
        return std::nullopt; // the owner gate: no bit is ever stored
    }
    if (all_switched_off(payload).value_or(false)) {
        return StatusIcon::Off;
    }
    const sim::StatusTracker* status = tracker_of(payload);
    if (status == nullptr) {
        return std::nullopt;
    }
    for (const StatusIcon code :
         {StatusIcon::MissingInput, StatusIcon::StorageFull, StatusIcon::NoRoad}) {
        if ((status->icons & (1U << static_cast<unsigned>(code))) != 0) {
            return code;
        }
    }
    return std::nullopt;
}

std::vector<StatusIconView> collect_status_icons(const sim::World& world, sim::PlayerId viewer,
                                                 bool detect_missing_road) {
    std::vector<StatusIconView> out;
    const sim::PlayersView players(world.players());
    const auto& islands = world.islands();
    for (const auto& island : islands) {
        if (!island) {
            continue;
        }
        for (const std::optional<sim::City>& city : island->cities) {
            if (!city || city->owner != viewer) {
                continue;
            }
            // StatusTracker::shows_icons is derived the same way before every step (driver.cpp).
            const bool allowed = players.volk(city->owner) == 1;
            // Option D: build the island-sized BFS road reach mask LAZILY on the first building in
            // this city whose icon actually needs road evaluation (avoids full-island allocations
            // every frame for healthy cities).
            bool road_mask_built = false;
            bool city_has_market = false;
            std::vector<std::uint8_t> road_reach;
            for (const sim::BuildingList& list : city->index.lists) {
                for (const std::optional<sim::Building>& b : list.slots) {
                    if (!b) {
                        continue;
                    }
                    const sim::BuildingType* t = world.types().find(b->type);
                    auto icon = status_icon_of(b->payload, allowed);
                    const bool farm_live_owned =
                        detect_missing_road && t != nullptr &&
                        std::holds_alternative<sim::Farm>(b->payload);
                    // Live Farm/Forester diagnostic in interactive mode has FINAL ownership of its
                    // overhead icon (Review #11: never let stale blocked flags restore StorageFull
                    // or NoRoad after pickup or while harvesting).
                    if (farm_live_owned) {
                        const auto* fm = std::get_if<sim::Farm>(&b->payload);
                        icon = diagnose_farm_live(world, &*island, *b, *t, *fm, allowed)
                                   .overhead_icon;
                    }
                    // Live local storage check in interactive mode: never show a stale StorageFull
                    // icon after a cart frees space before the next 500-tick production step (U-23).
                    if (detect_missing_road && icon == StatusIcon::StorageFull && t != nullptr &&
                        t->has_prod && !t->prod.capacity.empty() && t->prod.capacity[0] > 0u) {
                        const std::uint32_t cap = t->prod.capacity[0];
                        if (const auto* mn = std::get_if<sim::Mine>(&b->payload);
                            mn != nullptr && mn->deposit.has_value() && mn->out < cap) {
                            icon.reset();
                        } else if (const auto* sf = std::get_if<sim::SmallFarm>(&b->payload)) {
                            bool any_enabled_full = false;
                            for (std::size_t li = 0;
                                 li < sf->out.size() && li < sf->line_on.size(); ++li) {
                                if (sf->line_on[li] && sf->out[li] >= cap) {
                                    any_enabled_full = true;
                                    break;
                                }
                            }
                            if (!any_enabled_full) {
                                icon.reset();
                            }
                        } else if (const auto* ws = std::get_if<sim::Workshop>(&b->payload)) {
                            const bool any_full = std::any_of(
                                ws->out.begin(), ws->out.end(),
                                [cap](std::uint32_t v) { return v >= cap; });
                            if (!any_full) {
                                icon.reset();
                            }
                        }
                    }
                    // In interactive gameplay (`detect_missing_road == true`), surface blocked
                    // production icons (Workshop, WeaponsWorkshop, Farm, FurTrapper, SmallFarm,
                    // Mine) after 10 game seconds (5000 ticks) instead of waiting 90s / u16 wrap,
                    // ONLY while actively blocked (StatusTracker::clear leaves stale code when
                    // icons == 0). Also surface icons for Enhanced Hunter, Whaler & Cannonworks.
                    if (detect_missing_road && allowed && !icon && !farm_live_owned &&
                        t != nullptr) {
                        const bool blocked = std::visit(
                            [](const auto& p) -> bool {
                                using P = std::decay_t<decltype(p)>;
                                if constexpr (std::is_same_v<P, sim::Workshop> ||
                                              std::is_same_v<P, sim::WeaponsWorkshop> ||
                                              std::is_same_v<P, sim::SmallFarm> ||
                                              std::is_same_v<P, sim::Mine>) {
                                    return p.blocked;
                                } else {
                                    return false;
                                }
                            },
                            b->payload);
                        if (const sim::StatusTracker* st = blocked ? tracker_of(b->payload) : nullptr;
                            st != nullptr && st->code != sim::Status::None) {
                            const std::uint16_t elapsed = static_cast<std::uint16_t>(
                                static_cast<std::uint16_t>(world.clock().tick()) - st->time);
                            if (st->code == sim::Status::StorageFull) {
                                bool still_full = false;
                                const std::uint32_t cap =
                                    (t->has_prod && !t->prod.capacity.empty()) ? t->prod.capacity[0]
                                                                               : 0u;
                                if (cap > 0u) {
                                    if (const auto* mn = std::get_if<sim::Mine>(&b->payload);
                                        mn != nullptr && mn->deposit.has_value()) {
                                        still_full = (mn->out >= cap);
                                    } else if (const auto* sf =
                                                   std::get_if<sim::SmallFarm>(&b->payload)) {
                                        for (std::size_t li = 0;
                                             li < sf->out.size() && li < sf->line_on.size(); ++li) {
                                            const std::uint32_t lcap =
                                                li < t->prod.capacity.size() && t->prod.capacity[li] > 0u
                                                    ? t->prod.capacity[li]
                                                    : cap;
                                            if (sf->line_on[li] && sf->out[li] >= lcap) {
                                                still_full = true;
                                                break;
                                            }
                                        }
                                    } else if (const auto* ws =
                                                   std::get_if<sim::Workshop>(&b->payload)) {
                                        still_full = std::any_of(
                                            ws->out.begin(), ws->out.end(),
                                            [cap](std::uint32_t v) { return v >= cap; });
                                    } else if (const auto* ww =
                                                   std::get_if<sim::WeaponsWorkshop>(&b->payload)) {
                                        for (std::size_t li = 0; li < ww->out.size(); ++li) {
                                            const bool on =
                                                (li < ww->line_on.size() ? ww->line_on[li] : true) &&
                                                (li < ww->unlocked.size() ? ww->unlocked[li] : true);
                                            const std::uint32_t lcap =
                                                li < t->prod.capacity.size() && t->prod.capacity[li] > 0u
                                                    ? t->prod.capacity[li]
                                                    : cap;
                                            if (on && ww->out[li] >= lcap) {
                                                still_full = true;
                                                break;
                                            }
                                        }
                                    }
                                }
                                if (still_full && elapsed >= 5000u) {
                                    icon = StatusIcon::StorageFull;
                                }
                            } else if (st->code == sim::Status::MissingInput) {
                                // Gatherers (Forester, Fisher, Plantations) and SmallFarms cycle
                                // through brief idle/growth windows during normal operation; never
                                // flash early MissingInput while workers are out, activity is > 0,
                                // or planted fields are growing in range.
                                std::uint16_t early_ticks = 5000u;
                                bool suppress_early = false;
                                if (const auto* f = std::get_if<sim::Farm>(&b->payload)) {
                                    // Already evaluated cleanly by diagnose_farm_live above.
                                    (void)f;
                                    suppress_early = true;
                                } else if (const auto* sf = std::get_if<sim::SmallFarm>(&b->payload)) {
                                    early_ticks = 10000u;
                                    bool active_line = false;
                                    for (std::size_t li = 0;
                                         li < sf->line_on.size() && li < sf->activity.size(); ++li) {
                                        if (sf->line_on[li] && t->has_prod &&
                                            sim::production_efficiency_pct(t->prod,
                                                                           sf->activity[li], true,
                                                                           li) > 0) {
                                            active_line = true;
                                            break;
                                        }
                                    }
                                    bool workers_busy = false;
                                    for (const std::uint32_t fo : sf->figures_out) {
                                        if (fo > 0u) {
                                            workers_busy = true;
                                            break;
                                        }
                                    }
                                    bool has_planted_field = false;
                                    if (!active_line && !workers_busy && !t->input_goods.empty() &&
                                        t->action_radius > 0u) {
                                        const auto [fw, fh] = sim::footprint(*t, b->rotation);
                                        const auto disc = sim::search_disc(
                                            {b->x, b->y}, fw, fh, t->action_radius, false);
                                        const sim::TileRect sq = disc.square();
                                        const std::int32_t x_end =
                                            sq.x0 + static_cast<std::int32_t>(sq.w);
                                        const std::int32_t y_end =
                                            sq.y0 + static_cast<std::int32_t>(sq.h);
                                        for (std::int32_t ty = sq.y0;
                                             ty < y_end && !has_planted_field; ++ty) {
                                            for (std::int32_t tx = sq.x0; tx < x_end; ++tx) {
                                                if (!disc.contains(tx, ty)) {
                                                    continue;
                                                }
                                                const sim::Slot tidx = island->tile_index(tx, ty);
                                                if (tidx == sim::kNoSlot) {
                                                    continue;
                                                }
                                                const std::uint32_t obj =
                                                    island->tiles.object(tidx);
                                                if (obj == 0u) {
                                                    continue;
                                                }
                                                const sim::BuildingType* cbt =
                                                    world.types().find(sim::TypeId{obj});
                                                if (cbt == nullptr ||
                                                    (cbt->prodtype != 225u &&
                                                     cbt->prodtype != 226u &&
                                                     cbt->prodtype != 227u)) {
                                                    continue;
                                                }
                                                const sim::BuildingType* ripe =
                                                    cbt->prodtype == 226u
                                                        ? world.types().find(
                                                              sim::TypeId{cbt->id.v + 1u})
                                                        : cbt;
                                                if (ripe == nullptr) {
                                                    continue;
                                                }
                                                for (const sim::GoodsId og : ripe->output_goods) {
                                                    if (std::find(t->input_goods.begin(),
                                                                  t->input_goods.end(),
                                                                  og) != t->input_goods.end()) {
                                                        has_planted_field = true;
                                                        break;
                                                    }
                                                }
                                                if (has_planted_field) {
                                                    break;
                                                }
                                            }
                                        }
                                    }
                                    suppress_early =
                                        active_line || workers_busy || has_planted_field;
                                } else if (const auto* ws = std::get_if<sim::Workshop>(&b->payload)) {
                                    // Don't flash MissingInput while a carrier is out fetching
                                    // input, or just 10s after construction when an active/growing
                                    // same-city farm/plantation is cultivating the needed input.
                                    if (ws->carriers_out > 0u) {
                                        suppress_early = true;
                                    } else if (!t->input_goods.empty()) {
                                        bool active_supplier = false;
                                        for (const auto& slist : city->index.lists) {
                                            for (const auto& sslot : slist.slots) {
                                                if (!sslot || sslot->id == b->id) continue;
                                                const sim::BuildingType* sbt =
                                                    world.types().find(sslot->type);
                                                if (sbt == nullptr) continue;
                                                bool produces_need = false;
                                                for (const sim::GoodsId og : sbt->output_goods) {
                                                    if (std::find(t->input_goods.begin(),
                                                                  t->input_goods.end(),
                                                                  og) != t->input_goods.end()) {
                                                        produces_need = true;
                                                        break;
                                                    }
                                                }
                                                if (!produces_need) continue;
                                                if (const auto* fm =
                                                        std::get_if<sim::Farm>(&sslot->payload)) {
                                                    if (fm->switched_on) {
                                                        active_supplier = true;
                                                        break;
                                                    }
                                                } else if (const auto* sfm =
                                                               std::get_if<sim::SmallFarm>(
                                                                   &sslot->payload)) {
                                                    if (std::any_of(sfm->line_on.begin(),
                                                                    sfm->line_on.end(),
                                                                    [](bool on) { return on; })) {
                                                        active_supplier = true;
                                                        break;
                                                    }
                                                }
                                            }
                                            if (active_supplier) break;
                                        }
                                        if (active_supplier) {
                                            early_ticks = 30000u; // 60s grace while crops grow
                                        }
                                    }
                                }
                                if (!suppress_early && elapsed >= early_ticks) {
                                    icon = StatusIcon::MissingInput;
                                }
                            }
                        } else if (world.rules().forestry_claim_hygiene) {
                            const auto* inert = std::get_if<sim::Inert>(&b->payload);
                            const bool active =
                                inert == nullptr || inert->financial_active.value_or(true);
                            if (t->cls == sim::RuntimeClass::Hunter) {
                                const auto hs = hunter_storage_status(world, b->id, t);
                                const auto* hl = world.extension_rules().wildlife.find_lodge(b->id);
                                if (!hs.any_enabled()) {
                                    icon = StatusIcon::Off;
                                } else if (inert != nullptr && inert->blocked &&
                                           inert->status.code != sim::Status::None) {
                                    const std::uint16_t elapsed = static_cast<std::uint16_t>(
                                        static_cast<std::uint16_t>(world.clock().tick()) -
                                        inert->status.time);
                                    if (elapsed >= 5000u || inert->status.icons != 0u) {
                                        if (inert->status.code == sim::Status::StorageFull) {
                                            // Building-wide StorageFull only when ALL enabled
                                            // outputs are actually full (or synthetic Inert-only
                                            // fixture without HunterLodgeState).
                                            if (!hs.has_lodge_state || hs.all_enabled_full()) {
                                                icon = StatusIcon::StorageFull;
                                            }
                                        } else if (inert->status.code == sim::Status::MissingInput) {
                                            if (hl == nullptr || hl->workers_out == 0u) {
                                                icon = StatusIcon::MissingInput;
                                            }
                                        }
                                    }
                                }
                            } else if (t->cls == sim::RuntimeClass::Whaler) {
                                const std::uint32_t nom =
                                    t->has_prod ? sim::production_nominal_rate_88(t->prod, 0u) : 512u;
                                const auto wr = world.extension_rules().whaling.report(
                                    b->id, world.clock().tick(), nom, active);
                                if (!active) {
                                    icon = StatusIcon::Off;
                                } else if (wr.status == sim::WhalerStatus::StorageFull) {
                                    icon = StatusIcon::StorageFull;
                                } else if (wr.status == sim::WhalerStatus::NoWater) {
                                    icon = StatusIcon::MissingInput;
                                }
                            } else if (sim::is_siege_works_building(*t)) {
                                const auto cr = world.extension_rules().siege_arsenal.report(
                                    b->id, world.clock().tick(), active);
                                if (!active) {
                                    icon = StatusIcon::Off;
                                } else if (cr.status == sim::CannonworksStatus::StorageFull) {
                                    icon = StatusIcon::StorageFull;
                                } else if (cr.status == sim::CannonworksStatus::MissingInput ||
                                           cr.status == sim::CannonworksStatus::NoResearch) {
                                    icon = StatusIcon::MissingInput;
                                }
                            }
                        }
                    }
                    // Dual-output SmallFarm (809 UNIVERSAL): do NOT raise MissingInput (1570)
                    // while either enabled line (Alcohol or Food) is actively producing; keep
                    // StorageFull and whole-farm starvation alerts intact.
                    if (icon == StatusIcon::MissingInput && t != nullptr && t->has_prod) {
                        if (const auto* sf = std::get_if<sim::SmallFarm>(&b->payload);
                            sf != nullptr && !sf->suspended) {
                            bool producing_any = false;
                            for (std::size_t li = 0;
                                 li < sf->line_on.size() && li < sf->activity.size(); ++li) {
                                if (sf->line_on[li] &&
                                    sim::production_efficiency_pct(t->prod, sf->activity[li], true,
                                                                   li) > 0) {
                                    producing_any = true;
                                    break;
                                }
                            }
                            if (producing_any) {
                                icon.reset();
                            }
                        }
                    }
                    // Authentic HE AnnoWelt.dll rule (0, 0, 0):
                    // - Workshop MissingInput searches on Layer 0 (Carrier 203 walks OFF-ROAD), so
                    //   missing a road NEVER rewrites workshop MissingInput to NoRoad.
                    // - StorageFull rewrites to NoRoad ONLY when neither a Market Cart (Layer 3 road)
                    //   NOR an in-range Layer-0 downstream Workshop/Tavern can collect the output.
                    if (detect_missing_road && allowed && t != nullptr &&
                        needs_road_connection(t->cls) && icon == StatusIcon::StorageFull) {
                        if (!has_in_range_layer0_consumer(*city, world.types(), *b, *t)) {
                            if (!road_mask_built) {
                                road_reach = build_city_road_mask(*island, *city, world.types(),
                                                                  city_has_market);
                                road_mask_built = true;
                            }
                            // Only show "No Road" (1571) when the building actually lacks a road;
                            // a road-connected building outside Market cart range keeps StorageFull.
                            const bool any_side = world.any_side_road_access();
                            if (city_has_market &&
                                !building_connected_to_road(*island, road_reach, *b, *t, any_side) &&
                                !building_door_has_any_road(*island, world.types(), *b, *t,
                                                            any_side)) {
                                icon = StatusIcon::NoRoad;
                            }
                        }
                    }
                    if (!icon) {
                        continue;
                    }
                    StatusIconView v;
                    v.id = b->id;
                    v.type = b->type.v;
                    v.x = b->x;
                    v.y = b->y;
                    if (t != nullptr) {
                        const auto [w, h] = sim::footprint(*t, b->rotation);
                        v.w = w;
                        v.h = h;
                    }
                    v.rotation = b->rotation;
                    v.height = b->byte0f;
                    v.icon = *icon;
                    out.push_back(v);
                }
            }
        }
    }
    return out;
}

std::vector<PlacedStatusIcon> place_status_icons(std::span<const StatusIconView> icons,
                                                 const render::Scene& scene) {
    std::vector<PlacedStatusIcon> out;
    out.reserve(icons.size());
    // Option D: memoize roof height delta per (type, rotation, height, group) within this pass
    // since identical building types at the same elevation share the exact same roof offset.
    std::unordered_map<std::uint64_t, int> roof_delta_cache;
    for (const StatusIconView& v : icons) {
        std::optional<std::size_t> index;
        for (std::size_t k = 0; k < scene.islands.size() && !index; ++k) {
            const auto& i = scene.islands[k];
            if (v.x >= i.x && v.y >= i.y && v.x < i.x + static_cast<int>(i.width) &&
                v.y < i.y + static_cast<int>(i.height)) {
                index = k;
            }
        }
        if (!index) {
            continue;
        }
        const auto& island = scene.islands[*index];
        PlacedStatusIcon p;
        // The footprint centre (D: x + w * 0.5, y + h * 0.5 with = 0.5).
        p.x = static_cast<float>(v.x) + static_cast<float>(v.w) / 2.0F;
        p.y = static_cast<float>(v.y) + static_cast<float>(v.h) / 2.0F;
        p.icon = v.icon;
        render::UnitSprite probe;
        probe.x = p.x;
        probe.y = p.y;
        for (std::size_t g = 0; g < render::kGroups; ++g) {
            const int sea = probe.anchor(g, scene.lift).second;
            const std::uint64_t rkey = (static_cast<std::uint64_t>(v.type & 0xFFFFu) << 24u) |
                                       (static_cast<std::uint64_t>(v.rotation & 0xFFu) << 16u) |
                                       (static_cast<std::uint64_t>(v.height) << 8u) |
                                       static_cast<std::uint64_t>(g & 0xFFu);
            if (const auto cit = roof_delta_cache.find(rkey); cit != roof_delta_cache.end()) {
                p.raise[g] = cit->second;
                continue;
            }
            // The ground at the building's height byte (the scene's own lift), then up to the
            // top of the building's picture where the scene has one (OQ-721 default).
            int top = sea + scene.lift.scaled(render::kSeaLevel, 1, g) -
                      scene.lift.scaled(v.height, 1, g);
            if (v.type <= 0xFFFFU) {
                const auto sprites = scene.preview_sprites(
                    *index, static_cast<std::uint16_t>(v.type), v.rotation,
                    static_cast<std::uint16_t>(v.x - island.x),
                    static_cast<std::uint16_t>(v.y - island.y), v.height, g, 0);
                int highest = INT_MAX;
                for (const render::SpriteDraw& s : sprites) {
                    if (!s.is_shadow() && s.frame != nullptr) {
                        highest = std::min(highest, s.rect()[1]);
                    }
                }
                if (highest != INT_MAX) {
                    top = highest;
                }
            }
            const int raise = sea - top;
            roof_delta_cache.emplace(rkey, raise);
            p.raise[g] = raise;
        }
        out.push_back(p);
    }
    return out;
}

std::size_t status_icon_frame(std::uint64_t time_ms, std::size_t frames) {
    if (frames == 0) {
        return 0;
    }
    return static_cast<std::size_t>((time_ms / kStatusIconFrameMs) % frames);
}

formats::Result<std::shared_ptr<const StatusIconLayer>, std::string>
StatusIconLayer::load(const std::filesystem::path& game_dir) {
    std::map<StatusIcon, std::vector<render::UnitSprite>> sets;
    for (std::size_t code = 0; code < kStatusIconFigures.size(); ++code) {
        const std::uint16_t figure = kStatusIconFigures[code];
        // 16 = the figures' ANIM frame count (P); facing_sprites takes frame k mod n, so a mod
        // with fewer frames still loads.
        auto sprites = load_figure_facings(game_dir, figure, 16, std::nullopt);
        if (!sprites.ok()) {
            return "status icon figure " + std::to_string(figure) + ": " + sprites.error();
        }
        std::vector<render::UnitSprite> frames;
        for (const assets::unit::UnitFrames& f : sprites.value().facings) {
            render::UnitSprite s;
            for (const auto& d : f.frames) {
                s.frames.push_back(
                    d ? std::optional<render::UnitFrame>(render::to_unit_frame(*d, figure, false))
                      : std::nullopt);
            }
            frames.push_back(std::move(s)); // the icons have no SHADOW set (P)
        }
        sets.emplace(static_cast<StatusIcon>(code), std::move(frames));
    }
    return from_prepared(std::move(sets));
}

std::shared_ptr<const StatusIconLayer>
StatusIconLayer::from_prepared(std::map<StatusIcon, std::vector<render::UnitSprite>> sets) {
    auto layer = std::make_shared<StatusIconLayer>();
    layer->sets_ = std::move(sets);
    for (const auto& [code, frames] : layer->sets_) {
        for (const render::UnitSprite& s : frames) {
            if (!s.frames.empty() && s.frames[0] && s.frames[0]->image) {
                layer->height_ =
                    std::max(layer->height_, static_cast<int>(s.frames[0]->image->height));
            }
        }
    }
    return layer;
}

float status_icon_scale(int height, double tile_px, double tile0_px, float min_px) {
    if (height <= 0 || tile_px <= 0.0 || tile0_px <= 0.0) {
        return 1.0F;
    }
    return std::clamp(static_cast<float>(min_px * tile0_px / (height * tile_px)), 1.0F, 2.0F);
}

std::vector<render::UnitSprite> StatusIconLayer::units(std::span<const PlacedStatusIcon> placed,
                                                       std::uint64_t time_ms,
                                                       float scale) const {
    std::vector<render::UnitSprite> out;
    out.reserve(placed.size());
    for (const PlacedStatusIcon& p : placed) {
        const auto it = sets_.find(p.icon);
        if (it == sets_.end() || it->second.empty()) {
            continue;
        }
        render::UnitSprite sprite = it->second[status_icon_frame(time_ms, it->second.size())];
        // Roof status warnings are critical gameplay alerts (4 tiny figures), not optional scenery;
        // keep decorative = false so dense towns never omit them under HotAtlas pressure (#7).
        sprite.decorative = false;
        sprite.x = p.x;
        sprite.y = p.y;
        sprite.scale = scale;
        for (std::size_t g = 0; g < sprite.frames.size() && g < render::kGroups; ++g) {
            if (sprite.frames[g]) {
                // The frame keeps its image and identity; only this instance's anchor moves up.
                auto& frame = sprite.frames[g]->frame;
                const auto anchor = [](float own, int raise) {
                    return static_cast<std::int16_t>(
                        std::clamp(static_cast<int>(std::lround(own)) + raise, int{INT16_MIN},
                                   int{INT16_MAX}));
                };
                frame.anchor_x = anchor(static_cast<float>(frame.anchor_x) * scale, 0);
                frame.anchor_y = anchor(static_cast<float>(frame.anchor_y) * scale, p.raise[g]);
            }
        }
        out.push_back(std::move(sprite));
    }
    return out;
}

} // namespace anno::app
