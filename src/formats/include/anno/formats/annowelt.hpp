// Walk tables in AnnoWelt.dll. Spec: docs/formats/annowelt-walk-tables.md;
// reference: tools/annowelt_tables.py dump.
//
// The original's table bytes are never stored in source or fixtures. This
// reader maps RVAs through the PE section table and copies the three tables
// field by field. Only the GOG 2.0.0.5 (TimeDateStamp, SizeOfImage) pair is
// accepted; a modded DLL can be accepted later behind an explicit option
// that also names the RVAs and sizes (PLAN §0.1).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include <anno/formats/bytes.hpp>
#include <anno/formats/result.hpp>

namespace anno::formats::annowelt {

/// Original mapper length (512 × u16 at RVA 0xc1af8).
inline constexpr std::size_t kMapperCount = 512;
/// Original walking-layer count (L = 0..4).
inline constexpr std::size_t kLayerCount = 5;
/// Bytes per layer block (0x1c00).
inline constexpr std::size_t kLayerSize = 0x1c00;
/// Admission table length at the start of a layer block.
inline constexpr std::size_t kAdmissionCount = 0x400;
/// Cost-row stride (byte 0x400 + 8·code + j).
inline constexpr std::size_t kCostStride = 8;
/// Goal-order rows (5 arrivals).
inline constexpr std::size_t kGoalOrderRows = 5;
/// Original goal-order row width (nine 4-byte entries). A later option can
/// store variable-length rows (PLAN §0.1).
inline constexpr std::size_t kGoalOrderWidth = 9;

inline constexpr std::uint32_t kRvaMapper = 0xc1af8;
inline constexpr std::uint32_t kRvaLayers = 0xd1140;
inline constexpr std::uint32_t kRvaGoalOrder = 0xc1160;

/// GOG 2.0.0.5 AnnoWelt.dll (PE32 x86) COFF TimeDateStamp and SizeOfImage.
inline constexpr std::uint32_t kGogTimeDateStamp = 0x44c0c353;
inline constexpr std::uint32_t kGogSizeOfImage = 0x000f1000;

/// Steam History Edition AnnoWelt.dll (PE32+ x64) — byte-identical walk tables.
inline constexpr std::uint32_t kHe64TimeDateStamp = 0x5f2aabb7;
inline constexpr std::uint32_t kHe64SizeOfImage = 0x00147000;
inline constexpr std::uint32_t kHe64RvaMapper = 0x0f54e0;
inline constexpr std::uint32_t kHe64RvaLayers = 0x122040;
inline constexpr std::uint32_t kHe64RvaGoalOrder = 0x0f4750;

/// Steam History Edition AnnoWeltAddOn.dll (PE32 x86) — byte-identical walk tables.
inline constexpr std::uint32_t kHe86TimeDateStamp = 0x5d8e2af0;
inline constexpr std::uint32_t kHe86SizeOfImage = 0x001a4000;
inline constexpr std::uint32_t kHe86RvaMapper = 0x14be50;
inline constexpr std::uint32_t kHe86RvaLayers = 0x181208;
inline constexpr std::uint32_t kHe86RvaGoalOrder = 0x14b808;

enum class WalkTablesError { NotPe, WrongBuild, RvaOutsideSection, ShortFile };

[[nodiscard]] const char* error_message(WalkTablesError e);

struct GoalEntry {
    std::uint16_t mask = 0;
    std::uint8_t col = 0;
    std::uint8_t row = 0;
};

struct WalkTables {
    std::uint32_t time_date_stamp = 0;
    std::uint32_t size_of_image = 0;
    std::vector<std::uint16_t> mapper;
    std::vector<std::vector<std::uint8_t>> layers;
    std::vector<std::array<GoalEntry, kGoalOrderWidth>> goal_order;
};

Result<WalkTables, WalkTablesError> read_walk_tables(Bytes dll);

} // namespace anno::formats::annowelt
