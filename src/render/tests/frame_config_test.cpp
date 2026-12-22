// Tests of the viewer/bench_frame shared configuration (ZOOM-SMOOTH-1 step 1, review
// finding B1) and the chunk memory budget (ZOOM-SMOOTH-1b steps 2 and 6): no GPU and no game
// files.
#include <memory>
#include <vector>

#include <doctest/doctest.h>

#include <anno/assets/island.hpp>
#include <anno/formats/anlagen.hpp>
#include <anno/formats/insel.hpp>
#include <anno/render/frame.hpp>
#include <anno/render/scene.hpp>

namespace render = anno::render;

TEST_CASE("river playback changes speed continuously without affecting the sea clock") {
    render::RiverClock clock;
    CHECK(clock.advance(40000, 1.0F) == 40000);
    CHECK(clock.advance(40000, 2.0F) == 40000);
    CHECK(clock.advance(40250, 2.0F) == 40500);
    for (std::uint64_t t = 40251; t <= 40254; ++t) {
        (void)clock.advance(t, 0.25F);
    }
    CHECK(clock.advance(40254, 1.0F) == 40501);
    CHECK(clock.advance(0, 1.0F) == 0);
}

namespace {
std::shared_ptr<render::Scene> empty_scene() {
    return std::make_shared<render::Scene>(
        "frame_config_test", std::vector<anno::formats::insel::Island>{},
        anno::assets::island::GroundTextures{}, anno::formats::anlagen::AnlagenFile{},
        render::kHeightLift);
}
} // namespace

TEST_CASE("chunk_worker_threads: three quarters of the cores, floored at 1") {
    CHECK(render::chunk_worker_threads(1) == 1);
    CHECK(render::chunk_worker_threads(2) == 1);
    CHECK(render::chunk_worker_threads(4) == 3);
    CHECK(render::chunk_worker_threads(8) == 6);
    CHECK(render::chunk_worker_threads(16) == 12);
    CHECK(render::chunk_worker_threads(0) == 1);
}

TEST_CASE("camera prefetch changes adjacent group priority when the wheel reverses") {
    const auto scene = empty_scene();
    render::FrameRenderer fr(1, false);
    const render::Rect view{-120, -90, 800, 600};
    fr.zoom_anchor = std::pair{23.0, 60.0};
    for (const int direction : {-1, 1, -1}) {
        fr.zoom_direction = direction;
        fr.update_chunks(scene, view, 1);
        const auto& adjacent = fr.adjacent_keys();
        REQUIRE_FALSE(adjacent.empty());
        const std::size_t preferred = direction < 0 ? 2 : 0;
        CHECK(std::get<0>(adjacent.front()) == preferred);
        CHECK(std::get<0>(adjacent.back()) == 2 - preferred);
        bool opposite = false;
        for (const auto& k : adjacent) {
            if (std::get<0>(k) != preferred) {
                opposite = true;
            } else {
                CHECK_FALSE(opposite);
            }
        }
    }
}

TEST_CASE("zoom forecast prioritizes projected views and deduplicates visible and pan chunks") {
    const auto scene = empty_scene();
    render::FrameRenderer fr(1, false);
    constexpr int k = render::kChunk;
    const render::Rect view{0, 0, 2 * k, k};
    fr.zoom_anchor = std::pair{0.0, 0.0};
    fr.zoom_direction = -1;
    fr.zoom_ring_enabled = true;
    fr.update_chunks(scene, view, 0);
    const auto margin = fr.margin_keys();
    const auto adjacent = fr.adjacent_keys();
    const auto ring = fr.ring_keys();
    REQUIRE_FALSE(ring.empty());

    // The first projected grid skips a level and clips one pixel of chunk -1.
    // The widening current grid adds only chunk 3 after visible 0,1 and margin 2.
    fr.zoom_views = {{2, {-1, 0, k + 1, k}},
                     {0, {0, 0, 3 * k + 1, k}},
                     {2, {0, 0, k + 1, k}},
                     {1, render::chunk_rect(0, 0)}};
    fr.update_chunks(scene, view, 0);
    const std::vector<render::ChunkKey> forecast{
        {2, 0, 0}, {2, -1, 0}, {0, 3, 0}, {2, 1, 0}, {1, 0, 0}};
    CHECK(fr.adjacent_keys() == forecast);
    CHECK(fr.margin_keys() == margin);
    CHECK(fr.ring_keys().empty());

    fr.zoom_views.clear();
    fr.update_chunks(scene, view, 0);
    CHECK(fr.adjacent_keys() == adjacent);
    CHECK(fr.ring_keys() == ring);
}

