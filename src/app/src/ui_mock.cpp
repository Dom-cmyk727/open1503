#include <cstring>
#include <algorithm>
#include <array>
#include <bit>
#include <fstream>
#include <future>
#include <map>
#include <memory>
#include <tuple>

#include <anno/app/balance_rows.hpp>
#include <anno/app/hud_tabs.hpp>
#include <anno/app/info_preview.hpp>
#include <anno/app/loader.hpp>
#include <anno/app/ui_mock.hpp>
#include <anno/assets/building.hpp>
#include <anno/assets/text.hpp>
#include <anno/formats/game_source.hpp>
#include <anno/formats/tex.hpp>
#include <anno/formats/text.hpp>
#include <anno/formats/zei.hpp>
#include <anno/render/iso.hpp>
#include <anno/ui/canvas.hpp>
#include <anno/ui/i18n.hpp>

namespace anno::app {

std::string format_building_display_name(std::uint32_t id, std::string name, bool is_german) {
    if (!is_german && !name.empty()) {
        std::size_t i = 0;
        bool first_word = true;
        while (i < name.size()) {
            while (i < name.size() && name[i] == ' ') {
                ++i;
            }
            const std::size_t start = i;
            while (i < name.size() && name[i] != ' ') {
                ++i;
            }
            if (start == i) {
                break;
            }
            const std::string_view word(name.data() + start, i - start);
            const bool minor =
                !first_word &&
                (word == "of" || word == "and" || word == "the" || word == "for" ||
                 word == "in" || word == "on" || word == "to" || word == "a");
            if (!minor) {
                const unsigned char ch = static_cast<unsigned char>(name[start]);
                if (ch >= 'a' && ch <= 'z') {
                    name[start] = static_cast<char>(ch - 'a' + 'A');
                }
            }
            first_word = false;
        }
    }
    if (id == 1380u) {
        return is_german ? "Aristokratenschloss" : "Aristocrat Palace";
    }
    switch (id) {
    case 1301u:
    case 1302u:
        name += " I";
        break;
    case 1303u:
    case 1304u:
        name += " II";
        break;
    case 1305u:
    case 1306u:
        name += " III";
        break;
    default:
        break;
    }
    return name;
}

OriginalTexte original_texte(const std::optional<formats::GameSource>& source,
                             const std::filesystem::path& game_dir, bool german) {
    OriginalTexte out;
    out.path = source ? source->texte_path() : game_dir / "Texte.dat";
    if (source && source->is_history_edition()) { // it has a folder per language
        formats::GameSource other = *source;
        other.language = german ? "Ger" : "Eng";
        std::error_code ec;
        if (const auto p = other.texte_path(); std::filesystem::is_regular_file(p, ec)) {
            out.path = p;
        }
    }
    const bool file_german = ui::detect_game_language({}, out.path) == ui::UiLanguage::German;
    out.translate = german && !file_german;
    out.german = german || file_german;
    return out;
}

std::map<std::uint32_t, std::string> original_building_names(const OriginalTexte& from) {
    std::map<std::uint32_t, std::string> out;
    std::ifstream in(from.path, std::ios::binary);
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in), {}};
    const auto texte = formats::text::Texte::parse(bytes);
    if (const auto* section = texte.section("ANLAGEN")) {
        for (const auto& line : section->lines) {
            if (const auto entry = formats::text::id_text(line)) {
                std::string raw(reinterpret_cast<const char*>(entry->second.data()),
                                entry->second.size());
                if (from.translate) {
                    raw = ui::original_text(raw);
                }
                out.try_emplace(entry->first, format_building_display_name(
                                                  entry->first, std::move(raw), from.german));
            }
        }
    }
    return out;
}

namespace {

std::optional<std::vector<std::uint8_t>> read_binary(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return std::nullopt;
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
    return bytes;
}

/// A parsed `.tex` file plus the raw bytes it was parsed from: `formats::tex::Texture::body` and
/// `Palette::entries` are `Bytes` (`std::span<const std::uint8_t>`, non-owning) spans *into that
/// buffer* (bytes.hpp, formats' zero-copy parsing convention), so the buffer must outlive the
/// parsed `TexFile` - keeping only the `TexFile` here (and letting the read buffer fall out of
/// scope) would leave every span inside it dangling.
struct LoadedTex {
    std::vector<std::uint8_t> bytes;
    formats::tex::TexFile file;
};

/// A parsed `.zei` font plus the raw bytes it was parsed from - the same non-owning-`Bytes`
/// lifetime rule as LoadedTex above (`formats::zei::Glyph::data` spans into this buffer).
struct LoadedFont {
    std::vector<std::uint8_t> bytes;
    formats::zei::CharSet charset;
};

/// Caches a parsed `.tex` file (bytes and all, see LoadedTex) and a parsed `.zei` font (see
/// LoadedFont), mirroring `tools/ui_layout.py`'s `_tex_bank`/`_TEX_CACHE` (several elements of the
/// same screen share a file, e.g. every `fenster.tex` id). `compose_screen` and the standalone
/// `anno_ui_mock` tool each construct one locally for the lifetime of a single call/process;
/// `UiTexCache` (ui_mock.hpp) wraps the same class as `Impl` so `draw_live_screen_xrgb`'s
/// live-window caller can keep one across frames (ADR 0004 "Atlases": no re-decode per frame,
/// textures and fonts alike).
class TexCache {
  public:
    explicit TexCache(std::filesystem::path game_dir) : game_dir_(std::move(game_dir)) {
        if (auto opened = formats::GameSource::open(game_dir_); opened.ok()) {
            gs_ = std::move(opened).value();
        }
    }

    /// Decodes texture `tid` of `rel_path` (game-dir-relative, forward slashes per data/ui/
    /// convention) to RGBA, or nullptr when the file or the id is missing. Decoded once and kept
    /// (UI-WINDOW-1 fix round R2: the live window draws the same sprites every frame; decoding
    /// them each time made the tab panels' big backgrounds cost milliseconds per frame).
    const assets::Rgba* decode(const std::string& rel_path, int tid) {
        const auto key = std::make_pair(rel_path, tid);
        if (const auto it = decoded_.find(key); it != decoded_.end())
            return it->second ? &*it->second : nullptr;
        const int actual_tid = gs_ ? gs_->remap_gog_ui_tex_id(rel_path, tid) : tid;
        std::optional<assets::Rgba> out;
        if (const formats::tex::TexFile* file = file_of(rel_path)) {
            for (const auto& t : file->textures) {
                if (t.id == static_cast<std::uint32_t>(actual_tid)) {
                    if (auto rgba = assets::to_rgba(*file, t); rgba.ok())
                        out = std::move(rgba).value();
                    break;
                }
            }
        }
        const auto emplaced = decoded_.emplace(key, std::move(out)).first;
        return emplaced->second ? &*emplaced->second : nullptr;
    }

    const assets::Rgba* decode_he_option_settings() {
        if (!gs_ || !gs_->is_history_edition()) {
            return nullptr;
        }
        const auto key = std::make_pair(std::string("toolgfx/fenster.tex#he_root"), 1492);
        if (const auto it = decoded_.find(key); it != decoded_.end()) {
            return it->second ? &*it->second : nullptr;
        }
        // Root HE ToolGfx/fenster.tex carries the 6 extra HE textures (including
        // OPTION_GAMESETTINGS at raw id 1492, 62x51), whereas Languages/<lang>/ToolGfx/fenster.tex
        // has the unshifted 1606-texture GOG layout where raw id 1492 is OPTION_EXIT.
        const formats::tex::TexFile* file = nullptr;
        if (!gs_->he_fenster_localized) {
            file = file_of("toolgfx/fenster.tex");
        } else {
            static const std::string kRootKey = "__he_root_fenster__";
            auto it = files_.find(kRootKey);
            if (it == files_.end()) {
                std::filesystem::path root_p = gs_->root / "ToolGfx" / "fenster.tex";
                std::error_code ec;
                if (!std::filesystem::is_regular_file(root_p, ec)) {
                    root_p = gs_->root / "toolgfx" / "fenster.tex";
                }
                it = files_.emplace(kRootKey, load_tex(root_p)).first;
            }
            file = it->second ? &it->second->file : nullptr;
        }
        std::optional<assets::Rgba> out;
        if (file != nullptr && file->textures.size() > 1606u) {
            for (const auto& t : file->textures) {
                if (t.id == 1492u) {
                    if (auto rgba = assets::to_rgba(*file, t); rgba.ok()) {
                        out = std::move(rgba).value();
                    }
                    break;
                }
            }
        }
        const auto emplaced = decoded_.emplace(key, std::move(out)).first;
        return emplaced->second ? &*emplaced->second : nullptr;
    }

    /// The parsed font at `rel_path` (game-dir-relative), or nullptr when the file is missing or
    /// does not parse as a `.zei` CHARSET.
    const formats::zei::CharSet* font(const std::string& rel_path) {
        const auto it = fonts_.find(rel_path);
        if (it != fonts_.end())
            return it->second ? &it->second->charset : nullptr;
        std::filesystem::path resolved;
        if (gs_) {
            resolved = gs_->resolve_relative(rel_path);
        } else {
            std::filesystem::path p = rel_path;
            p.make_preferred();
            resolved = game_dir_ / p;
        }
        auto bytes = read_binary(resolved);
        if (!bytes) {
            fonts_.emplace(rel_path, std::nullopt);
            return nullptr;
        }
        auto parsed = formats::zei::CharSet::parse(*bytes);
        if (!parsed.ok()) {
            fonts_.emplace(rel_path, std::nullopt);
            return nullptr;
        }
        const auto emplaced =
            fonts_.emplace(rel_path, LoadedFont{std::move(*bytes), std::move(parsed).value()})
                .first;
        return &emplaced->second->charset;
    }

    /// UI-INFO-1: the `[ANLAGEN]` name of Anlagen id `id` in `Texte.dat` (`<id>:<name>`, the
    /// first line of that id; docs/formats/data-text.md), or nullptr when the file, the section
    /// or the id is missing. Texte.dat is read once and kept (raw Windows-1252 bytes, the
    /// encoding `.zei` codes use).
    const std::string* anlagen_name(std::uint32_t id) {
        const bool de = ui::is_german();
        auto& names = names_[de ? 1 : 0];
        if (!names) {
            names = original_building_names(original_texte(gs_, game_dir_, de));
        }
        const auto it = names->find(id);
        return it != names->end() ? &it->second : nullptr;
    }

    /// UI-PLANK-1: line `index` (0-based) of `Texte.dat` section `section` (raw Windows-1252
    /// bytes, as `.zei` codes use them), or nullptr when the file, the section or the line is
    /// missing. Each section is read once and kept.
    const std::string* text_line(const std::string& section, std::size_t index) {
        const auto key = std::pair{section, ui::is_german()};
        auto it = sections_.find(key);
        if (it == sections_.end()) {
            std::vector<std::string> lines;
            const OriginalTexte from = original_texte(gs_, game_dir_, key.second);
            if (auto bytes = read_binary(from.path)) {
                const auto texte = formats::text::Texte::parse(*bytes);
                if (const auto* s = texte.section(section)) {
                    for (const auto& line : s->lines) {
                        std::string text(reinterpret_cast<const char*>(line.data()), line.size());
                        lines.push_back(from.translate ? ui::original_text(text) : std::move(text));
                    }
                }
            }
            it = sections_.emplace(key, std::move(lines)).first;
        }
        return index < it->second.size() ? &it->second[index] : nullptr;
    }

    /// UI-INFO-1, UI-INFO-2: the decoded preview sprite of Anlagen id `id` at `rotation`
    /// (sprite set 0, zoom group 0, assets::building::to_rgba), cached per (id, rotation);
    /// nullptr when the entry has none. The frame is the first animation step of rotation block
    /// `rotation`: render::frame_index at time 0, phase 0 - the frame the map draws a building
    /// of that rotation with ("Frame"), so the preview and the map ghost
    /// cannot disagree; rotation 0 is frame 0, as before. Evidence: the GOG preview shows block
    /// (cursor turn) ( passes (view turn + cursor property 5) & 3 to the
    /// object draw; Wine runner shots u2_2520_R1..R4 exact). The
    /// cache assumes one `anlagen` file per session (the scene's). UI-INFO-2b: with the frame's
    /// anchor, which places it in the composed picture.
    /// UI-INFO-2d: `set` picks the entry's sprite set (0 = the building, as before).
    const info_preview::Sprite* preview_sprite(std::uint32_t id, std::uint8_t rotation,
                                               const formats::anlagen::AnlagenFile& anlagen,
                                               std::size_t set_index = 0) {
        const auto key = std::tuple{id, rotation, set_index};
        const auto it = previews_.find(key);
        if (it != previews_.end())
            return it->second ? &it->second->sprite : nullptr;
        std::optional<DecodedSprite> decoded;
        if (const auto* entry = anlagen.entry(id);
            entry != nullptr && set_index < entry->gfx.size()) {
            const auto& gfx = entry->gfx[set_index];
            for (const auto& set : gfx.frame_sets) {
                if (set.group != 0)
                    continue;
                if (!set.frames.empty()) {
                    const std::size_t k = render::frame_index(
                        set.frames.size(), render::animation(gfx), rotation, 0, 0);
                    if (k < set.frames.size()) {
                        auto r =
                            assets::building::to_rgba(anlagen, *entry, 0, set.frames[k], player_rgb_);
                        if (r.ok()) {
                            decoded.emplace();
                            decoded->image = std::make_unique<assets::Rgba>(std::move(r).value());
                            decoded->sprite = {decoded->image.get(), set.frames[k].anchor_x,
                                               set.frames[k].anchor_y};
                        }
                    }
                }
                break;
            }
        }
        const auto emplaced = previews_.emplace(key, std::move(decoded)).first;
        return emplaced->second ? &emplaced->second->sprite : nullptr;
    }

    /// Starts reading figure_frames(figure)'s figure on a worker thread: ~90 ms of figure volume
    /// reads the first placement info panel would otherwise wait for on the window thread.
    void prefetch_figure(std::uint16_t figure) {
        if (figures_.count(figure) == 0 && figure_jobs_.count(figure) == 0)
            figure_jobs_.emplace(figure, std::async(std::launch::async, [dir = game_dir_, figure] {
                                     return load_figure_facings(dir, figure, kMostDirections,
                                                                std::nullopt);
                                 }));
    }

    /// UI-INFO-2b: FigurenHeader entry `figure`'s sprite set 0, zoom group 0, one sprite per frame
    /// (the entrance arrows' figure, data/ui/hud.txt `info_preview_arrows figure`), read once;
    /// empty when the entry or its frames are missing.
    const std::vector<info_preview::Sprite>& figure_frames(std::uint16_t figure) {
        const auto it = figures_.find(figure);
        if (it != figures_.end())
            return it->second->sprites;
        auto loaded = std::make_unique<LoadedFigure>();
        auto job = figure_jobs_.extract(figure);
        auto facings = job ? job.mapped().get()
                           : load_figure_facings(game_dir_, figure, kMostDirections, std::nullopt);
        if (facings.ok()) {
            loaded->facings = std::move(facings).value();
            for (const auto& f : loaded->facings.facings) {
                if (f.frames.empty() || !f.frames.front() || !f.frames.front()->image)
                    break;
                const auto& d = *f.frames.front();
                // facings[k] is frame k mod n: stop where the frames repeat.
                if (d.index != loaded->sprites.size())
                    break;
                loaded->sprites.push_back({d.image.get(), d.frame.anchor_x, d.frame.anchor_y});
            }
        }
        return figures_.emplace(figure, std::move(loaded)).first->second->sprites;
    }

