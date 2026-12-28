#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <anno/render/gpu_fluid.hpp>
#include <anno/render/iso.hpp>
#include <anno/render/shaders.hpp>

#include "thread_priority.hpp"

namespace anno::render::gpu {

namespace {

/// Bytes of the per-step uniform (Step in fluid.wgsl).
constexpr std::uint64_t kStepBytes = 32;
// Each bin has an offset/count pair; up to 16 outlet records follow per occupied bin.
constexpr std::uint32_t kMaxOutletBins = 64;
constexpr std::uint32_t kOutletDataWords = 1U << 18;
constexpr std::uint64_t kOutletBytes = 4U * kOutletDataWords;
using OutletRecord = std::array<float, 8>;

struct OutletBins {
    std::uint32_t cells_per_bin = 0;
    std::uint32_t stride = 0;
    std::vector<std::uint32_t> words;
};

OutletBins bin_outlets(const fluid::FluidWindow& w, std::span<const river::Outlet> outlets) {
    OutletBins bins;
    if (outlets.empty()) {
        return bins;
    }
    const auto size = static_cast<std::uint32_t>(w.size);
    bins.cells_per_bin =
        std::max(4U * w.cells_per_tile, (size + kMaxOutletBins - 1) / kMaxOutletBins);
    bins.stride = (size + bins.cells_per_bin - 1) / bins.cells_per_bin;
    const auto count = bins.stride * bins.stride;
    const float cpt = static_cast<float>(w.cells_per_tile);
    const float cell_bin = static_cast<float>(bins.cells_per_bin);
    const auto bin_coord = [&](float p, std::int64_t origin) {
        return (p * cpt - static_cast<float>(origin)) / cell_bin;
    };
    const float last = static_cast<float>(bins.stride);
    std::vector<std::vector<OutletRecord>> records;
    for (const auto& outlet : outlets) {
        const float norm = std::hypot(outlet.dx, outlet.dy);
        if (!std::isfinite(outlet.x) || !std::isfinite(outlet.y) || !std::isfinite(norm) ||
            !std::isfinite(outlet.width) || !std::isfinite(outlet.speed) ||
            !std::isfinite(outlet.discharge) || !std::isfinite(outlet.drop) ||
            norm < 0.001F || outlet.discharge <= 0.0F || outlet.speed <= 0.0F) {
            continue;
        }
        const float width = std::clamp(outlet.width, 0.5F, 5.0F);
        const float radius = 4.0F + 6.0F * width;
        const float x0 = bin_coord(outlet.x - radius, w.origin.first);
        const float x1 = bin_coord(outlet.x + radius, w.origin.first);
        const float y0 = bin_coord(outlet.y - radius, w.origin.second);
        const float y1 = bin_coord(outlet.y + radius, w.origin.second);
        if (x1 < 0 || y1 < 0 || x0 >= last || y0 >= last) {
            continue;
        }
        if (records.empty()) {
            records.resize(count);
        }
        const auto clamp_bin = [&](float v) {
            return static_cast<std::uint32_t>(std::clamp(v, 0.0F, last - 1.0F));
        };
        const OutletRecord record{outlet.x, outlet.y, outlet.dx / norm, outlet.dy / norm,
                                 width, outlet.discharge, outlet.speed, outlet.drop};
        for (auto y = clamp_bin(y0); y <= clamp_bin(y1); ++y) {
            for (auto x = clamp_bin(x0); x <= clamp_bin(x1); ++x) {
                auto& local = records[y * bins.stride + x];
                if (local.size() < 16) {
                    local.push_back(record);
                }
            }
        }
    }
    if (records.empty()) {
        return {};
    }
    bins.words.resize(2 * count, 0);
    for (std::uint32_t i = 0; i < count; ++i) {
        bins.words[2 * i] = static_cast<std::uint32_t>(bins.words.size());
        for (const auto& record : records[i]) {
            if (bins.words.size() + record.size() > kOutletDataWords) {
                break;
            }
            ++bins.words[2 * i + 1];
            for (const float v : record) {
                bins.words.push_back(std::bit_cast<std::uint32_t>(v));
            }
        }
    }
    return bins;
}
/// Bytes of Params in fluid.wgsl: 5 vec4 + 16 vec4 swell components.
constexpr std::uint64_t kParamsBytes = 80 + 16 * 16;
/// Bytes of Ships in fluid.wgsl: one vec4 head and 2 vec4 per ship.
constexpr std::uint64_t kShipsBytes = 16 + 2 * 16 * fluid::kMaxShipWakes;

void put_u32(std::vector<std::uint8_t>& b, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        b.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
}

void put_f32(std::vector<std::uint8_t>& b, float v) {
    std::uint32_t u = 0;
    std::memcpy(&u, &v, 4);
    put_u32(b, u);
}

/// A world cell or size as the shader's i32 (the window lies within ±2³¹
/// cells: world tiles × cells per tile).
std::int32_t i32_of(std::int64_t v) {
    return static_cast<std::int32_t>(v);
}

/// Params of fluid.wgsl.
std::vector<std::uint8_t> params_bytes(const fluid::FluidConfig& cfg, const fluid::Swell& comps) {
    const std::array v = {cfg.gravity(),         cfg.depth_cap,
                          cfg.min_depth,         cfg.dt,
                          cfg.damping,           cfg.friction,
                          cfg.break_ratio,       cfg.break_rate,
                          cfg.foam_gain,         std::exp(-cfg.dt / cfg.foam_decay),
                          cfg.force_depth.first, cfg.force_depth.second,
                          cfg.force_rate,        static_cast<float>(cfg.sponge_cells),
                          cfg.infiltration,      cfg.deep_speed / cfg.depth_cap,
                          cfg.max_speed,         cfg.swash_foam,
                          cfg.break_min_depth,   cfg.ship_full_depth};
    std::vector<std::uint8_t> out;
    out.reserve(kParamsBytes);
    for (const float f : v) {
        put_f32(out, f);
    }
    for (const auto& c : comps) {
        for (const float f : {c.k[0], c.k[1], c.omega, c.phase, c.amplitude, 0.0F, 0.0F, 0.0F}) {
            put_f32(out, f);
        }
    }
    return out;
}

/// Ships of fluid.wgsl.
std::vector<std::uint8_t> ships_bytes(const fluid::FluidConfig& cfg,
                                      const std::vector<fluid::ShipWake>& ships) {
    std::vector<std::uint8_t> out;
    out.reserve(kShipsBytes);
    const std::size_t n = std::min(ships.size(), fluid::kMaxShipWakes);
    for (const float f :
         {static_cast<float>(n), cfg.ship_wave_gain, cfg.ship_min_speed, cfg.ship_stern_share}) {
        put_f32(out, f);
    }
    for (std::size_t i = 0; i < fluid::kMaxShipWakes; ++i) {
        const fluid::ShipWake s = i < n ? ships[i] : fluid::ShipWake{};
        for (const float f : {s.x, s.y, s.vx, s.vy, s.half_length, s.half_width, 0.0F, 0.0F}) {
            put_f32(out, f);
        }
    }
    return out;
}

/// Step of fluid.wgsl.
std::vector<std::uint8_t> step_bytes(const fluid::FluidWindow& w, float t,
                                     std::uint32_t bin_cells = 0, std::uint32_t bin_stride = 0) {
    std::vector<std::uint8_t> out;
    out.reserve(kStepBytes);
    for (const std::int64_t v : {w.origin.first, w.origin.second, w.size}) {
        put_u32(out, static_cast<std::uint32_t>(i32_of(v)));
    }
    put_u32(out, bin_cells);
    put_f32(out, static_cast<float>(w.cells_per_tile));
    put_f32(out, t);
    put_u32(out, bin_stride);
    put_u32(out, 0);
    return out;
}

WGPUBindGroupLayoutEntry tex_entry(std::uint32_t binding) {
    WGPUBindGroupLayoutEntry e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    e.binding = binding;
    e.visibility = WGPUShaderStage_Compute;
    e.texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
    e.texture.viewDimension = WGPUTextureViewDimension_2D;
    e.texture.multisampled = 0;
    return e;
}

WGPUBindGroupLayoutEntry uniform_entry(std::uint32_t binding, bool dynamic) {
    WGPUBindGroupLayoutEntry e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    e.binding = binding;
    e.visibility = WGPUShaderStage_Compute;
    e.buffer.type = WGPUBufferBindingType_Uniform;
    e.buffer.hasDynamicOffset = dynamic ? 1U : 0U;
    return e;
}

Texture grid_texture(WGPUDevice d, const char* label, WGPUTextureFormat format, std::uint32_t n,
                     WGPUTextureUsage usage) {
    WGPUTextureDescriptor desc = WGPU_TEXTURE_DESCRIPTOR_INIT;
    desc.label = sv(label);
    desc.usage = usage;
    desc.dimension = WGPUTextureDimension_2D;
    desc.size = {n, n, 1};
    desc.format = format;
    desc.mipLevelCount = 1;
    desc.sampleCount = 1;
    return Texture(wgpuDeviceCreateTexture(d, &desc));
}

TextureView view_of(WGPUTexture t) {
    WGPUTextureViewDescriptor desc = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    return TextureView(wgpuTextureCreateView(t, &desc));
}

Buffer uniform_buffer(WGPUDevice d, const char* label, std::uint64_t size) {
    WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
    desc.label = sv(label);
    desc.size = size;
    desc.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
    return Buffer(wgpuDeviceCreateBuffer(d, &desc));
}

} // namespace

formats::Result<FluidGpu, std::string> FluidGpu::create(const Context& c, fluid::FluidConfig cfg) {
    return create(DeviceRef(c), std::move(cfg));
}

formats::Result<FluidGpu, std::string> FluidGpu::create(const DeviceRef& dev,
                                                        fluid::FluidConfig cfg) {
    const WGPUDevice d = dev.device.get();
    WGPULimits limits = WGPU_LIMITS_INIT;
    wgpuDeviceGetLimits(d, &limits);
    // The window texture, the per-step uniform ring and the zoom groups
    // must fit the device and the renderer (FluidConfig is data, PLAN §0.1).
    if (cfg.size < 64 || cfg.size > limits.maxTextureDimension2D) {
        return "fluid window size " + std::to_string(cfg.size) + " outside 64.." +
               std::to_string(limits.maxTextureDimension2D);
    }
    if (cfg.cells_per_tile.size() < kGroups ||
        std::find(cfg.cells_per_tile.begin(), cfg.cells_per_tile.end(), 0U) !=
            cfg.cells_per_tile.end()) {
        return std::string("fluid cells_per_tile needs a non-zero entry per zoom group");
    }
    const std::uint64_t align_bytes =
        std::max<std::uint64_t>(limits.minUniformBufferOffsetAlignment, kStepBytes);
    // One slot more than the most steps of a frame: the pass that carries the old state over.
    const std::uint64_t ring = align_bytes * (std::uint64_t{std::max(cfg.max_steps, 1U)} + 1U);
    if (ring > limits.maxBufferSize || ring > UINT32_MAX) {
        return "fluid max_steps " + std::to_string(cfg.max_steps) + " too large for the device";
    }
    FluidGpu f;
    f.ref_ = std::make_unique<DeviceRef>(dev);
    auto module = create_shader(dev.instance.get(), d, shaders::fluid(), "fluid.wgsl");
    if (!module) {
        return module.error();
    }
    WGPUBindGroupLayoutEntry storage = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    storage.binding = 3;
    storage.visibility = WGPUShaderStage_Compute;
    storage.storageTexture.access = WGPUStorageTextureAccess_WriteOnly;
    storage.storageTexture.format = WGPUTextureFormat_RGBA32Float;
    storage.storageTexture.viewDimension = WGPUTextureViewDimension_2D;
    auto outlet_storage = uniform_entry(8, false);
    outlet_storage.buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
    const std::array entries = {
        uniform_entry(0, false), uniform_entry(1, true),  tex_entry(2), storage, tex_entry(4),
        uniform_entry(5, false), uniform_entry(6, false), tex_entry(7), outlet_storage};
    WGPUBindGroupLayoutDescriptor ld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    ld.label = sv("fluid");
    ld.entryCount = entries.size();
    ld.entries = entries.data();
    f.layout_ = BindGroupLayout(wgpuDeviceCreateBindGroupLayout(d, &ld));
    const WGPUBindGroupLayout layouts[] = {f.layout_.get()};
    WGPUPipelineLayoutDescriptor pd = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pd.label = sv("fluid");
    pd.bindGroupLayoutCount = 1;
    pd.bindGroupLayouts = layouts;
    const PipelineLayout pl(wgpuDeviceCreatePipelineLayout(d, &pd));
    auto pipe = [&](const char* entry) {
        WGPUComputePipelineDescriptor cd = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
        cd.label = sv(entry);
        cd.layout = pl.get();
        cd.compute.module = module.value().get();
        cd.compute.entryPoint = sv(entry);
        return ComputePipeline(wgpuDeviceCreateComputePipeline(d, &cd));
    };
    wgpuDevicePushErrorScope(d, WGPUErrorFilter_Validation);
    f.vel_pipe_ = pipe("vel_step");
    f.eta_pipe_ = pipe("eta_step");
    f.resample_pipe_ = pipe("resample_state");
    if (const std::string err = pop_error_scope(dev.instance.get(), d); !err.empty()) {
        return "fluid pipelines: " + err;
    }
    f.comps_ = fluid::swell_components(cfg);
    f.params_ = uniform_buffer(d, "fluid params", kParamsBytes);
    const auto pb = params_bytes(cfg, f.comps_);
    wgpuQueueWriteBuffer(dev.queue.get(), f.params_.get(), 0, pb.data(), pb.size());
    f.align_ = align_bytes;
    f.steps_ = uniform_buffer(d, "fluid steps", ring);
    f.ships_ = uniform_buffer(d, "fluid ships", kShipsBytes);
    f.old_ = uniform_buffer(d, "fluid old window", 32);
    WGPUBufferDescriptor mouth_buffer = WGPU_BUFFER_DESCRIPTOR_INIT;
    mouth_buffer.label = sv("fluid outlet bins");
    mouth_buffer.size = kOutletBytes;
    mouth_buffer.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
    f.outlets_ = Buffer(wgpuDeviceCreateBuffer(d, &mouth_buffer));
    f.dummy_prev_tex_ = grid_texture(d, "fluid dummy", WGPUTextureFormat_RGBA32Float, 1,
                                     WGPUTextureUsage_TextureBinding);
    f.dummy_prev_ = view_of(f.dummy_prev_tex_.get());
    {
        const auto zero = ships_bytes(cfg, {});
        wgpuQueueWriteBuffer(dev.queue.get(), f.ships_.get(), 0, zero.data(), zero.size());
    }
    f.cfg_ = std::move(cfg);
    // Small until the first update sizes it to the view.
    f.grid_ = f.make_grid(64);
    return f;
}

FluidGpu::Grid FluidGpu::make_grid(std::uint32_t n) const {
    const WGPUDevice d = ref_->device.get();
    Grid g;
    g.n = n;
    for (std::size_t i = 0; i < 2; ++i) {
        g.states[i] =
            grid_texture(d, "fluid state", WGPUTextureFormat_RGBA32Float, n,
                         WGPUTextureUsage_TextureBinding | WGPUTextureUsage_StorageBinding |
                             WGPUTextureUsage_CopyDst | WGPUTextureUsage_CopySrc);
        g.views[i] = view_of(g.states[i].get());
    }
    g.bathy = grid_texture(d, "fluid depth", WGPUTextureFormat_R32Float, n,
                           WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst |
                               WGPUTextureUsage_CopySrc);
    g.bathy_view = view_of(g.bathy.get());
    auto bind = [&](WGPUTextureView src, WGPUTextureView dst) {
        std::array<WGPUBindGroupEntry, 9> e{};
        for (std::size_t i = 0; i < e.size(); ++i) {
            e[i] = WGPU_BIND_GROUP_ENTRY_INIT;
            e[i].binding = static_cast<std::uint32_t>(i);
        }
        e[0].buffer = params_.get();
        e[0].size = kParamsBytes;
        e[1].buffer = steps_.get();
        e[1].size = kStepBytes;
        e[2].textureView = src;
        e[3].textureView = dst;
        e[4].textureView = g.bathy_view.get();
        e[5].buffer = ships_.get();
        e[5].size = kShipsBytes;
        e[6].buffer = old_.get();
        e[6].size = 32;
        e[7].textureView = dummy_prev_.get();
        e[8].buffer = outlets_.get();
        e[8].size = kOutletBytes;
        WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        desc.label = sv("fluid");
        desc.layout = layout_.get();
        desc.entryCount = e.size();
        desc.entries = e.data();
        return BindGroup(wgpuDeviceCreateBindGroup(d, &desc));
    };
    g.bind_a = bind(g.views[0].get(), g.views[1].get());
    g.bind_b = bind(g.views[1].get(), g.views[0].get());
    return g;
}

void FluidGpu::set_ships(const std::vector<fluid::ShipWake>& ships) {
    ship_list_ = ships;
}

void FluidGpu::set_outlets(std::span<const river::Outlet> outlets) {
    const auto same = [](const river::Outlet& a, const river::Outlet& b) {
        return std::tie(a.x, a.y, a.dx, a.dy, a.width, a.discharge, a.speed, a.drop) ==
               std::tie(b.x, b.y, b.dx, b.dy, b.width, b.discharge, b.speed, b.drop);
    };
    if (!std::equal(outlets.begin(), outlets.end(), outlet_list_.begin(), outlet_list_.end(), same)) {
        outlet_list_.assign(outlets.begin(), outlets.end());
        outlet_window_.reset();
        outlet_bin_cells_ = 0;
        outlet_bin_stride_ = 0;
    }
}

bool FluidGpu::update(WGPUCommandEncoder encoder, std::size_t group, std::pair<float, float> centre,
                      float span_tiles, std::uint64_t time_ms, const fluid::DepthFn& depth,
                      std::size_t threads, std::uint32_t cells_per_tile,
                      const WGPUPassTimestampWrites* timestamps) {
    const double target = static_cast<double>(time_ms) / 1000.0;
    const std::uint32_t cpt = cells_per_tile != 0 ? cells_per_tile : cfg_.cells_per_tile.at(group);
    std::uint32_t size = cfg_.window_size_for(cpt, span_tiles);
    if (window_ && window_->cells_per_tile == cpt) {
        // A zoom changes the span the window must cover continuously, and a window of another size
        // is a new one that starts at rest (owner playtest 2026-11-03: the waves vanished while the
        // view zoomed and came back after). The window in use stays while it covers the view
        // without being more than 1.6 times too wide; a zoom-out asks for a quarter more than
        // needed, so the next notches fit as well.
        const auto have = static_cast<std::uint32_t>(window_->size);
        if (size <= have && have <= size + size * 3U / 5U) {
            size = have;
        } else if (size > have) {
            size = cfg_.window_size_for(cpt, span_tiles * 1.25F);
        }
    }
    last_steps_ = 0;
    if (background_) {
        prepare_window(encoder, cpt, centre, size, target, depth, threads);
        if (!window_) {
            // No window yet: nothing to step.
            return false;
        }
    } else {
        if (size != grid_.n) {
            grid_ = make_grid(size);
            window_.reset();
        }
        std::vector<fluid::CellRect> new_rects;
        if (window_ && window_->cells_per_tile == cpt) {
            new_rects = window_->recentre(centre, cfg_.recentre_cells);
        } else {
            window_ = fluid::FluidWindow::with_cells(cpt, centre, size);
            ++window_serial_;
            sim_t_ = target;
            new_rects = {window_->rect()};
        }
        const auto now = static_cast<float>(sim_t_);
        for (const auto& r : new_rects) {
            fill(*window_, r, depth, now, threads);
        }
    }
    const fluid::FluidWindow window = *window_;
    const auto dt = static_cast<double>(cfg_.dt);
    if (resample_pending_) {
        // The new window continues from where the old one was (its own start is the swell at the
        // moment its preparation began).
        sim_t_ = std::max(sim_t_, prev_sim_t_);
    }
    if (target < sim_t_) {
        // Time went back (pause, clock wrap): restart from here.
        sim_t_ = target;
    }
    // Rust `as u64` of a non-negative floor: saturating (the difference is
    // never negative here, and NaN cannot occur).
    const double due_f = std::floor((target - sim_t_) / dt);
    const std::uint64_t due =
        due_f >= 18446744073709551615.0 ? UINT64_MAX : static_cast<std::uint64_t>(due_f);
    const std::uint64_t n = std::min<std::uint64_t>(due, cfg_.max_steps);
    if (due > n) {
        // Too far behind: skip ahead rather than stall the frame.
        sim_t_ += static_cast<double>(due - n) * dt;
    }
    if (n == 0 && !resample_pending_) {
        return false;
    }
    last_steps_ = static_cast<std::uint32_t>(n);
    if (n > 0 && !outlet_list_.empty() &&
        (!outlet_window_ || outlet_window_->origin != window.origin ||
         outlet_window_->cells_per_tile != window.cells_per_tile ||
         outlet_window_->size != window.size)) {
        const auto outlets = bin_outlets(window, outlet_list_);
        outlet_window_ = window;
        outlet_bin_cells_ = outlets.cells_per_bin;
        outlet_bin_stride_ = outlets.stride;
        if (!outlets.words.empty()) {
            wgpuQueueWriteBuffer(ref_->queue.get(), outlets_.get(), 0, outlets.words.data(),
                                 outlets.words.size() * sizeof(std::uint32_t));
        }
    }
    // One slot per step, and after them the one of the resample pass (the new window at sim_t_).
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(align_ * (n + 1)), 0);
    for (std::uint64_t k = 0; k < n; ++k) {
        const double t = sim_t_ + dt * static_cast<double>(k + 1);
        const auto step =
            step_bytes(window, static_cast<float>(t), outlet_bin_cells_, outlet_bin_stride_);
        std::memcpy(bytes.data() + align_ * k, step.data(), step.size());
    }
    if (resample_pending_) {
        const auto step = step_bytes(window, static_cast<float>(sim_t_));
        std::memcpy(bytes.data() + align_ * n, step.data(), step.size());
        std::vector<std::uint8_t> old;
        for (const std::int64_t v :
             {prev_window_.origin.first, prev_window_.origin.second, prev_window_.size}) {
            put_u32(old, static_cast<std::uint32_t>(i32_of(v)));
        }
        put_f32(old, static_cast<float>(prev_window_.cells_per_tile));
        old.resize(32, 0);
        wgpuQueueWriteBuffer(ref_->queue.get(), old_.get(), 0, old.data(), old.size());
    }
    wgpuQueueWriteBuffer(ref_->queue.get(), steps_.get(), 0, bytes.data(), bytes.size());
    {
        const auto sb = ships_bytes(cfg_, ship_list_);
        wgpuQueueWriteBuffer(ref_->queue.get(), ships_.get(), 0, sb.data(), sb.size());
    }
    sim_t_ += dt * static_cast<double>(n);
    const std::uint32_t groups = (grid_.n + 7) / 8;
    if (resample_pending_) {
        // The new window's own initial state is copied aside (texture 1) and read as `src`; the
        // resampled result is written over texture 0, the state the steps continue from.
        const std::uint32_t nn = grid_.n;
        WGPUTexelCopyTextureInfo from = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        from.texture = grid_.states[0].get();
        WGPUTexelCopyTextureInfo to = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        to.texture = grid_.states[1].get();
        const WGPUExtent3D ext = {nn, nn, 1};
        wgpuCommandEncoderCopyTextureToTexture(encoder, &from, &to, &ext);
        std::array<WGPUBindGroupEntry, 9> e{};
        for (std::size_t i = 0; i < e.size(); ++i) {
            e[i] = WGPU_BIND_GROUP_ENTRY_INIT;
            e[i].binding = static_cast<std::uint32_t>(i);
        }
        e[0].buffer = params_.get();
        e[0].size = kParamsBytes;
        e[1].buffer = steps_.get();
        e[1].size = kStepBytes;
        e[2].textureView = grid_.views[1].get();
        e[3].textureView = grid_.views[0].get();
        e[4].textureView = grid_.bathy_view.get();
        e[5].buffer = ships_.get();
        e[5].size = kShipsBytes;
        e[6].buffer = old_.get();
        e[6].size = 32;
        e[7].textureView = prev_grid_->views[0].get();
        e[8].buffer = outlets_.get();
        e[8].size = kOutletBytes;
        WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        bd.label = sv("fluid resample");
        bd.layout = layout_.get();
        bd.entryCount = e.size();
        bd.entries = e.data();
        const BindGroup bg(wgpuDeviceCreateBindGroup(ref_->device.get(), &bd));
        WGPUComputePassDescriptor rd = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
        rd.label = sv("fluid resample");
        const WGPUComputePassEncoder rp = wgpuCommandEncoderBeginComputePass(encoder, &rd);
        const auto off = static_cast<std::uint32_t>(align_ * n);
        wgpuComputePassEncoderSetPipeline(rp, resample_pipe_.get());
        wgpuComputePassEncoderSetBindGroup(rp, 0, bg.get(), 1, &off);
        wgpuComputePassEncoderDispatchWorkgroups(rp, groups, groups, 1);
        wgpuComputePassEncoderEnd(rp);
        wgpuComputePassEncoderRelease(rp);
        // The replaced grid is kept for the next window of its size; the commands above still read
        // it and are ordered before any later write.
        spare_ = std::move(prev_grid_);
        prev_grid_.reset();
        resample_pending_ = false;
        ++resamples_;
    }
    if (n == 0) {
        return true;
    }
    WGPUComputePassDescriptor cd = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
    cd.label = sv("fluid");
    cd.timestampWrites = timestamps;
    const WGPUComputePassEncoder pass = wgpuCommandEncoderBeginComputePass(encoder, &cd);
    for (std::uint64_t k = 0; k < n; ++k) {
        const auto off = static_cast<std::uint32_t>(align_ * k);
        wgpuComputePassEncoderSetPipeline(pass, vel_pipe_.get());
        wgpuComputePassEncoderSetBindGroup(pass, 0, grid_.bind_a.get(), 1, &off);
        wgpuComputePassEncoderDispatchWorkgroups(pass, groups, groups, 1);
        wgpuComputePassEncoderSetPipeline(pass, eta_pipe_.get());
        wgpuComputePassEncoderSetBindGroup(pass, 0, grid_.bind_b.get(), 1, &off);
        wgpuComputePassEncoderDispatchWorkgroups(pass, groups, groups, 1);
    }
    wgpuComputePassEncoderEnd(pass);
    wgpuComputePassEncoderRelease(pass);
    return true;
}

