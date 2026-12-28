// Scenario composition: every island of a scenario at its world position,
// each rendered with iso.hpp and composited into one screen region.
//
// Rules (spec: "Scene composition"):
// - Island tile (0, 0) is world tile (Island::x, Island::y) (INSEL5 head);
//   an island's local screen coordinates are shifted by tile_top(x, y).
// - An island covers the rectangle of its tile diamonds plus margin(group)
//   above the top vertex for sprites that rise above the top row.
// - Islands are drawn by their far corner x + w + y + h, then x (OQ-026).
// - An island is rendered into a temporary canvas covering only its overlap
//   with the target region, then composited source-over.
// - Ships float on the sea surface (kSeaLevel) and are drawn after all
//   islands, back to front by x + y. Soldiers stand on the ground and are
//   drawn with their island's objects as a 1 × 1 footprint on their tile.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <anno/assets/island.hpp>
#include <anno/assets/unit.hpp>
#include <anno/formats/anlagen.hpp>
#include <anno/formats/figuren.hpp>
#include <anno/formats/insel.hpp>
#include <anno/formats/objectpos.hpp>
#include <anno/render/chunk_draws.hpp>
#include <anno/render/frame_table.hpp>
#include <anno/render/iso.hpp>
#include <anno/render/rect.hpp>
#include <anno/render/river.hpp>
#include <anno/render/sea.hpp>
#include <anno/render/zoom_levels.hpp>

namespace anno::render {

/// Room above an island's top vertex per zoom group: the largest sprite
/// anchor height in Anlagen.dat (P: entry 1330, anchor_y 504 / 252 / 126).
inline constexpr std::array<int, kGroups> kMargin = {504, 252, 126};

/// kMargin plus the largest elevation (255 at kHeightLift).
int margin(std::size_t group);

/// World position and size of an island in tiles (INSEL5 head).
struct IslandBox {
    std::uint16_t x = 0, y = 0, width = 0, height = 0;
    static IslandBox of(const formats::insel::Island& island) {
        return {island.x, island.y, island.width, island.height};
    }
};

/// Where an island lands on the scene screen at one zoom group.
struct Placement {
    /// Index into the island list given to layout().
    std::size_t index = 0;
    /// Scene screen position of the island's local point (0, 0).
    std::pair<int, int> offset{0, 0};
    /// Scene screen rectangle the island can draw into.
    Rect bounds;
    bool operator==(const Placement&) const = default;
};

/// Placements of all islands at `group`, in draw order (back to front).
std::vector<Placement> layout(std::span<const IslandBox> boxes, std::size_t group);
/// Union of all placement bounds; nullopt without islands.
std::optional<Rect> scene_bounds(std::span<const Placement> placements);
/// A transparent canvas covering `rect`.
Canvas blank(Rect rect);

/// One island's height grid as terrain_plane reads it (heights nullptr: the
/// island has no ground).
struct TerrainGrid {
    const std::vector<std::uint8_t>* heights = nullptr;
    std::size_t w = 0, h = 0;
};
/// Chunk::terrain for the pixels of `probe`: terrain_height at each pixel's
/// position on its island (grid(i)), in 1/kTerrainScale HEIGHT units,
/// kNoTerrain where no ground was drawn.
std::vector<std::uint16_t> terrain_plane(const sea::SceneProbe& probe,
                                         const std::function<TerrainGrid(std::uint32_t)>& grid,
                                         bool flip_diag = false);
/// Composites src source-over onto dst; src's point (sx, sy) lands on dst's
/// point (sx + offset.first, sy + offset.second).
void composite(Canvas& dst, const Canvas& src, std::pair<int, int> offset);

/// Outcome of Scene::render.
struct SceneStats {
    std::size_t islands = 0;
    /// Of those, islands whose grids could not be read.
    std::size_t no_ground = 0;
    DrawStats objects;
    std::size_t units = 0;
};

/// Layers Scene::render draws, in this order: ground; water objects below
/// the waterline; the sea surface; water objects above it; other objects.
struct Layers {
    bool ground = false, water_below = false, sea = false, water_above = false, objects = false;
    std::uint64_t time_ms = 0;
    WaterStyle water_style = WaterStyle::Original;
    /// With `objects`: also the ships (units on the sea surface, drawn after
    /// all island objects). The GPU compositor draws them itself instead.
    bool ships = true;
    /// Track Canvas::base (object pixels' height above their lowest row).
    bool bases = false;
    /// Enhanced water: how rivers are shaded (the flow shading is the
    /// default; Legacy keeps the shimmer that slides along fixed axes).
    RiverFlowMode river_flow = RiverFlowMode::Flow;

