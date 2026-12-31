// Building sites, roads, crops and single builds of the computer players.
// Part of the computer-player engine (ai_engine.cpp); ai_internal.hpp holds what
// the parts share.
#include "ai_internal.hpp"

#include <bit>
#include <bitset>

#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/hunting.hpp>

namespace anno::sim::ai_detail {

namespace {

/// Checks if a building footprint at `(x, y, fw, fh)` keeps at least `pad` tiles clearance from
/// existing residential houses (so noisy/wide farms don't crush the residential district).
bool far_enough_from_houses(const CityCensus& cc, std::int32_t x, std::int32_t y,
                            std::uint32_t fw, std::uint32_t fh, std::int32_t min_pad) {
    if (min_pad <= 0) {
        return true;
    }
    const std::int32_t cx = x + static_cast<std::int32_t>(fw / 2);
    const std::int32_t cy = y + static_cast<std::int32_t>(fh / 2);
    for (const Building* h : cc.houses) {
        const std::int32_t hx = h->x + 2;
        const std::int32_t hy = h->y + 2;
        if (std::max(std::abs(cx - hx), std::abs(cy - hy)) < min_pad) {
            return false;
        }
    }
    return true;
}

/// Checks that a building doesn't overwrite a reserved 1-tile street corridor on the 5x5 grid.
bool sits_on_street_corridor(TileXY grid0, std::int32_t x, std::int32_t y, std::uint32_t fw,
                             std::uint32_t fh) {
    for (std::uint32_t ox = 0; ox < fw; ++ox) {
        const int rx = ((x + static_cast<std::int32_t>(ox) - grid0.x) % 5 + 5) % 5;
        if (rx == 4) {
            return true;
        }
    }
    for (std::uint32_t oy = 0; oy < fh; ++oy) {
        const int ry = ((y + static_cast<std::int32_t>(oy) - grid0.y) % 5 + 5) % 5;
        if (ry == 4) {
            return true;
        }
    }
    return false;
}

/// The tiles just outside a `fw` x `fh` footprint at (x, y), its four sides.
void collect_perimeter(std::int32_t x, std::int32_t y, std::uint32_t fw, std::uint32_t fh,
                       std::vector<TileXY>& perim) {
    for (std::int32_t ox = 0; ox < static_cast<std::int32_t>(fw); ++ox) {
        perim.push_back(TileXY{x + ox, y - 1});
        perim.push_back(TileXY{x + ox, y + static_cast<std::int32_t>(fh)});
    }
    for (std::int32_t oy = 0; oy < static_cast<std::int32_t>(fh); ++oy) {
        perim.push_back(TileXY{x - 1, y + oy});
        perim.push_back(TileXY{x + static_cast<std::int32_t>(fw), y + oy});
    }
}

/// The tiles outside `bt` at (x, y, rot) through which a cart walks into an entrance: the
/// type's open walk subcells (transport.md §3.4.13) flooded from its entrance points, then
/// out across the footprint's edge. A road on another side of the footprint leads nowhere.
/// shortcut: ignores ways in through a neighbour's open yard (code 4), so it may miss a door.
void collect_doors(const BuildingType& bt, std::int32_t x, std::int32_t y, std::uint8_t rot,
                   std::vector<TileXY>& doors) {
    for (const TileXY& d : collect_door_tiles(bt, x, y, rot)) {
        if (std::find(doors.begin(), doors.end(), d) == doors.end()) {
            doors.push_back(d);
        }
    }
}

// Visit each variant once per rotation. A candidate street must leave a usable approach
// for every upgrade, including variants whose only entrance is on the other street.
template <class Visit>
void visit_house_doors(const TypeRegistry& types, const SimConfig& cfg, TypeId base_house,
                       std::uint8_t rotation, const Visit& visit) {
    const BuildingType* cur = types.find(base_house);
    std::vector<TileXY> doors;
    for (std::size_t step = 0; step < kAiHouseTiers && cur != nullptr; ++step) {
        const VariantFacts vf = house_variant_facts(*cur);
        const std::uint32_t vcnt = vf.count > 0u ? vf.count : 1u;
        const std::uint32_t vstep = vf.count > 0u ? vf.step : 1u;
        for (std::uint32_t vi = 0; vi < vcnt; ++vi) {
            const BuildingType* vbt = types.find(TypeId{cur->id.v + vi * vstep});
            if (vbt == nullptr) {
                continue;
            }
            doors.clear();
            collect_doors(*vbt, 0, 0, rotation, doors);
            visit(*vbt, doors);
        }
        const TypeLadder ladder = house_type_ladder(cfg, types, *cur);
        if (ladder.next == nullptr || !house_successor_is_regular(cfg, *cur, *ladder.next)) {
            break;
        }
        cur = ladder.next;
    }
}

// Each bit denotes one tile along the perimeter of a square house. Compute the masks
// once per placement search, instead of flooding every variant again at each corner.
struct HouseFrontage {
    std::array<std::vector<std::uint32_t>, kAiRotCount> exits;
    std::vector<TileXY> perimeter;

    void prepare(const TickContext& tc, TypeId base_house) {
        collect_perimeter(0, 0, kAiHouseFootprint, kAiHouseFootprint, perimeter);
        for (std::uint8_t rot = 0; rot < kAiRotCount; ++rot) {
            visit_house_doors(tc.types, tc.cfg, base_house, rot,
                              [&](const BuildingType&, const std::vector<TileXY>& doors) {
                std::uint32_t mask = 0u;
                for (std::size_t i = 0; i < perimeter.size(); ++i) {
                    if (std::find(doors.begin(), doors.end(), perimeter[i]) != doors.end()) {
                        mask |= 1u << i;
                    }
                }
                exits[rot].push_back(mask);
            });
        }
    }

    [[nodiscard]] std::optional<std::uint8_t> rotation(std::uint32_t available) const {
        for (std::uint8_t rot = 0; rot < kAiRotCount; ++rot) {
            if (std::all_of(exits[rot].begin(), exits[rot].end(), [&](std::uint32_t mask) {
                    return (mask & available) != 0u;
                })) {
                return rot;
            }
        }
        return std::nullopt;
    }
};

// A surveyed frontage is still needed after the house is built. Keep both sides of
// occupied corners open to the next upgrade, including streets not yet paved. Rebuild
// from current homes only so a demolished block immediately releases its reservation.
struct HouseBlocks {
    std::array<std::array<std::uint8_t, kAiTownBlocksX>, kAiTownBlocksY> occupied{};
    std::array<std::bitset<kAiTownBlocksX * kAiBlockPeriodX + 1>,
               kAiTownBlocksY * kAiBlockPeriodY + 1> streets{};
    TileXY origin{};

    void survey(const CityCensus& cc) {
        origin = {cc.town_plan.plaza.x0 - kAiBlockSearchX * kAiBlockPeriodX,
                  cc.town_plan.plaza.y0 - kAiBlockSearchY * kAiBlockPeriodY};
        for (const Building* h : cc.houses) {
            const auto x = h->x - origin.x;
            const auto y = h->y - origin.y;
            if (x < 0 || y < 0 || x >= kAiTownBlocksX * kAiBlockPeriodX ||
                y >= kAiTownBlocksY * kAiBlockPeriodY) {
                continue;
            }
            const auto dx = x % kAiBlockPeriodX;
            const auto dy = y % kAiBlockPeriodY;
            if ((dx != 0 && dx != kAiHouseFootprint) || (dy != 0 && dy != kAiHouseFootprint)) {
                continue;
            }
            ++occupied[static_cast<std::size_t>(y / kAiBlockPeriodY)]
                      [static_cast<std::size_t>(x / kAiBlockPeriodX)];
            // Element zero corresponds to the street one tile before the first block.
            const auto sx = dx == 0 ? x : x + kAiHouseFootprint + 1;
            const auto sy = dy == 0 ? y : y + kAiHouseFootprint + 1;
            for (std::int32_t i = 1; i <= kAiHouseFootprint; ++i) {
                streets[static_cast<std::size_t>(sy)][static_cast<std::size_t>(x + i)] = true;
                streets[static_cast<std::size_t>(y + i)][static_cast<std::size_t>(sx)] = true;
            }
        }
    }

    [[nodiscard]] bool blocks_street(TileRect plot) const {
        const auto x = plot.x0 - origin.x + 1;
        const auto y = plot.y0 - origin.y + 1;
        const auto x1 = std::min(x + static_cast<std::int32_t>(plot.w),
                                 kAiTownBlocksX * kAiBlockPeriodX + 1);
        const auto y1 = std::min(y + static_cast<std::int32_t>(plot.h),
                                 kAiTownBlocksY * kAiBlockPeriodY + 1);
        for (auto sy = std::max(y, 0); sy < y1; ++sy) {
            for (auto sx = std::max(x, 0); sx < x1; ++sx) {
                if (streets[static_cast<std::size_t>(sy)][static_cast<std::size_t>(sx)]) {
                    return true;
                }
            }
        }
        return false;
    }
};

/// Whether a stonemason of `mbt` at (x, y, rot) is close enough to an entrance of `quarry`.
bool mason_serves(const BuildingType& mbt, std::int32_t x, std::int32_t y, std::uint8_t rot,
                  const Building& quarry, const BuildingType& qbt) {
    const auto [fw, fh] = footprint(mbt, rot);
    std::vector<TileXY> qdoors;
    collect_doors(qbt, quarry.x, quarry.y, quarry.rotation, qdoors);
    if (std::any_of(qdoors.begin(), qdoors.end(), [&](TileXY d) {
            return d.x >= x && d.x < x + static_cast<std::int32_t>(fw) &&
                   d.y >= y && d.y < y + static_cast<std::int32_t>(fh);
        })) {
        return false; // never wall off the quarry's outdoor entrance tiles under its own mason
    }
    const std::int32_t cx = x + (static_cast<std::int32_t>(fw) - 1) / 2;
    const std::int32_t cy = y + (static_cast<std::int32_t>(fh) - 1) / 2;
    for (const WalkPoint& e : entrance_walk_points(quarry, qbt)) {
        const std::int32_t dx = e.tile.x - cx;
        const std::int32_t dy = e.tile.y - cy;
        if (dx * dx + dy * dy <= kMasonQuarryReach * kMasonQuarryReach) {
            return true;
        }
    }
    return false;
}

/// Whether a stonemason of `mbt` at (x, y, rot) has a quarry of the city in reach.
bool mason_site_served(const CityCensus& cc, const TickContext& tc, const BuildingType& mbt,
                       std::int32_t x, std::int32_t y, std::uint8_t rot) {
    return std::any_of(cc.prod_buildings.begin(), cc.prod_buildings.end(), [&](const Building* q) {
        const BuildingType* qbt = (q->type.v == kTypeQuarryA || q->type.v == kTypeQuarryB)
                                      ? tc.types.find(q->type)
                                      : nullptr;
        return qbt != nullptr && mason_serves(mbt, x, y, rot, *q, *qbt);
    });
}

} // namespace

/// Where a new stonemason goes: the first city quarry no stonemason serves, else the hub.
TileXY mason_target(const CityCensus& cc, const TickContext& tc) {
    for (const Building* q : cc.prod_buildings) {
        const BuildingType* qbt = (q->type.v == kTypeQuarryA || q->type.v == kTypeQuarryB)
                                      ? tc.types.find(q->type)
                                      : nullptr;
        if (qbt == nullptr) {
            continue;
        }
        const bool served = std::any_of(
            cc.prod_buildings.begin(), cc.prod_buildings.end(), [&](const Building* m) {
                const BuildingType* mbt =
                    m->type.v == kTypeStonemason ? tc.types.find(m->type) : nullptr;
                return mbt != nullptr && mason_serves(*mbt, m->x, m->y, m->rotation, *q, *qbt);
            });
        if (!served) {
            return TileXY{q->x + 1, q->y + 1};
        }
    }
    return cc.hub;
}

bool works_a_quarry(const TypeRegistry& types, const BuildingType& bt) {
    for (const GoodsId in : bt.input_goods) {
        for (const BuildingType& q : types.types()) {
            if (q.cls == RuntimeClass::Quarry &&
                std::find(q.output_goods.begin(), q.output_goods.end(), in) !=
                    q.output_goods.end()) {
                return true;
            }
        }
    }
    return false;
}

bool producer_touches_road(const CityCensus& cc, const TickContext& tc, const Building& b) {
    const BuildingType* bt = tc.types.find(b.type);
    if (bt == nullptr || cc.island == nullptr) {
        return false;
    }
    std::vector<TileXY> doors;
    collect_doors(*bt, b.x, b.y, b.rotation, doors);
    if (doors.empty()) {
        const auto [fw, fh] = footprint(*bt, b.rotation);
        collect_perimeter(b.x, b.y, fw, fh, doors);
    }
    return std::any_of(doors.begin(), doors.end(), [&](const TileXY& p) {
        return tile_is_road(*cc.island, tc.types, p.x, p.y);
    });
}

namespace {

/// Whether quarry `q` makes an input of stonemason `mason`.
bool quarry_feeds(const BuildingType& q, const BuildingType& mason) {
    return q.cls == RuntimeClass::Quarry &&
           std::any_of(mason.input_goods.begin(), mason.input_goods.end(), [&](GoodsId g) {
               return std::find(q.output_goods.begin(), q.output_goods.end(), g) !=
                      q.output_goods.end();
           });
}

/// Whether a stonemason of `mbt` at (x, y, rot) has a quarry of its input in reach (the
/// improved mode's mason_site_served for every kind of stonemason).
bool mason_site_served_by(const CityCensus& cc, const TickContext& tc, const BuildingType& mbt,
                          std::int32_t x, std::int32_t y, std::uint8_t rot) {
    return std::any_of(cc.prod_buildings.begin(), cc.prod_buildings.end(), [&](const Building* q) {
        const BuildingType* qbt = tc.types.find(q->type);
        return qbt != nullptr && quarry_feeds(*qbt, mbt) && mason_serves(mbt, x, y, rot, *q, *qbt);
    });
}

} // namespace

TileXY mason_target_for(const CityCensus& cc, const TickContext& tc, const BuildingType& mason) {
    for (const Building* q : cc.prod_buildings) {
        const BuildingType* qbt = tc.types.find(q->type);
        if (qbt == nullptr || !quarry_feeds(*qbt, mason)) {
            continue;
        }
        const bool served =
            std::any_of(cc.prod_buildings.begin(), cc.prod_buildings.end(), [&](const Building* m) {
                return m->type == mason.id &&
                       mason_serves(mason, m->x, m->y, m->rotation, *q, *qbt);
            });
        if (!served) {
            return TileXY{q->x + 1, q->y + 1};
        }
    }
    return cc.hub;
}

namespace {

/// Whether the `fw` x `fh` footprint at (x, y) lies inside `a` (its four corners).
bool footprint_in_area(const SearchArea& a, std::int32_t x, std::int32_t y, std::uint32_t fw,
                       std::uint32_t fh) {
    const std::int32_t x1 = x + static_cast<std::int32_t>(fw) - 1;
    const std::int32_t y1 = y + static_cast<std::int32_t>(fh) - 1;
    return a.contains(x, y) && a.contains(x1, y) && a.contains(x, y1) && a.contains(x1, y1);
}

bool living_field(std::uint32_t id) {
    // Consecutive field types have growing and ripe IDs at offsets 0 and 1.
    const auto stride = kTypeHempCrop - kTypeIndigoCrop;
    return id >= kTypeIndigoCrop && id <= kTypeHerbCrop + 1u &&
           (id - kTypeIndigoCrop) % stride <= 1u;
}

/// Prefer poor ground for processors when other costs are similar.
std::int64_t land_cost(const Island& isl, TileRect fp, bool workshop) {
    const bool soil = workshop && isl.terrain != nullptr &&
                      isl.terrain->fertility.size() == isl.tiles.tile_count();
    std::int64_t cost = 0;
    for (std::uint32_t y = 0; y < fp.h; ++y) {
        for (std::uint32_t x = 0; x < fp.w; ++x) {
            const auto idx = isl.tile_index(fp.x0 + static_cast<std::int32_t>(x),
                                            fp.y0 + static_cast<std::int32_t>(y));
            if (living_field(isl.tiles.object(idx))) {
                cost += kSpurPenalty * kFieldDetour;
            }
            if (soil) {
                cost += isl.terrain->fertility[static_cast<std::size_t>(idx)] & kSoilMask;
            }
        }
    }
    return cost;
}

struct DoorRoute {
    const RoadReach* reach = nullptr;
    std::int32_t goal = -1;
    std::int32_t cost = std::numeric_limits<std::int32_t>::max();