    /// UI-INFO-2b: the composed picture of Anlagen id `id` at `rotation` (info_preview::compose:
    /// the building and, with `arrow_figure`, its CONPO2 entrance arrows), cached per (id,
    /// rotation); nullptr without a building frame at every turn.
    const assets::Rgba* preview_canvas(std::uint32_t id, std::uint8_t rotation,
                                       const formats::anlagen::AnlagenFile& anlagen,
                                       std::optional<std::uint16_t> arrow_figure) {
        const auto key = std::tuple{id, rotation, arrow_figure.value_or(std::uint16_t{0})};
        const auto it = canvases_.find(key);
        if (it != canvases_.end())
            return it->second ? &*it->second : nullptr;
        info_preview::Input in;
        const auto* entry = anlagen.entry(id);
        if (const auto fp = anlagen.footprint(id)) {
            in.w = fp->first;
            in.h = fp->second;
        }
        bool complete = entry != nullptr;
        for (std::uint8_t r = 0; r < 4 && complete; ++r) {
            const info_preview::Sprite* s = preview_sprite(id, r, anlagen);
            if (s == nullptr)
                complete = false;
            else
                in.building.push_back(*s);
        }
        // UI-INFO-2d (OQ-712): the further sprite sets, up to the type's set slots.
        if (complete) {
            in.building_animated = set_animated(entry->gfx.front());
            in.sets.resize(4);
            const std::size_t n = std::min(entry->gfx.size(), kSetSlots);
            for (std::size_t i = 1; i < n; ++i) {
                const auto& gfx = entry->gfx[i];
                const auto offset = set_offset(gfx);
                for (std::uint8_t r = 0; r < 4; ++r) {
                    if (const info_preview::Sprite* s = preview_sprite(id, r, anlagen, i)) {
                        in.sets[r].push_back(info_preview::SetPart{*s, offset[0], offset[1],
                                                                   offset[2], set_animated(gfx)});
                    }
                }
            }
        }
        if (complete && arrow_figure) {
            if (const auto record = entry->record("OBJECTPOS")) {
                // A malformed record draws no arrows (none in the GOG file: objectpos corpus).
                if (const auto objectpos = formats::objectpos::ObjectPos::parse(*record);
                    objectpos.ok())
                    in.arrows = info_preview::entrance_arrows(objectpos.value());
            }
            if (!in.arrows.empty())
                in.arrow_frames = figure_frames(*arrow_figure);
        }
        std::optional<assets::Rgba> canvas;
        if (complete)
            canvas = info_preview::compose(in, rotation);
        const auto emplaced = canvases_.emplace(key, std::move(canvas)).first;
        return emplaced->second ? &*emplaced->second : nullptr;
    }

  private:
    /// The type's sprite-set slots (+0x244, 4 of 16 bytes):
    /// the original's own count, kept here because it bounds what the picture composes.
    static constexpr std::size_t kSetSlots = 4;

    /// A sprite set's offset from the footprint centre: the set prefix's f32 at bytes 4, 8, 12
    /// (x, height, y in tiles); zero for a shorter prefix. Measured, not read from the loader
    /// (OQ-750): it beats every other order on the GOG shots.
    static std::array<double, 3> set_offset(const formats::figuren::GfxSet& gfx) {
        std::array<double, 3> out{};
        if (gfx.prefix.size() >= 16) {
            for (std::size_t k = 0; k < 3; ++k)
                out[k] = static_cast<double>(
                    std::bit_cast<float>(formats::u32_le(gfx.prefix, 4 + 4 * k)));
        }
        return out;
    }

    /// Whether a sprite set is drawn in the animated list (type slot 0xa4): its display object is
    /// a tHausAnim (prefix byte 2 = 9, or 10 for water; AnnoDisplay.dll factory)
    /// whose slot 0x60 returns a non-zero frame time (ANIM bytes 4..5).
    static bool set_animated(const formats::figuren::GfxSet& gfx) {
        const bool anim_kind = gfx.prefix.size() > 2 && (gfx.prefix[2] == 9 || gfx.prefix[2] == 10);
        return anim_kind && render::animation(gfx).second != 0;
    }

    struct DecodedSprite {
        std::unique_ptr<assets::Rgba> image;
        info_preview::Sprite sprite;
    };
    // 16: the most view directions the original's figure frame rule has (dir16 with shift 0,
    // info_preview::arrow_frame), so a figure of up to 16 frames is read whole.
    static constexpr std::uint32_t kMostDirections = 16;
    struct LoadedFigure {
        assets::unit::FacingSprites facings;
        std::vector<info_preview::Sprite> sprites;
    };

    std::filesystem::path resolve(const std::string& rel_path) const {
        if (gs_)
            return gs_->resolve_relative(rel_path);
        std::filesystem::path p = rel_path;
        p.make_preferred();
        return game_dir_ / p;
    }

    static std::optional<LoadedTex> load_tex(const std::filesystem::path& resolved) {
        auto bytes = read_binary(resolved);
        if (!bytes)
            return std::nullopt;
        auto parsed = formats::tex::TexFile::parse(*bytes);
        if (!parsed.ok())
            return std::nullopt;
        return LoadedTex{std::move(*bytes), std::move(parsed).value()};
    }

  public:
    /// Starts reading and parsing `rel_path` on a worker thread (fenster.tex is 12 MB: ~60-140 ms
    /// the first in-game HUD frame would otherwise spend on the window thread).
    void prefetch_file(const std::string& rel_path) {
        if (files_.count(rel_path) == 0 && file_jobs_.count(rel_path) == 0)
            file_jobs_.emplace(rel_path, std::async(std::launch::async, load_tex, resolve(rel_path)));
    }
    void set_player_colour(std::optional<assets::figure::Rgb> rgb) {
        if (player_rgb_ == rgb) {
            return;
        }
        player_rgb_ = rgb;
        previews_.clear();
        canvases_.clear();
    }

  private:
    const formats::tex::TexFile* file_of(const std::string& rel_path) {
        auto it = files_.find(rel_path);
        if (it == files_.end()) {
            auto job = file_jobs_.extract(rel_path);
            it = files_.emplace(rel_path, job ? job.mapped().get() : load_tex(resolve(rel_path)))
                     .first;
        }
        return it->second ? &it->second->file : nullptr;
    }