    static constexpr Layers all() {
        return {true, true, true, true, true, 0, WaterStyle::Original};
    }
    static constexpr Layers none() { return {}; }
};

/// Highlight role for a building sprite drawn after the range veil (Pass 2d / CPU parity).
enum class BuildingHighlightKind : std::uint8_t {
    InRange = 0,       // Un-dimmed full building + warm lift + crisp 1px silhouette rim
    OutOfRangeRim = 1, // Out-of-range building on the rim: dims protruding roof tips cleanly
};

/// A placed building to highlight (or rim-dim) in view-space tile coordinates.
struct HighlightedBuilding {
    std::int32_t vx = 0, vy = 0;
    std::uint16_t anlage = 0;
    BuildingHighlightKind kind = BuildingHighlightKind::InRange;
    bool operator==(const HighlightedBuilding&) const = default;
};

/// A layer of placed-object sprites (Scene::sprites).
enum class SpriteLayer { WaterBelow, WaterAbove, Objects };

/// ANLAGEN ids of river pieces (Fluss*; P: "Water").
/// Original values; to become content configuration (PLAN §0.1).
inline constexpr std::array<std::uint32_t, 4> kRiverAnlagen = {2701, 2705, 2706, 2707};
/// Waterfalls and river mouths (FLUESSE 2702–2704; P:
/// "Water"). Enhanced water folds them into the river surface instead of
/// drawing their sprites ("Rivers into the sea"); original water draws them.
inline constexpr std::array<std::uint32_t, 3> kRiverFallAnlagen = {2702, 2703, 2704};
/// Enhanced water: river depth (HEIGHT units) inside a waterfall or mouth
/// shape, and the surface slope given to waterfalls for their rapids
/// (iso::river_shade). Tuning values (not original).
inline constexpr float kFallDepth = 3.0F;
inline constexpr float kFallRapids = 12.0F;
/// Pixels (zoom group 0) over which river water takes on the sea's look
/// where they meet. Tuning value (not original).
inline constexpr float kRiverBlend = 16.0F;
/// Reach of the outlet's depth taper in group-0 pixels. Original sea and
/// submerged shelf pixels at least kSeamDepth deep seed its receiving end.
inline constexpr float kRiverSeam = 14.0F;
inline constexpr float kSeamDepth = 1.0F;
/// Enhanced river water never ends short of the painted riverbed, i.e. of the
/// river sprites drawn with the original's depth test: the blurred alpha of
/// their closed mask (the sprites are a 50 % checkerboard) is 1 inside and 0.5
/// at the edge of the bed; the water depth floor is (alpha - kBedEdge) *
/// kBedDepth HEIGHT units. Tuning values (not original).
inline constexpr float kBedEdge = 0.5F;
inline constexpr float kBedDepth = 4.0F;
/// Tolerance (HEIGHT units) of the river depth test. Tuning value (OQ-026 b).
inline constexpr float kRiverTolerance = 10.0F;
/// Object records drawn: scenery, built objects, rivers and surf.
inline constexpr std::array<std::string_view, 3> kObjectRecords = {"GELAENDE", "PROD2", "FLUESSE"};

/// Average colour of the most common sea floor texture at the lowest HEIGHT
/// of the islands' textured tiles (ties: lowest id), for open water.
std::optional<Px> sea_floor_colour(std::span<const formats::insel::Island> islands,
                                   const assets::island::GroundTextures& textures);

/// A decoded frame and its image (a null image is skipped when drawing).
struct UnitFrame {
    formats::figuren::Frame frame;
    std::shared_ptr<const Rgba> image;
    /// Which frame this is; frames with the same identity share one entry in
    /// the frame table (and one atlas copy). Unknown: keyed by the image.
    UnitFrameId id;
    /// For live units, on the GPU: counts up whenever the image of an identity changes. It is
    /// then painted over the last one instead of taking new room in the atlas. 0: never changes.
    std::uint32_t revision = 0;
};

/// The render form of a decoded unit frame of figure entry `figure`, with the
/// identity that lets identical units share a frame-table entry.
inline UnitFrame to_unit_frame(const assets::unit::DecodedFrame& f, std::uint16_t figure,
                               bool shadow) {
    std::uint32_t colour = UnitFrameId::kNoColour;
    if (f.colour && !shadow) {
        colour = std::uint32_t{(*f.colour)[0]} << 16U | std::uint32_t{(*f.colour)[1]} << 8U |
                 (*f.colour)[2];
    }
    return {f.frame, f.image, UnitFrameId{true, figure, f.index, colour}};
}

/// Zero-allocation inline container for per-zoom-group UnitFrames (kGroups = 3, capacity 4).
/// Eliminates heap allocations when copying UnitSprite entries every frame.
struct UnitFrameSlots {
    static constexpr std::size_t kCap = kGroups + 1;
    std::array<std::optional<UnitFrame>, kCap> items{};
    std::size_t count = 0;

    UnitFrameSlots() = default;
    UnitFrameSlots(std::initializer_list<std::optional<UnitFrame>> init) {
        for (const auto& v : init) {
            push_back(v);
        }
    }
    [[nodiscard]] std::size_t size() const noexcept { return count; }
    [[nodiscard]] bool empty() const noexcept { return count == 0; }
    void clear() noexcept {
        for (std::size_t i = 0; i < count; ++i) {
            items[i].reset();
        }
        count = 0;
    }
    void resize(std::size_t n) {
        if (n > kCap) {
            n = kCap;
        }
        for (std::size_t i = n; i < count; ++i) {
            items[i].reset();
        }
        for (std::size_t i = count; i < n; ++i) {
            items[i].reset();
        }
        count = n;
    }
    void reserve(std::size_t) noexcept {}
    void push_back(const std::optional<UnitFrame>& v) {
        if (count < kCap) {
            items[count++] = v;
        }
    }
    void push_back(std::optional<UnitFrame>&& v) {
        if (count < kCap) {
            items[count++] = std::move(v);
        }
    }
    template <class... Args> std::optional<UnitFrame>& emplace_back(Args&&... args) {
        if (count < kCap) {
            items[count].emplace(std::forward<Args>(args)...);
            return items[count++];
        }
        return items[kCap - 1];
    }
    std::optional<UnitFrame>& emplace_back() {
        if (count < kCap) {
            items[count].reset();
            return items[count++];
        }
        return items[kCap - 1];
    }
    std::optional<UnitFrame>& operator[](std::size_t i) noexcept { return items[i]; }
    const std::optional<UnitFrame>& operator[](std::size_t i) const noexcept { return items[i]; }
    std::optional<UnitFrame>& at(std::size_t i) { return items.at(i); }
    const std::optional<UnitFrame>& at(std::size_t i) const { return items.at(i); }
    std::optional<UnitFrame>& front() noexcept { return items[0]; }
    const std::optional<UnitFrame>& front() const noexcept { return items[0]; }
    std::optional<UnitFrame>& back() noexcept { return items[count - 1]; }
    const std::optional<UnitFrame>& back() const noexcept { return items[count - 1]; }
    auto begin() noexcept { return items.begin(); }
    auto end() noexcept { return items.begin() + static_cast<std::ptrdiff_t>(count); }
    auto begin() const noexcept { return items.begin(); }
    auto end() const noexcept { return items.begin() + static_cast<std::ptrdiff_t>(count); }
};

/// A unit to draw: world position in tiles, the ground height it stands on
/// (nullopt = on the sea surface), its frame and shadow per zoom group.
struct UnitSprite {
    float x = 0, y = 0;
    std::optional<float> z;
    UnitFrameSlots frames;
    UnitFrameSlots shadows;
    /// When true (and `z` is set), the GPU compositor depth-tests this grounded land figure
    /// against static 3D building/tree pixels so walkers hide behind tall roofs and steeples.
    bool depth_test = false;

