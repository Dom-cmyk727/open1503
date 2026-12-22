// Included by main.cpp inside the soak tool's anonymous namespace.
#pragma once

#ifdef ANNO_SOAK_GPU
std::vector<std::pair<double, double>> collect_camera_targets(const sim::World& w) {
    std::vector<std::pair<double, double>> cities;
    for (const auto& isl : w.islands()) {
        if (!isl) continue;
        for (const auto& city : isl->cities) {
            if (!city) continue;
            double sx = 0.0, sy = 0.0;
            std::size_t n = 0;
            for (const auto& list : city->index.lists) {
                for (const auto& b : list.slots) {
                    if (b) {
                        sx += static_cast<double>(isl->rect().x0 + b->x);
                        sy += static_cast<double>(isl->rect().y0 + b->y);
                        ++n;
                    }
                }
            }
            if (n > 0) {
                cities.emplace_back(sx / static_cast<double>(n), sy / static_cast<double>(n));
            }
        }
    }
    std::vector<std::pair<double, double>> ships;
    for (const auto& slot : w.figures().list.slots) {
        if (slot && slot->nav.has_value()) {
            ships.emplace_back(static_cast<double>(slot->pos.x) / 256.0,
                               static_cast<double>(slot->pos.y) / 256.0);
            if (ships.size() >= 12u) break;
        }
    }
    // Interleave cities and active ships so GPU camera sweeps exercise both dense urban
    // buildings/carts and open-sea shipping/wakes/WYSIWYG picking continuously.
    std::vector<std::pair<double, double>> out;
    const std::size_t n = std::max(cities.size(), ships.size());
    for (std::size_t i = 0; i < n; ++i) {
        if (i < cities.size()) out.push_back(cities[i]);
        if (i < ships.size()) out.push_back(ships[i]);
    }
    return out;
}

struct GpuRenderClient {
    std::unique_ptr<render::gpu::GpuFrame> gpu;
    std::pair<render::gpu::Texture, render::gpu::TextureView> target;
    std::unique_ptr<render::FrameRenderer> frames;
    std::shared_ptr<const render::Scene> scene;
    std::vector<std::future<void>> sea_jobs;
    std::unique_ptr<app::ScenePicture> picture;
    std::unique_ptr<app::FigureLayer> figures;
    std::vector<app::SceneBuilding> prev_buildings;
    std::uint32_t w = 1280;
    std::uint32_t h = 720;
    std::size_t cam_idx = 0;
    std::uint8_t cam_rot = 0;
    std::size_t zoom_group = 2;
    std::uint64_t frame_num = 0;
    bool full_discovered = false;

    // Accumulated endurance metrics (bounded reservoir sample across arbitrary multi-hour runs)
    static constexpr std::size_t kMaxSamples = 200000u;
    std::vector<double> frame_ms_samples;
    double max_frame_ms = 0.0;
    double max_settled_frame_ms = 0.0; // excludes first 20 frames after init/resync rebuild
    std::uint64_t rebuild_frame_base = 0;
    std::uint64_t frames_over_16ms = 0;
    std::uint64_t frames_over_20ms = 0;
    std::uint64_t frames_over_33ms = 0;
    std::uint64_t frames_over_50ms = 0;
    std::uint64_t sync_decodes_total = 0;
    std::uint64_t missing_bodies_total = 0;
    std::uint64_t dup_decodes_total = 0;
    std::uint64_t max_fallback_age_ms = 0;
    std::uint64_t pick_probes = 0;
    std::uint64_t pick_hits = 0;
    std::uint64_t pick_phantom_failures = 0;
    std::uint64_t gpu_errors = 0;
    std::uint32_t peak_unit_layers = 0;
    std::uint32_t peak_chunk_layers = 0;
    std::size_t unit_atlas_grows = 0;
    std::size_t unit_atlas_evictions = 0;
    std::size_t unit_atlas_failed = 0;
    double unit_committed_mb = 0.0;
    double chunk_committed_mb = 0.0;

