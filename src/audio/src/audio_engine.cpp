#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>

#ifdef ANNO_AUDIO_SDL3
#include <SDL3/SDL.h>
#endif

#include <anno/audio/audio.hpp>

#include "ambient_schedule.hpp"

namespace anno::audio {

namespace fs = std::filesystem;

namespace {

std::string ascii_lower(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

fs::path resolve_child_ci(const fs::path& dir, std::string_view name, bool want_dir) {
    std::error_code ec;
    const fs::path direct = dir / std::string(name);
    if (want_dir ? fs::is_directory(direct, ec) : fs::is_regular_file(direct, ec)) {
        return direct;
    }
    if (!fs::is_directory(dir, ec)) {
        return direct;
    }
    const std::string want = ascii_lower(std::string(name));
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (ascii_lower(e.path().filename().string()) == want &&
            (want_dir ? e.is_directory(ec) : e.is_regular_file(ec))) {
            return e.path();
        }
    }
    return direct;
}

std::vector<fs::path> collect_wavs(const fs::path& dir) {
    std::vector<fs::path> out;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) {
        return out;
    }
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (e.is_regular_file(ec) && ascii_lower(e.path().extension().string()) == ".wav") {
            out.push_back(e.path());
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

#ifdef ANNO_AUDIO_SDL3
bool idle(SDL_AudioStream* stream) {
    return stream && SDL_GetAudioStreamQueued(stream) == 0 &&
           SDL_GetAudioStreamAvailable(stream) == 0;
}

void put_pcm(SDL_AudioStream* stream, const PcmBuffer& buf, bool clear_first) {
    if (stream == nullptr || buf.samples.empty()) {
        return;
    }
    if (clear_first) {
        SDL_ClearAudioStream(stream);
    }
    SDL_AudioSpec src_spec{};
    src_spec.format = SDL_AUDIO_S16;
    src_spec.channels = static_cast<int>(buf.channels);
    src_spec.freq = static_cast<int>(buf.sample_rate);
    SDL_AudioSpec dst_spec{};
    if (SDL_GetAudioStreamFormat(stream, nullptr, &dst_spec)) {
        SDL_SetAudioStreamFormat(stream, &src_spec, &dst_spec);
    }
    SDL_PutAudioStreamData(stream, buf.samples.data(),
                           static_cast<int>(buf.samples.size() * sizeof(std::int16_t)));
    SDL_FlushAudioStream(stream); // Release the last resampler frames of this complete clip.
}

/// Music tracks are 10-30 MB WAVs: decoded on a single persistent worker so track changes never
/// stall a frame, rapid mood switches coalesce onto the latest request, and failed tracks back off
/// instead of spawning a thread per frame. The worker joins before music_stream is destroyed, so
/// put_pcm() runs off-lock (never stalling tick() on the render thread).
struct MusicFeed {
    std::mutex mutex;
    std::condition_variable cv;
    SDL_AudioStream* stream = nullptr;
    std::uint64_t gen = 0;
    std::uint64_t req_gen = 0;
    fs::path req_path;
    bool has_request = false;
    bool pending = false;
    bool stop = false;
    std::uint32_t consecutive_failures = 0;
    std::uint64_t retry_after_ms = 0;
};
#endif

} // namespace

struct AudioEngine::Impl {
    formats::GameSource source;
    AudioSettings settings;
    bool ready = false;
    MusicMood mood = MusicMood::Menu;
    std::size_t mood_track_idx = 0;
    std::map<MusicMood, std::vector<fs::path>> mood_tracks;
    std::vector<bool> normal_track_enabled;
    struct Effect {
        PcmBuffer pcm;
        std::uint64_t next_ms = 0;
    };
    std::map<std::string, Effect, std::less<>> sfx_cache;
    std::map<std::string, Effect, std::less<>> speech_cache;
    AmbientSchedule schedule;
    float ambient_voice_gain = 0.0F;
    float ambient_sfx_gain = 0.0F;
    std::uint32_t cannon_variant = 0;
    std::uint32_t bow_variant = 0;
    std::uint32_t deposit_variant = 0;
    std::uint32_t order_variant = 0;
    std::uint32_t axe_variant = 0;
    std::uint32_t combat_variant = 0;
    std::uint64_t next_order_voice_ms = 0;
    std::uint64_t next_combat_voice_ms = 0;
    std::uint64_t next_wood_chop_ms = 0;
    std::uint64_t next_tree_clear_ms = 0;
    std::uint64_t last_ambience_now_ms = 0;
    std::uint32_t last_speech_event_key = 0;
    std::uint64_t last_speech_event_ms = 0;
    struct QueuedSpeech {
        std::string wav;
        std::uint32_t event_key = 0;
        std::uint8_t priority = 1;
        std::uint64_t expires_ms = 0;
        std::string fallback_sfx;
        float fallback_gain = 0.85F;
    };
    static constexpr std::size_t kMaxSpeechQueue = 8u;
    std::deque<QueuedSpeech> speech_queue;
    static constexpr float kMusicBusScale = 0.58F;
    static constexpr float kSfxBusScale = 0.62F;
    static constexpr float kAmbientVoiceScale = 0.40F;
    static constexpr float kAmbientSfxScale = 0.56F;

#ifdef ANNO_AUDIO_SDL3
    std::shared_ptr<MusicFeed> music_feed = std::make_shared<MusicFeed>();
    std::thread music_worker;
    std::map<std::string, fs::path, std::less<>> sample_ci_index;
    std::map<std::string, fs::path, std::less<>> speech_ci_index;
    SDL_AudioDeviceID device = 0;
    SDL_AudioStream* music_stream = nullptr;
    std::array<SDL_AudioStream*, 10> effects{};
    std::array<float, 10> effect_gains{1.0F, 1.0F, 1.0F, 1.0F, 1.0F,
                                       1.0F, 1.0F, 1.0F, 1.0F, 1.0F};
    SDL_AudioStream* ambient_voice_stream = nullptr;
    SDL_AudioStream* ambient_sfx_stream = nullptr;
    SDL_AudioStream* speech_stream = nullptr;

