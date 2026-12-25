// Live units on the GPU whose pictures change (UnitFrame::revision) and that lie flat on the ground
// (UnitSprite::lies_on), as the bodies and the blood of the fallen do. No game files; skips without
// a GPU device (ANNO_REQUIRE_GPU makes a missing one a failure).
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <doctest/doctest.h>

#include <anno/render/frame.hpp>
#include <anno/render/gpu.hpp>
#include <anno/render/scene.hpp>
#include <anno/render/wgpu.hpp>

namespace gpu = anno::render::gpu;
namespace render = anno::render;

namespace {

constexpr int kSide = 256;
constexpr std::uint8_t kLand = 48; ///< its HEIGHT
using Colour = std::array<std::uint8_t, 3>;
constexpr Colour kHedge{200, 30, 30};

/// Level land with a hedge on it from x = 140 on: something low that hides what is behind it.
class Stage {
  public:
    static std::optional<Stage> set() {
        auto ctx = gpu::headless_context();
        if (!ctx) {
            if (std::getenv("ANNO_REQUIRE_GPU") != nullptr) {
                FAIL("no GPU device (ANNO_REQUIRE_GPU is set): " << ctx.error());
            }
            MESSAGE("skipping: no GPU device: " << ctx.error());
            return std::nullopt;
        }
        return Stage(std::move(ctx).value());
    }

    struct Picture {
        gpu::GpuStats stats;
        std::vector<std::uint8_t> pixels;
        [[nodiscard]] Colour at(int x, int y) const {
            const std::uint8_t* c = &pixels[static_cast<std::size_t>(y * kSide + x) * 4];
            return {c[0], c[1], c[2]};
        }
    };
    Picture draw(std::span<const render::UnitSprite> units) {
        Picture out;
        out.stats =
            frame_->render(chunks_, scene_, {0, 0, kSide, kSide}, 0, 0,
                           render::WaterStyle::Original, target_.second.get(), nullptr, {}, units);
        out.pixels = frame_->read_back(target_.first.get(), kSide, kSide);
        REQUIRE(out.pixels.size() == std::size_t{kSide} * kSide * 4);
        CHECK(frame_->errors() == 0);
        return out;
    }

  private:
    explicit Stage(gpu::Context&& ctx) : ctx_(std::move(ctx)) {
        gpu::GpuLimits limits;
        limits.atlas_size = 256; // room for 16 pictures of 64 x 64 on its only layer
        limits.max_atlas_layers = 1;
        limits.uploads_per_frame = SIZE_MAX;
        auto made = gpu::GpuFrame::create(ctx_, WGPUTextureFormat_RGBA8Unorm, limits);
        REQUIRE(made);
        frame_ = std::move(made).value();
        target_ = frame_->offscreen_target(kSide, kSide);
        render::Chunk land;
        constexpr std::size_t kRow = render::kChunk, kAll = kRow * kRow;
        land.ground.assign(kAll, 0x00101820U);
        land.terrain.assign(kAll, static_cast<std::uint16_t>(kLand * 64));
        land.objects.assign(kAll, render::Px{0, 0, 0, 0});
        land.base.assign(kAll, 255);
        land.obj_depth.assign(kAll, 0);
        for (std::size_t i = 0; i < kAll; ++i) {
            if (i % kRow >= 140) {
                land.objects[i] = {kHedge[0], kHedge[1], kHedge[2], 255};
                land.obj_depth[i] = 40;
            }
        }
        chunks_.insert_chunk({0, 0, 0}, std::move(land));
    }

