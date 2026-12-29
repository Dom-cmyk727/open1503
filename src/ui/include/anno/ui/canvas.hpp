// Crisp resolution-independent RGBA UI canvas & Anno 1503 wood/parchment/gold theme renderer.
// Composites cleanly onto both the GPU ui_overlay pass and the CPU XRGB framebuffer.
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include <anno/assets/texture.hpp>

namespace anno::ui {

/// One byte per .zei font slot, accepting both Windows-1252 game text and UTF-8 UI text.
[[nodiscard]] std::string font_bytes(std::string_view text,
                                     std::size_t max_glyphs = std::string_view::npos);

struct Color {
    std::uint8_t r = 0, g = 0, b = 0, a = 255;
};

struct Rect {
    int x = 0, y = 0, w = 0, h = 0;

    [[nodiscard]] constexpr bool contains(int px, int py) const {
        return px >= x && py >= y && px < x + w && py < y + h;
    }
    [[nodiscard]] constexpr int right() const { return x + w; }
    [[nodiscard]] constexpr int bottom() const { return y + h; }
};

/// Authentic Anno 1503 maritime timber, parchment, brass & wax-seal palette.
namespace theme {
inline constexpr Color kBackdrop{10, 14, 22, 185};
inline constexpr Color kMenuBgTop{14, 30, 50, 255};
inline constexpr Color kMenuBgBot{8, 17, 30, 255};
inline constexpr Color kTimberDark{46, 30, 18, 255};
inline constexpr Color kTimberMid{78, 50, 29, 255};
inline constexpr Color kTimberLight{118, 82, 48, 255};
inline constexpr Color kGoldBorder{208, 168, 82, 255};
inline constexpr Color kGoldBright{245, 214, 128, 255};
inline constexpr Color kParchment{234, 220, 188, 255};
inline constexpr Color kParchmentDark{210, 192, 154, 255};
inline constexpr Color kParchmentDeep{186, 166, 126, 255};
inline constexpr Color kInk{36, 24, 14, 255};
inline constexpr Color kInkMuted{98, 76, 52, 255};
inline constexpr Color kCreamText{248, 238, 212, 255};
inline constexpr Color kButtonNorm{94, 62, 36, 255};
inline constexpr Color kButtonHover{128, 86, 48, 255};
inline constexpr Color kButtonActive{158, 110, 54, 255};
inline constexpr Color kButtonDisabled{62, 52, 44, 220};
inline constexpr Color kAccentGreen{56, 138, 68, 255};
inline constexpr Color kAccentRed{168, 48, 42, 255};
inline constexpr Color kAccentBlue{44, 108, 168, 255};
inline constexpr Color kAccentAmber{196, 138, 36, 255};
inline constexpr Color kChatBg{14, 18, 26, 192};

// Aligned 1:1 with Anno 1503 HE castle banner & minimap colours + 4 extended colours (12 total).
inline constexpr std::array<Color, 12> kPlayerColors{{
    {0, 187, 255, 255},   // 0 Sky Blue
    {235, 60, 20, 255},   // 1 Red
    {245, 224, 16, 255},  // 2 Yellow
    {0, 220, 160, 255},   // 3 Teal
    {245, 134, 10, 255},  // 4 Orange
    {48, 220, 44, 255},   // 5 Green
    {178, 86, 232, 255},  // 6 Purple
    {240, 240, 246, 255}, // 7 White
    {220, 36, 118, 255},  // 8 Crimson
    {64, 96, 255, 255},   // 9 Royal Indigo
    {196, 152, 62, 255},  // 10 Bronze Gold
    {255, 128, 172, 255}, // 11 Rose Coral
}};
} // namespace theme

struct UiInput {
    int mouse_x = -1;
    int mouse_y = -1;
    bool mouse_down = false;
    bool mouse_clicked = false;  // true on the frame left button went down
    bool right_clicked = false;
    int wheel_y = 0;
    std::string text_chars;      // typed printable UTF-8 ASCII chars this frame
    std::string paste_text;      // clipboard text pasted via Ctrl+V / Cmd+V this frame
    bool key_backspace = false;
    bool key_delete = false;
    bool key_enter = false;
    bool key_escape = false;
    bool key_tab = false;
    bool key_copy = false;       // Ctrl+C / Cmd+C
    bool key_cut = false;        // Ctrl+X / Cmd+X
    bool key_select_all = false; // Ctrl+A / Cmd+A
    bool shift_down = false;
};

class UiCanvas {
  public:
    /// With a `zoom`, everything is laid out in units of that many pixels: width(), height() and
    /// all coordinates are units, and only the drawing below turns them into pixels.
    explicit UiCanvas(assets::Rgba& target, float scale = 1.0f, float zoom = 1.0f);

    [[nodiscard]] int width() const { return units(target_.width); }
    [[nodiscard]] int height() const { return units(target_.height); }
    [[nodiscard]] float zoom() const { return zoom_; }
    [[nodiscard]] const assets::Rgba& target() const { return target_; }
    /// The pixel edge at a unit coordinate; neighbouring rectangles share it, so no gaps appear.
    [[nodiscard]] int edge(int unit) const {
        return zoom_ == 1.0f ? unit
                             : static_cast<int>(std::lround(static_cast<float>(unit) * zoom_));
    }
    [[nodiscard]] float scale() const { return scale_; }
    [[nodiscard]] int px(int logical) const;