    bool production_limits = false;
    bool stagger_updates = false;
    std::uint32_t hot_cap = 0;
    std::uint64_t settled_frames = 0;
    std::uint64_t visible_bodies_total = 0, dropped_bodies_total = 0;
    std::uint64_t repeated_keys = 0, recovered_keys = 0, recovered_next = 0;
    std::uint64_t expired_keys = 0, max_gap_frames = 0;
    std::uint64_t omitted_shadows = 0, omitted_decorations = 0;
    std::uint64_t proxy_hits = 0, fallback_hits = 0;
    std::uint64_t rebuilds = 0;
    double max_rebuild_ms = 0.0;

#include "pick_probe.hpp"

    // Profiling deliberately uses wall time through submission. No queue waits,
    // timestamp readbacks or per-frame logging on the peer pump.
    using Clock = std::chrono::steady_clock;
    enum Stage : std::size_t {
        Buildings, Discovery, Targets, Camera, Snapshot, Figures, Render, Pick,
        Chunks, Sea, Sync, Residency, Transfer, Compute, CpuReplay, Sprites,
        Decode, Atlas, Encode, Finish, Scope, Submit, StageCount
    };
    static constexpr std::array<const char*, StageCount> stage_names{
        "buildings", "discover", "targets", "camera", "snapshot", "figures", "render", "pick",
        "chunks", "sea", "sync", "residency", "upload", "compute", "cpu_replay", "sprites",
        "decode", "atlas", "encode", "finish", "scope", "submit"
    };
    using Times = std::array<double, StageCount>;
    struct Event {
        Times ms{};
        double total = 0;
        std::uint64_t frame = 0, turn = 0, since_rebuild = 0;
        std::size_t zoom = 0, mask = 0, figures = 0, deltas = 0;
        std::size_t missing = 0, fallback = 0, overruns = 0, omitted = 0;
        std::uint64_t static_bytes = 0, hot_bytes = 0;
        int x = 0, y = 0;
    };
    // Small sorted lists keep startup/recovery spikes separate from steady-state ones.
    template<std::size_t N>
    static void keep_slowest(std::array<Event, N>& top, const Event& event) {
        if (event.total <= top.back().total) return;
        std::size_t at = N - 1;
        while (at > 0 && top[at - 1].total < event.total) {
            top[at] = top[at - 1];
            --at;
        }
        top[at] = event;
    }
    std::array<Event, 8> slowest{};
    std::array<Event, 3> coldest{};
    std::uint64_t over_budget_run = 0, longest_over_budget = 0;
    double excess_ms = 0;
    Times stage_sum{}, stage_max{}, slow_stage_sum{};

    // Algorithm R. 'seen' counts only eligible observations, including this one.
    std::mt19937_64 sample_rng{0x1503BEEF12345678ULL};
    void sample(std::vector<double>& values, std::size_t limit, std::uint64_t seen, double ms) {
        if (values.size() < limit) {
            values.push_back(ms);
            return;
        }
        const auto i = std::uniform_int_distribution<std::uint64_t>(0, seen - 1)(sample_rng);
        if (i < limit) values[static_cast<std::size_t>(i)] = ms;
    }

    struct Group {
        std::uint64_t count = 0, slow = 0, cpu_frames = 0, overrun_frames = 0;
        double sum = 0, peak = 0, excess = 0;
        std::vector<double> samples;
    };
    // Masks reflect work actually scheduled. A probe may find no eligible target.
    static constexpr std::array<const char*, 8> labels{
        "pan", "build", "jump", "build+jump", "pick", "build+pick", "jump+pick", "build+jump+pick"
    };
    std::array<Group, 8> phases{};
    std::array<Group, 3> jumps_by_zoom{};
    Group cpu_fallback_frames, no_fallback_frames;
    std::uint64_t budget_overruns = 0, uploaded_chunks = 0, gpu_builds = 0, cpu_fallbacks = 0;
    std::uint64_t static_upload_bytes = 0, largest_static_upload = 0;
    std::uint64_t hot_uploads = 0, hot_upload_bytes = 0, hot_copy_bytes = 0, static_copy_bytes = 0;
    std::uint64_t incomplete_frames = 0, uncovered_frames = 0, uncovered_px = 0;
    void record_group(Group& group, const Event& event) {
        ++group.count;
        group.sum += event.total;
        group.peak = std::max(group.peak, event.total);
        if (event.total > 16.67) {
            ++group.slow;
            group.excess += event.total - 16.67;
        }
        if (event.fallback) ++group.cpu_frames;
        if (event.overruns) ++group.overrun_frames;
        sample(group.samples, 8192u, group.count, event.total);
    }

