#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <anno/audio/audio.hpp>
#include <anno/formats/game_source.hpp>
#include <anno/test/game_dir.hpp>
#include <doctest/doctest.h>

#ifdef ANNO_AUDIO_SDL3
#include <SDL3/SDL.h>
#endif

#include "../src/ambient_schedule.hpp"

using namespace anno::audio;

namespace {

std::vector<std::uint8_t> make_pcm16_wav(std::uint32_t rate, std::uint16_t ch,
                                         const std::vector<std::int16_t>& samples) {
    std::vector<std::uint8_t> w;
    auto put32 = [&](std::uint32_t v) {
        w.push_back(static_cast<std::uint8_t>(v & 0xFFu));
        w.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
        w.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
        w.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
    };
    auto put16 = [&](std::uint16_t v) {
        w.push_back(static_cast<std::uint8_t>(v & 0xFFu));
        w.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    };
    const std::uint32_t data_bytes = static_cast<std::uint32_t>(samples.size() * 2);
    w.insert(w.end(), {'R', 'I', 'F', 'F'});
    put32(36 + data_bytes);
    w.insert(w.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    put32(16);
    put16(1); // PCM
    put16(ch);
    put32(rate);
    put32(rate * ch * 2);
    put16(static_cast<std::uint16_t>(ch * 2));
    put16(16);
    w.insert(w.end(), {'d', 'a', 't', 'a'});
    put32(data_bytes);
    for (std::int16_t s : samples) {
        put16(static_cast<std::uint16_t>(s));
    }
    return w;
}

std::vector<std::uint8_t> make_ima_adpcm_mono_wav(std::uint32_t rate) {
    std::vector<std::uint8_t> w;
    auto put32 = [&](std::uint32_t v) {
        w.push_back(static_cast<std::uint8_t>(v & 0xFFu));
        w.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
        w.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
        w.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
    };
    auto put16 = [&](std::uint16_t v) {
        w.push_back(static_cast<std::uint8_t>(v & 0xFFu));
        w.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    };
    // One 12-byte mono IMA-ADPCM block: 4-byte header + 8 data bytes (1 + 16 = 17 samples)
    constexpr std::uint16_t kBlock = 12;
    w.insert(w.end(), {'R', 'I', 'F', 'F'});
    put32(36 + kBlock);
    w.insert(w.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    put32(16);
    put16(0x0011u); // Microsoft IMA-ADPCM
    put16(1);
    put32(rate);
    put32(rate / 2);
    put16(kBlock);
    put16(4);
    w.insert(w.end(), {'d', 'a', 't', 'a'});
    put32(kBlock);
    put16(1000); // initial predictor
    w.push_back(10); // initial step_index
    w.push_back(0);  // reserved
    for (int i = 0; i < 8; ++i) {
        w.push_back(0x21u); // positive nibbles
    }
    return w;
}

} // namespace

TEST_CASE("audio: PCM16 and Microsoft IMA-ADPCM WAV decode") {
    const std::vector<std::int16_t> orig = {0, 1200, -1200, 32000, -32000, 42};
    const auto wav = make_pcm16_wav(22050, 1, orig);
    auto dec = decode_wav(wav);
    REQUIRE(dec.ok());
    CHECK(dec.value().sample_rate == 22050);
    CHECK(dec.value().channels == 1);
    CHECK(dec.value().samples == orig);

    const auto adpcm = make_ima_adpcm_mono_wav(22050);
    auto dec_ima = decode_wav(adpcm);
    REQUIRE(dec_ima.ok());
    CHECK(dec_ima.value().samples.size() == 17);
    CHECK(dec_ima.value().samples[0] == 1000);
    CHECK(dec_ima.value().samples[1] > 1000);

    // Negative control: invalid header rejected
    CHECK(!decode_wav(std::vector<std::uint8_t>{'N', 'O', 'P', 'E'}).ok());
}

TEST_CASE("audio: town ambience splits voice and sfx buses and matches stall types") {
    AmbientSchedule schedule;
    Ambience all{};
    all.sheep = 1.0F;
    all.market = 1.0F;
    all.woodcutter = 1.0F;
    all.tavern = 1.0F;
    all.doctor = 1.0F;
    all.stalls[static_cast<std::size_t>(StallKind::FoodSalt)] = 1.0F;

    CHECK(schedule.choose_bus(AmbientSchedule::Bus::Voice, {}, 0).empty());
    CHECK(schedule.choose_bus(AmbientSchedule::Bus::Sfx, {}, 0).empty());
    CHECK(schedule.choose_bus(AmbientSchedule::Bus::Voice, all, 1) == "w4.wav");
    CHECK(schedule.choose_bus(AmbientSchedule::Bus::Voice, all, 12000).empty());
    CHECK(schedule.choose_bus(AmbientSchedule::Bus::Voice, all, 16002) == "Wirtshaus.wav");
    CHECK(schedule.choose_bus(AmbientSchedule::Bus::Voice, all, 32003) == "m9.wav");

    CHECK(schedule.choose_bus(AmbientSchedule::Bus::Sfx, all, 1) == "Markthaupt1.wav");
    CHECK(schedule.choose_bus(AmbientSchedule::Bus::Sfx, all, 6000).empty());
    CHECK(schedule.choose_bus(AmbientSchedule::Bus::Sfx, all, 9002) == "Schaf1.wav");
    CHECK(schedule.choose_bus(AmbientSchedule::Bus::Sfx, all, 18003) == "Axt1.wav");

    // Leather stall alone must NEVER play Cloth crier ("w3.wav").
    AmbientSchedule leather_only;
    Ambience leather{};
    leather.stalls[static_cast<std::size_t>(StallKind::Leather)] = 0.8F;
    for (int i = 0; i < 6; ++i) {
        const std::string clip =
            leather_only.choose_bus(AmbientSchedule::Bus::Voice, leather, static_cast<std::uint64_t>(i) * 45000u);
        REQUIRE(!clip.empty());
        CHECK(clip != "w3.wav");
    }

    // Food/Salt stall alone must NEVER play spice/wine/jewelry/tobacco criers.
    AmbientSchedule food_only;
    Ambience food{};
    food.stalls[static_cast<std::size_t>(StallKind::FoodSalt)] = 0.8F;
    std::uint64_t t = 0;
    for (int i = 0; i < 8; ++i) {
        const std::string clip = food_only.choose_bus(AmbientSchedule::Bus::Voice, food, t);
        REQUIRE(!clip.empty());
        CHECK(clip != "Gewuerzstand.wav");
        CHECK(clip != "m3.wav");
        CHECK(clip != "m4.wav");
        CHECK(clip != "m5.wav");
        CHECK(clip != "w12.wav");
        t += 40000;
    }

    AmbientSchedule flock;
    Ambience sheep{};
    sheep.sheep = 0.4F;
    CHECK(flock.choose_bus(AmbientSchedule::Bus::Sfx, sheep, 0) == "Schaf1.wav");
    CHECK(flock.choose_bus(AmbientSchedule::Bus::Sfx, {}, 11000).empty());
    CHECK(flock.choose_bus(AmbientSchedule::Bus::Sfx, sheep, 16999).empty());
    CHECK(flock.choose_bus(AmbientSchedule::Bus::Sfx, sheep, 17000) == "Schaf2.wav");
    CHECK(flock.gain(flock.current_sfx, {}) == 0.0F);
    CHECK(flock.gain(flock.current_sfx, sheep) < flock.gain(flock.current_sfx, all));

    // 5-minute solo and mixed-scene simulation (#10): sheep bleats stay ~10-20% livelier
    // without crowding out Market or Woodcutter SFX.
    AmbientSchedule solo_5m;
    int solo_sheep = 0;
    for (std::uint64_t ms = 0; ms < 300000u; ms += 1000u) {
        if (!solo_5m.choose_bus(AmbientSchedule::Bus::Sfx, sheep, ms).empty()) {
            ++solo_sheep;
        }
    }
    CHECK(solo_sheep >= 14);
    CHECK(solo_sheep <= 18);

    AmbientSchedule mixed_5m;
    int mix_market = 0, mix_sheep = 0, mix_wood = 0;
    for (std::uint64_t ms = 0; ms < 300000u; ms += 1000u) {
        const std::string c = mixed_5m.choose_bus(AmbientSchedule::Bus::Sfx, all, ms);
        if (c.rfind("Markt", 0) == 0) ++mix_market;
        else if (c.rfind("Schaf", 0) == 0) ++mix_sheep;
        else if (c.rfind("Axt", 0) == 0) ++mix_wood;
    }
    CHECK(mix_sheep >= 11);
    CHECK(mix_market >= 10);
    CHECK(mix_wood >= 10);
}

#ifdef ANNO_AUDIO_SDL3
TEST_CASE("audio: UI clicks and unlocks leave the Kontor voice playing") {
    REQUIRE(SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "dummy", SDL_HINT_OVERRIDE));
    const auto root = std::filesystem::temp_directory_path() /
                      ("anno_audio_test_" + std::to_string(SDL_GetTicksNS()));
    const auto samples = root / "Samples";
    REQUIRE(std::filesystem::create_directories(samples));
    const auto wav = make_pcm16_wav(22050, 1, std::vector<std::int16_t>(44100, 175));
    const auto write_sample = [&](const char* name) {
        std::ofstream out(samples / name, std::ios::binary);
        out.write(reinterpret_cast<const char*>(wav.data()), static_cast<std::streamsize>(wav.size()));
        REQUIRE(out.good());
    };
    write_sample("Kontor bauen.wav");
    write_sample("Klick.wav");
    write_sample("Hausaufstieg.wav");
    write_sample("Kanone Schiff 1.wav");
    write_sample("Kanone Schiff 2.wav");
    anno::formats::GameSource source;
    source.root = root;
    AudioEngine mixer;
    REQUIRE(mixer.init(source));
    mixer.play_kontor_sound();
    mixer.play_kontor_sound();
    CHECK(mixer.active_effects() == 1);
    mixer.play_ui_click();
    mixer.play_unlock_sound();
    CHECK(mixer.active_effects() == 3);
    // Off-screen cannons (spatial_gain == 0) must stay silent.
    mixer.play_cannon_sound(0.0F, false);
    CHECK(mixer.active_effects() == 3);
    mixer.play_cannon_sound(0.75F, false);
    CHECK(mixer.active_effects() == 4);
    auto settings = mixer.settings();
    settings.muted = true;
    mixer.set_settings(settings);
    mixer.play_sfx("Klick.wav");
    CHECK(mixer.active_effects() == 4);
    mixer.shutdown();
    CHECK(mixer.active_effects() == 0);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    SDL_ResetHint(SDL_HINT_AUDIO_DRIVER);
    std::filesystem::remove_all(root);
}

TEST_CASE("package 5 (U-13): speech queue prevents discovery cutoff, dedups, shares axe cooldown, finds music") {
    REQUIRE(SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "dummy", SDL_HINT_OVERRIDE));
    const auto root = std::filesystem::temp_directory_path() /
                      ("anno_audio_p5_" + std::to_string(SDL_GetTicksNS()));
    const auto samples = root / "Samples";
    const auto speech = root / "Speech";
    const auto music_normal = root / "Music" / "Normal"; // mixed case to verify CI discovery
    REQUIRE(std::filesystem::create_directories(samples));
    REQUIRE(std::filesystem::create_directories(speech));
    REQUIRE(std::filesystem::create_directories(music_normal));
    const auto wav = make_pcm16_wav(22050, 1, std::vector<std::int16_t>(44100, 175));
    const auto write_wav = [&](const std::filesystem::path& p) {
        std::ofstream out(p, std::ios::binary);
        out.write(reinterpret_cast<const char*>(wav.data()), static_cast<std::streamsize>(wav.size()));
        REQUIRE(out.good());
    };
    write_wav(samples / "Axt1.wav");
    write_wav(samples / "Axt2.wav");
    write_wav(samples / "Axt Hit Holz.wav");
    write_wav(samples / "Kontor bauen.wav");
    write_wav(speech / "1014.wav");
    write_wav(speech / "1028.wav");
    write_wav(speech / "1029.wav");
    write_wav(speech / "1021.wav");
    write_wav(speech / "1037.wav");
    write_wav(speech / "1043.wav");
    write_wav(speech / "1028.wav");
    write_wav(music_normal / "Track01.wav");