    static void index_wav_dir(const fs::path& dir,
                              std::map<std::string, fs::path, std::less<>>& out) {
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) {
            return;
        }
        for (const auto& e : fs::directory_iterator(dir, ec)) {
            if (!e.is_regular_file(ec)) {
                continue;
            }
            const auto u8 = e.path().filename().u8string();
            const std::string key = ascii_lower(std::string(u8.begin(), u8.end()));
            out.try_emplace(key, e.path());
        }
    }

    fs::path resolve_audio_path(const fs::path& root,
                                const std::map<std::string, fs::path, std::less<>>& ci_index,
                                std::string_view name) const {
        const std::string key = ascii_lower(std::string(name));
        if (const auto it = ci_index.find(key); it != ci_index.end()) {
            return it->second;
        }
        return root / fs::path(std::u8string(name.begin(), name.end()));
    }

    Effect* effect(std::string_view name) {
        auto it = sfx_cache.find(name);
        if (it == sfx_cache.end()) {
            const fs::path p = resolve_audio_path(source.samples_root(), sample_ci_index, name);
            auto dec = decode_wav_file(p);
            // Remember missing clips too, so a partially installed game doesn't keep hitting disk.
            it = sfx_cache.try_emplace(std::string(name)).first;
            if (dec) {
                it->second.pcm = std::move(dec).value();
            }
        }
        return it->second.pcm.samples.empty() ? nullptr : &it->second;
    }

    Effect* speech_clip(std::string_view name) {
        auto it = speech_cache.find(name);
        if (it == speech_cache.end()) {
            const fs::path p = resolve_audio_path(source.speech_root(), speech_ci_index, name);
            auto dec = decode_wav_file(p);
            it = speech_cache.try_emplace(std::string(name)).first;
            if (dec) {
                it->second.pcm = std::move(dec).value();
            }
        }
        return it->second.pcm.samples.empty() ? nullptr : &it->second;
    }

    bool play_speech_clip(std::string_view name, bool interrupt) {
        if (!ready || !speech_stream || settings.muted || settings.master <= 0.0F ||
            settings.speech <= 0.0F) {
            return false;
        }
        if (!interrupt && !idle(speech_stream)) {
            return false;
        }
        auto* clip = speech_clip(name);
        if (!clip) {
            return false;
        }
        put_pcm(speech_stream, clip->pcm, interrupt);
        return true;
    }

    void pump_speech_queue(std::uint64_t now_ms) {
        if (!ready || !speech_stream) {
            return;
        }
        while (!speech_queue.empty() && now_ms > speech_queue.front().expires_ms) {
            speech_queue.pop_front();
        }
        if (speech_queue.empty()) {
            return;
        }
        if (settings.muted || settings.master <= 0.0F) {
            return;
        }
        if (settings.speech <= 0.0F) {
            // Speech disabled while lines were pending: emit at most one fallback SFX immediately
            // and drop stale speech so restoring speech volume later never replays old world events.
            bool fired = false;
            while (!speech_queue.empty()) {
                QueuedSpeech next = std::move(speech_queue.front());
                speech_queue.pop_front();
                if (!fired && now_ms <= next.expires_ms && !next.fallback_sfx.empty()) {
                    one_shot(next.fallback_sfx, 1500, "Klick2.wav", next.fallback_gain);
                    fired = true;
                }
            }
            return;
        }
        if (!idle(speech_stream)) {
            return;
        }
        while (!speech_queue.empty()) {
            QueuedSpeech next = std::move(speech_queue.front());
            speech_queue.pop_front();
            if (now_ms > next.expires_ms) {
                continue;
            }
            if (play_speech_clip(next.wav, /*interrupt=*/false)) {
                last_speech_event_key = next.event_key;
                last_speech_event_ms = now_ms;
                return;
            }
            if (!next.fallback_sfx.empty()) {
                one_shot(next.fallback_sfx, 1500, "Klick2.wav", next.fallback_gain);
                return;
            }
        }
    }

