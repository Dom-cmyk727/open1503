// Unified Singleplayer + Multiplayer Lockstep Game Session Driver for OPEN1503.
// Bridges sim::World, anno::net::MpSession, render::Scene / ScenePicture, FigureLayer, and anno::ui.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <anno/app/mission_text.hpp>
#include <anno/app/balance_rows.hpp>
#include <anno/app/building_delta.hpp>
#include <anno/app/figure_layer.hpp>
#include <anno/app/loader.hpp>
#include <anno/app/minimap.hpp>
#include <anno/app/play.hpp>
#include <anno/app/road_drag_ui.hpp>
#include <anno/app/scene_picture.hpp>
#include <anno/app/sim_pool.hpp>
#include <anno/app/statistics_telemetry.hpp>
#include <anno/app/status_bar.hpp>
#include <anno/app/status_icons.hpp>
#include <anno/app/territory_view.hpp>
#include <anno/app/ui_mock.hpp>
#include <anno/app/turn_clock.hpp>
#include <anno/formats/game_source.hpp>
#include <anno/formats/result.hpp>
#include <anno/net/lan_discovery.hpp>
#include <anno/net/session.hpp>
#include <anno/render/frame.hpp>
#include <anno/render/scene.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/hunting.hpp>
#include <anno/sim/production.hpp>
#include <anno/sim/reject.hpp>
#include <anno/sim/route_cache.hpp>
#include <anno/sim/wildlife.hpp>
#include <anno/sim/world.hpp>
#include <anno/sim/world_gen.hpp>
#include <anno/ui/state.hpp>

namespace anno::app {

/// Project the selected lodge's local storage, measured rate/efficiency, and city storage.
void populate_hunting_hud(ui::BuildingHudInfo& bi, const sim::Building& b,
                          const sim::BuildingType* bt, const sim::HuntProducts& mode,
                          const sim::HunterLodgeState* hl, bool enhanced,
                          const sim::CityStock* stock);

/// Owns an active game session (either Singleplayer or Lockstep Multiplayer), builds its render
/// Scene, advances simulation turns cleanly, handles save/load, and populates UI read-only views.
class GameSessionDriver {
  public:
    explicit GameSessionDriver(std::filesystem::path game_dir,
                               std::filesystem::path saves_dir = "saves");
    ~GameSessionDriver();
    GameSessionDriver(const GameSessionDriver&) = delete;
    GameSessionDriver& operator=(const GameSessionDriver&) = delete;

    [[nodiscard]] const std::filesystem::path& game_dir() const { return game_dir_; }
    [[nodiscard]] bool set_game_dir(std::filesystem::path new_dir);
    [[nodiscard]] const std::filesystem::path& saves_dir() const { return saves_dir_; }
    /// The campaign missions won so far.
    [[nodiscard]] const std::vector<std::string>& campaign_won() const { return campaign_won_; }
    [[nodiscard]] std::string edition_label() const;
    [[nodiscard]] std::vector<formats::ScenarioEntry> list_scenarios() const;

    // --- Session Lifecycle ---
    [[nodiscard]] formats::Result<bool, std::string>
    start_endless(const sim::EndlessGenParams& params, bool with_scene = true);

    /// Called again and again while start_endless() creates a world, which takes some seconds for a
    /// large one: it keeps the window alive and returns the time in the clock of pump(), with which
    /// the driver keeps the multiplayer session alive. Without it the driver only waits.
    void set_wait_hook(std::function<std::uint64_t()> hook) { wait_hook_ = std::move(hook); }

    /// To be called every frame with the world chosen in the setup screen (null: none is). Once the
    /// choice has rested for a moment its islands are built in the background, so that
    /// start_endless() finds them ready. In a multiplayer lobby the lobby's world is taken.
    void prepare_endless(const sim::EndlessGenParams* chosen, std::uint64_t now_ms);

    [[nodiscard]] formats::Result<bool, std::string>
    start_scenario(const std::filesystem::path& scenario_file, bool enhanced_rules,
                   bool with_scene = true, bool multiplayer = false,
                   std::uint32_t mp_human_seat_mask = 0, std::uint8_t ai_mode = 0,
                   bool ai_subsidy = false, bool any_side_road_access = false,
                   bool allow_golondrina = false,
                   std::uint8_t wildlife_density = sim::kWildlifeDensityFaithful,
                   const sim::GameplayRules& gameplay = {});

    [[nodiscard]] formats::Result<bool, std::string>
    load_save_file(const std::filesystem::path& save_path, bool with_scene = true);

    [[nodiscard]] formats::Result<std::filesystem::path, std::string>
    save_game_file(const std::string& slot_name) const;