    // Both planning and repair use the same parent paths. The BFS was grown before
    // placing the new building, so a path through its future footprint is invalid.
    bool consider(const RoadReach& rr, const Island& isl, TileXY door, TileRect fp) {
        if (!rr.reached(door.x, door.y)) {
            return false;
        }
        const std::int32_t li = rr.lidx(door.x, door.y);
        std::int32_t score = 0;
        for (auto cur = li; cur >= 0; cur = rr.parent[static_cast<std::size_t>(cur)]) {
            const auto x = rr.ir.x0 + cur % rr.w;
            const auto y = rr.ir.y0 + cur / rr.w;
            if (x >= fp.x0 && x < fp.x0 + static_cast<std::int32_t>(fp.w) &&
                y >= fp.y0 && y < fp.y0 + static_cast<std::int32_t>(fp.h)) {
                return false;
            }
            if (rr.connected[static_cast<std::size_t>(cur)] == 0u) {
                ++score;
                if (score >= cost) {
                    return false;
                }
                if (living_field(isl.tiles.object(isl.tile_index(x, y)))) {
                    score += kFieldDetour;
                }
            }
        }
        if (score >= cost) {
            return false;
        }
        reach = &rr;
        goal = li;
        cost = score;
        return true;
    }
};

/// The reach of `market` (a Kontor or Market of the census' city). `grow` false: only
/// `connected` (the road net already joined), no BFS over free land.
std::optional<RoadReach> road_reach(const CityCensus& cc, const TickContext& tc,
                                    const BuildingType& rbt, const Building& market,
                                    bool grow = true) {
    const Island& isl = *cc.island;
    const City& city = *cc.city;
    const BuildingType* mbt = tc.types.find(market.type);
    if (mbt == nullptr) {
        return std::nullopt;
    }
    RoadReach rr;
    rr.area = search_area(market, *mbt);
    const TileRect sq = rr.area.square();
    const TileRect il = isl.rect();
    const std::int64_t x0 = std::max<std::int64_t>(sq.x0, il.x0);
    const std::int64_t y0 = std::max<std::int64_t>(sq.y0, il.y0);
    const std::int64_t x1 =
        std::min<std::int64_t>(std::int64_t{sq.x0} + sq.w, std::int64_t{il.x0} + il.w);
    const std::int64_t y1 =
        std::min<std::int64_t>(std::int64_t{sq.y0} + sq.h, std::int64_t{il.y0} + il.h);
    if (x1 <= x0 || y1 <= y0) {
        return std::nullopt;
    }
    rr.ir = TileRect{static_cast<std::int32_t>(x0), static_cast<std::int32_t>(y0),
                     static_cast<std::uint32_t>(x1 - x0), static_cast<std::uint32_t>(y1 - y0)};
    rr.w = static_cast<std::int32_t>(rr.ir.w);
    rr.h = static_cast<std::int32_t>(rr.ir.h);
    const std::size_t ntiles = static_cast<std::size_t>(rr.w) * static_cast<std::size_t>(rr.h);
    rr.connected.assign(ntiles, 0u);
    rr.parent.assign(ntiles, -2);
    const auto [mfw, mfh] = footprint(*mbt, market.rotation);
    collect_perimeter(market.x, market.y, mfw, mfh, rr.market_perim);
    static constexpr int kDx[4] = {1, -1, 0, 0};
    static constexpr int kDy[4] = {0, 0, 1, -1};
    // The road tiles reachable from a market's rim over roads.
    std::vector<std::int32_t> q;
    q.reserve(256u);
    for (const TileXY& p : rr.market_perim) {
        const std::int32_t li = rr.lidx(p.x, p.y);
        if (li >= 0 && rr.area.contains(p.x, p.y) && tile_is_road(isl, tc.types, p.x, p.y) &&
            rr.connected[static_cast<std::size_t>(li)] == 0u) {
            rr.connected[static_cast<std::size_t>(li)] = 1u;
            q.push_back(li);
        }
    }
    for (std::size_t qi = 0; qi < q.size(); ++qi) {
        const std::int32_t cx = rr.ir.x0 + (q[qi] % rr.w);
        const std::int32_t cy = rr.ir.y0 + (q[qi] / rr.w);
        for (int d = 0; d < 4; ++d) {
            const std::int32_t nli = rr.lidx(cx + kDx[d], cy + kDy[d]);
            if (nli >= 0 && rr.connected[static_cast<std::size_t>(nli)] == 0u &&
                rr.area.contains(cx + kDx[d], cy + kDy[d]) &&
                tile_is_road(isl, tc.types, cx + kDx[d], cy + kDy[d])) {
                rr.connected[static_cast<std::size_t>(nli)] = 1u;
                q.push_back(nli);
            }
        }
    }
    if (!grow) {
        return rr;
    }
    const auto vgrid = VertexGrid::of(isl);
    auto road_ok = [&](std::int32_t wx, std::int32_t wy) -> bool {
        const Slot idx = isl.tile_index(wx, wy);
        if (idx == kNoSlot || isl.tiles.owner(idx) != city.number.v ||
            tile_has_any_building(isl, idx)) {
            return false;
        }
        if (tile_is_road(isl, tc.types, wx, wy)) {
            return true;
        }
        // Flat land only (all 4 corners equal >= 32) so ANY reshaped corner/T/end piece passes.
        if (vgrid.ok()) {
            const auto h00 = vgrid.at(wx, wy);
            const auto h10 = vgrid.at(wx + 1, wy);
            const auto h01 = vgrid.at(wx, wy + 1);
            const auto h11 = vgrid.at(wx + 1, wy + 1);
            if (!h00 || !h10 || !h01 || !h11 || *h00 < 32u || *h00 != *h10 || *h00 != *h01 ||
                *h00 != *h11) {
                return false;
            }
        }
        return site_valid_for_build(isl, city, tc, rbt, wx, wy, 0u);
    };
    const bool protect_monuments =
        tc.ai_improved && cc.is_capital && cc.town_plan.valid();
    auto monument_road_blocked = [&](std::int32_t wx, std::int32_t wy) -> bool {
        if (!protect_monuments || !cc.town_plan.in_monument_strip(wx, wy) ||
            tile_is_road(isl, tc.types, wx, wy)) {
            return false;
        }
        // Keep virgin monument plots free of through-roads; allow stepping in once a building
        // stands adjacent so any placed monument stays road-connected.
        for (int d = 0; d < 4; ++d) {
            const Slot ni = isl.tile_index(wx + kDx[d], wy + kDy[d]);
            if (ni != kNoSlot && tile_has_any_building(isl, ni)) {
                return false;
            }
        }
        return true;
    };
    if (cc.road_pass_type != rbt.id.v || cc.road_pass.empty()) {
        cc.road_pass_type = rbt.id.v;
        cc.road_pass.assign(static_cast<std::size_t>(isl.tiles.tile_count()), std::int8_t{-1});
    }
    auto passable = [&](std::int32_t wx, std::int32_t wy) -> bool {
        const Slot idx = isl.tile_index(wx, wy);
        if (idx == kNoSlot || !rr.area.contains(wx, wy)) {
            return false;
        }
        if (monument_road_blocked(wx, wy)) {
            return false;
        }
        std::int8_t& memo = cc.road_pass[static_cast<std::size_t>(idx)];
        if (memo < 0) {
            memo = road_ok(wx, wy) ? std::int8_t{1} : std::int8_t{0};
        }
        return memo != 0;
    };
    std::vector<std::int32_t> bfs;
    bfs.reserve(1024u);
    for (const std::int32_t li : q) {
        rr.parent[static_cast<std::size_t>(li)] = -1;
        bfs.push_back(li);
    }
    for (const TileXY& p : rr.market_perim) {
        const std::int32_t li = rr.lidx(p.x, p.y);
        if (li >= 0 && rr.parent[static_cast<std::size_t>(li)] == -2 && passable(p.x, p.y)) {
            rr.parent[static_cast<std::size_t>(li)] = -1;
            bfs.push_back(li);
        }
    }
    // Bounded BFS up to kAiRoadReachMaxTiles passable tiles across the city.
    for (std::size_t bi = 0; bi < bfs.size() && bfs.size() < kAiRoadReachMaxTiles; ++bi) {
        const std::int32_t cx = rr.ir.x0 + (bfs[bi] % rr.w);
        const std::int32_t cy = rr.ir.y0 + (bfs[bi] / rr.w);
        for (int d = 0; d < 4; ++d) {
            const std::int32_t nx = cx + kDx[d];
            const std::int32_t ny = cy + kDy[d];
            const std::int32_t nli = rr.lidx(nx, ny);
            if (nli >= 0 && rr.parent[static_cast<std::size_t>(nli)] == -2 && passable(nx, ny)) {
                rr.parent[static_cast<std::size_t>(nli)] = bfs[bi];
                bfs.push_back(nli);
            }
        }
    }
    return rr;
}

/// The grown reach of every market of the city (none whose disc misses the island).
std::vector<RoadReach> market_reaches(const CityCensus& cc, const TickContext& tc,
                                      const BuildingType& rbt, bool grow) {
    std::vector<RoadReach> out;
    for (const Building* m : cc.markets) {
        if (auto r = road_reach(cc, tc, rbt, *m, grow)) {
            out.push_back(std::move(*r));
        }
    }
    return out;
}

} // namespace

/// Improved mode: flood-fills dry walkable land & built bridges reachable from the city's Kontor
/// without crossing unbridged rivers (2701..2707) or sheer cliff walls (tile slope > 16 or step
/// jump > 16). Prevents placing Markets, Chapels, Taverns, Stalls, Mines or Huts across unbridged
/// rivers or atop inaccessible cliff plateaus.
void build_kontor_land(CityCensus& cc, const TickContext& tc) {
    cc.kontor_land.clear();
    if (cc.island == nullptr) {
        return;
    }
    const Island& isl = *cc.island;
    const TileRect r = isl.rect();
    const std::size_t n = static_cast<std::size_t>(isl.tiles.tile_count());
    if (n == 0u) {
        return;
    }
    // Bound BFS to the city's market bounding box (+52 tiles) so 448x448 continents stay <0.05ms.
    std::int32_t bx0 = r.x0;
    std::int32_t by0 = r.y0;
    std::int32_t bx1 = r.x0 + static_cast<std::int32_t>(r.w);
    std::int32_t by1 = r.y0 + static_cast<std::int32_t>(r.h);
    if (!cc.markets.empty()) {
        std::int32_t mx0 = std::numeric_limits<std::int32_t>::max();
        std::int32_t my0 = std::numeric_limits<std::int32_t>::max();
        std::int32_t mx1 = std::numeric_limits<std::int32_t>::min();
        std::int32_t my1 = std::numeric_limits<std::int32_t>::min();
        for (const Building* m : cc.markets) {
            mx0 = std::min(mx0, m->x - 52);
            my0 = std::min(my0, m->y - 52);
            mx1 = std::max(mx1, m->x + 56);
            my1 = std::max(my1, m->y + 56);
        }
        bx0 = std::max(bx0, mx0);
        by0 = std::max(by0, my0);
        bx1 = std::min(bx1, mx1);
        by1 = std::min(by1, my1);
    }
    const auto vgrid = VertexGrid::of(isl);
    auto is_bridge_tile = [&](Slot idx) -> bool {
        const std::uint32_t oid = isl.tiles.object(idx);
        if (oid == 0u) {
            return false;
        }
        if (const BuildingType* obt = tc.types.find(TypeId{oid}); obt != nullptr) {
            if (obt->prodtype == 198u || is_road_bridge(*obt) || is_road_pier(*obt) ||
                is_road_ramp(*obt)) {
                return true;
            }
        }
        return (oid >= 2509u && oid <= 2519u) || (oid >= 2529u && oid <= 2537u) ||
               (oid >= 3955u && oid <= 3998u);
    };
    auto is_river_tile = [&](Slot idx) -> bool {
        const std::uint32_t obj = isl.tiles.object(idx);
        if (obj == 0u) {
            return false;
        }
        if (obj >= 2701u && obj <= 2709u) {
            return true;
        }
        if (const BuildingType* obt = tc.types.find(TypeId{obj}); obt != nullptr) {
            return is_river_object(*obt);
        }
        return false;
    };
    auto tile_avg_h = [&](std::int32_t wx, std::int32_t wy, Slot idx) -> std::int32_t {
        if (vgrid.ok()) {
            const auto h00 = vgrid.at(wx, wy);
            const auto h10 = vgrid.at(wx + 1, wy);
            const auto h01 = vgrid.at(wx, wy + 1);
            const auto h11 = vgrid.at(wx + 1, wy + 1);
            if (h00 && h10 && h01 && h11) {
                return static_cast<std::int32_t>(
                    (static_cast<unsigned>(*h00) + static_cast<unsigned>(*h10) +
                     static_cast<unsigned>(*h01) + static_cast<unsigned>(*h11)) /
                    4u);
            }
        }
        if (isl.terrain && idx < isl.terrain->height.size()) {
            return static_cast<std::int32_t>(isl.terrain->height[static_cast<std::size_t>(idx)]);
        }
        return 48;
    };
    auto land_passable = [&](std::int32_t wx, std::int32_t wy) -> bool {
        const Slot idx = isl.tile_index(wx, wy);
        if (idx == kNoSlot) {
            return false;
        }
        if (cc.city != nullptr) {
            const std::uint32_t o = isl.tiles.owner(idx);
            if (o != tc.cfg.neutral_owner && o != cc.city->number.v) {
                return false; // never flood through another city's territory on shared islands
            }
        }
        if (is_bridge_tile(idx)) {
            return true;
        }
        if (is_river_tile(idx)) {
            return false; // unbridged river / waterfall / river mouth
        }
        if (isl.tiles.object(idx) == 0u && isl.tiles.walk_code(idx) == 7u &&
            isl.tiles.walk_mask(idx) == 0x1ffu) {
            return false; // demolished bridge channel over river
        }
        if (vgrid.ok()) {
            const auto h00 = vgrid.at(wx, wy);
            const auto h10 = vgrid.at(wx + 1, wy);
            const auto h01 = vgrid.at(wx, wy + 1);
            const auto h11 = vgrid.at(wx + 1, wy + 1);
            if (!h00 || !h10 || !h01 || !h11) {
                return false;
            }
            const unsigned lo = std::min({*h00, *h10, *h01, *h11});
            const unsigned hi = std::max({*h00, *h10, *h01, *h11});
            const unsigned mean =
                (static_cast<unsigned>(*h00) + static_cast<unsigned>(*h10) +
                 static_cast<unsigned>(*h01) + static_cast<unsigned>(*h11)) /
                4u;
            if (lo == 0u || mean < 32u) {
                return false; // sea / deep shore
            }
            if (hi - lo > 16u) {
                return false; // sheer cliff wall: carts & walkers cannot climb
            }
        } else if (isl.terrain && idx < isl.terrain->height.size() &&
                   isl.terrain->height[static_cast<std::size_t>(idx)] < 32u) {
            return false;
        }
        return true;
    };

    cc.kontor_land.assign(n, 0u);
    std::vector<TileXY> q;
    q.reserve(2048u);
    auto seed_tile = [&](std::int32_t wx, std::int32_t wy) {
        if (wx < bx0 || wy < by0 || wx >= bx1 || wy >= by1) {
            return;
        }
        const Slot idx = isl.tile_index(wx, wy);
        if (idx == kNoSlot || cc.kontor_land[static_cast<std::size_t>(idx)] != 0u) {
            return;
        }
        if (land_passable(wx, wy)) {
            cc.kontor_land[static_cast<std::size_t>(idx)] = 1u;
            q.push_back(TileXY{wx, wy});
        }
    };
    const Building* anchor = cc.kontor != nullptr
                                 ? cc.kontor
                                 : (!cc.markets.empty() ? cc.markets.front() : nullptr);
    if (anchor != nullptr) {
        if (const BuildingType* abt = tc.types.find(anchor->type); abt != nullptr) {
            const auto [afw, afh] = footprint(*abt, anchor->rotation);
            // Seed strictly inside & orthogonally adjacent (1 tile) to the Kontor so a 1-tile-wide
            // river running beside the Kontor is NEVER jumped across during BFS seeding.
            for (std::int32_t oy = -1; oy <= static_cast<std::int32_t>(afh); ++oy) {
                for (std::int32_t ox = -1; ox <= static_cast<std::int32_t>(afw); ++ox) {
                    if ((ox == -1 || ox == static_cast<std::int32_t>(afw)) &&
                        (oy == -1 || oy == static_cast<std::int32_t>(afh))) {
                        continue;
                    }
                    seed_tile(anchor->x + ox, anchor->y + oy);
                }
            }
        }
    }
    if (q.empty()) {
        for (std::int32_t oy = -3; oy <= 3; ++oy) {
            for (std::int32_t ox = -3; ox <= 3; ++ox) {
                seed_tile(cc.hub.x + ox, cc.hub.y + oy);
            }
        }
    }
    if (q.empty()) {
        cc.kontor_land.clear(); // synthetic island without walkable seed: don't block placement
        return;
    }
    static constexpr int kDx[4] = {1, -1, 0, 0};
    static constexpr int kDy[4] = {0, 0, 1, -1};
    for (std::size_t head = 0; head < q.size(); ++head) {
        const TileXY cur = q[head];
        const Slot cidx = isl.tile_index(cur.x, cur.y);
        const std::int32_t ch = tile_avg_h(cur.x, cur.y, cidx);
        for (int d = 0; d < 4; ++d) {
            const std::int32_t nx = cur.x + kDx[d];
            const std::int32_t ny = cur.y + kDy[d];
            if (nx < bx0 || ny < by0 || nx >= bx1 || ny >= by1) {
                continue;
            }
            const Slot nidx = isl.tile_index(nx, ny);
            if (nidx == kNoSlot || cc.kontor_land[static_cast<std::size_t>(nidx)] != 0u) {
                continue;
            }
            if (!land_passable(nx, ny)) {
                continue;
            }
            const std::int32_t nh = tile_avg_h(nx, ny, nidx);
            if (std::abs(nh - ch) > 16 && !is_bridge_tile(nidx)) {
                continue;
            }
            cc.kontor_land[static_cast<std::size_t>(nidx)] = 1u;
            q.push_back(TileXY{nx, ny});
        }
    }
}

namespace {

bool footprint_reaches_kontor(const CityCensus& cc, const TickContext& tc, std::int32_t x,
                              std::int32_t y, std::uint32_t fw, std::uint32_t fh) {
    (void)tc;
    if (cc.island == nullptr || cc.kontor_land.empty()) {
        return true;
    }
    const auto& reach = cc.kontor_land;
    const Island& isl = *cc.island;
    for (std::int32_t oy = -1; oy <= static_cast<std::int32_t>(fh); ++oy) {
        for (std::int32_t ox = -1; ox <= static_cast<std::int32_t>(fw); ++ox) {
            if ((ox == -1 || ox == static_cast<std::int32_t>(fw)) &&
                (oy == -1 || oy == static_cast<std::int32_t>(fh))) {
                continue; // orthogonal perimeter & footprint only (no diagonal river/cliff jump)
            }
            const Slot idx = isl.tile_index(x + ox, y + oy);
            if (idx != kNoSlot && idx < reach.size() && reach[static_cast<std::size_t>(idx)] != 0u) {
                return true;
            }
        }
    }
    return false;
}

const std::vector<RoadReach>& cached_dirt_reaches(const CityCensus& cc, const TickContext& tc) {
    if (!cc.dirt_reach_read) {
        cc.dirt_reach_read = true;
        if (const BuildingType* rbt = tc.types.find(TypeId{kTypeDirtRoad}); rbt != nullptr) {
            cc.dirt_reaches = market_reaches(cc, tc, *rbt, /*grow=*/true);
        }
    }
    return cc.dirt_reaches;
}

/// The first best site of `scan(row0, row1, best, best_score)` over rows [0, rows), where a site
/// wins on a strictly greater score in row order. On the host's executor each row is a job (the
/// pool balances them; most rows of a scan hold no owned tile): the rows' firsts, merged in row
/// order with the same strict `>`, are the serial answer (`scan` reads the world only).
template <class Score, class Scan>
std::optional<PlacementWire> best_over_rows(const TickContext& tc, std::int32_t rows,
                                            Score init_score, const Scan& scan) {
    struct Best {
        std::optional<PlacementWire> site;
        Score score;
    };
    Best out{std::nullopt, init_score};
    if (tc.executor == nullptr || rows < 2) {
        scan(0, rows, out.site, out.score);
        return out.site;
    }
    std::vector<Best> per_row(static_cast<std::size_t>(rows), Best{std::nullopt, init_score});
    parallel_for(*tc.executor, static_cast<std::uint64_t>(rows), [&](std::uint64_t i) {
        const auto row = static_cast<std::int32_t>(i);
        scan(row, row + 1, per_row[i].site, per_row[i].score);
    });
    for (const Best& b : per_row) {
        if (b.site && b.score > out.score) {
            out = b;
        }
    }
    return out.site;
}

std::optional<PlacementWire> find_best_placement(const CityCensus& cc, const TickContext& tc,
                                                 const BuildingType& bt, TileXY target,
                                                 PlaceZone zone, PlayerId owner,
                                                 const UncoveredResult* district,
                                                 std::uint32_t min_covered) {
    const Island& isl = *cc.island;
    const City& city = *cc.city;
    const TileRect r = isl.rect();
    const bool use_plan = tc.ai_improved && cc.is_capital && cc.town_plan.valid();
    const bool multi_rot = (zone == PlaceZone::Coast || zone == PlaceZone::Mine ||
                            zone == PlaceZone::Quarry ||
                            (use_plan && zone == PlaceZone::PublicCenter && bt.width != bt.height));
    const std::uint8_t max_rot = multi_rot ? kAiRotCount : 1u;

    // Improved mode (AI-ECO-4): mines, quarries and coastal producers (Fishers/Whalers) go only
    // inside a market's cart disc where the road connector can join them; shipyards pay directly
    // from city stock and do not use market carts, so requiring cart reach on 5x5 water footprints
    // would wrongly lock out valid coastal shipyards.
    const std::vector<RoadReach>* cart_reaches = nullptr;
    const bool is_shipyard = bt.id.v == kTypeSmallShipyard || bt.id.v == kTypeLargeShipyard;
    if (tc.ai_improved && !is_shipyard &&
        (zone == PlaceZone::Mine || zone == PlaceZone::Quarry || zone == PlaceZone::Coast)) {
        cart_reaches = &cached_dirt_reaches(cc, tc);
        if (cart_reaches->empty()) {
            cart_reaches = nullptr; // no market to join: keep the unchecked placement
        }
    }
    std::vector<TileXY> cart_perim;
    auto cart_can_reach_type = [&](const BuildingType& check_bt, std::int32_t x, std::int32_t y,
                                   std::uint8_t rot) {
        if (cart_reaches == nullptr) {
            return true;
        }
        const auto [fw, fh] = footprint(check_bt, rot);
        cart_perim.clear();
        collect_perimeter(x, y, fw, fh, cart_perim);
        return std::any_of(cart_reaches->begin(), cart_reaches->end(), [&](const RoadReach& rr) {
            return footprint_in_area(rr.area, x, y, fw, fh) &&
                   std::any_of(cart_perim.begin(), cart_perim.end(),
                               [&](const TileXY& q) { return rr.reached(q.x, q.y); });
        });
    };
    auto cart_can_reach = [&](std::int32_t x, std::int32_t y, std::uint8_t rot) {
        return cart_can_reach_type(bt, x, y, rot);
    };

    // Special fast targeted search for Mines near discovered ore deposits (Salt, Iron, Gold, Gems).
    if (zone == PlaceZone::Mine) {
        for (const OreObject& ore : isl.ore_objects) {
            if (!ore_matches_mine(tc.types, ore, bt)) {
                continue;
            }
            if (!std::binary_search(ore.discovered.begin(), ore.discovered.end(), owner)) {
                continue;
            }
            for (std::int32_t dy = -5; dy <= 5; ++dy) {
                for (std::int32_t dx = -5; dx <= 5; ++dx) {
                    const std::int32_t wx = ore.x + dx;
                    const std::int32_t wy = ore.y + dy;
                    for (std::uint8_t rot = 0; rot < 4u; ++rot) {
                        const auto [mfw, mfh] = footprint(bt, rot);
                        if (site_valid_for_build(isl, city, tc, bt, wx, wy, rot) &&
                            footprint_reaches_kontor(cc, tc, wx, wy, mfw, mfh) &&
                            cart_can_reach(wx, wy, rot)) {
                            return PlacementWire{bt.id, wx, wy, rot};
                        }
                    }
                }
            }
        }
        return std::nullopt;
    }

    // Bound city-owned tile scans to the union of market territory boxes (+pad) so 448x448 Huge
    // continents do not iterate ~200k neutral tiles per AI quarry/coast/market placement check.
    auto city_owned_bounds = [&](std::int32_t pad, std::uint32_t margin_lo,
                                 std::uint32_t margin_hi) -> std::array<std::uint32_t, 4> {
        std::uint32_t lx0 = margin_lo;
        std::uint32_t ly0 = margin_lo;
        std::uint32_t lx1 = r.w > margin_hi ? (r.w - margin_hi) : margin_lo;
        std::uint32_t ly1 = r.h > margin_hi ? (r.h - margin_hi) : margin_lo;
        if (!cc.markets.empty() && lx1 > lx0 && ly1 > ly0) {
            std::int32_t wx0 = std::numeric_limits<std::int32_t>::max();
            std::int32_t wy0 = std::numeric_limits<std::int32_t>::max();
            std::int32_t wx1 = std::numeric_limits<std::int32_t>::min();
            std::int32_t wy1 = std::numeric_limits<std::int32_t>::min();
            for (const Building* m : cc.markets) {
                wx0 = std::min(wx0, m->x - pad);
                wy0 = std::min(wy0, m->y - pad);
                wx1 = std::max(wx1, m->x + pad);
                wy1 = std::max(wy1, m->y + pad);
            }
            const std::int32_t rel_x0 = std::max<std::int32_t>(static_cast<std::int32_t>(lx0), wx0 - r.x0);
            const std::int32_t rel_y0 = std::max<std::int32_t>(static_cast<std::int32_t>(ly0), wy0 - r.y0);
            const std::int32_t rel_x1 = std::min<std::int32_t>(static_cast<std::int32_t>(lx1), wx1 - r.x0 + 1);
            const std::int32_t rel_y1 = std::min<std::int32_t>(static_cast<std::int32_t>(ly1), wy1 - r.y0 + 1);
            lx0 = static_cast<std::uint32_t>(std::max<std::int32_t>(0, rel_x0));
            ly0 = static_cast<std::uint32_t>(std::max<std::int32_t>(0, rel_y0));
            lx1 = static_cast<std::uint32_t>(std::max<std::int32_t>(static_cast<std::int32_t>(lx0), rel_x1));
            ly1 = static_cast<std::uint32_t>(std::max<std::int32_t>(static_cast<std::int32_t>(ly0), rel_y1));
        }
        return {lx0, ly0, lx1, ly1};
    };

    // Special search for Quarries / Coastal buildings across owned island area
    if (zone == PlaceZone::Quarry || zone == PlaceZone::Coast) {
        // The site nearest `target` wins, ties to the first in row order, then the lowest
        // rotation: the candidates are tried in that order, so the first valid one is the answer.
        struct Cand {
            std::int64_t d2;
            std::int32_t y, x;
        };
        std::vector<Cand> cands;
        const std::uint32_t max_side = std::max(bt.width, bt.height);
        const auto [lx0, ly0, lx1, ly1] = city_owned_bounds(36, 1u, max_side);
        const auto vgrid_qc = VertexGrid::of(isl);
        for (std::uint32_t ly = ly0; ly < ly1; ++ly) {
            for (std::uint32_t lx = lx0; lx < lx1; ++lx) {
                const std::int32_t wx = r.x0 + static_cast<std::int32_t>(lx);
                const std::int32_t wy = r.y0 + static_cast<std::int32_t>(ly);
                // For Coast buildings (5x5 Shipyards, 3x4 Fishers), the top-left tile can sit
                // over water on north/west coasts while the inland half is owned — check all 4
                // corners of the footprint before rejecting!
                bool any_owned = false;
                const std::int32_t ox_hi = static_cast<std::int32_t>(max_side) - 1;
                const TileXY corners[4] = {{wx, wy},
                                           {wx + ox_hi, wy},
                                           {wx, wy + ox_hi},
                                           {wx + ox_hi, wy + ox_hi}};
                for (const TileXY& c : corners) {
                    const Slot cidx = isl.tile_index(c.x, c.y);
                    if (cidx != kNoSlot && isl.tiles.owner(cidx) == city.number.v) {
                        any_owned = true;
                        break;
                    }
                }
                if (!any_owned) {
                    continue;
                }
                if (vgrid_qc.ok()) {
                    const auto h0 = vgrid_qc.at(wx, wy);
                    const auto h1 = vgrid_qc.at(wx + static_cast<std::int32_t>(max_side), wy);
                    const auto h2 = vgrid_qc.at(wx, wy + static_cast<std::int32_t>(max_side));
                    const auto h3 = vgrid_qc.at(wx + static_cast<std::int32_t>(max_side),
                                                wy + static_cast<std::int32_t>(max_side));
                    if (h0 && h1 && h2 && h3) {
                        const std::uint8_t hi = std::max({*h0, *h1, *h2, *h3});
                        const std::uint8_t lo = std::min({*h0, *h1, *h2, *h3});
                        if (zone == PlaceZone::Quarry && !bt.highmap.empty() &&
                            (hi < 64u || lo < 48u)) {
                            continue; // beach/low-flat slopes cannot hold a mountain Quarry
                        }
                        if (zone == PlaceZone::Coast &&
                            site::coast_class_supported(bt.flags_word) && lo >= 48u) {
                            continue; // strictly dry inland plateau cannot satisfy coast check
                        }
                    }
                }
                const std::int64_t dx = wx - target.x;
                const std::int64_t dy = wy - target.y;
                cands.push_back(Cand{dx * dx + dy * dy, wy, wx});
            }
        }
        std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) {
            return std::tie(a.d2, a.y, a.x) < std::tie(b.d2, b.y, b.x);
        });
        const BuildingType* mason_bt = nullptr;
        if (zone == PlaceZone::Quarry) {
            for (const BuildingType& cand_m : tc.types.types()) {
                if (quarry_feeds(bt, cand_m)) {
                    mason_bt = &cand_m;
                    if (cand_m.id.v == kTypeStonemason) {
                        break;
                    }
                }
            }
        }
        auto quarry_has_mason_site = [&](std::int32_t qx, std::int32_t qy, std::uint8_t qrot) {
            if (mason_bt == nullptr) {
                return true;
            }
            Building hyp_q{};
            hyp_q.type = bt.id;
            hyp_q.x = qx;
            hyp_q.y = qy;
            hyp_q.rotation = qrot;
            const auto [qfw, qfh] = footprint(bt, qrot);
            const std::int32_t qx1 = qx + static_cast<std::int32_t>(qfw);
            const std::int32_t qy1 = qy + static_cast<std::int32_t>(qfh);
            for (const WalkPoint& e : entrance_walk_points(hyp_q, bt)) {
                for (std::int32_t my = e.tile.y - kMasonQuarryReach;
                     my <= e.tile.y + kMasonQuarryReach; ++my) {
                    for (std::int32_t mx = e.tile.x - kMasonQuarryReach;
                         mx <= e.tile.x + kMasonQuarryReach; ++mx) {
                        for (std::uint8_t mrot = 0u; mrot < 4u; ++mrot) {
                            const auto [rmfw, rmfh] = footprint(*mason_bt, mrot);
                            const std::int32_t rmx1 = mx + static_cast<std::int32_t>(rmfw);
                            const std::int32_t rmy1 = my + static_cast<std::int32_t>(rmfh);
                            if (mx < qx1 && rmx1 > qx && my < qy1 && rmy1 > qy) {
                                continue; // overlaps the quarry itself
                            }
                            const bool in_mkt = cc.markets.empty() ||
                                std::any_of(cc.markets.begin(), cc.markets.end(),
                                            [&](const Building* m) {
                                                return std::max(std::abs(mx - m->x),
                                                                std::abs(my - m->y)) <= 22;
                                            });
                            if (mason_serves(*mason_bt, mx, my, mrot, hyp_q, bt) && in_mkt &&
                                site_valid_for_build(isl, city, tc, *mason_bt, mx, my, mrot) &&
                                cart_can_reach_type(*mason_bt, mx, my, mrot)) {
                                return true;
                            }
                        }
                    }
                }
            }
            return false;
        };
        std::optional<PlacementWire> fallback_quarry;
        for (const Cand& c : cands) {
            // Keep Whalers clear of the Kontor berth and spaced from other Whalers so ships and
            // whaling boats don't pile up on identical dock tiles.
            if (zone == PlaceZone::Coast && bt.cls == RuntimeClass::Whaler) {
                if (cc.kontor != nullptr &&
                    std::max(std::abs(c.x - cc.kontor->x), std::abs(c.y - cc.kontor->y)) < 5) {
                    continue;
                }
                bool near_whaler = false;
                for (const Building* pb : cc.prod_buildings) {
                    if (pb->type.v == kTypeWhaler &&
                        std::max(std::abs(c.x - pb->x), std::abs(c.y - pb->y)) < 5) {
                        near_whaler = true;
                        break;
                    }
                }
                if (near_whaler) {
                    continue;
                }
            }
            for (std::uint8_t rot = 0; rot < 4u; ++rot) {
                const auto [qfw, qfh] = footprint(bt, rot);
                if (site_valid_for_build(isl, city, tc, bt, c.x, c.y, rot) &&
                    footprint_reaches_kontor(cc, tc, c.x, c.y, qfw, qfh) &&
                    cart_can_reach(c.x, c.y, rot)) {
                    if (zone != PlaceZone::Quarry || quarry_has_mason_site(c.x, c.y, rot)) {
                        return PlacementWire{bt.id, c.x, c.y, rot};
                    }
                    if (!fallback_quarry.has_value()) {
                        fallback_quarry = PlacementWire{bt.id, c.x, c.y, rot};
                    }
                }
            }
        }
        // In improved mode, refuse to place a dead quarry with no reachable Stonemason site
        // (lets P8 MarketExpand claim flat land next to the mountain); keep fallback in legacy mode.
        if (!tc.ai_improved && fallback_quarry.has_value()) {
            return fallback_quarry;
        }
        return std::nullopt;
    }

