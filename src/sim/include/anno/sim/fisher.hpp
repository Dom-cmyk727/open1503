// State-free fisher geometry; g.
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <span>

#include <anno/sim/ids.hpp>

namespace anno::sim {
class TileLayer;
// : the shipped fish depth, not a size cap.
inline constexpr std::uint8_t kFisherFillThreshold = 16;
// Load/area-clear fish branch of, clipped row-major.
// No draw, allocation, terrain write or new state. A disabled call or a missing
// width*height HEIGHT column writes nothing. Resource 11 is the original's lookup
// literal; parameters expose the rule defaults without imposing content-size limits.
[[nodiscard]] std::uint64_t fill_fish_resources(TileLayer& tiles,
                                                std::span<const std::uint8_t> heights,
                                                TileRect area, bool enabled,
                                                std::uint8_t threshold = kFisherFillThreshold,
                                                TypeId resource = TypeId{11});

// , initialized at:
// byte(trunc(value / f32(0.04))) = 32. A rule value, not a size limit;
// passed explicitly (or by this default) so future rules can select another value.
inline constexpr std::uint8_t kFisherWaterThreshold = 32;

// Logical corner (cx,cy), 0 <= cx <= width, 0 <= cy <= height. The supplied
// row-major HEIGHT column must have exactly width*height bytes. Last row/column
// are zero. No allocation or stored grid.
[[nodiscard]] std::optional<std::uint8_t> fisher_corner(std::span<const std::uint8_t> heights,
                                                        std::uint32_t width, std::uint32_t height,
                                                        std::uint32_t cx, std::uint32_t cy);

struct FisherCell {
    std::uint8_t mean;
    bool walkable_water;
    std::uint16_t blocked_mask;
    std::uint16_t usable_mask;
    friend bool operator==(const FisherCell&, const FisherCell&) = default;
};
// Four corners are geometry, not a fixed content count. AnnoWelt.dll
// : unsigned mean, strict water
// comparison. Island +0x12c returns blocked bits; goal-pop
// uses 0x1ff minus those bits. Equality is blocked and has no usable goal subcells.
[[nodiscard]] FisherCell fisher_cell(const std::array<std::uint8_t, 4>& corners,
                                     std::uint8_t threshold = kFisherWaterThreshold);
[[nodiscard]] std::optional<FisherCell>
fisher_cell_at(std::span<const std::uint8_t> heights, std::uint32_t width, std::uint32_t height,
               std::uint32_t x, std::uint32_t y, std::uint8_t threshold = kFisherWaterThreshold);

struct FisherSearchRect {
    std::uint16_t x, y;
    std::uint8_t width, height;
    friend bool operator==(const FisherSearchRect&, const FisherSearchRect&) = default;
};
// ; fisher_ref.py search_rect. Integer-only.
// Origins wrap modulo 65536, extents modulo 256 (including zero), never clamp
// to the map. These narrow result widths reproduce the decoded arithmetic,
// not a map/radius limit. Widened intermediates allow any u32 radius/footprint.
// A zero footprint is invalid; no rectangle is returned. No float overload.
[[nodiscard]] std::optional<FisherSearchRect> fisher_search_rect(std::uint16_t x, std::uint16_t y,
                                                                 std::uint32_t width,
                                                                 std::uint32_t height,
                                                                 std::uint32_t radius);
} // namespace anno::sim