    // --- Multiplayer Lifecycle ---
    [[nodiscard]] formats::Result<bool, std::string>
    host_multiplayer(std::uint16_t port, std::string player_name, const net::LobbyConfig& cfg,
                     bool advertise_lan = true, bool with_scene = true);

    [[nodiscard]] formats::Result<bool, std::string>
    join_multiplayer(const std::string& host_ip, std::uint16_t port, std::string player_name,
                     bool with_scene = true);

    void leave_multiplayer();
    void stop_world();

    // --- Per-Frame Pump ---
    /// Advances LAN discovery, MP networking, lockstep/SP turns, and refreshes scene when mutated.
    /// Returns true if the world or scene was newly created or resynced (caller should reset GPU).
    bool pump(std::uint64_t now_ms, std::string& out_notice);
    /// Runs the steps due until `until_ms`, when the next pump() is expected, on another thread
    /// while this one draws. pump() runs what is due without it, so the steps and their order are
    /// the same with and without. Until join_steps() or pump() nothing else of the driver, and no
    /// part of its world, may be touched.
    void step_ahead(std::uint64_t until_ms);
    void join_steps();
    void join_steps_nothrow() noexcept;
    /// Pumps lightweight MP UDP keepalives during modal OS window drag/resize loops (throttled).
    void pump_net_keepalive(std::uint64_t now_ms);

    // --- Commands & Controls ---
    bool submit_command(sim::Body body);
    void set_paused(bool paused);
    /// Single-player modal menu pause (e.g. In-Game Menu / Save-Load): halts SP sim stepping
    /// independently of explicit user Pause (`P`), and is ignored in multiplayer.
    void set_menu_paused(bool paused);
    void set_speed(std::uint32_t percent);
    /// Single-player only (dev and perf tooling): advances the world by `game_ms` of game time
    /// at once, AI included, then queues the scene update. False without a single-player world.
    bool fast_forward(std::uint64_t game_ms);
    /// Wall time of the last pump() spent advancing the world and in check_scene_dirty (ms).
    struct PumpTimes {
        double advance_ms = 0.0;
        double scene_ms = 0.0;
        int advances = 0;              // World::advance calls in the pump
        double advance_max_ms = 0.0;   // the slowest of them
        /// The slowest one's parts (ms): script, islands, events, figures, players (with the
        /// AI), the rest (sim::HostHooks::phase).
        std::array<double, 6> slowest_phases{};
    };
    [[nodiscard]] PumpTimes last_pump_times() const { return last_pump_times_; }

