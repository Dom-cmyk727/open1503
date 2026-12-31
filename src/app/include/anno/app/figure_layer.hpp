// Generalized live world figure, wildlife & ambient bird sprite layer for OPEN1503:
// renders ALL moving world figures (ships, carts, carriers, harvest workers, fishers,
// wildlife, civilians/residents, hunters, soldiers) with cached FigurenHeader action
// animation sets (Idle, Walk/Sail/Fly, Carry, Work/Chop), terrain elevation lift,
// selection rings, ship health bars, GPU water ship wakes, and ambient soaring birds.
#pragma once

#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <array>
#include <optional>
#include <set>
#include <span>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include <anno/app/burning_building.hpp>
#include <anno/app/dev_tool.hpp>
#include <anno/app/fallen.hpp>
#include <anno/app/opening_ui.hpp>
#include <anno/app/sea_fight.hpp>
#include <anno/assets/unit.hpp>
#include <anno/formats/figuren.hpp>
#include <anno/render/fluid.hpp>
#include <anno/render/scene.hpp>
#include <anno/sim/world.hpp>

namespace anno::app {

enum class FigureAction : std::uint8_t {
    Idle = 0,  // 0x00 standing / grazing / sails furled
    Walk = 1,  // 0x04 walking / trotting / sailing / flying
    Carry = 2, // 0x05 walking while carrying wood/cargo
    Work = 3,  // 0x07 chopping / harvesting / loading / butchering
    Shoot = 4, // 0x0C hunter bow shot / predator attack
    Die = 5,   // 0x11 fallen killed animal corpse
};

struct LiveFigureSnapshot {
    sim::FigureId id;
    std::uint32_t kind = 0;
    sim::PlayerId owner;
    std::uint8_t colour = 0;
    sim::FixedPos pos;
    std::uint8_t dir16 = 0;
    bool is_ship = false;
    bool on_water = false;
    bool is_wildlife = false;
    FigureAction action = FigureAction::Idle;
    std::uint32_t hp = 100;
    std::uint32_t max_hp = 100;
    std::uint32_t job = 0;
    /// Milliseconds elapsed since a combat figure died (UINT32_MAX = hold final fallen frame).
    std::uint32_t die_elapsed_ms = 0xFFFFFFFFu;
    FigureAction before_death = FigureAction::Idle; ///< Die: what he was doing until then
    /// For a disembarked Pack Mule (718), the paired Scout (717) FigureId.
    std::optional<sim::FigureId> linked_scout;
};

/// Linearly interpolates a figure's world tile position between consecutive sim steps,
/// snapping immediately on large teleports (> 2 tiles) so respawns never streak across the map.
[[nodiscard]] std::pair<float, float>
interpolated_figure_pos(std::pair<float, float> prev, std::pair<float, float> curr, float alpha);

/// Returns the visible animation action for a world figure, or nullopt when the figure is still
/// inside its building (Start / Done / empty-route ToHome) and must not be rendered on the roof.
[[nodiscard]] std::optional<FigureAction>
figure_visible_action(const sim::Figure& f, const sim::WildlifeState* wildlife = nullptr,
                      std::optional<std::uint16_t> world_t = std::nullopt);

class FigureLayer {
  public:
    explicit FigureLayer(std::filesystem::path game_dir);
    ~FigureLayer();
    FigureLayer(const FigureLayer&) = delete;
    FigureLayer& operator=(const FigureLayer&) = delete;

    /// Extracts visible moving figures from `world` (read-only snapshot). When `world_box`
    /// `{x0, y0, x1, y1}` is set, skips off-screen figures outside that world-tile rect except
    /// for IDs listed in `keep_ids` (e.g. selected ships/units).
    [[nodiscard]] static std::vector<LiveFigureSnapshot>
    snapshot_world(const sim::World& world,
                   std::optional<std::array<double, 4>> world_box = std::nullopt,
                   std::span<const sim::FigureId> keep_ids = {},
                   bool include_wildlife = true);

