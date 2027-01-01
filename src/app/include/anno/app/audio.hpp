#pragma once

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>

#include <anno/app/user_profile.hpp>
#include <anno/audio/audio.hpp>
#include <anno/sim/world.hpp>
#include <anno/ui/state.hpp>

namespace anno::app {

// Keep the mix in one profile entry. Save a gesture once, with enough precision for
// the controls and mixer to agree after a restart, independent of the OS locale.
inline bool save_audio_profile(const std::filesystem::path& saves, const ui::AudioSettings& s) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<float>::max_digits10) << s.master << ' '
        << s.music << ' ' << s.sfx << ' ' << s.speech << ' ' << s.muted << ' '
        << s.speech_category_mask;
    return save_profile_value(saves, "audio", out.str());
}

inline ui::AudioSettings load_audio_profile(const std::filesystem::path& saves) {
    std::istringstream in(load_profile_value(saves, "audio").value_or(""));
    in.imbue(std::locale::classic());
    ui::AudioSettings s;
    if (!(in >> s.master >> s.music >> s.sfx >> s.speech >> s.muted)) {
        return {};
    }
    if (in >> s.speech_category_mask) {
        s.speech_category_mask &= 0x7FFu;
    } else {
        in.clear();
        s.speech_category_mask = 0x7FFu;
    }
    if (!(in >> std::ws).eof()) {
        return {};
    }
    for (float v : {s.master, s.music, s.sfx, s.speech}) {
        if (!(v >= 0.0F && v <= 1.0F)) {
            return {};
        }
    }
    return s;
}

inline audio::AudioSettings mixer_settings(const ui::AudioSettings& s, bool force_mute) {
    return {s.master, s.music, s.sfx, s.speech, s.muted || force_mute, s.speech_category_mask};
}

/// What other apps leave to the game (Android's audio focus). GameActivity sends these numbers.
enum class AudioFocus : int {
    Silent = 0,  ///< a call or an assistant: nothing at all
    Quiet = 1,   ///< a short message is spoken over the game
    NoMusic = 2, ///< another app plays its music: the game's own would only disturb
    Full = 3,
};

inline audio::AudioSettings with_focus(audio::AudioSettings s, AudioFocus focus) {
    s.muted = s.muted || focus == AudioFocus::Silent;
    if (focus == AudioFocus::Quiet) {
        s.master *= 0.25F;
    }
    if (focus == AudioFocus::NoMusic) {
        s.music = 0.0F;
    }
    return s;
}

struct SettlementListener {
    static constexpr double reach = 20.0;
    double x, y;
    float width_tiles, height_tiles;
    std::uint8_t rotation;
    /// Normalized screen pixels per tile (zoom_now / max(1, win_h/1080)); 84 = close-up 1:1.
    float norm_tile_px = 84.0F;

    float zoom_attenuation() const {
        // Full ambience close-up (>= 68px), fading to silent by zoom group 2 (<= 30px)
        // so village voice barks and woodchopping stay muted in island overview.
        return std::clamp((norm_tile_px - 30.0F) / 38.0F, 0.0F, 1.0F);
    }

    float gain_with_reach(double dx, double dy, double custom_reach) const {
        // The two isometric screen axes exchange places on odd camera turns.
        if (rotation & 1u) {
            dy = -dy;
        }
        if (std::abs(dx - dy) >= width_tiles || std::abs(dx + dy) >= height_tiles ||
            custom_reach <= 0.0) {
            return 0.0F;
        }
        const double t =
            std::max(0.0, 1.0 - (dx * dx + dy * dy) / (custom_reach * custom_reach));
        return static_cast<float>(t * t);
    }

    float gain(double dx, double dy) const { return gain_with_reach(dx, dy, reach); }