    // --- State Accessors ---
    [[nodiscard]] bool has_world() const { return world_.has_value(); }
    [[nodiscard]] bool is_multiplayer() const { return mp_ != nullptr; }
    [[nodiscard]] net::MpSession* mp_session() { return mp_.get(); }
    [[nodiscard]] const net::MpSession* mp_session() const { return mp_.get(); }
    [[nodiscard]] net::LanBrowser* lan_browser() { return lan_browser_.get(); }
    [[nodiscard]] const sim::World* world() const { return world_ ? &*world_ : nullptr; }
    [[nodiscard]] sim::World* world_mut() { return world_ ? &*world_ : nullptr; }
    [[nodiscard]] const sim::TypeRegistry* registry() const { return registry_.get(); }
    [[nodiscard]] sim::PlayerId local_player() const { return local_player_; }
    [[nodiscard]] bool is_paused() const;
    [[nodiscard]] std::uint32_t speed_percent() const;
    [[nodiscard]] bool has_sim_fault() const { return !sim_fault_.empty(); }
    [[nodiscard]] const std::string& sim_fault() const { return sim_fault_; }
    [[nodiscard]] bool wants_scene() const { return with_scene_; }
    [[nodiscard]] std::uint64_t sim_step_generation() const { return sim_step_gen_; }
    [[nodiscard]] float sim_interp_alpha(std::uint64_t now_ms) const;
    [[nodiscard]] std::shared_ptr<const render::Scene> scene() const {
        return picture_ ? picture_->scene() : scene_;
    }
    /// Grows with every order of the local player that took effect.
    [[nodiscard]] std::uint64_t own_commands_done() const { return own_commands_done_; }
    [[nodiscard]] std::uint64_t scene_generation() const { return scene_gen_; }
    /// Monotonic signature that changes only on world reload or real building add/remove/upgrade
    /// (never on crop growth, tree regrowth, or road-only tile ticks).
    [[nodiscard]] std::uint64_t building_generation() const {
        std::uint64_t h = scene_gen_ * 0x9E3779B97F4A7C15ULL;
        if (world_) {
            for (const auto& isl : world_->islands()) {
                if (isl.has_value()) {
                    h ^= (isl->cache.building_revision + 0x9E3779B97F4A7C15ULL + (h << 6) +
                          (h >> 2));
                }
            }
        }
        return h;
    }
    /// Monotonic signature covering building revisions PLUS tile object & ownership writes
    /// (Review #12: invalidates FieldDragCache on tile-only planting/clearing/growth mutations).
    [[nodiscard]] std::uint64_t tile_mutation_generation() const {
        std::uint64_t h = building_generation();
        if (world_) {
            for (const auto& isl : world_->islands()) {
                if (isl.has_value()) {
                    h ^= (isl->tiles.writes() + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2));
                    h ^= (isl->tiles.owner_writes() + 0xBF58476D1CE4E5B9ULL + (h << 6) + (h >> 2));
                }
            }
        }
        return h;
    }
    /// Commits any finished incremental per-island ScenePicture builds and invalidates only the
    /// affected chunks in `frames` (never destroys GpuFrame or reloads from disk).
    std::size_t commit_scene_updates(render::FrameRenderer& frames);
    /// Commits finished per-island ScenePicture builds (invalidating `frames_rot0` when non-null)
    /// and returns the indices of islands committed in this call.
    std::vector<std::size_t> commit_scene_updates_islands(render::FrameRenderer* frames_rot0);
    /// Test check: the incremental tile-object record equals a full scan of every tile, on the
    /// islands whose newest growth has had its turn (check_scene_dirty).
    [[nodiscard]] bool verify_tile_scan() const;
    /// Test hook: whether the territory view, refreshed with the owner arrays it reuses, equals one
    /// built from nothing.
    [[nodiscard]] bool verify_territory_cache() const;
    [[nodiscard]] sim::TileXY initial_camera_tile() const { return initial_camera_tile_; }
    [[nodiscard]] std::vector<LiveFigureSnapshot>
    figure_snapshots(std::optional<std::array<double, 4>> world_box = std::nullopt,
                     std::span<const sim::FigureId> keep_ids = {},
                     bool include_wildlife = true) const;
    [[nodiscard]] std::vector<StatusIconView> status_icon_views() const;
    [[nodiscard]] std::optional<sim::CityRef> own_city_at_tile(sim::TileXY tile) const;
    [[nodiscard]] std::optional<sim::BuildingId> building_at_tile(sim::TileXY tile) const;
    [[nodiscard]] std::optional<sim::CityRef> strict_own_city_at_tile(sim::TileXY tile) const;
    [[nodiscard]] bool tile_demolishable(sim::TileXY tile, bool allow_buildings) const;
    [[nodiscard]] std::optional<sim::TileRect>
    demolishable_building_footprint(sim::TileXY tile) const;
    [[nodiscard]] bool building_is_house(sim::BuildingId id) const;

