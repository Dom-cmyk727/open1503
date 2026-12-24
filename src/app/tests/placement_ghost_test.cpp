// The placement ghost (placement_ghost.hpp, UI-GHOST-1): the state choice, the blink clock, the
// radius table and both outlines, each against values derived by hand from the GOG code
// , with the wrong reading each one rules out.
#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <utility>
#include <vector>

#include <doctest/doctest.h>

#include <anno/app/frame_projection.hpp>
#include <anno/app/placement_ghost.hpp>
#include <anno/formats/insel.hpp>
#include <anno/render/scene.hpp>
#include <anno/sim/building.hpp>
#include <anno/sim/transport.hpp>
#include <anno/sim/types.hpp>

namespace app = anno::app;
namespace sim = anno::sim;

namespace {

app::GhostInputs armed(std::optional<sim::Reject> verdict) {
    app::GhostInputs in;
    in.armed = true;
    in.verdict = verdict;
    return in;
}

} // namespace

TEST_CASE("ghost state: hidden > refused > unaffordable > valid") {
    using S = app::GhostState;
    // The sim's verdict decides: None valid, CannotAfford unaffordable, anything else refused.
    CHECK(app::ghost_state(armed(sim::Reject::None), S::Hidden) == S::Valid);
    CHECK(app::ghost_state(armed(sim::Reject::CannotAfford), S::Hidden) == S::Unaffordable);
    for (const sim::Reject r :
         {sim::Reject::TerrainRefused, sim::Reject::Occupied, sim::Reject::TileNotOwned,
          sim::Reject::OutOfIsland, sim::Reject::Unsupported, sim::Reject::ConstructionDenied}) {
        CAPTURE(sim::reject_name(r));
        CHECK(app::ghost_state(armed(r), S::Valid) == S::Refused);
    }
    // Hidden wins over every verdict: nothing armed, an empty footprint, the pointer on chrome.
    for (const sim::Reject r :
         {sim::Reject::None, sim::Reject::CannotAfford, sim::Reject::TerrainRefused}) {
        app::GhostInputs in = armed(r);
        in.armed = false;
        CHECK(app::ghost_state(in, S::Valid) == S::Hidden);
        in = armed(r);
        in.footprint_empty = true;
        CHECK(app::ghost_state(in, S::Valid) == S::Hidden);
        in = armed(r);
        in.pointer_on_chrome = true;
        CHECK(app::ghost_state(in, S::Valid) == S::Hidden);
    }
    // Pending (no verdict for this record yet): the state shown before stays; hidden stays hidden.
    for (const S s : {S::Hidden, S::Refused, S::Unaffordable, S::Valid}) {
        CHECK(app::ghost_state(armed(std::nullopt), s) == s);
    }
    CHECK(app::ghost_state_name(S::Hidden) == "hidden");
    CHECK(app::ghost_state_name(S::Refused) == "refused");
    CHECK(app::ghost_state_name(S::Unaffordable) == "unaffordable");
    CHECK(app::ghost_state_name(S::Valid) == "valid");
}

TEST_CASE("ghost blink: acc > 699 flips and keeps the surplus") {
    SUBCASE("zero elapsed time changes nothing") {
        app::GhostBlink b;
        for (int i = 0; i < 10; ++i) {
            CHECK_FALSE(b.advance(0));
        }
        CHECK(b.accumulator() == 0);
        CHECK_FALSE(b.hidden());
        CHECK(b.ms_to_flip() == 700);
    }
    SUBCASE("the smallest step: 1 ms frames") {
        app::GhostBlink b;
        // 699 ms is not above 699 (a >= reading would flip here).
        for (int i = 0; i < 699; ++i) {
            CHECK_FALSE(b.advance(1));
        }
        CHECK(b.accumulator() == 699);
        CHECK_FALSE(b.hidden());
        CHECK(b.ms_to_flip() == 1);
        // The 700th: 700 > 699, subtract 699 (not reset to 0): 1 left, phase 1.
        CHECK(b.advance(1));
        CHECK(b.hidden());
        CHECK(b.accumulator() == 1);
        // From then on a phase is 699 ms: 1 + 698 = 699 holds, the next millisecond flips.
        for (int i = 0; i < 698; ++i) {
            CHECK_FALSE(b.advance(1));
        }
        CHECK(b.advance(1));
        CHECK_FALSE(b.hidden());
        CHECK(b.accumulator() == 1);
        CHECK(b.flips() == 2);
    }
    SUBCASE("a partitioned delay equals one step") {
        app::GhostBlink a, b;
        CHECK_FALSE(a.advance(350));
        CHECK(a.advance(350));
        CHECK(b.advance(700));
        CHECK(a.accumulator() == b.accumulator());
        CHECK(a.hidden() == b.hidden());
        CHECK(a.accumulator() == 1);
    }
    SUBCASE("a surplus beyond two phases flips once per frame until spent") {
        app::GhostBlink b;
        CHECK(b.advance(2000)); // 2000 - 699 = 1301
        CHECK(b.accumulator() == 1301);
        CHECK(b.advance(0)); // 1301 - 699 = 602
        CHECK(b.accumulator() == 602);
        CHECK_FALSE(b.advance(0));
        CHECK(b.flips() == 2);
        CHECK_FALSE(b.hidden());
        CHECK(b.ms_to_flip() == 98);
    }
}