    void enqueue_speech(std::string_view wav, std::uint32_t event_key, std::uint8_t priority,
                        std::uint64_t ttl_ms, std::string_view fallback_sfx = {},
                        float fallback_gain = 0.85F) {
        if (!ready || settings.muted || settings.master <= 0.0F) {
            return;
        }
        // Review #14: if speech is disabled, trigger SFX fallback immediately instead of
        // queuing stale speech that would unexpectedly play later if speech volume is raised.
        if (settings.speech <= 0.0F) {
            if (!fallback_sfx.empty()) {
                one_shot(fallback_sfx, 400, "Klick2.wav", fallback_gain);
            }
            return;
        }
        const std::uint64_t now = SDL_GetTicks();
        if (event_key != 0u) {
            if (event_key == last_speech_event_key && now < last_speech_event_ms + 400u) {
                return;
            }
            for (const auto& q : speech_queue) {
                if (q.event_key == event_key) {
                    return;
                }
            }
        }
        if (speech_queue.size() >= kMaxSpeechQueue) {
            auto low = std::find_if(speech_queue.begin(), speech_queue.end(),
                                    [priority](const QueuedSpeech& q) { return q.priority < priority; });
            if (low != speech_queue.end()) {
                speech_queue.erase(low);
            } else {
                return;
            }
        }
        // Scale expiry with current backlog (~4.5s/line) so a 5-discovery burst (~12-15s total)
        // never expires the 5th announcement while earlier discoveries are still speaking.
        const std::uint64_t backlog_ttl =
            static_cast<std::uint64_t>(speech_queue.size() + 2u) * 4500u;
        const std::uint64_t effective_ttl = std::max(ttl_ms, backlog_ttl);
        QueuedSpeech item{std::string(wav), event_key, priority, now + effective_ttl,
                          std::string(fallback_sfx), fallback_gain};
        // Insert before strictly lower-priority items while keeping FIFO order within equal priority.
        auto pos = std::find_if(speech_queue.begin(), speech_queue.end(),
                                [priority](const QueuedSpeech& q) { return q.priority < priority; });
        speech_queue.insert(pos, std::move(item));
        pump_speech_queue(now);
    }

    void one_shot(std::string_view name, unsigned cooldown_ms, std::string_view fallback = {},
                  float gain_scale = 1.0F) {
        if (!ready || settings.muted || settings.master <= 0.0F || settings.sfx <= 0.0F) {
            return;
        }
        const float clamped_scale = std::clamp(gain_scale, 0.0F, 1.0F);
        if (clamped_scale <= 0.005F) {
            return;
        }
        auto* clip = effect(name);
        if (!clip && !fallback.empty()) {
            clip = effect(fallback);
        }
        const auto now = SDL_GetTicks();
        if (!clip || now < clip->next_ms) {
            return;
        }
        // Never clear a playing effect. If all voices are busy, drop the new sound.
        if (auto slot = std::find_if(effects.begin(), effects.end(), idle); slot != effects.end()) {
            const auto idx = static_cast<std::size_t>(slot - effects.begin());
            effect_gains[idx] = clamped_scale;
            const float fx = std::clamp(settings.master, 0.0f, 1.0f) *
                             std::clamp(settings.sfx, 0.0f, 1.0f) * kSfxBusScale;
            SDL_SetAudioStreamGain(*slot, fx * clamped_scale);
            put_pcm(*slot, clip->pcm, false);
            clip->next_ms = now + cooldown_ms;
        }
    }
#endif

    void apply_gains() {
#ifdef ANNO_AUDIO_SDL3
        const float m = settings.muted ? 0.0f : std::clamp(settings.master, 0.0f, 1.0f);
        if (music_stream != nullptr) {
            SDL_SetAudioStreamGain(music_stream,
                                   m * std::clamp(settings.music, 0.0f, 1.0f) * kMusicBusScale);
        }
        const float fx = m * std::clamp(settings.sfx, 0.0f, 1.0f) * kSfxBusScale;
        for (std::size_t i = 0; i < effects.size(); ++i) {
            if (effects[i]) {
                SDL_SetAudioStreamGain(effects[i], fx * effect_gains[i]);
            }
        }
        const float sp = m * std::clamp(settings.speech, 0.0f, 1.0f);
        if (ambient_voice_stream) {
            SDL_SetAudioStreamGain(ambient_voice_stream,
                                   sp * ambient_voice_gain * kAmbientVoiceScale);
        }
        if (ambient_sfx_stream) {
            SDL_SetAudioStreamGain(ambient_sfx_stream,
                                   m * std::clamp(settings.sfx, 0.0f, 1.0f) * ambient_sfx_gain *
                                       kAmbientSfxScale);
        }
        if (speech_stream != nullptr) {
            SDL_SetAudioStreamGain(speech_stream, sp);
        }
#endif
    }

    void queue_pcm(
#ifdef ANNO_AUDIO_SDL3
        SDL_AudioStream* stream,
#else
        void* stream,
#endif
        const PcmBuffer& buf, bool clear_first) {
#ifdef ANNO_AUDIO_SDL3
        if (ready) {
            put_pcm(stream, buf, clear_first);
        }
#else
        (void)stream;
        (void)buf;
        (void)clear_first;
#endif
    }

    void ensure_music_worker() {
#ifdef ANNO_AUDIO_SDL3
        if (music_worker.joinable()) {
            return;
        }
        music_feed->stop = false;
        music_worker = std::thread([feed = music_feed] {
            std::unique_lock lock(feed->mutex);
            for (;;) {
                feed->cv.wait(lock, [&] { return feed->stop || feed->has_request; });
                if (feed->stop) {
                    return;
                }
                const fs::path path = std::move(feed->req_path);
                const std::uint64_t gen = feed->req_gen;
                feed->has_request = false;
                lock.unlock();

                auto dec = decode_wav_file(path);

                lock.lock();
                SDL_AudioStream* stream =
                    (!feed->stop && gen == feed->gen) ? feed->stream : nullptr;
                if (!dec.ok()) {
                    if (gen == feed->gen) {
                        feed->pending = false;
                        const std::uint32_t fails = ++feed->consecutive_failures;
                        const std::uint64_t backoff =
                            std::min<std::uint64_t>(60000u, 2000u << std::min<std::uint32_t>(fails - 1u, 5u));
                        feed->retry_after_ms = SDL_GetTicks() + backoff;
                    }
                    const auto u8 = path.u8string();
                    const std::string pstr(u8.begin(), u8.end());
                    std::fprintf(stderr, "[audio] Failed to decode music track %s: %s\n",
                                 pstr.c_str(), dec.error().c_str());
                    continue;
                }
                if (stream == nullptr) {
                    continue;
                }
                // music_worker is joined before music_stream is destroyed in shutdown(), so
                // put_pcm() can safely run off-lock without blocking AudioEngine::tick().
                lock.unlock();
                put_pcm(stream, dec.value(), /*clear_first=*/true);
                lock.lock();
                if (gen == feed->gen) {
                    feed->pending = false;
                    feed->consecutive_failures = 0u;
                    feed->retry_after_ms = 0u;
                }
            }
        });
#endif
    }