    /// Transient residency token (simulation ID + 1). Zero denotes untracked artwork.
    std::uint64_t figure_id = 0;
    /// Ambient creatures, particles and attachments must not count as independent bodies.
    bool decorative = false;
    /// Underwater marine wildlife (whales/orcas/dolphins/fish): shaded beneath the water surface.
    bool submerged_marine = false;
    /// Lies on the picture of a building: drawn before the other units, and hidden per pixel by the
    /// depths of its own images, as the building itself is.
    bool on_building = false;
    /// Lies flat on the ground, which has this HEIGHT under it: drawn before the other units.
    std::optional<float> lies_on = std::nullopt;
    /// For live units, on the GPU: how opaque the pictures are, and how many times their size they
    /// are drawn (at most 1; their anchors then count in drawn pixels).
    float opacity = 1.0F, scale = 1.0F;

    /// Scene screen point of the frame anchor at `group`.
    [[nodiscard]] std::pair<int, int> anchor(std::size_t group, Lift lift) const;
    /// Draws shadow and frame with the anchor shifted by −offset; whether
    /// the frame touched the canvas. With `depth`, the frame's drawn pixels are marked untested
    /// there (units keep their former drawing).
    bool draw(Canvas& canvas, std::size_t group, Lift lift, std::pair<int, int> offset,
              depth::Target* depth = nullptr) const;
};

/// The dynamic object lists of one island in one scene generation (round du,
/// game-shell.md, "Immutable per-island object lists"). Built by Scene::build_island_lists
/// from the island's GELAENDE, PROD2 and FLUESSE records through prepare_objects, so the
/// draw order is the one a fresh scene gives. Immutable once shared.
struct WalkableDeck {
    std::uint16_t x = 0;
    std::uint16_t y = 0;
    std::uint8_t w = 1;
    std::uint8_t h = 1;
    std::uint8_t w0 = 1;
    std::uint8_t h0 = 1;
    std::uint8_t base_height = 0;
    std::uint8_t rotation = 0;
    /// 0 = flat bridge/pier deck at base_height, 1 = RAMPELOW (base..base+8),
    /// 2 = RAMPEHIGH (base+8..base+16), 3 = OBJECTPOS/WPLANE quads in IslandLists::wplane_quads.
    std::uint8_t kind = 0;
    std::uint16_t quad_count = 0;
    std::uint32_t quad_offset = 0;
};

/// Compact CSR 32x32-tile spatial index over an island's `other` object list.
/// Built in <0.3 ms inside Scene::build_island_lists so chunk builds and viewport sprite queries
/// on 448x448 Huge continents touch only the ~2-4% of objects near the chunk instead of scanning
/// all 90,000 objects linearly.
struct IslandTileGrid {
    static constexpr std::uint32_t kCellShift = 5u; // 32x32 tiles per cell
    std::uint16_t grid_w = 0;
    std::uint16_t grid_h = 0;
    std::uint16_t max_anlage = 0;
    std::uint8_t max_fp = 1;
    bool has_unbounded = false;
    std::vector<std::uint32_t> offsets; // size = grid_w * grid_h + 1
    std::vector<std::uint32_t> indices; // indices into IslandLists::other (ascending per cell)

    [[nodiscard]] bool empty() const noexcept { return indices.empty(); }
};

struct IslandLists {
    std::vector<Prepared> below, below_enhanced, above, above_enhanced, other;
    /// CSR 32x32-tile spatial grid accelerating objects_draws() and sprites_in() on large islands.
    IslandTileGrid other_grid;
    /// Indices into `other` whose Anlagen entry has at least one animated sprite set
    /// (chimney smoke, windmill sails, flags, fountains). Avoids scanning all static trees
    /// and houses on every island every frame in Scene::animated_sprites().
    std::vector<std::size_t> animated_other_indices;
    /// Walkable 3D ramp/bridge/pier/WPLANE decks on this island for continuous figure elevation.
    std::vector<WalkableDeck> walkable_decks;
    /// Shared OBJECTPOS/WPLANE quads referenced by WalkableDeck entries with kind == 3.
    std::vector<formats::objectpos::WPlaneQuad> wplane_quads;
    std::vector<sea::RiverPiece> rivers;
    /// Waterfalls and mouths (kRiverFallAnlagen) under / at or above the
    /// sea surface: their sprites in original water, river-water shapes
    /// in enhanced water.
    std::vector<Prepared> falls_below, falls_above;
    /// The river pieces' sprites (kRiverAnlagen, at or above the sea
    /// surface): the extent of the painted riverbed (Scene::water_field_from).
    std::vector<Prepared> river_sprites;
    /// Ground-contact footprints only, independent of animated sprite alpha.
    std::vector<Prepared> river_obstacles;

    [[nodiscard]] const std::vector<Prepared>& below_list(WaterStyle s) const {
        return s == WaterStyle::Original ? below : below_enhanced;
    }
    [[nodiscard]] const std::vector<Prepared>& above_list(WaterStyle s) const {
        return s == WaterStyle::Original ? above : above_enhanced;
    }
};

/// Everything needed to draw a scenario. Islands and Anlagen.dat refer to
/// the caller's file buffers, which must outlive the scene. Every `group`
/// argument must be < kGroups (callers validate user input).
///
/// What an accounted allocation holds ("Retained work and reclamation").
enum class PayloadKind : std::uint8_t {
    /// The file bytes a scene family's islands and Anlagen.dat view (Scene::Backing), counted
    /// once per family (by the assets every generation of the family shares).
    Backing = 0,
    /// The object lists of a scene built from files (generation 0).
    Baseline = 1,
    /// Object lists and record storage built for a change (a picture's worker).
    Incremental = 2,
    /// A generation's own metadata: its island and record descriptors, island slots and layouts.
    Generation = 3,
};
inline constexpr std::size_t kPayloadKinds = 4;

/// The process's accounted bytes by kind (round dy, A4). Each accounted allocation is counted once,
/// by its owner, from the moment it is complete until its destruction has finished: a PayloadToken
/// is the first member of the allocation's holder, so its bytes leave the count after everything
/// else in the holder is freed. Bytes are element capacities times element sizes plus the owning
/// vectors' headers; allocator overhead and the holder's own control block are not counted (an
/// estimate, stated as such). Peaks are the largest live value seen since the process started.
struct PayloadCounts {
    std::array<std::size_t, kPayloadKinds> live{}, peak{}, allocations{};
    [[nodiscard]] std::size_t of(PayloadKind k) const { return live[static_cast<std::size_t>(k)]; }
};
[[nodiscard]] PayloadCounts payload_counts();

/// The count of one accounted allocation. Construction and reset add, destruction and reset
/// subtract; neither allocates, takes a lock or throws (the counters are process-wide atomics with
/// constant initialisation), so a token may be released by a last owner on any thread.
class PayloadToken {
  public:
    PayloadToken() = default;
    PayloadToken(PayloadKind kind, std::size_t bytes) noexcept { reset(kind, bytes); }
    PayloadToken(PayloadToken&& other) noexcept;
    PayloadToken& operator=(PayloadToken&& other) noexcept;
    PayloadToken(const PayloadToken&) = delete;
    PayloadToken& operator=(const PayloadToken&) = delete;
    ~PayloadToken() { release(); }
    /// Releases the current count, then counts `bytes` of `kind`.
    void reset(PayloadKind kind, std::size_t bytes) noexcept;
    [[nodiscard]] std::size_t bytes() const { return held_ ? bytes_ : 0; }

