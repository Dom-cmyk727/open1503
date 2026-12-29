#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <utility>

#include <anno/sim/building.hpp>
#include <anno/sim/config.hpp>
#include <anno/sim/driver.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/hunting.hpp>
#include <anno/sim/island.hpp>
#include <anno/sim/placement.hpp>
#include <anno/sim/production.hpp>
#include <anno/sim/terrain_view.hpp>
#include <anno/sim/tick.hpp>
#include <anno/sim/transport.hpp>
#include <anno/sim/wildlife.hpp>
#include <anno/sim/wildlife_index.hpp>

namespace anno::sim {
namespace {

constexpr std::uint32_t kStepTicksHunter = 500u;
constexpr std::uint32_t kRepeatHunterStatus = 45000u; // 90 s

bool is_wildlife_road_object(const BuildingType& bt) noexcept {
    return (bt.flags_word & kRoadFlag) != 0u || is_land_road(bt) || is_road_ramp(bt) ||
           is_road_pier(bt) || (bt.id.v >= 2510u && bt.id.v <= 2515u) ||
           (bt.id.v >= 2530u && bt.id.v <= 2535u);
}

// Exact live 7x32 climate wildlife species table.
// Note: Sunflowers shipped slot C4[4] = 101 (MAEHER) in Jungle; remapped to 119 (Jungle deer/tapir)
// so a farm mower never spawns in the jungle.
constexpr std::array<std::array<std::uint16_t, 32>, 7> kClimateWildlifeTable = {{
    // C0 Polar
    {128, 1206, 129, 129, 128, 128, 129, 128, 129, 1206, 128, 529, 129, 129, 128, 128,
     128, 1206, 129, 129, 128, 128, 129, 128, 129, 1206, 128, 529, 129, 129, 128, 128},
    // C1 Tundra
    {127, 127, 530, 131, 516, 516, 529, 503, 501, 516, 501, 516, 514, 504, 514, 514,
     127, 127, 131, 530, 516, 516, 530, 503, 501, 516, 501, 516, 514, 504, 514, 514},
    // C2 Nord (Temperate) — high huntable deer/boar share for reliable Hunting Lodges
    {501, 501, 504, 501, 501, 504, 502, 514, 503, 503, 504, 504, 504, 505, 505, 530,
     501, 501, 528, 501, 501, 501, 502, 514, 503, 530, 504, 504, 504, 505, 505, 131},
    // C3 Prairie — rich Bison (141) & Antelope (117) herds alongside rabbits/predators
    {141, 141, 141, 117, 117, 117, 117, 117, 530, 131, 141, 117, 141, 117, 502, 502,
     141, 141, 141, 117, 117, 117, 117, 117, 131, 141, 117, 141, 117, 117, 502, 502},
    // C4 Jungle
    {531, 116, 201, 201, 119, 132, 132, 116, 531, 135, 135, 120, 119, 531, 119, 119,
     116, 120, 201, 120, 201, 132, 132, 116, 135, 531, 135, 116, 531, 119, 119, 119},
    // C5 Steppe
    {517, 117, 117, 118, 531, 120, 120, 122, 517, 122, 123, 132, 137, 137, 120, 126,
     117, 517, 517, 118, 517, 120, 531, 122, 122, 122, 123, 132, 137, 137, 201, 117},
    // C6 Desert (identical to Steppe in AnnoWelt.dll)
    {517, 117, 117, 118, 531, 120, 120, 122, 517, 122, 123, 132, 137, 137, 120, 126,
     117, 517, 517, 118, 517, 120, 531, 122, 122, 122, 123, 132, 137, 137, 201, 117},
}};

// Exact live HE FigurenHeader.dat wildlife species table (sorted by kind for binary search).
constexpr std::array<WildlifeSpeciesInfo, 36> kWildlifeSpecies = {{
    {116u, true,  true,  0u,                0u,    80u,  170u}, // Jaguar/Panther (RAUBTIER)
    {117u, false, false, kGoodsFleischtier, 768u,  40u,  0u},   // Gazelle/Antelope
    {118u, false, false, kGoodsFleischtier, 1024u, 40u,  0u},   // Zebra
    {119u, false, false, kGoodsFleischtier, 1024u, 40u,  0u},   // Tapir / Jungle game
    {120u, false, false, kGoodsFleischtier, 1024u, 40u,  0u},   // Wild Pig / Warthog
    {121u, false, false, 0u,                0u,    40u,  0u},   // Decorative
    {122u, false, false, kGoodsFleischtier, 768u,  40u,  0u},   // Steppe gazelle
    {123u, false, false, kGoodsFleischtier, 1024u, 80u,  0u},   // Buffalo
    {124u, false, false, kGoodsFleischtier, 768u,  40u,  0u},   // Game
    {125u, false, false, kGoodsFleischtier, 768u,  40u,  0u},   // Game
    {126u, true,  true,  kGoodsPelztier,    768u,  80u,  170u}, // Lion / Steppe predator (PELZTIER)
    {127u, false, false, kGoodsFleischtier, 1024u, 80u,  0u},   // Elk / Moose
    {128u, false, false, 0u,                0u,    40u,  0u},   // Penguin (decorative)
    {129u, false, false, kGoodsPelztier,    512u,  40u,  0u},   // Arctic Fox (PELZTIER)
    {130u, false, false, 0u,                0u,    40u,  0u},   // Decorative
    {131u, true,  true,  0u,                0u,    40u,  170u}, // Grey Wolf (RAUBTIER)
    {132u, false, false, kGoodsFleischtier, 1024u, 100u, 0u},   // Elephant / Rhino
    {135u, false, false, 0u,                0u,    40u,  0u},   // Monkey (decorative)
    {137u, false, false, kGoodsFleischtier, 768u,  40u,  0u},   // Ostrich
    {141u, false, false, kGoodsFleischtier, 1024u, 40u,  0u},   // Bison / Prairie game
    {201u, true,  true,  0u,                0u,    40u,  170u}, // Alligator/Hyena (RAUBTIER)
    {501u, false, false, kGoodsFleischtier, 768u,  40u,  0u},   // Stag / Hirsch
    {502u, false, false, 0u,                0u,    40u,  0u},   // Rabbit / Hare
    {503u, true,  false, 0u,                0u,    40u,  170u}, // Forest Wolf (RAUBTIER, short prey)
    {504u, false, false, kGoodsFleischtier, 768u,  40u,  0u},   // Doe / Reh
    {505u, false, false, kGoodsFleischtier, 768u,  40u,  0u},   // Wild Boar
    {514u, false, false, kGoodsPelztier,    768u,  40u,  0u},   // Red Fox (PELZTIER)
    {515u, false, false, 0u,                0u,    40u,  0u},   // Decorative
    {516u, false, false, kGoodsPelztier,    768u,  40u,  0u},   // Lynx / Snow Hare (PELZTIER)
    {517u, false, false, kGoodsPelztier,    512u,  40u,  0u},   // Jackal / Steppe Fox (PELZTIER)
    {527u, false, false, 0u,                0u,    40u,  0u},   // Decorative
    {528u, false, false, 0u,                0u,    40u,  0u},   // Squirrel / Decorative
    {529u, true,  true,  kGoodsPelztier,    768u,  40u,  170u}, // Polar Bear (RAUBTIER + PELZTIER)
    {530u, true,  false, kGoodsPelztier,    768u,  40u,  170u}, // Brown Bear (RAUBTIER + PELZTIER)
    {531u, false, false, 0u,                0u,    40u,  0u},   // Gorilla (decorative; HE FigurenHeader.dat)
    {1206u, false, false, 0u,               0u,    40u,  0u},   // Seal / Walrus (decorative)
}};

// Authentic chunk spawn-record count for n=0..16 qualifying odd cells.
constexpr std::array<std::uint8_t, 17> kChunkDensityTable = {
    0u, 1u, 1u, 1u, 2u, 2u, 2u, 2u, 3u, 3u, 3u, 3u, 4u, 4u, 5u, 5u, 5u};

std::uint64_t det_hash(std::uint64_t a, std::uint64_t b, std::uint64_t c) noexcept {
    std::uint64_t h = a * 0x9E3779B97F4A7C15ULL ^ (b * 0xBF58476D1CE4E5B9ULL) ^
                      (c * 0x94D049BB133111EBULL);
    h ^= h >> 30;
    h *= 0xBF58476D1CE4E5B9ULL;
    h ^= h >> 27;
    h *= 0x94D049BB133111EBULL;
    return h ^ (h >> 31);
}

std::uint8_t dir16_delta(std::int64_t dx, std::int64_t dy) noexcept {
    if (dx == 0 && dy == 0) {
        return 0u;
    }
    // 16-direction compass matching ship/figure convention: 0=W, 4=S, 8=E, 12=N.
    const std::int64_t ax = dx < 0 ? -dx : dx;
    const std::int64_t ay = dy < 0 ? -dy : dy;
    // Octant index 0..3 from angle ratio against tan(pi/8) ~ 5/12 and tan(3*pi/8) ~ 12/5.
    auto oct = [](std::int64_t u, std::int64_t v) -> int {
        // u >= 0, v >= 0: 0 near u-axis, 1 ~22.5 deg, 2 ~45 deg, 3 ~67.5 deg, 4 near v-axis.
        if (v * 5 <= u) return 0;      // < ~11 deg
        if (v * 3 <= u * 2) return 1;  // ~22.5 deg
        if (v * 2 <= u * 3) return 2;  // ~45 deg
        if (v <= u * 5) return 3;      // ~67.5 deg
        return 4;                      // > ~79 deg
    };
    const int k = oct(ax, ay);
    if (dx <= 0 && dy >= 0) return static_cast<std::uint8_t>(k);          // W(0) -> S(4)
    if (dx >= 0 && dy >= 0) return static_cast<std::uint8_t>(8 - k);      // E(8) -> S(4)
    if (dx >= 0 && dy <= 0) return static_cast<std::uint8_t>((8 + k) & 15); // E(8) -> N(12)
    return static_cast<std::uint8_t>((16 - k) & 15);                      // W(0) -> N(12)
}

bool is_fauna_cover(const BuildingType& bt, const TypeRegistry& types) {
    return bt.prodtype == 325u || is_hunt_tree(bt, &types);
}

bool wildlife_tile_has_urban_neighbor(const Island& isl, const TypeRegistry& types,
                                      const SimConfig& cfg, std::int32_t wx, std::int32_t wy,
                                      int bldg_pad = 3, int road_pad = 2) {
    const int rad = std::max(bldg_pad, road_pad);
    const TileRect r = isl.rect();
    const std::int32_t lx0 = wx - r.x0;
    const std::int32_t ly0 = wy - r.y0;
    const std::int32_t iw = static_cast<std::int32_t>(r.w);
    const std::int32_t ih = static_cast<std::int32_t>(r.h);
    const int dy_lo = std::max(-rad, -ly0);
    const int dy_hi = std::min(rad, ih - 1 - ly0);
    const int dx_lo = std::max(-rad, -lx0);
    const int dx_hi = std::min(rad, iw - 1 - lx0);
    std::uint32_t last_safe_obj = 0u;
    for (int dy = dy_lo; dy <= dy_hi; ++dy) {
        const Slot row_off = static_cast<Slot>(ly0 + dy) * static_cast<Slot>(iw);
        const int ady = std::abs(dy);
        for (int dx = dx_lo; dx <= dx_hi; ++dx) {
            const Slot nidx = row_off + static_cast<Slot>(lx0 + dx);
            const int cheb = std::max(std::abs(dx), ady);
            if (cheb <= road_pad && isl.tiles.walk_code(nidx) == 0u) {
                return true;
            }
            const std::uint32_t nobj = isl.tiles.object(nidx);
            if (nobj == 0u || nobj == last_safe_obj) {
                continue;
            }
            const BuildingType* nbt = types.find(TypeId{nobj});
            if (nbt == nullptr) {
                last_safe_obj = nobj;
                continue;
            }
            const bool is_bldg = cfg.layout.list_for(nbt->prodtype).has_value() ||
                                 (nbt->prodtype >= 199u && nbt->prodtype <= 201u) ||
                                 (nbt->prodtype >= 257u && nbt->prodtype <= 259u);
            if (cheb <= bldg_pad && is_bldg) {
                return true;
            }
            const bool is_road = is_wildlife_road_object(*nbt);
            if (cheb <= road_pad && is_road) {
                return true;
            }
            if (!is_bldg && !is_road) {
                last_safe_obj = nobj;
            }
        }
    }
    return false;
}

bool fauna_cell_qualifies_tile(const Island& isl, const TypeRegistry& types, const SimConfig& cfg,
                               std::int32_t wx, std::int32_t wy) {
    const Slot cidx = isl.tile_index(wx, wy);
    if (cidx == kNoSlot) {
        return false;
    }
    const std::uint32_t cobj = isl.tiles.object(cidx);
    const BuildingType* cbt = cobj ? types.find(TypeId{cobj}) : nullptr;
    if (cbt == nullptr || !is_fauna_cover(*cbt, types)) {
        return false;
    }
    if (!wildlife_tile_walkable(isl, types, cfg, wx, wy, true) ||
        wildlife_tile_has_urban_neighbor(isl, types, cfg, wx, wy, 2, 1)) {
        return false;
    }
    std::uint32_t score = 1u;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) {
                continue;
            }
            const Slot nidx = isl.tile_index(wx + dx, wy + dy);
            if (nidx == kNoSlot) {
                continue;
            }
            const std::uint32_t nobj = isl.tiles.object(nidx);
            const BuildingType* nbt = nobj ? types.find(TypeId{nobj}) : nullptr;
            if (nbt != nullptr && is_fauna_cover(*nbt, types)) {
                ++score;
            }
        }
    }
    // Match History Edition's empirical HIRSCH forest-core distribution (90%+ of HE HIRSCH spawns
    // occur in dense woodland cores, yielding ~15-18 animals / 1,000 land tiles uniformly across
    // 64x64 through 448x448): forest biomes require a 3x3 woodland core (>=6 trees), open biomes
    // (Prairie, Steppe, Desert) require a copse (>=3 trees).
    const std::uint32_t min_score =
        (isl.climate == 3u || isl.climate == 5u || isl.climate == 6u) ? 3u : 6u;
    return score >= min_score;
}

