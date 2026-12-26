// anno-mp-soak: 12-player late-game Huge-map multiplayer endurance, recovery & GPU stress harness.
// Drives real sim::World + real anno::net::MpSession peers over deterministic WAN chaos
// (SimNetwork), with active economies, shipping, AI, simultaneous camera movement / GPU /
// FigureLayer rendering, Join-In-Progress, disconnects + AI takeover + reconnects, pause/resume,
// forced desync -> snapshot auto-resync, and host kill -> deterministic host migration.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <cerrno>
#include <cstddef>
#include <iomanip>
#include <random>
#include <set>
#include <span>
#include <sstream>
#include <thread>
#include <tuple>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#undef near // names of ours, which these headers define as nothing
#undef far
#endif

#include <anno/app/building_delta.hpp>
#include <anno/app/figure_layer.hpp>
#include <anno/app/loader.hpp>
#include <anno/app/play.hpp>
#include <anno/app/scene_picture.hpp>
#include <anno/app/sim_pool.hpp>
#include <anno/formats/bytes.hpp>
#include <anno/formats/file.hpp>
#include <anno/net/protocol.hpp>
#include <anno/net/session.hpp>
#include <anno/net/transport.hpp>
#include <anno/render/frame.hpp>
#include <anno/render/iso.hpp>
#include <anno/render/scene.hpp>
#include <anno/sim/command.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/world.hpp>
#include <anno/sim/world_gen.hpp>
#include <anno/sim_load/original_registry.hpp>
#include <anno/sim_load/world_gen_load.hpp>

#ifdef ANNO_SOAK_GPU
#include <anno/render/gpu.hpp>
#endif
#include "seed_io.hpp"
#include "soak_transport.hpp"
#include "workload.hpp"
#include "../../sim/tests/world_access.hpp" // harness-only, single-field desync injection

namespace fs = std::filesystem;
using namespace anno;

namespace {

struct ProcessMemMb {
    double working_set_mb = 0.0;
    double private_mb = 0.0;
};

ProcessMemMb sample_process_mem() {
    ProcessMemMb m;
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(),
                             reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        m.working_set_mb = static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
        m.private_mb = static_cast<double>(pmc.PrivateUsage) / (1024.0 * 1024.0);
    }
#endif
    return m;
}

struct Options {
    fs::path game_dir;
    fs::path load_path;
    fs::path save_seed_path;
    fs::path csv_path;
    fs::path report_path;
    std::uint32_t players = 12;
    std::uint32_t human_peers = 12;
    std::uint32_t jip_reserve = 1; // seats held for mid-match JIP (still active AI from Turn 0)
    sim::GenMapSize map_size = sim::GenMapSize::Huge;
    std::uint32_t seed = 1503;
    std::uint32_t preage_mins = 15;
    std::uint64_t duration_sec = 60;
    std::uint64_t max_turns = 0; // 0 = run until duration_sec
    std::uint32_t sim_speed = 100;
    std::uint32_t gpu_clients = 1;
    std::uint32_t atlas_cap_layers = 0;  // 0 = default bounded cap (GPU client 1)
    std::uint32_t gpu2_atlas_cap = 0;    // 0 = same as atlas_cap_layers (GPU client 2 constrained test)
    std::uint32_t gpu_w = 1280;
    std::uint32_t gpu_h = 720;
    std::uint64_t chaos_every_turns = 120;
    std::uint64_t report_every_sec = 10;
    std::string wan_profile = "wan";
    std::uint64_t drain_sec = 120;
    bool no_chaos = false;
    bool economy = false;
    bool loopback = false;
    bool rotate_faults = false;
    bool pause_join = false;
    bool require_all_orders = false;
    bool production_limits = false;
    bool stagger_updates = false;
};

void print_usage() {
    std::fprintf(
        stderr,
        "usage: anno-mp-soak --game-dir <dir> [options]\n"
        "  --players <2..12>          Competing empires on map (default 12)\n"
        "  --human-peers <2..12>      Connected MpSession peers (default 12)\n"
        "  --jip-reserve <0..4>       Seats held as AI at start for JIP (default 1)\n"
        "  --map-size <small|medium|large|huge> (default huge)\n"
        "  --seed <u32>               Endless map seed (default 1503)\n"
        "  --preage-mins <N>          Pre-age world in sim minutes before soak (default 15)\n"
        "  --load <path>              Load .o153save or raw A3SV seed checkpoint\n"
        "  --save-seed <path>         Write an enhanced Endless .o153save checkpoint\n"
        "  --drain-sec <N>            Additional convergence deadline (default 120, 0=incomplete)\n"
        "  --loopback                 Wall-paced local UDP instead of simulated network\n"
        "  --economy                  Exercise settlement orders alongside ship orders\n"
        "  --rotate-faults            Vary disconnected and perturbed seats across cycles\n"
        "  --pause-join               Begin the reserved join while the host is paused\n"
        "  --require-all-orders       Require host echoes even for disconnected submitters\n"
        "  --production-limits        Match interactive GPU admission budgets\n"
        "  --stagger-updates          Separate building and figure refresh frames\n"
        "  --duration-sec <N>         Wall-clock soak duration in seconds (default 60; 28800=8h)\n"
        "  --max-turns <N>            Optional turn cap (0 = duration-driven)\n"
        "  --sim-speed <100|200>      Lockstep simulation speed percent (default 100)\n"
        "  --wan <lan|wan|harsh>      SimNetwork WAN profile (default wan)\n"
        "  --gpu-clients <0|1|2>      Attached real GPU + FigureLayer camera clients (default 1)\n"
        "  --atlas-cap-layers <N>     Optional constrained dynamic atlas layer cap (0=default)\n"
        "  --gpu2-atlas-cap <N>       Optional constrained atlas cap for 2nd GPU client (0=inherit)\n"
        "  --chaos-every-turns <N>    Turns between chaos/recovery injections (default 120)\n"
        "  --no-chaos                 Disable fault/recovery injections\n"
        "  --report-every-sec <N>     Checkpoint interval in seconds (default 10)\n"
        "  --csv <path>               Write time-series checkpoint CSV\n"
        "  --report-out <path>        Write final summary report\n");
}

bool parse_u64(const char* s, std::uint64_t& out) {
    if (!s || *s < '0' || *s > '9') {
        return false;
    }
    errno = 0;
    char* end = nullptr;
    const unsigned long long v = std::strtoull(s, &end, 10);
    if (errno == ERANGE || end == s || *end != '\0') {
        return false;
    }
    out = static_cast<std::uint64_t>(v);
    return true;
}

