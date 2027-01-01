#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include <anno/ui/canvas.hpp>
#include <anno/ui/i18n.hpp>

namespace anno::ui {

namespace {

// City and goods names from the original data are already Windows-1252. Only consume
// multibyte sequences when they encode a character supported by the game font.
std::uint8_t next_glyph(std::string_view& text) {
    const auto first = static_cast<std::uint8_t>(text.front());
    text.remove_prefix(1);
    if (first < 0xC2 || text.empty()) {
        return first;
    }
    const auto second = static_cast<std::uint8_t>(text[0]);
    if ((second & 0xC0) != 0x80) {
        return first;
    }
    if (first == 0xC2 || first == 0xC3) {
        text.remove_prefix(1);
        return static_cast<std::uint8_t>(second + (first == 0xC3 ? 0x40 : 0));
    }
    // The remaining Windows-1252 slots differ from Latin-1 (quotes, dashes, euro, etc).
    constexpr std::u32string_view extra = U"€_‚ƒ„…†‡ˆ‰Š‹Œ_Ž__‘’“”•–—˜™š›œ_žŸ";
    char32_t cp = 0;
    if (first <= 0xDF) {
        cp = ((first & 0x1F) << 6) | (second & 0x3F);
    } else if (first == 0xE2 && text.size() >= 2) {
        const auto third = static_cast<std::uint8_t>(text[1]);
        if ((third & 0xC0) == 0x80) {
            cp = 0x2000 | ((second & 0x3F) << 6) | (third & 0x3F);
        }
    }
    if (const auto i = extra.find(cp); i != extra.npos) {
        text.remove_prefix(first == 0xE2 ? 2 : 1);
        return static_cast<std::uint8_t>(0x80 + i);
    }
    return first;
}

// Clean, high-legibility 8x8 ASCII glyph table (0x20..0x7E), drawn centered in an 8x14 cell
// with crisp 1px drop shadow support. Zero external font dependency; scales cleanly to 1x/2x.
static constexpr std::uint8_t kFont8x8[95][8] = {
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, // ' ' 0x20
    {0x18, 0x3C, 0x3C, 0x18, 0x18, 0x00, 0x18, 0x00}, // '!'
    {0x36, 0x36, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00}, // '"'
    {0x36, 0x36, 0x7F, 0x36, 0x7F, 0x36, 0x36, 0x00}, // '#'
    {0x0C, 0x3E, 0x03, 0x1E, 0x30, 0x1F, 0x0C, 0x00}, // '$'
    {0x00, 0x63, 0x33, 0x18, 0x0C, 0x66, 0x63, 0x00}, // '%'
    {0x1C, 0x36, 0x1C, 0x6E, 0x3B, 0x33, 0x6E, 0x00}, // '&'
    {0x18, 0x18, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x00}, // '\''
    {0x18, 0x0C, 0x06, 0x06, 0x06, 0x0C, 0x18, 0x00}, // '('
    {0x06, 0x0C, 0x18, 0x18, 0x18, 0x0C, 0x06, 0x00}, // ')'
    {0x00, 0x66, 0x3C, 0xFF, 0x3C, 0x66, 0x00, 0x00}, // '*'
    {0x00, 0x18, 0x18, 0x7E, 0x18, 0x18, 0x00, 0x00}, // '+'
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x0C}, // ','
    {0x00, 0x00, 0x00, 0x7E, 0x00, 0x00, 0x00, 0x00}, // '-'
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00}, // '.'
    {0x60, 0x30, 0x18, 0x0C, 0x06, 0x03, 0x01, 0x00}, // '/'
    {0x3E, 0x63, 0x73, 0x7B, 0x6F, 0x67, 0x3E, 0x00}, // '0'
    {0x0C, 0x0E, 0x0C, 0x0C, 0x0C, 0x0C, 0x3F, 0x00}, // '1'
    {0x1E, 0x33, 0x30, 0x1C, 0x06, 0x33, 0x3F, 0x00}, // '2'
    {0x1E, 0x33, 0x30, 0x1C, 0x30, 0x33, 0x1E, 0x00}, // '3'
    {0x38, 0x3C, 0x36, 0x33, 0x7F, 0x30, 0x78, 0x00}, // '4'
    {0x3F, 0x03, 0x1F, 0x30, 0x30, 0x33, 0x1E, 0x00}, // '5'
    {0x1C, 0x06, 0x03, 0x1F, 0x33, 0x33, 0x1E, 0x00}, // '6'
    {0x3F, 0x33, 0x30, 0x18, 0x0C, 0x0C, 0x0C, 0x00}, // '7'
    {0x1E, 0x33, 0x33, 0x1E, 0x33, 0x33, 0x1E, 0x00}, // '8'
    {0x1E, 0x33, 0x33, 0x3E, 0x30, 0x18, 0x0E, 0x00}, // '9'
    {0x00, 0x18, 0x18, 0x00, 0x00, 0x18, 0x18, 0x00}, // ':'
    {0x00, 0x18, 0x18, 0x00, 0x00, 0x18, 0x18, 0x0C}, // ';'
    {0x18, 0x0C, 0x06, 0x03, 0x06, 0x0C, 0x18, 0x00}, // '<'
    {0x00, 0x00, 0x7E, 0x00, 0x00, 0x7E, 0x00, 0x00}, // '='
    {0x06, 0x0C, 0x18, 0x30, 0x18, 0x0C, 0x06, 0x00}, // '>'
    {0x1E, 0x33, 0x30, 0x18, 0x0C, 0x00, 0x0C, 0x00}, // '?'
    {0x3E, 0x63, 0x7B, 0x7B, 0x7B, 0x03, 0x1E, 0x00}, // '@'
    {0x0C, 0x1E, 0x33, 0x33, 0x3F, 0x33, 0x33, 0x00}, // 'A'
    {0x3F, 0x66, 0x66, 0x3E, 0x66, 0x66, 0x3F, 0x00}, // 'B'
    {0x3C, 0x66, 0x03, 0x03, 0x03, 0x66, 0x3C, 0x00}, // 'C'
    {0x1F, 0x36, 0x66, 0x66, 0x66, 0x36, 0x1F, 0x00}, // 'D'
    {0x7F, 0x46, 0x16, 0x1E, 0x16, 0x46, 0x7F, 0x00}, // 'E'
    {0x7F, 0x46, 0x16, 0x1E, 0x16, 0x06, 0x0F, 0x00}, // 'F'
    {0x3C, 0x66, 0x03, 0x03, 0x73, 0x66, 0x7C, 0x00}, // 'G'
    {0x33, 0x33, 0x33, 0x3F, 0x33, 0x33, 0x33, 0x00}, // 'H'
    {0x1E, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x1E, 0x00}, // 'I'
    {0x78, 0x30, 0x30, 0x30, 0x33, 0x33, 0x1E, 0x00}, // 'J'
    {0x67, 0x66, 0x36, 0x1E, 0x36, 0x66, 0x67, 0x00}, // 'K'
    {0x0F, 0x06, 0x06, 0x06, 0x46, 0x66, 0x7F, 0x00}, // 'L'
    {0x63, 0x77, 0x7F, 0x7F, 0x6B, 0x63, 0x63, 0x00}, // 'M'
    {0x63, 0x67, 0x6F, 0x7B, 0x73, 0x63, 0x63, 0x00}, // 'N'
    {0x1C, 0x36, 0x63, 0x63, 0x63, 0x36, 0x1C, 0x00}, // 'O'
    {0x3F, 0x66, 0x66, 0x3E, 0x06, 0x06, 0x0F, 0x00}, // 'P'
    {0x1E, 0x33, 0x33, 0x33, 0x3B, 0x1E, 0x38, 0x00}, // 'Q'
    {0x3F, 0x66, 0x66, 0x3E, 0x36, 0x66, 0x67, 0x00}, // 'R'
    {0x1E, 0x33, 0x07, 0x0E, 0x38, 0x33, 0x1E, 0x00}, // 'S'
    {0x3F, 0x2D, 0x0C, 0x0C, 0x0C, 0x0C, 0x1E, 0x00}, // 'T'
    {0x33, 0x33, 0x33, 0x33, 0x33, 0x33, 0x3F, 0x00}, // 'U'
    {0x33, 0x33, 0x33, 0x33, 0x33, 0x1E, 0x0C, 0x00}, // 'V'
    {0x63, 0x63, 0x63, 0x6B, 0x7F, 0x77, 0x63, 0x00}, // 'W'
    {0x63, 0x63, 0x36, 0x1C, 0x1C, 0x36, 0x63, 0x00}, // 'X'
    {0x33, 0x33, 0x33, 0x1E, 0x0C, 0x0C, 0x1E, 0x00}, // 'Y'
    {0x7F, 0x63, 0x31, 0x18, 0x4C, 0x66, 0x7F, 0x00}, // 'Z'
    {0x1E, 0x06, 0x06, 0x06, 0x06, 0x06, 0x1E, 0x00}, // '['
    {0x03, 0x06, 0x0C, 0x18, 0x30, 0x60, 0x40, 0x00}, // '\'
    {0x1E, 0x18, 0x18, 0x18, 0x18, 0x18, 0x1E, 0x00}, // ']'
    {0x08, 0x1C, 0x36, 0x63, 0x00, 0x00, 0x00, 0x00}, // '^'
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF}, // '_'
    {0x0C, 0x0C, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00}, // '`'
    {0x00, 0x00, 0x1E, 0x30, 0x3E, 0x33, 0x6E, 0x00}, // 'a'
    {0x07, 0x06, 0x06, 0x3E, 0x66, 0x66, 0x3B, 0x00}, // 'b'
    {0x00, 0x00, 0x1E, 0x33, 0x03, 0x33, 0x1E, 0x00}, // 'c'
    {0x38, 0x30, 0x30, 0x3E, 0x33, 0x33, 0x6E, 0x00}, // 'd'
    {0x00, 0x00, 0x1E, 0x33, 0x3F, 0x03, 0x1E, 0x00}, // 'e'
    {0x1C, 0x36, 0x06, 0x0F, 0x06, 0x06, 0x0F, 0x00}, // 'f'
    {0x00, 0x00, 0x6E, 0x33, 0x33, 0x3E, 0x30, 0x1F}, // 'g'
    {0x07, 0x06, 0x36, 0x6E, 0x66, 0x66, 0x67, 0x00}, // 'h'
    {0x0C, 0x00, 0x0E, 0x0C, 0x0C, 0x0C, 0x1E, 0x00}, // 'i'
    {0x30, 0x00, 0x30, 0x30, 0x30, 0x33, 0x33, 0x1E}, // 'j'
    {0x07, 0x06, 0x66, 0x36, 0x1E, 0x36, 0x67, 0x00}, // 'k'
    {0x0E, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x1E, 0x00}, // 'l'
    {0x00, 0x00, 0x33, 0x7F, 0x7F, 0x6B, 0x63, 0x00}, // 'm'
    {0x00, 0x00, 0x1F, 0x33, 0x33, 0x33, 0x33, 0x00}, // 'n'
    {0x00, 0x00, 0x1E, 0x33, 0x33, 0x33, 0x1E, 0x00}, // 'o'
    {0x00, 0x00, 0x3B, 0x66, 0x66, 0x3E, 0x06, 0x0F}, // 'p'
    {0x00, 0x00, 0x6E, 0x33, 0x33, 0x3E, 0x30, 0x78}, // 'q'
    {0x00, 0x00, 0x3B, 0x6E, 0x66, 0x06, 0x0F, 0x00}, // 'r'
    {0x00, 0x00, 0x3E, 0x03, 0x1E, 0x30, 0x1F, 0x00}, // 's'
    {0x08, 0x0C, 0x3E, 0x0C, 0x0C, 0x2C, 0x18, 0x00}, // 't'
    {0x00, 0x00, 0x33, 0x33, 0x33, 0x33, 0x6E, 0x00}, // 'u'
    {0x00, 0x00, 0x33, 0x33, 0x33, 0x1E, 0x0C, 0x00}, // 'v'
    {0x00, 0x00, 0x63, 0x6B, 0x7F, 0x7F, 0x36, 0x00}, // 'w'
    {0x00, 0x00, 0x63, 0x36, 0x1C, 0x36, 0x63, 0x00}, // 'x'
    {0x00, 0x00, 0x33, 0x33, 0x33, 0x3E, 0x30, 0x1F}, // 'y'
    {0x00, 0x00, 0x3F, 0x19, 0x0C, 0x26, 0x3F, 0x00}, // 'z'
    {0x38, 0x0C, 0x0C, 0x07, 0x0C, 0x0C, 0x38, 0x00}, // '{'
    {0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x00}, // '|'
    {0x07, 0x0C, 0x0C, 0x38, 0x0C, 0x0C, 0x07, 0x00}, // '}'
    {0x6E, 0x3B, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, // '~'
};