std::vector<TileXY> compute_chunk_spawn_tiles(const Island& isl, const TypeRegistry& types,
                                              const SimConfig& cfg, std::int32_t cx,
                                              std::int32_t cy, std::uint8_t density_level) {
    const TileRect r = isl.rect();
    const std::int32_t base_x = r.x0 + cx * 8;
    const std::int32_t base_y = r.y0 + cy * 8;
    std::array<TileXY, 16> cand{};
    std::size_t n = 0;
    for (int oy : {1, 3, 5, 7}) {
        for (int ox : {1, 3, 5, 7}) {
            const std::int32_t wx = base_x + ox;
            const std::int32_t wy = base_y + oy;
            if (fauna_cell_qualifies_tile(isl, types, cfg, wx, wy)) {
                cand[n++] = TileXY{wx, wy};
            }
        }
    }
    const std::uint8_t base_k = kChunkDensityTable[n];
    if (base_k == 0u) {
        return {};
    }
    const auto ux = static_cast<std::uint32_t>(cx);
    const auto uy = static_cast<std::uint32_t>(cy);
    std::uint8_t k = base_k;
    switch (density_level) {
    case kWildlifeDensityLess: // ~0.5x faithful density (checkerboard half on base_k=1)
        if (base_k == 1u) {
            k = (((ux + uy) & 1u) == 0u) ? 1u : 0u;
        } else {
            k = static_cast<std::uint8_t>((base_k + ((ux ^ uy) & 1u)) / 2u);
        }
        break;
    case kWildlifeDensityMore: // ~1.5x faithful density (capped by qualifying forest tiles in chunk)
        k = static_cast<std::uint8_t>(
            std::min<std::size_t>(n, (static_cast<std::size_t>(base_k) * 3u + ((ux + uy) & 1u)) / 2u));
        break;
    case kWildlifeDensityLush: // ~2.0x faithful density (capped by qualifying forest tiles in chunk)
        k = static_cast<std::uint8_t>(
            std::min<std::size_t>(n, static_cast<std::size_t>(base_k) * 2u));
        break;
    case kWildlifeDensityFaithful:
    default:
        k = base_k;
        break;
    }
    std::vector<TileXY> out;
    out.reserve(k);
    for (std::uint8_t s = 0; s < k; ++s) {
        out.push_back(cand[(static_cast<std::size_t>(s) * n) / k]);
    }
    return out;
}

// Whether an animal picking a resting place on (gx, gy) would stand too close to houses, roads, a
// riverbank or a cliff.
bool near_civilization_or_cliff(const Island& isl, const TypeRegistry& types, const SimConfig& cfg,
                                std::int32_t gx, std::int32_t gy) {
    const auto vgrid = VertexGrid::of(isl);
    for (int dy = -2; dy <= 2; ++dy) {
        for (int dx = -2; dx <= 2; ++dx) {
            const Slot ni = isl.tile_index(gx + dx, gy + dy);
            if (ni == kNoSlot) {
                continue;
            }
            const std::uint32_t no = isl.tiles.object(ni);
            if (no >= 2701u && no <= 2707u && std::max(std::abs(dx), std::abs(dy)) <= 1) {
                return true; // keep clear of riverbanks
            }
            if (no != 0u) {
                if (const BuildingType* nbt = types.find(TypeId{no}); nbt != nullptr) {
                    if (cfg.layout.list_for(nbt->prodtype).has_value()) {
                        return true; // stay 2 tiles clear of houses, farms, markets & quarries
                    }
                    if (std::max(std::abs(dx), std::abs(dy)) <= 1 &&
                        is_wildlife_road_object(*nbt)) {
                        return true; // stay 1 tile clear of roads
                    }
                }
            }
            if (std::max(std::abs(dx), std::abs(dy)) <= 1 && vgrid.ok()) {
                const auto a = vgrid.at(gx + dx, gy + dy);
                const auto b = vgrid.at(gx + dx + 1, gy + dy);
                const auto c = vgrid.at(gx + dx, gy + dy + 1);
                const auto d = vgrid.at(gx + dx + 1, gy + dy + 1);
                if (a && b && c && d) {
                    const std::uint8_t lo = std::min({*a, *b, *c, *d});
                    const std::uint8_t hi = std::max({*a, *b, *c, *d});
                    if (hi > 80u || static_cast<unsigned>(hi - lo) > 16u) {
                        return true; // stay 1 tile clear of bare rock cliffs & mountain scree
                    }
                }
            }
        }
    }
    return false;
}

// The ground of one island as the animals ask about it: through the world's index when the context
// carries one, else straight from the tiles. The answers are the same.
struct Ground {
    const Island& isl;
    const TypeRegistry& types;
    const SimConfig& cfg;
    WildlifeIndex* index;
    bool walkable(std::int32_t x, std::int32_t y, bool avoid_roads) const {
        return index != nullptr ? index->walkable(isl, types, cfg, x, y, avoid_roads)
                                : wildlife_tile_walkable(isl, types, cfg, x, y, avoid_roads);
    }
    bool near_civilization(std::int32_t x, std::int32_t y) const {
        return index != nullptr ? index->near_civilization(isl, types, cfg, x, y)
                                : near_civilization_or_cliff(isl, types, cfg, x, y);
    }
};

bool segment_walkable(const Ground& ground, std::int32_t x0, std::int32_t y0, std::int32_t x1,
                      std::int32_t y1, bool avoid_roads) {
    const std::int32_t dx = std::abs(x1 - x0);
    const std::int32_t dy = std::abs(y1 - y0);
    const std::int32_t steps = std::max(dx, dy);
    if (steps == 0) {
        return ground.walkable(x1, y1, avoid_roads);
    }
    std::int32_t px = x0;
    std::int32_t py = y0;
    for (std::int32_t s = 1; s <= steps; ++s) {
        const std::int32_t tx = x0 + ((x1 - x0) * s) / steps;
        const std::int32_t ty = y0 + ((y1 - y0) * s) / steps;
        if (!ground.walkable(tx, ty, avoid_roads)) {
            return false;
        }
        // Prevent diagonal corner-cutting across impassable or blocked orthogonal neighbors.
        if (tx != px && ty != py) {
            if (!ground.walkable(tx, py, avoid_roads) ||
                !ground.walkable(px, ty, avoid_roads)) {
                return false;
            }
        }
        px = tx;
        py = ty;
    }
    return true;
}

// Quarter-tile Q8 straight-line walkability check matching walk_ticks() interpolation so an
// off-center start position never immediately clips an adjacent blocked tile corner on tick 1.
bool fixed_segment_walkable(const Ground& ground, FixedPos a, FixedPos b, bool avoid_roads,
                            bool allow_start_tile) {
    const std::int64_t dx = static_cast<std::int64_t>(b.x) - a.x;
    const std::int64_t dy = static_cast<std::int64_t>(b.y) - a.y;
    const std::int64_t span = std::max(std::abs(dx), std::abs(dy));
    const std::int64_t samples = std::max<std::int64_t>(1, (span + 63) / 64);
    const std::int32_t sx = tile_of_q8(a.x);
    const std::int32_t sy = tile_of_q8(a.y);
    std::int32_t px = sx;
    std::int32_t py = sy;
    for (std::int64_t i = 1; i <= samples; ++i) {
        const std::int32_t qx = static_cast<std::int32_t>(a.x + (dx * i) / samples);
        const std::int32_t qy = static_cast<std::int32_t>(a.y + (dy * i) / samples);
        const std::int32_t tx = tile_of_q8(qx);
        const std::int32_t ty = tile_of_q8(qy);
        if (tx == px && ty == py) {
            continue;
        }
        if (!(allow_start_tile && tx == sx && ty == sy) &&
            !ground.walkable(tx, ty, avoid_roads)) {
            return false;
        }
        if (tx != px && ty != py) {
            const bool c1_ok = (allow_start_tile && tx == sx && py == sy) ||
                               ground.walkable(tx, py, avoid_roads);
            const bool c2_ok = (allow_start_tile && px == sx && ty == sy) ||
                               ground.walkable(px, ty, avoid_roads);
            if (!c1_ok || !c2_ok) {
                return false;
            }
        }
        px = tx;
        py = ty;
    }
    return true;
}

// Bounded 4-way BFS (up to 6 tiles) to evacuate an animal stranded on an invalidated tile (e.g. a
// newly planted crop field or urban margin) back to the nearest genuine wilderness tile.
bool wildlife_escape_bfs(const Ground& ground, TileXY start, std::vector<TileXY>& out_path) {
    out_path.clear();
    const std::int32_t rad = 6;
    const std::int32_t k_w = 13;
    const std::int32_t x0 = start.x - rad;
    const std::int32_t y0 = start.y - rad;
    auto in_win = [&](TileXY p) {
        return p.x >= x0 && p.x < x0 + k_w && p.y >= y0 && p.y < y0 + k_w;
    };
    auto idx_of = [&](TileXY p) -> std::size_t {
        return static_cast<std::size_t>((p.y - y0) * k_w + (p.x - x0));
    };
    auto pt_of = [&](std::size_t i) -> TileXY {
        const std::int32_t ii = static_cast<std::int32_t>(i);
        return TileXY{x0 + ii % k_w, y0 + ii / k_w};
    };
    std::array<std::int16_t, 169u> parent{};
    parent.fill(-1);
    std::array<std::uint16_t, 169u> queue{};
    std::size_t head = 0;
    std::size_t tail = 0;
    const std::size_t sidx = idx_of(start);
    parent[sidx] = static_cast<std::int16_t>(sidx);
    queue[tail++] = static_cast<std::uint16_t>(sidx);
    constexpr std::array<TileXY, 4> kDirs{{{0, -1}, {1, 0}, {0, 1}, {-1, 0}}};
    std::size_t found = std::numeric_limits<std::size_t>::max();
    while (head < tail) {
        const std::size_t cur = queue[head++];
        const TileXY p = pt_of(cur);
        if (cur != sidx && ground.walkable(p.x, p.y, true)) {
            found = cur;
            break;
        }
        for (const TileXY d : kDirs) {
            const TileXY q{p.x + d.x, p.y + d.y};
            if (!in_win(q)) {
                continue;
            }
            const std::size_t qidx = idx_of(q);
            if (parent[qidx] != -1) {
                continue;
            }
            // Allow stepping across crop/urban tiles strictly to exit back to wilderness,
            // while still forbidding buildings, water, rivers, rocks, and steep cliffs.
            if (!ground.walkable(q.x, q.y, false)) {
                parent[qidx] = -2;
                continue;
            }
            parent[qidx] = static_cast<std::int16_t>(cur);
            queue[tail++] = static_cast<std::uint16_t>(qidx);
        }
    }
    if (found == std::numeric_limits<std::size_t>::max()) {
        return false;
    }
    for (std::size_t i = found;;) {
        out_path.push_back(pt_of(i));
        if (i == sidx) {
            break;
        }
        i = static_cast<std::size_t>(parent[i]);
    }
    std::reverse(out_path.begin(), out_path.end());
    return out_path.size() >= 2u;
}

struct FootprintBox {
    std::int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0; // inclusive
    bool inside(std::int32_t x, std::int32_t y) const noexcept {
        return x >= x0 && x <= x1 && y >= y0 && y <= y1;
    }
    bool on_perimeter(std::int32_t x, std::int32_t y) const noexcept {
        return !inside(x, y) && x >= x0 - 1 && x <= x1 + 1 && y >= y0 - 1 && y <= y1 + 1;
    }
    FixedPos center_q8() const noexcept {
        return FixedPos{(x0 + x1 + 1) * 128, (y0 + y1 + 1) * 128};
    }
};

FootprintBox building_box(const Building& b, const BuildingType* bt) {
    const auto [fw, fh] = bt != nullptr ? footprint(*bt, b.rotation)
                                        : std::pair<std::uint32_t, std::uint32_t>{3u, 3u};
    const std::int32_t w = std::max<std::int32_t>(1, static_cast<std::int32_t>(fw));
    const std::int32_t h = std::max<std::int32_t>(1, static_cast<std::int32_t>(fh));
    return FootprintBox{b.x, b.y, b.x + w - 1, b.y + h - 1};
}

