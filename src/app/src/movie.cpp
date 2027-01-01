#include <anno/app/movie.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <sstream>

#ifdef ANNO_HAVE_MOVIES
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}
#endif

namespace anno::app {

namespace fs = std::filesystem;

namespace {

std::string upper(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return s;
}

fs::path in_folder(const fs::path& folder, std::string_view name) {
    const auto want = upper(std::string(name));
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        if (upper(it->path().filename().string()) == want) {
            return it->path();
        }
    }
    return {};
}

} // namespace

std::vector<MovieSlide> parse_picture_show(std::string_view text) {
    // "<KEY>" lines, each followed by its value; IMAGEPATH begins the next picture.
    std::vector<MovieSlide> out;
    std::istringstream in{std::string(text)};
    std::string line, key;
    while (std::getline(in, line)) {
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        if (line.front() == '<' && line.back() == '>') {
            key = upper(line);
            continue;
        }
        if (key == "<IMAGEPATH>") {
            out.push_back({line, {}, 0.0});
        } else if (!out.empty() && key == "<IMAGETIME>") {
            const double s = std::strtod(line.c_str(), nullptr);
            out.back().seconds = std::isfinite(s) ? std::clamp(s, 0.0, 600.0) : 0.0;
        } else if (!out.empty() && key == "<SOUND>") {
            out.back().sound = line;
        }
        key.clear();
    }
    return out;
}

fs::path find_movie(const fs::path& scenario, const fs::path& videos, std::string_view name) {
    if (name.empty() || name.find_first_of("/\\") != std::string_view::npos) {
        return {};
    }
    auto file = in_folder(scenario.parent_path(), name);
    return file.empty() ? in_folder(videos, name) : file;
}

fs::path campaign_movie(const fs::path& scenario, bool after) {
    const auto name = upper(scenario.stem().string()); // S01_MM_01
    const auto digit = [&](std::size_t i) { return name[i] >= '0' && name[i] <= '9'; };
    if (name.size() != 9 || name.compare(0, 4, "S01_") != 0 || !digit(4) || !digit(5) ||
        name[6] != '_') {
        return {};
    }
    return in_folder(scenario.parent_path(),
                     "SZ" + name.substr(4, 2) + (after ? "_OUTRO.BIK" : ".BIK"));
}

