// The status icons over production buildings (UI-HARVEST-ICON-1 stage B): the
// spinning "Zzz", "raw material missing" and "storage full" figures the original puts over a
// building, read from the sim's own state and drawn as live units over the scene.
//
// Faithful parts: the figure per status code (AnnoWelt.dll table
// : 1555, 1570, 1572, 1571), one icon at a time for the lowest set bit among 0-3 (Zzz
// first), the footprint centre, icons only while the owner's Volk is 1 (the gate), Zzz
// exactly while every line is switched off (switch helper; two-line buildings pass the
// combined state).
//
// Adaptations, labelled:
// - OQ-721: the icon's anchor stands on the top of the building's own picture (the original lifts
//   it by a type float +0x8 and the building's byte +0x0f, not yet read).
// - OQ-722: frame = (ms / 40) mod 16 on the window's animation clock, never restarted (the
//   original's divisor ANIM_ms / 2 with the tick read as a millisecond; whether a re-created icon
//   restarts its turn is open).
// - OQ-723, RESOLVED by the owner 2026-11-17 ("Own only"): the local player's buildings only, no
//   rules option (the original's draw path was not read for a viewer filter).
//
// KNOWN DIVERGENCE: the original rewrites a due "raw material
// missing" (non-crop, non-animal input) or "storage full" (any input) to code 3 and shows the
// "no road" figure 1571 when return 0. The sim does not model code 3, so
// the rebuild shows icon 1 or 2 there. Figure 1571 is loaded and mapped for when it does.
//
// No sim state is written: collect_status_icons is a read-only pass over the World on the sim
// thread (the snapshot's), the layer and the placement are window-side.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <anno/formats/result.hpp>
#include <anno/render/iso.hpp>
#include <anno/render/scene.hpp>
#include <anno/sim/building.hpp>
#include <anno/sim/world.hpp>

namespace anno::app {

/// The status code an icon stands for (the original's +0x0d bit index).
enum class StatusIcon : std::uint8_t {
    Off = 0,          ///< "Zzz": production switched off (figure 1555)
    MissingInput = 1, ///< KeinRohstoff (1570)
    StorageFull = 2,  ///< KeinLager (1572)
    NoRoad = 3,       ///< KeineStrasse (1571); the sim never reports it yet (OQ-720)
};

/// The FigurenHeader.dat entry of each status code (read by
/// ). Data of the original; a mod may replace the figures, not the codes.
inline constexpr std::array<std::uint16_t, 4> kStatusIconFigures = {1555, 1570, 1572, 1571};

/// The original's frame period divisor: ANIM_ms / 2 with ANIM_ms = 80 for all four figures (P:
/// FigurenHeader.dat ANIM; divisor D: "Drawing"). The unit is OQ-722.
inline constexpr std::uint64_t kStatusIconFrameMs = 40;

/// Read-only live local-storage summary for an Enhanced Hunting Lodge (exact fixed-point comparison
/// before rounding), shared across roof status icons, building inspector, and empire statistics.
struct HunterStorageStatus {
    bool food_on = false;
    bool hides_on = false;
    bool food_full = false;
    bool hides_full = false;
    bool has_lodge_state = false;