    struct BuildPreviewResult {
        std::vector<sim::PlacementWire> records;
        std::vector<sim::PlacementWire> commit_records;
        std::vector<std::uint8_t> record_heights;
        std::optional<sim::CityRef> city;
        sim::Reject verdict = sim::Reject::None;
        std::size_t valid_count = 0;
        std::size_t affordable_count = 0;
        std::size_t paid_road_count = 0;
        bool is_road = false;
        bool snapped_in_place_upgrade = false;
        bool dry_soil = false;
        bool climate_mismatch = false;
        std::uint8_t resolved_rotation = 0;
        std::uint32_t action_radius = 0;
        std::uint32_t footprint_w = 1;
        std::uint32_t footprint_h = 1;
        /// Live 0..100% placement productivity for Farms, Plantations, Foresters, Pastures,
        /// Hunters, Fur Trappers, Fishermen & Whalers (nullopt for non-area buildings).
        std::optional<int> productivity_pct;
        /// Enhanced breakdown beside the placement productivity bar (usable / dry / pasture counts).
        std::string fertility_detail;
    };
    [[nodiscard]] BuildPreviewResult
    evaluate_build_preview(sim::TypeId type, sim::TileXY start, sim::TileXY end,
                           std::uint8_t rotation, RoadVariantDeck* road_deck = nullptr) const;
    /// Snaps ship right-click targets away from land / Kontor pier pilings into adjacent deep water.
    [[nodiscard]] sim::TileXY snap_ship_move_target(sim::TileXY clicked) const;
    /// If `ship` sits on/touching a newly founded Kontor footprint, returns an offshore tile 3 tiles clear.
    [[nodiscard]] std::optional<sim::TileXY>
    offshore_clearance_target(sim::FigureId ship, const sim::PlacementWire& kontor) const;
    struct FieldRectPreviewResult {
        struct RejectedCell {
            sim::TileXY tile;
            sim::Reject reason = sim::Reject::None;
            bool dry_soil = false;
            bool climate_mismatch = false;
        };
        FieldDragRect rect;
        std::optional<sim::CityRef> city;
        std::vector<sim::PlacementWire> valid_records;
        std::vector<RejectedCell> rejected_cells;
        sim::Reject first_refusal = sim::Reject::None;
        bool first_refusal_dry_soil = false;
        bool first_refusal_climate = false;
        std::uint32_t total_gold = 0;
        std::uint32_t total_tools = 0;
        std::uint32_t total_wood = 0;
        std::uint32_t total_bricks = 0;
        std::uint32_t total_marble = 0;
    };
    [[nodiscard]] FieldRectPreviewResult
    evaluate_field_rect_preview(sim::TypeId type, sim::TileXY start, sim::TileXY end,
                                std::uint8_t rotation, std::uint32_t max_side = 20u,
                                bool allow_overwrite = false) const;
    struct HouseDragPreviewResult {
        std::optional<sim::CityRef> city;
        std::vector<sim::PlacementWire> valid_records;
        std::vector<GhostBox> refused_boxes;
        sim::Reject first_refusal = sim::Reject::None;
        std::uint32_t total_gold = 0;
        std::uint32_t total_tools = 0;
        std::uint32_t total_wood = 0;
        std::uint32_t total_bricks = 0;
        std::uint32_t total_marble = 0;
    };
    [[nodiscard]] HouseDragPreviewResult
    evaluate_house_drag_preview(sim::TypeId type, sim::TileXY start, sim::TileXY end,
                                std::uint8_t rotation, std::uint32_t max_houses = 36u) const;
    /// Resolves the plantable field/forest TypeId for a Farm/SmallFarm/Forester (HEAD[0x28], or
    /// Potato 708 for SmallFarm 809); nullopt for non-field buildings.
    [[nodiscard]] std::optional<sim::TypeId>
    auto_plant_field_type(const sim::BuildingType& bt) const;
    /// Read-only auto-plant plan shared by F, the sheaf button, tooltips and diagnostics (S-01/S-02).
    struct AutoPlantPlan {
        std::optional<sim::CityRef> city;
        sim::TypeId primary_field_type{};
        bool is_forester = false;
        bool is_small_farm = false;
        std::vector<sim::PlacementWire> placements;
        std::int64_t total_gold = 0;
        std::size_t preserved_same_or_tree = 0;
        std::size_t preserved_other_crop = 0;
        std::size_t preserved_pasture = 0;
        std::size_t claimed = 0;
        std::size_t occupied = 0;
        std::size_t outside_ownership = 0;
        std::size_t dry_or_incompatible = 0;
        std::size_t insufficient_funds = 0;
        bool line_disabled = false;
        bool pending_command = false;
        std::string summary_reason;
        std::string tooltip;
    };
    [[nodiscard]] AutoPlantPlan plan_auto_plant_fields(sim::BuildingId building_id) const;
    /// Plants all valid, affordable field/forest tiles inside `building_id`'s working radius in
    /// one BuildCmd (matching HE "Felder bauen" / "Wald pflanzen"), skipping existing trees/crops.
    std::pair<std::size_t, std::string> auto_plant_fields_for(sim::BuildingId building_id);
    /// Shared localized goods/need display name (used by HUD, status bar, F2, and tooltips).
    [[nodiscard]] std::string good_name(sim::GoodsId g) const;
    /// Singleplayer sandbox test helper: sets local player gold >= `gold` and tops every own
    /// settlement's warehouse capacity & stocks up to `tons_each` tons of every resource.
    bool apply_sandbox_resources(std::int64_t gold = 10000000, std::uint32_t tons_each = 5000u);
    void set_sandbox_mode(bool on) { sandbox_mode_ = on; }
    [[nodiscard]] bool sandbox_mode() const { return sandbox_mode_; }
    struct FoundPreviewResult {
        sim::PlacementWire placement;
        sim::TileXY click_tile{0, 0};
        bool valid = false;
        bool takeover = false; ///< replaces the warehouse or main market of an enemy
        sim::Reject reject = sim::Reject::TerrainRefused;
        std::uint8_t resolved_rotation = 0;
        std::uint8_t height_byte = 32u;
        std::uint32_t footprint_w = 4;
        std::uint32_t footprint_h = 4;
    };
    [[nodiscard]] FoundPreviewResult
    evaluate_found_preview(sim::FigureId ship, sim::TileXY hover, std::uint8_t rotation) const;
    [[nodiscard]] std::vector<sim::PlacementWire>
    preview_build_placements(sim::TypeId type, sim::TileXY start, sim::TileXY end,
                             std::uint8_t rotation, std::size_t& out_valid_count,
                             std::optional<sim::CityRef>& out_city) const;

