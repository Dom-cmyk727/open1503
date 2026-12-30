// UI-HARVEST-ICON-1 stage B: the status icons over buildings (status_icons.hpp,
// §11). Every expected value is derived by hand from the RE note, not copied from a run:
// - the icon is the lowest of {Zzz, bit 1, bit 2, bit 3}, Zzz only when
//   every line is off, nothing when the owner's Volk is not 1
//   ;
// - a repeat above 65 535 never falls due (ISS-150), through the sim's own
//   StatusTracker::report;
// - frame = (ms / 40) mod 16 (OQ-722 default);
// - the game-file case compares the layer's decoded frames with tools/figuren.py's (an
//   independent decoder): size, anchor, opaque count and the sum of R + G + B over opaque pixels.
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <doctest/doctest.h>

#include <anno/app/status_icons.hpp>
#include <anno/app/ui_mock.hpp>
#include <anno/sim/building.hpp>
#include <anno/sim/production.hpp>
#include <anno/sim/scenario.hpp>
#include <anno/sim/synthetic.hpp>
#include <anno/sim/world.hpp>
#include <anno/test/game_dir.hpp>

namespace app = anno::app;
namespace sim = anno::sim;
namespace syn = anno::sim::synthetic;
namespace render = anno::render;

namespace {

sim::StatusTracker with_icons(std::uint8_t icons) {
    sim::StatusTracker s;
    s.icons = icons;
    return s;
}

sim::Workshop workshop(bool on, std::uint8_t icons) {
    sim::Workshop w;
    w.switched_on = on;
    w.status = with_icons(icons);
    return w;
}

sim::ScenarioSpec::BuildingSpec place(sim::TypeId type, std::int32_t x, std::int32_t y,
                                      sim::Payload payload) {
    sim::ScenarioSpec::BuildingSpec b;
    b.type = type;
    b.x = x;
    b.y = y;
    b.payload = std::move(payload);
    return b;
}

/// A 1 x 1 frame of colour `tag` with anchor (0, 0): which frame a unit carries is visible in it.
render::UnitSprite tagged(std::uint8_t tag) {
    render::UnitSprite s;
    for (std::size_t g = 0; g < render::kGroups; ++g) {
        auto image = std::make_shared<anno::assets::Rgba>();
        image->width = 1;
        image->height = 1;
        image->pixels = {tag, static_cast<std::uint8_t>(g), 0, 255};
        anno::formats::figuren::Frame f;
        f.width = 1;
        f.height = 1;
        f.anchor_x = 0;
        f.anchor_y = static_cast<std::int16_t>(10 + g);
        s.frames.emplace_back(render::UnitFrame{f, image, render::UnitFrameId{}});
    }
    return s;
}

} // namespace

TEST_CASE("status icons: the icon of a payload, lowest bit first, Zzz first") {
    CHECK_FALSE(app::status_icon_of(sim::Payload{workshop(true, 0)}, true).has_value());
    CHECK(app::status_icon_of(sim::Payload{workshop(false, 0)}, true) == app::StatusIcon::Off);
    CHECK(app::status_icon_of(sim::Payload{workshop(true, 0x02)}, true) ==
          app::StatusIcon::MissingInput);
    CHECK(app::status_icon_of(sim::Payload{workshop(true, 0x04)}, true) ==
          app::StatusIcon::StorageFull);
    // A set bit 1 hides a later bit 2.
    CHECK(app::status_icon_of(sim::Payload{workshop(true, 0x06)}, true) ==
          app::StatusIcon::MissingInput);
    // Zzz wins over a still-set bit 1; switched on again, bit 1 shows at once.
    CHECK(app::status_icon_of(sim::Payload{workshop(false, 0x02)}, true) == app::StatusIcon::Off);
    // Bit 3 (code 3, never set by the sim yet) maps to the road icon; bit 0 alone is not read.
    CHECK(app::status_icon_of(sim::Payload{workshop(true, 0x08)}, true) == app::StatusIcon::NoRoad);
    CHECK_FALSE(app::status_icon_of(sim::Payload{workshop(true, 0x01)}, true).has_value());
    // The owner gate: no icon at all, not even Zzz.
    CHECK_FALSE(app::status_icon_of(sim::Payload{workshop(false, 0x02)}, false).has_value());
    // Classes without icons.
    CHECK_FALSE(app::status_icon_of(sim::Payload{sim::Inert{}}, true).has_value());
    sim::Inert inert;
    inert.status = with_icons(0x02);
    CHECK_FALSE(app::status_icon_of(sim::Payload{inert}, true).has_value());
    CHECK_FALSE(app::status_icon_of(sim::Payload{sim::Market{}}, true).has_value());
}

TEST_CASE("status icons: a two-line building shows Zzz only when every line is off") {
    sim::WeaponsWorkshop w;
    w.line_on = {true, false};
    CHECK_FALSE(app::status_icon_of(sim::Payload{w}, true).has_value());
    w.line_on = {false, false};
    CHECK(app::status_icon_of(sim::Payload{w}, true) == app::StatusIcon::Off);
    sim::SmallFarm s;
    s.line_on = {false, true};
    s.status = with_icons(0x04);
    CHECK(app::status_icon_of(sim::Payload{s}, true) == app::StatusIcon::StorageFull);
    s.line_on = {false, false};
    CHECK(app::status_icon_of(sim::Payload{s}, true) == app::StatusIcon::Off);
    sim::Farm f;
    f.switched_on = false;
    CHECK(app::status_icon_of(sim::Payload{f}, true) == app::StatusIcon::Off);
    sim::Mine m;
    m.status = with_icons(0x02);
    CHECK(app::status_icon_of(sim::Payload{m}, true) == app::StatusIcon::MissingInput);
}

TEST_CASE("status icons: the 16-bit due test, through the sim's own StatusTracker") {
    // A farm missing input (60 000) gets icon 1; a small farm (75 000) never does (ISS-150).
    sim::StatusTracker farm, small;
    bool farm_due = false, small_due = false;
    for (std::uint32_t t = 500; t <= 200000; t += 500) {
        farm_due = farm.report(sim::Status::MissingInput, t, sim::kRepeatFarmMissing) || farm_due;
        small_due =
            small.report(sim::Status::MissingInput, t, sim::kRepeatSmallFarmMissing) || small_due;
    }
    CHECK(farm_due);
    CHECK_FALSE(small_due);
    sim::Farm f;
    f.status = farm;
    sim::SmallFarm s;
    s.line_on = {true, true};
    s.status = small;
    CHECK(app::status_icon_of(sim::Payload{f}, true) == app::StatusIcon::MissingInput);
    CHECK(small.code == sim::Status::MissingInput);                      // the code is set ...
    CHECK_FALSE(app::status_icon_of(sim::Payload{s}, true).has_value()); // ... the icon is not
}

