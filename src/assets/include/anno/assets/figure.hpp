// Figure frames (Figuren*.dat) as 8-bit RGBA images, and player colours.
//
// Mapping (spec: docs/formats/figuren.md): a covered pixel of a sprite frame
// with palette index i becomes [R, G, B, 255] from the entry's colour table
// Frame::palette; a covered pixel of a BSH_ALPHA shadow frame becomes
// [0, 0, 0, 255] (a coverage mask); uncovered pixels become [0, 0, 0, 0].
// The 2-bit level of A formats becomes the alpha (kLevelAlpha); the z byte of
// the Z formats (a depth offset) is kept beside the pixels (Rgba::z).
//
// Player colours: "Player colours".
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <anno/assets/texture.hpp>
#include <anno/formats/bytes.hpp>
#include <anno/formats/figuren.hpp>

namespace anno::assets::figure {

using Rgb = std::array<std::uint8_t, 3>;

/// Opacity of the 2-bit level of A formats: 25 %, 50 %, 75 %, opaque
/// (
/// ).
inline constexpr std::array<std::uint8_t, 4> kLevelAlpha = {64, 128, 191, 255};

/// Alpha of a decoded pixel of `format`.
std::uint8_t pixel_alpha(formats::figuren::FrameFormat format, std::uint8_t level);

/// Rgba::z of decoded frame pixels: the z byte per pixel when `format` stores one (2 bytes per
/// pixel), else empty.
std::vector<std::uint8_t> pixels_to_z(const formats::figuren::Pixels& px,
                                      formats::figuren::FrameFormat format);

/// The eight player colours of the original, as RGB (D: AnnoDisplay.dll
/// , eight 0x00RRGGBB words; colour variant 0 there means "no
/// recolouring"). Defaults only: callers pass their own table, so more
/// players or other colours are configuration.
inline constexpr std::array<Rgb, 8> kOriginalPlayerColours = {{
    {0, 187, 255},
    {255, 68, 0},
    {255, 244, 10},
    {0, 255, 176},
    {255, 138, 0},
    {47, 254, 41},
    {248, 57, 255},
    {255, 244, 222},
}};

/// Extended 12-player palette aligned 1:1 with the Endless/MP banner swatches (0-based 0..11).
inline constexpr std::array<Rgb, 12> kExtendedPlayerColours = {{
    {0, 187, 255},   // 0 Sky Blue
    {235, 60, 20},   // 1 Red
    {245, 224, 16},  // 2 Yellow
    {0, 220, 160},   // 3 Teal
    {245, 134, 10},  // 4 Orange
    {48, 220, 44},   // 5 Green
    {178, 86, 232},  // 6 Purple
    {240, 240, 246}, // 7 White
    {220, 36, 118},  // 8 Crimson
    {64, 96, 255},   // 9 Royal Indigo
    {196, 152, 62},  // 10 Bronze Gold
    {255, 128, 172}, // 11 Rose Coral
}};

/// Figure types (BEWOHNTYPE) whose colour tables get player-colour variants:
/// type numbers 97–111, 150 and 53 of the game's type-name table
/// (D: AnnoGame.dll figure colour loader, test at;
/// names at; number 112 has no name). 69 of the 368 figure
/// entries; ships (SHIP, 113) are not among them.
inline constexpr std::array<std::string_view, 17> kPlayerColouredTypes = {
    "ERKUNDER",  "TRAGTIER",    "SCHWERT",  "BOGEN",   "ARMBRUST",  "LANZE",
    "MUSKETIER", "KAVALARIE",   "GEWEHR",   "MEDICUS", "BEDIENUNG", "KANONIER",
    "MOERSER",   "BELAGERTURM", "KATAPULT", "FLAGGE",  "ESEL",
};

/// Whether `entry` is drawn in its owner's colour: its BEWOHNTYPE is one of
/// `types` (default: the original's kPlayerColouredTypes; mods may pass
/// their own list).
bool player_coloured(const formats::figuren::Entry& entry,
                     std::span<const std::string_view> types = kPlayerColouredTypes);

/// A palette colour in the variant for `player` (D: AnnoDisplay.dll
///  and, identical tests). A colour whose green
/// dominates, G² > trunc(1.5 · (R² + B²)), becomes the player colour scaled
/// by its brightness: v = trunc(0.3333·R + 0.3333·G + 0.3333·B) (summed term
/// by term, left to right), w = min(trunc(3 · v), 255), each channel
/// player · w / 255 (integer division). Other colours stay. 0.3333 is the
/// original's f32 constant; the products and sums of 8-bit values with it
/// are exact in double, so this reproduces the original bit for bit.
Rgb recolour(Rgb rgb, Rgb player);

/// Precomputed 256-entry RGB lookup table for `palette` (recoloured for `player` when set):
/// matches calling `recolour(palette.rgb(i), *player)` bit-for-bit without per-pixel float math (C2).
[[nodiscard]] std::array<Rgb, 256> build_palette_lut(const formats::tex::Palette& palette,
                                                     std::optional<Rgb> player);

/// Decodes `frame` of `entry`; `volume` is the concatenated volume data of
/// the frame's zoom group.
Result<Rgba, Error> to_rgba(const formats::figuren::Entry& entry,
                            const formats::figuren::Frame& frame, formats::Bytes volume);

/// Decodes `frame` of `entry` from its pixel data alone (frame.length bytes
/// from frame.offset of the group's volume), with the palette colours in
/// `player`'s variant (recolour); nullopt draws the palette as it is.
Result<Rgba, Error> decode(const formats::figuren::Entry& entry,
                           const formats::figuren::Frame& frame, formats::Bytes data,
                           std::optional<Rgb> player = std::nullopt);

/// The frame's bytes in `volume`, or nullopt if they lie outside it.
std::optional<formats::Bytes> frame_data(const formats::figuren::Frame& frame,
                                         formats::Bytes volume);

/// RGBA of decoded pixels: uncovered [0, 0, 0, 0]; covered without a
/// palette (shadows) [0, 0, 0, 255]; else the palette colour (recoloured
/// for `player`) with pixel_alpha. Shared by figures and buildings.
std::vector<std::uint8_t> pixels_to_rgba(const formats::figuren::Pixels& px,
                                         formats::figuren::FrameFormat format,
                                         const formats::tex::Palette* palette,
                                         std::optional<Rgb> player);

} // namespace anno::assets::figure
