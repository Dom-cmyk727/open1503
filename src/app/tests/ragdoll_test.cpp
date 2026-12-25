// The ragdolls and their blood: a doll is carved out of its 8 pictures, thrown and photographed.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include <doctest/doctest.h>

#include <anno/app/gore.hpp>
#include <anno/app/ragdoll.hpp>

#include "mannequin.hpp"

using namespace anno::app::ragdoll;
using mannequin::compare;

namespace {

constexpr std::array kHits{Hit::Melee, Hit::Ranged, Hit::Cannon};

const Body& carved() {
    static const Body body = [] {
        const anno::app::FrameSides art = mannequin::pictures(0);
        auto made = carve(art.sides[0], art.shadow[0], mannequin::kKind, 0, 0);
        REQUIRE(made.has_value());
        return std::move(*made);
    }();
    return body;
}

V3 way(int sixteenth) {
    const double a = sixteenth * 0.39269908169872414;
    return {std::cos(a), std::sin(a), 0};
}

/// Hills with a wood to the east of the soldier's tile and the sea to the west.
std::shared_ptr<const Ground> coast() {
    return std::make_shared<const Ground>(
        10.5, 10.5, 7,
        [](double x, double y) { return 6 * std::sin(1.3 * x) + 5 * std::cos(1.1 * y); },
        [](int x, int) { return x < 10   ? Land::Closed
                                : x > 10 ? Land::Plants
                                         : Land::Open; });
}

} // namespace

TEST_CASE("carve: a ragdoll starts as the very picture it was made from") {
    for (const std::uint8_t dir16 : std::array<std::uint8_t, 3>{0, 6, 12}) {
        CAPTURE(dir16);
        const std::size_t side = dir16 / 2U;
        const anno::app::FrameSides art = mannequin::pictures(dir16);
        std::optional<Body> first;
        for (std::size_t g = 0; g < anno::render::kGroups; ++g) {
            CAPTURE(g);
            const auto body = carve(art.sides[g], art.shadow[g], mannequin::kKind, g, side,
                                    first ? &*first : nullptr);
            REQUIRE(body.has_value());
            if (!first) {
                first = body;
            }
            CHECK(body->rig.armed);
            const Ragdoll fall = Ragdoll::aim(body->rig, dir16, Hit::Melee, way(3), 1,
                                              std::make_shared<const Ground>());
            const Pose& pose = fall.poses.front();
            const Photo photo = photograph(*body, pose, fall.place(pose), *fall.ground, 0);
            CHECK(compare(photo.body, art.sides[g][side]).exact());
            CHECK(compare(photo.shadow, art.shadow[g]).overlap() > 0.85);
            // The next views show nearly the pictures they would show of him if he stood there.
            for (std::uint8_t rot = 1; rot < 4; ++rot) {
                CAPTURE(rot);
                const Photo turned = photograph(*body, pose, fall.place(pose), *fall.ground, rot);
                CHECK(compare(turned.body, art.sides[g][(side + rot * 2U) % 8]).overlap() > 0.85);
            }
        }
    }
    const Sides none{};
    CHECK_FALSE(carve(none, {}, mannequin::kKind, 0, 0).has_value());
}

TEST_CASE("Ragdoll: a blade throws least and a cannon furthest, always away from the blow") {
    const auto level = std::make_shared<const Ground>();
    for (std::uint32_t seed = 1; seed <= 6; ++seed) {
        CAPTURE(seed);
        const auto dir16 = static_cast<std::uint8_t>(seed * 6 % 16);
        double before = 0.2;
        for (const Hit hit : kHits) {
            CAPTURE(static_cast<int>(hit));
            const V3 blow = way(static_cast<int>(seed * 5));
            const Ragdoll fall = Ragdoll::aim(carved().rig, dir16, hit, blow, seed, level);
            CHECK(fall.thrown() > before);
            before = fall.thrown();
            const Pose& last = fall.poses.back();
            CHECK(last.t < 4.1);
            for (const V3& joint : last.joint) { // he lies on the ground, not in it
                CHECK(joint.z > 0);
                CHECK(joint.z < 0.4 * Rig::kTall);
            }
            const Fall::Shown end = fall.shown(60000);
            CHECK(end.pose == fall.poses.size() - 1);
            CHECK(length(end.slide) == 0);

            const Ragdoll again = Ragdoll::aim(carved().rig, dir16, hit, blow, seed, level);
            REQUIRE(again.poses.size() == fall.poses.size());
            CHECK(length(again.poses.back().root - last.root) == 0);
        }
        CHECK(before > 2);
    }
}