TEST_CASE("status icons: collected for the viewer's own buildings only") {
    auto types = syn::make_synthetic_types();
    REQUIRE(types.ok());
    const syn::SyntheticTypes& t = types.value();
    const sim::TypeRegistry& reg = *t.registry;
    sim::Workshop off = sim::make_workshop(reg.find(t.weaver)->prod);
    off.switched_on = false;
    sim::Farm missing;
    missing.status = with_icons(0x02);
    sim::Farm quiet;
    sim::ScenarioSpec spec = syn::basic_scenario();
    spec.islands[0].cities[0].buildings = {
        place(t.weaver, 110, 110, sim::Payload{off}),
        place(t.farm, 114, 110, sim::Payload{missing}),
        place(t.farm, 118, 110, sim::Payload{quiet}),
    };
    {
        auto world = sim::World::create(spec, t.registry);
        REQUIRE_MESSAGE(world.ok(), (world.ok() ? std::string() : world.error()));
        const auto icons = app::collect_status_icons(world.value(), sim::PlayerId{0});
        REQUIRE(icons.size() == 2);
        CHECK(icons[0].icon == app::StatusIcon::Off);
        CHECK(icons[0].x == 110);
        CHECK(icons[0].y == 110);
        CHECK(icons[1].icon == app::StatusIcon::MissingInput);
        CHECK(icons[1].x == 114);
        const sim::BuildingType* farm_type = reg.find(t.farm);
        REQUIRE(farm_type != nullptr);
        const auto [fw, fh] = sim::footprint(*farm_type, 0);
        CHECK(icons[1].w == fw);
        CHECK(icons[1].h == fh);
        // Another player sees none of them (OQ-723 default).
        CHECK(app::collect_status_icons(world.value(), sim::PlayerId{1}).empty());
    }
    // The owner gate: a Volk other than 1 shows nothing.
    spec.players[0].volk = 2;
    auto world = sim::World::create(spec, t.registry);
    REQUIRE_MESSAGE(world.ok(), (world.ok() ? std::string() : world.error()));
    CHECK(app::collect_status_icons(world.value(), sim::PlayerId{0}).empty());
}

TEST_CASE("status icons: frame (ms / 40) mod 16 and the units of a layer") {
    CHECK(app::status_icon_frame(0, 16) == 0);
    CHECK(app::status_icon_frame(39, 16) == 0);
    CHECK(app::status_icon_frame(40, 16) == 1);
    CHECK(app::status_icon_frame(639, 16) == 15);
    CHECK(app::status_icon_frame(640, 16) == 0);
    CHECK(app::status_icon_frame(1000, 0) == 0);

    std::map<app::StatusIcon, std::vector<render::UnitSprite>> sets;
    for (const app::StatusIcon code : {app::StatusIcon::Off, app::StatusIcon::MissingInput}) {
        std::vector<render::UnitSprite> frames;
        for (std::uint8_t k = 0; k < 16; ++k) {
            frames.push_back(
                tagged(static_cast<std::uint8_t>(static_cast<unsigned>(code) * 16 + k)));
        }
        sets.emplace(code, std::move(frames));
    }
    const auto layer = app::StatusIconLayer::from_prepared(std::move(sets));
    app::PlacedStatusIcon a;
    a.x = 11.5F;
    a.y = 7.5F;
    a.icon = app::StatusIcon::MissingInput;
    a.raise = {30, 15, 7};
    app::PlacedStatusIcon b = a;
    b.icon = app::StatusIcon::StorageFull; // not in this layer: skipped
    const std::vector<app::PlacedStatusIcon> placed{a, b};
    const auto units = layer->units(placed, 13 * 40 + 5);
    REQUIRE(units.size() == 1);
    CHECK(units[0].x == doctest::Approx(11.5F));
    CHECK(units[0].y == doctest::Approx(7.5F));
    REQUIRE(units[0].frames.size() == render::kGroups);
    for (std::size_t g = 0; g < render::kGroups; ++g) {
        REQUIRE(units[0].frames[g]);
        CHECK(units[0].frames[g]->image->pixels[0] == 16 + 13); // MissingInput, frame 13
        CHECK(units[0].frames[g]->frame.anchor_y == static_cast<int>(10 + g) + a.raise[g]);
        CHECK(units[0].scale == 1.0F);
    }

    // Enlarged, an icon still stands on the building: only its own part of the anchor grows.
    const auto large = layer->units(placed, 13 * 40 + 5, 2.0F);
    REQUIRE(large.size() == 1);
    CHECK(large[0].scale == 2.0F);
    for (std::size_t g = 0; g < render::kGroups; ++g) {
        CHECK(large[0].frames[g]->frame.anchor_y == 2 * static_cast<int>(10 + g) + a.raise[g]);
    }
    CHECK(app::status_icon_scale(50, 64.0, 64.0, 75.0F) == doctest::Approx(1.5F));
    CHECK(app::status_icon_scale(50, 128.0, 64.0, 75.0F) == 1.0F); // large enough already
    CHECK(app::status_icon_scale(50, 16.0, 64.0, 75.0F) == 2.0F);  // far away
    CHECK(app::status_icon_scale(0, 64.0, 64.0, 75.0F) == 1.0F);
}

TEST_CASE("status icons: the layer's frames are the original's (game files)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    auto loaded = app::StatusIconLayer::load(*dir);
    REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error()));
    const auto& layer = *loaded.value();
    CHECK(layer.sets() == 4);
    CHECK(layer.height() == 52);
    struct Expect {
        app::StatusIcon icon;
        std::size_t frame;
        std::size_t group;
        int w, h, ax, ay;
        std::size_t opaque;
        std::uint64_t rgb_sum;
    };
    // tools/figuren.py (cache script ref.py of the packet): figure, frame k, zoom group.
    const Expect expect[] = {
        {app::StatusIcon::Off, 0, 0, 20, 51, 10, 51, 520, 193503},
        {app::StatusIcon::Off, 0, 2, 4, 13, 2, 13, 33, 12334},
        {app::StatusIcon::MissingInput, 13, 0, 48, 44, 24, 35, 1143, 363529},
        {app::StatusIcon::MissingInput, 13, 1, 24, 23, 12, 18, 295, 93673},
        {app::StatusIcon::MissingInput, 13, 2, 12, 11, 6, 9, 80, 25641},
        {app::StatusIcon::StorageFull, 5, 0, 42, 45, 21, 34, 1192, 458950},
        {app::StatusIcon::StorageFull, 5, 1, 22, 23, 11, 17, 311, 118531},
    };
    for (const Expect& e : expect) {
        CAPTURE(static_cast<int>(e.icon));
        CAPTURE(e.group);
        app::PlacedStatusIcon p;
        p.icon = e.icon;
        const std::vector<app::PlacedStatusIcon> one{p};
        const auto units = layer.units(one, e.frame * app::kStatusIconFrameMs);
        REQUIRE(units.size() == 1);
        REQUIRE(units[0].frames.size() > e.group);
        REQUIRE(units[0].frames[e.group]);
        const render::UnitFrame& f = *units[0].frames[e.group];
        CHECK(f.frame.width == e.w);
        CHECK(f.frame.height == e.h);
        CHECK(f.frame.anchor_x == e.ax);
        CHECK(f.frame.anchor_y == e.ay); // raise 0
        std::size_t opaque = 0;
        std::uint64_t sum = 0;
        const auto& px = f.image->pixels;
        for (std::size_t i = 0; i + 3 < px.size(); i += 4) {
            if (px[i + 3] != 0) {
                ++opaque;
                sum += std::uint64_t{px[i]} + px[i + 1] + px[i + 2];
            }
        }
        CHECK(opaque == e.opaque);
        CHECK(sum == e.rgb_sum);
    }
}

