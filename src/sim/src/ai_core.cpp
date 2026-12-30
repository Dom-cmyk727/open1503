// Shared helpers of the computer players: goods, ores, docks, sites, roads, terrain counts.
// Part of the computer-player engine (ai_engine.cpp); ai_internal.hpp holds what
// the parts share.
#include "ai_internal.hpp"

#include <anno/sim/hunting.hpp>

namespace anno::sim::ai_detail {

AiProfileWeights ai_profile_weights(const AiProfile& prof) {
    AiProfileWeights w;
    const std::uint32_t typ = std::min<std::uint32_t>(prof.typ, kAiProfileTypMax);
    const std::int64_t pct_delta =
        (static_cast<std::int64_t>(prof.prozente) - kAiProzenteNeutral) * kAiProzenteCushionStepPct;
    const std::int64_t cushion_pct = std::clamp<std::int64_t>(
        static_cast<std::int64_t>(kAiPercent) + pct_delta, kAiProzenteCushionMinPct,
        kAiProzenteCushionMaxPct);
    w.budget_cushion =
        kAiBudgetCushion * cushion_pct / static_cast<std::int64_t>(kAiPercent);
    w.first_colony_min_gold =
        kAiProfileColonyGoldBase - static_cast<std::int64_t>(typ) * kAiProfileColonyGoldTypStep;
    w.settler_house_bonus =
        typ <= kAiProfileTraderTypMax ? (kAiProfileTraderTypMax - typ + 1u) * kAiProfileHouseBonusStep
                                      : 0u;
    w.spare_traders =
        prof.transport >= kAiProfileTransportHigh ? kAiProfileSpareTradersHigh
                                                  : kAiProfileSpareTradersLow;
    w.foreign_trade_eager = (prof.handel & 1u) != 0u && prof.transport >= kAiProfileTransportHigh;
    if (prof.kampftyp >= kAiProfileKampfWarshipHigh) {
        w.want_warships = kAiProfileWarshipsHigh;
        w.loss_tolerance = kAiProfileLossTolHigh;
    } else if (prof.kampftyp >= kAiProfileKampfWarshipMed) {
        w.want_warships = kAiProfileWarshipsMed;
        w.loss_tolerance = kAiProfileLossTolMed;
    } else if (prof.kampftyp >= 1u) {
        w.want_warships = kAiProfileWarshipsLow;
        w.loss_tolerance = kAiProfileLossTolLow;
    } else {
        w.want_warships = 0u;
        w.loss_tolerance = kAiProfileLossTolLow;
    }
    w.want_cannon_towers =
        prof.kampftyp >= kAiProfileKampfCannonTowerTwo
            ? kAiProfileWarshipsMed
            : (prof.kampftyp >= kAiProfileKampfCannonTowerMin ? 1u : 0u);
    w.war_min_warships = kAiProfileWarMinShipsDefault;
    w.sell_keep_tons = kAiSellKeepBaseTons +
                       static_cast<std::uint32_t>(prof.lager) * kAiBuyLagerStepTons;
    w.grudge_ticks =
        (kAiProfileGrudgeBaseMin + static_cast<std::uint64_t>(typ) * kAiProfileGrudgeTypStepMin) *
        kTicksPerMinute;
    w.trade_earliest_ticks =
        (kAiProfileTradeEarliestBaseMin +
         static_cast<std::uint64_t>(typ) * kAiProfileTradeEarliestTypStepMin) *
        kTicksPerMinute;
    w.peace_eager = typ <= kAiProfileTraderTypMax;
    w.peace_accept_trust = w.peace_eager ? kAiPeaceAcceptTraderTrust : kAiPeaceAcceptWarlordTrust;
    w.trade_accept_trust =
        kAiTradeAcceptBaseTrust + static_cast<std::int32_t>(typ) * kAiTradeAcceptTypStep;
    w.alliance_accept_trust =
        kAiAllianceAcceptBaseTrust + static_cast<std::int32_t>(typ) * kAiAllianceAcceptTypStep;
    w.trade_propose_trust =
        kAiTradeProposeBaseTrust + static_cast<std::int32_t>(typ) * kAiTradeProposeTypStep;
    w.can_declare_war = typ >= kAiProfileWarlordTypMin &&
                        prof.kampftyp >= kAiProfileKampfWarshipHigh;
    return w;
}

// Fallback base trade prices (gold/ton) when a synthetic test registry lacks BGruppen prices
std::uint32_t fallback_goods_price(GoodsId g) {
    switch (g) {
    case kGoodsWood: return 22u;
    case kGoodsFood: return 28u;
    case kGoodsCloth: return 42u;
    case kGoodsLeather: return 48u;
    case kGoodsAlcohol: return 45u;
    case kGoodsSalt: return 40u;
    case kGoodsBricks: return 32u;
    case kGoodsTools: return 72u;
    case kGoodsIron: return 65u;
    case kGoodsRopes: return 45u;
    case kGoodsSpices: return 75u;
    case kGoodsTobacco: return 70u;
    case kGoodsLampOil: return 80u;
    case kGoodsSilkCloth: return 95u;
    case kGoodsClothing: return 90u;
    case kGoodsPelts: return 65u;
    case kGoodsWine: return 85u;
    case kGoodsHerbs: return 55u;
    case kGoodsJewelry: return 140u;
    case kGoodsMarble: return 90u;
    default: return 40u;
    }
}

void emit_trace(AiTraceSink* sink, std::uint64_t tick, PlayerId pl, CityRef city,
                const char* task, std::uint32_t detail_id, std::int32_t x,
                std::int32_t y, const char* note) {
    if (sink != nullptr && sink->emit != nullptr) {
        sink->emit(sink->user, AiTraceRecord{tick, pl, city, task, detail_id, x, y, note});
    }
}

std::uint64_t det_mix(std::uint64_t a, std::uint64_t b, std::uint64_t c) {
    std::uint64_t x = a * 0x9E3779B97F4A7C15ULL ^ (b + 0xBF58476D1CE4E5B9ULL) ^ (c << 17);
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

bool is_human_or_ai_kind(std::uint32_t kind) {
    return kind == 8u || kind == 11u || kind == 12u || kind == 13u;
}

bool is_kontor_type(std::uint32_t tid) {
    return tid == kTypeKontor || tid == kTypeKontorMid || tid == kTypeKontorLarge;
}

bool is_market_type(std::uint32_t tid) {
    return tid == kTypeMarket || tid == kTypeMarketMid || tid == 1305u;
}

bool is_warship_kind(std::uint32_t kind) {
    return kind == kFigLargeWarship || kind == kFigSmallWarship || kind == kFigMedWarship ||
           kind == kFigPirate1 || kind == kFigPirate2;
}

bool ship_sighted_by(const SerialWorld& sw, PlayerId pl, const std::vector<CityCensus>& my_cities,
                     const Figure& other_ship) {
    const std::int64_t ox = other_ship.pos.x >> kAiFixedPosTileShift;
    const std::int64_t oy = other_ship.pos.y >> kAiFixedPosTileShift;
    const std::int64_t r2 =
        static_cast<std::int64_t>(kAiShipSightRangeTiles) * kAiShipSightRangeTiles;
    for (const CityCensus& cc : my_cities) {
        const std::int64_t cx = cc.kontor != nullptr ? cc.kontor->x : cc.hub.x;
        const std::int64_t cy = cc.kontor != nullptr ? cc.kontor->y : cc.hub.y;
        const std::int64_t dx = ox - cx;
        const std::int64_t dy = oy - cy;
        if (dx * dx + dy * dy <= r2) {
            return true;
        }
    }
    for (const Slot si : sw.figures().ship_slots) {
        const auto& sl = sw.figures().list.slots[si];
        if (!sl.has_value() || sl->expiry_stamp.has_value() || sl->parent.valid() ||
            !sl->nav.has_value() || sl->owner != pl) {
            continue;
        }
        const std::int64_t dx = ox - (sl->pos.x >> kAiFixedPosTileShift);
        const std::int64_t dy = oy - (sl->pos.y >> kAiFixedPosTileShift);
        if (dx * dx + dy * dy <= r2) {
            return true;
        }
    }
    return false;
}

const Relation* find_relation(const Player& p, PlayerId other) {
    auto it = std::lower_bound(p.relations.begin(), p.relations.end(), other,
                               [](const Relation& r, PlayerId id) { return r.other < id; });
    if (it != p.relations.end() && it->other == other) {
        return &*it;
    }
    return nullptr;
}

std::uint32_t crop_tile_for_good(GoodsId crop_good) {
    switch (crop_good) {
    case kCropGrain: return kTypeGrainCrop;
    case kCropTobacco: return kTypeTobaccoCrop;
    case kCropSpices: return kTypeSpiceCrop;
    case kCropFlax: return kTypeHempCrop;
    case kCropSugar: return kTypeSugarCrop;
    case kCropCotton: return kTypeCottonCrop;
    case kCropWine: return kTypeWineCrop;
    case kCropHops: return kTypeHopsCrop;
    case kCropSilk: return kTypeSilkCrop;
    case kCropIndigo: return kTypeIndigoCrop;
    case kCropHerbs: return kTypeHerbCrop;
    case 68u: return kTypePotatoCrop; // KARTOFFEL (0x44)
    // Trees (kCropTrees = BAUM) have separate climate species per zone (pine, broadleaf, palm);
    // never restrict them to kTypeForestTile (104/105), which is one climate variant only.
    default: return 0u;
    }
}

bool island_has_crop(const Island& isl, const TypeRegistry& types, GoodsId crop_good) {
    // Mirror apply.cpp / site::crop_dry (site_checks.cpp): shipped .sze ANBAU lists often include
    // all 13 crops on Nord/Steppe islands, so enforce the planted crop's ripe tile KLIMA bitmask
    // (head_raw[0x13]). Look up the exact planted tile rather than scanning all prodtype 225..227
    // objects, because unplantable wild trees (753 TABAKBAUM 0x7c, 757 GEWUERZBAUM 0x7f) carry
    // permissive masks no plantation can plant.
    const std::uint32_t crop_tid = crop_tile_for_good(crop_good);
    if (crop_tid != 0u) {
        const BuildingType* ripe = types.find(TypeId{crop_tid + 1u});
        if (ripe == nullptr) {
            ripe = types.find(TypeId{crop_tid});
        }
        if (ripe != nullptr && ripe->head_raw.size() > 0x13u && ripe->head_raw[0x13] != 0u) {
            if (isl.climate >= 8u || (ripe->head_raw[0x13] & (1u << isl.climate)) == 0u) {
                return false;
            }
        }
    }
    if (isl.crops.empty()) {
        return true; // synthetic test islands without ANBAU record
    }
    return std::binary_search(isl.crops.begin(), isl.crops.end(), crop_good);
}

bool ore_is_salt(const TypeRegistry& types, const OreObject& ore) {
    const FigureType* ft = types.find_figure_type(ore.type);
    if (ft != nullptr && ft->ware.find("SALZ") != std::string::npos) {
        return true;
    }
    return ore.type == 1538u || ore.type == 1562u;
}

bool ore_is_iron(const TypeRegistry& types, const OreObject& ore) {
    const FigureType* ft = types.find_figure_type(ore.type);
    if (ft != nullptr && ft->ware.find("EISEN") != std::string::npos) {
        return true;
    }
    return ore.type == 1560u || ore.type == 1661u;
}

bool ore_is_gold(const TypeRegistry& types, const OreObject& ore) {
    const FigureType* ft = types.find_figure_type(ore.type);
    if (ft != nullptr && ft->ware.find("GOLD") != std::string::npos) {
        return true;
    }
    return ore.type == kAiOreTypeGold;
}

bool ore_is_gems(const TypeRegistry& types, const OreObject& ore) {
    const FigureType* ft = types.find_figure_type(ore.type);
    if (ft != nullptr && ft->ware.find("EDELSTEIN") != std::string::npos) {
        return true;
    }
    return ore.type == kAiOreTypeGems;
}

bool ore_matches_mine(const TypeRegistry& types, const OreObject& ore, const BuildingType& bt) {
    if (bt.cls != RuntimeClass::Mine) {
        return false;
    }
    const FigureType* ft = types.find_figure_type(ore.type);
    if (ft != nullptr && !bt.prod.outputs.empty() && ft->bewohntype == kAiOreBewohnType &&
        ft->ware == bt.prod.outputs[0]) {
        return true;
    }
    const GoodsId out = bt.output_goods.empty() ? GoodsId{0} : bt.output_goods[0];
    if (out == kGoodsSaltOre) {
        return bt.id.v == kTypeSaltMine && ore_is_salt(types, ore);
    }
    if (out == kGoodsIronOre) {
        return bt.id.v != kTypeSaltMine && ore_is_iron(types, ore);
    }
    if (out == kGoodsGold) {
        return ore_is_gold(types, ore);
    }
    if (out == kGoodsGems) {
        return ore_is_gems(types, ore);
    }
    return false;
}

bool island_has_mountain(const Island& isl) {
    if (isl.terrain == nullptr || isl.terrain->height.empty()) {
        return true; // synthetic test island without height grid
    }
    for (const std::uint8_t h : isl.terrain->height) {
        if (h >= kAiQuarryMountainHeight) {
            return true;
        }
    }
    return false;
}

bool island_has_ore(const Island& isl, const TypeRegistry& types, bool salt) {
    for (const OreObject& o : isl.ore_objects) {
        if (salt ? ore_is_salt(types, o) : ore_is_iron(types, o)) {
            return true;
        }
    }
    return false;
}

bool island_has_undiscovered_ore(const Island& isl, PlayerId pl) {
    for (const OreObject& o : isl.ore_objects) {
        if (!std::binary_search(o.discovered.begin(), o.discovered.end(), pl)) {
            return true;
        }
    }
    return false;
}

bool colony_needs_ore_market(const CityCensus& cc, const TickContext& tc, PlayerId owner) {
    if (cc.island == nullptr || cc.city == nullptr) {
        return false;
    }
    for (const OreObject& ore : cc.island->ore_objects) {
        if (!std::binary_search(ore.discovered.begin(), ore.discovered.end(), owner)) {
            continue;
        }
        const Slot oidx = cc.island->tile_index(ore.x, ore.y);
        if (oidx == kNoSlot) {
            continue;
        }
        const bool unowned = cc.island->tiles.owner(oidx) == tc.cfg.neutral_owner;
        const bool covered = std::any_of(cc.markets.begin(), cc.markets.end(), [&](const Building* m) {
            return std::max(std::abs(ore.x - m->x), std::abs(ore.y - m->y)) <=
                   kAiColonyOreCoverRadius;
        });
        if (unowned || !covered) {
            return true;
        }
    }
    return false;
}

std::vector<const Island*> collect_island_ptrs(const TickContext& tc, const SerialWorld& sw) {
    std::vector<const Island*> ptrs;
    ptrs.reserve(tc.islands.count());
    for (std::uint32_t i = 0; i < tc.islands.count(); ++i) {
        ptrs.push_back(sw.island(IslandId{i}));
    }
    return ptrs;
}

namespace {

/// Exact mirror of ShipCargo's `city_owns_outline_tile` so docking never rejects OutOfRange.
bool city_owns_outline_tile(const Island& island, std::uint32_t city_number, std::int64_t tx,
                            std::int64_t ty, const CargoRules& cargo) {
    const auto& half = cargo.dock_half_widths;
    for (std::size_t k = 0; k < half.size(); ++k) {
        const std::int64_t wk = half[k];
        const std::int64_t kk = static_cast<std::int64_t>(k);
        const std::int64_t xs[4] = {tx - wk, tx + wk, tx - wk, tx + wk};
        const std::int64_t ys[4] = {ty - kk, ty - kk, ty + kk, ty + kk};
        for (int i = 0; i < 4; ++i) {
            const Slot idx = island.tile_index(static_cast<std::int32_t>(xs[i]),
                                               static_cast<std::int32_t>(ys[i]));
            if (idx != kNoSlot && island.tiles.owner(idx) == city_number) {
                return true;
            }
        }
    }
    return false;
}

} // namespace

bool ship_in_warehouse_dock_range(const Island& island, const City& city, const Building& wh,
                                  const BuildingType& wht, const CargoRules& cargo,
                                  FixedPos ship_pos) {
    const std::int64_t tx = ship_pos.x >> 8;
    const std::int64_t ty = ship_pos.y >> 8;
    const auto [fw, fh] = footprint(wht, wh.rotation);
    return ShipCargo::footprint_in_range(tx, ty, wh.x, wh.y, fw, fh, cargo) &&
           city_owns_outline_tile(island, city.number.v, tx, ty, cargo);
}

/// Finds a guaranteed navigable water tile that satisfies BOTH `ShipCargo::footprint_in_range` and
/// `city_owns_outline_tile` (fixing the dock-range vs unload deadlock permanently!).
std::optional<TileXY> find_kontor_water_dock(const Island& island, const City& city,
                                             const Building& wh, const BuildingType& wht,
                                             const WorldTileSource& wts, const TypeRegistry& types,
                                             const CargoRules& cargo,
                                             const WorldSettings& settings, FixedPos prefer_near,
                                             bool use_prefer, const FigureRegistry* figures,
                                             FigureId ignore_ship,
                                             const std::vector<TileXY>* extra_occupied) {
    const auto [fw, fh] = footprint(wht, wh.rotation);
    const std::int32_t rad =
        static_cast<std::int32_t>(cargo.dock_half_widths.size()) + 1;
    const std::int32_t ww = static_cast<std::int32_t>(settings.world_width);
    const std::int32_t wh_lim = static_cast<std::int32_t>(settings.world_height);
    std::optional<TileXY> best;
    std::int64_t best_score = std::numeric_limits<std::int64_t>::min();

    // Both the hull and its destination independently penalize a dock, even if they coincide.
    // Collect them once per port from the ship index. A ship in a distant cell may be heading
    // here, so filter by its two positions separately. This avoids visiting every land figure
    // for every candidate tile of every port on a Free Trader turn.
    std::vector<TileXY> occupied;
    if (figures != nullptr) {
        auto consider = [&](std::int32_t x, std::int32_t y) {
            const auto pad = rad + kAiDockShipClearTiles - 1;
            if (x >= wh.x - pad && x <= wh.x + static_cast<std::int32_t>(fw) + pad &&
                y >= wh.y - pad && y <= wh.y + static_cast<std::int32_t>(fh) + pad) {
                occupied.push_back({x, y});
            }
        };
        for (const auto& cell : figures->ship_cells) {
            for (const FigureId id : cell.second) {
                const Figure* ship = find_figure(*figures, id);
                if (ship == nullptr || ship->expiry_stamp || ship->parent.valid() || !ship->nav ||
                    ship->id == ignore_ship || (ship->state_word & kShipOnStocksState) != 0u) {
                    continue;
                }
                consider(ship->pos.x >> 8, ship->pos.y >> 8);
                if (const auto& order = ship->nav->order) {
                    consider(order->target_x_q8 >> 8, order->target_y_q8 >> 8);
                }
            }
        }
    }

    if (extra_occupied != nullptr) {
        for (const TileXY& p : *extra_occupied) {
            occupied.push_back(p);
        }
    }

    for (std::int32_t wy = wh.y - rad; wy <= wh.y + static_cast<std::int32_t>(fh) + rad; ++wy) {
        for (std::int32_t wx = wh.x - rad; wx <= wh.x + static_cast<std::int32_t>(fw) + rad;
             ++wx) {
            if (wx < 2 || wy < 2 || wx + 2 >= ww || wy + 2 >= wh_lim) {
                continue;
            }
            if (!wts.tile_is_water(wx, wy)) {
                continue;
            }
            if (!ShipCargo::footprint_in_range(wx, wy, wh.x, wh.y, fw, fh, cargo)) {
                continue;
            }
            if (!city_owns_outline_tile(island, city.number.v, wx, wy, cargo)) {
                continue;
            }
            // Score by open water neighbors (3x3 clear water preferred so ships never clip shore!)
            int water_nbrs = 0;
            for (int ny = -2; ny <= 2; ++ny) {
                for (int nx = -2; nx <= 2; ++nx) {
                    if (wts.tile_is_water(wx + nx, wy + ny)) {
                        ++water_nbrs;
                    }
                }
            }
            if (water_nbrs < 5) {
                continue;
            }
            std::int64_t score = static_cast<std::int64_t>(water_nbrs) * 200;
            for (const TileXY p : occupied) {
                if (std::max(std::abs(p.x - wx), std::abs(p.y - wy)) < kAiDockShipClearTiles) {
                    score -= kAiDockOccupiedPenalty;
                }
            }
            // Prefer open Kontor frontage over water tiles directly nose-first against an
            // adjacent Whaler or Shipyard pier.
            for (const auto& list : city.index.lists) {
                for (const auto& bsl : list.slots) {
                    if (!bsl || bsl->id == wh.id) {
                        continue;
                    }
                    const BuildingType* bbt = types.find(bsl->type);
                    if (bbt == nullptr || (bbt->cls != RuntimeClass::Whaler &&
                                           bbt->id.v != kTypeSmallShipyard &&
                                           bbt->id.v != kTypeLargeShipyard)) {
                        continue;
                    }
                    const auto [bfw, bfh] = footprint(*bbt, bsl->rotation);
                    const std::int32_t nx =
                        std::clamp(wx, bsl->x, bsl->x + static_cast<std::int32_t>(bfw) - 1);
                    const std::int32_t ny =
                        std::clamp(wy, bsl->y, bsl->y + static_cast<std::int32_t>(bfh) - 1);
                    if (std::max(std::abs(wx - nx), std::abs(wy - ny)) <= 2) {
                        score -= 1500;
                    }
                }
            }
            if (use_prefer) {
                const std::int64_t dx = wx - (prefer_near.x >> 8);
                const std::int64_t dy = wy - (prefer_near.y >> 8);
                score -= (dx * dx + dy * dy);
            }
            if (score > best_score) {
                best_score = score;
                best = TileXY{wx, wy};
            }
        }
    }
    return best;
}

std::optional<TileXY> find_kontor_water_dock(const Island& island, const City& city,
                                             const Building& wh, const BuildingType& wht,
                                             const WorldTileSource& wts, const TickContext& tc,
                                             FixedPos prefer_near, bool use_prefer,
                                             const FigureRegistry* figures,
                                             FigureId ignore_ship,
                                             const std::vector<TileXY>* extra_occupied) {
    return find_kontor_water_dock(island, city, wh, wht, wts, tc.types, tc.rules.cargo, tc.settings,
                                  prefer_near, use_prefer, figures, ignore_ship, extra_occupied);
}

/// Finds a navigable open-ocean water tile within `<= 5` tiles of a proposed (unfounded) Kontor
/// footprint (verifying a clear water ray past `island.rect()` so inland coves/lagoons are never
/// picked as unreachable approach docks).
std::optional<TileXY> find_unfounded_shore_approach(const Island& island, std::int32_t orig_x,
                                                    std::int32_t orig_y, std::uint32_t fw,
                                                    std::uint32_t fh, const WorldTileSource& wts,
                                                    const TickContext& tc) {
    const std::int32_t ww = static_cast<std::int32_t>(tc.settings.world_width);
    const std::int32_t wh = static_cast<std::int32_t>(tc.settings.world_height);
    const TileRect ir = island.rect();
    const std::int32_t rx1 = ir.x0 + static_cast<std::int32_t>(ir.w);
    const std::int32_t ry1 = ir.y0 + static_cast<std::int32_t>(ir.h);
    auto open_sea_ray = [&](std::int32_t sx, std::int32_t sy) {
        static constexpr std::int32_t kDirs[8][2] = {
            {1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {1, -1}, {-1, 1}, {-1, -1}};
        for (const auto& d : kDirs) {
            std::int32_t x = sx;
            std::int32_t y = sy;
            bool clear = true;
            while (x >= ir.x0 && x < rx1 && y >= ir.y0 && y < ry1) {
                if (x < 2 || y < 2 || x + 2 >= ww || y + 2 >= wh || !wts.tile_is_water(x, y)) {
                    clear = false;
                    break;
                }
                x += d[0];
                y += d[1];
            }
            if (clear) {
                return true;
            }
        }
        return false;
    };
    std::optional<TileXY> best;
    int best_nbrs = -1;
    for (std::int32_t wy = orig_y - 5; wy <= orig_y + static_cast<std::int32_t>(fh) + 5; ++wy) {
        for (std::int32_t wx = orig_x - 5; wx <= orig_x + static_cast<std::int32_t>(fw) + 5; ++wx) {
            if (wx < 2 || wy < 2 || wx + 2 >= ww || wy + 2 >= wh) {
                continue;
            }
            if (!wts.tile_is_water(wx, wy)) {
                continue;
            }
            if (!ShipCargo::footprint_in_range(wx, wy, orig_x, orig_y, fw, fh, tc.rules.cargo)) {
                continue;
            }
            int nbrs = 0;
            for (int dy = -2; dy <= 2; ++dy) {
                for (int dx = -2; dx <= 2; ++dx) {
                    if (wts.tile_is_water(wx + dx, wy + dy)) {
                        ++nbrs;
                    }
                }
            }
            if (nbrs > best_nbrs && nbrs >= 10 && open_sea_ray(wx, wy)) {
                best_nbrs = nbrs;
                best = TileXY{wx, wy};
            }
        }
    }
    return best;
}

bool tile_has_any_building(const Island& isl, std::uint64_t idx) {
    for (const auto& grid : isl.cache.grids) {
        if (idx < grid.size() && grid[static_cast<std::size_t>(idx)] != 0u) {
            return true;
        }
    }
    return false;
}

PlacementParams make_ai_placement_params(const Rules& rules) {
    PlacementParams p;
    p.road_require_land_level = rules.road_require_land_level;
    p.road_preserve_nonroad_pieces = rules.road_preserve_nonroad_pieces;
    p.allow_road_piers = rules.forestry_claim_hygiene;
    if (rules.forestry_claim_hygiene) {
        p.mountain_wares.push_back("GOLD");
        p.mountain_wares.push_back("EDELSTEINE");
    }
    return p;
}

bool can_afford_type(const Player& pl, const City& city, const BuildingType& bt,
                     std::int64_t gold_reserve, std::uint32_t wood_reserve_t,
                     std::uint32_t tools_reserve_t) {
    if (pl.free_build) {
        return true;
    }
    if (pl.money < static_cast<std::int64_t>(bt.cost_gold) + gold_reserve) {
        return false;
    }
    for (const CostEntry& ce : bt.cost_goods) {
        if (ce.goods >= city.stock.stock.size()) {
            return false;
        }
        std::uint32_t res_88 = 0;
        if (ce.goods == kGoodsWood) {
            res_88 = wood_reserve_t * kTon;
        } else if (ce.goods == kGoodsTools) {
            res_88 = tools_reserve_t * kTon;
        }
        if (city.stock.stock[ce.goods] < ce.amount_88 + res_88) {
            return false;
        }
    }
    return true;
}

bool is_any_road_type(const BuildingType& bt) {
    return is_land_road(bt) || is_road_family(bt) || (bt.flags_word & kRoadFlag) != 0u;
}

/// Exact site + ownership + occupancy + placement_rule validator (guarantees ZERO rejected builds!).
bool site_valid_for_build(const Island& isl, const City& city, const TickContext& tc,
                          const BuildingType& bt, std::int32_t x, std::int32_t y,
                          std::uint8_t rot) {
    const PlacementRecord rec{bt.id, x, y, rot, 0};
    const bool is_road = is_land_road(bt);
    const Reject owner_rej = is_road
                                 ? footprint_all_owned_rule(isl, tc.cfg, bt, rec, city.number)
                                 : footprint_owner_rule(isl, tc.cfg, bt, rec, city.number);
    if (owner_rej != Reject::None) {
        return false;
    }
    const auto [fw, fh] = footprint(bt, rot);
    for (std::uint32_t oy = 0; oy < fh; ++oy) {
        for (std::uint32_t ox = 0; ox < fw; ++ox) {
            const Slot idx = isl.tile_index(x + static_cast<std::int32_t>(ox),
                                            y + static_cast<std::int32_t>(oy));
            if (idx == kNoSlot || tile_has_any_building(isl, idx)) {
                return false;
            }
            if (is_road) {
                const std::uint32_t obj = isl.tiles.object(idx);
                if (obj != 0u) {
                    const BuildingType* ex = tc.types.find(TypeId{obj});
                    if (ex != nullptr && is_any_road_type(*ex)) {
                        return false; // already a road here (including shaped corner/T/end 2525..2528!)
                    }
                }
            }
        }
    }
    const PlacementParams pp = make_ai_placement_params(tc.rules);
    return placement_rule(isl, tc.types, bt, rec, pp).reject == Reject::None;
}

bool tile_is_road(const Island& isl, const TypeRegistry& types, std::int32_t wx, std::int32_t wy) {
    const Slot idx = isl.tile_index(wx, wy);
    if (idx == kNoSlot) {
        return false;
    }
    const std::uint32_t obj = isl.tiles.object(idx);
    if (obj == 0u) {
        return false;
    }
    const BuildingType* bt = types.find(TypeId{obj});
    return bt != nullptr && is_any_road_type(*bt);
}

bool footprint_touches_road(const Island& isl, const TypeRegistry& types, std::int32_t x,
                            std::int32_t y, std::uint32_t fw, std::uint32_t fh) {
    for (std::int32_t ox = 0; ox < static_cast<std::int32_t>(fw); ++ox) {
        if (tile_is_road(isl, types, x + ox, y - 1) ||
            tile_is_road(isl, types, x + ox, y + static_cast<std::int32_t>(fh))) {
            return true;
        }
    }
    for (std::int32_t oy = 0; oy < static_cast<std::int32_t>(fh); ++oy) {
        if (tile_is_road(isl, types, x - 1, y + oy) ||
            tile_is_road(isl, types, x + static_cast<std::int32_t>(fw), y + oy)) {
            return true;
        }
    }
    return false;
}

/// Counts how many owned tiles around `(x, y)` inside `rad` have `BAUM` trees (for Foresters) or
/// open flat soil (for plantations).
std::uint32_t count_forest_near(const Island& isl, const TypeRegistry& types, std::int32_t cx,
                                std::int32_t cy, std::int32_t rad,
                                std::optional<std::uint32_t> city_owner,
                                std::uint32_t neutral_owner,
                                std::optional<TileRect> excl_fp) {
    std::uint32_t trees = 0;
    for (std::int32_t dy = -rad; dy <= rad; ++dy) {
        for (std::int32_t dx = -rad; dx <= rad; ++dx) {
            const std::int32_t wx = cx + dx;
            const std::int32_t wy = cy + dy;
            if (excl_fp && wx >= excl_fp->x0 &&
                wx < excl_fp->x0 + static_cast<std::int32_t>(excl_fp->w) &&
                wy >= excl_fp->y0 &&
                wy < excl_fp->y0 + static_cast<std::int32_t>(excl_fp->h)) {
                continue;
            }
            const Slot idx = isl.tile_index(wx, wy);
            if (idx == kNoSlot) {
                continue;
            }
            if (city_owner) {
                const std::uint32_t o = isl.tiles.owner(idx);
                if (o != *city_owner && o != neutral_owner) {
                    continue;
                }
            }
            const std::uint32_t obj = isl.tiles.object(idx);
            if (obj == 0u) {
                continue;
            }
            const BuildingType* bt = types.find(TypeId{obj});
            if (bt != nullptr && is_hunt_tree(*bt, &types)) {
                ++trees;
            }
        }
    }
    return trees;
}

/// Counts tiles around `(cx, cy)` inside `rad` that yield `GRAS` (natural or regrowing meadow
/// tiles for Sheep Farms, Cattle Farms, and Small Farms — avoids placing pastures inside forests!).
std::uint32_t count_grass_near(const Island& isl, const TypeRegistry& types, std::int32_t cx,
                               std::int32_t cy, std::int32_t rad,
                               std::optional<std::uint32_t> city_owner,
                               std::uint32_t neutral_owner) {
    std::uint32_t grass = 0;
    for (std::int32_t dy = -rad; dy <= rad; ++dy) {
        for (std::int32_t dx = -rad; dx <= rad; ++dx) {
            const Slot idx = isl.tile_index(cx + dx, cy + dy);
            if (idx == kNoSlot) {
                continue;
            }
            if (city_owner) {
                const std::uint32_t o = isl.tiles.owner(idx);
                if (o != *city_owner && o != neutral_owner) {
                    continue;
                }
            }
            const std::uint32_t obj = isl.tiles.object(idx);
            if (obj == 0u) {
                continue;
            }
            const BuildingType* bt = types.find(TypeId{obj});
            if (bt != nullptr && !bt->output_goods.empty() && bt->output_goods[0] == kCropGrass) {
                ++grass;
            } else if (bt != nullptr && bt->prodtype == 226u) {
                const BuildingType* nxt = types.find(TypeId{obj + 1u});
                if (nxt != nullptr && !nxt->output_goods.empty() &&
                    nxt->output_goods[0] == kCropGrass) {
                    ++grass;
                }
            }
        }
    }
    return grass;
}

} // namespace anno::sim::ai_detail