    /// Builds `UnitSprite` draw list for all live figures (with smooth animation frames,
    /// render-frame position interpolation, terrain height lift, selection rings, ship & land-unit
    /// HP bars including Scout+Pack Mule pair bars, and ambient soaring birds).
    [[nodiscard]] std::vector<render::UnitSprite>
    build_sprites(const std::vector<LiveFigureSnapshot>& figs,
                  std::span<const sim::FigureId> selected_ids, sim::PlayerId local_player,
                  const render::Scene* scene = nullptr, std::uint64_t now_ms = 0,
                  const sim::World* world = nullptr, float interp_alpha = 1.0f,
                  std::uint64_t sim_gen = 0, std::uint8_t cam_rot = 0);

    [[nodiscard]] std::vector<render::UnitSprite>
    build_sprites(const std::vector<LiveFigureSnapshot>& figs,
                  std::optional<sim::FigureId> selected, sim::PlayerId local_player,
                  const render::Scene* scene = nullptr, std::uint64_t now_ms = 0,
                  const sim::World* world = nullptr, float interp_alpha = 1.0f,
                  std::uint64_t sim_gen = 0, std::uint8_t cam_rot = 0) {
        if (selected) {
            const std::array<sim::FigureId, 1> one{*selected};
            return build_sprites(figs, std::span<const sim::FigureId>(one), local_player, scene,
                                 now_ms, world, interp_alpha, sim_gen, cam_rot);
        }
        return build_sprites(figs, std::span<const sim::FigureId>{}, local_player, scene, now_ms,
                             world, interp_alpha, sim_gen, cam_rot);
    }

    /// View-tile box (x0, y0, x1, y1) outside which build_sprites skips off-screen ambient
    /// wildlife, birds, and marine fauna; unset (the default) emits them on every island.
    std::optional<std::array<double, 4>> view_box;
    /// The zoom group whose pictures are shown; those of a sea battle are made for it alone.
    std::size_t view_group = 0;
    /// When true, GPU shallow-water Kelvin wakes handle trailing wakes so sprite blobs are muted.
    bool enhanced_water_wakes = false;

    /// Invalidates cached per-island ambient wildlife habitat for `island_idx` after terrain,
    /// road, forest, or building edits so encroached herds immediately clear out.
    void invalidate_island(std::size_t island_idx);

    /// Drops all per-island ambient wildlife caches (e.g. on world reload).
    void clear_ambient_cache();

    /// Enqueues world-space naval combat VFX events (broadside muzzle flash, smoke, parabolic
    /// cannonballs, hull impacts, water splashes, and ship-sink bursts).
    void push_combat_vfx(std::span<const sim::CombatVfxEvent> events, std::uint64_t sim_ms);

    /// Whether killed soldiers are thrown by the hit and ships are shot to pieces instead of dying as
    /// the original draws it, and whether the soldiers bleed and lose limbs then. Returns whether
    /// that is new.
    bool set_ragdolls(bool on, bool blood) {
        const bool ships = sea_fight_.set(on);
        return fallen_.set(on, blood) || ships;
    }

    /// Takes the loop every burning building shows from its sheet, data/effects/building_fire.png.
    /// False (and the original's fire stays) when the sheet does not have the expected size.
    bool set_building_fire(const assets::Rgba& sheet);
    struct FireLoop {
        /// Per frame: with and without smoke, then both for half-size flames.
        std::array<std::vector<render::UnitSprite>, 4> pictures;
        std::vector<float> light; ///< per frame: how bright it burns, 0 .. 1
        std::size_t frames = 0;   ///< per loop (150 @ 60 Hz or 60 @ 20 Hz)
        double fps = 20.0;
        float scale = 1.0f; ///< 1.5 for 56-px tiles, 1.0 for 84-px tiles
    };
    /// The two halves of set_building_fire; cutting the sheet may run on any thread.
    [[nodiscard]] static std::optional<FireLoop> cut_building_fire(const assets::Rgba& sheet);
    void set_building_fire(FireLoop loop) { fire_ = std::move(loop); }
    /// Something burns and the loop was not set: its pictures take 100 MB, so it may come only now.
    [[nodiscard]] bool wants_building_fire() const { return fire_wanted_; }
    [[nodiscard]] bool has_building_fire() const { return !fire_.pictures[0].empty(); }