TEST_CASE("status icons: detect_missing_road rewrites only due StorageFull/workshop MissingInput") {
    auto types = syn::make_transport_types();
    REQUIRE(types.ok());
    const syn::SyntheticTypes& t = types.value();
    const sim::TypeRegistry& reg = *t.registry;
    const auto* wtype = reg.find(t.carrier_weaver);
    REQUIRE(wtype != nullptr);
    sim::Workshop fresh = sim::make_workshop(wtype->prod);
    fresh.switched_on = true;
    sim::Workshop full = sim::make_workshop(wtype->prod);
    full.switched_on = true;
    full.out = {!wtype->prod.capacity.empty() ? wtype->prod.capacity[0] : 4u * sim::kTon};
    full.blocked = true;
    full.status = with_icons(0x04); // due StorageFull with real full output buffer
    // Negative control: emptied output buffer with stale blocked/StorageFull bit must NOT emit NoRoad/StorageFull.
    sim::Workshop stale_empty = sim::make_workshop(wtype->prod);
    stale_empty.switched_on = true;
    stale_empty.out = {0u};
    stale_empty.blocked = true;
    stale_empty.status = with_icons(0x04);
    stale_empty.status.code = sim::Status::StorageFull;
    sim::Workshop paused = sim::make_workshop(wtype->prod);
    paused.switched_on = false;
    sim::Farm farm_missing;
    farm_missing.switched_on = true;
    farm_missing.status = with_icons(0x02); // due MissingInput (farm crop: never NoRoad)

    sim::ScenarioSpec spec = syn::basic_scenario();
    // Market at (102, 102); fresh weaver at (108, 102); full weaver at (108, 108);
    // paused weaver at (114, 102); farm missing input at (114, 108); stale emptied weaver at (102, 114).
    spec.islands[0].cities[0].buildings = {
        place(t.market, 102, 102, sim::Payload{sim::Market{}}),
        place(t.carrier_weaver, 108, 102, sim::Payload{fresh}),
        place(t.carrier_weaver, 108, 108, sim::Payload{full}),
        place(t.carrier_weaver, 114, 102, sim::Payload{paused}),
        place(t.farm, 114, 108, sim::Payload{farm_missing}),
        place(t.carrier_weaver, 102, 114, sim::Payload{stale_empty}),
    };
    auto world = sim::World::create(spec, t.registry);
    REQUIRE_MESSAGE(world.ok(), (world.ok() ? std::string() : world.error()));

    // Default detect_missing_road=false (raw status->icons bitfield): fresh has no icon, full and
    // stale_empty have raw StorageFull bit, paused has Off, farm has MissingInput -> 4 raw icons.
    const auto legacy = app::collect_status_icons(world.value(), sim::PlayerId{0});
    REQUIRE(legacy.size() == 4);

    // With detect_missing_road=true (authentic AnnoWelt.dll §11.2):
    // - freshly placed disconnected weaver NEVER gets NoRoad;
    // - disconnected weaver with real full output + due StorageFull IS rewritten to NoRoad;
    // - disconnected weaver whose buffer was emptied (stale blocked) gets NO icon;
    // - paused weaver stays Off;
    // - disconnected farm with MissingInput stays MissingInput (never rewritten to NoRoad).
    const auto with_road = app::collect_status_icons(world.value(), sim::PlayerId{0}, true);
    REQUIRE(with_road.size() == 3);
    bool saw_noroad = false;
    bool saw_off = false;
    bool saw_farm_missing = false;
    for (const auto& iv : with_road) {
        CHECK_FALSE((iv.x == 108 && iv.y == 102)); // fresh weaver has NO icon
        CHECK_FALSE((iv.x == 102 && iv.y == 114)); // emptied stale-blocked weaver has NO icon
        if (iv.x == 108 && iv.y == 108) {
            CHECK(iv.icon == app::StatusIcon::NoRoad);
            saw_noroad = true;
        } else if (iv.x == 114 && iv.y == 102) {
            CHECK(iv.icon == app::StatusIcon::Off);
            saw_off = true;
        } else if (iv.x == 114 && iv.y == 108) {
            CHECK(iv.icon == app::StatusIcon::MissingInput);
            saw_farm_missing = true;
        }
    }
    CHECK(saw_noroad);
    CHECK(saw_off);
    CHECK(saw_farm_missing);

    // Lay a connected road from Market east edge (x=104) to full weaver's perimeter (x=107, y=108).
    const auto r = world.value().islands()[0]->rect();
    std::set<std::uint32_t> used_idx;
    for (const auto& obj : spec.islands[0].objects) {
        used_idx.insert(obj.index);
    }
    for (int x = 105; x <= 107; ++x) {
        for (int y = 102; y <= 109; ++y) {
            const auto idx =
                static_cast<std::uint32_t>((y - r.y0) * static_cast<int>(r.w) + (x - r.x0));
            if (used_idx.insert(idx).second) {
                spec.islands[0].objects.push_back({idx, t.road.v, 0u});
            }
        }
    }
    auto world_conn = sim::World::create(spec, t.registry);
    REQUIRE_MESSAGE(world_conn.ok(), (world_conn.ok() ? std::string() : world_conn.error()));
    const auto connected = app::collect_status_icons(world_conn.value(), sim::PlayerId{0}, true);
    REQUIRE(connected.size() == 3);
    for (const auto& iv : connected) {
        if (iv.x == 108 && iv.y == 108) {
            CHECK(iv.icon == app::StatusIcon::StorageFull); // connected -> stays StorageFull
        }
    }
}

TEST_CASE("status icons: running unblocked workshop with stale status code never shows warning") {
    auto types = syn::make_synthetic_types();
    REQUIRE(types.ok());
    const syn::SyntheticTypes& t = types.value();
    const sim::TypeRegistry& reg = *t.registry;
    sim::ScenarioSpec spec = syn::basic_scenario();
    // Unblocked workshop with stale code=MissingInput, icons=0 (StatusTracker::clear early-returned
    // because icons==0): interactive 10s shortcut must NOT show a false warning icon.
    sim::Workshop running = sim::make_workshop(reg.find(t.weaver)->prod);
    running.switched_on = true;
    running.blocked = false;
    running.status.code = sim::Status::MissingInput;
    running.status.icons = 0;
    running.status.time = 60000; // at tick=0, uint16_t(0 - 60000) = 5536 >= 5000

    // Genuinely blocked workshop with code=MissingInput, icons=0, elapsed >= 5000 SHOULD show it.
    sim::Workshop blocked = running;
    blocked.blocked = true;

    spec.islands[0].cities[0].buildings = {
        place(t.weaver, 110, 110, sim::Payload{running}),
        place(t.weaver, 114, 110, sim::Payload{blocked}),
    };
    auto world = sim::World::create(spec, t.registry);
    REQUIRE_MESSAGE(world.ok(), (world.ok() ? std::string() : world.error()));
    const auto icons = app::collect_status_icons(world.value(), sim::PlayerId{0}, true);
    REQUIRE(icons.size() == 1);
    CHECK(icons[0].x == 114);
    CHECK(icons[0].icon == app::StatusIcon::MissingInput);
}