#ifdef ANNO_HAVE_MOVIES
namespace {

struct Free {
    void operator()(AVFormatContext* p) const { avformat_close_input(&p); }
    void operator()(AVCodecContext* p) const { avcodec_free_context(&p); }
    void operator()(AVFrame* p) const { av_frame_free(&p); }
    void operator()(AVPacket* p) const { av_packet_free(&p); }
};
template <class T> using Held = std::unique_ptr<T, Free>;

/// The planes of `f` as RGBA (BT.601, the only matrix these files use).
bool to_rgba(const AVFrame& f, assets::Rgba& out) {
    int shift_x = 0, shift_y = 0;
    bool full = f.color_range == AVCOL_RANGE_JPEG;
    switch (f.format) {
    case AV_PIX_FMT_YUVJ420P: full = true; [[fallthrough]];
    case AV_PIX_FMT_YUV420P:
    case AV_PIX_FMT_YUVA420P: shift_x = shift_y = 1; break;
    case AV_PIX_FMT_YUVJ422P: full = true; [[fallthrough]];
    case AV_PIX_FMT_YUV422P: shift_x = 1; break;
    case AV_PIX_FMT_YUVJ444P: full = true; [[fallthrough]];
    case AV_PIX_FMT_YUV444P: break;
    default: return false;
    }
    if (f.width <= 0 || f.height <= 0 || f.width > 4096 || f.height > 4096) {
        return false;
    }
    out.width = static_cast<decltype(out.width)>(f.width);
    out.height = static_cast<decltype(out.height)>(f.height);
    out.pixels.resize(static_cast<std::size_t>(f.width) * static_cast<std::size_t>(f.height) * 4u);
    const int gain = full ? 65536 : 76309, base = full ? 0 : 16; // 255/219 of 65536
    const int rv = full ? 91881 : 104597, gu = full ? 22554 : 25675, gv = full ? 46802 : 53279,
              bu = full ? 116130 : 132201;
    const auto clamp = [](int v) { return static_cast<std::uint8_t>(std::clamp(v >> 16, 0, 255)); };
    std::uint8_t* to = out.pixels.data();
    for (int y = 0; y < f.height; ++y) {
        const auto* ly = f.data[0] + std::ptrdiff_t{y} * f.linesize[0];
        const auto* lu = f.data[1] + std::ptrdiff_t{y >> shift_y} * f.linesize[1];
        const auto* lv = f.data[2] + std::ptrdiff_t{y >> shift_y} * f.linesize[2];
        for (int x = 0; x < f.width; ++x, to += 4) {
            const int l = (ly[x] - base) * gain + 32768;
            const int u = lu[x >> shift_x] - 128, v = lv[x >> shift_x] - 128;
            to[0] = clamp(l + rv * v);
            to[1] = clamp(l - gu * u - gv * v);
            to[2] = clamp(l + bu * u);
            to[3] = 255;
        }
    }
    return true;
}

Held<AVCodecContext> decoder(AVCodecID id, const AVCodecParameters* parameters) {
    const AVCodec* codec = avcodec_find_decoder(id);
    Held<AVCodecContext> c(codec != nullptr ? avcodec_alloc_context3(codec) : nullptr);
    if (!c || (parameters != nullptr && avcodec_parameters_to_context(c.get(), parameters) < 0)) {
        return {};
    }
    c->thread_count = 1;
    return avcodec_open2(c.get(), codec, nullptr) < 0 ? Held<AVCodecContext>{} : std::move(c);
}

class BinkMovie final : public Movie {
public:
    bool start(const fs::path& file) {
        AVFormatContext* raw = nullptr;
        const auto name = file.u8string(); // FFmpeg takes UTF-8 on every platform
        if (avformat_open_input(&raw, reinterpret_cast<const char*>(name.c_str()), nullptr,
                                nullptr) < 0) {
            return false;
        }
        format_.reset(raw);
        for (unsigned i = 0; i < format_->nb_streams; ++i) {
            const AVStream* s = format_->streams[i];
            const auto* p = s->codecpar;
            if (p->codec_type == AVMEDIA_TYPE_VIDEO && !video_) {
                video_ = decoder(p->codec_id, p);
                video_index_ = static_cast<int>(i);
                const double fps = av_q2d(s->avg_frame_rate.num > 0 ? s->avg_frame_rate
                                                                     : av_inv_q(s->time_base));
                fps_ = fps > 0.1 && fps < 200.0 ? fps : 25.0;
            } else if (p->codec_type == AVMEDIA_TYPE_AUDIO && !audio_) {
                audio_ = decoder(p->codec_id, p);
                audio_index_ = static_cast<int>(i);
            }
        }
        if (audio_) {
            rate_ = audio_->sample_rate;
            channels_ = audio_->ch_layout.nb_channels;
            if (rate_ < 4000 || rate_ > 192000 || channels_ < 1 || channels_ > 2) {
                audio_.reset();
                rate_ = channels_ = 0;
            }
        }
        return video_ && frame_ && packet_;
    }
    bool next(assets::Rgba& picture, double& until) override {
        while (true) {
            if (avcodec_receive_frame(video_.get(), frame_.get()) == 0) {
                until = static_cast<double>(++shown_) / fps_;
                return to_rgba(*frame_, picture);
            }
            if (ended_) {
                return false;
            }
            if (av_read_frame(format_.get(), packet_.get()) < 0) {
                ended_ = true;
                avcodec_send_packet(video_.get(), nullptr);
                continue;
            }
            if (packet_->stream_index == video_index_) {
                avcodec_send_packet(video_.get(), packet_.get());
            } else if (audio_ && packet_->stream_index == audio_index_ &&
                       avcodec_send_packet(audio_.get(), packet_.get()) == 0) {
                while (avcodec_receive_frame(audio_.get(), frame_.get()) == 0) {
                    add_sound(*frame_);
                }
            }
            av_packet_unref(packet_.get());
        }
    }

private:
    void add_sound(const AVFrame& f) {
        const bool planar = f.format == AV_SAMPLE_FMT_FLTP;
        if (!planar && f.format != AV_SAMPLE_FMT_FLT) {
            return;
        }
        for (int i = 0; i < f.nb_samples; ++i) {
            for (int c = 0; c < channels_; ++c) {
                const auto* from = reinterpret_cast<const float*>(f.extended_data[planar ? c : 0]);
                const float v = from[planar ? i : i * channels_ + c];
                sound_.push_back(
                    static_cast<std::int16_t>(std::lround(std::clamp(v, -1.0F, 1.0F) * 32767.0F)));
            }
        }
    }