    /// Interactive nonblocking mode (Option B): when true, build_sprites() never performs
    /// synchronous volume reads, animation decodes, or thread joins on the calling thread;
    /// misses are enqueued on the persistent background worker pool at Visible priority.
    /// Defaults to false so direct single-call unit tests keep synchronous parity.
    void set_async_only(bool enabled) { async_only_ = enabled; }
    [[nodiscard]] bool async_only() const { return async_only_; }

    /// Per-frame animation-cache and worker diagnostics (review §6.1 & validation P1/P2).
    struct FrameStats {
        std::size_t hits = 0;                ///< exact canonical cache hits
        std::size_t fallback_hits = 0;       ///< same-kind+colour pose fallbacks while action decodes
        std::size_t proxy_hits = 0;          ///< minimum visual proxies while first pose decodes
        std::size_t missing_bodies = 0;      ///< figures omitted with no visual representation
        std::size_t invalid_art_skips = 0;   ///< absent/invalid assets, tracked independently
        std::uint64_t fallback_max_age_ms = 0; ///< age of oldest active fallback/proxy figure
        std::uint64_t fallback_completed_age_ms = 0; ///< longest upgrade this frame, animation clock
        std::uint64_t fallback_wall_max_ms = 0; ///< active, upgraded or left the snapshot, steady clock
        std::size_t fallback_exits = 0; ///< fell out of the snapshot before upgrade
        std::size_t misses = 0;              ///< visible canonical keys not yet in cache
        std::size_t pending = 0;             ///< misses already in-flight on background workers
        std::size_t newly_queued = 0;        ///< misses newly enqueued this frame
        std::size_t sync_decodes = 0;        ///< synchronous foreground decodes (0 in async_only mode)
        std::size_t bg_published = 0;        ///< background decode completions published this frame
        std::size_t queue_depth = 0;         ///< unique pending background jobs across all tiers
        std::size_t bg_active = 0;           ///< workers currently inside decode_anim
        std::size_t bg_unpublished = 0;      ///< completed decodes awaiting main-thread publication
        std::uint64_t bg_decodes_total = 0;  ///< lifetime worker decode calls
        std::uint64_t bg_duplicate_decodes = 0; ///< duplicate publications for an already-cached key
        std::size_t cache_keys = 0;          ///< total distinct canonical keys currently cached
        std::size_t neutral_dedups = 0;      ///< requests collapsed onto neutral colour key (C1)
    };
    [[nodiscard]] FrameStats last_stats() const { return last_stats_; }

    /// Exact rendered representation of one displayed figure from the most recent build_sprites()
    /// call (validation P1): drives WYSIWYG picking so invisible/unrendered units are never
    /// clickable and hit boxes match interpolated position, displayed pose, depth, and cam_rot.
    struct PublishedFigure {
        sim::FigureId id;
        std::uint32_t kind = 0;
        sim::PlayerId owner;
        bool is_ship = false;
        std::uint32_t job = 0;
        std::optional<sim::FigureId> linked_scout;
        float x = 0.0f;
        float y = 0.0f;
        std::optional<float> z;
        double depth_key = 0.0; ///< x + y (same painter sort order as pack_ships)
        std::uint8_t cam_rot = 0;
        std::uint64_t publish_rev = 0;
        bool is_fallback = false; ///< true when displayed via pose fallback or min visual proxy
        std::array<std::optional<formats::figuren::Frame>, render::kGroups> group_frames;
        std::array<std::shared_ptr<const assets::Rgba>, render::kGroups> group_images;
    };
    [[nodiscard]] const std::vector<PublishedFigure>& published_figures() const {
        return published_;
    }
    [[nodiscard]] std::uint64_t publish_revision() const { return publish_rev_; }

    /// Test hook: adds an artificial sleep inside background workers before decode_anim so
    /// delayed-first-body and priority-promotion acceptance tests run deterministically.
    void set_worker_delay_ms_for_test(std::uint32_t ms);

    /// Drains ready background completions (bounded in interactive mode) and queues missing keys
    /// of `figs` at World priority without duplicating in-flight work.
    void prewarm(const std::vector<LiveFigureSnapshot>& figs, double budget_ms);