TEST_CASE("status icons: SmallFarm suppresses MissingInput while either enabled line produces") {
    auto types = syn::make_synthetic_types();
    REQUIRE(types.ok());
    const syn::SyntheticTypes& t = types.value();
    const sim::TypeRegistry& reg = *t.registry;
    const auto* sf_type = reg.find(t.small_farm);
    REQUIRE(sf_type != nullptr);

    // Line 0 (Alcohol) actively producing, line 1 (Food) empty -> NO MissingInput roof alert!
    sim::SmallFarm one_line = sim::make_small_farm(sf_type->prod);
    one_line.line_on = {true, true};
    one_line.activity = {8000u, 0u};
    one_line.blocked = true;
    one_line.status = with_icons(0x02);
    one_line.status.code = sim::Status::MissingInput;

    // Neither line producing -> MissingInput roof alert MUST appear!
    sim::SmallFarm starved = one_line;
    starved.activity = {0u, 0u};

    // Real StorageFull (output buffer at capacity) MUST appear even when a line was active!
    const std::uint32_t sf_cap =
        !sf_type->prod.capacity.empty() ? sf_type->prod.capacity[0] : 4u * sim::kTon;
    sim::SmallFarm full = one_line;
    full.out = {sf_cap, 0u};
    full.status = with_icons(0x04);
    full.status.code = sim::Status::StorageFull;

    // Negative control: emptied output buffer after cart pickup with stale StorageFull bit stays clean!
    sim::SmallFarm picked_up = full;
    picked_up.out = {0u, 0u};

    sim::ScenarioSpec spec = syn::basic_scenario();
    spec.islands[0].cities[0].buildings = {
        place(t.small_farm, 108, 110, sim::Payload{one_line}),
        place(t.small_farm, 112, 110, sim::Payload{starved}),
        place(t.small_farm, 116, 110, sim::Payload{full}),
        place(t.small_farm, 120, 110, sim::Payload{picked_up}),
    };
    auto world = sim::World::create(spec, t.registry);
    REQUIRE_MESSAGE(world.ok(), (world.ok() ? std::string() : world.error()));
    const auto icons = app::collect_status_icons(world.value(), sim::PlayerId{0}, true);
    REQUIRE(icons.size() == 2);
    for (const auto& iv : icons) {
        CHECK(iv.x != 108); // actively producing one line -> suppressed
        CHECK(iv.x != 120); // picked-up emptied buffer with stale flag -> suppressed
        if (iv.x == 112) {
            CHECK(iv.icon == app::StatusIcon::MissingInput);
        } else if (iv.x == 116) {
            CHECK(iv.icon == app::StatusIcon::StorageFull);
        }
    }
}

TEST_CASE("status icons: working Farm suppresses early MissingInput while starved idle Farm raises it") {
    auto types = syn::make_synthetic_types();
    REQUIRE(types.ok());
    const syn::SyntheticTypes& t = types.value();

    // Brief 10s gatherer pause (elapsed ~5536 < 25000) -> NO false MissingInput!
    sim::Farm brief_pause;
    brief_pause.switched_on = true;
    brief_pause.blocked = true;
    brief_pause.workers_out = 0u;
    brief_pause.activity = 0u;
    brief_pause.status.code = sim::Status::MissingInput;
    brief_pause.status.icons = 0;
    brief_pause.status.time = 60000; // elapsed ~5536 ticks at tick 0

    // Working Forester with positive activity even after 50+s -> NO false MissingInput!
    sim::Farm active_prod = brief_pause;
    active_prod.activity = 12000u;
    active_prod.status.time = 35000; // elapsed ~30536 ticks >= 25000

    // Truly starved idle Farm (0 workers out, 0 activity, elapsed >= 25000 ticks) -> MissingInput!
    sim::Farm starved = brief_pause;
    starved.activity = 0u;
    starved.status.time = 35000; // at tick=0, uint16_t(0 - 35000) = 30536 >= 25000

    sim::ScenarioSpec spec = syn::basic_scenario();
    spec.islands[0].cities[0].buildings = {
        place(t.farm, 108, 110, sim::Payload{brief_pause}),
        place(t.farm, 112, 110, sim::Payload{active_prod}),
        place(t.farm, 116, 110, sim::Payload{starved}),
    };
    auto world = sim::World::create(spec, t.registry);
    REQUIRE_MESSAGE(world.ok(), (world.ok() ? std::string() : world.error()));
    const auto icons = app::collect_status_icons(world.value(), sim::PlayerId{0}, true);
    REQUIRE(icons.size() == 1);
    CHECK(icons[0].x == 116);
    CHECK(icons[0].icon == app::StatusIcon::MissingInput);
}

TEST_CASE("status icons: Mine StorageFull threshold, cart pickup clearance, and non-decorative sprites (#7)") {
    auto types = syn::make_synthetic_types();
    REQUIRE(types.ok());
    const syn::SyntheticTypes& t = types.value();
    const sim::BuildingType* mbt = t.registry->find(t.iron_mine);
    REQUIRE(mbt != nullptr);
    const std::uint32_t cap = !mbt->prod.capacity.empty() ? mbt->prod.capacity[0] : 4u * sim::kTon;

    // 1. Mine full, blocked, elapsed = 4000 (< 5000) -> hidden; elapsed = 5500 (>= 5000) -> StorageFull;
    //    Mine after cart pickup (out < cap) with stale icons bit -> cleared immediately!
    sim::Mine fresh_full;
    fresh_full.switched_on = true;
    fresh_full.deposit = 0u;
    fresh_full.out = cap;
    fresh_full.blocked = true;
    fresh_full.status.code = sim::Status::StorageFull;
    fresh_full.status.time = 61536u; // at tick=0: uint16_t(0 - 61536) = 4000 < 5000

    sim::Mine due_full = fresh_full;
    due_full.status.time = 60000u; // at tick=0: uint16_t(0 - 60000) = 5536 >= 5000

    sim::Mine picked_up = due_full;
    picked_up.out = cap / 2u; // cart freed half the local storage
    picked_up.status.icons = 0x04u;

    sim::ScenarioSpec spec = syn::basic_scenario();
    // Place a road right next to the mines so NoRoad rewrite does not fire.
    spec.islands[0].cities[0].buildings = {
        place(t.iron_mine, 104, 110, sim::Payload{fresh_full}),
        place(t.iron_mine, 108, 110, sim::Payload{due_full}),
        place(t.iron_mine, 112, 110, sim::Payload{picked_up}),
    };
    auto world = sim::World::create(spec, t.registry);
    REQUIRE_MESSAGE(world.ok(), (world.ok() ? std::string() : world.error()));
    const auto icons = app::collect_status_icons(world.value(), sim::PlayerId{0}, true);
    bool saw_fresh = false, saw_due = false, saw_picked = false;
    for (const auto& iv : icons) {
        if (iv.x == 104) saw_fresh = true;
        if (iv.x == 108) saw_due = (iv.icon == app::StatusIcon::StorageFull ||
                                    iv.icon == app::StatusIcon::NoRoad);
        if (iv.x == 112) saw_picked = true;
    }
    CHECK_FALSE(saw_fresh);
    CHECK(saw_due);
    CHECK_FALSE(saw_picked);

    // 2. StatusIconLayer emits non-decorative sprites so dense towns never omit roof warnings.
    std::map<app::StatusIcon, std::vector<render::UnitSprite>> sets;
    sets[app::StatusIcon::StorageFull] = {tagged(7)};
    auto layer = app::StatusIconLayer::from_prepared(std::move(sets));
    const std::array<app::PlacedStatusIcon, 1> placed{
        app::PlacedStatusIcon{10.5f, 10.5f, app::StatusIcon::StorageFull, {}}};
    const auto sprites = layer->units(placed, 0u);
    REQUIRE(sprites.size() == 1u);
    CHECK_FALSE(sprites[0].decorative);
}