    // --- 1:1 History Edition HUD Data Views ---
    [[nodiscard]] std::vector<std::pair<sim::TypeId, bool>> construction_eligibility() const;
    [[nodiscard]] std::string unlock_hint(sim::TypeId type, bool short_label = false) const;
    [[nodiscard]] const TerritoryView& territory_view() const;
    [[nodiscard]] MinimapWorld build_minimap_world() const;
    [[nodiscard]] MinimapOwnerRule build_minimap_owner_rule() const;
    [[nodiscard]] std::vector<MapFigure> build_map_figures() const;
    [[nodiscard]] HudCounters build_he_hud_counters(const StatusPick& pick,
                                                    std::optional<sim::CityRef> focus_city) const;
    [[nodiscard]] std::optional<sim::CityRef> first_own_city() const;
    [[nodiscard]] std::optional<sim::TileXY>
    resolve_warehouse_dock(sim::BuildingId warehouse,
                           std::optional<sim::FigureId> ship = std::nullopt) const;
    void toggle_auto_freight(sim::FigureId ship);
    /// Smart Auto-Fill: inspects goods actually produced on the colony island, loads 50t of each,
    /// and unloads 50t at the player's main island (first Kontor / capital city).
    std::string smart_auto_fill_route(sim::FigureId ship);

    struct OreMarker {
        std::int32_t x = 0;
        std::int32_t y = 0;
        std::string label;
        std::uint8_t kind = 0; // 0 iron, 1 salt, 2 gold, 3 gems, 4 marble
    };
    [[nodiscard]] std::vector<OreMarker> discovered_ore_markers() const;

    struct SimNoticeItem {
        std::string text;
        bool is_error = false;
        std::uint16_t code = 0;
        std::uint32_t meta = 0;
        std::optional<sim::FigureId> focus_figure = std::nullopt;
        std::optional<sim::TileXY> focus_tile = std::nullopt;
    };
    [[nodiscard]] std::vector<SimNoticeItem> drain_sim_notices();
    [[nodiscard]] std::vector<sim::CombatVfxEvent> drain_combat_vfx();
    /// What the scenario's script wants shown; filled by drain_sim_notices.
    struct MissionEvent {
        std::string story;                 ///< a story text, else empty
        std::optional<sim::TileXY> camera; ///< the camera goes there
        std::uint32_t zoom = 0; ///< 1 far, 2 middle, 3 near, 0 as it is. None: the quest log opens
        std::filesystem::path movie{}; ///< a movie to play first
    };
    [[nodiscard]] std::vector<MissionEvent> drain_mission_events();

    /// Populates read-only UI view structs for `anno::ui::render_and_handle_ui`.
    [[nodiscard]] ui::GameHudView
    build_game_hud_view(std::optional<sim::FigureId> selected_ship, std::uint8_t camera_rot,
                        double fps, bool gpu_active, bool enhanced_water,
                        std::optional<sim::BuildingId> selected_building = std::nullopt,
                        std::optional<sim::TypeId> armed_build = std::nullopt,
                        bool demolish_armed = false, float cam_tx = 256.0f, float cam_ty = 256.0f,
                        float view_tiles_w = 40.0f, float view_tiles_h = 26.0f,
                        std::size_t selected_city_idx = 0, bool build_stats = false,
                        int stats_city_filter = -1, std::uint32_t stats_horizon_min = 5,
                        std::optional<sim::FigureId> selected_unit = std::nullopt) const;
    [[nodiscard]] const StatisticsTracker& statistics_tracker() const { return stats_tracker_; }
    [[nodiscard]] ui::MpHudView build_mp_hud_view() const;

    /// Forces a scene rebuild from the current `sim::World` buildings/tile objects.
    void reset_world_caches();
    bool rebuild_scene();

    /// End-to-end real Winsock2 UDP + real History Edition Endless World multiplayer self-test.
    [[nodiscard]] static std::pair<bool, std::string>
    run_mp_udp_self_test(const std::filesystem::path& game_dir);

  private:
    enum class MapOrigin : std::uint8_t { Endless = 0, Scenario = 1 };