namespace {

/// Depth and initial state of a rectangle of cells, in the storage layout of
/// the textures (4 and 16 bytes per cell, little-endian floats, rows of
/// `pw` cells).
struct Piece {
    std::int64_t x0 = 0, y0 = 0;
    /// Storage column and row of the first cell.
    std::size_t sx = 0, sy = 0;
    std::uint32_t pw = 0, ph = 0;
    std::vector<std::uint8_t> depth, state;
};

/// [a0, a1) cut where it wraps around the ring storage of `n` cells.
std::vector<std::pair<std::int64_t, std::int64_t>> ring_split(std::int64_t a0, std::int64_t a1,
                                                              std::int64_t n) {
    const std::int64_t s0 = ((a0 % n) + n) % n;
    const std::int64_t len = a1 - a0;
    std::vector<std::pair<std::int64_t, std::int64_t>> out;
    if (s0 + len <= n) {
        out.emplace_back(a0, a1);
    } else {
        out.emplace_back(a0, a0 + (n - s0));
        out.emplace_back(a0 + (n - s0), a1);
    }
    return out;
}

/// A diagonal pan adds two strips, each split into as many as four pieces at
/// ring boundaries. Use a single team for the entire update, including small
/// fragments that previously spawned a fresh team for a few rows each.
std::vector<Piece> compute_pieces(const fluid::FluidConfig& cfg, const fluid::Swell& comps,
                                  const fluid::FluidWindow& window,
                                  std::span<const fluid::CellRect> rects,
                                  const fluid::DepthFn& depth, float t, std::size_t threads,
                                  const std::atomic<bool>* cancel) {
    // The floats are written as they are in memory.
    static_assert(std::endian::native == std::endian::little);
    std::vector<Piece> out;
    std::size_t cells = 0;
    for (const auto& r : rects) {
        for (const auto& [x0, x1] : ring_split(r.x0, r.x1, window.size)) {
            for (const auto& [y0, y1] : ring_split(r.y0, r.y1, window.size)) {
                if (cancel && cancel->load(std::memory_order_relaxed)) {
                    return {};
                }
                Piece& p = out.emplace_back();
                p.x0 = x0;
                p.y0 = y0;
                p.pw = static_cast<std::uint32_t>(x1 - x0);
                p.ph = static_cast<std::uint32_t>(y1 - y0);
                std::tie(p.sx, p.sy) = window.storage(x0, y0);
                const std::size_t count = std::size_t{p.pw} * p.ph;
                cells += count;
                p.depth.resize(count * 4);
                p.state.resize(count * 16);
            }
        }
    }
    const std::size_t n = std::max<std::size_t>(1, std::min(threads, cells / 16384));
    auto work = [&](std::size_t band) {
        if (cancel && band != 0) {
            lower_thread_priority();
        }
        for (auto& p : out) {
            const std::size_t end = p.ph * (band + 1) / n;
            for (std::size_t row = p.ph * band / n; row < end; ++row) {
                if (cancel && cancel->load(std::memory_order_relaxed)) {
                    return;
                }
                const std::int64_t y = p.y0 + static_cast<std::int64_t>(row);
                for (std::size_t col = 0; col < p.pw; ++col) {
                    const std::int64_t x = p.x0 + static_cast<std::int64_t>(col);
                    const auto [px, py] = window.cell_centre(x, y);
                    const float d = depth(px, py);
                    const fluid::Cell s = fluid::reset_cell(cfg, comps, window, {x, y}, t, d);
                    const std::size_t i = row * p.pw + col;
                    std::memcpy(p.depth.data() + i * 4, &d, 4);
                    std::memcpy(p.state.data() + i * 16, s.data(), 16);
                }
            }
        }
    };
    {
        // Joins when it goes out of scope, as std::jthread would (the Android NDK's libc++ has none).
        struct Joined {
            std::thread thread;
            explicit Joined(std::thread t) : thread(std::move(t)) {}
            Joined(Joined&&) = default;
            ~Joined() {
                if (thread.joinable()) {
                    thread.join();
                }
            }
        };
        std::vector<Joined> pool;
        pool.reserve(n - 1);
        for (std::size_t band = 1; band < n; ++band) {
            pool.emplace_back(std::thread(work, band));
        }
        work(0);
    }
    return out;
}

/// Writes rows [r0, r1) of `p` into the depth and state textures.
void write_rows(WGPUQueue q, WGPUTexture bathy, WGPUTexture state, const Piece& p, std::uint32_t r0,
                std::uint32_t r1) {
    auto write = [&](WGPUTexture tex, const std::vector<std::uint8_t>& data, std::uint32_t bpp) {
        WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        dst.texture = tex;
        dst.origin = {static_cast<std::uint32_t>(p.sx), static_cast<std::uint32_t>(p.sy) + r0, 0};
        WGPUTexelCopyBufferLayout lay = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
        lay.bytesPerRow = p.pw * bpp;
        lay.rowsPerImage = r1 - r0;
        const WGPUExtent3D ext = {p.pw, r1 - r0, 1};
        const std::size_t offset = std::size_t{r0} * p.pw * bpp;
        wgpuQueueWriteTexture(q, &dst, data.data() + offset, std::size_t{r1 - r0} * p.pw * bpp,
                              &lay, &ext);
    };
    write(bathy, p.depth, 4);
    write(state, p.state, 16);
}

} // namespace

