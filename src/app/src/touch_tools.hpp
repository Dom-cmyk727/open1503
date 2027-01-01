#pragma once
// Buttons for playing by touch (Android), each for a key a keyboard has.
// Beside a building being placed: cancel, rotate, accept, drawn over the map in window pixels;
// without a preview only cancel, in the map's lower right. At the left edge, part of the HUD and
// drawn with the game's own pictures: selecting with a box, the next ship, landing, a market.
#include "anno/assets/texture.hpp"
#include "anno/ui/canvas.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace anno::app {

enum class TouchTool { Cancel, Rotate, Accept, Select, NextShip, Board, Market };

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

/// Places `tools` in a column at `x`, centred between 0 and `h`.
inline std::vector<TouchToolButton> place_side_tools(std::span<const TouchTool> tools, int x, int h,
                                                     int size, int gap) {
    const int n = static_cast<int>(tools.size());
    int y = (h - n * size - (n - 1) * gap) / 2;
    std::vector<TouchToolButton> out;
    for (const TouchTool t : tools) {
        out.push_back({t, {x, y, size, size}});
        y += size + gap;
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

/// Draws `src` over `dst`, stretched to `r` with smooth edges.
inline void blit_smooth(assets::Rgba& dst, const assets::Rgba& src, const ui::Rect& r) {
    const int sw = static_cast<int>(src.width), sh = static_cast<int>(src.height);
    if (sw < 1 || sh < 1) {
        return;
    }
    const auto at = [&](int x, int y) {
        return &src.pixels[(static_cast<std::size_t>(std::clamp(y, 0, sh - 1)) * src.width +
                            static_cast<std::size_t>(std::clamp(x, 0, sw - 1))) * 4u];
    };
    for (int y = std::max(0, -r.y); y < r.h && r.y + y < static_cast<int>(dst.height); ++y) {
        const float fy = (static_cast<float>(y) + 0.5f) * static_cast<float>(sh) / static_cast<float>(r.h) - 0.5f;
        const int y0 = static_cast<int>(std::floor(fy));
        for (int x = std::max(0, -r.x); x < r.w && r.x + x < static_cast<int>(dst.width); ++x) {
            const float fx = (static_cast<float>(x) + 0.5f) * static_cast<float>(sw) / static_cast<float>(r.w) - 0.5f;
            const int x0 = static_cast<int>(std::floor(fx));
            const float tx = fx - static_cast<float>(x0), ty = fy - static_cast<float>(y0);
            float sum[4] = {}; // premultiplied, so transparent pixels lend no colour
            for (int k = 0; k < 4; ++k) {
                const auto* p = at(x0 + (k & 1), y0 + (k >> 1));
                const float a = ((k & 1) != 0 ? tx : 1.0f - tx) * ((k >> 1) != 0 ? ty : 1.0f - ty) *
                                static_cast<float>(p[3]) / 255.0f;
                sum[0] += a * static_cast<float>(p[0]);
                sum[1] += a * static_cast<float>(p[1]);
                sum[2] += a * static_cast<float>(p[2]);
                sum[3] += a;
            }
            auto* d = &dst.pixels[(static_cast<std::size_t>(r.y + y) * dst.width +
                                   static_cast<std::size_t>(r.x + x)) * 4u];
            const float under = static_cast<float>(d[3]) / 255.0f * (1.0f - sum[3]);
            const float a = sum[3] + under;
            if (sum[3] <= 0.0f || a <= 0.0f) {
                continue;
            }
            for (int c = 0; c < 3; ++c) {
                d[c] = static_cast<std::uint8_t>(
                    std::lround((sum[c] + under * static_cast<float>(d[c])) / a));
            }
            d[3] = static_cast<std::uint8_t>(std::lround(255.0f * a));
        }
    }
}

/// Draws a button of the left edge into the HUD: a slot of the game's panels with a picture in it.
/// `picture(id)` gives texture `id` of fenster.tex; `on` frames it like a chosen building.
template <class Picture>
void draw_side_tool(assets::Rgba& canvas, const TouchToolButton& b, bool on, Picture&& picture) {
    constexpr int kSlot = 871, kFrame = 835, kShip = 1085, kLargeShip = 830, kAnchor = 1434, kMarket = 163;
    const ui::Rect r = b.rect;
    if (const assets::Rgba* slot = picture(kSlot)) {
        blit_smooth(canvas, *slot, r);
    } else {
        ui::UiCanvas(canvas).fill_rect(r, ui::Color{38, 30, 20, 235});
    }
    const auto emblem = [&](int id, double high) {
        if (const assets::Rgba* p = picture(id); p != nullptr && p->height > 0) {
            const int h = static_cast<int>(std::lround(high * r.h));
            const int w = h * static_cast<int>(p->width) / static_cast<int>(p->height);
            blit_smooth(canvas, *p, {r.x + (r.w - w) / 2, r.y + (r.h - h) / 2, w, h});
        }
    };
    if (b.tool == TouchTool::NextShip) {
        emblem(r.w > 58 ? kLargeShip : kShip, 1.0); // 50 and 66 pixels large
    } else if (b.tool == TouchTool::Board) {
        emblem(kAnchor, 0.56);
    } else if (b.tool == TouchTool::Market) {
        emblem(kMarket, 1.0);
    } else { // a dashed box
        ui::UiCanvas c(canvas);
        const int line = std::max(2, r.w / 18), dash = std::max(3, r.w / 8);
        const int w = 4 * dash + dash / 2 + line, h = 3 * dash + dash / 2 + line;
        const int x0 = r.x + (r.w - w) / 2, y0 = r.y + (r.h - h) / 2;
        const auto draw = [&](int o, ui::Color ink) {
            for (const int y : {y0, y0 + h - line}) {
                for (const int x : {x0, x0 + (w - dash) / 2, x0 + w - dash}) {
                    c.fill_rect({x + o, y + o, dash, line}, ink);
                }
            }
            for (const int x : {x0, x0 + w - line}) {
                for (const int y : {y0, y0 + (h - dash) / 2, y0 + h - dash}) {
                    c.fill_rect({x + o, y + o, line, dash}, ink);
                }
            }
        };
        draw(std::max(1, line / 2), ui::Color{20, 14, 10, 160}); // its shadow
        draw(0, ui::theme::kGoldBright);
    }
    if (on) {
        if (const assets::Rgba* frame = picture(kFrame)) {
            blit_smooth(canvas, *frame, r);
        }
    }
}

} // namespace anno::app