TEST_CASE("radius half-widths, derived by hand") {
    // r = 0: the loop writes w[0] = 0 (the unsigned compare skips), the r <= 3 rule adds 1.
    CHECK(app::radius_half_widths(0) == std::vector<std::uint32_t>{1});
    // r = 1: w[0] = 1, w[1] = 0, then w[1] + 1.
    CHECK(app::radius_half_widths(1) == std::vector<std::uint32_t>{1, 1});
    // r = 4 (esi = 16, edx = 12, s = 8): esi 15 > 12: w0 = 4; esi 12, not > 12: w1 = 4, then
    // s = 6, w4 = 1, eax = 3, edx = 6; esi 7 > 6: w2 = 3; esi 0, not > 6: w3 = 3, then w3 = 3,
    // eax = 2, and the loop ends (4 > 2). No r <= 3 rule.
    CHECK(app::radius_half_widths(4) == std::vector<std::uint32_t>{4, 4, 3, 3, 1});
    CHECK(app::radius_half_widths(24) ==
          std::vector<std::uint32_t>{24, 24, 24, 24, 24, 23, 23, 23, 23, 22, 22, 21, 21,
                                     20, 19, 19, 18, 17, 16, 15, 13, 12, 10, 8,  4});
}

TEST_CASE("footprint outline: one edge per tile side along the corners") {
    const auto e = app::footprint_outline({10, 20, 2, 3});
    CHECK(e.size() == 2U * 2U + 3U * 2U);
    const std::vector<app::CornerEdge> expected{
        {10, 20, 11, 20}, {10, 23, 11, 23}, {11, 20, 12, 20}, {11, 23, 12, 23}, {10, 20, 10, 21},
        {12, 20, 12, 21}, {10, 21, 10, 22}, {12, 21, 12, 22}, {10, 22, 10, 23}, {12, 22, 12, 23}};
    CHECK(e == expected);
    CHECK(app::footprint_outline({10, 20, 0, 3}).empty());
}

TEST_CASE("radius outline: the disc's boundary around the footprint centre") {
    // r = 0, a 1 x 1 footprint at (10, 10): w[0] = 1, so the row 10 spans tiles 9..11: a 3 x 1
    // strip, 3 + 3 horizontal and 1 + 1 vertical edges.
    const auto e = app::radius_outline({10, 10, 1, 1}, 0);
    CHECK(e.size() == 8U);
    CHECK(std::find(e.begin(), e.end(), app::CornerEdge{9, 10, 9, 11}) != e.end());
    CHECK(std::find(e.begin(), e.end(), app::CornerEdge{12, 10, 12, 11}) != e.end());
    CHECK(std::find(e.begin(), e.end(), app::CornerEdge{9, 10, 10, 10}) != e.end());
    // The centre of a 4 x 4 footprint is x0 + 1, y0 + 1 ((w - 1) / 2): r = 1 gives rows 0, 1, 2
    // relative to y0 with half-width 1, a 3 x 3 square from (x0, y0): 12 edges.
    const auto sq = app::radius_outline({100, 200, 4, 4}, 1);
    CHECK(sq.size() == 12U);
    CHECK(std::find(sq.begin(), sq.end(), app::CornerEdge{100, 200, 101, 200}) != sq.end());
    CHECK(std::find(sq.begin(), sq.end(), app::CornerEdge{103, 202, 103, 203}) != sq.end());
    // Clipped at the map's near edge: nothing with a negative corner.
    for (const auto& c : app::radius_outline({0, 0, 1, 1}, 4)) {
        CHECK(c.x0 >= 0);
        CHECK(c.y0 >= 0);
    }
    // A closed outline: every corner is shared by an even number of edges.
    std::map<std::pair<std::int64_t, std::int64_t>, int> degree;
    for (const auto& c : app::radius_outline({500, 500, 3, 3}, 24)) {
        ++degree[{c.x0, c.y0}];
        ++degree[{c.x1, c.y1}];
    }
    REQUIRE_FALSE(degree.empty());
    for (const auto& [corner, d] : degree) {
        CHECK(d % 2 == 0);
    }
}