    // Special search for Main Market territory expansion: maximize newly claimed neutral flat tiles,
    // mountain slopes (for Quarries), and neutral ore deposits (for Salt/Iron Mines).
    if (zone == PlaceZone::MarketExpand) {
        const auto vgrid = VertexGrid::of(isl);
        const auto [lx0_raw, ly0_raw, lx1, ly1] = city_owned_bounds(36, 2u, 4u);
        const std::uint32_t lx0 = (lx0_raw & 1u) ? (lx0_raw + 1u) : lx0_raw;
        const std::uint32_t ly0 = (ly0_raw & 1u) ? (ly0_raw + 1u) : ly0_raw;
        const auto rows = static_cast<std::int32_t>(ly1 > ly0 ? ((ly1 - ly0 + 1u) / 2u) : 0u);
        auto scan_expand = [&](std::int32_t min_dist) {
            return best_over_rows<std::int64_t>(tc, rows, 0, [&](std::int32_t row0, std::int32_t row1,
                                                   std::optional<PlacementWire>& best,
                                                   std::int64_t& best_score) {
            for (std::int32_t row = row0; row < row1; ++row) {
                const auto ly = ly0 + static_cast<std::uint32_t>(2 * row);
                if (ly + 4u >= r.h) continue;
                for (std::uint32_t lx = lx0; lx < lx1 && lx + 4u < r.w; lx += 2u) {
                    const std::int32_t wx = r.x0 + static_cast<std::int32_t>(lx);
                    const std::int32_t wy = r.y0 + static_cast<std::int32_t>(ly);
                    const Slot idx = isl.tile_index(wx, wy);
                    if (idx == kNoSlot || isl.tiles.owner(idx) != city.number.v) {
                        continue;
                    }
                    // Keep >= min_dist tiles away from existing markets/Kontor so we gain territory
                    bool too_close = false;
                    for (const Building* m : cc.markets) {
                        if (std::max(std::abs(wx - m->x), std::abs(wy - m->y)) < min_dist) {
                            too_close = true;
                            break;
                        }
                    }
                    if (too_close || !site_valid_for_build(isl, city, tc, bt, wx, wy, 0)) {
                        continue;
                    }
                    if (tc.ai_improved &&
                        !footprint_reaches_kontor(cc, tc, wx, wy, bt.width, bt.height)) {
                        continue;
                    }
                    // Sample neutral land & mountain slopes within radius 22 (stride 4 for speed)
                    std::int64_t gained = 0;
                    for (std::int32_t dy = -20; dy <= 20; dy += 4) {
                        for (std::int32_t dx = -20; dx <= 20; dx += 4) {
                            const Slot sidx = isl.tile_index(wx + dx, wy + dy);
                            if (sidx == kNoSlot || isl.tiles.owner(sidx) != tc.cfg.neutral_owner) {
                                continue;
                            }
                            if (isl.tiles.walk_code(sidx) == 2u) {
                                gained += 10;
                            }
                            if (vgrid.ok()) {
                                if (const auto vh = vgrid.at(wx + dx, wy + dy);
                                    vh.has_value() && *vh >= 64u) {
                                    gained +=
                                        (cc.is_capital && cc.quarries == 0u && cc.stonemasons == 0u)
                                            ? 120
                                            : 35;
                                }
                            }
                        }
                    }
                    // Strong bonus for claiming near an unowned ore deposit, plus a smooth directional
                    // gradient so stepping-stone colony markets walk straight toward distant mountains.
                    for (const OreObject& ore : isl.ore_objects) {
                        if (tc.ai_improved &&
                            !std::binary_search(ore.discovered.begin(), ore.discovered.end(), owner)) {
                            continue;
                        }
                        const Slot oidx = isl.tile_index(ore.x, ore.y);
                        if (oidx == kNoSlot || isl.tiles.owner(oidx) != tc.cfg.neutral_owner) {
                            continue;
                        }
                        const std::int32_t od = std::max(std::abs(ore.x - wx), std::abs(ore.y - wy));
                        if (od <= 24) {
                            gained += 450;
                        }
                        if (tc.ai_improved) {
                            const std::int64_t grad =
                                kAiMarketOreGradBase - std::int64_t{od} * kAiMarketOreGradSlope;
                            if (grad > 0) {
                                gained += grad;
                            }
                        }
                    }
                    // In improved mode, once the plaza market exists, encourage Market #3+ to claim
                    // dedicated industrial/meadow land well away from the residential civic center.
                    if (use_plan && cc.markets.size() >= kAiHouseHalfOffset &&
                        std::max(std::abs(wx - cc.town_plan.civic_center.x),
                                 std::abs(wy - cc.town_plan.civic_center.y)) >= kAiFarmMinCivicDist) {
                        gained += kAiProdMarketAwayBonus;
                    }
                    if (gained > best_score) {
                        best_score = gained;
                        best = PlacementWire{bt.id, wx, wy, 0};
                    }
                }
            }
            });
        };
        if (auto first = scan_expand(15)) {
            return first;
        }
        // On cramped/shared islands where >= 15-tile spacing leaves no legal site, relax to 10.
        return tc.ai_improved ? scan_expand(10) : std::nullopt;
    }

