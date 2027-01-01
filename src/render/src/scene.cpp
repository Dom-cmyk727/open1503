#include <algorithm>
#include <atomic>
#include <cassert>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <exception>
#include <iterator>
#include <map>
#include <mutex>
#include <numeric>
#include <thread>
#include <unordered_map>

#include <anno/render/frame.hpp>
#include <anno/render/profile.hpp>
#include <anno/render/river_obstacles.hpp>
#include <anno/render/river_window.hpp>
#include <anno/render/scene.hpp>

#include "thread_priority.hpp"

namespace anno::render {

namespace insel = formats::insel;

namespace {

/// States of a FlowSlot.
constexpr std::uint8_t kFlowIdle = 0, kFlowQueued = 1, kFlowReady = 2, kFlowFailed = 3;

} // namespace

/// A scene that asked for a flow (see FlowSlot::waiters). A shared scene is held weakly; a
/// non-shared one (no shared_ptr) by its address, and its destructor removes the entry before the
/// scene is gone (Scene::~Scene), so the address is valid whenever the entry is.
struct Scene::FlowWaiter {
    std::weak_ptr<const Scene> owner;
    const Scene* raw = nullptr;
    bool shared = false;
};

/// The flow of one island and how far its build is (rivers.md 3.1). Shared by the generations
/// whose river inputs are equal. `waiters` (guarded by FlowBuild::mutex) lists the scenes that
/// asked for it: a request whose own scene is gone is solved for a surviving waiter, so a queued
/// flow never stays queued without a solver (round dv, R1).
struct Scene::FlowSlot {
    std::once_flag once;
    std::atomic<std::uint8_t> state{kFlowIdle};
    /// Written once under `once`, published by `state` (release).
    std::shared_ptr<const river::RiverFlow> flow;
    std::vector<FlowWaiter> waiters;
};

/// A river flow to build: the island, the slot it fills, and the scene that asked for it. The
/// request holds its slot (so the slot outlives the request) and its asker weakly (shared) or by
/// address (non-shared). The builder solves with the asker, or with a surviving waiter of the slot,
/// and holds that scene strongly for the solve (so it is not destroyed under the solve).
struct Scene::FlowRequest {
    std::size_t index = 0;
    std::shared_ptr<FlowSlot> slot;
    FlowWaiter asker;
};

/// The background builders of river flows: a queue of requests. Shared by the generations of a
/// scene (SceneCaches); the threads hold it, so it outlives its last user.
struct Scene::FlowBuild {
    std::mutex mutex;
    std::condition_variable wake;
    std::condition_variable idle;
    /// Signalled when a solve ends (a non-shared scene's destructor waits for its own solve).
    std::condition_variable solved;
    std::deque<FlowRequest> queue;
    bool stop = false, paused = false;
    /// Builds popped from the queue and not finished yet. With `queue` empty
    /// and this at 0, nothing is in flight (wait_river_flow_builders).
    unsigned inflight = 0;
    /// The scene of every solve in progress, one entry per solve (several workers may solve
    /// in one scene). A solve is registered in the same critical section that dequeues it, so no
    /// destructor can miss it: the scene's destructor waits until no entry is its own (round dw,
    /// DW2).
    std::vector<const Scene*> active;
};

int margin(std::size_t group) {
    return kMargin[group] + kHeightLift.pixels(255, group);
}

std::vector<Placement> layout(std::span<const IslandBox> boxes, std::size_t group) {
    std::vector<std::size_t> order(boxes.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    auto key = [&](std::size_t i) {
        const IslandBox& b = boxes[i];
        return std::tuple{std::uint32_t{b.x} + b.width + b.y + b.height, b.x, i};
    };
    std::sort(order.begin(), order.end(),
              [&](std::size_t a, std::size_t b) { return key(a) < key(b); });
    std::vector<Placement> out;
    out.reserve(order.size());
    for (const std::size_t index : order) {
        const IslandBox& b = boxes[index];
        const auto offset = tile_top(b.x, b.y, group);
        const int w = b.width, h = b.height;
        // Same rectangle as Canvas::for_island with the margin.
        const int left = tile_top(w, 0, group).first;
        const int bottom = tile_top(w, h, group).second;
        const Rect bounds{offset.first + left, offset.second - margin(group),
                          tile_top(0, h, group).first - left, bottom + margin(group)};
        out.push_back(Placement{index, offset, bounds});
    }
    return out;
}

std::optional<Rect> scene_bounds(std::span<const Placement> placements) {
    std::optional<Rect> r;
    for (const auto& p : placements) {
        r = r ? r->unite(p.bounds) : p.bounds;
    }
    return r;
}

Canvas blank(Rect rect) {
    Canvas c;
    c.width = static_cast<std::size_t>(std::max(rect.w, 0));
    c.height = static_cast<std::size_t>(std::max(rect.h, 0));
    c.origin = {rect.x, rect.y};
    c.pixels.assign(c.width * c.height * 4, 0);
    return c;
}

/// Same geometry as `blank`. `store_pixels` false leaves `pixels` empty so a
/// caller that only needs the ground probe does not hold the RGBA buffer.
Canvas canvas_for(Rect rect, bool store_pixels) {
    if (store_pixels) {
        return blank(rect);
    }
    Canvas c;
    c.width = static_cast<std::size_t>(std::max(rect.w, 0));
    c.height = static_cast<std::size_t>(std::max(rect.h, 0));
    c.origin = {rect.x, rect.y};
    c.store_pixels = false;
    return c;
}

void composite(Canvas& dst, const Canvas& src, std::pair<int, int> offset) {
    const Rect src_rect{src.origin.first + offset.first, src.origin.second + offset.second,
                        static_cast<int>(src.width), static_cast<int>(src.height)};
    const Rect dst_rect{dst.origin.first, dst.origin.second, static_cast<int>(dst.width),
                        static_cast<int>(dst.height)};
    const auto r = src_rect.intersect(dst_rect);
    if (!r) {
        return;
    }
    const auto w = static_cast<std::size_t>(r->w);
    for (int row = 0; row < r->h; ++row) {
        const std::size_t so = (static_cast<std::size_t>(r->y + row - src_rect.y) * src.width +
                                static_cast<std::size_t>(r->x - src_rect.x)) *
                               4;
        const std::size_t d_o = (static_cast<std::size_t>(r->y + row - dst_rect.y) * dst.width +
                                 static_cast<std::size_t>(r->x - dst_rect.x)) *
                                4;
        for (std::size_t i = 0; i < w; ++i) {
            over(&dst.pixels[d_o + i * 4], &src.pixels[so + i * 4]);
        }
        if (!dst.base.empty() && !src.base.empty()) {
            for (std::size_t i = 0; i < w; ++i) {
                if (src.pixels[so + i * 4 + 3] != 0) {
                    dst.base[d_o / 4 + i] = src.base[so / 4 + i];
                }
            }
        }
    }
}

std::optional<Px> sea_floor_colour(std::span<const insel::Island> islands,
                                   const assets::island::GroundTextures& textures) {
    std::map<std::pair<std::uint8_t, std::uint8_t>, std::uint64_t> count;
    for (const auto& island : islands) {
        auto h = island.heights();
        auto g = island.gfx_ids();
        if (!h || !g) {
            continue;
        }
        const std::size_t n = std::min(h.value().size(), g.value().size());
        for (std::size_t i = 0; i < n; ++i) {
            const std::uint8_t tex = insel::GroundCell::from_gfx_id(g.value()[i]).texture;
            if (tex != 0) {
                ++count[{h.value()[i], tex}];
            }
        }
    }
    if (count.empty()) {
        return std::nullopt;
    }
    const std::uint8_t lowest = count.begin()->first.first;
    // The most common texture at that height (ties: lowest id).
    std::optional<std::pair<std::uint8_t, std::uint64_t>> best;
    for (const auto& [k, n] : count) {
        if (k.first != lowest) {
            continue;
        }
        if (!best || n > best->second) {
            best = std::pair{k.second, n};
        }
    }
    return textures.average(best->first);
}

std::pair<int, int> UnitSprite::anchor(std::size_t group, Lift lift) const {
    const auto [tw, th] = kTile[group];
    const auto [fx, fy] = tile_screen(x, y, static_cast<float>(tw), static_cast<float>(th));
    const int sx = sat_cast<int>(roundf(fx));
    const int sy = sat_cast<int>(roundf(fy));
    // Height in 1/1024 units, so sloped ground lifts smoothly.
    const int raise = z ? lift.scaled(sat_cast<std::int64_t>(roundf(*z * 1024.0F)), 1024, group)
                        : lift.scaled(kSeaLevel, 1, group);
    return {sx, sy - raise};
}

bool UnitSprite::draw(Canvas& canvas, std::size_t group, Lift lift, std::pair<int, int> offset,
                      depth::Target* depth) const {
    if (group >= frames.size() || !frames[group] || !frames[group]->image) {
        return false;
    }
    const UnitFrame& f = *frames[group];
    const auto a = anchor(group, lift);
    const std::pair<int, int> at{a.first - offset.first, a.second - offset.second};
    auto all = [](int, int, Px px) -> std::optional<Px> { return px; };
    if (group < shadows.size() && shadows[group] && shadows[group]->image) {
        blit_sprite(canvas, *shadows[group]->image, shadows[group]->frame, at, true, all);
    }
    const int left = at.first - f.frame.anchor_x, top = at.second - f.frame.anchor_y;
    const bool hit = canvas.overlaps(left, top, f.frame.width, f.frame.height);
    if (depth == nullptr) {
        blit_sprite(canvas, *f.image, f.frame, at, false, all);
    } else {
        blit_sprite(canvas, *f.image, f.frame, at, false,
                    [&](int cx, int cy, Px px) -> std::optional<Px> {
                        if (canvas.index(cx, cy)) {
                            depth::untest(*depth, cx + offset.first, cy + offset.second);
                        }
                        return px;
                    });
    }
    return hit;
}

namespace {

/// The ground grids of an island (gfx ids and heights), null if they cannot be read.
std::shared_ptr<const std::pair<std::vector<std::uint16_t>, std::vector<std::uint8_t>>>
ground_grids(const insel::Island& island) {
    auto gfx = island.gfx_ids();
    auto heights = island.heights();
    if (!gfx || !heights) {
        return nullptr;
    }
    return std::make_shared<const std::pair<std::vector<std::uint16_t>, std::vector<std::uint8_t>>>(
        std::move(gfx).value(), std::move(heights).value());
}

} // namespace

/// The water of one island: built on first use, and shared by the generations in which the
/// island's river pieces are unchanged (IslandWater reads the rivers, the heights and the
/// ground ids only).
struct Scene::WaterSlot {
    std::once_flag once;
    std::optional<sea::IslandWater> water;
};

/// The caches every generation of a scene shares: the sea patterns, the flow builders, the
/// river configuration check, the decoded sprites and the frame table's storage lives in the
/// scene's assets (see SceneAssets). Destroying the last generation stops the flow builders.
struct Scene::SceneCaches {
    struct AnlagenMetaEntry {
        std::uint8_t is_water = 0;
        std::uint8_t fp_w = 1;
        std::uint8_t fp_h = 1;
        std::uint8_t is_animated = 0;
        std::uint8_t is_river_obstacle = 0;
        std::uint16_t wplane_count = 0;
        std::uint32_t wplane_offset = 0;
    };
    struct AnlagenMetaCache {
        std::vector<AnlagenMetaEntry> entries; // size 4096 when populated
        std::vector<formats::objectpos::WPlaneQuad> wplane_quads;
    };
    AnlagenMetaCache anlagen_meta;
    void build_anlagen_meta(const formats::anlagen::AnlagenFile& anlagen);
    static std::shared_ptr<const IslandLists>
    build_lists(const insel::Island& i, const formats::anlagen::AnlagenFile& anlagen,
                const AnlagenMetaCache* prebuilt, PayloadKind kind);

    std::array<SeaSlot, kGroups> seas;
    // Sprite bounds relative to the projected footprint centre. At most 4096 types per
    // group (12-bit island records), shared across all islands, rotations and generations.
    // No per-instance spatial index to rebuild when a tree or crop changes.
    PayloadToken reach_bytes;
    std::array<std::vector<std::array<std::optional<Rect>, 4>>, kGroups> reaches;
    std::array<std::array<int, 256>, kGroups> raises{};
    std::array<int, kGroups> max_reach_x0{}, max_reach_x1{}, max_reach_y0{}, max_reach_y1{};
    Lift reach_lift;
    void build_reaches(const formats::anlagen::AnlagenFile& anlagen, Lift lift);

    [[nodiscard]] bool grid_usable(const IslandTileGrid& grid, std::size_t group,
                                   Lift lift) const noexcept {
        return !grid.empty() && !grid.has_unbounded && lift == reach_lift && group < kGroups &&
               static_cast<std::size_t>(grid.max_anlage) < reaches[group].size();
    }

    /// Exact conservative grid cell range [gx0, gx1] x [gy0, gy1] of `grid` whose objects can
    /// overlap `local` at `group` with `lift` and vertical drape margin `pad`.
    [[nodiscard]] std::array<int, 4> grid_cell_range(const IslandTileGrid& grid, Rect local,
                                                     std::size_t group, int pad) const noexcept {
        const int tw = kTile[group].w;
        const int th = kTile[group].h;
        const int min_raise = std::min(0, raises[group][255]);
        const int max_raise = std::max(0, raises[group][255]);
        const double ax_lo = static_cast<double>(local.x - max_reach_x1[group] - 2);
        const double ax_hi = static_cast<double>(local.x + local.w - max_reach_x0[group] + 2);
        const double ay_lo =
            static_cast<double>(local.y - pad - max_reach_y1[group] + min_raise - 2);
        const double ay_hi =
            static_cast<double>(local.y + local.h + pad - max_reach_y0[group] + max_raise + 2);
        const double dtw = static_cast<double>(tw);
        const double dth = static_cast<double>(th);
        const int fp_pad = static_cast<int>(grid.max_fp) + 1;
        const int tx_lo = static_cast<int>(std::floor(ay_lo / dth - ax_hi / dtw)) - fp_pad;
        const int tx_hi = static_cast<int>(std::ceil(ay_hi / dth - ax_lo / dtw)) + 1;
        const int ty_lo = static_cast<int>(std::floor(ay_lo / dth + ax_lo / dtw)) - fp_pad;
        const int ty_hi = static_cast<int>(std::ceil(ay_hi / dth + ax_hi / dtw)) + 1;
        constexpr int shift = static_cast<int>(IslandTileGrid::kCellShift);
        const int gx0 = std::clamp(tx_lo >> shift, 0, static_cast<int>(grid.grid_w) - 1);
        const int gx1 = std::clamp(tx_hi >> shift, 0, static_cast<int>(grid.grid_w) - 1);
        const int gy0 = std::clamp(ty_lo >> shift, 0, static_cast<int>(grid.grid_h) - 1);
        const int gy1 = std::clamp(ty_hi >> shift, 0, static_cast<int>(grid.grid_h) - 1);
        if (tx_hi < 0 || ty_hi < 0 || (tx_lo >> shift) >= static_cast<int>(grid.grid_w) ||
            (ty_lo >> shift) >= static_cast<int>(grid.grid_h)) {
            return {1, 0, 1, 0}; // empty range
        }
        return {gx0, gx1, gy0, gy1};
    }

    [[nodiscard]] bool may_touch(const Prepared& pr, Rect local, std::size_t group,
                                 Lift lift, int pad) const {
        const auto& [o, fp] = pr;
        if (lift != reach_lift || o.anlage >= reaches[group].size()) {
            return true;
        }
        const auto& box = reaches[group][o.anlage][o.rotation & 3U];
        if (!box) {
            return false;
        }
        const auto [ax, ay] = tile_top2(2 * o.x + fp.first, 2 * o.y + fp.second, group);
        const int x = ax + box->x;
        const int y = ay - raises[group][o.height()] + box->y;
        return x < local.x + local.w && x + box->w > local.x &&
               y - pad < local.y + local.h && y + box->h + pad > local.y;
    }
    /// Created with the caches, so every reader sees the same pointer (no lazy publication).
    std::shared_ptr<FlowBuild> flow_build = std::make_shared<FlowBuild>();
    std::vector<std::thread> flow_threads;
    std::once_flag flow_build_once;
    std::once_flag river_cfg_once;
    bool river_cfg_ok = true;
    SpriteCache sprites;
    FrameTable frame_table;

    // The last generation can be released by a flow builder itself (it holds the scene for a
    // solve): that builder cannot join itself, so it detaches its own thread. The other builders
    // are idle here: no solve can hold a scene of these caches once the last owner is gone (a
    // solve holds its scene, and a non-shared scene's destructor waits for its solves).
    ~SceneCaches() {
        {
            const std::lock_guard lock(flow_build->mutex);
            flow_build->stop = true;
        }
        flow_build->wake.notify_all();
        for (std::thread& t : flow_threads) {
            if (t.get_id() == std::this_thread::get_id()) {
                t.detach();
            } else if (t.joinable()) {
                t.join();
            }
        }
    }
};

namespace {

/// The process's accounted bytes (PayloadCounts). Constant-initialised atomics: no allocation and
/// no lock on any path that adds or subtracts, including a first use from a last owner's release.
struct PayloadLedger {
    std::array<std::atomic<std::size_t>, kPayloadKinds> live{}, peak{}, allocations{};
};
constinit PayloadLedger g_payload{};

/// An accounted allocation: the token first, so it is destroyed after the value.
template <class T> struct Held {
    PayloadToken token;
    T value;
};

} // namespace

PayloadCounts payload_counts() {
    PayloadCounts c;
    for (std::size_t k = 0; k < kPayloadKinds; ++k) {
        c.live[k] = g_payload.live[k].load(std::memory_order_relaxed);
        c.peak[k] = g_payload.peak[k].load(std::memory_order_relaxed);
        c.allocations[k] = g_payload.allocations[k].load(std::memory_order_relaxed);
    }
    return c;
}

PayloadToken::PayloadToken(PayloadToken&& other) noexcept
    : kind_(other.kind_), bytes_(other.bytes_), held_(std::exchange(other.held_, false)) {}

PayloadToken& PayloadToken::operator=(PayloadToken&& other) noexcept {
    if (this != &other) {
        release();
        kind_ = other.kind_;
        bytes_ = other.bytes_;
        held_ = std::exchange(other.held_, false);
    }
    return *this;
}

void PayloadToken::reset(PayloadKind kind, std::size_t bytes) noexcept {
    release();
    kind_ = kind;
    bytes_ = bytes;
    held_ = true;
    const auto k = static_cast<std::size_t>(kind);
    const std::size_t now = g_payload.live[k].fetch_add(bytes, std::memory_order_relaxed) + bytes;
    g_payload.allocations[k].fetch_add(1, std::memory_order_relaxed);
    std::size_t peak = g_payload.peak[k].load(std::memory_order_relaxed);
    while (now > peak &&
           !g_payload.peak[k].compare_exchange_weak(peak, now, std::memory_order_relaxed)) {
    }
}

void PayloadToken::release() noexcept {
    if (!held_) {
        return;
    }
    held_ = false;
    const auto k = static_cast<std::size_t>(kind_);
    g_payload.live[k].fetch_sub(bytes_, std::memory_order_relaxed);
    g_payload.allocations[k].fetch_sub(1, std::memory_order_relaxed);
}

std::size_t lists_bytes(const IslandLists& lists) {
    std::size_t n = 0;
    for (const auto* v :
         {&lists.below, &lists.below_enhanced, &lists.above, &lists.above_enhanced, &lists.other,
          &lists.falls_below, &lists.falls_above, &lists.river_sprites, &lists.river_obstacles}) {
        n += v->capacity() * sizeof(Prepared);
    }
    return n + lists.rivers.capacity() * sizeof(sea::RiverPiece) +
           lists.animated_other_indices.capacity() * sizeof(std::size_t) +
           lists.walkable_decks.capacity() * sizeof(WalkableDeck) +
           lists.wplane_quads.capacity() * sizeof(formats::objectpos::WPlaneQuad) +
           lists.other_grid.offsets.capacity() * sizeof(std::uint32_t) +
           lists.other_grid.indices.capacity() * sizeof(std::uint32_t);
}

std::size_t buffers_bytes(const Buffers& buffers) {
    std::size_t n = buffers.capacity() * sizeof(Buffers::value_type);
    for (const auto& b : buffers) {
        n += b.capacity();
    }
    return n;
}

std::shared_ptr<const Buffers> accounted_buffers(Buffers buffers, PayloadKind kind) {
    auto held = std::make_shared<Held<Buffers>>();
    held->value = std::move(buffers);
    held->token.reset(kind, buffers_bytes(held->value));
    return std::shared_ptr<const Buffers>(held, &held->value);
}

namespace {

void painter_sort_fast(std::vector<Prepared>& list) {
    auto painter_less = [](const Prepared& a, const Prepared& b) {
        const std::uint32_t ka =
            std::uint32_t{a.first.x} + a.second.first + a.first.y + a.second.second;
        const std::uint32_t kb =
            std::uint32_t{b.first.x} + b.second.first + b.first.y + b.second.second;
        return ka != kb ? ka < kb : a.first.x < b.first.x;
    };
    const std::size_t n = list.size();
    if (n < 256u) {
        std::stable_sort(list.begin(), list.end(), painter_less);
        return;
    }
    std::uint32_t max_x = 0u;
    std::uint32_t max_k = 0u;
    for (const Prepared& p : list) {
        const std::uint32_t x = p.first.x;
        const std::uint32_t k = x + p.second.first + p.first.y + p.second.second;
        if (x > max_x) {
            max_x = x;
        }
        if (k > max_k) {
            max_k = k;
        }
    }
    // 2-pass stable LSD counting sort on (x), then (k = x + fp_w + y + fp_h):
    // O(N) with zero comparisons, 100% bit-identical to std::stable_sort(..., painter_less).
    if (max_x >= 4096u || max_k >= 8192u) {
        std::stable_sort(list.begin(), list.end(), painter_less);
        return;
    }
    std::vector<std::uint32_t> counts(std::max(max_x, max_k) + 2u, 0u);
    std::vector<Prepared> scratch(n);
    // Pass 1: stable count-sort by first.x
    for (const Prepared& p : list) {
        ++counts[std::size_t{p.first.x} + 1u];
    }
    for (std::size_t i = 1u; i <= max_x; ++i) {
        counts[i] += counts[i - 1u];
    }
    for (const Prepared& p : list) {
        scratch[counts[p.first.x]++] = p;
    }
    // Pass 2: stable count-sort by painter_key k
    std::fill_n(counts.begin(), static_cast<std::size_t>(max_k) + 2u, 0u);
    for (const Prepared& p : scratch) {
        const std::uint32_t k =
            std::uint32_t{p.first.x} + p.second.first + p.first.y + p.second.second;
        ++counts[std::size_t{k} + 1u];
    }
    for (std::size_t i = 1u; i <= max_k; ++i) {
        counts[i] += counts[i - 1u];
    }
    for (const Prepared& p : scratch) {
        const std::uint32_t k =
            std::uint32_t{p.first.x} + p.second.first + p.first.y + p.second.second;
        list[counts[k]++] = p;
    }
}

} // namespace

std::shared_ptr<const IslandLists>
Scene::SceneCaches::build_lists(const insel::Island& i,
                                const formats::anlagen::AnlagenFile& anlagen,
                                const AnlagenMetaCache* prebuilt, PayloadKind kind) {
    auto held = std::make_shared<Held<IslandLists>>();
    IslandLists& d = held->value;
    auto in = [](const auto& ids, const insel::PlacedObject& o) {
        return std::find(ids.begin(), ids.end(), o.anlage) != ids.end();
    };
    // Single-pass parse + dedup + 12-bit flat Anlagen cache: replaces 3x prepare_objects (3x
    // std::set builds) and 90k+ hash/entry lookups per Huge island with one contiguous pass.
    std::size_t est_objs = 0u;
    for (const auto& rec : i.records) {
        est_objs += rec.payload.size() / 6u;
    }
    std::vector<insel::PlacedObject> objs;
    objs.reserve(est_objs);
    for (const auto r : kObjectRecords) {
        if (auto list = i.objects(r)) {
            objs.insert(objs.end(), list.value().begin(), list.value().end());
        }
    }
    std::sort(objs.begin(), objs.end());
    objs.erase(std::unique(objs.begin(), objs.end()), objs.end());

    const bool use_prebuilt = (prebuilt != nullptr && prebuilt->entries.size() == 4096u);
    struct AnlageMeta {
        std::uint8_t resolved = 0; // 0 = unseen, 1 = cached
        std::uint8_t is_water = 0;
        std::uint8_t fp_w = 1;
        std::uint8_t fp_h = 1;
        std::uint8_t is_animated = 0;
        std::uint8_t wplane_seen = 0;
        std::uint16_t wplane_count = 0;
        std::uint32_t wplane_offset = 0;
    };
    std::vector<AnlageMeta> meta_lut;
    if (!use_prebuilt) {
        meta_lut.resize(4096u);
    }
    constexpr std::size_t kMaxSetSlots = 4;
    auto resolve_meta = [&](std::uint32_t aid) -> AnlageMeta& {
        AnlageMeta& m = meta_lut[aid];
        if (m.resolved != 0u) {
            return m;
        }
        m.resolved = 1u;
        const formats::figuren::Entry* e = anlagen.entry(aid);
        if (e != nullptr) {
            if (!e->gfx.empty()) {
                const auto& prefix = e->gfx.front().prefix;
                m.is_water = (prefix.size() > 2 && prefix[2] == kKindWater) ? 1u : 0u;
                const bool is_water_piece = (aid >= 2701u && aid <= 2709u);
                const std::size_t set_count =
                    is_water_piece ? 1u : std::min<std::size_t>(e->gfx.size(), kMaxSetSlots);
                for (std::size_t si = 0; si < set_count; ++si) {
                    if (sprite_set_animated(e->gfx[si])) {
                        m.is_animated = 1u;
                        break;
                    }
                }
            }
            if (const auto head = e->record("HEAD"); head && head->size() >= 2) {
                m.fp_w = (*head)[0];
                m.fp_h = (*head)[1];
            }
        }
        return m;
    };

    d.other.reserve(objs.size());
    for (const auto& o : objs) {
        bool water = false;
        std::uint8_t fpw = 1u, fph = 1u;
        if (o.anlage < 4096u) {
            if (use_prebuilt) {
                const auto& m = prebuilt->entries[o.anlage];
                water = (m.is_water != 0u);
                fpw = m.fp_w;
                fph = m.fp_h;
            } else {
                const AnlageMeta& m = resolve_meta(o.anlage);
                water = (m.is_water != 0u);
                fpw = m.fp_w;
                fph = m.fp_h;
            }
        } else {
            if (const formats::figuren::Entry* e = anlagen.entry(o.anlage);
                e != nullptr && !e->gfx.empty()) {
                const auto& prefix = e->gfx.front().prefix;
                water = prefix.size() > 2 && prefix[2] == kKindWater;
            }
            const auto fp =
                anlagen.footprint(o.anlage).value_or(std::pair{std::uint8_t{1}, std::uint8_t{1}});
            fpw = fp.first;
            fph = fp.second;
        }
        const Prepared pr{o, o.footprint(fpw, fph)};
        if (!water) {
            d.other.push_back(pr);
        } else if (std::int64_t{o.height()} < kWaterline) {
            d.below.push_back(pr);
        } else {
            d.above.push_back(pr);
        }
    }
    painter_sort_fast(d.below);
    painter_sort_fast(d.above);
    painter_sort_fast(d.other);

    // Enhanced water: river pieces become the river surface
    // (sea::IslandWater); waterfalls and mouths give it their shape
    // (falls_below/falls_above, Scene::water_field_from); surf is drawn
    // by the sea itself.
    for (const auto& p : d.below) {
        if (in(kRiverFallAnlagen, p.first)) {
            d.falls_below.push_back(p);
        } else if (p.first.anlage != kSurfAnlage) {
            d.below_enhanced.push_back(p);
        }
    }
    for (const auto& p : d.above) {
        if (in(kRiverAnlagen, p.first)) {
            d.river_sprites.push_back(p);
            d.rivers.emplace_back(p.first.x, p.first.y, p.second.first, p.second.second,
                                  p.first.height());
        } else if (in(kRiverFallAnlagen, p.first)) {
            d.falls_above.push_back(p);
        } else {
            d.above_enhanced.push_back(p);
        }
    }
    if (!d.rivers.empty()) {
        // The format stores 12-bit type IDs. Resolve PRODTYPE once per distinct ID.
        std::array<std::uint8_t, 4096> contact{};
        for (const auto* objects : {&d.other, &d.above_enhanced, &d.below_enhanced}) {
            for (const auto& p : *objects) {
                const auto id = p.first.anlage;
                if (id >= contact.size()) {
                    continue;
                }
                if (use_prebuilt) {
                    if (prebuilt->entries[id].is_river_obstacle != 0u) {
                        d.river_obstacles.push_back(p);
                    }
                } else {
                    if (contact[id] == 0) {
                        contact[id] = river::is_obstacle_anlage(anlagen, id) ? 2 : 1;
                    }
                    if (contact[id] == 2) {
                        d.river_obstacles.push_back(p);
                    }
                }
            }
        }
    }
    std::array<std::uint32_t, 4096> prebuilt_wp_local{};
    std::array<std::uint8_t, 4096> prebuilt_wp_copied{};
    auto record_deck = [&](const Prepared& p) {
        const std::uint32_t aid = p.first.anlage;
        const std::uint8_t rot = p.first.rotation & 3U;
        const std::uint8_t w0 = (rot & 1U) != 0U ? p.second.second : p.second.first;
        const std::uint8_t h0 = (rot & 1U) != 0U ? p.second.first : p.second.second;
        std::uint32_t wp_off = 0u;
        std::uint16_t wp_cnt = 0u;
        if (aid < 4096u) {
            if (use_prebuilt) {
                const auto& m = prebuilt->entries[aid];
                if (m.wplane_count > 0u) {
                    if (prebuilt_wp_copied[aid] == 0u) {
                        prebuilt_wp_copied[aid] = 1u;
                        prebuilt_wp_local[aid] = static_cast<std::uint32_t>(d.wplane_quads.size());
                        const auto first = prebuilt->wplane_quads.begin() + m.wplane_offset;
                        d.wplane_quads.insert(d.wplane_quads.end(), first, first + m.wplane_count);
                    }
                    wp_off = prebuilt_wp_local[aid];
                    wp_cnt = m.wplane_count;
                }
            } else {
                AnlageMeta& m = meta_lut[aid];
                if (m.wplane_seen == 0u) {
                    m.wplane_seen = 1u;
                    if (const formats::figuren::Entry* entry = anlagen.entry(aid);
                        entry != nullptr) {
                        if (const auto rec = entry->record("OBJECTPOS"); rec.has_value()) {
                            if (const auto parsed = formats::objectpos::ObjectPos::parse(*rec);
                                parsed.ok()) {
                                const auto quads = parsed.value().wplanes();
                                if (!quads.empty()) {
                                    m.wplane_offset =
                                        static_cast<std::uint32_t>(d.wplane_quads.size());
                                    m.wplane_count = static_cast<std::uint16_t>(quads.size());
                                    d.wplane_quads.insert(d.wplane_quads.end(), quads.begin(),
                                                          quads.end());
                                }
                            }
                        }
                    }
                }
                wp_off = m.wplane_offset;
                wp_cnt = m.wplane_count;
            }
        }
        if (wp_cnt > 0u) {
            d.walkable_decks.push_back(WalkableDeck{
                p.first.x, p.first.y, p.second.first, p.second.second, w0, h0, p.first.height(),
                rot, 3U, wp_cnt, wp_off});
            return;
        }
        if (!is_walkable_deck_anlage(aid)) {
            return;
        }
        d.walkable_decks.push_back(WalkableDeck{
            p.first.x, p.first.y, p.second.first, p.second.second, w0, h0, p.first.height(), rot,
            walkable_deck_kind(aid), 0u, 0u});
    };
    for (const auto& p : d.above) {
        record_deck(p);
    }
    for (std::size_t idx = 0; idx < d.other.size(); ++idx) {
        record_deck(d.other[idx]);
        const std::uint32_t id = d.other[idx].first.anlage;
        if (id < 4096u) {
            const std::uint8_t anim =
                use_prebuilt ? prebuilt->entries[id].is_animated : meta_lut[id].is_animated;
            if (anim != 0u) {
                d.animated_other_indices.push_back(idx);
            }
        } else if (const formats::figuren::Entry* entry = anlagen.entry(id);
                   entry != nullptr && !entry->gfx.empty()) {
            const std::size_t set_count = std::min<std::size_t>(entry->gfx.size(), kMaxSetSlots);
            for (std::size_t si = 0; si < set_count; ++si) {
                if (sprite_set_animated(entry->gfx[si])) {
                    d.animated_other_indices.push_back(idx);
                    break;
                }
            }
        }
    }
    // Build compact CSR 32x32-tile spatial index over `d.other` (exact capacity == size).
    if (!d.other.empty() && i.width > 0u && i.height > 0u) {
        constexpr std::uint32_t kShift = IslandTileGrid::kCellShift;
        constexpr std::uint32_t kCell = 1u << kShift;
        const std::uint16_t gw = static_cast<std::uint16_t>((i.width + kCell - 1u) >> kShift);
        const std::uint16_t gh = static_cast<std::uint16_t>((i.height + kCell - 1u) >> kShift);
        const std::size_t ncells = std::size_t{gw} * gh;
        d.other_grid.grid_w = gw;
        d.other_grid.grid_h = gh;
        d.other_grid.offsets.assign(ncells + 1u, 0u);
        d.other_grid.indices.resize(d.other.size());
        std::uint16_t max_aid = 0u;
        std::uint8_t max_fp = 1u;
        bool unbounded = false;
        for (const Prepared& p : d.other) {
            if (p.first.anlage >= 4096u) {
                unbounded = true;
            } else if (p.first.anlage > max_aid) {
                max_aid = p.first.anlage;
            }
            max_fp = std::max<std::uint8_t>(max_fp, std::max(p.second.first, p.second.second));
            const std::uint32_t gx =
                std::min<std::uint32_t>(p.first.x >> kShift, static_cast<std::uint32_t>(gw - 1u));
            const std::uint32_t gy =
                std::min<std::uint32_t>(p.first.y >> kShift, static_cast<std::uint32_t>(gh - 1u));
            ++d.other_grid.offsets[std::size_t{gy} * gw + gx + 1u];
        }
        d.other_grid.max_anlage = max_aid;
        d.other_grid.max_fp = max_fp;
        d.other_grid.has_unbounded = unbounded;
        for (std::size_t c = 0; c < ncells; ++c) {
            d.other_grid.offsets[c + 1u] += d.other_grid.offsets[c];
        }
        std::vector<std::uint32_t> write_pos = d.other_grid.offsets;
        for (std::size_t idx = 0; idx < d.other.size(); ++idx) {
            const Prepared& p = d.other[idx];
            const std::uint32_t gx =
                std::min<std::uint32_t>(p.first.x >> kShift, static_cast<std::uint32_t>(gw - 1u));
            const std::uint32_t gy =
                std::min<std::uint32_t>(p.first.y >> kShift, static_cast<std::uint32_t>(gh - 1u));
            const std::size_t cell = std::size_t{gy} * gw + gx;
            d.other_grid.indices[write_pos[cell]++] = static_cast<std::uint32_t>(idx);
        }
    }
    held->token.reset(kind, lists_bytes(d));
    return std::shared_ptr<const IslandLists>(held, &d);
}

void Scene::SceneCaches::build_anlagen_meta(const formats::anlagen::AnlagenFile& anlagen) {
    anlagen_meta.entries.assign(4096u, AnlagenMetaEntry{});
    anlagen_meta.wplane_quads.clear();
    constexpr std::size_t kMaxSetSlots = 4;
    for (const auto& entry : anlagen.entries) {
        const std::uint32_t aid = entry.id;
        if (aid >= 4096u || anlagen.entry(aid) != &entry) {
            continue;
        }
        AnlagenMetaEntry& m = anlagen_meta.entries[aid];
        if (!entry.gfx.empty()) {
            const auto& prefix = entry.gfx.front().prefix;
            m.is_water = (prefix.size() > 2 && prefix[2] == kKindWater) ? 1u : 0u;
            const bool is_water_piece = (aid >= 2701u && aid <= 2709u);
            const std::size_t set_count =
                is_water_piece ? 1u : std::min<std::size_t>(entry.gfx.size(), kMaxSetSlots);
            for (std::size_t si = 0; si < set_count; ++si) {
                if (sprite_set_animated(entry.gfx[si])) {
                    m.is_animated = 1u;
                    break;
                }
            }
        }
        if (const auto head = entry.record("HEAD"); head && head->size() >= 2) {
            m.fp_w = (*head)[0];
            m.fp_h = (*head)[1];
        }
        m.is_river_obstacle = river::is_obstacle_anlage(anlagen, aid) ? 1u : 0u;
        if (const auto rec = entry.record("OBJECTPOS"); rec.has_value()) {
            if (const auto parsed = formats::objectpos::ObjectPos::parse(*rec); parsed.ok()) {
                const auto quads = parsed.value().wplanes();
                if (!quads.empty()) {
                    m.wplane_offset = static_cast<std::uint32_t>(anlagen_meta.wplane_quads.size());
                    m.wplane_count = static_cast<std::uint16_t>(quads.size());
                    anlagen_meta.wplane_quads.insert(anlagen_meta.wplane_quads.end(),
                                                     quads.begin(), quads.end());
                }
            }
        }
    }
}

std::shared_ptr<const IslandLists>
Scene::build_island_lists(const insel::Island& i, const formats::anlagen::AnlagenFile& anlagen,
                          PayloadKind kind) {
    return SceneCaches::build_lists(i, anlagen, nullptr, kind);
}

std::shared_ptr<const IslandLists>
Scene::build_island_lists_cached(const insel::Island& i, PayloadKind kind) const {
    return SceneCaches::build_lists(i, anlagen, caches_ ? &caches_->anlagen_meta : nullptr, kind);
}

std::shared_ptr<Scene> Scene::create(std::string name, std::vector<insel::Island> islands,
                                     assets::island::GroundTextures textures,
                                     formats::anlagen::AnlagenFile anlagen, Lift lift,
                                     Backing backing, Backing shared_backing) {
    return std::shared_ptr<Scene>(new Scene(std::move(name), std::move(islands),
                                            std::move(textures), std::move(anlagen), lift,
                                            std::move(backing), std::move(shared_backing)),
                                  SceneReclaimDeleter{&SceneReclaimer::shared()});
}

std::shared_ptr<Scene> Scene::create_sharing_caches(const Scene& cache_source, std::string name,
                                                    std::vector<insel::Island> islands,
                                                    Backing backing) {
    return std::shared_ptr<Scene>(
        new Scene(cache_source, std::move(name), std::move(islands), std::move(backing)),
        SceneReclaimDeleter{&SceneReclaimer::shared()});
}

struct SceneReclaimer::Impl {
    std::mutex mutex;
    std::condition_variable wake;
    /// The waiting scenes, linked through Scene::reclaim_next_ (owned here until destroyed).
    const Scene* head = nullptr;
    std::uint64_t queued = 0, completed = 0;
    std::size_t waiting = 0, peak_waiting = 0;
    std::size_t bytes_waiting = 0, peak_bytes_waiting = 0;
    std::size_t bytes_in_flight = 0;
    bool busy = false;
    std::thread::id last_thread;
    std::function<void()> gate;
    std::function<void(const Scene&)> observer;
    std::thread thread;
};

SceneReclaimer& SceneReclaimer::shared() {
    // Leaked on purpose: a generation may outlive every static object that could have dropped it.
    static SceneReclaimer* reclaimer = new SceneReclaimer();
    return *reclaimer;
}

SceneReclaimer::SceneReclaimer() : impl_(std::make_unique<Impl>()) {
    Impl* im = impl_.get();
    im->thread = std::thread([im] {
        for (;;) {
            const Scene* dead = nullptr;
            std::size_t own = 0;
            std::function<void()> gate;
            std::function<void(const Scene&)> observer;
            {
                std::unique_lock lock(im->mutex);
                im->wake.wait(lock, [im] { return im->head != nullptr; });
                dead = im->head;
                im->head = dead->reclaim_next_;
                dead->reclaim_next_ = nullptr;
                own = dead->own_bytes();
                --im->waiting;
                im->bytes_waiting -= own;
                // Dequeued is not destroyed: the scene stays counted until delete returns.
                im->bytes_in_flight += own;
                im->busy = true;
                gate = im->gate;
                observer = im->observer;
            }
            if (gate) {
                gate(); // test seam: a stalled reclaimer
            }
            if (observer) {
                observer(*dead); // test seam: which generation is destroyed, on which thread
            }
            // The destruction runs here, on the reclaimer, with no lock held.
            delete dead;
            const std::lock_guard lock(im->mutex);
            im->busy = false;
            im->bytes_in_flight -= own;
            ++im->completed;
            im->last_thread = std::this_thread::get_id();
        }
    });
}

SceneReclaimer::~SceneReclaimer() {
    // Only the process reclaimer is created, and it is never destroyed (see shared()). A reclaimer
    // destroyed some other way cannot be joined from a destruction it runs itself, so its thread is
    // left to finish.
    if (impl_ && impl_->thread.joinable()) {
        impl_->thread.detach();
    }
}

void SceneReclaimer::reclaim(const Scene* scene) noexcept {
    // No allocation, no throw and no walk of the scene on this path: the scene's own link is used,
    // and its byte count was fixed when it was constructed (rounds dx DX2d, dy A4).
    const std::size_t own = scene->own_bytes();
    {
        const std::lock_guard lock(impl_->mutex);
        scene->reclaim_next_ = impl_->head;
        impl_->head = scene;
        ++impl_->queued;
        ++impl_->waiting;
        impl_->peak_waiting = std::max(impl_->peak_waiting, impl_->waiting);
        impl_->bytes_waiting += own;
        impl_->peak_bytes_waiting = std::max(impl_->peak_bytes_waiting, impl_->bytes_waiting);
    }
    impl_->wake.notify_one();
}

void SceneReclaimer::set_test_gate(std::function<void()> gate) {
    const std::lock_guard lock(impl_->mutex);
    impl_->gate = std::move(gate);
}

void SceneReclaimer::set_test_observer(std::function<void(const Scene&)> observer) {
    const std::lock_guard lock(impl_->mutex);
    impl_->observer = std::move(observer);
}

SceneReclaimer::Stats SceneReclaimer::stats() const {
    const std::lock_guard lock(impl_->mutex);
    Stats s;
    s.queued = impl_->queued;
    s.completed = impl_->completed;
    s.waiting = impl_->waiting;
    s.peak_waiting = impl_->peak_waiting;
    s.bytes_waiting = impl_->bytes_waiting;
    s.peak_bytes_waiting = impl_->peak_bytes_waiting;
    s.in_flight = impl_->busy ? 1U : 0U;
    s.bytes_in_flight = impl_->bytes_in_flight;
    return s;
}

std::thread::id SceneReclaimer::last_thread() const {
    const std::lock_guard lock(impl_->mutex);
    return impl_->last_thread;
}

namespace {

/// The descriptor bytes of a record and its children (the payloads they view are not counted:
/// they belong to the backing or to an island's storage).
std::size_t chunk_meta_bytes(const formats::chunk::Chunk& c) {
    std::size_t n = c.children.capacity() * sizeof(formats::chunk::Chunk);
    for (const formats::chunk::Chunk& child : c.children) {
        n += chunk_meta_bytes(child);
    }
    return n;
}

} // namespace

std::size_t Scene::metadata_bytes() const {
    std::size_t n = sizeof(Scene) + name.capacity();
    n += islands.capacity() * sizeof(insel::Island);
    for (const insel::Island& island : islands) {
        n += island.records.capacity() * sizeof(formats::chunk::Chunk);
        for (const formats::chunk::Chunk& rec : island.records) {
            n += chunk_meta_bytes(rec);
        }
    }
    n += island_storage_.capacity() * sizeof(island_storage_[0]);
    n += objects_.capacity() * sizeof(IslandData);
    for (const auto& layout : layouts) {
        n += layout.capacity() * sizeof(Placement);
    }
    return n;
}

// A large wave window contains millions of samples. Restrict each to the islands in
// its tile bin, preserving file order even for overlapping island bounds. Start at
// 64 tiles per bin and bound the directory to 64 x 64 for sparse, far-flung islands.
struct Scene::DepthIndex {
    PayloadToken token;
    unsigned shift = 6;
    unsigned width = 0, height = 0, stride = 0;
    std::vector<std::vector<std::size_t>> bins;

    explicit DepthIndex(std::span<const insel::Island> source) {
        for (const auto& i : source) {
            width = std::max(width, unsigned{i.x} + i.width);
            height = std::max(height, unsigned{i.y} + i.height);
        }
        while (std::max(width, height) > (64u << shift)) {
            ++shift;
        }
        const auto ceil_bin = [&](unsigned t) { return (t + (1u << shift) - 1) >> shift; };
        stride = ceil_bin(width);
        bins.resize(stride * ceil_bin(height));
        for (std::size_t k = 0; k < source.size(); ++k) {
            const auto& i = source[k];
            for (unsigned y = unsigned{i.y} >> shift; y < ceil_bin(unsigned{i.y} + i.height); ++y) {
                for (unsigned x = unsigned{i.x} >> shift; x < ceil_bin(unsigned{i.x} + i.width); ++x) {
                    bins[y * stride + x].push_back(k);
                }
            }
        }
        std::size_t bytes = sizeof(*this) + bins.capacity() * sizeof(bins[0]);
        for (const auto& bin : bins) {
            bytes += bin.capacity() * sizeof(std::size_t);
        }
        token.reset(PayloadKind::Baseline, bytes);
    }

    std::span<const std::size_t> at(float x, float y) const {
        if (!(x >= 0 && y >= 0 && x < static_cast<float>(width) && y < static_cast<float>(height))) {
            return {};
        }
        return bins[(static_cast<unsigned>(y) >> shift) * stride +
                    (static_cast<unsigned>(x) >> shift)];
    }
};

std::size_t Scene::referenced_payload_bytes() const {
    std::vector<const void*> seen;
    std::size_t n = depth_index_->token.bytes() + caches_->reach_bytes.bytes();
    auto first = [&seen](const void* p) {
        if (p == nullptr || std::find(seen.begin(), seen.end(), p) != seen.end()) {
            return false;
        }
        seen.push_back(p);
        return true;
    };
    for (const IslandData& d : objects_) {
        if (first(d.lists.get())) {
            n += lists_bytes(*d.lists);
        }
    }
    for (const auto& storage : island_storage_) {
        if (first(storage.get())) {
            n += buffers_bytes(*storage);
        }
    }
    return n;
}

Scene::Scene(std::string name_, std::vector<insel::Island> islands_,
             assets::island::GroundTextures textures_, formats::anlagen::AnlagenFile anlagen_,
             Lift lift_, Backing backing_, Backing shared_backing_)
    : assets_(std::make_shared<SceneAssets>(SceneAssets{PayloadToken{}, std::move(textures_),
                                                        std::move(anlagen_), std::move(backing_),
                                                        std::move(shared_backing_)})),
      caches_(std::make_shared<SceneCaches>()), name(std::move(name_)),
      islands(std::move(islands_)), textures(assets_->textures), anlagen(assets_->anlagen),
      sprites(caches_->sprites), frame_table(caches_->frame_table), lift(lift_),
      depth_index_(std::make_shared<DepthIndex>(islands)),
      derived_seas_(std::make_shared<std::deque<SeaSlot>>()) {
    caches_->build_reaches(anlagen, lift);
    caches_->build_anlagen_meta(anlagen);
    if (const auto c = sea_floor_colour(islands, assets_->textures)) {
        assets_->textures.set_water(*c);
    }
    std::vector<IslandBox> boxes;
    for (const auto& i : islands) {
        boxes.push_back(IslandBox::of(i));
    }
    for (std::size_t g = 0; g < kGroups; ++g) {
        layouts[g] = layout(boxes, g);
    }
    objects_.resize(islands.size());
    auto build_one = [&](std::size_t idx) {
        IslandData d;
        d.lists = build_island_lists_cached(islands[idx], PayloadKind::Baseline);
        d.grids = ground_grids(islands[idx]);
        d.water = std::make_shared<WaterSlot>();
        d.flow = std::make_shared<FlowSlot>();
        objects_[idx] = std::move(d);
    };
    const std::size_t n_isl = islands.size();
    const std::size_t workers =
        n_isl >= 4u ? std::min<std::size_t>(n_isl, std::max(1u, std::thread::hardware_concurrency()))
                    : 1u;
    if (workers <= 1u) {
        for (std::size_t idx = 0; idx < n_isl; ++idx) {
            build_one(idx);
        }
    } else {
        std::atomic<std::size_t> next{0u};
        auto run = [&] {
            for (std::size_t idx; (idx = next.fetch_add(1u, std::memory_order_relaxed)) < n_isl;) {
                build_one(idx);
            }
        };
        std::vector<std::thread> pool;
        pool.reserve(workers - 1u);
        for (std::size_t t = 1u; t < workers; ++t) {
            pool.emplace_back(run);
        }
        run();
        for (auto& th : pool) {
            th.join();
        }
    }
    if (assets_->backing) {
        assets_->token.reset(PayloadKind::Backing, buffers_bytes(*assets_->backing));
    }
    own_.reset(PayloadKind::Generation, metadata_bytes());
}

Scene::Scene(const Scene& cache_source, std::string name_, std::vector<insel::Island> islands_,
             Backing backing_)
    : assets_(cache_source.assets_), extra_backing_(std::move(backing_)),
      caches_(cache_source.caches_), name(std::move(name_)), islands(std::move(islands_)),
      textures(assets_->textures), anlagen(assets_->anlagen), sprites(caches_->sprites),
      frame_table(caches_->frame_table), lift(cache_source.lift),
      river_cfg(cache_source.river_cfg), shore_height(cache_source.shore_height),
      depth_test(cache_source.depth_test), drape_roads(cache_source.drape_roads),
      flip_terrain_diag(cache_source.flip_terrain_diag),
      depth_index_(std::make_shared<DepthIndex>(islands)), levels_(cache_source.levels_),
      derived_seas_(cache_source.derived_seas_) {
    std::vector<IslandBox> boxes;
    boxes.reserve(islands.size());
    for (const auto& i : islands) {
        boxes.push_back(IslandBox::of(i));
    }
    for (std::size_t g = 0; g < kGroups; ++g) {
        layouts[g] = layout(boxes, g);
    }
    objects_.resize(islands.size());
    auto build_one = [&](std::size_t idx) {
        IslandData d;
        d.lists = build_island_lists_cached(islands[idx], PayloadKind::Baseline);
        d.grids = ground_grids(islands[idx]);
        d.water = std::make_shared<WaterSlot>();
        d.flow = std::make_shared<FlowSlot>();
        objects_[idx] = std::move(d);
    };
    const std::size_t n_isl = islands.size();
    const std::size_t workers =
        n_isl >= 4u ? std::min<std::size_t>(n_isl, std::max(1u, std::thread::hardware_concurrency()))
                    : 1u;
    if (workers <= 1u) {
        for (std::size_t idx = 0; idx < n_isl; ++idx) {
            build_one(idx);
        }
    } else {
        std::atomic<std::size_t> next{0u};
        auto run = [&] {
            for (std::size_t idx; (idx = next.fetch_add(1u, std::memory_order_relaxed)) < n_isl;) {
                build_one(idx);
            }
        };
        std::vector<std::thread> pool;
        pool.reserve(workers - 1u);
        for (std::size_t t = 1u; t < workers; ++t) {
            pool.emplace_back(run);
        }
        run();
        for (auto& th : pool) {
            th.join();
        }
    }
    if (extra_backing_) {
        extra_backing_token_.reset(PayloadKind::Backing, buffers_bytes(*extra_backing_));
    }
    own_.reset(PayloadKind::Generation, metadata_bytes());
}

Scene::Scene(const Scene& base, std::vector<IslandUpdate>&& updates)
    : assets_(base.assets_), extra_backing_(base.extra_backing_), caches_(base.caches_),
      name(base.name), islands(base.islands), textures(base.textures), anlagen(base.anlagen),
      layouts(base.layouts), sprites(base.sprites), frame_table(base.frame_table), lift(base.lift),
      units(base.units), river_cfg(base.river_cfg), shore_height(base.shore_height),
      depth_test(base.depth_test), drape_roads(base.drape_roads),
      flip_terrain_diag(base.flip_terrain_diag), flow_build_fault(base.flow_build_fault),
      island_storage_(base.island_storage_), objects_(base.objects_),
      depth_index_(base.depth_index_), levels_(base.levels_),
      derived_seas_(base.derived_seas_), generation_(base.generation_ + 1) {
    island_storage_.resize(islands.size());
    for (IslandUpdate& u : updates) {
        assert(u.index < objects_.size() && u.lists);
        const IslandLists& old = *objects_[u.index].lists;
        // A changed obstruction invalidates the hydraulic solution even if the
        // bed, water sprites and falls have not changed.
        const bool same_river_input =
            old.rivers.size() == u.lists->rivers.size() &&
            old.falls_below.size() == u.lists->falls_below.size() &&
            old.falls_above.size() == u.lists->falls_above.size() &&
            old.river_sprites.size() == u.lists->river_sprites.size() &&
            std::equal(old.rivers.begin(), old.rivers.end(), u.lists->rivers.begin()) &&
            std::equal(old.falls_below.begin(), old.falls_below.end(),
                       u.lists->falls_below.begin()) &&
            std::equal(old.falls_above.begin(), old.falls_above.end(),
                       u.lists->falls_above.begin()) &&
            std::equal(old.river_sprites.begin(), old.river_sprites.end(),
                       u.lists->river_sprites.begin());
        const bool same_flow_input =
            same_river_input && old.river_obstacles == u.lists->river_obstacles;
        islands[u.index] = std::move(u.island);
        island_storage_[u.index] = std::move(u.storage);
        IslandData& d = objects_[u.index];
        d.lists = std::move(u.lists);
        if (!same_river_input) {
            d.water = std::make_shared<WaterSlot>();
        }
        if (!same_flow_input) {
            d.flow = std::make_shared<FlowSlot>();
        }
    }
    own_.reset(PayloadKind::Generation, metadata_bytes());
}

namespace {

std::optional<Rect> object_reach(const formats::figuren::Entry& entry, std::uint8_t rotation,
                                 std::size_t group, Lift lift, int drape_pad) {
    const auto g = static_cast<std::uint32_t>(group);
    std::optional<Rect> out;
    auto grow = [&](const formats::figuren::FrameSet& fs, bool shadow, std::size_t si,
                    std::pair<int, int> set_anchor) {
        for (const formats::figuren::Frame& frame : fs.frames) {
            const SpriteDraw d{{entry.id, si * 2, shadow, g, 0}, &frame, set_anchor};
            const auto r = d.reach();
            const int pad = (!shadow && is_draped_road_anlage(entry.id)) ? drape_pad : 0;
            const Rect rect{r[0], r[1] - pad, r[2], r[3] + 2 * pad};
            out = out ? out->unite(rect) : rect;
        }
    };
    const bool is_water_piece = (entry.id >= 2701u && entry.id <= 2709u);
    const std::size_t set_count =
        std::min<std::size_t>(entry.gfx.size(), is_water_piece ? 1u : 4u);
    const bool apply_set_offset =
        (set_count > 1u || entry.id == 2509u || entry.id == 2529u);
    for (std::size_t si = 0; si < set_count; ++si) {
        const formats::figuren::GfxSet& set = entry.gfx[si];
        const std::pair<int, int> set_anchor =
            apply_set_offset ? sprite_set_anchor({0, 0}, set, rotation, group, lift)
                             : std::pair{0, 0};
        for (const auto& fs : set.frame_sets) {
            if (fs.group == g) {
                grow(fs, false, si, set_anchor);
            }
        }
        if (set.shadow) {
            for (const auto& fs : set.shadow->frame_sets) {
                if (fs.group == g) {
                    grow(fs, true, si, set_anchor);
                }
            }
        }
    }
    return out;
}

} // namespace

void Scene::SceneCaches::build_reaches(const formats::anlagen::AnlagenFile& anlagen, Lift lift) {
    reach_lift = lift;
    std::size_t bytes = sizeof(reaches) + sizeof(raises);
    std::size_t count = 0;
    for (const auto& entry : anlagen.entries) {
        if (entry.id < 4096) {
            count = std::max(count, std::size_t{entry.id} + 1);
        }
    }
    for (std::size_t g = 0; g < kGroups; ++g) {
        reaches[g].resize(count);
        bytes += reaches[g].capacity() * sizeof(reaches[g][0]);
        for (std::size_t h = 0; h < raises[g].size(); ++h) {
            raises[g][h] = lift.pixels(static_cast<std::uint8_t>(h), g);
        }
        int min_x = 0, max_x2 = 0, min_y = 0, max_y2 = 0;
        for (const auto& entry : anlagen.entries) {
            if (entry.id >= count || anlagen.entry(entry.id) != &entry) {
                continue;
            }
            auto& boxes = reaches[g][entry.id];
            for (std::uint8_t r = 0; r < 4; ++r) {
                boxes[r] = object_reach(entry, r, g, lift, 0);
                if (boxes[r]) {
                    min_x = std::min(min_x, boxes[r]->x);
                    max_x2 = std::max(max_x2, boxes[r]->x + boxes[r]->w);
                    min_y = std::min(min_y, boxes[r]->y);
                    max_y2 = std::max(max_y2, boxes[r]->y + boxes[r]->h);
                }
            }
        }
        max_reach_x0[g] = min_x;
        max_reach_x1[g] = max_x2;
        max_reach_y0[g] = min_y;
        max_reach_y1[g] = max_y2;
    }
    reach_bytes.reset(PayloadKind::Baseline, bytes);
}

std::optional<Rect> Scene::object_bounds(std::size_t index, const Prepared& o,
                                         std::size_t group) const {
    assert(group < kGroups);
    const auto id = o.first.anlage;
    const int pad = depth_test && drape_roads && is_draped_road_anlage(id)
                        ? depth::drape_pad_px(depth::lift_q8(group, lift))
                        : 0;
    std::optional<Rect> out;
    if (pad == 0 && lift == caches_->reach_lift && id < caches_->reaches[group].size()) {
        out = caches_->reaches[group][id][o.first.rotation & 3U];
    } else if (const auto* entry = anlagen.entry(id)) {
        out = object_reach(*entry, o.first.rotation, group, lift, pad);
    }
    if (out) {
        for (const Placement& p : layouts[group]) {
            if (p.index == index) {
                const auto [ax, ay] = tile_top2(2 * o.first.x + o.second.first,
                                                2 * o.first.y + o.second.second, group);
                out->x += ax + p.offset.first;
                out->y += ay - lift.pixels(o.first.height(), group) + p.offset.second;
                return out;
            }
        }
    }
    return std::nullopt;
}

std::shared_ptr<const Scene> Scene::with_islands(std::vector<IslandUpdate> updates) const {
    std::shared_ptr<const Scene> next(new Scene(*this, std::move(updates)),
                                      SceneReclaimDeleter{&SceneReclaimer::shared()});
    // The new generation can solve the flows of the slots it shares with this one, should this
    // generation be retired while its requests are queued. Entries of retired generations go.
    FlowBuild& fb = *caches_->flow_build;
    const std::lock_guard lock(fb.mutex);
    for (std::size_t i = 0; i < next->objects_.size(); ++i) {
        FlowSlot& slot = *next->objects_[i].flow;
        if (slot.state.load(std::memory_order_acquire) == kFlowFailed) {
            continue;
        }
        std::erase_if(slot.waiters,
                      [](const FlowWaiter& w) { return w.shared && w.owner.expired(); });
        if (std::find_if(slot.waiters.begin(), slot.waiters.end(), [&next](const FlowWaiter& w) {
                return w.owner.lock() == next;
            }) == slot.waiters.end()) {
            FlowWaiter me;
            me.owner = next;
            me.shared = true;
            slot.waiters.push_back(std::move(me));
        }
    }
    return next;
}

Scene::~Scene() {
    if (!caches_ || !caches_->flow_build) {
        return;
    }
    FlowBuild& fb = *caches_->flow_build;
    std::unique_lock lock(fb.mutex);
    // Nothing may refer to this scene afterwards: its own queued requests (non-shared askers) are
    // dropped, its entries leave every slot it used, and a solve of this scene in progress finishes
    // first (the builder reads the scene).
    std::vector<std::shared_ptr<FlowSlot>> touched;
    for (const IslandData& d : objects_) {
        if (d.flow) {
            touched.push_back(d.flow);
        }
    }
    for (auto it = fb.queue.begin(); it != fb.queue.end();) {
        if (!it->asker.shared && it->asker.raw == this) {
            touched.push_back(it->slot);
            it = fb.queue.erase(it);
        } else {
            ++it;
        }
    }
    for (const std::shared_ptr<FlowSlot>& slot : touched) {
        std::erase_if(slot->waiters,
                      [this](const FlowWaiter& w) { return w.raw == this && !w.shared; });
        // A slot whose only request was dropped has no solver left: it is not Queued any more.
        const bool requested = std::any_of(fb.queue.begin(), fb.queue.end(),
                                           [&](const FlowRequest& r) { return r.slot == slot; });
        if (!requested) {
            std::uint8_t queued = kFlowQueued;
            slot->state.compare_exchange_strong(queued, kFlowIdle, std::memory_order_acq_rel);
        }
    }
    // Solves already registered for this scene finish first (they read it). A solve registered
    // later cannot be for this scene: its requests were removed above, under this lock.
    fb.solved.wait(lock, [this, &fb] {
        return std::find(fb.active.begin(), fb.active.end(), this) == fb.active.end();
    });
}

void Scene::set_levels(ZoomLevels levels) {
    auto next_seas = std::make_shared<std::deque<SeaSlot>>();
    for (std::size_t i = levels.built_count(); i < levels.size(); ++i) {
        next_seas->emplace_back();
    }
    levels_ = std::move(levels);
    derived_seas_ = std::move(next_seas);
}

Scene::SeaSlot* Scene::sea_slot(std::size_t group) const {
    if (group < kGroups) {
        return &caches_->seas[group];
    }
    if (group >= levels_.size() || !derived_seas_) {
        return nullptr;
    }
    const std::size_t idx = group - levels_.built_count();
    return idx < derived_seas_->size() ? &(*derived_seas_)[idx] : nullptr;
}

std::shared_ptr<const sea::SeaPattern> Scene::sea_shared(std::size_t group) const {
    SeaSlot* s = sea_slot(group);
    if (s == nullptr) {
        return nullptr;
    }
    const std::lock_guard lock(s->mutex);
    if (!s->ready.load(std::memory_order_relaxed)) {
        if (group < kGroups) {
            if (auto made = sea::SeaPattern::build(anlagen, group, lift, textures.water(), sprites)) {
                s->pattern = std::make_shared<const sea::SeaPattern>(std::move(*made));
            }
        } else if (const auto src = sea_shared(levels_[group].source)) {
            // A derived level: the pattern of its source reduced once.
            s->pattern = std::make_shared<const sea::SeaPattern>(sea::SeaPattern::reduced(*src));
        }
        s->ready.store(true, std::memory_order_release);
    }
    return s->pattern;
}

const sea::SeaPattern* Scene::sea(std::size_t group) const {
    return sea_shared(group).get();
}

const sea::SeaPattern* Scene::sea_if_ready(std::size_t group) const {
    const SeaSlot* s = sea_slot(group);
    return s != nullptr && s->ready.load(std::memory_order_acquire) ? s->pattern.get() : nullptr;
}

void Scene::release_sea(std::size_t group) const {
    SeaSlot* s = sea_slot(group);
    if (s == nullptr || !s->ready.load(std::memory_order_acquire)) {
        return;
    }
    const std::lock_guard lock(s->mutex);
    if (s->pattern) { // a missing one stays known as missing
        s->ready.store(false, std::memory_order_release);
        s->pattern.reset();
    }
}

bool Scene::sea_built(std::size_t group) const {
    const SeaSlot* s = sea_slot(group);
    return s != nullptr && s->ready.load(std::memory_order_acquire);
}

std::pair<bool, bool> Scene::has_water_objects(std::size_t index) const {
    const auto& o = objects_[index];
    return {!o.lists->below.empty(), !o.lists->above.empty()};
}

std::vector<SpriteDraw> Scene::preview_sprites(std::size_t index, std::uint16_t anlage,
                                               std::uint8_t rotation, std::uint16_t x,
                                               std::uint16_t y, std::uint8_t height,
                                               std::size_t group, std::uint64_t time_ms,
                                               AnimFilter anim_filter) const {
    std::vector<SpriteDraw> out;
    if (group >= kGroups) {
        return out;
    }
    const Placement* placed = nullptr;
    for (const Placement& p : layouts[group]) {
        if (p.index == index) {
            placed = &p;
        }
    }
    if (placed == nullptr) {
        return out;
    }
    formats::insel::PlacedObject o;
    o.anlage = anlage;
    o.rotation = static_cast<std::uint8_t>(rotation & 3U);
    o.state = static_cast<std::uint16_t>(std::uint16_t{height} << 8);
    o.x = x;
    o.y = y;
    // The footprint as prepare_objects gives it (the entry's, odd rotations swapped).
    const auto fp = anlagen.footprint(anlage).value_or(std::pair{std::uint8_t{1}, std::uint8_t{1}});
    const std::vector<Prepared> list{Prepared{o, o.footprint(fp.first, fp.second)}};
    place_prepared(
        list, anlagen, group, lift, time_ms, [](int, int, int, int) { return true; }, out,
        anim_filter);
    if (anim_filter == AnimFilter::StillOnly) {
        bool has_body = false;
        for (const SpriteDraw& d : out) {
            if (!d.is_shadow()) {
                has_body = true;
                break;
            }
        }
        if (!has_body) {
            out.clear();
            place_prepared(
                list, anlagen, group, lift, 0, [](int, int, int, int) { return true; }, out,
                AnimFilter::All);
        }
    }
    for (SpriteDraw& d : out) {
        d.anchor = {d.anchor.first + placed->offset.first, d.anchor.second + placed->offset.second};
    }
    return out;
}

std::vector<SpriteDraw> Scene::sprites_in(Rect rect, std::size_t group, std::uint64_t time_ms,
                                          SpriteLayer layer, WaterStyle style) const {
    std::vector<SpriteDraw> out;
    if (group >= kGroups) {
        return out; // no scene content at a derived level (set_levels)
    }
    for (const auto& p : layouts[group]) {
        if (!p.bounds.intersect(rect)) {
            continue;
        }
        const auto& o = objects_[p.index];
        const std::vector<Prepared>& list =
            layer == SpriteLayer::WaterBelow   ? o.lists->below_list(style)
            : layer == SpriteLayer::WaterAbove ? o.lists->above_list(style)
                                               : o.lists->other;
        const std::size_t start = out.size();
        std::vector<Prepared> grid_filtered;
        std::span<const Prepared> active = list;
        if (layer == SpriteLayer::Objects && list.size() >= 64 &&
            caches_->grid_usable(o.lists->other_grid, group, lift)) {
            const Rect local{rect.x - p.offset.first, rect.y - p.offset.second, rect.w, rect.h};
            const auto& grid = o.lists->other_grid;
            const auto [gx0, gx1, gy0, gy1] = caches_->grid_cell_range(grid, local, group, 0);
            std::vector<std::uint32_t> hits;
            for (int gy = gy0; gy <= gy1; ++gy) {
                const std::size_t row = static_cast<std::size_t>(gy) * grid.grid_w;
                for (int gx = gx0; gx <= gx1; ++gx) {
                    const std::size_t c = row + static_cast<std::size_t>(gx);
                    const std::uint32_t b = grid.offsets[c];
                    const std::uint32_t e = grid.offsets[c + 1u];
                    for (std::uint32_t i = b; i < e; ++i) {
                        const std::uint32_t idx = grid.indices[i];
                        if (caches_->may_touch(list[idx], local, group, lift, 0)) {
                            hits.push_back(idx);
                        }
                    }
                }
            }
            std::sort(hits.begin(), hits.end());
            grid_filtered.reserve(hits.size());
            for (const std::uint32_t idx : hits) {
                grid_filtered.push_back(list[idx]);
            }
            active = grid_filtered;
        }
        place_prepared(
            active, anlagen, group, lift, time_ms,
            [&](int x, int y, int w, int h) {
                return Rect{x + p.offset.first, y + p.offset.second, w, h}
                    .intersect(rect)
                    .has_value();
            },
            out);
        for (std::size_t k = start; k < out.size(); ++k) {
            auto& d = out[k];
            d.anchor = {d.anchor.first + p.offset.first, d.anchor.second + p.offset.second};
            if (layer != SpriteLayer::Objects && style == WaterStyle::Enhanced && !d.is_shadow()) {
                std::get<1>(d.key) |= kSmoothed;
            }
        }
    }
    return out;
}

std::vector<SpriteDraw> Scene::animated_sprites(
    Rect rect, std::size_t group, std::uint64_t time_ms, const ObjectsExclusion* exclude,
    std::span<const std::pair<int, int>> suppressed_tiles) const {
    std::vector<SpriteDraw> out;
    if (group >= kGroups) {
        return out;
    }
    for (const auto& p : layouts[group]) {
        if (!p.bounds.intersect(rect)) {
            continue;
        }
        const auto& o = objects_[p.index];
        const auto& anim_indices = o.lists->animated_other_indices;
        if (anim_indices.empty()) {
            continue;
        }
        const auto& isl = islands[p.index];
        const int ix = static_cast<int>(isl.x);
        const int iy = static_cast<int>(isl.y);
        const Rect local{rect.x - p.offset.first, rect.y - p.offset.second, rect.w, rect.h};
        std::vector<Prepared> filtered;
        filtered.reserve(anim_indices.size());
        const bool has_excl =
            exclude != nullptr && exclude->island == p.index && !exclude->indices.empty();
        for (const std::size_t k : anim_indices) {
            if (has_excl && std::binary_search(exclude->indices.begin(), exclude->indices.end(), k)) {
                continue;
            }
            const Prepared& pr = o.lists->other[k];
            if (!caches_->may_touch(pr, local, group, lift, 0)) {
                continue;
            }
            if (!suppressed_tiles.empty()) {
                const std::pair<int, int> wt{ix + static_cast<int>(pr.first.x),
                                             iy + static_cast<int>(pr.first.y)};
                if (std::find(suppressed_tiles.begin(), suppressed_tiles.end(), wt) !=
                    suppressed_tiles.end()) {
                    continue;
                }
            }
            filtered.push_back(pr);
        }
        if (filtered.empty()) {
            continue;
        }
        const std::size_t start = out.size();
        place_prepared(
            filtered, anlagen, group, lift, time_ms,
            [&](int x, int y, int w, int h) {
                return Rect{x + p.offset.first, y + p.offset.second, w, h}
                    .intersect(rect)
                    .has_value();
            },
            out, AnimFilter::AnimatedOnly);
        for (std::size_t k = start; k < out.size(); ++k) {
            out[k].anchor = {out[k].anchor.first + p.offset.first,
                             out[k].anchor.second + p.offset.second};
            out[k].parent_sort_y += p.offset.second;
        }
    }
    return out;
}

const sea::IslandWater* Scene::island_water(std::size_t i) const {
    IslandData& d = objects_[i];
    std::call_once(d.water->once, [&] {
        const profile::Scope stage(profile::Stage::island_water);
        d.water->water = sea::IslandWater::build(islands[i], d.lists->rivers,
                                                 river_cfg.gap_patch_tiles, shore_height);
        if (d.water->water) {
            d.water->water->flip_diag = flip_terrain_diag;
        }
    });
    return d.water->water ? &*d.water->water : nullptr;
}

sea::WaterField Scene::water_field(Rect rect, std::size_t group) const {
    const auto probe = ground_with_probe(rect, group, false).second;
    return water_field_from(rect, probe, group);
}

namespace {

/// Box blur of the alpha channel of `c` (radius r, two passes of a horizontal
/// and a vertical box = a tent-like kernel; edge pixels repeat). Exact integer
/// sums in sliding windows (the kernel weight is (2r+1)^4 · 255), so the cost
/// per pixel does not grow with r and chunks without any alpha are free.
/// `close`: every pixel with any alpha in its 3 x 3 neighbourhood counts as
/// fully covered first (fills the holes of a 50 % checkerboard sprite).
} // namespace

namespace detail {

std::vector<float> blurred_alpha(const Canvas& c, int r, bool close, WindowOptions options) {
    const auto cw = static_cast<int>(c.width), ch = static_cast<int>(c.height);
    std::vector<float> out(c.width * c.height, 0.0F);
    int bx0 = cw, by0 = ch, bx1 = -1, by1 = -1;
    for (int y = 0; y < ch; ++y) {
        for (int x = 0; x < cw; ++x) {
            if (c.pixels[static_cast<std::size_t>(y * cw + x) * 4 + 3] != 0) {
                bx0 = std::min(bx0, x);
                bx1 = std::max(bx1, x);
                by0 = std::min(by0, y);
                by1 = std::max(by1, y);
            }
        }
    }
    if (bx1 < 0) {
        return out;
    }
    // Only the bounding box of the alpha plus the reach of the filters can be
    // non-zero (iso.md, "Bounded blur and chamfer"): the closing reaches 1 pixel,
    // the two box passes in each direction r each, so the output reaches 2r (+ 1
    // with the closing). The inputs of every pass reach less than that (a pass
    // adds r), so the border of the window is zero in them, and the edge repeat of
    // a line there equals the zeros it replaces. The window is clipped to the
    // canvas, where the edge repeat is the real one.
    const int margin =
        options.bounded ? std::max(0, 2 * r + (close ? 1 : 0) - options.shrink) : cw + ch;
    const int x0 = std::max(0, bx0 - margin), y0 = std::max(0, by0 - margin);
    const int x1 = std::min(cw, bx1 + margin + 1), y1 = std::min(ch, by1 + margin + 1);
    const int w = x1 - x0, h = y1 - y0;
    std::vector<std::uint32_t> a(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            a[static_cast<std::size_t>(y * w + x)] =
                c.pixels[static_cast<std::size_t>((y0 + y) * cw + x0 + x) * 4 + 3];
        }
    }
    std::vector<std::uint32_t> tmp(a.size());
    if (close) {
        // 3 x 3 maximum as two 1-D maxima, then all-or-nothing.
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const auto i = static_cast<std::size_t>(y * w + x);
                tmp[i] = std::max({a[i], x > 0 ? a[i - 1] : 0U, x + 1 < w ? a[i + 1] : 0U});
            }
        }
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const auto i = static_cast<std::size_t>(y * w + x);
                const std::uint32_t m =
                    std::max({tmp[i], y > 0 ? tmp[i - static_cast<std::size_t>(w)] : 0U,
                              y + 1 < h ? tmp[i + static_cast<std::size_t>(w)] : 0U});
                a[i] = m != 0 ? 255U : 0U;
            }
        }
    }
    // One box filter of radius r along a line of `count` samples starting at
    // `first` with stride `step`, from `src` into `dst`.
    auto line = [r](const std::vector<std::uint32_t>& src, std::vector<std::uint32_t>& dst,
                    std::size_t first, std::size_t step, int count) {
        auto at = [&](int k) {
            return src[first + static_cast<std::size_t>(std::clamp(k, 0, count - 1)) * step];
        };
        std::uint32_t sum = 0;
        for (int k = -r; k <= r; ++k) {
            sum += at(k);
        }
        for (int x = 0; x < count; ++x) {
            dst[first + static_cast<std::size_t>(x) * step] = sum;
            sum += at(x + r + 1);
            sum -= at(x - r);
        }
    };
    for (int pass = 0; pass < 2; ++pass) {
        for (int y = 0; y < h; ++y) {
            line(a, tmp, static_cast<std::size_t>(y) * static_cast<std::size_t>(w), 1, w);
        }
        for (int x = 0; x < w; ++x) {
            line(tmp, a, static_cast<std::size_t>(x), static_cast<std::size_t>(w), h);
        }
    }
    const float n = static_cast<float>(2 * r + 1);
    const float norm = 1.0F / (255.0F * n * n * n * n);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            out[static_cast<std::size_t>((y0 + y) * cw + x0 + x)] =
                static_cast<float>(a[static_cast<std::size_t>(y * w + x)]) * norm;
        }
    }
    return out;
}

} // namespace detail