std::optional<TileXY> find_lodge_doorstep(const Island& isl, const TypeRegistry& types,
                                          const SimConfig& cfg, const FootprintBox& box) {
    for (std::int32_t y = box.y0 - 1; y <= box.y1 + 1; ++y) {
        for (std::int32_t x = box.x0 - 1; x <= box.x1 + 1; ++x) {
            if (box.on_perimeter(x, y) && wildlife_tile_walkable(isl, types, cfg, x, y, false)) {
                return TileXY{x, y};
            }
        }
    }
    return std::nullopt;
}

// Fast bounded 4-way BFS pathfinder for Hunter / Fur Trapper workers (zero heap churn beyond path).
bool hunt_bfs_path(const Island& isl, const TypeRegistry& types, const SimConfig& cfg,
                   TileXY start, TileXY goal, const FootprintBox* goal_perimeter,
                   std::int32_t max_rad, std::vector<TileXY>& out_path) {
    out_path.clear();
    const std::int32_t rad = std::clamp<std::int32_t>(max_rad, 6, 22);
    const std::int32_t w = 2 * rad + 1;
    const std::int32_t cx = (start.x + goal.x) / 2;
    const std::int32_t cy = (start.y + goal.y) / 2;
    const std::int32_t x0 = cx - rad;
    const std::int32_t y0 = cy - rad;
    auto in_win = [&](TileXY p) {
        return p.x >= x0 && p.x < x0 + w && p.y >= y0 && p.y < y0 + w;
    };
    if (!in_win(start)) {
        return false;
    }
    auto idx_of = [&](TileXY p) -> std::size_t {
        return static_cast<std::size_t>((p.y - y0) * w + (p.x - x0));
    };
    auto pt_of = [&](std::size_t i) -> TileXY {
        const std::int32_t ii = static_cast<std::int32_t>(i);
        return TileXY{x0 + ii % w, y0 + ii / w};
    };
    const std::size_t ncells = static_cast<std::size_t>(w * w);
    std::vector<std::int32_t> parent(ncells, -1);
    std::vector<std::size_t> queue;
    queue.reserve(ncells);
    const std::size_t sidx = idx_of(start);
    parent[sidx] = static_cast<std::int32_t>(sidx);
    queue.push_back(sidx);

    constexpr std::array<TileXY, 4> kDirs{{{0, -1}, {1, 0}, {0, 1}, {-1, 0}}};
    std::size_t best_idx = sidx;
    std::int64_t best_d2 = std::numeric_limits<std::int64_t>::max();
    bool exact = false;

    for (std::size_t head = 0; head < queue.size(); ++head) {
        const std::size_t cur = queue[head];
        const TileXY p = pt_of(cur);
        if (goal_perimeter != nullptr ? goal_perimeter->on_perimeter(p.x, p.y)
                                      : (p.x == goal.x && p.y == goal.y)) {
            best_idx = cur;
            exact = true;
            break;
        }
        const std::int64_t gdx = static_cast<std::int64_t>(p.x) - goal.x;
        const std::int64_t gdy = static_cast<std::int64_t>(p.y) - goal.y;
        const std::int64_t gd2 = gdx * gdx + gdy * gdy;
        if (gd2 < best_d2) {
            best_d2 = gd2;
            best_idx = cur;
        }
        for (const TileXY d : kDirs) {
            const TileXY q{p.x + d.x, p.y + d.y};
            if (!in_win(q)) {
                continue;
            }
            const std::size_t qidx = idx_of(q);
            if (parent[qidx] != -1) {
                continue;
            }
            if (!wildlife_tile_walkable(isl, types, cfg, q.x, q.y, false)) {
                parent[qidx] = -2;
                continue;
            }
            parent[qidx] = static_cast<std::int32_t>(cur);
            queue.push_back(qidx);
        }
    }
    if (!exact && (goal_perimeter != nullptr || best_d2 > 2)) {
        return false;
    }
    for (std::size_t i = best_idx;;) {
        out_path.push_back(pt_of(i));
        if (i == sidx) {
            break;
        }
        i = static_cast<std::size_t>(parent[i]);
    }
    std::reverse(out_path.begin(), out_path.end());
    return !out_path.empty();
}

auto spawn_key(const WildlifeSpawn& s) noexcept {
    return std::tuple{s.island, s.y, s.x};
}

} // namespace

const WildlifeSpeciesInfo* wildlife_species_info(std::uint32_t kind) noexcept {
    const auto it = std::ranges::lower_bound(kWildlifeSpecies, kind, {}, &WildlifeSpeciesInfo::kind);
    return (it != kWildlifeSpecies.end() && it->kind == kind) ? &*it : nullptr;
}

std::uint32_t wildlife_climate_species(std::uint32_t climate, std::uint32_t slot_0_to_31) noexcept {
    const std::size_t cl = climate < kClimateWildlifeTable.size() ? climate : 2u;
    return kClimateWildlifeTable[cl][slot_0_to_31 & 31u];
}

bool predator_hunts_prey(std::uint32_t predator_kind, std::uint32_t prey_kind) noexcept {
    const WildlifeSpeciesInfo* pi = wildlife_species_info(predator_kind);
    if (pi == nullptr || !pi->is_predator) {
        return false;
    }
    // Exact short prey list (all 7 predators).
    switch (prey_kind) {
    case 117u:
    case 122u:
    case 129u:
    case 135u:
    case 502u:
    case 504u:
    case 505u:
        return true;
    default:
        break;
    }
    if (!pi->extended_prey) {
        return false;
    }
    // Exact extended prey list (116, 126, 131, 201, 529 only).
    switch (prey_kind) {
    case 118u:
    case 119u:
    case 120u:
    case 123u:
    case 127u:
    case 128u:
    case 130u:
    case 132u:
    case 137u:
    case 141u:
    case 501u:
        return true;
    default:
        return false;
    }
}

bool WildlifeState::is_seeded(IslandId island) const {
    return std::ranges::binary_search(seeded_islands, island);
}

void WildlifeState::mark_seeded(IslandId island) {
    const auto it = std::ranges::lower_bound(seeded_islands, island);
    if (it == seeded_islands.end() || *it != island) {
        seeded_islands.insert(it, island);
    }
}

const WildlifeAgent* WildlifeState::find_agent(FigureId fig) const {
    const auto it = std::ranges::lower_bound(agents, fig, {}, &WildlifeAgent::figure);
    return (it != agents.end() && it->figure == fig) ? &*it : nullptr;
}

WildlifeAgent* WildlifeState::find_agent_mut(FigureId fig) {
    const auto it = std::ranges::lower_bound(agents, fig, {}, &WildlifeAgent::figure);
    return (it != agents.end() && it->figure == fig) ? &*it : nullptr;
}

const HunterLodgeState* WildlifeState::find_lodge(BuildingId lodge) const {
    const auto it = std::ranges::lower_bound(lodges, lodge, {}, &HunterLodgeState::lodge);
    return (it != lodges.end() && it->lodge == lodge) ? &*it : nullptr;
}

HunterLodgeState* WildlifeState::find_lodge_mut(BuildingId lodge) {
    const auto it = std::ranges::lower_bound(lodges, lodge, {}, &HunterLodgeState::lodge);
    return (it != lodges.end() && it->lodge == lodge) ? &*it : nullptr;
}

HunterLodgeState& WildlifeState::ensure_lodge(BuildingId lodge) {
    const auto it = std::ranges::lower_bound(lodges, lodge, {}, &HunterLodgeState::lodge);
    if (it != lodges.end() && it->lodge == lodge) {
        return *it;
    }
    HunterLodgeState fresh;
    fresh.lodge = lodge;
    return *lodges.insert(it, fresh);
}

const HunterMission* WildlifeState::find_mission(FigureId fig) const {
    const auto it = std::ranges::lower_bound(missions, fig, {}, &HunterMission::figure);
    return (it != missions.end() && it->figure == fig) ? &*it : nullptr;
}

HunterMission* WildlifeState::find_mission_mut(FigureId fig) {
    const auto it = std::ranges::lower_bound(missions, fig, {}, &HunterMission::figure);
    return (it != missions.end() && it->figure == fig) ? &*it : nullptr;
}

void WildlifeState::upsert_agent(const WildlifeAgent& agent) {
    const auto it = std::ranges::lower_bound(agents, agent.figure, {}, &WildlifeAgent::figure);
    if (it != agents.end() && it->figure == agent.figure) {
        *it = agent;
    } else {
        agents.insert(it, agent);
    }
}

void WildlifeState::erase_agent(FigureId fig) {
    const auto it = std::ranges::lower_bound(agents, fig, {}, &WildlifeAgent::figure);
    if (it != agents.end() && it->figure == fig) {
        agents.erase(it);
    }
}

void WildlifeState::upsert_mission(const HunterMission& mission) {
    const auto it = std::ranges::lower_bound(missions, mission.figure, {}, &HunterMission::figure);
    if (it != missions.end() && it->figure == mission.figure) {
        *it = mission;
    } else {
        missions.insert(it, mission);
    }
}

void WildlifeState::erase_mission(FigureId fig) {
    const auto it = std::ranges::lower_bound(missions, fig, {}, &HunterMission::figure);
    if (it != missions.end() && it->figure == fig) {
        missions.erase(it);
    }
}

void WildlifeState::release_spawn_for_figure(FigureId fig, std::uint64_t ready_tick) {
    if (!fig.valid()) {
        return;
    }
    for (WildlifeSpawn& s : spawns) {
        if (s.figure == fig) {
            s.figure = FigureId{};
            s.ready_tick = ready_tick;
            return;
        }
    }
}

void WildlifeState::release_spawn_at(IslandId island, std::int32_t x, std::int32_t y, FigureId fig,
                                     std::uint64_t ready_tick) {
    if (!fig.valid()) {
        return;
    }
    if (island.valid()) {
        const auto target = std::tuple{island, y, x};
        const auto it = std::ranges::lower_bound(spawns, target, {}, spawn_key);
        if (it != spawns.end() && spawn_key(*it) == target && it->figure == fig) {
            it->figure = FigureId{};
            it->ready_tick = ready_tick;
            return;
        }
    }
    release_spawn_for_figure(fig, ready_tick);
}

std::string WildlifeState::validate() const {
    IslandId prev_seed;
    for (const IslandId id : seeded_islands) {
        if (!id.valid() || (prev_seed.valid() && prev_seed >= id)) {
            return "wildlife: invalid or unordered seeded_islands";
        }
        prev_seed = id;
    }
    const WildlifeSpawn* prev_sp = nullptr;
    for (const WildlifeSpawn& s : spawns) {
        if (!s.island.valid() || (prev_sp != nullptr && spawn_key(*prev_sp) >= spawn_key(s))) {
            return "wildlife: invalid or unordered spawn slot";
        }
        prev_sp = &s;
    }
    FigureId prev_ag;
    for (const WildlifeAgent& a : agents) {
        if (!a.figure.valid() || !a.island.valid() || (prev_ag.valid() && prev_ag >= a.figure)) {
            return "wildlife: invalid or unordered agent";
        }
        prev_ag = a.figure;
    }
    BuildingId prev_ld;
    for (const HunterLodgeState& l : lodges) {
        if (!l.lodge.valid() || !serial_of(l.lodge) || (prev_ld.valid() && prev_ld >= l.lodge)) {
            return "wildlife: invalid or unordered hunter lodge";
        }
        prev_ld = l.lodge;
    }
    FigureId prev_ms;
    for (const HunterMission& m : missions) {
        if (!m.figure.valid() || static_cast<std::uint8_t>(m.phase) > 4u ||
            (prev_ms.valid() && prev_ms >= m.figure)) {
            return "wildlife: invalid or unordered hunter mission";
        }
        prev_ms = m.figure;
    }
    return {};
}

std::uint32_t hunter_lodge_measured_rate_88(const HunterLodgeState& lodge,
                                            std::size_t line) noexcept {
    if (line >= lodge.activity.size()) {
        return 0u;
    }
    // Authentic AnnoWelt.dll tProdHandwerkDual / tProdJagdhaus: 127/128 EMA with `made << 4`
    // -> rate_88 = (activity * 60) >> 11 (exact match to production_activity_shift::TwoOutputWorkshop).
    return static_cast<std::uint32_t>((std::uint64_t{lodge.activity[line]} * 60u) >> 11u);
}

int hunter_lodge_efficiency_pct(const HunterLodgeState& lodge, const BuildingType* bt,
                                std::size_t line, bool line_on) noexcept {
    if (!line_on || line >= lodge.activity.size()) {
        return 0;
    }
    std::uint32_t nominal = 152u; // Exact Anlagen.dat 805 display_rate (0.59375 t/min)
    if (bt != nullptr && bt->has_prod) {
        const std::uint32_t dr = production_nominal_rate_88(bt->prod, line);
        if (dr > 0u) {
            nominal = dr;
        }
    }
    const std::uint64_t denom = std::uint64_t{nominal} << 11u;
    const std::uint64_t pct = (std::uint64_t{lodge.activity[line]} * 6000u + denom / 2u) / denom;
    return static_cast<int>(pct > 100u ? 100u : pct);
}

