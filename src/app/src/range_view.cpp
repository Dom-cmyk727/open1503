#include <algorithm>
#include <array>

#include <anno/app/range_view.hpp>
#include <anno/app/view_rotate.hpp>

namespace anno::app {
namespace {

bool listed(const std::vector<std::uint32_t>& v, std::uint32_t p) {
    return std::find(v.begin(), v.end(), p) != v.end();
}

std::optional<RangeCity> city_at(const TerritoryView& view, const std::optional<sim::TileXY>& t) {
    if (!t) {
        return std::nullopt;
    }
    const auto c = range_owner_at(view, *t);
    if (!c || c->owner == view.neutral_owner) {
        return std::nullopt;
    }
    return c;
}

} // namespace

std::optional<RangeCity> range_owner_at(const TerritoryView& view, sim::TileXY t) {
    for (const TerritoryIsland& is : view.islands) {
        const std::int64_t dx = std::int64_t{t.x} - is.x0;
        const std::int64_t dy = std::int64_t{t.y} - is.y0;
        if (dx < 0 || dy < 0 || dx >= std::int64_t{is.w} || dy >= std::int64_t{is.h}) {
            continue;
        }
        const auto i = static_cast<std::size_t>(dy) * is.w + static_cast<std::size_t>(dx);
        if (i >= is.owner.size()) {
            return std::nullopt;
        }
        return RangeCity{is.index, is.owner[i]};
    }
    return std::nullopt;
}

std::optional<RangeCity> range_city(const RangeInput& in, const RangeTriggers& trig,
                                    const TerritoryView& view) {
    const bool armed = (in.armed_road && trig.armed_road) ||
                       (in.armed_prodtype && listed(trig.armed_prodtypes, *in.armed_prodtype));
    if (armed) {
        return city_at(view, in.pointer_tile);
    }
    if (in.selected_prodtype && listed(trig.selected_prodtypes, *in.selected_prodtype)) {
        return city_at(view, in.selected_tile);
    }
    return std::nullopt;
}

bool range_dark(const TerritoryView& view, std::size_t island_slot, std::size_t i,
                const RangeCity& city) {
    const TerritoryIsland& is = view.islands.at(island_slot);
    return is.index != city.island || i >= is.owner.size() || is.owner[i] != city.owner;
}

std::size_t range_dark_count(const TerritoryView& view, const RangeCity& city) {
    std::size_t n = 0;
    for (std::size_t s = 0; s < view.islands.size(); ++s) {
        const std::size_t tiles = std::size_t{view.islands[s].w} * view.islands[s].h;
        for (std::size_t i = 0; i < tiles; ++i) {
            n += range_dark(view, s, i, city) ? std::size_t{1} : std::size_t{0};
        }
    }
    return n;
}

bool building_in_search_area(const sim::SearchArea& area, std::int32_t bx, std::int32_t by,
                             std::uint32_t fw, std::uint32_t fh) {
    if (fw == 0u || fh == 0u) {
        return false;
    }
    const auto sq = area.square();
    const std::int32_t x0 = std::max(bx, sq.x0);
    const std::int32_t y0 = std::max(by, sq.y0);
    const std::int32_t x1 = std::min(bx + static_cast<std::int32_t>(fw),
                                     sq.x0 + static_cast<std::int32_t>(sq.w));
    const std::int32_t y1 = std::min(by + static_cast<std::int32_t>(fh),
                                     sq.y0 + static_cast<std::int32_t>(sq.h));
    for (std::int32_t y = y0; y < y1; ++y) {
        for (std::int32_t x = x0; x < x1; ++x) {
            if (area.contains(x, y)) {
                return true;
            }
        }
    }
    return false;
}

void fill_range_disc(render::RangeOverlaySpec& spec, const sim::SearchArea& view_area) {
    const std::uint32_t rad = std::min<std::uint32_t>(view_area.radius, 64u);
    spec.cx0 = view_area.cx0;
    spec.cx1 = view_area.cx1;
    spec.cy0 = view_area.cy0;
    spec.cy1 = view_area.cy1;
    spec.radius = rad;
    spec.half.fill(0u);
    for (std::size_t i = 0; i <= rad && i < view_area.half.size(); ++i) {
        spec.half[i] = view_area.half[i];
    }
    spec.has_disc = rad > 0u;
}

std::vector<std::uint8_t> build_territory_tile_map(const TerritoryView& tv,
                                                   const sim::World* world,
                                                   std::uint32_t local_player, int world_w,
                                                   int world_h, std::uint8_t cam_rot,
                                                   std::uint32_t& out_w, std::uint32_t& out_h,
                                                   bool include_water) {
    const bool odd = (cam_rot & 1u) != 0u;
    const int vw = odd ? world_h : world_w;
    const int vh = odd ? world_w : world_h;
    if (vw <= 0 || vh <= 0) {
        out_w = 0;
        out_h = 0;
        return {};
    }
    out_w = static_cast<std::uint32_t>(vw);
    out_h = static_cast<std::uint32_t>(vh);
    std::vector<std::uint8_t> map(static_cast<std::size_t>(vw) * static_cast<std::size_t>(vh), 0u);
    auto mark_world = [&](int wx, int wy) {
        if (wx < 0 || wy < 0 || wx >= world_w || wy >= world_h) {
            return;
        }
        const sim::TileXY vt =
            (cam_rot & 3u) != 0u ? world_to_view_tile({wx, wy}, world_w, world_h, cam_rot)
                                 : sim::TileXY{wx, wy};
        if (vt.x >= 0 && vt.y >= 0 && vt.x < vw && vt.y < vh) {
            map[static_cast<std::size_t>(vt.y) * static_cast<std::size_t>(vw) +
                static_cast<std::size_t>(vt.x)] = 1u;
        }
    };

    // 1. Every island tile belonging to any city owned by `local_player`.
    for (const TerritoryIsland& ti : tv.islands) {
        std::array<bool, 256> own_city{};
        bool any_own = false;
        if (world != nullptr && ti.index < world->islands().size() &&
            world->islands()[ti.index].has_value()) {
            const auto& isl = *world->islands()[ti.index];
            for (std::size_t ci = 0; ci < isl.cities.size() && ci < own_city.size(); ++ci) {
                if (isl.cities[ci].has_value() && isl.cities[ci]->owner.v == local_player) {
                    own_city[ci] = true;
                    any_own = true;
                }
            }
        } else if (local_player < own_city.size()) {
            own_city[local_player] = true;
            any_own = true;
        }
        if (!any_own) {
            continue;
        }
        for (std::uint32_t ly = 0; ly < ti.h; ++ly) {
            const std::size_t row = static_cast<std::size_t>(ly) * ti.w;
            for (std::uint32_t lx = 0; lx < ti.w; ++lx) {
                const std::size_t idx = row + lx;
                if (idx >= ti.owner.size()) {
                    continue;
                }
                const std::uint32_t ow = ti.owner[idx];
                if (ow != tv.neutral_owner && ow < own_city.size() && own_city[ow]) {
                    if (!include_water && ti.land && idx < ti.land->size() &&
                        (*ti.land)[idx] == 0u) {
                        continue;
                    }
                    mark_world(ti.x0 + static_cast<int>(lx), ti.y0 + static_cast<int>(ly));
                }
            }
        }
    }

    // 2. Neutral/open-sea tiles inside any own Kontor/Market disc (only when water matters, e.g.
    // coastal/harbor placement or selected Market/Kontor — never for land-only roads/farms/fields).
    if (include_water && world != nullptr) {
        for (const auto& isl_opt : world->islands()) {
            if (!isl_opt.has_value()) {
                continue;
            }
            const auto& isl = *isl_opt;
            for (const auto& c_opt : isl.cities) {
                if (!c_opt.has_value() || c_opt->owner.v != local_player) {
                    continue;
                }
                for (const auto& list : c_opt->index.lists) {
                    for (const auto& b_opt : list.slots) {
                        if (!b_opt.has_value()) {
                            continue;
                        }
                        const auto* bt = world->types().find(b_opt->type);
                        if (bt == nullptr || bt->action_radius == 0u) {
                            continue;
                        }
                        const bool is_mkt = (bt->prodtype >= 33u && bt->prodtype <= 35u) ||
                                            bt->cls == sim::RuntimeClass::Market ||
                                            bt->cls == sim::RuntimeClass::MarketCombi;
                        if (!is_mkt) {
                            continue;
                        }
                        const auto area = sim::search_area(*b_opt, *bt, false);
                        const auto sq = area.square();
                        const int x0 = std::max(0, sq.x0);
                        const int y0 = std::max(0, sq.y0);
                        const int x1 = std::min(world_w, sq.x0 + static_cast<int>(sq.w));
                        const int y1 = std::min(world_h, sq.y0 + static_cast<int>(sq.h));
                        for (int wy = y0; wy < y1; ++wy) {
                            for (int wx = x0; wx < x1; ++wx) {
                                if (!area.contains(wx, wy)) {
                                    continue;
                                }
                                const auto rc = range_owner_at(tv, {wx, wy});
                                if (rc.has_value()) {
                                    // Inside an island rect: only light neutral water tiles, never
                                    // unowned/rival land tiles.
                                    bool blocked = (rc->owner != tv.neutral_owner);
                                    if (!blocked) {
                                        for (const TerritoryIsland& ti : tv.islands) {
                                            if (ti.index == rc->island) {
                                                const std::size_t idx =
                                                    static_cast<std::size_t>(wy - ti.y0) * ti.w +
                                                    static_cast<std::size_t>(wx - ti.x0);
                                                const bool is_land =
                                                    !ti.land || (idx < ti.land->size() &&
                                                                 (*ti.land)[idx] != 0u);
                                                if (is_land) {
                                                    blocked = true;
                                                }
                                                break;
                                            }
                                        }
                                    }
                                    if (blocked) {
                                        continue;
                                    }
                                }
                                mark_world(wx, wy);
                            }
                        }
                    }
                }
            }
        }
    }
    return map;
}

bool building_affected_by_range(const sim::BuildingType& selected,
                                const sim::BuildingType& candidate) {
    using RC = sim::RuntimeClass;
    // Residential houses (Pionier..Aristokrat): highlight only the public service buildings,
    // market stalls, markets/kontors, and fire brigades that serve this house.
    if (selected.cls == RC::House) {
        return candidate.cls == RC::Inn || candidate.cls == RC::Doctor ||
               candidate.cls == RC::School || candidate.cls == RC::PublicService ||
               candidate.cls == RC::Castle || candidate.cls == RC::MarketStall ||
               candidate.cls == RC::Market || candidate.cls == RC::MarketCombi ||
               candidate.cls == RC::FireBrigade ||
               (candidate.prodtype >= 66u && candidate.prodtype <= 79u) ||
               candidate.prodtype == 161u;
    }
    // Wells (BRUNNEN, 65): irrigate crop fields & support Fire Brigades / agricultural farms.
    if (selected.prodtype == 65u) {
        return candidate.cls == RC::Farm || candidate.cls == RC::SmallFarm ||
               candidate.cls == RC::FireBrigade;
    }
    // Fire Brigade (77) and Courthouse (GERICHT, 76): protect all own buildings in range.
    if (selected.cls == RC::FireBrigade || selected.prodtype == 77u || selected.prodtype == 76u) {
        return true;
    }
    // Citizen-service public buildings (Tavern, Chapel, Church, Bathhouse, Theater, Doctor,
    // School, University, Castle, Gallows, Library, Pavilion) & Market Stands -> Houses only.
    if (selected.cls == RC::Inn || selected.cls == RC::Doctor || selected.cls == RC::School ||
        selected.cls == RC::PublicService || selected.cls == RC::Castle ||
        selected.cls == RC::MarketStall ||
        (selected.prodtype >= 66u && selected.prodtype <= 79u) || selected.prodtype == 161u) {
        return candidate.cls == RC::House;
    }
    // Markets & Kontors serve every own building in range.
    if (selected.cls == RC::Market || selected.cls == RC::MarketCombi) {
        return true;
    }
    // Stonemasons (STEINMETZ, 8) quarry from Quarries (STEINBRUCH).
    if (selected.prodtype == 8u) {
        return candidate.cls == RC::Quarry;
    }
    // Workshops / WeaponsWorkshops / Cannonworks fetch inputs from Markets or direct suppliers.
    if (selected.cls == RC::Workshop || selected.cls == RC::DualWorkshop ||
        selected.cls == RC::WeaponsWorkshop || selected.cls == RC::Cannonworks) {
        if (candidate.cls == RC::Market || candidate.cls == RC::MarketCombi) {
            return true;
        }
        for (const sim::GoodsId need : selected.input_goods) {
            if (need == 0u) {
                continue;
            }
            for (const sim::GoodsId out : candidate.output_goods) {
                if (out == need) {
                    return true;
                }
            }
        }
        return false;
    }
    // Field/forest/pasture/ocean/deposit gatherers work tile/water/ore targets, not buildings.
    if (selected.cls == RC::Farm || selected.cls == RC::SmallFarm || selected.cls == RC::Hunter ||
        selected.cls == RC::FurTrapper || selected.cls == RC::Whaler || selected.cls == RC::Mine ||
        selected.cls == RC::Quarry) {
        return false;
    }
    return true;
}

std::vector<render::HighlightedBuilding>
collect_range_buildings(const sim::World& world, sim::PlayerId viewer,
                        const sim::SearchArea& world_area, int world_w, int world_h,
                        std::uint8_t cam_rot, bool include_out_of_range_rim,
                        sim::BuildingId selected_id, const sim::BuildingType* selected_bt) {
    std::vector<render::HighlightedBuilding> out;
    if (world_area.radius == 0u) {
        return out;
    }
    constexpr int kRimPad = 4;
    const auto sq = world_area.square();
    const int rx0 = sq.x0 - kRimPad;
    const int ry0 = sq.y0 - kRimPad;
    const int rx1 = sq.x0 + static_cast<int>(sq.w) + kRimPad;
    const int ry1 = sq.y0 + static_cast<int>(sq.h) + kRimPad;

    for (const auto& isl_opt : world.islands()) {
        if (!isl_opt.has_value()) {
            continue;
        }
        const auto& isl = *isl_opt;
        const int ix0 = isl.tiles.x0();
        const int iy0 = isl.tiles.y0();
        const int ix1 = ix0 + static_cast<int>(isl.tiles.width());
        const int iy1 = iy0 + static_cast<int>(isl.tiles.height());
        if (ix1 <= rx0 || ix0 >= rx1 || iy1 <= ry0 || iy0 >= ry1) {
            continue;
        }
        for (const auto& c_opt : isl.cities) {
            if (!c_opt.has_value()) {
                continue;
            }
            const bool is_own_city = (c_opt->owner == viewer);
            if (!is_own_city && !include_out_of_range_rim) {
                continue;
            }
            for (const auto& list : c_opt->index.lists) {
                for (const auto& b_opt : list.slots) {
                    if (!b_opt.has_value()) {
                        continue;
                    }
                    const auto* bt = world.types().find(b_opt->type);
                    if (bt == nullptr) {
                        continue;
                    }
                    const auto [fw, fh] = sim::footprint(*bt, b_opt->rotation);
                    const int bx0 = b_opt->x;
                    const int by0 = b_opt->y;
                    const int bx1 = bx0 + static_cast<int>(fw);
                    const int by1 = by0 + static_cast<int>(fh);
                    if (bx1 <= rx0 || bx0 >= rx1 || by1 <= ry0 || by0 >= ry1) {
                        continue;
                    }
                    const bool in_area = building_in_search_area(world_area, bx0, by0, fw, fh);
                    if (is_own_city && in_area) {
                        if (selected_id.valid() && b_opt->id == selected_id) {
                            continue;
                        }
                        if (selected_bt != nullptr &&
                            !building_affected_by_range(*selected_bt, *bt)) {
                            continue;
                        }
                        const auto vr = world_to_view_rect(bx0, by0, static_cast<int>(fw),
                                                           static_cast<int>(fh), world_w, world_h,
                                                           cam_rot);
                        out.push_back({vr.x, vr.y, static_cast<std::uint16_t>(b_opt->type.v),
                                       render::BuildingHighlightKind::InRange});
                    } else if (include_out_of_range_rim && !in_area) {
                        const auto vr = world_to_view_rect(bx0, by0, static_cast<int>(fw),
                                                           static_cast<int>(fh), world_w, world_h,
                                                           cam_rot);
                        out.push_back({vr.x, vr.y, static_cast<std::uint16_t>(b_opt->type.v),
                                       render::BuildingHighlightKind::OutOfRangeRim});
                    }
                }
            }
        }
        // F3-06: Also dim tall neutral trees/forest/crags rooted just OUTSIDE the range disc so
        // their upper canopies protruding over lit interior ground tiles stay dark and do not
        // mislead the player into chopping trees that are outside the building's radius.
        if (include_out_of_range_rim) {
            const int tx0 = std::max(ix0, rx0);
            const int ty0 = std::max(iy0, ry0);
            const int tx1 = std::min(ix1, rx1);
            const int ty1 = std::min(iy1, ry1);
            for (int wy = ty0; wy < ty1; ++wy) {
                for (int wx = tx0; wx < tx1; ++wx) {
                    if (world_area.contains(wx, wy)) {
                        continue;
                    }
                    const sim::Slot ti = isl.tile_index(wx, wy);
                    if (ti == sim::kNoSlot) {
                        continue;
                    }
                    const std::uint32_t oid = isl.tiles.object(ti);
                    if (oid == 0u || oid > 0xFFFFu) {
                        continue;
                    }
                    const auto* bt = world.types().find(sim::TypeId{oid});
                    if (bt == nullptr || world.config().layout.list_for(bt->prodtype).has_value()) {
                        continue;
                    }
                    const bool is_tall_scenery =
                        (bt->prodtype == 225u || bt->prodtype == 226u || bt->prodtype == 321u ||
                         bt->prodtype == 322u ||
                         (!bt->output_goods.empty() && bt->output_goods[0] == 70u));
                    if (!is_tall_scenery) {
                        continue;
                    }
                    const auto [fw, fh] = sim::footprint(*bt, 0u);
                    const auto vr = world_to_view_rect(wx, wy, static_cast<int>(fw),
                                                       static_cast<int>(fh), world_w, world_h,
                                                       cam_rot);
                    out.push_back({vr.x, vr.y, static_cast<std::uint16_t>(oid),
                                   render::BuildingHighlightKind::OutOfRangeRim});
                }
            }
        }
    }
    return out;
}

} // namespace anno::app
