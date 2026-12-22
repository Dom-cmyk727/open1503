// UI-RANGE-1 B1: which tiles the original darkens to show a city's range (
// 12). While a Kontor or market is selected, or a market or a road is armed, every island tile
// whose owner is not that city is drawn at about 5/8 brightness, the sea tiles inside an island's
// rectangle included; the open sea never (GOG capture and HE frames, ui.md 12.1-12.2). This module
// only decides the lit city and the dark tiles; drawing them is the render side's (UI-RANGE-1 B2).
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include <anno/app/territory_view.hpp>
#include <anno/render/frame.hpp>
#include <anno/sim/ids.hpp>
#include <anno/sim/transport.hpp>
#include <anno/sim/world.hpp>

namespace anno::app {

/// What starts the darkening, as data (the original's values as defaults). PRODTYPE 33-35 is the
/// group City::Place claims a territory disc for (HAUPT, MARKT, KONTOR; BUILDINGSOBJECTS.md part D
/// P2). Seen in GOG: the selected Kontor, the armed market, the armed dirt road (ui.md 12.2).
/// Whether every armed building darkens is open (OQ-797): until then only the evidenced cases are
/// listed.
struct RangeTriggers {
    std::vector<std::uint32_t> selected_prodtypes = {33, 34, 35};
    std::vector<std::uint32_t> armed_prodtypes = {33, 34, 35};
    bool armed_road = true;
};

/// The UI state the decision reads: the selected building (its PRODTYPE and a tile of it), the
/// armed tool (its PRODTYPE, or a land road) and the tile under the pointer.
struct RangeInput {
    std::optional<std::uint32_t> selected_prodtype;
    std::optional<sim::TileXY> selected_tile;
    std::optional<std::uint32_t> armed_prodtype;
    bool armed_road = false;
    std::optional<sim::TileXY> pointer_tile;
};

/// The lit city: an island (TerritoryIsland::index) and a tile owner value on it.
struct RangeCity {
    std::uint32_t island = 0;
    std::uint32_t owner = 0;
    friend bool operator==(const RangeCity&, const RangeCity&) = default;
};

/// The owner of world tile `t` and the island it lies on; nullopt off every island rectangle.
[[nodiscard]] std::optional<RangeCity> range_owner_at(const TerritoryView& view, sim::TileXY t);

/// The city whose range is shown, or nullopt (nothing darkens). An armed tool wins over a
/// selection (arming a tool is what the player does next; L). The city is the owner of the
/// selected building's tile, or of the tile under the pointer for an armed tool; a neutral tile
/// gives nullopt (L, OQ-797).
[[nodiscard]] std::optional<RangeCity> range_city(const RangeInput& in, const RangeTriggers& trig,
                                                  const TerritoryView& view);

/// Whether tile `i` (row-major) of `view.islands[island_slot]` is drawn dark while `city` is lit:
/// every tile of another island, and every tile of the lit island not owned by the city.
[[nodiscard]] bool range_dark(const TerritoryView& view, std::size_t island_slot, std::size_t i,
                              const RangeCity& city);

/// The number of dark tiles over all islands (the dev fact ui.range_dark_tiles).
[[nodiscard]] std::size_t range_dark_count(const TerritoryView& view, const RangeCity& city);

/// True when any tile of footprint `[bx, bx+fw) x [by, by+fh)` lies inside `area`.
[[nodiscard]] bool building_in_search_area(const sim::SearchArea& area, std::int32_t bx,
                                           std::int32_t by, std::uint32_t fw, std::uint32_t fh);

/// Copies a view-space `sim::SearchArea` into `spec`'s disc fields (radius clamped to 64).
void fill_range_disc(render::RangeOverlaySpec& spec, const sim::SearchArea& view_area);

/// Builds a `out_w x out_h` view-space R8 tile ownership map (`1` = owned buildable tile, `0` =
/// dark). Set `include_water = true` only for coastal/harbor placement or selected Kontor/Market;
/// land-only tools pass `false` so bay/ocean tiles are not lit in jagged pale-blue diamonds.
[[nodiscard]] std::vector<std::uint8_t>
build_territory_tile_map(const TerritoryView& tv, const sim::World* world,
                         std::uint32_t local_player, int world_w, int world_h,
                         std::uint8_t cam_rot, std::uint32_t& out_w, std::uint32_t& out_h,
                         bool include_water = true);

/// Returns true when `candidate` is actually served/affected by `selected`'s influence range
/// (e.g. Tavern/Chapel/School/Doctor/MarketStand -> Houses only; Workshop -> Markets & input
/// suppliers; Stonemason -> Quarries; FireBrigade/Courthouse/Market -> all own buildings;
/// Farms/Hunters/Mines -> tile/deposit targets only, no unrelated neighboring buildings).
[[nodiscard]] bool building_affected_by_range(const sim::BuildingType& selected,
                                              const sim::BuildingType& candidate);

/// Collects own affected buildings overlapping `world_area` for uniform highlighting (`InRange`),
/// plus optional southern/outer-rim out-of-range buildings (`OutOfRangeRim`) whose protruding
/// roofs should be dimmed cleanly on FocusDisc overlays.
[[nodiscard]] std::vector<render::HighlightedBuilding>
collect_range_buildings(const sim::World& world, sim::PlayerId viewer,
                        const sim::SearchArea& world_area, int world_w, int world_h,
                        std::uint8_t cam_rot, bool include_out_of_range_rim,
                        sim::BuildingId selected_id = {},
                        const sim::BuildingType* selected_bt = nullptr);

} // namespace anno::app