TEST_CASE("house ring separates service tiles from excluded neighbours at both reaches") {
    for (const bool enhanced : {false, true}) {
        const auto disc = sim::search_disc({100, 200}, 4, 4, 24, enhanced);
        const auto edges = app::service_outline(disc);
        REQUIRE(!edges.empty());
        const auto in = [&](std::int64_t x, std::int64_t y) {
            return disc.contains(static_cast<int>(x), static_cast<int>(y));
        };
        for (const auto& e : edges) {
            if (e.x0 == e.x1) {
                CHECK(in(e.x0 - 1, e.y0) != in(e.x0, e.y0));
            } else {
                CHECK(in(e.x0, e.y0 - 1) != in(e.x0, e.y0));
            }
        }
        const int right = 103 + static_cast<int>(disc.radius);
        const app::CornerEdge right_edge{right, 202, right, 203};
        CHECK(std::find(edges.begin(), edges.end(), right_edge) != edges.end());
    }
}

TEST_CASE("outline pixels: exact colour, one pixel wide, under the chrome") {
    app::OutlineProjection p;
    p.geometry.tile_w = 4.0;
    p.geometry.tile_h = 2.0;
    p.geometry.lift = 1.0;
    p.map.x0 = -20.0;
    p.map.y0 = -10.0;
    p.map.scale = 1.0;
    p.height = [](double, double) { return 0.0; };
    // Corner (0, 0) at height 0.08: scene (0, -0.08) -> pixel (20, 9); corner (1, 0): scene
    // (-2, 0.92) -> pixel (18, 10). Bresenham: (20, 9), (19, 9 or 10), (18, 10).
    const auto a = app::project_corner(p, 0.0, 0.0);
    CHECK(a.first == doctest::Approx(20.0));
    CHECK(a.second == doctest::Approx(9.92));
    const std::vector<app::CornerEdge> edge{{0, 0, 1, 0}};
    std::vector<std::uint32_t> frame(40U * 30U, 0x123456U);
    CHECK(app::draw_outline_xrgb(edge, p, frame.data(), 40, 30, app::kGhostOutlineRgb) == 3U);
    CHECK(frame[9U * 40U + 20U] == 0xFFFF00U);
    CHECK(frame[10U * 40U + 18U] == 0xFFFF00U);
    std::size_t yellow = 0;
    for (const std::uint32_t px : frame) {
        yellow += px == 0xFFFF00U ? 1U : 0U;
    }
    CHECK(yellow == 3U);
    // Into an RGBA layer: opaque yellow where it is transparent; a chrome pixel stays.
    anno::assets::Rgba layer;
    layer.width = 40;
    layer.height = 30;
    layer.pixels.assign(40U * 30U * 4U, 0);
    std::uint8_t* chrome = &layer.pixels[(9U * 40U + 20U) * 4U];
    chrome[0] = 200;
    chrome[3] = 255;
    CHECK(app::draw_outline_rgba_under(edge, p, layer, app::kGhostOutlineRgb) == 2U);
    CHECK(chrome[0] == 200);
    const std::uint8_t* end = &layer.pixels[(10U * 40U + 18U) * 4U];
    CHECK(end[0] == 255);
    CHECK(end[1] == 255);
    CHECK(end[2] == 0);
    CHECK(end[3] == 255);
    std::fill(layer.pixels.begin(), layer.pixels.end(), std::uint8_t{0});
    chrome[0] = 200;
    chrome[3] = 255;
    app::draw_range_rgba_under(edge, p, layer);
    CHECK(chrome[0] == 200);
    CHECK(end[0] == 0xA8);
    CHECK(end[3] == 255);
    const auto* border = end + 4U * 40U;
    CHECK(border[0] == 0x10);
    CHECK(border[3] == 255);
    std::fill(layer.pixels.begin(), layer.pixels.end(), std::uint8_t{0});
    chrome[0] = 200;
    chrome[3] = 255;
    CHECK(app::draw_demolish_marquee_rgba_under(edge, p, layer, true, 2.0f) > 5U);
    CHECK(chrome[0] == 200);
    CHECK(end[0] == 0xFF);
    CHECK(end[1] == 0x48);
    CHECK(end[2] == 0x40);
    CHECK(end[3] == 255);
    // Off the frame: clipped, nothing written, no fault.
    p.map.x0 = 1000.0;
    CHECK(app::draw_outline_xrgb(edge, p, frame.data(), 40, 30, app::kGhostOutlineRgb) == 0U);
}