namespace {

/// Two-pass chamfer distance (1, √2) in place: 0 at the seeds, else large.
void chamfer(std::vector<float>& d, std::size_t w, std::size_t h) {
    constexpr float kDiag = 1.41421356F;
    auto relax = [&](std::size_t i, std::size_t j, float step) {
        d[i] = std::min(d[i], d[j] + step);
    };
    for (std::size_t y = 0; y < h; ++y) {
        for (std::size_t x = 0; x < w; ++x) {
            const std::size_t i = y * w + x;
            if (x > 0) {
                relax(i, i - 1, 1.0F);
            }
            if (y > 0) {
                relax(i, i - w, 1.0F);
                if (x > 0) {
                    relax(i, i - w - 1, kDiag);
                }
                if (x + 1 < w) {
                    relax(i, i - w + 1, kDiag);
                }
            }
        }
    }
    for (std::size_t y = h; y-- > 0;) {
        for (std::size_t x = w; x-- > 0;) {
            const std::size_t i = y * w + x;
            if (x + 1 < w) {
                relax(i, i + 1, 1.0F);
            }
            if (y + 1 < h) {
                relax(i, i + w, 1.0F);
                if (x + 1 < w) {
                    relax(i, i + w + 1, kDiag);
                }
                if (x > 0) {
                    relax(i, i + w - 1, kDiag);
                }
            }
        }
    }
}

} // namespace