    void start_mood_track(bool force_now = false) {
#ifdef ANNO_AUDIO_SDL3
        if (!ready || music_stream == nullptr) {
            return;
        }
        auto it = mood_tracks.find(mood);
        if (it == mood_tracks.end() || it->second.empty()) {
            it = mood_tracks.find(MusicMood::Normal);
        }
        if (it == mood_tracks.end() || it->second.empty()) {
            return;
        }
        ensure_music_worker();
        const auto& list = it->second;
        std::size_t chosen = mood_track_idx % list.size();
        if (it->first == MusicMood::Normal && normal_track_enabled.size() == list.size()) {
            bool found = false;
            for (std::size_t step = 0; step < list.size(); ++step) {
                const std::size_t cand = (mood_track_idx + step) % list.size();
                if (normal_track_enabled[cand]) {
                    chosen = cand;
                    mood_track_idx = cand + 1u;
                    found = true;
                    break;
                }
            }
            if (!found) {
                SDL_ClearAudioStream(music_stream);
                return;
            }
        } else {
            ++mood_track_idx;
        }
        const fs::path path = list[chosen];
        {
            const std::lock_guard lock(music_feed->mutex);
            if (force_now) {
                music_feed->consecutive_failures = 0u;
                music_feed->retry_after_ms = 0u;
            }
            const std::uint64_t gen = ++music_feed->gen;
            music_feed->req_path = path;
            music_feed->req_gen = gen;
            music_feed->has_request = true;
            music_feed->pending = true;
        }
        music_feed->cv.notify_one();
#else
        (void)force_now;
#endif
    }
};

AudioEngine::AudioEngine() : impl_(std::make_unique<Impl>()) {}
AudioEngine::~AudioEngine() { shutdown(); }

bool AudioEngine::init(const formats::GameSource& source) {
    shutdown();
    impl_->source = source;

    const fs::path music = source.music_root();
    std::error_code ec;
    const fs::path menu_wav = resolve_child_ci(music, "Menu.wav", /*want_dir=*/false);
    if (fs::is_regular_file(menu_wav, ec)) {
        impl_->mood_tracks[MusicMood::Menu].push_back(menu_wav);
    }
    impl_->mood_tracks[MusicMood::Normal] =
        collect_wavs(resolve_child_ci(music, "normal", /*want_dir=*/true));
    impl_->normal_track_enabled.assign(impl_->mood_tracks[MusicMood::Normal].size(), true);
    impl_->mood_tracks[MusicMood::Upbeat] =
        collect_wavs(resolve_child_ci(music, "upbeat", /*want_dir=*/true));
    impl_->mood_tracks[MusicMood::Discover] =
        collect_wavs(resolve_child_ci(music, "discover", /*want_dir=*/true));
    impl_->mood_tracks[MusicMood::Fight] =
        collect_wavs(resolve_child_ci(music, "fight", /*want_dir=*/true));
    impl_->mood_tracks[MusicMood::Depressed] =
        collect_wavs(resolve_child_ci(music, "depressed", /*want_dir=*/true));

#ifdef ANNO_AUDIO_SDL3
    if (!SDL_WasInit(SDL_INIT_AUDIO)) {
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            return false;
        }
    }
    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_S16;
    spec.channels = 2;
    spec.freq = 44100;
    impl_->device = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec);
    if (impl_->device == 0) {
        return false;
    }
    impl_->music_stream = SDL_CreateAudioStream(&spec, &spec);
    if (impl_->music_stream != nullptr &&
        !SDL_BindAudioStream(impl_->device, impl_->music_stream)) {
        SDL_DestroyAudioStream(impl_->music_stream);
        impl_->music_stream = nullptr;
    }
    {
        const std::lock_guard lock(impl_->music_feed->mutex);
        impl_->music_feed->stream = impl_->music_stream;
        impl_->music_feed->consecutive_failures = 0u;
        impl_->music_feed->retry_after_ms = 0u;
    }
    auto make_effect_stream = [&]() -> SDL_AudioStream* {
        auto* stream = SDL_CreateAudioStream(&spec, &spec);
        if (stream && !SDL_BindAudioStream(impl_->device, stream)) {
            SDL_DestroyAudioStream(stream);
            return nullptr;
        }
        return stream;
    };
    for (std::size_t i = 0; i < impl_->effects.size(); ++i) {
        impl_->effects[i] = make_effect_stream();
        impl_->effect_gains[i] = 1.0F;
    }
    impl_->ambient_voice_stream = make_effect_stream();
    impl_->ambient_sfx_stream = make_effect_stream();
    impl_->speech_stream = make_effect_stream();
    impl_->sample_ci_index.clear();
    impl_->speech_ci_index.clear();
    Impl::index_wav_dir(source.samples_root(), impl_->sample_ci_index);
    Impl::index_wav_dir(source.resolve_relative("Samples"), impl_->sample_ci_index);
    Impl::index_wav_dir(source.speech_root(), impl_->speech_ci_index);
    Impl::index_wav_dir(source.resolve_relative("Speech"), impl_->speech_ci_index);
    impl_->ready = true;
    impl_->apply_gains();
    return true;
