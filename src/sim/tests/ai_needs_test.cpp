// The computer players' needs and production chains in the improved mode (AI-ECO-1, AI-ECO-3), on
// the game's own data (needs ANNO1503_GAME_DIR).
#include <algorithm>
#include <cstdint>
#include <string_view>
#include <vector>

#include <doctest/doctest.h>

#include <anno/sim/ai_needs.hpp>

#include "tutorial_town.hpp"

namespace {

namespace sim = anno::sim;

// Goods ids of the data.
constexpr sim::GoodsId kWool = 9, kGrain = 13, kIron = 15, kCharcoal = 23, kFood = 26,
                       kLeather = 27, kSalt = 28, kCloth = 33, kClothing = 36, kJewellery = 37,
                       kWine = 39, kTools = 41, kWood = 42, kBricks = 43, kMarble = 44,
                       kService = 76;
// Building ids of the data.
constexpr std::uint32_t kForester = 801, kSheepFarm = 807, kGrainFarm = 811, kWeaver = 1001,
                        kWeavingMill = 1005, kCharcoalBurner = 1035, kToolmaker = 1019;

// The goods priority table of the highest tier, as the improved mode orders the needs.
const std::vector<sim::GoodsId> kOrder = {26, 42, 41, 33, 43, 29, 15, 30, 31, 27,
                                          28, 36, 35, 38, 21, 34, 39, 32, 19};

bool has(const std::vector<sim::GoodsId>& v, sim::GoodsId g) {
    return std::find(v.begin(), v.end(), g) != v.end();
}

const sim::AiChainLink* link_of(const std::vector<sim::AiChainLink>& chain, sim::GoodsId good) {
    for (const auto& l : chain) {
        if (l.good == good) {
            return &l;
        }
    }
    return nullptr;
}

} // namespace

TEST_CASE("AI needs: the goods of each stage come from the population data") {
    const auto o = tutorial_town::load_original();
    if (!o) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const auto pioneers = sim::ai_stage_goods(*o->types, o->cfg, 0u, kOrder);
    REQUIRE_FALSE(pioneers.empty());
    // In the order of the priority table: food first.
    CHECK(pioneers.front() == kFood);
    CHECK(has(pioneers, kLeather));
    CHECK(has(pioneers, kCloth));
    CHECK(has(pioneers, kSalt));
    CHECK_FALSE(has(pioneers, kJewellery));
    // Goods only: the services (tavern, chapel ...) are not among them.
    CHECK(std::none_of(pioneers.begin(), pioneers.end(),
                       [](sim::GoodsId g) { return g >= kService; }));
    // Every stage keeps the needs of the stages below and adds its own.
    const auto aristocrats = sim::ai_stage_goods(*o->types, o->cfg, 4u, kOrder);
    for (const sim::GoodsId g : pioneers) {
        CHECK(has(aristocrats, g));
    }
    CHECK(has(aristocrats, kClothing));
    CHECK(has(aristocrats, kJewellery));
    CHECK(has(aristocrats, kWine));
    // The aristocrats' houses are built with marble.
    CHECK(has(aristocrats, kMarble));
    CHECK_FALSE(has(pioneers, kMarble));
    // A stage past the last is the last.
    CHECK(sim::ai_stage_goods(*o->types, o->cfg, 9u, kOrder) == aristocrats);
}