sea::WaterField Scene::water_field_from(Rect rect, const sea::SceneProbe& probe,
                                        std::size_t group) const {
    std::optional<profile::Scope> stage(std::in_place, profile::Stage::sea_field);
    sea::WaterField f =
        sea::water_field(rect, probe, [this](std::size_t i) { return island_water(i); });
    stage.emplace(profile::Stage::river_sprites);
    // Enhanced river water takes the shapes of the waterfall and mouth
    // sprites (their alpha, softened): the river runs through the falls into
    // the sea as one surface instead of ending at hard-edged sprite patches
    // (tester feedback 2026-10-18). Falls get rapids, mouths stay calm.
    // Original water ignores river pixels (flag bit 1) and draws the sprites.
    // A chunk without opaque river sprite pixels skips the masks. A clear
    // sample is what a full-field mask stored outside the sprites, and
    // af = am = ab = 0 gives a = 0 and bed = -kBedEdge * kBedDepth = -2
    // <= -0.5, so apply_fall_masks would change nothing there either.
    static_assert((0.0F - kBedEdge) * kBedDepth <= -0.5F,
                  "blank masks must leave apply_fall_masks without effect");
    // Opaque sprite pixels only. A clear pixel composites as a no-op (`over`
    // returns when alpha is 0), so cropping to the opaque box keeps the
    // composite. The mask is that box grown by the blur reach and clipped to
    // the field: outside it the blur is 0 (iso.md, "Bounded blur").
    struct Piece {
        Canvas tight;
        std::pair<int, int> off;
    };
    std::vector<Piece> fall_pieces, mouth_pieces, bed_pieces;
    auto keep_opaque = [](std::vector<Piece>& out, Canvas local, std::pair<int, int> off) {
        if (local.width == 0 || local.height == 0 || local.pixels.empty()) {
            return;
        }
        const int lw = static_cast<int>(local.width), lh = static_cast<int>(local.height);
        int x0 = lw, y0 = lh, x1 = -1, y1 = -1;
        for (int y = 0; y < lh; ++y) {
            const std::uint8_t* row =
                local.pixels.data() + static_cast<std::size_t>(y) * local.width * 4;
            for (int x = 0; x < lw; ++x) {
                if (row[static_cast<std::size_t>(x) * 4 + 3] == 0) {
                    continue;
                }
                x0 = std::min(x0, x);
                x1 = std::max(x1, x);
                y0 = std::min(y0, y);
                y1 = std::max(y1, y);
            }
        }
        if (x1 < 0) {
            return;
        }
        Canvas tight;
        tight.width = static_cast<std::size_t>(x1 - x0 + 1);
        tight.height = static_cast<std::size_t>(y1 - y0 + 1);
        tight.origin = {local.origin.first + x0, local.origin.second + y0};
        tight.pixels.resize(tight.width * tight.height * 4);
        for (int y = 0; y < y1 - y0 + 1; ++y) {
            const std::size_t src =
                (static_cast<std::size_t>(y0 + y) * local.width + static_cast<std::size_t>(x0)) * 4;
            const std::size_t dst = static_cast<std::size_t>(y) * tight.width * 4;
            std::memcpy(tight.pixels.data() + dst, local.pixels.data() + src, tight.width * 4);
        }
        out.push_back(Piece{std::move(tight), off});
    };
    auto mask_from = [&](const std::vector<Piece>& pieces, int margin) {
        if (pieces.empty()) {
            return Canvas{};
        }
        Rect box{pieces[0].tight.origin.first + pieces[0].off.first,
                 pieces[0].tight.origin.second + pieces[0].off.second,
                 static_cast<int>(pieces[0].tight.width), static_cast<int>(pieces[0].tight.height)};
        for (std::size_t i = 1; i < pieces.size(); ++i) {
            const Rect scene{pieces[i].tight.origin.first + pieces[i].off.first,
                             pieces[i].tight.origin.second + pieces[i].off.second,
                             static_cast<int>(pieces[i].tight.width),
                             static_cast<int>(pieces[i].tight.height)};
            box = box.unite(scene);
        }
        // Closed bed mask reaches 2r+1; falls and mouths reach 2r. The extra
        // pixel on those two is transparent, so their blur window still has a
        // zero border (iso.md).
        const Rect grown{box.x - margin, box.y - margin, box.w + 2 * margin, box.h + 2 * margin};
        const auto clipped = grown.intersect(rect);
        if (!clipped) {
            return Canvas{};
        }
        Canvas dst = blank(*clipped);
        for (const auto& piece : pieces) {
            composite(dst, piece.tight, piece.off);
        }
        return dst;
    };
    bool any = false;
    for (const auto& p : layouts[group]) {
        const auto r = p.bounds.intersect(rect);
        if (!r) {
            continue;
        }
        const auto& o = objects_[p.index];
        if (o.lists->falls_below.empty() && o.lists->falls_above.empty() &&
            o.lists->river_sprites.empty()) {
            continue;
        }
        any = true;
        const auto off = p.offset;
        // At or above the sea surface: the original's depth test (as the
        // water objects in render_with_terrain).
        auto keep = [&](int x, int y, std::uint8_t h) {
            const std::optional<float> z = terrain_at(probe, rect, x + off.first, y + off.second);
            return !z || *z <= static_cast<float>(h) + kRiverTolerance;
        };
        auto all = [](int, int, std::uint8_t) { return true; };
        // The river pieces' own sprites (depth-tested as the original draws them)
        // give the extent of the painted bed: the river water never ends short
        // of it (apply_fall_masks, `beds`).
        if (!o.lists->river_sprites.empty()) {
            Canvas local = blank(Rect{r->x - off.first, r->y - off.second, r->w, r->h});
            draw_prepared_tested(local, o.lists->river_sprites, anlagen, group, lift, 0, sprites, 0,
                                 keep);
            keep_opaque(bed_pieces, std::move(local), off);
        }
        for (const bool fall : {true, false}) {
            std::vector<Prepared> below, above;
            for (const auto& q : o.lists->falls_below) {
                if ((q.first.anlage == kRiverFallAnlagen[0]) == fall) {
                    below.push_back(q);
                }
            }
            for (const auto& q : o.lists->falls_above) {
                if ((q.first.anlage == kRiverFallAnlagen[0]) == fall) {
                    above.push_back(q);
                }
            }
            if (below.empty() && above.empty()) {
                continue;
            }
            Canvas local = blank(Rect{r->x - off.first, r->y - off.second, r->w, r->h});
            draw_prepared_tested(local, below, anlagen, group, lift, 0, sprites, 0, all);
            draw_prepared_tested(local, above, anlagen, group, lift, 0, sprites, 0, keep);
            keep_opaque(fall ? fall_pieces : mouth_pieces, std::move(local), off);
        }
    }
    if (any && !(fall_pieces.empty() && mouth_pieces.empty() && bed_pieces.empty())) {
        stage.emplace(profile::Stage::fall_masks);
        const int radius = std::max(1, static_cast<int>(kTile[group].h) / 10);
        const int margin = 2 * radius + 1;
        const Canvas falls = mask_from(fall_pieces, margin);
        const Canvas mouths = mask_from(mouth_pieces, margin);
        const Canvas beds = mask_from(bed_pieces, margin);
        apply_fall_masks(f, falls, mouths, beds, group);
    }
    stage.emplace(profile::Stage::river_blend);
    blend_rivers_into_sea(f, group);
    return f;
}