bool parse_args(int argc, char** argv, Options& opt) {
    if (const char* env_gd = std::getenv("ANNO1503_GAME_DIR");
        env_gd != nullptr && env_gd[0] != '\0') {
        opt.game_dir = env_gd;
    }
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        auto need_val = [&](const char* name) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "mp-soak: missing value for %s\n", name);
                return nullptr;
            }
            return argv[++i];
        };
        std::uint64_t tmp = 0;
        if (arg == "--help" || arg == "-h") {
            print_usage();
            std::exit(0);
        } else if (arg == "--game-dir") {
            const char* v = need_val("--game-dir");
            if (!v) return false;
            opt.game_dir = v;
        } else if (arg == "--load") {
            const char* v = need_val("--load");
            if (!v) return false;
            opt.load_path = v;
        } else if (arg == "--save-seed") {
            const char* v = need_val("--save-seed");
            if (!v) return false;
            opt.save_seed_path = v;
        } else if (arg == "--csv") {
            const char* v = need_val("--csv");
            if (!v) return false;
            opt.csv_path = v;
        } else if (arg == "--report-out") {
            const char* v = need_val("--report-out");
            if (!v) return false;
            opt.report_path = v;
        } else if (arg == "--players") {
            const char* v = need_val("--players");
            if (!v || !parse_u64(v, tmp) || tmp < 2 || tmp > 12) return false;
            opt.players = static_cast<std::uint32_t>(tmp);
        } else if (arg == "--human-peers") {
            const char* v = need_val("--human-peers");
            if (!v || !parse_u64(v, tmp) || tmp < 2 || tmp > 12) return false;
            opt.human_peers = static_cast<std::uint32_t>(tmp);
        } else if (arg == "--jip-reserve") {
            const char* v = need_val("--jip-reserve");
            if (!v || !parse_u64(v, tmp) || tmp > 4) return false;
            opt.jip_reserve = static_cast<std::uint32_t>(tmp);
        } else if (arg == "--map-size") {
            const char* v = need_val("--map-size");
            if (!v) return false;
            const std::string_view sv = v;
            if (sv == "small") opt.map_size = sim::GenMapSize::Small;
            else if (sv == "medium") opt.map_size = sim::GenMapSize::Medium;
            else if (sv == "large") opt.map_size = sim::GenMapSize::Large;
            else if (sv == "huge") opt.map_size = sim::GenMapSize::Huge;
            else return false;
        } else if (arg == "--seed") {
            const char* v = need_val("--seed");
            if (!v || !parse_u64(v, tmp)) return false;
            opt.seed = static_cast<std::uint32_t>(tmp);
        } else if (arg == "--preage-mins") {
            const char* v = need_val("--preage-mins");
            if (!v || !parse_u64(v, tmp)) return false;
            opt.preage_mins = static_cast<std::uint32_t>(tmp);
        } else if (arg == "--duration-sec") {
            const char* v = need_val("--duration-sec");
            if (!v || !parse_u64(v, tmp)) return false;
            opt.duration_sec = tmp;
        } else if (arg == "--max-turns") {
            const char* v = need_val("--max-turns");
            if (!v || !parse_u64(v, tmp)) return false;
            opt.max_turns = tmp;
        } else if (arg == "--sim-speed") {
            const char* v = need_val("--sim-speed");
            if (!v || !parse_u64(v, tmp) || (tmp != 100 && tmp != 200)) return false;
            opt.sim_speed = static_cast<std::uint32_t>(tmp);
        } else if (arg == "--wan") {
            const char* v = need_val("--wan");
            if (!v || (std::string_view(v) != "lan" && std::string_view(v) != "wan" &&
                       std::string_view(v) != "harsh")) return false;
            opt.wan_profile = v;
        } else if (arg == "--gpu-clients") {
            const char* v = need_val("--gpu-clients");
            if (!v || !parse_u64(v, tmp) || tmp > 2) return false;
            opt.gpu_clients = static_cast<std::uint32_t>(tmp);
        } else if (arg == "--atlas-cap-layers") {
            const char* v = need_val("--atlas-cap-layers");
            if (!v || !parse_u64(v, tmp)) return false;
            opt.atlas_cap_layers = static_cast<std::uint32_t>(tmp);
        } else if (arg == "--gpu2-atlas-cap") {
            const char* v = need_val("--gpu2-atlas-cap");
            if (!v || !parse_u64(v, tmp)) return false;
            opt.gpu2_atlas_cap = static_cast<std::uint32_t>(tmp);
        } else if (arg == "--chaos-every-turns") {
            const char* v = need_val("--chaos-every-turns");
            if (!v || !parse_u64(v, tmp) || tmp < 20) return false;
            opt.chaos_every_turns = tmp;
        } else if (arg == "--report-every-sec") {
            const char* v = need_val("--report-every-sec");
            if (!v || !parse_u64(v, tmp) || tmp == 0) return false;
            opt.report_every_sec = tmp;
        } else if (arg == "--drain-sec") {
            if (!parse_u64(need_val("--drain-sec"), opt.drain_sec)) return false;
        } else if (arg == "--loopback") {
            opt.loopback = true;
        } else if (arg == "--rotate-faults") {
            opt.rotate_faults = true;
        } else if (arg == "--pause-join") {
            opt.pause_join = true;
        } else if (arg == "--require-all-orders") {
            opt.require_all_orders = true;
        } else if (arg == "--economy") {
            opt.economy = true;
        } else if (arg == "--production-limits") {
            opt.production_limits = true;
        } else if (arg == "--stagger-updates") {
            opt.stagger_updates = true;
        } else if (arg == "--no-chaos") {
            opt.no_chaos = true;
        } else {
            std::fprintf(stderr, "mp-soak: unknown option '%s'\n", argv[i]);
            return false;
        }
    }
    if (opt.game_dir.empty()) {
        std::fprintf(stderr, "mp-soak: --game-dir (or ANNO1503_GAME_DIR) is required\n");
        return false;
    }
    if (!opt.duration_sec && !opt.max_turns) return false;
    if (opt.no_chaos) opt.jip_reserve = 0;
    if (opt.pause_join && !opt.jip_reserve) return false;
    if (opt.loopback) opt.wan_profile = "loopback";
    // Never truncate the input seed or mix a binary save and text diagnostics.
    std::vector<fs::path> paths;
    for (const auto& file : {opt.load_path, opt.save_seed_path, opt.csv_path, opt.report_path}) {
        if (file.empty()) continue;
        std::error_code ec;
        const auto key = fs::weakly_canonical(fs::absolute(file), ec);
        if (ec) return false;
        for (const auto& prev : paths) {
            if (prev == key || fs::equivalent(prev, key, ec)) {
                std::fprintf(stderr, "[mp-soak] input and output paths must be distinct\n");
                return false;
            }
        }
        paths.push_back(key);
    }
    opt.human_peers = std::min(opt.human_peers, opt.players);
    if (opt.jip_reserve >= opt.human_peers) {
        opt.jip_reserve = opt.human_peers > 2 ? 1u : 0u;
    }
    return true;
}

net::SimNetConditions wan_conditions(std::string_view profile) {
    if (profile == "lan") {
        return net::SimNetConditions{4, 2, 0, 0, 0};
    }
    if (profile == "harsh") {
        return net::SimNetConditions{80, 35, 30, 10, 30};
    }
    return net::SimNetConditions{55, 25, 15, 5, 20}; // realistic broadband WAN
}



struct WorldCounts {
    std::size_t cities = 0;
    std::size_t buildings = 0;
    std::size_t citizens = 0;
    std::size_t figures = 0;
    std::size_t ships = 0;
};

WorldCounts count_world(const sim::World& w) {
    WorldCounts c;
    for (const auto& isl : w.islands()) {
        if (!isl) continue;
        for (const auto& city : isl->cities) {
            if (!city) continue;
            ++c.cities;
            for (const auto& list : city->index.lists) {
                for (const auto& b : list.slots) {
                    if (!b) continue;
                    ++c.buildings;
                    if (const auto* h = std::get_if<sim::House>(&b->payload)) {
                        c.citizens += static_cast<std::size_t>(std::max(0, h->residents_64 / 64));
                    }
                }
            }
        }
    }
    for (const auto& slot : w.figures().list.slots) {
        if (!slot) continue;
        ++c.figures;
        if (slot->nav.has_value()) {
            ++c.ships;
        }
    }
    return c;
}

#ifdef ANNO_SOAK_GPU
#include "gpu_client.hpp"
#endif

struct AsyncHostSnapJob {
    std::uint32_t peer_id = 0;
    std::uint64_t capture_id = 0;
    std::uint64_t turn = 0;
    std::uint64_t hash = 0;
    bool is_jip = false;
    std::future<std::vector<std::uint8_t>> fut;
};

struct ClientSnapStage {
    std::uint32_t snapshot_id = 0;
    std::uint64_t turn = 0;
    std::uint64_t expected_hash = 0;
    std::uint64_t loaded_hash = 0;
    bool is_jip = false;
    std::optional<sim::World> world;
    std::string error;
};

struct SoakPeer {
    std::uint8_t initial_seat = 0;
    std::string name;
    bool active = false;
    bool joined_via_jip = false;
    bool pending_jip_activation = false;
    std::unique_ptr<net::MpSession> mp;
    std::optional<sim::World> world;
    std::uint64_t last_hash = 0;
    std::uint64_t last_hash_turn = 0;
    std::uint16_t last_hash_epoch = 0;
    std::uint16_t checked_epoch = 0;
    std::uint64_t checked_turn = 0, checked_snapshot = 0, unique_checks = 0;
    std::uint64_t verify_since_ms = 0, max_verify_gap_ms = 0, stale_windows = 0;
    bool stale = false;
    std::uint64_t economy_serial = 0, refused_submissions = 0;
    double last_service_s = 0, max_service_ms = 0, max_step_ms = 0, total_step_ms = 0;
    std::optional<double> outage_start_s;
    double max_outage_s = 0;
    std::uint64_t snapshots_committed = 0;
    std::uint64_t turns_executed = 0;
    std::uint64_t cmds_submitted = 0;
    std::string fault;

    // Async host snapshot queue & client snapshot loader
    std::vector<std::tuple<std::uint32_t, bool, std::uint64_t>> host_snap_reqs;
    std::optional<AsyncHostSnapJob> host_snap_job;
    std::optional<std::future<ClientSnapStage>> client_snap_fut;

#ifdef ANNO_SOAK_GPU
    std::unique_ptr<GpuRenderClient> gpu_client;
#endif
};

#include "completion.hpp"
#include "command_audit.hpp"

struct CommandStats {
    std::uint64_t applied = 0, rejected = 0;
};

bool apply_authoritative_turn(sim::World& w, const net::AuthoritativeTurn& turn,
                              std::string& out_fault, std::map<std::uint16_t, CommandStats>* stats) {
    for (const auto& se : turn.seat_events) {
        const sim::PlayerId pid{static_cast<std::uint32_t>(se.seat + 1u)};
        sim::SetAiTakeoverPayload p;
        p.player = pid;
        if (se.kind == net::SeatEventKind::ActivateHuman) {
            p.mode = 2u;
        } else if (se.kind == net::SeatEventKind::HostChanged) {
            p.mode = 3u;
        } else {
            p.ai_enabled = (se.kind == net::SeatEventKind::SetAiTakeover);
        }
        const auto res = w.apply(sim::Command{pid, sim::make_set_ai_takeover_cmd(p)});
        if (res.status != sim::Reject::None) {
            out_fault = "seat event rejected on seat " + std::to_string(se.seat);
            return false;
        }
    }
    for (const auto& entry : turn.entries) {
        const auto result = w.apply(entry.command);
        if (stats) {
            auto& counts = (*stats)[sim::wire_type(entry.command.body)];
            if (result.status == sim::Reject::None) ++counts.applied;
            else ++counts.rejected;
        }
    }
    if (!turn.paused && turn.step_ms > 0u) {
        std::uint32_t rem = turn.step_ms;
        while (rem > 0u) {
            const std::uint32_t sub = std::min<std::uint32_t>(rem, 20u);
            (void)w.advance(sub);
            if (w.faulted()) {
                out_fault = "world.advance faulted";
                return false;
            }
            rem -= sub;
        }
    }
    return true;
}

#ifdef ANNO_SOAK_GPU
double percentile(std::vector<double> v, double p) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const std::size_t idx =
        std::min(v.size() - 1u, static_cast<std::size_t>(std::floor(p * static_cast<double>(v.size() - 1u))));
    return v[idx];
}
#endif

} // namespace