bool wildlife_tile_walkable(const Island& isl, const TypeRegistry& types, const SimConfig& cfg,
                            std::int32_t wx, std::int32_t wy, bool avoid_roads) {
    const TileRect r = isl.rect();
    if (wx < r.x0 + 1 || wy < r.y0 + 1 ||
        wx + 1 >= r.x0 + static_cast<std::int32_t>(r.w) ||
        wy + 1 >= r.y0 + static_cast<std::int32_t>(r.h)) {
        return false;
    }
    const Slot idx = isl.tile_index(wx, wy);
    if (idx == kNoSlot) {
        return false;
    }
    const auto grid = VertexGrid::of(isl);
    if (grid.ok()) {
        const auto h00 = grid.at(wx, wy);
        const auto h10 = grid.at(wx + 1, wy);
        const auto h01 = grid.at(wx, wy + 1);
        const auto h11 = grid.at(wx + 1, wy + 1);
        if (!h00 || !h10 || !h01 || !h11) {
            return false;
        }
        const std::uint8_t lo_h = std::min({*h00, *h10, *h01, *h11});
        const std::uint8_t hi_h = std::max({*h00, *h10, *h01, *h11});
        const unsigned mean_h = (static_cast<unsigned>(*h00) + static_cast<unsigned>(*h10) +
                                 static_cast<unsigned>(*h01) + static_cast<unsigned>(*h11)) /
                                4u;
        const bool polar_shore =
            isl.climate == 0u && lo_h >= 16u && mean_h >= 24u &&
            static_cast<unsigned>(hi_h - lo_h) <= 8u;
        if (lo_h == 0u || (!polar_shore && mean_h < 32u)) {
            return false;
        }
        if (avoid_roads && !polar_shore && lo_h < 32u) {
            return false;
        }
        if (avoid_roads && !polar_shore && hi_h > 80u) {
            return false; // keep roaming wildlife off bare high mountain rock scree
        }
        if (static_cast<unsigned>(hi_h - lo_h) > (avoid_roads ? 16u : 32u)) {
            return false;
        }
    } else if (isl.terrain && idx < isl.terrain->height.size() && isl.terrain->height[idx] < 32u) {
        return false;
    }
    const std::uint32_t obj = isl.tiles.object(idx);
    if (obj >= 2701u && obj <= 2707u) {
        return false; // river, waterfall, river mouth
    }
    const std::uint16_t wc = isl.tiles.walk_code(idx);
    if (wc == 3u || (isl.tiles.walk_mask(idx) & 0x1ffu) == 0x1ffu) {
        return false; // deep water, cliff, or fully blocked overlay footprint (e.g. quarry scaffolding)
    }
    if (obj != 0u) {
        const BuildingType* bt = types.find(TypeId{obj});
        if (bt != nullptr) {
            // Trees (BAUM) & animal dens (TIERHOEHLE) are walkable for hunters, and for wildlife
            // when not embedded directly inside a settled town block/roadway.
            if (is_fauna_cover(*bt, types)) {
                if (avoid_roads && wildlife_tile_has_urban_neighbor(isl, types, cfg, wx, wy, 2, 1)) {
                    return false;
                }
                return true;
            }
            if (cfg.layout.list_for(bt->prodtype).has_value()) {
                return false; // real building footprint
            }
            if (bt->prodtype == 321u || bt->prodtype == 322u || bt->prodtype == 323u ||
                bt->prodtype == 324u || (bt->prodtype >= 199u && bt->prodtype <= 201u) ||
                (bt->prodtype >= 257u && bt->prodtype <= 259u)) {
                return false; // rock, cliff, stone, ore deposit, plaza, wall, gate, fence
            }
            if (avoid_roads && is_wildlife_road_object(*bt)) {
                return false;
            }
            if (avoid_roads) {
                const CropInfo ci = types.crop_info(TypeId{obj});
                if (ci.is_crop_family && !ci.is_grass && !ci.is_tree) {
                    // Keep roaming wildlife out of planted crop fields (wild meadow grass and
                    // forest cover stay traversable; type 706 is dry flax, not grass).
                    return false;
                }
            }
        }
    }
    if (avoid_roads && wc == 0u) {
        return false;
    }
    if (avoid_roads && wildlife_tile_has_urban_neighbor(isl, types, cfg, wx, wy, 2, 1)) {
        return false;
    }
    return true;
}

template <class Compute>
bool WildlifeIndex::cached(const Island& isl, Slot idx, unsigned question, Compute&& compute) {
    const std::size_t slot = isl.index.valid() ? isl.index.v : 0u;
    if (slot >= tiles_.size()) {
        tiles_.resize(slot + 1u);
    }
    Tiles& t = tiles_[slot];
    if (t.writes != isl.tiles.walk_writes() || t.terrain != isl.terrain ||
        t.flags.size() != isl.tiles.tile_count()) {
        sync_tiles(isl, t);
    }
    std::uint8_t& f = t.flags[static_cast<std::size_t>(idx)];
    const unsigned known = 1u << question;
    const unsigned yes = 8u << question;
    if ((f & known) == 0u) {
        f = static_cast<std::uint8_t>(f | known | (compute() ? yes : 0u));
    }
    return (f & yes) != 0u;
}

void WildlifeIndex::sync_tiles(const Island& isl, Tiles& t) {
    const TileLayer& tl = isl.tiles;
    if (t.terrain != isl.terrain || t.flags.size() != tl.tile_count() ||
        t.stamps.size() != tl.walk_stamps().size()) {
        t.flags.assign(static_cast<std::size_t>(tl.tile_count()), 0u);
    } else {
        // An answer reads the tiles up to 2 away, so a changed chunk forgets that rim as well.
        constexpr std::uint32_t kRim = 2u;
        const std::uint32_t edge = tl.chunk_edge();
        for (std::size_t k = 0; k < t.stamps.size(); ++k) {
            if (t.stamps[k] == tl.walk_stamps()[k]) {
                continue;
            }
            const auto cx = static_cast<std::uint32_t>(k % tl.chunks_x());
            const auto cy = static_cast<std::uint32_t>(k / tl.chunks_x());
            const std::uint32_t x0 = cx * edge < kRim ? 0u : cx * edge - kRim;
            const std::uint32_t y0 = cy * edge < kRim ? 0u : cy * edge - kRim;
            const std::uint32_t x1 = std::min(tl.width(), (cx + 1u) * edge + kRim);
            const std::uint32_t y1 = std::min(tl.height(), (cy + 1u) * edge + kRim);
            for (std::uint32_t y = y0; y < y1; ++y) {
                const auto row = t.flags.begin() + std::ptrdiff_t{y} * tl.width();
                std::fill(row + x0, row + x1, std::uint8_t{0});
            }
        }
    }
    t.stamps = tl.walk_stamps();
    t.writes = tl.walk_writes();
    t.terrain = isl.terrain;
}

bool WildlifeIndex::walkable(const Island& isl, const TypeRegistry& types, const SimConfig& cfg,
                             std::int32_t wx, std::int32_t wy, bool avoid_roads) {
    const Slot idx = isl.tile_index(wx, wy);
    return idx != kNoSlot && cached(isl, idx, avoid_roads ? 0u : 1u, [&] {
               return wildlife_tile_walkable(isl, types, cfg, wx, wy, avoid_roads);
           });
}

bool WildlifeIndex::near_civilization(const Island& isl, const TypeRegistry& types,
                                      const SimConfig& cfg, std::int32_t wx, std::int32_t wy) {
    const Slot idx = isl.tile_index(wx, wy);
    auto compute = [&] { return near_civilization_or_cliff(isl, types, cfg, wx, wy); };
    return idx != kNoSlot ? cached(isl, idx, 2u, compute) : compute();
}

void WildlifeIndex::sync_herds(const WildlifeState& ws) {
    const FigureId last = ws.agents.empty() ? FigureId{} : ws.agents.back().figure;
    if (herd_built_ && herd_agents_ == ws.agents.size() && herd_last_ == last) {
        return;
    }
    herd_built_ = true;
    herd_agents_ = ws.agents.size();
    herd_last_ = last;
    struct Extent {
        std::int32_t x1 = 0, y1 = 0;
        bool any = false;
    };
    std::vector<Extent> extent;
    for (const WildlifeAgent& a : ws.agents) {
        if (!a.island.valid()) {
            continue;
        }
        if (a.island.v >= herds_.size()) {
            herds_.resize(a.island.v + 1u);
        }
        extent.resize(herds_.size());
        Herd& h = herds_[a.island.v];
        Extent& e = extent[a.island.v];
        h.x0 = e.any ? std::min(h.x0, a.home_x) : a.home_x;
        h.y0 = e.any ? std::min(h.y0, a.home_y) : a.home_y;
        e.x1 = e.any ? std::max(e.x1, a.home_x) : a.home_x;
        e.y1 = e.any ? std::max(e.y1, a.home_y) : a.home_y;
        e.any = true;
    }
    extent.resize(herds_.size());
    for (std::size_t i = 0; i < herds_.size(); ++i) {
        Herd& h = herds_[i];
        h.columns = extent[i].any ? (extent[i].x1 - h.x0) / kCell + 1 : 0;
        h.rows = extent[i].any ? (extent[i].y1 - h.y0) / kCell + 1 : 0;
        h.cells.assign(static_cast<std::size_t>(h.columns) * static_cast<std::size_t>(h.rows), {});
    }
    for (const WildlifeAgent& a : ws.agents) {
        if (a.island.valid()) {
            Herd& h = herds_[a.island.v];
            const auto cell = static_cast<std::size_t>(h.row(a.home_y) * h.columns +
                                                       h.column(a.home_x));
            h.cells[cell].push_back(HerdEntry{a.figure, a.home_x, a.home_y});
        }
    }
}

void WildlifeIndex::on_agent_added(const WildlifeState& ws, const WildlifeAgent& ag) {
    if (!herd_built_) {
        return;
    }
    if (herd_agents_ + 1u != ws.agents.size() || !ag.island.valid() ||
        ag.island.v >= herds_.size()) {
        herd_built_ = false; // see on_agent_added's declaration
        return;
    }
    Herd& h = herds_[ag.island.v];
    if (!h.contains(ag.home_x, ag.home_y)) {
        herd_built_ = false;
        return;
    }
    const auto cell = static_cast<std::size_t>(h.row(ag.home_y) * h.columns + h.column(ag.home_x));
    h.cells[cell].push_back(HerdEntry{ag.figure, ag.home_x, ag.home_y});
    herd_agents_ = ws.agents.size();
    herd_last_ = ws.agents.empty() ? FigureId{} : ws.agents.back().figure;
}

void WildlifeIndex::on_agent_removed(const WildlifeState& ws, const WildlifeAgent& ag) {
    if (!herd_built_) {
        return;
    }
    if (herd_agents_ != ws.agents.size() + 1u || !ag.island.valid() ||
        ag.island.v >= herds_.size()) {
        herd_built_ = false; // see on_agent_added's declaration
        return;
    }
    Herd& h = herds_[ag.island.v];
    if (!h.contains(ag.home_x, ag.home_y)) {
        herd_built_ = false;
        return;
    }
    const auto cell = static_cast<std::size_t>(h.row(ag.home_y) * h.columns + h.column(ag.home_x));
    auto& bucket = h.cells[cell];
    bool erased = false;
    for (std::size_t i = 0; i < bucket.size(); ++i) {
        if (bucket[i].figure == ag.figure) {
            bucket[i] = bucket.back();
            bucket.pop_back();
            erased = true;
            break;
        }
    }
    if (!erased) {
        herd_built_ = false;
        return;
    }
    herd_agents_ = ws.agents.size();
    herd_last_ = ws.agents.empty() ? FigureId{} : ws.agents.back().figure;
}

