#include <algorithm>
#include <cstddef>
#include <utility>

#include <anno/sim/building.hpp>
#include <anno/sim/hash.hpp>
#include <anno/sim/placement.hpp>
#include <anno/sim/walk_cells.hpp>
namespace anno::sim {
namespace wf = formats::annowelt;
std::uint64_t walk_tables_digest(const WalkTables& t) {
    StateHasher h;
    h.u32(t.time_date_stamp);
    h.u32(t.size_of_image);
    h.u64(t.mapper.size());
    for (const std::uint16_t v : t.mapper) {
        h.u16(v);
    }
    h.u64(t.layers.size());
    for (const auto& layer : t.layers) {
        h.u64(layer.size());
        h.bytes(layer);
    }
    h.u64(t.goal_order.size());
    for (const auto& row : t.goal_order) {
        for (const auto& e : row) {
            h.u16(e.mask);
            h.u8(e.col);
            h.u8(e.row);
        }
    }
    return h.value();
}
std::string validate_walk_tables(const WalkTables& t) {
    // Nine input mask bits: mapper domain is fixed by the record format.
    if (t.mapper.size() != wf::kMapperCount || t.layers.empty() ||
        t.goal_order.size() < wf::kGoalOrderRows) {
        return "walk tables: missing mapper or layers";
    }
    for (const auto& l : t.layers) {
        if (l.size() < 0x400) {
            return "walk tables: short admission block";
        }
        // O(1) fast path: when the layer holds all 256 byte-code cost rows, every check passes.
        if (l.size() >= 0x400 + 8 * 256) {
            continue;
        }
        // Fresh record codes are bytes; marked codes are never admitted.
        for (std::size_t c = 0; c < 256; ++c) {
            if (l[c] != 0 && l.size() < 0x400 + 8 * (c + 1)) {
                return "walk tables: short cost row";
            }
        }
    }
    return {};
}
std::shared_ptr<const WalkTables> synthetic_walk_tables() {
    auto t = std::make_shared<WalkTables>();
    // Minimal own fixture: open/closed mapper plus test layers, not original data.
    // Original layer default5 and goal arrival classes5, configurable by input vectors.
    t->goal_order.resize(wf::kGoalOrderRows);
    for (auto& row : t->goal_order) {
        for (std::size_t k = 0; k < row.size(); ++k) {
            row[k] = {static_cast<std::uint16_t>(1U << k), static_cast<std::uint8_t>(k % 3),
                      static_cast<std::uint8_t>(k / 3)};
        }
    }
    t->mapper.resize(wf::kMapperCount, 0);
    t->mapper[0] = 0xfff;
    t->layers.resize(wf::kLayerCount, std::vector<std::uint8_t>(0x400 + 8 * 8, 0));
    for (std::size_t layer = 0; layer < t->layers.size(); ++layer) {
        for (std::size_t code : {std::size_t{0}, std::size_t{2}, std::size_t{4}}) {
            t->layers[layer][code] = (layer == 3 && code == 2) ? 0 : 0xff;
            for (std::size_t j = 0; j < 8; ++j) {
                t->layers[layer][0x400 + 8 * code + j] = 1;
            }
        }
    }
    return t;
}
std::uint8_t admission(const WalkTables& t, std::uint32_t layer, std::uint16_t code) {
    // : high word's low ten bits index admission.
    if (layer >= t.layers.size()) {
        return 0;
    }
    const std::size_t i = code & 0x3ffU;
    return i < t.layers[layer].size() ? t.layers[layer][i] : 0;
}
std::uint8_t cost(const WalkTables& t, std::uint32_t layer, std::uint16_t code, std::uint32_t j) {
    // . Malformed/missing rows fail closed, no indexing UB.
    if (layer >= t.layers.size() || j >= 8) {
        return 0;
    }
    const std::size_t i = 0x400 + 8 * std::size_t{code & 0x3ffU} + j;
    return i < t.layers[layer].size() ? t.layers[layer][i] : 0;
}
std::uint16_t walk_code(const BuildingType& t, std::uint32_t rotation) {
    // , encoder, default.
    const auto byte = [&](std::size_t i) {
        return i < t.head_raw.size() ? t.head_raw[i] : std::uint8_t{0};
    };
    const auto first = byte(0x2f), shape = byte(0x30);
    std::uint32_t c = 4;
    if (first != 0 || shape != 0) {
        c = first < 8 ? first : ((first - 8U) | 0x80U);
        if (first >= 8) {
            // These are branch constants of the encoder, not original table bytes.
            switch (shape) {
            case 0:
                c |= 0x50;
                break;
            case 1:
                c |= 0x48;
                break;
            case 2:
                c |= 0x58;
                break;
            case 3:
                c |= 0x78;
                break;
            case 4:
                c |= 0x10;
                break;
            default:
                break;
            }
        }
    }
    c &= 0xff;
    const auto n = (c >> 3) & 15;
    // : only these canonical high-bit connection cases rotate.
    if ((c & 0x80) != 0 && (n == 2 || n == 9 || n == 10 || n == 11)) {
        std::uint32_t bits = n;
        for (std::uint32_t r = 0; r < (rotation & 3); ++r) {
            bits = ((bits << 1) | (bits >> 3)) & 15;
        }
        c = (c & 0x87) | (bits << 3);
    }
    return static_cast<std::uint16_t>(c);
}
std::uint16_t walk_mask(const BuildingType& t, std::uint32_t dx, std::uint32_t dy,
                        std::uint32_t rotation) {
    // : inverse-rotate each output subcell.
    const std::uint64_t w = 3ULL * t.width, h = 3ULL * t.height;
    std::uint16_t mask = 0;
    for (std::uint32_t v = 0; v < 3; ++v) {
        for (std::uint32_t u = 0; u < 3; ++u) {
            const std::uint64_t x = 3ULL * dx + u, y = 3ULL * dy + v;
            std::uint64_t sx = x, sy = y;
            switch (rotation & 3) {
            case 1:
                if (y >= w) {
                    continue;
                }
                sx = w - 1 - y;
                sy = x;
                break;
            case 2:
                if (x >= w || y >= h) {
                    continue;
                }
                sx = w - 1 - x;
                sy = h - 1 - y;
                break;
            case 3:
                if (x >= h) {
                    continue;
                }
                sx = y;
                sy = h - 1 - x;
                break;
            default:
                break;
            }
            if (sx < w && sy < h && sx < 32 && sy < t.walk_mask.size() &&
                ((t.walk_mask[static_cast<std::size_t>(sy)] >> sx) & 1U) != 0) {
                mask = static_cast<std::uint16_t>(mask | (1U << (3 * v + u)));
            }
        }
    }
    return mask;
}
void write_walk_record(TileLayer& layer, const BuildingType& type, std::int32_t x0, std::int32_t y0,
                       std::uint32_t rotation) {
    // : code store,
    // mask store. The overlay test is the type's HEAD
    // flags bit 0x10 (slot +0x60), not the walk code;
    // that branch ORs the sampled mask.
    const std::uint16_t code = walk_code(type, rotation);
    const bool overlay = (type.flags_word & 0x10U) != 0;
    const auto [fw, fh] = footprint(type, static_cast<std::uint8_t>(rotation));
    for (std::uint32_t dy = 0; dy < fh; ++dy) {
        for (std::uint32_t dx = 0; dx < fw; ++dx) {
            const std::int64_t px = std::int64_t{x0} + std::int64_t{dx};
            const std::int64_t py = std::int64_t{y0} + std::int64_t{dy};
            const std::uint64_t i =
                layer.index_of(static_cast<std::int32_t>(px), static_cast<std::int32_t>(py));
            if (i == kNoSlot) {
                continue; // outside the island: skipped
            }
            layer.set_walk_code(i, code);
            const std::uint16_t mask = walk_mask(type, dx, dy, rotation);
            if (overlay) {
                layer.set_walk_mask(i, static_cast<std::uint16_t>(layer.walk_mask(i) | mask));
            } else {
                layer.set_walk_mask(i, mask);
            }
        }
    }
}
namespace {
/// : MSVC's signed remainder by 8, then
/// subtract. C++ toward-zero division matches it, including a negative origin.
std::int32_t placement_block_origin(std::int32_t v) {
    const std::int64_t n = v;
    const std::int64_t edge = kPlacementBlockEdge;
    return static_cast<std::int32_t>(n - n % edge);
}
} // namespace
std::uint32_t place_object_record(TileLayer& layer, const TypeRegistry& types,
                                  const BuildingType& type, std::int32_t x0, std::int32_t y0,
                                  std::uint32_t rotation, std::uint8_t phase,
                                  std::uint8_t item_height, std::vector<std::uint64_t>* written) {
    // . Y blocks outer, X blocks
    // inner; inside a block, rows outer and columns inner.
    // Ordinary stores: id, dx, dy, rotation
    // , phase, anchor. Overlay
    // stores:, skip, anchor clear
    // only after a write. The code and the mask then cover every
    // footprint tile, a skipped tile included.
    // Byte 3 bit 6 is not modelled. The height byte is
    // stored in TileLayer::item_height (MAP-NAV-3 N3). A tile outside the layer
    // is skipped and does not clear the anchor: the original indexes the
    // island grid, and this layer has no record there. A missing type does not
    // satisfy the flag test (the catalogue load at is not given a
    // null in the range read). The largest shipped edge is 8 (T33.5 step 1,
    // type 1021), so dx and dy fit the original's 3 bits and this u16.
    const bool overlay = (type.flags_word & 0x10U) != 0;
    const auto [fw, fh] = footprint(type, static_cast<std::uint8_t>(rotation));
    const std::int64_t x_end = std::int64_t{x0} + fw;
    const std::int64_t y_end = std::int64_t{y0} + fh;
    std::uint32_t skipped = 0;
    for (std::int64_t by = placement_block_origin(y0); by < y_end; by += kPlacementBlockEdge) {
        for (std::int64_t bx = placement_block_origin(x0); bx < x_end; bx += kPlacementBlockEdge) {
            bool anchor = true;
            const std::int64_t y_lo = std::max(by, std::int64_t{y0});
            const std::int64_t y_hi = std::min(by + kPlacementBlockEdge, y_end);
            const std::int64_t x_lo = std::max(bx, std::int64_t{x0});
            const std::int64_t x_hi = std::min(bx + kPlacementBlockEdge, x_end);
            for (std::int64_t y = y_lo; y < y_hi; ++y) {
                for (std::int64_t x = x_lo; x < x_hi; ++x) {
                    const std::uint64_t i =
                        layer.index_of(static_cast<std::int32_t>(x), static_cast<std::int32_t>(y));
                    if (i == kNoSlot) {
                        continue;
                    }
                    if (overlay) {
                        const std::uint32_t id = layer.object(i);
                        const BuildingType* cur = id == 0 ? nullptr : types.find(TypeId{id});
                        if (cur != nullptr && (cur->flags_word & 0x10U) != 0 &&
                            layer.foot_anchor(i) != 0) {
                            ++skipped;
                            continue;
                        }
                    }
                    layer.set_object(i, type.id.v);
                    if (written != nullptr) {
                        written->push_back(i);
                    }
                    layer.set_foot_dx(i, static_cast<std::uint16_t>(x - x0));
                    layer.set_foot_dy(i, static_cast<std::uint16_t>(y - y0));
                    layer.set_foot_rotation(i, static_cast<std::uint8_t>(rotation));
                    layer.set_phase(i, phase);
                    layer.set_item_height(i, item_height);
                    layer.set_foot_anchor(i, anchor ? std::uint8_t{1} : std::uint8_t{0});
                    anchor = false;
                }
            }
        }
    }
    write_walk_record(layer, type, x0, y0, rotation);
    return skipped;
}
std::pair<std::int32_t, std::int32_t> removal_clear_xy(const TileLayer& layer,
                                                       const BuildingType& type,
                                                       std::int32_t origin_x, std::int32_t origin_y,
                                                       std::uint8_t rotation, std::int32_t named_x,
                                                       std::int32_t named_y, bool holding_id) {
    // F37. Off: the coordinates RemoveAt was given.
    // On: a tile whose object id is this building, so clear_object_record reads
    // that id and not an overlay the writer skipped.
    if (!holding_id) {
        return {named_x, named_y};
    }
    const auto holds = [&](std::int32_t x, std::int32_t y) {
        const std::uint64_t i = layer.index_of(x, y);
        return i != kNoSlot && layer.object(i) == type.id.v;
    };
    if (holds(named_x, named_y)) {
        return {named_x, named_y};
    }
    // The same block order as place_object_record (Y blocks outer, X inner,
    // rows outer, columns inner).
    const auto [fw, fh] = footprint(type, rotation);
    const std::int64_t x_end = std::int64_t{origin_x} + fw;
    const std::int64_t y_end = std::int64_t{origin_y} + fh;
    for (std::int64_t by = placement_block_origin(origin_y); by < y_end;
         by += kPlacementBlockEdge) {
        for (std::int64_t bx = placement_block_origin(origin_x); bx < x_end;
             bx += kPlacementBlockEdge) {
            const std::int64_t y_lo = std::max(by, std::int64_t{origin_y});
            const std::int64_t y_hi = std::min(by + kPlacementBlockEdge, y_end);
            const std::int64_t x_lo = std::max(bx, std::int64_t{origin_x});
            const std::int64_t x_hi = std::min(bx + kPlacementBlockEdge, x_end);
            for (std::int64_t y = y_lo; y < y_hi; ++y) {
                for (std::int64_t x = x_lo; x < x_hi; ++x) {
                    const auto tx = static_cast<std::int32_t>(x);
                    const auto ty = static_cast<std::int32_t>(y);
                    if (holds(tx, ty)) {
                        return {tx, ty};
                    }
                }
            }
        }
    }
    // Every footprint tile was an overlay skip, or the building was not written.
    // The named tile is still what the caller passed.
    return {named_x, named_y};
}
void clear_object_record(TileLayer& layer, const TypeRegistry& types, std::int32_t x,
                         std::int32_t y, std::vector<std::uint64_t>* cleared,
                         const Terrain* fisher_terrain) {
    // , the clear arm. deviation:
    // the replacement arm (island +0x18 high nibble)
    // is not modelled (OQ-201). The arm keeps the height byte and bits 25–31;
    // those are not columns (OQ-060, OQ-204, OQ-205).
    const std::uint64_t clicked = layer.index_of(x, y);
    if (clicked == kNoSlot) {
        return;
    }
    const std::uint32_t id = layer.object(clicked);
    if (id == 0) {
        return; // : a zero id writes nothing
    }
    const BuildingType* type = types.find(TypeId{id});
    if (type == nullptr) {
        // The original calls the type lookup and uses the pointer
        // at once; it is not given a null. The loader skips an id
        // the catalogue does not hold. A spec that still names one
        // is written on that tile only, so the clear undoes that one tile.
        layer.set_object(clicked, 0);
        if (cleared != nullptr) {
            cleared->push_back(clicked);
        }
        layer.set_foot_dx(clicked, 0);
        layer.set_foot_dy(clicked, 0);
        layer.set_foot_rotation(clicked, 0);
        layer.set_foot_anchor(clicked, 0);
        layer.set_walk_code(clicked, 2);
        layer.set_walk_mask(clicked, 0);
        return;
    }
    const std::uint8_t rotation = layer.foot_rotation(clicked);
    // Widened byte 2 (T33.5 step 1: no shipped edge above 8, so the low 3 + 3
    // bits are the whole offset). The origin is clicked − (dx, dy).
    const std::int64_t x0 = std::int64_t{x} - std::int64_t{layer.foot_dx(clicked)};
    const std::int64_t y0 = std::int64_t{y} - std::int64_t{layer.foot_dy(clicked)};
    const auto [fw, fh] = footprint(*type, rotation);
    for (std::uint32_t dy = 0; dy < fh; ++dy) {
        for (std::uint32_t dx = 0; dx < fw; ++dx) {
            const std::int64_t px = x0 + std::int64_t{dx};
            const std::int64_t py = y0 + std::int64_t{dy};
            if (px < INT32_MIN || px > INT32_MAX || py < INT32_MIN || py > INT32_MAX) {
                continue;
            }
            const std::uint64_t i =
                layer.index_of(static_cast<std::int32_t>(px), static_cast<std::int32_t>(py));
            if (i == kNoSlot) {
                continue;
            }
            // : id, rotation and the in-footprint offset.
            if (layer.object(i) != id || layer.foot_rotation(i) != rotation ||
                layer.foot_dx(i) != dx || layer.foot_dy(i) != dy) {
                continue;
            }
            layer.set_object(i, 0);
            if (cleared != nullptr) {
                cleared->push_back(i);
            }
            layer.set_foot_dx(i, 0);
            layer.set_foot_dy(i, 0);
            layer.set_foot_rotation(i, 0);
            layer.set_foot_anchor(i, 0); // and al, 0x3f; phase stays
            layer.set_walk_code(i, 2);
            layer.set_walk_mask(i, 0);
        }
    }
    if (fisher_terrain != nullptr) {
        const auto left = std::max<std::int64_t>(x0, layer.x0());
        const auto top = std::max<std::int64_t>(y0, layer.y0());
        const auto right =
            std::min<std::int64_t>(x0 + fw, std::int64_t{layer.x0()} + layer.width());
        const auto bottom =
            std::min<std::int64_t>(y0 + fh, std::int64_t{layer.y0()} + layer.height());
        if (right > left && bottom > top)
            static_cast<void>(fill_fish_resources(
                layer, fisher_terrain->height,
                TileRect{static_cast<std::int32_t>(left), static_cast<std::int32_t>(top),
                         static_cast<std::uint32_t>(right - left),
                         static_cast<std::uint32_t>(bottom - top)},
                true));
    }
}
void restore_building_tiles_after_clear(Island& island, const TypeRegistry& types,
                                        const std::vector<std::uint64_t>& cleared) {
    if (cleared.empty() || island.tiles.width() == 0u) {
        return;
    }
    const std::int32_t x0 = island.tiles.x0();
    const std::int32_t y0 = island.tiles.y0();
    const std::uint32_t w = island.tiles.width();
    for (const std::uint64_t idx : cleared) {
        if (idx >= island.tiles.tile_count() || island.tiles.object(idx) != 0u) {
            continue;
        }
        std::uint32_t serial = 0u;
        for (const std::vector<std::uint32_t>& grid : island.cache.grids) {
            if (idx < grid.size() && grid[static_cast<std::size_t>(idx)] != 0u) {
                serial = grid[static_cast<std::size_t>(idx)];
                break;
            }
        }
        if (serial == 0u) {
            continue;
        }
        const Building* b = island.find_building(make_building_id(island.index, serial));
        const BuildingType* bt = b != nullptr ? types.find(b->type) : nullptr;
        if (b == nullptr || bt == nullptr) {
            continue;
        }
        const std::int32_t tx = x0 + static_cast<std::int32_t>(idx % w);
        const std::int32_t ty = y0 + static_cast<std::int32_t>(idx / w);
        const auto [fw, fh] = footprint(*bt, b->rotation);
        if (tx < b->x || ty < b->y || tx >= b->x + static_cast<std::int32_t>(fw) ||
            ty >= b->y + static_cast<std::int32_t>(fh)) {
            continue;
        }
        const auto dx = static_cast<std::uint32_t>(tx - b->x);
        const auto dy = static_cast<std::uint32_t>(ty - b->y);
        island.tiles.set_object(idx, bt->id.v);
        island.tiles.set_foot_dx(idx, static_cast<std::uint16_t>(dx));
        island.tiles.set_foot_dy(idx, static_cast<std::uint16_t>(dy));
        island.tiles.set_foot_rotation(idx, b->rotation);
        island.tiles.set_foot_anchor(idx, 0u);
        island.tiles.set_phase(idx, 0u);
        island.tiles.set_item_height(idx, b->byte0f);
        island.tiles.set_walk_code(idx, walk_code(*bt, b->rotation));
        island.tiles.set_walk_mask(idx, walk_mask(*bt, dx, dy, b->rotation));
    }
}
WalkRecord walk_record(const Island& island, const TypeRegistry& types, TileXY p) {
    static_cast<void>(types); // kept for API compatibility; the record is read from the tile layer
    const auto i = island.tiles.index_of(p.x, p.y);
    if (i == kNoSlot) {
        return {0, 0x1ff};
    }
    return {island.tiles.walk_code(i), island.tiles.walk_mask(i), true};
}
WalkCells::WalkCells(const Island& island, const TypeRegistry& types, const WalkTables& tables,
                     TileRect rect, std::uint32_t edge, std::optional<SearchArea> disc,
                     WalkCellMode mode, std::uint8_t water_threshold,
                     std::optional<TileRect> exclude_home_rect)
    : island_(island), types_(types), tables_(tables), edge_(edge), disc_(std::move(disc)),
      mode_(mode), water_threshold_(water_threshold), exclude_home_rect_(exclude_home_rect) {
    // D: clip in world tiles, not island-relative origin.
    const std::int64_t x0 = std::max(rect.x0, island.tiles.x0()),
                       y0 = std::max(rect.y0, island.tiles.y0());
    const auto x1 = std::max(x0, std::min(std::int64_t{rect.x0} + rect.w,
                                          std::int64_t{island.tiles.x0()} + island.tiles.width()));
    const auto y1 = std::max(y0, std::min(std::int64_t{rect.y0} + rect.h,
                                          std::int64_t{island.tiles.y0()} + island.tiles.height()));
    rect_ = {static_cast<std::int32_t>(x0), static_cast<std::int32_t>(y0),
             static_cast<std::uint32_t>(x1 - x0), static_cast<std::uint32_t>(y1 - y0)};
    if (edge_ > 0 && edge_ <= kWorldEdgeBound && rect_.w > 0 && rect_.h > 0) {
        chunk_w_ = std::min(edge_, rect_.w);
        chunk_h_ = std::min(edge_, rect_.h);
        grid_w_ = (rect_.w + edge_ - 1u) / edge_;
        grid_h_ = (rect_.h + edge_ - 1u) / edge_;
    }
}
namespace {
// Each mask bit denotes one blocked subcell of a 3x3 tile. Opening only
// these outer lanes keeps dense blocks connected without piercing houses.
struct HouseYard {
    bool left = false, right = false, top = false, bottom = false;
    bool neighbour = false;
};

HouseYard house_yard(const Island& island, const TypeRegistry& types, TileXY p,
                     const SearchArea* home = nullptr) {
    const Slot i = island.tile_index(p.x, p.y);
    if (i == kNoSlot) {
        return {};
    }
    const auto* type = types.find(TypeId{island.tiles.object(i)});
    if (!type || type->cls != RuntimeClass::House) {
        return {};
    }
    const auto [w, h] = footprint(*type, island.tiles.foot_rotation(i));
    const auto dx = island.tiles.foot_dx(i), dy = island.tiles.foot_dy(i);
    // The resident search is always centred on its home. Keep the home's
    // real entrance paths, including doors recessed inside the footprint.
    const bool own = home && p.x - dx <= home->cx0 && p.y - dy <= home->cy0 &&
                     home->cx0 < std::int64_t{p.x} - dx + w &&
                     home->cy0 < std::int64_t{p.y} - dy + h;
    return {dx == 0, dx + 1u == w, dy == 0, dy + 1u == h, !own};
}
HouseYard transit_yard_edges(const Island& island, const TypeRegistry& types, TileXY p) {
    const auto hy = house_yard(island, types, p);
    if (hy.left || hy.right || hy.top || hy.bottom) {
        return hy;
    }
    const Slot i = island.tile_index(p.x, p.y);
    if (i == kNoSlot) {
        return {};
    }
    const auto* type = types.find(TypeId{island.tiles.object(i)});
    if (!type || !is_enterable_service_building(type->cls)) {
        return {};
    }
    const auto [w, h] = footprint(*type, island.tiles.foot_rotation(i));
    const auto dx = island.tiles.foot_dx(i), dy = island.tiles.foot_dy(i);
    return {dx == 0, dx + 1u == w, dy == 0, dy + 1u == h, true};
}
} // namespace

FixedPos resident_transit_point(const Island& island, const TypeRegistry& types, TileXY p) {
    const auto yard = house_yard(island, types, p);
    return subcell_centre(p, yard.left ? 0u : (yard.right ? 2u : 1u),
                          yard.top ? 0u : (yard.bottom ? 2u : 1u));
}

FixedPos resident_transit_point_dir(const Island& island, const TypeRegistry& types, TileXY prev,
                                    TileXY p, TileXY next) {
    const Slot ti = island.tile_index(p.x, p.y);
    std::uint16_t eff_mask = 0u;
    bool constrained = false;
    if (ti != kNoSlot) {
        const std::uint16_t raw_mask9 = static_cast<std::uint16_t>(island.tiles.walk_mask(ti) & 0x1ffu);
        if (raw_mask9 != 0u) {
            eff_mask = raw_mask9;
            constrained = true;
        }
    }
    const auto yard = transit_yard_edges(island, types, p);
    if (!yard.left && !yard.right && !yard.top && !yard.bottom && !constrained) {
        return tile_centre(p);
    }
    constexpr std::int32_t kYardSeamLo = 12;
    constexpr std::int32_t kYardSeamHi = 244;
    const bool touches_left = prev.x < p.x || next.x < p.x;
    const bool touches_right = prev.x > p.x || next.x > p.x;
    const bool touches_top = prev.y < p.y || next.y < p.y;
    const bool touches_bottom = prev.y > p.y || next.y > p.y;
    std::int32_t ox = 128;
    std::int32_t oy = 128;
    if (yard.left && (!yard.right || touches_left)) {
        ox = kYardSeamLo;
    } else if (yard.right) {
        ox = kYardSeamHi;
    }
    if (yard.top && (!yard.bottom || touches_top)) {
        oy = kYardSeamLo;
    } else if (yard.bottom) {
        oy = kYardSeamHi;
    }
    // Along a straight alley hugging one edge, keep the perpendicular axis centred unless both
    // edges are open corners; on a corner tile, bias toward the outer seam of the turn.
    if (yard.left && yard.right && !touches_left && !touches_right) {
        ox = kYardSeamLo;
    }
    if (yard.top && yard.bottom && !touches_top && !touches_bottom) {
        oy = kYardSeamLo;
    }
    // Review #10: Derive waypoints from the EXACT same 9-bit subcell mask used by WalkCells so a
    // transit point NEVER lands inside a blocked subcell (e.g. Chapel mask 91 blocking (0,0)).
    if (constrained && eff_mask != 0x1ffu) {
        auto sub_of = [](std::int32_t coord) -> unsigned {
            return coord < 86 ? 0u : (coord >= 171 ? 2u : 1u);
        };
        auto open_sub = [&](unsigned sx, unsigned sy) -> bool {
            return ((eff_mask >> (sy * 3u + sx)) & 1u) == 0u;
        };
        const unsigned cur_sx = sub_of(ox);
        const unsigned cur_sy = sub_of(oy);
        if (!open_sub(cur_sx, cur_sy)) {
            // Pick the open subcell best aligned with entry/exit directions prev -> p -> next.
            int best_score = std::numeric_limits<int>::min();
            unsigned best_sx = 1u, best_sy = 1u;
            bool found = false;
            const int want_x = (touches_right ? 1 : 0) - (touches_left ? 1 : 0);
            const int want_y = (touches_bottom ? 1 : 0) - (touches_top ? 1 : 0);
            for (unsigned sy = 0u; sy < 3u; ++sy) {
                for (unsigned sx = 0u; sx < 3u; ++sx) {
                    if (!open_sub(sx, sy)) {
                        continue;
                    }
                    int sc = 0;
                    if (touches_left && sx == 0u) sc += 20;
                    if (touches_right && sx == 2u) sc += 20;
                    if (touches_top && sy == 0u) sc += 20;
                    if (touches_bottom && sy == 2u) sc += 20;
                    if (want_x == 0 && sx == 1u) sc += 6;
                    if (want_y == 0 && sy == 1u) sc += 6;
                    // Prefer perimeter subcells hugging the yard edge when open.
                    if ((yard.left && sx == 0u) || (yard.right && sx == 2u)) sc += 8;
                    if ((yard.top && sy == 0u) || (yard.bottom && sy == 2u)) sc += 8;
                    if (!found || sc > best_score) {
                        best_score = sc;
                        best_sx = sx;
                        best_sy = sy;
                        found = true;
                    }
                }
            }
            if (found) {
                static constexpr std::array<std::int32_t, 3> kSubLo{kYardSeamLo, 128, kYardSeamHi};
                static constexpr std::array<std::int32_t, 3> kSubMid{42, 128, 214};
                ox = ((best_sx == 0u && yard.left) || (best_sx == 2u && yard.right))
                         ? kSubLo[best_sx]
                         : kSubMid[best_sx];
                oy = ((best_sy == 0u && yard.top) || (best_sy == 2u && yard.bottom))
                         ? kSubLo[best_sy]
                         : kSubMid[best_sy];
            }
        }
    }
    return FixedPos{p.x * 256 + ox, p.y * 256 + oy};
}

std::uint16_t WalkCells::point_mask(TileXY p) const {
    // : increments the cell mode; mode 4
    //  supplies nine free subcells even on closed sea cells.
    if (mode_ == WalkCellMode::FisherSea || mode_ == WalkCellMode::FisherSeaEnhanced) {
        return std::uint16_t{0};
    }
    return record(p).mask9;
}
WalkRecord WalkCells::record(TileXY p) const {
    if (mode_ != WalkCellMode::FisherSea && mode_ != WalkCellMode::FisherSeaEnhanced) {
        // In Enhanced Mode, rivers & waterfalls (PRODTYPE 353 FLUSS / 355 WASSERFALL, e.g.
        // 2701..2709) are impassable to all land walkers and carts unless bridged (PRODTYPE 198
        // overwrites the tile object with the bridge piece). Strict Land/ResidentStrict keeps
        // original-parity walk_record untouched for pinned canary tests.
        if (mode_ == WalkCellMode::LandEnhanced || mode_ == WalkCellMode::ResidentEnhanced) {
            if (const Slot ti = island_.tile_index(p.x, p.y); ti != kNoSlot) {
                const std::uint32_t obj = island_.tiles.object(ti);
                if (obj != 0u) {
                    if (const BuildingType* bt = types_.find(TypeId{obj});
                        bt != nullptr && is_river_object(*bt)) {
                        return {7, 511, true};
                    }
                }
            }
        }
        auto r = walk_record(island_, types_, p);
        if ((mode_ != WalkCellMode::ResidentEnhanced && mode_ != WalkCellMode::ResidentStrict) ||
            r.code != 4) {
            return r;
        }
        // Use the same mask for entrance floods and transit.
        const auto yard = house_yard(island_, types_, p, disc_ ? &*disc_ : nullptr);
        if (mode_ == WalkCellMode::ResidentStrict) {
            // Strict pass: neighboring house footprints are completely closed; own home keeps its
            // authentic entrance paths.
            if (yard.neighbour) {
                r.mask9 = 511;
            }
            return r;
        }
        if (yard.neighbour) {
            r.mask9 = 511;
        }
        if (yard.left) {
            r.mask9 &= 0b110110110u;
        }
        if (yard.top) {
            r.mask9 &= 0b111111000u;
        }
        if (yard.right) {
            r.mask9 &= 0b011011011u;
        }
        if (yard.bottom) {
            r.mask9 &= 0b000111111u;
        }
        return r;
    }
    const auto x = std::int64_t{p.x} - island_.tiles.x0();
    const auto y = std::int64_t{p.y} - island_.tiles.y0();
    if (!island_.terrain || x < 0 || y < 0 || x >= island_.tiles.width() ||
        y >= island_.tiles.height())
        return {7, 511, false};
    const auto cell = fisher_cell_at(island_.terrain->height, island_.tiles.width(),
                                     island_.tiles.height(), static_cast<std::uint32_t>(x),
                                     static_cast<std::uint32_t>(y), water_threshold_);
    if (!cell)
        return {7, 511, false};
    if (cell->walkable_water) {
        const Slot ti = island_.tile_index(p.x, p.y);
        if (ti != kNoSlot) {
            const std::uint32_t obj = island_.tiles.object(ti);
            if (obj != 0u) {
                if (const BuildingType* bt = types_.find(TypeId{obj}); bt != nullptr) {
                    if (is_road_pier(*bt)) {
                        return {7, 511, true};
                    }
                    if (mode_ == WalkCellMode::FisherSeaEnhanced) {
                        const bool inside_home =
                            exclude_home_rect_.has_value() && p.x >= exclude_home_rect_->x0 &&
                            p.y >= exclude_home_rect_->y0 &&
                            p.x < exclude_home_rect_->x0 +
                                      static_cast<std::int32_t>(exclude_home_rect_->w) &&
                            p.y < exclude_home_rect_->y0 +
                                      static_cast<std::int32_t>(exclude_home_rect_->h);
                        const bool is_coastal_obstacle =
                            (bt->flags_word & 0x7000u) == 0x2000u ||
                            bt->cls == RuntimeClass::Market ||
                            bt->cls == RuntimeClass::MarketCombi ||
                            bt->cls == RuntimeClass::Shipyard ||
                            bt->cls == RuntimeClass::Whaler || bt->cls == RuntimeClass::Farm;
                        if (!inside_home && is_coastal_obstacle) {
                            return {7, 511, true};
                        }
                    }
                }
            }
        }
    }
    return {static_cast<std::uint16_t>(cell->walkable_water ? 0 : 7), cell->blocked_mask, true};
}
WalkCell* WalkCells::chunk(TileXY p) {
    const std::int64_t x = std::int64_t{p.x} - rect_.x0, y = std::int64_t{p.y} - rect_.y0;
    if (edge_ == 0 || edge_ > kWorldEdgeBound || x < 0 || y < 0 || x >= rect_.w || y >= rect_.h) {
        return nullptr;
    }
    const auto cx = static_cast<std::uint32_t>(x / edge_);
    const auto cy = static_cast<std::uint32_t>(y / edge_);
    const std::size_t stride = std::size_t{chunk_w_} * chunk_h_;
    const std::uint32_t empty_slot = ~std::uint32_t{0};
    if (chunk_slots_.empty()) {
        chunk_slots_.assign(std::size_t{grid_w_} * grid_h_, empty_slot);
    }
    std::uint32_t& slot = chunk_slots_[std::size_t{cy} * grid_w_ + cx];
    if (slot == empty_slot) {
        const std::size_t ordinal = static_cast<std::size_t>(chunk_count_++);
        slot = static_cast<std::uint32_t>(ordinal);
        const std::size_t base = ordinal * stride;
        cell_pool_.resize(base + stride);
        const std::uint32_t width = chunk_w_, height = chunk_h_;
        for (std::uint32_t dy = 0; dy < height; ++dy) {
            for (std::uint32_t dx = 0; dx < width; ++dx) {
                const std::int64_t px = std::int64_t{rect_.x0} + std::int64_t{cx} * edge_ + dx;
                const std::int64_t py = std::int64_t{rect_.y0} + std::int64_t{cy} * edge_ + dy;
                if (px >= std::int64_t{rect_.x0} + rect_.w ||
                    py >= std::int64_t{rect_.y0} + rect_.h) {
                    continue;
                }
                const TileXY world{static_cast<std::int32_t>(px), static_cast<std::int32_t>(py)};
                const auto r = record(world);
                // walk_record always returns supported = true now (task T33.4 fix-up F5):
                // the per-tile walk record is read from the tile layer's walk_code /
                // walk_mask columns, which the placement writers fill for every tile
                // of an object's footprint. Mode 3 additionally requires valid HEIGHT input.
                WalkCell c;
                if (mode_ == WalkCellMode::FisherSea) {
                    // : exact mode-3 words; no land mapper/disc.
                    complete_ = complete_ && r.supported;
                    c = {static_cast<std::uint16_t>(r.code == 0 ? 0x0fff : 0), r.code};
                } else {
                    complete_ = true;
                    c = {r.mask9 < tables_.mapper.size() ? tables_.mapper[r.mask9]
                                                         : std::uint16_t{0},
                         r.code};
                    // B10a / S-07: under enhanced resident modes, keep MarketStall footprints closed
                    // to through-transit (c.low = 0). Under ResidentStrict, also close enterable
                    // service buildings; under ResidentEnhanced, respect their authentic rotated
                    // WALKMASK (r.mask9) directly so solid walls stay blocked while both perimeter
                    // approaches (Chapel 1320 / Tavern 1335) AND recessed courtyard doorways
                    // (School 1346 at (1,2)/(2,2), University 1379, Church 1325) stay walkable.
                    if (mode_ == WalkCellMode::ResidentStrict ||
                        mode_ == WalkCellMode::ResidentEnhanced) {
                        const Slot ti = island_.tile_index(world.x, world.y);
                        if (ti != kNoSlot) {
                            const auto* bt = types_.find(TypeId{island_.tiles.object(ti)});
                            if (bt != nullptr &&
                                (bt->cls == RuntimeClass::MarketStall ||
                                 (mode_ == WalkCellMode::ResidentStrict &&
                                  is_enterable_service_building(bt->cls)))) {
                                c.low = 0;
                            }
                        }
                    }
                }
                // D: outside disc closes high word, low unchanged.
                if (mode_ != WalkCellMode::FisherSea && disc_ && !disc_->contains(world.x, world.y)) {
                    c.high = static_cast<std::uint16_t>((c.high & 0xfc07) | 7);
                }
                cell_pool_[base + std::size_t{dy} * width + dx] = c;
            }
        }
    }
    return &cell_pool_[std::size_t{slot} * stride];
}
WalkCell WalkCells::get(TileXY p) {
    WalkCell* c = chunk(p);
    if (!c) {
        return {};
    }
    const auto x = static_cast<std::uint32_t>(std::int64_t{p.x} - rect_.x0) % edge_;
    const auto y = static_cast<std::uint32_t>(std::int64_t{p.y} - rect_.y0) % edge_;
    return c[std::size_t{y} * chunk_w_ + x];
}
bool WalkCells::set(TileXY p, WalkCell value) {
    WalkCell* c = chunk(p);
    if (!c) {
        return false;
    }
    const auto x = static_cast<std::uint32_t>(std::int64_t{p.x} - rect_.x0) % edge_;
    const auto y = static_cast<std::uint32_t>(std::int64_t{p.y} - rect_.y0) % edge_;
    c[std::size_t{y} * chunk_w_ + x] = value;
    return true;
}
void invalidate_claims(Island& island, const Rules& rules,
                       const std::vector<std::uint64_t>& tiles) {
    if (!rules.forestry_claim_hygiene) {
        return; // faithful: placement and clearing keep bit 29
    }
    const TileLayer& layer = island.tiles;
    for (const std::uint64_t i : tiles) {
        if (i >= layer.tile_count()) {
            continue;
        }
        if (layer.claimed(i)) {
            island.tiles.set_aux(i, layer.aux(i) & ~kTileClaim);
        }
        const TileXY xy{layer.x0() + static_cast<std::int32_t>(i % layer.width()),
                        layer.y0() + static_cast<std::int32_t>(i / layer.width())};
        island.claims.erase(xy);
    }
}

} // namespace anno::sim