int main(int argc, char** argv) {
    Options opt;
    if (!parse_args(argc, argv, opt)) {
        print_usage();
        return 2;
    }

    auto wall_start = std::chrono::steady_clock::now();
    auto wall_elapsed_s = [&]() {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - wall_start).count();
    };

    std::fprintf(stderr,
                 "[mp-soak] init: players=%u human_peers=%u jip_reserve=%u map=%u seed=%u "
                 "preage=%umin duration=%llus speed=%u%% wan=%s gpu_clients=%u\n",
                 opt.players, opt.human_peers, opt.jip_reserve,
                 static_cast<unsigned>(opt.map_size), opt.seed, opt.preage_mins,
                 static_cast<unsigned long long>(opt.duration_sec), opt.sim_speed,
                 opt.wan_profile.c_str(), opt.gpu_clients);

    // 1. Load or generate + pre-age the real 12-player Huge Endless world
    auto reg_res = sim_load::load_original_registry(opt.game_dir, sim_load::FigureEntries::Required);
    if (!reg_res.error.empty() || !reg_res.types) {
        std::fprintf(stderr, "[mp-soak] registry load failed: %s\n", reg_res.error.c_str());
        return 1;
    }
    const std::shared_ptr<const sim::TypeRegistry> registry = std::move(reg_res.types);

    sim::SimConfig mp_cfg;
    mp_cfg.host_player = sim::PlayerId{1};
    mp_cfg.multiplayer = true;
    const sim::Seams mp_seams = sim::enhanced_seams(mp_cfg);

    const std::uint32_t initial_humans = opt.human_peers - opt.jip_reserve;
    std::vector<std::uint8_t> init_save_bytes;
    std::vector<app::PlacedIsland> placed_islands;
    std::uint64_t map_digest = 0x150350A0ULL;

    if (!opt.load_path.empty()) {
        auto blob = mp_soak::load_seed_blob(opt.load_path);
        if (!blob) {
            std::fprintf(stderr, "[mp-soak] --load failed: %s\n", blob.error().c_str());
            return 1;
        }
        if (!blob.value().enhanced_rules) {
            std::fprintf(stderr, "[mp-soak] seed must use enhanced rules\n");
            return 1;
        }
        init_save_bytes = std::move(blob.value().sim_bytes);
        placed_islands = std::move(blob.value().placed_islands);
        auto check_w = sim::World::load(init_save_bytes, registry, mp_seams);
        if (!check_w) {
            std::fprintf(stderr, "[mp-soak] World::load failed: %s\n", check_w.error().c_str());
            return 1;
        }
        // A no-chaos control may fill seats which were reserved for AI in the seed.
        // Reconcile those seats before distributing a single identical starting blob.
        bool converted = false;
        auto& world = check_w.value();
        if (!world.config().multiplayer) {
            std::fprintf(stderr, "[mp-soak] seed is not a multiplayer world\n");
            return 1;
        }
        for (std::uint32_t i = 1; i <= opt.players; ++i) {
            const auto id = sim::PlayerId{i};
            const auto* player = world.players().find(id);
            if (!player || (player->kind != 8 && player->kind != 11 &&
                            player->kind != 12 && player->kind != 13)) {
                std::fprintf(stderr, "[mp-soak] seed has no competing player %u\n", i);
                return 1;
            }
            if (i <= initial_humans && (player->kind >= 12 || (player->flags_a0 & 0x80000000u))) {
                sim::SetAiTakeoverPayload payload;
                payload.player = id;
                payload.mode = 2;
                if (world.apply({id, sim::make_set_ai_takeover_cmd(payload)}).status != sim::Reject::None)
                    return 1;
                converted = true;
            }
        }
        if (converted) init_save_bytes = world.save();
        const auto wc = count_world(world);
        std::fprintf(stderr,
                     "[mp-soak] loaded seed '%s': %.2f MiB, cities=%zu bldgs=%zu pop=%zu "
                     "figs=%zu ships=%zu\n",
                     opt.load_path.string().c_str(),
                     static_cast<double>(init_save_bytes.size()) / (1024.0 * 1024.0), wc.cities,
                     wc.buildings, wc.citizens, wc.figures, wc.ships);
    } else {
        sim::EndlessGenParams gp;
        gp.seed = opt.seed;
        gp.player_count = opt.players;
        gp.human_count = initial_humans;
        gp.seat_is_ai.resize(opt.players, 1u);
        for (std::uint32_t i = 0; i < opt.players; ++i) {
            // Pre-age with AI driving ALL seats so every player builds cities & fleets, then
            // activate human seats via MP start / seat events.
            gp.seat_is_ai[i] = 1u;
        }
        gp.map_size = opt.map_size;
        gp.island_size = (opt.map_size == sim::GenMapSize::Huge) ? sim::GenIslandSize::Huge
                                                                 : sim::GenIslandSize::Medium;
        gp.island_density = (opt.map_size == sim::GenMapSize::Huge)
                                ? sim::GenIslandDensity::Many
                                : sim::GenIslandDensity::Normal;
        gp.resources = sim::GenResources::Plenty;
        gp.pirates = sim::GenPirates::Mild;
        gp.starting_gold = 60000;
        gp.enhanced_rules = true;
        gp.ai_mode = 1;
        gp.ai_subsidy = false;
        gp.multiplayer = true;

        auto gen = sim_load::create_endless_world(opt.game_dir, gp);
        if (!gen) {
            std::fprintf(stderr, "[mp-soak] create_endless_world failed: %s\n",
                         gen.error().c_str());
            return 1;
        }
        sim::World seed_world = std::move(gen.value().world);
        map_digest = gen.value().generated.layout_digest;
        for (const auto& [isl_num, tmpl_path] : gen.value().island_template_paths) {
            for (const auto& isl : seed_world.islands()) {
                if (isl && isl->index.v == isl_num) {
                    placed_islands.push_back(app::PlacedIsland{
                        isl_num, static_cast<std::int32_t>(isl->rect().x0),
                        static_cast<std::int32_t>(isl->rect().y0), tmpl_path});
                    break;
                }
            }
        }
        if (opt.preage_mins > 0) {
            const std::uint64_t target_ms = std::uint64_t{opt.preage_mins} * 60000u;
            std::fprintf(stderr, "[mp-soak] pre-aging %u-player world for %u sim minutes...\n",
                         opt.players, opt.preage_mins);
            for (std::uint64_t ms = 0; ms < target_ms; ms += 100u) {
                for (int sub = 0; sub < 5; ++sub) {
                    (void)seed_world.advance(20u);
                    if (seed_world.faulted()) {
                        std::fprintf(stderr, "[mp-soak] pre-age world faulted\n");
                        return 1;
                    }
                }
            }
        }
        // Switch initial human seats from AI -> human before capturing the Turn-0 multiplayer seed.
        for (std::uint32_t s = 0; s < initial_humans; ++s) {
            sim::SetAiTakeoverPayload p;
            p.player = sim::PlayerId{s + 1u};
            p.mode = 2u; // ActivateHuman
            if (seed_world.apply(sim::Command{sim::PlayerId{s + 1u},
                                             sim::make_set_ai_takeover_cmd(p)}).status != sim::Reject::None) {
                std::fprintf(stderr, "[mp-soak] seed activation failed on seat %u\n", s);
                return 1;
            }
        }
        init_save_bytes = seed_world.save();
        const auto wc = count_world(seed_world);
        std::fprintf(stderr,
                     "[mp-soak] seed ready (%.1fs): %.2f MiB, %ux%u tiles, cities=%zu bldgs=%zu "
                     "pop=%zu figs=%zu ships=%zu\n",
                     wall_elapsed_s(),
                     static_cast<double>(init_save_bytes.size()) / (1024.0 * 1024.0),
                     seed_world.settings().world_width, seed_world.settings().world_height,
                     wc.cities, wc.buildings, wc.citizens, wc.figures, wc.ships);
    }
    if (!opt.save_seed_path.empty() &&
        !mp_soak::write_o153_seed(opt.save_seed_path, init_save_bytes, placed_islands, "mp_soak")) {
        std::fprintf(stderr, "[mp-soak] failed writing %s\n", opt.save_seed_path.string().c_str());
        return 1;
    }

    // 2. Simulated WAN, or real wall-paced local sockets.
    mp_soak::SoakNetwork net_sim(0x150350A0ULL ^ opt.seed, wan_conditions(opt.wan_profile), opt.loopback);

    net::SessionTuning tuning;
    tuning.turn_interval_ms = 100;
    tuning.hash_every_turns = 10;
    tuning.host_timeout_ms = 2500;
    tuning.client_grace_ms = 6000;
    tuning.recovery_timeout_ms = 60000;
    tuning.max_turns_per_tick = 8;

    const net::ContentIdentity cid{registry->digest(), 0x1503A001ULL, net::kGameplayRevision,
                                   sim::kStateHashVersion, map_digest};

    app::SimPool hash_pool(2u);
    std::vector<std::unique_ptr<SoakPeer>> peers;
    peers.reserve(opt.human_peers);

    auto wire_peer_session = [&](SoakPeer& p, bool load_initial_world) {
        p.last_hash = p.last_hash_turn = p.last_hash_epoch = 0;
        p.pending_jip_activation = false;
        p.verify_since_ms = 0;
        p.stale = false;
        p.mp = std::make_unique<net::MpSession>(net_sim.create_endpoint(), tuning);
        p.mp->set_content_identity(cid);
        if (load_initial_world) {
            auto lw = sim::World::load(init_save_bytes, registry, mp_seams);
            if (!lw) {
                std::fprintf(stderr, "[mp-soak] peer %s load failed: %s\n", p.name.c_str(),
                             lw.error().c_str());
                std::exit(1);
            }
            p.world.emplace(std::move(lw).value());
            p.world->prepare_hash(hash_pool);
            p.last_hash = p.world->state_hash();
        }
        net::MpCallbacks cb;
        cb.capture_save = [raw = &p]() -> std::vector<std::uint8_t> {
            return raw->world ? raw->world->save() : std::vector<std::uint8_t>{};
        };
        cb.request_async_snapshot = [raw = &p](std::uint32_t peer_id, std::uint64_t, std::uint64_t,
                                               bool is_jip, std::uint64_t capture_id) {
            for (auto& existing : raw->host_snap_reqs) {
                if (std::get<0>(existing) == peer_id) {
                    existing = {peer_id, is_jip, capture_id};
                    return;
                }
            }
            raw->host_snap_reqs.emplace_back(peer_id, is_jip, capture_id);
        };
        cb.capture_hash_tree = [raw = &p, &hash_pool]() -> sim::HashTree {
            sim::HashTree ht;
            if (raw->world) {
                raw->world->prepare_hash(hash_pool);
                (void)raw->world->state_hash(ht, 3u);
            }
            return ht;
        };
        cb.on_chat = [raw = &p](const net::ChatMessage& msg) {
            if (raw->mp && raw->mp->is_host() && msg.sender_seat == 0xFF) {
                std::fprintf(stderr, "[mp-soak][sys] %s\n", msg.text.c_str());
            }
        };
        p.mp->set_callbacks(std::move(cb));
    };

    for (std::uint32_t i = 0; i < opt.human_peers; ++i) {
        auto p = std::make_unique<SoakPeer>();
        p->initial_seat = static_cast<std::uint8_t>(i);
        p->name = "Player" + std::to_string(i + 1u);
        p->active = (i < initial_humans);
        if (p->active) {
            wire_peer_session(*p, true);
        }
        peers.push_back(std::move(p));
    }

    net::LobbyConfig lcfg;
    lcfg.host_name = "OPEN1503-Soak";
    lcfg.map_mode = net::MapMode::GeneratedEndless;
    lcfg.map_seed = opt.seed;
    lcfg.max_players = static_cast<std::uint8_t>(opt.players);
    lcfg.map_size = static_cast<std::uint8_t>(opt.map_size);
    lcfg.enhanced_rules = true;
    lcfg.allow_jip = true;
    lcfg.ai_mode = 1;
    lcfg.ai_subsidy = false;

    if (auto hr = peers[0]->mp->host(opt.loopback ? 0u : 15030u, lcfg, peers[0]->name, false); !hr) {
        std::fprintf(stderr, "[mp-soak] host failed: %s\n", hr.error().c_str());
        return 1;
    }
    const net::Endpoint init_host_ep = peers[0]->mp->local_endpoint();
    for (std::uint32_t i = 1; i < initial_humans; ++i) {
        if (auto jr = peers[i]->mp->join(init_host_ep, peers[i]->name); !jr) {
            std::fprintf(stderr, "[mp-soak] join %s failed: %s\n", peers[i]->name.c_str(),
                         jr.error().c_str());
            return 1;
        }
    }

    std::uint64_t sim_now_ms = 1000;
    auto pump_lobby = [&](std::uint64_t ms) {
        for (std::uint64_t e = 0; e < ms; e += 20u) {
            if (opt.loopback) std::this_thread::sleep_for(std::chrono::milliseconds(20));
            sim_now_ms += 20u;
            net_sim.advance_to(sim_now_ms);
            for (auto& p : peers) {
                if (p->active && p->mp) {
                    p->mp->tick(sim_now_ms);
                }
            }
        }
    };
    pump_lobby(1200);
    for (std::uint32_t s = initial_humans; s < opt.players; ++s) {
        peers[0]->mp->set_seat_kind(static_cast<std::uint8_t>(s), net::SeatKind::Ai);
    }
    for (std::uint32_t i = 1; i < initial_humans; ++i) {
        peers[i]->mp->set_local_ready(true);
    }
    pump_lobby(800);
    if (auto sr = peers[0]->mp->start_game(); !sr) {
        std::fprintf(stderr, "[mp-soak] start_game failed: %s\n", sr.error().c_str());
        return 1;
    }
    pump_lobby(600);
    if (opt.sim_speed != 100u) {
        peers[0]->mp->request_speed(opt.sim_speed);
    }

    // 3. Optional real GPU + FigureLayer camera clients attached to live peers
    std::uint32_t attached = 0;