std::optional<FigureId> find_nearest_huntable_prey(const Island& isl, const TypeRegistry& types,
                                                   const SimConfig& cfg,
                                                   const FigureRegistry& figs,
                                                   const WildlifeState& ws, FixedPos origin,
                                                   TileXY start_tile, std::int32_t radius_tiles,
                                                   GoodsId want_ware, WildlifeIndex* idx) {
    const std::int32_t rad = std::max<std::int32_t>(1, radius_tiles);
    const std::int64_t r_q8 = static_cast<std::int64_t>(rad) * 256LL;
    const std::int64_t r_sq = r_q8 * r_q8;
    struct Candidate {
        FigureId id;
        TileXY tile;
        std::int64_t d2 = 0;
    };
    std::vector<Candidate> cands;
    auto consider = [&](const WildlifeAgent& ag) {
        if (ag.island != isl.index || ag.corpse_until != 0u) {
            return;
        }
        const Figure* f = idx != nullptr ? idx->figure_of(figs, ag.figure) : find_figure(figs, ag.figure);
        if (f == nullptr || f->expiry_stamp.has_value() || f->hp == 0u ||
            (f->state_word & kWildlifeDeadStateBit) != 0u || f->job != kJobWildlife) {
            return;
        }
        const WildlifeSpeciesInfo* sp = wildlife_species_info(f->kind);
        if (sp == nullptr || sp->ware != want_ware) {
            return;
        }
        const std::int64_t dx = static_cast<std::int64_t>(f->pos.x) - origin.x;
        const std::int64_t dy = static_cast<std::int64_t>(f->pos.y) - origin.y;
        if (dx < -r_q8 || dx > r_q8 || dy < -r_q8 || dy > r_q8) {
            return;
        }
        const std::int64_t d2 = dx * dx + dy * dy;
        if (d2 > r_sq) {
            return;
        }
        for (const HunterMission& m : ws.missions) {
            if (m.prey == f->id && m.phase != HuntPhase::ReturnHome) {
                return;
            }
        }
        cands.push_back(Candidate{f->id, TileXY{tile_of_q8(f->pos.x), tile_of_q8(f->pos.y)}, d2});
    };
    if (idx != nullptr) {
        idx->any_near(ws, isl.index, tile_of_q8(origin.x), tile_of_q8(origin.y),
                      rad + kWildlifeHomeRadius + 2, [&](const WildlifeAgent& ag) {
                          consider(ag);
                          return false;
                      });
    } else {
        for (const WildlifeAgent& ag : ws.agents) {
            consider(ag);
        }
    }
    std::sort(cands.begin(), cands.end(), [](const Candidate& a, const Candidate& b) {
        return a.d2 != b.d2 ? a.d2 < b.d2 : a.id < b.id;
    });
    std::vector<TileXY> scratch;
    for (const Candidate& c : cands) {
        if (hunt_bfs_path(isl, types, cfg, start_tile, c.tile, nullptr, rad + 6, scratch)) {
            return c.id;
        }
    }
    return std::nullopt;
}

std::vector<TileXY> lodge_doorsteps(const Island& isl, const TypeRegistry& types,
                                    const SimConfig& cfg, std::int32_t x0, std::int32_t y0,
                                    std::int32_t x1, std::int32_t y1) {
    const FootprintBox box{x0, y0, x1, y1};
    std::vector<TileXY> open; // walkable tiles around the building that no stretch has taken yet
    for (std::int32_t y = y0 - 1; y <= y1 + 1; ++y) {
        for (std::int32_t x = x0 - 1; x <= x1 + 1; ++x) {
            if (box.on_perimeter(x, y) && wildlife_tile_walkable(isl, types, cfg, x, y, false)) {
                open.push_back(TileXY{x, y});
            }
        }
    }
    std::vector<TileXY> doors;
    while (!open.empty()) {
        doors.push_back(open.front());
        std::vector<TileXY> stretch{open.front()};
        open.erase(open.begin());
        for (std::size_t i = 0; i < stretch.size(); ++i) {
            const TileXY at = stretch[i];
            std::erase_if(open, [&](const TileXY& q) {
                const bool beside = std::abs(q.x - at.x) + std::abs(q.y - at.y) == 1;
                if (beside) {
                    stretch.push_back(q);
                }
                return beside;
            });
        }
    }
    return doors;
}

void enhanced_wildlife_sweep(void* /*ctx*/, const TickContext& tc, Island& island, std::uint32_t cx,
                             std::uint32_t cy, Effects& fx) {
    if (!tc.rules.forestry_claim_hygiene || tc.wildlife == nullptr) {
        return;
    }
    const std::uint32_t edge = tc.cfg.chunk_edge > 0u ? tc.cfg.chunk_edge : 8u;
    const std::uint32_t chunks_x = (island.tiles.width() + edge - 1u) / edge;
    const std::uint32_t chunks_y = (island.tiles.height() + edge - 1u) / edge;
    if (!tc.wildlife->is_seeded(island.index)) {
        // Guard against multiple fauna_chunks calls on tick 1 before deferred merge sets seeded.
        for (const WildlifeOp& existing : fx.wildlife_ops) {
            if (existing.kind == WildlifeOp::Kind::SeedIsland &&
                existing.island == island.index) {
                return;
            }
        }
        // Single O(N) batched SeedIsland op across EVERY chunk (no 75% chunk skipping on Huge!).
        WildlifeOp seed_op;
        seed_op.kind = WildlifeOp::Kind::SeedIsland;
        seed_op.island = island.index;
        for (std::uint32_t y = 0u; y < chunks_y; ++y) {
            for (std::uint32_t x = 0u; x < chunks_x; ++x) {
                auto slots = compute_chunk_spawn_tiles(island, tc.types, tc.cfg,
                                                       static_cast<std::int32_t>(x),
                                                       static_cast<std::int32_t>(y),
                                                       tc.wildlife_density);
                seed_op.chunk_slots.insert(seed_op.chunk_slots.end(), slots.begin(), slots.end());
            }
        }
        fx.wildlife_ops.push_back(std::move(seed_op));
        return;
    }
    const std::int32_t icx = static_cast<std::int32_t>(cx / edge);
    const std::int32_t icy = static_cast<std::int32_t>(cy / edge);
    if (tc.wildlife_index != nullptr &&
        !tc.wildlife_index->island_may_spawn(island.index, tc.tick) &&
        tc.wildlife_index->chunk_clean_since_sync(island, icx, icy)) {
        return;
    }
    WildlifeOp op;
    op.kind = WildlifeOp::Kind::SyncChunk;
    op.island = island.index;
    op.cx = icx;
    op.cy = icy;
    op.chunk_slots =
        compute_chunk_spawn_tiles(island, tc.types, tc.cfg, icx, icy, tc.wildlife_density);
    fx.wildlife_ops.push_back(std::move(op));
}

bool rest_wildlife(std::uint64_t tick, std::uint32_t t, Figure& fig, const WildlifeState* ws,
                   WildlifeIndex* idx) {
    TransportState& tr = fig.transport;
    const auto ticks = static_cast<std::uint16_t>(t - fig.stamp);
    if (tr.wait <= ticks || tr.next < tr.route.size() || fig.hp == 0u ||
        (fig.state_word & kWildlifeDeadStateBit) != 0u || fig.expiry_stamp.has_value()) {
        return false;
    }
    const WildlifeSpeciesInfo* sp = wildlife_species_info(fig.kind);
    if (sp == nullptr) {
        return false;
    }
    if (sp->is_predator) {
        if (ws == nullptr) {
            return false;
        }
        const WildlifeAgent* ag =
            idx != nullptr ? idx->agent_of(*ws, fig.id) : ws->find_agent(fig.id);
        if (ag == nullptr || ag->corpse_until != 0u || ag->attack_timer > 0u || ag->prey.valid() ||
            tick >= ag->next_hunt_tick) {
            return false;
        }
    }
    tr.wait -= ticks;
    fig.stamp = static_cast<std::uint16_t>(t);
    return true;
}