    [[nodiscard]] formats::Result<net::ContentIdentity, std::string> compute_content_identity();
    [[nodiscard]] std::pair<std::uint64_t, std::uint64_t>
    compute_match_digests(const net::LobbyConfig& cfg) const;
    [[nodiscard]] formats::Result<bool, std::string>
    start_world_from_lobby(const net::LobbyConfig& cfg, const std::vector<net::LobbySeat>& seats,
                           std::uint8_t local_seat, bool with_scene,
                           bool preserve_scene_policy = false);
    /// Fast JIP metadata prep: populates island placement metadata without running World::create().
    [[nodiscard]] formats::Result<bool, std::string>
    prepare_jip_metadata_from_lobby(const net::LobbyConfig& cfg,
                                    const std::vector<net::LobbySeat>& seats);
    void wire_mp_callbacks(bool with_scene);
    void drain_async_snapshots();
    void drain_client_staged_snapshot(std::string& out_notice, bool& major_change);
    void flush_active_mp_turn();
    void cancel_async_snapshot();
    bool advance_checked(std::uint32_t ms, std::string& out_notice);
    void step_mp(std::uint64_t now_ms); ///< runs the steps due at `now_ms`
    void step_sp(std::uint64_t now_ms);
    /// Real time between two singleplayer steps.
    [[nodiscard]] std::uint32_t sp_period_ms() const {
        return sp_speed_ >= 400u ? 5u : sp_speed_ >= 200u ? 10u : 20u;
    }
    void settle_steps(std::string& out_notice); ///< tells the rest of the game what they did
    void step_worker_loop();
    // Persistent sim step worker (replaces per-frame std::async future allocations).
    std::mutex step_mu_;
    std::condition_variable step_wake_;
    std::condition_variable step_done_cv_;
    std::thread step_worker_;
    std::uint64_t step_until_ms_ = 0;
    bool step_busy_ = false;
    bool step_stop_ = false;
    std::exception_ptr step_err_;
    std::string step_notice_;
    bool stepped_ = false, turn_done_ = false; ///< since the last settle_steps()
    [[nodiscard]] sim::PlayerId player_for_seat(std::uint8_t seat) const;
    void rebuild_seat_player_map(bool authored_scenario);
    void refresh_initial_camera();
    void check_scene_dirty();
    /// Every tracked tile object, sorted; also restarts the per-chunk record below.
    [[nodiscard]] std::vector<SceneTileObject> collect_fast_tile_objects();
    /// The tile objects added and removed since the last call: re-reads only the chunks the sim
    /// wrote since (TileLayer::chunk_stamp), not every tile of the world.
    /// What changed on the islands marked in `look`; the others keep their changes for later.
    [[nodiscard]] std::vector<TileObjectDelta> tile_object_deltas(const std::vector<bool>& look);
    void scan_tile_chunk(std::size_t island, std::uint64_t chunk,
                         std::vector<SceneTileObject>& out) const;
    void rebuild_fast_type_masks();
    void seed_milestone_and_stage_baselines();
    void refresh_territory_cache() const;

    std::filesystem::path game_dir_;
    std::filesystem::path saves_dir_;
    std::vector<std::string> campaign_won_;
    std::optional<formats::GameSource> source_;
    /// In English and in German.
    std::array<std::map<std::uint32_t, std::string>, 2> building_names_;
    [[nodiscard]] const std::map<std::uint32_t, std::string>& building_names() const {
        return building_names_[ui::is_german() ? 1 : 0];
    }
    std::vector<std::pair<std::uint8_t, std::uint32_t>> catalog_entries_; // (category 0..7, TypeId)

    std::shared_ptr<const sim::TypeRegistry> registry_;
    std::optional<sim::World> world_;
    // Cached CoastIndex for resolve_warehouse_dock() so clicking [Apply & Start Route] never
    // rebuilds a 2008x2008 CoastIndex synchronously on the UI thread (eliminates ~330ms hitch).
    mutable sim::RouteCache dock_route_cache_;
    mutable const sim::World* dock_cache_world_ = nullptr;
    mutable std::uint64_t dock_cache_scene_gen_ = UINT64_MAX;
    // Lent to world_ before each advance: the AI pass's placement scans run on the pool in 8 row
    // bands, 7 helpers and the caller (results do not depend on it), and the phase hook times
    // the advance's parts for PumpTimes.
    SimPool sim_pool_{std::clamp<std::size_t>(std::thread::hardware_concurrency() / 2, 1, 7)};
    sim::HostHooks host_hooks_;
    std::array<std::chrono::steady_clock::time_point, 7> phase_at_{};
    sim::PlayerId local_player_{1};
    bool enhanced_rules_ = true;
    bool sandbox_mode_ = false;
    bool with_scene_ = true;
    std::function<std::uint64_t()> wait_hook_;
    // prepare_endless(): what the islands depend on, since when it is wanted, and the work on it
    using IslandChoice = std::array<std::uint32_t, 9>;
    std::optional<IslandChoice> islands_wanted_, islands_built_;
    std::uint64_t islands_wanted_since_ms_ = 0;
    std::atomic<bool> islands_stop_ = false;
    std::future<void> islands_job_;

