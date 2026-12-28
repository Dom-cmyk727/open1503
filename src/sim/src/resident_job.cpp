// The resident fetch job 0x35 (MAP-POP-LIVE-1 L2;
// 3). Integer only. The body draws nothing; the dispatch draws exactly once.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <variant>
#include <vector>

#include <anno/sim/driver.hpp>
#include <anno/sim/resident_job.hpp>
#include <anno/sim/transport.hpp>
#include <anno/sim/walk_search.hpp>

namespace anno::sim {

namespace {

/// The building's city (its BuildingKey), or nullopt.
std::optional<CityRef> city_of(const SerialWorld& world, BuildingId id) {
    const Island* is = world.island(island_of(id));
    if (is == nullptr) {
        return std::nullopt;
    }
    const auto it = is->cache.by_id.find(id);
    if (it == is->cache.by_id.end()) {
        return std::nullopt;
    }
    return it->second.city;
}

/// The cargo of the house's walkers other than `self` (the skip rule of the choice looks at every
/// walker of the house; the caller passes its own cargo separately).
std::vector<ResidentCargo> others_cargo(const SerialWorld& world, const House& house,
                                        FigureId self) {
    std::vector<ResidentCargo> out;
    for (const FigureId id : house.walkers) {
        if (!id.valid() || id == self) {
            continue;
        }
        const Figure* f = world.find_figure(id);
        if (f != nullptr && f->resident.has_value()) {
            out.insert(out.end(), f->resident->cargo.begin(), f->resident->cargo.end());
        }
    }
    return out;
}

SupplierOffer offer_of(const SupplierModel& m, const std::vector<std::uint32_t>& store,
                       ResidentFault& fault) {
    SupplierOffer o;
    for (int k = 0; k < 2; ++k) {
        o.goods[k] = m.out[k];
        if (m.out[k] == 0) {
            continue;
        }
        const AvailResult a = supplier_available(m, store, m.out[k]);
        if (a.fault != ResidentFault::None) {
            fault = a.fault;
        }
        o.avail[k] = a.amount;
        o.enabled[k] = supplier_enabled(m, m.out[k]);
    }
    return o;
}

/// P-1/P-3 (population-live.md section 19): a typed fault of a choice, bill or add is recorded in
/// the effect buffer (the world stops at the merge) and counted for the diagnostics; it is never a
/// silent skip.
void report_fault(const TickContext& ctx, Effects& fx, ResidentFault fault, BuildingId building,
                  const Figure* figure, GoodsId goods) {
    if (ctx.transport_stats != nullptr) {
        ++ctx.transport_stats->residents.faults;
    }
    FaultRecord rec;
    rec.resident = fault;
    rec.building = building;
    if (figure != nullptr) {
        rec.figure = figure->id;
    }
    rec.goods = goods;
    fx.faults.push_back(rec);
}

} // namespace

bool resident_runs_job(std::uint32_t job) {
    return job == kJobResident;
}

std::uint32_t resident_stand_mask(const ListLayout& layout) {
    std::uint32_t mask = 0;
    for (const ListId id : {layout.roles.stall_list, layout.roles.public_list}) {
        if (id < layout.lists.size()) {
            mask |= layout.lists[id].lookup_mask;
        }
    }
    return mask;
}

std::optional<HouseFacts> house_facts_of(const SimConfig& cfg, const TypeRegistry& types,
                                         const BuildingType& type, const House& house) {
    const auto group = house_group(cfg, type.prodtype);
    const auto groups = types.house_groups();
    const auto derived = types.derived_groups();
    if (!group || *group >= groups.size() || *group >= derived.size()) {
        return std::nullopt;
    }
    HouseFacts f;
    f.needs = groups[*group].needs;
    f.lookup = derived[*group].lookup;
    f.goods = types.goods_table();
    f.e = house.e;
    f.residents_64 = house.residents_64;
    f.stock = house.stock;
    return f;
}

SupplierModel supplier_model_of(const BuildingType& type, const Building* building = nullptr) {
    SupplierModel m;
    m.cls = type.cls;
    // The Inn offers its tavern stock (D +0xa4 = returns the u16 +0x18).
    if (const auto* inn = building != nullptr ? std::get_if<Inn>(&building->payload) : nullptr) {
        m.tavern_stock = inn->tavern;
    }
    for (std::size_t k = 0; k < 2; ++k) {
        m.out[k] = k < type.output_goods.size() ? type.output_goods[k] : GoodsId{0};
    }
    m.inn_input = type.input_goods.empty() ? GoodsId{0} : type.input_goods[0];
    return m;
}

std::uint32_t resident_walkers_used(const House& house) {
    return static_cast<std::uint32_t>(std::count_if(house.walkers.begin(), house.walkers.end(),
                                                    [](FigureId id) { return id.valid(); }));
}

ResidentDispatch resident_dispatch(DrawSource& draw, const Island& island, const City& city,
                                   const Building& house, const BuildingType& type,
                                   const TypeRegistry& types, std::int64_t lowest,
                                   std::uint32_t walkers_used) {
    ResidentDispatch d;
    const HouseWalkerFacts facts = house_walker_facts(type);
    // A group 0 without figure types never spawns (10a, P): it takes the path of a full house.
    d.condition =
        lowest < kWalkerSpawnBelow && walkers_used < facts.walker_max && facts.variants > 0;
    if (!d.condition) {
        return d;
    }
    // : the draw happens before the send and whatever the send does.
    d.draw = draw.next(DrawSite::HouseWalkerTarget);
    d.drew = true;
    // k = ((r & 1) + y + x + serial) mod variants, unsigned; x, y, serial are the u16 fields.
    const std::uint32_t sum = (d.draw & 1U) + (static_cast<std::uint32_t>(house.y) & 0xffffU) +
                              (static_cast<std::uint32_t>(house.x) & 0xffffU) +
                              (serial_of(house.id) & 0xffffU);
    d.variant = sum % facts.variants;
    const std::uint32_t kind =
        d.variant < facts.figure_ids.size() ? facts.figure_ids[d.variant] : 0;
    if (kind == 0 || types.find_figure_type(kind) == nullptr) {
        d.refusal = ResidentRefusal::NoFigureType;
        return d;
    }
    if (type.entrances.empty()) {
        d.refusal = ResidentRefusal::NoEntrance; // flag bits 4/5 read as clear (not modelled)
        return d;
    }
    const House* h = std::get_if<House>(&house.payload);
    std::uint32_t slot = 0;
    while (h != nullptr && slot < h->walkers.size() && h->walkers[slot].valid()) {
        ++slot;
    }
    if (h == nullptr || slot >= h->walkers.size()) {
        d.refusal = ResidentRefusal::NoFreeSlot;
        return d;
    }
    SpawnRequest s;
    s.home = house.id;
    s.city = CityRef{island.index, city.number};
    s.home_counter = slot;
    s.job = kJobResident;
    s.figure_kind = kind;
    s.owner = city.owner;
    s.pos = spawn_position(house, type);
    s.resident = true;
    d.spawn = s;
    return d;
}

std::optional<StandChoice> choose_stand(const SerialWorld& world, const TickContext& ctx,
                                        const Figure* walker, const Building& home,
                                        const BuildingType& home_type, CityRef city,
                                        std::uint32_t layer) {
    const Island* island = world.island(city.island);
    const City* c = world.city(city);
    const House* house = std::get_if<House>(&home.payload);
    if (island == nullptr || c == nullptr || house == nullptr) {
        return std::nullopt;
    }
    const std::optional<HouseFacts> facts = house_facts_of(ctx.cfg, ctx.types, home_type, *house);
    if (!facts) {
        return std::nullopt;
    }
    HouseWork* work =
        ctx.transport_stats != nullptr ? &ctx.transport_stats->population.houses[home.id] : nullptr;
    if (work != nullptr) {
        ++work->searches;
    }
    const SearchArea area = search_area(home, home_type, ctx.rules.forestry_claim_hygiene);
    // Candidates: the city's buildings of the stand lists in the house's square whose choice is at
    // least the gate (D: choice >= 12), scored once.
    struct Candidate {
        const Building* b;
        std::int64_t score;
        GoodsId goods;
        bool scored = false;
    };
    std::vector<Candidate> candidates;
    std::vector<BuildingId> ids;
    world.rect_query(city, area.square(), resident_stand_mask(world.layout()), ids);
    if (work != nullptr) {
        ++work->rect_queries;
        work->rect_hits += ids.size();
    }
    const std::vector<ResidentCargo> others = walker != nullptr
                                                  ? others_cargo(world, *house, walker->id)
                                                  : others_cargo(world, *house, FigureId{});
    const std::span<const ResidentCargo> own =
        walker != nullptr && walker->resident.has_value()
            ? std::span<const ResidentCargo>(walker->resident->cargo)
            : std::span<const ResidentCargo>();
    for (const BuildingId id : ids) {
        const Building* b = world.find_building(id);
        const BuildingType* t = b != nullptr ? ctx.types.find(b->type) : nullptr;
        if (t == nullptr || b->id == home.id) {
            continue;
        }
        const SupplierModel m = supplier_model_of(*t, b);
        ResidentFault fault = ResidentFault::None;
        const SupplierOffer offer = offer_of(m, c->stock.stock, fault);
        if (fault != ResidentFault::None) {
            report_fault(ctx, world.fx, fault, b->id, walker, 0);
            continue;
        }
        const ChoiceResult r = house_choice(*facts, offer, own, others);
        if (work != nullptr) {
            ++work->candidates_scored;
        }
        if (r.fault != ResidentFault::None) {
            report_fault(ctx, world.fx, r.fault, b->id, walker, 0);
            continue;
        }
        if (r.score >= kPurchaseScoreGate) {
            candidates.push_back(Candidate{b, r.score, r.goods});
            if (work != nullptr) {
                ++work->candidates_accepted;
            }
        }
    }
    if (candidates.empty()) {
        return std::nullopt;
    }
    const auto& tables = ctx.types.walk_tables();
    if (!tables) {
        return std::nullopt;
    }
    const std::vector<WalkPoint> starts = entrance_walk_points(home, home_type);
    struct Goal {
        WalkPoint point;
        std::size_t candidate = 0;
    };
    std::vector<Goal> mapped;
    std::vector<WalkPoint> goals;
    for (std::size_t k = 0; k < candidates.size(); ++k) {
        const Building& cb = *candidates[k].b;
        const BuildingType* t = ctx.types.find(cb.type);
        const auto [fw, fh] = footprint(*t, cb.rotation);
        const auto pts = entrance_walk_points(cb, *t);
        bool added_in_fp = false;
        for (const WalkPoint& p : pts) {
            const bool in_fp = p.tile.x >= cb.x && p.tile.x < cb.x + static_cast<std::int32_t>(fw) &&
                               p.tile.y >= cb.y && p.tile.y < cb.y + static_cast<std::int32_t>(fh);
            if (ctx.rules.forestry_claim_hygiene && !in_fp) {
                continue; // Skip OOB entrances like School 1346's (4.5, 4.17) when valid ones exist
            }
            const auto dup = std::find_if(mapped.begin(), mapped.end(),
                                          [&](const Goal& g) { return g.point == p; });
            if (dup == mapped.end()) {
                mapped.push_back(Goal{p, k});
                goals.push_back(p);
            }
            added_in_fp = true;
        }
        if (!added_in_fp) {
            for (const WalkPoint& p : pts) {
                const auto dup = std::find_if(mapped.begin(), mapped.end(),
                                              [&](const Goal& g) { return g.point == p; });
                if (dup == mapped.end()) {
                    mapped.push_back(Goal{p, k});
                    goals.push_back(p);
                }
            }
        }
    }
    auto run_stand_search = [&](WalkCellMode wmode) -> std::optional<StandChoice> {
        for (Candidate& cand : candidates) {
            cand.scored = false;
        }
        WalkCells cells(*island, ctx.types, *tables, area.square(), 4, area, wmode);
        std::int64_t best_score = -1;
        std::optional<std::size_t> best;
        const SearchResult found =
            search(cells, *tables, layer, starts, goals, [&](const SearchVisit& v) {
                const auto goal = std::find_if(mapped.begin(), mapped.end(),
                                               [&](const Goal& g) { return g.point == v.point; });
                if (goal == mapped.end()) {
                    return SearchDecision{};
                }
                Candidate& cand = candidates[goal->candidate];
                const BuildingType* cbt = ctx.types.find(cand.b->type);
                const GoalAction act = (ctx.rules.forestry_claim_hygiene && cbt != nullptr &&
                                        cbt->cls == RuntimeClass::MarketStall)
                                           ? GoalAction::Skip
                                           : GoalAction::Expand;
                if (cand.scored) {
                    return SearchDecision{act, false}; // its further entrances score the same
                }
                cand.scored = true;
                // The STRICTLY highest score wins; the first discovery keeps a tie (not the nearest).
                if (cand.score > best_score) {
                    best_score = cand.score;
                    best = goal->candidate;
                    return SearchDecision{act, true};
                }
                return SearchDecision{act, false};
            });
        if (work != nullptr) {
            ++work->walk_searches;
            work->walk_expansions += found.popped;
        }
        if (!found.complete || !best || found.route.empty()) {
            return std::nullopt;
        }
        StandChoice choice;
        choice.building = candidates[*best].b->id;
        choice.goods = candidates[*best].goods;
        choice.score = candidates[*best].score;
        choice.path = found.route;
        if (found.selected) {
            choice.end_col = found.selected->point.col;
            choice.end_row = found.selected->point.row;
        }
        return choice;
    };
    if (!ctx.rules.forestry_claim_hygiene) {
        return run_stand_search(WalkCellMode::Land);
    }
    // Citizens walk naturally along yard seams between houses (matching original Anno 1503) while
    // MarketStall and enterable service buildings block through-transit in WalkCells::chunk().
    return run_stand_search(WalkCellMode::ResidentEnhanced);
}

namespace {

struct Body {
    const TickContext& ctx;
    SerialWorld& world;
    Figure& fig;
    ResidentState& r;
    const FigureType& ft;
    const Building* home;
    const BuildingType* home_type;
    std::optional<CityRef> city;
    ResidentStats* stats;
    bool delivered = false;