void tick_wildlife_agent(const TickContext& tc, SerialWorld& sw, Figure& fig) {
    const auto ticks = static_cast<std::uint16_t>(tc.t - fig.stamp);
    fig.stamp = static_cast<std::uint16_t>(tc.t);
    if (fig.expiry_stamp.has_value() || tc.wildlife == nullptr) {
        return;
    }
    const WildlifeAgent* cur_ag = tc.wildlife_index != nullptr
                                      ? tc.wildlife_index->agent_of(*tc.wildlife, fig.id)
                                      : tc.wildlife->find_agent(fig.id);
    if (cur_ag == nullptr) {
        // Legacy kJobWildlife figure without WildlifeAgent metadata -> retire cleanly.
        (void)sw.end_figure(fig, tc.t);
        return;
    }
    WildlifeAgent ag = *cur_ag;
    bool agent_dirty = false;
    auto commit_agent = [&]() {
        if (agent_dirty) {
            WildlifeOp op;
            op.kind = WildlifeOp::Kind::UpsertAgent;
            op.agent = ag;
            sw.fx.wildlife_ops.push_back(std::move(op));
        }
    };

    // 1. Dead corpse state: stay fallen in death anim (0x11) for 15 s (7,500 ticks), then vanish.
    if (ag.corpse_until != 0u || fig.hp == 0u || (fig.state_word & kWildlifeDeadStateBit) != 0u) {
        fig.transport.route.clear();
        fig.transport.next = 0u;
        fig.transport.along = 0u;
        fig.transport.wait = 0u;
        if (ag.corpse_until == 0u) {
            ag.corpse_until = tc.tick + kWildlifeCorpseTicks;
            agent_dirty = true;
            commit_agent();
        } else if (tc.tick >= ag.corpse_until) {
            (void)sw.end_figure(fig, tc.t);
        }
        return;
    }

    const Island* isl = sw.island(ag.island);
    if (isl == nullptr) {
        (void)sw.end_figure(fig, tc.t);
        return;
    }
    if (ticks == 0u) {
        return;
    }
    const Ground ground{*isl, tc.types, tc.cfg, tc.wildlife_index};
    // The agents of this island whose home lies within `reach` tiles, until fn returns true.
    auto any_agent_near = [&](std::int32_t x, std::int32_t y, std::int32_t reach, auto&& fn) {
        if (tc.wildlife_index != nullptr) {
            return tc.wildlife_index->any_near(*tc.wildlife, ag.island, x, y, reach, fn);
        }
        return std::ranges::any_of(tc.wildlife->agents, [&](const WildlifeAgent& a) {
            return a.island == ag.island && std::abs(a.home_x - x) <= reach &&
                   std::abs(a.home_y - y) <= reach && fn(a);
        });
    };

    auto figure_of = [&](FigureId id) {
        return tc.wildlife_index != nullptr ? tc.wildlife_index->figure_of(sw.figures(), id)
                                            : sw.find_figure(id);
    };

    const WildlifeSpeciesInfo* sp = wildlife_species_info(fig.kind);
    const FigureType* ft = tc.types.find_figure_type(fig.kind);
    const std::uint32_t base_speed =
        (ft != nullptr && ft->speed_q24 > 0u) ? ft->speed_q24 : 16000u;
    auto& tr = fig.transport;

    // 2. Active predator attack pose (0x0C): hold ~1.0 s, then deal 170 dmg & consume prey!
    if (ag.attack_timer > 0u) {
        if (ag.attack_timer > ticks) {
            ag.attack_timer -= ticks;
            agent_dirty = true;
            commit_agent();
            return;
        }
        ag.attack_timer = 0u;
        if (ag.prey.valid()) {
            WildlifeOp dmg;
            dmg.kind = WildlifeOp::Kind::DamageWildlife;
            dmg.target = ag.prey;
            dmg.figure = fig.id;
            dmg.amount = sp != nullptr && sp->damage > 0u ? sp->damage : kPredatorDamage;
            dmg.flag = true; // predator kill: releases spawn slot + consumes corpse
            sw.fx.wildlife_ops.push_back(std::move(dmg));
        }
        ag.prey = FigureId{};
        const std::uint64_t jh = det_hash(fig.id.v, tc.tick, 0x5A71ULL);
        ag.next_hunt_tick = tc.tick + kPredatorSatietyTicks + (jh % 30000u);
        agent_dirty = true;
        tr.route.clear();
        tr.next = 0u;
        tr.along = 0u;
        tr.step = TransportStep::Load;
        tr.wait = 1500u;
        commit_agent();
        return;
    }

    // 3. Predator chase logic (RAUBTIER: 116, 126, 131, 201, 503, 529, 530).
    if (sp != nullptr && sp->is_predator) {
        if (ag.prey.valid()) {
            const Figure* prey = figure_of(ag.prey);
            const WildlifeAgent* pag = tc.wildlife_index != nullptr
                                           ? tc.wildlife_index->agent_of(*tc.wildlife, ag.prey)
                                           : tc.wildlife->find_agent(ag.prey);
            if (prey == nullptr || prey->expiry_stamp.has_value() || prey->hp == 0u ||
                (prey->state_word & kWildlifeDeadStateBit) != 0u ||
                (pag != nullptr && pag->corpse_until != 0u)) {
                ag.prey = FigureId{};
                agent_dirty = true;
                tr.route.clear();
                tr.next = 0u;
                tr.along = 0u;
            } else {
                const std::int64_t dx = static_cast<std::int64_t>(prey->pos.x) - fig.pos.x;
                const std::int64_t dy = static_cast<std::int64_t>(prey->pos.y) - fig.pos.y;
                const std::int64_t d2 = dx * dx + dy * dy;
                const std::int64_t max_chase_q8 = 11LL * 256LL;
                if (d2 <= 320LL * 320LL) {
                    // Within ~1.25 tiles: strike prey!
                    fig.dir16 = dir16_delta(dx, dy);
                    tr.route.clear();
                    tr.next = 0u;
                    tr.along = 0u;
                    tr.wait = 0u;
                    ag.attack_timer = 500u; // 1.0 s attack pose (0x0C)
                    agent_dirty = true;
                    commit_agent();
                    return;
                }
                if (d2 > max_chase_q8 * max_chase_q8) {
                    ag.prey = FigureId{};
                    agent_dirty = true;
                    tr.route.clear();
                    tr.next = 0u;
                    tr.along = 0u;
                } else {
                    // Chase directly at 2.2x predator sprint speed if tile ahead is walkable.
                    tr.wait = 0u;
                    tr.step = TransportStep::ToSource;
                    tr.route = {fig.pos, prey->pos};
                    tr.next = 1u;
                    tr.along = 0u;
                    const FixedPos prev = fig.pos;
                    WalkRef walk{tr.route, tr.next, tr.along};
                    const std::uint32_t sprint = (base_speed * 11u) / 5u;
                    (void)walk_ticks(fig.pos, walk, ticks, sprint);
                    if (!segment_walkable(ground, tile_of_q8(prev.x),
                                          tile_of_q8(prev.y), tile_of_q8(fig.pos.x),
                                          tile_of_q8(fig.pos.y), true)) {
                        fig.pos = prev;
                        ag.prey = FigureId{};
                        // Cooldown before re-hunting so a predator blocked by a crop field or hill
                        // never re-acquires the same unreachable prey every 100 ms tick.
                        const std::uint64_t ch = det_hash(fig.id.v, tc.tick, 0xC4A5ULL);
                        ag.next_hunt_tick = tc.tick + 2500u + (ch % 1500u);
                        agent_dirty = true;
                        tr.route.clear();
                        tr.next = 0u;
                        tr.along = 0u;
                        tr.step = TransportStep::Load;
                        tr.wait = 1000u + static_cast<std::uint32_t>((ch >> 16) % 1000u);
                    } else if (fig.pos != prev) {
                        fig.dir16 = dir16_delta(static_cast<std::int64_t>(fig.pos.x) - prev.x,
                                                static_cast<std::int64_t>(fig.pos.y) - prev.y);
                    }
                    commit_agent();
                    return;
                }
            }
        } else if (tc.tick >= ag.next_hunt_tick) {
            const std::int64_t sight_q8 = static_cast<std::int64_t>(kPredatorSightTiles) * 256LL;
            const std::int64_t sight_sq = sight_q8 * sight_q8;
            const std::int32_t pred_tx = tile_of_q8(fig.pos.x);
            const std::int32_t pred_ty = tile_of_q8(fig.pos.y);
            // Every wildlife animal roams within +-kWildlifeHomeRadius of its home tile, so peers
            // whose home lies farther than 2*sight + home_radius + 2 tiles away cannot be in range.
            const std::int32_t pred_home_cull =
                kPredatorSightTiles * 2 + kWildlifeHomeRadius + 2;
            FigureId best_prey{};
            std::int64_t best_d2 = sight_sq + 1LL;
            std::uint32_t nearby_game = 0u;
            any_agent_near(pred_tx, pred_ty, pred_home_cull, [&](const WildlifeAgent& other) {
                if (other.figure == fig.id || other.corpse_until != 0u) {
                    return false;
                }
                const Figure* pf = figure_of(other.figure);
                if (pf == nullptr || pf->expiry_stamp.has_value() || pf->hp == 0u ||
                    (pf->state_word & kWildlifeDeadStateBit) != 0u) {
                    return false;
                }
                const WildlifeSpeciesInfo* pinfo = wildlife_species_info(pf->kind);
                const std::int64_t dx = static_cast<std::int64_t>(pf->pos.x) - fig.pos.x;
                const std::int64_t dy = static_cast<std::int64_t>(pf->pos.y) - fig.pos.y;
                if (pinfo != nullptr && pinfo->ware == kGoodsFleischtier &&
                    dx >= -sight_q8 * 2 && dx <= sight_q8 * 2 &&
                    dy >= -sight_q8 * 2 && dy <= sight_q8 * 2) {
                    ++nearby_game;
                }
                if (!predator_hunts_prey(fig.kind, pf->kind)) {
                    return false;
                }
                if (dx < -sight_q8 || dx > sight_q8 || dy < -sight_q8 || dy > sight_q8) {
                    return false;
                }
                const std::int64_t d2 = dx * dx + dy * dy;
                // The nearest reachable one; of two at the same distance the older figure.
                if ((d2 < best_d2 || (d2 == best_d2 && pf->id < best_prey)) &&
                    fixed_segment_walkable(ground, fig.pos, pf->pos, true, false)) {
                    best_d2 = d2;
                    best_prey = pf->id;
                }
                return false;
            });
            // Keep predators from hunting the last remaining Fleischtier near a lodge to extinction.
            if (best_prey.valid()) {
                const Figure* bpf = sw.find_figure(best_prey);
                const WildlifeSpeciesInfo* binfo =
                    bpf != nullptr ? wildlife_species_info(bpf->kind) : nullptr;
                if (binfo != nullptr && binfo->ware == kGoodsFleischtier && nearby_game < 2u) {
                    best_prey = FigureId{};
                }
            }
            if (best_prey.valid()) {
                ag.prey = best_prey;
                tr.wait = 0u;
                tr.route.clear();
                tr.next = 0u;
                tr.along = 0u;
                agent_dirty = true;
                commit_agent();
                return;
            }
            // Deterministically stagger re-scans across ticks so predators never scan in lockstep.
            ag.next_hunt_tick = tc.tick + 1000u + static_cast<std::uint64_t>((fig.id.v & 31u) * 32u);
            agent_dirty = true;
        }
    }

    // 4. Advance ongoing stroll segment.
    if (!tr.route.empty() && tr.next < tr.route.size()) {
        const FixedPos prev = fig.pos;
        const std::int32_t prev_tx = tile_of_q8(prev.x);
        const std::int32_t prev_ty = tile_of_q8(prev.y);
        // Copy endpoint by value BEFORE walk_ticks, which clears tr.route on arrival (Review #1).
        const FixedPos dest_pt = tr.route.back();
        const std::int32_t dest_tx = tile_of_q8(dest_pt.x);
        const std::int32_t dest_ty = tile_of_q8(dest_pt.y);
        // Wildlife NEVER walks onto town roads or between houses, even when returning home.
        constexpr bool step_avoid_roads = true;
        WalkRef walk{tr.route, tr.next, tr.along};
        const auto rest = walk_ticks(fig.pos, walk, ticks, base_speed);
        const std::int32_t next_tx = tile_of_q8(fig.pos.x);
        const std::int32_t next_ty = tile_of_q8(fig.pos.y);
        const bool arrived = rest.has_value();
        const bool same_tile = (next_tx == prev_tx && next_ty == prev_ty);
        // Evaluate tile walkability lazily: on 96% of ticks the animal stays inside the same tile
        // and only needs 1 check instead of 3 (prev_ok, dest_ok, next_ok).
        const bool next_ok =
            ground.walkable(next_tx, next_ty, step_avoid_roads);
        const bool next_evac_ok =
            next_ok ||
            ground.walkable(next_tx, next_ty, false);
        bool step_path_ok = next_ok;
        if (step_path_ok && !same_tile) {
            step_path_ok = segment_walkable(ground, prev_tx, prev_ty, next_tx,
                                            next_ty, step_avoid_roads);
        }
        // Permit smooth evacuation off an invalidated tile (e.g. a newly planted potato field,
        // urban rim, or hill border) toward a genuinely walkable wilderness destination. Never
        // reject the step when crossing from an invalid source tile onto a valid neighbor or along
        // a multi-tile BFS escape path across non-blocking crops.
        const bool dest_wild_ok =
            ground.walkable(dest_tx, dest_ty, step_avoid_roads);
        const bool evacuating_source =
            !step_path_ok && dest_wild_ok &&
            ((same_tile && !arrived && (fig.pos != prev || base_speed == 0u)) ||
             (!same_tile && next_evac_ok &&
              !ground.walkable(prev_tx, prev_ty, step_avoid_roads)));
        if (!step_path_ok && !evacuating_source) {
            fig.pos = prev;
            tr.route.clear();
            tr.next = 0u;
            tr.along = 0u;
            tr.step = TransportStep::Load;
            // Always hold a calm pause (>= 0.8s) on rejection so a blocked animal can NEVER
            // ping-pong Walk <-> Idle every 100 ms tick ("Zappelanimation").
            const std::uint64_t rh = det_hash(fig.id.v, tc.tick, 0xE7ACULL);
            const bool cur_invalid =
                same_tile ? !next_ok
                          : !ground.walkable(prev_tx, prev_ty, true);
            tr.wait = cur_invalid ? (400u + static_cast<std::uint32_t>(rh % 300u))
                                  : (1000u + static_cast<std::uint32_t>(rh % 800u));
            commit_agent();
            return;
        }
        if (fig.pos != prev) {
            fig.dir16 = dir16_delta(static_cast<std::int64_t>(fig.pos.x) - prev.x,
                                    static_cast<std::int64_t>(fig.pos.y) - prev.y);
        }
        if (arrived) {
            const std::uint64_t h = det_hash(fig.id.v, tc.tick, 0x51A7ULL);
            tr.step = TransportStep::Load;
            tr.wait = 1000u + static_cast<std::uint32_t>(h % 1600u); // 2.0-5.2 s calm graze/idle
        }
        commit_agent();
        return;
    }

    // 5. Graze / idle wait between strolls.
    if (tr.wait > ticks) {
        tr.wait -= ticks;
        commit_agent();
        return;
    }
    tr.wait = 0u;

    // 6. Pick next wander waypoint inside authentic +-7 home box.
    const std::int32_t cur_x = tile_of_q8(fig.pos.x);
    const std::int32_t cur_y = tile_of_q8(fig.pos.y);
    auto tile_crowded_by_peer = [&](std::int32_t gx, std::int32_t gy) -> bool {
        if (tc.wildlife == nullptr) {
            return false;
        }
        const std::int32_t peer_home_cull = kWildlifeHomeRadius + 2;
        return any_agent_near(gx, gy, peer_home_cull, [&](const WildlifeAgent& peer) {
            if (peer.figure == fig.id || peer.corpse_until != 0u) {
                return false;
            }
            const Figure* pf = figure_of(peer.figure);
            if (pf == nullptr || pf->expiry_stamp.has_value()) {
                return false;
            }
            const std::int32_t px = tile_of_q8(pf->pos.x);
            const std::int32_t py = tile_of_q8(pf->pos.y);
            if (std::max(std::abs(px - gx), std::abs(py - gy)) <= 1) {
                return true;
            }
            if (!pf->transport.route.empty()) {
                const FixedPos& pg = pf->transport.route.back();
                if (std::max(std::abs(tile_of_q8(pg.x) - gx), std::abs(tile_of_q8(pg.y) - gy)) <=
                    1) {
                    return true;
                }
            }
            return false;
        });
    };
    const bool cur_walkable = ground.walkable(cur_x, cur_y, true);
    if (cur_walkable) {
        std::optional<FixedPos> best_goal;
        int best_turn = 100;
        for (std::uint32_t attempt = 0u; attempt < 8u; ++attempt) {
            const std::uint64_t h = det_hash(fig.id.v, tc.tick + attempt * 97u, 0xBEEFULL);
            std::int32_t gx = cur_x + static_cast<std::int32_t>(h % 9u) - 4;
            std::int32_t gy = cur_y + static_cast<std::int32_t>((h >> 8) % 9u) - 4;
            // Authentic +-7 bounce back toward forest home tile.
            if (gx < ag.home_x - kWildlifeHomeRadius) {
                gx = ag.home_x - kWildlifeHomeRadius + 2;
            } else if (gx > ag.home_x + kWildlifeHomeRadius) {
                gx = ag.home_x + kWildlifeHomeRadius - 2;
            }
            if (gy < ag.home_y - kWildlifeHomeRadius) {
                gy = ag.home_y - kWildlifeHomeRadius + 2;
            } else if (gy > ag.home_y + kWildlifeHomeRadius) {
                gy = ag.home_y + kWildlifeHomeRadius - 2;
            }
            if (gx == cur_x && gy == cur_y) {
                continue;
            }
            if (!segment_walkable(ground, cur_x, cur_y, gx, gy, true)) {
                continue;
            }
            // Avoid steering into player-owned cleared town tiles (neutral_owner = 15 is wilderness;
            // owner 0..14 are player cities!).
            const Slot gidx = isl->tile_index(gx, gy);
            if (gidx != kNoSlot && isl->tiles.owner(gidx) != tc.cfg.neutral_owner) {
                const std::uint32_t gobj = isl->tiles.object(gidx);
                const BuildingType* gbt = gobj ? tc.types.find(TypeId{gobj}) : nullptr;
                if (gbt == nullptr || !is_fauna_cover(*gbt, tc.types)) {
                    continue;
                }
            }
            if (ground.near_civilization(gx, gy) ||
                (attempt < 6u && tile_crowded_by_peer(gx, gy))) {
                continue;
            }
            const std::int32_t jx = static_cast<std::int32_t>((h >> 16) % 97u) - 48;
            const std::int32_t jy = static_cast<std::int32_t>((h >> 24) % 97u) - 48;
            const FixedPos goal{gx * 256 + 128 + jx, gy * 256 + 128 + jy};
            if (!fixed_segment_walkable(ground, fig.pos, goal, true, false)) {
                continue;
            }
            // Prefer gentle heading turns over sudden 180-degree flips during idle wandering.
            const std::uint8_t cand_dir =
                dir16_delta(static_cast<std::int64_t>(goal.x) - fig.pos.x,
                            static_cast<std::int64_t>(goal.y) - fig.pos.y);
            const int ddiff = std::abs(static_cast<int>(cand_dir) - static_cast<int>(fig.dir16));
            const int turn = std::min(ddiff, 16 - ddiff);
            if (!best_goal || turn < best_turn) {
                best_goal = goal;
                best_turn = turn;
                if (turn <= 3) {
                    break;
                }
            }
        }
        if (best_goal) {
            tr.route = {fig.pos, *best_goal};
            tr.next = 1u;
            tr.along = 0u;
            tr.step = TransportStep::ToSource;
            fig.dir16 = dir16_delta(static_cast<std::int64_t>(best_goal->x) - fig.pos.x,
                                    static_cast<std::int64_t>(best_goal->y) - fig.pos.y);
            commit_agent();
            return;
        }
    }
    // Unstuck / evacuation fallback: prefer orthogonal wilderness neighbors first (cannot clip a
    // blocked corner tile), then validated diagonals, then a short bounded BFS off newly planted
    // crop fields / urban margins. Route through tile_centre(cur) when off-center so the exit step
    // never clips an adjacent blocked hill/rock corner. If truly boxed in, retire cleanly.
    {
        static constexpr std::array<TileXY, 8> kNeigh = {{
            {0, -1}, {1, 0}, {0, 1}, {-1, 0}, // orthogonal first
            {1, -1}, {1, 1}, {-1, 1}, {-1, -1},
        }};
        const std::uint64_t rot_seed = det_hash(fig.id.v, tc.tick / 1000u, 0x57E9ULL);
        TileXY best_step{cur_x, cur_y};
        std::int64_t best_score = std::numeric_limits<std::int64_t>::max();
        bool found_step = false;
        const FixedPos cur_center{cur_x * 256 + 128, cur_y * 256 + 128};
        for (std::size_t k = 0; k < kNeigh.size(); ++k) {
            const std::size_t idx =
                (k < 4u) ? ((k + static_cast<std::size_t>(rot_seed & 3u)) & 3u)
                         : (4u + ((k - 4u + static_cast<std::size_t>((rot_seed >> 2) & 3u)) & 3u));
            const TileXY d = kNeigh[idx];
            const std::int32_t nx = cur_x + d.x;
            const std::int32_t ny = cur_y + d.y;
            if (!ground.walkable(nx, ny, true)) {
                continue;
            }
            const bool diag = (d.x != 0 && d.y != 0);
            if (diag) {
                if (!ground.walkable(cur_x + d.x, cur_y, true) ||
                    !ground.walkable(cur_x, cur_y + d.y, true)) {
                    continue;
                }
            }
            const std::int64_t hx = static_cast<std::int64_t>(nx) - ag.home_x;
            const std::int64_t hy = static_cast<std::int64_t>(ny) - ag.home_y;
            // Strongly prefer orthogonal escapes over diagonal ones.
            const std::int64_t sc = hx * hx + hy * hy + (diag ? 1000LL : 0LL);
            if (!found_step || sc < best_score) {
                best_score = sc;
                best_step = TileXY{nx, ny};
                found_step = true;
            }
        }
        if (found_step) {
            const FixedPos goal{best_step.x * 256 + 128, best_step.y * 256 + 128};
            const bool direct_ok =
                fixed_segment_walkable(ground, fig.pos, goal, true, !cur_walkable);
            tr.route.clear();
            tr.route.push_back(fig.pos);
            if (!direct_ok && fig.pos != cur_center) {
                tr.route.push_back(cur_center);
            }
            tr.route.push_back(goal);
            tr.next = 1u;
            tr.along = 0u;
            tr.step = TransportStep::ToSource;
            const FixedPos first_leg = tr.route[1];
            fig.dir16 = dir16_delta(static_cast<std::int64_t>(first_leg.x) - fig.pos.x,
                                    static_cast<std::int64_t>(first_leg.y) - fig.pos.y);
            commit_agent();
            return;
        }
        // Stranded deeper inside newly planted crops or urban margin: BFS a clean orthogonal exit
        // back to wilderness tiles before retiring.
        std::vector<TileXY> esc;
        if (!cur_walkable && wildlife_escape_bfs(ground, {cur_x, cur_y}, esc)) {
            tr.route.clear();
            tr.route.push_back(fig.pos);
            if (fig.pos != cur_center) {
                tr.route.push_back(cur_center);
            }
            for (std::size_t ei = 1u; ei < esc.size(); ++ei) {
                tr.route.push_back(FixedPos{esc[ei].x * 256 + 128, esc[ei].y * 256 + 128});
            }
            tr.next = 1u;
            tr.along = 0u;
            tr.step = TransportStep::ToSource;
            const FixedPos first_leg = tr.route[1];
            fig.dir16 = dir16_delta(static_cast<std::int64_t>(first_leg.x) - fig.pos.x,
                                    static_cast<std::int64_t>(first_leg.y) - fig.pos.y);
            commit_agent();
            return;
        }
        (void)sw.end_figure(fig, tc.t);
        return;
    }
}