    std::filesystem::path game_dir_;
    std::optional<formats::GameSource> gs_;
    std::map<std::string, std::optional<LoadedTex>> files_;
    std::map<std::string, std::future<std::optional<LoadedTex>>> file_jobs_;
    std::map<std::string, std::optional<LoadedFont>> fonts_;
    /// In English and in German.
    std::array<std::optional<std::map<std::uint32_t, std::string>>, 2> names_;
    std::map<std::pair<std::string, bool>, std::vector<std::string>> sections_;
    std::map<std::tuple<std::uint32_t, std::uint8_t, std::size_t>, std::optional<DecodedSprite>>
        previews_;
    std::optional<assets::figure::Rgb> player_rgb_;
    std::map<std::uint16_t, std::unique_ptr<LoadedFigure>> figures_;
    std::map<std::uint16_t,
             std::future<formats::Result<assets::unit::FacingSprites, std::string>>>
        figure_jobs_;
    std::map<std::tuple<std::uint32_t, std::uint8_t, std::uint16_t>, std::optional<assets::Rgba>>
        canvases_;
    std::map<std::pair<std::string, int>, std::optional<assets::Rgba>> decoded_;
};

/// `tools/ui_layout.py blit_rgba`: skips transparent source pixels, clips to the canvas, writes
/// RGB only (the canvas's own alpha stays 255 throughout - compose_screen's output has no alpha).
void blit(assets::Rgba& dst, const assets::Rgba& sprite, int x, int y) {
    for (int sy = 0; sy < sprite.height; ++sy) {
        const int dy = y + sy;
        if (dy < 0 || dy >= dst.height)
            continue;
        const std::size_t srow = static_cast<std::size_t>(sy) * sprite.width * 4;
        const std::size_t drow = static_cast<std::size_t>(dy) * dst.width * 4;
        for (int sx = 0; sx < sprite.width; ++sx) {
            const std::size_t so = srow + static_cast<std::size_t>(sx) * 4;
            if (sprite.pixels[so + 3] == 0)
                continue;
            const int dx = x + sx;
            if (dx < 0 || dx >= dst.width)
                continue;
            const std::size_t d = drow + static_cast<std::size_t>(dx) * 4;
            dst.pixels[d] = sprite.pixels[so];
            dst.pixels[d + 1] = sprite.pixels[so + 1];
            dst.pixels[d + 2] = sprite.pixels[so + 2];
        }
    }
}

/// Like `blit`, but onto a canvas that starts fully transparent (every byte 0) and must track its
/// own alpha correctly rather than rely on the destination already being opaque everywhere (the
/// GPU overlay texture, R1's GPU path - the canvas is composited *over* the live GPU frame by the
/// shader, so a pixel this function never touches must read back alpha 0, not a stray opaque
/// black). A source pixel skips at alpha 0 (unchanged from `blit`); at alpha 255 it is a straight
/// overwrite (chrome sprites are always fully opaque or fully transparent, never partial); a
/// partial alpha (a glyph's own anti-aliased edge, `assets::render_text`) composites with the
/// standard Porter-Duff "over" against whatever (if anything) is already there, so two adjacent
/// partially-transparent writes blend correctly instead of one silently overwriting the other.
/// draw_live_screen_rgba_into's `only`, for the drawing below it; empty = the whole canvas.
thread_local std::span<const UiClip> t_clips;

bool clipped_out(int x, int y) {
    return !t_clips.empty() &&
           std::none_of(t_clips.begin(), t_clips.end(), [&](const UiClip& c) { return c.has(x, y); });
}

void blit_rgba_over_within(assets::Rgba& dst, const assets::Rgba& sprite, int x, int y,
                           const UiClip& clip) {
    const int sx0 = std::max(0, std::max(clip.x0, 0) - x);
    const int sx1 = std::min(int{sprite.width}, std::min(clip.x1, int{dst.width}) - x);
    const int sy0 = std::max(0, std::max(clip.y0, 0) - y);
    const int sy1 = std::min(int{sprite.height}, std::min(clip.y1, int{dst.height}) - y);
    for (int sy = sy0; sy < sy1; ++sy) {
        const std::uint8_t* s = sprite.pixels.data() +
                                (static_cast<std::size_t>(sy) * sprite.width +
                                 static_cast<std::size_t>(sx0)) * 4;
        std::uint8_t* d = dst.pixels.data() + (static_cast<std::size_t>(y + sy) * dst.width +
                                               static_cast<std::size_t>(x + sx0)) * 4;
        for (int sx = sx0; sx < sx1; ++sx, s += 4, d += 4) {
            const unsigned sa = s[3];
            if (sa == 0)
                continue;
            const unsigned da = d[3];
            if (sa == 255 || da == 0) {
                std::memcpy(d, s, 4);
                continue;
            }
            const unsigned out_a = sa + da * (255 - sa) / 255;
            for (std::size_t c = 0; c < 3; ++c) {
                const unsigned v =
                    (s[c] * sa + d[c] * da * (255 - sa) / 255) / std::max(out_a, 1U);
                d[c] = static_cast<std::uint8_t>(v);
            }
            d[3] = static_cast<std::uint8_t>(out_a);
        }
    }
}

void blit_rgba_over(assets::Rgba& dst, const assets::Rgba& sprite, int x, int y) {
    if (t_clips.empty()) {
        blit_rgba_over_within(dst, sprite, x, y, {0, 0, dst.width, dst.height});
        return;
    }
    for (const UiClip& clip : t_clips) {
        blit_rgba_over_within(dst, sprite, x, y, clip);
    }
}

/// A live element's sprite cut to the element's own `size` when the texture is larger (UI-INFO-1:
/// a gadget draws inside its own rectangle - INFOEXIT's texture is 33 x 38, its View.dll gadget
/// 33 x 35, and the GOG shots show the last three rows as panel,
/// section 2.5). Every other element's size equals its texture's, so nothing else changes.
assets::Rgba crop_to_element(const assets::Rgba& sprite, const UiElement& el) {
    if (!el.has_size || (el.size_w >= sprite.width && el.size_h >= sprite.height))
        return sprite;
    assets::Rgba out;
    out.width = static_cast<std::uint16_t>(std::min<unsigned>(el.size_w, sprite.width));
    out.height = static_cast<std::uint16_t>(std::min<unsigned>(el.size_h, sprite.height));
    out.pixels.resize(static_cast<std::size_t>(out.width) * out.height * 4);
    for (std::size_t y = 0; y < out.height; ++y) {
        std::copy_n(sprite.pixels.begin() + static_cast<std::ptrdiff_t>(y * sprite.width * 4),
                    static_cast<std::size_t>(out.width) * 4,
                    out.pixels.begin() + static_cast<std::ptrdiff_t>(y * out.width * 4));
    }
    return out;
}

/// `cell_icon_tex_id` (tools/ui_layout.py): record index i = row*4+col, three consecutive
/// textures per record (idle, hover, pressed).
int cell_icon_tex_id(int thumb_tex, int col, int row) {
    return thumb_tex + 3 * (row * 4 + col);
}

/// `blit`'s own semantic (skip transparent, clip, overwrite - never blended), packed into
/// viewer.cpp's `buffer_`/`blend_preview` XRGB convention (0x00RRGGBB per `std::uint32_t`)
/// instead of a 4-byte-per-pixel `assets::Rgba`.
void blit_xrgb(std::uint32_t* dst, int dst_w, int dst_h, const assets::Rgba& sprite, int x, int y) {
    for (int sy = 0; sy < sprite.height; ++sy) {
        const int dy = y + sy;
        if (dy < 0 || dy >= dst_h)
            continue;
        const std::size_t srow = static_cast<std::size_t>(sy) * sprite.width * 4;
        const std::size_t drow = static_cast<std::size_t>(dy) * static_cast<std::size_t>(dst_w);
        for (int sx = 0; sx < sprite.width; ++sx) {
            const std::size_t so = srow + static_cast<std::size_t>(sx) * 4;
            if (sprite.pixels[so + 3] == 0)
                continue;
            const int dx = x + sx;
            if (dx < 0 || dx >= dst_w)
                continue;
            const std::uint32_t r = sprite.pixels[so], g = sprite.pixels[so + 1],
                                b = sprite.pixels[so + 2];
            dst[drow + static_cast<std::size_t>(dx)] = (r << 16) | (g << 8) | b;
        }
    }
}

/// Like `blit_xrgb`, but alpha-blends instead of overwriting: `assets::render_text`'s glyph
/// pixels carry a real per-pixel alpha (the level-to-alpha mapping, anno/assets/text.hpp), unlike
/// chrome sprites' binary opaque-or-transparent pixels, so a straight overwrite would draw a hard
/// box around every glyph instead of letting it blend into whatever is already drawn under it
/// (the status bar's own graphic).
void blit_xrgb_alpha(std::uint32_t* dst, int dst_w, int dst_h, const assets::Rgba& sprite, int x,
                     int y) {
    for (int sy = 0; sy < sprite.height; ++sy) {
        const int dy = y + sy;
        if (dy < 0 || dy >= dst_h)
            continue;
        const std::size_t srow = static_cast<std::size_t>(sy) * sprite.width * 4;
        const std::size_t drow = static_cast<std::size_t>(dy) * static_cast<std::size_t>(dst_w);
        for (int sx = 0; sx < sprite.width; ++sx) {
            const std::size_t so = srow + static_cast<std::size_t>(sx) * 4;
            const unsigned alpha = sprite.pixels[so + 3];
            if (alpha == 0)
                continue;
            const int dx = x + sx;
            if (dx < 0 || dx >= dst_w)
                continue;
            const std::uint32_t existing = dst[drow + static_cast<std::size_t>(dx)];
            const unsigned dr = (existing >> 16) & 0xFF, dg = (existing >> 8) & 0xFF,
                           db = existing & 0xFF;
            const unsigned sr = sprite.pixels[so], sg = sprite.pixels[so + 1],
                           sb = sprite.pixels[so + 2];
            const unsigned r = (sr * alpha + dr * (255 - alpha)) / 255;
            const unsigned g = (sg * alpha + dg * (255 - alpha)) / 255;
            const unsigned b = (sb * alpha + db * (255 - alpha)) / 255;
            dst[drow + static_cast<std::size_t>(dx)] = (r << 16) | (g << 8) | b;
        }
    }
}

/// UI-INFO-1: the info panel's and status bar's text, painted with the colours the GOG/HE shots
/// show for the three `.zei` levels (hots, 0
/// differing pixels): level 1 white, level 2 black, level 3 (66, 61, 66) - all opaque.
constexpr std::array<std::array<std::uint8_t, 3>, 3> kInfoTextLevels = {
    {{255, 255, 255}, {0, 0, 0}, {66, 61, 66}}};

/// `text` in `font` as one opaque image, each level in its own kInfoTextLevels colour: three
/// render_text passes (one level each at alpha 255, the others at 0) merged - every glyph pixel
/// has exactly one level, so the passes never overlap. `level1` replaces level 1's white
/// (UI-TABS-1 stage B: the balance row's red, the text gadget's colour property 0x1c5;
/// ui.md 5.5).
assets::Rgba render_info_text(const formats::zei::CharSet& font, const std::string& text,
                              std::array<std::uint8_t, 3> level1 = kInfoTextLevels[0]) {
    assets::Rgba out;
    const auto bytes = ui::font_bytes(text);
    for (std::size_t level = 0; level < 3; ++level) {
        assets::TextStyle style;
        style.rgb = level == 0 ? level1 : kInfoTextLevels[level];
        style.level_alpha = {0, 0, 0};
        style.level_alpha[level] = 255;
        assets::Rgba pass = assets::render_text(font, bytes, style);
        if (level == 0) {
            out = std::move(pass);
            continue;
        }
        for (std::size_t i = 0; i + 3 < pass.pixels.size() && i + 3 < out.pixels.size(); i += 4) {
            if (pass.pixels[i + 3] != 0) {
                std::copy_n(pass.pixels.begin() + static_cast<std::ptrdiff_t>(i), 4,
                            out.pixels.begin() + static_cast<std::ptrdiff_t>(i));
            }
        }
    }
    return out;
}

/// Renders `text` in `font` with crisp black-outlined `.zei` levels and blits it onto the live
/// XRGB buffer at (x, y), top-left anchored - a no-op when `font` is null or `text` is empty.
void draw_text_xrgb(std::uint32_t* dst, int dst_w, int dst_h, const formats::zei::CharSet* font,
                    const std::string& text, int x, int y) {
    if (font == nullptr || text.empty())
        return;
    const assets::Rgba image = render_info_text(*font, text);
    blit_xrgb_alpha(dst, dst_w, dst_h, image, x, y);
}

/// `draw_text_xrgb`'s own contract, onto the R1 GPU-overlay canvas (`blit_rgba_over`) instead of
/// the live XRGB buffer.
void draw_text_rgba(assets::Rgba& dst, const formats::zei::CharSet* font, const std::string& text,
                    int x, int y, std::array<std::uint8_t, 3> fill = kInfoTextLevels[0]) {
    if (font == nullptr || text.empty())
        return;
    const assets::Rgba image = render_info_text(*font, text, fill);
    blit_rgba_over(dst, image, x, y);
}

/// Whether `type` is allowed per `eligibility` (ascending by id; nullptr or no entry: false -
/// never guessed open, matching ConstructionMenu::click's own rule).
bool live_allowed(const std::vector<std::pair<sim::TypeId, bool>>* eligibility, sim::TypeId type) {
    if (eligibility == nullptr)
        return false;
    const auto it =
        std::lower_bound(eligibility->begin(), eligibility->end(), type,
                         [](const auto& entry, sim::TypeId t) { return entry.first.v < t.v; });
    return it != eligibility->end() && it->first == type && it->second;
}

/// UI-INFO-1: the preview's drop shadow, (66, 65, 66) (RGB565 (8, 16, 8) expanded): the sprite's
/// own silhouette, drawn first at the `info_preview_shadow` offset.
constexpr std::array<std::uint8_t, 3> kPreviewShadow = {66, 65, 66};

/// A preview canvas larger than the `bw` x `bh` box, drawn at the original's size
/// (info_preview::scaled_size,; UI-INFO-2b) by nearest neighbour.
/// The sampling is the PLACEHOLDER (not evidence): the original's scaler is unknown - no tested
/// filter reproduces the scaled GOG previews (OQ-612). Every unproven step of the preview lives
/// here and only here, so it can be kept, gated or replaced on its own. Precondition: the canvas
/// does not fit the box.
assets::Rgba preview_placeholder_fit(const assets::Rgba& sprite, unsigned bw, unsigned bh) {
    const unsigned w = sprite.width, h = sprite.height;
    if (w == 0 || h == 0)
        return sprite;
    auto [nw, nh] = info_preview::scaled_size(w, h, bw, bh);
    nw = std::max(1U, nw);
    nh = std::max(1U, nh);
    assets::Rgba out;
    out.width = static_cast<std::uint16_t>(nw);
    out.height = static_cast<std::uint16_t>(nh);
    out.pixels.assign(static_cast<std::size_t>(nw) * nh * 4, 0);
    for (unsigned y = 0; y < nh; ++y) {
        const auto sy = static_cast<std::size_t>(static_cast<std::uint64_t>(y) * h / nh);
        for (unsigned x = 0; x < nw; ++x) {
            const auto sx = static_cast<std::size_t>(static_cast<std::uint64_t>(x) * w / nw);
            std::copy_n(sprite.pixels.begin() + static_cast<std::ptrdiff_t>((sy * w + sx) * 4), 4,
                        out.pixels.begin() + static_cast<std::ptrdiff_t>(
                                                 (static_cast<std::size_t>(y) * nw + x) * 4));
        }
    }
    return out;
}

/// `sprite` with every pixel outside the rectangle (`cx`, `cy`, `cw`, `ch`) made transparent,
/// when drawn at (`x`, `y`) (the preview gadget clips to its own box).
assets::Rgba clip_to(const assets::Rgba& sprite, int x, int y, int cx, int cy, int cw, int ch) {
    assets::Rgba out = sprite;
    for (int sy = 0; sy < sprite.height; ++sy) {
        for (int sx = 0; sx < sprite.width; ++sx) {
            const int dx = x + sx, dy = y + sy;
            if (dx < cx || dy < cy || dx >= cx + cw || dy >= cy + ch)
                out.pixels[(static_cast<std::size_t>(sy) * sprite.width +
                            static_cast<std::size_t>(sx)) *
                               4 +
                           3] = 0;
        }
    }
    return out;
}

/// UI-PLANK-1 ("Banner text"): the text on the construction panel's plank, the
/// open category's line of the element's `text_section` (GOG `TOOLTIP:BAUMENU_EX`; View.dll tab
/// handler takes the entry by tab index). The tab index is the category's
/// construction.txt `index` - 1. Empty when the element, its section, the category or the line is
/// missing; arming a building or the road leaves it (the handler is its only writer).
std::string plank_text_of(TexCache& cache, const HudLayout& hud,
                          const ConstructionLayout& construction, const std::string& category) {
    const UiElement* el = hud.element("plank_text");
    const ConstructionCategory* c = construction.category(category);
    if (el == nullptr || c == nullptr || c->index < 1)
        return {};
    const auto trimmed_line = [&](const std::string& section, std::size_t idx) -> std::string {
        if (section.empty()) {
            return {};
        }
        const std::string* raw = cache.text_line(section, idx);
        if (raw == nullptr) {
            return {};
        }
        const std::size_t first = raw->find_first_not_of(" \t\r\n");
        if (first == std::string::npos) {
            return {};
        }
        const std::size_t last = raw->find_last_not_of(" \t\r\n");
        return raw->substr(first, last - first + 1);
    };
    const std::size_t tab_idx = static_cast<std::size_t>(c->index - 1);
    if (std::string s = trimmed_line(el->text_section, tab_idx); !s.empty()) {
        return s;
    }
    if (std::string s = trimmed_line(el->fallback_text_section, tab_idx); !s.empty()) {
        return s;
    }
    if (std::string s = trimmed_line(c->tooltip_section, 0); !s.empty()) {
        return s;
    }
    return {};
}

/// UI-PAUSE-1/UI-PAUSE-2a: the fixed line of an element with `text_section` and `text_index` (the
/// pause box's "Pause!" and "Continue game", Texte.dat MESSAGEBOX 24 and 16), or empty.
std::string fixed_text_of(TexCache& cache, const HudLayout& hud, const char* element) {
    const UiElement* el = hud.element(element);
    if (el == nullptr || el->text_section.empty() || !el->text_index)
        return {};
    const std::string* line = cache.text_line(el->text_section, *el->text_index);
    return line != nullptr ? *line : std::string{};
}

/// A centred text box (hud.txt `align centre`): `text` in the element's font at
/// x = pos_x + size_w / 2 - text_w / 2, y = pos_y, through `blit`. Nothing when the element is
/// missing or incomplete, its font does not load, or `text` is empty.
template <typename Blit>
void draw_centred_text(TexCache& cache, const HudLayout& hud, const UiPlacement& placement,
                       const char* element, const std::string& text, Blit&& blit,
                       std::array<std::uint8_t, 3> level1 = kInfoTextLevels[0]) {
    const UiElement* el = hud.element(element);
    if (el == nullptr || !el->has_pos || !el->has_size || el->align != "centre" ||
        el->file.empty() || text.empty())
        return;
    const formats::zei::CharSet* font = cache.font(el->file);
    if (font == nullptr)
        return;
    const assets::Rgba image = render_info_text(*font, text, level1);
    const auto [bx, by] = placement.place(el->anchor, el->pos_x, el->pos_y);
    blit(image, centred_text_x(bx, el->size_w, image.width), by);
}

/// UI-INFO-1: everything the info panel draws for `info` over its chrome, through `blit` (an
/// opaque blit of an RGBA image at (x, y): the XRGB or the GPU-overlay path's own). Shared by
/// both paths so the two can never place a figure differently.
template <typename Blit>
void draw_info_content(TexCache& cache, const HudLayout& hud, const UiPlacement& placement,
                       const InfoPanelContent& info, const formats::anlagen::AnlagenFile* anlagen,
                       Blit&& blit, const HudCounters* counters = nullptr) {
    static constexpr std::array<std::uint8_t, 3> kShortCostRgb = {255, 76, 68};
    const auto text_box = [&](const char* element, const std::string& text,
                              bool unaffordable = false) {
        draw_centred_text(cache, hud, placement, element, text, blit,
                          unaffordable ? kShortCostRgb : kInfoTextLevels[0]);
    };
    if (const std::string* name = cache.anlagen_name(info.type.v))
        text_box("info_name", *name);
    text_box("info_tools", std::to_string(info.tools),
             counters != nullptr && counters->tools && info.tools > 0 &&
                 *counters->tools < static_cast<std::int64_t>(info.tools));
    text_box("info_wood", std::to_string(info.wood),
             counters != nullptr && counters->wood && info.wood > 0 &&
                 *counters->wood < static_cast<std::int64_t>(info.wood));
    text_box("info_bricks", std::to_string(info.bricks),
             counters != nullptr && counters->bricks && info.bricks > 0 &&
                 *counters->bricks < static_cast<std::int64_t>(info.bricks));
    text_box("info_marble", std::to_string(info.marble),
             counters != nullptr && counters->marble && info.marble > 0 &&
                 *counters->marble < static_cast<std::int64_t>(info.marble));
    text_box("info_gold", std::to_string(info.gold),
             counters != nullptr && counters->gold && info.gold > 0 &&
                 *counters->gold < static_cast<std::int64_t>(info.gold));
    if (info.upkeep)
        text_box("info_upkeep", std::to_string(*info.upkeep));

    const UiElement* box = hud.element("info_preview");
    if (anlagen == nullptr || box == nullptr || !box->has_pos || !box->has_size)
        return;
    // UI-INFO-2b: the building and its entrance arrows in one canvas sized over all four turns
    // (info_preview::compose); the arrows' figure is layout data.
    std::optional<std::uint16_t> arrow_figure;
    if (const UiElement* arrows = hud.element("info_preview_arrows");
        arrows != nullptr && arrows->figure)
        arrow_figure = static_cast<std::uint16_t>(*arrows->figure);
    const assets::Rgba* sprite =
        cache.preview_canvas(info.type.v, info.rotation, *anlagen, arrow_figure);
    if (sprite == nullptr)
        return;
    // Evidence-backed path: a canvas that fits the box is drawn unscaled and centred (the whole
    // box exact on r2_info_dirt_road, f12_info_field_104, f12_info_field_708 and, with arrows,
    // f12_info_stall_1310 and f12_info_stall_1314). A larger one is drawn at
    // the original's size through the one placeholder sampler (preview_placeholder_fit, OQ-612).
    const bool fits = sprite->width <= box->size_w && sprite->height <= box->size_h;
    assets::Rgba fitted =
        fits ? *sprite : preview_placeholder_fit(*sprite, box->size_w, box->size_h);
    // Every decoded pixel is drawn opaque, the A formats' partial levels included - what the
    // reference (tools/ui_layout.py anlagen_preview_rgba) does, so the XRGB path (which never
    // blends) and the GPU overlay (which would) agree. How the original blends those levels in
    // the preview is part of OQ-612.
    for (std::size_t i = 3; i < fitted.pixels.size(); i += 4) {
        if (fitted.pixels[i] != 0)
            fitted.pixels[i] = 255;
    }
    const int bw = static_cast<int>(box->size_w), bh = static_cast<int>(box->size_h);
    const auto [box_x, box_y] = placement.place(box->anchor, box->pos_x, box->pos_y);
    const int x = box_x + (bw - fitted.width) / 2;
    const int y = box_y + (bh - fitted.height) / 2;
    if (const UiElement* shadow = hud.element("info_preview_shadow");
        shadow != nullptr && shadow->has_pos) {
        assets::Rgba silhouette = fitted;
        for (std::size_t i = 0; i + 3 < silhouette.pixels.size(); i += 4) {
            if (silhouette.pixels[i + 3] != 0) {
                silhouette.pixels[i] = kPreviewShadow[0];
                silhouette.pixels[i + 1] = kPreviewShadow[1];
                silhouette.pixels[i + 2] = kPreviewShadow[2];
                silhouette.pixels[i + 3] = 255;
            }
        }
        const int sx = x + shadow->pos_x, sy = y + shadow->pos_y;
        blit(clip_to(silhouette, sx, sy, box_x, box_y, bw, bh), sx, sy);
    }
    blit(clip_to(fitted, x, y, box_x, box_y, bw, bh), x, y);
}

/// UI-TABS-1 stage B: the balance pages' figures over the screen's panel,
/// through `blit` (an opaque blit of an RGBA image at (x, y): the XRGB or the GPU-overlay
/// path's own), shared by both paths as draw_info_content is. Every hud.txt element with a
/// `value` whose `page` is the panel showing draws counters.rows[value] (absent: nothing) in its
/// font, `align right` at pos_x + size_w - text_w, top at pos_y + text_dy, level 1 in
/// `negative_rgb` below 0, cut to its box with `clip box`.
template <typename Blit>
void draw_balance_rows(TexCache& cache, const HudLayout& hud, const UiPlacement& placement,
                       const UiMockSpec& screen, const HudCounters& counters, Blit&& blit) {
    if (counters.rows.empty())
        return;
    const std::string panel = ui_panel_group(hud, screen);
    if (panel.empty())
        return;
    for (const UiElement& el : hud.elements) {
        if (el.value.empty() || el.page != panel || el.align != "right" || !el.has_pos ||
            !el.has_size || el.file.empty())
            continue;
        const auto it = counters.rows.find(el.value);
        if (it == counters.rows.end())
            continue;
        const formats::zei::CharSet* font = cache.font(el.file);
        if (font == nullptr)
            continue;
        std::array<std::uint8_t, 3> level1 = kInfoTextLevels[0];
        if (it->second < 0) {
            if (el.negative_rgb) {
                level1 = {static_cast<std::uint8_t>(*el.negative_rgb >> 16),
                          static_cast<std::uint8_t>(*el.negative_rgb >> 8),
                          static_cast<std::uint8_t>(*el.negative_rgb)};
            } else if (el.value == "player.3") {
                level1 = {255, 0, 0};
            }
        }
        const assets::Rgba image = render_info_text(*font, balance_text(it->second), level1);
        const auto [bx, by] = placement.place(el.anchor, el.pos_x, el.pos_y);
        const int x = bx + static_cast<int>(el.size_w) - static_cast<int>(image.width);
        const int y = by + el.text_dy;
        if (el.clip_box) {
            blit(clip_to(image, x, y, bx, by, static_cast<int>(el.size_w),
                         static_cast<int>(el.size_h)),
                 x, y);
        } else {
            blit(image, x, y);
        }
    }
}

/// `sprite` cut to at most `w` x `h` pixels, its top-left kept.
assets::Rgba crop_to(const assets::Rgba& sprite, unsigned w, unsigned h) {
    if (w >= sprite.width && h >= sprite.height)
        return sprite;
    assets::Rgba out;
    out.width = static_cast<std::uint16_t>(std::min<unsigned>(w, sprite.width));
    out.height = static_cast<std::uint16_t>(std::min<unsigned>(h, sprite.height));
    out.pixels.resize(static_cast<std::size_t>(out.width) * out.height * 4);
    for (std::size_t y = 0; y < out.height; ++y) {
        std::copy_n(sprite.pixels.begin() + static_cast<std::ptrdiff_t>(y * sprite.width * 4),
                    static_cast<std::size_t>(out.width) * 4,
                    out.pixels.begin() + static_cast<std::ptrdiff_t>(y * out.width * 4));
    }
    return out;
}

/// UI-WINDOW-1: the status bar over [0, placement.statusbar_end), through `blit` (an opaque blit
/// of an RGBA image at (x, y)). At a width some graphic is the original's own choice for
/// (`for_width`) that graphic is drawn once - at 1024 x 768 exactly what `statusbar` always drew.
/// The original's own rule is: width 1152 -> STATUSBAR02,
/// 1280 -> STATUSBAR03, every other width -> STATUSBAR (id 0, 746 px), which at a width the
/// original never offered would leave the bar short of the question mark. Instead, at a width
/// without a `for_width` graphic, the widest graphic that fits is repeated from x 0 and its last
/// copy ends at statusbar_end: the rebuild's adaptation (OQ-614), not the original's picture. At
/// 2542 x 1351 it shows seams at x 1000/1001 and 1262 that the History Edition's capture does
/// not have (HE tiles a graphic of its own, `BOTTOM_BAR_TILEABLE`, absent from the original's
/// files). The graphics without a `pos` take `statusbar`'s position and anchor.
template <typename Blit>
void draw_statusbar(TexCache& cache, const HudLayout& hud, const UiPlacement& placement,
                    Blit&& blit) {
    const UiElement* base = hud.element("statusbar");
    if (base == nullptr || !base->has_pos)
        return;
    const auto [x0, y] = placement.place(base->anchor, base->pos_x, base->pos_y);
    const int span = placement.statusbar_end - x0;
    const UiElement* exact = nullptr;
    const UiElement* widest_fit = nullptr;
    const UiElement* narrowest = nullptr;
    for (const UiElement& e : hud.elements) {
        if (!e.for_width || !e.has_size || e.file.empty() || !e.tex_id)
            continue;
        if (*e.for_width == placement.ui_w)
            exact = &e;
        if (static_cast<int>(e.size_w) <= span &&
            (widest_fit == nullptr || e.size_w > widest_fit->size_w))
            widest_fit = &e;
        if (narrowest == nullptr || e.size_w < narrowest->size_w)
            narrowest = &e;
    }
    const UiElement* pick = exact != nullptr        ? exact
                            : widest_fit != nullptr ? widest_fit
                                                    : narrowest;
    if (pick == nullptr)
        return;
    const auto sprite = cache.decode(pick->file, *pick->tex_id);
    if (!sprite)
        return;
    const assets::Rgba bar = crop_to_element(*sprite, *pick);
    if (exact != nullptr) {
        blit(bar, x0, y);
        return;
    }
    if (span <= 0 || bar.width == 0)
        return;
    if (bar.width >= span) {
        blit(crop_to(bar, static_cast<unsigned>(span), bar.height), x0, y);
        return;
    }
    int x = x0;
    while (x + bar.width < placement.statusbar_end) {
        blit(bar, x, y);
        x += bar.width;
    }
    blit(bar, placement.statusbar_end - bar.width, y);
}

/// UI-WINDOW-1: the right chrome column below the reference's last row, through `blit`. The
/// original fills it with a picture per display mode (
/// 1152 wide -> FUELLER02, 1280 x 960 -> FUELLER01, other 1280 -> FUELLER03; 96, 192 and 256
/// rows, exactly the 864/960/1024-line modes' gap), and FUELLER01/02 are FUELLER03's own top
/// 192/96 rows (byte-identical decoded pixels, checked 2026-11-14). So a gap of at most
/// FUELLER03's height shows its top rows from the reference's bottom down - the original's
/// pixels at its modes. A taller gap has no original: FUELLER03 sits at the bottom (the History
/// Edition's placement, sprite-sad 0.0 at (W - 245, H - 256) on he_s10_hud_idle_win.png) and the
/// stone between is `mainuntergrund` repeated from the top (a rebuild adaptation, OQ-615; HE draws
/// a graphic of its own there, `SIDE_BAR_TILEABLE`).
template <typename Blit>
void draw_column_filler(TexCache& cache, const HudLayout& hud, const UiPlacement& placement,
                        Blit&& blit) {
    const int gap = placement.ui_h - placement.ref_h;
    const UiElement* panel = hud.element("panel");
    const UiElement* filler = hud.element("fueller03");
    if (gap <= 0 || panel == nullptr || !panel->has_pos || filler == nullptr ||
        filler->file.empty() || !filler->tex_id)
        return;
    const int x = placement.place(panel->anchor, panel->pos_x, panel->pos_y).first;
    const auto picture = cache.decode(filler->file, *filler->tex_id);
    if (!picture)
        return;
    if (gap <= picture->height) {
        blit(crop_to(*picture, picture->width, static_cast<unsigned>(gap)), x, placement.ref_h);
        return;
    }
    const int picture_y = placement.ui_h - picture->height;
    if (const UiElement* stone = hud.element("mainuntergrund");
        stone != nullptr && !stone->file.empty() && stone->tex_id) {
        if (const auto tile = cache.decode(stone->file, *stone->tex_id); tile && tile->height > 0) {
            for (int y = placement.ref_h; y < picture_y; y += tile->height) {
                blit(crop_to(*tile, tile->width, static_cast<unsigned>(picture_y - y)), x, y);
            }
        }
    }
    blit(*picture, x, picture_y);
}

/// UI-WINDOW-1 fix round R2 / UI-TABS-1: which of the four tabs (hud.txt `tab_*`) is selected on
/// a screen: the construction tab, or the main tab whose `view` the screen shows.
std::string selected_tab(const HudLayout& hud, const UiMockSpec& screen) {
    if (screen.kind == UiMockScreen::Construction)
        return "tab_construction";
    const std::string view = screen.view.empty() ? hud_first_view(hud) : screen.view;
    for (const UiElement& e : hud.elements)
        if (!e.subtab && e.view == view)
            return e.name;
    return {};
}

/// The four tabs with `selected` in its `frame_selected` and the others in `frame_idle`
/// (hud.txt), through `blit_el(name, tex id)`.
template <typename BlitEl>
void draw_tabs(const HudLayout& hud, const std::string& selected, BlitEl&& blit_el) {
    for (const char* tab : {"tab_construction", "tab_military", "tab_help", "tab_options"}) {
        const UiElement* el = hud.element(tab);
        if (el == nullptr)
            continue;
        const bool on = tab == selected;
        const std::optional<int> frame = on ? el->frame_selected : el->frame_idle;
        blit_el(tab, frame ? frame : el->tex_id);
    }
}

/// Every hud.txt element of the screen's panel group (its `panel` field, ui_panel_group), in file
/// order, through `blit_el`; a sub-tab of the shown view (UI-TABS-1) in its selected frame when it
/// is the screen's sub-tab, else in its idle frame.
template <typename BlitEl>
void draw_panel(const HudLayout& hud, const UiMockSpec& screen, BlitEl&& blit_el) {
    const std::string group = ui_panel_group(hud, screen);
    if (group.empty())
        return;
    const std::string view = screen.view.empty() ? hud_first_view(hud) : screen.view;
    for (const UiElement& e : hud.elements) {
        if (std::find(e.panels.begin(), e.panels.end(), group) == e.panels.end())
            continue;
        if (e.subtab && e.view == view)
            blit_el(e.name, hud_subtab_frame(e, *e.subtab == screen.subtab));
        else
            blit_el(e.name, std::nullopt);
    }
}

/// UI-BUILDCAT-1: the construction menu's category column, one tab per construction.txt category
/// (hud.txt `viewbautab_<index - 1>`, construction_category_tab), the open category's in its
/// `frame_selected` and the others in `frame_idle` (VIEWBAUTAB + 2k idle, +1
/// selected). Shown with the grid and with the info/placement panel
/// (r2_place_* shots). A category without a tab element draws nothing for it.
template <typename BlitEl>
void draw_category_tabs(const HudLayout& hud, const ConstructionLayout& construction,
                        const std::string& open_category, BlitEl&& blit_el) {
    for (const ConstructionCategory& cat : construction.categories) {
        const UiElement* el = construction_category_tab(hud, cat);
        if (el == nullptr)
            continue;
        const std::optional<int> frame =
            cat.name == open_category ? el->frame_selected : el->frame_idle;
        blit_el(el->name, frame ? frame : el->tex_id);
    }
}

} // namespace

