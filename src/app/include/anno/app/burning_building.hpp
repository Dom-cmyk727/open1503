// A building on fire, painted into its own picture. The original's building pictures keep a depth
// byte for every pixel, so the house behind the flat picture can be rebuilt: each pixel gets its
// place in the world and the direction its surface faces. The fire burns a hole into that house,
// not into the picture: through the roof one sees coals and joists, rafters still stand, soot
// climbs the slope, the window panes glow and the walls catch the light. The flames then stand
// inside the hole, behind whatever part of the building is in front of them.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include <anno/render/iso.hpp>
#include <anno/render/scene.hpp>
#include <anno/sim/world.hpp>

namespace anno::app {

/// The figure of the pictures burn_building makes.
inline constexpr std::uint32_t kBurntBuildingFigId = 0xFFF4u;
/// The light of the fire: none, burnt out and cold; weak; strong.
inline constexpr std::size_t kFireLights = 3;
/// How far a fire has eaten into the building: 0 is an untouched one, this one about to fall. The
/// pictures are so close together that two neighbours shown as one look like anything in between.
inline constexpr int kBurnSteps = 32;
/// burn_building numbers its pictures from `first_id` on and never uses more than this.
inline constexpr std::uint32_t kBurntPictureIds = 32;

/// The building at one zoom step, without shadows and moving parts.
struct BuildingPicture {
    int width = 0, height = 0;
    int left = 0, top = 0; ///< the first pixel, counted from that of BuildingView::centre
    std::vector<std::uint8_t> rgba;
    std::vector<float> nearer; ///< depth of each pixel towards the viewer, 0 at the centre
};

/// One building as the view shows it.
struct BuildingView {
    std::array<BuildingPicture, render::kGroups> pictures;
    int width = 1, depth = 1;  ///< footprint in tiles, as turned in the view
    float x = 0, y = 0, z = 0; ///< the footprint's centre in view tiles and its ground height
    render::Lift lift = render::kHeightLift;

    /// The scene pixel of the footprint's centre on the ground.
    [[nodiscard]] std::pair<int, int> centre(std::size_t group) const;
};

/// `b` as `scene`, the view turned by `cam_rot`, shows it; empty pictures without a scene. Nothing
/// when the scene does not reach the building.
[[nodiscard]] std::optional<BuildingView> view_building(const sim::Building& b,
                                                        const sim::World& world,
                                                        const render::Scene* scene,
                                                        std::uint8_t cam_rot);

/// A hole the flames come out of.
struct FireSeat {
    float x = 0, y = 0, z = 0; ///< where the flames stand for hiding them behind buildings
    float size = 0;            ///< of the flames it has room for; 0: it has not opened yet
    /// Per zoom step: added to the anchor of a flame picture, this puts its foot into the hole.
    std::array<std::pair<int, int>, render::kGroups> foot{};
    std::array<render::UnitSprite, kFireLights> front; ///< drawn over the flames ([0] is unused)
};

struct BurntBuilding {
    std::array<render::UnitSprite, kFireLights> skin; ///< lies on the building's own picture
    std::vector<FireSeat> seats;                      ///< the same ones in every step
};

/// The look of `view` after `step` (0 .. kBurnSteps). `seed` decides where and how it burns, so the
/// fire of one building only grows from step to step. The skins of the last two steps are the whole
/// building: they can stand in for it while it falls. Without a picture there is no skin and the
/// flames stand in the middle of the plot.
[[nodiscard]] BurntBuilding burn_building(const BuildingView& view, std::uint32_t seed, int step,
                                          std::uint32_t first_id);

} // namespace anno::app