    /// Option A: discovers distinct `(kind, action, colour)` (plus dependent art like cart pusher
    /// 221 and climate ambient species on `full_scan`) directly across the entire `world` without
    /// copying full `LiveFigureSnapshot` vectors, enqueueing them at World priority.
    /// Returns true when FigurenHeader metadata was ready and the scan ran; false if still loading.
    bool discover_world(const sim::World& world, std::size_t max_slots = 128u,
                        bool full_scan = false);

    /// Option A Tier-2: prewarms/promotes figures inside a predicted world-tile box (e.g. minimap
    /// hover target) at Predicted priority ahead of background World reserve.
    void prewarm_region(const sim::World& world, const std::array<double, 4>& world_box);

    /// Builds GPU coastal-wave ship wakes from consecutive figure positions.
    [[nodiscard]] std::vector<render::fluid::ShipWake>
    compute_wakes(const std::vector<LiveFigureSnapshot>& figs, double dt_seconds);

    /// Projects one published displayed figure into exact screen-space hit coordinates.
    [[nodiscard]] static std::optional<ScreenBox>
    published_hit_box(const PublishedFigure& pub, const PointerFrame& frame);

    /// WYSIWYG depth-ordered picking over the most recently published displayed figures.
    /// Preserves own-land-unit-over-ship priority and Scout+Pack Mule pairing; rejects stale
    /// `cam_rot` and never selects an unrendered figure.
    [[nodiscard]] std::optional<sim::FigureId>
    pick_published(double px, double py, const PointerFrame& frame, sim::PlayerId local_player,
                   std::uint8_t cam_rot, bool* out_is_ship = nullptr, bool* out_is_scout = nullptr,
                   double margin_px = 8.0, double* out_depth_key = nullptr) const;

    /// Screen-space hit box for clicking a ship/unit: uses the exact published displayed frame
    /// once build_sprites() has run (rejecting unrendered figures and stale cam_rot), or
    /// metadata-only FigurenHeader bounds when called standalone before any render.
    [[nodiscard]] std::optional<ScreenBox>
    hit_box(const LiveFigureSnapshot& fig, const PointerFrame& frame,
            std::optional<std::uint8_t> expected_cam_rot = std::nullopt);

  private:
    struct AnimSet {
        std::uint32_t facings = 1;
        std::uint32_t frames_per_facing = 1;
        std::uint32_t frame_ms = 100;
        // Indexed as [facing * frames_per_facing + anim_step]
        std::vector<render::UnitSprite> frames;
    };

    enum class DecodePriority : std::uint8_t {
        Visible = 0,
        Predicted = 1,
        World = 2,
    };

    static constexpr std::uint8_t kNeutralColour = 0xFFu;
    /// Canonical animation key (C1): (kind, (gfx_action_code << 2) | lift_mode, canonical_colour).
    /// Non-player-coloured entries normalize colour to `kNeutralColour`, sharing one decode across
    /// all 12 seats; actions resolving to the same GfxSet share one decode as well.
    using Key = std::tuple<std::uint32_t, std::uint32_t, std::uint8_t>;
    using PoseFallbackKey = std::tuple<std::uint32_t, std::uint8_t, std::uint8_t>; // (kind, lift, col)
    using ShadowKey = std::pair<std::uint32_t, std::uint16_t>; // (kind, gfx_action_code)
    using SharedShadows = std::shared_ptr<const std::vector<render::UnitFrameSlots>>;