TEST_CASE("review #11: cart road reach rejects isolated stubs and out-of-range roads, and Farm live diag owns overhead icons") {
    auto types = syn::make_transport_types();
    REQUIRE(types.ok());
    const syn::SyntheticTypes& t = types.value();

    // Build a 64x64 island with Market at (102, 102) (search radius from synthetic market).
    sim::ScenarioSpec spec = syn::basic_scenario();
    spec.islands[0].w = 64u;
    spec.islands[0].h = 64u;
    spec.islands[0].owner_runs = {{0u, 64u * 64u}};
    spec.islands[0].terrain =
        sim::make_terrain(std::vector<std::uint8_t>(64u * 64u, 48u), {},
                          std::vector<std::uint8_t>(64u * 64u, 10u));

    // Active Forester/Farm with 0 output, 4t raw stock, and stale 6000-tick StorageFull/blocked state!
    sim::Farm active_farm;
    active_farm.switched_on = true;
    active_farm.out = 0u;
    active_farm.raw = 4u * sim::kTon;
    active_farm.activity = 2000u;
    active_farm.blocked = true;
    active_farm.status = with_icons(0x04);
    active_farm.status.code = sim::Status::StorageFull;
    active_farm.status.time = 59536u; // elapsed 6000 ticks

    spec.islands[0].cities[0].buildings = {
        place(t.market, 102, 102, sim::Payload{sim::Market{}}),
        place(t.farm, 108, 102, sim::Payload{active_farm}),
    };
    auto wres = sim::World::create(spec, t.registry);
    REQUIRE_MESSAGE(wres.ok(), (wres.ok() ? std::string() : wres.error()));
    sim::World& w = wres.value();

    // 1. Live Farm diagnostic owns overhead icon: 0 output + 4t raw + stale blocked MUST NOT emit NoRoad or StorageFull!
    const auto icons = app::collect_status_icons(w, sim::PlayerId{0}, true);
    CHECK(icons.empty());

    // 2. build_city_cart_road_reach: connected in-range road IS reachable, isolated 2-tile stub
    //    and continuous road beyond market search_area are NOT reachable!
    const auto& isl = *w.islands()[0];
    const auto* city = isl.city(sim::CityNo{0});
    REQUIRE(city != nullptr);
    std::vector<sim::TileXY> roads;
    // Continuous road from Market east edge (104, 102) all the way to (150, 102).
    for (int x = 104; x <= 150; ++x) {
        roads.push_back(sim::TileXY{x, 102});
    }
    // Isolated 2-tile road stub at (106, 110..111), inside radius but NOT connected to Market!
    roads.push_back(sim::TileXY{106, 110});
    roads.push_back(sim::TileXY{106, 111});

    bool has_mkt = false;
    const auto reach = app::build_city_cart_road_reach(isl, *city, w.types(), has_mkt, roads);
    CHECK(has_mkt);
    const auto in_range_idx = isl.tile_index(107, 102);
    const auto stub_idx = isl.tile_index(106, 110);
    const auto far_idx = isl.tile_index(148, 102);
    REQUIRE(in_range_idx != sim::kNoSlot);
    REQUIRE(stub_idx != sim::kNoSlot);
    REQUIRE(far_idx != sim::kNoSlot);
    CHECK(reach[in_range_idx] != 0u);  // connected & inside market search_area
    CHECK(reach[stub_idx] == 0u);      // isolated stub rejected
    CHECK(reach[far_idx] == 0u);       // out-of-range road rejected
}