std::string ui_panel_group(const HudLayout& hud, const UiMockSpec& screen) {
    if (screen.kind == UiMockScreen::Construction)
        return {};
    const std::string view = screen.view.empty() ? hud_first_view(hud) : screen.view;
    const UiElement* e = hud_subtab_element(hud, view, screen.subtab);
    return e != nullptr ? e->body : std::string();
}

int centred_text_x(int box_x, unsigned box_w, int text_w) {
    // Both halves round down (toward minus infinity), so a negative text width (never produced)
    // still follows the same rule.
    const auto floor_half = [](std::int64_t v) { return v >= 0 ? v / 2 : -((-v + 1) / 2); };
    return static_cast<int>(box_x + floor_half(static_cast<std::int64_t>(box_w)) -
                            floor_half(text_w));
}

struct UiTexCache::Impl : TexCache {
    using TexCache::TexCache;
};

UiTexCache::UiTexCache(std::filesystem::path game_dir)
    : impl_(std::make_unique<Impl>(std::move(game_dir))) {}
UiTexCache::~UiTexCache() = default;
const assets::Rgba* UiTexCache::decode(const std::string& rel_path, int tex_id) {
    return impl_->decode(rel_path, tex_id);
}
const assets::Rgba* UiTexCache::decode_he_option_settings() {
    return impl_->decode_he_option_settings();
}
void UiTexCache::prefetch_file(const std::string& rel_path) {
    impl_->prefetch_file(rel_path);
}
void UiTexCache::set_player_colour(std::optional<std::array<std::uint8_t, 3>> rgb) {
    impl_->set_player_colour(rgb);
}
const std::string* UiTexCache::anlagen_name(std::uint32_t id) {
    return impl_->anlagen_name(id);
}
void UiTexCache::prefetch_figure(std::uint16_t figure) {
    impl_->prefetch_figure(figure);
}
std::string construction_plank_text(UiTexCache& cache, const HudLayout& hud,
                                    const ConstructionLayout& construction,
                                    const std::string& category) {
    return plank_text_of(cache.impl(), hud, construction, category);
}
UiTexCache::UiTexCache(UiTexCache&&) noexcept = default;
UiTexCache& UiTexCache::operator=(UiTexCache&&) noexcept = default;

std::optional<UiMockSpec> parse_screen_name(const std::string& screen) {
    if (screen == "hud_idle")
        return UiMockSpec{UiMockScreen::Hud, "", "", 0};
    // UI-WINDOW-1 fix round R2's panel names, as views and sub-tabs (UI-TABS-1).
    if (screen == "player_list")
        return UiMockSpec{UiMockScreen::Hud, "", "player", 1};
    if (screen == "info")
        return UiMockSpec{UiMockScreen::Hud, "", "info", 0};
    if (screen == "main_menu")
        return UiMockSpec{UiMockScreen::Hud, "", "options", 0};
    // UI-TABS-1: "<view>.<k>", sub-tab k of a view.
    if (const auto dot = screen.find('.');
        dot != std::string::npos && dot > 0 && dot + 1 < screen.size() && dot + 4 > screen.size()) {
        int k = 0;
        for (std::size_t i = dot + 1; i < screen.size(); ++i) {
            if (screen[i] < '0' || screen[i] > '9')
                return std::nullopt;
            k = k * 10 + (screen[i] - '0');
        }
        return UiMockSpec{UiMockScreen::Hud, "", screen.substr(0, dot), k};
    }
    static const std::array<const char*, 8> kCategories = {
        "public", "roads", "farms", "workshops", "coastal", "mines", "military", "ornamental"};
    for (const auto* cat : kCategories) {
        if (screen == std::string("construction_") + cat)
            return UiMockSpec{UiMockScreen::Construction, cat, "", 0};
    }
    return std::nullopt;
}