void Scene::apply_fall_masks(sea::WaterField& f, const Canvas& falls, const Canvas& mouths,
                             const Canvas& beds, std::size_t group) const {
    // Soft, rounded edges: about 4 px at zoom group 0.
    const int radius = std::max(1, static_cast<int>(kTile[group].h) / 10);
    const std::vector<float> af = falls.pixels.empty()
                                      ? std::vector<float>{}
                                      : detail::blurred_alpha(falls, radius, false),
                             am = mouths.pixels.empty()
                                      ? std::vector<float>{}
                                      : detail::blurred_alpha(mouths, radius, false),
                             ab = beds.pixels.empty() ? std::vector<float>{}
                                                      : detail::blurred_alpha(beds, radius, true);
    // Canvas pixel (x, y) is scene (origin + (x, y)). Outside the window the
    // full-field mask was 0, which is what a miss returns.
    auto sample = [](const std::vector<float>& plane, const Canvas& mask, int sx, int sy) {
        if (plane.empty() || mask.width == 0 || mask.height == 0) {
            return 0.0F;
        }
        const int x = sx - mask.origin.first, y = sy - mask.origin.second;
        if (x < 0 || y < 0 || static_cast<std::size_t>(x) >= mask.width ||
            static_cast<std::size_t>(y) >= mask.height) {
            return 0.0F;
        }
        return plane[static_cast<std::size_t>(y) * mask.width + static_cast<std::size_t>(x)];
    };
    auto byte = [](float v) { return sat_cast<std::uint8_t>(clampf(v, 0.0F, 255.0F)); };
    const int fw = f.rect.w;
    if (fw <= 0) {
        return;
    }
    for (std::size_t i = 0; i < f.flags.size(); ++i) {
        const int sx = f.rect.x + static_cast<int>(i % static_cast<std::size_t>(fw));
        const int sy = f.rect.y + static_cast<int>(i / static_cast<std::size_t>(fw));
        const float a_f = sample(af, falls, sx, sy);
        const float a_m = sample(am, mouths, sx, sy);
        const float a_b = sample(ab, beds, sx, sy);
        // River pieces: the closed sprite mask, blurred, is 1 inside the bed
        // and 0.5 on its edge; the depth is 0 there (kBedDepth per unit of
        // alpha above it), so even a neck of a few pixels is full water.
        const float bed = (a_b - kBedEdge) * kBedDepth;
        if (a_f <= 0.01F && a_m <= 0.01F && bed <= -0.5F) {
            continue;
        }
        const float sd = (static_cast<float>(f.depth[i]) - sea::kDepthBias) / sea::kDepthScale;
        const bool sea_px = (f.flags[i] & 1U) != 0;
        const bool river_px = (f.flags[i] & 2U) != 0;
        // The two submerged mouth sprites fan out onto both banks. Confine
        // their contribution to the receiving shelf. The raised channel and
        // the falling sheet have their own surface above the sea plane.
        const float pool = sea_px ? 1.0F : river_px ? 0.0F : smoothstep(-kFallDepth, 0.0F, sd);
        const float a = fmaxf(a_f, a_m * pool);
        if (a <= 0.01F && bed <= -0.5F) {
            continue;
        }
        // Depth from the mask: shallow at its edge (the soft waterline).
        float rd = a > 0.01F ? a * kFallDepth - 0.5F : bed;
        rd = fmaxf(rd, bed);
        // At the first positive depth sample the smooth sea can still be
        // shallower than the falling water. Carry the overlapping film out
        // to the submerged shelf. Keep the original sea bit and openness,
        // and leave water deeper than the film to the wave simulation.
        if (!river_px && f.cover[i] != 0 && sd > 0.0F) {
            rd = fminf(rd, kSeamDepth);
            if (sd >= rd) {
                continue;
            }
            f.depth[i] = byte(sea::kDepthBias + rd * sea::kDepthScale);
            f.flags[i] = static_cast<std::uint8_t>((f.flags[i] & 1U) | 2U);
            f.shore[i] = 0;
            continue;
        }
        std::uint32_t q = 0;
        if (river_px) {
            rd = fmaxf(rd, sd);
            q = std::uint32_t{f.flags[i]} >> 2U;
        }
        // Rapids on the falls (slope_of: 1/2 units per step).
        q = std::max(q, sat_cast<std::uint32_t>(roundf(a_f * kFallRapids * 2.0F)));
        if (!sea_px) {
            f.cover[i] = 1 + sea::kRiverOpenness;
            f.shore[i] = 255;
        }
        f.depth[i] = byte(sea::kDepthBias + rd * sea::kDepthScale);
        f.flags[i] = static_cast<std::uint8_t>((sea_px ? 1U : 0U) | 2U | std::min(q, 63U) << 2U);
    }
}

