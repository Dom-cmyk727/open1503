// A soldier without any of the game's art: a jointed doll with a sword, and the pictures the game's
// camera would take of it. For ragdoll_test.cpp and fallen_test.cpp.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>

#include <anno/app/fallen.hpp>
#include <anno/app/ragdoll.hpp>

namespace mannequin {

namespace app = anno::app;
namespace ragdoll = anno::app::ragdoll;
using ragdoll::V3;

inline constexpr std::uint32_t kKind = 704; ///< a swordsman

/// He stands upright, the sword held out in front of him.
inline ragdoll::Body body() {
    ragdoll::Body doll;
    const auto tube = [&doll](V3 from, V3 to, double radius, std::uint32_t rgba) {
        const V3 along = ragdoll::unit(to - from);
        const V3 side = ragdoll::unit(ragdoll::cross(along, {0.1, 0.9, 0.3}));
        const V3 other = ragdoll::cross(along, side);
        const double tall = ragdoll::length(to - from), step = 0.35;
        const auto ring = [&](double at, double wide, double tip) {
            const int count = 3 + static_cast<int>(2 * std::numbers::pi * radius * wide / step);
            for (int i = 0; i < count; ++i) {
                const double a = 2 * std::numbers::pi * i / count;
                const V3 out =
                    side * (std::cos(a) * wide) + other * (std::sin(a) * wide) + along * tip;
                ragdoll::Spot& spot = doll.spots.emplace_back();
                spot.at = from + along * at + out * radius;
                spot.out = {static_cast<float>(out.x), static_cast<float>(out.y),
                            static_cast<float>(out.z)};
                spot.rgba = rgba;
                spot.dark = true;
            }
        };
        for (double a = 0; a < std::numbers::pi / 2; a += step / radius) { // the round ends
            ring(0, std::cos(a), -std::sin(a));
            ring(tall, std::cos(a), std::sin(a));
        }
        for (double at = 0; at < tall; at += step) {
            ring(at, 1, 0);
        }
    };
    constexpr std::uint32_t kSkin = 0xff5a7aa0U, kCoat = 0xff903c28U, kBoots = 0xff283c50U,
                            kSteel = 0xff968c82U;
    tube({0, 0, 44}, {0, 0, 45}, 4.5, kSkin);
    tube({0, 0, 26}, {0, 0, 35}, 5, kCoat);
    for (const double side : {1.0, -1.0}) {
        tube({0, side * 6, 35}, {1, side * 8, 27}, 2.2, kCoat);
        tube({1, side * 8, 27}, {7, side * 8, 23}, 1.8, kSkin);
        tube({0, side * 3, 23}, {1, side * 3.5, 13}, 2.8, kCoat);
        tube({1, side * 3.5, 13}, {0, side * 4, 2.5}, 2.4, kBoots);
    }
    tube({5, -8, 21}, {19, -8, 45}, 0.6, kSteel);
    return doll;
}

/// He looks in `dir16` of the world.
inline ragdoll::Pose standing(std::uint8_t dir16) {
    const double a = dir16 * std::numbers::pi / 8, c = std::cos(a), s = std::sin(a);
    ragdoll::Pose pose;
    pose.turn.fill({-c, -s, 0, s, -c, 0, 0, 0, 1});
    return pose;
}

/// His pictures from all sides. He looks in `dir16` on the screen.
inline app::FrameSides pictures(std::uint8_t dir16) {
    ragdoll::Body doll = body();
    app::FrameSides out;
    for (doll.group = 0; doll.group < anno::render::kGroups; ++doll.group) {
        for (std::uint8_t side = 0; side < 8; ++side) {
            const auto turned = static_cast<std::uint8_t>(side * 2);
            const ragdoll::Photo photo = ragdoll::photograph(doll, standing(turned), {}, {}, 0);
            out.sides[doll.group][side] = photo.body;
            if (turned == (dir16 & 14U)) {
                out.shadow[doll.group] = photo.shadow;
            }
        }
    }
    return out;
}

/// How much two pictures hung on the same point have in common.
struct Match {
    int both = 0, same = 0, either = 0; ///< pixels that are there, and of those the equal ones
    [[nodiscard]] bool exact() const { return same == either && either > 0; }
    [[nodiscard]] double overlap() const { return static_cast<double>(both) / std::max(either, 1); }
};
inline Match compare(const ragdoll::Picture& a, const ragdoll::Picture& b) {
    struct Pixel {
        std::uint32_t rgba;
        [[nodiscard]] bool there() const { return rgba >> 24U >= 128U; }
    };
    const auto pixel = [](const ragdoll::Picture& p, int x, int y) {
        x += p.ax;
        y += p.ay;
        if (!p.image || x < 0 || y < 0 || x >= p.image->width || y >= p.image->height) {
            return Pixel{0};
        }
        const std::uint8_t* c =
            &p.image->pixels[static_cast<std::size_t>(y * p.image->width + x) * 4];
        return Pixel{static_cast<std::uint32_t>(c[3]) << 24U |
                     static_cast<std::uint32_t>(c[2]) << 16U |
                     static_cast<std::uint32_t>(c[1]) << 8U | c[0]};
    };
    Match out;
    for (int y = -120; y < 120; ++y) {
        for (int x = -120; x < 120; ++x) {
            const Pixel p = pixel(a, x, y), q = pixel(b, x, y);
            out.both += p.there() && q.there();
            out.either += p.there() || q.there();
            out.same += p.there() && q.there() && p.rgba == q.rgba;
        }
    }
    return out;
}

} // namespace mannequin