    void begin_walk(const std::vector<TileXY>& path, const WalkPoint& end) {
        start_walk(fig.pos, path, WalkRef{r.route, r.next, r.along}, &end);
        if (!ctx.rules.forestry_claim_hygiene || !home) {
            return;
        }
        // The shared walker targets tile centres. Keep its exact start and destination, skip own
        // home footprint tiles (hidden at doorway), and hug outer yard seams on fallback transit.
        if (const auto* island = world.island(island_of(home->id))) {
            for (std::size_t i = 1; i + 1 < path.size(); ++i) {
                if (home_type != nullptr &&
                    tile_in_footprint(*home, *home_type, path[i].x, path[i].y)) {
                    continue;
                }
                r.route[i] = resident_transit_point_dir(*island, ctx.types, path[i - 1], path[i],
                                                        path[i + 1]);
            }
        }
    }

    static std::uint8_t face_cardinal_dir16(std::int64_t dx, std::int64_t dy) {
        // Pure integer 16-direction compass: dir16 0=(-x,0), 4=(0,+y), 8=(+x,0), 12=(0,-y).
        const std::int64_t ax = dx < 0 ? -dx : dx;
        const std::int64_t ay = dy < 0 ? -dy : dy;
        if (ax == 0 && ay == 0) {
            return 0u;
        }
        if (ax >= ay * 2) {
            return dx < 0 ? 0u : 8u;
        }
        if (ay >= ax * 2) {
            return dy < 0 ? 12u : 4u;
        }
        if (dx < 0 && dy > 0) {
            return 2u;
        }
        if (dx > 0 && dy > 0) {
            return 6u;
        }
        if (dx > 0 && dy < 0) {
            return 10u;
        }
        return 14u;
    }