TEST_CASE("AI chains: from the good back to the raw material, by output per running cost") {
    const auto o = tutorial_town::load_original();
    if (!o) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const sim::TypeRegistry& types = *o->types;
    const sim::AiChainUsable all = [](const sim::BuildingType&) { return true; };

    // Cloth: the weaving mill makes more per running cost than the weaver; its wool comes from
    // sheep farms, which make more per running cost than cotton plantations. Grass is raw.
    const auto cloth = sim::ai_production_chain(types, kCloth, all);
    REQUIRE(cloth.size() == 2u);
    CHECK(cloth[0].type.v == kWeavingMill);
    CHECK(cloth[0].parent == -1);
    CHECK(cloth[1].type.v == kSheepFarm);
    CHECK(cloth[1].good == kWool);
    CHECK(cloth[1].parent == 0);
    // Without the research the weaving mill needs, the weaver makes the cloth.
    const sim::AiChainUsable no_research = [](const sim::BuildingType& bt) {
        return bt.research_id == 0u;
    };
    const auto plain = sim::ai_production_chain(types, kCloth, no_research);
    REQUIRE_FALSE(plain.empty());
    CHECK(plain[0].type.v == kWeaver);

    // How many: 3 t a minute of cloth take one weaving mill (3 t a minute) and enough sheep
    // farms for the wool the mill takes.
    const auto counts = sim::ai_chain_counts(cloth, 3u * 256u);
    REQUIRE(counts.size() == 2u);
    CHECK(counts[0] == 1u);
    const std::uint32_t sheep = (cloth[1].parent_use_88 + cloth[1].rate_88 - 1u) / cloth[1].rate_88;
    CHECK(counts[1] == sheep);
    CHECK(counts[1] > 1u);
    // No demand yet: still one of each link.
    const auto one = sim::ai_chain_counts(cloth, 0u);
    CHECK(one[0] == 1u);
    CHECK(one[1] >= 1u);

    // Tools: iron from ore and charcoal, charcoal from wood; the toolmaker takes wood too.
    const auto tools = sim::ai_production_chain(types, kTools, all);
    REQUIRE_FALSE(tools.empty());
    CHECK(tools[0].type.v == kToolmaker);
    REQUIRE(link_of(tools, kIron) != nullptr);
    REQUIRE(link_of(tools, kCharcoal) != nullptr);
    CHECK(link_of(tools, kCharcoal)->type.v == kCharcoalBurner);
    REQUIRE(link_of(tools, kWood) != nullptr);
    CHECK(link_of(tools, kWood)->type.v == kForester);
    for (std::size_t k = 1; k < tools.size(); ++k) {
        CHECK(tools[k].parent >= 0);
        CHECK(static_cast<std::size_t>(tools[k].parent) < k);
    }

    // A farm's crop is raw: grain ends at the grain farm.
    const auto grain = sim::ai_production_chain(types, kGrain, all);
    REQUIRE(grain.size() == 1u);
    CHECK(grain[0].type.v == kGrainFarm);

    // Nothing usable: no chain. A good nobody makes, too.
    const sim::AiChainUsable none = [](const sim::BuildingType&) { return false; };
    CHECK(sim::ai_production_chain(types, kFood, none).empty());
    CHECK(sim::ai_production_chain(types, kService, all).empty());
    // Bricks come from a stonemason and its quarry, which has no rate of its own.
    const auto bricks = sim::ai_production_chain(types, kBricks, all);
    REQUIRE(bricks.size() == 2u);
    CHECK(bricks[1].rate_88 == 0u);
    CHECK(sim::ai_chain_counts(bricks, 10u * 256u)[1] == 1u);
}

namespace {

sim::GoodsId goods_named(const sim::TypeRegistry& types, std::string_view name) {
    for (std::uint32_t g = 1; g < 256u; ++g) {
        const sim::GoodsInfo* info = types.goods(g);
        if (info != nullptr && info->name == name) {
            return g;
        }
    }
    return 0;
}

constexpr sim::GoodsId kAlcohol = 29;
constexpr std::uint32_t kInn = 1335;

} // namespace

TEST_CASE("AI needs: the services of a stage, who provides them and what they take") {
    const auto o = tutorial_town::load_original();
    if (!o) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const sim::TypeRegistry& types = *o->types;
    const sim::GoodsId inn = goods_named(types, "WIRTSHAUS");
    const sim::GoodsId chapel = goods_named(types, "KAPELLE");
    const sim::GoodsId church = goods_named(types, "KIRCHE");
    REQUIRE(inn != 0u);
    REQUIRE(chapel != 0u);
    REQUIRE(church != 0u);
    // The pioneers ask for an inn and a chapel; the citizens must have a church.
    const auto pioneers = sim::ai_stage_services(types, o->cfg, 0u, false);
    CHECK(has(pioneers, inn));
    CHECK(has(pioneers, chapel));
    CHECK_FALSE(has(pioneers, church));
    CHECK(has(sim::ai_stage_services(types, o->cfg, 2u, true), church));
    // Services are no goods.
    for (const sim::GoodsId g : pioneers) {
        CHECK_FALSE(has(sim::ai_stage_goods(types, o->cfg, 0u, kOrder), g));
    }
    // The inn is a provider of its service; the cheapest comes first.
    const auto inns = sim::ai_service_providers(types, inn);
    REQUIRE_FALSE(inns.empty());
    CHECK(std::any_of(inns.begin(), inns.end(), [](sim::TypeId t) { return t.v == kInn; }));
    for (std::size_t k = 1; k < inns.size(); ++k) {
        CHECK(types.find(inns[k - 1])->cost_gold <= types.find(inns[k])->cost_gold);
    }
    CHECK_FALSE(sim::ai_service_providers(types, chapel).empty());
    // What the inn takes, alcohol, is a need of the pioneers.
    CHECK(has(sim::ai_service_inputs(types, o->cfg, 0u), kAlcohol));
}

TEST_CASE("AI needs: the goods the citizens climb with have chains") {
    const auto o = tutorial_town::load_original();
    if (!o) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const sim::TypeRegistry& types = *o->types;
    const auto all = [](const sim::BuildingType&) { return true; };
    for (const std::string_view name : {"SEIDESTOFFE", "LAMPENOEL"}) {
        const sim::GoodsId g = goods_named(types, name);
        REQUIRE(g != 0u);
        CAPTURE(name);
        // A need of the merchants, and a chain makes it, so a colony or a city can supply it.
        CHECK(has(sim::ai_stage_goods(types, o->cfg, 3u, kOrder), g));
        const auto chain = sim::ai_production_chain(types, g, all);
        CHECK_FALSE(chain.empty());
    }
}