Color lerp_color(Color a, Color b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return Color{
        static_cast<std::uint8_t>(a.r + (b.r - a.r) * t),
        static_cast<std::uint8_t>(a.g + (b.g - a.g) * t),
        static_cast<std::uint8_t>(a.b + (b.b - a.b) * t),
        static_cast<std::uint8_t>(a.a + (b.a - a.a) * t),
    };
}

} // namespace

std::string font_bytes(std::string_view text, std::size_t max_glyphs) {
    std::string bytes;
    bytes.reserve(std::min(text.size(), max_glyphs));
    while (!text.empty() && bytes.size() < max_glyphs) {
        bytes.push_back(static_cast<char>(next_glyph(text)));
    }
    return bytes;
}

UiCanvas::UiCanvas(assets::Rgba& target, float scale, float zoom)
    : target_(target), scale_(std::clamp(scale, 0.75f, 2.5f)),
      zoom_(std::clamp(zoom, 1.0f, 4.0f)),
      clip_{0, 0, static_cast<int>(target.width), static_cast<int>(target.height)} {}

int UiCanvas::px(int logical) const {
    return static_cast<int>(std::lround(static_cast<float>(logical) * scale_));
}

void UiCanvas::clear(Color c) {
    const std::size_t n = static_cast<std::size_t>(target_.width) * target_.height;
    mark_dirty_y(0, static_cast<int>(target_.height));
    if (c.r == 0 && c.g == 0 && c.b == 0 && c.a == 0) {
        std::memset(target_.pixels.data(), 0, n * 4);
        return;
    }
    const std::uint32_t packed = static_cast<std::uint32_t>(c.r) |
                                 (static_cast<std::uint32_t>(c.g) << 8) |
                                 (static_cast<std::uint32_t>(c.b) << 16) |
                                 (static_cast<std::uint32_t>(c.a) << 24);
    auto* dst = reinterpret_cast<std::uint32_t*>(target_.pixels.data());
    std::fill_n(dst, n, packed);
}