namespace {

anno::formats::chunk::Chunk make_head_chunk(std::uint8_t w, std::uint8_t h, std::uint16_t flags,
                                            std::vector<std::uint8_t>& buf) {
    buf.assign(0x1eU, 0);
    buf[0] = w;
    buf[1] = h;
    buf[0x1c] = static_cast<std::uint8_t>(flags & 0xFFU);
    buf[0x1d] = static_cast<std::uint8_t>(flags >> 8U);
    anno::formats::chunk::Chunk c;
    c.name_field = {'H', 'E', 'A', 'D', 0, 0, 0, 0, 0, 0, 0, 0};
    c.payload = buf;
    return c;
}

anno::formats::figuren::Entry make_anlagen_entry(std::uint32_t id, std::vector<std::uint8_t>& hbuf,
                                                 std::uint8_t w, std::uint8_t h,
                                                 std::uint16_t flags) {
    anno::formats::figuren::Entry e;
    e.id = id;
    e.records.push_back(make_head_chunk(w, h, flags, hbuf));
    return e;
}

std::vector<std::uint8_t> make_gelaende_payload(
    std::uint16_t bx, std::uint16_t by, std::uint8_t bw, std::uint8_t bh,
    std::initializer_list<std::tuple<std::uint16_t, std::uint8_t, std::uint8_t>> items) {
    // Appended byte by byte: indexed writes into a sized vector trip GCC 13's -O3
    // -Wnull-dereference false positive once this helper is inlined more than once.
    std::vector<std::uint8_t> out{static_cast<std::uint8_t>(bx & 0xFFU),
                                  static_cast<std::uint8_t>(bx >> 8U),
                                  static_cast<std::uint8_t>(by & 0xFFU),
                                  static_cast<std::uint8_t>(by >> 8U),
                                  bw,
                                  bh};
    out.reserve(6U + items.size() * 6U);
    for (const auto& [id, x, y] : items) {
        for (const std::uint8_t b :
             {static_cast<std::uint8_t>(id & 0xFFU), static_cast<std::uint8_t>(id >> 8U),
              std::uint8_t{0}, std::uint8_t{0}, static_cast<std::uint8_t>(x - bx),
              static_cast<std::uint8_t>(y - by)}) {
            out.push_back(b);
        }
    }
    return out;
}

} // namespace

TEST_CASE("building clicks follow opaque roof pixels, ignoring shadows and transparent padding") {
    namespace fig = anno::formats::figuren;
    namespace render = anno::render;
    anno::formats::anlagen::AnlagenFile anlagen;
    // The rear roof covers pixels 0,1. The front roof covers only 1, its shadow spans all three.
    const std::uint8_t data[] = {0, 2, 255, 1, 1, 255, 0, 3, 255};
    anlagen.volumes.push_back({0, 3, data});
    std::vector<std::uint8_t> head0, head1;
    auto roof = [&](bool front) {
        auto e = make_anlagen_entry(front ? 502u : 501u, front ? head1 : head0, 1, 1, 0);
        fig::Frame f;
        f.format_raw = {'B', 'S', 'H', '_', 'A', 'L', 'P', 'H', 'A'};
        f.width = 3;
        f.height = 1;
        f.anchor_y = static_cast<std::int16_t>(90 + (front ? render::kTile[0].h : 0));
        f.length = 3;
        f.offset = front ? 3u : 0u;
        fig::GfxSet set;
        set.frame_sets.push_back({0, {f}});
        if (front) {
            f.offset = 6;
            auto shadow = std::make_shared<fig::GfxSet>();
            shadow->frame_sets.push_back({0, {f}});
            set.shadow = std::move(shadow);
        }
        e.gfx.push_back(std::move(set));
        anlagen.entries.push_back(std::move(e));
    };
    roof(false);
    roof(true);
    const auto gel = make_gelaende_payload(0, 0, 20, 20, {{501, 4, 4}, {502, 5, 5}});
    anno::formats::chunk::Chunk chunk;
    chunk.name_field = {'G', 'E', 'L', 'A', 'E', 'N', 'D', 'E'};
    chunk.payload = gel;
    anno::formats::insel::Island island;
    island.width = island.height = 20;
    island.x = 100;
    island.y = 200;
    island.records.push_back(chunk);
    auto scene = render::Scene::create("roof-click", {island},
                                        anno::assets::island::GroundTextures{},
                                        std::move(anlagen), render::kNoLift);
    REQUIRE(scene->island_lists(0).other.size() == 2);
    REQUIRE(!scene->layouts[0].empty());
    const auto [ox, oy] = scene->layouts[0][0].offset;
    const auto [ax, ay] = render::tile_top2(9, 9, 0);
    app::PointerFrame pf;
    pf.scene = scene;
    pf.map.x0 = ox + ax;
    pf.map.y0 = oy + ay - 90;
    pf.map.scale = 2.0;
    pf.drawable_w = 6;
    pf.drawable_h = 2;
    CHECK(app::pick_object_pixel(pf, 0, 0, 0) == sim::TileXY{104, 204});
    CHECK(app::pick_object_pixel(pf, 3, 1, 0) == sim::TileXY{105, 205});
    CHECK_FALSE(app::pick_object_pixel(pf, 4, 0, 0));
    CHECK_FALSE(app::pick_object_pixel(pf, -1, 0, 0));
}

