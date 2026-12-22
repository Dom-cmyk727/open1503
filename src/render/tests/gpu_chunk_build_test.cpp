// GPU-built chunks (T11 stage 2a): the binned compute pass of
// litter exactly.
//
// The corpus case (game files, ANNO1503_GAME_DIR) builds the objects and base
// planes of every chunk of Single_01.sze, Single_24.sze and the canyon island
// D_256x256_0045_5B.scp at every zoom group on the GPU and checks they equal the
// CPU replay (chunk_draws.hpp) byte for byte. The synthetic cases (no game
// files) exercise what the original corpus never sends through the sprite path
// (gpu-chunks.md 7.3): shadows over translucent sprites, compounding shadows,
// the WZ checkerboard, negative anchors, images wider than the frame box, clip
// edges, two overlapping islands with a shadow-only second island (the base
// reset), and a soldier interleaved between objects. Every mutation of the pass
// in gpu-chunks.md 7.2 must fail a case; see gpu_chunk_build_mutation.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

#include <doctest/doctest.h>

#include <anno/formats/figuren.hpp>
#include <anno/render/chunk_draws.hpp>
#include <anno/render/frame_table.hpp>
#include <anno/render/gpu.hpp>
#include <anno/render/iso.hpp>
#include <anno/render/scene.hpp>
#include <anno/render/shaders.hpp>
#include <anno/test/game_dir.hpp>

#include "chunk_draws_model.hpp"
#include "corpus_scene.hpp"

namespace render = anno::render;
namespace gpu = anno::render::gpu;
using render::Px;
using render::Rect;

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

/// The CPU canvas pixel at index i as a Px.
Px canvas_px(const render::Canvas& c, std::size_t i) {
    return Px{c.pixels[i * 4], c.pixels[i * 4 + 1], c.pixels[i * 4 + 2], c.pixels[i * 4 + 3]};
}

/// Compares GPU-built planes to the CPU replay of the same list; returns the
/// number of pixels that differ in objects or base.
std::size_t diff(const gpu::ChunkPlanes& got, const render::Canvas& cpu) {
    std::size_t bad = 0;
    for (std::size_t i = 0; i < got.objects.size(); ++i) {
        if (got.objects[i] != canvas_px(cpu, i)) {
            ++bad;
        }
    }
    if (!cpu.base.empty()) {
        for (std::size_t i = 0; i < cpu.base.size(); ++i) {
            if (i >= got.base.size() || got.base[i] != cpu.base[i]) {
                ++bad;
            }
        }
    }
    return bad;
}

} // namespace

TEST_CASE("the WGSL declares the chunk-build compute bindings the compositor binds") {
    // No GPU needed: a string check that gpu.wgsl's chunk_build_cs bindings match
    // what gpu.cpp's cb_layout / cb_scratch set up (group 0, bindings 10-22).
    const std::string_view src = anno::render::shaders::compositor();
    auto has = [&](std::string_view needle) {
        INFO("missing from gpu.wgsl: " << needle);
        CHECK(src.find(needle) != std::string_view::npos);
    };
    has("fn chunk_build_cs(");
    has("@compute @workgroup_size(8, 8)");
    has("@group(0) @binding(10) var<uniform> cb: ChunkBuild;");
    has("@group(0) @binding(11) var<storage, read> cb_records: array<u32>;");
    has("@group(0) @binding(12) var<storage, read> cb_bin_off: array<u32>;");
    has("@group(0) @binding(13) var<storage, read> cb_bin_idx: array<u32>;");
    has("@group(0) @binding(14) var<storage, read> cb_clips: array<i32>;");
    has("@group(0) @binding(15) var<storage, read> cb_frames: array<u32>;");
    has("@group(0) @binding(16) var<storage, read> cb_keel: array<u32>;");
    has("@group(0) @binding(17) var<storage, read_write> cb_objects: array<u32>;");
    has("@group(0) @binding(18) var<storage, read_write> cb_base: array<atomic<u32>>;");
    has("@group(0) @binding(19) var cb_atlas: texture_2d_array<f32>;");
    // The depth: the frames' z bytes, the terrain plane, the
    // submerged output.
    has("@group(0) @binding(20) var cb_atlas_z: texture_2d_array<u32>;");
    has("@group(0) @binding(21) var<storage, read> cb_terrain: array<u32>;");
    has("@group(0) @binding(22) var<storage, read_write> cb_sub: array<atomic<u32>>;");
}

