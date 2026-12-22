#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

#include <doctest/doctest.h>

#include <anno/render/gpu_fluid.hpp>
#include <anno/render/river.hpp>
#include <anno/render/river_dynamics.hpp>

namespace gpu = anno::render::gpu;
namespace river = anno::render::river;

TEST_CASE("fluid streaming skips an obsolete jump and stages diagonal strips without losing waves") {
    auto context = gpu::headless_context();
    if (!context) {
        MESSAGE("skipping: no GPU device: " << context.error());
        return;
    }
    namespace fluid = anno::render::fluid;
    auto& ctx = context.value();
    const auto device = ctx.device.get();
    fluid::FluidConfig cfg;
    cfg.size = 64;
    cfg.cells_per_tile = {4, 2, 1};
    cfg.recentre_cells = 8;
    cfg.sponge_cells = 8;
    auto made = gpu::FluidGpu::create(ctx, cfg);
    REQUIRE(made);
    auto& g = made.value();
    g.set_background(true);
    g.upload_bytes_per_frame = 4096;
    const fluid::DepthFn depth = [](float x, float y) { return x * 0.5F - y; };
    auto update = [&](float centre) {
        WGPUCommandEncoderDescriptor ed = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
        const gpu::CommandEncoder encoder(wgpuDeviceCreateCommandEncoder(device, &ed));
        g.update(encoder.get(), 0, {centre, centre}, 16.f, 4000, depth, 4);
        WGPUCommandBufferDescriptor cd = WGPU_COMMAND_BUFFER_DESCRIPTOR_INIT;
        wgpuDevicePushErrorScope(device, WGPUErrorFilter_Validation);
        const gpu::CommandBuffer command(wgpuCommandEncoderFinish(encoder.get(), &cd));
        const auto err = gpu::pop_error_scope(ctx.instance.get(), device);
        REQUIRE_MESSAGE(err.empty(), err);
        const auto raw = command.get();
        wgpuQueueSubmit(ctx.queue.get(), 1, &raw);
    };
    auto settle = [&](float centre) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        do {
            REQUIRE(std::chrono::steady_clock::now() < until);
            update(centre);
            std::this_thread::yield();
        } while (g.setting_up());
    };
    update(500.f);
    REQUIRE_FALSE(g.window());
    settle(1.f);
    REQUIRE(g.window());
    CHECK(g.window_serial() == 1);
    CHECK(*g.window() == fluid::FluidWindow::centred(cfg, 0, {1.f, 1.f}));
    // Both axes wrap inside the overlap. Even a ready worker cannot publish
    // this 42 KiB pan within the first four frames of the 4 KiB budget.
    for (int i = 0; i < 4; ++i) {
        update(6.f);
        CHECK(*g.window() == fluid::FluidWindow::centred(cfg, 0, {1.f, 1.f}));
    }
    settle(6.f);
    CHECK(*g.window() == fluid::FluidWindow::centred(cfg, 0, {6.f, 6.f}));
    CHECK(g.window_serial() == 1);
    CHECK(g.resamples() == 0);

    // At fixed time the new strips and retained cells must both match a full CPU fill.
    const fluid::FluidGrid expected(cfg, *g.window(), depth, 4.f);
    WGPUBufferDescriptor rd = WGPU_BUFFER_DESCRIPTOR_INIT;
    rd.size = cfg.size * cfg.size * sizeof(fluid::Cell);
    rd.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
    const gpu::Buffer readback(wgpuDeviceCreateBuffer(device, &rd));
    WGPUCommandEncoderDescriptor ed = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
    const gpu::CommandEncoder encoder(wgpuDeviceCreateCommandEncoder(device, &ed));
    WGPUTexelCopyTextureInfo src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    src.texture = g.state_texture();
    WGPUTexelCopyBufferInfo dst = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    dst.buffer = readback.get();
    dst.layout.bytesPerRow = cfg.size * static_cast<std::uint32_t>(sizeof(fluid::Cell));
    dst.layout.rowsPerImage = cfg.size;
    const WGPUExtent3D extent{cfg.size, cfg.size, 1};
    wgpuCommandEncoderCopyTextureToBuffer(encoder.get(), &src, &dst, &extent);
    WGPUCommandBufferDescriptor cd = WGPU_COMMAND_BUFFER_DESCRIPTOR_INIT;
    const gpu::CommandBuffer command(wgpuCommandEncoderFinish(encoder.get(), &cd));
    const auto raw = command.get();
    wgpuQueueSubmit(ctx.queue.get(), 1, &raw);
    REQUIRE(gpu::map_read(ctx.instance.get(), device, readback.get(), rd.size));
    const void* bytes = wgpuBufferGetConstMappedRange(readback.get(), 0, rd.size);
    CHECK(std::memcmp(bytes, expected.state.data(), rd.size) == 0);
    wgpuBufferUnmap(readback.get());
    settle(500.f);
    CHECK(g.window_serial() == 2);
    CHECK(g.resamples() == 0);
    CHECK(ctx.errors->load() == 0);
}