void tick_hunter_lodge(const TickContext& tc, Island& island, City& city, Building& b,
                       const BuildingType& type, Effects& fx) {
    auto* inert = std::get_if<Inert>(&b.payload);
    if (inert == nullptr || !tc.rules.forestry_claim_hygiene || tc.wildlife == nullptr) {
        return;
    }
    // Exact 500-tick (1.0 s) step gate of (tProdJagdhaus).
    if (static_cast<std::uint16_t>(static_cast<std::uint16_t>(tc.t) - inert->last) <
        kStepTicksHunter) {
        return;
    }
    inert->last = static_cast<std::uint16_t>(inert->last + kStepTicksHunter);
    inert->status.shows_icons = tc.players.volk(city.owner) == 1u;

    const HuntProducts mode =
        tc.hunting != nullptr ? tc.hunting->products(b.id) : HuntProducts{};
    if (!mode.food && !mode.hides) {
        return; // Both lines switched off -> frozen activity & idle upkeep (8g).
    }

    HunterLodgeState st;
    if (const HunterLodgeState* existing = tc.wildlife->find_lodge(b.id)) {
        st = *existing;
    } else {
        st.lodge = b.id;
    }

    // Authentic 127/128 EMA decay per 1.0 s step (tProdHandwerkDual / tProdJagdhaus).
    st.activity[0] = (st.activity[0] * 127u) >> 7u;
    st.activity[1] = (st.activity[1] * 127u) >> 7u;

    const std::uint32_t need =
        (type.has_prod && !type.prod.input_per_step.empty() && type.prod.input_per_step[0] > 0u)
            ? type.prod.input_per_step[0]
            : 57u;
    const std::uint32_t rate =
        (type.has_prod && !type.prod.output_per_step.empty() && type.prod.output_per_step[0] > 0u)
            ? type.prod.output_per_step[0]
            : 43u;
    const std::uint32_t cap =
        (type.has_prod && !type.prod.capacity.empty() && type.prod.capacity[0] > 0u)
            ? type.prod.capacity[0]
            : 1024u;

    bool want_dispatch = false;
    if (!inert->suspended) {
        // Authentic tProdJagdhaus rule: conversion skips while worker_out > 0!
        const std::uint32_t ratio =
            st.workers_out > 0u ? 0u : std::min<std::uint32_t>(128u, (st.raw << 7u) / need);
        const bool blocked_before = inert->blocked;
        Status reported = Status::None;
        bool full_any = false;
        if (st.workers_out == 0u) {
            const bool food_full = mode.food && st.out[0] >= cap;
            const bool hides_full = mode.hides && st.out[1] >= cap;
            const bool all_full = (!mode.food || food_full) && (!mode.hides || hides_full);
            if (all_full) {
                reported = Status::StorageFull;
                full_any = true;
            } else if (ratio < 64u) {
                reported = Status::MissingInput;
            } else {
                const std::uint32_t total = (rate * ratio) >> 7u;
                // Split ratio in 1/128: 64:64 when both lines enabled, 128:0 or 0:128 when single-line.
                const std::uint32_t split =
                    (mode.food && mode.hides) ? 64u : (mode.food ? 128u : 0u);
                const std::uint32_t food_share = (split * total) >> 7u;
                const std::uint32_t hides_share = ((128u - split) * total) >> 7u;
                bool produced = false;
                if (mode.food) {
                    if (st.out[0] < cap) {
                        st.out[0] += food_share;
                        st.activity[0] += food_share << 4u;
                        produced = true;
                    } else {
                        full_any = true;
                    }
                }
                if (mode.hides) {
                    if (st.out[1] < cap) {
                        st.out[1] += hides_share;
                        st.activity[1] += hides_share << 4u;
                        produced = true;
                    } else {
                        full_any = true;
                    }
                }
                if (produced) {
                    st.raw -= std::min(st.raw, (ratio * need) >> 7u);
                }
                if (full_any) {
                    reported = Status::StorageFull;
                } else if (produced) {
                    inert->status.clear(0x0Eu);
                    inert->blocked = false;
                }
            }
            if (reported != Status::None) {
                const bool msg = inert->status.report(reported, tc.t, kRepeatHunterStatus);
                inert->blocked = true;
                if (msg) {
                    SimEvent ev;
                    ev.kind = SimEventKind::StatusMessage;
                    ev.tick = tc.tick;
                    ev.player = city.owner;
                    ev.building = b.id;
                    ev.code = static_cast<std::uint32_t>(reported);
                    fx.ui.push_back(ev);
                }
            }
            if (inert->blocked != blocked_before) {
                SimEvent ev;
                ev.kind = SimEventKind::BlockedChanged;
                ev.tick = tc.tick;
                ev.player = city.owner;
                ev.building = b.id;
                ev.code = inert->blocked ? 1u : 0u;
                ev.x = b.x;
                ev.y = b.y;
                fx.ui.push_back(ev);
            }
            if (!all_full && ratio < 128u) {
                want_dispatch = true;
            }
        }
    }

    WildlifeOp op;
    op.kind = WildlifeOp::Kind::HunterStep;
    op.island = island.index;
    op.lodge = b.id;
    op.city = CityRef{island.index, city.number};
    op.owner = city.owner;
    op.raw = st.raw;
    op.out = st.out;
    op.activity = st.activity;
    op.flag = want_dispatch;
    op.figure_kind =
        (type.has_prod && !type.prod.figure_ids.empty() && type.prod.figure_ids[0] != 0u)
            ? type.prod.figure_ids[0]
            : kHunterFigureKindId;
    op.radius = type.action_radius > 0u ? static_cast<std::int32_t>(type.action_radius) : 8;
    const FootprintBox box = building_box(b, &type);
    if (const auto door = find_lodge_doorstep(island, tc.types, tc.cfg, box)) {
        op.pos = FixedPos{door->x * 256 + 128, door->y * 256 + 128};
    } else {
        op.pos = spawn_position(b, type);
    }
    fx.wildlife_ops.push_back(std::move(op));
}

