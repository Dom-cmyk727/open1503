// T33.2 pure walking inputs. Evidence: transport.md sections3.4.11-14,
// state.md section5.9. No cells/tables are state or serialized here.
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <anno/formats/annowelt.hpp>
#include <anno/sim/fisher.hpp>
#include <anno/sim/island.hpp>
#include <anno/sim/transport.hpp>
#include <anno/sim/types.hpp>
namespace anno::sim {
using WalkTables = formats::annowelt::WalkTables;
struct WalkRecord {
    std::uint16_t code = 2, mask9 = 0;
    bool supported = true;
};
struct WalkCell {
    std::uint16_t low = 0, high = 0;
    friend bool operator==(const WalkCell&, const WalkCell&) = default;
};
[[nodiscard]] std::string validate_walk_tables(const WalkTables&);
/// FNV-1a 64 over the complete table input with explicit little-endian fields/counts.
[[nodiscard]] std::uint64_t walk_tables_digest(const WalkTables&);
/// Own tiny synthetic data, never a copy of the original tables.
[[nodiscard]] std::shared_ptr<const WalkTables> synthetic_walk_tables();
[[nodiscard]] std::uint8_t admission(const WalkTables&, std::uint32_t layer, std::uint16_t code);
[[nodiscard]] std::uint8_t cost(const WalkTables&, std::uint32_t layer, std::uint16_t code,
                                std::uint32_t j);
[[nodiscard]] std::uint16_t walk_code(const BuildingType&, std::uint32_t rotation);
[[nodiscard]] std::uint16_t walk_mask(const BuildingType&, std::uint32_t dx, std::uint32_t dy,
                                      std::uint32_t rotation);
/// The original's per-tile walk-record writer (transport.md §3.4.13). For every
/// tile (dx, dy) of footprint(type, rotation) sets walk_code =
/// walk_code(type, rotation) and walk_mask = walk_mask(type, dx, dy, rotation).
/// A type whose HEAD flags word has bit 0x10 (BuildingType::flags_word, type
/// +0x12; AnnoWelt placement test) ORs the sampled mask
/// into the old one. Every other type replaces the
/// mask. The code is always replaced
/// . Tiles outside the layer are skipped.
void write_walk_record(TileLayer&, const BuildingType&, std::int32_t x0, std::int32_t y0,
                       std::uint32_t rotation);
/// The original's working block ( and, step
/// ). The rule, not a limit: a larger footprint uses
/// more blocks.
inline constexpr std::uint32_t kPlacementBlockEdge = 8;
/// The original's placement writer (transport.md §3.4.17, AnnoWelt
/// ). Blocks run row by row, then column by column;
/// inside a block, rows are outer and columns inner. The ordinary path writes
/// the id, the world dx/dy, the rotation, the phase and the anchor (1 on the
/// first written tile of the block, then 0), then the walk code and mask. The overlay
/// path (HEAD flags bit 0x10) writes the same fields
/// except on a tile whose id is non-zero, whose type has flag 0x10 and whose
/// anchor is set; the anchor flag stays set across a
/// skipped tile. The code is replaced and the mask is ORed on
/// every footprint tile, including one the first pass skipped
/// . Returns how many first-dword writes that skip
/// suppressed. Byte 3 bit 6 is not stored. The height byte ( overlay,
///  ordinary) is stored in TileLayer::item_height of every tile written
/// (MAP-NAV-3 N3); a tile the overlay skip leaves alone keeps its byte. The
/// callers pass the loaded item's height (island file item `state >> 8`, a
/// loaded building's byte0f, a founding's terrain byte, a command-built building's
/// PlacementResult::height); island growth passes 0
/// .
/// `written`, when given, receives the index of every tile whose object id was written (MAP-ECON-1
/// E3: the enhanced claim invalidation, Rules::forestry_claim_hygiene).
std::uint32_t place_object_record(TileLayer&, const TypeRegistry&, const BuildingType&,
                                  std::int32_t x0, std::int32_t y0, std::uint32_t rotation,
                                  std::uint8_t phase, std::uint8_t item_height = 0,
                                  std::vector<std::uint64_t>* written = nullptr);
/// The clear arm of (``). An id of 0
/// writes nothing (``). Otherwise the origin is `(x − foot_dx, y −
/// foot_dy)` and the rotation is the tile's `foot_rotation`
/// (``). Each footprint tile whose id, rotation and offset
/// match (``) gets id 0, `foot_dx` / `foot_dy` /
/// `foot_rotation` 0, `foot_anchor` 0 (`and al, 0x3f` at `` keeps
/// phase bits 0–5 and clears bit 7), code 2 and mask 0. deviation: the
/// replacement arm (the high nibble of island `+0x18`, ``)
/// is not modelled (OQ-201). The arm also keeps the height byte (TileLayer::item_height
/// is left alone, faithful) and second-dword bits 25–31; the latter are not columns
/// (OQ-204, OQ-205).
/// `cleared`, when given, receives the index of every tile it cleared (MAP-ECON-1 E3).
void clear_object_record(TileLayer&, const TypeRegistry&, std::int32_t x, std::int32_t y,
                         std::vector<std::uint64_t>* cleared = nullptr,
                         const Terrain* fisher_terrain = nullptr);
/// Restores an active building's tile record on any tile in `cleared` covered by an active
/// building footprint (prevents clearing a multi-tile scenery object skipped by an overlay
/// building from leaving an active building footprint tile with object == 0).
void restore_building_tiles_after_clear(Island& island, const TypeRegistry& types,
                                        const std::vector<std::uint64_t>& cleared);
/// MAP-ECON-1 E3, enhanced only: with Rules::forestry_claim_hygiene
/// every tile of `tiles` loses the claim bit and its owner entry; with the rule off (the original:
/// placement and clearing keep bit 29) nothing changes.
void invalidate_claims(Island& island, const Rules& rules, const std::vector<std::uint64_t>& tiles);
/// The tile `remove_building` passes to `clear_object_record` (F37).
/// `holding_id` false: `(named_x, named_y)`, the coordinates RemoveAt was given
/// (AnnoWelt ``). `holding_id` true: that tile when its
/// object id is `type.id`, otherwise the first footprint tile in
/// `place_object_record`'s block order that holds the id, otherwise the named
/// tile (no footprint tile holds it).
[[nodiscard]] std::pair<std::int32_t, std::int32_t>
removal_clear_xy(const TileLayer& layer, const BuildingType& type, std::int32_t origin_x,
                 std::int32_t origin_y, std::uint8_t rotation, std::int32_t named_x,
                 std::int32_t named_y, bool holding_id);
[[nodiscard]] WalkRecord walk_record(const Island&, const TypeRegistry&, TileXY);
/// Enhanced walking waypoint on the same perimeter lane opened by ResidentEnhanced.
[[nodiscard]] FixedPos resident_transit_point(const Island&, const TypeRegistry&, TileXY);
/// Direction-aware outer-seam waypoint for enhanced residents traversing a perimeter house tile.
[[nodiscard]] FixedPos resident_transit_point_dir(const Island&, const TypeRegistry&, TileXY prev,
                                                  TileXY p, TileXY next);
/// Per-search scratch; source island, types and tables must outlive it and stay unchanged.
/// Coordinates are world tiles; rectangle clipped to island.
enum class WalkCellMode : std::uint8_t {
    Land = 0,
    ResidentEnhanced = 1,
    ResidentStrict = 2,
    FisherSea = 3,
    FisherSeaEnhanced = 4,
    LandEnhanced = 5
};
class WalkCells {
  public:
    WalkCells(const Island&, const TypeRegistry&, const WalkTables&, TileRect,
              std::uint32_t chunk_edge = 4, std::optional<SearchArea> disc = {},
              WalkCellMode mode = WalkCellMode::Land,
              std::uint8_t water_threshold = kFisherWaterThreshold,
              std::optional<TileRect> exclude_home_rect = {});
    [[nodiscard]] WalkCell get(TileXY);
    /// The mapped low word is not invertible; start floods need the raw bitmap.
    [[nodiscard]] WalkRecord record(TileXY p) const;
    /// Point floods use the paired subcell mode, not the coarse cell's blocked mask.
    /// Fisher mode 3 pairs with all-free mode 4 (fisher.md 10.2); Land keeps mode 1.
    [[nodiscard]] std::uint16_t point_mask(TileXY p) const;
    /// Search marks remain in this scratch store. Outside rectangle writes fail.
    bool set(TileXY, WalkCell);
    [[nodiscard]] TileRect rect() const { return rect_; }
    [[nodiscard]] bool complete() const { return complete_; }
    [[nodiscard]] std::size_t allocated_chunks() const {
        return static_cast<std::size_t>(chunk_count_);
    }

  private:
    WalkCell* chunk(TileXY);
    const Island& island_;
    const TypeRegistry& types_;
    const WalkTables& tables_;
    TileRect rect_;
    std::uint32_t edge_;
    std::uint32_t chunk_w_ = 0;
    std::uint32_t chunk_h_ = 0;
    std::uint32_t grid_w_ = 0;
    std::uint32_t grid_h_ = 0;
    bool complete_ = true;
    std::optional<SearchArea> disc_;
    WalkCellMode mode_ = WalkCellMode::Land;
    std::uint8_t water_threshold_ = kFisherWaterThreshold;
    std::optional<TileRect> exclude_home_rect_;
    std::uint64_t chunk_count_ = 0;
    std::vector<std::uint32_t> chunk_slots_;
    std::vector<WalkCell> cell_pool_;
};
} // namespace anno::sim