    // HouseGrid: in improved mode (Phase B), lay double-row 8x8 back-to-back housing blocks
    // (period 9x9) aligned to the reserved plaza, rotated per corner so 100% of upgrade variants
    // (including 520 and 541) expose a walkable door onto an adjacent block street.
    const bool planned_house = use_plan && zone == PlaceZone::HouseGrid &&
                               bt.width == kAiHouseFootprint && bt.height == kAiHouseFootprint;
    HouseBlocks blocks;
    if (use_plan) {
        blocks.survey(cc);
    }
    HouseFrontage frontage;
    const auto vgrid = VertexGrid::of(isl);
    auto street_flat_or_road = [&](std::int32_t sx, std::int32_t sy) -> bool {
        const Slot si = isl.tile_index(sx, sy);
        if (si == kNoSlot || isl.tiles.owner(si) != city.number.v) {
            return false;
        }
        if (tile_is_road(isl, tc.types, sx, sy)) {
            return true;
        }
        if (tile_has_any_building(isl, si)) {
            return false;
        }
        if (!vgrid.ok()) {
            return true;
        }
        const auto h00 = vgrid.at(sx, sy);
        const auto h10 = vgrid.at(sx + 1, sy);
        const auto h01 = vgrid.at(sx, sy + 1);
        const auto h11 = vgrid.at(sx + 1, sy + 1);
        return h00 && h10 && h01 && h11 && *h00 >= kAiTerrainFlatMinHeight && *h00 == *h10 &&
               *h00 == *h01 && *h00 == *h11;
    };
    auto street_mask = [&](std::int32_t wx, std::int32_t wy, std::optional<TileXY> corner) {
        std::uint32_t available = 0u;
        for (std::size_t i = 0; i < frontage.perimeter.size(); ++i) {
            const auto d = frontage.perimeter[i];
            if ((!corner || d.x == corner->x || d.y == corner->y) &&
                street_flat_or_road(wx + d.x, wy + d.y)) {
                available |= 1u << i;
            }
        }
        return available;
    };
    if (planned_house) {
        std::optional<PlacementWire> best;
        std::int64_t best_score = std::numeric_limits<std::int64_t>::min();
        frontage.prepare(tc, bt.id);
        const std::int32_t gx0 = cc.town_plan.plaza.x0;
        const std::int32_t gy0 = cc.town_plan.plaza.y0;
        // Collect existing Food stands so new house blocks strongly prefer stand-covered ground.
        std::vector<TileXY> food_stands;
        for (const auto& list : city.index.lists) {
            for (const auto& slot : list.slots) {
                if (slot.has_value() && slot->type.v == kTypeStandFoodSalt) {
                    food_stands.push_back(TileXY{slot->x, slot->y});
                }
            }
        }
        for (std::int32_t by = -kAiBlockSearchY; by <= kAiBlockSearchY; ++by) {
            for (std::int32_t bx = -kAiBlockSearchX; bx <= kAiBlockSearchX; ++bx) {
                const std::int32_t x0 = gx0 + bx * kAiBlockPeriodX;
                const std::int32_t y0 = gy0 + by * kAiBlockPeriodY;
                // Reward finishing already served blocks, without overwhelming food coverage.
                const auto occupied =
                    blocks.occupied[static_cast<std::size_t>(by + kAiBlockSearchY)]
                                   [static_cast<std::size_t>(bx + kAiBlockSearchX)];
                for (std::int32_t row = 0; row < kAiBlockRows; ++row) {
                    for (std::int32_t col = 0; col < kAiBlockCols; ++col) {
                        const std::int32_t wx = x0 + col * kAiHouseFootprint;
                        const std::int32_t wy = y0 + row * kAiHouseFootprint;
                        if (cc.town_plan.overlaps_plaza(
                                wx, wy, static_cast<std::uint32_t>(kAiHouseFootprint),
                                static_cast<std::uint32_t>(kAiHouseFootprint), 1)) {
                            continue;
                        }
                        const TileXY corner{col == 0 ? -1 : kAiHouseFootprint,
                                            row == 0 ? -1 : kAiHouseFootprint};
                        const auto available = street_mask(wx, wy, corner);
                        const auto rot = frontage.rotation(available);
                        if (!rot || !site_valid_for_build(isl, city, tc, bt, wx, wy, *rot) ||
                            !footprint_reaches_kontor(cc, tc, wx, wy, bt.width, bt.height)) {
                            continue;
                        }
                        const std::int64_t dx = wx + kAiHouseHalfOffset - target.x;
                        const std::int64_t dy = wy + kAiHouseHalfOffset - target.y;
                        std::int64_t sc = -(dx * dx + dy * dy) * kAiHouseDistWeight;
                        if (std::max(std::abs(dx), std::abs(dy)) <= kAiHousePrimaryDiscRadius) {
                            sc += kAiHousePrimaryDiscBonus;
                        }
                        if (!food_stands.empty()) {
                            const bool in_food = std::any_of(
                                food_stands.begin(), food_stands.end(), [&](const TileXY& fs) {
                                    return std::max(
                                               std::abs(wx + kAiHouseHalfOffset - fs.x),
                                               std::abs(wy + kAiHouseHalfOffset - fs.y)) <=
                                           kAiStandCoverRadius;
                                });
                            if (in_food) {
                                sc += kAiHouseStandCoveredBonus;
                            }
                        }
                        const bool touches_road =
                            footprint_touches_road(isl, tc.types, wx, wy, bt.width, bt.height);
                        if (touches_road) {
                            sc += kAiHouseBlockRoadBonus;
                        }
                        // S-08: Fill interior vacancies inside already-started 2x2 blocks before
                        // sprawling outward onto new empty blocks; reward road-adjacent infill.
                        if (occupied >= 1u && occupied < kAiBlockCols * kAiBlockRows) {
                            sc += kAiHouseInfillBonus;
                            if (touches_road) {
                                sc += kAiHouseBlockRoadBonus * 2;
                            }
                        }
                        sc += occupied * kAiHouseFlatStreetBonus;
                        if (std::popcount(available) == kAiHouseFootprint + kAiHouseFootprint) {
                            sc += kAiHouseFlatStreetBonus;
                        }
                        // Two-way district separation: keep new houses clear of Foresters (so
                        // trees do not regrow inside town blocks) and existing grazing/crop farms.
                        for (const Building* pb : cc.prod_buildings) {
                            const std::int32_t pd =
                                std::max(std::abs(wx + kAiHouseHalfOffset - (pb->x + 1)),
                                         std::abs(wy + kAiHouseHalfOffset - (pb->y + 1)));
                            if (pb->type.v == kTypeForester && pd < kAiHouseForesterClearance) {
                                sc -= kAiHouseNearForesterPenalty;
                            } else if (pd < kAiHouseFarmClearance) {
                                const BuildingType* pbt = tc.types.find(pb->type);
                                if (pbt != nullptr && (pbt->cls == RuntimeClass::Farm ||
                                                       pbt->cls == RuntimeClass::SmallFarm)) {
                                    sc -= kAiHouseNearFarmPenalty;
                                } else if (pbt != nullptr && pd < kAiWorkshopHouseClearance &&
                                           (pbt->cls == RuntimeClass::Workshop ||
                                            pbt->cls == RuntimeClass::DualWorkshop ||
                                            pbt->cls == RuntimeClass::WeaponsWorkshop)) {
                                    sc -= kAiWorkshopNearHousePenalty;
                                }
                            }
                        }
                        if (sc > best_score) {
                            best_score = sc;
                            best = PlacementWire{bt.id, wx, wy, *rot};
                        }
                    }
                }
            }
        }
        if (best) {
            return best;
        }
    } else if (zone == PlaceZone::HouseGrid) {
        std::optional<PlacementWire> best;
        std::int64_t best_score = std::numeric_limits<std::int64_t>::min();
        const std::int32_t base_gx = (target.x - cc.grid_origin.x) / 5;
        const std::int32_t base_gy = (target.y - cc.grid_origin.y) / 5;
        for (std::int32_t gy = base_gy - 10; gy <= base_gy + 10; ++gy) {
            for (std::int32_t gx = base_gx - 10; gx <= base_gx + 10; ++gx) {
                const std::int32_t wx = cc.grid_origin.x + gx * 5;
                const std::int32_t wy = cc.grid_origin.y + gy * 5;
                if (!site_valid_for_build(isl, city, tc, bt, wx, wy, 0)) {
                    continue;
                }
                const std::int64_t dx = wx + 2 - target.x;
                const std::int64_t dy = wy + 2 - target.y;
                std::int64_t sc = -(dx * dx + dy * dy) * 2;
                if (footprint_touches_road(isl, tc.types, wx, wy, bt.width, bt.height)) {
                    sc += 180; // strong preference to line existing streets!
                }
                if (sc > best_score) {
                    best_score = sc;
                    best = PlacementWire{bt.id, wx, wy, 0};
                }
            }
        }
        if (best) {
            return best;
        }
        // Fallback: scan across all owned market territory if 5x5 grid cells are blocked by hills/coast
    }