TEST_CASE("GPU-built chunk objects and base planes equal the CPU replay (game files)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    auto ctx = device_or_skip();
    if (!ctx) {
        return;
    }
    MESSAGE("adapter: " << ctx->name);
    const render::test::Game game(*dir);
    for (const auto& sf : render::test::kScenes) {
        const auto loaded = game.scene(*dir / sf.path);
        auto frame = gpu::GpuFrame::create(*ctx, WGPUTextureFormat_RGBA8Unorm);
        REQUIRE(frame);
        auto& g = *frame.value();
        std::size_t chunks = 0, records = 0, mismatches = 0, submerged = 0, depth_changed = 0;
        for (std::size_t group = 0; group < render::kGroups; ++group) {
            for (const auto& [cx, cy] : render::test::busy_chunks(*loaded, group)) {
                const Rect rect = render::chunk_rect(cx, cy);
                // The GPU compositor's chunks: ships drawn per frame, base plane on.
                const render::ChunkDraws d = loaded->objects_draws(rect, group, false, true);
                if (d.object_count() == 0) {
                    continue;
                }
                REQUIRE(d.depth_test);
                // With the depth (the default, depth.md 2.2): the CPU replay against the target
                // of the chunk's terrain plane, as the chunk builder does, and its submerged
                // plane; the GPU gets the same terrain.
                const auto terrain =
                    loaded->terrain_plane(loaded->ground_with_probe(rect, group, false).second);
                auto t = render::depth::Target::from_terrain(
                    rect, render::depth::params(group, loaded->lift), terrain);
                const render::Canvas cpu = render::replay(d, loaded->frame_table, t);
                const std::vector<std::uint8_t> sub = t.submerged(d.sea_h64);
                const auto got = g.build_chunk_planes(d, loaded->frame_table, terrain);
                REQUIRE(got);
                REQUIRE(got->submerged.size() == got->objects.size());
                std::size_t bad = diff(*got, cpu);
                for (std::size_t i = 0; i < got->submerged.size(); ++i) {
                    bad += got->submerged[i] != (sub.empty() ? 0 : sub[i]) ? 1U : 0U;
                }
                submerged += sub.empty() ? 0U
                                         : static_cast<std::size_t>(
                                               std::count(sub.begin(), sub.end(), std::uint8_t{1}));
                // Without it (--depth off): the painter's replay.
                render::ChunkDraws off = d;
                off.depth_test = false;
                const auto got_off = g.build_chunk_planes(off, loaded->frame_table, terrain);
                REQUIRE(got_off);
                bad += diff(*got_off, render::replay(off, loaded->frame_table));
                depth_changed += got_off->objects != got->objects ? 1U : 0U;
                if (bad != 0 && mismatches == 0) {
                    INFO("first mismatch at " << sf.name << " group " << group << " chunk (" << cx
                                              << ", " << cy << "): " << bad << " px");
                    CHECK(bad == 0);
                }
                mismatches += bad;
                ++chunks;
                records += d.object_count();
            }
        }
        MESSAGE(std::string(sf.name)
                << ": " << chunks << " chunks, " << records << " records, "
                << loaded->frame_table.size() << " frames, " << submerged << " submerged pixels, "
                << depth_changed << " chunks the depth changes, " << mismatches
                << " mismatched pixels (depth on and off)");
        CHECK(mismatches == 0);
        // Not vacuous: the depth hides object pixels and finds some behind the sea.
        CHECK(depth_changed > 0);
        CHECK(submerged > 0);
    }
}

TEST_CASE("the composed frame is identical with the Cpu and GpuList builders (game files)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    auto ctx = device_or_skip();
    if (!ctx) {
        return;
    }
    MESSAGE("adapter: " << ctx->name);
    gpu::GpuLimits limits;
    limits.uploads_per_frame = SIZE_MAX;                          // the whole view in one frame
    limits.atlas_upload_bytes_per_frame = std::uint64_t{1} << 40; // never defer the atlas uploads
    constexpr int kW = 1280, kH = 800;
    const render::test::Game game(*dir);
    for (const char* path :
         {"Scenes/0200Single/Single_24.sze", "Scenes/Islands/Dschungel/D_256x256_0045_5B.scp"}) {
        const auto loaded = game.scene(*dir / path);
        auto g_cpu = gpu::GpuFrame::create(*ctx, WGPUTextureFormat_RGBA8Unorm, limits);
        auto g_gpu = gpu::GpuFrame::create(*ctx, WGPUTextureFormat_RGBA8Unorm, limits);
        REQUIRE(g_cpu);
        REQUIRE(g_gpu);
        render::FrameRenderer cpu(2, false);
        render::FrameRenderer gpulist(2, false);
        gpulist.chunk_builder = render::ChunkBuilder::GpuList;
        const auto tc = g_cpu.value()->offscreen_target(kW, kH);
        const auto tg = g_gpu.value()->offscreen_target(kW, kH);
        std::size_t built = 0;
        for (std::size_t group = 0; group < render::kGroups; ++group) {
            const auto b = loaded->bounds(group);
            REQUIRE(b);
            const Rect view{b->x + b->w / 2 - kW / 2, b->y + b->h / 2 - kH / 2, kW, kH};
            const auto sc = g_cpu.value()->render(cpu, *loaded, view, group, 0,
                                                  render::WaterStyle::Original, tc.second.get());
            const auto sg = g_gpu.value()->render(gpulist, *loaded, view, group, 0,
                                                  render::WaterStyle::Original, tg.second.get());
            CHECK(sc.chunks_missing == 0);
            CHECK(sg.chunks_missing == 0);
            CHECK(sg.chunks_cpu_fallback == 0);
            built += sg.gpu_built_chunks;
            const auto pc = g_cpu.value()->read_back(tc.first.get(), kW, kH);
            const auto pg = g_gpu.value()->read_back(tg.first.get(), kW, kH);
            REQUIRE(pc.size() == pg.size());
            std::size_t differ = 0;
            int maxd = 0;
            for (std::size_t i = 0; i < pc.size(); ++i) {
                const int d = std::abs(int{pc[i]} - int{pg[i]});
                maxd = std::max(maxd, d);
                differ += d != 0 ? 1 : 0;
            }
            INFO(path << " group " << group << ": max " << maxd << ", " << differ
                      << " bytes differ");
            CHECK(maxd == 0);
        }
        MESSAGE(std::string(path) << ": " << built << " chunks built by the GPU compute pass");
        CHECK(built > 0);
        CHECK(g_gpu.value()->errors() == 0);
    }
}

