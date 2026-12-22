// The OBJECTPOS record of an Anlagen.dat entry: a list of sub-records, each a 6-byte name, a u16
// size and `size` data bytes (FIRE, SCHUSS, AUSPOS, HIMAP, WPLANE, CONPO2, CONPOS in the GOG
// file). CONPO2 holds the type's entrance arrows, 3 bytes each: x and y in thirds of a tile from
// the footprint corner, then the footprint side (AnnoGame.dll loader:
// count = size / 3, records at type +0x22c; docs/formats/anlagen.md "OBJECTPOS",
// ). Every other sub-record is kept as raw bytes, so the record writes back
// byte for byte.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <anno/formats/bytes.hpp>
#include <anno/formats/result.hpp>

namespace anno::formats::objectpos {

/// The sub-record header: 6 name bytes (NUL-padded) and the u16 size.
inline constexpr std::size_t kHeaderLen = 8;
inline constexpr std::size_t kNameLen = 6;
/// One CONPO2 arrow record.
inline constexpr std::size_t kArrowLen = 3;
/// One WPLANE walk-plane quad record (u8 type + 3 pad + 4 * Vec3f).
inline constexpr std::size_t kWPlaneLen = 52;

/// One CONPO2 record. `side` is the file's byte as is: 0..3 (-x, +y, +x, -y) in every type that
/// is built; types 261 and 1571 carry 215, which the original indexes past its side table with.
struct Arrow {
    std::uint8_t x3 = 0, y3 = 0, side = 0;
    bool operator==(const Arrow&) const = default;
};

/// One WPLANE walk-plane quad (52 bytes in OBJECTPOS/WPLANE).
/// `type`: 0 = flat at v[0][1], 1 = sloped ramp, 2 = 2-triangle quad split along V1..V3.
/// `v[k] = {x, y, z}`: x, z in unrotated (rot=0) building-local tile coords [0..W0]x[0..H0],
/// y = vertical height offset in world units (1 HEIGHT unit = 0.04 world units).
struct WPlaneQuad {
    std::uint8_t type = 0;
    std::array<std::array<float, 3>, 4> v{};
    bool operator==(const WPlaneQuad&) const = default;
};

struct SubRecord {
    std::array<std::uint8_t, kNameLen> name{};
    ByteBuffer data;
    /// The name up to the first NUL.
    [[nodiscard]] std::string name_str() const;
    bool operator==(const SubRecord&) const = default;
};

struct ObjectPos {
    std::vector<SubRecord> records;

    /// Splits `record` into its sub-records; an error when a header or a sub-record's data runs
    /// past the end, or when a CONPO2 size is not a multiple of 3.
    static Result<ObjectPos, std::string> parse(Bytes record);
    /// The record bytes, equal to the parsed input.
    [[nodiscard]] ByteBuffer to_bytes() const;
    /// The arrows of the CONPO2 sub-record, in file order; empty without one. With more than one
    /// (no type has two) the last wins, as the loader re-reads +0x22c for each. The old two-byte
    /// CONPOS form is not decoded (its loader drops y and never writes the
    /// side); it stays in `records`.
    [[nodiscard]] std::vector<Arrow> conpo2() const;
    /// The walk-plane quads of the WPLANE sub-record, in file order; empty without one.
    [[nodiscard]] std::vector<WPlaneQuad> wplanes() const;
};

/// Evaluates `WPLANE` walk-plane height offset (world units, 0.04 = 1 HEIGHT unit) at rotated
/// building-local coordinates `(local_x, local_z)` using unrotated footprint `(w0, h0)` and
/// `rot` (0..3), matching AnnoGameAddOn `tAnlage::slot[39]`. Returns nullopt when
/// `(local_x, local_z)` falls outside every quad.
[[nodiscard]] std::optional<float> eval_wplane(std::span<const WPlaneQuad> quads, std::uint8_t w0,
                                               std::uint8_t h0, std::uint8_t rot, float local_x,
                                               float local_z);

} // namespace anno::formats::objectpos
