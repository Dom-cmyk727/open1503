// GPU ground (ChunkBuilder::GpuGround, ground_list.hpp): the ground, terrain and sea field
// planes the GPU builds from a worker's GpuGround chunk (tile list, and the CPU field of the
// river box) against the CPU's (GpuList build) for every chunk with an island of the corpus
// scenes at every built group, and the river box against the CPU's river content (flag bit 1,
// the flow lattice, and any field change the fall and bed masks make, which the field
// comparison sees).
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <doctest/doctest.h>

#include <anno/render/frame.hpp>
#include <anno/render/gpu.hpp>
#include <anno/render/ground_list.hpp>
#include <anno/render/scene.hpp>
#include <anno/test/game_dir.hpp>

#include "corpus_scene.hpp"

namespace render = anno::render;
namespace gpu = anno::render::gpu;
using render::Rect;

namespace {

std::optional<gpu::Context> ground_device_or_skip() {
    auto ctx = gpu::headless_context();
    if (ctx) {
        return std::move(ctx).value();
    }
    if (std::getenv("ANNO_REQUIRE_GPU") != nullptr) {
        FAIL("no GPU device (ANNO_REQUIRE_GPU is set): " << ctx.error());
    }
    MESSAGE("skipping: no GPU device: " << ctx.error());
    return std::nullopt;
}

struct Tally {
    std::size_t chunks = 0, eligible = 0, river_content_missed = 0;
    std::size_t pixels = 0, ground = 0, terrain_off1 = 0, terrain_far = 0, field_off1 = 0,
                field_far = 0, field_class = 0;
};

/// Counts the differences of one chunk's GPU planes against the CPU's.
void compare(const render::Chunk& cpu, const render::Chunk& got, Tally& t) {
    const std::size_t n = std::size_t{render::kChunk} * render::kChunk;
    REQUIRE(cpu.ground.size() == n);
    REQUIRE(got.ground.size() == n);
    REQUIRE(cpu.terrain.size() == n);
    REQUIRE(got.terrain.size() == n);
    REQUIRE(cpu.field.size() == n * 4);
    REQUIRE(got.field.size() == n * 4);
    t.pixels += n;
    for (std::size_t i = 0; i < n; ++i) {
        t.ground += cpu.ground[i] != got.ground[i] ? 1U : 0U;
        const int dt = std::abs(int{cpu.terrain[i]} - int{got.terrain[i]});
        t.terrain_off1 += dt == 1 ? 1U : 0U;
        t.terrain_far += dt > 1 ? 1U : 0U;
        int df = 0;
        for (std::size_t k = 0; k < 4; ++k) {
            df = std::max(df, std::abs(int{cpu.field[i * 4 + k]} - int{got.field[i * 4 + k]}));
        }
        t.field_off1 += df == 1 ? 1U : 0U;
        t.field_far += df > 1 ? 1U : 0U;
        // A class flip: water against no water, or original water against enhanced.
        const bool wc = cpu.field[i * 4] != 0, wg = got.field[i * 4] != 0;
        const bool oc = (cpu.field[i * 4 + 3] & 1U) != 0, og = (got.field[i * 4 + 3] & 1U) != 0;
        t.field_class += wc != wg || oc != og ? 1U : 0U;
    }
}

} // namespace