TEST_CASE("GpuList derived chunks (reduce_quad) equal the CPU render_derived_chunk (game files)") {
    // The derived-level decision of gpu-chunks.md 7.2 extension (item 1): with the
    // GpuList builder a derived chunk's objects live only in the children's GPU
    // textures, so it is reduced on the window thread by reduce_quad over the GPU
    // children (built once by the compute pass), not taken from the CPU derived
    // chunk (whose GpuList children have no objects pixels -> empty far-zoom
    // objects before the fix). The composed derived frame must equal the Cpu
    // builder's (which reduces CPU children pixels, the render_derived_chunk
    // reference) within the reduce tolerance (objects/ground within 1 per
    // channel; the GPU pass and reduce are exact, so the observed difference is
    // 0). The derived level 3 reduces built group-2 children; level 4 recurses
    // over level-3 children: both builders feed the reduce.
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    auto ctx = device_or_skip();
    if (!ctx) {
        return;
    }
    MESSAGE("adapter: " << ctx->name);
    gpu::GpuLimits limits;
    limits.uploads_per_frame = SIZE_MAX;
    limits.atlas_upload_bytes_per_frame = std::uint64_t{1} << 40;
    limits.wave_simulation = false;
    constexpr int kW = 1280, kH = 800;
    const render::test::Game game(*dir);
    for (const char* path :
         {"Scenes/0200Single/Single_24.sze", "Scenes/Islands/Dschungel/D_256x256_0045_5B.scp"}) {
        const auto loaded = game.scene(*dir / path);
        loaded->set_levels(render::ZoomLevels::with_derived(3)); // derived levels 3, 4, 5
        auto g_cpu = gpu::GpuFrame::create(*ctx, WGPUTextureFormat_RGBA8Unorm, limits);
        auto g_gpu = gpu::GpuFrame::create(*ctx, WGPUTextureFormat_RGBA8Unorm, limits);
        REQUIRE(g_cpu);
        REQUIRE(g_gpu);
        render::FrameRenderer cpu(2, false);
        render::FrameRenderer gpulist(2, false);
        gpulist.chunk_builder = render::ChunkBuilder::GpuList;
        const auto tc = g_cpu.value()->offscreen_target(kW, kH);
        const auto tg = g_gpu.value()->offscreen_target(kW, kH);
        std::size_t total_built = 0;
        for (const std::size_t group : {std::size_t{3}, std::size_t{4}}) {
            const auto b = loaded->bounds(group);
            REQUIRE(b);
            const Rect view{b->x + b->w / 2 - kW / 2, b->y + b->h / 2 - kH / 2, kW, kH};
            const auto sc = g_cpu.value()->render(cpu, *loaded, view, group, 0,
                                                  render::WaterStyle::Original, tc.second.get());
            const auto sg = g_gpu.value()->render(gpulist, *loaded, view, group, 0,
                                                  render::WaterStyle::Original, tg.second.get());
            CHECK(sc.chunks_missing == 0);
            CHECK(sg.chunks_missing == 0);
            CHECK(sg.chunks_cpu_fallback == 0);
            total_built += sg.gpu_built_chunks;
            const auto pc = g_cpu.value()->read_back(tc.first.get(), kW, kH);
            const auto pg = g_gpu.value()->read_back(tg.first.get(), kW, kH);
            REQUIRE(pc.size() == pg.size());
            std::size_t over1 = 0;
            int maxd = 0;
            for (std::size_t i = 0; i < pc.size(); ++i) {
                const int d = std::abs(int{pc[i]} - int{pg[i]});
                maxd = std::max(maxd, d);
                over1 += d > 1 ? 1 : 0;
            }
            INFO(path << " derived group " << group << ": max " << maxd << ", " << over1
                      << " bytes differ by more than 1");
            CHECK(maxd <= 1);
            CHECK(over1 == 0);
        }
        // The children fed to the reduce were built by the GPU compute pass: the
        // derived objects really come from reduce_quad, not an empty plane.
        MESSAGE(std::string(path) << ": " << total_built
                                  << " child chunks built by the compute pass for the reduce");
        CHECK(total_built > 0);
        CHECK(g_gpu.value()->errors() == 0);
    }
}

// ---- The synthetic scene (no game files, gpu-chunks.md 7.3) -----------------

namespace {

using anno::assets::Rgba;
using anno::formats::figuren::Frame;
namespace fig = anno::formats::figuren;
namespace flags = render::object_flags;

/// A w x h image of one straight-alpha colour.
Rgba solid(std::uint16_t w, std::uint16_t h, Px c) {
    Rgba img{w, h, {}, {}};
    img.pixels.resize(std::size_t{w} * h * 4);
    for (std::size_t i = 0; i < std::size_t{w} * h; ++i) {
        img.pixels[i * 4 + 0] = c[0];
        img.pixels[i * 4 + 1] = c[1];
        img.pixels[i * 4 + 2] = c[2];
        img.pixels[i * 4 + 3] = c[3];
    }
    return img;
}

/// A column-checkerboard (the decoded WZ pattern): odd columns alpha 0, even
/// columns the opaque colour, with the row toggling the phase.
Rgba checker(std::uint16_t w, std::uint16_t h, Px c) {
    Rgba img = solid(w, h, c);
    for (std::uint16_t y = 0; y < h; ++y) {
        for (std::uint16_t x = 0; x < w; ++x) {
            if (((x + y) & 1) != 0) {
                img.pixels[(std::size_t{y} * w + x) * 4 + 3] = 0;
            }
        }
    }
    return img;
}

Frame header(std::int16_t ax, std::int16_t ay, std::uint16_t w, std::uint16_t h) {
    Frame f;
    f.width = w;
    f.height = h;
    f.anchor_x = ax;
    f.anchor_y = ay;
    return f;
}

/// Interns a hand-made frame and returns its id (keyed by a unique integer).
render::FrameId add(render::FrameTable& ft, std::uint32_t id, Rgba img, Frame hdr) {
    auto image = std::make_shared<Rgba>(std::move(img));
    return *ft.intern(
        render::FrameKey::unit({true, id, 0, render::UnitFrameId::kNoColour}, 0, false),
        [&] { return std::pair{hdr, image}; });
}

/// Builds the planes on the GPU and checks they equal replay() and the binned
/// CPU model (chunk_draws_model.hpp) byte for byte. Returns the planes.
gpu::ChunkPlanes check_equal(gpu::GpuFrame& g, const render::ChunkDraws& d,
                             const render::FrameTable& ft) {
    const render::Canvas cpu = render::replay(d, ft);
    std::vector<Px> bpx;
    std::vector<std::uint8_t> bbase;
    render::test::replay_binned(d, ft, bpx, bbase);
    // The two CPU references agree (the model is the pass's spec).
    REQUIRE(bpx.size() == cpu.pixels.size() / 4);
    for (std::size_t i = 0; i < bpx.size(); ++i) {
        REQUIRE(bpx[i] == canvas_px(cpu, i));
        if (!cpu.base.empty()) {
            REQUIRE(bbase[i] == cpu.base[i]);
        }
    }
    auto got = g.build_chunk_planes(d, ft);
    REQUIRE(got);
    CHECK(diff(*got, cpu) == 0);
    return std::move(*got);
}

} // namespace