TEST_CASE("he road audit: cart-road filter, Layer-0 consumer/input rules, bridge/plaza reach, and display names") {
    // 1. building_uses_market_cart_road matches HE Layer-3 Market Cart law (921-building audit).
    auto mk = [](sim::RuntimeClass cls, std::uint32_t id = 1000u, bool has_ent = true) {
        sim::BuildingType bt;
        bt.id = sim::TypeId{id};
        bt.cls = cls;
        if (has_ent) {
            bt.entrances.push_back(sim::EntrancePoint{3u, 9u});
        }
        return bt;
    };
    CHECK(app::building_uses_market_cart_road(mk(sim::RuntimeClass::Market, 1301u)));
    CHECK(app::building_uses_market_cart_road(mk(sim::RuntimeClass::Farm, 801u)));
    CHECK(app::building_uses_market_cart_road(mk(sim::RuntimeClass::SmallFarm, 809u)));
    CHECK(app::building_uses_market_cart_road(mk(sim::RuntimeClass::Workshop, 1001u)));
    CHECK(app::building_uses_market_cart_road(mk(sim::RuntimeClass::Mine, 1205u)));
    CHECK(app::building_uses_market_cart_road(mk(sim::RuntimeClass::Whaler, 821u)));
    // Public buildings (incl. Tavern/School/Chapel), Houses, Quarries, Shipyards, Military -> NEVER.
    CHECK_FALSE(app::building_uses_market_cart_road(mk(sim::RuntimeClass::Inn, 1335u)));
    CHECK_FALSE(app::building_uses_market_cart_road(mk(sim::RuntimeClass::PublicService, 1320u)));
    CHECK_FALSE(app::building_uses_market_cart_road(mk(sim::RuntimeClass::School, 1346u)));
    CHECK_FALSE(app::building_uses_market_cart_road(mk(sim::RuntimeClass::MarketStall, 1310u)));
    CHECK_FALSE(app::building_uses_market_cart_road(mk(sim::RuntimeClass::Doctor, 1337u)));
    CHECK_FALSE(app::building_uses_market_cart_road(mk(sim::RuntimeClass::FireBrigade, 1350u)));
    CHECK_FALSE(app::building_uses_market_cart_road(mk(sim::RuntimeClass::House, 501u)));
    CHECK_FALSE(app::building_uses_market_cart_road(mk(sim::RuntimeClass::Quarry, 1201u)));
    CHECK_FALSE(app::building_uses_market_cart_road(mk(sim::RuntimeClass::Shipyard, 1020u)));
    CHECK_FALSE(app::building_uses_market_cart_road(mk(sim::RuntimeClass::Cannonworks, 1038u)));
    CHECK_FALSE(app::building_uses_market_cart_road(mk(sim::RuntimeClass::Castle, 2220u)));

    // 2. HE OQ-720 Layer-0 rules (0 / 0):
    //    - Roadless Workshop missing input stays MissingInput (Carrier 203 walks off-road on L0).
    //    - Roadless Farm/Mine at StorageFull with an in-range Workshop accepting its output stays
    //      StorageFull (never falsely rewritten to NoRoad).
    //    - Bridge/Marketplace/Square/OpenGate tiles conduct Layer-3 cart reach in BFS.
    sim::TypeRegistry::Builder b;
    b.add_market(sim::TypeId{1301}, 220u, 1u, 12u, 2u, 2u)
        .entrances(sim::TypeId{1301}, {sim::EntrancePoint{7u, 11u}})
        .add_farm(sim::TypeId{802}, "WOLLE", "GRAS", 10u, 10u, 5u)
        .footprint(sim::TypeId{802}, 2u, 2u)
        .entrances(sim::TypeId{802}, {sim::EntrancePoint{7u, 11u}})
        .add_workshop(sim::TypeId{1001}, "STOFFE", "WOLLE", 6u, 11u, 5u)
        .footprint(sim::TypeId{1001}, 2u, 2u)
        .action_radius(sim::TypeId{1001}, 12u)
        .entrances(sim::TypeId{1001}, {sim::EntrancePoint{7u, 11u}})
        .add_plain(sim::TypeId{2550}, 195u)  // Marketplace (HE wc=0)
        .add_plain(sim::TypeId{2536}, 198u)  // Wooden Bridge (prodtype 198)
        .add_plain(sim::TypeId{2235}, 195u); // Open City Gate

    auto reg_res = b.build();
    REQUIRE_MESSAGE(reg_res.ok(), reg_res.error());
    auto reg = reg_res.value();

    sim::ScenarioSpec spec = syn::basic_scenario();
    spec.islands[0].w = 32u;
    spec.islands[0].h = 32u;
    spec.islands[0].objects.clear();
    spec.islands[0].owner_runs = {{0u, 32u * 32u}};
    spec.islands[0].terrain =
        sim::make_terrain(std::vector<std::uint8_t>(32u * 32u, 48u), {},
                          std::vector<std::uint8_t>(32u * 32u, 10u));

    sim::Farm full_sheep;
    full_sheep.switched_on = true;
    full_sheep.out = 5u * sim::kTon;
    full_sheep.blocked = true;
    full_sheep.status = with_icons(0x04);
    full_sheep.status.code = sim::Status::StorageFull;

    sim::Workshop starving_weaver = sim::make_workshop(reg->find(sim::TypeId{1001})->prod);
    starving_weaver.switched_on = true;
    starving_weaver.blocked = true;
    starving_weaver.status = with_icons(0x02);
    starving_weaver.status.code = sim::Status::MissingInput;

    spec.islands[0].cities[0].buildings = {
        place(sim::TypeId{1301}, 102, 102, sim::Payload{sim::Market{}}),
        place(sim::TypeId{802}, 110, 110, sim::Payload{full_sheep}),
        place(sim::TypeId{1001}, 114, 110, sim::Payload{starving_weaver}),
    };
    // Chain Marketplace -> Wooden Bridge -> Open Gate starting south of Market (103, 104..106).
    const auto idx_at = [&](int x, int y) {
        return static_cast<std::uint32_t>((y - 100) * 32 + (x - 100));
    };
    spec.islands[0].objects.push_back({idx_at(103, 104), 2550u, 0u});
    spec.islands[0].objects.push_back({idx_at(103, 105), 2536u, 0u});
    spec.islands[0].objects.push_back({idx_at(103, 106), 2235u, 0u});

    auto wres = sim::World::create(spec, reg);
    REQUIRE_MESSAGE(wres.ok(), wres.error());
    const sim::World& w = wres.value();

    const auto icons = app::collect_status_icons(w, sim::PlayerId{0}, true);
    bool checked_sheep = false, checked_weaver = false;
    for (const auto& iv : icons) {
        if (iv.x == 110 && iv.y == 110) {
            CHECK(iv.icon == app::StatusIcon::StorageFull); // served off-road by Weaver -> NOT NoRoad
            checked_sheep = true;
        }
        if (iv.x == 114 && iv.y == 110) {
            CHECK(iv.icon == app::StatusIcon::MissingInput); // Layer-0 input -> NOT NoRoad
            checked_weaver = true;
        }
    }
    CHECK(checked_sheep);
    CHECK(checked_weaver);

    bool has_mkt = false;
    const auto& isl = *w.islands()[0];
    const auto* city = isl.city(sim::CityNo{0});
    REQUIRE(city != nullptr);
    const auto reach = app::build_city_cart_road_reach(isl, *city, w.types(), has_mkt);
    CHECK(has_mkt);
    CHECK(reach[isl.tile_index(103, 104)] != 0u); // Marketplace 2550
    CHECK(reach[isl.tile_index(103, 105)] != 0u); // Wooden Bridge 2536
    CHECK(reach[isl.tile_index(103, 106)] != 0u); // Open Gate 2235

    // 3. format_building_display_name: EN Title Case + Roman numerals for 1301..1306; DE verbatim.
    CHECK(app::format_building_display_name(808u, "Cattle farm", false) == "Cattle Farm");
    CHECK(app::format_building_display_name(1015u, "Butcher's shop", false) == "Butcher's Shop");
    CHECK(app::format_building_display_name(1216u, "Large ore mine", false) == "Large Ore Mine");
    CHECK(app::format_building_display_name(1301u, "Main market building", false) ==
          "Main Market Building I");
    CHECK(app::format_building_display_name(1303u, "Main market building", false) ==
          "Main Market Building II");
    CHECK(app::format_building_display_name(1305u, "Main market building", false) ==
          "Main Market Building III");
    CHECK(app::format_building_display_name(1302u, "Kontor", true) == "Kontor I");
    CHECK(app::format_building_display_name(808u, "Rinderfarm", true) == "Rinderfarm");
}