#ifdef ANNO_SOAK_GPU
    std::optional<render::gpu::Context> gpu_ctx;
    if (opt.gpu_clients > 0 && !placed_islands.empty()) {
        auto ctx_res = render::gpu::headless_context();
        if (ctx_res) {
            gpu_ctx.emplace(std::move(ctx_res).value());
            std::fprintf(stderr, "[mp-soak] GPU adapter: %s\n", gpu_ctx->name.c_str());
            // Prefer peer 1 (survives first host migration) and peer 2 (optional constrained VRAM cap)
            for (std::uint32_t g = 0; g < opt.gpu_clients && (g + 1u) < peers.size(); ++g) {
                SoakPeer& target_p = *peers[g + 1u];
                if (target_p.active && target_p.world) {
                    const std::uint32_t cap =
                        (g == 1u && opt.gpu2_atlas_cap > 0u) ? opt.gpu2_atlas_cap : opt.atlas_cap_layers;
                    auto gc = std::make_unique<GpuRenderClient>();
                    gc->production_limits = opt.production_limits;
                    gc->stagger_updates = opt.stagger_updates;
                    if (gc->init(*gpu_ctx, opt.game_dir, placed_islands, *target_p.world, opt.gpu_w,
                                 opt.gpu_h, cap)) {
                        target_p.gpu_client = std::move(gc);
                        ++attached;
                        std::fprintf(stderr,
                                     "[mp-soak] attached GPU + FigureLayer client to %s (atlas_cap=%u)\n",
                                     target_p.name.c_str(), cap);
                    }
                }
            }
        } else {
            std::fprintf(stderr, "[mp-soak] no GPU device (%s)\n",
                         ctx_res.error().c_str());
        }
    }
