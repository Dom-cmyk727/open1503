// The burnt look of a building: painted from its picture and the depths in it.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <set>
#include <vector>

#include <doctest/doctest.h>

#include <anno/app/burning_building.hpp>
#include <anno/render/depth.hpp>

using namespace anno;

namespace {

/// A box with a pitched roof on a lawn of 2 x 2 tiles, set down point by point the way the game's
/// pictures show buildings.
app::BuildingView toy_house() {
    app::BuildingView view;
    view.width = view.depth = 2;
    view.x = 11.0f;
    view.y = 13.0f;
    view.z = 20.0f;
    for (std::size_t g = 0; g < render::kGroups; ++g) {
        const float half_w = static_cast<float>(render::kTile[g].w) * 0.5f;
        const float half_h = static_cast<float>(render::kTile[g].h) * 0.5f;
        const float lift = 2.059f * half_w / 42.0f; // pixels per HEIGHT unit
        app::BuildingPicture& pic = view.pictures[g];
        pic.left = -2 * static_cast<int>(half_w);
        pic.top = -static_cast<int>(50.0f * lift);
        pic.width = -2 * pic.left;
        pic.height = static_cast<int>(2.0f * half_h) - pic.top;
        pic.nearer.resize(static_cast<std::size_t>(pic.width * pic.height));
        pic.rgba.resize(pic.nearer.size() * 4);
        const auto put = [&](float x, float y, float height, std::uint8_t red, std::uint8_t green) {
            const int px = static_cast<int>(std::floor((y - x) * half_w)) - pic.left;
            const int py = static_cast<int>(std::floor((x + y) * half_h - height * lift)) - pic.top;
            if (px < 0 || py < 0 || px >= pic.width || py >= pic.height) {
                return;
            }
            const float nearer = (x + y) * static_cast<float>(render::depth::kPerTileSum) +
                                 height * static_cast<float>(render::depth::kPerHeight);
            const auto i = static_cast<std::size_t>(py * pic.width + px);
            if (pic.rgba[i * 4 + 3] == 0 || nearer > pic.nearer[i]) {
                pic.nearer[i] = nearer;
                pic.rgba[i * 4] = red;
                pic.rgba[i * 4 + 1] = green;
                pic.rgba[i * 4 + 2] = 50;
                pic.rgba[i * 4 + 3] = 255;
            }
        };
        for (int a = -250; a <= 250; ++a) {
            for (int b = -250; b <= 250; ++b) {
                const float x = static_cast<float>(a) / 250.0f, y = static_cast<float>(b) / 250.0f;
                const float roof = 22.0f + 20.0f * (1.0f - std::abs(x));
                put(x, y, 0.0f, 60, 120);
                put(0.7f * x, 0.7f * y, roof, 150, 60);
                put(0.7f, 0.7f * y, 11.0f + 11.0f * x, 170, 160);
                put(0.7f * x, 0.7f, roof * (0.5f + 0.5f * y), 170, 160);
            }
        }
    }
    return view;
}

/// Calls `each(pixel of the building's picture, pixel of the frame)` for what the frame covers.
template <class Each>
void covered(const app::BuildingView& view, std::size_t group, const render::UnitFrame& f,
             Each&& each) {
    const app::BuildingPicture& pic = view.pictures[group];
    for (int i = 0; i < f.image->width * f.image->height; ++i) {
        const std::uint8_t* now = &f.image->pixels[static_cast<std::size_t>(i) * 4];
        if (now[3] == 0) {
            continue;
        }
        const int x = i % f.image->width - f.frame.anchor_x - pic.left;
        const int y = i / f.image->width - f.frame.anchor_y - pic.top;
        REQUIRE((x >= 0 && y >= 0 && x < pic.width && y < pic.height));
        each(static_cast<std::size_t>(y * pic.width + x), now);
    }
}

} // namespace