formats::Result<assets::Rgba, std::string> compose_screen(const HudLayout& hud,
                                                          const ConstructionLayout& construction,
                                                          const UiMockSpec& screen,
                                                          const std::filesystem::path& game_dir) {
    assets::Rgba canvas;
    canvas.width = static_cast<std::uint16_t>(hud.resolution_w);
    canvas.height = static_cast<std::uint16_t>(hud.resolution_h);
    canvas.pixels.assign(static_cast<std::size_t>(canvas.width) * canvas.height * 4, 0);
    for (std::size_t i = 3; i < canvas.pixels.size(); i += 4)
        canvas.pixels[i] = 255; // opaque throughout; the oracle's output carries no alpha

    TexCache cache(game_dir);
    const bool is_construction = screen.kind == UiMockScreen::Construction;

    auto blit_el = [&](const std::string& name, std::optional<int> tex_id_override = std::nullopt) {
        const UiElement* el = hud.element(name);
        if (!el || !el->has_pos || el->file.empty())
            return;
        const int tid = tex_id_override.value_or(el->tex_id.value_or(0));
        const auto sprite = cache.decode(el->file, tid);
        if (!sprite)
            return;
        blit(canvas, *sprite, el->pos_x, el->pos_y);
    };

    blit_el("weltkarte");
    // UI-MINIMAP-1 fix F1: the scroll's rolled left end, left of the column (hud.txt).
    blit_el("minimap_curl");
    blit_el("mainuntergrund");
    if (!is_construction) {
        blit_el("tab_construction", 8);
        blit_el("tab_military", 13);
        blit_el("tab_help", 10);
        blit_el("tab_options", 11);
    } else {
        blit_el("tab_construction", 12);
        blit_el("tab_military", 9);
        blit_el("tab_help", 10);
        blit_el("tab_options", 11);
    }
    blit_el("statusbar");
    blit_el("gold");
    if (is_construction) {
        blit_el("baumat_tools");
        blit_el("baumat_wood");
        blit_el("baumat_bricks");
        blit_el("baumat_marble");
    }
    blit_el("fragezeichen");
    // UI-STATUS-1 B: the oracle shots' fertility row - each slot's own `segment` (hud.txt: the
    // NORD row 6, 8, 11 every GOG shot shows); a slot without one is on no shot.
    for (std::size_t k = 0; k < fertility_slot_count(hud); ++k) {
        const UiElement* el = hud.element(fertility_slot_name(k));
        if (el != nullptr && el->segment)
            blit_el(el->name, el->tex_id.value_or(0) + *el->segment);
    }
    if (is_construction)
        blit_el("einwohner");
    blit_el("zoom_plus");
    blit_el("zoom_minus");
    blit_el("lupe");
    blit_el("compass_w");
    blit_el("compass_e");
    // UI-WINDOW-1 fix round R2: the idle HUD's own panel (hud.txt `panel player`), mirrored by
    // tools/ui_layout.py compose_screen.
    if (!is_construction) {
        draw_panel(hud, screen,
                   [&](const std::string& name, std::optional<int> tid) { blit_el(name, tid); });
    }

    if (is_construction) {
        blit_el("plankegross");
        draw_category_tabs(
            hud, construction, screen.category,
            [&](const std::string& name, std::optional<int> tid) { blit_el(name, tid); });
        blit_el("abrissicon", 659);

        const int ox = construction.grid.origin_x;
        const int oy = construction.grid.origin_y;
        const int stride = construction.grid.cell_px;
        const auto* cat = construction.category(screen.category);
        const int thumb = cat ? cat->thumb_tex : 0;

        const UiElement* lock_el = hud.element("no_klick");
        const int lock_id = lock_el && lock_el->tex_id ? *lock_el->tex_id : 56;
        const std::string lock_file =
            (lock_el && !lock_el->file.empty()) ? lock_el->file : "toolgfx/fenster.tex";
        const auto lock_sprite = cache.decode(lock_file, lock_id);

        for (const auto& cell : construction.cells) {
            if (cell.category != screen.category)
                continue;
            const int x = ox + cell.col * stride;
            const int y = oy + cell.row * stride;
            if (cell.unlocked && thumb != 0) {
                const auto icon = cache.decode("toolgfx/fenster.tex",
                                               cell_icon_tex_id(thumb, cell.col, cell.row));
                if (icon)
                    blit(canvas, *icon, x, y);
            } else if (!cell.unlocked && lock_sprite) {
                blit(canvas, *lock_sprite, x, y);
            }
        }
    }

    return canvas;
}

std::string fertility_slot_name(std::size_t k) {
    return "rosh_" + std::to_string(k);
}

std::size_t fertility_slot_count(const HudLayout& hud) {
    std::size_t k = 0;
    while (hud.element(fertility_slot_name(k)) != nullptr)
        ++k;
    return k;
}

std::string draw_live_screen_xrgb(std::uint32_t* dst, int dst_w, int dst_h, const HudLayout& hud,
                                  const ConstructionLayout& construction, const MaskLayout& masks,
                                  const UiMockSpec& screen, UiTexCache& cache_wrapper,
                                  const std::vector<std::pair<sim::TypeId, bool>>* eligibility,
                                  const HudCounters& counters, bool placement_open,
                                  bool demolish_mode, bool paused, bool selected_house,
                                  const InfoPanelContent* info,
                                  const formats::anlagen::AnlagenFile* anlagen,
                                  const MinimapOverlay* minimap) {
    if (dst == nullptr || dst_w < hud.resolution_w || dst_h < hud.resolution_h)
        return "draw_live_screen_xrgb: destination smaller than the layout's resolution";
    const UiPlacement placement = place_hud(hud, dst_w, dst_h);

    UiTexCache::Impl& cache = cache_wrapper.impl();
    const bool is_construction = screen.kind == UiMockScreen::Construction;
    // H2: the HUD digit font. MainSmall's digit glyphs (code 0x30-0x39) are byte-identical to
    // MainMedium's and HelpNormal's (checked by hand against the real .zei files, W4-UI-2
    // checkpoint that added this - same underlying konvertchars-built font at this size), so
    // which of the three names "the" original draws here does not change a single rendered
    // pixel; MainSmall is picked only because its name best fits a compact status-bar readout.
    // Null (missing/unparseable file) silently draws nothing - `draw_text_xrgb`'s own contract.
    const formats::zei::CharSet* digit_font = cache.font("toolgfx/mainsmall.zei");
    // UI-WINDOW-1 fix round R2, UI-STATUS-1 B: the materials (icons and digits) show whenever the
    // caller has a city's figures for them, and the residents (icon and digits) on their own: a
    // city of the local player shows both, another player's city that knows the local player only
    // the residents (flag 1 the residents, flag 4 the materials;
    // ), on every screen.
    const bool materials_shown =
        counters.tools || counters.wood || counters.bricks || counters.marble;
    const bool residents_shown = counters.residents.has_value();

    // Mirrors compose_screen's own blit_el exactly (ADR 0004 R1: a divergence here is a bug, not
    // a second design); the only difference from compose_screen below is the lock source.
    auto blit_el = [&](const std::string& name, std::optional<int> tex_id_override = std::nullopt) {
        const UiElement* el = hud.element(name);
        if (!el || !el->has_pos || el->file.empty())
            return;
        const int tid = tex_id_override.value_or(el->tex_id.value_or(0));
        const auto sprite = cache.decode(el->file, tid);
        if (!sprite)
            return;
        const auto [x, y] = placement.place(el->anchor, el->pos_x, el->pos_y);
        // Only a sprite larger than its element is copied and cut (crop_to_element).
        if (el->has_size && (el->size_w < sprite->width || el->size_h < sprite->height))
            blit_xrgb(dst, dst_w, dst_h, crop_to_element(*sprite, *el), x, y);
        else
            blit_xrgb(dst, dst_w, dst_h, *sprite, x, y);
    };
    const auto blit_image = [&](const assets::Rgba& image, int x, int y) {
        blit_xrgb(dst, dst_w, dst_h, image, x, y);
    };

    // UI-MINIMAP-1 B1: the minimap under the chrome (AnnoFrame draws it first; WELTKARTE's
    // diamond hole shows it).
    if (minimap != nullptr) {
        if (minimap->raster != nullptr)
            blit_image(*minimap->raster, minimap->x, minimap->y);
        const std::uint32_t box = (std::uint32_t{minimap->box_rgb[0]} << 16) |
                                  (std::uint32_t{minimap->box_rgb[1]} << 8) | minimap->box_rgb[2];
        for (const auto& [x, y] : minimap->box)
            if (x >= 0 && y >= 0 && x < dst_w && y < dst_h)
                dst[static_cast<std::size_t>(y) * static_cast<std::size_t>(dst_w) +
                    static_cast<std::size_t>(x)] = box;
        // B2: the markers over the box.
        for (const MinimapPixel& m : minimap->marks)
            if (m.x >= 0 && m.y >= 0 && m.x < dst_w && m.y < dst_h)
                dst[static_cast<std::size_t>(m.y) * static_cast<std::size_t>(dst_w) +
                    static_cast<std::size_t>(m.x)] = m.rgb & 0xffffffU;
    }
    blit_el("weltkarte");
    // UI-MINIMAP-1 fix F1: the scroll's rolled left end, left of the column (hud.txt).
    blit_el("minimap_curl");
    blit_el("mainuntergrund");
    draw_column_filler(cache, hud, placement, blit_image);
    // UI-WINDOW-1 fix round R2: the selected tab follows the screen (hud.txt frame_selected /
    // frame_idle; the same frames as before for the idle HUD and the construction menu).
    draw_tabs(hud, selected_tab(hud, screen),
              [&](const char* name, std::optional<int> tid) { blit_el(name, tid); });
    draw_statusbar(cache, hud, placement, blit_image);
    blit_el("gold");
    // H2: the digit font's measured glyph height (MainSmall '0' is 25 px tall, zei.md) and each
    // counter's own masks.txt rectangle (ADR 0004 R1: "no coordinate lives in code" - the same
    // rule category_at() follows for hud.txt's `viewbautab_0`). Left-aligned at the rectangle's
    // own left edge, vertically centred in its band by the glyph height; plain decimal digits, no
    // thousands separator (no specification for one). A counter whose named mask is missing draws
    // nothing for it, never a guessed position. The colour/alpha mapping of the font's three
    // levels is a flagged default, not an RE fact - OQ-031.
    constexpr int kDigitGlyphH = 25;
    const auto digit_origin =
        [&masks, &placement](const std::string& mask_name) -> std::optional<std::pair<int, int>> {
        const UiMask* m = masks.mask(mask_name);
        if (m == nullptr)
            return std::nullopt;
        const auto [x, y] = placement.place(m->anchor, m->pos_x, m->pos_y);
        return std::make_pair(x, y + (static_cast<int>(m->size_h) - kDigitGlyphH) / 2);
    };
    // The gold counter, shown on both the idle HUD and the construction screen (OQ-538's own
    // evidence: "On hud_idle_running the bar shows gold"). data/ui/masks.txt `gold_digits` - the
    // same sprite-sad measurement the chrome rectangles above were measured by; nothing drew into
    // it until this checkpoint, so it stayed a mask.
    if (counters.gold) {
        if (const auto pos = digit_origin("gold_digits")) {
            draw_text_xrgb(dst, dst_w, dst_h, digit_font, std::to_string(*counters.gold),
                           pos->first, pos->second);
        }
    }
    // Keep 1024x768 1-2 digit oracle shots pixel-exact while giving 3-4 digit build materials
    // (100..9999 t) full-size crisp spacing inside [132..545] (before rosh_0 at 547) with zero
    // shrinking and zero overlap on live resolutions (>1024px) or whenever any material >= 100.
    const auto mat_ge_100 = [](const std::optional<std::int64_t>& v) {
        return v.has_value() && (*v >= 100 || *v <= -10);
    };
    const bool wide_mat_slots =
        (dst_w > hud.resolution_w) || mat_ge_100(counters.tools) || mat_ge_100(counters.wood) ||
        mat_ge_100(counters.bricks) || mat_ge_100(counters.marble);
    auto blit_el_dx = [&](const std::string& name, int dx_px,
                          std::optional<int> tex_id_override = std::nullopt) {
        const UiElement* el = hud.element(name);
        if (!el || !el->has_pos || el->file.empty())
            return;
        const int tid = tex_id_override.value_or(el->tex_id.value_or(0));
        const auto sprite = cache.decode(el->file, tid);
        if (!sprite)
            return;
        const auto [x, y] = placement.place(el->anchor, el->pos_x, el->pos_y);
        if (el->has_size && (el->size_w < sprite->width || el->size_h < sprite->height))
            blit_xrgb(dst, dst_w, dst_h, crop_to_element(*sprite, *el), x + dx_px, y);
        else
            blit_xrgb(dst, dst_w, dst_h, *sprite, x + dx_px, y);
    };
    if (materials_shown) {
        const int mat_dx[4] = {0, wide_mat_slots ? 18 : 0, wide_mat_slots ? 36 : 0,
                               wide_mat_slots ? 54 : 0};
        blit_el_dx("baumat_tools", mat_dx[0]);
        blit_el_dx("baumat_wood", mat_dx[1]);
        blit_el_dx("baumat_bricks", mat_dx[2]);
        blit_el_dx("baumat_marble", mat_dx[3]);
        const auto draw_mat_xrgb = [&](const char* mask_name, int dx_px,
                                       const std::optional<std::int64_t>& val) {
            if (!val)
                return;
            if (const auto pos = digit_origin(mask_name)) {
                const std::string txt =
                    (*val >= 10000) ? (std::to_string((*val + 500) / 1000) + "k")
                                    : std::to_string(*val);
                draw_text_xrgb(dst, dst_w, dst_h, digit_font, txt,
                               pos->first + dx_px + (wide_mat_slots ? 2 : 0), pos->second);
            }
        };
        draw_mat_xrgb("baumat_tools_d", mat_dx[0], counters.tools);
        draw_mat_xrgb("baumat_wood_d", mat_dx[1], counters.wood);
        draw_mat_xrgb("baumat_bricks_d", mat_dx[2], counters.bricks);
        draw_mat_xrgb("baumat_marble_d", mat_dx[3], counters.marble);
    }
    blit_el("fragezeichen");
    // UI-STATUS-1 B: the fertility row, slot k the k-th segment the caller gives (tex_id + segment,
    // hud.txt rosh_<k>); the green bars are not drawn (OQ-702).
    for (std::size_t k = 0; k < counters.fertility.size() && k < fertility_slot_count(hud); ++k) {
        const UiElement* el = hud.element(fertility_slot_name(k));
        if (el != nullptr)
            blit_el(el->name, el->tex_id.value_or(0) + static_cast<int>(counters.fertility[k]));
    }
    if (residents_shown) {
        const int res_dx = (materials_shown && wide_mat_slots) ? 45 : 0;
        blit_el_dx("einwohner", res_dx);
        // H2: the residents counter - construction-screen only, same as the icon itself
        // (`STATUSBAR_EINWOHNER` is "absent from pass-2 idle"). masks.txt
        // `einwohner_digits` - a real measured rectangle; what format the original draws inside
        // it (a plain count vs. e.g. a ratio) is open - OQ-564 already covers "alignment within a
        // measured rectangle is not itself evidence".
        if (counters.residents) {
            if (const auto pos = digit_origin("einwohner_digits")) {
                draw_text_xrgb(dst, dst_w, dst_h, digit_font, std::to_string(*counters.residents),
                               pos->first + res_dx + (res_dx != 0 ? 2 : 0), pos->second);
            }
        }
    }
    blit_el("zoom_plus");
    blit_el("zoom_minus");
    blit_el("lupe");
    blit_el("compass_w");
    blit_el("compass_e");
    // UI-WINDOW-1 fix round R2: the selected tab's panel, static chrome only (hud.txt `panel`;
    // its names and figures are UI-TABS-1).
    draw_panel(hud, screen,
               [&](const std::string& name, std::optional<int> tid) { blit_el(name, tid); });
    // UI-TABS-1 stage B: the balance pages' figures over the panel.
    draw_balance_rows(cache, hud, placement, screen, counters,
                      [&](const assets::Rgba& image, int x, int y) {
                          blit_xrgb(dst, dst_w, dst_h, image, x, y);
                      });

    if (is_construction) {
        blit_el("plankegross");
        draw_centred_text(cache, hud, placement, "plank_text",
                          plank_text_of(cache, hud, construction, screen.category),
                          [&](const assets::Rgba& image, int x, int y) {
                              blit_xrgb(dst, dst_w, dst_h, image, x, y);
                          });
        draw_category_tabs(
            hud, construction, screen.category,
            [&](const std::string& name, std::optional<int> tid) { blit_el(name, tid); });
        if (placement_open) {
            // C1/C6: the building info/placement panel, drawn instead of the grid - the two
            // occupy the same screen region (this function's own doc comment) and
            // ConstructionMenu::click already resolves the pickaxe/cancel-X overlap by this same
            // flag, so the drawing follows the same split. Every element here is a real
            // sprite-sad-measured position (data/ui/hud.txt, shot r2_info_pioneer_house). The
            // cost/upkeep icons are baked into INFOUNTERGRUND; the name, preview and figures are
            // UI-INFO-1's draw_info_content.
            blit_el("info_panel");
            blit_el("infoexit");
            if (info == nullptr || info->can_rotate) {
                blit_el("rotate_left");
                blit_el("rotate_right");
            }
            // Not betriebskosten: its icon is already part of INFOUNTERGRUND, and blitting
            // B_Betriebskosten.tex on top changes 1477 pixels the original does not change
            // (UI-INFO-1).
            if (info != nullptr) {
                draw_info_content(cache, hud, placement, *info, anlagen,
                                  [&](const assets::Rgba& image, int x, int y) {
                                      blit_xrgb(dst, dst_w, dst_h, image, x, y);
                                  });
            }
        } else {
            // ADR 0004 row 5: 660 while demolishing, 659 otherwise.
            blit_el("abrissicon", demolish_mode ? 660 : 659);

            const auto [ox, oy] = placement.place(
                construction.grid.anchor, construction.grid.origin_x, construction.grid.origin_y);
            const int stride = construction.grid.cell_px;
            const auto* cat = construction.category(screen.category);
            const int thumb = cat ? cat->thumb_tex : 0;

            const UiElement* lock_el = hud.element("no_klick");
            const int lock_id = lock_el && lock_el->tex_id ? *lock_el->tex_id : 56;
            const std::string lock_file =
                (lock_el && !lock_el->file.empty()) ? lock_el->file : "toolgfx/fenster.tex";
            const auto lock_sprite = cache.decode(lock_file, lock_id);

            for (const auto& cell : construction.cells) {
                if (cell.category != screen.category)
                    continue;
                const int x = ox + cell.col * stride;
                const int y = oy + cell.row * stride;
                // C2: the sim's live eligibility is the lock authority, never the cell's own
                // static `unlocked` field (compose_screen's oracle-matching behaviour keeps that
                // field, since its job is to match the *original's* fixed Citizen-start
                // screenshot).
                const bool allowed = live_allowed(eligibility, sim::TypeId{cell.id});
                if (allowed && thumb != 0) {
                    const auto icon = cache.decode("toolgfx/fenster.tex",
                                                   cell_icon_tex_id(thumb, cell.col, cell.row));
                    if (icon)
                        blit_xrgb(dst, dst_w, dst_h, *icon, x, y);
                } else if (!allowed && lock_sprite) {
                    blit_xrgb(dst, dst_w, dst_h, *lock_sprite, x, y);
                }
            }
        }
    }

    // ADR 0004 row 18 (W4-NEXT-2 K): the selected-house panel, idle HUD only (never together
    // with the construction menu - same split as placement_open above). Only what is sprite-sad
    // measured is drawn: the plate, the portrait, and the row's first need icon (OQ-569/OQ-570
    // cover the rest - not drawn).
    if (!is_construction && selected_house) {
        blit_el("pionier_bk");
        blit_el("house_portrait");
        blit_el("need_icon_0");
    }

    // ADR 0004 row 10: "parchment over the map, HUD chrome stays".
    // Drawn last, after every HUD/menu element above, so it sits over the map but never hides
    // the chrome already blitted this frame.
    if (paused) {
        blit_el("pause_parchment");
        blit_el("pause_button");
        // UI-PAUSE-1: the box's text and the button's label (MainSmall.zei, glyph-exact on
        // f15_pause).
        for (const char* name : {"pause_text", "pause_label"}) {
            draw_centred_text(cache, hud, placement, name, fixed_text_of(cache, hud, name),
                              [&](const assets::Rgba& image, int x, int y) {
                                  blit_xrgb(dst, dst_w, dst_h, image, x, y);
                              });
        }
    }

    return "";
}