TEST_CASE("GPU chunk build: synthetic frames the original corpus never sends (no game files)") {
    auto ctx = device_or_skip();
    if (!ctx) {
        return;
    }
    MESSAGE("adapter: " << ctx->name);
    auto frame = gpu::GpuFrame::create(*ctx, WGPUTextureFormat_RGBA8Unorm);
    REQUIRE(frame);
    auto& g = *frame.value();

    // Width a multiple of 256: the R8Uint base-plane copy's bytesPerRow (= width)
    // must be, and the base packs four pixels per u32 (width % 4). kChunk (512)
    // satisfies both; the live path only ever builds 512 x 512 planes.
    const Rect rect{0, 0, 256, 256};
    const Px white{255, 255, 255, 255};
    const Px opaque_red{200, 40, 40, 255};

    SUBCASE("shadows over translucent sprites and translucent over shadow, on clear and opaque") {
        render::FrameTable ft;
        const auto opaque = add(ft, 1, solid(8, 8, white), header(0, 8, 8, 8));
        const auto a64 = add(ft, 2, solid(8, 8, Px{255, 0, 0, 64}), header(0, 8, 8, 8));
        const auto a128 = add(ft, 3, solid(8, 8, Px{0, 255, 0, 128}), header(0, 8, 8, 8));
        const auto a191 = add(ft, 4, solid(8, 8, Px{0, 0, 255, 191}), header(0, 8, 8, 8));
        render::ChunkDrawsBuilder b(rect, 0, true, 0, 16);
        b.begin_unclipped();
        // (a) shadow over translucent, over clear: at (0,0).
        b.add({0, 0, a128, flags::kTrackBase, 0, 0, 0});
        b.add({0, 0, opaque, flags::kShadow, 0, 0, 0});
        // (b) translucent over shadow, over clear: at (16,0).
        b.add({16, 0, opaque, flags::kShadow, 0, 0, 0});
        b.add({16, 0, a191, flags::kTrackBase, 0, 0, 0});
        // (c) shadow over translucent, over opaque: at (0,16).
        b.add({0, 16, opaque, flags::kTrackBase, 0, 0, 0});
        b.add({0, 16, a64, flags::kTrackBase, 0, 0, 0});
        b.add({0, 16, opaque, flags::kShadow, 0, 0, 0});
        const render::ChunkDraws d = b.finish(ft);
        check_equal(g, d, ft);
    }

    SUBCASE("three compounding shadows on one pixel") {
        render::FrameTable ft;
        const auto opaque = add(ft, 1, solid(8, 8, white), header(0, 8, 8, 8));
        render::ChunkDrawsBuilder b(rect, 0, true, 0, 16);
        b.begin_unclipped();
        b.add({4, 4, opaque, flags::kTrackBase, 0, 0, 0});
        for (int i = 0; i < 3; ++i) {
            b.add({4, 4, opaque, flags::kShadow, 0, 0, 0});
        }
        const render::ChunkDraws d = b.finish(ft);
        const auto got = check_equal(g, d, ft);
        // Pinned by hand (iso.cpp over(), floor): opaque white, then the shadow
        // (0,0,0,96) three times: 158, then 98, then 61 per channel, alpha 255.
        CHECK(got.objects[static_cast<std::size_t>(5) * 256 + 5] == Px{61, 61, 61, 255});
    }

    SUBCASE("a column checkerboard frame (the WZ pattern)") {
        render::FrameTable ft;
        const auto chk = add(ft, 1, checker(16, 16, opaque_red), header(0, 16, 16, 16));
        render::ChunkDrawsBuilder b(rect, 0, true, 0, 16);
        b.begin_unclipped();
        b.add({10, 10, chk, flags::kTrackBase, 0, 0, 0});
        const render::ChunkDraws d = b.finish(ft);
        check_equal(g, d, ft);
    }

    SUBCASE("negative and large anchor_y drive the base contact branch") {
        render::FrameTable ft;
        // anchor_y negative: keel + base_band >= anchor_y is always true (base
        // tracks). anchor_y large: never true (base stays 255).
        const auto low = add(ft, 1, solid(8, 8, white), header(0, -5, 8, 8));
        const auto high = add(ft, 2, solid(8, 8, white), header(0, 1000, 8, 8));
        render::ChunkDrawsBuilder b(rect, 0, true, 3, 16);
        b.begin_unclipped();
        b.add({0, 0, low, flags::kTrackBase, 0, 0, 0});
        b.add({20, 0, high, flags::kTrackBase, 0, 0, 0});
        const render::ChunkDraws d = b.finish(ft);
        check_equal(g, d, ft);
    }

    SUBCASE("an image wider than its frame box (OQ-025)") {
        render::FrameTable ft;
        // header width 4, image 12 wide: the frame table uses the image size.
        const auto wide = add(ft, 1, solid(12, 6, opaque_red), header(0, 6, 4, 6));
        render::ChunkDrawsBuilder b(rect, 0, true, 0, 16);
        b.begin_unclipped();
        b.add({5, 5, wide, flags::kTrackBase, 0, 0, 0});
        const render::ChunkDraws d = b.finish(ft);
        check_equal(g, d, ft);
    }

    SUBCASE("boxes crossing the chunk edge and an island clip edge") {
        render::FrameTable ft;
        const auto blk = add(ft, 1, solid(20, 20, opaque_red), header(0, 20, 20, 20));
        render::ChunkDrawsBuilder b(rect, 0, true, 0, 16);
        // Clip rect cuts the sprite; part of the box is also off the chunk.
        b.begin_island(Rect{8, 8, 40, 40});
        b.add({-6, -6, blk, flags::kTrackBase, 0, 0, 0}); // crosses chunk top-left and clip
        b.add({50, 50, blk, flags::kTrackBase, 0, 0, 0}); // crosses chunk bottom-right and clip
        const render::ChunkDraws d = b.finish(ft);
        check_equal(g, d, ft);
    }

    SUBCASE("two islands overlap; the second is a shadow only, resetting base to 255") {
        render::FrameTable ft;
        const auto obj = add(ft, 1, solid(16, 16, white), header(0, 16, 16, 16));
        render::ChunkDrawsBuilder b(rect, 0, true, 0, 16);
        b.begin_island(Rect{0, 0, 40, 40});
        b.add({8, 8, obj, flags::kTrackBase, 0, 0, 0}); // island 1 sets base
        b.begin_island(Rect{0, 0, 40, 40});
        b.add({8, 8, obj, flags::kShadow, 0, 0, 0}); // island 2 shadow only: base -> 255
        const render::ChunkDraws d = b.finish(ft);
        const auto got = check_equal(g, d, ft);
        // Where island 2's shadow lands over island 1's object, the base is 255
        // (the shadow-only composite reset, scene.cpp composite()).
        CHECK(got.base[static_cast<std::size_t>(10) * 256 + 10] == 255);
    }

    SUBCASE("depth: Z, V and H draws on a terrain slope, half-level pixels, a unit, the sea") {
        // GPU = CPU for the depth replay (depth.md 2.2): the terrain rises to the top of the chunk
        // (h64 = 64 * (60 - y / 4)), with draws of every class at heights 0..40, so some rows
        // pass and some fail; an RGBAZ frame with level-1 pixels; a unit (no class) over a Z draw;
        // the submerged plane at the sea 16.5.
        render::FrameTable ft;
        namespace depth = render::depth;
        const depth::Params dp = depth::params(0, render::kHeightLift);
        Rgba zimg = solid(24, 30, opaque_red);
        zimg.z.resize(std::size_t{24} * 30);
        for (std::size_t i = 0; i < zimg.z.size(); ++i) {
            zimg.z[i] = static_cast<std::uint8_t>(static_cast<int>(i % 24) * 9 - 100);
        }
        Rgba half = solid(16, 16, Px{0, 200, 0, 255});
        for (std::size_t i = 0; i < std::size_t{16} * 16; i += 2) {
            half.pixels[i * 4 + 3] = 128;
        }
        half.z.assign(std::size_t{16} * 16, 0xF0);
        const auto zf = add(ft, 1, std::move(zimg), header(0, 30, 24, 30));
        const auto hf = add(ft, 2, std::move(half), header(0, 16, 16, 16));
        const auto vf = add(ft, 3, solid(12, 40, white), header(0, 40, 12, 40));
        const auto unit = add(ft, 4, solid(6, 6, Px{10, 10, 10, 255}), header(0, 6, 6, 6));
        const Px blue{0, 0, 255, 255}; // the H draws' own colour, to count their pixels
        const auto hv = add(ft, 5, solid(12, 40, blue), header(0, 40, 12, 40));
        render::ChunkDrawsBuilder b(rect, 0, true, 0, 16);
        b.begin_unclipped();
        auto put = [&](render::FrameId id, int x, int y, int ay, std::uint8_t h,
                       fig::FrameFormat f) {
            const depth::Rule r = depth::rule(f);
            b.add(
                {x, y, id,
                 flags::kTrackBase | flags::depth_bits(r) | std::uint32_t{h} << flags::kHeightShift,
                 0, 0, depth::at(dp, 2 * std::int64_t{y + ay}, 64 * std::int64_t{h})});
        };
        for (int k = 0; k < 6; ++k) {
            put(zf, 10 + 30 * k, 20 + 25 * k, 30, static_cast<std::uint8_t>(8 * k),
                fig::FrameFormat::RgbZ);
            put(hf, 18 + 30 * k, 30 + 25 * k, 16, static_cast<std::uint8_t>(5 * k),
                fig::FrameFormat::RgbAZ);
            put(vf, 40 + 30 * k, 60 + 20 * k, 40, static_cast<std::uint8_t>(6 * k),
                fig::FrameFormat::RgbV);
            put(hv, 60 + 25 * k, 10 + 30 * k, 40, static_cast<std::uint8_t>(7 * k),
                fig::FrameFormat::RgbH);
        }
        // A Z sprite standing at height 0 in the low rows (terrain 0..4 there): parts of it lie
        // behind the sea plane, so the submerged plane is not empty.
        put(zf, 100, 225, 30, 0, fig::FrameFormat::RgbZ);
        b.add({30, 40, unit, flags::kTrackBase, 0, 0, 0}); // a unit: no class, clears "tested"
        render::ChunkDraws d = b.finish(ft);
        d.depth_test = true;
        d.depth = dp;
        d.sea_h64 = depth::sea_h64(16.5F);
        std::vector<std::uint16_t> terrain(std::size_t{256} * 256);
        for (std::size_t i = 0; i < terrain.size(); ++i) {
            const int y = static_cast<int>(i / 256);
            terrain[i] = (i % 256) < 8 ? render::kNoTerrain
                                       : static_cast<std::uint16_t>(64 * std::max(0, 60 - y / 4));
        }
        auto t = depth::Target::from_terrain(rect, dp, terrain);
        const render::Canvas cpu = render::replay(d, ft, t);
        const std::vector<std::uint8_t> sub = t.submerged(d.sea_h64);
        auto got = g.build_chunk_planes(d, ft, terrain);
        REQUIRE(got);
        CHECK(diff(*got, cpu) == 0);
        std::size_t sub_diff = 0, sub_set = 0;
        for (std::size_t i = 0; i < got->submerged.size(); ++i) {
            const std::uint8_t want = sub.empty() ? 0 : sub[i];
            sub_diff += got->submerged[i] != want ? 1U : 0U;
            sub_set += want;
        }
        MESSAGE("submerged pixels: " << sub_set);
        CHECK(sub_diff == 0);
        CHECK(sub_set > 0);
        // Negative control: the same list without depth draws more pixels.
        const render::Canvas flat = render::replay(d, ft);
        std::size_t more = 0;
        for (std::size_t i = 0; i < flat.pixels.size() / 4; ++i) {
            more += (flat.pixels[i * 4 + 3] != 0 && cpu.pixels[i * 4 + 3] == 0) ? 1U : 0U;
        }
        CHECK(more > 0);
        // The H draws (their height in the flags, review P2): drawn where their plane is in
        // front of the slope, hidden where it is behind.
        auto blue_px = [&](const render::Canvas& c) {
            std::size_t n = 0;
            for (std::size_t i = 0; i < c.pixels.size() / 4; ++i) {
                n += std::equal(blue.begin(), blue.end(),
                                c.pixels.begin() + 4 * static_cast<std::ptrdiff_t>(i))
                         ? 1U
                         : 0U;
            }
            return n;
        };
        MESSAGE("H pixels: " << blue_px(cpu) << " of " << blue_px(flat));
        CHECK(blue_px(cpu) > 0);
        CHECK(blue_px(cpu) < blue_px(flat));
    }

    SUBCASE("colour and depth fields are ignored without a depth class") {
        render::FrameTable ft;
        const auto obj = add(ft, 1, solid(8, 8, white), header(0, 8, 8, 8));
        render::ChunkDrawsBuilder plain(rect, 0, true, 0, 16);
        plain.begin_unclipped();
        plain.add({4, 4, obj, flags::kTrackBase, 0, 0, 0});
        render::ChunkDrawsBuilder fancy(rect, 0, true, 0, 16);
        fancy.begin_unclipped();
        fancy.add({4, 4, obj, flags::kTrackBase, 0, /*colour=*/0x7788AA, /*depth=*/123});
        const auto a = check_equal(g, plain.finish(ft), ft);
        const auto b2 = check_equal(g, fancy.finish(ft), ft);
        CHECK(a.objects == b2.objects);
        CHECK(a.base == b2.base);
    }

    SUBCASE("kDrapedRoad shifts pixels with terrain height and matches CPU replay and binned model") {
        render::FrameTable ft;
        namespace depth = render::depth;
        const depth::Params dp = depth::params(0, render::kHeightLift);
        const std::int32_t lq8 = depth::lift_q8(0, render::kHeightLift);
        REQUIRE(lq8 > 0);
        const Px cobble{140, 132, 124, 255};
        const auto road_f = add(ft, 2500, solid(40, 18, cobble), header(20, 9, 40, 18));
        Rgba house = solid(16, 28, opaque_red);
        house.z.assign(std::size_t{16} * 28, 0);
        const auto house_f = add(ft, 501, std::move(house), header(8, 24, 16, 28));

        const depth::Rule rh = depth::rule(fig::FrameFormat::RgbAH);
        const depth::Rule rz = depth::rule(fig::FrameFormat::RgbZ);
        render::ChunkDrawsBuilder b(rect, 0, true, 12, 16);
        b.set_lift_q8(lq8);
        b.begin_island(Rect{20, 20, 180, 180});
        // Foreground 3D building drawn first at y=118 (overhanging part of the sloped road)
        b.add({108, 94, house_f,
               flags::kTrackBase | flags::depth_bits(rz) | (48U << flags::kHeightShift), 0, 0,
               depth::at(dp, 2 * 118 + 1, 64 * 48)});
        // Draped road decal anchored at (110, 100), byte0f = 48
        b.add({90, 91, road_f,
               flags::kTrackBase | flags::depth_bits(rh) | flags::kDrapedRoad |
                   (48U << flags::kHeightShift),
               0, 0, depth::at(dp, 2 * 100, 64 * 48)});
        render::ChunkDraws d = b.finish(ft);
        d.depth_test = true;
        d.depth = dp;
        d.sea_h64 = depth::sea_h64(26.5F);

        // Sloped terrain: left half rises +12 HEIGHT units above 48 (shifts UP on screen), right
        // half dips -8 HEIGHT units below 48 (shifts DOWN on screen).
        std::vector<std::uint16_t> terrain(std::size_t{256} * 256, 48U * 64U);
        for (int y = 0; y < 256; ++y) {
            for (int x = 0; x < 256; ++x) {
                const int h_u = 48 + std::clamp((110 - x) / 2, -8, 12);
                terrain[static_cast<std::size_t>(y) * 256 + static_cast<std::size_t>(x)] =
                    static_cast<std::uint16_t>(h_u * 64);
            }
        }
        auto t = depth::Target::from_terrain(rect, dp, terrain);
        t.lift_q8 = lq8;
        const render::Canvas cpu = render::replay(d, ft, t);
        std::vector<Px> model_px;
        std::vector<std::uint8_t> model_base, model_sub;
        render::test::replay_binned(d, ft, model_px, model_base, &terrain, &model_sub);
        const auto got = g.build_chunk_planes(d, ft, terrain);
        REQUIRE(got);
        CHECK(diff(*got, cpu) == 0);
        CHECK(got->objects == model_px);
        CHECK(got->base == model_base);
        CHECK(got->submerged == model_sub);

        // Verify draping genuinely moved road pixels relative to flat lift_q8 = 0
        render::ChunkDraws undraped = d;
        undraped.lift_q8 = 0;
        auto t0 = depth::Target::from_terrain(rect, dp, terrain);
        const render::Canvas flat_cpu = render::replay(undraped, ft, t0);
        CHECK(cpu.pixels != flat_cpu.pixels);

        // Verify directional slope shading brightens NW-rising sunlit slopes, darkens SE-rising
        // shadowed slopes, and stays exact 256 (1.0x) on flat terrain.
        CHECK(depth::drape_shade_q8(48U * 64U, 48U * 64U, 48U * 64U, 48U * 64U, 48U * 64U, lq8) ==
              256U);
        CHECK(depth::drape_shade_q8(48U * 64U, 49U * 64U, 47U * 64U, 49U * 64U, 47U * 64U, lq8) >
              256U);
        CHECK(depth::drape_shade_q8(48U * 64U, 47U * 64U, 49U * 64U, 47U * 64U, 49U * 64U, lq8) <
              256U);

        // Verify --depth off disables draping on both GPU and CPU bit-for-bit
        render::ChunkDraws off = d;
        off.depth_test = false;
        const auto got_off = g.build_chunk_planes(off, ft, terrain);
        REQUIRE(got_off);
        CHECK(diff(*got_off, render::replay(off, ft)) == 0);
    }
}

