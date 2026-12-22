// Local, render-only nonlinear shallow-water refinement of the baked river flow.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include <anno/render/wgpu.hpp>

namespace anno::render::river {
class RiverFlow;
}

namespace anno::render::gpu {

struct RiverDynamicsSource {
    std::shared_ptr<const river::RiverFlow> flow;
    int world_x = 0, world_y = 0;
    bool operator==(const RiverDynamicsSource&) const = default;
};

struct RiverDynamicsView {
    float min_x = 0, min_y = 0, max_x = 0, max_y = 0;
};

/// Latest already-encoded coastal grid. No readback or cross-frame CPU dependency.
struct RiverTide {
    WGPUTextureView surface = nullptr, depth = nullptr;
    float origin_x = 0, origin_y = 0, size = 0, cells_per_tile = 0;
};

class RiverDynamics {
  public:
    explicit RiverDynamics(const DeviceRef& device);

    // Called before the compositor pass. Empty sources disable the output.
    // Returns true if this frame recorded a compute pass.
    bool encode(WGPUCommandEncoder encoder, std::span<const RiverDynamicsSource> sources,
                RiverDynamicsView view, std::uint64_t time_ms,
                const WGPUPassTimestampWrites* timestamps = nullptr, RiverTide tide = {});
    // Stable handle for the compositor's read-only storage binding.
    [[nodiscard]] WGPUBuffer buffer() const { return state_.get(); }

  private:
    struct Patch {
        RiverDynamicsSource source;
        int x, y;
        bool operator==(const Patch&) const = default;
    };

    void activate(const std::optional<Patch>& patch);
    void bind(WGPUTextureView surface, WGPUTextureView depth);

    DeviceRef device_;
    Buffer state_, scratch_, base_, clock_;
    ComputePipeline pipeline_;
    BindGroupLayout layout_;
    Texture dummy_;
    TextureView dummy_view_;
    TextureView surface_, depth_;
    BindGroup forward_, backward_;
    std::vector<std::array<float, 4>> staging_;
    std::optional<Patch> active_;
    std::optional<std::uint64_t> last_ms_;
    double accumulated_s_ = 0;
};

} // namespace anno::render::gpu
