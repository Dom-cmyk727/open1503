// UI-MINIMAP-1 step B2: what the minimap (and, since UI-STATUS-1 B, the status bar) reads of the
// world, as values the sim thread publishes with each PlaySnapshot (play.hpp): every island's tile
// owners and its cities (owner, the players that know the city), and the figures the minimap marks.
// Plain integers, no sim types: the window never sees a World. The minimap's own rules (whose
// cities it colours, in which colour, which figures it marks) are in minimap.hpp and
// section 2.9.
#pragma once

#include <cstdint>
#include <memory>
#include <vector>

namespace anno::app {

/// One city as the minimap's owner rule reads it (AnnoWelt city: number [city+4], owner
/// [city+0x20], the players that know it +0x61c; sim::City number, owner, player_mask).
struct TerritoryCity {
    std::uint32_t number = 0;
    std::uint32_t owner = 0;
    /// The players that know this city (sim::City::player_mask), ascending.
    std::vector<std::uint32_t> known_by;
    friend bool operator==(const TerritoryCity&, const TerritoryCity&) = default;
};

/// One island: its tile rectangle in world tiles and, row-major, each tile's owner value
/// (sim::TileLayer::owner: a city number, or TerritoryView::neutral_owner).
struct TerritoryIsland {
    /// UI-STATUS-1 B: the island's slot in the world's island table (sim::Island::index).
    std::uint32_t index = 0;
    std::int32_t x0 = 0, y0 = 0;
    std::uint32_t w = 0, h = 0;
    std::vector<std::uint32_t> owner;
    std::vector<TerritoryCity> cities;
    /// UI-STATUS-1 B (the status bar's fertility row): the climate, island
    /// property 7 (sim::Island::climate, AnnoWelt +0xc0).
    std::uint32_t climate = 0;
    /// The players that have discovered the island, ascending: the original's island word +0xa6
    /// (property 0xe, the status bar's exploration flag). That word always
    /// holds the owners of the island's cities (registration ORs the owner's bit, AnnoWelt
    /// ), so this is sim::Island::players_present joined with the cities' owners - the
    /// derivation (a fixed map's developer start fills only the
    /// city, not the word).
    std::vector<std::uint32_t> discovered_by;
    /// Island crop fertilities (sim::Island::crops / ANBAU goods ids 0x38..0x43).
    std::vector<std::uint32_t> crops;
    /// Row-major, per tile: 1 when the island's height at the tile's vertex (x, y) is above 0 (the
    /// status bar's land test, island slot +0x98 = > 0.0; the vertex height
    /// byte times 0.04), else 0. Null when the island has no height column (sim::VertexGrid not
    /// Ok): every tile of its rectangle then counts as land. Shared and reused between
    /// publications while the terrain is the same (the terrain is immutable), so the comparison
    /// below is a pointer test in the common case and a content test otherwise. The original's
    /// second land test (island slot +0x64, an object raised above the heights) is not
    /// modelled.
    std::shared_ptr<const std::vector<std::uint8_t>> land;
    /// sim::Terrain::digest, 0 without terrain: whether `land` can be reused.
    std::uint64_t terrain_digest = 0;
    /// Content equality (`land` by its tiles, not by its pointer).
    friend bool operator==(const TerritoryIsland& a, const TerritoryIsland& b) {
        const bool land_same =
            a.land == b.land || (a.land != nullptr && b.land != nullptr && *a.land == *b.land);
        return land_same && a.index == b.index && a.x0 == b.x0 && a.y0 == b.y0 && a.w == b.w &&
               a.h == b.h && a.owner == b.owner && a.cities == b.cities && a.climate == b.climate &&
               a.discovered_by == b.discovered_by && a.crops == b.crops &&
               a.terrain_digest == b.terrain_digest;
    }
};

/// Every island's owners. `version` counts the publications whose content differed from the one
/// before (the reader rebuilds its picture only when it changes, as the original's frame rebuilds
/// its texture only when the world image's counter changed);
/// it is not part of the content compared.
struct TerritoryView {
    std::uint64_t version = 0;
    /// The tile owner value of "no city" (sim::SimConfig::neutral_owner; the original's nibble
    /// 0xf).
    std::uint32_t neutral_owner = 0;
    std::vector<TerritoryIsland> islands;
    /// UI-STATUS-1 B: per climate the raw-material kinds it takes, `1 << kind`
    /// (sim::SimConfig::links.raw_climate_mask,; AnnoFrame's status bar holds
    /// the same values in its jump table).
    std::vector<std::uint32_t> climate_mask;
    [[nodiscard]] bool same_content(const TerritoryView& o) const {
        return neutral_owner == o.neutral_owner && islands == o.islands &&
               climate_mask == o.climate_mask;
    }
};

/// A figure the minimap may mark: its owner, its position in world tiles and the owner's figure
/// list the original keeps it in (player +0x26c + 8 * list: 0 = SOLDAT, 1 = SCHIFF, registered by
/// the SPIELER reader through player slot +0x8c at (list 0) and
/// (list 1)). `flags` is the original's figure flag word (figure slot +0x8c(0)); the rebuild's
/// figures do not carry it (0).
struct MapFigure {
    std::uint32_t owner = 0;
    double x = 0.0, y = 0.0;
    std::uint32_t list = 0;
    std::uint32_t flags = 0;
    friend bool operator==(const MapFigure&, const MapFigure&) = default;
};

} // namespace anno::app