    // Scene backing metadata for initial builds, incremental ScenePicture diffs & saves
    MapOrigin map_origin_ = MapOrigin::Endless;
    std::string map_name_;
    std::filesystem::path scenario_path_;
    std::vector<PlacedIsland> placed_islands_;
    std::vector<LinkTemplate> scenario_links_;
    std::shared_ptr<const render::Scene> scene_;
    std::unique_ptr<ScenePicture> picture_;
    std::vector<std::vector<SceneBuilding>> prev_island_buildings_;
    /// F3: per-island building_revision and owner_writes stamps last synced into ScenePicture.
    std::vector<std::uint64_t> seen_building_rev_;
    std::vector<std::uint64_t> seen_owner_writes_;
    std::uint64_t seen_discovery_hash_ = 0;
    std::uint64_t scene_dirty_checks_ = 0;
    struct TileScan {
        std::uint64_t seen = 0; // TileLayer::writes() at the last look
        std::vector<std::vector<SceneTileObject>> chunks; // per sim chunk, sorted
    };
    std::vector<TileScan> tile_scan_; // per island
    /// Per territory_cache_ island: TileLayer::owner_writes() when its owners were copied.
    mutable std::vector<std::uint64_t> territory_owner_stamp_;
    std::vector<std::uint8_t> building_type_mask_;
    std::vector<std::uint8_t> all_building_type_mask_;
    std::vector<std::uint8_t> tracked_type_mask_;
    /// Per type: sim::is_demolishable_tile_object (trees, crops, roads, walls, plazas), separating
    /// removable GELAENDE flora from permanent background decoration such as grass tufts.
    std::vector<std::uint8_t> demolishable_type_mask_;
    /// Per type: the phase bits the draw frame reads ((phase & 0x3F) >> HEAD[0x18]), so a
    /// growing field's sub-stage counter ticks do not dirty the scene.
    std::vector<std::uint8_t> drawn_phase_mask_;
    // An empty tile suppresses removed PROD2 scenery or demolishable GELAENDE flora (e.g. trees).
    // Non-removable GELAENDE decoration (e.g. grass) returns after a covering road goes away.
    struct Scenery {
        std::uint16_t type = 0;
        std::uint8_t rotation = 0, height = 0, phase = 0;
        bool removable = false;
        bool from_prod2 = false;
    };
    std::vector<std::vector<Scenery>> initial_scenery_;
    std::uint64_t batch_turn_ = 0;
    std::uint64_t scene_gen_ = 0;
    sim::TileXY initial_camera_tile_{256, 256};

    // Cached TerritoryView for 1:1 HE Minimap & StatusBar (only recomputed when dirty)
    mutable TerritoryView territory_cache_;
    mutable bool territory_dirty_ = true;

    // Singleplayer & multiplayer turn pacing (for render-frame position interpolation)
    bool sp_paused_ = false;
    bool sp_menu_paused_ = false;
    std::uint32_t sp_speed_ = 100;
    std::uint64_t sp_last_turn_ms_ = 0;
    std::uint32_t sp_pending_substeps_ = 0;
    std::uint32_t sp_pending_step_ms_ = 20u;
    std::uint32_t last_step_real_ms_ = 20u;
    PumpTimes pump_times_, last_pump_times_;
    std::uint64_t sim_step_gen_ = 0;

    // Presentation-only advisor milestone, shortage & rolling statistics trackers (never sim state)
    std::int64_t last_pop_milestone_ = 0;
    std::uint32_t last_stage_mask_ = 0;
    std::uint32_t last_highest_house_tier_ = 0;
    std::set<std::uint32_t> seen_unlocked_types_;
    std::uint64_t last_shortage_notice_sec_ = 0;
    std::string last_shortage_good_;
    struct AutoPlantCache {
        bool valid = false;
        sim::BuildingId building;
        std::uint64_t tile_writes = 0;
        std::uint64_t building_rev = 0;
        std::int64_t gold = 0;
        bool free_build = false;
        bool german = false;
        std::size_t pending_count = 0;
        AutoPlantPlan plan;
    };
    mutable AutoPlantCache auto_plant_cache_;
    /// The panel's ship and when it last had somewhere to go (build_game_hud_view).
    mutable std::pair<sim::FigureId, std::uint64_t> sailing_{};
    StatisticsTracker stats_tracker_;
    struct StatsHudCache {
        bool valid = false;
        std::uint64_t scene_gen = 0;
        std::uint64_t sim_tick = 0;
        std::uint64_t mutation_key = 0;
        std::size_t sample_count = 0;
        std::uint64_t last_sample_sec = 0;
        sim::PlayerId player{};
        int city_filter = -1;
        std::uint32_t horizon_min = 5u;
        bool german = false;
        ui::StatisticsHudView value;
    };
    mutable StatsHudCache stats_cache_;
    std::uint64_t stats_cmd_gen_ = 0;