    void record(Event& event, const render::gpu::GpuStats& rs) {
        visible_bodies_total += rs.unit_bodies_visible;
        dropped_bodies_total += rs.unit_bodies_omitted;
        repeated_keys += rs.unit_body_keys_repeated;
        recovered_keys += rs.unit_body_keys_recovered;
        recovered_next += rs.unit_body_keys_recovered_next;
        expired_keys += rs.unit_body_keys_expired;
        max_gap_frames = std::max<std::uint64_t>(max_gap_frames, rs.unit_body_max_gap_frames);
        omitted_shadows += rs.unit_shadows_omitted;
        omitted_decorations += rs.unit_decorations_omitted;
        budget_overruns += rs.cb_budget_overruns;
        uploaded_chunks += rs.chunks_uploaded;
        gpu_builds += rs.gpu_built_chunks;
        cpu_fallbacks += rs.chunks_cpu_fallback;
        static_upload_bytes += rs.cb_upload_bytes;
        largest_static_upload = std::max(largest_static_upload, rs.cb_max_single_upload_bytes);
        static_copy_bytes = rs.chunk_atlas_copied_bytes_total;
        hot_copy_bytes = rs.unit_atlas_copied_bytes_total;
        hot_uploads += rs.unit_atlas_uploads;
        hot_upload_bytes += rs.unit_atlas_bytes;
        if (rs.chunks_not_on_gpu) ++incomplete_frames;
        if (rs.open_sea_px) ++uncovered_frames;
        uncovered_px += rs.open_sea_px;

        event.ms[Chunks] = rs.chunks_ms;
        event.ms[Sea] = rs.sea_ms;
        event.ms[Sync] = rs.chunk_sync_ms;
        event.ms[Residency] = rs.sync_cb_res_ms;
        event.ms[Transfer] = rs.sync_cb_upload_ms;
        event.ms[Compute] = rs.sync_cb_encode_ms;
        event.ms[CpuReplay] = rs.sync_cb_fallback_ms;
        event.ms[Sprites] = rs.sprites_ms;
        event.ms[Decode] = rs.decode_ms;
        event.ms[Atlas] = rs.atlas_ms;
        event.ms[Encode] = rs.encode_ms;
        event.ms[Finish] = rs.finish_ms;
        event.ms[Scope] = rs.scope_ms;
        event.ms[Submit] = rs.queue_ms;
        event.missing = rs.chunks_not_on_gpu;
        event.fallback = rs.chunks_cpu_fallback;
        event.overruns = rs.cb_budget_overruns;
        event.omitted = rs.unit_bodies_omitted;
        event.static_bytes = rs.cb_upload_bytes;
        event.hot_bytes = rs.unit_atlas_bytes;

        max_frame_ms = std::max(max_frame_ms, event.total);
        if (event.since_rebuild <= 20u) {
            over_budget_run = 0;
            keep_slowest(coldest, event);
            return;
        }
        ++settled_frames;
        max_settled_frame_ms = std::max(max_settled_frame_ms, event.total);
        if (event.total > 16.67) {
            ++frames_over_16ms;
            longest_over_budget = std::max(longest_over_budget, ++over_budget_run);
            excess_ms += event.total - 16.67;
        } else {
            over_budget_run = 0;
        }
        if (event.total > 20.0) ++frames_over_20ms;
        if (event.total > 33.33) ++frames_over_33ms;
        if (event.total > 50.0) ++frames_over_50ms;
        sample(frame_ms_samples, kMaxSamples, settled_frames, event.total);
        keep_slowest(slowest, event);
        record_group(phases[event.mask], event);
        if (event.mask & 2u) record_group(jumps_by_zoom[event.zoom], event);
        record_group(event.fallback ? cpu_fallback_frames : no_fallback_frames, event);
        for (std::size_t i = 0; i < StageCount; ++i) {
            stage_sum[i] += event.ms[i];
            stage_max[i] = std::max(stage_max[i], event.ms[i]);
            if (event.total > 16.67) slow_stage_sum[i] += event.ms[i];
        }
    }