#else
    return false;
#endif
}

void AudioEngine::shutdown() {
#ifdef ANNO_AUDIO_SDL3
    {
        const std::lock_guard lock(impl_->music_feed->mutex);
        impl_->music_feed->stop = true;
        impl_->music_feed->has_request = false;
        impl_->music_feed->stream = nullptr;
        ++impl_->music_feed->gen;
        impl_->music_feed->pending = false;
    }
    impl_->music_feed->cv.notify_all();
    if (impl_->music_worker.joinable()) {
        impl_->music_worker.join();
    }
    impl_->sample_ci_index.clear();
    impl_->speech_ci_index.clear();
    if (impl_->music_stream != nullptr) {
        SDL_DestroyAudioStream(impl_->music_stream);
        impl_->music_stream = nullptr;
    }
    for (auto*& voice : impl_->effects) {
        if (voice) {
            SDL_DestroyAudioStream(voice);
            voice = nullptr;
        }
    }
    if (impl_->ambient_voice_stream) {
        SDL_DestroyAudioStream(impl_->ambient_voice_stream);
        impl_->ambient_voice_stream = nullptr;
    }
    if (impl_->ambient_sfx_stream) {
        SDL_DestroyAudioStream(impl_->ambient_sfx_stream);
        impl_->ambient_sfx_stream = nullptr;
    }
    if (impl_->speech_stream != nullptr) {
        SDL_DestroyAudioStream(impl_->speech_stream);
        impl_->speech_stream = nullptr;
    }
    impl_->speech_queue.clear();
    impl_->last_speech_event_key = 0;
    impl_->last_speech_event_ms = 0;
    if (impl_->device != 0) {
        SDL_CloseAudioDevice(impl_->device);
        impl_->device = 0;
    }
#endif
    impl_->ready = false;
    impl_->mood_tracks.clear();
    impl_->normal_track_enabled.clear();
    impl_->mood_track_idx = 0;
    impl_->schedule = {};
    impl_->ambient_voice_gain = 0.0F;
    impl_->ambient_sfx_gain = 0.0F;
    impl_->cannon_variant = 0;
    impl_->deposit_variant = 0;
    impl_->order_variant = 0;
    impl_->axe_variant = 0;
    impl_->next_order_voice_ms = 0;
    impl_->next_combat_voice_ms = 0;
    impl_->next_wood_chop_ms = 0;
    impl_->next_tree_clear_ms = 0;
    impl_->last_speech_event_key = 0;
    impl_->last_speech_event_ms = 0;
    impl_->speech_queue.clear();
    impl_->sfx_cache.clear();
    impl_->speech_cache.clear();
}

bool AudioEngine::is_ready() const { return impl_->ready; }

void AudioEngine::set_settings(const AudioSettings& s) {
    impl_->settings = s;
    impl_->apply_gains();
}

AudioSettings AudioEngine::settings() const { return impl_->settings; }

void AudioEngine::set_music_mood(MusicMood mood) {
    if (impl_->mood == mood && impl_->mood_track_idx > 0) {
        return;
    }
    impl_->mood = mood;
    impl_->mood_track_idx = 0;
    impl_->start_mood_track(/*force_now=*/true);
}

void AudioEngine::play_sfx(std::string_view relative_sample_name) {
#ifdef ANNO_AUDIO_SDL3
    impl_->one_shot(relative_sample_name, 80);
#else
    (void)relative_sample_name;
#endif
}

std::size_t AudioEngine::active_effects() const {
#ifdef ANNO_AUDIO_SDL3
    return static_cast<std::size_t>(std::count_if(
        impl_->effects.begin(), impl_->effects.end(), [](auto* s) { return s && !idle(s); }));
#else
    return 0;
#endif
}

bool AudioEngine::speech_active() const {
#ifdef ANNO_AUDIO_SDL3
    return impl_->ready && impl_->speech_stream != nullptr && !idle(impl_->speech_stream);
#else
    return false;
#endif
}

std::size_t AudioEngine::queued_speech_count() const {
    return impl_->speech_queue.size();
}

std::size_t AudioEngine::music_track_count(MusicMood mood) const {
    const auto it = impl_->mood_tracks.find(mood);
    return it == impl_->mood_tracks.end() ? 0u : it->second.size();
}

void AudioEngine::play_speech(std::string_view relative_speech_name) {
#ifdef ANNO_AUDIO_SDL3
    (void)impl_->play_speech_clip(relative_speech_name, /*interrupt=*/true);
#else
    (void)relative_speech_name;
#endif
}