    void face_stall_counter() {
        if (!ctx.rules.forestry_claim_hygiene || !r.target.valid()) {
            return;
        }
        const Building* tb = world.find_building(r.target);
        const BuildingType* tbt = tb != nullptr ? ctx.types.find(tb->type) : nullptr;
        if (tbt == nullptr || tbt->cls != RuntimeClass::MarketStall) {
            return;
        }
        const auto [fw, fh] = footprint(*tbt, tb->rotation);
        const std::int64_t cx = static_cast<std::int64_t>(tb->x) * 256 +
                                static_cast<std::int64_t>(fw) * 128;
        const std::int64_t cy = static_cast<std::int64_t>(tb->y) * 256 +
                                static_cast<std::int64_t>(fh) * 128;
        fig.dir16 = face_cardinal_dir16(cx - fig.pos.x, cy - fig.pos.y);
    }

    void begin_stall_walk(const StandChoice& stand) {
        std::vector<TileXY> path = stand.path;
        const WalkPoint default_end{path.empty() ? TileXY{} : path.back(), stand.end_col,
                                    stand.end_row};
        if (!ctx.rules.forestry_claim_hygiene || path.size() < 2u || home == nullptr) {
            begin_walk(path, default_end);
            return;
        }
        const Building* tb = world.find_building(r.target);
        const BuildingType* tbt = tb != nullptr ? ctx.types.find(tb->type) : nullptr;
        const Island* isl = world.island(island_of(home->id));
        if (tb == nullptr || tbt == nullptr || isl == nullptr ||
            tbt->cls != RuntimeClass::MarketStall) {
            begin_walk(path, default_end);
            return;
        }
        // B10b: stop on the exterior sidewalk/plaza adjacent to the stall rather than inside its
        // footprint, spreading shoppers evenly across 3 counter-facing slots per adjacent tile.
        while (path.size() >= 2u && tile_in_footprint(*tb, *tbt, path.back().x, path.back().y)) {
            path.pop_back();
        }
        const TileXY ext = path.back();
        const auto [fw, fh] = footprint(*tbt, tb->rotation);
        const std::int32_t x0 = tb->x;
        const std::int32_t y0 = tb->y;
        const std::int32_t x1 = x0 + static_cast<std::int32_t>(fw);
        const std::int32_t y1 = y0 + static_cast<std::int32_t>(fh);

        auto tile_open_for_shopper = [&](TileXY t) -> bool {
            const Slot ti = isl->tile_index(t.x, t.y);
            if (ti == kNoSlot) {
                return false;
            }
            const auto wr = walk_record(*isl, ctx.types, t);
            if (wr.code == 4u || wr.code == 7u || wr.mask9 == 511u) {
                return false;
            }
            if (const auto* obt = ctx.types.find(TypeId{isl->tiles.object(ti)});
                obt != nullptr &&
                (obt->cls == RuntimeClass::MarketStall || obt->cls == RuntimeClass::House ||
                 obt->cls == RuntimeClass::Market || obt->cls == RuntimeClass::MarketCombi ||
                 is_enterable_service_building(obt->cls))) {
                return false;
            }
            return true;
        };

        struct SlotCand {
            TileXY tile;
            FixedPos pos;
        };
        std::vector<SlotCand> slots;
        auto push_side = [&](TileXY t, std::int32_t normal_dx, std::int32_t normal_dy) {
            if (!tile_open_for_shopper(t)) {
                return;
            }
            static constexpr std::array<std::int32_t, 3> kAlong = {52, 128, 204};
            for (const std::int32_t a : kAlong) {
                std::int32_t ox = a;
                std::int32_t oy = a;
                if (normal_dx != 0) {
                    ox = normal_dx > 0 ? 216 : 40;
                } else {
                    oy = normal_dy > 0 ? 216 : 40;
                }
                slots.push_back(SlotCand{t, FixedPos{t.x * 256 + ox, t.y * 256 + oy}});
            }
        };
        // Collect all walkable tiles along the approached counter face so the shopper walks
        // cleanly along the sidewalk without ever crossing through the stall.
        if (ext.y == y1 && ext.x >= x0 && ext.x < x1) {
            for (std::int32_t tx = x0; tx < x1; ++tx) {
                push_side(TileXY{tx, y1}, 0, -1);
            }
        } else if (ext.y == y0 - 1 && ext.x >= x0 && ext.x < x1) {
            for (std::int32_t tx = x0; tx < x1; ++tx) {
                push_side(TileXY{tx, y0 - 1}, 0, 1);
            }
        } else if (ext.x == x1 && ext.y >= y0 && ext.y < y1) {
            for (std::int32_t ty = y0; ty < y1; ++ty) {
                push_side(TileXY{x1, ty}, -1, 0);
            }
        } else if (ext.x == x0 - 1 && ext.y >= y0 && ext.y < y1) {
            for (std::int32_t ty = y0; ty < y1; ++ty) {
                push_side(TileXY{x0 - 1, ty}, 1, 0);
            }
        }
        if (slots.empty()) {
            begin_walk(path, WalkPoint{ext, 1u, 1u});
            return;
        }
        std::vector<std::uint32_t> occ(slots.size(), 0u);
        if (const auto tit = world.figures().by_resident_target.find(r.target);
            tit != world.figures().by_resident_target.end()) {
            for (const FigureId fid : tit->second) {
                if (fid == fig.id) {
                    continue;
                }
                const Figure* f = find_figure(world.figures(), fid);
                if (f == nullptr || !f->resident.has_value() || f->expiry_stamp.has_value() ||
                    f->resident->target != r.target) {
                    continue;
                }
                const FixedPos dest =
                    !f->resident->route.empty() ? f->resident->route.back() : f->pos;
                for (std::size_t si = 0; si < slots.size(); ++si) {
                    const std::int64_t dx = std::int64_t{dest.x} - slots[si].pos.x;
                    const std::int64_t dy = std::int64_t{dest.y} - slots[si].pos.y;
                    if (dx * dx + dy * dy <= 48LL * 48LL) {
                        ++occ[si];
                    }
                }
            }
        }
        const std::size_t start_off =
            static_cast<std::size_t>((fig.id.v ^ r.target.v) % slots.size());
        std::size_t best_si = start_off;
        for (std::size_t k = 1; k < slots.size(); ++k) {
            const std::size_t si = (start_off + k) % slots.size();
            if (occ[si] < occ[best_si]) {
                best_si = si;
            }
        }
        const SlotCand chosen = slots[best_si];
        if (chosen.tile != ext) {
            // Walk step-by-step along the sidewalk face from `ext` to `chosen.tile`.
            TileXY cur = ext;
            while (cur != chosen.tile) {
                if (cur.x < chosen.tile.x) {
                    ++cur.x;
                } else if (cur.x > chosen.tile.x) {
                    --cur.x;
                } else if (cur.y < chosen.tile.y) {
                    ++cur.y;
                } else {
                    --cur.y;
                }
                if (!tile_open_for_shopper(cur)) {
                    break;
                }
                path.push_back(cur);
            }
        }
        begin_walk(path, WalkPoint{path.back(), 1u, 1u});
        if (path.back() == chosen.tile && !r.route.empty()) {
            r.route.back() = chosen.pos;
        }
    }

