// UI-WINDOW-1: where the in-game UI layer sits in the window, and how a window pixel maps back
// into it (ADR 0004 R3: default UI scale 1.0, or `--ui-scale` for History Edition scaling).
// Pure arithmetic, no SDL.
//
// Scaling rules (float32 arithmetic):
// - Layer size: client dimensions are clamped up to the 1024 x 768 reference (max(W, 1024),
//   max(H, 768)); for scale s > 1.0, uiW = trunc(float(W) * (1.0f / s)) and uiH likewise,
//   stepping s down by 0.1f while uiW < 1024 or uiH < 768 (stopping at 1.0f). A setting <= 0
//   leaves the layer 0 x 0.
// - Window heights <= 1200 lines force the effective scale to 1.0.
// - Click mapping: height-limited when float(W) > (float(H) / float(uiH)) * float(uiW)
//   (k = H / uiH, offX = trunc((W - k * uiW + 1.0f) * 0.5f), offY = 0), otherwise width-limited
//   (k = W / uiW, offY = trunc((H - k * uiH + 1.0f) * 0.5f), offX = 0); click coordinate maps as
//   u = trunc((float(p) - float(off)) / k).
// - Draw quad: uses the same aspect test with off = trunc((W - k * uiW) * 0.5f + 0.5f) (or
//   transpose for width-limited) so the layer stretches cleanly across the client viewport.
//
// The default (the original) is the same arithmetic with the setting 1.0: a window of at least
// 1024 x 768 gets a 1:1 layer of the window's own size (k 1, offsets 0); a smaller window gets a
// 1024 x 768 layer fitted into it (OQ-616: the original's display modes never were smaller).
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <anno/assets/texture.hpp>

namespace anno::app {

class SimPool;

/// The numbers of the scale rule, as data with the original/HE values as defaults (CLAUDE.md "no
/// hardcoded limits"); each default's evidence is in this header's top comment.
struct UiScaleRule {
    /// The reference the layer never goes below (the original's 1024 x 768 HUD, data/ui/hud.txt
    /// `resolution`; HE's clamp at 0x2cdb4..0x2cdca).
    int ref_w = 1024, ref_h = 768;
    /// HE's step (0xBDCCCCCD = -0.1f, added once per iteration).
    float step = 0.1f;
    /// HE's 1200-line rule: at a client height of this or less, the setting counts as 1.0.
    int force_one_max_h = 1200;
    /// The HE options slider's range ("Interface-Skalierung", 1.0 to 2.0; he-ui-scale.md 1).
    float min_setting = 1.0f, max_setting = 2.0f;
};

/// The layer and its placement in a client of `client_w` x `client_h` pixels.
struct UiTransform {
    int client_w = 0, client_h = 0;
    /// The UI layer the HUD is composed in (at least ref_w x ref_h).
    int ui_w = 0, ui_h = 0;
    /// The effective scale after the step-down (HE's tDisplay+0x554): 1.0 when forced.
    float s = 1.0f;
    /// The click mapping's uniform factor and the layer's top-left (UpdateResolutionAndClipping
    /// 0x5a961; what AnnoFrame 0x22a26 divides by).
    float k = 1.0f;
    int off_x = 0, off_y = 0;
    /// The rectangle the layer is drawn into, [draw_x0, draw_x1) x [draw_y0, draw_y1) in client
    /// pixels (Texture::InitTexture 0x5c9dd..0x5cb2a): the layer is stretched to it per axis.
    int draw_x0 = 0, draw_y0 = 0, draw_x1 = 0, draw_y1 = 0;

    /// True when the layer is the client 1:1 (k exactly 1, no offset, same size): the UI is then
    /// drawn straight into the frame, never resampled.
    [[nodiscard]] bool identity() const {
        return k == 1.0f && off_x == 0 && off_y == 0 && ui_w == client_w && ui_h == client_h &&
               draw_x0 == 0 && draw_y0 == 0 && draw_x1 == client_w && draw_y1 == client_h;
    }