void Scene::blend_rivers_into_sea(sea::WaterField& f, std::size_t group) const {
    detail::blend_rivers_into_sea(f, group);
}

void detail::blend_rivers_into_sea(sea::WaterField& f, std::size_t group, WindowOptions options) {
    // The sea look extends up the channel. A shallower continuation of the
    // river bed crosses the coastal shelf only where wet river and sea are
    // close together. Distances are local to the render window.
    const auto fw = static_cast<std::size_t>(f.rect.w), fh = static_cast<std::size_t>(f.rect.h);
    const float scale = static_cast<float>(kTile[group].h) / 42.0F;
    const float reach = kRiverBlend * scale;
    const float seam = kRiverSeam * scale;
    constexpr float kFar = 1e9F;
    std::size_t bx0 = fw, by0 = fh, bx1 = 0, by1 = 0;
    bool rivers = false;
    for (std::size_t y = 0; y < fh; ++y) {
        for (std::size_t x = 0; x < fw; ++x) {
            if ((f.flags[y * fw + x] & 2U) != 0) {
                rivers = true;
                bx0 = std::min(bx0, x);
                bx1 = std::max(bx1, x);
                by0 = std::min(by0, y);
                by1 = std::max(by1, y);
            }
        }
    }
    if (!rivers) {
        return;
    }
    // The distances used to cross the shelf sum to less than seam, so all
    // inputs lie within seam of a river seed. The upstream blend reaches farther.
    const auto reachpx = static_cast<std::size_t>(std::ceil(std::max(reach, seam)) - 1.0F);
    const std::size_t margin =
        !options.bounded ? fw + fh
                         : reachpx - std::min(reachpx, static_cast<std::size_t>(options.shrink));
    const std::size_t x0 = bx0 > margin ? bx0 - margin : 0, y0 = by0 > margin ? by0 - margin : 0;
    const std::size_t x1 = std::min(fw, bx1 + margin + 1), y1 = std::min(fh, by1 + margin + 1);
    const std::size_t w = x1 - x0, h = y1 - y0;
    auto at = [&](std::size_t i) { return (y0 + i / w) * fw + x0 + i % w; }; // window -> field
    std::vector<float> dist(w * h, kFar);
    std::vector<std::uint8_t> near_cover(w * h, 0);
    bool sea = false;
    for (std::size_t i = 0; i < w * h; ++i) {
        const std::size_t k = at(i);
        const float sd = (static_cast<float>(f.depth[k]) - sea::kDepthBias) / sea::kDepthScale;
        if (((f.flags[k] & 2U) == 0 || f.shore[k] == 0) && f.cover[k] != 0 && sd > 0.0F) {
            dist[i] = 0.0F;
            near_cover[i] = f.cover[k];
            sea = true;
        }
    }
    if (!sea) {
        return;
    }
    auto relax = [&](std::size_t i, std::size_t j, float step) {
        if (dist[j] + step < dist[i]) {
            dist[i] = dist[j] + step;
            near_cover[i] = near_cover[j];
        }
    };
    constexpr float kDiag = 1.41421356F;
    for (std::size_t y = 0; y < h; ++y) {
        for (std::size_t x = 0; x < w; ++x) {
            const std::size_t i = y * w + x;
            if (x > 0) {
                relax(i, i - 1, 1.0F);
            }
            if (y > 0) {
                relax(i, i - w, 1.0F);
                if (x > 0) {
                    relax(i, i - w - 1, kDiag);
                }
                if (x + 1 < w) {
                    relax(i, i - w + 1, kDiag);
                }
            }
        }
    }
    for (std::size_t y = h; y-- > 0;) {
        for (std::size_t x = w; x-- > 0;) {
            const std::size_t i = y * w + x;
            if (x + 1 < w) {
                relax(i, i + 1, 1.0F);
            }
            if (y + 1 < h) {
                relax(i, i + w, 1.0F);
                if (x + 1 < w) {
                    relax(i, i + w + 1, kDiag);
                }
                if (x > 0) {
                    relax(i, i + w - 1, kDiag);
                }
            }
        }
    }
    // Original sea pixels can carry both flags where a falling sheet overlaps
    // the shelf. They belong to the receiving pool, not to the upstream bed.
    // Otherwise a single pixel can jump from 16 HEIGHT of river to dry sand
    // before any distance to the smooth sea starts counting.
    std::vector<float> to_river(w * h, kFar);
    std::vector<float> to_sea(w * h, kFar);
    for (std::size_t i = 0; i < w * h; ++i) {
        const std::size_t k = at(i);
        const float depth = (static_cast<float>(f.depth[k]) - sea::kDepthBias) / sea::kDepthScale;
        if ((f.flags[k] & 3U) == 2U && dist[i] > 0.0F && depth >= 0.5F) {
            to_river[i] = 0.0F;
        }
        if ((f.flags[k] & 1U) != 0 ||
            (dist[i] == 0.0F && (depth >= kSeamDepth || (f.flags[k] & 2U) != 0))) {
            to_sea[i] = 0.0F;
        }
    }
    chamfer(to_river, w, h);
    chamfer(to_sea, w, h);
    auto fade = [](float t) {
        const float u = clampf(t, 0.0F, 1.0F);
        return u * u * (3.0F - 2.0F * u);
    };
    // At a projected lip a few samples can have the dry edge of the
    // falling sheet between two wet surfaces. Only join an edge bracketed
    // by the two surfaces, never the outer flank of the bank.
    auto between = [&](std::size_t i) {
        auto opposed = [&](std::size_t a, std::size_t b) {
            return (to_river[a] < to_river[i] && to_sea[b] < to_sea[i]) ||
                   (to_river[b] < to_river[i] && to_sea[a] < to_sea[i]);
        };
        return (i % w > 0 && i % w + 1 < w && opposed(i - 1, i + 1)) ||
               (i >= w && i + w < w * h && opposed(i - w, i + w));
    };
    constexpr float kChannelDepth = 6.0F;
    for (std::size_t i = 0; i < w * h; ++i) {
        const std::size_t k = at(i);
        const bool river = (f.flags[k] & 2U) != 0;
        const bool original_water = (f.flags[k] & 1U) != 0;
        const float depth = (static_cast<float>(f.depth[k]) - sea::kDepthBias) / sea::kDepthScale;
        const float span = to_river[i] + to_sea[i];
        if (f.cover[k] != 0 && span < seam &&
            (original_water || depth >= 0.5F || (depth >= -0.5F && between(i)))) {
            const float across = fade((seam - span) / (seam * 0.60F));
            const float downstream = 1.0F - fade(to_river[i] / seam);
            const float channel = kChannelDepth * downstream;
            // Blend deep river cuts down to the pool, then let the underlying
            // coastal shelf reappear gradually as the outflow broadens.
            const float target = river && !original_water ? channel : fmaxf(channel, depth);
            const float next = depth + (target - depth) * across;
            f.depth[k] = sat_cast<std::uint8_t>(roundf(sea::kDepthBias + next * sea::kDepthScale));
        }
        if (!river || dist[i] >= reach) {
            continue;
        }
        const float kk = fade(std::min(dist[i], to_sea[i]) / reach);
        f.shore[k] = sat_cast<std::uint8_t>(roundf(kk * 254.0F));
        if (!original_water) {
            const float open = static_cast<float>(near_cover[i]);
            f.cover[k] = sat_cast<std::uint8_t>(roundf(open + (f.cover[k] - open) * kk));
        }
    }
}

