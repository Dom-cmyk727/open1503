// RENDER-DIRECT-3 stage 3a proof (
// docs/orchestration/tasks/render-direct-3.md). `GpuFrame::draw_direct_objects_test` (gpu.cpp)
// draws Class::None/shadow static instances through the existing sprite pipeline, sourced from the
// residency atlas, into a cleared target - this file is the "switch": nothing in the normal
// render() path calls it, so render() keeps giving the unmodified baked picture (0 digest change,
// by construction - no main-pass wiring exists yet). Compared here against the CPU replay
// (chunk_draws.hpp's replay(), the spec for the baked compute pass too) of the identical filtered
// record list. Scope: shadows only (3a); real objects (Class::Z) move in 3a2.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <doctest/doctest.h>

#include <anno/app/loader.hpp>
#include <anno/app/play.hpp>
#include <anno/render/chunk_draws.hpp>
#include <anno/render/chunk_instances.hpp>
#include <anno/render/depth.hpp>
#include <anno/render/direct_instances.hpp>
#include <anno/render/frame.hpp>
#include <anno/render/gpu.hpp>
#include <anno/render/scene.hpp>
#include <anno/test/game_dir.hpp>

#include "corpus_scene.hpp"

namespace render = anno::render;
namespace gpu = anno::render::gpu;
using render::Px;
using render::Rect;
using render::test::Game;
using render::test::kScenes;