    // General search: for Farms/Workshops/HouseGrid-fallback/Defense scan the full union of all
    // owned market boxes (so Market #2..#6 immediately open up new land!); for Stands/Publics keep
    // centered tightly around the uncovered-house centroid `target` with step=1 so 4x3 Chapels and
    // 6x7 Churches never miss valid odd-parity slots in packed grids!
    const bool large_public =
        (zone == PlaceZone::PublicCenter) && (bt.width >= 5u || bt.height >= 5u);
    const std::int32_t large_pub_rad =
        tc.ai_improved
            ? std::max<std::int32_t>(kAiLargePublicMinScanRadius,
                                     static_cast<std::int32_t>(bt.action_radius))
            : kAiLargePublicMinScanRadius;
    const std::int32_t max_rad =
        (zone == PlaceZone::StandCentroid)
            ? 17
            : ((zone == PlaceZone::PublicCenter)
                   ? (large_public ? large_pub_rad : 22)
                   : ((zone == PlaceZone::Farm || zone == PlaceZone::Defense) ? 24 : 20));
    const bool quarry_input =
        (zone == PlaceZone::Workshop || (tc.ai_improved && bt.id.v != kTypeStonemason)) &&
        works_a_quarry(tc.types, bt);
    const bool is_quarry_mason = zone == PlaceZone::Workshop && quarry_input;
    const std::int32_t step =
        (zone == PlaceZone::StandCentroid || zone == PlaceZone::PublicCenter || is_quarry_mason)
            ? 1
            : 2;
    const std::int32_t mason_rad = kMasonQuarryReach + static_cast<std::int32_t>(kAiHouseHalfOffset * 2u);
    std::int32_t scan_x0 = target.x - (is_quarry_mason ? mason_rad : max_rad);
    std::int32_t scan_y0 = target.y - (is_quarry_mason ? mason_rad : max_rad);
    std::int32_t scan_x1 = target.x + (is_quarry_mason ? mason_rad : max_rad);
    std::int32_t scan_y1 = target.y + (is_quarry_mason ? mason_rad : max_rad);
    const bool wide_market_scan =
        !is_quarry_mason &&
        (zone == PlaceZone::Farm || zone == PlaceZone::Workshop ||
         zone == PlaceZone::HouseGrid || zone == PlaceZone::Defense);
    if (wide_market_scan) {
        for (const Building* m : cc.markets) {
            scan_x0 = std::min(scan_x0, m->x - 20);
            scan_y0 = std::min(scan_y0, m->y - 20);
            scan_x1 = std::max(scan_x1, m->x + 22);
            scan_y1 = std::max(scan_y1, m->y + 22);
        }
    }
    bool already_in_plaza = false;
    if (use_plan && (zone == PlaceZone::PublicCenter || zone == PlaceZone::StandCentroid)) {
        const auto check_list = [&](const std::vector<const Building*>& list) {
            for (const Building* b : list) {
                if (b->type == bt.id && cc.town_plan.overlaps_plaza(b->x, b->y, 1u, 1u, 0)) {
                    already_in_plaza = true;
                    break;
                }
            }
        };
        check_list(cc.service_buildings);
        if (!already_in_plaza && bt.id.v == kTypeMarket) {
            check_list(cc.markets);
        }
    }
    const bool has_church = std::any_of(
        cc.service_buildings.begin(), cc.service_buildings.end(),
        [](const Building* b) { return b->type.v == kTypeChurch; });
    const bool in_primary_plaza =
        use_plan && !already_in_plaza &&
        (zone == PlaceZone::PublicCenter || zone == PlaceZone::StandCentroid) &&
        std::max(std::abs(target.x - cc.town_plan.civic_center.x),
                 std::abs(target.y - cc.town_plan.civic_center.y)) <= kAiPlazaPullRadius;
    if (in_primary_plaza) {
        scan_x0 = std::min(scan_x0, cc.town_plan.plaza.x0);
        scan_y0 = std::min(scan_y0, cc.town_plan.plaza.y0);
        scan_x1 =
            std::max(scan_x1, cc.town_plan.plaza.x0 + static_cast<std::int32_t>(cc.town_plan.plaza.w));
        scan_y1 =
            std::max(scan_y1, cc.town_plan.plaza.y0 + static_cast<std::int32_t>(cc.town_plan.plaza.h));
    }
    scan_x0 = std::max(scan_x0, r.x0);
    scan_y0 = std::max(scan_y0, r.y0);
    scan_x1 = std::min(scan_x1, r.x0 + static_cast<std::int32_t>(r.w) - 1);
    scan_y1 = std::min(scan_y1, r.y0 + static_cast<std::int32_t>(r.h) - 1);

    auto within_market_reach = [&](std::int32_t wx, std::int32_t wy, std::int32_t max_d) -> bool {
        if (cc.markets.empty()) {
            return true;
        }
        for (const Building* m : cc.markets) {
            if (std::max(std::abs(wx - m->x), std::abs(wy - m->y)) <= max_d) {
                return true;
            }
        }
        return false;
    };

    // Producers and workshops go only inside a market's cart disc and where the road connector
    // can join them: a market cart walks roads only (OQ-103), so else nothing is ever fetched.
    const std::vector<RoadReach>* reaches = nullptr;
    if (zone == PlaceZone::Farm || zone == PlaceZone::Workshop) {
        reaches = &cached_dirt_reaches(cc, tc);
        if (reaches->empty()) {
            if (tc.ai_improved && !cc.markets.empty()) {
                return std::nullopt; // don't place unreachable producers when markets exist
            }
            reaches = nullptr; // no market to join: keep the unchecked placement
        }
    }
    // For ordinary producers, up to four orientations share at most two footprints.
    // Flood each door mask once, then compare the usable approaches in local coordinates.
    const bool orient = tc.ai_improved && reaches != nullptr;
    const std::uint8_t variants =
        orient && bt.width != bt.height ? kFootprintVariants : max_rot;
    const std::uint8_t directions = orient ? kAiRotCount : max_rot;
    std::array<std::vector<TileXY>, kAiRotCount> exits;
    if (reaches != nullptr) {
        for (std::uint8_t rot = 0; rot < directions; ++rot) {
            if (orient) {
                collect_doors(bt, 0, 0, rot, exits[rot]);
            }
            if (exits[rot].empty()) {
                const auto [fw, fh] = footprint(bt, rot);
                collect_perimeter(0, 0, fw, fh, exits[rot]);
            }
            // Same footprint, same access tile: the earlier rotation always wins.
            // Avoid retracing identical cart paths for open yards on every site.
            for (std::size_t old = rot % variants; old < rot; old += variants) {
                const auto& prev = exits[old];
                std::erase_if(exits[rot], [&](TileXY p) {
                    return std::find(prev.begin(), prev.end(), p) != prev.end();
                });
            }
        }
    }
    const auto approach_cost = [&](TileRect fp, std::uint8_t& chosen) {
        DoorRoute best;
        for (std::size_t dir = chosen; dir < directions; dir += variants) {
            if (exits[dir].empty()) {
                continue;
            }
            for (const RoadReach& rr : *reaches) {
                if (!footprint_in_area(rr.area, fp.x0, fp.y0, fp.w, fp.h)) {
                    continue;
                }
                for (const auto& off : exits[dir]) {
                    const TileXY door{fp.x0 + off.x, fp.y0 + off.y};
                    if (!orient) {
                        if (rr.reached(door.x, door.y)) {
                            return 0; // frozen AI accepts any reachable side
                        }
                    } else if (best.consider(rr, isl, door, fp)) {
                        chosen = static_cast<std::uint8_t>(dir);
                        if (best.cost == 0) {
                            return 0;
                        }
                    }
                }
            }
        }
        return best.reach == nullptr ? -1 : best.cost;
    };
    const auto crop_id = tc.ai_improved && zone == PlaceZone::Farm ? crop_tile_for_farm(bt.id.v) : 0u;
    const BuildingType* ripe_crop = crop_id != 0u ? tc.types.find(TypeId{crop_id + 1u}) : nullptr;
    const bool other_mason = tc.ai_improved && bt.id.v != kTypeStonemason && quarry_input;
    const bool need_workshop_market =
        tc.ai_improved && zone == PlaceZone::Workshop && bt.action_radius > kAiWorkshopCarrierMargin &&
        !bt.input_goods.empty() && !quarry_input && !cc.markets.empty();
    auto workshop_reaches_market = [&](std::int32_t wx, std::int32_t wy, std::uint32_t fw,
                                       std::uint32_t fh) -> bool {
        const std::int64_t rad =
            static_cast<std::int64_t>(bt.action_radius - kAiWorkshopCarrierMargin);
        const std::int64_t r2 = rad * rad;
        const std::int64_t cx = wx + static_cast<std::int64_t>(fw / kAiHouseHalfOffset);
        const std::int64_t cy = wy + static_cast<std::int64_t>(fh / kAiHouseHalfOffset);
        for (const Building* m : cc.markets) {
            const std::int64_t dx = cx - (m->x + 1);
            const std::int64_t dy = cy - (m->y + 1);
            if (dx * dx + dy * dy <= r2) {
                return true;
            }
        }
        return false;
    };