TEST_CASE("playtest_fixes: building_door_has_any_road separates physical road contact from Market cart range") {
    sim::TypeRegistry::Builder b;
    b.add_market(sim::TypeId{1301}, 220u, 1u, 6u, 2u, 2u)
        .entrances(sim::TypeId{1301}, {sim::EntrancePoint{7u, 11u}})
        .add_workshop(sim::TypeId{1001}, "STOFFE", "WOLLE", 6u, 11u, 5u)
        .footprint(sim::TypeId{1001}, 2u, 2u)
        .entrances(sim::TypeId{1001}, {sim::EntrancePoint{7u, 11u}})
        .add_plain(sim::TypeId{2500}, 195u); // Layer-3 road/marketplace tile
    auto reg_res = b.build();
    REQUIRE_MESSAGE(reg_res.ok(), reg_res.error());
    auto reg = reg_res.value();

    sim::ScenarioSpec spec = syn::basic_scenario();
    spec.islands[0].w = 32u;
    spec.islands[0].h = 32u;
    spec.islands[0].objects.clear();
    spec.islands[0].owner_runs = {{0u, 32u * 32u}};
    spec.islands[0].terrain =
        sim::make_terrain(std::vector<std::uint8_t>(32u * 32u, 48u), {},
                          std::vector<std::uint8_t>(32u * 32u, 10u));

    sim::Workshop ws = sim::make_workshop(reg->find(sim::TypeId{1001})->prod);
    ws.switched_on = true;
    spec.islands[0].cities[0].buildings = {
        place(sim::TypeId{1301}, 102, 102, sim::Payload{sim::Market{}}),
        place(sim::TypeId{1001}, 122, 122, sim::Payload{ws}),
    };
    // Road touches Workshop door at (123, 124), completely disconnected from Market (102, 102).
    const auto idx_at = [](int x, int y) {
        return static_cast<std::uint32_t>((y - 100) * 32 + (x - 100));
    };
    spec.islands[0].objects.push_back({idx_at(123, 124), 2500u, 0u});

    auto wres = sim::World::create(spec, reg);
    REQUIRE_MESSAGE(wres.ok(), wres.error());
    const sim::World& w = wres.value();
    const auto& isl = *w.islands()[0];
    const auto* city = isl.city(sim::CityNo{0});
    REQUIRE(city != nullptr);
    bool has_mkt = false;
    const auto reach = app::build_city_cart_road_reach(isl, *city, w.types(), has_mkt);
    CHECK(has_mkt);

    const sim::Building* ws_b = w.building_at(sim::CityRef{sim::IslandId{0}, sim::CityNo{0}}, 122, 122);
    REQUIRE(ws_b != nullptr);
    const sim::BuildingType* ws_bt = w.types().find(ws_b->type);
    REQUIRE(ws_bt != nullptr);

    CHECK(app::building_door_has_any_road(isl, w.types(), *ws_b, *ws_bt));
    CHECK_FALSE(app::building_connected_to_road(isl, reach, *ws_b, *ws_bt));

    // When storage is full and a physical road touches the door (outside Market cart range),
    // collect_status_icons MUST keep StorageFull (never falsely rewrite it to NoRoad!).
    {
        sim::ScenarioSpec spec_full = spec;
        sim::Workshop full_ws = sim::make_workshop(reg->find(sim::TypeId{1001})->prod);
        full_ws.switched_on = true;
        full_ws.out[0] = 5u * sim::kTon;
        full_ws.blocked = true;
        full_ws.status = with_icons(0x04);
        full_ws.status.code = sim::Status::StorageFull;
        spec_full.islands[0].cities[0].buildings[1] =
            place(sim::TypeId{1001}, 122, 122, sim::Payload{full_ws});
        auto wf = sim::World::create(spec_full, reg);
        REQUIRE(wf.ok());
        const auto icons_road = app::collect_status_icons(wf.value(), sim::PlayerId{0}, true);
        bool saw_full = false;
        for (const auto& iv : icons_road) {
            if (iv.x == 122 && iv.y == 122) {
                CHECK(iv.icon == app::StatusIcon::StorageFull);
                saw_full = true;
            }
        }
        CHECK(saw_full);

        // Removing the road while StorageFull DOES emit NoRoad.
        spec_full.islands[0].objects.clear();
        auto wf_noroad = sim::World::create(spec_full, reg);
        REQUIRE(wf_noroad.ok());
        const auto icons_noroad =
            app::collect_status_icons(wf_noroad.value(), sim::PlayerId{0}, true);
        bool saw_noroad = false;
        for (const auto& iv : icons_noroad) {
            if (iv.x == 122 && iv.y == 122) {
                CHECK(iv.icon == app::StatusIcon::NoRoad);
                saw_noroad = true;
            }
        }
        CHECK(saw_noroad);
    }

    // Remove the road -> neither helper reports road contact.
    spec.islands[0].objects.clear();
    auto wres2 = sim::World::create(spec, reg);
    REQUIRE(wres2.ok());
    const auto& isl2 = *wres2.value().islands()[0];
    const sim::Building* ws_b2 =
        wres2.value().building_at(sim::CityRef{sim::IslandId{0}, sim::CityNo{0}}, 122, 122);
    REQUIRE(ws_b2 != nullptr);
    CHECK_FALSE(app::building_door_has_any_road(isl2, wres2.value().types(), *ws_b2, *ws_bt));
}

TEST_CASE("diagnose_farm_live: stonemason distinguishes Needs quarry, Inaccessible, and Reserved") {
    sim::TypeRegistry::Builder b;
    sim::BuildingType mbt;
    mbt.id = sim::TypeId{804};
    mbt.cls = sim::RuntimeClass::Farm;
    mbt.prodtype = 8u; // STEINMETZ
    mbt.width = 3u;
    mbt.height = 3u;
    mbt.action_radius = 12u;
    mbt.has_prod = true;
    mbt.prod.kind = sim::BuildingClass::Farm;
    mbt.prod.prodtype = "STEINMETZ";
    mbt.prod.outputs = {"ZIEGEL"};
    mbt.prod.inputs = {"STEINE"};
    mbt.prod.output_per_step = {43u};
    mbt.prod.input_per_step = {21u};
    mbt.prod.capacity = {5u * sim::kTon};
    mbt.prod.max_figures = {1u};
    mbt.input_goods = {5u};  // STEINE
    mbt.output_goods = {43u}; // ZIEGEL
    mbt.entrances = {sim::EntrancePoint{7u, 9u}};
    b.add(mbt);
    sim::BuildingType qbt;
    qbt.id = sim::TypeId{1201};
    qbt.cls = sim::RuntimeClass::Quarry;
    qbt.prodtype = 13u; // STEINBRUCH
    qbt.width = 3u;
    qbt.height = 4u;
    qbt.output_goods = {5u}; // STEINE
    qbt.entrances = {sim::EntrancePoint{11u, 15u}, sim::EntrancePoint{7u, 15u}};
    b.add(qbt);
    auto reg_res = b.build();
    REQUIRE_MESSAGE(reg_res.ok(), reg_res.error());
    auto reg = reg_res.value();

    sim::Farm starved;
    starved.switched_on = true;
    starved.blocked = true;
    starved.status = with_icons(0x02);
    starved.status.code = sim::Status::MissingInput;

    auto make_spec = [&](std::optional<sim::Quarry> quarry) {
        sim::ScenarioSpec spec = syn::basic_scenario();
        spec.islands[0].w = 32u;
        spec.islands[0].h = 32u;
        spec.islands[0].objects.clear();
        spec.islands[0].owner_runs = {{0u, 32u * 32u}};
        spec.islands[0].cities[0].buildings = {
            place(sim::TypeId{804}, 110, 110, sim::Payload{starved}),
        };
        if (quarry.has_value()) {
            spec.islands[0].cities[0].buildings.push_back(
                place(sim::TypeId{1201}, 114, 108, sim::Payload{*quarry}));
        }
        return spec;
    };

    auto check_badge = [&](bool has_quarry, bool claimed_all, const char* expect) {
        std::optional<sim::Quarry> q;
        if (has_quarry) {
            sim::Quarry qv;
            qv.claims = {0u, 0u};
            q = qv;
        }
        auto wres = sim::World::create(make_spec(q), reg);
        REQUIRE_MESSAGE(wres.ok(), wres.error());
        sim::World w = std::move(wres).value();
        if (has_quarry && claimed_all) {
            const sim::Building* qb =
                w.building_at(sim::CityRef{sim::IslandId{0}, sim::CityNo{0}}, 114, 108);
            REQUIRE(qb != nullptr);
            auto* qr = const_cast<sim::Quarry*>(std::get_if<sim::Quarry>(&qb->payload));
            REQUIRE(qr != nullptr);
            qr->claims = {1u, 1u};
        }
        const sim::Building* mb =
            w.building_at(sim::CityRef{sim::IslandId{0}, sim::CityNo{0}}, 110, 110);
        REQUIRE(mb != nullptr);
        const auto diag = app::diagnose_farm_live(w, &*w.islands()[0], *mb,
                                                  *w.types().find(mb->type),
                                                  std::get<sim::Farm>(mb->payload), true);
        CHECK(diag.status_badge == expect);
    };

    check_badge(false, false, "Needs quarry");
    check_badge(true, false, "Inaccessible");
    check_badge(true, true, "Reserved");
}