TEST_CASE("ghost suppression: hides flag-0x20 trees, preserves flag-0x10 rock under flag-0x10 "
          "mine, and restores on cancel") {
    constexpr std::uint16_t kTree = 70;
    constexpr std::uint16_t kTreeMature = 71;
    constexpr std::uint16_t kGrass = 72;
    constexpr std::uint16_t kRoad = 80;
    constexpr std::uint16_t kPlaza2x2 = 81;
    constexpr std::uint16_t kFence = 82;
    constexpr std::uint16_t kCrop = 83;
    constexpr std::uint16_t kRock = 150;
    constexpr std::uint16_t kHouse = 501;
    constexpr std::uint16_t kMine = 601;

    auto add_str_rec = [](anno::formats::figuren::Entry& e, std::string_view tag,
                          std::string_view val,
                          std::vector<std::vector<std::uint8_t>>& storage) {
        storage.emplace_back(val.begin(), val.end());
        anno::formats::chunk::Chunk rec;
        for (std::size_t i = 0; i < tag.size() && i < rec.name_field.size(); ++i) {
            rec.name_field[i] = static_cast<std::uint8_t>(tag[i]);
        }
        rec.payload = storage.back();
        e.records.push_back(rec);
    };

    auto backing = std::make_shared<std::vector<std::vector<std::uint8_t>>>();
    std::vector<std::vector<std::uint8_t>> str_backing;
    str_backing.reserve(24);
    std::vector<std::uint8_t> h_tree, h_tree_m, h_grass, h_road, h_plaza, h_fence, h_crop,
        h_rock, h_house, h_mine;
    anno::formats::anlagen::AnlagenFile anlagen;
    anlagen.entries.push_back(make_anlagen_entry(kTree, h_tree, 1, 1, 0x0029));
    add_str_rec(anlagen.entries.back(), "PRODTYPE", "ROHSTWACHS", str_backing);
    anlagen.entries.push_back(make_anlagen_entry(kTreeMature, h_tree_m, 1, 1, 0x0029));
    add_str_rec(anlagen.entries.back(), "PRODTYPE", "ROHSTOFF", str_backing);
    add_str_rec(anlagen.entries.back(), "WARE", "BAUM", str_backing);
    anlagen.entries.push_back(make_anlagen_entry(kGrass, h_grass, 1, 1, 0x0029));
    add_str_rec(anlagen.entries.back(), "PRODTYPE", "ROHSTOFF", str_backing);
    add_str_rec(anlagen.entries.back(), "WARE", "GRAS", str_backing);
    anlagen.entries.push_back(make_anlagen_entry(kRoad, h_road, 1, 1, 0x4106));
    add_str_rec(anlagen.entries.back(), "PRODTYPE", "STRASSE", str_backing);
    anlagen.entries.push_back(make_anlagen_entry(kPlaza2x2, h_plaza, 2, 2, 0x0000));
    add_str_rec(anlagen.entries.back(), "PRODTYPE", "PLATZ", str_backing);
    anlagen.entries.push_back(make_anlagen_entry(kFence, h_fence, 1, 1, 0x0000));
    add_str_rec(anlagen.entries.back(), "PRODTYPE", "ZAUN", str_backing);
    anlagen.entries.push_back(make_anlagen_entry(kCrop, h_crop, 1, 1, 0x0029));
    add_str_rec(anlagen.entries.back(), "PRODTYPE", "ROHSTOFF", str_backing);
    add_str_rec(anlagen.entries.back(), "WARE", "GETREIDE", str_backing);
    anlagen.entries.push_back(make_anlagen_entry(kRock, h_rock, 1, 1, 0x8018));
    anlagen.entries.push_back(make_anlagen_entry(kHouse, h_house, 2, 2, 0x0000));
    add_str_rec(anlagen.entries.back(), "PRODTYPE", "PIONIER", str_backing);
    anlagen.entries.push_back(make_anlagen_entry(kMine, h_mine, 2, 2, 0x0010));

    backing->push_back(std::vector<std::uint8_t>(64, 0));
    backing->push_back(make_gelaende_payload(
        0, 0, 20, 20,
        {{kTree, 4, 4},
         {kGrass, 6, 4},
         {kRock, 5, 4},
         {kTree, 7, 7},
         {kRoad, 4, 5},
         {kFence, 5, 5},
         {kCrop, 6, 5},
         {kPlaza2x2, 10, 10},
         {kHouse, 12, 10}}));
    anno::formats::insel::Island island;
    island.head = (*backing)[0];
    island.number = 1;
    island.x = 1000;
    island.y = 400;
    island.width = 20;
    island.height = 20;
    anno::formats::chunk::Chunk gel;
    gel.name_field = {'G', 'E', 'L', 'A', 'E', 'N', 'D', 'E', 0, 0, 0, 0};
    gel.payload = (*backing)[1];
    island.records.push_back(gel);

    auto scene = anno::render::Scene::create(
        "ghost2-suppress", {island}, anno::assets::island::GroundTextures{}, std::move(anlagen),
        anno::render::kHeightLift, backing);
    REQUIRE(scene->island_lists(0).other.size() == 9);

    // Demolish preview over tree, grass, rock, road, fence, crop: hides tree, road, fence, crop;
    // preserves grass and rock.
    const auto drag = app::demolition_preview_cover(4, 4, 7, 6);
    const auto hidden = app::collect_suppressed_object_indices(*scene, 0, {&drag, 1});
    REQUIRE(hidden.size() == 4);
    auto has_anlage = [&](const std::vector<std::size_t>& idxs, std::uint16_t a) {
        return std::any_of(idxs.begin(), idxs.end(), [&](std::size_t idx) {
            return scene->island_lists(0).other[idx].first.anlage == a;
        });
    };
    CHECK(has_anlage(hidden, kTree));
    CHECK(has_anlage(hidden, kRoad));
    CHECK(has_anlage(hidden, kFence));
    CHECK(has_anlage(hidden, kCrop));
    CHECK_FALSE(has_anlage(hidden, kGrass));
    CHECK_FALSE(has_anlage(hidden, kRock));

    // Demolish preview touching the far corner (11, 11) of a 2x2 plaza hides the 2x2 plaza;
    // covering a real house (12..14, 10..12) NEVER hides the house.
    const auto plaza_corner = app::demolition_preview_cover(11, 11, 14, 12);
    const auto hidden_plaza = app::collect_suppressed_object_indices(*scene, 0, {&plaza_corner, 1});
    REQUIRE(hidden_plaza.size() == 1);
    CHECK(scene->island_lists(0).other[hidden_plaza[0]].first.anlage == kPlaza2x2);

    // Non-0x10 house at (4, 4) hides the covered tree at (4, 4), leaves outside tree (7, 7), and
    // leaves non-0x20 rock at (5, 4).
    const auto house_cover = app::cover_of(scene->anlagen, kHouse, 4, 4, 0);
    REQUIRE(house_cover);
    const std::vector<app::Cover> house_covers{*house_cover};
    const auto suppressed_house = app::collect_suppressed_object_indices(*scene, 0, house_covers);
    REQUIRE(suppressed_house.size() == 1);
    CHECK(scene->island_lists(0).other[suppressed_house[0]].first.anlage == kTree);
    CHECK(scene->island_lists(0).other[suppressed_house[0]].first.x == 4);

    // Flag-0x10 mine covering (4, 4)..(5, 5): tree at (4, 4) hides, flag-0x10 rock at (5, 4) stays!
    const auto mine_cover = app::cover_of(scene->anlagen, kMine, 4, 4, 0);
    REQUIRE(mine_cover);
    CHECK(mine_cover->overlay);
    const std::vector<app::Cover> mine_covers{*mine_cover};
    const auto suppressed_mine = app::collect_suppressed_object_indices(*scene, 0, mine_covers);
    REQUIRE(suppressed_mine.size() == 1);
    CHECK(scene->island_lists(0).other[suppressed_mine[0]].first.anlage == kTree);

    // Negative island-relative origin clips cleanly without uint16 underflow.
    const auto edge_cover = app::cover_of(scene->anlagen, kHouse, -1, -1, 0);
    REQUIRE(edge_cover);
    CHECK(app::collect_suppressed_object_indices(*scene, 0,
                                                 std::span<const app::Cover>(&*edge_cover, 1))
              .empty());

    // Cancel / empty covers: nothing suppressed (objects immediately restored).
    CHECK(app::collect_suppressed_object_indices(*scene, 0, {}).empty());
}

