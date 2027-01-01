// UI-WINDOW-1: the UI layer's size and placement (ui_transform.hpp; evidence there). Every step
// is float32 in the original's order: plain float arithmetic, which the project's strict
// floating-point flags (/fp:strict, -ffp-contract=off) keep in float32, matching the original's
// `divss`/`mulss`/`addss`/`cvttss2si` one for one.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>
#include <utility>
#include <vector>

#include <anno/app/sim_pool.hpp>
#include <anno/app/ui_transform.hpp>

namespace anno::app {

namespace {

/// `cvttss2si`: truncation toward zero. The inputs here are window sizes and coordinates, far
/// inside int's range.
int trunc_to_int(float v) {
    return static_cast<int>(v);
}

/// OnResize's layer size for the clamped client (`w`, `h`) and the setting `s0`, with the
/// effective scale it ends at (AnnoDisplay 0x2ce11..0x2ce8d).
void layer_size(int w, int h, float s0, const UiScaleRule& rule, UiTransform& out) {
    float s = s0;
    int uw = 0, uh = 0; // r9d, ecx = r15d = 0 (0x2cd58, 0x2ce02/0x2ce05)
    if (s > 0.0f) {
        const float step = -rule.step;
        for (;;) {
            if (uw >= rule.ref_w && uh >= rule.ref_h)
                break; // 0x2ce21..0x2ce28, checked before the first computation as well
            const float r = 1.0f / s;
            uw = trunc_to_int(static_cast<float>(w) * r);
            uh = trunc_to_int(static_cast<float>(h) * r);
            if (uw >= rule.ref_w && uh >= rule.ref_h)
                break; // 0x2ce51..0x2ce58
            s += step; // 0x2ce5a
            if (!(s > 1.0f)) {
                // 0x2ce63..0x2ce89: one more layer with 1.0f / s of the stepped s, then s = 1.0f.
                const float r1 = 1.0f / s;
                s = 1.0f;
                uw = trunc_to_int(static_cast<float>(w) * r1);
                uh = trunc_to_int(static_cast<float>(h) * r1);
                break;
            }
        }
    }
    out.s = s;
    out.ui_w = uw;
    out.ui_h = uh;
}

/// UpdateResolutionAndClipping's uniform aspect fit of the layer into the client (0x5a961..
/// 0x5aab1).
void fit(UiTransform& t) {
    t.draw_x0 = t.draw_y0 = 0;
    t.draw_x1 = t.client_w;
    t.draw_y1 = t.client_h;
    if (t.ui_w <= 0 || t.ui_h <= 0 || t.client_w <= 0 || t.client_h <= 0) {
        t.k = 1.0f;
        t.off_x = t.off_y = 0;
        return;
    }
    const float cw = static_cast<float>(t.client_w), ch = static_cast<float>(t.client_h);
    const float lw = static_cast<float>(t.ui_w), lh = static_cast<float>(t.ui_h);
    const float kh = ch / lh;
    const float span = kh * lw;
    if (cw > span) {
        t.k = kh;
        t.off_x = trunc_to_int((cw - span + 1.0f) * 0.5f);
        t.off_y = 0;
        // Texture::InitTexture 0x5ca1d..0x5ca2d: (W - span) * 0.5f + 0.5f, right = W - off.
        const int off = trunc_to_int((cw - span) * 0.5f + 0.5f);
        t.draw_x0 = off;
        t.draw_x1 = t.client_w - off;
    } else {
        t.k = cw / lw;
        t.off_x = 0;
        t.off_y = trunc_to_int((ch - t.k * lh + 1.0f) * 0.5f);
        // 0x5ca32..0x5ca51: k = W / uiW, (H - k * uiH) * 0.5f + 0.5f, bottom = H - off.
        const int off = trunc_to_int((ch - t.k * lh) * 0.5f + 0.5f);
        t.draw_y0 = off;
        t.draw_y1 = t.client_h - off;
    }
}

UiTransform make(int client_w, int client_h, float setting, const UiScaleRule& rule) {
    UiTransform t;
    t.client_w = std::max(client_w, 0);
    t.client_h = std::max(client_h, 0);
    // 0x2cdb4..0x2cdca: the layer is never smaller than the reference.
    const int w = std::max(t.client_w, rule.ref_w);
    const int h = std::max(t.client_h, rule.ref_h);
    layer_size(w, h, setting, rule, t);
    fit(t);
    return t;
}

} // namespace

std::optional<std::pair<int, int>> UiTransform::to_ui(double px, double py) const {
    if (!(k > 0.0f) || !std::isfinite(px) || !std::isfinite(py))
        return std::nullopt;
    // Whole pixels first (the original's WM_* coordinates are integers), then AnnoFrame
    // 0x22a26's float32 form.
    const float fx = static_cast<float>(std::floor(px));
    const float fy = static_cast<float>(std::floor(py));
    const float ux = (fx - static_cast<float>(off_x)) / k;
    const float uy = (fy - static_cast<float>(off_y)) / k;
    // Outside the layer: a letterbox bar. `cvttss2si` would fold (-1, 0) onto 0; the bar left of
    // the layer is not UI, so that fold is not followed (the original never letterboxes its UI at
    // its own display modes).
    if (ux < 0.0f || uy < 0.0f)
        return std::nullopt;
    const int x = trunc_to_int(ux), y = trunc_to_int(uy);
    if (x >= ui_w || y >= ui_h)
        return std::nullopt;
    return std::pair{x, y};
}

namespace {

struct Tap {
    int i0 = 0, i1 = 0;
    float f = 0.0f;
};

/// The layer-side taps of client columns (or rows) [lo, hi) of draw span [x0, x1).
std::vector<Tap> taps(int lo, int hi, int x0, int x1, int size) {
    const double per = static_cast<double>(size) / static_cast<double>(x1 - x0);
    std::vector<Tap> v(static_cast<std::size_t>(std::max(hi - lo, 0)));
    for (int c = lo; c < hi; ++c) {
        const double u = (c + 0.5 - x0) * per - 0.5;
        const double fl = std::floor(u);
        const int i0 = static_cast<int>(fl);
        v[static_cast<std::size_t>(c - lo)] = {std::clamp(i0, 0, size - 1),
                                               std::clamp(i0 + 1, 0, size - 1),
                                               static_cast<float>(u - fl)};
    }
    return v;
}

/// The stretch geometry of `scale_ui_layer`: the clipped draw rectangle and its taps. Empty
/// (`ok` false) when nothing of the layer lands on the client.
struct Stretch {
    bool ok = false;
    int x_lo = 0, x_hi = 0, y_lo = 0, y_hi = 0;
    std::vector<Tap> xs, ys;
};

bool client_ok(const UiTransform& t) {
    return t.client_w > 0 && t.client_h > 0 && t.client_w <= 0xFFFF && t.client_h <= 0xFFFF;
}

Stretch stretch_of(const assets::Rgba& layer, const UiTransform& t) {
    Stretch s;
    const int lw = layer.width, lh = layer.height;
    if (!client_ok(t) || lw <= 0 || lh <= 0 || t.draw_x1 <= t.draw_x0 || t.draw_y1 <= t.draw_y0 ||
        layer.pixels.size() < static_cast<std::size_t>(lw) * static_cast<std::size_t>(lh) * 4)
        return s;
    // The draw rectangle (Texture::InitTexture's quad), clipped to the client; the layer is
    // stretched to it per axis.
    s.x_lo = std::clamp(t.draw_x0, 0, t.client_w);
    s.x_hi = std::clamp(t.draw_x1, 0, t.client_w);
    s.y_lo = std::clamp(t.draw_y0, 0, t.client_h);
    s.y_hi = std::clamp(t.draw_y1, 0, t.client_h);
    s.xs = taps(s.x_lo, s.x_hi, t.draw_x0, t.draw_x1, lw);
    s.ys = taps(s.y_lo, s.y_hi, t.draw_y0, t.draw_y1, lh);
    s.ok = true;
    return s;
}

/// Stretches client pixels [x0, x1) on row `y` (inside the draw rectangle) into `out`.
void stretch_row(const assets::Rgba& layer, const UiTransform& t, const Stretch& s, int y, int x0,
                 int x1, assets::Rgba& out) {
    const std::uint8_t* src = layer.pixels.data();
    const auto row = static_cast<std::size_t>(layer.width) * 4;
    const Tap& ty = s.ys[static_cast<std::size_t>(y - s.y_lo)];
    const std::uint8_t* r0 = src + static_cast<std::size_t>(ty.i0) * row;
    const std::uint8_t* r1 = src + static_cast<std::size_t>(ty.i1) * row;
    std::uint8_t* d = out.pixels.data() +
                      (static_cast<std::size_t>(y) * static_cast<std::size_t>(t.client_w) +
                       static_cast<std::size_t>(x0)) *
                          4;
    std::fill(d, d + static_cast<std::size_t>(x1 - x0) * 4, std::uint8_t{0});
    for (int x = x0; x < x1; ++x, d += 4) {
        const Tap& tx = s.xs[static_cast<std::size_t>(x - s.x_lo)];
        const std::uint8_t* p00 = r0 + static_cast<std::size_t>(tx.i0) * 4;
        const std::uint8_t* p01 = r0 + static_cast<std::size_t>(tx.i1) * 4;
        const std::uint8_t* p10 = r1 + static_cast<std::size_t>(tx.i0) * 4;
        const std::uint8_t* p11 = r1 + static_cast<std::size_t>(tx.i1) * 4;
        if ((p00[3] | p01[3] | p10[3] | p11[3]) == 0)
            continue; // all four transparent: stays 0
        const float w00 = (1.0f - tx.f) * (1.0f - ty.f), w01 = tx.f * (1.0f - ty.f);
        const float w10 = (1.0f - tx.f) * ty.f, w11 = tx.f * ty.f;
        const float a00 = p00[3] * w00, a01 = p01[3] * w01, a10 = p10[3] * w10, a11 = p11[3] * w11;
        const float a = a00 + a01 + a10 + a11;
        if (a <= 0.0f)
            continue;
        for (int c = 0; c < 3; ++c) {
            const float v = (p00[c] * a00 + p01[c] * a01 + p10[c] * a10 + p11[c] * a11) / a;
            d[c] = static_cast<std::uint8_t>(std::clamp(v + 0.5f, 0.0f, 255.0f));
        }
        d[3] = static_cast<std::uint8_t>(std::clamp(a + 0.5f, 0.0f, 255.0f));
    }
}

/// Runs `fn(begin, end)` across row bands on `pool` when `pixels` is large enough (>= 512K px
/// per band, up to 8 bands); smaller work or calls without a pool stay on the caller thread.
template <class Fn>
void run_row_bands(std::size_t count, std::size_t pixels, SimPool* pool, Fn&& fn) {
    const std::size_t by_size = pixels >> 19;
    const std::size_t cores = std::max(1u, std::thread::hardware_concurrency() / 2);
    const std::size_t bands = std::clamp<std::size_t>(std::min(by_size, cores), 1, 8);
    if (pool == nullptr || bands <= 1 || count < bands) {
        fn(std::size_t{0}, count);
        return;
    }
    struct BandCtx {
        std::size_t count;
        std::size_t bands;
        Fn* fn;
    } ctx{count, bands, &fn};
    pool->run(bands,
              [](void* p, std::uint64_t b) {
                  auto* c = static_cast<BandCtx*>(p);
                  (*c->fn)(c->count * static_cast<std::size_t>(b) / c->bands,
                           c->count * static_cast<std::size_t>(b + 1) / c->bands);
              },
              &ctx);
}

/// Client pixels [x0, x1) x [y0, y1) (inside the draw rectangle) of the stretched layer, written
/// into `out` (client-sized; the pixels are overwritten, transparent ones with 0).
void stretch_box(const assets::Rgba& layer, const UiTransform& t, const Stretch& s, int x0,
                 int x1, int y0, int y1, assets::Rgba& out, SimPool* pool) {
    if (x0 >= x1 || y0 >= y1)
        return;
    const std::size_t rows = static_cast<std::size_t>(y1 - y0);
    const std::size_t pixels = rows * static_cast<std::size_t>(x1 - x0);
    run_row_bands(rows, pixels, pool, [&](std::size_t b0, std::size_t b1) {
        for (std::size_t i = b0; i < b1; ++i) {
            stretch_row(layer, t, s, y0 + static_cast<int>(i), x0, x1, out);
        }
    });
}

/// The client span [first, last + 1) whose taps read layer span [lo, hi] (taps are monotone).
std::pair<int, int> client_span(const std::vector<Tap>& v, int base, int lo, int hi) {
    int a = 0, b = static_cast<int>(v.size());
    while (a < b && v[static_cast<std::size_t>(a)].i1 < lo)
        ++a;
    while (b > a && v[static_cast<std::size_t>(b - 1)].i0 > hi)
        --b;
    return {base + a, base + b};
}

} // namespace

assets::Rgba scale_ui_layer(const assets::Rgba& layer, const UiTransform& t) {
    assets::Rgba out;
    if (!client_ok(t))
        return out;
    out.width = static_cast<std::uint16_t>(t.client_w);
    out.height = static_cast<std::uint16_t>(t.client_h);
    out.pixels.assign(
        static_cast<std::size_t>(t.client_w) * static_cast<std::size_t>(t.client_h) * 4, 0);
    const Stretch s = stretch_of(layer, t);
    if (s.ok)
        stretch_box(layer, t, s, s.x_lo, s.x_hi, s.y_lo, s.y_hi, out, nullptr);
    return out;
}

UiLayerScaler::UiLayerScaler() = default;
UiLayerScaler::~UiLayerScaler() = default;
UiLayerScaler::UiLayerScaler(UiLayerScaler&&) noexcept = default;
UiLayerScaler& UiLayerScaler::operator=(UiLayerScaler&&) noexcept = default;

const assets::Rgba& UiLayerScaler::scale(const assets::Rgba& layer, const UiTransform& t) {
    last_dirty_bands_.clear();
    const bool same_t = t_.client_w == t.client_w && t_.client_h == t.client_h &&
                        t_.ui_w == t.ui_w && t_.ui_h == t.ui_h && t_.draw_x0 == t.draw_x0 &&
                        t_.draw_x1 == t.draw_x1 && t_.draw_y0 == t.draw_y0 &&
                        t_.draw_y1 == t.draw_y1;
    const int lw = layer.width, lh = layer.height;
    const auto row = static_cast<std::size_t>(lw) * 4;
    if (valid_ && same_t && layer_.width == layer.width && layer_.height == layer.height &&
        layer_.pixels.size() == layer.pixels.size() &&
        layer.pixels.size() >= row * static_cast<std::size_t>(lh)) {
        // Per-row dirty spans so disjoint edits (e.g. top-left FPS pill + bottom status bar)
        // never blow up into a full-screen CPU stretch.
        struct RowSpan {
            int c0 = 1;
            int c1 = 0;
            [[nodiscard]] bool dirty() const { return c0 <= c1; }
        };
        std::vector<RowSpan> src_spans(static_cast<std::size_t>(lh));
        bool any_dirty = false;
        for (int y = 0; y < lh; ++y) {
            const std::uint8_t* a = layer.pixels.data() + static_cast<std::size_t>(y) * row;
            const std::uint8_t* b = layer_.pixels.data() + static_cast<std::size_t>(y) * row;
            if (std::memcmp(a, b, row) == 0)
                continue;
            int x = 0;
            while (x < lw && std::memcmp(a + x * 4, b + x * 4, 4) == 0)
                ++x;
            int z = lw - 1;
            while (z > x && std::memcmp(a + z * 4, b + z * 4, 4) == 0)
                --z;
            src_spans[static_cast<std::size_t>(y)] = {x, z};
            any_dirty = true;
        }
        if (!any_dirty) {
            last_dirty_rows_ = {0u, 0u};
            return out_;
        }
        const Stretch s = stretch_of(layer, t);
        last_dirty_rows_ = {0u, 0u};
        if (s.ok) {
            struct DirtyRow {
                int y = 0, x0 = 0, x1 = 0;
            };
            std::vector<DirtyRow> dirty_rows;
            std::size_t dirty_pixels = 0;
            for (int cy = s.y_lo; cy < s.y_hi; ++cy) {
                const Tap& ty = s.ys[static_cast<std::size_t>(cy - s.y_lo)];
                const RowSpan& s0 = src_spans[static_cast<std::size_t>(ty.i0)];
                const RowSpan& s1 = src_spans[static_cast<std::size_t>(ty.i1)];
                if (!s0.dirty() && !s1.dirty())
                    continue;
                const int lc0 = s0.dirty() && s1.dirty() ? std::min(s0.c0, s1.c0)
                                                         : (s0.dirty() ? s0.c0 : s1.c0);
                const int lc1 = s0.dirty() && s1.dirty() ? std::max(s0.c1, s1.c1)
                                                         : (s0.dirty() ? s0.c1 : s1.c1);
                const auto [x0, x1] = client_span(s.xs, s.x_lo, lc0, lc1);
                if (x0 < x1) {
                    dirty_rows.push_back({cy, x0, x1});
                    dirty_pixels += static_cast<std::size_t>(x1 - x0);
                    const auto y = static_cast<std::uint32_t>(cy);
                    if (last_dirty_bands_.empty() || last_dirty_bands_.back().second != y) {
                        last_dirty_bands_.emplace_back(y, y + 1u);
                    } else {
                        last_dirty_bands_.back().second = y + 1u;
                    }
                }
            }
            if (!dirty_rows.empty()) {
                last_dirty_rows_ = {static_cast<std::uint32_t>(dirty_rows.front().y),
                                    static_cast<std::uint32_t>(dirty_rows.back().y + 1)};
                if (!pool_ && (dirty_pixels >> 19) > 1u) {
                    const std::size_t helpers =
                        std::clamp<std::size_t>(std::thread::hardware_concurrency() / 2, 1, 7);
                    if (helpers > 1u) {
                        pool_ = std::make_unique<SimPool>(helpers - 1u);
                    }
                }
                run_row_bands(dirty_rows.size(), dirty_pixels, pool_.get(),
                              [&](std::size_t b0, std::size_t b1) {
                                  for (std::size_t i = b0; i < b1; ++i) {
                                      const auto& dr = dirty_rows[i];
                                      stretch_row(layer, t, s, dr.y, dr.x0, dr.x1, out_);
                                  }
                              });
            }
        }
        for (int y = 0; y < lh; ++y) {
            if (!src_spans[static_cast<std::size_t>(y)].dirty())
                continue;
            const auto off = static_cast<std::size_t>(y) * row;
            std::memcpy(layer_.pixels.data() + off, layer.pixels.data() + off, row);
        }
        ++resampled_;
        return out_;
    }
    out_ = {};
    if (client_ok(t)) {
        out_.width = static_cast<std::uint16_t>(t.client_w);
        out_.height = static_cast<std::uint16_t>(t.client_h);
        out_.pixels.assign(
            static_cast<std::size_t>(t.client_w) * static_cast<std::size_t>(t.client_h) * 4, 0);
        const Stretch s = stretch_of(layer, t);
        if (s.ok) {
            const std::size_t full_px =
                static_cast<std::size_t>(s.y_hi - s.y_lo) * static_cast<std::size_t>(s.x_hi - s.x_lo);
            if (!pool_ && (full_px >> 19) > 1u) {
                const std::size_t helpers =
                    std::clamp<std::size_t>(std::thread::hardware_concurrency() / 2, 1, 7);
                if (helpers > 1u) {
                    pool_ = std::make_unique<SimPool>(helpers - 1u);
                }
            }
            stretch_box(layer, t, s, s.x_lo, s.x_hi, s.y_lo, s.y_hi, out_, pool_.get());
        }
    }
    layer_ = layer;
    t_ = t;
    valid_ = true;
    last_dirty_rows_ = {0u, static_cast<std::uint32_t>(out_.height)};
    last_dirty_bands_.push_back(last_dirty_rows_);
    ++resampled_;
    return out_;
}

void blend_over_xrgb(std::uint32_t* dst, int w, int h, const assets::Rgba& overlay) {
    if (dst == nullptr || w <= 0 || h <= 0 || overlay.width != w || overlay.height != h ||
        overlay.pixels.size() < static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4)
        return;
    const std::size_t n = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    const std::uint8_t* s = overlay.pixels.data();
    for (std::size_t i = 0; i < n; ++i, s += 4) {
        const unsigned a = s[3];
        if (a == 0)
            continue;
        if (a == 255) {
            dst[i] = (std::uint32_t{s[0]} << 16) | (std::uint32_t{s[1]} << 8) | s[2];
            continue;
        }
        const std::uint32_t e = dst[i];
        const unsigned dr = (e >> 16) & 0xFF, dg = (e >> 8) & 0xFF, db = e & 0xFF;
        const unsigned r = (s[0] * a + dr * (255 - a)) / 255;
        const unsigned g = (s[1] * a + dg * (255 - a)) / 255;
        const unsigned b = (s[2] * a + db * (255 - a)) / 255;
        dst[i] = (r << 16) | (g << 8) | b;
    }
}

UiTransform original_ui_transform(int client_w, int client_h, const UiScaleRule& rule) {
    return make(client_w, client_h, 1.0f, rule);
}

UiTransform he_ui_transform(int client_w, int client_h, float setting, const UiScaleRule& rule) {
    float s = std::isfinite(setting) ? std::clamp(setting, rule.min_setting, rule.max_setting)
                                     : rule.min_setting;
    if (client_h <= rule.force_one_max_h)
        s = 1.0f; // UpdateGameSettings 0x2d943 / 0x2da17
    return make(client_w, client_h, s, rule);
}

float largest_ui_scale(int client_w, int client_h, float ceiling, const UiScaleRule& rule) {
    const float fits = std::min(static_cast<float>(client_w) / static_cast<float>(rule.ref_w),
                                static_cast<float>(client_h) / static_cast<float>(rule.ref_h));
    return std::clamp(std::floor(fits * 100.0f) / 100.0f, 1.0f, std::max(1.0f, ceiling));
}

} // namespace anno::app