    void reset_walk() {
        r.route.clear();
        r.next = 0;
        r.along = 0;
    }
    void finish() {
        r.wait = 0;
        r.target = BuildingId{};
        reset_walk();
        r.step = ResidentStep::Done;
    }
    /// Step C's start: inside the home's footprint no walk; else the walk home, or
    /// no path: the job ends (the cargo stays with the figure).
    void start_home() {
        r.wait = 0;
        r.target = BuildingId{};
        reset_walk();
        if (home == nullptr || home_type == nullptr) {
            if (stats != nullptr) {
                ++stats->home_gone;
            }
            finish();
            return;
        }
        r.step = ResidentStep::ToHome;
        if (tile_in_footprint(*home, *home_type, tile_of_q8(fig.pos.x), tile_of_q8(fig.pos.y))) {
            return;
        }
        // T3-Q2 (population-live.md 27): the carriers' walk home. A fresh forward search from the
        // sub-cell that holds the figure, goals = the home's entrance points, the first goal popped
        // wins, and the walk ends on the centre of that goal sub-cell.
        const Island* hi = world.island(island_of(home->id));
        WalkPoint end;
        const auto path =
            hi != nullptr ? path_home(*hi, ctx.types, *home, *home_type, fig.pos, ft.layer, &end,
                                      false, ctx.rules.forestry_claim_hygiene)
                          : std::nullopt;
        if (stats != nullptr) {
            ++stats->home_walks;
        }
        if (!path) {
            // The original: no route ends the job, the figure stands 7,500 ticks outside and is
            // removed, the house is not credited and the goods stay lost.
            if (stats != nullptr) {
                ++stats->no_path_home;
            }
            finish(); // no path home
            return;
        }
        if (stats != nullptr) {
            const std::vector<WalkPoint> entrances = entrance_walk_points(*home, *home_type);
            for (std::size_t i = 0; i < entrances.size(); ++i) {
                if (entrances[i] == end) {
                    ++stats->home_entrance[static_cast<std::uint32_t>(i)];
                    break;
                }
            }
        }
        begin_walk(*path, end);
    }