TEST_CASE("Scene::drape_roads keeps Scene::render, CPU replay, binned model and GPU bit-exact "
          "(game files)") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping: ANNO1503_GAME_DIR not set");
        return;
    }
    auto ctx = device_or_skip();
    if (!ctx) {
        return;
    }
    const render::test::Game game(*dir);
    auto loaded = game.scene(*dir / "Scenes" / "0200Single" / "Single_24.sze");
    loaded->drape_roads = true;
    auto frame = gpu::GpuFrame::create(*ctx, WGPUTextureFormat_RGBA8Unorm);
    REQUIRE(frame);
    auto& g = *frame.value();
    std::size_t draped_records = 0, chunks_tested = 0;
    for (const auto& [cx, cy] : render::test::busy_chunks(*loaded, 0)) {
        const Rect rect = render::chunk_rect(cx, cy);
        const render::ChunkDraws d = loaded->objects_draws(rect, 0, false, true);
        bool has_draped = false;
        for (std::size_t i = 0; i < d.object_count(); ++i) {
            if ((d.object(i).flags & render::object_flags::kDrapedRoad) != 0) {
                has_draped = true;
                ++draped_records;
            }
        }
        if (!has_draped) {
            continue;
        }
        render::Layers layers = render::Layers::none();
        layers.objects = true;
        layers.ships = false;
        layers.bases = true;
        const render::Canvas want = loaded->render(rect, 0, layers).first;
        auto dt = loaded->depth_target(rect, 0);
        REQUIRE(dt);
        const render::Canvas got_replay = render::replay(d, loaded->frame_table, *dt);
        CHECK(got_replay.pixels == want.pixels);
        CHECK(got_replay.base == want.base);
        const auto terrain =
            loaded->terrain_plane(loaded->ground_with_probe(rect, 0, false).second);
        const auto got_gpu = g.build_chunk_planes(d, loaded->frame_table, terrain);
        REQUIRE(got_gpu);
        CHECK(diff(*got_gpu, want) == 0);
        if (++chunks_tested <= 4) {
            std::vector<Px> model_px;
            std::vector<std::uint8_t> model_base;
            render::test::replay_binned(d, loaded->frame_table, model_px, model_base, &terrain);
            CHECK(got_gpu->objects == model_px);
            CHECK(got_gpu->base == model_base);
        }
    }
    MESSAGE("Single_24 g0 drape_roads: " << chunks_tested << " chunks, " << draped_records
                                         << " draped road records");
    CHECK(draped_records > 0);
}