  private:
    void release() noexcept;
    PayloadKind kind_ = PayloadKind::Incremental;
    std::size_t bytes_ = 0;
    bool held_ = false;
};

/// Record storage: the byte buffers an island's records point into.
using Buffers = std::vector<std::vector<std::uint8_t>>;
/// The accounted bytes of `lists`: every vector's capacity times its element size.
[[nodiscard]] std::size_t lists_bytes(const IslandLists& lists);
/// The accounted bytes of `buffers`: every buffer's capacity, plus the outer vector's capacity
/// times the size of a buffer header.
[[nodiscard]] std::size_t buffers_bytes(const Buffers& buffers);
/// Moves `buffers` into an accounted allocation. The buffers keep their data addresses (only the
/// outer vector moves), so spans into them stay valid.
[[nodiscard]] std::shared_ptr<const Buffers> accounted_buffers(Buffers buffers, PayloadKind kind);

/// A scene is a generation (generation()). with_islands() derives the next one: it
/// shares the static parts (assets, sprite and frame caches, sea patterns, the
/// flow builders, each island's grids, and an island's water and flow while its
/// river pieces are unchanged) and carries new object lists for the islands it
/// names. A generation is immutable once another thread can see it.
class Scene;

/// Destroys scene generations off the threads that release them (round dw, DW3a). A generation made
/// by Scene::create (and every generation derived from one) hands its destruction here when its
/// last owner of any kind lets go: a window thread, a frame, a chunk worker, a flow builder or a
/// reaper. That release only enqueues. One reclaimer serves the process, so it outlives every
/// picture, renderer and generation; it is never destroyed (its thread is left to the process).
class SceneReclaimer {
  public:
    /// The process reclaimer (created on first use).
    static SceneReclaimer& shared();
    /// Takes over the destruction of `scene` (called by the generation's deleter). Never allocates,
    /// never throws and does not walk the scene: the scene carries its own link and its own byte
    /// count (Scene::own_bytes, fixed at construction), so a last release under memory pressure
    /// cannot fail here and costs the same for any scene (rounds dx DX2d, dy A4).
    void reclaim(const Scene* scene) noexcept;
    struct Stats {
        /// Scenes handed over, and scenes whose destruction finished.
        std::uint64_t queued = 0, completed = 0;
        /// Scenes waiting, and the largest number waiting at once.
        std::size_t waiting = 0, peak_waiting = 0;
        /// The waiting scenes' own metadata bytes (Scene::own_bytes), and the largest at once. The
        /// payload a scene frees when it is destroyed (lists and storage it was the last owner of)
        /// leaves payload_counts() when it is freed; it is not part of this queue count.
        std::size_t bytes_waiting = 0, peak_bytes_waiting = 0;
        /// Scenes being destroyed right now (0 or 1), and their own bytes: a scene leaves the
        /// waiting count when it is dequeued and stays counted here until its destruction ends.
        std::size_t in_flight = 0, bytes_in_flight = 0;
    };
    /// A test seam: called on the reclaimer thread before each destruction (a stalled reclaimer).
    /// Null by default.
    void set_test_gate(std::function<void()> gate);
    /// A test seam: called on the reclaimer thread with each scene just before it is destroyed
    /// (after the gate), so a test can tie a destruction to a particular generation. Null by
    /// default.
    void set_test_observer(std::function<void(const Scene&)> observer);
    [[nodiscard]] Stats stats() const;
    /// The thread that finished the most recent destruction (default-constructed before the first).
    [[nodiscard]] std::thread::id last_thread() const;
    ~SceneReclaimer();
    SceneReclaimer(const SceneReclaimer&) = delete;
    SceneReclaimer& operator=(const SceneReclaimer&) = delete;

  private:
    SceneReclaimer();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/// The deleter of every generation: the last owner's release hands the scene to the process
/// reclaimer. Holds only the reclaimer's address (no allocation at release).
struct SceneReclaimDeleter {
    SceneReclaimer* reclaimer;
    void operator()(const Scene* scene) const noexcept { reclaimer->reclaim(scene); }
};

/// Sorted static-object indices in `Scene::island_lists(island).other` suppressed by an active
/// render-layer ghost footprint (`UI-GHOST-2`) without mutating `Scene`.
struct ObjectsExclusion {
    std::size_t island = 0;
    std::vector<std::size_t> indices;
};

class Scene : public std::enable_shared_from_this<Scene> {
  public:
    /// The byte buffers that the islands and `anlagen` view (their Bytes spans). The scene
    /// owns them through its assets, so every generation derived from it keeps them alive:
    /// nothing outside the scene has to outlive it (round dv, R3). Null when the caller keeps
    /// the bytes alive itself.
    using Backing = std::shared_ptr<const std::vector<std::vector<std::uint8_t>>>;