#endif
    if (attached != opt.gpu_clients) {
        std::fprintf(stderr, "MP_SOAK INCOMPLETE | attached GPU clients %u/%u\n", attached, opt.gpu_clients);
        if (!opt.report_path.empty()) {
            std::ofstream out(opt.report_path);
            out << "MP_SOAK INCOMPLETE | attached GPU clients " << attached << '/' << opt.gpu_clients << '\n';
            out.close();
            if (!out) return 1;
        }
        return 2;
    }

    // 4. Main endurance loop with scheduled chaos/recovery cycles and strict invariant checks
    std::ofstream csv_file;
    if (!opt.csv_path.empty()) {
        csv_file.open(opt.csv_path);
        if (!csv_file) {
            std::fprintf(stderr, "[mp-soak] failed to open CSV output\n");
            return 1;
        }
        csv_file << "wall_s,sim_turn,active_peers,cities,buildings,citizens,ships,"
                    "hash_checks,hash_mismatches,max_turn_lag,jip_ok,resync_ok,reconnect_ok,"
                    "migrations,rss_mb,private_mb,gpu_max_ms,gpu_unit_layers,gpu_unit_evict,"
                    "gpu_unit_fail,fig_sync_dec,fig_miss_body,fig_dup_dec,phase,barriers,"
                    "epoch,tick,figures,max_lead,oldest_unverified_ms,active_routes,workers\n";
    }

    auto find_host = [&]() -> SoakPeer* {
        for (auto& p : peers) {
            if (p->active && p->mp && p->mp->is_host() &&
                p->mp->phase() == net::SessionPhase::Playing) {
                return p.get();
            }
        }
        return nullptr;
    };

    std::uint64_t hash_checks_ok = 0;
    std::uint64_t hash_divergences_unresolved = 0;
    std::uint64_t max_turn_lag = 0;
    std::uint64_t jip_completed = 0;
    std::uint64_t resync_completed = 0;
    std::uint64_t reconnect_completed = 0;
    std::uint64_t pause_cycles = 0;
    std::uint64_t host_migrations_seen = 0;
    std::uint64_t max_recovery_ms = 0;
    double max_rss_mb = 0.0;
    double initial_rss_mb = sample_process_mem().working_set_mb;
    std::uint64_t next_chaos_turn = opt.chaos_every_turns;
    std::uint32_t chaos_stage = 0;

    // Pending recovery trackers
    std::optional<std::pair<std::size_t, std::uint64_t>> pending_rejoin; // (peer_idx, reconnect_at_ms)
    std::optional<std::uint64_t> unpause_at_ms;
    std::map<std::size_t, std::uint64_t> recovery_start_ms;
    std::uint64_t last_desync_peer_turn = 0;
    std::size_t desync_peer_idx = SIZE_MAX;

    const auto setup_seconds = wall_elapsed_s();
    wall_start = std::chrono::steady_clock::now();
    const auto network_origin_ms = sim_now_ms;
    std::uint64_t max_lead = 0, oldest_unverified_ms = 0;
    std::uint64_t snapshot_bytes = 0, stale_loads = 0;
    std::map<std::uint16_t, CommandStats> command_results;
    CommandAudit orders;
    Completion finish;
    double next_report_s = static_cast<double>(opt.report_every_sec);
    std::string fatal_error;
    std::uint64_t highest_turn = 0;
    std::uint64_t last_progress_turn = 0;
    double last_progress_wall_s = wall_elapsed_s();
    std::uint64_t no_host_since_sim_ms = 0;
    std::string last_host_name;
    std::uint64_t tick_iters = 0;

    while (fatal_error.empty() && !finish.done()) {
        const double now = wall_elapsed_s();
        if (!finish.started && ((opt.duration_sec && now >= static_cast<double>(opt.duration_sec)) ||
                                (opt.max_turns && highest_turn >= opt.max_turns))) {
            finish.begin(now, highest_turn, tuning.hash_every_turns);
            if (std::any_of(peers.begin(), peers.end(), [](const auto& p) { return !p->mp; })) {
                finish.waiting = "reserved seat never attempted JIP before cutoff";
                break;
            }
            std::fprintf(stderr, "[mp-soak] workload ended at %.3fs turn=%llu, convergence deadline +%llus\n",
                         now, static_cast<unsigned long long>(highest_turn),
                         static_cast<unsigned long long>(opt.drain_sec));
        }
        if (finish.started && now - finish.start_s >= static_cast<double>(opt.drain_sec)) break;
        ++tick_iters;
        if (opt.loopback) {
            const auto deadline = wall_start + std::chrono::milliseconds(sim_now_ms - network_origin_ms + 20u);
            std::this_thread::sleep_until(deadline);
            sim_now_ms = network_origin_ms + static_cast<std::uint64_t>(wall_elapsed_s() * 1000.0);
        } else {
            sim_now_ms += 20u;
        }
        net_sim.advance_to(sim_now_ms);

        // Execute scheduled reconnect if due (wait until a live host exists after migration)
        if (pending_rejoin && sim_now_ms >= pending_rejoin->second) {
            if (SoakPeer* host = find_host()) {
                const std::size_t idx = pending_rejoin->first;
                pending_rejoin.reset();
                SoakPeer& rp = *peers[idx];
                rp.world.reset();
                rp.host_snap_reqs.clear();
                rp.host_snap_job.reset();
                rp.client_snap_fut.reset();
                wire_peer_session(rp, false);
                rp.active = true;
                if (auto jr = rp.mp->join(host->mp->local_endpoint(), rp.name); jr) {
                    recovery_start_ms[idx] = sim_now_ms;
                    std::fprintf(stderr, "[mp-soak] t=%.1fs turn=%llu: %s reconnecting via JIP\n",
                                 wall_elapsed_s(), static_cast<unsigned long long>(highest_turn),
                                 rp.name.c_str());
                } else {
                    fatal_error = "reconnect failed on " + rp.name + ": " + jr.error();
                    break;
                }
            }
        }
        if (unpause_at_ms && sim_now_ms >= *unpause_at_ms) {
            if (SoakPeer* host = find_host()) {
                unpause_at_ms.reset();
                host->mp->request_pause(false);
                ++pause_cycles;
            }
        }

        // Pump every active peer: network -> async snapshots -> lockstep turns -> GPU camera step
        for (std::size_t pi = 0; pi < peers.size(); ++pi) {
            SoakPeer& p = *peers[pi];
            if (!p.active || !p.mp) {
                continue;
            }
            const double serviced = wall_elapsed_s();
            if (p.last_service_s > 0) p.max_service_ms =
                std::max(p.max_service_ms, (serviced - p.last_service_s) * 1000.0);
            p.last_service_s = serviced;
            p.mp->tick(sim_now_ms);
            if (p.mp->is_host() && p.mp->phase() == net::SessionPhase::Playing)
                orders.authority(*p.mp);
            if (p.mp->phase() != net::SessionPhase::Playing && !p.outage_start_s)
                p.outage_start_s = serviced;

            // Host off-thread snapshot compression pump
            if (p.host_snap_job) {
                if (p.host_snap_job->fut.wait_for(std::chrono::milliseconds(0)) ==
                    std::future_status::ready) {
                    auto comp = p.host_snap_job->fut.get();
                    if (!comp.empty()) {
                        snapshot_bytes += comp.size();
                        std::fprintf(stderr,
                                     "[mp-soak] host %s submitting compressed snapshot %.2f MiB "
                                     "(turn=%llu jip=%d) to peer_id=%u\n",
                                     p.name.c_str(),
                                     static_cast<double>(comp.size()) / (1024.0 * 1024.0),
                                     static_cast<unsigned long long>(p.host_snap_job->turn),
                                     p.host_snap_job->is_jip ? 1 : 0, p.host_snap_job->peer_id);
                        p.mp->submit_async_snapshot(p.host_snap_job->peer_id, p.host_snap_job->turn,
                                                    p.host_snap_job->hash, p.host_snap_job->is_jip,
                                                    std::move(comp), p.host_snap_job->capture_id);
                    } else {
                        p.mp->fail_async_snapshot(p.host_snap_job->peer_id, "compress failed",
                                                  p.host_snap_job->capture_id);
                    }
                    p.host_snap_job.reset();
                }
            }
            if (!p.host_snap_job && !p.host_snap_reqs.empty() && p.world && p.mp->is_host()) {
                const auto [target_pid, is_jip, capture_id] = p.host_snap_reqs.front();
                p.host_snap_reqs.erase(p.host_snap_reqs.begin());
                p.world->prepare_hash(hash_pool);
                const std::uint64_t sh = p.world->state_hash();
                const std::uint64_t sturn = p.mp->executed_turn();
                std::vector<std::uint8_t> raw = p.world->save();
                AsyncHostSnapJob job;
                job.peer_id = target_pid;
                job.capture_id = capture_id;
                job.turn = sturn;
                job.hash = sh;
                job.is_jip = is_jip;
                job.fut = std::async(std::launch::async, [raw = std::move(raw)]() mutable {
                    return net::compress_bytes(raw);
                });
                p.host_snap_job.emplace(std::move(job));
            }

            // Client off-thread snapshot decompression + World::load + commit_snapshot
            if (p.client_snap_fut) {
                if (p.client_snap_fut->wait_for(std::chrono::milliseconds(0)) ==
                    std::future_status::ready) {
                    ClientSnapStage st = p.client_snap_fut->get();
                    p.client_snap_fut.reset();
                    if (!p.mp->is_snapshot_current(st.snapshot_id)) {
                        ++stale_loads;
                    } else if (!st.error.empty() || !st.world) {
                        std::fprintf(stderr, "[mp-soak] %s rejected snapshot: %s\n", p.name.c_str(),
                                     st.error.c_str());
                        p.mp->reject_snapshot(st.snapshot_id, st.error);
                    } else if (p.mp->commit_snapshot(st.snapshot_id, st.loaded_hash)) {
                        std::fprintf(stderr,
                                     "[mp-soak] %s committed snapshot #%u at turn %llu (jip=%d)\n",
                                     p.name.c_str(), st.snapshot_id,
                                     static_cast<unsigned long long>(st.turn), st.is_jip ? 1 : 0);
                        p.world.emplace(std::move(*st.world));
                        p.last_hash = st.loaded_hash;
                        p.last_hash_turn = st.turn;
                        p.last_hash_epoch = p.mp->epoch();
                        ++p.snapshots_committed;
                        if (st.is_jip) {
                            p.pending_jip_activation = true;
                        } else {
                            ++resync_completed;
                            if (pi == desync_peer_idx) {
                                desync_peer_idx = SIZE_MAX;
                            }
                        }
#ifdef ANNO_SOAK_GPU
                        if (p.gpu_client && !placed_islands.empty()) {
                            if (!p.gpu_client->rebuild_for_world(opt.game_dir, placed_islands,
                                                                 *p.world)) {
                                fatal_error = "GPU scene rebuild failed after snapshot commit";
                                break;
                            }
                        }
#endif
                    }
                }
            }
            if (!p.client_snap_fut) {
                if (auto snap = p.mp->poll_compressed_snapshot()) {
                    p.client_snap_fut = std::async(
                        std::launch::async,
                        [snap = std::move(*snap), registry, mp_seams]() mutable -> ClientSnapStage {
                            ClientSnapStage out;
                            out.snapshot_id = snap.snapshot_id;
                            out.turn = snap.turn;
                            out.expected_hash = snap.expected_hash;
                            out.is_jip = snap.is_jip;
                            auto raw = net::decompress_bytes(snap.save_bytes);
                            if (!raw) {
                                out.error = "decompress failed: " + raw.error();
                                return out;
                            }
                            auto lw = sim::World::load(raw.value(), registry, mp_seams);
                            if (!lw) {
                                out.error = "World::load failed: " + lw.error();
                                return out;
                            }
                            lw.value().prepare_hash(sim::serial_executor());
                            out.loaded_hash = lw.value().state_hash();
                            if (out.expected_hash != 0u && out.loaded_hash != out.expected_hash) {
                                out.error = "expected_hash mismatch";
                                return out;
                            }
                            out.world.emplace(std::move(lw).value());
                            return out;
                        });
                }
            }

            // Execute ready authoritative turns
            while (p.world) {
                auto turn = p.mp->poll_ready_turn();
                if (!turn) {
                    break;
                }
                const auto step_begin = wall_elapsed_s();
                if (!apply_authoritative_turn(*p.world, *turn, p.fault,
                                              p.mp->is_host() ? &command_results : nullptr)) {
                    fatal_error = "peer " + p.name + " sim fault: " + p.fault;
                    p.mp->report_simulation_fault(p.fault);
                    break;
                }
                if (p.mp->is_host()) orders.observe(*p.mp, *turn, wall_elapsed_s());
                const auto step_ms = 1000.0 * (wall_elapsed_s() - step_begin);
                p.max_step_ms = std::max(p.max_step_ms, step_ms);
                p.total_step_ms += step_ms;
                ++p.turns_executed;
                highest_turn = std::max(highest_turn, turn->turn);

                // Inject intentional 1-gold perturbation once when scheduled for Desync Auto-Resync
                if (pi == desync_peer_idx && turn->turn == last_desync_peer_turn) {
                    const auto seat_pid =
                        sim::PlayerId{static_cast<std::uint32_t>(p.mp->local_seat() + 1u)};
                    // The sandbox grant establishes a minimum and also changes stock limits.
                    // Perturb exactly one field, including for a solvent player with no city.
                    auto* player = sim::WorldTestAccess::players(*p.world).find(seat_pid);
                    if (!player) {
                        fatal_error = "missing fault target " + p.name;
                        break;
                    }
                    player->money += player->money == std::numeric_limits<std::int64_t>::max() ? -1 : 1;
                    std::fprintf(stderr, "[mp-soak] perturbation applied to %s at turn %llu\n",
                                 p.name.c_str(), static_cast<unsigned long long>(turn->turn));
                    recovery_start_ms[pi] = sim_now_ms;
                    p.outage_start_s = wall_elapsed_s();
                }

                std::optional<std::uint64_t> hash;
                if (p.mp->needs_hash_for_turn(turn->turn)) {
                    p.world->prepare_hash(hash_pool);
                    hash = p.world->state_hash();
                    p.last_hash = *hash;
                    p.last_hash_turn = turn->turn;
                    p.last_hash_epoch = p.mp->epoch();
                }
                p.mp->report_turn_executed(turn->turn, hash);
            }
            if (auto rit = recovery_start_ms.find(pi);
                rit != recovery_start_ms.end() && p.mp->phase() == net::SessionPhase::Playing &&
                pi != desync_peer_idx) {
                if (p.pending_jip_activation) {
                    p.pending_jip_activation = false;
                    if (p.joined_via_jip) {
                        ++jip_completed;
                        p.joined_via_jip = false;
                    } else {
                        ++reconnect_completed;
                    }
                }
                max_recovery_ms = std::max(max_recovery_ms, sim_now_ms - rit->second);
                recovery_start_ms.erase(rit);
            }
            if (!fatal_error.empty()) {
                break;
            }

            // Periodically issue real gameplay MoveCmd on each peer's own ship (active shipping traffic)
            if (!finish.started && p.world && p.mp->phase() == net::SessionPhase::Playing &&
                !p.mp->is_paused() && (tick_iters % 25u == (pi % 25u))) {
                const sim::PlayerId my_pid{static_cast<std::uint32_t>(p.mp->local_seat() + 1u)};
                for (const auto& slot : p.world->figures().list.slots) {
                    if (slot && slot->owner == my_pid && slot->nav &&
                        (!opt.economy || !slot->freight.has_value())) {
                        const std::int32_t dx = ((tick_iters / 25u + pi) % 2u == 0u) ? 16 : -16;
                        const std::int32_t dy = ((tick_iters / 50u + pi) % 2u == 0u) ? 12 : -12;
                        const std::int32_t max_x =
                            static_cast<std::int32_t>(p.world->settings().world_width) - 8;
                        const std::int32_t max_y =
                            static_cast<std::int32_t>(p.world->settings().world_height) - 8;
                        const std::int32_t tx =
                            std::clamp(slot->pos.x / 256 + dx, 8, std::max(8, max_x));
                        const std::int32_t ty =
                            std::clamp(slot->pos.y / 256 + dy, 8, std::max(8, max_y));
                        orders.submit(p, sim::MoveCmd{slot->id, tx * 256, ty * 256}, wall_elapsed_s());
                        break;
                    }
                }
            }
            if (opt.economy && !finish.started && p.world && !p.mp->is_paused() &&
                p.mp->phase() == net::SessionPhase::Playing && tick_iters % 150u == pi * 11u) {
                const sim::PlayerId owner{static_cast<std::uint32_t>(p.mp->local_seat() + 1u)};
                if (auto order = mp_soak::economy_order(*p.world, owner, p.economy_serial++)) {
                    orders.submit(p, std::move(*order), wall_elapsed_s());
                }
            }

#ifdef ANNO_SOAK_GPU
            if (p.gpu_client && p.world && p.mp->phase() == net::SessionPhase::Playing) {
                p.gpu_client->render_step(
                    *p.world, sim::PlayerId{static_cast<std::uint32_t>(p.mp->local_seat() + 1u)},
                    sim_now_ms, p.turns_executed);
                if (p.gpu_client->gpu_errors > 0) {
                    fatal_error = "GPU validation error on " + p.name;
                    break;
                }
                if (p.gpu_client->sync_decodes_total > 0) {
                    fatal_error = "Unexpected sync_decodes on " + p.name;
                    break;
                }
                if (p.gpu_client->missing_bodies_total > 0) {
                    fatal_error = "Missing visible unit body on " + p.name;
                    break;
                }
                if (p.gpu_client->dup_decodes_total > 0) {
                    fatal_error = "Duplicate worker decode on " + p.name;
                    break;
                }
                if (p.gpu_client->pick_wrong_id || p.gpu_client->pick_misses) {
                    fatal_error = "Incorrect visible pick on " + p.name;
                    break;
                }
                if (p.gpu_client->dropped_bodies_total) {
                    fatal_error = "GPU omitted body after final atlas packing on " + p.name;
                    break;
                }
                if (p.gpu_client->pick_phantom_failures > 0) {
                    fatal_error = "Phantom offscreen hit_box returned on " + p.name;
                    break;
                }
            }
#endif
        }
        if (!fatal_error.empty()) {
            break;
        }

        // Cross-peer verified hash parity, lag & liveness watchdogs
        if (SoakPeer* host = find_host()) {
            no_host_since_sim_ms = 0;
            if (!last_host_name.empty() && last_host_name != host->name) {
                ++host_migrations_seen;
            }
            last_host_name = host->name;
            const std::uint64_t h_turn = host->mp->executed_turn();
            oldest_unverified_ms = 0;
            for (std::size_t pi = 0; pi < peers.size(); ++pi) {
                SoakPeer& p = *peers[pi];
                if (!p.active || !p.mp || !p.world || &p == host) {
                    p.verify_since_ms = 0;
                    continue;
                }
                const auto executed = p.mp->executed_turn();
                if (h_turn > executed) max_turn_lag = std::max(max_turn_lag, h_turn - executed);
                else max_lead = std::max(max_lead, executed - h_turn);
                if (p.mp->phase() != net::SessionPhase::Playing) continue;
                if (!p.verify_since_ms) p.verify_since_ms = sim_now_ms;
                const auto age = sim_now_ms - p.verify_since_ms;
                p.max_verify_gap_ms = std::max(p.max_verify_gap_ms, age);
                if (!p.stale && age >= tuning.hash_stale_ms) {
                    ++p.stale_windows;
                    p.stale = true;
                }
                if (pi != desync_peer_idx && p.last_hash_turn > 0 &&
                    p.last_hash_turn == host->last_hash_turn && p.last_hash_epoch == p.mp->epoch() &&
                    p.last_hash_epoch == host->mp->epoch() && host->last_hash_epoch == p.last_hash_epoch &&
                    (p.checked_epoch != p.last_hash_epoch || p.checked_turn != p.last_hash_turn ||
                     p.checked_snapshot != p.snapshots_committed)) {
                    if (p.last_hash == host->last_hash) {
                        ++hash_checks_ok;
                        ++p.unique_checks;
                        p.checked_epoch = p.last_hash_epoch;
                        p.checked_turn = p.last_hash_turn;
                        p.checked_snapshot = p.snapshots_committed;
                        p.verify_since_ms = sim_now_ms;
                        p.stale = false;
                        if (p.outage_start_s) {
                            p.max_outage_s = std::max(p.max_outage_s, wall_elapsed_s() - *p.outage_start_s);
                            p.outage_start_s.reset();
                        }
                    } else if (pi != desync_peer_idx) {
                        // Only flag if not already in the middle of an intentional desync test
                        ++hash_divergences_unresolved;
                        fatal_error = "UNEXPECTED HASH DIVERGENCE on " + p.name + " at turn " +
                                      std::to_string(p.last_hash_turn);
                        break;
                    }
                }
                oldest_unverified_ms = std::max(oldest_unverified_ms, sim_now_ms - p.verify_since_ms);
            }
        } else {
            if (no_host_since_sim_ms == 0) {
                no_host_since_sim_ms = sim_now_ms;
            } else if (sim_now_ms > no_host_since_sim_ms + 30000u) {
                fatal_error = "Host migration stalled: no active host for > 30s simulated time";
            }
        }
        // Hard liveness watchdogs so an overnight soak can never silently deadlock and print PASS
        if (highest_turn > last_progress_turn || unpause_at_ms.has_value()) {
            last_progress_turn = highest_turn;
            last_progress_wall_s = wall_elapsed_s();
        } else if (wall_elapsed_s() > last_progress_wall_s + 120.0) {
            fatal_error = "Lockstep turn progress stalled > 120s at turn " +
                          std::to_string(highest_turn);
        }
        for (const auto& [pi, started_ms] : recovery_start_ms) {
            if (sim_now_ms > started_ms + 240000u) {
                fatal_error = "Recovery stalled > 240s simulated time on " + peers[pi]->name;
                break;
            }
        }
        if (!fatal_error.empty()) {
            break;
        }

        if (finish.started) {
            finish.pump(peers, find_host(), pending_rejoin || unpause_at_ms ||
                        desync_peer_idx != SIZE_MAX || !recovery_start_ms.empty(), sim_now_ms,
                        tuning.hash_every_turns, hash_pool, fatal_error);
            if (finish.done() && orders.rolled_back != orders.replayed) {
                finish.waiting = "previously executed gameplay order absent from successor history";
                break;
            }
            if (finish.done() && !orders.pending.empty() &&
                (opt.require_all_orders || orders.pending.size() > orders.disconnected_pending())) {
                finish.waiting = "unaccounted gameplay submissions";
                break;
            }
            if (finish.done() && wall_elapsed_s() - finish.start_s > static_cast<double>(opt.drain_sec)) {
                finish.waiting = "verification exceeded deadline";
                break;
            }
        }

        // Do not schedule new faults once the measured workload ends.
        if (!finish.started && !opt.no_chaos && highest_turn >= next_chaos_turn && !pending_rejoin &&
            !unpause_at_ms && desync_peer_idx == SIZE_MAX && recovery_start_ms.empty()) {
            if (SoakPeer* host = find_host()) {
                next_chaos_turn = highest_turn + opt.chaos_every_turns;
                const std::uint32_t event_kind = chaos_stage++ % 5u;
                const auto offset = opt.rotate_faults ? ((chaos_stage - 1u) / 5u) % peers.size() : 0u;
                if (event_kind == 0u) {
                    // 0. Pause / Resume cycle
                    host->mp->request_pause(true);
                    unpause_at_ms = sim_now_ms + 800u;
                    std::fprintf(stderr, "[mp-soak] chaos: pause/resume at turn %llu\n",
                                 static_cast<unsigned long long>(highest_turn));
                } else if (event_kind == 1u) {
                    // 1. Join-In-Progress (bring in reserved JIP peer if inactive, else speed flip)
                    bool launched_jip = false;
                    for (std::size_t pi = 0; pi < peers.size(); ++pi) {
                        if (!peers[pi]->active) {
                            SoakPeer& jp = *peers[pi];
                            if (opt.pause_join) {
                                host->mp->request_pause(true);
                                unpause_at_ms = sim_now_ms + 3000u;
                            }
                            jp.joined_via_jip = true;
                            wire_peer_session(jp, false);
                            jp.active = true;
                            if (jp.mp->join(host->mp->local_endpoint(), jp.name).ok()) {
                                jp.outage_start_s = wall_elapsed_s();
                                recovery_start_ms[pi] = sim_now_ms;
                                launched_jip = true;
                                std::fprintf(stderr,
                                             "[mp-soak] chaos: JIP %s joining at turn %llu\n",
                                             jp.name.c_str(),
                                             static_cast<unsigned long long>(highest_turn));
                            } else {
                                fatal_error = "could not start JIP on " + jp.name;
                            }
                            break;
                        }
                    }
                    if (!launched_jip) {
                        const std::uint32_t next_sp = (host->mp->speed_percent() == 100u) ? 200u : 100u;
                        host->mp->request_speed(next_sp);
                        std::fprintf(stderr, "[mp-soak] chaos: speed switch -> %u%% at turn %llu\n",
                                     next_sp, static_cast<unsigned long long>(highest_turn));
                    }
                } else if (event_kind == 2u) {
                    // 2. Client disconnect + AI takeover + delayed reconnect
                    for (std::size_t i = 0; i < peers.size(); ++i) {
                        const auto pi = peers.size() - 1u - (i + offset) % peers.size();
                        if (peers[pi]->active && peers[pi]->mp && !peers[pi]->mp->is_host() &&
                            peers[pi]->mp->phase() == net::SessionPhase::Playing) {
                            peers[pi]->outage_start_s = wall_elapsed_s();
                            peers[pi]->last_service_s = 0;
                            orders.disconnect(peers[pi]->mp->local_peer_id());
                            net_sim.kill_endpoint(peers[pi]->mp->local_endpoint());
                            peers[pi]->mp->disconnect();
                            peers[pi]->active = false;
                            peers[pi]->joined_via_jip = false;
                            pending_rejoin = std::pair{pi, sim_now_ms + tuning.client_grace_ms + 1000u};
                            std::fprintf(stderr,
                                         "[mp-soak] chaos: disconnected %s (AI takeover -> reconnect) at turn %llu\n",
                                         peers[pi]->name.c_str(),
                                         static_cast<unsigned long long>(highest_turn));
                            break;
                        }
                    }
                } else if (event_kind == 3u) {
                    // 3. Forced Desync -> Automatic Snapshot Resync
                    for (std::size_t i = 0; i < peers.size(); ++i) {
                        const auto pi = (i + offset) % peers.size();
                        if (peers[pi]->active && peers[pi]->mp && !peers[pi]->mp->is_host() &&
                            peers[pi]->mp->phase() == net::SessionPhase::Playing) {
                            desync_peer_idx = pi;
                            last_desync_peer_turn = peers[pi]->mp->executed_turn() + 2u;
                            std::fprintf(stderr,
                                         "[mp-soak] chaos: forced desync on %s at turn %llu\n",
                                         peers[pi]->name.c_str(),
                                         static_cast<unsigned long long>(last_desync_peer_turn));
                            break;
                        }
                    }
                } else if (event_kind == 4u) {
                    // 4. Host Kill -> Deterministic Host Migration + old host rejoins as client
                    std::size_t host_idx = SIZE_MAX;
                    std::size_t healthy_clients = 0;
                    for (std::size_t pi = 0; pi < peers.size(); ++pi) {
                        if (peers[pi]->active && peers[pi]->mp &&
                            peers[pi]->mp->phase() == net::SessionPhase::Playing) {
                            if (peers[pi]->mp->is_host()) {
                                host_idx = pi;
                            } else {
                                ++healthy_clients;
                            }
                        }
                    }
                    if (host_idx != SIZE_MAX && healthy_clients >= 2u) {
                        // Keep the last actually applied turn separate from the newest
                        // received bundle. A gap can exist between these two positions.
                        for (const auto& member : peers) {
                            if (!member->active || !member->mp) continue;
                            const auto& m = *member->mp;
                            std::fprintf(stderr,
                                "[mp-soak] pre_migration t=%.3f net_ms=%llu epoch=%u peer=%u seat=%u "
                                "host=%d phase=%u applied=%llu latest=%llu commands=%d recovery=%d "
                                "capture_queue=%zu encoding=%d loading=%d\n",
                                wall_elapsed_s(), static_cast<unsigned long long>(sim_now_ms),
                                static_cast<unsigned>(m.epoch()), m.local_peer_id(),
                                static_cast<unsigned>(m.local_seat()), m.is_host() ? 1 : 0,
                                static_cast<unsigned>(m.phase()),
                                static_cast<unsigned long long>(m.executed_turn()),
                                static_cast<unsigned long long>(m.current_turn()),
                                m.commands_pending() ? 1 : 0, m.recovery_pending() ? 1 : 0,
                                member->host_snap_reqs.size(), member->host_snap_job ? 1 : 0,
                                member->client_snap_fut ? 1 : 0);
                        }
                        peers[host_idx]->outage_start_s = wall_elapsed_s();
                        peers[host_idx]->last_service_s = 0;
                        orders.disconnect(peers[host_idx]->mp->local_peer_id());
                        net_sim.kill_endpoint(peers[host_idx]->mp->local_endpoint());
                        peers[host_idx]->mp->disconnect();
                        peers[host_idx]->active = false;
                        peers[host_idx]->joined_via_jip = false;
                        pending_rejoin =
                            std::pair{host_idx, sim_now_ms + tuning.host_timeout_ms + 3000u};
                        std::fprintf(stderr,
                                     "[mp-soak] chaos: killed host %s (host migration) at turn %llu\n",
                                     peers[host_idx]->name.c_str(),
                                     static_cast<unsigned long long>(highest_turn));
                    }
                }
            }
        }

        // Periodic telemetry checkpoint
        const double wsec = wall_elapsed_s();
        if (wsec >= next_report_s || finish.done()) {
            next_report_s = wsec + static_cast<double>(opt.report_every_sec);
            const auto mem = sample_process_mem();
            max_rss_mb = std::max(max_rss_mb, mem.working_set_mb);
            std::size_t active_n = 0;
            WorldCounts wc{};
            if (SoakPeer* host = find_host(); host && host->world) {
                wc = count_world(*host->world);
            } else {
                for (const auto& p : peers) {
                    if (p->active && p->world) {
                        wc = count_world(*p->world);
                        break;
                    }
                }
            }
            for (const auto& p : peers) {
                if (p->active && p->mp && p->mp->phase() == net::SessionPhase::Playing) {
                    ++active_n;
                }
            }
            double gpu_max = 0.0;
            std::uint32_t gpu_ulay = 0;
            std::size_t gpu_uev = 0, gpu_ufail = 0;
            std::uint64_t fsync = 0, fmiss = 0, fdup = 0;
#ifdef ANNO_SOAK_GPU
            for (const auto& p : peers) {
                if (p->gpu_client) {
                    gpu_max = std::max(gpu_max, p->gpu_client->max_settled_frame_ms);
                    gpu_ulay = std::max(gpu_ulay, p->gpu_client->peak_unit_layers);
                    gpu_uev += p->gpu_client->unit_atlas_evictions;
                    gpu_ufail += p->gpu_client->unit_atlas_failed;
                    fsync += p->gpu_client->sync_decodes_total;
                    fmiss += p->gpu_client->missing_bodies_total;
                    fdup += p->gpu_client->dup_decodes_total;
                }
            }
#endif
            std::fprintf(
                stderr,
                "[mp-soak] t=%.0fs turn=%llu peers=%zu/%u cities=%zu bldgs=%zu pop=%zu ships=%zu "
                "hash_ok=%llu lag_max=%llu jip=%llu resync=%llu reconn=%llu mig=%llu "
                "rss=%.1fMB(priv=%.1fMB) gpu(smax=%.1fms ulay=%u ev=%zu fail=%zu) "
                "fig(sync=%llu mb=%llu dup=%llu)\n",
                wsec, static_cast<unsigned long long>(highest_turn), active_n, opt.human_peers,
                wc.cities, wc.buildings, wc.citizens, wc.ships,
                static_cast<unsigned long long>(hash_checks_ok),
                static_cast<unsigned long long>(max_turn_lag),
                static_cast<unsigned long long>(jip_completed),
                static_cast<unsigned long long>(resync_completed),
                static_cast<unsigned long long>(reconnect_completed),
                static_cast<unsigned long long>(host_migrations_seen), mem.working_set_mb,
                mem.private_mb, gpu_max, gpu_ulay, gpu_uev, gpu_ufail,
                static_cast<unsigned long long>(fsync), static_cast<unsigned long long>(fmiss),
                static_cast<unsigned long long>(fdup));
            std::fflush(stderr);
            for (std::size_t pi = 0; pi < peers.size(); ++pi) {
                if (peers[pi]->active && peers[pi]->mp &&
                    peers[pi]->mp->phase() != net::SessionPhase::Playing) {
                    std::fprintf(stderr,
                                 "[mp-soak] pending peer %s phase=%u err='%s'\n",
                                 peers[pi]->name.c_str(),
                                 static_cast<unsigned>(peers[pi]->mp->phase()),
                                 peers[pi]->mp->last_error().c_str());
                }
            }
            if (finish.started) std::fprintf(stderr, "[mp-soak] completion: %s\n", finish.waiting.c_str());
            if (csv_file.is_open()) {
                const auto* leader = find_host();
                const auto counts = leader && leader->world ? mp_soak::workload_counts(*leader->world)
                                                             : mp_soak::WorkloadCounts{};
                csv_file << wsec << ',' << highest_turn << ',' << active_n << ',' << wc.cities
                         << ',' << wc.buildings << ',' << wc.citizens << ',' << wc.ships << ','
                         << hash_checks_ok << ',' << hash_divergences_unresolved << ','
                         << max_turn_lag << ',' << jip_completed << ',' << resync_completed << ','
                         << reconnect_completed << ',' << host_migrations_seen << ','
                         << mem.working_set_mb << ',' << mem.private_mb << ',' << gpu_max << ','
                         << gpu_ulay << ',' << gpu_uev << ',' << gpu_ufail << ',' << fsync << ','
                         << fmiss << ',' << fdup << ','
                         << (finish.done() ? "verified" : finish.started ? "drain" : "workload") << ','
                         << finish.barriers << ',' << (leader ? leader->mp->epoch() : 0u) << ','
                         << (leader && leader->world ? leader->world->clock().tick() : 0u) << ','
                         << wc.figures << ',' << max_lead << ',' << oldest_unverified_ms << ','
                         << counts.active_routes << ',' << counts.workers << '\n';
                csv_file.flush();
                if (!csv_file) fatal_error = "CSV checkpoint write failed";
            }
        }
    }

    // 5. Final summary report & strict pass/fail verdict
    const auto end_mem = sample_process_mem();
    max_rss_mb = std::max(max_rss_mb, end_mem.working_set_mb);
    std::uint64_t total_cmds = 0;
    for (const auto& p : peers) {
        total_cmds += p->cmds_submitted;
    }

    const auto playing = std::count_if(peers.begin(), peers.end(), [](const auto& p) {
        return p->active && p->mp && p->mp->phase() == net::SessionPhase::Playing;
    });
    const auto elapsed = wall_elapsed_s();
    if (orders.history_expired) finish.waiting = "rollback exceeds command audit history";
    if (fatal_error.empty() && (orders.repeated_or_unknown || orders.issuer_errors))
        fatal_error = "unmatched, duplicate or misattributed authoritative order";
    const bool verified = finish.done() && finish.waiting == "none";
    const char* verdict = !fatal_error.empty() ? "FAIL" : verified ? "PASS" : "INCOMPLETE";
    std::string summary;
    char sbuf[1024];
    std::snprintf(
        sbuf, sizeof(sbuf),
        "MP_SOAK %s | wall=%.1fs turns=%llu players=%u peers=%u/%u network=%s | "
        "hash_checks=%llu unresolved_div=%llu max_lag=%llu submitted=%llu | "
        "pause=%llu jip=%llu reconn=%llu resync=%llu migrations=%llu max_recov=%llums | "
        "net_pkts=%llu dropped=%llu | rss=%.1f->%.1fMB(peak=%.1fMB priv=%.1fMB)",
        verdict, elapsed, static_cast<unsigned long long>(highest_turn), opt.players,
        static_cast<unsigned>(playing), opt.human_peers,
        opt.wan_profile.c_str(), static_cast<unsigned long long>(hash_checks_ok),
        static_cast<unsigned long long>(hash_divergences_unresolved),
        static_cast<unsigned long long>(max_turn_lag), static_cast<unsigned long long>(total_cmds),
        static_cast<unsigned long long>(pause_cycles),
        static_cast<unsigned long long>(jip_completed),
        static_cast<unsigned long long>(reconnect_completed),
        static_cast<unsigned long long>(resync_completed),
        static_cast<unsigned long long>(host_migrations_seen),
        static_cast<unsigned long long>(max_recovery_ms),
        static_cast<unsigned long long>(net_sim.packets_sent()),
        static_cast<unsigned long long>(net_sim.packets_dropped()), initial_rss_mb,
        end_mem.working_set_mb, max_rss_mb, end_mem.private_mb);
    summary = sbuf;
    std::ostringstream details;
    details << std::fixed << std::setprecision(3)
            << "\nsetup_s=" << setup_seconds << " workload_s=" << (finish.started ? finish.start_s : elapsed)
            << " drain_s=" << (finish.started ? elapsed - finish.start_s : 0.0)
            << " barriers=" << finish.barriers << " epoch=" << finish.epoch
            << " turns=" << finish.turns[0] << "/" << finish.turns[1]
            << " hashes=0x" << std::hex << finish.hashes[0] << "/0x" << finish.hashes[1] << std::dec
            << " tick=" << finish.tick << " age_sim_min=" << static_cast<double>(finish.tick) / 30000.0
            << " waiting=" << finish.waiting
            << "\ngpu_attached=" << attached << " production_limits=" << opt.production_limits
            << " stagger_updates=" << opt.stagger_updates << " economy=" << opt.economy
            << " rotate_faults=" << opt.rotate_faults << " pause_join=" << opt.pause_join
            << " require_all_orders=" << opt.require_all_orders << " max_lead=" << max_lead
            << " compressed_bytes=" << snapshot_bytes << " superseded_loads=" << stale_loads
            << "\norders matched=" << orders.matched << " no_echo=" << orders.pending.size()
            << " disconnected_before_echo=" << orders.disconnected_pending()
            << " rolled_back=" << orders.rolled_back << " replayed=" << orders.replayed
            << " duplicate_or_unknown=" << orders.repeated_or_unknown
            << " issuer_or_type_error=" << orders.issuer_errors
            << " max_host_response_ms=" << orders.max_wall_ms;
    for (const auto& [key, order] : orders.pending) {
        const auto [peer_id, local_host, seq] = key;
        details << "\nno_echo peer=" << peer_id << " direct_host=" << local_host
                << " seq=" << seq << " player=" << order.issuer << " wire=0x"
                << std::hex << order.wire << std::dec << " disconnected=" << order.disconnected
                << " was_executed_before_rollback=" << order.rollback
                << " prior_turn=" << order.prior_turn;
    }
    for (const auto& [type, results] : command_results) {
        details << "\nhost_execution_including_rollbacks wire=0x" << std::hex << type << std::dec
                << " applied=" << results.applied << " rejected=" << results.rejected;
    }
    for (const auto& p : peers) {
        details << "\n" << p->name << " active=" << p->active
                << " seat=" << (p->mp ? static_cast<int>(p->mp->local_seat()) : -1)
                << " epoch=" << (p->mp ? p->mp->epoch() : 0)
                << " executed=" << (p->mp ? p->mp->executed_turn() : 0)
                << " recovery=" << (p->mp && p->mp->recovery_pending())
                << " commands_pending=" << (p->mp && p->mp->commands_pending())
                << " snapshots=" << p->snapshots_committed << " submitted=" << p->cmds_submitted
                << " refused=" << p->refused_submissions << " distinct=" << p->unique_checks
                << " last_compared=" << p->checked_turn << " max_gap_net_ms=" << p->max_verify_gap_ms
                << " stale_windows=" << p->stale_windows << " max_to_verified_wall_s=" << p->max_outage_s
                << " service_gap_ms=" << p->max_service_ms << " step_max_ms=" << p->max_step_ms
                << " step_avg_ms=" << (p->turns_executed ?
                    p->total_step_ms / static_cast<double>(p->turns_executed) : 0.0);
    }
    summary += details.str();
    std::fprintf(stderr, "\n[mp-soak] %s\n", summary.c_str());

