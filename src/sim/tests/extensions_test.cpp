// Seven SAVE-SECTIONS-1b proofs (spec: state.md §9.8); no test type enters anno_sim.
#include <algorithm>
#include <array>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <doctest/doctest.h>

#include <anno/sim/state_fields.hpp>

#include "island_helpers.hpp"
namespace sim = anno::sim;
namespace {
template <std::uint16_t Tag> struct TagOnly {
    static constexpr std::uint16_t tag = Tag;
};
struct SyntheticState {
    std::uint16_t small = 0;
    std::uint32_t large = 0;
    friend bool operator==(const SyntheticState&, const SyntheticState&) = default;
};
struct SyntheticExtension {
    using Payload = SyntheticState;
    static constexpr std::uint16_t tag = 0xf001;
    static constexpr const char* name = "synthetic_extension";
    static constexpr Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) { return context.synthetic; }
    template <class A, class P> static void fields(A& a, P& payload) {
        a.u16(payload.small);
        a.u32(payload.large);
    }
    static std::string validate(const Payload& payload) {
        return payload.large <= 1000000 ? "" : "large exceeds 1000000";
    }
};
struct TestContext {
    SyntheticState synthetic;
    sim::FisherRules fisher_rules{};
    sim::RoadRules road_rules{};
    sim::AiRules ai_rules{};
    sim::StorageRules storage_rules{};
    sim::RoadAccessRules road_access_rules{};
    sim::GolondrinaRules golondrina{};
    sim::WildlifeRules wildlife_rules{};
    sim::GameplayRules gameplay_rules{};
    sim::MissionState mission{};
    sim::AiStateTable ai_state{};
    sim::AiProfileTable ai_profiles{};
    sim::FreightReceipts freight_receipts{};
    sim::CityTaxTable city_taxes{};
    sim::HuntingState hunting{};
    sim::WhalingState whaling{};
    sim::SiegeArsenalState siege_arsenal{};
    sim::WildlifeState wildlife{};
    sim::FireState fires{};
    sim::ResearchQueueState research_queue{};
    sim::ScenarioScriptState scenario_script{};
    template <sim::StateSection Section>
    using List = std::conditional_t<Section == sim::StateSection::Figures,
                                    sim::TestExtensionList<SyntheticExtension>,
                                    sim::ExtensionContext::List<Section>>;
    friend bool operator==(const TestContext&, const TestContext&) = default;
};
TestContext present() {
    return {{0x1234, 0x89ab}};
}
std::vector<std::uint8_t> save(const sim::World& world, const TestContext& context) {
    return sim::StateIO::save_with_extensions(world, context);
}
auto load(const std::vector<std::uint8_t>& bytes, TestContext& context) {
    return sim::StateIO::load_with_extensions(bytes, sim::TypeRegistry::empty(), sim::Seams{},
                                              context);
}
std::uint64_t hash(const sim::World& world, const TestContext& context,
                   sim::HashTree* tree = nullptr) {
    sim::HashArchive archive({tree, 1, false});
    sim::StateIO::world(archive, world, context);
    return archive.finish();
}
std::vector<std::uint8_t> flat(const sim::World& world, const TestContext& context) {
    sim::WriteArchive archive;
    sim::StateIO::world(archive, world, context);
    return archive.take();
}
struct Range {
    std::size_t length_at, begin, end;
};
std::array<Range, 10> ranges(const std::vector<std::uint8_t>& bytes) {
    REQUIRE(bytes.at(20) == 0);
    std::size_t at = 21;
    std::array<Range, 10> out{};
    for (auto& range : out) {
        REQUIRE(at + 8 <= bytes.size());
        std::uint64_t length = 0;
        for (std::size_t i = 0; i < 8; ++i)
            length |= std::uint64_t{bytes[at + i]} << (8 * i);
        REQUIRE(length <= bytes.size() - at - 8);
        range = {at, at + 8, at + 8 + static_cast<std::size_t>(length)};
        at = range.end;
    }
    return out;
}
std::vector<std::uint8_t> flatten(const std::vector<std::uint8_t>& bytes) {
    std::vector<std::uint8_t> out;
    for (const auto& r : ranges(bytes))
        out.insert(out.end(), bytes.begin() + static_cast<std::ptrdiff_t>(r.begin),
                   bytes.begin() + static_cast<std::ptrdiff_t>(r.end));
    return out;
}
struct Entry {
    std::uint16_t tag = SyntheticExtension::tag;
    std::uint32_t length = 6;
    std::vector<std::uint8_t> payload{0x34, 0x12, 0xab, 0x89, 0, 0};
};
std::vector<std::uint8_t> altered(const std::vector<std::uint8_t>& good,
                                  const std::vector<Entry>& entries) {
    const auto r = ranges(good)[6];
    // version4 + default FigureRegistry base31, per §9.8. Replace just its extension list.
    REQUIRE(r.end - r.begin == 55);
    sim::WriteArchive list;
    list.count(entries.size());
    for (const auto& entry : entries) {
        list.u16(entry.tag);
        list.u32(entry.length);
        list.bytes(entry.payload);
    }
    const auto first = good.begin() + static_cast<std::ptrdiff_t>(r.begin + 35);
    std::vector<std::uint8_t> bad(good.begin(), first);
    bad.insert(bad.end(), list.data().begin(), list.data().end());
    bad.insert(bad.end(), good.begin() + static_cast<std::ptrdiff_t>(r.end), good.end());
    const std::size_t length = 35 + list.data().size();
    for (std::size_t i = 0; i < 8; ++i)
        bad[r.length_at + i] = static_cast<std::uint8_t>(length >> (8 * i));
    island_test::reseal(bad);
    REQUIRE(bad != good);
    return bad;
}
} // namespace