  private:
    /// This generation's own metadata bytes (PayloadKind::Generation), set at the end of
    /// construction. The first member, so it is released after every other member is destroyed.
    PayloadToken own_;
    /// Owned by the scene: the assets (textures, Anlagen) and the caches shared by all of
    /// its generations. Declared before the public references below, which bind to them.
    struct SceneAssets {
        /// The backing's bytes (PayloadKind::Backing), counted once for the scene family. First,
        /// so it is released after the backing is freed.
        PayloadToken token;
        assets::island::GroundTextures textures;
        formats::anlagen::AnlagenFile anlagen;
        /// The bytes the islands' records and Anlagen.dat view (see Scene::Backing).
        Backing backing;
        /// Optional shared process-cached backing (e.g. cached Anlagen.addon bytes).
        Backing shared_backing;
    };
    struct SceneCaches;
    struct WaterSlot;
    struct FlowSlot;
    struct FlowBuild;
    struct FlowWaiter;
    struct FlowRequest;
    std::shared_ptr<SceneAssets> assets_;
    /// Optional per-scene backing for rotated/derived island record bytes (shares `assets_` without copying).
    PayloadToken extra_backing_token_;
    Backing extra_backing_;
    std::shared_ptr<SceneCaches> caches_;

  public:
    /// Open water gets sea_floor_colour() if there is one, else the colour
    /// already set in `textures`.
    Scene(std::string name, std::vector<formats::insel::Island> islands,
          assets::island::GroundTextures textures, formats::anlagen::AnlagenFile anlagen, Lift lift,
          Backing backing = {}, Backing shared_backing = {});
    /// The same scene as a generation: its last owner's release hands the destruction to
    /// SceneReclaimer. Every generation of a play picture is made this way (the base included).
    static std::shared_ptr<Scene> create(std::string name,
                                         std::vector<formats::insel::Island> islands,
                                         assets::island::GroundTextures textures,
                                         formats::anlagen::AnlagenFile anlagen, Lift lift,
                                         Backing backing = {}, Backing shared_backing = {});
    /// Builds a rotated/derived view scene with new island geometry while sharing decoded sprite,
    /// frame-table and sea-pattern caches with `cache_source` (eliminating first-rotation re-decode).
    static std::shared_ptr<Scene>
    create_sharing_caches(const Scene& cache_source, std::string name,
                          std::vector<formats::insel::Island> islands, Backing backing = {});
    ~Scene();
    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;

    /// The next generation: the islands in `updates` get their new object lists (and the
    /// island record they came from); every other island, and all static data, is shared.
    /// Generation numbers count up by one from the scene this is called on.
    struct IslandUpdate {
        std::size_t index = 0;
        /// The island with its records after the change (the buildings' PROD2 items).
        formats::insel::Island island;
        /// Scene::build_island_lists(island, anlagen), built off the window thread.
        std::shared_ptr<const IslandLists> lists;
        /// The byte buffers the island's records point into (the payloads the change wrote).
        /// The new generation keeps them alive for as long as it holds the island.
        std::shared_ptr<const std::vector<std::vector<std::uint8_t>>> storage;
    };
    [[nodiscard]] std::shared_ptr<const Scene>
    with_islands(std::vector<IslandUpdate> updates) const;
    /// This scene's generation: 0 for a scene built from files, one more for each derivation.
    [[nodiscard]] std::uint64_t generation() const { return generation_; }
    /// The object lists of `island` as prepare_objects gives them for the scene (the same
    /// records and draw order the constructor uses), in an allocation accounted as `kind`
    /// (PayloadCounts). Pure: safe on any thread.
    [[nodiscard]] static std::shared_ptr<const IslandLists>
    build_island_lists(const formats::insel::Island& island,
                       const formats::anlagen::AnlagenFile& anlagen,
                       PayloadKind kind = PayloadKind::Incremental);
    /// Faster instance variant using the precomputed Anlagen metadata cache on SceneCaches
    /// (bit-identical output to build_island_lists, safe on any thread).
    [[nodiscard]] std::shared_ptr<const IslandLists>
    build_island_lists_cached(const formats::insel::Island& island,
                              PayloadKind kind = PayloadKind::Incremental) const;
    /// The lists of island `index` in this generation.
    [[nodiscard]] const IslandLists& island_lists(std::size_t index) const {
        return *objects_[index].lists;
    }
    /// The same lists as a shared handle: the identity of this generation's lists of an island
    /// (generations that share the island's lists hand out the same object).
    [[nodiscard]] std::shared_ptr<const IslandLists> island_lists_handle(std::size_t index) const {
        return objects_[index].lists;
    }
    /// The screen rectangle at `group` (scene pixels) that object `o` of island `index`
    /// can draw into: the union of the reach (frame rectangle plus overrun slack) of every
    /// frame of its sprite set at that group, shadows included, so every animation frame
    /// and every rotation is covered. Read from the frame headers only; nullopt when the
    /// object draws nothing (no sprite set, or no placement for the island at `group`).
    [[nodiscard]] std::optional<Rect> object_bounds(std::size_t index, const Prepared& o,
                                                    std::size_t group) const;
    /// The sprites of one object that is not in the scene (a placement preview, round ee C1):
    /// ANLAGEN entry `anlage` at island `index`'s local tile (`x`, `y`) with `rotation` quarter
    /// turns and `height` (HEIGHT units), as place_prepared draws an object of the island's lists
    /// at `group` and `time_ms` (its footprint from the entry, odd rotations swapped), anchors in
    /// scene coordinates. Empty at a derived level, for an island without a placement, and for an
    /// entry with no sprite set.
    [[nodiscard]] std::vector<SpriteDraw> preview_sprites(std::size_t index, std::uint16_t anlage,
                                                          std::uint8_t rotation, std::uint16_t x,
                                                          std::uint16_t y, std::uint8_t height,
                                                          std::size_t group,
                                                          std::uint64_t time_ms,
                                                          AnimFilter anim_filter = AnimFilter::All) const;