#ifdef ANNO_SOAK_GPU
    for (const auto& p : peers) {
        if (!p->gpu_client) continue;
        const auto& gc = *p->gpu_client;
        char gbuf[512];
        std::snprintf(
            gbuf, sizeof(gbuf),
            "GPU[%s]: frames=%llu p50=%.2f p95=%.2f p99=%.2f smax=%.2fms raw_max=%.2fms "
            "over16/20/33/50=%llu/%llu/%llu/%llu | "
            "uatlas(peak_lay=%u comm=%.1fMB gr=%zu ev=%zu fail=%zu) catlas(peak_lay=%u comm=%.1fMB) | "
            "fig(sync=%llu mb=%llu dup=%llu max_fb_age=%llums) pick(%llu/%llu phantom=%llu) err=%llu",
            p->name.c_str(), static_cast<unsigned long long>(gc.frame_num),
            percentile(gc.frame_ms_samples, 0.50), percentile(gc.frame_ms_samples, 0.95),
            percentile(gc.frame_ms_samples, 0.99), gc.max_settled_frame_ms, gc.max_frame_ms,
            static_cast<unsigned long long>(gc.frames_over_16ms),
            static_cast<unsigned long long>(gc.frames_over_20ms),
            static_cast<unsigned long long>(gc.frames_over_33ms),
            static_cast<unsigned long long>(gc.frames_over_50ms), gc.peak_unit_layers,
            gc.unit_committed_mb, gc.unit_atlas_grows, gc.unit_atlas_evictions,
            gc.unit_atlas_failed, gc.peak_chunk_layers, gc.chunk_committed_mb,
            static_cast<unsigned long long>(gc.sync_decodes_total),
            static_cast<unsigned long long>(gc.missing_bodies_total),
            static_cast<unsigned long long>(gc.dup_decodes_total),
            static_cast<unsigned long long>(gc.max_fallback_age_ms),
            static_cast<unsigned long long>(gc.pick_hits),
            static_cast<unsigned long long>(gc.pick_probes),
            static_cast<unsigned long long>(gc.pick_phantom_failures),
            static_cast<unsigned long long>(gc.gpu_errors));
        std::fprintf(stderr, "[mp-soak] %s\n", gbuf);
        summary += "\n";
        summary += gbuf;
        const auto diagnostics = gc.diagnostics();
        summary += "\n" + diagnostics;
        std::fprintf(stderr, "%s\n", diagnostics.c_str());
    }
#endif

    if (!fatal_error.empty()) {
        std::fprintf(stderr, "[mp-soak] FATAL: %s\n", fatal_error.c_str());
        summary += "\nFATAL: " + fatal_error;
    }
    if (!opt.report_path.empty()) {
        std::ofstream rf(opt.report_path);
        rf << summary << "\n";
        rf.close();
        if (!rf) {
            std::fprintf(stderr, "[mp-soak] failed writing final report\n");
            return 1;
        }
    }
    return !fatal_error.empty() ? 1 : verified ? 0 : 2;
}