TEST_CASE("GPU ground planes equal the CPU's and the river check never misses (game files)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    auto ctx = ground_device_or_skip();
    if (!ctx) {
        return;
    }
    MESSAGE("adapter: " << ctx->name);
    const render::test::Game game(*dir);
    const std::size_t threads = std::max(2U, std::thread::hardware_concurrency());
    for (const auto& sf : render::test::kScenes) {
        const auto loaded = game.scene(*dir / sf.path);
        auto frame = gpu::GpuFrame::create(*ctx, WGPUTextureFormat_RGBA8Unorm);
        REQUIRE(frame);
        auto& g = *frame.value();
        Tally t, worst;
        for (std::size_t group = 0; group < render::kGroups; ++group) {
            std::vector<std::pair<int, int>> keys;
            for (const auto& key : render::test::busy_chunks(*loaded, group)) {
                const Rect rect = render::chunk_rect(key.first, key.second);
                bool island = false;
                for (const auto& p : loaded->layouts[group]) {
                    island = island || p.bounds.intersect(rect).has_value();
                }
                if (island) {
                    keys.push_back(key);
                }
            }
            // The CPU chunks a batch at a time on every core (the field is the slow part).
            for (std::size_t b0 = 0; b0 < keys.size(); b0 += threads) {
                const std::size_t b1 = std::min(keys.size(), b0 + threads);
                std::vector<render::Chunk> cpu(b1 - b0), gg(b1 - b0);
                std::vector<std::thread> pool;
                for (std::size_t k = b0; k < b1; ++k) {
                    pool.emplace_back([&, k] {
                        render::ChunkBuildOptions o;
                        o.ships = false;
                        o.builder = render::ChunkBuilder::GpuList;
                        cpu[k - b0] =
                            render::render_chunk(*loaded, group, keys[k].first, keys[k].second, o);
                        // The worker's GpuGround chunk: tile list, river box and its field.
                        o.builder = render::ChunkBuilder::GpuGround;
                        gg[k - b0] =
                            render::render_chunk(*loaded, group, keys[k].first, keys[k].second, o);
                    });
                }
                for (auto& th : pool) {
                    th.join();
                }
                for (std::size_t k = b0; k < b1; ++k) {
                    const Rect rect = render::chunk_rect(keys[k].first, keys[k].second);
                    const render::Chunk& c = cpu[k - b0];
                    ++t.chunks;
                    std::size_t river_px = 0;
                    for (std::size_t i = 3; i < c.field.size(); i += 4) {
                        river_px += (c.field[i] & 2U) != 0 ? 1U : 0U;
                    }
                    const bool river = river_px > 0 || !c.flow.empty() || c.flow_pending();
                    REQUIRE(gg[k - b0].ground_list);
                    const render::GroundList& list = *gg[k - b0].ground_list;
                    if (list.river_box) {
                        ++t.eligible; // counts the river chunks here
                    } else if (river) {
                        ++t.river_content_missed;
                        INFO(sf.name << " group " << group << " chunk " << keys[k].first << ", "
                                     << keys[k].second << " has river content");
                        CHECK(!river);
                    }
                    // The flow lattice comes from the same CPU code (a partial probe).
                    CHECK(gg[k - b0].flow.empty() == c.flow.empty());
                    const auto got = g.build_ground_planes(*loaded, list);
                    REQUIRE(got);
                    std::size_t got_river_px = 0;
                    for (std::size_t i = 3; i < got->field.size(); i += 4) {
                        got_river_px += (got->field[i] & 2U) != 0 ? 1U : 0U;
                    }
                    if (got_river_px != river_px) {
                        ++t.river_content_missed;
                        INFO(sf.name << " group " << group << " chunk " << keys[k].first << ", "
                                     << keys[k].second << ": river px " << got_river_px << " vs "
                                     << river_px);
                        CHECK(got_river_px == river_px);
                    }
                    Tally one;
                    compare(c, *got, one);
                    t.pixels += one.pixels;
                    t.ground += one.ground;
                    t.terrain_off1 += one.terrain_off1;
                    t.terrain_far += one.terrain_far;
                    t.field_off1 += one.field_off1;
                    t.field_far += one.field_far;
                    t.field_class += one.field_class;
                    worst.ground = std::max(worst.ground, one.ground);
                    worst.terrain_far = std::max(worst.terrain_far, one.terrain_far);
                    worst.field_far = std::max(worst.field_far, one.field_far);
                    worst.field_class = std::max(worst.field_class, one.field_class);
                }
            }
        }
        MESSAGE(std::string(sf.name)
                << ": " << t.chunks << " island chunks, " << t.eligible << " with a river box, "
                << t.pixels << " px: ground " << t.ground << ", terrain +-1 " << t.terrain_off1
                << " / more " << t.terrain_far << ", field +-1 " << t.field_off1 << " / more "
                << t.field_far << " / class flips " << t.field_class);
        MESSAGE(std::string(sf.name) << " worst chunk: ground " << worst.ground << ", terrain more "
                        << worst.terrain_far << ", field more " << worst.field_far
                        << ", class flips " << worst.field_class);
        CHECK(t.river_content_missed == 0);
        CHECK(t.eligible > 0);
        CHECK(t.eligible < t.chunks);
        CHECK(g.errors() == 0);
        // Per chunk, so one wrong chunk (a missed mask, a dropped segment) fails on its own:
        // the corpus maxima are ground 1550 px (triangle edges), field 3, class flips 1.
        CHECK(worst.ground <= 2048);
        CHECK(worst.terrain_far == 0);
        CHECK(worst.field_far <= 8);
        CHECK(worst.field_class <= 2);
        // Rounding only: a fused multiply-add may move an edge or a rounding by one unit.
        CHECK(t.ground * 10000 <= t.pixels);
        CHECK(t.terrain_far * 10000 <= t.pixels);
        CHECK(t.field_far * 1000 <= t.pixels);
        CHECK(t.field_class * 10000 <= t.pixels);
    }
}