void AudioEngine::play_ui_click() { play_sfx("Klick.wav"); }
void AudioEngine::play_build_sound() { play_sfx("Bau.wav"); }
void AudioEngine::play_demolish_sound() { play_sfx("Hausabriss.wav"); }
void AudioEngine::play_tree_clear_sound() {
#ifdef ANNO_AUDIO_SDL3
    const auto now = SDL_GetTicks();
    if (now < impl_->next_tree_clear_ms) {
        return;
    }
    static constexpr std::array<std::string_view, 3> kAxe{
        "Axt1.wav", "Axt2.wav", "Axt Hit Holz.wav"};
    const std::string_view sample = kAxe[impl_->axe_variant++ % kAxe.size()];
    impl_->one_shot(sample, 160, "Axt1.wav", 0.78F);
    impl_->next_tree_clear_ms = now + 160u;
#endif
}
void AudioEngine::play_kontor_sound() {
#ifdef ANNO_AUDIO_SDL3
    // Kontor bauen.wav is 5.20s long: enforce a full-clip family cooldown so rapid founding
    // notices or clicks never stack duplicate fanfares (U-13).
    impl_->one_shot("Kontor bauen.wav", 5500, "Bau.wav");
#endif
}
void AudioEngine::play_deposit_discovered_sound(std::uint8_t ore_kind) {
#ifdef ANNO_AUDIO_SDL3
    // Verified Anno 1503 History Edition Speech/ deposit discovery voice lines.
    // Queue consecutively without interrupting active discovery speech so back-to-back iron,
    // marble and salt announcements finish cleanly in order (U-13).
    static constexpr std::array<std::array<std::string_view, 4>, 5> kDepositLines{{
        {"1014.wav", "1015.wav", "1018.wav", "1019.wav"}, // 0: Iron ore
        {"1021.wav", "1025.wav", "1026.wav", "1027.wav"}, // 1: Salt
        {"1037.wav", "1039.wav", "1040.wav", "1042.wav"}, // 2: Gold ore
        {"1043.wav", "1044.wav", "1047.wav", "1049.wav"}, // 3: Gems
        {"1028.wav", "1029.wav", "1030.wav", "1034.wav"}, // 4: Marble
    }};
    const std::size_t row = ore_kind < kDepositLines.size() ? ore_kind : 0u;
    const std::string_view wav = kDepositLines[row][impl_->deposit_variant++ % 4u];
    const std::uint32_t event_key = 0x100u + static_cast<std::uint32_t>(row);
    impl_->enqueue_speech(wav, event_key, /*priority=*/2u, /*ttl_ms=*/8000u, "Schatz.wav", 0.85F);
#else
    (void)ore_kind;
#endif
}
void AudioEngine::play_ship_sound() {
#ifdef ANNO_AUDIO_SDL3
    impl_->one_shot("Schiffknarren1.wav", 400, {}, 0.72F);
#endif
}
void AudioEngine::play_ship_order_sound(bool attack) {
#ifdef ANNO_AUDIO_SDL3
    if (!impl_->ready || impl_->settings.muted) {
        return;
    }
    const bool voice_ok = (impl_->settings.speech_category_mask & (1u << 8)) != 0u;
    static constexpr std::array<std::string_view, 4> kMoveAck{
        "2307.wav", "2308.wav", "2309.wav", "2311.wav"};
    static constexpr std::array<std::string_view, 3> kAttackAck{
        "2300.wav", "2298.wav", "2299.wav"};
    const auto now = SDL_GetTicks();
    bool voiced = false;
    if (voice_ok && now >= impl_->next_order_voice_ms && impl_->speech_queue.empty()) {
        const std::string_view wav =
            attack ? kAttackAck[impl_->order_variant++ % kAttackAck.size()]
                   : kMoveAck[impl_->order_variant++ % kMoveAck.size()];
        voiced = impl_->play_speech_clip(wav, /*interrupt=*/false);
        if (voiced) {
            impl_->next_order_voice_ms = now + 1400u;
        }
    }
    if (!voiced) {
        impl_->one_shot("Schiffknarren2.wav", 320, "Schiffknarren1.wav", 0.48F);
    }
#else
    (void)attack;
#endif
}
void AudioEngine::play_unit_order_sound() {
#ifdef ANNO_AUDIO_SDL3
    if (!impl_->ready || impl_->settings.muted) {
        return;
    }
    const bool voice_ok = (impl_->settings.speech_category_mask & (1u << 10)) != 0u;
    static constexpr std::array<std::string_view, 4> kMoveAck{
        "2307.wav", "2308.wav", "2309.wav", "2311.wav"};
    const auto now = SDL_GetTicks();
    bool voiced = false;
    if (voice_ok && now >= impl_->next_order_voice_ms && impl_->speech_queue.empty()) {
        const std::string_view wav = kMoveAck[impl_->order_variant++ % kMoveAck.size()];
        voiced = impl_->play_speech_clip(wav, /*interrupt=*/false);
        if (voiced) {
            impl_->next_order_voice_ms = now + 1400u;
        }
    }
    if (!voiced) {
        impl_->one_shot("Klick.wav", 120, {}, 0.55F);
    }
#endif
}
void AudioEngine::play_shipyard_sound() {
#ifdef ANNO_AUDIO_SDL3
    impl_->one_shot("Schiffswerft.wav", 1500);
#endif
}
void AudioEngine::play_trade_sound() {
#ifdef ANNO_AUDIO_SDL3
    impl_->one_shot("Handel.wav", 1500);
#endif
}
void AudioEngine::play_fire_alarm_sound() {
#ifdef ANNO_AUDIO_SDL3
    impl_->one_shot("Brand.wav", 3000, {}, 0.80F);
#endif
}
void AudioEngine::play_cannon_sound(float spatial_gain, bool is_tower) {
#ifdef ANNO_AUDIO_SDL3
    if (spatial_gain <= 0.01F) {
        return;
    }
    const std::uint32_t v = impl_->cannon_variant++;
    const std::string_view sample =
        is_tower ? ((v & 1u) == 0u ? std::string_view{"Kanone Schuss1.wav"}
                                   : std::string_view{"Kanone Schuss2.wav"})
                 : ((v & 1u) == 0u ? std::string_view{"Kanone Schiff 1.wav"}
                                   : std::string_view{"Kanone Schiff 2.wav"});
    impl_->one_shot(sample, 120, "Kanone Schiff 1.wav",
                    0.55F * std::clamp(spatial_gain, 0.0F, 1.0F));
#else
    (void)spatial_gain;
    (void)is_tower;
#endif
}
void AudioEngine::play_bow_sound(float spatial_gain) {
#ifdef ANNO_AUDIO_SDL3
    if (spatial_gain <= 0.01F) {
        return;
    }
    static constexpr std::array<std::string_view, 3> kBow{
        "Bogen Schuss1.wav", "Bogen Schuss2.wav", "Bogen Schuss3.wav"};
    const std::string_view sample = kBow[impl_->bow_variant++ % kBow.size()];
    impl_->one_shot(sample, 180, "Bogen 1.wav", 0.68F * std::clamp(spatial_gain, 0.0F, 1.0F));
#else
    (void)spatial_gain;
#endif
}
void AudioEngine::play_wood_chop_sound(float spatial_gain) {
#ifdef ANNO_AUDIO_SDL3
    if (spatial_gain <= 0.01F) {
        return;
    }
    const auto now = SDL_GetTicks();
    // Shared cue-family cooldown across all three axe variants so rotating variants cannot evade
    // the rate limit; also share budget with ambient Woodcutter chops (U-13).
    if (now < impl_->next_wood_chop_ms) {
        return;
    }
    static constexpr std::array<std::string_view, 3> kAxe{
        "Axt1.wav", "Axt Hit Holz.wav", "Axt2.wav"};
    const std::string_view sample = kAxe[impl_->axe_variant++ % kAxe.size()];
    impl_->one_shot(sample, 2400, "Axt1.wav", 0.52F * std::clamp(spatial_gain, 0.0F, 1.0F));
    impl_->next_wood_chop_ms = now + 2400u;
    if (impl_->last_ambience_now_ms > 0u) {
        impl_->schedule.due[AmbientSchedule::Woodcutter] = std::max(
            impl_->schedule.due[AmbientSchedule::Woodcutter], impl_->last_ambience_now_ms + 14000u);
    }
#else
    (void)spatial_gain;
#endif
}
void AudioEngine::play_war_alert_sound() {
    play_combat_alert_sound(CombatAlertKind::WarDeclared);
}
void AudioEngine::play_combat_alert_sound(CombatAlertKind kind) {
#ifdef ANNO_AUDIO_SDL3
    if (!impl_->ready || impl_->settings.muted) {
        return;
    }
    // Anno 1503 History Edition Speech/ combat & war voice lines.
    static constexpr std::array<std::string_view, 2> kShipAttack{"1555.wav", "1556.wav"};
    static constexpr std::array<std::string_view, 5> kPirateAttack{
        "1563.wav", "1564.wav", "1565.wav", "1566.wav", "1567.wav"};
    static constexpr std::array<std::string_view, 2> kShipSunk{"1527.wav", "1528.wav"};
    static constexpr std::array<std::string_view, 3> kWarDecl{"1875.wav", "1876.wav", "1877.wav"};
    const auto now = SDL_GetTicks();
    const std::uint32_t v = impl_->combat_variant++;
    switch (kind) {
    case CombatAlertKind::ShipUnderAttack:
    case CombatAlertKind::PirateAttack: {
        set_music_mood(MusicMood::Fight);
        if ((impl_->settings.speech_category_mask & (1u << 7)) != 0u &&
            now >= impl_->next_combat_voice_ms) {
            const std::string_view wav =
                (kind == CombatAlertKind::PirateAttack)
                    ? kPirateAttack[v % kPirateAttack.size()]
                    : kShipAttack[v % kShipAttack.size()];
            if (impl_->play_speech_clip(wav, /*interrupt=*/false)) {
                impl_->next_combat_voice_ms = now + 12000u;
            }
        }
        break;
    }
    case CombatAlertKind::ShipSunk: {
        const std::string_view wav = kShipSunk[v % kShipSunk.size()];
        const bool ship_voice = (impl_->settings.speech_category_mask & (1u << 8)) != 0u;
        if (!ship_voice || !impl_->play_speech_clip(wav, /*interrupt=*/true)) {
            impl_->one_shot("Schiff sinkt.wav", 1500, "Klick2.wav", 0.78F);
        }
        break;
    }
    case CombatAlertKind::BuildingDestroyed: {
        // Note: Speech/1557..1559.wav are "Enemy troops are attacking your fortress!" lines,
        // NOT generic building collapse lines — play clean collapse SFX here.
        impl_->one_shot("Hausabriss.wav", 1500, {}, 0.78F);
        break;
    }
    case CombatAlertKind::WarDeclared: {
        set_music_mood(MusicMood::Fight);
        const std::string_view wav = kWarDecl[v % kWarDecl.size()];
        const bool diplo_voice = (impl_->settings.speech_category_mask & (1u << 5)) != 0u;
        if (!diplo_voice || !impl_->play_speech_clip(wav, /*interrupt=*/true)) {
            impl_->one_shot("Klick2.wav", 1800, {}, 0.75F);
        }
        break;
    }
    }
#else
    (void)kind;
#endif
}
void AudioEngine::play_unlock_sound() {
#ifdef ANNO_AUDIO_SDL3
    impl_->one_shot("Hausaufstieg.wav", 3000, "Klick2.wav");
#endif
}
void AudioEngine::play_notification_sound() {
#ifdef ANNO_AUDIO_SDL3
    impl_->one_shot("Klick2.wav", 1200, "Klick.wav");
#endif
}
void AudioEngine::clear_speech_queue() {
    impl_->speech_queue.clear();
    impl_->last_speech_event_key = 0;
    impl_->last_speech_event_ms = 0;
#ifdef ANNO_AUDIO_SDL3
    if (impl_->speech_stream != nullptr) {
        SDL_ClearAudioStream(impl_->speech_stream);
    }
#endif
}