    std::string name;
    std::vector<formats::insel::Island> islands;
    /// Shared by every generation of the scene (owned by the scene's assets).
    const assets::island::GroundTextures& textures;
    const formats::anlagen::AnlagenFile& anlagen;
    /// Placements per zoom group, in draw order.
    std::array<std::vector<Placement>, kGroups> layouts;
    /// Decoded sprite frames, shared by all renders, threads and generations.
    SpriteCache& sprites;
    /// The frames chunk draw lists name (gpu-chunks.md 4.1), interned by the
    /// threads that build lists; ids never change meaning within a scene.
    FrameTable& frame_table;
    Lift lift;
    /// Ships and soldiers (empty unless set by the caller).
    std::vector<UnitSprite> units;
    /// The river model and its shading. Set before
    /// the first render or river_flow call; not to be changed while chunks
    /// are being built.
    river::RiverConfig river_cfg;
    /// Terrain below this many HEIGHT units is water (kShoreHeight 26.5; 16.5 is the default of
    /// 2026-11-03, 16 draws corners at 16 as land, as this renderer did until then). Set before
    /// the first render: each island's water is built once with it.
    float shore_height = kShoreHeight;
    /// Objects are depth-tested per pixel against the terrain and each other, and the sea is
    /// drawn over object pixels behind its plane; false draws them whole in
    /// painter's order, as this renderer did until W4-DEPTH-1 (the viewer's --depth off). Set
    /// before the first render.
    bool depth_test = true;
    /// Shaped 1x1 `Class::H` road decals (`2500..2508` / `2520..2528`) drape smoothly onto uneven
    /// terrain when `depth_test` is on (`false` preserves original flat-decal corpus digests).
    bool drape_roads = false;
    /// Odd 90-deg view rotations (rot 1/3) flip tile triangulation from B-C to A-D so world-space
    /// terrain ridge diagonals remain invariant across all 4 camera angles.
    bool flip_terrain_diag = false;
    /// The depth target the objects of `rect` at `group` are drawn against (the terrain seen
    /// there, depth::Target::from_terrain); nullopt when depth_test is off.
    [[nodiscard]] std::optional<depth::Target> depth_target(Rect rect, std::size_t group) const;

    /// The flow of island `index` (rivers.md 3.1: the raster, phase A, and
    /// the solve, phase B): null for an island without rivers, when
    /// river_cfg.enabled is false, or when the build failed. With `wait` the
    /// caller builds it if nobody has (blocking; never on the window thread).
    /// Without, a flow that is not ready yet is queued on the flow builders
    /// (low priority threads, started on the first request) and `pending` is
    /// set: draw the legacy look now and ask river_flow_done() later.
    struct RiverFlowResult {
        std::shared_ptr<const river::RiverFlow> flow;
        bool pending = false;
    };
    [[nodiscard]] RiverFlowResult river_flow(std::size_t index, bool wait) const;
    /// Projected sheet geometry for visible, authored falls. The span returned
    /// aliases storage supplied by the caller and is safe to share across bands.
    static constexpr std::size_t kMaxCascades = 32;
    using CascadeList = std::array<cascade::Marker, kMaxCascades>;
    [[nodiscard]] std::span<const cascade::Marker> cascades(Rect view, std::size_t group,
                                                          CascadeList& storage) const;
    /// Queues every island with rivers on the flow builders (scene load).
    void prefetch_river_flow() const;
    /// Test hook (tests only): while paused the flow builders start no new
    /// build (queued islands stay pending), so the "flow not ready" path can be
    /// exercised deterministically.
    void pause_river_flow_builders(bool pause) const;
    /// Test hook (tests only): blocks until the flow queue is empty and no
    /// build is in progress. The window thread does not call this.
    void wait_river_flow_builders() const;
    /// Test hook (never set in production): called on the building thread
    /// before the flow of an island is built; throwing makes that build fail,
    /// which is the "failed" state (no flow, final, never pending).
    std::function<void(std::size_t)> flow_build_fault;
    /// Whether the river flow is on: river_cfg.enabled and a configuration that
    /// passes RiverConfig::validate (checked once, at the first call; a refused
    /// one is reported on stderr and leaves the rivers on the legacy look).
    [[nodiscard]] bool river_active() const;
    /// Whether island `index` has river pieces.
    [[nodiscard]] bool has_river(std::size_t index) const {
        return !objects_[index].lists->rivers.empty();
    }
    /// The flow lattice (rivers.md 3.3) for the pixels of `area` at `group`:
    /// the global lattice texels that cover `area` (texel pixels are multiples
    /// of the group's stride), baked from the ground probes at their pixels.
    /// `probe` is the ground probe of `probe_rect` (the chunk or region being
    /// built); texel pixels outside it (the apron: one stride past the right
    /// and bottom edge) get their own thin probes. Texels over islands without
    /// a flow stay invalid; with `wait` false an island whose flow is not
    /// ready adds that island to *waiting. An empty plane when no texel has a flow. A texel
    /// is a pure function of its pixel and the island's flow, so neighbouring
    /// chunks hold bit-identical texels where they overlap.
    [[nodiscard]] river::FlowPlane flow_plane(Rect area, std::size_t group,
                                              const sea::SceneProbe& probe, Rect probe_rect,
                                              bool wait, std::vector<std::uint32_t>* waiting) const;
    /// Whether island `index`'s flow is final (built, failed, or none): a
    /// chunk that waited for it can be rebuilt. Never blocks, queues nothing.
    [[nodiscard]] bool river_flow_done(std::size_t index) const;

    /// The zoom levels the scene is drawn at: the three built groups and the
    /// derived levels after them (default: the original three). Set before the
    /// scene is shared with other threads. Scene content (layouts, objects,
    /// units) exists for the built levels only; at a derived level `sea`, `bounds`
    /// and the sprite lists answer from the level above (reduced or empty).
    void set_levels(ZoomLevels levels);
    [[nodiscard]] const ZoomLevels& levels() const { return levels_; }
    /// The bytes this generation owns alone (PayloadKind::Generation): the scene object, its
    /// island and record descriptors (a derivation copies them for every island), its island
    /// slots and its layouts, as capacities times element sizes. Fixed at construction, so the
    /// last owner's release does not walk the scene. The lists and record storage it shares are
    /// counted by their own allocations (payload_counts), not here.
    [[nodiscard]] std::size_t own_bytes() const { return own_.bytes(); }
    /// The accounted payload this generation references, each allocation counted once whether it
    /// is shared or not: its islands' lists and record storage (the same sizes their tokens count).
    /// Walks the generation; for measurements and tests, not for a hot path.
    [[nodiscard]] std::size_t referenced_payload_bytes() const;