std::string draw_live_screen_rgba_into(
    assets::Rgba& canvas, int w, int h, const HudLayout& hud,
    const ConstructionLayout& construction, const MaskLayout& masks, const UiMockSpec& screen,
    UiTexCache& cache_wrapper, const std::vector<std::pair<sim::TypeId, bool>>* eligibility,
    const HudCounters& counters, bool placement_open, bool demolish_mode, bool paused,
    bool selected_house, const InfoPanelContent* info, const formats::anlagen::AnlagenFile* anlagen,
    const MinimapOverlay* minimap, std::span<const UiClip> only) {
    if (w < hud.resolution_w || h < hud.resolution_h || w > 0xFFFF || h > 0xFFFF)
        return std::string("draw_live_screen_rgba: destination smaller than the layout's "
                           "resolution, or larger than an assets::Rgba holds");
    const UiPlacement placement = place_hud(hud, w, h);

    // The GPU path's CPU-side half: the same live state draw_live_screen_xrgb composes into the
    // CPU buffer, composed here instead into a canvas that starts fully transparent (so it can be
    // uploaded as one texture and blended *over* the GPU-rendered frame by a full-screen pass -
    // gpu.wgsl's `ui_overlay_fs`, viewer.cpp's draw_gpu). A separate function from
    // draw_live_screen_xrgb, not shared code, but over the same data/ui/ layouts and the same
    // live eligibility/counters/digit-rectangle lookups - the real safety net against the two
    // drifting apart is each path's own pixel comparison against the UI.1 oracle
    // (ui_mock_matches_oracle / live_screen_matches_oracle --renderer gpu), not independent
    // implementation of the digit literals.
    UiTexCache::Impl& cache = cache_wrapper.impl();
    const bool is_construction = screen.kind == UiMockScreen::Construction;
    const formats::zei::CharSet* digit_font = cache.font("toolgfx/mainsmall.zei");
    // UI-WINDOW-1 fix round R2, UI-STATUS-1 B: the materials (icons and digits) show whenever the
    // caller has a city's figures for them, and the residents (icon and digits) on their own: a
    // city of the local player shows both, another player's city that knows the local player only
    // the residents (flag 1 the residents, flag 4 the materials;
    // ), on every screen.
    const bool materials_shown =
        counters.tools || counters.wood || counters.bricks || counters.marble;
    const bool residents_shown = counters.residents.has_value();

    if (!only.empty() && (canvas.width != w || canvas.height != h))
        return std::string("draw_live_screen_rgba: a part of a canvas of another size");
    struct ClipScope {
        explicit ClipScope(std::span<const UiClip> clips) { t_clips = clips; }
        ClipScope(const ClipScope&) = delete;
        ClipScope& operator=(const ClipScope&) = delete;
        ~ClipScope() { t_clips = {}; }
    } const clip_scope(only);
    if (only.empty()) {
        canvas.width = static_cast<std::uint16_t>(w);
        canvas.height = static_cast<std::uint16_t>(h);
        canvas.pixels.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4, 0);
    }
    for (const UiClip& c : only) {
        const int x0 = std::clamp(c.x0, 0, w), x1 = std::clamp(c.x1, x0, w);
        for (int y = std::max(0, c.y0); y < std::min(h, c.y1); ++y) {
            std::memset(canvas.pixels.data() + (static_cast<std::size_t>(y) *
                                                    static_cast<std::size_t>(w) +
                                                static_cast<std::size_t>(x0)) * 4,
                        0, static_cast<std::size_t>(x1 - x0) * 4);
        }
    }

    auto blit_el = [&](const std::string& name, std::optional<int> tex_id_override = std::nullopt) {
        const UiElement* el = hud.element(name);
        if (!el || !el->has_pos || el->file.empty())
            return;
        const int tid = tex_id_override.value_or(el->tex_id.value_or(0));
        const auto sprite = cache.decode(el->file, tid);
        if (!sprite)
            return;
        const auto [x, y] = placement.place(el->anchor, el->pos_x, el->pos_y);
        // Only a sprite larger than its element is copied and cut (crop_to_element).
        if (el->has_size && (el->size_w < sprite->width || el->size_h < sprite->height))
            blit_rgba_over(canvas, crop_to_element(*sprite, *el), x, y);
        else
            blit_rgba_over(canvas, *sprite, x, y);
    };
    const auto blit_image = [&](const assets::Rgba& image, int x, int y) {
        blit_rgba_over(canvas, image, x, y);
    };

    // UI-MINIMAP-1 B1: the minimap under the chrome (draw_live_screen_xrgb's own copy).
    if (minimap != nullptr) {
        if (minimap->raster != nullptr)
            blit_image(*minimap->raster, minimap->x, minimap->y);
        for (const auto& [x, y] : minimap->box) {
            if (x < 0 || y < 0 || x >= w || y >= h || clipped_out(x, y))
                continue;
            const std::size_t d = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                   static_cast<std::size_t>(x)) *
                                  4;
            canvas.pixels[d] = minimap->box_rgb[0];
            canvas.pixels[d + 1] = minimap->box_rgb[1];
            canvas.pixels[d + 2] = minimap->box_rgb[2];
            canvas.pixels[d + 3] = 255;
        }
        // B2: the markers over the box.
        for (const MinimapPixel& m : minimap->marks) {
            if (m.x < 0 || m.y < 0 || m.x >= w || m.y >= h || clipped_out(m.x, m.y))
                continue;
            const std::size_t d = (static_cast<std::size_t>(m.y) * static_cast<std::size_t>(w) +
                                   static_cast<std::size_t>(m.x)) *
                                  4;
            canvas.pixels[d] = static_cast<std::uint8_t>((m.rgb >> 16) & 0xffU);
            canvas.pixels[d + 1] = static_cast<std::uint8_t>((m.rgb >> 8) & 0xffU);
            canvas.pixels[d + 2] = static_cast<std::uint8_t>(m.rgb & 0xffU);
            canvas.pixels[d + 3] = 255;
        }
    }
    blit_el("weltkarte");
    // UI-MINIMAP-1 fix F1: the scroll's rolled left end, left of the column (hud.txt).
    blit_el("minimap_curl");
    blit_el("mainuntergrund");
    draw_column_filler(cache, hud, placement, blit_image);
    // UI-WINDOW-1 fix round R2: the selected tab follows the screen (hud.txt frame_selected /
    // frame_idle; the same frames as before for the idle HUD and the construction menu).
    draw_tabs(hud, selected_tab(hud, screen),
              [&](const char* name, std::optional<int> tid) { blit_el(name, tid); });
    draw_statusbar(cache, hud, placement, blit_image);
    blit_el("gold");
    // H2: masks.txt's own measured rectangles (ADR 0004 R1 - see draw_live_screen_xrgb's own
    // comment on digit_origin, mirrored here).
    constexpr int kDigitGlyphH = 25;
    const auto digit_origin =
        [&masks, &placement](const std::string& mask_name) -> std::optional<std::pair<int, int>> {
        const UiMask* m = masks.mask(mask_name);
        if (m == nullptr)
            return std::nullopt;
        const auto [x, y] = placement.place(m->anchor, m->pos_x, m->pos_y);
        return std::make_pair(x, y + (static_cast<int>(m->size_h) - kDigitGlyphH) / 2);
    };
    // When a building is armed in live gameplay, keep live stock aligned cleanly inside its
    // reserved status-bar column and place the armed cost quote in a dedicated non-overlapping
    // pill directly above the bar so digits never collide at any treasury size or DPI (U-16).
    const bool dual_cost = counters.armed_cost.has_value();
    constexpr std::array<std::uint8_t, 3> kCostOkGold{255, 168, 118};
    constexpr std::array<std::uint8_t, 3> kCostOkMat{255, 255, 255};
    constexpr std::array<std::uint8_t, 3> kCostShort{255, 76, 68};
    const auto fmt_mat = [](std::int64_t v) -> std::string {
        if (v >= 10000) {
            return std::to_string((v + 500) / 1000) + "k";
        }
        return std::to_string(v);
    };
    const auto mat_ge_100 = [](const std::optional<std::int64_t>& v) {
        return v.has_value() && (*v >= 100 || *v <= -10);
    };
    // Give each of the four build-material slots 44px of crisp full-size digit width inside
    // [132..545] (ending strictly before rosh_0 at 547) on live resolutions (>1024px) or whenever
    // any material hits 3+ digits so 100..9999 t render at full readable size without overlapping
    // neighboring icons. 1024x768 oracle frames with <100t keep pixel-exact hud.txt positions.
    const bool wide_mat_slots =
        (w > hud.resolution_w) || mat_ge_100(counters.tools) || mat_ge_100(counters.wood) ||
        mat_ge_100(counters.bricks) || mat_ge_100(counters.marble);
    auto blit_el_dx = [&](const std::string& name, int dx_px,
                          std::optional<int> tex_id_override = std::nullopt) {
        const UiElement* el = hud.element(name);
        if (!el || !el->has_pos || el->file.empty())
            return;
        const int tid = tex_id_override.value_or(el->tex_id.value_or(0));
        const auto sprite = cache.decode(el->file, tid);
        if (!sprite)
            return;
        const auto [x, y] = placement.place(el->anchor, el->pos_x, el->pos_y);
        if (el->has_size && (el->size_w < sprite->width || el->size_h < sprite->height))
            blit_rgba_over(canvas, crop_to_element(*sprite, *el), x + dx_px, y);
        else
            blit_rgba_over(canvas, *sprite, x + dx_px, y);
    };
    const auto fill_cost_pill = [&](int px, int py, int pw, int ph, bool alert) {
        const int x0 = std::max(0, px);
        const int y0 = std::max(0, py);
        const int x1 = std::min(static_cast<int>(canvas.width), px + pw);
        const int y1 = std::min(static_cast<int>(canvas.height), py + ph);
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                if (clipped_out(x, y))
                    continue;
                const bool border = (x == px || x == px + pw - 1 || y == py || y == py + ph - 1);
                const std::size_t off =
                    (static_cast<std::size_t>(y) * canvas.width + static_cast<std::size_t>(x)) * 4u;
                if (border) {
                    canvas.pixels[off + 0] = alert ? 228 : 138;
                    canvas.pixels[off + 1] = alert ? 72 : 112;
                    canvas.pixels[off + 2] = alert ? 64 : 74;
                    canvas.pixels[off + 3] = 240;
                } else {
                    canvas.pixels[off + 0] = alert ? 56 : 32;
                    canvas.pixels[off + 1] = alert ? 20 : 25;
                    canvas.pixels[off + 2] = alert ? 18 : 18;
                    canvas.pixels[off + 3] = 232;
                }
            }
        }
    };
    const auto draw_res_counter = [&](const char* mask_name, const std::optional<std::int64_t>& have,
                                      std::int64_t cost, bool is_gold, int dx_px = 0,
                                      int width_override = 0) {
        if (!have || digit_font == nullptr) {
            return;
        }
        const UiMask* m = masks.mask(mask_name);
        if (m == nullptr) {
            return;
        }
        const auto [raw_mx, my] = placement.place(m->anchor, m->pos_x, m->pos_y);
        const int mx = raw_mx + dx_px;
        const int mw = width_override > 0 ? width_override : static_cast<int>(m->size_w);
        const int mh = static_cast<int>(m->size_h);
        const int base_y = my + (mh - kDigitGlyphH) / 2;
        const bool show_cost = dual_cost && cost > 0;
        const std::string have_txt = is_gold ? std::to_string(*have) : fmt_mat(*have);
        const bool short_res = show_cost && *have < cost;
        const assets::Rgba have_img_raw =
            render_info_text(*digit_font, have_txt, short_res ? kCostShort : kCostOkMat);
        // Keep gold and material stocks cleanly padded inside their columns so 3-5 digit stocks
        // render at full crisp font size with breathing room beside the coin/material icons.
        const int pad_l = is_gold ? 6 : (width_override > 0 ? 1 : 2);
        const int pad_r = is_gold ? 4 : (width_override > 0 ? 2 : 2);
        const int max_have_w = std::max(1, mw - pad_l - pad_r);
        const assets::Rgba have_img =
            (static_cast<int>(have_img_raw.width) > max_have_w)
                ? preview_placeholder_fit(have_img_raw, static_cast<unsigned>(max_have_w),
                                          static_cast<unsigned>(mh))
                : have_img_raw;
        const int have_y =
            (have_img.height != have_img_raw.height)
                ? (my + (mh - static_cast<int>(have_img.height)) / 2)
                : base_y;
        const int have_x = mx + pad_l;
        blit_rgba_over(canvas, have_img, have_x, have_y);
        if (show_cost) {
            const std::string cost_txt =
                is_gold ? ("-" + std::to_string(cost)) : ("-" + fmt_mat(cost));
            const auto col = short_res ? kCostShort : (is_gold ? kCostOkGold : kCostOkMat);
            const assets::Rgba cost_img_raw = render_info_text(*digit_font, cost_txt, col);
            const int max_pill_w = is_gold ? 110 : 62;
            const int pill_h = 24;
            const assets::Rgba cost_img =
                (static_cast<int>(cost_img_raw.width) > max_pill_w - 8)
                    ? preview_placeholder_fit(cost_img_raw,
                                              static_cast<unsigned>(max_pill_w - 8),
                                              static_cast<unsigned>(pill_h - 4))
                    : cost_img_raw;
            // Center the cost string by its actual non-transparent ink bounds so the leading '-'
            // sign sits cleanly inside the pill instead of hugging/clipping the border (M-4).
            int ink_x0 = static_cast<int>(cost_img.width);
            int ink_x1 = 0;
            int ink_y0 = static_cast<int>(cost_img.height);
            int ink_y1 = 0;
            for (int sy = 0; sy < static_cast<int>(cost_img.height); ++sy) {
                for (int sx = 0; sx < static_cast<int>(cost_img.width); ++sx) {
                    const std::size_t off =
                        (static_cast<std::size_t>(sy) * cost_img.width +
                         static_cast<std::size_t>(sx)) * 4u;
                    if (cost_img.pixels[off + 3] != 0u) {
                        ink_x0 = std::min(ink_x0, sx);
                        ink_x1 = std::max(ink_x1, sx + 1);
                        ink_y0 = std::min(ink_y0, sy);
                        ink_y1 = std::max(ink_y1, sy + 1);
                    }
                }
            }
            const bool has_ink = (ink_x1 > ink_x0 && ink_y1 > ink_y0);
            const int ink_w = has_ink ? (ink_x1 - ink_x0) : static_cast<int>(cost_img.width);
            const int ink_h = has_ink ? (ink_y1 - ink_y0) : static_cast<int>(cost_img.height);
            const int pill_w = std::max(is_gold ? 48 : 34, ink_w + 12);
            const int draw_w = std::min(pill_w, max_pill_w);
            // Center every cost pill directly above the rendered stock digits it deducts from.
            const int target_cx = have_x + static_cast<int>(have_img.width) / 2;
            const int raw_pill_x = target_cx - draw_w / 2;
            const int max_x = is_gold ? std::min(130 - draw_w, static_cast<int>(canvas.width) - draw_w - 2)
                                      : (static_cast<int>(canvas.width) - draw_w - 2);
            const int pill_x = std::clamp(raw_pill_x, 2, std::max(2, max_x));
            const int pill_y = std::max(2, my - pill_h - 2);
            fill_cost_pill(pill_x, pill_y, draw_w, pill_h, short_res);
            const int cost_x =
                pill_x + (draw_w - ink_w) / 2 - (has_ink ? ink_x0 : 0);
            const int cost_y =
                pill_y + (pill_h - ink_h) / 2 - (has_ink ? ink_y0 : 0);
            blit_rgba_over(canvas, cost_img, cost_x, cost_y);
        }
    };
    draw_res_counter("gold_digits", counters.gold, dual_cost ? counters.armed_cost->gold : 0, true);
    if (materials_shown) {
        const int mat_dx[4] = {0, wide_mat_slots ? 18 : 0, wide_mat_slots ? 36 : 0,
                               wide_mat_slots ? 54 : 0};
        const int mat_w = wide_mat_slots ? 44 : 0;
        const int mat_tx_off = wide_mat_slots ? 2 : 0;
        blit_el_dx("baumat_tools", mat_dx[0]);
        blit_el_dx("baumat_wood", mat_dx[1]);
        blit_el_dx("baumat_bricks", mat_dx[2]);
        blit_el_dx("baumat_marble", mat_dx[3]);
        draw_res_counter("baumat_tools_d", counters.tools,
                         dual_cost ? counters.armed_cost->tools : 0, false,
                         mat_dx[0] + mat_tx_off, mat_w);
        draw_res_counter("baumat_wood_d", counters.wood,
                         dual_cost ? counters.armed_cost->wood : 0, false,
                         mat_dx[1] + mat_tx_off, mat_w);
        draw_res_counter("baumat_bricks_d", counters.bricks,
                         dual_cost ? counters.armed_cost->bricks : 0, false,
                         mat_dx[2] + mat_tx_off, mat_w);
        draw_res_counter("baumat_marble_d", counters.marble,
                         dual_cost ? counters.armed_cost->marble : 0, false,
                         mat_dx[3] + mat_tx_off, mat_w);
    }
    blit_el("fragezeichen");
    // UI-STATUS-1 B: the fertility row + authentic STATUSBAR_BALKEN green availability bars
    // (100% when crop bit is in Island::crops, else 50%, 5x29 at x+25).
    for (std::size_t k = 0; k < counters.fertility.size() && k < fertility_slot_count(hud); ++k) {
        const UiElement* el = hud.element(fertility_slot_name(k));
        if (el != nullptr) {
            blit_el(el->name, el->tex_id.value_or(0) + static_cast<int>(counters.fertility[k]));
            const int pct = k < counters.fertility_pct.size() ? int{counters.fertility_pct[k]} : 100;
            const auto bp = placement.place(el->anchor, el->pos_x, el->pos_y);
            const int bx = bp.first + 25;
            const int by = bp.second + 1;
            const int bw = 5;
            const int bh = 27;
            const int fill_h = (bh - 2) * std::clamp(pct, 0, 100) / 100;
            for (int py = by; py < by + bh; ++py) {
                for (int px = bx; px < bx + bw; ++px) {
                    if (px < 0 || py < 0 || px >= canvas.width || py >= canvas.height ||
                        clipped_out(px, py)) {
                        continue;
                    }
                    const bool border = (px == bx || px == bx + bw - 1 || py == by || py == by + bh - 1);
                    const bool filled = !border && py >= (by + bh - 1 - fill_h);
                    const std::size_t off =
                        (static_cast<std::size_t>(py) * canvas.width + static_cast<std::size_t>(px)) * 4u;
                    if (border) {
                        canvas.pixels[off + 0] = 28;
                        canvas.pixels[off + 1] = 22;
                        canvas.pixels[off + 2] = 16;
                        canvas.pixels[off + 3] = 240;
                    } else if (filled) {
                        canvas.pixels[off + 0] = pct >= 90 ? 64 : 184;
                        canvas.pixels[off + 1] = pct >= 90 ? 224 : 204;
                        canvas.pixels[off + 2] = pct >= 90 ? 64 : 56;
                        canvas.pixels[off + 3] = 255;
                    } else {
                        canvas.pixels[off + 0] = 36;
                        canvas.pixels[off + 1] = 30;
                        canvas.pixels[off + 2] = 24;
                        canvas.pixels[off + 3] = 200;
                    }
                }
            }
        }
    }
    if (residents_shown) {
        const int res_dx = (materials_shown && wide_mat_slots) ? 45 : 0;
        blit_el_dx("einwohner", res_dx);
        if (counters.residents) {
            if (const auto pos = digit_origin("einwohner_digits")) {
                const int rx = pos->first + res_dx + (res_dx != 0 ? 2 : 0);
                const int max_rw = res_dx != 0 ? 59 : 104;
                if (digit_font != nullptr) {
                    const assets::Rgba raw =
                        render_info_text(*digit_font, std::to_string(*counters.residents));
                    const assets::Rgba img =
                        (static_cast<int>(raw.width) > max_rw)
                            ? preview_placeholder_fit(raw, static_cast<unsigned>(max_rw), 35u)
                            : raw;
                    const int ry = (img.height != raw.height)
                                       ? (pos->second + (kDigitGlyphH - static_cast<int>(img.height)) / 2)
                                       : pos->second;
                    blit_rgba_over(canvas, img, rx, ry);
                }
            }
        }
    }
    blit_el("zoom_plus");
    blit_el("zoom_minus");
    blit_el("lupe");
    blit_el("compass_w");
    blit_el("compass_e");
    // UI-WINDOW-1 fix round R2: the selected tab's panel, static chrome only (hud.txt `panel`;
    // its names and figures are UI-TABS-1).
    draw_panel(hud, screen,
               [&](const std::string& name, std::optional<int> tid) { blit_el(name, tid); });
    // UI-TABS-1 stage B: the balance pages' figures over the panel.
    draw_balance_rows(
        cache, hud, placement, screen, counters,
        [&](const assets::Rgba& image, int x, int y) { blit_rgba_over(canvas, image, x, y); });

    if (is_construction) {
        blit_el("plankegross");
        draw_centred_text(
            cache, hud, placement, "plank_text",
            plank_text_of(cache, hud, construction, screen.category),
            [&](const assets::Rgba& image, int x, int y) { blit_rgba_over(canvas, image, x, y); });
        draw_category_tabs(
            hud, construction, screen.category,
            [&](const std::string& name, std::optional<int> tid) { blit_el(name, tid); });
        if (placement_open) {
            blit_el("info_panel");
            blit_el("infoexit");
            if (info == nullptr || info->can_rotate) {
                blit_el("rotate_left");
                blit_el("rotate_right");
            }
            // Not betriebskosten: its icon is already part of INFOUNTERGRUND, and blitting
            // B_Betriebskosten.tex on top changes 1477 pixels the original does not change
            // (UI-INFO-1).
            if (info != nullptr) {
                draw_info_content(
                    cache, hud, placement, *info, anlagen,
                    [&](const assets::Rgba& image, int x, int y) {
                        blit_rgba_over(canvas, image, x, y);
                    },
                    &counters);
            }
        } else {
            // ADR 0004 row 5: 660 while demolishing, 659 otherwise.
            blit_el("abrissicon", demolish_mode ? 660 : 659);

            const auto [ox, oy] = placement.place(
                construction.grid.anchor, construction.grid.origin_x, construction.grid.origin_y);
            const int stride = construction.grid.cell_px;
            const auto* cat = construction.category(screen.category);
            const int thumb = cat ? cat->thumb_tex : 0;

            const UiElement* lock_el = hud.element("no_klick");
            const int lock_id = lock_el && lock_el->tex_id ? *lock_el->tex_id : 56;
            const std::string lock_file =
                (lock_el && !lock_el->file.empty()) ? lock_el->file : "toolgfx/fenster.tex";
            const auto lock_sprite = cache.decode(lock_file, lock_id);

            for (const auto& cell : construction.cells) {
                if (cell.category != screen.category)
                    continue;
                const int x = ox + cell.col * stride;
                const int y = oy + cell.row * stride;
                const bool allowed = live_allowed(eligibility, sim::TypeId{cell.id});
                if (allowed && thumb != 0) {
                    const auto icon = cache.decode("toolgfx/fenster.tex",
                                                   cell_icon_tex_id(thumb, cell.col, cell.row));
                    if (icon)
                        blit_rgba_over(canvas, *icon, x, y);
                } else if (!allowed && lock_sprite) {
                    blit_rgba_over(canvas, *lock_sprite, x, y);
                }
            }
        }
    }

    // ADR 0004 row 18 (W4-NEXT-2 K): same split and same measured-only elements as
    // draw_live_screen_xrgb's own copy of this block.
    if (!is_construction && selected_house) {
        blit_el("pionier_bk");
        blit_el("house_portrait");
        blit_el("need_icon_0");
    }

    // ADR 0004 row 10: "parchment over the map, HUD chrome stays";
    // drawn last, same reasoning as draw_live_screen_xrgb's own copy of this comment.
    // On widescreen (>1024x768) center the pause modal cleanly by (+dx/2, +dy/2); at 1024x768
    // dx=dy=0 so reference shots stay pixel-identical.
    if (paused) {
        const int pdx = placement.dx / 2;
        const int pdy = placement.dy / 2;
        auto blit_paused = [&](const char* name) {
            const UiElement* el = hud.element(name);
            if (el == nullptr || !el->has_pos || !el->tex_id)
                return;
            if (const auto img = cache.decode(el->file, *el->tex_id)) {
                const auto [x, y] = placement.place(el->anchor, el->pos_x, el->pos_y);
                blit_rgba_over(canvas, *img, x + pdx, y + pdy);
            }
        };
        blit_paused("pause_parchment");
        blit_paused("pause_button");
        // UI-PAUSE-1: the box's text and the button's label (MainSmall.zei, glyph-exact on
        // f15_pause).
        for (const char* name : {"pause_text", "pause_label"}) {
            draw_centred_text(cache, hud, placement, name, fixed_text_of(cache, hud, name),
                              [&](const assets::Rgba& image, int x, int y) {
                                  blit_rgba_over(canvas, image, x + pdx, y + pdy);
                              });
        }
    }

    return "";
}