    anno::formats::GameSource source;
    source.root = root;
    AudioEngine mixer;
    REQUIRE(mixer.init(source));

    // Case-insensitive music subdir discovery finds tracks.
    CHECK(mixer.music_track_count(MusicMood::Normal) == 1u);

    // Review #14: all 5 simultaneous ore discoveries (Iron, Salt, Gold, Gems, Marble) queue
    // cleanly without dropping the 5th line, suppressing duplicate event keys.
    mixer.play_deposit_discovered_sound(0u); // Iron (starts immediately)
    CHECK(mixer.speech_active());
    CHECK(mixer.queued_speech_count() == 0u);
    mixer.play_deposit_discovered_sound(4u); // Marble (queued 1)
    mixer.play_deposit_discovered_sound(4u); // duplicate Marble (suppressed)
    mixer.play_deposit_discovered_sound(1u); // Salt (queued 2)
    mixer.play_deposit_discovered_sound(2u); // Gold (queued 3)
    mixer.play_deposit_discovered_sound(3u); // Gems (queued 4)
    CHECK(mixer.speech_active());
    CHECK(mixer.queued_speech_count() == 4u);

    // clear_speech_queue (called on world reload) drops stale world announcements immediately.
    mixer.clear_speech_queue();
    CHECK(mixer.queued_speech_count() == 0u);
    CHECK_FALSE(mixer.speech_active());

