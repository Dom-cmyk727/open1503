#pragma once
// The buttons beside a building being placed by touch: cancel, rotate, accept (Android).
// Drawn over the map in window pixels; without a preview only cancel, in the map's lower right.
#include "anno/ui/canvas.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace anno::app {

enum class TouchTool { Cancel, Rotate, Accept };

struct TouchToolButton {
    TouchTool tool;
    ui::Rect rect;
};

/// Places `tools` in a row of squares inside `map`: below `target`, else beside it, and in the
/// lower right corner without one.
inline std::vector<TouchToolButton> place_touch_tools(std::span<const TouchTool> tools,
                                                      const std::optional<ui::Rect>& target,
                                                      const ui::Rect& map, int size, int gap) {
    const int n = static_cast<int>(tools.size());
    const int w = n * size + (n - 1) * gap;
    const int last_x = std::max(map.x, map.right() - w), last_y = std::max(map.y, map.bottom() - size);
    int x = last_x, y = last_y;
    if (target) {
        x = target->x + (target->w - w) / 2;
        y = target->bottom() + gap;
        if (y > last_y) { // no room below
            const int right = target->right() + gap, left = target->x - gap - w;
            if (right <= last_x || left >= map.x) {
                x = right <= last_x ? right : left;
                y = target->y + (target->h - size) / 2;
            }
        }
    }
    x = std::clamp(x, map.x, last_x);
    y = std::clamp(y, map.y, last_y);
    std::vector<TouchToolButton> out;
    for (const TouchTool t : tools) {
        out.push_back({t, {x, y, size, size}});
        x += size + gap;
    }
    return out;
}

/// The button under a finger, which may also land in the gap around it.
inline std::optional<TouchTool> touch_tool_at(std::span<const TouchToolButton> buttons, int gap,
                                              int x, int y) {
    const int g = gap / 2;
    for (const auto& b : buttons) {
        if (ui::Rect{b.rect.x - g, b.rect.y - g, b.rect.w + 2 * g, b.rect.h + 2 * g}.contains(x, y)) {
            return b.tool;
        }
    }
    return std::nullopt;
}

/// Draws one button in the style of the row at the top left. `able` false greys it.
inline void draw_touch_tool(ui::UiCanvas& c, const TouchToolButton& b, bool able, bool pressed) {
    const ui::Rect r = b.rect;
    const int border = std::max(1, r.w / 32);
    c.fill_rect(r, pressed ? ui::Color{92, 72, 46, 235} : ui::Color{38, 30, 20, 215});
    c.stroke_rect(r, ui::Color{132, 108, 72, 225}, border);
    const ui::Color ink = !able                          ? ui::Color{140, 128, 108, 255}
                          : b.tool == TouchTool::Accept  ? ui::Color{140, 214, 104, 255}
                          : b.tool == TouchTool::Cancel  ? ui::Color{236, 112, 88, 255}
                                                         : ui::Color{232, 214, 174, 255};
    using P = std::pair<double, double>;
    std::vector<std::pair<P, P>> strokes; // in a unit square
    if (b.tool == TouchTool::Cancel) {
        strokes = {{{0.30, 0.30}, {0.70, 0.70}}, {{0.70, 0.30}, {0.30, 0.70}}};
    } else if (b.tool == TouchTool::Accept) {
        strokes = {{{0.26, 0.53}, {0.43, 0.70}}, {{0.43, 0.70}, {0.75, 0.32}}};
    } else { // three quarters of a circle, clockwise, ending in an arrow at the right
        const auto at = [](double deg) {
            const double a = deg * 3.14159265358979 / 180.0;
            return P{0.5 + 0.21 * std::cos(a), 0.5 + 0.21 * std::sin(a)};
        };
        for (int deg = 60; deg < 345; deg += 15) {
            strokes.push_back({at(deg), at(deg + 15)});
        }
        const P tip = at(345);
        strokes.push_back({tip, {tip.first - 0.16, tip.second - 0.01}});
        strokes.push_back({tip, {tip.first + 0.02, tip.second - 0.17}});
    }
    const double half = 0.045 * r.w;
    for (int y = r.h / 5; y < r.h - r.h / 5; ++y) {
        for (int x = r.w / 5; x < r.w - r.w / 5; ++x) {
            double d2 = 1e9;
            for (const auto& [a, e] : strokes) {
                const double ax = a.first * r.w, ay = a.second * r.h;
                const double vx = e.first * r.w - ax, vy = e.second * r.h - ay;
                const double px = x + 0.5 - ax, py = y + 0.5 - ay;
                const double t = std::clamp((px * vx + py * vy) / (vx * vx + vy * vy), 0.0, 1.0);
                const double dx = px - t * vx, dy = py - t * vy;
                d2 = std::min(d2, dx * dx + dy * dy);
            }
            const double cover = std::clamp(half + 0.5 - std::sqrt(d2), 0.0, 1.0);
            if (cover > 0.0) {
                ui::Color p = ink;
                p.a = static_cast<decltype(p.a)>(std::lround(255.0 * cover));
                c.fill_rect({r.x + x, r.y + y, 1, 1}, p);
            }
        }
    }
}

} // namespace anno::app