/// A window (or strips of new cells) being prepared off the window thread.
struct FluidGpu::Job {
    /// What the thread needs, copied so it never touches the FluidGpu.
    fluid::FluidConfig cfg;
    fluid::Swell comps{};
    fluid::DepthFn depth;
    /// The window to switch to; its cells per tile and size.
    fluid::FluidWindow window;
    std::uint32_t cells_per_tile = 0;
    std::uint32_t size = 0;
    /// A whole new grid (other cells per tile or size, jump) or strips of new
    /// cells written into the grid in use.
    bool whole = false;
    /// Simulation time (s) the cells are initialised at.
    float t = 0.0F;
    std::size_t workers = 1;
    std::vector<fluid::CellRect> rects;
    std::vector<Piece> pieces;
    std::atomic<bool> done{false}, cancel{false};
    /// Upload progress of a whole grid or a large pan staged across frames.
    /// Touched exclusively on the window thread (never accessed by Worker).
    std::optional<Grid> grid;
    std::size_t next_piece = 0;
    std::uint32_t next_row = 0;

    Job() = default;
    Job(const Job&) = delete;
    Job& operator=(const Job&) = delete;
};

struct FluidGpu::Worker {
    std::mutex mu;
    std::condition_variable cv;
    std::shared_ptr<Job> pending;
    std::vector<std::shared_ptr<Job>> garbage;
    bool stop = false;
    std::thread thread;