    [[nodiscard]] bool any_enabled() const { return food_on || hides_on; }
    [[nodiscard]] bool all_enabled_full() const {
        return any_enabled() && (!food_on || food_full) && (!hides_on || hides_full);
    }
};

[[nodiscard]] HunterStorageStatus hunter_storage_status_of(const sim::HuntProducts& mode,
                                                           const sim::HunterLodgeState* hl,
                                                           const sim::BuildingType* bt);

[[nodiscard]] HunterStorageStatus hunter_storage_status(const sim::World& world,
                                                        sim::BuildingId id,
                                                        const sim::BuildingType* bt);

/// Read-only live diagnostic for a Farm / Forester / Plantation / Fisher / FurTrapper shared
/// across the building inspector and roof status icons so reopening the panel or polling between
/// worker trips never flips between contradictory warnings (U-22).
enum class FarmDiagKind : std::uint8_t {
    Active = 0,
    Paused,
    Suspended,
    StorageFull,
    Harvesting,
    Growing,
    Reserved,
    Inaccessible,
    MissingResource,
};

struct FarmLiveDiagnostic {
    FarmDiagKind kind = FarmDiagKind::Active;
    std::uint32_t mature_unclaimed = 0;
    std::uint32_t mature_claimed = 0;
    std::uint32_t growing_count = 0;
    std::optional<StatusIcon> overhead_icon;
    std::string status_badge;
};

[[nodiscard]] FarmLiveDiagnostic diagnose_farm_live(const sim::World& world,
                                                    const sim::Island* island,
                                                    const sim::Building& b,
                                                    const sim::BuildingType& bt,
                                                    const sim::Farm& fm, bool icons_allowed);

/// The icon a building shows, or nullopt: the lowest of {Zzz, icon bit 1, icon bit 2, icon bit
/// 3} that holds, all only when `icons_allowed` (the owner's Volk is 1).
/// Zzz holds when the payload has switches and every one is off; the sim's own icon bit 0 is not
/// read (the sim never sets it). Inert, houses, markets, inns and quarries have no icon.
[[nodiscard]] std::optional<StatusIcon> status_icon_of(const sim::Payload& payload,
                                                       bool icons_allowed);

/// One building with an icon, as the snapshot carries it: its id, type, north-west tile (world
/// tiles), footprint at its rotation, rotation, the height byte the scene draws it at
/// (Building::byte0f, SceneBuilding::height) and the icon.
struct StatusIconView {
    sim::BuildingId id;
    std::uint32_t type = 0;
    std::int32_t x = 0, y = 0;
    std::uint32_t w = 1, h = 1;
    std::uint8_t rotation = 0;
    std::uint8_t height = 0;
    StatusIcon icon = StatusIcon::Off;
    friend bool operator==(const StatusIconView&, const StatusIconView&) = default;
};

/// Returns true iff `bt` actually uses Layer-3 Market/Kontor Cart roads in History Edition
/// (producers with cart-collectible output or Market/Kontor cart hubs; NEVER public buildings,
/// houses, quarries, shipyards, military structures, monuments, or ornamentals).
[[nodiscard]] bool building_uses_market_cart_road(const sim::BuildingType& bt);

/// Returns true iff any usable door tile of `b` (or any orthogonal perimeter tile when
/// `any_side_road_access` is true) touches a cart-reachable tile in `reach`.
[[nodiscard]] bool building_connected_to_road(const sim::Island& island,
                                              const std::vector<std::uint8_t>& reach,
                                              const sim::Building& b, const sim::BuildingType& bt,
                                              bool any_side_road_access = false);

/// Returns true iff any usable door tile of `b` (or any orthogonal perimeter tile when
/// `any_side_road_access` is true) physically touches a Layer-3 road/ramp/bridge/pier tile
/// (ignoring Market cart distance), separating "No Road" from "Outside Market Range".
[[nodiscard]] bool building_door_has_any_road(const sim::Island& island,
                                              const sim::TypeRegistry& types,
                                              const sim::Building& b, const sim::BuildingType& bt,
                                              bool any_side_road_access = false);

/// Returns per-tile cart-reachable road mask for `city`: `1` iff connected via Layer-3 passable
/// road/bridge/pier/ramp/plaza/gate tiles (including optional planned `extra_roads`) to an owned
/// Market/Kontor AND within that Market/Kontor's real bounded cart `search_area` (Review #11).
[[nodiscard]] std::vector<std::uint8_t>
build_city_cart_road_reach(const sim::Island& island, const sim::City& city,
                           const sim::TypeRegistry& types, bool& has_market,
                           std::span<const sim::TileXY> extra_roads = {});

/// The icons of every building in the cities `viewer` owns (OQ-723, the owner's "Own only"), in
/// (island, city, list, slot) order. Read-only; O(the viewer's buildings). When
/// `detect_missing_road` is true, active own production buildings with entrances that have no road
/// path to an own Market/Kontor receive StatusIcon::NoRoad (figure 1571).
[[nodiscard]] std::vector<StatusIconView> collect_status_icons(const sim::World& world,
                                                               sim::PlayerId viewer,
                                                               bool detect_missing_road = false);

/// An icon placed in a scene: the footprint centre (world tiles, what UnitSprite::anchor projects)
/// and, per built zoom group, how many scene pixels the icon's anchor stands above the point a
/// unit without z is anchored at (the sea level): up to the top of the building's own picture
/// there (OQ-721 default), or to the ground at its height byte when the scene has no picture of
/// the type.
struct PlacedStatusIcon {
    float x = 0, y = 0;
    StatusIcon icon = StatusIcon::Off;
    std::array<int, render::kGroups> raise{};
};

/// Places `icons` in `scene`. Icons whose tile no island of the scene holds are left out.
[[nodiscard]] std::vector<PlacedStatusIcon>
place_status_icons(std::span<const StatusIconView> icons, const render::Scene& scene);

/// The frame of a 16-frame turn at `time_ms` (OQ-722 default): (time_ms / 40) mod frames.
[[nodiscard]] std::size_t status_icon_frame(std::uint64_t time_ms, std::size_t frames);

/// The four figures' frames, per animation frame and zoom group, decoded once at load and
/// immutable afterwards (shared by the window thread and the tests without a lock).
class StatusIconLayer {
  public:
    /// Reads the figures of kStatusIconFigures from `game_dir`. An error when one is missing.
    [[nodiscard]] static formats::Result<std::shared_ptr<const StatusIconLayer>, std::string>
    load(const std::filesystem::path& game_dir);

    /// A layer from sprites the caller made (tests): per icon code, one UnitSprite per animation
    /// frame (frames per zoom group; x, y are overwritten).
    [[nodiscard]] static std::shared_ptr<const StatusIconLayer>
    from_prepared(std::map<StatusIcon, std::vector<render::UnitSprite>> sets);

    /// The units of `placed` at `time_ms`: each icon's current frame at its footprint centre, its
    /// anchor raised by PlacedStatusIcon::raise. Icons whose code the layer lacks are skipped.
    /// `scale`: how many times their size they are drawn (GPU only), standing on the same point.
    [[nodiscard]] std::vector<render::UnitSprite> units(std::span<const PlacedStatusIcon> placed,
                                                        std::uint64_t time_ms,
                                                        float scale = 1.0F) const;

    /// The tallest frame of all figures at zoom group 0, in scene pixels (0 without any). They are
    /// about equally tall, but from 20 to 58 pixels wide.
    [[nodiscard]] int height() const { return height_; }

    [[nodiscard]] std::size_t sets() const { return sets_.size(); }

  private:
    std::map<StatusIcon, std::vector<render::UnitSprite>> sets_;
    int height_ = 0;
};

/// The scale for icons `height` pixels high at zoom group 0 to be at least `min_px` high on a screen
/// whose tiles are `tile_px` wide (`tile0_px` at group 0). Between 1 and 2: from far away the icons
/// of a dense town would otherwise cover it.
[[nodiscard]] float status_icon_scale(int height, double tile_px, double tile0_px, float min_px);

} // namespace anno::app