    audio::Ambience nearby(const sim::World& world, sim::PlayerId viewer) const {
        audio::Ambience levels;
        const float z_atten = zoom_attenuation();
        if (z_atten <= 0.005F) {
            return levels;
        }
        auto has_output = [&](const sim::BuildingType& type, std::string_view name) {
            for (const sim::GoodsId gid : type.output_goods) {
                const auto* gi = world.types().goods(gid);
                if (gi && gi->name == name) {
                    return true;
                }
            }
            return false;
        };
        auto stall_kind_for_good = [&](std::string_view name) -> audio::StallKind {
            if (name == "NAHRUNG" || name == "SALZ") {
                return audio::StallKind::FoodSalt;
            }
            if (name == "LEDER") {
                return audio::StallKind::Leather;
            }
            if (name == "STOFFE") {
                return audio::StallKind::Cloth;
            }
            if (name == "TABAKWAREN" || name == "GEWUERZE") {
                return audio::StallKind::TobaccoSpice;
            }
            if (name == "SEIDESTOFFE" || name == "KLEIDUNG") {
                return audio::StallKind::ClothingSilk;
            }
            if (name == "WEIN") {
                return audio::StallKind::Wine;
            }
            if (name == "LAMPENOEL") {
                return audio::StallKind::LampOil;
            }
            if (name == "SCHMUCK") {
                return audio::StallKind::Jewelry;
            }
            return audio::StallKind::Generic;
        };
        auto building_active = [](const sim::Building& b) {
            if (const auto* farm = std::get_if<sim::Farm>(&b.payload)) {
                return farm->switched_on && !farm->suspended;
            }
            if (const auto* ws = std::get_if<sim::Workshop>(&b.payload)) {
                return ws->switched_on && !ws->suspended;
            }
            return true;
        };

        for (const auto& island : world.islands()) {
            if (!island || island->tiles.x0() > x + reach || island->tiles.y0() > y + reach ||
                x - reach - island->tiles.x0() > island->tiles.width() ||
                y - reach - island->tiles.y0() > island->tiles.height()) {
                continue;
            }
            for (const auto& city : island->cities) {
                if (!city || city->owner != viewer) {
                    continue;
                }
                for (const auto& list : city->index.lists) {
                    for (const auto& b : list.slots) {
                        if (!b) {
                            continue;
                        }
                        const auto* type = world.types().find(b->type);
                        if (!type) {
                            continue;
                        }
                        const auto [w, h] = sim::footprint(*type, b->rotation);
                        const float g = gain(b->x + 0.5 * w - x, b->y + 0.5 * h - y) * z_atten;
                        if (g <= 0.0F) {
                            continue;
                        }
                        const std::string_view ptype = sim::prodtype_name(type->prodtype);
                        if (ptype == "SCHAFFARM" ||
                            (type->cls == sim::RuntimeClass::SmallFarm &&
                             has_output(*type, "WOLLE"))) {
                            if (building_active(*b)) {
                                levels.sheep = std::max(levels.sheep, g);
                            }
                        } else if (type->cls == sim::RuntimeClass::Farm &&
                                   has_output(*type, "HOLZ")) {
                            if (building_active(*b)) {
                                levels.woodcutter = std::max(levels.woodcutter, g);
                            }
                        } else if (ptype == "MARKT" || ptype == "HAUPT" ||
                                   type->cls == sim::RuntimeClass::MarketCombi) {
                            levels.market = std::max(levels.market, g);
                        } else if (type->cls == sim::RuntimeClass::MarketStall) {
                            // Only voice criers for goods the city actually stocks so an early
                            // Leather stall never shouts Cloth lines when Cloth stock is 0 t.
                            for (const sim::GoodsId gid : type->output_goods) {
                                if (gid >= city->stock.stock.size() ||
                                    city->stock.stock[gid] == 0u) {
                                    continue;
                                }
                                const auto* gi = world.types().goods(gid);
                                if (!gi) {
                                    continue;
                                }
                                const auto sk =
                                    static_cast<std::size_t>(stall_kind_for_good(gi->name));
                                levels.stalls[sk] = std::max(levels.stalls[sk], g);
                            }
                        } else if (type->cls == sim::RuntimeClass::Inn) {
                            // Only voice Tavern chatter ("My beer is stronger...") when stocked.
                            if (const auto* inn = std::get_if<sim::Inn>(&b->payload);
                                inn != nullptr && inn->tavern > 0u) {
                                levels.tavern = std::max(levels.tavern, g);
                            }
                        } else if (type->cls == sim::RuntimeClass::Doctor ||
                                   ptype == "BADEHAUS") {
                            levels.doctor = std::max(levels.doctor, g);
                        }
                    }
                }
            }
        }
        return levels;
    }

    /// Spatial gain of the closest own Forester actively chopping a tree (`HarvestStep::Cut`),
    /// so authentic HE axe-chopping WAVs (`Axt1/2`, `Axt Hit Holz`) sync with visible swings.
    [[nodiscard]] float max_chopping_forester_gain(const sim::World& world,
                                                   sim::PlayerId viewer) const {
        const float z_atten = zoom_attenuation();
        if (z_atten <= 0.0F) {
            return 0.0F;
        }
        float best = 0.0F;
        for (const sim::Slot si : world.figures().non_wildlife_slots) {
            const auto& slot = world.figures().list.slots[si];
            if (!slot.has_value() || slot->expiry_stamp.has_value() || slot->owner != viewer ||
                !slot->harvest.has_value() || slot->harvest->step != sim::HarvestStep::Cut) {
                continue;
            }
            const auto* home = world.find_building(slot->home);
            const auto* bt = home != nullptr ? world.types().find(home->type) : nullptr;
            if (bt == nullptr || bt->cls != sim::RuntimeClass::Farm) {
                continue;
            }
            bool produces_wood = false;
            for (const sim::GoodsId gid : bt->output_goods) {
                if (const auto* gi = world.types().goods(gid); gi != nullptr && gi->name == "HOLZ") {
                    produces_wood = true;
                    break;
                }
            }
            if (!produces_wood) {
                continue;
            }
            const double fx = static_cast<double>(slot->pos.x) / 256.0;
            const double fy = static_cast<double>(slot->pos.y) / 256.0;
            best = std::max(best, gain(fx - x, fy - y) * z_atten);
        }
        return best;
    }
};

} // namespace anno::app
