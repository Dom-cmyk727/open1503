// OPEN1503 Audio Engine: PCM + Microsoft IMA-ADPCM WAV decoder (fixes HE ISS-108)
// and SDL3 WASAPI multi-bus mixer (Music, SFX, Speech).
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <anno/formats/game_source.hpp>
#include <anno/formats/result.hpp>

namespace anno::audio {

struct PcmBuffer {
    std::uint32_t sample_rate = 22050;
    std::uint16_t channels = 1;
    std::vector<std::int16_t> samples; // interleaved signed 16-bit PCM
};

/// Decodes PCM (8/16-bit, format 1) and Microsoft IMA-ADPCM (format 0x0011) WAV files.
[[nodiscard]] formats::Result<PcmBuffer, std::string>
decode_wav(std::span<const std::uint8_t> bytes);

[[nodiscard]] formats::Result<PcmBuffer, std::string>
decode_wav_file(const std::filesystem::path& path);

enum class MusicMood : std::uint8_t {
    Menu = 0,
    Normal = 1,
    Upbeat = 2,
    Discover = 3,
    Fight = 4,
    Depressed = 5,
};

enum class CombatAlertKind : std::uint8_t {
    ShipUnderAttack = 0,
    PirateAttack = 1,
    ShipSunk = 2,
    BuildingDestroyed = 3,
    WarDeclared = 4,
};

struct AudioSettings {
    float master = 0.85f;
    float music = 0.60f;
    float sfx = 0.85f;
    float speech = 0.95f;
    bool muted = false;
    /// 11-bit mask matching HE's Sprachausgabe voice notification categories:
    /// 0=Disasters, 1=Reward Buildings, 2=Population, 3=Needs, 4=Happiness, 5=Trade Partners,
    /// 6=Trade Routes, 7=Ship Attacks, 8=Ship Reports, 9=Soldier Attacks, 10=Soldier Reports.
    std::uint32_t speech_category_mask = 0x7FFu;
};

enum class StallKind : std::uint8_t {
    FoodSalt = 0,
    Leather = 1,
    Cloth = 2,
    TobaccoSpice = 3,
    ClothingSilk = 4,
    Wine = 5,
    LampOil = 6,
    Jewelry = 7,
    Generic = 8,
    Count = 9,
};
inline constexpr std::size_t kStallKindCount = static_cast<std::size_t>(StallKind::Count);

/// Nearest visible source per category, attenuated by the camera (0 = inaudible).
struct Ambience {
    float sheep = 0.0F;
    std::array<float, kStallKindCount> stalls{};
    float market = 0.0F;
    float woodcutter = 0.0F;
    float tavern = 0.0F;
    float doctor = 0.0F;

    [[nodiscard]] float max_stall() const {
        float m = 0.0F;
        for (float v : stalls) {
            if (v > m) {
                m = v;
            }
        }
        return m;
    }
};

class AudioEngine {
  public:
    AudioEngine();
    ~AudioEngine();
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    /// Initializes audio output using SDL3 WASAPI (safe no-op if headless/no audio device).
    bool init(const formats::GameSource& source);
    void shutdown();
    [[nodiscard]] bool is_ready() const;

    void set_settings(const AudioSettings& s);
    [[nodiscard]] AudioSettings settings() const;

    void set_music_mood(MusicMood mood);
    void play_sfx(std::string_view relative_sample_name);
    void play_speech(std::string_view relative_speech_name);
    void play_ui_click();
    void play_build_sound();
    void play_demolish_sound();
    void play_tree_clear_sound();
    void play_kontor_sound();
    void play_deposit_discovered_sound(std::uint8_t ore_kind);
    void play_ship_sound();
    void play_ship_order_sound(bool attack = false);
    void play_unit_order_sound();
    void play_shipyard_sound();
    void play_trade_sound();
    void play_fire_alarm_sound();
    void play_cannon_sound(float spatial_gain = 1.0F, bool is_tower = false);
    void play_bow_sound(float spatial_gain = 1.0F);
    void play_wood_chop_sound(float spatial_gain = 1.0F);
    void play_war_alert_sound();
    void play_combat_alert_sound(CombatAlertKind kind);
    void play_unlock_sound();
    void play_notification_sound();
    /// Clears any queued/active world speech lines (e.g. on world reload or scenario switch).
    void clear_speech_queue();
    void update_ambience(Ambience levels, std::uint64_t now_ms);
    [[nodiscard]] std::size_t active_effects() const;
    [[nodiscard]] bool speech_active() const;
    [[nodiscard]] std::size_t queued_speech_count() const;
    [[nodiscard]] std::size_t music_track_count(MusicMood mood) const;
    [[nodiscard]] std::vector<std::string> normal_music_track_names() const;
    [[nodiscard]] bool is_music_track_enabled(std::size_t idx) const;
    void set_music_track_enabled(std::size_t idx, bool enabled);
    void next_music_track();
    void tick(); // pumps looping mood tracks and queued speech cleanly

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace anno::audio