    /// The layer pixel under client pixel (`px`, `py`): `trunc((p - off) / k)` in float32
    /// (AnnoFrame 0x22a26). `px`/`py` are first floored to the pixel that holds them (the
    /// original's mouse messages carry whole pixels). nullopt when the result lies outside the
    /// layer (a letterbox bar of a small window).
    [[nodiscard]] std::optional<std::pair<int, int>> to_ui(double px, double py) const;
};

/// The original rule (the default): the HE arithmetic with the setting 1.0.
[[nodiscard]] UiTransform original_ui_transform(int client_w, int client_h,
                                                const UiScaleRule& rule = {});

/// HE's rule with the player's setting `setting` (clamped to the rule's slider range): 1.0 at
/// `force_one_max_h` lines or fewer, else stepped down until the layer keeps ref_w x ref_h.
[[nodiscard]] UiTransform he_ui_transform(int client_w, int client_h, float setting,
                                          const UiScaleRule& rule = {});

/// The largest setting that still leaves the layer its ref_w x ref_h in this client, in whole
/// hundredths (what the slider shows and the profile keeps), from 1.0 up to `ceiling`.
[[nodiscard]] float largest_ui_scale(int client_w, int client_h, float ceiling,
                                     const UiScaleRule& rule = {});

/// The UI scale as the window applies it: the original (setting nullopt) or HE's rule.
[[nodiscard]] inline UiTransform ui_transform(int client_w, int client_h,
                                              std::optional<float> setting,
                                              const UiScaleRule& rule = {}) {
    return setting ? he_ui_transform(client_w, client_h, *setting, rule)
                   : original_ui_transform(client_w, client_h, rule);
}

/// The UI layer `layer` (straight alpha, `t.ui_w` x `t.ui_h`) stretched per axis onto the draw
/// rectangle `t.draw_*` of a straight-alpha image of the client's size; transparent outside it.
/// Bilinear (HE's UI sampler: AnnoDisplay 0x5e081, D3D11 filter 0x15 MIN_MAG_MIP_LINEAR) with
/// Direct3D's pixel-centre convention, layer coordinate u = (x + 0.5 - x0) * uiW / (x1 - x0) -
/// 0.5 (v likewise), edges clamped. The colours are interpolated premultiplied, so a
/// transparent neighbour (alpha 0, colour 0) never darkens an opaque edge. Which address mode HE
/// uses for the UI quad (clamp or wrap, 0x5a10e / 0x5a121) is open (he-ui-scale.md "Open");
/// clamp is taken here.
[[nodiscard]] assets::Rgba scale_ui_layer(const assets::Rgba& layer, const UiTransform& t);

/// Keeps the last stretched layer: `scale` redoes `scale_ui_layer` only when the layer's pixels
/// or the transform changed since the previous call (the HUD changes far less often than the
/// window draws). One per window; not thread-safe.
class UiLayerScaler {
  public:
    UiLayerScaler();
    ~UiLayerScaler();
    UiLayerScaler(UiLayerScaler&&) noexcept;
    UiLayerScaler& operator=(UiLayerScaler&&) noexcept;
    UiLayerScaler(const UiLayerScaler&) = delete;
    UiLayerScaler& operator=(const UiLayerScaler&) = delete;

    const assets::Rgba& scale(const assets::Rgba& layer, const UiTransform& t);
    /// How many calls actually resampled (the others reused the previous result).
    [[nodiscard]] std::uint64_t resampled() const { return resampled_; }
    /// Client row band [y0, y1) written by the last scale() call (y0 == y1 when unchanged).
    [[nodiscard]] std::pair<std::uint32_t, std::uint32_t> last_dirty_rows() const {
        return last_dirty_rows_;
    }
    /// Disjoint client row ranges [first, end) updated by the most recent scale().
    [[nodiscard]] const auto& last_dirty_bands() const { return last_dirty_bands_; }

  private:
    assets::Rgba layer_, out_;
    UiTransform t_;
    bool valid_ = false;
    std::uint64_t resampled_ = 0;
    std::pair<std::uint32_t, std::uint32_t> last_dirty_rows_{0u, 0u};
    std::vector<std::pair<std::uint32_t, std::uint32_t>> last_dirty_bands_;
    std::unique_ptr<SimPool> pool_;
};

/// Draws the straight-alpha `overlay` (exactly `w` x `h`) over the XRGB frame `dst` (0x00RRGGBB
/// per pixel, viewer.cpp's CPU buffer): out = src * a + dst * (1 - a) per channel, integer,
/// rounding down - `blit_xrgb_alpha`'s own rule (ui_mock.cpp).
void blend_over_xrgb(std::uint32_t* dst, int w, int h, const assets::Rgba& overlay);

} // namespace anno::app