TEST_CASE("apply_frame_config: sets prewarm_far_levels, resident_level_chunks and budget, "
          "nothing else") {
    render::FrameRenderer fr(1, false);
    const std::size_t spare_before = fr.spare_chunks;
    render::FrameConfig cfg;
    cfg.prewarm_far_levels = true;
    cfg.resident_level_chunks = 128;
    cfg.budget.total_bytes = 123;
    render::apply_frame_config(fr, cfg);
    CHECK(fr.prewarm_far_levels == true);
    CHECK(fr.resident_level_chunks == 128);
    CHECK(fr.budget.total_bytes == 123);
    CHECK(fr.spare_chunks == spare_before);

    // A caller that only wants the library defaults gets FrameRenderer's own, not 0/false by
    // omission (apply_frame_config is one assignment per field, not a partial merge).
    render::apply_frame_config(fr, {});
    CHECK(fr.prewarm_far_levels == false);
    CHECK(fr.resident_level_chunks == 16);
    CHECK(fr.budget.total_bytes == 0);
}

TEST_CASE("default_chunk_budget: discrete/integrated/software, floored and capped "
          "(ZOOM-SMOOTH-1b step 2)") {
    constexpr std::uint64_t kGiB = std::uint64_t{1} << 30;
    constexpr std::uint64_t kMiB = std::uint64_t{1} << 20;
    // Discrete ignores system RAM.
    CHECK(render::default_chunk_budget(render::ChunkBudgetAdapter::Discrete, 0).total_bytes ==
          4 * kGiB);
    CHECK(render::default_chunk_budget(render::ChunkBudgetAdapter::Discrete, 1024 * kGiB)
              .total_bytes == 4 * kGiB);
    // Integrated/unknown is an eighth of system RAM, floored and capped.
    CHECK(render::default_chunk_budget(render::ChunkBudgetAdapter::IntegratedOrUnknown, 0)
              .total_bytes == 256 * kMiB); // unknown RAM: the floor
    CHECK(render::default_chunk_budget(render::ChunkBudgetAdapter::IntegratedOrUnknown,
                                       16 * kGiB)
              .total_bytes == 2 * kGiB); // an eighth of 16 GiB is 2 GiB: the cap, not over it
    CHECK(render::default_chunk_budget(render::ChunkBudgetAdapter::IntegratedOrUnknown, 8 * kGiB)
              .total_bytes == 1 * kGiB); // an eighth of 8 GiB, between the floor and the cap
    // Software gets the floor alone, regardless of RAM.
    CHECK(render::default_chunk_budget(render::ChunkBudgetAdapter::Software, 1024 * kGiB)
              .total_bytes == 256 * kMiB);
}

TEST_CASE("cache_bytes stays equal to cached_bytes (the O(n) sum) through inserts and "
          "replacements (ZOOM-SMOOTH-1b step 2)") {
    render::FrameRenderer fr(1, false);
    CHECK(fr.cache_bytes() == 0);
    CHECK(fr.cache_bytes() == fr.cached_bytes());
    auto make = [](std::size_t pixels) {
        render::Chunk c;
        c.ground.assign(pixels, 0);
        return c;
    };
    fr.insert_chunk({0, 0, 0}, make(1000));
    CHECK(fr.cache_bytes() == fr.cached_bytes());
    CHECK(fr.cache_bytes() > 0);
    fr.insert_chunk({0, 1, 0}, make(2000));
    CHECK(fr.cache_bytes() == fr.cached_bytes());
    // A replacement at the same key changes the total by the new chunk's size, not by adding to
    // the old one's.
    const std::size_t before_replace = fr.cache_bytes();
    fr.insert_chunk({0, 0, 0}, make(500));
    CHECK(fr.cache_bytes() == fr.cached_bytes());
    CHECK(fr.cache_bytes() < before_replace);
}

TEST_CASE("trim rate-limits eviction to max_evict_bytes_per_frame, spread over several frames "
          "(ZOOM-SMOOTH-1b step 6)") {
    const auto scene = empty_scene();
    render::FrameRenderer frames(1, false);
    frames.set_workers(std::make_unique<render::ChunkWorkers>(1));
    constexpr std::size_t kChunkSize = 2 * 1024 * 1024; // ~2 MiB of ground pixels each
    constexpr std::size_t kPixels = kChunkSize / sizeof(std::uint32_t);
    for (int i = 0; i < 10; ++i) {
        render::Chunk c;
        c.ground.assign(kPixels, 0);
        frames.insert_chunk({0, i, 0}, std::move(c));
    }
    const std::size_t total_inserted = frames.cache_bytes();
    REQUIRE(total_inserted >= 10 * kChunkSize);
    frames.budget.total_bytes = 5 * kChunkSize;
    frames.budget.high_watermark = 1.0; // evict as soon as strictly over total_bytes
    frames.budget.low_watermark = 0.0;  // without the per-frame cap, one call would evict
                                        // everything down to (near) 0
    frames.budget.max_evict_bytes_per_frame = kChunkSize; // about one chunk per trim() call
    // Far from any of the ten inserted keys: none of them are visible or kept.
    const render::Rect away{-200000, -200000, 1, 1};
    frames.update_chunks(scene, away, 0);
    const std::size_t after_one = frames.cache_bytes();
    CHECK(after_one < total_inserted);                  // something was evicted
    CHECK(after_one > total_inserted - 2 * kChunkSize); // but not everything in one call
    frames.update_chunks(scene, away, 0);
    CHECK(frames.cache_bytes() < after_one); // a later frame evicts more of the overshoot
}

