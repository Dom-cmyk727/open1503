#include <anno/render/river_dynamics.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <limits>
#include <string>

#include <anno/render/river.hpp>
#include <anno/render/shaders.hpp>

namespace anno::render::gpu {
namespace {

constexpr int kSide = 2 * river::RiverFlow::kDynamicsBucketSide;
constexpr std::size_t kCells = kSide * kSide;
constexpr double kStep = 1.0 / 160.0;
constexpr int kMaxSteps = 8;

struct Header {
    float x = 0, y = 0;
    std::uint32_t nx = 0, ny = 0;
    float inv_cell = 0;
    std::array<float, 3> pad{};
};
static_assert(sizeof(Header) == 32);
using Cell = std::array<float, 4>;
static_assert(sizeof(Cell) == 16);
constexpr std::size_t kStateBytes = sizeof(Header) + kCells * sizeof(Cell);

Buffer make_buffer(WGPUDevice device, const char* name, std::size_t size, WGPUBufferUsage usage) {
    WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
    desc.label = sv(name);
    desc.size = size;
    desc.usage = usage;
    return Buffer(wgpuDeviceCreateBuffer(device, &desc));
}

} // namespace

RiverDynamics::RiverDynamics(const DeviceRef& device) : device_(device) {
    const auto dev = device_.device.get();
    const auto queue = device_.queue.get();
    const auto instance = device_.instance.get();
    state_ = make_buffer(dev, "river dynamic surface", kStateBytes,
                         WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst | WGPUBufferUsage_CopySrc);
    const Header disabled{};
    wgpuQueueWriteBuffer(queue, state_.get(), 0, &disabled, sizeof(disabled));
    const auto module = create_shader(instance, dev, shaders::river_dynamics(), "river dynamics");
    if (!module) {
        std::fprintf(stderr, "river dynamics shader: %s\n", module.error().c_str());
        return;
    }

    // Both coastal textures are unfilterable, so explicitly specify their sample type.
    std::array<WGPUBindGroupLayoutEntry, 6> bindings{};
    for (std::uint32_t i = 0; i < bindings.size(); ++i) {
        auto& e = bindings[i];
        e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
        e.binding = i;
        e.visibility = WGPUShaderStage_Compute;
        if (i < 4) {
            e.buffer.type = i == 3 ? WGPUBufferBindingType_Uniform
                          : i == 1 ? WGPUBufferBindingType_Storage
                                   : WGPUBufferBindingType_ReadOnlyStorage;
        } else {
            e.texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
            e.texture.viewDimension = WGPUTextureViewDimension_2D;
        }
    }
    WGPUBindGroupLayoutDescriptor ld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    ld.entryCount = bindings.size();
    ld.entries = bindings.data();
    layout_ = BindGroupLayout(wgpuDeviceCreateBindGroupLayout(dev, &ld));
    const WGPUBindGroupLayout layouts[]{layout_.get()};
    WGPUPipelineLayoutDescriptor pd = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pd.bindGroupLayoutCount = 1;
    pd.bindGroupLayouts = layouts;
    const PipelineLayout pl(wgpuDeviceCreatePipelineLayout(dev, &pd));
    WGPUComputePipelineDescriptor desc = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
    desc.layout = pl.get();
    desc.label = sv("river shallow-water step");
    desc.compute.module = module.value().get();
    desc.compute.entryPoint = sv("advance");
    wgpuDevicePushErrorScope(dev, WGPUErrorFilter_Validation);
    pipeline_ = ComputePipeline(wgpuDeviceCreateComputePipeline(dev, &desc));
    if (const std::string err = pop_error_scope(instance, dev); !err.empty()) {
        std::fprintf(stderr, "river dynamics pipeline: %s\n", err.c_str());
        pipeline_.reset();
        return;
    }

    scratch_ = make_buffer(dev, "river dynamic scratch", kStateBytes,
                           WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst);
    base_ = make_buffer(dev, "river baked depth and current", kCells * sizeof(Cell),
                        WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst);
    clock_ = make_buffer(dev, "river dynamics clock and tide", 2 * sizeof(Cell),
                         WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.dimension = WGPUTextureDimension_2D;
    td.size = {1, 1, 1};
    td.usage = WGPUTextureUsage_TextureBinding;
    td.format = WGPUTextureFormat_RGBA32Float;
    td.sampleCount = td.mipLevelCount = 1;
    dummy_ = Texture(wgpuDeviceCreateTexture(dev, &td));
    dummy_view_ = TextureView(wgpuTextureCreateView(dummy_.get(), nullptr));
}

void RiverDynamics::bind(WGPUTextureView surface, WGPUTextureView depth) {
    if (surface_.get() == surface && depth_.get() == depth && forward_ && backward_) {
        return;
    }
    const auto dev = device_.device.get();
    // Keep the identity of cached views stable across coastal window changes.
    // A replacement texture may otherwise reuse a released handle's address.
    wgpuTextureViewAddRef(surface);
    wgpuTextureViewAddRef(depth);
    surface_ = TextureView(surface);
    depth_ = TextureView(depth);
    auto group = [&](WGPUBuffer from, WGPUBuffer to) {
        WGPUBindGroupDescriptor bind = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        std::array<WGPUBindGroupEntry, 6> entries{};
        const std::array<WGPUBuffer, 4> buffers{from, to, base_.get(), clock_.get()};
        const std::array<std::size_t, 4> sizes{kStateBytes, kStateBytes, kCells * sizeof(Cell),
                                               2 * sizeof(Cell)};
        for (std::uint32_t i = 0; i < buffers.size(); ++i) {
            entries[i] = WGPU_BIND_GROUP_ENTRY_INIT;
            entries[i].binding = i;
            entries[i].buffer = buffers[i];
            entries[i].size = sizes[i];
        }
        for (std::uint32_t i = 4; i < entries.size(); ++i) {
            entries[i] = WGPU_BIND_GROUP_ENTRY_INIT;
            entries[i].binding = i;
            entries[i].textureView = i == 4 ? surface : depth;
        }
        bind.layout = layout_.get();
        bind.entryCount = entries.size();
        bind.entries = entries.data();
        return BindGroup(wgpuDeviceCreateBindGroup(dev, &bind));
    };
    forward_ = group(state_.get(), scratch_.get());
    backward_ = group(scratch_.get(), state_.get());
}

void RiverDynamics::activate(const std::optional<Patch>& next) {
    if (active_ == next) {
        return;
    }
    active_ = next;
    const auto queue = device_.queue.get();
    Header header;
    if (!next) {
        forward_.reset();
        backward_.reset();
        surface_.reset();
        depth_.reset();
        wgpuQueueWriteBuffer(queue, state_.get(), 0, &header, sizeof(header));
        return;
    }

    const Patch& p = *next;
    const RiverDynamicsSource& source = p.source;
    const auto& flow = *source.flow;
    const auto resolution = static_cast<float>(flow.cells_per_tile());
    const int x0 = p.x - kSide / 2;
    const int y0 = p.y - kSide / 2;
    header = {static_cast<float>(source.world_x) + static_cast<float>(x0) / resolution,
              static_cast<float>(source.world_y) + static_cast<float>(y0) / resolution,
              kSide, kSide, resolution, {}};
    staging_.resize(kCells);
    const auto cells = flow.cells();
    for (int y = 0; y < kSide; ++y) {
        for (int x = 0; x < kSide; ++x) {
            const std::size_t idx = flow.cell_at(x + x0, y + y0);
            if (idx == river::RiverFlow::npos) {
                continue;
            }
            const auto& cell = cells[idx];
            if (cell.river == river::RiverFlow::kPond || cell.depth < 0.02F) {
                continue;
            }
            const float rapid = std::clamp((cell.slope - 4.0F) * 0.08F, 0.0F, 1.0F);
            // Encode the open boundary alongside the non-negative forcing
            // strength. A perched lip and a closed basin never import sea level.
            const float forcing = std::max({cell.turb, cell.wake, rapid});
            constexpr auto excluded = river::RiverFlow::kPseudo | river::RiverFlow::kSeaLess;
            const bool open = (cell.flags & river::RiverFlow::kOutlet) != 0 &&
                              (cell.flags & excluded) == 0 &&
                              cell.level <= static_cast<float>(kSeaLevel) + 2.0F &&
                              cell.slope < 8.0F;
            staging_[static_cast<std::size_t>(y * kSide + x)] = {
                std::min(cell.depth, 1.0F), std::clamp(cell.ux, -1.5F, 1.5F),
                std::clamp(cell.uy, -1.5F, 1.5F), open ? -1.0F - forcing : forcing};
        }
    }
    wgpuQueueWriteBuffer(queue, base_.get(), 0, staging_.data(), kCells * sizeof(Cell));
    std::fill(staging_.begin(), staging_.end(), Cell{});
    for (const WGPUBuffer buffer : {state_.get(), scratch_.get()}) {
        wgpuQueueWriteBuffer(queue, buffer, 0, &header, sizeof(header));
        wgpuQueueWriteBuffer(queue, buffer, sizeof(header), staging_.data(), kCells * sizeof(Cell));
    }
}

bool RiverDynamics::encode(WGPUCommandEncoder encoder, std::span<const RiverDynamicsSource> sources,
                           RiverDynamicsView view, std::uint64_t time_ms,
                           const WGPUPassTimestampWrites* timestamps, RiverTide tide) {
    if (!pipeline_) {
        return false;
    }
    const float mid_x = (view.min_x + view.max_x) * 0.5F;
    const float mid_y = (view.min_y + view.max_y) * 0.5F;
    std::optional<Patch> best;
    float cost = std::numeric_limits<float>::max();
    for (const RiverDynamicsSource& source : sources) {
        if (!source.flow || source.flow->dynamics_hotspots().empty()) {
            continue;
        }
        const float c = static_cast<float>(source.flow->cells_per_tile());
        const float margin = static_cast<float>(river::RiverFlow::kDynamicsBucketSide) / c;
        const bool same_source = active_ && active_->source == source;
        for (const auto& p : source.flow->dynamics_hotspots()) {
            const float x = static_cast<float>(source.world_x) + (static_cast<float>(p.cx) + 0.5F) / c;
            const float y = static_cast<float>(source.world_y) + (static_cast<float>(p.cy) + 0.5F) / c;
            if (x + margin <= view.min_x || x - margin >= view.max_x ||
                y + margin <= view.min_y || y - margin >= view.max_y) {
                continue;
            }
            const float dx = x - mid_x, dy = y - mid_y;
            float score = (dx * dx + dy * dy) / (0.25F + p.score);
            // Keep the patch steady across small pans and neighboring buckets.
            if (same_source && active_->x == p.cx && active_->y == p.cy) {
                score = score * 0.65F - 0.0625F * margin * margin;
            }
            if (score < cost) {
                best = Patch{source, p.cx, p.cy};
                cost = score;
            }
        }
    }
    const bool changed = best != active_;
    activate(best);
    const auto elapsed = last_ms_ && time_ms >= *last_ms_ ? time_ms - *last_ms_ : 0ULL;
    last_ms_ = time_ms;
    if (!active_) {
        accumulated_s_ = 0;
        return false;
    }
    if (changed) {
        accumulated_s_ = 2 * kStep;
    } else {
        accumulated_s_ += static_cast<double>(std::min<std::uint64_t>(elapsed, 50)) * 0.001;
    }
    accumulated_s_ = std::min(accumulated_s_, kMaxSteps * kStep);
    const int steps = 2 * static_cast<int>(accumulated_s_ / (2 * kStep));
    if (steps == 0) {
        return false;
    }
    accumulated_s_ -= steps * kStep;
    if (tide.surface == nullptr || tide.depth == nullptr || tide.size <= 0 ||
        tide.cells_per_tile <= 0) {
        tide = {dummy_view_.get(), dummy_view_.get()};
    }
    bind(tide.surface, tide.depth);
    const std::array<Cell, 2> clock{{
        {static_cast<float>(kStep), static_cast<float>(time_ms % 3600000ULL) * 0.001F, 0, 0},
        {tide.origin_x, tide.origin_y, tide.size, tide.cells_per_tile}}};
    wgpuQueueWriteBuffer(device_.queue.get(), clock_.get(), 0, clock.data(), sizeof(clock));
    WGPUComputePassDescriptor desc = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
    desc.label = sv("river shallow-water refinement");
    desc.timestampWrites = timestamps;
    const auto pass = wgpuCommandEncoderBeginComputePass(encoder, &desc);
    wgpuComputePassEncoderSetPipeline(pass, pipeline_.get());
    for (int i = 0; i < steps; ++i) {
        wgpuComputePassEncoderSetBindGroup(pass, 0, (i % 2 == 0 ? forward_ : backward_).get(), 0,
                                          nullptr);
        wgpuComputePassEncoderDispatchWorkgroups(pass, kSide / 8, kSide / 8, 1);
    }
    wgpuComputePassEncoderEnd(pass);
    wgpuComputePassEncoderRelease(pass);
    return true;
}

} // namespace anno::render::gpu