TEST_CASE("Ragdoll: what falls follows the ground and stays off the water and out of the plants") {
    const auto ground = coast();
    for (std::uint32_t seed = 1; seed <= 6; ++seed) {
        for (const Hit hit : kHits) {
            for (const int blow : {0, 8}) { // into the wood, into the sea
                CAPTURE(seed);
                CAPTURE(blow);
                const auto fall = std::make_shared<const Ragdoll>(
                    Ragdoll::aim(carved().rig, 4, hit, way(blow), seed, ground));
                const Gore gore(*fall, carved(), hit, seed);
                const auto check = [&](const V3& joint) {
                    CHECK(ground->open(joint.x, joint.y));
                    const double over = joint.z - ground->height(joint.x, joint.y);
                    CHECK(over > 0);
                    CHECK(over < 0.5 * Rig::kTall);
                };
                std::ranges::for_each(fall->poses.back().joint, check);
                for (const auto& limb : gore.limbs) {
                    check(limb->poses.back().root);
                }
            }
        }
    }
}

TEST_CASE("Gore: a blade takes one limb, a cannon one to three, a shot none") {
    const auto level = std::make_shared<const Ground>();
    std::set<std::size_t> by_cannon;
    for (std::uint32_t seed = 1; seed <= 24; ++seed) {
        CAPTURE(seed);
        for (const Hit hit : kHits) {
            CAPTURE(static_cast<int>(hit));
            const Ragdoll fall = Ragdoll::aim(carved().rig, 2, hit, way(1), seed, level);
            const Gore gore(fall, carved(), hit, seed);
            const std::vector<Body> pieces = gore.pieces(carved());
            REQUIRE(pieces.size() == 1 + gore.limbs.size());
            switch (hit) {
            case Hit::Melee:
                CHECK(gore.limbs.size() == 1);
                break;
            case Hit::Ranged:
                CHECK(gore.limbs.empty());
                break;
            case Hit::Cannon:
                by_cannon.insert(gore.limbs.size());
                break;
            }
            for (const Body& piece : pieces) {
                CHECK(piece.spots.size() > 20);
                CHECK(gore.colours(piece, 1).size() == piece.spots.size());
            }
            CHECK_FALSE(gore.stains.empty());
            CHECK_FALSE(gore.pools.empty());
            CHECK(std::ranges::is_sorted(gore.stains, {}, &Gore::Blot::t));
            std::vector<Gore::Fleck> air;
            gore.flying(100, air);
            CHECK_FALSE(air.empty());
        }
    }
    CHECK(by_cannon == std::set<std::size_t>{1, 2, 3});
}

TEST_CASE("Puddle: blood spreads under the plants but not on the water, and comes to rest") {
    const auto ground = coast();
    for (std::uint32_t seed = 1; seed <= 4; ++seed) {
        CAPTURE(seed);
        const Ragdoll fall = Ragdoll::aim(carved().rig, 4, Hit::Cannon, way(4), seed, ground);
        const auto gore = std::make_shared<const Gore>(fall, carved(), Hit::Cannon, seed);
        for (std::uint8_t rot = 0; rot < 4; ++rot) {
            CAPTURE(rot);
            Puddle puddle(gore, ground, rot, 0);
            const auto wet = [](const std::vector<Puddle::Tile>& tiles) {
                std::size_t sum = 0;
                for (const Puddle::Tile& tile : tiles) {
                    const auto& pixels = tile.picture.image->pixels;
                    for (std::size_t i = 3; i < pixels.size(); i += 4) {
                        sum += pixels[i];
                    }
                }
                return sum;
            };
            CHECK(wet(puddle.flow(0)) == 0);
            const double end = Puddle::end(*gore);
            const std::vector<Puddle::Tile> all = puddle.flow(end);
            CHECK(wet(all) > 0);
            CHECK(puddle.flow(end + 0.1).empty());

            const Sight look = sight(rot);
            int in_plants = 0;
            for (const Puddle::Tile& tile : all) {
                const auto& [image, ax, ay] = tile.picture;
                for (int i = 0; i < image->width * image->height; ++i) {
                    if (image->pixels[static_cast<std::size_t>(i) * 4 + 3] < 100) {
                        continue;
                    }
                    // The place on the ground that is seen in this pixel.
                    const double x = i % image->width - ax + 0.5, y = i / image->width - ay + 0.5;
                    V3 at;
                    for (int it = 0; it < 12; ++it) {
                        at = look.right * x + look.front * ((y + at.z * kUp) / kFlat);
                        at.z = ground->height(at.x, at.y);
                    }
                    CHECK(at.x > -0.5 * kTilePx - 4);
                    in_plants += at.x > 0.5 * kTilePx + 4;
                }
            }
            CHECK(in_plants > 0);
        }
    }
}