    /// The sea pattern of `group`, rendered on first use (thread-safe).
    const sea::SeaPattern* sea(std::size_t group) const;
    /// The sea pattern of `group` if it has been rendered already (never
    /// blocks).
    [[nodiscard]] const sea::SeaPattern* sea_if_ready(std::size_t group) const;
    /// Whether the sea pattern of `group` has been rendered (or turned out
    /// to be missing: sea_if_ready is then null); never blocks.
    [[nodiscard]] bool sea_built(std::size_t group) const;
    /// Whether island `index` has water objects below / above the waterline.
    [[nodiscard]] std::pair<bool, bool> has_water_objects(std::size_t index) const;
    /// Frees the pattern of `group`, for a caller that has all it needs of it; sea() makes it again.
    /// Pointers from sea() and sea_if_ready() end here: only for the one thread that uses them.
    void release_sea(std::size_t group) const;
    /// The sprites of `layer` touching `rect` at time_ms, in draw order,
    /// anchors in scene coordinates.
    [[nodiscard]] std::vector<SpriteDraw> sprites_in(Rect rect, std::size_t group,
                                                     std::uint64_t time_ms, SpriteLayer layer,
                                                     WaterStyle style) const;
    /// Animated building/scenery sprite sets (chimney smoke, windmill sails, waving flags)
    /// touching `rect` at `time_ms`, in isometric draw order, anchors in scene coordinates.
    [[nodiscard]] std::vector<SpriteDraw>
    animated_sprites(Rect rect, std::size_t group, std::uint64_t time_ms,
                     const ObjectsExclusion* exclude = nullptr,
                     std::span<const std::pair<int, int>> suppressed_tiles = {}) const;
    /// Static sea data of `rect`.
    [[nodiscard]] sea::WaterField water_field(Rect rect, std::size_t group) const;
    /// Static sea data of `rect` from its ground probe at `group`; enhanced
    /// river water includes the shapes of waterfalls and mouths.
    [[nodiscard]] sea::WaterField water_field_from(Rect rect, const sea::SceneProbe& probe,
                                                   std::size_t group) const;
    /// QA/debug (tools/river_qa): the river, waterfall and river-mouth sprites
    /// that original water draws in `rect` (depth-tested against `probe`, the
    /// ground probe of `rect`, as render_with_terrain does), alpha > 0 where a
    /// sprite covers the pixel. Enhanced water must carry water at all of them.
    [[nodiscard]] Canvas river_sprites(Rect rect, const sea::SceneProbe& probe,
                                       std::size_t group) const;
    /// Chunk::terrain for the pixels of `probe`: terrain_at at each pixel in
    /// 1/kTerrainScale HEIGHT units, kNoTerrain where no ground was drawn.
    [[nodiscard]] std::vector<std::uint16_t> terrain_plane(const sea::SceneProbe& probe) const;
    /// QA/debug: the per-island water inputs (river level, smooth terrain).
    [[nodiscard]] const sea::IslandWater* island_water_info(std::size_t index) const {
        return island_water(index);
    }
    /// The ground grids (gfx ids, heights) of island `index`; null if they cannot be read.
    [[nodiscard]] const std::pair<std::vector<std::uint16_t>, std::vector<std::uint8_t>>*
    island_grids(std::size_t index) const {
        return objects_[index].grids.get();
    }
    /// Owners of island `index`'s ground grids and water slot: while they are held, the
    /// addresses island_grids and island_water_info return name this data and no other (the
    /// GPU ground pass keys its per-island upload on them).
    [[nodiscard]] std::pair<std::shared_ptr<const void>, std::shared_ptr<const void>>
    island_ground_owners(std::size_t index) const {
        return {objects_[index].grids, objects_[index].water};
    }
    /// QA/debug: the river pieces (kRiverAnlagen) of island `index`.
    [[nodiscard]] std::span<const sea::RiverPiece> river_pieces(std::size_t index) const {
        return objects_[index].lists->rivers;
    }
    /// The tile-space river raster of island `index` (rivers.md R1-R4): the
    /// shipped enhanced-water criteria (river level over the Catmull-Rom bed,
    /// the painted bed, waterfall and mouth shapes) sampled per cell. Not
    /// cached; builds the sprite covers at zoom group 0 on every call
    /// (30 ms p50, 84 ms p95, 96 ms max over the corpus). A pure function of
    /// the scene: safe from any thread (SpriteCache is mutex guarded), the
    /// same result for every caller. Call it once per island on a worker
    /// (std::call_once, rivers.md 3.1) and share the result; never from the
    /// window thread and never per chunk.
    [[nodiscard]] river::RiverMask river_mask(std::size_t index,
                                              const river::RiverConfig& cfg) const;
    /// QA/debug: river, waterfall and mouth pieces of island `index`.
    [[nodiscard]] std::size_t river_piece_count(std::size_t index) const;
    /// Water depth for the wave simulation at world tile (x, y).
    [[nodiscard]] float fluid_depth(float x, float y) const;
    /// Terrain height seen at scene pixel (sx, sy) of `rect`.
    [[nodiscard]] std::optional<float> terrain_at(const sea::SceneProbe& probe, Rect rect, int sx,
                                                  int sy) const;
    /// The ground of `rect` and, per pixel, which island's terrain is seen.
    /// `store_pixels` false omits the RGBA buffers. Callers that keep only
    /// the probe get the same probe: the ground texel writes it before the
    /// pixel store, and the store is what `store_pixels` skips.
    [[nodiscard]] std::pair<Canvas, sea::SceneProbe>
    ground_with_probe(Rect rect, std::size_t group, bool store_pixels = true) const;
    /// Enhanced river water in the shapes of the waterfall and mouth
    /// sprites. Each mask covers its opaque sprite pixels plus the blur
    /// margin, clipped to the field; samples outside that window are 0, the
    /// value the full-field mask stored there (iso.md, bounded blur).
    void apply_fall_masks(sea::WaterField& f, const Canvas& falls, const Canvas& mouths,
                          const Canvas& beds, std::size_t group) const;
    /// Renders `layers` of `rect` at `group` into a new canvas.
    [[nodiscard]] std::pair<Canvas, SceneStats> render(Rect rect, std::size_t group,
                                                       Layers layers) const;
    /// The draw list of the objects layer of `rect` at `group`: what render()
    /// with Layers::objects (and `ships`, `bases`) composites there, as records
    /// in blit order that replay() draws with the same result, byte for byte
    /// (not water objects: they are drawn per frame; time 0). Ships follow the
    /// islands as unclipped records. Decodes the frames it names on the calling
    /// thread (frame_table).
    [[nodiscard]] ChunkDraws objects_draws(Rect rect, std::size_t group, bool ships, bool bases,
                                           std::uint32_t bin_px = kDefaultBinPx,
                                           const ObjectsExclusion* exclude = nullptr,
                                           bool skip_animated = false) const;
    /// `d` as the one `ObjectRecord` `objects_draws`' `emit_list` would add for it (same frame
    /// interning, depth test and flags), or nullopt where `emit_list` skips it (an undecodable
    /// frame). `track`: `object_flags::kTrackBase` or 0, as the caller's `objects_draws` call
    /// used. Factored out (RENDER-DIRECT-2a) so a resolved-once-at-load `SpriteDraw` and one
    /// resolved fresh by `place_prepared` produce an identical record through the same code.
    [[nodiscard]] std::optional<ObjectRecord> object_record(const SpriteDraw& d,
                                                            std::pair<int, int> offset,
                                                            std::uint32_t track, bool depth_test_on,
                                                            const depth::Params& dparams) const;
    /// Resolves placed buildings matching `targets` (view-space `(vx, vy)` + `anlage`) at `group`
    /// into non-shadow `ObjectRecord`s in painter's order, storing `static_cast<u32>(kind)` in
    /// `ObjectRecord::colour`. Empty at derived zoom levels (`group >= kGroups`).
    [[nodiscard]] std::vector<ObjectRecord>
    highlight_records(std::span<const HighlightedBuilding> targets, std::size_t group) const;
    /// render() with the terrain height at each scene pixel given by
    /// `terrain` (from a chunk cache) for the river depth test.
    [[nodiscard]] std::pair<Canvas, SceneStats>
    render_with_terrain(Rect rect, std::size_t group, Layers layers,
                        const std::function<std::optional<float>(int, int)>* terrain) const;
    /// Ground height at world point (x, y); nullopt over open sea.
    [[nodiscard]] std::optional<float> ground_height(float x, float y) const;
    /// The ground height of island `index` at world point (x, y); nullopt outside it (or without
    /// its height grid). ground_height is the first island in index order that has one.
    [[nodiscard]] std::optional<float> island_ground_height(std::size_t index, float x,
                                                            float y) const;
    /// Walkable surface height for grounded land units at world point (x, y): equals
    /// `ground_height` on bare terrain and draped roads, and rises continuously along paired
    /// `RAMPELOW`/`RAMPEHIGH` decks (`lo -> lo+8 -> lo+16`) and flat bridge/pier decks.
    [[nodiscard]] std::optional<float> walkable_height(float x, float y) const;
    [[nodiscard]] std::optional<float> island_walkable_height(std::size_t index, float x,
                                                              float y) const;
    /// Whether any unit is drawn into `rect` at `group`.
    /// With `ships` false, units on the sea surface are not counted.
    [[nodiscard]] bool units_touch(Rect rect, std::size_t group, bool ships = true) const;
    /// Scene rectangle covering all islands and units.
    [[nodiscard]] std::optional<Rect> bounds(std::size_t group) const;

