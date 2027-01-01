#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <future>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <utility>

#include <anno/render/direct_instances.hpp>
#include <anno/render/gpu.hpp>
#include <anno/render/gpu_fluid.hpp>
#include <anno/render/residency.hpp>
#include <anno/render/river_dynamics.hpp>
#include <anno/render/shaders.hpp>

#include "thread_priority.hpp"

namespace anno::render::gpu {

namespace {

using Clock = std::chrono::steady_clock;

double ms_since(Clock::time_point t) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}

/// Format of the terrain-height textures.
constexpr WGPUTextureFormat kTerrainFormat = WGPUTextureFormat_R16Uint;
/// Bytes of one sprite instance (see sprite_vs in gpu.wgsl).
constexpr std::uint64_t kInstanceBytes = 32;
/// A sprite instance whose `size` words carry the frame's size in their high halves is
/// a frame of the built ancestor reduced by 2^shift, the shift in flag bits 18-21
/// (struct SpriteOut and sprite_reduced in gpu.wgsl); ordinary instances have 0 there.
/// Most halvings a ship is drawn at: 2^10 source pixels per output pixel, past which
/// the frame (a few hundred pixels) is under one pixel. The shift is a 4-bit field.
constexpr unsigned kMaxShipShift = 10;
/// Bytes of the frame uniform (see Frame in gpu.wgsl).
constexpr std::uint64_t kFrameUniformBytes = 144;
/// Bytes of the patch uniform (see PatchU in gpu.wgsl).
constexpr std::uint64_t kPatchUniformBytes = 32;

/// Little-endian byte writer for uniforms and instances.
struct Bytes {
    std::vector<std::uint8_t> b;
    void u32(std::uint32_t v) {
        for (int i = 0; i < 4; ++i) {
            b.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
        }
    }
    void i32(std::int32_t v) { u32(static_cast<std::uint32_t>(v)); }
    void f32(float v) {
        std::uint32_t u = 0;
        std::memcpy(&u, &v, 4);
        u32(u);
    }
};

WGPUBindGroupLayoutEntry texture_entry(std::uint32_t binding, WGPUTextureSampleType sample,
                                       WGPUTextureViewDimension dim) {
    WGPUBindGroupLayoutEntry e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    e.binding = binding;
    e.visibility = WGPUShaderStage_Fragment;
    e.texture.sampleType = sample;
    e.texture.viewDimension = dim;
    e.texture.multisampled = 0;
    return e;
}

WGPUBindGroupLayoutEntry uniform_entry(std::uint32_t binding) {
    WGPUBindGroupLayoutEntry e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    e.binding = binding;
    e.visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    e.buffer.type = WGPUBufferBindingType_Uniform;
    return e;
}

constexpr WGPUTextureSampleType kFloat = WGPUTextureSampleType_UnfilterableFloat;

BindGroupLayout layout(WGPUDevice d, std::string_view label,
                       const std::vector<WGPUBindGroupLayoutEntry>& entries) {
    WGPUBindGroupLayoutDescriptor desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    desc.label = sv(label);
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    return BindGroupLayout(wgpuDeviceCreateBindGroupLayout(d, &desc));
}

WGPUBindGroupEntry view_entry(std::uint32_t binding, WGPUTextureView v) {
    WGPUBindGroupEntry e = WGPU_BIND_GROUP_ENTRY_INIT;
    e.binding = binding;
    e.textureView = v;
    return e;
}

WGPUBindGroupEntry buffer_entry(std::uint32_t binding, WGPUBuffer b, std::uint64_t size) {
    WGPUBindGroupEntry e = WGPU_BIND_GROUP_ENTRY_INIT;
    e.binding = binding;
    e.buffer = b;
    e.offset = 0;
    e.size = size;
    return e;
}

/// A compute-visible storage buffer binding layout entry (read-only or
/// read-write). The GPU chunk-build pass (T11 stage 2a) binds its record, bin,
/// clip, frame-table, keel and output buffers this way.
WGPUBindGroupLayoutEntry storage_entry(std::uint32_t binding, bool read_write) {
    WGPUBindGroupLayoutEntry e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    e.binding = binding;
    e.visibility = WGPUShaderStage_Compute;
    e.buffer.type =
        read_write ? WGPUBufferBindingType_Storage : WGPUBufferBindingType_ReadOnlyStorage;
    return e;
}

/// A compute-visible uniform buffer binding layout entry.
WGPUBindGroupLayoutEntry uniform_compute_entry(std::uint32_t binding) {
    WGPUBindGroupLayoutEntry e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    e.binding = binding;
    e.visibility = WGPUShaderStage_Compute;
    e.buffer.type = WGPUBufferBindingType_Uniform;
    return e;
}

/// A compute-visible sampled-texture binding layout entry (the chunk-build
/// pass reads the static sprite atlas, an unfilterable-float 2D array).
WGPUBindGroupLayoutEntry texture_compute_entry(std::uint32_t binding) {
    WGPUBindGroupLayoutEntry e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    e.binding = binding;
    e.visibility = WGPUShaderStage_Compute;
    e.texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
    e.texture.viewDimension = WGPUTextureViewDimension_2DArray;
    e.texture.multisampled = 0;
    return e;
}

/// texture_compute_entry for an unsigned-integer 2D array (the chunk atlas's z plane).
WGPUBindGroupLayoutEntry texture_compute_entry_uint(std::uint32_t binding) {
    WGPUBindGroupLayoutEntry e = texture_compute_entry(binding);
    e.texture.sampleType = WGPUTextureSampleType_Uint;
    return e;
}

Texture make_texture(WGPUDevice d, std::string_view label, WGPUTextureFormat format,
                     std::uint32_t w, std::uint32_t h, std::uint32_t layers,
                     WGPUTextureUsage usage) {
    WGPUTextureDescriptor desc = WGPU_TEXTURE_DESCRIPTOR_INIT;
    desc.label = sv(label);
    desc.usage = usage;
    desc.dimension = WGPUTextureDimension_2D;
    desc.size = {w, h, layers};
    desc.format = format;
    desc.mipLevelCount = 1;
    desc.sampleCount = 1;
    return Texture(wgpuDeviceCreateTexture(d, &desc));
}

TextureView make_view(WGPUTexture t, bool array) {
    WGPUTextureViewDescriptor desc = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    desc.dimension = array ? WGPUTextureViewDimension_2DArray : WGPUTextureViewDimension_2D;
    return TextureView(wgpuTextureCreateView(t, &desc));
}

void write_layer(WGPUQueue q, WGPUTexture t, std::uint32_t layer, std::uint32_t x, std::uint32_t y,
                 std::uint32_t w, std::uint32_t h, std::uint32_t bpp, const void* data,
                 std::size_t size) {
    WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    dst.texture = t;
    dst.mipLevel = 0;
    dst.origin = {x, y, layer};
    dst.aspect = WGPUTextureAspect_All;
    WGPUTexelCopyBufferLayout lay = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    lay.offset = 0;
    lay.bytesPerRow = w * bpp;
    lay.rowsPerImage = h;
    const WGPUExtent3D ext = {w, h, 1};
    wgpuQueueWriteTexture(q, &dst, data, size, &lay, &ext);
}

/// Layers of a texture bound as a 2D array: at least 2. wgpu's GL backend
/// creates a 1-layer texture as a plain 2D texture, which then does not
/// match the shader's texture_2d_array (wrong sprites on llvmpipe/GL, CI
/// 2026-10-18); the extra layer is never read.
constexpr std::uint32_t array_layers(std::uint32_t n) {
    return std::max(n, 2U);
}

/// A 2D texture (or array with `array`) filled from `data`.
std::pair<Texture, TextureView> upload_texture(WGPUDevice d, WGPUQueue q, WGPUTextureFormat format,
                                               std::uint32_t w, std::uint32_t h, std::uint32_t bpp,
                                               const std::vector<std::uint8_t>& data, bool array) {
    Texture t = make_texture(d, "upload", format, w, h, array ? array_layers(1) : 1,
                             WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst |
                                 WGPUTextureUsage_CopySrc);
    write_layer(q, t.get(), 0, 0, 0, w, h, bpp, data.data(), data.size());
    TextureView v = make_view(t.get(), array);
    return {std::move(t), std::move(v)};
}

Buffer make_buffer(WGPUDevice d, std::string_view label, std::uint64_t size,
                   WGPUBufferUsage usage) {
    WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
    desc.label = sv(label);
    desc.size = size;
    desc.usage = usage;
    return Buffer(wgpuDeviceCreateBuffer(d, &desc));
}

/// SeaPattern::steps_at for an uploaded pattern.
std::tuple<std::size_t, std::size_t, float> steps_at(std::size_t steps, std::uint64_t step_ms,
                                                     std::uint64_t time_ms) {
    if (step_ms == 0 || steps < 2) {
        return {0, 0, 0.0F};
    }
    const auto k = static_cast<std::size_t>((time_ms / step_ms) % steps);
    const float frac = static_cast<float>(time_ms % step_ms) / static_cast<float>(step_ms);
    return {k, (k + 1) % steps, frac};
}

} // namespace

std::vector<std::uint8_t> frame_uniform_bytes(const FrameUniform& f) {
    Bytes u;
    u.i32(f.view.x);
    u.i32(f.view.y);
    u.u32(static_cast<std::uint32_t>(std::max(f.view.w, 1)));
    u.u32(static_cast<std::uint32_t>(std::max(f.view.h, 1)));
    u.i32(f.pattern_size.first);
    u.i32(f.pattern_size.second);
    u.u32(f.step0);
    u.u32(f.step1);
    u.f32(f.frac);
    u.f32(f.time_ms);
    u.u32(f.enhanced ? 1U : 0U);
    // tile_w, tile_h, raise, ship_water, objects_water (offsets 44 to 63).
    for (const float v :
         {f.tile_w, f.tile_h, f.raise, f.ship_water ? 1.0F : 0.0F, f.objects_water ? 1.0F : 0.0F}) {
        u.f32(v);
    }
    u.i32(f.fluid_origin.first);
    u.i32(f.fluid_origin.second);
    u.i32(f.fluid_size);
    u.u32(f.fluid_on ? 1U : 0U);
    for (const float v : {f.fluid_cpt, f.river_flow ? 1.0F : 0.0F, f.river_lambda, f.fluid_fade}) {
        u.f32(v);
    }
    u.i32(f.patch_origin.first);
    u.i32(f.patch_origin.second);
    u.i32(f.patch_size.first);
    u.i32(f.patch_size.second);
    u.u32(f.sea_smooth_layer);
    u.f32(f.river_time_ms);
    u.f32(f.world_size.first);
    u.f32(f.world_size.second);
    u.f32(f.grid_offset.first);
    u.f32(f.grid_offset.second);
    u.f32(f.grid_step);
    u.f32(0.0F);
    return std::move(u.b);
}

RiverQuality choose_river_quality(const std::vector<RiverCost>& costs, double gate_ms_per_mpx) {
    // The gate is on what the flow shading adds to the legacy shimmer's pass (the
    // measurement without a tier): the sea pass's own cost is there either way.
    // A driver that reports no time gives a zero: that must not read as "free", so
    // an unmeasured reference or tier never qualifies (Low is the answer).
    double legacy_ms = 0.0;
    bool have_legacy = false;
    for (const RiverCost& rc : costs) {
        if (!rc.quality && rc.measured()) {
            legacy_ms = rc.ms_per_mpx;
            have_legacy = true;
        }
    }
    RiverQuality best = RiverQuality::Low;
    if (!have_legacy) {
        return best;
    }
    for (const RiverCost& rc : costs) {
        if (rc.quality && rc.measured() && rc.ms_per_mpx - legacy_ms <= gate_ms_per_mpx &&
            static_cast<std::uint32_t>(*rc.quality) > static_cast<std::uint32_t>(best)) {
            best = *rc.quality;
        }
    }
    return best;
}

std::vector<std::uint8_t> river_params_bytes(const RiverParams& p, float min_valid,
    std::span<const cascade::Marker> cascades, std::span<const river::Outlet> outlets) {
    Bytes u;
    u.b.reserve(kRiverParamsBytes);
    const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(p.count, kMaxRiverLayers));
    u.u32(n);
    u.u32(static_cast<std::uint32_t>(p.quality));
    for (const float v : {min_valid, p.rapids_base, p.shear_from, p.shear_to, kLowTapGain, 0.0F}) {
        u.f32(v);
    }
    for (std::size_t i = 0; i < kMaxRiverLayers; ++i) {
        const RiverLayer l = i < n ? p.layers[i] : RiverLayer{0.0F, 0.0F, 0.0F, 0.0F, 0.0F};
        for (const float v : {l.scale, l.period_ms, l.amp, l.fades, l.rapids, 0.0F, 0.0F, 0.0F}) {
            u.f32(v);
        }
    }
    const auto nc = std::min(cascades.size(), Scene::kMaxCascades);
    const auto np = std::min(outlets.size(), kMaxPlumes);
    u.u32(static_cast<std::uint32_t>(nc));
    u.u32(static_cast<std::uint32_t>(np));
    u.u32(static_cast<std::uint32_t>(std::count_if(cascades.begin(), cascades.end(),
                                                   [](auto m) { return m.rim_slope != 0.0F; })));
    u.u32(0);
    for (const auto& m : cascades.first(nc)) {
        for (const auto v : {m.lip_x, m.lip_y, m.pool_x, m.pool_y, m.half_width, m.drop_pixels,
                             m.phase, m.rim_slope}) {
            u.f32(v);
        }
    }
    u.b.resize(kRiverParamsBytes - 32 * kMaxPlumes);
    for (const auto& o : outlets.first(np)) {
        for (const auto v : {o.x, o.y, o.dx, o.dy, o.width, o.discharge, o.speed, o.drop}) {
            u.f32(v);
        }
    }
    u.b.resize(kRiverParamsBytes);
    return std::move(u.b);
}

/// struct Piece in gpu.wgsl: 4 x vec2<i32>, a u32 and padding.
constexpr std::size_t kPieceBytes = 48;
/// Distance of two pieces in the piece buffer: the dynamic offset alignment every
/// WebGPU device guarantees (minUniformBufferOffsetAlignment is at most 256).
constexpr std::size_t kPieceStride = 256;
/// Bytes of the resample uniform (struct Scale in gpu.wgsl): four 4-byte words
/// of the scale, the offset and the filter, then the grid size, taps and padding.
constexpr std::size_t kScaleBytes = 32;

/// The passes of render() that GpuLimits::gpu_timing times (GpuPassTimes), in the order
/// they are recorded; measure_river_cost's pass counts as Sea.
enum class TimedPass : std::uint8_t { Fluid, Terrain, Under, Sea, Objects, Resample, River };
constexpr std::size_t kTimedPasses = 7;
/// Bytes between two passes' ticks in the resolve buffer: WebGPU wants a resolve's
/// destination offset to be a multiple of 256.
constexpr std::uint64_t kTimestampSlot = 256;

struct GpuFrame::Impl {
    /// Own references to the device (the Context may move or go away).
    std::unique_ptr<DeviceRef> ref;
    GpuLimits limits;
    std::string adapter_name;
    bool set_up = false; ///< ensure_ready() has run
    bool rendered = false; ///< render() has run
    void compile_pipelines(bool ui, bool world);
    void finish_setup(GpuFrame& f);
    std::size_t empty_history_allowance = 0;
    std::optional<Clock::time_point> chunk_deadline;
    /// The device's maxTextureArrayLayers (atlas growth stops there).
    std::uint32_t max_layers = 1;
    /// Device limits the GPU ground pass needs (gg_init).
    std::uint32_t max_storage_per_stage = 0;
    std::uint64_t max_storage_binding = 0;
    /// The adapter kind (for the atlas budget default, gpu-chunks.md 4.3 rule 6).
    WGPUAdapterType adapter_type = WGPUAdapterType_Unknown;
    /// The wave simulation's cells per screen pixel at most (0 = no bound), and whether
    /// the bound turned it off in the last frame that asked for it.
    double fluid_cells_cap = 0.0;
    bool fluid_off = false;
    /// The tile position the last update_fluid centred the wave window on (GpuStats::fluid_centre).
    std::pair<float, float> fluid_centre{0.0F, 0.0F};
    /// The cross-fade weight of the last frame uniform (GpuStats::fluid_fade).
    float fluid_fade_drawn = 1.0F;
    bool atlas_full_reported = false;
    WGPUTextureFormat format = WGPUTextureFormat_RGBA8Unorm;
    ShaderModule module;
    BindGroupLayout frame_layout, chunk_layout, atlas_layout, empty_layout, piece_layout,
        scale_layout;
    /// The resample pass of a continuous zoom (struct Scale in gpu.wgsl): its
    /// pipeline, uniform, and the offscreen scene grid it reads.
    PipelineLayout scale_pl;
    RenderPipeline scale_pipe;
    Buffer scale_uniform;
    struct CachedScaleBind {
        WGPUBuffer uniform = nullptr;
        WGPUTextureView scene = nullptr;
        std::uint64_t scene_gen = 0;
        BindGroup bind;
    } scale_bind_cache;
    /// scale_fast_fs (GpuLimits::tile_gpu): the same uniform and grid, read through a filter.
    BindGroupLayout scale_fast_layout;
    PipelineLayout scale_fast_pl;
    RenderPipeline scale_fast_pipe;
    Sampler scale_sampler;
    CachedScaleBind scale_fast_bind_cache;
    struct FrameBindKey {
        WGPUBuffer frame_u = nullptr;
        WGPUTextureView under = nullptr;
        WGPUTextureView sprite = nullptr;
        WGPUTextureView filled = nullptr;
        WGPUTextureView terrain = nullptr;
        WGPUTextureView fluid_state = nullptr;
        WGPUTextureView fluid_depth = nullptr;
        WGPUBuffer river_u = nullptr;
        WGPUBuffer dyn_buf = nullptr;
        WGPUTextureView obj_depth = nullptr;
        std::uint64_t under_gen = 0;
        std::uint64_t sea_gen = 0;
        bool operator==(const FrameBindKey&) const = default;
    };
    struct CachedFrameBind {
        FrameBindKey key{};
        BindGroup bind;
    };
    // Slot 0 = pass1 (under == nullptr), slot 1 = pass2 (under != nullptr): zero per-frame
    // wgpuDeviceCreateBindGroup churn when targets/seas/fluid stay unchanged.
    std::array<CachedFrameBind, 3> frame_bind_cache;
    struct PatchFrameBindKey {
        WGPUBuffer frame_u = nullptr;
        WGPUTextureView under = nullptr;
        WGPUTextureView sprite = nullptr;
        WGPUBuffer river_u = nullptr;
        WGPUBuffer dyn_buf = nullptr;
        std::uint64_t under_gen = 0;
        std::uint64_t sea_gen = 0;
        bool operator==(const PatchFrameBindKey&) const = default;
    };
    struct CachedPatchFrameBind {
        PatchFrameBindKey key{};
        BindGroup bind;
    } patch_frame_bind_cache;
    std::uint64_t next_res_gen = 1;
    std::uint64_t under_gen = 0;
    std::uint64_t scene_gen = 0;
    std::uint64_t sea_gen = 0;
    std::uint32_t max_tex_2d = 8192u;
    mutable std::mutex device_scope_mu;

    void invalidate_frame_bind_caches() {
        for (auto& slot : frame_bind_cache) {
            slot.bind.reset();
            slot.key = {};
        }
        patch_frame_bind_cache.bind.reset();
        patch_frame_bind_cache.key = {};
        scale_bind_cache.bind.reset();
        scale_bind_cache.uniform = nullptr;
        scale_bind_cache.scene = nullptr;
        scale_bind_cache.scene_gen = 0;
        scale_fast_bind_cache = {};
    }
    struct FrameDraw {
        WGPUBindGroup bind;
        std::uint32_t piece_offset;
        std::uint32_t flags;
        bool fading = false;
    };
    std::vector<FrameDraw> frame_draws_scratch;
    std::vector<std::uint8_t> frame_pieces_scratch;
    std::vector<WGPUBindGroup> patch_chunks_scratch;
    std::vector<std::uint8_t> last_pieces_uploaded;
    std::vector<std::uint8_t> last_river_bytes;
    /// The UI overlay pass (ADR 0004 R1, gpu.wgsl's own comment above ui_overlay_fs): its own
    /// pipeline (reusing scale_vs) and the texture the caller's RGBA image is uploaded into every
    /// call that has one. Created lazily, at the caller's own fixed size (never resized smaller -
    /// this draws at exactly that size or not at all, so there is nothing to shrink for).
    BindGroupLayout ui_overlay_layout;
    PipelineLayout ui_overlay_pl;
    RenderPipeline ui_overlay_pipe;
    Texture ui_overlay_tex;
    TextureView ui_overlay_view;
    BindGroup ui_overlay_bind;
    std::uint32_t ui_overlay_w = 0, ui_overlay_h = 0;
    std::uint64_t ui_overlay_rev = 0;
    const assets::Rgba* ui_overlay_src = nullptr;
    /// GpuFrame::set_ui_overlay_rows, consumed by the next render.
    using RowBand = std::pair<std::uint32_t, std::uint32_t>;
    std::vector<RowBand> ui_overlay_rows;
    bool ui_partial = false;
    // Secondary window-resolution floating UI layer composited above `ui_overlay` in the same pass.
    Texture ui_float_tex;
    TextureView ui_float_view;
    BindGroup ui_float_bind;
    std::uint32_t ui_float_w = 0, ui_float_h = 0;
    std::uint64_t ui_float_rev = 0;
    const assets::Rgba* ui_float_src = nullptr;
    const assets::Rgba* pending_float_overlay = nullptr;
    std::uint64_t pending_float_rev = 0;
    std::optional<RowBand> pending_float_rows;

    void upload_float_overlay(const assets::Rgba& overlay, std::uint64_t revision,
                              std::optional<RowBand> rows, bool recreated) {
        if (!recreated && revision != 0 && revision == ui_float_rev && ui_float_src == &overlay) {
            return;
        }
        if (!rows || recreated) {
            write_layer(queue(), ui_float_tex.get(), 0, 0, 0, overlay.width, overlay.height, 4,
                        overlay.pixels.data(), overlay.pixels.size());
        } else {
            const std::size_t stride = std::size_t{overlay.width} * 4;
            const auto y0 = std::min(rows->first, static_cast<std::uint32_t>(overlay.height));
            const auto y1 = std::min(rows->second, static_cast<std::uint32_t>(overlay.height));
            if (y0 < y1) {
                write_layer(queue(), ui_float_tex.get(), 0, 0, y0, overlay.width, y1 - y0, 4,
                            overlay.pixels.data() + y0 * stride, (y1 - y0) * stride);
            }
        }
        ui_float_rev = revision;
        ui_float_src = &overlay;
    }

    /// GpuLimits::tile_gpu: which blocks of the overlay hold a visible pixel, row by row.
    static constexpr std::uint32_t kUiBlockW = 64, kUiBlockH = 32;
    std::vector<std::uint8_t> ui_blocks;
    std::uint32_t ui_blocks_x = 0, ui_blocks_y = 0;
    Buffer ui_block_buf;
    std::uint64_t ui_block_cap = 0;

    /// Looks for visible pixels in the blocks that touch the rows [first, end).
    void scan_ui_blocks(const assets::Rgba& overlay, std::uint32_t first, std::uint32_t end) {
        const std::uint32_t w = overlay.width, h = overlay.height;
        const std::uint32_t nx = (w + kUiBlockW - 1) / kUiBlockW;
        const std::uint32_t ny = (h + kUiBlockH - 1) / kUiBlockH;
        if (nx != ui_blocks_x || ny != ui_blocks_y) {
            ui_blocks_x = nx;
            ui_blocks_y = ny;
            ui_blocks.assign(std::size_t{nx} * ny, 0);
            first = 0;
            end = h;
        }
        for (std::uint32_t by = first / kUiBlockH; by < ny && by * kUiBlockH < end; ++by) {
            std::uint8_t* const row = ui_blocks.data() + std::size_t{by} * nx;
            std::fill_n(row, nx, std::uint8_t{0});
            const std::uint32_t y1 = std::min(h, (by + 1) * kUiBlockH);
            for (std::uint32_t y = by * kUiBlockH; y < y1; ++y) {
                const std::uint8_t* const line =
                    overlay.pixels.data() + std::size_t{y} * w * 4;
                for (std::uint32_t bx = 0; bx < nx; ++bx) {
                    if (row[bx] != 0) {
                        continue;
                    }
                    const std::uint32_t x1 = std::min(w, (bx + 1) * kUiBlockW);
                    std::uint8_t any = 0;
                    for (std::uint32_t x = bx * kUiBlockW; x < x1; ++x) {
                        any = static_cast<std::uint8_t>(any | line[std::size_t{x} * 4 + 3]);
                    }
                    row[bx] = any != 0 ? 1 : 0;
                }
            }
        }
    }

    /// Uploads a rectangle per run of blocks to draw on a `tw` x `th` target; returns their number.
    /// `rect` (x0, y0, x1, y1): the overlay is stretched onto it, and the filter reaches one pixel
    /// into the neighbours, whose blocks are then drawn too.
    std::uint32_t upload_ui_blocks(std::uint32_t w, std::uint32_t h, std::uint32_t tw,
                                   std::uint32_t th, const std::optional<std::array<int, 4>>& rect) {
        const auto shown = [&](std::uint32_t bx, std::uint32_t by) {
            if (!rect) {
                return ui_blocks[std::size_t{by} * ui_blocks_x + bx] != 0;
            }
            for (std::uint32_t y = by > 0 ? by - 1 : 0; y < std::min(ui_blocks_y, by + 2); ++y) {
                for (std::uint32_t x = bx > 0 ? bx - 1 : 0; x < std::min(ui_blocks_x, bx + 2); ++x) {
                    if (ui_blocks[std::size_t{y} * ui_blocks_x + x] != 0) {
                        return true;
                    }
                }
            }
            return false;
        };
        // An edge shared by two blocks has the same value in both: no gap and no overlap.
        const std::array<float, 4> on =
            rect ? std::array{static_cast<float>((*rect)[0]), static_cast<float>((*rect)[1]),
                              static_cast<float>((*rect)[2]), static_cast<float>((*rect)[3])}
                 : std::array{0.0F, 0.0F, static_cast<float>(w), static_cast<float>(h)};
        const auto ndc_x = [&](std::uint32_t bx) {
            const float share = static_cast<float>(std::min(w, bx * kUiBlockW)) / static_cast<float>(w);
            return (on[0] + (on[2] - on[0]) * share) / static_cast<float>(tw) * 2.0F - 1.0F;
        };
        const auto ndc_y = [&](std::uint32_t by) {
            const float share = static_cast<float>(std::min(h, by * kUiBlockH)) / static_cast<float>(h);
            return 1.0F - (on[1] + (on[3] - on[1]) * share) / static_cast<float>(th) * 2.0F;
        };
        Bytes u;
        std::uint32_t n = 0;
        for (std::uint32_t by = 0; by < ui_blocks_y; ++by) {
            for (std::uint32_t bx = 0; bx < ui_blocks_x; ++bx) {
                if (!shown(bx, by)) {
                    continue;
                }
                const std::uint32_t from = bx;
                while (bx + 1 < ui_blocks_x && shown(bx + 1, by)) {
                    ++bx;
                }
                u.f32(ndc_x(from));
                u.f32(ndc_y(by));
                u.f32(ndc_x(bx + 1));
                u.f32(ndc_y(by + 1));
                ++n;
            }
        }
        if (n > 0) {
            if (!ui_block_buf || ui_block_cap < u.b.size()) {
                ui_block_cap = std::max<std::uint64_t>(2 * u.b.size(), 4096);
                ui_block_buf = make_buffer(dev(), "ui blocks", ui_block_cap,
                                           WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst);
            }
            wgpuQueueWriteBuffer(queue(), ui_block_buf.get(), 0, u.b.data(), u.b.size());
        }
        return n;
    }

    void upload_overlay(const assets::Rgba& overlay, std::uint64_t revision, bool recreated) {
        const bool partial = std::exchange(ui_partial, false);
        if (!recreated && revision != 0 && revision == ui_overlay_rev && ui_overlay_src == &overlay) {
            return;
        }
        if (!partial || recreated) {
            write_layer(queue(), ui_overlay_tex.get(), 0, 0, 0, overlay.width, overlay.height, 4,
                        overlay.pixels.data(), overlay.pixels.size());
            if (limits.tile_gpu) {
                scan_ui_blocks(overlay, 0, overlay.height);
            }
        } else {
            const std::size_t stride = std::size_t{overlay.width} * 4;
            for (const auto& [first, end] : ui_overlay_rows) {
                const auto y1 = std::min(end, static_cast<std::uint32_t>(overlay.height));
                if (first < y1) {
                    write_layer(queue(), ui_overlay_tex.get(), 0, 0, first, overlay.width, y1 - first,
                                4, overlay.pixels.data() + first * stride, (y1 - first) * stride);
                    if (limits.tile_gpu) {
                        scan_ui_blocks(overlay, first, y1);
                    }
                }
            }
        }
        ui_overlay_rev = revision;
        ui_overlay_src = &overlay;
    }
    /// GpuFrame::set_markers: the pictures lie below each other in one texture, made on first use.
    std::vector<Marker> markers;
    std::vector<const assets::Rgba*> marker_images;
    RenderPipeline marker_pipe;
    Texture marker_tex;
    TextureView marker_view;
    BindGroup marker_bind;
    Buffer marker_buf;
    std::uint64_t marker_cap = 0;

    /// Packs and uploads the markers for a `w` x `h` target; returns how many there are to draw.
    std::uint32_t upload_markers(std::uint32_t w, std::uint32_t h) {
        if (markers.empty() || w == 0 || h == 0) {
            return 0;
        }
        if (!marker_tex) {
            marker_tex = make_texture(dev(), "markers", WGPUTextureFormat_RGBA8Unorm, Marker::kMaxW,
                                      Marker::kMaxH * Marker::kMaxImages, 1,
                                      WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst);
            marker_view = make_view(marker_tex.get(), false);
            const std::array entries = {view_entry(0, marker_view.get())};
            WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
            bd.label = sv("markers");
            bd.layout = ui_overlay_layout.get();
            bd.entryCount = entries.size();
            bd.entries = entries.data();
            marker_bind = BindGroup(wgpuDeviceCreateBindGroup(dev(), &bd));
        }
        Bytes u;
        std::uint32_t n = 0;
        for (const Marker& mk : markers) {
            int mw = mk.w, mh = mk.h, cell_y = -1;
            if (mk.image != nullptr) {
                auto it = std::find(marker_images.begin(), marker_images.end(), mk.image);
                if (it == marker_images.end()) {
                    if (marker_images.size() == Marker::kMaxImages ||
                        mk.image->width > Marker::kMaxW || mk.image->height > Marker::kMaxH) {
                        continue;
                    }
                    it = marker_images.insert(it, mk.image);
                    write_layer(queue(), marker_tex.get(), 0, 0,
                                static_cast<std::uint32_t>(it - marker_images.begin()) *
                                    Marker::kMaxH,
                                mk.image->width, mk.image->height, 4, mk.image->pixels.data(),
                                mk.image->pixels.size());
                }
                mw = mk.image->width;
                mh = mk.image->height;
                cell_y = static_cast<int>(it - marker_images.begin()) *
                         static_cast<int>(Marker::kMaxH);
            }
            if (mw <= 0 || mh <= 0) {
                continue;
            }
            const auto fw = static_cast<float>(w), fh = static_cast<float>(h);
            u.f32(static_cast<float>(mk.x) / fw * 2.0F - 1.0F);
            u.f32(1.0F - static_cast<float>(mk.y) / fh * 2.0F);
            u.f32(static_cast<float>(mk.x + mw) / fw * 2.0F - 1.0F);
            u.f32(1.0F - static_cast<float>(mk.y + mh) / fh * 2.0F);
            u.f32(static_cast<float>(mw));
            u.f32(static_cast<float>(mh));
            u.u32(static_cast<std::uint32_t>(cell_y));
            u.u32(std::uint32_t{mk.colour[0]} | std::uint32_t{mk.colour[1]} << 8U |
                  std::uint32_t{mk.colour[2]} << 16U | std::uint32_t{mk.colour[3]} << 24U);
            ++n;
        }
        if (n > 0) {
            if (!marker_buf || marker_cap < u.b.size()) {
                marker_cap = std::max<std::uint64_t>(2 * u.b.size(), 1024);
                marker_buf = make_buffer(dev(), "markers", marker_cap,
                                         WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst);
            }
            wgpuQueueWriteBuffer(queue(), marker_buf.get(), 0, u.b.data(), u.b.size());
        }
        return n;
    }
    /// GpuFrame::set_ui_overlay_rect, consumed by the next render (UiScale / ui_scaled_fs).
    std::optional<std::array<int, 4>> ui_overlay_rect;
    RenderPipeline ui_scaled_pipe;
    Buffer ui_scaled_uniform;
    BindGroup ui_scaled_bind;
    /// View-space world tile size for black map-edge clipping (0, 0 = disabled).
    std::pair<float, float> world_size{0.0F, 0.0F};
    /// Sea-level translucent cyan water highlight pass (drawn after sea_pipe, before objects_pipe).
    PipelineLayout water_hl_pl;
    RenderPipeline water_hl_pipe;
    Buffer water_hl_buf;
    std::size_t water_hl_cap = 0;
    std::vector<WaterHighlightTile> water_highlights;
    /// Quarter-res R8Unorm territory dim veil pass (reuses ui_overlay_layout & ui_overlay_pl).
    RenderPipeline dim_veil_pipe;
    Texture dim_veil_tex;
    TextureView dim_veil_view;
    BindGroup dim_veil_bind;
    std::uint32_t dim_veil_w = 0, dim_veil_h = 0;
    std::uint64_t dim_veil_rev = 0;
    const std::uint8_t* dim_veil_src = nullptr;
    /// Pixel-exact GPU Range Veil (Pass 2c) & Uniform Building Highlight (Pass 2d).
    static constexpr std::uint64_t kRangeUniformBytes = 752;
    static constexpr std::uint64_t kHlInstanceBytes = 48;
    BindGroupLayout range_layout, hl_atlas_layout;
    PipelineLayout range_veil_pl, building_hl_pl;
    RenderPipeline range_veil_pipe, building_hl_pipe;
    Buffer range_uniform;
    Texture range_terr_tex;
    TextureView range_terr_view;
    BindGroup range_bind;
    std::uint32_t range_terr_w = 0, range_terr_h = 0;
    std::uint64_t range_terr_rev = 0;
    std::optional<RangeOverlaySpec> range_overlay;
    std::vector<std::pair<int, int>> suppressed_anim_tiles;
    std::vector<std::uint8_t> range_terr_buf;
    std::uint64_t range_terr_buf_rev = 0;
    BindGroup hl_atlas_bind;
    WGPUTextureView hl_sig_atlas = nullptr, hl_sig_atlas_z = nullptr;
    Buffer hl_buf;
    std::size_t hl_cap = 0;
    std::uint32_t hl_count = 0;
    std::uint64_t hl_cache_scene_gen = 0, hl_cache_rev = 0;
    const FrameTable* hl_cache_ft = nullptr;
    std::size_t hl_cache_group = 99;
    WGPUTextureView hl_cache_atlas = nullptr;
    std::vector<ObjectRecord> hl_cached_recs;
    /// The reduction of four chunks into one of a derived zoom level (reduce_fs
    /// in gpu.wgsl): group 3 holds one uniform slot per quadrant, bound with a
    /// dynamic offset.
    BindGroupLayout reduce_layout;
    PipelineLayout reduce_pl;
    RenderPipeline reduce_pipe;
    Buffer reduce_uniform;
    BindGroup reduce_bind;
    static constexpr std::uint32_t kReduceSlot = 256; // minUniformBufferOffsetAlignment
    static constexpr std::uint32_t kReduceBytes = 32; // struct ReduceU
    Texture scene_t;
    TextureView scene_v;
    std::pair<std::uint32_t, std::uint32_t> scene_size{0, 0};
    /// When the views asked for began to be below a third of the target's area (shrink_due).
    std::optional<Clock::time_point> scene_small;
    /// Bound at group 1 for the sprite draws, which use no chunk data.
    BindGroup empty_bind;
    PipelineLayout chunk_pl, sprite_pl;
    RenderPipeline ground_pipe, terrain_pipe, objects_pipe, sea_pipe, sprite_pipe, sea_over_pipe;
    /// UI-GHOST-2 dynamic objects patch (group 0 subset + chunk_layout + group 2 patch bindings).
    BindGroupLayout patch_frame_layout, patch_layout;
    PipelineLayout patch_pl;
    RenderPipeline patch_objects_pipe, patch_submerged_pipe;
    Buffer patch_uniform;
    Texture patch_objects_t, patch_base_t, patch_submerged_t;
    TextureView patch_objects_v, patch_base_v, patch_submerged_v;
    BindGroup patch_bind;
    std::uint32_t patch_tex_w = 0, patch_tex_h = 0;
    std::uint64_t patch_serial = 0;
    bool patch_has_base = false, patch_has_submerged = false;
    /// The patch's own obj_depth plane, written over the chunks' in the terrain pass (own small
    /// group 2 layout: binding 2 uniform + binding 6 plane, keeping patch_pl's texture count).
    BindGroupLayout patch_depth_layout;
    PipelineLayout patch_depth_pl;
    RenderPipeline patch_depth_pipe;
    Texture patch_obj_depth_t;
    TextureView patch_obj_depth_v;
    BindGroup patch_depth_bind;
    bool patch_has_obj_depth = false;
    bool direct_prev_had_patch = false;
    /// Ground and sea with blending, for the draws of chunks fading in.
    RenderPipeline ground_fade_pipe, sea_fade_pipe;
    /// The original water's own programs (GpuLimits::original_programs; else empty).
    /// GpuLimits::bake_sea.
    RenderPipeline sea_bake_pipe, sea_baked_open_pipe, sea_baked_over_pipe;
    PipelineLayout sea_bake_pl, sea_baked_pl;
    BindGroupLayout sea_baked_layout;
    Sampler sea_baked_sampler;
    Texture baked_sprite_t, baked_filled_t;
    TextureView baked_sprite_v, baked_filled_v;
    BindGroup sea_baked_bind;
    std::pair<int, int> baked_size{0, 0};
    /// What the baked pictures show: the sea's texture, its steps there, and the time.
    WGPUTextureView baked_from = nullptr;
    std::size_t baked_steps = 0;
    std::uint64_t baked_time = 0;
    static constexpr std::uint64_t kBakeEveryMs = 28; // every second picture of 60 a second
    RenderPipeline sea_original_over_pipe, ui_block_pipe, ui_block_scaled_pipe; ///< tile_gpu
    RenderPipeline sea_original_pipe, sea_original_fade_pipe, objects_original_pipe,
        sea_over_original_pipe;
    Buffer frame_uniform;
    /// What each draw of a chunk shows (struct Piece in gpu.wgsl): slot 0 is the
    /// chunk itself (kind 0), the others are the parts of stand-ins drawn this
    /// frame, kPieceStride bytes apart (the dynamic offset's alignment). Grown
    /// when a frame needs more; bound as group 2 of the chunk pipelines.
    Buffer piece_buffer;
    std::size_t piece_slots = 0;
    BindGroup piece_bind;
    /// The river flow shading's parameters (struct RiverParams in gpu.wgsl).
    Buffer river_uniform, dry_river;
    std::optional<RiverDynamics> dynamics;
    bool use_dynamics = false;
    std::vector<RiverDynamicsSource> river_sources;
    std::vector<river::Outlet> outlets;
    /// The tier of the river flow shading, and the measurements behind an
    /// automatic choice.
    RiverQuality quality = RiverQuality::High;
    std::vector<RiverCost> costs;
    std::string tier_note;
    /// Timestamp queries (the device has them and a timed pass asked): every timed
    /// pass writes a tick at its start and one at its end (ts_pass: queries 2i and
    /// 2i + 1 for TimedPass i), resolved into its own 256-byte slot of ts_resolve (the
    /// alignment WebGPU asks of a resolve offset). measure_river_cost times its pass as
    /// TimedPass::Sea.
    bool timestamps = false;
    float timestamp_period_ns = 0.0F;
    QuerySet ts_set;
    Buffer ts_resolve, ts_read;
    std::array<WGPUPassTimestampWrites, kTimedPasses> ts_pass{};
    /// The passes whose ticks the recording since ts_start() writes, in the order
    /// they run.
    std::vector<TimedPass> ts_ran;
    bool ts_recorded = false;
    /// The frame's GPU time and its passes as of the last read_timestamps().
    std::optional<double> last_frame_ms;
    std::optional<GpuPassTimes> last_passes;
    /// Offscreen texture of pass 1 and its size; terrain height & upright object depth per pixel.
    Texture under_t, terrain_t, obj_depth_t;
    TextureView under_v, terrain_v, obj_depth_v;
    std::pair<std::uint32_t, std::uint32_t> under_size{0, 0};
    std::optional<Clock::time_point> under_small;
    /// 1 × 1 stand-ins for unused bindings.
    std::pair<Texture, TextureView> dummy_color, dummy_field, dummy_terrain, dummy_obj_depth,
        dummy_base, dummy_depth, dummy_fluid, dummy_array, dummy_flow_uv, dummy_flow_aux,
        dummy_flow_shear;

    struct Sea {
        std::pair<int, int> size{0, 0};
        std::size_t steps = 0, uploaded = 0;
        std::uint64_t step_ms = 0;
        /// Layers steps .. 2 steps - 1 hold the smoothed steps (FrameUniform::sea_smooth_layer).
        bool smoothed = false;
        /// The smoothed steps alone, from layer 0 on.
        bool only_smoothed = false;
        Texture sprite_t, filled_t;
        TextureView sprite_v, filled_v;
    };
    std::map<std::size_t, Sea> seas;
    std::optional<std::size_t> sea_group;
    /// GpuLimits::release_sea: makes patterns that were freed and are needed again.
    std::future<void> sea_maker;
    /// The zoom levels of the FrameRenderer being drawn (set at the start of render()).
    const ZoomLevels* levels = &ZoomLevels::original();

    /// A chunk plane's texture (512² texels of `format`, or a flow lattice's
    /// size) and its view.
    struct Plane {
        WGPUTextureFormat format = WGPUTextureFormat_Undefined;
        std::uint32_t w = 0, h = 0;
        bool render_attachment = false;
        Texture texture;
        TextureView view;
    };
    struct Chunk {
        BindGroup bind;
        bool real = false;
        /// A camera jump showed only the sea placeholder at this key.
        bool jump_hole = false;
        /// Last frame drawn (including as a stand-in) or selected for prefetch.
        std::uint64_t drawn_at = 0, wanted_at = 0;
        /// A small patch here can stand in for an entire native-scale viewport.
        std::uint64_t overview_at = 0;
        /// Chunk::serial of the CPU chunk uploaded (0 = a stand-in): another
        /// serial under the same key means the chunk was rebuilt.
        std::uint64_t serial = 0;
        /// The chunk has a flow lattice on the GPU.
        bool flow = false;
        /// The plane bits of the chunk uniform (kChunkFlag*).
        std::uint32_t flags = 0;
        std::vector<Plane> planes;
        Buffer uniform;
    };
    std::map<ChunkKey, Chunk> chunks;
    struct RotChunkSlot {
        std::map<ChunkKey, Chunk> chunks;
        std::uint64_t last_used = 0;
        bool has_target = false;
        std::size_t target_group = 0;
        std::array<int, 4> target_box{0, 0, -1, -1};
    };
    std::array<RotChunkSlot, 4> rot_slots;
    std::uint8_t active_rot_slot = 0;
    std::uint64_t rot_slot_seq = 0;
    std::uint64_t parked_uploads_total = 0;
    std::uint64_t parked_evictions_total = 0;
    /// The last synced view: its zoom group and visible chunk box (what parking keeps).
    std::size_t park_group = 0;
    std::array<int, 4> park_box{0, 0, -1, -1};
    /// A sync ran since the last switch (else park_box is another rotation's view).
    bool park_box_fresh = false;
    // During a series of minimap visits keep the recently displayed grids
    // in preference to uploading distant levels the player hasn't asked for.
    bool preserve_jump_history = false;
    Rect overview_focus{};
    /// GPU chunks kept parked over the inactive rotation slots (the active slot has its own
    /// history limit; a parked slot keeps only its last view, switch_rotation_slot).
    /// Chunks of one rotation's parked view at the window size (set_view_size): the visible
    /// box plus the one-chunk margin parking keeps, at native zoom.
    std::size_t view_chunks = 0;
    [[nodiscard]] std::size_t rot_chunk_cap() const {
        if (limits.parked_chunk_cap > 0U) {
            return limits.parked_chunk_cap;
        }
        if (adapter_type == WGPUAdapterType_CPU) {
            return 40U;
        }
        if (adapter_type != WGPUAdapterType_DiscreteGPU) {
            // Keep iGPU shared-RAM footprint bounded even on 4K displays.
            return 128U;
        }
        const std::size_t zoomed_view = (view_chunks * 5U + 2U) / 3U;
        return std::min<std::size_t>(std::max<std::size_t>(160U, 3U * zoomed_view), 256U);
    }
    [[nodiscard]] std::uint64_t rot_byte_cap() const {
        return std::uint64_t{rot_chunk_cap()} * std::uint64_t{kChunkPlaneBytes};
    }
    [[nodiscard]] static std::uint64_t plane_bytes(const Plane& p) {
        std::uint64_t bpp = 4U;
        switch (p.format) {
        case WGPUTextureFormat_R8Uint:
        case WGPUTextureFormat_R8Unorm:
            bpp = 1U;
            break;
        case WGPUTextureFormat_R16Uint:
            bpp = 2U;
            break;
        default:
            bpp = 4U;
            break;
        }
        return std::uint64_t{p.w} * std::uint64_t{p.h} * bpp;
    }
    [[nodiscard]] static std::uint64_t chunk_gpu_bytes(const Chunk& ch) {
        std::uint64_t sum = 0;
        for (const Plane& p : ch.planes) {
            sum += plane_bytes(p);
        }
        return sum;
    }
    [[nodiscard]] std::size_t rot_chunk_total() const {
        std::size_t n = 0;
        for (const auto& rs : rot_slots) {
            n += rs.chunks.size();
        }
        return n;
    }
    [[nodiscard]] std::uint64_t rot_chunk_bytes() const {
        std::uint64_t bytes = 0;
        for (const auto& rs : rot_slots) {
            for (const auto& [k, ch] : rs.chunks) {
                bytes += chunk_gpu_bytes(ch);
            }
        }
        return bytes;
    }
    void recycle_plane(Plane&& p) {
        if (p.render_attachment) {
            if (reduce_plane_pool.size() < kReducePoolPlanes) {
                reduce_plane_pool.push_back(std::move(p));
            }
        } else if (plane_pool.size() < pool_cap()) {
            plane_pool.push_back(std::move(p));
        }
    }
    void recycle_chunk_planes(Chunk& ch) {
        for (Plane& p : ch.planes) {
            recycle_plane(std::move(p));
        }
    }
    static bool key_in_slot_target(const RotChunkSlot& rs, const ChunkKey& key) {
        if (!rs.has_target) {
            return false;
        }
        const auto& [g, cx, cy] = key;
        return g == rs.target_group && cx >= rs.target_box[0] && cx <= rs.target_box[2] &&
               cy >= rs.target_box[1] && cy <= rs.target_box[3];
    }
    static void set_slot_target_from_vis(RotChunkSlot& rs, std::size_t group,
                                         const std::vector<std::pair<int, int>>& vis) {
        if (vis.empty()) {
            rs.has_target = false;
            rs.target_box = {0, 0, -1, -1};
            return;
        }
        int x0 = vis.front().first, x1 = x0;
        int y0 = vis.front().second, y1 = y0;
        for (const auto& [cx, cy] : vis) {
            x0 = std::min(x0, cx);
            x1 = std::max(x1, cx);
            y0 = std::min(y0, cy);
            y1 = std::max(y1, cy);
        }
        rs.has_target = true;
        rs.target_group = group;
        rs.target_box = {x0, y0, x1, y1};
    }
    std::size_t reclaim_obsolete_in_slot(std::size_t idx) {
        if (idx >= rot_slots.size() || idx == active_rot_slot || !rot_slots[idx].has_target) {
            return 0;
        }
        auto& rs = rot_slots[idx];
        std::size_t reclaimed = 0;
        for (auto it = rs.chunks.begin(); it != rs.chunks.end();) {
            if (!key_in_slot_target(rs, it->first)) {
                recycle_chunk_planes(it->second);
                it = rs.chunks.erase(it);
                ++reclaimed;
            } else {
                ++it;
            }
        }
        if (reclaimed > 0) {
            pool_planes.store(plane_pool.size());
        }
        return reclaimed;
    }
    std::size_t reclaim_all_obsolete_parked() {
        std::size_t total = 0;
        for (std::size_t i = 0; i < rot_slots.size(); ++i) {
            if (i != active_rot_slot) {
                total += reclaim_obsolete_in_slot(i);
            }
        }
        return total;
    }
    /// A chunk upload in progress, one plane per step (GpuLimits::upload_budget_ms): the
    /// CPU chunk it uploads (held, the cache may drop it meanwhile), the planes made so far
    /// and the next one. The chunk shows its placeholder or stand-in until it is whole.
    struct Staged {
        std::shared_ptr<const render::Chunk> hold;
        const render::Chunk* chunk = nullptr;
        Chunk out;
        std::uint32_t flags = 0;
        std::array<WGPUTextureView, 10> views{};
        std::size_t next = 0;
        bool has_flow = false;
    };
    /// Ground, objects, field, terrain, base, three flow planes, submerged, upright object depth.
    static constexpr std::size_t kUploadStages = 10;
    std::map<ChunkKey, Staged> staged;
    /// First CPU-ready keys in the frame planner's priority order, reused across frames.
    std::vector<ChunkKey> prefetch;
    /// Upload holds given up (dropped or finished): the chunk may be the last reference, and
    /// its free is left to the chunk workers (FrameRenderer::release), not the window thread.
    std::vector<std::shared_ptr<const render::Chunk>> released_holds;
    /// Planes of dropped chunks, reused by the next uploads: creating and
    /// freeing textures of several megabytes makes the driver allocate and
    /// free device memory blocks, which showed as sporadic stalls of
    /// 10-20 ms on the window thread. Bounded (kPoolPlanes); the textures
    /// are overwritten completely on reuse, and GPU work still reading the
    /// old contents is ordered before those writes.
    std::vector<Plane> plane_pool;
    /// Pooled RenderAttachment planes for GPU derived-chunk reductions (`reduce_quad`).
    std::vector<Plane> reduce_plane_pool;
    static constexpr std::size_t kReducePoolPlanes = 40;
    // Queue writes for a new owner follow all submitted draws of the old one.
    // Keep these little buffers separate from the much larger texture budget.
    std::vector<Buffer> uniform_pool;
    /// Chunks that replaced a stand-in or open sea and are still fading in: the
    /// time of fade_clock (ms) their fade started at (GpuLimits::chunk_fade_ms).
    std::map<ChunkKey, std::uint64_t> fading;
    /// Set by switch_rotation_slot so newly presented destination chunks start 100% opaque (S-06).
    bool suppress_next_fade = false;
    /// The clock of `fading` (GpuFrame::set_fade_clock): steady, not the
    /// animation time.
    std::function<std::uint64_t()> fade_clock = [] {
        return static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch())
                .count());
    };
    /// Open sea for missing and dissolving chunks. The piece supplies the rectangle,
    /// so even a full view of new placeholders needs just one immutable binding.
    Chunk open_sea;
    static constexpr std::size_t kPoolPlanes = 8 * 32;
    [[nodiscard]] std::size_t pool_cap() const {
        return limits.pool_planes != 0 ? limits.pool_planes : kPoolPlanes;
    }
    std::atomic<bool> warm_creating{false};
    Clock::time_point last_poll{};
    /// plane_pool.size(), readable from the pre-creation thread (which keeps
    /// the idle planes, pooled and pre-created, within GpuLimits::idle_plane_
    /// budget_mb: the pool counts first, the thread fills the rest).
    std::atomic<std::size_t> pool_planes{0};

    /// Chunk planes created ahead of time by a background thread
    /// (GpuLimits::prewarm_chunks): the first texture creations after start
    /// cost 1-13 ms each on the window thread (the driver allocates device
    /// memory blocks), so a zoom step that uploads its first chunks stalled for
    /// that long. The window thread takes from here when the plane pool has
    /// no match (the lock is held only for a push or a pop); the thread keeps
    /// prewarm_chunks' worth ready, refilling as planes are taken.
    ///
    /// Texture creation takes wgpu-hal's device allocator lock, which the window
    /// thread needs for every upload and every buffer it makes. So the thread
    /// runs at normal priority (a lowered one would let it be descheduled while
    /// holding the lock: a priority inversion on the window thread) and creates
    /// planes only after a quiet frame. The next render cancels any unused
    /// allowance before starting its own uploads. Until the first
    /// render() it is unpaced, to fill the pool at start (and for headless users
    /// that wait for warm_planes_ready() before rendering).
    std::mutex warm_mutex;
    std::atomic<unsigned> warm_remaining{0};
    std::atomic<bool> warm_paced{false};
    std::vector<Plane> warm_planes;
    /// warm_planes per chunk-plane format (index of kChunkPlanes), kept at push
    /// and pop so that choosing the scarcest format needs no scan under the lock.
    std::array<std::size_t, 5> warm_count{};
    std::thread warm_thread;
    std::condition_variable warm_cv;
    bool warm_stop = false;
    std::size_t planes_warm_taken = 0;
    /// The pre-creation's target in chunks (GpuLimits::prewarm_chunks at the start,
    /// GpuFrame::set_prewarm_chunks later).
    std::atomic<std::size_t> prewarm_target{0};
    /// ZOOM-SMOOTH-3c item 3 / 3d item 3: the warm_thread's own last few texture/view builds -
    /// begin set before make_texture, end set after the plane is pushed, so render() can
    /// snapshot it into GpuStats and a caller check it against its own finish_ms span without
    /// reaching into this Impl directly. Impl is never moved, so a plain member (not shared_ptr,
    /// unlike FluidGpu's own rings) is fine here.
    SectionRing prewarm_ring;
    std::atomic<std::uint64_t> warm_planes_created_total{0};
    std::uint64_t warm_planes_created_prev = 0;

    ~Impl() {
        {
            const std::lock_guard lock(warm_mutex);
            warm_stop = true;
        }
        warm_cv.notify_one();
        if (warm_thread.joinable()) {
            warm_thread.join();
        }
    }

    /// The five full-size chunk planes (formats of upload_chunk).
    static constexpr std::array<std::pair<WGPUTextureFormat, int>, 5> kChunkPlanes = {{
        {WGPUTextureFormat_BGRA8Unorm, 4},
        {WGPUTextureFormat_RGBA8Unorm, 4},
        {WGPUTextureFormat_RGBA8Uint, 4},
        {kTerrainFormat, 2},
        {WGPUTextureFormat_R8Uint, 1},
    }};

    /// Starts the thread that creates `limits.prewarm_chunks` chunks' planes.
    void start_prewarm() {
        if (prewarm_target.load() == 0 || warm_thread.joinable()) {
            return;
        }
        warm_thread = std::thread([this] {
            const auto n = static_cast<std::uint32_t>(kChunk);
            // Without depth, five planes average 3 bytes per pixel. With
            // depth, seven planes average 18/7. Keep the conservative cap.
            const std::size_t per_chunk = limits.prewarm_world ? 7 : kChunkPlanes.size();
            const std::size_t plane_bytes = std::size_t{n} * n * 3;
            const std::size_t budget_planes =
                (limits.idle_plane_budget_mb << 20) / std::max<std::size_t>(plane_bytes, 1);
            // On a large device leave room for a full wave of returns. A
            // replenished pool followed by a jump otherwise holds both the
            // entire warm budget and up to kPoolPlanes recycled textures.
            const auto reserve = limits.prewarm_world && budget_planes >= 2 * kPoolPlanes
                                     ? kPoolPlanes
                                     : std::size_t{0};
            auto target_now = [&] {
                const std::size_t pooled = std::max(reserve, pool_planes.load());
                return std::min(prewarm_target.load() * per_chunk,
                                budget_planes > pooled ? budget_planes - pooled : 0);
            };
            std::unique_lock lock(warm_mutex);
            while (true) {
                // Refills as the window thread takes planes: the first uploads of
                // each zoom group need a view's worth of chunks at once.
                warm_cv.wait(lock, [&] {
                    return warm_stop || (warm_planes.size() < target_now() &&
                                         (!warm_paced.load() || warm_remaining.load() != 0));
                });
                if (warm_stop) {
                    return;
                }
                if (warm_paced.load()) {
                    unsigned left = warm_remaining.load();
                    if (!left || !warm_remaining.compare_exchange_strong(left, left - 1)) {
                        continue; // the next frame already started
                    }
                }
                // Ground height and object depth share the two-byte format.
                // Base and submerged share R8. Refill in complete chunk ratios.
                const auto demand = [&](std::size_t k) -> std::size_t {
                    return limits.prewarm_world && kChunkPlanes[k].second <= 2 ? 2 : 1;
                };
                std::size_t pick = 0;
                for (std::size_t k = 1; k < kChunkPlanes.size(); ++k) {
                    if (warm_count[k] * demand(pick) < warm_count[pick] * demand(k)) {
                        pick = k;
                    }
                }
                lock.unlock();
                Plane p;
                p.format = kChunkPlanes[pick].first;
                p.w = n;
                p.h = n;
                // wgpu-native returns a non-null handle with an error id when the
                // device refuses a texture, so a null check cannot see it. The
                // uncaptured-error counter is what changes (no error scope here:
                // the scope stack is per device and the window thread's
                // validation scopes would see this thread's). Any error counted
                // meanwhile, from either thread, ends the pre-creation: the plane
                // is dropped and the window thread creates textures itself, as
                // before this thread existed.
                bool refused = false;
                {
                    std::unique_lock scope_lock(device_scope_mu, std::defer_lock);
                    if (limits.validate_submits) {
                        scope_lock.lock();
                    }
                    warm_creating.store(true, std::memory_order_release);
                    const std::uint64_t errors_before = ref->errors->load();
                    const auto warm_slot =
                        prewarm_ring.begin(Clock::now().time_since_epoch().count());
                    p.texture = make_texture(dev(), "upload", p.format, n, n, 1,
                                             WGPUTextureUsage_TextureBinding |
                                                 WGPUTextureUsage_CopyDst |
                                                 WGPUTextureUsage_CopySrc);
                    p.view = make_view(p.texture.get(), false);
                    prewarm_ring.end(warm_slot, Clock::now().time_since_epoch().count());
                    warm_creating.store(false, std::memory_order_release);
                    refused = !p.texture || !p.view || ref->errors->load() != errors_before;
                }
                lock.lock();
                if (refused) {
                    return;
                }
                ++warm_count[pick];
                warm_planes.push_back(std::move(p));
                warm_planes_created_total.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    /// Takes a pre-created plane of this format and size, if one is ready.
    bool take_warm(WGPUTextureFormat fmt, std::uint32_t w, std::uint32_t h, Plane& out) {
        // The lock is held for a push or a pop only (the texture is created outside
        // it), so waiting for it is microseconds; a try_lock lost to the thread's
        // bookkeeping and sent the upload to create its own texture.
        std::unique_lock lock(warm_mutex);
        const auto it = std::find_if(warm_planes.begin(), warm_planes.end(), [&](const Plane& p) {
            return p.format == fmt && p.w == w && p.h == h;
        });
        if (it == warm_planes.end()) {
            return false;
        }
        out = std::move(*it);
        for (std::size_t k = 0; k < kChunkPlanes.size(); ++k) {
            if (kChunkPlanes[k].first == fmt) {
                --warm_count[k];
                break;
            }
        }
        if (it != std::prev(warm_planes.end())) {
            *it = std::move(warm_planes.back());
        }
        warm_planes.pop_back();
        ++planes_warm_taken;
        lock.unlock();
        warm_cv.notify_one();
        return true;
    }

    void recycle_chunk(Chunk& c) {
        if (c.uniform && uniform_pool.size() < kPoolPlanes) {
            uniform_pool.push_back(std::move(c.uniform));
        }
        for (Plane& p : c.planes) {
            recycle_plane(std::move(p));
        }
        pool_planes.store(plane_pool.size());
    }

    Buffer chunk_uniform(Rect r, std::uint32_t flags) {
        Buffer uniform;
        if (!uniform_pool.empty()) {
            uniform = std::move(uniform_pool.back());
            uniform_pool.pop_back();
        } else {
            uniform = make_buffer(dev(), "chunk", 16, WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
        }
        const std::array<std::uint32_t, 4> data = {
            static_cast<std::uint32_t>(r.x), static_cast<std::uint32_t>(r.y), kChunk, flags};
        wgpuQueueWriteBuffer(queue(), uniform.get(), 0, data.data(), sizeof(data));
        return uniform;
    }

    /// Drops the GPU chunk at `it`, keeping its planes for reuse.
    std::map<ChunkKey, Chunk>::iterator drop_chunk(std::map<ChunkKey, Chunk>::iterator it) {
        recycle_chunk(it->second);
        return chunks.erase(it);
    }

    /// (layer, x, y, width, height) of a frame image in the atlas.
    using Place = std::array<std::uint32_t, 5>;
    /// Where a unit frame lies. One whose image changes has room to grow.
    struct UnitPlace {
        Place at;
        std::uint32_t room_w = 0, room_h = 0;
        std::uint32_t revision = 0;
    };
    struct AtlasLayer {
        std::uint32_t x = 0, y = 0, shelf = 0;
        std::uint64_t last_used = 0;
        std::uint64_t frame_pixels = 0, packed_pixels = 0;
        bool has_optional_art = false;
        std::vector<SpriteKey> sprite_keys;
        std::vector<FrameKey> unit_keys;
    };
    struct Atlas {
        Texture texture;
        TextureView view;
        Texture z_texture;
        TextureView z_view;
        BindGroup bind;
        std::uint32_t layers = 0;
        std::uint64_t generation = 0;
        bool saturated_last_frame = false;
        std::vector<AtlasLayer> layer_state;
        /// Resident placements only — transient capacity exhaustion is never cached as nullopt so
        /// critical units and sprites always retry once a layer is retired on a subsequent frame.
        std::map<SpriteKey, Place> place;
        /// Permanent decode/oversize failures for sprites (never transient capacity misses).
        std::set<SpriteKey> bad_sprites;
        /// Resident unit frames (ships/figures), keyed by semantic FrameKey.
        std::map<FrameKey, UnitPlace> unit_place;
    };
    std::optional<Atlas> atlas;
    /// Monotonic frame sequence for pinning active layers of the dynamic sprite atlas.
    std::uint64_t hot_frame_seq = 0;
    /// Per-frame phase timers of the sprite path (reset by render()).
    double decode_ms = 0, atlas_ms = 0;
    std::size_t sprites_new = 0;
    /// Dynamic sprite atlas (Hot/live units) per-frame and lifetime counters.
    std::size_t unit_atlas_uploads = 0, unit_atlas_grows = 0;
    std::size_t unit_atlas_evictions = 0, unit_atlas_failed = 0;
    std::size_t scenery_omitted = 0;
    std::uint64_t unit_atlas_bytes = 0;
    std::size_t unit_atlas_grows_total = 0, unit_atlas_evictions_total = 0,
                unit_atlas_failed_total = 0;
    std::uint64_t unit_atlas_copied_bytes_total = 0;
    std::uint32_t unit_atlas_peak_layers = 0;
    // Keep only unresolved final omissions, never a history of successful instances.
    using BodyKey = std::pair<std::uint64_t, FrameKey>;
    struct BodyGap {
        std::uint64_t last_frame = 0;
        std::size_t missed = 0;
    };
    std::map<BodyKey, BodyGap> body_gaps;
    /// Chunk upload phases: texture creation (or reuse from the pool), texel writes.
    double up_create_ms = 0, up_write_ms = 0;
    Buffer instances;
    std::uint64_t instances_size = 0;
    /// The wave simulation, created on the first enhanced frame.
    std::optional<FluidGpu> fluid;
    bool fluid_failed = false;
    /// The ships acting on the waves this frame (GpuFrame::set_wakes).
    std::vector<fluid::ShipWake> wakes;
    /// The window serial the cross-fade has seen, and the fade-clock time (ms) it changed.
    std::uint64_t fluid_seen_serial = 0, fluid_arrival = 0;
    /// The carried-over switches (FluidGpu::resamples) the cross-fade has seen.
    std::uint64_t fluid_seen_resamples = 0;

    /// u32 words of one GPU frame-table entry (frame_table.hpp): layer, atlas x,
    /// atlas y, image w, image h, anchor_y (i32), keel offset (u32), resident.
    static constexpr std::uint32_t kCbFrameU32 = 8;

    /// GPU-built chunks (T11 stage 2a): the
    /// compute pipeline, a sprite atlas for chunk (Static) frames of its own so
    /// the per-frame sprite path (Hot) is untouched, the scene-wide GPU frame
    /// table and keel buffer the compute pass reads, and the residency model that
    /// decides atlas placement.
    struct ChunkBuild {
        BindGroupLayout layout;
        PipelineLayout pl;
        ComputePipeline pipe;
        bool ready = false;  ///< the pipeline is created and usable
        bool failed = false; ///< the pipeline could not be created (fall back to Cpu)

        /// The static atlas (RGBA8Unorm 2D array), grown by doubling.
        Texture atlas;
        TextureView atlas_view;
        std::uint32_t atlas_layers = 0;
        /// The frames' z bytes at the atlas places (R8Uint, the same layers; depth.md 2.4).
        Texture atlas_z;
        TextureView atlas_z_view;
        std::optional<AtlasResidency> residency;

        /// Scene-wide GPU frame table, kCbFrameU32 words per FrameId; CPU mirror
        /// plus the storage buffer. Ids are dense and stable (frame_table.hpp).
        std::vector<std::uint32_t> frame_cpu;
        Buffer frame_buf;
        std::uint64_t frame_cap = 0;
        /// FrameIds whose GPU frame-table entry differs from the CPU mirror
        /// (placed, re-placed or evicted this frame); flushed per entry, so the
        /// whole scene-wide table is never re-uploaded per built chunk (G1).
        std::set<FrameId> frame_dirty;
        /// Per-column keel of each resident frame, appended once (immutable data,
        /// stable ids), the offset by FrameId.
        std::map<FrameId, std::uint32_t> keel_off;
        std::vector<std::uint32_t> keel_cpu;
        Buffer keel_buf;
        std::uint64_t keel_cap = 0;
        /// u32 words of keel_cpu already on the GPU; only the appended tail is
        /// uploaded (the keel is immutable and append-only, G1).
        std::uint64_t keel_uploaded = 0;

        /// Atlas doublings recorded since the last render() (GpuStats) and lifetime totals.
        std::size_t grows = 0;
        std::size_t grows_total = 0;
        std::uint64_t copied_bytes_total = 0;
        std::uint32_t peak_layers = 0;
        std::size_t budget_overruns = 0;
        std::uint64_t max_single_upload_bytes = 0;
        /// The current scene's frame table (set by render() and cleared when it returns: the
        /// draw lists' FrameIds index it, and the scene may be released between frames).
        const FrameTable* ft = nullptr;
        /// The open-water colour of the current scene (reduce_quad's ground clear
        /// for a derived GpuList chunk, item 1); set each render().
        Px water{};
        /// Atlas texel bytes left to upload this frame (atlas_upload_bytes_per_frame).
        std::uint64_t upload_left = 0;
        /// Texel bytes the last cb_resident() uploaded.
        std::uint64_t last_upload = 0, upload_bytes = 0;
        /// Chunks built and CPU fallbacks this frame (reset each render()).
        std::size_t built = 0, fallbacks = 0;
        /// Substage timers for GPU chunk admission (reset each render(), F2 follow-up).
        double res_ms = 0, upload_ms = 0, encode_ms = 0, fallback_ms = 0;
        /// Reusable zero-filled depth scratch buffer (avoids per-frame heap allocs in cb_resident).
        std::vector<std::uint8_t> zero_z;
    };
    ChunkBuild cb;

    /// RENDER-DIRECT-3 stage 3a: a direct instanced draw
    /// of `cb.residency`'s own resident atlas through the existing `sprite_pipe` (no new WGSL, no
    /// new pipeline - only this bind group differs from the sprite-pipe's own never-evicting
    /// `atlas`). A separate instance buffer from the sprite pipe's `instances`: this draw's
    /// content (static object instances) and lifetime are unrelated to the per-frame sprite list.
    struct DirectObjects {
        BindGroup bind;
        /// The atlas view `bind` was built from - `cb.atlas_view` changes handle (not just
        /// contents) on a grow (`cb_grow_atlas`), same reason `CbScratch::sig_atlas` exists.
        WGPUTextureView sig_atlas = nullptr;
        WGPUTextureView sig_atlas_z = nullptr;
        Buffer buf;
        std::uint64_t cap = 0;
        // Stage 3a2: per-pixel depth-tested + clipped direct object pipelines & chunk cache.
        static constexpr std::uint32_t kDepthSlot = 256u; // minUniformBufferOffsetAlignment
        static constexpr std::uint32_t kInst3a2Bytes = 64u;
        bool ready_3a2 = false;
        bool ready_mrt = false;
        BindGroupLayout depth_layout;
        PipelineLayout terrain_depth_pl;
        PipelineLayout obj_pl;
        RenderPipeline terrain_depth_pipe;
        RenderPipeline obj_pipe_none;
        RenderPipeline obj_pipe_opaque;
        RenderPipeline obj_pipe_alpha;
        // Stage 3b/6 MRT pipelines: color (RGBA8) + obj_depth (R16Uint) + base (R8Uint) + submerged (R8Uint).
        RenderPipeline obj_pipe_mrt_none;
        RenderPipeline obj_pipe_mrt_opaque;
        RenderPipeline obj_pipe_mrt_alpha;
        RenderPipeline obj_pipe_mrt_depth_only;
        Buffer depth_uniform; // 4 dynamic slots (phases 0, 1, 2, 3)
        Buffer dummy_keel;    // 16-byte zero storage fallback before cb.keel_buf exists
        WGPUBuffer sig_keel = nullptr;
        std::uint64_t sig_keel_cap = 0;
        BindGroup depth_bind;
        Texture depth_tex;
        TextureView depth_view;
        std::pair<std::uint32_t, std::uint32_t> depth_size{0u, 0u};
        Texture terrain_tex;
        TextureView terrain_view;
        std::pair<std::uint32_t, std::uint32_t> terrain_size{0u, 0u};
        // Per-chunk cached 3a2 instance buffer bytes (resolves direct-object-pass-3a.md shortcut).
        enum class RunKind : std::uint8_t { Untested = 0, DepthTested = 1, DepthOnly = 2 };
        struct Run {
            std::uint32_t first = 0;
            std::uint32_t count = 0;
            RunKind kind = RunKind::Untested;
        };
        struct CachedChunk {
            std::vector<std::uint8_t> bytes;
            std::vector<Run> runs;
            std::uint32_t count = 0;
            bool has_alpha_phase = false;
        };
        const Scene* cache_scene = nullptr;
        const ChunkInstanceBuckets* cache_buckets = nullptr;
        std::uint64_t cache_gen = 0;
        std::size_t cache_group = 0;
        WGPUTextureView cache_atlas = nullptr;
        std::uint64_t cache_evictions = 0;
        bool cache_depth_test = false;
        std::uint32_t cache_track = 0;
        std::optional<Rect> cache_clip;
        std::map<std::pair<int, int>, CachedChunk> chunk_cache;

        // Stage 3b/6: Direct viewport-sized targets + cached per-(rot, group, cx, cy) vertex chunks.
        struct Viewport {
            Texture ground_t, field_t, objects_t, base_t, submerged_t;
            TextureView ground_v, field_v, objects_v, base_v, submerged_v;
            Texture flow_uv_t, flow_aux_t;
            TextureView flow_uv_v, flow_aux_v;
            std::pair<std::uint32_t, std::uint32_t> size{0u, 0u};
            std::pair<std::uint32_t, std::uint32_t> flow_size{0u, 0u};
            Buffer chunk_uniform;
            BindGroup chunk_bind;
            std::uint64_t bind_under_gen = 0;
            // Viewport ground cache key (skipped on stationary camera frames).
            bool ground_valid = false;
            std::size_t ground_group = 0;
            Rect ground_view{};
            std::uint32_t ground_gw = 0, ground_gh = 0;
            std::uint8_t ground_rot = 0;
            Lift ground_lift{};
            bool ground_flip = false;
            bool ground_river_active = false;
            bool ground_river_flow = false;
            std::uint32_t flow_flags = 0;
            std::size_t ground_river_chunks = 0;
            // Viewport objects MRT cache key (skipped on stationary camera frames).
            bool obj_valid = false;
            std::size_t obj_group = 0;
            Rect obj_view{};
            bool obj_skip_anim = false;
            bool obj_bases = false;
            bool obj_ships = false;
            bool obj_depth_test = false;
            bool obj_drape_roads = false;
            Lift obj_lift{};
            float obj_shore_h = 0.0F;
            WGPUTextureView obj_atlas = nullptr;
            std::uint64_t obj_evictions = 0;
            std::uint8_t obj_rot = 0;
        } vp;

        // Four painter/depth buckets per cached 512x512 chunk so the entire viewport renders in
        // <= 6 draw calls instead of ~100k alternating shadow/body runs.
        enum class SceneBucket : std::uint8_t {
            Flat = 0,      // Class::H (roads/fields on ground, depth-tested)
            Untested = 1,  // kShadow / Class::None (darkens ground + flat roads, or all if !depth)
            Upright = 2,   // Class::Z / Class::V (buildings/trees/walls, depth-tested)
            DepthOnly = 3, // kDepthOnly (animated building roof occluders)
        };
        struct SceneCachedChunk {
            std::array<std::vector<std::uint8_t>, 4> bucket_bytes;
            std::array<std::uint32_t, 4> bucket_counts{};
            std::uint32_t total = 0;
        };
        using SceneChunkKey = std::tuple<std::uint8_t, std::size_t, int, int>;
        struct SceneChunkEntry {
            SceneCachedChunk data;
            std::uint64_t last_used = 0;
        };
        std::map<SceneChunkKey, SceneChunkEntry> scene_chunks;
        std::uint64_t scene_chunk_seq = 0;
        std::array<std::vector<std::shared_ptr<const void>>, 4> sc_island_lists{};
        std::array<bool, 4> sc_depth_test{};
        std::array<bool, 4> sc_drape_roads{};
        std::array<Lift, 4> sc_lift{};
        std::array<float, 4> sc_shore_h{};
        WGPUTextureView sc_atlas = nullptr;
        std::uint64_t sc_evictions = 0;
        bool sc_skip_anim = false;
        bool sc_bases = false;
        bool sc_ships = false;
        Bytes vbytes_scratch;

        // Per-chunk cached river water-field + enhanced FlowPlane lattice (rivers are static
        // terrain; keyed on island ground/water shared_ptr owners so sim ticks never wipe cache).
        struct RiverChunkEntry {
            std::optional<Rect> box;
            std::vector<std::uint8_t> rgba;
            river::FlowPlane flow;
            std::vector<std::uint32_t> flow_waiting;
            bool has_flow_built = false;
        };
        using GroundOwnerPair =
            std::pair<std::shared_ptr<const void>, std::shared_ptr<const void>>;
        std::array<std::vector<GroundOwnerPair>, 4> river_island_owners{};
        std::array<Lift, 4> river_lift{};
        std::array<bool, 4> river_flip{};
        std::map<SceneChunkKey, RiverChunkEntry> river_chunks;
        std::vector<std::int16_t> flow_uv_scratch;
        std::vector<std::uint8_t> flow_aux_scratch;
    };
    DirectObjects direct_objects;
    std::uint32_t frames_since_poll = 0;

    void invalidate_direct_caches(bool clear_scene_chunks) {
        auto& d3 = direct_objects;
        d3.vp.ground_valid = false;
        d3.vp.obj_valid = false;
        if (clear_scene_chunks) {
            d3.chunk_cache.clear();
            d3.scene_chunks.clear();
            for (auto& v : d3.sc_island_lists) {
                v.clear();
            }
            for (auto& v : d3.river_island_owners) {
                v.clear();
            }
            d3.river_chunks.clear();
            d3.sc_atlas = nullptr;
            d3.depth_bind.reset();
            d3.sig_keel = nullptr;
            d3.sig_keel_cap = 0;
        }
    }
    /// The generation the render() in progress draws, when its caller passed an owning handle
    /// (null otherwise, and between frames): what render() starts that outlives it holds this.
    std::shared_ptr<const Scene> frame_scene;
    /// The scene of the chunk sync in progress (null between syncs): a derived GpuList key outside
    /// it is open sea, uploaded as the CPU chunk is (build_derived_gpu).
    const Scene* sync_scene = nullptr;
    /// A visible key's CPU chunk was not GPU-usable at the end of the last chunk sync.
    bool uploads_pending = false;
    /// One-frame full-view upload burst set by GpuFrame::reset_chunks() (camera rotation) or
    /// GpuFrame::request_initial_burst() (world start).
    bool burst_upload = false;
    /// Optional wall-clock cap (ms) for `burst_upload`; 0 = uncapped.
    double burst_budget_ms = 0.0;
    /// GpuFrame::set_test_hold_uploads.
    bool test_hold_uploads = false;

    WGPUDevice dev() const { return ref->device.get(); }
    WGPUQueue queue() const { return ref->queue.get(); }

    /// Makes the piece buffer hold `slots` slots (slot 0 = the chunk itself) and
    /// writes `pieces` (slots * kPieceStride bytes) to it.
    /// True when the buffer (and its bind group) had to be made or grown.
    bool write_pieces(const std::vector<std::uint8_t>& pieces) {
        const std::size_t slots = pieces.size() / kPieceStride;
        const bool grown = !piece_buffer || slots > piece_slots;
        if (grown) {
            std::size_t cap = std::max<std::size_t>(piece_slots, 16);
            while (cap < slots) {
                cap *= 2;
            }
            piece_buffer = make_buffer(dev(), "pieces", cap * kPieceStride,
                                       WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
            piece_slots = cap;
            const std::array entries = {buffer_entry(1, piece_buffer.get(), kPieceBytes)};
            WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
            desc.label = sv("pieces");
            desc.layout = piece_layout.get();
            desc.entryCount = entries.size();
            desc.entries = entries.data();
            piece_bind = BindGroup(wgpuDeviceCreateBindGroup(dev(), &desc));
        }
        if (grown || pieces != last_pieces_uploaded) {
            wgpuQueueWriteBuffer(queue(), piece_buffer.get(), 0, pieces.data(), pieces.size());
            last_pieces_uploaded = pieces;
        }
        return grown;
    }

    /// Of a frame's submit: command buffer finish, error scope pop, wgpuQueueSubmit
    /// (milliseconds; the command buffer's release follows it).
    struct SubmitTimes {
        double finish = 0, scope = 0, queue = 0;
        /// CPU time/cycles this thread spent during `finish` (ZOOM-SMOOTH-3b item 3,
        /// ZOOM-SMOOTH-3c F2/F3): only read when `measure_cpu` is true (a real syscall, skipped
        /// on every ordinary frame otherwise). finish_cpu_ms is -1 if the platform call failed;
        /// finish_cpu_cycles is 0 on the platform the other one is for, or if it failed.
        double finish_cpu_ms = 0;
        std::uint64_t finish_cpu_cycles = 0;
        /// steady_clock ticks at the start of the finish call (ZOOM-SMOOTH-3c item 3): with
        /// `finish` (ms) this gives the call's own absolute span, to check against the
        /// background sections' own begin/end.
        std::int64_t finish_at_ns = 0;
    };
    /// Finishes `enc` and submits it, unless recording raised a validation
    /// error: wgpu-native 29 aborts the process when an invalid command
    /// buffer is submitted, so the error is counted (errors()) and the work
    /// dropped instead. False if nothing was submitted. `measure_cpu` (ZOOM-SMOOTH-3c F3): the
    /// caller's own hitch-line-is-on decision - false skips the CPU read below entirely, rather
    /// than reading it every frame and discarding the result when nothing gets printed.
    bool submit(WGPUCommandEncoder enc, const char* what, bool measure_cpu,
                SubmitTimes* times = nullptr, bool check_scope = true) const {
        WGPUCommandBufferDescriptor cd = WGPU_COMMAND_BUFFER_DESCRIPTOR_INIT;
        auto t = Clock::now();
        if (times != nullptr) {
            times->finish_at_ns = t.time_since_epoch().count();
        }
        const bool measure = times != nullptr && measure_cpu;
#if defined(_WIN32)
        const std::uint64_t cycles_before = measure ? thread_cpu_cycles() : 0;
#else
        const double cpu_before = measure ? thread_cpu_time_ms() : 0.0;
#endif
        CommandBuffer cmd;
        if (check_scope) {
            const std::lock_guard scope_lock(device_scope_mu);
            wgpuDevicePushErrorScope(dev(), WGPUErrorFilter_Validation);
            cmd = CommandBuffer(wgpuCommandEncoderFinish(enc, &cd));
            if (times != nullptr) {
                times->finish = ms_since(t);
                if (measure) {
#if defined(_WIN32)
                    const std::uint64_t cycles_after = thread_cpu_cycles();
                    times->finish_cpu_cycles =
                        cycles_after > cycles_before ? cycles_after - cycles_before : 0;
#else
                    const double cpu_after = thread_cpu_time_ms();
                    times->finish_cpu_ms =
                        cpu_before < 0.0 || cpu_after < 0.0 ? -1.0 : cpu_after - cpu_before;
#endif
                }
                t = Clock::now();
            }
            if (const std::string err = pop_error_scope(ref->instance.get(), dev()); !err.empty()) {
                std::fprintf(stderr, "%s not submitted: %s\n", what, err.c_str());
                ref->errors->fetch_add(1);
                return false;
            }
        } else {
            cmd = CommandBuffer(wgpuCommandEncoderFinish(enc, &cd));
            if (times != nullptr) {
                times->finish = ms_since(t);
                t = Clock::now();
            }
        }
        if (times != nullptr) {
            times->scope = ms_since(t);
            t = Clock::now();
        }
        const WGPUCommandBuffer raw = cmd.get();
        wgpuQueueSubmit(queue(), 1, &raw);
        if (times != nullptr) {
            times->queue = ms_since(t);
        }
        return true;
    }

    RenderPipeline pipeline(std::string_view label, WGPUPipelineLayout pl, std::string_view vs,
                            std::string_view fs, const WGPUVertexBufferLayout* buffers,
                            std::size_t buffer_count, WGPUTextureFormat target,
                            const WGPUBlendState* blend) const {
        WGPUColorTargetState ct = WGPU_COLOR_TARGET_STATE_INIT;
        ct.format = target;
        ct.blend = blend;
        ct.writeMask = WGPUColorWriteMask_All;
        WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
        frag.module = module.get();
        frag.entryPoint = sv(fs);
        frag.targetCount = 1;
        frag.targets = &ct;
        WGPURenderPipelineDescriptor desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        desc.label = sv(label);
        desc.layout = pl;
        desc.vertex.module = module.get();
        desc.vertex.entryPoint = sv(vs);
        desc.vertex.bufferCount = buffer_count;
        desc.vertex.buffers = buffers;
        desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
        desc.multisample.count = 1;
        desc.multisample.mask = 0xFFFFFFFFU;
        desc.fragment = &frag;
        return RenderPipeline(wgpuDeviceCreateRenderPipeline(dev(), &desc));
    }

    /// Whether a texture of `have` can serve a view of `w` x `h`: it is at least that big
    /// and not wastefully so (3 x). The offscreen targets are made at the size of the
    /// largest view seen and the passes draw into the corner (viewport and scissor), so the
    /// composed grid of a continuous zoom, which changes size with the scale in steps of
    /// kResampleGridStep, does not make new textures every few frames (15-36 ms each on an
    /// integrated adapter, the `under` step of the zoom sweep).
    static bool fits(std::pair<std::uint32_t, std::uint32_t> have, std::uint32_t w,
                     std::uint32_t h) {
        return have.first >= w && have.second >= h && have.first <= 3 * w && have.second <= 3 * h;
    }

    /// Whether an offscreen target of size `have` is to be made again for a view of w x h: the
    /// view has been below a third of the target's area since `small` (the start of that run),
    /// for GpuLimits::offscreen_shrink_ms. Starts or ends the run.
    bool shrink_due(std::pair<std::uint32_t, std::uint32_t> have, std::uint32_t w, std::uint32_t h,
                    std::optional<Clock::time_point>& small) const {
        const bool below = 3 * std::uint64_t{w} * h < std::uint64_t{have.first} * have.second;
        if (!below || limits.offscreen_shrink_ms == 0) {
            small.reset();
            return false;
        }
        if (!small) {
            small = Clock::now();
            return false;
        }
        return ms_since(*small) >= static_cast<double>(limits.offscreen_shrink_ms);
    }

    /// GpuLimits::tile_gpu: the size an offscreen target of size `have` is to be made at for a pass
    /// of w x h, or nothing to keep it. The window's size is exact; a pass beyond it (a zoom
    /// between two levels) gets a quarter more. A target larger than that is replaced once it has
    /// been so for kTightAfterMs, not in the middle of a zoom.
    std::optional<std::pair<std::uint32_t, std::uint32_t>>
    tight_size(std::pair<std::uint32_t, std::uint32_t> have, std::uint32_t w, std::uint32_t h,
               std::uint32_t win_w, std::uint32_t win_h, std::optional<Clock::time_point>& large) const {
        constexpr double kTightAfterMs = 1000.0;
        const auto axis = [max_axis = max_tex_2d](std::uint32_t need, std::uint32_t win) {
            return std::min(max_axis, need > win ? need + need / 4 : win);
        };
        const std::pair want{axis(w, win_w), axis(h, win_h)};
        if (have.first >= w && have.second >= h) {
            if (have.first <= want.first && have.second <= want.second) {
                large.reset();
                return std::nullopt;
            }
            if (!large) {
                large = Clock::now();
            }
            if (ms_since(*large) < kTightAfterMs) {
                return std::nullopt;
            }
        }
        large.reset();
        return want;
    }

    /// `win_w` x `win_h`: the window's output size (GpuLimits::tile_gpu).
    void ensure_under(std::uint32_t w, std::uint32_t h, std::uint32_t win_w, std::uint32_t win_h) {
        w = std::min<std::uint32_t>(max_tex_2d, std::max<std::uint32_t>(1u, w));
        h = std::min<std::uint32_t>(max_tex_2d, std::max<std::uint32_t>(1u, h));
        if (limits.tile_gpu) {
            if (const auto size = tight_size(under_size, w, h, win_w, win_h, under_small)) {
                make_under(size->first, size->second);
            }
            return;
        }
        if (under_t && fits(under_size, w, h) && !shrink_due(under_size, w, h, under_small)) {
            return;
        }
        under_small.reset();
        // Room to grow: a quarter more than asked; in direct mode also round width to a multiple
        // of 128 so CopyBufferToTexture into R16Uint terrain satisfies 256-byte bytesPerRow.
        const std::uint32_t grown_w =
            limits.direct_render ? (((w + w / 4 + 127u) / 128u) * 128u) : (w + w / 4);
        make_under(std::min<std::uint32_t>(max_tex_2d, grown_w),
                   std::min<std::uint32_t>(max_tex_2d, h + h / 4));
    }

    void make_under(std::uint32_t w, std::uint32_t h) {
        invalidate_frame_bind_caches();
        under_t = make_texture(dev(), "under", format, w, h, 1,
                               WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding);
        under_v = make_view(under_t.get(), false);
        terrain_t = make_texture(dev(), "terrain", kTerrainFormat, w, h, 1,
                                 WGPUTextureUsage_RenderAttachment |
                                     WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst);
        terrain_v = make_view(terrain_t.get(), false);
        obj_depth_t =
            make_texture(dev(), "obj-depth", kTerrainFormat, w, h, 1,
                         WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding);
        obj_depth_v = make_view(obj_depth_t.get(), false);
        under_size = {w, h};
        under_gen = ++next_res_gen;
        direct_objects.vp.ground_valid = false;
        direct_objects.vp.obj_valid = false;
    }

    /// The offscreen scene grid of a resampled frame, `w` x `h` in the frame's
    /// format (the compositor's last pass writes it, the resample pass reads it).
    /// Keeps the resample's scene grid: `need` is the composed grid when resampling (0 when
    /// not), `win` the window's output size. The grid grows at once to hold `need`; once made it
    /// is never dropped, only shrunk, and never below `win` (+25%), so the first zoom-out after
    /// an idle spell re-grows the grid from the window and not from nothing (OQ-099). A shrink
    /// waits for GpuLimits::offscreen_shrink_ms of the grid sitting above three times the needed
    /// area.
    void ensure_scene(std::uint32_t need_w, std::uint32_t need_h, std::uint32_t win_w,
                      std::uint32_t win_h) {
        need_w = std::min<std::uint32_t>(max_tex_2d, need_w);
        need_h = std::min<std::uint32_t>(max_tex_2d, need_h);
        win_w = std::min<std::uint32_t>(max_tex_2d, std::max<std::uint32_t>(1u, win_w));
        win_h = std::min<std::uint32_t>(max_tex_2d, std::max<std::uint32_t>(1u, win_h));
        if (limits.tile_gpu) {
            if (need_w == 0 || need_h == 0) {
                return; // no pass writes it in this frame
            }
            if (const auto size =
                    tight_size(scene_size, need_w, need_h, win_w, win_h, scene_small)) {
                invalidate_frame_bind_caches();
                scene_t = make_texture(
                    dev(), "scene grid", format, size->first, size->second, 1,
                    WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding);
                scene_v = make_view(scene_t.get(), false);
                scene_size = *size;
                scene_gen = ++next_res_gen;
            }
            return;
        }
        if (need_w > scene_size.first || need_h > scene_size.second) {
            // Too small for this frame's grid: grow now (a quarter more, room for a wider zoom).
            scene_small.reset();
            invalidate_frame_bind_caches();
            const std::uint32_t gw =
                std::min<std::uint32_t>(max_tex_2d, std::max(need_w, win_w) * 5 / 4);
            const std::uint32_t gh =
                std::min<std::uint32_t>(max_tex_2d, std::max(need_h, win_h) * 5 / 4);
            scene_t =
                make_texture(dev(), "scene grid", format, gw, gh, 1,
                             WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding);
            scene_v = make_view(scene_t.get(), false);
            scene_size = {gw, gh};
            scene_gen = ++next_res_gen;
            return;
        }
        if (!scene_t) {
            return; // never resampled: nothing to keep
        }
        // Fits. Shrink only after the idle timer, and only to the window floor (+25%).
        const std::uint32_t want_w = std::max(need_w, win_w);
        const std::uint32_t want_h = std::max(need_h, win_h);
        if (!shrink_due(scene_size, want_w, want_h, scene_small)) {
            return;
        }
        invalidate_frame_bind_caches();
        const std::uint32_t sw = std::min<std::uint32_t>(max_tex_2d, want_w * 5 / 4);
        const std::uint32_t sh = std::min<std::uint32_t>(max_tex_2d, want_h * 5 / 4);
        scene_t = make_texture(dev(), "scene grid", format, sw, sh, 1,
                               WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding);
        scene_v = make_view(scene_t.get(), false);
        scene_size = {sw, sh};
        scene_gen = ++next_res_gen;
    }

    /// Uploads up to `max` missing animation steps of `p` as the pattern of
    /// `group` (stopping once `budget_ms` > 0 are spent, after at least one
    /// step); returns the number uploaded.
    std::size_t upload_sea_steps(std::size_t group, const sea::SeaPattern& p, bool only_smoothed,
                                 std::size_t max, double budget_ms = 0.0) {
        const auto begin = Clock::now();
        const auto w = static_cast<std::uint32_t>(p.width),
                   h = static_cast<std::uint32_t>(p.height);
        auto it = seas.find(group);
        if (it == seas.end()) {
            Sea s;
            s.size = {p.width, p.height};
            s.steps = p.step_count();
            s.step_ms = p.step_ms;
            // The enhanced sea's 2 x 2 smoothing is a function of the pattern alone: made once
            // here, behind the plain steps, it costs the sea pass 4 loads per pixel, not 16.
            s.smoothed = 2 * p.step_count() <= max_layers;
            s.only_smoothed = only_smoothed;
            const auto layers = array_layers(static_cast<std::uint32_t>(
                p.step_count() * (s.smoothed && !only_smoothed ? 2 : 1)));
            const auto usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
            s.sprite_t =
                make_texture(dev(), "sea", WGPUTextureFormat_RGBA8Unorm, w, h, layers, usage);
            s.filled_t =
                make_texture(dev(), "sea", WGPUTextureFormat_RGBA8Unorm, w, h, layers, usage);
            s.sprite_v = make_view(s.sprite_t.get(), true);
            s.filled_v = make_view(s.filled_t.get(), true);
            it = seas.emplace(group, std::move(s)).first;
            sea_gen = ++next_res_gen;
        }
        Sea& s = it->second;
        std::size_t n = 0;
        while (s.uploaded < s.steps && n < max) {
            if (n > 0 && budget_ms > 0.0 && ms_since(begin) >= budget_ms) {
                break;
            }
            const auto k = s.uploaded;
            const auto [sprite, filled] = p.step_images(k);
            if (!s.only_smoothed) {
                write_layer(queue(), s.sprite_t.get(), static_cast<std::uint32_t>(k), 0, 0, w, h, 4,
                            sprite.data(), sprite.size() * 4);
                write_layer(queue(), s.filled_t.get(), static_cast<std::uint32_t>(k), 0, 0, w, h, 4,
                            filled.data(), filled.size() * 4);
            }
            if (s.smoothed || s.only_smoothed) {
                const auto layer = static_cast<std::uint32_t>(s.only_smoothed ? k : s.steps + k);
                const auto sm_sprite = p.smoothed_image(sprite);
                const auto sm_filled = p.smoothed_image(filled);
                write_layer(queue(), s.sprite_t.get(), layer, 0, 0, w, h, 4, sm_sprite.data(),
                            sm_sprite.size() * 4);
                write_layer(queue(), s.filled_t.get(), layer, 0, 0, w, h, 4, sm_filled.data(),
                            sm_filled.size() * 4);
            }
            ++s.uploaded;
            ++n;
        }
        return n;
    }

    /// Makes the sea pattern of `group` usable (uploading what is missing,
    /// blocking) and uploads a few steps of the other groups' patterns that
    /// are already rendered (within the frame's upload time budget), so a
    /// zoom change finds them on the GPU.
    void ensure_sea(const Scene& scene, std::size_t group, WaterStyle style) {
        sea_group.reset();
        const bool only_smoothed = limits.release_sea && limits.smooth_original_sea &&
                                   limits.original_programs && style == WaterStyle::Original;
        if (!only_smoothed && std::any_of(seas.begin(), seas.end(), [](const auto& s) {
                return s.second.only_smoothed;
            })) {
            seas.clear();
            baked_from = nullptr;
        }
        std::size_t budget = limits.sea_steps_per_frame;
        const auto begin = Clock::now();
        if (const auto it = seas.find(group);
            it != seas.end() && it->second.uploaded >= it->second.steps) {
            sea_group = group;
        } else if (const sea::SeaPattern* p = scene.sea(group)) {
            if (limits.upload_budget_ms > 0.0) {
                // Interactive mode: upload at most 1 step of the active group per frame (and defer
                // background zoom groups until the active group finishes) so sea streaming stays
                // smooth instead of stacking multi-group staging uploads in a single frame.
                (void)upload_sea_steps(group, *p, only_smoothed, 1U, limits.upload_budget_ms);
                budget = 0;
            } else {
                upload_sea_steps(group, *p, only_smoothed, SIZE_MAX);
            }
            sea_group = group;
        }
        for (std::size_t g = 0; g < scene.levels().size() && budget > 0; ++g) {
            if (g == group) {
                continue;
            }
            if (const sea::SeaPattern* p = scene.sea_if_ready(g)) {
                double left = 0.0;
                if (limits.upload_budget_ms > 0.0) {
                    left = limits.upload_budget_ms - ms_since(begin);
                    if (left <= 0.0 && budget < limits.sea_steps_per_frame) {
                        break;
                    }
                    left = std::max(left, 1e-6);
                }
                budget -= upload_sea_steps(g, *p, only_smoothed, budget, left);
            }
        }
        if (limits.release_sea) {
            const auto uploaded = [&](std::size_t g) {
                const auto it = seas.find(g);
                return it != seas.end() ? it->second.uploaded >= it->second.steps
                                        : scene.sea_built(g) && scene.sea_if_ready(g) == nullptr;
            };
            bool all = true; // a derived level may still need its source
            for (std::size_t g = 0; g < scene.levels().size() && all; ++g) {
                all = uploaded(g);
            }
            for (std::size_t g = 0; g < scene.levels().size() && all; ++g) {
                scene.release_sea(g);
            }
            if (!all && (!sea_maker.valid() || sea_maker.wait_for(std::chrono::seconds(0)) ==
                                                   std::future_status::ready)) {
                std::vector<std::size_t> missing;
                for (std::size_t g = 0; g < scene.levels().size(); ++g) {
                    if (!uploaded(g) && !scene.sea_built(g)) {
                        missing.push_back(g);
                    }
                }
                if (const auto kept = scene.weak_from_this().lock(); kept && !missing.empty()) {
                    sea_maker = std::async(std::launch::async, [kept, missing] {
                        for (const std::size_t g : missing) {
                            (void)kept->sea(g);
                        }
                    });
                }
            }
        }
    }

    /// One plane of a chunk made on the GPU and written: a texture from the pool or the
    /// pre-created ones, else a new one. The bytes are uploaded as they are: their element
    /// bytes are the texel bytes on a little-endian host (0RGB = B, G, R, 0; Px = R, G, B, A;
    /// u16 = low, high), so the window thread converts nothing (per-texel loops here cost
    /// ~0.8 ms per chunk). A plane that does not cover the chunk (pw x ph texels, the chunk's
    /// size unless a flow lattice) is left out: `dummy` (a short write would be a validation
    /// error).
    WGPUTextureView stage_view(Staged& st, WGPUTextureFormat fmt, std::uint32_t bpp,
                               const void* data, std::size_t bytes, std::uint32_t bit,
                               WGPUTextureView dummy, std::uint32_t pw, std::uint32_t ph) {
        static_assert(std::endian::native == std::endian::little);
        if (data == nullptr || bytes != std::size_t{pw} * ph * bpp) {
            return dummy;
        }
        const auto c0 = Clock::now();
        Plane plane;
        const auto pooled = std::find_if(plane_pool.begin(), plane_pool.end(), [&](const Plane& p) {
            return p.format == fmt && p.w == pw && p.h == ph;
        });
        if (pooled != plane_pool.end()) {
            plane = std::move(*pooled);
            if (pooled != std::prev(plane_pool.end())) {
                *pooled = std::move(plane_pool.back());
            }
            plane_pool.pop_back();
            pool_planes.store(plane_pool.size());
        } else if (!take_warm(fmt, pw, ph, plane)) {
            plane.format = fmt;
            plane.w = pw;
            plane.h = ph;
            plane.texture = make_texture(dev(), "upload", fmt, pw, ph, 1,
                                         WGPUTextureUsage_TextureBinding |
                                             WGPUTextureUsage_CopyDst | WGPUTextureUsage_CopySrc);
            plane.view = make_view(plane.texture.get(), false);
        }
        const auto c1 = Clock::now();
        write_layer(queue(), plane.texture.get(), 0, 0, 0, pw, ph, bpp, data, bytes);
        up_create_ms += std::chrono::duration<double, std::milli>(c1 - c0).count();
        up_write_ms += ms_since(c1);
        st.flags |= bit;
        const WGPUTextureView raw = plane.view.get();
        st.out.planes.push_back(std::move(plane));
        return raw;
    }

    /// A plane texture for a GpuList chunk's compute output (objects / base),
    /// reused from the pool or the warm set, else made: CopyDst (the compute
    /// copies into it), TextureBinding (the compositor samples it), CopySrc
    /// (read-back and the derived reduce). No texels are written here.
    Plane acquire_plane(WGPUTextureFormat fmt, std::uint32_t w, std::uint32_t h) {
        Plane plane;
        const auto pooled = std::find_if(plane_pool.begin(), plane_pool.end(), [&](const Plane& p) {
            return p.format == fmt && p.w == w && p.h == h;
        });
        if (pooled != plane_pool.end()) {
            plane = std::move(*pooled);
            if (pooled != std::prev(plane_pool.end())) {
                *pooled = std::move(plane_pool.back());
            }
            plane_pool.pop_back();
            pool_planes.store(plane_pool.size());
        } else if (!take_warm(fmt, w, h, plane)) {
            plane.format = fmt;
            plane.w = w;
            plane.h = h;
            plane.texture = make_texture(dev(), "gpu-list", fmt, w, h, 1,
                                         WGPUTextureUsage_TextureBinding |
                                             WGPUTextureUsage_CopyDst | WGPUTextureUsage_CopySrc);
            plane.view = make_view(plane.texture.get(), false);
        }
        return plane;
    }

    /// Readiness of a GpuList chunk's frames in the atlas.
    enum class CbReady { Ready, Wait, Fallback };

    /// Makes `c`'s draw-list frames resident for the build, within this frame's
    /// atlas upload budget (the first built chunk always goes, gpu-chunks.md 4.4).
    /// Ready = build it; Wait = frames not all uploaded yet (keep the placeholder);
    /// Fallback = they overflow the budget (gpu-chunks.md 4.3 rule 5).
    CbReady cb_prepare(const render::Chunk& c) {
        if (!c.draws || c.draws->object_count() == 0) {
            return CbReady::Ready; // no objects: the normal upload path handles it
        }
        if (!cb_init() || cb.ft == nullptr) {
            return CbReady::Fallback;
        }
        const bool allow_partial = !burst_upload && limits.atlas_upload_bytes_per_frame > 0;
        const std::uint64_t budget =
            burst_upload
                ? std::numeric_limits<std::uint64_t>::max()
                : (limits.atlas_upload_bytes_per_frame > 0
                       ? cb.upload_left
                       : std::numeric_limits<std::uint64_t>::max());
        const EnsureStatus st = cb_resident(c.draws->frame_set, *cb.ft, budget, allow_partial);
        cb.upload_left -= std::min(cb.upload_left, cb.last_upload);
        if (st == EnsureStatus::Overflow) {
            return CbReady::Fallback;
        }
        if (st == EnsureStatus::Deferred) {
            return CbReady::Wait;
        }
        return CbReady::Ready;
    }

    /// Overflow fallback (gpu-chunks.md 4.3 rule 5, item 2): the chunk's frame
    /// set does not fit the atlas budget, so its objects and base planes are
    /// built on the window thread by replaying the draw list on the CPU (exactly
    /// as the Cpu builder does in render_chunk_data), instead of the compute
    /// pass. Rare: it cannot happen at the default budgets (7.8 MiB per chunk at
    /// most). The ground/field/terrain/flow planes and the serial come from the
    /// GpuList chunk unchanged.
    std::optional<Chunk> cb_cpu_fallback(const ChunkKey& key, const render::Chunk& c) {
        if (!c.draws || cb.ft == nullptr) {
            return std::nullopt;
        }
        const auto started = Clock::now();
        render::Chunk cpu = c; // ground/field/terrain/flow and serial carried over
        const render::Canvas canvas = render::replay(*c.draws, *cb.ft);
        std::vector<Px> px(std::size_t{canvas.width} * canvas.height);
        for (std::size_t i = 0; i < px.size(); ++i) {
            px[i] = {canvas.pixels[i * 4], canvas.pixels[i * 4 + 1], canvas.pixels[i * 4 + 2],
                     canvas.pixels[i * 4 + 3]};
        }
        if (std::all_of(px.begin(), px.end(), [](const Px& p) { return p[3] == 0; })) {
            cpu.objects.clear();
            cpu.base.clear();
        } else {
            cpu.objects = std::move(px);
            cpu.base = canvas.base;
        }
        cpu.draws.reset(); // so finish_upload stages the pixels, not the compute pass
        auto result = upload_chunk(key, &cpu);
        cb.fallback_ms += ms_since(started);
        return result;
    }

    /// A GPU chunk for `key` to feed a derived reduce (item 1): a built level is
    /// built via the compute pass (frames made resident first); a derived level
    /// recurses and reduces its own children. nullopt when the CPU chunk is
    /// missing or its frames are not yet resident (the caller keeps the
    /// stand-in). These chunks are temporary: reduce_quad copies their texels,
    /// then the caller recycles their planes.
    std::optional<Chunk> gpu_chunk_for_reduce(const ChunkKey& key, const FrameRenderer& frames) {
        const render::Chunk* c = frames.chunk(key);
        if (c == nullptr) {
            return std::nullopt;
        }
        const std::size_t g = std::get<0>(key);
        if (levels != nullptr && g >= levels->built_count() && g < levels->size()) {
            return build_derived_gpu(key, *c, frames);
        }
        if (c->draws && c->draws->object_count() > 0) {
            if (cb_prepare(*c) != CbReady::Ready) {
                return std::nullopt;
            }
            ++cb.built;
        }
        return upload_chunk(key, c);
    }

    /// A derived GpuList chunk (gpu-chunks.md "Stage 2a: the derived-level
    /// decision", item 1): its four children are built on the GPU and reduced 2x
    /// by reduce_quad on the window thread (no read-back, each child built once),
    /// giving the derived ground/objects/field/terrain. base and flow are not
    /// derived. The serial and the water flags come from the CPU derived chunk so
    /// the serial rule still replaces the stand-in. nullopt keeps the stand-in.
    /// Pre-checks that every leaf CPU chunk beneath a derived key is already built in `frames`
    /// so build_derived_gpu never wastes GPU compute/atlas work on 3 children only to discard them
    /// when the 4th child is still missing on workers (F2).
    bool derived_leaves_ready(const ChunkKey& key, const FrameRenderer& frames) const {
        const auto [g, kx, ky] = key;
        if (sync_scene != nullptr && chunk_outside_scene(*sync_scene, g, kx, ky)) {
            return true;
        }
        if (frames.chunk(key) == nullptr) {
            return false;
        }
        if (levels != nullptr && g >= levels->built_count() && g < levels->size()) {
            const auto kids = render::derived_children(key, *levels);
            for (const ChunkKey& kid : kids) {
                if (!derived_leaves_ready(kid, frames)) {
                    return false;
                }
            }
        }
        return true;
    }

    std::optional<Chunk> build_derived_gpu(const ChunkKey& key, const render::Chunk& derived_cpu,
                                           const FrameRenderer& frames) {
        if (const auto [g, kx, ky] = key;
            sync_scene != nullptr && chunk_outside_scene(*sync_scene, g, kx, ky)) {
            // Outside the scene the CPU chunk is the open sea already (render_chunk), with no
            // children to reduce (the planner builds none there).
            return upload_chunk(key, &derived_cpu);
        }
        if (!cb_init() || !derived_leaves_ready(key, frames)) {
            return std::nullopt;
        }
        const auto kids = render::derived_children(key, *levels);
        std::array<Chunk, 4> up;
        std::array<const Chunk*, 4> src{};
        bool ok = true;
        for (std::size_t q = 0; q < 4 && ok; ++q) {
            auto child = gpu_chunk_for_reduce(kids[q], frames);
            if (!child) {
                ok = false;
                break;
            }
            up[q] = std::move(*child);
            // An empty source (no planes) is a null quadrant, so reduce_quad
            // clears it to open water / transparent, as CPU reduce_chunks_2x does.
            src[q] = up[q].flags != 0 ? &up[q] : nullptr;
        }
        std::optional<Chunk> reduced;
        if (ok) {
            const auto [group, cx, cy] = key;
            reduced = reduce_quad(src, chunk_rect(cx, cy), cb.water);
            if (reduced) {
                // The serial lets the serial rule replace the stand-in; water
                // objects are not drawn at a derived level (the compositor reads
                // that from the scene, not the GPU chunk).
                reduced->serial = derived_cpu.serial;
            }
        }
        // The children were temporary: recycle their planes for later uploads.
        for (Chunk& ch : up) {
            for (Plane& p : ch.planes) {
                recycle_plane(std::move(p));
            }
        }
        pool_planes.store(plane_pool.size());
        return reduced;
    }

    /// The start of an upload of `chunk` (null: a placeholder with no planes) under `key`.
    Staged begin_upload(const ChunkKey& key, const render::Chunk* chunk,
                        std::shared_ptr<const render::Chunk> hold) {
        Staged st;
        st.hold = std::move(hold);
        st.chunk = chunk;
        st.views = {dummy_color.second.get(),      dummy_color.second.get(),
                    dummy_field.second.get(),      dummy_terrain.second.get(),
                    dummy_base.second.get(),       dummy_flow_uv.second.get(),
                    dummy_flow_aux.second.get(),   dummy_flow_shear.second.get(),
                    dummy_base.second.get(),       dummy_obj_depth.second.get()};
        // The river flow lattice (rivers.md 3.3): three planes of the lattice's size, valid
        // only when they are consistent and start at the chunk's corner (the shader reads
        // texel (i, j) at chunk pixel (i, j) * stride).
        static const render::Chunk kNone;
        const render::Chunk& c = chunk != nullptr ? *chunk : kNone;
        const river::FlowPlane& fl = c.flow;
        const Rect r = chunk_rect(std::get<1>(key), std::get<2>(key));
        const std::size_t texels = std::size_t{fl.nx} * fl.ny;
        st.has_flow = chunk != nullptr && fl.nx >= 2 && fl.ny >= 2 && fl.stride_px >= 1 &&
                      fl.stride_px <= river::kMaxLatticeStride && fl.x0 == r.x && fl.y0 == r.y &&
                      fl.uv.size() == texels * 2 && fl.aux.size() == texels * 4 &&
                      fl.shear.size() == texels;
        return st;
    }

    /// Makes the next plane of the upload; true when all are made.
    bool stage_step(Staged& st) {
        const auto n = static_cast<std::uint32_t>(kChunk);
        static const render::Chunk kNone;
        const render::Chunk& c = st.chunk != nullptr ? *st.chunk : kNone;
        auto plane = [&](const auto& vec) {
            using T = typename std::decay_t<decltype(vec)>::value_type;
            return std::pair<const void*, std::size_t>{st.chunk != nullptr && !vec.empty()
                                                           ? static_cast<const void*>(vec.data())
                                                           : nullptr,
                                                       vec.size() * sizeof(T)};
        };
        switch (st.next) {
        case 0: {
            const auto [p, b] = plane(c.ground);
            st.views[0] = stage_view(st, WGPUTextureFormat_BGRA8Unorm, 4, p, b, 1,
                                     dummy_color.second.get(), n, n);
            break;
        }
        case 1: {
            const auto [p, b] = plane(c.objects);
            st.views[1] = stage_view(st, WGPUTextureFormat_RGBA8Unorm, 4, p, b, 2,
                                     dummy_color.second.get(), n, n);
            break;
        }
        case 2: {
            const auto [p, b] = plane(c.field);
            st.views[2] = stage_view(st, WGPUTextureFormat_RGBA8Uint, 4, p, b, 4,
                                     dummy_field.second.get(), n, n);
            break;
        }
        case 3: {
            const auto [p, b] = plane(c.terrain);
            st.views[3] =
                stage_view(st, kTerrainFormat, 2, p, b, 8, dummy_terrain.second.get(), n, n);
            break;
        }
        case 4: {
            const auto [p, b] = plane(c.base);
            st.views[4] = stage_view(st, WGPUTextureFormat_R8Uint, 1, p, b, 16,
                                     dummy_base.second.get(), n, n);
            break;
        }
        case 5:
            if (st.has_flow) {
                const river::FlowPlane& fl = c.flow;
                const std::size_t texels = std::size_t{fl.nx} * fl.ny;
                std::vector<std::int16_t> packed(texels * 4u, 0);
                for (std::size_t ti = 0; ti < texels; ++ti) {
                    packed[ti * 4u + 0u] = fl.uv[ti * 2u + 0u];
                    packed[ti * 4u + 1u] = fl.uv[ti * 2u + 1u];
                    packed[ti * 4u + 2u] = static_cast<std::int16_t>(fl.shear[ti]);
                }
                st.views[5] = stage_view(st, WGPUTextureFormat_RGBA16Sint, 8, packed.data(),
                                         packed.size() * 2u, 0, st.views[5], fl.nx, fl.ny);
            }
            break;
        case 6:
            if (st.has_flow) {
                const river::FlowPlane& fl = c.flow;
                st.views[6] = stage_view(st, WGPUTextureFormat_RGBA8Uint, 4, fl.aux.data(),
                                         fl.aux.size(), 0, st.views[6], fl.nx, fl.ny);
                st.flags |= kChunkFlagFlow | fl.stride_px << kChunkStrideShift;
            }
            break;
        case 7:
            // Shear is packed into flow_uv.z (RGBA16Sint) to stay within 16 fragment textures.
            break;
        case 8: {
            const auto [p, b] = plane(c.submerged);
            st.views[8] = stage_view(st, WGPUTextureFormat_R8Uint, 1, p, b, kChunkFlagSubmerged,
                                     dummy_base.second.get(), n, n);
            break;
        }
        default: {
            const auto [p, b] = plane(c.obj_depth);
            st.views[9] = stage_view(st, kTerrainFormat, 2, p, b, kChunkFlagObjDepth,
                                     dummy_obj_depth.second.get(), n, n);
            break;
        }
        }
        return ++st.next >= kUploadStages;
    }

    /// The uniform and the bind group of a chunk whose planes are all made.
    Chunk finish_upload(const ChunkKey& key, Staged&& st) {
        static const bool trace_chunks = std::getenv("ANNO_GPU_CHUNK_TRACE") != nullptr;
        const auto started = trace_chunks ? Clock::now() : Clock::time_point{};
        double planes_ms = 0.0, scratch_ms = 0.0, record_ms = 0.0, ground_ms = 0.0;
        const auto warm_before = planes_warm_taken;
        const Rect r = chunk_rect(std::get<1>(key), std::get<2>(key));
        Chunk out = std::move(st.out);
        // GpuGround: the ground, field and terrain planes from the chunk's ground list (the
        // CPU staged none), built first in the commands the objects pass then joins.
        WGPUCommandEncoderDescriptor ged = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
        CommandEncoder genc;
        const bool objects_pass = st.chunk != nullptr && st.chunk->draws &&
                                  st.chunk->draws->object_count() > 0 && cb.ready;
        bool ground_gpu = false;
        if (st.chunk != nullptr && st.chunk->ground_list) {
            genc = CommandEncoder(wgpuDeviceCreateCommandEncoder(dev(), &ged));
            WGPUBuffer terrain_to = nullptr;
            std::uint64_t terrain_cap = 0;
            if (objects_pass) {
                const auto texels = std::uint64_t{static_cast<std::uint32_t>(r.w)} *
                                    static_cast<std::uint32_t>(r.h);
                cb_scratch_reserve(scratch.terrain_in, scratch.terrain_cap, texels * 2,
                                   WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst,
                                   "cb-terrain");
                terrain_to = scratch.terrain_in.get();
                terrain_cap = scratch.terrain_cap;
            }
            std::vector<Plane> gp = gg_encode(genc.get(), *st.chunk->ground_list, r, terrain_to,
                                              terrain_cap);
            if (gp.size() == 3) {
                ground_gpu = true;
                st.views[0] = gp[0].view.get();
                st.views[2] = gp[1].view.get();
                st.views[3] = gp[2].view.get();
                st.flags |= 1U | 4U | 8U;
                for (Plane& p : gp) {
                    out.planes.push_back(std::move(p));
                }
            } else {
                ++gg_failures;
            }
        }
        if (objects_pass) {
            const auto enc0 = Clock::now();
            const render::ChunkDraws& d = *st.chunk->draws;
            const auto n = static_cast<std::uint32_t>(kChunk);
            Plane objp = acquire_plane(WGPUTextureFormat_RGBA8Unorm, n, n);
            Plane basep = acquire_plane(WGPUTextureFormat_R8Uint, n, n);
            // The submerged & upright object depth planes only with depth (depth.md 2.4).
            std::optional<Plane> subp;
            std::optional<Plane> obj_depthp;
            if (d.depth_test) {
                subp = acquire_plane(WGPUTextureFormat_R8Uint, n, n);
                obj_depthp = acquire_plane(kTerrainFormat, n, n);
            }
            if (trace_chunks) {
                planes_ms = ms_since(enc0);
            }
            const CbScratch& s = cb_scratch(d, st.chunk->terrain, ground_gpu);
            if (trace_chunks) {
                scratch_ms = ms_since(enc0) - planes_ms;
            }
            if (genc.get() == nullptr) {
                genc = CommandEncoder(wgpuDeviceCreateCommandEncoder(dev(), &ged));
            }
            cb_encode(genc.get(), s, objp.texture.get(), basep.texture.get(),
                      subp ? subp->texture.get() : nullptr,
                      obj_depthp ? obj_depthp->texture.get() : nullptr);
            st.views[1] = objp.view.get();
            st.views[4] = basep.view.get();
            st.flags |= 2U | 16U; // objects, base present
            out.planes.push_back(std::move(objp));
            out.planes.push_back(std::move(basep));
            if (subp) {
                st.views[8] = subp->view.get();
                st.flags |= kChunkFlagSubmerged;
                out.planes.push_back(std::move(*subp));
            }
            if (obj_depthp) {
                st.views[9] = obj_depthp->view.get();
                st.flags |= kChunkFlagObjDepth;
                out.planes.push_back(std::move(*obj_depthp));
            }
            const double encoded = ms_since(enc0);
            record_ms = encoded - planes_ms - scratch_ms;
            cb.encode_ms += encoded;
        }
        SubmitTimes timing;
        if (genc.get() != nullptr) {
            const auto sub0 = Clock::now();
            submit(genc.get(), "gpu-list chunk", false, trace_chunks ? &timing : nullptr,
                   /*check_scope=*/false);
            cb.encode_ms += ms_since(sub0);
            if (trace_chunks) {
                ground_ms = std::chrono::duration<double, std::milli>(sub0 - started).count() -
                            planes_ms - scratch_ms - record_ms;
            }
        }
        const auto bind_start = trace_chunks ? Clock::now() : Clock::time_point{};
        out.flow = st.has_flow;
        out.flags = st.flags;
        out.uniform = chunk_uniform(r, st.flags);
        const std::array entries = {buffer_entry(0, out.uniform.get(), 16),
                                    view_entry(1, st.views[0]),
                                    view_entry(2, st.views[1]),
                                    view_entry(3, st.views[2]),
                                    view_entry(4, st.views[3]),
                                    view_entry(5, st.views[4]),
                                    view_entry(kFlowVelocityBinding, st.views[5]),
                                    view_entry(kFlowAuxBinding, st.views[6]),
                                    view_entry(kSubmergedBinding, st.views[8]),
                                    view_entry(kObjDepthBinding, st.views[9])};
        WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        desc.label = sv("chunk");
        desc.layout = chunk_layout.get();
        desc.entryCount = entries.size();
        desc.entries = entries.data();
        out.bind = BindGroup(wgpuDeviceCreateBindGroup(dev(), &desc));
        out.real = st.chunk != nullptr;
        out.serial = st.chunk != nullptr ? st.chunk->serial : 0;
        if (trace_chunks && ms_since(started) >= 0.65) {
            std::fprintf(stderr,
                         "[chunk-latency] frame=%llu g%zu (%d,%d) total=%.2f ground=%.2f planes=%.2f "
                         "scratch=%.2f record=%.2f finish=%.2f scope=%.2f queue=%.2f bind=%.2f "
                         "warm=%zu pool=%zu\n",
                         static_cast<unsigned long long>(hot_frame_seq), std::get<0>(key),
                         std::get<1>(key), std::get<2>(key), ms_since(started), ground_ms,
                         planes_ms, scratch_ms, record_ms, timing.finish, timing.scope, timing.queue,
                         ms_since(bind_start), planes_warm_taken - warm_before, plane_pool.size());
        }
        return out;
    }

    /// The whole upload at once (placeholders, tests, the default limits).
    Chunk upload_chunk(const ChunkKey& key, const render::Chunk* chunk) {
        Staged st = begin_upload(key, chunk, nullptr);
        while (!stage_step(st)) {
        }
        return finish_upload(key, std::move(st));
    }

    /// The upload of the cached chunk `hold` under `key`, a plane at a time: planes are made
    /// until `budget_ms` since `begin` is spent (at least one per call), so one
    /// frame's upload work is bounded in milliseconds, not only in chunks; the finished chunk,
    /// or nullopt when more frames are needed. A chunk rebuilt meanwhile (another object under
    /// the key) starts over; its planes made so far go back to the pool.
    std::optional<Chunk> advance_upload(const ChunkKey& key,
                                        std::shared_ptr<const render::Chunk> hold,
                                        Clock::time_point begin, double budget_ms) {
        auto found = staged.find(key);
        if (found != staged.end() && found->second.hold != hold) {
            drop_staged(found);
            found = staged.end();
        }
        if (found == staged.end()) {
            const render::Chunk* raw = hold.get();
            found = staged.emplace(key, begin_upload(key, raw, std::move(hold))).first;
        }
        Staged& st = found->second;
        bool done = false;
        for (bool first = true; !done; first = false) {
            if (!first && ms_since(begin) >= budget_ms) {
                return std::nullopt;
            }
            done = stage_step(st);
        }
        Chunk out = finish_upload(key, std::move(st));
        released_holds.push_back(std::move(found->second.hold));
        staged.erase(found);
        return out;
    }

    /// Forgets an upload in progress; its planes are reused.
    void drop_staged(std::map<ChunkKey, Staged>::iterator it) {
        for (Plane& p : it->second.out.planes) {
            recycle_plane(std::move(p));
        }
        pool_planes.store(plane_pool.size());
        released_holds.push_back(std::move(it->second.hold));
        staged.erase(it);
    }

    // ---- GPU-built chunks (T11 stage 2a) --------------------------------------

    /// The bytes one dynamic/hot sprite atlas layer pair occupies (atlas_size^2 RGBA8 + R8Uint = 5 B/px).
    std::uint64_t hot_layer_bytes() const {
        return std::uint64_t{limits.atlas_size} * limits.atlas_size * 5;
    }

    /// The bytes one static chunk atlas layer pair occupies (atlas_size^2 RGBA8 + R8Uint = 5 B/px).
    std::uint64_t cb_layer_bytes() const {
        return std::uint64_t{limits.atlas_size} * limits.atlas_size * 5;
    }

    /// The resident committed bytes of the per-frame sprite (Hot) atlas (RGBA8, 4 B/px), a
    /// separate texture that shares the OQ-096 budget with the chunk atlas (G3).
    std::uint64_t sprite_atlas_bytes() const {
        return atlas ? std::uint64_t{atlas->layers} * hot_layer_bytes() : 0;
    }

    /// Bounded layer cap for the dynamic/hot sprite atlas so long sessions evict cold layers
    /// instead of growing unboundedly or starving the static chunk atlas.
    std::uint32_t hot_atlas_max_layers() const {
        if (limits.max_atlas_layers > 0) {
            return limits.max_hot_atlas_layers > 0 ? std::min(max_layers, limits.max_hot_atlas_layers)
                                                   : max_layers;
        }
        const std::uint64_t lbytes = hot_layer_bytes();
        if (lbytes == 0) {
            return 0;
        }
        const std::uint64_t total = atlas_budget_bytes_before_sprite(
            limits.atlas_budget_mb, adapter_type, max_layers, lbytes);
        // Reserve up to 25% of the combined OQ-096 budget (at least 1 layer when budget allows;
        // 8 layers = 128 MiB on discrete 512 MiB, 6 layers = 96 MiB on integrated 384 MiB).
        const std::uint64_t hot_budget = std::max(total / 4u, std::min(total, lbytes));
        const auto cap =
            static_cast<std::uint32_t>(std::min<std::uint64_t>(max_layers, hot_budget / lbytes));
        return limits.max_hot_atlas_layers > 0 ? std::min(cap, limits.max_hot_atlas_layers) : cap;
    }

    /// The chunk atlas budget in bytes (gpu-chunks.md 4.3 rule 6, OQ-096/OQ-096b):
    /// atlas_budget_bytes_before_sprite (gpu.hpp), the default/clamp as a pure, directly
    /// testable function. The OQ-096 budget covers BOTH atlases together, so the per-frame
    /// sprite atlas's current footprint (4 B/px) is subtracted here (G3) while the chunk atlas
    /// layers are accounted at 5 B/px (RGBA8 + R8Uint).
    std::uint64_t cb_atlas_budget_bytes() const {
        const std::uint64_t total = atlas_budget_bytes_before_sprite(
            limits.atlas_budget_mb, adapter_type, max_layers, cb_layer_bytes());
        const std::uint64_t sprite = sprite_atlas_bytes();
        return sprite >= total ? 0 : total - sprite;
    }

    /// Creates the compute pipeline and the residency model once. cb.failed when
    /// the pipeline cannot be made (the caller then builds chunks on the CPU).
    bool cb_init() {
        if (cb.ready) {
            return true;
        }
        if (cb.failed) {
            return false;
        }
        wgpuDevicePushErrorScope(dev(), WGPUErrorFilter_Validation);
        cb.layout =
            layout(dev(), "chunk-build",
                   {uniform_compute_entry(10), storage_entry(11, false), storage_entry(12, false),
                    storage_entry(13, false), storage_entry(14, false), storage_entry(15, false),
                    storage_entry(16, false), storage_entry(17, true), storage_entry(18, true),
                    texture_compute_entry(19), texture_compute_entry_uint(20),
                    storage_entry(21, false), storage_entry(22, true), storage_entry(23, true)});
        const std::array bgls = {cb.layout.get()};
        WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        pld.bindGroupLayoutCount = bgls.size();
        pld.bindGroupLayouts = bgls.data();
        cb.pl = PipelineLayout(wgpuDeviceCreatePipelineLayout(dev(), &pld));
        WGPUComputePipelineDescriptor cd = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
        cd.label = sv("chunk-build");
        cd.layout = cb.pl.get();
        cd.compute.module = module.get();
        cd.compute.entryPoint = sv("chunk_build_cs");
        cb.pipe = ComputePipeline(wgpuDeviceCreateComputePipeline(dev(), &cd));
        const std::string err = pop_error_scope(ref->instance.get(), dev());
        if (!err.empty() || cb.pipe.get() == nullptr) {
            std::fprintf(stderr, "GPU chunk build disabled: %s\n", err.c_str());
            cb.failed = true;
            return false;
        }
        cb.residency.emplace(limits.atlas_size, cb_atlas_budget_bytes(), 5u);
        cb.ready = true;
        return true;
    }

    /// Grows the chunk atlas to at least `need` layers by doubling, copying the
    /// old layers once (counted in cb.grows / GpuStats::chunk_atlas_grows). The
    /// doubling is clamped to the residency's layer cap (the OQ-096 budget minus
    /// the sprite atlas, G3) so the grow's transient old+new peak stays bounded
    /// and the physical atlas never exceeds the budget; `need` itself never
    /// exceeds the cap because the residency places no frame beyond it.
    void cb_grow_atlas(std::uint32_t need) {
        need = array_layers(need);
        if (cb.atlas.get() != nullptr && cb.atlas_layers >= need) {
            return;
        }
        const std::uint32_t cap =
            cb.residency ? static_cast<std::uint32_t>(cb.residency->max_layers()) : need;
        std::uint32_t target = std::max<std::uint32_t>(cb.atlas_layers, 1);
        while (target < need) {
            target *= 2;
        }
        if (cap >= need) {
            target = std::min(target, cap);
        }
        target = std::max(target, need);
        constexpr WGPUTextureUsage kUsage =
            WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst | WGPUTextureUsage_CopySrc;
        Texture tex = make_texture(dev(), "chunk-atlas", WGPUTextureFormat_RGBA8Unorm,
                                   limits.atlas_size, limits.atlas_size, target, kUsage);
        Texture ztex = make_texture(dev(), "chunk-atlas-z", WGPUTextureFormat_R8Uint,
                                    limits.atlas_size, limits.atlas_size, target, kUsage);
        if (cb.atlas.get() != nullptr && cb.atlas_layers > 0) {
            WGPUCommandEncoderDescriptor ed = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
            CommandEncoder enc(wgpuDeviceCreateCommandEncoder(dev(), &ed));
            const WGPUExtent3D ext = {limits.atlas_size, limits.atlas_size, cb.atlas_layers};
            const std::array<std::pair<WGPUTexture, WGPUTexture>, 2> copies = {
                {{cb.atlas.get(), tex.get()}, {cb.atlas_z.get(), ztex.get()}}};
            for (const auto& [from, to] : copies) {
                WGPUTexelCopyTextureInfo src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
                src.texture = from;
                WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
                dst.texture = to;
                wgpuCommandEncoderCopyTextureToTexture(enc.get(), &src, &dst, &ext);
            }
            submit(enc.get(), "chunk-atlas grow", false, nullptr, /*check_scope=*/false);
            ++cb.grows;
            ++cb.grows_total;
            cb.copied_bytes_total += std::uint64_t{cb.atlas_layers} * cb_layer_bytes();
        }
        cb.atlas = std::move(tex);
        cb.atlas_z = std::move(ztex);
        cb.atlas_layers = target;
        cb.peak_layers = std::max(cb.peak_layers, target);
        cb.atlas_view = make_view(cb.atlas.get(), true);
        cb.atlas_z_view = make_view(cb.atlas_z.get(), true);
    }

    void cb_ensure_frame_entry(FrameId id) {
        const std::size_t need = (std::size_t{id} + 1) * kCbFrameU32;
        if (cb.frame_cpu.size() < need) {
            cb.frame_cpu.resize(need, 0);
        }
    }

    /// Appends frame `id`'s per-column keel to the keel buffer once (immutable
    /// data, stable id); returns the u32 offset.
    std::uint32_t cb_append_keel(FrameId id, const FrameData& f) {
        if (const auto it = cb.keel_off.find(id); it != cb.keel_off.end()) {
            return it->second;
        }
        const auto off = static_cast<std::uint32_t>(cb.keel_cpu.size());
        // Let the vector grow geometrically. Reserving the exact size per sprite copied
        // the accumulated scene-wide buffer on almost every cold atlas insertion.
        cb.keel_cpu.insert(cb.keel_cpu.end(), f.keel.begin(), f.keel.end());
        cb.keel_off.emplace(id, off);
        return off;
    }

    void cb_set_frame_entry(FrameId id, const AtlasPlace& p, const FrameData& f) {
        cb_ensure_frame_entry(id);
        std::uint32_t* e = &cb.frame_cpu[std::size_t{id} * kCbFrameU32];
        e[0] = p.layer;
        e[1] = p.x;
        e[2] = p.y;
        e[3] = f.width();
        e[4] = f.height();
        e[5] = static_cast<std::uint32_t>(f.header.anchor_y);
        e[6] = cb.keel_off.at(id);
        e[7] = 1; // resident
        cb.frame_dirty.insert(id);
    }

    /// Ensures `buf` holds at least `want` bytes (CopyDst|Storage), keeping a
    /// minimum so the binding is never empty. Returns true when it was (re)made
    /// (the caller must then re-upload the whole mirror, not only the dirty
    /// part). Keeps the old contents are NOT preserved on a grow.
    bool cb_reserve_buffer(Buffer& buf, std::uint64_t& cap, std::uint64_t want, const char* label) {
        want = std::max<std::uint64_t>(want, 16);
        if (buf.get() != nullptr && cap >= want) {
            return false;
        }
        std::uint64_t cnew = std::max<std::uint64_t>(cap, 16);
        while (cnew < want) {
            cnew *= 2;
        }
        buf = make_buffer(dev(), label, cnew, WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst);
        cap = cnew;
        return true;
    }

    /// Flushes the keel buffer: only the appended tail is written (immutable,
    /// append-only), unless the buffer had to grow (then the whole mirror).
    /// Returns the bytes written (counted in the upload budget, G1).
    std::uint64_t cb_flush_keel() {
        const bool regrew =
            cb_reserve_buffer(cb.keel_buf, cb.keel_cap, cb.keel_cpu.size() * 4, "cb-keel");
        if (regrew) {
            cb.keel_uploaded = 0;
        }
        const std::uint64_t have = cb.keel_cpu.size();
        if (have <= cb.keel_uploaded) {
            return 0;
        }
        const std::uint64_t first = cb.keel_uploaded;
        const std::uint64_t words = have - first;
        wgpuQueueWriteBuffer(queue(), cb.keel_buf.get(), first * 4, &cb.keel_cpu[first], words * 4);
        cb.keel_uploaded = have;
        return words * 4;
    }

    /// Flushes the dirty frame-table entries: on a grow the whole mirror, else
    /// contiguous runs of changed 32-byte entries. Returns the bytes written (G1).
    std::uint64_t cb_flush_frames() {
        const bool regrew =
            cb_reserve_buffer(cb.frame_buf, cb.frame_cap, cb.frame_cpu.size() * 4, "cb-frames");
        if (regrew) {
            cb.frame_dirty.clear();
            if (cb.frame_cpu.empty()) {
                return 0;
            }
            wgpuQueueWriteBuffer(queue(), cb.frame_buf.get(), 0, cb.frame_cpu.data(),
                                 cb.frame_cpu.size() * 4);
            return cb.frame_cpu.size() * 4;
        }
        std::uint64_t bytes = 0;
        for (auto it = cb.frame_dirty.begin(); it != cb.frame_dirty.end();) {
            const std::uint64_t first = *it++;
            std::uint64_t end = first + 1;
            while (it != cb.frame_dirty.end() && *it == end) {
                ++end;
                ++it;
            }
            const std::uint64_t off = first * kCbFrameU32;
            if (end * kCbFrameU32 > cb.frame_cpu.size()) {
                continue;
            }
            const std::size_t n = static_cast<std::size_t>(end - first) * kCbFrameU32 * 4;
            wgpuQueueWriteBuffer(queue(), cb.frame_buf.get(), off * 4, &cb.frame_cpu[off], n);
            bytes += n;
        }
        cb.frame_dirty.clear();
        return bytes;
    }

    /// Makes every frame of `set` resident in the chunk atlas (residency.hpp),
    /// uploads the new images and keels and updates the GPU frame table.
    /// `max_upload_bytes` bounds the texel bytes uploaded this call.
    EnsureStatus cb_resident(const std::vector<FrameId>& set, const FrameTable& ft,
                             std::uint64_t max_upload_bytes, bool allow_partial = false) {
        const auto r0 = Clock::now();
        std::vector<FrameRef> refs;
        refs.reserve(set.size());
        for (const FrameId id : set) {
            // The mirror already has the immutable dimensions of previously uploaded
            // frames. Avoid acquiring the workers' shared FrameTable lock on every hit.
            const std::size_t offset = std::size_t{id} * kCbFrameU32;
            if (offset + 7 < cb.frame_cpu.size() && cb.frame_cpu[offset + 7] != 0) {
                refs.push_back({id, cb.frame_cpu[offset + 3], cb.frame_cpu[offset + 4]});
                continue;
            }
            const auto f = ft.get(id);
            if (!f || !f->image) {
                continue; // cannot decode: left out (replay skips it too)
            }
            refs.push_back({id, f->width(), f->height()});
        }
        cb.residency->begin_frame();
        // The OQ-096 budget covers both atlases together: the chunk atlas gets
        // what the per-frame sprite atlas leaves free, refreshed each call (G3).
        cb.residency->set_budget(cb_atlas_budget_bytes());
        // Charge 5 bytes/texel (4 RGBA + 1 R8Uint depth plane) and stage partial subsets when
        // allow_partial is set so large cold chunks never stall or deadlock (Option E / F2).
        const EnsureResult r =
            cb.residency->ensure(refs, AtlasClass::Static, max_upload_bytes, allow_partial, 5u);
        cb.res_ms += ms_since(r0);
        cb.last_upload = r.upload_bytes;
        const std::vector<FrameId> evicted = cb.residency->take_evicted();
        // Always upload every retained placement and apply every eviction — even when ensure()
        // ended in Overflow partway through — so cb.residency never exposes a frame without valid
        // GPU colour/depth texels, keel offset, and frame-table metadata.
        if (r.uploads.empty() && evicted.empty()) {
            return r.status == EnsureStatus::Uploaded ? EnsureStatus::Resident : r.status;
        }
        const auto u0 = Clock::now();
        std::uint32_t maxlayer = cb.atlas_layers;
        for (const auto& [id, p] : r.uploads) {
            maxlayer = std::max(maxlayer, p.layer + 1);
            const std::uint64_t fb = std::uint64_t{p.width} * p.height * 5u;
            cb.max_single_upload_bytes = std::max(cb.max_single_upload_bytes, fb);
        }
        if (maxlayer > cb.atlas_layers) {
            cb_grow_atlas(maxlayer);
        }
        for (const FrameId id : evicted) {
            cb_ensure_frame_entry(id);
            cb.frame_cpu[std::size_t{id} * kCbFrameU32 + 7] = 0;
            cb.frame_dirty.insert(id);
        }
        for (const auto& [id, p] : r.uploads) {
            const auto f = ft.get(id);
            write_layer(queue(), cb.atlas.get(), p.layer, p.x, p.y, p.width, p.height, 4,
                        f->image->pixels.data(), f->image->pixels.size());
            const std::size_t z_bytes = std::size_t{p.width} * p.height;
            const std::vector<std::uint8_t>& z = f->image->z;
            if (z.size() == z_bytes) {
                write_layer(queue(), cb.atlas_z.get(), p.layer, p.x, p.y, p.width, p.height, 1,
                            z.data(), z.size());
            } else {
                if (cb.zero_z.size() < z_bytes) {
                    cb.zero_z.resize(z_bytes, 0);
                }
                write_layer(queue(), cb.atlas_z.get(), p.layer, p.x, p.y, p.width, p.height, 1,
                            cb.zero_z.data(), z_bytes);
            }
            cb_append_keel(id, *f);
            cb_set_frame_entry(id, p, *f);
        }
        // Only the changed frame-table entries and the appended keel tail are
        // uploaded, not the whole scene-wide buffers per chunk; the metadata
        // bytes count in the frame's atlas upload budget alongside the texels (G1).
        cb.last_upload += cb_flush_frames() + cb_flush_keel();
        cb.upload_bytes += cb.last_upload;
        if (allow_partial && max_upload_bytes < std::numeric_limits<std::uint64_t>::max() &&
            cb.last_upload > max_upload_bytes) {
            ++cb.budget_overruns;
        }
        cb.upload_ms += ms_since(u0);
        return r.status == EnsureStatus::Uploaded ? EnsureStatus::Resident : r.status;
    }

    /// The seven per-chunk scratch buffers and the compute bind group, pooled in
    /// `cb` and reused across chunk builds (G2): each build grows a buffer only
    /// when it is too small and rebuilds the bind group only when a buffer handle
    /// changed. Reuse is safe because builds are sequential on the window thread
    /// and wgpuQueueWriteBuffer is ordered on the queue timeline after the
    /// previous build's submit (each build gets its own submit).
    struct CbScratch {
        Buffer uniform, records, bin_off, bin_idx, clips, objects_out, base_out, terrain_in,
            sub_out, obj_depth_out;
        std::uint64_t uniform_cap = 0, records_cap = 0, bin_off_cap = 0, bin_idx_cap = 0,
                      clips_cap = 0, objects_cap = 0, base_cap = 0, terrain_cap = 0, sub_cap = 0,
                      obj_depth_cap = 0;
        BindGroup bind;
        std::uint32_t w = 0, h = 0;
        /// The handles the current bind group was built from (atlas/frame/keel
        /// grow out of band, so they are tracked too).
        WGPUBuffer sig_frame = nullptr, sig_keel = nullptr;
        WGPUTextureView sig_atlas = nullptr, sig_atlas_z = nullptr;
    };
    CbScratch scratch;

    /// Grows a pooled scratch buffer to at least `want` bytes (min 16 so the
    /// binding is never empty), keeping a capacity. Returns true when the handle
    /// changed (the bind group must then be rebuilt). Old contents are not kept.
    bool cb_scratch_reserve(Buffer& buf, std::uint64_t& cap, std::uint64_t want,
                            WGPUBufferUsage usage, const char* label) {
        want = std::max<std::uint64_t>(want, 16);
        if (buf.get() != nullptr && cap >= want) {
            return false;
        }
        std::uint64_t cnew = std::max<std::uint64_t>(cap, 16);
        while (cnew < want) {
            cnew *= 2;
        }
        buf = make_buffer(dev(), label, cnew, usage);
        cap = cnew;
        return true;
    }

    /// Fills the pooled scratch for `d` and returns it. Each storage binding is
    /// bound at its full buffer capacity: trailing elements are never indexed
    /// (records by the bins, bins within their ranges, outputs within w*h), so
    /// the bind group survives a chunk with fewer records without a rebuild.
    const CbScratch& cb_scratch(const ChunkDraws& d, std::span<const std::uint16_t> terrain,
                                bool terrain_gpu = false) {
        CbScratch& s = scratch;
        s.w = static_cast<std::uint32_t>(d.rect.w);
        s.h = static_cast<std::uint32_t>(d.rect.h);
        Bytes u;
        u.i32(d.rect.x);
        u.i32(d.rect.y);
        u.u32(s.w);
        u.u32(s.h);
        u.u32(d.bin_px);
        u.u32(d.bins_x);
        u.i32(d.base_band);
        u.u32(d.bases ? 1U : 0U);
        // The depth (struct ChunkBuild in gpu.wgsl; depth::origin, depth.md 2.1).
        const depth::Origin o = depth::origin(d.depth, 2 * std::int64_t{d.rect.y});
        u.u32(d.depth_test ? 1U : 0U);
        u.i32(d.depth.ca);
        u.i32(d.depth.cb);
        u.i32(d.depth.sv);
        u.i32(d.depth.sh);
        u.i32(o.base);
        u.i32(o.frac);
        u.i32(static_cast<std::int32_t>(d.sea_h64));
        u.i32(d.lift_q8);
        u.i32(d.depth.sz_corr);
        u.u32(0U);
        u.u32(0U);
        constexpr WGPUBufferUsage kStore = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
        bool rebuild = false;
        rebuild |=
            cb_scratch_reserve(s.uniform, s.uniform_cap, u.b.size(),
                               WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst, "cb-uniform");
        wgpuQueueWriteBuffer(queue(), s.uniform.get(), 0, u.b.data(), u.b.size());
        auto store = [&](Buffer& b, std::uint64_t& cap, const void* data, std::size_t bytes,
                         const char* label) {
            rebuild |= cb_scratch_reserve(b, cap, bytes, kStore, label);
            if (bytes != 0) {
                wgpuQueueWriteBuffer(queue(), b.get(), 0, data, bytes);
            }
        };
        store(s.records, s.records_cap, d.objects.data(), d.objects.size(), "cb-records");
        store(s.bin_off, s.bin_off_cap, d.bin_offsets.data(), d.bin_offsets.size() * 4,
              "cb-binoff");
        store(s.bin_idx, s.bin_idx_cap, d.bin_indices.data(), d.bin_indices.size() * 4,
              "cb-binidx");
        const std::vector<std::uint8_t> clips = clip_table_bytes(d.clips);
        store(s.clips, s.clips_cap, clips.data(), clips.size(), "cb-clips");
        // The terrain plane (u16 per pixel, two per u32); kNoTerrain everywhere when absent.
        const std::size_t texels = std::size_t{s.w} * s.h;
        if (terrain_gpu) {
            // Filled by the ground pass in the build's own commands (gg_encode).
            rebuild |= cb_scratch_reserve(s.terrain_in, s.terrain_cap, texels * 2, kStore,
                                          "cb-terrain");
        } else if (terrain.size() == texels) {
            store(s.terrain_in, s.terrain_cap, terrain.data(), terrain.size_bytes(), "cb-terrain");
        } else {
            const std::vector<std::uint16_t> none(texels, kNoTerrain);
            store(s.terrain_in, s.terrain_cap, none.data(), none.size() * 2, "cb-terrain");
        }
        const std::uint64_t obytes = std::uint64_t{s.w} * s.h * 4;
        const std::uint64_t bbytes = std::uint64_t{s.w} * s.h;
        rebuild |=
            cb_scratch_reserve(s.objects_out, s.objects_cap, obytes,
                               WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc, "cb-objects");
        rebuild |= cb_scratch_reserve(
            s.base_out, s.base_cap, bbytes,
            WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst, "cb-base");
        rebuild |= cb_scratch_reserve(
            s.sub_out, s.sub_cap, bbytes,
            WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst, "cb-sub");
        rebuild |= cb_scratch_reserve(
            s.obj_depth_out, s.obj_depth_cap, bbytes * 2,
            WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst,
            "cb-obj-depth");
        if (s.sig_frame != cb.frame_buf.get() || s.sig_keel != cb.keel_buf.get() ||
            s.sig_atlas != cb.atlas_view.get() || s.sig_atlas_z != cb.atlas_z_view.get()) {
            rebuild = true;
            s.sig_frame = cb.frame_buf.get();
            s.sig_keel = cb.keel_buf.get();
            s.sig_atlas = cb.atlas_view.get();
            s.sig_atlas_z = cb.atlas_z_view.get();
        }
        if (rebuild || s.bind.get() == nullptr) {
            const std::array entries = {buffer_entry(10, s.uniform.get(), s.uniform_cap),
                                        buffer_entry(11, s.records.get(), s.records_cap),
                                        buffer_entry(12, s.bin_off.get(), s.bin_off_cap),
                                        buffer_entry(13, s.bin_idx.get(), s.bin_idx_cap),
                                        buffer_entry(14, s.clips.get(), s.clips_cap),
                                        buffer_entry(15, cb.frame_buf.get(), cb.frame_cap),
                                        buffer_entry(16, cb.keel_buf.get(), cb.keel_cap),
                                        buffer_entry(17, s.objects_out.get(), s.objects_cap),
                                        buffer_entry(18, s.base_out.get(), s.base_cap),
                                        view_entry(19, cb.atlas_view.get()),
                                        view_entry(20, cb.atlas_z_view.get()),
                                        buffer_entry(21, s.terrain_in.get(), s.terrain_cap),
                                        buffer_entry(22, s.sub_out.get(), s.sub_cap),
                                        buffer_entry(23, s.obj_depth_out.get(), s.obj_depth_cap)};
            WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
            desc.label = sv("chunk-build");
            desc.layout = cb.layout.get();
            desc.entryCount = entries.size();
            desc.entries = entries.data();
            s.bind = BindGroup(wgpuDeviceCreateBindGroup(dev(), &desc));
        }
        return s;
    }

    /// Copies a tightly-packed buffer into a plane texture's layer 0.
    /// `bytes_per_row` must be a multiple of 256 (WebGPU's CopyBufferToTexture
    /// rule). The live path always builds full 512 x 512 chunk planes (base row
    /// 512, objects row 2048, both multiples of 256); this guard makes a
    /// narrower edge chunk fail loudly here (counted in errors()) instead of
    /// deep in device validation, which aborts the process (gpu-chunks.md 5.1,
    /// G4). False when the copy was refused.
    bool cb_copy_to_plane(WGPUCommandEncoder enc, WGPUBuffer buf, std::uint32_t bytes_per_row,
                          WGPUTexture tex, std::uint32_t w, std::uint32_t h) const {
        if (bytes_per_row % 256 != 0) {
            std::fprintf(stderr,
                         "chunk-build base/objects copy bytesPerRow %u is not a multiple of 256 "
                         "(chunk width %u): the plane is not 512-wide\n",
                         bytes_per_row, w);
            ref->errors->fetch_add(1);
            return false;
        }
        WGPUTexelCopyBufferInfo src = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
        src.buffer = buf;
        src.layout.offset = 0;
        src.layout.bytesPerRow = bytes_per_row;
        src.layout.rowsPerImage = h;
        WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        dst.texture = tex;
        dst.mipLevel = 0;
        dst.origin = {0, 0, 0};
        dst.aspect = WGPUTextureAspect_All;
        const WGPUExtent3D ext = {w, h, 1};
        wgpuCommandEncoderCopyBufferToTexture(enc, &src, &dst, &ext);
        return true;
    }

    /// Records the compute dispatch and the copies into the objects and base
    /// plane textures (both w x h). base_out is cleared first (atomicOr needs 0).
    void cb_encode(WGPUCommandEncoder enc, const CbScratch& s, WGPUTexture objects_tex,
                   WGPUTexture base_tex, WGPUTexture sub_tex,
                   WGPUTexture obj_depth_tex = nullptr) const {
        wgpuCommandEncoderClearBuffer(enc, s.base_out.get(), 0, std::uint64_t{s.w} * s.h);
        wgpuCommandEncoderClearBuffer(enc, s.sub_out.get(), 0, std::uint64_t{s.w} * s.h);
        wgpuCommandEncoderClearBuffer(enc, s.obj_depth_out.get(), 0, std::uint64_t{s.w} * s.h * 2);
        WGPUComputePassDescriptor pd = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
        WGPUComputePassEncoder cp = wgpuCommandEncoderBeginComputePass(enc, &pd);
        wgpuComputePassEncoderSetPipeline(cp, cb.pipe.get());
        wgpuComputePassEncoderSetBindGroup(cp, 0, s.bind.get(), 0, nullptr);
        wgpuComputePassEncoderDispatchWorkgroups(cp, (s.w + 7) / 8, (s.h + 7) / 8, 1);
        wgpuComputePassEncoderEnd(cp);
        wgpuComputePassEncoderRelease(cp);
        cb_copy_to_plane(enc, s.objects_out.get(), s.w * 4, objects_tex, s.w, s.h);
        cb_copy_to_plane(enc, s.base_out.get(), s.w, base_tex, s.w, s.h);
        if (sub_tex != nullptr) {
            cb_copy_to_plane(enc, s.sub_out.get(), s.w, sub_tex, s.w, s.h);
        }
        if (obj_depth_tex != nullptr) {
            cb_copy_to_plane(enc, s.obj_depth_out.get(), s.w * 2, obj_depth_tex, s.w, s.h);
        }
    }

    // ---- GPU ground (ChunkBuilder::GpuGround, ground_list.hpp) ------------------

    /// One island's packed inputs in gg.idata (GROUND_DIR_* in gpu.wgsl), keyed by the scene's
    /// grids and water objects: a scene generation keeps both, a new scene replaces them. The
    /// owners are held so a freed address cannot come back as another island's data.
    struct GgIsland {
        const void* grids = nullptr;
        const void* water = nullptr;
        std::shared_ptr<const void> keep_grids, keep_water;
        std::uint64_t words = 0;
        bool valid = false;
    };
    struct Gg {
        bool ready = false, failed = false;
        BindGroupLayout layout;
        PipelineLayout pl;
        ComputePipeline raster, shade;
        Buffer uniform, segs, recs, dir, idata, tex, win, ground, field, terrain, river;
        std::uint64_t uniform_cap = 0, segs_cap = 0, recs_cap = 0, dir_cap = 0, idata_cap = 0,
                      tex_cap = 0, win_cap = 0, ground_cap = 0, field_cap = 0, terrain_cap = 0,
                      river_cap = 0;
        /// Words of gg.idata in use (bump allocated), and those of replaced islands.
        std::uint64_t idata_words = 0, stale_words = 0;
        const void* tex_src = nullptr;
        std::vector<GgIsland> islands;
        std::vector<std::uint32_t> dir_cpu;
        bool dir_dirty = false;
        BindGroup bind;
        std::array<WGPUBuffer, 10> sig{};
        std::uint64_t built = 0;
    };
    Gg gg;
    /// GpuGround chunks whose planes could not be built (no scene or no pipeline): they show
    /// open sea until rebuilt.
    std::uint64_t gg_failures = 0;

    bool gg_init() {
        if (gg.ready) {
            return true;
        }
        if (gg.failed) {
            return false;
        }
        // Nine storage buffers in one stage (31-39; the WebGPU default limit is 8) and the
        // ground textures (~38 MB) in one binding.
        if (max_storage_per_stage < 9 || max_storage_binding < (std::uint64_t{64} << 20)) {
            std::fprintf(stderr, "GPU ground disabled: device limits (%u storage buffers, %llu B)\n",
                         max_storage_per_stage,
                         static_cast<unsigned long long>(max_storage_binding));
            gg.failed = true;
            return false;
        }
        wgpuDevicePushErrorScope(dev(), WGPUErrorFilter_Validation);
        gg.layout = layout(dev(), "ground-build",
                           {uniform_compute_entry(30), storage_entry(31, false),
                            storage_entry(32, false), storage_entry(33, false),
                            storage_entry(34, false), storage_entry(35, false),
                            storage_entry(36, true), storage_entry(37, true),
                            storage_entry(38, true), storage_entry(39, true)});
        const std::array bgls = {gg.layout.get()};
        WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        pld.bindGroupLayoutCount = bgls.size();
        pld.bindGroupLayouts = bgls.data();
        gg.pl = PipelineLayout(wgpuDeviceCreatePipelineLayout(dev(), &pld));
        auto pipe = [&](const char* entry) {
            WGPUComputePipelineDescriptor cd = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
            cd.label = sv(entry);
            cd.layout = gg.pl.get();
            cd.compute.module = module.get();
            cd.compute.entryPoint = sv(entry);
            return ComputePipeline(wgpuDeviceCreateComputePipeline(dev(), &cd));
        };
        gg.raster = pipe("ground_raster_cs");
        gg.shade = pipe("ground_shade_cs");
        const std::string err = pop_error_scope(ref->instance.get(), dev());
        if (!err.empty() || gg.raster.get() == nullptr || gg.shade.get() == nullptr) {
            std::fprintf(stderr, "GPU ground disabled: %s\n", err.c_str());
            gg.failed = true;
            return false;
        }
        gg.ready = true;
        return true;
    }

    /// The ground textures (GroundTextures) as gb_tex, once per texture set.
    void gg_textures(const assets::island::GroundTextures& textures) {
        if (gg.tex_src == &textures && gg.tex.get() != nullptr) {
            return;
        }
        constexpr std::size_t kTexels = std::size_t{256} * 256;
        std::vector<std::uint32_t> words(256, 0);
        std::uint32_t layers = 0;
        for (std::uint32_t id = 1; id < 256; ++id) {
            const auto* px = textures.pixels(id);
            if (px == nullptr || px->size() < kTexels) {
                continue;
            }
            words[id] = ++layers;
            for (std::size_t i = 0; i < kTexels; ++i) {
                const auto& c = (*px)[i];
                words.push_back(std::uint32_t{c[0]} << 16 | std::uint32_t{c[1]} << 8 | c[2]);
            }
        }
        cb_scratch_reserve(gg.tex, gg.tex_cap, words.size() * 4,
                           WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst, "gg-tex");
        wgpuQueueWriteBuffer(queue(), gg.tex.get(), 0, words.data(), words.size() * 4);
        gg.tex_src = &textures;
    }

    /// Makes island `i` of `scene` resident in gg.idata (packed once per grids/water pair).
    void gg_island(const Scene& scene, std::size_t i) {
        if (gg.islands.size() != scene.islands.size()) {
            gg.islands.resize(scene.islands.size());
            gg.dir_cpu.resize(scene.islands.size() * 12, 0);
            gg.dir_dirty = true;
        }
        const auto* g = scene.island_grids(i);
        const sea::IslandWater* iw = scene.island_water_info(i);
        GgIsland& e = gg.islands[i];
        if (e.valid && e.grids == g && e.water == iw) {
            return;
        }
        if (e.valid) {
            gg.stale_words += e.words;
        }
        const std::size_t w = scene.islands[i].width, h = scene.islands[i].height;
        std::uint32_t* d = &gg.dir_cpu[i * 12];
        std::fill(d, d + 12, 0U);
        gg.dir_dirty = true;
        auto owners = scene.island_ground_owners(i);
        e = GgIsland{g, iw, std::move(owners.first), std::move(owners.second), 0, true};
        if (g == nullptr || w == 0 || h == 0 || g->first.size() < w * h ||
            g->second.size() < w * h) {
            return; // w = h = 0: draws nothing (ground_list skips it too)
        }
        const std::size_t cw = (w + 7) / 8, ch = (h + 7) / 8;
        const bool water = iw != nullptr && iw->w == w && iw->h == h &&
                           iw->heights.size() >= w * h && iw->open.size() >= w * h &&
                           iw->shore.size() >= w * h && iw->sea_chunk.size() >= cw * ch;
        const bool classified = water && iw->empty_cell.size() == w * h;
        std::vector<std::uint32_t> words;
        words.reserve(w * h * 3 + (cw * ch + w * h) / 32 + 2);
        d[0] = static_cast<std::uint32_t>(w);
        d[1] = static_cast<std::uint32_t>(h);
        const auto base = static_cast<std::uint32_t>(gg.idata_words);
        auto here = [&] { return base + static_cast<std::uint32_t>(words.size()); };
        d[2] = here();
        for (std::size_t t = 0; t < w * h; ++t) {
            const std::uint32_t wh = water ? iw->heights[t] : g->second[t];
            words.push_back(std::uint32_t{g->first[t]} | std::uint32_t{g->second[t]} << 16 |
                            wh << 24);
        }
        if (water) {
            d[3] = here();
            for (std::size_t t = 0; t < w * h; ++t) {
                words.push_back(std::bit_cast<std::uint32_t>(iw->open[t]));
            }
            d[4] = here();
            for (std::size_t t = 0; t < w * h; ++t) {
                words.push_back(std::bit_cast<std::uint32_t>(iw->shore[t]));
            }
            auto bits = [&](std::size_t n, auto&& at) {
                const std::uint32_t at_word = here();
                words.resize(words.size() + (n + 31) / 32, 0U);
                for (std::size_t k = 0; k < n; ++k) {
                    if (at(k)) {
                        words[at_word - base + k / 32] |= 1U << (k % 32);
                    }
                }
                return at_word;
            };
            d[5] = bits(cw * ch, [&](std::size_t k) { return bool{iw->sea_chunk[k]}; });
            d[6] = classified ? bits(w * h, [&](std::size_t k) { return iw->empty_cell[k] != 0; })
                              : here();
            d[7] = std::bit_cast<std::uint32_t>(iw->shore_height);
            d[8] = 1U | (classified ? 2U : 0U);
        }
        const std::uint64_t need = (gg.idata_words + words.size()) * 4;
        if (gg.idata.get() == nullptr || gg.idata_cap < need) {
            std::uint64_t cap = std::max<std::uint64_t>(gg.idata_cap, std::uint64_t{1} << 20);
            if (!gg.idata && limits.prewarm_world) {
                // Allocate the directory's expected payload once, while loading.
                // Otherwise crossing an island boundary can submit an entire
                // world-buffer copy before the first chunk can be built.
                const std::uint64_t reserve_limit =
                    adapter_type == WGPUAdapterType_DiscreteGPU ? 32u << 20 : 8u << 20;
                std::uint64_t estimate = 0;
                for (const auto& island : scene.islands) {
                    const auto area = std::uint64_t{island.width} * island.height;
                    estimate += area * 12 + (area + 7) / 8 + (area + 511) / 512 + 16;
                }
                cap = std::max(cap, std::min(reserve_limit, (estimate + 255) & ~std::uint64_t{255}));
            }
            while (cap < need) {
                cap *= 2;
            }
            Buffer grown = make_buffer(dev(), "gg-idata", cap,
                                       WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst |
                                           WGPUBufferUsage_CopySrc);
            if (gg.idata.get() != nullptr && gg.idata_words > 0) {
                WGPUCommandEncoderDescriptor ed = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
                CommandEncoder enc(wgpuDeviceCreateCommandEncoder(dev(), &ed));
                wgpuCommandEncoderCopyBufferToBuffer(enc.get(), gg.idata.get(), 0, grown.get(), 0,
                                                     gg.idata_words * 4);
                submit(enc.get(), "gg-idata grow", false, nullptr, /*check_scope=*/false);
            }
            gg.idata = std::move(grown);
            gg.idata_cap = cap;
        }
        wgpuQueueWriteBuffer(queue(), gg.idata.get(), gg.idata_words * 4, words.data(),
                             words.size() * 4);
        gg.idata_words += words.size();
        e.words = words.size();
    }

    /// The ground, field and terrain planes of a GpuGround chunk, encoded into `enc`; the
    /// terrain also lands in `terrain_to` (the objects pass's input) when given. Empty when
    /// the passes cannot run (no scene to read the islands from, or no pipeline).
    std::vector<Plane> gg_encode(WGPUCommandEncoder enc, const GroundList& list, Rect r,
                                 WGPUBuffer terrain_to, std::uint64_t terrain_to_cap) {
        if (sync_scene == nullptr || list.group >= kGroups || r.w <= 0 || r.h <= 0 ||
            !gg_init()) {
            return {};
        }
        const Scene& scene = *sync_scene;
        gg_textures(scene.textures);
        // Drop the island data once replaced islands outweigh the live ones; every island the
        // list draws is then made resident again.
        if (gg.stale_words > gg.idata_words / 2 + (std::uint64_t{1} << 20)) {
            gg.islands.assign(gg.islands.size(), GgIsland{});
            gg.idata_words = gg.stale_words = 0;
        }
        for (const GroundSegment& s : list.segments) {
            if (s.island < scene.islands.size()) {
                gg_island(scene, s.island);
            }
        }
        if (gg.dir_dirty) {
            cb_scratch_reserve(gg.dir, gg.dir_cap, gg.dir_cpu.size() * 4,
                               WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst, "gg-dir");
            if (!gg.dir_cpu.empty()) {
                wgpuQueueWriteBuffer(queue(), gg.dir.get(), 0, gg.dir_cpu.data(),
                                     gg.dir_cpu.size() * 4);
            }
            gg.dir_dirty = false;
        }
        std::vector<std::uint32_t> segs, recs;
        segs.reserve(list.segments.size() * 9);
        recs.reserve(list.tiles.size() * 2);
        for (std::size_t k = 0; k < list.segments.size(); ++k) {
            const GroundSegment& s = list.segments[k];
            if (s.island >= scene.islands.size()) {
                continue;
            }
            const auto seg = static_cast<std::uint32_t>(segs.size() / 9);
            for (const std::int32_t v : {static_cast<std::int32_t>(s.island), s.off_x, s.off_y,
                                         s.clip.x, s.clip.y, s.clip.w, s.clip.h,
                                         static_cast<std::int32_t>(s.first),
                                         static_cast<std::int32_t>(s.count)}) {
                segs.push_back(static_cast<std::uint32_t>(v));
            }
            for (std::uint32_t t = s.first; t < s.first + s.count && t < list.tiles.size(); ++t) {
                recs.push_back(list.tiles[t]);
                recs.push_back(seg);
            }
        }
        const auto w = static_cast<std::uint32_t>(r.w), h = static_cast<std::uint32_t>(r.h);
        const std::uint64_t texels = std::uint64_t{w} * h;
        const auto water = sync_scene->textures.water();
        Bytes u;
        u.i32(r.x);
        u.i32(r.y);
        u.u32(w);
        u.u32(h);
        u.f32(static_cast<float>(kTile[list.group].w));
        u.f32(static_cast<float>(kTile[list.group].h));
        u.f32(ground_px_per_unit(list.group, scene.lift));
        u.u32(std::uint32_t{water[0]} << 16 | std::uint32_t{water[1]} << 8 | water[2]);
        u.u32(static_cast<std::uint32_t>(recs.size() / 2));
        u.u32(scene.flip_terrain_diag ? 1U : 0U);
        u.u32(0);
        u.u32(0);
        constexpr WGPUBufferUsage kIn = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
        constexpr WGPUBufferUsage kOut =
            WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst;
        cb_scratch_reserve(gg.uniform, gg.uniform_cap, u.b.size(),
                           WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst, "gg-uniform");
        wgpuQueueWriteBuffer(queue(), gg.uniform.get(), 0, u.b.data(), u.b.size());
        cb_scratch_reserve(gg.segs, gg.segs_cap, segs.size() * 4, kIn, "gg-segs");
        cb_scratch_reserve(gg.recs, gg.recs_cap, recs.size() * 4, kIn, "gg-recs");
        if (!segs.empty()) {
            wgpuQueueWriteBuffer(queue(), gg.segs.get(), 0, segs.data(), segs.size() * 4);
        }
        if (!recs.empty()) {
            wgpuQueueWriteBuffer(queue(), gg.recs.get(), 0, recs.data(), recs.size() * 4);
        }
        cb_scratch_reserve(gg.dir, gg.dir_cap, 16, kIn, "gg-dir");
        if (gg.idata.get() == nullptr) {
            cb_scratch_reserve(gg.idata, gg.idata_cap, 16, kIn, "gg-idata");
        }
        cb_scratch_reserve(gg.win, gg.win_cap, texels * 4, kOut, "gg-win");
        cb_scratch_reserve(gg.ground, gg.ground_cap, texels * 4, kOut, "gg-ground");
        cb_scratch_reserve(gg.field, gg.field_cap, texels * 4, kOut, "gg-field");
        cb_scratch_reserve(gg.terrain, gg.terrain_cap, texels * 2, kOut, "gg-terrain");
        const std::array<WGPUBuffer, 10> sig = {
            gg.uniform.get(), gg.segs.get(),  gg.recs.get(),  gg.dir.get(),   gg.idata.get(),
            gg.tex.get(),     gg.win.get(),   gg.ground.get(), gg.field.get(), gg.terrain.get()};
        if (sig != gg.sig || gg.bind.get() == nullptr) {
            const std::array entries = {buffer_entry(30, gg.uniform.get(), gg.uniform_cap),
                                        buffer_entry(31, gg.segs.get(), gg.segs_cap),
                                        buffer_entry(32, gg.recs.get(), gg.recs_cap),
                                        buffer_entry(33, gg.dir.get(), gg.dir_cap),
                                        buffer_entry(34, gg.idata.get(), gg.idata_cap),
                                        buffer_entry(35, gg.tex.get(), gg.tex_cap),
                                        buffer_entry(36, gg.win.get(), gg.win_cap),
                                        buffer_entry(37, gg.ground.get(), gg.ground_cap),
                                        buffer_entry(38, gg.field.get(), gg.field_cap),
                                        buffer_entry(39, gg.terrain.get(), gg.terrain_cap)};
            WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
            desc.label = sv("ground-build");
            desc.layout = gg.layout.get();
            desc.entryCount = entries.size();
            desc.entries = entries.data();
            gg.bind = BindGroup(wgpuDeviceCreateBindGroup(dev(), &desc));
            gg.sig = sig;
        }
        wgpuCommandEncoderClearBuffer(enc, gg.win.get(), 0, texels * 4);
        WGPUComputePassDescriptor pd = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
        const auto n_threads = static_cast<std::uint32_t>(recs.size()); // records x 2 triangles
        if (n_threads > 0) {
            WGPUComputePassEncoder cp = wgpuCommandEncoderBeginComputePass(enc, &pd);
            wgpuComputePassEncoderSetPipeline(cp, gg.raster.get());
            wgpuComputePassEncoderSetBindGroup(cp, 0, gg.bind.get(), 0, nullptr);
            wgpuComputePassEncoderDispatchWorkgroups(cp, (n_threads + 63) / 64, 1, 1);
            wgpuComputePassEncoderEnd(cp);
            wgpuComputePassEncoderRelease(cp);
        }
        {
            WGPUComputePassEncoder cp = wgpuCommandEncoderBeginComputePass(enc, &pd);
            wgpuComputePassEncoderSetPipeline(cp, gg.shade.get());
            wgpuComputePassEncoderSetBindGroup(cp, 0, gg.bind.get(), 0, nullptr);
            wgpuComputePassEncoderDispatchWorkgroups(cp, ((w + 1) / 2 + 7) / 8, (h + 7) / 8, 1);
            wgpuComputePassEncoderEnd(cp);
            wgpuComputePassEncoderRelease(cp);
        }
        std::vector<Plane> planes;
        planes.push_back(acquire_plane(WGPUTextureFormat_BGRA8Unorm, w, h));
        planes.push_back(acquire_plane(WGPUTextureFormat_RGBA8Uint, w, h));
        planes.push_back(acquire_plane(kTerrainFormat, w, h));
        if (!cb_copy_to_plane(enc, gg.ground.get(), w * 4, planes[0].texture.get(), w, h) ||
            !cb_copy_to_plane(enc, gg.field.get(), w * 4, planes[1].texture.get(), w, h) ||
            !cb_copy_to_plane(enc, gg.terrain.get(), w * 2, planes[2].texture.get(), w, h)) {
            return {};
        }
        if (terrain_to != nullptr && terrain_to_cap >= texels * 2) {
            wgpuCommandEncoderCopyBufferToBuffer(enc, gg.terrain.get(), 0, terrain_to, 0,
                                                 texels * 2);
        }
        // River chunks: the CPU's field of the river box over the GPU's (recorded after the
        // plane copy, so it wins; the rows go through a buffer to meet the 256-byte pitch).
        if (list.river_box) {
            const Rect b = *list.river_box;
            const auto bw = static_cast<std::uint32_t>(b.w), bh = static_cast<std::uint32_t>(b.h);
            const std::uint32_t pitch = (bw * 4 + 255) / 256 * 256;
            if (b.w <= 0 || b.h <= 0 || b.x < r.x || b.y < r.y || b.x + b.w > r.x + r.w ||
                b.y + b.h > r.y + r.h || list.river_field.size() != std::size_t{bw} * bh * 4) {
                return {};
            }
            std::vector<std::uint8_t> rows(std::size_t{pitch} * bh);
            for (std::uint32_t y = 0; y < bh; ++y) {
                std::memcpy(rows.data() + std::size_t{y} * pitch,
                            list.river_field.data() + std::size_t{y} * bw * 4, std::size_t{bw} * 4);
            }
            cb_scratch_reserve(gg.river, gg.river_cap, rows.size(),
                               WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst, "gg-river");
            wgpuQueueWriteBuffer(queue(), gg.river.get(), 0, rows.data(), rows.size());
            WGPUTexelCopyBufferInfo src = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
            src.buffer = gg.river.get();
            src.layout.bytesPerRow = pitch;
            src.layout.rowsPerImage = bh;
            WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
            dst.texture = planes[1].texture.get();
            dst.origin = {static_cast<std::uint32_t>(b.x - r.x), static_cast<std::uint32_t>(b.y - r.y), 0};
            dst.aspect = WGPUTextureAspect_All;
            const WGPUExtent3D ext = {bw, bh, 1};
            wgpuCommandEncoderCopyBufferToTexture(enc, &src, &dst, &ext);
        }
        ++gg.built;
        return planes;
    }

    /// Tracks per-island ground/water owners incrementally so Scene::with_updated_islands() ticks
    /// never wipe cached river chunks or re-raster stationary ground. Returns true when any terrain
    /// touching the cached viewport changed.
    bool sync_direct_ground_owners(const Scene& scene) {
        auto& d3 = direct_objects;
        auto& vp = d3.vp;
        const std::uint8_t rot = active_rot_slot & 3u;
        const std::size_t n_isl = scene.islands.size();
        bool ground_changed = false;
        if (d3.river_island_owners[rot].size() != n_isl || d3.river_lift[rot] != scene.lift ||
            d3.river_flip[rot] != scene.flip_terrain_diag) {
            for (auto it = d3.river_chunks.begin(); it != d3.river_chunks.end();) {
                it = (std::get<0>(it->first) == rot) ? d3.river_chunks.erase(it) : std::next(it);
            }
            d3.river_island_owners[rot].resize(n_isl);
            for (std::size_t i = 0; i < n_isl; ++i) {
                d3.river_island_owners[rot][i] = scene.island_ground_owners(i);
            }
            d3.river_lift[rot] = scene.lift;
            d3.river_flip[rot] = scene.flip_terrain_diag;
            vp.ground_valid = false;
            ground_changed = true;
        } else {
            for (std::size_t i = 0; i < n_isl; ++i) {
                auto cur = scene.island_ground_owners(i);
                if (d3.river_island_owners[rot][i].first.get() != cur.first.get() ||
                    d3.river_island_owners[rot][i].second.get() != cur.second.get()) {
                    d3.river_island_owners[rot][i] = std::move(cur);
                    for (std::size_t g = 0; g < kGroups; ++g) {
                        for (const auto& p : scene.layouts[g]) {
                            if (p.index != i) {
                                continue;
                            }
                            if (g == vp.ground_group && p.bounds.intersect(vp.ground_view)) {
                                vp.ground_valid = false;
                                ground_changed = true;
                            }
                            for (auto it = d3.river_chunks.begin(); it != d3.river_chunks.end();) {
                                if (std::get<0>(it->first) == rot && std::get<1>(it->first) == g &&
                                    chunk_rect(std::get<2>(it->first), std::get<3>(it->first))
                                        .intersect(p.bounds)
                                        .has_value()) {
                                    it = d3.river_chunks.erase(it);
                                } else {
                                    ++it;
                                }
                            }
                        }
                    }
                }
            }
        }
        return ground_changed;
    }

    /// ADR 0007 Stage 3b: Rasterizes ground, field, terrain, and optional enhanced FlowPlane
    /// directly over viewport rectangle `(view.x, view.y, gw, gh)` into persistent direct viewport
    /// textures (`vp.ground_t`, `vp.field_t`, `terrain_t`, `vp.flow_uv_t`, `vp.flow_aux_t`) without
    /// allocating 512x512 baked chunk textures.
    bool gg_encode_direct(WGPUCommandEncoder enc, const Scene& scene, Rect view, std::size_t group,
                          std::uint32_t gw, std::uint32_t gh, bool river_flow, bool& redrew) {
        redrew = false;
        if (group >= kGroups || gw == 0u || gh == 0u || !gg_init()) {
            return false;
        }
        auto& d3 = direct_objects;
        auto& vp = d3.vp;
        const std::uint8_t rot = active_rot_slot & 3u;
        const auto vis_chunks = visible_chunks(view);
        bool flow_ready_update = false;
        if (river_flow && scene.river_active()) {
            for (const auto& [cx, cy] : vis_chunks) {
                const auto rit = d3.river_chunks.find({rot, group, cx, cy});
                if (rit != d3.river_chunks.end() && rit->second.box) {
                    if (!rit->second.has_flow_built) {
                        flow_ready_update = true;
                        break;
                    }
                    for (const std::uint32_t id : rit->second.flow_waiting) {
                        if (scene.river_flow_done(id)) {
                            flow_ready_update = true;
                            break;
                        }
                    }
                    if (flow_ready_update) {
                        break;
                    }
                }
            }
        }
        if (vp.ground_valid && !flow_ready_update && vp.ground_group == group &&
            vp.ground_view == view && vp.ground_gw == gw && vp.ground_gh == gh &&
            vp.ground_rot == rot && vp.ground_lift == scene.lift &&
            vp.ground_flip == scene.flip_terrain_diag &&
            vp.ground_river_active == scene.river_active() &&
            vp.ground_river_flow == river_flow) {
            return true;
        }
        const Rect gr{view.x, view.y, static_cast<int>(gw), static_cast<int>(gh)};
        GroundList list = ground_list(scene, group, gr);
        gg_textures(scene.textures);
        if (gg.stale_words > gg.idata_words / 2 + (std::uint64_t{1} << 20)) {
            gg.islands.assign(gg.islands.size(), GgIsland{});
            gg.idata_words = gg.stale_words = 0;
        }
        for (const GroundSegment& s : list.segments) {
            if (s.island < scene.islands.size()) {
                static_cast<void>(scene.island_water_info(s.island));
                gg_island(scene, s.island);
            }
        }
        if (gg.dir_dirty) {
            cb_scratch_reserve(gg.dir, gg.dir_cap, gg.dir_cpu.size() * 4,
                               WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst, "gg-dir");
            if (!gg.dir_cpu.empty()) {
                wgpuQueueWriteBuffer(queue(), gg.dir.get(), 0, gg.dir_cpu.data(),
                                     gg.dir_cpu.size() * 4);
            }
            gg.dir_dirty = false;
        }
        struct RiverCopy {
            Rect dst_rect;
            std::uint64_t buf_offset = 0;
            std::uint32_t pitch = 0;
        };
        std::vector<RiverCopy> river_copies;
        std::vector<std::uint8_t> river_staging;
        std::vector<const river::FlowPlane*> active_flows;
        const bool wait_flow = !limits.background_fluid;
        const std::size_t cold_river_budget =
            limits.background_fluid ? std::size_t{1u} : std::numeric_limits<std::size_t>::max();
        std::size_t cold_rivers_built = 0u;
        bool river_deferred = false;
        if (scene.river_active()) {
            for (const auto& [cx, cy] : vis_chunks) {
                const DirectObjects::SceneChunkKey rkey{rot, group, cx, cy};
                const Rect cr = chunk_rect(cx, cy);
                auto rit = d3.river_chunks.find(rkey);
                std::optional<sea::SceneProbe> built_probe;
                if (rit == d3.river_chunks.end()) {
                    const auto box = chunk_river_box(scene, group, cr);
                    if (box && cold_rivers_built >= cold_river_budget) {
                        river_deferred = true;
                        continue;
                    }
                    DirectObjects::RiverChunkEntry entry;
                    if (box) {
                        built_probe = scene.ground_with_probe(*box, group, false).second;
                        const auto wf = scene.water_field_from(*box, *built_probe, group);
                        const std::size_t n = std::min(
                            {wf.cover.size(), wf.shore.size(), wf.depth.size(), wf.flags.size()});
                        entry.rgba.resize(n * 4u);
                        for (std::size_t i = 0; i < n; ++i) {
                            entry.rgba[i * 4u + 0u] = wf.cover[i];
                            entry.rgba[i * 4u + 1u] = wf.shore[i];
                            entry.rgba[i * 4u + 2u] = wf.depth[i];
                            entry.rgba[i * 4u + 3u] = wf.flags[i];
                        }
                        entry.box = *box;
                        ++cold_rivers_built;
                    }
                    rit = d3.river_chunks.emplace(rkey, std::move(entry)).first;
                }
                if (!rit->second.box) {
                    continue;
                }
                const Rect& sb = *rit->second.box;
                if (river_flow) {
                    bool need_flow = !rit->second.has_flow_built;
                    if (!need_flow) {
                        for (const std::uint32_t id : rit->second.flow_waiting) {
                            if (scene.river_flow_done(id)) {
                                need_flow = true;
                                break;
                            }
                        }
                    }
                    if (need_flow) {
                        if (!built_probe && cold_rivers_built >= cold_river_budget) {
                            river_deferred = true;
                        } else {
                            if (!built_probe) {
                                built_probe = scene.ground_with_probe(sb, group, false).second;
                                ++cold_rivers_built;
                            }
                            rit->second.flow_waiting.clear();
                            rit->second.flow = scene.flow_plane(cr, group, *built_probe, sb,
                                                                wait_flow,
                                                                &rit->second.flow_waiting);
                            rit->second.has_flow_built = true;
                        }
                    }
                    const auto& fl = rit->second.flow;
                    const std::size_t texels = std::size_t{fl.nx} * fl.ny;
                    if (fl.nx >= 2u && fl.ny >= 2u && fl.stride_px >= 1u && fl.stride_px <= 63u &&
                        fl.uv.size() == texels * 2u && fl.aux.size() == texels * 4u &&
                        fl.shear.size() == texels) {
                        active_flows.push_back(&fl);
                    }
                }
                const auto clipped = sb.intersect(view);
                if (!clipped || clipped->w <= 0 || clipped->h <= 0) {
                    continue;
                }
                const auto cw = static_cast<std::uint32_t>(clipped->w);
                const auto ch = static_cast<std::uint32_t>(clipped->h);
                const std::uint32_t pitch = (cw * 4u + 255u) / 256u * 256u;
                // Align each sub-copy buffer offset to 256 bytes for WebGPU CopyBufferToTexture.
                const std::size_t off = (river_staging.size() + 255u) & ~std::size_t{255u};
                river_staging.resize(off + std::size_t{pitch} * ch, 0u);
                const std::uint32_t sx0 = static_cast<std::uint32_t>(clipped->x - sb.x);
                const std::uint32_t sy0 = static_cast<std::uint32_t>(clipped->y - sb.y);
                const std::uint32_t src_w = static_cast<std::uint32_t>(sb.w);
                for (std::uint32_t row = 0; row < ch; ++row) {
                    const std::size_t src_off = (std::size_t{sy0 + row} * src_w + sx0) * 4u;
                    std::memcpy(river_staging.data() + off + std::size_t{row} * pitch,
                                rit->second.rgba.data() + src_off, std::size_t{cw} * 4u);
                }
                river_copies.push_back(RiverCopy{*clipped, static_cast<std::uint64_t>(off), pitch});
            }
        }
        // Assemble viewport FlowPlane lattice from cached river chunks when enhanced rivers are on.
        vp.flow_flags = 0u;
        vp.ground_river_chunks = active_flows.size();
        if (!active_flows.empty()) {
            const std::uint32_t stride = active_flows[0]->stride_px;
            const int s = static_cast<int>(stride);
            const int i0 = div_euclid(view.x, s);
            const int j0 = div_euclid(view.y, s);
            const int i1 = div_euclid(view.x + std::max(view.w, 1) - 1, s);
            const int j1 = div_euclid(view.y + std::max(view.h, 1) - 1, s);
            const auto nx = static_cast<std::uint32_t>(i1 - i0 + 2);
            const auto ny = static_cast<std::uint32_t>(j1 - j0 + 2);
            const auto off_x = static_cast<std::uint32_t>(view.x - i0 * s);
            const auto off_y = static_cast<std::uint32_t>(view.y - j0 * s);
            if (nx >= 2u && ny >= 2u && nx <= max_tex_2d && ny <= max_tex_2d && off_x < 64u &&
                off_y < 64u) {
                const std::size_t n_cells = std::size_t{nx} * ny;
                d3.flow_uv_scratch.assign(n_cells * 4u, 0);
                d3.flow_aux_scratch.assign(n_cells * 4u, 0u);
                for (const river::FlowPlane* fl : active_flows) {
                    if (fl->stride_px != stride) {
                        continue;
                    }
                    const int ci0 = div_euclid(fl->x0, s);
                    const int cj0 = div_euclid(fl->y0, s);
                    const int gx0 = std::max(i0, ci0);
                    const int gy0 = std::max(j0, cj0);
                    const int gx1 = std::min(i0 + static_cast<int>(nx),
                                             ci0 + static_cast<int>(fl->nx));
                    const int gy1 = std::min(j0 + static_cast<int>(ny),
                                             cj0 + static_cast<int>(fl->ny));
                    for (int gy = gy0; gy < gy1; ++gy) {
                        const std::size_t sy = static_cast<std::size_t>(gy - cj0);
                        const std::size_t dy = static_cast<std::size_t>(gy - j0);
                        for (int gx = gx0; gx < gx1; ++gx) {
                            const std::size_t sx = static_cast<std::size_t>(gx - ci0);
                            const std::size_t dx = static_cast<std::size_t>(gx - i0);
                            const std::size_t si = sy * fl->nx + sx;
                            const std::size_t di = dy * nx + dx;
                            const std::uint8_t sv = fl->aux[si * 4u + 0u];
                            if (sv > d3.flow_aux_scratch[di * 4u + 0u]) {
                                d3.flow_uv_scratch[di * 4u + 0u] = fl->uv[si * 2u + 0u];
                                d3.flow_uv_scratch[di * 4u + 1u] = fl->uv[si * 2u + 1u];
                                d3.flow_uv_scratch[di * 4u + 2u] =
                                    static_cast<std::int16_t>(fl->shear[si]);
                                d3.flow_uv_scratch[di * 4u + 3u] = 0;
                                d3.flow_aux_scratch[di * 4u + 0u] = sv;
                                d3.flow_aux_scratch[di * 4u + 1u] = fl->aux[si * 4u + 1u];
                                d3.flow_aux_scratch[di * 4u + 2u] = fl->aux[si * 4u + 2u];
                                d3.flow_aux_scratch[di * 4u + 3u] = fl->aux[si * 4u + 3u];
                            }
                        }
                    }
                }
                ensure_direct_flow_target(nx, ny);
                if (vp.flow_uv_t && vp.flow_aux_t) {
                    write_layer(queue(), vp.flow_uv_t.get(), 0, 0, 0, nx, ny, 8u,
                                d3.flow_uv_scratch.data(), d3.flow_uv_scratch.size() * 2u);
                    write_layer(queue(), vp.flow_aux_t.get(), 0, 0, 0, nx, ny, 4u,
                                d3.flow_aux_scratch.data(), d3.flow_aux_scratch.size());
                    vp.flow_flags = kChunkFlagFlow | (stride << kChunkStrideShift) |
                                    ((off_x & 63u) << 17u) | ((off_y & 63u) << 23u);
                }
            }
        }

        std::vector<std::uint32_t> segs, recs;
        segs.reserve(list.segments.size() * 9);
        recs.reserve(list.tiles.size() * 2);
        for (const GroundSegment& s : list.segments) {
            if (s.island >= scene.islands.size()) {
                continue;
            }
            const auto seg = static_cast<std::uint32_t>(segs.size() / 9);
            for (const std::int32_t v : {static_cast<std::int32_t>(s.island), s.off_x, s.off_y,
                                         s.clip.x, s.clip.y, s.clip.w, s.clip.h,
                                         static_cast<std::int32_t>(s.first),
                                         static_cast<std::int32_t>(s.count)}) {
                segs.push_back(static_cast<std::uint32_t>(v));
            }
            for (std::uint32_t t = s.first; t < s.first + s.count && t < list.tiles.size(); ++t) {
                recs.push_back(list.tiles[t]);
                recs.push_back(seg);
            }
        }
        const std::uint64_t texels = std::uint64_t{gw} * gh;
        const auto water = scene.textures.water();
        Bytes u;
        u.i32(gr.x);
        u.i32(gr.y);
        u.u32(gw);
        u.u32(gh);
        u.f32(static_cast<float>(kTile[group].w));
        u.f32(static_cast<float>(kTile[group].h));
        u.f32(ground_px_per_unit(group, scene.lift));
        u.u32(std::uint32_t{water[0]} << 16 | std::uint32_t{water[1]} << 8 | water[2]);
        u.u32(static_cast<std::uint32_t>(recs.size() / 2));
        u.u32(scene.flip_terrain_diag ? 1U : 0U);
        u.u32(0);
        u.u32(0);
        constexpr WGPUBufferUsage kIn = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
        constexpr WGPUBufferUsage kOut =
            WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst;
        cb_scratch_reserve(gg.uniform, gg.uniform_cap, u.b.size(),
                           WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst, "gg-uniform");
        wgpuQueueWriteBuffer(queue(), gg.uniform.get(), 0, u.b.data(), u.b.size());
        cb_scratch_reserve(gg.segs, gg.segs_cap, segs.size() * 4, kIn, "gg-segs");
        cb_scratch_reserve(gg.recs, gg.recs_cap, recs.size() * 4, kIn, "gg-recs");
        if (!segs.empty()) {
            wgpuQueueWriteBuffer(queue(), gg.segs.get(), 0, segs.data(), segs.size() * 4);
        }
        if (!recs.empty()) {
            wgpuQueueWriteBuffer(queue(), gg.recs.get(), 0, recs.data(), recs.size() * 4);
        }
        cb_scratch_reserve(gg.dir, gg.dir_cap, 16, kIn, "gg-dir");
        if (gg.idata.get() == nullptr) {
            cb_scratch_reserve(gg.idata, gg.idata_cap, 16, kIn, "gg-idata");
        }
        cb_scratch_reserve(gg.win, gg.win_cap, texels * 4, kOut, "gg-win");
        cb_scratch_reserve(gg.ground, gg.ground_cap, texels * 4, kOut, "gg-ground");
        cb_scratch_reserve(gg.field, gg.field_cap, texels * 4, kOut, "gg-field");
        cb_scratch_reserve(gg.terrain, gg.terrain_cap, texels * 2, kOut, "gg-terrain");
        const std::array<WGPUBuffer, 10> sig = {
            gg.uniform.get(), gg.segs.get(),  gg.recs.get(),  gg.dir.get(),   gg.idata.get(),
            gg.tex.get(),     gg.win.get(),   gg.ground.get(), gg.field.get(), gg.terrain.get()};
        if (sig != gg.sig || gg.bind.get() == nullptr) {
            const std::array entries = {buffer_entry(30, gg.uniform.get(), gg.uniform_cap),
                                        buffer_entry(31, gg.segs.get(), gg.segs_cap),
                                        buffer_entry(32, gg.recs.get(), gg.recs_cap),
                                        buffer_entry(33, gg.dir.get(), gg.dir_cap),
                                        buffer_entry(34, gg.idata.get(), gg.idata_cap),
                                        buffer_entry(35, gg.tex.get(), gg.tex_cap),
                                        buffer_entry(36, gg.win.get(), gg.win_cap),
                                        buffer_entry(37, gg.ground.get(), gg.ground_cap),
                                        buffer_entry(38, gg.field.get(), gg.field_cap),
                                        buffer_entry(39, gg.terrain.get(), gg.terrain_cap)};
            WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
            desc.label = sv("ground-build");
            desc.layout = gg.layout.get();
            desc.entryCount = entries.size();
            desc.entries = entries.data();
            gg.bind = BindGroup(wgpuDeviceCreateBindGroup(dev(), &desc));
            gg.sig = sig;
        }
        wgpuCommandEncoderClearBuffer(enc, gg.win.get(), 0, texels * 4);
        WGPUComputePassDescriptor pd = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
        const auto n_threads = static_cast<std::uint32_t>(recs.size());
        if (n_threads > 0) {
            WGPUComputePassEncoder cp = wgpuCommandEncoderBeginComputePass(enc, &pd);
            wgpuComputePassEncoderSetPipeline(cp, gg.raster.get());
            wgpuComputePassEncoderSetBindGroup(cp, 0, gg.bind.get(), 0, nullptr);
            wgpuComputePassEncoderDispatchWorkgroups(cp, (n_threads + 63) / 64, 1, 1);
            wgpuComputePassEncoderEnd(cp);
            wgpuComputePassEncoderRelease(cp);
        }
        {
            WGPUComputePassEncoder cp = wgpuCommandEncoderBeginComputePass(enc, &pd);
            wgpuComputePassEncoderSetPipeline(cp, gg.shade.get());
            wgpuComputePassEncoderSetBindGroup(cp, 0, gg.bind.get(), 0, nullptr);
            wgpuComputePassEncoderDispatchWorkgroups(cp, ((gw + 1) / 2 + 7) / 8, (gh + 7) / 8, 1);
            wgpuComputePassEncoderEnd(cp);
            wgpuComputePassEncoderRelease(cp);
        }
        if (!cb_copy_to_plane(enc, gg.ground.get(), gw * 4, vp.ground_t.get(), gw, gh) ||
            !cb_copy_to_plane(enc, gg.field.get(), gw * 4, vp.field_t.get(), gw, gh) ||
            !cb_copy_to_plane(enc, gg.terrain.get(), gw * 2, terrain_t.get(), gw, gh)) {
            return false;
        }
        if (!river_copies.empty() && !river_staging.empty()) {
            cb_scratch_reserve(gg.river, gg.river_cap, river_staging.size(),
                               WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst, "gg-river");
            wgpuQueueWriteBuffer(queue(), gg.river.get(), 0, river_staging.data(),
                                 river_staging.size());
            for (const RiverCopy& rc : river_copies) {
                const auto bw = static_cast<std::uint32_t>(rc.dst_rect.w);
                const auto bh = static_cast<std::uint32_t>(rc.dst_rect.h);
                WGPUTexelCopyBufferInfo src = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
                src.buffer = gg.river.get();
                src.layout.offset = rc.buf_offset;
                src.layout.bytesPerRow = rc.pitch;
                src.layout.rowsPerImage = bh;
                WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
                dst.texture = vp.field_t.get();
                dst.origin = {static_cast<std::uint32_t>(rc.dst_rect.x - gr.x),
                              static_cast<std::uint32_t>(rc.dst_rect.y - gr.y), 0};
                dst.aspect = WGPUTextureAspect_All;
                const WGPUExtent3D ext = {bw, bh, 1};
                wgpuCommandEncoderCopyBufferToTexture(enc, &src, &dst, &ext);
            }
        }
        vp.ground_valid = !river_deferred;
        vp.ground_group = group;
        vp.ground_view = view;
        vp.ground_gw = gw;
        vp.ground_gh = gh;
        vp.ground_rot = rot;
        vp.ground_lift = scene.lift;
        vp.ground_flip = scene.flip_terrain_diag;
        vp.ground_river_active = scene.river_active();
        vp.ground_river_flow = river_flow;
        redrew = true;
        ++gg.built;
        return true;
    }

    Plane acquire_reduce_plane(WGPUTextureFormat fmt, std::uint32_t w, std::uint32_t h) {
        const auto pooled = std::find_if(reduce_plane_pool.begin(), reduce_plane_pool.end(),
                                         [&](const Plane& p) {
                                             return p.format == fmt && p.w == w && p.h == h;
                                         });
        if (pooled != reduce_plane_pool.end()) {
            Plane p = std::move(*pooled);
            if (pooled != std::prev(reduce_plane_pool.end())) {
                *pooled = std::move(reduce_plane_pool.back());
            }
            reduce_plane_pool.pop_back();
            return p;
        }
        Plane p;
        p.format = fmt;
        p.w = w;
        p.h = h;
        p.render_attachment = true;
        p.texture = make_texture(dev(), "reduced", fmt, w, h, 1,
                                 WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding |
                                     WGPUTextureUsage_CopyDst | WGPUTextureUsage_CopySrc);
        p.view = make_view(p.texture.get(), false);
        return p;
    }

    /// The chunk at `r` of a derived level: the four chunks of `src` (index
    /// qy * 2 + qx, null = nothing there) reduced 2x on the GPU into its
    /// quadrants (reduce_fs; chunk_reduce.hpp is the reference). The planes
    /// ground, objects, field and terrain exist where a source has them; base
    /// and the flow lattice are not derived. Submits its own commands.
    std::optional<Chunk> reduce_quad(const std::array<const Chunk*, 4>& src, const Rect& r,
                                     Px water) {
        const std::uint32_t n = static_cast<std::uint32_t>(kChunk);
        std::uint32_t flags = 0;
        for (const Chunk* c : src) {
            flags |= c != nullptr ? (c->flags & (15U | 128U)) : 0U;
        }
        Chunk out;
        const std::array formats = {WGPUTextureFormat_BGRA8Unorm, WGPUTextureFormat_RGBA8Unorm,
                                    WGPUTextureFormat_RGBA8Uint, kTerrainFormat, kTerrainFormat};
        std::array<WGPURenderPassColorAttachment, 5> ca;
        const std::array<WGPUColor, 5> clear = {
            {{water[0] / 255.0, water[1] / 255.0, water[2] / 255.0, 0.0},
             {0.0, 0.0, 0.0, 0.0},
             {255.0, 255.0, 255.0, 1.0},
             {65535.0, 0.0, 0.0, 0.0},
             {0.0, 0.0, 0.0, 0.0}}};
        for (std::size_t i = 0; i < 5; ++i) {
            Plane p = acquire_reduce_plane(formats[i], n, n);
            ca[i] = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
            ca[i].view = p.view.get();
            ca[i].loadOp = WGPULoadOp_Clear;
            ca[i].storeOp = WGPUStoreOp_Store;
            ca[i].clearValue = clear[i];
            out.planes.push_back(std::move(p));
        }
        // The uniform slots: the quadrant origin and the open-water colour.
        std::vector<std::uint8_t> slots(std::size_t{kReduceSlot} * 4, 0);
        for (std::uint32_t q = 0; q < 4; ++q) {
            Bytes b;
            b.i32(static_cast<std::int32_t>((q % 2) * (n / 2)));
            b.i32(static_cast<std::int32_t>((q / 2) * (n / 2)));
            b.i32(0);
            b.i32(0);
            for (std::size_t k = 0; k < 4; ++k) {
                b.u32(water[k]);
            }
            std::copy(b.b.begin(), b.b.end(),
                      slots.begin() + static_cast<std::ptrdiff_t>(std::size_t{q} * kReduceSlot));
        }
        wgpuQueueWriteBuffer(queue(), reduce_uniform.get(), 0, slots.data(), slots.size());
        WGPUCommandEncoderDescriptor ed = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
        CommandEncoder enc(wgpuDeviceCreateCommandEncoder(dev(), &ed));
        WGPURenderPassDescriptor rd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        rd.colorAttachmentCount = ca.size();
        rd.colorAttachments = ca.data();
        WGPURenderPassEncoder p = wgpuCommandEncoderBeginRenderPass(enc.get(), &rd);
        wgpuRenderPassEncoderSetPipeline(p, reduce_pipe.get());
        wgpuRenderPassEncoderSetBindGroup(p, 0, empty_bind.get(), 0, nullptr);
        wgpuRenderPassEncoderSetBindGroup(p, 2, empty_bind.get(), 0, nullptr);
        for (std::uint32_t q = 0; q < 4; ++q) {
            if (src[q] == nullptr) {
                continue;
            }
            const std::uint32_t offset = q * kReduceSlot;
            wgpuRenderPassEncoderSetBindGroup(p, 1, src[q]->bind.get(), 0, nullptr);
            wgpuRenderPassEncoderSetBindGroup(p, 3, reduce_bind.get(), 1, &offset);
            wgpuRenderPassEncoderSetScissorRect(p, (q % 2) * (n / 2), (q / 2) * (n / 2), n / 2,
                                                n / 2);
            wgpuRenderPassEncoderDraw(p, 3, 1, 0, 0);
        }
        wgpuRenderPassEncoderEnd(p);
        wgpuRenderPassEncoderRelease(p);
        if (!submit(enc.get(), "reduce", false, nullptr, /*check_scope=*/false)) {
            return std::nullopt;
        }
        // The chunk's bind group: the planes a source had, dummies for the rest
        // (the textures of the others stay allocated until the chunk is dropped).
        const WGPUTextureView gv =
            (flags & 1U) != 0 ? out.planes[0].view.get() : dummy_color.second.get();
        const WGPUTextureView ov =
            (flags & 2U) != 0 ? out.planes[1].view.get() : dummy_color.second.get();
        const WGPUTextureView fv =
            (flags & 4U) != 0 ? out.planes[2].view.get() : dummy_field.second.get();
        const WGPUTextureView tv =
            (flags & 8U) != 0 ? out.planes[3].view.get() : dummy_terrain.second.get();
        const WGPUTextureView odv =
            (flags & 128U) != 0 ? out.planes[4].view.get() : dummy_obj_depth.second.get();
        out.flags = flags;
        out.uniform = chunk_uniform(r, flags);
        const std::array entries = {buffer_entry(0, out.uniform.get(), 16),
                                    view_entry(1, gv),
                                    view_entry(2, ov),
                                    view_entry(3, fv),
                                    view_entry(4, tv),
                                    view_entry(5, dummy_base.second.get()),
                                    view_entry(kFlowVelocityBinding, dummy_flow_uv.second.get()),
                                    view_entry(kFlowAuxBinding, dummy_flow_aux.second.get()),
                                    view_entry(kSubmergedBinding, dummy_base.second.get()),
                                    view_entry(kObjDepthBinding, odv)};
        WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        desc.label = sv("chunk");
        desc.layout = chunk_layout.get();
        desc.entryCount = entries.size();
        desc.entries = entries.data();
        out.bind = BindGroup(wgpuDeviceCreateBindGroup(dev(), &desc));
        out.real = true;
        return out;
    }

    /// Puts `fresh` in the place of `slot`. The replaced chunk's planes are reused
    /// by later uploads (its bind group goes with it; queued GPU work keeps what
    /// it reads alive).
    void replace_chunk(Chunk& slot, Chunk fresh) {
        Chunk old = std::move(slot);
        // A refresh of this key changes its contents, not its usage history.
        fresh.drawn_at = old.drawn_at;
        fresh.wanted_at = old.wanted_at;
        fresh.overview_at = old.overview_at;
        slot = std::move(fresh);
        recycle_chunk(old);
    }

    /// The CPU cache can hold thousands of small GPU draw lists. Mirroring its size here
    /// would retain up to 4.5 MiB of full-size planes per list, plus flow. Trim after the
    /// draw list is known, so a source actually used by a stand-in cannot disappear.
    void trim_history(GpuStats& stats, const FrameRenderer& frames) {
        auto cap = limits.active_chunk_limit;
        if (chunks.size() <= cap) {
            return;
        }
        // An open-water tile with no planes costs a uniform and a bind group.
        // Do not let these displace full terrain on wide views. Still bound the
        // number of records scanned each frame, even on an entirely empty sea.
        if (empty_history_allowance != 0) {
            std::size_t spare = 0;
            for (const auto& entry : chunks) {
                if (entry.second.real && entry.second.planes.empty() &&
                    ++spare == empty_history_allowance) {
                    break;
                }
            }
            cap += spare;
            if (chunks.size() <= cap) {
                return;
            }
        }
        for (const ChunkKey& key : prefetch) {
            if (const auto it = chunks.find(key); it != chunks.end()) {
                it->second.wanted_at = hot_frame_seq;
            }
        }
        std::vector<decltype(chunks)::iterator> victims;
        victims.reserve(chunks.size());
        // A cached GPU reduction cannot necessarily be recreated: the CPU may already
        // have trimmed its children. Keep every derived level (including intermediate
        // reductions) on the CPU cache's lifetime, outside the ordinary history budget.
        const auto built = frames.levels().built_count();
        const bool reduced =
            render::gpu_objects(frames.chunk_builder) && built < frames.levels().size();
        std::size_t ordinary = 0;
        for (auto it = chunks.begin(); it != chunks.end(); ++it) {
            if (reduced && std::get<0>(it->first) >= built) {
                continue;
            }
            ++ordinary;
            const auto& c = it->second;
            if (c.drawn_at != hot_frame_seq && c.wanted_at != hot_frame_seq) {
                victims.push_back(it);
            }
        }
        if (ordinary <= cap) {
            return;
        }
        const std::size_t n = std::min(ordinary - cap, victims.size());
        if (n < victims.size()) {
            // A recent overview centre covers many finer chunks on a return visit.
            // Give these sources up to a quarter of the existing budget. They
            // always yield to the current view, stand-ins and prefetch selection.
            auto end = std::partition(victims.begin(), victims.end(), [](const auto& it) {
                return it->second.overview_at == 0;
            });
            const auto reserve = std::min(cap / 4, victims.size() - n);
            const auto cutoff = victims.end() - static_cast<std::ptrdiff_t>(reserve);
            if (end < cutoff) {
                std::nth_element(end, cutoff, victims.end(), [](const auto& a, const auto& b) {
                    return std::tie(a->second.overview_at, a->first) <
                           std::tie(b->second.overview_at, b->first);
                });
                end = cutoff;
            }
            // Evict unused guesses before any previously displayed view, then oldest first.
            std::nth_element(victims.begin(), victims.begin() + static_cast<std::ptrdiff_t>(n),
                             end, [](const auto& a, const auto& b) {
                                 return std::tie(a->second.drawn_at, a->second.wanted_at, a->first) <
                                        std::tie(b->second.drawn_at, b->second.wanted_at, b->first);
                             });
        }
        for (std::size_t i = 0; i < n; ++i) {
            const auto before = plane_pool.size() + reduce_plane_pool.size();
            const auto count = victims[i]->second.planes.size();
            drop_chunk(victims[i]);
            stats.planes_freed +=
                count - ((plane_pool.size() + reduce_plane_pool.size()) - before);
        }
        stats.history_drops = n;
    }

    /// Uploads newly built visible chunks (a few per frame), adds stand-ins
    /// for missing ones, and drops GPU chunks the CPU cache no longer holds.
    /// Fills the drop, upload and placeholder timers and counters of `stats`
    /// (the rest of the sync time is the scan).
    std::size_t sync_chunks(const FrameRenderer& frames, std::size_t group,
                            const std::vector<std::pair<int, int>>& visible,
                            const std::vector<ChunkKey>& margin,
                            const std::vector<ChunkKey>& adjacent,
                            const std::vector<ChunkKey>& ring, std::uint64_t fade_now,
                            GpuStats& stats) {
        std::set<ChunkKey> keys;
        const bool same_group = park_box_fresh && park_group == group;
        const auto previous = park_box;
        park_group = group;
        park_box_fresh = true;
        park_box = {std::numeric_limits<int>::max(), std::numeric_limits<int>::max(),
                    std::numeric_limits<int>::min(), std::numeric_limits<int>::min()};
        for (const auto& [cx, cy] : visible) {
            keys.insert({group, cx, cy});
            park_box = {std::min(park_box[0], cx), std::min(park_box[1], cy),
                        std::max(park_box[2], cx), std::max(park_box[3], cy)};
        }
        // At overview zoom two distant island centres can still have overlapping
        // view rectangles. A jump past the one-chunk pan margin needs the same
        // immediate fill as a fully disjoint jump. Test centres in half-chunks.
        const auto crossed_margin = [&](std::size_t axis) {
            const auto delta = std::int64_t{park_box[axis]} + park_box[axis + 2] -
                               previous[axis] - previous[axis + 2];
            return std::abs(delta) > 2;
        };
        const bool jumped = same_group && (park_box[0] > previous[2] || park_box[2] < previous[0] ||
                                           park_box[1] > previous[3] || park_box[3] < previous[1] ||
                                           crossed_margin(0) || crossed_margin(1));
        // Remember the arrival point until the next jump or scale change.
        // Recentring this on every pan frame would crowd out actual destinations.
        if (!same_group || jumped) {
            overview_focus = {};
        }
        if (!same_group || frames.zoom_direction != 0.0) {
            preserve_jump_history = false;
        } else if (jumped) {
            preserve_jump_history = true;
        }
        auto placeholder = [&](const ChunkKey& key) {
            const auto p0 = Clock::now();
            Chunk c;
            c.jump_hole = jumped;
            chunks.emplace(key, std::move(c));
            ++stats.placeholders;
            stats.sync_placeholder_ms += ms_since(p0);
        };
        for (auto it = chunks.begin(); it != chunks.end();) {
            const bool keep =
                it->second.real ? frames.chunk(it->first) != nullptr : keys.contains(it->first);
            if (keep) {
                ++it;
                continue;
            }
            const auto d0 = Clock::now();
            const std::size_t kept = plane_pool.size() + reduce_plane_pool.size();
            const std::size_t planes = it->second.planes.size();
            it = drop_chunk(it);
            // Planes the pool had no room for were freed with the chunk, here.
            stats.planes_freed +=
                planes - ((plane_pool.size() + reduce_plane_pool.size()) - kept);
            ++stats.chunks_dropped;
            stats.sync_drop_ms += ms_since(d0);
        }
        // Select CPU-ready keys in priority order, independent of residency. Counting all
        // resident neighbours first allowed a full low-priority zoom ring to block a new
        // minimap hint or pan edge indefinitely. A forecast may need more than
        // one view at 4K. Grow only into the space left by the visible chunks.
        std::size_t prefetch_limit = limits.prefetch_chunks;
        std::size_t prefetch_rate = limits.prefetch_per_frame;
        if (!frames.zoom_views.empty() && prefetch_limit != 0 && prefetch_rate != 0) {
            // Idle guesses must leave space for previously visited islands.
            // At overview the next zoom can only shrink the footprint, so
            // the normal margin budget is enough until the wheel moves.
            const bool moving = frames.zoom_direction != 0.0;
            const bool overview = group + 1 == frames.levels().built_count();
            auto cap = limits.active_chunk_limit;
            if (!moving) {
                cap = overview || preserve_jump_history ? 0 : cap - cap / 4;
            }
            const auto spare = cap - std::min(cap, keys.size());
            prefetch_limit = std::min<std::size_t>(512, std::max(prefetch_limit, spare));
            if (moving && limits.zoom_prefetch_per_frame != 0) {
                prefetch_rate = std::min(limits.zoom_prefetch_per_frame, limits.uploads_per_frame);
            }
        }
        prefetch.clear();
        std::vector<ChunkKey> promoted;
        for (const auto* list : {&margin, &adjacent, &ring}) {
            for (const auto& key : *list) {
                if (prefetch.size() >= prefetch_limit) {
                    break;
                }
                if ((promoted.empty() || !std::binary_search(promoted.begin(), promoted.end(), key)) &&
                    frames.chunk(key) != nullptr) {
                    prefetch.push_back(key);
                }
            }
            // The planner's lists are disjoint except when a minimap hint
            // promotes keys from the forecast or the zoom-out ring into margin.
            if (list == &margin && frames.hint_view && prefetch.size() < prefetch_limit) {
                promoted = prefetch;
                std::sort(promoted.begin(), promoted.end());
            }
        }
        // Keep partial uploads only for the same CPU chunk. A replacement with object
        // draws takes the immediate path and would never visit advance_upload again.
        for (auto it = staged.begin(); it != staged.end();) {
            if (frames.chunk(it->first) == it->second.chunk &&
                (keys.contains(it->first) ||
                 std::find(prefetch.begin(), prefetch.end(), it->first) != prefetch.end())) {
                ++it;
            } else {
                const auto next = std::next(it);
                drop_staged(it);
                it = next;
            }
        }
        std::size_t uploads = 0;
        bool waiting = false;       // a visible chunk is not (yet) on the GPU
        bool partial_spent = false; // a chunk's upload was cut short by the time budget
        bool atlas_budget_spent = false;
        // A derived level under GpuList: its objects live only in the children's
        // GPU textures, so the chunk is reduced on the GPU here (item 1), not
        // taken from the CPU derived chunk (whose GpuList children have no objects
        // pixels, which showed as empty far-zoom objects).
        const bool gpu_derived = levels != nullptr && group >= levels->built_count() &&
                                 group < levels->size() &&
                                 render::gpu_objects(frames.chunk_builder);
        // Order visible chunk uploads center-out (not left-to-right std::set order) so rapid zoom-out
        // or rightward panning never leaves a vertical unrendered void strip on the right edge!
        std::vector<ChunkKey> ordered_keys(keys.begin(), keys.end());
        if (!visible.empty()) {
            double mean_x = 0.0;
            double mean_y = 0.0;
            for (const auto& [cx, cy] : visible) {
                mean_x += static_cast<double>(cx);
                mean_y += static_cast<double>(cy);
            }
            mean_x /= static_cast<double>(visible.size());
            mean_y /= static_cast<double>(visible.size());
            std::stable_sort(ordered_keys.begin(), ordered_keys.end(),
                             [&](const ChunkKey& a, const ChunkKey& b) {
                                 const double dax = static_cast<double>(std::get<1>(a)) - mean_x;
                                 const double day = static_cast<double>(std::get<2>(a)) - mean_y;
                                 const double dbx = static_cast<double>(std::get<1>(b)) - mean_x;
                                 const double dby = static_cast<double>(std::get<2>(b)) - mean_y;
                                 return (dax * dax + day * day) < (dbx * dbx + dby * dby);
                             });
        }
        const auto begin = Clock::now();
        const auto deadline = std::exchange(chunk_deadline, std::nullopt);
        bool has_ready_jump_hole = false;
        for (const auto& key : ordered_keys) {
            const auto it = chunks.find(key);
            if (it != chunks.end() && !it->second.real && it->second.jump_hole &&
                frames.chunk(key) != nullptr) {
                has_ready_jump_hole = true;
                break;
            }
        }
        double budget_ms = limits.upload_budget_ms;
        if (has_ready_jump_hole && budget_ms > 0.0) {
            // Avoid dribbling ready jumped-to island chunks across many frames as open-sea squares.
            budget_ms = std::max(budget_ms, 8.0);
        }
        if (deadline && !burst_upload && !has_ready_jump_hole && budget_ms > 0) {
            const double left = std::chrono::duration<double, std::milli>(*deadline - begin).count();
            // Avoid starving a cold view on systems where present/acquire uses
            // much of a refresh interval. Zero has the special meaning unlimited.
            // On a zoom group switch, allow 4.0 ms so visible chunks finish quickly without a
            // lingering center-to-edge dissolve ring across multiple frames.
            budget_ms = std::min(budget_ms, same_group ? std::max(1.25, left) : 4.0);
        }
        for (const auto& key : ordered_keys) {
            const auto it = chunks.find(key);
            const render::Chunk* c = frames.chunk(key);
            // A chunk on the GPU stays unless the CPU rebuilt it (another
            // serial: its river flow arrived, rivers.md 15.6).
            if (it != chunks.end() && it->second.real &&
                (c == nullptr || it->second.serial == c->serial)) {
                continue;
            }
            waiting = true;
            // Count and time budget: the first chunk always goes, so a
            // slow device still makes progress; burst_upload uploads the whole rotated view at once.
            const bool burst_room =
                burst_upload && !test_hold_uploads &&
                (uploads == 0 || burst_budget_ms <= 0.0 || ms_since(begin) < burst_budget_ms);
            const bool room = burst_room ||
                              (!partial_spent && !test_hold_uploads &&
                               uploads < limits.uploads_per_frame &&
                               (uploads == 0 || budget_ms <= 0.0 || ms_since(begin) < budget_ms));
            if (c != nullptr && room) {
                const auto u0 = Clock::now();
                // With a time budget the chunk is uploaded a plane at a time, over as many
                // frames as that takes; it shows its placeholder or stand-in meanwhile.
                const bool unlimited_headless =
                    limits.upload_budget_ms <= 0.0 &&
                    limits.uploads_per_frame == std::numeric_limits<std::size_t>::max();
                const bool gpu_chunk_room =
                    burst_upload || unlimited_headless || limits.gpu_chunks_per_frame == 0 ||
                    cb.built == 0 || cb.built < limits.gpu_chunks_per_frame;
                std::optional<Chunk> got;
                if (gpu_derived) {
                    // Reduce the four GPU children into this derived chunk; nullopt
                    // (children not yet resident or gpu_chunks_per_frame cap reached) keeps stand-in
                    // without head-of-line blocking other ready visible chunks in this frame.
                    if (gpu_chunk_room) {
                        got = build_derived_gpu(key, *c, frames);
                    }
                    if (!got) {
                        if (it == chunks.end()) {
                            placeholder(key);
                        }
                        stats.sync_real_ms += ms_since(u0);
                        continue;
                    }
                } else if (c->draws && c->draws->object_count() > 0) {
                    // GpuList: make the draw list's frames resident, then build the
                    // objects and base planes with the compute pass (whole chunk).
                    const CbReady ready = gpu_chunk_room ? cb_prepare(*c) : CbReady::Wait;
                    if (ready == CbReady::Ready) {
                        got = upload_chunk(key, c);
                        ++cb.built;
                    } else if (ready == CbReady::Fallback) {
                        // The frames overflow the atlas budget: build this chunk
                        // on the CPU (item 2), not a placeholder that never fills.
                        ++cb.fallbacks;
                        got = cb_cpu_fallback(key, *c);
                    } else {
                        if (gpu_chunk_room) {
                            atlas_budget_spent = true;
                        }
                        if (it == chunks.end()) {
                            placeholder(key);
                        }
                        stats.sync_real_ms += ms_since(u0);
                        continue;
                    }
                } else if (!burst_upload && limits.upload_budget_ms > 0.0 &&
                           !(it != chunks.end() && !it->second.real && it->second.jump_hole)) {
                    got = advance_upload(key, frames.chunk_shared(key), begin, budget_ms);
                } else {
                    got = upload_chunk(key, c);
                }
                if (!got) {
                    partial_spent = true;
                    if (it == chunks.end()) {
                        placeholder(key);
                    }
                    stats.sync_real_ms += ms_since(u0);
                    continue;
                }
                ++uploads;
                Chunk fresh = std::move(*got);
                // A chunk dissolves in only over what an earlier frame showed in its
                // place: its placeholder (a stand-in or the open sea). A chunk that
                // reaches the GPU in the frame it comes into view (the edge of a
                // plain pan) and a rebuild of a real chunk (its river flow) swap at
                // once. After a jump show ready terrain immediately wherever only the
                // placeholder sea was drawn. Actual stand-in coverage clears jump_hole.
                if (!burst_upload && !suppress_next_fade && limits.chunk_fade_ms > 0 &&
                    it != chunks.end() && !it->second.real && !it->second.jump_hole) {
                    fading[key] = fade_now;
                    it->second = std::move(fresh);
                } else if (it != chunks.end()) {
                    replace_chunk(it->second, std::move(fresh));
                } else {
                    chunks.emplace(key, std::move(fresh));
                }
                stats.sync_real_ms += ms_since(u0);
            } else if (it == chunks.end()) {
                placeholder(key);
            }
        }
        // A visible CPU chunk that is not on the GPU as itself after this frame's uploads.
        suppress_next_fade = false;
        uploads_pending = false;
        for (const auto& key : keys) {
            const render::Chunk* c = frames.chunk(key);
            const auto it = chunks.find(key);
            if (c != nullptr &&
                (it == chunks.end() || !it->second.real || it->second.serial != c->serial)) {
                uploads_pending = true;
                break;
            }
        }
        // Upload built chunks ahead, a few per frame: first the margin of the group
        // shown (what a pan brings into view next: on the GPU before it is visible,
        // so it appears at once, no placeholder, no dissolve), then the neighbouring
        // zoom groups' views (after a zoom step they are real chunks and the
        // stand-ins have sources even for the part of the view that was off screen
        // before it), then the zoom-out ring's own chunks (ZOOM-SMOOTH-1d: routed
        // into this upload-ahead for the first time, lowest priority of the three -
        // matching plan_margin's own rank order, so pan is never starved by it).
        // Bounded by the selection above.
        //
        // ZOOM-SMOOTH-1d: no longer gated to run only when nothing visible waits and
        // nothing was uploaded this frame (the 2026-11-14 review's B2) - that left
        // prefetch, and so the ring, with zero time in every frame any visible-chunk
        // work happened, which is most frames of a continuous zoom. While a visible
        // chunk is waiting or one was already uploaded, a separate, smaller time
        // share runs instead (GpuLimits::prefetch_budget_ms), in addition to
        // upload_budget_ms, never out of it - a visible chunk's own budget is not
        // reduced to make room for this.
        const bool prefetch_unbounded = !waiting && uploads == 0;
        const bool visible_budget_spent =
            partial_spent || atlas_budget_spent ||
            (budget_ms > 0.0 && ms_since(begin) >= budget_ms) ||
            (deadline && !burst_upload && budget_ms > 0 && Clock::now() >= *deadline) ||
            (limits.gpu_chunks_per_frame > 0 && cb.built >= limits.gpu_chunks_per_frame);
        if (limits.prefetch_chunks > 0 && !test_hold_uploads && !visible_budget_spent &&
            (prefetch_unbounded || limits.prefetch_budget_ms > 0.0)) {
            // Hard-bound speculative prefetch inside upload_budget_ms + prefetch_budget_ms so
            // prefetch never adds work on top of an already-busy upload frame (F2).
            const double raw_deadline = prefetch_unbounded && limits.upload_budget_ms > 0.0
                                            ? limits.upload_budget_ms
                                            : ms_since(begin) + limits.prefetch_budget_ms;
            double prefetch_deadline_ms =
                limits.upload_budget_ms > 0.0
                    ? std::min(raw_deadline, limits.upload_budget_ms + limits.prefetch_budget_ms)
                    : raw_deadline;
            if (deadline && !burst_upload && budget_ms > 0) {
                prefetch_deadline_ms = std::min(
                    prefetch_deadline_ms, std::chrono::duration<double, std::milli>(*deadline - begin).count());
            }
            const bool prefetch_timed =
                limits.upload_budget_ms > 0.0 || limits.prefetch_budget_ms > 0.0;
            bool spent = false;
            for (const auto& key : prefetch) {
                if (spent || stats.chunks_prefetched >= prefetch_rate ||
                    (limits.gpu_chunks_per_frame > 0 && cb.built >= limits.gpu_chunks_per_frame) ||
                    (prefetch_timed && ms_since(begin) >= prefetch_deadline_ms)) {
                    break;
                }
                const render::Chunk* c = frames.chunk(key);
                if (c == nullptr) {
                    continue;
                }
                const auto it = chunks.find(key);
                if (it != chunks.end() && it->second.real && it->second.serial == c->serial) {
                    continue;
                }
                const auto u0 = Clock::now();
                const std::size_t kg = std::get<0>(key);
                const bool key_gpu_derived =
                    levels != nullptr && kg >= levels->built_count() && kg < levels->size() &&
                    render::gpu_objects(frames.chunk_builder);
                std::optional<Chunk> got;
                if (key_gpu_derived) {
                    got = build_derived_gpu(key, *c, frames);
                    if (!got) {
                        stats.sync_real_ms += ms_since(u0);
                        break;
                    }
                } else if (c->draws && c->draws->object_count() > 0) {
                    const CbReady ready = cb_prepare(*c);
                    if (ready == CbReady::Fallback) {
                        // Overflow: build on the CPU (item 2), then end prefetch.
                        ++cb.fallbacks;
                        got = cb_cpu_fallback(key, *c);
                        spent = true;
                    } else if (ready != CbReady::Ready) {
                        stats.sync_real_ms += ms_since(u0);
                        break;
                    } else {
                        got = upload_chunk(key, c);
                        ++cb.built;
                    }
                } else if (limits.upload_budget_ms > 0.0) {
                    got = advance_upload(key, frames.chunk_shared(key), begin, budget_ms);
                } else {
                    got = upload_chunk(key, c);
                }
                if (!got) {
                    // More frames are needed; the budget is spent for this one.
                    stats.sync_real_ms += ms_since(u0);
                    break;
                }
                Chunk fresh = std::move(*got);
                if (it != chunks.end()) {
                    replace_chunk(it->second, std::move(fresh));
                } else {
                    chunks.emplace(key, std::move(fresh));
                }
                ++stats.chunks_prefetched;
                stats.sync_real_ms += ms_since(u0);
            }
        }
        burst_upload = false;
        burst_budget_ms = 0.0;
        return uploads;
    }

    Atlas new_atlas(std::uint32_t layers, std::optional<Atlas> old) {
        Atlas a;
        layers = array_layers(layers);
        a.texture = make_texture(dev(), "atlas", WGPUTextureFormat_RGBA8Unorm, limits.atlas_size,
                                 limits.atlas_size, layers,
                                 WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst |
                                     WGPUTextureUsage_CopySrc);
        a.z_texture = make_texture(dev(), "atlas z", WGPUTextureFormat_R8Uint, limits.atlas_size,
                                   limits.atlas_size, layers,
                                   WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst |
                                       WGPUTextureUsage_CopySrc);
        if (old) {
            WGPUCommandEncoderDescriptor ed = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
            CommandEncoder enc(wgpuDeviceCreateCommandEncoder(dev(), &ed));
            WGPUTexelCopyTextureInfo src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
            src.texture = old->texture.get();
            WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
            dst.texture = a.texture.get();
            const WGPUExtent3D ext = {limits.atlas_size, limits.atlas_size, old->layers};
            wgpuCommandEncoderCopyTextureToTexture(enc.get(), &src, &dst, &ext);
            if (old->z_texture) {
                src.texture = old->z_texture.get();
                dst.texture = a.z_texture.get();
                wgpuCommandEncoderCopyTextureToTexture(enc.get(), &src, &dst, &ext);
            }
            submit(enc.get(), "atlas copy", false, nullptr, /*check_scope=*/false);
            unit_atlas_copied_bytes_total += std::uint64_t{old->layers} * hot_layer_bytes();
            a.place = std::move(old->place);
            a.bad_sprites = std::move(old->bad_sprites);
            a.unit_place = std::move(old->unit_place);
            a.layer_state = std::move(old->layer_state);
            a.generation = old->generation + 1;
        }
        a.layers = layers;
        a.layer_state.resize(layers);
        unit_atlas_peak_layers = std::max(unit_atlas_peak_layers, layers);
        a.view = make_view(a.texture.get(), true);
        a.z_view = make_view(a.z_texture.get(), true);
        const std::array entries = {view_entry(0, a.view.get()), view_entry(1, a.z_view.get())};
        WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        desc.label = sv("atlas");
        desc.layout = atlas_layout.get();
        desc.entryCount = entries.size();
        desc.entries = entries.data();
        a.bind = BindGroup(wgpuDeviceCreateBindGroup(dev(), &desc));
        return a;
    }

    static std::optional<std::array<std::uint32_t, 2>>
    hot_shelf_fit(AtlasLayer& layer, std::uint32_t size, std::uint32_t w, std::uint32_t h) {
        std::uint32_t x = layer.x, y = layer.y, shelf = layer.shelf;
        if (x + w > size) {
            y += shelf;
            x = 0;
            shelf = 0;
        }
        if (y + h > size) {
            return std::nullopt;
        }
        layer.x = x + w;
        layer.y = y;
        layer.shelf = std::max(shelf, h);
        layer.packed_pixels += std::uint64_t{w} * h;
        return std::array<std::uint32_t, 2>{x, y};
    }

    void touch_hot_layer(std::uint32_t index, std::uint32_t w, std::uint32_t h) {
        AtlasLayer& l = atlas->layer_state[index];
        if (l.last_used != hot_frame_seq) {
            l.last_used = hot_frame_seq;
            l.frame_pixels = 0;
        }
        l.frame_pixels += std::uint64_t{w} * h;
    }

    void evict_hot_layer(std::uint32_t index) {
        AtlasLayer& l = atlas->layer_state[index];
        for (const SpriteKey& k : l.sprite_keys) {
            atlas->place.erase(k);
        }
        for (const FrameKey& k : l.unit_keys) {
            atlas->unit_place.erase(k);
        }
        l.sprite_keys.clear();
        l.unit_keys.clear();
        l.x = l.y = l.shelf = 0;
        l.last_used = 0;
        l.frame_pixels = 0;
        l.packed_pixels = 0;
        l.has_optional_art = false;
        ++atlas->generation;
        ++unit_atlas_evictions;
        ++unit_atlas_evictions_total;
    }

    /// Proactive start-of-frame defragmentation (before any quad is emitted for `hot_frame_seq`):
    /// prevents layer-pinning deadlock when common sprites span all `cap` full layers while most
    /// texels are stale from earlier cities/zoom levels.
    void defragment_hot_atlas_if_needed() {
        const std::uint32_t cap = hot_atlas_max_layers();
        if (!atlas || cap == 0 || atlas->layers < cap) {
            return;
        }
        const std::uint32_t usable = std::min(atlas->layers, cap);
        const std::uint32_t full_y = (limits.atlas_size * 3u) / 4u;
        bool all_pinned_and_full = (usable >= 2u);
        for (std::uint32_t i = 0; i < usable; ++i) {
            const AtlasLayer& l = atlas->layer_state[i];
            if (l.last_used + 1u != hot_frame_seq || (l.y + l.shelf) < full_y) {
                all_pinned_and_full = false;
                break;
            }
        }
        if (!atlas->saturated_last_frame && !all_pinned_and_full) {
            return;
        }
        // Optional misses alone must not flush an otherwise stable body-only page each
        // frame. If body demand changes, the reservation pass can still reclaim stale art.
        if (!all_pinned_and_full && body_gaps.empty() &&
            std::none_of(atlas->layer_state.begin(), atlas->layer_state.end(),
                         [](const AtlasLayer& page) { return page.has_optional_art; })) {
            atlas->saturated_last_frame = false;
            return;
        }
        const std::uint32_t evict_count =
            (atlas->saturated_last_frame && usable >= 4u) ? 2u : 1u;
        for (std::uint32_t k = 0; k < evict_count; ++k) {
            std::optional<std::uint32_t> victim;
            for (std::uint32_t i = 0; i < usable; ++i) {
                const AtlasLayer& l = atlas->layer_state[i];
                if (l.y == 0 && l.x == 0 && l.shelf == 0) {
                    continue; // already empty
                }
                if (!victim) {
                    victim = i;
                    continue;
                }
                const AtlasLayer& cur = atlas->layer_state[*victim];
                const bool l_active = (l.last_used + 1u == hot_frame_seq);
                const bool c_active = (cur.last_used + 1u == hot_frame_seq);
                if (!l_active && c_active) {
                    victim = i;
                } else if (l_active == c_active) {
                    if (l_active ? (l.frame_pixels < cur.frame_pixels)
                                 : (l.last_used < cur.last_used)) {
                        victim = i;
                    }
                }
            }
            if (!victim) {
                break;
            }
            evict_hot_layer(*victim);
        }
        atlas->saturated_last_frame = false;
        atlas_full_reported = false;
    }

    /// Room for w × h texels: per-layer shelf packing, growing up to `hot_atlas_max_layers()`,
    /// then evicting the least recently used layer not pinned by the current frame (WebGPU orders
    /// queue writes in frame N+1 after frame N's submit). Returns nullopt only if every layer is
    /// pinned in the current frame; callers do not cache transient nullopt.
    std::optional<std::array<std::uint32_t, 3>> atlas_alloc(std::uint32_t w, std::uint32_t h) {
        const std::uint32_t cap = hot_atlas_max_layers();
        if (cap == 0) {
            return std::nullopt;
        }
        if (!atlas) {
            // Option E: pre-reserve up to 4 hot layers (64 MiB at 2048^2) on real game atlases so
            // mid-jump live-unit arrivals do not stall on synchronous 32-64 MiB array copies.
            const std::uint32_t init_layers = (limits.atlas_size >= 1024u && cap >= 4u) ? 4u : 1u;
            atlas = new_atlas(init_layers, std::nullopt);
        }
        const std::uint32_t size = limits.atlas_size;
        const std::uint32_t usable = std::min(atlas->layers, cap);
        for (std::uint32_t i = 0; i < usable; ++i) {
            if (const auto xy = hot_shelf_fit(atlas->layer_state[i], size, w, h)) {
                touch_hot_layer(i, w, h);
                return std::array<std::uint32_t, 3>{i, (*xy)[0], (*xy)[1]};
            }
        }
        if (atlas->layers < cap) {
            const std::uint32_t new_idx = atlas->layers;
            std::uint32_t next = new_idx + 1;
            // On discrete GPUs a tour can fill all eight pages. Copying 4, 5, 6, 7 pages
            // in sequence moved 352 MiB at 2048². Grow geometrically through page eight
            // only when the extra room also fits beside the committed static atlas.
            if (adapter_type == WGPUAdapterType_DiscreteGPU && new_idx < 8u) {
                const auto total = atlas_budget_bytes_before_sprite(
                    limits.atlas_budget_mb, adapter_type, max_layers, cb_layer_bytes());
                const auto committed = std::uint64_t{cb.atlas_layers} * cb_layer_bytes();
                const auto target = std::min({cap, 2u * new_idx, 8u});
                if (committed + target * hot_layer_bytes() <= total) {
                    next = target;
                }
            }
            std::optional<Atlas> old = std::move(atlas);
            atlas.reset();
            atlas = new_atlas(next, std::move(old));
            ++unit_atlas_grows;
            ++unit_atlas_grows_total;
            if (const auto xy = hot_shelf_fit(atlas->layer_state[new_idx], size, w, h)) {
                touch_hot_layer(new_idx, w, h);
                return std::array<std::uint32_t, 3>{new_idx, (*xy)[0], (*xy)[1]};
            }
        }
        // Bounded working set: evict the least recently used layer not pinned in this frame.
        std::optional<std::uint32_t> victim;
        for (std::uint32_t i = 0; i < usable; ++i) {
            const auto lu = atlas->layer_state[i].last_used;
            if (lu < hot_frame_seq && (!victim || lu < atlas->layer_state[*victim].last_used)) {
                victim = i;
            }
        }
        if (victim) {
            evict_hot_layer(*victim);
            if (const auto xy = hot_shelf_fit(atlas->layer_state[*victim], size, w, h)) {
                touch_hot_layer(*victim, w, h);
                return std::array<std::uint32_t, 3>{*victim, (*xy)[0], (*xy)[1]};
            }
        }
        atlas->saturated_last_frame = true;
        if (!atlas_full_reported) {
            std::fprintf(stderr, "sprite atlas saturated (%u/%u pinned layers of %u²)\n",
                         atlas->layers, cap, size);
            atlas_full_reported = true;
        }
        return std::nullopt;
    }

    /// Packs `img` into the atlas, in room of the given size if that is larger; nullopt if it is
    /// empty, larger than a layer, or the atlas is full.
    std::optional<Place> pack_image(const Rgba& img, std::uint32_t room_w = 0,
                                    std::uint32_t room_h = 0) {
        const std::uint32_t w = img.width, h = img.height;
        if (w == 0 || h == 0 || w > limits.atlas_size || h > limits.atlas_size) {
            return std::nullopt;
        }
        const auto at = atlas_alloc(std::max(w, room_w), std::max(h, room_h));
        if (!at) {
            return std::nullopt;
        }
        const auto [layer, x, y] = *at;
        write_layer(queue(), atlas->texture.get(), layer, x, y, w, h, 4, img.pixels.data(),
                    img.pixels.size());
        if (!img.z.empty() && img.z.size() == std::size_t{w} * h && atlas->z_texture) {
            write_layer(queue(), atlas->z_texture.get(), layer, x, y, w, h, 1, img.z.data(),
                        img.z.size());
        }
        return Place{layer, x, y, w, h};
    }

    /// The atlas position of a sprite frame, packing it on first use.
    std::optional<Place> atlas_place(const Scene& scene, const SpriteDraw& d) {
        if (atlas) {
            if (const auto it = atlas->place.find(d.key); it != atlas->place.end()) {
                touch_hot_layer(it->second[0], it->second[3], it->second[4]);
                return it->second;
            }
            if (atlas->bad_sprites.contains(d.key)) {
                return std::nullopt;
            }
        }
        std::optional<Place> place;
        const auto t0 = Clock::now();
        const auto img = scene.sprites.get(scene.anlagen, d.key, *d.frame);
        const auto t1 = Clock::now();
        decode_ms += std::chrono::duration<double, std::milli>(t1 - t0).count();
        bool invalid_img = !img || img->width == 0 || img->height == 0 ||
                           img->width > limits.atlas_size || img->height > limits.atlas_size;
        if (!invalid_img) {
            // Pre-clip Z-buffered animated secondary overlays (e.g. BADEHAUS 1377 pool, Windmill
            // 1017/1019, Saltworks 1216/1217) against their own static base gfx[0] Z-buffer when
            // both share the same footprint anchor (ofs == 0,0,0), so roofs/gables/colonnades
            // cleanly occlude recessed animated layers even when rendered in the dynamic anim pass.
            const auto [id, variant, shadow, grp, idx] = d.key;
            const std::size_t si = (variant & 0xFFU) / 2U;
            const assets::Rgba* to_pack = img.get();
            assets::Rgba clipped;
            if (!shadow && si > 0U && !img->z.empty() && d.frame != nullptr) {
                if (const auto* entry = scene.anlagen.entry(id);
                    entry != nullptr && si < entry->gfx.size() && !entry->gfx[0].frame_sets.empty() &&
                    !sprite_set_animated(entry->gfx[0]) && sprite_set_animated(entry->gfx[si])) {
                    const auto& pref = entry->gfx[si].prefix;
                    const bool zero_ofs =
                        pref.size() < 16 ||
                        (std::bit_cast<float>(formats::u32_le(pref, 4)) == 0.0F &&
                         std::bit_cast<float>(formats::u32_le(pref, 8)) == 0.0F &&
                         std::bit_cast<float>(formats::u32_le(pref, 12)) == 0.0F);
                    if (zero_ofs) {
                        const auto [anim_n, anim_ms] = animation(entry->gfx[si]);
                        (void)anim_ms;
                        const std::size_t rot = (anim_n > 0U) ? (idx / anim_n) : 0U;
                        const formats::figuren::FrameSet* fs0 = nullptr;
                        for (const auto& fs : entry->gfx[0].frame_sets) {
                            if (fs.group == grp) {
                                fs0 = &fs;
                                break;
                            }
                        }
                        if (fs0 != nullptr && !fs0->frames.empty()) {
                            const std::size_t k0 = rot % fs0->frames.size();
                            const auto& f0 = fs0->frames[k0];
                            const std::size_t col_bits = variant & ~std::size_t{0xFFU};
                            const auto base_img = scene.sprites.get(
                                scene.anlagen, {id, col_bits, false, grp, k0}, f0);
                            if (base_img && !base_img->z.empty() &&
                                base_img->z.size() ==
                                    std::size_t{base_img->width} * base_img->height &&
                                img->z.size() == std::size_t{img->width} * img->height) {
                                clipped = *img;
                                const int w1 = static_cast<int>(clipped.width);
                                const int h1 = static_cast<int>(clipped.height);
                                const int w0 = static_cast<int>(base_img->width);
                                const int h0 = static_cast<int>(base_img->height);
                                const int dx_a = f0.anchor_x - d.frame->anchor_x;
                                const int dy_a = f0.anchor_y - d.frame->anchor_y;
                                for (int y1 = 0; y1 < h1; ++y1) {
                                    const int y0 = y1 + dy_a;
                                    if (y0 < 0 || y0 >= h0) {
                                        continue;
                                    }
                                    for (int x1 = 0; x1 < w1; ++x1) {
                                        const std::size_t i1 =
                                            static_cast<std::size_t>(y1) * clipped.width +
                                            static_cast<std::size_t>(x1);
                                        if (clipped.pixels[i1 * 4U + 3U] == 0U) {
                                            continue;
                                        }
                                        const int x0 = x1 + dx_a;
                                        if (x0 < 0 || x0 >= w0) {
                                            continue;
                                        }
                                        const std::size_t i0 =
                                            static_cast<std::size_t>(y0) * base_img->width +
                                            static_cast<std::size_t>(x0);
                                        if (base_img->pixels[i0 * 4U + 3U] >= 128U &&
                                            static_cast<std::int8_t>(base_img->z[i0]) <
                                                static_cast<std::int8_t>(clipped.z[i1])) {
                                            clipped.pixels[i1 * 4U + 3U] = 0U;
                                        }
                                    }
                                }
                                to_pack = &clipped;
                            }
                        }
                    }
                }
            }
            place = pack_image(*to_pack);
            atlas_ms += ms_since(t1);
        }
        ++sprites_new;
        if (place && atlas) {
            atlas->place.insert_or_assign(d.key, *place);
            atlas->layer_state[(*place)[0]].sprite_keys.push_back(d.key);
            atlas->layer_state[(*place)[0]].has_optional_art = true;
        } else if (invalid_img && atlas) {
            atlas->bad_sprites.insert(d.key);
        } else if (!invalid_img) {
            // Transient capacity saturation: do not negative-cache so next frame retries cleanly.
            ++unit_atlas_failed;
            ++unit_atlas_failed_total;
            ++scenery_omitted;
        }
        return place;
    }

    /// The atlas position of a unit frame image, packing it on first use.
    /// Keyed by semantic FrameKey (UnitFrameId when known) so transient/freed Rgba
    /// heap addresses can never alias onto newly loaded ship/unit sprites.
    static FrameKey unit_key(const UnitFrame& f, std::size_t group, bool shadow) {
        return f.id.known ? FrameKey::unit(f.id, group, shadow)
                          : FrameKey::unit_image(f.image.get(), group, shadow);
    }

    std::optional<Place> unit_place(const UnitFrame& f, std::size_t group, bool shadow,
                                    bool decorative) {
        const auto key = unit_key(f, group, shadow);
        if (atlas) {
            if (const auto it = atlas->unit_place.find(key); it != atlas->unit_place.end()) {
                UnitPlace& old = it->second;
                auto& [layer, x, y, w, h] = old.at;
                const std::uint32_t new_w = f.image->width, new_h = f.image->height;
                if (old.revision == f.revision || (new_w <= old.room_w && new_h <= old.room_h)) {
                    if (old.revision != f.revision) {
                        std::tie(w, h, old.revision) = std::tuple(new_w, new_h, f.revision);
                        write_layer(queue(), atlas->texture.get(), layer, x, y, w, h, 4,
                                    f.image->pixels.data(), f.image->pixels.size());
                        ++unit_atlas_uploads;
                        unit_atlas_bytes += std::uint64_t{w} * h * 4u;
                    }
                    touch_hot_layer(layer, w, h);
                    return old.at;
                }
            }
        }
        const auto t0 = Clock::now();
        // In steps, so that an image that grows bit by bit does not move each time.
        const auto room = [&](std::uint32_t size) {
            return f.revision != 0 ? std::min((size + 63u) / 64u * 64u, limits.atlas_size) : size;
        };
        const std::uint32_t room_w = room(f.image->width), room_h = room(f.image->height);
        std::optional<Place> place = pack_image(*f.image, room_w, room_h);
        atlas_ms += ms_since(t0);
        if (place && atlas) {
            ++unit_atlas_uploads;
            unit_atlas_bytes += std::uint64_t{(*place)[3]} * (*place)[4] * 4u;
            atlas->unit_place.insert_or_assign(key, UnitPlace{*place, room_w, room_h, f.revision});
            auto& layer = atlas->layer_state[(*place)[0]];
            layer.unit_keys.push_back(key);
            layer.has_optional_art |= shadow || decorative;
        } else if (f.image && f.image->width > 0 && f.image->height > 0 &&
                   f.image->width <= limits.atlas_size && f.image->height <= limits.atlas_size) {
            // Transient capacity saturation: never cache nullopt for a valid interactive unit.
            ++unit_atlas_failed;
            ++unit_atlas_failed_total;
        }
        return place;
    }

    static bool is_decoration(const UnitSprite& u, const UnitFrame& f) {
        return u.decorative || (f.id.known && f.id.figure >= 0xFFFCu);
    }

    /// Reserve all visible bodies before ANY shadows, particles, icons or scenery. This is
    /// strictly a residency pass. The draw batch retains its stable depth and shadow order.
    void preplace_live_units(const Scene& scene, std::span<const UnitSprite> live, bool scene_units,
                             Rect view, std::size_t group) {
        const bool derived =
            levels != nullptr && group >= levels->built_count() && group < levels->size();
        const std::size_t base = derived ? levels->ancestor(group) : group;
        const unsigned shift = derived ? (*levels)[group].shift : 0U;
        if (base >= kGroups || (derived && shift > kMaxShipShift)) {
            return;
        }
        bool saturated = false;
        auto visit_frame = [&](const UnitFrame& f, std::pair<int, int> at) {
            if (!f.image || f.image->width == 0 || f.image->height == 0) {
                return;
            }
            const int left = at.first - f.frame.anchor_x, top = at.second - f.frame.anchor_y;
            const int img_w = static_cast<int>(f.image->width);
            const int img_h = static_cast<int>(f.image->height);
            if (derived) {
                const int r = 1 << shift;
                const int x0 = div_euclid(left, r), y0 = div_euclid(top, r);
                const int x1 = -div_euclid(-(left + img_w), r);
                const int y1 = -div_euclid(-(top + img_h), r);
                if (!Rect{x0, y0, x1 - x0, y1 - y0}.intersect(view)) {
                    return;
                }
            } else if (!Rect{left, top, img_w, img_h}.intersect(view)) {
                return;
            }
            if (!unit_place(f, base, false, false) && f.image->width <= limits.atlas_size &&
                f.image->height <= limits.atlas_size) {
                saturated = true;
            }
        };
        auto visit_unit = [&](const UnitSprite& u) {
            if (base >= u.frames.size() || !u.frames[base] || is_decoration(u, *u.frames[base])) {
                return;
            }
            visit_frame(*u.frames[base], u.anchor(base, scene.lift));
        };
        auto reserve_bodies = [&] {
            for (const auto& u : live) {
                visit_unit(u);
            }
            if (scene_units) {
                for (const auto& u : scene.units) {
                    if (!u.z) {
                        visit_unit(u);
                    }
                }
            }
        };
        reserve_bodies();
        if (!saturated || !atlas) {
            return;
        }
        // A retained body can pin a page otherwise full of old shadows. No instances have
        // been written yet, so those mixed pages can be reclaimed and bodies reserved again.
        // Retry at most once. Low touched area also proves a page contains stale body
        // frames. Duplicate references can overcount touched area, never undercount it.
        bool reclaimed = false;
        for (std::uint32_t i = 0; i < atlas->layers; ++i) {
            const auto& page = atlas->layer_state[i];
            if (page.has_optional_art || page.frame_pixels < page.packed_pixels) {
                evict_hot_layer(i);
                reclaimed = true;
            }
        }
        if (reclaimed) {
            atlas->saturated_last_frame = false;
            saturated = false;
            reserve_bodies();
        }
    }

    void record_body(GpuStats& stats, const UnitSprite& u, const UnitFrame& frame,
                     std::size_t group, bool emitted) {
        ++stats.unit_bodies_visible;
        if (emitted && body_gaps.empty()) {
            return;
        }
        const BodyKey key{u.figure_id,
                          u.figure_id ? FrameKey{} : unit_key(frame, group, false)};
        if (emitted) {
            const auto it = body_gaps.find(key);
            if (it == body_gaps.end()) {
                return;
            }
            ++stats.unit_body_keys_recovered;
            if (it->second.missed == 1) {
                ++stats.unit_body_keys_recovered_next;
            }
            stats.unit_body_max_gap_frames =
                std::max(stats.unit_body_max_gap_frames, it->second.missed);
            body_gaps.erase(it);
            return;
        }
        ++stats.unit_bodies_omitted;
        BodyGap& gap = body_gaps[key];
        if (gap.last_frame == hot_frame_seq) {
            return; // Several anonymous units can share one missing art key.
        }
        if (gap.missed != 0) {
            ++stats.unit_body_keys_repeated;
        }
        gap.last_frame = hot_frame_seq;
        ++gap.missed;
        stats.unit_body_max_gap_frames = std::max(stats.unit_body_max_gap_frames, gap.missed);
    }

    void expire_body_gaps(GpuStats& stats) {
        // A view change, disappearance or animation-key change without an ID is not a recovery.
        for (auto it = body_gaps.begin(); it != body_gaps.end();) {
            if (it->second.last_frame != hot_frame_seq) {
                ++stats.unit_body_keys_expired;
                it = body_gaps.erase(it);
            } else {
                ++it;
            }
        }
    }

    /// Appends instances for the ships in `view` (shadow, then frame; in
    /// Scene::draw_units order) and returns their number. Bit 17 marks a
    /// ship's frame, bits 18-31 hold its anchor row (the enhanced waterline,
    /// ship_in_water in gpu.wgsl).
    std::uint32_t pack_ships(const Scene& scene, std::span<const UnitSprite> live, bool scene_units,
                             Rect view, std::size_t group, Bytes& bytes, GpuStats& stats,
                             std::span<const SpriteDraw> anim_objs = {},
                             std::uint32_t* out_anim_count = nullptr) {
        std::vector<const UnitSprite*> order;
        // Units have frames at the built levels only. At a derived level a ship is the
        // frame of its built ancestor reduced by 2^shift (a box mean over the R x R
        // source pixels of each output pixel, in the sprite shader: the picture a
        // chunk reduction would make of it), at most kMaxShipShift halvings: beyond
        // that a ship is under a pixel.
        const bool derived =
            levels != nullptr && group >= levels->built_count() && group < levels->size();
        const std::size_t base = derived ? levels->ancestor(group) : group;
        const unsigned shift = derived ? (*levels)[group].shift : 0U;
        if (derived && shift > kMaxShipShift) {
            if (!anim_objs.empty() && out_anim_count != nullptr) {
                *out_anim_count = pack_animated_sprites(scene, anim_objs, bytes);
            }
            return 0;
        }
        if (scene_units) {
            for (const auto& u : scene.units) {
                if (!u.z && base < kGroups) {
                    order.push_back(&u);
                }
            }
        }
        for (const auto& u : live) {
            if (base < kGroups) {
                order.push_back(&u);
            }
        }
        const auto sort_key = [](const UnitSprite* u) {
            return u->on_building || u->lies_on ? -1.0e9F : u->x + u->y;
        };
        std::stable_sort(order.begin(), order.end(), [&](const UnitSprite* a, const UnitSprite* b) {
            return total_less(sort_key(a), sort_key(b));
        });
        std::uint32_t n = 0;
        auto add = [&](const UnitSprite& u, const UnitFrame& f, std::pair<int, int> at,
                       std::uint32_t flags, std::uint32_t fig_h64 = 0U) {
            if (!f.image || f.image->width == 0 || f.image->height == 0) {
                return;
            }
            const int left = at.first - f.frame.anchor_x, top = at.second - f.frame.anchor_y;
            const int img_w = static_cast<int>(f.image->width);
            const int img_h = static_cast<int>(f.image->height);
            auto place_visible = [&] {
                const bool shadow = (flags & 1U) != 0;
                const bool decorative = is_decoration(u, f);
                const auto p = unit_place(f, base, shadow, decorative);
                if (!shadow && !decorative) {
                    record_body(stats, u, f, base, p.has_value());
                } else if (!p) {
                    if (shadow) {
                        ++stats.unit_shadows_omitted;
                    } else {
                        ++stats.unit_decorations_omitted;
                    }
                }
                return p;
            };
            // The layer word also holds what is missing to full opacity (bits 16-23) and whether
            // the frame is drawn smaller than it is (bit 24).
            const std::uint32_t look = static_cast<std::uint32_t>(std::lround(
                                           255.0F * (1.0F - std::clamp(u.opacity, 0.0F, 1.0F))))
                                           << 16 |
                                       (u.scale != 1.0F ? 1U << 24 : 0U);
            const std::uint32_t height_bits = (flags & 64U) != 0U ? (fig_h64 & 0x3FFFU) << 16 : 0U;
            // Frustum-cull BEFORE unit_place so off-screen units across 5 settlements never
            // consume Hot GPU atlas pages or upload bandwidth.
            if (u.scale != 1.0F) {
                const int r = derived ? 1 << shift : 1;
                const auto drawn = [&](int px) {
                    return std::max(1,
                                    static_cast<int>(std::lround(static_cast<float>(px) * u.scale /
                                                                 static_cast<float>(r))));
                };
                const int x0 = div_euclid(left, r), y0 = div_euclid(top, r);
                const int dw = drawn(img_w), dh = drawn(img_h);
                if (!Rect{x0, y0, dw, dh}.intersect(view)) {
                    return;
                }
                const auto p = place_visible();
                if (!p) {
                    return;
                }
                const auto [layer, ax, ay, w, h] = *p;
                bytes.i32(x0);
                bytes.i32(y0);
                for (const std::uint32_t v : {static_cast<std::uint32_t>(dw) | w << 16,
                                              static_cast<std::uint32_t>(dh) | h << 16,
                                              ax | height_bits, ay, layer | look, flags}) {
                    bytes.u32(v);
                }
                ++n;
                return;
            }
            if (derived) {
                const int r = 1 << shift;
                const int x0 = div_euclid(left, r), y0 = div_euclid(top, r);
                const int x1 = -div_euclid(-(left + img_w), r);
                const int y1 = -div_euclid(-(top + img_h), r);
                const int dw = x1 - x0, dh = y1 - y0;
                if (!Rect{x0, y0, dw, dh}.intersect(view)) {
                    return;
                }
                const auto p = place_visible();
                if (!p) {
                    return;
                }
                const auto [layer, ax, ay, w, h] = *p;
                bytes.i32(x0);
                bytes.i32(y0);
                bytes.u32(static_cast<std::uint32_t>(dw) | w << 16);
                bytes.u32(static_cast<std::uint32_t>(dh) | h << 16);
                bytes.u32(ax | static_cast<std::uint32_t>(left - x0 * r) << 16);
                bytes.u32(ay | static_cast<std::uint32_t>(top - y0 * r) << 16);
                bytes.u32(layer | look);
                bytes.u32((flags & 1U) | shift << 18);
                ++n;
                return;
            }
            if (!Rect{left, top, img_w, img_h}.intersect(view)) {
                return;
            }
            const auto p = place_visible();
            if (!p) {
                return;
            }
            const auto [layer, ax, ay, w, h] = *p;
            bytes.i32(left);
            bytes.i32(top);
            for (const std::uint32_t v : {w, h, ax | height_bits, ay, layer | look, flags}) {
                bytes.u32(v);
            }
            ++n;
        };
        auto emit_unit = [&](const UnitSprite* u) {
            if (base >= u->frames.size() || !u->frames[base] || !u->frames[base]->image) {
                return;
            }
            const auto at = u->anchor(base, scene.lift);
            // Depth-tested land & water figures (u->depth_test, native zoom levels) enable bit 2
            // + bit 6 (exact 1/64-HEIGHT fig_h64 packed into src.x >> 16) so sprite_fs occludes
            // ships, fishing boats, and walkers cleanly behind foreground roofs without slope bias.
            const bool fig_depth = !derived && u->depth_test && scene.depth_test;
            const float raw_hf = u->lies_on.value_or(u->z.value_or(static_cast<float>(kSeaLevel)));
            // Clamp packed integer height in bits 8..14 to 0..127 so bit 15 stays exclusively
            // reserved for submerged_marine (exact 1/64 height lives in fig_h64 / src.x >> 16).
            const std::uint32_t fig_h =
                fig_depth ? static_cast<std::uint32_t>(
                                std::clamp(static_cast<int>(std::lround(raw_hf)), 0, 127))
                          : 0U;
            const std::uint32_t fig_h64 =
                fig_depth ? static_cast<std::uint32_t>(
                                std::clamp(static_cast<int>(std::lround(raw_hf * 64.0F)), 0, 16383))
                          : 0U;
            if (base < u->shadows.size() && u->shadows[base] && u->shadows[base]->image) {
                const std::uint32_t sh_flags =
                    fig_depth ? (1U | (1U << 2) | 64U | (fig_h << 8)) : 1U;
                add(*u, *u->shadows[base], at, sh_flags, fig_h64);
            }
            // Bits 18-31: the frame's anchor row (ship_in_water / obj_depth occlusion in gpu.wgsl).
            // Water-surface hulls (!u->z, non-decorative real figure IDs < 0xFFF0) apply enhanced
            // waterline clip/foam (bit 17); synthetic UI/wake/VFX overlays skip keel scanning.
            const bool is_synthetic_overlay =
                u->frames[base]->id.known && u->frames[base]->id.figure >= 0xFFF0u;
            const bool ship_water =
                !u->z && !u->decorative && !u->submerged_marine && !is_synthetic_overlay;
            // Selection rings (0xFFFE) and wake foams (0xFFFC) sit flat on the ground/water plane.
            const bool is_flat_deco =
                u->lies_on ||
                (u->frames[base]->id.known &&
                 (u->frames[base]->id.figure == 0xFFFEu || u->frames[base]->id.figure == 0xFFFCu));
            const auto anchor_y = static_cast<std::uint32_t>(
                std::clamp<int>(u->frames[base]->frame.anchor_y, 0, (1 << 14) - 1));
            // A picture on a building is tested as pack_animated_sprite_one's Class::Z frames are.
            const std::uint32_t depth_bits =
                u->on_building ? (8U | 128U) : ((1U << 2) | 64U | (is_flat_deco ? 16U : 0U));
            const std::uint32_t frame_flags =
                (ship_water ? (1U << 17) : 0U) |
                (u->submerged_marine ? 0x8000U : 0U) |
                (fig_depth ? (depth_bits | (fig_h << 8)) : 0U) |
                ((ship_water || fig_depth) ? (anchor_y << 18) : 0U);
            add(*u, *u->frames[base], at, frame_flags, fig_h64);
        };
        if (!derived && !anim_objs.empty() && base < kGroups) {
            // Interleave animated building overlays (Kontor flags, windmill sails, chimney smoke)
            // with depth-tested ships/boats/walkers by view-space ground-plane x + y so a ship
            // docked behind a Kontor draws behind its waving flag, while floating HUD/VFX overlays
            // (!depth_test) stay on top.
            struct SortItem {
                float key;
                bool is_unit;
                std::size_t idx;
            };
            std::vector<SortItem> interleaved;
            interleaved.reserve(anim_objs.size() + order.size());
            const float inv_half_th = 2.0F / static_cast<float>(kTile[base].h);
            for (std::size_t i = 0; i < anim_objs.size(); ++i) {
                const SpriteDraw& d = anim_objs[i];
                // Single-set animated building bodies (e.g. smoking Pioneer houses) write exact
                // per-pixel 3D depth into obj_depth_view via kDepthOnly, so draw them before
                // depth-tested live units so walkers in front stay visible and walkers behind are
                // pixel-accurately occluded by the roof/walls.
                const int sort_y =
                    d.parent_sort_y != 0 ? d.parent_sort_y
                                         : (d.anchor.second + scene.lift.pixels(d.height, base));
                const float key =
                    d.is_anim_body ? -1.0e9F : static_cast<float>(sort_y) * inv_half_th;
                interleaved.push_back(SortItem{key, false, i});
            }
            std::vector<const UnitSprite*> floating;
            for (std::size_t i = 0; i < order.size(); ++i) {
                const UnitSprite* u = order[i];
                if (u->depth_test) {
                    interleaved.push_back(SortItem{sort_key(u), true, i});
                } else {
                    floating.push_back(u);
                }
            }
            std::stable_sort(interleaved.begin(), interleaved.end(),
                             [](const SortItem& a, const SortItem& b) {
                                 return total_less(a.key, b.key);
                             });
            std::uint32_t n_anim = 0;
            for (const SortItem& item : interleaved) {
                if (item.is_unit) {
                    emit_unit(order[item.idx]);
                } else {
                    n_anim += pack_animated_sprite_one(scene, anim_objs[item.idx], bytes);
                }
            }
            for (const UnitSprite* u : floating) {
                emit_unit(u);
            }
            if (out_anim_count != nullptr) {
                *out_anim_count = n_anim;
            }
            return n;
        }
        if (!anim_objs.empty() && out_anim_count != nullptr) {
            *out_anim_count = pack_animated_sprites(scene, anim_objs, bytes);
        }
        for (const UnitSprite* u : order) {
            emit_unit(u);
        }
        return n;
    }

    std::uint32_t pack_animated_sprite_one(const Scene& scene, const SpriteDraw& d, Bytes& bytes) {
        const auto p = atlas_place(scene, d);
        if (!p) {
            return 0;
        }
        const auto [layer, ax, ay, w, h] = *p;
        const auto r = d.rect();
        bytes.i32(r[0]);
        bytes.i32(r[1]);
        const std::uint32_t anchor_y = static_cast<std::uint32_t>(
            std::clamp(d.frame != nullptr ? int{d.frame->anchor_y} : 0, 0, 16383));
        const bool has_z =
            !d.is_shadow() && d.frame != nullptr && d.frame->format().has_value() &&
            depth::rule(*d.frame->format()).cls == depth::Class::Z;
        const std::uint32_t flags =
            d.is_shadow()
                ? 1U
                : ((scene.depth_test ? (8U | (has_z ? 128U : 0U)) : 0U) |
                   (std::uint32_t{d.height} << 8) | (anchor_y << 18));
        for (const std::uint32_t v : {w, h, ax, ay, layer, flags}) {
            bytes.u32(v);
        }
        return 1;
    }

    /// Appends one instance per drawable animated building overlay (upright terrain test on
    /// non-shadow frames, never testing shadows).
    std::uint32_t pack_animated_sprites(const Scene& scene, std::span<const SpriteDraw> draws,
                                        Bytes& bytes) {
        std::uint32_t n = 0;
        for (const auto& d : draws) {
            n += pack_animated_sprite_one(scene, d, bytes);
        }
        return n;
    }

    /// Appends one instance per drawable sprite of `draws` (packing new
    /// frames into the atlas); returns their number.
    std::uint32_t pack_sprites(const Scene& scene, const std::vector<SpriteDraw>& draws,
                               bool tested, Bytes& bytes) {
        std::uint32_t n = 0;
        for (const auto& d : draws) {
            const auto p = atlas_place(scene, d);
            if (!p) {
                continue;
            }
            const auto [layer, ax, ay, w, h] = *p;
            // Placed by the frame box, sized by the decoded image.
            const auto r = d.rect();
            bytes.i32(r[0]);
            bytes.i32(r[1]);
            // Bit 0 shadow, bits 8–15 object height, bit 16 depth-tested.
            const std::uint32_t flags =
                (d.is_shadow() ? 1U : 0U) | std::uint32_t{d.height} << 8 | (tested ? 1U : 0U) << 16;
            for (const std::uint32_t v : {w, h, ax, ay, layer, flags}) {
                bytes.u32(v);
            }
            ++n;
        }
        return n;
    }

    /// Appends one instance per placement-preview sprite of `draws`, enabling per-pixel occlusion
    /// against `obj_depth_view` so road and building ghosts sort cleanly behind foreground houses.
    std::uint32_t pack_overlay_sprites(const Scene& scene, std::span<const SpriteDraw> draws,
                                       bool obj_depth_test, Bytes& bytes) {
        std::uint32_t n = 0;
        for (const auto& d : draws) {
            const auto p = atlas_place(scene, d);
            if (!p) {
                continue;
            }
            const auto [layer, ax, ay, w, h] = *p;
            const auto r = d.rect();
            bytes.i32(r[0]);
            bytes.i32(r[1]);
            const bool is_shadow = d.is_shadow();
            const bool is_flat =
                !is_shadow && d.frame != nullptr && d.frame->format().has_value() &&
                depth::rule(*d.frame->format()).cls == depth::Class::H;
            const bool is_draped =
                is_flat && obj_depth_test && scene.drape_roads &&
                is_draped_road_anlage(std::get<0>(d.key));
            const std::uint32_t anchor_y =
                d.frame != nullptr
                    ? static_cast<std::uint32_t>(
                          std::clamp<int>(static_cast<int>(d.frame->anchor_y), 0, 16383))
                    : 0U;
            const std::uint32_t ghost_bits =
                (!is_shadow && d.ghost_mode == 1u)
                    ? 2U
                    : ((!is_shadow && d.ghost_mode == 2u)
                           ? (2U | 128U)
                           : ((!is_shadow && d.ghost_mode == 3u) ? (2U | 0x20000U) : 0U));
            const std::uint32_t flags =
                (is_shadow ? 1U : 0U) | ghost_bits | (obj_depth_test ? (1U << 2) : 0U) |
                (is_flat ? 16U : 0U) | (is_draped ? 32U : 0U) |
                (std::uint32_t{d.height} << 8) | (anchor_y << 18);
            for (const std::uint32_t v : {w, h, ax, ay, layer, flags}) {
                bytes.u32(v);
            }
            ++n;
        }
        return n;
    }

    void write_instances(const std::vector<std::uint8_t>& bytes) {
        if (bytes.empty()) {
            return;
        }
        if (!instances || instances_size < bytes.size()) {
            std::uint64_t size = 4096;
            while (size < bytes.size()) {
                size *= 2;
            }
            instances = make_buffer(dev(), "sprites", size,
                                    WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst);
            instances_size = size;
        }
        wgpuQueueWriteBuffer(queue(), instances.get(), 0, bytes.data(), bytes.size());
    }

    /// RENDER-DIRECT-3 3a: `direct_objects.bind`, rebuilt only when `cb.atlas_view`'s handle
    /// changed (a grow) - not every frame, same reuse rule `CbScratch`'s own bind group follows.
    /// nullptr before `cb.residency` exists (no chunk has been built yet this run).
    WGPUBindGroup direct_atlas_bind() {
        if (!cb.residency) {
            return nullptr;
        }
        if (direct_objects.bind.get() != nullptr &&
            direct_objects.sig_atlas == cb.atlas_view.get() &&
            direct_objects.sig_atlas_z == cb.atlas_z_view.get()) {
            return direct_objects.bind.get();
        }
        const std::array entries = {view_entry(0, cb.atlas_view.get()),
                                    view_entry(1, cb.atlas_z_view.get())};
        WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        desc.label = sv("direct objects atlas");
        desc.layout = atlas_layout.get();
        desc.entryCount = entries.size();
        desc.entries = entries.data();
        direct_objects.bind = BindGroup(wgpuDeviceCreateBindGroup(dev(), &desc));
        direct_objects.sig_atlas = cb.atlas_view.get();
        direct_objects.sig_atlas_z = cb.atlas_z_view.get();
        return direct_objects.bind.get();
    }

    void write_direct_instances(const std::vector<std::uint8_t>& bytes) {
        if (bytes.empty()) {
            return;
        }
        if (!direct_objects.buf || direct_objects.cap < bytes.size()) {
            std::uint64_t size = 4096;
            while (size < bytes.size()) {
                size *= 2;
            }
            direct_objects.buf = make_buffer(dev(), "direct objects", size,
                                             WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst);
            direct_objects.cap = size;
        }
        wgpuQueueWriteBuffer(queue(), direct_objects.buf.get(), 0, bytes.data(), bytes.size());
    }

    /// RENDER-DIRECT-3 3a: draws `instances` through the existing `sprite_pipe`/`sprite_vs`/
    /// `sprite_fs` (gpu.wgsl), sourced from `cb.residency`'s atlas instead of the sprite pipe's
    /// own never-evicting one (`direct_atlas_bind`, above) - the design in
    /// `layer_shadow.y` is `record.flags` as-is: for a
    /// shadow record (`Scene::object_record`, scene.cpp), that is exactly `kShadow |
    /// height << kHeightShift | 0` (depth_bits(Rule{}) is 0 for the default/no-class rule shadows
    /// always get) - bit-for-bit the same value `pack_sprites` computes for a shadow sprite with
    /// `tested = false`. **This identity holds only for Class::None/shadow records (3a's scope);
    /// a Class::Z record's `depth_bits` would collide with `sprite_fs`'s own bit 16/17 meanings
    /// (river tolerance, ship-in-water) - 3a2 must not reuse this packing unexamined.**
    /// `scissor` is `view`-relative chunk rects, one draw per visible chunk (not one combined
    /// buffer sliced by byte offset): each chunk is resolved against `cb.residency` and uploaded
    /// on its own, which also keeps a chunk with nothing to draw a no-op with no empty draw call.
    /// `scissor_chunks` (default true, production's only setting): whether each chunk's draw is
    /// clamped to its own screen rect. The 3a seam proof is the one caller that passes false, to
    /// show the double blend the scissor exists to prevent (a spanning instance is listed, and
    /// drawn, under every chunk its reach() touches).
    void draw_direct_objects(WGPURenderPassEncoder p, const Scene& scene,
                             const ChunkInstanceBuckets& buckets,
                             std::span<const std::pair<int, int>> visible_chunks,
                             std::uint32_t track, bool depth_test, const depth::Params& dparams,
                             Rect view, std::uint32_t target_w, std::uint32_t target_h,
                             std::uint64_t max_upload_bytes, bool scissor_chunks = true) {
        if (!cb.residency || cb.ft == nullptr) {
            return;
        }
        // Resolve, make resident and place every chunk's instances first, appending each chunk's
        // bytes to one buffer at its own offset - `wgpuQueueWriteBuffer` only enqueues the copy,
        // so writing per chunk at a shared offset 0 and drawing immediately after (the previous
        // version) would have every draw call read whichever chunk wrote last by the time the GPU
        // actually executes the pass, not the chunk each draw call was recorded for.
        struct ChunkDraw {
            std::pair<int, int> chunk;
            std::uint64_t byte_offset;
            std::uint32_t count;
        };
        std::vector<ChunkDraw> draws;
        Bytes bytes;
        for (const auto& chunk : visible_chunks) {
            const std::array<std::pair<int, int>, 1> one = {chunk};
            std::vector<FrameRef> needed;
            const auto records = resolve_direct_records(buckets, one, scene, *cb.residency, track,
                                                        depth_test, dparams, needed);
            if (records.empty()) {
                continue;
            }
            if (!needed.empty()) {
                std::vector<FrameId> ids;
                ids.reserve(needed.size());
                for (const FrameRef& r : needed) {
                    ids.push_back(r.id);
                }
                cb_resident(ids, *cb.ft, max_upload_bytes);
            }
            const auto placed = place_direct_instances(records, *cb.residency);
            if (placed.empty()) {
                continue;
            }
            const std::uint64_t offset = bytes.b.size();
            for (const auto& inst : placed) {
                bytes.i32(inst.record.x);
                bytes.i32(inst.record.y);
                bytes.u32(inst.atlas.width);
                bytes.u32(inst.atlas.height);
                bytes.u32(inst.atlas.x);
                bytes.u32(inst.atlas.y);
                bytes.u32(inst.atlas.layer);
                bytes.u32(inst.record.flags);
            }
            draws.push_back({chunk, offset, static_cast<std::uint32_t>(placed.size())});
        }
        if (draws.empty()) {
            return;
        }
        // Bound after the uploads above, not before: `cb_resident` may grow or recreate
        // `cb.atlas_view` (a bind group taken before that would name the atlas's old texture).
        const WGPUBindGroup direct_atlas = direct_atlas_bind();
        if (direct_atlas == nullptr) {
            return;
        }
        write_direct_instances(bytes.b);
        wgpuRenderPassEncoderSetPipeline(p, sprite_pipe.get());
        wgpuRenderPassEncoderSetBindGroup(p, 1, empty_bind.get(), 0, nullptr);
        wgpuRenderPassEncoderSetBindGroup(p, 2, direct_atlas, 0, nullptr);
        for (const auto& d : draws) {
            const auto [cx, cy] = d.chunk;
            const auto on_screen = chunk_rect(cx, cy).intersect(view);
            if (!on_screen) {
                continue; // not actually visible this frame (reach() over-estimates slightly)
            }
            if (scissor_chunks) {
                const std::int32_t sx = on_screen->x - view.x, sy = on_screen->y - view.y;
                const std::uint32_t sw =
                    std::min<std::uint32_t>(static_cast<std::uint32_t>(std::max(on_screen->w, 0)),
                                            target_w - static_cast<std::uint32_t>(std::max(sx, 0)));
                const std::uint32_t sh =
                    std::min<std::uint32_t>(static_cast<std::uint32_t>(std::max(on_screen->h, 0)),
                                            target_h - static_cast<std::uint32_t>(std::max(sy, 0)));
                if (sw == 0 || sh == 0) {
                    continue;
                }
                wgpuRenderPassEncoderSetScissorRect(p, static_cast<std::uint32_t>(std::max(sx, 0)),
                                                    static_cast<std::uint32_t>(std::max(sy, 0)), sw,
                                                    sh);
            } else {
                // Seam-proof control only: every chunk's quad draws over the whole view, so a
                // spanning instance (listed under every chunk its reach() touches) blends once
                // per chunk at the same screen position - the double blend the scissor prevents.
                wgpuRenderPassEncoderSetScissorRect(p, 0, 0, target_w, target_h);
            }
            wgpuRenderPassEncoderSetVertexBuffer(p, 0, direct_objects.buf.get(), d.byte_offset,
                                                 WGPU_WHOLE_SIZE);
            wgpuRenderPassEncoderDraw(p, 6, d.count, 0, 0);
        }
        wgpuRenderPassEncoderSetScissorRect(p, 0, 0, target_w, target_h); // restore full scissor
    }

    bool init_direct_3a2() {
        auto& d3 = direct_objects;
        if (d3.ready_3a2) {
            return true;
        }
        WGPUDevice d = dev();
        WGPUBindGroupLayoutEntry ue = uniform_entry(5);
        ue.buffer.hasDynamicOffset = 1;
        ue.buffer.minBindingSize = 64u;
        WGPUBindGroupLayoutEntry ke = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
        ke.binding = 6;
        ke.visibility = WGPUShaderStage_Fragment;
        ke.buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
        ke.buffer.minBindingSize = 4u;
        d3.depth_layout = layout(d, "direct depth", {ue, ke});
        d3.depth_uniform = make_buffer(d, "direct depth u",
                                       std::uint64_t{DirectObjects::kDepthSlot} * 4u,
                                       WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
        d3.dummy_keel = make_buffer(d, "direct dummy keel", 16u,
                                    WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst);
        {
            const std::array<std::uint32_t, 4> zeros{};
            wgpuQueueWriteBuffer(queue(), d3.dummy_keel.get(), 0, zeros.data(),
                                 zeros.size() * sizeof(std::uint32_t));
        }
        {
            const std::array tdl = {frame_layout.get(), empty_layout.get(), empty_layout.get(),
                                    d3.depth_layout.get()};
            WGPUPipelineLayoutDescriptor pd = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
            pd.label = sv("direct terrain depth");
            pd.bindGroupLayoutCount = tdl.size();
            pd.bindGroupLayouts = tdl.data();
            d3.terrain_depth_pl = PipelineLayout(wgpuDeviceCreatePipelineLayout(d, &pd));
        }
        {
            const std::array odl = {frame_layout.get(), empty_layout.get(), atlas_layout.get(),
                                    d3.depth_layout.get()};
            WGPUPipelineLayoutDescriptor pd = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
            pd.label = sv("direct obj 3a2");
            pd.bindGroupLayoutCount = odl.size();
            pd.bindGroupLayouts = odl.data();
            d3.obj_pl = PipelineLayout(wgpuDeviceCreatePipelineLayout(d, &pd));
        }

        // 1. Terrain depth initialization pipeline (Depth32Float only, no color targets)
        {
            WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
            ds.format = WGPUTextureFormat_Depth32Float;
            ds.depthWriteEnabled = WGPUOptionalBool_True;
            ds.depthCompare = WGPUCompareFunction_Always;

            WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
            frag.module = module.get();
            frag.entryPoint = sv("direct_terrain_depth_fs");
            frag.targetCount = 0;
            frag.targets = nullptr;

            WGPURenderPipelineDescriptor rp = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
            rp.label = sv("direct terrain depth");
            rp.layout = d3.terrain_depth_pl.get();
            rp.vertex.module = module.get();
            rp.vertex.entryPoint = sv("scale_vs");
            rp.primitive.topology = WGPUPrimitiveTopology_TriangleList;
            rp.depthStencil = &ds;
            rp.multisample.count = 1;
            rp.multisample.mask = ~0U;
            rp.fragment = &frag;
            d3.terrain_depth_pipe = RenderPipeline(wgpuDeviceCreateRenderPipeline(d, &rp));
        }

        // 2. Shared 64-byte instance layout + premultiplied Porter-Duff over blend
        const std::array attrs = {
            WGPUVertexAttribute{nullptr, WGPUVertexFormat_Sint32x4, 0, 0},
            WGPUVertexAttribute{nullptr, WGPUVertexFormat_Uint32x4, 16, 1},
            WGPUVertexAttribute{nullptr, WGPUVertexFormat_Sint32x4, 32, 2},
            WGPUVertexAttribute{nullptr, WGPUVertexFormat_Sint32x4, 48, 3},
        };
        WGPUVertexBufferLayout vbl = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
        vbl.stepMode = WGPUVertexStepMode_Instance;
        vbl.arrayStride = DirectObjects::kInst3a2Bytes;
        vbl.attributeCount = attrs.size();
        vbl.attributes = attrs.data();

        WGPUBlendState premul = WGPU_BLEND_STATE_INIT;
        premul.color = {WGPUBlendOperation_Add, WGPUBlendFactor_One,
                        WGPUBlendFactor_OneMinusSrcAlpha};
        premul.alpha = {WGPUBlendOperation_Add, WGPUBlendFactor_One,
                        WGPUBlendFactor_OneMinusSrcAlpha};

        auto make_3a2_pipe = [&](const char* lbl, WGPUOptionalBool zwrite,
                                 WGPUCompareFunction zcmp) -> RenderPipeline {
            WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
            ds.format = WGPUTextureFormat_Depth32Float;
            ds.depthWriteEnabled = zwrite;
            ds.depthCompare = zcmp;

            WGPUColorTargetState ct = WGPU_COLOR_TARGET_STATE_INIT;
            ct.format = format;
            ct.blend = &premul;
            ct.writeMask = WGPUColorWriteMask_All;

            WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
            frag.module = module.get();
            frag.entryPoint = sv("direct_obj_fs");
            frag.targetCount = 1;
            frag.targets = &ct;

            WGPURenderPipelineDescriptor rp = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
            rp.label = sv(lbl);
            rp.layout = d3.obj_pl.get();
            rp.vertex.module = module.get();
            rp.vertex.entryPoint = sv("direct_obj_vs");
            rp.vertex.bufferCount = 1;
            rp.vertex.buffers = &vbl;
            rp.primitive.topology = WGPUPrimitiveTopology_TriangleList;
            rp.depthStencil = &ds;
            rp.multisample.count = 1;
            rp.multisample.mask = ~0U;
            rp.fragment = &frag;
            return RenderPipeline(wgpuDeviceCreateRenderPipeline(d, &rp));
        };
        d3.obj_pipe_none =
            make_3a2_pipe("direct obj 3a2 none", WGPUOptionalBool_False, WGPUCompareFunction_Always);
        d3.obj_pipe_opaque = make_3a2_pipe("direct obj 3a2 opaque", WGPUOptionalBool_True,
                                           WGPUCompareFunction_LessEqual);
        d3.obj_pipe_alpha = make_3a2_pipe("direct obj 3a2 alpha", WGPUOptionalBool_False,
                                          WGPUCompareFunction_LessEqual);
        d3.ready_3a2 = d3.terrain_depth_pipe && d3.obj_pipe_none && d3.obj_pipe_opaque &&
                       d3.obj_pipe_alpha;

        // 3. Stage 3b/6 MRT direct object pipelines (color + obj_depth + base + submerged)
        auto make_mrt_pipe = [&](const char* lbl, WGPUOptionalBool zwrite, WGPUCompareFunction zcmp,
                                 WGPUColorWriteMask m0, WGPUColorWriteMask m1,
                                 WGPUColorWriteMask m2, WGPUColorWriteMask m3) -> RenderPipeline {
            WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
            ds.format = WGPUTextureFormat_Depth32Float;
            ds.depthWriteEnabled = zwrite;
            ds.depthCompare = zcmp;

            std::array<WGPUColorTargetState, 4> cts;
            cts[0] = WGPU_COLOR_TARGET_STATE_INIT;
            cts[0].format = WGPUTextureFormat_RGBA8Unorm;
            cts[0].blend = &premul;
            cts[0].writeMask = m0;
            cts[1] = WGPU_COLOR_TARGET_STATE_INIT;
            cts[1].format = kTerrainFormat;
            cts[1].writeMask = m1;
            cts[2] = WGPU_COLOR_TARGET_STATE_INIT;
            cts[2].format = WGPUTextureFormat_R8Uint;
            cts[2].writeMask = m2;
            cts[3] = WGPU_COLOR_TARGET_STATE_INIT;
            cts[3].format = WGPUTextureFormat_R8Uint;
            cts[3].writeMask = m3;

            WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
            frag.module = module.get();
            frag.entryPoint = sv("direct_obj_mrt_fs");
            frag.targetCount = cts.size();
            frag.targets = cts.data();

            WGPURenderPipelineDescriptor rp = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
            rp.label = sv(lbl);
            rp.layout = d3.obj_pl.get();
            rp.vertex.module = module.get();
            rp.vertex.entryPoint = sv("direct_obj_vs");
            rp.vertex.bufferCount = 1;
            rp.vertex.buffers = &vbl;
            rp.primitive.topology = WGPUPrimitiveTopology_TriangleList;
            rp.depthStencil = &ds;
            rp.multisample.count = 1;
            rp.multisample.mask = ~0U;
            rp.fragment = &frag;
            return RenderPipeline(wgpuDeviceCreateRenderPipeline(d, &rp));
        };
        if (d3.ready_3a2 && max_storage_per_stage >= 2u) {
            d3.obj_pipe_mrt_none = make_mrt_pipe(
                "direct obj mrt none", WGPUOptionalBool_False, WGPUCompareFunction_Always,
                WGPUColorWriteMask_All, WGPUColorWriteMask_None, WGPUColorWriteMask_None,
                WGPUColorWriteMask_None);
            d3.obj_pipe_mrt_opaque = make_mrt_pipe(
                "direct obj mrt opaque", WGPUOptionalBool_True, WGPUCompareFunction_LessEqual,
                WGPUColorWriteMask_All, WGPUColorWriteMask_All, WGPUColorWriteMask_All,
                WGPUColorWriteMask_All);
            d3.obj_pipe_mrt_alpha = make_mrt_pipe(
                "direct obj mrt alpha", WGPUOptionalBool_False, WGPUCompareFunction_LessEqual,
                WGPUColorWriteMask_All, WGPUColorWriteMask_None, WGPUColorWriteMask_All,
                WGPUColorWriteMask_All);
            d3.obj_pipe_mrt_depth_only = make_mrt_pipe(
                "direct obj mrt depth-only", WGPUOptionalBool_False, WGPUCompareFunction_LessEqual,
                WGPUColorWriteMask_None, WGPUColorWriteMask_All, WGPUColorWriteMask_None,
                WGPUColorWriteMask_None);
            d3.ready_mrt = d3.obj_pipe_mrt_none && d3.obj_pipe_mrt_opaque &&
                           d3.obj_pipe_mrt_alpha && d3.obj_pipe_mrt_depth_only;
        }
        return d3.ready_3a2;
    }

    WGPUBindGroup direct_depth_bind() {
        auto& d3 = direct_objects;
        WGPUBuffer keel_buf = cb.keel_buf ? cb.keel_buf.get() : d3.dummy_keel.get();
        const std::uint64_t keel_cap = cb.keel_buf ? cb.keel_cap : 16u;
        if (d3.depth_bind.get() != nullptr && d3.sig_keel == keel_buf &&
            d3.sig_keel_cap == keel_cap) {
            return d3.depth_bind.get();
        }
        const std::array entries = {buffer_entry(5, d3.depth_uniform.get(), 64u),
                                    buffer_entry(6, keel_buf, keel_cap)};
        WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        bd.label = sv("direct depth");
        bd.layout = d3.depth_layout.get();
        bd.entryCount = entries.size();
        bd.entries = entries.data();
        d3.depth_bind = BindGroup(wgpuDeviceCreateBindGroup(dev(), &bd));
        d3.sig_keel = keel_buf;
        d3.sig_keel_cap = keel_cap;
        return d3.depth_bind.get();
    }

    void ensure_direct_viewport() {
        auto& vp = direct_objects.vp;
        const auto [uw, uh] = under_size;
        if (uw == 0u || uh == 0u) {
            return;
        }
        bool rebuild_bind = !vp.chunk_bind || vp.bind_under_gen != under_gen;
        if (!vp.ground_t || vp.size != under_size) {
            vp.ground_t = make_texture(dev(), "direct ground", WGPUTextureFormat_BGRA8Unorm, uw, uh,
                                       1, WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst);
            vp.ground_v = make_view(vp.ground_t.get(), false);
            vp.field_t = make_texture(dev(), "direct field", WGPUTextureFormat_RGBA8Uint, uw, uh, 1,
                                      WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst);
            vp.field_v = make_view(vp.field_t.get(), false);
            vp.objects_t =
                make_texture(dev(), "direct objects", WGPUTextureFormat_RGBA8Unorm, uw, uh, 1,
                             WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding);
            vp.objects_v = make_view(vp.objects_t.get(), false);
            vp.base_t =
                make_texture(dev(), "direct base", WGPUTextureFormat_R8Uint, uw, uh, 1,
                             WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding);
            vp.base_v = make_view(vp.base_t.get(), false);
            vp.submerged_t =
                make_texture(dev(), "direct submerged", WGPUTextureFormat_R8Uint, uw, uh, 1,
                             WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding);
            vp.submerged_v = make_view(vp.submerged_t.get(), false);
            vp.size = under_size;
            vp.ground_valid = false;
            vp.obj_valid = false;
            rebuild_bind = true;
        }
        if (!vp.chunk_uniform) {
            vp.chunk_uniform = make_buffer(dev(), "direct chunk u", 16u,
                                           WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
            rebuild_bind = true;
        }
        if (rebuild_bind) {
            rebuild_direct_chunk_bind();
        }
    }

    void rebuild_direct_chunk_bind() {
        auto& vp = direct_objects.vp;
        if (!vp.ground_v || !vp.chunk_uniform) {
            return;
        }
        const std::array entries = {
            buffer_entry(0, vp.chunk_uniform.get(), 16u),
            view_entry(1, vp.ground_v.get()),
            view_entry(2, vp.objects_v.get()),
            view_entry(3, vp.field_v.get()),
            view_entry(4, terrain_v.get()),
            view_entry(5, vp.base_v.get()),
            view_entry(kFlowVelocityBinding,
                       vp.flow_uv_v ? vp.flow_uv_v.get() : dummy_flow_uv.second.get()),
            view_entry(kFlowAuxBinding,
                       vp.flow_aux_v ? vp.flow_aux_v.get() : dummy_flow_aux.second.get()),
            view_entry(kSubmergedBinding, vp.submerged_v.get()),
            view_entry(kObjDepthBinding, obj_depth_v.get()),
        };
        WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        desc.label = sv("direct viewport chunk");
        desc.layout = chunk_layout.get();
        desc.entryCount = entries.size();
        desc.entries = entries.data();
        vp.chunk_bind = BindGroup(wgpuDeviceCreateBindGroup(dev(), &desc));
        vp.bind_under_gen = under_gen;
    }

    void ensure_direct_flow_target(std::uint32_t nx, std::uint32_t ny) {
        auto& vp = direct_objects.vp;
        if (vp.flow_uv_t && vp.flow_aux_t && vp.flow_size.first >= nx &&
            vp.flow_size.second >= ny) {
            return;
        }
        const std::uint32_t tw =
            std::min<std::uint32_t>(max_tex_2d, std::max(nx + nx / 4u, 64u));
        const std::uint32_t th =
            std::min<std::uint32_t>(max_tex_2d, std::max(ny + ny / 4u, 64u));
        vp.flow_uv_t = make_texture(dev(), "direct flow uv", WGPUTextureFormat_RGBA16Sint, tw, th,
                                    1, WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst);
        vp.flow_uv_v = make_view(vp.flow_uv_t.get(), false);
        vp.flow_aux_t = make_texture(dev(), "direct flow aux", WGPUTextureFormat_RGBA8Uint, tw, th,
                                     1, WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst);
        vp.flow_aux_v = make_view(vp.flow_aux_t.get(), false);
        vp.flow_size = {tw, th};
        rebuild_direct_chunk_bind();
    }

    void ensure_direct_depth_target(std::uint32_t w, std::uint32_t h) {
        auto& d3 = direct_objects;
        if (!d3.depth_tex || d3.depth_size != std::pair{w, h}) {
            d3.depth_tex = make_texture(dev(), "direct depth32f", WGPUTextureFormat_Depth32Float, w,
                                        h, 1, WGPUTextureUsage_RenderAttachment);
            d3.depth_view = make_view(d3.depth_tex.get(), false);
            d3.depth_size = {w, h};
        }
    }

    void draw_direct_objects_3a2(WGPUCommandEncoder enc, WGPUTextureView color_target,
                                 WGPUBindGroup frame_bind, const Scene& scene,
                                 const ChunkInstanceBuckets& buckets,
                                 std::span<const std::pair<int, int>> visible_chunks,
                                 std::size_t group, std::uint32_t track, bool depth_test,
                                 const depth::Params& dparams, Rect view, WGPUColor clear,
                                 std::uint32_t target_w, std::uint32_t target_h,
                                 std::uint64_t max_upload_bytes, std::optional<Rect> clip_rect,
                                 bool scissor_chunks = true) {
        if (!cb.residency || cb.ft == nullptr || !init_direct_3a2()) {
            return;
        }
        auto& d3 = direct_objects;
        ensure_direct_depth_target(target_w, target_h);

        // Invalidate per-chunk 3a2 instance cache on scene/generation/atlas/eviction/clip change.
        const std::uint64_t ev_now = cb.residency->stats().evicted_frames;
        if (d3.cache_scene != &scene || d3.cache_buckets != &buckets ||
            d3.cache_gen != scene.generation() || d3.cache_group != group ||
            d3.cache_atlas != cb.atlas_view.get() || d3.cache_evictions != ev_now ||
            d3.cache_depth_test != depth_test || d3.cache_track != track ||
            d3.cache_clip != clip_rect) {
            d3.chunk_cache.clear();
            d3.cache_scene = &scene;
            d3.cache_buckets = &buckets;
            d3.cache_gen = scene.generation();
            d3.cache_group = group;
            d3.cache_atlas = cb.atlas_view.get();
            d3.cache_evictions = ev_now;
            d3.cache_depth_test = depth_test;
            d3.cache_track = track;
            d3.cache_clip = clip_rect;
        }

        const std::int32_t cx0 = clip_rect ? clip_rect->x : -1000000000;
        const std::int32_t cy0 = clip_rect ? clip_rect->y : -1000000000;
        const std::int32_t cx1 = clip_rect ? (clip_rect->x + clip_rect->w) : 1000000000;
        const std::int32_t cy1 = clip_rect ? (clip_rect->y + clip_rect->h) : 1000000000;

        struct ChunkDraw {
            std::pair<int, int> chunk;
            std::uint64_t byte_offset;
            const DirectObjects::CachedChunk* cached = nullptr;
        };
        std::vector<ChunkDraw> draws;
        Bytes bytes;
        for (const auto& chunk : visible_chunks) {
            auto cit = d3.chunk_cache.find(chunk);
            if (cit == d3.chunk_cache.end()) {
                const std::array<std::pair<int, int>, 1> one = {chunk};
                std::vector<FrameRef> needed;
                const auto records = resolve_direct_records(buckets, one, scene, *cb.residency,
                                                            track, depth_test, dparams, needed);
                DirectObjects::CachedChunk entry;
                if (!records.empty()) {
                    if (!needed.empty()) {
                        std::vector<FrameId> ids;
                        ids.reserve(needed.size());
                        for (const FrameRef& r : needed) {
                            ids.push_back(r.id);
                        }
                        cb_resident(ids, *cb.ft, max_upload_bytes);
                        // If residency grew or evicted mid-loop, invalidate prior cached entries
                        // so every chunk agrees on the current atlas placement.
                        if (d3.cache_atlas != cb.atlas_view.get() ||
                            d3.cache_evictions != cb.residency->stats().evicted_frames) {
                            d3.chunk_cache.clear();
                            d3.cache_atlas = cb.atlas_view.get();
                            d3.cache_evictions = cb.residency->stats().evicted_frames;
                        }
                    }
                    const auto placed = place_direct_instances(records, *cb.residency);
                    Bytes cb_bytes;
                    cb_bytes.b.reserve(placed.size() * DirectObjects::kInst3a2Bytes);
                    for (std::uint32_t idx = 0; idx < placed.size(); ++idx) {
                        const auto& inst = placed[idx];
                        std::int32_t anchor_y = 0;
                        if (const auto fd = scene.frame_table.get(inst.record.frame)) {
                            anchor_y = fd->header.anchor_y;
                        }
                        const bool is_shadow = (inst.record.flags & object_flags::kShadow) != 0u;
                        const auto cls = object_flags::depth_rule(inst.record.flags).cls;
                        const bool untested =
                            !depth_test || is_shadow || cls == depth::Class::None;
                        const auto rk = untested ? DirectObjects::RunKind::Untested
                                                 : DirectObjects::RunKind::DepthTested;
                        if (!untested) {
                            entry.has_alpha_phase = true;
                        }
                        if (!entry.runs.empty() && entry.runs.back().kind == rk) {
                            ++entry.runs.back().count;
                        } else {
                            entry.runs.push_back({idx, 1u, rk});
                        }
                        std::uint32_t keel_off = 0u;
                        if (const auto kit = cb.keel_off.find(inst.record.frame);
                            kit != cb.keel_off.end()) {
                            keel_off = kit->second;
                        }
                        cb_bytes.i32(inst.record.x);
                        cb_bytes.i32(inst.record.y);
                        cb_bytes.i32(static_cast<std::int32_t>(inst.atlas.width));
                        cb_bytes.i32(static_cast<std::int32_t>(inst.atlas.height));
                        cb_bytes.u32(inst.atlas.x);
                        cb_bytes.u32(inst.atlas.y);
                        cb_bytes.u32(inst.atlas.layer);
                        cb_bytes.u32(inst.record.flags);
                        cb_bytes.i32(cx0);
                        cb_bytes.i32(cy0);
                        cb_bytes.i32(cx1);
                        cb_bytes.i32(cy1);
                        cb_bytes.i32(inst.record.depth);
                        cb_bytes.i32(anchor_y);
                        cb_bytes.i32(static_cast<std::int32_t>(keel_off));
                        cb_bytes.i32(0);
                    }
                    entry.bytes = std::move(cb_bytes.b);
                    entry.count = static_cast<std::uint32_t>(placed.size());
                }
                cit = d3.chunk_cache.emplace(chunk, std::move(entry)).first;
            }
            if (cit->second.count == 0u) {
                continue;
            }
            const std::uint64_t offset = bytes.b.size();
            bytes.b.insert(bytes.b.end(), cit->second.bytes.begin(), cit->second.bytes.end());
            draws.push_back({chunk, offset, &cit->second});
        }

        // Write 3 phase uniform slots (phases 0, 1, 2) for DirectDepthParams (64 bytes each).
        const depth::Origin org = depth::origin(dparams, 2 * std::int64_t{view.y});
        const std::int32_t lq8 = depth::lift_q8(group, scene.lift);
        const std::int32_t sea_h64 = static_cast<std::int32_t>(depth::sea_h64(scene.shore_height));
        std::vector<std::uint8_t> uslots(std::size_t{DirectObjects::kDepthSlot} * 4u, 0u);
        for (std::uint32_t ph = 0u; ph < 4u; ++ph) {
            Bytes u;
            u.i32(view.x);
            u.i32(view.y);
            u.i32(dparams.ca);
            u.i32(dparams.cb);
            u.i32(dparams.sv);
            u.i32(org.base);
            u.i32(org.frac);
            u.i32(dparams.sz_corr);
            u.u32(depth_test ? 1u : 0u);
            u.u32(ph);
            u.i32(lq8);
            u.i32(sea_h64);
            u.i32(0);
            u.u32(0u);
            u.u32(0u);
            u.u32(0u);
            std::copy(u.b.begin(), u.b.end(),
                      uslots.begin() +
                          static_cast<std::ptrdiff_t>(std::size_t{ph} * DirectObjects::kDepthSlot));
        }
        wgpuQueueWriteBuffer(queue(), d3.depth_uniform.get(), 0, uslots.data(), uslots.size());
        const WGPUBindGroup depth_bg = direct_depth_bind();

        // Pass 0: initialize Depth32Float from terrain_view
        {
            WGPURenderPassDepthStencilAttachment dsa =
                WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
            dsa.view = d3.depth_view.get();
            dsa.depthLoadOp = WGPULoadOp_Clear;
            dsa.depthStoreOp = WGPUStoreOp_Store;
            dsa.depthClearValue = 1.0F;
            WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
            rpd.colorAttachmentCount = 0;
            rpd.colorAttachments = nullptr;
            rpd.depthStencilAttachment = &dsa;
            WGPURenderPassEncoder p = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
            wgpuRenderPassEncoderSetViewport(p, 0.0F, 0.0F, static_cast<float>(target_w),
                                             static_cast<float>(target_h), 0.0F, 1.0F);
            wgpuRenderPassEncoderSetScissorRect(p, 0, 0, target_w, target_h);
            wgpuRenderPassEncoderSetPipeline(p, d3.terrain_depth_pipe.get());
            wgpuRenderPassEncoderSetBindGroup(p, 0, frame_bind, 0, nullptr);
            wgpuRenderPassEncoderSetBindGroup(p, 1, empty_bind.get(), 0, nullptr);
            wgpuRenderPassEncoderSetBindGroup(p, 2, empty_bind.get(), 0, nullptr);
            const std::uint32_t off0 = 0u;
            wgpuRenderPassEncoderSetBindGroup(p, 3, depth_bg, 1, &off0);
            wgpuRenderPassEncoderDraw(p, 3, 1, 0, 0);
            wgpuRenderPassEncoderEnd(p);
            wgpuRenderPassEncoderRelease(p);
        }

        // Pass 1: Color + Depth32Float (Load) running Phase 0 -> Phase 1 -> Phase 2
        WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        ca.view = color_target;
        ca.loadOp = WGPULoadOp_Clear;
        ca.storeOp = WGPUStoreOp_Store;
        ca.clearValue = clear;
        WGPURenderPassDepthStencilAttachment dsa = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
        dsa.view = d3.depth_view.get();
        dsa.depthLoadOp = WGPULoadOp_Load;
        dsa.depthStoreOp = WGPUStoreOp_Store;
        WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        rpd.colorAttachmentCount = 1;
        rpd.colorAttachments = &ca;
        rpd.depthStencilAttachment = &dsa;
        WGPURenderPassEncoder p = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
        wgpuRenderPassEncoderSetViewport(p, 0.0F, 0.0F, static_cast<float>(target_w),
                                         static_cast<float>(target_h), 0.0F, 1.0F);
        wgpuRenderPassEncoderSetScissorRect(p, 0, 0, target_w, target_h);

        if (!draws.empty()) {
            const WGPUBindGroup direct_atlas = direct_atlas_bind();
            if (direct_atlas != nullptr) {
                write_direct_instances(bytes.b);
                wgpuRenderPassEncoderSetBindGroup(p, 0, frame_bind, 0, nullptr);
                wgpuRenderPassEncoderSetBindGroup(p, 1, empty_bind.get(), 0, nullptr);
                wgpuRenderPassEncoderSetBindGroup(p, 2, direct_atlas, 0, nullptr);
                const auto set_chunk_scissor = [&](const std::pair<int, int>& chunk) -> bool {
                    const auto [cx, cy] = chunk;
                    const auto on_screen = chunk_rect(cx, cy).intersect(view);
                    if (!on_screen) {
                        return false;
                    }
                    if (scissor_chunks) {
                        const std::int32_t sx = on_screen->x - view.x;
                        const std::int32_t sy = on_screen->y - view.y;
                        const std::uint32_t sw = std::min<std::uint32_t>(
                            static_cast<std::uint32_t>(std::max(on_screen->w, 0)),
                            target_w - static_cast<std::uint32_t>(std::max(sx, 0)));
                        const std::uint32_t sh = std::min<std::uint32_t>(
                            static_cast<std::uint32_t>(std::max(on_screen->h, 0)),
                            target_h - static_cast<std::uint32_t>(std::max(sy, 0)));
                        if (sw == 0u || sh == 0u) {
                            return false;
                        }
                        wgpuRenderPassEncoderSetScissorRect(
                            p, static_cast<std::uint32_t>(std::max(sx, 0)),
                            static_cast<std::uint32_t>(std::max(sy, 0)), sw, sh);
                    } else {
                        wgpuRenderPassEncoderSetScissorRect(p, 0, 0, target_w, target_h);
                    }
                    return true;
                };
                // Interleave untested (shadow/Class::None) and depth-tested runs in exact
                // painter's order so shadows falling over earlier buildings darken them while
                // later buildings cleanly paint over earlier shadows.
                const std::uint32_t off_none = 0u;
                const std::uint32_t off_opaque = DirectObjects::kDepthSlot;
                const std::uint32_t off_alpha = DirectObjects::kDepthSlot * 2u;
                for (const auto& d : draws) {
                    if (!set_chunk_scissor(d.chunk)) {
                        continue;
                    }
                    wgpuRenderPassEncoderSetVertexBuffer(p, 0, d3.buf.get(), d.byte_offset,
                                                         WGPU_WHOLE_SIZE);
                    for (const auto& run : d.cached->runs) {
                        if (run.kind == DirectObjects::RunKind::Untested) {
                            wgpuRenderPassEncoderSetPipeline(p, d3.obj_pipe_none.get());
                            wgpuRenderPassEncoderSetBindGroup(p, 3, depth_bg, 1, &off_none);
                            wgpuRenderPassEncoderDraw(p, 6, run.count, 0, run.first);
                        } else {
                            wgpuRenderPassEncoderSetPipeline(p, d3.obj_pipe_opaque.get());
                            wgpuRenderPassEncoderSetBindGroup(p, 3, depth_bg, 1, &off_opaque);
                            wgpuRenderPassEncoderDraw(p, 6, run.count, 0, run.first);
                            wgpuRenderPassEncoderSetPipeline(p, d3.obj_pipe_alpha.get());
                            wgpuRenderPassEncoderSetBindGroup(p, 3, depth_bg, 1, &off_alpha);
                            wgpuRenderPassEncoderDraw(p, 6, run.count, 0, run.first);
                        }
                    }
                }
                wgpuRenderPassEncoderSetScissorRect(p, 0, 0, target_w, target_h);
            }
        }
        wgpuRenderPassEncoderEnd(p);
        wgpuRenderPassEncoderRelease(p);
    }

    struct DirectSceneBatches {
        std::array<std::uint32_t, 4> first{};
        std::array<std::uint32_t, 4> count{};
        std::uint32_t total = 0;
    };

    /// ADR 0007 Stage 3b/6: Ensures visible chunks' 64-byte MRT vertex caches exist and their
    /// static sprites are resident in `cb.residency` (BEFORE creating the frame command encoder,
    /// so atlas grows submit cleanly). Packs all visible chunks into 4 contiguous painter/depth
    /// buckets (`Flat`, `Untested`, `Upright`, `DepthOnly`) for <= 6 draw calls per viewport, and
    /// tracks per-island `island_lists_handle` shared_ptrs so 8x sim ticks only rebuild dirty chunks.
    void prepare_direct_scene_objects(const Scene& scene,
                                      std::span<const std::pair<int, int>> visible,
                                      std::size_t group, bool ships_in_chunks, bool bases,
                                      bool skip_anim, Rect view, bool force_redraw,
                                      DirectSceneBatches& out_batches, bool& need_redraw) {
        out_batches = {};
        auto& d3 = direct_objects;
        auto& out_bytes = d3.vbytes_scratch;
        out_bytes.b.clear();
        const std::uint8_t rot = active_rot_slot & 3u;
        const std::uint64_t ev_now = cb.residency->stats().evicted_frames;

        // Global invalidation on atlas grow/eviction or mode toggle (bases/ships/skip_anim).
        if (d3.sc_atlas != cb.atlas_view.get() || d3.sc_evictions != ev_now ||
            d3.sc_skip_anim != skip_anim || d3.sc_bases != bases || d3.sc_ships != ships_in_chunks) {
            d3.scene_chunks.clear();
            d3.sc_atlas = cb.atlas_view.get();
            d3.sc_evictions = ev_now;
            d3.sc_skip_anim = skip_anim;
            d3.sc_bases = bases;
            d3.sc_ships = ships_in_chunks;
            d3.vp.obj_valid = false;
        }

        // Per-rotation incremental invalidation using island_lists_handle shared_ptrs.
        const std::size_t n_isl = scene.islands.size();
        if (d3.sc_island_lists[rot].size() != n_isl || d3.sc_depth_test[rot] != scene.depth_test ||
            d3.sc_drape_roads[rot] != scene.drape_roads || d3.sc_lift[rot] != scene.lift ||
            d3.sc_shore_h[rot] != scene.shore_height) {
            for (auto it = d3.scene_chunks.begin(); it != d3.scene_chunks.end();) {
                it = (std::get<0>(it->first) == rot) ? d3.scene_chunks.erase(it) : std::next(it);
            }
            d3.sc_island_lists[rot].resize(n_isl);
            for (std::size_t i = 0; i < n_isl; ++i) {
                d3.sc_island_lists[rot][i] = scene.island_lists_handle(i);
            }
            d3.sc_depth_test[rot] = scene.depth_test;
            d3.sc_drape_roads[rot] = scene.drape_roads;
            d3.sc_lift[rot] = scene.lift;
            d3.sc_shore_h[rot] = scene.shore_height;
            d3.vp.obj_valid = false;
        } else {
            std::vector<std::size_t> dirty_islands;
            for (std::size_t i = 0; i < n_isl; ++i) {
                auto cur = scene.island_lists_handle(i);
                if (d3.sc_island_lists[rot][i].get() != cur.get()) {
                    d3.sc_island_lists[rot][i] = std::move(cur);
                    dirty_islands.push_back(i);
                }
            }
            if (!dirty_islands.empty()) {
                for (std::size_t g = 0; g < kGroups; ++g) {
                    for (const auto& p : scene.layouts[g]) {
                        if (std::find(dirty_islands.begin(), dirty_islands.end(), p.index) ==
                            dirty_islands.end()) {
                            continue;
                        }
                        if (g == d3.vp.obj_group && p.bounds.intersect(d3.vp.obj_view)) {
                            d3.vp.obj_valid = false;
                        }
                        for (auto it = d3.scene_chunks.begin(); it != d3.scene_chunks.end();) {
                            if (std::get<0>(it->first) == rot && std::get<1>(it->first) == g &&
                                chunk_rect(std::get<2>(it->first), std::get<3>(it->first))
                                    .intersect(p.bounds)
                                    .has_value()) {
                                it = d3.scene_chunks.erase(it);
                            } else {
                                ++it;
                            }
                        }
                    }
                }
            }
        }

        // Fast path: viewport objects MRT targets already match this exact view & island lists!
        auto& vp = d3.vp;
        if (!force_redraw && vp.obj_valid && vp.obj_group == group && vp.obj_view == view &&
            vp.obj_skip_anim == skip_anim && vp.obj_bases == bases &&
            vp.obj_ships == ships_in_chunks && vp.obj_depth_test == scene.depth_test &&
            vp.obj_drape_roads == scene.drape_roads && vp.obj_lift == scene.lift &&
            vp.obj_shore_h == scene.shore_height && vp.obj_atlas == cb.atlas_view.get() &&
            vp.obj_evictions == ev_now && vp.obj_rot == rot) {
            need_redraw = false;
            return;
        }
        need_redraw = true;

        auto build_chunk_entry = [&](const std::pair<int, int>& chunk,
                                     bool& atlas_changed) -> DirectObjects::SceneCachedChunk {
            DirectObjects::SceneCachedChunk entry;
            const Rect cr = chunk_rect(chunk.first, chunk.second);
            const ChunkDraws cd = scene.objects_draws(cr, group, ships_in_chunks, bases,
                                                      static_cast<std::uint32_t>(kChunk), nullptr,
                                                      skip_anim);
            if (cd.object_count() == 0u) {
                return entry;
            }
            const WGPUTextureView before_atlas = cb.atlas_view.get();
            const std::uint64_t before_ev = cb.residency->stats().evicted_frames;
            cb_resident(cd.frame_set, scene.frame_table, std::numeric_limits<std::uint64_t>::max());
            if (cb.atlas_view.get() != before_atlas ||
                cb.residency->stats().evicted_frames != before_ev) {
                atlas_changed = true;
            }
            std::array<Bytes, 4> b_out;
            for (std::size_t i = 0; i < cd.object_count(); ++i) {
                const ObjectRecord rec = cd.object(i);
                const auto pl = cb.residency->place(rec.frame);
                if (!pl) {
                    continue;
                }
                std::int32_t anchor_y = 0;
                const std::size_t fo = std::size_t{rec.frame} * kCbFrameU32;
                if (fo + 7 < cb.frame_cpu.size() && cb.frame_cpu[fo + 7] != 0u) {
                    anchor_y = static_cast<std::int32_t>(cb.frame_cpu[fo + 5]);
                } else if (const auto fd = scene.frame_table.get(rec.frame)) {
                    anchor_y = fd->header.anchor_y;
                }
                std::uint32_t keel_off = 0u;
                if (const auto kit = cb.keel_off.find(rec.frame); kit != cb.keel_off.end()) {
                    keel_off = kit->second;
                }
                // Bake 512x512 chunk bounds into per-instance clip rect so spanning sprites never
                // double-blend across chunk seams without needing per-chunk hardware scissor sets.
                std::int32_t cx0 = cr.x, cy0 = cr.y;
                std::int32_t cx1 = cr.x + cr.w, cy1 = cr.y + cr.h;
                if (rec.clip != kClipNone && rec.clip < cd.clips.size()) {
                    const Rect& cl = cd.clips[rec.clip];
                    cx0 = std::max(cx0, cl.x);
                    cy0 = std::max(cy0, cl.y);
                    cx1 = std::min(cx1, cl.x + cl.w);
                    cy1 = std::min(cy1, cl.y + cl.h);
                }
                if (cx0 >= cx1 || cy0 >= cy1) {
                    continue;
                }
                const bool is_depth_only = (rec.flags & object_flags::kDepthOnly) != 0u;
                const bool is_shadow = (rec.flags & object_flags::kShadow) != 0u;
                const auto cls = object_flags::depth_rule(rec.flags).cls;
                const bool untested = !scene.depth_test || is_shadow || cls == depth::Class::None;
                std::size_t bi = 0u;
                if (is_depth_only) {
                    bi = static_cast<std::size_t>(DirectObjects::SceneBucket::DepthOnly);
                } else if (untested) {
                    bi = static_cast<std::size_t>(DirectObjects::SceneBucket::Untested);
                } else if (cls == depth::Class::H) {
                    bi = static_cast<std::size_t>(DirectObjects::SceneBucket::Flat);
                } else {
                    bi = static_cast<std::size_t>(DirectObjects::SceneBucket::Upright);
                }
                Bytes& dst = b_out[bi];
                dst.i32(rec.x);
                dst.i32(rec.y);
                dst.i32(static_cast<std::int32_t>(pl->width));
                dst.i32(static_cast<std::int32_t>(pl->height));
                dst.u32(pl->x);
                dst.u32(pl->y);
                dst.u32(pl->layer);
                dst.u32(rec.flags);
                dst.i32(cx0);
                dst.i32(cy0);
                dst.i32(cx1);
                dst.i32(cy1);
                dst.i32(rec.depth);
                dst.i32(anchor_y);
                dst.i32(static_cast<std::int32_t>(keel_off));
                dst.i32(0);
                ++entry.bucket_counts[bi];
                ++entry.total;
            }
            for (std::size_t bi = 0; bi < 4u; ++bi) {
                entry.bucket_bytes[bi] = std::move(b_out[bi].b);
            }
            return entry;
        };

        // Populate any uncached visible chunk; if the residency atlas grew/evicted mid-pass,
        // invalidate stale cached placements once and re-pack visible chunks consistently.
        bool restarted = false;
        for (std::size_t vi = 0; vi < visible.size(); ++vi) {
            const auto& chunk = visible[vi];
            const DirectObjects::SceneChunkKey key{rot, group, chunk.first, chunk.second};
            auto it = d3.scene_chunks.find(key);
            if (it == d3.scene_chunks.end()) {
                bool atlas_changed = false;
                auto entry = build_chunk_entry(chunk, atlas_changed);
                if (atlas_changed && !restarted) {
                    restarted = true;
                    d3.scene_chunks.clear();
                    d3.sc_atlas = cb.atlas_view.get();
                    d3.sc_evictions = cb.residency->stats().evicted_frames;
                    vi = std::numeric_limits<std::size_t>::max(); // ++vi wraps to 0
                    continue;
                }
                it = d3.scene_chunks.emplace(key, DirectObjects::SceneChunkEntry{std::move(entry), 0})
                         .first;
            }
            it->second.last_used = ++d3.scene_chunk_seq;
        }
        // Pack all visible chunks' 4 buckets contiguously so MRT renders in <= 6 draw calls.
        std::size_t total_bytes = 0;
        for (const auto& chunk : visible) {
            const DirectObjects::SceneChunkKey key{rot, group, chunk.first, chunk.second};
            if (const auto it = d3.scene_chunks.find(key); it != d3.scene_chunks.end()) {
                total_bytes += std::size_t{it->second.data.total} * DirectObjects::kInst3a2Bytes;
            }
        }
        out_bytes.b.reserve(total_bytes);
        std::uint32_t cursor = 0u;
        for (std::size_t bi = 0; bi < 4u; ++bi) {
            out_batches.first[bi] = cursor;
            std::uint32_t cnt = 0u;
            for (const auto& chunk : visible) {
                const DirectObjects::SceneChunkKey key{rot, group, chunk.first, chunk.second};
                const auto it = d3.scene_chunks.find(key);
                if (it == d3.scene_chunks.end() || it->second.data.bucket_counts[bi] == 0u) {
                    continue;
                }
                const auto& bb = it->second.data.bucket_bytes[bi];
                out_bytes.b.insert(out_bytes.b.end(), bb.begin(), bb.end());
                cnt += it->second.data.bucket_counts[bi];
            }
            out_batches.count[bi] = cnt;
            cursor += cnt;
        }
        out_batches.total = cursor;

        // Bound vertex cache across all 4 rotations to 2048 chunks (~25-35 MB max).
        constexpr std::size_t kMaxSceneChunks = 2048u;
        while (d3.scene_chunks.size() > kMaxSceneChunks) {
            auto victim = d3.scene_chunks.begin();
            for (auto it = d3.scene_chunks.begin(); it != d3.scene_chunks.end(); ++it) {
                if (it->second.last_used < victim->second.last_used) {
                    victim = it;
                }
            }
            d3.scene_chunks.erase(victim);
        }
    }

    void encode_direct_objects_mrt(WGPUCommandEncoder enc, WGPUBindGroup terrain_frame_bind,
                                   const Scene& scene, std::size_t group, Rect view,
                                   std::uint32_t target_w, std::uint32_t target_h, bool bases,
                                   bool skip_anim, bool ships_in_chunks,
                                   const DirectSceneBatches& batches, std::size_t& draw_calls,
                                   std::size_t& bind_group_sets) {
        auto& d3 = direct_objects;
        auto& vp = d3.vp;
        ensure_direct_depth_target(under_size.first, under_size.second);

        const depth::Params dparams = depth::params(group, scene.lift);
        const depth::Origin org = depth::origin(dparams, 2 * std::int64_t{view.y});
        const std::int32_t lq8 =
            (scene.depth_test && scene.drape_roads) ? depth::lift_q8(group, scene.lift) : 0;
        const std::int32_t sea_h64 = static_cast<std::int32_t>(depth::sea_h64(scene.shore_height));
        const std::int32_t base_band =
            bases ? static_cast<std::int32_t>(kTile[group].h) * 6 / 10 : 0;
        const std::uint32_t keel_on = (bases && cb.keel_buf.get() != nullptr) ? 1u : 0u;

        std::vector<std::uint8_t> uslots(std::size_t{DirectObjects::kDepthSlot} * 4u, 0u);
        for (std::uint32_t ph = 0u; ph < 4u; ++ph) {
            Bytes u;
            u.i32(view.x);
            u.i32(view.y);
            u.i32(dparams.ca);
            u.i32(dparams.cb);
            u.i32(dparams.sv);
            u.i32(org.base);
            u.i32(org.frac);
            u.i32(dparams.sz_corr);
            u.u32(scene.depth_test ? 1u : 0u);
            u.u32(ph);
            u.i32(lq8);
            u.i32(sea_h64);
            u.i32(base_band);
            u.u32(keel_on);
            u.u32(0u);
            u.u32(0u);
            std::copy(u.b.begin(), u.b.end(),
                      uslots.begin() +
                          static_cast<std::ptrdiff_t>(std::size_t{ph} * DirectObjects::kDepthSlot));
        }
        wgpuQueueWriteBuffer(queue(), d3.depth_uniform.get(), 0, uslots.data(), uslots.size());
        const WGPUBindGroup depth_bg = direct_depth_bind();

        // Subpass A: initialize Depth32Float from terrain_v
        {
            WGPURenderPassDepthStencilAttachment dsa =
                WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
            dsa.view = d3.depth_view.get();
            dsa.depthLoadOp = WGPULoadOp_Clear;
            dsa.depthStoreOp = WGPUStoreOp_Store;
            dsa.depthClearValue = 1.0F;
            WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
            rpd.colorAttachmentCount = 0;
            rpd.colorAttachments = nullptr;
            rpd.depthStencilAttachment = &dsa;
            WGPURenderPassEncoder p = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
            wgpuRenderPassEncoderSetViewport(p, 0.0F, 0.0F, static_cast<float>(target_w),
                                             static_cast<float>(target_h), 0.0F, 1.0F);
            wgpuRenderPassEncoderSetScissorRect(p, 0, 0, target_w, target_h);
            wgpuRenderPassEncoderSetPipeline(p, d3.terrain_depth_pipe.get());
            wgpuRenderPassEncoderSetBindGroup(p, 0, terrain_frame_bind, 0, nullptr);
            wgpuRenderPassEncoderSetBindGroup(p, 1, empty_bind.get(), 0, nullptr);
            wgpuRenderPassEncoderSetBindGroup(p, 2, empty_bind.get(), 0, nullptr);
            const std::uint32_t off0 = 0u;
            wgpuRenderPassEncoderSetBindGroup(p, 3, depth_bg, 1, &off0);
            wgpuRenderPassEncoderDraw(p, 3, 1, 0, 0);
            ++draw_calls;
            bind_group_sets += 3;
            wgpuRenderPassEncoderEnd(p);
            wgpuRenderPassEncoderRelease(p);
        }

        // Subpass B: MRT render pass writing objects (RGBA8), obj_depth (R16Uint),
        // base (R8Uint, cleared to 255 = no contact), and submerged (R8Uint) in <= 6 draws.
        std::array<WGPURenderPassColorAttachment, 4> cas;
        cas[0] = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        cas[0].view = vp.objects_v.get();
        cas[0].loadOp = WGPULoadOp_Clear;
        cas[0].storeOp = WGPUStoreOp_Store;
        cas[0].clearValue = {0.0, 0.0, 0.0, 0.0};
        cas[1] = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        cas[1].view = obj_depth_v.get();
        cas[1].loadOp = WGPULoadOp_Clear;
        cas[1].storeOp = WGPUStoreOp_Store;
        cas[1].clearValue = {0.0, 0.0, 0.0, 0.0};
        cas[2] = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        cas[2].view = vp.base_v.get();
        cas[2].loadOp = WGPULoadOp_Clear;
        cas[2].storeOp = WGPUStoreOp_Store;
        cas[2].clearValue = {255.0, 0.0, 0.0, 0.0};
        cas[3] = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        cas[3].view = vp.submerged_v.get();
        cas[3].loadOp = WGPULoadOp_Clear;
        cas[3].storeOp = WGPUStoreOp_Store;
        cas[3].clearValue = {0.0, 0.0, 0.0, 0.0};

        WGPURenderPassDepthStencilAttachment dsa = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
        dsa.view = d3.depth_view.get();
        dsa.depthLoadOp = WGPULoadOp_Load;
        dsa.depthStoreOp = WGPUStoreOp_Store;
        WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        rpd.colorAttachmentCount = cas.size();
        rpd.colorAttachments = cas.data();
        rpd.depthStencilAttachment = &dsa;
        WGPURenderPassEncoder p = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
        wgpuRenderPassEncoderSetViewport(p, 0.0F, 0.0F, static_cast<float>(target_w),
                                         static_cast<float>(target_h), 0.0F, 1.0F);
        wgpuRenderPassEncoderSetScissorRect(p, 0, 0, target_w, target_h);

        if (batches.total > 0u) {
            const WGPUBindGroup direct_atlas = direct_atlas_bind();
            if (direct_atlas != nullptr) {
                write_direct_instances(d3.vbytes_scratch.b);
                wgpuRenderPassEncoderSetBindGroup(p, 0, terrain_frame_bind, 0, nullptr);
                wgpuRenderPassEncoderSetBindGroup(p, 1, empty_bind.get(), 0, nullptr);
                wgpuRenderPassEncoderSetBindGroup(p, 2, direct_atlas, 0, nullptr);
                wgpuRenderPassEncoderSetVertexBuffer(p, 0, d3.buf.get(), 0, WGPU_WHOLE_SIZE);
                bind_group_sets += 2;
                const std::uint32_t off_none = 0u;
                const std::uint32_t off_opaque = DirectObjects::kDepthSlot;
                const std::uint32_t off_alpha = DirectObjects::kDepthSlot * 2u;
                const std::uint32_t off_depth_only = DirectObjects::kDepthSlot * 3u;

                constexpr std::size_t kFlat =
                    static_cast<std::size_t>(DirectObjects::SceneBucket::Flat);
                constexpr std::size_t kUntested =
                    static_cast<std::size_t>(DirectObjects::SceneBucket::Untested);
                constexpr std::size_t kUpright =
                    static_cast<std::size_t>(DirectObjects::SceneBucket::Upright);
                constexpr std::size_t kDepthOnly =
                    static_cast<std::size_t>(DirectObjects::SceneBucket::DepthOnly);

                auto draw_depth_tested = [&](std::size_t bi) {
                    if (batches.count[bi] == 0u) {
                        return;
                    }
                    wgpuRenderPassEncoderSetPipeline(p, d3.obj_pipe_mrt_opaque.get());
                    wgpuRenderPassEncoderSetBindGroup(p, 3, depth_bg, 1, &off_opaque);
                    wgpuRenderPassEncoderDraw(p, 6, batches.count[bi], 0, batches.first[bi]);
                    wgpuRenderPassEncoderSetPipeline(p, d3.obj_pipe_mrt_alpha.get());
                    wgpuRenderPassEncoderSetBindGroup(p, 3, depth_bg, 1, &off_alpha);
                    wgpuRenderPassEncoderDraw(p, 6, batches.count[bi], 0, batches.first[bi]);
                    draw_calls += 2;
                    bind_group_sets += 2;
                };
                // 1. Flat decals/roads (Class::H) on terrain
                draw_depth_tested(kFlat);
                // 2. Shadows & Class::None (darkens ground + roads without bleeding onto roofs)
                if (batches.count[kUntested] > 0u) {
                    wgpuRenderPassEncoderSetPipeline(p, d3.obj_pipe_mrt_none.get());
                    wgpuRenderPassEncoderSetBindGroup(p, 3, depth_bg, 1, &off_none);
                    wgpuRenderPassEncoderDraw(p, 6, batches.count[kUntested], 0,
                                              batches.first[kUntested]);
                    ++draw_calls;
                    ++bind_group_sets;
                }
                // 3. Upright buildings/trees/walls (Class::Z / Class::V)
                draw_depth_tested(kUpright);
                // 4. Depth-only animated building roof occluders (kDepthOnly)
                if (batches.count[kDepthOnly] > 0u) {
                    wgpuRenderPassEncoderSetPipeline(p, d3.obj_pipe_mrt_depth_only.get());
                    wgpuRenderPassEncoderSetBindGroup(p, 3, depth_bg, 1, &off_depth_only);
                    wgpuRenderPassEncoderDraw(p, 6, batches.count[kDepthOnly], 0,
                                              batches.first[kDepthOnly]);
                    ++draw_calls;
                    ++bind_group_sets;
                }
            }
        }
        wgpuRenderPassEncoderEnd(p);
        wgpuRenderPassEncoderRelease(p);

        vp.obj_valid = true;
        vp.obj_group = group;
        vp.obj_view = view;
        vp.obj_skip_anim = skip_anim;
        vp.obj_bases = bases;
        vp.obj_ships = ships_in_chunks;
        vp.obj_depth_test = scene.depth_test;
        vp.obj_drape_roads = scene.drape_roads;
        vp.obj_lift = scene.lift;
        vp.obj_shore_h = scene.shore_height;
        vp.obj_atlas = cb.atlas_view.get();
        vp.obj_evictions = cb.residency->stats().evicted_frames;
        vp.obj_rot = active_rot_slot & 3u;
    }

    const Sea* current_sea() const {
        if (!sea_group) {
            return nullptr;
        }
        const auto it = seas.find(*sea_group);
        return it == seas.end() ? nullptr : &it->second;
    }

    void write_frame_uniform(Rect view, std::size_t group, std::uint64_t time_ms, WaterStyle style,
                             const Scene& scene, bool fluid_on, bool river_flow,
                             const ObjectsPatch* patch, std::uint64_t river_time_ms,
                             const Resample* direct = nullptr) {
        FrameUniform f;
        f.view = view;
        if (direct != nullptr) {
            f.view.w = static_cast<int>(direct->out_w);
            f.view.h = static_cast<int>(direct->out_h);
            f.grid_offset = {static_cast<float>(direct->offset_x),
                             static_cast<float>(direct->offset_y)};
            f.grid_step = static_cast<float>(1.0 / direct->scale);
        }
        if (const Sea* s = current_sea()) {
            std::size_t k0 = 0, k1 = 0;
            const std::size_t avail = std::max<std::size_t>(1U, std::min(s->steps, s->uploaded));
            std::tie(k0, k1, f.frac) = steps_at(avail, s->step_ms, time_ms);
            f.step0 = static_cast<std::uint32_t>(k0);
            f.step1 = static_cast<std::uint32_t>(k1);
            f.pattern_size = s->size;
            f.sea_smooth_layer = s->only_smoothed ? 0x40000000U // SEA_SMOOTHED_ONLY in gpu.wgsl
                                 : s->smoothed    ? static_cast<std::uint32_t>(s->steps)
                                                  : 0U;
            if (limits.smooth_original_sea) {
                f.sea_smooth_layer |= 0x80000000U; // SEA_SMOOTH_ORIGINAL in gpu.wgsl
            }
        }
        f.tile_w = static_cast<float>(levels->tile_w(group));
        f.tile_h = static_cast<float>(levels->tile_h(group));
        f.raise = static_cast<float>(levels->lift_scaled(scene.lift, kSeaLevel, 1, group));
        f.time_ms = static_cast<float>(time_ms % 3600000);
        f.river_time_ms = static_cast<float>(river_time_ms % 3600000);
        f.enhanced = style == WaterStyle::Enhanced;
        f.ship_water = limits.ship_waterline;
        f.objects_water = limits.object_waterline;
        f.river_flow = river_flow;
        f.river_lambda = sea::river_view(group, scene.lift, *levels).lambda;
        f.world_size = world_size;
        if (patch != nullptr) {
            f.patch_origin = {patch->rect.x, patch->rect.y};
            f.patch_size = {patch->rect.w, patch->rect.h};
        }
        // Fluid window: origin (world cells), size, on, cells per tile.
        if (fluid && fluid_on) {
            if (const auto w = fluid->window()) {
                // A new window starts the cross-fade from the analytic waves.
                const std::uint64_t now = fade_clock();
                if (fluid->window_serial() != fluid_seen_serial) {
                    fluid_seen_serial = fluid->window_serial();
                    // A window that carried the old waves over starts where they were: no fade
                    // from the analytic waves (owner playtest 2026-11-03: with several zoom notches
                    // the waves blinked off and on, one fade per switch).
                    const bool carried = fluid->resamples() != fluid_seen_resamples;
                    fluid_arrival =
                        carried ? (now >= limits.wave_fade_ms ? now - limits.wave_fade_ms : 0)
                                : now;
                }
                fluid_seen_resamples = fluid->resamples();
                f.fluid_fade =
                    limits.wave_fade_ms == 0 || now >= fluid_arrival + limits.wave_fade_ms
                        ? 1.0F
                        : static_cast<float>(
                              static_cast<double>(now - std::min(now, fluid_arrival)) /
                              static_cast<double>(limits.wave_fade_ms));
                f.fluid_origin = {static_cast<std::int32_t>(w->origin.first),
                                  static_cast<std::int32_t>(w->origin.second)};
                f.fluid_size = static_cast<std::int32_t>(w->size);
                f.fluid_on = true;
                f.fluid_cpt = static_cast<float>(w->cells_per_tile);
            }
        }
        fluid_fade_drawn = f.fluid_fade;
        const auto u = frame_uniform_bytes(f);
        wgpuQueueWriteBuffer(queue(), frame_uniform.get(), 0, u.data(), u.size());
    }

    // Collect only completed hydraulic fields. A cold camera jump must never wait
    // on an island solve. A coherent snapshot drives both waves and visible dye.
    void prepare_rivers(const Scene& scene, Rect view, std::size_t group, bool enabled,
                        std::span<cascade::Marker> falls) {
        river_sources.clear();
        outlets.clear();
        use_dynamics = false;
        if (!enabled || !limits.wave_simulation || group >= kGroups) {
            return;
        }
        const float tw = static_cast<float>(levels->tile_w(group));
        const float th = static_cast<float>(levels->tile_h(group));
        const float lift = static_cast<float>(levels->lift_scaled(scene.lift, kSeaLevel, 1, group));
        const float half = 0.5F * (static_cast<float>(view.w) / tw + static_cast<float>(view.h) / th);
        const auto [cx, cy] =
            screen_tile(static_cast<float>(view.x) + 0.5F * static_cast<float>(view.w),
                        static_cast<float>(view.y) + 0.5F * static_cast<float>(view.h) + lift, tw,
                        th);
        const float margin = half + 14.0F;
        river_view = {cx - half, cy - half, cx + half, cy + half};
        for (std::size_t i = 0; i < scene.islands.size(); ++i) {
            const auto& island = scene.islands[i];
            const float ox = static_cast<float>(island.x), oy = static_cast<float>(island.y);
            if (ox > cx + margin || oy > cy + margin || ox + island.width < cx - margin ||
                oy + island.height < cy - margin || !scene.has_river(i) || !scene.river_flow_done(i)) {
                continue;
            }
            const auto result = scene.river_flow(i, false);
            if (!result.flow) {
                continue;
            }
            if (group < 2 && quality != RiverQuality::Low) {
                river_sources.push_back({result.flow, island.x, island.y});
            }
            const auto first = outlets.size();
            for (auto o : result.flow->outlets()) {
                o.x += ox;
                o.y += oy;
                if (std::abs(o.x - cx) <= margin && std::abs(o.y - cy) <= margin &&
                    o.discharge > 0.00001F && o.speed > 0.0F) {
                    outlets.push_back(o);
                }
            }
            if (outlets.size() > first) {
                auto remaining = std::span{outlets}.subspan(first);
                for (auto& marker : falls) {
                    if (auto* jet = cascade::couple(marker, *result.flow, ox, oy,
                                                    remaining, group, scene.lift)) {
                        std::swap(*jet, remaining.back());
                        remaining = remaining.first(remaining.size() - 1);
                    }
                }
            }
        }
        // In a dense delta retain stronger sources first in the bounded GPU tables.
        std::sort(outlets.begin(), outlets.end(), [](const auto& a, const auto& b) {
            return a.discharge > b.discharge;
        });
    }

    RiverDynamicsView river_view{};

    // Sample the sea after its update, including any resample or origin shift.
    void refine_rivers(WGPUCommandEncoder enc, std::uint64_t time_ms, bool fluid_on, bool timed) {
        if (dynamics) {
            RiverTide tide;
            if (fluid_on && fluid && !outlets.empty()) {
                if (const auto w = fluid->window()) {
                    tide = {fluid->state_view(), fluid->depth_view(),
                            static_cast<float>(w->origin.first), static_cast<float>(w->origin.second),
                            static_cast<float>(w->size), static_cast<float>(w->cells_per_tile)};
                }
            }
            if (dynamics->encode(enc, river_sources, river_view, time_ms,
                                 timed ? ts_writes(TimedPass::River) : nullptr, tide) && timed) {
                ts_mark(TimedPass::River);
            }
            use_dynamics = !river_sources.empty() && dynamics->buffer() != nullptr;
        }
    }

    /// Brings the wave simulation to `time_ms` for `view` (enhanced water),
    /// recording its steps into `enc`; false if it cannot run.
    /// With `stamps`, the simulation's compute pass writes them and is marked as
    /// timed (TimedPass::Fluid) when a step was due. `scale` is the screen pixels per
    /// pixel of `view` (the resample's scale, 1 without one): the window's cells per
    /// tile are bounded by the cells per screen pixel (fluid_cells_cap); false (the
    /// analytic waves) where even one cell per tile is above the bound.
    bool update_fluid(WGPUCommandEncoder enc, const Scene& scene, Rect view, std::size_t group,
                      std::uint64_t time_ms, double scale, const WGPUPassTimestampWrites* stamps) {
        if (!fluid && !fluid_failed) {
            auto made = FluidGpu::create(*ref, fluid::FluidConfig{});
            if (made) {
                fluid.emplace(std::move(made).value());
                fluid->set_background(limits.background_fluid);
            } else {
                std::fprintf(stderr, "wave simulation unavailable: %s\n", made.error().c_str());
                fluid_failed = true;
            }
        }
        if (!fluid) {
            return false;
        }
        const float tw = static_cast<float>(levels->tile_w(group));
        const float th = static_cast<float>(levels->tile_h(group));
        // ZoomLevels' lift: a derived group has no kTile entry (Lift::scaled is for built ones).
        const float raise =
            static_cast<float>(levels->lift_scaled(scene.lift, kSeaLevel, 1, group));
        const float px = static_cast<float>(view.x) + static_cast<float>(view.w) / 2.0F;
        const float py = static_cast<float>(view.y) + static_cast<float>(view.h) / 2.0F + raise;
        const std::pair<float, float> centre = screen_tile(px, py, tw, th);
        const unsigned hw = std::thread::hardware_concurrency();
        const std::size_t threads = hw > 0 ? hw : 4;
        // The depth function is copied into the background preparation of a new window
        // (GpuLimits::background_fluid), which can run past this frame: it holds the frame's
        // owning handle when there is one, so a generation released meanwhile stays alive until
        // the preparation ends. A borrowed scene is kept alive by the caller (render's contract).
        fluid::DepthFn depth;
        if (frame_scene) {
            depth = [owner = frame_scene](float x, float y) { return owner->fluid_depth(x, y); };
        } else {
            depth = [&scene](float x, float y) { return scene.fluid_depth(x, y); };
        }
        const float span = static_cast<float>(view.w) / tw + static_cast<float>(view.h) / th;
        const auto current = fluid->window();
        const double tile_px = levels->tile_w(group) * scale;
        // ADR 0007 Decision 5 (world-space zoom-invariant water): keep a uniform cells_per_tile
        // across all built zoom groups (group 2's 4 cells/tile stays under 0.25 cells/px at
        // groups 0, 1, and 2), preventing wave-window resets and resamples when zooming.
        const std::size_t cells_group = (limits.world_space_fluid || limits.direct_render)
                                            ? (kGroups - 1)
                                            : std::min(group, kGroups - 1);
        std::uint32_t cpt =
            fluid::bounded_cells_per_tile(fluid->config(), cells_group, tile_px, fluid_cells_cap,
                                          current ? current->cells_per_tile : 0U);
        // Off (even one cell per tile is above the bound) and back on: on again only with
        // the hysteresis' room to spare (the bound checked on tiles kCellsHysteresis as
        // wide), so a zoom resting at the threshold does not flip; and with a new window,
        // so the waves fade in again instead of resuming a stale state.
        if (fluid_off && cpt != 0 &&
            fluid::bounded_cells_per_tile(fluid->config(), cells_group,
                                          tile_px * fluid::kCellsHysteresis,
                                          fluid_cells_cap) == 0) {
            cpt = 0;
        }
        if (cpt == 0) {
            fluid_off = true;
            return false;
        }
        if (fluid_off) {
            fluid_off = false;
            fluid->drop_window();
        }
        fluid->set_ships(wakes);
        fluid->set_outlets(outlets);
        fluid_centre = centre;
        if (fluid->update(enc, cells_group, centre, span, time_ms, depth, threads, cpt, stamps) &&
            stamps != nullptr) {
            ts_mark(TimedPass::Fluid);
        }
        return true;
    }

    /// Creates the query set and buffers of the timed passes on first use;
    /// false when the device has no timestamp queries.
    bool ensure_timestamps() {
        if (!timestamps) {
            return false;
        }
        if (!ts_set) {
            WGPUQuerySetDescriptor qd = WGPU_QUERY_SET_DESCRIPTOR_INIT;
            qd.label = sv("timestamps");
            qd.type = WGPUQueryType_Timestamp;
            qd.count = static_cast<std::uint32_t>(2 * kTimedPasses);
            ts_set = QuerySet(wgpuDeviceCreateQuerySet(dev(), &qd));
            ts_resolve = make_buffer(dev(), "timestamps", kTimestampSlot * kTimedPasses,
                                     WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc);
            ts_read = make_buffer(dev(), "timestamps read", kTimestampSlot * kTimedPasses,
                                  WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead);
            for (std::size_t i = 0; i < kTimedPasses; ++i) {
                ts_pass[i] = WGPU_PASS_TIMESTAMP_WRITES_INIT;
                ts_pass[i].querySet = ts_set.get();
                ts_pass[i].beginningOfPassWriteIndex = static_cast<std::uint32_t>(2 * i);
                ts_pass[i].endOfPassWriteIndex = static_cast<std::uint32_t>(2 * i + 1);
            }
        }
        return static_cast<bool>(ts_set);
    }

    /// Starts a timed recording: no pass has written ticks yet.
    void ts_start() { ts_ran.clear(); }
    /// The timestamp writes of pass `p`; the caller marks it with ts_mark once the
    /// pass is recorded (a pass that is not recorded writes nothing).
    const WGPUPassTimestampWrites* ts_writes(TimedPass p) const {
        return &ts_pass[static_cast<std::size_t>(p)];
    }
    void ts_mark(TimedPass p) { ts_ran.push_back(p); }

    /// After the timed passes: resolves the ticks of every pass that wrote them
    /// (ts_ran; only ticks that were written can be resolved) into its slot and
    /// copies them to the read-back buffer.
    void resolve_timestamps(WGPUCommandEncoder enc) {
        for (const TimedPass p : ts_ran) {
            const auto i = static_cast<std::uint32_t>(p);
            wgpuCommandEncoderResolveQuerySet(enc, ts_set.get(), 2 * i, 2, ts_resolve.get(),
                                              kTimestampSlot * i);
        }
        wgpuCommandEncoderCopyBufferToBuffer(enc, ts_resolve.get(), 0, ts_read.get(), 0,
                                             kTimestampSlot * kTimedPasses);
        ts_recorded = !ts_ran.empty();
    }

    /// The duration (ms) of the last timed sea pass (Sea and Objects together); waits
    /// for the GPU. Sets last_frame_ms and last_passes.
    std::optional<double> read_timestamps() {
        if (!ts_recorded || !ts_read) {
            return std::nullopt;
        }
        ts_recorded = false;
        wait_idle(ref->instance.get(), dev(), queue());
        last_frame_ms.reset();
        last_passes.reset();
        const char* trace_env = std::getenv("ANNO_GPU_TIMESTAMP_TRACE");
        const bool trace = trace_env != nullptr && std::strcmp(trace_env, "1") == 0;
        const auto pass_name = [](TimedPass p) {
            switch (p) {
            case TimedPass::River:
                return "river";
            case TimedPass::Fluid:
                return "fluid";
            case TimedPass::Terrain:
                return "terrain";
            case TimedPass::Under:
                return "under";
            case TimedPass::Sea:
                return "sea";
            case TimedPass::Objects:
                return "objects";
            case TimedPass::Resample:
                return "resample";
            }
            return "unknown";
        };
        const auto trace_map_failure = [&](const char* detail) {
            if (trace) {
                for (const TimedPass p : ts_ran) {
                    std::fprintf(stderr,
                                 "GPU_TIMESTAMP pass=%s begin=unavailable end=unavailable "
                                 "period_ns=%.9g rule=map_failed detail=%s\n",
                                 pass_name(p), static_cast<double>(timestamp_period_ns), detail);
                }
            }
        };
        const std::uint64_t bytes = kTimestampSlot * kTimedPasses;
        if (!map_read(ref->instance.get(), dev(), ts_read.get(), bytes)) {
            trace_map_failure("map_read");
            return std::nullopt;
        }
        const auto* t = static_cast<const std::uint64_t*>(
            wgpuBufferGetConstMappedRange(ts_read.get(), 0, bytes));
        if (t == nullptr) {
            trace_map_failure("mapped_range");
            wgpuBufferUnmap(ts_read.get());
            return std::nullopt;
        }
        // A reading of seconds is a counter that wrapped or a driver that gave a wrong tick
        // (seen on an integrated adapter: 1.2e8 ms): no reading.
        constexpr double kMaxFrameMs = 10000.0;
        // Equal ticks are no reading either: a driver that ignores the writes leaves the
        // slots equal, and a pass of 0 ms must never read as free (measure_river_cost then
        // falls back to the wall clock).
        auto span_ms = [&](const char* name, std::uint64_t a,
                           std::uint64_t b) -> std::optional<double> {
            const double ms =
                b > a ? static_cast<double>(b - a) * static_cast<double>(timestamp_period_ns) * 1e-6
                      : 0.0;
            const char* rule = b == a             ? "equal_ticks"
                               : b < a            ? "end_before_begin"
                               : ms < kMaxFrameMs ? "ok"
                                                  : "over_10_s";
            if (trace) {
                std::fprintf(stderr,
                             "GPU_TIMESTAMP pass=%s begin=%llu end=%llu period_ns=%.9g "
                             "rule=%s\n",
                             name, static_cast<unsigned long long>(a),
                             static_cast<unsigned long long>(b),
                             static_cast<double>(timestamp_period_ns), rule);
            }
            return b > a && ms < kMaxFrameMs ? std::optional<double>(ms) : std::nullopt;
        };
        constexpr std::size_t kTicksPerSlot = kTimestampSlot / 8;
        auto begin_tick = [&](TimedPass p) {
            return t[static_cast<std::size_t>(p) * kTicksPerSlot];
        };
        auto end_tick = [&](TimedPass p) {
            return t[static_cast<std::size_t>(p) * kTicksPerSlot + 1];
        };
        GpuPassTimes passes;
        for (const TimedPass p : ts_ran) {
            const auto ms = span_ms(pass_name(p), begin_tick(p), end_tick(p));
            switch (p) {
            case TimedPass::River:
            case TimedPass::Fluid:
                if (ms) {
                    passes.fluid = passes.fluid.value_or(0.0) + *ms;
                }
                break;
            case TimedPass::Terrain:
                passes.terrain = ms;
                break;
            case TimedPass::Under:
                passes.under = ms;
                break;
            case TimedPass::Sea:
                passes.sea = ms;
                break;
            case TimedPass::Objects:
                passes.objects = ms;
                break;
            case TimedPass::Resample:
                passes.resample = ms;
                break;
            }
        }
        if (!ts_ran.empty()) {
            passes.frame = span_ms("frame", begin_tick(ts_ran.front()), end_tick(ts_ran.back()));
        }
        // The sea pass as it was before the split: from the sea's start to the objects' end.
        std::optional<double> sea = passes.sea;
        if (passes.sea && passes.objects) {
            sea = span_ms("sea_objects", begin_tick(TimedPass::Sea), end_tick(TimedPass::Objects));
        }
        last_frame_ms = passes.frame;
        last_passes = passes;
        wgpuBufferUnmap(ts_read.get());
        return sea;
    }

    WGPUBindGroup frame_bind_cached(WGPUTextureView under, WGPUTextureView terrain,
                                    WGPUTextureView obj_depth = nullptr) {
        const Sea* s = current_sea();
        const WGPUTextureView u_view = under != nullptr ? under : dummy_color.second.get();
        const WGPUTextureView sprite = s != nullptr ? s->sprite_v.get() : dummy_array.second.get();
        const WGPUTextureView filled = s != nullptr ? s->filled_v.get() : dummy_array.second.get();
        const WGPUTextureView t_view = terrain != nullptr ? terrain : dummy_terrain.second.get();
        const WGPUTextureView f_state = fluid ? fluid->state_view() : dummy_fluid.second.get();
        const WGPUTextureView f_depth = fluid ? fluid->depth_view() : dummy_depth.second.get();
        const WGPUBuffer dyn_buf = use_dynamics ? dynamics->buffer() : dry_river.get();
        const WGPUTextureView od_view =
            obj_depth != nullptr ? obj_depth : dummy_obj_depth.second.get();
        const FrameBindKey key{frame_uniform.get(), u_view, sprite, filled, t_view,
                               f_state, f_depth, river_uniform.get(), dyn_buf, od_view,
                               under_gen, sea_gen};
        const std::size_t slot_idx =
            under != nullptr ? 1u : (terrain != nullptr ? 2u : 0u);
        auto& slot = frame_bind_cache[slot_idx];
        if (!slot.bind || !(slot.key == key)) {
            const std::array entries = {
                buffer_entry(0, key.frame_u, kFrameUniformBytes),
                view_entry(1, key.under),
                view_entry(2, key.sprite),
                view_entry(3, key.filled),
                view_entry(4, key.terrain),
                view_entry(5, key.fluid_state),
                view_entry(6, key.fluid_depth),
                buffer_entry(kRiverParamsBinding, key.river_u, kRiverParamsBytes),
                buffer_entry(9, key.dyn_buf, WGPU_WHOLE_SIZE),
                view_entry(kObjDepthViewBinding, key.obj_depth),
            };
            WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
            desc.label = sv("frame");
            desc.layout = frame_layout.get();
            desc.entryCount = entries.size();
            desc.entries = entries.data();
            slot.bind = BindGroup(wgpuDeviceCreateBindGroup(dev(), &desc));
            slot.key = key;
        }
        return slot.bind.get();
    }

    WGPUBindGroup patch_frame_bind_cached() {
        const Sea* s = current_sea();
        const WGPUTextureView u_view = under_v ? under_v.get() : dummy_color.second.get();
        const WGPUTextureView sprite = s != nullptr ? s->sprite_v.get() : dummy_array.second.get();
        const WGPUBuffer dyn_buf = use_dynamics ? dynamics->buffer() : dry_river.get();
        const PatchFrameBindKey key{frame_uniform.get(), u_view, sprite, river_uniform.get(),
                                    dyn_buf, under_gen, sea_gen};
        if (!patch_frame_bind_cache.bind || !(patch_frame_bind_cache.key == key)) {
            const std::array entries = {
                buffer_entry(0, key.frame_u, kFrameUniformBytes),
                view_entry(1, key.under),
                view_entry(2, key.sprite),
                buffer_entry(kRiverParamsBinding, key.river_u, kRiverParamsBytes),
                buffer_entry(9, key.dyn_buf, WGPU_WHOLE_SIZE),
            };
            WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
            desc.label = sv("patch-frame");
            desc.layout = patch_frame_layout.get();
            desc.entryCount = entries.size();
            desc.entries = entries.data();
            patch_frame_bind_cache.bind = BindGroup(wgpuDeviceCreateBindGroup(dev(), &desc));
            patch_frame_bind_cache.key = key;
        }
        return patch_frame_bind_cache.bind.get();
    }

    /// The two baked pictures at the size of the current pattern.
    void ensure_baked(std::pair<int, int> size) {
        if (baked_size == size) {
            return;
        }
        const auto w = static_cast<std::uint32_t>(size.first),
                   h = static_cast<std::uint32_t>(size.second);
        const auto usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
        baked_sprite_t =
            make_texture(dev(), "baked sea", WGPUTextureFormat_RGBA8Unorm, w, h, 1, usage);
        baked_filled_t =
            make_texture(dev(), "baked sea", WGPUTextureFormat_RGBA8Unorm, w, h, 1, usage);
        baked_sprite_v = make_view(baked_sprite_t.get(), false);
        baked_filled_v = make_view(baked_filled_t.get(), false);
        WGPUBindGroupEntry smp = WGPU_BIND_GROUP_ENTRY_INIT;
        smp.binding = 14;
        smp.sampler = sea_baked_sampler.get();
        const std::array entries = {view_entry(12, baked_sprite_v.get()),
                                    view_entry(13, baked_filled_v.get()), smp};
        WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        bd.label = sv("baked sea");
        bd.layout = sea_baked_layout.get();
        bd.entryCount = entries.size();
        bd.entries = entries.data();
        sea_baked_bind = BindGroup(wgpuDeviceCreateBindGroup(dev(), &bd));
        baked_size = size;
        baked_from = nullptr;
    }

    WGPUBindGroup scale_fast_bind_cached() {
        CachedScaleBind& c = scale_fast_bind_cache;
        if (!c.bind || c.uniform != scale_uniform.get() || c.scene != scene_v.get()) {
            WGPUBindGroupEntry smp = WGPU_BIND_GROUP_ENTRY_INIT;
            smp.binding = 2;
            smp.sampler = scale_sampler.get();
            const std::array entries = {buffer_entry(0, scale_uniform.get(), kScaleBytes),
                                        view_entry(1, scene_v.get()), smp};
            WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
            bd.label = sv("scale fast");
            bd.layout = scale_fast_layout.get();
            bd.entryCount = entries.size();
            bd.entries = entries.data();
            c.bind = BindGroup(wgpuDeviceCreateBindGroup(dev(), &bd));
            c.uniform = scale_uniform.get();
            c.scene = scene_v.get();
        }
        return c.bind.get();
    }

    WGPUBindGroup scale_bind_cached() {
        if (!scale_bind_cache.bind || scale_bind_cache.uniform != scale_uniform.get() ||
            scale_bind_cache.scene != scene_v.get() || scale_bind_cache.scene_gen != scene_gen) {
            const std::array entries = {buffer_entry(0, scale_uniform.get(), kScaleBytes),
                                        view_entry(1, scene_v.get())};
            WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
            bd.label = sv("scale");
            bd.layout = scale_layout.get();
            bd.entryCount = entries.size();
            bd.entries = entries.data();
            scale_bind_cache.bind = BindGroup(wgpuDeviceCreateBindGroup(dev(), &bd));
            scale_bind_cache.uniform = scale_uniform.get();
            scale_bind_cache.scene = scene_v.get();
            scale_bind_cache.scene_gen = scene_gen;
        }
        return scale_bind_cache.bind.get();
    }

    void ensure_patch_gpu(const ObjectsPatch& patch) {
        const auto pw = static_cast<std::uint32_t>(patch.rect.w);
        const auto ph = static_cast<std::uint32_t>(patch.rect.h);
        const std::size_t n = std::size_t{pw} * ph;
        const bool has_base = patch.base.size() == n;
        const bool has_sub = patch.submerged.size() == n;
        patch_has_obj_depth = patch.obj_depth.size() == n;
        const bool need_upload = patch.serial == 0 || patch.serial != patch_serial || !patch_bind;
        bool rebind = !patch_bind;
        if (!patch_objects_t || patch_tex_w < pw || patch_tex_h < ph) {
            const std::uint32_t alloc_w = std::max(pw, patch_tex_w);
            const std::uint32_t alloc_h = std::max(ph, patch_tex_h);
            constexpr WGPUTextureUsage kUsage =
                WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
            patch_objects_t = make_texture(dev(), "patch-objects", WGPUTextureFormat_RGBA8Unorm,
                                           alloc_w, alloc_h, 1, kUsage);
            patch_objects_v = make_view(patch_objects_t.get(), false);
            patch_base_t = make_texture(dev(), "patch-base", WGPUTextureFormat_R8Uint, alloc_w,
                                        alloc_h, 1, kUsage);
            patch_base_v = make_view(patch_base_t.get(), false);
            patch_submerged_t = make_texture(dev(), "patch-sub", WGPUTextureFormat_R8Uint, alloc_w,
                                             alloc_h, 1, kUsage);
            patch_submerged_v = make_view(patch_submerged_t.get(), false);
            patch_obj_depth_t = make_texture(dev(), "patch-obj-depth", kTerrainFormat, alloc_w,
                                             alloc_h, 1, kUsage);
            patch_obj_depth_v = make_view(patch_obj_depth_t.get(), false);
            patch_tex_w = alloc_w;
            patch_tex_h = alloc_h;
            rebind = true;
        }
        if (has_base != patch_has_base || has_sub != patch_has_submerged) {
            rebind = true;
        }
        if (rebind) {
            const std::array entries = {
                buffer_entry(2, patch_uniform.get(), kPatchUniformBytes),
                view_entry(3, patch_objects_v.get()),
                view_entry(4, has_base ? patch_base_v.get() : dummy_base.second.get()),
                view_entry(5, has_sub ? patch_submerged_v.get() : dummy_base.second.get()),
            };
            WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
            desc.label = sv("patch");
            desc.layout = patch_layout.get();
            desc.entryCount = entries.size();
            desc.entries = entries.data();
            patch_bind = BindGroup(wgpuDeviceCreateBindGroup(dev(), &desc));
            patch_has_base = has_base;
            patch_has_submerged = has_sub;
            const std::array depth_entries = {
                buffer_entry(2, patch_uniform.get(), kPatchUniformBytes),
                view_entry(6, patch_obj_depth_v.get()),
            };
            desc.label = sv("patch depth");
            desc.layout = patch_depth_layout.get();
            desc.entryCount = depth_entries.size();
            desc.entries = depth_entries.data();
            patch_depth_bind = BindGroup(wgpuDeviceCreateBindGroup(dev(), &desc));
        }
        // Always rewrite the tiny uniform (origin may shift, or cached serial restored after
        // blink).
        Bytes u;
        u.i32(patch.rect.x);
        u.i32(patch.rect.y);
        u.i32(patch.rect.w);
        u.i32(patch.rect.h);
        u.u32(has_base ? 1U : 0U);
        u.u32(has_sub ? 1U : 0U);
        u.u32(0);
        u.u32(0);
        wgpuQueueWriteBuffer(queue(), patch_uniform.get(), 0, u.b.data(), u.b.size());
        if (need_upload || rebind) {
            write_layer(queue(), patch_objects_t.get(), 0, 0, 0, pw, ph, 4, patch.objects.data(),
                        patch.objects.size() * 4);
            if (has_base) {
                write_layer(queue(), patch_base_t.get(), 0, 0, 0, pw, ph, 1, patch.base.data(),
                            patch.base.size());
            }
            if (has_sub) {
                write_layer(queue(), patch_submerged_t.get(), 0, 0, 0, pw, ph, 1,
                            patch.submerged.data(), patch.submerged.size());
            }
            if (patch_has_obj_depth) {
                write_layer(queue(), patch_obj_depth_t.get(), 0, 0, 0, pw, ph, 2,
                            patch.obj_depth.data(), patch.obj_depth.size() * 2);
            }
            patch_serial = patch.serial;
        }
    }

    /// compile_in_background. The last member: its thread uses the others, so it is waited for
    /// before they go.
    std::future<void> background;
};

namespace {

/// A render pass into `view`, cleared to `clear` (or, with `load`, drawing over what
/// the view holds).
WGPURenderPassEncoder begin(WGPUCommandEncoder enc, WGPUTextureView view, WGPUColor clear,
                            const WGPUPassTimestampWrites* timestamps = nullptr,
                            bool load = false) {
    WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    ca.view = view;
    ca.loadOp = load ? WGPULoadOp_Load : WGPULoadOp_Clear;
    ca.storeOp = WGPUStoreOp_Store;
    ca.clearValue = clear;
    WGPURenderPassDescriptor desc = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    desc.colorAttachmentCount = 1;
    desc.colorAttachments = &ca;
    desc.timestampWrites = timestamps;
    return wgpuCommandEncoderBeginRenderPass(enc, &desc);
}

} // namespace

/// Makes the pipelines of the interface alone (`ui`: all a menu needs) and those of the map
/// (`world`); returns when they are ready.
void GpuFrame::Impl::compile_pipelines(bool ui, bool world) {
    Impl& m = *this;
    const WGPUDevice d = dev();
    WGPUBlendState alpha{};
    alpha.color = {WGPUBlendOperation_Add, WGPUBlendFactor_SrcAlpha,
                   WGPUBlendFactor_OneMinusSrcAlpha};
    alpha.alpha = {WGPUBlendOperation_Add, WGPUBlendFactor_One, WGPUBlendFactor_OneMinusSrcAlpha};
    const std::array attrs = {
        WGPUVertexAttribute{nullptr, WGPUVertexFormat_Sint32x2, 0, 0},
        WGPUVertexAttribute{nullptr, WGPUVertexFormat_Uint32x2, 8, 1},
        WGPUVertexAttribute{nullptr, WGPUVertexFormat_Uint32x2, 16, 2},
        WGPUVertexAttribute{nullptr, WGPUVertexFormat_Uint32x2, 24, 3},
    };
    WGPUVertexBufferLayout vbl = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
    vbl.stepMode = WGPUVertexStepMode_Instance;
    vbl.arrayStride = kInstanceBytes;
    vbl.attributeCount = attrs.size();
    vbl.attributes = attrs.data();
    // The driver compiles each pipeline on its first start after an update (seconds in all), so
    // they are made side by side.
    std::vector<std::future<void>> compiling;
    const auto compile = [&](auto make) {
        compiling.push_back(std::async(std::launch::async, std::move(make)));
    };
    if (ui) {
        // Alpha-blended (the CPU path's own straight-alpha convention, gpu.wgsl's ui_overlay_fs):
        // reuses scale_vs's full-screen triangle, never clears, draws over whatever is already there.
        compile([&] {
            m.ui_overlay_pipe = m.pipeline("ui overlay", m.ui_overlay_pl.get(), "scale_vs",
                                           "ui_overlay_fs", nullptr, 0, format, &alpha);
        });
        compile([&] {
            m.ui_scaled_pipe = m.pipeline("ui overlay scaled", m.scale_pl.get(), "scale_vs",
                                          "ui_scaled_fs", nullptr, 0, format, &alpha);
        });
    }
    if (!world) {
        return; // the futures wait for their threads
    }
    // Ground and sea are opaque; their variants for a chunk fading in blend by
    // the draw's opacity (piece.transparent) over what it replaces. Only the
    // fading draws use them: blending every draw would add two full-screen
    // read-modify-write passes for a few chunks a second.
    compile([&] {
        m.ground_pipe = m.pipeline("ground", m.chunk_pl.get(), "chunk_vs", "ground_fs", nullptr, 0,
                                   format, nullptr);
    });
    compile([&] {
        m.ground_fade_pipe = m.pipeline("ground fade", m.chunk_pl.get(), "chunk_vs", "ground_fs",
                                        nullptr, 0, format, &alpha);
    });
    compile([&] {
        // Two R16Uint targets: terrain height (location 0) and upright static object depth
        // (location 1).
        std::array<WGPUColorTargetState, 2> ct;
        for (std::size_t i = 0; i < ct.size(); ++i) {
            ct[i] = WGPU_COLOR_TARGET_STATE_INIT;
            ct[i].format = kTerrainFormat;
            ct[i].writeMask = WGPUColorWriteMask_All;
        }
        WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
        frag.module = m.module.get();
        frag.entryPoint = sv("terrain_fs");
        frag.targetCount = ct.size();
        frag.targets = ct.data();
        WGPURenderPipelineDescriptor rdesc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        rdesc.label = sv("terrain");
        rdesc.layout = m.chunk_pl.get();
        rdesc.vertex.module = m.module.get();
        rdesc.vertex.entryPoint = sv("chunk_vs");
        rdesc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
        rdesc.multisample.count = 1;
        rdesc.multisample.mask = 0xFFFFFFFFU;
        rdesc.fragment = &frag;
        m.terrain_pipe = RenderPipeline(wgpuDeviceCreateRenderPipeline(d, &rdesc));
        // The ghost patch's obj_depth over the chunks' (terrain target left untouched).
        ct[0].writeMask = WGPUColorWriteMask_None;
        frag.entryPoint = sv("patch_depth_fs");
        rdesc.label = sv("patch depth");
        rdesc.layout = m.patch_depth_pl.get();
        rdesc.vertex.entryPoint = sv("patch_vs");
        m.patch_depth_pipe = RenderPipeline(wgpuDeviceCreateRenderPipeline(d, &rdesc));
    });
    compile([&] {
        m.sea_pipe =
            m.pipeline("sea", m.chunk_pl.get(), "chunk_vs", "sea_fs", nullptr, 0, format, nullptr);
    });
    compile([&] {
        m.sea_fade_pipe = m.pipeline("sea fade", m.chunk_pl.get(), "chunk_vs", "sea_fs", nullptr, 0,
                                     format, &alpha);
    });
    compile([&] {
        m.objects_pipe = m.pipeline("objects", m.chunk_pl.get(), "chunk_vs", "objects_fs", nullptr,
                                    0, format, &alpha);
    });
    compile([&] {
        m.sea_over_pipe = m.pipeline("sea over objects", m.chunk_pl.get(), "chunk_vs",
                                     "sea_submerged_fs", nullptr, 0, format, &alpha);
    });
    if (m.limits.original_programs) {
        compile([&] {
            m.sea_original_pipe = m.pipeline("sea original", m.chunk_pl.get(), "chunk_vs",
                                             "sea_original_fs", nullptr, 0, format, nullptr);
        });
        compile([&] {
            m.sea_original_fade_pipe =
                m.pipeline("sea original fade", m.chunk_pl.get(), "chunk_vs", "sea_original_fs",
                           nullptr, 0, format, &alpha);
        });
        compile([&] {
            m.objects_original_pipe =
                m.pipeline("objects original", m.chunk_pl.get(), "chunk_vs", "objects_original_fs",
                           nullptr, 0, format, &alpha);
        });
        compile([&] {
            m.sea_over_original_pipe =
                m.pipeline("sea over objects original", m.chunk_pl.get(), "chunk_vs",
                           "sea_submerged_original_fs", nullptr, 0, format, &alpha);
        });
    }
    compile([&] {
        m.patch_objects_pipe = m.pipeline("patch objects", m.patch_pl.get(), "patch_vs",
                                          "patch_objects_fs", nullptr, 0, format, &alpha);
    });
    compile([&] {
        m.patch_submerged_pipe = m.pipeline("patch submerged", m.patch_pl.get(), "patch_vs",
                                            "patch_submerged_fs", nullptr, 0, format, &alpha);
    });
    compile([&] {
        if (m.limits.tile_gpu && m.limits.original_programs) {
            WGPUBlendState over{};
            over.color = {WGPUBlendOperation_Add, WGPUBlendFactor_One,
                          WGPUBlendFactor_OneMinusSrcAlpha};
            over.alpha = over.color;
            m.sea_original_over_pipe =
                m.pipeline("sea original over", m.chunk_pl.get(), "chunk_vs",
                           "sea_original_over_fs", nullptr, 0, format, &over);
        }
        if (m.sea_baked_pl) {
            WGPUBlendState over{};
            over.color = {WGPUBlendOperation_Add, WGPUBlendFactor_One,
                          WGPUBlendFactor_OneMinusSrcAlpha};
            over.alpha = over.color;
            m.sea_baked_over_pipe =
                m.pipeline("sea baked over", m.sea_baked_pl.get(), "chunk_vs", "sea_baked_over_fs",
                           nullptr, 0, format, &over);
            m.sea_baked_open_pipe =
                m.pipeline("sea baked open", m.sea_baked_pl.get(), "chunk_vs", "sea_baked_open_fs",
                           nullptr, 0, format, nullptr);
            std::array<WGPUColorTargetState, 2> ct;
            for (auto& c : ct) {
                c = WGPU_COLOR_TARGET_STATE_INIT;
                c.format = WGPUTextureFormat_RGBA8Unorm;
                c.writeMask = WGPUColorWriteMask_All;
            }
            WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
            frag.module = m.module.get();
            frag.entryPoint = sv("sea_bake_fs");
            frag.targetCount = ct.size();
            frag.targets = ct.data();
            WGPURenderPipelineDescriptor rdesc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
            rdesc.label = sv("sea bake");
            rdesc.layout = m.sea_bake_pl.get();
            rdesc.vertex.module = m.module.get();
            rdesc.vertex.entryPoint = sv("scale_vs");
            rdesc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
            rdesc.multisample.count = 1;
            rdesc.multisample.mask = 0xFFFFFFFFU;
            rdesc.fragment = &frag;
            m.sea_bake_pipe = RenderPipeline(wgpuDeviceCreateRenderPipeline(d, &rdesc));
        }
        m.sprite_pipe = m.pipeline("sprite", m.sprite_pl.get(), "sprite_vs", "sprite_fs", &vbl, 1,
                                   format, &alpha);
    });
    compile([&] {
        m.scale_pipe = m.pipeline("scale", m.scale_pl.get(), "scale_vs", "scale_fs", nullptr, 0,
                                  format, nullptr);
    });
    if (m.limits.tile_gpu) {
        compile([&] {
            m.scale_fast_pipe = m.pipeline("scale fast", m.scale_fast_pl.get(), "scale_vs",
                                           "scale_fast_fs", nullptr, 0, format, nullptr);
        });
    }
    if (m.limits.tile_gpu) {
        compile([&] {
            WGPUVertexAttribute at = WGPU_VERTEX_ATTRIBUTE_INIT;
            at.format = WGPUVertexFormat_Float32x4;
            at.offset = 0;
            at.shaderLocation = 0;
            WGPUVertexBufferLayout vb = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
            vb.arrayStride = 16;
            vb.stepMode = WGPUVertexStepMode_Instance;
            vb.attributeCount = 1;
            vb.attributes = &at;
            m.ui_block_pipe = m.pipeline("ui blocks", m.ui_overlay_pl.get(), "ui_block_vs",
                                         "ui_overlay_fs", &vb, 1, format, &alpha);
            m.ui_block_scaled_pipe = m.pipeline("ui blocks scaled", m.scale_pl.get(), "ui_block_vs",
                                                "ui_scaled_fs", &vb, 1, format, &alpha);
        });
    }
    compile([&] {
        m.dim_veil_pipe = m.pipeline("dim veil", m.ui_overlay_pl.get(), "scale_vs", "dim_veil_fs",
                                     nullptr, 0, format, &alpha);
    });
    compile([&] {
        const std::array mk_attrs = {
            WGPUVertexAttribute{nullptr, WGPUVertexFormat_Float32x4, 0, 0},
            WGPUVertexAttribute{nullptr, WGPUVertexFormat_Float32x2, 16, 1},
            WGPUVertexAttribute{nullptr, WGPUVertexFormat_Sint32, 24, 2},
            WGPUVertexAttribute{nullptr, WGPUVertexFormat_Unorm8x4, 28, 3},
        };
        WGPUVertexBufferLayout mk_vbl = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
        mk_vbl.stepMode = WGPUVertexStepMode_Instance;
        mk_vbl.arrayStride = 32;
        mk_vbl.attributeCount = mk_attrs.size();
        mk_vbl.attributes = mk_attrs.data();
        m.marker_pipe = m.pipeline("markers", m.ui_overlay_pl.get(), "marker_vs", "marker_fs",
                                   &mk_vbl, 1, format, &alpha);
    });
    compile([&] {
        const WGPUVertexAttribute wh_attr{nullptr, WGPUVertexFormat_Float32x2, 0, 0};
        WGPUVertexBufferLayout wh_vbl = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
        wh_vbl.stepMode = WGPUVertexStepMode_Instance;
        wh_vbl.arrayStride = 8;
        wh_vbl.attributeCount = 1;
        wh_vbl.attributes = &wh_attr;
        m.water_hl_pipe = m.pipeline("water highlight", m.water_hl_pl.get(), "water_highlight_vs",
                                     "water_highlight_fs", &wh_vbl, 1, format, &alpha);
    });
    compile([&] {
        m.range_veil_pipe = m.pipeline("range veil", m.range_veil_pl.get(), "scale_vs",
                                       "range_veil_fs", nullptr, 0, format, &alpha);
    });
    compile([&] {
        const std::array hl_attrs = {
            WGPUVertexAttribute{nullptr, WGPUVertexFormat_Sint32x2, 0, 0},
            WGPUVertexAttribute{nullptr, WGPUVertexFormat_Uint32x2, 8, 1},
            WGPUVertexAttribute{nullptr, WGPUVertexFormat_Uint32x2, 16, 2},
            WGPUVertexAttribute{nullptr, WGPUVertexFormat_Uint32x2, 24, 3},
            WGPUVertexAttribute{nullptr, WGPUVertexFormat_Sint32x4, 32, 4},
        };
        WGPUVertexBufferLayout hl_vbl = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
        hl_vbl.stepMode = WGPUVertexStepMode_Instance;
        hl_vbl.arrayStride = Impl::kHlInstanceBytes;
        hl_vbl.attributeCount = hl_attrs.size();
        hl_vbl.attributes = hl_attrs.data();
        m.building_hl_pipe =
            m.pipeline("building highlight", m.building_hl_pl.get(), "building_hl_vs",
                       "building_hl_fs", &hl_vbl, 1, format, &alpha);
    });
    compile([&] {
        // Five render targets (ground, objects, field, terrain, obj_depth), no blending (U-05).
        const std::array formats = {WGPUTextureFormat_BGRA8Unorm, WGPUTextureFormat_RGBA8Unorm,
                                    WGPUTextureFormat_RGBA8Uint, kTerrainFormat, kTerrainFormat};
        std::array<WGPUColorTargetState, 5> ct;
        for (std::size_t i = 0; i < ct.size(); ++i) {
            ct[i] = WGPU_COLOR_TARGET_STATE_INIT;
            ct[i].format = formats[i];
            ct[i].writeMask = WGPUColorWriteMask_All;
        }
        WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
        frag.module = m.module.get();
        frag.entryPoint = sv("reduce_fs");
        frag.targetCount = ct.size();
        frag.targets = ct.data();
        WGPURenderPipelineDescriptor rdesc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        rdesc.label = sv("reduce");
        rdesc.layout = m.reduce_pl.get();
        rdesc.vertex.module = m.module.get();
        rdesc.vertex.entryPoint = sv("scale_vs");
        rdesc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
        rdesc.multisample.count = 1;
        rdesc.multisample.mask = 0xFFFFFFFFU;
        rdesc.fragment = &frag;
        m.reduce_pipe = RenderPipeline(wgpuDeviceCreateRenderPipeline(d, &rdesc));
    });
}

#ifdef __ANDROID__
void keep_vulkan_programs(); // vulkan_android.cpp
#endif

/// What create() leaves out with GpuLimits::compile_in_background; needs every pipeline.
void GpuFrame::Impl::finish_setup(GpuFrame& f) {
    Impl& m = *this;
    // The tier of the river flow shading: given, or the highest the adapter
    // affords (rivers.md 16: discrete adapters are High unmeasured, software
    // adapters Low unmeasured, the rest measured against the gate).
    if (m.limits.river_quality) {
        m.quality = *m.limits.river_quality;
    } else if (m.adapter_type == WGPUAdapterType_DiscreteGPU) {
        m.quality = RiverQuality::High;
    } else if (m.adapter_type == WGPUAdapterType_CPU) {
        m.quality = RiverQuality::Low;
    } else {
        m.costs =
            f.measure_river_cost(3, m.limits.river_gate_ms_per_mpx, m.limits.river_measure_budget_ms);
        m.quality = choose_river_quality(m.costs, m.limits.river_gate_ms_per_mpx);
        const auto tier_name = [](RiverQuality tier) {
            return tier == RiverQuality::High     ? "high"
                   : tier == RiverQuality::Medium ? "medium"
                                                  : "low";
        };
        double legacy_ms = 0.0;
        for (const RiverCost& rc : m.costs) {
            if (!rc.quality && rc.measured()) {
                legacy_ms = rc.ms_per_mpx;
            }
        }
        m.tier_note = "river shading tier on " + m.adapter_name + ": " + tier_name(m.quality) + " (gate " +
                      std::to_string(m.limits.river_gate_ms_per_mpx) + " ms per million river pixels";
        bool unmeasured = legacy_ms <= 0.0;
        for (const RiverCost& rc : m.costs) {
            if (rc.quality && rc.measured() && legacy_ms > 0.0) {
                char buf[64];
                std::snprintf(buf, sizeof buf, "; %s +%.2f", tier_name(*rc.quality),
                              rc.ms_per_mpx - legacy_ms);
                m.tier_note += buf;
            } else if (rc.quality) {
                unmeasured = true;
            }
        }
        if (unmeasured || m.costs.size() < 2) {
            m.tier_note += "; not (fully) measured: budget spent or no time reported";
        }
        m.tier_note += ")";
    }
    // GPU-built chunks (T11 stage 2a, gpu-chunks.md 6): create the compute
    // pipeline and the first atlas layer here, as the other pipelines are, not
    // lazily on the first GpuList frame (that spiked ~55 ms on the window
    // thread). A device without compute sets cb.failed and GpuList falls back to
    // the CPU builder, which is not an error for a Cpu-only renderer.
    if (m.cb_init()) {
        // A tour across zoom levels crosses eight static layers and four
        // dynamic ones. Avoid copying both atlases on a first visit. Only
        // reserve when both fit the combined budget, including depth.
        const std::uint32_t hot_reserve = std::min<std::uint32_t>(8u, m.hot_atlas_max_layers());
        const bool reserve = m.limits.prewarm_world && m.adapter_type == WGPUAdapterType_DiscreteGPU &&
                             m.cb.residency->max_layers() >= 16 && m.max_layers >= 16 &&
                             hot_reserve >= 4u &&
                             16 * m.cb_layer_bytes() + hot_reserve * m.hot_layer_bytes() <=
                                 m.cb_atlas_budget_bytes();
        m.cb_grow_atlas(reserve ? 16u : 1u);
        if (reserve) {
            m.atlas = m.new_atlas(hot_reserve, std::nullopt);
        }
    }
    m.open_sea = m.upload_chunk({0, 0, 0}, nullptr);
}

formats::Result<std::unique_ptr<GpuFrame>, std::string>
GpuFrame::create(const Context& c, WGPUTextureFormat format, GpuLimits limits) {
    if (format == WGPUTextureFormat_BGRA8UnormSrgb || format == WGPUTextureFormat_RGBA8UnormSrgb) {
        // Colours are written as stored: an sRGB target would convert twice.
        return std::string("sRGB target format: use a non-sRGB view of the surface");
    }
    WGPULimits device_limits = WGPU_LIMITS_INIT;
    wgpuDeviceGetLimits(c.device.get(), &device_limits);
    if (limits.atlas_size == 0 || limits.atlas_size > device_limits.maxTextureDimension2D) {
        return "atlas size " + std::to_string(limits.atlas_size) + " outside 1.." +
               std::to_string(device_limits.maxTextureDimension2D);
    }
    if (limits.uploads_per_frame == 0) {
        return std::string("uploads_per_frame must be at least 1");
    }
    if (device_limits.maxSampledTexturesPerShaderStage < 16u) {
        return "GPU adapter supports only " +
               std::to_string(device_limits.maxSampledTexturesPerShaderStage) +
               " sampled textures per shader stage (need at least 16)";
    }
    if (device_limits.maxBindGroups < 4u) {
        return "GPU adapter supports only " + std::to_string(device_limits.maxBindGroups) +
               " bind groups (need at least 4)";
    }
    if (limits.direct_render && device_limits.maxColorAttachments < 5u) {
        return "GPU adapter supports only " + std::to_string(device_limits.maxColorAttachments) +
               " color attachments (need at least 5)";
    }
    if (device_limits.maxStorageBuffersPerShaderStage < 1u) {
        return std::string("GPU adapter lacks fragment storage buffer support");
    }
    std::unique_ptr<GpuFrame> f(new GpuFrame());
    f->impl_ = std::make_unique<Impl>();
    Impl& m = *f->impl_;
    m.ref = std::make_unique<DeviceRef>(c);
    m.limits = limits;
    m.adapter_type = c.adapter_type;
    m.adapter_name = c.name;
    m.max_tex_2d = std::max<std::uint32_t>(device_limits.maxTextureDimension2D, 1u);
    if (m.limits.active_chunk_limit == 0) {
        // Bounded VRAM footprint: ~1.6 GiB active on discrete (4-8 GB safe), ~864 MiB on iGPU.
        m.limits.active_chunk_limit = c.adapter_type == WGPUAdapterType_DiscreteGPU ? 352U
                                      : c.adapter_type == WGPUAdapterType_CPU       ? 96U
                                                                                    : 192U;
        m.empty_history_allowance = m.limits.active_chunk_limit / 4;
    }
    // The wave window's bound (GpuLimits::fluid_max_cells_per_px), the same on every
    // adapter (OQ-130); a negative or NaN value is no bound.
    m.fluid_cells_cap = limits.fluid_max_cells_per_px > 0.0 ? limits.fluid_max_cells_per_px : 0.0;
    m.max_layers = std::max(device_limits.maxTextureArrayLayers, 1U);
    m.max_storage_per_stage = device_limits.maxStorageBuffersPerShaderStage;
    m.max_storage_binding = device_limits.maxStorageBufferBindingSize;
    if (limits.max_atlas_layers != 0) {
        m.max_layers = std::min(m.max_layers, limits.max_atlas_layers);
    }
    m.format = format;
    auto module = create_shader(c, shaders::compositor(), "gpu.wgsl");
    if (!module) {
        return module.error();
    }
    m.module = std::move(module).value();
    const WGPUDevice d = c.device.get();
    auto dynamic_field = storage_entry(9, false);
    dynamic_field.visibility = WGPUShaderStage_Fragment;
    auto fluid_state_entry = texture_entry(5, kFloat, WGPUTextureViewDimension_2D);
    fluid_state_entry.visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    auto fluid_depth_entry = texture_entry(6, kFloat, WGPUTextureViewDimension_2D);
    fluid_depth_entry.visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    m.frame_layout =
        layout(d, "frame",
               {uniform_entry(0), texture_entry(1, kFloat, WGPUTextureViewDimension_2D),
                texture_entry(2, kFloat, WGPUTextureViewDimension_2DArray),
                texture_entry(3, kFloat, WGPUTextureViewDimension_2DArray),
                texture_entry(4, WGPUTextureSampleType_Uint, WGPUTextureViewDimension_2D),
                fluid_state_entry, fluid_depth_entry, uniform_entry(kRiverParamsBinding),
                dynamic_field,
                texture_entry(kObjDepthViewBinding, WGPUTextureSampleType_Uint,
                              WGPUTextureViewDimension_2D)});
    m.chunk_layout = layout(
        d, "chunk",
        {uniform_entry(0), texture_entry(1, kFloat, WGPUTextureViewDimension_2D),
         texture_entry(2, kFloat, WGPUTextureViewDimension_2D),
         texture_entry(3, WGPUTextureSampleType_Uint, WGPUTextureViewDimension_2D),
         texture_entry(4, WGPUTextureSampleType_Uint, WGPUTextureViewDimension_2D),
         texture_entry(5, WGPUTextureSampleType_Uint, WGPUTextureViewDimension_2D),
         texture_entry(kFlowVelocityBinding, WGPUTextureSampleType_Sint,
                       WGPUTextureViewDimension_2D),
         texture_entry(kFlowAuxBinding, WGPUTextureSampleType_Uint, WGPUTextureViewDimension_2D),
         texture_entry(kSubmergedBinding, WGPUTextureSampleType_Uint, WGPUTextureViewDimension_2D),
         texture_entry(kObjDepthBinding, WGPUTextureSampleType_Uint, WGPUTextureViewDimension_2D)});
    m.atlas_layout = layout(
        d, "atlas",
        {texture_entry(0, kFloat, WGPUTextureViewDimension_2DArray),
         texture_entry(1, WGPUTextureSampleType_Uint, WGPUTextureViewDimension_2DArray)});
    {
        // Group 2 of the chunk pipelines: the piece (struct Piece in gpu.wgsl) of
        // the draw, at a dynamic offset. Binding 1, so that its declaration does
        // not share a (group, binding) pair with the sprite pipelines' atlas.
        WGPUBindGroupLayoutEntry pe = uniform_entry(1);
        pe.buffer.hasDynamicOffset = 1;
        pe.buffer.minBindingSize = kPieceBytes;
        m.piece_layout = layout(d, "piece", {pe});
        const std::array layouts = {m.frame_layout.get(), m.chunk_layout.get(),
                                    m.piece_layout.get()};
        WGPUPipelineLayoutDescriptor pd = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        pd.label = sv("chunk");
        pd.bindGroupLayoutCount = layouts.size();
        pd.bindGroupLayouts = layouts.data();
        m.chunk_pl = PipelineLayout(wgpuDeviceCreatePipelineLayout(d, &pd));
        if (m.limits.bake_sea && m.limits.tile_gpu && m.limits.original_programs) {
            WGPUBindGroupLayoutEntry smp = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
            smp.binding = 14;
            smp.visibility = WGPUShaderStage_Fragment;
            smp.sampler.type = WGPUSamplerBindingType_NonFiltering;
            m.sea_baked_layout =
                layout(d, "baked sea",
                       {texture_entry(12, kFloat, WGPUTextureViewDimension_2D),
                        texture_entry(13, kFloat, WGPUTextureViewDimension_2D), smp});
            const std::array baked = {m.frame_layout.get(), m.chunk_layout.get(),
                                      m.piece_layout.get(), m.sea_baked_layout.get()};
            pd.label = sv("baked sea");
            pd.bindGroupLayoutCount = baked.size();
            pd.bindGroupLayouts = baked.data();
            m.sea_baked_pl = PipelineLayout(wgpuDeviceCreatePipelineLayout(d, &pd));
            pd.label = sv("sea bake");
            pd.bindGroupLayoutCount = 1;
            m.sea_bake_pl = PipelineLayout(wgpuDeviceCreatePipelineLayout(d, &pd));
            WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
            sd.label = sv("baked sea");
            sd.addressModeU = sd.addressModeV = WGPUAddressMode_Repeat;
            m.sea_baked_sampler = Sampler(wgpuDeviceCreateSampler(d, &sd));
        }
        // Group 1 is unused by the sprite shaders. Rust passes None there;
        // wgpu-native v29 aborts on a NULL layout, so it gets an empty one
        // (and an empty bind group at draw time).
        m.empty_layout = layout(d, "empty", {});
        WGPUBindGroupDescriptor ed = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        ed.label = sv("empty");
        ed.layout = m.empty_layout.get();
        m.empty_bind = BindGroup(wgpuDeviceCreateBindGroup(d, &ed));
        const std::array sl = {m.frame_layout.get(), m.empty_layout.get(), m.atlas_layout.get()};
        pd.label = sv("sprite");
        pd.bindGroupLayoutCount = sl.size();
        pd.bindGroupLayouts = sl.data();
        m.sprite_pl = PipelineLayout(wgpuDeviceCreatePipelineLayout(d, &pd));
        // The resample pass (group 3 of the module): uniform and the grid.
        m.scale_layout = layout(
            d, "scale", {uniform_entry(0), texture_entry(1, kFloat, WGPUTextureViewDimension_2D)});
        const std::array scl = {m.empty_layout.get(), m.empty_layout.get(), m.empty_layout.get(),
                                m.scale_layout.get()};
        pd.label = sv("scale");
        pd.bindGroupLayoutCount = scl.size();
        pd.bindGroupLayouts = scl.data();
        m.scale_pl = PipelineLayout(wgpuDeviceCreatePipelineLayout(d, &pd));
        if (m.limits.tile_gpu) {
            WGPUBindGroupLayoutEntry smp = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
            smp.binding = 2;
            smp.visibility = WGPUShaderStage_Fragment;
            smp.sampler.type = WGPUSamplerBindingType_Filtering;
            m.scale_fast_layout =
                layout(d, "scale fast",
                       {uniform_entry(0),
                        texture_entry(1, WGPUTextureSampleType_Float, WGPUTextureViewDimension_2D),
                        smp});
            const std::array fast = {m.empty_layout.get(), m.empty_layout.get(),
                                     m.empty_layout.get(), m.scale_fast_layout.get()};
            pd.label = sv("scale fast");
            pd.bindGroupLayoutCount = fast.size();
            pd.bindGroupLayouts = fast.data();
            m.scale_fast_pl = PipelineLayout(wgpuDeviceCreatePipelineLayout(d, &pd));
            WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
            sd.label = sv("scale");
            sd.magFilter = WGPUFilterMode_Linear;
            sd.minFilter = WGPUFilterMode_Linear;
            m.scale_sampler = Sampler(wgpuDeviceCreateSampler(d, &sd));
        }
        // The UI overlay pass (group 3 of the module, its own layout - gpu.wgsl's own comment):
        // one texture, no uniform.
        m.ui_overlay_layout =
            layout(d, "ui_overlay", {texture_entry(0, kFloat, WGPUTextureViewDimension_2D)});
        const std::array uol = {m.empty_layout.get(), m.empty_layout.get(), m.empty_layout.get(),
                                m.ui_overlay_layout.get()};
        pd.label = sv("ui_overlay");
        pd.bindGroupLayoutCount = uol.size();
        pd.bindGroupLayouts = uol.data();
        m.ui_overlay_pl = PipelineLayout(wgpuDeviceCreatePipelineLayout(d, &pd));
        // Sea-level water tile highlight pass (uses group 0 = frame_layout only).
        const std::array whl = {m.frame_layout.get()};
        pd.label = sv("water_highlight");
        pd.bindGroupLayoutCount = whl.size();
        pd.bindGroupLayouts = whl.data();
        m.water_hl_pl = PipelineLayout(wgpuDeviceCreatePipelineLayout(d, &pd));
        // Pixel-exact Range Veil (Pass 2c) & Uniform Building Highlight (Pass 2d).
        m.range_layout = layout(
            d, "range",
            {uniform_entry(3),
             texture_entry(4, WGPUTextureSampleType_Uint, WGPUTextureViewDimension_2D)});
        m.hl_atlas_layout = layout(
            d, "hl_atlas",
            {texture_entry(0, kFloat, WGPUTextureViewDimension_2DArray),
             texture_entry(7, WGPUTextureSampleType_Uint, WGPUTextureViewDimension_2DArray)});
        const std::array rvl = {m.frame_layout.get(), m.empty_layout.get(), m.empty_layout.get(),
                                m.range_layout.get()};
        pd.label = sv("range_veil");
        pd.bindGroupLayoutCount = rvl.size();
        pd.bindGroupLayouts = rvl.data();
        m.range_veil_pl = PipelineLayout(wgpuDeviceCreatePipelineLayout(d, &pd));
        const std::array bhl = {m.frame_layout.get(), m.empty_layout.get(), m.hl_atlas_layout.get(),
                                m.range_layout.get()};
        pd.label = sv("building_hl");
        pd.bindGroupLayoutCount = bhl.size();
        pd.bindGroupLayouts = bhl.data();
        m.building_hl_pl = PipelineLayout(wgpuDeviceCreatePipelineLayout(d, &pd));
        // The reduction (group 3 binding 2 of the module): a dynamic-offset
        // uniform, one slot per quadrant; the source chunk is group 1.
        WGPUBindGroupLayoutEntry re = uniform_entry(2);
        re.buffer.hasDynamicOffset = 1;
        re.buffer.minBindingSize = Impl::kReduceBytes;
        m.reduce_layout = layout(d, "reduce", {re});
        const std::array rl = {m.empty_layout.get(), m.chunk_layout.get(), m.empty_layout.get(),
                               m.reduce_layout.get()};
        pd.label = sv("reduce");
        pd.bindGroupLayoutCount = rl.size();
        pd.bindGroupLayouts = rl.data();
        m.reduce_pl = PipelineLayout(wgpuDeviceCreatePipelineLayout(d, &pd));
        // UI-GHOST-2 dynamic objects patch (group 0 subset + group 1 chunk + group 2 patch).
        m.patch_frame_layout =
            layout(d, "patch-frame",
                   {uniform_entry(0), texture_entry(1, kFloat, WGPUTextureViewDimension_2D),
                    texture_entry(2, kFloat, WGPUTextureViewDimension_2DArray),
                    uniform_entry(kRiverParamsBinding), dynamic_field});
        m.patch_layout =
            layout(d, "patch",
                   {uniform_entry(2), texture_entry(3, kFloat, WGPUTextureViewDimension_2D),
                    texture_entry(4, WGPUTextureSampleType_Uint, WGPUTextureViewDimension_2D),
                    texture_entry(5, WGPUTextureSampleType_Uint, WGPUTextureViewDimension_2D)});
        const std::array pl_patch = {m.patch_frame_layout.get(), m.chunk_layout.get(),
                                     m.patch_layout.get()};
        pd.label = sv("patch");
        pd.bindGroupLayoutCount = pl_patch.size();
        pd.bindGroupLayouts = pl_patch.data();
        m.patch_pl = PipelineLayout(wgpuDeviceCreatePipelineLayout(d, &pd));
        m.patch_depth_layout =
            layout(d, "patch-depth",
                   {uniform_entry(2),
                    texture_entry(6, WGPUTextureSampleType_Uint, WGPUTextureViewDimension_2D)});
        const std::array pl_patch_depth = {m.patch_frame_layout.get(), m.empty_layout.get(),
                                           m.patch_depth_layout.get()};
        pd.label = sv("patch depth");
        pd.bindGroupLayoutCount = pl_patch_depth.size();
        pd.bindGroupLayouts = pl_patch_depth.data();
        m.patch_depth_pl = PipelineLayout(wgpuDeviceCreatePipelineLayout(d, &pd));
    }
    const std::uint64_t errors_before = m.ref->errors->load();
    wgpuDevicePushErrorScope(d, WGPUErrorFilter_Validation);
    m.compile_pipelines(true, !limits.compile_in_background);
    if (const std::string err = pop_error_scope(c.instance.get(), d); !err.empty()) {
        return "pipelines: " + err;
    }
    if (m.ref->errors->load() != errors_before) {
        return std::string("pipelines: refused by the device");
    }
    m.frame_uniform = make_buffer(d, "frame", kFrameUniformBytes,
                                  WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    m.patch_uniform = make_buffer(d, "patch", kPatchUniformBytes,
                                  WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    m.scale_uniform =
        make_buffer(d, "scale", kScaleBytes, WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    m.range_uniform = make_buffer(d, "range", Impl::kRangeUniformBytes,
                                  WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    {
        const std::vector<std::uint8_t> z1(1u, 0u);
        auto [tt, tv] = upload_texture(d, c.queue.get(), WGPUTextureFormat_R8Uint, 1, 1, 1, z1, false);
        m.range_terr_tex = std::move(tt);
        m.range_terr_view = std::move(tv);
        m.range_terr_w = 1;
        m.range_terr_h = 1;
        const std::array entries = {buffer_entry(3, m.range_uniform.get(), Impl::kRangeUniformBytes),
                                    view_entry(4, m.range_terr_view.get())};
        WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        bd.label = sv("range");
        bd.layout = m.range_layout.get();
        bd.entryCount = entries.size();
        bd.entries = entries.data();
        m.range_bind = BindGroup(wgpuDeviceCreateBindGroup(d, &bd));
    }
    m.ui_scaled_uniform = make_buffer(d, "ui overlay scaled", kScaleBytes,
                                      WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    m.reduce_uniform = make_buffer(d, "reduce", std::uint64_t{Impl::kReduceSlot} * 4,
                                   WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    {
        const std::array entries = {buffer_entry(2, m.reduce_uniform.get(), Impl::kReduceBytes)};
        WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        bd.label = sv("reduce");
        bd.layout = m.reduce_layout.get();
        bd.entryCount = entries.size();
        bd.entries = entries.data();
        m.reduce_bind = BindGroup(wgpuDeviceCreateBindGroup(d, &bd));
    }
    // Slot 0 of the pieces: the chunk itself (all zero = kind 0).
    m.write_pieces(std::vector<std::uint8_t>(kPieceStride, 0));
    // Zero-initialized header plus one dummy cell for the runtime array binding.
    m.dry_river = make_buffer(d, "inactive river", 48, WGPUBufferUsage_Storage);
    if (limits.wave_simulation && !limits.compile_in_background) {
        m.dynamics.emplace(*m.ref);
    }
    m.river_uniform = make_buffer(d, "river", kRiverParamsBytes,
                                  WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    m.timestamps = c.timestamps;
    m.timestamp_period_ns = c.timestamp_period_ns;
    const WGPUQueue q = c.queue.get();
    m.dummy_color =
        upload_texture(d, q, WGPUTextureFormat_RGBA8Unorm, 1, 1, 4, {0, 0, 0, 0}, false);
    m.dummy_field =
        upload_texture(d, q, WGPUTextureFormat_RGBA8Uint, 1, 1, 4, {255, 255, 255, 1}, false);
    m.dummy_terrain = upload_texture(
        d, q, kTerrainFormat, 1, 1, 2,
        {static_cast<std::uint8_t>(kNoTerrain & 0xFF), static_cast<std::uint8_t>(kNoTerrain >> 8)},
        false);
    m.dummy_obj_depth = upload_texture(d, q, kTerrainFormat, 1, 1, 2, {0, 0}, false);
    m.dummy_depth = upload_texture(d, q, WGPUTextureFormat_R32Float, 1, 1, 4, {0, 0, 0, 0}, false);
    m.dummy_base = upload_texture(d, q, WGPUTextureFormat_R8Uint, 1, 1, 1, {255}, false);
    m.dummy_fluid = upload_texture(d, q, WGPUTextureFormat_RGBA32Float, 1, 1, 16,
                                   std::vector<std::uint8_t>(16, 0), false);
    m.dummy_array = upload_texture(d, q, WGPUTextureFormat_RGBA8Unorm, 1, 1, 4, {0, 0, 0, 0}, true);
    m.dummy_flow_uv = upload_texture(d, q, WGPUTextureFormat_RGBA16Sint, 1, 1, 8,
                                     {0, 0, 0, 0, 0, 0, 0, 0}, false);
    m.dummy_flow_aux =
        upload_texture(d, q, WGPUTextureFormat_RGBA8Uint, 1, 1, 4, {0, 0, 0, 0}, false);
    m.dummy_flow_shear = upload_texture(d, q, WGPUTextureFormat_R8Uint, 1, 1, 1, {0}, false);
    {
        const auto fill = river_params_bytes(RiverParams{}, 0.02F);
        wgpuQueueWriteBuffer(q, m.river_uniform.get(), 0, fill.data(), fill.size());
    }
    if (limits.compile_in_background) {
        m.background = std::async(std::launch::async, [&m] {
            m.compile_pipelines(false, true);
            if (m.limits.wave_simulation) {
                m.dynamics.emplace(*m.ref);
            }
            (void)m.cb_init();
#ifdef __ANDROID__
            keep_vulkan_programs();
#endif
        });
    } else {
        f->ensure_ready();
    }
    if (!m.limits.direct_render) {
        m.prewarm_target.store(m.limits.prewarm_chunks);
        m.start_prewarm();
    }
    return f;
}

GpuFrame::~GpuFrame() = default;

void GpuFrame::ensure_ready() {
    Impl& m = *impl_;
    if (m.set_up) {
        return;
    }
    m.set_up = true; // finish_setup draws
    if (m.background.valid()) {
        m.background.get();
    }
    m.finish_setup(*this);
}

bool GpuFrame::fresh() const {
    return !impl_->rendered;
}

void GpuFrame::set_fade_clock(std::function<std::uint64_t()> clock) {
    impl_->fade_clock = std::move(clock);
}

void GpuFrame::set_view_size(std::uint32_t width, std::uint32_t height) {
    Impl& m = *impl_;
    const auto per_axis = [](std::uint32_t px) {
        // A view of px pixels touches up to ceil(px / kChunk) + 1 chunks, plus one each side.
        return (static_cast<std::size_t>(px) + kChunk - 1) / kChunk + 3;
    };
    const std::size_t chunks = per_axis(width) * per_axis(height);
    if (chunks == m.view_chunks) {
        return;
    }
    m.view_chunks = chunks;
    const std::size_t cap = m.rot_chunk_cap();
    // About 15 bytes per texel over a chunk's five planes (kChunkByteEstimate).
    std::fprintf(stderr,
                 "gpu: %ux%u view, %zu chunks per rotation with margin; parked rotations hold up "
                 "to %zu chunks (about %zu MiB of device memory)\n",
                 width, height, chunks, cap, cap * kChunkByteEstimate >> 20);
}

void GpuFrame::set_gpu_timing(bool on) {
    impl_->limits.gpu_timing = on;
}

void GpuFrame::set_prewarm_chunks(std::size_t chunks) {
    Impl& m = *impl_;
    {
        const std::lock_guard lock(m.warm_mutex);
        m.prewarm_target.store(chunks);
    }
    m.start_prewarm();
    m.warm_cv.notify_one();
}

std::size_t GpuFrame::offscreen_bytes() const {
    const Impl& m = *impl_;
    // RGBA8 under + R16Uint terrain + R16Uint obj_depth (4 + 2 + 2 B/px); RGBA8 scene grid (4 B/px).
    return m.under_size.first * m.under_size.second * (4 + 2 + 2) +
           m.scene_size.first * m.scene_size.second * 4;
}

std::size_t GpuFrame::warm_planes_ready() const {
    const std::lock_guard lock(impl_->warm_mutex);
    return impl_->warm_planes.size();
}

WGPUTextureFormat GpuFrame::format() const {
    return impl_->format;
}

std::uint64_t GpuFrame::errors() const {
    return impl_->ref->errors->load();
}

void GpuFrame::set_wakes(const std::vector<fluid::ShipWake>& wakes) {
    impl_->wakes = wakes;
}

void GpuFrame::set_ui_overlay_rows(std::uint32_t y0, std::uint32_t y1,
                                   std::span<const Impl::RowBand> additional) {
    // A notification near the top and the minimap near the bottom can be
    // separated by almost a whole 4K frame. Copy just their changed rows.
    impl_->ui_partial = true;
    auto& bands = impl_->ui_overlay_rows;
    bands.assign(additional.begin(), additional.end());
    if (y0 < y1) {
        bands.emplace_back(y0, y1);
    }
    std::sort(bands.begin(), bands.end());
    std::size_t used = 0;
    for (const auto& [first, end] : bands) {
        if (first >= end) {
            continue;
        }
        // Join nearby edits and bound queue writes on fragmented HUDs.
        if (used && (used >= 16 || std::uint64_t{bands[used - 1].second} + 4 >= first)) {
            bands[used - 1].second = std::max(bands[used - 1].second, end);
        } else {
            bands[used++] = {first, end};
        }
    }
    bands.resize(used);
}

void GpuFrame::set_ui_overlay_rect(int x0, int y0, int x1, int y1) {
    impl_->ui_overlay_rect = std::array{x0, y0, x1, y1};
}

void GpuFrame::set_ui_floating_overlay(
    const assets::Rgba* overlay, std::uint64_t revision,
    std::optional<std::pair<std::uint32_t, std::uint32_t>> rows) {
    impl_->pending_float_overlay = overlay;
    impl_->pending_float_rev = revision;
    impl_->pending_float_rows = rows;
}

void GpuFrame::set_markers(std::vector<Marker> markers) {
    impl_->markers = std::move(markers);
}

void GpuFrame::set_world_size(float view_w, float view_h) {
    impl_->world_size = {std::max(0.0F, view_w), std::max(0.0F, view_h)};
}

void GpuFrame::set_water_highlights(std::span<const WaterHighlightTile> tiles) {
    impl_->water_highlights.assign(tiles.begin(), tiles.end());
}

void GpuFrame::set_range_overlay(const RangeOverlaySpec* spec) {
    Impl& m = *impl_;
    if (spec == nullptr || !spec->active()) {
        m.range_overlay.reset();
        return;
    }
    m.range_overlay = *spec;
    if (spec->dim_mode == RangeOverlaySpec::DimMode::Territory &&
        spec->territory_tiles != nullptr && spec->territory_w > 0 && spec->territory_h > 0) {
        const std::size_t n = std::size_t{spec->territory_w} * std::size_t{spec->territory_h};
        if (m.range_terr_buf.size() != n || spec->territory_rev == 0 ||
            m.range_terr_buf_rev != spec->territory_rev) {
            m.range_terr_buf.assign(spec->territory_tiles, spec->territory_tiles + n);
            m.range_terr_buf_rev = spec->territory_rev;
        }
        m.range_overlay->territory_tiles = m.range_terr_buf.data();
    } else {
        m.range_overlay->territory_tiles = nullptr;
    }
}

void GpuFrame::set_suppressed_anim_tiles(std::span<const std::pair<int, int>> tiles) {
    impl_->suppressed_anim_tiles.assign(tiles.begin(), tiles.end());
}

GpuStats GpuFrame::render(FrameRenderer& frames, const std::shared_ptr<const Scene>& scene,
                          Rect view, std::size_t group, std::uint64_t time_ms, WaterStyle style,
                          WGPUTextureView target, const Resample* resample,
                          std::span<const SpriteDraw> overlay,
                          std::span<const UnitSprite> live_units, const assets::Rgba* ui_overlay,
                          bool measure_cpu_time, std::uint64_t ui_overlay_revision,
                          const TerritoryVeil* territory_veil) {
    impl_->frame_scene = scene;
    return render(frames, *scene, view, group, time_ms, style, target, resample, overlay,
                  live_units, ui_overlay, measure_cpu_time, ui_overlay_revision, territory_veil);
}

GpuStats GpuFrame::render(FrameRenderer& frames, const Scene& scene, Rect view, std::size_t group,
                          std::uint64_t time_ms, WaterStyle style, WGPUTextureView target,
                          const Resample* resample, std::span<const SpriteDraw> overlay,
                          std::span<const UnitSprite> live_units, const assets::Rgba* ui_overlay,
                          bool measure_cpu_time, std::uint64_t ui_overlay_revision,
                          const TerritoryVeil* territory_veil) {
    ensure_ready();
    Impl& m = *impl_;
    m.rendered = true;
    // Nothing of the scene stays referenced once the frame is recorded and submitted: the frame
    // table pointer and the owning handle (if any) are dropped on every way out. Uploads copy the
    // chunk pixels (wgpuQueueWriteTexture copies at the call), and the textures, bind groups and
    // buffers a submission uses are kept alive by the device until it completes.
    struct EndOfFrame {
        Impl& m;
        explicit EndOfFrame(Impl& impl) : m(impl) {}
        EndOfFrame(const EndOfFrame&) = delete;
        EndOfFrame& operator=(const EndOfFrame&) = delete;
        ~EndOfFrame() {
            m.cb.ft = nullptr;
            m.frame_scene.reset();
        }
    } end_of_frame{m};
    // The jobs this frame plans hold the owning handle when there is one (FrameRenderer).
    std::shared_ptr<const Scene> borrowed;
    if (!m.frame_scene) {
        borrowed = std::shared_ptr<const Scene>(std::shared_ptr<const Scene>{}, &scene);
    }
    const std::shared_ptr<const Scene>& handle = m.frame_scene ? m.frame_scene : borrowed;
    m.levels = &frames.levels();
    // GpuList chunk build (T11 stage 2a): this scene's frame table and this
    // frame's atlas upload budget and counters.
    m.cb.ft = &scene.frame_table;
    m.cb.water = scene.textures.water();
    m.cb.upload_left = m.limits.atlas_upload_bytes_per_frame;
    m.cb.built = m.cb.fallbacks = m.cb.grows = m.cb.budget_overruns = 0;
    m.cb.max_single_upload_bytes = 0;
    m.cb.upload_bytes = 0;
    m.cb.res_ms = m.cb.upload_ms = m.cb.encode_ms = m.cb.fallback_ms = 0.0;
    ++m.hot_frame_seq;
    // Let the prewarmer finish during the synchronous loading frame. During
    // play it only receives a new allowance after quiet frames.
    if (!m.burst_upload) {
        m.warm_paced.store(true);
    }
    m.warm_remaining.store(0);
    const auto start = Clock::now();
    GpuStats stats;
    // Every step below ends with a lap: the time since the previous lap goes to
    // the step, so the steps add up to total_ms (GpuStats::steps).
    auto last = start;
    auto lap = [&last]() {
        const auto now = Clock::now();
        const double ms = std::chrono::duration<double, std::milli>(now - last).count();
        last = now;
        return ms;
    };
    const bool direct_mode = m.limits.direct_render && group < kGroups && m.cb_init() &&
                             m.gg_init() && m.init_direct_3a2() && m.direct_objects.ready_mrt;
    stats.direct_rendered = direct_mode;
    frames.retain_stand_in_sources = !direct_mode && m.limits.stand_ins;
    // The visible chunks this compositor still draws over a stand-in (as of the
    // last frame: not uploaded, or dissolving in over it): the eviction in
    // update_chunks keeps their stand-ins' sources until they are shown alone.
    frames.shown_over_stand_in.clear();
    if (!direct_mode) {
        if (m.limits.stand_ins) {
            for (const auto& [cx, cy] : visible_chunks(view)) {
                const ChunkKey key{group, cx, cy};
                const auto it = m.chunks.find(key);
                if (it == m.chunks.end() || !it->second.real || m.fading.contains(key)) {
                    frames.shown_over_stand_in.insert(key);
                }
            }
        }
        std::tie(stats.chunks_built, stats.chunks_ms, stats.chunks_missing) =
            frames.update_chunks(handle, view, group);
    }
    stats.chunks_ms = lap();
    const auto w = static_cast<std::uint32_t>(std::max(view.w, 1));
    const auto h = static_cast<std::uint32_t>(std::max(view.h, 1));
    const std::uint32_t direct_gw =
        direct_mode ? std::min<std::uint32_t>(m.max_tex_2d, ((w + 127u) / 128u) * 128u) : w;

    m.decode_ms = m.atlas_ms = 0;
    m.up_create_ms = m.up_write_ms = 0;
    m.sprites_new = 0;
    m.unit_atlas_uploads = m.unit_atlas_grows = 0;
    m.unit_atlas_evictions = m.unit_atlas_failed = 0;
    m.scenery_omitted = 0;
    m.unit_atlas_bytes = 0;
    auto t = Clock::now();
    const bool resampling = resample != nullptr && !resample->is_noop_for(view.w, view.h);
    const bool direct = resampling && resample->direct && resample->scale < 1.0 &&
                        resample->out_w != 0 && resample->out_h != 0 &&
                        style == WaterStyle::Original;
    // The window's output size: the resample target when resampling, else the view (= the grid).
    const std::uint32_t win_w = resampling && resample->out_w != 0 ? resample->out_w : w;
    const std::uint32_t win_h = resampling && resample->out_h != 0 ? resample->out_h : h;
    // The passes' size: the scene grid, or with Resample::direct the output.
    const std::uint32_t pass_w = direct ? win_w : w;
    const std::uint32_t pass_h = direct ? win_h : h;
    m.ensure_under(direct_mode ? direct_gw : pass_w, pass_h, win_w, win_h);
    if (direct_mode) {
        m.ensure_direct_viewport();
    }
    const bool compose_grid = resampling && !direct;
    m.ensure_scene(compose_grid ? w : 0, compose_grid ? h : 0, win_w, win_h);
    stats.under_ms = lap();
    m.ensure_sea(scene, group, style);
    stats.sea_ms = lap();
    const auto visible = visible_chunks(view);
    stats.chunks_visible = visible.size();
    stats.visible_ms = lap();
    const std::size_t warm_before = m.planes_warm_taken;
    const std::uint64_t fade_now = m.fade_clock();
    const bool direct_bases = style == WaterStyle::Enhanced && m.limits.object_waterline;
    const bool direct_skip_anim = frames.skip_animated_objects && group < 2;
    Impl::DirectSceneBatches direct_batches;
    bool direct_need_obj_redraw = false;
    if (direct_mode) {
        const bool direct_ground_changed = m.sync_direct_ground_owners(scene);
        m.prepare_direct_scene_objects(scene, visible, group, frames.ships_in_chunks(),
                                       direct_bases, direct_skip_anim, view, direct_ground_changed,
                                       direct_batches, direct_need_obj_redraw);
        stats.chunks_not_on_gpu = 0;
    } else {
        m.sync_scene = &scene;
        stats.chunks_uploaded =
            m.sync_chunks(frames, group, visible, frames.margin_keys(), frames.adjacent_keys(),
                          frames.ring_keys(), fade_now, stats);
        m.sync_scene = nullptr;
        m.warm_paced.store(true);
        frames.release(std::exchange(m.released_holds, {}));
        stats.planes_warm = m.planes_warm_taken - warm_before;
        stats.chunks_not_on_gpu = 0;
        // At overview zoom, remember only the part around the camera centre that
        // a later click at native scale would show. Include resampling round-off.
        Rect& overview = m.overview_focus;
        if (overview.w == 0 && group > 0 && group + 1 == frames.levels().built_count()) {
            const auto& levels = frames.levels();
            const int nw = static_cast<int>(win_w * levels.tile_w(group) / levels.tile_w(0)) + 4;
            const int nh = static_cast<int>(win_h * levels.tile_h(group) / levels.tile_h(0)) + 4;
            overview = {view.x + (view.w - nw) / 2, view.y + (view.h - nh) / 2, nw, nh};
        }
        for (const auto& [cx, cy] : visible) {
            const auto it = m.chunks.find(ChunkKey{group, cx, cy});
            stats.chunks_not_on_gpu += it == m.chunks.end() || !it->second.real ? 1U : 0U;
            if (it != m.chunks.end()) {
                it->second.drawn_at = m.hot_frame_seq;
                if (overview.w != 0 && it->second.real && chunk_rect(cx, cy).intersect(overview)) {
                    it->second.overview_at = m.hot_frame_seq;
                }
            }
        }
    }
    stats.gpu_built_chunks = m.cb.built;
    stats.chunks_cpu_fallback = m.cb.fallbacks;
    stats.chunk_atlas_grows = m.cb.grows;
    stats.chunk_atlas_grows_total = m.cb.grows_total;
    stats.chunk_atlas_copied_bytes_total = m.cb.copied_bytes_total;
    stats.chunk_atlas_peak_layers = m.cb.peak_layers;
    stats.chunk_atlas_committed_mb =
        static_cast<double>(std::uint64_t{m.cb.atlas_layers} * m.cb_layer_bytes()) /
        (1024.0 * 1024.0);
    stats.sync_cb_res_ms = m.cb.res_ms;
    stats.sync_cb_upload_ms = m.cb.upload_ms;
    stats.sync_cb_encode_ms = m.cb.encode_ms;
    stats.sync_cb_fallback_ms = m.cb.fallback_ms;
    stats.cb_upload_bytes = m.cb.upload_bytes;
    stats.cb_budget_overruns = m.cb.budget_overruns;
    stats.cb_max_single_upload_bytes = m.cb.max_single_upload_bytes;
    if (m.cb.residency) {
        stats.chunk_atlas_mb =
            static_cast<double>(m.cb.residency->stats().resident_bytes) / (1024.0 * 1024.0);
    }
    stats.chunk_sync_ms = lap();
    if (m.limits.upload_budget_ms > 0.0 && stats.sync_real_ms > m.limits.upload_budget_ms) {
        ++stats.cb_budget_overruns;
    }
    stats.sync_scan_ms = std::max(0.0, stats.chunk_sync_ms - stats.sync_drop_ms -
                                           stats.sync_real_ms - stats.sync_placeholder_ms);
    stats.upload_ms = ms_since(t);

    t = Clock::now();
    const auto below = scene.sprites_in(view, group, time_ms, SpriteLayer::WaterBelow, style);
    const auto above = scene.sprites_in(view, group, time_ms, SpriteLayer::WaterAbove, style);
    const ObjectsExclusion* anim_excl =
        (frames.objects_patch() && frames.objects_patch()->group == group)
            ? &frames.objects_patch()->exclude
            : nullptr;
    const auto anim_objs =
        (frames.skip_animated_objects && group < 2)
            ? scene.animated_sprites(view, group, time_ms, anim_excl, m.suppressed_anim_tiles)
            : std::vector<SpriteDraw>{};
    Bytes bytes;
    bytes.b.reserve((below.size() + above.size() + anim_objs.size()) * kInstanceBytes);
    // Reclaim the coldest fragmented layer before any quad is emitted if every layer was pinned
    // and >= 75% full on the previous frame, preventing multi-city layer-pinning deadlock.
    m.defragment_hot_atlas_if_needed();
    // Reserve & pin visible interactive units in the dynamic atlas first so constrained adapters
    // never drop critical unit bodies because water/building sprites filled the atlas earlier.
    if (!frames.ships_in_chunks() || !live_units.empty()) {
        m.preplace_live_units(scene, live_units, !frames.ships_in_chunks(), view, group);
    }
    const std::uint32_t n_below = m.pack_sprites(scene, below, false, bytes);
    const std::uint32_t n_above = m.pack_sprites(scene, above, true, bytes);
    std::uint32_t n_anim = 0;
    std::uint32_t n_ships = 0;
    // Animated building overlays and depth-tested ships/figures are depth-interleaved here
    // (unless ships live in chunks with no live units).
    if (frames.ships_in_chunks() && live_units.empty()) {
        n_anim = anim_objs.empty() ? 0 : m.pack_animated_sprites(scene, anim_objs, bytes);
    } else {
        n_ships = m.pack_ships(scene, live_units, !frames.ships_in_chunks(), view, group, bytes,
                               stats, anim_objs, &n_anim);
    }
    m.expire_body_gaps(stats);
    // Placement preview ghosts: depth-tested against static 3D buildings (`obj_depth_view`) so
    // road/building previews sit behind foreground roofs just like committed buildings/roads!
    const std::uint32_t n_overlay =
        overlay.empty() ? 0 : m.pack_overlay_sprites(scene, overlay, scene.depth_test, bytes);
    m.write_instances(bytes.b);
    stats.upload_create_ms = m.up_create_ms;
    stats.upload_write_ms = m.up_write_ms;
    stats.decode_ms = m.decode_ms;
    stats.atlas_ms = m.atlas_ms;
    stats.sprites_new = m.sprites_new;
    stats.unit_atlas_uploads = m.unit_atlas_uploads;
    stats.unit_atlas_bytes = m.unit_atlas_bytes;
    stats.unit_atlas_layers = m.atlas ? m.atlas->layers : 0u;
    stats.unit_atlas_grows = m.unit_atlas_grows;
    stats.unit_atlas_evictions = m.unit_atlas_evictions;
    stats.unit_atlas_failed = m.unit_atlas_failed;
    stats.unit_decorations_omitted += m.scenery_omitted;
    stats.unit_atlas_committed_mb =
        static_cast<double>(m.sprite_atlas_bytes()) / (1024.0 * 1024.0);
    stats.unit_atlas_grows_total = m.unit_atlas_grows_total;
    stats.unit_atlas_evictions_total = m.unit_atlas_evictions_total;
    stats.unit_atlas_failed_total = m.unit_atlas_failed_total;
    stats.unit_atlas_copied_bytes_total = m.unit_atlas_copied_bytes_total;
    stats.unit_atlas_peak_layers = m.unit_atlas_peak_layers;
    stats.unit_atlas_generation = m.atlas ? m.atlas->generation : 0u;
    stats.sprites = std::size_t{n_below} + n_above + n_anim;
    stats.ships = n_ships;
    stats.sprites_ms = lap();

    // Prepare pixel-exact Range Veil (Pass 2c) & Uniform Building Highlight (Pass 2d) BEFORE
    // creating the frame command encoder so any cb_resident atlas grow finishes cleanly first.
    const bool range_active = m.range_overlay && m.range_overlay->active() && m.range_veil_pipe;
    std::uint32_t n_hl_drawn = 0;
    if (range_active) {
        const RangeOverlaySpec& ro = *m.range_overlay;
        if (ro.dim_mode == RangeOverlaySpec::DimMode::Territory && ro.territory_tiles != nullptr &&
            ro.territory_w > 0 && ro.territory_h > 0) {
            const bool recreated = !m.range_terr_tex || m.range_terr_w != ro.territory_w ||
                                   m.range_terr_h != ro.territory_h;
            if (recreated) {
                m.range_terr_tex =
                    make_texture(m.dev(), "range terr", WGPUTextureFormat_R8Uint, ro.territory_w,
                                 ro.territory_h, 1,
                                 WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst);
                m.range_terr_view = make_view(m.range_terr_tex.get(), false);
                const std::array entries = {
                    buffer_entry(3, m.range_uniform.get(), Impl::kRangeUniformBytes),
                    view_entry(4, m.range_terr_view.get())};
                WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
                bd.label = sv("range");
                bd.layout = m.range_layout.get();
                bd.entryCount = entries.size();
                bd.entries = entries.data();
                m.range_bind = BindGroup(wgpuDeviceCreateBindGroup(m.dev(), &bd));
                m.range_terr_w = ro.territory_w;
                m.range_terr_h = ro.territory_h;
            }
            if (recreated || ro.territory_rev == 0 || m.range_terr_rev != ro.territory_rev) {
                write_layer(m.queue(), m.range_terr_tex.get(), 0, 0, 0, ro.territory_w,
                            ro.territory_h, 1, ro.territory_tiles,
                            std::size_t{ro.territory_w} * ro.territory_h);
                m.range_terr_rev = ro.territory_rev;
            }
        }
        const depth::Params dparams =
            group < kGroups ? depth::params(group, scene.lift) : depth::Params{};
        const std::int32_t mid_y = static_cast<std::int32_t>(h / 2u);
        const depth::Origin dorig =
            group < kGroups
                ? depth::origin(dparams, 2 * (std::int64_t{view.y} + std::int64_t{mid_y}))
                : depth::Origin{};
        const std::uint32_t eff_fp_kind =
            ro.fp_kind != 0u ? static_cast<std::uint32_t>(ro.fp_kind)
                             : (ro.has_selected_fp ? 1u : 0u);
        const std::uint32_t door_n =
            static_cast<std::uint32_t>(std::min<std::size_t>(ro.door_tiles.size(), 24u));
        Bytes ru;
        ru.u32(static_cast<std::uint32_t>(ro.dim_mode));
        ru.u32(ro.has_disc ? 1u : 0u);
        ru.u32(eff_fp_kind);
        ru.u32((scene.depth_test && group < kGroups) ? 1u : 0u);
        ru.i32(ro.cx0);
        ru.i32(ro.cx1);
        ru.i32(ro.cy0);
        ru.i32(ro.cy1);
        ru.u32(std::min<std::uint32_t>(ro.radius, 64u));
        ru.u32(ro.territory_w);
        ru.u32(ro.territory_h);
        ru.u32(0u); // padding
        ru.i32(ro.fp_x0);
        ru.i32(ro.fp_y0);
        ru.i32(ro.fp_x1);
        ru.i32(ro.fp_y1);
        ru.i32(dparams.ca);
        ru.i32(dparams.cb);
        ru.i32(dparams.sv);
        ru.i32(dorig.base);
        ru.i32(dorig.frac);
        ru.i32(mid_y);
        ru.i32(dparams.sz_corr);
        ru.u32(door_n);
        for (std::size_t i = 0; i < 68u; ++i) {
            ru.u32(i < ro.half.size() ? ro.half[i] : 0u);
        }
        for (std::size_t i = 0; i < 24u; ++i) {
            if (i < door_n) {
                ru.i32(ro.door_tiles[i].vx);
                ru.i32(ro.door_tiles[i].vy);
                ru.i32(ro.door_tiles[i].connected ? 1 : (ro.door_tiles[i].has_road ? 2 : 0));
                ru.i32(0);
            } else {
                ru.i32(0);
                ru.i32(0);
                ru.i32(0);
                ru.i32(0);
            }
        }
        wgpuQueueWriteBuffer(m.queue(), m.range_uniform.get(), 0, ru.b.data(), ru.b.size());

        if (!ro.buildings.empty() && group < kGroups && m.building_hl_pipe) {
            if (!m.cb.residency) {
                (void)m.cb_init();
            }
            // Only rebuild highlight records when the target building set, zoom group, or
            // world frame table actually changes — NOT on every crop/tree scene.generation() tick.
            const bool recs_stale = m.hl_cache_ft != &scene.frame_table ||
                                    m.hl_cache_group != group ||
                                    ro.buildings_rev == 0 || m.hl_cache_rev != ro.buildings_rev;
            if (recs_stale) {
                m.hl_cached_recs = scene.highlight_records(ro.buildings, group);
                m.hl_cache_scene_gen = scene.generation();
                m.hl_cache_ft = &scene.frame_table;
                m.hl_cache_group = group;
                m.hl_cache_rev = ro.buildings_rev;
                m.hl_cache_atlas = nullptr;
            }
            if (!m.hl_cached_recs.empty() && m.cb.residency) {
                bool need_resident = recs_stale || m.hl_cache_atlas != m.cb.atlas_view.get() ||
                                     m.hl_count == 0;
                if (!need_resident) {
                    for (const ObjectRecord& rec : m.hl_cached_recs) {
                        if (!m.cb.residency->place(rec.frame).has_value()) {
                            need_resident = true;
                            break;
                        }
                    }
                }
                if (need_resident) {
                    std::vector<FrameId> ids;
                    ids.reserve(m.hl_cached_recs.size());
                    for (const ObjectRecord& rec : m.hl_cached_recs) {
                        ids.push_back(rec.frame);
                    }
                    (void)m.cb_resident(ids, scene.frame_table,
                                        m.limits.atlas_upload_bytes_per_frame);
                }
                if (m.cb.atlas_view && m.cb.atlas_z_view) {
                    if (!m.hl_atlas_bind || m.hl_sig_atlas != m.cb.atlas_view.get() ||
                        m.hl_sig_atlas_z != m.cb.atlas_z_view.get()) {
                        const std::array entries = {view_entry(0, m.cb.atlas_view.get()),
                                                    view_entry(7, m.cb.atlas_z_view.get())};
                        WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
                        bd.label = sv("hl_atlas");
                        bd.layout = m.hl_atlas_layout.get();
                        bd.entryCount = entries.size();
                        bd.entries = entries.data();
                        m.hl_atlas_bind = BindGroup(wgpuDeviceCreateBindGroup(m.dev(), &bd));
                        m.hl_sig_atlas = m.cb.atlas_view.get();
                        m.hl_sig_atlas_z = m.cb.atlas_z_view.get();
                    }
                    const bool buf_stale =
                        need_resident || m.hl_cache_atlas != m.cb.atlas_view.get() ||
                        m.hl_count == 0;
                    if (buf_stale) {
                        Bytes hb;
                        hb.b.reserve(m.hl_cached_recs.size() * Impl::kHlInstanceBytes);
                        std::uint32_t cnt = 0;
                        for (const ObjectRecord& rec : m.hl_cached_recs) {
                            const auto pl = m.cb.residency->place(rec.frame);
                            const auto fr = scene.frame_table.get(rec.frame);
                            if (!pl || !fr) {
                                continue;
                            }
                            hb.i32(rec.x);
                            hb.i32(rec.y);
                            hb.u32(pl->width);
                            hb.u32(pl->height);
                            hb.u32(pl->x);
                            hb.u32(pl->y);
                            hb.u32(pl->layer);
                            hb.u32(rec.flags);
                            hb.i32(rec.depth);
                            hb.i32(fr->header.anchor_y);
                            hb.i32(static_cast<std::int32_t>(rec.colour));
                            hb.i32(0);
                            ++cnt;
                        }
                        m.hl_count = cnt;
                        m.hl_cache_atlas = m.cb.atlas_view.get();
                        if (cnt > 0) {
                            if (!m.hl_buf || m.hl_cap < hb.b.size()) {
                                std::uint64_t sz = 4096;
                                while (sz < hb.b.size()) {
                                    sz *= 2;
                                }
                                m.hl_buf = make_buffer(
                                    m.dev(), "building hl", sz,
                                    WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst);
                                m.hl_cap = static_cast<std::size_t>(sz);
                            }
                            wgpuQueueWriteBuffer(m.queue(), m.hl_buf.get(), 0, hb.b.data(),
                                                 hb.b.size());
                        }
                    }
                    n_hl_drawn = m.hl_count;
                }
            }
        }
    }

    t = Clock::now();
    WGPUCommandEncoderDescriptor ed = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
    ed.label = sv("frame");
    CommandEncoder enc(wgpuDeviceCreateCommandEncoder(m.dev(), &ed));
    stats.encoder_ms = lap();
    const bool timed = m.limits.gpu_timing && m.ensure_timestamps();
    if (timed) {
        m.ts_start();
    }
    const bool river_flow = style == WaterStyle::Enhanced &&
                            frames.river_flow == RiverFlowMode::Flow && scene.river_active();
    Scene::CascadeList storage{};
    // Keep the head and cross-section stable while panning out to sea.
    // The longest plume reaches 12 tiles (8.5 projected tile widths).
    Rect mouths = view;
    if (river_flow && m.limits.wave_simulation && group < kGroups) {
        const int pad_x = 9 * kTile[group].w;
        const int pad_y = 9 * kTile[group].h;
        mouths = {view.x - pad_x, view.y - pad_y, view.w + 2 * pad_x, view.h + 2 * pad_y};
    }
    const auto nc = river_flow ? scene.cascades(mouths, group, storage).size() : 0U;
    auto falls = std::span{storage}.first(nc);
    m.prepare_rivers(scene, view, group, river_flow, falls);
    // Keep fitted sheets in a prefix so the sea pass skips every inland cascade.
    if (!m.outlets.empty()) {
        std::partition(falls.begin(), falls.end(), [](auto f) { return f.rim_slope != 0.0F; });
    }
    // Coastal wave simulation & river dynamics (enhanced water only; CFL-capped clock when set).
    const std::uint64_t f_time_ms = frames.fluid_time_ms.value_or(time_ms);
    const bool fluid_on =
        style == WaterStyle::Enhanced && m.limits.wave_simulation &&
        m.update_fluid(enc.get(), scene, view, group, f_time_ms, resampling ? resample->scale : 1.0,
                       timed ? m.ts_writes(TimedPass::Fluid) : nullptr);
    m.refine_rivers(enc.get(), f_time_ms, fluid_on, timed);
    stats.fluid_ms = lap();
    stats.wave_simulation = fluid_on;
    if (fluid_on && m.fluid) {
        stats.fluid_steps = m.fluid->last_steps();
        stats.fluid_windows = m.fluid->window_serial();
        stats.fluid_resamples = m.fluid->resamples();
        stats.fluid_centre = m.fluid_centre;
        if (const auto win = m.fluid->window()) {
            stats.fluid_cells = static_cast<std::uint64_t>(win->size * win->size);
            stats.fluid_cells_per_tile = win->cells_per_tile;
        }
    }
    stats.fluid_setting_up = fluid_on && m.fluid && m.fluid->setting_up();
    // ZOOM-SMOOTH-3d item 1 (3c review F1): the three sections' own snapshot moved to after the
    // finish() call returns, below - reading it here (roughly 400 lines, and the whole encode/
    // record/finish sequence, before finish() actually runs) could not see a section that
    // started during or after this point but before finish() returned.
    {
        const auto created_now = m.warm_planes_created_total.load(std::memory_order_relaxed);
        stats.planes_prewarmed = static_cast<std::size_t>(created_now - m.warm_planes_created_prev);
        m.warm_planes_created_prev = created_now;
    }
    const auto& patch_ptr = frames.objects_patch();
    const ObjectsPatch* patch =
        patch_ptr && patch_ptr->group == group && patch_ptr->rect.w > 0 && patch_ptr->rect.h > 0 &&
                patch_ptr->objects.size() == static_cast<std::size_t>(patch_ptr->rect.w) *
                                                 static_cast<std::size_t>(patch_ptr->rect.h)
            ? patch_ptr.get()
            : nullptr;
    if (patch != nullptr) {
        m.ensure_patch_gpu(*patch);
    }
    m.write_frame_uniform(view, group, time_ms, style, scene, fluid_on, river_flow, patch,
                          frames.river_time_ms.value_or(time_ms), direct ? resample : nullptr);
    stats.fluid_fade = m.fluid_fade_drawn;
    {
        RiverParams rp = scene.river_cfg.params();
        rp.quality = m.quality;
        const auto river_bytes = river_params_bytes(rp, scene.river_cfg.min_valid, falls, m.outlets);
        if (river_bytes != m.last_river_bytes) {
            wgpuQueueWriteBuffer(m.queue(), m.river_uniform.get(), 0, river_bytes.data(),
                                 river_bytes.size());
            m.last_river_bytes = river_bytes;
        }
    }
    stats.river_quality = m.quality;
    for (const auto& [cx, cy] : visible) {
        if (const auto it = m.chunks.find({group, cx, cy});
            it != m.chunks.end() && it->second.flow) {
            ++stats.river_chunks;
        }
    }
    const WGPUBindGroup pass1 = m.frame_bind_cached(nullptr, nullptr, nullptr);
    const WGPUBindGroup pass2 =
        m.frame_bind_cached(m.under_v.get(), m.terrain_v.get(), m.obj_depth_v.get());
    const Px water = scene.textures.water();
    const WGPUColor clear = {water[0] / 255.0, water[1] / 255.0, water[2] / 255.0, 1.0};
    stats.uniforms_ms = lap();
    // What to draw per chunk pass: every visible chunk (a stand-in chunk that is
    // not on the GPU yet draws open sea), then the parts of the other zoom
    // groups' chunks that stand in for the ones that are not (kind 1 pieces).
    using Draw = Impl::FrameDraw;
    auto& draws = m.frame_draws_scratch;
    draws.clear();
    auto& pieces = m.frame_pieces_scratch;
    pieces.assign(kPieceStride, 0);
    bool overlapping = false; // some part of the picture is drawn by more than one chunk
    if (direct_mode) {
        bool direct_ground_redrew = false;
        m.gg_encode_direct(enc.get(), scene, view, group, direct_gw, h, river_flow,
                           direct_ground_redrew);
        const std::uint32_t direct_flags =
            1U | 2U | 4U | 8U | (direct_bases ? 16U : 0U) | kChunkFlagSubmerged |
            kChunkFlagObjDepth | kChunkFlagViewport | m.direct_objects.vp.flow_flags;
        Bytes cu;
        cu.i32(view.x);
        cu.i32(view.y);
        cu.i32(static_cast<std::int32_t>(std::max(w, h)));
        cu.u32(direct_flags);
        wgpuQueueWriteBuffer(m.queue(), m.direct_objects.vp.chunk_uniform.get(), 0, cu.b.data(),
                             cu.b.size());
        draws.push_back({m.direct_objects.vp.chunk_bind.get(), 0, direct_flags, false});
        stats.river_chunks = m.direct_objects.vp.ground_river_chunks;
        stats.active_chunks = 0;
        stats.parked_chunks = 0;
        stats.idle_planes = 0;
    } else {
        // Chunks that replaced their stand-in or the open sea dissolve in: how
        // transparent each still is (0.5 of the way, smoothstep). They are drawn
        // after the stand-in (or the open sea) they replace, with that opacity.
        std::map<ChunkKey, float> transparent;
        if (!m.fading.empty()) {
            std::set<ChunkKey> shown;
            for (const auto& [cx, cy] : visible) {
                shown.insert({group, cx, cy});
            }
            for (auto it = m.fading.begin(); it != m.fading.end();) {
                const auto c = m.chunks.find(it->first);
                const double progress =
                    fade_now <= it->second || m.limits.chunk_fade_ms == 0
                        ? 0.0
                        : std::min(1.0, static_cast<double>(fade_now - it->second) /
                                            static_cast<double>(m.limits.chunk_fade_ms));
                if (!shown.contains(it->first) || c == m.chunks.end() || !c->second.real ||
                    progress >= 1.0) {
                    it = m.fading.erase(it);
                    continue;
                }
                transparent[it->first] =
                    static_cast<float>(1.0 - progress * progress * (3.0 - 2.0 * progress));
                ++it;
            }
            stats.chunks_fading = transparent.size();
        }
        auto piece_record = [&](Bytes& b) {
            b.b.resize(kPieceStride, 0);
            const auto offset = static_cast<std::uint32_t>(pieces.size());
            pieces.insert(pieces.end(), b.b.begin(), b.b.end());
            return offset;
        };
        // At a zoom boundary one coarse source often spans four or more missing
        // chunks. Join only complete shared edges, so a ready island in the middle
        // of the rectangle can never be covered by an adjoining piece.
        auto add_rect = [](std::vector<Rect>& parts, Rect r) {
            for (std::size_t i = 0; i < parts.size();) {
                const auto a = parts[i];
                if (r.y == a.y && r.h == a.h && (r.x + r.w == a.x || a.x + a.w == r.x)) {
                    r = {std::min(r.x, a.x), r.y, r.w + a.w, r.h};
                } else if (r.x == a.x && r.w == a.w && (r.y + r.h == a.y || a.y + a.h == r.y)) {
                    r = {r.x, std::min(r.y, a.y), r.w, r.h + a.h};
                } else {
                    ++i;
                    continue;
                }
                parts[i] = parts.back();
                parts.pop_back();
                i = 0;
            }
            parts.push_back(r);
        };
        std::vector<Rect> ocean;
        std::map<ChunkKey, std::vector<Rect>> sources;
        // A visible chunk not on the GPU of which `covered` pixels inside the view
        // are drawn from other groups: the rest of its visible area is open sea.
        auto count_open_sea = [&](const ChunkKey& key, std::uint64_t covered) {
            const auto in = chunk_rect(std::get<1>(key), std::get<2>(key)).intersect(view);
            const std::uint64_t area =
                in ? static_cast<std::uint64_t>(in->w) * static_cast<std::uint64_t>(in->h) : 0;
            if (area > covered) {
                ++stats.open_sea_chunks;
                stats.open_sea_px += area - covered;
                stats.open_sea_built += frames.chunk(key) != nullptr ? 1U : 0U;
            }
            return area > covered;
        };
        for (const auto& [cx, cy] : visible) {
            const ChunkKey key{group, cx, cy};
            const auto own = m.chunks.find(key);
            const bool real = own != m.chunks.end() && own->second.real;
            if (real && !transparent.contains(key)) {
                draws.push_back({own->second.bind.get(), 0, own->second.flags});
                continue;
            }
            if (m.limits.stand_ins) {
                const auto c0 = Clock::now();
                const auto cover = stand_in_cover(
                    cx, cy, group,
                    [&](const ChunkKey& k) {
                        const auto src = m.chunks.find(k);
                        return src != m.chunks.end() && src->second.real;
                    },
                    *m.levels);
                stats.stand_in_ms += ms_since(c0);
                if (!cover.empty()) {
                    ++stats.stand_in_chunks;
                }
                std::uint64_t covered = 0;
                for (const StandInPart& part : cover) {
                    const auto& sp = part.span;
                    if (const auto in = sp.dst.intersect(view)) {
                        covered +=
                            static_cast<std::uint64_t>(in->w) * static_cast<std::uint64_t>(in->h);
                        add_rect(sources[{part.from, sp.src_cx, sp.src_cy}], *in);
                    }
                }
                if (!count_open_sea(key, covered)) {
                    if (own != m.chunks.end()) {
                        own->second.jump_hole = false;
                    }
                    continue; // opaque stand-ins already cover the entire visible area
                }
            } else if (!real) {
                count_open_sea(key, 0);
            }
            add_rect(ocean, chunk_rect(cx, cy));
        }
        // Shared ocean first, then disjoint stand-ins. Scaled pieces never
        // participate in sea_submerged_fs, which tests for a native piece.
        auto add_piece = [&](const Rect& r, const Impl::Chunk& c, std::size_t from, bool scaled) {
            Bytes b;
            b.b.reserve(kPieceStride);
            b.i32(r.x);
            b.i32(r.y);
            b.i32(r.x + r.w);
            b.i32(r.y + r.h);
            if (scaled) {
                const auto [wn, wd] = m.levels->ratio_w(from, group);
                const auto [hn, hd] = m.levels->ratio_h(from, group);
                b.i32(wn);
                b.i32(hn);
                b.i32(wd);
                b.i32(hd);
                b.u32(1);
            } else {
                for (int i = 0; i < 4; ++i) {
                    b.i32(1);
                }
                b.u32(2);
            }
            draws.push_back({c.bind.get(), piece_record(b), c.flags & ~kChunkFlagSubmerged});
        };
        for (const Rect& r : ocean) {
            add_piece(r, m.open_sea, group, false);
        }
        overlapping = !sources.empty() || !transparent.empty();
        for (const auto& [key, parts] : sources) {
            auto& src = m.chunks.find(key)->second;
            src.drawn_at = m.hot_frame_seq;
            stats.stand_in_parts += parts.size();
            for (const Rect& r : parts) {
                add_piece(r, src, std::get<0>(key), true);
            }
        }
        // The dissolving chunks last: over the stand-in or open sea they replace.
        for (const auto& [cx, cy] : visible) {
            if (const auto tr = transparent.find({group, cx, cy}); tr != transparent.end()) {
                Bytes b;
                for (int i = 0; i < 8; ++i) {
                    b.i32(0);
                }
                b.u32(0);
                b.f32(tr->second);
                const auto& c = m.chunks.find(tr->first)->second;
                draws.push_back({c.bind.get(), piece_record(b), c.flags, true});
            }
        }
        m.trim_history(stats, frames);
        stats.active_chunks = m.chunks.size();
        stats.parked_chunks = m.rot_chunk_total();
        stats.idle_planes = m.plane_pool.size() + m.reduce_plane_pool.size();
    }
    stats.draws_ms = lap();
    stats.pieces_realloc = m.write_pieces(pieces);
    stats.pieces_ms = lap();
    const WGPUBindGroup atlas = m.atlas ? m.atlas->bind.get() : nullptr;
    // `fade` (the ground and sea passes): the pipeline the fading draws switch to
    // (they come last, so it is set once); nullptr = one pipeline for all.
    // ZOOM-SMOOTH-3b item 2: draws and SetBindGroup calls this frame, to test
    // whether finish_ms/record_ms track draws x passes. draw_chunks is the
    // dominant, content-scaling source (called once per chunk pass below);
    // the sprite/resample/UI passes add their own fixed few further down.
    std::size_t draw_calls = 0;
    std::size_t bind_group_sets = 0;
    // `field`: only the draws with (1) or without (0) a sea field; -1: all.
    auto draw_chunks = [&](WGPURenderPassEncoder p, std::uint32_t any_plane,
                           WGPURenderPipeline fade = nullptr, int field = -1) {
        bool fading = false;
        WGPUBindGroup last_chunk_bg = nullptr;
        std::uint32_t last_piece_off = std::numeric_limits<std::uint32_t>::max();
        for (const Draw& d : draws) {
            // Mirror the fragment shaders' unconditional discard tests. The
            // sea pass alone has useful work for a zero-plane placeholder.
            if (any_plane != 0 && (d.flags & any_plane) == 0) {
                continue;
            }
            if (field >= 0 && ((d.flags & 4u) != 0 ? 1 : 0) != field) {
                continue;
            }
            if (fade != nullptr && d.fading && !fading) {
                wgpuRenderPassEncoderSetPipeline(p, fade);
                fading = true;
            }
            if (d.bind != last_chunk_bg) {
                wgpuRenderPassEncoderSetBindGroup(p, 1, d.bind, 0, nullptr);
                last_chunk_bg = d.bind;
                ++bind_group_sets;
            }
            if (d.piece_offset != last_piece_off) {
                wgpuRenderPassEncoderSetBindGroup(p, 2, m.piece_bind.get(), 1, &d.piece_offset);
                last_piece_off = d.piece_offset;
                ++bind_group_sets;
            }
            wgpuRenderPassEncoderDraw(p, 6, 1, 0, 0);
            ++draw_calls;
        }
    };
    // A timed pass writes its ticks (GpuLimits::gpu_timing) and is marked as recorded.
    auto stamp = [&](TimedPass pass) -> const WGPUPassTimestampWrites* {
        if (!timed) {
            return nullptr;
        }
        m.ts_mark(pass);
        return m.ts_writes(pass);
    };
    // The pass that draws on the target after the map. GpuLimits::tile_gpu: the map's own last
    // pass, left open; otherwise each step loads the target into a pass of its own.
    WGPURenderPassEncoder open_pass = nullptr;
    const auto end_pass = [](WGPURenderPassEncoder p) {
        wgpuRenderPassEncoderEnd(p);
        wgpuRenderPassEncoderRelease(p);
    };
    const auto begin_final = [&] {
        return open_pass != nullptr ? open_pass : begin(enc.get(), target, clear, nullptr, true);
    };
    const auto end_final = [&](WGPURenderPassEncoder p) {
        if (p != open_pass) {
            end_pass(p);
        }
    };
    if (direct_mode) {
        const bool cur_has_patch = (patch != nullptr && m.patch_has_obj_depth && m.patch_depth_bind);
        if (m.direct_prev_had_patch || cur_has_patch) {
            direct_need_obj_redraw = true;
        }
        m.direct_prev_had_patch = cur_has_patch;
        if (direct_need_obj_redraw) {
            const WGPUBindGroup direct_terrain_bg =
                m.frame_bind_cached(nullptr, m.terrain_v.get());
            m.encode_direct_objects_mrt(enc.get(), direct_terrain_bg, scene, group, view,
                                        std::min(w, m.under_size.first),
                                        std::min(h, m.under_size.second), direct_bases,
                                        direct_skip_anim, frames.ships_in_chunks(), direct_batches,
                                        draw_calls, bind_group_sets);
        }
        if (patch != nullptr && m.patch_has_obj_depth && m.patch_depth_bind) {
            std::array<WGPURenderPassColorAttachment, 2> ca;
            ca[0] = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
            ca[0].view = m.terrain_v.get();
            ca[0].loadOp = WGPULoadOp_Load;
            ca[0].storeOp = WGPUStoreOp_Store;
            ca[1] = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
            ca[1].view = m.obj_depth_v.get();
            ca[1].loadOp = WGPULoadOp_Load;
            ca[1].storeOp = WGPUStoreOp_Store;
            WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
            rpd.colorAttachmentCount = ca.size();
            rpd.colorAttachments = ca.data();
            const std::uint32_t vp0_w = std::min(w, m.under_size.first);
            const std::uint32_t vp0_h = std::min(h, m.under_size.second);
            WGPURenderPassEncoder p = wgpuCommandEncoderBeginRenderPass(enc.get(), &rpd);
            wgpuRenderPassEncoderSetViewport(p, 0.0F, 0.0F, static_cast<float>(vp0_w),
                                             static_cast<float>(vp0_h), 0.0F, 1.0F);
            wgpuRenderPassEncoderSetScissorRect(p, 0, 0, vp0_w, vp0_h);
            const WGPUBindGroup patch_frame0 = m.patch_frame_bind_cached();
            wgpuRenderPassEncoderSetPipeline(p, m.patch_depth_pipe.get());
            wgpuRenderPassEncoderSetBindGroup(p, 0, patch_frame0, 0, nullptr);
            wgpuRenderPassEncoderSetBindGroup(p, 1, m.empty_bind.get(), 0, nullptr);
            wgpuRenderPassEncoderSetBindGroup(p, 2, m.patch_depth_bind.get(), 0, nullptr);
            wgpuRenderPassEncoderDraw(p, 6, 1, 0, 0);
            ++draw_calls;
            bind_group_sets += 3;
            wgpuRenderPassEncoderEnd(p);
            wgpuRenderPassEncoderRelease(p);
        }
    } else {
        std::array<WGPURenderPassColorAttachment, 2> ca;
        ca[0] = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        ca[0].view = m.terrain_v.get();
        ca[0].loadOp = WGPULoadOp_Clear;
        ca[0].storeOp = WGPUStoreOp_Store;
        ca[0].clearValue = {static_cast<double>(kNoTerrain), 0, 0, 0};
        ca[1] = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        ca[1].view = m.obj_depth_v.get();
        ca[1].loadOp = WGPULoadOp_Clear;
        ca[1].storeOp = WGPUStoreOp_Store;
        ca[1].clearValue = {0, 0, 0, 0};
        WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        rpd.colorAttachmentCount = ca.size();
        rpd.colorAttachments = ca.data();
        rpd.timestampWrites = stamp(TimedPass::Terrain);
        const std::uint32_t vp0_w = std::min(pass_w, m.under_size.first);
        const std::uint32_t vp0_h = std::min(pass_h, m.under_size.second);
        WGPURenderPassEncoder p = wgpuCommandEncoderBeginRenderPass(enc.get(), &rpd);
        wgpuRenderPassEncoderSetViewport(p, 0.0F, 0.0F, static_cast<float>(vp0_w),
                                         static_cast<float>(vp0_h), 0.0F, 1.0F);
        wgpuRenderPassEncoderSetScissorRect(p, 0, 0, vp0_w, vp0_h);
        wgpuRenderPassEncoderSetBindGroup(p, 0, pass1, 0, nullptr);
        wgpuRenderPassEncoderSetPipeline(p, m.terrain_pipe.get());
        draw_chunks(p, 8u | kChunkFlagObjDepth);
        if (patch != nullptr && m.patch_has_obj_depth && m.patch_depth_bind) {
            const WGPUBindGroup patch_frame0 = m.patch_frame_bind_cached();
            wgpuRenderPassEncoderSetPipeline(p, m.patch_depth_pipe.get());
            wgpuRenderPassEncoderSetBindGroup(p, 0, patch_frame0, 0, nullptr);
            wgpuRenderPassEncoderSetBindGroup(p, 1, m.empty_bind.get(), 0, nullptr);
            wgpuRenderPassEncoderSetBindGroup(p, 2, m.patch_depth_bind.get(), 0, nullptr);
            wgpuRenderPassEncoderDraw(p, 6, 1, 0, 0);
            ++draw_calls;
            bind_group_sets += 3;
        }
        wgpuRenderPassEncoderEnd(p);
        wgpuRenderPassEncoderRelease(p);
    }
    const bool own = style == WaterStyle::Original && m.limits.original_programs;
    // Ground and sea in one pass: only while every piece of the picture is drawn once. A stand-in
    // or a dissolving chunk lies over another one's sea, which the sea alone cannot undo.
    const bool one_pass =
        own && m.limits.tile_gpu && m.sea_original_over_pipe && !overlapping;
    const auto draw_ground = [&](WGPURenderPassEncoder p, std::uint32_t vp1_w,
                                 std::uint32_t vp1_h) {
        wgpuRenderPassEncoderSetViewport(p, 0.0F, 0.0F, static_cast<float>(vp1_w),
                                         static_cast<float>(vp1_h), 0.0F, 1.0F);
        wgpuRenderPassEncoderSetScissorRect(p, 0, 0, vp1_w, vp1_h);
        wgpuRenderPassEncoderSetBindGroup(p, 0, pass1, 0, nullptr);
        wgpuRenderPassEncoderSetPipeline(p, m.ground_pipe.get());
        draw_chunks(p, 1u, m.ground_fade_pipe.get());
        if (m.instances && atlas != nullptr && n_below > 0) {
            wgpuRenderPassEncoderSetPipeline(p, m.sprite_pipe.get());
            wgpuRenderPassEncoderSetBindGroup(p, 1, m.empty_bind.get(), 0, nullptr);
            wgpuRenderPassEncoderSetBindGroup(p, 2, atlas, 0, nullptr);
            wgpuRenderPassEncoderSetVertexBuffer(p, 0, m.instances.get(), 0, WGPU_WHOLE_SIZE);
            wgpuRenderPassEncoderDraw(p, 6, n_below, 0, 0);
            ++draw_calls;
            bind_group_sets += 2;
        }
    };
    const auto* sea_now = m.current_sea();
    const bool baked = one_pass && m.sea_bake_pipe && sea_now != nullptr;
    if (baked) {
        m.ensure_baked(sea_now->size);
    }
    if (baked &&
        (m.baked_from != sea_now->sprite_v.get() || m.baked_steps != sea_now->uploaded ||
         time_ms < m.baked_time || time_ms - m.baked_time >= Impl::kBakeEveryMs)) {
        m.baked_from = sea_now->sprite_v.get();
        m.baked_steps = sea_now->uploaded;
        m.baked_time = time_ms;
        std::array<WGPURenderPassColorAttachment, 2> ca;
        for (auto& c : ca) {
            c = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
            c.loadOp = WGPULoadOp_Clear;
            c.storeOp = WGPUStoreOp_Store;
        }
        ca[0].view = m.baked_sprite_v.get();
        ca[1].view = m.baked_filled_v.get();
        WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        rpd.colorAttachmentCount = ca.size();
        rpd.colorAttachments = ca.data();
        rpd.timestampWrites = stamp(TimedPass::Under); // the ground has no pass of its own then
        WGPURenderPassEncoder p = wgpuCommandEncoderBeginRenderPass(enc.get(), &rpd);
        wgpuRenderPassEncoderSetBindGroup(p, 0, pass1, 0, nullptr);
        wgpuRenderPassEncoderSetPipeline(p, m.sea_bake_pipe.get());
        wgpuRenderPassEncoderDraw(p, 3, 1, 0, 0);
        end_pass(p);
    }
    if (!one_pass) {
        WGPURenderPassEncoder p = begin(enc.get(), m.under_v.get(), clear, stamp(TimedPass::Under));
        draw_ground(p, std::min(pass_w, m.under_size.first), std::min(pass_h, m.under_size.second));
        end_pass(p);
    }
    {
        // Pass 2 writes the target itself, or the scene grid a resample reads.
        // Always clear with open-ocean color so outer map corners never flash black.
        WGPUTextureView out = compose_grid ? m.scene_v.get() : target;
        const std::uint32_t vp2_w = compose_grid ? std::min(w, m.scene_size.first) : pass_w;
        const std::uint32_t vp2_h = compose_grid ? std::min(h, m.scene_size.second) : pass_h;
        WGPURenderPassEncoder p = begin(enc.get(), out, clear, stamp(TimedPass::Sea));
        auto setup = [&] {
            wgpuRenderPassEncoderSetViewport(p, 0.0F, 0.0F, static_cast<float>(vp2_w),
                                             static_cast<float>(vp2_h), 0.0F, 1.0F);
            wgpuRenderPassEncoderSetScissorRect(p, 0, 0, vp2_w, vp2_h);
            wgpuRenderPassEncoderSetBindGroup(p, 0, pass2, 0, nullptr);
        };
        if (one_pass) {
            draw_ground(p, vp2_w, vp2_h);
        }
        setup();
        if (baked) {
            wgpuRenderPassEncoderSetBindGroup(p, 3, m.sea_baked_bind.get(), 0, nullptr);
            wgpuRenderPassEncoderSetPipeline(p, m.sea_baked_open_pipe.get());
            draw_chunks(p, 0, nullptr, 0);
            wgpuRenderPassEncoderSetPipeline(p, m.sea_baked_over_pipe.get());
            draw_chunks(p, 0, nullptr, 1);
        } else {
            wgpuRenderPassEncoderSetPipeline(p, one_pass ? m.sea_original_over_pipe.get()
                                                : own    ? m.sea_original_pipe.get()
                                                         : m.sea_pipe.get());
            draw_chunks(p, 0, own ? m.sea_original_fade_pipe.get() : m.sea_fade_pipe.get());
        }
        if (!m.water_highlights.empty() && m.water_hl_pipe) {
            const std::size_t n_hl = m.water_highlights.size();
            const std::size_t hl_bytes = n_hl * 8u;
            if (!m.water_hl_buf || m.water_hl_cap < n_hl) {
                WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
                bd.label = sv("water_highlights");
                bd.usage = WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst;
                bd.size = std::max<std::uint64_t>(256u, hl_bytes);
                m.water_hl_buf = Buffer(wgpuDeviceCreateBuffer(m.dev(), &bd));
                m.water_hl_cap = static_cast<std::size_t>(bd.size / 8u);
            }
            std::vector<float> coords;
            coords.reserve(n_hl * 2u);
            for (const auto& ht : m.water_highlights) {
                coords.push_back(static_cast<float>(ht.tx));
                coords.push_back(static_cast<float>(ht.ty));
            }
            wgpuQueueWriteBuffer(m.queue(), m.water_hl_buf.get(), 0, coords.data(), hl_bytes);
            wgpuRenderPassEncoderSetPipeline(p, m.water_hl_pipe.get());
            wgpuRenderPassEncoderSetVertexBuffer(p, 0, m.water_hl_buf.get(), 0, hl_bytes);
            wgpuRenderPassEncoderDraw(p, 6, static_cast<std::uint32_t>(n_hl), 0, 0);
            ++draw_calls;
        }
        if (timed) {
            // Timed: the objects in a pass of their own over the sea (same picture), so
            // the sea shading's cost is apart from theirs.
            wgpuRenderPassEncoderEnd(p);
            wgpuRenderPassEncoderRelease(p);
            p = begin(enc.get(), out, clear, stamp(TimedPass::Objects), true);
            setup();
        }
        if (m.instances && atlas != nullptr && n_above > 0) {
            wgpuRenderPassEncoderSetPipeline(p, m.sprite_pipe.get());
            wgpuRenderPassEncoderSetBindGroup(p, 1, m.empty_bind.get(), 0, nullptr);
            wgpuRenderPassEncoderSetBindGroup(p, 2, atlas, 0, nullptr);
            // The above-water instances follow the below-water ones: bound
            // at their offset, drawn from instance 0. A first instance of
            // n_below (gpu.rs) needs base-instance support, which wgpu's GL
            // backend may lack (the instances then start at 0: wrong sprites).
            wgpuRenderPassEncoderSetVertexBuffer(
                p, 0, m.instances.get(), std::uint64_t{n_below} * kInstanceBytes, WGPU_WHOLE_SIZE);
            wgpuRenderPassEncoderDraw(p, 6, n_above, 0, 0);
            ++draw_calls;
            bind_group_sets += 2;
        }
        wgpuRenderPassEncoderSetPipeline(p, own ? m.objects_original_pipe.get()
                                                : m.objects_pipe.get());
        draw_chunks(p, 2u);
        WGPUBindGroup patch_frame = nullptr;
        auto& patch_chunks = m.patch_chunks_scratch;
        patch_chunks.clear();
        if (patch != nullptr) {
            if (direct_mode) {
                patch_chunks.push_back(m.direct_objects.vp.chunk_bind.get());
            } else {
                for (const auto& [cx, cy] : visible) {
                    if (!chunk_rect(cx, cy).intersect(patch->rect)) {
                        continue;
                    }
                    if (const auto it = m.chunks.find({group, cx, cy});
                        it != m.chunks.end() && it->second.real) {
                        patch_chunks.push_back(it->second.bind.get());
                    }
                }
            }
            if (!patch_chunks.empty()) {
                patch_frame = m.patch_frame_bind_cached();
                wgpuRenderPassEncoderSetPipeline(p, m.patch_objects_pipe.get());
                wgpuRenderPassEncoderSetBindGroup(p, 0, patch_frame, 0, nullptr);
                wgpuRenderPassEncoderSetBindGroup(p, 2, m.patch_bind.get(), 0, nullptr);
                for (WGPUBindGroup cb_bg : patch_chunks) {
                    wgpuRenderPassEncoderSetBindGroup(p, 1, cb_bg, 0, nullptr);
                    wgpuRenderPassEncoderDraw(p, 6, 1, 0, 0);
                    ++draw_calls;
                    bind_group_sets += 1;
                }
                bind_group_sets += 2;
                // Restore frame pass2 bind group 0 for subsequent passes.
                wgpuRenderPassEncoderSetBindGroup(p, 0, pass2, 0, nullptr);
            }
        }
        if (m.limits.submerged_over_objects) {
            // The sea once more over the submerged object pixels (depth.md §2.3): in
            // both styles now (WATER-SUBMERGED-1) - sea_submerged_fs itself branches on
            // frame.enhanced for the colour, since object_in_water's column-foot
            // heuristic misses tall thin objects like pier poles that this per-pixel
            // pass still covers.
            wgpuRenderPassEncoderSetPipeline(p, own ? m.sea_over_original_pipe.get()
                                                    : m.sea_over_pipe.get());
            draw_chunks(p, kChunkFlagSubmerged);
            if (!patch_chunks.empty() && m.patch_has_submerged) {
                wgpuRenderPassEncoderSetPipeline(p, m.patch_submerged_pipe.get());
                wgpuRenderPassEncoderSetBindGroup(p, 0, patch_frame, 0, nullptr);
                wgpuRenderPassEncoderSetBindGroup(p, 2, m.patch_bind.get(), 0, nullptr);
                for (WGPUBindGroup cb_bg : patch_chunks) {
                    wgpuRenderPassEncoderSetBindGroup(p, 1, cb_bg, 0, nullptr);
                    wgpuRenderPassEncoderDraw(p, 6, 1, 0, 0);
                    ++draw_calls;
                    bind_group_sets += 1;
                }
                bind_group_sets += 2;
                wgpuRenderPassEncoderSetBindGroup(p, 0, pass2, 0, nullptr);
            }
        }
        // Pass 2c: Pixel-exact Range Veil + analytic cyan range border + yellow selected footprint,
        // followed by Pass 2d in-range building highlights — drawn BEFORE animated overlays, live
        // figures, and floating fire/smoke/status VFX (matching the CPU path so selecting a
        // building never hides fires, smoke plumes, flags, or walkers).
        if (range_active && m.range_bind) {
            wgpuRenderPassEncoderSetPipeline(p, m.range_veil_pipe.get());
            wgpuRenderPassEncoderSetBindGroup(p, 1, m.empty_bind.get(), 0, nullptr);
            wgpuRenderPassEncoderSetBindGroup(p, 2, m.empty_bind.get(), 0, nullptr);
            wgpuRenderPassEncoderSetBindGroup(p, 3, m.range_bind.get(), 0, nullptr);
            wgpuRenderPassEncoderDraw(p, 3, 1, 0, 0);
            ++draw_calls;
            bind_group_sets += 3;
            // Pass 2d: Depth-tested uniform highlight on every in-range building (+ rim dimming).
            if (n_hl_drawn > 0 && m.building_hl_pipe && m.hl_atlas_bind && m.hl_buf) {
                wgpuRenderPassEncoderSetPipeline(p, m.building_hl_pipe.get());
                wgpuRenderPassEncoderSetBindGroup(p, 1, m.empty_bind.get(), 0, nullptr);
                wgpuRenderPassEncoderSetBindGroup(p, 2, m.hl_atlas_bind.get(), 0, nullptr);
                wgpuRenderPassEncoderSetBindGroup(p, 3, m.range_bind.get(), 0, nullptr);
                wgpuRenderPassEncoderSetVertexBuffer(
                    p, 0, m.hl_buf.get(), 0,
                    std::uint64_t{n_hl_drawn} * Impl::kHlInstanceBytes);
                wgpuRenderPassEncoderDraw(p, 6, n_hl_drawn, 0, 0);
                ++draw_calls;
                bind_group_sets += 3;
            }
        }
        // Animated building/scenery overlays interleaved with depth-sorted ships, live figures,
        // and fire/combat/status VFX.
        const std::uint32_t n_anim_and_ships = n_anim + n_ships;
        if (m.instances && atlas != nullptr && n_anim_and_ships > 0) {
            wgpuRenderPassEncoderSetPipeline(p, m.sprite_pipe.get());
            wgpuRenderPassEncoderSetBindGroup(p, 1, m.empty_bind.get(), 0, nullptr);
            wgpuRenderPassEncoderSetBindGroup(p, 2, atlas, 0, nullptr);
            wgpuRenderPassEncoderSetVertexBuffer(
                p, 0, m.instances.get(), std::uint64_t{n_below + n_above} * kInstanceBytes,
                WGPU_WHOLE_SIZE);
            wgpuRenderPassEncoderDraw(p, 6, n_anim_and_ships, 0, 0);
            ++draw_calls;
            bind_group_sets += 2;
        }
        if (m.instances && atlas != nullptr && n_overlay > 0) {
            wgpuRenderPassEncoderSetPipeline(p, m.sprite_pipe.get());
            wgpuRenderPassEncoderSetBindGroup(p, 1, m.empty_bind.get(), 0, nullptr);
            wgpuRenderPassEncoderSetBindGroup(p, 2, atlas, 0, nullptr);
            wgpuRenderPassEncoderSetVertexBuffer(
                p, 0, m.instances.get(),
                std::uint64_t{n_below + n_above + n_anim + n_ships} * kInstanceBytes,
                WGPU_WHOLE_SIZE);
            wgpuRenderPassEncoderDraw(p, 6, n_overlay, 0, 0);
            ++draw_calls;
            bind_group_sets += 2;
        }
        if (m.limits.tile_gpu && !compose_grid) {
            open_pass = p;
        } else {
            end_pass(p);
        }
    }
    if (compose_grid) {
        // The composed grid onto the target (struct Scale in gpu.wgsl).
        Bytes u;
        u.f32(static_cast<float>(resample->scale));
        u.f32(static_cast<float>(resample->offset_x));
        u.f32(static_cast<float>(resample->offset_y));
        u.u32(static_cast<std::uint32_t>(resample->filter));
        u.u32(w);
        u.u32(h);
        u.u32(std::clamp(static_cast<std::uint32_t>(std::ceil(1.0 / resample->scale)), 1U,
                         kMaxBoxTaps));
        u.f32(resample->sharpen);
        wgpuQueueWriteBuffer(m.queue(), m.scale_uniform.get(), 0, u.b.data(), u.b.size());
        // Where scale_fs would take scale_bicubic.
        const bool fast = m.scale_fast_pipe && resample->sharpen > 0.0F &&
                          resample->filter != ResampleFilter::Nearest && resample->scale >= 0.78;
        const WGPUBindGroup scale_bind =
            fast ? m.scale_fast_bind_cached() : m.scale_bind_cached();
        WGPURenderPassEncoder p = begin(enc.get(), target, clear, stamp(TimedPass::Resample));
        wgpuRenderPassEncoderSetPipeline(p, fast ? m.scale_fast_pipe.get() : m.scale_pipe.get());
        wgpuRenderPassEncoderSetBindGroup(p, 0, m.empty_bind.get(), 0, nullptr);
        wgpuRenderPassEncoderSetBindGroup(p, 1, m.empty_bind.get(), 0, nullptr);
        wgpuRenderPassEncoderSetBindGroup(p, 2, m.empty_bind.get(), 0, nullptr);
        wgpuRenderPassEncoderSetBindGroup(p, 3, scale_bind, 0, nullptr);
        wgpuRenderPassEncoderDraw(p, 3, 1, 0, 0);
        ++draw_calls;
        bind_group_sets += 4;
        if (m.limits.tile_gpu) {
            open_pass = p;
        } else {
            end_pass(p);
        }
    }
    if (territory_veil != nullptr && territory_veil->mask != nullptr &&
        territory_veil->width > 0 && territory_veil->height > 0 && m.dim_veil_pipe) {
        const std::uint32_t vw = territory_veil->width;
        const std::uint32_t vh = territory_veil->height;
        const bool recreated = !m.dim_veil_tex || m.dim_veil_w != vw || m.dim_veil_h != vh;
        if (recreated) {
            m.dim_veil_tex =
                make_texture(m.dev(), "dim veil", WGPUTextureFormat_R8Unorm, vw, vh, 1,
                             WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst);
            m.dim_veil_view = make_view(m.dim_veil_tex.get(), false);
            const std::array entries = {view_entry(0, m.dim_veil_view.get())};
            WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
            bd.label = sv("dim_veil");
            bd.layout = m.ui_overlay_layout.get();
            bd.entryCount = entries.size();
            bd.entries = entries.data();
            m.dim_veil_bind = BindGroup(wgpuDeviceCreateBindGroup(m.dev(), &bd));
            m.dim_veil_w = vw;
            m.dim_veil_h = vh;
        }
        const bool need_upload = recreated || territory_veil->revision == 0 ||
                                 m.dim_veil_rev != territory_veil->revision ||
                                 m.dim_veil_src != territory_veil->mask;
        if (need_upload) {
            write_layer(m.queue(), m.dim_veil_tex.get(), 0, 0, 0, vw, vh, 1, territory_veil->mask,
                        std::size_t{vw} * vh);
            m.dim_veil_rev = territory_veil->revision;
            m.dim_veil_src = territory_veil->mask;
        }
        WGPURenderPassEncoder p = begin_final();
        wgpuRenderPassEncoderSetPipeline(p, m.dim_veil_pipe.get());
        wgpuRenderPassEncoderSetBindGroup(p, 0, m.empty_bind.get(), 0, nullptr);
        wgpuRenderPassEncoderSetBindGroup(p, 1, m.empty_bind.get(), 0, nullptr);
        wgpuRenderPassEncoderSetBindGroup(p, 2, m.empty_bind.get(), 0, nullptr);
        wgpuRenderPassEncoderSetBindGroup(p, 3, m.dim_veil_bind.get(), 0, nullptr);
        wgpuRenderPassEncoderDraw(p, 3, 1, 0, 0);
        ++draw_calls;
        bind_group_sets += 4;
        end_final(p);
    }
    if (const std::uint32_t n =
            resample != nullptr && resample->out_w > 0 && resample->out_h > 0
                ? m.upload_markers(resample->out_w, resample->out_h)
                : m.upload_markers(static_cast<std::uint32_t>(view.w),
                                   static_cast<std::uint32_t>(view.h));
        n > 0) {
        WGPURenderPassEncoder p = begin_final();
        wgpuRenderPassEncoderSetPipeline(p, m.marker_pipe.get());
        wgpuRenderPassEncoderSetBindGroup(p, 0, m.empty_bind.get(), 0, nullptr);
        wgpuRenderPassEncoderSetBindGroup(p, 1, m.empty_bind.get(), 0, nullptr);
        wgpuRenderPassEncoderSetBindGroup(p, 2, m.empty_bind.get(), 0, nullptr);
        wgpuRenderPassEncoderSetBindGroup(p, 3, m.marker_bind.get(), 0, nullptr);
        wgpuRenderPassEncoderSetVertexBuffer(p, 0, m.marker_buf.get(), 0, std::uint64_t{n} * 32);
        wgpuRenderPassEncoderDraw(p, 6, n, 0, 0);
        ++draw_calls;
        bind_group_sets += 4;
        end_final(p);
    }
    const assets::Rgba* flt_overlay = std::exchange(m.pending_float_overlay, nullptr);
    const std::uint64_t flt_rev = std::exchange(m.pending_float_rev, std::uint64_t{0});
    const auto flt_rows = std::exchange(m.pending_float_rows, std::nullopt);
    const bool has_base_ui =
        ui_overlay != nullptr && ui_overlay->width > 0 && ui_overlay->height > 0;
    const bool has_float_ui =
        flt_overlay != nullptr && flt_overlay->width > 0 && flt_overlay->height > 0;
    if (has_base_ui || has_float_ui) {
        bool scaled = false;
        std::optional<std::array<int, 4>> rect;
        if (has_base_ui) {
            const auto uw = static_cast<std::uint32_t>(ui_overlay->width);
            const auto uh = static_cast<std::uint32_t>(ui_overlay->height);
            const bool recreated = !m.ui_overlay_tex || m.ui_overlay_w != uw || m.ui_overlay_h != uh;
            if (recreated) {
                m.ui_overlay_tex =
                    make_texture(m.dev(), "ui overlay", WGPUTextureFormat_RGBA8Unorm, uw, uh, 1,
                                 WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst);
                m.ui_overlay_view = make_view(m.ui_overlay_tex.get(), false);
                const std::array entries = {view_entry(0, m.ui_overlay_view.get())};
                WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
                bd.label = sv("ui_overlay");
                bd.layout = m.ui_overlay_layout.get();
                bd.entryCount = entries.size();
                bd.entries = entries.data();
                m.ui_overlay_bind = BindGroup(wgpuDeviceCreateBindGroup(m.dev(), &bd));
                const std::array scaled_entries = {
                    buffer_entry(0, m.ui_scaled_uniform.get(), kScaleBytes),
                    view_entry(1, m.ui_overlay_view.get())};
                bd.label = sv("ui_overlay scaled");
                bd.layout = m.scale_layout.get();
                bd.entryCount = scaled_entries.size();
                bd.entries = scaled_entries.data();
                m.ui_scaled_bind = BindGroup(wgpuDeviceCreateBindGroup(m.dev(), &bd));
                m.ui_overlay_w = uw;
                m.ui_overlay_h = uh;
            }
            rect = std::exchange(m.ui_overlay_rect, std::nullopt);
            scaled = rect && (*rect)[2] > (*rect)[0] && (*rect)[3] > (*rect)[1];
            if (scaled) {
                Bytes u; // struct UiScale in gpu.wgsl
                for (const int v : *rect) {
                    u.f32(static_cast<float>(v));
                }
                u.u32(uw);
                u.u32(uh);
                u.u32(0);
                u.u32(0);
                wgpuQueueWriteBuffer(m.queue(), m.ui_scaled_uniform.get(), 0, u.b.data(),
                                     u.b.size());
            }
            // Skip full-screen PCIe upload when caller supplies a matching non-zero revision.
            m.upload_overlay(*ui_overlay, ui_overlay_revision, recreated);
        } else {
            m.ui_overlay_rect.reset();
        }
        if (has_float_ui) {
            const auto fw = static_cast<std::uint32_t>(flt_overlay->width);
            const auto fh = static_cast<std::uint32_t>(flt_overlay->height);
            const bool flt_recreated =
                !m.ui_float_tex || m.ui_float_w != fw || m.ui_float_h != fh;
            if (flt_recreated) {
                m.ui_float_tex =
                    make_texture(m.dev(), "ui float overlay", WGPUTextureFormat_RGBA8Unorm, fw, fh,
                                 1, WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst);
                m.ui_float_view = make_view(m.ui_float_tex.get(), false);
                const std::array entries = {view_entry(0, m.ui_float_view.get())};
                WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
                bd.label = sv("ui_float_overlay");
                bd.layout = m.ui_overlay_layout.get();
                bd.entryCount = entries.size();
                bd.entries = entries.data();
                m.ui_float_bind = BindGroup(wgpuDeviceCreateBindGroup(m.dev(), &bd));
                m.ui_float_w = fw;
                m.ui_float_h = fh;
            }
            m.upload_float_overlay(*flt_overlay, flt_rev, flt_rows, flt_recreated);
        }
        WGPURenderPassEncoder p = begin_final();
        wgpuRenderPassEncoderSetBindGroup(p, 0, m.empty_bind.get(), 0, nullptr);
        wgpuRenderPassEncoderSetBindGroup(p, 1, m.empty_bind.get(), 0, nullptr);
        wgpuRenderPassEncoderSetBindGroup(p, 2, m.empty_bind.get(), 0, nullptr);
        if (has_base_ui) {
            const bool blocks = m.limits.tile_gpu;
            const std::uint32_t n_blocks =
                blocks ? m.upload_ui_blocks(m.ui_overlay_w, m.ui_overlay_h, win_w, win_h,
                                            scaled ? rect : std::nullopt)
                       : 0;
            wgpuRenderPassEncoderSetPipeline(
                p, blocks ? (scaled ? m.ui_block_scaled_pipe.get() : m.ui_block_pipe.get())
                          : (scaled ? m.ui_scaled_pipe.get() : m.ui_overlay_pipe.get()));
            wgpuRenderPassEncoderSetBindGroup(
                p, 3, scaled ? m.ui_scaled_bind.get() : m.ui_overlay_bind.get(), 0, nullptr);
            if (!blocks) {
                wgpuRenderPassEncoderDraw(p, 3, 1, 0, 0);
            } else if (n_blocks > 0) {
                wgpuRenderPassEncoderSetVertexBuffer(p, 0, m.ui_block_buf.get(), 0,
                                                     std::uint64_t{n_blocks} * 16);
                wgpuRenderPassEncoderDraw(p, 6, n_blocks, 0, 0);
            }
            ++draw_calls;
            bind_group_sets += 4;
        }
        if (has_float_ui) {
            wgpuRenderPassEncoderSetPipeline(p, m.ui_overlay_pipe.get());
            wgpuRenderPassEncoderSetBindGroup(p, 3, m.ui_float_bind.get(), 0, nullptr);
            wgpuRenderPassEncoderDraw(p, 3, 1, 0, 0);
            ++draw_calls;
            bind_group_sets += (has_base_ui ? 1u : 4u);
        }
        end_final(p);
    }
    if (open_pass != nullptr) {
        end_pass(open_pass);
    }
    if (timed) {
        m.resolve_timestamps(enc.get());
    }
    stats.record_ms = lap();
    Impl::SubmitTimes times;
    m.submit(enc.get(), "frame", measure_cpu_time, &times, m.limits.validate_submits);
    // Reclaim completed wgpu-core command buffers, staging uploads, and released textures/views
    // at ~60 Hz cadence without colliding with warm_thread's Vulkan texture allocations.
    if (!m.warm_creating.load(std::memory_order_acquire)) {
        const auto now_poll = Clock::now();
        if (m.last_poll.time_since_epoch().count() == 0 || ++m.frames_since_poll >= 4u ||
            std::chrono::duration<double, std::milli>(now_poll - m.last_poll).count() >= 16.0) {
            wgpuDevicePoll(m.dev(), 0U, nullptr);
            m.last_poll = now_poll;
            m.frames_since_poll = 0u;
        }
    }
    stats.finish_ms = times.finish;
    stats.finish_cpu_ms = times.finish_cpu_ms;
    stats.finish_cpu_cycles = times.finish_cpu_cycles;
    stats.finish_at_ns = times.finish_at_ns;
    stats.scope_ms = times.scope;
    stats.queue_ms = times.queue;
    stats.release_ms = std::max(0.0, lap() - times.finish - times.scope - times.queue);
    stats.encode_ms = ms_since(t);
    stats.total_ms = ms_since(start);
    stats.draw_calls = draw_calls;
    stats.bind_group_sets = bind_group_sets;
    // ZOOM-SMOOTH-3d item 1: read after finish() has returned, not before it (3c review F1) - a
    // section that starts, ends, or both during finish() is now visible to this snapshot.
    stats.prewarm_sections = m.prewarm_ring.snapshot();
    if (m.fluid) {
        stats.fluid_build_sections = m.fluid->build_snapshot();
        stats.fluid_release_sections = m.fluid->release_snapshot();
    }
    stats.sections_read_at_ns = Clock::now().time_since_epoch().count();
    // A frame without uploads or placeholders lets the pre-creation thread make
    // one plane (Impl::warm_mutex); a busy frame leaves the allocator alone.
    if (m.limits.prewarm_chunks > 0) {
        {
            // Under the mutex, or the wake-up can be lost between the thread's
            // predicate check and its wait; the thread holds it only briefly.
            const std::lock_guard lock(m.warm_mutex);
            stats.idle_planes += m.warm_planes.size();
            if (stats.chunks_uploaded == 0 && stats.chunks_prefetched == 0 &&
                stats.gpu_built_chunks == 0 && stats.chunks_not_on_gpu == 0 &&
                stats.placeholders == 0 && !stats.fluid_setting_up) {
                // A 4K jump can consume over 700 planes. One texture per
                // frame cannot refill even a single view between two clicks.
                // Refill at most one depth-enabled chunk on an idle frame.
                const bool refill = m.limits.prewarm_world &&
                                    m.adapter_type == WGPUAdapterType_DiscreteGPU;
                m.warm_remaining.store(refill ? 2u : 1u);
                m.warm_cv.notify_one();
            }
        }
    }
    return stats;
}

void GpuFrame::present_overlay(WGPUTextureView target, const assets::Rgba& ui_overlay,
                               std::uint64_t ui_overlay_revision) {
    Impl& m = *impl_;
    if (ui_overlay.width == 0 || ui_overlay.height == 0 || target == nullptr) {
        return;
    }
    const auto uw = static_cast<std::uint32_t>(ui_overlay.width);
    const auto uh = static_cast<std::uint32_t>(ui_overlay.height);
    const bool recreated = !m.ui_overlay_tex || m.ui_overlay_w != uw || m.ui_overlay_h != uh;
    if (recreated) {
        m.ui_overlay_tex =
            make_texture(m.dev(), "ui overlay", WGPUTextureFormat_RGBA8Unorm, uw, uh, 1,
                         WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst);
        m.ui_overlay_view = make_view(m.ui_overlay_tex.get(), false);
        const std::array entries = {view_entry(0, m.ui_overlay_view.get())};
        WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        bd.label = sv("ui_overlay");
        bd.layout = m.ui_overlay_layout.get();
        bd.entryCount = entries.size();
        bd.entries = entries.data();
        m.ui_overlay_bind = BindGroup(wgpuDeviceCreateBindGroup(m.dev(), &bd));
        const std::array scaled_entries = {
            buffer_entry(0, m.ui_scaled_uniform.get(), kScaleBytes),
            view_entry(1, m.ui_overlay_view.get())};
        bd.label = sv("ui_overlay scaled");
        bd.layout = m.scale_layout.get();
        bd.entryCount = scaled_entries.size();
        bd.entries = scaled_entries.data();
        m.ui_scaled_bind = BindGroup(wgpuDeviceCreateBindGroup(m.dev(), &bd));
        m.ui_overlay_w = uw;
        m.ui_overlay_h = uh;
    }
    const auto rect = std::exchange(m.ui_overlay_rect, std::nullopt);
    const bool scaled = rect && (*rect)[2] > (*rect)[0] && (*rect)[3] > (*rect)[1];
    if (scaled) {
        Bytes u; // struct UiScale in gpu.wgsl
        for (const int v : *rect) {
            u.f32(static_cast<float>(v));
        }
        u.u32(uw);
        u.u32(uh);
        u.u32(0);
        u.u32(0);
        wgpuQueueWriteBuffer(m.queue(), m.ui_scaled_uniform.get(), 0, u.b.data(), u.b.size());
    }
    const assets::Rgba* flt_overlay = std::exchange(m.pending_float_overlay, nullptr);
    const std::uint64_t flt_rev = m.pending_float_rev;
    const auto flt_rows = std::exchange(m.pending_float_rows, std::nullopt);
    const bool has_float_ui =
        flt_overlay != nullptr && flt_overlay->width > 0 && flt_overlay->height > 0;
    if (has_float_ui) {
        const auto fw = static_cast<std::uint32_t>(flt_overlay->width);
        const auto fh = static_cast<std::uint32_t>(flt_overlay->height);
        const bool flt_recreated = !m.ui_float_tex || m.ui_float_w != fw || m.ui_float_h != fh;
        if (flt_recreated) {
            m.ui_float_tex =
                make_texture(m.dev(), "ui float overlay", WGPUTextureFormat_RGBA8Unorm, fw, fh, 1,
                             WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst);
            m.ui_float_view = make_view(m.ui_float_tex.get(), false);
            const std::array entries = {view_entry(0, m.ui_float_view.get())};
            WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
            bd.label = sv("ui_float_overlay");
            bd.layout = m.ui_overlay_layout.get();
            bd.entryCount = entries.size();
            bd.entries = entries.data();
            m.ui_float_bind = BindGroup(wgpuDeviceCreateBindGroup(m.dev(), &bd));
            m.ui_float_w = fw;
            m.ui_float_h = fh;
        }
        m.upload_float_overlay(*flt_overlay, flt_rev, flt_rows, flt_recreated);
    }
    m.upload_overlay(ui_overlay, ui_overlay_revision, recreated);
    WGPUCommandEncoderDescriptor ed = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
    ed.label = sv("ui_overlay_only");
    const CommandEncoder enc(wgpuDeviceCreateCommandEncoder(m.dev(), &ed));
    const WGPUColor clear = {0.0, 0.0, 0.0, 1.0};
    WGPURenderPassEncoder p = begin(enc.get(), target, clear, nullptr, false);
    wgpuRenderPassEncoderSetPipeline(p,
                                     scaled ? m.ui_scaled_pipe.get() : m.ui_overlay_pipe.get());
    wgpuRenderPassEncoderSetBindGroup(p, 0, m.empty_bind.get(), 0, nullptr);
    wgpuRenderPassEncoderSetBindGroup(p, 1, m.empty_bind.get(), 0, nullptr);
    wgpuRenderPassEncoderSetBindGroup(p, 2, m.empty_bind.get(), 0, nullptr);
    wgpuRenderPassEncoderSetBindGroup(
        p, 3, scaled ? m.ui_scaled_bind.get() : m.ui_overlay_bind.get(), 0, nullptr);
    wgpuRenderPassEncoderDraw(p, 3, 1, 0, 0);
    if (has_float_ui) {
        wgpuRenderPassEncoderSetPipeline(p, m.ui_overlay_pipe.get());
        wgpuRenderPassEncoderSetBindGroup(p, 3, m.ui_float_bind.get(), 0, nullptr);
        wgpuRenderPassEncoderDraw(p, 3, 1, 0, 0);
    }
    wgpuRenderPassEncoderEnd(p);
    wgpuRenderPassEncoderRelease(p);
    m.submit(enc.get(), "ui_overlay_only", false, nullptr, m.limits.validate_submits);
    if (!m.warm_creating.load(std::memory_order_acquire)) {
        const auto now_poll = Clock::now();
        if (m.last_poll.time_since_epoch().count() == 0 || ++m.frames_since_poll >= 4u ||
            std::chrono::duration<double, std::milli>(now_poll - m.last_poll).count() >= 16.0) {
            wgpuDevicePoll(m.dev(), 0U, nullptr);
            m.last_poll = now_poll;
            m.frames_since_poll = 0u;
        }
    }
}

GpuFrame::ChunkGpuState GpuFrame::chunk_state(const ChunkKey& key) const {
    ChunkGpuState s;
    if (const auto it = impl_->chunks.find(key); it != impl_->chunks.end() && it->second.real) {
        s.serial = it->second.serial;
    }
    s.staging = impl_->staged.contains(key);
    s.fading = impl_->fading.contains(key);
    return s;
}

void GpuFrame::set_test_hold_uploads(bool hold) {
    impl_->test_hold_uploads = hold;
}

bool GpuFrame::work_pending() const {
    return impl_->uploads_pending || !impl_->fading.empty();
}

void GpuFrame::reset_chunks() {
    ensure_ready();
    Impl& m = *impl_;
    m.body_gaps.clear();
    while (!m.staged.empty()) {
        m.drop_staged(m.staged.begin());
    }
    while (!m.chunks.empty()) {
        m.drop_chunk(m.chunks.begin());
    }
    for (auto& rs : m.rot_slots) {
        for (auto& [k, ch] : rs.chunks) {
            m.recycle_chunk_planes(ch);
        }
        rs.chunks.clear();
        rs.last_used = 0;
    }
    m.pool_planes.store(m.plane_pool.size());
    m.active_rot_slot = 0;
    m.rot_slot_seq = 0;
    m.park_box_fresh = false;
    m.prefetch.clear();
    m.fading.clear();
    m.released_holds.clear();
    m.uploads_pending = false;
    m.invalidate_frame_bind_caches();
    m.patch_serial = 0;
    m.dim_veil_rev = 0;
    m.dim_veil_src = nullptr;
    m.hl_cache_scene_gen = 0;
    m.hl_cache_ft = nullptr;
    m.hl_cache_rev = 0;
    m.hl_count = 0;
    m.hl_cached_recs.clear();
    m.hl_atlas_bind.reset();
    m.hl_sig_atlas = nullptr;
    m.hl_sig_atlas_z = nullptr;
    m.hl_cache_atlas = nullptr;
    if (m.cb.residency) {
        m.cb.residency.emplace(m.limits.atlas_size, m.cb_atlas_budget_bytes(), 5u);
    }
    if (m.atlas) {
        m.atlas->bad_sprites.clear();
    }
    m.cb.frame_cpu.clear();
    m.cb.frame_dirty.clear();
    m.cb.frame_buf.reset();
    m.cb.frame_cap = 0;
    m.cb.keel_off.clear();
    m.cb.keel_cpu.clear();
    m.cb.keel_buf.reset();
    m.cb.keel_cap = 0;
    m.cb.keel_uploaded = 0;
    m.scratch.bind.reset();
    m.scratch.sig_frame = nullptr;
    m.scratch.sig_keel = nullptr;
    m.scratch.sig_atlas = nullptr;
    m.scratch.sig_atlas_z = nullptr;
    m.invalidate_direct_caches(true);
    if (m.fluid) {
        m.fluid->drop_window();
    }
    wgpuDevicePoll(m.dev(), 0U, nullptr);
    wgpuInstanceProcessEvents(m.ref->instance.get());
    m.burst_upload = true;
    m.burst_budget_ms = 0.0;
}

void GpuFrame::set_chunk_deadline(std::chrono::steady_clock::time_point deadline) {
    impl_->chunk_deadline = deadline;
}

void GpuFrame::request_initial_burst(double max_ms) {
    impl_->burst_upload = true;
    impl_->burst_budget_ms = std::max(0.0, max_ms);
}

void GpuFrame::trim_memory() {
    ensure_ready();
    Impl& m = *impl_;
    for (std::size_t i = 0; i < m.rot_slots.size(); ++i) {
        if (i != m.active_rot_slot) {
            m.rot_slots[i].chunks.clear();
            m.rot_slots[i].has_target = false;
        }
    }
    for (auto it = m.chunks.begin(); m.park_box_fresh && it != m.chunks.end();) {
        const auto& [g, cx, cy] = it->first;
        const bool keep = g == m.park_group && cx >= m.park_box[0] && cy >= m.park_box[1] &&
                          cx <= m.park_box[2] && cy <= m.park_box[3];
        it = keep ? std::next(it) : m.drop_chunk(it);
    }
    m.plane_pool.clear();
    m.uniform_pool.clear();
    m.pool_planes.store(0);
    std::vector<Impl::Plane> warm;
    {
        const std::lock_guard lock(m.warm_mutex);
        m.warm_remaining.store(0); // the next quiet frame starts it again
        warm.swap(m.warm_planes);
        m.warm_count = {};
    }
    warm.clear();
    wait(); // the device frees a texture once the GPU is done with it
}

void GpuFrame::switch_rotation_slot(std::uint8_t slot) {
    Impl& m = *impl_;
    slot &= 3U;
    if (slot == m.active_rot_slot) {
        return;
    }
    while (!m.staged.empty()) {
        m.drop_staged(m.staged.begin());
    }
    m.fading.clear();
    m.suppress_next_fade = true;
    // Park the outgoing slot's last view and a one-chunk margin (what a turn back shows first;
    // the rest of its CPU cache comes back through sync_chunks' prefetch). Parking all of it
    // (~400 chunks after a zoom tour) left no room under the cap for any other slot.
    for (auto it = m.chunks.begin(); m.park_box_fresh && it != m.chunks.end();) {
        const auto& [g, cx, cy] = it->first;
        const bool keep = g == m.park_group && cx >= m.park_box[0] - 1 &&
                          cy >= m.park_box[1] - 1 && cx <= m.park_box[2] + 1 &&
                          cy <= m.park_box[3] + 1;
        it = keep ? std::next(it) : m.drop_chunk(it);
    }
    const bool parked_fresh = m.park_box_fresh;
    const std::size_t parked_group = m.park_group;
    const std::array<int, 4> parked_box{m.park_box[0] - 1, m.park_box[1] - 1,
                                        m.park_box[2] + 1, m.park_box[3] + 1};
    m.park_box_fresh = false;
    // Shared atlases, FrameTable & seas stay warm.
    m.rot_slots[m.active_rot_slot].chunks = std::move(m.chunks);
    m.rot_slots[m.active_rot_slot].last_used = ++m.rot_slot_seq;
    m.rot_slots[m.active_rot_slot].has_target = parked_fresh;
    m.rot_slots[m.active_rot_slot].target_group = parked_group;
    m.rot_slots[m.active_rot_slot].target_box = parked_box;
    m.chunks.clear();
    // Restore incoming slot's GPU chunks.
    m.active_rot_slot = slot;
    m.chunks = std::move(m.rot_slots[slot].chunks);
    m.rot_slots[slot].chunks.clear();
    m.rot_slots[slot].has_target = false;
    m.rot_slots[slot].last_used = ++m.rot_slot_seq;
    // Reclaim obsolete parked keys outside target rectangles before whole-slot LRU eviction.
    (void)m.reclaim_all_obsolete_parked();
    while (m.rot_chunk_total() > m.rot_chunk_cap() || m.rot_chunk_bytes() > m.rot_byte_cap()) {
        std::size_t victim = m.rot_slots.size();
        std::uint64_t oldest = std::numeric_limits<std::uint64_t>::max();
        for (std::size_t i = 0; i < m.rot_slots.size(); ++i) {
            if (i == m.active_rot_slot || m.rot_slots[i].chunks.empty()) {
                continue;
            }
            if (m.rot_slots[i].last_used < oldest) {
                oldest = m.rot_slots[i].last_used;
                victim = i;
            }
        }
        if (victim >= m.rot_slots.size()) {
            break;
        }
        m.parked_evictions_total += m.rot_slots[victim].chunks.size();
        for (auto& [k, ch] : m.rot_slots[victim].chunks) {
            m.recycle_chunk_planes(ch);
        }
        m.rot_slots[victim].chunks.clear();
        m.pool_planes.store(m.plane_pool.size());
    }
    m.uploads_pending = false;
    m.invalidate_frame_bind_caches();
    m.patch_serial = 0;
    m.dim_veil_rev = 0;
    m.dim_veil_src = nullptr;
    m.hl_cache_scene_gen = 0;
    m.hl_cache_ft = nullptr;
    m.hl_cache_rev = 0;
    m.hl_count = 0;
    m.hl_cached_recs.clear();
    m.hl_atlas_bind.reset();
    m.hl_sig_atlas = nullptr;
    m.hl_sig_atlas_z = nullptr;
    m.hl_cache_atlas = nullptr;
    m.invalidate_direct_caches(false);
    if (m.fluid) {
        m.fluid->drop_window();
    }
    // Warm resident chunks skip uploads cleanly via serial check; newly visible chunks stream
    // under the normal per-frame upload/atlas budget rather than bursting synchronously (F1).
    m.burst_upload = false;
}

void GpuFrame::set_rotation_slot_target(std::uint8_t slot, std::size_t group, Rect view) {
    Impl& m = *impl_;
    slot &= 3U;
    if (slot == m.active_rot_slot) {
        return;
    }
    const auto vis = visible_chunks(view);
    Impl::set_slot_target_from_vis(m.rot_slots[slot], group, vis);
    (void)m.reclaim_obsolete_in_slot(slot);
}

GpuFrame::ParkedCacheStats GpuFrame::parked_cache_stats() const {
    const Impl& m = *impl_;
    return ParkedCacheStats{
        m.parked_uploads_total,
        m.parked_evictions_total,
        m.rot_chunk_total(),
        m.rot_chunk_bytes(),
    };
}

std::size_t GpuFrame::prefetch_rotation_slot(std::uint8_t slot, const FrameRenderer& frames,
                                             const Scene& scene, Rect view, std::size_t group,
                                             std::size_t max_uploads, bool requested) {
    ensure_ready();
    Impl& m = *impl_;
    slot &= 3U;
    if (slot == m.active_rot_slot) {
        return 0;
    }
    // GpuList builds read the frame table and a derived level's out-of-scene test reads the
    // scene, as in render(); both dropped (and the shown renderer's levels kept) on every way out.
    struct Restore {
        Impl& m;
        const ZoomLevels* levels;
        ~Restore() {
            m.cb.ft = nullptr;
            m.sync_scene = nullptr;
            m.levels = levels;
        }
    } restore{m, m.levels};
    m.cb.ft = &scene.frame_table;
    m.sync_scene = &scene;
    m.levels = &frames.levels();
    // Built the way sync_chunks builds a visible chunk: a derived GpuList level is reduced from
    // its GPU-built children, a chunk with objects runs the compute pass (its atlas frames first).
    const bool gpu_derived = group >= m.levels->built_count() && group < m.levels->size() &&
                             render::gpu_objects(frames.chunk_builder);
    auto& dst = m.rot_slots[slot].chunks;
    const auto vis = visible_chunks(view);
    // Review #5: update this slot's target rect and reclaim obsolete keys across ALL parked slots
    // first so moving the camera never causes live angles to evict each other while stale keys sit.
    Impl::set_slot_target_from_vis(m.rot_slots[slot], group, vis);
    (void)m.reclaim_all_obsolete_parked();

    std::size_t cpu_unready = 0;
    std::size_t gpu_needed = 0;
    std::size_t new_entries = 0;
    for (const auto& [cx, cy] : vis) {
        const ChunkKey key{group, cx, cy};
        const render::Chunk* c = frames.chunk(key);
        if (c == nullptr || frames.is_dirty(key)) {
            ++cpu_unready;
            continue;
        }
        const auto it = dst.find(key);
        if (it == dst.end()) {
            ++gpu_needed;
            ++new_entries;
        } else if (!it->second.real || it->second.serial != c->serial) {
            ++gpu_needed;
        }
    }
    if (gpu_needed == 0) {
        return cpu_unready;
    }

    const std::size_t base_cap = m.rot_chunk_cap();
    const std::uint64_t base_byte_cap = m.rot_byte_cap();
    const std::size_t cap = requested ? std::max(base_cap, vis.size()) : base_cap;
    const std::uint64_t byte_cap =
        requested ? std::max(base_byte_cap, std::uint64_t{vis.size()} * kChunkPlaneBytes)
                  : base_byte_cap;
    const bool single_neighbor =
        m.limits.single_parked_neighbor || m.adapter_type == WGPUAdapterType_CPU;

    std::size_t total = m.rot_chunk_total();
    std::uint64_t parked_bytes = m.rot_chunk_bytes();
    if (!requested) {
        // On limited devices (CPU/software or single_parked_neighbor), speculatively prepare at
        // most one neighbor slot so parked slots never thrash each other.
        if (single_neighbor) {
            for (std::size_t i = 0; i < m.rot_slots.size(); ++i) {
                if (i != m.active_rot_slot && i != slot && !m.rot_slots[i].chunks.empty()) {
                    return cpu_unready + gpu_needed;
                }
            }
        }
        // Stop lower-priority speculation cleanly if this view cannot fit without evicting
        // another parked slot's live target keys.
        if (total + new_entries > cap || parked_bytes >= byte_cap) {
            return cpu_unready + gpu_needed;
        }
    }

    auto evict_other_parked_slot = [&]() -> bool {
        std::size_t victim = m.rot_slots.size();
        std::uint64_t oldest = std::numeric_limits<std::uint64_t>::max();
        for (std::size_t i = 0; i < m.rot_slots.size(); ++i) {
            if (i == m.active_rot_slot || i == slot || m.rot_slots[i].chunks.empty()) {
                continue;
            }
            if (m.rot_slots[i].last_used < oldest) {
                oldest = m.rot_slots[i].last_used;
                victim = i;
            }
        }
        if (victim >= m.rot_slots.size()) {
            return false;
        }
        m.parked_evictions_total += m.rot_slots[victim].chunks.size();
        for (auto& [k, ch] : m.rot_slots[victim].chunks) {
            m.recycle_chunk_planes(ch);
        }
        m.rot_slots[victim].chunks.clear();
        m.pool_planes.store(m.plane_pool.size());
        return true;
    };

    std::size_t left = 0;
    std::size_t done = 0;
    for (const auto& [cx, cy] : vis) {
        const ChunkKey key{group, cx, cy};
        const render::Chunk* c = frames.chunk(key);
        if (c == nullptr || frames.is_dirty(key)) {
            ++left; // S-06 / review #4: absent or dirty CPU chunk is NOT ready!
            continue;
        }
        const auto it = dst.find(key);
        if (it != dst.end() && it->second.real && it->second.serial == c->serial) {
            continue;
        }
        if (it == dst.end() && (total >= cap || parked_bytes >= byte_cap)) {
            if (requested) {
                while ((total >= cap || parked_bytes >= byte_cap) && evict_other_parked_slot()) {
                    total = m.rot_chunk_total();
                    parked_bytes = m.rot_chunk_bytes();
                }
            }
            if (total >= cap || parked_bytes >= byte_cap) {
                ++left; // S-06: cap-blocked chunk is NOT ready; never report 0 outstanding!
                continue;
            }
        }
        if (done >= max_uploads) {
            ++left;
            continue;
        }
        std::optional<Impl::Chunk> got;
        if (gpu_derived) {
            got = m.build_derived_gpu(key, *c, frames);
        } else if (c->draws && c->draws->object_count() > 0) {
            const Impl::CbReady ready = m.cb_prepare(*c);
            if (ready == Impl::CbReady::Ready) {
                got = m.upload_chunk(key, c);
                ++m.cb.built;
            } else if (ready == Impl::CbReady::Fallback) {
                ++m.cb.fallbacks;
                got = m.cb_cpu_fallback(key, *c);
            }
        } else {
            got = m.upload_chunk(key, c);
        }
        if (!got) {
            ++left; // atlas frames or children not resident yet: a later frame
            done = max_uploads;
            continue;
        }
        const std::uint64_t new_bytes = Impl::chunk_gpu_bytes(*got);
        if (it != dst.end()) {
            const std::uint64_t old_bytes = Impl::chunk_gpu_bytes(it->second);
            m.replace_chunk(it->second, std::move(*got));
            parked_bytes = parked_bytes - std::min(parked_bytes, old_bytes) + new_bytes;
        } else {
            dst.emplace(key, std::move(*got));
            ++total;
            parked_bytes += new_bytes;
        }
        ++m.parked_uploads_total;
        m.rot_slots[slot].last_used = ++m.rot_slot_seq;
        ++done;
    }
    return left;
}

bool GpuFrame::rotation_slot_ready(std::uint8_t slot, const FrameRenderer& frames,
                                   std::size_t group, Rect view) const {
    if (group >= frames.levels().size() || view.w <= 0 || view.h <= 0) {
        return false;
    }
    const Impl& m = *impl_;
    slot &= 3U;
    const auto& map = (slot == m.active_rot_slot) ? m.chunks : m.rot_slots[slot].chunks;
    for (const auto& [cx, cy] : visible_chunks(view)) {
        const ChunkKey key{group, cx, cy};
        const render::Chunk* c = frames.chunk(key);
        if (c == nullptr || frames.is_dirty(key)) {
            return false;
        }
        const auto it = map.find(key);
        if (it == map.end() || !it->second.real || it->second.serial != c->serial) {
            return false;
        }
    }
    return true;
}

void GpuFrame::warm_zoom_targets(std::uint32_t win_w, std::uint32_t win_h) {
    if (win_w == 0 || win_h == 0) {
        return;
    }
    if (impl_->limits.tile_gpu) {
        impl_->ensure_under(win_w, win_h, win_w, win_h);
        impl_->ensure_scene(win_w, win_h, win_w, win_h);
        return;
    }
    // ensure_under/ensure_scene multiply by 5/4; cap input so allocated texture stays <= max_tex_2d.
    const std::uint32_t max_prewarm_axis = std::max<std::uint32_t>(1u, (impl_->max_tex_2d * 4u) / 5u);
    const std::uint32_t zw = std::min(max_prewarm_axis, std::max(win_w, win_w * 3 / 2));
    const std::uint32_t zh = std::min(max_prewarm_axis, std::max(win_h, win_h * 3 / 2));
    impl_->ensure_under(zw, zh, win_w, win_h);
    impl_->ensure_scene(zw, zh, std::min(win_w, max_prewarm_axis),
                        std::min(win_h, max_prewarm_axis));
}

bool GpuFrame::group_ready(const Scene& scene, std::size_t group) const {
    if (const auto it = impl_->seas.find(group);
        it != impl_->seas.end() && it->second.uploaded >= it->second.steps) {
        return true;
    }
    if (!scene.sea_built(group)) {
        return false;
    }
    if (scene.sea_if_ready(group) == nullptr) {
        // No sea pattern for this group: nothing to upload.
        return true;
    }
    return false;
}

bool GpuFrame::view_ready(const FrameRenderer& frames, std::size_t group, Rect view) const {
    if (group >= frames.levels().size() || view.w <= 0 || view.h <= 0) {
        return false;
    }
    for (const auto& [cx, cy] : visible_chunks(view)) {
        const ChunkKey key{group, cx, cy};
        const auto it = impl_->chunks.find(key);
        if (it == impl_->chunks.end() || !it->second.real || frames.chunk(key) == nullptr) {
            return false;
        }
    }
    return true;
}

void GpuFrame::wait() const {
    wait_idle(impl_->ref->instance.get(), impl_->dev(), impl_->queue());
}

RiverQuality GpuFrame::river_quality() const {
    return impl_->quality;
}

double GpuFrame::fluid_max_cells_per_px() const {
    return impl_->fluid_cells_cap;
}

const std::vector<RiverCost>& GpuFrame::river_costs() const {
    return impl_->costs;
}

const std::string& GpuFrame::river_tier_note() const {
    return impl_->tier_note;
}

std::optional<double> GpuFrame::sea_pass_ms() {
    return impl_->read_timestamps();
}

std::optional<double> GpuFrame::frame_gpu_ms() const {
    return impl_->last_frame_ms;
}

std::optional<GpuPassTimes> GpuFrame::pass_gpu_ms() const {
    return impl_->last_passes;
}

std::vector<RiverCost> GpuFrame::measure_river_cost(std::size_t repeats,
                                                    std::optional<double> stop_gate,
                                                    double budget_ms) {
    ensure_ready();
    Impl& m = *impl_;
    constexpr std::uint32_t kSide = 1024;
    constexpr std::size_t kGroup = 1;
    const auto n = static_cast<std::size_t>(kChunk);
    // Four chunks of pure river pixels (cover 255, far from any shore, 5 units
    // deep, no slope: no rapids) with a flow lattice of stride 4: a speed of
    // 0.6 tiles/s turning slowly around, level 32 units, valid, no shear (the
    // shear fade removes layers: this is the worst case of the shading).
    render::Chunk syn;
    syn.field.resize(n * n * 4);
    for (std::size_t i = 0; i < n * n; ++i) {
        syn.field[i * 4] = 255;
        syn.field[i * 4 + 1] = 255;
        syn.field[i * 4 + 2] = static_cast<std::uint8_t>(sea::kDepthBias + 20.0F);
        syn.field[i * 4 + 3] = 2;
    }
    const std::uint32_t stride = 4;
    river::FlowPlane& fp = syn.flow;
    fp.stride_px = stride;
    fp.nx = fp.ny = static_cast<std::uint32_t>(kChunk) / stride + 1;
    fp.tile_w = kTile[kGroup].w;
    fp.tile_h = kTile[kGroup].h;
    fp.uv.assign(std::size_t{fp.nx} * fp.ny * 2, 0);
    fp.aux.assign(std::size_t{fp.nx} * fp.ny * 4, 0);
    fp.shear.assign(std::size_t{fp.nx} * fp.ny, 0);
    for (std::uint32_t j = 0; j < fp.ny; ++j) {
        for (std::uint32_t i = 0; i < fp.nx; ++i) {
            const float a = 0.05F * static_cast<float>(i) + 0.03F * static_cast<float>(j);
            river::set_texel(fp, i, j, 0.6F * std::cos(a), 0.6F * std::sin(a), 1.0F, 0.0F, 0.0F,
                             32.0F, 8.0F, 0.0F);
        }
    }
    std::vector<Impl::Chunk> quad;
    for (int cy = 0; cy < 2; ++cy) {
        for (int cx = 0; cx < 2; ++cx) {
            fp.x0 = cx * kChunk;
            fp.y0 = cy * kChunk;
            quad.push_back(m.upload_chunk({kGroup, cx, cy}, &syn));
        }
    }
    m.ensure_under(kSide, kSide, kSide, kSide);
    const auto target = offscreen_target(kSide, kSide);
    const WGPUBindGroup frame_bind = m.frame_bind_cached(m.under_v.get(), m.terrain_v.get());
    const bool stamps = m.ensure_timestamps();
    FrameUniform fu;
    fu.view = {0, 0, static_cast<int>(kSide), static_cast<int>(kSide)};
    fu.enhanced = true;
    fu.tile_w = static_cast<float>(kTile[kGroup].w);
    fu.tile_h = static_cast<float>(kTile[kGroup].h);
    fu.raise = static_cast<float>(kHeightLift.scaled(kSeaLevel, 1, kGroup));
    fu.river_lambda = sea::river_view(kGroup, kHeightLift).lambda;
    const double mpx = static_cast<double>(kSide) * kSide / 1e6;
    const WGPUColor clear = {0, 0, 0, 1};
    const auto started = Clock::now();
    const auto over_budget = [&] { return budget_ms > 0.0 && ms_since(started) > budget_ms; };
    // Set when a pass wanted GPU timestamps and had to use the wall clock.
    bool fell_back = false;
    // One pass; its GPU milliseconds (timestamps; the wall clock around submit
    // and wait when the device has none or the reading gave nothing: a driver that
    // reports no time is never "0 ms"). nullopt = the submit failed.
    auto pass = [&](std::optional<RiverQuality> quality) -> std::optional<double> {
        fu.river_flow = quality.has_value();
        const auto u = frame_uniform_bytes(fu);
        wgpuQueueWriteBuffer(m.queue(), m.frame_uniform.get(), 0, u.data(), u.size());
        RiverParams rp = river::RiverConfig{}.params();
        rp.quality = quality.value_or(RiverQuality::High);
        const auto rb = river_params_bytes(rp, 0.02F);
        wgpuQueueWriteBuffer(m.queue(), m.river_uniform.get(), 0, rb.data(), rb.size());
        WGPUCommandEncoderDescriptor ed = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
        CommandEncoder enc(wgpuDeviceCreateCommandEncoder(m.dev(), &ed));
        if (stamps) {
            m.ts_start();
            m.ts_mark(TimedPass::Sea);
        }
        WGPURenderPassEncoder p = begin(enc.get(), target.second.get(), clear,
                                        stamps ? m.ts_writes(TimedPass::Sea) : nullptr);
        wgpuRenderPassEncoderSetBindGroup(p, 0, frame_bind, 0, nullptr);
        const std::uint32_t whole = 0;
        wgpuRenderPassEncoderSetBindGroup(p, 2, m.piece_bind.get(), 1, &whole);
        wgpuRenderPassEncoderSetPipeline(p, m.sea_pipe.get());
        for (const Impl::Chunk& c : quad) {
            wgpuRenderPassEncoderSetBindGroup(p, 1, c.bind.get(), 0, nullptr);
            wgpuRenderPassEncoderDraw(p, 6, 1, 0, 0);
        }
        wgpuRenderPassEncoderEnd(p);
        wgpuRenderPassEncoderRelease(p);
        if (stamps) {
            m.resolve_timestamps(enc.get());
        }
        wait();
        const auto t0 = Clock::now();
        if (!m.submit(enc.get(), "river cost", false)) {
            return std::nullopt;
        }
        if (stamps) {
            if (const auto gpu_ms = m.read_timestamps()) {
                return *gpu_ms;
            }
            fell_back = true;
        }
        wait();
        const double wall_ms = ms_since(t0);
        const char* trace_env = std::getenv("ANNO_GPU_TIMESTAMP_TRACE");
        if (trace_env != nullptr && std::strcmp(trace_env, "1") == 0) {
            std::fprintf(stderr,
                         "GPU_TIMESTAMP_FALLBACK scope=river_cost source=wall_clock ms=%.9g\n",
                         wall_ms);
        }
        return wall_ms;
    };
    std::vector<RiverCost> out;
    // All tiers from the cheapest up; with a gate from the dearest down, stopping at
    // the first that fits (and after Medium: Low is the floor whatever it costs),
    // so the automatic choice on a slow adapter measures as little as possible.
    std::array<std::optional<RiverQuality>, 4> tiers = {std::nullopt, RiverQuality::Low,
                                                        RiverQuality::Medium, RiverQuality::High};
    if (stop_gate) {
        tiers = {std::nullopt, RiverQuality::High, RiverQuality::Medium, RiverQuality::Low};
    }
    for (const auto& tier : tiers) {
        // Warm-up passes: an integrated GPU idles at a low clock and needs a few
        // milliseconds of work to leave it. The wall-clock budget is checked before
        // every pass; a tier it cuts short is dropped (unmeasured, never "free").
        bool complete = true;
        for (int i = 0; i < 3 && complete; ++i) {
            complete = !over_budget() && pass(tier).has_value();
        }
        std::vector<double> times;
        fell_back = false;
        for (std::size_t i = 0; i < std::max<std::size_t>(repeats, 1) && complete; ++i) {
            complete = !over_budget();
            if (complete) {
                const auto t = pass(tier);
                complete = t.has_value();
                if (t) {
                    times.push_back(*t);
                }
            }
        }
        if (!complete || times.empty()) {
            break;
        }
        std::sort(times.begin(), times.end());
        RiverCost rc;
        rc.quality = tier;
        rc.ms = times[times.size() / 2];
        rc.megapixels = mpx;
        rc.ms_per_mpx = rc.ms / mpx;
        rc.gpu_timestamps = stamps && !fell_back;
        out.push_back(rc);
        if (stop_gate && tier &&
            (rc.ms_per_mpx - out.front().ms_per_mpx <= *stop_gate ||
             *tier == RiverQuality::Medium)) {
            break;
        }
    }
    return out;
}

std::pair<Texture, TextureView> GpuFrame::offscreen_target(std::uint32_t w, std::uint32_t h) const {
    Texture t = make_texture(impl_->dev(), "offscreen", impl_->format, w, h, 1,
                             WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc);
    TextureView v = make_view(t.get(), false);
    return {std::move(t), std::move(v)};
}

bool GpuFrame::gpu_ground_ready() {
    ensure_ready();
    return impl_->gg_init();
}
bool GpuFrame::direct_render_ready() {
    ensure_ready();
    return impl_->cb_init() && impl_->gg_init() && impl_->init_direct_3a2() &&
           impl_->direct_objects.ready_mrt;
}

std::pair<std::uint64_t, std::uint64_t> GpuFrame::gpu_ground_counts() const {
    return {impl_->gg.built, impl_->gg_failures};
}

std::optional<Chunk> GpuFrame::build_ground_planes(const Scene& scene, const GroundList& list) {
    ensure_ready();
    Impl& m = *impl_;
    const Scene* before = m.sync_scene;
    m.sync_scene = &scene;
    WGPUCommandEncoderDescriptor ed = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
    CommandEncoder enc(wgpuDeviceCreateCommandEncoder(m.dev(), &ed));
    std::vector<Impl::Plane> planes = m.gg_encode(enc.get(), list, list.rect, nullptr, 0);
    m.sync_scene = before;
    if (planes.size() != 3) {
        return std::nullopt;
    }
    m.submit(enc.get(), "ground planes", false);
    const auto w = static_cast<std::uint32_t>(list.rect.w);
    const auto h = static_cast<std::uint32_t>(list.rect.h);
    Chunk out;
    const auto g = read_back(planes[0].texture.get(), w, h, 4);
    out.ground.resize(g.size() / 4);
    std::memcpy(out.ground.data(), g.data(), g.size());
    out.field = read_back(planes[1].texture.get(), w, h, 4);
    const auto t = read_back(planes[2].texture.get(), w, h, 2);
    out.terrain.resize(t.size() / 2);
    std::memcpy(out.terrain.data(), t.data(), t.size());
    return out;
}

std::optional<Chunk> GpuFrame::reduce_chunks_2x(const ChunkQuad& quad, Px open_water) {
    Impl& m = *impl_;
    std::array<Impl::Chunk, 4> up;
    std::array<const Impl::Chunk*, 4> src{};
    for (std::size_t i = 0; i < 4; ++i) {
        if (quad[i] != nullptr) {
            up[i] = m.upload_chunk({0, 0, 0}, quad[i]);
            src[i] = &up[i];
        }
    }
    auto reduced = m.reduce_quad(src, chunk_rect(0, 0), open_water);
    if (!reduced) {
        return std::nullopt;
    }
    const auto n = static_cast<std::uint32_t>(kChunk);
    auto bytes = [&](std::size_t plane, std::uint32_t bpp) {
        return read_back(reduced->planes[plane].texture.get(), n, n, bpp);
    };
    Chunk out;
    if ((reduced->flags & 1U) != 0) {
        const auto b = bytes(0, 4);
        out.ground.resize(b.size() / 4);
        std::memcpy(out.ground.data(), b.data(), b.size());
    }
    if ((reduced->flags & 2U) != 0) {
        const auto b = bytes(1, 4);
        out.objects.resize(b.size() / 4);
        std::memcpy(out.objects.data(), b.data(), b.size());
    }
    if ((reduced->flags & 4U) != 0) {
        out.field = bytes(2, 4);
    }
    if ((reduced->flags & 8U) != 0) {
        const auto b = bytes(3, 2);
        out.terrain.resize(b.size() / 2);
        std::memcpy(out.terrain.data(), b.data(), b.size());
    }
    out.ships = true;
    for (const render::Chunk* c : quad) {
        if (c != nullptr) {
            out.water_below = out.water_below || c->water_below;
            out.water_above = out.water_above || c->water_above;
            out.ships = out.ships && c->ships;
        }
    }
    return out;
}

std::optional<ChunkPlanes> GpuFrame::build_chunk_planes(const ChunkDraws& draws,
                                                        const FrameTable& frames,
                                                        std::span<const std::uint16_t> terrain) {
    ensure_ready();
    Impl& m = *impl_;
    if (!m.cb_init()) {
        return std::nullopt;
    }
    const auto w = static_cast<std::uint32_t>(std::max(draws.rect.w, 0));
    const auto h = static_cast<std::uint32_t>(std::max(draws.rect.h, 0));
    if (w == 0 || h == 0) {
        return std::nullopt;
    }
    ChunkPlanes out;
    if (draws.object_count() == 0) {
        // No objects: the planes are a blank canvas (transparent, base 255), as
        // replay() of an empty list gives.
        out.objects.assign(std::size_t{w} * h, Px{0, 0, 0, 0});
        out.base.assign(std::size_t{w} * h, draws.bases ? std::uint8_t{255} : std::uint8_t{0});
        out.submerged.assign(std::size_t{w} * h, 0);
        out.bases = draws.bases;
        return out;
    }
    if (m.cb_resident(draws.frame_set, frames, std::numeric_limits<std::uint64_t>::max()) ==
        EnsureStatus::Overflow) {
        return std::nullopt; // the caller builds this chunk on the CPU
    }
    Texture objects_tex = make_texture(m.dev(), "cb-objects-tex", WGPUTextureFormat_RGBA8Unorm, w,
                                       h, 1, WGPUTextureUsage_CopyDst | WGPUTextureUsage_CopySrc);
    Texture base_tex = make_texture(m.dev(), "cb-base-tex", WGPUTextureFormat_R8Uint, w, h, 1,
                                    WGPUTextureUsage_CopyDst | WGPUTextureUsage_CopySrc);
    Texture sub_tex = make_texture(m.dev(), "cb-sub-tex", WGPUTextureFormat_R8Uint, w, h, 1,
                                   WGPUTextureUsage_CopyDst | WGPUTextureUsage_CopySrc);
    const Impl::CbScratch& s = m.cb_scratch(draws, terrain);
    WGPUCommandEncoderDescriptor ed = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
    CommandEncoder enc(wgpuDeviceCreateCommandEncoder(m.dev(), &ed));
    m.cb_encode(enc.get(), s, objects_tex.get(), base_tex.get(), sub_tex.get());
    if (!m.submit(enc.get(), "chunk-build", false)) {
        return std::nullopt;
    }
    const auto ob = read_back(objects_tex.get(), w, h, 4);
    out.objects.resize(ob.size() / 4);
    std::memcpy(out.objects.data(), ob.data(), ob.size());
    out.base = read_back(base_tex.get(), w, h, 1);
    out.submerged = read_back(sub_tex.get(), w, h, 1);
    out.bases = draws.bases;
    return out;
}

std::optional<std::vector<Px>>
GpuFrame::draw_direct_objects_test(const Scene& scene, const ChunkInstanceBuckets& buckets,
                                   std::span<const std::pair<int, int>> visible_chunks,
                                   std::size_t group, bool depth_test, Rect view, WGPUColor clear,
                                   std::uint64_t max_upload_bytes, bool scissor_chunks,
                                   std::uint32_t track) {
    Impl& m = *impl_;
    if (!m.cb_init()) {
        return std::nullopt;
    }
    const auto w = static_cast<std::uint32_t>(std::max(view.w, 0));
    const auto h = static_cast<std::uint32_t>(std::max(view.h, 0));
    if (w == 0 || h == 0) {
        return std::nullopt;
    }
    const auto target = offscreen_target(w, h);
    m.write_frame_uniform(view, group, 0, WaterStyle::Original, scene, false, false, nullptr, 0);
    const WGPUBindGroup frame_bind = m.frame_bind_cached(nullptr, nullptr);
    const depth::Params dparams = depth::params(group, scene.lift);
    // render() sets this itself (gpu.cpp, GpuFrame::render) and clears it when the frame ends;
    // this test entry is the only other caller of draw_direct_objects, so it must do the same -
    // cb_resident (called from the resolve/upload loop below) dereferences it.
    m.cb.ft = &scene.frame_table;
    WGPUCommandEncoderDescriptor ed = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
    CommandEncoder enc(wgpuDeviceCreateCommandEncoder(m.dev(), &ed));
    WGPURenderPassEncoder p = begin(enc.get(), target.second.get(), clear);
    wgpuRenderPassEncoderSetViewport(p, 0.0F, 0.0F, static_cast<float>(w), static_cast<float>(h),
                                     0.0F, 1.0F);
    wgpuRenderPassEncoderSetScissorRect(p, 0, 0, w, h);
    wgpuRenderPassEncoderSetBindGroup(p, 0, frame_bind, 0, nullptr);
    m.draw_direct_objects(p, scene, buckets, visible_chunks, track, depth_test, dparams, view, w, h,
                          max_upload_bytes, scissor_chunks);
    wgpuRenderPassEncoderEnd(p);
    wgpuRenderPassEncoderRelease(p);
    m.cb.ft = nullptr;
    if (!m.submit(enc.get(), "direct-proof", false)) {
        return std::nullopt;
    }
    const auto bytes = read_back(target.first.get(), w, h, 4);
    if (bytes.size() != std::size_t{w} * h * 4) {
        return std::nullopt;
    }
    std::vector<Px> out(bytes.size() / 4);
    std::memcpy(out.data(), bytes.data(), bytes.size());
    return out;
}

std::optional<std::vector<Px>> GpuFrame::draw_direct_objects_depth_test(
    const Scene& scene, const ChunkInstanceBuckets& buckets,
    std::span<const std::pair<int, int>> visible_chunks, std::size_t group, bool depth_test,
    Rect view, WGPUColor clear, std::uint64_t max_upload_bytes,
    std::span<const std::uint16_t> terrain, std::optional<Rect> clip_rect, bool scissor_chunks,
    std::uint32_t track) {
    Impl& m = *impl_;
    if (!m.cb_init() || !m.init_direct_3a2()) {
        return std::nullopt;
    }
    const auto w = static_cast<std::uint32_t>(std::max(view.w, 0));
    const auto h = static_cast<std::uint32_t>(std::max(view.h, 0));
    if (w == 0 || h == 0) {
        return std::nullopt;
    }
    WGPUTextureView tview = nullptr;
    if (terrain.size() == std::size_t{w} * h) {
        auto& d3 = m.direct_objects;
        if (!d3.terrain_tex || d3.terrain_size != std::pair{w, h}) {
            d3.terrain_tex = make_texture(m.dev(), "direct terrain", kTerrainFormat, w, h, 1,
                                          WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst);
            d3.terrain_view = make_view(d3.terrain_tex.get(), false);
            d3.terrain_size = {w, h};
        }
        const auto* raw = reinterpret_cast<const std::uint8_t*>(terrain.data());
        write_layer(m.queue(), d3.terrain_tex.get(), 0, 0, 0, w, h, 2, raw,
                    terrain.size() * sizeof(std::uint16_t));
        tview = d3.terrain_view.get();
    }
    const auto target = offscreen_target(w, h);
    m.write_frame_uniform(view, group, 0, WaterStyle::Original, scene, false, false, nullptr, 0);
    const WGPUBindGroup frame_bind = m.frame_bind_cached(nullptr, tview);
    const depth::Params dparams = depth::params(group, scene.lift);
    m.cb.ft = &scene.frame_table;
    WGPUCommandEncoderDescriptor ed = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
    CommandEncoder enc(wgpuDeviceCreateCommandEncoder(m.dev(), &ed));
    m.draw_direct_objects_3a2(enc.get(), target.second.get(), frame_bind, scene, buckets,
                              visible_chunks, group, track, depth_test, dparams, view, clear, w, h,
                              max_upload_bytes, clip_rect, scissor_chunks);
    m.cb.ft = nullptr;
    if (!m.submit(enc.get(), "direct-3a2-proof", false)) {
        return std::nullopt;
    }
    const auto bytes = read_back(target.first.get(), w, h, 4);
    if (bytes.size() != std::size_t{w} * h * 4) {
        return std::nullopt;
    }
    std::vector<Px> out(bytes.size() / 4);
    std::memcpy(out.data(), bytes.data(), bytes.size());
    // Un-premultiply Porter-Duff output back to straight-alpha RGBA for CPU `replay()` parity.
    for (Px& px : out) {
        const std::uint32_t a = px[3];
        if (a > 0u && a < 255u) {
            for (std::size_t c = 0u; c < 3u; ++c) {
                px[c] = static_cast<std::uint8_t>(
                    std::min<std::uint32_t>(255u, (std::uint32_t{px[c]} * 255u + a / 2u) / a));
            }
        }
    }
    return out;
}

std::vector<std::uint8_t> GpuFrame::read_back(WGPUTexture texture, std::uint32_t w, std::uint32_t h,
                                              std::uint32_t bpp) const {
    const std::uint32_t row = (bpp * w + 255) / 256 * 256;
    Buffer buf = make_buffer(impl_->dev(), "read back", std::uint64_t{row} * h,
                             WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead);
    WGPUCommandEncoderDescriptor ed = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
    CommandEncoder enc(wgpuDeviceCreateCommandEncoder(impl_->dev(), &ed));
    WGPUTexelCopyTextureInfo src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    src.texture = texture;
    WGPUTexelCopyBufferInfo dst = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    dst.buffer = buf.get();
    dst.layout.offset = 0;
    dst.layout.bytesPerRow = row;
    dst.layout.rowsPerImage = h;
    const WGPUExtent3D ext = {w, h, 1};
    wgpuCommandEncoderCopyTextureToBuffer(enc.get(), &src, &dst, &ext);
    if (!impl_->submit(enc.get(), "read-back", false)) {
        return {};
    }
    if (!map_read(impl_->ref->instance.get(), impl_->dev(), buf.get(), std::size_t{row} * h)) {
        return {};
    }
    std::vector<std::uint8_t> out;
    out.reserve(std::size_t{bpp} * w * h);
    const auto* data = static_cast<const std::uint8_t*>(
        wgpuBufferGetConstMappedRange(buf.get(), 0, std::size_t{row} * h));
    if (data != nullptr) {
        for (std::uint32_t y = 0; y < h; ++y) {
            out.insert(out.end(), data + std::size_t{y} * row,
                       data + std::size_t{y} * row + std::size_t{bpp} * w);
        }
    }
    wgpuBufferUnmap(buf.get());
    return out;
}

} // namespace anno::render::gpu