    void start_if_needed() {
        if (thread.joinable()) {
            return;
        }
        thread = std::thread([this] { run(); });
    }

    void submit(std::shared_ptr<Job> j) {
        std::lock_guard<std::mutex> lk(mu);
        start_if_needed();
        if (pending) {
            pending->cancel.store(true, std::memory_order_release);
            pending->done.store(true, std::memory_order_release);
            garbage.push_back(std::move(pending));
        }
        pending = std::move(j);
        cv.notify_one();
    }

    void discard(std::shared_ptr<Job> j) {
        if (!j) {
            return;
        }
        j->cancel.store(true, std::memory_order_release);
        std::lock_guard<std::mutex> lk(mu);
        if (pending.get() == j.get()) {
            pending.reset();
            j->done.store(true, std::memory_order_release);
        }
        if (thread.joinable()) {
            garbage.push_back(std::move(j));
            cv.notify_one();
        }
    }

    void shutdown() {
        {
            std::lock_guard<std::mutex> lk(mu);
            stop = true;
            if (pending) {
                pending->cancel.store(true, std::memory_order_release);
                pending.reset();
            }
        }
        cv.notify_one();
        if (thread.joinable()) {
            thread.join();
        }
        garbage.clear();
    }

    void run() {
        lower_thread_priority();
        for (;;) {
            std::shared_ptr<Job> j;
            std::vector<std::shared_ptr<Job>> to_free;
            {
                std::unique_lock<std::mutex> lk(mu);
                cv.wait(lk, [this] { return stop || pending != nullptr || !garbage.empty(); });
                to_free.swap(garbage);
                if (pending) {
                    j = std::move(pending);
                } else if (stop) {
                    break;
                }
            }
            to_free.clear();
            if (j) {
                if (!j->cancel.load(std::memory_order_acquire)) {
                    j->pieces = compute_pieces(j->cfg, j->comps, j->window, j->rects, j->depth,
                                               j->t, j->workers, &j->cancel);
                }
                if (j->cancel.load(std::memory_order_acquire)) {
                    j->pieces.clear();
                    j->pieces.shrink_to_fit();
                }
                j->done.store(true, std::memory_order_release);
                j.reset();
            }
        }
    }