  private:
    /// One island in one generation: its lists (always its own), and the static parts it
    /// shares with the generation it was derived from (grids always; water and flow while the
    /// island's river pieces are unchanged).
    struct IslandData {
        std::shared_ptr<const IslandLists> lists;
        /// The island's ground grids (gfx ids, heights); null if they cannot be read.
        std::shared_ptr<const std::pair<std::vector<std::uint16_t>, std::vector<std::uint8_t>>>
            grids;
        std::shared_ptr<WaterSlot> water;
        std::shared_ptr<FlowSlot> flow;
    };
    /// Private constructor of with_islands: shares everything except the islands in `updates`.
    Scene(const Scene& base, std::vector<IslandUpdate>&& updates);
    Scene(const Scene& cache_source, std::string name, std::vector<formats::insel::Island> islands,
          Backing backing);
    /// Per island (empty entry: the record bytes are owned by the caller of the first scene).
    std::vector<std::shared_ptr<const std::vector<std::vector<std::uint8_t>>>> island_storage_;
    /// The process reclaimer's intrusive list (round dx, DX2d): while this scene waits for
    /// destruction, the next waiting scene. Written only by SceneReclaimer.
    friend class SceneReclaimer;
    mutable const Scene* reclaim_next_ = nullptr;
    /// own_bytes at construction (see own_).
    [[nodiscard]] std::size_t metadata_bytes() const;
    struct SeaSlot {
        std::mutex mutex; ///< held while the pattern is made
        std::shared_ptr<const sea::SeaPattern> pattern; ///< null and `ready`: there is none
        /// Set (release) once `pattern` is made; read by sea_if_ready.
        std::atomic<bool> ready{false};
    };
    [[nodiscard]] SeaSlot* sea_slot(std::size_t group) const;
    [[nodiscard]] std::shared_ptr<const sea::SeaPattern> sea_shared(std::size_t group) const;

    const sea::IslandWater* island_water(std::size_t i) const;
    /// River pixels near the sea: distance (shore byte) and cover blend.
    void blend_rivers_into_sea(sea::WaterField& f, std::size_t group) const;
    std::pair<DrawStats, std::size_t> draw_island_objects(Canvas& local, const Placement& p,
                                                          std::span<const Prepared> list,
                                                          std::size_t group,
                                                          depth::Target* depth) const;
    [[nodiscard]] std::optional<Rect> unit_rect(const UnitSprite& u, std::size_t group) const;
    std::size_t draw_units(Canvas& canvas, std::size_t group, depth::Target* depth = nullptr) const;

    void build_flow(std::size_t index) const;
    void queue_flow(std::size_t index) const;
    void start_flow_builders() const;

    mutable std::vector<IslandData> objects_;
    /// Wave cells sample static ground. Object-only generations share this placement index.
    struct DepthIndex;
    std::shared_ptr<const DepthIndex> depth_index_;
    ZoomLevels levels_ = ZoomLevels::original();
    /// Per-scene derived sea slots (replaced atomically by set_levels so sibling scenes sharing
    /// SceneCaches never observe unsynchronized mutation or mismatched sizes).
    std::shared_ptr<std::deque<SeaSlot>> derived_seas_;
    std::uint64_t generation_ = 0;
};

} // namespace anno::render