TEST_CASE("occupied blocking outline (ADAPTATION): outlines blocking building footprint when "
          "refused Occupied") {
    sim::TypeRegistry::Builder b;
    sim::BuildingType kontor;
    kontor.id = sim::TypeId{1302};
    kontor.width = 4;
    kontor.height = 4;
    b.add(kontor);
    sim::BuildingType hall;
    hall.id = sim::TypeId{777};
    hall.width = 3;
    hall.height = 2;
    b.add(hall);
    auto reg = b.build();
    REQUIRE(reg.ok());

    const std::vector<app::SceneBuilding> buildings{
        {1, 1302, 10, 10, 0, 16}, // world (1010..1013, 410..413)
        {1, 777, 30, 30, 1, 16},  // odd rotation -> 2x3 at world (1030..1031, 430..432)
    };
    // Target 3x3 at (1008..1010, 408..410) clips corner (1010, 410) of 4x4 Kontor.
    app::BlockingQuery q;
    q.target = {1008, 408, 3, 3};
    q.island_x0 = 1000;
    q.island_y0 = 400;
    q.buildings = buildings;
    q.registry = reg.value().get();

    const auto boxes = app::occupied_blocking_boxes(q);
    REQUIRE(boxes.size() == 1);
    CHECK(boxes[0].x0 == 1010);
    CHECK(boxes[0].y0 == 410);
    CHECK(boxes[0].w == 4);
    CHECK(boxes[0].h == 4);
    const auto edges = app::blocking_footprint_outline(boxes);
    CHECK(edges.size() == 16); // 4x4 perimeter

    // Overlap with rotated non-square building swaps w and h (2 wide x 3 high).
    q.target = {1031, 432, 1, 1};
    const auto odd_boxes = app::occupied_blocking_boxes(q);
    REQUIRE(odd_boxes.size() == 1);
    CHECK(odd_boxes[0].w == 2);
    CHECK(odd_boxes[0].h == 3);

    // Clear target overlaps nothing.
    q.target = {1020, 420, 2, 2};
    CHECK(app::occupied_blocking_boxes(q).empty());
}