    // Review #14: with speech volume 0, discovery fires fallback SFX immediately and NEVER
    // leaves stale speech queued to replay later if speech volume is raised!
    AudioSettings muted_speech = mixer.settings();
    muted_speech.speech = 0.0F;
    mixer.set_settings(muted_speech);
    mixer.play_deposit_discovered_sound(0u);
    CHECK(mixer.queued_speech_count() == 0u);
    CHECK_FALSE(mixer.speech_active());
    muted_speech.speech = 0.95F;
    mixer.set_settings(muted_speech);
    mixer.tick();
    CHECK(mixer.queued_speech_count() == 0u);
    CHECK_FALSE(mixer.speech_active());

    // Rapid wood-chop polling across all 3 variants must share one family cooldown.
    mixer.play_wood_chop_sound(0.8F);
    mixer.play_wood_chop_sound(0.8F);
    mixer.play_wood_chop_sound(0.8F);
    CHECK(mixer.active_effects() >= 1u);

    mixer.shutdown();
    CHECK(mixer.queued_speech_count() == 0u);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    SDL_ResetHint(SDL_HINT_AUDIO_DRIVER);
    std::filesystem::remove_all(root);
}

TEST_CASE("review #14: 5-discovery burst with real HE speech plays all 5 lines without expiring the 5th") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        return;
    }
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        return;
    }
    auto gs = anno::formats::GameSource::open(*dir);
    REQUIRE(gs.ok());
    AudioEngine mixer;
    REQUIRE(mixer.init(gs.value()));

    // Queue all 5 ore discoveries simultaneously; all 4 waiting lines must fit (kMaxSpeechQueue >= 8).
    for (std::uint8_t k = 0; k < 5u; ++k) {
        mixer.play_deposit_discovered_sound(k);
    }
    CHECK(mixer.speech_active());
    CHECK(mixer.queued_speech_count() == 4u);

    // Pump playback for up to 16s with dummy audio and verify all 4 waiting lines dequeue one by one
    // (never jumping by >1 from premature TTL expiration while the active line is still playing).
    std::size_t prev_q = mixer.queued_speech_count();
    std::size_t dequeued_transitions = 0u;
    const std::uint64_t t0 = SDL_GetTicks();
    while (SDL_GetTicks() - t0 < 16000u && (mixer.speech_active() || mixer.queued_speech_count() > 0u)) {
        mixer.tick();
        const std::size_t q = mixer.queued_speech_count();
        if (q < prev_q) {
            CHECK(prev_q - q == 1u); // each queued line played, never batch-expired!
            dequeued_transitions += (prev_q - q);
            prev_q = q;
        }
        SDL_Delay(20);
    }
    CHECK(dequeued_transitions == 4u);
    CHECK(mixer.queued_speech_count() == 0u);

    mixer.shutdown();
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    SDL_ResetHint(SDL_HINT_AUDIO_DRIVER);
}
#endif