    std::uint64_t invalid_art_skips = 0, fallback_exits = 0;
    std::uint64_t max_fallback_wall_ms = 0, max_completed_age_ms = 0;

    [[nodiscard]] std::string diagnostics() const {
        std::ostringstream out;
        out << std::fixed << std::setprecision(3);
        out << "  offscreen=" << w << "x" << h << " GpuList Original timing=cpu_wall_ms"
            << " budgets=" << (production_limits ? "app" : "interactive")
            << " hot_cap=" << hot_cap << " build_phase=" << (stagger_updates ? 2 : 0)
            << " settled=" << settled_frames << " samples=" << frame_ms_samples.size()
            << " excess_ms=" << excess_ms << " longest_over16.67=" << longest_over_budget
            << " excluded_first20=" << frame_num - settled_frames
            << " rebuilds_incl_init=" << rebuilds << " rebuild_max_ms=" << max_rebuild_ms;
        out << "\n  all_frames bodies_visible=" << visible_bodies_total << " (pre_occlusion)"
            << " omitted=" << dropped_bodies_total << " repeated_keys=" << repeated_keys
            << " recovered=" << recovered_keys << " recovered_next=" << recovered_next
            << " expired=" << expired_keys << " longest_gap_frames=" << max_gap_frames
            << " omitted_shadows=" << omitted_shadows << " omitted_decor=" << omitted_decorations;
        out << "\n  figures proxy=" << proxy_hits << " fallback=" << fallback_hits
            << " invalid_art_skips=" << invalid_art_skips << " fallback_exits=" << fallback_exits
            << " max_completed_age_ms=" << max_completed_age_ms
            << " max_fallback_wall_ms=" << max_fallback_wall_ms << " " << pick_diagnostics();
        out << "\n  all_frames chunks_uploaded=" << uploaded_chunks << " gpu_built=" << gpu_builds
            << " cpu_fallback=" << cpu_fallbacks << " budget_overruns=" << budget_overruns
            << " incomplete_frames=" << incomplete_frames << " uncovered_frames=" << uncovered_frames
            << " uncovered_px=" << uncovered_px << " static_upload_B=" << static_upload_bytes
            << " max_single_static_B=" << largest_static_upload << " static_copy_B=" << static_copy_bytes
            << " unit_uploads=" << hot_uploads << " unit_upload_B=" << hot_upload_bytes
            << " hot_copy_B=" << hot_copy_bytes;

        const auto group_line = [&out](std::string_view name, const Group& group) {
            if (!group.count) return;
            auto values = group.samples;
            const auto idx = static_cast<std::size_t>(0.99 * static_cast<double>(values.size() - 1));
            std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(idx),
                             values.end());
            out << "\n  settled " << name << " n=" << group.count << " samples=" << values.size()
                << " mean=" << group.sum / static_cast<double>(group.count)
                << " p99=" << values[idx] << " max=" << group.peak << " over16.67=" << group.slow
                << " excess_ms=" << group.excess
                << " cpu_fallback_frames=" << group.cpu_frames
                << " overrun_frames=" << group.overrun_frames;
        };
        std::array<std::size_t, 8> order{0, 1, 2, 3, 4, 5, 6, 7};
        std::stable_sort(order.begin(), order.end(), [&](auto i, auto j) {
            return phases[i].excess > phases[j].excess;
        });
        for (auto i : order) group_line(labels[i], phases[i]);
        for (std::size_t i = 0; i < jumps_by_zoom.size(); ++i) {
            group_line("jump_zoom" + std::to_string(i), jumps_by_zoom[i]);
        }
        group_line("cpu_fallback", cpu_fallback_frames);
        group_line("no_cpu_fallback", no_fallback_frames);
        if (settled_frames) {
            out << "\n  settled stage_ms=mean/over16.67_mean/max (chunks onward nested in render)";
            for (std::size_t i = 0; i < StageCount; ++i) {
                out << ' ' << stage_names[i] << '=' << stage_sum[i] / static_cast<double>(settled_frames)
                    << '/';
                if (frames_over_16ms) out << slow_stage_sum[i] / static_cast<double>(frames_over_16ms);
                else out << '-';
                out << '/' << stage_max[i];
            }
        }
        const auto event_line = [&out](const char* kind, const Event& e) {
            if (!e.frame) return;
            out << "\n  " << kind << " frame=" << e.frame << " turn=" << e.turn
                << " since_rebuild=" << e.since_rebuild << ' ' << labels[e.mask]
                << " zoom=" << e.zoom << " xy=" << e.x << ',' << e.y
                << " figs=" << e.figures << " deltas=" << e.deltas << " missing_chunks=" << e.missing
                << " cpu_fallback=" << e.fallback << " overruns=" << e.overruns
                << " static_B=" << e.static_bytes << " unit_B=" << e.hot_bytes
                << " omitted=" << e.omitted << " total_ms=" << e.total;
            for (std::size_t i = 0; i < StageCount; ++i) {
                if (e.ms[i] >= 0.001) out << ' ' << stage_names[i] << '=' << e.ms[i];
            }
        };
        for (const Event& e : slowest) event_line("top_settled", e);
        for (const Event& e : coldest) event_line("top_first20", e);
        return out.str();
    }

    bool init(const render::gpu::Context& ctx, const fs::path& game_dir,
              std::span<const app::PlacedIsland> placed, const sim::World& world,
              std::uint32_t width, std::uint32_t height, std::uint32_t atlas_cap) {
        w = width;
        h = height;
        render::gpu::GpuLimits lim = render::gpu::GpuLimits::interactive();
        lim.atlas_upload_bytes_per_frame = 2ULL * 1024u * 1024u;
        hot_cap = atlas_cap;
        lim.max_hot_atlas_layers = atlas_cap;
        if (production_limits) {
            // Match the viewer's admission, fade and plane budgets only. Keep
            // GpuList and Original water identical for the two offscreen modes.
            lim.uploads_per_frame = 32;
            lim.upload_budget_ms = 3.0;
            lim.gpu_chunks_per_frame = 4;
            lim.prefetch_per_frame = 2;
            lim.prefetch_budget_ms = 0.75;
            lim.chunk_fade_ms = 0;
            lim.idle_plane_budget_mb = ctx.adapter_type == WGPUAdapterType_DiscreteGPU ? 1024u : 256u;
            lim.prewarm_chunks = render::gpu::prewarm_plan(
                static_cast<int>(w), static_cast<int>(h), lim.idle_plane_budget_mb).chunks;
        }
        frame_ms_samples.reserve(kMaxSamples);
        auto made = render::gpu::GpuFrame::create(ctx, WGPUTextureFormat_RGBA8Unorm, lim);
        if (!made) {
            std::fprintf(stderr, "mp-soak: GpuFrame::create failed: %s\n", made.error().c_str());
            return false;
        }
        gpu = std::move(made).value();
        target = gpu->offscreen_target(w, h);
        if (!target.first || !target.second) {
            std::fprintf(stderr, "mp-soak: offscreen target creation failed\n");
            return false;
        }
        figures = std::make_unique<app::FigureLayer>(game_dir);
        figures->set_async_only(true);
        return rebuild_for_world(game_dir, placed, world);
    }

    bool rebuild_for_world(const fs::path& game_dir, std::span<const app::PlacedIsland> placed,
                           const sim::World& world) {
        const auto start = Clock::now();
        auto buildings = app::play_buildings(world, true);
        app::sort_buildings(buildings);
        app::SceneObjects objs;
        objs.buildings = buildings;
        auto loaded = app::load_placed_scene(game_dir, "mp_soak", placed, &objs);
        if (!loaded) {
            std::fprintf(stderr, "mp-soak: load_placed_scene failed: %s\n", loaded.error().c_str());
            return false;
        }
        scene = std::move(loaded.value().scene);
        // The shipping client warms the three sea groups on scene changes.
        // Own the jobs here so their scene lifetimes cannot exceed the run.
        if (production_limits) {
            sea_jobs.clear();
            gpu->warm_zoom_targets(w, h);
            for (std::size_t g = 0; g < scene->levels().size(); ++g) {
                sea_jobs.emplace_back(std::async(std::launch::async,
                    [s = scene, g] { (void)s->sea(g); }));
            }
        }
        picture = std::make_unique<app::ScenePicture>(
            scene, buildings, std::vector<app::SceneTileObject>{},
            std::function<bool(std::uint16_t)>{}, std::function<bool(std::uint16_t)>{}, 1);
        prev_buildings = std::move(buildings);
        frames = std::make_unique<render::FrameRenderer>(2, false);
        frames->chunk_builder = render::ChunkBuilder::GpuList;
        gpu->reset_chunks();
        figures->clear_ambient_cache();
        full_discovered = false;
        rebuild_frame_base = frame_num;
        ++rebuilds;
        max_rebuild_ms = std::max(max_rebuild_ms,
            std::chrono::duration<double, std::milli>(Clock::now() - start).count());
        return true;
    }

    void render_step(const sim::World& world, sim::PlayerId local_player, std::uint64_t now_ms,
                     std::uint64_t sim_gen) {
        if (!gpu || !scene || !frames || !figures) {
            return;
        }
        const auto t0 = std::chrono::steady_clock::now();
        ++frame_num;
        auto last = t0;
        Event event;
        event.frame = frame_num;
        event.turn = sim_gen;
        event.since_rebuild = frame_num - rebuild_frame_base;
        auto lap = [&last, &event](Stage stage) {
            const auto now = Clock::now();
            event.ms[stage] = std::chrono::duration<double, std::milli>(now - last).count();
            last = now;
        };

        // 15/25/10 share a factor of five. Phase two keeps the original
        // frequency while separating building work from jumps and picks.
        const bool update = picture && frame_num % 15u == (stagger_updates ? 2u : 0u);
        if (update) {
            auto cur = app::play_buildings(world, true);
            app::sort_buildings(cur);
            auto deltas = app::diff_sorted_buildings(prev_buildings, cur);
            event.deltas = deltas.size();
            if (!deltas.empty()) {
                auto batch = std::make_shared<app::BuildingBatch>();
                batch->turn = sim_gen;
                batch->deltas = std::move(deltas);
                std::vector<std::shared_ptr<const app::BuildingBatch>> one{batch};
                (void)picture->apply(one);
                prev_buildings = std::move(cur);
            }
            (void)picture->commit(*frames);
            scene = picture->scene();
        }
        lap(Buildings);

        if (!full_discovered) {
            full_discovered = figures->discover_world(world, 256u, true);
        } else {
            (void)figures->discover_world(world, 128u, false);
        }
        lap(Discovery);

        const auto targets = collect_camera_targets(world);
        lap(Targets);
        const bool jump = !targets.empty() && frame_num % 25u == 0u;
        double tx = static_cast<double>(world.settings().world_width) * 0.5;
        double ty = static_cast<double>(world.settings().world_height) * 0.5;
        if (!targets.empty()) {
            // Jump to a different city/ship every 25 frames, cycle zoom groups & slight pans continuously.
            if (jump) {
                cam_idx = (cam_idx + 1u) % targets.size();
                zoom_group = (frame_num / 25u) % 3u;
                // Hint next destination ahead of jump (Option A Tier-2).
                const auto& nxt = targets[(cam_idx + 1u) % targets.size()];
                figures->prewarm_region(world, {nxt.first - 120.0, nxt.second - 120.0,
                                                nxt.first + 120.0, nxt.second + 120.0});
            }
            const auto& cur_t = targets[cam_idx % targets.size()];
            tx = cur_t.first + std::sin(static_cast<double>(frame_num) * 0.15) * 10.0;
            ty = cur_t.second + std::cos(static_cast<double>(frame_num) * 0.11) * 10.0;
        }

        const double tw = scene->levels().tile_w(zoom_group);
        const double th = scene->levels().tile_h(zoom_group);
        const auto [cx, cy] = render::tile_screen(tx, ty, tw, th);
        const render::Rect view{static_cast<int>(std::lround(cx - static_cast<double>(w) * 0.5)),
                                static_cast<int>(std::lround(cy - static_cast<double>(h) * 0.5)),
                                static_cast<int>(w), static_cast<int>(h)};

        const std::array<double, 4> wb{tx - 96.0, ty - 96.0, tx + 96.0, ty + 96.0};
        figures->view_box = wb;
        lap(Camera);
        const auto figs = app::FigureLayer::snapshot_world(world, wb);
        lap(Snapshot);
        const auto sprites = figures->build_sprites(figs, std::nullopt, local_player, scene.get(),
                                                    now_ms, &world, 1.0f, sim_gen, cam_rot);

        lap(Figures);
        const auto fs = figures->last_stats();
        sync_decodes_total += fs.sync_decodes;
        missing_bodies_total += fs.missing_bodies;
        dup_decodes_total = std::max(dup_decodes_total, fs.bg_duplicate_decodes);
        max_fallback_age_ms = std::max(max_fallback_age_ms, fs.fallback_max_age_ms);
        proxy_hits += fs.proxy_hits;
        fallback_hits += fs.fallback_hits;
        invalid_art_skips += fs.invalid_art_skips;
        fallback_exits += fs.fallback_exits;
        max_completed_age_ms = std::max<std::uint64_t>(max_completed_age_ms, fs.fallback_completed_age_ms);
        max_fallback_wall_ms = std::max<std::uint64_t>(max_fallback_wall_ms, fs.fallback_wall_max_ms);

        last = Clock::now();
        const auto rs = gpu->render(*frames, scene, view, zoom_group, now_ms,
                                    render::WaterStyle::Original, target.second.get(), nullptr, {},
                                    sprites);
        lap(Render);
        const bool pick = frame_num % 10u == 0u;
        if (pick) {
            probe_picking(local_player, view, figs, rs);
            lap(Pick);
        }
        gpu_errors = gpu->errors();
        peak_unit_layers = std::max(peak_unit_layers, rs.unit_atlas_peak_layers);
        peak_chunk_layers = std::max(peak_chunk_layers, rs.chunk_atlas_peak_layers);
        unit_atlas_grows = rs.unit_atlas_grows_total;
        unit_atlas_evictions = rs.unit_atlas_evictions_total;
        unit_atlas_failed = rs.unit_atlas_failed_total;
        unit_committed_mb = rs.unit_atlas_committed_mb;
        chunk_committed_mb = rs.chunk_atlas_committed_mb;
        event.total = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        event.mask = (update ? 1u : 0u) | (jump ? 2u : 0u) | (pick ? 4u : 0u);
        event.figures = figs.size();
        event.zoom = zoom_group;
        event.x = view.x;
        event.y = view.y;
        record(event, rs);
    }
};
#endif