    const std::int32_t rows = scan_y1 < scan_y0 ? 0 : (scan_y1 - scan_y0) / step + 1;
    const bool first_forester_fallback =
        tc.ai_improved && bt.id.v == kTypeForester && cc.foresters == 0u;
    // Coverage precedes the normal plaza, road and distance tie-breaks. Check it at
    // the centre of each legal rotated footprint, not at the original search target.
    using SiteScore = std::pair<std::uint32_t, std::int64_t>;
    return best_over_rows(tc, rows, SiteScore{0u, std::numeric_limits<std::int64_t>::min()},
                          [&](std::int32_t row0, std::int32_t row1,
                              std::optional<PlacementWire>& best, SiteScore& best_score) {
    for (std::int32_t row = row0; row < row1; ++row) {
        const std::int32_t wy = scan_y0 + row * step;
        for (std::int32_t wx = scan_x0; wx <= scan_x1; wx += step) {
            const Slot idx = isl.tile_index(wx, wy);
            if (idx == kNoSlot || isl.tiles.owner(idx) != city.number.v) {
                continue;
            }
            if ((zone == PlaceZone::Farm || zone == PlaceZone::Workshop) &&
                !within_market_reach(wx, wy,
                                     (is_quarry_mason || first_forester_fallback) ? 22 : 19)) {
                continue;
            }
            const std::int64_t dx = wx - target.x;
            const std::int64_t dy = wy - target.y;
            for (std::uint8_t shape = 0; shape < variants; ++shape) {
                std::uint8_t rot = shape;
                const auto [fw, fh] = footprint(bt, rot);
                const bool starter_house_fallback =
                    zone == PlaceZone::HouseGrid && cc.houses.size() < kAiStarterHousesBase;
                const bool in_plaza_margin =
                    use_plan && cc.town_plan.overlaps_plaza(wx, wy, fw, fh, 1);
                if (in_plaza_margin && !is_quarry_mason && !starter_house_fallback &&
                    !first_forester_fallback &&
                    (zone == PlaceZone::Farm || zone == PlaceZone::Workshop ||
                     zone == PlaceZone::HouseGrid)) {
                    continue;
                }
                if (use_plan && already_in_plaza && zone == PlaceZone::PublicCenter &&
                    cc.town_plan.overlaps_plaza(wx, wy, fw, fh, 0)) {
                    continue; // never let a 2nd church/chapel/tavern steal Plaza #1 monument slots
                }
                if (use_plan && is_quarry_mason &&
                    cc.town_plan.overlaps_plaza(wx, wy, fw, fh, 0) &&
                    wy <= cc.town_plan.north_y1) {
                    continue; // still keep stonemasons out of the North monument strip
                }
                const std::int32_t farm_hard_clear =
                    first_forester_fallback ? kAiFirstForesterMinClearance : 5;
                if (zone == PlaceZone::Farm &&
                    !far_enough_from_houses(cc, wx, wy, fw, fh, farm_hard_clear)) {
                    continue;
                }
                if (need_workshop_market && !workshop_reaches_market(wx, wy, fw, fh)) {
                    continue;
                }
                if (planned_house) {
                    // Off-grid lots have no designated corner. Still require one feasible
                    // entrance for every upgrade variant before using a fallback plot.
                    const auto safe_rot = frontage.rotation(street_mask(wx, wy, std::nullopt));
                    if (!safe_rot) {
                        continue;
                    }
                    rot = *safe_rot;
                }
                if (!site_valid_for_build(isl, city, tc, bt, wx, wy, rot)) {
                    continue;
                }
                if (!footprint_reaches_kontor(cc, tc, wx, wy, fw, fh)) {
                    continue;
                }
                const bool on_block_street = use_plan && blocks.blocks_street({wx, wy, fw, fh});
                if (on_block_street && !first_forester_fallback && !is_quarry_mason) {
                    continue;
                }
                const auto spur = reaches != nullptr ? approach_cost({wx, wy, fw, fh}, rot) : 0;
                if (spur < 0 ||
                    (rot != shape && !site_valid_for_build(isl, city, tc, bt, wx, wy, rot))) {
                    continue;
                }
                if (bt.id.v == kTypeStonemason && !mason_site_served(cc, tc, bt, wx, wy, rot)) {
                    continue;
                }
                // Improved mode: every other stonemason, too, only where a quarry of its input
                // is in reach (AI-ECO-4).
                if (other_mason && !mason_site_served_by(cc, tc, bt, wx, wy, rot)) {
                    continue;
                }
                std::int64_t sc = wide_market_scan
                                      ? -((dx * dx + dy * dy) / 4)
                                      : -(dx * dx + dy * dy) * 3;
                sc -= kSpurPenalty * spur;
                if (tc.ai_improved && (zone == PlaceZone::Farm || zone == PlaceZone::Workshop)) {
                    sc -= land_cost(isl, {wx, wy, fw, fh}, zone == PlaceZone::Workshop);
                }
                if (first_forester_fallback && (in_plaza_margin || on_block_street)) {
                    sc -= kAiPlazaIntrudePenalty;
                }
                if (zone == PlaceZone::StandCentroid || zone == PlaceZone::PublicCenter ||
                    zone == PlaceZone::Workshop) {
                    if (orient ? spur == 0 : footprint_touches_road(isl, tc.types, wx, wy, fw, fh)) {
                        sc += 250;
                    }
                    if (!use_plan && zone != PlaceZone::StandCentroid &&
                        !sits_on_street_corridor(cc.grid_origin, wx, wy, fw, fh)) {
                        sc += 80;
                    }
                    if (in_primary_plaza && zone == PlaceZone::PublicCenter) {
                        const bool north_monument =
                            bt.id.v == kTypeUniversity || bt.id.v == kTypeChurch;
                        const bool is_monument =
                            north_monument || std::max(fw, fh) >= kAiPlazaMonumentMinSide;
                        if (is_monument) {
                            const bool in_north = cc.town_plan.fits_in_band(
                                wx, wy, fw, fh, cc.town_plan.north_y0, cc.town_plan.north_y1);
                            const bool in_south = cc.town_plan.fits_in_band(
                                wx, wy, fw, fh, cc.town_plan.south_y0, cc.town_plan.south_y1);
                            const bool reserve_north =
                                !north_monument && (cc.universities == 0u || !has_church);
                            if ((north_monument && in_north) || (!north_monument && in_south)) {
                                sc += kAiPlazaBandBonus;
                                if ((in_north &&
                                     wy + static_cast<std::int32_t>(fh) - 1 == cc.town_plan.north_y1) ||
                                    (in_south && wy == cc.town_plan.south_y0)) {
                                    sc += kAiPlazaAvenueTouchBonus;
                                }
                                // Pack North-strip monuments (Church 6x7) flush to the left/right
                                // edge so an 8x8 University always has continuous room beside it.
                                if (in_north &&
                                    (wx == cc.town_plan.plaza.x0 ||
                                     wx + static_cast<std::int32_t>(fw) ==
                                         cc.town_plan.plaza.x0 +
                                             static_cast<std::int32_t>(cc.town_plan.plaza.w))) {
                                    sc += kAiPlazaNorthCornerBonus;
                                }
                            } else if (north_monument && in_south) {
                                sc += kAiPlazaAvenueTouchBonus;
                            } else if (reserve_north &&
                                       cc.town_plan.overlaps_plaza(wx, wy, fw, fh, 0) &&
                                       wy <= cc.town_plan.north_y1) {
                                // Keep Bathhouse/Library/Theatre in the South strip so they never
                                // occupy the North-strip 8x8 University slot.
                                sc -= kAiPlazaIntrudePenalty;
                            } else if (!reserve_north && in_north) {
                                sc += kAiPlazaBandBonus;
                            }
                        } else {
                            if (cc.town_plan.fits_in_band(wx, wy, fw, fh, cc.town_plan.core_y0,
                                                          cc.town_plan.core_y1)) {
                                // Pull first civic-core services tightly toward civic_center so
                                // radius-20 Chapel/Tavern cover all 4 sides of the plaza equally.
                                const std::int64_t cdx =
                                    wx + static_cast<std::int64_t>(fw / kAiHouseHalfOffset) -
                                    cc.town_plan.civic_center.x;
                                const std::int64_t cdy =
                                    wy + static_cast<std::int64_t>(fh / kAiHouseHalfOffset) -
                                    cc.town_plan.civic_center.y;
                                sc += kAiPlazaBandBonus -
                                      (cdx * cdx + cdy * cdy) * kAiPlazaCoreCenterWeight;
                            } else if (cc.town_plan.fits_in_band(wx, wy, fw, fh,
                                                                 cc.town_plan.south_y0,
                                                                 cc.town_plan.south_y1)) {
                                sc += kAiPlazaAvenueTouchBonus;
                            } else if (cc.town_plan.overlaps_plaza(wx, wy, fw, fh, 0) &&
                                       wy <= cc.town_plan.north_y1) {
                                sc -= kAiPlazaIntrudePenalty;
                            }
                        }
                    } else if (in_primary_plaza && zone == PlaceZone::StandCentroid) {
                        if (cc.town_plan.fits_in_band(wx, wy, fw, fh, cc.town_plan.core_y0,
                                                      cc.town_plan.core_y1)) {
                            const std::int64_t cdx = wx - cc.town_plan.civic_center.x;
                            const std::int64_t cdy = wy - cc.town_plan.civic_center.y;
                            sc += kAiPlazaBandBonus -
                                  (cdx * cdx + cdy * cdy) * kAiPlazaCoreCenterWeight;
                        } else if (cc.town_plan.in_monument_strip(wx, wy)) {
                            sc -= kAiPlazaIntrudePenalty;
                        }
                    } else if (use_plan && zone == PlaceZone::Workshop) {
                        const std::int32_t cx = wx + static_cast<std::int32_t>(fw / kAiHouseHalfOffset);
                        const std::int32_t cy = wy + static_cast<std::int32_t>(fh / kAiHouseHalfOffset);
                        const std::int32_t cd =
                            std::max(std::abs(cx - cc.town_plan.civic_center.x),
                                     std::abs(cy - cc.town_plan.civic_center.y));
                        if (cd < kAiWorkshopMinCivicDist) {
                            sc -= kAiWorkshopInsideDiscPenalty;
                        }
                        if (!is_quarry_mason &&
                            !far_enough_from_houses(cc, wx, wy, fw, fh,
                                                    kAiWorkshopHouseClearance)) {
                            sc -= kAiWorkshopNearHousePenalty;
                        }
                        if (cc.kontor != nullptr) {
                            const std::int64_t hx = cc.kontor->x - cc.town_plan.civic_center.x;
                            const std::int64_t hy = cc.kontor->y - cc.town_plan.civic_center.y;
                            if ((cx - cc.town_plan.civic_center.x) * hx +
                                    (cy - cc.town_plan.civic_center.y) * hy >
                                0) {
                                sc += kAiProdSideBonus;
                            }
                        }
                        // Avoid placing noisy workshops (Smith, etc.) right inside a Hunting
                        // Lodge's woods where they clear fauna habitat.
                        for (const Building* pb : cc.prod_buildings) {
                            if ((pb->type.v == kTypeHunter || pb->type.v == kTypeFurTrapper) &&
                                std::max(std::abs(pb->x - wx), std::abs(pb->y - wy)) <= 6) {
                                sc -= 1200;
                                break;
                            }
                        }
                    }
                } else if (zone == PlaceZone::Farm) {
                    if (use_plan) {
                        const std::int32_t cx = wx + static_cast<std::int32_t>(fw / kAiHouseHalfOffset);
                        const std::int32_t cy = wy + static_cast<std::int32_t>(fh / kAiHouseHalfOffset);
                        const std::int32_t cd =
                            std::max(std::abs(cx - cc.town_plan.civic_center.x),
                                     std::abs(cy - cc.town_plan.civic_center.y));
                        if (cd < kAiFarmMinCivicDist) {
                            sc -= kAiFarmInsideDiscPenalty;
                            if (cd < kAiFarmInnerCivicDist) {
                                sc -= kAiFarmInnerRingPenalty;
                            }
                        }
                        const bool is_forest_worker = bt.id.v == kTypeForester ||
                                                      bt.id.v == kTypeHunter ||
                                                      bt.id.v == kTypeFurTrapper;
                        if (is_forest_worker &&
                            !far_enough_from_houses(cc, wx, wy, fw, fh,
                                                    kAiForesterHouseClearance)) {
                            sc -= kAiForesterNearHousePenalty;
                        } else if (!is_forest_worker &&
                                   !far_enough_from_houses(cc, wx, wy, fw, fh,
                                                           kAiFarmHouseClearance)) {
                            sc -= kAiFarmNearHousePenalty;
                        }
                    }
                    // Prefer spots matching the farm's actual resource (trees for Foresters/Hunters,
                    // lush GRAS meadows for Sheep/Cattle/Small Farms, clear soil for plantations).
                    if (bt.id.v == kTypeForester || bt.id.v == kTypeHunter ||
                        bt.id.v == kTypeFurTrapper) {
                        const bool is_hunter_lodge =
                            bt.id.v == kTypeHunter || bt.id.v == kTypeFurTrapper;
                        const auto trees = count_forest_near(
                            isl, tc.types, wx + 1, wy + 1, 5, city.number.v, tc.cfg.neutral_owner,
                            is_hunter_lodge ? std::optional<TileRect>{TileRect{wx, wy, fw, fh}}
                                            : std::nullopt);
                        if (tc.ai_improved && is_hunter_lodge && trees < kAiHunterMinTrees) {
                            continue;
                        }
                        sc += static_cast<std::int64_t>(trees) * (is_hunter_lodge ? 60 : 28);
                        if (tc.ai_improved && is_hunter_lodge) {
                            for (const Building* pb : cc.prod_buildings) {
                                const BuildingType* pbt = tc.types.find(pb->type);
                                const std::int32_t pd =
                                    std::max(std::abs(pb->x - wx), std::abs(pb->y - wy));
                                if (pbt != nullptr && pbt->cls == RuntimeClass::Workshop &&
                                    pd < 6) {
                                    sc -= 1200;
                                }
                            }
                            for (const Building* hb : cc.houses) {
                                const std::int32_t hd =
                                    std::max(std::abs(hb->x - wx), std::abs(hb->y - wy));
                                if (hd < 6) {
                                    sc -= 800;
                                    break;
                                }
                            }
                        }
                        if (tc.ai_improved) {
                            for (const Building* pb : cc.prod_buildings) {
                                const std::int32_t pd =
                                    std::max(std::abs(pb->x - wx), std::abs(pb->y - wy));
                                if ((pb->type.v == kTypeForester || pb->type.v == kTypeHunter ||
                                     pb->type.v == kTypeFurTrapper) &&
                                    pd < kAiForestFarmMinSpacing) {
                                    sc -= kAiForestFarmOverlapPenalty;
                                } else if (bt.id.v == kTypeForester &&
                                           (pb->type.v == kTypeSheepFarm ||
                                            pb->type.v == kTypeCattleFarm ||
                                            pb->type.v == kTypeSmallFarm) &&
                                           pd < kAiGrazerMinSpacing) {
                                    sc -= kAiGrazerOverlapPenalty;
                                }
                            }
                        }
                    } else if (bt.id.v == kTypeSheepFarm || bt.id.v == kTypeCattleFarm ||
                               bt.id.v == kTypeSmallFarm) {
                        const std::uint32_t grass = count_grass_near(
                            isl, tc.types, wx + 1, wy + 1, 5, city.number.v, tc.cfg.neutral_owner);
                        // SmallFarm (809) grows Potatoes -> Alcohol on open soil as well as grazing
                        // Grass -> Food: never hard-reject bare soil for SmallFarm in improved mode!
                        const bool pure_grazer =
                            bt.id.v != kTypeSmallFarm || !tc.ai_improved;
                        if (grass == 0u && pure_grazer) {
                            continue; // the box holds the radius-5 graze disc: no grass to graze
                        }
                        sc += static_cast<std::int64_t>(grass) * 45;
                        if (grass < 4u && pure_grazer) {
                            sc -= 2000; // strongly avoid forest/bare ground for grazers
                        }
                        if (tc.ai_improved) {
                            bool shared_pasture = false;
                            for (const Building* pb : cc.prod_buildings) {
                                if ((pb->type.v == kTypeSheepFarm ||
                                     pb->type.v == kTypeCattleFarm ||
                                     pb->type.v == kTypeSmallFarm ||
                                     pb->type.v == kTypeForester) &&
                                    std::max(std::abs(pb->x - wx), std::abs(pb->y - wy)) <
                                        kAiGrazerMinSpacing) {
                                    sc -= kAiGrazerOverlapPenalty;
                                    shared_pasture |= pure_grazer &&
                                        (pb->type.v == kTypeSheepFarm || pb->type.v == kTypeCattleFarm);
                                }
                            }
                            // An extra barn sharing a depleted pasture does not create wool.
                            // Keep mixed farms eligible for their separate crop line.
                            if (shared_pasture) {
                                continue;
                            }
                        }
                    } else {
                        int open_soil = 0;
                        for (int oy = -3; oy <= 5; oy += 2) {
                            for (int ox = -3; ox <= 5; ox += 2) {
                                const Slot sidx = isl.tile_index(wx + ox, wy + oy);
                                if (sidx != kNoSlot && isl.tiles.owner(sidx) == city.number.v &&
                                    isl.tiles.walk_code(sidx) == 2u &&
                                    !tile_has_any_building(isl, sidx)) {
                                    // Score only marginal soil. An existing field, a dry sample or
                                    // land under the new plantation does not add another harvest.
                                    if (tc.ai_improved &&
                                        ((ox >= 0 && oy >= 0 &&
                                          static_cast<std::uint32_t>(ox) < fw &&
                                          static_cast<std::uint32_t>(oy) < fh) ||
                                         living_field(isl.tiles.object(sidx)) ||
                                         (ripe_crop != nullptr &&
                                          site::crop_dry(isl, tc.types, wx + ox, wy + oy,
                                                         *ripe_crop)))) {
                                        continue;
                                    }
                                    ++open_soil;
                                }
                            }
                        }
                        sc += static_cast<std::int64_t>(open_soil) * 35;
                    }
                    if (orient ? spur == 0 : footprint_touches_road(isl, tc.types, wx, wy, fw, fh)) {
                        sc += 60;
                    }
                }
                std::uint32_t covered = 0u;
                if (district != nullptr) {
                    covered = district->covered_at(
                        TileXY{wx + static_cast<std::int32_t>(fw / kAiHouseHalfOffset),
                               wy + static_cast<std::int32_t>(fh / kAiHouseHalfOffset)});
                    if (covered < min_covered) {
                        continue;
                    }
                }
                std::int64_t final_sc = sc;
                if (tc.ai_improved &&
                    (bt.cls == RuntimeClass::Hunter || bt.cls == RuntimeClass::FurTrapper)) {
                    const int hpct = hunting_site_percent(isl, tc.types, tc.cfg, wx, wy, &bt, rot);
                    if (hpct <= 0) {
                        continue;
                    }
                    final_sc += static_cast<std::int64_t>(hpct) * 30;
                    if (hpct < 40) {
                        final_sc -= 1500;
                    }
                }
                const SiteScore score{covered, final_sc};
                if (score > best_score) {
                    best_score = score;
                    best = PlacementWire{bt.id, wx, wy, rot};
                }
            }
        }
    }
    });
}

/// Validates a batch of road placements against the EXACT `reshape_road_path` + `placement_rule`
/// + `footprint_all_owned_rule` + figure-veto checks used by `apply.cpp::build` (so `build_atomic`
/// never rolls back a road command!).
bool validate_road_batch(const Island& isl, const City& city, const TickContext& tc,
                         const SerialWorld& sw, const std::vector<TileXY>& path,
                         std::uint32_t road_tid) {
    if (path.empty()) {
        return false;
    }
    const RoadShapeTable table;
    std::vector<std::uint32_t> ids(path.size(), road_tid);
    std::vector<std::uint8_t> rots(path.size(), 0u);
    const RoadAt existing = [&](TileXY p) -> std::optional<RoadObject> {
        const Slot idx = isl.tiles.index_of(p.x, p.y);
        if (idx == kNoSlot) {
            return std::nullopt;
        }
        const std::uint32_t id = isl.tiles.object(idx);
        if (id == 0u) {
            return std::nullopt;
        }
        return RoadObject{id, isl.tiles.foot_rotation(idx)};
    };
    const std::vector<ShapedRoad> shaped = reshape_road_path(table, path, ids, rots, existing);
    if (shaped.empty()) {
        return false;
    }
    std::map<std::uint64_t, TypeId> overlay;
    for (const ShapedRoad& sr : shaped) {
        const BuildingType* bt = tc.types.find(TypeId{sr.id});
        if (bt == nullptr) {
            return false;
        }
        const PlacementRecord rec{TypeId{sr.id}, sr.tile.x, sr.tile.y, sr.rotation, 0};
        if (footprint_all_owned_rule(isl, tc.cfg, *bt, rec, city.number) != Reject::None) {
            return false;
        }
        const Slot idx = isl.tile_index(sr.tile.x, sr.tile.y);
        if (idx == kNoSlot || tile_has_any_building(isl, idx)) {
            return false;
        }
        // Conservative nearby-figure veto avoidance (mirrors check_road_figure_veto; neutral
        // wildlife never vetoes road placement).
        for (const Slot fsi : sw.figures().non_wildlife_slots) {
            const auto& fsl = sw.figures().list.slots[fsi];
            if (!fsl.has_value() || fsl->expiry_stamp.has_value() || fsl->parent.valid() ||
                fsl->job == 0x3Eu) {
                continue;
            }
            const std::int32_t fx = fsl->pos.x >> 8;
            const std::int32_t fy = fsl->pos.y >> 8;
            if (std::abs(fx - sr.tile.x) <= 1 && std::abs(fy - sr.tile.y) <= 1) {
                return false;
            }
        }
        PlacementParams pp = make_ai_placement_params(tc.rules);
        if (!overlay.empty()) {
            pp.object_overlay = &overlay;
        }
        if (placement_rule(isl, tc.types, *bt, rec, pp).reject != Reject::None) {
            return false;
        }
        overlay[idx] = TypeId{sr.id};
    }
    return true;
}

} // namespace

/// Deterministic multi-source BFS road router: finds the first unconnected priority building
/// (Production -> Stands/Publics -> Houses) and lays a 100%-validated shortest flat road prefix
/// connecting it to the Kontor/Market road network! Guarantees zero infinite loops & full cart
/// access to every Forester, Farm, Mine, and Workshop.
/// Checks full build eligibility including player scenario permissions and research enforcement.
bool can_ai_build_type(const TickContext& tc, const SerialWorld& sw, const Player& pl,
                       const BuildingType& bt) {
    if (tc.ai_improved) {
        // Fair play (Phase A.9): only building types belonging to this player's folk (blocks
        // Venetian/Native buildings like 3958/3978) and no internal O-28 upgrade-rewrite ids
        // (1321/1347) that a human cannot select directly from the construction menu.
        if (bt.id.v == kAiUpgradeRewriteChapelId || bt.id.v == kAiUpgradeRewriteSchoolId) {
            return false;
        }
        if (!bt.permissions.folks.empty() &&
            std::find(bt.permissions.folks.begin(), bt.permissions.folks.end(), pl.volk) ==
                bt.permissions.folks.end()) {
            return false;
        }
    }
    const BuildPermissionContext pctx{pl.index, pl.permissions};
    if (!build_eligibility(tc.types, sw.players(), pl.index, bt.id, pctx).allowed()) {
        return false;
    }
    if (tc.rules.enforce_research && bt.research_id != 0u &&
        !pl.research.researched(bt.research_id)) {
        return false;
    }
    return true;
}