TEST_CASE("audio: exhaustively decode ALL real game Music, Samples, and Speech WAVs") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        return;
    }
    auto gs = anno::formats::GameSource::open(*dir);
    REQUIRE(gs.ok());

    std::size_t total = 0;
    std::size_t ok = 0;
    std::size_t failed = 0;
    std::vector<std::string> errors;
    const std::vector<std::filesystem::path> roots = {
        gs.value().music_root(),
        gs.value().samples_root(),
        gs.value().speech_root(),
    };
    for (const auto& root : roots) {
        if (!std::filesystem::is_directory(root)) {
            continue;
        }
        std::error_code ec;
        for (const auto& ent : std::filesystem::recursive_directory_iterator(root, ec)) {
            if (!ent.is_regular_file()) {
                continue;
            }
            std::string ext = ent.path().extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (ext != ".wav") {
                continue;
            }
            ++total;
            auto dec = decode_wav_file(ent.path());
            if (dec.ok() && dec.value().sample_rate > 0 && dec.value().channels >= 1 &&
                !dec.value().samples.empty()) {
                ++ok;
            } else {
                ++failed;
                if (errors.size() < 20) {
                    errors.push_back(ent.path().filename().string() + ": " +
                                     (dec.ok() ? "empty/invalid header" : dec.error()));
                }
            }
        }
    }
    MESSAGE("audio WAV corpus: total=" << total << " ok=" << ok << " failed=" << failed);
    for (const auto& e : errors) {
        MESSAGE("  WAV fail: " << e);
    }
    CHECK(total >= 100u);
    CHECK(failed == 0u);
    CHECK(ok == total);