void UiCanvas::set_clip(Rect units) {
    const Rect r = to_pixels(units);
    const int x0 = std::max(0, r.x);
    const int y0 = std::max(0, r.y);
    const int x1 = std::min(static_cast<int>(target_.width), r.right());
    const int y1 = std::min(static_cast<int>(target_.height), r.bottom());
    clip_ = Rect{x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)};
}

void UiCanvas::clear_clip() {
    clip_ = Rect{0, 0, static_cast<int>(target_.width), static_cast<int>(target_.height)};
}

void UiCanvas::blend_pixel(int x, int y, Color c) {
    if (c.a == 0 || !clip_.contains(x, y)) {
        return;
    }
    mark_dirty_y(y, y + 1);
    std::uint8_t* dst =
        &target_.pixels[(static_cast<std::size_t>(y) * target_.width + static_cast<std::size_t>(x)) *
                        4];
    if (c.a == 255 || dst[3] == 0) {
        dst[0] = c.r;
        dst[1] = c.g;
        dst[2] = c.b;
        dst[3] = c.a;
        return;
    }
    const std::uint32_t sa = c.a;
    const std::uint32_t inv = 255u - sa;
    const std::uint32_t out_a = sa + ((static_cast<std::uint32_t>(dst[3]) * inv + 127u) / 255u);
    if (out_a == 0) {
        return;
    }
    dst[0] = static_cast<std::uint8_t>((c.r * sa + dst[0] * inv + 127u) / 255u);
    dst[1] = static_cast<std::uint8_t>((c.g * sa + dst[1] * inv + 127u) / 255u);
    dst[2] = static_cast<std::uint8_t>((c.b * sa + dst[2] * inv + 127u) / 255u);
    dst[3] = static_cast<std::uint8_t>(std::min<std::uint32_t>(255u, out_a));
}

void UiCanvas::fill_rect(Rect r, Color c) { fill_pixels(to_pixels(r), c); }

void UiCanvas::fill_pixels(Rect r, Color c) {
    if (c.a == 0 || r.w <= 0 || r.h <= 0) {
        return;
    }
    const int x0 = std::max(clip_.x, r.x);
    const int y0 = std::max(clip_.y, r.y);
    const int x1 = std::min(clip_.right(), r.right());
    const int y1 = std::min(clip_.bottom(), r.bottom());
    if (x0 >= x1 || y0 >= y1) {
        return;
    }
    mark_dirty_y(y0, y1);
    const std::size_t span = static_cast<std::size_t>(x1 - x0);
    if (c.a == 255) {
        const std::uint32_t packed = static_cast<std::uint32_t>(c.r) |
                                     (static_cast<std::uint32_t>(c.g) << 8) |
                                     (static_cast<std::uint32_t>(c.b) << 16) |
                                     (std::uint32_t{255} << 24);
        for (int y = y0; y < y1; ++y) {
            auto* row = reinterpret_cast<std::uint32_t*>(
                &target_.pixels[(static_cast<std::size_t>(y) * target_.width +
                                 static_cast<std::size_t>(x0)) *
                                4]);
            std::fill_n(row, span, packed);
        }
        return;
    }
    const std::uint32_t sa = c.a;
    const std::uint32_t inv = 255u - sa;
    const std::uint32_t sr = static_cast<std::uint32_t>(c.r) * sa + 128u;
    const std::uint32_t sg = static_cast<std::uint32_t>(c.g) * sa + 128u;
    const std::uint32_t sb = static_cast<std::uint32_t>(c.b) * sa + 128u;
    auto div255 = [](std::uint32_t v) -> std::uint8_t {
        return static_cast<std::uint8_t>((v + (v >> 8)) >> 8);
    };
    for (int y = y0; y < y1; ++y) {
        std::uint8_t* row =
            &target_.pixels[(static_cast<std::size_t>(y) * target_.width +
                             static_cast<std::size_t>(x0)) *
                            4];
        for (std::size_t i = 0; i < span; ++i, row += 4) {
            if (row[3] == 0) {
                row[0] = c.r;
                row[1] = c.g;
                row[2] = c.b;
                row[3] = c.a;
            } else {
                const std::uint32_t da = static_cast<std::uint32_t>(row[3]) * inv + 128u;
                row[0] = div255(sr + static_cast<std::uint32_t>(row[0]) * inv);
                row[1] = div255(sg + static_cast<std::uint32_t>(row[1]) * inv);
                row[2] = div255(sb + static_cast<std::uint32_t>(row[2]) * inv);
                const std::uint32_t out_a = sa + ((da + (da >> 8)) >> 8);
                row[3] = static_cast<std::uint8_t>(out_a > 255u ? 255u : out_a);
            }
        }
    }
}