std::size_t Scene::river_piece_count(std::size_t index) const {
    const auto& o = objects_[index];
    return o.lists->rivers.size() + o.lists->falls_below.size() + o.lists->falls_above.size();
}

Canvas Scene::river_sprites(Rect rect, const sea::SceneProbe& probe, std::size_t group) const {
    Canvas out = blank(rect);
    auto is_river = [](const Prepared& p) {
        const auto id = p.first.anlage;
        return std::find(kRiverAnlagen.begin(), kRiverAnlagen.end(), id) != kRiverAnlagen.end() ||
               std::find(kRiverFallAnlagen.begin(), kRiverFallAnlagen.end(), id) !=
                   kRiverFallAnlagen.end();
    };
    for (const auto& p : layouts[group]) {
        const auto r = p.bounds.intersect(rect);
        if (!r) {
            continue;
        }
        const auto& o = objects_[p.index];
        std::vector<Prepared> below, above;
        std::copy_if(o.lists->below.begin(), o.lists->below.end(), std::back_inserter(below),
                     is_river);
        std::copy_if(o.lists->above.begin(), o.lists->above.end(), std::back_inserter(above),
                     is_river);
        if (below.empty() && above.empty()) {
            continue;
        }
        const auto off = p.offset;
        auto keep = [&](int x, int y, std::uint8_t h) {
            const std::optional<float> z = terrain_at(probe, rect, x + off.first, y + off.second);
            return !z || *z <= static_cast<float>(h) + kRiverTolerance;
        };
        auto all = [](int, int, std::uint8_t) { return true; };
        Canvas local = blank(Rect{r->x - off.first, r->y - off.second, r->w, r->h});
        draw_prepared_tested(local, below, anlagen, group, lift, 0, sprites, 0, all);
        draw_prepared_tested(local, above, anlagen, group, lift, 0, sprites, 0, keep);
        composite(out, local, off);
    }
    return out;
}

float Scene::fluid_depth(float x, float y) const {
    const float waterline = shore_height;
    for (const std::size_t k : depth_index_->at(x, y)) {
        const auto& isl = islands[k];
        const float lx = x - static_cast<float>(isl.x), ly = y - static_cast<float>(isl.y);
        if (lx < 0.0F || ly < 0.0F || lx >= static_cast<float>(isl.width) ||
            ly >= static_cast<float>(isl.height)) {
            continue;
        }
        if (const auto& g = objects_[k].grids) {
            return waterline - sea::smooth_height(g->second, isl.width, isl.height, lx, ly);
        }
    }
    return waterline;
}

std::optional<float> Scene::terrain_at(const sea::SceneProbe& probe, Rect rect, int sx,
                                       int sy) const {
    if (sx < rect.x || sy < rect.y || sx >= rect.x + rect.w || sy >= rect.y + rect.h) {
        return std::nullopt;
    }
    const auto i = static_cast<std::size_t>((sy - rect.y) * rect.w + (sx - rect.x));
    const std::uint32_t island = probe.island[i];
    if (island == sea::kNoIsland) {
        return std::nullopt;
    }
    const auto& g = objects_[island].grids;
    if (!g) {
        return std::nullopt;
    }
    const auto& isl = islands[island];
    return terrain_height(g->second, isl.width, isl.height, probe.pos[i][0], probe.pos[i][1],
                          flip_terrain_diag);
}

std::vector<std::uint16_t> Scene::terrain_plane(const sea::SceneProbe& probe) const {
    return render::terrain_plane(
        probe,
        [this](std::uint32_t island) {
            const auto& g = objects_[island].grids;
            return TerrainGrid{g ? &g->second : nullptr, islands[island].width,
                               islands[island].height};
        },
        flip_terrain_diag);
}

std::vector<std::uint16_t> terrain_plane(const sea::SceneProbe& probe,
                                         const std::function<TerrainGrid(std::uint32_t)>& grid,
                                         bool flip_diag) {
    // terrain_at and the quantisation of Chunk::terrain per pixel, with the
    // island and the tile's corners looked up once per run instead of per
    // pixel; the arithmetic is terrain_height's, so the values are identical.
    std::vector<std::uint16_t> out(probe.island.size(), kNoTerrain);
    std::uint32_t island = sea::kNoIsland;
    const std::vector<std::uint8_t>* heights = nullptr;
    std::size_t w = 0, h = 0;
    std::size_t ctx = 0, cty = 0;
    bool cached = false;
    float a = 0, cc = 0, b = 0, d = 0;
    for (std::size_t i = 0; i < probe.island.size(); ++i) {
        if (probe.island[i] == sea::kNoIsland) {
            continue;
        }
        if (probe.island[i] != island) {
            island = probe.island[i];
            const TerrainGrid g = grid(island);
            heights = g.heights;
            w = g.w;
            h = g.h;
            cached = false;
        }
        if (heights == nullptr) {
            continue;
        }
        const auto [x, y] = probe.pos[i];
        const std::size_t tx = std::min(sat_cast<std::size_t>(fmaxf(x, 0.0F)), w - 1);
        const std::size_t ty = std::min(sat_cast<std::size_t>(fmaxf(y, 0.0F)), h - 1);
        if (!cached || tx != ctx || ty != cty) {
            const auto c = corners(*heights, w, h, tx, ty);
            a = static_cast<float>(c[0]);
            cc = static_cast<float>(c[1]);
            b = static_cast<float>(c[2]);
            d = static_cast<float>(c[3]);
            ctx = tx;
            cty = ty;
            cached = true;
        }
        const float s = clampf(x - static_cast<float>(tx), 0.0F, 1.0F);
        const float t = clampf(y - static_cast<float>(ty), 0.0F, 1.0F);
        const float z =
            flip_diag
                ? (s <= t ? a + s * (d - b) + t * (b - a) : a + s * (cc - a) + t * (d - cc))
                : (s + t <= 1.0F ? a + s * (cc - a) + t * (b - a)
                                 : d + (1.0F - s) * (b - d) + (1.0F - t) * (cc - d));
        out[i] = sat_cast<std::uint16_t>(
            clampf(roundf(z * kTerrainScale), 0.0F, static_cast<float>(kNoTerrain - 1)));
    }
    return out;
}

std::pair<Canvas, sea::SceneProbe> Scene::ground_with_probe(Rect rect, std::size_t group,
                                                            bool store_pixels) const {
    Canvas canvas = canvas_for(rect, store_pixels);
    const std::size_t n = canvas.width * canvas.height;
    sea::SceneProbe probe{std::vector<std::uint32_t>(n, sea::kNoIsland),
                          std::vector<std::array<float, 2>>(n, {0.0F, 0.0F})};
    for (const auto& p : layouts[group]) {
        const auto r = p.bounds.intersect(rect);
        if (!r) {
            continue;
        }
        const auto& island = islands[p.index];
        const auto& g = objects_[p.index].grids;
        if (!g) {
            continue;
        }
        Canvas local = canvas_for(Rect{r->x - p.offset.first, r->y - p.offset.second, r->w, r->h},
                                  store_pixels);
        GroundProbe lp = GroundProbe::for_canvas(local);
        draw_ground_grids(local, island.width, island.height, g->first, g->second, textures, group,
                          lift, &lp, flip_terrain_diag);
        if (store_pixels) {
            composite(canvas, local, p.offset);
        }
        const auto idx = static_cast<std::uint32_t>(p.index);
        for (std::size_t k = 0; k < lp.pos.size(); ++k) {
            if (std::isnan(lp.pos[k][0])) {
                continue;
            }
            const int sx = r->x + static_cast<int>(k % local.width);
            const int sy = r->y + static_cast<int>(k / local.width);
            const auto i = static_cast<std::size_t>((sy - rect.y) * rect.w + (sx - rect.x));
            probe.island[i] = idx;
            probe.pos[i] = lp.pos[k];
        }
    }
    return {std::move(canvas), std::move(probe)};
}

std::optional<depth::Target> Scene::depth_target(Rect rect, std::size_t group) const {
    if (!depth_test) {
        return std::nullopt;
    }
    auto t = depth::Target::from_terrain(
        rect, depth::params(group, lift),
        terrain_plane(ground_with_probe(rect, group, false).second));
    t.lift_q8 = drape_roads ? depth::lift_q8(group, lift) : 0;
    return t;
}

std::pair<Canvas, SceneStats> Scene::render(Rect rect, std::size_t group, Layers layers) const {
    return render_with_terrain(rect, group, layers, nullptr);
}

std::pair<Canvas, SceneStats>
Scene::render_with_terrain(Rect rect, std::size_t group, Layers layers,
                           const std::function<std::optional<float>(int, int)>* terrain) const {
    assert(group < kGroups);
    if (terrain != nullptr && !*terrain) {
        terrain = nullptr; // an empty callback means "none"
    }
    Canvas canvas = blank(rect);
    if (layers.bases) {
        canvas.base.assign(canvas.width * canvas.height, 255);
        canvas.base_band = static_cast<int>(kTile[group].h) * 6 / 10;
    }
    SceneStats stats;
    const std::uint64_t t = layers.time_ms;
    std::size_t no_ground = 0, drawn = 0;
    std::optional<sea::SceneProbe> probe;
    const std::size_t water_variant = layers.water_style == WaterStyle::Original ? 0 : kSmoothed;
    // The depth buffer of the objects: the terrain seen at each
    // pixel, then the objects' writes.
    std::optional<depth::Target> dtarget;
    if (layers.objects && depth_test) {
        if (!probe) {
            probe = ground_with_probe(rect, group, false).second;
        }
        dtarget =
            depth::Target::from_terrain(rect, depth::params(group, lift), terrain_plane(*probe));
        dtarget->lift_q8 = drape_roads ? depth::lift_q8(group, lift) : 0;
    }
    depth::Target* const dt = dtarget ? &*dtarget : nullptr;
    // The sea field of pass 0, for the sea over submerged object pixels after pass 1.
    std::optional<sea::WaterField> sea_field;
    // Pass 1: ground and water objects under the sea surface.
    // Pass 2: water objects above it and the other objects.
    for (int pass = 0; pass < 2; ++pass) {
        for (const auto& p : layouts[group]) {
            const auto r = p.bounds.intersect(rect);
            if (!r) {
                continue;
            }
            const auto& island = islands[p.index];
            const auto& objects = objects_[p.index];
            const bool first = pass == 0;
            const bool wanted =
                first ? layers.ground || (layers.water_below && !objects.lists->below.empty())
                      : (layers.water_above && !objects.lists->above.empty()) || layers.objects;
            if (!wanted) {
                continue;
            }
            Canvas local = blank(Rect{r->x - p.offset.first, r->y - p.offset.second, r->w, r->h});
            if (!canvas.base.empty()) {
                local.base.assign(local.width * local.height, 255);
                local.base_band = canvas.base_band;
            }
            if (first) {
                ++drawn;
                if (layers.ground) {
                    if (const auto& g = objects.grids) {
                        draw_ground_grids(local, island.width, island.height, g->first, g->second,
                                          textures, group, lift, nullptr, flip_terrain_diag);
                    } else {
                        ++no_ground;
                    }
                }
                if (layers.water_below) {
                    stats.objects.add(draw_prepared_tested(
                        local, objects.lists->below_list(layers.water_style), anlagen, group, lift,
                        t, sprites, water_variant, [](int, int, std::uint8_t) { return true; }));
                }
            } else {
                if (layers.water_above) {
                    // Depth test against the terrain seen at each pixel, as
                    // the original's depth buffer.
                    if (terrain == nullptr && !probe) {
                        probe = ground_with_probe(rect, group, false).second;
                    }
                    const auto off = p.offset;
                    auto keep = [&](int x, int y, std::uint8_t h) {
                        const int sx = x + off.first, sy = y + off.second;
                        const std::optional<float> z = terrain != nullptr
                                                           ? (*terrain)(sx, sy)
                                                           : terrain_at(*probe, rect, sx, sy);
                        return !z || *z <= static_cast<float>(h) + kRiverTolerance;
                    };
                    stats.objects.add(draw_prepared_tested(
                        local, objects.lists->above_list(layers.water_style), anlagen, group, lift,
                        t, sprites, water_variant, keep));
                }
                if (layers.objects) {
                    const auto [s, units_drawn] =
                        draw_island_objects(local, p, objects.lists->other, group, dt);
                    stats.objects.add(s);
                    stats.units += units_drawn;
                }
            }
            composite(canvas, local, p.offset);
        }
        if (pass == 1 && layers.objects && layers.ships) {
            stats.units += draw_units(canvas, group, dt);
        }
        if (pass == 0 && layers.sea) {
            if (const sea::SeaPattern* pattern = sea(group)) {
                const auto field_probe = ground_with_probe(rect, group, false).second;
                const sea::WaterField& field =
                    sea_field.emplace(water_field_from(rect, field_probe, group));
                // Enhanced rivers: the flow lattice of the region, built here
                // (blocking: this is the headless path).
                const bool flowing = layers.water_style == WaterStyle::Enhanced &&
                                     layers.river_flow == RiverFlowMode::Flow && river_active();
                const river::FlowPlane plane =
                    flowing ? flow_plane(rect, group, field_probe, rect, true, nullptr)
                            : river::FlowPlane{};
                const RiverParams params = river_cfg.params();
                CascadeList markers{};
                sea::RiverShading shading{&params, river_cfg.min_valid};
                if (flowing) {
                    shading.cascades = cascades(rect, group, markers);
                }
                const auto rw = static_cast<std::size_t>(rect.w);
                sea::shade_sea_flow(
                    sea::RgbaTarget{canvas.pixels.data()}, canvas.width, rect,
                    [&field](std::size_t i) {
                        return sea::FieldPx{field.cover[i], field.shore[i], field.depth[i],
                                            field.flags[i]};
                    },
                    [&plane, rect, rw](std::size_t i) {
                        return river::flow_at(plane, rect.x + static_cast<int>(i % rw),
                                              rect.y + static_cast<int>(i / rw));
                    },
                    flowing && !plane.empty() ? &shading : nullptr, *pattern, t, layers.water_style,
                    group, lift);
            }
        }
    }
    // The sea once more over the object pixels behind its plane (Original water: the original
    // draws the sea after the cached scene).
    if (dtarget && sea_field && layers.water_style == WaterStyle::Original) {
        const std::vector<std::uint8_t> under = dtarget->submerged(depth::sea_h64(shore_height));
        const sea::SeaPattern* pattern = sea(group);
        if (!under.empty() && pattern != nullptr) {
            const sea::WaterField& field = *sea_field;
            sea::shade_sea(
                sea::RgbaTarget{canvas.pixels.data()}, canvas.width, rect,
                [&field, &under](std::size_t i) {
                    // Cover 1: the sea sprite only, without the open-water fade (a stand-in for the
                    // floor of texture-0 water, depth.md §2.3).
                    return under[i] != 0 && field.cover[i] != 0
                               ? sea::FieldPx{1, field.shore[i], field.depth[i], field.flags[i]}
                               : sea::FieldPx{0, 0, 0, 0};
                },
                *pattern, t, layers.water_style, group, lift);
        }
    }
    stats.islands = drawn;
    stats.no_ground = no_ground;
    return {std::move(canvas), stats};
}

std::optional<float> Scene::ground_height(float x, float y) const {
    for (const std::size_t k : depth_index_->at(x, y)) {
        if (const auto h = island_ground_height(k, x, y)) {
            return h;
        }
    }
    return std::nullopt;
}

std::optional<float> Scene::island_ground_height(std::size_t index, float x, float y) const {
    if (index >= islands.size()) {
        return std::nullopt;
    }
    const auto& i = islands[index];
    const float lx = x - static_cast<float>(i.x), ly = y - static_cast<float>(i.y);
    const bool inside = lx >= 0.0F && lx < static_cast<float>(i.width) && ly >= 0.0F &&
                        ly < static_cast<float>(i.height);
    const auto& g = objects_[index].grids;
    if (inside && g) {
        return terrain_height(g->second, i.width, i.height, lx, ly, flip_terrain_diag);
    }
    return std::nullopt;
}

std::optional<float> Scene::walkable_height(float x, float y) const {
    for (const std::size_t k : depth_index_->at(x, y)) {
        if (const auto h = island_walkable_height(k, x, y)) {
            return h;
        }
    }
    return std::nullopt;
}