TEST_CASE("extensions round trip: native and flat context commits with the world and absent means "
          "default") {
    sim::World world;
    const auto context = present();
    const auto bytes = save(world, context);
    TestContext restored{{7, 9}};
    auto loaded = load(bytes, restored);
    REQUIRE(loaded.ok());
    CHECK(restored == context);
    CHECK(save(loaded.value(), restored) == bytes);
    CHECK(hash(loaded.value(), restored) == hash(world, context));
    auto raw = flat(world, context);
    sim::World target(7);
    TestContext read_context{{9, 12}};
    sim::ReadArchive archive(raw);
    sim::StateIO::world(archive, target, read_context);
    REQUIRE_FALSE(archive.failed());
    CHECK(archive.remaining() == 0);
    CHECK(read_context == context);
    CHECK(flat(target, read_context) == raw);
    // Loading an absent entry resets a previously present value, in both readers.
    auto absent = load(world.save(), restored);
    REQUIRE(absent.ok());
    CHECK(restored == TestContext{});
    raw = flat(world, TestContext{});
    sim::ReadArchive absent_reader(raw);
    sim::StateIO::world(absent_reader, target, read_context);
    REQUIRE_FALSE(absent_reader.failed());
    CHECK(read_context == TestContext{});
}

TEST_CASE("extensions default: registering an absent feature changes no byte or hash") {
    const sim::World world;
    const TestContext context;
    CHECK(save(world, context) == world.save());
    CHECK(hash(world, context) == world.state_hash());
    sim::WriteArchive production;
    sim::fields(production, world);
    CHECK(flat(world, context) == production.data());
}