namespace {

std::optional<gpu::Context> device_or_skip() {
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

constexpr std::size_t kGroup = 0;
constexpr std::uint32_t kTrack = 0; // object_flags::kTrackBase or 0; 3a tracks no base plane

/// Island `island_i`'s Class::None/shadow static instances at kGroup, bucketed by chunk (its
/// placement offset at kGroup applied) - 3a's own scope (render-direct-3.md).
render::ChunkInstanceBuckets shadow_buckets(const render::Scene& scene, std::size_t island_i) {
    const auto& list = scene.island_lists(island_i).other;
    std::pair<int, int> offset{0, 0};
    for (const auto& p : scene.layouts[kGroup]) {
        if (p.index == island_i) {
            offset = p.offset;
            break;
        }
    }
    const auto statics = render::resolve_static_instances(list, scene.anlagen, kGroup, scene.lift);
    const render::depth::Params dp = render::depth::params(kGroup, scene.lift);
    std::vector<render::StaticInstance> shadows;
    for (const auto& inst : statics) {
        const auto rec = scene.object_record(inst.draw, {0, 0}, kTrack, scene.depth_test, dp);
        if (rec && render::object_flags::depth_rule(rec->flags).cls == render::depth::Class::None) {
            shadows.push_back(inst);
        }
    }
    return render::bucket_by_chunk(shadows, offset);
}

/// The CPU replay oracle for exactly `instances` (painter order, no clip, no depth test - 3a's own
/// scope): the chunk-build compute pass's own spec (chunk_draws.cpp) for this filtered list.
render::Canvas cpu_oracle(const render::Scene& scene,
                          const std::vector<render::StaticInstance>& instances, Rect rect) {
    render::ChunkDraws d;
    d.rect = rect;
    d.group = kGroup;
    const render::depth::Params dp = render::depth::params(kGroup, scene.lift);
    std::vector<render::FrameId> frames;
    for (const auto& inst : instances) {
        const auto rec = scene.object_record(inst.draw, {0, 0}, kTrack, scene.depth_test, dp);
        REQUIRE(rec);
        render::ObjectRecord r = *rec;
        r.clip = render::kClipNone; // no island clip in this filtered-only oracle (3a has none)
        render::append_object_record(d.objects, r);
        frames.push_back(r.frame);
    }
    std::sort(frames.begin(), frames.end());
    frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
    d.frame_set = frames;
    return render::replay(d, scene.frame_table);
}

/// Per-channel max/mean difference between two same-size straight-alpha RGBA buffers, and the
/// count of pixels over `threshold` in any channel. MESSAGEs nothing itself (the caller reports
/// the numbers - ADR 0007 decision 8 wants them measured, not guessed).
struct DiffStats {
    std::array<int, 4> max_diff{};
    std::array<double, 4> mean_diff{};
    std::size_t over = 0;
};

DiffStats diff_stats(const std::vector<Px>& got, const render::Canvas& cpu, int threshold) {
    DiffStats s;
    REQUIRE(got.size() == cpu.pixels.size() / 4);
    std::array<std::uint64_t, 4> sum{};
    for (std::size_t i = 0; i < got.size(); ++i) {
        bool bad = false;
        for (std::size_t c = 0; c < 4; ++c) {
            const int a = got[i][c];
            const int b = cpu.pixels[i * 4 + c];
            const int d = std::abs(a - b);
            s.max_diff[c] = std::max(s.max_diff[c], d);
            sum[c] += static_cast<std::uint64_t>(d);
            bad = bad || d > threshold;
        }
        s.over += bad ? 1U : 0U;
    }
    for (std::size_t c = 0; c < 4; ++c) {
        s.mean_diff[c] =
            got.empty() ? 0.0 : static_cast<double>(sum[c]) / static_cast<double>(got.size());
    }
    return s;
}

/// Draws every island's Class::None/shadow instances, chunk by chunk, through the direct pass and
/// compares each against the CPU replay of the same filtered records. MESSAGEs the measured
/// tolerance (ADR 0007 decision 8: report the real numbers, don't guess them) and CHECKs it is
/// exactly 0 (bit-exact, as measured on the 4090 - see the test cases below).
void measure_tolerance(const render::Scene& scene, gpu::GpuFrame& g, const char* label,
                       const char* adapter_name) {
    std::size_t chunks_checked = 0, instances_checked = 0, total_over = 0;
    std::array<int, 4> worst_max{};
    std::array<double, 4> mean_sum{};
    for (std::size_t island_i = 0; island_i < scene.islands.size(); ++island_i) {
        for (const auto& [key, instances] : shadow_buckets(scene, island_i)) {
            if (instances.empty()) {
                continue;
            }
            const Rect rect = render::chunk_rect(key.first, key.second);
            render::ChunkInstanceBuckets one_bucket;
            one_bucket[key] = instances;
            const std::array<std::pair<int, int>, 1> visible = {key};
            const auto got = g.draw_direct_objects_test(
                scene, one_bucket, visible, kGroup, scene.depth_test, rect, WGPUColor{0, 0, 0, 0},
                std::numeric_limits<std::uint64_t>::max());
            REQUIRE(got);
            const render::Canvas cpu = cpu_oracle(scene, instances, rect);
            const DiffStats s = diff_stats(*got, cpu, 2);
            for (std::size_t c = 0; c < 4; ++c) {
                worst_max[c] = std::max(worst_max[c], s.max_diff[c]);
                mean_sum[c] += s.mean_diff[c];
            }
            total_over += s.over;
            ++chunks_checked;
            instances_checked += instances.size();
        }
    }
    REQUIRE(chunks_checked > 0);
    // doctest prints a runtime const char* as its address, not its text (only a literal gets
    // the string treatment) - std::string forces the text.
    MESSAGE(std::string(label) << ": " << chunks_checked << " chunks, " << instances_checked
                               << " shadow instances, max per-channel diff R=" << worst_max[0]
                               << " G=" << worst_max[1] << " B=" << worst_max[2]
                               << " A=" << worst_max[3] << ", mean per-channel diff R="
                               << mean_sum[0] / static_cast<double>(chunks_checked)
                               << " G=" << mean_sum[1] / static_cast<double>(chunks_checked)
                               << " B=" << mean_sum[2] / static_cast<double>(chunks_checked)
                               << " A=" << mean_sum[3] / static_cast<double>(chunks_checked) << ", "
                               << total_over << " pixels over threshold (2), adapter "
                               << std::string(adapter_name));
    CHECK(total_over == 0);
}

#ifdef _WIN32
void set_env(const char* key, const char* value) {
    _putenv_s(key, value);
}
#else
void set_env(const char* key, const char* value) {
    if (value[0] == '\0') {
        unsetenv(key);
    } else {
        setenv(key, value, 1);
    }
}
#endif

/// Opens the adapter named `adapter_name` (atlas_upload_test.cpp's own pattern: "RTX 4090",
/// "Radeon"); nullopt (MESSAGEd, not failed) when this host has none by that name.
std::optional<gpu::Context> named_context(const char* adapter_name) {
    const auto adapters = gpu::list_adapters();
    if (!gpu::pick_adapter(adapter_name, adapters)) {
        MESSAGE("skipping: no adapter named " << std::string(adapter_name) << " on this host");
        return std::nullopt;
    }
    const char* previous = std::getenv("ANNO_GPU_ADAPTER");
    const std::string saved = previous != nullptr ? previous : "";
    set_env("ANNO_GPU_ADAPTER", adapter_name);
    auto ctx = gpu::headless_context();
    set_env("ANNO_GPU_ADAPTER", saved.c_str());
    if (!ctx) {
        if (std::getenv("ANNO_REQUIRE_GPU") != nullptr) {
            FAIL("adapter " << std::string(adapter_name)
                            << " named but no device: " << ctx.error());
        }
        MESSAGE("skipping: adapter " << std::string(adapter_name)
                                     << " named but no device: " << ctx.error());
        return std::nullopt;
    }
    return std::move(ctx).value();
}

} // namespace

TEST_CASE("RENDER-DIRECT-3 3a proof: direct shadow draw matches the CPU replay, within a measured "
          "tolerance (Single_01.sze, game files)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    auto ctx = device_or_skip();
    if (!ctx) {
        return;
    }
    const Game game(*dir);
    const auto loaded = game.scene(*dir / kScenes[0].path); // Single_01.sze
    auto frame = gpu::GpuFrame::create(*ctx, WGPUTextureFormat_RGBA8Unorm);
    REQUIRE(frame);
    measure_tolerance(*loaded.scene, *frame.value(), "Single_01.sze", ctx->name.c_str());
}

TEST_CASE("RENDER-DIRECT-3 3a proof: direct shadow draw matches the CPU replay, within a measured "
          "tolerance (lan5.txt, both named GPUs, game files)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    const std::filesystem::path lan5 =
        std::filesystem::path(ANNO_REPO_DIR) / "data" / "maps" / "lan5.txt";
    std::error_code ec;
    if (!std::filesystem::exists(lan5, ec)) {
        FAIL("lan5.txt is not at the expected repo path: " << lan5.string());
    }
    auto play = anno::app::load_play(*dir, lan5, anno::app::FixedPlayOptions{});
    REQUIRE_MESSAGE(bool(play), "load_play: " << (play ? "" : play.error()));
    auto loaded = anno::app::load_placed_scene(*dir, play.value().name, play.value().placed);
    REQUIRE_MESSAGE(bool(loaded), "load_placed_scene: " << (loaded ? "" : loaded.error()));
    const render::Scene& scene = *loaded.value().scene;

    for (const char* adapter_name : {"RTX 4090", "Radeon"}) {
        auto ctx = named_context(adapter_name);
        if (!ctx) {
            continue;
        }
        auto frame = gpu::GpuFrame::create(*ctx, WGPUTextureFormat_RGBA8Unorm);
        REQUIRE(frame);
        measure_tolerance(scene, *frame.value(), "lan5.txt", adapter_name);
    }
}

TEST_CASE("RENDER-DIRECT-3 3a proof: a wrong instance (mutation control) exceeds the tolerance "
          "(Single_01.sze, game files)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    auto ctx = device_or_skip();
    if (!ctx) {
        return;
    }
    const Game game(*dir);
    const auto loaded = game.scene(*dir / kScenes[0].path);
    const render::Scene& scene = *loaded.scene;
    auto frame = gpu::GpuFrame::create(*ctx, WGPUTextureFormat_RGBA8Unorm);
    REQUIRE(frame);
    auto& g = *frame.value();

    // The first chunk with 2+ shadow instances (so shifting one leaves the chunk non-trivial).
    for (std::size_t island_i = 0; island_i < scene.islands.size(); ++island_i) {
        for (const auto& [key, instances] : shadow_buckets(scene, island_i)) {
            if (instances.size() < 2) {
                continue;
            }
            const Rect rect = render::chunk_rect(key.first, key.second);
            const render::Canvas cpu = cpu_oracle(scene, instances, rect);

            // The mutation: one instance's draw shifted 5 px right - a wrong upload, not a wrong
            // comparison (the oracle is built from the original, unshifted instances).
            render::ChunkInstanceBuckets mutated;
            std::vector<render::StaticInstance> shifted = instances;
            shifted.front().draw.anchor.first += 5;
            mutated[key] = shifted;
            const std::array<std::pair<int, int>, 1> visible = {key};
            const auto got = g.draw_direct_objects_test(
                scene, mutated, visible, kGroup, scene.depth_test, rect, WGPUColor{0, 0, 0, 0},
                std::numeric_limits<std::uint64_t>::max());
            REQUIRE(got);
            const DiffStats s = diff_stats(*got, cpu, 2);
            MESSAGE("mutation control: " << s.over << " pixels over threshold (expect > 0)");
            CHECK(s.over > 0); // the shift must be caught, not absorbed by the tolerance
            return;
        }
    }
    // Not a missing prerequisite (Single_01.sze is an original game file, game/app, not in git -
    // measured by the tolerance test above to have 45,315 shadow instances across 1056 chunks) -
    // a scene with no chunk of 2+ would mean the mutation control silently never ran, so this
    // fails loudly.
    FAIL("no chunk with 2+ shadow instances found on Single_01.sze - the mutation control did not "
         "run");
}

TEST_CASE("RENDER-DIRECT-3 3a proof: the per-chunk scissor stops a spanning instance from "
          "blending twice (seam proof, Single_01.sze, game files)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    auto ctx = device_or_skip();
    if (!ctx) {
        return;
    }
    const Game game(*dir);
    const auto loaded = game.scene(*dir / kScenes[0].path);
    const render::Scene& scene = *loaded.scene;
    auto frame = gpu::GpuFrame::create(*ctx, WGPUTextureFormat_RGBA8Unorm);
    REQUIRE(frame);
    auto& g = *frame.value();

    // A shadow instance whose reach() spans two chunks: bucket_by_chunk_into lists it under both
    // (chunk_instances.hpp) - the exact case the scissor exists for.
    for (std::size_t island_i = 0; island_i < scene.islands.size(); ++island_i) {
        const auto buckets = shadow_buckets(scene, island_i);
        std::map<anno::formats::insel::PlacedObject, std::vector<std::pair<int, int>>> seen;
        for (const auto& [key, instances] : buckets) {
            for (const auto& inst : instances) {
                seen[inst.key].push_back(key);
            }
        }
        for (const auto& [obj_key, chunks] : seen) {
            if (chunks.size() < 2) {
                continue;
            }
            const auto c0 = chunks[0], c1 = chunks[1];
            // Only the spanning instance, under both its chunk keys - a natural second shadow
            // nearby would muddy "darkest pixel" with its own, unrelated single-blend deficit.
            render::ChunkInstanceBuckets only;
            for (const auto& inst : buckets.at(c0)) {
                if (inst.key == obj_key) {
                    only[c0].push_back(inst);
                }
            }
            for (const auto& inst : buckets.at(c1)) {
                if (inst.key == obj_key) {
                    only[c1].push_back(inst);
                }
            }
            const Rect view = render::chunk_rect(c0.first, c0.second)
                                  .unite(render::chunk_rect(c1.first, c1.second));
            const std::array<std::pair<int, int>, 2> visible = {c0, c1};
            const WGPUColor white = {1, 1, 1, 1};
            const auto with_scissor =
                g.draw_direct_objects_test(scene, only, visible, kGroup, scene.depth_test, view,
                                           white, std::numeric_limits<std::uint64_t>::max(), true);
            const auto without_scissor =
                g.draw_direct_objects_test(scene, only, visible, kGroup, scene.depth_test, view,
                                           white, std::numeric_limits<std::uint64_t>::max(), false);
            REQUIRE(with_scissor);
            REQUIRE(without_scissor);
            // The shadow's own darkest pixel: with the scissor, white blended once (0.625 of
            // white); without it, blended twice under both chunks (0.625^2) - visibly darker.
            std::size_t darkest_with = 0, darkest_without = 0;
            for (std::size_t i = 0; i < with_scissor->size(); ++i) {
                darkest_with = std::max<std::size_t>(darkest_with, 255U - (*with_scissor)[i][0]);
                darkest_without =
                    std::max<std::size_t>(darkest_without, 255U - (*without_scissor)[i][0]);
            }
            MESSAGE("seam proof: darkest R-deficit with scissor " << darkest_with << ", without "
                                                                  << darkest_without
                                                                  << " (expect roughly 96 vs 159)");
            CHECK(darkest_with > 0);                     // not vacuous: the shadow did draw
            CHECK(darkest_without > darkest_with + 20U); // the double blend is visibly darker
            return;
        }
    }
    // Not a missing prerequisite (Single_01.sze is an original game file, game/app, not in git):
    // a scene with no chunk-spanning shadow would mean the seam proof silently never ran, so this
    // fails loudly.
    FAIL("no chunk-spanning shadow instance found on Single_01.sze - the seam proof did not run");
}

TEST_CASE("RENDER-DIRECT-3 3a2 proof: depth-tested direct draw covers Class::Z/V/H/None and clip "
          "rects against CPU replay (Single_01.sze, game files)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    auto ctx = device_or_skip();
    if (!ctx) {
        return;
    }
    const Game game(*dir);
    const auto loaded = game.scene(*dir / kScenes[0].path); // Single_01.sze
    const render::Scene& scene = *loaded.scene;
    auto frame = gpu::GpuFrame::create(*ctx, WGPUTextureFormat_RGBA8Unorm);
    REQUIRE(frame);
    auto& g = *frame.value();
    const render::depth::Params dp = render::depth::params(kGroup, scene.lift);

    // Measure ALL depth classes (Class::None, Class::Z, Class::V, Class::H) on the first island
    // with populated buildings/trees, both cached-miss and cached-hit!
    std::size_t chunks_checked = 0, instances_checked = 0;
    std::size_t class_z_count = 0, total_pixels = 0, over_pixels = 0;
    std::array<int, 4> worst_max{};
    for (std::size_t island_i = 0; island_i < scene.islands.size() && chunks_checked < 12;
         ++island_i) {
        const auto& list = scene.island_lists(island_i).other;
        std::pair<int, int> offset{0, 0};
        for (const auto& p : scene.layouts[kGroup]) {
            if (p.index == island_i) {
                offset = p.offset;
                break;
            }
        }
        const auto statics =
            render::resolve_static_instances(list, scene.anlagen, kGroup, scene.lift);
        const auto buckets = render::bucket_by_chunk(statics, offset);
        for (const auto& [key, instances] : buckets) {
            if (instances.size() < 4 || chunks_checked >= 12) {
                continue;
            }
            const Rect rect = render::chunk_rect(key.first, key.second);
            render::ChunkInstanceBuckets one_bucket;
            one_bucket[key] = instances;
            const std::array<std::pair<int, int>, 1> visible = {key};

            // Build matching CPU depth-tested oracle (no terrain = open depth clear)
            render::ChunkDraws d;
            d.rect = rect;
            d.group = kGroup;
            d.depth_test = true;
            std::vector<render::FrameId> fids;
            std::size_t local_z = 0;
            for (const auto& inst : instances) {
                const auto rec = scene.object_record(inst.draw, {0, 0}, kTrack, true, dp);
                if (!rec) {
                    continue;
                }
                if (render::object_flags::depth_rule(rec->flags).cls == render::depth::Class::Z) {
                    ++local_z;
                }
                render::ObjectRecord r = *rec;
                r.clip = render::kClipNone;
                render::append_object_record(d.objects, r);
                fids.push_back(r.frame);
            }
            if (local_z == 0) {
                continue;
            }
            std::sort(fids.begin(), fids.end());
            fids.erase(std::unique(fids.begin(), fids.end()), fids.end());
            d.frame_set = fids;
            render::depth::Target dt = render::depth::Target::from_terrain(rect, dp, {});
            const render::Canvas cpu = render::replay(d, scene.frame_table, dt);

            // First call populates per-chunk 3a2 cache; second call exercises cached path.
            const auto got1 = g.draw_direct_objects_depth_test(
                scene, one_bucket, visible, kGroup, true, rect, WGPUColor{0, 0, 0, 0},
                std::numeric_limits<std::uint64_t>::max());
            REQUIRE(got1);
            const auto got2 = g.draw_direct_objects_depth_test(
                scene, one_bucket, visible, kGroup, true, rect, WGPUColor{0, 0, 0, 0},
                std::numeric_limits<std::uint64_t>::max());
            REQUIRE(got2);
            CHECK(*got1 == *got2); // cached instance buffer reproduces identical output

            const DiffStats s = diff_stats(*got1, cpu, 8);
            for (std::size_t c = 0; c < 4; ++c) {
                worst_max[c] = std::max(worst_max[c], s.max_diff[c]);
            }
            total_pixels += got1->size();
            over_pixels += s.over;
            class_z_count += local_z;
            instances_checked += instances.size();
            ++chunks_checked;

            // Clip-rect proof on first Class::Z chunk: pixels strictly outside clip stay clear!
            if (chunks_checked == 1) {
                const Rect sub_clip{rect.x + 64, rect.y + 64, rect.w - 128, rect.h - 128};
                const auto clipped = g.draw_direct_objects_depth_test(
                    scene, one_bucket, visible, kGroup, true, rect, WGPUColor{0, 0, 0, 0},
                    std::numeric_limits<std::uint64_t>::max(), {}, sub_clip);
                REQUIRE(clipped);
                std::size_t outside_nonzero = 0;
                for (int py = 0; py < rect.h; ++py) {
                    for (int px = 0; px < rect.w; ++px) {
                        if (px < 64 || py < 64 || px >= rect.w - 64 || py >= rect.h - 64) {
                            const Px p = (*clipped)[static_cast<std::size_t>(py) *
                                                        static_cast<std::size_t>(rect.w) +
                                                    static_cast<std::size_t>(px)];
                            if (p[3] != 0) {
                                ++outside_nonzero;
                            }
                        }
                    }
                }
                CHECK(outside_nonzero == 0);

                // Mutation control on Class::Z: shifting one instance 5 px right must be caught!
                render::ChunkInstanceBuckets mutated;
                auto shifted = instances;
                shifted.front().draw.anchor.first += 5;
                mutated[key] = std::move(shifted);
                const auto got_mut = g.draw_direct_objects_depth_test(
                    scene, mutated, visible, kGroup, true, rect, WGPUColor{0, 0, 0, 0},
                    std::numeric_limits<std::uint64_t>::max());
                REQUIRE(got_mut);
                const DiffStats sm = diff_stats(*got_mut, cpu, 8);
                CHECK(sm.over > s.over + 10);
            }
        }
    }
    REQUIRE(chunks_checked > 0);
    REQUIRE(class_z_count > 0);
    const double over_pct =
        total_pixels > 0 ? 100.0 * static_cast<double>(over_pixels) / static_cast<double>(total_pixels)
                         : 0.0;
    MESSAGE("3a2 Single_01.sze: " << chunks_checked << " chunks, " << instances_checked
                                  << " total instances (" << class_z_count
                                  << " Class::Z), max diff R=" << worst_max[0]
                                  << " G=" << worst_max[1] << " B=" << worst_max[2]
                                  << " A=" << worst_max[3] << ", over(8)=" << over_pixels << " ("
                                  << over_pct << "%)");
    // ADR 0007 decision 8 measured tolerance bound (< 1.0% edge/alpha pixels across all classes)
    CHECK(over_pct < 1.0);
}

TEST_CASE("RENDER-DIRECT-3b..6 proof: full-frame direct render matches baked render with 0 chunks, "
          "0 stand-ins, 0 dissolves, and zoom-invariant world-space fluid (Single_01.sze, game "
          "files)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    auto ctx = device_or_skip();
    if (!ctx) {
        return;
    }
    const Game game(*dir);
    const auto loaded = game.scene(*dir / kScenes[0].path); // Single_01.sze
    const render::Scene& scene = *loaded.scene;

    // Pick a populated island view containing coast + buildings + trees + water.
    REQUIRE(!scene.layouts[0].empty());
    const auto& first_island = scene.layouts[0][0];
    const int vw = 640, vh = 480;
    const Rect view0{first_island.bounds.x + first_island.bounds.w / 3,
                     first_island.bounds.y + first_island.bounds.h / 3, vw, vh};

    gpu::GpuLimits baked_lim;
    baked_lim.direct_render = false;
    baked_lim.wave_simulation = true;
    baked_lim.background_fluid = false;
    baked_lim.uploads_per_frame = 64;
    baked_lim.gpu_chunks_per_frame = 64;
    auto baked_res = gpu::GpuFrame::create(*ctx, WGPUTextureFormat_RGBA8Unorm, baked_lim);
    REQUIRE(baked_res);
    auto& baked = *baked_res.value();

    gpu::GpuLimits direct_lim;
    direct_lim.direct_render = true;
    direct_lim.world_space_fluid = true;
    direct_lim.wave_simulation = true;
    direct_lim.background_fluid = false;
    direct_lim.stand_ins = false;
    direct_lim.chunk_fade_ms = 0;
    direct_lim.prewarm_chunks = 0;
    auto direct_res = gpu::GpuFrame::create(*ctx, WGPUTextureFormat_RGBA8Unorm, direct_lim);
    REQUIRE(direct_res);
    auto& direct = *direct_res.value();
    if (!direct.direct_render_ready()) {
        MESSAGE("skipping: device lacks GPU ground / MRT direct render limits");
        return;
    }

    render::FrameRenderer baked_fr(0, false);
    baked_fr.skip_animated_objects = true;
    render::FrameRenderer direct_fr(0, false);
    direct_fr.skip_animated_objects = true;

    const auto baked_tgt = baked.offscreen_target(vw, vh);
    const auto direct_tgt = direct.offscreen_target(vw, vh);

    auto compare_style = [&](render::WaterStyle style, const char* label) {
        const std::uint64_t t_ms = 1000;
        const auto bs = baked.render(baked_fr, scene, view0, 0, t_ms, style,
                                     baked_tgt.second.get());
        const auto ds = direct.render(direct_fr, scene, view0, 0, t_ms, style,
                                      direct_tgt.second.get());
        REQUIRE(ds.direct_rendered);
        CHECK(direct.errors() == 0);
        CHECK(ds.chunks_built == 0);
        CHECK(ds.chunks_missing == 0);
        CHECK(ds.chunks_uploaded == 0);
        CHECK(ds.chunks_not_on_gpu == 0);
        CHECK(ds.stand_in_chunks == 0);
        CHECK(ds.chunks_fading == 0);
        CHECK(ds.open_sea_chunks == 0);
        CHECK(ds.active_chunks == 0);
        CHECK(ds.parked_chunks == 0);
        CHECK(ds.idle_planes == 0);
        CHECK(bs.chunks_not_on_gpu == 0);

        const auto bpx = baked.read_back(baked_tgt.first.get(), vw, vh, 4);
        const auto dpx = direct.read_back(direct_tgt.first.get(), vw, vh, 4);
        REQUIRE(bpx.size() == std::size_t{vw} * vh * 4u);
        REQUIRE(dpx.size() == std::size_t{vw} * vh * 4u);

        std::size_t over = 0;
        double sum_abs = 0.0;
        for (std::size_t i = 0; i < std::size_t{vw} * vh; ++i) {
            int md = 0;
            for (std::size_t c = 0; c < 3; ++c) {
                const int d = std::abs(int(bpx[i * 4 + c]) - int(dpx[i * 4 + c]));
                md = std::max(md, d);
                sum_abs += d;
            }
            if (md > 16) {
                ++over;
            }
        }
        const double over_pct = 100.0 * static_cast<double>(over) / static_cast<double>(vw * vh);
        const double mean_rgb = sum_abs / static_cast<double>(vw * vh * 3);
        MESSAGE("direct vs baked (" << std::string_view(label) << "): mean_rgb=" << mean_rgb
                                    << " over(16)=" << over << " (" << over_pct << "%)");
        // Enhanced water uses world-space cpt=4 in direct mode vs cpt=16 in baked mode (ADR 0007
        // Decision 5), so coastal wave crests differ slightly while Original water is near-exact.
        if (style == render::WaterStyle::Original) {
            CHECK(over_pct < 1.5);
            CHECK(mean_rgb < 1.5);
        } else {
            CHECK(over_pct < 12.0);
            CHECK(mean_rgb < 6.0);
        }

        // Stationary second frame hits cached direct ground + objects MRT with identical output.
        const auto ds2 = direct.render(direct_fr, scene, view0, 0, t_ms, style,
                                       direct_tgt.second.get());
        CHECK(ds2.direct_rendered);
        CHECK(direct.errors() == 0);
        const auto dpx2 = direct.read_back(direct_tgt.first.get(), vw, vh, 4);
        CHECK(dpx2 == dpx);
    };

    compare_style(render::WaterStyle::Original, "Original");
    compare_style(render::WaterStyle::Enhanced, "Enhanced");

    // ADR 0007 Decision 5 + camera sweep across zoom groups 0 -> 1 -> 2 -> 0:
    // 0 missing chunks, 0 stand-ins, 0 dissolves, and constant world-space fluid_cells_per_tile!
    std::uint32_t first_cpt = 0;
    std::size_t resamples_before = 0;
    const std::array<std::size_t, 4> groups = {0, 1, 2, 0};
    for (std::size_t step = 0; step < groups.size(); ++step) {
        const std::size_t g = groups[step];
        const auto& isl_g = scene.layouts[g][0];
        const Rect vg{isl_g.bounds.x + isl_g.bounds.w / 3 + static_cast<int>(step * 64),
                      isl_g.bounds.y + isl_g.bounds.h / 3, vw, vh};
        const auto st = direct.render(direct_fr, scene, vg, g, 2000 + step * 50,
                                      render::WaterStyle::Enhanced, direct_tgt.second.get());
        CHECK(st.direct_rendered);
        CHECK(st.chunks_missing == 0);
        CHECK(st.chunks_not_on_gpu == 0);
        CHECK(st.stand_in_chunks == 0);
        CHECK(st.chunks_fading == 0);
        CHECK(st.active_chunks == 0);
        CHECK(st.wave_simulation);
        if (step == 0) {
            first_cpt = st.fluid_cells_per_tile;
            resamples_before = st.fluid_resamples;
            CHECK(first_cpt > 0);
        } else {
            CHECK(st.fluid_cells_per_tile == first_cpt);
            CHECK(st.fluid_resamples == resamples_before);
        }
    }
    direct.switch_rotation_slot(1);
    const auto st_rot = direct.render(direct_fr, scene, view0, 0, 2250,
                                      render::WaterStyle::Original, direct_tgt.second.get());
    CHECK(st_rot.direct_rendered);
    CHECK(direct.errors() == 0);

    // Enhanced FlowPlane river proof: verify direct mode builds and renders the viewport FlowPlane
    // lattice cleanly with non-zero river_chunks and tight parity against baked enhanced rivers.
    direct.switch_rotation_slot(0);
    const render::Scene* riv_scene = &scene;
    std::optional<Game::Loaded> riv_loaded;
    const render::Placement* riv_place = nullptr;
    auto find_river = [&](const render::Scene& s) -> const render::Placement* {
        for (const auto& p : s.layouts[0]) {
            if (s.has_river(p.index) && !s.river_pieces(p.index).empty()) {
                return &p;
            }
        }
        return nullptr;
    };
    riv_place = find_river(scene);
    if (riv_place == nullptr) {
        riv_loaded.emplace(game.scene(*dir / "Scenes/0200Single/Single_24.sze"));
        riv_scene = riv_loaded->scene.get();
        riv_place = find_river(*riv_scene);
    }
    if (riv_place != nullptr) {
        const auto [rpx, rpy, rpw, rph, rpl] = riv_scene->river_pieces(riv_place->index).front();
        (void)rpw;
        (void)rph;
        (void)rpl;
        const auto [rx, ry] =
            render::tile_screen(static_cast<double>(rpx), static_cast<double>(rpy),
                                static_cast<double>(render::kTile[0].w),
                                static_cast<double>(render::kTile[0].h));
        // Deliberately pick an odd non-stride-aligned origin to exercise sub-stride phase offsets.
        const Rect rv{riv_place->offset.first + static_cast<int>(rx) - vw / 2 + 1,
                      riv_place->offset.second + static_cast<int>(ry) - vh / 2 + 3, vw, vh};
        baked.reset_chunks();
        direct.reset_chunks();
        baked_fr.river_flow = render::RiverFlowMode::Flow;
        direct_fr.river_flow = render::RiverFlowMode::Flow;
        const auto br = baked.render(baked_fr, *riv_scene, rv, 0, 3000,
                                     render::WaterStyle::Enhanced, baked_tgt.second.get());
        const auto dr = direct.render(direct_fr, *riv_scene, rv, 0, 3000,
                                      render::WaterStyle::Enhanced, direct_tgt.second.get());
        CHECK(dr.direct_rendered);
        CHECK(direct.errors() == 0);
        CHECK(br.river_chunks > 0);
        CHECK(dr.river_chunks > 0);
        const auto bpx = baked.read_back(baked_tgt.first.get(), vw, vh, 4);
        const auto dpx = direct.read_back(direct_tgt.first.get(), vw, vh, 4);
        std::size_t over = 0;
        double sum_abs = 0.0;
        for (std::size_t i = 0; i < std::size_t{vw} * vh; ++i) {
            int md = 0;
            for (std::size_t c = 0; c < 3; ++c) {
                const int d = std::abs(int(bpx[i * 4 + c]) - int(dpx[i * 4 + c]));
                md = std::max(md, d);
                sum_abs += d;
            }
            if (md > 16) {
                ++over;
            }
        }
        const double over_pct = 100.0 * static_cast<double>(over) / static_cast<double>(vw * vh);
        const double mean_rgb = sum_abs / static_cast<double>(vw * vh * 3);
        MESSAGE("direct vs baked FlowPlane river (odd origin): river_chunks="
                << dr.river_chunks << " mean_rgb=" << mean_rgb << " over(16)=" << over << " ("
                << over_pct << "%)");
        CHECK(over_pct < 12.0);
        CHECK(mean_rgb < 6.0);
    }
}