TEST_CASE(
    "ghost suppression, road path: hides only overlappable objects on the path's tiles, never "
    "a rock, never an object beside the path (ROAD-GHOST-RCA-1)") {
    // Owner, 2026-11-29: "make sure rocks and bushes dont disappear". A road ghost (and the held
    // release, which keeps the same patch) hides only flag-0x20 objects on its own tiles, as every
    // ghost does (the original draws the ghost tile instead of the real one, AnnoWelt
    // ): a rock (no 0x20) on the path stays, a bush beside it stays.
    constexpr std::uint16_t kBush = 72;  // ROHSTOFF-like, flag 0x29
    constexpr std::uint16_t kRock = 150; // FELSEN, 0x8018: no 0x20
    constexpr std::uint16_t kRoad = 2520;

    auto backing = std::make_shared<std::vector<std::vector<std::uint8_t>>>();
    std::vector<std::uint8_t> h_bush, h_rock, h_road;
    anno::formats::anlagen::AnlagenFile anlagen;
    anlagen.entries.push_back(make_anlagen_entry(kBush, h_bush, 1, 1, 0x0029));
    anlagen.entries.push_back(make_anlagen_entry(kRock, h_rock, 1, 1, 0x8018));
    anlagen.entries.push_back(make_anlagen_entry(kRoad, h_road, 1, 1, 0x4186));

    backing->push_back(std::vector<std::uint8_t>(64, 0));
    // The path runs along y = 4 from x = 3 to x = 6: a bush on it at (4, 4), a rock on it at
    // (5, 4), a bush beside it at (5, 5) and one at (7, 4) past its end.
    backing->push_back(make_gelaende_payload(
        0, 0, 20, 20, {{kBush, 4, 4}, {kRock, 5, 4}, {kBush, 5, 5}, {kBush, 7, 4}}));
    anno::formats::insel::Island island;
    island.head = (*backing)[0];
    island.number = 1;
    island.x = 1000;
    island.y = 400;
    island.width = 20;
    island.height = 20;
    anno::formats::chunk::Chunk gel;
    gel.name_field = {'G', 'E', 'L', 'A', 'E', 'N', 'D', 'E', 0, 0, 0, 0};
    gel.payload = (*backing)[1];
    island.records.push_back(gel);

    auto scene = anno::render::Scene::create(
        "road-suppress", {island}, anno::assets::island::GroundTextures{}, std::move(anlagen),
        anno::render::kHeightLift, backing);
    REQUIRE(scene->island_lists(0).other.size() == 4);

    std::vector<app::Cover> covers;
    for (std::int64_t x = 3; x <= 6; ++x) {
        const auto c = app::cover_of(scene->anlagen, kRoad, x, 4, 0);
        REQUIRE(c);
        covers.push_back(*c);
    }
    const auto hidden = app::collect_suppressed_object_indices(*scene, 0, covers);
    REQUIRE(hidden.size() == 1); // only the bush on the path
    const auto& obj = scene->island_lists(0).other[hidden[0]].first;
    CHECK(obj.anlage == kBush);
    CHECK(obj.x == 4);
    CHECK(obj.y == 4);

    // In-place upgrade preview (`replace_any = true`) hides non-0x20 buildings/rocks underneath too.
    app::Cover upgrade_cover{5, 4, 6, 5, false, false, true};
    const auto hidden_upgrade = app::collect_suppressed_object_indices(*scene, 0, {&upgrade_cover, 1});
    REQUIRE(hidden_upgrade.size() == 1);
    CHECK(scene->island_lists(0).other[hidden_upgrade[0]].first.anlage == kRock);
}

