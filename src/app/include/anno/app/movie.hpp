// The game's movies: Bink files (.bik) and the picture shows of the add-on (.ddf: pictures, how long
// each is shown, and a sound for each). Decoding only; the window shows the frames and plays the
// sound. Built without FFmpeg (ANNO_HAVE_MOVIES off), open() returns nothing.
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <anno/assets/texture.hpp>

namespace anno::app {

/// One picture of a show. The names are as the file gives them, relative to it.
struct MovieSlide {
    std::string image, sound;
    double seconds = 0.0;
};
[[nodiscard]] std::vector<MovieSlide> parse_picture_show(std::string_view text);

/// The movie `name` of a mission: beside its scenario, else in the game's movie folder. Upper and
/// lower case are the same. Empty when there is none.
[[nodiscard]] std::filesystem::path find_movie(const std::filesystem::path& scenario,
                                               const std::filesystem::path& videos,
                                               std::string_view name);
/// The movie before a campaign mission and the one after it is won ("S01_03_01.sze": "Sz03.bik",
/// "Sz03_outro.bik"). Empty for other scenarios and for missions without one.
[[nodiscard]] std::filesystem::path campaign_movie(const std::filesystem::path& scenario,
                                                   bool after);

class Movie {
public:
    /// Nothing when the file is missing or cannot be read.
    [[nodiscard]] static std::unique_ptr<Movie> open(const std::filesystem::path& file);
    virtual ~Movie() = default;

    /// The next picture; false at the end. It is shown until `until` seconds after the start.
    virtual bool next(assets::Rgba& picture, double& until) = 0;
    /// The sound decoded so far and not taken yet: 16 bit, `channels()` values a sample.
    [[nodiscard]] std::vector<std::int16_t> take_sound() { return std::exchange(sound_, {}); }
    [[nodiscard]] int rate() const { return rate_; }
    [[nodiscard]] int channels() const { return channels_; }

protected:
    std::vector<std::int16_t> sound_;
    int rate_ = 0, channels_ = 0;
};

} // namespace anno::app