TEST_CASE("the composed frame of GpuGround equals GpuList's (game files)") {
    // The viewer's path (render -> finish_upload: ground pass and objects pass in one encoder,
    // the GPU terrain feeding the objects' depth, the river box's CPU field over the GPU's),
    // built levels and derived levels, over views with and without river boxes.
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    auto ctx = ground_device_or_skip();
    if (!ctx) {
        return;
    }
    gpu::GpuLimits limits;
    limits.uploads_per_frame = SIZE_MAX;
    limits.atlas_upload_bytes_per_frame = std::uint64_t{1} << 40;
    limits.wave_simulation = false;
    constexpr int kW = 1280, kH = 800;
    const render::test::Game game(*dir);
    std::size_t gg_chunks = 0, river_chunks = 0;
    for (const char* path :
         {"Scenes/0200Single/Single_24.sze", "Scenes/Islands/Dschungel/D_256x256_0045_5B.scp"}) {
        const auto loaded = game.scene(*dir / path);
        loaded->set_levels(render::ZoomLevels::with_derived(3));
        auto g_ref = gpu::GpuFrame::create(*ctx, WGPUTextureFormat_RGBA8Unorm, limits);
        auto g_gg = gpu::GpuFrame::create(*ctx, WGPUTextureFormat_RGBA8Unorm, limits);
        REQUIRE(g_ref);
        REQUIRE(g_gg);
        REQUIRE(g_gg.value()->gpu_ground_ready());
        render::FrameRenderer ref(2, false), gg(2, false);
        ref.chunk_builder = render::ChunkBuilder::GpuList;
        gg.chunk_builder = render::ChunkBuilder::GpuGround;
        const auto tr = g_ref.value()->offscreen_target(kW, kH);
        const auto tg = g_gg.value()->offscreen_target(kW, kH);
        // Per built group: the scene centre (river heavy) and a view on a GPU ground chunk;
        // derived levels 3-4: the centre.
        std::vector<std::pair<std::size_t, Rect>> views;
        for (std::size_t group = 0; group < 5; ++group) {
            const auto b = loaded->bounds(group);
            REQUIRE(b);
            views.emplace_back(group,
                               Rect{b->x + b->w / 2 - kW / 2, b->y + b->h / 2 - kH / 2, kW, kH});
            if (group >= render::kGroups) {
                continue;
            }
            for (const auto& [cx, cy] : render::test::busy_chunks(*loaded, group)) {
                const Rect rect = render::chunk_rect(cx, cy);
                bool island = false;
                for (const auto& p : loaded->layouts[group]) {
                    island = island || p.bounds.intersect(rect).has_value();
                }
                if (island && !render::chunk_may_have_rivers(*loaded, group, rect)) {
                    views.emplace_back(group, Rect{rect.x + rect.w / 2 - kW / 2,
                                                   rect.y + rect.h / 2 - kH / 2, kW, kH});
                    break;
                }
            }
        }
        for (const auto& [group, view] : views) {
            if (group < render::kGroups) {
                const int k = render::kChunk;
                auto fl = [k](int v) { return v >= 0 ? v / k : -((-v + k - 1) / k); };
                for (int cy = fl(view.y); cy <= fl(view.y + view.h - 1); ++cy) {
                    for (int cx = fl(view.x); cx <= fl(view.x + view.w - 1); ++cx) {
                        const Rect rect = render::chunk_rect(cx, cy);
                        bool island = false;
                        for (const auto& p : loaded->layouts[group]) {
                            island = island || p.bounds.intersect(rect).has_value();
                        }
                        if (island) {
                            ++(render::chunk_may_have_rivers(*loaded, group, rect) ? river_chunks
                                                                                   : gg_chunks);
                        }
                    }
                }
            }
            const auto sr = g_ref.value()->render(ref, *loaded, view, group, 0,
                                                  render::WaterStyle::Original, tr.second.get());
            const auto sg = g_gg.value()->render(gg, *loaded, view, group, 0,
                                                 render::WaterStyle::Original, tg.second.get());
            CHECK(sr.chunks_missing == 0);
            CHECK(sg.chunks_missing == 0);
            const auto pr = g_ref.value()->read_back(tr.first.get(), kW, kH);
            const auto pg = g_gg.value()->read_back(tg.first.get(), kW, kH);
            REQUIRE(pr.size() == pg.size());
            std::size_t px_differ = 0, px_far = 0;
            int maxd = 0;
            for (std::size_t i = 0; i < pr.size(); i += 4) {
                int d = 0;
                for (std::size_t c = 0; c < 3; ++c) {
                    d = std::max(d, std::abs(int{pr[i + c]} - int{pg[i + c]}));
                }
                maxd = std::max(maxd, d);
                px_differ += d != 0 ? 1U : 0U;
                px_far += d > 8 ? 1U : 0U;
            }
            MESSAGE(std::string(path) << " group " << group << ": " << px_differ << " px differ, " << px_far
                         << " by more than 8, max " << maxd);
            // The planes differ only by edge rounding (the planes test); the derived levels
            // average it over 2x2 and 4x4 children. Observed at most 2187 px (0.21 %) and 89 px
            // off by more than 8 (a texel from the neighbouring tile at a triangle edge); one
            // wrong chunk would be ~262k.
            CHECK(px_differ * 250 <= std::size_t{kW} * kH);
            CHECK(px_far * 5000 <= std::size_t{kW} * kH);
        }
        CHECK(g_gg.value()->errors() == 0);
        const auto [gg_built, gg_failed] = g_gg.value()->gpu_ground_counts();
        MESSAGE(std::string(path) << ": " << gg_built << " chunks by the ground pass");
        CHECK(gg_built > 0);
        CHECK(gg_failed == 0);
    }
    MESSAGE("view chunks: " << gg_chunks << " without a river box, " << river_chunks << " with one");
    CHECK(gg_chunks > 0);
    CHECK(river_chunks > 0);
}
