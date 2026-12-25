// What the pictures of the fallen (fallen.cpp) and of the sea fights (sea_fight.cpp) have in common.
#pragma once

#include <future>
#include <optional>
#include <utility>

#include <anno/app/fallen.hpp>
#include <anno/app/view_rotate.hpp>
#include <anno/sim/world.hpp>

namespace anno::app {

struct Way {
    double x, y;
};
inline Way tiles(sim::FixedPos p) {
    return {static_cast<double>(p.x) / 256.0, static_cast<double>(p.y) / 256.0};
}

inline std::pair<double, double> to_view(const Fallen::View& view, double x, double y) {
    if ((view.rot & 3u) == 0u || view.world == nullptr) {
        return {x, y};
    }
    const auto& s = view.world->settings();
    return world_to_view_pt(x, y, static_cast<int>(s.world_width), static_cast<int>(s.world_height),
                            view.rot);
}

inline std::pair<double, double> from_view(const Fallen::View& view, double x, double y) {
    if ((view.rot & 3u) == 0u || view.world == nullptr) {
        return {x, y};
    }
    const auto& s = view.world->settings();
    return view_to_world_pt(x, y, static_cast<int>(s.world_width), static_cast<int>(s.world_height),
                            view.rot);
}

/// Near enough to the picture for some of him to be in it.
inline bool near(const Fallen::View& view, double x, double y) {
    if (!view.box) {
        return true;
    }
    constexpr double kMargin = 8;
    const auto [vx, vy] = to_view(view, x, y);
    const auto& b = *view.box;
    return vx > b[0] - kMargin && vy > b[1] - kMargin && vx < b[2] + kMargin && vy < b[3] + kMargin;
}

/// Runs `job` now or on the side.
template <class Job> void run(bool wait, std::future<void>& slot, Job job) {
    if (wait) {
        job();
    } else {
        slot = std::async(std::launch::async, std::move(job));
    }
}

inline std::optional<render::UnitFrame> frame(const ragdoll::Picture& p, std::uint32_t figure,
                                              std::uint32_t index, std::uint32_t revision) {
    if (!p.image) {
        return std::nullopt;
    }
    render::UnitFrame f;
    f.frame.width = p.image->width;
    f.frame.height = p.image->height;
    f.frame.anchor_x = static_cast<std::int16_t>(p.ax);
    f.frame.anchor_y = static_cast<std::int16_t>(p.ay);
    f.image = p.image;
    f.id = {true, figure, index, render::UnitFrameId::kNoColour};
    f.revision = revision;
    return f;
}

} // namespace anno::app