    /// Step B's arrival: the building of the stand lists on the walker's tile (none:
    /// nothing), then at most two purchases against the real supplier.
    void purchase() {
        if (stats != nullptr) {
            ++stats->arrivals;
        }
        const House* house = std::get_if<House>(&home->payload);
        // In enhanced mode, shoppers at open-air MarketStalls park on an adjacent exterior tile
        // which may belong to a neighbouring service building (e.g. Tavern beside Cloth Stand).
        // Resolve the chosen r.target first so adjacent buildings never hijack stall purchases.
        const Building* stand = nullptr;
        if (ctx.rules.forestry_claim_hygiene && city && r.target.valid()) {
            if (const Building* cand = world.find_building(r.target); cand != nullptr) {
                stand = world.building_at(*city, cand->x, cand->y,
                                          resident_stand_mask(world.layout()));
            }
        }
        if (stand == nullptr && city) {
            stand = world.building_at(*city, tile_of_q8(fig.pos.x), tile_of_q8(fig.pos.y),
                                      resident_stand_mask(world.layout()));
        }
        const BuildingType* st = stand != nullptr ? ctx.types.find(stand->type) : nullptr;
        const City* c = city ? world.city(*city) : nullptr;
        const std::optional<HouseFacts> facts =
            house != nullptr ? house_facts_of(ctx.cfg, ctx.types, *home_type, *house)
                             : std::nullopt;
        if (st == nullptr || c == nullptr || !facts) {
            if (stats != nullptr) {
                ++stats->arrivals_empty;
            }
            return;
        }
        SupplierModel model = supplier_model_of(*st, stand);
        const std::uint32_t tavern_before = model.tavern_stock;
        std::vector<std::uint32_t> store = c->stock.stock;
        std::vector<std::uint32_t> billed = c->billed;
        BillLedger ledger{store, billed, ctx.cfg.billed_goods_first, ctx.cfg.billed_goods_last};
        const std::vector<ResidentCargo> others = others_cargo(world, *house, fig.id);
        const std::vector<ResidentCargo> cargo_before = r.cargo;
        const BuyResult res = resident_buy(*facts, model, ledger, ft.capacity_88, others, r.cargo);
        if (stats != nullptr) {
            stats->purchases += res.purchases;
            // The per-goods ledger (L5): what each slot gained.
            for (std::size_t k = 0; k < r.cargo.size() && k < cargo_before.size(); ++k) {
                const ResidentCargo& a = r.cargo[k];
                const ResidentCargo& b0 = cargo_before[k];
                if (a.goods == 0) {
                    continue;
                }
                const std::uint32_t was = b0.goods == a.goods ? b0.amount_88 : 0U;
                if (a.amount_88 > was) {
                    stats->bought_by_goods[a.goods] += a.amount_88 - was;
                }
            }
        }
        if (res.fault != ResidentFault::None) {
            report_fault(ctx, world.fx, res.fault, stand->id, &fig, 0);
        }
        if (model.cls == RuntimeClass::Inn && model.tavern_stock < tavern_before) {
            world.fx.tavern_debits.push_back(
                TavernDebit{stand->id, tavern_before - model.tavern_stock});
        }
        //  (School::ServeResident): every resident served at a School
        // (SCHULE 0x50) or University (HOCHSCHULE 0x51) adds that purchased Q8.8 amount to City
        // Knowledge (city +0x328), clamped to City::knowledge_cap_q8 at merge.
        if (model.cls == RuntimeClass::School && res.purchases > 0 && city.has_value()) {
            std::uint32_t know_gained = 0;
            for (std::size_t k = 0; k < r.cargo.size() && k < cargo_before.size(); ++k) {
                const ResidentCargo& a = r.cargo[k];
                const ResidentCargo& b0 = cargo_before[k];
                if (a.goods != 0 && (a.goods == model.out[0] || a.goods == model.out[1])) {
                    const std::uint32_t was = b0.goods == a.goods ? b0.amount_88 : 0U;
                    if (a.amount_88 > was) {
                        know_gained += a.amount_88 - was;
                    }
                }
            }
            if (know_gained > 0) {
                world.fx.knowledge_deltas.push_back(KnowledgeDelta{*city, know_gained});
            }
        }
        // The debit and the billed counters go out as deltas, merged right after this call.
        for (std::size_t g = 0; g < store.size() && g < c->stock.stock.size(); ++g) {
            if (store[g] < c->stock.stock[g]) {
                const std::uint32_t taken = c->stock.stock[g] - store[g];
                world.fx.goods_moves.push_back(
                    GoodsMove{*city, static_cast<GoodsId>(g), -std::int64_t{taken}, true});
                if (stats != nullptr) {
                    stats->bought_88 += taken;
                    stats->taken_by_goods[static_cast<GoodsId>(g)] += taken;
                }
            }
        }
        for (std::size_t g = 0; g < billed.size() && g < c->billed.size(); ++g) {
            if (billed[g] > c->billed[g]) {
                world.fx.billed_deltas.push_back(
                    BilledDelta{*city, static_cast<GoodsId>(g), billed[g] - c->billed[g]});
                if (stats != nullptr) {
                    stats->billed_by_goods[static_cast<GoodsId>(g)] += billed[g] - c->billed[g];
                }
            }
        }
    }