void UiCanvas::fill_gradient_v(Rect units, Color top, Color bot) {
    const Rect r = to_pixels(units);
    if (r.w <= 0 || r.h <= 0) {
        return;
    }
    const int x0 = std::max(clip_.x, r.x);
    const int x1 = std::min(clip_.right(), r.right());
    const int y0 = std::max(clip_.y, r.y);
    const int y1 = std::min(clip_.bottom(), r.bottom());
    if (x0 >= x1 || y0 >= y1) {
        return;
    }
    mark_dirty_y(y0, y1);
    const std::size_t span = static_cast<std::size_t>(x1 - x0);
    const float inv_h = r.h > 1 ? 1.0f / static_cast<float>(r.h - 1) : 0.0f;
    if (top.a == 255 && bot.a == 255) {
        for (int y = y0; y < y1; ++y) {
            const Color row_c = lerp_color(top, bot, static_cast<float>(y - r.y) * inv_h);
            const std::uint32_t packed = static_cast<std::uint32_t>(row_c.r) |
                                         (static_cast<std::uint32_t>(row_c.g) << 8) |
                                         (static_cast<std::uint32_t>(row_c.b) << 16) |
                                         (std::uint32_t{255} << 24);
            auto* row = reinterpret_cast<std::uint32_t*>(
                &target_.pixels[(static_cast<std::size_t>(y) * target_.width +
                                 static_cast<std::size_t>(x0)) *
                                4]);
            std::fill_n(row, span, packed);
        }
        return;
    }
    for (int y = y0; y < y1; ++y) {
        fill_pixels(Rect{x0, y, static_cast<int>(span), 1},
                  lerp_color(top, bot, static_cast<float>(y - r.y) * inv_h));
    }
}

void UiCanvas::stroke_rect(Rect r, Color c, int thickness) {
    if (thickness <= 0 || r.w <= 0 || r.h <= 0) {
        return;
    }
    fill_rect(Rect{r.x, r.y, r.w, thickness}, c);
    fill_rect(Rect{r.x, r.bottom() - thickness, r.w, thickness}, c);
    fill_rect(Rect{r.x, r.y + thickness, thickness, std::max(0, r.h - 2 * thickness)}, c);
    fill_rect(
        Rect{r.right() - thickness, r.y + thickness, thickness, std::max(0, r.h - 2 * thickness)},
        c);
}

void UiCanvas::fill_rounded_panel(Rect r, Color bg, Color border, int border_px) {
    fill_rect(r, bg);
    stroke_rect(r, border, border_px);
    if (r.w > 6 && r.h > 6) {
        stroke_rect(Rect{r.x + border_px, r.y + border_px, r.w - 2 * border_px,
                         r.h - 2 * border_px},
                    Color{255, 240, 200, 48}, 1);
    }
}

void UiCanvas::draw_parchment_panel(Rect r, std::string_view title) {
    // Drop shadow: draw only the visible right & bottom strips outside the opaque panel body
    // (bit-identical to a full offset shadow rect while skipping ~98% of wasted alpha blends).
    const Color shadow_col{0, 0, 0, 110};
    if (r.h > 6) {
        fill_rect(Rect{r.right(), r.y + 6, 5, r.h - 6}, shadow_col);
    }
    if (r.w > 0) {
        fill_rect(Rect{r.x + 5, r.bottom(), r.w, 6}, shadow_col);
    }
    // Timber outer frame + brass trim + warm parchment body
    fill_rect(r, theme::kTimberDark);
    stroke_rect(r, theme::kGoldBorder, 2);
    const Rect inner{r.x + 4, r.y + 4, r.w - 8, r.h - 8};
    fill_gradient_v(inner, theme::kParchment, theme::kParchmentDark);
    stroke_rect(inner, theme::kTimberLight, 1);

    if (!title.empty()) {
        const Rect hdr{r.x + 4, r.y + 4, r.w - 8, 34};
        fill_gradient_v(hdr, theme::kTimberLight, theme::kTimberDark);
        fill_rect(Rect{hdr.x, hdr.bottom() - 2, hdr.w, 2}, theme::kGoldBorder);
        draw_text_centered(hdr, tr(title), theme::kGoldBright, 1, /*shadow=*/true);
    }
}

void UiCanvas::draw_timber_bar(Rect r) {
    fill_gradient_v(r, theme::kTimberMid, theme::kTimberDark);
    stroke_rect(r, theme::kGoldBorder, 1);
}

void UiCanvas::draw_divider(int x, int y, int w, Color c) {
    fill_rect(Rect{x, y, w, 1}, c);
    fill_rect(Rect{x, y + 1, w, 1}, Color{255, 248, 232, 96});
}