void AudioEngine::update_ambience(Ambience levels, std::uint64_t now_ms) {
#ifdef ANNO_AUDIO_SDL3
    auto& a = *impl_;
    a.last_ambience_now_ms = now_ms;
    if (!a.ready || (!a.ambient_voice_stream && !a.ambient_sfx_stream)) {
        return;
    }
    const bool master_off = a.settings.muted || a.settings.master <= 0.0F;
    const bool voice_off = master_off || a.settings.speech <= 0.0F;
    const bool sfx_off = master_off || a.settings.sfx <= 0.0F;

    auto smooth_gain = [](float cur, float target, bool playing) -> float {
        if (!playing || target >= cur) {
            return target;
        }
        // Fade cleanly when panning/zooming away or opening full-screen overlays.
        const float next = cur * 0.45F;
        return next < target ? target : (next < 0.02F ? 0.0F : next);
    };

    bool gains_changed = false;
    bool started_voice = false;
    std::string voice_clip_name;
    std::string sfx_clip_name;
    if (a.ambient_voice_stream) {
        const Ambience v_levels = voice_off ? Ambience{} : levels;
        const bool was_idle = idle(a.ambient_voice_stream);
        voice_clip_name = was_idle
                              ? a.schedule.choose_bus(AmbientSchedule::Bus::Voice, v_levels, now_ms)
                              : std::string{};
        started_voice = !voice_clip_name.empty();
        const float target =
            voice_off ? 0.0F : AmbientSchedule::gain(a.schedule.current_voice, v_levels);
        const float next_gain =
            voice_off ? 0.0F : smooth_gain(a.ambient_voice_gain, target, !was_idle);
        if (next_gain != a.ambient_voice_gain) {
            a.ambient_voice_gain = next_gain;
            gains_changed = true;
        }
    }
    if (a.ambient_sfx_stream) {
        const Ambience s_levels = sfx_off ? Ambience{} : levels;
        const bool was_idle = idle(a.ambient_sfx_stream);
        // Stagger ambient SFX when a voice clip just fired on this tick (prevents dual-bus attack
        // spikes right after menu close / speed changes).
        sfx_clip_name = (was_idle && !started_voice)
                            ? a.schedule.choose_bus(AmbientSchedule::Bus::Sfx, s_levels, now_ms)
                            : std::string{};
        const float target =
            sfx_off ? 0.0F : AmbientSchedule::gain(a.schedule.current_sfx, s_levels);
        const float next_gain =
            sfx_off ? 0.0F : smooth_gain(a.ambient_sfx_gain, target, !was_idle);
        if (next_gain != a.ambient_sfx_gain) {
            a.ambient_sfx_gain = next_gain;
            gains_changed = true;
        }
    }
    // Apply updated gains BEFORE queuing PCM so the first audio callback never plays at stale gain.
    if (gains_changed) {
        a.apply_gains();
    }
    if (a.ambient_voice_stream && !voice_clip_name.empty()) {
        auto* clip = a.effect(voice_clip_name);
        if (!clip) {
            clip = a.effect("w6.wav");
        }
        if (clip) {
            put_pcm(a.ambient_voice_stream, clip->pcm, false);
        }
    }
    if (a.ambient_sfx_stream && !sfx_clip_name.empty()) {
        auto* clip = a.effect(sfx_clip_name);
        if (!clip) {
            const std::string_view fb =
                a.schedule.current_sfx == AmbientSchedule::Sheep
                    ? "Schaf1.wav"
                    : (a.schedule.current_sfx == AmbientSchedule::Woodcutter ? "Axt1.wav"
                                                                           : "Markthaupt1.wav");
            clip = a.effect(fb);
        }
        if (clip) {
            put_pcm(a.ambient_sfx_stream, clip->pcm, false);
        }
    }
#else
    (void)levels;
    (void)now_ms;
#endif
}