TEST_CASE("playtest_fixes: trees_only 2-tile halo hides mature, sapling & withered trees while preserving grass, crops, rocks & buildings") {
    constexpr std::uint16_t kSapling = 104;
    constexpr std::uint16_t kMature = 105;
    constexpr std::uint16_t kWithered = 107; // ROHSTDUERR -> base id-2 = 105 (BAUM)
    constexpr std::uint16_t kGrass = 101;
    constexpr std::uint16_t kCrop = 713;
    constexpr std::uint16_t kRock = 150;

    auto add_str_rec = [](anno::formats::figuren::Entry& e, std::string_view tag,
                          std::string_view val,
                          std::vector<std::vector<std::uint8_t>>& storage) {
        storage.emplace_back(val.begin(), val.end());
        anno::formats::chunk::Chunk rec;
        for (std::size_t i = 0; i < tag.size() && i < rec.name_field.size(); ++i) {
            rec.name_field[i] = static_cast<std::uint8_t>(tag[i]);
        }
        rec.payload = storage.back();
        e.records.push_back(rec);
    };

    auto backing = std::make_shared<std::vector<std::vector<std::uint8_t>>>();
    std::vector<std::vector<std::uint8_t>> str_backing;
    str_backing.reserve(24);
    std::vector<std::uint8_t> h_sap, h_mat, h_with, h_grass, h_crop, h_rock;
    anno::formats::anlagen::AnlagenFile anlagen;
    anlagen.entries.push_back(make_anlagen_entry(kSapling, h_sap, 1, 1, 0x0029));
    add_str_rec(anlagen.entries.back(), "PRODTYPE", "ROHSTWACHS", str_backing);
    add_str_rec(anlagen.entries.back(), "WARE", "UNUSED", str_backing);
    anlagen.entries.push_back(make_anlagen_entry(kMature, h_mat, 1, 1, 0x0029));
    add_str_rec(anlagen.entries.back(), "PRODTYPE", "ROHSTOFF", str_backing);
    add_str_rec(anlagen.entries.back(), "WARE", "BAUM", str_backing);
    anlagen.entries.push_back(make_anlagen_entry(kWithered, h_with, 1, 1, 0x0029));
    add_str_rec(anlagen.entries.back(), "PRODTYPE", "ROHSTDUERR", str_backing);
    add_str_rec(anlagen.entries.back(), "WARE", "UNUSED", str_backing);
    anlagen.entries.push_back(make_anlagen_entry(kGrass, h_grass, 1, 1, 0x0029));
    add_str_rec(anlagen.entries.back(), "PRODTYPE", "ROHSTOFF", str_backing);
    add_str_rec(anlagen.entries.back(), "WARE", "GRAS", str_backing);
    anlagen.entries.push_back(make_anlagen_entry(kCrop, h_crop, 1, 1, 0x0029));
    add_str_rec(anlagen.entries.back(), "PRODTYPE", "ROHSTOFF", str_backing);
    add_str_rec(anlagen.entries.back(), "WARE", "GETREIDE", str_backing);
    anlagen.entries.push_back(make_anlagen_entry(kRock, h_rock, 1, 1, 0x8018));

    backing->push_back(std::vector<std::uint8_t>(64, 0));
    backing->push_back(make_gelaende_payload(
        0, 0, 20, 20,
        {{kSapling, 4, 4},
         {kMature, 6, 5},
         {kWithered, 5, 7},
         {kGrass, 5, 4},
         {kCrop, 6, 6},
         {kRock, 4, 6},
         {kMature, 11, 11}}));
    anno::formats::insel::Island island;
    island.head = (*backing)[0];
    island.number = 1;
    island.x = 1000;
    island.y = 400;
    island.width = 20;
    island.height = 20;
    anno::formats::chunk::Chunk gel;
    gel.name_field = {'G', 'E', 'L', 'A', 'E', 'N', 'D', 'E', 0, 0, 0, 0};
    gel.payload = (*backing)[1];
    island.records.push_back(gel);

    auto scene = anno::render::Scene::create(
        "tree-halo", {island}, anno::assets::island::GroundTextures{}, std::move(anlagen),
        anno::render::kHeightLift, backing);
    REQUIRE(scene->island_lists(0).other.size() == 7);

    // 2-tile Chebyshev halo around a 1x1 hovered tile at (5, 5) -> [3, 8) x [3, 8), trees_only=true.
    app::Cover halo{3, 3, 8, 8, false, /*trees_only=*/true, false, false};
    const auto hidden = app::collect_suppressed_object_indices(*scene, 0, {&halo, 1});
    REQUIRE(hidden.size() == 3);
    std::vector<std::uint16_t> ids;
    for (std::size_t idx : hidden) {
        ids.push_back(scene->island_lists(0).other[idx].first.anlage);
    }
    std::sort(ids.begin(), ids.end());
    CHECK(ids == std::vector<std::uint16_t>{kSapling, kMature, kWithered});
}