    ~Worker() { shutdown(); }
};

FluidGpu::FluidGpu() : worker_(std::make_shared<Worker>()) {}
FluidGpu::~FluidGpu() {
    if (job_) {
        job_->cancel.store(true, std::memory_order_release);
        job_->grid.reset();
        job_.reset();
    }
    if (worker_) {
        worker_->shutdown();
    }
}
FluidGpu::FluidGpu(FluidGpu&&) noexcept = default;
FluidGpu& FluidGpu::operator=(FluidGpu&&) noexcept = default;

void FluidGpu::set_background(bool on) {
    if (!on) {
        // A job in flight belongs to the background mode: drop it (the
        // window in use stays).
        retire_job();
    }
    background_ = on;
}

void FluidGpu::free_job_in_background(std::shared_ptr<Job> job) {
    if (!job) {
        return;
    }
    // Keep all GPU resource release/reuse strictly on the window thread (never on a worker
    // racing wgpuQueueSubmit or wgpu-hal's Vulkan allocator): recycle the grid into spare_ when
    // possible, else release it here, then let the persistent worker free the CPU piece buffers.
    if (job->grid) {
        if (!spare_) {
            spare_ = std::move(job->grid);
            job->grid.reset();
        } else {
            const auto slot =
                release_ring_->begin(std::chrono::steady_clock::now().time_since_epoch().count());
            job->grid.reset();
            release_ring_->end(slot, std::chrono::steady_clock::now().time_since_epoch().count());
        }
    }
    if (worker_) {
        worker_->discard(std::move(job));
    }
}

