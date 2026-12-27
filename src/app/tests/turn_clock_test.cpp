// The steps of multiplayer turns stay evenly spaced although the turns arrive unevenly.
#include <algorithm>
#include <cstdint>
#include <vector>

#include <doctest/doctest.h>

#include <anno/app/turn_clock.hpp>

namespace {

/// The times at which the steps run, with frames of 4 ms; `arrival` of each turn in ms.
std::vector<std::uint64_t> play(const std::vector<std::uint64_t>& arrival) {
    anno::app::TurnClock clock;
    std::vector<std::uint64_t> steps;
    std::size_t turn = 0;
    int left = 0;
    std::uint32_t period = 20;
    for (std::uint64_t now = 4; turn < arrival.size() || left > 0; now += 4) {
        for (bool more = true; more;) {
            more = false;
            if (left == 0) {
                if (turn == arrival.size() || arrival[turn] > now) {
                    clock.missing(now);
                    break;
                }
                ++turn;
                left = 5;
                period = clock.begin(now, 20);
            }
            if (turn < arrival.size() && arrival[turn] <= now) {
                clock.ready(now);
            }
            if (clock.due(now, period)) {
                clock.stepped(now, period);
                steps.push_back(now);
                --left;
                more = true;
            }
        }
    }
    return steps;
}

std::uint64_t widest_gap(const std::vector<std::uint64_t>& steps, std::size_t from) {
    std::uint64_t widest = 0;
    for (std::size_t i = from + 1; i < steps.size(); ++i) {
        widest = std::max(widest, steps[i] - steps[i - 1]);
    }
    return widest;
}

} // namespace

TEST_CASE("turn clock: one late turn does not leave a pause in every later turn") {
    std::vector<std::uint64_t> arrival;
    for (std::uint64_t i = 1; i <= 40; ++i) {
        arrival.push_back(i * 100u + (i == 10u ? 90u : 0u));
    }
    CHECK(widest_gap(play(arrival), 10u * 5u) <= 24u);
}

TEST_CASE("turn clock: turns that arrive up to 30 ms late still play evenly") {
    std::vector<std::uint64_t> arrival;
    for (std::uint64_t i = 1; i <= 100; ++i) {
        arrival.push_back(i * 100u + (i * 37u) % 31u);
    }
    CHECK(widest_gap(play(arrival), 40u * 5u) <= 24u);
}

TEST_CASE("turn clock: time to spare after a pause is given back") {
    std::vector<std::uint64_t> arrival;
    for (std::uint64_t i = 1; i <= 100; ++i) {
        arrival.push_back(i * 100u + (i == 10u ? 90u : 0u));
    }
    const auto steps = play(arrival);
    CHECK(steps[49u] > arrival[9] + 70u);              // the pause itself
    CHECK(steps[99u * 5u] <= arrival[99] + 30u);       // later orders act without delay
}

TEST_CASE("turn clock: 4x 5ms step period still trims surplus instead of truncating to zero") {
    anno::app::TurnClock clock;
    std::uint64_t now = 1000;
    std::uint32_t period = clock.begin(now, 5u);
    CHECK(period == 5u);
    bool trimmed = false;
    for (int t = 0; t < 45; ++t) {
        // Next turn arrives 35 ms early (after 3 of 10 substeps) -> builds > 20 ms kept spare.
        for (int s = 0; s < 10; ++s) {
            if (s == 3) {
                clock.ready(now);
            }
            now += period;
            clock.stepped(now, period);
        }
        period = clock.begin(now, 5u);
        if (period < 5u) {
            trimmed = true;
        }
    }
    CHECK(trimmed);
}