    bool ensure_header_loaded(bool allow_wait = true);
    void ensure_workers_started();
    std::size_t drain_completed(std::size_t max_publish);
    [[nodiscard]] std::optional<Key> canonical_key(std::uint32_t kind, FigureAction action,
                                                   std::uint8_t colour, std::uint8_t lift_mode,
                                                   bool* collapsed_neutral = nullptr);
    bool enqueue_key(const Key& key, DecodePriority prio);
    /// The animation of canonical `key` read through `read` (header_ immutable once loaded).
    [[nodiscard]] std::optional<AnimSet> decode_anim(const Key& key,
                                                     const assets::unit::VolumeReader& read) const;
    void worker_loop();
    void load_missing(const std::vector<LiveFigureSnapshot>& figs);
    const AnimSet* ensure_loaded(std::uint32_t kind, FigureAction action, std::uint8_t colour,
                                 std::uint8_t lift_mode = 0, bool* out_used_fallback = nullptr,
                                 bool* out_invalid_art = nullptr);
    std::optional<FrameSides> frame_sides(std::uint32_t kind, std::uint8_t colour,
                                          const Fallen::Act& act, std::uint8_t cam_rot,
                                          bool& never);
    std::optional<ragdoll::ShipArt> ship_sides(std::uint32_t kind, std::uint8_t colour,
                                               bool& never);
    const render::UnitSprite& min_proxy_sprite(bool is_ship, std::uint8_t colour);
    void ensure_rings();
    render::UnitSprite make_hp_bar_sprite(float x, float y, float frac,
                                          std::optional<float> ground_z = std::nullopt,
                                          bool land_unit = false);
    const render::UnitSprite& ship_flag_sprite(std::uint8_t colour, bool is_pirate,
                                               bool is_free_trader, std::uint32_t phase);
    void append_ambient_land_wildlife(std::vector<render::UnitSprite>& out,
                                      const render::Scene* scene, const sim::World* world,
                                      std::uint64_t now_ms, std::uint8_t cam_rot = 0);
    void append_ambient_birds(std::vector<render::UnitSprite>& out, const render::Scene* scene,
                              const sim::World* world, std::uint64_t now_ms,
                              std::uint8_t cam_rot = 0);
    void append_ambient_marine_wildlife(std::vector<render::UnitSprite>& out,
                                        const render::Scene* scene, const sim::World* world,
                                        std::uint64_t now_ms, std::uint8_t cam_rot = 0);

    std::filesystem::path game_dir_;
    bool async_only_ = false;
    std::size_t prewarm_at_ = 0;      // where prewarm resumes in its figure list
    std::size_t discover_cursor_ = 0; // rotating slot cursor for world-wide demand discovery
    bool header_attempted_ = false;
    std::vector<std::uint8_t> header_bytes_;
    std::optional<formats::figuren::FigurenHeader> header_;
    struct HeaderLoad {
        std::vector<std::uint8_t> bytes;
        std::optional<formats::figuren::FigurenHeader> header;
    };
    // FigurenHeader.dat read and parsed from construction on (~200 ms): the first frame of a
    // loaded game no longer waits for it.
    std::future<HeaderLoad> header_job_;
    assets::unit::VolumeReader vol_reader_;