void UiCanvas::draw_line(int x0, int y0, int x1, int y1, Color c) {
    int dx = std::abs(x1 - x0);
    int sx = x0 < x1 ? 1 : -1;
    int dy = -std::abs(y1 - y0);
    int sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        if (zoom_ == 1.0f) {
            blend_pixel(x0, y0, c);
        } else {
            fill_rect(Rect{x0, y0, 1, 1}, c);
        }
        if (x0 == x1 && y0 == y1) {
            break;
        }
        const int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

void UiCanvas::draw_sparkline(Rect r, std::span<const float> values, Color line_col,
                              Color fill_col) {
    fill_rect(r, Color{226, 214, 186, 255});
    stroke_rect(r, theme::kTimberLight, 1);
    if (values.size() < 2u || r.w < 6 || r.h < 6) {
        return;
    }
    float mn = values[0], mx = values[0];
    for (const float v : values) {
        mn = std::min(mn, v);
        mx = std::max(mx, v);
    }
    const float span = (mx - mn > 1e-4f) ? (mx - mn) : 1.0f;
    const int inner_x = r.x + 2;
    const int inner_y = r.y + 2;
    const int inner_w = r.w - 4;
    const int inner_h = r.h - 4;
    auto px_of = [&](std::size_t i) -> int {
        return inner_x +
               static_cast<int>((i * static_cast<std::size_t>(inner_w - 1)) / (values.size() - 1u));
    };
    auto py_of = [&](float v) -> int {
        const float frac = std::clamp((v - mn) / span, 0.0f, 1.0f);
        return inner_y + inner_h - 1 - static_cast<int>(frac * static_cast<float>(inner_h - 1));
    };
    if (fill_col.a > 0) {
        const int bar_w = std::max(1, inner_w / static_cast<int>(values.size()) + 1);
        for (std::size_t i = 0; i < values.size(); ++i) {
            const int px = px_of(i);
            const int py = py_of(values[i]);
            const int clamped_w = std::min(bar_w, std::max(0, inner_x + inner_w - px));
            if (clamped_w > 0) {
                fill_rect(Rect{px, py, clamped_w, std::max(1, inner_y + inner_h - py)}, fill_col);
            }
        }
    }
    for (std::size_t i = 1; i < values.size(); ++i) {
        draw_line(px_of(i - 1), py_of(values[i - 1]), px_of(i), py_of(values[i]), line_col);
    }
}

void UiCanvas::draw_progress_bar(Rect r, float frac, Color fill, Color bg) {
    fill_rect(r, bg);
    const int fw = static_cast<int>(
        std::lround(std::clamp(frac, 0.0f, 1.0f) * static_cast<float>(r.w - 2)));
    if (fw > 0) {
        fill_rect(Rect{r.x + 1, r.y + 1, fw, std::max(0, r.h - 2)}, fill);
    }
    stroke_rect(r, theme::kGoldBorder, 1);
}

void UiCanvas::copy_opaque_rgba(const assets::Rgba& src) {
    if (src.width == target_.width && src.height == target_.height &&
        src.pixels.size() == target_.pixels.size()) {
        std::memcpy(target_.pixels.data(), src.pixels.data(), src.pixels.size());
        mark_dirty_y(0, static_cast<int>(target_.height));
        return;
    }
    blit_rgba(0, 0, src);
}

void UiCanvas::blit_rgba(int x, int y, const assets::Rgba& src) {
    if (zoom_ != 1.0f) {
        blit_rgba_scaled(Rect{x, y, static_cast<int>(src.width), static_cast<int>(src.height)}, src);
        return;
    }
    for (std::uint32_t sy = 0; sy < src.height; ++sy) {
        for (std::uint32_t sx = 0; sx < src.width; ++sx) {
            const std::uint8_t* p = &src.pixels[(sy * src.width + sx) * 4];
            if (p[3] != 0) {
                blend_pixel(x + static_cast<int>(sx), y + static_cast<int>(sy),
                            Color{p[0], p[1], p[2], p[3]});
            }
        }
    }
}

void UiCanvas::blit_rgba_scaled(Rect units, const assets::Rgba& src) {
    const Rect dst = to_pixels(units);
    if (dst.w <= 0 || dst.h <= 0 || src.width == 0 || src.height == 0 ||
        src.pixels.size() < static_cast<std::size_t>(src.width) * src.height * 4u) {
        return;
    }
    // Box-averaged downscale (crisp icons without aliasing) for native 42..50px UI sprites.
    const float sx_step = static_cast<float>(src.width) / static_cast<float>(dst.w);
    const float sy_step = static_cast<float>(src.height) / static_cast<float>(dst.h);
    for (int dy = 0; dy < dst.h; ++dy) {
        const int y0 = std::clamp(static_cast<int>(static_cast<float>(dy) * sy_step), 0,
                                  static_cast<int>(src.height) - 1);
        const int y1 =
            std::clamp(static_cast<int>(std::ceil(static_cast<float>(dy + 1) * sy_step)), y0 + 1,
                       static_cast<int>(src.height));
        for (int dx = 0; dx < dst.w; ++dx) {
            const int x0 = std::clamp(static_cast<int>(static_cast<float>(dx) * sx_step), 0,
                                      static_cast<int>(src.width) - 1);
            const int x1 =
                std::clamp(static_cast<int>(std::ceil(static_cast<float>(dx + 1) * sx_step)),
                           x0 + 1, static_cast<int>(src.width));
            std::uint32_t r = 0, g = 0, b = 0, a = 0, cnt = 0;
            for (int sy = y0; sy < y1; ++sy) {
                for (int sx = x0; sx < x1; ++sx) {
                    const std::uint8_t* p =
                        &src.pixels[(static_cast<std::size_t>(sy) * src.width +
                                     static_cast<std::size_t>(sx)) *
                                    4u];
                    r += static_cast<std::uint32_t>(p[0]) * p[3];
                    g += static_cast<std::uint32_t>(p[1]) * p[3];
                    b += static_cast<std::uint32_t>(p[2]) * p[3];
                    a += p[3];
                    ++cnt;
                }
            }
            if (a > 0u && cnt > 0u) {
                const auto out_a = static_cast<std::uint8_t>(std::min<std::uint32_t>(255u, a / cnt));
                if (out_a > 8u) {
                    blend_pixel(dst.x + dx, dst.y + dy,
                                Color{static_cast<std::uint8_t>(r / a),
                                      static_cast<std::uint8_t>(g / a),
                                      static_cast<std::uint8_t>(b / a), out_a});
                }
            }
        }
    }
}

int UiCanvas::measure_text(std::string_view text, int font_scale) {
    const int sc = std::max(1, font_scale);
    int width = 0;
    while (!text.empty()) {
        next_glyph(text);
        width += 8 * sc;
    }
    return width;
}

void UiCanvas::draw_text(int x, int y, std::string_view text, Color c, int font_scale,
                         bool shadow) {
    const int sc = std::max(1, font_scale);
    int cx = x;
    const int y_off = 3 * sc; // vertically center 8px glyph inside 14px line box
    while (!text.empty()) {
        auto u = next_glyph(text);
        // Two spare rows above uppercase letters let us keep the normal baseline.
        // Lowercase vowels already have two blank rows at the top of the glyph.
        std::uint8_t mark = 0;
        const bool sharp_s = u == 0xDF;
        if (u >= 0xC0 && !sharp_s) {
            constexpr std::string_view bases =
                "AAAAAAECEEEEIIIIDNOOOOOxOUUUUYPs"
                "aaaaaaeceeeeiiiidnooooo/ouuuuypy";
            constexpr std::string_view marks =
                "`'^~:o  `'^:`'^: ~`'^~:  `'^:'  "
                "`'^~:o  `'^:`'^: ~`'^~:  `'^:' :";
            static_assert(bases.size() == 64 && marks.size() == 64);
            switch (marks[u - 0xC0]) {
            case ':': mark = 0x36; break;
            case '\'': mark = 0x18; break;
            case '`': mark = 0x0C; break;
            case '^': mark = 0x14; break;
            case '~': mark = 0x2A; break;
            case 'o': mark = 0x0C; break;
            }
            u = static_cast<std::uint8_t>(bases[u - 0xC0]);
        } else if (u >= 0x80 && !sharp_s) {
            switch (u) {
            case 0x91: case 0x92: u = '\''; break;
            case 0x93: case 0x94: case 0xAB: case 0xBB: u = '"'; break;
            case 0x96: case 0x97: u = '-'; break;
            case 0xA0: u = ' '; break;
            default: u = '?'; break;
            }
        }
        if ((u >= 0x20 && u <= 0x7E) || sharp_s) {
            constexpr std::uint8_t kSharpS[8] = {0x1E, 0x33, 0x33, 0x1B, 0x33, 0x33, 0x1B, 0x03};
            const auto& glyph = sharp_s ? kSharpS : kFont8x8[u - 0x20];
            const int mark_row = u >= 'a' ? 0 : -2;
            for (int row = mark ? mark_row : 0; row < 8; ++row) {
                const std::uint8_t bits = mark && row == mark_row ? mark : row < 0 ? 0 : glyph[row];
                if (bits == 0) {
                    continue;
                }
                for (int col = 0; col < 8; ++col) {
                    if ((bits & (1u << col)) != 0) {
                        const int px0 = cx + col * sc;
                        const int py0 = y + y_off + row * sc;
                        if (shadow) {
                            fill_rect(Rect{px0 + sc, py0 + sc, sc, sc}, Color{0, 0, 0, 185});
                        }
                        fill_rect(Rect{px0, py0, sc, sc}, c);
                    }
                }
            }
        }
        cx += 8 * sc;
    }
}

void UiCanvas::draw_text_centered(Rect r, std::string_view text, Color c, int font_scale,
                                  bool shadow) {
    const int tw = measure_text(text, font_scale);
    const int th = line_height(font_scale);
    draw_text(r.x + (r.w - tw) / 2, r.y + (r.h - th) / 2, text, c, font_scale, shadow);
}

bool UiCanvas::button(Rect r, std::string_view label, const UiInput& in, bool enabled, Color tint,
                      int font_scale) {
    const bool hovered = enabled && r.contains(in.mouse_x, in.mouse_y);
    const bool pressed = hovered && in.mouse_down;
    Color top = tint;
    if (!enabled) {
        top = theme::kButtonDisabled;
    } else if (pressed) {
        top = theme::kButtonActive;
    } else if (hovered) {
        top = Color{static_cast<std::uint8_t>(std::min(255, tint.r + 32)),
                    static_cast<std::uint8_t>(std::min(255, tint.g + 26)),
                    static_cast<std::uint8_t>(std::min(255, tint.b + 18)), tint.a};
    }
    const Color bot{static_cast<std::uint8_t>(top.r * 3 / 4),
                    static_cast<std::uint8_t>(top.g * 3 / 4),
                    static_cast<std::uint8_t>(top.b * 3 / 4), top.a};
    fill_gradient_v(r, top, bot);
    stroke_rect(r, enabled ? (hovered ? theme::kGoldBright : theme::kGoldBorder)
                           : theme::kTimberLight,
                hovered ? 2 : 1);
    draw_text_centered(r, tr(label), enabled ? theme::kCreamText : Color{206, 196, 178, 255},
                       font_scale, /*shadow=*/true);
    return enabled && hovered && in.mouse_clicked;
}

bool UiCanvas::tab_button(Rect r, std::string_view label, bool selected, const UiInput& in,
                          int font_scale) {
    const bool hovered = r.contains(in.mouse_x, in.mouse_y);
    const Color bg = selected ? theme::kParchment
                              : (hovered ? theme::kButtonHover : theme::kTimberMid);
    fill_rect(r, bg);
    stroke_rect(r, selected ? theme::kGoldBright : theme::kGoldBorder, selected ? 2 : 1);
    draw_text_centered(r, tr(label), selected ? theme::kInk : theme::kCreamText, font_scale,
                       /*shadow=*/!selected);
    return hovered && in.mouse_clicked;
}

bool UiCanvas::checkbox(Rect r, std::string_view label, bool& value, const UiInput& in,
                        int font_scale) {
    const bool hovered = r.contains(in.mouse_x, in.mouse_y);
    const Rect box{r.x, r.y + (r.h - 18) / 2, 18, 18};
    fill_rect(box, value ? theme::kAccentGreen : theme::kTimberDark);
    stroke_rect(box, hovered ? theme::kGoldBright : theme::kGoldBorder, 2);
    if (value) {
        draw_text_centered(box, "X", theme::kCreamText, 1, true);
    }
    draw_text(box.right() + 10, r.y + (r.h - line_height(font_scale)) / 2, tr(label), theme::kInk,
              font_scale, false);
    if (hovered && in.mouse_clicked) {
        value = !value;
        return true;
    }
    return false;
}

bool UiCanvas::slider(Rect r, std::string_view label, float& value, float min_v, float max_v,
                      const UiInput& in, std::string_view value_fmt) {
    const int label_w = std::min(r.w / 2, 190);
    draw_text(r.x, r.y + (r.h - 14) / 2, tr(label), theme::kInk, 1, false);
    const Rect track{r.x + label_w, r.y + r.h / 2 - 5, std::max(60, r.w - label_w - 64), 10};
    const float span = std::max(0.0001f, max_v - min_v);
    float frac = std::clamp((value - min_v) / span, 0.0f, 1.0f);
    fill_rect(track, theme::kTimberDark);
    fill_rect(Rect{track.x + 1, track.y + 1,
                   static_cast<int>(frac * static_cast<float>(track.w - 2)), track.h - 2},
              theme::kGoldBorder);
    stroke_rect(track, theme::kTimberLight, 1);

    const int knob_x = track.x + static_cast<int>(frac * static_cast<float>(track.w)) - 6;
    const Rect knob{knob_x, track.y - 4, 12, 18};
    fill_rect(knob, theme::kGoldBright);
    stroke_rect(knob, theme::kTimberDark, 1);

    char vbuf[32];
    if (!value_fmt.empty()) {
        std::snprintf(vbuf, sizeof(vbuf), "%.*s", static_cast<int>(value_fmt.size()),
                      value_fmt.data());
    } else {
        std::snprintf(vbuf, sizeof(vbuf), "%d%%", static_cast<int>(std::lround(frac * 100.0f)));
    }
    draw_text(track.right() + 10, r.y + (r.h - 14) / 2, vbuf, theme::kInk, 1, false);

    const Rect hit{track.x - 6, r.y, track.w + 12, r.h};
    if (hit.contains(in.mouse_x, in.mouse_y) && (in.mouse_down || in.mouse_clicked)) {
        const float nf =
            std::clamp(static_cast<float>(in.mouse_x - track.x) / static_cast<float>(track.w),
                       0.0f, 1.0f);
        const float nv = min_v + nf * span;
        if (std::fabs(nv - value) > 0.001f) {
            value = nv;
            return true;
        }
    }
    return false;
}

namespace {
/// Where the control of a labelled row begins.
int row_split(const Rect& r, std::string_view tlabel) {
    const int hi = std::min(r.w / 2, 190);
    const int lo = std::min(r.w * 34 / 100, hi);
    return std::clamp(UiCanvas::measure_text(tlabel) + 12, lo, hi);
}
} // namespace

bool UiCanvas::cycle_button(Rect r, std::string_view label, std::string_view current_val,
                            const UiInput& in) {
    const std::string_view tlabel = tr(label);
    const int split = row_split(r, tlabel);
    draw_text(r.x, r.y + (r.h - 14) / 2, tlabel, theme::kInk, 1, false);
    const Rect btn{r.x + split, r.y, r.w - split, r.h};
    return button(btn, current_val, in, true, theme::kButtonNorm, 1);
}

int UiCanvas::stepper(Rect r, std::string_view value, const UiInput& in, bool enabled) {
    constexpr int kArrowW = 48; // wide enough for a finger
    const bool back = button(Rect{r.x, r.y, kArrowW, r.h}, "<", in, enabled);
    const bool on = button(Rect{r.right() - kArrowW, r.y, kArrowW, r.h}, ">", in, enabled);
    const Rect box{r.x + kArrowW + 2, r.y, r.w - 2 * kArrowW - 4, r.h};
    fill_rect(box, theme::kParchmentDeep);
    stroke_rect(box, theme::kTimberLight, 1);
    draw_text_centered(box, tr(value), enabled ? theme::kInk : theme::kInkMuted);
    return back ? -1 : (on ? 1 : 0);
}

int UiCanvas::stepper_row(Rect r, std::string_view label, std::string_view value,
                          const UiInput& in) {
    const std::string_view tlabel = tr(label);
    const int split = row_split(r, tlabel);
    draw_text(r.x, r.y + (r.h - 14) / 2, tlabel, theme::kInk, 1, false);
    return stepper(Rect{r.x + split, r.y, r.w - split, r.h}, value, in);
}

bool UiCanvas::text_field(Rect r, std::string& value, std::string_view placeholder, bool& focused,
                          const UiInput& in, std::size_t max_len) {
    bool changed = false;
    const bool was_focused = focused;
    if (in.mouse_clicked) {
        focused = r.contains(in.mouse_x, in.mouse_y);
        if (focused && select_all_ != nullptr) {
            // Clicking into an unfocused field selects its text so Ctrl+V immediately replaces it;
            // clicking again while focused clears selection to edit at the end.
            *select_all_ = !was_focused && !value.empty();
        }
    }
    const auto is_all_sel = [&]() {
        return focused && select_all_ != nullptr && *select_all_ && !value.empty();
    };
    const auto clear_sel = [&]() {
        if (select_all_ != nullptr) {
            *select_all_ = false;
        }
    };
    if (focused) {
        typing_at_ = to_pixels(r);
        if (in.key_select_all && select_all_ != nullptr) {
            *select_all_ = !value.empty();
        }
        if (in.key_copy && !value.empty()) {
            copy_request_ = value;
        }
        if (in.key_cut && !value.empty()) {
            copy_request_ = value;
            value.clear();
            clear_sel();
            changed = true;
        }
        if (!in.paste_text.empty()) {
            std::string clean;
            clean.reserve(in.paste_text.size());
            for (char c : in.paste_text) {
                if (static_cast<unsigned char>(c) >= 0x20 &&
                    static_cast<unsigned char>(c) <= 0x7E) {
                    clean.push_back(c);
                }
            }
            while (!clean.empty() && clean.front() == ' ') {
                clean.erase(clean.begin());
            }
            while (!clean.empty() && clean.back() == ' ') {
                clean.pop_back();
            }
            if (!clean.empty()) {
                if (is_all_sel()) {
                    value.clear();
                    clear_sel();
                }
                for (char c : clean) {
                    if (value.size() < max_len) {
                        value.push_back(c);
                        changed = true;
                    }
                }
            }
        }
        for (char c : in.text_chars) {
            if (static_cast<unsigned char>(c) >= 0x20 && static_cast<unsigned char>(c) <= 0x7E) {
                if (is_all_sel()) {
                    value.clear();
                    clear_sel();
                }
                if (value.size() < max_len) {
                    value.push_back(c);
                    changed = true;
                }
            }
        }
        if ((in.key_backspace || in.key_delete) && !value.empty()) {
            if (is_all_sel()) {
                value.clear();
                clear_sel();
                changed = true;
            } else if (in.key_backspace) {
                value.pop_back();
                changed = true;
            }
        }
    }
    fill_rect(r, focused ? Color{252, 246, 230, 255} : Color{242, 232, 206, 255});
    stroke_rect(r, focused ? theme::kGoldBright : theme::kTimberLight, focused ? 2 : 1);
    const int avail_w = std::max(0, r.w - 16);
    auto fit_tail = [&](const std::string& src) -> std::string {
        if (measure_text(src, 1) <= avail_w) {
            return src;
        }
        std::size_t cut = 0;
        while (cut < src.size() && measure_text("..." + src.substr(cut), 1) > avail_w) {
            ++cut;
            while (cut < src.size() && (static_cast<unsigned char>(src[cut]) & 0xC0u) == 0x80u) {
                ++cut;
            }
        }
        return "..." + src.substr(cut);
    };
    auto fit_head = [&](const std::string& src) -> std::string {
        if (measure_text(src, 1) <= avail_w) {
            return src;
        }
        std::size_t len = src.size();
        while (len > 0 && measure_text(src.substr(0, len) + "...", 1) > avail_w) {
            --len;
            while (len > 0 && (static_cast<unsigned char>(src[len]) & 0xC0u) == 0x80u) {
                --len;
            }
        }
        return src.substr(0, len) + "...";
    };
    set_clip(Rect{r.x + 4, r.y + 2, std::max(0, r.w - 8), std::max(0, r.h - 4)});
    if (value.empty() && !focused) {
        draw_text(r.x + 8, r.y + (r.h - 14) / 2, tr(placeholder), theme::kInkMuted, 1, false);
    } else if (is_all_sel()) {
        const std::string shown = fit_head(value);
        const int tw = measure_text(shown, 1);
        const int ty = r.y + (r.h - 14) / 2;
        fill_rect(Rect{r.x + 6, ty - 2, std::min(std::max(0, r.w - 12), tw + 4), 18},
                  Color{44, 108, 168, 220});
        draw_text(r.x + 8, ty, shown, theme::kCreamText, 1, false);
    } else {
        std::string shown = value;
        if (focused) {
            shown.push_back('_');
            shown = fit_tail(shown);
        } else {
            shown = fit_head(shown);
        }
        draw_text(r.x + 8, r.y + (r.h - 14) / 2, shown, theme::kInk, 1, false);
    }
    clear_clip();
    return changed;
}

void UiCanvas::set_tooltip(Rect r, const UiInput& in, std::string text) {
    if (!text.empty() && r.contains(in.mouse_x, in.mouse_y)) {
        tooltip_text_ = std::move(text);
    }
}

void UiCanvas::draw_deferred_tooltip(const UiInput& in) {
    if (tooltip_text_.empty()) {
        return;
    }
    constexpr std::size_t kMaxChars = 54;
    std::vector<std::string> lines;
    std::size_t pos = 0;
    while (pos <= tooltip_text_.size()) {
        const std::size_t nl = tooltip_text_.find('\n', pos);
        const std::string_view raw =
            (nl == std::string::npos) ? std::string_view(tooltip_text_).substr(pos)
                                      : std::string_view(tooltip_text_).substr(pos, nl - pos);
        std::size_t start = 0;
        while (start < raw.size()) {
            std::size_t end = std::min(raw.size(), start + kMaxChars);
            if (end < raw.size()) {
                const std::size_t sp = raw.rfind(' ', end);
                if (sp != std::string_view::npos && sp > start) {
                    end = sp;
                }
            }
            lines.emplace_back(raw.substr(start, end - start));
            start = end;
            while (start < raw.size() && raw[start] == ' ') {
                ++start;
            }
        }
        if (nl == std::string::npos) {
            break;
        }
        pos = nl + 1;
    }
    tooltip_text_.clear();
    if (lines.empty()) {
        return;
    }
    int max_w = 0;
    for (const auto& l : lines) {
        max_w = std::max(max_w, measure_text(l, 1));
    }
    const int pad_x = 10;
    const int pad_y = 6;
    const int lh = line_height(1) + 2;
    const int box_w = max_w + pad_x * 2;
    const int box_h = static_cast<int>(lines.size()) * lh + pad_y * 2 - 2;
    int bx = in.mouse_x + 14;
    int by = in.mouse_y + 18;
    if (bx + box_w > width() - 6) {
        bx = std::max(6, in.mouse_x - box_w - 10);
    }
    if (by + box_h > height() - 6) {
        by = std::max(6, in.mouse_y - box_h - 10);
    }
    bx = std::clamp(bx, 6, std::max(6, width() - box_w - 6));
    by = std::clamp(by, 6, std::max(6, height() - box_h - 6));
    clear_clip();
    const Rect box{bx, by, box_w, box_h};
    fill_rect(Rect{box.x + 3, box.y + 3, box.w, box.h}, Color{0, 0, 0, 130});
    fill_rect(box, Color{28, 20, 14, 244});
    stroke_rect(box, theme::kGoldBorder, 1);
    int ty = box.y + pad_y;
    for (const auto& l : lines) {
        draw_text(box.x + pad_x, ty, l, theme::kCreamText, 1, /*shadow=*/true);
        ty += lh;
    }
}

void composite_rgba_over_xrgb(const assets::Rgba& overlay, std::uint32_t* xrgb, int dst_w,
                              int dst_h) {
    if (xrgb == nullptr || overlay.width == 0 || overlay.height == 0) {
        return;
    }
    const int cw = std::min(dst_w, static_cast<int>(overlay.width));
    const int ch = std::min(dst_h, static_cast<int>(overlay.height));
    for (int y = 0; y < ch; ++y) {
        const std::uint8_t* src =
            &overlay.pixels[static_cast<std::size_t>(y) * overlay.width * 4];
        std::uint32_t* dst = &xrgb[static_cast<std::size_t>(y) * static_cast<std::size_t>(dst_w)];
        for (int x = 0; x < cw; ++x) {
            const std::uint32_t a = src[3];
            if (a == 255) {
                dst[x] = (static_cast<std::uint32_t>(src[0]) << 16) |
                         (static_cast<std::uint32_t>(src[1]) << 8) |
                         static_cast<std::uint32_t>(src[2]);
            } else if (a > 0) {
                const std::uint32_t inv = 255u - a;
                const std::uint32_t dr = (dst[x] >> 16) & 0xFFu;
                const std::uint32_t dg = (dst[x] >> 8) & 0xFFu;
                const std::uint32_t db = dst[x] & 0xFFu;
                const std::uint32_t r = (src[0] * a + dr * inv + 127u) / 255u;
                const std::uint32_t g = (src[1] * a + dg * inv + 127u) / 255u;
                const std::uint32_t b = (src[2] * a + db * inv + 127u) / 255u;
                dst[x] = (r << 16) | (g << 8) | b;
            }
            src += 4;
        }
    }
}

} // namespace anno::ui
