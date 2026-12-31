// The placement rules of Build ( S10).
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include <anno/sim/placement.hpp>
#include <anno/sim/site_checks.hpp>
#include <anno/sim/terrain_view.hpp>

namespace anno::sim {

namespace {

std::uint32_t group_of(std::uint32_t prodtype) {
    return ((prodtype - 1U) & ~0x1fU) + 1U;
}

enum class Class : std::uint8_t {
    Ordinary,
    Coast,
    Road,
    Pier,
    Ramp,
    Bridge,
    Mountain,
    TileObject,
    Other
};

/// Whether the registry holds ore evidence for `ware`: a figure type that is an ore symbol
/// (BEWOHNTYPE 145) of that WARE (stream 135 FigureType::ware, AnnoWelt deposit class +0x84). The
/// mountain class places a mine of a ware only when the data can supply its deposits (stream 137,
/// ); a registry without figure types has no evidence.
bool has_ore_evidence(const TypeRegistry& types, const std::string& ware) {
    for (const FigureType& ft : types.figure_types()) {
        if (ft.bewohntype == 145 && ft.ware == ware) {
            return true;
        }
    }
    return false;
}

Class classify(const BuildingType& t, const PlacementParams& p, const TypeRegistry& types) {
    // The original's flag word is HEAD u16 +0x1c; a wider word is not evidenced (Other).
    if (t.flags_word > 0xffffU) {
        return Class::Other;
    }
    // Streams 135 and 137: the mountain class (flag word & 0x7000 == 0x3000) is placeable for a
    // MINE type that carries its HIGHMAP table (exactly 2h x 2w bytes), whose first output ware is
    // one this build supports (PlacementParams::mountain_wares: salt and iron; gold and gems stay
    // Unsupported) AND for which the registry has ore evidence (has_ore_evidence). Deep or shallow
    // does not matter here: the stage and research gates are the construction-eligibility rules,
    // and mine_is_deep only decides how much of a deposit the mine may use. Quarries and a type
    // without a table stay Unsupported. The shipped mines carry flag bit 0x10, so this branch
    // precedes the gate below: their coverage test (a second predicate,
    // ) is implemented in coverage_rule.
    if ((t.flags_word & 0x7000U) == p.mountain_class && t.cls == RuntimeClass::Mine && t.has_prod &&
        t.highmap.size() == std::size_t{4} * t.width * t.height && (t.flags_word & 3U) != 1U &&
        !t.prod.outputs.empty() &&
        std::find(p.mountain_wares.begin(), p.mountain_wares.end(), t.prod.outputs[0]) !=
            p.mountain_wares.end() &&
        has_ore_evidence(types, t.prod.outputs[0])) {
        return Class::Mountain;
    }
    // Part Q: a QUARRY type of the class (PRODTYPE 13, the
    // Quarry runtime class) with its own HIGHMAP table places by the same rule. It needs no ware,
    // no ore evidence and no deposit: the building has no run-time terrain or ore read at all (the
    // table differs from the mine's in two bytes, 0xff for 0x20, and that is the whole difference).
    if ((t.flags_word & 0x7000U) == p.mountain_class && t.cls == RuntimeClass::Quarry &&
        p.quarries && t.highmap.size() == std::size_t{4} * t.width * t.height &&
        (t.flags_word & 3U) != 1U) {
        return Class::Mountain;
    }
    // Every other type with the coverage bit stays Unsupported (the test is evidenced for the
    // mountain class only).
    if ((t.flags_word & p.coverage_flag) != 0) {
        return Class::Other;
    }
    if (is_land_road(t)) {
        return Class::Road;
    }
    if (p.allow_road_piers && is_road_pier(t)) {
        return Class::Pier;
    }
    if (p.allow_road_piers && is_road_ramp(t)) {
        return Class::Ramp;
    }
    if (p.allow_road_piers && is_road_bridge(t)) {
        return Class::Bridge;
    }
    // FERTILITY-1 1a: the single-quad tile object (the type's own flag word &
    // 3
    // == 1 selects the four-vertex mean before any window or class test). The shipped words are all
    // 0x29 (291 types: ROHSTWACHS, ROHSTOFF, ROHSTDUERR); bit 0x10 types returned Other above.
    if ((t.flags_word & 3U) == 1U) {
        return Class::TileObject;
    }
    if ((t.flags_word & ~p.ignored_flag_bits) == p.ordinary_class) {
        return Class::Ordinary;
    }
    if (site::coast_class_supported(t.flags_word)) {
        return Class::Coast;
    }
    return Class::Other;
}

/// The vertex window of a footprint and its level analysis (
/// placement.md section 3): the (fw + 1) x (fh + 1) vertex bytes, their maximum, and the lowest and
/// highest cell minimum (each cell's four vertices, `& 0xf0`). Shared by the land road and the
/// mountain class (stream 135: extracted from road_window, behaviour unchanged). nullopt when a
/// vertex cannot be read.
struct WindowLevels {
    std::vector<std::uint8_t> v; ///< row-major, stride fw + 1
    unsigned mx = 0, lo = 0xff, raw_lo = 0xff, hi = 0;
};

std::optional<WindowLevels> read_window(const VertexGrid& grid, const PlacementRecord& rec,
                                        std::int64_t fw, std::int64_t fh) {
    const auto w = static_cast<std::size_t>(fw + 1);
    WindowLevels out;
    out.v.resize(w * static_cast<std::size_t>(fh + 1));
    for (std::int64_t dy = 0; dy <= fh; ++dy) {
        for (std::int64_t dx = 0; dx <= fw; ++dx) {
            const std::optional<std::uint8_t> at = grid.at(rec.x + dx, rec.y + dy);
            if (!at) {
                return std::nullopt;
            }
            out.v[static_cast<std::size_t>(dy) * w + static_cast<std::size_t>(dx)] = *at;
            out.mx = std::max<unsigned>(out.mx, *at);
            out.raw_lo = std::min<unsigned>(out.raw_lo, *at);
        }
    }
    for (std::size_t y = 0; y < static_cast<std::size_t>(fh); ++y) {
        for (std::size_t x = 0; x < static_cast<std::size_t>(fw); ++x) {
            const unsigned cell = std::min({out.v[y * w + x], out.v[y * w + x + 1],
                                            out.v[(y + 1) * w + x], out.v[(y + 1) * w + x + 1]}) &
                                  0xf0U;
            out.lo = std::min(out.lo, cell);
            out.hi = std::max(out.hi, cell);
        }
    }
    return out;
}

/// The window result by the flag word's mode (flag word & 3: 0 hi, 2 lo, 3 the maximum & 0xf0).
unsigned mode_result(const WindowLevels& win, std::uint32_t flags_word) {
    const std::uint32_t mode = flags_word & 3U;
    return mode == 0 ? win.hi : mode == 2 ? win.lo : (win.mx & 0xf0U);
}

/// The window result of a land road ( for flag word & 3 in {0, 2, 3}), the slope
/// test of the slope class, and the level floor. Unsupported when a vertex cannot be read.
PlacementResult road_window(const VertexGrid& grid, const BuildingType& t,
                            const PlacementRecord& rec, std::int64_t fw, std::int64_t fh,
                            const PlacementParams& params, const RoadParams& road) {
    constexpr PlacementResult kUnsupported{Reject::Unsupported, 0};
    const std::optional<WindowLevels> win = read_window(grid, rec, fw, fh);
    if (!win) {
        return kUnsupported;
    }
    const unsigned mx = win->mx, lo = win->lo;
    const unsigned result = mode_result(*win, t.flags_word);
    // The class test runs only with flag bit 4 (A & 0x1000004 == 4); a
    // data-defined slope-class road without that bit has no slope test, like the original.
    // In Enhanced Mode (`allow_road_piers`), measure physical corner spread (`mx - raw_lo <= 20`)
    // across all land roads so gentle rolling hills straddling a 16-unit quantisation boundary
    // (e.g. 44 -> 52 where `lo = 32`) are accepted as terrain-draped roads while 1.5- to 2-level
    // sheer cliffs (>= 24) are refused.
    if (params.allow_road_piers && is_land_road(t)) {
        if (mx - win->raw_lo > road.slope_limit + 4U) {
            return {Reject::TerrainRefused, 0};
        }
    } else {
        const bool check_slope =
            (t.flags_word & 4U) != 0 && (t.flags_word & 0x7000U) == road.slope_class;
        if (check_slope && mx - lo > road.slope_limit) {
            return {Reject::TerrainRefused, 0};
        }
    }
    // The original needs a byte >= min_level for the slope class but accepts the road
    // class at once; the floor for the road class is the enhanced choice R-A2.
    const bool slope_class = (t.flags_word & 0x7000U) == road.slope_class;
    if (result < params.min_level && (slope_class || params.road_require_land_level)) {
        return {Reject::TerrainRefused, 0};
    }
    return {Reject::None, static_cast<std::uint8_t>(result)};
}

/// The island function's per-chunk COVERAGE test (
/// salt-extraction.md section 18; reference placement_ref.py coverage_ok, proved equal to the
/// original bytes by placement_emulate.py over 40,000 random cases and 31 hand-derived vectors). It
/// runs for a type whose flag word has bit 0x10. A footprint tile is KEPT when it carries an
/// existing object whose type has bit 0x10 AND whose tile anchor bit (TileLayer::foot_anchor, tile
/// byte 3 bit 7) is set; every other tile marks its world-aligned chunk; every chunk the footprint
/// touches needs a mark. Typed Unsupported (never a default answer) for what the evidence does not
/// cover: a footprint wider or taller than the chunk (the original's mark array is 2 x 2 chunks), a
/// negative world coordinate (the original's `cdq; and 7` rounding differs there), an existing id
/// the registry does not know, and an object of the dry run's overlay on the footprint (its anchor
/// bit is not modelled).
PlacementResult coverage_rule(const Island& island, const TypeRegistry& types,
                              const PlacementRecord& rec, std::int64_t fw, std::int64_t fh,
                              const PlacementParams& params) {
    constexpr PlacementResult kUnsupported{Reject::Unsupported, 0};
    const std::int64_t edge = std::int64_t{1} << params.coverage_chunk_shift;
    if (fw > edge || fh > edge || rec.x < 0 || rec.y < 0) {
        return kUnsupported;
    }
    const TileLayer& tiles = island.tiles;
    const std::int64_t cx0 = std::int64_t{rec.x} >> params.coverage_chunk_shift;
    const std::int64_t cy0 = std::int64_t{rec.y} >> params.coverage_chunk_shift;
    const std::int64_t cols =
        ((std::int64_t{rec.x} + fw + edge - 1) >> params.coverage_chunk_shift) - cx0;
    const std::int64_t rows =
        ((std::int64_t{rec.y} + fh + edge - 1) >> params.coverage_chunk_shift) - cy0;
    // at most 2 x 2 chunks for a footprint of at most one chunk edge
    std::array<bool, 4> marked{};
    for (std::int64_t dy = 0; dy < fh; ++dy) {
        for (std::int64_t dx = 0; dx < fw; ++dx) {
            const std::int64_t lx = rec.x - std::int64_t{tiles.x0()} + dx;
            const std::int64_t ly = rec.y - std::int64_t{tiles.y0()} + dy;
            const std::uint64_t local =
                static_cast<std::uint64_t>(ly) * tiles.width() + static_cast<std::uint64_t>(lx);
            bool kept = false;
            std::uint32_t id = tiles.object(local);
            if (params.object_overlay != nullptr) {
                if (const auto ov = params.object_overlay->find(local);
                    ov != params.object_overlay->end()) {
                    if (ov->second.v != 0u) {
                        return kUnsupported;
                    }
                    // Cleared by in-place upgrade overlay (TypeId{0}): treat as empty tile.
                    id = 0u;
                }
            }
            if (id != 0u) {
                const BuildingType* existing = types.find(TypeId{id});
                if (existing == nullptr) {
                    return kUnsupported;
                }
                kept = (existing->flags_word & params.coverage_flag) != 0 &&
                       tiles.foot_anchor(local) != 0;
            }
            if (!kept) {
                const std::int64_t cx =
                    ((std::int64_t{rec.x} + dx) >> params.coverage_chunk_shift) - cx0;
                const std::int64_t cy =
                    ((std::int64_t{rec.y} + dy) >> params.coverage_chunk_shift) - cy0;
                marked[static_cast<std::size_t>(cx + 2 * cy)] = true;
            }
        }
    }
    for (std::int64_t r = 0; r < rows; ++r) {
        for (std::int64_t c = 0; c < cols; ++c) {
            if (!marked[static_cast<std::size_t>(c + 2 * r)]) {
                return {Reject::TerrainRefused, 0};
            }
        }
    }
    return {Reject::None, 0};
}

/// The single-quad tile object's height and level test (FERTILITY-1 1a,
/// section 2a). The byte is the floor of the mean of the four vertices of the record's tile: the
/// original adds the bytes at p, p + 1, p + stride and p + stride + 1 and shifts the sum right by 2
/// (`cdq; and edx, 3; add; sar 2` on a non-negative sum), whatever
/// the footprint and the rotation. The island function writes it to record byte 8 and
/// skips the level test for the classes of params.level_exempt_classes and the group
/// params.exempt_group; otherwise the byte must reach params.min_level
/// . Unsupported when a vertex cannot be read.
PlacementResult tile_object_height(const VertexGrid& grid, const BuildingType& t,
                                   const PlacementRecord& rec, const PlacementParams& params) {
    std::uint32_t sum = 0;
    for (std::int64_t dy = 0; dy <= 1; ++dy) {
        for (std::int64_t dx = 0; dx <= 1; ++dx) {
            const std::optional<std::uint8_t> v = grid.at(rec.x + dx, rec.y + dy);
            if (!v) {
                return {Reject::Unsupported, 0};
            }
            sum += *v;
        }
    }
    const std::uint32_t byte = sum >> 2U; // at most 0xff: four bytes
    const std::uint32_t cls = t.flags_word & 0x7000U;
    const bool exempt =
        std::find(params.level_exempt_classes.begin(), params.level_exempt_classes.end(), cls) !=
            params.level_exempt_classes.end() ||
        group_of(t.prodtype) == params.exempt_group;
    if (!exempt && byte < params.min_level) {
        return {Reject::TerrainRefused, 0};
    }
    return {Reject::None, static_cast<std::uint8_t>(byte)};
}

} // namespace

bool is_land_road(const BuildingType& t, const RoadParams& p) {
    const std::uint32_t cls = t.flags_word & 0x7000U;
    return t.prodtype == p.prodtype && t.flags_word <= 0xffffU && (t.flags_word & 0x10U) == 0 &&
           (cls == p.road_class || cls == p.slope_class) && (t.flags_word & 3U) != 1U &&
           t.width > 0 && t.height > 0;
}

bool is_road_pier(const BuildingType& t, const RoadParams& p) {
    const std::uint32_t cls = t.flags_word & 0x7000U;
    return t.prodtype == 197U && t.flags_word <= 0xffffU && (t.flags_word & 0x10U) == 0 &&
           cls == p.road_class && t.width == 1 && t.height == 1;
}

bool is_road_ramp(const BuildingType& t, const RoadParams& p) {
    const std::uint32_t cls = t.flags_word & 0x7000U;
    return (t.prodtype == 195U || t.prodtype == 196U) && t.flags_word <= 0xffffU &&
           (t.flags_word & 0x10U) == 0 && cls == p.road_class && t.width == 1 && t.height == 1;
}

bool is_road_bridge(const BuildingType& t, const RoadParams& p) {
    const std::uint32_t cls = t.flags_word & 0x7000U;
    return t.prodtype == p.bridge_prodtype && t.flags_word <= 0xffffU &&
           (t.flags_word & 0x10U) == 0 && (cls == p.road_class || cls == p.slope_class) &&
           t.width == 1 && t.height == 1;
}

bool is_road_family(const BuildingType& t, const RoadParams& p) {
    return t.prodtype != 0 && group_of(t.prodtype) == p.road_group &&
           t.prodtype != p.bridge_prodtype && (t.flags_word & p.road_family_flag) != 0;
}

bool same_road_family(const BuildingType& a, const BuildingType& b, const RoadParams& p) {
    if (!is_road_family(a, p) || !is_road_family(b, p)) {
        return false;
    }
    if (a.cost_gold != b.cost_gold || a.cost_goods.size() != b.cost_goods.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.cost_goods.size(); ++i) {
        if (a.cost_goods[i].goods != b.cost_goods[i].goods ||
            a.cost_goods[i].amount_88 != b.cost_goods[i].amount_88) {
            return false;
        }
    }
    return true;
}

bool is_road_downgrade(const BuildingType& existing, const BuildingType& placed,
                       const RoadParams& p) {
    return is_road_family(existing, p) && is_road_family(placed, p) &&
           placed.cost_gold < existing.cost_gold;
}

PlacementResult placement_rule(const Island& island, const TypeRegistry& types,
                               const BuildingType& effective, const PlacementRecord& rec,
                               const PlacementParams& params) {
    constexpr PlacementResult kUnsupported{Reject::Unsupported, 0};
    // R3 class gate first, as the oracle's engine_place: no flag word outside the two evidenced
    // classes, no rotation above 3 (uninitialised footprint bytes in the original) and no empty
    // footprint ever gets a default answer.
    const Class cls = classify(effective, params, types);
    const auto [fw, fh] = footprint(effective, rec.rotation);
    if (cls == Class::Other || rec.rotation > 3 || fw == 0 || fh == 0) {
        return kUnsupported;
    }
    // R1 bounds, 64-bit (the original compares 32-bit values of 16-bit fields, no wrap).
    const TileLayer& tiles = island.tiles;
    const site::Origin origin{rec.x, rec.y};
    if (!site::footprint_inside(tiles, origin, fw, fh)) {
        return {Reject::OutOfIsland, 0};
    }
    // R2 occupancy, row-major like the original: the first tile that decides wins.
    for (std::int64_t dy = 0; dy < fh; ++dy) {
        for (std::int64_t dx = 0; dx < fw; ++dx) {
            const std::int64_t lx = rec.x - std::int64_t{tiles.x0()} + dx;
            const std::int64_t ly = rec.y - std::int64_t{tiles.y0()} + dy;
            const std::uint64_t local =
                static_cast<std::uint64_t>(ly) * tiles.width() + static_cast<std::uint64_t>(lx);
            // The latest object: an earlier record of the dry run supersedes the physical one.
            std::uint32_t id = tiles.object(local);
            if (params.object_overlay != nullptr) {
                if (const auto it = params.object_overlay->find(local);
                    it != params.object_overlay->end()) {
                    id = it->second.v;
                }
            }
            if (id == 0) {
                continue;
            }
            const BuildingType* existing = types.find(TypeId{id});
            if (existing == nullptr) {
                return kUnsupported;
            }
            if (params.allow_road_piers && is_river_object(*existing)) {
                // Only bridges may be built on river/waterfall tiles; regular roads & buildings
                // never pave over rivers.
                if (cls != Class::Bridge) {
                    return {Reject::Occupied, 0};
                }
            } else if (site::overlap_with_existing(effective, *existing) != site::Compat::Compatible) {
                // In Enhanced Mode, roads/ramps clear 1x1 foothill boulders & coastal rocks
                // (group 0x141: FELSEN 321 / KLIPPE 322) while never slicing halfway into
                // multi-tile mountain crags whose sprite would clip over the road.
                const bool rock_clearable =
                    params.allow_road_piers &&
                    (cls == Class::Road || cls == Class::Ramp || cls == Class::Bridge) &&
                    group_of(existing->prodtype) == 0x141U && existing->width == 1u &&
                    existing->height == 1u;
                const bool bridge_replaces_road =
                    cls == Class::Bridge &&
                    (is_land_road(*existing) || is_road_ramp(*existing) ||
                     is_road_bridge(*existing) ||
                     types.crop_info(existing->id).is_crop_family);
                if (!rock_clearable && !bridge_replaces_road) {
                    return {Reject::Occupied, 0};
                }
            }
            // R-A3: a group-0xc1 piece that is not itself a land road (ramp, pier) is not replaced
            // by a road (the original accepts it).
            // In Enhanced Mode, ramps (RAMPELOW/RAMPEHIGH) reshape freely with land roads, while
            // dirt bridge abutments (2530..2533, which carry PRODTYPE=STRASSE in Anlagen.addon)
            // are preserved just like stone bridge abutments (2510..2513, PRODTYPE=RAMPE).
            const bool is_dirt_bridge_abutment =
                params.allow_road_piers && existing->id.v >= 2530U && existing->id.v <= 2533U;
            if (cls == Class::Road && params.road_preserve_nonroad_pieces &&
                group_of(existing->prodtype) == 0xc1U &&
                (!is_land_road(*existing) || is_dirt_bridge_abutment) &&
                !(params.allow_road_piers && is_road_ramp(*existing))) {
                return {Reject::Occupied, 0};
            }
        }
    }
    // Coverage (flag bit 0x10 of the placed type): after occupancy compatibility, before the height
    // analysis, like the original ( before). Its refusal and the terrain
    // refusal both answer TerrainRefused; the order is held by the oracle and the specification only.
    if ((effective.flags_word & params.coverage_flag) != 0) {
        const PlacementResult cov = coverage_rule(island, types, rec, fw, fh, params);
        if (cov.reject != Reject::None) {
            return cov;
        }
    }
    // R4 / R5: the vertex window.
    const VertexGrid grid = VertexGrid::of(island);
    if (!grid.ok()) {
        return kUnsupported;
    }
    if (cls == Class::Road) {
        return road_window(grid, effective, rec, fw, fh, params, RoadParams{});
    }
    if (cls == Class::Ramp) {
        const std::optional<WindowLevels> win = read_window(grid, rec, fw, fh);
        if (!win) {
            return kUnsupported;
        }
        const unsigned base_lo = (win->raw_lo + 1U) & 0xf0U;
        if (win->raw_lo + 1U < params.min_level || base_lo < params.min_level ||
            (win->mx - win->raw_lo) > 18U) {
            return {Reject::TerrainRefused, 0};
        }
        return {Reject::None, static_cast<std::uint8_t>(base_lo)};
    }
    if (cls == Class::Bridge) {
        const std::optional<WindowLevels> win = read_window(grid, rec, fw, fh);
        if (!win) {
            return kUnsupported;
        }
        // Bridges cross rivers/waterfalls (PRODTYPE 353/355) or connect immediately adjacent to a
        // river/bridge tile on the bank, refusing sheer cliff walls and open deep ocean.
        if ((win->mx - win->raw_lo) > 32U || win->mx < 32U) {
            return {Reject::TerrainRefused, 0};
        }
        auto tile_obj = [&](std::int32_t tx, std::int32_t ty) -> std::uint32_t {
            const Slot ti = island.tiles.index_of(tx, ty);
            if (ti == kNoSlot) {
                return 0u;
            }
            if (params.object_overlay != nullptr) {
                if (const auto it = params.object_overlay->find(ti);
                    it != params.object_overlay->end()) {
                    return it->second.v;
                }
            }
            return island.tiles.object(ti);
        };
        auto is_river_or_bridge_at = [&](std::int32_t tx, std::int32_t ty) -> bool {
            const std::uint32_t oid = tile_obj(tx, ty);
            if (oid != 0u) {
                if (const BuildingType* bt = types.find(TypeId{oid}); bt != nullptr) {
                    return is_river_object(*bt) || is_road_bridge(*bt) || bt->prodtype == 198U;
                }
            }
            const Slot ti = island.tiles.index_of(tx, ty);
            return ti != kNoSlot && island.tiles.walk_mask(ti) == 0x1ffu &&
                   island.tiles.walk_code(ti) == 7u;
        };
        bool on_or_by_river = is_river_or_bridge_at(rec.x, rec.y);
        if (!on_or_by_river) {
            static constexpr std::array<std::pair<std::int32_t, std::int32_t>, 4> kN4{
                {{1, 0}, {-1, 0}, {0, 1}, {0, -1}}};
            for (const auto& [dx, dy] : kN4) {
                if (is_river_or_bridge_at(rec.x + dx, rec.y + dy)) {
                    on_or_by_river = true;
                    break;
                }
            }
        }
        if (!on_or_by_river) {
            return {Reject::TerrainRefused, 0};
        }
        const unsigned deck = std::max<unsigned>(win->mx & 0xf0U, 48U);
        return {Reject::None, static_cast<std::uint8_t>(deck)};
    }
    if (cls == Class::Pier) {
        const std::optional<WindowLevels> win = read_window(grid, rec, fw, fh);
        if (!win) {
            return kUnsupported;
        }
        // Authentic Anno 1503 coastal wooden/stone piers (2529/2509): deck height is 0x30 (48),
        // flush with Kontor (1302) docks and height-48 coastal roads (verified across all shipped
        // scenarios). Requires a coastal slope/shallows tile (lo < 48, mx <= 48) anchored to dry
        // plateau (mx == 48) or within 3 tiles of dry shore and orthogonally connected to dry
        // shore, an existing pier/road, or a coastal building (e.g. Kontor).
        constexpr std::uint32_t kCoastalPlateau = 48u;
        // Require at least one submerged/shoreline corner (< sea level 32) so dry coastal hills
        // (lo in 32..47) never convert roads into 3D quay/pier blocks sticking out of cliffs.
        if (win->lo >= 32u || win->mx > kCoastalPlateau) {
            return {Reject::TerrainRefused, 0};
        }
        bool anchored = (win->mx >= kCoastalPlateau);
        if (!anchored) {
            bool near_shore = false;
            for (std::int64_t dy = -3; dy <= 3 && !near_shore; ++dy) {
                for (std::int64_t dx = -3; dx <= 3 && !near_shore; ++dx) {
                    if (std::abs(dx) + std::abs(dy) > 3) {
                        continue;
                    }
                    const auto nw = read_window(
                        grid,
                        PlacementRecord{rec.type, static_cast<std::int32_t>(rec.x + dx),
                                        static_cast<std::int32_t>(rec.y + dy), 0, 0},
                        1, 1);
                    if (nw && nw->mx >= kCoastalPlateau) {
                        near_shore = true;
                    }
                }
            }
            if (near_shore) {
                static constexpr std::array<std::pair<std::int64_t, std::int64_t>, 4> kN4{
                    {{1, 0}, {-1, 0}, {0, 1}, {0, -1}}};
                for (const auto& [dx, dy] : kN4) {
                    const auto nw = read_window(
                        grid,
                        PlacementRecord{rec.type, static_cast<std::int32_t>(rec.x + dx),
                                        static_cast<std::int32_t>(rec.y + dy), 0, 0},
                        1, 1);
                    if (nw && nw->mx >= kCoastalPlateau) {
                        anchored = true;
                        break;
                    }
                    const Slot nidx = island.tiles.index_of(static_cast<std::int32_t>(rec.x + dx),
                                                            static_cast<std::int32_t>(rec.y + dy));
                    if (nidx != kNoSlot) {
                        std::uint32_t nid = island.tiles.object(nidx);
                        if (params.object_overlay != nullptr) {
                            if (const auto it = params.object_overlay->find(nidx);
                                it != params.object_overlay->end()) {
                                nid = it->second.v;
                            }
                        }
                        if (const BuildingType* nt = nid != 0 ? types.find(TypeId{nid}) : nullptr;
                            nt != nullptr && (is_road_pier(*nt) || is_land_road(*nt) ||
                                              (nt->flags_word & 0x7000u) == 0x2000u)) {
                            anchored = true;
                            break;
                        }
                    }
                }
            }
        }
        if (!anchored) {
            return {Reject::TerrainRefused, 0};
        }
        return {Reject::None, static_cast<std::uint8_t>(kCoastalPlateau)};
    }
    if (cls == Class::TileObject) {
        return tile_object_height(grid, effective, rec, params);
    }
    if (cls == Class::Coast) {
        const site::TerrainVerdict v =
            site::coast_height_check(grid, effective, rec.rotation, origin);
        switch (v.result) {
        case site::TerrainResult::Accepted:
            return {Reject::None, v.result_byte};
        case site::TerrainResult::Rejected:
            return {Reject::TerrainRefused, 0};
        default:
            return kUnsupported;
        }
    }
    if (cls == Class::Mountain) {
        //  analysis (mode result = the offset), the helper and the
        // level floor of the island function's step 7.
        const std::optional<WindowLevels> win = read_window(grid, rec, fw, fh);
        if (!win) {
            return kUnsupported;
        }
        const unsigned result = mode_result(*win, effective.flags_word);
        if (!site::mountain_helper_accepts(effective.width, effective.height, effective.highmap,
                                           rec.rotation, win->v, result)) {
            return {Reject::TerrainRefused, 0};
        }
        if (result < params.min_level && group_of(effective.prodtype) != params.exempt_group) {
            return {Reject::TerrainRefused, 0};
        }
        // In Enhanced Mode, Mines and Quarries must sit on an actual mountain/rock slope (mx >= 64
        // and never touching shoreline/beach sand below plateau 48 where 32->48 coastal ramps
        // previously passed `mx - lo >= 16`).
        if (params.allow_road_piers && (win->mx < 64U || win->raw_lo < 48U)) {
            return {Reject::TerrainRefused, 0};
        }
        return {Reject::None, static_cast<std::uint8_t>(result)};
    }
    std::optional<std::uint8_t> level;
    for (std::int64_t dy = 0; dy <= fh; ++dy) {
        for (std::int64_t dx = 0; dx <= fw; ++dx) {
            const std::optional<std::uint8_t> v = grid.at(rec.x + dx, rec.y + dy);
            if (!v) {
                return kUnsupported;
            }
            if (!level) {
                level = v;
            } else if (*level != *v) {
                return {Reject::TerrainRefused, 0};
            }
        }
    }
    const std::uint32_t v = *level;
    if (params.level_quantum > 1 && v % params.level_quantum != 0) {
        return {Reject::TerrainRefused, 0};
    }
    if (v < params.min_level && group_of(effective.prodtype) != params.exempt_group) {
        return {Reject::TerrainRefused, 0};
    }
    return {Reject::None, static_cast<std::uint8_t>(v)};
}

std::uint8_t stand_in_placement_height(const Island& island, const TypeRegistry& types,
                                       const BuildingType& type, const PlacementRecord& rec) {
    const PlacementResult real = placement_rule(island, types, type, rec);
    if (real.reject == Reject::None) {
        return real.height;
    }
    // Own design (N), not the original's: a site the rule refuses gets the highest vertex of its
    // window, so the item never lies under its own terrain (equal to the R4 level on a flat
    // window). A vertex VertexGrid cannot read is skipped; none readable gives 0. The loop runs
    // over the window clipped to the grid's range (x0..x0 + W, y0..y0 + H), where `at` can answer.
    const auto [fw, fh] = footprint(type, rec.rotation);
    const VertexGrid grid = VertexGrid::of(island);
    const std::int64_t x_lo = std::max<std::int64_t>(rec.x, grid.x0());
    const std::int64_t x_hi =
        std::min<std::int64_t>(std::int64_t{rec.x} + fw, std::int64_t{grid.x0()} + grid.tiles_x());
    const std::int64_t y_lo = std::max<std::int64_t>(rec.y, grid.y0());
    const std::int64_t y_hi =
        std::min<std::int64_t>(std::int64_t{rec.y} + fh, std::int64_t{grid.y0()} + grid.tiles_y());
    std::uint8_t top = 0;
    for (std::int64_t vy = y_lo; vy <= y_hi; ++vy) {
        for (std::int64_t vx = x_lo; vx <= x_hi; ++vx) {
            if (const std::optional<std::uint8_t> v = grid.at(vx, vy)) {
                top = std::max(top, *v);
            }
        }
    }
    return top;
}

PlacementResult stand_in_placement_seam_fn(void*, const Island& island, const TypeRegistry& types,
                                           const BuildingType& type, const PlacementRecord& rec) {
    const Reject verdict = stand_in_placement_rule(island, type, rec);
    if (verdict != Reject::None) {
        return {verdict, 0};
    }
    return {Reject::None, stand_in_placement_height(island, types, type, rec)};
}

Reject footprint_owner_rule(const Island& island, const SimConfig& cfg, const BuildingType& type,
                            const PlacementRecord& rec, CityNo city) {
    const auto [fw, fh] = footprint(type, rec.rotation);
    const TileLayer& tiles = island.tiles;
    if (!inside_layer(tiles.x0(), tiles.y0(), tiles.width(), tiles.height(), rec.x, rec.y, fw,
                      fh)) {
        return Reject::OutOfIsland;
    }
    const TileBox box =
        clip_to_layer(tiles.x0(), tiles.y0(), tiles.width(), tiles.height(), rec.x, rec.y, fw, fh);
    // : every tile is neutral or carries one common owner, and that owner is
    // the target city. An all-neutral footprint has no owner (the original's lookup ends
    // at the city numbered neutral_owner, which does not exist).
    std::optional<std::uint32_t> common;
    for (std::int64_t y = box.y0; y < box.y1; ++y) {
        for (std::int64_t x = box.x0; x < box.x1; ++x) {
            const std::uint32_t owner =
                tiles.owner(static_cast<std::uint64_t>(y * tiles.width() + x));
            if (owner == cfg.neutral_owner) {
                continue;
            }
            if (common.has_value() && *common != owner) {
                return Reject::TileNotOwned;
            }
            common = owner;
        }
    }
    if (!common.has_value() || *common != city.v) {
        return Reject::TileNotOwned;
    }
    return Reject::None;
}

Reject footprint_all_owned_rule(const Island& island, const SimConfig& cfg,
                                const BuildingType& type, const PlacementRecord& rec, CityNo city) {
    const auto [fw, fh] = footprint(type, rec.rotation);
    const TileLayer& tiles = island.tiles;
    if (!inside_layer(tiles.x0(), tiles.y0(), tiles.width(), tiles.height(), rec.x, rec.y, fw,
                      fh)) {
        return Reject::OutOfIsland;
    }
    const TileBox box =
        clip_to_layer(tiles.x0(), tiles.y0(), tiles.width(), tiles.height(), rec.x, rec.y, fw, fh);
    for (std::int64_t y = box.y0; y < box.y1; ++y) {
        for (std::int64_t x = box.x0; x < box.x1; ++x) {
            const std::uint32_t owner =
                tiles.owner(static_cast<std::uint64_t>(y * tiles.width() + x));
            if (owner == cfg.neutral_owner || owner != city.v) {
                return Reject::TileNotOwned;
            }
        }
    }
    return Reject::None;
}

Reject stand_in_placement_rule(const Island& island, const BuildingType& type,
                               const PlacementRecord& rec) {
    const auto [fw, fh] = footprint(type, rec.rotation);
    const TileLayer& tiles = island.tiles;
    const TileBox box =
        clip_to_layer(tiles.x0(), tiles.y0(), tiles.width(), tiles.height(), rec.x, rec.y, fw, fh);
    for (std::int64_t y = box.y0; y < box.y1; ++y) {
        for (std::int64_t x = box.x0; x < box.x1; ++x) {
            if (tiles.object(static_cast<std::uint64_t>(y * tiles.width() + x)) != 0) {
                return Reject::Occupied;
            }
        }
    }
    return Reject::None;
}

std::vector<PlacementWire> shape_road_placements(const TypeRegistry& types,
                                                 std::span<const PlacementWire> records,
                                                 const RoadAt& existing) {
    std::vector<PlacementWire> out(records.begin(), records.end());
    const RoadShapeTable table{};
    std::vector<std::size_t> at;
    std::vector<TileXY> path;
    std::vector<std::uint32_t> ids;
    std::vector<std::uint8_t> rotations;
    std::vector<std::pair<TileXY, RoadObject>> drag_piers;
    for (std::size_t i = 0; i < out.size(); ++i) {
        const BuildingType* t = out[i].type.v != 0 ? types.find(out[i].type) : nullptr;
        if (t != nullptr && is_land_road(*t) && road_shaped_base(table, out[i].type.v)) {
            at.push_back(i);
            path.push_back({out[i].x, out[i].y});
            ids.push_back(out[i].type.v);
            rotations.push_back(out[i].rotation);
        } else if (t != nullptr && is_road_pier(*t)) {
            drag_piers.push_back({{out[i].x, out[i].y}, RoadObject{out[i].type.v, out[i].rotation}});
        }
    }
    if (path.empty()) {
        return out;
    }
    const RoadAt existing_with_piers = [&](TileXY p) -> std::optional<RoadObject> {
        for (const auto& dp : drag_piers) {
            if (dp.first == p) {
                return dp.second;
            }
        }
        return existing ? existing(p) : std::nullopt;
    };
    const std::vector<ShapedRoad> shaped =
        reshape_road_path(table, path, ids, rotations, existing_with_piers);
    for (std::size_t k = 0; k < at.size(); ++k) {
        out[at[k]].type = TypeId{shaped[k].id};
        out[at[k]].rotation = shaped[k].rotation;
    }
    const PlacementWire& first = records[at.front()];
    for (std::size_t k = at.size(); k < shaped.size(); ++k) {
        PlacementWire n = first;
        n.type = TypeId{shaped[k].id};
        n.x = shaped[k].tile.x;
        n.y = shaped[k].tile.y;
        n.rotation = shaped[k].rotation;
        out.push_back(n);
    }
    return out;
}

bool is_demolishable_tile_object(const TypeRegistry& types, const BuildingType& t) {
    if (is_land_road(t) || is_road_pier(t) || is_road_ramp(t) || is_road_bridge(t)) {
        return true;
    }
    // Plazas, fences, walls, gates, and built monuments.
    if ((t.prodtype >= 199u && t.prodtype <= 201u) ||
        (t.prodtype >= 257u && t.prodtype <= 259u) || t.prodtype == 289u ||
        t.prodtype == 290u) {
        return true;
    }
    // Trees/forests and planted crops (ROHSTOFF 225, ROHSTWACHS 226, ROHSTDUERR 227), excluding
    // natural grass tufts (`GRAS`) and water fish schools (`FISCH` / `EISFISCH`).
    if (const CropInfo ci = types.crop_info(t.id); ci.is_crop_family) {
        return !ci.is_grass && !ci.is_fish && (ci.is_tree || ci.is_agricultural_crop);
    }
    return false;
}

} // namespace anno::sim