TEST_CASE("any_side_road_access: closed back-wall road connects and clears NoRoad when enabled") {
    sim::TypeRegistry::Builder b;
    sim::BuildingType mkt;
    mkt.id = sim::TypeId{1301};
    mkt.cls = sim::RuntimeClass::Market;
    mkt.prodtype = 33u;
    mkt.width = 2u;
    mkt.height = 2u;
    mkt.action_radius = 20u;
    mkt.entrances = {{0, 0}};
    b.add(std::move(mkt));

    sim::BuildingType ws;
    ws.id = sim::TypeId{1001};
    ws.cls = sim::RuntimeClass::Workshop;
    ws.prodtype = 10u;
    ws.width = 2u;
    ws.height = 2u;
    // 2x2 building -> 6 subcell rows (bits 0..5): block all of top tile row & bottom-left tile so
    // only bottom-right tile (1,1) is open (closed back wall at x=109, y=108).
    ws.walk_mask = {0x3Fu, 0x3Fu, 0x3Fu, 0x07u, 0x07u, 0x07u};
    ws.entrances = {{9, 9}}; // subcell center of tile (1, 1) in 1/6-tile units (x=1.5, y=1.5)
    ws.has_prod = true;
    ws.prod.kind = sim::BuildingClass::Workshop;
    ws.prod.outputs = {"TOOL"};
    ws.prod.capacity = {4u * sim::kTon};
    b.add(std::move(ws));

    sim::BuildingType rd;
    rd.id = sim::TypeId{2520};
    rd.prodtype = 194u;
    rd.walk_class = 1u;
    rd.flags_word = sim::kRoadFlag;
    rd.width = 1u;
    rd.height = 1u;
    b.add(std::move(rd));

    auto reg = std::move(b).build();
    REQUIRE(reg.ok());

    sim::ScenarioSpec spec = sim::synthetic::empty_scenario();
    sim::ScenarioSpec::PlayerSpec ps;
    ps.id = sim::PlayerId{0};
    ps.kind = 8u;
    spec.players.push_back(ps);
    sim::ScenarioSpec::IslandSpec isl_spec;
    isl_spec.slot = sim::IslandId{0};
    isl_spec.x0 = 100;
    isl_spec.y0 = 100;
    isl_spec.w = 32;
    isl_spec.h = 32;
    isl_spec.climate = 2u;
    isl_spec.owner_runs = {{0u, 32u * 32u}};
    isl_spec.terrain = sim::make_terrain(std::vector<std::uint8_t>(32u * 32u, 48u), {}, {});
    // Road runs from Market (104, 108) straight to the CLOSED back wall (109, 108) of Workshop
    // at (110, 108) (its only classic door is on the bottom-right at (111, 109)).
    for (std::uint32_t x = 6u; x <= 9u; ++x) {
        isl_spec.objects.push_back(sim::ScenarioSpec::TileObjectSpec{8u * 32u + x, 2520u, 0u, 0u, 48u});
    }
    sim::Workshop full_ws = sim::make_workshop(reg.value()->find(sim::TypeId{1001})->prod);
    full_ws.switched_on = true;
    full_ws.out[0] = 4u * sim::kTon;
    full_ws.blocked = true;
    full_ws.status = with_icons(0x04);
    full_ws.status.code = sim::Status::StorageFull;
    sim::ScenarioSpec::CitySpec cs;
    cs.no = sim::CityNo{0};
    cs.owner = sim::PlayerId{0};
    cs.buildings = {
        place(sim::TypeId{1301}, 104, 108, sim::Payload{sim::Market{}}),
        place(sim::TypeId{1001}, 110, 108, sim::Payload{full_ws}),
    };
    isl_spec.cities.push_back(std::move(cs));
    spec.islands.push_back(std::move(isl_spec));

    // Classic (any_side = 0): closed wall road is NOT connected -> emits NoRoad.
    auto w_classic = sim::World::create(spec, reg.value());
    REQUIRE(w_classic.ok());
    const auto& ic = *w_classic.value().islands()[0];
    const auto* wb = w_classic.value().building_at(sim::CityRef{sim::IslandId{0}, sim::CityNo{0}}, 110, 108);
    REQUIRE(wb != nullptr);
    const auto* wbt = w_classic.value().types().find(wb->type);
    REQUIRE(wbt != nullptr);
    bool has_mkt = false;
    const auto reach = app::build_city_cart_road_reach(ic, *ic.city(sim::CityNo{0}), w_classic.value().types(), has_mkt);
    CHECK(has_mkt);
    CHECK_FALSE(app::building_connected_to_road(ic, reach, *wb, *wbt, false));
    CHECK(app::building_connected_to_road(ic, reach, *wb, *wbt, true));
    CHECK(app::building_door_has_any_road(ic, w_classic.value().types(), *wb, *wbt, true));

    // Any-side enabled (header tag 5): collect_status_icons keeps StorageFull instead of NoRoad!
    sim::ExtensionContext ext;
    ext.road_access_rules.any_side = 1u;
    auto w_any = sim::World::create(spec, reg.value(), {}, {}, {}, sim::serial_executor(), ext);
    REQUIRE(w_any.ok());
    const auto icons = app::collect_status_icons(w_any.value(), sim::PlayerId{0}, true);
    bool saw_ws = false;
    for (const auto& iv : icons) {
        if (iv.x == 110 && iv.y == 108) {
            CHECK(iv.icon == app::StatusIcon::StorageFull);
            saw_ws = true;
        }
    }
    CHECK(saw_ws);
}

TEST_CASE("the original's names come in German from an English game too (game files)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    std::optional<anno::formats::GameSource> source;
    if (auto opened = anno::formats::GameSource::open(*dir); opened.ok()) {
        source = std::move(opened).value();
    }
    const auto en = app::original_building_names(app::original_texte(source, *dir, false));
    const auto texte = app::original_texte(source, *dir, true);
    const auto de = app::original_building_names(texte);
    REQUIRE(en.size() > 100);
    REQUIRE(de.size() == en.size());
    CHECK(texte.german);
    if (!texte.translate) {
        return; // a German game: its own names
    }
    CHECK(en.at(805) == "Hunting Lodge");
    CHECK(de.at(805) == "Jagdh\xFCtte");
    CHECK(de.at(1301) == "Markthaus I");
    std::size_t same = 0;
    for (const auto& [id, name] : en) {
        same += de.at(id) == name && name != "Theater" && name != "Obelisk" ? 1 : 0;
    }
    CHECK(same == 0);
}