    gpu::Context ctx_;
    std::unique_ptr<gpu::GpuFrame> frame_;
    std::pair<gpu::Texture, gpu::TextureView> target_;
    render::FrameRenderer chunks_{1, false};
    std::shared_ptr<const render::Scene> scene_ =
        render::Scene::create("live_units", {}, anno::assets::island::GroundTextures{},
                              anno::formats::anlagen::AnlagenFile{}, render::Lift{});
};

/// A picture of one colour, its middle at (x, y) on the screen.
render::UnitSprite unit(std::uint32_t figure, int x, int y, std::uint16_t w, std::uint16_t h,
                        Colour colour, std::uint32_t revision = 0) {
    auto image = std::make_shared<render::Rgba>();
    image->width = w;
    image->height = h;
    for (int i = 0; i < w * h; ++i) {
        image->pixels.insert(image->pixels.end(), {colour[0], colour[1], colour[2], 255});
    }
    render::UnitFrame frame;
    frame.frame.width = w;
    frame.frame.height = h;
    frame.frame.anchor_x = static_cast<std::int16_t>(w / 2);
    frame.frame.anchor_y = static_cast<std::int16_t>(h / 2);
    frame.image = std::move(image);
    frame.id = {true, figure, 0u, 0u};
    frame.revision = revision;
    render::UnitSprite out;
    const float sum = static_cast<float>(y) / 21.0f, diff = static_cast<float>(x) / 42.0f;
    out.x = (sum - diff) / 2;
    out.y = (sum + diff) / 2;
    out.z = kLand;
    out.depth_test = true;
    out.frames.resize(render::kGroups);
    out.frames[0] = std::move(frame);
    return out;
}

} // namespace

TEST_CASE("GPU: a live unit whose picture changes is painted over in place") {
    auto stage = Stage::set();
    if (!stage) {
        return;
    }
    const auto show = [&](std::uint16_t size, Colour colour, std::uint32_t revision) {
        const auto u = unit(0xFFF3u, 70, 128, size, size, colour, revision);
        return stage->draw(std::span(&u, 1));
    };
    const auto empty = stage->draw({});
    std::uint32_t revision = 0;
    // Many more than there is room for beside each other. The size varies within that room.
    while (revision < 60) {
        ++revision;
        CAPTURE(revision);
        const Colour colour{static_cast<std::uint8_t>(revision * 4), 200, 40};
        const auto size = static_cast<std::uint16_t>(40 + revision % 20);
        const auto seen = show(size, colour, revision);
        CHECK(seen.at(70, 128) == colour);
        CHECK(seen.at(70 - size / 2, 128 - size / 2) == colour);
        CHECK(seen.at(70 - size / 2 - 1, 128) == empty.at(70 - size / 2 - 1, 128));
        CHECK(seen.stats.unit_atlas_uploads == 1);
        CHECK(show(size, colour, revision).stats.unit_atlas_uploads == 0); // it is there
    }
    const Colour large{10, 220, 230}, small{240, 240, 20};
    auto seen = show(120, large, ++revision); // it needs a larger room
    CHECK(seen.at(12, 70) == large);
    CHECK(seen.at(128, 186) == large);
    CHECK(seen.stats.unit_atlas_evictions_total == 0);
    CHECK(seen.stats.unit_atlas_failed_total == 0);
    seen = show(10, small, ++revision); // nothing of the larger one is left around it
    CHECK(seen.at(70, 128) == small);
    CHECK(seen.at(80, 128) == empty.at(80, 128));
    CHECK(seen.at(70, 120) == empty.at(70, 120));
}

TEST_CASE("GPU: what lies on the ground is under every unit and behind whatever stands on it") {
    auto stage = Stage::set();
    if (!stage) {
        return;
    }
    const Colour blood{120, 10, 10}, coat{30, 230, 20};
    // The soldier stands farther back than the middle of the pool.
    std::array units{unit(0xFFF2u, 140, 128, 80, 40, blood), unit(704u, 120, 118, 16, 24, coat)};
    units[0].lies_on = kLand;
    const auto flat = stage->draw(units);
    CHECK(flat.at(105, 128) == blood);
    CHECK(flat.at(120, 120) == coat);
    CHECK(flat.at(150, 112) == kHedge);
    CHECK(flat.at(150, 140) == kHedge);
    units[0].lies_on.reset(); // the same picture standing upright there
    const auto upright = stage->draw(units);
    CHECK(upright.at(120, 120) == blood);
    CHECK(upright.at(150, 112) == blood);
}