    /// Step C's arrival: every non-empty cargo slot goes to the home house.
    void deliver() {
        if (home == nullptr) {
            if (stats != nullptr) {
                ++stats->home_gone;
            }
            return;
        }
        for (const ResidentCargo& cg : r.cargo) {
            if (cg.goods == 0) {
                continue;
            }
            world.fx.house_deliveries.push_back(
                HouseDelivery{home->id, fig.id, cg.goods, cg.amount_88});
            if (stats != nullptr) {
                ++stats->deliveries;
                stats->delivered_88 += cg.amount_88;
                stats->delivered_by_goods[cg.goods] += cg.amount_88;
            }
        }
        delivered = true;
    }
};

} // namespace

bool resident_tick(const TickContext& ctx, SerialWorld& world, Figure& fig) {
    const FigureType* ft = ctx.types.find_figure_type(fig.kind);
    if (ft == nullptr || !fig.resident.has_value()) {
        return false;
    }
    const std::uint32_t t = ctx.t;
    if (fig.expiry_stamp.has_value()) {
        fig.stamp = static_cast<std::uint16_t>(t); // ended, waiting for phase C
        return true;
    }
    ResidentState& r = *fig.resident;
    std::uint64_t ticks = static_cast<std::uint16_t>(static_cast<std::uint16_t>(t) - fig.stamp);
    fig.stamp = static_cast<std::uint16_t>(t);
    const Building* home = world.find_building(fig.home);
    const BuildingType* home_type = home != nullptr ? ctx.types.find(home->type) : nullptr;
    const House* house = home != nullptr ? std::get_if<House>(&home->payload) : nullptr;
    // The job acts for its home only while the home is a House that still holds this figure's slot
    // (an old job never acts through a newer owner's slot).
    if (house == nullptr || fig.home_counter >= house->walkers.size() ||
        house->walkers[fig.home_counter] != fig.id) {
        home = nullptr;
        home_type = nullptr;
    }
    Body b{ctx,
           world,
           fig,
           r,
           *ft,
           home,
           home_type,
           home != nullptr ? city_of(world, home->id) : std::nullopt,
           ctx.transport_stats != nullptr ? &ctx.transport_stats->residents : nullptr};
    const std::uint32_t speed = ft->speed_q24;
    for (;;) {
        switch (r.step) {
        case ResidentStep::Start: {
            if (home == nullptr || !b.city) {
                b.finish();
                break;
            }
            if (b.stats != nullptr) {
                ++b.stats->searches;
            }
            const auto stand =
                choose_stand(world, ctx, &fig, *home, *home_type, *b.city, ft->layer);
            if (!stand) {
                if (b.stats != nullptr) {
                    ++b.stats->searches_failed;
                }
                b.start_home(); // step A fails -> step C
                break;
            }
            r.target = stand->building;
            // K2, now the shared rule (T3.2): the walk ends at the selected goal sub-cell, except
            // open-air MarketStall booths in enhanced mode where shoppers stand along the counter.
            b.begin_stall_walk(*stand);
            r.step = ResidentStep::ToStall;
            break;
        }
        case ResidentStep::ToStall: {
            const auto rest = walk_ticks(fig.pos, WalkRef{r.route, r.next, r.along}, ticks, speed);
            if (!rest) {
                return true;
            }
            ticks = *rest;
            if (home == nullptr) {
                if (b.stats != nullptr) {
                    ++b.stats->home_gone;
                }
                b.finish();
                break;
            }
            // D step B start: the wait is the figure type's float (type slot +0x64(1),
            //  = LOGIC f32 [4], 1.0 when not above 0) through figure slot +0xe0
            // = (duration to +0x3c, rate 0.01 to +0x40), the cart's load wait: round(500
            // * d) ticks = FigureType::load_ticks. The progress persists in r.wait across calls.
            r.wait = ft->load_ticks;
            r.step = ResidentStep::Wait;
            b.face_stall_counter();
            break;
        }
        case ResidentStep::Wait:
            b.face_stall_counter();
            if (ticks < r.wait) {
                r.wait = static_cast<std::uint32_t>(r.wait - ticks);
                return true;
            }
            ticks -= r.wait;
            r.wait = 0;
            if (home == nullptr) {
                if (b.stats != nullptr) {
                    ++b.stats->home_gone;
                }
                b.finish();
                break;
            }
            b.purchase();
            b.start_home(); // the job ignores the result of the arrival
            break;
        case ResidentStep::ToHome: {
            const auto rest = walk_ticks(fig.pos, WalkRef{r.route, r.next, r.along}, ticks, speed);
            if (!rest) {
                return true;
            }
            ticks = *rest;
            b.deliver();
            b.finish();
            break;
        }
        case ResidentStep::Done:
            if (!b.delivered && b.stats != nullptr) {
                for (const ResidentCargo& cg : r.cargo) {
                    b.stats->lost_88 += cg.goods != 0 ? cg.amount_88 : 0U;
                    if (cg.goods != 0) {
                        b.stats->lost_by_goods[cg.goods] += cg.amount_88;
                    }
                }
            }
            world.end_figure(fig, t); // releases the walker slot exactly once
            return true;
        }
    }
}

} // namespace anno::sim