void FluidGpu::drop_window() {
    retire_job();
    window_.reset();
    if (prev_grid_) {
        spare_ = std::move(prev_grid_); // a window that is dropped carries nothing over
        prev_grid_.reset();
    }
    resample_pending_ = false;
}

void FluidGpu::retire_job() {
    if (!job_) {
        return;
    }
    free_job_in_background(std::move(job_));
}

void FluidGpu::prepare_window(WGPUCommandEncoder encoder, std::uint32_t cells_per_tile,
                              std::pair<float, float> centre,
                              std::uint32_t size, double target, const fluid::DepthFn& depth,
                              std::size_t threads) {
    // On a continuous zoom the required span can shrink by one 64-cell
    // step per frame. Finish an already large enough grid before allocating
    // another. Apply the same rule to a spare grid on a scale change, but
    // never grow a live grid that already fits or change the cells per tile.
    if (window_ && (cells_per_tile != window_->cells_per_tile || size != grid_.n)) {
        const auto fits = [size](std::uint32_t n) {
            return n >= size && n - size <= size / 8;
        };
        if (job_ && job_->cells_per_tile == cells_per_tile && fits(job_->size)) {
            size = job_->size;
        } else if (spare_ && fits(spare_->n)) {
            size = spare_->n;
        }
    }
    // Cancel obsolete strips as well as whole windows. A minimap click can move
    // the centre entirely off the pending grid without changing size or scale.
    if (job_) {
        const auto desired = fluid::FluidWindow::with_cells(cells_per_tile, centre, size);
        if (job_->cells_per_tile != cells_per_tile || job_->size != size ||
            !job_->window.rect().contains(desired.origin.first + desired.size / 2,
                                          desired.origin.second + desired.size / 2)) {
            retire_job();
        }
    }
    // 2. Upload a finished job (a whole grid over several frames).
    if (job_ && job_->done.load(std::memory_order_acquire) && apply_job(encoder, *job_)) {
        // apply_job has moved the completed grid into use. Never recycle
        // the moved-from slot. The worker can still be releasing captured
        // data after publishing done, so join it with the CPU pieces off
        // the render thread, just as for cancelled work.
        job_->grid.reset();
        free_job_in_background(std::move(job_));
    }
    if (job_) {
        return;
    }
    // 3. Start the next one if the window has to change.
    fluid::FluidWindow moved;
    std::vector<fluid::CellRect> rects;
    if (!window_ || cells_per_tile != window_->cells_per_tile || size != grid_.n) {
        moved = fluid::FluidWindow::with_cells(cells_per_tile, centre, size);
        rects = {moved.rect()};
    } else {
        moved = *window_;
        rects = moved.recentre(centre, cfg_.recentre_cells);
        if (rects.empty()) {
            return;
        }
    }
    auto job = std::make_shared<Job>();
    job->cfg = cfg_;
    job->comps = comps_;
    job->depth = depth;
    job->window = moved;
    job->cells_per_tile = cells_per_tile;
    job->size = size;
    job->rects = std::move(rects);
    job->whole = job->rects.size() == 1 && job->rects.front() == moved.rect();
    job->t = static_cast<float>(job->whole ? target : sim_t_);
    job->workers = std::clamp<std::size_t>(threads / 2, 1, 8);
    // Allocate or reuse the whole GPU grid on the window thread before starting the CPU worker:
    // creating Vulkan textures/bind groups at lowered priority off-thread contends with wgpu-hal's
    // device allocator lock during rotation bursts and triggers priority inversion / device loss.
    std::size_t cells = 0;
    for (const auto& r : job->rects) {
        cells += static_cast<std::size_t>((r.x1 - r.x0) * (r.y1 - r.y0));
    }
    // A diagonal move just short of a full jump can still expose nearly
    // the whole window. Stage large strips with the same budget as a jump.
    if (job->whole || cells * 20 > std::min<std::size_t>(upload_bytes_per_frame, 8u << 20)) {
        if (spare_ && spare_->n == job->size) {
            job->grid = std::move(spare_);
            spare_.reset();
        } else {
            const auto slot =
                build_ring_->begin(std::chrono::steady_clock::now().time_since_epoch().count());
            job->grid = make_grid(job->size);
            build_ring_->end(slot, std::chrono::steady_clock::now().time_since_epoch().count());
        }
    }
    if (!worker_) {
        worker_ = std::make_shared<Worker>();
    }
    job_ = job;
    worker_->submit(std::move(job));
}