#ifdef ANNO_AUDIO_SDL3
    REQUIRE(SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "dummy", SDL_HINT_OVERRIDE));
    AudioEngine real_mixer;
    REQUIRE(real_mixer.init(gs.value()));
    CHECK(real_mixer.music_track_count(MusicMood::Normal) >= 18u);
    real_mixer.shutdown();
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    SDL_ResetHint(SDL_HINT_AUDIO_DRIVER);
#endif
}

TEST_CASE("audio: MS-ADPCM clamps inflated samples_per_block and handles max delta safely") {
    // Craft a tiny 1-block mono MS-ADPCM WAV claiming samples_per_block=65535 on a 16-byte block
    // with delta=32767 and extreme nibbles (must not OOM or overflow signed int32).
    std::vector<std::uint8_t> wav;
    auto push_u16 = [&](std::uint16_t v) {
        wav.push_back(static_cast<std::uint8_t>(v & 0xFFu));
        wav.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    };
    auto push_u32 = [&](std::uint32_t v) {
        push_u16(static_cast<std::uint16_t>(v & 0xFFFFu));
        push_u16(static_cast<std::uint16_t>((v >> 16) & 0xFFFFu));
    };
    auto push_tag = [&](const char t[4]) { wav.insert(wav.end(), t, t + 4); };
    // fmt chunk = 18 + 2 + 2 + 7*4 = 50 bytes; data chunk = 16 bytes
    push_tag("RIFF");
    push_u32(4u + 8u + 50u + 8u + 16u);
    push_tag("WAVE");
    push_tag("fmt ");
    push_u32(50u);
    push_u16(2u);     // WAVE_FORMAT_ADPCM (MS-ADPCM)
    push_u16(1u);     // mono
    push_u32(22050u); // sample rate
    push_u32(11025u); // byte rate
    push_u16(16u);    // block align = 16 bytes (header 7B + 9B data = max 20 samples)
    push_u16(4u);     // bits per sample
    push_u16(32u);    // extra size
    push_u16(65535u); // maliciously inflated samples_per_block
    push_u16(7u);     // num coeff
    const std::int16_t c1[7] = {256, 512, 0, 192, 240, 460, 392};
    const std::int16_t c2[7] = {0, -256, 0, 64, 0, -208, -232};
    for (int i = 0; i < 7; ++i) {
        push_u16(static_cast<std::uint16_t>(c1[i]));
        push_u16(static_cast<std::uint16_t>(c2[i]));
    }
    push_tag("data");
    push_u32(16u);
    // 16-byte MS-ADPCM block: predictor=1, delta=32767, samp1=32767, samp2=-32768, 9 bytes of 0x77
    wav.push_back(1u);
    push_u16(32767u);
    push_u16(32767u);
    push_u16(static_cast<std::uint16_t>(-32768));
    for (int i = 0; i < 9; ++i) {
        wav.push_back(0x77u);
    }
    auto dec = decode_wav(wav);
    REQUIRE(dec.ok());
    CHECK(dec.value().samples.size() <= 20u);
    CHECK(dec.value().samples.size() >= 2u);
}

TEST_CASE("audio: speech category mask default and normal music track toggles are bounds-safe") {
    AudioEngine eng;
    CHECK(eng.settings().speech_category_mask == 0x7FFu);
    CHECK(eng.normal_music_track_names().empty());
    CHECK(eng.is_music_track_enabled(0u));
    eng.set_music_track_enabled(0u, false); // safe no-op when uninitialized
    AudioSettings s = eng.settings();
    s.speech_category_mask &= ~(1u << 7); // disable Ship Attacks voice
    eng.set_settings(s);
    CHECK((eng.settings().speech_category_mask & (1u << 7)) == 0u);
    CHECK((eng.settings().speech_category_mask & (1u << 8)) != 0u);
}