TEST_CASE("GPU chunk build: partial allocation before overflow stays valid on reuse and eviction "
          "(P1)") {
    auto ctx = device_or_skip();
    if (!ctx) {
        return;
    }
    // 256^2 * 5 B/px = 327,680 B per static layer -> 1 MiB (1,048,576 B) holds exactly 3 layers.
    gpu::GpuLimits limits;
    limits.atlas_size = 256;
    limits.atlas_budget_mb = 1;
    auto made = gpu::GpuFrame::create(*ctx, WGPUTextureFormat_RGBA8Unorm, limits);
    REQUIRE(made);
    gpu::GpuFrame& g = *made.value();

    render::FrameTable ft;
    auto make_layer_frame = [&](std::uint32_t tag, std::uint8_t r, std::uint8_t gr,
                                std::uint8_t b) -> render::FrameId {
        auto img = std::make_shared<anno::assets::Rgba>();
        img->width = 256;
        img->height = 256;
        img->pixels.resize(std::size_t{256} * 256 * 4);
        for (std::size_t i = 0; i < std::size_t{256} * 256; ++i) {
            img->pixels[i * 4 + 0] = r;
            img->pixels[i * 4 + 1] = gr;
            img->pixels[i * 4 + 2] = b;
            img->pixels[i * 4 + 3] = 255;
        }
        img->z.assign(std::size_t{256} * 256, static_cast<std::uint8_t>(10 + tag));
        anno::formats::figuren::Frame hdr{};
        hdr.width = 256;
        hdr.height = 256;
        hdr.anchor_x = 0;
        hdr.anchor_y = 0;
        return *ft.intern(render::FrameKey::building({tag + 9000u, 0, false, 0, 0}),
                          [&] { return std::pair{hdr, img}; });
    };

    const std::array<render::FrameId, 7> ids = {
        make_layer_frame(0, 220, 40, 40),  make_layer_frame(1, 40, 220, 40),
        make_layer_frame(2, 40, 40, 220),  make_layer_frame(3, 220, 220, 40),
        make_layer_frame(4, 220, 40, 220), make_layer_frame(5, 40, 220, 220),
        make_layer_frame(6, 180, 140, 80),
    };

    const Rect rect{0, 0, 512, 512};
    auto build_list = [&](std::span<const render::FrameId> list) {
        render::ChunkDrawsBuilder b(rect, 0, true, 0, 0);
        b.begin_unclipped();
        for (std::size_t i = 0; i < list.size(); ++i) {
            const int ox = static_cast<int>((i % 2u) * 256u);
            const int oy = static_cast<int>((i / 2u) * 256u);
            b.add({ox, oy, list[i], render::object_flags::kTrackBase, 0, 0, 0});
        }
        return b.finish(ft);
    };

    // 1. Unrestricted admission: 4 layer-sized frames overflow a 3-layer atlas after placing 3.
    const std::array<render::FrameId, 4> four = {ids[0], ids[1], ids[2], ids[3]};
    const render::ChunkDraws d_over = build_list(four);
    CHECK(!g.build_chunk_planes(d_over, ft));

    // 2. Immediately request only the 3 earlier retained IDs: must NOT throw keel_off.at() or
    //    sample blank/stale pixels; must match CPU replay byte-for-byte.
    const std::array<render::FrameId, 3> first3 = {ids[0], ids[1], ids[2]};
    const render::ChunkDraws d_first3 = build_list(first3);
    const auto got_first3 = g.build_chunk_planes(d_first3, ft);
    REQUIRE(got_first3);
    CHECK(diff(*got_first3, render::replay(d_first3, ft)) == 0);

    // 3. Evict all 3 layers with brand-new frames {4, 5, 6}, then reuse {0, 1, 2} cleanly.
    const std::array<render::FrameId, 3> next3 = {ids[4], ids[5], ids[6]};
    const render::ChunkDraws d_next3 = build_list(next3);
    const auto got_next3 = g.build_chunk_planes(d_next3, ft);
    REQUIRE(got_next3);
    CHECK(diff(*got_next3, render::replay(d_next3, ft)) == 0);

    const auto got_reuse = g.build_chunk_planes(d_first3, ft);
    REQUIRE(got_reuse);
    CHECK(diff(*got_reuse, render::replay(d_first3, ft)) == 0);
    CHECK(g.errors() == 0);

    // 4. Staged admission via GpuFrame::render with 1-frame-per-frame upload budget + overflow:
    //    chunk (0,0) has 4 full-layer frames (stages 1/frame, overflows -> CPU fallback),
    //    chunk (1,0) reuses the first 3 retained frames on GPU and matches CPU exactly.
    gpu::GpuLimits staged_lim;
    staged_lim.atlas_size = 256;
    staged_lim.atlas_budget_mb = 1;
    staged_lim.atlas_upload_bytes_per_frame = std::uint64_t{256} * 256 * 5;
    staged_lim.uploads_per_frame = 4;
    auto smade = gpu::GpuFrame::create(*ctx, WGPUTextureFormat_RGBA8Unorm, staged_lim);
    REQUIRE(smade);
    gpu::GpuFrame& sg = *smade.value();

    auto sc = render::Scene::create("overflow_staged", {}, anno::assets::island::GroundTextures{},
                                    anno::formats::anlagen::AnlagenFile{}, render::Lift{});
    std::array<render::FrameId, 4> sids{};
    for (std::uint32_t k = 0; k < 4; ++k) {
        auto img = std::make_shared<anno::assets::Rgba>();
        img->width = 256;
        img->height = 256;
        img->pixels.resize(std::size_t{256} * 256 * 4);
        for (std::size_t i = 0; i < std::size_t{256} * 256; ++i) {
            img->pixels[i * 4 + 0] = static_cast<std::uint8_t>(40 + k * 55);
            img->pixels[i * 4 + 1] = static_cast<std::uint8_t>(220 - k * 45);
            img->pixels[i * 4 + 2] = static_cast<std::uint8_t>(80 + k * 30);
            img->pixels[i * 4 + 3] = 255;
        }
        anno::formats::figuren::Frame hdr{};
        hdr.width = 256;
        hdr.height = 256;
        sids[k] = *sc->frame_table.intern(render::FrameKey::building({k + 1u, 0, false, 0, 0}),
                                          [&] { return std::pair{hdr, img}; });
    }
    auto make_chunk = [&](int cx, std::size_t count) {
        render::Chunk ch;
        const std::size_t n = std::size_t{render::kChunk} * render::kChunk;
        ch.ground.assign(n, 0x00102030u);
        ch.field.assign(n * 4, 0u);
        render::ChunkDrawsBuilder b(render::chunk_rect(cx, 0), 0, false, 0, 0);
        b.begin_unclipped();
        for (std::size_t i = 0; i < count; ++i) {
            const int ox = cx * render::kChunk + static_cast<int>((i % 2u) * 256u);
            const int oy = static_cast<int>((i / 2u) * 256u);
            b.add({ox, oy, sids[i], render::object_flags::kTrackBase, 0, 0, 0});
        }
        ch.draws = b.finish(sc->frame_table);
        return ch;
    };
    render::FrameRenderer fr(1, false);
    fr.chunk_builder = render::ChunkBuilder::GpuList;
    fr.insert_chunk({0, 0, 0}, make_chunk(0, 4));
    fr.insert_chunk({0, 1, 0}, make_chunk(1, 3));
    const auto rt = sg.offscreen_target(1024, 512);
    const Rect view{0, 0, 1024, 512};
    gpu::GpuStats last_st{};
    for (int f = 0; f < 10; ++f) {
        last_st = sg.render(fr, sc, view, 0, 0, render::WaterStyle::Original, rt.second.get());
        if (last_st.chunks_not_on_gpu == 0) {
            break;
        }
    }
    CHECK(last_st.chunks_not_on_gpu == 0);
    const auto px = sg.read_back(rt.first.get(), 1024, 512);
    REQUIRE(px.size() == std::size_t{1024} * 512 * 4);
    // Verify chunk (1,0) GPU-built frame 0 at (512+10, 10) has exact sids[0] colour (40, 220, 80).
    const std::size_t idx = (std::size_t{10} * 1024 + 522) * 4;
    CHECK(px[idx + 0] == 40);
    CHECK(px[idx + 1] == 220);
    CHECK(px[idx + 2] == 80);
    CHECK(sg.errors() == 0);
}