std::optional<float> Scene::island_walkable_height(std::size_t index, float x, float y) const {
    const auto raw = island_ground_height(index, x, y);
    if (!raw) {
        return std::nullopt;
    }
    const auto& lists = objects_[index].lists;
    if (!lists || lists->walkable_decks.empty()) {
        return raw;
    }
    const auto& i = islands[index];
    const float lx = x - static_cast<float>(i.x), ly = y - static_cast<float>(i.y);
    const int tx = static_cast<int>(std::floor(lx));
    const int ty = static_cast<int>(std::floor(ly));
    const float fx = std::clamp(lx - static_cast<float>(tx), 0.0F, 1.0F);
    const float fy = std::clamp(ly - static_cast<float>(ty), 0.0F, 1.0F);
    // 1. Authoritative OBJECTPOS/WPLANE surface (quarries, mines, ramps, bridges, walls, school):
    //    replaces bare mountain terrain height so figures stand on carved terraces/ramps instead
    //    of floating on uncarved underlying cliff vertices.
    for (const WalkableDeck& dk : lists->walkable_decks) {
        if (dk.kind != 3U || dk.quad_count == 0u) {
            continue;
        }
        if (lx < static_cast<float>(dk.x) - 1e-4F || ly < static_cast<float>(dk.y) - 1e-4F ||
            lx > static_cast<float>(dk.x + dk.w) + 1e-4F ||
            ly > static_cast<float>(dk.y + dk.h) + 1e-4F) {
            continue;
        }
        const auto quads = std::span<const formats::objectpos::WPlaneQuad>(
            lists->wplane_quads.data() + dk.quad_offset, dk.quad_count);
        if (const auto wy = formats::objectpos::eval_wplane(
                quads, dk.w0, dk.h0, dk.rotation, lx - static_cast<float>(dk.x),
                ly - static_cast<float>(dk.y));
            wy.has_value()) {
            return static_cast<float>(dk.base_height) + *wy * 25.0F;
        }
    }
    // 2. Non-WPLANE walkable decks (piers, bridge abutments, synthetic ramps without WPLANE).
    float best = *raw;
    for (const WalkableDeck& dk : lists->walkable_decks) {
        if (dk.kind == 3U || tx < int{dk.x} || ty < int{dk.y} || tx >= int{dk.x} + int{dk.w} ||
            ty >= int{dk.y} + int{dk.h}) {
            continue;
        }
        float dh = static_cast<float>(dk.base_height);
        if (dk.kind == 1U || dk.kind == 2U) {
            // Anno 1503 ramp rotation convention (apply.cpp): 0=uphill W(-x), 1=S(+y),
            // 2=E(+x), 3=N(-y). The 16-unit climb spans RAMPELOW (0..8) + RAMPEHIGH (8..16).
            float u = 0.0F;
            switch (dk.rotation & 3U) {
            case 0U:
                u = 1.0F - fx;
                break;
            case 1U:
                u = fy;
                break;
            case 2U:
                u = fx;
                break;
            default:
                u = 1.0F - fy;
                break;
            }
            dh += (dk.kind == 2U ? 8.0F : 0.0F) + 8.0F * u;
        }
        if (dh > best) {
            best = dh;
        }
    }
    return best;
}

std::pair<DrawStats, std::size_t> Scene::draw_island_objects(Canvas& local, const Placement& p,
                                                             std::span<const Prepared> list,
                                                             std::size_t group,
                                                             depth::Target* depth) const {
    const auto& island = islands[p.index];
    const float ix = static_cast<float>(island.x), iy = static_cast<float>(island.y);
    const float w = static_cast<float>(island.width), h = static_cast<float>(island.height);
    using Key = std::pair<std::uint32_t, std::uint32_t>;
    std::vector<std::pair<Key, const UnitSprite*>> on;
    for (const auto& u : units) {
        if (!u.z || !(u.x >= ix && u.x < ix + w) || !(u.y >= iy && u.y < iy + h)) {
            continue;
        }
        const auto tx = sat_cast<std::uint32_t>(u.x - ix), ty = sat_cast<std::uint32_t>(u.y - iy);
        on.emplace_back(Key{tx + 1 + ty + 1, tx}, &u);
    }
    std::stable_sort(on.begin(), on.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    auto key = [](const Prepared& o) {
        return Key{std::uint32_t{o.first.x} + o.second.first + o.first.y + o.second.second,
                   o.first.x};
    };
    auto draw_objects_part = [&](std::span<const Prepared> part) {
        return depth != nullptr ? depth::draw_prepared(local, part, anlagen, group, lift, 0,
                                                       sprites, *depth, p.offset)
                                : draw_prepared(local, part, anlagen, group, lift, 0, sprites);
    };
    DrawStats stats;
    std::size_t start = 0, drawn = 0;
    for (const auto& [k, u] : on) {
        const auto it =
            std::partition_point(list.begin() + static_cast<std::ptrdiff_t>(start), list.end(),
                                 [&](const Prepared& o) { return key(o) <= k; });
        const auto end = static_cast<std::size_t>(it - list.begin());
        stats.add(draw_objects_part(list.subspan(start, end - start)));
        start = end;
        if (u->draw(local, group, lift, p.offset, depth)) {
            ++drawn;
        }
    }
    stats.add(draw_objects_part(list.subspan(start)));
    return {stats, drawn};
}

std::optional<ObjectRecord> Scene::object_record(const SpriteDraw& d, std::pair<int, int> offset,
                                                 std::uint32_t track, bool depth_test_on,
                                                 const depth::Params& dparams) const {
    // A frame that cannot be decoded is left out, as draw_prepared does.
    const auto id = frame_table.intern_building(anlagen, sprites, d.key, *d.frame);
    if (!id) {
        return std::nullopt;
    }
    const bool shadow = d.is_shadow();
    const depth::Draw dd = !shadow && depth_test_on
                               ? depth::draw(dparams, d.anchor.second + offset.second, d.height,
                                             d.frame->format(), d.frame->anchor_y)
                               : depth::Draw{};
    const std::uint32_t aid = std::get<0>(d.key);
    const std::uint32_t draped_bit =
        (!shadow && depth_test_on && drape_roads && dd.rule.cls == depth::Class::H &&
         is_draped_road_anlage(aid))
            ? object_flags::kDrapedRoad
            : 0U;
    const std::uint32_t deck_bit =
        (!shadow && depth_test_on && dd.rule.writes &&
         (is_walkable_deck_anlage(aid) || is_low_ground_flora_anlage(anlagen, aid)))
            ? object_flags::kNoFigOcclude
            : 0U;
    const std::uint32_t coast_bit =
        (!shadow && depth_test_on && dd.rule.writes && is_coast_slack_anlage(anlagen, aid))
            ? object_flags::kCoastSlack
            : 0U;
    return ObjectRecord{d.anchor.first + offset.first - d.frame->anchor_x,
                        d.anchor.second + offset.second - d.frame->anchor_y,
                        *id,
                        (shadow ? object_flags::kShadow : track) |
                            std::uint32_t{d.height} << object_flags::kHeightShift |
                            object_flags::depth_bits(dd.rule) | draped_bit | deck_bit | coast_bit,
                        0,
                        0,
                        dd.base};
}

std::vector<ObjectRecord> Scene::highlight_records(std::span<const HighlightedBuilding> targets,
                                                   std::size_t group) const {
    std::vector<ObjectRecord> out;
    if (targets.empty() || group >= kGroups) {
        return out;
    }
    int min_x = targets[0].vx, max_x = targets[0].vx;
    int min_y = targets[0].vy, max_y = targets[0].vy;
    std::vector<HighlightedBuilding> sorted(targets.begin(), targets.end());
    for (const auto& t : sorted) {
        min_x = std::min(min_x, t.vx);
        max_x = std::max(max_x, t.vx);
        min_y = std::min(min_y, t.vy);
        max_y = std::max(max_y, t.vy);
    }
    auto key_less = [](const HighlightedBuilding& a, const HighlightedBuilding& b) {
        if (a.vx != b.vx) return a.vx < b.vx;
        if (a.vy != b.vy) return a.vy < b.vy;
        return a.anlage < b.anlage;
    };
    std::sort(sorted.begin(), sorted.end(), key_less);
    const depth::Params dparams = depth::params(group, lift);
    for (const Placement& p : layouts[group]) {
        if (p.index >= islands.size() || p.index >= objects_.size() || !objects_[p.index].lists) {
            continue;
        }
        const auto& isl = islands[p.index];
        const int ix = static_cast<int>(isl.x);
        const int iy = static_cast<int>(isl.y);
        const int iw = static_cast<int>(isl.width);
        const int ih = static_cast<int>(isl.height);
        if (max_x < ix || min_x >= ix + iw || max_y < iy || min_y >= iy + ih) {
            continue;
        }
        const auto& lists = *objects_[p.index].lists;
        auto scan_list = [&](const std::vector<Prepared>& list) {
            for (const Prepared& pr : list) {
                const int wx = ix + static_cast<int>(pr.first.x);
                const int wy = iy + static_cast<int>(pr.first.y);
                if (wx < min_x || wx > max_x || wy < min_y || wy > max_y) {
                    continue;
                }
                const HighlightedBuilding probe{wx, wy, pr.first.anlage, {}};
                const auto it = std::lower_bound(sorted.begin(), sorted.end(), probe, key_less);
                if (it == sorted.end() || it->vx != wx || it->vy != wy ||
                    it->anlage != pr.first.anlage) {
                    continue;
                }
                const HighlightedBuilding* hit = &*it;
                std::vector<SpriteDraw> draws;
                const std::span<const Prepared> one{&pr, 1};
                place_prepared(
                    one, anlagen, group, lift, 0, [](int, int, int, int) { return true; }, draws,
                    AnimFilter::StillOnly);
                bool has_body = false;
                for (const SpriteDraw& d : draws) {
                    if (!d.is_shadow()) {
                        has_body = true;
                        break;
                    }
                }
                if (!has_body) {
                    draws.clear();
                    place_prepared(
                        one, anlagen, group, lift, 0, [](int, int, int, int) { return true; },
                        draws, AnimFilter::All);
                }
                for (const SpriteDraw& d : draws) {
                    if (d.is_shadow()) {
                        continue;
                    }
                    if (auto rec = object_record(d, p.offset, 0U, depth_test, dparams)) {
                        rec->colour = static_cast<std::uint32_t>(hit->kind);
                        out.push_back(*rec);
                    }
                }
            }
        };
        scan_list(lists.above);
        scan_list(lists.other);
    }
    return out;
}

ChunkDraws Scene::objects_draws(Rect rect, std::size_t group, bool ships, bool bases,
                                std::uint32_t bin_px, const ObjectsExclusion* exclude,
                                bool skip_animated) const {
    assert(group < kGroups);
    // render_with_terrain's setup for Layers::objects: the base band of the
    // chunk canvas and of every island's local canvas.
    ChunkDrawsBuilder out(rect, group, bases, bases ? static_cast<int>(kTile[group].h) * 6 / 10 : 0,
                          bin_px);
    const std::int32_t lq8 = (depth_test && drape_roads) ? depth::lift_q8(group, lift) : 0;
    const int drape_pad = depth::drape_pad_px(lq8);
    out.set_lift_q8(lq8);
    const std::uint32_t track = bases ? object_flags::kTrackBase : 0U;
    const depth::Params dparams = depth::params(group, lift);
    const AnimFilter anim_filter = skip_animated ? AnimFilter::StillOnly : AnimFilter::All;
    // Canvas::overlaps of a canvas covering `c`.
    auto overlaps = [](const Rect& c, int x, int y, int w, int h) {
        return x < c.x + c.w && x + w > c.x && y < c.y + c.h && y + h > c.y;
    };
    // The sprites of `list` (placed as draw_prepared does: time 0, kept when
    // the island's local canvas `local` can see them) as records.
    std::vector<Prepared> filtered;
    auto emit_list = [&](std::span<const Prepared> list, std::size_t base_index, bool filter_island,
                         std::pair<int, int> offset, const Rect& local) {
        std::span<const Prepared> active = list;
        // Avoid resolving sets, phases and shadows for the whole island on both placement
        // passes. Keep the original indices for exclusions, and keep each soldier split.
        if (filter_island || list.size() >= 64) {
            filtered.clear();
            for (std::size_t k = 0; k < list.size(); ++k) {
                if (caches_->may_touch(list[k], local, group, lift, drape_pad) &&
                    (!filter_island || !std::binary_search(exclude->indices.begin(),
                                                           exclude->indices.end(), base_index + k))) {
                    filtered.push_back(list[k]);
                }
            }
            active = filtered;
        }
        std::vector<SpriteDraw> draws;
        place_prepared(
            active, anlagen, group, lift, 0,
            [&](int x, int y, int w, int h) {
                return overlaps(local, x, y - drape_pad, w, h + 2 * drape_pad);
            },
            draws, anim_filter);
        for (const SpriteDraw& d : draws) {
            if (const auto rec = object_record(d, offset, track, depth_test, dparams)) {
                out.add(*rec);
            }
        }
        if (skip_animated && depth_test) {
            // Single-set animated buildings (e.g. smoking Pioneer houses 505/513) draw dynamically
            // in Pass 2; emit their static frame-0 body with kDepthOnly so `obj_depth` occludes
            // villagers walking behind/between those roofs pixel-accurately.
            std::vector<SpriteDraw> body_draws;
            place_prepared(
                active, anlagen, group, lift, 0,
                [&](int x, int y, int w, int h) {
                    return overlaps(local, x, y - drape_pad, w, h + 2 * drape_pad);
                },
                body_draws, AnimFilter::AnimatedBodiesOnly);
            for (const SpriteDraw& d : body_draws) {
                if (auto rec = object_record(d, offset, 0U, depth_test, dparams)) {
                    rec->flags = (rec->flags | object_flags::kDepthOnly) & ~object_flags::kTrackBase;
                    out.add(*rec);
                }
            }
        }
    };
    // UnitSprite::draw: the shadow, then the frame, in scene coordinates;
    // `canvas` is the canvas blit_sprite would draw into.
    auto emit_unit = [&](const UnitSprite& u, const Rect& canvas) {
        if (group >= u.frames.size() || !u.frames[group] || !u.frames[group]->image) {
            return;
        }
        const auto a = u.anchor(group, lift);
        auto add = [&](const UnitFrame& f, bool shadow) {
            const int x = a.first - f.frame.anchor_x, y = a.second - f.frame.anchor_y;
            if (!overlaps(canvas, x, y, f.image->width, f.image->height)) {
                return;
            }
            const auto id =
                frame_table.intern(f.id.known ? FrameKey::unit(f.id, group, shadow)
                                              : FrameKey::unit_image(f.image.get(), group, shadow),
                                   [&] { return std::pair{f.frame, f.image}; });
            if (id) {
                out.add(ObjectRecord{x, y, *id, shadow ? object_flags::kShadow : track, 0, 0, 0});
            }
        };
        if (group < u.shadows.size() && u.shadows[group] && u.shadows[group]->image) {
            add(*u.shadows[group], true);
        }
        add(*u.frames[group], false);
    };
    for (const auto& p : layouts[group]) {
        const auto r = p.bounds.intersect(rect);
        if (!r) {
            continue;
        }
        out.begin_island(*r);
        const Rect local{r->x - p.offset.first, r->y - p.offset.second, r->w, r->h};
        // draw_island_objects: the island's soldiers are merged into its
        // objects by the key of their 1 x 1 footprint.
        const auto& island = islands[p.index];
        const auto& ilists = *objects_[p.index].lists;
        const std::span<const Prepared> list = ilists.other;
        const float ix = static_cast<float>(island.x), iy = static_cast<float>(island.y);
        const float w = static_cast<float>(island.width), h = static_cast<float>(island.height);
        using Key = std::pair<std::uint32_t, std::uint32_t>;
        std::vector<std::pair<Key, const UnitSprite*>> on;
        for (const auto& u : units) {
            if (!u.z || !(u.x >= ix && u.x < ix + w) || !(u.y >= iy && u.y < iy + h)) {
                continue;
            }
            const auto tx = sat_cast<std::uint32_t>(u.x - ix),
                       ty = sat_cast<std::uint32_t>(u.y - iy);
            on.emplace_back(Key{tx + 1 + ty + 1, tx}, &u);
        }
        std::stable_sort(on.begin(), on.end(),
                         [](const auto& a, const auto& b) { return a.first < b.first; });
        auto key = [](const Prepared& o) {
            return Key{std::uint32_t{o.first.x} + o.second.first + o.first.y + o.second.second,
                       o.first.x};
        };
        const bool filter_island =
            exclude != nullptr && exclude->island == p.index && !exclude->indices.empty();
        // Fast CSR 32x32-tile spatial grid path: collects only the ~2-4% of island objects near
        // this chunk, sorted in exact painter order (identical bit-for-bit to linear scan).
        if (list.size() >= 64 && caches_->grid_usable(ilists.other_grid, group, lift)) {
            const auto& grid = ilists.other_grid;
            const auto [gx0, gx1, gy0, gy1] =
                caches_->grid_cell_range(grid, local, group, drape_pad);
            std::vector<std::uint32_t> hits;
            for (int gy = gy0; gy <= gy1; ++gy) {
                const std::size_t row = static_cast<std::size_t>(gy) * grid.grid_w;
                for (int gx = gx0; gx <= gx1; ++gx) {
                    const std::size_t c = row + static_cast<std::size_t>(gx);
                    const std::uint32_t b = grid.offsets[c];
                    const std::uint32_t e = grid.offsets[c + 1u];
                    for (std::uint32_t i = b; i < e; ++i) {
                        const std::uint32_t idx = grid.indices[i];
                        if (caches_->may_touch(list[idx], local, group, lift, drape_pad) &&
                            (!filter_island ||
                             !std::binary_search(exclude->indices.begin(), exclude->indices.end(),
                                                 static_cast<std::size_t>(idx)))) {
                            hits.push_back(idx);
                        }
                    }
                }
            }
            std::sort(hits.begin(), hits.end());
            auto emit_hits = [&](std::span<const std::uint32_t> hslice) {
                if (hslice.empty()) {
                    return;
                }
                filtered.clear();
                filtered.reserve(hslice.size());
                for (const std::uint32_t idx : hslice) {
                    filtered.push_back(list[idx]);
                }
                std::vector<SpriteDraw> draws;
                place_prepared(
                    filtered, anlagen, group, lift, 0,
                    [&](int x, int y, int w_px, int h_px) {
                        return overlaps(local, x, y - drape_pad, w_px, h_px + 2 * drape_pad);
                    },
                    draws, anim_filter);
                for (const SpriteDraw& d : draws) {
                    if (const auto rec = object_record(d, p.offset, track, depth_test, dparams)) {
                        out.add(*rec);
                    }
                }
                if (skip_animated && depth_test) {
                    std::vector<SpriteDraw> body_draws;
                    place_prepared(
                        filtered, anlagen, group, lift, 0,
                        [&](int x, int y, int w_px, int h_px) {
                            return overlaps(local, x, y - drape_pad, w_px, h_px + 2 * drape_pad);
                        },
                        body_draws, AnimFilter::AnimatedBodiesOnly);
                    for (const SpriteDraw& d : body_draws) {
                        if (auto rec = object_record(d, p.offset, 0U, depth_test, dparams)) {
                            rec->flags =
                                (rec->flags | object_flags::kDepthOnly) & ~object_flags::kTrackBase;
                            out.add(*rec);
                        }
                    }
                }
            };
            std::size_t hstart = 0;
            for (const auto& [k, u] : on) {
                const auto it = std::partition_point(
                    hits.begin() + static_cast<std::ptrdiff_t>(hstart), hits.end(),
                    [&](std::uint32_t idx) { return key(list[idx]) <= k; });
                const auto hend = static_cast<std::size_t>(it - hits.begin());
                emit_hits(std::span<const std::uint32_t>(hits).subspan(hstart, hend - hstart));
                hstart = hend;
                emit_unit(*u, *r);
            }
            emit_hits(std::span<const std::uint32_t>(hits).subspan(hstart));
            continue;
        }
        std::size_t start = 0;
        for (const auto& [k, u] : on) {
            const auto it =
                std::partition_point(list.begin() + static_cast<std::ptrdiff_t>(start), list.end(),
                                     [&](const Prepared& o) { return key(o) <= k; });
            const auto end = static_cast<std::size_t>(it - list.begin());
            emit_list(list.subspan(start, end - start), start, filter_island, p.offset, local);
            start = end;
            emit_unit(*u, *r);
        }
        emit_list(list.subspan(start), start, filter_island, p.offset, local);
    }
    if (ships) {
        // draw_units: after all islands, straight onto the chunk canvas.
        out.begin_unclipped();
        std::vector<const UnitSprite*> order;
        for (const auto& u : units) {
            if (!u.z) {
                order.push_back(&u);
            }
        }
        std::stable_sort(order.begin(), order.end(), [](const UnitSprite* a, const UnitSprite* b) {
            return total_less(a->x + a->y, b->x + b->y);
        });
        for (const UnitSprite* u : order) {
            emit_unit(*u, rect);
        }
    }
    ChunkDraws d = out.finish(frame_table);
    d.depth_test = depth_test;
    d.depth = dparams;
    d.sea_h64 = depth::sea_h64(shore_height);
    return d;
}

std::optional<Rect> Scene::unit_rect(const UnitSprite& u, std::size_t group) const {
    if (group >= u.frames.size() || !u.frames[group]) {
        return std::nullopt;
    }
    const auto& f = u.frames[group]->frame;
    const auto a = u.anchor(group, lift);
    return Rect{a.first - f.anchor_x, a.second - f.anchor_y, f.width, f.height};
}

bool Scene::units_touch(Rect rect, std::size_t group, bool ships) const {
    if (group >= kGroups) {
        return false;
    }
    return std::any_of(units.begin(), units.end(), [&](const UnitSprite& u) {
        if (!ships && !u.z) {
            return false;
        }
        const auto r = unit_rect(u, group);
        return r && r->intersect(rect);
    });
}

std::optional<Rect> Scene::bounds(std::size_t group) const {
    if (group >= kGroups) {
        // The source level's rectangle reduced 2x, rounded outwards.
        if (group >= levels_.size()) {
            return std::nullopt;
        }
        const auto b = bounds(levels_[group].source);
        if (!b) {
            return std::nullopt;
        }
        const int x0 = div_euclid(b->x, 2), y0 = div_euclid(b->y, 2);
        const int x1 = -div_euclid(-(b->x + b->w), 2), y1 = -div_euclid(-(b->y + b->h), 2);
        return Rect{x0, y0, x1 - x0, y1 - y0};
    }
    std::optional<Rect> r = scene_bounds(layouts[group]);
    for (const auto& u : units) {
        if (const auto ur = unit_rect(u, group)) {
            r = r ? r->unite(*ur) : *ur;
        }
    }
    return r;
}

std::size_t Scene::draw_units(Canvas& canvas, std::size_t group, depth::Target* depth) const {
    if (group >= kGroups) {
        return 0;
    }
    std::vector<const UnitSprite*> order;
    for (const auto& u : units) {
        if (!u.z) {
            order.push_back(&u);
        }
    }
    std::stable_sort(order.begin(), order.end(), [](const UnitSprite* a, const UnitSprite* b) {
        return total_less(a->x + a->y, b->x + b->y);
    });
    std::size_t n = 0;
    for (const UnitSprite* u : order) {
        if (u->draw(canvas, group, lift, {0, 0}, depth)) {
            ++n;
        }
    }
    return n;
}

void Scene::build_flow(std::size_t index) const {
    FlowSlot& slot = *objects_[index].flow;
    std::call_once(slot.once, [&] {
        const profile::Scope stage(profile::Stage::flow_solve);
        try {
            // Phase A (the raster) and phase B (the solve); the raster is only
            // needed for the solve and freed here.
            if (flow_build_fault) {
                flow_build_fault(index);
            }
            const river::RiverMask mask = river_mask(index, river_cfg);
            slot.flow =
                std::make_shared<const river::RiverFlow>(river::RiverFlow::build(mask, river_cfg));
            slot.state.store(kFlowReady, std::memory_order_release);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "river flow of island %zu failed: %s\n", index, e.what());
            slot.state.store(kFlowFailed, std::memory_order_release);
        }
    });
}

