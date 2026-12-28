#include <algorithm>
#include <cstdlib>
#include <limits>

#include <anno/sim/site_checks.hpp>

#include "local_tiles.hpp"

namespace anno::sim::site {

namespace {

std::uint32_t group_of(std::uint32_t prodtype) {
    return ((prodtype - 1U) & ~0x1fU) + 1U;
}

std::int64_t centre_axis(std::int64_t click, std::uint32_t d) {
    // C truncating division: (d - 1) / 2 with d == 0 gives 0.
    const std::int64_t half = (std::int64_t{d} - 1) / 2;
    // half >= 0 (d == 0 gives 0): click - half cannot overflow when click >= half, and a
    // click below half clamps to 0 without subtracting.
    return click < half ? 0 : click - half;
}

} // namespace

Origin centred_origin(std::int64_t click_x, std::int64_t click_y, std::uint32_t footprint_w,
                      std::uint32_t footprint_h) {
    return {centre_axis(click_x, footprint_w), centre_axis(click_y, footprint_h)};
}

std::array<std::uint8_t, 4> rotation_trials(std::uint8_t first) {
    const auto r = static_cast<std::uint8_t>(first & 3U);
    return {r, static_cast<std::uint8_t>((r + 1U) & 3U), static_cast<std::uint8_t>((r + 2U) & 3U),
            static_cast<std::uint8_t>((r + 3U) & 3U)};
}

bool footprint_inside(const TileLayer& tiles, Origin origin, std::uint32_t w, std::uint32_t h) {
    return detail::local_origin(tiles, origin.x, origin.y, w, h).has_value();
}

bool within_range(std::int64_t click_x, std::int64_t click_y, FixedPos ship,
                  const DistanceRule& rule) {
    // click * 256 - ship must fit i64: |click| <= INT64_MAX / 512 leaves 2^62 for the product
    // and room for the 32-bit ship coordinate (a bound of the arithmetic, not of the rule).
    const std::int64_t click_limit = std::numeric_limits<std::int64_t>::max() / 512;
    if (click_x > click_limit || click_x < -click_limit || click_y > click_limit ||
        click_y < -click_limit) {
        return false;
    }
    // Truncation toward zero of (click - ship) in tiles; C++ integer division truncates.
    const std::int64_t dx = (click_x * 256 - std::int64_t{ship.x}) / 256;
    const std::int64_t dy = (click_y * 256 - std::int64_t{ship.y}) / 256;
    const std::int64_t max = rule.max_distance;
    if (dx > max || dx < -max || dy > max || dy < -max) {
        return false;
    }
    // trunc(sqrt(d2)) <= max  <=>  d2 <= max^2 + 2*max, a bound that fits u64 for every u32
    // max ((2^32-1)^2 + 2*(2^32-1) = 2^64-1). |dx|, |dy| <= max here, so a^2 <= bound and the
    // second comparison subtracts instead of adding (no wrap).
    const auto umax = static_cast<std::uint64_t>(max);
    const std::uint64_t bound = umax * umax + 2 * umax;
    const auto a = static_cast<std::uint64_t>(dx < 0 ? -dx : dx);
    const auto b = static_cast<std::uint64_t>(dy < 0 ? -dy : dy);
    const std::uint64_t a2 = a * a;
    return a2 <= bound && b * b <= bound - a2;
}

Ownership footprint_ownership(const TileLayer& tiles, std::uint32_t neutral_owner, Origin origin,
                              std::uint32_t w, std::uint32_t h) {
    const auto local = detail::local_origin(tiles, origin.x, origin.y, w, h);
    if (!local) {
        return Ownership::OutsideIsland;
    }
    for (std::uint32_t dy = 0; dy < h; ++dy) {
        for (std::uint32_t dx = 0; dx < w; ++dx) {
            const std::uint64_t idx = detail::local_index(tiles, local->lx + dx, local->ly + dy);
            if (tiles.owner(idx) != neutral_owner) {
                return Ownership::OwnedTile;
            }
        }
    }
    return Ownership::AllNeutral;
}

bool type_replaceable(const BuildingType& type) {
    // HEAD byte 0x2e bit 0 is bit 8 of the type word +0x14, read by slot
    // +0xd0. A record shorter than 0x2f bytes (a synthetic
    // type, or a short file record) is zero-filled by the original's reader, so the bit is 0.
    return type.head_raw.size() > 0x2e && (type.head_raw[0x2e] & 1U) != 0;
}

Compat overlap_with_existing(const BuildingType& placed, const BuildingType& existing) {
    // Type slot +0x6c with the flags the founding and the apply call pass
    // (bits 0x10000000 clear),
    // tools/placement_ref.py compat().
    if ((existing.flags_word & 0x20U) != 0) {
        return Compat::Compatible;
    }
    const std::uint32_t pg = group_of(placed.prodtype);
    const std::uint32_t pp = placed.prodtype;
    const std::uint32_t ep = existing.prodtype;
    const std::uint32_t eg = group_of(ep);
    const auto yes = [](bool b) { return b ? Compat::Compatible : Compat::Incompatible; };
    switch (pg) {
    case 0x81U:
        return yes((eg == 0xc1U || eg == 0x101U) && pp == 0x81U);
    case 1U:
    case 0x21U:
    case 0x61U:
        if (ep == pp && type_replaceable(existing)) {
            return Compat::Compatible;
        }
        if ((placed.flags_word & 0x10U) == 0) {
            return Compat::Incompatible;
        }
        return yes(eg == 0x141U);
    case 0xc1U:
        if (ep == 0xc6U) {
            return yes(pp == 0xc6U);
        }
        return yes(eg == 0xc1U);
    case 0x101U:
        return yes(eg == 0xc1U || eg == 0x101U);
    case 0x141U:
        return yes(eg == 0x141U);
    default:
        return Compat::Incompatible;
    }
}

Compat footprint_occupancy(const TileLayer& tiles, const TypeRegistry& types,
                           const BuildingType& placed, Origin origin, std::uint32_t w,
                           std::uint32_t h) {
    const auto local = detail::local_origin(tiles, origin.x, origin.y, w, h);
    if (!local) {
        return Compat::Unsupported;
    }
    Compat worst = Compat::Compatible;
    for (std::uint32_t dy = 0; dy < h; ++dy) {
        for (std::uint32_t dx = 0; dx < w; ++dx) {
            const std::uint64_t idx = detail::local_index(tiles, local->lx + dx, local->ly + dy);
            const std::uint32_t id = tiles.object(idx);
            if (id == 0) {
                continue;
            }
            const BuildingType* ex = types.find(TypeId{id});
            const Compat c =
                ex == nullptr ? Compat::Unsupported : overlap_with_existing(placed, *ex);
            if (c == Compat::Incompatible) {
                return Compat::Incompatible;
            }
            if (c == Compat::Unsupported) {
                worst = Compat::Unsupported;
            }
        }
    }
    return worst;
}

bool coast_class_supported(std::uint32_t flags_word) {
    return (flags_word & 0x7017U) == 0x2007U;
}

TerrainVerdict coast_height_check(const VertexGrid& grid, const BuildingType& type,
                                  std::uint8_t rotation, Origin origin) {
    if (!coast_class_supported(type.flags_word)) {
        return {TerrainResult::Unsupported, 0};
    }
    return coast_height_rule(type.width, type.height, rotation,
                             [&](std::uint64_t dx, std::uint64_t dy) {
                                 // dx, dy <= 2^32: refuse a sum that would overflow.
                                 const auto sx = static_cast<std::int64_t>(dx);
                                 const auto sy = static_cast<std::int64_t>(dy);
                                 if (origin.x > std::numeric_limits<std::int64_t>::max() - sx ||
                                     origin.y > std::numeric_limits<std::int64_t>::max() - sy) {
                                     return std::optional<std::uint8_t>{};
                                 }
                                 return grid.at(origin.x + sx, origin.y + sy);
                             });
}

bool mountain_helper_accepts(std::uint32_t w, std::uint32_t h,
                             std::span<const std::uint8_t> highmap, std::uint8_t rotation,
                             std::span<const std::uint8_t> window, std::uint32_t offset) {
    if (rotation > 3 || w == 0 || h == 0 || highmap.size() != std::size_t{4} * w * h) {
        return false;
    }
    const bool odd = (rotation & 1U) != 0;
    const std::int64_t ww = odd ? h : w, hh = odd ? w : h;
    const std::int64_t stride = ww + 1;
    if (window.size() != static_cast<std::size_t>(stride * (hh + 1))) {
        return false;
    }
    const std::int64_t rows = 2 * std::int64_t{h}, cols = 2 * std::int64_t{w};
    const std::int64_t off = offset & 0xffU;
    for (std::int64_t r = 0; r < rows; ++r) {
        for (std::int64_t c = 0; c < cols; ++c) {
            // sample point in quarter tiles (docs section 11)
            std::int64_t X = 0, Z = 0;
            switch (rotation) {
            case 0:
                X = 1 + 2 * c;
                Z = 1 + 2 * r;
                break;
            case 1:
                X = 1 + 2 * r;
                Z = 4 * std::int64_t{w} - 1 - 2 * c;
                break;
            case 2:
                X = 4 * std::int64_t{w} - 1 - 2 * c;
                Z = 4 * std::int64_t{h} - 1 - 2 * r;
                break;
            default:
                X = 4 * std::int64_t{h} - 1 - 2 * r;
                Z = 1 + 2 * c;
                break;
            }
            const std::int64_t x = X / 4, z = Z / 4;
            if (X <= 0 || Z <= 0 || x + 1 > ww || z + 1 > hh) {
                return false; // outside the window: cannot happen for a valid footprint
            }
            const auto at = [&](std::int64_t vx, std::int64_t vz) -> std::int64_t {
                return window[static_cast<std::size_t>(vz * stride + vx)];
            };
            const std::int64_t a = at(x, z), b = at(x + 1, z), cc = at(x, z + 1),
                               d = at(x + 1, z + 1);
            std::int64_t x4 = 0; // 4 x the interpolated height, an exact integer
            if (X % 4 == 1 && Z % 4 == 1) {
                x4 = 2 * a + b + cc;
            } else if (X % 4 == 3 && Z % 4 == 3) {
                x4 = 2 * d + b + cc;
            } else if (X % 4 == 1) {
                x4 = b + 3 * cc;
            } else {
                x4 = 3 * b + cc;
            }
            const std::int64_t table = highmap[static_cast<std::size_t>(r * cols + c)];
            if (table <= x4 / 4 - off) {
                return false;
            }
        }
    }
    return true;
}

void sync_island_auras(Island& is, const TypeRegistry& types) {
    IslandAuraCache& a = is.cache.auras;
    const std::uint32_t w = is.tiles.width();
    const std::uint32_t h = is.tiles.height();
    if (a.valid && a.revision == is.cache.building_revision && a.w == w && a.h == h) {
        return;
    }
    a.valid = true;
    a.revision = is.cache.building_revision;
    a.w = w;
    a.h = h;
    a.has_wells = false;
    a.has_pastures = false;
    a.towers.clear();
    a.city_libraries.assign(is.cities.size(), 0u);
    a.wells.clear();
    a.fire_brigades.clear();
    a.whalers.clear();

    struct Circle {
        std::int64_t cx = 0;
        std::int64_t cy = 0;
        std::int64_t rad = 0;
        std::uint8_t bit = 0;
    };
    std::vector<Circle> circles;

    for (std::size_t ci = 0; ci < is.cities.size(); ++ci) {
        const auto& city = is.cities[ci];
        if (!city.has_value()) {
            continue;
        }
        for (std::size_t li = 0; li < city->index.lists.size(); ++li) {
            const auto& list = city->index.lists[li];
            for (std::size_t si = 0; si < list.slots.size(); ++si) {
                const auto& slot = list.slots[si];
                if (!slot.has_value()) {
                    continue;
                }
                const BuildingType* bt = types.find(slot->type);
                if (bt == nullptr) {
                    continue;
                }
                if (bt->cls == RuntimeClass::Tower || bt->cls == RuntimeClass::CannonTower ||
                    bt->id.v == 2229u || bt->id.v == 2230u || bt->id.v == 2246u) {
                    a.towers.push_back(BuildingKey{CityRef{is.index, city->number},
                                                   static_cast<ListId>(li),
                                                   static_cast<Slot>(si)});
                }
                if (bt->prodtype == 78u ||
                    (!bt->output_goods.empty() && bt->output_goods[0] == 0x56u)) {
                    ++a.city_libraries[ci];
                }
                if (bt->cls == RuntimeClass::FireBrigade || slot->type.v == 1350u) {
                    a.fire_brigades.push_back(BuildingKey{CityRef{is.index, city->number},
                                                          static_cast<ListId>(li),
                                                          static_cast<Slot>(si)});
                }
                if (bt->cls == RuntimeClass::Whaler) {
                    a.whalers.push_back(BuildingKey{CityRef{is.index, city->number},
                                                    static_cast<ListId>(li),
                                                    static_cast<Slot>(si)});
                }
                if (bt->prodtype == 65u || slot->type.v == 1341u || slot->type.v == 1342u) {
                    const bool is_deep =
                        slot->type.v == 1342u ||
                        (bt->prodtype == 65u && bt->research_id == 52u);
                    a.wells.push_back(
                        IslandAuraCache::WellInfo{city->owner, slot->x, slot->y, is_deep});
                }
                if (bt->prodtype == 65u) {
                    std::int64_t rad = std::max<std::int64_t>(bt->action_radius, 8);
                    if (bt->research_id == 52u) {
                        rad = std::max<std::int64_t>(rad, 12);
                    }
                    const auto [fw, fh] = footprint(*bt, slot->rotation);
                    const std::int64_t cx =
                        static_cast<std::int64_t>(slot->x) + static_cast<std::int64_t>(fw / 2u);
                    const std::int64_t cy =
                        static_cast<std::int64_t>(slot->y) + static_cast<std::int64_t>(fh / 2u);
                    circles.push_back(Circle{cx, cy, rad, std::uint8_t{1u}});
                    a.has_wells = true;
                }
                if (bt->action_radius > 0u) {
                    bool needs_grass = false;
                    for (const GoodsId ig : bt->input_goods) {
                        if (ig == 69u) {
                            needs_grass = true;
                            break;
                        }
                    }
                    if (needs_grass) {
                        const auto [fw, fh] = footprint(*bt, slot->rotation);
                        const std::int64_t cx = static_cast<std::int64_t>(slot->x) +
                                                static_cast<std::int64_t>(fw / 2u);
                        const std::int64_t cy = static_cast<std::int64_t>(slot->y) +
                                                static_cast<std::int64_t>(fh / 2u);
                        const std::int64_t rad = static_cast<std::int64_t>(bt->action_radius) + 1;
                        circles.push_back(Circle{cx, cy, rad, std::uint8_t{2u}});
                        a.has_pastures = true;
                    }
                }
            }
        }
    }

    if (circles.empty() || w == 0u || h == 0u) {
        a.mask.clear();
        return;
    }
    const std::size_t total = static_cast<std::size_t>(w) * h;
    a.mask.assign(total, std::uint8_t{0u});
    const std::int64_t x0 = is.tiles.x0();
    const std::int64_t y0 = is.tiles.y0();
    for (const Circle& c : circles) {
        const std::int64_t r2 = c.rad * c.rad;
        const std::int64_t ly0 = std::max<std::int64_t>(0, c.cy - c.rad - y0);
        const std::int64_t ly1 =
            std::min<std::int64_t>(static_cast<std::int64_t>(h) - 1, c.cy + c.rad - y0);
        const std::int64_t lx0 = std::max<std::int64_t>(0, c.cx - c.rad - x0);
        const std::int64_t lx1 =
            std::min<std::int64_t>(static_cast<std::int64_t>(w) - 1, c.cx + c.rad - x0);
        for (std::int64_t ly = ly0; ly <= ly1; ++ly) {
            const std::int64_t dy = (y0 + ly) - c.cy;
            const std::int64_t dy2 = dy * dy;
            const std::size_t row = static_cast<std::size_t>(ly) * w;
            for (std::int64_t lx = lx0; lx <= lx1; ++lx) {
                const std::int64_t dx = (x0 + lx) - c.cx;
                if (dx * dx + dy2 <= r2) {
                    a.mask[row + static_cast<std::size_t>(lx)] |= c.bit;
                }
            }
        }
    }
}

bool well_irrigated(const Island& is, const TypeRegistry& types, std::int64_t x, std::int64_t y) {
    const IslandAuraCache& a = is.cache.auras;
    const std::int64_t lx = x - is.tiles.x0();
    const std::int64_t ly = y - is.tiles.y0();
    if (a.valid && a.revision == is.cache.building_revision && a.w == is.tiles.width() &&
        a.h == is.tiles.height() && lx >= 0 && ly >= 0 && lx < static_cast<std::int64_t>(a.w) &&
        ly < static_cast<std::int64_t>(a.h)) {
        if (!a.has_wells) {
            return false;
        }
        return (a.mask[static_cast<std::size_t>(ly) * a.w + static_cast<std::size_t>(lx)] & 1u) !=
               0u;
    }
    for (const auto& city : is.cities) {
        if (!city.has_value()) {
            continue;
        }
        for (const auto& list : city->index.lists) {
            for (const auto& slot : list.slots) {
                if (!slot.has_value()) {
                    continue;
                }
                const BuildingType* bt = types.find(slot->type);
                if (bt == nullptr || bt->prodtype != 65u) {
                    continue; // PRODTYPE 65 = BRUNNEN (Well 1341 / Deep Well 1342)
                }
                std::int64_t rad = std::max<std::int64_t>(bt->action_radius, 8);
                if (bt->research_id == 52u) {
                    rad = std::max<std::int64_t>(rad, 12); // TIEFER_BRUNNEN
                }
                const auto [fw, fh] = footprint(*bt, slot->rotation);
                const std::int64_t cx = static_cast<std::int64_t>(slot->x) +
                                        static_cast<std::int64_t>(fw / 2u);
                const std::int64_t cy = static_cast<std::int64_t>(slot->y) +
                                        static_cast<std::int64_t>(fh / 2u);
                const std::int64_t dx = x - cx;
                const std::int64_t dy = y - cy;
                if (dx * dx + dy * dy <= rad * rad) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool tile_in_drought(const Island& is, std::int64_t x, std::int64_t y, std::uint32_t chunk_edge) {
    if (!is.drought.has_value() || chunk_edge == 0u) {
        return false;
    }
    const Drought& d = *is.drought;
    const std::int64_t e = static_cast<std::int64_t>(chunk_edge);
    const std::int64_t dx = x - static_cast<std::int64_t>(d.x);
    const std::int64_t dy = y - static_cast<std::int64_t>(d.y);
    const std::int64_t cx = dx >= 0 ? (dx / e) : -((-dx + e - 1) / e);
    const std::int64_t cy = dy >= 0 ? (dy / e) : -((-dy + e - 1) / e);
    const std::int64_t ring = std::max(std::abs(cx), std::abs(cy));
    if (d.state == 0u) {
        return ring <= static_cast<std::int64_t>(d.ring);
    }
    if (ring < static_cast<std::int64_t>(d.ring)) {
        return true;
    }
    if (ring > static_cast<std::int64_t>(d.ring)) {
        return false;
    }
    if (ring == 0) {
        return d.state == 1u;
    }
    // Map ring perimeter chunk to drought_strip phase side (0=top, 1=right, 2=bottom, 3=left).
    std::uint32_t side = 3u;
    if (cy == -ring && cx < ring) {
        side = 0u;
    } else if (cx == ring && cy < ring) {
        side = 1u;
    } else if (cy == ring && cx > -ring) {
        side = 2u;
    }
    return d.state == 1u ? (side <= d.phase) : (side > d.phase);
}

bool crop_dry(const Island& is, const TypeRegistry& types, std::int64_t x, std::int64_t y,
              const BuildingType& crop, std::optional<bool> drought_override) {
    // Healthy cells per soil level L (0..10): bit (ly & 3) * 8 + (lx & 7) set = not dry
    // (32, 29, ..., 0 dry cells across each 8x4 tile block).
    static constexpr std::array<std::uint32_t, 11> kHealthy = {
        0x00000000u, 0x40000820u, 0x42104820u, 0x42124825u, 0x52926825u, 0x52966a37u,
        0xd6b66a37u, 0xd6b6fa77u, 0xdebffa77u, 0xfebffeffu, 0xffffffffu};
    const std::int64_t lx = x - is.tiles.x0();
    const std::int64_t ly = y - is.tiles.y0();
    const std::int64_t w = is.tiles.width();
    if (is.terrain == nullptr || lx < 0 || ly < 0 || lx >= w || ly >= is.tiles.height() ||
        is.terrain->fertility.size() !=
            static_cast<std::size_t>(w) * static_cast<std::size_t>(is.tiles.height())) {
        return false;
    }
    const BuildingType* ripe = crop.prodtype == 226u ? types.find(TypeId{crop.id.v + 1u}) : &crop;
    const GoodsId goods =
        ripe != nullptr && !ripe->output_goods.empty() ? ripe->output_goods[0] : GoodsId{0};
    // Small Farm potatoes (KARTOFFEL, 68) are unaffected by island/tile fertility and always grow
    // on every valid buildable tile in the Small Farm's radius.
    if (goods == 68u) {
        return false;
    }
    std::uint32_t v =
        (is.terrain->fertility[static_cast<std::size_t>(ly * w + lx)] & 0xFu) * 10u;
    // Authentic tile modifiers (& ui.md 5.6):
    // Well bit -> x133/100 capped at 100; Well + drought -> x2/3 then x133/100 capped at 100;
    // Drought only -> x55/128. Drought is ignored for GRAS (69) and BAUM (70).
    const bool drought_ignored = (goods == 69u || goods == 70u);
    const bool in_drought =
        !drought_ignored && drought_override.value_or(tile_in_drought(is, x, y));
    if (well_irrigated(is, types, x, y)) {
        if (in_drought) {
            v = (v * 2u) / 3u;
        }
        v = std::min<std::uint32_t>(100u, (v * 133u) / 100u);
    } else if (in_drought) {
        v = (v * 55u) / 128u;
    }
    const std::uint8_t climates = crop.head_raw.size() > 0x13 ? crop.head_raw[0x13] : 0u;
    if (is.climate >= 8u || (climates & (1u << is.climate)) == 0u) {
        v = 0u;
    }
    if (!std::binary_search(is.crops.begin(), is.crops.end(), goods)) {
        v >>= 1;
    }
    const std::uint32_t level = std::min<std::uint32_t>((v + 5u) / 10u, 10u);
    const auto cell = static_cast<std::uint32_t>((ly & 3) * 8 + (lx & 7));
    return ((kHealthy[level] >> cell) & 1u) == 0u;
}

const BuildingType* find_climate_grass_type(const TypeRegistry& types, std::uint32_t climate,
                                            bool ripe) {
    const BuildingType* fallback = nullptr;
    for (const BuildingType& bt : types.types()) {
        if (bt.prodtype != 226u || bt.width != 1u || bt.height != 1u) {
            continue;
        }
        const BuildingType* rbt = types.find(TypeId{bt.id.v + 1u});
        if (rbt == nullptr || rbt->prodtype != 225u || rbt->output_goods.empty() ||
            rbt->output_goods[0] != 69u) {
            continue;
        }
        const BuildingType* pick = ripe ? rbt : &bt;
        if (fallback == nullptr) {
            fallback = pick;
        }
        const std::uint8_t climates = bt.head_raw.size() > 0x13 ? bt.head_raw[0x13] : 0xFFu;
        if (climate < 8u && (climates & (1u << climate)) != 0u) {
            return pick;
        }
    }
    return fallback;
}

} // namespace anno::sim::site