    std::map<Key, AnimSet> cache_;
    std::map<PoseFallbackKey, const AnimSet*> pose_fallback_;
    std::set<Key> failed_;
    std::unordered_map<std::uint64_t, std::pair<std::optional<Key>, bool>> key_memo_;
    // Persistent background decode workers (each owns its own VolumeReader) and 3-tier priority
    // queues with generation-guarded single-decode deduplication (validation P2).
    struct BgJob {
        Key key;
        std::uint64_t gen = 0;
    };
    std::vector<std::thread> workers_;
    std::mutex bg_mutex_;
    std::condition_variable bg_wake_;
    bool bg_stop_ = false;
    std::array<std::deque<BgJob>, 3> bg_queues_;
    std::map<Key, std::uint64_t> bg_req_gen_; // latest queued generation per pending key
    std::uint64_t bg_next_gen_ = 1;
    std::set<Key> bg_claimed_;   // currently decoding or waiting in bg_done_
    std::set<Key> bg_completed_; // immutable keys already decoded (prevents stale queue re-decode)
    std::size_t bg_active_ = 0;
    std::uint64_t bg_decodes_total_ = 0;
    std::uint64_t bg_duplicate_decodes_ = 0;
    std::uint32_t worker_delay_ms_ = 0;
    std::map<Key, DecodePriority> in_flight_; // main-thread ownership + current priority
    std::vector<std::pair<Key, std::optional<AnimSet>>> bg_done_;
    mutable std::mutex shadow_mutex_;
    mutable std::map<ShadowKey, SharedShadows> shadow_cache_;
    FrameStats last_stats_{};
    std::vector<PublishedFigure> published_;
    std::unordered_map<std::uint64_t, std::size_t> published_by_id_;
    std::uint64_t publish_rev_ = 0;
    struct FallbackStart {
        std::uint64_t animation_ms;
        std::uint64_t wall_ms;
    };
    std::unordered_map<std::uint64_t, FallbackStart> fallback_first_ms_;
    std::array<std::optional<render::UnitSprite>, 24> min_proxies_;
    std::vector<assets::unit::VolumeReader> par_readers_;
    std::vector<render::UnitSprite> rings_;
    std::vector<render::UnitSprite> long_ship_rings_;
    std::vector<render::UnitSprite> land_rings_;
    std::vector<render::UnitSprite> hp_bars_;
    std::vector<render::UnitSprite> land_hp_bars_;
    std::vector<render::UnitSprite> wake_foams_;
    std::map<std::uint32_t, render::UnitSprite> ship_flags_;
    std::unordered_map<std::uint64_t, std::pair<std::int16_t, std::int16_t>> mast_tips_;
    std::vector<render::UnitSprite> vfx_balls_;
    std::vector<render::UnitSprite> vfx_flashes_;
    std::vector<render::UnitSprite> vfx_smokes_;
    std::vector<render::UnitSprite> vfx_splashes_;
    std::vector<render::UnitSprite> vfx_fire_flames_;
    std::vector<render::UnitSprite> vfx_fire_smokes_;
    std::vector<render::UnitSprite> vfx_water_stream_;
    std::vector<render::UnitSprite> vfx_water_spray_;
    std::vector<render::UnitSprite> vfx_water_steam_;
    /// The loop: full size, the same without smoke, half size, the same without smoke.
    FireLoop fire_;
    bool fire_wanted_ = false;
    /// Goes evenly to where it should be instead of jumping there.
    struct Glide {
        float now = 0, goal = 0, speed = 0;
        void to(float where, float seconds) {
            if (where != goal) {
                goal = where;
                speed = std::abs(goal - now) / seconds;
            }
        }
        void run(float seconds) {
            const float way = speed * seconds;
            now = std::abs(goal - now) <= way ? goal : now + std::copysign(way, goal - now);
        }
    };
    /// A building that burns or still bears the marks of it.
    struct BurningBuilding {
        sim::TypeId type;
        std::int32_t x = 0, y = 0;
        float missed = 0;                       ///< seconds it had burnt for before it was seen
        Glide burnt;                            ///< how far it has burnt, in steps of burn_building
        Glide flames;                           ///< the strength of the fire, 0 .. 1
        Glide glow;                             ///< 0: cold, 1: lit by the fire
        Glide house{1, 1};                      ///< 1: it stands, 0: it has fallen
        std::uint8_t cam_rot = 0;               ///< of the view last drawn
        std::array<std::map<int, BurntBuilding>, 4> pictures; ///< cached per cam_rot (zero blink!)
        std::pair<std::uint8_t, int> next_look; ///< view and step of `next`
        std::future<BurntBuilding> next;        ///< being painted
        std::uint64_t seen_ms = 0;
    };
    std::map<sim::BuildingId, BurningBuilding> burning_;
    std::uint64_t burning_ms_ = 0;     ///< when `burning_` was last brought up to date
    std::uint32_t burnt_pictures_ = 0; ///< the next free number for burn_building
    int fires_in_view_ = 0;            ///< burnt buildings drawn the last time
    void append_burning_buildings(std::vector<render::UnitSprite>& out, std::uint64_t ambient_ms,
                                  const render::Scene* scene, const sim::World& world,
                                  std::uint8_t cam_rot);
    /// The water of one firefighter.
    struct WaterJet {
        /// A point of a building: x, y, z, then per zoom step the pixels its picture is off by.
        using Aim = std::array<float, 3 + 2 * render::kGroups>;
        Aim hose{}, tip{};            ///< where the hose points and where its water still goes
        float x = 0, y = 0, ground = 0; ///< the firefighter
        float left = 1;               ///< of the fire
        std::uint64_t start_ms = 0, seen_ms = 0;
        std::uint8_t cam_rot = 0;
    };
    std::map<sim::FigureId, WaterJet> jets_;
    std::uint64_t jets_ms_ = 0; ///< when `jets_` was last brought up to date
    void append_water_jets(std::vector<render::UnitSprite>& out, std::uint64_t ambient_ms,
                           const render::Scene* scene, const sim::World& world,
                           std::uint8_t cam_rot);
    struct ActiveCombatVfx {
        sim::CombatVfxEvent ev;
        std::uint64_t start_ms = 0;
        bool strikes_ship = false; ///< `sea_fight_` shows what the hits do
    };
    std::vector<ActiveCombatVfx> combat_vfx_;
    Fallen fallen_;
    SeaFight sea_fight_;
    void ensure_combat_vfx_sprites();
    void append_combat_vfx(std::vector<render::UnitSprite>& out, std::uint64_t ambient_ms,
                           const render::Scene* scene, const sim::World* world,
                           std::uint8_t cam_rot);
    struct InterpTrack {
        std::pair<float, float> prev{0.0f, 0.0f};
        std::pair<float, float> curr{0.0f, 0.0f};
        std::uint64_t start_ms = 0;
        std::uint64_t duration_ms = 100;
        double ema_dt_ms = 100.0;
        std::uint64_t last_seen_ms = 0;
        std::uint64_t last_sim_gen = 0;
    };
    struct ShipHeadingTrack {
        std::uint8_t shown_dir16 = 0;
        std::uint64_t last_turn_ms = 0;
        FigureAction shown_action = FigureAction::Idle;
        std::uint64_t action_hold_until_ms = 0;
    };
    struct ShipWakeTrack {
        float last_raw_x = 0.0f;
        float last_raw_y = 0.0f;
        float draw_x = 0.0f;
        float draw_y = 0.0f;
        float vx = 0.0f;
        float vy = 0.0f;
        double stale_s = 1.0;
        double stalled_s = 0.0;
    };
    std::uint64_t last_sim_gen_ = 0;
    std::uint8_t last_cam_rot_ = 0;
    std::uint64_t last_world_tick_ = 0;
    std::uint64_t last_tick_ms_ = 0;
    std::uint64_t last_ambient_ms_ = 0;
    double ticks_per_ms_ = 0.5;
    struct AmbientAnimal {
        std::uint32_t kind = 0;
        std::array<std::pair<float, float>, 4> pts{}; // verified walkable closed loop (world tiles)
        std::uint8_t count = 1;
        float speed = 0.65f;
        float idle_sec = 4.0f;
        float phase_sec = 0.0f;
        std::uint32_t seed = 0;
    };
    struct IslandWildlifeCache {
        sim::TileRect rect{};
        std::uint32_t climate = 0;
        std::uint32_t next_serial = 0;
        std::size_t building_count = 0;
        std::uint64_t last_check_tick = 0;
        const sim::Terrain* terrain = nullptr;
        std::uint64_t walk_writes = 0;       // sim::TileLayer::walk_writes() at the last check
        std::vector<std::uint64_t> stamps;   // and its walk_stamps(): which chunks to read again
        std::vector<std::uint8_t> ground;    // per tile: what it is to an animal
        bool reading = false;                // chunks of `ground` still wait to be read
        bool changed = false;                // and `ground` no longer fits the animals
        std::vector<AmbientAnimal> animals;
    };
    const IslandWildlifeCache& ensure_island_wildlife(const sim::World& world,
                                                      const sim::Island& isl);
    const sim::World* last_wildlife_world_ = nullptr;
    std::unordered_map<std::uint32_t, IslandWildlifeCache> wildlife_cache_;
    const sim::TypeRegistry* ground_types_ = nullptr; // ground_of_type_ was read from this one
    std::vector<std::uint8_t> ground_of_type_;        // by type id, 0xFF until asked for
    std::unordered_map<std::uint64_t, InterpTrack> interp_tracks_;
    std::unordered_map<std::uint64_t, ShipHeadingTrack> ship_headings_;
    std::unordered_map<std::uint64_t, ShipWakeTrack> ship_wakes_;
};

} // namespace anno::app