void Scene::start_flow_builders() const {
    // Who solves a dequeued request: a live asker, else a surviving waiter of the slot. Called with
    // FlowBuild::mutex held. A strong owner is returned, never released here (the builder releases
    // it after the lock is gone: the last owner's destructor takes that mutex). A non-shared solver
    // is valid for the solve: a non-shared scene removes its queued requests and waiter entries
    // under the same mutex before it is destroyed, and a dequeued solve is registered in
    // FlowBuild::active. (Lambdas, not free functions: the flow types are private to Scene.)
    const auto choose_solver =
        [](const FlowRequest& req) -> std::pair<const Scene*, std::shared_ptr<const Scene>> {
        if (!req.asker.shared) {
            return {req.asker.raw, nullptr};
        }
        if (std::shared_ptr<const Scene> owner = req.asker.owner.lock()) {
            return {owner.get(), owner};
        }
        for (const FlowWaiter& w : req.slot->waiters) {
            if (!w.shared) {
                return {w.raw, nullptr};
            }
            if (std::shared_ptr<const Scene> owner = w.owner.lock()) {
                return {owner.get(), owner};
            }
        }
        return {nullptr, nullptr};
    };
    const auto unregister_solve = [](FlowBuild& fb, const Scene* solver) {
        const auto it = std::find(fb.active.begin(), fb.active.end(), solver);
        if (it != fb.active.end()) {
            fb.active.erase(it);
        }
    };
    // Threads: RiverConfig::flow_threads, else a quarter of the hardware
    // threads (1-4): a solve is 10-60 ms, so a few threads clear a scene's
    // islands in the first second without taking cores from the chunk
    // builders and the window thread.
    const unsigned hw = std::thread::hardware_concurrency();
    const unsigned n =
        river_cfg.flow_threads != 0 ? river_cfg.flow_threads : std::clamp(hw / 4, 1U, 4U);
    std::shared_ptr<FlowBuild> self = caches_->flow_build;
    for (unsigned i = 0; i < n; ++i) {
        caches_->flow_threads.emplace_back([self, choose_solver, unregister_solve] {
            FlowBuild* fb = self.get();
            lower_thread_priority();
            for (;;) {
                FlowRequest req;
                // A strong owner of the solver is held only for this solve, and released off the
                // lock.
                std::shared_ptr<const Scene> keep;
                const Scene* solver = nullptr;
                {
                    std::unique_lock lock(fb->mutex);
                    fb->wake.wait(lock,
                                  [fb] { return fb->stop || (!fb->paused && !fb->queue.empty()); });
                    if (fb->stop) {
                        return;
                    }
                    req = std::move(fb->queue.front());
                    fb->queue.pop_front();
                    ++fb->inflight;
                    // Dequeue, solver choice and registration form one step under the lock (DW2):
                    // a destructor that takes the lock sees this solve or none of it.
                    std::tie(solver, keep) = choose_solver(req);
                    if (solver != nullptr) {
                        fb->active.push_back(solver);
                    } else {
                        // Nobody can build this flow now: the slot is not Queued any more, so a
                        // later request for it (from a generation created later) starts it.
                        std::uint8_t queued = kFlowQueued;
                        req.slot->state.compare_exchange_strong(queued, kFlowIdle,
                                                                std::memory_order_acq_rel);
                    }
                }
                if (solver != nullptr) {
                    try {
                        solver->build_flow(req.index);
                    } catch (...) {
                        // An allocation failure outside build_flow's own handler: the slot is
                        // final-failed, the builder keeps running, and the picture keeps its last
                        // good state (round dv, R4e).
                        req.slot->state.store(kFlowFailed, std::memory_order_release);
                    }
                }
                {
                    const std::lock_guard lock(fb->mutex);
                    if (solver != nullptr) {
                        unregister_solve(*fb, solver);
                    }
                }
                fb->solved.notify_all();
                // The last strong owner may be this one. It is released here, off the lock and
                // before the in-flight count goes down, so a caller of wait_river_flow_builders
                // sees the destruction too. The window thread never destroys a scene here.
                keep.reset();
                {
                    const std::lock_guard lock(fb->mutex);
                    --fb->inflight;
                    if (fb->queue.empty() && fb->inflight == 0) {
                        fb->idle.notify_all();
                    }
                }
                req = FlowRequest{};
            }
        });
    }
}

void Scene::queue_flow(std::size_t index) const {
    std::call_once(caches_->flow_build_once, [this] { start_flow_builders(); });
    FlowRequest req;
    req.index = index;
    req.slot = objects_[index].flow;
    // weak_from_this() is empty (expired) for a scene that no shared_ptr owns (tests, tools), and
    // non-empty and alive for a generation that is owned: the expiry test tells the two apart.
    req.asker.owner = weak_from_this();
    req.asker.shared = !req.asker.owner.expired();
    req.asker.raw = this;
    FlowBuild& fb = *caches_->flow_build;
    {
        const std::lock_guard lock(fb.mutex);
        const bool known = std::any_of(req.slot->waiters.begin(), req.slot->waiters.end(),
                                       [this](const FlowWaiter& w) { return w.raw == this; });
        if (!known) {
            req.slot->waiters.push_back(req.asker);
        }
        fb.queue.push_back(std::move(req));
    }
    fb.wake.notify_one();
}

bool Scene::river_active() const {
    if (!river_cfg.enabled) {
        return false;
    }
    // The configuration is checked once, at its first use: a refused one
    // leaves the enhanced rivers on the legacy look (a valid stride, a bounded
    // extension grid and periods that divide the hour are what the shading
    // and the lattice rely on).
    std::call_once(caches_->river_cfg_once, [this] {
        const std::string problem = river_cfg.validate(kChunk, kGroups);
        if (!problem.empty()) {
            std::fprintf(stderr, "river configuration refused, rivers keep the legacy look: %s\n",
                         problem.c_str());
            caches_->river_cfg_ok = false;
        }
    });
    return caches_->river_cfg_ok;
}

Scene::RiverFlowResult Scene::river_flow(std::size_t index, bool wait) const {
    if (!river_active() || !has_river(index)) {
        return {};
    }
    FlowSlot& slot = *objects_[index].flow;
    auto ready = [&]() -> std::optional<RiverFlowResult> {
        switch (slot.state.load(std::memory_order_acquire)) {
        case kFlowReady:
            return RiverFlowResult{slot.flow, false};
        case kFlowFailed:
            return RiverFlowResult{};
        default:
            return std::nullopt;
        }
    };
    if (const auto r = ready()) {
        return *r;
    }
    if (wait) {
        build_flow(index);
        return ready().value_or(RiverFlowResult{});
    }
    std::uint8_t expected = kFlowIdle;
    if (slot.state.compare_exchange_strong(expected, kFlowQueued, std::memory_order_acq_rel)) {
        queue_flow(index);
    }
    if (const auto r = ready()) {
        return *r;
    }
    return {nullptr, true};
}

std::span<const cascade::Marker> Scene::cascades(Rect view, std::size_t group,
                                                 CascadeList& storage) const {
    // At the overview zoom the projected drop is only a few pixels.
    if (group >= kGroups - 1) {
        return {};
    }
    std::size_t count = 0;
    for (const auto& placement : layouts[group]) {
        if (!placement.bounds.intersect(view)) {
            continue;
        }
        const auto& lists = *objects_[placement.index].lists;
        for (const auto* falls : {&lists.falls_above, &lists.falls_below}) {
            for (const auto& placed : *falls) {
                if (placed.first.anlage != 2702 || count == storage.size()) {
                    continue;
                }
                const auto m =
                    cascade::project(placed, placement.offset, group, lift,
                                     {lists.falls_above, lists.falls_below, lists.river_sprites});
                const float margin_px = 2.25F * m.half_width;
                if (m.drop_pixels <= 0.0F ||
                    std::max(m.lip_x, m.pool_x) + margin_px < static_cast<float>(view.x) ||
                    std::min(m.lip_x, m.pool_x) - margin_px >= static_cast<float>(view.x + view.w) ||
                    std::max(m.lip_y, m.pool_y) + margin_px < static_cast<float>(view.y) ||
                    std::min(m.lip_y, m.pool_y) - margin_px >= static_cast<float>(view.y + view.h)) {
                    continue;
                }
                storage[count++] = m;
            }
        }
    }
    return {storage.data(), count};
}

void Scene::prefetch_river_flow() const {
    for (std::size_t i = 0; i < islands.size(); ++i) {
        if (river_active() && has_river(i)) {
            static_cast<void>(river_flow(i, false));
        }
    }
}

void Scene::pause_river_flow_builders(bool pause) const {
    // The builders (and their queue) exist from the first request on.
    std::call_once(caches_->flow_build_once, [this] { start_flow_builders(); });
    {
        const std::lock_guard lock(caches_->flow_build->mutex);
        caches_->flow_build->paused = pause;
    }
    caches_->flow_build->wake.notify_all();
}

void Scene::wait_river_flow_builders() const {
    if (!caches_->flow_build) {
        return;
    }
    std::unique_lock lock(caches_->flow_build->mutex);
    caches_->flow_build->idle.wait(
        lock, [fb = caches_->flow_build.get()] { return fb->queue.empty() && fb->inflight == 0; });
}

bool Scene::river_flow_done(std::size_t index) const {
    if (!river_active() || !has_river(index)) {
        return true;
    }
    return objects_[index].flow->state.load(std::memory_order_acquire) >= kFlowReady;
}

river::FlowPlane Scene::flow_plane(Rect area, std::size_t group, const sea::SceneProbe& probe,
                                   Rect probe_rect, bool wait,
                                   std::vector<std::uint32_t>* waiting) const {
    river::FlowPlane plane;
    if (!river_active() || area.w <= 0 || area.h <= 0 || group >= river_cfg.lattice_stride.size() ||
        river_cfg.lattice_stride[group] == 0) {
        return plane;
    }
    const std::uint32_t stride = river_cfg.lattice_stride[group];
    const int s = static_cast<int>(stride);
    const int i0 = div_euclid(area.x, s), i1 = div_euclid(area.x + area.w - 1, s);
    const int j0 = div_euclid(area.y, s), j1 = div_euclid(area.y + area.h - 1, s);
    // A pixel reads the texels floor(p / s) and the next one.
    plane.x0 = i0 * s;
    plane.y0 = j0 * s;
    plane.stride_px = stride;
    plane.nx = static_cast<std::uint32_t>(i1 - i0 + 2);
    plane.ny = static_cast<std::uint32_t>(j1 - j0 + 2);
    plane.tile_w = kTile[group].w;
    plane.tile_h = kTile[group].h;
    const std::size_t count = std::size_t{plane.nx} * plane.ny;
    plane.uv.assign(count * 2, 0);
    plane.aux.assign(count * 4, 0);
    plane.shear.assign(count, 0);

    // The pixels of all texels: [x0, x0 + (nx - 1) s] x [y0, y0 + (ny - 1) s].
    const Rect need{plane.x0, plane.y0, static_cast<int>(plane.nx - 1) * s + 1,
                    static_cast<int>(plane.ny - 1) * s + 1};
    // What the given probe does not cover: thin strips (the apron), probed on
    // their own. Disjoint: top and bottom across the whole width, left and
    // right beside the probe.
    struct Part {
        Rect rect;
        sea::SceneProbe probe;
    };
    std::vector<Part> extra;
    auto add_strip = [&](Rect r) {
        if (const auto c = r.intersect(need)) {
            const profile::Scope stage(profile::Stage::apron);
            extra.push_back({*c, ground_with_probe(*c, group, false).second});
        }
    };
    const int need_r = need.x + need.w, need_b = need.y + need.h;
    const int probe_r = probe_rect.x + probe_rect.w, probe_b = probe_rect.y + probe_rect.h;
    if (probe_rect.y > need.y) {
        add_strip({need.x, need.y, need.w, probe_rect.y - need.y});
    }
    if (probe_b < need_b) {
        add_strip({need.x, probe_b, need.w, need_b - probe_b});
    }
    const int mid_y0 = std::max(need.y, probe_rect.y), mid_y1 = std::min(need_b, probe_b);
    if (mid_y1 > mid_y0) {
        if (probe_rect.x > need.x) {
            add_strip({need.x, mid_y0, probe_rect.x - need.x, mid_y1 - mid_y0});
        }
        if (probe_r < need_r) {
            add_strip({probe_r, mid_y0, need_r - probe_r, mid_y1 - mid_y0});
        }
    }

    std::vector<std::shared_ptr<const river::RiverFlow>> flows(islands.size());
    std::vector<std::uint8_t> asked(islands.size(), 0);
    bool any = false;
    for (std::uint32_t j = 0; j < plane.ny; ++j) {
        for (std::uint32_t i = 0; i < plane.nx; ++i) {
            const int x = plane.x0 + static_cast<int>(i) * s,
                      y = plane.y0 + static_cast<int>(j) * s;
            std::uint32_t island = sea::kNoIsland;
            std::array<float, 2> pos{0.0F, 0.0F};
            auto from = [&](const sea::SceneProbe& p, Rect r) {
                const auto k = static_cast<std::size_t>(y - r.y) * static_cast<std::size_t>(r.w) +
                               static_cast<std::size_t>(x - r.x);
                island = p.island[k];
                pos = p.pos[k];
            };
            if (x >= probe_rect.x && x < probe_r && y >= probe_rect.y && y < probe_b) {
                from(probe, probe_rect);
            } else {
                for (const Part& part : extra) {
                    if (x >= part.rect.x && x < part.rect.x + part.rect.w && y >= part.rect.y &&
                        y < part.rect.y + part.rect.h) {
                        from(part.probe, part.rect);
                        break;
                    }
                }
            }
            if (island == sea::kNoIsland || island >= islands.size() || !has_river(island)) {
                continue;
            }
            if (asked[island] == 0) {
                asked[island] = 1;
                const RiverFlowResult r = river_flow(island, wait);
                flows[island] = r.flow;
                if (r.pending && waiting != nullptr) {
                    waiting->push_back(island);
                }
            }
            const auto& flow = flows[island];
            if (!flow) {
                continue;
            }
            const river::RiverFlow::Sample f = flow->sample_extended(pos[0], pos[1]);
            if (f.valid <= 0.0F) {
                // The object pass needs the waterline even inside a solid
                // footprint. Give the lattice that level at rest, never the
                // current of a different face of the obstacle.
                if (const auto level = flow->solid_level(pos[0], pos[1])) {
                    river::set_texel(plane, i, j, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, *level,
                                     river_cfg.velocity_max);
                    any = true;
                }
                continue;
            }
            // The shear |grad u|: the flow's forward differences along the tile
            // axes (a pure function of the probe position, so neighbouring
            // chunks agree and the value is smooth over texel borders).
            const float dp = river_cfg.shear_probe_tiles;
            const river::RiverFlow::Sample fx = flow->sample_extended(pos[0] + dp, pos[1]);
            const river::RiverFlow::Sample fy = flow->sample_extended(pos[0], pos[1] + dp);
            float shear2 = 0.0F;
            for (const river::RiverFlow::Sample* g : {&fx, &fy}) {
                if (g->valid > 0.0F) {
                    const float du = (g->u[0] - f.u[0]) / dp, dv = (g->u[1] - f.u[1]) / dp;
                    shear2 += du * du + dv * dv;
                }
            }
            river::set_texel(plane, i, j, f.u[0], f.u[1], f.valid, f.turb, f.wake, f.level,
                             river_cfg.velocity_max, std::sqrt(shear2));
            any = true;
        }
    }
    if (!any) {
        return {};
    }
    return plane;
}

} // namespace anno::render
