// Read-only presentation telemetry & horizon forecasting for OPEN1503's Statistics Menu.
// Never mutates sim::World — safe in singleplayer and 5-player LAN lockstep multiplayer.
#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <vector>

#include <anno/sim/world.hpp>
#include <anno/ui/state.hpp>

namespace anno::app {

/// Shared presentation values for city status, the live HUD and the rolling history.
[[nodiscard]] std::string localized_good_name(const sim::TypeRegistry& reg, sim::GoodsId g);
[[nodiscard]] std::string city_display_name(const sim::Island&, const sim::City&, std::size_t idx);
[[nodiscard]] ui::StatsCityFinanceRow city_finance_row(const sim::CityAccounts&,
                                                       const sim::SimConfig&);
[[nodiscard]] inline std::int64_t player_unit_upkeep(const sim::Player& player) {
    return static_cast<std::int64_t>(player.upkeep_a) + player.upkeep_b;
}

/// Rolling 5-second game-clock ring buffer (up to 60 game minutes = 721 samples).
class StatisticsTracker {
  public:
    static constexpr std::uint64_t kSampleIntervalSec = 5;
    static constexpr std::size_t kMaxSamples = 721; // 60m + 1 endpoint

    struct CitySample {
        sim::CityRef ref;
        std::int64_t population = 0;
        std::int64_t net_balance = 0;
        std::vector<std::uint32_t> stock_88;
    };

    struct Sample {
        std::uint64_t game_seconds = 0;
        std::int64_t gold = 0;
        std::int64_t net_balance = 0;
        std::int64_t total_pop = 0;
        std::vector<CitySample> cities;
    };

    void clear() {
        samples_.clear();
        last_sample_sec_ = 0;
        has_sampled_ = false;
    }

    /// Captures a new sample whenever game_seconds advances by >= 5s (or on first call).
    void sample(const sim::World& w, sim::PlayerId player);

    [[nodiscard]] const std::deque<Sample>& samples() const { return samples_; }

  private:
    std::deque<Sample> samples_;
    std::uint64_t last_sample_sec_ = 0;
    bool has_sampled_ = false;
};

/// Pure read-only statistics & horizon forecast builder for All Islands (`city_filter < 0`)
/// or a selective player island (`city_filter >= 0`) over `horizon_min` (1/5/10/15/30/60m).
[[nodiscard]] ui::StatisticsHudView
build_statistics_hud(const sim::World& w, sim::PlayerId player, const StatisticsTracker& tracker,
                     int city_filter, std::uint32_t horizon_min,
                     const std::map<std::uint32_t, std::string>& building_names);

} // namespace anno::app