void tick_hunter_worker(const TickContext& tc, SerialWorld& sw, Figure& fig) {
    const auto ticks = static_cast<std::uint16_t>(tc.t - fig.stamp);
    fig.stamp = static_cast<std::uint16_t>(tc.t);
    if (fig.expiry_stamp.has_value() || tc.wildlife == nullptr) {
        return;
    }
    // Both Hunter (805 -> transport.target) and Fur Trapper (824 -> home) share job 0x0d!
    const bool is_fur_trapper = fig.home.valid();
    const BuildingId lodge_id = is_fur_trapper ? fig.home : fig.transport.target;
    if (!lodge_id.valid()) {
        (void)sw.end_figure(fig, tc.t);
        return;
    }
    const Island* isl = sw.island(island_of(lodge_id));
    const Building* lodge = isl != nullptr ? isl->find_building(lodge_id) : nullptr;
    const BuildingType* bt = lodge != nullptr ? tc.types.find(lodge->type) : nullptr;
    if (isl == nullptr || lodge == nullptr || bt == nullptr ||
        (bt->cls != RuntimeClass::Hunter && bt->cls != RuntimeClass::FurTrapper)) {
        WildlifeOp fin;
        fin.kind = WildlifeOp::Kind::HunterFinish;
        fin.lodge = lodge_id;
        fin.figure = fig.id;
        sw.fx.wildlife_ops.push_back(std::move(fin));
        (void)sw.end_figure(fig, tc.t);
        return;
    }
    if (ticks == 0u) {
        return;
    }

    const GoodsId want_ware =
        bt->cls == RuntimeClass::FurTrapper ? kGoodsPelztier : kGoodsFleischtier;
    const std::int32_t lodge_rad =
        bt->action_radius > 0u ? static_cast<std::int32_t>(bt->action_radius) : 8;
    const FootprintBox box = building_box(*lodge, bt);
    const FigureType* ft = tc.types.find_figure_type(fig.kind);
    const std::uint32_t speed =
        (ft != nullptr && ft->speed_q24 > 0u) ? ft->speed_q24 : 24000u;

    HunterMission m;
    if (const HunterMission* existing = tc.wildlife->find_mission(fig.id)) {
        m = *existing;
    } else {
        m.figure = fig.id;
        m.phase = fig.cargo_88 > 0u ? HuntPhase::ReturnHome : HuntPhase::Approach;
    }
    auto save_mission = [&]() {
        WildlifeOp op;
        op.kind = WildlifeOp::Kind::UpsertMission;
        op.mission = m;
        sw.fx.wildlife_ops.push_back(std::move(op));
    };
    auto finish_at_lodge = [&]() {
        if (fig.cargo_88 > 0u) {
            sw.fx.store_deltas.push_back(
                StoreDelta{lodge_id, StoreDelta::Store::Input, 0u, std::int64_t{fig.cargo_88}});
            fig.cargo_88 = 0u;
        }
        WildlifeOp fin;
        fin.kind = WildlifeOp::Kind::HunterFinish;
        fin.lodge = lodge_id;
        fin.figure = fig.id;
        sw.fx.wildlife_ops.push_back(std::move(fin));
        (void)sw.end_figure(fig, tc.t);
    };

    auto& tr = fig.transport;
    auto here = [&]() { return TileXY{tile_of_q8(fig.pos.x), tile_of_q8(fig.pos.y)}; };
    if (box.inside(here().x, here().y)) {
        if (const auto door = find_lodge_doorstep(*isl, tc.types, tc.cfg, box)) {
            fig.pos = FixedPos{door->x * 256 + 128, door->y * 256 + 128};
        }
    }

    auto start_return_home = [&]() {
        m.phase = HuntPhase::ReturnHome;
        m.timer = 0u;
        tr.route.clear();
        tr.next = 0u;
        tr.along = 0u;
        tr.step = TransportStep::ToHome;
        if (box.on_perimeter(here().x, here().y)) {
            finish_at_lodge();
            return;
        }
        std::vector<TileXY> back;
        if (hunt_bfs_path(*isl, tc.types, tc.cfg, here(),
                          TileXY{(box.x0 + box.x1) / 2, (box.y0 + box.y1) / 2}, &box,
                          lodge_rad + 8, back)) {
            WalkRef walk{tr.route, tr.next, tr.along};
            start_walk(fig.pos, back, walk);
            save_mission();
        } else {
            finish_at_lodge();
        }
    };

    // Phase 1: Aim & shoot bow (0x0C animation) -> deals 50 dmg!
    if (m.phase == HuntPhase::Shoot) {
        tr.route.clear();
        tr.next = 0u;
        tr.along = 0u;
        if (m.timer > ticks) {
            m.timer -= ticks;
            save_mission();
            return;
        }
        m.timer = 0u;
        const Figure* prey = sw.find_figure(m.prey);
        if (prey == nullptr || prey->expiry_stamp.has_value()) {
            start_return_home();
            return;
        }
        if (prey->hp > 0u && (prey->state_word & kWildlifeDeadStateBit) == 0u) {
            WildlifeOp dmg;
            dmg.kind = WildlifeOp::Kind::DamageWildlife;
            dmg.target = m.prey;
            dmg.figure = fig.id;
            dmg.amount = kHunterBowDamage;
            dmg.flag = false; // hunter kill -> leaves lootable corpse (0x11) for 15 s
            sw.fx.wildlife_ops.push_back(std::move(dmg));
            if (prey->hp > kHunterBowDamage) {
                // Tougher animal (80-100 HP) survived first arrow -> shoot again!
                m.phase = HuntPhase::Approach;
                save_mission();
                return;
            }
        }
        // Prey killed (or already dead corpse) -> walk to corpse and butcher!
        m.phase = HuntPhase::ToCorpse;
        std::vector<TileXY> path;
        const TileXY pt{tile_of_q8(prey->pos.x), tile_of_q8(prey->pos.y)};
        if (hunt_bfs_path(*isl, tc.types, tc.cfg, here(), pt, nullptr, lodge_rad + 8, path)) {
            tr.step = TransportStep::ToSource;
            WalkRef walk{tr.route, tr.next, tr.along};
            start_walk(fig.pos, path, walk);
            save_mission();
        } else {
            start_return_home();
        }
        return;
    }

    // Phase 3: Kneel & loot corpse (0x07 animation) -> load raw game & remove corpse!
    if (m.phase == HuntPhase::Loot) {
        tr.route.clear();
        tr.next = 0u;
        tr.along = 0u;
        if (m.timer > ticks) {
            m.timer -= ticks;
            save_mission();
            return;
        }
        m.timer = 0u;
        const Figure* prey = sw.find_figure(m.prey);
        if (prey != nullptr && !prey->expiry_stamp.has_value()) {
            const WildlifeSpeciesInfo* sp = wildlife_species_info(prey->kind);
            const std::uint32_t raw_amt =
                (sp != nullptr && sp->raw_88 > 0u) ? sp->raw_88 : 768u;
            fig.cargo_goods = (sp != nullptr && sp->ware != 0u) ? sp->ware : want_ware;
            fig.cargo_88 = raw_amt;
            WildlifeOp cons;
            cons.kind = WildlifeOp::Kind::ConsumeCorpse;
            cons.target = prey->id;
            sw.fx.wildlife_ops.push_back(std::move(cons));
        }
        start_return_home();
        return;
    }

    // Phase 4: Walk home carrying game (0x05 Carry) -> credit raw & enter hut!
    if (m.phase == HuntPhase::ReturnHome) {
        if (box.on_perimeter(here().x, here().y)) {
            finish_at_lodge();
            return;
        }
        if (!tr.route.empty() && tr.next < tr.route.size()) {
            const FixedPos prev = fig.pos;
            WalkRef walk{tr.route, tr.next, tr.along};
            const auto rest = walk_ticks(fig.pos, walk, ticks, speed);
            if (fig.pos != prev) {
                fig.dir16 = dir16_delta(static_cast<std::int64_t>(fig.pos.x) - prev.x,
                                        static_cast<std::int64_t>(fig.pos.y) - prev.y);
            }
            if (!rest.has_value()) {
                return;
            }
        }
        if (box.on_perimeter(here().x, here().y)) {
            finish_at_lodge();
            return;
        }
        start_return_home();
        return;
    }

    // Phase 2: Walk to dead prey corpse!
    if (m.phase == HuntPhase::ToCorpse) {
        const Figure* prey = sw.find_figure(m.prey);
        if (prey == nullptr || prey->expiry_stamp.has_value()) {
            start_return_home();
            return;
        }
        const std::int64_t dx = static_cast<std::int64_t>(prey->pos.x) - fig.pos.x;
        const std::int64_t dy = static_cast<std::int64_t>(prey->pos.y) - fig.pos.y;
        if (dx * dx + dy * dy <= 384LL * 384LL) {
            fig.dir16 = dir16_delta(dx, dy);
            tr.route.clear();
            tr.next = 0u;
            tr.along = 0u;
            tr.step = TransportStep::Load;
            m.phase = HuntPhase::Loot;
            m.timer = 800u; // 1.6 s butcher/loot pose (0x07)
            save_mission();
            return;
        }
        if (!tr.route.empty() && tr.next < tr.route.size()) {
            const FixedPos prev = fig.pos;
            WalkRef walk{tr.route, tr.next, tr.along};
            const auto rest = walk_ticks(fig.pos, walk, ticks, speed);
            if (fig.pos != prev) {
                fig.dir16 = dir16_delta(static_cast<std::int64_t>(fig.pos.x) - prev.x,
                                        static_cast<std::int64_t>(fig.pos.y) - prev.y);
            }
            if (!rest.has_value()) {
                return;
            }
        }
        const std::int64_t dx2 = static_cast<std::int64_t>(prey->pos.x) - fig.pos.x;
        const std::int64_t dy2 = static_cast<std::int64_t>(prey->pos.y) - fig.pos.y;
        if (dx2 * dx2 + dy2 * dy2 <= 512LL * 512LL) {
            fig.dir16 = dir16_delta(dx2, dy2);
            tr.route.clear();
            tr.next = 0u;
            tr.along = 0u;
            tr.step = TransportStep::Load;
            m.phase = HuntPhase::Loot;
            m.timer = 800u;
            save_mission();
            return;
        }
        std::vector<TileXY> path;
        if (m.repaths < 3u &&
            hunt_bfs_path(*isl, tc.types, tc.cfg, here(),
                          TileXY{tile_of_q8(prey->pos.x), tile_of_q8(prey->pos.y)}, nullptr,
                          lodge_rad + 8, path)) {
            ++m.repaths;
            tr.step = TransportStep::ToSource;
            WalkRef walk{tr.route, tr.next, tr.along};
            start_walk(fig.pos, path, walk);
            save_mission();
        } else {
            start_return_home();
        }
        return;
    }

    // Phase 0: Approach live prey until within 4.0-tile bow range!
    const Figure* prey = m.prey.valid() ? sw.find_figure(m.prey) : nullptr;
    if (prey == nullptr || prey->expiry_stamp.has_value()) {
        // Acquire a fresh live prey in reach if initial target vanished.
        const auto next_prey = find_nearest_huntable_prey(
            *isl, tc.types, tc.cfg, sw.figures(), *tc.wildlife, box.center_q8(), here(), lodge_rad,
            want_ware, tc.wildlife_index);
        if (!next_prey) {
            start_return_home();
            return;
        }
        m.prey = *next_prey;
        prey = sw.find_figure(m.prey);
        if (prey == nullptr) {
            start_return_home();
            return;
        }
    }
    if (prey->hp == 0u || (prey->state_word & kWildlifeDeadStateBit) != 0u) {
        m.phase = HuntPhase::ToCorpse;
        tr.route.clear();
        tr.next = 0u;
        tr.along = 0u;
        save_mission();
        return;
    }

    auto enter_bow_shot = [&](std::int64_t dx, std::int64_t dy) {
        fig.dir16 = dir16_delta(dx, dy);
        tr.route.clear();
        tr.next = 0u;
        tr.along = 0u;
        tr.step = TransportStep::Load;
        m.phase = HuntPhase::Shoot;
        m.timer = 700u; // 1.4 s bow draw + release (0x0C)
        save_mission();
        SimEvent vfx;
        vfx.kind = SimEventKind::CombatVfx;
        vfx.tick = tc.tick;
        vfx.player = fig.owner;
        vfx.figure = fig.id;
        vfx.building = lodge_id;
        vfx.combat_vfx = CombatVfxEvent{CombatVfxKind::HunterArrow, fig.pos, prey->pos, fig.dir16, 1u};
        sw.fx.ui.push_back(vfx);
    };

    const std::int64_t bow_sq =
        static_cast<std::int64_t>(kHunterBowRangeQ8) * static_cast<std::int64_t>(kHunterBowRangeQ8);
    {
        const std::int64_t dx = static_cast<std::int64_t>(prey->pos.x) - fig.pos.x;
        const std::int64_t dy = static_cast<std::int64_t>(prey->pos.y) - fig.pos.y;
        if (dx * dx + dy * dy <= bow_sq) {
            // Confirm prey is actually reachable on foot (never shoot across an impassable river!).
            std::vector<TileXY> check_path;
            if (hunt_bfs_path(*isl, tc.types, tc.cfg, here(),
                              TileXY{tile_of_q8(prey->pos.x), tile_of_q8(prey->pos.y)}, nullptr,
                              lodge_rad + 6, check_path)) {
                enter_bow_shot(dx, dy);
                return;
            }
            start_return_home();
            return;
        }
    }

    if (!tr.route.empty() && tr.next < tr.route.size()) {
        const FixedPos prev = fig.pos;
        WalkRef walk{tr.route, tr.next, tr.along};
        const auto rest = walk_ticks(fig.pos, walk, ticks, speed);
        if (fig.pos != prev) {
            fig.dir16 = dir16_delta(static_cast<std::int64_t>(fig.pos.x) - prev.x,
                                    static_cast<std::int64_t>(fig.pos.y) - prev.y);
        }
        const std::int64_t dx = static_cast<std::int64_t>(prey->pos.x) - fig.pos.x;
        const std::int64_t dy = static_cast<std::int64_t>(prey->pos.y) - fig.pos.y;
        if (dx * dx + dy * dy <= bow_sq) {
            std::vector<TileXY> check_path;
            if (hunt_bfs_path(*isl, tc.types, tc.cfg, here(),
                              TileXY{tile_of_q8(prey->pos.x), tile_of_q8(prey->pos.y)}, nullptr,
                              lodge_rad + 6, check_path)) {
                enter_bow_shot(dx, dy);
                return;
            }
            start_return_home();
            return;
        }
        if (!rest.has_value()) {
            return;
        }
    }

    if (m.repaths >= 3u) {
        start_return_home();
        return;
    }
    std::vector<TileXY> path;
    if (hunt_bfs_path(*isl, tc.types, tc.cfg, here(),
                      TileXY{tile_of_q8(prey->pos.x), tile_of_q8(prey->pos.y)}, nullptr,
                      lodge_rad + 6, path)) {
        ++m.repaths;
        tr.step = TransportStep::ToSource;
        WalkRef walk{tr.route, tr.next, tr.along};
        start_walk(fig.pos, path, walk);
        save_mission();
    } else {
        start_return_home();
    }
}

} // namespace anno::sim