formats::Result<assets::Rgba, std::string>
draw_live_screen_rgba(int w, int h, const HudLayout& hud, const ConstructionLayout& construction,
                      const MaskLayout& masks, const UiMockSpec& screen, UiTexCache& cache,
                      const std::vector<std::pair<sim::TypeId, bool>>* eligibility,
                      const HudCounters& counters, bool placement_open, bool demolish_mode,
                      bool paused, bool selected_house, const InfoPanelContent* info,
                      const formats::anlagen::AnlagenFile* anlagen, const MinimapOverlay* minimap) {
    assets::Rgba canvas;
    std::string error = draw_live_screen_rgba_into(
        canvas, w, h, hud, construction, masks, screen, cache, eligibility, counters,
        placement_open, demolish_mode, paused, selected_house, info, anlagen, minimap);
    if (!error.empty())
        return error;
    return canvas;
}

void blit_ui_rgba_over(assets::Rgba& dst, const assets::Rgba& src, int x, int y) {
    blit_rgba_over(dst, src, x, y);
}

namespace {

assets::Rgba add_dark_halo(const assets::Rgba& src) {
    if (src.width == 0u || src.height == 0u) {
        return src;
    }
    assets::Rgba out;
    out.width = src.width + 2u;
    out.height = src.height + 2u;
    out.pixels.assign(std::size_t{out.width} * out.height * 4u, 0u);
    auto set_halo = [&](unsigned ox, unsigned oy) {
        const std::size_t idx = (std::size_t{oy} * out.width + ox) * 4u;
        if (out.pixels[idx + 3] == 0u) {
            out.pixels[idx + 0] = 16u;
            out.pixels[idx + 1] = 12u;
            out.pixels[idx + 2] = 8u;
            out.pixels[idx + 3] = 220u;
        }
    };
    for (unsigned y = 0u; y < src.height; ++y) {
        for (unsigned x = 0u; x < src.width; ++x) {
            const std::size_t si = (std::size_t{y} * src.width + x) * 4u;
            if (src.pixels[si + 3] == 0u) {
                continue;
            }
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    if (dx != 0 || dy != 0) {
                        set_halo(static_cast<unsigned>(static_cast<int>(x) + 1 + dx),
                                 static_cast<unsigned>(static_cast<int>(y) + 1 + dy));
                    }
                }
            }
        }
    }
    for (unsigned y = 0u; y < src.height; ++y) {
        for (unsigned x = 0u; x < src.width; ++x) {
            const std::size_t si = (std::size_t{y} * src.width + x) * 4u;
            if (src.pixels[si + 3] == 0u) {
                continue;
            }
            const std::size_t di = (std::size_t{y + 1u} * out.width + (x + 1u)) * 4u;
            std::copy_n(src.pixels.data() + si, 4u, out.pixels.data() + di);
        }
    }
    return out;
}