TEST_CASE("extensions present: only figures moves and bytes and digest agree with the independent "
          "oracle") {
    const sim::World world;
    const auto context = present();
    sim::HashTree old_tree, new_tree;
    static_cast<void>(world.state_hash(old_tree, 1));
    CHECK(hash(world, context, &new_tree) != world.state_hash());
    REQUIRE(old_tree.root.children.size() == 10);
    REQUIRE(new_tree.root.children.size() == 10);
    for (std::size_t i = 0; i < 10; ++i) {
        INFO(i);
        CHECK((old_tree.root.children[i].hash == new_tree.root.children[i].hash) == (i != 6));
    }
    std::ifstream in(ANNO_EXTENSION_ORACLE_FILE);
    std::string name, hex, digest;
    REQUIRE(bool(in >> name >> hex >> digest));
    CHECK(name == "synthetic_figures");
    std::vector<std::uint8_t> expected;
    for (std::size_t i = 0; i < hex.size(); i += 2)
        expected.push_back(static_cast<std::uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
    const auto bytes = save(world, context);
    const auto r = ranges(bytes)[6];
    CHECK(std::vector<std::uint8_t>(bytes.begin() + static_cast<std::ptrdiff_t>(r.begin),
                                    bytes.begin() + static_cast<std::ptrdiff_t>(r.end)) ==
          expected);
    CHECK(new_tree.root.children[6].hash == std::stoull(digest, nullptr, 16));
    // Raw hashing, tracing and writing visit exactly the same primitive sequence.
    sim::HashArchive raw({nullptr, 0, true});
    sim::StateIO::world(raw, world, context);
    sim::StateHasher fnv;
    const auto flat_bytes = flat(world, context);
    fnv.bytes(flat_bytes);
    CHECK(raw.finish() == fnv.value());
    sim::TraceArchive trace;
    sim::StateIO::world(trace, world, context);
    CHECK(trace.bytes_written() == flat_bytes);
}

TEST_CASE("extensions tree: the figures child names the feature") {
    const sim::World world;
    sim::HashTree tree;
    static_cast<void>(hash(world, present(), &tree));
    const auto& children = tree.root.children[6].children;
    REQUIRE(std::any_of(children.begin(), children.end(),
                        [](const auto& child) { return child.name == SyntheticExtension::name; }));
}

TEST_CASE("extensions refusals: every malformed list leaves native and flat targets unchanged") {
    const sim::World world;
    const auto good = save(world, present());
    struct Row {
        const char* name;
        std::vector<Entry> entries;
        std::string message;
        std::uint16_t tag;
    };
    Entry smaller;
    smaller.tag = 0xf000;
    Entry short_payload;
    short_payload.length = 5;
    short_payload.payload.pop_back();
    Entry long_payload;
    long_payload.length = 7;
    long_payload.payload.push_back(0);
    Entry zero;
    zero.payload.assign(6, 0);
    Entry invalid;
    invalid.payload = {1, 0, 0x41, 0x42, 0x0f, 0}; // 1000001
    Entry oversized;
    oversized.length = 100000;
    Entry unknown;
    unknown.tag = 0xf002;
    const std::vector<Row> rows{
        {"out of order", {Entry{}, smaller}, "out of order", smaller.tag},
        {"duplicate", {Entry{}, Entry{}}, "out of order", SyntheticExtension::tag},
        {"one short", {short_payload}, "payload:", SyntheticExtension::tag},
        {"one long", {long_payload}, "unconsumed bytes", SyntheticExtension::tag},
        {"default", {zero}, "decodes to default", SyntheticExtension::tag},
        {"validation", {invalid}, "large exceeds 1000000", SyntheticExtension::tag},
        {"length bound",
         {oversized},
         "length exceeds the remaining input",
         SyntheticExtension::tag},
        {"unknown", {unknown}, "unknown extension tag", unknown.tag}};
    for (const auto& row : rows) {
        INFO(row.name);
        const auto bad = altered(good, row.entries);
        TestContext context{{8, 15}};
        const auto before = context;
        const auto result = load(bad, context);
        REQUIRE_FALSE(result.ok());
        CHECK(result.error().find(row.message) != std::string::npos);
        CHECK(result.error().find("section figures") != std::string::npos);
        CHECK(result.error().find(std::to_string(row.tag)) != std::string::npos);
        CHECK(context == before);
        sim::World target(7);
        target.advance(20);
        const auto saved = target.save();
        const auto raw = flatten(bad);
        sim::ReadArchive reader(raw);
        sim::StateIO::world(reader, target, context);
        REQUIRE(reader.failed());
        CHECK(reader.error().find(row.message) != std::string::npos);
        CHECK(context == before);
        CHECK(target.save() == saved);
    }
    // A failure after the extension has parsed must not commit its context either.
    auto trailing = good;
    trailing.insert(trailing.end() - 8, 0);
    island_test::reseal(trailing);
    TestContext context{{9, 17}};
    const auto before = context;
    REQUIRE_FALSE(load(trailing, context).ok());
    CHECK(context == before);
}

TEST_CASE("extensions production: a synthetic native is refused as an unknown figures tag") {
    const sim::World world;
    const auto result = sim::World::load(save(world, present()), sim::TypeRegistry::empty());
    REQUIRE_FALSE(result.ok());
    CHECK(result.error().find("section figures: unknown extension tag 61441") != std::string::npos);
}

TEST_CASE("extensions schema: production lists are sorted unique and exclude the test range") {
    static_assert(sim::valid_extension_list<false, TagOnly<1>, TagOnly<2>>());
    static_assert(!sim::valid_extension_list<false, TagOnly<2>, TagOnly<1>>());
    static_assert(!sim::valid_extension_list<false, TagOnly<0>>());
    static_assert(!sim::valid_extension_list<false, TagOnly<0xf000>>());
    static_assert(sim::valid_extension_list<true, SyntheticExtension>());
    static_assert(!sim::valid_extension_list<false, SyntheticExtension>());
    static_assert(!sim::valid_extension_list<true, SyntheticExtension, SyntheticExtension>());
    using Section = sim::StateSection;
    constexpr std::array<sim::ExtensionSchemaEntry, 22> expected{{
        {Section::Header, 1, "fisher_rules"},
        {Section::Header, 2, "road_rules"},
        {Section::Header, 3, "ai_rules"},
        {Section::Header, 4, "storage_rules"},
        {Section::Header, 5, "road_access_rules"},
        {Section::Header, 6, "golondrina"},
        {Section::Header, 7, "wildlife_rules"},
        {Section::Header, 8, "gameplay_rules"},
        {Section::Header, 9, "mission"},
        {Section::Players, 1, "ai_state"},
        {Section::Players, 2, "ai_profiles"},
        {Section::Players, 3, "freight_receipts"},
        {Section::Islands, 1, "city_taxes"},
        {Section::Islands, 2, "hunting"},
        {Section::Islands, 3, "hunt_orders"},
        {Section::Islands, 4, "whaling"},
        {Section::Islands, 5, "siege_arsenal"},
        {Section::Islands, 6, "wildlife"},
        {Section::Islands, 7, "fires"},
        {Section::Islands, 8, "research_queue"},
        {Section::Figures, 1, "figure_names"},
        {Section::Script, 1, "scenario_script"},
    }};
    static_assert(sim::kKnownExtensions == expected);
    // TestContext replaces only the figure extension with its reserved synthetic tag.
    constexpr auto schema = sim::extension_schema<TestContext>();
    static_assert(schema.size() == expected.size());
    static_assert(std::equal(schema.begin(), schema.begin() + 20, expected.begin()));
    static_assert(schema[20] == sim::ExtensionSchemaEntry{Section::Figures, 0xf001,
                                                          "synthetic_extension"});
    static_assert(schema[21] == expected[21]);
    CHECK(sim::kStateHashVersion == 139);
    // Header and islands are base 2 since ISLAND-CROPS-1 1b (world_state_test lists all ten).
    for (const auto& section : sim::kSectionVersions)
        CHECK(section.version ==
              ((section.name == "header" || section.name == "islands") ? 2U : 1U));
    CHECK(sim::kKnownExtensions[0].name == "fisher_rules");
}

TEST_CASE("storage_rules extension: legacy saves are opt-out, enabled and invalid byte roundtrip") {
    const auto spec = sim::synthetic::empty_scenario();
    const auto types = sim::TypeRegistry::empty();
    auto old = sim::World::create(spec, types);
    REQUIRE(old.ok());
    sim::ExtensionContext rules;
    rules.storage_rules.enabled = 1;
    auto fresh = sim::World::create(spec, types, {}, {}, {}, sim::serial_executor(), rules);
    REQUIRE(fresh.ok());
    const auto a = old.value().save(), b = fresh.value().save();
    CHECK(b.size() == a.size() + 7);
    CHECK(old.value().state_hash() != fresh.value().state_hash());
    auto legacy = sim::World::load(a, types);
    REQUIRE(legacy.ok());
    CHECK(legacy.value().extension_rules().storage_rules.enabled == 0);
    CHECK(legacy.value().save() == a);
    auto restored = sim::World::load(b, types);
    REQUIRE(restored.ok());
    CHECK(restored.value().extension_rules().storage_rules.enabled == 1);
    CHECK(restored.value().save() == b);
    auto bad = b;
    bad[ranges(b)[0].end - 1] = 2;
    island_test::reseal(bad);
    const auto refused = sim::World::load(bad, types);
    REQUIRE_FALSE(refused);
    CHECK(refused.error().find("enabled must be 0 or 1") != std::string::npos);
}

TEST_CASE("hunting: independent delivery windows, shared depletion and strict state validation") {
    sim::HuntingState book;
    sim::CityStock stock;
    stock.stock.resize(27);
    stock.capacity = 256;
    const sim::BuildingId a{1}, b{2};
    using S = sim::HuntStatus;
    book.apply({b, S::Blocked}, 100u, stock);
    book.apply({a, S::Searching}, 100u, stock);
    CHECK(book.validate().empty());
    CHECK(book.lodges.front().lodge == a);
    book.apply({a, S::Returning, 42u, 15000u}, 1000u, stock);
    CHECK_FALSE(book.available(sim::IslandId{0}, 42u, 15999u));
    CHECK(book.available(sim::IslandId{0}, 42u, 16000u));
    CHECK(book.available(sim::IslandId{1}, 42u, 1000u));
    CHECK(stock.stock[26] == 0u);
    const sim::HuntAction delivered{a, S::Waiting, sim::kNoSlot, 0u, true};
    for (std::uint64_t t = 2500; t <= 25000; t += 7500) {
        book.apply(delivered, t, stock);
    }
    CHECK(book.validate().empty());
    CHECK(book.report(a, 25000u).food_pct == 100u);
    CHECK(book.report(a, 32500u).food_pct == 75u);
    CHECK(book.report(a, 55000u).hides_pct == 0u);
    CHECK(book.report(b, 25000u).hides_pct == 0u);
    CHECK(stock.stock[18] == 152u);
    auto invalid = book;
    invalid.lodges.push_back(book.lodges.front());
    CHECK_FALSE(invalid.validate().empty());
    invalid = book;
    invalid.patches.push_back(book.patches.front());
    CHECK_FALSE(invalid.validate().empty());
    invalid = book;
    ++invalid.lodges.front().deliveries.front().food_88;
    CHECK_FALSE(invalid.validate().empty());
}

TEST_CASE("hunting orders preserve mixed history, respect storage and skip inactive outputs") {
    sim::ExtensionContext ext;
    auto& h = ext.hunting;
    sim::CityStock stock;
    stock.stock.resize(27);
    stock.capacity = 1024;
    const sim::BuildingId lodge{1};
    const sim::HuntAction trip{lodge, sim::HuntStatus::Waiting, sim::kNoSlot, 0u, true};
    h.apply(trip, 100u, stock);
    CHECK(h.orders.empty());
    h.set_products(lodge, {false, true});
    h.apply(trip, 7600u, stock);
    // Authentic fixed 50:50 split: 38 Food + 38 Hides when both on; 38 Hides only when Food paused.
    CHECK(stock.stock[26] == 38u);
    CHECK(stock.stock[18] == 76u);
    CHECK(h.report(lodge, 7600u).food_pct == 25u);
    CHECK(h.report(lodge, 7600u).hides_pct == 50u);
    h.set_products(lodge, {true, false});
    h.apply(trip, 15100u, stock);
    CHECK(stock.stock[26] == 76u);
    CHECK(stock.stock[18] == 76u);
    CHECK(h.report(lodge, 15100u).food_pct == 50u);
    CHECK(h.report(lodge, 15100u).hides_pct == 50u);
    h.set_products(lodge, {false, false});
    h.apply(trip, 22600u, stock);
    CHECK(stock.stock[26] == 76u);
    CHECK(stock.stock[18] == 76u);
    CHECK(h.validate().empty());
    h.set_products(lodge, {false, true});
    stock.stock[18] = stock.capacity - 19u;
    h.apply(trip, 30100u, stock);
    CHECK(stock.stock[26] == 76u);
    CHECK(stock.stock[18] == stock.capacity);
    CHECK(h.report(lodge, 30100u).hides_pct == 37u);
    CHECK(sim::validate_extension_context(ext).empty());
    auto bad = ext;
    bad.hunting.orders.front().delivered.front() = {true, false};
    CHECK_FALSE(sim::validate_extension_context(bad).empty());
    bad = ext;
    bad.hunting.lodges.front().deliveries.front().hides_88 = 39u;
    CHECK_FALSE(bad.hunting.validate().empty());
    bad = ext;
    bad.hunting.orders.push_back(h.orders.front());
    CHECK_FALSE(bad.hunting.validate().empty());
    h.set_products(lodge, {});
    stock.stock[18] = 0u;
    for (auto tick = 37600u; tick <= 60100u; tick += 7500u)
        h.apply(trip, tick, stock);
    CHECK(h.orders.empty());
    CHECK(h.report(lodge, 60100u).food_pct == 100u);
    CHECK(h.report(lodge, 60100u).hides_pct == 100u);
    CHECK(h.validate().empty());
}

TEST_CASE("fisher extension: default bytes and header-only flag roundtrip") {
    const auto spec = sim::synthetic::empty_scenario();
    auto off = sim::World::create(spec, sim::TypeRegistry::empty());
    REQUIRE_MESSAGE(off, off.error());
    sim::ExtensionContext rules;
    rules.fisher_rules.enabled = 1;
    auto on = sim::World::create(spec, sim::TypeRegistry::empty(), {}, {}, {},
                                 sim::serial_executor(), rules);
    REQUIRE_MESSAGE(on, on.error());
    CHECK_FALSE(off.value().fisher_enabled());
    CHECK(on.value().fisher_enabled());
    CHECK(off.value().rules().digest() == on.value().rules().digest());
    const auto a = off.value().save(), b = on.value().save();
    CHECK(b.size() == a.size() + 7);
    const auto ar = ranges(a), br = ranges(b);
    for (std::size_t i = 1; i < ar.size(); ++i)
        CHECK(std::vector<std::uint8_t>(a.begin() + static_cast<std::ptrdiff_t>(ar[i].begin),
                                        a.begin() + static_cast<std::ptrdiff_t>(ar[i].end)) ==
              std::vector<std::uint8_t>(b.begin() + static_cast<std::ptrdiff_t>(br[i].begin),
                                        b.begin() + static_cast<std::ptrdiff_t>(br[i].end)));
    sim::HashTree ah, bh;
    static_cast<void>(off.value().state_hash(ah, 1));
    static_cast<void>(on.value().state_hash(bh, 1));
    REQUIRE(ah.root.children.size() == bh.root.children.size());
    CHECK(ah.root.children[0].hash != bh.root.children[0].hash);
    for (std::size_t i = 1; i < ah.root.children.size(); ++i)
        CHECK(ah.root.children[i].hash == bh.root.children[i].hash);
    auto loaded = sim::World::load(b, sim::TypeRegistry::empty());
    REQUIRE_MESSAGE(loaded, loaded.error());
    CHECK(loaded.value().fisher_enabled());
    CHECK(loaded.value().save() == b);
    CHECK(loaded.value().state_hash() == on.value().state_hash());
    auto bad = b;
    bad[br[0].end - 1] = 2;
    island_test::reseal(bad);
    const auto refused = sim::World::load(bad, sim::TypeRegistry::empty());
    REQUIRE_FALSE(refused);
    CHECK(refused.error().find("enabled must be 0 or 1") != std::string::npos);
    rules.fisher_rules.enabled = 2;
    CHECK_FALSE(sim::World::create(spec, sim::TypeRegistry::empty(), {}, {}, {},
                                   sim::serial_executor(), rules));
}

TEST_CASE("road_rules extension: default bytes, header-only roundtrip, tag 1+2 coexist, refusals") {
    const auto spec = sim::synthetic::empty_scenario();
    auto off = sim::World::create(spec, sim::TypeRegistry::empty());
    REQUIRE_MESSAGE(off, off.error());

    sim::ExtensionContext road_only;
    road_only.road_rules.enabled = 1;
    auto on = sim::World::create(spec, sim::TypeRegistry::empty(), {}, {}, {},
                                 sim::serial_executor(), road_only);
    REQUIRE_MESSAGE(on, on.error());
    CHECK_FALSE(off.value().road_drag_enabled());
    CHECK(on.value().road_drag_enabled());
    CHECK(off.value().rules().digest() == on.value().rules().digest());

    // Header tag 2 writes 2B tag + 4B length + 10B payload (u8 + u32 + 5 * u8) = 16 bytes.
    const auto a = off.value().save(), b = on.value().save();
    CHECK(b.size() == a.size() + 16);
    const auto ar = ranges(a), br = ranges(b);
    for (std::size_t i = 1; i < ar.size(); ++i) {
        CHECK(std::vector<std::uint8_t>(a.begin() + static_cast<std::ptrdiff_t>(ar[i].begin),
                                        a.begin() + static_cast<std::ptrdiff_t>(ar[i].end)) ==
              std::vector<std::uint8_t>(b.begin() + static_cast<std::ptrdiff_t>(br[i].begin),
                                        b.begin() + static_cast<std::ptrdiff_t>(br[i].end)));
    }

    sim::HashTree ah, bh;
    static_cast<void>(off.value().state_hash(ah, 1));
    static_cast<void>(on.value().state_hash(bh, 1));
    REQUIRE(ah.root.children.size() == bh.root.children.size());
    CHECK(ah.root.children[0].hash != bh.root.children[0].hash);
    for (std::size_t i = 1; i < ah.root.children.size(); ++i) {
        CHECK(ah.root.children[i].hash == bh.root.children[i].hash);
    }

    auto loaded = sim::World::load(b, sim::TypeRegistry::empty());
    REQUIRE_MESSAGE(loaded, loaded.error());
    CHECK(loaded.value().road_drag_enabled());
    CHECK(loaded.value().road_rules() == road_only.road_rules);
    CHECK(loaded.value().save() == b);
    CHECK(loaded.value().state_hash() == on.value().state_hash());

    // Tag 1 (fisher_rules) + Tag 2 (road_rules) coexisting in ascending order.
    sim::ExtensionContext both;
    both.fisher_rules.enabled = 1;
    both.road_rules.enabled = 1;
    both.road_rules.drag_cap = 25;
    auto w_both = sim::World::create(spec, sim::TypeRegistry::empty(), {}, {}, {},
                                     sim::serial_executor(), both);
    REQUIRE_MESSAGE(w_both, w_both.error());
    const auto both_bytes = w_both.value().save();
    auto loaded_both = sim::World::load(both_bytes, sim::TypeRegistry::empty());
    REQUIRE_MESSAGE(loaded_both, loaded_both.error());
    CHECK(loaded_both.value().fisher_enabled());
    CHECK(loaded_both.value().road_drag_enabled());
    CHECK(loaded_both.value().road_rules().drag_cap == 25);
    CHECK(loaded_both.value().save() == both_bytes);

    // Corrupt tag-2 native bytes (invalid boolean at last byte of header) refused by World::load.
    auto bad = b;
    bad[br[0].end - 1] = 2;
    island_test::reseal(bad);
    const auto refused_load = sim::World::load(bad, sim::TypeRegistry::empty());
    REQUIRE_FALSE(refused_load);
    CHECK(refused_load.error().find("road_rules") != std::string::npos);

    // Invalid disabled-with-nondefault payload refused by World::create.
    sim::ExtensionContext non_canonical;
    non_canonical.road_rules.enabled = 0;
    non_canonical.road_rules.drag_cap = 10;
    const auto refused_create = sim::World::create(spec, sim::TypeRegistry::empty(), {}, {}, {},
                                                   sim::serial_executor(), non_canonical);
    REQUIRE_FALSE(refused_create);
    CHECK(refused_create.error().find("disabled road_rules") != std::string::npos);
}

TEST_CASE("ai_rules extension: original mode writes nothing, improved roundtrips, refusals") {
    const auto spec = sim::synthetic::empty_scenario();
    auto original = sim::World::create(spec, sim::TypeRegistry::empty());
    REQUIRE_MESSAGE(original, original.error());
    sim::ExtensionContext improved_rules;
    improved_rules.ai_rules.mode = 1;
    auto improved = sim::World::create(spec, sim::TypeRegistry::empty(), {}, {}, {},
                                       sim::serial_executor(), improved_rules);
    REQUIRE_MESSAGE(improved, improved.error());
    CHECK_FALSE(original.value().ai_improved());
    CHECK(improved.value().ai_improved());

    // Mode 0 is the default: no entry, so a world made before the tag existed keeps its bytes.
    sim::ExtensionContext explicit_original;
    explicit_original.ai_rules.mode = 0;
    auto original2 = sim::World::create(spec, sim::TypeRegistry::empty(), {}, {}, {},
                                        sim::serial_executor(), explicit_original);
    REQUIRE_MESSAGE(original2, original2.error());
    CHECK(original2.value().save() == original.value().save());
    CHECK(original2.value().state_hash() == original.value().state_hash());

    // Header tag 3 writes 2B tag + 4B length + 2B payload (mode, subsidy); only header moves.
    const auto a = original.value().save(), b = improved.value().save();
    CHECK(b.size() == a.size() + 8);
    const auto ar = ranges(a), br = ranges(b);
    for (std::size_t i = 1; i < ar.size(); ++i)
        CHECK(std::vector<std::uint8_t>(a.begin() + static_cast<std::ptrdiff_t>(ar[i].begin),
                                        a.begin() + static_cast<std::ptrdiff_t>(ar[i].end)) ==
              std::vector<std::uint8_t>(b.begin() + static_cast<std::ptrdiff_t>(br[i].begin),
                                        b.begin() + static_cast<std::ptrdiff_t>(br[i].end)));
    CHECK(original.value().state_hash() != improved.value().state_hash());

    auto loaded = sim::World::load(b, sim::TypeRegistry::empty());
    REQUIRE_MESSAGE(loaded, loaded.error());
    CHECK(loaded.value().ai_improved());
    CHECK(loaded.value().ai_subsidy());
    CHECK(loaded.value().save() == b);
    CHECK(loaded.value().state_hash() == improved.value().state_hash());

    // Improved mode with subsidy off roundtrips cleanly and hashes differently.
    sim::ExtensionContext no_sub;
    no_sub.ai_rules.mode = 1;
    no_sub.ai_rules.subsidy = 0;
    auto w_nosub = sim::World::create(spec, sim::TypeRegistry::empty(), {}, {}, {},
                                      sim::serial_executor(), no_sub);
    REQUIRE_MESSAGE(w_nosub, w_nosub.error());
    CHECK(w_nosub.value().ai_improved());
    CHECK_FALSE(w_nosub.value().ai_subsidy());
    CHECK(w_nosub.value().state_hash() != improved.value().state_hash());
    const auto nosub_bytes = w_nosub.value().save();
    auto loaded_nosub = sim::World::load(nosub_bytes, sim::TypeRegistry::empty());
    REQUIRE_MESSAGE(loaded_nosub, loaded_nosub.error());
    CHECK(loaded_nosub.value().ai_improved());
    CHECK_FALSE(loaded_nosub.value().ai_subsidy());
    CHECK(loaded_nosub.value().save() == nosub_bytes);

    // All three header tags together, in ascending order.
    sim::ExtensionContext all;
    all.fisher_rules.enabled = 1;
    all.road_rules.enabled = 1;
    all.ai_rules.mode = 1;
    auto w_all = sim::World::create(spec, sim::TypeRegistry::empty(), {}, {}, {},
                                    sim::serial_executor(), all);
    REQUIRE_MESSAGE(w_all, w_all.error());
    const auto all_bytes = w_all.value().save();
    auto loaded_all = sim::World::load(all_bytes, sim::TypeRegistry::empty());
    REQUIRE_MESSAGE(loaded_all, loaded_all.error());
    CHECK(loaded_all.value().fisher_enabled());
    CHECK(loaded_all.value().road_drag_enabled());
    CHECK(loaded_all.value().ai_improved());
    CHECK(loaded_all.value().save() == all_bytes);

    // Unknown mode, unknown subsidy, or non-default original ai_rules are refused on load & create.
    auto bad = b;
    bad[br[0].end - 2] = 2;
    island_test::reseal(bad);
    const auto refused = sim::World::load(bad, sim::TypeRegistry::empty());
    REQUIRE_FALSE(refused);
    CHECK(refused.error().find("mode must be 0 (original) or 1 (improved)") != std::string::npos);
    improved_rules.ai_rules.mode = 2;
    CHECK_FALSE(sim::World::create(spec, sim::TypeRegistry::empty(), {}, {}, {},
                                   sim::serial_executor(), improved_rules));
    sim::ExtensionContext bad_sub;
    bad_sub.ai_rules.mode = 1;
    bad_sub.ai_rules.subsidy = 2;
    CHECK_FALSE(sim::World::create(spec, sim::TypeRegistry::empty(), {}, {}, {},
                                   sim::serial_executor(), bad_sub));
    sim::ExtensionContext bad_orig;
    bad_orig.ai_rules.mode = 0;
    bad_orig.ai_rules.subsidy = 0;
    CHECK_FALSE(sim::World::create(spec, sim::TypeRegistry::empty(), {}, {}, {},
                                   sim::serial_executor(), bad_orig));
}

TEST_CASE("wildlife_rules extension: Faithful default emits 0 bytes, stages 0..3 roundtrip, >3 rejected") {
    const auto spec = sim::synthetic::empty_scenario();
    const auto types = sim::TypeRegistry::empty();
    auto base = sim::World::create(spec, types);
    REQUIRE(base.ok());
    CHECK(base.value().wildlife_density() == sim::kWildlifeDensityFaithful);

    sim::ExtensionContext faithful_ext;
    faithful_ext.wildlife_rules.density = sim::kWildlifeDensityFaithful;
    auto faithful = sim::World::create(spec, types, {}, {}, {}, sim::serial_executor(), faithful_ext);
    REQUIRE(faithful.ok());
    const auto base_bytes = base.value().save();
    CHECK(faithful.value().save() == base_bytes);
    CHECK(faithful.value().state_hash() == base.value().state_hash());

    for (std::uint8_t stage : {sim::kWildlifeDensityLess, sim::kWildlifeDensityMore,
                               sim::kWildlifeDensityLush}) {
        sim::ExtensionContext ext;
        ext.wildlife_rules.density = stage;
        auto w = sim::World::create(spec, types, {}, {}, {}, sim::serial_executor(), ext);
        REQUIRE(w.ok());
        CHECK(w.value().wildlife_density() == stage);
        const auto bytes = w.value().save();
        CHECK(bytes.size() == base_bytes.size() + 7u);
        CHECK(w.value().state_hash() != base.value().state_hash());
        auto loaded = sim::World::load(bytes, types);
        REQUIRE(loaded.ok());
        CHECK(loaded.value().wildlife_density() == stage);
        CHECK(loaded.value().save() == bytes);
        CHECK(loaded.value().state_hash() == w.value().state_hash());
    }

    sim::ExtensionContext bad_ext;
    bad_ext.wildlife_rules.density = 4u;
    CHECK_FALSE(sim::World::create(spec, types, {}, {}, {}, sim::serial_executor(), bad_ext).ok());
}

TEST_CASE("gameplay_rules extension: the defaults emit 0 bytes, choices roundtrip, bad values rejected") {
    const auto spec = sim::synthetic::empty_scenario();
    const auto types = sim::TypeRegistry::empty();
    const auto base = sim::World::create(spec, types);
    REQUIRE(base.ok());
    CHECK(base.value().gameplay_rules() == sim::GameplayRules{sim::kFiresNormal, 1u, 0u});

    sim::ExtensionContext ext;
    ext.gameplay_rules = {sim::kFiresOff, 0u, 75u};
    const auto w = sim::World::create(spec, types, {}, {}, {}, sim::serial_executor(), ext);
    REQUIRE(w.ok());
    const auto bytes = w.value().save();
    CHECK(bytes.size() == base.value().save().size() + 9u);
    CHECK(w.value().state_hash() != base.value().state_hash());
    const auto loaded = sim::World::load(bytes, types);
    REQUIRE(loaded.ok());
    CHECK(loaded.value().gameplay_rules() == ext.gameplay_rules);
    CHECK(loaded.value().state_hash() == w.value().state_hash());

    for (const sim::GameplayRules bad :
         {sim::GameplayRules{4u, 1u, 0u}, sim::GameplayRules{2u, 2u, 0u},
          sim::GameplayRules{2u, 1u, 101u}}) {
        sim::ExtensionContext bad_ext;
        bad_ext.gameplay_rules = bad;
        CHECK_FALSE(
            sim::World::create(spec, types, {}, {}, {}, sim::serial_executor(), bad_ext).ok());
    }
}