TEST_CASE("burn_building: burns holes into the roof of a building's own picture") {
    app::BuildingView view = toy_house();
    for (std::size_t g = 0; g < render::kGroups; ++g) { // bright spots on the house
        for (std::size_t i = 0; i < view.pictures[g].nearer.size(); i += 5) {
            view.pictures[g].rgba[i * 4 + 1] = 190;
            view.pictures[g].rgba[i * 4 + 2] = 250;
        }
    }
    app::BurntBuilding before = app::burn_building(view, 7u, 0, 500u);
    for (std::size_t g = 0; g < render::kGroups; ++g) { // it starts from the house as it is
        CHECK_FALSE(before.skin[1].frames[g]);
    }
    std::size_t burnt_before = 0;
    for (const int step : {1, 2, 5, 11, 17, 24, 30, 31, app::kBurnSteps}) {
        CAPTURE(step);
        const app::BurntBuilding burnt = app::burn_building(view, 7u, step, 500u);
        REQUIRE(burnt.seats.size() == before.seats.size());
        REQUIRE_FALSE(burnt.seats.empty());
        for (std::size_t i = 0; i < burnt.seats.size(); ++i) { // the same fires, only larger
            const app::FireSeat &now = burnt.seats[i], &was = before.seats[i];
            CHECK(now.x == was.x);
            CHECK(now.y == was.y);
            CHECK(now.z == view.z);
            CHECK(now.foot == was.foot);
            CHECK(now.size >= was.size);
        }
        before = burnt;

        std::set<std::uint32_t> numbers;
        const auto check_number = [&](const render::UnitSprite& sprite) {
            for (const auto& f : sprite.frames) {
                if (f) {
                    CHECK(f->id.figure == app::kBurntBuildingFigId);
                    CHECK(f->id.index == sprite.frames[0]->id.index);
                }
            }
            CHECK(numbers.insert(sprite.frames[0]->id.index).second);
        };
        for (std::size_t light = 0; light < app::kFireLights; ++light) {
            CAPTURE(light);
            const render::UnitSprite& skin = burnt.skin[light];
            CHECK(skin.on_building);
            REQUIRE(skin.frames.size() == render::kGroups);
            for (std::size_t g = 0; g < render::kGroups; ++g) {
                REQUIRE(skin.frames[g]);
                const render::Rgba& image = *skin.frames[g]->image;
                REQUIRE(image.z.size() * 4 == image.pixels.size());
                const app::BuildingPicture& pic = view.pictures[g];
                std::size_t changed = 0, glowing = 0;
                covered(view, g, *skin.frames[g], [&](std::size_t i, const std::uint8_t* now) {
                    REQUIRE(pic.rgba[i * 4 + 3] != 0);
                    ++changed;
                    glowing += now[0] > 200u ? 1u : 0u;
                    if (light == 0) { // the fire is out: only soot and ash
                        CHECK(now[0] <= pic.rgba[i * 4]);
                    }
                });
                if (step >= app::kBurnSteps - 1) { // it stands in for the building that falls
                    CHECK(changed ==
                          static_cast<std::size_t>(std::count_if(
                              pic.nearer.begin(), pic.nearer.end(), [&](const float& d) {
                                  return pic.rgba[static_cast<std::size_t>(&d - pic.nearer.data()) *
                                                      4 +
                                                  3] != 0;
                              })));
                    continue;
                }
                if (light == 0 || step >= 5) {
                    CHECK((glowing > 0) == (light > 0));
                }
                if (light == 0 && g == 0) {
                    CHECK(changed >= burnt_before); // the fire of one building only grows
                    burnt_before = changed;
                }
            }
            check_number(skin);
        }
        for (const app::FireSeat& seat : burnt.seats) {
            for (std::size_t g = 0; seat.size > 0.0f && g < render::kGroups; ++g) {
                // The flames stand on a burnt pixel of the building.
                render::UnitSprite at;
                at.x = seat.x;
                at.y = seat.y;
                at.z = view.z;
                const auto root = at.anchor(g, view.lift), centre = view.centre(g);
                const app::BuildingPicture& pic = view.pictures[g];
                const int x = root.first - seat.foot[g].first - centre.first - pic.left;
                const int y = root.second - seat.foot[g].second - centre.second - pic.top;
                const auto foot = static_cast<std::size_t>(y * pic.width + x);
                bool found = false;
                covered(view, g, *burnt.skin[0].frames[g],
                        [&](std::size_t i, const std::uint8_t*) { found = found || i == foot; });
                CHECK(found);
            }
            for (const render::UnitSprite& front : seat.front) {
                if (front.frames.empty() || !front.frames[0]) {
                    continue;
                }
                CHECK_FALSE(front.on_building);
                CHECK(front.frames[0]->image->z.empty());
                check_number(front);
            }
        }
        CHECK(*numbers.begin() >= 500u);
        CHECK(*numbers.rbegin() < 500u + app::kBurntPictureIds);
    }
}

TEST_CASE("burn_building: without a picture the flames stand in the middle of the plot") {
    app::BuildingView view;
    view.x = 4.0f;
    view.y = 6.0f;
    const app::BurntBuilding burnt = app::burn_building(view, 7u, app::kBurnSteps, 0u);
    CHECK(burnt.skin[1].frames.empty());
    REQUIRE(burnt.seats.size() == 1u);
    CHECK(burnt.seats[0].x == 4.0f);
    CHECK(burnt.seats[0].y == 6.0f);
    CHECK(burnt.seats[0].size == 1.0f);
}