TEST_CASE("zoom_anchor_at: cam + screen-pixel offset over scale, both axes") {
    CHECK(render::zoom_anchor_at(100.0, 200.0, 0.0, 0.0, 2.0) == std::pair{100.0, 200.0});
    CHECK(render::zoom_anchor_at(100.0, 200.0, 20.0, -10.0, 2.0) == std::pair{110.0, 195.0});
    CHECK(render::zoom_anchor_at(0.0, 0.0, 50.0, 30.0, 0.5) == std::pair{100.0, 60.0});
}

TEST_CASE("CPU FrameRenderer: shipyard water highlights clip above sea level and sit beneath objects") {
    const auto scene = empty_scene();
    render::FrameRenderer fr(1, false);
    const std::size_t grp = 1; // tile 42x21
    const int raise = render::ZoomLevels::original().lift_scaled(scene->lift, render::kSeaLevel, 1, grp);
    // Tile (10, 10) center: sx = 0, sy = 21 * 21 / 2 - raise = 220 - raise
    const int cy = static_cast<int>(std::lround(21.0 * 10.5 - static_cast<double>(raise)));
    const render::Rect view{-64, cy - 32, 128, 64};

    // Synthetic chunk covering view: dark blue sea ground, one high-terrain pixel (dx=-4), and
    // one opaque red foreground object pixel (dx=+4) inside tile (10, 10)'s diamond!
    for (int ccy = -1; ccy <= 1; ++ccy) {
        for (int ccx = -1; ccx <= 1; ++ccx) {
            render::Chunk c;
            const std::size_t n = static_cast<std::size_t>(render::kChunk * render::kChunk);
            c.ground.assign(n, 0x00102030u);
            c.terrain.assign(n, 0xFFFFu);
            c.objects.assign(n, render::Px{0, 0, 0, 0});
            const int x0 = ccx * render::kChunk;
            const int y0 = ccy * render::kChunk;
            auto put_in = [&](int sx, int sy, auto fn) {
                if (sx >= x0 && sx < x0 + render::kChunk && sy >= y0 && sy < y0 + render::kChunk) {
                    const std::size_t i =
                        static_cast<std::size_t>(sy - y0) * render::kChunk + static_cast<std::size_t>(sx - x0);
                    fn(i);
                }
            };
            put_in(-4, cy, [&](std::size_t i) { c.terrain[i] = 3072u; }); // dry land above sea level
            put_in(4, cy, [&](std::size_t i) { c.objects[i] = render::Px{240, 20, 20, 255}; }); // foreground roof
            fr.insert_chunk({grp, ccx, ccy}, std::move(c));
        }
    }

    std::vector<std::uint32_t> fb(static_cast<std::size_t>(view.w * view.h), 0u);
    const std::array<render::WaterHighlightTile, 1> hl = {{{10, 10}}};
    fr.set_water_highlights(hl);
    (void)fr.render(*scene, view, grp, 0, render::WaterStyle::Original, fb.data());

    auto px_at = [&](int sx, int sy) -> std::uint32_t {
        return fb[static_cast<std::size_t>(sy - view.y) * static_cast<std::size_t>(view.w) +
                  static_cast<std::size_t>(sx - view.x)];
    };
    // Center of tile (10,10): sea pixel tinted bright cyan (blue & green boosted significantly)
    const std::uint32_t center_px = px_at(0, cy);
    CHECK(((center_px >> 8) & 0xFFu) > 80u);
    CHECK((center_px & 0xFFu) > 100u);
    // Dry land pixel (sx=-4, terrain=3072 > 2112): NOT tinted cyan (stays base 0x102030)
    CHECK(px_at(-4, cy) == 0x00102030u);
    // Foreground roof object pixel (sx=+4): 100% opaque red ON TOP of cyan highlight!
    CHECK(px_at(4, cy) == 0x00F01414u);
}