bool try_connect_city_roads(const CityCensus& cc, const TickContext& tc, const SerialWorld& sw,
                            const Player& pl, std::uint32_t road_tid, std::vector<Command>& out,
                            AiTraceSink* trace) {
    if (cc.markets.empty()) {
        return false;
    }
    // A mature capital can exhaust its road allowance before a new producer is
    // connected. Allow only the missing producer links beyond that point. The
    // original AI retains its hard limit and colonies retain their own policy.
    const auto target_roads = std::min<std::uint32_t>(
        kRoadTilesMax, kRoadTilesBase + static_cast<std::uint32_t>(cc.houses.size()) *
                                           kRoadTilesPerHouse);
    const bool producers_only = cc.is_capital && cc.roads >= target_roads;
    if (producers_only && (!tc.ai_improved || cc.prod_buildings.empty())) {
        return false;
    }
    const BuildingType* rbt = tc.types.find(TypeId{road_tid});
    const std::int64_t road_gold_res =
        (tc.ai_improved && road_tid == kTypeDirtRoad) ? 0 : 200;
    if (rbt == nullptr || !can_ai_build_type(tc, sw, pl, *rbt) ||
        !can_afford_type(pl, *cc.city, *rbt, road_gold_res)) {
        return false;
    }
    const Island& isl = *cc.island;
    const City& city = *cc.city;
    const std::vector<RoadReach> joined = market_reaches(cc, tc, *rbt, /*grow=*/false);
    if (joined.empty()) {
        return false;
    }
    // A producer's cart comes in only through its doors; in improved mode Phase B, houses also
    // connect via their street-facing doors so double-row blocks never stub into interior seams.
    const bool house_doors = tc.ai_improved && cc.is_capital && cc.town_plan.valid();
    auto building_perimeter = [&](const Building& b, std::vector<TileXY>& perim, bool producer) {
        const BuildingType* bt = tc.types.find(b.type);
        if (bt != nullptr && (producer || (house_doors && bt->cls == RuntimeClass::House))) {
            collect_doors(*bt, b.x, b.y, b.rotation, perim);
            if (!perim.empty()) {
                return;
            }
        }
        const auto [fw, fh] = bt != nullptr ? footprint(*bt, b.rotation)
                                            : std::pair<std::uint32_t, std::uint32_t>{1u, 1u};
        collect_perimeter(b.x, b.y, fw, fh, perim);
    };
    // A producer is joined only through a market whose cart disc holds it (choose_source).
    auto serves = [&](const RoadReach& rr, const Building& b, bool producer) {
        if (!producer) {
            return true;
        }
        const BuildingType* bt = tc.types.find(b.type);
        const auto [fw, fh] = bt != nullptr ? footprint(*bt, b.rotation)
                                            : std::pair<std::uint32_t, std::uint32_t>{1u, 1u};
        return footprint_in_area(rr.area, b.x, b.y, fw, fh);
    };

    // Collect priority targets: Production -> Services -> Houses (skipping already-connected!)
    std::vector<std::pair<const Building*, bool>> targets; // (building, producer)
    targets.reserve(cc.prod_buildings.size() + cc.service_buildings.size() + cc.houses.size());
    for (const Building* b : cc.prod_buildings) {
        targets.emplace_back(b, true);
    }
    if (!producers_only) {
        for (const Building* b : cc.service_buildings) {
            targets.emplace_back(b, false);
        }
        for (const Building* b : cc.houses) {
            targets.emplace_back(b, false);
        }
    }

    auto touches_connected = [&](const Building& b, bool producer) -> bool {
        std::vector<TileXY> perim;
        building_perimeter(b, perim, producer);
        return std::any_of(joined.begin(), joined.end(), [&](const RoadReach& rr) {
            return serves(rr, b, producer) &&
                   std::any_of(perim.begin(), perim.end(), [&](const TileXY& p) {
                       const std::int32_t li = rr.lidx(p.x, p.y);
                       return li >= 0 && rr.connected[static_cast<std::size_t>(li)] != 0u;
                   });
        });
    };

    std::vector<std::pair<const Building*, bool>> need_road;
    for (const auto& t : targets) {
        if (!touches_connected(*t.first, t.second)) {
            need_road.push_back(t);
        }
    }
    if (need_road.empty()) {
        return false;
    }
    if (tc.ai_improved && need_road.size() > 1u) {
        // A producer already sitting on a full output buffer takes precedence
        // over speculative roads. Preserve census order within each group.
        std::stable_partition(need_road.begin(), need_road.end(), [&](const auto& target) {
            const auto* bt = target.second ? tc.types.find(target.first->type) : nullptr;
            return bt != nullptr && stalled_pickup(cc, *target.first, *bt, &tc);
        });
    }
    std::vector<RoadReach> grown_local;
    const std::vector<RoadReach>* grown = &grown_local;
    if (road_tid == kTypeDirtRoad) {
        grown = &cached_dirt_reaches(cc, tc);
    } else {
        grown_local = market_reaches(cc, tc, *rbt, /*grow=*/true);
    }

    const std::uint32_t have_bricks = cc.stock_tons(kGoodsBricks);
    const std::uint32_t tile_bricks = (road_tid == kTypeCobbleRoad) ? 1u : 0u;

    for (const auto& [b, producer] : need_road) {
        std::vector<TileXY> perim;
        building_perimeter(*b, perim, producer);
        DoorRoute route;
        const bool compare_spurs = tc.ai_improved && producer;
        for (const RoadReach& cand : *grown) {
            if (!serves(cand, *b, producer)) {
                continue;
            }
            for (const TileXY& p : perim) {
                if (compare_spurs) {
                    // This footprint is already occupied and excluded by road_reach.
                    route.consider(cand, isl, p, {});
                } else if (cand.reached(p.x, p.y)) {
                    route.reach = &cand;
                    route.goal = cand.lidx(p.x, p.y);
                    break;
                }
            }
            if (!compare_spurs && route.reach != nullptr) {
                break;
            }
        }
        if (route.reach == nullptr) {
            continue; // unreachable via flat buildable tiles -> skip cleanly!
        }
        const RoadReach& rr = *route.reach;
        // Reconstruct path from root -> goal
        std::vector<TileXY> rev;
        // The BFS tree has no cycles: the walk always ends at a root.
        for (std::int32_t cur = route.goal; cur >= 0;
             cur = rr.parent[static_cast<std::size_t>(cur)]) {
            rev.push_back(TileXY{rr.ir.x0 + (cur % rr.w), rr.ir.y0 + (cur / rr.w)});
            if (rr.parent[static_cast<std::size_t>(cur)] == -1) {
                break;
            }
        }
        std::reverse(rev.begin(), rev.end());

        // Keep only non-road tiles along the path, capped by budget & batch size 8
        std::vector<TileXY> to_build;
        std::int64_t spend_gold = 0;
        std::uint32_t spend_bricks = 0;
        for (const TileXY& t : rev) {
            if (tile_is_road(isl, tc.types, t.x, t.y)) {
                continue;
            }
            if (!pl.free_build) {
                if (pl.money < spend_gold + static_cast<std::int64_t>(rbt->cost_gold) + 200) {
                    break;
                }
                if (tile_bricks > 0u && have_bricks < spend_bricks + tile_bricks + 8u) {
                    break;
                }
            }
            to_build.push_back(t);
            spend_gold += static_cast<std::int64_t>(rbt->cost_gold);
            spend_bricks += tile_bricks;
            if (to_build.size() >= 8u) {
                break;
            }
        }
        // Shrink prefix until 100% validated against shape_road_placements + placement_rule + veto!
        while (!to_build.empty() && !validate_road_batch(isl, city, tc, sw, to_build, road_tid)) {
            to_build.pop_back();
        }
        if (to_build.empty()) {
            continue;
        }
        BuildCmd bc;
        bc.city = cc.ref;
        for (const TileXY& t : to_build) {
            bc.placements.push_back(PlacementWire{TypeId{road_tid}, t.x, t.y, 0u});
        }
        const auto first = to_build.front();
        out.push_back(Command{pl.index, std::move(bc)});
        emit_trace(trace, tc.tick, pl.index, cc.ref, "build_road", road_tid, first.x, first.y,
                   "bfs_connect");
        return true;
    }
    return false;
}

namespace {

// Each planted cell may appear in several farm scans. Assign its planning credit
// to the nearest eligible farm, breaking distance ties by location, independent
// of the building list order. Actual worker movement and claims remain unchanged.
struct FarmPlot {
    TileXY centre;
    SearchArea area;

    FarmPlot(const Building& b, const BuildingType& bt)
        : centre{b.x + 1, b.y + 1}, area(search_area(b, bt)) {}

    [[nodiscard]] bool covers(TileXY tile, std::int32_t rad) const {
        return std::abs(tile.x - centre.x) <= rad && std::abs(tile.y - centre.y) <= rad &&
               (area.radius == 0u || area.contains(tile.x, tile.y));
    }

    [[nodiscard]] auto rank(TileXY tile) const {
        const auto dx = tile.x - centre.x;
        const auto dy = tile.y - centre.y;
        return std::tuple{dx * dx + dy * dy, centre.y, centre.x};
    }
};

} // namespace

/// Plant missing crop and forest tiles in small batches.
bool try_plant_farm_crops(const CityCensus& cc, const TickContext& tc, const SerialWorld& sw,
                          const Player& pl, std::vector<Command>& out, AiTraceSink* trace) {
    if (!tc.rules.forestry_claim_hygiene) {
        return false;
    }
    // The young crop of every farm kind in the city (ripe = young + 1).
    std::vector<std::uint32_t> city_crops;
    for (const Building* farm : cc.farms_needing_crops) {
        const std::uint32_t c = resolve_ai_crop_tile(*cc.island, tc.types, farm->type.v);
        if (c != 0u && std::find(city_crops.begin(), city_crops.end(), c) == city_crops.end()) {
            city_crops.push_back(c);
        }
    }
    for (const Building* farm : cc.farms_needing_crops) {
        const std::uint32_t crop_tid = resolve_ai_crop_tile(*cc.island, tc.types, farm->type.v);
        if (crop_tid == 0u) {
            continue;
        }
        const BuildingType* fbt = tc.types.find(farm->type);
        const BuildingType* cbt = tc.types.find(TypeId{crop_tid});
        if (fbt == nullptr || cbt == nullptr) {
            continue;
        }
        if (!can_ai_build_type(tc, sw, pl, *cbt)) {
            continue;
        }
        // Check fertility for climate-restricted plantations (Forester & Small Farm work anywhere)
        if (farm->type.v != kTypeForester && farm->type.v != kTypeSmallFarm &&
            !fbt->input_goods.empty() && !island_has_crop(*cc.island, tc.types, fbt->input_goods[0])) {
            continue;
        }
        if (!can_afford_type(pl, *cc.city, *cbt, 200)) {
            continue;
        }
        const std::int32_t rad =
            std::clamp<std::int32_t>(static_cast<std::int32_t>(fbt->action_radius), 3, 5);
        const std::int32_t fx = farm->x + 1;
        const std::int32_t fy = farm->y + 1;
        std::optional<FarmPlot> plot;
        std::vector<FarmPlot> neighbours;
        if (tc.ai_improved && farm->type.v != kTypeForester) {
            plot.emplace(*farm, *fbt);
            for (const Building* other : cc.farms_needing_crops) {
                if (other != farm && other->type == farm->type &&
                    std::abs(other->x - farm->x) <= rad + rad &&
                    std::abs(other->y - farm->y) <= rad + rad) {
                    neighbours.emplace_back(*other, *fbt);
                }
            }
        }
        const auto in_plot = [&](TileXY tile) {
            if (!plot) {
                return true;
            }
            return plot->covers(tile, rad) &&
                   std::none_of(neighbours.begin(), neighbours.end(), [&](const FarmPlot& other) {
                       return other.covers(tile, rad) && other.rank(tile) < plot->rank(tile);
                   });
        };

        // Count existing growing or mature crop tiles around this farm
        std::uint32_t have_crops = 0;
        for (std::int32_t dy = -rad; dy <= rad; ++dy) {
            for (std::int32_t dx = -rad; dx <= rad; ++dx) {
                const Slot idx = cc.island->tile_index(fx + dx, fy + dy);
                if (idx == kNoSlot) {
                    continue;
                }
                const std::uint32_t obj = cc.island->tiles.object(idx);
                if ((obj == crop_tid || obj == crop_tid + 1u) && in_plot({fx + dx, fy + dy})) {
                    ++have_crops;
                } else if (farm->type.v == kTypeForester && obj != 0u) {
                    if (const BuildingType* obt = tc.types.find(TypeId{obj});
                        obt != nullptr && !obt->output_goods.empty() &&
                        obt->output_goods[0] == kCropTrees) {
                        ++have_crops;
                    }
                }
            }
        }
        const std::uint32_t target_crops =
            (farm->type.v == kTypeForester) ? 10u : ((farm->type.v == kTypeSmallFarm) ? 8u : 12u);
        if (have_crops >= target_crops) {
            continue;
        }
        BuildCmd bc;
        bc.city = cc.ref;
        std::int64_t spend = 0;
        const auto limit = plot ? std::min(kPlantBatch, target_crops - have_crops) : kPlantBatch;
        for (std::int32_t r = 2; r <= rad && bc.placements.size() < limit; ++r) {
            for (std::int32_t dy = -r; dy <= r && bc.placements.size() < limit; ++dy) {
                for (std::int32_t dx = -r; dx <= r && bc.placements.size() < limit; ++dx) {
                    if (std::abs(dx) != r && std::abs(dy) != r) {
                        continue;
                    }
                    const std::int32_t wx = fx + dx;
                    const std::int32_t wy = fy + dy;
                    if (!in_plot({wx, wy})) {
                        continue;
                    }
                    if (tc.ai_improved && farm->type.v == kTypeForester) {
                        if ((cc.town_plan.valid() &&
                             cc.town_plan.overlaps_plaza(wx, wy, 1u, 1u, 1)) ||
                            !far_enough_from_houses(cc, wx, wy, 1u, 1u,
                                                    kAiForesterSaplingHouseClearance)) {
                            continue; // never plant pine trees inside the plaza or town blocks
                        }
                        const bool near_grazer = std::any_of(
                            cc.prod_buildings.begin(), cc.prod_buildings.end(),
                            [&](const Building* pb) {
                                return (pb->type.v == kTypeSheepFarm ||
                                        pb->type.v == kTypeCattleFarm ||
                                        pb->type.v == kTypeSmallFarm) &&
                                       std::max(std::abs(wx - (pb->x + 1)),
                                                std::abs(wy - (pb->y + 1))) <=
                                           kAiForesterSaplingGrazerClearance;
                            });
                        if (near_grazer) {
                            continue; // never replant pine trees over grazing pastures
                        }
                    }
                    if (tile_is_road(*cc.island, tc.types, wx, wy)) {
                        continue;
                    }
                    const Slot idx = cc.island->tile_index(wx, wy);
                    if (idx == kNoSlot) {
                        continue;
                    }
                    const std::uint32_t cur_obj = cc.island->tiles.object(idx);
                    if (cur_obj == crop_tid || cur_obj == crop_tid + 1u) {
                        continue;
                    }
                    // Another farm's field is not free ground: two neighbouring farms that plant
                    // over each other's crops replant every pass all game (seed 102 p4: 745 times).
                    if (std::any_of(city_crops.begin(), city_crops.end(), [&](std::uint32_t c) {
                            return cur_obj == c || cur_obj == c + 1u;
                        })) {
                        continue;
                    }
                    if (!pl.free_build &&
                        pl.money < spend + static_cast<std::int64_t>(cbt->cost_gold) + 200) {
                        break;
                    }
                    if (cbt != nullptr && site::crop_dry(*cc.island, tc.types, wx, wy, *cbt)) {
                        continue;
                    }
                    // Keep AI saplings/crops off steep riverbanks dipping into river channels.
                    if (const auto vg = VertexGrid::of(*cc.island); vg.ok()) {
                        const auto a = vg.at(wx, wy);
                        const auto b = vg.at(wx + 1, wy);
                        const auto c = vg.at(wx, wy + 1);
                        const auto d = vg.at(wx + 1, wy + 1);
                        if (a && b && c && d) {
                            const std::uint8_t lo = std::min({*a, *b, *c, *d});
                            const std::uint8_t hi = std::max({*a, *b, *c, *d});
                            if (lo < 32u || static_cast<unsigned>(hi - lo) > 16u) {
                                continue;
                            }
                        }
                    }
                    if (site_valid_for_build(*cc.island, *cc.city, tc, *cbt, wx, wy, 0)) {
                        bc.placements.push_back(PlacementWire{TypeId{crop_tid}, wx, wy, 0});
                        spend += static_cast<std::int64_t>(cbt->cost_gold);
                    }
                }
            }
        }
        if (!bc.placements.empty()) {
            const auto first = bc.placements.front();
            out.push_back(Command{pl.index, std::move(bc)});
            emit_trace(trace, tc.tick, pl.index, cc.ref, "plant_crop", crop_tid, first.x, first.y,
                       "farm_field");
            return true;
        }
    }
    return false;
}