    Held<AVFormatContext> format_;
    Held<AVCodecContext> video_, audio_;
    Held<AVFrame> frame_{av_frame_alloc()};
    Held<AVPacket> packet_{av_packet_alloc()};
    int video_index_ = -1, audio_index_ = -1;
    double fps_ = 25.0;
    std::uint64_t shown_ = 0;
    bool ended_ = false;
};

std::vector<std::uint8_t> bytes_of(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

class PictureShow final : public Movie {
public:
    bool start(const fs::path& file) {
        folder_ = file.parent_path();
        rate_ = static_cast<int>(kRate);
        channels_ = 2;
        const auto text = bytes_of(file);
        slides_ = parse_picture_show({reinterpret_cast<const char*>(text.data()), text.size()});
        return !slides_.empty();
    }
    bool next(assets::Rgba& picture, double& until) override {
        while (at_ < slides_.size()) {
            const MovieSlide& slide = slides_[at_++];
            auto jpeg = bytes_of(in_folder(folder_, slide.image));
            if (jpeg.empty() || !decode(std::move(jpeg), picture)) {
                continue;
            }
            // A sound longer than its picture is heard to the end.
            const double heard = slide.sound.empty() ? 0.0 : add_wave(slide.sound);
            time_ += std::max(slide.seconds, heard);
            until = time_;
            // Silence until the next picture, with which the next sound begins.
            sound_.resize(sound_.size() + 2u * static_cast<std::size_t>(std::llround(
                                                   std::max(0.0, slide.seconds - heard) *
                                                   static_cast<double>(kRate))));
            return true;
        }
        return false;
    }

private:
    static bool decode(std::vector<std::uint8_t> jpeg, assets::Rgba& picture) {
        const auto size = static_cast<int>(jpeg.size());
        jpeg.resize(jpeg.size() + AV_INPUT_BUFFER_PADDING_SIZE);
        auto codec = decoder(AV_CODEC_ID_MJPEG, nullptr);
        const Held<AVPacket> packet(av_packet_alloc());
        const Held<AVFrame> frame(av_frame_alloc());
        if (!codec || !packet || !frame) {
            return false;
        }
        packet->data = jpeg.data();
        packet->size = size;
        return avcodec_send_packet(codec.get(), packet.get()) == 0 &&
               avcodec_receive_frame(codec.get(), frame.get()) == 0 && to_rgba(*frame, picture);
    }
    /// Adds a PCM file of 8 or 16 bits as 44.1 kHz stereo; returns its length in seconds.
    double add_wave(const std::string& name) {
        const auto d = bytes_of(in_folder(folder_, name));
        const auto u32 = [&](std::size_t i) {
            return std::uint32_t{d[i]} | std::uint32_t{d[i + 1]} << 8 | std::uint32_t{d[i + 2]} << 16 |
                   std::uint32_t{d[i + 3]} << 24;
        };
        std::uint32_t rate = 0;
        std::size_t channels = 0, width = 0; // of one value, in bytes
        for (std::size_t at = 12; at + 8 <= d.size();) {
            const std::string_view id(reinterpret_cast<const char*>(d.data()) + at, 4);
            const std::size_t body = at + 8;
            const std::size_t size = std::min<std::size_t>(u32(at + 4), d.size() - body);
            if (id == "fmt " && size >= 16) {
                const bool pcm = d[body] == 1 && d[body + 1] == 0;
                channels = d[body + 2];
                rate = u32(body + 4);
                width = pcm && (d[body + 14] == 8 || d[body + 14] == 16) ? d[body + 14] / 8u : 0u;
            } else if (id == "data" && width != 0 && (channels == 1 || channels == 2) &&
                       rate >= 4000 && rate <= 192000) {
                const std::size_t count = size / (width * channels);
                const auto value = [&](std::size_t i, std::size_t channel) {
                    const std::size_t from = body + (i * channels + channel) * width;
                    return width == 1 ? (int{d[from]} - 128) * 256
                                      : int{static_cast<std::int16_t>(
                                            static_cast<std::uint16_t>(d[from] | d[from + 1] << 8))};
                };
                const std::uint64_t made = std::uint64_t{count} * kRate / rate;
                for (std::uint64_t i = 0; i < made; ++i) {
                    const std::uint64_t place = i * rate;
                    const auto one = static_cast<std::size_t>(place / kRate);
                    const auto two = std::min(one + 1, count - 1);
                    const auto part = static_cast<int>(place % kRate * 256 / kRate);
                    for (const std::size_t c : {std::size_t{0}, channels - 1}) {
                        sound_.push_back(static_cast<std::int16_t>(
                            (value(one, c) * (256 - part) + value(two, c) * part) / 256));
                    }
                }
                return static_cast<double>(count) / rate;
            }
            at = body + size + (size & 1u);
        }
        return 0.0;
    }

    static constexpr std::uint64_t kRate = 44100;
    fs::path folder_;
    std::vector<MovieSlide> slides_;
    std::size_t at_ = 0;
    double time_ = 0.0;
};

} // namespace

std::unique_ptr<Movie> Movie::open(const fs::path& file) {
    av_log_set_level(AV_LOG_ERROR);
    if (upper(file.extension().string()) == ".DDF") {
        auto show = std::make_unique<PictureShow>();
        return show->start(file) ? std::unique_ptr<Movie>(std::move(show)) : nullptr;
    }
    auto movie = std::make_unique<BinkMovie>();
    return movie->start(file) ? std::unique_ptr<Movie>(std::move(movie)) : nullptr;
}
#else
std::unique_ptr<Movie> Movie::open(const fs::path&) {
    return nullptr;
}
#endif

} // namespace anno::app