bool FluidGpu::apply_job(WGPUCommandEncoder encoder, Job& j) {
    const WGPUQueue q = ref_->queue.get();
    if (!j.grid) {
        for (const auto& p : j.pieces) {
            write_rows(q, grid_.bathy.get(), grid_.states[0].get(), p, 0, p.ph);
        }
        window_ = j.window;
        return true;
    }
    // Slices of at most 1 MiB until the byte or time budget of the frame is
    // spent (the first slice always goes).
    constexpr std::size_t kSlice = std::size_t{1} << 20;
    const auto begin = std::chrono::steady_clock::now();
    std::size_t budget = std::max<std::size_t>(upload_bytes_per_frame, 1);
    bool first = true;
    while (j.next_piece < j.pieces.size() && budget > 0) {
        if (!first && upload_budget_ms > 0.0 &&
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin)
                    .count() >= upload_budget_ms) {
            break;
        }
        first = false;
        const Piece& p = j.pieces[j.next_piece];
        const std::size_t row_bytes = std::size_t{p.pw} * 20;
        const auto rows = static_cast<std::uint32_t>(
            std::clamp<std::size_t>(std::min(budget, kSlice) / row_bytes, 1, p.ph - j.next_row));
        write_rows(q, j.grid->bathy.get(), j.grid->states[0].get(), p, j.next_row,
                   j.next_row + rows);
        j.next_row += rows;
        budget -= std::min(budget, std::size_t{rows} * row_bytes);
        if (j.next_row >= p.ph) {
            ++j.next_piece;
            j.next_row = 0;
        }
    }
    if (j.next_piece < j.pieces.size()) {
        return false;
    }
    if (!j.whole) {
        // Keep simulating the old view until every new strip is uploaded. At
        // the swap copy the live overlap exactly, including waves and foam.
        // Ring texel coordinates agree since both windows have the same size.
        const auto a = window_->rect(), b = j.window.rect();
        for (const auto& [x0, x1] : ring_split(std::max(a.x0, b.x0), std::min(a.x1, b.x1), j.size)) {
            for (const auto& [y0, y1] :
                 ring_split(std::max(a.y0, b.y0), std::min(a.y1, b.y1), j.size)) {
                const auto [sx, sy] = j.window.storage(x0, y0);
                const WGPUExtent3D extent{static_cast<std::uint32_t>(x1 - x0),
                                          static_cast<std::uint32_t>(y1 - y0), 1};
                auto copy = [&](WGPUTexture src, WGPUTexture dst) {
                    WGPUTexelCopyTextureInfo from = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
                    from.texture = src;
                    from.origin = {static_cast<std::uint32_t>(sx), static_cast<std::uint32_t>(sy), 0};
                    auto to = from;
                    to.texture = dst;
                    wgpuCommandEncoderCopyTextureToTexture(encoder, &from, &to, &extent);
                };
                copy(grid_.bathy.get(), j.grid->bathy.get());
                copy(grid_.states[0].get(), j.grid->states[0].get());
            }
        }
        spare_ = std::move(grid_);
        grid_ = std::move(*j.grid);
        window_ = j.window;
        return true;
    }
    // A far jump has no old waves to carry. Avoid a full texture copy and
    // resample dispatch, but keep the running clock so we do not catch up
    // every step spent waiting for the new window.
    const auto overlaps = [](const fluid::FluidWindow& from, const fluid::FluidWindow& to) {
        const auto a = from.rect(), b = to.rect();
        const double ac = from.cells_per_tile, bc = to.cells_per_tile;
        return static_cast<double>(a.x0) / ac < static_cast<double>(b.x1) / bc &&
               static_cast<double>(a.y0) / ac < static_cast<double>(b.y1) / bc &&
               static_cast<double>(a.x1) / ac > static_cast<double>(b.x0) / bc &&
               static_cast<double>(a.y1) / ac > static_cast<double>(b.y0) / bc;
    };
    const bool running = carry_waves_over && window_ && grid_.n > 0;
    if (running && overlaps(*window_, j.window)) {
        // The waves of the window being replaced carry over (resample_state, recorded by the next
        // update): a zoom must not restart them at rest.
        prev_grid_ = std::move(grid_);
        prev_window_ = *window_;
        prev_sim_t_ = sim_t_;
        resample_pending_ = true;
    } else {
        spare_ = std::move(grid_);
    }
    grid_ = std::move(*j.grid);
    window_ = j.window;
    ++window_serial_;
    sim_t_ = running ? std::max(sim_t_, static_cast<double>(j.t)) : static_cast<double>(j.t);
    return true;
}

void FluidGpu::fill(const fluid::FluidWindow& window, fluid::CellRect r,
                    const fluid::DepthFn& depth, float t, std::size_t threads) const {
    const WGPUQueue q = ref_->queue.get();
    for (const auto& p :
         compute_pieces(cfg_, comps_, window, std::span{&r, 1}, depth, t, threads, nullptr)) {
        write_rows(q, grid_.bathy.get(), grid_.states[0].get(), p, 0, p.ph);
    }
}

} // namespace anno::render::gpu
