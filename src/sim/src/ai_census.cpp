// A city's census for the computer players and the houses a service does not reach.
// Part of the computer-player engine (ai_engine.cpp); ai_internal.hpp holds what
// the parts share.
#include "ai_internal.hpp"

namespace anno::sim::ai_detail {

std::uint32_t crop_tile_for_farm(std::uint32_t farm_type) {
    switch (farm_type) {
    case kTypeForester: return kTypeForestTile;
    case kTypeSmallFarm: return kTypePotatoCrop;
    case kTypeHempFarm: return kTypeHempCrop;
    case kTypeGrainFarm: return kTypeGrainCrop;
    case kTypeSpiceFarm: return kTypeSpiceCrop;
    case kTypeTobaccoFarm: return kTypeTobaccoCrop;
    case kTypeSugarFarm: return kTypeSugarCrop;
    case kTypeHopsFarm: return kTypeHopsCrop;
    case kTypeSilkFarm: return kTypeSilkCrop;
    case kTypeIndigoFarm: return kTypeIndigoCrop;
    case kTypeCottonFarm: return kTypeCottonCrop;
    case kTypeWinery: return kTypeWineCrop;
    case kTypeHerbFarm: return kTypeHerbCrop;
    default: return 0u;
    }
}

std::uint32_t resolve_ai_crop_tile(const Island& isl, const TypeRegistry& types,
                                   std::uint32_t farm_type) {
    if (farm_type != kTypeForester) {
        return crop_tile_for_farm(farm_type);
    }
    // Review #12: pick climate-compatible tree sapling matching player auto-plant rules
    // (e.g. 104/105 north/temperate, 201/202 southern climates 4-6, 404/405 tropical/orient).
    static constexpr std::array<std::uint32_t, 3> kTreeCandidates{104u, 201u, 404u};
    for (const std::uint32_t cid : kTreeCandidates) {
        const BuildingType* cbt = types.find(TypeId{cid});
        const BuildingType* rbt = types.find(TypeId{cid + 1u});
        if (cbt != nullptr && cbt->prodtype == 226u && rbt != nullptr &&
            rbt->head_raw.size() > 0x13u && isl.climate < 8u &&
            (rbt->head_raw[0x13] & (1u << isl.climate)) != 0u) {
            return cid;
        }
    }
    return kTypeForestTile;
}

CityCensus build_city_census(const TickContext& tc, const Island& isl, const City& city,
                             const Player& pl, LandPathCache* cache) {
    CityCensus cc;
    cc.ref = CityRef{isl.index, city.number};
    cc.island = &isl;
    cc.city = &city;

    for (const auto& list : city.index.lists) {
        for (const auto& slot : list.slots) {
            if (!slot.has_value()) {
                continue;
            }
            const Building& b = *slot;
            const std::uint32_t tid = b.type.v;
            const BuildingType* bt = tc.types.find(b.type);
            if (is_kontor_type(tid)) {
                if (cc.kontor == nullptr) {
                    cc.kontor = &b;
                }
                cc.markets.push_back(&b);
            } else if (is_market_type(tid) ||
                       (bt != nullptr &&
                        (bt->cls == RuntimeClass::Market || bt->cls == RuntimeClass::MarketCombi))) {
                cc.markets.push_back(&b);
            }
            if (const auto* h = std::get_if<House>(&b.payload); h != nullptr) {
                cc.houses.push_back(&b);
                const std::uint32_t res =
                    static_cast<std::uint32_t>(std::max<std::int32_t>(0, h->residents_64) /
                                               kAiHouseResidentsShift);
                cc.total_pop += res;
                if (bt != nullptr) {
                    if (const auto grp = house_group(tc.cfg, bt->prodtype); grp.has_value()) {
                        cc.tier = std::max(cc.tier, *grp);
                        if (*grp < kAiHouseTiers) {
                            cc.pop_by_tier[*grp] += res;
                            ++cc.houses_by_tier[*grp];
                            if (tc.ai_improved && *grp < kAiHouseUpgradeMaxTier) {
                                const auto cur_pv = tc.types.population_view(*grp, tc.cfg);
                                const auto next_pv = tc.types.population_view(*grp + 1u, tc.cfg);
                                if (cur_pv.ok() && next_pv.ok() &&
                                    upgrade_scores(cur_pv.value(), next_pv.value(), h->e, h->stock)
                                        .eligible) {
                                    ++cc.upgrade_ready_by_tier[*grp];
                                }
                            }
                        }
                    }
                }
            }
            if (crop_tile_for_farm(tid) != 0u) {
                cc.farms_needing_crops.push_back(&b);
            }
            if (bt != nullptr) {
                switch (bt->cls) {
                case RuntimeClass::Farm:
                case RuntimeClass::SmallFarm:
                case RuntimeClass::Workshop:
                case RuntimeClass::DualWorkshop:
                case RuntimeClass::WeaponsWorkshop:
                case RuntimeClass::Mine:
                case RuntimeClass::Quarry:
                case RuntimeClass::Shipyard:
                case RuntimeClass::FurTrapper:
                case RuntimeClass::Whaler:
                case RuntimeClass::Hunter:
                case RuntimeClass::Cannonworks:
                    cc.prod_buildings.push_back(&b);
                    break;
                case RuntimeClass::MarketStall:
                case RuntimeClass::Inn:
                case RuntimeClass::PublicService:
                case RuntimeClass::Doctor:
                case RuntimeClass::School:
                case RuntimeClass::FireBrigade:
                    cc.service_buildings.push_back(&b);
                    break;
                default:
                    // Courthouse (prodtype 76 -> RuntimeClass::Plain) and grand civic halls queried
                    // via cc.service_buildings must be indexed here or none_of() spams duplicates.
                    if (tid == kTypeCourthouse || tid == kTypePavilion ||
                        tid == kTypeUniversity || tid == kTypeLibrary) {
                        cc.service_buildings.push_back(&b);
                    }
                    break;
                }
            }
            switch (tid) {
            case kTypeForester: ++cc.foresters; break;
            case kTypeHunter: ++cc.hunters; break;
            case kTypeFisher: ++cc.fishers; break;
            case kTypeSmallFarm: ++cc.small_farms; break;
            case kTypeGrainFarm: ++cc.grain_farms; break;
            case kTypeMill: ++cc.mills; break;
            case kTypeBakery: ++cc.bakeries; break;
            case kTypeCattleFarm: ++cc.cattle_farms; break;
            case kTypeButcher: ++cc.butchers; break;
            case kTypeSheepFarm: ++cc.sheep_farms; break;
            case kTypeCottonFarm: ++cc.cotton_farms; break;
            case kTypeWeaver:
            case kTypeWeavingMill: ++cc.weavers; break;
            case kTypeTannery: ++cc.tanneries; break;
            case kTypeHopsFarm: ++cc.hops_farms; break;
            case kTypeBrewery: ++cc.breweries; break;
            case kTypeSugarFarm: ++cc.sugar_farms; break;
            case kTypeDistillery: ++cc.distilleries; break;
            case kTypeQuarryA:
            case kTypeQuarryB: ++cc.quarries; break;
            case kTypeStonemason: ++cc.stonemasons; break;
            case kTypeSaltMine: ++cc.salt_mines; break;
            case kTypeSaltWorks: ++cc.salt_works; break;
            case kTypeOreMine:
            case 1210u:
            case 1216u:
            case 1217u: ++cc.ore_mines; break;
            case kTypeSmelter:
            case 1034u: ++cc.smelters; break;
            case kTypeSmith: ++cc.smiths; break;
            case kTypeCharcoalBurner: ++cc.charcoal; break;
            case kTypeHempFarm: ++cc.hemp_farms; break;
            case kTypeRopemaker: ++cc.ropemakers; break;
            case kTypeSpiceFarm: ++cc.spice_farms; break;
            case kTypeTobaccoFarm: ++cc.tobacco_farms; break;
            case kTypeTobaccoFactory: ++cc.tobacco_factories; break;
            case kTypeSilkFarm: ++cc.silk_farms; break;
            case kTypeIndigoFarm: ++cc.indigo_farms; break;
            case kTypeDyeWorks: ++cc.dye_works; break;
            case kTypeFurTrapper: ++cc.trappers; break;
            case kTypeTailor: ++cc.tailors; break;
            case kTypeWhaler: ++cc.whalers; break;
            case kTypeWhaleOilFactory: ++cc.whale_oil_factories; break;
            case kTypeWinery: ++cc.wineries; break;
            case kTypeHerbFarm: ++cc.herb_farms; break;
            case kTypeSmallShipyard: ++cc.shipyards; break;
            case kTypeLargeShipyard:
                ++cc.shipyards;
                ++cc.large_shipyards;
                break;
            case kTypeSmallFortress:
            case kTypeMedFortress:
            case 2223u: ++cc.fortresses; break;
            case kTypeWatchtower:
            case kTypeGuardTower:
            case kTypeCannonTower: ++cc.towers; break;
            case kTypeWeaponSmithSmall:
            case kTypeBowyer:
            case kTypeArmorer:
            case kTypeGunsmith:
            case 1036u: ++cc.weapon_smiths; break;
            case kTypeSchool:
            case 1347u: ++cc.schools; break;
            case kTypeUniversity: ++cc.universities; break;
            case kTypeLibrary: ++cc.libraries; break;
            case kTypeFireBrigade: ++cc.fire_brigades; break;
            case kTypeDoctor: ++cc.doctors; break;
            default: break;
            }
        }
    }

    // Also inspect player stage flags so tier reflects newly unlocked capabilities
    if ((pl.flags & (1u << 14)) != 0u) {
        cc.tier = std::max(cc.tier, 3u);
    } else if ((pl.flags & (1u << 10)) != 0u) {
        cc.tier = std::max(cc.tier, 2u);
    } else if ((pl.flags & (1u << 5)) != 0u) {
        cc.tier = std::max(cc.tier, 1u);
    }

    // Compute owned flat land count, roads, and inland hub centroid (cached per island/city
    // against walk_writes + owner_writes + building_revision to avoid 200k-tile rescans every turn).
    const TileRect r = isl.rect();
    std::int64_t sum_x = 0, sum_y = 0, flat_cnt = 0;
    const std::uint64_t cur_walk_w = isl.tiles.walk_writes();
    const std::uint64_t cur_owner_w = isl.tiles.owner_writes();
    const std::uint64_t cur_bldg_rev = isl.cache.building_revision;
    if (cache != nullptr && cache->city_tiles.valid &&
        cache->city_tiles.city_no == city.number.v &&
        cache->city_tiles.terrain == isl.terrain &&
        cache->city_tiles.walk_writes == cur_walk_w &&
        cache->city_tiles.owner_writes == cur_owner_w &&
        cache->city_tiles.building_revision == cur_bldg_rev) {
        cc.roads = cache->city_tiles.roads;
        cc.owned_flat = cache->city_tiles.owned_flat;
        cc.free_flat = cache->city_tiles.free_flat;
        sum_x = cache->city_tiles.sum_x;
        sum_y = cache->city_tiles.sum_y;
        flat_cnt = cache->city_tiles.flat_cnt;
    } else {
        const auto vgrid = VertexGrid::of(isl);
        const std::uint32_t w = r.w;
        const std::uint32_t h = r.h;
        const bool fast_h = vgrid.ok() && isl.terrain != nullptr &&
                            isl.terrain->height.size() == std::size_t{w} * h;
        const std::uint8_t* heights = fast_h ? isl.terrain->height.data() : nullptr;
        for (std::uint32_t ly = 0; ly < h; ++ly) {
            const std::int32_t wy = r.y0 + static_cast<std::int32_t>(ly);
            const std::size_t row_base = static_cast<std::size_t>(ly) * w;
            for (std::uint32_t lx = 0; lx < w; ++lx) {
                const auto idx = static_cast<Slot>(row_base + lx);
                if (isl.tiles.owner(idx) != city.number.v) {
                    continue;
                }
                const std::uint32_t obj = isl.tiles.object(idx);
                if (obj != 0u) {
                    if (const BuildingType* obt = tc.types.find(TypeId{obj});
                        obt != nullptr && is_any_road_type(*obt)) {
                        ++cc.roads;
                    }
                }
                if (isl.tiles.walk_code(idx) != 2u) {
                    continue;
                }
                const std::int32_t wx = r.x0 + static_cast<std::int32_t>(lx);
                bool flat = true;
                if (fast_h) {
                    if (lx + 1u >= w || ly + 1u >= h) {
                        flat = false;
                    } else {
                        const std::uint8_t h00 = heights[row_base + lx];
                        if (h00 < 32u || h00 != heights[row_base + lx + 1u] ||
                            h00 != heights[row_base + w + lx] ||
                            h00 != heights[row_base + w + lx + 1u]) {
                            flat = false;
                        }
                    }
                } else if (vgrid.ok()) {
                    const auto h00 = vgrid.at(wx, wy);
                    const auto h10 = vgrid.at(wx + 1, wy);
                    const auto h01 = vgrid.at(wx, wy + 1);
                    const auto h11 = vgrid.at(wx + 1, wy + 1);
                    if (!h00 || !h10 || !h01 || !h11 || *h00 < 32u || *h00 != *h10 ||
                        *h00 != *h01 || *h00 != *h11) {
                        flat = false;
                    }
                }
                if (flat) {
                    ++cc.owned_flat;
                    if (!tile_has_any_building(isl, idx)) {
                        ++cc.free_flat;
                    }
                    sum_x += wx;
                    sum_y += wy;
                    ++flat_cnt;
                }
            }
        }
        if (cache != nullptr) {
            cache->city_tiles.terrain = isl.terrain;
            cache->city_tiles.walk_writes = cur_walk_w;
            cache->city_tiles.owner_writes = cur_owner_w;
            cache->city_tiles.building_revision = cur_bldg_rev;
            cache->city_tiles.city_no = city.number.v;
            cache->city_tiles.roads = cc.roads;
            cache->city_tiles.owned_flat = cc.owned_flat;
            cache->city_tiles.free_flat = cc.free_flat;
            cache->city_tiles.sum_x = sum_x;
            cache->city_tiles.sum_y = sum_y;
            cache->city_tiles.flat_cnt = flat_cnt;
            cache->city_tiles.valid = true;
        }
    }

    if (!cc.houses.empty()) {
        std::int64_t hx = 0, hy = 0;
        for (const Building* h : cc.houses) {
            hx += h->x + 2;
            hy += h->y + 2;
        }
        cc.hub = TileXY{static_cast<std::int32_t>(hx / static_cast<std::int64_t>(cc.houses.size())),
                        static_cast<std::int32_t>(hy / static_cast<std::int64_t>(cc.houses.size()))};
    } else if (flat_cnt > 0) {
        cc.hub = TileXY{static_cast<std::int32_t>(sum_x / flat_cnt),
                        static_cast<std::int32_t>(sum_y / flat_cnt)};
    } else if (cc.kontor != nullptr) {
        cc.hub = TileXY{cc.kontor->x, cc.kontor->y};
    }

    if (cc.kontor != nullptr) {
        cc.grid_origin = TileXY{cc.kontor->x, cc.kontor->y};
    } else {
        cc.grid_origin = cc.hub;
    }
    if (tc.ai_improved) {
        const TileXY anchor =
            cc.kontor != nullptr
                ? TileXY{cc.kontor->x, cc.kontor->y}
                : (!cc.markets.empty() ? TileXY{cc.markets[0]->x, cc.markets[0]->y} : cc.hub);
        const bool plaza_hits_rival = [&]() {
            if (cache == nullptr || !cache->town_plan.valid || isl.cities.size() < 2u) {
                return false;
            }
            const Slot cidx =
                isl.tile_index(cache->town_plan.civic_x, cache->town_plan.civic_y);
            if (cidx == kNoSlot) {
                return false;
            }
            const std::uint32_t o = isl.tiles.owner(cidx);
            return o != tc.cfg.neutral_owner && o != city.number.v;
        }();
        if (cache != nullptr && cache->town_plan.valid && !plaza_hits_rival &&
            cache->town_plan.terrain == isl.terrain && cache->town_plan.anchor_x == anchor.x &&
            cache->town_plan.anchor_y == anchor.y) {
            cc.town_plan.civic_center = TileXY{cache->town_plan.civic_x, cache->town_plan.civic_y};
            cc.town_plan.plaza = cache->town_plan.plaza;
            cc.town_plan.north_y0 = cache->town_plan.north_y0;
            cc.town_plan.north_y1 = cache->town_plan.north_y1;
            cc.town_plan.core_y0 = cache->town_plan.core_y0;
            cc.town_plan.core_y1 = cache->town_plan.core_y1;
            cc.town_plan.south_y0 = cache->town_plan.south_y0;
            cc.town_plan.south_y1 = cache->town_plan.south_y1;
        } else {
            cc.town_plan = ai_compute_town_plan(isl, tc.types, anchor, city.number.v,
                                                tc.cfg.neutral_owner);
            if (cache != nullptr) {
                cache->town_plan.terrain = isl.terrain;
                cache->town_plan.anchor_x = anchor.x;
                cache->town_plan.anchor_y = anchor.y;
                cache->town_plan.civic_x = cc.town_plan.civic_center.x;
                cache->town_plan.civic_y = cc.town_plan.civic_center.y;
                cache->town_plan.plaza = cc.town_plan.plaza;
                cache->town_plan.north_y0 = cc.town_plan.north_y0;
                cache->town_plan.north_y1 = cc.town_plan.north_y1;
                cache->town_plan.core_y0 = cc.town_plan.core_y0;
                cache->town_plan.core_y1 = cc.town_plan.core_y1;
                cache->town_plan.south_y0 = cc.town_plan.south_y0;
                cache->town_plan.south_y1 = cc.town_plan.south_y1;
                cache->town_plan.valid = true;
            }
        }
    }
    if (tc.ai_improved) {
        build_kontor_land(cc, tc);
    }
    return cc;
}

// The service reach is Chebyshev. A group can share a site iff it fits in a square of
// side 2 * reach. Centre the search on its average, clamped to the intersection of all
// members' service squares so a dense row cannot push the last house out of reach.
void UncoveredResult::choose_district() {
    if (houses.empty()) {
        return;
    }
    const auto diameter = reach + reach;
    auto bounds = [](const std::vector<TileXY>& group) {
        TileXY lo = group.front(), hi = lo;
        std::int64_t sx = 0, sy = 0;
        for (const TileXY p : group) {
            lo.x = std::min(lo.x, p.x);
            lo.y = std::min(lo.y, p.y);
            hi.x = std::max(hi.x, p.x);
            hi.y = std::max(hi.y, p.y);
            sx += p.x;
            sy += p.y;
        }
        const auto n = static_cast<std::int64_t>(group.size());
        return std::tuple{lo, hi, TileXY{static_cast<std::int32_t>(sx / n),
                                        static_cast<std::int32_t>(sy / n)}};
    };
    auto [lo, hi, mean] = bounds(houses);
    if (hi.x - lo.x > diameter || hi.y - lo.y > diameter) {
        // Sweep one vertical window per distinct left edge, then slide along y.
        // Spatial order breaks ties independently of the order in the city index.
        std::vector<std::int32_t> edges;
        edges.reserve(houses.size());
        for (const TileXY p : houses) {
            edges.push_back(p.x);
        }
        std::sort(edges.begin(), edges.end());
        edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
        std::sort(houses.begin(), houses.end(), [](TileXY a, TileXY b) {
            return std::tie(a.y, a.x) < std::tie(b.y, b.x);
        });
        // Inherited cities can exceed the normal AI cap. Sample their sorted edges
        // deterministically, retaining every house when measuring the actual coverage.
        const std::size_t step = (edges.size() - 1u) / kAiMaxCityHouses + 1u;
        std::vector<TileXY> strip;
        strip.reserve(houses.size());
        std::size_t best = 0;
        TileXY origin{};
        for (std::size_t i = 0; i < edges.size(); i += step) {
            strip.clear();
            std::size_t start = 0;
            for (const TileXY p : houses) {
                if (p.x < edges[i] || p.x - edges[i] > diameter) {
                    continue;
                }
                strip.push_back(p);
                while (p.y - strip[start].y > diameter) {
                    ++start;
                }
                if (strip.size() - start > best) {
                    best = strip.size() - start;
                    origin = TileXY{edges[i], strip[start].y};
                }
            }
        }
        strip.clear();
        for (const TileXY p : houses) {
            if (p.x >= origin.x && p.x - origin.x <= diameter &&
                p.y >= origin.y && p.y - origin.y <= diameter) {
                strip.push_back(p);
            }
        }
        std::tie(lo, hi, mean) = bounds(strip);
    }
    centroid = TileXY{std::clamp(mean.x, hi.x - reach, lo.x + reach),
                      std::clamp(mean.y, hi.y - reach, lo.y + reach)};
}

std::uint32_t UncoveredResult::covered_at(TileXY center) const {
    return static_cast<std::uint32_t>(std::count_if(houses.begin(), houses.end(), [&](TileXY p) {
        return std::abs(center.x - p.x) <= reach && std::abs(center.y - p.y) <= reach;
    }));
}

UncoveredResult find_uncovered_houses_for_type(const CityCensus& cc, const TickContext& tc,
                                               std::uint32_t supplier_tid,
                                               std::uint32_t alt_tid,
                                               std::int32_t max_cheb) {
    UncoveredResult res;
    if (cc.houses.empty() || cc.city == nullptr) {
        return res;
    }
    std::vector<TileXY> suppliers;
    for (const auto& list : cc.city->index.lists) {
        for (const auto& slot : list.slots) {
            if (!slot.has_value()) {
                continue;
            }
            const bool match =
                slot->type.v == supplier_tid || (alt_tid != 0u && slot->type.v == alt_tid) ||
                (supplier_tid == kTypeSchool &&
                 (slot->type.v == kAiUpgradeRewriteSchoolId || slot->type.v == kTypeUniversity)) ||
                (supplier_tid == kTypeUniversity && slot->type.v == kAiUpgradeRewriteSchoolId);
            if (match) {
                const BuildingType* bt = tc.types.find(slot->type);
                const auto [fw, fh] = bt != nullptr ? footprint(*bt, slot->rotation)
                                                    : std::pair<std::uint32_t, std::uint32_t>{1, 1};
                suppliers.push_back(TileXY{slot->x + static_cast<std::int32_t>(fw / 2),
                                           slot->y + static_cast<std::int32_t>(fh / 2)});
            }
        }
    }
    std::vector<TileXY> uncovered;
    for (const Building* h : cc.houses) {
        const std::int32_t hx = h->x + 2;
        const std::int32_t hy = h->y + 2;
        bool covered = false;
        for (const TileXY& sp : suppliers) {
            if (std::max(std::abs(hx - sp.x), std::abs(hy - sp.y)) <= max_cheb) {
                covered = true;
                break;
            }
        }
        if (!covered) {
            uncovered.push_back(TileXY{hx, hy});
        }
    }
    res.uncovered_count = static_cast<std::uint32_t>(uncovered.size());
    if (tc.ai_improved) {
        res.houses = std::move(uncovered);
        res.reach = max_cheb;
        res.choose_district();
    } else if (!uncovered.empty()) {
        // Cluster around the first uncovered house so two distant districts never average into
        // empty no-man's-land outside `max_cheb` of both! (L-infinity ball is convex -> centroid
        // is guaranteed within `max_cheb` of `anchor`.)
        const TileXY anchor = uncovered[0];
        std::int64_t sx = 0, sy = 0, cnt = 0;
        for (const TileXY& u : uncovered) {
            if (std::max(std::abs(u.x - anchor.x), std::abs(u.y - anchor.y)) <= max_cheb) {
                sx += u.x;
                sy += u.y;
                ++cnt;
            }
        }
        res.centroid = TileXY{static_cast<std::int32_t>(sx / cnt),
                              static_cast<std::int32_t>(sy / cnt)};
    }
    return res;
}

} // namespace anno::sim::ai_detail
