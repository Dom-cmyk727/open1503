#pragma once
// When the steps of a multiplayer turn run. The host sends a turn every 100 ms, but it arrives a
// little early or late. A step that waited for a late turn moves the clock on by the time it was
// late, so the steps stay evenly spaced and later turns find that much time to spare.

#include <algorithm>
#include <cstdint>

namespace anno::app {

class TurnClock {
public:
    /// The time the last step was due: the figures move on from there.
    [[nodiscard]] std::uint64_t last_ms() const { return last_; }
    [[nodiscard]] bool due(std::uint64_t now, std::uint32_t period) const {
        return now >= last_ + period;
    }

    /// The next turn is not there yet.
    void missing(std::uint64_t now) { late_ = late_ || due(now, period_); }

    /// The next turn is there while this one still runs.
    void ready(std::uint64_t now) {
        if (ready_since_ == 0) {
            ready_since_ = now;
        }
    }

    /// A turn begins; `period`: ms between its steps. Returns the period to use.
    std::uint32_t begin(std::uint64_t now, std::uint32_t period) {
        const std::uint64_t due_at = last_ + period;
        std::uint64_t spare = 0;
        if (last_ == 0 || late_ || now > due_at + 200u) {
            last_ = now > period ? now - period : 0u;
        } else if (ready_since_ != 0 && due_at > ready_since_) {
            spare = due_at - ready_since_;
        }
        late_ = false;
        ready_since_ = 0;
        least_spare_ = std::min(least_spare_, spare);
        if (++turns_ == kWatchedTurns) {
            surplus_ = least_spare_ > kKeptSpareMs ? least_spare_ - kKeptSpareMs : 0u;
            least_spare_ = kNoTurnYet;
            turns_ = 0;
        }
        if (surplus_ >= 10u && period > 1u) { // trim ~10% (at least 1 ms) so 4x 5ms steps still drain surplus
            const std::uint32_t trim = std::max<std::uint32_t>(1u, period / 10u);
            surplus_ -= 10u;
            period = (period > trim) ? (period - trim) : 1u;
        }
        return period_ = period;
    }

    /// A step ran; period 0 = catching up.
    void stepped(std::uint64_t now, std::uint32_t period) {
        last_ = period == 0u ? now : last_ + period;
    }

private:
    static constexpr std::uint64_t kNoTurnYet = ~std::uint64_t{0};
    static constexpr std::uint64_t kKeptSpareMs = 20;
    static constexpr int kWatchedTurns = 20;

    std::uint64_t last_ = 0;
    std::uint64_t ready_since_ = 0;
    std::uint64_t least_spare_ = kNoTurnYet; ///< of the turns watched
    std::uint64_t surplus_ = 0;              ///< spare time to give back
    std::uint32_t period_ = 20;
    int turns_ = 0;
    bool late_ = false;
};

} // namespace anno::app
