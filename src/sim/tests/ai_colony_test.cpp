// The computer players' colonies in the improved mode (AI-LOG-2).
#include <vector>

#include <doctest/doctest.h>

#include <anno/sim/ai_colony.hpp>

namespace {

namespace sim = anno::sim;

constexpr sim::GoodsId kSalt = 28, kSpices = 31, kTobacco = 32;

} // namespace

TEST_CASE("AI colony: the worth is what the inhabitants pay less what the colony costs") {
    // 4 t a minute at 30 gold a ton: 120 gold a minute, less 50 for the warehouse and chain.
    CHECK(sim::ai_colony_value({kSpices, 4u * 256u, 30u, 50}) == 70);
    // No demand: only the cost.
    CHECK(sim::ai_colony_value({kSpices, 0u, 30u, 50}) == -50);
    // Half a ton a minute at 10 gold: 5 gold.
    CHECK(sim::ai_colony_value({kSalt, 128u, 10u, 0}) == 5);
}

TEST_CASE("AI colony: the good worth the most, and none that costs more than it brings") {
    const std::vector<sim::AiColonyOption> options = {
        {kSalt, 2u * 256u, 20u, 30},    // 10
        {kSpices, 3u * 256u, 40u, 60},  // 60
        {kTobacco, 3u * 256u, 30u, 30}, // 60, a tie: the first wins
    };
    REQUIRE(sim::ai_best_colony(options).has_value());
    CHECK(*sim::ai_best_colony(options) == kSpices);
    // Not the first good of a fixed list: salt comes first, but is worth less.
    const std::vector<sim::AiColonyOption> losing = {{kSalt, 256u, 10u, 40},
                                                     {kSpices, 0u, 40u, 60}};
    CHECK_FALSE(sim::ai_best_colony(losing).has_value());
    CHECK_FALSE(sim::ai_best_colony({}).has_value());
}