    // Multiplayer session + LAN browser
    std::unique_ptr<net::MpSession> mp_;
    std::unique_ptr<net::LanBrowser> lan_browser_;
    bool mp_world_started_ = false;
    std::vector<sim::PlayerId> seat_to_player_;
    std::optional<net::LobbyConfig> pending_lobby_start_cfg_;
    std::vector<net::LobbySeat> pending_lobby_start_seats_;
    std::uint8_t pending_lobby_start_seat_ = 0;
    int pending_lobby_start_frames_ = 0; ///< until the notice about it is on the screen

    // Smooth MP substep pacing (executes 20ms substeps evenly across the 100ms turn window,
    // keeping snapshot capture strictly at turn boundaries).
    struct ActiveMpTurn {
        std::uint64_t turn = 0;
        std::uint32_t remaining_ms = 0;
        std::uint32_t substep_period_ms = 20u;
    };
    std::optional<ActiveMpTurn> mp_active_turn_;
    TurnClock mp_clock_;
    std::uint64_t last_mp_worker_tick_ms_ = 0;
    std::uint64_t last_net_keepalive_ms_ = 0;
    std::chrono::steady_clock::time_point last_step_mp_wall_{};
    std::uint64_t own_commands_done_ = 0;
    bool applied_commands_ = false; // since the scene last looked at the plants and roads
    std::chrono::steady_clock::time_point growth_shown_at_{};
    std::size_t growth_next_ = 0; // the island whose plants are looked at next
    mutable std::vector<std::string> own_ips_; // for the lobby
    mutable std::chrono::steady_clock::time_point own_ips_at_{};

    // Off-thread snapshot compression for non-blocking host JIP / auto-resync (F4: shared blob)
    struct PendingAsyncSnapReq {
        std::uint32_t peer_id = 0;
        bool is_jip = false;
        std::uint64_t capture_id = 0;
    };
    struct CompletedAsyncSnap {
        std::vector<PendingAsyncSnapReq> targets;
        std::uint64_t snap_turn = 0;
        std::uint64_t snap_hash = 0;
        std::shared_ptr<const std::vector<std::uint8_t>> compressed;
        std::string error;
    };
    std::vector<PendingAsyncSnapReq> pending_async_snap_reqs_;
    std::mutex async_snap_mu_;
    std::vector<CompletedAsyncSnap> completed_async_snaps_;
    std::future<void> async_snap_future_;
    bool async_snap_busy_ = false;

    // Off-thread client snapshot decompression + World::load + hash validation (N2 + F4)
    struct ClientStagedSnap {
        std::uint32_t snapshot_id = 0;
        std::uint64_t turn = 0;
        std::uint64_t expected_hash = 0;
        std::uint64_t loaded_hash = 0;
        bool is_jip = false;
        std::optional<sim::World> world;
        std::string error;
    };
    std::future<ClientStagedSnap> client_snap_future_;
    std::uint32_t client_snap_handle_ = 0;
    bool client_snap_busy_ = false;
    std::string sim_fault_;
    std::vector<SimNoticeItem> pending_driver_notices_;
    std::vector<sim::CombatVfxEvent> pending_combat_vfx_;
    std::vector<MissionEvent> pending_mission_events_;
    bool outcome_seen_ = false; ///< the movie after a won mission is played once
    std::vector<MissionTextEntry> quest_log_; ///< of the scenario being played
    void load_quest_log_texts();
    std::uint64_t last_naval_toast_tick_ = 0;
    std::chrono::steady_clock::time_point last_naval_toast_wall_{};
    std::chrono::steady_clock::time_point last_unlock_toast_wall_{};
    std::chrono::steady_clock::time_point last_shortage_notice_wall_{};
    std::map<std::uint64_t, std::uint64_t> last_fire_toast_tick_;
    std::map<std::uint64_t, std::uint64_t> last_ruin_toast_tick_;
    // Pending MP auto-plant tracker (Review #3): retains per-tile expected crop across buildings
    // and multiple ticks until authoritative apply, snapshot/resync, or safety expiry.
    struct PendingAutoPlant {
        sim::CityRef city;
        sim::BuildingId building;
        std::uint64_t submitted_tick = 0;
        std::uint32_t expected_type = 0;
        std::vector<sim::TileXY> tiles;
    };
    mutable std::vector<PendingAutoPlant> pending_auto_plants_;
    void prune_pending_auto_plants() const;
};

} // namespace anno::app
