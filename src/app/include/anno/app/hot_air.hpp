// Fire and smoke as a flow of hot gas in the plane of the picture: a fireball that swells, rolls up
// into a cloud, cools to soot and drifts off, all out of one simulation, so nothing changes in
// steps. Tried out in tools/ship_showcase.
//
// Places are px0 on the plane of the screen, x to the right and y down.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include <anno/app/ragdoll.hpp>

namespace anno::app::ragdoll {

/// A picture in the making that is laid over what other sprites draw.
struct Canvas {
    static constexpr float kNothing = -1e9F;
    struct Pixel {
        float r = 0, g = 0, b = 0, a = 0; ///< 0 .. 255, times the opacity `a`
    };

    /// Clears it. `unit` px0 per pixel; its anchor lies at (ox, oy), and the first of its w x h
    /// pixels (x0, y0) from there.
    Canvas(double unit, double ox, double oy, int x0, int y0, int w, int h);

    double unit, ox, oy;
    int x0, y0, w, h;
    std::vector<Pixel> px;
    std::vector<float> z;             ///< px0 towards the viewer of what is seen there, or kNothing
    std::vector<std::uint32_t> under; ///< its colour if another sprite draws it; 0 = the sea

    /// The place of a pixel's middle.
    [[nodiscard]] double left(int x) const { return ox + (x0 + x + 0.5) * unit; }
    [[nodiscard]] double top(int y) const { return oy + (y0 + y + 0.5) * unit; }
    /// The pixel a place falls into, fractions left on.
    [[nodiscard]] double column(double x) const { return (x - ox) / unit - x0; }
    [[nodiscard]] double row(double y) const { return (y - oy) / unit - y0; }

    void lay(std::size_t q, float r, float g, float b, float a) {
        Pixel& p = px[q];
        const float k = 1 - a;
        p = {p.r * k + r * a, p.g * k + g * a, p.b * k + b * a, p.a * k + a};
    }
    void shine(std::size_t q, float r, float g, float b) {
        px[q].r += r;
        px[q].g += g;
        px[q].b += b;
    }
    /// The colour one sees at the pixel.
    [[nodiscard]] std::array<float, 3> seen(std::size_t q) const;
    /// As a sprite shows it. Nothing if it is clear.
    [[nodiscard]] Picture picture() const;
};

class Air {
  public:
    static constexpr double kCell = 2; ///< px0

    /// Heat 1 = bright orange; soot is black smoke, haze the light smoke of powder and dust.
    struct Gas {
        double heat = 0, soot = 0, haze = 0;
        double vx = 0, vy = 0; ///< px0 / s
        double swell = 0;      ///< 1 / s
        double rough = 0.5;
    };
    /// The sea keeps the gas above `y` for `reach` around `x`.
    struct Shore {
        double x, y, reach;
    };
    struct Box {
        double x0, y0, x1, y1;
    };

    /// Gas around a place, `r` wide: it is at least that strong there.
    void puff(double x, double y, double r, const Gas& gas);
    void step(double dt, const std::optional<Shore>& shore = {});
    /// Where there is any.
    [[nodiscard]] std::optional<Box> box() const;
    void clear();
    /// Lays it over the canvas. What is drawn there covers up to `most` of the gas where it is
    /// nearer than `near` (px0 over the ground towards the viewer), little by little over `soft`.
    void paint(Canvas& canvas, double near, double most, double soft) const;

  private:
    using Field = std::vector<float>;
    /// Makes the window hold these cells; false if it would grow too large.
    bool hold(int x0, int y0, int x1, int y1);

    int x0_ = 0, y0_ = 0, nx_ = 0, ny_ = 0; ///< the window, in cells
    Field u_, v_, p_, swell_, heat_, soot_, haze_, a_, b_, c_, curl_;
    double time_ = 0;
    std::optional<std::array<int, 4>> box_; ///< first and last column and row with gas, in cells
};

} // namespace anno::app::ragdoll
