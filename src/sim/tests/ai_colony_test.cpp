// The computer players' colonies in the improved mode (AI-LOG-2).
#include <vector>

#include <doctest/doctest.h>

#include <anno/sim/ai_colony.hpp>
#include <anno/sim/synthetic.hpp>
#include <anno/sim/tick.hpp>
#include <anno/sim/world_gen.hpp>

#include "../src/ai_internal.hpp"
#include "freight_helpers.hpp"
#include "slice_helpers.hpp"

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

TEST_CASE("AI colony: ore market expansion tracks discovered uncovered deposits and endless prop2") {
    auto synth = sim::synthetic::make_synthetic_types();
    REQUIRE(synth.ok());
    sim::SimConfig cfg;

    // Endless worlds must initialize prop2 to kAiDefaultDifficulty (2) so AI city limits are not
    // handicapped to Easy (-2 cities).
    sim::EndlessGenParams ep;
    ep.seed = 77;
    ep.player_count = 4;
    ep.human_count = 1;
    auto gen = sim::generate_endless_world(ep, *synth.value().registry, cfg);
    REQUIRE(gen.ok());
    CHECK(gen.value().loaded.spec.settings.prop2 == sim::ai_detail::kAiDefaultDifficulty);
    CHECK(gen.value().loaded.spec.settings.prop10 == 1u);
    CHECK(gen.value().loaded.spec.settings.depletes());
    // The setup's choices end up in the world settings and change nothing else.
    auto chosen = ep;
    chosen.choices = {0u, 2u, 1u};
    const auto other = sim::generate_endless_world(chosen, *synth.value().registry, cfg);
    REQUIRE(other.ok());
    const auto& set = other.value().loaded.spec.settings;
    CHECK(set.prop2 == 0u);
    CHECK(set.prop10 == 2u);
    CHECK_FALSE(set.depletes());
    CHECK(other.value().layout_digest == gen.value().layout_digest);

    // Discovered ore outside existing market radius requires another stepping-stone market;
    // undiscovered ore or ore owned within kAiColonyOreCoverRadius does not.
    auto w = freight_test::make();
    const slice_test::Tick tick(w, 500);
    sim::Island isl;
    isl.index = sim::IslandId{0};
    REQUIRE(isl.tiles.reset(0, 0, 64, 64, 16));
    const auto ore_idx = isl.tile_index(50, 10);
    isl.tiles.set_owner(ore_idx, w.config().neutral_owner);
    sim::City city;
    city.number = sim::CityNo{1};
    sim::Building kontor;
    kontor.x = 10;
    kontor.y = 10;
    sim::OreObject ore;
    ore.x = 50;
    ore.y = 10;
    isl.ore_objects.push_back(ore);

    sim::ai_detail::CityCensus cc;
    cc.island = &isl;
    cc.city = &city;
    cc.markets.push_back(&kontor);

    const sim::PlayerId p2{2};
    CHECK_FALSE(sim::ai_detail::colony_needs_ore_market(cc, tick.ctx, p2));
    isl.ore_objects[0].discovered.push_back(p2);
    CHECK(sim::ai_detail::colony_needs_ore_market(cc, tick.ctx, p2));
    sim::Building mkt;
    mkt.x = 40;
    mkt.y = 10;
    cc.markets.push_back(&mkt);
    // Still neutral tile -> still needs claim.
    CHECK(sim::ai_detail::colony_needs_ore_market(cc, tick.ctx, p2));
    isl.tiles.set_owner(ore_idx, city.number.v);
    // Owned and within 10 <= kAiColonyOreCoverRadius of mkt -> covered!
    CHECK_FALSE(sim::ai_detail::colony_needs_ore_market(cc, tick.ctx, p2));
}