std::vector<std::string> AudioEngine::normal_music_track_names() const {
    std::vector<std::string> out;
    const auto it = impl_->mood_tracks.find(MusicMood::Normal);
    if (it == impl_->mood_tracks.end()) {
        return out;
    }
    out.reserve(it->second.size());
    for (const auto& p : it->second) {
        out.push_back(p.stem().string());
    }
    return out;
}

bool AudioEngine::is_music_track_enabled(std::size_t idx) const {
    return idx >= impl_->normal_track_enabled.size() || impl_->normal_track_enabled[idx];
}

void AudioEngine::set_music_track_enabled(std::size_t idx, bool enabled) {
    if (idx < impl_->normal_track_enabled.size()) {
        impl_->normal_track_enabled[idx] = enabled;
    }
}

void AudioEngine::next_music_track() {
    impl_->start_mood_track(/*force_now=*/true);
}

void AudioEngine::tick() {
#ifdef ANNO_AUDIO_SDL3
    if (!impl_->ready) {
        return;
    }
    impl_->pump_speech_queue(SDL_GetTicks());
    if (impl_->music_stream == nullptr) {
        return;
    }
    if (idle(impl_->music_stream)) {
        bool should_start = false;
        const std::uint64_t now = SDL_GetTicks();
        {
            const std::lock_guard lock(impl_->music_feed->mutex);
            should_start =
                !impl_->music_feed->pending && now >= impl_->music_feed->retry_after_ms;
        }
        if (should_start) {
            impl_->start_mood_track();
        }
    }
#endif
}

} // namespace anno::audio