/// Attempts to place one building of `tid` near `target` in `zone`, respecting eligibility,
/// affordability, and exact `placement_rule`. Returns true if a BuildCmd was emitted.
bool try_build_one(const CityCensus& cc, const TickContext& tc, const SerialWorld& sw,
                   const Player& pl, std::uint32_t tid, TileXY target, PlaceZone zone,
                   std::int64_t gold_reserve, std::uint32_t wood_res_t, std::uint32_t tools_res_t,
                   const char* reason, std::vector<Command>& out, AiTraceSink* trace,
                   const UncoveredResult* district, std::uint32_t min_covered) {
    const BuildingType* bt = tc.types.find(TypeId{tid});
    if (bt == nullptr) {
        return false;
    }
    if (!can_ai_build_type(tc, sw, pl, *bt)) {
        return false;
    }
    const std::string_view tag = reason != nullptr ? std::string_view{reason} : std::string_view{};
    const bool vital_local_chain =
        tag == "p2_first_forester" ||
        (tag == "p6i_chain" &&
         (bt->cls == RuntimeClass::Mine || bt->cls == RuntimeClass::Quarry ||
          bt->id.v == kTypeStonemason || works_a_quarry(tc.types, *bt) ||
          bt->id.v == kTypeSaltWorks ||
          (!bt->output_goods.empty() &&
           cc.stock_tons(bt->output_goods[0]) < kAiStarvationBypassTons)));
    // Improved mode: what plans under way reserved is not for this building (AI-FIN-2), except
    // vital home-island chains (Forester, Quarry, Stonemason, Salt Mine/Works, starving goods)
    // so an unloaded colony reservation never deadlocks local ascent materials.
    if (cc.memory != nullptr) {
        gold_reserve += cc.memory->reserved_gold();
        if (!vital_local_chain) {
            wood_res_t += cc.memory->reserved_wood(cc.ref);
            tools_res_t += cc.memory->reserved_tools(cc.ref);
        }
    }
    if (!can_afford_type(pl, *cc.city, *bt, gold_reserve, wood_res_t, tools_res_t)) {
        return false;
    }
    if (cc.memory != nullptr && cc.memory->locked(cc, reason, tid, tc.tick)) {
        return false;
    }
    if (cc.memory != nullptr && cc.memory->held_type(cc, kAiHoldDebtDemolish, tid, tc.tick) &&
        (bt->output_goods.empty() ||
         cc.stock_tons(bt->output_goods[0]) >= kAiStarvationBypassTons)) {
        return false;
    }
    // Improved mode: cashflow runway gate (Phase A.5). Houses, markets, stalls, and builds on the
    // ascent path (first-stage survival, tier services, and demand chains) proceed when affordable;
    // military, optional safety/luxury, shipyards, and extra expansion must pass the 30-min runway.
    const auto is_staple_good = [](GoodsId g) {
        return g == kGoodsFood || g == kGoodsCloth || g == kGoodsWood || g == kGoodsWool ||
               g == kGoodsGrain || g == kGoodsFlour || g == kGoodsMeat || g == kGoodsHides ||
               g == kGoodsLeather || g == kGoodsAlcohol || g == kGoodsSalt;
    };
    const bool primary_staple =
        (!bt->output_goods.empty() && is_staple_good(bt->output_goods[0])) ||
        (bt->id.v == kTypeSmallFarm && cc.stock_tons(kGoodsFood) < kAiFoodEmergencyTons);
    const bool staple_stocked =
        !bt->output_goods.empty() &&
        cc.stock_tons(bt->output_goods[0]) >= kAiChainStapleFreeStockTons;
    const bool bleeding_budget =
        cc.memory != nullptr && cc.memory->budget().net_per_minute < 0;
    const bool cash_tight = bleeding_budget && pl.money < kAiChainLuxuryFreeGold;
    const bool austerity_tight =
        ai_debt_step(pl.money) != AiDebtStep::None ||
        (bleeding_budget && pl.money < kAiAusterityWeighGold);
    const auto upkeep = bt->running_cost.size() == kRunningCostValues
                            ? static_cast<std::int64_t>(bt->running_cost[kRunningCostWorking])
                            : std::int64_t{0};
    const bool first_ascent_producer =
        !austerity_tight && !bt->output_goods.empty() &&
        pl.money >= kAiAusterityWeighGold + static_cast<std::int64_t>(bt->cost_gold) &&
        city_supply(cc, tc, bt->output_goods[0]).buildings == 0u;
    const bool chain_essential =
        tag == "p6i_chain" &&
        (cc.prod_buildings.size() < kAiStarterProdCount ||
         (!cash_tight && pl.money >= kAiChainLuxuryFreeGold) || first_ascent_producer ||
         (primary_staple &&
          ((pl.money >= kAiChainFreeSpendGold && (!bleeding_budget || !staple_stocked)) ||
           (!bt->output_goods.empty() &&
            cc.stock_tons(bt->output_goods[0]) < kAiStarvationBypassTons))));
    const bool first_monument_ok =
        !austerity_tight &&
        pl.money >= kAiAusterityWeighGold + static_cast<std::int64_t>(bt->cost_gold) &&
        std::none_of(cc.service_buildings.begin(), cc.service_buildings.end(),
                     [&](const Building* b) { return b->type.v == tid; });
    const bool expensive_monument =
        static_cast<std::int64_t>(bt->cost_gold) >= kAiMonumentGoldThreshold ||
        upkeep >= kAiMonumentHighUpkeep;
    const bool ascent_essential =
        bt->cls == RuntimeClass::House ||
        ((bt->cls == RuntimeClass::Market || bt->cls == RuntimeClass::MarketCombi) &&
         (!cash_tight || cc.markets.size() <= 1u)) ||
        bt->cls == RuntimeClass::MarketStall || is_kontor_type(tid) ||
        (tag == "p6i_service" && (!cash_tight || !expensive_monument || first_monument_ok)) ||
        chain_essential ||
        (!austerity_tight &&
         (tag == "p6i_colony_chain" || tag == "p6i_colony_wood" || tag == "p6i_colony_market")) ||
        tag == "p5_aristocrat_house" ||
        (tag == "p7_shipyard" && cc.shipyards == 0u && !austerity_tight) ||
        tag == "p2_first_forester" || tag == "p2_first_hunter" || tag == "p2_first_fisher" ||
        tag == "p3_first_market" || tag == "p5_house" ||
        (tag == "p5_market_for_houses" && !cash_tight);
    const bool expensive =
        !ascent_essential &&
        (upkeep > 0 || static_cast<std::int64_t>(bt->cost_gold) >= kAiExpensiveBuildingGold);
    if (expensive && cc.memory != nullptr &&
        !cc.memory->fits(static_cast<std::int64_t>(bt->cost_gold), upkeep)) {
        emit_trace(trace, tc.tick, pl.index, cc.ref, "over_budget", tid, 0, 0, reason);
        return false;
    }
    const auto pw = find_best_placement(cc, tc, *bt, target, zone, pl.index,
                                       tc.ai_improved ? district : nullptr, min_covered);
    if (!pw.has_value()) {
        if (cc.memory != nullptr) {
            cc.memory->no_site(cc, reason, tid, tc.tick);
        }
        return false;
    }
    BuildCmd bc;
    bc.city = cc.ref;
    bc.placements.push_back(*pw);
    out.push_back(Command{pl.index, std::move(bc)});
    emit_trace(trace, tc.tick, pl.index, cc.ref, "build", tid, pw->x, pw->y, reason);
    if (cc.memory != nullptr) {
        cc.memory->placed(cc, reason, tid, pw->x, pw->y, tc.tick);
        if (expensive) {
            cc.memory->spend(static_cast<std::int64_t>(bt->cost_gold));
        }
    }
    return true;
}

} // namespace anno::sim::ai_detail

namespace anno::sim {

AiTownPlan ai_compute_town_plan(const Island& isl, const TypeRegistry& types, TileXY anchor,
                                std::optional<std::uint32_t> city_owner,
                                std::uint32_t neutral_owner) {
    using namespace ai_detail;
    AiTownPlan plan;
    plan.civic_center = anchor;
    const auto vg = VertexGrid::of(isl);
    const TileRect r = isl.rect();
    if (!vg.ok() || r.w == 0u || r.h == 0u) {
        return plan;
    }

    // Derive compact 3-strip plaza dimensions directly from loaded TypeRegistry footprints:
    // North (8 tall): University (8x8) + Church (6x7); Core (4 tall, centered on civic_center):
    // Market, Chapel, Tavern, School, Stands; South (6 tall): Theatre (7x6) + Bathhouse (5x6) +
    // Library (5x6).
    std::uint32_t north_h = 0u, north_w = 0u;
    std::uint32_t core_h = 0u, south_h = 0u, south_w = 0u;
    std::uint32_t total_area = kAiPlazaStandCount;
    const auto north_ids = std::to_array<std::uint32_t>({kTypeUniversity, kTypeChurch});
    const auto core_ids = std::to_array<std::uint32_t>({kTypeMarket, kTypeChapel, kTypeTavern,
                                                        kTypeSchool, kTypeDoctor, kTypeFireBrigade,
                                                        kTypeCourthouse, kTypePavilion});
    const auto south_ids =
        std::to_array<std::uint32_t>({kTypeTheater, kTypeBathhouse, kTypeLibrary});
    for (const std::uint32_t id : north_ids) {
        if (const BuildingType* bt = types.find(TypeId{id}); bt != nullptr) {
            north_h = std::max(north_h, std::max(bt->width, bt->height));
            north_w += bt->width + 1u;
            total_area += bt->width * bt->height;
        }
    }
    for (const std::uint32_t id : core_ids) {
        if (const BuildingType* bt = types.find(TypeId{id}); bt != nullptr) {
            core_h = std::max(core_h, std::min(bt->width, bt->height));
            if (bt->width == bt->height) {
                core_h = std::max(core_h, bt->height);
            }
            total_area += bt->width * bt->height;
        }
    }
    for (const std::uint32_t id : south_ids) {
        if (const BuildingType* bt = types.find(TypeId{id}); bt != nullptr) {
            south_h = std::max(south_h, bt->height);
            south_w += bt->width + 1u;
            total_area += bt->width * bt->height;
        }
    }
    if (north_h == 0u || core_h == 0u || south_h == 0u) {
        return plan;
    }
    const std::uint32_t plaza_h = north_h + core_h + south_h + kAiPlazaAvenueCount;
    const std::uint32_t area_w = static_cast<std::uint32_t>(
        (total_area * kAiPlazaAreaMarginPercent / kAiPercent + plaza_h - 1u) / plaza_h);
    const std::uint32_t plaza_w = std::max({north_w, south_w, area_w});

    // 2D prefix sum of immutable flat terrain inside a bounded window around `anchor`.
    const std::int32_t win_rad = kAiCivicWindowRadius + kAiCivicTownHalf;
    const std::int32_t wx0 = std::max(r.x0, anchor.x - win_rad);
    const std::int32_t wy0 = std::max(r.y0, anchor.y - win_rad);
    const std::int32_t wx1 = std::min(r.x0 + static_cast<std::int32_t>(r.w), anchor.x + win_rad + 1);
    const std::int32_t wy1 = std::min(r.y0 + static_cast<std::int32_t>(r.h), anchor.y + win_rad + 1);
    if (wx1 <= wx0 || wy1 <= wy0) {
        return plan;
    }
    const std::int32_t bw = wx1 - wx0;
    const std::int32_t bh = wy1 - wy0;
    const std::size_t stride = static_cast<std::size_t>(bw) + 1u;
    std::vector<std::int32_t> pref(stride * (static_cast<std::size_t>(bh) + 1u), 0);
    auto flat_terrain = [&](std::int32_t wx, std::int32_t wy) -> bool {
        if (city_owner) {
            const Slot oidx = isl.tile_index(wx, wy);
            if (oidx != kNoSlot) {
                const std::uint32_t o = isl.tiles.owner(oidx);
                if (o != neutral_owner && o != *city_owner) {
                    return false;
                }
            }
        }
        const auto h00 = vg.at(wx, wy);
        const auto h10 = vg.at(wx + 1, wy);
        const auto h01 = vg.at(wx, wy + 1);
        const auto h11 = vg.at(wx + 1, wy + 1);
        return h00 && h10 && h01 && h11 && *h00 >= kAiTerrainFlatMinHeight && *h00 == *h10 &&
               *h00 == *h01 && *h00 == *h11;
    };
    for (std::int32_t ly = 0; ly < bh; ++ly) {
        std::int32_t row_sum = 0;
        for (std::int32_t lx = 0; lx < bw; ++lx) {
            row_sum += flat_terrain(wx0 + lx, wy0 + ly) ? 1 : 0;
            const std::size_t cur = static_cast<std::size_t>(ly + 1) * stride +
                                    static_cast<std::size_t>(lx + 1);
            const std::size_t up = static_cast<std::size_t>(ly) * stride +
                                   static_cast<std::size_t>(lx + 1);
            pref[cur] = pref[up] + row_sum;
        }
    }
    auto box_flat = [&](std::int32_t x0, std::int32_t y0, std::int32_t w,
                        std::int32_t h) -> std::int32_t {
        const std::int32_t ax0 = std::clamp(x0 - wx0, 0, bw);
        const std::int32_t ay0 = std::clamp(y0 - wy0, 0, bh);
        const std::int32_t ax1 = std::clamp(x0 + w - wx0, 0, bw);
        const std::int32_t ay1 = std::clamp(y0 + h - wy0, 0, bh);
        if (ax1 <= ax0 || ay1 <= ay0) {
            return 0;
        }
        return pref[static_cast<std::size_t>(ay1) * stride + static_cast<std::size_t>(ax1)] -
               pref[static_cast<std::size_t>(ay0) * stride + static_cast<std::size_t>(ax1)] -
               pref[static_cast<std::size_t>(ay1) * stride + static_cast<std::size_t>(ax0)] +
               pref[static_cast<std::size_t>(ay0) * stride + static_cast<std::size_t>(ax0)];
    };

    const auto pw = static_cast<std::int32_t>(plaza_w);
    const auto ph = static_cast<std::int32_t>(plaza_h);
    const std::int32_t half_pw = pw / static_cast<std::int32_t>(kAiHouseHalfOffset);
    const std::int32_t half_ph = ph / static_cast<std::int32_t>(kAiHouseHalfOffset);
    const std::int32_t town_side = kAiCivicTownHalf * static_cast<std::int32_t>(kAiHouseHalfOffset);

    std::int64_t best_score = std::numeric_limits<std::int64_t>::min();
    TileXY best_center = anchor;
    bool found = false;
    for (std::int32_t dy = -kAiCivicMaxDist; dy <= kAiCivicMaxDist; dy += kAiCivicScanStride) {
        const std::int32_t cy = anchor.y + dy;
        if (cy < wy0 || cy >= wy1) {
            continue;
        }
        for (std::int32_t dx = -kAiCivicMaxDist; dx <= kAiCivicMaxDist; dx += kAiCivicScanStride) {
            const std::int32_t cx = anchor.x + dx;
            if (cx < wx0 || cx >= wx1 || !flat_terrain(cx, cy)) {
                continue;
            }
            const std::int64_t pflat = box_flat(cx - half_pw, cy - half_ph, pw, ph);
            const std::int64_t nflat =
                box_flat(cx - half_pw, cy - half_ph, pw, static_cast<std::int32_t>(north_h));
            const std::int64_t north_bonus =
                (nflat == static_cast<std::int64_t>(pw) * static_cast<std::int64_t>(north_h))
                    ? kAiCivicFlatNorthBonus
                    : 0;
            const std::int64_t tflat =
                box_flat(cx - kAiCivicTownHalf, cy - kAiCivicTownHalf, town_side, town_side);
            const std::int64_t dist = std::max(std::abs(dx), std::abs(dy));
            const std::int64_t sep_bonus =
                dist >= kAiCivicMinHarbourDist ? kAiCivicHarbourSepBonus : 0;
            const std::int64_t sc = pflat * kAiCivicPlazaWeight + north_bonus + tflat + sep_bonus -
                                    dist * kAiCivicDistPenalty;
            if (!found || sc > best_score) {
                found = true;
                best_score = sc;
                best_center = TileXY{cx, cy};
            }
        }
    }
    if (!found) {
        return plan;
    }
    plan.civic_center = best_center;
    plan.plaza = TileRect{best_center.x - half_pw, best_center.y - half_ph, plaza_w, plaza_h};
    plan.north_y0 = plan.plaza.y0;
    plan.north_y1 = plan.north_y0 + static_cast<std::int32_t>(north_h) - 1;
    // 1-tile central avenue at north_y1 + 1.
    plan.core_y0 = plan.north_y1 + static_cast<std::int32_t>(kAiHouseHalfOffset);
    plan.core_y1 = plan.core_y0 + static_cast<std::int32_t>(core_h) - 1;
    // 1-tile south avenue at core_y1 + 1.
    plan.south_y0 = plan.core_y1 + static_cast<std::int32_t>(kAiHouseHalfOffset);
    plan.south_y1 = plan.south_y0 + static_cast<std::int32_t>(south_h) - 1;
    return plan;
}

AiHouseDoorCoverage ai_house_chain_door_coverage(const TypeRegistry& types, const SimConfig& cfg,
                                                 TypeId base_house, std::uint8_t rotation,
                                                 bool face_south, bool face_east) {
    using namespace ai_detail;
    AiHouseDoorCoverage out;
    visit_house_doors(types, cfg, base_house, rotation,
                      [&](const BuildingType& variant, const std::vector<TileXY>& doors) {
        ++out.total;
        const auto [fw, fh] = footprint(variant, rotation);
        const std::int32_t target_y = face_south ? static_cast<std::int32_t>(fh) : -1;
        const std::int32_t target_x = face_east ? static_cast<std::int32_t>(fw) : -1;
        if (std::any_of(doors.begin(), doors.end(), [&](const TileXY& d) {
                return d.y == target_y || d.x == target_x;
            })) {
            ++out.covered;
        }
    });
    return out;
}

std::uint8_t ai_house_corner_rotation(const TypeRegistry& types, const SimConfig& cfg,
                                      TypeId base_house, bool face_south, bool face_east) {
    using namespace ai_detail;
    std::uint8_t best_rot = 0u;
    std::uint32_t best_cov = 0u;
    for (std::uint8_t rot = 0u; rot < kAiRotCount; ++rot) {
        const AiHouseDoorCoverage cov =
            ai_house_chain_door_coverage(types, cfg, base_house, rot, face_south, face_east);
        if (cov.covered > best_cov) {
            best_cov = cov.covered;
            best_rot = rot;
        }
    }
    return best_rot;
}

} // namespace anno::sim