TEST_CASE("AI demand: resident Menge demand follows unlocked stages and scales inputs cleanly") {
    const auto o = tutorial_town::load_original();
    if (!o) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const sim::TypeRegistry& types = *o->types;
    const std::uint32_t pop100[5] = {100u, 0u, 0u, 0u, 0u};
    const std::uint32_t pop200[5] = {200u, 0u, 0u, 0u, 0u};
    // Stage 0 unlocked only: food and cloth are demanded, while salt (stage 3) and tavern alcohol
    // (WIRTSHAUS stage 2) stay 0 until their stage bits unlock.
    const std::uint32_t food100 = sim::ai_resident_demand_88(types, o->cfg, pop100, 1u << 0u, kFood);
    const std::uint32_t food200 = sim::ai_resident_demand_88(types, o->cfg, pop200, 1u << 0u, kFood);
    CHECK(food100 >= 220u);
    CHECK(food100 <= 360u);
    CHECK(food200 + 2u >= food100 * 2u);
    CHECK(food200 <= food100 * 2u + 2u);
    CHECK(sim::ai_resident_demand_88(types, o->cfg, pop100, 1u << 0u, kSalt) == 0u);
    CHECK(sim::ai_resident_demand_88(types, o->cfg, pop100, (1u << 0u) | (1u << 3u), kSalt) > 0u);
    CHECK(sim::ai_resident_demand_88(types, o->cfg, pop100, 1u << 0u, kAlcohol) == 0u);
    CHECK(sim::ai_resident_demand_88(types, o->cfg, pop100, (1u << 0u) | (1u << 2u), kAlcohol) >
          0u);

    // Phase A.2 chain sizing: low cloth demand (0.4 t/min = 102) needs only 1 sheep farm for the
    // weaving mill, rather than sizing sheep farms to 100% of the mill's full 3 t/min capacity.
    const sim::AiChainUsable all = [](const sim::BuildingType&) { return true; };
    const auto cloth = sim::ai_production_chain(types, kCloth, all);
    REQUIRE(cloth.size() == 2u);
    const auto small_counts = sim::ai_chain_counts(cloth, 102u);
    REQUIRE(small_counts.size() == 2u);
    CHECK(small_counts[0] == 1u);
    CHECK(small_counts[1] == 1u);
}

TEST_CASE("AI chains: split-island external inputs unlock workshops at the capital (Phase C.4)") {
    const auto o = tutorial_town::load_original();
    if (!o) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const sim::TypeRegistry& types = *o->types;
    const sim::GoodsId silk_cloth = goods_named(types, "SEIDESTOFFE");
    const sim::GoodsId silk_raw = goods_named(types, "SEIDE");
    const sim::GoodsId indigo = goods_named(types, "FARBSTOFFE");
    const sim::GoodsId jewelry = goods_named(types, "SCHMUCK");
    const sim::GoodsId gold = goods_named(types, "GOLD");
    const sim::GoodsId gems = goods_named(types, "EDELSTEINE");
    REQUIRE((silk_cloth != 0u && silk_raw != 0u && indigo != 0u));
    REQUIRE((jewelry != 0u && gold != 0u && gems != 0u));

    // A northern capital that can build workshops (Dye Works, Goldsmith) but has no Silk, Indigo,
    // Gold, or Gem mines locally: without external supply both chains are empty.
    const sim::AiChainUsable workshops_only = [](const sim::BuildingType& bt) {
        return bt.cls == sim::RuntimeClass::Workshop;
    };
    CHECK(sim::ai_production_chain(types, silk_cloth, workshops_only).empty());
    CHECK(sim::ai_production_chain(types, jewelry, workshops_only).empty());

    // When Silk & Indigo are supplied by colonies, the capital builds Dye Works (1 link).
    const sim::AiChainExternal has_silk_indigo = [&](sim::GoodsId g) {
        return g == silk_raw || g == indigo;
    };
    const auto dye = sim::ai_production_chain(types, silk_cloth, workshops_only, has_silk_indigo);
    REQUIRE(dye.size() == 1u);
    CHECK(dye[0].good == silk_cloth);

    // When Gold & Gems are supplied by colonies, the capital builds Goldsmith (1 link).
    const sim::AiChainExternal has_gold_gems = [&](sim::GoodsId g) {
        return g == gold || g == gems;
    };
    const auto smith = sim::ai_production_chain(types, jewelry, workshops_only, has_gold_gems);
    REQUIRE(smith.size() == 1u);
    CHECK(smith[0].good == jewelry);
}