    void clear(Color c = {0, 0, 0, 0});
    void set_clip(Rect r);
    void clear_clip();

    void fill_rect(Rect r, Color c);
    void fill_gradient_v(Rect r, Color top, Color bot);
    void stroke_rect(Rect r, Color c, int thickness = 1);
    void fill_rounded_panel(Rect r, Color bg, Color border, int border_px = 2);
    void draw_parchment_panel(Rect r, std::string_view title = {});
    void draw_timber_bar(Rect r);
    void draw_divider(int x, int y, int w, Color c = theme::kParchmentDeep);
    void draw_line(int x0, int y0, int x1, int y1, Color c);
    void draw_sparkline(Rect r, std::span<const float> values, Color line_col, Color fill_col);
    void draw_progress_bar(Rect r, float frac, Color fill, Color bg = theme::kTimberDark);
    void blit_rgba(int x, int y, const assets::Rgba& src);
    void blit_rgba_scaled(Rect dst, const assets::Rgba& src);
    void copy_opaque_rgba(const assets::Rgba& src);

    // Built-in crisp 8x14 bitmap font (integer-scaled by `font_scale >= 1`).
    [[nodiscard]] static int measure_text(std::string_view text, int font_scale = 1);
    [[nodiscard]] static int line_height(int font_scale = 1) { return 14 * font_scale; }
    void draw_text(int x, int y, std::string_view text, Color c, int font_scale = 1,
                   bool shadow = false);
    void draw_text_centered(Rect r, std::string_view text, Color c, int font_scale = 1,
                            bool shadow = false);

    // Interactive immediate-mode widgets (return true when activated / changed).
    bool button(Rect r, std::string_view label, const UiInput& in, bool enabled = true,
                Color tint = theme::kButtonNorm, int font_scale = 1);
    bool tab_button(Rect r, std::string_view label, bool selected, const UiInput& in,
                    int font_scale = 1);
    bool checkbox(Rect r, std::string_view label, bool& value, const UiInput& in,
                  int font_scale = 1);
    bool slider(Rect r, std::string_view label, float& value, float min_v, float max_v,
                const UiInput& in, std::string_view value_fmt = {});
    /// A value between a "<" and a ">" button. Returns -1 or 1 when one is clicked, else 0.
    int stepper(Rect r, std::string_view value, const UiInput& in, bool enabled = true);
    /// The same with a label at the left, laid out like cycle_button.
    int stepper_row(Rect r, std::string_view label, std::string_view value, const UiInput& in);

    bool cycle_button(Rect r, std::string_view label, std::string_view current_val,
                      const UiInput& in);
    bool text_field(Rect r, std::string& value, std::string_view placeholder, bool& focused,
                    const UiInput& in, std::size_t max_len = 48);
    /// The text field that has the focus, in the target's pixels.
    [[nodiscard]] const std::optional<Rect>& typing_at() const { return typing_at_; }
    void set_text_select_all(bool* flag) { select_all_ = flag; }
    [[nodiscard]] std::string take_copy_request() {
        std::string out = std::move(copy_request_);
        copy_request_.clear();
        return out;
    }

    // Deferred hover tooltip rendered above all panels at end of frame (last matching rect wins).
    void set_tooltip(Rect r, const UiInput& in, std::string text);
    void draw_deferred_tooltip(const UiInput& in);
    [[nodiscard]] const std::string& pending_tooltip() const { return tooltip_text_; }
    /// Conservative vertical pixel row band [first, end) written by this canvas (0, 0 if nothing drawn).
    [[nodiscard]] std::pair<std::uint32_t, std::uint32_t> dirty_rows() const {
        if (dirty_y0_ >= dirty_y1_) {
            return {0u, 0u};
        }
        return {static_cast<std::uint32_t>(dirty_y0_), static_cast<std::uint32_t>(dirty_y1_)};
    }

  private:
    void mark_dirty_y(int y0, int y1) {
        if (y0 < y1) {
            if (y0 < dirty_y0_) dirty_y0_ = y0;
            if (y1 > dirty_y1_) dirty_y1_ = y1;
        }
    }
    [[nodiscard]] int units(std::uint32_t pixels) const {
        return zoom_ == 1.0f ? static_cast<int>(pixels)
                             : static_cast<int>(std::ceil(static_cast<float>(pixels) / zoom_));
    }
    [[nodiscard]] Rect to_pixels(Rect r) const {
        const int x = edge(r.x), y = edge(r.y);
        return Rect{x, y, edge(r.right()) - x, edge(r.bottom()) - y};
    }
    // In pixels, as are clip_ and the dirty rows.
    void blend_pixel(int x, int y, Color c);
    void fill_pixels(Rect r, Color c);
    assets::Rgba& target_;
    float scale_ = 1.0f;
    float zoom_ = 1.0f;
    Rect clip_;
    int dirty_y0_ = 0x3FFFFFFF;
    int dirty_y1_ = 0;
    std::string tooltip_text_;
    std::string copy_request_;
    std::optional<Rect> typing_at_;
    bool* select_all_ = nullptr;
};

/// Composite a straight-alpha RGBA UI overlay over an XRGB8888 (0x00RRGGBB) framebuffer.
void composite_rgba_over_xrgb(const assets::Rgba& overlay, std::uint32_t* xrgb, int dst_w,
                              int dst_h);

} // namespace anno::ui