void blit_rgba_over_clipped(assets::Rgba& dst, const assets::Rgba& src, int x, int y,
                            int cx0, int cy0, int cx1, int cy1) {
    const int x0 = std::max(0, cx0);
    const int y0 = std::max(0, cy0);
    const int x1 = std::min(static_cast<int>(dst.width), cx1);
    const int y1 = std::min(static_cast<int>(dst.height), cy1);
    if (x0 >= x1 || y0 >= y1) {
        return;
    }
    for (unsigned sy = 0u; sy < src.height; ++sy) {
        const int dy = y + static_cast<int>(sy);
        if (dy < y0 || dy >= y1) {
            continue;
        }
        for (unsigned sx = 0u; sx < src.width; ++sx) {
            const int dx = x + static_cast<int>(sx);
            if (dx < x0 || dx >= x1) {
                continue;
            }
            const std::size_t si = (std::size_t{sy} * src.width + sx) * 4u;
            const std::uint8_t a = src.pixels[si + 3];
            if (a == 0u) {
                continue;
            }
            const std::size_t di = (std::size_t{static_cast<unsigned>(dy)} * dst.width +
                                    static_cast<unsigned>(dx)) * 4u;
            if (a == 255u) {
                std::copy_n(src.pixels.data() + si, 4u, dst.pixels.data() + di);
            } else {
                const int inv = 255 - int{a};
                for (int c = 0; c < 3; ++c) {
                    dst.pixels[di + c] = static_cast<std::uint8_t>(
                        (int{src.pixels[si + c]} * int{a} + int{dst.pixels[di + c]} * inv) / 255);
                }
                dst.pixels[di + 3] = static_cast<std::uint8_t>(
                    std::min(255, int{a} + (int{dst.pixels[di + 3]} * inv) / 255));
            }
        }
    }
}

std::string fit_ui_text_ellipsis(const formats::zei::CharSet& font, const std::string& text,
                                 unsigned max_w, std::array<std::uint8_t, 3> fill) {
    if (max_w == 0u || text.empty()) {
        return text;
    }
    if (render_info_text(font, text, fill).width <= max_w) {
        return text;
    }
    const std::string ell = "...";
    if (render_info_text(font, ell, fill).width > max_w) {
        return {};
    }
    // Collect UTF-8 codepoint boundary offsets so multi-byte umlauts are never split.
    std::vector<std::size_t> cuts;
    cuts.reserve(text.size() + 1);
    cuts.push_back(0u);
    for (std::size_t i = 0; i < text.size();) {
        const auto b = static_cast<unsigned char>(text[i]);
        std::size_t step = 1u;
        if ((b & 0xE0u) == 0xC0u) step = 2u;
        else if ((b & 0xF0u) == 0xE0u) step = 3u;
        else if ((b & 0xF8u) == 0xF0u) step = 4u;
        i = std::min(text.size(), i + step);
        cuts.push_back(i);
    }
    std::size_t lo = 0u;
    std::size_t hi = cuts.size() - 1u;
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo + 1u) / 2u;
        std::string cand = text.substr(0, cuts[mid]);
        while (!cand.empty() && cand.back() == ' ') {
            cand.pop_back();
        }
        cand += ell;
        if (render_info_text(font, cand, fill).width <= max_w) {
            lo = mid;
        } else {
            hi = mid - 1u;
        }
    }
    std::string out = text.substr(0, cuts[lo]);
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out + ell;
}

} // namespace

void draw_ui_text_rgba(assets::Rgba& dst, UiTexCache& cache_wrapper, const std::string& text, int x,
                       int y, bool centred, int box_w, std::array<std::uint8_t, 3> fill,
                       bool right_aligned, bool dark_halo) {
    if (text.empty()) {
        return;
    }
    const formats::zei::CharSet* font = cache_wrapper.impl().font("toolgfx/mainsmall.zei");
    if (font == nullptr) {
        return;
    }
    const int pad = dark_halo ? 1 : 0;
    const unsigned fit_w =
        (box_w > 2 * pad) ? static_cast<unsigned>(box_w - 2 * pad) : 0u;
    const std::string shown =
        fit_w > 0u ? fit_ui_text_ellipsis(*font, text, fit_w, fill) : text;
    if (shown.empty()) {
        return;
    }
    assets::Rgba img = render_info_text(*font, shown, fill);
    if (dark_halo) {
        img = add_dark_halo(img);
    }
    int dx = x - pad;
    if (centred && box_w > 0) {
        dx = centred_text_x(x, static_cast<unsigned>(box_w), img.width);
    } else if (right_aligned && box_w > 0) {
        dx = x + box_w - static_cast<int>(img.width);
    }
    blit_rgba_over(dst, img, dx, y - pad);
}

void draw_ui_text_in_rect_rgba(assets::Rgba& dst, UiTexCache& cache_wrapper,
                               const std::string& text, int rx, int ry, int rw, int rh,
                               std::array<std::uint8_t, 3> fill, bool dark_halo) {
    if (text.empty() || rw <= 0 || rh <= 0) {
        return;
    }
    const formats::zei::CharSet* font = cache_wrapper.impl().font("toolgfx/mainsmall.zei");
    if (font == nullptr) {
        return;
    }
    const int pad = dark_halo ? 1 : 0;
    const unsigned fit_w = (rw > 2 * pad) ? static_cast<unsigned>(rw - 2 * pad) : 0u;
    const std::string shown =
        fit_w > 0u ? fit_ui_text_ellipsis(*font, text, fit_w, fill) : text;
    if (shown.empty()) {
        return;
    }
    assets::Rgba img = render_info_text(*font, shown, fill);
    if (dark_halo) {
        img = add_dark_halo(img);
    }
    int ix0 = static_cast<int>(img.width), iy0 = static_cast<int>(img.height);
    int ix1 = -1, iy1 = -1;
    for (unsigned py = 0u; py < img.height; ++py) {
        for (unsigned px = 0u; px < img.width; ++px) {
            if (img.pixels[(std::size_t{py} * img.width + px) * 4u + 3] != 0u) {
                ix0 = std::min(ix0, static_cast<int>(px));
                iy0 = std::min(iy0, static_cast<int>(py));
                ix1 = std::max(ix1, static_cast<int>(px));
                iy1 = std::max(iy1, static_cast<int>(py));
            }
        }
    }
    if (ix1 < ix0 || iy1 < iy0) {
        return;
    }
    const int ink_w = ix1 - ix0 + 1;
    const int ink_h = iy1 - iy0 + 1;
    const int dx = (ink_w <= rw) ? (rx + (rw - ink_w) / 2 - ix0) : (rx - ix0);
    const int dy = ry + (rh - ink_h) / 2 - iy0;
    blit_rgba_over_clipped(dst, img, dx, dy, rx, ry, rx + rw, ry + rh);
}

int draw_ui_text_wrapped_rgba(assets::Rgba& dst, UiTexCache& cache_wrapper, const std::string& text,
                              int x, int y, int box_w, int line_step, int max_lines, bool centred,
                              std::array<std::uint8_t, 3> fill) {
    if (text.empty() || max_lines <= 0) {
        return 0;
    }
    const formats::zei::CharSet* font = cache_wrapper.impl().font("toolgfx/mainsmall.zei");
    if (font == nullptr) {
        return 0;
    }
    const unsigned max_w = box_w > 0 ? static_cast<unsigned>(box_w) : 0u;
    std::vector<std::string> lines;
    if (max_w == 0u || max_lines == 1 || render_info_text(*font, text, fill).width <= max_w) {
        lines.push_back(text);
    } else {
        std::size_t pos = 0;
        while (pos < text.size() && static_cast<int>(lines.size()) < max_lines) {
            while (pos < text.size() && text[pos] == ' ') {
                ++pos;
            }
            if (pos >= text.size()) {
                break;
            }
            if (static_cast<int>(lines.size()) + 1 == max_lines) {
                lines.push_back(text.substr(pos));
                break;
            }
            std::string cur;
            std::size_t best_end = pos;
            std::size_t scan = pos;
            while (scan < text.size()) {
                const std::size_t sp = text.find(' ', scan);
                const std::size_t next_end = sp == std::string::npos ? text.size() : sp;
                const std::string cand = text.substr(pos, next_end - pos);
                if (render_info_text(*font, cand, fill).width <= max_w) {
                    cur = cand;
                    best_end = next_end;
                    if (sp == std::string::npos) {
                        break;
                    }
                    scan = sp + 1;
                } else {
                    break;
                }
            }
            if (cur.empty()) {
                const std::size_t sp = text.find(' ', pos);
                best_end = sp == std::string::npos ? text.size() : sp;
                cur = text.substr(pos, best_end - pos);
            }
            lines.push_back(std::move(cur));
            pos = best_end;
        }
    }
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const assets::Rgba img = render_info_text(*font, lines[i], fill);
        int dx = x;
        if (centred && box_w > 0) {
            dx = centred_text_x(x, static_cast<unsigned>(box_w), img.width);
        }
        // Clamp within [x, x + box_w] if a single unbreakable token still slightly exceeds box_w.
        if (box_w > 0 && img.width <= static_cast<unsigned>(box_w)) {
            dx = std::clamp(dx, x, x + box_w - static_cast<int>(img.width));
        }
        blit_rgba_over(dst, img, dx, y + static_cast<int>(i) * line_step);
    }
    return static_cast<int>(lines.size());
}

void draw_ui_building_preview_rgba(assets::Rgba& dst, UiTexCache& cache_wrapper,
                                   const formats::anlagen::AnlagenFile& anlagen, sim::TypeId type,
                                   std::uint8_t rotation, int box_x, int box_y, int box_w,
                                   int box_h) {
    if (box_w <= 0 || box_h <= 0) {
        return;
    }
    // Omit CONPO2 entrance arrows in placed-building inspector thumbnails so tiny green corner
    // arrow specks do not appear around shops/workshops (construction info panel still draws them).
    const assets::Rgba* sprite = cache_wrapper.impl().preview_canvas(
        type.v, rotation, anlagen, std::nullopt);
    if (sprite == nullptr) {
        return;
    }
    const unsigned bw = static_cast<unsigned>(box_w);
    const unsigned bh = static_cast<unsigned>(box_h);
    const bool fits = sprite->width <= bw && sprite->height <= bh;
    assets::Rgba fitted = fits ? *sprite : preview_placeholder_fit(*sprite, bw, bh);
    for (std::size_t i = 3; i < fitted.pixels.size(); i += 4) {
        if (fitted.pixels[i] != 0) {
            fitted.pixels[i] = 255;
        }
    }
    const int x = box_x + (box_w - static_cast<int>(fitted.width)) / 2;
    const int y = box_y + (box_h - static_cast<int>(fitted.height)) / 2;
    assets::Rgba silhouette = fitted;
    for (std::size_t i = 0; i + 3 < silhouette.pixels.size(); i += 4) {
        if (silhouette.pixels[i + 3] != 0) {
            silhouette.pixels[i] = kPreviewShadow[0];
            silhouette.pixels[i + 1] = kPreviewShadow[1];
            silhouette.pixels[i + 2] = kPreviewShadow[2];
            silhouette.pixels[i + 3] = 255;
        }
    }
    blit_rgba_over(dst, clip_to(silhouette, x + 5, y + 10, box_x, box_y, box_w, box_h), x + 5,
                   y + 10);
    blit_rgba_over(dst, clip_to(fitted, x, y, box_x, box_y, box_w, box_h), x, y);
}

} // namespace anno::app