TEST_CASE("river dynamic surface evolves over rapids and keeps obstacles dry") {
    auto context = gpu::headless_context();
    if (!context) {
        MESSAGE("skipping: no GPU device: " << context.error());
        return;
    }
    const auto& ctx = context.value();
    const auto device = ctx.device.get();
    const auto queue = ctx.queue.get();

    river::RiverMask channel(8, 0, 0, 128, 48);
    for (int x = 8; x < 112; ++x) {
        const float level = 64.0F - 48.0F * std::clamp(static_cast<float>(x - 40) / 24.0F,
                                                       0.0F, 1.0F);
        for (int y = 16; y < 40; ++y) {
            channel.set_wet(x, y, level - 6.0F, level);
        }
    }
    channel.flags[channel.index(56, 27)] = river::kSolid;
    for (int y = 16; y < 40; ++y) {
        channel.set_sea(112, y);
    }
    river::RiverConfig cfg;
    cfg.log_fallback = false;
    const auto flow = std::make_shared<const river::RiverFlow>(river::RiverFlow::build(channel, cfg));
    REQUIRE_FALSE(flow->dynamics_hotspots().empty());
    // The test raster fits in two horizontal buckets and one vertical bucket.
    REQUIRE(flow->dynamics_hotspots().size() <= 2);
    std::array sources{gpu::RiverDynamicsSource{flow, 30, -10}};
    gpu::RiverTide tide;
    const gpu::RiverDynamicsView view{34, -9, 41, -4};
    gpu::RiverDynamics solver{gpu::DeviceRef(ctx)};

    WGPUBufferDescriptor rd = WGPU_BUFFER_DESCRIPTOR_INIT;
    rd.size = wgpuBufferGetSize(solver.buffer());
    rd.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
    const gpu::Buffer readback(wgpuDeviceCreateBuffer(device, &rd));
    auto frame = [&](gpu::RiverDynamicsView visible, std::uint64_t t, bool read) {
        WGPUCommandEncoderDescriptor ed = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
        const gpu::CommandEncoder encoder(wgpuDeviceCreateCommandEncoder(device, &ed));
        wgpuDevicePushErrorScope(device, WGPUErrorFilter_Validation);
        solver.encode(encoder.get(), sources, visible, t, nullptr, tide);
        if (read) {
            wgpuCommandEncoderCopyBufferToBuffer(encoder.get(), solver.buffer(), 0, readback.get(), 0,
                                                 rd.size);
        }
        WGPUCommandBufferDescriptor cd = WGPU_COMMAND_BUFFER_DESCRIPTOR_INIT;
        const gpu::CommandBuffer command(wgpuCommandEncoderFinish(encoder.get(), &cd));
        const auto err = gpu::pop_error_scope(ctx.instance.get(), device);
        REQUIRE_MESSAGE(err.empty(), err);
        const auto raw = command.get();
        wgpuQueueSubmit(queue, 1, &raw);
    };
    auto snapshot = [&]() {
        const auto bytes = static_cast<std::size_t>(rd.size);
        REQUIRE(gpu::map_read(ctx.instance.get(), device, readback.get(), bytes));
        std::vector<std::uint32_t> words(bytes / sizeof(std::uint32_t));
        std::memcpy(words.data(), wgpuBufferGetConstMappedRange(readback.get(), 0, bytes), bytes);
        wgpuBufferUnmap(readback.get());
        return words;
    };

    for (std::uint64_t t = 0; t < 480; t += 16) {
        frame(view, t, false);
    }
    frame(view, 480, true);
    const auto field = snapshot();
    const std::uint32_t width = field[2], height = field[3];
    REQUIRE(width > 0);
    REQUIRE(height > 0);
    REQUIRE(width <= 512);
    REQUIRE(height <= 512);
    auto as_float = [](std::uint32_t bits) {
        float result;
        std::memcpy(&result, &bits, sizeof(result));
        return result;
    };
    CHECK(as_float(field[4]) == 8.0F);
    float max_eta = 0;
    for (std::size_t i = 8; i < 8 + 4ULL * width * height; i += 4) {
        const float dx = as_float(field[i]), dy = as_float(field[i + 1]);
        const float eta = as_float(field[i + 2]);
        REQUIRE(std::isfinite(dx));
        REQUIRE(std::isfinite(dy));
        REQUIRE(std::isfinite(eta));
        REQUIRE(std::abs(dx) <= 0.35F);
        REQUIRE(std::abs(dy) <= 0.35F);
        REQUIRE(std::abs(eta) <= 0.08F);
        max_eta = std::max(max_eta, std::abs(eta));
    }
    CHECK(max_eta > 0.0001F);
    const int solid_x = 56 - static_cast<int>((as_float(field[0]) - 30.0F) * 8.0F);
    const int solid_y = 27 - static_cast<int>((as_float(field[1]) + 10.0F) * 8.0F);
    REQUIRE(solid_x >= 0);
    REQUIRE(solid_y >= 0);
    REQUIRE(static_cast<std::uint32_t>(solid_x) < width);
    REQUIRE(static_cast<std::uint32_t>(solid_y) < height);
    const auto solid = 8 + 4 * (static_cast<std::uint32_t>(solid_y) * width +
                                static_cast<std::uint32_t>(solid_x));
    for (std::uint32_t i = 0; i < 4; ++i) {
        CHECK(field[solid + i] == 0);
    }

    frame({34.2F, -9.0F, 41.2F, -4.0F}, 480, true);
    CHECK(snapshot() == field);
    frame({100, 100, 110, 110}, 496, true);
    CHECK(snapshot()[2] == 0);

    // Impose a crest moving landward over a low, subcritical estuary. Reuse
    // the red channel as bathymetry so both bindings have positive wet depth.
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.dimension = WGPUTextureDimension_2D;
    td.size = {16, 16, 1};
    td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    td.format = WGPUTextureFormat_RGBA32Float;
    td.sampleCount = td.mipLevelCount = 1;
    const gpu::Texture sea(wgpuDeviceCreateTexture(device, &td));
    const gpu::TextureView crest(wgpuTextureCreateView(sea.get(), nullptr));
    std::array<std::array<float, 4>, 256> pixels{};
    pixels.fill({1.0F, -0.08F, 0, 0});
    WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    dst.texture = sea.get();
    WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    layout.bytesPerRow = 256;
    layout.rowsPerImage = 16;
    wgpuQueueWriteTexture(queue, &dst, pixels.data(), sizeof(pixels), &layout, &td.size);
    cfg.out_speed = 0.15F;
    for (int x = 8; x < 112; ++x) {
        for (int y = 16; y < 40; ++y) {
            channel.set_wet(x, y, 26.0F, 32.0F);
        }
    }
    sources[0].flow = std::make_shared<const river::RiverFlow>(river::RiverFlow::build(channel, cfg));
    const gpu::RiverDynamicsView mouth{41, -10, 47, -3};
    auto pulse = [&](gpu::RiverTide input) {
        tide = input;
        frame({100, 100, 110, 110}, 500, false);
        for (std::uint64_t t = 500; t < 820; t += 16) {
            frame(mouth, t, false);
        }
        frame(mouth, 820, true);
        auto data = snapshot();
        REQUIRE(data[2] > 0);
        const int x = 111 - static_cast<int>((as_float(data[0]) - 30.0F) * 8.0F);
        const int y = 28 - static_cast<int>((as_float(data[1]) + 10.0F) * 8.0F);
        REQUIRE(static_cast<std::uint32_t>(x) < data[2]);
        REQUIRE(static_cast<std::uint32_t>(y) < data[3]);
        const auto i = 8 + 4 * (static_cast<std::uint32_t>(y) * data[2] +
                                static_cast<std::uint32_t>(x));
        return std::array{as_float(data[i]), as_float(data[i + 2])};
    };
    const auto still = pulse({});
    const auto outside = pulse({crest.get(), crest.get(), 80, 80, 16, 1});
    CHECK(still == outside);
    const auto incoming = pulse({crest.get(), crest.get(), 36, -15, 16, 1});
    CHECK(incoming[0] < still[0] - 0.001F);
    CHECK(incoming[1] > still[1] + 0.0001F);
    // The same pulse cannot travel back up a perched outlet.
    for (int x = 8; x < 112; ++x) {
        for (int y = 16; y < 40; ++y) {
            channel.set_wet(x, y, 42.0F, 48.0F);
        }
    }
    sources[0].flow = std::make_shared<const river::RiverFlow>(river::RiverFlow::build(channel, cfg));
    const auto perched = pulse({});
    CHECK(pulse({crest.get(), crest.get(), 36, -15, 16, 1}) == perched);
    CHECK(ctx.errors->load() == 0);
}
