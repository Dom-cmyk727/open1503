// OPEN1503 - Enhanced Edition: Standalone Windows Entry Point (SDL3 + WebGPU + Winsock2 UDP + Audio).
// Launches directly into the Main Menu with auto-detected Anno 1503 - History Edition assets,
// Enhanced Water ON by default, robust UDP lockstep multiplayer, and the brand-new In-Game Menu.
#include <SDL3/SDL.h>
#ifdef __ANDROID__
#include <cstdint>

#include <SDL3/SDL_main.h> // renames main to SDL_main, which SDLActivity calls

#include <android/log.h>
#include <jni.h>
#include <malloc.h>

namespace anno::render::gpu {
std::uint64_t vulkan_memory_bytes(); // vulkan_android.cpp
void release_vulkan_spare();
}
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <functional>
#include <future>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <anno/app/audio.hpp>
#include <anno/app/cli.hpp>
#include <anno/app/construction_menu.hpp>
#include <anno/app/dev_feedback.hpp>
#include <anno/app/dev_tool.hpp>
#include <anno/app/figure_layer.hpp>
#include <anno/app/frame_projection.hpp>
#include <anno/app/he_selection_panel.hpp>
#include <anno/app/hud_tabs.hpp>
#include <anno/app/minimap.hpp>
#include <anno/app/mp_play_driver.hpp>
#include <anno/app/placement_ghost.hpp>
#include <anno/app/png.hpp>
#include <anno/app/range_view.hpp>
#include <anno/app/road_drag_ui.hpp>
#include <anno/app/ship_layer.hpp>
#include <anno/app/status_bar.hpp>
#include <anno/app/status_icons.hpp>
#include <anno/app/ui_layout.hpp>
#include <anno/app/ui_mock.hpp>
#include <anno/app/ui_transform.hpp>
#include <anno/app/unit_group.hpp>
#include <anno/app/user_profile.hpp>
#include <anno/app/view_rotate.hpp>
#include <anno/app/zoom.hpp>
#include <anno/audio/audio.hpp>
#include <anno/formats/game_source.hpp>
#include <anno/render/depth.hpp>
#include <anno/render/frame.hpp>
#include <anno/render/iso.hpp>
#include <anno/render/picking.hpp>
#include <anno/render/scene.hpp>
#include <anno/sim/founding.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/house_transition.hpp>
#include <anno/sim/market_storage.hpp>
#include <anno/sim/reject.hpp>
#include <anno/sim/road_drag.hpp>
#include <anno/sim/site_checks.hpp>
#include <anno/sim/terrain_view.hpp>
#include <anno/sim/transport.hpp>
#include <anno/ui/canvas.hpp>
#include <anno/ui/screens.hpp>

#ifdef ANNO_VIEWER_GPU
#include <anno/render/gpu.hpp>

#include "gpu_surface.hpp"
#endif
#include "touch_input.hpp"
#include "touch_tools.hpp"
#ifdef __ANDROID__
#include "crash_log.hpp"
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

// Hybrid-GPU laptops (NVIDIA Optimus / AMD PowerXpress): ask the driver to run this process on the
// discrete GPU. Without these the display-owning iGPU may be chosen, at a fraction of the frame rate.
extern "C" {
__declspec(dllexport) DWORD NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#else
#include <cerrno>
#include <csignal>

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
#endif

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

#ifndef _WIN32
/// A child process whose standard output is a pipe: the intro's ffmpeg decoders on Linux and
/// macOS (the Windows build uses CreateProcessW). Its standard input and error are /dev/null.
class PipedChild {
public:
    PipedChild() = default;
    PipedChild(const PipedChild&) = delete;
    PipedChild& operator=(const PipedChild&) = delete;
    ~PipedChild() { stop(); }

    /// Starts args[0], looked up in PATH. False (errno set) if it could not be started.
    bool start(const std::vector<std::string>& args) {
        int fds[2] = {-1, -1};
        if (::pipe(fds) != 0) {
            return false;
        }
        ::fcntl(fds[0], F_SETFD, FD_CLOEXEC);
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
        posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
        posix_spawn_file_actions_addclose(&actions, fds[1]);
        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (const std::string& a : args) {
            argv.push_back(const_cast<char*>(a.c_str()));
        }
        argv.push_back(nullptr);
        const int rc = ::posix_spawnp(&pid_, argv[0], &actions, nullptr, argv.data(), environ);
        posix_spawn_file_actions_destroy(&actions);
        ::close(fds[1]);
        if (rc != 0) {
            ::close(fds[0]);
            pid_ = -1;
            errno = rc;
            return false;
        }
        out_ = fds[0];
        return true;
    }

    /// Waits up to timeout_ms for output: the bytes read (> 0), 0 at the end of the output or on
    /// an error, -1 if nothing came in time.
    long read_some(std::uint8_t* buf, std::size_t len, int timeout_ms) {
        pollfd p{out_, POLLIN, 0};
        const int ready = ::poll(&p, 1, timeout_ms);
        if (ready == 0 || (ready < 0 && errno == EINTR)) {
            return -1;
        }
        if (ready < 0) {
            return 0;
        }
        const ssize_t got = ::read(out_, buf, len);
        if (got < 0) {
            return errno == EINTR || errno == EAGAIN ? -1 : 0;
        }
        return static_cast<long>(got);
    }

    /// Reads exactly len bytes, blocking: false at the end of the output or on an error.
    bool read_exact(std::uint8_t* buf, std::size_t len) {
        std::size_t filled = 0;
        while (filled < len) {
            const ssize_t got = ::read(out_, buf + filled, len - filled);
            if (got < 0 && errno == EINTR) {
                continue;
            }
            if (got <= 0) {
                return false;
            }
            filled += static_cast<std::size_t>(got);
        }
        return true;
    }

    /// Closes the pipe, asks the child to end and reaps it.
    void stop() {
        if (out_ >= 0) {
            ::close(out_);
            out_ = -1;
        }
        if (pid_ > 0) {
            ::kill(pid_, SIGTERM);
            int status = 0;
            while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {
            }
            pid_ = -1;
        }
    }

private:
    pid_t pid_ = -1;
    int out_ = -1;
};
#endif

struct LaunchOptions {
    std::optional<fs::path> game_dir;
    bool mp_self_test = false;
    std::optional<fs::path> screenshot_suite_dir;
    std::optional<fs::path> interactive_smoke_dir;
    std::optional<fs::path> mp_ui_smoke_dir;
    bool start_endless = false;
    bool sandbox = false;
    std::uint8_t ai_mode = 1;
    bool ai_subsidy = false;
    bool skip_intro = false;
    std::uint32_t seed = 1503;
    std::uint32_t players = 5;
    anno::sim::GenMapSize map_size = anno::sim::GenMapSize::Medium;
    anno::sim::GenIslandSize island_size = anno::sim::GenIslandSize::Medium;
    bool host_mp = false;
    std::uint16_t port = 15030;
    std::string join_addr;
    std::string player_name = "Governor";
    bool name_from_cli = false;
    std::optional<fs::path> load_save;
    std::optional<fs::path> perf_bench_out;
    std::uint32_t fast_forward_min = 0;
    int window_w = 0, window_h = 0; // --window WxH (logical size); 0 = default
    bool fullscreen = false;        // --fullscreen: force borderless fullscreen
    bool headless = false;          // --headless: hidden window + offscreen WebGPU rendering
    std::string lang;               // --lang de|en: override game + UI language
};

// Per-frame CPU phase timer of the game loop. OPEN1503_PERF=1 prints a breakdown every 2 s;
// --perf-bench drives a fixed camera script and writes per-segment percentiles.
struct FramePerf {
    enum Phase : std::size_t {
        Rotate,
        Input,
        Sim,
        SceneSync,
        Figures,
        HudView,
        HudCompose,
        Ui,
        Overlays,
        GhostPatch,
        Acquire,
        Sprites,
        GpuRender,
        Present,
        Limit, ///< waiting for the frame limit
        Other,
        // Breakdowns inside `sim` (added with add(), not part of the mark chain).
        SimAdvance,
        SimSceneDirty,
        // Breakdowns inside `hudcomp`: minimap, drawing the HUD, scaling it to the window.
        HudMinimap,
        HudDraw,
        HudScale,
        // Breakdowns inside `figprep` (distinct from GPU `sprites`, review §2 & §6.1).
        FigFilter,
        FigLive,
        FigStatus,
        FigPrewarm,
        kCount
    };
    static constexpr std::size_t kOuterCount = SimAdvance;
    static constexpr std::array<const char*, kCount> kNames = {
        "rotate",      "input",      "sim",        "scene",      "figs",       "hudview",
        "hudcomp",     "ui",         "overlay",    "ghostpatch", "acquire",    "figprep",
        "render",      "present",    "limit",      "other",      "sim.adv",    "sim.dirty",  "hud.minimap",
        "hud.draw",    "hud.scale",  "fig.filter", "fig.live",   "fig.status", "fig.prewarm"};
    void add(Phase p, double ms) { cur[p] += ms; }

    struct Window {
        std::vector<double> frame_ms;
        std::vector<double> work_ms; ///< without the waits for the display and the limit
        std::array<double, kCount> sum{};
        std::array<double, kCount> max{};
        void clear() {
            frame_ms.clear();
            work_ms.clear();
            sum.fill(0.0);
            max.fill(0.0);
        }
    };

    Clock::time_point frame_start = Clock::now();
    Clock::time_point last = frame_start;
    std::array<double, kCount> cur{};
    /// Phases of the frame begin_frame() just closed (for the --perf-bench >20 ms hitch log).
    std::array<double, kCount> prev{};
    Window report;  // OPEN1503_PERF window
    Window segment; // --perf-bench segment
    bool log = false;
    bool bench = false;
    double slow_ms = 1e9; // --perf-bench: frames above this print their stage split
    double last_frame_ms = 16.0;
    double last_report_ms = 2000.0;
    Clock::time_point report_start = frame_start;
    Clock::duration report_every = std::chrono::seconds(2);
    std::string note;          ///< more about this frame, for its line in case it is slow
    double cpu_at_start = 0.0; ///< this thread's own computing time, for the slow frames' lines
    bool resting = false; ///< this frame waited on purpose (paused, no input): not counted
    /// Turns the log on or off while playing (the graphics options on Android).
    void set_log(bool on, Clock::duration every) {
        if (on != log) {
            report.clear();
            report_start = Clock::now();
        }
        log = on;
        report_every = every;
        slow_ms = 25.0;
    }
    /// --perf-bench --headless with OPEN1503_BENCH_HZ: waits as a display of that rate would.
    void wait_for_display() {
        static const char* const env = std::getenv("OPEN1503_BENCH_HZ");
        static const double hz = bench && env != nullptr ? std::atof(env) : 0.0;
        if (hz <= 0.0) {
            return;
        }
        static const auto start = Clock::now();
        const double period = 1000.0 / hz;
        const double t = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        const auto next =
            start + std::chrono::duration_cast<Clock::duration>(
                        std::chrono::duration<double, std::milli>(std::ceil(t / period) * period));
        std::this_thread::sleep_until(next - std::chrono::milliseconds(2));
        while (Clock::now() < next) {
            std::this_thread::yield();
        }
    }

    static double thread_cpu_ms() {
#ifdef __linux__
        timespec ts{};
        if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0) {
            return static_cast<double>(ts.tv_sec) * 1e3 + static_cast<double>(ts.tv_nsec) / 1e6;
        }
#endif
        return 0.0;
    }

    void mark(Phase p) {
        const auto now = Clock::now();
        cur[p] += std::chrono::duration<double, std::milli>(now - last).count();
        last = now;
    }
    /// Closes the previous frame (the time since the last mark is `Other`) and starts the next.
    /// Returns true when the periodic 2 s `[perf]` summary was emitted.
    bool begin_frame() {
        const auto now = Clock::now();
        cur[Other] += std::chrono::duration<double, std::milli>(now - last).count();
        const double total = std::chrono::duration<double, std::milli>(now - frame_start).count();
        last_frame_ms = total;
        const bool calm = std::exchange(resting, false);
        for (Window* w : {log ? &report : nullptr, bench ? &segment : nullptr}) {
            if (w == nullptr || calm) {
                continue;
            }
            w->frame_ms.push_back(total);
            w->work_ms.push_back(total - cur[Acquire] - cur[Limit]);
            for (std::size_t i = 0; i < kCount; ++i) {
                w->sum[i] += cur[i];
                w->max[i] = std::max(w->max[i], cur[i]);
            }
        }
        if ((bench || log) && !calm && total > slow_ms) {
            std::string line;
            char b[48];
            for (std::size_t i = 0; i < kCount; ++i) {
                if (cur[i] >= 0.5) {
                    std::snprintf(b, sizeof(b), " %s=%.1f", kNames[i], cur[i]);
                    line += b;
                }
            }
            if (const double cpu = thread_cpu_ms(); cpu > 0.0) {
                std::snprintf(b, sizeof(b), " | computing %.1f", cpu - cpu_at_start);
                line += b; // the rest was waiting: for a lock, the display, or a free processor
            }
            line += note;
            std::fprintf(stderr, "[slow] %.1f ms:%s\n", total, line.c_str());
            if (log) {
                std::fflush(stderr);
            }
        }
        if (bench || log) {
            cpu_at_start = thread_cpu_ms();
        }
        prev = cur;
        note.clear();
        cur.fill(0.0);
        frame_start = now;
        last = now;
        if (log && now - report_start >= report_every) {
            last_report_ms = std::chrono::duration<double, std::milli>(now - report_start).count();
            if (!report.frame_ms.empty()) {
                std::fprintf(stderr, "[perf] %s\n", summary(report).c_str());
                std::fflush(stderr);
            }
            report.clear();
            report_start = now;
            return true;
        }
        return false;
    }
    static double pct(std::vector<double> v, double q) {
        if (v.empty()) {
            return 0.0;
        }
        const auto k = static_cast<std::size_t>(q * static_cast<double>(v.size() - 1) + 0.5);
        std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
        return v[k];
    }
    static std::string summary(const Window& w) {
        const std::size_t n = w.frame_ms.size();
        if (n == 0) {
            return "no frames";
        }
        double tot = 0.0;
        for (const double f : w.frame_ms) {
            tot += f;
        }
        char buf[256];
        std::snprintf(buf, sizeof(buf), "frames=%zu fps=%.1f p50=%.2f p95=%.2f p99=%.2f max=%.2f ms |",
                      n, tot > 0.0 ? 1000.0 * static_cast<double>(n) / tot : 0.0,
                      pct(w.frame_ms, 0.50), pct(w.frame_ms, 0.95), pct(w.frame_ms, 0.99),
                      pct(w.frame_ms, 1.0));
        std::string s = buf;
        std::snprintf(buf, sizeof(buf), " work p50=%.2f p95=%.2f p99=%.2f max=%.2f ms |",
                      pct(w.work_ms, 0.50), pct(w.work_ms, 0.95), pct(w.work_ms, 0.99),
                      pct(w.work_ms, 1.0));
        s += buf;
        std::size_t over_60hz = 0, h20 = 0, h33 = 0, h50 = 0;
        for (const double f : w.frame_ms) {
            over_60hz += f > 1000.0 / 60.0 ? 1u : 0u;
            h20 += f > 20.0 ? 1u : 0u;
            h33 += f > 33.3 ? 1u : 0u;
            h50 += f > 50.0 ? 1u : 0u;
        }
        std::snprintf(buf, sizeof(buf), " hitches>20/33/50ms=%zu/%zu/%zu | over_60hz_budget=%zu |",
                      h20, h33, h50, over_60hz);
        s += buf;
        for (std::size_t i = 0; i < kCount; ++i) {
            std::snprintf(buf, sizeof(buf), " %s=%.2f/%.1f", kNames[i],
                          w.sum[i] / static_cast<double>(n), w.max[i]);
            s += buf;
        }
        return s;
    }
};

LaunchOptions parse_launch_options(const std::vector<std::string>& args) {
    LaunchOptions o;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto next = [&]() -> std::string {
            return (i + 1 < args.size()) ? args[++i] : std::string{};
        };
        if (a == "--game-dir") {
            o.game_dir = anno::app::utf8_path(next());
        } else if (a == "--mp-self-test") {
            o.mp_self_test = true;
        } else if (a == "--screenshot-suite") {
            o.screenshot_suite_dir = anno::app::utf8_path(next());
        } else if (a == "--interactive-smoke") {
            o.interactive_smoke_dir = anno::app::utf8_path(next());
            o.start_endless = true;
            o.players = 4;
        } else if (a == "--mp-ui-smoke") {
            o.mp_ui_smoke_dir = anno::app::utf8_path(next());
            o.host_mp = true;
            o.skip_intro = true;
            o.players = 2;
        } else if (a == "--endless") {
            o.start_endless = true;
        } else if (a == "--load") {
            o.load_save = anno::app::utf8_path(next());
            o.skip_intro = true;
        } else if (a == "--present") {
            // fifo (vsync, default), mailbox or immediate; read where the surface is set up.
            const std::string v = next();
#ifdef _WIN32
            _putenv_s("OPEN1503_PRESENT", v.c_str());
#else
            setenv("OPEN1503_PRESENT", v.c_str(), 1);
#endif
        } else if (a == "--perf-bench") {
            o.perf_bench_out = anno::app::utf8_path(next());
            o.skip_intro = true;
        } else if (a == "--window") {
            const std::string v = next();
            const auto x = v.find('x');
            if (x != std::string::npos) {
                o.window_w = std::clamp(std::atoi(v.substr(0, x).c_str()), 0, 16384);
                o.window_h = std::clamp(std::atoi(v.substr(x + 1).c_str()), 0, 16384);
            }
        } else if (a == "--fullscreen") {
            o.fullscreen = true;
        } else if (a == "--headless") {
            o.headless = true;
        } else if (a == "--lang") {
            o.lang = next();
            if (!o.lang.empty()) {
                const char* norm =
                    (anno::ui::parse_language_code(o.lang) == anno::ui::UiLanguage::German) ? "Ger"
                                                                                            : "Eng";
#ifdef _WIN32
                _putenv_s("OPEN1503_LANG", norm);
#else
                setenv("OPEN1503_LANG", norm, 1);
#endif
            }
        } else if (a == "--fast-forward") {
            o.fast_forward_min = static_cast<std::uint32_t>(
                std::min<unsigned long>(std::strtoul(next().c_str(), nullptr, 10), 24ul * 60ul));
            o.skip_intro = true;
        } else if (a == "--skip-intro") {
            o.skip_intro = true;
        } else if (a == "--sandbox") {
            o.sandbox = true;
        } else if (a == "--ai-mode") {
            const std::string m = next();
            o.ai_mode = (m == "improved" || m == "1") ? 1u : 0u;
        } else if (a == "--ai-subsidy") {
            o.ai_subsidy = true;
        } else if (a == "--no-ai-subsidy") {
            o.ai_subsidy = false;
        } else if (a == "--seed") {
            o.seed = static_cast<std::uint32_t>(std::strtoul(next().c_str(), nullptr, 10));
        } else if (a == "--players") {
            o.players = static_cast<std::uint32_t>(std::strtoul(next().c_str(), nullptr, 10));
        } else if (a == "--map-size") {
            const std::string v = next();
            if (v == "small") o.map_size = anno::sim::GenMapSize::Small;
            else if (v == "large") o.map_size = anno::sim::GenMapSize::Large;
            else if (v == "huge") o.map_size = anno::sim::GenMapSize::Huge;
            else o.map_size = anno::sim::GenMapSize::Medium;
        } else if (a == "--island-size") {
            const std::string v = next();
            if (v == "small") o.island_size = anno::sim::GenIslandSize::Small;
            else if (v == "large") o.island_size = anno::sim::GenIslandSize::Large;
            else if (v == "huge") o.island_size = anno::sim::GenIslandSize::Huge;
            else o.island_size = anno::sim::GenIslandSize::Medium;
        } else if (a == "--host") {
            o.host_mp = true;
        } else if (a == "--port") {
            o.port = static_cast<std::uint16_t>(std::strtoul(next().c_str(), nullptr, 10));
        } else if (a == "--join") {
            o.join_addr = next();
        } else if (a == "--name") {
            o.player_name = anno::app::sanitize_profile_name(next());
            if (o.player_name.empty()) {
                o.player_name = "Governor";
            }
            o.name_from_cli = true;
        }
    }
    return o;
}

fs::path resolve_game_dir(const LaunchOptions& opt) {
    if (opt.game_dir && !opt.game_dir->empty()) {
        return *opt.game_dir;
    }
    if (auto detected = anno::formats::GameSource::detect_default_game_dir()) {
        return *detected;
    }
    return fs::path(".");
}

std::pair<double, double> tile_to_scene_px(double tx, double ty, std::size_t group) {
    const auto [tw, th] = anno::render::kTile[std::min(group, anno::render::kGroups - 1)];
    return anno::render::tile_screen(tx, ty, static_cast<double>(tw), static_cast<double>(th));
}

std::pair<double, double> scene_px_to_tile(double sx, double sy, std::size_t group) {
    const auto [tw, th] = anno::render::kTile[std::min(group, anno::render::kGroups - 1)];
    // Inverse of tile_screen: sx = (ty - tx) * tw/2, sy = (tx + ty) * th/2
    const double a = sx / (static_cast<double>(tw) * 0.5);
    const double b = sy / (static_cast<double>(th) * 0.5);
    return {(b - a) * 0.5, (b + a) * 0.5};
}

// Draws world-space overlays (placement ghost, L-road drag, influence radius ring, ship HP bars)
// strictly into transparent pixels (alpha == 0) of `overlay` so HUD panels always stay crisp on top.
void blend_under_pixel(anno::assets::Rgba& dst, int x, int y, std::uint8_t r, std::uint8_t g,
                       std::uint8_t b, std::uint8_t a) {
    if (x < 0 || y < 0 || x >= static_cast<int>(dst.width) || y >= static_cast<int>(dst.height)) {
        return;
    }
    const std::size_t off = (static_cast<std::size_t>(y) * dst.width + static_cast<std::size_t>(x)) * 4;
    if (dst.pixels[off + 3] != 0) {
        return; // HUD chrome already occupies this pixel
    }
    dst.pixels[off + 0] = r;
    dst.pixels[off + 1] = g;
    dst.pixels[off + 2] = b;
    dst.pixels[off + 3] = a;
}

// Collects adjacent shallow coastal water tiles around a selected Shipyard footprint so the GPU
// renders the translucent cyan highlight directly on the sea surface (strictly beneath buildings,
// roofs, cranes, watchtowers, and ships — 1:1 Anno 1503 HE Z-occlusion).
std::vector<anno::render::gpu::WaterHighlightTile>
collect_shipyard_water_highlights(const anno::render::Scene* scene, int vx, int vy, int vw, int vh) {
    std::vector<anno::render::gpu::WaterHighlightTile> out;
    if (scene == nullptr) {
        return out;
    }
    const int x1 = vx + vw - 1;
    const int y1 = vy + vh - 1;
    for (int wy = vy - 4; wy <= y1 + 4; ++wy) {
        for (int wx = vx - 4; wx <= x1 + 4; ++wx) {
            if (wx >= vx && wx <= x1 && wy >= vy && wy <= y1) {
                continue;
            }
            const int ddx = wx < vx ? (vx - wx) : (wx > x1 ? (wx - x1) : 0);
            const int ddy = wy < vy ? (vy - wy) : (wy > y1 ? (wy - y1) : 0);
            if (ddx * ddx + ddy * ddy > 16) {
                continue;
            }
            const auto gh =
                scene->ground_height(static_cast<float>(wx) + 0.5f, static_cast<float>(wy) + 0.5f);
            if (!gh || *gh <= static_cast<float>(anno::render::kSeaLevel) + 2.0f) {
                out.push_back({wx, wy});
            }
        }
    }
    return out;
}

// Check badge visibility before materializing the full window-sized CPU overlay.
std::optional<std::pair<int, int>>
ore_badge_position(const anno::assets::Rgba& dst, const anno::app::PointerFrame& pf,
                   const anno::app::GameSessionDriver::OreMarker& ore, int map_right_px = 0,
                   int minimap_curl_left_px = 0, int minimap_curl_bottom_px = 0) {
    const double scale = pf.map.scale > 0.0 ? pf.map.scale : 1.0;
    const auto [sx, sy] = tile_to_scene_px(ore.x + 0.5, ore.y + 0.5, pf.group);
    const int cx = static_cast<int>(std::lround((sx - pf.map.x0) * scale));
    const double lift_per_h = anno::render::pick_geometry(pf.group, 1.0).lift;
    const double z = pf.scene
                         ? pf.scene->ground_height(static_cast<float>(ore.x) + 0.5f,
                                                   static_cast<float>(ore.y) + 0.5f)
                               .value_or(0.0f)
                         : 0.0;
    const int cy = static_cast<int>(std::lround((sy - z * lift_per_h - pf.map.y0) * scale)) - 22;
    const int right_bound =
        (minimap_curl_left_px > 0 && cy < minimap_curl_bottom_px)
            ? minimap_curl_left_px
            : (map_right_px > 0 ? map_right_px : static_cast<int>(dst.width));
    if (cx < 58 || cx > right_bound - 62) {
        return std::nullopt;
    }
    if (cy < 32 || cy >= static_cast<int>(dst.height) - 44) {
        return std::nullopt;
    }
    return std::pair{cx, cy};
}

/// The label of an ore deposit (pin, medallion, icon and name), and where in it the deposit is.
struct OreBadge {
    anno::assets::Rgba image;
    int anchor_x = 0, anchor_y = 0;
};
const OreBadge& ore_badge(const anno::app::GameSessionDriver::OreMarker& ore,
                          anno::app::UiTexCache* tex_cache) {
    static std::map<std::tuple<int, bool, bool>, OreBadge> cache;
    const bool de = anno::ui::is_german();
    std::uint8_t br = 228, bg = 144, bb = 72; // 0 Iron (warm rust-orange)
    const char* label = de ? "Eisen" : "Iron";
    int icon_tex = 685; // Goods 1 = EISENERZ
    if (ore.kind == 1) {
        br = 166; bg = 230; bb = 255; // 1 Rock Salt (SALZSTEIN, good 3, icon 687)
        label = de ? "Steinsalz" : "Rock Salt";
        icon_tex = 687; // Goods 3 = SALZSTEIN
    } else if (ore.kind == 2) {
        br = 255; bg = 216; bb = 56; // 2 Gold (bright bullion)
        label = "Gold";
        icon_tex = 686; // Goods 2 = GOLD
    } else if (ore.kind == 3) {
        br = 72; bg = 242; bb = 200; // 3 Gems (vivid emerald-cyan)
        label = de ? "Edelst." : "Gems";
        icon_tex = 688; // Goods 4 = EDELSTEINE
    } else if (ore.kind == 4) {
        br = 244; bg = 238; bb = 224; // 4 Marble (ivory)
        label = de ? "Marmor" : "Marble";
        icon_tex = 758; // Goods 44 = MAMOR
    }
    // High-contrast framed medallion showing the authentic Anno 1503 ore icon + clear ore name
    const anno::assets::Rgba* icon =
        tex_cache != nullptr ? tex_cache->decode("toolgfx/fenster.tex", icon_tex) : nullptr;
    const auto [slot, made] = cache.try_emplace(
        {std::clamp<int>(ore.kind, 0, 5), de, icon != nullptr && icon->width > 0});
    if (!made) {
        return slot->second;
    }
    constexpr int kIconSz = 22;
    const int label_w = anno::ui::UiCanvas::measure_text(label, 1);
    const int half_w = std::max(24, (icon != nullptr ? (kIconSz + 6 + label_w) : (label_w + 14)) / 2 + 6);
    constexpr int kHalfH = 14;
    const int bw = half_w * 2 + 4;
    const int bh = kHalfH * 2 + 16;
    const int lcx = half_w + 2;
    const int lcy = kHalfH + 2;
    slot->second.anchor_x = lcx;
    slot->second.anchor_y = lcy;
    anno::assets::Rgba& badge = slot->second.image;
    badge.width = static_cast<std::uint16_t>(bw);
    badge.height = static_cast<std::uint16_t>(bh);
    badge.pixels.assign(static_cast<std::size_t>(bw) * static_cast<std::size_t>(bh) * 4u, 0u);
    auto put_badge_px = [&](int lx, int ly, std::uint8_t r, std::uint8_t g, std::uint8_t b,
                            std::uint8_t a) {
        if (lx < 0 || ly < 0 || lx >= bw || ly >= bh) return;
        const std::size_t o =
            (static_cast<std::size_t>(ly) * static_cast<std::size_t>(bw) +
             static_cast<std::size_t>(lx)) * 4u;
        badge.pixels[o + 0] = r;
        badge.pixels[o + 1] = g;
        badge.pixels[o + 2] = b;
        badge.pixels[o + 3] = a;
    };
    // Downward pointer pin anchoring the deposit marker squarely onto its mountain tile
    for (int py = 0; py <= 10; ++py) {
        const int half = std::max(0, (10 - py) / 2);
        for (int dx = -half - 1; dx <= half + 1; ++dx) {
            const bool edge = (std::abs(dx) > half);
            put_badge_px(lcx + dx, lcy + 13 + py, edge ? 18 : br, edge ? 14 : bg,
                         edge ? 10 : bb, 240);
        }
    }
    for (int dy = -kHalfH - 1; dy <= kHalfH + 1; ++dy) {
        for (int dx = -half_w - 1; dx <= half_w + 1; ++dx) {
            const int adx = std::abs(dx);
            const int ady = std::abs(dy);
            if (adx + ady > half_w + kHalfH - 2) {
                continue;
            }
            const bool outer = (adx >= half_w || ady >= kHalfH || adx + ady >= half_w + kHalfH - 3);
            const bool rim = !outer && (adx == half_w - 1 || ady == kHalfH - 1 ||
                                        adx + ady == half_w + kHalfH - 4);
            if (outer) {
                put_badge_px(lcx + dx, lcy + dy, 16, 12, 8, 242);
            } else if (rim) {
                put_badge_px(lcx + dx, lcy + dy, br, bg, bb, 255);
            } else {
                put_badge_px(lcx + dx, lcy + dy, 30, 24, 18, 238);
            }
        }
    }
    // Blit crisp area-filtered downsampled ore icon (cached per icon_tex, U-04: replaces nearest
    // 50x50 -> 22x22 sampling that distorted rock salt crystal 687 into a face-like artifact).
    int ltx = lcx - label_w / 2;
    if (icon != nullptr && icon->width > 0 && icon->height > 0) {
        static std::unordered_map<std::uint64_t, anno::assets::Rgba> s_ore_icon_cache;
        const std::uint64_t ckey =
            (static_cast<std::uint64_t>(static_cast<std::uint32_t>(icon_tex)) << 32) |
            (static_cast<std::uint64_t>(icon->width) << 16) |
            static_cast<std::uint64_t>(kIconSz);
        auto [cit, inserted] = s_ore_icon_cache.try_emplace(ckey);
        if (inserted) {
            anno::assets::Rgba& scaled = cit->second;
            scaled.width = kIconSz;
            scaled.height = kIconSz;
            scaled.pixels.assign(static_cast<std::size_t>(kIconSz) * kIconSz * 4u, 0u);
            const double sx_scale = static_cast<double>(icon->width) / static_cast<double>(kIconSz);
            const double sy_scale = static_cast<double>(icon->height) / static_cast<double>(kIconSz);
            for (int py = 0; py < kIconSz; ++py) {
                const int sy0 = static_cast<int>(std::floor(py * sy_scale));
                const int sy1 = std::min<int>(static_cast<int>(icon->height),
                                              std::max(sy0 + 1, static_cast<int>(std::ceil((py + 1) * sy_scale))));
                for (int px = 0; px < kIconSz; ++px) {
                    const int sx0 = static_cast<int>(std::floor(px * sx_scale));
                    const int sx1 = std::min<int>(static_cast<int>(icon->width),
                                                  std::max(sx0 + 1, static_cast<int>(std::ceil((px + 1) * sx_scale))));
                    double r_sum = 0.0, g_sum = 0.0, b_sum = 0.0, a_sum = 0.0, w_sum = 0.0;
                    for (int sy = sy0; sy < sy1; ++sy) {
                        for (int sx = sx0; sx < sx1; ++sx) {
                            const std::size_t so =
                                (static_cast<std::size_t>(sy) * icon->width +
                                 static_cast<std::size_t>(sx)) * 4u;
                            const double a = static_cast<double>(icon->pixels[so + 3]);
                            r_sum += static_cast<double>(icon->pixels[so + 0]) * a;
                            g_sum += static_cast<double>(icon->pixels[so + 1]) * a;
                            b_sum += static_cast<double>(icon->pixels[so + 2]) * a;
                            a_sum += a;
                            w_sum += 1.0;
                        }
                    }
                    const std::size_t dof =
                        (static_cast<std::size_t>(py) * kIconSz + static_cast<std::size_t>(px)) * 4u;
                    if (a_sum > 0.0 && w_sum > 0.0) {
                        scaled.pixels[dof + 0] = static_cast<std::uint8_t>(
                            std::clamp(std::lround(r_sum / a_sum), 0L, 255L));
                        scaled.pixels[dof + 1] = static_cast<std::uint8_t>(
                            std::clamp(std::lround(g_sum / a_sum), 0L, 255L));
                        scaled.pixels[dof + 2] = static_cast<std::uint8_t>(
                            std::clamp(std::lround(b_sum / a_sum), 0L, 255L));
                        scaled.pixels[dof + 3] = static_cast<std::uint8_t>(
                            std::clamp(std::lround(a_sum / w_sum), 0L, 255L));
                    }
                }
            }
        }
        const anno::assets::Rgba& filtered = cit->second;
        const int ix0 = lcx - half_w + 5;
        const int iy0 = lcy - kIconSz / 2;
        for (int py = 0; py < kIconSz; ++py) {
            const int dy_p = iy0 + py;
            if (dy_p < 0 || dy_p >= bh) continue;
            for (int px = 0; px < kIconSz; ++px) {
                const int dx_p = ix0 + px;
                if (dx_p < 0 || dx_p >= bw) continue;
                const std::size_t so =
                    (static_cast<std::size_t>(py) * kIconSz + static_cast<std::size_t>(px)) * 4u;
                const std::uint8_t sa = filtered.pixels[so + 3];
                if (sa <= 16u) continue;
                const std::size_t doff =
                    (static_cast<std::size_t>(dy_p) * static_cast<std::size_t>(bw) +
                     static_cast<std::size_t>(dx_p)) * 4u;
                const unsigned a = sa;
                const unsigned inv = 255u - a;
                badge.pixels[doff + 0] = static_cast<std::uint8_t>(
                    (filtered.pixels[so + 0] * a + badge.pixels[doff + 0] * inv) / 255u);
                badge.pixels[doff + 1] = static_cast<std::uint8_t>(
                    (filtered.pixels[so + 1] * a + badge.pixels[doff + 1] * inv) / 255u);
                badge.pixels[doff + 2] = static_cast<std::uint8_t>(
                    (filtered.pixels[so + 2] * a + badge.pixels[doff + 2] * inv) / 255u);
                badge.pixels[doff + 3] = std::max(badge.pixels[doff + 3], sa);
            }
        }
        ltx = ix0 + kIconSz + 4;
    }
    const int lty = lcy - 6;
    if (ltx >= 0 && lty >= 0 && ltx + label_w <= bw && lty + 14 <= bh) {
        anno::ui::UiCanvas oc(badge);
        oc.draw_text(ltx, lty, label, anno::ui::Color{br, bg, bb, 255}, 1, false);
    }
    return slot->second;
}

/// Without the GPU: composited strictly under transparent overlay pixels (alpha == 0), so no text
/// or icon pixel ever bleeds over the right HUD sidebar chrome.
void draw_ore_badge_under(anno::assets::Rgba& dst, std::pair<int, int> position,
                          const anno::app::GameSessionDriver::OreMarker& ore,
                          anno::app::UiTexCache* tex_cache = nullptr) {
    const auto& [badge, anchor_x, anchor_y] = ore_badge(ore, tex_cache);
    const int bw = badge.width, bh = badge.height;
    const int ox = position.first - anchor_x;
    const int oy = position.second - anchor_y;
    for (int ly = 0; ly < bh; ++ly) {
        const std::size_t row = static_cast<std::size_t>(ly) * static_cast<std::size_t>(bw) * 4u;
        for (int lx = 0; lx < bw; ++lx) {
            const std::size_t o = row + static_cast<std::size_t>(lx) * 4u;
            const std::uint8_t sa = badge.pixels[o + 3];
            if (sa == 0u) continue;
            blend_under_pixel(dst, ox + lx, oy + ly, badge.pixels[o + 0], badge.pixels[o + 1],
                              badge.pixels[o + 2], sa);
        }
    }
}

/// Android: the picture's pixels as a share of the screen's, per axis (GraphicsSettings::render_percent).
[[maybe_unused]] float g_render_share = 1.0f;

/// The highest interface scale a profile may hold. Android goes past the History Edition's 2.0 on
/// large tablets; the screen's own limit is largest_ui_scale.
#ifdef __ANDROID__
constexpr float kMaxUiScale = 3.0f;
#else
constexpr float kMaxUiScale = 2.0f;
#endif

/// What other apps leave to the game's sound (anno::app::AudioFocus), set by GameActivity.
std::atomic<int> g_audio_focus{static_cast<int>(anno::app::AudioFocus::Full)};

/// How many times larger the hints over the map are written (1; by touch, a readable size).
int g_hint_scale = 1;

/// g_hint_scale, or less when `text` with its margins would be wider than the window.
int hint_scale_for(std::string_view text, int win_w) {
    int s = g_hint_scale;
    while (s > 1 && anno::ui::UiCanvas::measure_text(text, s) + 18 * s > win_w) {
        --s;
    }
    return s;
}

// 1:1 Anno 1503 History Edition 54x12 px segmented productivity bar directly above farm/plantation
// placement preview (chiseled metallic steel-blue frame, dark navy #00001f well, 10x4px segments
// with fixed red->orange->yellow->green gradient, or 2px dark-crimson sliver at 0% fertility).
void draw_farm_productivity_bar_under(anno::assets::Rgba& dst, const anno::app::PointerFrame& pf,
                                      double view_cx, double view_cy, int pct,
                                      const std::string& detail = {}) {
    const double lift_per_h = anno::render::pick_geometry(pf.group, 1.0).lift;
    const double scale = pf.map.scale > 0.0 ? pf.map.scale : 1.0;
    const auto [sx, sy] = tile_to_scene_px(view_cx, view_cy, pf.group);
    const double z = pf.scene
                         ? pf.scene->ground_height(static_cast<float>(view_cx),
                                                   static_cast<float>(view_cy))
                               .value_or(0.0f)
                         : 0.0;
    const int center_x = static_cast<int>(std::lround((sx - pf.map.x0) * scale));
    const int roof_lift = static_cast<int>(std::lround(
        (pf.group == 0u ? 118.0 : (pf.group == 1u ? 62.0 : 34.0)) * scale));
    const int bx = center_x - 27;
    const int by =
        static_cast<int>(std::lround((sy - z * lift_per_h - pf.map.y0) * scale)) - roof_lift;
    constexpr int kW = 54;
    constexpr int kH = 12;
    if (bx < 4 || by < 4 || bx + kW >= static_cast<int>(dst.width) - 4 ||
        by + kH >= static_cast<int>(dst.height) - 4) {
        return;
    }
    // Render into a tiny local RGBA buffer first, then blit once with blend_under_pixel so
    // the dark-navy well never blocks subsequent colored segments from writing over it.
    std::array<std::uint8_t, static_cast<std::size_t>(kW) * kH * 4u> buf{};
    auto put = [&](int dx, int dy, std::uint8_t r, std::uint8_t g, std::uint8_t b) {
        if (dx < 0 || dy < 0 || dx >= kW || dy >= kH) {
            return;
        }
        const std::size_t off =
            (static_cast<std::size_t>(dy) * static_cast<std::size_t>(kW) +
             static_cast<std::size_t>(dx)) *
            4u;
        buf[off + 0] = r;
        buf[off + 1] = g;
        buf[off + 2] = b;
        buf[off + 3] = 255;
    };
    // Outer drop-shadow (bottom row dy=11, right col dx=53)
    for (int dx = 1; dx < kW; ++dx) put(dx, 11, 0, 0, 0);
    for (int dy = 1; dy < kH; ++dy) put(53, dy, 0, 0, 0);
    // Chiseled 3D metallic steel-blue outer bevel
    for (int dx = 0; dx <= 52; ++dx) put(dx, 0, 56, 116, 147);
    for (int dy = 0; dy <= 10; ++dy) put(0, dy, 93, 139, 130);
    for (int dx = 0; dx <= 52; ++dx) put(dx, 10, 58, 114, 149);
    for (int dy = 0; dy <= 10; ++dy) put(52, dy, 74, 126, 160);
    put(52, 10, 147, 165, 189); // corner metallic glint
    // Inner 1px border (black top/left/right, deep navy bottom)
    for (int dx = 1; dx <= 51; ++dx) put(dx, 1, 0, 0, 0);
    for (int dy = 1; dy <= 9; ++dy) {
        put(1, dy, 0, 0, 0);
        put(51, dy, 0, 0, 0);
    }
    for (int dx = 1; dx <= 51; ++dx) put(dx, 9, 0, 11, 45);
    // Unfilled solid dark-navy well (49x7: dx=2..50, dy=2..8)
    for (int dy = 2; dy <= 8; ++dy) {
        for (int dx = 2; dx <= 50; ++dx) {
            put(dx, dy, 0, 0, 31);
        }
    }
    static constexpr std::array<std::array<std::uint8_t, 3>, 10> kRamp = {{
        {219, 26, 35},  // 10% crimson red
        {245, 22, 30},  // 20% bright red
        {211, 53, 23},  // 30% red-orange
        {228, 97, 11},  // 40% deep orange
        {218, 123, 28}, // 50% amber-orange
        {218, 164, 9},  // 60% gold
        {206, 226, 65}, // 70% yellow-chartreuse
        {180, 230, 37}, // 80% lime-yellow
        {113, 245, 40}, // 90% bright lime-green
        {36, 251, 7},   // 100% vivid pure green
    }};
    const int clamped = std::clamp(pct, 0, 100);
    const int segs = (clamped == 0) ? 0 : std::clamp((clamped + 5) / 10, 1, 10);
    if (segs == 0) {
        // HE 0% fertility: 2px wide dark-crimson sliver (#9d0a11) at far left
        for (int dy = 2; dy <= 8; ++dy) {
            const std::uint8_t r = (dy == 2) ? 118 : 157;
            const std::uint8_t g = (dy == 2) ? 8 : 10;
            const std::uint8_t b = (dy == 2) ? 13 : 17;
            put(2, dy, r, g, b);
            put(3, dy, r, g, b);
        }
    } else {
        for (int s = 0; s < segs; ++s) {
            const auto& col = kRamp[static_cast<std::size_t>(s)];
            const int x0 = 2 + s * 5;
            for (int dy = 2; dy <= 8; ++dy) {
                const std::uint8_t r = (dy == 2) ? static_cast<std::uint8_t>((col[0] * 3u) / 4u) : col[0];
                const std::uint8_t g = (dy == 2) ? static_cast<std::uint8_t>((col[1] * 3u) / 4u) : col[1];
                const std::uint8_t b = (dy == 2) ? static_cast<std::uint8_t>((col[2] * 3u) / 4u) : col[2];
                for (int k = 0; k < 4; ++k) {
                    put(x0 + k, dy, r, g, b);
                }
            }
            if (s + 1 < segs) {
                for (int dy = 2; dy <= 8; ++dy) {
                    put(x0 + 4, dy, 0, 0, 0);
                }
            }
        }
    }
    for (int dy = 0; dy < kH; ++dy) {
        for (int dx = 0; dx < kW; ++dx) {
            const std::size_t off =
                (static_cast<std::size_t>(dy) * static_cast<std::size_t>(kW) +
                 static_cast<std::size_t>(dx)) *
                4u;
            if (buf[off + 3] > 0) {
                blend_under_pixel(dst, bx + dx, by + dy, buf[off + 0], buf[off + 1], buf[off + 2],
                                  buf[off + 3]);
            }
        }
    }
    if (!detail.empty()) {
        anno::ui::UiCanvas tc(dst);
        const int hs = hint_scale_for(detail, static_cast<int>(dst.width));
        const int dw = anno::ui::UiCanvas::measure_text(detail, hs) + 12 * hs;
        const int dh = 18 * hs;
        const int dx0 = std::clamp(center_x - dw / 2, 4, std::max(4, static_cast<int>(dst.width) - dw - 4));
        const int dy0 = std::clamp(by - dh - 3, 4, std::max(4, static_cast<int>(dst.height) - dh - 4));
        const anno::ui::Rect r{dx0, dy0, dw, dh};
        tc.fill_rect(r, anno::ui::Color{24, 18, 12, 224});
        tc.stroke_rect(r, anno::ui::theme::kGoldBorder, 1);
        tc.draw_text(dx0 + 6 * hs, dy0 + 3 * hs, detail, anno::ui::theme::kGoldBright, hs, true);
    }
}

// J5: Draws golden floating route buoys along a selected ship's automated trade route (f_06h25m45s)
void draw_trade_route_buoys_under(anno::assets::Rgba& dst, const anno::app::PointerFrame& pf,
                                  const std::vector<anno::sim::TileXY>& stops, bool paused,
                                  const auto& ensure_overlay_copied) {
    if (stops.size() < 2) {
        return;
    }
    const double scale = pf.map.scale > 0.0 ? pf.map.scale : 1.0;
    auto proj_sea = [&](double wx, double wy) -> std::pair<int, int> {
        const auto [sx, sy] = anno::render::corner_point(
            wx + 0.5, wy + 0.5, static_cast<double>(anno::render::kSeaLevel), pf.geometry);
        return {static_cast<int>(std::lround((sx - pf.map.x0) * scale)),
                static_cast<int>(std::lround((sy - pf.map.y0) * scale))};
    };
    const std::uint8_t br = paused ? 220 : 250;
    const std::uint8_t bg = paused ? 150 : 212;
    const std::uint8_t bb = paused ? 64 : 52;
    auto draw_buoy = [&](int cx, int cy, int rad) {
        if (cx < -rad || cy < -rad || cx >= static_cast<int>(dst.width) + rad ||
            cy >= static_cast<int>(dst.height) + rad) {
            return;
        }
        ensure_overlay_copied();
        for (int dy = -rad; dy <= rad; ++dy) {
            for (int dx = -rad; dx <= rad; ++dx) {
                if (dx * dx + dy * dy <= rad * rad) {
                    const bool rim = (dx * dx + dy * dy >= (rad - 1) * (rad - 1));
                    blend_under_pixel(dst, cx + dx, cy + dy, rim ? 42 : br, rim ? 26 : bg,
                                      rim ? 12 : bb, 235);
                }
            }
        }
    };
    for (std::size_t i = 0; i < stops.size(); ++i) {
        const auto& a = stops[i];
        const auto& b = stops[(i + 1) % stops.size()];
        const double dist = std::hypot(static_cast<double>(b.x - a.x),
                                       static_cast<double>(b.y - a.y));
        const int n_buoys = std::clamp(static_cast<int>(dist / 6.0), 2, 24);
        for (int k = 1; k < n_buoys; ++k) {
            const double t = static_cast<double>(k) / static_cast<double>(n_buoys);
            const auto [bx, by] = proj_sea(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t);
            draw_buoy(bx, by, 4);
        }
        const auto [px, py] = proj_sea(a.x, a.y);
        draw_buoy(px, py, 6);
    }
}

fs::path find_ui_data_dir() {
    std::vector<fs::path> candidates;
    auto push_exe_rel = [&](const fs::path& exe_dir) {
        if (exe_dir.empty()) {
            return;
        }
        candidates.push_back(exe_dir / "data" / "ui");
        candidates.push_back(exe_dir / ".." / ".." / ".." / ".." / ".." / "data" / "ui");
        candidates.push_back(exe_dir / ".." / ".." / ".." / ".." / "data" / "ui");
        candidates.push_back(exe_dir / ".." / ".." / ".." / "data" / "ui");
    };
#ifdef _WIN32
    wchar_t mod_buf[MAX_PATH] = {};
    if (const DWORD n = GetModuleFileNameW(nullptr, mod_buf, MAX_PATH); n > 0 && n < MAX_PATH) {
        push_exe_rel(fs::path(mod_buf).parent_path());
    }
#endif
    if (const char* base = SDL_GetBasePath(); base != nullptr && *base != '\0') {
        push_exe_rel(anno::app::utf8_path(base));
    }
    candidates.push_back(fs::current_path() / "data" / "ui");
    candidates.push_back(fs::path("data/ui"));
    std::error_code ec;
    for (const auto& c : candidates) {
        if (fs::exists(c / "hud.txt", ec) && fs::exists(c / "construction.txt", ec) &&
            fs::exists(c / "masks.txt", ec) && fs::exists(c / "minimap.txt", ec)) {
            return fs::weakly_canonical(c, ec);
        }
    }
    return {};
}

/// The burning-building loop made with tools/fire_showcase. Empty without it: the original's fire
/// is drawn then.
anno::assets::Rgba read_building_fire() {
    anno::assets::Rgba sheet;
#if SDL_VERSION_ATLEAST(3, 4, 0) // SDL_LoadPNG
    const fs::path path = find_ui_data_dir().parent_path() / "effects" / "building_fire.png";
    SDL_Surface* png = SDL_LoadPNG(anno::app::to_utf8(path).c_str());
    SDL_Surface* rgba = png != nullptr ? SDL_ConvertSurface(png, SDL_PIXELFORMAT_RGBA32) : nullptr;
    if (rgba != nullptr && rgba->w <= UINT16_MAX && rgba->h <= UINT16_MAX) {
        sheet.width = static_cast<std::uint16_t>(rgba->w);
        sheet.height = static_cast<std::uint16_t>(rgba->h);
        const auto* row = static_cast<const std::uint8_t*>(rgba->pixels);
        for (int y = 0; y < rgba->h; ++y, row += rgba->pitch) {
            sheet.pixels.insert(sheet.pixels.end(), row, row + rgba->w * 4);
        }
    } else {
        std::fprintf(stderr, "open1503: %s not usable (%s); drawing the original fire\n",
                     anno::app::to_utf8(path).c_str(), SDL_GetError());
    }
    SDL_DestroySurface(rgba);
    SDL_DestroySurface(png);
#endif
    return sheet;
}

const char* reject_reason_text(anno::sim::Reject r) {
    const bool de = anno::ui::is_german();
    switch (r) {
    case anno::sim::Reject::None:
        return "OK";
    case anno::sim::Reject::CannotAfford:
        return de ? "Nicht genug Gold oder Baumaterial" : "Not enough gold or building materials";
    case anno::sim::Reject::TileNotOwned:
        return de ? "Au\xC3\x9F""erhalb Ihres Einflussbereichs" : "Outside your city's market territory";
    case anno::sim::Reject::Occupied:
        return de ? "Durch Geb\xC3\xA4ude oder Objekt blockiert"
                  : "Blocked by an existing building or object";
    case anno::sim::Reject::TerrainRefused:
        return de ? "Ung\xC3\xBCltiges Gel\xC3\xA4nde (ebenes Land, K\xC3\xBCste oder Vorkommen n\xC3\xB6tig)"
                  : "Invalid terrain (requires flat ground, coast, or deposit)";
    case anno::sim::Reject::OutOfIsland:
        return de ? "Au\xC3\x9F""erhalb der Inselgrenzen" : "Outside island bounds";
    case anno::sim::Reject::NotResearched:
        return de ? "Noch nicht freigeschaltet" : "Not yet unlocked";
    case anno::sim::Reject::OutOfRange:
        return de ? "Zu weit entfernt" : "Too far away";
    case anno::sim::Reject::NotWeakened:
        return de ? "Erst fast zerst\xC3\xB6ren, dann \xC3\xBC" "berbauen"
                  : "Nearly destroy it first, then build over it";
    case anno::sim::Reject::OwnCityOnIsland:
        return de ? "Sie haben bereits eine Siedlung auf dieser Insel"
                  : "You already have a settlement on this island";
    case anno::sim::Reject::SiteOwned:
        return de ? "K\xC3\xBCste geh\xC3\xB6rt bereits einer anderen Siedlung"
                  : "Coast already claimed by another settlement";
    case anno::sim::Reject::FigureInTheWay:
        return de ? "Ein Schiff oder eine Figur ist im Weg" : "A ship or unit is standing in the way";
    default:
        return de ? "Hier kann nicht gebaut werden" : "Cannot build on this tile";
    }
}

const char* field_reject_reason_text(anno::sim::Reject r, bool dry_soil, bool climate_mismatch) {
    const bool de = anno::ui::is_german();
    if (climate_mismatch) {
        return de ? "Klima auf dieser Insel f\xC3\xBCr diese Pflanze ungeeignet"
                  : "Incompatible climate on this island for this crop";
    }
    if (dry_soil) {
        return de ? "Boden auf diesem Feld ist zu trocken / karg"
                  : "Soil is too dry / barren on this tile";
    }
    return reject_reason_text(r);
}

std::string next_save_slot_name(std::string_view current,
                                const std::vector<anno::ui::SaveSlotInfo>& saves) {
    auto exists_ci = [&](std::string_view cand) {
        for (const auto& s : saves) {
            if (s.name.size() != cand.size()) {
                continue;
            }
            bool eq = true;
            for (std::size_t i = 0; i < cand.size(); ++i) {
                const auto a = static_cast<unsigned char>(s.name[i]);
                const auto b = static_cast<unsigned char>(cand[i]);
                if (std::tolower(a) != std::tolower(b)) {
                    eq = false;
                    break;
                }
            }
            if (eq) {
                return true;
            }
        }
        return false;
    };
    const std::string base_clean = anno::ui::sanitize_save_slot_name(current);
    std::size_t split = base_clean.size();
    while (split > 0 && std::isdigit(static_cast<unsigned char>(base_clean[split - 1]))) {
        --split;
    }
    std::string prefix = base_clean;
    std::uint64_t num = 1u;
    if (split < base_clean.size()) {
        prefix = base_clean.substr(0, split);
        try {
            num = std::stoull(base_clean.substr(split));
        } catch (...) {
            num = 1u;
        }
    } else if (!prefix.empty() && prefix.back() != '_') {
        prefix.push_back('_');
    }
    for (int tries = 0; tries < 999; ++tries) {
        ++num;
        std::string cand = prefix + std::to_string(num);
        if (!exists_ci(cand)) {
            return cand;
        }
    }
    return prefix + std::to_string(num + 1u);
}

anno::app::OutlineProjection make_outline_projection(const anno::app::PointerFrame& pf,
                                                     std::optional<anno::sim::TileXY> ref_tile,
                                                     bool sea_plane_only = false) {
    anno::app::OutlineProjection p;
    p.geometry = pf.geometry;
    p.map = pf.map;
    p.rounding = {0.0, 0.0};
    if (pf.scene && ref_tile) {
        for (std::size_t k = 0; k < pf.scene->islands.size(); ++k) {
            const auto& isl = pf.scene->islands[k];
            if (ref_tile->x >= isl.x && ref_tile->y >= isl.y &&
                ref_tile->x < isl.x + static_cast<std::int32_t>(isl.width) &&
                ref_tile->y < isl.y + static_cast<std::int32_t>(isl.height)) {
                p.rounding = anno::app::placement_rounding(*pf.scene, k, pf.group,
                                                           pf.geometry.tile_w);
                break;
            }
        }
    }
    const auto sc = pf.scene;
    p.height = [sc, sea_plane_only](double u, double v) -> double {
        constexpr double kSea = static_cast<double>(anno::render::kSeaLevel);
        if (sea_plane_only || !sc) {
            return kSea;
        }
        const auto gh = sc->ground_height(static_cast<float>(u), static_cast<float>(v));
        return (gh && *gh > 0.0f) ? static_cast<double>(*gh) : kSea;
    };
    return p;
}

std::vector<anno::app::LiveFigureSnapshot>
rotate_snapshots_for_view(const std::vector<anno::app::LiveFigureSnapshot>& figs, int world_w,
                          int world_h, std::uint8_t cam_rot) {
    if ((cam_rot & 3u) == 0u || world_w <= 0 || world_h <= 0) {
        return figs;
    }
    std::vector<anno::app::LiveFigureSnapshot> out = figs;
    for (auto& f : out) {
        const double wx = static_cast<double>(f.pos.x) / 256.0;
        const double wy = static_cast<double>(f.pos.y) / 256.0;
        const auto [vx, vy] = anno::app::world_to_view_pt(wx, wy, world_w, world_h, cam_rot);
        f.pos.x = static_cast<std::int32_t>(std::llround(vx * 256.0));
        f.pos.y = static_cast<std::int32_t>(std::llround(vy * 256.0));
        f.dir16 = anno::app::world_to_view_dir16(f.dir16, cam_rot);
    }
    return out;
}

// Cached view-space owned territory tile map (1 byte/tile, uploaded to GPU only on
// territory/rotation/world change -> zero per-frame CPU or PCIe work during pan).
struct TerritoryMapCache {
    std::vector<std::uint8_t> tiles;
    std::uint32_t w = 0, h = 0;
    std::uint64_t world_gen = 0, territory_ver = 0, rev = 0;
    std::uint32_t local_player = 0;
    std::uint8_t cam_rot = 0;
    int world_w = 0, world_h = 0;
    bool valid = false;

    void invalidate_world() {
        valid = false;
        world_gen = 0;
        territory_ver = 0;
    }

    void ensure(const anno::app::TerritoryView& tv, const anno::sim::World* world,
                std::uint32_t player, int ww, int wh, std::uint8_t rot, std::uint64_t wgen) {
        if (valid && world_gen == wgen && territory_ver == tv.version && local_player == player &&
            world_w == ww && world_h == wh && cam_rot == rot) {
            return;
        }
        tiles = anno::app::build_territory_tile_map(tv, world, player, ww, wh, rot, w, h);
        world_gen = wgen;
        territory_ver = tv.version;
        local_player = player;
        world_w = ww;
        world_h = wh;
        cam_rot = rot;
        valid = true;
        ++rev;
    }
};

// Cached in-range highlighted buildings (+ southern-rim roof-tip dimmers) for Pass 2d.
struct RangeBuildingsCache {
    std::vector<anno::render::HighlightedBuilding> buildings;
    std::uint64_t world_gen = 0, rev = 0;
    std::uint64_t sel_id = 0;
    std::uint32_t radius = 0;
    std::uint8_t cam_rot = 0;
    bool rim = false;
    bool valid = false;

    void invalidate_world() {
        valid = false;
        world_gen = 0;
        buildings.clear();
    }

    void ensure(const anno::sim::World& world, anno::sim::PlayerId viewer,
                anno::sim::BuildingId bid, anno::sim::TypeId btype,
                const anno::sim::SearchArea& world_area, int ww, int wh, std::uint8_t rot,
                bool include_rim, std::uint64_t wgen) {
        if (valid && world_gen == wgen && sel_id == bid.v && radius == world_area.radius &&
            cam_rot == rot && rim == include_rim) {
            return;
        }
        const anno::sim::BuildingType* sel_bt = world.types().find(btype);
        buildings = anno::app::collect_range_buildings(world, viewer, world_area, ww, wh, rot,
                                                       include_rim, bid, sel_bt);
        world_gen = wgen;
        sel_id = bid.v;
        radius = world_area.radius;
        cam_rot = rot;
        rim = include_rim;
        valid = true;
        ++rev;
    }
};

// Depth-clips coastal/Kontor placement previews against the scene's exact terrain depth buffer &
// sea waterline (matching built Scene::objects_draws so underground pilings never poke over hills!).
bool draw_depth_clipped_preview_under(anno::assets::Rgba& overlay, const anno::app::PointerFrame& pf,
                                      const anno::render::Scene& scene,
                                      const std::vector<anno::render::SpriteDraw>& sprites,
                                      std::size_t group) {
    if (sprites.empty() || !scene.depth_test || group >= anno::render::kGroups) {
        return false;
    }
    int x0 = std::numeric_limits<int>::max(), y0 = std::numeric_limits<int>::max();
    int x1 = std::numeric_limits<int>::min(), y1 = std::numeric_limits<int>::min();
    for (const auto& d : sprites) {
        const auto r = d.rect();
        x0 = std::min(x0, r[0]);
        y0 = std::min(y0, r[1]);
        x1 = std::max(x1, r[0] + r[2]);
        y1 = std::max(y1, r[1] + r[3]);
    }
    if (x0 >= x1 || y0 >= y1) {
        return false;
    }
    auto dt = scene.depth_target(anno::render::Rect{x0, y0, x1 - x0, y1 - y0}, group);
    if (!dt) {
        return false;
    }
    const std::int64_t sea_h = anno::render::depth::sea_h64(scene.shore_height);
    const int W = static_cast<int>(overlay.width);
    const int H = static_cast<int>(overlay.height);
    const double sc = pf.map.scale;

    for (const auto& d : sprites) {
        if (d.frame == nullptr) {
            continue;
        }
        const auto img = scene.sprites.get(scene.anlagen, d.key, *d.frame);
        if (!img || img->pixels.empty()) {
            continue;
        }
        const bool is_sh = d.is_shadow();
        const auto dd = !is_sh ? anno::render::depth::draw(dt->params, d.anchor.second, d.height,
                                                           d.frame->format(), d.frame->anchor_y)
                               : anno::render::depth::Draw{};
        const int bx = d.anchor.first - d.frame->anchor_x;
        const int by = d.anchor.second - d.frame->anchor_y;
        const int sw = static_cast<int>(img->width);
        const int sh = static_cast<int>(img->height);
        for (int row = 0; row < sh; ++row) {
            const int sy = by + row;
            const std::int32_t sea_d =
                anno::render::depth::at(dt->params, 2 * std::int64_t{sy} + 1, sea_h);
            const int py0 = std::max(0, static_cast<int>(std::floor((sy - pf.map.y0) * sc)));
            const int py1 = std::min(H, static_cast<int>(std::ceil((sy + 1 - pf.map.y0) * sc)));
            if (py0 >= py1) {
                continue;
            }
            for (int col = 0; col < sw; ++col) {
                const std::size_t soff =
                    (static_cast<std::size_t>(row) * static_cast<std::size_t>(sw) +
                     static_cast<std::size_t>(col)) *
                    4u;
                std::uint8_t sa = img->pixels[soff + 3];
                if (sa == 0u) {
                    continue;
                }
                const int sx = bx + col;
                if (!is_sh) {
                    if (!anno::render::depth::test(*dt, sx, sy, *img, col, row, dd)) {
                        continue; // occluded behind terrain hillside!
                    }
                    if (dd.rule.cls != anno::render::depth::Class::None) {
                        const std::size_t k =
                            static_cast<std::size_t>(row) * static_cast<std::size_t>(sw) +
                            static_cast<std::size_t>(col);
                        const std::uint8_t z = k < img->z.size() ? img->z[k] : std::uint8_t{0};
                        const std::int32_t pd = anno::render::depth::pixel(
                            dt->params, dd, row, 2 * std::int64_t{sy} + 1, z);
                        if (pd >= sea_d) {
                            sa = static_cast<std::uint8_t>((sa * 3u) / 10u); // submerged pilings under water
                        }
                    }
                    if (d.ghost_mode == 1u) {
                        sa = static_cast<std::uint8_t>((sa * 184u) / 255u);
                    } else if (d.ghost_mode == 2u) {
                        sa = static_cast<std::uint8_t>((sa * 166u) / 255u);
                    }
                } else {
                    sa = (d.ghost_mode != 0u) ? 48u : 96u;
                }
                std::uint8_t sr = is_sh ? 0u : img->pixels[soff + 0];
                std::uint8_t sg = is_sh ? 0u : img->pixels[soff + 1];
                std::uint8_t sb = is_sh ? 0u : img->pixels[soff + 2];
                if (!is_sh && d.ghost_mode == 2u) {
                    sr = static_cast<std::uint8_t>(std::min<unsigned>(255u, (sr * 130u + 245u * 125u) / 255u));
                    sg = static_cast<std::uint8_t>((sg * 115u + 58u * 140u) / 255u);
                    sb = static_cast<std::uint8_t>((sb * 115u + 48u * 140u) / 255u);
                }
                const int px0 = std::max(0, static_cast<int>(std::floor((sx - pf.map.x0) * sc)));
                const int px1 = std::min(W, static_cast<int>(std::ceil((sx + 1 - pf.map.x0) * sc)));
                for (int py = py0; py < py1; ++py) {
                    std::uint8_t* prow =
                        &overlay.pixels[static_cast<std::size_t>(py) * static_cast<std::size_t>(W) * 4u];
                    for (int px = px0; px < px1; ++px) {
                        std::uint8_t* dst = prow + px * 4;
                        if (dst[3] >= 250u) {
                            continue; // never overwrite opaque HUD chrome
                        }
                        if (sa == 255u) {
                            dst[0] = sr;
                            dst[1] = sg;
                            dst[2] = sb;
                            dst[3] = 255u;
                        } else {
                            const unsigned out_a =
                                sa + (static_cast<unsigned>(dst[3]) * (255u - sa)) / 255u;
                            if (out_a > 0u) {
                                const unsigned inv_da =
                                    (static_cast<unsigned>(dst[3]) * (255u - sa)) / 255u;
                                dst[0] = static_cast<std::uint8_t>((sr * sa + dst[0] * inv_da) / out_a);
                                dst[1] = static_cast<std::uint8_t>((sg * sa + dst[1] * inv_da) / out_a);
                                dst[2] = static_cast<std::uint8_t>((sb * sa + dst[2] * inv_da) / out_a);
                                dst[3] = static_cast<std::uint8_t>(out_a);
                            }
                        }
                    }
                }
            }
        }
    }
    return true;
}

// 1:1 Anno 1503 History Edition in-game HUD shell backed directly by anno_app_core's data/ui/
// layouts, UiTexCache, ConstructionMenu, HudTabs, FertilityRow, Minimap, and UiLayerScaler.
struct HeHudShell {
    bool ok = false;
    anno::app::HudLayout hud;
    anno::app::ConstructionLayout construction;
    anno::app::MaskLayout masks;
    anno::app::MinimapConfig minimap_cfg;
    std::optional<anno::app::UiTexCache> tex_cache;
    std::unique_ptr<anno::app::ConstructionMenu> menu;
    std::unique_ptr<anno::app::HudTabs> tabs;
    anno::app::FertilityRow fertility_row;
    anno::app::UiScaleRule scale_rule;

    // Interactive HUD state
    bool construction_open = false;
    std::string open_category = "public";
    bool placement_open = false;
    std::optional<anno::sim::TypeId> hovered_build_type;
    bool hovered_build_locked = false;
    std::string hovered_build_lock_reason;
    anno::app::HeSelectionState sel_state;
    double minimap_zoom = 1.0;

    // Cached minimap artifacts (rebuilt only when world/territory/window change)
    std::uint64_t world_gen = 0;
    anno::app::MinimapWorld minimap_world;
    anno::app::MinimapBase minimap_base;
    anno::app::MinimapOwnerRule owner_rule;
    std::vector<std::array<std::uint8_t, 4>> palette;
    std::vector<std::uint16_t> image;
    std::uint64_t territory_version = 0;
    std::array<anno::assets::Rgba, 4> rasters;
    std::array<int, 4> raster_ui_w{{-1, -1, -1, -1}};
    std::array<anno::app::MinimapWindow, 4> raster_window{};
    anno::app::MinimapOverlay minimap_overlay;

    // Cached composed HUD layer + scaled frame-sized layer (avoids 170 Hz full-screen CPU redraws)
    anno::assets::Rgba base_canvas;
    anno::app::UiLayerScaler scaler;
    const anno::assets::Rgba* cached_scaled = nullptr;
    // Set by the GPU path: compose() returns base_canvas at its own size and the GPU stretches it
    // (GpuFrame::set_ui_overlay_rect with last_t's rect). full() returns the window-sized layer
    // cached by revision for frames that draw floating UI / build outlines onto a copy.
    bool gpu_stretch = false;
    anno::app::UiTransform last_t{};
    /// The row at the top left, in units of the HUD layer.
    struct TopRow {
        anno::ui::Rect stats, pause, clock; ///< by touch, the clock also changes the speed
        std::optional<anno::ui::Rect> fps;   ///< a click there opens the graphics options
        std::string stats_label, pause_label;
        int font = 1;
        bool fps_low = true; ///< room for the lowest rate as well
        [[nodiscard]] int right() const { return fps ? fps->right() : clock.right(); }
        /// A finger may also land in the gaps, above the row and just below it.
        [[nodiscard]] static bool hit(const anno::ui::Rect& r, int x, int y) {
            return anno::ui::Rect{r.x - 3, 0, r.w + 6, r.bottom() + 6}.contains(x, y);
        }
    } row;
    /// HUD units per dp when played by touch (the row is then finger-sized), 0 with a mouse.
    float touch_dp = 0.0f;
    /// The buttons at the left edge when played by touch, in HUD units.
    std::vector<anno::app::TouchToolButton> side;
    std::vector<anno::app::TouchTool> side_tools;
    bool side_selecting = false;
    int safe_left = 0; ///< covered by a camera cutout
    void set_side(std::vector<anno::app::TouchTool> tools, bool selecting, int covered) {
        if (tools != side_tools || selecting != side_selecting || covered != safe_left) {
            side_tools = std::move(tools);
            side_selecting = selecting;
            safe_left = covered;
            side.clear(); // until they are drawn
            dirty = true;
        }
    }
    /// Finger-sized; the pictures' own 50 pixels, which stay sharp, where that comes close.
    [[nodiscard]] int side_size() const {
        const int size = static_cast<int>(std::lround(48.0f * touch_dp));
        return std::abs(size - 50) <= 6 ? 50 : size;
    }
    [[nodiscard]] int side_gap() const { return static_cast<int>(std::lround(8.0f * touch_dp)); }
    std::uint64_t full_cached_rev = 0;
    const anno::assets::Rgba* full_cached_ptr = nullptr;
    double last_minimap_ms = 0.0, last_draw_ms = 0.0, last_scale_ms = 0.0;
    int cached_win_w = 0;
    int cached_win_h = 0;
    bool dirty = true;
    std::uint64_t revision = 0;
    std::uint64_t last_compose_ms = 0;
    // Three times a second the layer is drawn again. Mostly only the minimap, the clock and the
    // frame rate differ: then only they are (a whole redraw took 20 ms on a tablet, a dropped frame).
    std::string last_key;          ///< everything the rest of the layer shows
    std::uint64_t last_whole_ms = 0;
    std::array<anno::app::UiClip, 2> last_parts{};
    bool last_marks_inside = false;
    std::uint64_t partial_from = 0; ///< the revision the last partial redraw changed, or 0
    std::uint32_t partial_rows = 0; ///< in the rows [0, partial_rows)
    double last_cam_tx = -1e9;
    double last_cam_ty = -1e9;
    std::uint8_t last_cam_rot = 0;
    std::size_t last_zoom_group = 99;
    double last_zoom_scale = -1.0;

    bool init(const fs::path& game_dir) {
        const fs::path dir = find_ui_data_dir();
        if (dir.empty()) {
            std::fprintf(stderr, "open1503: data/ui/ not found; falling back to legacy HUD\n");
            return false;
        }
        auto h = anno::app::load_hud_layout(dir / "hud.txt");
        auto c = anno::app::load_construction_layout(dir / "construction.txt");
        auto m = anno::app::load_mask_layout(dir / "masks.txt");
        auto mm = anno::app::load_minimap_config(dir / "minimap.txt");
        if (!h || !c || !m || !mm) {
            std::fprintf(stderr, "open1503: failed loading data/ui/: %s %s %s %s\n",
                         h ? "" : h.error().c_str(), c ? "" : c.error().c_str(),
                         m ? "" : m.error().c_str(), mm ? "" : mm.error().c_str());
            return false;
        }
        auto views = anno::app::hud_views(h.value());
        if (!views) {
            std::fprintf(stderr, "open1503: hud_views failed: %s\n", views.error().c_str());
            return false;
        }
        hud = std::move(h).value();
        construction = std::move(c).value();
        masks = std::move(m).value();
        minimap_cfg = std::move(mm).value();
        // Live gameplay minimap: always show all players' land-only building ranges in their
        // chosen banner colours (indices 1..10 -> kExtendedPlayerColours[0..9], 11 = unclaimed land).
        minimap_cfg.all_visible = true;
        minimap_cfg.colours.clear();
        minimap_cfg.colours.push_back(0xe6aa10u); // 0: no_colour fallback
        for (const auto& rgb : anno::assets::figure::kExtendedPlayerColours) {
            minimap_cfg.colours.push_back((std::uint32_t{rgb[0]} << 16) |
                                          (std::uint32_t{rgb[1]} << 8) | std::uint32_t{rgb[2]});
        }
        minimap_cfg.no_owner = static_cast<std::uint32_t>(minimap_cfg.colours.size()); // 11
        minimap_cfg.colours.push_back(0xb2ab00u); // unclaimed olive land
        minimap_cfg.overrides = {{minimap_cfg.no_owner, 2u, 0x664400u}};
        minimap_cfg.marker_list0 = 0xffe840u; // own scouts / land units (contrasts with all territory colours)
        minimap_cfg.marker_list1 = 0x00f0ffu; // own ships (vivid cyan contrasts with water & white viewport box)
        minimap_cfg.marker_others = 0xff3820u; // rival & trader ships (bright orange-red)
        minimap_cfg.marker_others_shown = true;
        minimap_zoom = minimap_cfg.zoom_start;
        palette = anno::app::minimap_palette(minimap_cfg);
        tex_cache.emplace(game_dir);
        for (const auto& e : hud.elements) {
            if (e.file.ends_with(".tex")) {
                tex_cache->prefetch_file(e.file); // read off the window thread during boot
            }
        }
        if (const auto* arrows = hud.element("info_preview_arrows");
            arrows != nullptr && arrows->figure) {
            tex_cache->prefetch_figure(static_cast<std::uint16_t>(*arrows->figure));
        }
        menu = std::make_unique<anno::app::ConstructionMenu>(hud, construction);
        tabs = std::make_unique<anno::app::HudTabs>(std::move(views).value());
        ok = true;
        dirty = true;
        std::fprintf(stderr, "open1503: 1:1 History Edition HUD loaded from %s\n",
                     dir.string().c_str());
        return true;
    }

    void reset_for_new_world() {
        world_gen = 0;
        territory_version = 0;
        minimap_base = {};
        image.clear();
        rasters.fill(anno::assets::Rgba{});
        raster_ui_w.fill(-1);
        minimap_zoom = minimap_cfg.zoom_start;
        construction_open = false;
        open_category = "public";
        placement_open = false;
        sel_state = {};
        fertility_row = {};
        if (tabs) {
            tabs->overview();
        }
        dirty = true;
        cached_scaled = nullptr;
        full_cached_rev = 0;
        full_cached_ptr = nullptr;
    }

    /// The composed HUD at window size (cached by revision when gpu_stretch returned base_canvas).
    const anno::assets::Rgba* full() {
        if (cached_scaled != &base_canvas || last_t.identity()) {
            return cached_scaled;
        }
        if (full_cached_rev == revision && full_cached_ptr != nullptr) {
            return full_cached_ptr;
        }
        full_cached_ptr = &scaler.scale(base_canvas, last_t);
        full_cached_rev = revision;
        return full_cached_ptr;
    }

    bool is_info_view() const { return !construction_open && tabs && tabs->view().name == "info"; }

    void mark_dirty() { dirty = true; }

    anno::app::UiTransform transform(int win_w, int win_h, float ui_scale_pref) const {
        // On wide sub-768p windows (e.g. 1280x720 or 1366x705 windowed), widen ui_w to match the
        // window's aspect ratio at ref_h (768) so the right sidebar stays flush with the window
        // edge instead of floating inward behind 40px letterbox margins.
        if (win_w > 0 && win_h > 0 && win_h < scale_rule.ref_h &&
            win_w * scale_rule.ref_h > win_h * scale_rule.ref_w) {
            anno::app::UiTransform t;
            t.client_w = win_w;
            t.client_h = win_h;
            t.ui_h = scale_rule.ref_h;
            t.ui_w = std::max(
                scale_rule.ref_w,
                static_cast<int>(std::lround(static_cast<double>(win_w) * scale_rule.ref_h /
                                             static_cast<double>(win_h))));
            t.s = 1.0f;
            t.k = static_cast<float>(win_h) / static_cast<float>(t.ui_h);
            t.off_x = 0;
            t.off_y = 0;
            t.draw_x0 = 0;
            t.draw_y0 = 0;
            t.draw_x1 = win_w;
            t.draw_y1 = win_h;
            return t;
        }
        // Match Anno 1503 History Edition: crisp 1:1 native pixel HUD at 1080p & 1440p (no 1.5x blur!);
        // only auto-scale to clean integer 2.0x on true 4K (>= 2100px tall) unless overridden.
        float setting = ui_scale_pref;
        if (win_h >= 2100 && setting <= 1.01f) {
            setting = 2.0f;
        }
        auto rule = scale_rule;
#ifdef __ANDROID__
        rule.force_one_max_h = 0; // phones are dense: scale below 1200 lines too, as far as it fits
        setting *= g_render_share; // the same size on the screen, whatever the picture's resolution
        rule.max_setting = anno::app::largest_ui_scale(win_w, win_h, kMaxUiScale, rule);
#endif
        return anno::app::he_ui_transform(win_w, win_h, setting, rule);
    }

    anno::app::UiMockSpec current_spec() const {
        anno::app::UiMockSpec spec;
        if (construction_open) {
            spec.kind = anno::app::UiMockScreen::Construction;
            spec.category = open_category;
        } else {
            spec.kind = anno::app::UiMockScreen::Hud;
            if (tabs) {
                spec.view = tabs->view().name;
                spec.subtab = tabs->subtab();
            }
        }
        return spec;
    }

    anno::app::UiHit hit_test(int win_w, int win_h, float ui_scale_pref, double px, double py,
                              bool paused, const anno::ui::GameHudView* game_hud = nullptr) const {
        if (!ok) {
            return {};
        }
        const auto t = transform(win_w, win_h, ui_scale_pref);
        const auto u = t.to_ui(px, py);
        if (!u) {
            return {};
        }
        const auto placement = anno::app::place_hud(hud, t.ui_w, t.ui_h);
        if (paused) {
            anno::app::UiHit h;
            h.chrome = true;
            if (const auto* pe = hud.element("pause_parchment");
                pe != nullptr && pe->has_pos && pe->has_size) {
                const int pdx = placement.dx / 2;
                const int pdy = placement.dy / 2;
                const auto [px0, py0] = placement.place(pe->anchor, pe->pos_x, pe->pos_y);
                const int cx0 = px0 + pdx;
                const int cy0 = py0 + pdy;
                if (u->first >= cx0 && u->second >= cy0 &&
                    u->first < cx0 + static_cast<int>(pe->size_w) &&
                    u->second < cy0 + static_cast<int>(pe->size_h)) {
                    h.ref = std::pair{u->first - (cx0 - pe->pos_x), u->second - (cy0 - pe->pos_y)};
                }
            }
            return h;
        }
        if (!paused && game_hud != nullptr &&
            anno::app::he_selection_subtab_hit(*game_hud, construction_open, is_info_view(),
                                               static_cast<double>(u->first - placement.dx),
                                               static_cast<double>(u->second))) {
            anno::app::UiHit h;
            h.chrome = true;
            h.ref = std::pair{u->first - placement.dx, u->second};
            return h;
        }
        const std::string panel =
            construction_open ? std::string("construction") : (tabs ? tabs->body() : std::string());
        std::optional<anno::app::UiRect> mm_rect;
        if (tex_cache) {
            const auto a = anno::app::minimap_click_area(minimap_cfg, t.ui_w);
            mm_rect = anno::app::UiRect{a.x, a.y, a.w, a.h};
        }
        return anno::app::ui_hit(hud, placement, u->first, u->second, paused, panel, mm_rect);
    }

    bool inside_element(const char* name, double ref_x, double ref_y) const {
        const auto* el = hud.element(name);
        return el != nullptr && el->has_pos && el->has_size && ref_x >= el->pos_x &&
               ref_x < el->pos_x + static_cast<double>(el->size_w) && ref_y >= el->pos_y &&
               ref_y < el->pos_y + static_cast<double>(el->size_h);
    }

    std::optional<int> subtab_at(double ref_x, double ref_y) const {
        if (!tabs) {
            return std::nullopt;
        }
        const auto& v = tabs->view();
        for (int k = 0; k < static_cast<int>(v.subtabs.size()); ++k) {
            const auto* el = anno::app::hud_subtab_element(hud, v.name, k);
            if (el != nullptr && el->has_pos && el->has_size && ref_x >= el->pos_x &&
                ref_x < el->pos_x + static_cast<double>(el->size_w) && ref_y >= el->pos_y &&
                ref_y < el->pos_y + static_cast<double>(el->size_h)) {
                return k;
            }
        }
        return std::nullopt;
    }

    anno::app::MinimapWindow minimap_window_for(double cam_tx, double cam_ty,
                                                std::uint8_t cam_rot = 0) const {
        const std::uint8_t rot = cam_rot & 3u;
        const auto [vx, vy] =
            rot == 0u ? std::pair{cam_tx, cam_ty}
                      : anno::app::world_to_view_pt(cam_tx, cam_ty,
                                                    static_cast<int>(minimap_world.w),
                                                    static_cast<int>(minimap_world.h), rot);
        const std::uint32_t vw = (rot & 1u) != 0u ? minimap_world.h : minimap_world.w;
        const std::uint32_t vh = (rot & 1u) != 0u ? minimap_world.w : minimap_world.h;
        const double cu = vh > 0 ? vy / static_cast<double>(vh) : 0.5;
        const double cv = vw > 0 ? vx / static_cast<double>(vw) : 0.5;
        return anno::app::minimap_window(minimap_zoom, cu, cv);
    }

    std::optional<std::pair<std::int64_t, std::int64_t>>
    minimap_tile_at_window(double ref_x, double ref_y, const anno::app::MinimapWindow& win,
                           std::uint8_t cam_rot = 0) const {
        if (minimap_world.w == 0 || minimap_world.h == 0) {
            return std::nullopt;
        }
        const auto rect = anno::app::minimap_rect(minimap_cfg, hud.resolution_w);
        return anno::app::minimap_world_at(
            minimap_cfg, rect, win, minimap_world.w, minimap_world.h,
            static_cast<int>(std::floor(ref_x)), static_cast<int>(std::floor(ref_y)), cam_rot);
    }

    std::optional<std::pair<std::int64_t, std::int64_t>>
    minimap_tile_at(double ref_x, double ref_y, double cam_tx, double cam_ty,
                    std::uint8_t cam_rot = 0) const {
        return minimap_tile_at_window(ref_x, ref_y, minimap_window_for(cam_tx, cam_ty, cam_rot),
                                      cam_rot);
    }

    [[nodiscard]] TopRow top_row(const anno::app::GameSessionDriver& driver, int ui_w, int ui_h,
                                 bool show_fps) const {
        const auto measure = [](std::string_view text, int font) {
            return anno::ui::UiCanvas::measure_text(text, font);
        };
        const bool multi = driver.is_multiplayer();
        const bool governed = multi && driver.mp_session() != nullptr &&
                              driver.mp_session()->speed_governed();
        TopRow out;
        out.stats_label = anno::ui::tr("Stats (F2)");
        out.pause_label = anno::ui::tr(driver.is_paused() ? "Paused" : "Pause (P)");
        if (touch_dp <= 0.0f) {
            const int x = multi ? (governed ? 246 : 182) : 12;
            out.stats = {x, 8, std::max(96, measure(out.stats_label, 1) + 18), 26};
            out.pause = {out.stats.right() + 6, 8, std::max(80, measure(out.pause_label, 1) + 18),
                         26};
            out.clock = {out.pause.right() + 6, 8, 92, 26};
            if (show_fps) {
                out.fps = anno::ui::Rect{out.clock.right() + 6, 8, 136, 26};
            }
            return out;
        }
        const auto without_key = [](std::string& label) { // there is no keyboard
            label.resize(std::min(label.size(), label.find(" (")));
        };
        without_key(out.stats_label);
        without_key(out.pause_label);
        std::string pause_other(anno::ui::tr(driver.is_paused() ? "Pause (P)" : "Paused"));
        without_key(pause_other);
        const int h = std::clamp(static_cast<int>(std::lround(36.0f * touch_dp)), 26, 56);
        // On a very low screen the four buttons at the left edge reach up beside the row.
        const float high = static_cast<float>(ui_h);
        int x0 = safe_left + (high < 340.0f * touch_dp + 36.0f
                                  ? static_cast<int>(std::lround(60.0f * touch_dp))
                                  : 12);
        if (multi) { // behind the connection's state, which grows with the panels (view_zoom)
            const float zoom = std::max(1.0f, std::min(touch_dp, high / 600.0f));
            x0 = std::max(x0, static_cast<int>(std::lround((governed ? 238.0f : 174.0f) * zoom)) + 6);
        }
        // The largest letters that leave the column at the right free.
        const int largest = std::clamp(static_cast<int>(std::lround(1.5f * touch_dp)), 1, 3);
        for (int step = 2 * largest; step >= 1; --step) {
            out.font = (step + 1) / 2;
            out.fps_low = step % 2 == 0;
            int x = x0;
            const auto next = [&](int text_w, int least) {
                const anno::ui::Rect r{x, 8, std::max(least, text_w + 12 + 6 * out.font), h};
                x = r.right() + 6;
                return r;
            };
            out.stats = next(measure(out.stats_label, out.font), h);
            out.pause = next(std::max(measure(out.pause_label, out.font),
                                      measure(pause_other, out.font)), h);
            out.clock = next(measure("00:00 0.5x", out.font), 0);
            out.fps.reset();
            if (show_fps) {
                out.fps = next(measure(out.fps_low ? "100 FPS, low 60" : "100 FPS", out.font), 0);
            }
            if (out.right() <= ui_w - 282) {
                break;
            }
        }
        return out;
    }

    const anno::assets::Rgba*
    compose(int win_w, int win_h, float ui_scale_pref, const anno::app::GameSessionDriver& driver,
            const anno::render::Scene* scene, double cam_tx, double cam_ty, std::size_t zoom_group,
            double zoom_scale, std::optional<anno::sim::TileXY> hover_tile,
            std::optional<anno::sim::TypeId> armed_type, std::uint8_t build_rot,
            bool demolish_armed, std::optional<anno::sim::BuildingId> selected_building,
            std::optional<anno::sim::CityRef> focus_city, std::uint64_t now_ms,
            const anno::ui::GameHudView* game_hud = nullptr, bool force = false,
            bool show_fps = true, bool cursor_on_hud = false,
            std::optional<anno::app::ArmedCostPreview> drag_cost_override = std::nullopt) {
        if (!ok || !tex_cache) {
            return nullptr;
        }
        last_minimap_ms = last_draw_ms = last_scale_ms = 0.0;
        const auto t = transform(win_w, win_h, ui_scale_pref);
        if (t.ui_w <= 0 || t.ui_h <= 0) {
            return nullptr;
        }
        const std::uint8_t cam_turn =
            game_hud != nullptr ? static_cast<std::uint8_t>(game_hud->camera_rotation & 3u) : 0u;
        const bool resized = (win_w != cached_win_w || win_h != cached_win_h ||
                              t.ui_w != last_t.ui_w || t.ui_h != last_t.ui_h ||
                              t.draw_x0 != last_t.draw_x0 || t.draw_x1 != last_t.draw_x1 ||
                              t.draw_y0 != last_t.draw_y0 || t.draw_y1 != last_t.draw_y1);
        const bool rot_changed = (cam_turn != last_cam_rot);
        const bool cam_moved =
            (rot_changed || std::abs(cam_tx - last_cam_tx) > 1.25 ||
             std::abs(cam_ty - last_cam_ty) > 1.25 || zoom_group != last_zoom_group ||
             std::abs(zoom_scale - last_zoom_scale) > 0.025);
        const bool periodic_due = (now_ms >= last_compose_ms + 350);
        const bool cam_due = (cam_moved && now_ms >= last_compose_ms + 220);
        if (!force && !dirty && !resized && !rot_changed && !periodic_due && !cam_due &&
            cached_scaled != nullptr) {
            return cached_scaled;
        }

        const bool only_due = !force && !dirty && !resized && !rot_changed && cached_scaled != nullptr;
        const auto mm_t0 = Clock::now();
        // Refresh minimap world + territory layers only when they change
        const auto& tv = driver.territory_view();
        if (world_gen != driver.scene_generation() || minimap_world.w == 0) {
            minimap_world = driver.build_minimap_world();
            minimap_base = anno::app::build_minimap_base(minimap_cfg, minimap_world);
            owner_rule = driver.build_minimap_owner_rule();
            if (owner_rule.viewer < owner_rule.colour_of_player.size() &&
                owner_rule.colour_of_player[owner_rule.viewer].has_value()) {
                const std::uint32_t cslot = *owner_rule.colour_of_player[owner_rule.viewer];
                if (cslot >= 1u && cslot <= anno::assets::figure::kExtendedPlayerColours.size()) {
                    tex_cache->set_player_colour(
                        anno::assets::figure::kExtendedPlayerColours[cslot - 1u]);
                }
            }
            world_gen = driver.scene_generation();
            territory_version = 0;
            image.clear();
            raster_ui_w.fill(-1);
        }
        const anno::app::MinimapOverlay* mm_ptr = nullptr;
        if (minimap_world.w > 0 && minimap_world.h > 0) {
            if (image.empty() || tv.version != territory_version) {
                image = anno::app::apply_minimap_owners(minimap_cfg, minimap_base, tv, owner_rule);
                territory_version = tv.version;
                raster_ui_w.fill(-1);
            }
            const auto rect = anno::app::minimap_rect(minimap_cfg, t.ui_w);
            const auto win = minimap_window_for(cam_tx, cam_ty, cam_turn);
            const std::size_t rslot = static_cast<std::size_t>(cam_turn & 3u);
            const bool same_win =
                (win.u0 == raster_window[rslot].u0 && win.v0 == raster_window[rslot].v0 &&
                 win.u1 == raster_window[rslot].u1 && win.v1 == raster_window[rslot].v1);
            if (raster_ui_w[rslot] != t.ui_w || !same_win) {
                const anno::assets::Rgba* parch =
                    tex_cache->decode(minimap_cfg.parchment_file,
                                      minimap_cfg.parchment_id + static_cast<int>(cam_turn));
                if (parch == nullptr) {
                    parch = tex_cache->decode(minimap_cfg.parchment_file, minimap_cfg.parchment_id);
                }
                rasters[rslot] = anno::app::compose_minimap(minimap_cfg, rect, win, image, palette,
                                                            parch, cam_turn);
                raster_ui_w[rslot] = t.ui_w;
                raster_window[rslot] = win;
            }
            const std::vector<double> level_w = {
                static_cast<double>(anno::render::kTile[0].w),
                static_cast<double>(anno::render::kTile[1].w),
                static_cast<double>(anno::render::kTile[2].w),
            };
            const double shown_w =
                static_cast<double>(
                    anno::render::kTile[std::min(zoom_group, anno::render::kGroups - 1)].w) *
                std::max(0.1, zoom_scale);
            const double level_factor = anno::app::minimap_level_factor(level_w, shown_w);
            // Keep the viewport indicator clearly readable on Large/Huge worlds (minimum ~12x6px box)
            // and 2px bold bright white so it pops cleanly against terrain & player territory colours.
            const double min_box_factor =
                static_cast<double>(std::max(minimap_world.w, minimap_world.h)) *
                std::max(0.15, minimap_zoom) / 260.0;
            const double box_factor = std::max(level_factor, min_box_factor);
            minimap_overlay.raster = &rasters[rslot];
            minimap_overlay.x = rect.x;
            minimap_overlay.y = rect.y;
            auto raw_box = anno::app::minimap_line_pixels(anno::app::minimap_view_box(
                minimap_cfg, rect, win, cam_tx, cam_ty, minimap_world.w, minimap_world.h,
                box_factor, cam_turn));
            minimap_overlay.box.clear();
            minimap_overlay.box.reserve(raw_box.size() * 2u);
            for (const auto& [bx, by] : raw_box) {
                minimap_overlay.box.emplace_back(bx, by);
                if (bx + 1 < rect.x + rect.w) {
                    minimap_overlay.box.emplace_back(bx + 1, by);
                }
            }
            minimap_overlay.box_rgb = {255u, 255u, 255u};
            const auto mfigs = driver.build_map_figures();
            const auto raw_marks = anno::app::minimap_markers(
                minimap_cfg, rect, win, mfigs, minimap_world.w, minimap_world.h, owner_rule.viewer,
                cam_turn);
            minimap_overlay.marks = anno::app::minimap_marker_pixels(minimap_cfg, raw_marks);
            // Fill the center pixel of each 3x3 marker so ships stay readable on Huge worlds.
            minimap_overlay.marks.reserve(minimap_overlay.marks.size() + raw_marks.size());
            for (const auto& rm : raw_marks) {
                minimap_overlay.marks.push_back({rm.x, rm.y, rm.rgb});
            }
            mm_ptr = &minimap_overlay;
        }
        last_cam_rot = cam_turn;
        const auto draw_t0 = Clock::now();
        last_minimap_ms = std::chrono::duration<double, std::milli>(draw_t0 - mm_t0).count();

        // Bottom status bar counters & climate fertility row
        std::optional<anno::sim::TileRect> armed_rect;
        if (armed_type && hover_tile && driver.registry() != nullptr) {
            if (const auto* bt = driver.registry()->find(*armed_type)) {
                const auto [fw, fh] = anno::sim::footprint(*bt, build_rot);
                const auto orig = anno::sim::site::centred_origin(hover_tile->x, hover_tile->y, fw,
                                                                  fh);
                armed_rect = anno::sim::TileRect{static_cast<std::int32_t>(orig.x),
                                                 static_cast<std::int32_t>(orig.y), fw, fh};
            }
        }
        // Review #15: preserve the actually hovered discovered island (including while moving onto
        // the HUD to inspect its fertility tooltips) before falling back to a selected ship's island.
        const bool preserve_fert =
            cursor_on_hud && driver.world() != nullptr &&
            driver.world()->rules().forestry_claim_hygiene;
        std::optional<anno::sim::TileXY> status_tile = hover_tile;
        const bool hover_hits_island =
            hover_tile.has_value() &&
            anno::app::pick_status(tv, hover_tile, driver.local_player().v, armed_rect)
                .island.has_value();
        const bool keep_retained_island = preserve_fert && fertility_row.shown_island().has_value();
        if (game_hud != nullptr && game_hud->selected_ship && !hover_hits_island &&
            !keep_retained_island) {
            const int sx = game_hud->selected_ship->tile_x;
            const int sy = game_hud->selected_ship->tile_y;
            for (const auto& ti : tv.islands) {
                if (ti.w == 0u || ti.h == 0u) {
                    continue;
                }
                const int cx = std::clamp(sx, ti.x0, ti.x0 + static_cast<int>(ti.w) - 1);
                const int cy = std::clamp(sy, ti.y0, ti.y0 + static_cast<int>(ti.h) - 1);
                const int dx = sx - cx;
                const int dy = sy - cy;
                if (dx * dx + dy * dy <= 14 * 14) {
                    anno::sim::TileXY land_pt{cx, cy};
                    if (ti.land && ti.land->size() == std::size_t{ti.w} * ti.h) {
                        const std::size_t idx =
                            static_cast<std::size_t>(cy - ti.y0) * ti.w +
                            static_cast<std::size_t>(cx - ti.x0);
                        if ((*ti.land)[idx] == 0u) {
                            for (std::uint32_t ly = 0; ly < ti.h; ++ly) {
                                bool found_l = false;
                                for (std::uint32_t lx = 0; lx < ti.w; ++lx) {
                                    if ((*ti.land)[std::size_t{ly} * ti.w + lx] != 0u) {
                                        land_pt = {ti.x0 + static_cast<int>(lx),
                                                   ti.y0 + static_cast<int>(ly)};
                                        found_l = true;
                                        break;
                                    }
                                }
                                if (found_l) break;
                            }
                        }
                    }
                    status_tile = land_pt;
                    break;
                }
            }
        }
        const auto pick = anno::app::pick_status(tv, status_tile, driver.local_player().v,
                                                 armed_rect);
        fertility_row.update(pick, now_ms, {}, preserve_fert);
        const auto active_city = game_hud != nullptr &&
                game_hud->selected_city_idx < game_hud->own_cities.size()
            ? std::optional{game_hud->own_cities[game_hud->selected_city_idx].ref}
            : focus_city;
        auto counters = driver.build_he_hud_counters(pick, active_city);
        counters.fertility = fertility_row.shown();
        counters.fertility_pct = fertility_row.shown_pct();

        const auto elig = driver.construction_eligibility();
        const bool sel_active =
            (game_hud != nullptr &&
             anno::app::he_selection_panel_active(*game_hud, construction_open, is_info_view()));
        const bool selected_house =
            !sel_active && selected_building.has_value() && driver.building_is_house(*selected_building);
        auto orientation_independent = [&](anno::sim::TypeId tid) -> bool {
            if (driver.registry() == nullptr) {
                return false;
            }
            const auto* bt = driver.registry()->find(tid);
            if (bt == nullptr) {
                return false;
            }
            if ((bt->flags_word & anno::sim::kRoadFlag) != 0u || tid.v == 1101u || tid.v == 1102u ||
                tid.v == 1103u) {
                return true;
            }
            if (bt->width <= 1u && bt->height <= 1u &&
                (tid.v == 104u || tid.v == 201u || tid.v == 404u ||
                 driver.registry()->crop_info(tid).is_crop_family)) {
                return true;
            }
            return false;
        };
        std::optional<anno::app::InfoPanelContent> info;
        if (armed_type && driver.registry() != nullptr) {
            if (const auto armed_info =
                    anno::app::ConstructionMenu::info_panel_content(*armed_type, *driver.registry())) {
                if (!construction_open || placement_open) {
                    counters.armed_cost = drag_cost_override.value_or(anno::app::ArmedCostPreview{
                        armed_info->gold, armed_info->tools, armed_info->wood, armed_info->bricks,
                        armed_info->marble});
                }
                if (construction_open && placement_open) {
                    info = armed_info;
                    info->rotation = build_rot & 3u;
                    info->can_rotate = !orientation_independent(*armed_type);
                }
            }
        }
        anno::app::UiMockSpec spec = current_spec();
        if (sel_active) {
            spec.kind = anno::app::UiMockScreen::Hud;
            spec.view = "overview";
            spec.subtab = 0;
        }

        // The top row is drawn below; from the clock on it changes by itself.
        row = top_row(driver, t.ui_w, t.ui_h,
                      show_fps && game_hud != nullptr && game_hud->fps > 0.0);
        side = anno::app::place_side_tools(side_tools,
                                           safe_left + static_cast<int>(std::lround(4.0f * touch_dp)),
                                           t.ui_h - 36, side_size(),
                                           side_gap());
        const std::array<anno::app::UiClip, 2> parts{
            anno::app::UiClip{row.clock.x, 8, row.right(), row.clock.bottom()},
            mm_ptr != nullptr && mm_ptr->raster != nullptr
                ? anno::app::UiClip{mm_ptr->x, mm_ptr->y, mm_ptr->x + int{mm_ptr->raster->width},
                                    mm_ptr->y + int{mm_ptr->raster->height}}
                : anno::app::UiClip{}};
        const bool marks_inside =
            mm_ptr == nullptr ||
            (std::all_of(mm_ptr->box.begin(), mm_ptr->box.end(),
                         [&](const auto& p) { return parts[1].has(p.first, p.second); }) &&
             std::all_of(mm_ptr->marks.begin(), mm_ptr->marks.end(),
                         [&](const auto& m) { return parts[1].has(m.x, m.y); }));
        std::string key;
        const auto put = [&key](const auto& v) {
            if constexpr (std::is_convertible_v<decltype(v), std::string_view>) {
                key += v;
            } else {
                key += std::to_string(v);
            }
            key += '|';
        };
        const auto put_opt = [&](const auto& v) {
            if (v) {
                put(*v);
            } else {
                key += "-|";
            }
        };
        put_opt(counters.gold);
        put_opt(counters.tools);
        put_opt(counters.wood);
        put_opt(counters.bricks);
        put_opt(counters.marble);
        put_opt(counters.residents);
        for (const auto v : counters.fertility) {
            put(v);
        }
        for (const auto v : counters.fertility_pct) {
            put(int{v});
        }
        for (const auto& [name, value] : counters.rows) {
            put(name);
            put(value);
        }
        put(spec.category);
        put(spec.view);
        put(spec.subtab);
        for (const auto& [type, allowed] : elig) {
            put(type.v * 2u + (allowed ? 1u : 0u));
        }
        put(int{driver.is_paused()} + 2 * int{selected_house} + 4 * int{construction_open} +
            8 * int{placement_open} + 16 * int{demolish_armed} + 32 * int{show_fps} +
            64 * int{game_hud != nullptr && game_hud->fps > 0.0} + 128 * int{anno::ui::is_german()});
        put(row.stats.x);
        put(row.stats.h);
        put(row.font);
        for (const auto& b : side) {
            put(static_cast<int>(b.tool));
            put(b.rect.x);
            put(b.rect.y);
        }
        put(int{side_selecting});
        if (game_hud != nullptr) {
            for (const auto& own : game_hud->own_cities) {
                put(own.name);
                put(own.capacity_tons);
            }
        }
        if (active_city) {
            put(active_city->island.v);
            put(active_city->city.v);
        }
        if (pick.counters_city) {
            put(pick.counters_city->island.v);
            put(pick.counters_city->city.v);
        }
        if (hovered_build_type) {
            put(hovered_build_type->v);
            put(hovered_build_lock_reason);
        }
        const auto same = [](const anno::app::UiClip& a, const anno::app::UiClip& b) {
            return a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1;
        };
        // Below the minimap's frame other texts are drawn over the layer. A whole redraw every few
        // seconds in any case.
        const bool partial = only_due && !sel_active && !info && !counters.armed_cost &&
                             key == last_key && marks_inside && last_marks_inside &&
                             same(parts[0], last_parts[0]) && same(parts[1], last_parts[1]) &&
                             parts[1].y1 <= 256 && parts[0].x1 <= parts[1].x0 &&
                             now_ms < last_whole_ms + 5000 && base_canvas.width == t.ui_w &&
                             base_canvas.height == t.ui_h;
        last_key = sel_active || info || counters.armed_cost ? std::string() : std::move(key);
        last_parts = parts;
        last_marks_inside = marks_inside;
        if (!partial) {
            last_whole_ms = now_ms;
        }

        const std::string err = anno::app::draw_live_screen_rgba_into(
            base_canvas, t.ui_w, t.ui_h, hud, construction, masks, spec, *tex_cache, &elig,
            counters, construction_open && placement_open, demolish_armed, driver.is_paused(),
            selected_house, info ? &*info : nullptr, scene ? &scene->anlagen : nullptr, mm_ptr,
            partial ? std::span<const anno::app::UiClip>(parts) : std::span<const anno::app::UiClip>{});
        if (!err.empty()) {
            return cached_scaled;
        }
        if (partial) {
            // Everything up to the top pills lies outside the redrawn parts.
        } else if (sel_active) {
            anno::app::draw_he_selection_panel(base_canvas, t.ui_w, t.ui_h, hud, *tex_cache,
                                               scene ? &scene->anlagen : nullptr, *game_hud,
                                               sel_state, construction_open, is_info_view());
        } else if (construction_open && !placement_open) {
            const int dx = t.ui_w - hud.resolution_w;
            anno::ui::UiCanvas cc(base_canvas);
            // Keep the keyboard hint on the pickaxe itself, including on 768px-high screens.
            if (const auto* pickaxe = hud.element("abrissicon"); pickaxe != nullptr && touch_dp <= 0.0f) {
                const anno::ui::Rect key{pickaxe->pos_x + dx + 2, pickaxe->pos_y + 33, 18, 18};
                cc.draw_timber_bar(key);
                cc.draw_text_centered(key, "X", anno::ui::theme::kGoldBright, 1, true);
            }
        }
        if (partial) {
            // As above.
        } else if (!sel_active && construction_open && !placement_open && t.ui_h >= 820) {
            // Keep the stone strip compact inside y 768..823 (above the iron chain ornament, U7);
            // detailed build costs & lock reasons appear in a clean tooltip beside the sidebar.
            const int dx = t.ui_w - hud.resolution_w;
            anno::ui::UiCanvas cc(base_canvas);
            cc.fill_rect({779 + dx, 766, 245, 1}, anno::ui::Color{38, 30, 20, 215});
            cc.fill_rect({779 + dx, 767, 245, 1}, anno::ui::Color{188, 176, 150, 165});
            const int bx = 786 + dx;
            const int bw = 230;
            const int by = 770;
            const int bh = std::max(36, std::min(50, t.ui_h - by - 4));
            if (hovered_build_type && driver.registry() != nullptr) {
                cc.draw_timber_bar({bx, by, bw, bh});
                cc.stroke_rect({bx + 2, by + 2, bw - 4, bh - 4}, anno::ui::theme::kTimberLight, 1);
                const std::string* bname = tex_cache->anlagen_name(hovered_build_type->v);
                std::string title =
                    (bname != nullptr && !bname->empty())
                        ? *bname
                        : ("Building #" + std::to_string(hovered_build_type->v));
                const std::array<std::uint8_t, 3> tcol =
                    hovered_build_locked ? std::array<std::uint8_t, 3>{238, 92, 82}
                                         : std::array<std::uint8_t, 3>{246, 212, 118};
                anno::app::draw_ui_text_in_rect_rgba(base_canvas, *tex_cache, title, bx + 6,
                                                     by + 4, bw - 12, 20, tcol);
                if (hovered_build_locked && !hovered_build_lock_reason.empty()) {
                    anno::app::draw_ui_text_in_rect_rgba(
                        base_canvas, *tex_cache, hovered_build_lock_reason, bx + 6, by + 24,
                        bw - 12, 20, {255, 132, 112});
                } else if (const auto ci = anno::app::ConstructionMenu::info_panel_content(
                               *hovered_build_type, *driver.registry())) {
                    const bool de = anno::ui::is_german();
                    std::string sum;
                    auto add_part = [&](const std::string& p) {
                        if (!sum.empty()) sum += " ";
                        sum += p;
                    };
                    if (ci->gold > 0) add_part(std::to_string(ci->gold) + "g");
                    if (ci->wood > 0) add_part((de ? "H:" : "W:") + std::to_string(ci->wood));
                    if (ci->tools > 0) add_part((de ? "Wz:" : "T:") + std::to_string(ci->tools));
                    if (ci->bricks > 0) add_part((de ? "Z:" : "B:") + std::to_string(ci->bricks));
                    if (ci->marble > 0) add_part("M:" + std::to_string(ci->marble));
                    if (sum.empty()) sum = de ? "Kostenlos" : "Free";
                    const bool short_any =
                        (counters.gold && ci->gold > 0 && *counters.gold < ci->gold) ||
                        (counters.wood && ci->wood > 0 && *counters.wood < ci->wood) ||
                        (counters.tools && ci->tools > 0 && *counters.tools < ci->tools) ||
                        (counters.bricks && ci->bricks > 0 && *counters.bricks < ci->bricks) ||
                        (counters.marble && ci->marble > 0 && *counters.marble < ci->marble);
                    anno::app::draw_ui_text_in_rect_rgba(
                        base_canvas, *tex_cache, sum, bx + 6, by + 24, bw - 12, 20,
                        short_any ? std::array<std::uint8_t, 3>{255, 86, 76}
                                  : std::array<std::uint8_t, 3>{242, 236, 224});
                }
            } else {
                anno::app::draw_ui_text_in_rect_rgba(
                    base_canvas, *tex_cache, std::string(anno::ui::tr(touch_dp > 0.0f ? "Hold a building for its costs"
                                                             : "Hover to see build costs")),
                    bx, by + 2, bw, bh - 4, {248, 238, 212});
            }
        } else if (!sel_active && !construction_open && game_hud != nullptr &&
                   spec.view != "overview") {
            // Fill the top wooden header plank on Player/Info/Options views so it is never blank
            const int dx = t.ui_w - hud.resolution_w;
            std::string title;
            if (spec.view == "player") {
                title = std::string(anno::ui::tr("Empire"));
            } else if (spec.view == "options") {
                title = std::string(anno::ui::tr("Options"));
            } else if (spec.view == "info") {
                title = std::string(anno::ui::tr("City Info"));
                if (active_city) {
                    for (const auto& own : game_hud->own_cities) {
                        if (own.ref == *active_city) {
                            title = own.name;
                            break;
                        }
                    }
                }
            }
            if (!title.empty()) {
                anno::app::draw_ui_text_rgba(base_canvas, *tex_cache, title, 783 + dx, 261, true,
                                             241, {255, 255, 255});
            }
        }
        // Subtle bronze top-left Stats (F2) & Pause (P) pills drawn into the cached HE HUD layer
        // (visible from Frame 1 with zero per-frame overlay copy cost).
        {
            if (!partial) {
                for (const auto& b : side) {
                    anno::app::draw_side_tool(
                        base_canvas, b, side_selecting && b.tool == anno::app::TouchTool::Select,
                        [&](int id) { return tex_cache->decode("toolgfx/fenster.tex", id); });
                }
            }
            anno::ui::UiCanvas qc(base_canvas);
            const auto draw_pill = [&](anno::ui::Rect r, const char* lbl, anno::ui::Color bg) {
                qc.fill_rect(r, bg);
                qc.stroke_rect(r, anno::ui::Color{132, 108, 72, 225}, 1);
                qc.draw_text_centered(r, lbl, anno::ui::Color{232, 214, 174, 255}, row.font, true);
            };
            if (!partial) {
                draw_pill(row.stats, row.stats_label.c_str(), anno::ui::Color{44, 34, 24, 215});
            }
            // Same scope as the four material counters, including their hover/focus fallback.
            // Never disclose a foreign warehouse when only its population is visible.
            if (!partial && game_hud != nullptr && counters.tools) {
                const auto ref = pick.counters_city ? pick.counters_city : active_city;
                for (const auto& own : game_hud->own_cities) {
                    if (!ref || own.ref != *ref) {
                        continue;
                    }
                    const std::string cname = anno::ui::font_bytes(own.name, 20);
                    const std::string cap_s =
                        (anno::ui::is_german() ? "Lager " : "Cap ") +
                        std::to_string(own.capacity_tons) + " t";
                    const int w_name = qc.measure_text(cname);
                    const int w_cap = qc.measure_text(cap_s);
                    const int width = 9 + w_name + 13 + w_cap + 9;
                    // The last fertility icon ends at 697. The help button starts at W - 278.
                    // Review #15: at 1024x768, armed build cost pills occupy x=6..402, y=ui_h-61..ui_h-37;
                    // place the city/cap pill right of the marble pill or cleanly above the cost strip.
                    const bool fits = 708 + width <= t.ui_w - 282;
                    int cr_x = fits ? 708 : 130;
                    int cr_y = t.ui_h - (fits ? 30 : 63);
                    if (!fits && counters.armed_cost.has_value()) {
                        if (452 + width <= t.ui_w - 282) {
                            cr_x = 452;
                            cr_y = t.ui_h - 63;
                        } else {
                            cr_x = 130;
                            cr_y = t.ui_h - 90;
                        }
                    }
                    const anno::ui::Rect cr{cr_x, cr_y, width, 24};
                    qc.fill_rect(cr, {44, 34, 24, 225});
                    qc.stroke_rect(cr, anno::ui::Color{132, 108, 72, 225}, 1);
                    const int ty_c = cr.y + (cr.h - 14) / 2;
                    qc.draw_text(cr.x + 9, ty_c, cname, anno::ui::Color{232, 214, 174, 255}, 1,
                                 true);
                    qc.fill_rect({cr.x + 9 + w_name + 6, cr.y + 5, 1, cr.h - 10},
                                 anno::ui::Color{176, 146, 98, 225});
                    qc.draw_text(cr.x + 9 + w_name + 13, ty_c, cap_s,
                                 anno::ui::Color{232, 214, 174, 255}, 1, true);
                    break;
                }
            }
            if (!partial) {
                draw_pill(row.pause, row.pause_label.c_str(),
                          driver.is_paused() ? anno::ui::Color{104, 68, 28, 235}
                                             : anno::ui::Color{44, 34, 24, 215});
            }
            if (game_hud != nullptr) {
                const std::uint64_t gs = game_hud->game_seconds;
                const std::uint64_t hh = gs / 3600u;
                const std::uint64_t mm = (gs / 60u) % 60u;
                const std::uint64_t ss = gs % 60u;
                char sbuf[16];
                if (game_hud->speed_percent < 100u) {
                    std::snprintf(sbuf, sizeof(sbuf), "0.5x");
                } else {
                    std::snprintf(sbuf, sizeof(sbuf), "%ux", game_hud->speed_percent / 100u);
                }
                char cbuf[48];
                if (hh > 0u) {
                    std::snprintf(cbuf, sizeof(cbuf), "%llu:%02llu %s",
                                  static_cast<unsigned long long>(hh),
                                  static_cast<unsigned long long>(mm), sbuf);
                } else {
                    std::snprintf(cbuf, sizeof(cbuf), "%02llu:%02llu %s",
                                  static_cast<unsigned long long>(mm),
                                  static_cast<unsigned long long>(ss), sbuf);
                }
                draw_pill(row.clock, cbuf, anno::ui::Color{38, 30, 20, 215});
            }
            if (row.fps) {
                char fbuf[32];
                if (row.fps_low) {
                    std::snprintf(fbuf, sizeof(fbuf), "%.0f FPS, low %.0f", game_hud->fps,
                                  game_hud->fps_low);
                } else {
                    std::snprintf(fbuf, sizeof(fbuf), "%.0f FPS", game_hud->fps);
                }
                draw_pill(*row.fps, fbuf, anno::ui::Color{38, 30, 20, 215});
            }
        }
        const auto scale_t0 = Clock::now();
        last_draw_ms = std::chrono::duration<double, std::milli>(scale_t0 - draw_t0).count();
        last_t = t;
        cached_scaled =
            (t.identity() || gpu_stretch) ? &base_canvas : &scaler.scale(base_canvas, t);
        last_scale_ms =
            std::chrono::duration<double, std::milli>(Clock::now() - scale_t0).count();
        cached_win_w = win_w;
        cached_win_h = win_h;
        last_compose_ms = now_ms;
        last_cam_tx = cam_tx;
        last_cam_ty = cam_ty;
        last_zoom_group = zoom_group;
        last_zoom_scale = zoom_scale;
        dirty = false;
        partial_from = partial ? revision : 0;
        partial_rows = partial ? static_cast<std::uint32_t>(std::max(parts[0].y1, parts[1].y1)) : 0u;
        ++revision;
        return cached_scaled;
    }
};

#ifdef ANNO_VIEWER_GPU
WGPUTextureFormat linear_format(WGPUTextureFormat f) {
    if (f == WGPUTextureFormat_BGRA8UnormSrgb) {
        return WGPUTextureFormat_BGRA8Unorm;
    }
    if (f == WGPUTextureFormat_RGBA8UnormSrgb) {
        return WGPUTextureFormat_RGBA8Unorm;
    }
    return f;
}

#ifdef __ANDROID__
/// Android destroys the window when the app goes into the background, and wgpu ends the program when
/// a surface without a window is configured. From leaving until the return nothing is drawn, and the
/// surface is made anew for the new window. Set from SDL's event watch, on the game's thread;
/// GameActivity waits for it before it lets the window go.
std::atomic<bool> g_in_background{false};
/// The start screen may have imported saves while the game was in the background.
std::atomic<bool> g_saves_stale{false};
#ifdef __ANDROID__
/// A refresh of the display and the time from one to the next, ns of steady_clock; period 0: not
/// known yet. GameActivity measures them four times a second.
std::atomic<std::int64_t> g_vsync_ns{0}, g_vsync_period_ns{0};
#endif
bool g_surface_stale = false;
#endif

struct WindowGpu {
    bool wave_simulation = false;
    bool headless = false;
    SDL_MetalView metal_view = nullptr;
    anno::render::gpu::Context ctx;
    anno::render::gpu::Surface surface;
    WGPUTextureFormat format = WGPUTextureFormat_Undefined;
    WGPUTextureFormat view_format = WGPUTextureFormat_Undefined;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    /// Fifo (vsync) unless OPEN1503_PRESENT=mailbox|immediate names a mode the surface supports.
    WGPUPresentMode present_mode = WGPUPresentMode_Fifo;
    std::unique_ptr<anno::render::gpu::GpuFrame> frame;
    /// The river quality measured on an earlier start, "<0-2>|<adapter>" as in the profile.
    std::string river_saved;
    anno::render::gpu::Texture headless_tex;
    anno::render::gpu::TextureView headless_view;

    ~WindowGpu() {
        headless_view.reset();
        headless_tex.reset();
        frame.reset();
        if (surface) {
            wgpuSurfaceUnconfigure(surface.get());
        }
        surface.reset();
        ctx = anno::render::gpu::Context{};
        if (metal_view != nullptr) {
            SDL_Metal_DestroyView(metal_view);
        }
    }

    /// What to keep of the river quality this frame has measured; empty = nothing new.
    std::string river_measured() const {
        if (!frame || frame->river_costs().size() < 2 ||
            !std::ranges::all_of(frame->river_costs(), [](const auto& c) { return c.measured(); })) {
            return {};
        }
        return std::to_string(static_cast<int>(frame->river_quality())) + "|" + ctx.name;
    }

    std::size_t prewarm_budget_mb() const {
#ifdef __ANDROID__
        return 128u; // shared with everything else on the device
#else
        return (ctx.adapter_type == WGPUAdapterType_DiscreteGPU) ? 128u : 64u;
#endif
    }

#ifdef __ANDROID__
    /// Whether the window can be drawn on now; makes a surface for a new window.
    bool surface_ready(SDL_Window* win) {
        if (g_in_background) {
            return false;
        }
        if (g_surface_stale) {
            surface.reset();
            auto made = anno::app::create_surface(ctx.instance.get(), win, metal_view);
            if (!made) {
                return false; // no window yet: the next frame tries again
            }
            surface = std::move(made).value();
            g_surface_stale = false;
            configure(width, height);
            if (!g_surface_stale) {
                std::fprintf(stderr, "open1503: new surface, %ux%u\n", width, height);
            }
        }
        return !g_surface_stale;
    }

    /// Whether the surface still has its window: without one it supports no format.
    bool surface_alive() const {
        WGPUSurfaceCapabilities caps = WGPU_SURFACE_CAPABILITIES_INIT;
        const bool ok = wgpuSurfaceGetCapabilities(surface.get(), ctx.adapter.get(), &caps) ==
                            WGPUStatus_Success &&
                        caps.formatCount != 0;
        wgpuSurfaceCapabilitiesFreeMembers(caps);
        return ok;
    }
#endif

    void configure(std::uint32_t w, std::uint32_t h) {
        if (w == 0 || h == 0) {
            return;
        }
        if (headless) {
            headless_view.reset();
            headless_tex.reset();
        } else {
            WGPUSurfaceConfiguration c = WGPU_SURFACE_CONFIGURATION_INIT;
            c.device = ctx.device.get();
            c.format = format;
            c.usage = WGPUTextureUsage_RenderAttachment;
            c.width = w;
            c.height = h;
            c.viewFormatCount = view_format != format ? 1 : 0;
            c.viewFormats = &view_format;
            c.presentMode = present_mode;
#ifdef __ANDROID__
            g_surface_stale = g_surface_stale || !surface || !surface_alive();
            if (!g_surface_stale) // otherwise surface_ready() configures the next one
#endif
                wgpuSurfaceConfigure(surface.get(), &c);
        }
        width = w;
        height = h;
        if (frame) {
            frame->set_prewarm_chunks(
                anno::render::gpu::prewarm_plan(static_cast<int>(w), static_cast<int>(h),
                                                prewarm_budget_mb())
                    .chunks);
            frame->set_view_size(w, h);
        }
    }

    void ensure_headless_target(std::uint32_t w, std::uint32_t h) {
        if (!frame || w == 0 || h == 0) {
            return;
        }
        if (!headless_tex || !headless_view || width != w || height != h) {
            width = w;
            height = h;
            frame->set_view_size(w, h);
            auto [t, v] = frame->offscreen_target(w, h);
            headless_tex = std::move(t);
            headless_view = std::move(v);
        }
    }

    bool direct_render = false;

    void recreate_frame(const anno::ui::GraphicsSettings& gfx) {
        // Interactive limits spread chunk uploads and FluidGpu rebuilds off the window thread
        // and prewarm/prefetch neighboring chunks & adjacent zoom groups for stutter-free panning/zooming.
        anno::render::gpu::GpuLimits lim = anno::render::gpu::GpuLimits::interactive();
        const char* direct_env = std::getenv("ANNO_VIEW_DIRECT");
        const bool want_direct =
            direct_env != nullptr && (std::string_view(direct_env) == "on" ||
                                      std::string_view(direct_env) == "1" ||
                                      std::string_view(direct_env) == "true");
        lim.wave_simulation = gfx.wave_simulation;
        lim.ship_waterline = true;
        lim.object_waterline = true;
#ifdef __ANDROID__
        lim.smooth_original_sea = true;
        lim.original_programs = true;
        lim.tile_gpu = true;
        lim.release_sea = true;
        lim.bake_sea = true;
        lim.pool_planes = 160;
        lim.active_chunk_limit = 176;
#else
        lim.smooth_original_sea = std::getenv("OPEN1503_SMOOTH_SEA") != nullptr;
#endif
        lim.compile_in_background = true;
        if (river_saved.size() > 2 && river_saved[0] >= '0' && river_saved[0] <= '2' &&
            std::string_view(river_saved).substr(1) == "|" + ctx.name) {
            lim.river_quality = static_cast<anno::render::RiverQuality>(river_saved[0] - '0');
        }
        lim.uploads_per_frame = 32; // count caps bursts; upload_budget_ms + gpu_chunks_per_frame bound heavy uploads
        lim.upload_budget_ms = 4.0;
        lim.gpu_chunks_per_frame = 8;
        lim.atlas_upload_bytes_per_frame = 4ULL * 1024 * 1024;
        lim.prefetch_per_frame = 3;
        // Empty water also counts as an upload. Retain the eight heavy-build
        // cap and time budget, but let cheap chunks finish in the same frame.
        lim.zoom_prefetch_per_frame = 24;
        lim.prefetch_budget_ms = 1.0;
        lim.chunk_fade_ms = headless ? 0 : 60;
        lim.offscreen_shrink_ms = 5000;
        const std::size_t budget_mb = prewarm_budget_mb();
        lim.idle_plane_budget_mb = budget_mb;
        lim.prewarm_world = true;
        lim.prewarm_chunks =
            anno::render::gpu::prewarm_plan(static_cast<int>(std::max<std::uint32_t>(1, width)),
                                            static_cast<int>(std::max<std::uint32_t>(1, height)),
                                            budget_mb)
                .chunks;
        if (want_direct) {
            lim.direct_render = true;
            lim.world_space_fluid = true;
            lim.prewarm_chunks = 0;
            lim.prewarm_world = false;
            lim.prefetch_chunks = 0;
            lim.stand_ins = false;
            lim.chunk_fade_ms = 0;
        }
        // Release the previous frame before creating the replacement so atlases never peak at 2x.
        frame.reset();
        direct_render = false;
        auto created = anno::render::gpu::GpuFrame::create(ctx, view_format, lim);
        if (created) {
            wave_simulation = lim.wave_simulation;
            frame = std::move(created).value();
            direct_render = want_direct && frame->direct_render_ready();
            if (width > 0 && height > 0) {
                frame->set_view_size(width, height);
            }
        }
    }
};

std::unique_ptr<WindowGpu> create_window_gpu(SDL_Window* win, int w, int h,
                                             const anno::ui::GraphicsSettings& gfx,
                                             std::string river_saved) {
    auto g = std::make_unique<WindowGpu>();
    g->river_saved = std::move(river_saved);
    // Vulkan alone starts in a fraction of the time all backends take (wgpu's GL start-up costs
    // 0.6-1.8 s on Windows); all backends only when there is no Vulkan adapter or WGPU_BACKEND
    // asks for another one.
    const bool backend_from_env = std::getenv("WGPU_BACKEND") != nullptr;
    for (const WGPUInstanceBackend backends :
         {WGPUInstanceBackend_Vulkan, WGPUInstanceBackend_All}) {
        if (backends == WGPUInstanceBackend_Vulkan && backend_from_env) {
            continue;
        }
        WGPUInstanceExtras extras{};
        extras.chain.sType = static_cast<WGPUSType>(WGPUSType_InstanceExtras);
        extras.backends = backends;
        WGPUInstanceDescriptor desc = WGPU_INSTANCE_DESCRIPTOR_INIT;
        desc.nextInChain = &extras.chain;
        anno::render::gpu::Instance inst(wgpuCreateInstance(&desc));
        if (!inst) {
            continue;
        }
        auto surf = anno::app::create_surface(inst.get(), win, g->metal_view);
        if (!surf) {
            continue;
        }
        g->surface = std::move(surf).value();
        if (auto ctx = anno::render::gpu::context_for(std::move(inst), g->surface.get()); ctx) {
            g->ctx = std::move(ctx).value();
            break;
        }
        g->surface.reset();
    }
    if (!g->ctx.device) {
        return nullptr;
    }
    WGPUSurfaceCapabilities caps = WGPU_SURFACE_CAPABILITIES_INIT;
    if (wgpuSurfaceGetCapabilities(g->surface.get(), g->ctx.adapter.get(), &caps) !=
            WGPUStatus_Success ||
        caps.formatCount == 0) {
        return nullptr;
    }
    // A linear format first: drawing to an sRGB surface through a linear view needs
    // SURFACE_VIEW_FORMATS, which some drivers lack (Huawei's Maleoon 920C); wgpu aborts there.
    for (const bool linear_only : {true, false}) {
        for (std::size_t i = 0;
             i < caps.formatCount && g->view_format == WGPUTextureFormat_Undefined; ++i) {
            const WGPUTextureFormat lf = linear_format(caps.formats[i]);
            if ((lf == WGPUTextureFormat_BGRA8Unorm || lf == WGPUTextureFormat_RGBA8Unorm) &&
                (!linear_only || lf == caps.formats[i])) {
                g->format = caps.formats[i];
                g->view_format = lf;
            }
        }
    }
    if (const char* pm = std::getenv("OPEN1503_PRESENT"); pm != nullptr) {
        const std::string_view want(pm);
        const WGPUPresentMode m = want == "immediate" ? WGPUPresentMode_Immediate
                                  : want == "mailbox" ? WGPUPresentMode_Mailbox
                                                      : WGPUPresentMode_Fifo;
        for (std::size_t i = 0; i < caps.presentModeCount; ++i) {
            if (caps.presentModes[i] == m) {
                g->present_mode = m;
            }
        }
    }
    wgpuSurfaceCapabilitiesFreeMembers(caps);
    if (g->view_format == WGPUTextureFormat_Undefined) {
        return nullptr;
    }
    g->configure(static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h));
    g->recreate_frame(gfx);
    if (!g->frame) {
        return nullptr;
    }
    std::fprintf(stderr, "open1503: WebGPU active on %s\n", g->ctx.name.c_str());
    return g;
}

std::unique_ptr<WindowGpu> create_headless_gpu(int w, int h,
                                               const anno::ui::GraphicsSettings& gfx) {
    auto ctx_res = anno::render::gpu::headless_context();
    if (!ctx_res) {
        std::fprintf(stderr, "open1503: headless WebGPU init failed: %s\n",
                     ctx_res.error().c_str());
        return nullptr;
    }
    auto g = std::make_unique<WindowGpu>();
    g->headless = true;
    g->ctx = std::move(ctx_res).value();
    g->format = WGPUTextureFormat_RGBA8Unorm;
    g->view_format = WGPUTextureFormat_RGBA8Unorm;
    g->width = static_cast<std::uint32_t>(std::max(320, w));
    g->height = static_cast<std::uint32_t>(std::max(240, h));
    g->recreate_frame(gfx);
    if (!g->frame) {
        return nullptr;
    }
    std::fprintf(stderr, "open1503: headless WebGPU active on %s\n", g->ctx.name.c_str());
    return g;
}

int run_screenshot_suite(const fs::path& game_dir, const fs::path& out_dir) {
    std::error_code ec;
    fs::create_directories(out_dir, ec);
    constexpr std::uint32_t W = 1366;
    constexpr std::uint32_t H = 768;

    anno::app::GameSessionDriver driver(game_dir, anno::app::prepared_saves_dir());
    anno::app::FigureLayer figures(game_dir);
    HeHudShell he_hud;
    (void)he_hud.init(game_dir);
    anno::ui::UiState ui_state;
    if (const char* env_l = std::getenv("OPEN1503_LANG"); env_l != nullptr && *env_l != '\0') {
        ui_state.language = anno::ui::parse_language_code(env_l);
    } else if (auto src = anno::formats::GameSource::open(game_dir); src.ok()) {
        ui_state.language =
            anno::ui::detect_game_language(src.value().language, src.value().texte_path());
    }
    anno::ui::set_active_language(ui_state.language);
    ui_state.use_he_hud = he_hud.ok;
    ui_state.scenarios = driver.list_scenarios();

    anno::assets::Rgba overlay;
    overlay.width = W;
    overlay.height = H;
    overlay.pixels.assign(static_cast<std::size_t>(W) * H * 4, 0);

    // 1. Main Menu PNG
    {
        ui_state.screen = anno::ui::AppScreen::MainMenu;
        auto gv = driver.build_game_hud_view(std::nullopt, 0, 144.0, true, true);
        auto mv = driver.build_mp_hud_view();
        (void)anno::ui::render_and_handle_ui(overlay, ui_state, gv, mv, {}, 2500);
        const auto err = anno::app::write_png(out_dir / "01_main_menu.png", W, H, overlay.pixels);
        if (!err.empty()) {
            std::fprintf(stderr, "write_png failed: %s\n", err.c_str());
            return 1;
        }
    }

    // 2. Multiplayer Lobby PNG
    {
        ui_state.screen = anno::ui::AppScreen::MultiplayerLobby;
        anno::ui::MpHudView mv;
        mv.active = true;
        mv.is_host = true;
        mv.phase = anno::net::SessionPhase::Lobby;
        mv.local_endpoint_text = "192.168.1.42:15030";
        mv.config.host_name = "Governor";
        mv.config.max_players = 4;
        mv.config.map_seed = 1503;
        mv.config.enhanced_rules = true;
        mv.config.allow_jip = true;
        for (std::uint8_t s = 0; s < 4; ++s) {
            anno::net::LobbySeat ls;
            ls.seat_index = s;
            ls.colour = s;
            if (s == 0) {
                ls.kind = anno::net::SeatKind::Human;
                ls.name = "Governor (Host)";
                ls.connected = true;
                ls.ready = true;
            } else if (s == 1) {
                ls.kind = anno::net::SeatKind::Human;
                ls.name = "Admiral Elena";
                ls.connected = true;
                ls.ready = true;
            } else if (s == 2) {
                ls.kind = anno::net::SeatKind::Ai;
                ls.name = "Lord Northburgh";
            } else {
                ls.kind = anno::net::SeatKind::Open;
                ls.name = "Open";
            }
            mv.seats.push_back(ls);
        }
        mv.chat_log.push_back({100, 0xFF, "System", "LAN discovery broadcasting on UDP 15031."});
        mv.chat_log.push_back({200, 0, "Governor", "Welcome! Enhanced water & lockstep ready."});
        mv.chat_log.push_back({300, 1, "Admiral Elena", "Ready to set sail!"});
        auto gv = driver.build_game_hud_view(std::nullopt, 0, 144.0, true, true);
        (void)anno::ui::render_and_handle_ui(overlay, ui_state, gv, mv, {}, 3500);
        (void)anno::app::write_png(out_dir / "02_mp_lobby.png", W, H, overlay.pixels);
    }
    // 1b: Singleplayer Endless Setup with mandatory Player Banner Colour selector
    {
        ui_state.screen = anno::ui::AppScreen::SingleplayerSetup;
        ui_state.overlay = anno::ui::InGameOverlay::None;
        ui_state.sp_player_colour.reset();
        auto gv = driver.build_game_hud_view(std::nullopt, 0, 144.0, true, true);
        auto mv = driver.build_mp_hud_view();
        (void)anno::ui::render_and_handle_ui(overlay, ui_state, gv, mv, {}, 3600);
        (void)anno::app::write_png(out_dir / "01b_sp_setup_colour_picker.png", W, H, overlay.pixels);
    }

    // 3..6: Real Hardware WebGPU renders of a live History Edition Endless Archipelago!
    anno::sim::EndlessGenParams ep;
    ep.seed = 1503;
    ep.player_count = 4;
    ep.human_count = 1;
    ep.map_size = anno::sim::GenMapSize::Small;
    ep.enhanced_rules = true;
    auto started = driver.start_endless(ep, /*with_scene=*/true);
    if (!started) {
        std::fprintf(stderr, "start_endless failed: %s\n", started.error().c_str());
        return 1;
    }

    // Advance 10 ticks so everything is live
    std::string note;
    for (int i = 0; i < 10; ++i) {
        (void)driver.pump(static_cast<std::uint64_t>((i + 1) * 100), note);
    }

    auto ctx_res = anno::render::gpu::headless_context();
    if (!ctx_res) {
        std::fprintf(stderr, "headless_context failed: %s\n", ctx_res.error().c_str());
        return 1;
    }
    auto ctx = std::move(ctx_res).value();
    anno::render::gpu::GpuLimits lim;
    lim.wave_simulation = true;
    lim.ship_waterline = true;
    lim.object_waterline = true;
    lim.uploads_per_frame = 32;
    auto gf_res = anno::render::gpu::GpuFrame::create(ctx, WGPUTextureFormat_RGBA8Unorm, lim);
    if (!gf_res) {
        std::fprintf(stderr, "GpuFrame::create failed: %s\n", gf_res.error().c_str());
        return 1;
    }
    auto gf = std::move(gf_res).value();
    auto [tex, tview] = gf->offscreen_target(W, H);

    auto scene = driver.scene();
    auto fr = std::make_unique<anno::render::FrameRenderer>(4, /*ships_in_chunks=*/false);
    fr->river_flow = anno::render::RiverFlowMode::Flow;
    auto reset_renderers = [&](const std::shared_ptr<const anno::render::Scene>& sc,
                               const anno::render::Rect& r) {
        fr = std::make_unique<anno::render::FrameRenderer>(4, /*ships_in_chunks=*/false);
        fr->river_flow = anno::render::RiverFlowMode::Flow;
        auto gf2 = anno::render::gpu::GpuFrame::create(ctx, WGPUTextureFormat_RGBA8Unorm, lim);
        if (gf2) {
            gf = std::move(gf2).value();
            std::tie(tex, tview) = gf->offscreen_target(W, H);
        }
        (void)fr->update_chunks(*sc, r, 1);
        for (int f = 0; f < 16; ++f) {
            (void)gf->render(*fr, sc, r, 1, static_cast<std::uint64_t>(f * 50),
                             anno::render::WaterStyle::Enhanced, tview.get(), nullptr, {}, {},
                             nullptr);
        }
    };

    // Frame the player's flagship AND its nearby island coast nicely at zoom group 1!
    const auto cam_tile = driver.initial_camera_tile();
    const auto [cx_px, cy_px] = tile_to_scene_px(cam_tile.x + 8.0, cam_tile.y, 1);
    const anno::render::Rect view{static_cast<int>(cx_px) - static_cast<int>(W / 2),
                                  static_cast<int>(cy_px) - static_cast<int>(H / 2),
                                  static_cast<int>(W), static_cast<int>(H)};

    const auto figs = driver.figure_snapshots();
    std::optional<anno::sim::FigureId> sel_ship;
    for (const auto& f : figs) {
        if (f.is_ship && f.owner == driver.local_player()) {
            sel_ship = f.id;
            break;
        }
    }
    const auto unit_sprites =
        figures.build_sprites(figs, sel_ship, driver.local_player(), scene.get(), 4000, driver.world());

    // Build all visible chunks synchronously & warm up coastal wave simulation (36 frames -> 1.8s)
    (void)fr->update_chunks(*scene, view, 1);
    for (int f = 0; f < 36; ++f) {
        (void)gf->render(*fr, scene, view, 1, static_cast<std::uint64_t>(f * 50),
                         anno::render::WaterStyle::Enhanced, tview.get(), nullptr, {},
                         unit_sprites, nullptr);
    }

    auto capture = [&](const char* filename, anno::render::WaterStyle ws,
                       anno::ui::InGameOverlay ov, anno::ui::InGameMenuTab tab,
                       bool open_construction = false, bool open_info_panel = false) {
        ui_state.screen = anno::ui::AppScreen::InGame;
        ui_state.overlay = ov;
        ui_state.menu_tab = tab;
        ui_state.build_drawer_open = open_construction;
        he_hud.construction_open = open_construction;
        he_hud.open_category = "public";
        he_hud.placement_open = open_info_panel;
        const std::optional<anno::sim::TypeId> armed =
            open_info_panel ? std::optional<anno::sim::TypeId>{anno::sim::TypeId{801u}}
                            : std::nullopt;
        const auto cur_scene = driver.scene() ? driver.scene() : scene;
        auto gv = driver.build_game_hud_view(
            sel_ship, 0, 144.0, true, ws == anno::render::WaterStyle::Enhanced, std::nullopt, armed,
            false, static_cast<float>(cam_tile.x + 8.0), static_cast<float>(cam_tile.y), 40.0f,
            24.0f);
        auto mv = driver.build_mp_hud_view();
        if (he_hud.ok) {
            const auto* he_img = he_hud.compose(
                static_cast<int>(W), static_cast<int>(H), 1.0f, driver, cur_scene.get(),
                cam_tile.x + 8.0, cam_tile.y, 1, 1.0,
                anno::sim::TileXY{cam_tile.x + 12, cam_tile.y}, armed, 0, false, std::nullopt,
                driver.first_own_city(), 4000, &gv, /*force=*/true);
            if (he_img != nullptr && he_img->width == W && he_img->height == H) {
                overlay.pixels = he_img->pixels;
            } else {
                std::fill(overlay.pixels.begin(), overlay.pixels.end(), 0);
            }
        }
        (void)anno::ui::render_and_handle_ui(overlay, ui_state, gv, mv, {}, 4000);
        std::vector<anno::render::SpriteDraw> ghost_sprites;
        if (ov == anno::ui::InGameOverlay::None && open_info_panel && armed && cur_scene) {
            const auto pf = anno::app::pointer_frame(
                view, nullptr, 1, static_cast<double>(anno::render::kTile[1].w),
                static_cast<double>(anno::render::kTile[1].h), cur_scene, static_cast<int>(W),
                static_cast<int>(H));
            const anno::sim::TileXY gt{cam_tile.x + 12, cam_tile.y};
            if (auto prev = anno::app::make_type_preview(*cur_scene, *armed, 0, gt, 1, 2000)) {
                ghost_sprites = std::move(prev->sprites);
            }
            const auto proj = make_outline_projection(pf, gt);
            const auto edges = anno::app::radius_outline({gt.x, gt.y, 2, 2}, 8);
            (void)anno::app::draw_outline_rgba_under(edges, proj, overlay,
                                                     anno::app::kGhostOutlineRgb);
        }
        (void)gf->render(*fr, cur_scene, view, 1, 2000, ws, tview.get(), nullptr, ghost_sprites,
                         unit_sprites, &overlay);
        const auto pixels = gf->read_back(tex.get(), W, H, 4);
        const auto err = anno::app::write_png(out_dir / filename, W, H, pixels);
        std::fprintf(stderr, "screenshot %s (%zu bytes, err='%s')\n", filename, pixels.size(),
                     err.c_str());
    };

    capture("03_enhanced_water_world.png", anno::render::WaterStyle::Enhanced,
            anno::ui::InGameOverlay::None, anno::ui::InGameMenuTab::Game, false, false);
    capture("04_original_water_world.png", anno::render::WaterStyle::Original,
            anno::ui::InGameOverlay::None, anno::ui::InGameMenuTab::Game, false, false);
    capture("05_ingame_menu_graphics.png", anno::render::WaterStyle::Enhanced,
            anno::ui::InGameOverlay::InGameMenu, anno::ui::InGameMenuTab::GraphicsWater, false,
            false);
    capture("05b_game_options.png", anno::render::WaterStyle::Enhanced,
            anno::ui::InGameOverlay::InGameMenu, anno::ui::InGameMenuTab::Game);
    capture("06_diplomacy_overlay.png", anno::render::WaterStyle::Enhanced,
            anno::ui::InGameOverlay::DiplomacyPanel, anno::ui::InGameMenuTab::Game, false, false);
    // Sail the flagship toward the nearest island coast and found a real Kontor for shots 07..10!
    anno::render::Rect cur_view = view;
    auto cur_sprites = unit_sprites;
    std::optional<anno::sim::TileXY> founded_at;
    if (sel_ship && driver.world_mut() != nullptr) {
        auto* w = driver.world_mut();
        const auto* ktype = w->types().find(anno::sim::TypeId{1302u});
        auto find_ship_tile = [&]() -> anno::sim::TileXY {
            for (const auto& f : driver.figure_snapshots()) {
                if (f.id == *sel_ship) {
                    return {f.pos.x / 256, f.pos.y / 256};
                }
            }
            return cam_tile;
        };
        auto try_found_near = [&](anno::sim::TileXY st) -> std::optional<anno::sim::TileXY> {
            if (ktype == nullptr) {
                return std::nullopt;
            }
            for (int dy = -12; dy <= 12; ++dy) {
                for (int dx = -12; dx <= 12; ++dx) {
                    const int cx = st.x + dx;
                    const int cy = st.y + dy;
                    if (w->island_at(cx, cy) == nullptr) {
                        continue;
                    }
                    const auto [fw, fh] = anno::sim::footprint(*ktype, 0);
                    const auto orig = anno::sim::site::centred_origin(cx, cy, fw, fh);
                    anno::sim::FoundCmd fc;
                    fc.ship = *sel_ship;
                    fc.click_x = cx;
                    fc.click_y = cy;
                    fc.placement.type = anno::sim::TypeId{1302u};
                    fc.placement.x = static_cast<std::int32_t>(orig.x);
                    fc.placement.y = static_cast<std::int32_t>(orig.y);
                    fc.placement.rotation = 0;
                    if (w->apply(anno::sim::Command{driver.local_player(), fc}).ok()) {
                        return anno::sim::TileXY{cx, cy};
                    }
                }
            }
            return std::nullopt;
        };

        founded_at = try_found_near(find_ship_tile());
        if (!founded_at) {
            // Find the nearest actual land tile (terrain height > 0) and sail to open water 3 tiles off its beach
            const auto st0 = find_ship_tile();
            std::int64_t best_d2 = (1LL << 60);
            anno::sim::TileXY land_pt = st0;
            for (const auto& isl : w->islands()) {
                if (!isl.has_value() || !isl->terrain) {
                    continue;
                }
                const auto r = isl->rect();
                for (std::uint32_t ly = 0; ly < r.h; ly += 2) {
                    for (std::uint32_t lx = 0; lx < r.w; lx += 2) {
                        const std::size_t idx = static_cast<std::size_t>(ly) * r.w + lx;
                        if (idx >= isl->terrain->height.size() || isl->terrain->height[idx] == 0) {
                            continue;
                        }
                        const int wx = r.x0 + static_cast<int>(lx);
                        const int wy = r.y0 + static_cast<int>(ly);
                        const std::int64_t ddx = wx - st0.x;
                        const std::int64_t ddy = wy - st0.y;
                        const std::int64_t d2 = ddx * ddx + ddy * ddy;
                        if (d2 < best_d2) {
                            best_d2 = d2;
                            land_pt = {wx, wy};
                        }
                    }
                }
            }
            // Step from land_pt back toward st0 until we reach deep water (height == 0), +3 tiles offshore
            int tx = land_pt.x, ty = land_pt.y;
            const int sdx = (st0.x > tx) ? 1 : (st0.x < tx ? -1 : 0);
            const int sdy = (st0.y > ty) ? 1 : (st0.y < ty ? -1 : 0);
            auto is_land = [&](int wx, int wy) {
                const auto* isl = w->island_at(wx, wy);
                if (isl == nullptr || !isl->terrain) {
                    return false;
                }
                const auto ti = isl->tile_index(wx, wy);
                return ti != anno::sim::kNoSlot && ti < isl->terrain->height.size() &&
                       isl->terrain->height[ti] > 0;
            };
            for (int k = 0; k < 20 && is_land(tx, ty); ++k) {
                tx += sdx;
                ty += sdy;
            }
            tx += sdx * 3;
            ty += sdy * 3;
            anno::sim::MoveCmd mc;
            mc.ship = *sel_ship;
            mc.target_x_q8 = tx * 256 + 128;
            mc.target_y_q8 = ty * 256 + 128;
            const auto mr = w->apply(anno::sim::Command{driver.local_player(), mc});
            for (int step = 0; step < 300 && !founded_at; ++step) {
                (void)w->advance(500);
                if (step % 4 == 3) {
                    founded_at = try_found_near(find_ship_tile());
                }
            }
            const auto st_end = find_ship_tile();
            std::fprintf(stderr,
                         "screenshot suite: ship (%d,%d)->beach(%d,%d)->water(%d,%d) move_ok=%d end=(%d,%d) founded=%d\n",
                         st0.x, st0.y, land_pt.x, land_pt.y, tx, ty, mr.ok() ? 1 : 0, st_end.x,
                         st_end.y, founded_at ? 1 : 0);
        }
        if (founded_at) {
            (void)driver.rebuild_scene();
            const auto st_now = find_ship_tile();
            const auto [nx_px, ny_px] = tile_to_scene_px(founded_at->x, founded_at->y, 1);
            cur_view = anno::render::Rect{static_cast<int>(nx_px) - static_cast<int>(W / 2),
                                          static_cast<int>(ny_px) - static_cast<int>(H / 2),
                                          static_cast<int>(W), static_cast<int>(H)};
            const auto cur_sc = driver.scene();
            reset_renderers(cur_sc, cur_view);
            cur_sprites = figures.build_sprites(driver.figure_snapshots(), sel_ship,
                                                driver.local_player(), cur_sc.get(), 5000,
                                                driver.world());
            std::fprintf(stderr, "screenshot suite: founded Kontor at (%d,%d), ship at (%d,%d)\n",
                         founded_at->x, founded_at->y, st_now.x, st_now.y);
        }
    }
    auto capture_at = [&](const char* filename, anno::ui::InGameOverlay ov,
                          bool open_construction = false, bool open_info = false,
                          std::optional<anno::sim::FigureId> pick_ship = std::nullopt,
                          std::optional<anno::sim::BuildingId> pick_bldg = std::nullopt,
                          std::uint64_t shot_ms = 5000) {
        ui_state.screen = anno::ui::AppScreen::InGame;
        ui_state.overlay = ov;
        ui_state.build_drawer_open = open_construction;
        he_hud.construction_open = open_construction;
        he_hud.open_category = "public";
        he_hud.placement_open = open_info;
        const std::optional<anno::sim::TypeId> armed =
            open_info ? std::optional<anno::sim::TypeId>{anno::sim::TypeId{801u}} : std::nullopt;
        const auto cur_sc = driver.scene() ? driver.scene() : scene;
        const auto [cur_tx, cur_ty] =
            scene_px_to_tile(cur_view.x + static_cast<double>(W) * 0.5,
                             cur_view.y + static_cast<double>(H) * 0.5, 1);
        const anno::sim::TileXY focus_tile =
            founded_at ? anno::sim::TileXY{founded_at->x + 3, founded_at->y + 3} : cam_tile;
        auto gv = driver.build_game_hud_view(
            pick_ship, 0, 144.0, true, true, pick_bldg, armed, false, static_cast<float>(cur_tx),
            static_cast<float>(cur_ty), 40.0f, 24.0f, ui_state.selected_city_idx);
        auto mv = driver.build_mp_hud_view();
        if (he_hud.ok) {
            const auto* he_img = he_hud.compose(
                static_cast<int>(W), static_cast<int>(H), 1.0f, driver, cur_sc.get(), cur_tx,
                cur_ty, 1, 1.0, focus_tile, armed, 0, false, pick_bldg, driver.first_own_city(),
                shot_ms, &gv, /*force=*/true);
            if (he_img != nullptr && he_img->width == W && he_img->height == H) {
                overlay.pixels = he_img->pixels;
            } else {
                std::fill(overlay.pixels.begin(), overlay.pixels.end(), 0);
            }
        }
        (void)anno::ui::render_and_handle_ui(overlay, ui_state, gv, mv, {}, shot_ms);
        std::vector<anno::render::SpriteDraw> ghost_sprites;
        if (ov == anno::ui::InGameOverlay::None && open_info && armed && cur_sc) {
            const auto pf = anno::app::pointer_frame(
                cur_view, nullptr, 1, static_cast<double>(anno::render::kTile[1].w),
                static_cast<double>(anno::render::kTile[1].h), cur_sc, static_cast<int>(W),
                static_cast<int>(H));
            if (auto prev = anno::app::make_type_preview(*cur_sc, *armed, 0, focus_tile, 1, 2500)) {
                ghost_sprites = std::move(prev->sprites);
            }
            const auto proj = make_outline_projection(pf, focus_tile);
            const auto edges = anno::app::radius_outline({focus_tile.x, focus_tile.y, 2, 2}, 8);
            (void)anno::app::draw_outline_rgba_under(edges, proj, overlay,
                                                     anno::app::kGhostOutlineRgb);
        }
        (void)gf->render(*fr, cur_sc, cur_view, 1, shot_ms, anno::render::WaterStyle::Enhanced,
                         tview.get(), nullptr, ghost_sprites, cur_sprites, &overlay);
        const auto pixels = gf->read_back(tex.get(), W, H, 4);
        const auto err = anno::app::write_png(out_dir / filename, W, H, pixels);
        std::fprintf(stderr, "screenshot %s (%zu bytes, err='%s')\n", filename, pixels.size(),
                     err.c_str());
    };
    capture_at("07_construction_minimap_hud.png", anno::ui::InGameOverlay::None, true, false);
    capture_at("07b_he_building_info_ghost.png", anno::ui::InGameOverlay::None, true, true);
    capture_at("08_kontor_shipyard_panel.png", anno::ui::InGameOverlay::KontorPanel, false, false,
               sel_ship);
    capture_at("09_ship_docked_cargo.png", anno::ui::InGameOverlay::None, false, false, sel_ship);
    capture_at("10_research_tech_tree.png", anno::ui::InGameOverlay::ResearchPanel, false, false);

    // Build a real Forester's hut (801), Pioneer House (501), and Food Stand (1310), advance sim 30s
    // so the Forester actually walks out & chops trees + wildlife roams + birds fly, then capture
    // 1:1 HE right-side Building / House / Kontor / Market Stand verification screenshots!
    if (founded_at && driver.world_mut() != nullptr) {
        auto* w = driver.world_mut();
        // Sail flagship into unload range of the newly founded Kontor & unload wood/tools/food!
        if (sel_ship) {
            if (auto kb_opt = driver.building_at_tile(*founded_at)) {
                anno::sim::MoveCmd dock_mc;
                dock_mc.ship = *sel_ship;
                dock_mc.target_x_q8 = founded_at->x * 256 + 128;
                dock_mc.target_y_q8 = founded_at->y * 256 + 128;
                (void)w->apply(anno::sim::Command{driver.local_player(), dock_mc});
                bool unloaded = false;
                for (int step = 0; step < 80 && !unloaded; ++step) {
                    (void)w->advance(500);
                    if (auto bit = w->figures().by_id.find(*sel_ship);
                        bit != w->figures().by_id.end()) {
                        const auto& ship = *w->figures().list.slots[bit->second];
                        for (std::uint32_t hi = 0; hi < ship.holds.size(); ++hi) {
                            const auto& h = ship.holds[hi];
                            if (h.goods != 0 && h.amount_88 >= anno::sim::kTon) {
                                anno::sim::UnloadCmd uc;
                                uc.ship = *sel_ship;
                                uc.warehouse = *kb_opt;
                                uc.hold = hi;
                                uc.goods = h.goods;
                                uc.tons = static_cast<std::uint32_t>(h.amount_88 / anno::sim::kTon);
                                if (w->apply(anno::sim::Command{driver.local_player(), uc}).ok()) {
                                    unloaded = true;
                                }
                            }
                        }
                    }
                }
                std::fprintf(stderr, "screenshot suite: docked & unloaded=%d\n", unloaded ? 1 : 0);
            }
        }
        auto try_place_near = [&](std::uint32_t type_id,
                                  anno::sim::TileXY center) -> std::optional<anno::sim::TileXY> {
            for (int r = 2; r <= 14; ++r) {
                for (int dy = -r; dy <= r; ++dy) {
                    for (int dx = -r; dx <= r; ++dx) {
                        if (std::abs(dx) != r && std::abs(dy) != r) {
                            continue;
                        }
                        const anno::sim::TileXY pt{center.x + dx, center.y + dy};
                        const auto bp = driver.evaluate_build_preview(anno::sim::TypeId{type_id},
                                                                      pt, pt, 0);
                        if (bp.city && bp.valid_count > 0 &&
                            bp.verdict == anno::sim::Reject::None && !bp.records.empty()) {
                            anno::sim::BuildCmd bc;
                            bc.city = *bp.city;
                            bc.placements.push_back(bp.records[0]);
                            if (w->apply(anno::sim::Command{driver.local_player(), bc}).ok()) {
                                return pt;
                            }
                        }
                    }
                }
            }
            return std::nullopt;
        };
        const auto forester_pt = try_place_near(801u, *founded_at);
        const auto house_pt = try_place_near(501u, *founded_at);
        const auto stand_pt = try_place_near(1310u, *founded_at);
        // Also plant Forest (104) saplings right near the Forester's hut to verify crop/forest planting!
        int planted_trees = 0;
        if (forester_pt) {
            for (int dy = -5; dy <= 5 && planted_trees < 6; ++dy) {
                for (int dx = -5; dx <= 5 && planted_trees < 6; ++dx) {
                    const anno::sim::TileXY pt{forester_pt->x + dx, forester_pt->y + dy};
                    const auto bp = driver.evaluate_build_preview(anno::sim::TypeId{104u}, pt, pt, 0);
                    if (bp.city && bp.valid_count > 0 &&
                        bp.verdict == anno::sim::Reject::None && !bp.records.empty()) {
                        anno::sim::BuildCmd bc;
                        bc.city = *bp.city;
                        bc.placements.push_back(bp.records[0]);
                        if (w->apply(anno::sim::Command{driver.local_player(), bc}).ok()) {
                            ++planted_trees;
                        }
                    }
                }
            }
        }
        // Advance 30s of sim so Forester walks out, chops trees, carries wood, and wildlife roams
        for (int step = 0; step < 60; ++step) {
            (void)w->advance(500);
        }
        (void)driver.rebuild_scene();
        const auto cur_sc2 = driver.scene();
        if (forester_pt) {
            const auto [fx_px, fy_px] = tile_to_scene_px(forester_pt->x, forester_pt->y, 1);
            cur_view = anno::render::Rect{static_cast<int>(fx_px) - static_cast<int>(W / 2),
                                          static_cast<int>(fy_px) - static_cast<int>(H / 2),
                                          static_cast<int>(W), static_cast<int>(H)};
        }
        reset_renderers(cur_sc2, cur_view);
        const auto figs2 = driver.figure_snapshots();
        cur_sprites = figures.build_sprites(figs2, std::nullopt, driver.local_player(),
                                            cur_sc2.get(), 8500, driver.world());
        std::fprintf(stderr,
                     "screenshot suite: placed forester=%d house=%d stand=%d forest104=%d figures=%zu sprites=%zu\n",
                     forester_pt ? 1 : 0, house_pt ? 1 : 0, stand_pt ? 1 : 0, planted_trees,
                     figs2.size(), cur_sprites.size());

        if (forester_pt) {
            const auto fb = driver.building_at_tile(*forester_pt);
            capture_at("11_forester_he_panel.png", anno::ui::InGameOverlay::None, false, false,
                       std::nullopt, fb, 8500);
        }
        if (house_pt) {
            const auto hb = driver.building_at_tile(*house_pt);
            capture_at("12_house_he_panel.png", anno::ui::InGameOverlay::None, false, false,
                       std::nullopt, hb, 9000);
        }
        if (auto kb = driver.building_at_tile(*founded_at)) {
            he_hud.sel_state.city_subtab = 4; // Raw materials 19-icon grid (matches f_00h27m30s.jpg)
            capture_at("13_kontor_he_goods.png", anno::ui::InGameOverlay::None, false, false,
                       std::nullopt, kb, 9500);
            he_hud.sel_state.city_subtab = 0;
        }
        if (stand_pt) {
            const auto sb = driver.building_at_tile(*stand_pt);
            capture_at("14_market_stand_he_panel.png", anno::ui::InGameOverlay::None, false, false,
                       std::nullopt, sb, 10000);
        }
        // 15: Zoom-0 close-up of Forester + planted Forest 104 + workers/civilians/wildlife/birds!
        if (forester_pt && cur_sc2) {
            const auto [z0x, z0y] = tile_to_scene_px(forester_pt->x, forester_pt->y, 0);
            const anno::render::Rect z0_view{static_cast<int>(z0x) - static_cast<int>(W / 2),
                                             static_cast<int>(z0y) - static_cast<int>(H / 2),
                                             static_cast<int>(W), static_cast<int>(H)};
            fr = std::make_unique<anno::render::FrameRenderer>(4, /*ships_in_chunks=*/false);
            fr->river_flow = anno::render::RiverFlowMode::Flow;
            if (auto gf3 = anno::render::gpu::GpuFrame::create(ctx, WGPUTextureFormat_RGBA8Unorm, lim)) {
                gf = std::move(gf3).value();
                std::tie(tex, tview) = gf->offscreen_target(W, H);
            }
            (void)fr->update_chunks(*cur_sc2, z0_view, 0);
            for (int f = 0; f < 10; ++f) {
                (void)gf->render(*fr, cur_sc2, z0_view, 0, static_cast<std::uint64_t>(f * 50),
                                 anno::render::WaterStyle::Enhanced, tview.get(), nullptr, {}, {},
                                 nullptr);
            }
            const auto fb = driver.building_at_tile(*forester_pt);
            auto gv0 = driver.build_game_hud_view(
                std::nullopt, 0, 144.0, true, true, fb, std::nullopt, false,
                static_cast<float>(forester_pt->x), static_cast<float>(forester_pt->y), 20.0f,
                12.0f, ui_state.selected_city_idx);
            if (he_hud.ok) {
                const auto* he_img = he_hud.compose(
                    static_cast<int>(W), static_cast<int>(H), 1.0f, driver, cur_sc2.get(),
                    forester_pt->x, forester_pt->y, 0, 1.0, *forester_pt, std::nullopt, 0, false,
                    fb, driver.first_own_city(), 11000, &gv0, /*force=*/true);
                if (he_img != nullptr && he_img->width == W && he_img->height == H) {
                    overlay.pixels = he_img->pixels;
                }
            }
            (void)gf->render(*fr, cur_sc2, z0_view, 0, 11000, anno::render::WaterStyle::Enhanced,
                             tview.get(), nullptr, {}, cur_sprites, &overlay);
            const auto pixels = gf->read_back(tex.get(), W, H, 4);
            const auto err =
                anno::app::write_png(out_dir / "15_zoom0_forester_workers_wildlife.png", W, H, pixels);
            std::fprintf(stderr, "screenshot 15_zoom0_forester_workers_wildlife.png (%zu bytes, err='%s')\n",
                         pixels.size(), err.c_str());
        }

        // 16..19: Targeted live WebGPU verification shots for Bathhouse (1377) animated pool Z-clip,
        // steep hillside draped cobblestone roads, ore badges + smooth territory veil + refused
        // Salt Mine ghost, and 5k Sandbox HUD + Kontor Shipyard lock states & stocked fill bars.
        {
            // Sandbox grant: 10M gold + 5000t of every resource + unlock all building tiers
            anno::sim::sandbox_grant_resources(*w, driver.local_player(), 10000000, 5000u, true);
            const auto city_ref = driver.first_own_city();
            auto try_place_rot = [&](std::uint32_t type_id, anno::sim::TileXY center,
                                     std::uint8_t rot,
                                     int max_r = 22) -> std::optional<anno::sim::TileXY> {
                for (int r = 2; r <= max_r; ++r) {
                    for (int dy = -r; dy <= r; ++dy) {
                        for (int dx = -r; dx <= r; ++dx) {
                            if (std::abs(dx) != r && std::abs(dy) != r) {
                                continue;
                            }
                            const anno::sim::TileXY pt{center.x + dx, center.y + dy};
                            const auto bp = driver.evaluate_build_preview(anno::sim::TypeId{type_id},
                                                                          pt, pt, rot);
                            if (bp.city && bp.valid_count > 0 &&
                                bp.verdict == anno::sim::Reject::None && !bp.records.empty()) {
                                anno::sim::BuildCmd bc;
                                bc.city = *bp.city;
                                bc.placements.push_back(bp.records[0]);
                                if (w->apply(anno::sim::Command{driver.local_player(), bc}).ok()) {
                                    return pt;
                                }
                            }
                        }
                    }
                }
                return std::nullopt;
            };
            const auto bath0_pt = try_place_rot(1377u, *founded_at, 0u, 22);
            const auto bath2_pt =
                try_place_rot(1377u, bath0_pt ? *bath0_pt : *founded_at, 2u, 22);
            std::optional<anno::sim::TileXY> sy_pt;
            for (std::uint8_t srot = 0; srot < 4 && !sy_pt; ++srot) {
                sy_pt = try_place_rot(1020u, *founded_at, srot, 24);
            }
            std::optional<anno::sim::TileXY> lsy_pt;
            for (std::uint8_t srot = 0; srot < 4 && !lsy_pt; ++srot) {
                lsy_pt = try_place_rot(1021u, *founded_at, srot, 28);
            }
            const auto mkt_pt = try_place_rot(1301u, *founded_at, 0u, 22);
            std::optional<anno::sim::TileXY> hill_pt;
            if (city_ref && city_ref->island.v < w->islands().size() &&
                w->islands()[city_ref->island.v].has_value()) {
                const auto& isl = *w->islands()[city_ref->island.v];
                const auto vg = anno::sim::VertexGrid::of(isl);
                int best_dh = 0;
                if (vg.ok()) {
                    const auto rect = isl.rect();
                    // Search inland grassy hillside tiles (lo >= 48, NOT coastal beach cliffs lo == 32)
                    // across the island; expand territory with a Market House if outside initial Kontor.
                    auto scan_hill = [&](bool owned_only) {
                        for (std::int32_t ty = rect.y0 + 3;
                             ty < rect.y0 + static_cast<std::int32_t>(rect.h) - 3; ++ty) {
                            for (std::int32_t tx = rect.x0 + 3;
                                 tx < rect.x0 + static_cast<std::int32_t>(rect.w) - 3; ++tx) {
                                const auto ti = isl.tile_index(tx, ty);
                                if (ti == anno::sim::kNoSlot || isl.tiles.object(ti) != 0u) {
                                    continue;
                                }
                                if (owned_only && isl.tiles.owner(ti) != city_ref->city.v) {
                                    continue;
                                }
                                const auto v00 = vg.at(tx, ty);
                                const auto v10 = vg.at(tx + 1, ty);
                                const auto v01 = vg.at(tx, ty + 1);
                                const auto v11 = vg.at(tx + 1, ty + 1);
                                if (!v00 || !v10 || !v01 || !v11) {
                                    continue;
                                }
                                const int lo = std::min({*v00, *v10, *v01, *v11});
                                const int hi = std::max({*v00, *v10, *v01, *v11});
                                const int dh = hi - lo;
                                // Real inland rolling/steep hill slope: lo >= 48, dh in [8..16]
                                if (lo >= 48 && dh >= 8 && dh <= 16 && dh > best_dh) {
                                    best_dh = dh;
                                    hill_pt = anno::sim::TileXY{tx, ty};
                                }
                            }
                        }
                    };
                    scan_hill(true);
                    if (!hill_pt) {
                        scan_hill(false);
                        if (hill_pt) {
                            (void)try_place_rot(1301u, *hill_pt, 0u, 14);
                        }
                    }
                }
                if (hill_pt) {
                    anno::sim::BuildCmd rbc;
                    rbc.city = *city_ref;
                    for (int dy = -2; dy <= 2; ++dy) {
                        for (int dx = -2; dx <= 2; ++dx) {
                            const anno::sim::TileXY rt{hill_pt->x + dx, hill_pt->y + dy};
                            const auto rbp = driver.evaluate_build_preview(anno::sim::TypeId{2500u},
                                                                           rt, rt, 0);
                            if (rbp.verdict == anno::sim::Reject::None && !rbp.records.empty()) {
                                rbc.placements.push_back(rbp.records[0]);
                            }
                        }
                    }
                    if (!rbc.placements.empty()) {
                        (void)w->apply(anno::sim::Command{driver.local_player(), rbc});
                    }
                }
                (void)w->apply(anno::sim::Command{
                    driver.local_player(),
                    anno::sim::make_prospect_ore_cmd({city_ref->island, founded_at->x, founded_at->y})});
            }
            (void)driver.rebuild_scene();
            const auto sc_v = driver.scene();
            auto render_z0_shot = [&](const char* fname, anno::sim::TileXY center,
                                      std::size_t grp, std::uint64_t tms,
                                      auto&& decorate,
                                      std::span<const anno::render::UnitSprite> units = {}) {
                if (!sc_v) {
                    return;
                }
                const auto [vx_px, vy_px] = tile_to_scene_px(center.x, center.y, grp);
                const anno::render::Rect vw{static_cast<int>(vx_px) - static_cast<int>(W / 2),
                                            static_cast<int>(vy_px) - static_cast<int>(H / 2),
                                            static_cast<int>(W), static_cast<int>(H)};
                auto fr_v = std::make_unique<anno::render::FrameRenderer>(4, false);
                fr_v->river_flow = anno::render::RiverFlowMode::Flow;
                fr_v->skip_animated_objects = true;
                auto gf_v_res = anno::render::gpu::GpuFrame::create(ctx, WGPUTextureFormat_RGBA8Unorm, lim);
                if (!gf_v_res) {
                    return;
                }
                auto gf_v = std::move(gf_v_res).value();
                auto [tx_v, tv_v] = gf_v->offscreen_target(W, H);
                (void)fr_v->update_chunks(*sc_v, vw, grp);
                for (int f = 0; f < 10; ++f) {
                    (void)gf_v->render(*fr_v, sc_v, vw, grp, tms,
                                       anno::render::WaterStyle::Enhanced, tv_v.get(), nullptr, {},
                                       {}, nullptr);
                }
                anno::assets::Rgba ov_v;
                ov_v.width = W;
                ov_v.height = H;
                ov_v.pixels.assign(std::size_t{W} * H * 4, 0);
                const auto pf_v = anno::app::pointer_frame(
                    vw, nullptr, grp, static_cast<double>(anno::render::kTile[grp].w),
                    static_cast<double>(anno::render::kTile[grp].h), sc_v, static_cast<int>(W),
                    static_cast<int>(H));
                std::vector<anno::render::SpriteDraw> gh_v;
                TerritoryMapCache tm_v;
                anno::render::RangeOverlaySpec ro_v;
                std::vector<anno::render::gpu::WaterHighlightTile> whl_v;
                decorate(ov_v, pf_v, gh_v, tm_v, ro_v, whl_v);
                gf_v->set_water_highlights(whl_v);
                gf_v->set_range_overlay(ro_v.active() ? &ro_v : nullptr);
                (void)gf_v->render(*fr_v, sc_v, vw, grp, tms, anno::render::WaterStyle::Enhanced,
                                   tv_v.get(), nullptr, gh_v, units, &ov_v, false, 1, nullptr);
                gf_v->set_range_overlay(nullptr);
                const auto px_v = gf_v->read_back(tx_v.get(), W, H, 4);
                const auto e_v = anno::app::write_png(out_dir / fname, W, H, px_v);
                std::fprintf(stderr, "screenshot %s (%zu bytes, err='%s')\n", fname, px_v.size(),
                             e_v.c_str());
            };
            auto noop_dec = [](anno::assets::Rgba&, const anno::app::PointerFrame&,
                               std::vector<anno::render::SpriteDraw>&, TerritoryMapCache&,
                               anno::render::RangeOverlaySpec&,
                               std::vector<anno::render::gpu::WaterHighlightTile>&) {};
            if (bath0_pt || bath2_pt) {
                const anno::sim::TileXY bc_pt =
                    (bath0_pt && bath2_pt)
                        ? anno::sim::TileXY{(bath0_pt->x + bath2_pt->x) / 2,
                                            (bath0_pt->y + bath2_pt->y) / 2}
                        : (bath0_pt ? *bath0_pt : *bath2_pt);
                render_z0_shot("16_bathhouse_zclip.png", bc_pt, 0, 900, noop_dec);
            }
            if (hill_pt) {
                render_z0_shot("17_steep_hill_draped_cobble.png", *hill_pt, 0, 1000, noop_dec);
            }
            {
                const auto ores_v = driver.discovered_ore_markers();
                const anno::sim::TileXY focus18 =
                    !ores_v.empty() ? anno::sim::TileXY{ores_v[0].x, ores_v[0].y} : *founded_at;
                render_z0_shot(
                    "18_ores_veil_refused_ghost.png", focus18, 1, 1100,
                    [&](anno::assets::Rgba& ov_v, const anno::app::PointerFrame& pf_v,
                        std::vector<anno::render::SpriteDraw>& gh_v, TerritoryMapCache& tm_v,
                        anno::render::RangeOverlaySpec& ro_v,
                        std::vector<anno::render::gpu::WaterHighlightTile>&) {
                        tm_v.ensure(driver.territory_view(), driver.world(),
                                    driver.local_player().v,
                                    static_cast<int>(driver.world()->settings().world_width),
                                    static_cast<int>(driver.world()->settings().world_height), 0,
                                    1u);
                        ro_v.dim_mode = anno::render::RangeOverlaySpec::DimMode::Territory;
                        ro_v.territory_tiles = tm_v.tiles.data();
                        ro_v.territory_w = tm_v.w;
                        ro_v.territory_h = tm_v.h;
                        ro_v.territory_rev = tm_v.rev;
                        const auto draw_badge = [&](const auto& ore) {
                            if (const auto pos = ore_badge_position(ov_v, pf_v, ore)) {
                                draw_ore_badge_under(ov_v, *pos, ore,
                                                     he_hud.tex_cache ? &*he_hud.tex_cache : nullptr);
                            }
                        };
                        for (const auto& ore : ores_v) {
                            draw_badge(ore);
                        }
                        if (ores_v.size() < 5u) {
                            static constexpr const char* kOreNames[5] = {"Iron", "Salt", "Gold",
                                                                         "Gems", "Marble"};
                            for (std::uint8_t k = 0; k < 5u; ++k) {
                                anno::app::GameSessionDriver::OreMarker demo{
                                    focus18.x - 4 + static_cast<int>(k) * 2, focus18.y + 3,
                                    kOreNames[k], k};
                                draw_badge(demo);
                            }
                        }
                        const anno::sim::TileXY ref_t{focus18.x + 2, focus18.y - 2};
                        if (auto prev = anno::app::make_type_preview(
                                *sc_v, anno::sim::TypeId{1216u}, 0, ref_t, 1, 1100, std::nullopt)) {
                            gh_v.insert(gh_v.end(), prev->sprites.begin(), prev->sprites.end());
                        }
                        const auto proj_v = make_outline_projection(pf_v, ref_t);
                        const auto ed_v = anno::app::footprint_outline({ref_t.x, ref_t.y, 3u, 4u});
                        (void)anno::app::draw_outline_rgba_under(
                            ed_v, proj_v, ov_v, anno::app::kOccupiedOutlineRgb);
                        anno::ui::UiCanvas rc_v(ov_v);
                        const char* why = "Requires a discovered mountain ore/salt deposit";
                        const int rtw = anno::ui::UiCanvas::measure_text(why, 1) + 16;
                        rc_v.fill_rect({420, 320, rtw, 22}, anno::ui::Color{44, 16, 14, 232});
                        rc_v.stroke_rect({420, 320, rtw, 22}, anno::ui::Color{224, 84, 72, 255}, 1);
                        rc_v.draw_text(428, 324, why, anno::ui::Color{255, 220, 210, 255}, 1, true);
                    });
            }
            render_z0_shot(
                "19_sandbox_5k_hud_kontor_shipyard.png", sy_pt ? *sy_pt : *founded_at, 1, 1200,
                [&](anno::assets::Rgba& ov_v, const anno::app::PointerFrame& /*pf_v*/,
                    std::vector<anno::render::SpriteDraw>& /*gh_v*/, TerritoryMapCache& /*tm_v*/,
                    anno::render::RangeOverlaySpec& /*ro_v*/,
                    std::vector<anno::render::gpu::WaterHighlightTile>&) {
                    auto gv19 = driver.build_game_hud_view(
                        std::nullopt, 1, 144.0, true, true, std::nullopt, std::nullopt, false,
                        static_cast<float>(founded_at->x), static_cast<float>(founded_at->y), 24.0f,
                        16.0f, 0);
                    // Exercise realistic mixed Small Shipyard lock state (Sm.Trade ready, Md/War
                    // gated by [Tech], Lg.* gated by [Lg.SY]) so visual verification checks all 3!
                    if (!gv19.own_cities.empty()) {
                        gv19.own_cities[0].has_small_shipyard = true;
                        gv19.own_cities[0].has_large_shipyard = false;
                        gv19.own_cities[0].ship_research_ok = {true, false, false, false, false, false};
                    }
                    auto mv19 = driver.build_mp_hud_view();
                    if (he_hud.ok) {
                        const auto* he_img = he_hud.compose(
                            static_cast<int>(W), static_cast<int>(H), 1.0f, driver, sc_v.get(),
                            founded_at->x, founded_at->y, 1, 1.0, anno::sim::TileXY{0, 0},
                            std::nullopt, 0, false, std::nullopt, driver.first_own_city(), 1200,
                            &gv19, /*force=*/true);
                        if (he_img != nullptr && he_img->width == W && he_img->height == H) {
                            ov_v.pixels = he_img->pixels;
                        }
                    }
                    ui_state.overlay = anno::ui::InGameOverlay::KontorPanel;
                    anno::ui::UiInput dummy_in;
                    (void)anno::ui::render_and_handle_ui(ov_v, ui_state, gv19, mv19, dummy_in,
                                                         1200);
                    ui_state.overlay = anno::ui::InGameOverlay::None;
                });

            // 20: In-place Market House upgrade (1301 -> 1305) + Dual-row bottom HUD build costs!
            if (mkt_pt) {
                render_z0_shot(
                    "20_market_upgrade_dual_hud.png", *mkt_pt, 1, 1300,
                    [&](anno::assets::Rgba& ov_v, const anno::app::PointerFrame& pf_v,
                        std::vector<anno::render::SpriteDraw>& gh_v, TerritoryMapCache& /*tm_v*/,
                        anno::render::RangeOverlaySpec& /*ro_v*/,
                        std::vector<anno::render::gpu::WaterHighlightTile>&) {
                        const auto bp = driver.evaluate_build_preview(
                            anno::sim::TypeId{1305u}, *mkt_pt, *mkt_pt, 0);
                        auto gv20 = driver.build_game_hud_view(
                            std::nullopt, 1, 144.0, true, true, std::nullopt, std::nullopt, false,
                            static_cast<float>(mkt_pt->x), static_cast<float>(mkt_pt->y), 24.0f,
                            16.0f, 0);
                        if (he_hud.ok) {
                            he_hud.construction_open = true;
                            he_hud.open_category = 3; // Public buildings
                            he_hud.placement_open = true;
                            const auto* he_img = he_hud.compose(
                                static_cast<int>(W), static_cast<int>(H), 1.0f, driver, sc_v.get(),
                                mkt_pt->x, mkt_pt->y, 1, 1.0, *mkt_pt, anno::sim::TypeId{1305u}, 0,
                                false, std::nullopt, driver.first_own_city(), 1300, &gv20, true);
                            if (he_img != nullptr && he_img->width == W && he_img->height == H) {
                                ov_v.pixels = he_img->pixels;
                            }
                            he_hud.construction_open = false;
                            he_hud.placement_open = false;
                        }
                        if (!bp.records.empty()) {
                            const auto& rec = bp.records[0];
                            if (auto prev = anno::app::make_type_preview(
                                    *sc_v, rec.type, rec.rotation,
                                    anno::sim::TileXY{rec.x, rec.y}, 1, 1300,
                                    bp.record_heights.empty()
                                        ? std::nullopt
                                        : std::optional<std::uint8_t>{bp.record_heights[0]})) {
                                gh_v.insert(gh_v.end(), prev->sprites.begin(), prev->sprites.end());
                            }
                            const auto proj_v =
                                make_outline_projection(pf_v, anno::sim::TileXY{rec.x, rec.y});
                            const auto rad_ed = anno::app::radius_outline(
                                {rec.x, rec.y, bp.footprint_w, bp.footprint_h}, bp.action_radius);
                            (void)anno::app::draw_outline_rgba_under(
                                rad_ed, proj_v, ov_v,
                                bp.verdict == anno::sim::Reject::None
                                    ? 0x20E020u
                                    : anno::app::kOccupiedOutlineRgb);
                        }
                    });
            }

            // 21 & 22: Authentic HE Large Shipyard panel (8-cannon dynamic hull dimming + clear
            // lower cost panel + cyan water highlight, then active build vertical green progress bar)
            if (lsy_pt) {
                const auto lsy_id = driver.building_at_tile(*lsy_pt);
                if (lsy_id) {
                    const auto show_yard = [&](const char* path, std::uint32_t kind, std::uint32_t guns) {
                        render_z0_shot(path, *lsy_pt, 1, 1400,
                        [&](anno::assets::Rgba& ov_v, const anno::app::PointerFrame& pf_v,
                            std::vector<anno::render::SpriteDraw>& /*gh_v*/,
                            TerritoryMapCache& /*tm_v*/, anno::render::RangeOverlaySpec& /*ro_v*/,
                            std::vector<anno::render::gpu::WaterHighlightTile>& whl_v) {
                            auto gv21 = driver.build_game_hud_view(
                                std::nullopt, 1, 144.0, true, true, lsy_id, std::nullopt, false,
                                static_cast<float>(lsy_pt->x), static_cast<float>(lsy_pt->y), 24.0f,
                                16.0f, 0);
                            he_hud.sel_state.shipyard_id = *lsy_id;
                            he_hud.sel_state.shipyard_staged_kind = kind;
                            he_hud.sel_state.shipyard_staged_cannons = guns;
                            he_hud.sel_state.shipyard_hover_kind = kind;
                            if (he_hud.ok) {
                                const auto* he_img = he_hud.compose(
                                    static_cast<int>(W), static_cast<int>(H), 1.0f, driver,
                                    sc_v.get(), lsy_pt->x, lsy_pt->y, 1, 1.0, *lsy_pt, std::nullopt,
                                    0, false, lsy_id, driver.first_own_city(), 1400, &gv21, true);
                                if (he_img != nullptr && he_img->width == W &&
                                    he_img->height == H) {
                                    ov_v.pixels = he_img->pixels;
                                }
                            }
                            if (gv21.selected_building) {
                                whl_v = collect_shipyard_water_highlights(
                                    pf_v.scene.get(), gv21.selected_building->tile_x,
                                    gv21.selected_building->tile_y,
                                    static_cast<int>(gv21.selected_building->footprint_w),
                                    static_cast<int>(gv21.selected_building->footprint_h));
                            }
                        });
                    };
                    show_yard("21_shipyard_cannon_filter_costs.png", 1506u, 8u);
                    if (driver.submit_command(anno::sim::make_set_golondrina_cmd(true))) {
                        show_yard("21b_golondrina_order.png", anno::sim::kGolondrinaKind, 2u);
                        driver.submit_command(anno::sim::make_set_golondrina_cmd(false));
                    }

                    // Start real timed ship build (1506, 8 cannons) and advance ~18s (~60%)!
                    if (city_ref) {
                        (void)w->apply(anno::sim::Command{
                            driver.local_player(),
                            anno::sim::make_start_ship_build_cmd({*city_ref, *lsy_id, 1506u, 8u})});
                        for (int st = 0; st < 18; ++st) {
                            w->advance(1000);
                        }
                    }
                    render_z0_shot(
                        "22_shipyard_building_progress.png", *lsy_pt, 1, 1500,
                        [&](anno::assets::Rgba& ov_v, const anno::app::PointerFrame& pf_v,
                            std::vector<anno::render::SpriteDraw>& /*gh_v*/,
                            TerritoryMapCache& /*tm_v*/, anno::render::RangeOverlaySpec& /*ro_v*/,
                            std::vector<anno::render::gpu::WaterHighlightTile>& whl_v) {
                            auto gv22 = driver.build_game_hud_view(
                                std::nullopt, 1, 144.0, true, true, lsy_id, std::nullopt, false,
                                static_cast<float>(lsy_pt->x), static_cast<float>(lsy_pt->y), 24.0f,
                                16.0f, 0);
                            he_hud.sel_state.shipyard_hover_kind = 0u;
                            if (he_hud.ok) {
                                const auto* he_img = he_hud.compose(
                                    static_cast<int>(W), static_cast<int>(H), 1.0f, driver,
                                    sc_v.get(), lsy_pt->x, lsy_pt->y, 1, 1.0, *lsy_pt, std::nullopt,
                                    0, false, lsy_id, driver.first_own_city(), 1500, &gv22, true);
                                if (he_img != nullptr && he_img->width == W &&
                                    he_img->height == H) {
                                    ov_v.pixels = he_img->pixels;
                                }
                            }
                            if (gv22.selected_building) {
                                whl_v = collect_shipyard_water_highlights(
                                    pf_v.scene.get(), gv22.selected_building->tile_x,
                                    gv22.selected_building->tile_y,
                                    static_cast<int>(gv22.selected_building->footprint_w),
                                    static_cast<int>(gv22.selected_building->footprint_h));
                            }
                        });
                }
            }
            // 23: Kleine Werft (Small Shipyard) locked Col-3 '?' slots + clear lower cost readout
            if (sy_pt) {
                const auto sy_id = driver.building_at_tile(*sy_pt);
                if (sy_id) {
                    render_z0_shot(
                        "23_kleine_werft_panel.png", *sy_pt, 1, 1600,
                        [&](anno::assets::Rgba& ov_v, const anno::app::PointerFrame& pf_v,
                            std::vector<anno::render::SpriteDraw>& /*gh_v*/,
                            TerritoryMapCache& /*tm_v*/, anno::render::RangeOverlaySpec& /*ro_v*/,
                            std::vector<anno::render::gpu::WaterHighlightTile>& whl_v) {
                            auto gv23 = driver.build_game_hud_view(
                                std::nullopt, 1, 144.0, true, true, sy_id, std::nullopt, false,
                                static_cast<float>(sy_pt->x), static_cast<float>(sy_pt->y), 24.0f,
                                16.0f, 0);
                            he_hud.sel_state.shipyard_id = *sy_id;
                            he_hud.sel_state.shipyard_staged_kind = 0u;
                            he_hud.sel_state.shipyard_staged_cannons = 0u;
                            he_hud.sel_state.shipyard_hover_kind = 1501u; // hover locked Lg. Warship
                            if (he_hud.ok) {
                                const auto* he_img = he_hud.compose(
                                    static_cast<int>(W), static_cast<int>(H), 1.0f, driver,
                                    sc_v.get(), sy_pt->x, sy_pt->y, 1, 1.0, *sy_pt, std::nullopt, 0,
                                    false, sy_id, driver.first_own_city(), 1600, &gv23, true);
                                if (he_img != nullptr && he_img->width == W &&
                                    he_img->height == H) {
                                    ov_v.pixels = he_img->pixels;
                                }
                            }
                            if (gv23.selected_building) {
                                whl_v = collect_shipyard_water_highlights(
                                    pf_v.scene.get(), gv23.selected_building->tile_x,
                                    gv23.selected_building->tile_y,
                                    static_cast<int>(gv23.selected_building->footprint_w),
                                    static_cast<int>(gv23.selected_building->footprint_h));
                            }
                        });
                }
            }

            // Exercise the optional hull in the same live sandbox, after the stock shipyard shots.
            const auto yard = sy_pt ? driver.building_at_tile(*sy_pt) : std::nullopt;
            if (city_ref && yard && driver.submit_command(anno::sim::make_set_golondrina_cmd(true)) &&
                driver.submit_command(anno::sim::make_start_ship_build_cmd(
                    {*city_ref, *yard, anno::sim::kGolondrinaKind, 2u}))) {
                driver.submit_command(anno::sim::make_set_golondrina_cmd(false));
                for (int step = 0; step < 32; ++step) {
                    w->advance(1000);
                }
                for (const auto& vessel : driver.figure_snapshots()) {
                    if (vessel.kind != anno::sim::kGolondrinaKind) {
                        continue;
                    }
                    anno::sim::MoveCmd sail;
                    sail.ship = vessel.id;
                    const auto goal = driver.snap_ship_move_target(
                        {vessel.pos.x / 256 - 12, vessel.pos.y / 256 + 12});
                    sail.target_x_q8 = goal.x * 256 + 128;
                    sail.target_y_q8 = goal.y * 256 + 128;
                    driver.submit_command(sail);
                    for (int step = 0; step < 12; ++step) {
                        w->advance(50);
                    }
                    const auto live = driver.figure_snapshots();
                    for (const auto& f : live) {
                        if (f.id == sail.ship) {
                            const auto sailing = figures.build_sprites(
                                live, std::nullopt, driver.local_player(), sc_v.get(), 6000, w);
                            render_z0_shot("23b_golondrina.png", {f.pos.x / 256, f.pos.y / 256},
                                           0, 6000, noop_dec, sailing);
                            break;
                        }
                    }
                    break;
                }
            }
        }
    }

    // 24..31: Authentic Huge 384/448 Super-Continent & UI Regression Verification
    {
        anno::sim::EndlessGenParams ep_h;
        ep_h.seed = 1679669627u;
        ep_h.player_count = 4u;
        ep_h.human_count = 1u;
        ep_h.map_size = anno::sim::GenMapSize::Huge;
        ep_h.island_size = anno::sim::GenIslandSize::Huge;
        ep_h.island_density = anno::sim::GenIslandDensity::Normal;
        ep_h.resources = anno::sim::GenResources::Plenty;
        ep_h.enhanced_rules = true;

        // 24: Singleplayer Setup World Preview for Huge World + Huge Islands
        {
            anno::ui::UiState st_h = ui_state;
            st_h.screen = anno::ui::AppScreen::SingleplayerSetup;
            st_h.overlay = anno::ui::InGameOverlay::None;
            st_h.endless_params = ep_h;
            auto gv = driver.build_game_hud_view(std::nullopt, 0, 144.0, true, true);
            auto mv = driver.build_mp_hud_view();
            (void)anno::ui::render_and_handle_ui(overlay, st_h, gv, mv, {}, 5000);
            (void)anno::app::write_png(out_dir / "24_huge_world_preview.png", W, H, overlay.pixels);
        }

        // Start the Huge 1792x1792 world and render authentic composed 448x448 / 384x384 continents!
        if (auto sh_ok = driver.start_endless(ep_h, /*with_scene=*/true); sh_ok.ok()) {
            const auto sc_h = driver.scene();
            const auto* wh = driver.world();
            if (sc_h && wh != nullptr) {
                auto render_world_shot = [&](const char* fname, double tx, double ty,
                                             std::size_t grp, bool draw_mp_hud) {
                    const auto [px, py] = tile_to_scene_px(tx, ty, grp);
                    const anno::render::Rect vr{static_cast<int>(px) - static_cast<int>(W / 2),
                                                static_cast<int>(py) - static_cast<int>(H / 2),
                                                static_cast<int>(W), static_cast<int>(H)};
                    auto fr_h = std::make_unique<anno::render::FrameRenderer>(4, false);
                    fr_h->river_flow = anno::render::RiverFlowMode::Flow;
                    anno::render::gpu::GpuLimits lim_h = lim;
                    lim_h.uploads_per_frame = 256;
                    auto gf_h = anno::render::gpu::GpuFrame::create(
                        ctx, WGPUTextureFormat_RGBA8Unorm, lim_h);
                    if (!gf_h) return;
                    auto [tex_h, tv_h] = gf_h.value()->offscreen_target(W, H);
                    (void)fr_h->update_chunks(*sc_h, vr, grp);
                    anno::assets::Rgba ov_h;
                    ov_h.width = W;
                    ov_h.height = H;
                    ov_h.pixels.assign(static_cast<std::size_t>(W) * H * 4u, 0u);
                    if (draw_mp_hud) {
                        std::optional<anno::sim::FigureId> s0;
                        for (const auto& f : driver.figure_snapshots()) {
                            if (f.is_ship && f.owner == driver.local_player()) {
                                s0 = f.id;
                                break;
                            }
                        }
                        auto gv_m = driver.build_game_hud_view(
                            s0, static_cast<std::uint8_t>(grp), 144.0, true, true, std::nullopt,
                            std::nullopt, false, static_cast<float>(tx), static_cast<float>(ty),
                            40.0f, 24.0f, 0);
                        if (he_hud.ok) {
                            if (const auto* he_img = he_hud.compose(
                                    static_cast<int>(W), static_cast<int>(H), 1.0f, driver,
                                    sc_h.get(), tx, ty, grp, 1.0,
                                    anno::sim::TileXY{static_cast<int>(tx), static_cast<int>(ty)},
                                    std::nullopt, 0, false, std::nullopt, std::nullopt, 5000,
                                    &gv_m, true);
                                he_img != nullptr && he_img->width == W && he_img->height == H) {
                                ov_h.pixels = he_img->pixels;
                            }
                        }
                        anno::ui::UiState st_m = ui_state;
                        st_m.screen = anno::ui::AppScreen::InGame;
                        st_m.overlay = anno::ui::InGameOverlay::None;
                        anno::ui::MpHudView mv_m;
                        mv_m.active = true;
                        mv_m.is_host = true;
                        mv_m.phase = anno::net::SessionPhase::Playing;
                        anno::net::LobbySeat seat0{};
                        seat0.seat_index = 0;
                        seat0.colour = 0;
                        seat0.name = "Altrion";
                        anno::net::LobbySeat seat1{};
                        seat1.seat_index = 1;
                        seat1.colour = 1; // dark red player colour
                        seat1.name = "KingOfAllTime";
                        mv_m.seats = {seat0, seat1};
                        mv_m.chat_log.push_back({100, 0, "Altrion", "Hallo! Huge islands look awesome."});
                        mv_m.chat_log.push_back({200, 1, "KingOfAllTime", "Readable bright red chat!"});
                        (void)anno::ui::render_and_handle_ui(ov_h, st_m, gv_m, mv_m, {}, 5000);
                    }
                    for (int f = 0; f < 16; ++f) {
                        (void)gf_h.value()->render(*fr_h, sc_h, vr, grp,
                                                   static_cast<std::uint64_t>(f * 50),
                                                   anno::render::WaterStyle::Enhanced, tv_h.get(),
                                                   nullptr, {}, {},
                                                   draw_mp_hud ? &ov_h : nullptr);
                    }
                    const auto pix = gf_h.value()->read_back(tex_h.get(), W, H, 4);
                    const auto err = anno::app::write_png(out_dir / fname, W, H, pix);
                    std::fprintf(stderr, "screenshot %s (%zu bytes, err='%s')\n", fname, pix.size(),
                                 err.c_str());
                };

                const anno::sim::Island* nord448 = nullptr;
                const anno::sim::Island* prairie448 = nullptr;
                const anno::sim::Island* steppe_big = nullptr;
                const anno::sim::Island* jungle_big = nullptr;
                const anno::sim::Island* polar1 = nullptr;
                const anno::sim::Island* polar2 = nullptr;
                const anno::sim::Island* tundra_big = nullptr;
                for (const auto& io : wh->islands()) {
                    if (!io || !io->terrain) continue;
                    const std::uint32_t iw = io->tiles.width();
                    std::size_t dry = 0, mtn = 0, riv = 0, nat = 0;
                    for (std::uint8_t hv : io->terrain->height) {
                        if (hv >= 32u) ++dry;
                        if (hv >= 64u) ++mtn;
                    }
                    for (std::size_t ti = 0; ti < std::size_t{iw} * io->tiles.height(); ++ti) {
                        const std::uint32_t oid = io->tiles.object(ti);
                        if (oid >= 2701u && oid <= 2707u) ++riv;
                        else if (oid >= 3000u && oid < 4000u) ++nat;
                    }
                    std::fprintf(stderr,
                                 "huge_world island#%u clim=%u %ux%u at (%d,%d) dry=%zu mtn=%zu "
                                 "riv=%zu nat=%zu ores=%zu\n",
                                 io->index.v, io->climate, iw, io->tiles.height(), io->tiles.x0(),
                                 io->tiles.y0(), dry, mtn, riv, nat, io->ore_objects.size());
                    if (io->climate == 2u && iw >= 384u && (!nord448 || riv > 0u)) {
                        nord448 = &*io;
                    }
                    if (io->climate == 3u && iw >= 384u && !prairie448) {
                        prairie448 = &*io;
                    }
                    if (io->climate == 5u && (!steppe_big || iw > steppe_big->tiles.width())) {
                        steppe_big = &*io;
                    }
                    if (io->climate == 4u && (!jungle_big || iw > jungle_big->tiles.width())) {
                        jungle_big = &*io;
                    }
                    if (io->climate == 0u && iw >= 128u) {
                        if (!polar1) polar1 = &*io;
                        else if (!polar2) polar2 = &*io;
                    }
                    if (io->climate == 1u && (!tundra_big || iw > tundra_big->tiles.width())) {
                        tundra_big = &*io;
                    }
                }
                if (nord448 != nullptr) {
                    const double cx = nord448->tiles.x0() + nord448->tiles.width() * 0.5;
                    const double cy = nord448->tiles.y0() + nord448->tiles.height() * 0.5;
                    render_world_shot("25_huge_448_nord_overview.png", cx, cy, 2, false);
                    render_world_shot("26_huge_448_nord_seam_closeup.png", cx, cy, 1, false);
                    render_world_shot("26b_huge_448_nord_seam_z0.png", cx, cy, 0, false);
                    // Find a river tile (or coastline) on nord448 for close-up inspection
                    double rtx = nord448->tiles.x0() + 80.0;
                    double rty = nord448->tiles.y0() + 80.0;
                    const std::uint32_t iw = nord448->tiles.width();
                    for (std::size_t ti = 0; ti < std::size_t{iw} * nord448->tiles.height(); ++ti) {
                        const std::uint32_t oid = nord448->tiles.object(ti);
                        if (oid == 2703u || oid == 2704u || oid == 2706u || oid == 2707u) {
                            rtx = nord448->tiles.x0() + static_cast<double>(ti % iw);
                            rty = nord448->tiles.y0() + static_cast<double>(ti / iw);
                            break;
                        }
                    }
                    render_world_shot("27_huge_448_nord_river_coast.png", rtx, rty, 1, false);
                    render_world_shot("31_mp_chat_and_ship_panel.png", rtx, rty, 1, true);
                }
                if (prairie448 != nullptr) {
                    render_world_shot("28_huge_448_prairie_closeup.png",
                                      prairie448->tiles.x0() + prairie448->tiles.width() * 0.5,
                                      prairie448->tiles.y0() + prairie448->tiles.height() * 0.5, 2,
                                      false);
                }
                if (steppe_big != nullptr) {
                    render_world_shot("29_huge_384_steppe_closeup.png",
                                      steppe_big->tiles.x0() + steppe_big->tiles.width() * 0.5,
                                      steppe_big->tiles.y0() + steppe_big->tiles.height() * 0.5, 2,
                                      false);
                }
                if (jungle_big != nullptr) {
                    render_world_shot("30_huge_384_jungle_closeup.png",
                                      jungle_big->tiles.x0() + jungle_big->tiles.width() * 0.5,
                                      jungle_big->tiles.y0() + jungle_big->tiles.height() * 0.5, 2,
                                      false);
                }
                if (polar1 != nullptr) {
                    render_world_shot("32_huge_polar_ice_1.png",
                                      polar1->tiles.x0() + polar1->tiles.width() * 0.5,
                                      polar1->tiles.y0() + polar1->tiles.height() * 0.5, 1, false);
                }
                if (polar2 != nullptr) {
                    render_world_shot("33_huge_polar_ice_2.png",
                                      polar2->tiles.x0() + polar2->tiles.width() * 0.5,
                                      polar2->tiles.y0() + polar2->tiles.height() * 0.5, 1, false);
                }
                if (tundra_big != nullptr) {
                    render_world_shot("34_huge_tundra.png",
                                      tundra_big->tiles.x0() + tundra_big->tiles.width() * 0.5,
                                      tundra_big->tiles.y0() + tundra_big->tiles.height() * 0.5, 2,
                                      false);
                }
            }
        }
    }

    std::fprintf(stderr, "screenshot suite complete -> %s\n", out_dir.string().c_str());
    return 0;
}

#endif

int run_interactive_app(const LaunchOptions& opt, const fs::path& game_dir) {
    // OPEN1503_PERF=1 also traces where startup time goes.
    const auto boot_t0 = Clock::now();
    const char* boot_env = std::getenv("OPEN1503_PERF");
#ifdef __ANDROID__
    const bool boot_trace = boot_env == nullptr || *boot_env != '0'; // a few lines in the log
#else
    const bool boot_trace = boot_env != nullptr && *boot_env != '\0' && *boot_env != '0';
#endif
    auto boot_mark = [&](const char* what) {
        if (boot_trace) {
            std::fprintf(stderr, "open1503: boot %-14s %7.0f ms%c", what,
                         std::chrono::duration<double, std::milli>(Clock::now() - boot_t0).count(),
                         10);
        }
    };
    // The same for loading a world later on: each step's own time.
    auto load_mark = [&, last = Clock::now()](const char* what) mutable {
        const auto now = Clock::now();
        if (boot_trace && what != nullptr) {
            std::fprintf(stderr, "open1503: load %-14s %7.0f ms%c", what,
                         std::chrono::duration<double, std::milli>(now - last).count(), 10);
        }
        last = now;
    };
    // Fingers are translated by TouchInput; SDL must not also turn them into mouse events.
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
    // Without this, SDL allows a resizable window every orientation, whatever the manifest says.
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO)) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    int win_w = opt.window_w > 0 ? opt.window_w : 1366;
    int win_h = opt.window_h > 0 ? opt.window_h : 768;
    const SDL_WindowFlags win_flags =
        SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY |
        (opt.headless ? SDL_WINDOW_HIDDEN : SDL_WindowFlags{0});
    SDL_Window* window = SDL_CreateWindow("OPEN1503 - Enhanced Edition", win_w, win_h, win_flags);
    if (window == nullptr) {
        std::fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    if (!opt.headless) {
#ifndef __ANDROID__ // would keep the on-screen keyboard open
        SDL_StartTextInput(window);
#endif
        SDL_GetWindowSizeInPixels(window, &win_w, &win_h);
    }
    win_w = std::max(320, win_w);
    win_h = std::max(240, win_h);
    boot_mark("window");

    // CPU fallback SDL renderer/texture (used in menus before GPU or if no GPU)
    SDL_Renderer* sdl_ren = nullptr;
    SDL_Texture* sdl_tex = nullptr;
    int tex_w = 0, tex_h = 0;

    // The language chosen in the options, before anything opens the game's files: they follow
    // OPEN1503_LANG. --lang and the variable itself come first; the automated modes ignore it.
    const auto profile_dir = anno::app::prepared_saves_dir();
    if (const char* env_l = std::getenv("OPEN1503_LANG");
        (env_l == nullptr || *env_l == '\0') && !opt.interactive_smoke_dir &&
        !opt.screenshot_suite_dir && !opt.perf_bench_out && !opt.mp_self_test) {
        if (const auto chosen = anno::app::load_profile_value(profile_dir, "language")) {
            const bool de =
                anno::ui::parse_language_code(*chosen) == anno::ui::UiLanguage::German;
#ifdef _WIN32
            _putenv_s("OPEN1503_LANG", de ? "Ger" : "Eng");
#else
            setenv("OPEN1503_LANG", de ? "Ger" : "Eng", 1);
#endif
        }
    }
    anno::app::GameSessionDriver driver(game_dir, profile_dir);
    anno::app::FigureLayer figures(game_dir);
    // Option B: interactive render & picking never block on foreground volume reads or joins.
    figures.set_async_only(true);
    bool world_fig_discovered = false;
    std::vector<anno::app::LiveFigureSnapshot> near_figs_scratch;
    HeHudShell he_hud;
    std::shared_ptr<const anno::app::StatusIconLayer> status_icons;
    anno::ui::UiState ui_state;
    auto refresh_saves = [&]() {
        auto primary = anno::ui::scan_save_slots(driver.saves_dir());
        const auto fb = anno::app::fallback_saves_dir();
        std::error_code ec;
        if (!fb.empty() && !std::filesystem::equivalent(fb, driver.saves_dir(), ec)) {
            auto extra = anno::ui::scan_save_slots(fb);
            for (auto& s : extra) {
                const bool dup = std::any_of(primary.begin(), primary.end(), [&](const auto& p) {
                    return p.path == s.path;
                });
                if (!dup) {
                    primary.push_back(std::move(s));
                }
            }
            std::sort(primary.begin(), primary.end(), [](const auto& a, const auto& b) {
                return a.modified > b.modified;
            });
        }
        ui_state.saves = std::move(primary);
    };
    // The menu's files are read while the GPU starts; until menu_files.get() below, nothing here
    // may touch what these threads fill in.
    anno::assets::Rgba fire_sheet;
    auto menu_files = std::async(std::launch::async, [&] {
#ifndef __ANDROID__ // there once something burns (wants_building_fire)
        auto fire = std::async(std::launch::async, [&] { fire_sheet = read_building_fire(); });
#endif
        auto icons = std::async(std::launch::async, [&] {
            if (auto sil = anno::app::StatusIconLayer::load(game_dir); sil.ok()) {
                status_icons = std::move(sil).value();
            }
        });
        auto lists = std::async(std::launch::async, [&] {
            ui_state.scenarios = driver.list_scenarios();
            refresh_saves();
        });
        (void)he_hud.init(game_dir);
    });
    // Both intro playback paths read master/mute directly, before the game mixer opens.
    ui_state.audio = anno::app::load_audio_profile(driver.saves_dir());
    bool audio_profile_dirty = false;
    auto store_mix = [&] {
        if (audio_profile_dirty && !anno::app::save_audio_profile(driver.saves_dir(), ui_state.audio)) {
            std::fprintf(stderr, "open1503: could not save audio settings\n");
        }
        audio_profile_dirty = false;
    };
    std::uint64_t ambience_check_ms = 0;
    // Which scenarios start, found out in the background when their list is first shown.
    struct ScenarioCheck {
        bool started = false;
        std::atomic<bool> stop{false};
        std::future<std::vector<std::string>> job;
        ~ScenarioCheck() { stop = true; } // the job's end is then waited for
    } scenario_check;
    const auto saved_name = anno::app::load_saved_player_name(driver.saves_dir());
    if (const auto saved_kp = anno::app::load_profile_value(driver.saves_dir(), "kontor_pos")) {
        ui_state.kontor_norm_pos = anno::app::parse_normalized_panel_pos(*saved_kp);
    }
    if (const auto saved_rm =
            anno::app::load_profile_value(driver.saves_dir(), "show_road_markers")) {
        ui_state.graphics.show_road_markers = (*saved_rm != "0");
    }
    if (const auto saved_as =
            anno::app::load_profile_value(driver.saves_dir(), "any_side_road_access")) {
        ui_state.graphics.any_side_road_access = (*saved_as == "1");
        ui_state.endless_params.any_side_road_access = ui_state.graphics.any_side_road_access;
    }
    if (const auto saved_scale = anno::app::load_profile_value(driver.saves_dir(), "ui_scale")) {
        const double v = std::atof(saved_scale->c_str());
        if (v >= 1.0 && v <= kMaxUiScale) {
            ui_state.graphics.ui_scale = static_cast<float>(v);
        }
    } else {
#ifdef __ANDROID__
        // Finger-sized by default, as far as the screen keeps room for the original layout.
        const float wanted = SDL_GetWindowDisplayScale(window);
        const float room = anno::app::largest_ui_scale(std::max(win_w, win_h),
                                                       std::min(win_w, win_h), kMaxUiScale);
        ui_state.graphics.ui_scale = std::clamp(wanted, 1.0f, room);
#else
        if (!opt.headless && win_h > 1200) {
            const float dscale = SDL_GetWindowDisplayScale(window);
            if (std::isfinite(dscale) && dscale >= 1.25f) {
                ui_state.graphics.ui_scale =
                    std::clamp(std::round(dscale * 10.0f) / 10.0f, 1.0f, 2.0f);
            }
        }
#endif
    }
    if (const auto saved_wl =
            anno::app::load_profile_value(driver.saves_dir(), "wildlife_density")) {
        const int v = std::atoi(saved_wl->c_str());
        if (v >= 0 && v <= static_cast<int>(anno::sim::kWildlifeDensityMax)) {
            ui_state.graphics.wildlife_density = static_cast<std::uint8_t>(v);
            ui_state.endless_params.wildlife_density = ui_state.graphics.wildlife_density;
        }
    }
    // Borderless fullscreen by default, remembered in the profile; --window and the automated
    // modes keep a window, --fullscreen forces it.
    {
        const bool automated = opt.perf_bench_out.has_value() || opt.mp_self_test ||
                               opt.screenshot_suite_dir.has_value() ||
                               opt.interactive_smoke_dir.has_value() || opt.headless;
        const auto saved_fs = anno::app::load_profile_value(driver.saves_dir(), "fullscreen");
        ui_state.graphics.fullscreen =
            !opt.headless &&
            (opt.fullscreen || (!automated && opt.window_w == 0 && saved_fs.value_or("1") != "0"));
        if (ui_state.graphics.fullscreen && SDL_SetWindowFullscreen(window, true)) {
            SDL_SyncWindow(window);
            SDL_GetWindowSizeInPixels(window, &win_w, &win_h);
            win_w = std::max(320, win_w);
            win_h = std::max(240, win_h);
        }
        if (!automated) {
            const auto saved = [&](std::string_view key, bool otherwise) {
                const auto value = anno::app::load_profile_value(driver.saves_dir(), key);
                return value ? *value != "0" : otherwise;
            };
            const auto number = [&](std::string_view key, int otherwise) {
                const auto value = anno::app::load_profile_value(driver.saves_dir(), key);
                return value ? std::atoi(value->c_str()) : otherwise;
            };
            int fps_default = 0, percent_default = 100;
            bool waves_default = ui_state.graphics.wave_simulation;
            bool water_default = ui_state.graphics.water_style == anno::render::WaterStyle::Enhanced;
#ifdef __ANDROID__
            // Battery and heat: 60 frames, no more pixels than the interface can use, and on
            // phones no wave simulation. All of it can be changed in the options.
            const bool tablet = SDL_IsTablet();
            fps_default = 60;
            waves_default = tablet;
            water_default = false; // three times the frame rate on a tablet's Maleoon 920C
            // A tablet's Maleoon 920C with 1600 lines: at most 14 ms of GPU time a frame at 75 %.
            percent_default = std::min(win_w, win_h) > (tablet ? 1200 : 1080) ? 75 : 100;
#endif
            const int fps = number("fps_limit", fps_default);
            ui_state.graphics.fps_limit = fps <= 0 ? 0 : std::clamp(fps, 20, 240);
            ui_state.graphics.render_percent =
                std::clamp(number("render_percent", percent_default), 50, 100);
            ui_state.graphics.wave_simulation = saved("wave_simulation", waves_default);
            ui_state.graphics.water_style = saved("enhanced_water", water_default)
                                                ? anno::render::WaterStyle::Enhanced
                                                : anno::render::WaterStyle::Original;
            ui_state.graphics.ragdolls = saved("ragdolls", ui_state.graphics.ragdolls);
            ui_state.graphics.blood = saved("blood", ui_state.graphics.blood);
            ui_state.graphics.show_fps = saved("show_fps", ui_state.graphics.show_fps);
            ui_state.graphics.log_gpu_times = saved("log_gpu_times", false);
            ui_state.graphics.battery_saver = saved("battery_saver", false);
            ui_state.graphics.vibration = saved("vibration", true);
        }
        (void)figures.set_ragdolls(ui_state.graphics.ragdolls, ui_state.graphics.blood);
    }
    if (opt.name_from_cli) {
        ui_state.mp_player_name = opt.player_name;
    } else if (saved_name) {
        ui_state.mp_player_name = *saved_name;
    } else {
        ui_state.mp_player_name = opt.player_name;
        if (!opt.start_endless && !opt.host_mp && opt.join_addr.empty() &&
            !opt.interactive_smoke_dir && !opt.screenshot_suite_dir) {
            ui_state.startup_name_prompt = true;
            ui_state.startup_name_focused = true;
        }
    }

    anno::audio::AudioEngine audio;
    std::optional<anno::formats::GameSource> opened_game_source;
    if (auto src = anno::formats::GameSource::open(game_dir); src.ok()) {
        opened_game_source = src.value();
    }
    if (!opt.lang.empty()) {
        ui_state.language = anno::ui::parse_language_code(opt.lang);
    } else if (const char* env_l = std::getenv("OPEN1503_LANG");
               env_l != nullptr && *env_l != '\0') {
        ui_state.language = anno::ui::parse_language_code(env_l);
    } else if (opened_game_source) {
        ui_state.language = anno::ui::detect_game_language(opened_game_source->language,
                                                           opened_game_source->texte_path());
    }
    anno::ui::set_active_language(ui_state.language);
    const anno::ui::UiLanguage language_at_start = ui_state.language;

#ifdef ANNO_VIEWER_GPU
    std::unique_ptr<WindowGpu> gpu =
        opt.headless ? create_headless_gpu(win_w, win_h, ui_state.graphics)
                     : create_window_gpu(window, win_w, win_h, ui_state.graphics,
                                         anno::app::load_profile_value(driver.saves_dir(),
                                                                       "river_quality")
                                             .value_or(""));
#endif
    boot_mark("gpu");
    menu_files.get();
    if (!fire_sheet.pixels.empty() && !figures.set_building_fire(fire_sheet)) {
        std::fprintf(stderr, "open1503: building_fire.png refused; drawing the original fire\n");
    }
    fire_sheet = {};
    ui_state.use_he_hud = he_hud.ok;
    boot_mark("assets");
    const bool use_gpu =
#ifdef ANNO_VIEWER_GPU
        (gpu != nullptr);
#else
        false;
#endif
    if (!use_gpu) {
        sdl_ren = SDL_CreateRenderer(window, nullptr);
    }

    // Skippable Health Notice + Original Anno 1503 Intro Video (1001.bik at 300% audio volume!)
    // Auto-skipped in automated smoke/self-test/direct-launch modes or with --skip-intro.
    bool intro_user_quit = false;
    const bool should_play_intro =
        !opt.skip_intro && !opt.interactive_smoke_dir && !opt.screenshot_suite_dir &&
        !opt.headless && !opt.start_endless && !opt.host_mp && opt.join_addr.empty() &&
        opened_game_source.has_value();
    if (should_play_intro) {
#ifdef ANNO_VIEWER_GPU
        // Scoped to the intro block (never function-local static) so SceneReclaimer/FrameRenderer
        // shut down cleanly before gpu.reset() and SDL_Quit().
        std::shared_ptr<const anno::render::Scene> intro_scene;
        std::unique_ptr<anno::render::FrameRenderer> intro_fr;
#endif
        auto present_intro_rgba = [&](const anno::assets::Rgba& img) {
            if (img.width == 0 || img.height == 0 || img.pixels.empty()) {
                return;
            }
            const std::uint64_t ts = SDL_GetTicks();
#ifdef ANNO_VIEWER_GPU
            if (use_gpu) {
                const std::uint32_t sw_w = static_cast<std::uint32_t>(win_w);
                const std::uint32_t sw_h = static_cast<std::uint32_t>(win_h);
                if (gpu->width != sw_w || gpu->height != sw_h) {
                    gpu->configure(sw_w, sw_h);
                }
                WGPUSurfaceTexture stex{};
                wgpuSurfaceGetCurrentTexture(gpu->surface.get(), &stex);
                if ((stex.status == WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal ||
                     stex.status == WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal) &&
                    stex.texture != nullptr) {
                    WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
                    vd.format = gpu->view_format;
                    vd.dimension = WGPUTextureViewDimension_2D;
                    anno::render::gpu::TextureView tview(wgpuTextureCreateView(stex.texture, &vd));
                    if (!intro_scene) {
                        auto s = anno::render::Scene::create(
                            "intro", {}, anno::assets::island::GroundTextures{},
                            anno::formats::anlagen::AnlagenFile{}, anno::render::Lift{});
                        intro_scene = std::shared_ptr<const anno::render::Scene>(std::move(s));
                    }
                    if (!intro_fr) {
                        intro_fr = std::make_unique<anno::render::FrameRenderer>(1, false);
                    }
                    const anno::render::Rect mv{0, 0, static_cast<int>(sw_w),
                                                static_cast<int>(sw_h)};
                    gpu->frame->set_world_size(0.0F, 0.0F);
                    (void)gpu->frame->render(*intro_fr, intro_scene, mv, 2, ts,
                                             anno::render::WaterStyle::Original, tview.get(),
                                             nullptr, {}, {}, &img);
                    wgpuSurfacePresent(gpu->surface.get());
                    wgpuTextureRelease(stex.texture);
                }
                return;
            }
#endif
            if (sdl_ren != nullptr) {
                if (tex_w != win_w || tex_h != win_h || sdl_tex == nullptr) {
                    if (sdl_tex != nullptr) {
                        SDL_DestroyTexture(sdl_tex);
                    }
                    sdl_tex = SDL_CreateTexture(sdl_ren, SDL_PIXELFORMAT_XRGB8888,
                                                SDL_TEXTUREACCESS_STREAMING, win_w, win_h);
                    tex_w = win_w;
                    tex_h = win_h;
                }
                std::vector<std::uint32_t> xrgb(
                    static_cast<std::size_t>(win_w) * static_cast<std::size_t>(win_h), 0u);
                anno::ui::composite_rgba_over_xrgb(img, xrgb.data(), win_w, win_h);
                SDL_UpdateTexture(sdl_tex, nullptr, xrgb.data(),
                                  win_w * static_cast<int>(sizeof(std::uint32_t)));
                SDL_RenderClear(sdl_ren);
                SDL_RenderTexture(sdl_ren, sdl_tex, nullptr, nullptr);
                SDL_RenderPresent(sdl_ren);
            }
        };

        auto poll_intro_skip = [&](bool& skipped, bool& quit_req) {
            SDL_Event ev;
            while (SDL_PollEvent(&ev)) {
                if (ev.type == SDL_EVENT_QUIT) {
                    quit_req = true;
                    skipped = true;
                } else if (ev.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
                    win_w = std::max(320, ev.window.data1);
                    win_h = std::max(240, ev.window.data2);
                } else if (ev.type == SDL_EVENT_KEY_DOWN ||
                           ev.type == SDL_EVENT_FINGER_DOWN ||
                           ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                    skipped = true;
                }
            }
        };

        // 1. Brief skippable Health Notice splash (2.5s)
        {
            bool skipped = false;
            const std::uint64_t t0 = SDL_GetTicks();
            anno::assets::Rgba splash;
            while (!skipped && (SDL_GetTicks() - t0) < 2500u) {
                poll_intro_skip(skipped, intro_user_quit);
                if (skipped) {
                    break;
                }
                splash.width = static_cast<std::uint16_t>(win_w);
                splash.height = static_cast<std::uint16_t>(win_h);
                splash.pixels.assign(
                    static_cast<std::size_t>(win_w) * static_cast<std::size_t>(win_h) * 4u, 0u);
                anno::ui::UiCanvas c(splash);
                c.fill_rect(anno::ui::Rect{0, 0, win_w, win_h}, anno::ui::Color{10, 12, 16, 255});
                const int pw = std::min(760, win_w - 64);
                const int ph = 240;
                const anno::ui::Rect box{(win_w - pw) / 2, (win_h - ph) / 2, pw, ph};
                c.draw_parchment_panel(box, "GESUNDHEITSHINWEIS / HEALTH NOTICE");
                c.draw_text_centered(anno::ui::Rect{box.x + 20, box.y + 62, box.w - 40, 26},
                                     "Please take regular breaks while playing Anno 1503.",
                                     anno::ui::theme::kInk, 1, false);
                c.draw_text_centered(
                    anno::ui::Rect{box.x + 20, box.y + 98, box.w - 40, 26},
                    "If you experience eye fatigue or discomfort, pause and rest.",
                    anno::ui::theme::kInkMuted, 1, false);
                c.draw_text_centered(anno::ui::Rect{box.x + 20, box.y + ph - 52, box.w - 40, 24},
                                     "Press any key or click to continue...",
                                     anno::ui::theme::kInkMuted, 1, false);
                present_intro_rgba(splash);
                SDL_Delay(16);
            }
        }

        // 2. Original Anno 1503 cinematic (Videos/1001.bik) at 300% audio volume via ffmpeg!
        const fs::path bik_path = opened_game_source->videos_root() / "1001.bik";
        std::error_code bik_ec;
        if (!intro_user_quit && fs::is_regular_file(bik_path, bik_ec)) {
#ifdef _WIN32
            auto spawn_pipe_win = [](const std::wstring& cmd, HANDLE& out_read,
                                     PROCESS_INFORMATION& out_pi) -> bool {
                SECURITY_ATTRIBUTES sa{};
                sa.nLength = sizeof(sa);
                sa.bInheritHandle = TRUE;
                HANDLE h_read = nullptr, h_write = nullptr;
                if (!CreatePipe(&h_read, &h_write, &sa, 1u << 20)) {
                    return false;
                }
                SetHandleInformation(h_read, HANDLE_FLAG_INHERIT, 0);
                HANDLE h_nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_WRITE, &sa,
                                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                STARTUPINFOW si{};
                si.cb = sizeof(si);
                si.dwFlags = STARTF_USESTDHANDLES;
                si.hStdOutput = h_write;
                si.hStdError = h_nul;
                si.hStdInput = nullptr;
                std::wstring mutable_cmd = cmd;
                const BOOL ok_p = CreateProcessW(nullptr, mutable_cmd.data(), nullptr, nullptr,
                                                 TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si,
                                                 &out_pi);
                CloseHandle(h_write);
                if (h_nul != INVALID_HANDLE_VALUE) {
                    CloseHandle(h_nul);
                }
                if (!ok_p) {
                    CloseHandle(h_read);
                    return false;
                }
                out_read = h_read;
                return true;
            };

            const std::wstring wpath = bik_path.wstring();
            // Decode stereo PCM at native level (44.1 kHz S16); volume is scaled by master gain below.
            std::vector<std::uint8_t> pcm_audio;
            bool audio_skipped = false;
            if (!ui_state.audio.muted) {
                HANDLE a_read = nullptr;
                PROCESS_INFORMATION a_pi{};
                const std::wstring acmd = L"ffmpeg -v error -i \"" + wpath +
                                          L"\" -vn -f s16le -ar 44100 -ac 2 pipe:1";
                if (spawn_pipe_win(acmd, a_read, a_pi)) {
                    std::uint8_t chunk[16384];
                    constexpr std::size_t kMaxPcm = 32u * 1024u * 1024u;
                    while (!audio_skipped && pcm_audio.size() < kMaxPcm) {
                        poll_intro_skip(audio_skipped, intro_user_quit);
                        if (audio_skipped) {
                            break;
                        }
                        DWORD avail = 0;
                        if (!PeekNamedPipe(a_read, nullptr, 0, nullptr, &avail, nullptr)) {
                            break;
                        }
                        if (avail == 0) {
                            if (WaitForSingleObject(a_pi.hProcess, 0) == WAIT_OBJECT_0) {
                                break;
                            }
                            SDL_Delay(2);
                            continue;
                        }
                        DWORD got = 0;
                        const DWORD want = static_cast<DWORD>(std::min<DWORD>(avail, sizeof(chunk)));
                        if (!ReadFile(a_read, chunk, want, &got, nullptr) || got == 0) {
                            break;
                        }
                        pcm_audio.insert(pcm_audio.end(), chunk, chunk + got);
                    }
                    CloseHandle(a_read);
                    TerminateProcess(a_pi.hProcess, 0);
                    WaitForSingleObject(a_pi.hProcess, 250);
                    CloseHandle(a_pi.hProcess);
                    CloseHandle(a_pi.hThread);
                }
            }

            // Stream 640x360 RGBA video frames paced to 30 fps
            constexpr int kVidW = 640;
            constexpr int kVidH = 360;
            constexpr std::size_t kFrameBytes =
                static_cast<std::size_t>(kVidW) * static_cast<std::size_t>(kVidH) * 4u;
            HANDLE v_read = nullptr;
            PROCESS_INFORMATION v_pi{};
            const std::wstring vcmd = L"ffmpeg -v error -i \"" + wpath +
                                      L"\" -an -f rawvideo -pix_fmt rgba -s 640x360 -r 30 pipe:1";
            if (!audio_skipped && spawn_pipe_win(vcmd, v_read, v_pi)) {
                SDL_AudioStream* intro_aud = nullptr;
                if (!pcm_audio.empty()) {
                    SDL_AudioSpec aspec{};
                    aspec.format = SDL_AUDIO_S16;
                    aspec.channels = 2;
                    aspec.freq = 44100;
                    intro_aud = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &aspec,
                                                          nullptr, nullptr);
                    if (intro_aud != nullptr) {
                        SDL_SetAudioStreamGain(intro_aud,
                                               std::clamp(ui_state.audio.master, 0.0f, 1.0f));
                        SDL_PutAudioStreamData(intro_aud, pcm_audio.data(),
                                               static_cast<int>(pcm_audio.size()));
                        SDL_ResumeAudioStreamDevice(intro_aud);
                    }
                }
                std::vector<std::uint8_t> raw_frame(kFrameBytes);
                anno::assets::Rgba out_img;
                bool skipped = false;
                const std::uint64_t vid_t0 = SDL_GetTicks();
                std::uint64_t frame_idx = 0;
                while (!skipped) {
                    std::size_t filled = 0;
                    bool eof = false;
                    while (filled < kFrameBytes) {
                        DWORD got = 0;
                        if (!ReadFile(v_read, raw_frame.data() + filled,
                                      static_cast<DWORD>(kFrameBytes - filled), &got, nullptr) ||
                            got == 0) {
                            eof = true;
                            break;
                        }
                        filled += got;
                    }
                    if (eof) {
                        break;
                    }
                    poll_intro_skip(skipped, intro_user_quit);
                    if (skipped) {
                        break;
                    }
                    out_img.width = static_cast<std::uint16_t>(win_w);
                    out_img.height = static_cast<std::uint16_t>(win_h);
                    out_img.pixels.assign(
                        static_cast<std::size_t>(win_w) * static_cast<std::size_t>(win_h) * 4u, 0u);
                    // Fill solid black background
                    for (std::size_t i = 3; i < out_img.pixels.size(); i += 4) {
                        out_img.pixels[i] = 255u;
                    }
                    // Aspect-ratio-preserved 16:9 blit into window
                    const double sx = static_cast<double>(win_w) / kVidW;
                    const double sy = static_cast<double>(win_h) / kVidH;
                    const double scale = std::min(sx, sy);
                    const int dw = std::max(1, static_cast<int>(std::lround(kVidW * scale)));
                    const int dh = std::max(1, static_cast<int>(std::lround(kVidH * scale)));
                    const int ox = (win_w - dw) / 2;
                    const int oy = (win_h - dh) / 2;
                    for (int dy = 0; dy < dh; ++dy) {
                        const int src_y = std::min(kVidH - 1, (dy * kVidH) / dh);
                        const std::uint8_t* src_row =
                            raw_frame.data() + static_cast<std::size_t>(src_y) * kVidW * 4u;
                        std::uint8_t* dst_row =
                            out_img.pixels.data() +
                            (static_cast<std::size_t>(oy + dy) * win_w + static_cast<std::size_t>(ox)) *
                                4u;
                        for (int dx = 0; dx < dw; ++dx) {
                            const int src_x = std::min(kVidW - 1, (dx * kVidW) / dw);
                            const std::uint8_t* sp = src_row + static_cast<std::size_t>(src_x) * 4u;
                            std::uint8_t* dp = dst_row + static_cast<std::size_t>(dx) * 4u;
                            dp[0] = sp[0];
                            dp[1] = sp[1];
                            dp[2] = sp[2];
                            dp[3] = 255u;
                        }
                    }
                    anno::ui::UiCanvas vc(out_img);
                    const std::string_view skip_lbl = anno::ui::tr("Click or press Esc to skip");
                    const int skip_w = anno::ui::UiCanvas::measure_text(skip_lbl, 1);
                    vc.draw_text(std::max(16, win_w - skip_w - 20), win_h - 28, skip_lbl,
                                 anno::ui::Color{220, 210, 185, 220}, 1, true);
                    present_intro_rgba(out_img);
                    ++frame_idx;
                    const std::uint64_t target_ms = vid_t0 + (frame_idx * 1000u) / 30u;
                    while (!skipped && SDL_GetTicks() < target_ms) {
                        poll_intro_skip(skipped, intro_user_quit);
                        if (!skipped) {
                            SDL_Delay(2);
                        }
                    }
                }
                if (intro_aud != nullptr) {
                    SDL_DestroyAudioStream(intro_aud);
                }
                CloseHandle(v_read);
                TerminateProcess(v_pi.hProcess, 0);
                WaitForSingleObject(v_pi.hProcess, 250);
                CloseHandle(v_pi.hProcess);
                CloseHandle(v_pi.hThread);
            }
#else
            // The same decoding as the Windows branch above, through posix_spawnp and pipes:
            // ffmpeg turns the Bink file into native-level stereo PCM, then into 640x360 RGBA
            // frames at 30 fps. Without ffmpeg in PATH the intro is skipped (logged once).
            const std::string path_u8 = anno::app::to_utf8(bik_path);
            std::vector<std::uint8_t> pcm_audio;
            bool audio_skipped = false;
            bool have_ffmpeg = true;
            if (!ui_state.audio.muted) {
                PipedChild a_child;
                if (a_child.start({"ffmpeg", "-v", "error", "-i", path_u8, "-vn", "-f", "s16le",
                                   "-ar", "44100", "-ac", "2", "pipe:1"})) {
                    std::uint8_t chunk[16384];
                    constexpr std::size_t kMaxPcm = 32u * 1024u * 1024u;
                    while (!audio_skipped && pcm_audio.size() < kMaxPcm) {
                        poll_intro_skip(audio_skipped, intro_user_quit);
                        if (audio_skipped) {
                            break;
                        }
                        const long got = a_child.read_some(chunk, sizeof(chunk), 2);
                        if (got == 0) {
                            break;
                        }
                        if (got > 0) {
                            pcm_audio.insert(pcm_audio.end(), chunk,
                                             chunk + static_cast<std::size_t>(got));
                        }
                    }
                } else {
                    have_ffmpeg = false;
                }
            }

            constexpr int kVidW = 640;
            constexpr int kVidH = 360;
            constexpr std::size_t kFrameBytes =
                static_cast<std::size_t>(kVidW) * static_cast<std::size_t>(kVidH) * 4u;
            PipedChild v_child;
            if (have_ffmpeg && !audio_skipped &&
                !v_child.start({"ffmpeg", "-v", "error", "-i", path_u8, "-an", "-f", "rawvideo",
                                "-pix_fmt", "rgba", "-s", "640x360", "-r", "30", "pipe:1"})) {
                have_ffmpeg = false;
            }
            if (!have_ffmpeg) {
                std::fprintf(stderr, "open1503: ffmpeg not found in PATH; skipping the intro video\n");
            } else if (!audio_skipped) {
                SDL_AudioStream* intro_aud = nullptr;
                if (!pcm_audio.empty()) {
                    SDL_AudioSpec aspec{};
                    aspec.format = SDL_AUDIO_S16;
                    aspec.channels = 2;
                    aspec.freq = 44100;
                    intro_aud = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &aspec,
                                                          nullptr, nullptr);
                    if (intro_aud != nullptr) {
                        SDL_SetAudioStreamGain(intro_aud,
                                               std::clamp(ui_state.audio.master, 0.0f, 1.0f));
                        SDL_PutAudioStreamData(intro_aud, pcm_audio.data(),
                                               static_cast<int>(pcm_audio.size()));
                        SDL_ResumeAudioStreamDevice(intro_aud);
                    }
                }
                std::vector<std::uint8_t> raw_frame(kFrameBytes);
                anno::assets::Rgba out_img;
                bool skipped = false;
                const std::uint64_t vid_t0 = SDL_GetTicks();
                std::uint64_t frame_idx = 0;
                while (!skipped && v_child.read_exact(raw_frame.data(), kFrameBytes)) {
                    poll_intro_skip(skipped, intro_user_quit);
                    if (skipped) {
                        break;
                    }
                    out_img.width = static_cast<std::uint16_t>(win_w);
                    out_img.height = static_cast<std::uint16_t>(win_h);
                    out_img.pixels.assign(
                        static_cast<std::size_t>(win_w) * static_cast<std::size_t>(win_h) * 4u, 0u);
                    for (std::size_t i = 3; i < out_img.pixels.size(); i += 4) {
                        out_img.pixels[i] = 255u;
                    }
                    const double sx = static_cast<double>(win_w) / kVidW;
                    const double sy = static_cast<double>(win_h) / kVidH;
                    const double scale = std::min(sx, sy);
                    const int dw = std::max(1, static_cast<int>(std::lround(kVidW * scale)));
                    const int dh = std::max(1, static_cast<int>(std::lround(kVidH * scale)));
                    const int ox = (win_w - dw) / 2;
                    const int oy = (win_h - dh) / 2;
                    for (int dy = 0; dy < dh; ++dy) {
                        const int src_y = std::min(kVidH - 1, (dy * kVidH) / dh);
                        const std::uint8_t* src_row =
                            raw_frame.data() + static_cast<std::size_t>(src_y) * kVidW * 4u;
                        std::uint8_t* dst_row =
                            out_img.pixels.data() +
                            (static_cast<std::size_t>(oy + dy) * static_cast<std::size_t>(win_w) +
                             static_cast<std::size_t>(ox)) *
                                4u;
                        for (int dx = 0; dx < dw; ++dx) {
                            const int src_x = std::min(kVidW - 1, (dx * kVidW) / dw);
                            const std::uint8_t* sp = src_row + static_cast<std::size_t>(src_x) * 4u;
                            std::uint8_t* dp = dst_row + static_cast<std::size_t>(dx) * 4u;
                            dp[0] = sp[0];
                            dp[1] = sp[1];
                            dp[2] = sp[2];
                            dp[3] = 255u;
                        }
                    }
                    anno::ui::UiCanvas vc(out_img);
                    const std::string_view skip_lbl = anno::ui::tr("Click or press Esc to skip");
                    const int skip_w = anno::ui::UiCanvas::measure_text(skip_lbl, 1);
                    vc.draw_text(std::max(16, win_w - skip_w - 20), win_h - 28, skip_lbl,
                                 anno::ui::Color{220, 210, 185, 220}, 1, true);
                    present_intro_rgba(out_img);
                    ++frame_idx;
                    const std::uint64_t target_ms = vid_t0 + (frame_idx * 1000u) / 30u;
                    while (!skipped && SDL_GetTicks() < target_ms) {
                        poll_intro_skip(skipped, intro_user_quit);
                        if (!skipped) {
                            SDL_Delay(2);
                        }
                    }
                }
                if (intro_aud != nullptr) {
                    SDL_DestroyAudioStream(intro_aud);
                }
            }
#endif
        }
#ifdef ANNO_VIEWER_GPU
        if (gpu && gpu->frame) {
            gpu->frame->wait();
        }
#endif
    }
    if (intro_user_quit) {
        audio.shutdown();
#ifdef ANNO_VIEWER_GPU
        if (gpu && gpu->frame) {
            gpu->frame->wait();
        }
        gpu.reset();
#endif
        if (sdl_tex != nullptr) {
            SDL_DestroyTexture(sdl_tex);
            sdl_tex = nullptr;
        }
        if (sdl_ren != nullptr) {
            SDL_DestroyRenderer(sdl_ren);
            sdl_ren = nullptr;
        }
        SDL_StopTextInput(window);
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 0;
    }
    if (opened_game_source.has_value()) {
        (void)audio.init(*opened_game_source);
        audio.set_settings(anno::app::mixer_settings(
            ui_state.audio, opt.interactive_smoke_dir.has_value() || opt.headless));
        audio.set_music_mood(anno::audio::MusicMood::Menu);
    }

    // Scene chunk renderer + camera + placement state (start at crisp 1:1 native Zoom-0 like HE!)
    std::unique_ptr<anno::render::FrameRenderer> frames;
    std::uint64_t loaded_scene_gen = 0;
    bool gpu_frame_has_world = false;
    std::size_t zoom_group = 0;
    double zoom_scale = 1.0;
    const anno::render::ZoomLevels& zoom_levels = anno::render::ZoomLevels::original();
    const double kZoomMinTileW = static_cast<double>(anno::render::kTile[2].w) * 0.55;
    const double kZoomNativeTileW = static_cast<double>(anno::render::kTile[0].w);
    // U5: scale maximum zoom-in cleanly with display height (2x on 1080p up to 4x = 336 px on 4K)
    // and share one deterministic stop list between mouse wheel and HUD +/- zoom buttons.
    auto zoom_max_tile_w = [&]() -> double {
        const double scale = std::clamp(2.0 * static_cast<double>(win_h) / 1080.0, 2.0, 4.0);
        return kZoomNativeTileW * scale;
    };
    auto build_zoom_stops = [&]() -> std::vector<double> {
        const double max_w = zoom_max_tile_w();
        std::vector<double> stops = {
            std::max(kZoomMinTileW, 14.0),
            zoom_levels.tile_w(2),
            30.0,
            zoom_levels.tile_w(1),
            60.0,
            zoom_levels.tile_w(0),
            126.0,
            kZoomNativeTileW * 2.0,
        };
        if (max_w > kZoomNativeTileW * 2.35) {
            stops.push_back(kZoomNativeTileW * 3.0);
        }
        if (max_w > stops.back() + 4.0) {
            stops.push_back(max_w);
        }
        return stops;
    };
    double zoom_now = kZoomNativeTileW;
    double zoom_target = kZoomNativeTileW;
    double zoom_anchor_x = 0.0;
    double zoom_anchor_y = 0.0;
    double zoom_shift_x = 0.0;
    double zoom_shift_y = 0.0;
    // Keep the cross-over away from the native stops. This leaves enough
    // room to bridge a late level without exceeding the physical grid.
    auto zoom_upscale = [&]() {
        return std::max(1.2, anno::app::zoom_max_upscale_for_grid(win_w, win_h, zoom_levels));
    };
    std::optional<std::size_t> zoom_waiting;
#ifdef ANNO_VIEWER_GPU
    double zoom_bridge_ms = 0.0;
    std::uint64_t last_pointer_move_ms = 0;
    std::optional<std::pair<double, double>> zoom_hover;
#endif

    struct FrameView {
        anno::render::Rect view;
        anno::render::Resample resample;
        bool exact_native = false;
        const anno::render::Resample* resample_ptr() const {
            return exact_native ? nullptr : &resample;
        }
    };
    auto compute_frame_view = [](double cx, double cy, std::uint32_t out_w, std::uint32_t out_h,
                                 double scale) -> FrameView {
        FrameView fv;
        if (std::abs(scale - 1.0) <= 0.002) {
            const int vx = static_cast<int>(std::llround(cx)) - static_cast<int>(out_w) / 2;
            const int vy = static_cast<int>(std::llround(cy)) - static_cast<int>(out_h) / 2;
            fv.view = anno::render::Rect{vx, vy, static_cast<int>(out_w), static_cast<int>(out_h)};
            fv.resample.scale = 1.0;
            fv.resample.offset_x = 0.0;
            fv.resample.offset_y = 0.0;
            fv.resample.filter = anno::render::ResampleFilter::Nearest;
            fv.resample.out_w = out_w;
            fv.resample.out_h = out_h;
            fv.resample.sharpen = 0.0f;
            fv.exact_native = true;
            return fv;
        }
        // Integer 2x / 3x magnification: use Nearest for crisp 2x2 / 3x3 pixel blocks, while
        // stepping offset_x/offset_y in exact 1-physical-pixel increments so panning glides
        // smoothly 1 screen pixel at a time instead of jumping 2 or 3 pixels per step.
        if (scale >= 2.0 && scale == std::round(scale)) {
            const double iscale = std::round(scale);
            const int isc = static_cast<int>(iscale);
            const int step = anno::render::kResampleGridStep;
            const int min_gw =
                static_cast<int>((out_w + static_cast<std::uint32_t>(isc) - 1u) /
                                 static_cast<std::uint32_t>(isc)) +
                2;
            const int min_gh =
                static_cast<int>((out_h + static_cast<std::uint32_t>(isc) - 1u) /
                                 static_cast<std::uint32_t>(isc)) +
                2;
            const int gw = ((min_gw + step - 1) / step) * step;
            const int gh = ((min_gh + step - 1) / step) * step;
            const double left = cx - static_cast<double>(out_w) / (2.0 * iscale);
            const double top = cy - static_cast<double>(out_h) / (2.0 * iscale);
            int vx = static_cast<int>(std::floor(left));
            int vy = static_cast<int>(std::floor(top));
            int sub_x = static_cast<int>(std::llround((left - static_cast<double>(vx)) * iscale));
            int sub_y = static_cast<int>(std::llround((top - static_cast<double>(vy)) * iscale));
            if (sub_x >= isc) {
                vx += sub_x / isc;
                sub_x %= isc;
            }
            if (sub_y >= isc) {
                vy += sub_y / isc;
                sub_y %= isc;
            }
            fv.view = anno::render::Rect{vx, vy, gw, gh};
            fv.resample.scale = iscale;
            fv.resample.offset_x = static_cast<double>(sub_x) / iscale;
            fv.resample.offset_y = static_cast<double>(sub_y) / iscale;
            fv.resample.filter = anno::render::ResampleFilter::Nearest;
            fv.resample.out_w = out_w;
            fv.resample.out_h = out_h;
            fv.resample.sharpen = 0.0f;
            fv.exact_native = false;
            return fv;
        }
        // Fractional intermediate zoom scales:
        // - Near-unity / upscaling (>= 0.78): anti-ringed 4x4 Catmull-Rom bicubic in scale_fs
        //   (eliminates concentric expanding blur/sharpness waves during smooth zoom!).
        // - Strong minification (< 0.78): coverage-weighted Area/Box with matched gentle CAS.
        const auto rv = anno::render::resampled_view(
            cx, cy, out_w, out_h, scale,
            scale >= (1.0 / 7.0) ? anno::render::ResampleFilter::Area
                                 : anno::render::ResampleFilter::Box);
        fv.view = rv.view;
        fv.resample = rv.resample;
        fv.resample.sharpen = (scale >= 0.78) ? 0.25f : 0.30f;
#ifdef __ANDROID__
        const bool cheap = true;
#else
        static const bool cheap = std::getenv("OPEN1503_DIRECT_ZOOM") != nullptr;
#endif
        if (cheap && scale < 0.78) {
            fv.resample.direct = true;
            fv.resample.sharpen = 0.0f; // sharpening takes five area samples per pixel, not one
        }
        fv.exact_native = false;
        return fv;
    };
    // Cached ephemeral objects patch to hide trees/grass instantly under active placement ghosts
    std::shared_ptr<const anno::render::ObjectsPatch> cached_ghost_patch;
    std::weak_ptr<const anno::render::Scene> patch_scene;
    std::size_t patch_group = 99;
    std::size_t patch_island = 0;
    std::vector<std::size_t> patch_indices;
    std::uint64_t patch_serial = 0;
    double cam_cx = 0.0;
    double cam_cy = 0.0;
    std::uint8_t cam_rot = 0;
    std::uint8_t build_rot = 0;
    std::optional<anno::sim::FigureId> selected_ship; // the one the panel shows
    // All ships selected together. Counts only while selected_ship is one of them, so whatever
    // sets or drops selected_ship need not know about it: see fleet().
    std::vector<anno::sim::FigureId> selected_fleet;
    const auto fleet = [&]() -> std::vector<anno::sim::FigureId> {
        if (!selected_ship) {
            return {};
        }
        return std::find(selected_fleet.begin(), selected_fleet.end(), *selected_ship) !=
                       selected_fleet.end()
                   ? selected_fleet
                   : std::vector{*selected_ship};
    };
    std::vector<anno::sim::FigureId> selected_units;
    struct QueuedWaypoint {
        int tile_x = 0;
        int tile_y = 0;
        int x_q8 = 0;
        int y_q8 = 0;
        bool is_ship = false;
        bool is_attack = false;
    };
    std::map<anno::sim::FigureId, std::deque<QueuedWaypoint>> waypoint_queues;
    std::map<anno::sim::FigureId, std::uint64_t> waypoint_dispatch_ms;
    const auto standing_tiles = [&](const std::vector<anno::sim::FigureId>& ids) {
        std::vector<anno::sim::TileXY> out;
        for (const auto id : ids) {
            const auto* f = driver.world() != nullptr
                                ? anno::sim::find_figure(driver.world()->figures(), id)
                                : nullptr;
            out.push_back(f != nullptr ? anno::sim::TileXY{f->pos.x >> 8, f->pos.y >> 8}
                                       : anno::sim::TileXY{});
        }
        return out;
    };
    std::optional<anno::sim::BuildingId> selected_building;
    std::optional<anno::sim::FigureId> founding_armed_ship;
    std::size_t prev_own_city_count = 0;
    bool prev_own_city_init = false;
    std::optional<anno::sim::TypeId> armed_build_type;
    bool demolish_armed = false;
    bool build_dragging = false;
    anno::sim::TileXY build_drag_start{0, 0};
    bool field_dragging = false;
    anno::sim::TileXY field_drag_start{0, 0};
    bool house_dragging = false;
    anno::sim::TileXY house_drag_start{0, 0};
    bool demolish_dragging = false;
    anno::sim::TileXY demolish_drag_start{0, 0};
    SDL_Cursor* default_cursor = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
    SDL_Cursor* demolish_cursor = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_CROSSHAIR);
    bool demolish_cursor_active = false;
    auto update_tool_cursor = [&](bool want_demolish) {
        if (want_demolish == demolish_cursor_active) {
            return;
        }
        demolish_cursor_active = want_demolish;
        if (want_demolish && demolish_cursor != nullptr) {
            SDL_SetCursor(demolish_cursor);
        } else if (default_cursor != nullptr) {
            SDL_SetCursor(default_cursor);
        }
    };
    bool box_dragging = false;
    bool box_double_click = false;
    int box_x0 = 0, box_y0 = 0;
    bool right_dragging = false;
    bool right_down_chrome = false;
    int drag_last_x = 0, drag_last_y = 0;
    int drag_total_px = 0;
    anno::app::RoadVariantDeck road_deck;
    anno::app::GhostBlink ghost_blink;
    anno::app::GhostState prev_ghost_state = anno::app::GhostState::Hidden;
    bool he_ui_press = false;
    bool minimap_dragging = false;
    bool minimap_drag_dirty = false;
    std::optional<anno::app::MinimapWindow> minimap_drag_window;
    anno::app::MinimapHover minimap_hover;
    // The perf bench's stand-in for a cursor resting on the next jump's minimap spot
    // (OPEN1503_BENCH_HOVER_MS before each jump but the first).
    std::optional<std::pair<double, double>> bench_hint_tile;
    std::size_t ship_cycle_idx = 0;
    std::size_t unit_cycle_idx = 0;
    std::optional<anno::sim::FigureId> last_recruited_unit;
    bool kontor_was_open = false;
    std::optional<anno::sim::CityRef> kontor_bound_city;
    std::optional<anno::sim::BuildingId> kontor_bound_bldg;
    std::optional<anno::sim::FigureId> kontor_bound_ship;
    std::optional<anno::sim::FigureId> kontor_bound_unit;

    // 4-angle rotated Scene cache with background pre-rotation & per-island incremental updates:
    // shares SpriteCache/FrameTable/SeaPattern caches with base so first rotation never re-decodes.
    struct RotPrewarm {
        std::mutex mutex;
        std::atomic<bool> cancel{false};
        std::uint64_t world_gen = 0;
        std::array<std::shared_ptr<const anno::render::Scene>, 4> ready;
        std::thread worker;
        ~RotPrewarm() {
            cancel.store(true, std::memory_order_release);
            if (worker.joinable()) {
                worker.join();
            }
        }
    };
    std::shared_ptr<RotPrewarm> rot_prewarm;
    std::array<std::shared_ptr<const anno::render::Scene>, 4> rot_scenes;
    std::array<std::unique_ptr<anno::render::FrameRenderer>, 4> rot_frames;
    std::array<std::vector<std::size_t>, 4> rot_pending_islands;
    std::uint64_t rot_world_gen = 0;
    TerritoryMapCache territory_map_cache;
    RangeBuildingsCache range_buildings_cache;
    // Background prefetch of the parked rotations' visible chunks while the camera rests: a
    // turn's first visit otherwise builds every visible chunk in one frame (~150 ms at
    // 2560x1440). One small pool, lent to one parked renderer at a time.
    std::unique_ptr<anno::render::ChunkWorkers> rot_bg_workers;
    int rot_bg_target = -1;            // the rotation whose parked renderer holds the pool
    std::array<bool, 4> rot_bg_done{}; // its visible chunks are cached for the resting camera
    std::array<double, 5> rot_bg_cam{};
    std::uint64_t rot_bg_still_ms = 0;
    // Short-capped deferred rotation: lets the background pool warm a cold angle while keeping
    // the old frame smooth instead of spiking 24-36 ms synchronously in rotate_camera().
    int rot_pending = 0;
    std::uint64_t rot_pending_ms = 0;
    std::uint64_t rot_req_seq = 0;
    std::uint64_t rot_req_id = 0;
    bool rot_req_warned = false;
    bool rot_switch_due = false;
    constexpr std::uint64_t kRotWaitMaxMs = 60;      // S-06 diagnostic deadline (never forces incomplete swap)
    constexpr std::uint64_t kRotHardTimeoutMs = 1500; // Review #4: retain coherent view & cancel on deadline
    // U-11 / Review #12: cached rectangular field drag evaluation keyed by geometry, tile/owner
    // mutations, paying city & actual stock/funds/free-build/overwrite mode; cleared on gesture end.
    struct FieldDragCache {
        bool valid = false;
        anno::sim::TypeId type{};
        anno::sim::TileXY start{};
        anno::sim::TileXY end{};
        std::uint8_t rot = 0;
        std::uint64_t scene_gen = 0;
        std::uint64_t tile_gen = 0;
        std::optional<anno::sim::CityRef> pay_city;
        std::int64_t gold = 0;
        std::uint32_t wood = 0;
        std::uint32_t tools = 0;
        std::uint32_t bricks = 0;
        std::uint32_t marble = 0;
        bool free_build = false;
        bool allow_overwrite = false;
        anno::app::GameSessionDriver::FieldRectPreviewResult result;
        void clear() { valid = false; }
    };
    FieldDragCache field_drag_cache;
    // Per-frame cache for evaluate_build_preview (avoids re-running the 26x26 mountain deposit
    // spiral and placement checks on every frame when cursor/state has not changed).
    struct BuildPreviewCache {
        bool valid = false;
        anno::sim::TypeId type{};
        anno::sim::TileXY start{};
        anno::sim::TileXY end{};
        std::uint8_t rot = 0;
        std::uint64_t scene_gen = 0;
        std::uint64_t tile_gen = 0;
        std::uint64_t bldg_gen = 0;
        std::int64_t gold = 0;
        std::uint32_t wood = 0;
        std::uint32_t tools = 0;
        std::uint32_t bricks = 0;
        std::uint32_t marble = 0;
        bool free_build = false;
        anno::app::GameSessionDriver::BuildPreviewResult result;
        void clear() { valid = false; }
    };
    BuildPreviewCache build_preview_cache;
    // Cached Layer-3 Market/Kontor cart road reach BFS (avoids re-running full-island BFS per frame).
    struct CartReachCache {
        bool valid = false;
        std::uint64_t scene_gen = 0;
        std::uint64_t tile_gen = 0;
        std::uint64_t bldg_gen = 0;
        std::uint32_t island_id = 0xFFFFFFFFu;
        std::uint32_t city_id = 0xFFFFFFFFu;
        std::vector<anno::sim::TileXY> extra_roads;
        bool has_market = false;
        std::vector<std::uint8_t> reach;
        void clear() { valid = false; }
    };
    CartReachCache cart_reach_cache;
    // Newly committed placements stay rendered opaque until driver.scene() rebuilds with them,
    // preventing the 1-frame disappearance blink between click-commit and background scene sync.
    struct PendingCommitGhost {
        anno::sim::PlacementWire rec;
        std::optional<std::uint8_t> h_ov;
        bool clip_coastal = false;
        std::weak_ptr<const anno::render::Scene> submit_scene;
        std::uint64_t submit_ms = 0;
    };
    std::vector<PendingCommitGhost> pending_commit_ghosts;
    std::optional<anno::app::ArmedCostPreview> active_drag_cost;
    std::optional<anno::app::ArmedCostPreview> prev_drag_cost;
    std::optional<anno::app::GameSessionDriver::HouseDragPreviewResult> frame_house_drag;
    // Visible chunks the last GPU frame still lacked (SIZE_MAX before the first one).
    std::size_t shown_missing = SIZE_MAX;
    auto reclaim_rot_bg = [&]() {
        if (rot_bg_target >= 0 && rot_frames[static_cast<std::size_t>(rot_bg_target)]) {
            rot_bg_workers = rot_frames[static_cast<std::size_t>(rot_bg_target)]->take_workers();
        }
        rot_bg_target = -1;
        rot_bg_done = {};
    };

    // A rotated scene's island patches (3-16 ms each, several a second while the sim runs)
    // run on a background thread, one at a time: declared above clear_rot_cache so world switches
    // and shutdown always join any in-flight patch before tearing down GPU/SDL.
    struct RotPatchJob {
        std::uint8_t r = 0;
        std::uint64_t world_gen = 0;
        std::shared_ptr<const anno::render::Scene> from;
        std::vector<std::size_t> islands;
        std::future<anno::app::RotatedScenePatch> result;
    };
    std::optional<RotPatchJob> rot_patch;
    std::vector<std::thread> sea_prewarm_threads;
    auto join_sea_prewarm = [&]() {
        for (auto& th : sea_prewarm_threads) {
            if (th.joinable()) {
                th.join();
            }
        }
        sea_prewarm_threads.clear();
    };

    auto clear_rot_cache = [&]() {
        rot_pending = 0;
        rot_switch_due = false;
        if (rot_patch) {
            if (rot_patch->result.valid()) {
                rot_patch->result.wait();
            }
            rot_patch.reset();
        }
        join_sea_prewarm();
        reclaim_rot_bg();
        if (rot_prewarm) {
            rot_prewarm->cancel.store(true, std::memory_order_release);
            if (rot_prewarm->worker.joinable()) {
                rot_prewarm->worker.join();
            }
            rot_prewarm.reset();
        }
        for (auto& s : rot_scenes) {
            s.reset();
        }
        for (auto& f : rot_frames) {
            f.reset();
        }
        for (auto& p : rot_pending_islands) {
            p.clear();
        }
        rot_world_gen = driver.scene_generation();
        territory_map_cache.invalidate_world();
        range_buildings_cache.invalidate_world();
        cached_ghost_patch.reset();
        patch_scene.reset();
    };

    auto world_dims = [&]() -> std::pair<int, int> {
        if (const auto* ww_ptr = driver.world()) {
            return {static_cast<int>(ww_ptr->settings().world_width),
                    static_cast<int>(ww_ptr->settings().world_height)};
        }
        return {1024, 1024};
    };

    // Apply the same rotated map limits to forecasts, coverage checks and
    // the actual camera. A wheel anchor near a corner can leave the map.
    auto clamp_camera_for_rot = [&](double cx, double cy, std::size_t g,
                                    std::uint8_t r) -> std::pair<double, double> {
        const auto [ww, wh] = world_dims();
        const double vw = (r & 1u) ? wh : ww;
        const double vh = (r & 1u) ? ww : wh;
        const double tw = zoom_levels.tile_w(g), th = zoom_levels.tile_h(g);
        const double vx = cy / th - cx / tw, vy = cy / th + cx / tw;
        if (vw > 0 && vh > 0 && (vx < 0 || vx > vw || vy < 0 || vy > vh)) {
            return anno::render::tile_screen(std::clamp(vx, 0.0, vw), std::clamp(vy, 0.0, vh), tw, th);
        }
        return {cx, cy};
    };
    auto clamp_camera = [&](double cx, double cy, std::size_t g) -> std::pair<double, double> {
        return clamp_camera_for_rot(cx, cy, g, cam_rot);
    };

    auto center_camera_on_tile = [&](double tx, double ty) {
        const auto [ww, wh] = world_dims();
        const auto [vx, vy] =
            (cam_rot & 3u) != 0u ? anno::app::world_to_view_pt(tx, ty, ww, wh, cam_rot)
                                 : std::pair<double, double>{tx, ty};
        const auto [sx, sy] = tile_to_scene_px(vx, vy, zoom_group);
#ifdef ANNO_VIEWER_GPU
        // On long-distance jumps (minimap click / city jump), allow a capped 12 ms chunk upload
        // burst so newly visible chunks appear complete on Frame 0 instead of flashing L-shaped
        // sea placeholders across half an island.
        if (gpu && gpu->frame && std::hypot(sx - cam_cx, sy - cam_cy) > 256.0) {
            gpu->frame->request_initial_burst(12.0);
        }
#endif
        cam_cx = sx;
        cam_cy = sy;
        zoom_anchor_x = zoom_anchor_y = 0.0;
        zoom_shift_x = zoom_shift_y = 0.0;
        zoom_waiting.reset();
#ifdef ANNO_VIEWER_GPU
        zoom_hover.reset();
#endif
    };

    auto poll_rot_patch = [&]() {
        if (!rot_patch ||
            rot_patch->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return;
        }
        RotPatchJob job = std::move(*rot_patch);
        rot_patch.reset();
        auto patched = job.result.get();
        if (job.world_gen != rot_world_gen) {
            return; // the world was replaced meanwhile (clear_rot_cache)
        }
        if (rot_scenes[job.r] != job.from || !patched.scene) {
            // The scene was replaced meanwhile: patch those islands again from the new one.
            for (const std::size_t idx : job.islands) {
                auto& pend = rot_pending_islands[job.r];
                if (std::find(pend.begin(), pend.end(), idx) == pend.end()) {
                    pend.push_back(idx);
                }
            }
            return;
        }
        rot_scenes[job.r] = std::move(patched.scene);
        const bool shown = job.r == (cam_rot & 3u);
        anno::render::FrameRenderer* fr = shown ? frames.get() : rot_frames[job.r].get();
        if (fr != nullptr && !patched.invalidated_keys.empty()) {
            fr->invalidate(patched.invalidated_keys, rot_scenes[job.r]->generation());
            rot_bg_done[job.r] = false;
        }
        if (shown) {
            cached_ghost_patch.reset();
            patch_scene.reset();
        }
    };
    auto island_overlaps_view = [](const anno::render::Scene& sc_check, std::size_t island_idx,
                                   std::size_t g, const anno::render::Rect& v) -> bool {
        const auto& lv = sc_check.levels();
        std::size_t base_g = g;
        unsigned shift = 0u;
        if (lv.size() > g && g >= lv.built_count()) {
            base_g = lv.ancestor(g);
            shift = lv[g].shift;
        }
        if (base_g >= sc_check.layouts.size()) {
            return true;
        }
        const int x0 = v.x << shift;
        const int y0 = v.y << shift;
        const int x1 = (v.x + v.w) << shift;
        const int y1 = (v.y + v.h) << shift;
        constexpr int kRoofPad = 256;
        for (const auto& pl : sc_check.layouts[base_g]) {
            if (pl.index == island_idx) {
                return pl.bounds.x - kRoofPad < x1 && pl.bounds.x + pl.bounds.w + kRoofPad > x0 &&
                       pl.bounds.y - kRoofPad < y1 && pl.bounds.y + pl.bounds.h + kRoofPad > y0;
            }
        }
        return false;
    };
    auto rot_patch_busy_for = [&](std::uint8_t r) -> bool {
        return rot_patch.has_value() && rot_patch->r == r;
    };
    auto rot_view_patch_clean = [&](std::uint8_t r, const anno::render::Scene& sc_check,
                                    std::size_t g, const anno::render::Rect& v) -> bool {
        if (r == 0u) {
            return true;
        }
        for (const std::size_t idx : rot_pending_islands[r]) {
            if (island_overlaps_view(sc_check, idx, g, v)) {
                return false;
            }
        }
        if (rot_patch.has_value() && rot_patch->r == r) {
            for (const std::size_t idx : rot_patch->islands) {
                if (island_overlaps_view(sc_check, idx, g, v)) {
                    return false;
                }
            }
        }
        return true;
    };
    auto kick_rot_patch = [&](std::uint8_t r, const anno::render::Rect* priority_view = nullptr,
                              std::size_t priority_g = 0u) {
        if (rot_patch || r == 0u || !rot_scenes[r] || rot_pending_islands[r].empty()) {
            return;
        }
        const auto base = driver.scene();
        if (!base) {
            return;
        }
        std::vector<std::size_t> batch;
        auto& pend = rot_pending_islands[r];
        if (priority_view != nullptr) {
            // Pull ONLY islands overlapping the destination viewport so a requested rotation or
            // parked-view prefetch never stalls on offscreen AI islands mutating elsewhere.
            std::vector<std::size_t> rest;
            rest.reserve(pend.size());
            for (const std::size_t idx : pend) {
                if (island_overlaps_view(*rot_scenes[r], idx, priority_g, *priority_view)) {
                    batch.push_back(idx);
                } else {
                    rest.push_back(idx);
                }
            }
            pend = std::move(rest);
            if (batch.empty()) {
                return;
            }
        } else {
            // Idle background drain: cap to 2 islands per batch so a sudden rotation request
            // never waits behind a long multi-island offscreen patch.
            constexpr std::size_t kMaxBgBatch = 2u;
            if (pend.size() <= kMaxBgBatch) {
                batch = std::move(pend);
                pend.clear();
            } else {
                batch.assign(pend.begin(), pend.begin() + static_cast<std::ptrdiff_t>(kMaxBgBatch));
                pend.erase(pend.begin(), pend.begin() + static_cast<std::ptrdiff_t>(kMaxBgBatch));
            }
        }
        const auto [ww, wh] = world_dims();
        RotPatchJob job;
        job.r = r;
        job.world_gen = rot_world_gen;
        job.from = rot_scenes[r];
        job.islands = std::move(batch);
        job.result = std::async(std::launch::async,
                                [from = job.from, base, islands = job.islands, ww, wh, r] {
                                    return anno::app::update_rotated_scene_islands(
                                        from, base, islands, ww, wh, r);
                                });
        rot_patch = std::move(job);
    };

    auto resolve_render_scene =
        [&](const std::shared_ptr<const anno::render::Scene>& base)
            -> std::shared_ptr<const anno::render::Scene> {
        const std::uint8_t r = cam_rot & 3u;
        poll_rot_patch();
        if (!base || r == 0u) {
            return base;
        }
        if (rot_world_gen != driver.scene_generation()) {
            clear_rot_cache();
        }
        const auto [ww, wh] = world_dims();
        if (!rot_scenes[r] && rot_prewarm && rot_prewarm->world_gen == rot_world_gen) {
            const std::lock_guard lock(rot_prewarm->mutex);
            if (rot_prewarm->ready[r]) {
                rot_scenes[r] = std::move(rot_prewarm->ready[r]);
            }
        }
        if (!rot_scenes[r]) {
            rot_scenes[r] = anno::app::rotate_scene_for_view(base, ww, wh, r);
            rot_pending_islands[r].clear();
        } else if (rot_pending == 0) {
            // Drain pending offscreen island updates only when no user rotation is pending so
            // background AI ticks never occupy the patch slot ahead of a requested turn.
            kick_rot_patch(r);
        }
        return rot_scenes[r];
    };

    auto gpu_direct_active = [&]() -> bool {
#ifdef ANNO_VIEWER_GPU
        return use_gpu && gpu && gpu->frame && gpu->direct_render;
#else
        return false;
#endif
    };

    auto make_frame_renderer = [&]() {
        const bool direct_gpu = gpu_direct_active();
        const std::size_t threads =
            direct_gpu ? 0u
                       : std::clamp<std::size_t>(std::thread::hardware_concurrency() / 2u, 2u, 8u);
        auto fr = std::make_unique<anno::render::FrameRenderer>(threads, !use_gpu);
        fr->skip_animated_objects = use_gpu;
        fr->river_flow = ui_state.graphics.river_flow ? anno::render::RiverFlowMode::Flow
                                                      : anno::render::RiverFlowMode::Legacy;
        if (direct_gpu) {
            fr->budget.total_bytes = 0;
            fr->zoom_ring_enabled = false;
            fr->prewarm_far_levels = false;
            return fr;
        }
        // GPU-built objects layer (the viewer's
        // ANNO_VIEW_GPU_CHUNKS): workers keep the draw list, the compositor's compute pass draws it.
        // On by default with the GPU: the composed frame is identical to Cpu (gpu_chunk_build_test),
        // cold jumps 10-20 % faster, revisited far views 6-9 ms instead of 120-237 (docs/perf).
        // ANNO_VIEW_GPU_CHUNKS=off keeps the CPU objects layer.
        const char* gpu_chunks = std::getenv("ANNO_VIEW_GPU_CHUNKS");
        if (use_gpu && !(gpu_chunks != nullptr && std::string_view(gpu_chunks) == "off")) {
            fr->chunk_builder = anno::render::ChunkBuilder::GpuList;
            // The ground, terrain and sea field of chunks no river reaches from the GPU too
            // (ChunkBuilder::GpuGround); ANNO_VIEW_GPU_GROUND=off keeps them on the CPU.
            // Only where the device can run the pass: those chunks carry no CPU ground.
            bool ground_ready = false;
#ifdef ANNO_VIEWER_GPU
            ground_ready = gpu && gpu->frame && gpu->frame->gpu_ground_ready();
#endif
            const char* gpu_ground = std::getenv("ANNO_VIEW_GPU_GROUND");
            if (!(gpu_ground != nullptr && std::string_view(gpu_ground) == "off") &&
                ground_ready) {
                fr->chunk_builder = anno::render::ChunkBuilder::GpuGround;
            }
        }
        auto adapter_cls = anno::render::ChunkBudgetAdapter::IntegratedOrUnknown;
#ifdef ANNO_VIEWER_GPU
        if (gpu) {
            if (gpu->ctx.adapter_type == WGPUAdapterType_DiscreteGPU) {
                adapter_cls = anno::render::ChunkBudgetAdapter::Discrete;
            } else if (gpu->ctx.adapter_type == WGPUAdapterType_CPU) {
                adapter_cls = anno::render::ChunkBudgetAdapter::Software;
            }
        }
#endif
        const std::uint64_t ram_bytes =
            static_cast<std::uint64_t>(std::max(0, SDL_GetSystemRAM())) * std::uint64_t{1024} *
            std::uint64_t{1024};
        fr->budget = anno::render::default_chunk_budget(adapter_cls, ram_bytes);
        fr->zoom_ring_enabled = true;
        fr->prewarm_far_levels = true;
        if (fr->budget.total_bytes > 0) {
            // Four rotation FrameRenderers coexist (active + 3 parked); cap each to 256-512 MiB
            // instead of 2 GiB each so total CPU chunk cache stays bounded across rotations.
            fr->budget.total_bytes = std::clamp<std::size_t>(
                fr->budget.total_bytes / 8u, std::size_t{256} << 20, std::size_t{512} << 20);
        }
        return fr;
    };

    auto rebuild_chunk_renderer =
        [&](bool sync_visible = false,
            std::unique_ptr<anno::render::ChunkWorkers> existing_workers = nullptr) {
        if (!driver.scene()) {
            return;
        }
        const bool direct_gpu = gpu_direct_active();
        const std::size_t threads =
            direct_gpu ? 0u
                       : std::clamp<std::size_t>(std::thread::hardware_concurrency() / 2u, 2u, 8u);
        frames = make_frame_renderer();
        if (!direct_gpu && sync_visible && win_w > 0 && win_h > 0) {
            if (const auto sc_sync = resolve_render_scene(driver.scene())) {
                const auto fv_sync = compute_frame_view(
                    cam_cx, cam_cy, static_cast<std::uint32_t>(win_w),
                    static_cast<std::uint32_t>(win_h), zoom_scale);
                // Build only the active zoom group synchronously (workers fill other groups async).
                frames->fill_visible_sync(sc_sync, fv_sync.view, zoom_group);
            }
        }
        if (!direct_gpu) {
            if (!existing_workers) {
                existing_workers = std::make_unique<anno::render::ChunkWorkers>(threads);
            }
            frames->set_workers(std::move(existing_workers));
        }
        cached_ghost_patch.reset();
        patch_scene.reset();
    };

    // U-08: Shared unobscured play-area pivot offset & rotation center transform used identically
    // by rotate_camera() and background rotation prefetch so 4x90° turns return within <= 1px.
    auto pivot_scene_offset = [&]() -> std::pair<double, double> {
        const bool enh = driver.world() && driver.world()->rules().forestry_claim_hygiene;
        if (!enh || !ui_state.use_he_hud || !he_hud.ok || win_w <= 0 || win_h <= 0 ||
            zoom_scale <= 0.0) {
            return {0.0, 0.0};
        }
        const auto ht = he_hud.transform(win_w, win_h, ui_state.graphics.ui_scale);
        const double sidebar_px = 245.0 * static_cast<double>(ht.k);
        const double bottom_px = 36.0 * static_cast<double>(ht.k);
        const double play_cx = std::max(0.0, (static_cast<double>(win_w) - sidebar_px) * 0.5);
        const double play_cy = std::max(0.0, (static_cast<double>(win_h) - bottom_px) * 0.5);
        return {(play_cx - static_cast<double>(win_w) * 0.5) / zoom_scale,
                (play_cy - static_cast<double>(win_h) * 0.5) / zoom_scale};
    };
    auto rotated_camera_center_for = [&](std::uint8_t dst_rot) -> std::pair<double, double> {
        const auto [ww, wh] = world_dims();
        const auto [ox, oy] = pivot_scene_offset();
        const double lift_h = anno::render::pick_geometry(zoom_group, 1.0).lift;
        auto cur_sc = resolve_render_scene(driver.scene());
        double z_pivot = 0.0;
        auto [vx, vy] = scene_px_to_tile(cam_cx + ox, cam_cy + oy, zoom_group);
        if (cur_sc != nullptr && lift_h > 0.0) {
            // Converge onto the true terrain elevation under the viewport center so rotating 180
            // degrees around a mountain keeps the peak & ore markers centered on screen.
            for (int it = 0; it < 3; ++it) {
                const float gh = cur_sc
                                     ->ground_height(static_cast<float>(vx), static_cast<float>(vy))
                                     .value_or(0.0f);
                z_pivot = static_cast<double>(gh);
                std::tie(vx, vy) =
                    scene_px_to_tile(cam_cx + ox, cam_cy + oy + z_pivot * lift_h, zoom_group);
            }
        }
        const auto [wx, wy] = anno::app::view_to_world_pt(vx, vy, ww, wh, cam_rot);
        const auto [rx, ry] = (dst_rot & 3u) != 0u
                                  ? anno::app::world_to_view_pt(wx, wy, ww, wh, dst_rot)
                                  : std::pair<double, double>{wx, wy};
        const auto [sx, sy] = tile_to_scene_px(rx, ry, zoom_group);
        // Review #4: clamp destination center identically for prefetch, readiness and swap.
        return clamp_camera_for_rot(sx - ox, sy - z_pivot * lift_h - oy, zoom_group, dst_rot);
    };

    auto rotate_camera = [&](int delta) {
        const std::uint8_t old_r = cam_rot & 3u;
        const std::uint8_t new_r =
            static_cast<std::uint8_t>((static_cast<int>(old_r) + delta + 4) & 3);
        if (new_r == old_r) {
            return;
        }
        const auto [new_cx, new_cy] = rotated_camera_center_for(new_r);
        reclaim_rot_bg(); // the incoming renderer may hold the prefetch pool
        // Park the outgoing rotation's CPU chunk cache and move the single worker pool across.
        std::unique_ptr<anno::render::ChunkWorkers> shared_workers;
        if (frames) {
            shared_workers = frames->take_workers();
            rot_frames[old_r] = std::move(frames);
        }
        cam_rot = new_r;
        box_dragging = false;
        right_dragging = false;
        right_down_chrome = false;
        zoom_anchor_x = 0.0;
        zoom_anchor_y = 0.0;
        zoom_shift_x = 0.0;
        zoom_shift_y = 0.0;
        minimap_hover = {};
        std::tie(cam_cx, cam_cy) = clamp_camera(new_cx, new_cy, zoom_group);
        zoom_waiting.reset();
#ifdef ANNO_VIEWER_GPU
        zoom_hover.reset();
#endif
        frames = std::move(rot_frames[new_r]);
#ifdef ANNO_VIEWER_GPU
        if (gpu && gpu->frame) {
            gpu->frame->switch_rotation_slot(new_r);
        }
#endif
        if (frames) {
            frames->river_flow = ui_state.graphics.river_flow
                                     ? anno::render::RiverFlowMode::Flow
                                     : anno::render::RiverFlowMode::Legacy;
            if (shared_workers) {
                frames->set_workers(std::move(shared_workers));
            }
            if (new_r != 0u && rot_world_gen == driver.scene_generation()) {
                // F1: never block the window thread waiting on a background island patch or running
                // synchronous update_rotated_scene_islands / fill_visible_sync; apply any completed
                // patch non-blockingly and kick pending island updates asynchronously instead.
                poll_rot_patch();
                if (rot_scenes[new_r] && !rot_pending_islands[new_r].empty()) {
                    kick_rot_patch(new_r);
                }
            }
            cached_ghost_patch.reset();
            patch_scene.reset();
        } else {
            rebuild_chunk_renderer(/*sync_visible=*/false, std::move(shared_workers));
        }
        he_hud.mark_dirty();
    };

    auto step_zoom = [&](int delta) {
        zoom_anchor_x = 0.0;
        zoom_anchor_y = 0.0;
        const std::vector<double> stops = build_zoom_stops();
        const double max_w = zoom_max_tile_w();
        if (delta > 0) {
            for (const double s : stops) {
                if (s > zoom_target * 1.02) {
                    zoom_target = std::min(s, max_w);
                    return;
                }
            }
            zoom_target = max_w;
        } else if (delta < 0) {
            for (std::size_t i = stops.size(); i-- > 0;) {
                if (stops[i] < zoom_target * 0.98) {
                    zoom_target = std::max(stops[i], kZoomMinTileW);
                    return;
                }
            }
            zoom_target = kZoomMinTileW;
        }
    };

    auto dismiss_founding_prompt_toasts = [&]() {
        auto& ts = ui_state.toasts;
        ts.erase(std::remove_if(ts.begin(), ts.end(),
                                [](const anno::ui::ToastNotice& t) {
                                    return t.text.find("found Kontor") != std::string::npos ||
                                           t.text.find("Kontor zu gr") != std::string::npos;
                                }),
                 ts.end());
    };

    auto commit_rename_if_active = [&]() {
        if (!he_hud.sel_state.rename_active) {
            return;
        }
        const std::string clean =
            anno::sim::sanitize_custom_name(he_hud.sel_state.rename_draft);
        if (!clean.empty()) {
            if (he_hud.sel_state.rename_is_ship) {
                anno::sim::RenameShipPayload rp;
                rp.ship = he_hud.sel_state.rename_ship;
                rp.name = clean;
                driver.submit_command(anno::sim::make_rename_ship_cmd(rp));
            } else {
                anno::sim::RenameCityPayload rp;
                rp.city = he_hud.sel_state.rename_city;
                rp.name = clean;
                driver.submit_command(anno::sim::make_rename_city_cmd(rp));
            }
            audio.play_ui_click();
        }
        he_hud.sel_state.cancel_rename();
        he_hud.mark_dirty();
    };

    /// Marked for demolition by touch; the confirm button carries it out.
    std::optional<std::pair<anno::sim::TileXY, anno::sim::TileXY>> touch_demolish;
    auto disarm_tools = [&]() {
        armed_build_type.reset();
        demolish_armed = false;
        touch_demolish.reset();
        if (founding_armed_ship) {
            founding_armed_ship.reset();
            dismiss_founding_prompt_toasts();
        }
        build_dragging = false;
        field_dragging = false;
        field_drag_cache.clear();
        build_preview_cache.clear();
        cart_reach_cache.clear();
        house_dragging = false;
        frame_house_drag.reset();
        demolish_dragging = false;
        he_hud.placement_open = false;
        prev_ghost_state = anno::app::GhostState::Hidden;
        he_hud.mark_dirty();
    };

    auto sync_scene_renderer = [&](bool center_cam) {
        const auto sc = driver.scene();
        if (!sc) {
            frames.reset();
            loaded_scene_gen = 0;
            return;
        }
        if (driver.scene_generation() != loaded_scene_gen || !frames) {
            minimap_hover = {};
            minimap_dragging = minimap_drag_dirty = false;
            minimap_drag_window.reset();
            clear_rot_cache();
            if (center_cam) {
                cam_rot = 0;
                zoom_group = 0;
                zoom_scale = 1.0;
                zoom_now = kZoomNativeTileW;
                zoom_target = kZoomNativeTileW;
                zoom_anchor_x = 0.0;
                zoom_anchor_y = 0.0;
                zoom_shift_x = 0.0;
                zoom_shift_y = 0.0;
                const auto t = driver.initial_camera_tile();
                center_camera_on_tile(t.x, t.y);
            }
#ifdef ANNO_VIEWER_GPU
            if (gpu) {
                // Keep the compiled pipelines, atlases and planes across worlds (the first frame has
                // compiled them while the menu was shown); only the previous world's chunks go.
                if (!gpu->frame || gpu->wave_simulation != ui_state.graphics.wave_simulation) {
                    gpu->recreate_frame(ui_state.graphics);
                } else if (gpu_frame_has_world) {
                    gpu->frame->reset_chunks();
                }
                if (gpu->frame) {
                    gpu->frame->ensure_ready();
                    load_mark("GPU programs");
                    if (std::string river = gpu->river_measured();
                        !river.empty() && river != gpu->river_saved) {
                        gpu->river_saved = std::move(river);
                        (void)anno::app::save_profile_value(driver.saves_dir(), "river_quality",
                                                            gpu->river_saved);
                    }
                    gpu_frame_has_world = true;
                    gpu->frame->switch_rotation_slot(cam_rot & 3u);
                    gpu->frame->warm_zoom_targets(static_cast<std::uint32_t>(win_w),
                                                  static_cast<std::uint32_t>(win_h));
                    if (center_cam) {
                        gpu->frame->request_initial_burst(40.0);
                    }
                }
            }
#endif
            // Build the active starting viewport synchronously when loading a new world so Frame 1
            // never renders animals floating over empty ocean placeholders.
            rebuild_chunk_renderer(/*sync_visible=*/center_cam);
            load_mark("visible map");
            loaded_scene_gen = driver.scene_generation();
            rot_world_gen = loaded_scene_gen;
            he_hud.reset_for_new_world();
            waypoint_queues.clear();
            waypoint_dispatch_ms.clear();
            audio.clear_speech_queue();
            figures.clear_ambient_cache();
            world_fig_discovered =
                (driver.world() != nullptr) &&
                figures.discover_world(*driver.world(), 0u, /*full_scan=*/true);
            // Warm the active zoom group's sea pattern immediately and pre-build the others on
            // tracked joinable threads so smooth zoom reaches full Zoom 2 without dangling threads.
            if (center_cam && zoom_group < zoom_levels.size()) {
                (void)sc->sea(zoom_group);
            }
            for (std::size_t g = 0; g < zoom_levels.size(); ++g) {
                if (center_cam && g == zoom_group) {
                    continue;
                }
                sea_prewarm_threads.emplace_back([s = sc, g] { (void)s->sea(g); });
            }
            // Pre-build rotated view scenes (90/180/270 deg) off the main thread sharing sc's
            // SpriteCache & FrameTable so the first camera rotation has zero full-world rotate spike.
            {
                auto pw = std::make_shared<RotPrewarm>();
                pw->world_gen = rot_world_gen;
                rot_prewarm = pw;
                const auto [pww, pwh] = world_dims();
                const bool direct_gpu = gpu_direct_active();
                pw->worker = std::thread([pw_raw = pw.get(), base_snap = sc, pww, pwh, direct_gpu] {
                    auto warm_water = [&] {
                        // First contact with an island otherwise stalls the window thread (direct)
                        // or chunk workers on one call_once (shore distances and river levels).
                        // Ordinary scenery updates share the water slot. Limit speculative storage
                        // to about 48 MiB (14 bytes per tile plus the 8x8 sea classification).
                        std::size_t remaining = 3u * 1024u * 1024u;
                        for (std::size_t i = 0; i < base_snap->islands.size(); ++i) {
                            if (pw_raw->cancel.load(std::memory_order_acquire)) {
                                return;
                            }
                            const auto& island = base_snap->islands[i];
                            const auto tiles = std::size_t{island.width} * island.height;
                            if (tiles <= remaining && tiles <= 512u * 512u) {
                                (void)base_snap->island_water_info(i);
                                remaining -= tiles;
                            }
                        }
                    };
                    if (direct_gpu) {
                        // Direct mode has 0 chunk worker threads; warm orientation-0 island water
                        // and kick async river hydraulic solves before building rotated scenes.
                        warm_water();
                        base_snap->prefetch_river_flow();
                    }
                    for (std::uint8_t r = 1u; r < 4u; ++r) {
                        if (pw_raw->cancel.load(std::memory_order_acquire)) {
                            return;
                        }
                        auto built = anno::app::rotate_scene_for_view(base_snap, pww, pwh, r);
                        if (pw_raw->cancel.load(std::memory_order_acquire)) {
                            return;
                        }
                        const std::lock_guard lock(pw_raw->mutex);
                        pw_raw->ready[r] = std::move(built);
                    }
                    if (!direct_gpu) {
                        warm_water();
                    }
                });
            }
        }
    };

    // Apply CLI quick-launch options if provided
    const auto t0 = Clock::now();
    auto now_ms_fn = [&]() -> std::uint64_t {
        return static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count());
    };
    auto request_rotate = [&](int delta) {
        const bool log_rot = std::getenv("ANNO_ROT_LOG") != nullptr;
        const int prev = rot_pending;
        const std::uint64_t prev_id = rot_req_id;
        const int d = (((rot_pending + delta) % 4) + 4) % 4;
        rot_pending = d;
        rot_switch_due = false;
        rot_req_warned = false;
        if (prev != 0 && log_rot) {
            std::fprintf(stderr, "[rot-diag] id=%llu status=%s\n",
                         static_cast<unsigned long long>(prev_id),
                         d == 0 ? "canceled" : "superseded");
        }
        if (d != 0) {
            rot_req_id = ++rot_req_seq;
            rot_pending_ms = now_ms_fn();
            if (log_rot) {
                const auto dst_r = static_cast<std::uint8_t>(static_cast<unsigned>(cam_rot + d) & 3u);
                std::fprintf(stderr, "[rot-diag] id=%llu status=requested dst=%u group=%zu\n",
                             static_cast<unsigned long long>(rot_req_id),
                             static_cast<unsigned>(dst_r), zoom_group);
            }
        }
    };

    driver.set_wait_hook([&] {
        SDL_PumpEvents();
        return now_ms_fn();
    });
    // The world asked for in the menu, and the frames until the message about it is on the screen.
    std::optional<anno::ui::UiAction> world_action;
    int world_action_frames = 0;
    bool loading_shown = true; // Android's loading picture, from the start of the app

    // --fast-forward: runs the world on without a picture and saves it. The hash tells whether two
    // builds took the same course; the times are the simulation's cost alone.
    auto fast_forward = [&] {
        if (opt.fast_forward_min == 0) {
            return;
        }
        const auto ff0 = Clock::now();
        (void)driver.fast_forward(std::uint64_t{opt.fast_forward_min} * 60'000u);
        const double secs = std::chrono::duration<double>(Clock::now() - ff0).count();
        const auto saved = driver.save_game_file("PerfFF" + std::to_string(opt.fast_forward_min));
        std::fprintf(stderr,
                     "open1503: fast-forwarded %u min in %.2f s (%.3f ms a step), state %016llx "
                     "-> %s\n",
                     opt.fast_forward_min, secs, secs * 1000.0 / (opt.fast_forward_min * 3000.0),
                     static_cast<unsigned long long>(driver.world()->state_hash()),
                     saved ? saved.value().string().c_str() : saved.error().c_str());
    };

    if (opt.start_endless) {
        anno::sim::EndlessGenParams ep;
        ep.seed = opt.seed;
        ep.player_count = opt.players;
        ep.human_count = 1;
        ep.map_size = opt.map_size;
        ep.island_size = opt.island_size;
        ep.sandbox_mode = opt.sandbox;
        ep.ai_mode = opt.ai_mode;
        ep.ai_subsidy = opt.ai_subsidy;
        ep.seat_is_ai.assign(ep.player_count, 1u);
        ep.seat_is_ai[0] = 0u;
        ep.seat_names.push_back(ui_state.mp_player_name);
        if (auto r = driver.start_endless(ep, true); r.ok()) {
            boot_mark("world created");
            ui_state.screen = anno::ui::AppScreen::InGame;
            audio.set_music_mood(anno::audio::MusicMood::Normal);
            fast_forward();
            sync_scene_renderer(true);
            boot_mark("renderer");
        } else {
            ui_state.push_toast("Start failed: " + r.error(), now_ms_fn(), true);
        }
    } else if (opt.load_save) {
        if (auto r = driver.load_save_file(*opt.load_save, true); r.ok()) {
            boot_mark("save loaded");
            fast_forward();
            ui_state.screen = anno::ui::AppScreen::InGame;
            ui_state.overlay = anno::ui::InGameOverlay::None;
            audio.set_music_mood(anno::audio::MusicMood::Normal);
            sync_scene_renderer(true);
            boot_mark("renderer");
        } else {
            std::fprintf(stderr, "open1503: --load failed: %s\n", r.error().c_str());
            ui_state.push_toast("Load failed: " + r.error(), now_ms_fn(), true);
        }
    } else if (opt.host_mp) {
        if (opt.players < 2u || opt.players > anno::net::kMaxLobbySeats) {
            std::fprintf(stderr, "open1503: --host requires --players between 2 and %u (got %u)\n",
                         anno::net::kMaxLobbySeats, opt.players);
            return 2;
        }
        anno::net::LobbyConfig cfg;
        cfg.host_name = ui_state.mp_player_name;
        cfg.max_players = static_cast<std::uint8_t>(opt.players);
        cfg.map_seed = opt.seed;
        cfg.map_size = static_cast<std::uint8_t>(opt.map_size);
        cfg.island_size = static_cast<std::uint8_t>(opt.island_size);
        cfg.ai_mode = opt.ai_mode;
        cfg.ai_subsidy = opt.ai_subsidy;
        if (auto r = driver.host_multiplayer(opt.port, ui_state.mp_player_name, cfg,
                                             /*advertise_lan=*/!opt.perf_bench_out);
            r.ok()) {
            ui_state.screen = anno::ui::AppScreen::MultiplayerLobby;
        } else {
            ui_state.push_toast("Host failed: " + r.error(), now_ms_fn(), true);
        }
    } else if (!opt.join_addr.empty()) {
        if (auto r = driver.join_multiplayer(opt.join_addr, opt.port, ui_state.mp_player_name);
            r.ok()) {
            ui_state.screen = anno::ui::AppScreen::MultiplayerHome;
        } else {
            ui_state.push_toast("Join failed: " + r.error(), now_ms_fn(), true);
        }
    }

    // Main loop state
    struct ModalNetKeepaliveCtx {
        anno::app::GameSessionDriver* driver = nullptr;
        std::function<std::uint64_t()>* now_ms = nullptr;
        bool in_event_poll = false;
    };
    std::function<std::uint64_t()> now_ms_cb = now_ms_fn;
    ModalNetKeepaliveCtx modal_keepalive{&driver, &now_ms_cb, false};
    auto modal_keepalive_watch = [](void* userdata, SDL_Event* event) -> bool {
        auto* ctx = static_cast<ModalNetKeepaliveCtx*>(userdata);
        if (ctx != nullptr && ctx->in_event_poll && event != nullptr &&
            (event->type == SDL_EVENT_WINDOW_EXPOSED || event->type == SDL_EVENT_WINDOW_MOVED ||
             event->type == SDL_EVENT_WINDOW_RESIZED) &&
            ctx->driver != nullptr && ctx->driver->is_multiplayer()) {
            ctx->driver->pump_net_keepalive((*ctx->now_ms)());
        }
        return true;
    };
    SDL_AddEventWatch(modal_keepalive_watch, &modal_keepalive);

    anno::assets::Rgba ui_overlay;
    // ui_overlay equals the HE HUD of revision ovl_cpu_rev outside rows [ovl_cpu_y0, ovl_cpu_y1),
    // and the GPU's overlay texture that of ovl_gpu_rev outside its rows (rev 0: unknown), so
    // per-frame build outlines restore and upload a few rows instead of 14.7 MB each frame.
    std::uint64_t ovl_cpu_rev = 0, ovl_gpu_rev = 0;
    std::uint64_t ovl_cpu_scale = 0;
    bool ovl_gpu_was_small = false;
#ifdef ANNO_VIEWER_GPU
    bool ovl_gpu_was_scaled = false;
#endif
    std::uint32_t ovl_cpu_y0 = 0, ovl_cpu_y1 = 0, ovl_gpu_y0 = 0, ovl_gpu_y1 = 0;
    std::uint64_t ovl_gpu_hash = 0;
    std::uint64_t menu_overlay_rev = 0;
    std::uint64_t menu_last_draw_ms = 0;
    anno::ui::AppScreen menu_last_screen = anno::ui::AppScreen::InGame;
    int menu_last_w = 0, menu_last_h = 0, menu_last_mx = -9999, menu_last_my = -9999;
    // Dedicated transparent Layer-2 floating UI buffer (MP HUD pill, toasts, chat, modals)
    // composited on GPU above the GPU-stretched native HE HUD so ui_scale != 1.0 never falls back
    // to CPU bilinear scaling (`he_hud.full()`) during MP games or open modals.
    anno::assets::Rgba ui_float_overlay;
    std::uint32_t flt_y0 = 0, flt_y1 = 0, flt_gpu_y0 = 0, flt_gpu_y1 = 0;
    std::uint64_t flt_gpu_hash = 0, flt_gpu_rev = 0;
    std::vector<std::uint32_t> cpu_xrgb;
    bool running = true;
    int mouse_x = -1, mouse_y = -1;
    bool prev_ui_captures_mouse = false;
    anno::app::TouchInput touch;
    int audio_focus = static_cast<int>(anno::app::AudioFocus::Full); // as the mixer has it
#ifdef __ANDROID__
    if (const char* v = std::getenv("OPEN1503_VIBRATOR"); v != nullptr) {
        ui_state.can_vibrate = v[0] == '1';
    }
    // The gestures are shown once, over the first game.
    bool touch_help_due =
        !anno::app::load_profile_value(driver.saves_dir(), "touch_help_seen").has_value();
#endif
    std::string hud_tip;           // the explanation shown beside the sidebar
    // A finger leaves the pointer where it was: explanations end a while after it is lifted, and
    // what a button is called shows only by holding it. A mouse keeps them.
    constexpr std::uint64_t kTouchTipMs = 4000;
    std::uint64_t tip_until_ms = std::numeric_limits<std::uint64_t>::max();
    bool tip_names_buttons = true;
    bool touch_used = false;       // a finger has been seen: mouse play is left alone until then
    // A short tick the finger feels. GameActivity knows the kinds by these numbers.
    enum class Haptic : int { LongPress = 1, Confirm = 2, Reject = 3 };
    const auto haptic = [&]([[maybe_unused]] Haptic kind) {
#ifdef __ANDROID__
        if (ui_state.can_vibrate && ui_state.graphics.vibration && touch_used) {
            SDL_SendAndroidMessage(0x8005, static_cast<int>(kind));
        }
#endif
    };
    touch.on_long_press = [&](bool) { haptic(Haptic::LongPress); };
    bool touch_demolish_go = false;
    // Cancel, rotate and accept beside the preview, as last drawn, and the finger on one of them.
    std::vector<anno::app::TouchToolButton> touch_tools;
    std::optional<anno::ui::Rect> touch_grab; ///< where a finger takes the preview along
    /// The preview's place on the ground, which it keeps while the map moves under it.
    struct TouchSpot {
        anno::app::PickedPoint pick;
        std::pair<float, float> at; ///< the pointer there (TouchInput::hovered)
        std::array<double, 5> camera;
    };
    std::optional<TouchSpot> touch_spot;
    int touch_tools_gap = 0;
    struct HeldTool {
        SDL_FingerID finger;
        anno::app::TouchTool tool;
        std::uint64_t since;
        bool explained = false;
    };
    std::optional<HeldTool> touch_tool_held;
    bool touch_box_select = false; // the next one-finger drag on the map selects units
    std::optional<std::uint32_t> touch_tool; // the tool whose preview `touch` holds
#ifdef __ANDROID__
    bool fire_asked = false; // the fire animation is being loaded, or was
    std::future<std::optional<anno::app::FigureLayer::FireLoop>> fire_loop;
    int render_percent_sent = 100;
    int refresh_sent = 0;
    [[maybe_unused]] bool gpu_passes_timed = false; // the last frame: read them after presenting
#endif
    auto is_modal_overlay = [](anno::ui::InGameOverlay ov) {
        return ov != anno::ui::InGameOverlay::None &&
               ov != anno::ui::InGameOverlay::KontorPanel &&
               ov != anno::ui::InGameOverlay::TradeRoutePanel;
    };
    bool left_down = false;
    double fps_smooth = 60.0;
    double fps_low = 60.0;
    int fps_frames = 0;
    double fps_span_s = 0.0;
    double fps_longest_s = 0.0;
    std::uint64_t own_commands_seen = 0;
#ifdef __ANDROID__
    std::int64_t paced_at = 0; // the refresh the last picture began at (g_vsync_ns)
#endif
    std::uint64_t active_ms = 0; // the last input or movement of the view
    std::array<double, 5> active_view{};
    auto prev_frame_tp = Clock::now();
    std::uint64_t last_commit_bldg_gen = 0;
    anno::render::RiverClock river_clock;
    anno::render::RiverClock world_anim_clock;
    anno::render::RiverClock fluid_clock;

    // Android may end an app in the background without another word, and SDL stops the event loop
    // as soon as this event is queued: the game is saved from inside the event watch. It runs on
    // this thread, from the event poll, where no simulation step is under way.
    // Returns the reason when it failed.
    const auto autosave = [&](const char* slot) -> std::optional<std::string> {
        const auto t0 = Clock::now();
        const auto sr = driver.save_game_file(slot);
        if (!sr.ok()) {
            std::fprintf(stderr, "open1503: autosave failed: %s\n", sr.error().c_str());
            return sr.error();
        }
        refresh_saves();
        std::fprintf(stderr, "open1503: autosaved in %.0f ms\n",
                     std::chrono::duration<double, std::milli>(Clock::now() - t0).count());
        return std::nullopt;
    };
    constexpr const char* kLeaveSlot = "Autosave_App"; // its own: switching apps is frequent
    std::function<void()> save_on_leave = [&] {
        if (ui_state.screen == anno::ui::AppScreen::InGame && driver.world() != nullptr &&
            !driver.is_multiplayer() && !driver.has_sim_fault()) {
            (void)autosave(kLeaveSlot);
        }
#if defined(__ANDROID__) && defined(ANNO_VIEWER_GPU)
        // Android ends the largest apps in the background first.
        if (gpu && gpu->frame && gpu->frame->fresh() == false) {
            const auto t0 = Clock::now();
            const std::uint64_t before = anno::render::gpu::vulkan_memory_bytes();
            gpu->frame->trim_memory();
            anno::render::gpu::release_vulkan_spare();
            std::fprintf(stderr, "open1503: background: GPU memory %llu -> %llu MiB in %.0f ms\n",
                         static_cast<unsigned long long>(before >> 20U),
                         static_cast<unsigned long long>(
                             anno::render::gpu::vulkan_memory_bytes() >> 20U),
                         std::chrono::duration<double, std::milli>(Clock::now() - t0).count());
        }
#endif
    };
    // While playing, a save every five minutes. The two before it are kept as well.
    constexpr double kAutosaveEveryMs = 5.0 * 60.0 * 1000.0;
    double autosave_play_ms = 0.0;
    const auto rotate_autosaves = [&] {
        const auto slot = [&](const char* name) { return driver.saves_dir() / name; };
        std::error_code ec; // a slot that does not exist yet is no error
        fs::rename(slot("Autosave 2.o153save"), slot("Autosave 3.o153save"), ec);
        fs::rename(slot("Autosave.o153save"), slot("Autosave 2.o153save"), ec);
    };
    const SDL_EventFilter leave_watch = [](void* user, SDL_Event* e) {
#ifdef __ANDROID__
        if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND) {
            g_surface_stale = true;
            g_in_background = true; // before saving, which takes a moment
        } else if (e->type == SDL_EVENT_DID_ENTER_FOREGROUND) {
            g_in_background = false;
            g_saves_stale = true;
        }
#endif
        if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND) {
            (*static_cast<std::function<void()>*>(user))();
        }
        return true;
    };
    SDL_AddEventWatch(leave_watch, &save_on_leave);

    // Optional live SDL3 + WebGPU interactive mouse/keyboard smoke runner (--interactive-smoke)
    struct LiveSmokeState {
        bool active = false;
        bool mp_ui_mode = false;
        fs::path out_dir;
        int phase = 0;
        int wait_frames = 0;
        int total_frames = 0;
        int scroll_step = 0;
        int exit_code = 0;
        double saved_cam_cx = 0.0, saved_cam_cy = 0.0;
        double saved_tx = 0.0, saved_ty = 0.0;
        double saved_zoom = 0.0;
        std::uint64_t saved_ms = 0;
        std::uint8_t saved_build_rot = 0;
        std::size_t saved_bldg_count = 0;
        anno::sim::TileXY kontor_tile{0, 0};
        anno::sim::TileXY beach_tile{0, 0};
        anno::sim::TileXY ship_coast_tile{0, 0};
        anno::sim::TileXY road_start{0, 0};
        anno::sim::TileXY road_end{0, 0};
        anno::sim::TileXY forest_bldg_tile{0, 0};
        anno::sim::TileXY pier_tile{0, 0};
        anno::sim::TileXY forest_start{0, 0};
        anno::sim::TileXY forest_end{0, 0};
        anno::sim::TileXY house_tile{0, 0};
        anno::sim::TileXY forester_tile{0, 0};
        std::uint8_t saved_rot = 0;
        std::pair<int, int> box_from{0, 0};
        std::pair<double, double> saved_cam{0.0, 0.0};
        anno::sim::TileXY fortress_tile{0, 0};
        anno::sim::TileXY palace_tile{0, 0};
        anno::sim::TileXY battle_tile{0, 0};
        std::optional<anno::sim::BuildingId> fortress_id;
        std::optional<anno::sim::BuildingId> palace_id;
        std::optional<anno::sim::BuildingId> fire_h1;
        std::optional<anno::sim::BuildingId> fire_h2;
        anno::sim::TileXY fire_center{0, 0};
        bool saw_fire_notice = false;
        std::optional<anno::sim::FigureId> inspect_soldier;
        bool saw_shoot_anim = false;
        bool saw_die_anim = false;
        std::size_t combat_vfx_seen = 0;
        std::string pending_shot;
        std::vector<std::string> logs;
        std::vector<std::string> failures;
        void log(const std::string& s) {
            logs.push_back(s);
            std::fprintf(stderr, "[live-smoke] %s\n", s.c_str());
        }
        void check(bool cond, const std::string& label) {
            if (cond) {
                log("PASS: " + label);
            } else {
                failures.push_back(label);
                log("FAIL: " + label);
            }
        }
    } smoke;
    if (opt.interactive_smoke_dir) {
        smoke.active = true;
        smoke.out_dir = *opt.interactive_smoke_dir;
        std::error_code ec;
        fs::create_directories(smoke.out_dir, ec);
        smoke.log("Starting live interactive SDL3+WebGPU mouse/keyboard test -> " +
                  smoke.out_dir.string());
    } else if (opt.mp_ui_smoke_dir) {
        smoke.active = true;
        smoke.mp_ui_mode = true;
        smoke.out_dir = *opt.mp_ui_smoke_dir;
        std::error_code ec;
        fs::create_directories(smoke.out_dir, ec);
        smoke.log("Starting live 1.52x scaled MP UI click/hit-test smoke -> " +
                  smoke.out_dir.string());
    }

    FramePerf perf;
    if (const char* pv = std::getenv("OPEN1503_PERF"); pv != nullptr && *pv != '\0' && *pv != '0') {
        perf.log = true;
        // A played session also lists its slow frames (stage split): what the player felt.
        const char* sm = std::getenv("OPEN1503_SLOW_MS");
        perf.slow_ms = sm != nullptr ? std::atof(sm) : 33.0;
    }
    // --perf-bench: a fixed camera script over the loaded world, one result line per segment.
    struct PerfBench {
        enum class Kind {
            Settle, Static, Menu, Pan, Zoom, ZoomSlow, ZoomFast, ZoomReverse, Rotate, Build, Jump, Fire
        };
        struct Segment {
            const char* name;
            Kind kind;
            double seconds;
            double pan_px_s = 0.0; // screen px per second
            double zoom_tile = 0.0; // tile width to hold (0 = native)
            std::uint32_t build_type = 0; // Build: the armed type, the cursor circling the view
            bool turn = false; // Jump: one turn 0.6 s after each jump (a cold rotation there)
        };
        bool active = false;
        fs::path out;
        std::size_t seg = 0;
        double seg_t = 0.0;
        int rotations = 0; // camera turns done in the current Rotate segment
        bool centred = false;
        double base_cx = 0.0, base_cy = 0.0;
        std::vector<std::string> lines;
        std::vector<Segment> plan;
        // Jump: other cities' centres (minimap clicks), the time from each jump to a settled view.
        std::vector<std::pair<double, double>> targets;
        int jumps = 0;
        double jump_at = -1.0; // seg_t of the pending jump, < 0 when settled
        std::vector<double> settle_ms;
        // Jump and Rotate: the time to the first frame with every visible chunk drawn.
        bool shown_pending = false;
        std::chrono::steady_clock::time_point shown_from;
        std::vector<double> shown_ms;
        // The same to the first frame without open sea in the view (stand-ins count).
        bool covered_pending = false;
        std::vector<double> covered_ms;
        // OPEN1503_JUMP_TRACE=<dir>: every frame for 2.6 s after a jump or turn logs the
        // readiness counters ([trace]); the first events also save timed screenshots there.
        std::string trace_dir;
        const char* trace_seg = "";
        const char* trace_last_seg = "";
        double hover_ms = 0.0;
        /// One jump or turn: the first visible chunk in, the view complete (no chunk missing),
        /// chunks built/uploaded and the longest frame until then, and uploads and the longest
        /// frame in the rest of its 2 s.
        struct Event {
            bool open = false;
            std::size_t missing0 = 0, built = 0, uploads = 0, after_uploads = 0;
            double first_ms = -1.0, shown_ms = -1.0, max_frame_ms = 0.0, after_max_frame_ms = 0.0;
        } ev;
        std::vector<std::string> ev_lines;
        std::size_t cpu_fallbacks = 0;
        void flush_event() {
            if (!ev.open) {
                return;
            }
            char buf[200];
            std::snprintf(buf, sizeof buf,
                          "#%d missing=%zu first=%.0f shown=%.0f built=%zu up=%zu maxframe=%.1f "
                          "after_up=%zu after_maxframe=%.1f",
                          trace_n, ev.missing0, ev.first_ms, ev.shown_ms, ev.built, ev.uploads,
                          ev.max_frame_ms, ev.after_uploads, ev.after_max_frame_ms);
            ev_lines.emplace_back(buf);
            ev.open = false;
        }
        std::chrono::steady_clock::time_point trace_from;
        int trace_n = 0, trace_shot = 0;
        struct GpuFrameNumbers {
            double total_ms = 0, chunks_ms = 0, upload_ms = 0, under_ms = 0, sea_ms = 0,
                   visible_ms = 0, chunk_sync_ms = 0, sync_drop_ms = 0, sync_real_ms = 0,
                   sync_placeholder_ms = 0, sync_cb_res_ms = 0, sync_cb_upload_ms = 0,
                   sync_cb_encode_ms = 0, upload_create_ms = 0, upload_write_ms = 0, decode_ms = 0,
                   atlas_ms = 0, sprites_ms = 0, fluid_ms = 0, encode_ms = 0, finish_ms = 0,
                   chunk_atlas_committed_mb = 0, unit_atlas_committed_mb = 0;
            std::size_t built = 0, missing = 0, uploaded = 0, gpu_built = 0, atlas_grows = 0,
                        sprites_new = 0, placeholders = 0, dropped = 0, unit_atlas_uploads = 0,
                        unit_atlas_grows = 0, unit_atlas_evictions = 0, unit_atlas_failed = 0,
                        cb_budget_overruns = 0;
            std::uint64_t unit_atlas_bytes = 0, cb_max_single_upload_bytes = 0;
            std::uint32_t unit_atlas_layers = 0;
            std::size_t chunk_atlas_grows_total = 0, unit_atlas_grows_total = 0,
                        unit_atlas_evictions_total = 0, unit_atlas_failed_total = 0;
            std::uint64_t chunk_atlas_copied_bytes_total = 0, unit_atlas_copied_bytes_total = 0;
            std::uint32_t chunk_atlas_peak_layers = 0, unit_atlas_peak_layers = 0;
            std::size_t active_chunks = 0, parked_chunks = 0, idle_planes = 0, history_drops = 0,
                        open_sea_chunks = 0, missing_gpu = 0, stand_ins = 0, fading = 0;
            std::size_t group = 0;
        } gpu_last;
        struct SegTotals {
            std::size_t frames = 0;
            std::uint64_t sync_decodes = 0, missing_bodies = 0, proxy_hits = 0, fallback_hits = 0;
            std::uint64_t max_fallback_age_ms = 0, dup_decodes = 0;
            std::size_t first_sync_frame = 0, first_missing_frame = 0;
            std::size_t unit_atlas_grows = 0, unit_atlas_evictions = 0, unit_atlas_failed = 0;
            std::size_t chunk_atlas_grows = 0, cb_budget_overruns = 0;
            std::uint64_t cb_max_single_upload_bytes = 0;
            std::uint32_t unit_atlas_peak_layers = 0, chunk_atlas_peak_layers = 0;
            std::size_t peak_active = 0, peak_parked = 0, peak_idle = 0, history_drops = 0,
                        uncovered_frames = 0, uncovered_run = 0, longest_uncovered = 0;
            double max_unit_committed_mb = 0.0, max_chunk_committed_mb = 0.0;
            double max_sync_ms = 0.0, max_chunk_encode_ms = 0.0, max_sprite_atlas_ms = 0.0;
            double slowest_ms = 0.0;
            std::array<std::size_t, 3> pending_frames{}, fading_frames{}, stand_in_frames{};
            std::size_t peak_missing = 0, peak_fading = 0;
            std::string slowest_line;
            void accumulate(const anno::app::FigureLayer::FrameStats& fs,
                            const GpuFrameNumbers& g) {
                ++frames;
                peak_active = std::max(peak_active, g.active_chunks);
                peak_parked = std::max(peak_parked, g.parked_chunks);
                peak_idle = std::max(peak_idle, g.idle_planes);
                max_sync_ms = std::max(max_sync_ms, g.chunk_sync_ms);
                max_chunk_encode_ms = std::max(max_chunk_encode_ms, g.sync_cb_encode_ms);
                max_sprite_atlas_ms = std::max(max_sprite_atlas_ms, g.atlas_ms);
                history_drops += g.history_drops;
                uncovered_frames += g.open_sea_chunks > 0 ? 1u : 0u;
                uncovered_run = g.open_sea_chunks > 0 ? uncovered_run + 1 : 0;
                longest_uncovered = std::max(longest_uncovered, uncovered_run);
                if (g.group < pending_frames.size()) {
                    pending_frames[g.group] += g.missing_gpu != 0 ? 1u : 0u;
                    fading_frames[g.group] += g.fading != 0 ? 1u : 0u;
                    stand_in_frames[g.group] += g.stand_ins != 0 ? 1u : 0u;
                    peak_missing = std::max(peak_missing, g.missing_gpu);
                    peak_fading = std::max(peak_fading, g.fading);
                }
                if (fs.sync_decodes > 0 && first_sync_frame == 0) {
                    first_sync_frame = frames;
                }
                if (fs.missing_bodies > 0 && first_missing_frame == 0) {
                    first_missing_frame = frames;
                }
                sync_decodes += fs.sync_decodes;
                missing_bodies += fs.missing_bodies;
                proxy_hits += fs.proxy_hits;
                fallback_hits += fs.fallback_hits;
                max_fallback_age_ms = std::max(max_fallback_age_ms, fs.fallback_max_age_ms);
                dup_decodes = std::max(dup_decodes, fs.bg_duplicate_decodes);
                unit_atlas_grows += g.unit_atlas_grows;
                unit_atlas_evictions += g.unit_atlas_evictions;
                unit_atlas_failed += g.unit_atlas_failed;
                chunk_atlas_grows += g.atlas_grows;
                cb_budget_overruns += g.cb_budget_overruns;
                cb_max_single_upload_bytes =
                    std::max(cb_max_single_upload_bytes, g.cb_max_single_upload_bytes);
                unit_atlas_peak_layers =
                    std::max(unit_atlas_peak_layers, g.unit_atlas_peak_layers);
                chunk_atlas_peak_layers =
                    std::max(chunk_atlas_peak_layers, g.chunk_atlas_peak_layers);
                max_unit_committed_mb =
                    std::max(max_unit_committed_mb, g.unit_atlas_committed_mb);
                max_chunk_committed_mb =
                    std::max(max_chunk_committed_mb, g.chunk_atlas_committed_mb);
            }
            std::string format(const char* prefix, const GpuFrameNumbers& g) const {
                char buf[768];
                std::snprintf(
                    buf, sizeof(buf),
                    "%s: frames=%zu sync_dec=%llu(first=%zu) miss_body=%llu(first=%zu) "
                    "proxy=%llu fb=%llu max_fb_age=%llums dup_dec=%llu | "
                    "uatlas(gr=%zu ev=%zu fail=%zu peak_lay=%u comm=%.1fMB copy=%.1fMB) "
                    "catlas(gr=%zu peak_lay=%u comm=%.1fMB copy=%.1fMB) "
                    "cb(overruns=%zu max_up=%.1fKB) "
                    "chunks(peak_active=%zu peak_parked=%zu peak_idle_planes=%zu history_drops=%zu "
                    "uncovered_frames=%zu longest_run=%zu) "
                    "peak_ms(chunk_sync=%.2f chunk_encode=%.2f sprite_atlas=%.2f) "
                    "detail(pending=%zu/%zu/%zu stand_in=%zu/%zu/%zu fading=%zu/%zu/%zu "
                    "peak_missing=%zu peak_fading=%zu)",
                    prefix, frames, static_cast<unsigned long long>(sync_decodes), first_sync_frame,
                    static_cast<unsigned long long>(missing_bodies), first_missing_frame,
                    static_cast<unsigned long long>(proxy_hits),
                    static_cast<unsigned long long>(fallback_hits),
                    static_cast<unsigned long long>(max_fallback_age_ms),
                    static_cast<unsigned long long>(dup_decodes), unit_atlas_grows,
                    unit_atlas_evictions, unit_atlas_failed, unit_atlas_peak_layers,
                    max_unit_committed_mb,
                    static_cast<double>(g.unit_atlas_copied_bytes_total) / (1024.0 * 1024.0),
                    chunk_atlas_grows, chunk_atlas_peak_layers, max_chunk_committed_mb,
                    static_cast<double>(g.chunk_atlas_copied_bytes_total) / (1024.0 * 1024.0),
                    cb_budget_overruns,
                    static_cast<double>(cb_max_single_upload_bytes) / 1024.0,
                    peak_active, peak_parked, peak_idle, history_drops, uncovered_frames,
                    longest_uncovered, max_sync_ms, max_chunk_encode_ms, max_sprite_atlas_ms,
                    pending_frames[0], pending_frames[1], pending_frames[2],
                    stand_in_frames[0], stand_in_frames[1], stand_in_frames[2],
                    fading_frames[0], fading_frames[1], fading_frames[2], peak_missing, peak_fading);
                return buf;
            }
        } seg_totals, session_totals;
        anno::app::FigureLayer::FrameStats fig_last{};
        std::vector<std::string> hitches;
    } bench;
    if (opt.perf_bench_out) {
        bench.active = true;
        if (const char* hv = std::getenv("OPEN1503_BENCH_HOVER_MS")) {
            bench.hover_ms = std::atof(hv);
        }
        if (const char* td = std::getenv("OPEN1503_JUMP_TRACE"); td != nullptr && td[0] != 0) {
            bench.trace_dir = td;
            std::error_code tec;
            fs::create_directories(bench.trace_dir, tec);
        }
        perf.bench = true;
        bench.out = *opt.perf_bench_out;
        if (const char* sm = std::getenv("OPEN1503_SLOW_MS"); sm != nullptr) {
            perf.slow_ms = std::atof(sm);
        }
        using K = PerfBench::Kind;
        bench.plan = {
            {"settle", K::Settle, 8.0},
            {"static", K::Static, 5.0},
            // Placement preview: a pioneer house and a dirt road armed, the cursor sweeping the city.
            {"build_house", K::Build, 5.0, 0.0, 0.0, 501u},
            {"build_road", K::Build, 5.0, 0.0, 0.0, 2520u},
            // Eight 90-degree turns, one per second: the first visit of each angle builds its
            // chunks, the second finds them cached. Ends at the starting rotation.
            {"rotate", K::Rotate, 8.0},
            // Minimap clicks to the other cities, every 2 s; each city twice (cold, then cached).
            {"jump", K::Jump, 16.0},
            // The same cities, each jump followed by a turn while the new view is still cold.
            {"jump_turn", K::Jump, 16.0, 0.0, 0.0, 0u, true},
            // Between two zoom groups: the view is resampled from the finer group's chunks.
            {"jump_mid", K::Jump, 16.0, 0.0, kZoomNativeTileW * 0.6},
            // Furthest zoom-out: the most chunks per view.
            {"jump_far", K::Jump, 16.0, 0.0, kZoomMinTileW},
            {"pan_slow", K::Pan, 6.0, 400.0},
            {"pan_fast", K::Pan, 6.0, 2400.0},
            {"zoom_cycle", K::Zoom, 10.0},
            {"settle_out", K::Settle, 3.0, 0.0, kZoomNativeTileW * 0.5},
            {"pan_zoomed_out", K::Pan, 6.0, 1600.0, kZoomNativeTileW * 0.5},
            {"rotate_zoomed_out", K::Rotate, 8.0, 0.0, kZoomNativeTileW * 0.5},
            {"settle_far", K::Settle, 3.0, 0.0, kZoomMinTileW},
            {"pan_far", K::Pan, 6.0, 1600.0, kZoomMinTileW},
            {"settle_in", K::Settle, 3.0, 0.0, zoom_max_tile_w()},
            {"pan_zoomed_in", K::Pan, 6.0, 800.0, zoom_max_tile_w()},
        };
        // OPEN1503_BENCH_SEGS=jump_far,jump: run only these segments, in this order (cold-first runs).
        if (const char* only = std::getenv("OPEN1503_BENCH_SEGS"); only != nullptr && *only != '\0') {
            // Opt-in wheel paths. Keep the existing default benchmark comparable.
            bench.plan.push_back({"zoom_slow", K::ZoomSlow, 10.0});
            bench.plan.push_back({"zoom_fast", K::ZoomFast, 6.4});
            bench.plan.push_back({"zoom_reverse", K::ZoomReverse, 6.4});
            bench.plan.push_back({"menu", K::Menu, 5.0});
            // Three houses on fire next to a fire brigade; filmed with OPEN1503_JUMP_TRACE=<dir>.
            bench.plan.push_back({"fire", K::Fire, 24.0});
            std::vector<PerfBench::Segment> picked;
            for (std::string_view rest{only}; !rest.empty();) {
                const auto cut = rest.find(',');
                const auto name = rest.substr(0, cut);
                for (const auto& seg : bench.plan) {
                    if (std::string_view{seg.name} == name) {
                        picked.push_back(seg);
                    }
                }
                rest = cut == std::string_view::npos ? std::string_view{} : rest.substr(cut + 1);
            }
            bench.plan = std::move(picked);
        }
    }
    // The largest city's centre (most buildings), for the bench camera.
    auto busiest_city_tile = [&]() -> std::optional<std::pair<double, double>> {
        const auto* w = driver.world();
        if (w == nullptr) {
            return std::nullopt;
        }
        std::size_t best = 0;
        std::pair<double, double> at{0.0, 0.0};
        std::vector<std::tuple<std::size_t, const void*, double, double>> cities;
        for (const auto& isl : w->islands()) {
            if (!isl) {
                continue;
            }
            for (const auto& c : isl->cities) {
                if (!c) {
                    continue;
                }
                std::size_t n = 0;
                double sx = 0.0, sy = 0.0;
                for (const auto& list : c->index.lists) {
                    for (const auto& b : list.slots) {
                        if (b) {
                            ++n;
                            sx += b->x;
                            sy += b->y;
                        }
                    }
                }
                if (n > 0) {
                    cities.emplace_back(n, &*isl, sx / static_cast<double>(n),
                                        sy / static_cast<double>(n));
                }
                if (n > best) {
                    best = n;
                    at = {sx / static_cast<double>(n), sy / static_cast<double>(n)};
                }
            }
        }
        if (best == 0) {
            return std::nullopt;
        }
        std::fprintf(stderr, "[perf-bench] busiest city: %zu buildings at (%.0f, %.0f), %dx%d px\n",
                     best, at.first, at.second, win_w, win_h);
        // Jump targets: the largest city of each other island, largest first, at most 4.
        std::sort(cities.begin(), cities.end(),
                  [](const auto& a, const auto& b) { return std::get<0>(a) > std::get<0>(b); });
        std::vector<const void*> seen{std::get<1>(cities.front())};
        for (const auto& [n, isl, x, y] : cities) {
            if (bench.targets.size() < 4 && std::find(seen.begin(), seen.end(), isl) == seen.end()) {
                seen.push_back(isl);
                bench.targets.emplace_back(x, y);
                std::fprintf(stderr, "[perf-bench] jump target: %zu buildings at (%.0f, %.0f)\n", n,
                             x, y);
            }
        }
        return at;
    };

    std::uint64_t last_plank_click_ms = 0;
    bool last_plank_is_ship = false;
    std::uint64_t last_plank_id = 0;
    struct HudViewCache {
        bool valid = false;
        std::uint64_t built_ms = 0;
        const anno::sim::World* world = nullptr;
        std::uint64_t own_commands = 0;
        std::uint64_t scene_gen = 0;
        std::optional<anno::sim::FigureId> selected_ship;
        std::optional<anno::sim::BuildingId> selected_building;
        std::optional<anno::sim::FigureId> selected_unit;
        std::optional<anno::sim::TypeId> armed_build;
        bool demolish_armed = false;
        std::uint8_t cam_rot = 0;
        std::size_t selected_city_idx = 0;
        bool stats_open = false;
        int stats_city_filter = -1;
        std::uint32_t stats_horizon = 0;
        bool paused = false;
        std::uint32_t speed = 0;
        bool gpu_active = false;
        bool enhanced_water = false;
        anno::ui::GameHudView view;
    } hud_cache;

    // 2 s interactive telemetry context printed alongside [perf] when OPEN1503_PERF=1.
    struct PlayPerfCtx {
        int sim_advances = 0;
        double sim_adv_max_ms = 0.0;
        std::array<double, 6> sim_slowest_phases{};
        std::size_t gpu_frames = 0;
        double gpu_total_sum = 0.0, gpu_total_max = 0.0, gpu_chunks_max = 0.0,
               gpu_upload_max = 0.0, gpu_sprites_max = 0.0, gpu_encode_max = 0.0,
               gpu_finish_max = 0.0;
        std::size_t gpu_built_sum = 0, gpu_uploaded_sum = 0, gpu_missing_max = 0,
                    gpu_placeholders_max = 0;
        std::size_t fig_frames = 0, fig_hits_sum = 0, fig_sync_sum = 0, fig_miss_sum = 0;
        const void* last_world = nullptr;
        std::uint64_t last_tick = 0;
        void reset(const anno::sim::World* pw) {
            sim_advances = 0;
            sim_adv_max_ms = 0.0;
            sim_slowest_phases.fill(0.0);
            gpu_frames = 0;
            gpu_total_sum = gpu_total_max = gpu_chunks_max = gpu_upload_max = gpu_sprites_max =
                gpu_encode_max = gpu_finish_max = 0.0;
            gpu_built_sum = gpu_uploaded_sum = gpu_missing_max = gpu_placeholders_max = 0;
            fig_frames = fig_hits_sum = fig_sync_sum = fig_miss_sum = 0;
            last_world = pw;
            last_tick = pw != nullptr ? pw->clock().tick() : 0u;
        }
    } perf_ctx;

    while (running) {
#ifdef __ANDROID__
        perf.set_log(ui_state.graphics.log_gpu_times, std::chrono::seconds(20));
#endif
        if (perf.begin_frame()) {
            const auto* pw = driver.world();
            const char* scr =
                ui_state.screen == anno::ui::AppScreen::InGame
                    ? "ingame"
                    : (ui_state.screen == anno::ui::AppScreen::SingleplayerSetup ? "setup" : "menu");
            std::string ctx = std::string("screen=") + scr + " res=" + std::to_string(win_w) +
                              "x" + std::to_string(win_h);
            char cbuf[512];
            if (pw != nullptr) {
                const std::uint64_t cur_tick = pw->clock().tick();
                const double sim_x =
                    (perf_ctx.last_world == pw && cur_tick >= perf_ctx.last_tick &&
                     perf.last_report_ms > 0.0)
                        ? static_cast<double>(cur_tick - perf_ctx.last_tick) * 2.0 /
                              perf.last_report_ms
                        : 0.0;
                std::size_t isl_n = 0;
                for (const auto& isl : pw->islands()) {
                    if (isl.has_value()) {
                        ++isl_n;
                    }
                }
                const auto& ph = perf_ctx.sim_slowest_phases;
                std::snprintf(
                    cbuf, sizeof(cbuf),
                    " spd=%s sim_x=%.2f gsec=%llu isl=%zu figs=%zu/%zu zoom=g%zu(%.2fx)"
                    " adv=%d max_adv=%.2fms(scr=%.1f isl=%.1f ev=%.1f fig=%.1f pl=%.1f tl=%.1f)",
                    driver.is_paused() ? "paused"
                                       : (std::to_string(driver.speed_percent()) + "%").c_str(),
                    sim_x, static_cast<unsigned long long>(pw->clock().game_seconds()), isl_n,
                    pw->figures().non_wildlife_slots.size(), pw->figures().wildlife_slots.size(),
                    zoom_group, zoom_scale, perf_ctx.sim_advances, perf_ctx.sim_adv_max_ms, ph[0],
                    ph[1], ph[2], ph[3], ph[4], ph[5]);
                ctx += cbuf;
            }
            if (perf_ctx.gpu_frames > 0) {
                const auto& g = bench.gpu_last;
                std::snprintf(
                    cbuf, sizeof(cbuf),
                    " gpu(avg=%.2f max=%.2f chk=%.1f up=%.1f spr=%.1f enc=%.1f fin=%.1f"
                    " built=%zu up_n=%zu miss=%zu ph=%zu vram=%.1f/%.1fMB act=%zu prk=%zu)",
                    perf_ctx.gpu_total_sum / static_cast<double>(perf_ctx.gpu_frames),
                    perf_ctx.gpu_total_max, perf_ctx.gpu_chunks_max, perf_ctx.gpu_upload_max,
                    perf_ctx.gpu_sprites_max, perf_ctx.gpu_encode_max, perf_ctx.gpu_finish_max,
                    perf_ctx.gpu_built_sum, perf_ctx.gpu_uploaded_sum, perf_ctx.gpu_missing_max,
                    perf_ctx.gpu_placeholders_max, g.chunk_atlas_committed_mb,
                    g.unit_atlas_committed_mb, g.active_chunks, g.parked_chunks);
                ctx += cbuf;
            }
            if (perf_ctx.fig_frames > 0) {
                std::snprintf(cbuf, sizeof(cbuf), " figcache(hits=%zu sync=%zu miss=%zu q=%zu)",
                              perf_ctx.fig_hits_sum, perf_ctx.fig_sync_sum, perf_ctx.fig_miss_sum,
                              bench.fig_last.queue_depth);
                ctx += cbuf;
            }
            std::fprintf(stderr, "[perf-ctx] %s\n", ctx.c_str());
            std::fflush(stderr);
            perf_ctx.reset(pw);
        }
        driver.join_steps(); // begun while the last frame was drawn
        perf.mark(FramePerf::Sim);
        if (bench.active && bench.seg < bench.plan.size()) {
            const auto format_frame_diag = [&]() {
                std::array<std::size_t, FramePerf::kOuterCount> order{};
                for (std::size_t i = 0; i < order.size(); ++i) {
                    order[i] = i;
                }
                std::sort(order.begin(), order.end(),
                          [&](std::size_t a, std::size_t b) { return perf.prev[a] > perf.prev[b]; });
                char hbuf[1024];
                const auto& g = bench.gpu_last;
                const auto& fs = bench.fig_last;
                std::snprintf(
                    hbuf, sizeof(hbuf),
                    "%s t=%.2f frame=%.1fms | %s=%.1f %s=%.1f %s=%.1f | "
                    "fig(flt=%.1f live=%.1f st=%.1f pre=%.1f h=%zu fb=%zu px=%zu mb=%zu "
                    "age=%llums m=%zu pend=%zu sync=%zu pub=%zu q=%zu dup=%llu) | "
                    "gpu: total=%.1f chunks=%zu/%.1fms missing=%zu upload=%.1f(under=%.1f "
                    "sea=%.1f vis=%.1f sync=%.1f[drop=%.1f real=%.1f(res=%.1f up=%.1f enc=%.1f) "
                    "ph=%.1f crt=%.1f wr=%.1f], up=%zu gpub=%zu agrow=%zu) decode=%.1f atlas=%.1f "
                    "new_sprites=%zu uatlas(up=%zu kb=%llu lay=%u gr=%zu ev=%zu fail=%zu) "
                    "sprites=%.1f fluid=%.1f encode=%.1f finish=%.1f placeholders=%zu dropped=%zu",
                    bench.plan[bench.seg].name, bench.seg_t, perf.last_frame_ms,
                    FramePerf::kNames[order[0]], perf.prev[order[0]], FramePerf::kNames[order[1]],
                    perf.prev[order[1]], FramePerf::kNames[order[2]], perf.prev[order[2]],
                    perf.prev[FramePerf::FigFilter], perf.prev[FramePerf::FigLive],
                    perf.prev[FramePerf::FigStatus], perf.prev[FramePerf::FigPrewarm], fs.hits,
                    fs.fallback_hits, fs.proxy_hits, fs.missing_bodies,
                    static_cast<unsigned long long>(fs.fallback_max_age_ms), fs.misses, fs.pending,
                    fs.sync_decodes, fs.bg_published, fs.queue_depth,
                    static_cast<unsigned long long>(fs.bg_duplicate_decodes), g.total_ms, g.built,
                    g.chunks_ms, g.missing, g.upload_ms, g.under_ms, g.sea_ms, g.visible_ms,
                    g.chunk_sync_ms, g.sync_drop_ms, g.sync_real_ms, g.sync_cb_res_ms,
                    g.sync_cb_upload_ms, g.sync_cb_encode_ms, g.sync_placeholder_ms,
                    g.upload_create_ms, g.upload_write_ms, g.uploaded, g.gpu_built, g.atlas_grows,
                    g.decode_ms, g.atlas_ms, g.sprites_new, g.unit_atlas_uploads,
                    static_cast<unsigned long long>(g.unit_atlas_bytes / 1024u),
                    g.unit_atlas_layers, g.unit_atlas_grows, g.unit_atlas_evictions,
                    g.unit_atlas_failed, g.sprites_ms, g.fluid_ms, g.encode_ms, g.finish_ms,
                    g.placeholders, g.dropped);
                return std::string(hbuf);
            };
            if (bench.centred) {
                bench.seg_totals.accumulate(bench.fig_last, bench.gpu_last);
                if (bench.plan[bench.seg].kind != PerfBench::Kind::Settle) {
                    bench.session_totals.accumulate(bench.fig_last, bench.gpu_last);
                }
                if (perf.last_frame_ms > bench.seg_totals.slowest_ms) {
                    bench.seg_totals.slowest_ms = perf.last_frame_ms;
                    bench.seg_totals.slowest_line = format_frame_diag();
                }
            }
            if (perf.last_frame_ms > 20.0) {
                bench.hitches.emplace_back(format_frame_diag());
            }
        }
        if (rot_pending != 0) {
            poll_rot_patch();
            const std::uint64_t wait_ms = now_ms_fn() - rot_pending_ms;
            const auto dst_r =
                static_cast<std::uint8_t>(static_cast<unsigned>(cam_rot + rot_pending) & 3u);
            const char* block_reason = "unready";
            bool verified_ready = false;
            if (win_w > 0 && win_h > 0 && rot_world_gen == driver.scene_generation()) {
                const auto [sx, sy] = rotated_camera_center_for(dst_r);
                const auto fv_dst = compute_frame_view(sx, sy, static_cast<std::uint32_t>(win_w),
                                                       static_cast<std::uint32_t>(win_h),
                                                       zoom_scale);
                const auto sc_dst = dst_r == 0u ? driver.scene() : rot_scenes[dst_r];
                if (!sc_dst) {
                    block_reason = "scene_prewarm";
                } else if (!rot_view_patch_clean(dst_r, *sc_dst, zoom_group, fv_dst.view)) {
                    if (!rot_patch) {
                        kick_rot_patch(dst_r, &fv_dst.view, zoom_group);
                    }
                    block_reason = rot_patch_busy_for(dst_r) ? "patch_in_flight" : "patch_pending";
                } else if (gpu_direct_active() && zoom_group < anno::render::kGroups) {
                    verified_ready = true;
                } else if (!rot_frames[dst_r]) {
                    block_reason = "no_frame_renderer";
                } else {
                    bool cpu_fresh = true;
                    for (const auto& [cx, cy] : anno::render::visible_chunks(fv_dst.view)) {
                        const anno::render::ChunkKey k{zoom_group, cx, cy};
                        if (rot_frames[dst_r]->chunk(k) == nullptr ||
                            rot_frames[dst_r]->is_dirty(k)) {
                            cpu_fresh = false;
                            break;
                        }
                    }
                    if (!cpu_fresh) {
                        block_reason = "cpu_chunks_dirty_or_missing";
                    } else {
                        bool gpu_ready = true;
#ifdef ANNO_VIEWER_GPU
                        if (use_gpu && gpu && gpu->frame) {
                            gpu_ready = gpu->frame->rotation_slot_ready(
                                dst_r, *rot_frames[dst_r], zoom_group, fv_dst.view);
                        }
#endif
                        if (!gpu_ready) {
                            block_reason = "gpu_slot_unready";
                        } else {
                            verified_ready = true;
                        }
                    }
                }
            } else {
                block_reason = "world_gen_or_window";
            }
            if (rot_switch_due && verified_ready) {
                const int d = rot_pending;
                const std::uint64_t done_id = rot_req_id;
                rot_pending = 0;
                rot_switch_due = false;
                rot_req_warned = false;
                if (std::getenv("ANNO_ROT_LOG") != nullptr) {
                    std::fprintf(stderr,
                                 "[rot-diag] id=%llu status=presented dst=%u wait_ms=%llu\n",
                                 static_cast<unsigned long long>(done_id),
                                 static_cast<unsigned>(dst_r),
                                 static_cast<unsigned long long>(wait_ms));
                }
                perf.mark(FramePerf::Other);
                rotate_camera(d);
                perf.mark(FramePerf::Rotate);
            } else if (wait_ms >= kRotHardTimeoutMs) {
                // Review #4: NEVER force an incomplete/stale swap. Retain the last coherent view,
                // report the exact cause, and cancel the timed-out request cleanly.
                const int busy_r = rot_patch ? static_cast<int>(rot_patch->r) : -1;
                std::fprintf(stderr,
                             "[rot-diag] id=%llu status=timeout dst=%u after %llu ms "
                             "(reason=%s, patch_r=%d, pending_islands=%zu); retaining coherent view\n",
                             static_cast<unsigned long long>(rot_req_id),
                             static_cast<unsigned>(dst_r),
                             static_cast<unsigned long long>(wait_ms), block_reason, busy_r,
                             rot_pending_islands[dst_r].size());
                rot_pending = 0;
                rot_switch_due = false;
                rot_req_warned = false;
                if (bench.shown_pending) {
                    bench.shown_ms.push_back(-1.0);
                    bench.shown_pending = false;
                }
                bench.covered_pending = false;
            } else if (wait_ms >= kRotWaitMaxMs && !rot_req_warned &&
                       std::getenv("ANNO_ROT_LOG") != nullptr) {
                rot_req_warned = true;
                const int busy_r = rot_patch ? static_cast<int>(rot_patch->r) : -1;
                std::fprintf(stderr,
                             "[rot-diag] id=%llu status=waiting dst=%u wait_ms=%llu "
                             "(reason=%s, patch_r=%d, pending_islands=%zu)\n",
                             static_cast<unsigned long long>(rot_req_id),
                             static_cast<unsigned>(dst_r),
                             static_cast<unsigned long long>(wait_ms), block_reason, busy_r,
                             rot_pending_islands[dst_r].size());
            }
        }
        // --perf-bench --host: a multiplayer game takes other paths than a single one (turns, chat).
        if (bench.active && ui_state.screen == anno::ui::AppScreen::MultiplayerLobby &&
            driver.mp_session() != nullptr &&
            driver.mp_session()->phase() == anno::net::SessionPhase::Lobby) {
            (void)driver.mp_session()->start_game();
        }
        if (bench.active && ui_state.screen == anno::ui::AppScreen::InGame && frames) {
            const double dt = std::min(0.1, perf.last_frame_ms / 1000.0);
            if (!bench.centred) {
                if (const auto t = busiest_city_tile()) {
                    center_camera_on_tile(t->first, t->second);
                }
                bench.centred = true;
                // Play-test conditions (2026-12-06 video: 4x speed, interface scale 1.52).
                if (const char* sp = std::getenv("OPEN1503_BENCH_SPEED"); sp != nullptr) {
                    driver.set_speed(static_cast<std::uint32_t>(std::max(0, std::atoi(sp))));
                }
                if (const char* us = std::getenv("OPEN1503_BENCH_UI_SCALE"); us != nullptr) {
                    ui_state.graphics.ui_scale = static_cast<float>(std::atof(us));
                }
                bench.base_cx = cam_cx;
                bench.base_cy = cam_cy;
                perf.segment.clear();
            }
            const auto& s = bench.plan[bench.seg];
            bench.seg_t += dt;
            zoom_anchor_x = 0.0;
            zoom_anchor_y = 0.0;
            if (s.kind == PerfBench::Kind::Zoom) {
                // Out to the farthest and back in to native, one leg every 1.25 s.
                zoom_target = (static_cast<int>(bench.seg_t / 1.25) % 2 == 0) ? kZoomMinTileW
                                                                                 : kZoomNativeTileW;
            } else if (s.kind == PerfBench::Kind::ZoomSlow) {
                constexpr std::array<double, 10> stops = {60, 42, 30, 20, 14, 20, 30, 42, 60, 84};
                zoom_anchor_x = win_w * 0.29;
                zoom_anchor_y = win_h * -0.22;
                zoom_target = stops[static_cast<std::size_t>(bench.seg_t / 0.5) % stops.size()];
            } else if (s.kind == PerfBench::Kind::ZoomFast) {
                zoom_anchor_x = win_w * -0.32;
                zoom_anchor_y = win_h * 0.23;
                zoom_target = (static_cast<int>(bench.seg_t / 0.4) % 2 == 0) ? 14.0 : 126.0;
            } else if (s.kind == PerfBench::Kind::ZoomReverse) {
                // Reverse before easing settles. Move the pointer across the
                // viewport between cycles to expose a different edge each time.
                const int leg = static_cast<int>(bench.seg_t / 0.16);
                zoom_anchor_x = win_w * ((leg / 2) % 2 == 0 ? 0.41 : -0.41);
                zoom_anchor_y = win_h * ((leg / 4) % 2 == 0 ? -0.38 : 0.38);
                zoom_target = leg % 2 == 0 ? 14.0 : 126.0;
            } else {
                zoom_target = s.zoom_tile > 0.0 ? s.zoom_tile : kZoomNativeTileW;
            }
            if (s.kind == PerfBench::Kind::Menu) {
                ui_state.overlay = anno::ui::InGameOverlay::InGameMenu;
                ui_state.menu_tab = anno::ui::InGameMenuTab::Game;
            }
            if (s.kind == PerfBench::Kind::Build) {
                armed_build_type = anno::sim::TypeId{s.build_type};
                he_hud.construction_open = true;
                he_hud.placement_open = true;
                const float px_density = std::max(1.0f, SDL_GetWindowPixelDensity(window));
                const double r = std::min(win_w, win_h) * 0.2;
                SDL_Event e{};
                e.type = SDL_EVENT_MOUSE_MOTION;
                e.motion.x = static_cast<float>(win_w * 0.45 + r * std::cos(bench.seg_t * 1.3)) /
                             px_density;
                e.motion.y = static_cast<float>(win_h * 0.5 + r * std::sin(bench.seg_t * 1.3)) /
                             px_density;
                SDL_PushEvent(&e);
            }
            if (s.kind == PerfBench::Kind::Fire && bench.jumps == 0) {
                bench.jumps = 1;
                anno::sim::World* w = driver.world_mut();
                const anno::sim::Building* brigade = nullptr;
                std::vector<const anno::sim::Building*> houses;
                const auto each = [&](const auto& fn) {
                    for (const auto& isl : w->islands()) {
                        for (std::size_t c = 0; isl && c < isl->cities.size(); ++c) {
                            for (std::size_t l = 0;
                                 isl->cities[c] && l < isl->cities[c]->index.lists.size(); ++l) {
                                for (const auto& b : isl->cities[c]->index.lists[l].slots) {
                                    if (b) {
                                        fn(*b);
                                    }
                                }
                            }
                        }
                    }
                };
                each([&](const anno::sim::Building& b) {
                    if (b.type.v == 1350u && brigade == nullptr) {
                        brigade = &b;
                    }
                });
                each([&](const anno::sim::Building& b) {
                    if (std::holds_alternative<anno::sim::House>(b.payload)) {
                        houses.push_back(&b);
                    }
                });
                if (!houses.empty()) {
                    const int x0 = (brigade != nullptr ? brigade : houses[0])->x;
                    const int y0 = (brigade != nullptr ? brigade : houses[0])->y;
                    const auto d2 = [&](const anno::sim::Building* b) {
                        return (b->x - x0) * (b->x - x0) + (b->y - y0) * (b->y - y0);
                    };
                    std::stable_sort(houses.begin(), houses.end(),
                                     [&](const auto* a, const auto* b) { return d2(a) < d2(b); });
                    // Only these fires, whatever burns in the save.
                    const_cast<anno::sim::FireState&>(w->extension_rules().fires).fires.clear();
                    for (std::size_t i = 0; i < std::min<std::size_t>(houses.size(), 3u); ++i) {
                        (void)anno::sim::sandbox_ignite_building(*w, houses[i]->id);
                    }
                    center_camera_on_tile(houses[0]->x, houses[0]->y);
                    selected_building = houses[0]->id; // its panel shows the damage
                    std::fprintf(stderr, "[perf-bench] fire at (%d, %d), brigade at (%d, %d)\n",
                                 houses[0]->x, houses[0]->y, x0, y0);
                }
            }
            if (s.kind == PerfBench::Kind::Rotate) {
                while (bench.rotations < static_cast<int>(bench.seg_t + 0.5)) {
                    if (bench.shown_pending) {
                        bench.shown_ms.push_back(-1.0);
                    }
                    bench.shown_from = std::chrono::steady_clock::now();
                    bench.trace_seg = s.name;
                    request_rotate(+1);
                    ++bench.rotations;
                    bench.shown_pending = true;
                    bench.covered_pending = true;
                }
            }
            if (s.kind == PerfBench::Kind::Jump && !bench.targets.empty()) {
                bool idle = !frames->busy();
#ifdef ANNO_VIEWER_GPU
                idle = idle && !(use_gpu && gpu && gpu->frame && gpu->frame->work_pending());
#endif
                if (bench.jump_at >= 0.0 && idle) {
                    bench.settle_ms.push_back((bench.seg_t - bench.jump_at) * 1000.0);
                    bench.jump_at = -1.0;
                }
                const double since = bench.seg_t - (bench.jumps - 1) * 2.0;
                if (s.turn && bench.jumps > 0 && since >= 0.6 && bench.rotations < bench.jumps) {
                    if (bench.shown_pending) {
                        bench.shown_ms.push_back(-1.0); // the jump's view was not complete yet
                    }
                    bench.shown_from = std::chrono::steady_clock::now();
                    bench.trace_seg = s.name;
                    request_rotate(+1);
                    ++bench.rotations;
                    bench.shown_pending = true;
                    bench.covered_pending = true;
                }
                if (bench.hover_ms > 0.0 && bench.jumps > 0 &&
                    bench.seg_t >= bench.jumps * 2.0 - bench.hover_ms / 1000.0) {
                    bench_hint_tile = bench.targets[static_cast<std::size_t>(bench.jumps) %
                                                    bench.targets.size()];
                }
                // The exact end belongs to the next segment. A ninth jump
                // here would pollute the following zoom's coverage counters.
                if (bench.seg_t < s.seconds && bench.jumps < static_cast<int>(bench.seg_t / 2.0) + 1) {
                    bench_hint_tile.reset();
                    if (bench.jump_at >= 0.0) {
                        bench.settle_ms.push_back(-1.0); // not settled within 2 s
                    }
                    // Each target twice: a, b, c, d, a, b, c, d (the second visit is cached).
                    const auto& t = bench.targets[static_cast<std::size_t>(bench.jumps) %
                                                  bench.targets.size()];
                    center_camera_on_tile(t.first, t.second);
                    bench.jump_at = bench.seg_t;
                    bench.shown_pending = true;
                    bench.covered_pending = true;
                    bench.shown_from = std::chrono::steady_clock::now();
                    bench.trace_seg = s.name;
                    if (std::getenv("ANNO_CHUNK_LOG") != nullptr) {
                        std::fprintf(stderr, "[jump] t=%.1f start %s #%d\n",
                                     std::chrono::duration<double, std::milli>(
                                         bench.shown_from.time_since_epoch())
                                         .count(),
                                     s.name, bench.jumps);
                    }
                    ++bench.jumps;
                }
            }
            if (s.kind == PerfBench::Kind::Pan) {
                // A back-and-forth sweep along x with a slow drift in y: new chunks keep arriving.
                const double scale = std::max(0.05, zoom_scale);
                const double amp = s.pan_px_s * 2.0 / scale;
                const double ph = bench.seg_t * s.pan_px_s / scale / amp;
                const double tri = std::abs(std::fmod(ph, 2.0) - 1.0) * 2.0 - 1.0;
                const double kx = zoom_levels.tile_w(zoom_group) / zoom_levels.tile_w(0);
                cam_cx = bench.base_cx * kx + tri * amp;
                cam_cy = bench.base_cy * kx + std::sin(bench.seg_t * 0.7) * amp * 0.35;
            }
            if (bench.seg_t >= s.seconds) {
                if (s.kind != PerfBench::Kind::Settle) {
                    const std::string line =
                        std::string(s.name) + ": " + FramePerf::summary(perf.segment);
                    std::fprintf(stderr, "[perf-bench] %s\n", line.c_str());
                    bench.lines.push_back(line);
                    const std::string tot_line = bench.seg_totals.format(
                        (std::string(s.name) + "_totals").c_str(), bench.gpu_last);
                    std::fprintf(stderr, "[perf-bench] %s\n", tot_line.c_str());
                    bench.lines.push_back(tot_line);
                    if (!bench.seg_totals.slowest_line.empty()) {
                        bench.lines.push_back(std::string(s.name) +
                                              "_slowest: " + bench.seg_totals.slowest_line);
                    }
                }
                bench.seg_totals = PerfBench::SegTotals{};
                if (s.kind == PerfBench::Kind::Jump || s.kind == PerfBench::Kind::Rotate) {
                    std::string l = std::string(s.name) + "_shown_ms:";
                    for (const double v : bench.shown_ms) {
                        l += " " + std::to_string(static_cast<int>(v));
                    }
                    std::fprintf(stderr, "[perf-bench] %s\n", l.c_str());
                    bench.lines.push_back(l);
                }
                if (s.kind == PerfBench::Kind::Jump) {
                    std::string l = std::string(s.name) + "_covered_ms:";
                    for (const double v : bench.covered_ms) {
                        l += " " + std::to_string(static_cast<int>(v));
                    }
                    std::fprintf(stderr, "[perf-bench] %s\n", l.c_str());
                    bench.lines.push_back(l);
                }
                bench.flush_event();
                if (!bench.ev_lines.empty()) {
                    std::string l = std::string(s.name) + "_events:";
                    for (const auto& e : bench.ev_lines) {
                        l += " | " + e;
                    }
                    std::fprintf(stderr, "[perf-bench] %s\n", l.c_str());
                    bench.lines.push_back(l);
                    bench.ev_lines.clear();
                }
                if (bench.cpu_fallbacks > 0) {
                    // GpuList chunks built on the CPU on the window thread (atlas full).
                    bench.lines.push_back(std::string(s.name) +
                                          "_cpu_fallbacks: " + std::to_string(bench.cpu_fallbacks));
                    bench.cpu_fallbacks = 0;
                }
                bench.trace_seg = "";
                bench.shown_ms.clear();
                bench.shown_pending = false;
                bench.covered_ms.clear();
                bench.covered_pending = false;
                if (s.kind == PerfBench::Kind::Jump) {
                    std::string l = std::string(s.name) + "_settle_ms:";
                    for (const double v : bench.settle_ms) {
                        l += " " + std::to_string(static_cast<int>(v));
                    }
                    std::fprintf(stderr, "[perf-bench] %s\n", l.c_str());
                    bench.lines.push_back(l);
                    cam_cx = bench.base_cx; // back to the busiest city (same rotation and zoom)
                    cam_cy = bench.base_cy;
                }
                perf.segment.clear();
                bench.seg_t = 0.0;
                bench.rotations = 0;
                bench.jumps = 0;
                bench.jump_at = -1.0;
                bench.settle_ms.clear();
                if (s.kind == PerfBench::Kind::Build) {
                    armed_build_type.reset();
                    he_hud.construction_open = false;
                    he_hud.placement_open = false;
                    he_hud.mark_dirty();
                }
                if (s.kind == PerfBench::Kind::Menu) {
                    ui_state.overlay = anno::ui::InGameOverlay::None;
                }
                if (++bench.seg >= bench.plan.size()) {
                    const std::string sess =
                        bench.session_totals.format("session_totals", bench.gpu_last);
                    std::fprintf(stderr, "[perf-bench] %s\n", sess.c_str());
                    bench.lines.push_back(sess);
                    std::ofstream f(bench.out);
                    for (const auto& l : bench.lines) {
                        f << l << "\n";
                    }
                    if (!bench.hitches.empty()) {
                        f << "\n# frames over 20 ms\n";
                        for (const auto& l : bench.hitches) {
                            f << l << "\n";
                        }
                    }
                    running = false;
                }
            }
        }
        const auto frame_tp = Clock::now();
        const std::uint64_t now_ms = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(frame_tp - t0).count());
        const double raw_dt_s = std::chrono::duration<double>(frame_tp - prev_frame_tp).count();
        prev_frame_tp = frame_tp;
        const double dt_s = std::clamp(raw_dt_s, 1e-6, 0.1);
        const double dt_ms_d = dt_s * 1000.0;
        const std::uint64_t dt_ms = static_cast<std::uint64_t>(std::llround(dt_ms_d));
        const float water_speed =
            (ui_state.screen == anno::ui::AppScreen::InGame)
                ? (driver.is_paused() ? 0.0f
                                      : static_cast<float>(driver.speed_percent()) / 100.0f)
                : 1.0f;
        const auto world_anim_ms = world_anim_clock.advance(now_ms, water_speed);
        const auto river_ms =
            river_clock.advance(now_ms, ui_state.graphics.river_gain * water_speed);
        // Cap GPU shallow-water PDE rate at 2x (0x paused) so fixed dt stays CFL-safe with low cost.
        const auto fluid_ms = fluid_clock.advance(now_ms, std::min(water_speed, 2.0f));
        // Frames per second of real time, and the rate of the longest frame: an average alone looks
        // good while the picture stutters.
        ++fps_frames;
        fps_span_s += raw_dt_s;
        fps_longest_s = std::max(fps_longest_s, raw_dt_s);
        if (fps_span_s >= 0.5) {
            fps_smooth = fps_frames / fps_span_s;
            fps_low = 1.0 / fps_longest_s;
            fps_frames = 0;
            fps_span_s = fps_longest_s = 0.0;
        }
        (void)ghost_blink.advance(dt_ms);

        bool window_minimized = false;
        if (!opt.headless) {
            int raw_w = 0, raw_h = 0;
            SDL_GetWindowSizeInPixels(window, &raw_w, &raw_h);
            window_minimized =
                ((SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) != 0) ||
                raw_w == 0 || raw_h == 0;
            if (!window_minimized) {
                win_w = raw_w;
                win_h = raw_h;
            }
        }
        win_w = std::max(320, win_w);
        win_h = std::max(240, win_h);
#ifdef __ANDROID__
        if (g_saves_stale.exchange(false)) {
            refresh_saves();
        }
#endif
        if (!window_minimized && (static_cast<int>(ui_overlay.width) != win_w ||
                                  static_cast<int>(ui_overlay.height) != win_h)) {
            ui_overlay.width = static_cast<std::uint16_t>(win_w);
            ui_overlay.height = static_cast<std::uint16_t>(win_h);
            ui_overlay.pixels.assign(
                static_cast<std::size_t>(win_w) * static_cast<std::size_t>(win_h) * 4, 0);
            ovl_cpu_rev = 0;
            he_hud.mark_dirty();
#ifdef ANNO_VIEWER_GPU
            if (gpu && (gpu->width != static_cast<std::uint32_t>(win_w) ||
                        gpu->height != static_cast<std::uint32_t>(win_h))) {
                gpu->configure(static_cast<std::uint32_t>(win_w),
                               static_cast<std::uint32_t>(win_h));
            }
#endif
        }

        // 1. Poll SDL3 events
        anno::ui::UiInput uin;
        uin.mouse_x = mouse_x;
        uin.mouse_y = mouse_y;
        uin.mouse_down = left_down;
        {
            const bool* ks = SDL_GetKeyboardState(nullptr);
            uin.shift_down =
                ks != nullptr && (ks[SDL_SCANCODE_LSHIFT] || ks[SDL_SCANCODE_RSHIFT]);
        }

        bool right_click_release = false;
        bool right_click_chrome_release = false;
        int rc_x = 0, rc_y = 0;
        bool left_click_map = false;
        bool minimap_motion = false;
        bool left_double_click = false;
        int lc_x = 0, lc_y = 0;
        bool left_release_map = false;
        int lr_x = 0, lr_y = 0;

        const float dpi = opt.headless ? 1.0f : std::max(1.0f, SDL_GetWindowPixelDensity(window));
        auto to_px = [dpi](float v) { return static_cast<int>(std::lround(v * dpi)); };

        auto cycle_select_unit = [&](bool prefer_recent) {
            const auto all_figs = driver.figure_snapshots();
            std::vector<anno::app::LiveFigureSnapshot> own_units;
            for (const auto& f : all_figs) {
                if (!f.is_ship && f.owner == driver.local_player() &&
                    (f.kind == 717u || f.job == anno::sim::kJobScoutPatrol ||
                     f.job == anno::sim::kJobSoldierPatrol)) {
                    own_units.push_back(f);
                }
            }
            if (own_units.empty()) {
                ui_state.push_toast(
                    anno::ui::is_german() ? "Keine eigenen Landeinheiten vorhanden."
                                          : "No own land units deployed.",
                    now_ms);
                return;
            }
            const anno::app::LiveFigureSnapshot* pick = nullptr;
            if (prefer_recent && last_recruited_unit) {
                for (const auto& u : own_units) {
                    if (u.id == *last_recruited_unit) {
                        pick = &u;
                        last_recruited_unit.reset();
                        break;
                    }
                }
            }
            if (pick == nullptr) {
                pick = &own_units[unit_cycle_idx % own_units.size()];
                ++unit_cycle_idx;
            }
            selected_units = {pick->id};
            selected_ship.reset();
            selected_building.reset();
            he_hud.construction_open = false;
            he_hud.placement_open = false;
            he_hud.sel_state.unit_subtab = 0;
            center_camera_on_tile(static_cast<double>(pick->pos.x) / 256.0,
                                  static_cast<double>(pick->pos.y) / 256.0);
            audio.play_ui_click();
            he_hud.mark_dirty();
        };

        auto cycle_select_ship = [&]() {
            const auto all_figs = driver.figure_snapshots();
            std::vector<anno::app::LiveFigureSnapshot> own_ships;
            for (const auto& f : all_figs) {
                if (f.is_ship && f.owner == driver.local_player()) {
                    own_ships.push_back(f);
                }
            }
            if (own_ships.empty()) {
                ui_state.push_toast(std::string(anno::ui::tr("No own ships available.")), now_ms);
                return;
            }
            const auto& s = own_ships[ship_cycle_idx % own_ships.size()];
            ++ship_cycle_idx;
            selected_ship = s.id;
            selected_building.reset();
            he_hud.construction_open = false;
            he_hud.placement_open = false;
            he_hud.sel_state.ship_subtab = 0;
            center_camera_on_tile(static_cast<double>(s.pos.x) / 256.0,
                                  static_cast<double>(s.pos.y) / 256.0);
            audio.play_ship_sound();
            he_hud.mark_dirty();
        };

        const auto on_top_row = [&](float x, float y) {
            if (!he_hud.ok || he_hud.touch_dp <= 0.0f) {
                return false;
            }
            const auto u = he_hud.transform(win_w, win_h, ui_state.graphics.ui_scale)
                               .to_ui(to_px(x), to_px(y));
            return u && u->first >= he_hud.row.stats.x - 3 &&
                   u->first < he_hud.row.right() + 3 &&
                   u->second < he_hud.row.stats.bottom() + 6;
        };
        const auto touch_tool_under = [&](const SDL_Event& e) {
            const float x = e.tfinger.x * static_cast<float>(win_w);
            const float y = e.tfinger.y * static_cast<float>(win_h);
            auto tool = anno::app::touch_tool_at(touch_tools, touch_tools_gap, static_cast<int>(x),
                                                 static_cast<int>(y));
            if (const auto u = he_hud.transform(win_w, win_h, ui_state.graphics.ui_scale).to_ui(x, y);
                !tool && he_hud.ok && u) {
                tool = anno::app::touch_tool_at(he_hud.side, he_hud.side_gap(), u->first, u->second);
            }
            return tool;
        };
        const auto touch_on_map = [&](float x, float y) {
            return !on_top_row(x, y) && ui_state.screen == anno::ui::AppScreen::InGame &&
                   !is_modal_overlay(ui_state.overlay) && !prev_ui_captures_mouse &&
                   !(he_hud.ok && he_hud
                                      .hit_test(win_w, win_h, ui_state.graphics.ui_scale, to_px(x),
                                                to_px(y), driver.is_paused())
                                      .chrome);
        };
        // Buildings are positioned first and confirmed with a button; roads are drawn directly,
        // fields can be dragged out as a block, and houses with the selection button on.
        bool touch_single = founding_armed_ship.has_value(), touch_block = false;
        bool touch_field = false; // one tile large: a drag there begins the block
        if (armed_build_type && driver.registry() != nullptr) {
            if (const auto* bt = driver.registry()->find(*armed_build_type)) {
                touch_field = bt->prodtype == 226u;
                touch_block = touch_field || bt->cls == anno::sim::RuntimeClass::House;
                touch_single = !touch_block && (bt->flags_word & anno::sim::kRoadFlag) == 0u &&
                               !anno::sim::is_road_family(*bt);
            }
        }
        const bool touch_placing = (touch_single || touch_block) &&
                                   ui_state.screen == anno::ui::AppScreen::InGame &&
                                   !is_modal_overlay(ui_state.overlay) && !driver.is_paused();
        touch.drag_at = [&](float x, float y) {
            using Drag = anno::app::TouchInput::Drag;
            if (!touch_on_map(x, y) || touch_box_select || demolish_armed || touch_field) {
                return Drag::Left;
            }
            if (touch_placing && touch_grab && touch_grab->contains(to_px(x), to_px(y))) {
                return Drag::Hover;
            }
            return armed_build_type && !touch_single && !touch_block ? Drag::Left : Drag::Pan;
        };
        // Without a mouse, holding a finger on the interface shows what a mouse would by hovering.
        touch.explains_at = [&](float x, float y) { return !touch_on_map(x, y); };
        touch.tap_hovers = [&](float x, float y) { return touch_placing && touch_on_map(x, y); };
        g_render_share = static_cast<float>(ui_state.graphics.render_percent) / 100.0f;
        // Window units per dp; a picture with fewer pixels than the screen has fewer of them.
        float per_dp = std::max(1.0f, SDL_GetWindowDisplayScale(window)) / dpi
#ifdef __ANDROID__
                             * g_render_share
#endif
            ;
        if (const char* dense = std::getenv("OPEN1503_TOUCH_SMOKE"); dense != nullptr && smoke.active) {
            per_dp = std::max(1.0f, std::strtof(dense, nullptr)); // tests a phone's density on a PC
        }
        touch.slop = 10.0f * per_dp;
#ifdef __ANDROID__
        ui_state.max_zoom = per_dp; // menus at finger size
        // Of the screen, not of a picture with fewer pixels: the setting means the same in both.
        ui_state.max_ui_scale = anno::app::largest_ui_scale(
            static_cast<int>(std::lround(static_cast<float>(win_w) / g_render_share)),
            static_cast<int>(std::lround(static_cast<float>(win_h) / g_render_share)), kMaxUiScale);
#else
        ui_state.max_zoom = smoke.active ? per_dp : 1.0f;
#endif
#ifdef __ANDROID__
        const bool finger_row = true;
#else
        const bool finger_row = smoke.active && std::getenv("OPEN1503_TOUCH_SMOKE") != nullptr;
#endif
        const auto hud_t = he_hud.transform(win_w, win_h, ui_state.graphics.ui_scale);
        he_hud.touch_dp = finger_row && hud_t.k > 0.0 ? per_dp / static_cast<float>(hud_t.k) : 0.0f;
        // The letters are 8 pixels high: about 12 dp of them read well at arm's length.
        g_hint_scale =
            touch_used ? std::clamp(static_cast<int>(std::lround(1.5f * per_dp)), 1, 4) : 1;
        if (finger_row && he_hud.ok) {
            using anno::app::TouchTool;
            std::vector<TouchTool> tools;
            if (ui_state.screen == anno::ui::AppScreen::InGame && !is_modal_overlay(ui_state.overlay) &&
                !driver.is_paused() && !SDL_TextInputActive(window)) {
                tools = {TouchTool::Select, TouchTool::NextShip};
                if (selected_ship || !selected_units.empty()) {
                    tools.push_back(TouchTool::Board);
                }
                if (!selected_units.empty()) {
                    tools.push_back(TouchTool::Market);
                }
            }
            SDL_Rect safe{};
            float covered = 0.0f;
            if (SDL_GetWindowSafeArea(window, &safe) && hud_t.k > 0.0f) {
                covered = static_cast<float>(safe.x) * dpi * g_render_share / hud_t.k;
            }
            he_hud.set_side(std::move(tools), touch_box_select, static_cast<int>(std::lround(covered)));
        }
        // Holding a button at the left edge names it instead.
        if (touch_tool_held && !touch_tool_held->explained &&
            now_ms - touch_tool_held->since >= anno::app::TouchInput::kLongPressMs) {
            using anno::app::TouchTool;
            const bool de = anno::ui::is_german();
            const TouchTool tool = touch_tool_held->tool;
            const char* name =
                tool == TouchTool::Select
                    ? (de ? "Einheiten oder einen Block H\xC3\xA4user mit einem Rahmen ausw\xC3\xA4hlen"
                          : "Drag a box: units, or a block of houses")
                : tool == TouchTool::NextShip ? (de ? "N\xC3\xA4" "chstes Schiff" : "Next ship")
                : tool == TouchTool::Board ? (de ? "An Land oder an Bord gehen" : "Land or board")
                : tool == TouchTool::Market ? (de ? "Markthaus bauen" : "Build a market house")
                                            : nullptr;
            if (name != nullptr) {
                touch_tool_held->explained = true;
                haptic(Haptic::LongPress);
                ui_state.push_toast(name, now_ms);
            }
        }
        ui_state.touch_controls = finger_row;
        if (ui_state.screen == anno::ui::AppScreen::ScenarioBrowser && !scenario_check.started) {
            scenario_check.started = true;
            std::vector<std::filesystem::path> files;
            for (const auto& s : ui_state.scenarios) {
                files.push_back(s.path);
            }
            scenario_check.job =
                std::async(std::launch::async, [&stop = scenario_check.stop, game_dir,
                                                files = std::move(files)] {
                    return anno::app::scenario_start_errors(game_dir, files, stop);
                });
        }
        if (scenario_check.job.valid() &&
            scenario_check.job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            ui_state.scenario_errors = scenario_check.job.get();
        }
        if (const int focus = g_audio_focus; focus != audio_focus) {
            audio_focus = focus;
            std::fprintf(stderr, "open1503: audio focus %d\n", focus); // anno::app::AudioFocus
            audio.set_settings(anno::app::with_focus(
                anno::app::mixer_settings(ui_state.audio,
                                          opt.interactive_smoke_dir.has_value() || opt.headless),
                static_cast<anno::app::AudioFocus>(focus)));
        }
#ifdef __ANDROID__
        if (touch_help_due && ui_state.screen == anno::ui::AppScreen::InGame && !loading_shown &&
            ui_state.overlay == anno::ui::InGameOverlay::None && !driver.is_multiplayer()) {
            touch_help_due = false;
            ui_state.overlay = anno::ui::InGameOverlay::InGameMenu;
            ui_state.menu_tab = anno::ui::InGameMenuTab::Controls;
            ui_state.touch_help = true;
            (void)anno::app::save_profile_value(driver.saves_dir(), "touch_help_seen", "1");
        }
#endif
        touch.begin_frame(now_ms);
        // Translated touch events come first, then SDL's own; fingers only feed the translator.
        auto next_event = [&](SDL_Event& e) {
            for (;;) {
                if (auto t = touch.next()) {
                    e = *t;
                    return true;
                }
                if (!SDL_PollEvent(&e)) {
                    return false;
                }
                active_ms = now_ms;
                if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
                    touch.cancel();
                }
                if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_AC_BACK) {
                    e.key.key = SDLK_ESCAPE;
                }
                if (e.type == SDL_EVENT_FINGER_DOWN) { // a tap can begin and end in one frame
                    touch_used = true;
                    tip_until_ms = now_ms + kTouchTipMs;
                    tip_names_buttons = false;
                    if (const auto tool = touch_tool_under(e); tool && !touch.finger_down()) {
                        touch_tool_held = HeldTool{e.tfinger.fingerID, *tool, now_ms};
                        continue;
                    }
                }
                if (touch_tool_held &&
                    (e.type == SDL_EVENT_WINDOW_FOCUS_LOST || e.type == SDL_EVENT_FINGER_CANCELED)) {
                    touch_tool_held.reset();
                }
                // A button acts when the finger leaves it, as the key a keyboard has for it.
                if (touch_tool_held &&
                    (e.type == SDL_EVENT_FINGER_MOTION || e.type == SDL_EVENT_FINGER_UP) &&
                    e.tfinger.fingerID == touch_tool_held->finger) {
                    if (e.type == SDL_EVENT_FINGER_MOTION) {
                        continue;
                    }
                    const auto [finger, tool, since, explained] =
                        *std::exchange(touch_tool_held, std::nullopt);
                    if (explained || touch_tool_under(e) != tool) {
                        continue;
                    }
                    e = SDL_Event{};
                    e.type = SDL_EVENT_KEY_DOWN;
                    e.key.down = true;
                    using anno::app::TouchTool;
                    e.key.key = tool == TouchTool::Cancel     ? SDLK_ESCAPE
                                : tool == TouchTool::Rotate   ? SDLK_R
                                : tool == TouchTool::Accept   ? SDLK_PAUSE
                                : tool == TouchTool::Select   ? SDLK_SCROLLLOCK
                                : tool == TouchTool::NextShip ? SDLK_F4
                                : tool == TouchTool::Board    ? SDLK_G
                                                              : SDLK_M;
                }
                // Accept, which no keyboard shortcut covers.
                if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_PAUSE) {
                    if (touch_demolish) {
                        touch_demolish_go = true;
                    } else if (touch_placing) {
                        touch.confirm();
                    }
                    continue;
                }
                if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_SCROLLLOCK) {
                    touch_box_select = !touch_box_select;
                    continue;
                }
                if (!touch.handle(e, static_cast<float>(win_w) / dpi,
                                  static_cast<float>(win_h) / dpi, now_ms)) {
                    if (e.type == SDL_EVENT_MOUSE_MOTION) {
                        tip_until_ms = std::numeric_limits<std::uint64_t>::max();
                        tip_names_buttons = true;
                    }
                    return true;
                }
            }
        };

        // A new tool shows its preview in the middle of the map; after a tap on the interface or a
        // pinch the preview returns to where it was put.
        const std::optional<std::uint32_t> tool_now =
            !touch_placing        ? std::nullopt
            : founding_armed_ship ? std::optional<std::uint32_t>{0xffffffffu}
                                  : std::optional<std::uint32_t>{armed_build_type->v};
        if (tool_now != touch_tool) {
            touch_tool = tool_now;
            touch.forget_hover();
        }
        if (touch_used && touch_placing && touch.idle()) {
            const auto at = touch.hovered().value_or(std::pair{
                static_cast<float>(win_w) * 0.45f / dpi, static_cast<float>(win_h) * 0.5f / dpi});
            if (!touch.hovered() || mouse_x != to_px(at.first) || mouse_y != to_px(at.second)) {
                touch.hover(at.first, at.second);
            }
        }

        if (ui_state.screen != anno::ui::AppScreen::InGame || driver.world() == nullptr ||
            driver.is_multiplayer()) {
            autosave_play_ms = 0.0;
        } else if (!driver.is_paused() && !is_modal_overlay(ui_state.overlay) &&
                   !driver.has_sim_fault() && !opt.perf_bench_out && !opt.screenshot_suite_dir &&
                   (!opt.headless || smoke.active)) {
            autosave_play_ms += dt_ms_d;
            // Not in the middle of a drag: saving takes a moment.
            if (autosave_play_ms >= kAutosaveEveryMs && touch.idle() && !left_down &&
                !right_dragging) {
                autosave_play_ms = 0.0;
                rotate_autosaves();
                if (const auto why = autosave("Autosave")) {
                    ui_state.push_toast((anno::ui::is_german()
                                             ? "Automatisches Speichern fehlgeschlagen: "
                                             : "Autosave failed: ") +
                                            *why,
                                        now_ms, true);
                }
            }
        }

        SDL_Event ev;
        modal_keepalive.in_event_poll = true;
        while (next_event(ev)) {
            if (ev.type == SDL_EVENT_QUIT) {
                running = false;
            } else if (ev.type == SDL_EVENT_WINDOW_FOCUS_LOST ||
                       ev.type == SDL_EVENT_WINDOW_MOUSE_LEAVE) {
                he_ui_press = false;
                he_hud.sel_state.trade_draft.slider_dragging = false;
                minimap_dragging = false;
                minimap_drag_window.reset();
                minimap_motion = false;
                minimap_hover = {};
                right_dragging = false;
                right_down_chrome = false;
                if (ev.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
                    build_dragging = false;
                    field_dragging = false;
                    house_dragging = false;
                    demolish_dragging = false;
                    box_dragging = false;
                    left_down = false;
                }
            } else if (ev.type == SDL_EVENT_MOUSE_MOTION) {
                mouse_x = to_px(ev.motion.x);
                mouse_y = to_px(ev.motion.y);
#ifdef ANNO_VIEWER_GPU
                last_pointer_move_ms = now_ms;
#endif
                uin.mouse_x = mouse_x;
                uin.mouse_y = mouse_y;
                if (minimap_dragging && left_down && he_hud.ok &&
                    ui_state.screen == anno::ui::AppScreen::InGame &&
                    !is_modal_overlay(ui_state.overlay)) {
                    const auto hit = he_hud.hit_test(win_w, win_h, ui_state.graphics.ui_scale,
                                                     mouse_x, mouse_y, driver.is_paused());
                    if (hit.ref) {
                        // Use the window latched at LMB-down so dragging on a zoomed-in minimap
                        // does not feed back into itself and runaway-teleport the camera.
                        const std::size_t mslot = static_cast<std::size_t>(cam_rot & 3u);
                        const auto win = minimap_drag_window.value_or(
                            he_hud.raster_ui_w[mslot] > 0
                                ? he_hud.raster_window[mslot]
                                : he_hud.minimap_window_for(0.0, 0.0, cam_rot));
                        if (auto mt = he_hud.minimap_tile_at_window(hit.ref->first, hit.ref->second,
                                                                    win, cam_rot)) {
                            center_camera_on_tile(static_cast<double>(mt->first),
                                                  static_cast<double>(mt->second));
                            minimap_drag_dirty = true;
                        }
                    }
                } else if (right_dragging && !driver.is_paused() &&
                           ui_state.screen == anno::ui::AppScreen::InGame &&
                           !is_modal_overlay(ui_state.overlay)) {
                    // Grab-style RMB drag panning: moving cursor right pans view left 1:1.
                    const int dx = mouse_x - drag_last_x;
                    const int dy = mouse_y - drag_last_y;
                    drag_last_x = mouse_x;
                    drag_last_y = mouse_y;
                    drag_total_px += std::abs(dx) + std::abs(dy);
                    cam_cx -= dx / zoom_scale;
                    cam_cy -= dy / zoom_scale;
                } else if (!left_down && he_hud.ok && ui_state.screen == anno::ui::AppScreen::InGame &&
                           !is_modal_overlay(ui_state.overlay)) {
                    // Reuse the frame's final HUD hit test, even on high-poll-rate mice.
                    minimap_motion = true;
                }
            } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                minimap_motion = false;
                minimap_hover = {};
                mouse_x = to_px(ev.button.x);
                mouse_y = to_px(ev.button.y);
                uin.mouse_x = mouse_x;
                uin.mouse_y = mouse_y;
                if (ev.button.button == SDL_BUTTON_LEFT) {
                    left_down = true;
                    uin.mouse_down = true;
                    uin.mouse_clicked = true;
                    left_click_map = true;
                    left_double_click = ev.button.clicks == 2;
                    lc_x = mouse_x;
                    lc_y = mouse_y;
                } else if (ev.button.button == SDL_BUTTON_MIDDLE) {
                    bool allow_rot = true;
                    if (armed_build_type && driver.registry() != nullptr) {
                        if (const auto* bt = driver.registry()->find(*armed_build_type)) {
                            if ((bt->flags_word & anno::sim::kRoadFlag) != 0u ||
                                armed_build_type->v == 1101u || armed_build_type->v == 1102u ||
                                armed_build_type->v == 1103u ||
                                (bt->width <= 1u && bt->height <= 1u &&
                                 (armed_build_type->v == 104u || armed_build_type->v == 201u ||
                                  armed_build_type->v == 404u ||
                                  driver.registry()->crop_info(*armed_build_type).is_crop_family))) {
                                allow_rot = false;
                            }
                        }
                    }
                    if (!driver.is_paused() && allow_rot) {
                        build_rot = static_cast<std::uint8_t>((build_rot + 1) & 3u);
                        he_hud.mark_dirty();
                    }
                } else if (ev.button.button == SDL_BUTTON_RIGHT) {
                    uin.right_clicked = true;
                    if (build_dragging || field_dragging || house_dragging || demolish_dragging) {
                        build_dragging = false;
                        field_dragging = false;
                        house_dragging = false;
                        demolish_dragging = false;
                    }
                    bool over_he_chrome =
                        (he_hud.ok && ui_state.screen == anno::ui::AppScreen::InGame &&
                         he_hud.hit_test(win_w, win_h, ui_state.graphics.ui_scale, mouse_x, mouse_y,
                                         driver.is_paused())
                             .chrome);
                    if (!over_he_chrome && he_hud.ok &&
                        ui_state.screen == anno::ui::AppScreen::InGame) {
                        const auto ht_rmb =
                            he_hud.transform(win_w, win_h, ui_state.graphics.ui_scale);
                        if (const auto hu = ht_rmb.to_ui(mouse_x, mouse_y)) {
                            const bool on_sel_tabs =
                                (he_hud.construction_open || he_hud.is_info_view() ||
                                 selected_building.has_value() || selected_ship.has_value()) &&
                                hu->first >= ht_rmb.ui_w - 265 && hu->second >= 300 &&
                                hu->second < 674;
                            over_he_chrome =
                                (hu->first >= ht_rmb.ui_w - 247) || on_sel_tabs;
                        }
                    }
                    if (!prev_ui_captures_mouse && !is_modal_overlay(ui_state.overlay)) {
                        if (over_he_chrome) {
                            // U2: track chrome RMB separately so short right-click over the build
                            // sidebar cancels placement/closes menu without panning or map orders.
                            right_down_chrome = true;
                        } else {
                            right_dragging = true;
                            drag_last_x = mouse_x;
                            drag_last_y = mouse_y;
                            drag_total_px = 0;
                        }
                    }
                }
            } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                if (ev.button.button == SDL_BUTTON_LEFT) {
                    left_down = false;
                    uin.mouse_down = false;
                    he_hud.sel_state.trade_draft.slider_dragging = false;
                    minimap_dragging = false;
                    minimap_drag_window.reset();
                    if (he_ui_press) {
                        he_ui_press = false;
                    } else {
                        left_release_map = true;
                        lr_x = to_px(ev.button.x);
                        lr_y = to_px(ev.button.y);
                    }
                } else if (ev.button.button == SDL_BUTTON_RIGHT) {
                    if (right_down_chrome) {
                        right_click_chrome_release = true;
                        right_down_chrome = false;
                    } else if (right_dragging && drag_total_px < 6) {
                        right_click_release = true;
                        rc_x = to_px(ev.button.x);
                        rc_y = to_px(ev.button.y);
                    }
                    right_dragging = false;
                }
            } else if (ev.type == SDL_EVENT_MOUSE_WHEEL) {
                const float wy_f = ev.wheel.y;
                const int wy = static_cast<int>(std::lround(wy_f));
                uin.wheel_y += (wy != 0 ? wy : (wy_f > 0.0f ? 1 : (wy_f < 0.0f ? -1 : 0)));
                if (ui_state.screen == anno::ui::AppScreen::InGame && !driver.is_paused() &&
                    !is_modal_overlay(ui_state.overlay) && !prev_ui_captures_mouse &&
                    std::abs(wy_f) > 1e-4f) {
                    // Cursor-anchored zoom along deterministic crisp stops shared with step_zoom.
                    zoom_anchor_x = (mouse_x >= 0 ? static_cast<double>(mouse_x) : win_w * 0.5) -
                                    win_w * 0.5;
                    zoom_anchor_y = (mouse_y >= 0 ? static_cast<double>(mouse_y) : win_h * 0.5) -
                                    win_h * 0.5;
                    const double prev_t = zoom_target;
                    const double max_w = zoom_max_tile_w();
                    if (std::abs(wy_f) >= 0.5f) {
                        const std::vector<double> stops = build_zoom_stops();
                        const int steps = (wy != 0) ? wy : (wy_f > 0.0f ? 1 : -1);
                        int idx = 0;
                        if (steps > 0) {
                            idx = static_cast<int>(stops.size()) - 1;
                            for (int i = 0; i < static_cast<int>(stops.size()); ++i) {
                                if (stops[static_cast<std::size_t>(i)] > prev_t + 0.5) {
                                    idx = std::min(static_cast<int>(stops.size()) - 1,
                                                   i + steps - 1);
                                    break;
                                }
                            }
                        } else {
                            idx = 0;
                            for (int i = static_cast<int>(stops.size()) - 1; i >= 0; --i) {
                                if (stops[static_cast<std::size_t>(i)] < prev_t - 0.5) {
                                    idx = std::max(0, i + steps + 1);
                                    break;
                                }
                            }
                        }
                        zoom_target = std::clamp(stops[static_cast<std::size_t>(idx)],
                                                 kZoomMinTileW, max_w);
                    } else {
                        const double factor = std::pow(1.18, static_cast<double>(wy_f));
                        zoom_target = std::clamp(prev_t * factor, kZoomMinTileW, max_w);
                    }
                }
            } else if (ev.type == SDL_EVENT_TEXT_INPUT) {
                if (he_hud.sel_state.trade_draft.price_input_active) {
                    const char* s = ev.text.text;
                    for (std::size_t i = 0; s[i] != '\0'; ++i) {
                        if (s[i] >= '0' && s[i] <= '9' &&
                            he_hud.sel_state.trade_draft.price_text.size() < 3u) {
                            he_hud.sel_state.trade_draft.price_text.push_back(s[i]);
                            he_hud.mark_dirty();
                        }
                    }
                } else if (he_hud.sel_state.rename_active) {
                    const char* s = ev.text.text;
                    const std::size_t n = std::strlen(s);
                    std::size_t i = 0;
                    while (i < n) {
                        const auto b = static_cast<unsigned char>(s[i]);
                        std::size_t cp_len = 1;
                        if (b < 0x20u || b == 0x7Fu) {
                            ++i;
                            continue;
                        }
                        if ((b & 0xE0u) == 0xC0u) {
                            cp_len = 2;
                        } else if ((b & 0xF0u) == 0xE0u) {
                            cp_len = 3;
                        } else if ((b & 0xF8u) == 0xF0u) {
                            cp_len = 4;
                        }
                        if (i + cp_len > n) {
                            break;
                        }
                        if (he_hud.sel_state.rename_draft.size() + cp_len <=
                            anno::sim::kMaxCustomNameLen) {
                            he_hud.sel_state.rename_draft.append(s + i, cp_len);
                            he_hud.mark_dirty();
                        }
                        i += cp_len;
                    }
                } else {
                    uin.text_chars += ev.text.text;
                }
            } else if (ev.type == SDL_EVENT_KEY_DOWN) {
                const SDL_Keycode k = ev.key.key;
                if (he_hud.sel_state.trade_draft.price_input_active) {
                    auto& td = he_hud.sel_state.trade_draft;
                    if (k == SDLK_BACKSPACE) {
                        if (!td.price_text.empty()) {
                            td.price_text.pop_back();
                            he_hud.mark_dirty();
                        }
                    } else if (k == SDLK_DELETE) {
                        td.price_text.clear();
                        he_hud.mark_dirty();
                    } else if (k == SDLK_RETURN || k == SDLK_KP_ENTER) {
                        td.finalize_price_input();
                        he_hud.mark_dirty();
                    } else if (k == SDLK_ESCAPE && !ev.key.repeat) {
                        td.price_input_active = false;
                        td.price_text.clear();
                        he_hud.mark_dirty();
                    }
                    continue;
                }
                if (he_hud.sel_state.rename_active) {
                    if (k == SDLK_BACKSPACE) {
                        auto& d = he_hud.sel_state.rename_draft;
                        while (!d.empty() &&
                               (static_cast<unsigned char>(d.back()) & 0xC0u) == 0x80u) {
                            d.pop_back();
                        }
                        if (!d.empty()) {
                            d.pop_back();
                        }
                        he_hud.mark_dirty();
                    } else if (k == SDLK_DELETE ||
                               (k == SDLK_A && (ev.key.mod & SDL_KMOD_CTRL) != 0)) {
                        he_hud.sel_state.rename_draft.clear();
                        he_hud.mark_dirty();
                    } else if (k == SDLK_RETURN || k == SDLK_KP_ENTER) {
                        commit_rename_if_active();
                    } else if (k == SDLK_ESCAPE && !ev.key.repeat) {
                        he_hud.sel_state.cancel_rename();
                        he_hud.mark_dirty();
                    }
                    continue;
                }
                if (k == SDLK_F1 && !ev.key.repeat) {
                    const bool shift_down = (ev.key.mod & SDL_KMOD_SHIFT) != 0;
                    const bool de = anno::ui::is_german();
                    if (shift_down) {
                        ui_state.graphics.show_fps = !ui_state.graphics.show_fps;
                        he_hud.mark_dirty();
                        ui_state.push_toast(
                            ui_state.graphics.show_fps
                                ? (de ? "FPS-Anzeige: EIN (Umschalt+F1)" : "FPS Counter: ON (Shift+F1)")
                                : (de ? "FPS-Anzeige: AUS (Umschalt+F1)" : "FPS Counter: OFF (Shift+F1)"),
                            now_ms);
                    } else if (ui_state.screen == anno::ui::AppScreen::InGame) {
                        if (ui_state.overlay == anno::ui::InGameOverlay::InGameMenu &&
                            ui_state.menu_tab == anno::ui::InGameMenuTab::Controls) {
                            ui_state.overlay = anno::ui::InGameOverlay::None;
                        } else {
                            ui_state.overlay = anno::ui::InGameOverlay::InGameMenu;
                            ui_state.menu_tab = anno::ui::InGameMenuTab::Controls;
                        }
                    }
                } else if (k == SDLK_BACKSPACE) {
                    uin.key_backspace = true;
                } else if (k == SDLK_DELETE) {
                    uin.key_delete = true;
                } else if ((ev.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0 && !ev.key.repeat &&
                           (k == SDLK_V || k == SDLK_C || k == SDLK_X || k == SDLK_A)) {
                    if (k == SDLK_V) {
                        if (char* clip = SDL_GetClipboardText()) {
                            uin.paste_text = clip;
                            SDL_free(clip);
                        }
                    } else if (k == SDLK_C) {
                        uin.key_copy = true;
                    } else if (k == SDLK_X) {
                        uin.key_cut = true;
                    } else if (k == SDLK_A) {
                        uin.key_select_all = true;
                    }
                } else if (k == SDLK_RETURN || k == SDLK_KP_ENTER) {
                    uin.key_enter = true;
                    if (driver.is_multiplayer() &&
                        ui_state.screen == anno::ui::AppScreen::InGame &&
                        ui_state.overlay == anno::ui::InGameOverlay::None &&
                        !ui_state.in_game_chat_open) {
                        ui_state.in_game_chat_open = true;
                        uin.key_enter = false;
                    }
                } else if (k == SDLK_TAB) {
                    uin.key_tab = true;
                    if (!ev.key.repeat && ui_state.screen == anno::ui::AppScreen::InGame &&
                        !ui_state.in_game_chat_open && !ui_state.save_name_focused) {
                        if ((ev.key.mod & SDL_KMOD_SHIFT) != 0) {
                            cycle_select_unit(/*prefer_recent=*/true);
                        } else {
                            ui_state.overlay =
                                (ui_state.overlay == anno::ui::InGameOverlay::StatisticsPanel)
                                    ? anno::ui::InGameOverlay::None
                                    : anno::ui::InGameOverlay::StatisticsPanel;
                        }
                    }
                } else if (k == SDLK_ESCAPE && !ev.key.repeat) {
                    uin.key_escape = true;
                    if (ui_state.in_game_chat_open) {
                        ui_state.in_game_chat_open = false;
                    } else if (founding_armed_ship) {
                        founding_armed_ship.reset();
                        dismiss_founding_prompt_toasts();
                        ui_state.push_toast(anno::ui::is_german() ? "Kontorgr\xC3\xBCndung abgebrochen"
                                                                  : "Cancelled Kontor founding",
                                            now_ms);
                    } else if (ui_state.overlay != anno::ui::InGameOverlay::None) {
                        ui_state.overlay = anno::ui::InGameOverlay::None;
                        ui_state.save_name_focused = false;
                        ui_state.save_overwrite_pending.clear();
                    } else if (ui_state.story_open()) {
                        ui_state.mission_texts.erase(ui_state.mission_texts.begin());
                        ui_state.mission_scroll = 0;
                    } else if (touch_demolish) {
                        touch_demolish.reset(); // the mark only; the tool stays
                    } else if (armed_build_type || demolish_armed) {
                        disarm_tools();
                    } else if (he_hud.ok && he_hud.construction_open) {
                        he_hud.construction_open = false;
                        he_hud.placement_open = false;
                        if (he_hud.tabs) {
                            he_hud.tabs->overview();
                        }
                        he_hud.mark_dirty();
                    } else if (driver.is_paused() &&
                               ui_state.screen == anno::ui::AppScreen::InGame) {
                        driver.set_paused(false);
                        he_hud.mark_dirty();
                    } else if (ui_state.screen == anno::ui::AppScreen::InGame) {
                        ui_state.overlay = anno::ui::InGameOverlay::InGameMenu;
                        refresh_saves();
                    }
                } else if (ui_state.screen == anno::ui::AppScreen::InGame &&
                           !ui_state.in_game_chat_open && !ui_state.save_name_focused) {
                    if (k == SDLK_B && !ev.key.repeat) {
                        if (he_hud.ok) {
                            ui_state.overlay = anno::ui::InGameOverlay::None;
                            if (!he_hud.construction_open) {
                                he_hud.construction_open = true;
                                if (he_hud.open_category.empty()) {
                                    he_hud.open_category = "public";
                                }
                                he_hud.placement_open = false;
                                selected_ship.reset();
                                selected_units.clear();
                                selected_building.reset();
                            } else {
                                disarm_tools();
                                he_hud.construction_open = false;
                            }
                            he_hud.mark_dirty();
                        } else {
                            ui_state.build_drawer_open = !ui_state.build_drawer_open;
                        }
                    } else if (k == SDLK_O && !ev.key.repeat && he_hud.ok && he_hud.tabs) {
                        ui_state.overlay = anno::ui::InGameOverlay::None;
                        disarm_tools();
                        he_hud.construction_open = false;
                        he_hud.tabs->show("options");
                        he_hud.mark_dirty();
                    } else if (k == SDLK_X && !ev.key.repeat) {
                        demolish_armed = !demolish_armed;
                        if (demolish_armed) {
                            armed_build_type.reset();
                            founding_armed_ship.reset();
                            build_dragging = false;
                            field_dragging = false;
                            house_dragging = false;
                            he_hud.placement_open = false;
                        }
                        he_hud.mark_dirty();
                    } else if (k == SDLK_R || k == SDLK_PERIOD || k == SDLK_COMMA) {
                        bool allow_rot = true;
                        if (armed_build_type && driver.registry() != nullptr) {
                            if (const auto* bt = driver.registry()->find(*armed_build_type)) {
                                if ((bt->flags_word & anno::sim::kRoadFlag) != 0u ||
                                    armed_build_type->v == 1101u || armed_build_type->v == 1102u ||
                                    armed_build_type->v == 1103u ||
                                    (bt->width <= 1u && bt->height <= 1u &&
                                     (armed_build_type->v == 104u || armed_build_type->v == 201u ||
                                      armed_build_type->v == 404u ||
                                      driver.registry()->crop_info(*armed_build_type).is_crop_family))) {
                                    allow_rot = false;
                                }
                            }
                        }
                        if (allow_rot) {
                            const int step = (k == SDLK_COMMA) ? 3 : 1;
                            build_rot = static_cast<std::uint8_t>(
                                static_cast<unsigned>(build_rot + step) & 3u);
                            he_hud.mark_dirty();
                        }
                    } else if ((k == SDLK_Q || k == SDLK_PAGEUP) && !ev.key.repeat) {
                        request_rotate(+3);
                    } else if ((k == SDLK_E || k == SDLK_PAGEDOWN) && !ev.key.repeat) {
                        request_rotate(+1);
                    } else if (k == SDLK_G && !ev.key.repeat) {
                        // Land / Board Scout & Pack Mule (717+718) or Soldiers from/to ship (14-tile range).
                        if (selected_ship) {
                            for (const auto ship : fleet()) {
                                anno::sim::DisembarkScoutPayload dp;
                                dp.ship = ship;
                                driver.submit_command(anno::sim::make_disembark_scout_cmd(dp));
                            }
                            ui_state.push_toast(
                                "Units landing/boarding — click or drag-box to select, right-click to move/prospect, [G] Board ship.",
                                now_ms);
                            he_hud.mark_dirty();
                        } else if (!selected_units.empty() && driver.world() != nullptr) {
                            std::optional<anno::sim::FigureId> nearest_ship;
                            std::int64_t best_d2 = (16LL * 256LL) * (16LL * 256LL) + 1LL;
                            for (const auto uid : selected_units) {
                                auto sit = driver.world()->figures().by_id.find(uid);
                                if (sit == driver.world()->figures().by_id.end() ||
                                    sit->second >= driver.world()->figures().list.slots.size() ||
                                    !driver.world()->figures().list.slots[sit->second].has_value()) {
                                    continue;
                                }
                                const anno::sim::Figure& uref =
                                    *driver.world()->figures().list.slots[sit->second];
                                if (uref.parent.valid() || uref.expiry_stamp.has_value()) {
                                    continue;
                                }
                                for (const auto& fslot : driver.world()->figures().list.slots) {
                                    if (fslot && fslot->nav.has_value() &&
                                        fslot->owner == driver.local_player() &&
                                        !fslot->expiry_stamp.has_value()) {
                                        const std::int64_t dx =
                                            static_cast<std::int64_t>(fslot->pos.x) - uref.pos.x;
                                        const std::int64_t dy =
                                            static_cast<std::int64_t>(fslot->pos.y) - uref.pos.y;
                                        const std::int64_t d2 = dx * dx + dy * dy;
                                        if (d2 < best_d2) {
                                            best_d2 = d2;
                                            nearest_ship = fslot->id;
                                        }
                                    }
                                }
                            }
                            if (nearest_ship) {
                                anno::sim::DisembarkScoutPayload dp;
                                dp.ship = *nearest_ship;
                                driver.submit_command(anno::sim::make_disembark_scout_cmd(dp));
                                selected_units.clear();
                                ui_state.push_toast("Units boarding nearby ship.", now_ms);
                                he_hud.mark_dirty();
                            } else {
                                ui_state.push_toast(
                                    "Move unit closer to one of your ships (within 16 tiles) or right-click the ship to board.",
                                    now_ms);
                            }
                        }
                    } else if (k == SDLK_F && !ev.key.repeat && selected_building &&
                               !driver.is_paused() && !is_modal_overlay(ui_state.overlay)) {
                        const auto [planted, msg] =
                            driver.auto_plant_fields_for(*selected_building);
                        if (planted > 0u) {
                            audio.play_build_sound();
                            ui_state.push_toast(msg, now_ms);
                        } else {
                            audio.play_ui_click();
                            ui_state.push_toast(msg, now_ms, true);
                        }
                        he_hud.mark_dirty();
                    } else if (k == SDLK_M && !ev.key.repeat && !selected_units.empty() &&
                               driver.world() != nullptr) {
                        bool scout_selected = false;
                        for (const auto uid : selected_units) {
                            if (auto sit = driver.world()->figures().by_id.find(uid);
                                sit != driver.world()->figures().by_id.end() &&
                                sit->second < driver.world()->figures().list.slots.size() &&
                                driver.world()->figures().list.slots[sit->second].has_value()) {
                                const auto& uref =
                                    *driver.world()->figures().list.slots[sit->second];
                                if (uref.kind == 717u || uref.job == anno::sim::kJobScoutPatrol) {
                                    scout_selected = true;
                                    break;
                                }
                            }
                        }
                        if (scout_selected) {
                            // The scout founds, or builds over an enemy's main market.
                            founding_armed_ship = selected_units.front();
                            armed_build_type.reset();
                            demolish_armed = false;
                            he_hud.placement_open = true;
                            ui_state.push_toast(
                                "Scout: click valid land to build Market House.",
                                now_ms);
                            he_hud.mark_dirty();
                        }
                    } else if (k == SDLK_C && !ev.key.repeat) {
                        if (he_hud.ok && he_hud.tabs) {
                            he_hud.construction_open = false;
                            he_hud.tabs->show("player");
                            he_hud.tabs->select(2);
                            he_hud.mark_dirty();
                        }
                        if (driver.first_own_city()) {
                            ui_state.overlay =
                                (ui_state.overlay == anno::ui::InGameOverlay::KontorPanel)
                                    ? anno::ui::InGameOverlay::None
                                    : anno::ui::InGameOverlay::KontorPanel;
                        } else {
                            ui_state.push_toast("No settlement yet — select your flagship to settle.",
                                                now_ms);
                        }
                    } else if (k == SDLK_F4 && !ev.key.repeat) {
                        if (he_hud.ok && he_hud.tabs) {
                            he_hud.construction_open = false;
                            he_hud.tabs->show("player");
                            he_hud.tabs->select(3);
                            he_hud.mark_dirty();
                        }
                        cycle_select_ship();
                    } else if (k == SDLK_K && !ev.key.repeat) {
                        ui_state.overlay =
                            (ui_state.overlay == anno::ui::InGameOverlay::KontorPanel)
                                ? anno::ui::InGameOverlay::None
                                : anno::ui::InGameOverlay::KontorPanel;
                    } else if (k == SDLK_T && !ev.key.repeat) {
                        ui_state.overlay =
                            (ui_state.overlay == anno::ui::InGameOverlay::TradeRoutePanel)
                                ? anno::ui::InGameOverlay::None
                                : anno::ui::InGameOverlay::TradeRoutePanel;
                    } else if (k == SDLK_U && !ev.key.repeat) {
                        ui_state.overlay =
                            (ui_state.overlay == anno::ui::InGameOverlay::ResearchPanel)
                                ? anno::ui::InGameOverlay::None
                                : anno::ui::InGameOverlay::ResearchPanel;
                    } else if (k == SDLK_L && !ev.key.repeat) {
                        ui_state.overlay =
                            (ui_state.overlay == anno::ui::InGameOverlay::ChroniclePanel)
                                ? anno::ui::InGameOverlay::None
                                : anno::ui::InGameOverlay::ChroniclePanel;
                    } else if (k == SDLK_J && !ev.key.repeat) {
                        ui_state.overlay =
                            (ui_state.overlay == anno::ui::InGameOverlay::MissionPanel)
                                ? anno::ui::InGameOverlay::None
                                : anno::ui::InGameOverlay::MissionPanel;
                        ui_state.mission_scroll = 0;
                    } else if (k == SDLK_F11 && !ev.key.repeat) {
                        if (he_hud.ok && he_hud.tabs) {
                            he_hud.construction_open = false;
                            he_hud.tabs->show("player");
                            he_hud.tabs->select(1);
                            he_hud.mark_dirty();
                        }
                        ui_state.overlay =
                            (ui_state.overlay == anno::ui::InGameOverlay::DiplomacyPanel)
                                ? anno::ui::InGameOverlay::None
                                : anno::ui::InGameOverlay::DiplomacyPanel;
                    } else if (k == SDLK_F2 && !ev.key.repeat) {
                        ui_state.overlay =
                            (ui_state.overlay == anno::ui::InGameOverlay::StatisticsPanel)
                                ? anno::ui::InGameOverlay::None
                                : anno::ui::InGameOverlay::StatisticsPanel;
                    } else if (k == SDLK_F3 && !ev.key.repeat) {
                        const bool de = anno::ui::is_german();
                        ui_state.graphics.water_style =
                            (ui_state.graphics.water_style == anno::render::WaterStyle::Enhanced)
                                ? anno::render::WaterStyle::Original
                                : anno::render::WaterStyle::Enhanced;
                        ui_state.push_toast(
                            ui_state.graphics.water_style == anno::render::WaterStyle::Enhanced
                                ? (de ? "Verbessertes Wasser: EIN" : "Enhanced Water: ON")
                                : (de ? "Original-Wasser: EIN" : "Original Water: ON"),
                            now_ms);
                    } else if (k == SDLK_P && !ev.key.repeat) {
                        if (driver.is_multiplayer() && !driver.mp_session()->is_host()) {
                            ui_state.push_toast(
                                anno::ui::is_german()
                                    ? "Nur der Host kann im Mehrspieler pausieren"
                                    : "Only the host can pause in multiplayer",
                                now_ms, true);
                        } else {
                            driver.set_paused(!driver.is_paused());
                            he_hud.mark_dirty();
                        }
                    } else if (k == SDLK_F5 && !ev.key.repeat) {
                        const bool de = anno::ui::is_german();
                        if (driver.is_multiplayer() && !driver.mp_session()->is_host()) {
                            ui_state.push_toast(
                                de ? "Nur der Host kann das Tempo im Mehrspieler \xC3\xA4ndern"
                                   : "Only the host can change speed in multiplayer",
                                now_ms, true);
                        } else {
                            driver.set_speed(100);
                            ui_state.push_toast(de ? "Spieltempo: 100% (1x)" : "Game speed: 100% (1x)",
                                                now_ms);
                            he_hud.mark_dirty();
                        }
                    } else if (k == SDLK_F6 && !ev.key.repeat) {
                        const bool de = anno::ui::is_german();
                        if (driver.is_multiplayer() && !driver.mp_session()->is_host()) {
                            ui_state.push_toast(
                                de ? "Nur der Host kann das Tempo im Mehrspieler \xC3\xA4ndern"
                                   : "Only the host can change speed in multiplayer",
                                now_ms, true);
                        } else {
                            driver.set_speed(200);
                            ui_state.push_toast(de ? "Spieltempo: 200% (2x)" : "Game speed: 200% (2x)",
                                                now_ms);
                            he_hud.mark_dirty();
                        }
                    } else if (k == SDLK_F7 && !ev.key.repeat) {
                        const bool de = anno::ui::is_german();
                        if (driver.is_multiplayer() && !driver.mp_session()->is_host()) {
                            ui_state.push_toast(
                                de ? "Nur der Host kann das Tempo im Mehrspieler \xC3\xA4ndern"
                                   : "Only the host can change speed in multiplayer",
                                now_ms, true);
                        } else {
                            driver.set_speed(400);
                            ui_state.push_toast(de ? "Spieltempo: 400% (4x)" : "Game speed: 400% (4x)",
                                                now_ms);
                            he_hud.mark_dirty();
                        }
                    } else if (k == SDLK_F8 && !ev.key.repeat) {
                        const bool de = anno::ui::is_german();
                        if (driver.is_multiplayer()) {
                            ui_state.push_toast(
                                de ? "Spieltempo: 8x ist nur im Einzelspieler verf\xC3\xBCgbar"
                                   : "Game speed: 8x is singleplayer only",
                                now_ms, true);
                        } else {
                            driver.set_speed(800);
                            ui_state.push_toast(de ? "Spieltempo: 800% (8x)" : "Game speed: 800% (8x)",
                                                now_ms);
                            he_hud.mark_dirty();
                        }
                    } else if (k == SDLK_F12 && !ev.key.repeat) {
                        if (driver.apply_sandbox_resources(10000000, 5000u)) {
                            he_hud.mark_dirty();
                            ui_state.push_toast(
                                "Sandbox Mode: 10,000,000 Gold & 5,000t of every resource!", now_ms);
                        } else {
                            ui_state.push_toast("Sandbox grant is singleplayer only.", now_ms,
                                                true);
                        }
                    } else if (k == SDLK_F10 && !ev.key.repeat) {
                        if (auto sr = driver.save_game_file("QuickSave"); sr.ok()) {
                            refresh_saves();
                            ui_state.push_toast("Quick Saved -> QuickSave.o153save", now_ms);
                        } else {
                            ui_state.push_toast("Save failed: " + sr.error(), now_ms, true);
                        }
                    } else if (k == SDLK_F9 && !ev.key.repeat && !driver.is_multiplayer()) {
                        if (auto lr = driver.load_save_file(driver.saves_dir() /
                                                            "QuickSave.o153save");
                            lr.ok()) {
                            selected_ship.reset();
                            selected_units.clear();
                            selected_building.reset();
                            disarm_tools();
                            ui_state.build_drawer_open = false;
                            ui_state.match_result_dismissed = false;
                            ui_state.mission_texts.clear();
                            sync_scene_renderer(true);
                            ui_state.push_toast(
                                anno::ui::is_german() ? "Schnellspielstand geladen!"
                                                      : "Quick Loaded!",
                                now_ms);
                        } else {
                            ui_state.push_toast(
                                std::string(anno::ui::is_german() ? "Schnellladen fehlgeschlagen: "
                                                                  : "Quick Load failed: ") +
                                    lr.error(),
                                now_ms, true);
                        }
                    } else if (k == SDLK_EQUALS || k == SDLK_KP_PLUS) {
                        step_zoom(+1);
                    } else if (k == SDLK_MINUS || k == SDLK_KP_MINUS) {
                        step_zoom(-1);
                    } else if (k == SDLK_HOME) {
                        zoom_anchor_x = 0.0;
                        zoom_anchor_y = 0.0;
                        zoom_target = kZoomNativeTileW;
                        he_hud.mark_dirty();
                    }
                }
            }
        }

        // Smooth WASD + Arrow-key camera panning when in-game (matching modern HE / RTS controls)
        bool kb_panning = false;
        if (ui_state.screen == anno::ui::AppScreen::InGame && !driver.is_paused() &&
            !is_modal_overlay(ui_state.overlay) && !ui_state.in_game_chat_open &&
            !ui_state.save_name_focused && !he_hud.sel_state.rename_active &&
            !he_hud.sel_state.trade_draft.price_input_active) {
            const bool* keys = SDL_GetKeyboardState(nullptr);
            // Holding Left (or Right) Shift boosts keyboard panning by 2.5x, dynamically even mid-pan.
            // Keep zoomed-out speed crisp (~720 screen px/s) and smoothly boost close-up / HiDPI
            // speed so zoomed-in 4K panning never feels sluggish.
            const double shift_mult =
                (keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_RSHIFT]) ? 2.5 : 1.0;
            const double close_boost = std::max(1.0, zoom_now / 42.0);
            const double vp_boost = std::max(1.0, static_cast<double>(win_h) / 1080.0);
            const double close_t = std::clamp((zoom_now - 28.0) / 56.0, 0.0, 1.0);
            const double screen_px_per_sec =
                720.0 * (1.0 + close_t * (std::sqrt(close_boost * vp_boost) - 1.0) * 1.35);
            const double pan_speed = screen_px_per_sec * shift_mult * dt_s / zoom_scale;
            if (keys[SDL_SCANCODE_LEFT] || keys[SDL_SCANCODE_A]) {
                cam_cx -= pan_speed;
                kb_panning = true;
            }
            if (keys[SDL_SCANCODE_RIGHT] || keys[SDL_SCANCODE_D]) {
                cam_cx += pan_speed;
                kb_panning = true;
            }
            if (keys[SDL_SCANCODE_UP] || keys[SDL_SCANCODE_W]) {
                cam_cy -= pan_speed;
                kb_panning = true;
            }
            if (keys[SDL_SCANCODE_DOWN] || keys[SDL_SCANCODE_S]) {
                cam_cy += pan_speed;
                kb_panning = true;
            }
        }

        // Advance smooth cursor-anchored continuous zoom; switch zoom group only when ready.
        if (ui_state.screen == anno::ui::AppScreen::InGame) {
            const auto sc_now = resolve_render_scene(driver.scene());
            auto grp_ready = [&](std::size_t g) -> bool {
                if (!sc_now) {
                    return g == zoom_group;
                }
#ifdef ANNO_VIEWER_GPU
                if (use_gpu && gpu && gpu->frame) {
                    return gpu->frame->group_ready(*sc_now, g);
                }
#endif
                return sc_now->sea_built(g);
            };
            const double min_tile = anno::app::zoom_min_tile_for_grid(win_w, win_h, zoom_levels);
            if (touch.take_pinch_end()) {
                zoom_target = std::min(anno::app::zoom_snap(zoom_target, zoom_levels),
                                       zoom_max_tile_w());
            }
            zoom_now = std::max(zoom_now, min_tile);
            zoom_target = std::max(zoom_target, min_tile);
            anno::app::ZoomState zs;
            zs.now = zoom_now;
            zs.target = zoom_target;
            zs.anchor_x = zoom_anchor_x;
            zs.anchor_y = zoom_anchor_y;
            zs.cam_x = cam_cx;
            zs.cam_y = cam_cy;
            zs.shift_x = zoom_shift_x;
            zs.shift_y = zoom_shift_y;
            zs.group = zoom_group;
            zs = anno::app::zoom_advance(zs, dt_ms_d, 130u, grp_ready, zoom_levels, zoom_upscale(), 40.0);
            // A very wide output can permit 2x magnification. Native stops
            // still use the same crisp artwork from either wheel direction.
            if (zs.now == zs.target && zs.now != zoom_levels.tile_w(zs.group)) {
                for (std::size_t g = 0; g < zoom_levels.size(); ++g) {
                    if (zs.now == zoom_levels.tile_w(g) && grp_ready(g)) {
                        anno::app::zoom_rebase(zs, g, zoom_levels);
                        break;
                    }
                }
            }
#ifdef ANNO_VIEWER_GPU
            // On a very small adapter the two full grids may never fit at
            // once. Bound the bridge even when resting on a precise wheel stop.
            if (zoom_waiting != zs.group) {
                zoom_bridge_ms = 0.0;
            }
            zoom_waiting.reset();
            // Sea readiness alone says nothing about terrain and objects. Keep
            // scaling a complete grid until the next one can take over as a
            // whole. Never pause the wheel or stretch beyond the grid limit.
            if (zs.group != zoom_group && use_gpu && gpu && gpu->frame && frames &&
                win_w > 0 && win_h > 0) {
                const auto ready = [&](const anno::app::ZoomState& camera) {
                    const auto [cx, cy] = clamp_camera(camera.cam_x, camera.cam_y, camera.group);
                    const auto fv = compute_frame_view(cx, cy,
                        static_cast<std::uint32_t>(win_w), static_cast<std::uint32_t>(win_h),
                        anno::app::zoom_scale(camera, zoom_levels));
                    return gpu->frame->view_ready(*frames, camera.group, fv.view);
                };
                const double old_scale = zs.now / zoom_levels.tile_w(zoom_group);
                if (zoom_bridge_ms < 150.0 && old_scale <= 2.0 &&
                    old_scale >= anno::app::zoom_grid_scale_floor(win_w, win_h) && !ready(zs)) {
                    auto bridge = zs;
                    anno::app::zoom_rebase(bridge, zoom_group, zoom_levels);
                    if (ready(bridge)) {
                        zoom_waiting = zs.group;
                        zoom_bridge_ms += dt_ms_d;
                        zs = bridge;
                    }
                }
            }
#endif
            zoom_now = zs.now;
            cam_cx = zs.cam_x;
            cam_cy = zs.cam_y;
            zoom_shift_x = zs.shift_x;
            zoom_shift_y = zs.shift_y;
            if (zs.group != zoom_group) {
                zoom_group = zs.group;
                he_hud.mark_dirty();
            }
            zoom_scale = anno::app::zoom_scale(zs, zoom_levels);
            std::tie(cam_cx, cam_cy) = clamp_camera(cam_cx, cam_cy, zoom_group);
        }

        modal_keepalive.in_event_poll = false;
        perf.mark(FramePerf::Input);
        // 2. Pump Simulation, Multiplayer Networking, LAN Discovery, Incremental ScenePicture & Audio
        driver.set_menu_paused(!driver.is_multiplayer() &&
                               ui_state.screen == anno::ui::AppScreen::InGame &&
                               (ui_state.overlay == anno::ui::InGameOverlay::InGameMenu ||
                                ui_state.story_open()));
        std::string notice;
        driver.prepare_endless(ui_state.screen == anno::ui::AppScreen::SingleplayerSetup
                                   ? &ui_state.endless_params
                                   : nullptr,
                               now_ms);
        const bool major = driver.pump(now_ms, notice);
        perf.mark(FramePerf::Sim);
        {
            const auto pump_t = driver.last_pump_times();
            perf.add(FramePerf::SimAdvance, pump_t.advance_ms);
            if (perf.log) {
                perf_ctx.sim_advances += pump_t.advances;
                if (pump_t.advance_max_ms > perf_ctx.sim_adv_max_ms) {
                    perf_ctx.sim_adv_max_ms = pump_t.advance_max_ms;
                    perf_ctx.sim_slowest_phases = pump_t.slowest_phases;
                }
            }
            if ((bench.active && pump_t.advance_ms > perf.slow_ms) ||
                (perf.log && (pump_t.advance_ms > perf.slow_ms || pump_t.advance_max_ms > 4.0))) {
                const auto& ph = pump_t.slowest_phases;
                std::fprintf(stderr,
                             "[slow-sim] %.1f ms in %d advances, slowest %.1f ms (script %.1f "
                             "islands %.1f events %.1f figures %.1f players %.1f tail %.1f)\n",
                             pump_t.advance_ms, pump_t.advances, pump_t.advance_max_ms, ph[0],
                             ph[1], ph[2], ph[3], ph[4], ph[5]);
                if (perf.log) {
                    std::fflush(stderr);
                }
            }
            perf.add(FramePerf::SimSceneDirty, pump_t.scene_ms);
        }
        const std::uint64_t gsec =
            driver.world() != nullptr ? driver.world()->clock().game_seconds() : 0u;
        if (!notice.empty()) {
            ui_state.push_toast(notice, now_ms, false, 5000, gsec);
        }
        bool played_notice_sfx = false;
        const auto sim_notices = driver.drain_sim_notices();
        for (auto& event : driver.drain_mission_events()) {
            if (event.camera || event.zoom != 0u) {
                if (event.camera) {
                    center_camera_on_tile(event.camera->x, event.camera->y);
                }
                if (event.zoom >= 1u && event.zoom <= 3u) { // the original's three levels
                    zoom_anchor_x = zoom_anchor_y = 0.0;
                    zoom_target = zoom_levels.tile_w(3u - event.zoom);
                }
            } else if (!event.story.empty()) {
                ui_state.mission_texts.push_back(std::move(event.story));
                ui_state.overlay = anno::ui::InGameOverlay::None; // the text shows at once
                ui_state.save_name_focused = false;
                ui_state.save_overwrite_pending.clear();
                ui_state.mission_scroll = 0;
            } else if (ui_state.mission_texts.empty()) {
                ui_state.overlay = anno::ui::InGameOverlay::MissionPanel;
                ui_state.mission_scroll = 0;
            }
        }
        for (const auto& sn : sim_notices) {
            ui_state.push_toast(sn.text, now_ms, sn.is_error, 5000, gsec);
            if (sn.code == 0x5111u && sn.focus_figure) {
                last_recruited_unit = sn.focus_figure;
            }
            if (sn.code == 0xBA02u) {
                audio.set_music_mood(anno::audio::MusicMood::Depressed);
            }
            if (sn.code >= 0x0AE1u && sn.code <= 0x0AE5u) {
                // Enqueue every deposit discovery so back-to-back announcements finish in order (U-13).
                audio.play_deposit_discovered_sound(static_cast<std::uint8_t>(sn.code - 0x0AE1u));
                continue;
            }
            if (played_notice_sfx) {
                continue;
            }
            if (sn.code == 0xAE54u) {
                // Warehouse storage expansion uses a crisp build cue rather than the 5.2s founding fanfare.
                audio.play_build_sound();
                played_notice_sfx = true;
            } else if (sn.code == 0x7A0Eu || sn.code == 0xD103u || sn.code == 0xD105u) {
                audio.play_trade_sound();
                played_notice_sfx = true;
            } else if (sn.code == 0x514Au) {
                audio.play_combat_alert_sound(
                    sn.meta != 0u ? anno::audio::CombatAlertKind::PirateAttack
                                  : anno::audio::CombatAlertKind::ShipUnderAttack);
                played_notice_sfx = true;
            } else if (sn.code == 0x514Bu) {
                audio.play_combat_alert_sound(anno::audio::CombatAlertKind::ShipSunk);
                played_notice_sfx = true;
            } else if (sn.code == 0x514Cu || sn.code == 0x514Du) {
                audio.play_combat_alert_sound(anno::audio::CombatAlertKind::BuildingDestroyed);
                played_notice_sfx = true;
            } else if (sn.code == 0xF1AFu) {
                audio.play_demolish_sound();
                played_notice_sfx = true;
            } else if (sn.code == 0xD101u) {
                audio.play_combat_alert_sound(anno::audio::CombatAlertKind::WarDeclared);
                played_notice_sfx = true;
            } else if (sn.code == 0x5110u) {
                audio.play_shipyard_sound();
                played_notice_sfx = true;
            } else if (sn.code == 0xAE50u || sn.code == 0xAE51u || sn.code == 0xAE52u ||
                       sn.code == 0xAE55u) {
                audio.play_unlock_sound();
                played_notice_sfx = true;
            } else if (sn.code == 0xD102u || sn.code == 0xD104u || sn.code == 0xD112u ||
                       sn.code == 0xD113u || sn.code == 0xD114u || sn.code == 0xAE53u) {
                audio.play_notification_sound();
                played_notice_sfx = true;
            } else if (sn.code == 0xBA01u || sn.code == 0xF1AEu || sn.code == 0xF1FEu ||
                       sn.code == 0xBA02u) {
                audio.play_fire_alarm_sound();
                played_notice_sfx = true;
            }
        }
        const auto combat_vfx = driver.drain_combat_vfx();
        if (!combat_vfx.empty()) {
            const std::uint64_t sim_ms =
                driver.world() != nullptr ? driver.world()->clock().tick() * 2u : now_ms;
            figures.push_combat_vfx(combat_vfx, sim_ms);
        }
        if (driver.mp_session() != nullptr) {
            const auto phase = driver.mp_session()->phase();
            const bool scene_ready = !driver.wants_scene() || driver.scene() != nullptr;
            if (phase == anno::net::SessionPhase::Lobby &&
                ui_state.screen == anno::ui::AppScreen::MultiplayerHome) {
                ui_state.screen = anno::ui::AppScreen::MultiplayerLobby;
            } else if ((phase == anno::net::SessionPhase::Playing ||
                        phase == anno::net::SessionPhase::Resyncing) &&
                       driver.has_world() && scene_ready &&
                       ui_state.screen != anno::ui::AppScreen::InGame) {
                ui_state.screen = anno::ui::AppScreen::InGame;
                audio.set_music_mood(anno::audio::MusicMood::Normal);
            } else if (phase == anno::net::SessionPhase::Disconnected) {
                const std::string err = driver.mp_session()->last_error();
                const std::string msg =
                    err.empty() ? "Disconnected from multiplayer session" : ("MP: " + err);
                std::erase_if(ui_state.toasts, [](const anno::ui::ToastNotice& t) {
                    return t.text == anno::ui::tr("Multiplayer match started!");
                });
                if (ui_state.screen == anno::ui::AppScreen::MultiplayerLobby ||
                    ui_state.screen == anno::ui::AppScreen::MultiplayerHome) {
                    driver.leave_multiplayer();
                    ui_state.screen = anno::ui::AppScreen::MultiplayerHome;
                    ui_state.push_toast(msg, now_ms, true, 12000);
                } else if (ui_state.screen == anno::ui::AppScreen::InGame) {
                    cam_rot = 0;
                    clear_rot_cache();
                    driver.leave_multiplayer();
                    driver.stop_world();
                    frames.reset();
                    selected_ship.reset();
                    selected_units.clear();
                    selected_building.reset();
                    disarm_tools();
                    ui_state.build_drawer_open = false;
                    ui_state.match_result_dismissed = false;
                    ui_state.mission_texts.clear();
                    prev_own_city_init = false;
                    prev_own_city_count = 0;
                    he_hud.reset_for_new_world();
                    waypoint_queues.clear();
                    waypoint_dispatch_ms.clear();
                    audio.clear_speech_queue();
                    figures.clear_ambient_cache();
                    ui_state.overlay = anno::ui::InGameOverlay::None;
                    ui_state.screen = anno::ui::AppScreen::MultiplayerHome;
                    audio.set_music_mood(anno::audio::MusicMood::Menu);
                    ui_state.push_toast(msg, now_ms, true, 12000);
                }
            }
        }
        if (major) {
            sync_scene_renderer(true);
        } else {
            sync_scene_renderer(false);
        }
        // Zero-stutter incremental ScenePicture commit at ALL 4 camera angles:
        // invalidates ONLY the modified chunks on changed islands (never rebuilds the whole
        // world, never destroys FrameRenderer/workers, and never drops GPU chunks or fluid!).
        if (frames && driver.has_world()) {
            const std::uint8_t cur_r = cam_rot & 3u;
            const auto committed = driver.commit_scene_updates_islands(
                cur_r == 0u ? frames.get() : rot_frames[0].get());
            if (!committed.empty()) {
                for (const std::size_t idx : committed) {
                    figures.invalidate_island(idx);
                }
                for (std::uint8_t r = 1u; r < 4u; ++r) {
                    // Always record changed islands even while rot_prewarm is still building slot r
                    // from the initial base snapshot so resolve_render_scene patches them cleanly.
                    if (rot_scenes[r] || rot_prewarm) {
                        bool any_visible = !rot_scenes[r] || win_w <= 0 || win_h <= 0;
                        anno::render::Rect vr{};
                        if (!any_visible) {
                            const auto [tsx, tsy] = rotated_camera_center_for(r);
                            vr = compute_frame_view(tsx, tsy, static_cast<std::uint32_t>(win_w),
                                                    static_cast<std::uint32_t>(win_h), zoom_scale)
                                     .view;
                        }
                        for (const std::size_t idx : committed) {
                            if (std::find(rot_pending_islands[r].begin(),
                                          rot_pending_islands[r].end(),
                                          idx) == rot_pending_islands[r].end()) {
                                rot_pending_islands[r].push_back(idx);
                            }
                            if (!any_visible &&
                                island_overlaps_view(*rot_scenes[r], idx, zoom_group, vr)) {
                                any_visible = true;
                            }
                        }
                        if (any_visible) {
                            rot_bg_done[r] = false;
                        }
                    }
                }
                if (cur_r != 0u) {
                    const auto base_now = driver.scene();
                    if (rot_scenes[cur_r] && base_now &&
                        rot_world_gen == driver.scene_generation()) {
                        // Patched on a background thread; if a rotation is pending, prioritize
                        // patching only visible destination islands ahead of shown-angle updates.
                        if (rot_pending != 0) {
                            const std::uint8_t req_r = static_cast<std::uint8_t>(
                                static_cast<unsigned>(cam_rot + rot_pending) & 3u);
                            if (req_r != 0u && !rot_pending_islands[req_r].empty() &&
                                rot_scenes[req_r] && win_w > 0 && win_h > 0) {
                                const auto [rsx, rsy] = rotated_camera_center_for(req_r);
                                const auto fv_req = compute_frame_view(
                                    rsx, rsy, static_cast<std::uint32_t>(win_w),
                                    static_cast<std::uint32_t>(win_h), zoom_scale);
                                kick_rot_patch(req_r, &fv_req.view, zoom_group);
                            }
                        } else {
                            if (win_w > 0 && win_h > 0) {
                                const auto fv_cur = compute_frame_view(
                                    cam_cx, cam_cy, static_cast<std::uint32_t>(win_w),
                                    static_cast<std::uint32_t>(win_h), zoom_scale);
                                kick_rot_patch(cur_r, &fv_cur.view, zoom_group);
                            }
                            kick_rot_patch(cur_r);
                        }
                    } else {
                        clear_rot_cache();
                        rebuild_chunk_renderer(/*sync_visible=*/true);
#ifdef ANNO_VIEWER_GPU
                        if (gpu && gpu->frame) {
                            gpu->frame->reset_chunks();
                            gpu->frame->switch_rotation_slot(cur_r);
                        }
#endif
                    }
                }
                const std::uint64_t bldg_gen = driver.building_generation();
                if (bldg_gen != last_commit_bldg_gen) {
                    last_commit_bldg_gen = bldg_gen;
                    he_hud.mark_dirty();
                }
            }
        }
        audio.tick();
        perf.mark(FramePerf::SceneSync);

        // 3. Build PointerFrame, Pick Hovered Tile, Compose 1:1 HE HUD + OPEN1503 Floating Panels
        std::uint8_t frame_start_rot = cam_rot;
        const auto [world_w, world_h] = world_dims();
        auto base_scene = driver.scene();
        auto scene = resolve_render_scene(base_scene);
        const auto camera_world_tile = [&]() {
            const auto [vx, vy] = scene_px_to_tile(cam_cx, cam_cy, zoom_group);
            return anno::app::view_to_world_pt(vx, vy, world_w, world_h, cam_rot);
        };
        const auto [cam_tx_d, cam_ty_d] = camera_world_tile();
        const auto snapshot_at = [&](double tx, double ty) {
            if (ui_state.screen != anno::ui::AppScreen::InGame || !scene ||
                win_w <= 0 || win_h <= 0) {
                return driver.figure_snapshots();
            }
            // Inverse isometric projection of the padded square. Both world axes
            // have the same extent, independent of the current quarter turn.
            const double max_half =
                std::max(win_w, win_h) * 0.5 / std::max(0.05, zoom_scale) + 480.0;
            const double radius = max_half / zoom_levels.tile_w(zoom_group) +
                                  max_half / zoom_levels.tile_h(zoom_group);
            const std::array<double, 4> wb{tx - radius, ty - radius, tx + radius, ty + radius};
            std::vector<anno::sim::FigureId> keep_fig_ids = fleet();
            keep_fig_ids.insert(keep_fig_ids.end(), selected_units.begin(), selected_units.end());
            const auto [tw_snap, th_snap] =
                anno::render::kTile[std::min(zoom_group, anno::render::kGroups - 1)];
            // Hide tiny wildlife specks across all of Far zoom (14-20 px tile width) and restore
            // them cleanly once zoomed in toward Medium (>= 26 px tile width).
            const bool include_wildlife = (tw_snap * std::max(0.05, zoom_scale) >= 26.0);
            return driver.figure_snapshots(wb, keep_fig_ids, include_wildlife);
        };
        auto raw_figs = snapshot_at(cam_tx_d, cam_ty_d);
        if (!selected_units.empty()) {
            selected_units.erase(
                std::remove_if(selected_units.begin(), selected_units.end(),
                               [&](anno::sim::FigureId uid) {
                                   for (const auto& rf : raw_figs) {
                                       if (rf.id == uid && !rf.is_ship) {
                                           return false;
                                       }
                                   }
                                   return true;
                               }),
                selected_units.end());
        }
        if (selected_ship && !selected_fleet.empty() && driver.world() != nullptr) {
            // Ships that sank or were sold leave the group; the panel goes on to the next one.
            auto ships = fleet();
            std::erase_if(ships, [&](anno::sim::FigureId id) {
                const auto* f = anno::sim::find_figure(driver.world()->figures(), id);
                return f == nullptr || f->expiry_stamp.has_value();
            });
            if (!ships.empty() &&
                std::find(ships.begin(), ships.end(), *selected_ship) == ships.end()) {
                selected_ship = ships.front();
            }
            selected_fleet = std::move(ships);
        }
        auto figs = rotate_snapshots_for_view(raw_figs, world_w, world_h, cam_rot);
        const auto [tw_px, th_px] =
            anno::render::kTile[std::min(zoom_group, anno::render::kGroups - 1)];

        auto pick_world_point = [&](const anno::app::PointerFrame& pfr, int px,
                                    int py) -> std::optional<anno::app::PickedPoint> {
            auto pk = anno::app::pick_point(pfr, px, py);
            if (!pk || (cam_rot & 3u) == 0u) {
                return pk;
            }
            pk->tile = anno::app::view_to_world_tile(pk->tile, world_w, world_h, cam_rot);
            const auto [wx_f, wy_f] = anno::app::view_to_world_pt(
                static_cast<double>(pk->x_q8) / 256.0, static_cast<double>(pk->y_q8) / 256.0,
                world_w, world_h, cam_rot);
            pk->x_q8 = static_cast<std::int32_t>(std::llround(wx_f * 256.0));
            pk->y_q8 = static_cast<std::int32_t>(std::llround(wy_f * 256.0));
            return pk;
        };

        std::optional<anno::app::PointerFrame> frame_pf;
        std::optional<anno::app::PickedPoint> hover_pick;
        // By touch the preview stays on its ground while the map moves: the pointer follows it.
        const auto hold_touch_spot = [&]() {
            if (!touch_used || !touch_placing || !frame_pf || !touch.hovered()) {
                touch_spot.reset();
                return;
            }
            const std::array<double, 5> camera{cam_cx, cam_cy, zoom_scale,
                                               static_cast<double>(zoom_group),
                                               static_cast<double>(cam_rot & 3u)};
            if (!touch_spot || touch_spot->at != *touch.hovered()) { // put there by the player
                const auto [x, y] = *touch.hovered();
                const auto pick = pick_world_point(*frame_pf, to_px(x), to_px(y));
                touch_spot = pick ? std::optional{TouchSpot{*pick, {x, y}, camera}} : std::nullopt;
            } else if (touch_spot->camera != camera && touch.idle()) {
                const auto proj = make_outline_projection(
                    *frame_pf,
                    anno::app::world_to_view_tile(touch_spot->pick.tile, world_w, world_h, cam_rot),
                    !touch_spot->pick.ground);
                const auto [vx, vy] = anno::app::world_to_view_pt(
                    touch_spot->pick.tile.x + 0.5, touch_spot->pick.tile.y + 0.5, world_w, world_h,
                    cam_rot);
                const auto [px, py] = anno::app::project_corner(proj, vx, vy);
                const auto x = static_cast<float>(px / dpi), y = static_cast<float>(py / dpi);
                if (px >= 0.0 && py >= 0.0 && touch_on_map(x, y)) {
                    touch.hover(x, y);
                    touch_spot->at = {x, y};
                    touch_spot->camera = camera;
                } else { // out of sight: back to the middle
                    touch.forget_hover();
                    touch_spot.reset();
                }
            }
            if (touch_spot && !left_down) {
                hover_pick = touch_spot->pick;
            }
        };
        if (ui_state.screen == anno::ui::AppScreen::InGame && scene) {
            const auto fv = compute_frame_view(cam_cx, cam_cy, static_cast<std::uint32_t>(win_w),
                                               static_cast<std::uint32_t>(win_h), zoom_scale);
            frame_pf = anno::app::pointer_frame(
                fv.view, fv.resample_ptr(), zoom_group, static_cast<double>(tw_px),
                static_cast<double>(th_px), scene, win_w, win_h);
            if (mouse_x >= 0 && mouse_y >= 0) {
                hover_pick = pick_world_point(*frame_pf, mouse_x, mouse_y);
            }
        }
        hold_touch_spot();

        perf.mark(FramePerf::Figures);
        // Dispatch next Shift+Right-Click queued waypoint as soon as a ship or land unit becomes
        // idle (submits normal deterministic MoveCmd / AttackMove / MoveLandUnitPayload -> MP-safe).
        if (!waypoint_queues.empty() && ui_state.screen == anno::ui::AppScreen::InGame &&
            !driver.is_paused() && driver.world() != nullptr) {
            const auto& wref = *driver.world();
            for (auto it = waypoint_queues.begin(); it != waypoint_queues.end();) {
                const auto* wf = anno::sim::find_figure(wref.figures(), it->first);
                if (wf == nullptr || wf->expiry_stamp.has_value() ||
                    wf->owner != driver.local_player() || it->second.empty()) {
                    waypoint_dispatch_ms.erase(it->first);
                    it = waypoint_queues.erase(it);
                    continue;
                }
                const auto& next_wp = it->second.front();
                bool ready_for_next = false;
                if (next_wp.is_ship && wf->nav.has_value()) {
                    ready_for_next = !wf->nav->order.has_value();
                } else if (!next_wp.is_ship && !wf->nav.has_value()) {
                    ready_for_next = (wf->transport.step != anno::sim::TransportStep::ToSource ||
                                      wf->transport.route.empty());
                }
                if (!ready_for_next) {
                    // Previous order has taken effect in sim; clear MP in-flight dispatch guard.
                    waypoint_dispatch_ms.erase(it->first);
                } else {
                    // In MP, commands have a 100-300 ms lockstep delay before sim sets nav->order;
                    // wait up to 1500 ms for the previous dispatch to land so Shift+RMB doesn't
                    // drain the entire queue on consecutive frames.
                    const auto dit = waypoint_dispatch_ms.find(it->first);
                    if (dit != waypoint_dispatch_ms.end() && now_ms < dit->second + 1500u) {
                        ready_for_next = false;
                    }
                }
                if (ready_for_next) {
                    if (next_wp.is_ship) {
                        if (next_wp.is_attack) {
                            driver.submit_command(anno::sim::make_attack_move_cmd(
                                {it->first, next_wp.tile_x, next_wp.tile_y, 0u}));
                        } else {
                            anno::sim::MoveCmd mc;
                            mc.ship = it->first;
                            mc.target_x_q8 = next_wp.x_q8;
                            mc.target_y_q8 = next_wp.y_q8;
                            driver.submit_command(mc);
                        }
                    } else {
                        anno::sim::MoveLandUnitPayload mp;
                        mp.unit = it->first;
                        mp.target_x = next_wp.tile_x;
                        mp.target_y = next_wp.tile_y;
                        driver.submit_command(anno::sim::make_move_land_unit_cmd(mp));
                    }
                    it->second.pop_front();
                    if (driver.is_multiplayer()) {
                        waypoint_dispatch_ms[it->first] = now_ms;
                    }
                }
                if (it->second.empty()) {
                    waypoint_dispatch_ms.erase(it->first);
                    it = waypoint_queues.erase(it);
                } else {
                    ++it;
                }
            }
        }
        const float view_tw =
            static_cast<float>(win_w) / std::max(8.0f, static_cast<float>(tw_px * zoom_scale));
        const float view_th =
            static_cast<float>(win_h) / std::max(8.0f, static_cast<float>(th_px * zoom_scale));
        if (!combat_vfx.empty() && audio.is_ready() &&
            ui_state.screen == anno::ui::AppScreen::InGame && !audio.settings().muted) {
            const anno::app::SettlementListener listener{
                cam_tx_d, cam_ty_d, view_tw, view_th, cam_rot};
            float best_cannon_gain = 0.0F;
            bool best_tower = false;
            float best_bow_gain = 0.0F;
            for (const auto& cev : combat_vfx) {
                const double ex = static_cast<double>(cev.from.x) / 256.0;
                const double ey = static_cast<double>(cev.from.y) / 256.0;
                const float g = listener.gain_with_reach(ex - cam_tx_d, ey - cam_ty_d, 36.0);
                if (cev.kind == anno::sim::CombatVfxKind::HunterArrow) {
                    best_bow_gain = std::max(best_bow_gain, g);
                } else if (cev.kind == anno::sim::CombatVfxKind::ShipBroadside ||
                           cev.kind == anno::sim::CombatVfxKind::TowerCannon) {
                    if (g > best_cannon_gain) {
                        best_cannon_gain = g;
                        best_tower = (cev.kind == anno::sim::CombatVfxKind::TowerCannon);
                    }
                }
            }
            static std::uint64_t last_volley_sfx_ms = 0;
            if (best_cannon_gain > 0.02F && now_ms >= last_volley_sfx_ms + 450u) {
                last_volley_sfx_ms = now_ms;
                audio.play_cannon_sound(best_cannon_gain, best_tower);
            }
            static std::uint64_t last_bow_sfx_ms = 0;
            if (best_bow_gain > 0.02F && now_ms >= last_bow_sfx_ms + 220u) {
                last_bow_sfx_ms = now_ms;
                audio.play_bow_sound(best_bow_gain);
            }
        }
        if (ui_state.overlay != anno::ui::InGameOverlay::InGameMenu ||
            ui_state.menu_tab != anno::ui::InGameMenuTab::SaveLoad) {
            ui_state.save_name_focused = false;
        }
        if (!driver.is_multiplayer()) {
            ui_state.in_game_chat_open = false;
        }
        if (audio.is_ready() && now_ms >= ambience_check_ms) {
            ambience_check_ms = now_ms + 150;
            anno::audio::Ambience nearby{};
            if (ui_state.screen == anno::ui::AppScreen::InGame && driver.world() &&
                ui_state.overlay != anno::ui::InGameOverlay::InGameMenu &&
                ui_state.overlay != anno::ui::InGameOverlay::StatisticsPanel &&
                !driver.is_paused() && !audio.settings().muted) {
                const float norm_tile_px = static_cast<float>(
                    zoom_now / std::max(1.0, static_cast<double>(win_h) / 1080.0));
                const anno::app::SettlementListener listener{
                    cam_tx_d, cam_ty_d, view_tw, view_th, cam_rot, norm_tile_px};
                nearby = listener.nearby(*driver.world(), driver.local_player());
                const float chop_g =
                    listener.max_chopping_forester_gain(*driver.world(), driver.local_player());
                if (chop_g > 0.04F) {
                    audio.play_wood_chop_sound(chop_g);
                }
            }
            audio.update_ambience(nearby, now_ms);
        }
        const std::optional<anno::sim::FigureId> primary_selected_unit =
            !selected_units.empty() ? std::optional<anno::sim::FigureId>{selected_units.front()}
                                    : std::nullopt;
        const bool hud_enhanced_water =
            ui_state.graphics.water_style == anno::render::WaterStyle::Enhanced;
        const bool hud_stats_open =
            ui_state.overlay == anno::ui::InGameOverlay::StatisticsPanel;
        const std::uint32_t hud_stats_horizon = ui_state.stats_horizon_minutes();
        const std::uint64_t cur_own_cmds = driver.own_commands_done();
        const std::uint64_t cur_scene_gen = driver.scene_generation();
        const bool cur_paused = driver.is_paused();
        const std::uint32_t cur_speed = driver.speed_percent();
        const bool hud_need_rebuild =
            !hud_cache.valid || now_ms >= hud_cache.built_ms + 100u ||
            hud_cache.world != driver.world() || hud_cache.own_commands != cur_own_cmds ||
            hud_cache.scene_gen != cur_scene_gen ||
            hud_cache.selected_ship != selected_ship ||
            hud_cache.selected_building != selected_building ||
            hud_cache.selected_unit != primary_selected_unit ||
            hud_cache.armed_build != armed_build_type ||
            hud_cache.demolish_armed != demolish_armed || hud_cache.cam_rot != cam_rot ||
            hud_cache.selected_city_idx != ui_state.selected_city_idx ||
            hud_cache.stats_open != hud_stats_open ||
            hud_cache.stats_city_filter != ui_state.stats_city_filter ||
            hud_cache.stats_horizon != hud_stats_horizon || hud_cache.paused != cur_paused ||
            hud_cache.speed != cur_speed || hud_cache.gpu_active != use_gpu ||
            hud_cache.enhanced_water != hud_enhanced_water || he_hud.dirty;
        if (hud_need_rebuild) {
            hud_cache.view = driver.build_game_hud_view(
                selected_ship, cam_rot, fps_smooth, use_gpu, hud_enhanced_water,
                selected_building, armed_build_type, demolish_armed, static_cast<float>(cam_tx_d),
                static_cast<float>(cam_ty_d), view_tw, view_th, ui_state.selected_city_idx,
                hud_stats_open, ui_state.stats_city_filter, hud_stats_horizon,
                primary_selected_unit);
            hud_cache.valid = true;
            hud_cache.built_ms = now_ms;
            hud_cache.world = driver.world();
            hud_cache.own_commands = cur_own_cmds;
            hud_cache.scene_gen = cur_scene_gen;
            hud_cache.selected_ship = selected_ship;
            hud_cache.selected_building = selected_building;
            hud_cache.selected_unit = primary_selected_unit;
            hud_cache.armed_build = armed_build_type;
            hud_cache.demolish_armed = demolish_armed;
            hud_cache.cam_rot = cam_rot;
            hud_cache.selected_city_idx = ui_state.selected_city_idx;
            hud_cache.stats_open = hud_stats_open;
            hud_cache.stats_city_filter = ui_state.stats_city_filter;
            hud_cache.stats_horizon = hud_stats_horizon;
            hud_cache.paused = cur_paused;
            hud_cache.speed = cur_speed;
            hud_cache.gpu_active = use_gpu;
            hud_cache.enhanced_water = hud_enhanced_water;
        } else {
            hud_cache.view.fps = fps_smooth;
            hud_cache.view.minimap.cam_tx = static_cast<float>(cam_tx_d);
            hud_cache.view.minimap.cam_ty = static_cast<float>(cam_ty_d);
            hud_cache.view.minimap.view_tiles_w = view_tw;
            hud_cache.view.minimap.view_tiles_h = view_th;
        }
        auto& game_hud = hud_cache.view;
        game_hud.fps_low = fps_low;
        if (std::exchange(own_commands_seen, cur_own_cmds) != cur_own_cmds) {
            he_hud.mark_dirty(); // show what the player just did at once
        }
        if (game_hud.selected_ship) {
            game_hud.selected_ship->group_size = fleet().size();
        }
        auto mp_hud = driver.build_mp_hud_view();
        if (ui_state.screen == anno::ui::AppScreen::InGame && !ui_state.in_game_chat_open) {
            // Read messages leave the picture: while the box is there, every frame costs twice.
            std::erase_if(mp_hud.chat_log, [&](const anno::net::ChatMessage& m) {
                return now_ms > m.timestamp_ms + 15000u;
            });
        }
        // S-09 / Review #6: Keep trade price input from outliving its owning sidebar tab, and
        // close KontorPanel when unrelated map selection changes (or the bound city disappears),
        // while allowing deliberate city-switcher navigation inside the ledger.
        if (he_hud.sel_state.trade_draft.price_input_active) {
            const bool trade_editor_open =
                ui_state.screen == anno::ui::AppScreen::InGame &&
                ui_state.overlay == anno::ui::InGameOverlay::None &&
                !he_hud.construction_open &&
                (he_hud.sel_state.city_subtab == 2 || he_hud.sel_state.city_subtab == 3) &&
                anno::app::he_selection_panel_active(game_hud, he_hud.construction_open,
                                                     he_hud.is_info_view());
            if (!trade_editor_open) {
                he_hud.sel_state.trade_draft.finalize_price_input();
                he_hud.mark_dirty();
            }
        }
        {
            const bool kontor_now = (ui_state.overlay == anno::ui::InGameOverlay::KontorPanel);
            std::optional<anno::sim::CityRef> cur_city;
            if (!game_hud.own_cities.empty()) {
                cur_city =
                    game_hud.own_cities[std::min(game_hud.selected_city_idx,
                                                 game_hud.own_cities.size() - 1)]
                        .ref;
            }
            if (kontor_now) {
                if (!kontor_was_open) {
                    kontor_bound_city = cur_city;
                    kontor_bound_bldg = selected_building;
                    kontor_bound_ship = selected_ship;
                    kontor_bound_unit = primary_selected_unit;
                } else {
                    const bool city_missing =
                        !cur_city.has_value() ||
                        std::none_of(game_hud.own_cities.begin(), game_hud.own_cities.end(),
                                     [&](const auto& c) { return c.ref == *cur_city; });
                    const bool target_changed =
                        city_missing || selected_building != kontor_bound_bldg ||
                        selected_ship != kontor_bound_ship ||
                        primary_selected_unit != kontor_bound_unit;
                    if (target_changed) {
                        ui_state.overlay = anno::ui::InGameOverlay::None;
                    } else {
                        kontor_bound_city = cur_city;
                    }
                }
            }
            kontor_was_open = (ui_state.overlay == anno::ui::InGameOverlay::KontorPanel);
        }
        if (ui_state.screen == anno::ui::AppScreen::InGame) {
            if (prev_own_city_init && game_hud.own_cities.size() > prev_own_city_count) {
                audio.play_kontor_sound();
                dismiss_founding_prompt_toasts();
            }
            prev_own_city_count = game_hud.own_cities.size();
            prev_own_city_init = true;
        }
        perf.mark(FramePerf::HudView);

        const bool in_game_he = (ui_state.screen == anno::ui::AppScreen::InGame && he_hud.ok);
        const anno::assets::Rgba* he_layer = nullptr;
        if (in_game_he) {
            // Track the camera at input speed. Only the HUD bitmap is coalesced during
            // a drag, with the final position flushed immediately on release.
            if (minimap_drag_dirty &&
                (!minimap_dragging || now_ms - he_hud.last_compose_ms >= 50)) {
                he_hud.mark_dirty();
                minimap_drag_dirty = false;
            }
#ifdef ANNO_VIEWER_GPU
            he_hud.gpu_stretch = use_gpu && gpu && gpu->frame;
#endif
            const bool cursor_on_hud =
                he_hud.hit_test(win_w, win_h, ui_state.graphics.ui_scale, mouse_x, mouse_y,
                                driver.is_paused(), &game_hud)
                    .chrome;
            const std::optional<anno::sim::TileXY> hover_tile =
                (!cursor_on_hud && hover_pick) ? std::optional<anno::sim::TileXY>{hover_pick->tile}
                                               : std::nullopt;
            // Review #12: resolve active field/house drag preview ONCE before HUD composition so
            // the bottom cost quote is same-frame accurate, invalidated on tile/owner/budget
            // mutations, cleared on gesture end, and redraws the HUD only when the quote changes.
            active_drag_cost.reset();
            frame_house_drag.reset();
            if (!(field_dragging && left_down && armed_build_type)) {
                field_drag_cache.clear();
            } else if (hover_tile) {
                const auto* w_dg = driver.world();
                const auto pay_city = driver.own_city_at_tile(field_drag_start);
                std::int64_t pay_gold = game_hud.gold;
                std::uint32_t pay_wood = game_hud.stock_wood;
                std::uint32_t pay_tools = game_hud.stock_tools;
                std::uint32_t pay_bricks = game_hud.stock_bricks;
                std::uint32_t pay_marble = game_hud.stock_marble;
                bool is_free = false;
                if (w_dg != nullptr) {
                    if (const auto* pl_dg = w_dg->players().find(driver.local_player())) {
                        pay_gold = pl_dg->money;
                        is_free = pl_dg->free_build || w_dg->rules().free_build_cheat;
                    }
                    if (pay_city && pay_city->island.v < w_dg->islands().size() &&
                        w_dg->islands()[pay_city->island.v].has_value()) {
                        if (const auto* cdg =
                                w_dg->islands()[pay_city->island.v]->city(pay_city->city)) {
                            auto stock_at = [&](std::size_t gid) -> std::uint32_t {
                                return gid < cdg->stock.stock.size() ? cdg->stock.stock[gid] : 0u;
                            };
                            pay_tools = stock_at(41u);
                            pay_wood = stock_at(42u);
                            pay_bricks = stock_at(43u);
                            pay_marble = stock_at(44u);
                        }
                    }
                }
                const std::uint64_t sg = driver.scene_generation();
                const std::uint64_t tg = driver.tile_mutation_generation();
                const bool overwrite = (SDL_GetModState() & SDL_KMOD_CTRL) != 0;
                if (!field_drag_cache.valid || field_drag_cache.type != *armed_build_type ||
                    field_drag_cache.start != field_drag_start ||
                    field_drag_cache.end != *hover_tile || field_drag_cache.rot != build_rot ||
                    field_drag_cache.scene_gen != sg || field_drag_cache.tile_gen != tg ||
                    field_drag_cache.pay_city != pay_city || field_drag_cache.gold != pay_gold ||
                    field_drag_cache.wood != pay_wood || field_drag_cache.tools != pay_tools ||
                    field_drag_cache.bricks != pay_bricks ||
                    field_drag_cache.marble != pay_marble ||
                    field_drag_cache.free_build != is_free ||
                    field_drag_cache.allow_overwrite != overwrite) {
                    field_drag_cache.type = *armed_build_type;
                    field_drag_cache.start = field_drag_start;
                    field_drag_cache.end = *hover_tile;
                    field_drag_cache.rot = build_rot;
                    field_drag_cache.scene_gen = sg;
                    field_drag_cache.tile_gen = tg;
                    field_drag_cache.pay_city = pay_city;
                    field_drag_cache.gold = pay_gold;
                    field_drag_cache.wood = pay_wood;
                    field_drag_cache.tools = pay_tools;
                    field_drag_cache.bricks = pay_bricks;
                    field_drag_cache.marble = pay_marble;
                    field_drag_cache.free_build = is_free;
                    field_drag_cache.allow_overwrite = overwrite;
                    field_drag_cache.result = driver.evaluate_field_rect_preview(
                        *armed_build_type, field_drag_start, *hover_tile, build_rot, 20u,
                        overwrite);
                    field_drag_cache.valid = true;
                }
                const auto& fr = field_drag_cache.result;
                if (!fr.valid_records.empty()) {
                    active_drag_cost = anno::app::ArmedCostPreview{
                        fr.total_gold, fr.total_tools, fr.total_wood, fr.total_bricks,
                        fr.total_marble};
                }
            } else if (house_dragging && left_down && armed_build_type && hover_tile) {
                frame_house_drag = driver.evaluate_house_drag_preview(
                    *armed_build_type, house_drag_start, *hover_tile, build_rot);
                if (!frame_house_drag->valid_records.empty()) {
                    active_drag_cost = anno::app::ArmedCostPreview{
                        frame_house_drag->total_gold, frame_house_drag->total_tools,
                        frame_house_drag->total_wood, frame_house_drag->total_bricks,
                        frame_house_drag->total_marble};
                }
            } else if (build_dragging && left_down && armed_build_type && hover_tile &&
                       driver.registry() != nullptr) {
                const auto bp_rd = driver.evaluate_build_preview(
                    *armed_build_type, build_drag_start, *hover_tile, build_rot, &road_deck);
                if (bp_rd.is_road && bp_rd.affordable_count > 0u) {
                    if (const auto ci = anno::app::ConstructionMenu::info_panel_content(
                            *armed_build_type, *driver.registry())) {
                        const std::uint32_t n = static_cast<std::uint32_t>(bp_rd.affordable_count);
                        active_drag_cost = anno::app::ArmedCostPreview{
                            ci->gold * n, ci->tools * n, ci->wood * n, ci->bricks * n,
                            ci->marble * n};
                    }
                }
            }
            const bool drag_cost_changed = (active_drag_cost != prev_drag_cost);
            prev_drag_cost = active_drag_cost;
            he_layer = he_hud.compose(
                win_w, win_h, ui_state.graphics.ui_scale, driver, base_scene.get(), cam_tx_d,
                cam_ty_d, zoom_group, zoom_scale, hover_tile, armed_build_type,
                anno::app::world_to_view_rot4(build_rot, cam_rot), demolish_armed,
                selected_building, driver.first_own_city(), now_ms, &game_hud,
                drag_cost_changed, ui_state.graphics.show_fps, cursor_on_hud,
                active_drag_cost);
            perf.add(FramePerf::HudMinimap, he_hud.last_minimap_ms);
            perf.add(FramePerf::HudDraw, he_hud.last_draw_ms);
            perf.add(FramePerf::HudScale, he_hud.last_scale_ms);
        }

        perf.mark(FramePerf::HudCompose);
        ui_state.prune_toasts(now_ms);
        // Check if any OPEN1503 floating modal / MP HUD pill / chat / toast needs compositing over HE HUD
        const bool has_floating_ui =
            !in_game_he || ui_state.overlay != anno::ui::InGameOverlay::None ||
            ui_state.in_game_chat_open || mp_hud.active ||
            !ui_state.toasts.empty() ||
            ui_state.story_open() || ui_state.result_open(game_hud);

        // HUD at its own unscaled size, stretched on GPU (he_hud.gpu_stretch), until a frame draws
        // floating UI / build outlines onto a copy (ensure_overlay_copied takes he_hud.full()).
        bool hud_small = in_game_he && he_layer != nullptr && he_layer == &he_hud.base_canvas &&
                         (static_cast<int>(he_layer->width) != win_w ||
                          static_cast<int>(he_layer->height) != win_h);
        const anno::assets::Rgba* base_overlay =
            (in_game_he && he_layer != nullptr &&
             (hud_small || (static_cast<int>(he_layer->width) == win_w &&
                            static_cast<int>(he_layer->height) == win_h)))
                ? he_layer
                : nullptr;
        std::uint64_t base_overlay_rev =
            (base_overlay != nullptr && he_hud.revision != 0) ? he_hud.revision : 0u;
        if (base_overlay_rev == 0) {
            ovl_cpu_rev = 0; // menus and the bare in-game overlay draw on ui_overlay untracked
        }
        std::vector<anno::render::Marker> markers; // drawn by the GPU, under the HUD
        bool overlay_copied = false;
        std::optional<std::pair<std::uint32_t, std::uint32_t>> overlay_rows;
        [[maybe_unused]] std::uint64_t scaled_delta_from = 0;
        // What is being placed or marked, in window pixels, for the buttons beside it.
        std::optional<anno::ui::Rect> tool_target;
        bool tool_able = true;
        const auto target_tool = [&](const auto& vr, const anno::app::OutlineProjection& proj,
                                     bool able) {
            double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
            for (const int c : {0, 1, 2, 3}) {
                const auto [px, py] = anno::app::project_corner(
                    proj, static_cast<double>(vr.x) + ((c & 1) != 0 ? static_cast<double>(vr.w) : 0.0),
                    static_cast<double>(vr.y) + ((c & 2) != 0 ? static_cast<double>(vr.h) : 0.0));
                x0 = std::min(x0, px);
                y0 = std::min(y0, py);
                x1 = std::max(x1, px);
                y1 = std::max(y1, py);
            }
            tool_target = anno::ui::Rect{static_cast<int>(x0), static_cast<int>(y0),
                                         static_cast<int>(x1 - x0), static_cast<int>(y1 - y0)};
            tool_able = able;
        };
        auto ensure_overlay_copied = [&]() {
            // Any additional writer invalidates the toast-only bounds.
            overlay_rows.reset();
            if (overlay_copied) {
                return;
            }
            if (base_overlay != nullptr) {
                // Only apply a delta if the previous CPU base still matches the scaler
                // and full() will advance it in this call. Resize and cache misses
                // fall back to a complete copy.
                const bool can_patch = hud_small && ovl_cpu_rev != 0 && ovl_cpu_scale != 0 &&
                                       ovl_cpu_scale == he_hud.scaler.resampled() &&
                                       he_hud.full_cached_rev != base_overlay_rev;
                if (hud_small) {
                    base_overlay = he_hud.full();
                    hud_small = false;
                }
                if (base_overlay_rev != 0 && (ovl_cpu_rev == base_overlay_rev || can_patch) &&
                    ui_overlay.pixels.size() == base_overlay->pixels.size()) {
                    const std::size_t row = static_cast<std::size_t>(ui_overlay.width) * 4;
                    const auto restore = [&](std::uint32_t y0, std::uint32_t y1) {
                        const auto off0 = static_cast<std::ptrdiff_t>(y0 * row);
                        const auto off1 = static_cast<std::ptrdiff_t>(y1 * row);
                        std::copy(base_overlay->pixels.begin() + off0,
                                  base_overlay->pixels.begin() + off1,
                                  ui_overlay.pixels.begin() + off0);
                    };
                    restore(ovl_cpu_y0, ovl_cpu_y1);
                    if (can_patch) {
                        for (const auto& [y0, y1] : he_hud.scaler.last_dirty_bands()) {
                            restore(y0, y1);
                        }
                        scaled_delta_from = ovl_cpu_rev;
                    }
                } else {
                    ui_overlay.pixels = base_overlay->pixels;
                }
                ovl_cpu_scale = base_overlay == &he_hud.base_canvas ? 0 : he_hud.scaler.resampled();
                ovl_cpu_rev = base_overlay_rev; // the rows drawn on are found after drawing
                ovl_cpu_y0 = ovl_cpu_y1 = 0;
            } else if (in_game_he) {
                std::fill(ui_overlay.pixels.begin(), ui_overlay.pixels.end(), 0);
            }
            overlay_copied = true;
        };

        anno::ui::UiRenderResult ui_res;
        const bool menu_only = ui_state.screen != anno::ui::AppScreen::InGame && !in_game_he;
        if (!menu_only) {
            menu_last_screen = anno::ui::AppScreen::InGame;
        }
        bool run_ui_pass = has_floating_ui;
        if (menu_only && has_floating_ui) {
            const bool menu_input =
                uin.mouse_down || uin.mouse_clicked || uin.right_clicked || uin.wheel_y != 0 ||
                !uin.text_chars.empty() || !uin.paste_text.empty() || uin.key_backspace ||
                uin.key_delete || uin.key_enter || uin.key_escape || uin.key_tab || uin.key_copy ||
                uin.key_cut || uin.key_select_all || uin.mouse_x != menu_last_mx ||
                uin.mouse_y != menu_last_my;
            const bool menu_state_dirty =
                menu_overlay_rev == 0 || ui_state.screen != menu_last_screen ||
                win_w != menu_last_w || win_h != menu_last_h || !ui_state.toasts.empty() ||
                ui_state.screen == anno::ui::AppScreen::MultiplayerLobby ||
                ui_state.screen == anno::ui::AppScreen::MultiplayerHome ||
                world_action.has_value();
            // Redraw animated menu shimmer at 20 Hz when idle so Main Menu / Setup avoid copying
            // and uploading 14.7-33.2 MB over PCIe every frame.
            const bool shimmer_due = (now_ms - menu_last_draw_ms) >= 50u;
            run_ui_pass = menu_input || menu_state_dirty || shimmer_due;
            if (!run_ui_pass) {
                ui_res.captures_mouse = true;
            }
        }
        bool floating_layer_active = false;
        if (run_ui_pass) {
            bool use_gpu_float_layer = false;
#ifdef ANNO_VIEWER_GPU
            use_gpu_float_layer = (gpu && gpu->frame && in_game_he && hud_small);
#endif
            anno::assets::Rgba* ui_target = &ui_overlay;
            if (use_gpu_float_layer) {
                const auto uw = static_cast<std::uint16_t>(win_w);
                const auto uh = static_cast<std::uint16_t>(win_h);
                if (ui_float_overlay.width != uw || ui_float_overlay.height != uh ||
                    ui_float_overlay.pixels.size() !=
                        static_cast<std::size_t>(win_w) * static_cast<std::size_t>(win_h) * 4u) {
                    ui_float_overlay.width = uw;
                    ui_float_overlay.height = uh;
                    ui_float_overlay.pixels.assign(
                        static_cast<std::size_t>(win_w) * static_cast<std::size_t>(win_h) * 4u, 0u);
                    flt_y0 = flt_y1 = flt_gpu_y0 = flt_gpu_y1 = 0u;
                    flt_gpu_hash = 0u;
                    flt_gpu_rev = 0u;
                } else if (flt_y0 < flt_y1) {
                    const std::size_t stride = static_cast<std::size_t>(win_w) * 4u;
                    const std::uint32_t cy1 = std::min(flt_y1, static_cast<std::uint32_t>(win_h));
                    if (flt_y0 < cy1) {
                        std::memset(ui_float_overlay.pixels.data() + flt_y0 * stride, 0,
                                    static_cast<std::size_t>(cy1 - flt_y0) * stride);
                    }
                    flt_y0 = flt_y1 = 0u;
                }
                ui_target = &ui_float_overlay;
            } else if (in_game_he) {
                ensure_overlay_copied();
            }
            anno::ui::UiIconProvider icon_prov{};
            const anno::ui::UiIconProvider* icon_prov_ptr = nullptr;
            if (he_hud.ok && he_hud.tex_cache.has_value()) {
                icon_prov.ctx = &he_hud;
                icon_prov.good_icon = [](void* p, anno::sim::GoodsId gid) -> const anno::assets::Rgba* {
                    auto* h = static_cast<HeHudShell*>(p);
                    if (!h->tex_cache.has_value()) {
                        return nullptr;
                    }
                    if (const auto tid = anno::app::goods_icon_tex_id(gid)) {
                        return h->tex_cache->decode("toolgfx/fenster.tex", *tid);
                    }
                    if (gid >= 76u && gid <= 89u) {
                        return h->tex_cache->decode("toolgfx/fenster.tex",
                                                    771 + static_cast<int>(gid - 76u));
                    }
                    return nullptr;
                };
                icon_prov.building_icon =
                    [](void* p, anno::sim::TypeId btid) -> const anno::assets::Rgba* {
                    auto* h = static_cast<HeHudShell*>(p);
                    if (!h->tex_cache.has_value()) {
                        return nullptr;
                    }
                    for (const auto& cell : h->construction.cells) {
                        if (cell.id != btid.v) {
                            continue;
                        }
                        for (const auto& cat : h->construction.categories) {
                            if (cat.name == cell.category && cat.thumb_tex > 0) {
                                const int idx = cat.thumb_tex + 3 * (cell.row * 4 + cell.col);
                                return h->tex_cache->decode("toolgfx/fenster.tex", idx);
                            }
                        }
                    }
                    return nullptr;
                };
                icon_prov.ship_icon = [](void* p) -> const anno::assets::Rgba* {
                    auto* h = static_cast<HeHudShell*>(p);
                    return h->tex_cache.has_value()
                               ? h->tex_cache->decode("toolgfx/fenster.tex", 1422)
                               : nullptr;
                };
                icon_prov_ptr = &icon_prov;
            }
            ui_res = anno::ui::render_and_handle_ui(*ui_target, ui_state, game_hud, mp_hud, uin,
                                                    now_ms, icon_prov_ptr);
            const auto drawn_band = ui_res.changed_rows ? ui_res.changed_rows : ui_res.drawn_rows;
            if (use_gpu_float_layer) {
                if (drawn_band) {
                    flt_y0 = std::min(drawn_band->first, static_cast<std::uint32_t>(win_h));
                    flt_y1 = std::min(drawn_band->second, static_cast<std::uint32_t>(win_h));
                } else if (ui_res.any_drawn) {
                    flt_y0 = 0u;
                    flt_y1 = static_cast<std::uint32_t>(win_h);
                }
                floating_layer_active = (flt_y0 < flt_y1);
            } else {
                overlay_rows = drawn_band;
            }
            if (menu_only) {
                ++menu_overlay_rev;
                menu_last_draw_ms = now_ms;
                menu_last_screen = ui_state.screen;
                menu_last_w = win_w;
                menu_last_h = win_h;
                menu_last_mx = uin.mouse_x;
                menu_last_my = uin.mouse_y;
            }
            if (ui_state.kontor_pos_dirty && ui_state.kontor_norm_pos.has_value()) {
                ui_state.kontor_pos_dirty = false;
                (void)anno::app::save_profile_value(
                    driver.saves_dir(), "kontor_pos",
                    anno::app::format_normalized_panel_pos(ui_state.kontor_norm_pos->first,
                                                           ui_state.kontor_norm_pos->second));
            }
        }
        prev_ui_captures_mouse = ui_res.captures_mouse;
#ifdef __ANDROID__
        {
            // The on-screen keyboard follows the focused text field; tapping it again reopens it.
            const bool typing =
                ui_state.save_name_focused || ui_state.mp_name_focused ||
                ui_state.main_name_focused || ui_state.startup_name_focused ||
                ui_state.mp_lobby_name_focused || ui_state.mp_ip_focused ||
                ui_state.mp_chat_focused || ui_state.in_game_chat_open ||
                he_hud.sel_state.rename_active || he_hud.sel_state.trade_draft.price_input_active;
            // Closing for another field takes Android a moment; SDL opens nothing before that.
            static std::uint64_t reopen_by_ms = 0;
            const bool closing = now_ms < reopen_by_ms && SDL_ScreenKeyboardShown(window);
            // Nor is a place known while the picture changes to another resolution.
            static std::uint64_t sized_ms = now_ms;
            static int sized_w = 0, sized_h = 0;
            if (sized_w != win_w || sized_h != win_h ||
                ui_state.graphics.render_percent != render_percent_sent) {
                sized_ms = now_ms;
                sized_w = win_w;
                sized_h = win_h;
            }
            const bool settled = now_ms - sized_ms >= 400;
            if (typing && settled && !closing && (!SDL_TextInputActive(window) || uin.mouse_clicked)) {
                // Android moves the picture up until this place is above the keyboard. The side
                // panel's fields are where the finger has just been.
                const anno::ui::Rect at = ui_res.typing_at.value_or(
                    anno::ui::Rect{mouse_x - 1, mouse_y - win_h / 40, 2, win_h / 20});
                const auto screen = [](int v) {
                    return static_cast<int>(std::lround(static_cast<float>(v) / g_render_share));
                };
                const SDL_Rect area{screen(at.x), screen(at.y), screen(at.w), screen(at.h)};
                SDL_Rect before{};
                (void)SDL_GetTextInputArea(window, &before, nullptr);
                (void)SDL_SetTextInputArea(window, &area, 0);
                if (SDL_ScreenKeyboardShown(window) && !SDL_RectsEqual(&before, &area)) {
                    SDL_StopTextInput(window); // another field: SDL only tells Android on opening
                    reopen_by_ms = now_ms + 1000;
                } else {
                    SDL_StartTextInput(window);
                }
            } else if (!typing && SDL_TextInputActive(window)) {
                SDL_StopTextInput(window);
            }
            const int percent = ui_state.graphics.render_percent;
            if (percent != render_percent_sent && SDL_SendAndroidMessage(0x8002, percent)) {
                render_percent_sent = percent; // the window then changes size
            }
            // With a frame limit, a display rate it fits into: Android otherwise changes the rate
            // with every touch, and the pictures come unevenly. 30 is every second one of 60.
            const int fps = ui_state.graphics.fps_limit;
            const int refresh = fps > 0 && 60 % fps == 0 ? 60 : fps;
            if (refresh != refresh_sent && SDL_SendAndroidMessage(0x8004, refresh)) {
                refresh_sent = refresh;
            }
        }
#endif
        if (static anno::ui::UiLanguage language_shown = language_at_start;
            ui_state.language != language_shown) { // the button in the options
            language_shown = ui_state.language;
            (void)anno::app::save_profile_value(
                driver.saves_dir(), "language",
                language_shown == anno::ui::UiLanguage::German ? "de" : "en");
            he_hud.mark_dirty();
        }
        if (ui_res.stats_jump_tile.has_value()) {
            center_camera_on_tile(ui_res.stats_jump_tile->x, ui_res.stats_jump_tile->y);
            if (ui_res.stats_jump_building.has_value()) {
                selected_building = *ui_res.stats_jump_building;
                selected_ship.reset();
                selected_units.clear();
                he_hud.construction_open = false;
                he_hud.placement_open = false;
                he_hud.mark_dirty();
            }
            audio.play_ui_click();
        }
        perf.mark(FramePerf::Ui);

        auto reset_world_interaction = [&]() {
            selected_ship.reset();
            selected_units.clear();
            selected_building.reset();
            disarm_tools();
            ui_state.build_drawer_open = false;
            ui_state.match_result_dismissed = false;
            ui_state.mission_texts.clear();
            prev_own_city_init = false;
            prev_own_city_count = 0;
        };
        // Any Step-4 world replacement rebuilds Scene & GpuFrame; refresh base_scene/scene/figs on
        // the same frame so Step 6 never renders NEW_SCENE chunks against OLD_SCENE.frame_table.
        auto on_world_replaced = [&](bool center_cam) {
            reset_world_interaction();
            sync_scene_renderer(center_cam);
            base_scene = driver.scene();
            scene = resolve_render_scene(base_scene);
            frame_start_rot = cam_rot;
            figs.clear();
            frame_pf.reset();
            hover_pick.reset();
            if (const auto* nw = driver.world()) {
                ui_state.graphics.any_side_road_access = nw->any_side_road_access();
            }
        };

        // Loading a world stops everything for seconds: first the message about it is shown.
        const bool world_due = world_action && --world_action_frames < 0;
        if (world_due) {
            ui_res.actions.push_back(std::move(*world_action));
            world_action.reset();
        }

        // 4. Execute OPEN1503 UI Actions (Main Menu, Modals, Ship Panel, Kontor, Settings)
        for (const auto& act : ui_res.actions) {
            // Sliders emit an action for each changed frame of the same gesture.
            if (!std::holds_alternative<anno::ui::ActApplyAudio>(act) &&
                !std::holds_alternative<anno::ui::ActApplyGraphics>(act)) {
                audio.play_ui_click();
            }
            const bool loads_world = std::holds_alternative<anno::ui::ActStartEndless>(act) ||
                                     std::holds_alternative<anno::ui::ActStartScenario>(act) ||
                                     std::holds_alternative<anno::ui::ActLoadSave>(act) ||
                                     std::holds_alternative<anno::ui::ActQuickLoad>(act);
            if (loads_world && !(world_due && &act == &ui_res.actions.back())) {
                if (world_due || world_action) {
                    continue; // one is on its way
                }
                world_action = act;
                world_action_frames = 3;
#ifdef __ANDROID__
                loading_shown = SDL_SendAndroidMessage(0x8003, anno::ui::is_german() ? 2 : 1);
#endif
                if (!loading_shown || std::holds_alternative<anno::ui::ActStartEndless>(act)) {
                    const bool creates = std::holds_alternative<anno::ui::ActStartEndless>(act);
                    ui_state.push_toast(
                        anno::ui::is_german()
                            ? (creates ? "Die Inselwelt entsteht. Einen Augenblick bitte..."
                                       : "Das Spiel wird geladen. Einen Augenblick bitte...")
                            : (creates ? "Creating the archipelago. One moment please..."
                                       : "Loading the game. One moment please..."),
                        now_ms);
                }
                continue;
            }
            if (const auto* act_endless = std::get_if<anno::ui::ActStartEndless>(&act)) {
                auto r = driver.start_endless(act_endless->params, true);
                std::erase_if(ui_state.toasts, [](const anno::ui::ToastNotice& t) {
                    return t.text.rfind("Creating the archipelago", 0) == 0 ||
                           t.text.rfind("Die Inselwelt entsteht", 0) == 0;
                });
                if (r) {
                    ui_state.screen = anno::ui::AppScreen::InGame;
                    ui_state.overlay = anno::ui::InGameOverlay::None;
                    audio.set_music_mood(anno::audio::MusicMood::Normal);
                    on_world_replaced(true);
                    ui_state.push_toast(
                        anno::ui::is_german()
                            ? "Inselwelt generiert! W\xC3\xA4hlt Euer Flaggschiff zum Siedeln."
                            : "Archipelago generated! Select your flagship to settle.",
                        now_ms_fn());
                } else {
                    ui_state.push_toast(
                        std::string(anno::ui::is_german() ? "Generierung fehlgeschlagen: "
                                                          : "Generation failed: ") +
                            r.error(),
                        now_ms_fn(), true);
                }
            } else if (const auto* act_scen = std::get_if<anno::ui::ActStartScenario>(&act)) {
                auto r = driver.start_scenario(act_scen->file, act_scen->enhanced_rules, true,
                                               false, 0u, act_scen->ai_mode, act_scen->ai_subsidy,
                                               ui_state.graphics.any_side_road_access,
                                               act_scen->allow_golondrina,
                                               act_scen->wildlife_density);
                if (r) {
                    ui_state.screen = anno::ui::AppScreen::InGame;
                    ui_state.overlay = anno::ui::InGameOverlay::None;
                    audio.set_music_mood(anno::audio::MusicMood::Normal);
                    on_world_replaced(true);
                } else {
                    ui_state.push_toast(
                        std::string(anno::ui::is_german() ? "Szenario laden fehlgeschlagen: "
                                                          : "Scenario load failed: ") +
                            r.error(),
                        now_ms, true);
                }
            } else if (const auto* act_load = std::get_if<anno::ui::ActLoadSave>(&act)) {
                load_mark(nullptr);
                auto r = driver.load_save_file(act_load->file, true);
                load_mark("save and scene");
                if (r) {
                    ui_state.screen = anno::ui::AppScreen::InGame;
                    ui_state.overlay = anno::ui::InGameOverlay::None;
                    audio.set_music_mood(anno::audio::MusicMood::Normal);
                    on_world_replaced(true);
                    ui_state.push_toast(
                        std::string(anno::ui::is_german() ? "Spielstand geladen: "
                                                          : "Loaded save: ") +
                            act_load->file.stem().string(),
                        now_ms);
                } else {
                    const bool version_mismatch =
                        r.error().find("seam names differ") != std::string::npos ||
                        r.error().find("version") != std::string::npos ||
                        r.error().find("digest") != std::string::npos;
                    const std::string msg =
                        anno::ui::is_german()
                            ? (version_mismatch
                                   ? "Spielstand stammt aus einer inkompatiblen Version."
                                   : "Laden fehlgeschlagen: " + r.error())
                            : (version_mismatch
                                   ? "Save file is from an incompatible version."
                                   : "Load failed: " + r.error());
                    ui_state.push_toast(msg, now_ms, true);
                }
            } else if (const auto* act_save = std::get_if<anno::ui::ActSaveGame>(&act)) {
                auto r = driver.save_game_file(act_save->slot_name);
                if (r) {
                    refresh_saves();
                    ui_state.save_name_input =
                        next_save_slot_name(act_save->slot_name, ui_state.saves);
                    ui_state.save_name_focused = false;
                    ui_state.push_toast(
                        std::string(anno::ui::is_german() ? "Gespeichert -> " : "Saved -> ") +
                            r.value().filename().string(),
                        now_ms);
                } else {
                    ui_state.push_toast(
                        std::string(anno::ui::is_german() ? "Speichern fehlgeschlagen: "
                                                          : "Save failed: ") +
                            r.error(),
                        now_ms, true);
                }
            } else if (std::holds_alternative<anno::ui::ActQuickSave>(act)) {
                if (auto r = driver.save_game_file("QuickSave"); r.ok()) {
                    refresh_saves();
                    ui_state.push_toast(
                        anno::ui::is_german() ? "Schnell gespeichert!" : "Quick Saved!", now_ms);
                }
            } else if (std::holds_alternative<anno::ui::ActQuickLoad>(act)) {
                if (auto r = driver.load_save_file(driver.saves_dir() / "QuickSave.o153save", true);
                    r.ok()) {
                    ui_state.overlay = anno::ui::InGameOverlay::None;
                    on_world_replaced(true);
                    ui_state.push_toast(
                        anno::ui::is_german() ? "Schnellspielstand geladen!" : "Quick Loaded!",
                        now_ms);
                } else {
                    ui_state.push_toast(
                        std::string(anno::ui::is_german() ? "Schnellladen fehlgeschlagen: "
                                                          : "Quick Load failed: ") +
                            r.error(),
                        now_ms, true);
                }
            } else if (const auto* act_host = std::get_if<anno::ui::ActHostMp>(&act)) {
                auto r = driver.host_multiplayer(act_host->port, act_host->player_name,
                                                 act_host->config, true, true);
                if (r) {
                    ui_state.screen = anno::ui::AppScreen::MultiplayerLobby;
                } else {
                    ui_state.push_toast("Host failed: " + r.error(), now_ms, true);
                }
            } else if (const auto* act_join = std::get_if<anno::ui::ActJoinMp>(&act)) {
                auto r = driver.join_multiplayer(act_join->host_ip, act_join->port,
                                                 act_join->player_name, true);
                if (!r) {
                    ui_state.push_toast("Join failed: " + r.error(), now_ms, true);
                }
            } else if (std::holds_alternative<anno::ui::ActRefreshLan>(act)) {
                if (auto* lb = driver.lan_browser()) {
                    lb->clear();
                    lb->send_probe(now_ms);
                }
            } else if (std::holds_alternative<anno::ui::ActLeaveMp>(act)) {
                driver.leave_multiplayer();
            } else if (const auto* act_ready = std::get_if<anno::ui::ActLobbyReady>(&act)) {
                if (auto* mp = driver.mp_session()) {
                    mp->set_local_ready(act_ready->ready);
                }
            } else if (const auto* act_col = std::get_if<anno::ui::ActLobbyColour>(&act)) {
                if (auto* mp = driver.mp_session()) {
                    mp->set_local_colour(act_col->colour);
                }
            } else if (const auto* act_sk = std::get_if<anno::ui::ActLobbySeatKind>(&act)) {
                if (auto* mp = driver.mp_session()) {
                    mp->set_seat_kind(act_sk->seat, act_sk->kind);
                }
            } else if (const auto* act_cfg = std::get_if<anno::ui::ActLobbyConfig>(&act)) {
                if (auto* mp = driver.mp_session()) {
                    mp->update_config(act_cfg->config);
                }
            } else if (const auto* act_lname = std::get_if<anno::ui::ActLobbyName>(&act)) {
                if (auto* mp = driver.mp_session()) {
                    mp->set_local_name(act_lname->name);
                }
            } else if (const auto* act_pname = std::get_if<anno::ui::ActSetPlayerName>(&act)) {
                const std::string clean = anno::app::sanitize_profile_name(act_pname->name);
                if (!clean.empty()) {
                    (void)anno::app::save_player_name(driver.saves_dir(), clean);
                }
            } else if (const auto* act_copy = std::get_if<anno::ui::ActCopyClipboard>(&act)) {
                if (!act_copy->text.empty() && SDL_SetClipboardText(act_copy->text.c_str())) {
                    ui_state.push_toast(
                        (anno::ui::is_german() ? "Kopiert: " : "Copied: ") + act_copy->text,
                        now_ms, false, 2500);
                }
            } else if (std::holds_alternative<anno::ui::ActPasteIp>(act)) {
                if (char* clip = SDL_GetClipboardText()) {
                    anno::ui::split_ip_and_port(clip, ui_state.mp_join_ip, ui_state.mp_port_str);
                    SDL_free(clip);
                    ui_state.mp_ip_focused = true;
                    ui_state.text_select_all = false;
                }
            } else if (std::holds_alternative<anno::ui::ActLobbyStart>(act)) {
                if (auto* mp = driver.mp_session()) {
                    if (auto r = mp->start_game(); !r) {
                        ui_state.push_toast(r.error(), now_ms, true);
                    }
                }
            } else if (const auto* act_chat = std::get_if<anno::ui::ActSendChat>(&act)) {
                if (auto* mp = driver.mp_session()) {
                    mp->send_chat(act_chat->text);
                }
            } else if (const auto* act_pause = std::get_if<anno::ui::ActSetPause>(&act)) {
                driver.set_paused(act_pause->paused);
                he_hud.mark_dirty();
            } else if (const auto* act_spd = std::get_if<anno::ui::ActSetSpeed>(&act)) {
                driver.set_speed(act_spd->percent);
            } else if (const auto* act_gfx = std::get_if<anno::ui::ActApplyGraphics>(&act)) {
                const bool fullscreen = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
                if (act_gfx->settings.fullscreen != fullscreen &&
                    SDL_SetWindowFullscreen(window, act_gfx->settings.fullscreen)) {
                    (void)anno::app::save_profile_value(driver.saves_dir(), "fullscreen",
                                                        act_gfx->settings.fullscreen ? "1" : "0");
                }
                (void)anno::app::save_profile_value(driver.saves_dir(), "fps_limit",
                                                    std::to_string(act_gfx->settings.fps_limit));
                (void)anno::app::save_profile_value(
                    driver.saves_dir(), "render_percent",
                    std::to_string(act_gfx->settings.render_percent));
                (void)anno::app::save_profile_value(driver.saves_dir(), "wave_simulation",
                                                    act_gfx->settings.wave_simulation ? "1" : "0");
                (void)anno::app::save_profile_value(
                    driver.saves_dir(), "enhanced_water",
                    act_gfx->settings.water_style == anno::render::WaterStyle::Enhanced ? "1" : "0");
                (void)anno::app::save_profile_value(driver.saves_dir(), "show_fps",
                                                    act_gfx->settings.show_fps ? "1" : "0");
                (void)anno::app::save_profile_value(driver.saves_dir(), "battery_saver",
                                                    act_gfx->settings.battery_saver ? "1" : "0");
                (void)anno::app::save_profile_value(driver.saves_dir(), "vibration",
                                                    act_gfx->settings.vibration ? "1" : "0");
                (void)anno::app::save_profile_value(driver.saves_dir(), "log_gpu_times",
                                                    act_gfx->settings.log_gpu_times ? "1" : "0");
                (void)anno::app::save_profile_value(
                    driver.saves_dir(), "show_road_markers",
                    act_gfx->settings.show_road_markers ? "1" : "0");
                {
                    char us_buf[16];
                    std::snprintf(us_buf, sizeof(us_buf), "%.2f",
                                  std::clamp(act_gfx->settings.ui_scale, 1.0f, kMaxUiScale));
                    (void)anno::app::save_profile_value(driver.saves_dir(), "ui_scale", us_buf);
                }
                (void)anno::app::save_profile_value(
                    driver.saves_dir(), "any_side_road_access",
                    act_gfx->settings.any_side_road_access ? "1" : "0");
                ui_state.endless_params.any_side_road_access =
                    act_gfx->settings.any_side_road_access;
                // Wildlife density can only be configured outside an active game.
                if (ui_state.screen != anno::ui::AppScreen::InGame) {
                    const std::uint8_t clamped_wl = std::min<std::uint8_t>(
                        act_gfx->settings.wildlife_density, anno::sim::kWildlifeDensityMax);
                    ui_state.graphics.wildlife_density = clamped_wl;
                    ui_state.endless_params.wildlife_density = clamped_wl;
                    (void)anno::app::save_profile_value(
                        driver.saves_dir(), "wildlife_density",
                        std::to_string(static_cast<unsigned>(clamped_wl)));
                }
                if (const auto* live_w = driver.world();
                    live_w != nullptr &&
                    live_w->any_side_road_access() != act_gfx->settings.any_side_road_access) {
                    const bool can_change_rule =
                        !driver.is_multiplayer() ||
                        (driver.mp_session() != nullptr && driver.mp_session()->is_host());
                    if (can_change_rule) {
                        driver.submit_command(anno::sim::make_set_road_access_cmd(
                            act_gfx->settings.any_side_road_access));
                    } else {
                        ui_state.graphics.any_side_road_access = live_w->any_side_road_access();
                        ui_state.push_toast(
                            anno::ui::is_german()
                                ? "Nur der Host kann diese Spielregel in einer MP-Partie \xC3\xA4ndern."
                                : "Only the host can change this match rule during multiplayer.",
                            now_ms, true);
                    }
                }
                if (figures.set_ragdolls(act_gfx->settings.ragdolls, act_gfx->settings.blood)) {
                    (void)anno::app::save_profile_value(driver.saves_dir(), "ragdolls",
                                                        act_gfx->settings.ragdolls ? "1" : "0");
                    (void)anno::app::save_profile_value(driver.saves_dir(), "blood",
                                                        act_gfx->settings.blood ? "1" : "0");
                }
                he_hud.mark_dirty();
                const auto rf_mode = act_gfx->settings.river_flow
                                         ? anno::render::RiverFlowMode::Flow
                                         : anno::render::RiverFlowMode::Legacy;
                if (frames) {
                    frames->river_flow = rf_mode;
                }
                for (auto& rf : rot_frames) {
                    if (rf) {
                        rf->river_flow = rf_mode;
                    }
                }
#ifdef ANNO_VIEWER_GPU
                // Changing presentation speed must retain all resident terrain and wave state.
                if (gpu && gpu->wave_simulation != act_gfx->settings.wave_simulation) {
                    gpu->recreate_frame(act_gfx->settings);
                    if (gpu->frame) {
                        gpu->frame->switch_rotation_slot(cam_rot & 3u);
                    }
                }
#endif
            } else if (const auto* act_aud = std::get_if<anno::ui::ActApplyAudio>(&act)) {
                audio.set_settings(anno::app::with_focus(
                    anno::app::mixer_settings(act_aud->settings,
                                              opt.interactive_smoke_dir.has_value()),
                    static_cast<anno::app::AudioFocus>(audio_focus)));
                audio_profile_dirty = true;
            } else if (const auto* act_cmd = std::get_if<anno::ui::ActSimCommand>(&act)) {
                if (const auto* raw = std::get_if<anno::sim::LegacyRawCmd>(&act_cmd->body)) {
                    if (raw->type == anno::sim::kWireBuildShip) {
                        audio.play_shipyard_sound();
                    }
                } else if (std::holds_alternative<anno::sim::DemolishCmd>(act_cmd->body)) {
                    audio.play_demolish_sound();
                    selected_building.reset();
                } else if (std::holds_alternative<anno::sim::LoadCmd>(act_cmd->body) ||
                           std::holds_alternative<anno::sim::UnloadCmd>(act_cmd->body) ||
                           std::holds_alternative<anno::sim::SetTradeSlotCmd>(act_cmd->body)) {
                    audio.play_trade_sound();
                }
                driver.submit_command(act_cmd->body);
                he_hud.mark_dirty();
            } else if (const auto* act_found = std::get_if<anno::ui::ActArmFounding>(&act)) {
                founding_armed_ship = act_found->ship;
                armed_build_type.reset();
                demolish_armed = false;
                build_dragging = false;
                field_dragging = false;
                house_dragging = false;
                he_hud.placement_open = false;
                he_hud.mark_dirty();
                ui_state.push_toast(
                    anno::ui::is_german()
                        ? "Klicken Sie auf eine K\xC3\xBCstenstelle nahe Ihrem Flaggschiff, um ein Kontor zu gr\xC3\xBCnden!"
                        : "Click a coastal beach tile near your flagship to found Kontor!",
                    now_ms);
            } else if (const auto* act_build = std::get_if<anno::ui::ActArmBuild>(&act)) {
                armed_build_type = act_build->type;
                demolish_armed = false;
                founding_armed_ship.reset();
                build_dragging = false;
                field_dragging = false;
                house_dragging = false;
                he_hud.mark_dirty();
            } else if (std::holds_alternative<anno::ui::ActCancelTool>(act)) {
                disarm_tools();
            } else if (std::holds_alternative<anno::ui::ActToggleDemolish>(act)) {
                demolish_armed = !demolish_armed;
                if (demolish_armed) {
                    armed_build_type.reset();
                    founding_armed_ship.reset();
                    build_dragging = false;
                    field_dragging = false;
                    house_dragging = false;
                    he_hud.placement_open = false;
                }
                he_hud.mark_dirty();
            } else if (const auto* act_mm = std::get_if<anno::ui::ActMinimapPan>(&act)) {
                center_camera_on_tile(act_mm->tx, act_mm->ty);
            } else if (const auto* act_zm = std::get_if<anno::ui::ActZoomStep>(&act)) {
                step_zoom(act_zm->delta);
            } else if (std::holds_alternative<anno::ui::ActJumpToShip>(act)) {
                if (game_hud.flagship_tile) {
                    center_camera_on_tile(game_hud.flagship_tile->x, game_hud.flagship_tile->y);
                }
            } else if (const auto* act_jc = std::get_if<anno::ui::ActJumpToCity>(&act)) {
                if (!game_hud.own_cities.empty()) {
                    const std::size_t idx =
                        std::min(act_jc->city_idx, game_hud.own_cities.size() - 1);
                    ui_state.selected_city_idx = idx;
                    center_camera_on_tile(game_hud.own_cities[idx].center_x,
                                          game_hud.own_cities[idx].center_y);
                }
            } else if (const auto* act_af = std::get_if<anno::ui::ActToggleAutoFreight>(&act)) {
                driver.toggle_auto_freight(act_af->ship);
                ui_state.push_toast("Toggled automated shuttle route for vessel.", now_ms);
            } else if (const auto* act_rot = std::get_if<anno::ui::ActRotateCamera>(&act)) {
                request_rotate(act_rot->delta);
            } else if (std::holds_alternative<anno::ui::ActReturnToMainMenu>(act)) {
                cam_rot = 0;
                clear_rot_cache();
                driver.leave_multiplayer();
                driver.stop_world();
                frames.reset();
                reset_world_interaction();
                base_scene.reset();
                scene.reset();
                figs.clear();
                frame_pf.reset();
                hover_pick.reset();
                he_hud.reset_for_new_world();
                waypoint_queues.clear();
                waypoint_dispatch_ms.clear();
                audio.clear_speech_queue();
                figures.clear_ambient_cache();
                ui_state.overlay = anno::ui::InGameOverlay::None;
                ui_state.screen = anno::ui::AppScreen::MainMenu;
                refresh_saves();
                audio.set_music_mood(anno::audio::MusicMood::Menu);
            } else if (std::holds_alternative<anno::ui::ActQuit>(act)) {
                running = false;
            }
        }

        if (audio_profile_dirty && !left_down) {
            store_mix();
        }

        // 5. Route 1:1 HE In-Game HUD Clicks + Elevation-Accurate World Clicks & Real Ghosts
        std::vector<anno::render::SpriteDraw> ghost_sprites;
        std::optional<std::size_t> ghost_patch_island;
        std::vector<anno::app::Cover> ghost_covers;
        auto add_ghost_cover = [&](const anno::render::Scene& sc, std::uint32_t type_id,
                                   std::int32_t wx, std::int32_t wy, std::uint8_t rot,
                                   int tree_margin = 0, bool replace_any = false) {
            for (std::size_t k = 0; k < sc.islands.size(); ++k) {
                const auto& isl = sc.islands[k];
                if (wx >= isl.x && wy >= isl.y &&
                    wx < isl.x + static_cast<std::int32_t>(isl.width) &&
                    wy < isl.y + static_cast<std::int32_t>(isl.height)) {
                    if (!ghost_patch_island) {
                        ghost_patch_island = k;
                    }
                    if (*ghost_patch_island == k) {
                        if (auto c = anno::app::cover_of(
                                sc.anlagen, type_id, static_cast<std::int64_t>(wx) - isl.x,
                                static_cast<std::int64_t>(wy) - isl.y, rot)) {
                            c->trees_only = false;
                            c->replace_any = replace_any;
                            ghost_covers.push_back(*c);
                            if (tree_margin > 0) {
                                anno::app::Cover m = *c;
                                m.x0 = std::max<std::int64_t>(0, m.x0 - tree_margin);
                                m.y0 = std::max<std::int64_t>(0, m.y0 - tree_margin);
                                m.x1 = std::min<std::int64_t>(isl.width, m.x1 + tree_margin);
                                m.y1 = std::min<std::int64_t>(isl.height, m.y1 + tree_margin);
                                m.trees_only = true;
                                m.replace_any = false;
                                ghost_covers.push_back(m);
                            }
                        }
                    }
                    break;
                }
            }
        };
        auto add_tree_hide_cover = [&](const anno::render::Scene& sc, std::int32_t vx0,
                                       std::int32_t vy0, std::int32_t vw, std::int32_t vh,
                                       int margin) {
            if (margin < 0 || vw <= 0 || vh <= 0) {
                return;
            }
            const std::int32_t cx = vx0 + vw / 2;
            const std::int32_t cy = vy0 + vh / 2;
            for (std::size_t k = 0; k < sc.islands.size(); ++k) {
                const auto& isl = sc.islands[k];
                if (cx >= isl.x && cy >= isl.y &&
                    cx < isl.x + static_cast<std::int32_t>(isl.width) &&
                    cy < isl.y + static_cast<std::int32_t>(isl.height)) {
                    if (!ghost_patch_island) {
                        ghost_patch_island = k;
                    }
                    if (*ghost_patch_island == k) {
                        anno::app::Cover m;
                        m.x0 = std::max<std::int64_t>(0, static_cast<std::int64_t>(vx0) - isl.x - margin);
                        m.y0 = std::max<std::int64_t>(0, static_cast<std::int64_t>(vy0) - isl.y - margin);
                        m.x1 = std::min<std::int64_t>(
                            isl.width, static_cast<std::int64_t>(vx0) + vw - isl.x + margin);
                        m.y1 = std::min<std::int64_t>(
                            isl.height, static_cast<std::int64_t>(vy0) + vh - isl.y + margin);
                        if (m.x1 > m.x0 && m.y1 > m.y0) {
                            m.trees_only = true;
                            m.replace_any = false;
                            ghost_covers.push_back(m);
                        }
                    }
                    break;
                }
            }
        };
        auto add_demolish_cover = [&](const anno::render::Scene& sc, std::int32_t x0,
                                      std::int32_t y0, std::uint32_t rw, std::uint32_t rh) {
            for (std::size_t k = 0; k < sc.islands.size(); ++k) {
                const auto& isl = sc.islands[k];
                const std::int64_t ix0 = std::max<std::int64_t>(0, std::int64_t{x0} - isl.x);
                const std::int64_t iy0 = std::max<std::int64_t>(0, std::int64_t{y0} - isl.y);
                const std::int64_t ix1 = std::min<std::int64_t>(
                    isl.width, std::int64_t{x0} + rw - isl.x);
                const std::int64_t iy1 = std::min<std::int64_t>(
                    isl.height, std::int64_t{y0} + rh - isl.y);
                if (ix1 <= ix0 || iy1 <= iy0) {
                    continue;
                }
                if (!ghost_patch_island) {
                    ghost_patch_island = k;
                }
                if (*ghost_patch_island == k) {
                    ghost_covers.push_back(anno::app::demolition_preview_cover(ix0, iy0, ix1, iy1));
                }
                break;
            }
        };
        anno::render::RangeOverlaySpec range_overlay;
        std::vector<anno::render::gpu::WaterHighlightTile> gpu_water_highlights;
        const bool active_left_drag =
            left_down && (build_dragging || field_dragging || house_dragging || demolish_dragging);
        const bool actively_panning =
            ((right_dragging && drag_total_px >= 4) || kb_panning) && !active_left_drag;
        if (ui_state.screen == anno::ui::AppScreen::InGame && scene && frame_pf) {
            const anno::app::PointerFrame& pf = *frame_pf;
            const auto hover_hit =
                he_hud.ok
                    ? he_hud.hit_test(win_w, win_h, ui_state.graphics.ui_scale, mouse_x, mouse_y,
                                      driver.is_paused(), &game_hud)
                    : anno::app::UiHit{};
            bool hover_on_hud_seam = false;
            if (he_hud.ok && !hover_hit.chrome) {
                const auto ht_tr = he_hud.transform(win_w, win_h, ui_state.graphics.ui_scale);
                if (const auto hu = ht_tr.to_ui(mouse_x, mouse_y)) {
                    const bool on_right_panel = hu->first >= ht_tr.ui_w - 247;
                    const bool on_tab_strip =
                        (he_hud.construction_open || he_hud.is_info_view() ||
                         ((game_hud.selected_building || game_hud.selected_ship) &&
                          !he_hud.construction_open)) &&
                        hu->first >= ht_tr.ui_w - 265 && hu->second >= 300 && hu->second < 674;
                    const auto& row = he_hud.row;
                    const bool on_top_pills =
                        hu->second >= row.stats.y && hu->second < row.stats.bottom() &&
                        hu->first >= row.stats.x && hu->first < row.pause.right();
                    hover_on_hud_seam = on_right_panel || on_tab_strip || on_top_pills;
                }
            }
            const bool pointer_on_ui = ui_res.captures_mouse || hover_hit.chrome ||
                                       hover_on_hud_seam || is_modal_overlay(ui_state.overlay);
            update_tool_cursor(demolish_armed && !pointer_on_ui && !driver.is_paused());
            if (ui_res.captures_mouse || is_modal_overlay(ui_state.overlay) || driver.is_paused() ||
                !hover_hit.ref || left_down || right_dragging) {
                minimap_hover.move(std::nullopt, now_ms);
            } else if (minimap_motion || minimap_hover.target(now_ms)) {
                const std::size_t mslot = static_cast<std::size_t>(cam_rot & 3u);
                const auto win = he_hud.raster_ui_w[mslot] > 0
                                     ? he_hud.raster_window[mslot]
                                     : he_hud.minimap_window_for(cam_tx_d, cam_ty_d, cam_rot);
                std::optional<anno::app::MinimapHover::Tile> tile;
                if (auto mt = he_hud.minimap_tile_at_window(
                        hover_hit.ref->first, hover_hit.ref->second, win, cam_rot)) {
                    tile = std::pair{static_cast<double>(mt->first), static_cast<double>(mt->second)};
                }
                minimap_hover.move(tile, now_ms);
            }

            auto handle_he_hud_click = [&](int px, int py) -> bool {
                if (!in_game_he || is_modal_overlay(ui_state.overlay) || ui_res.captures_mouse) {
                    return false;
                }
                // The row at the top left, drawn on HeHudShell's base_canvas
                {
                    const auto ht = he_hud.transform(win_w, win_h, ui_state.graphics.ui_scale);
                    if (const auto hu = ht.to_ui(static_cast<double>(px), static_cast<double>(py))) {
                        const auto& row = he_hud.row;
                        const bool by_touch = he_hud.touch_dp > 0.0f;
                        const auto on = [&](const anno::ui::Rect& r) {
                            return by_touch ? he_hud.row.hit(r, hu->first, hu->second)
                                            : r.contains(hu->first, hu->second);
                        };
                        if (on(row.stats)) {
                            he_ui_press = left_down;
                            left_release_map = false;
                            ui_state.overlay = anno::ui::InGameOverlay::StatisticsPanel;
                            audio.play_ui_click();
                            return true;
                        }
                        if (row.fps && he_hud.row.hit(*row.fps, hu->first, hu->second)) {
                            he_ui_press = left_down;
                            left_release_map = false;
                            ui_state.overlay = anno::ui::InGameOverlay::InGameMenu;
                            ui_state.menu_tab = anno::ui::InGameMenuTab::GraphicsWater;
                            audio.play_ui_click();
                            return true;
                        }
                        if (by_touch && on(row.clock)) { // 1x, 2x, 4x, 8x (not in multiplayer)
                            he_ui_press = left_down;
                            left_release_map = false;
                            const auto now = driver.speed_percent();
                            const bool last = now >= (driver.is_multiplayer() ? 400u : 800u);
                            SDL_Event key{};
                            key.type = SDL_EVENT_KEY_DOWN;
                            key.key.down = true;
                            key.key.key = last || now < 100u ? SDLK_F5
                                          : now < 200u       ? SDLK_F6
                                          : now < 400u       ? SDLK_F7
                                                             : SDLK_F8;
                            SDL_PushEvent(&key);
                            audio.play_ui_click();
                            return true;
                        }
                        if (on(row.pause)) {
                            he_ui_press = left_down;
                            left_release_map = false;
                            if (!driver.is_multiplayer() || mp_hud.is_host) {
                                driver.set_paused(!driver.is_paused());
                                he_hud.mark_dirty();
                                audio.play_ui_click();
                            }
                            return true;
                        }
                    }
                }
                const auto hit = he_hud.hit_test(win_w, win_h, ui_state.graphics.ui_scale, px, py,
                                                 driver.is_paused(), &game_hud);
                if (!hit.chrome) {
                    return false;
                }
                he_ui_press = left_down;
                left_release_map = false;
                he_hud.mark_dirty();
                if (!hit.ref) {
                    return true;
                }
                const double rx = hit.ref->first;
                const double ry = hit.ref->second;

                // Pause parchment modal swallows all clicks except "Continue game"
                if (driver.is_paused()) {
                    if (he_hud.inside_element("pause_button", rx, ry)) {
                        driver.set_paused(false);
                        audio.play_ui_click();
                    }
                    return true;
                }

                // Minimap controls: magnifier, compass, minimap +/- zoom, and diamond pan
                if (he_hud.inside_element("lupe_plus", rx, ry)) {
                    step_zoom(+1);
                    audio.play_ui_click();
                    return true;
                }
                if (he_hud.inside_element("lupe_minus", rx, ry)) {
                    step_zoom(-1);
                    audio.play_ui_click();
                    return true;
                }
                if (he_hud.inside_element("compass_w", rx, ry)) {
                    request_rotate(+3);
                    audio.play_ui_click();
                    return true;
                }
                if (he_hud.inside_element("compass_e", rx, ry)) {
                    request_rotate(+1);
                    audio.play_ui_click();
                    return true;
                }
                if (he_hud.inside_element("zoom_plus", rx, ry) ||
                    he_hud.inside_element("zoom_minus", rx, ry)) {
                    he_hud.minimap_zoom = anno::app::minimap_zoom_step(
                        he_hud.minimap_cfg, he_hud.minimap_zoom,
                        he_hud.inside_element("zoom_plus", rx, ry));
                    audio.play_ui_click();
                    return true;
                }
                const std::size_t mslot = static_cast<std::size_t>(cam_rot & 3u);
                const auto active_mm_win =
                    he_hud.raster_ui_w[mslot] > 0
                        ? he_hud.raster_window[mslot]
                        : he_hud.minimap_window_for(cam_tx_d, cam_ty_d, cam_rot);
                if (auto mt = he_hud.minimap_tile_at_window(rx, ry, active_mm_win, cam_rot)) {
                    center_camera_on_tile(static_cast<double>(mt->first),
                                          static_cast<double>(mt->second));
                    // A quick click can deliver both button edges in this event batch.
                    minimap_dragging = left_down;
                    he_hud.mark_dirty();
                    if (minimap_dragging) {
                        minimap_drag_window = active_mm_win;
                    }
                    return true;
                }

                // Bottom statusbar '?' button -> Controls/Help in-game menu
                if (he_hud.inside_element("fragezeichen", rx, ry)) {
                    ui_state.overlay = anno::ui::InGameOverlay::InGameMenu;
                    ui_state.menu_tab = anno::ui::InGameMenuTab::Controls;
                    audio.play_ui_click();
                    return true;
                }

                // 4 Main tabs: Construction, Player (Bust), City Info (?), Options (Gears)
                if (he_hud.inside_element("tab_construction", rx, ry)) {
                    if (!he_hud.construction_open) {
                        he_hud.construction_open = true;
                        he_hud.open_category = "public";
                        he_hud.placement_open = false;
                    }
                    selected_ship.reset();
                    selected_units.clear();
                    selected_building.reset();
                    audio.play_ui_click();
                    return true;
                }
                if (he_hud.tabs) {
                    for (const auto& v : he_hud.tabs->views()) {
                        if (he_hud.inside_element(v.main_tab.c_str(), rx, ry)) {
                            disarm_tools();
                            he_hud.construction_open = false;
                            selected_ship.reset();
                            selected_units.clear();
                            selected_building.reset();
                            he_hud.tabs->show(v.name);
                            audio.play_ui_click();
                            return true;
                        }
                    }
                }

                // 1:1 History Edition right-side Ship / Kontor / House / Market Stand / Building panels
                if (anno::app::he_selection_panel_active(game_hud, he_hud.construction_open,
                                                         he_hud.is_info_view())) {
                    const auto act = anno::app::click_he_selection_panel(
                        game_hud, he_hud.sel_state, he_hud.construction_open,
                        he_hud.is_info_view(), rx, ry);
                    if (act.kind != anno::app::HePanelActionKind::ClickHeaderPlank &&
                        he_hud.sel_state.rename_active) {
                        commit_rename_if_active();
                    }
                    switch (act.kind) {
                    case anno::app::HePanelActionKind::SwitchShipTab:
                    case anno::app::HePanelActionKind::SwitchCityTab:
                    case anno::app::HePanelActionKind::SwitchUnitTab:
                    case anno::app::HePanelActionKind::ShipSelectHold:
                    case anno::app::HePanelActionKind::ShipSetLoadAmount:
                    case anno::app::HePanelActionKind::ShipSelectTradeCat:
                        audio.play_ui_click();
                        break;
                    case anno::app::HePanelActionKind::ToggleProductionLine:
                    case anno::app::HePanelActionKind::TogglePauseBuilding:
                        if (game_hud.selected_building &&
                            game_hud.selected_building->id == act.building_id &&
                            game_hud.selected_building->is_own) {
                            const auto& sb = *game_hud.selected_building;
                            anno::sim::SetProductionLineCmd pc;
                            pc.tile = anno::sim::TileXY{sb.tile_x, sb.tile_y};
                            pc.goods = act.goods_id;
                            pc.on = (act.int_arg != 0);
                            driver.submit_command(pc);
                            if (act.kind == anno::app::HePanelActionKind::TogglePauseBuilding &&
                                sb.has_second_line && sb.toggle_goods2 != 0u) {
                                anno::sim::SetProductionLineCmd pc2 = pc;
                                pc2.goods = sb.toggle_goods2;
                                driver.submit_command(pc2);
                            }
                            audio.play_ui_click();
                        }
                        break;
                    case anno::app::HePanelActionKind::AutoPlantFields: {
                        const auto [planted, msg] = driver.auto_plant_fields_for(act.building_id);
                        if (planted > 0u) {
                            audio.play_build_sound();
                            ui_state.push_toast(msg, now_ms);
                        } else {
                            audio.play_ui_click();
                            ui_state.push_toast(msg, now_ms, true);
                        }
                        break;
                    }
                    case anno::app::HePanelActionKind::ToggleBuildStop: {
                        // Keep all 4 building materials (Tools, Wood, Bricks, Marble) in sync with
                        // deny_build_materials aggregation so unlocking always unblocks upgrades.
                        for (const std::uint32_t bg : {41u, 42u, 43u, 44u}) {
                            anno::sim::SetTradeFlagCmd tf;
                            tf.city = act.city_ref;
                            tf.mode = 9u;
                            tf.goods = bg;
                            tf.value = (act.int_arg != 0) ? (999u * anno::sim::kTon) : 0u;
                            driver.submit_command(tf);
                        }
                        audio.play_ui_click();
                        break;
                    }
                    case anno::app::HePanelActionKind::ArmFoundKontor:
                        founding_armed_ship = act.ship_id;
                        armed_build_type.reset();
                        demolish_armed = false;
                        he_hud.placement_open = false;
                        audio.play_ui_click();
                        ui_state.push_toast(
                            anno::ui::is_german()
                                ? "Klicken Sie auf eine K\xC3\xBCstenstelle nahe Ihrem Flaggschiff, um ein Kontor zu gr\xC3\xBCnden!"
                                : "Click a coastal beach tile near your flagship to found Kontor!",
                            now_ms);
                        break;
                    case anno::app::HePanelActionKind::ShipUnloadAllOrOverboard:
                        if (game_hud.selected_ship && game_hud.selected_ship->nearby_kontor) {
                            bool any = false;
                            for (const auto& h : game_hud.selected_ship->holds) {
                                if (h.goods != 0 && h.tons > 0) {
                                    anno::sim::UnloadCmd uc;
                                    uc.ship = act.ship_id;
                                    uc.warehouse = *game_hud.selected_ship->nearby_kontor;
                                    uc.hold = h.hold_index;
                                    uc.goods = h.goods;
                                    uc.tons = h.tons;
                                    driver.submit_command(uc);
                                    any = true;
                                }
                            }
                            if (any) {
                                audio.play_ui_click();
                            } else {
                                audio.play_ui_click();
                            }
                        } else {
                            audio.play_ui_click();
                            ui_state.push_toast("Sail next to a Kontor to unload cargo holds.",
                                                now_ms);
                        }
                        break;
                    case anno::app::HePanelActionKind::ShipUnloadHold:
                        if (game_hud.selected_ship && game_hud.selected_ship->nearby_kontor) {
                            for (const auto& h : game_hud.selected_ship->holds) {
                                if (h.hold_index == act.u32_arg && h.goods != 0 && h.tons > 0) {
                                    anno::sim::UnloadCmd uc;
                                    uc.ship = act.ship_id;
                                    uc.warehouse = *game_hud.selected_ship->nearby_kontor;
                                    uc.hold = h.hold_index;
                                    uc.goods = h.goods;
                                    uc.tons = std::min(he_hud.sel_state.ship_load_amount, h.tons);
                                    driver.submit_command(uc);
                                    audio.play_ui_click();
                                    break;
                                }
                            }
                        }
                        break;
                    case anno::app::HePanelActionKind::ShipLoadGood:
                        if (game_hud.selected_ship && game_hud.selected_ship->nearby_kontor) {
                            anno::sim::LoadCmd lc;
                            lc.ship = act.ship_id;
                            lc.warehouse = *game_hud.selected_ship->nearby_kontor;
                            lc.hold = he_hud.sel_state.ship_hold_sel;
                            lc.goods = act.goods_id;
                            lc.tons = std::max<std::uint32_t>(1u, act.u32_arg);
                            driver.submit_command(lc);
                            audio.play_ui_click();
                        }
                        break;
                    case anno::app::HePanelActionKind::ShipStop:
                        driver.submit_command(anno::sim::StopCmd{act.ship_id});
                        audio.play_ship_sound();
                        break;
                    case anno::app::HePanelActionKind::ShipToggleShuttle:
                        driver.toggle_auto_freight(act.ship_id);
                        audio.play_ui_click();
                        ui_state.push_toast("Toggled automated shuttle route for vessel.", now_ms);
                        break;
                    case anno::app::HePanelActionKind::ShipRepair:
                        driver.submit_command(anno::sim::make_repair_ship_cmd({act.ship_id}));
                        audio.play_shipyard_sound();
                        break;
                    case anno::app::HePanelActionKind::ShipToggleDisembarkScout: {
                        anno::sim::DisembarkScoutPayload dp;
                        dp.ship = act.ship_id;
                        driver.submit_command(anno::sim::make_disembark_scout_cmd(dp));
                        audio.play_ui_click();
                        ui_state.push_toast(
                            "Scout & Pack Mule landing/boarding — click Scout to explore or prospect!",
                            now_ms);
                        break;
                    }
                    case anno::app::HePanelActionKind::ShipAdjustCannons:
                        driver.submit_command(anno::sim::make_ship_cannons_cmd(
                            {act.ship_id, act.int_arg}));
                        audio.play_ui_click();
                        break;
                    case anno::app::HePanelActionKind::ShipyardStageShip:
                    case anno::app::HePanelActionKind::ShipyardAdjustCannons:
                        audio.play_ui_click();
                        break;
                    case anno::app::HePanelActionKind::ShipyardStartBuild:
                        driver.submit_command(anno::sim::make_start_ship_build_cmd(
                            {act.city_ref, act.building_id, act.u32_arg,
                             static_cast<std::uint32_t>(std::max(0, act.int_arg))}));
                        audio.play_ui_click();
                        ui_state.push_toast(
                            std::string(anno::ui::tr("Ship construction started at Shipyard.")),
                            now_ms);
                        break;
                    case anno::app::HePanelActionKind::ShipyardCancelBuild:
                        driver.submit_command(anno::sim::make_cancel_ship_build_cmd(
                            {act.city_ref, act.building_id}));
                        audio.play_ui_click();
                        ui_state.push_toast(
                            std::string(anno::ui::tr(
                                "Ship construction cancelled; resources refunded.")),
                            now_ms);
                        break;
                    case anno::app::HePanelActionKind::UnitDismiss:
                        driver.submit_command(anno::sim::make_dismiss_unit_cmd({act.unit_id}));
                        std::erase(selected_units, act.unit_id);
                        audio.play_ui_click();
                        ui_state.push_toast(std::string(anno::ui::tr("Unit dismissed.")), now_ms);
                        break;
                    case anno::app::HePanelActionKind::UnitLoadCargo:
                        driver.submit_command(
                            anno::sim::make_scout_cargo_cmd(act.unit_id, act.int_arg == 1));
                        audio.play_ui_click();
                        break;
                    case anno::app::HePanelActionKind::UnitBuildMarkthaus:
                        founding_armed_ship = act.unit_id;
                        armed_build_type.reset();
                        demolish_armed = false;
                        he_hud.placement_open = true;
                        audio.play_ui_click();
                        ui_state.push_toast(
                            std::string(anno::ui::tr(
                                "Scout: click valid land to build Market House.")),
                            now_ms);
                        break;
                    case anno::app::HePanelActionKind::UnitBoardShip:
                        if (act.ship_id.valid()) {
                            anno::sim::DisembarkScoutPayload dp;
                            dp.ship = act.ship_id;
                            driver.submit_command(anno::sim::make_disembark_scout_cmd(dp));
                            selected_units.clear();
                            audio.play_ui_click();
                            ui_state.push_toast(
                                std::string(anno::ui::tr("Units boarding nearby ship.")), now_ms);
                        }
                        break;
                    case anno::app::HePanelActionKind::SetMarketPriceTier:
                        if (act.city_ref.island.valid()) {
                            driver.submit_command(anno::sim::make_set_city_tax_cmd(
                                {act.city_ref,
                                 static_cast<std::uint8_t>(std::clamp(act.int_arg, 0, 2))}));
                            he_hud.mark_dirty();
                            audio.play_ui_click();
                        }
                        break;
                    case anno::app::HePanelActionKind::SelectShipById:
                        selected_ship = act.ship_id;
                        selected_units.clear();
                        selected_building.reset();
                        he_hud.sel_state.ship_subtab = 0;
                        for (const auto& f : figs) {
                            if (f.id == act.ship_id) {
                                center_camera_on_tile(static_cast<double>(f.pos.x) / 256.0,
                                                      static_cast<double>(f.pos.y) / 256.0);
                                break;
                            }
                        }
                        audio.play_ship_sound();
                        break;
                    case anno::app::HePanelActionKind::FocusCityByIndex:
                        if (!game_hud.own_cities.empty()) {
                            const std::size_t idx = std::min<std::size_t>(
                                static_cast<std::size_t>(std::max(0, act.int_arg)),
                                game_hud.own_cities.size() - 1);
                            ui_state.selected_city_idx = idx;
                            center_camera_on_tile(game_hud.own_cities[idx].center_x,
                                                  game_hud.own_cities[idx].center_y);
                            audio.play_ui_click();
                        }
                        break;
                    case anno::app::HePanelActionKind::OpenOverlay:
                        if (act.overlay == anno::ui::InGameOverlay::KontorPanel &&
                            act.city_ref.island.valid()) {
                            for (std::size_t ci = 0; ci < game_hud.own_cities.size(); ++ci) {
                                if (game_hud.own_cities[ci].ref == act.city_ref) {
                                    ui_state.selected_city_idx = ci;
                                    break;
                                }
                            }
                        }
                        ui_state.overlay = act.overlay;
                        audio.play_ui_click();
                        break;
                    case anno::app::HePanelActionKind::CityEditTradeDraft:
                    case anno::app::HePanelActionKind::FortressSwitchPage:
                        he_hud.mark_dirty();
                        audio.play_ui_click();
                        break;
                    case anno::app::HePanelActionKind::CitySetTradeSlot: {
                        anno::sim::SetTradeSlotCmd tc;
                        tc.city = act.city_ref;
                        tc.list = act.trade_list;
                        tc.index = act.trade_slot;
                        tc.goods = act.goods_id;
                        tc.amount_88 = act.trade_tons * anno::sim::kTon;
                        tc.price = act.trade_price;
                        if (driver.submit_command(tc)) {
                            he_hud.sel_state.trade_draft.clear();
                        }
                        he_hud.mark_dirty();
                        audio.play_ui_click();
                        break;
                    }
                    case anno::app::HePanelActionKind::FortressRecruitUnit:
                        driver.submit_command(anno::sim::make_recruit_soldier_cmd(
                            {act.city_ref, act.u32_arg, act.building_id}));
                        he_hud.mark_dirty();
                        audio.play_ui_click();
                        break;
                    case anno::app::HePanelActionKind::ClickHeaderPlank: {
                        const bool is_ship = (act.int_arg != 0);
                        const std::uint64_t key =
                            is_ship ? static_cast<std::uint64_t>(act.ship_id.v)
                                    : ((static_cast<std::uint64_t>(act.city_ref.island.v) << 32) |
                                       static_cast<std::uint64_t>(act.city_ref.city.v));
                        const bool is_dbl =
                            left_double_click ||
                            (last_plank_click_ms != 0 && now_ms - last_plank_click_ms <= 450 &&
                             last_plank_is_ship == is_ship && last_plank_id == key);
                        if (is_dbl) {
                            he_hud.sel_state.rename_active = true;
                            he_hud.sel_state.rename_is_ship = is_ship;
                            if (is_ship) {
                                he_hud.sel_state.rename_ship = act.ship_id;
                                he_hud.sel_state.rename_draft =
                                    game_hud.selected_ship ? game_hud.selected_ship->label : "";
                            } else {
                                he_hud.sel_state.rename_city = act.city_ref;
                                he_hud.sel_state.rename_draft.clear();
                                for (const auto& c : game_hud.own_cities) {
                                    if (c.ref == act.city_ref) {
                                        he_hud.sel_state.rename_draft = c.name;
                                        break;
                                    }
                                }
                            }
                            last_plank_click_ms = 0;
                            he_hud.mark_dirty();
                            audio.play_ui_click();
                        } else {
                            last_plank_click_ms = now_ms;
                            last_plank_is_ship = is_ship;
                            last_plank_id = key;
                        }
                        break;
                    }
                    case anno::app::HePanelActionKind::None:
                        break;
                    }
                    return true;
                }

                // Construction Menu: 8 category tabs, 4x8 icon grid, pickaxe, info panel rotate/X
                if (he_hud.construction_open && he_hud.menu) {
                    const auto elig = driver.construction_eligibility();
                    auto cres = he_hud.menu->click(rx, ry, he_hud.open_category,
                                                   he_hud.placement_open, &elig);
                    // A finger between two cells means the one before the gap.
                    if (he_hud.touch_dp > 0.0f && !he_hud.placement_open &&
                        cres.kind == anno::app::ConstructionClickKind::None) {
                        const auto& g = he_hud.construction.grid;
                        const double gap = g.cell_px - g.sprite;
                        for (const auto& [gx, gy] : {std::pair{gap, 0.0}, {0.0, gap}, {gap, gap}}) {
                            if (he_hud.menu->cell_at(rx - gx, ry - gy)) {
                                cres = he_hud.menu->click(rx - gx, ry - gy, he_hud.open_category,
                                                          false, &elig);
                                break;
                            }
                        }
                    }
                    switch (cres.kind) {
                    case anno::app::ConstructionClickKind::SwitchCategory: {
                        const auto prev_cat = he_hud.open_category;
                        const bool was_placement = he_hud.placement_open;
                        const auto next = anno::app::after_category_click(
                            {he_hud.open_category, he_hud.placement_open}, cres.category);
                        he_hud.open_category = next.category;
                        he_hud.placement_open = next.placement_open;
                        // Enhanced Mode (U3): switching categories OR returning from placement
                        // mode to the build grid disarms active placement/demolition tools,
                        // clearing ghost, drag, stale resource pills, and territory dimming.
                        if (driver.world() && driver.world()->rules().forestry_claim_hygiene &&
                            (next.category != prev_cat || (was_placement && !next.placement_open)) &&
                            (armed_build_type || demolish_armed || build_dragging ||
                             field_dragging || house_dragging || demolish_dragging)) {
                            disarm_tools();
                        }
                        audio.play_ui_click();
                        break;
                    }
                    case anno::app::ConstructionClickKind::Arm:
                        armed_build_type = cres.type;
                        demolish_armed = false;
                        founding_armed_ship.reset();
                        build_dragging = false;
                        field_dragging = false;
                        house_dragging = false;
                        he_hud.placement_open = true;
                        prev_ghost_state = anno::app::GhostState::Hidden;
                        audio.play_ui_click();
                        break;
                    case anno::app::ConstructionClickKind::Locked:
                        ui_state.push_toast(
                            driver.unlock_hint(cres.type, false),
                            now_ms);
                        audio.play_ui_click();
                        break;
                    case anno::app::ConstructionClickKind::ToggleDemolish:
                        demolish_armed = !demolish_armed;
                        if (demolish_armed) {
                            armed_build_type.reset();
                            founding_armed_ship.reset();
                            build_dragging = false;
                            field_dragging = false;
                            house_dragging = false;
                            he_hud.placement_open = false;
                        }
                        audio.play_ui_click();
                        break;
                    case anno::app::ConstructionClickKind::Cancel:
                        disarm_tools();
                        audio.play_ui_click();
                        break;
                    case anno::app::ConstructionClickKind::Turn: {
                        bool can_rot = true;
                        if (armed_build_type && driver.registry() != nullptr) {
                            if (const auto* bt = driver.registry()->find(*armed_build_type)) {
                                if ((bt->flags_word & anno::sim::kRoadFlag) != 0u ||
                                    armed_build_type->v == 1101u || armed_build_type->v == 1102u ||
                                    armed_build_type->v == 1103u ||
                                    (bt->width <= 1u && bt->height <= 1u &&
                                     (armed_build_type->v == 104u || armed_build_type->v == 201u ||
                                      armed_build_type->v == 404u ||
                                      driver.registry()->crop_info(*armed_build_type).is_crop_family))) {
                                    can_rot = false;
                                }
                            }
                        }
                        if (can_rot) {
                            build_rot = static_cast<std::uint8_t>(
                                (static_cast<int>(build_rot) + cres.turn + 4) & 3);
                            audio.play_ui_click();
                        }
                        break;
                    }
                    case anno::app::ConstructionClickKind::Empty:
                    case anno::app::ConstructionClickKind::None:
                        break;
                    }
                    return true;
                }

                // Right panel non-construction views: sub-tabs & panel buttons
                if (he_hud.tabs) {
                    if (const auto k = he_hud.subtab_at(rx, ry)) {
                        audio.play_ui_click();
                        const std::string& vname = he_hud.tabs->view().name;
                        if (vname == "player") {
                            // Subtabs 1..4 trigger modal panels or ship cycling; keep sidebar on
                            // populated subtab 0 so no blank placeholder page appears behind them.
                            he_hud.tabs->select(0);
                            if (*k == 1) {
                                ui_state.overlay = anno::ui::InGameOverlay::DiplomacyPanel;
                            } else if (*k == 2) {
                                if (!game_hud.own_cities.empty()) {
                                    ui_state.overlay = anno::ui::InGameOverlay::KontorPanel;
                                } else {
                                    ui_state.push_toast(
                                        std::string(anno::ui::tr(
                                            "No settlement yet — select your flagship to settle.")),
                                        now_ms);
                                }
                            } else if (*k == 3) {
                                cycle_select_ship();
                            } else if (*k == 4) {
                                ui_state.overlay = anno::ui::InGameOverlay::TradeRoutePanel;
                            }
                        } else if (vname == "info") {
                            he_hud.tabs->select(*k);
                            if (*k == 1) {
                                ui_state.overlay = anno::ui::InGameOverlay::KontorPanel;
                            } else if (*k == 2) {
                                ui_state.overlay = anno::ui::InGameOverlay::TradeRoutePanel;
                            } else if (*k == 3) {
                                ui_state.overlay = anno::ui::InGameOverlay::ChroniclePanel;
                            }
                        } else if (vname == "options") {
                            // Keep sidebar on main_menu (subtab 0) when opening modal option tabs.
                            he_hud.tabs->select(0);
                            if (*k == 1 || *k == 2) {
                                refresh_saves();
                                ui_state.overlay = anno::ui::InGameOverlay::InGameMenu;
                                ui_state.menu_tab = anno::ui::InGameMenuTab::SaveLoad;
                                ui_state.save_name_focused = (*k == 2);
                                ui_state.save_overwrite_pending.clear();
                            } else if (*k == 3) {
                                ui_state.overlay = anno::ui::InGameOverlay::InGameMenu;
                                ui_state.menu_tab = anno::ui::InGameMenuTab::Audio;
                            } else if (*k == 4) {
                                ui_state.overlay = anno::ui::InGameOverlay::InGameMenu;
                                ui_state.menu_tab = anno::ui::InGameMenuTab::GraphicsWater;
                            }
                        } else {
                            he_hud.tabs->select(*k);
                        }
                        return true;
                    }
                    const std::string& body = he_hud.tabs->body();
                    if (body == "info" && he_hud.inside_element("info_build_stop", rx, ry)) {
                        ui_state.overlay = anno::ui::InGameOverlay::KontorPanel;
                        audio.play_ui_click();
                        return true;
                    }
                    if (body == "main_menu") {
                        if (he_hud.inside_element("menu_statistics", rx, ry)) {
                            ui_state.overlay = anno::ui::InGameOverlay::StatisticsPanel;
                            audio.play_ui_click();
                        } else if (he_hud.inside_element("menu_balance", rx, ry)) {
                            he_hud.tabs->show("player");
                            he_hud.tabs->select(0);
                            audio.play_ui_click();
                        } else if (he_hud.inside_element("menu_help", rx, ry)) {
                            ui_state.overlay = anno::ui::InGameOverlay::InGameMenu;
                            ui_state.menu_tab = anno::ui::InGameMenuTab::Controls;
                            audio.play_ui_click();
                        } else if (he_hud.inside_element("menu_exit", rx, ry)) {
                            refresh_saves();
                            ui_state.overlay = anno::ui::InGameOverlay::InGameMenu;
                            ui_state.menu_tab = anno::ui::InGameMenuTab::Game;
                            audio.play_ui_click();
                        }
                        return true;
                    }
                }
                return true;
            };

            if (!ui_res.captures_mouse && !is_modal_overlay(ui_state.overlay)) {
                if (left_click_map) {
                    if (!handle_he_hud_click(lc_x, lc_y) && !driver.is_paused()) {
                        if (he_hud.sel_state.rename_active) {
                            commit_rename_if_active();
                        }
                        he_ui_press = false;
                        const auto click_pick = pick_world_point(pf, lc_x, lc_y);
                        if (founding_armed_ship) {
                            if (click_pick) {
                                const auto fp = driver.evaluate_found_preview(
                                    *founding_armed_ship, click_pick->tile, build_rot);
                                if (fp.valid) {
                                    anno::sim::FoundCmd fc;
                                    fc.ship = *founding_armed_ship;
                                    fc.click_x = fp.click_tile.x;
                                    fc.click_y = fp.click_tile.y;
                                    fc.placement = fp.placement;
                                    driver.submit_command(fc);
                                    // Keep the ship cleanly offshore of the new Kontor's wooden pier.
                                    if (auto clr = driver.offshore_clearance_target(
                                            *founding_armed_ship, fp.placement)) {
                                        anno::sim::MoveCmd mc;
                                        mc.ship = *founding_armed_ship;
                                        mc.target_x_q8 = clr->x * 256 + 128;
                                        mc.target_y_q8 = clr->y * 256 + 128;
                                        driver.submit_command(mc);
                                    }
                                    founding_armed_ship.reset();
                                    dismiss_founding_prompt_toasts();
                                    he_hud.mark_dirty();
                                } else if (fp.reject == anno::sim::Reject::OwnCityOnIsland &&
                                           fp.placement.type.v == anno::sim::Founding::kScoutMarket) {
                                    // On an island with an own city the market is an ordinary
                                    // building, paid from the warehouse.
                                    founding_armed_ship.reset();
                                    armed_build_type = anno::sim::TypeId{anno::sim::Founding::kScoutMarket};
                                    ui_state.push_toast(
                                        anno::ui::is_german()
                                            ? "Hier wird aus dem Lager der Stadt gebaut: Platz w\xC3\xA4hlen."
                                              : "Built from the city's own stock here: pick the site.",
                                        now_ms);
                                } else {
                                    ui_state.push_toast(reject_reason_text(fp.reject), now_ms, true);
                                }
                            }
                        } else if (armed_build_type) {
                            if (click_pick) {
                                const auto bp = driver.evaluate_build_preview(
                                    *armed_build_type, click_pick->tile, click_pick->tile,
                                    build_rot, &road_deck);
                                if (bp.is_road) {
                                    build_dragging = true;
                                    build_drag_start = click_pick->tile;
                                } else {
                                    const auto* btype = driver.registry()
                                                            ? driver.registry()->find(*armed_build_type)
                                                            : nullptr;
                                    if (btype != nullptr && btype->prodtype == 226u) {
                                        // Authentic Anno 1503 HE 2D rectangular drag for crop fields
                                        // and plantable forests (committed cleanly on mouse release).
                                        field_dragging = true;
                                        field_drag_start = click_pick->tile;
                                    } else if (btype != nullptr &&
                                               btype->cls == anno::sim::RuntimeClass::House) {
                                        // Authentic Anno 1503 HE click-and-drag multi-house placement
                                        // (single click places 1 house; drag places a row or block).
                                        house_dragging = true;
                                        house_drag_start = click_pick->tile;
                                    } else if (bp.city && bp.valid_count > 0 &&
                                               bp.verdict == anno::sim::Reject::None &&
                                               !bp.records.empty()) {
                                        anno::sim::BuildCmd bc;
                                        bc.city = *bp.city;
                                        bc.placements.push_back(bp.records[0]);
                                        driver.submit_command(bc);
                                        const auto* cbt = driver.registry()
                                                              ? driver.registry()->find(bp.records[0].type)
                                                              : nullptr;
                                        const bool c_coastal =
                                            cbt != nullptr &&
                                            ((cbt->flags_word & 0x7000u) == 0x2000u ||
                                             bp.records[0].type.v == 2529u ||
                                             bp.records[0].type.v == 2509u);
                                        const std::optional<std::uint8_t> ch_ov =
                                            !bp.record_heights.empty()
                                                ? std::optional<std::uint8_t>{bp.record_heights[0]}
                                                : std::nullopt;
                                        pending_commit_ghosts.push_back(PendingCommitGhost{
                                            bp.records[0], ch_ov, c_coastal, base_scene, now_ms});
                                        build_preview_cache.clear();
                                        audio.play_build_sound();
                                        haptic(Haptic::Confirm);
                                        he_hud.mark_dirty();
                                    } else {
                                        haptic(Haptic::Reject);
                                        ui_state.push_toast(
                                            std::string("Cannot build: ") +
                                                field_reject_reason_text(bp.verdict, bp.dry_soil,
                                                                         bp.climate_mismatch),
                                            now_ms, true);
                                    }
                                }
                            }
                        } else if (demolish_armed) {
                            if (click_pick) {
                                touch_demolish.reset();
                                demolish_dragging = true;
                                demolish_drag_start = click_pick->tile;
                            }
                        } else {
                            // What this press means shows when it is released: on the spot it picks
                            // what is there, after a drag it takes everything inside the box.
                            box_dragging = true;
                            box_x0 = lc_x;
                            box_y0 = lc_y;
                            box_double_click = left_double_click;
                        }
                    }
                }

                // Green selection rectangle drag for land units & ships (DPI-scaled threshold, U-24)
                const int box_drag_thresh = std::max(8, static_cast<int>(std::lround(8.0f * dpi)));
                if (box_dragging && left_down &&
                    (std::abs(mouse_x - box_x0) + std::abs(mouse_y - box_y0)) >= box_drag_thresh) {
                    const int x0 = std::clamp(std::min(box_x0, mouse_x), 0, win_w - 1);
                    const int y0 = std::clamp(std::min(box_y0, mouse_y), 0, win_h - 1);
                    const int x1 = std::clamp(std::max(box_x0, mouse_x), 0, win_w - 1);
                    const int y1 = std::clamp(std::max(box_y0, mouse_y), 0, win_h - 1);
                    if (use_gpu) {
                        markers.push_back({.x = x0,
                                           .y = y0,
                                           .w = x1 - x0 + 1,
                                           .h = y1 - y0 + 1,
                                           .colour = {80, 236, 96, 255}});
                    } else {
                        ensure_overlay_copied();
                        anno::ui::UiCanvas(ui_overlay)
                            .stroke_rect({x0, y0, x1 - x0 + 1, y1 - y0 + 1}, {80, 236, 96, 255}, 1);
                    }
                }

                if (left_release_map) {
                    if (box_dragging) {
                        box_dragging = false;
                        touch_box_select = false;
                        const bool shift_held = (SDL_GetModState() & SDL_KMOD_SHIFT) != 0;
                        const auto own_ship = [&](anno::sim::FigureId id) {
                            const auto* f =
                                driver.world() != nullptr
                                    ? anno::sim::find_figure(driver.world()->figures(), id)
                                    : nullptr;
                            return f != nullptr && f->owner == driver.local_player();
                        };
                        const auto select_ships = [&](std::vector<anno::sim::FigureId> ships) {
                            selected_ship = ships.empty() ? std::nullopt : std::optional{ships[0]};
                            selected_fleet = std::move(ships);
                            if (selected_fleet.size() > 1) {
                                ui_state.push_toast(
                                    std::to_string(selected_fleet.size()) +
                                        (anno::ui::is_german() ? " Schiffe ausgew\xC3\xA4hlt"
                                                               : " ships selected"),
                                    now_ms, false, 1800);
                            }
                        };
                        if (std::abs(lr_x - box_x0) + std::abs(lr_y - box_y0) >= box_drag_thresh) {
                            const int x0 = std::min(box_x0, lr_x);
                            const int y0 = std::min(box_y0, lr_y);
                            const int x1 = std::max(box_x0, lr_x);
                            const int y1 = std::max(box_y0, lr_y);
                            std::vector<anno::sim::FigureId> boxed_units;
                            bool any_scout = false;
                            std::vector<anno::sim::FigureId> boxed_ships;
                            for (const auto& f : figs) {
                                if (f.owner != driver.local_player()) {
                                    continue;
                                }
                                std::optional<anno::sim::FigureId> lu;
                                if (!f.is_ship) {
                                    if (f.kind == 718u) {
                                        lu = f.linked_scout;
                                    } else if (f.kind == 717u ||
                                               f.job == anno::sim::kJobScoutPatrol ||
                                               f.job == anno::sim::kJobSoldierPatrol) {
                                        lu = f.id;
                                    }
                                    if (!lu.has_value()) {
                                        continue;
                                    }
                                }
                                if (auto b = figures.hit_box(f, pf, cam_rot);
                                    b && b->cx >= x0 && b->cx <= x1 && b->cy >= y0 && b->cy <= y1) {
                                    if (lu.has_value()) {
                                        if (std::find(boxed_units.begin(), boxed_units.end(),
                                                      *lu) == boxed_units.end()) {
                                            boxed_units.push_back(*lu);
                                        }
                                        if (f.kind == 717u || f.kind == 718u ||
                                            f.job == anno::sim::kJobScoutPatrol) {
                                            any_scout = true;
                                        }
                                    } else if (f.is_ship) {
                                        boxed_ships.push_back(f.id);
                                    }
                                }
                            }
                            if (!boxed_units.empty()) {
                                selected_units = std::move(boxed_units);
                                selected_ship.reset();
                                selected_building.reset();
                                he_hud.construction_open = false;
                                he_hud.placement_open = false;
                                if (selected_units.size() == 1u && any_scout) {
                                    ui_state.push_toast(
                                        "Scout & Pack Mule selected — Right-click mountains to prospect ores, [M] Market House, [G] Board ship.",
                                        now_ms);
                                } else {
                                    ui_state.push_toast(
                                        std::to_string(selected_units.size()) +
                                            (anno::ui::is_german()
                                                 ? " Einheit(en) gewählt — Rechtsklick: bewegen/angreifen/an Bord, [G] an Bord."
                                                 : " units selected — Right-click to move/attack/board ship, [G] Board ship."),
                                        now_ms);
                                }
                                audio.play_ui_click();
                                he_hud.mark_dirty();
                            } else if (!boxed_ships.empty()) {
                                if (shift_held) {
                                    for (const auto id : fleet()) {
                                        if (own_ship(id) &&
                                            std::find(boxed_ships.begin(), boxed_ships.end(), id) ==
                                                boxed_ships.end()) {
                                            boxed_ships.push_back(id);
                                        }
                                    }
                                }
                                select_ships(std::move(boxed_ships));
                                selected_units.clear();
                                selected_building.reset();
                                he_hud.construction_open = false;
                                he_hud.placement_open = false;
                                he_hud.sel_state.ship_subtab = 0;
                                audio.play_ship_sound();
                                he_hud.mark_dirty();
                            }
                        } else {
                            const auto click_pick = pick_world_point(pf, lr_x, lr_y);
                            std::optional<anno::sim::FigureId> hit_ship;
                            std::optional<anno::sim::FigureId> hit_unit;
                            bool hit_unit_is_scout = false;
                            bool picked_is_ship = false;
                            double picked_depth_key = 0.0;
                            if (const auto picked = figures.pick_published(
                                    lr_x, lr_y, pf, driver.local_player(), cam_rot,
                                    &picked_is_ship, &hit_unit_is_scout, 8.0, &picked_depth_key)) {
                                if (picked_is_ship) {
                                    hit_ship = *picked;
                                } else {
                                    hit_unit = *picked;
                                }
                            }
                            // F3-03: If a building pixel (e.g. Kontor roof) sits strictly closer to
                            // camera than an overlapping ship behind it, select the building.
                            if (hit_ship) {
                                if (const auto art =
                                        anno::app::pick_object_pixel(pf, lr_x, lr_y, now_ms)) {
                                    const auto bld_under = driver.building_at_tile(
                                        anno::app::view_to_world_tile(*art, world_w, world_h,
                                                                      cam_rot));
                                    if (bld_under &&
                                        static_cast<double>(art->x + art->y) + 1.0 >
                                            picked_depth_key) {
                                        hit_ship.reset();
                                    }
                                }
                            }
                            if (hit_unit) {
                                if (shift_held) {
                                    auto it = std::find(selected_units.begin(),
                                                        selected_units.end(), *hit_unit);
                                    if (it != selected_units.end()) {
                                        selected_units.erase(it);
                                    } else {
                                        selected_units.push_back(*hit_unit);
                                    }
                                } else {
                                    selected_units = {*hit_unit};
                                }
                                selected_ship.reset();
                                selected_building.reset();
                                he_hud.construction_open = false;
                                he_hud.placement_open = false;
                                if (selected_units.size() == 1u && hit_unit_is_scout) {
                                    ui_state.push_toast(
                                        "Scout & Pack Mule selected — Right-click mountains to prospect ores, [M] Market House, [G] Board ship.",
                                        now_ms);
                                } else if (!selected_units.empty()) {
                                    ui_state.push_toast(
                                        std::to_string(selected_units.size()) +
                                            (anno::ui::is_german()
                                                 ? " Einheit(en) gewählt — Rechtsklick: bewegen/angreifen/an Bord, [G] an Bord."
                                                 : " unit(s) selected — Right-click to move/attack/board ship, [G] Board ship."),
                                        now_ms);
                                }
                                audio.play_ui_click();
                                he_hud.mark_dirty();
                            } else if (hit_ship) {
                                const auto before = selected_ship;
                                auto ships = fleet();
                                if (!shift_held || !own_ship(*hit_ship) ||
                                    (before && !own_ship(*before))) {
                                    ships = {*hit_ship};
                                } else if (std::erase(ships, *hit_ship) == 0) {
                                    ships.push_back(*hit_ship);
                                }
                                select_ships(std::move(ships));
                                if (selected_ship != before) {
                                    he_hud.sel_state.ship_subtab = 0;
                                }
                                selected_units.clear();
                                selected_building.reset();
                                he_hud.construction_open = false;
                                he_hud.placement_open = false;
                                audio.play_ship_sound();
                                he_hud.mark_dirty();
                            } else {
                                selected_ship.reset();
                                selected_units.clear();
                                const auto prior = selected_building;
                                selected_building.reset();
                                if (const auto art = anno::app::pick_object_pixel(
                                        pf, lr_x, lr_y, now_ms)) {
                                    selected_building = driver.building_at_tile(
                                        anno::app::view_to_world_tile(*art, world_w, world_h, cam_rot));
                                }
                                if (!selected_building && click_pick) {
                                    selected_building = driver.building_at_tile(click_pick->tile);
                                }
                                if (selected_building) {
                                    he_hud.construction_open = false;
                                    he_hud.placement_open = false;
                                    const auto& info = game_hud.selected_building;
                                    // U3: fresh single-click selection on an own Markt/Kontor opens
                                    // the Übersicht tab (0), while double-clicking jumps straight
                                    // to the remembered goods sub-tab.
                                    if (selected_building != prior) {
                                        he_hud.sel_state.city_subtab = 0;
                                    } else if (box_double_click && info &&
                                               info->id == *selected_building && info->is_own &&
                                               info->is_market_or_kontor) {
                                        he_hud.sel_state.city_subtab =
                                            he_hud.sel_state.last_goods_subtab;
                                    }
                                }
                                he_hud.mark_dirty();
                            }
                        }
                    }
                }

                if (left_release_map && field_dragging && armed_build_type) {
                    field_dragging = false;
                    field_drag_cache.clear();
                    if (auto end_pick = pick_world_point(pf, lr_x, lr_y)) {
                        const bool overwrite = (SDL_GetModState() & SDL_KMOD_CTRL) != 0;
                        const auto fr = driver.evaluate_field_rect_preview(
                            *armed_build_type, field_drag_start, end_pick->tile, build_rot, 20u,
                            overwrite);
                        if (fr.city && !fr.valid_records.empty()) {
                            anno::sim::BuildCmd bc;
                            bc.city = *fr.city;
                            bc.placements = fr.valid_records;
                            driver.submit_command(bc);
                            for (const auto& rec : fr.valid_records) {
                                pending_commit_ghosts.push_back(PendingCommitGhost{
                                    rec, std::nullopt, false, base_scene, now_ms});
                            }
                            build_preview_cache.clear();
                            audio.play_build_sound();
                            haptic(Haptic::Confirm);
                            he_hud.mark_dirty();
                        } else {
                            haptic(Haptic::Reject);
                            ui_state.push_toast(
                                std::string(anno::ui::is_german() ? "Feld nicht m\xC3\xB6glich: "
                                                                  : "Cannot plant field: ") +
                                    field_reject_reason_text(fr.first_refusal,
                                                             fr.first_refusal_dry_soil,
                                                             fr.first_refusal_climate),
                                now_ms, true);
                        }
                    }
                }

                if (left_release_map && house_dragging && armed_build_type) {
                    house_dragging = false;
                    if (auto end_pick = pick_world_point(pf, lr_x, lr_y)) {
                        const auto hr = driver.evaluate_house_drag_preview(
                            *armed_build_type, house_drag_start, end_pick->tile, build_rot);
                        if (hr.city && !hr.valid_records.empty()) {
                            anno::sim::BuildCmd bc;
                            bc.city = *hr.city;
                            bc.placements = hr.valid_records;
                            driver.submit_command(bc);
                            for (const auto& rec : hr.valid_records) {
                                pending_commit_ghosts.push_back(PendingCommitGhost{
                                    rec, std::nullopt, false, base_scene, now_ms});
                            }
                            build_preview_cache.clear();
                            audio.play_build_sound();
                            haptic(Haptic::Confirm);
                            he_hud.mark_dirty();
                        } else {
                            haptic(Haptic::Reject);
                            ui_state.push_toast(
                                std::string("Cannot build: ") +
                                    reject_reason_text(hr.first_refusal),
                                now_ms, true);
                        }
                    }
                }

                if (left_release_map && build_dragging && armed_build_type) {
                    build_dragging = false;
                    if (auto end_pick = pick_world_point(pf, lr_x, lr_y)) {
                        const auto bp = driver.evaluate_build_preview(
                            *armed_build_type, build_drag_start, end_pick->tile, build_rot,
                            &road_deck);
                        if (bp.city && !bp.commit_records.empty()) {
                            anno::sim::BuildCmd bc;
                            bc.city = *bp.city;
                            bc.placements = bp.commit_records;
                            driver.submit_command(bc);
                            for (std::size_t ri = 0; ri < bp.records.size() && ri < bp.affordable_count; ++ri) {
                                const auto& rec = bp.records[ri];
                                const std::optional<std::uint8_t> h_ov =
                                    ri < bp.record_heights.size()
                                        ? std::optional<std::uint8_t>{bp.record_heights[ri]}
                                        : std::nullopt;
                                pending_commit_ghosts.push_back(PendingCommitGhost{
                                    rec, h_ov, rec.type.v == 2529u || rec.type.v == 2509u,
                                    base_scene, now_ms});
                            }
                            road_deck.reroll();
                            build_preview_cache.clear();
                            audio.play_build_sound();
                            haptic(Haptic::Confirm);
                            he_hud.mark_dirty();
                        } else {
                            haptic(Haptic::Reject);
                            ui_state.push_toast(
                                std::string("Cannot place road: ") +
                                    reject_reason_text(bp.verdict),
                                now_ms, true);
                        }
                    }
                }

                std::optional<anno::sim::TileXY> demolish_end;
                if (left_release_map && demolish_dragging && demolish_armed && !driver.is_paused()) {
                    demolish_dragging = false;
                    if (auto end_pick = pick_world_point(pf, lr_x, lr_y)) {
                        if (touch_used) {
                            touch_demolish = std::pair{demolish_drag_start, end_pick->tile};
                        } else {
                            demolish_end = end_pick->tile;
                        }
                    }
                }
                if (!demolish_armed) {
                    touch_demolish.reset();
                }
                if (touch_demolish_go && touch_demolish && !driver.is_paused()) {
                    demolish_drag_start = touch_demolish->first;
                    demolish_end = touch_demolish->second;
                    touch_demolish.reset();
                }
                touch_demolish_go = false;
                if (demolish_end) {
                    {
                        const auto dr = anno::app::field_drag_rect(demolish_drag_start,
                                                                   *demolish_end, 24u);
                        const bool single_click = (dr.w == 1u && dr.h == 1u);
                        std::map<anno::sim::CityRef, std::vector<anno::sim::TileXY>> by_city;
                        std::size_t unowned_count = 0;
                        for (const auto& t : dr.tiles) {
                            auto cref = driver.strict_own_city_at_tile(t);
                            if (!cref) {
                                ++unowned_count;
                                continue;
                            }
                            if (!driver.tile_demolishable(t, single_click)) {
                                continue;
                            }
                            by_city[*cref].push_back(t);
                        }
                        if (!by_city.empty()) {
                            bool all_trees = true;
                            if (const auto* wref = driver.world()) {
                                for (const auto& [cref, tiles] : by_city) {
                                    (void)cref;
                                    for (const auto& t : tiles) {
                                        const auto* isl = wref->island_at(t.x, t.y);
                                        const anno::sim::Slot ti =
                                            isl ? isl->tile_index(t.x, t.y) : anno::sim::kNoSlot;
                                        const std::uint32_t oid =
                                            (ti != anno::sim::kNoSlot) ? isl->tiles.object(ti) : 0u;
                                        const auto* bt =
                                            (oid != 0u && oid <= 0xFFFFu)
                                                ? wref->types().find(anno::sim::TypeId{oid})
                                                : nullptr;
                                        const bool is_light_clear =
                                            bt != nullptr &&
                                            ((!wref->config().layout.list_for(bt->prodtype).has_value() &&
                                              (bt->prodtype == 225u || bt->prodtype == 226u ||
                                               (!bt->output_goods.empty() &&
                                                bt->output_goods[0] == 70u))) ||
                                             (bt->flags_word & anno::sim::kRoadFlag) != 0u ||
                                             anno::sim::is_road_family(*bt));
                                        if (!is_light_clear) {
                                            all_trees = false;
                                            break;
                                        }
                                    }
                                    if (!all_trees) {
                                        break;
                                    }
                                }
                            } else {
                                all_trees = false;
                            }
                            for (const auto& [cref, tiles] : by_city) {
                                anno::sim::DemolishCmd dc;
                                dc.city = cref;
                                dc.tiles = tiles;
                                driver.submit_command(dc);
                            }
                            if (all_trees) {
                                audio.play_tree_clear_sound();
                            } else {
                                audio.play_demolish_sound();
                            }
                            haptic(Haptic::Confirm);
                            he_hud.mark_dirty();
                        } else if (unowned_count == dr.tiles.size()) {
                            haptic(Haptic::Reject);
                            ui_state.push_toast(
                                anno::ui::is_german()
                                    ? "Nichts im eigenen Gebiet zum Abrei\xC3\x9F" "en"
                                    : "Nothing inside your territory to demolish",
                                now_ms, true);
                        }
                    }
                }

                if (right_click_chrome_release && !driver.is_paused()) {
                    if (founding_armed_ship) {
                        founding_armed_ship.reset();
                        dismiss_founding_prompt_toasts();
                        he_hud.mark_dirty();
                    } else if (armed_build_type || demolish_armed) {
                        disarm_tools();
                    } else if (in_game_he && he_hud.construction_open) {
                        he_hud.construction_open = false;
                        he_hud.placement_open = false;
                        if (he_hud.tabs) {
                            he_hud.tabs->overview();
                        }
                        he_hud.mark_dirty();
                    }
                }

                if (right_click_release && !driver.is_paused()) {
                    if (founding_armed_ship) {
                        founding_armed_ship.reset();
                        dismiss_founding_prompt_toasts();
                        he_hud.mark_dirty();
                    } else if (armed_build_type || demolish_armed) {
                        disarm_tools();
                    } else if (in_game_he && he_hud.construction_open) {
                        he_hud.construction_open = false;
                        he_hud.placement_open = false;
                        if (he_hud.tabs) {
                            he_hud.tabs->overview();
                        }
                        he_hud.mark_dirty();
                    } else if (driver.world() == nullptr) {
                        // Nobody to give an order to.
                    } else if (!selected_units.empty()) {
                        const auto rhit = he_hud.ok
                                              ? he_hud.hit_test(win_w, win_h,
                                                                ui_state.graphics.ui_scale, rc_x,
                                                                rc_y, driver.is_paused(), &game_hud)
                                              : anno::app::UiHit{};
                        if (!rhit.chrome) {
                            // Right-clicking own ship with land unit(s) selected boards directly
                            // if within 14 tiles, else marches them to the shore closest to it.
                            std::optional<anno::sim::FigureId> rclick_ship;
                            for (const auto& f : figs) {
                                if (!f.is_ship || f.owner != driver.local_player()) {
                                    continue;
                                }
                                if (auto b = figures.hit_box(f, pf, cam_rot);
                                    b && rc_x >= b->x0 - 8 && rc_x <= b->x1 + 8 &&
                                    rc_y >= b->y0 - 8 && rc_y <= b->y1 + 8) {
                                    rclick_ship = f.id;
                                    break;
                                }
                            }
                            bool boarded_now = false;
                            if (rclick_ship && driver.world() != nullptr) {
                                if (auto sh_it = driver.world()->figures().by_id.find(*rclick_ship);
                                    sh_it != driver.world()->figures().by_id.end() &&
                                    sh_it->second < driver.world()->figures().list.slots.size() &&
                                    driver.world()->figures().list.slots[sh_it->second].has_value()) {
                                    const auto& sh_ref =
                                        *driver.world()->figures().list.slots[sh_it->second];
                                    const std::int64_t r2 = (16LL * 256LL) * (16LL * 256LL);
                                    bool any_close = false;
                                    for (const auto uid : selected_units) {
                                        if (auto uit = driver.world()->figures().by_id.find(uid);
                                            uit != driver.world()->figures().by_id.end() &&
                                            uit->second <
                                                driver.world()->figures().list.slots.size() &&
                                            driver.world()
                                                ->figures()
                                                .list.slots[uit->second]
                                                .has_value()) {
                                            const auto& ur =
                                                *driver.world()->figures().list.slots[uit->second];
                                            const std::int64_t dx =
                                                static_cast<std::int64_t>(sh_ref.pos.x) - ur.pos.x;
                                            const std::int64_t dy =
                                                static_cast<std::int64_t>(sh_ref.pos.y) - ur.pos.y;
                                            if (dx * dx + dy * dy <= r2) {
                                                any_close = true;
                                                break;
                                            }
                                        }
                                    }
                                    if (any_close) {
                                        anno::sim::DisembarkScoutPayload dp;
                                        dp.ship = *rclick_ship;
                                        driver.submit_command(
                                            anno::sim::make_disembark_scout_cmd(dp));
                                        selected_units.clear();
                                        ui_state.push_toast("Units boarding ship.", now_ms);
                                        audio.play_ship_sound();
                                        he_hud.mark_dirty();
                                        boarded_now = true;
                                    } else {
                                        for (const auto uid : selected_units) {
                                            anno::sim::MoveLandUnitPayload mp;
                                            mp.unit = uid;
                                            mp.target_x = sh_ref.pos.x / 256;
                                            mp.target_y = sh_ref.pos.y / 256;
                                            driver.submit_command(
                                                anno::sim::make_move_land_unit_cmd(mp));
                                        }
                                        ui_state.push_toast(
                                            "Moving to shore toward ship — right-click ship or press [G] when within 16 tiles to board.",
                                            now_ms);
                                        audio.play_ui_click();
                                        boarded_now = true;
                                    }
                                }
                            }
                            if (!boarded_now) {
                                if (auto rpick = pick_world_point(pf, rc_x, rc_y)) {
                                    const bool shift_queue =
                                        (SDL_GetModState() & SDL_KMOD_SHIFT) != 0;
                                    const auto goals = anno::app::group_targets(
                                        standing_tiles(selected_units), rpick->tile, 1);
                                    std::size_t max_q_len = 0u;
                                    for (std::size_t idx = 0; idx < selected_units.size(); ++idx) {
                                        const auto uid = selected_units[idx];
                                        const auto [tx, ty] = goals[idx];
                                        bool unit_busy = false;
                                        if (shift_queue && driver.world() != nullptr) {
                                            if (const auto* uf = anno::sim::find_figure(
                                                    driver.world()->figures(), uid);
                                                uf != nullptr) {
                                                unit_busy =
                                                    (uf->transport.step ==
                                                         anno::sim::TransportStep::ToSource &&
                                                     !uf->transport.route.empty()) ||
                                                    !waypoint_queues[uid].empty();
                                            }
                                        }
                                        if (shift_queue && unit_busy) {
                                            auto& q = waypoint_queues[uid];
                                            if (q.size() < 16u) {
                                                q.push_back(QueuedWaypoint{
                                                    tx, ty, tx * 256 + 128, ty * 256 + 128, false,
                                                    false});
                                            }
                                            max_q_len = std::max(max_q_len, q.size());
                                        } else {
                                            waypoint_queues.erase(uid);
                                            waypoint_dispatch_ms.erase(uid);
                                            anno::sim::MoveLandUnitPayload mp;
                                            mp.unit = uid;
                                            mp.target_x = tx;
                                            mp.target_y = ty;
                                            driver.submit_command(
                                                anno::sim::make_move_land_unit_cmd(mp));
                                            if (driver.is_multiplayer()) {
                                                waypoint_dispatch_ms[uid] = now_ms;
                                            }
                                        }
                                    }
                                    if (max_q_len > 0u) {
                                        ui_state.push_toast(
                                            (anno::ui::is_german() ? "Wegpunkt eingereiht ("
                                                                   : "Waypoint queued (") +
                                                std::to_string(max_q_len) + ")",
                                            now_ms, false, 1800);
                                    }
                                    audio.play_unit_order_sound();
                                }
                            }
                        }
                    } else if (selected_ship) {
                        const auto rhit = he_hud.ok
                                              ? he_hud.hit_test(win_w, win_h,
                                                                ui_state.graphics.ui_scale, rc_x,
                                                                rc_y, driver.is_paused(), &game_hud)
                                              : anno::app::UiHit{};
                        if (!rhit.chrome) {
                            if (auto rpick = pick_world_point(pf, rc_x, rc_y)) {
                                const auto& wref = *driver.world();
                                const auto ships = fleet();
                                std::size_t queued = 0;
                                // At once, or with Shift after what the ship still has to do.
                                const auto order = [&](anno::sim::FigureId ship,
                                                       const QueuedWaypoint& wp) {
                                    const auto* sf = anno::sim::find_figure(wref.figures(), ship);
                                    auto& q = waypoint_queues[ship];
                                    if ((SDL_GetModState() & SDL_KMOD_SHIFT) != 0 && sf != nullptr &&
                                        sf->nav.has_value() &&
                                        (sf->nav->order.has_value() || !q.empty())) {
                                        if (q.size() < 16u) {
                                            q.push_back(wp);
                                        }
                                        queued = std::max(queued, q.size());
                                        return;
                                    }
                                    waypoint_queues.erase(ship);
                                    waypoint_dispatch_ms.erase(ship);
                                    if (wp.is_attack) {
                                        driver.submit_command(anno::sim::make_attack_move_cmd(
                                            {ship, wp.tile_x, wp.tile_y, 0u}));
                                    } else {
                                        anno::sim::MoveCmd mc;
                                        mc.ship = ship;
                                        mc.target_x_q8 = wp.x_q8;
                                        mc.target_y_q8 = wp.y_q8;
                                        driver.submit_command(mc);
                                    }
                                    if (driver.is_multiplayer()) {
                                        waypoint_dispatch_ms[ship] = now_ms;
                                    }
                                };
                                // Right-clicking a hostile ship or coastal building sends the armed
                                // ships to a naval attack/broadside standoff (kWireAttackMove =
                                // 0xF105).
                                std::vector<anno::sim::FigureId> armed;
                                for (const auto id : ships) {
                                    if (const auto* sf = anno::sim::find_figure(wref.figures(), id);
                                        sf != nullptr && sf->owner == driver.local_player() &&
                                        std::min(sf->cargo_88, anno::sim::ship_max_cannons(
                                                                   wref.types(), sf->kind)) > 0u) {
                                        armed.push_back(id);
                                    }
                                }
                                std::optional<QueuedWaypoint> target;
                                if (!armed.empty()) {
                                    bool hit_ship = false;
                                    if (const auto rfig = figures.pick_published(
                                            rc_x, rc_y, pf, driver.local_player(), cam_rot,
                                            &hit_ship);
                                        rfig && hit_ship) {
                                        if (const auto* tship =
                                                anno::sim::find_figure(wref.figures(), *rfig);
                                            tship != nullptr &&
                                            tship->owner != driver.local_player() &&
                                            !tship->expiry_stamp.has_value()) {
                                            target = QueuedWaypoint{
                                                tship->pos.x >> 8, tship->pos.y >> 8, tship->pos.x,
                                                tship->pos.y, true, true};
                                        }
                                    }
                                    if (!target) {
                                        const auto hit = driver.building_at_tile(rpick->tile);
                                        const auto* isl =
                                            wref.island_at(rpick->tile.x, rpick->tile.y);
                                        const anno::sim::City* city = nullptr;
                                        if (hit && isl != nullptr) {
                                            if (const auto key = isl->cache.by_id.find(*hit);
                                                key != isl->cache.by_id.end()) {
                                                city = isl->city(key->second.city.city);
                                            }
                                        }
                                        if (city != nullptr && city->owner != driver.local_player()) {
                                            target = QueuedWaypoint{rpick->tile.x, rpick->tile.y,
                                                                    rpick->x_q8, rpick->y_q8, true,
                                                                    true};
                                        }
                                    }
                                }
                                if (target) {
                                    for (const auto id : armed) {
                                        order(id, *target);
                                    }
                                    audio.play_ship_order_sound(/*attack=*/true);
                                } else {
                                    const auto goals = anno::app::group_targets(
                                        standing_tiles(ships), rpick->tile, 4);
                                    for (std::size_t i = 0; i < ships.size(); ++i) {
                                        const auto at = driver.snap_ship_move_target(goals[i]);
                                        const bool exact = ships.size() == 1u && at == rpick->tile;
                                        order(ships[i],
                                              QueuedWaypoint{
                                                  at.x, at.y, exact ? rpick->x_q8 : at.x * 256 + 128,
                                                  exact ? rpick->y_q8 : at.y * 256 + 128, true,
                                                  false});
                                    }
                                    if (queued > 0u) {
                                        ui_state.push_toast(
                                            (anno::ui::is_german() ? "Wegpunkt eingereiht ("
                                                                   : "Waypoint queued (") +
                                                std::to_string(queued) + ")",
                                            now_ms, false, 1800);
                                    }
                                    audio.play_ship_order_sound(/*attack=*/false);
                                }
                            }
                        }
                    }
                }
            } else if (left_release_map) {
                build_dragging = false;
                field_dragging = false;
                house_dragging = false;
                demolish_dragging = false;
                box_dragging = false;
            }

            // A minimap or city click can jump after the input snapshot. Draw and pick
            // the destination immediately. A pure rotation can reuse the symmetric box.
            const auto [dest_tx, dest_ty] = camera_world_tile();
            const bool jumped = std::abs(dest_tx - cam_tx_d) > 1e-6 ||
                                std::abs(dest_ty - cam_ty_d) > 1e-6;
            if (cam_rot != frame_start_rot || jumped) {
                scene = resolve_render_scene(base_scene);
                if (jumped) {
                    raw_figs = snapshot_at(dest_tx, dest_ty);
                }
                figs = rotate_snapshots_for_view(raw_figs, world_w, world_h, cam_rot);
                ghost_sprites.clear();
                ghost_covers.clear();
                ghost_patch_island.reset();
                if (scene) {
                    const auto fv_rot = compute_frame_view(
                        cam_cx, cam_cy, static_cast<std::uint32_t>(win_w),
                        static_cast<std::uint32_t>(win_h), zoom_scale);
                    *frame_pf = anno::app::pointer_frame(
                        fv_rot.view, fv_rot.resample_ptr(), zoom_group, static_cast<double>(tw_px),
                        static_cast<double>(th_px), scene, win_w, win_h);
                    hover_pick = (mouse_x >= 0 && mouse_y >= 0)
                                     ? pick_world_point(pf, mouse_x, mouse_y)
                                     : std::nullopt;
                    hold_touch_spot();
                }
                frame_start_rot = cam_rot;
            }

            // World-space overlays strictly under HUD chrome (territory dim, buoys, ore badges,
            // selected box, AND real building/road sprite ghosts + authentic footprint/radius outlines!)
            auto to_view_fp = [&](int wx, int wy, std::uint32_t fw, std::uint32_t fh) {
                return anno::app::world_to_view_rect(wx, wy, static_cast<int>(fw),
                                                     static_cast<int>(fh), world_w, world_h,
                                                     cam_rot);
            };
            auto to_view_tile_xy = [&](anno::sim::TileXY wt) {
                return anno::app::world_to_view_tile(wt, world_w, world_h, cam_rot);
            };
            auto to_view_rot = [&](std::uint8_t r) {
                return anno::app::world_to_view_rot4(r, cam_rot);
            };
            auto emit_view_ghost = [&](anno::sim::TypeId tid, std::uint8_t wrot, int wx, int wy,
                                       std::optional<std::uint8_t> h_ov = std::nullopt,
                                       bool depth_clip = false, int tree_margin = 0,
                                       bool replace_any = false, std::uint8_t ghost_mode = 1u,
                                       bool suppress_cover = true) {
                const auto fp_sz = scene->anlagen.footprint(tid.v).value_or(
                    std::pair<std::uint8_t, std::uint8_t>{std::uint8_t{1}, std::uint8_t{1}});
                const bool odd = (wrot & 1u) != 0u;
                const int fw = odd ? fp_sz.second : fp_sz.first;
                const int fh = odd ? fp_sz.first : fp_sz.second;
                const auto vr = anno::app::world_to_view_rect(wx, wy, fw, fh, world_w, world_h,
                                                              cam_rot);
                const std::uint8_t vrot = to_view_rot(wrot);
                if (suppress_cover) {
                    add_ghost_cover(*scene, tid.v, vr.x, vr.y, vrot, tree_margin, replace_any);
                }
                // U-11: freeze crop/tree growth ghosts at stage 0 (sapling/sprout) instead of
                // cycling through mature growth artwork via wall-clock time.
                const bool freeze_growth =
                    driver.registry() != nullptr &&
                    driver.registry()->crop_info(tid).is_crop_family;
                const std::uint64_t preview_ms = (freeze_growth || ghost_mode != 0u) ? 0u : now_ms;
                const bool static_only = (ghost_mode != 0u);
                if (auto prev = anno::app::make_type_preview(
                        *scene, tid, vrot, {vr.x, vr.y}, zoom_group, preview_ms, h_ov,
                        static_only)) {
                    for (auto& sp : prev->sprites) {
                        sp.ghost_mode = ghost_mode;
                    }
                    if (depth_clip) {
                        ensure_overlay_copied();
                        if (draw_depth_clipped_preview_under(ui_overlay, pf, *scene, prev->sprites,
                                                             zoom_group)) {
                            return;
                        }
                    }
                    ghost_sprites.insert(ghost_sprites.end(), prev->sprites.begin(),
                                         prev->sprites.end());
                }
            };

            if (ui_state.overlay == anno::ui::InGameOverlay::None ||
                ui_state.overlay == anno::ui::InGameOverlay::TradeRoutePanel) {
                if (game_hud.selected_ship && game_hud.selected_ship->route_stop_tiles.size() >= 2) {
                    auto stops = game_hud.selected_ship->route_stop_tiles;
                    if ((cam_rot & 3u) != 0u) {
                        for (auto& st : stops) {
                            st = to_view_tile_xy(st);
                        }
                    }
                    draw_trade_route_buoys_under(ui_overlay, pf, stops,
                                                 game_hud.selected_ship->freight_suspended,
                                                 ensure_overlay_copied);
                }
            }
            if (!is_modal_overlay(ui_state.overlay)) {
                // Keep newly committed buildings visible opaque until base_scene advances.
                if (!pending_commit_ghosts.empty()) {
                    pending_commit_ghosts.erase(
                        std::remove_if(pending_commit_ghosts.begin(), pending_commit_ghosts.end(),
                                       [&](const PendingCommitGhost& pg) {
                                           return pg.submit_scene.lock() != base_scene ||
                                                  now_ms > pg.submit_ms + 500u;
                                       }),
                        pending_commit_ghosts.end());
                    for (const auto& pg : pending_commit_ghosts) {
                        emit_view_ghost(pg.rec.type, pg.rec.rotation, pg.rec.x, pg.rec.y, pg.h_ov,
                                        pg.clip_coastal, 0, false, /*ghost_mode=*/0u,
                                        /*suppress_cover=*/true);
                    }
                }
                if (armed_build_type.has_value() || founding_armed_ship.has_value() ||
                    demolish_armed) {
                    range_overlay.dim_mode = anno::render::RangeOverlaySpec::DimMode::Territory;
                }
                std::optional<anno::app::GameSessionDriver::FoundPreviewResult> active_fp;
                if (founding_armed_ship && !pointer_on_ui && hover_pick) {
                    active_fp = driver.evaluate_found_preview(*founding_armed_ship,
                                                              hover_pick->tile, build_rot);
                }

                std::vector<std::pair<int, int>> placed_ore_badges;
                // Hide dense world-space ore text labels when zoomed all the way out to prevent
                // piling, and cull strictly against the right sidebar / minimap curl bounds.
                const bool show_ore_badges = !(zoom_group >= 2u && zoom_scale < 0.85);
                int map_right_px = win_w;
                int minimap_curl_left_px = 0;
                int minimap_curl_bottom_px = 0;
                if (in_game_he && he_hud.ok) {
                    const auto ht_ore = he_hud.transform(win_w, win_h, ui_state.graphics.ui_scale);
                    map_right_px = std::max(0, win_w - static_cast<int>(std::lround(245.0 * ht_ore.k)));
                    minimap_curl_left_px =
                        std::max(0, win_w - static_cast<int>(std::lround(279.0 * ht_ore.k)));
                    minimap_curl_bottom_px = static_cast<int>(std::lround(108.0 * ht_ore.k));
                }
                if (show_ore_badges) {
                    for (auto& ore : driver.discovered_ore_markers()) {
                        if ((cam_rot & 3u) != 0u) {
                            const auto vt = to_view_tile_xy({ore.x, ore.y});
                            ore.x = vt.x;
                            ore.y = vt.y;
                        }
                        if (auto pos = ore_badge_position(ui_overlay, pf, ore, map_right_px,
                                                          minimap_curl_left_px,
                                                          minimap_curl_bottom_px)) {
                            // Deterministically stagger adjacent badges using full pill width (~104px)
                            // so Rock Salt / Marble / Iron labels never pile on top of each other.
                            for (int tries = 0; tries < 5; ++tries) {
                                bool collides = false;
                                for (const auto& prev : placed_ore_badges) {
                                    if (std::abs(pos->first - prev.first) < 104 &&
                                        std::abs(pos->second - prev.second) < 28) {
                                        collides = true;
                                        break;
                                    }
                                }
                                if (!collides || pos->second <= 48) {
                                    break;
                                }
                                pos->second -= 28;
                            }
                            placed_ore_badges.push_back(*pos);
                            anno::app::UiTexCache* tex =
                                he_hud.tex_cache ? &*he_hud.tex_cache : nullptr;
                            if (use_gpu) {
                                const auto& badge = ore_badge(ore, tex);
                                markers.push_back({.image = &badge.image,
                                                   .x = pos->first - badge.anchor_x,
                                                   .y = pos->second - badge.anchor_y});
                            } else {
                                ensure_overlay_copied();
                                draw_ore_badge_under(ui_overlay, *pos, ore, tex);
                            }
                        }
                    }
                }
                // Draw Shift+Right-Click queued waypoint path & numbered beacons for selected ship/unit.
                if (!waypoint_queues.empty() && !actively_panning && driver.world() != nullptr) {
                    const std::optional<anno::sim::FigureId> wp_fid =
                        selected_ship ? selected_ship
                                      : (!selected_units.empty()
                                             ? std::optional<anno::sim::FigureId>{selected_units.front()}
                                             : std::nullopt);
                    if (wp_fid) {
                        if (const auto wq_it = waypoint_queues.find(*wp_fid);
                            wq_it != waypoint_queues.end() && !wq_it->second.empty()) {
                            const double sc_wp = pf.map.scale > 0.0 ? pf.map.scale : 1.0;
                            const double lift_wp = anno::render::pick_geometry(pf.group, 1.0).lift;
                            auto project_wp = [&](double wx, double wy) -> std::pair<int, int> {
                                double vx = wx, vy = wy;
                                if ((cam_rot & 3u) != 0u && world_w > 0 && world_h > 0) {
                                    std::tie(vx, vy) = anno::app::world_to_view_pt(
                                        wx, wy, world_w, world_h, cam_rot);
                                }
                                const auto [sx, sy] = tile_to_scene_px(vx, vy, pf.group);
                                const double z =
                                    pf.scene
                                        ? pf.scene
                                              ->ground_height(static_cast<float>(vx),
                                                              static_cast<float>(vy))
                                              .value_or(0.0f)
                                        : 0.0;
                                return {
                                    static_cast<int>(std::lround((sx - pf.map.x0) * sc_wp)),
                                    static_cast<int>(
                                        std::lround((sy - z * lift_wp - pf.map.y0) * sc_wp))};
                            };
                            ensure_overlay_copied();
                            anno::ui::UiCanvas wpc(ui_overlay);
                            std::optional<std::pair<int, int>> prev_pt;
                            if (const auto* wf =
                                    anno::sim::find_figure(driver.world()->figures(), *wp_fid)) {
                                prev_pt = project_wp(static_cast<double>(wf->pos.x) / 256.0,
                                                     static_cast<double>(wf->pos.y) / 256.0);
                            }
                            std::size_t wp_num = 1u;
                            for (const auto& wp : wq_it->second) {
                                const auto pt = project_wp(static_cast<double>(wp.x_q8) / 256.0,
                                                           static_cast<double>(wp.y_q8) / 256.0);
                                const anno::ui::Color col =
                                    wp.is_attack ? anno::ui::Color{240, 82, 64, 220}
                                                 : anno::ui::Color{245, 214, 96, 220};
                                if (prev_pt) {
                                    const int dx = pt.first - prev_pt->first;
                                    const int dy = pt.second - prev_pt->second;
                                    const int steps = std::max(1, std::max(std::abs(dx), std::abs(dy)) / 10);
                                    for (int s = 1; s < steps; ++s) {
                                        const int px = prev_pt->first + (dx * s) / steps;
                                        const int py = prev_pt->second + (dy * s) / steps;
                                        if (px >= 2 && py >= 2 && px < map_right_px - 2 &&
                                            py < static_cast<int>(ui_overlay.height) - 2) {
                                            wpc.fill_rect(anno::ui::Rect{px - 1, py - 1, 3, 3},
                                                          anno::ui::Color{col.r, col.g, col.b, 175});
                                        }
                                    }
                                }
                                if (pt.first >= 12 && pt.second >= 12 &&
                                    pt.first < map_right_px - 12 &&
                                    pt.second < static_cast<int>(ui_overlay.height) - 12) {
                                    const anno::ui::Rect box{pt.first - 8, pt.second - 8, 16, 16};
                                    wpc.fill_rect(box, anno::ui::Color{24, 20, 14, 210});
                                    wpc.stroke_rect(box, col, 1);
                                    wpc.draw_text_centered(box, std::to_string(wp_num), col, 1,
                                                           false);
                                }
                                prev_pt = pt;
                                ++wp_num;
                            }
                        }
                    }
                }
                if (game_hud.selected_building) {
                    const auto& sb = *game_hud.selected_building;
                    const auto vr = to_view_fp(sb.tile_x, sb.tile_y, sb.footprint_w, sb.footprint_h);
                    if (sb.is_shipyard && pf.scene) {
                        // Authentic HE translucent cyan highlight rendered directly on the sea
                        // surface (strictly beneath buildings, cranes, roofs, and ships).
                        gpu_water_highlights = collect_shipyard_water_highlights(
                            pf.scene.get(), vr.x, vr.y, vr.w, vr.h);
                    }
                    // Analytic yellow footprint outline drawn in Pass 2c (zero ui_overlay upload,
                    // stays rock-solid during WASD/RMB pan and across uneven terrain).
                    range_overlay.has_selected_fp = true;
                    range_overlay.fp_x0 = vr.x;
                    range_overlay.fp_y0 = vr.y;
                    range_overlay.fp_x1 = vr.x + vr.w;
                    range_overlay.fp_y1 = vr.y + vr.h;

                    const std::uint32_t rad = sb.influence_radius > 0
                                                  ? sb.influence_radius
                                                  : (sb.is_market_or_kontor ? 14u : 0u);
                    // Show service/work influence disc on selected own buildings including Houses
                    // (Pionierhaus..Aristokratenhaus highlight relevant public & market buildings).
                    if (sb.is_own && !armed_build_type && !founding_armed_ship && rad > 0u) {
                        const auto* world = driver.world();
                        const std::uint32_t clamped_r = std::min(rad, 64u);
                        const bool enhanced_house =
                            sb.is_house && world && world->rules().forestry_claim_hygiene;
                        const auto view_area = anno::sim::search_disc(
                            {vr.x, vr.y}, static_cast<std::uint32_t>(vr.w),
                            static_cast<std::uint32_t>(vr.h), clamped_r, enhanced_house);
                        anno::app::fill_range_disc(range_overlay, view_area);
                        const auto world_area = anno::sim::search_disc(
                            {sb.tile_x, sb.tile_y}, sb.footprint_w, sb.footprint_h, clamped_r,
                            enhanced_house);
                        if (sb.is_market_or_kontor) {
                            // Selected Market/Kontor keeps combined owned city territory lit (HE
                            // parity) and shows its disc border without highlighting buildings.
                            range_overlay.dim_mode =
                                anno::render::RangeOverlaySpec::DimMode::Territory;
                        } else {
                            // Selected non-market ranged buildings (Chapel, Tavern, Stall,
                            // Forester, School, Doctor, Tower, etc.): darken everything outside
                            // their range ONLY when selected and highlight only affected buildings.
                            range_overlay.dim_mode =
                                anno::render::RangeOverlaySpec::DimMode::FocusDisc;
                            if (world != nullptr) {
                                range_buildings_cache.ensure(
                                    *world, driver.local_player(), sb.id, sb.type, world_area,
                                    world_w, world_h, cam_rot, /*include_rim=*/true,
                                    driver.building_generation());
                                range_overlay.buildings = range_buildings_cache.buildings;
                                range_overlay.buildings_rev = range_buildings_cache.rev;
                            }
                        }
                    }
                }

                // Real building/road/Kontor sprite ghosts + authentic outlines (paused during active
                // right-drag/keyboard scrolling so panning never triggers 14.7 MB overlay uploads or
                // synchronous CPU tree-suppression patches, matching HE right-drag scroll feel).
                if (!pointer_on_ui && hover_pick && (!actively_panning || touch_spot)) {
                    const anno::sim::TileXY ht = hover_pick->tile;
                    const anno::sim::TileXY vht = to_view_tile_xy(ht);
                    // Use the live, uncached hover preview so changing the target cannot leave a
                    // stale demolition warning on a different property. Multi-tile drags erase
                    // scenery only. In-place upgrades preserve the market count.
                    const auto preview_market = [&](std::optional<anno::sim::CityRef> ref,
                                                    const anno::sim::BuildingType* added) {
                        const auto* w = driver.world();
                        if (!ref || !w || !w->extension_rules().storage_rules.enabled ||
                            ref->island.v >= w->islands().size() || !w->islands()[ref->island.v]) {
                            return;
                        }
                        const auto& isl = *w->islands()[ref->island.v];
                        const auto* city = isl.city(ref->city);
                        if (!city || city->owner != driver.local_player()) {
                            return;
                        }
                        const auto* type = added;
                        if (!type) {
                            const auto* b = isl.building_at(w->config().layout, ref->city, ht.x, ht.y);
                            type = b ? w->types().find(b->type) : nullptr;
                        }
                        if (!type || !anno::sim::is_storage_market(*type, w->config())) {
                            return;
                        }
                        const auto after = anno::sim::projected_market_capacity_88(
                            *city, w->config(), added != nullptr);
                        std::uint64_t lost = 0;
                        if (after < city->stock.capacity) {
                            for (const auto amount : city->stock.stock) {
                                if (amount > after) lost += amount - after;
                            }
                        }
                        const auto ton = anno::sim::kTon;
                        const bool label_de = anno::ui::is_german();
                        std::string label = (label_de ? "Lager " : "Cap ") +
                                            std::to_string(city->stock.capacity / ton) + " -> " +
                                            std::to_string(after / ton) +
                                            (label_de ? " t je Ware" : " t per good");
                        if (lost > 0) {
                            label += label_de ? "  |  Warenverlust " : "  |  Stock loss ";
                            label += lost < ton ? "<1" : std::to_string(lost / ton);
                            label += " t";
                        }
                        ensure_overlay_copied();
                        anno::ui::UiCanvas preview(ui_overlay);
                        const int hs = hint_scale_for(label, win_w);
                        const int width = preview.measure_text(label, hs) + 18 * hs;
                        const anno::ui::Rect area{
                            std::clamp(mouse_x + 16, 0, std::max(0, win_w - width)),
                            std::max(0, mouse_y - 16 - 24 * hs), width, 24 * hs};
                        preview.fill_rect(area, lost ? anno::ui::Color{123, 36, 24, 244}
                                                     : anno::ui::Color{44, 34, 24, 230});
                        preview.draw_text_centered(area, label, {255, 236, 196, 255}, hs, true);
                    };
                    if (founding_armed_ship) {
                        const auto& fp =
                            active_fp ? *active_fp
                                      : driver.evaluate_found_preview(*founding_armed_ship, ht,
                                                                      build_rot);
                        const auto vr = to_view_fp(fp.placement.x, fp.placement.y, fp.footprint_w,
                                                   fp.footprint_h);
                        const auto proj =
                            make_outline_projection(pf, vht, !hover_pick->ground);
                        target_tool(vr, proj, fp.valid);
                        ensure_overlay_copied();
                        if (fp.valid) {
                            emit_view_ghost(fp.placement.type, fp.resolved_rotation,
                                            fp.placement.x, fp.placement.y, fp.height_byte,
                                            /*depth_clip=*/true, /*tree_margin=*/2);
                            const auto* kbt = driver.registry()
                                                  ? driver.registry()->find(fp.placement.type)
                                                  : nullptr;
                            const std::uint32_t kontor_rad =
                                (kbt != nullptr && kbt->action_radius > 0u) ? kbt->action_radius
                                                                            : 24u;
                            const auto rad_edges = anno::app::radius_outline(
                                {vr.x, vr.y, static_cast<std::uint32_t>(vr.w),
                                 static_cast<std::uint32_t>(vr.h)},
                                kontor_rad);
                            anno::app::draw_range_rgba_under(rad_edges, proj, ui_overlay);
                        } else {
                            if (scene) {
                                add_tree_hide_cover(*scene, vr.x, vr.y, vr.w, vr.h, 2);
                            }
                            const auto fp_edges = anno::app::footprint_outline(
                                {vr.x, vr.y, static_cast<std::uint32_t>(vr.w),
                                 static_cast<std::uint32_t>(vr.h)});
                            (void)anno::app::draw_outline_rgba_under(
                                fp_edges, proj, ui_overlay, anno::app::kGhostOutlineRgb);
                            anno::ui::UiCanvas preview(ui_overlay);
                            const std::string rlabel = reject_reason_text(fp.reject);
                            const int hs = hint_scale_for(rlabel, win_w);
                            const int rw = preview.measure_text(rlabel, hs) + 18 * hs;
                            const anno::ui::Rect rarea{
                                std::clamp(mouse_x + 16, 0, std::max(0, win_w - rw)),
                                std::max(0, mouse_y - 16 - 24 * hs), rw, 24 * hs};
                            preview.fill_rect(rarea, anno::ui::Color{123, 36, 24, 244});
                            preview.draw_text_centered(rarea, rlabel, {255, 236, 196, 255}, hs,
                                                       true);
                        }
                    } else if (armed_build_type) {
                        // Authentic Anno 1503 HE: hide obstructing forest trees within a 2-tile
                        // Chebyshev halo around armed buildings and roads (keep trees visible when
                        // planting forest/crop fields themselves).
                        const bool armed_is_crop_or_tree =
                            driver.registry() != nullptr &&
                            driver.registry()->crop_info(*armed_build_type).is_crop_family;
                        const int hide_trees_r = armed_is_crop_or_tree ? 0 : 2;
                        const auto proj =
                            make_outline_projection(pf, vht, !hover_pick->ground);
                        if (field_dragging && left_down) {
                            // 1:1 Anno 1503 HE rectangular drag preview (reuses same-frame cache
                            // already resolved before he_hud.compose so HUD & ghosts stay in sync).
                            if (!field_drag_cache.valid) {
                                const bool overwrite = (SDL_GetModState() & SDL_KMOD_CTRL) != 0;
                                field_drag_cache.result = driver.evaluate_field_rect_preview(
                                    *armed_build_type, field_drag_start, ht, build_rot, 20u,
                                    overwrite);
                                field_drag_cache.valid = true;
                            }
                            const auto& fr = field_drag_cache.result;
                            ensure_overlay_copied();
                            const auto vr = to_view_fp(fr.rect.x0, fr.rect.y0, fr.rect.w, fr.rect.h);
                            const auto rect_edges = anno::app::footprint_outline(
                                {vr.x, vr.y, static_cast<std::uint32_t>(vr.w),
                                 static_cast<std::uint32_t>(vr.h)});
                            (void)anno::app::draw_outline_rgba_under(
                                rect_edges, proj, ui_overlay,
                                !fr.valid_records.empty() ? 0x5CEB76u
                                                          : 0xE83C30u);
                            // Draw rejected/occupied drag cells with unmistakable outline + X cross
                            if (!fr.rejected_cells.empty()) {
                                for (const auto& rc : fr.rejected_cells) {
                                    const auto rvt = to_view_tile_xy(rc.tile);
                                    const std::uint32_t rgb =
                                        (rc.reason == anno::sim::Reject::CannotAfford)
                                            ? 0xE8A830u
                                            : 0xE83C30u;
                                    const auto ce = anno::app::footprint_outline(
                                        {rvt.x, rvt.y, 1u, 1u});
                                    (void)anno::app::draw_outline_rgba_under(ce, proj, ui_overlay,
                                                                             rgb);
                                    const std::array<anno::app::CornerEdge, 2> cross{
                                        anno::app::CornerEdge{rvt.x, rvt.y, rvt.x + 1, rvt.y + 1},
                                        anno::app::CornerEdge{rvt.x + 1, rvt.y, rvt.x, rvt.y + 1}};
                                    (void)anno::app::draw_outline_rgba_under(cross, proj,
                                                                             ui_overlay, rgb);
                                }
                            }
                            for (const auto& rec : fr.valid_records) {
                                emit_view_ghost(rec.type, rec.rotation, rec.x, rec.y, std::nullopt,
                                                false, hide_trees_r);
                            }
                            // Compact cumulative drag summary with per-reason histogram (Review #12)
                            {
                                std::string dlbl = std::to_string(fr.valid_records.size()) + "x";
                                if (fr.total_gold > 0u) {
                                    dlbl += " (" + std::to_string(fr.total_gold) + "g)";
                                }
                                if (!fr.rejected_cells.empty()) {
                                    struct FieldHistKey {
                                        anno::sim::Reject reason;
                                        bool dry_soil;
                                        bool climate;
                                        bool operator==(const FieldHistKey&) const = default;
                                    };
                                    std::vector<std::pair<FieldHistKey, std::size_t>> hist;
                                    for (const auto& rc : fr.rejected_cells) {
                                        const FieldHistKey k{rc.reason, rc.dry_soil,
                                                             rc.climate_mismatch};
                                        auto hit = std::find_if(
                                            hist.begin(), hist.end(),
                                            [&](const auto& p) { return p.first == k; });
                                        if (hit != hist.end()) {
                                            ++hit->second;
                                        } else {
                                            hist.emplace_back(k, 1u);
                                        }
                                    }
                                    dlbl += " | ";
                                    for (std::size_t hi = 0; hi < hist.size(); ++hi) {
                                        if (hi > 0u) dlbl += ", ";
                                        dlbl += std::to_string(hist[hi].second) + " " +
                                                field_reject_reason_text(hist[hi].first.reason,
                                                                         hist[hi].first.dry_soil,
                                                                         hist[hi].first.climate);
                                    }
                                }
                                anno::ui::UiCanvas dc(ui_overlay);
                                const int hs = hint_scale_for(dlbl, win_w);
                                const int dw = dc.measure_text(dlbl, hs) + 16 * hs;
                                const anno::ui::Rect drect{
                                    std::clamp(mouse_x + 18, 0, std::max(0, win_w - dw)),
                                    std::max(0, mouse_y - 12 - 22 * hs), dw, 22 * hs};
                                dc.fill_rect(drect, !fr.valid_records.empty()
                                                        ? anno::ui::Color{32, 46, 30, 228}
                                                        : anno::ui::Color{96, 32, 24, 232});
                                dc.draw_text_centered(drect, dlbl, {255, 244, 214, 255}, hs, true);
                            }
                        } else if (house_dragging && left_down) {
                            // 1:1 Anno 1503 HE multi-house click-and-drag preview (reuses pre-HUD result)
                            const auto hr_local =
                                frame_house_drag ? std::nullopt
                                                 : std::optional{driver.evaluate_house_drag_preview(
                                                       *armed_build_type, house_drag_start, ht,
                                                       build_rot)};
                            const auto& hr = frame_house_drag ? *frame_house_drag : *hr_local;
                            const std::size_t hr_n = hr.valid_records.size();
                            for (const auto& rec : hr.valid_records) {
                                const int house_tree_r =
                                    (hr_n <= 16u ||
                                     std::max(std::abs(rec.x - ht.x), std::abs(rec.y - ht.y)) <= 6)
                                        ? hide_trees_r
                                        : 0;
                                emit_view_ghost(rec.type, rec.rotation, rec.x, rec.y, std::nullopt,
                                                false, house_tree_r);
                            }
                            // One ring for the last valid house keeps a whole block readable.
                            if (!hr.valid_records.empty() && driver.registry()) {
                                const auto& rec = hr.valid_records.back();
                                if (const auto* bt = driver.registry()->find(rec.type)) {
                                    const auto [fw, fh] = anno::sim::footprint(*bt, rec.rotation);
                                    if (bt->action_radius > 0u) {
                                        const auto rvr = to_view_fp(rec.x, rec.y, fw, fh);
                                        const auto* w_hr = driver.world();
                                        const bool enh =
                                            w_hr && w_hr->rules().forestry_claim_hygiene;
                                        anno::app::fill_range_disc(
                                            range_overlay,
                                            anno::sim::search_disc(
                                                {rvr.x, rvr.y}, static_cast<std::uint32_t>(rvr.w),
                                                static_cast<std::uint32_t>(rvr.h),
                                                std::min(bt->action_radius, 64u), enh));
                                    }
                                }
                            }
                            if (!hr.refused_boxes.empty()) {
                                ensure_overlay_copied();
                                for (const auto& rb : hr.refused_boxes) {
                                    const auto rvr = to_view_fp(static_cast<int>(rb.x0),
                                                                static_cast<int>(rb.y0), rb.w,
                                                                rb.h);
                                    const auto edges = anno::app::footprint_outline(
                                        {rvr.x, rvr.y, static_cast<std::uint32_t>(rvr.w),
                                         static_cast<std::uint32_t>(rvr.h)});
                                    (void)anno::app::draw_outline_rgba_under(
                                        edges, proj, ui_overlay, anno::app::kGhostOutlineRgb);
                                }
                            }
                        } else {
                            const auto start = build_dragging ? build_drag_start : ht;
                            const auto* w_bp = driver.world();
                            std::int64_t bp_gold = game_hud.gold;
                            std::uint32_t bp_wood = game_hud.stock_wood;
                            std::uint32_t bp_tools = game_hud.stock_tools;
                            std::uint32_t bp_bricks = game_hud.stock_bricks;
                            std::uint32_t bp_marble = game_hud.stock_marble;
                            bool bp_free = false;
                            if (w_bp != nullptr) {
                                if (const auto* pl_bp = w_bp->players().find(driver.local_player())) {
                                    bp_gold = pl_bp->money;
                                    bp_free = pl_bp->free_build || w_bp->rules().free_build_cheat;
                                }
                                if (const auto pc = driver.own_city_at_tile(start);
                                    pc && pc->island.v < w_bp->islands().size() &&
                                    w_bp->islands()[pc->island.v].has_value()) {
                                    if (const auto* cbp = w_bp->islands()[pc->island.v]->city(pc->city)) {
                                        auto st_at = [&](std::size_t g) -> std::uint32_t {
                                            return g < cbp->stock.stock.size() ? cbp->stock.stock[g] : 0u;
                                        };
                                        bp_tools = st_at(41u);
                                        bp_wood = st_at(42u);
                                        bp_bricks = st_at(43u);
                                        bp_marble = st_at(44u);
                                    }
                                }
                            }
                            const std::uint64_t sg_bp = driver.scene_generation();
                            const std::uint64_t tg_bp = driver.tile_mutation_generation();
                            const std::uint64_t bg_bp = driver.building_generation();
                            if (!build_preview_cache.valid ||
                                build_preview_cache.type != *armed_build_type ||
                                build_preview_cache.start != start ||
                                build_preview_cache.end != ht ||
                                build_preview_cache.rot != build_rot ||
                                build_preview_cache.scene_gen != sg_bp ||
                                build_preview_cache.tile_gen != tg_bp ||
                                build_preview_cache.bldg_gen != bg_bp ||
                                build_preview_cache.gold != bp_gold ||
                                build_preview_cache.wood != bp_wood ||
                                build_preview_cache.tools != bp_tools ||
                                build_preview_cache.bricks != bp_bricks ||
                                build_preview_cache.marble != bp_marble ||
                                build_preview_cache.free_build != bp_free) {
                                build_preview_cache.type = *armed_build_type;
                                build_preview_cache.start = start;
                                build_preview_cache.end = ht;
                                build_preview_cache.rot = build_rot;
                                build_preview_cache.scene_gen = sg_bp;
                                build_preview_cache.tile_gen = tg_bp;
                                build_preview_cache.bldg_gen = bg_bp;
                                build_preview_cache.gold = bp_gold;
                                build_preview_cache.wood = bp_wood;
                                build_preview_cache.tools = bp_tools;
                                build_preview_cache.bricks = bp_bricks;
                                build_preview_cache.marble = bp_marble;
                                build_preview_cache.free_build = bp_free;
                                build_preview_cache.result = driver.evaluate_build_preview(
                                    *armed_build_type, start, ht, build_rot, &road_deck);
                                build_preview_cache.valid = true;
                            }
                            const auto& bp = build_preview_cache.result;
                            auto get_cached_cart_reach = [&](const anno::sim::Island& isl_q,
                                                             const anno::sim::City& city_q,
                                                             const anno::sim::TypeRegistry& types_q,
                                                             const std::vector<anno::sim::TileXY>& extras,
                                                             bool& out_has_mkt) -> const std::vector<std::uint8_t>& {
                                if (!cart_reach_cache.valid ||
                                    cart_reach_cache.scene_gen != sg_bp ||
                                    cart_reach_cache.tile_gen != tg_bp ||
                                    cart_reach_cache.bldg_gen != bg_bp ||
                                    cart_reach_cache.island_id != isl_q.index.v ||
                                    cart_reach_cache.city_id != city_q.number.v ||
                                    cart_reach_cache.extra_roads != extras) {
                                    cart_reach_cache.scene_gen = sg_bp;
                                    cart_reach_cache.tile_gen = tg_bp;
                                    cart_reach_cache.bldg_gen = bg_bp;
                                    cart_reach_cache.island_id = isl_q.index.v;
                                    cart_reach_cache.city_id = city_q.number.v;
                                    cart_reach_cache.extra_roads = extras;
                                    cart_reach_cache.has_market = false;
                                    cart_reach_cache.reach = anno::app::build_city_cart_road_reach(
                                        isl_q, city_q, types_q, cart_reach_cache.has_market, extras);
                                    cart_reach_cache.valid = true;
                                }
                                out_has_mkt = cart_reach_cache.has_market;
                                return cart_reach_cache.reach;
                            };
                            if (bp.is_road) {
                                anno::app::RoadGhostInputs rgi;
                                rgi.armed_road = true;
                                rgi.pointer_on_chrome = false;
                                rgi.path_len = bp.records.size();
                                anno::sim::RoadPathCheck rpc;
                                rpc.valid_prefix = static_cast<std::uint32_t>(bp.valid_count);
                                rpc.affordable_prefix =
                                    static_cast<std::uint32_t>(bp.affordable_count);
                                rpc.first_refusal = bp.verdict;
                                rgi.verdict = rpc;
                                rgi.previous = prev_ghost_state;
                                rgi.blink_hidden = ghost_blink.hidden();
                                const auto plan = anno::app::plan_road_ghost(rgi);
                                prev_ghost_state = plan.state;
                                if (plan.draw_refusal_box) {
                                    // GPU Pass 2c depth-tested red outline + X cross (zero ui_overlay upload).
                                    range_overlay.fp_kind = 2u;
                                    range_overlay.fp_x0 = vht.x;
                                    range_overlay.fp_y0 = vht.y;
                                    range_overlay.fp_x1 = vht.x + 1;
                                    range_overlay.fp_y1 = vht.y + 1;
                                    // Authentic Anno 1503 HE: hide forest trees in a 2-tile Chebyshev
                                    // radius (5x5 around cursor) even when hovering blocked road tiles.
                                    if (scene) {
                                        add_tree_hide_cover(*scene, vht.x, vht.y, 1, 1, 2);
                                    }
                                } else {
                                        const std::size_t draw_n =
                                            std::min(plan.draw_count, bp.records.size());
                                        for (std::size_t i = 0; i < draw_n; ++i) {
                                            const auto& rec = bp.records[i];
                                            const std::optional<std::uint8_t> h_ov =
                                                (i < bp.record_heights.size())
                                                    ? std::optional<std::uint8_t>{bp.record_heights[i]}
                                                    : std::nullopt;
                                            // Authentic Anno 1503 HE: hide trees within 2-tile Chebyshev
                                            // radius along dragged roads (up to 32 tiles, plus endpoints
                                            // and cursor window on longer drags).
                                            const int road_tree_r =
                                                (draw_n <= 32u || i == 0u || i + 1u == draw_n ||
                                                 std::max(std::abs(rec.x - ht.x),
                                                          std::abs(rec.y - ht.y)) <= 6)
                                                    ? 2
                                                    : 0;
                                            emit_view_ghost(rec.type, rec.rotation, rec.x, rec.y, h_ov,
                                                            rec.type.v == 2529u || rec.type.v == 2509u,
                                                            road_tree_r);
                                        }
                                        // S-04 / HE Audit D-01: Highlight door tiles ONLY for
                                        // buildings that actually use Market/Kontor Layer-3 carts
                                        // (never Taverns/Schools/Chapels/Quarries/Houses/Shipyards),
                                        // depth-tested on terrain in GPU Pass 2c.
                                        if (const auto* w_rd = driver.world();
                                            w_rd != nullptr &&
                                            w_rd->rules().forestry_claim_hygiene &&
                                            draw_n > 0u) {
                                            if (const auto* isl_rd = w_rd->island_at(ht.x, ht.y)) {
                                                std::vector<anno::sim::TileXY> preview_roads;
                                                preview_roads.reserve(draw_n);
                                                for (std::size_t ri = 0; ri < draw_n; ++ri) {
                                                    preview_roads.push_back(anno::sim::TileXY{
                                                        bp.records[ri].x, bp.records[ri].y});
                                                }
                                                for (const auto& c_opt : isl_rd->cities) {
                                                    if (!c_opt ||
                                                        c_opt->owner != driver.local_player()) {
                                                        continue;
                                                    }
                                                    bool has_mkt = false;
                                                    const auto& cart_reach = get_cached_cart_reach(
                                                        *isl_rd, *c_opt, w_rd->types(),
                                                        preview_roads, has_mkt);
                                                    for (const auto& blist : c_opt->index.lists) {
                                                        for (const auto& bsl : blist.slots) {
                                                            if (!bsl) continue;
                                                            if (std::abs(bsl->x - ht.x) > 8 ||
                                                                std::abs(bsl->y - ht.y) > 8) {
                                                                continue;
                                                            }
                                                            const auto* bbt =
                                                                w_rd->types().find(bsl->type);
                                                            if (bbt == nullptr ||
                                                                !anno::app::building_uses_market_cart_road(*bbt)) {
                                                                continue;
                                                            }
                                                            const auto vg_rd =
                                                                anno::sim::VertexGrid::of(*isl_rd);
                                                            if (!ui_state.graphics.show_road_markers ||
                                                                w_rd->any_side_road_access()) {
                                                                continue;
                                                            }
                                                            const auto doors_rd =
                                                                anno::sim::collect_door_tiles(
                                                                    *bbt, bsl->x, bsl->y,
                                                                    bsl->rotation);
                                                            for (const auto& dt : doors_rd) {
                                                                const auto ti =
                                                                    isl_rd->tile_index(dt.x, dt.y);
                                                                if (ti == anno::sim::kNoSlot) {
                                                                    continue;
                                                                }
                                                                const bool hits_market_road =
                                                                    has_mkt &&
                                                                    ti < cart_reach.size() &&
                                                                    cart_reach[ti] != 0u;
                                                                bool door_has_road = hits_market_road;
                                                                if (!door_has_road) {
                                                                    for (const auto& pr : preview_roads) {
                                                                        if (pr.x == dt.x && pr.y == dt.y) {
                                                                            door_has_road = true;
                                                                            break;
                                                                        }
                                                                    }
                                                                    if (!door_has_road) {
                                                                        const std::uint32_t doid =
                                                                            isl_rd->tiles.object(ti);
                                                                        if (const auto* dbt =
                                                                                doid != 0u
                                                                                    ? w_rd->types().find(
                                                                                          anno::sim::TypeId{
                                                                                              doid})
                                                                                    : nullptr;
                                                                            dbt != nullptr &&
                                                                            (anno::sim::is_land_road(*dbt) ||
                                                                             anno::sim::is_road_ramp(*dbt) ||
                                                                             anno::sim::is_road_pier(*dbt) ||
                                                                             dbt->prodtype == 194u ||
                                                                             dbt->prodtype == 195u ||
                                                                             dbt->prodtype == 198u ||
                                                                             dbt->prodtype == 199u ||
                                                                             dbt->prodtype == 200u ||
                                                                             (dbt->flags_word &
                                                                              anno::sim::kRoadFlag) != 0u ||
                                                                             dbt->cls ==
                                                                                 anno::sim::RuntimeClass::Market ||
                                                                             dbt->cls ==
                                                                                 anno::sim::RuntimeClass::MarketCombi)) {
                                                                            door_has_road = true;
                                                                        }
                                                                    }
                                                                }
                                                                if (!door_has_road && vg_rd.ok()) {
                                                                    const auto v00 = vg_rd.at(dt.x, dt.y);
                                                                    const auto v10 = vg_rd.at(dt.x + 1, dt.y);
                                                                    const auto v01 = vg_rd.at(dt.x, dt.y + 1);
                                                                    const auto v11 = vg_rd.at(dt.x + 1, dt.y + 1);
                                                                    if (v00 && v10 && v01 && v11 &&
                                                                        std::min({*v00, *v10, *v01, *v11}) < 32u) {
                                                                        continue;
                                                                    }
                                                                }
                                                                const auto vdt =
                                                                    anno::app::world_to_view_tile(
                                                                        dt, world_w, world_h,
                                                                        cam_rot);
                                                                if (range_overlay.door_tiles.size() < 24u) {
                                                                    range_overlay.door_tiles.push_back(
                                                                        {vdt.x, vdt.y,
                                                                         hits_market_road,
                                                                         door_has_road});
                                                                }
                                                            }
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                            } else if (!bp.records.empty()) {
                                const auto& rec = bp.records[0];
                                const auto vr = to_view_fp(rec.x, rec.y, bp.footprint_w,
                                                           bp.footprint_h);
                                anno::app::GhostInputs gi;
                                gi.armed = true;
                                gi.footprint_empty = (bp.footprint_w == 0 || bp.footprint_h == 0);
                                gi.pointer_on_chrome = false;
                                gi.verdict = bp.verdict;
                                const auto gs = anno::app::ghost_state(gi, prev_ghost_state);
                                target_tool(vr, proj, gs == anno::app::GhostState::Valid);
                                prev_ghost_state = gs;
                                const auto* rbt = driver.registry()
                                                      ? driver.registry()->find(rec.type)
                                                      : nullptr;
                                const bool is_house_preview =
                                    rbt != nullptr &&
                                    rbt->cls == anno::sim::RuntimeClass::House;
                                const std::optional<std::uint8_t> h_ov =
                                    !bp.record_heights.empty()
                                        ? std::optional<std::uint8_t>{bp.record_heights[0]}
                                        : std::nullopt;
                                // Restrict CPU coastal depth-clip to actual coastal class (0x2000)
                                // and bridges so mountain mines (0x3000) stay on the fast GPU path.
                                const bool clip_coastal =
                                    rbt != nullptr &&
                                    ((rbt->flags_word & 0x7000u) == 0x2000u ||
                                     rec.type.v == 2529u || rec.type.v == 2509u);
                                if (gs == anno::app::GhostState::Refused) {
                                    // Depth-tested GPU red footprint + diagonal X AND translucent
                                    // red-tinted building ghost; hide only obstructing forest trees
                                    // in the 2-tile halo (existing buildings/rocks stay visible!).
                                    range_overlay.fp_kind = 2u;
                                    range_overlay.fp_x0 = vr.x;
                                    range_overlay.fp_y0 = vr.y;
                                    range_overlay.fp_x1 = vr.x + vr.w;
                                    range_overlay.fp_y1 = vr.y + vr.h;
                                    if (hide_trees_r > 0 && scene) {
                                        add_tree_hide_cover(*scene, vr.x, vr.y, vr.w, vr.h,
                                                            hide_trees_r);
                                    }
                                    emit_view_ghost(rec.type, rec.rotation, rec.x, rec.y, h_ov,
                                                    clip_coastal, 0, false, /*ghost_mode=*/2u,
                                                    /*suppress_cover=*/false);
                                } else if (gs == anno::app::GhostState::Valid ||
                                           gs == anno::app::GhostState::Unaffordable) {
                                    if (rbt && !bp.snapped_in_place_upgrade) {
                                        preview_market(bp.city, rbt);
                                    }
                                    if (gs == anno::app::GhostState::Unaffordable) {
                                        range_overlay.fp_kind = 3u;
                                        range_overlay.fp_x0 = vr.x;
                                        range_overlay.fp_y0 = vr.y;
                                        range_overlay.fp_x1 = vr.x + vr.w;
                                        range_overlay.fp_y1 = vr.y + vr.h;
                                    }
                                    if (gs == anno::app::GhostState::Valid ||
                                        !ghost_blink.hidden()) {
                                        emit_view_ghost(rec.type, rec.rotation, rec.x, rec.y, h_ov,
                                                        clip_coastal, hide_trees_r,
                                                        bp.snapped_in_place_upgrade,
                                                        /*ghost_mode=*/1u,
                                                        /*suppress_cover=*/true);
                                    }
                                }
                                // In Classic/HE keep the radius visible on an occupied tile; in
                                // Enhanced suppress the cyan disc on refused/occupied tiles so it
                                // never implies a legal placement site right after placing a farm.
                                const bool show_occupied_disc =
                                    !(driver.world() &&
                                      driver.world()->rules().forestry_claim_hygiene) &&
                                    bp.verdict == anno::sim::Reject::Occupied;
                                if (bp.action_radius > 0 &&
                                    (gs != anno::app::GhostState::Refused || show_occupied_disc)) {
                                    const auto* w_prev = driver.world();
                                    const bool enh_house = is_house_preview && w_prev &&
                                                           w_prev->rules().forestry_claim_hygiene;
                                    const auto prev_disc = anno::sim::search_disc(
                                        {vr.x, vr.y}, static_cast<std::uint32_t>(vr.w),
                                        static_cast<std::uint32_t>(vr.h),
                                        std::min(bp.action_radius, 64u), enh_house);
                                    anno::app::fill_range_disc(range_overlay, prev_disc);
                                }
                                    if (gs != anno::app::GhostState::Refused &&
                                        bp.productivity_pct.has_value()) {
                                        ensure_overlay_copied();
                                        const double vcx =
                                            static_cast<double>(vr.x) + static_cast<double>(vr.w) * 0.5;
                                        const double vcy =
                                            static_cast<double>(vr.y) + static_cast<double>(vr.h) * 0.5;
                                        draw_farm_productivity_bar_under(ui_overlay, pf, vcx, vcy,
                                                                         *bp.productivity_pct,
                                                                         bp.fertility_detail);
                                    }
                                    // S-04 / HE Audit D-01: Show exact usable road-connection cells
                                    // ONLY for buildings that actually use Market/Kontor Layer-3
                                    // carts (never Tavern/School/Chapel/Quarry/Shipyard/House),
                                    // depth-tested on terrain in GPU Pass 2c with cached BFS reach.
                                    // With roads allowed on any side there is no cell to point out.
                                    if (ui_state.graphics.show_road_markers &&
                                        gs != anno::app::GhostState::Refused && rbt != nullptr &&
                                        anno::app::building_uses_market_cart_road(*rbt) &&
                                        driver.world() != nullptr &&
                                        !driver.world()->any_side_road_access() &&
                                        driver.world()->rules().forestry_claim_hygiene) {
                                        const auto* w_d = driver.world();
                                        const auto* isl_d = w_d->island_at(rec.x, rec.y);
                                        const auto doors = anno::sim::collect_door_tiles(
                                            *rbt, rec.x, rec.y, rec.rotation);
                                        if (!doors.empty() && isl_d != nullptr) {
                                            bool has_mkt = false;
                                            const std::vector<std::uint8_t>* cart_reach_ptr = nullptr;
                                            if (bp.city) {
                                                if (const auto* cd = isl_d->city(bp.city->city)) {
                                                    static const std::vector<anno::sim::TileXY> kNoExtra;
                                                    cart_reach_ptr = &get_cached_cart_reach(
                                                        *isl_d, *cd, w_d->types(), kNoExtra, has_mkt);
                                                }
                                            }
                                            const auto vg_d = anno::sim::VertexGrid::of(*isl_d);
                                            for (const auto& dt : doors) {
                                                const auto ti = isl_d->tile_index(dt.x, dt.y);
                                                if (ti == anno::sim::kNoSlot) continue;
                                                const bool has_rd =
                                                    has_mkt && cart_reach_ptr != nullptr &&
                                                    ti < cart_reach_ptr->size() &&
                                                    (*cart_reach_ptr)[ti] != 0u;
                                                bool door_has_road = has_rd;
                                                if (!door_has_road) {
                                                    const std::uint32_t doid =
                                                        isl_d->tiles.object(ti);
                                                    if (const auto* dbt =
                                                            doid != 0u
                                                                ? w_d->types().find(
                                                                      anno::sim::TypeId{doid})
                                                                : nullptr;
                                                        dbt != nullptr &&
                                                        (anno::sim::is_land_road(*dbt) ||
                                                         anno::sim::is_road_ramp(*dbt) ||
                                                         anno::sim::is_road_pier(*dbt) ||
                                                         dbt->prodtype == 194u ||
                                                         dbt->prodtype == 195u ||
                                                         dbt->prodtype == 198u ||
                                                         dbt->prodtype == 199u ||
                                                         dbt->prodtype == 200u ||
                                                         (dbt->flags_word & anno::sim::kRoadFlag) !=
                                                             0u ||
                                                         dbt->cls ==
                                                             anno::sim::RuntimeClass::Market ||
                                                         dbt->cls ==
                                                             anno::sim::RuntimeClass::MarketCombi)) {
                                                        door_has_road = true;
                                                    }
                                                }
                                                if (!door_has_road && vg_d.ok()) {
                                                    const auto v00 = vg_d.at(dt.x, dt.y);
                                                    const auto v10 = vg_d.at(dt.x + 1, dt.y);
                                                    const auto v01 = vg_d.at(dt.x, dt.y + 1);
                                                    const auto v11 = vg_d.at(dt.x + 1, dt.y + 1);
                                                    if (v00 && v10 && v01 && v11 &&
                                                        std::min({*v00, *v10, *v01, *v11}) < 32u) {
                                                        continue;
                                                    }
                                                }
                                                const auto vdt = anno::app::world_to_view_tile(
                                                    dt, world_w, world_h, cam_rot);
                                                if (range_overlay.door_tiles.size() < 24u) {
                                                    range_overlay.door_tiles.push_back(
                                                        {vdt.x, vdt.y, has_rd, door_has_road});
                                                }
                                            }
                                        }
                                    }
                            }
                        }
                    } else if (demolish_armed) {
                        ensure_overlay_copied();
                        // Always use per-corner terrain elevation with sea fallback so a drag
                        // starting or ending on water never projects underground beneath land.
                        const auto proj = make_outline_projection(pf, vht, false);
                        if (demolish_dragging && !left_down) {
                            // Released off the map: nothing to show.
                        } else if (demolish_dragging || touch_demolish) {
                            const auto mark = touch_demolish.value_or(
                                std::pair{demolish_drag_start, ht});
                            const auto dr =
                                anno::app::field_drag_rect(mark.first, mark.second, 24u);
                            target_tool(to_view_fp(dr.x0, dr.y0, dr.w, dr.h), proj, true);
                            const bool single_click = (dr.w == 1u && dr.h == 1u);
                            bool any_in_range = false;
                            std::vector<anno::sim::TileXY> preview_vtiles;
                            preview_vtiles.reserve(dr.tiles.size());
                            for (const auto& t : dr.tiles) {
                                const bool tile_ok = driver.tile_demolishable(t, false);
                                if (tile_ok) {
                                    any_in_range = true;
                                    preview_vtiles.push_back(to_view_tile_xy(t));
                                } else if (single_click && driver.tile_demolishable(t, true)) {
                                    any_in_range = true;
                                }
                            }
                            if (single_click) {
                                if (const auto bfp = driver.demolishable_building_footprint(mark.second)) {
                                    any_in_range = true;
                                    const auto bvr = to_view_fp(bfp->x0, bfp->y0, bfp->w, bfp->h);
                                    const auto bedges = anno::app::footprint_outline(
                                        {bvr.x, bvr.y, static_cast<std::uint32_t>(bvr.w),
                                         static_cast<std::uint32_t>(bvr.h)});
                                    (void)anno::app::draw_demolish_marquee_rgba_under(
                                        bedges, proj, ui_overlay, true,
                                        ui_state.graphics.ui_scale);
                                    add_demolish_cover(*scene, bvr.x, bvr.y,
                                                       static_cast<std::uint32_t>(bvr.w),
                                                       static_cast<std::uint32_t>(bvr.h));
                                } else {
                                    const auto vr = to_view_fp(dr.x0, dr.y0, dr.w, dr.h);
                                    const auto edges = anno::app::footprint_outline(
                                        {vr.x, vr.y, static_cast<std::uint32_t>(vr.w),
                                         static_cast<std::uint32_t>(vr.h)});
                                    (void)anno::app::draw_demolish_marquee_rgba_under(
                                        edges, proj, ui_overlay, any_in_range,
                                        ui_state.graphics.ui_scale);
                                }
                            } else {
                                const auto vr = to_view_fp(dr.x0, dr.y0, dr.w, dr.h);
                                const auto edges = anno::app::footprint_outline(
                                    {vr.x, vr.y, static_cast<std::uint32_t>(vr.w),
                                     static_cast<std::uint32_t>(vr.h)});
                                (void)anno::app::draw_demolish_marquee_rgba_under(
                                    edges, proj, ui_overlay, any_in_range,
                                    ui_state.graphics.ui_scale);
                            }
                            if (!preview_vtiles.empty()) {
                                std::sort(preview_vtiles.begin(), preview_vtiles.end(),
                                          [](const auto& a, const auto& b) {
                                              return a.y != b.y ? a.y < b.y : a.x < b.x;
                                          });
                                for (std::size_t i = 0; i < preview_vtiles.size();) {
                                    const std::int32_t ry = preview_vtiles[i].y;
                                    const std::int32_t rx0 = preview_vtiles[i].x;
                                    std::int32_t rx1 = rx0 + 1;
                                    ++i;
                                    while (i < preview_vtiles.size() && preview_vtiles[i].y == ry &&
                                           preview_vtiles[i].x == rx1) {
                                        ++rx1;
                                        ++i;
                                    }
                                    add_demolish_cover(*scene, rx0, ry,
                                                       static_cast<std::uint32_t>(rx1 - rx0), 1u);
                                }
                            }
                        } else {
                            const auto bfp = driver.demolishable_building_footprint(ht);
                            const bool tile_ok = driver.tile_demolishable(ht, false);
                            const bool can_del = bfp.has_value() || tile_ok ||
                                                 driver.tile_demolishable(ht, true);
                            if (can_del) {
                                preview_market(driver.strict_own_city_at_tile(ht), nullptr);
                            }
                            if (bfp) {
                                const auto bvr = to_view_fp(bfp->x0, bfp->y0, bfp->w, bfp->h);
                                add_demolish_cover(*scene, bvr.x, bvr.y,
                                                   static_cast<std::uint32_t>(bvr.w),
                                                   static_cast<std::uint32_t>(bvr.h));
                                const auto edges = anno::app::footprint_outline(
                                    {bvr.x, bvr.y, static_cast<std::uint32_t>(bvr.w),
                                     static_cast<std::uint32_t>(bvr.h)});
                                (void)anno::app::draw_demolish_marquee_rgba_under(
                                    edges, proj, ui_overlay, true, ui_state.graphics.ui_scale);
                            } else {
                                if (tile_ok) {
                                    add_demolish_cover(*scene, vht.x, vht.y, 1u, 1u);
                                }
                                const auto edges =
                                    anno::app::footprint_outline({vht.x, vht.y, 1, 1});
                                (void)anno::app::draw_demolish_marquee_rgba_under(
                                    edges, proj, ui_overlay, can_del, ui_state.graphics.ui_scale);
                            }
                        }
                    }
                }
                // Populate cached view-space territory tile map when Territory dimming is active
                // (rebuilt only on territory/rotation/world change -> zero cost during pan).
                if (range_overlay.dim_mode ==
                    anno::render::RangeOverlaySpec::DimMode::Territory) {
                    territory_map_cache.ensure(driver.territory_view(), driver.world(),
                                               driver.local_player().v, world_w, world_h, cam_rot,
                                               driver.scene_generation());
                    range_overlay.territory_tiles = territory_map_cache.tiles.data();
                    range_overlay.territory_w = territory_map_cache.w;
                    range_overlay.territory_h = territory_map_cache.h;
                    range_overlay.territory_rev = territory_map_cache.rev;
                }
                // Update live hovered/pressed state for the ADDON_FELDERBAUEN (sheaf) auto-plant button.
                {
                    const bool sheaf_vis = in_game_he && !he_hud.construction_open &&
                                           !he_hud.is_info_view() && game_hud.selected_building &&
                                           game_hud.selected_building->is_own &&
                                           game_hud.selected_building->can_auto_plant_fields &&
                                           !game_hud.selected_building->is_house &&
                                           !game_hud.selected_building->is_shipyard &&
                                           !game_hud.selected_building->is_market_or_kontor;
                    const bool sh_hov =
                        sheaf_vis && !actively_panning && hover_hit.chrome && hover_hit.ref &&
                        !ui_res.captures_mouse &&
                        hover_hit.ref->first >= static_cast<double>(anno::app::kAutoPlantBtnX) &&
                        hover_hit.ref->first <
                            static_cast<double>(anno::app::kAutoPlantBtnX +
                                                anno::app::kAutoPlantBtnW) &&
                        hover_hit.ref->second >= static_cast<double>(anno::app::kAutoPlantBtnY) &&
                        hover_hit.ref->second <
                            static_cast<double>(anno::app::kAutoPlantBtnY +
                                                anno::app::kAutoPlantBtnH);
                    const bool sh_prs = sh_hov && left_down;
                    if (sh_hov != he_hud.sel_state.sheaf_hovered ||
                        sh_prs != he_hud.sel_state.sheaf_pressed) {
                        he_hud.sel_state.sheaf_hovered = sh_hov;
                        he_hud.sel_state.sheaf_pressed = sh_prs;
                        he_hud.dirty = true;
                    }
                }
                // Update live hovered ship class inside the Shipyard 3x2 grid so the user's
                // clear lower cost section updates instantaneously on hover without cursor clutter.
                {
                    const std::uint32_t hovered_ship =
                        (in_game_he && !actively_panning && hover_hit.chrome && hover_hit.ref &&
                         !ui_res.captures_mouse)
                            ? anno::app::hover_shipyard_grid_kind(
                                  game_hud, he_hud.construction_open, he_hud.is_info_view(),
                                  hover_hit.ref->first, hover_hit.ref->second)
                            : 0u;
                    if (hovered_ship != he_hud.sel_state.shipyard_hover_kind) {
                        he_hud.sel_state.shipyard_hover_kind = hovered_ship;
                        he_hud.dirty = true;
                    }
                    // Smooth direct click-and-drag on the Kontor Buy/Sell tonnage slider.
                    if (left_down && he_hud.sel_state.trade_draft.slider_dragging &&
                        in_game_he && hover_hit.ref && !ui_res.captures_mouse) {
                        if (anno::app::drag_he_trade_slider(
                                game_hud, he_hud.sel_state, he_hud.construction_open,
                                he_hud.is_info_view(), hover_hit.ref->first)) {
                            he_hud.dirty = true;
                        }
                    }
                }
                // Update live hovered construction-menu cell so the lower sidebar card (and 768p
                // floating tooltip) displays building name + build costs immediately on hover.
                {
                    std::optional<anno::sim::TypeId> hov_bt;
                    bool hov_locked = false;
                    std::string hov_lock_reason;
                    if (in_game_he && !actively_panning && he_hud.construction_open &&
                        !he_hud.placement_open && he_hud.menu && hover_hit.chrome &&
                        hover_hit.ref && !ui_res.captures_mouse) {
                        if (const auto cell_pos = he_hud.menu->cell_at(
                                hover_hit.ref->first, hover_hit.ref->second)) {
                            for (const auto& c : he_hud.construction.cells) {
                                if (c.category == he_hud.open_category && c.col == cell_pos->first &&
                                    c.row == cell_pos->second) {
                                    hov_bt = anno::sim::TypeId{c.id};
                                    const auto elig_now = driver.construction_eligibility();
                                    const auto it = std::lower_bound(
                                        elig_now.begin(), elig_now.end(), *hov_bt,
                                        [](const auto& a, const anno::sim::TypeId& b) {
                                            return a.first < b;
                                        });
                                    hov_locked =
                                        (it == elig_now.end() || it->first != *hov_bt || !it->second);
                                    if (hov_locked) {
                                        hov_lock_reason = driver.unlock_hint(*hov_bt, true);
                                    }
                                    break;
                                }
                            }
                        }
                    }
                    if (hov_bt != he_hud.hovered_build_type ||
                        hov_locked != he_hud.hovered_build_locked ||
                        hov_lock_reason != he_hud.hovered_build_lock_reason) {
                        he_hud.hovered_build_type = hov_bt;
                        he_hud.hovered_build_locked = hov_locked;
                        he_hud.hovered_build_lock_reason = std::move(hov_lock_reason);
                        he_hud.dirty = true;
                    }
                }
                hud_tip.clear();
                if (touch.finger_down()) {
                    tip_until_ms = now_ms + kTouchTipMs;
                    tip_names_buttons = touch.explaining();
                }
                // Live hover tooltip for House need/service gauges, Ship slots/cannons, Market
                // Stands, Production inputs/outputs, and Construction Grid cells (U7: kept beside
                // the sidebar on all resolutions, surviving stationary sidebar hover during pan).
                if (in_game_he && hover_hit.chrome && hover_hit.ref && !ui_res.captures_mouse &&
                    now_ms < tip_until_ms) {
                    std::optional<std::string> tip = anno::app::hover_he_selection_panel(
                        game_hud, he_hud.sel_state, he_hud.construction_open,
                        he_hud.is_info_view(), hover_hit.ref->first, hover_hit.ref->second);
                    if (!tip && !he_hud.fertility_row.shown().empty()) {
                        const auto ht_tf =
                            he_hud.transform(win_w, win_h, ui_state.graphics.ui_scale);
                        if (const auto hu = ht_tf.to_ui(static_cast<double>(mouse_x),
                                                        static_cast<double>(mouse_y))) {
                            const auto pl = anno::app::place_hud(he_hud.hud, ht_tf.ui_w, ht_tf.ui_h);
                            const auto& segs = he_hud.fertility_row.shown();
                            const auto& pcts = he_hud.fertility_row.shown_pct();
                            const std::size_t n_slots = std::min(
                                segs.size(), anno::app::fertility_slot_count(he_hud.hud));
                            for (std::size_t k = 0; k < n_slots; ++k) {
                                const auto* el = he_hud.hud.element(anno::app::fertility_slot_name(k));
                                if (el == nullptr) {
                                    continue;
                                }
                                const auto [ex, ey] = pl.place(el->anchor, el->pos_x, el->pos_y);
                                if (hu->first >= ex && hu->first < ex + 32 &&
                                    hu->second >= ey && hu->second < ey + 30) {
                                    const anno::sim::GoodsId cg =
                                        static_cast<anno::sim::GoodsId>(0x38u + segs[k]);
                                    const int pct = k < pcts.size() ? int{pcts[k]} : 100;
                                    const bool de = anno::ui::is_german();
                                    std::string s =
                                        driver.good_name(cg) + ": " + std::to_string(pct) + "%" +
                                        (de ? " Fruchtbarkeit" : " fertility");
                                    if (const auto f_isl = he_hud.fertility_row.shown_island()) {
                                        const auto pin_city =
                                            game_hud.selected_city_idx < game_hud.own_cities.size()
                                                ? std::optional{game_hud.own_cities[game_hud.selected_city_idx].ref}
                                                : driver.first_own_city();
                                        if (!pin_city || pin_city->island.v != *f_isl) {
                                            s += (de ? " (Insel #" : " (Island #") +
                                                 std::to_string(*f_isl + 1u) + ")";
                                        }
                                    }
                                    tip = std::move(s);
                                    break;
                                }
                            }
                        }
                    }
                    if (!tip && hover_hit.ref && tip_names_buttons) {
                        const double hrx = hover_hit.ref->first;
                        const double hry = hover_hit.ref->second;
                        const bool de = anno::ui::is_german();
                        if (he_hud.inside_element("tab_construction", hrx, hry)) {
                            tip = de ? "Baumen\xC3\xBC (B)" : "Build Menu (B)";
                        } else if (he_hud.inside_element("tab_military", hrx, hry)) {
                            tip = de ? "Reich & Diplomatie" : "Empire & Diplomacy";
                        } else if (he_hud.inside_element("tab_help", hrx, hry)) {
                            tip = de ? "Siedlung & Info" : "Settlement & Info";
                        } else if (he_hud.inside_element("tab_options", hrx, hry)) {
                            tip = de ? "Optionen & Men\xC3\xBC (Esc)" : "Options & Menu (Esc)";
                        } else if (he_hud.inside_element("fragezeichen", hrx, hry)) {
                            tip = de ? "Steuerung & Hilfe" : "Controls & Help";
                        } else if (he_hud.construction_open && !he_hud.placement_open &&
                                   he_hud.inside_element("abrissicon", hrx, hry)) {
                            tip = de ? "Abrei\xC3\x9F""en (X)" : "Demolish (X)";
                        } else if (!he_hud.construction_open &&
                                   !anno::app::he_selection_panel_active(
                                       game_hud, he_hud.construction_open,
                                       he_hud.is_info_view()) &&
                                   he_hud.tabs) {
                            if (const auto sk = he_hud.subtab_at(hrx, hry)) {
                                const std::string& vn = he_hud.tabs->view().name;
                                if (vn == "player" && *sk >= 0 && *sk < 5) {
                                    static constexpr const char* kPlDe[5] = {
                                        "Reichs\xC3\xBC""bersicht", "Diplomatie (F11)",
                                        "Kontor & Lager (K)", "N\xC3\xA4""chstes Schiff",
                                        "Handelsrouten (T)"};
                                    static constexpr const char* kPlEn[5] = {
                                        "Empire Overview", "Diplomacy (F11)",
                                        "Kontor & Storage (K)", "Next Ship",
                                        "Trade Routes (T)"};
                                    tip = de ? kPlDe[*sk] : kPlEn[*sk];
                                } else if (vn == "options" && *sk >= 0 && *sk < 5) {
                                    static constexpr const char* kOpDe[5] = {
                                        "Hauptmen\xC3\xBC", "Spiel laden", "Spiel speichern",
                                        "Audio-Optionen", "Grafik & Wasser"};
                                    static constexpr const char* kOpEn[5] = {
                                        "Main Menu", "Load Game", "Save Game",
                                        "Audio Options", "Graphics & Water"};
                                    tip = de ? kOpDe[*sk] : kOpEn[*sk];
                                } else if (vn == "info" && *sk >= 0 && *sk < 8) {
                                    static constexpr const char* kInDe[8] = {
                                        "\xC3\x9C""bersicht", "Kontor & Lager (K)",
                                        "Handelsrouten (T)", "Chronik", "Rohstoffe",
                                        "Baumaterialien", "Verbrauchsg\xC3\xBCter", "Waffen"};
                                    static constexpr const char* kInEn[8] = {
                                        "Overview", "Kontor & Storage (K)",
                                        "Trade Routes (T)", "Chronicle", "Raw Materials",
                                        "Building Materials", "Consumer Goods", "Weapons"};
                                    tip = de ? kInDe[*sk] : kInEn[*sk];
                                }
                            } else if (he_hud.tabs->view().name == "options") {
                                if (he_hud.inside_element("menu_statistics", hrx, hry)) {
                                    tip = de ? "Statistiken (F2)" : "Statistics (F2)";
                                } else if (he_hud.inside_element("menu_balance", hrx, hry)) {
                                    tip = de ? "Bilanz & Finanzen" : "Balance & Finances";
                                } else if (he_hud.inside_element("menu_help", hrx, hry)) {
                                    tip = de ? "Steuerung & Hilfe" : "Controls & Help";
                                } else if (he_hud.inside_element("menu_exit", hrx, hry)) {
                                    tip = de ? "Hauptmen\xC3\xBC / Beenden (Esc)"
                                             : "In-Game Menu / Exit (Esc)";
                                }
                            }
                        }
                        if (tip && he_hud.touch_dp > 0.0f) { // without the key
                            tip->resize(std::min(tip->size(), tip->find(" (")));
                        }
                    }
                    if (!tip && he_hud.construction_open && he_hud.menu && hover_hit.ref &&
                        tip_names_buttons) {
                        if (const auto cat_name =
                                he_hud.menu->category_at(hover_hit.ref->first, hover_hit.ref->second)) {
                            const bool de = anno::ui::is_german();
                            std::string nice = *cat_name;
                            if (*cat_name == "public") nice = de ? "\xC3\x96" "ffentlich" : "Public";
                            else if (*cat_name == "roads") nice = de ? "Stra\xC3\x9F" "en" : "Roads";
                            else if (*cat_name == "farms") nice = de ? "Landwirtschaft" : "Farms";
                            else if (*cat_name == "workshops") nice = de ? "Handwerk" : "Workshops";
                            else if (*cat_name == "coastal") nice = de ? "Seefahrt" : "Coastal";
                            else if (*cat_name == "mines") nice = de ? "Bergbau" : "Mines";
                            else if (*cat_name == "military") nice = de ? "Milit\xC3\xA4r" : "Military";
                            else if (*cat_name == "ornamental") nice = de ? "Zierobjekte" : "Ornamental";
                            else if (!nice.empty()) {
                                nice[0] = static_cast<char>(
                                    std::toupper(static_cast<unsigned char>(nice[0])));
                            }
                            tip = (de ? "Kategorie: " : "Category: ") + nice;
                        }
                    }
                    if (!tip && he_hud.hovered_build_type && he_hud.tex_cache &&
                        driver.registry() != nullptr) {
                        const bool de = anno::ui::is_german();
                        const std::string* bn =
                            he_hud.tex_cache->anlagen_name(he_hud.hovered_build_type->v);
                        std::string s =
                            (bn != nullptr && !bn->empty())
                                ? *bn
                                : ("Building #" + std::to_string(he_hud.hovered_build_type->v));
                        if (he_hud.hovered_build_locked) {
                            s += de ? " [Gesperrt]" : " [Locked]";
                        }
                        if (const auto ci = anno::app::ConstructionMenu::info_panel_content(
                                *he_hud.hovered_build_type, *driver.registry())) {
                            std::string cost_s;
                            auto add_c = [&](const std::string& part) {
                                if (!cost_s.empty()) cost_s += " ";
                                cost_s += part;
                            };
                            if (ci->gold > 0) add_c(std::to_string(ci->gold) + "g");
                            if (ci->wood > 0) add_c((de ? "Holz:" : "Wood:") + std::to_string(ci->wood) + "t");
                            if (ci->tools > 0) add_c((de ? "Werkzeug:" : "Tools:") + std::to_string(ci->tools) + "t");
                            if (ci->bricks > 0) add_c((de ? "Ziegel:" : "Bricks:") + std::to_string(ci->bricks) + "t");
                            if (ci->marble > 0) add_c((de ? "Marmor:" : "Marble:") + std::to_string(ci->marble) + "t");
                            if (cost_s.empty()) cost_s = de ? "Kostenlos" : "Free";
                            s += " | " + cost_s;
                            if (ci->upkeep && *ci->upkeep > 0) {
                                s += (de ? " Unterhalt: " : " Upkeep: ") + std::to_string(*ci->upkeep);
                            }
                        }
                        if (he_hud.hovered_build_locked &&
                            !he_hud.hovered_build_lock_reason.empty()) {
                            s += " | " + he_hud.hovered_build_lock_reason;
                        }
                        tip = std::move(s);
                    }
                    if (tip && !tip->empty()) {
                        hud_tip = *tip;
                        // By touch the text keeps a readable size on a dense screen.
                        const int ts = g_hint_scale;
                        ensure_overlay_copied();
                        anno::ui::UiCanvas tc(ui_overlay);
                        // Anchor right-sidebar tooltips cleanly to the left of the entire right
                        // panel + sub-tab strip (268 ref px from right edge) and wrap long lines
                        // so locked-building tooltips never cover the vertical category icon strip.
                        const auto ht_tf =
                            he_hud.transform(win_w, win_h, ui_state.graphics.ui_scale);
                        const int panel_left =
                            win_w - static_cast<int>(std::lround(268.0 * ht_tf.k));
                        const bool bottom_bar_tip = (mouse_y >= win_h - 64 && mouse_x < panel_left);
                        const int max_box_w =
                            std::max(160, bottom_bar_tip ? std::min(win_w - 16, 480 * ts)
                                                         : std::min(panel_left - 16, 440 * ts));
                        const int max_text_w = std::max(80, max_box_w - 18 * ts);
                        std::vector<std::string> tip_lines;
                        if (anno::ui::UiCanvas::measure_text(*tip, ts) <= max_text_w) {
                            tip_lines.push_back(*tip);
                        } else {
                            std::string cur;
                            std::size_t pos = 0;
                            while (pos < tip->size()) {
                                const std::size_t next_sp = tip->find(' ', pos);
                                const std::string word = (next_sp == std::string::npos)
                                                             ? tip->substr(pos)
                                                             : tip->substr(pos, next_sp - pos);
                                const std::string cand = cur.empty() ? word : (cur + " " + word);
                                if (!cur.empty() &&
                                    anno::ui::UiCanvas::measure_text(cand, ts) > max_text_w) {
                                    tip_lines.push_back(cur);
                                    cur = word;
                                } else {
                                    cur = cand;
                                }
                                if (next_sp == std::string::npos) break;
                                pos = next_sp + 1;
                            }
                            if (!cur.empty()) {
                                tip_lines.push_back(cur);
                            }
                        }
                        int max_lw = 0;
                        for (const auto& ln : tip_lines) {
                            max_lw = std::max(max_lw, anno::ui::UiCanvas::measure_text(ln, ts));
                        }
                        const int tw = std::min(max_box_w, max_lw + 18 * ts);
                        const int th = (10 + static_cast<int>(tip_lines.size()) * 16) * ts;
                        const int tx = bottom_bar_tip
                                           ? std::clamp(mouse_x - tw / 2, 8,
                                                        std::max(8, panel_left - tw - 8))
                                           : std::clamp(
                                                 std::min(mouse_x - tw - 14, panel_left - tw - 8),
                                                 8, std::max(8, panel_left - tw - 8));
                        const int ty = bottom_bar_tip
                                           ? std::clamp(mouse_y - th - 14, 8,
                                                        std::max(8, win_h - th - 8))
                                           : std::clamp(mouse_y - th / 2, 8,
                                                        std::max(8, win_h - th - 8));
                        const anno::ui::Rect tr{tx, ty, tw, th};
                        tc.fill_rect(tr, anno::ui::Color{28, 22, 16, 238});
                        tc.stroke_rect(tr, anno::ui::theme::kGoldBorder, 1);
                        for (std::size_t li = 0; li < tip_lines.size(); ++li) {
                            tc.draw_text(tx + 9 * ts, ty + (5 + static_cast<int>(li) * 16) * ts, tip_lines[li],
                                         anno::ui::theme::kGoldBright, ts, true);
                        }
                    }
                }
            }
        }

        // Not while a finger moves something: it is where they would be.
        touch_tools.clear();
        if (!touch_placing) {
            touch_grab.reset();
        } else if (tool_target) { // the building stands on its ground, so upwards there is more of it
            const int m = static_cast<int>(std::lround(16.0f * per_dp * dpi));
            const int up = std::max(3 * m, tool_target->w / 2);
            touch_grab = anno::ui::Rect{tool_target->x - m, tool_target->y - up,
                                        tool_target->w + 2 * m, tool_target->h + up + m};
        }
        if (finger_row && touch_used && ui_state.screen == anno::ui::AppScreen::InGame &&
            !is_modal_overlay(ui_state.overlay) && !driver.is_paused() && !touch.moving() &&
            (armed_build_type || demolish_armed || founding_armed_ship)) {
            using anno::app::TouchTool;
            std::vector<TouchTool> tools{TouchTool::Cancel};
            if (touch_placing) {
                tools.push_back(TouchTool::Rotate);
            }
            if (touch_placing || touch_demolish) {
                tools.push_back(TouchTool::Accept);
            } else {
                tool_target.reset();
            }
            const auto px = [](float v) { return static_cast<int>(std::lround(v)); };
            if (touch_placing && !tool_target) { // nothing can stand there, not even refused
                const int r = px(24.0f * per_dp * dpi);
                tool_target = anno::ui::Rect{mouse_x - r, mouse_y - r, 2 * r, 2 * r};
                tool_able = false;
            }
            const auto ht = he_hud.transform(win_w, win_h, ui_state.graphics.ui_scale);
            const float hud = he_hud.ok ? ht.k : 0.0f, dp = per_dp * dpi;
            touch_tools_gap = px(8.0f * dp);
            // The map without the row above, the buttons at the left, the sidebar and the bottom bar.
            const int left = px(60.0f * dp + static_cast<float>(he_hud.safe_left) * hud);
            const int top = px(static_cast<float>(he_hud.row.stats.bottom() + 6) * hud);
            const anno::ui::Rect map{left, top, win_w - px(268.0f * hud) - touch_tools_gap - left,
                                     win_h - px(38.0f * hud) - touch_tools_gap - top};
            touch_tools = anno::app::place_touch_tools(tools, tool_target, map, px(48.0f * dp),
                                                       touch_tools_gap);
            ensure_overlay_copied();
            anno::ui::UiCanvas canvas(ui_overlay);
            for (const auto& b : touch_tools) {
                anno::app::draw_touch_tool(canvas, b, b.tool != TouchTool::Accept || tool_able,
                                           touch_tool_held && touch_tool_held->tool == b.tool);
            }
        }
        perf.mark(FramePerf::Overlays);
        // Final rotation consistency guard before objects patch / Present (covers any late rot).
        if (cam_rot != frame_start_rot) {
            scene = resolve_render_scene(base_scene);
            figs = rotate_snapshots_for_view(raw_figs, world_w, world_h, cam_rot);
            ghost_sprites.clear();
            ghost_covers.clear();
            ghost_patch_island.reset();
            range_overlay = {};
            gpu_water_highlights.clear();
            frame_start_rot = cam_rot;
        }

        // Suppress flag-0x20 trees/grass instantaneously under active placement ghosts (1:1 HE feel!)
        if (frames) {
            if (scene && ghost_patch_island && !ghost_covers.empty() &&
                zoom_group < anno::render::kGroups) {
                auto indices = anno::app::collect_suppressed_object_indices(
                    *scene, *ghost_patch_island, ghost_covers);
                if (indices.empty()) {
                    frames->set_objects_patch({});
                } else if (cached_ghost_patch && patch_scene.lock() == scene &&
                           patch_group == zoom_group && patch_island == *ghost_patch_island &&
                           patch_indices == indices) {
                    frames->set_objects_patch(cached_ghost_patch);
                } else {
                    anno::render::ObjectsExclusion excl{*ghost_patch_island, indices};
                    if (auto built = anno::render::build_objects_patch(
                            *scene, zoom_group, excl, false, true, frames->skip_animated_objects,
                            &*frames)) {
                        built->serial = ++patch_serial;
                        cached_ghost_patch =
                            std::make_shared<const anno::render::ObjectsPatch>(std::move(*built));
                        patch_scene = scene;
                        patch_group = zoom_group;
                        patch_island = *ghost_patch_island;
                        patch_indices = std::move(indices);
                        frames->set_objects_patch(cached_ghost_patch);
                    } else {
                        frames->set_objects_patch({});
                    }
                }
            } else {
                frames->set_objects_patch({});
            }
        }

        perf.mark(FramePerf::GhostPatch);
        // Choose final overlay pointer: zero-copy cached HE HUD (or dimmed HE HUD) when nothing
        // per-frame drew into ui_overlay, skipping 14.7 MB PCIe uploads at 2560x1440.
        const anno::assets::Rgba* final_overlay =
            (!overlay_copied && base_overlay != nullptr) ? base_overlay : &ui_overlay;
        const auto stretch_hud = [&]() {
#ifdef ANNO_VIEWER_GPU
            if (hud_small && final_overlay == base_overlay && gpu && gpu->frame) {
                const auto& ht = he_hud.last_t;
                gpu->frame->set_ui_overlay_rect(ht.draw_x0, ht.draw_y0, ht.draw_x1, ht.draw_y1);
            }
#endif
        };
        if (overlay_copied && ovl_cpu_rev != 0 && overlay_rows) {
            ovl_cpu_y0 = overlay_rows->first;
            ovl_cpu_y1 = overlay_rows->second;
        } else if (overlay_copied && ovl_cpu_rev != 0) {
            // The rows drawn on this frame: where ui_overlay now differs from its base.
            const std::size_t row = static_cast<std::size_t>(ui_overlay.width) * 4;
            const std::uint8_t* a = ui_overlay.pixels.data();
            const std::uint8_t* b = base_overlay->pixels.data();
            std::uint32_t y0 = 0, y1 = ui_overlay.height;
            while (y0 < y1 && std::memcmp(a + y0 * row, b + y0 * row, row) == 0) {
                ++y0;
            }
            while (y1 > y0 && std::memcmp(a + (y1 - 1) * row, b + (y1 - 1) * row, row) == 0) {
                --y1;
            }
            ovl_cpu_y0 = y0;
            ovl_cpu_y1 = y1;
        }

        // Build live animated unit sprites (workers, civilians, ships, wildlife, soaring birds)
        // + floating production status icons (Zzz, Missing Input, Storage Full)
        std::vector<std::pair<int, int>> suppressed_anim_tiles;
        auto build_all_sprites = [&]() {
            const auto t_flt0 = std::chrono::steady_clock::now();
            // Only the figures near the view: the world has thousands, the screen a few hundred.
            // The margin covers sprite height and terrain lift (both above the foot point).
            near_figs_scratch.clear();
            {
                const double half_w = win_w * 0.5 / std::max(0.05, zoom_scale);
                const double half_h = win_h * 0.5 / std::max(0.05, zoom_scale);
                const double m = 320.0;
                if (near_figs_scratch.capacity() < figs.size() / 4u) {
                    near_figs_scratch.reserve(figs.size() / 4u);
                }
                // The camera is in the pixels of the shown level, a derived one too (past the
                // three built groups, which tile_to_scene_px is limited to).
                const double tw = zoom_levels.tile_w(zoom_group);
                const double th = zoom_levels.tile_h(zoom_group);
                // The same rectangle as a view-tile box (its corners' extremes) for the birds.
                std::array<double, 4> box{1e9, 1e9, -1e9, -1e9};
                for (const double sx : {cam_cx - half_w - m, cam_cx + half_w + m}) {
                    for (const double sy : {cam_cy - half_h - m, cam_cy + half_h + 2.0 * m}) {
                        // tile_screen inverted: sx = (ty - tx) * tw / 2, sy = (tx + ty) * th / 2.
                        const double a = sx / (tw * 0.5), b = sy / (th * 0.5);
                        const double tx = (b - a) * 0.5, ty = (b + a) * 0.5;
                        box = {std::min(box[0], tx), std::min(box[1], ty), std::max(box[2], tx),
                               std::max(box[3], ty)};
                    }
                }
                figures.view_box = box;
                figures.view_group = zoom_levels.ancestor(zoom_group);
                // Far-overview LOD: past Anno 1503's built zoom group 2 (effective tile width <
                // 14.5 px, where deer are <3 px), hide ambient wildlife while keeping all ships,
                // soldiers, scouts, carts, and villagers 100% visible. Also skip rendering land
                // wildlife over unbuilt placeholder ocean chunks during instant jumps.
                const double eff_tw = tw * std::max(0.05, zoom_scale);
                const bool cull_far_wildlife = (zoom_group >= 2u && eff_tw < 14.5);
                const bool check_wildlife_chunk =
                    (frames != nullptr && zoom_group < anno::render::kGroups);
                for (const auto& f : figs) {
                    if (f.job == 0x3Eu && cull_far_wildlife) {
                        continue;
                    }
                    // `figs` is in view space already (rotate_snapshots_for_view).
                    const auto [px, py] =
                        anno::render::tile_screen(f.pos.x / 256.0, f.pos.y / 256.0, tw, th);
                    if (std::abs(px - cam_cx) <= half_w + m && py >= cam_cy - half_h - m &&
                        py <= cam_cy + half_h + 2.0 * m) {
                        if (f.job == 0x3Eu && check_wildlife_chunk) {
                            const int fcx = static_cast<int>(std::floor(px / anno::render::kChunk));
                            const int fcy = static_cast<int>(std::floor(py / anno::render::kChunk));
                            if (frames->chunk(anno::render::ChunkKey{zoom_group, fcx, fcy}) ==
                                nullptr) {
                                continue;
                            }
                        }
                        near_figs_scratch.push_back(f);
                    }
                }
            }
            const auto t_live0 = std::chrono::steady_clock::now();
            perf.add(FramePerf::FigFilter,
                     std::chrono::duration<double, std::milli>(t_live0 - t_flt0).count());
            const auto sel_ids = selected_ship ? fleet() : selected_units;
            auto sprites = figures.build_sprites(near_figs_scratch,
                                                 std::span<const anno::sim::FigureId>(sel_ids),
                                                 driver.local_player(),
                                                 scene.get(), now_ms, driver.world(),
                                                 driver.sim_interp_alpha(now_ms),
                                                 driver.sim_step_generation(), cam_rot);
            const auto t_st0 = std::chrono::steady_clock::now();
            perf.add(FramePerf::FigLive,
                     std::chrono::duration<double, std::milli>(t_st0 - t_live0).count());
            suppressed_anim_tiles.clear();
            if (status_icons && scene) {
                static std::vector<anno::app::StatusIconView> cached_status_views;
                static std::uint64_t cached_sv_sim_gen = ~std::uint64_t{0};
                static std::uint64_t cached_sv_bldg_gen = ~std::uint64_t{0};
                static std::uint64_t cached_sv_tile_gen = ~std::uint64_t{0};
                static std::uint64_t cached_sv_cmd_gen = ~std::uint64_t{0};
                static std::uint64_t cached_sv_bucket = ~std::uint64_t{0};
                const std::uint64_t sv_sim = driver.sim_step_generation();
                const std::uint64_t sv_bldg = driver.building_generation();
                const std::uint64_t sv_tile = driver.tile_mutation_generation();
                const std::uint64_t sv_cmd = driver.own_commands_done();
                const std::uint64_t sv_bucket = now_ms / 150u;
                // Only bypass the 150 ms cache immediately for building changes or local
                // commands (road placement/demolition), never for routine crop/tree growth.
                if (sv_bldg != cached_sv_bldg_gen || sv_cmd != cached_sv_cmd_gen ||
                    ((sv_sim != cached_sv_sim_gen || sv_tile != cached_sv_tile_gen) &&
                     sv_bucket != cached_sv_bucket)) {
                    cached_status_views = driver.status_icon_views();
                    cached_sv_sim_gen = sv_sim;
                    cached_sv_bldg_gen = sv_bldg;
                    cached_sv_tile_gen = sv_tile;
                    cached_sv_cmd_gen = sv_cmd;
                    cached_sv_bucket = sv_bucket;
                }
                auto views = cached_status_views;
                if ((cam_rot & 3u) != 0u) {
                    for (auto& v : views) {
                        const auto vr = anno::app::world_to_view_rect(
                            v.x, v.y, static_cast<int>(v.w), static_cast<int>(v.h), world_w,
                            world_h, cam_rot);
                        v.x = vr.x;
                        v.y = vr.y;
                        v.w = static_cast<std::uint32_t>(vr.w);
                        v.h = static_cast<std::uint32_t>(vr.h);
                        v.rotation = anno::app::world_to_view_rot4(v.rotation, cam_rot);
                    }
                }
                suppressed_anim_tiles.reserve(views.size());
                for (const auto& v : views) {
                    suppressed_anim_tiles.emplace_back(v.x, v.y);
                }
                const auto placed = anno::app::place_status_icons(views, *scene);
                auto icons = status_icons->units(placed, now_ms);
                sprites.insert(sprites.end(), std::make_move_iterator(icons.begin()),
                               std::make_move_iterator(icons.end()));
            }
            perf.add(FramePerf::FigStatus,
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_st0)
                         .count());
            return sprites;
        };

        // The view a click on the hovered minimap spot would show, built ahead. 80 ms of rest
        // first: a cursor merely crossing the minimap starts nothing.
        if (frames) {
            // A minimap click may have moved the camera after zoom_advance. Predict
            // from the final position, excluding cursor anchoring from pan velocity.
            frames->motion_centre = std::pair{cam_cx - zoom_shift_x, cam_cy - zoom_shift_y};
            frames->zoom_direction = zoom_target - zoom_now;
            if (frames->zoom_direction != 0.0) {
                frames->zoom_anchor = std::pair{cam_cx + zoom_anchor_x / zoom_scale,
                                                 cam_cy + zoom_anchor_y / zoom_scale};
            } else if (mouse_x >= 0 && mouse_y >= 0 && win_w > 0 && win_h > 0) {
                frames->zoom_anchor = std::pair{cam_cx + (mouse_x - win_w * 0.5) / zoom_scale,
                                                 cam_cy + (mouse_y - win_h * 0.5) / zoom_scale};
            } else {
                frames->zoom_anchor.reset();
            }
            auto& views = frames->zoom_views;
            views.clear();
#ifdef ANNO_VIEWER_GPU
            if (use_gpu && gpu && gpu->frame && win_w > 0 && win_h > 0) {
                const double edge = zoom_upscale() * anno::app::kLevelCoarseMargin;
                const double far_tile = std::max(kZoomMinTileW,
                    anno::app::zoom_min_tile_for_grid(win_w, win_h, zoom_levels));
                const auto widest = [&](std::size_t g) {
                    return g + 1 < zoom_levels.size() ? edge * zoom_levels.tile_w(g + 1) : far_tile;
                };
                const auto project = [&](std::size_t g, double tile, double ax, double ay) {
                    const auto [px, py] = anno::app::zoom_centre_at(cam_cx, cam_cy, ax, ay,
                        zoom_now, tile, zoom_group, g, zoom_levels);
                    const auto [cx, cy] = clamp_camera(px, py, g);
                    views.emplace_back(g, compute_frame_view(cx, cy, static_cast<std::uint32_t>(win_w),
                        static_cast<std::uint32_t>(win_h), tile / zoom_levels.tile_w(g)).view);
                };
                // The widest view on each leg contains the smaller views about
                // the same anchor. Request these in travel order, including a
                // level skipped by a large wheel tick. The waiting view remains
                // first even if the zoom has already settled on its exact stop.
                if (zoom_waiting) {
                    project(*zoom_waiting, zoom_now, zoom_anchor_x, zoom_anchor_y);
                }
                if (zoom_target < zoom_now) {
                    for (auto g = zoom_group; g < zoom_levels.size(); ++g) {
                        const double tile = std::max(zoom_target, widest(g));
                        if (tile <= zoom_now) {
                            project(g, tile, zoom_anchor_x, zoom_anchor_y);
                        }
                        if (tile == zoom_target) {
                            break;
                        }
                    }
                } else if (zoom_target > zoom_now) {
                    for (auto g = zoom_group; g > 0; --g) {
                        const double entry = zoom_levels.tile_w(g) * zoom_upscale();
                        if (entry >= zoom_target) {
                            if (zoom_target == zoom_levels.tile_w(g - 1)) {
                                project(g - 1, zoom_target, zoom_anchor_x, zoom_anchor_y);
                            }
                            break;
                        }
                        project(g - 1, std::max(zoom_now, entry), zoom_anchor_x, zoom_anchor_y);
                    }
                }
                // All levels share the same world anchor throughout a gesture.
                // Recentring the forecast every frame would churn hundreds of
                // chunks on an off-centre reversal. Follow a new pointer only
                // once it has rested, so a mouse sweep starts no extra builds.
                if (gpu->ctx.adapter_type == WGPUAdapterType_DiscreteGPU) {
                    if (frames->zoom_direction != 0.0 || zoom_waiting || prev_ui_captures_mouse ||
                        mouse_x < 0 || mouse_x >= win_w || mouse_y < 0 || mouse_y >= win_h) {
                        zoom_hover.reset();
                    } else if (last_pointer_move_ms != 0 && now_ms >= last_pointer_move_ms + 80) {
                        zoom_hover = std::pair{mouse_x - win_w * 0.5, mouse_y - win_h * 0.5};
                    }
                    const auto [ax, ay] = zoom_hover.value_or(std::pair{zoom_anchor_x, zoom_anchor_y});
                    // At overview, prepare the first finer view. Building
                    // the most detailed one on every distant pan or jump
                    // competes with the current island and its GPU history.
                    const std::size_t first = zoom_group == 2 && frames->zoom_direction == 0.0 ? 1 : 0;
                    for (std::size_t g = first; g < zoom_levels.size(); ++g) {
                        project(g, widest(g), ax, ay);
                    }
                }
            }
#endif
            const auto ht = bench_hint_tile ? bench_hint_tile : minimap_hover.target(now_ms);
            std::optional<anno::render::Rect> hint;
            if (ht && win_w > 0 && win_h > 0) {
                const auto [ww, wh] = world_dims();
                const auto [vx, vy] = (cam_rot & 3u) != 0u
                                          ? anno::app::world_to_view_pt(ht->first, ht->second, ww, wh, cam_rot)
                                          : std::pair<double, double>{ht->first, ht->second};
                const auto [sx, sy] = tile_to_scene_px(vx, vy, zoom_group);
                hint = compute_frame_view(sx, sy, static_cast<std::uint32_t>(win_w),
                                          static_cast<std::uint32_t>(win_h), zoom_scale)
                           .view;
                // Option A Tier-2: promote figure art around the hovered minimap destination.
                if (driver.world() != nullptr && minimap_hover.prewarm_due(*ht, now_ms)) {
                    const std::array<double, 4> hint_wb{ht->first - 140.0, ht->second - 140.0,
                                                        ht->first + 140.0, ht->second + 140.0};
                    figures.prewarm_region(*driver.world(), hint_wb);
                }
            }
            frames->hint_view = hint;
        }
        // 6. Present Frame (GPU Hardware WebGPU or CPU SDL fallback)
        const bool show_world = (ui_state.screen == anno::ui::AppScreen::InGame && scene && frames);
        if (show_world && win_w > 0 && win_h > 0 && rot_world_gen == driver.scene_generation()) {
            poll_rot_patch();
            const std::array<double, 5> cam_now{cam_cx, cam_cy, zoom_scale,
                                                static_cast<double>(zoom_group),
                                                static_cast<double>(cam_rot & 3u)};
            if (cam_now != rot_bg_cam) {
                rot_bg_cam = cam_now;
                rot_bg_still_ms = now_ms;
                reclaim_rot_bg(); // drops the queued prefetch for the old camera, so it does not
                                  // compete with the shown view's builds while moving
            }
            // Once the camera rests and the shown view is complete. Not after the shown
            // renderer's whole margin and neighbouring groups (~1 s after a jump): a turn
            // before that built the new rotation's view synchronously (135-200 ms freeze).
            const bool shown_done = use_gpu ? shown_missing == 0 : !frames->busy();
            const bool rot_wanted = rot_pending != 0;
            if (rot_wanted || (now_ms - rot_bg_still_ms >= 150 && shown_done)) {
#ifdef ANNO_VIEWER_GPU
                // Review #5: update all parked target rectangles first so obsolete keys from
                // an earlier camera position are reclaimed before uploading any new angle.
                if (use_gpu && gpu && gpu->frame) {
                    for (const unsigned step_t : {1u, 3u, 2u}) {
                        const auto rt = static_cast<std::uint8_t>((cam_rot + step_t) & 3u);
                        const auto [tsx, tsy] = rotated_camera_center_for(rt);
                        const auto fv_t = compute_frame_view(
                            tsx, tsy, static_cast<std::uint32_t>(win_w),
                            static_cast<std::uint32_t>(win_h), zoom_scale);
                        gpu->frame->set_rotation_slot_target(rt, zoom_group, fv_t.view);
                    }
                }
                const bool cpu_adapter =
                    use_gpu && gpu && gpu->ctx.adapter_type == WGPUAdapterType_CPU;
#else
                const bool cpu_adapter = false;
#endif
                for (const unsigned step : {1u, 3u, 2u}) {
                    if (rot_wanted && step != static_cast<unsigned>(rot_pending)) {
                        continue;
                    }
                    if (!rot_wanted && cpu_adapter && step != 1u) {
                        continue; // Review #5: single prepared neighbor on constrained CPU adapters
                    }
                    const auto r = static_cast<std::uint8_t>((cam_rot + step) & 3u);
                    const auto [sx, sy] = rotated_camera_center_for(r);
                    const auto fv_r = compute_frame_view(sx, sy, static_cast<std::uint32_t>(win_w),
                                                         static_cast<std::uint32_t>(win_h),
                                                         zoom_scale);
                    std::shared_ptr<const anno::render::Scene> sc_r =
                        r == 0u ? driver.scene() : rot_scenes[r];
                    if (!sc_r && rot_prewarm && rot_prewarm->world_gen == rot_world_gen) {
                        const std::lock_guard lock(rot_prewarm->mutex);
                        if (rot_prewarm->ready[r]) {
                            rot_scenes[r] = std::move(rot_prewarm->ready[r]);
                            sc_r = rot_scenes[r];
                        }
                    }
                    if (!sc_r) {
                        continue; // never rotated on this thread: the prewarm is still at it
                    }
                    const bool patch_clean = rot_view_patch_clean(r, *sc_r, zoom_group, fv_r.view);
                    if (gpu_direct_active() && zoom_group < anno::render::kGroups) {
                        if (patch_clean) {
                            rot_bg_done[r] = true;
                            rot_switch_due = rot_switch_due || rot_wanted;
                            continue;
                        }
                        if (!rot_pending_islands[r].empty()) {
                            kick_rot_patch(r, &fv_r.view, zoom_group);
                        }
                        break;
                    }
                    if (rot_bg_done[r]) {
                        bool really_ready = patch_clean;
                        if (really_ready && rot_frames[r]) {
                            for (const auto& [cx, cy] : anno::render::visible_chunks(fv_r.view)) {
                                const anno::render::ChunkKey k{zoom_group, cx, cy};
                                if (rot_frames[r]->chunk(k) == nullptr ||
                                    rot_frames[r]->is_dirty(k)) {
                                    really_ready = false;
                                    break;
                                }
                            }
                        } else if (!rot_frames[r]) {
                            really_ready = false;
                        }
#ifdef ANNO_VIEWER_GPU
                        if (really_ready && use_gpu && gpu && gpu->frame && rot_frames[r]) {
                            really_ready = gpu->frame->rotation_slot_ready(
                                r, *rot_frames[r], zoom_group, fv_r.view);
                        }
#endif
                        if (really_ready) {
                            if (rot_wanted && !rot_switch_due &&
                                std::getenv("ANNO_ROT_LOG") != nullptr) {
                                std::fprintf(stderr,
                                             "[rot-diag] id=%llu status=ready dst=%u\n",
                                             static_cast<unsigned long long>(rot_req_id),
                                             static_cast<unsigned>(r));
                            }
                            rot_switch_due = rot_switch_due || rot_wanted;
                            continue;
                        }
                        rot_bg_done[r] = false;
                    }
                    if (!patch_clean) {
                        // Patch ONLY visible changed islands into the parked rotation scene
                        // before building parked chunks.
                        if (!rot_pending_islands[r].empty()) {
                            kick_rot_patch(r, &fv_r.view, zoom_group);
                        }
                        break;
                    }
                    auto& fr = rot_frames[r];
                    if (!fr) {
                        fr = make_frame_renderer();
                    }
                    if (rot_bg_target != r) {
                        const auto done = rot_bg_done;
                        reclaim_rot_bg();
                        rot_bg_done = done;
                        if (!rot_bg_workers) {
                            // Bounded pool (2-4 threads): only runs when main view is done
                            // or while a deferred rotation is waiting for its cold chunks.
                            rot_bg_workers = std::make_unique<anno::render::ChunkWorkers>(
                                std::clamp<std::size_t>(
                                    std::thread::hardware_concurrency() / 4u, 2u, 4u));
                        }
                        fr->set_workers(std::move(rot_bg_workers));
                        rot_bg_target = r;
                    }
                    const auto [n, ms, left] = fr->update_chunks(sc_r, fv_r.view, zoom_group);
                    static_cast<void>(n);
                    static_cast<void>(ms);
                    if (left == 0) {
#ifdef ANNO_VIEWER_GPU
                        // S-06 / review #4-5: upload requested rotation aggressively (24/frame),
                        // protect requested slot from eviction, and verify rotation_slot_ready().
                        if (use_gpu && gpu && gpu->frame &&
                            ((!rot_wanted && gpu->frame->work_pending()) ||
                             gpu->frame->prefetch_rotation_slot(r, *fr, *sc_r, fv_r.view,
                                                                zoom_group, rot_wanted ? 24 : 2,
                                                                rot_wanted) != 0 ||
                             !gpu->frame->rotation_slot_ready(r, *fr, zoom_group, fv_r.view))) {
                            break;
                        }
#endif
                        rot_bg_done[r] = true;
                        if (rot_wanted && !rot_switch_due &&
                            std::getenv("ANNO_ROT_LOG") != nullptr) {
                            std::fprintf(stderr, "[rot-diag] id=%llu status=ready dst=%u\n",
                                         static_cast<unsigned long long>(rot_req_id),
                                         static_cast<unsigned>(r));
                        }
                        rot_switch_due = rot_switch_due || rot_wanted;
                        continue;
                    }
                    break; // one rotation at a time
                }
            }
        }
        // What the GPU overlay texture held after the last frame; only a world render below
        // sets it again (any other path re-uploads the overlay whole).
        const std::uint64_t gpu_ovl_rev = std::exchange(ovl_gpu_rev, std::uint64_t{0});
        const bool gpu_ovl_was_small = std::exchange(ovl_gpu_was_small, false);
#ifdef ANNO_VIEWER_GPU
        if (use_gpu && gpu && gpu->frame) {
            const auto unit_sprites =
                show_world ? build_all_sprites() : decltype(build_all_sprites()){};
            if (show_world) {
                const auto t_pw0 = std::chrono::steady_clock::now();
                figures.prewarm(figs, 1.0);
                if (driver.world() != nullptr) {
                    if (!world_fig_discovered) {
                        world_fig_discovered =
                            figures.discover_world(*driver.world(), 0u, /*full_scan=*/true);
                    } else {
                        (void)figures.discover_world(*driver.world(), 128u, false);
                    }
                }
                perf.add(FramePerf::FigPrewarm, std::chrono::duration<double, std::milli>(
                                                    std::chrono::steady_clock::now() - t_pw0)
                                                    .count());
                if (bench.active || perf.log) {
                    bench.fig_last = figures.last_stats();
                    if (perf.log) {
                        ++perf_ctx.fig_frames;
                        perf_ctx.fig_hits_sum += bench.fig_last.hits;
                        perf_ctx.fig_sync_sum += bench.fig_last.sync_decodes;
                        perf_ctx.fig_miss_sum += bench.fig_last.misses;
                    }
                }
                perf.mark(FramePerf::Sprites);
                // Waiting for the display, drawing and presenting need nothing of the world: its
                // next steps run meanwhile (capped to <=16 ms lookahead to prevent hitch spirals).
                driver.step_ahead(now_ms + static_cast<std::uint64_t>(std::min(dt_ms_d, 16.0)));
            }
            if (window_minimized) {
                // Skip swapchain acquire/reconfigure while minimized so we don't spin at 100% CPU,
                // while keeping simulation and MP lockstep pumping smoothly.
                SDL_Delay(16);
                continue;
            }
            if (!gpu->headless && gpu->ctx.device_lost &&
                gpu->ctx.device_lost->load(std::memory_order_acquire)) {
                std::fprintf(stderr, "GPU device lost detected; attempting recovery...\n");
                std::string river = gpu->river_saved;
                gpu.reset();
                gpu = create_window_gpu(window, win_w, win_h, ui_state.graphics, std::move(river));
                if (gpu && gpu->frame) {
                    gpu->frame->ensure_ready();
                    gpu->frame->reset_chunks();
                    ovl_cpu_rev = 0;
                    he_hud.mark_dirty();
                } else {
                    std::fprintf(stderr,
                                 "GPU recovery failed; falling back to CPU renderer.\n");
                    if (sdl_ren == nullptr) {
                        sdl_ren = SDL_CreateRenderer(window, nullptr);
                    }
                    continue;
                }
            }
            bool acquired = false;
            WGPUSurfaceTexture stex = WGPU_SURFACE_TEXTURE_INIT;
            anno::render::gpu::TextureView owned_tview;
            WGPUTextureView raw_tview = nullptr;
            std::uint32_t sw_w = static_cast<std::uint32_t>(win_w);
            std::uint32_t sw_h = static_cast<std::uint32_t>(win_h);
            if (gpu->headless) {
                gpu->ensure_headless_target(sw_w, sw_h);
                raw_tview = gpu->headless_view.get();
                acquired = (raw_tview != nullptr);
                perf.wait_for_display();
                perf.mark(FramePerf::Acquire);
#ifdef __ANDROID__
            } else if (!gpu->surface_ready(window)) {
                SDL_Delay(10);
#endif
            } else {
                wgpuSurfaceGetCurrentTexture(gpu->surface.get(), &stex);
                perf.mark(FramePerf::Acquire);
                if (stex.status == WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal ||
                    stex.status == WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal) {
                    sw_w = wgpuTextureGetWidth(stex.texture);
                    sw_h = wgpuTextureGetHeight(stex.texture);
                    if (sw_w != static_cast<std::uint32_t>(win_w) ||
                        sw_h != static_cast<std::uint32_t>(win_h)) {
                        wgpuTextureRelease(stex.texture);
                        gpu->configure(static_cast<std::uint32_t>(win_w),
                                       static_cast<std::uint32_t>(win_h));
                        continue;
                    }
                    WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
                    vd.format = gpu->view_format;
                    vd.dimension = WGPUTextureViewDimension_2D;
                    owned_tview =
                        anno::render::gpu::TextureView(wgpuTextureCreateView(stex.texture, &vd));
                    raw_tview = owned_tview.get();
                    acquired = true;
                }
            }
            if (acquired) {

                if (show_world) {
                    const auto fv = compute_frame_view(cam_cx, cam_cy, sw_w, sw_h, zoom_scale);
                    const double wake_dt_s =
                        std::max(0.001, dt_s * std::min<double>(water_speed, 2.0));
                    gpu->frame->set_wakes(figures.compute_wakes(figs, wake_dt_s));
                    const std::uint64_t overlay_rev =
                        (!overlay_copied && base_overlay != nullptr) ? base_overlay_rev : 0u;
                    std::uint64_t next_ovl_gpu_hash = 0u;
                    auto hash_overlay_band = [&](std::uint32_t hy0, std::uint32_t hy1) -> std::uint64_t {
                        std::uint64_t h = 14695981039346656037ULL ^
                                          (static_cast<std::uint64_t>(hy0) << 32) ^ hy1;
                        const std::size_t stride = static_cast<std::size_t>(ui_overlay.width) * 4u;
                        const std::uint8_t* base_p = ui_overlay.pixels.data() + hy0 * stride;
                        const std::size_t nbytes = static_cast<std::size_t>(hy1 - hy0) * stride;
                        const std::size_t nwords = nbytes / 8u;
                        for (std::size_t wi = 0u; wi < nwords; ++wi) {
                            std::uint64_t word = 0u;
                            std::memcpy(&word, base_p + wi * 8u, 8u);
                            h ^= word;
                            h *= 1099511628211ULL;
                        }
                        for (std::size_t bi = nwords * 8u; bi < nbytes; ++bi) {
                            h ^= base_p[bi];
                            h *= 1099511628211ULL;
                        }
                        return h == 0u ? 1u : h;
                    };
                    if (final_overlay == &ui_overlay && !gpu_ovl_was_small && ovl_cpu_rev != 0 &&
                        (gpu_ovl_rev == ovl_cpu_rev ||
                         (scaled_delta_from != 0 && gpu_ovl_rev == scaled_delta_from &&
                          ovl_gpu_was_scaled))) {
                        // Restore the previous floating layer and draw the new one. Keep
                        // changes to the scaled HUD separate, e.g. FPS and status bar.
                        auto y0 = ovl_cpu_y0, y1 = ovl_cpu_y1;
                        if (gpu_ovl_rev == ovl_cpu_rev && scaled_delta_from == 0) {
                            next_ovl_gpu_hash = hash_overlay_band(y0, y1);
                        }
                        if (gpu_ovl_rev == ovl_cpu_rev && scaled_delta_from == 0 &&
                            ovl_gpu_hash != 0u && next_ovl_gpu_hash == ovl_gpu_hash &&
                            y0 == ovl_gpu_y0 && y1 == ovl_gpu_y1) {
                            // Exact pixel match on unchanged floating UI (e.g. idle Kontor / F2):
                            // upload 0 bytes over PCIe.
                            gpu->frame->set_ui_overlay_rows(0u, 0u);
                        } else {
                            if (ovl_gpu_y0 < ovl_gpu_y1) {
                                const bool empty = y0 == y1;
                                y0 = empty ? ovl_gpu_y0 : std::min(y0, ovl_gpu_y0);
                                y1 = empty ? ovl_gpu_y1 : std::max(y1, ovl_gpu_y1);
                            }
                            if (gpu_ovl_rev != ovl_cpu_rev) {
                                gpu->frame->set_ui_overlay_rows(y0, y1,
                                                                he_hud.scaler.last_dirty_bands());
                            } else {
                                gpu->frame->set_ui_overlay_rows(y0, y1);
                            }
                        }
                    } else if (final_overlay == base_overlay && hud_small && gpu_ovl_was_small &&
                               he_hud.partial_from != 0 && gpu_ovl_rev == he_hud.partial_from &&
                               overlay_rev == he_hud.revision) {
                        gpu->frame->set_ui_overlay_rows(0u, he_hud.partial_rows);
                    } else if (final_overlay == base_overlay && !hud_small && !gpu_ovl_was_small &&
                               gpu_ovl_rev != 0) {
                        // A disappearing toast still needs its previous rows restored,
                        // even when the underlying HUD did not change.
                        if (gpu_ovl_rev == base_overlay_rev) {
                            gpu->frame->set_ui_overlay_rows(ovl_gpu_y0, ovl_gpu_y1);
                        } else if (gpu_ovl_rev + 1 == base_overlay_rev && ovl_gpu_was_scaled &&
                                   base_overlay != &he_hud.base_canvas) {
                            gpu->frame->set_ui_overlay_rows(ovl_gpu_y0, ovl_gpu_y1,
                                                             he_hud.scaler.last_dirty_bands());
                        }
                    }
                    // Clip ocean hard to black outside the rotated isometric world boundary.
                    const float view_world_w =
                        static_cast<float>((cam_rot & 1u) ? world_h : world_w);
                    const float view_world_h =
                        static_cast<float>((cam_rot & 1u) ? world_w : world_h);
                    gpu->frame->set_world_size(view_world_w, view_world_h);
                    gpu->frame->set_water_highlights(gpu_water_highlights);
                    gpu->frame->set_markers(std::move(markers));
                    gpu->frame->set_range_overlay(range_overlay.active() ? &range_overlay
                                                                         : nullptr);
                    gpu->frame->set_suppressed_anim_tiles(suppressed_anim_tiles);
                    // At 1:1 native zoom (84 / 42 / 20 px), fv.resample_ptr() is nullptr and
                    // fv.view matches swapchain size exactly: zero resample pass, razor-sharp 1:1.
                    stretch_hud();
                    auto bind_floating_hud = [&]() {
                        if (!floating_layer_active || ui_float_overlay.pixels.empty()) {
                            gpu->frame->set_ui_floating_overlay(nullptr, 0u);
                            return;
                        }
                        std::uint64_t fh = 14695981039346656037ULL ^
                                           (static_cast<std::uint64_t>(flt_y0) << 32) ^ flt_y1;
                        const std::size_t fstride =
                            static_cast<std::size_t>(ui_float_overlay.width) * 4u;
                        const std::uint8_t* fp = ui_float_overlay.pixels.data() + flt_y0 * fstride;
                        const std::size_t fnbytes = static_cast<std::size_t>(flt_y1 - flt_y0) * fstride;
                        const std::size_t fnwords = fnbytes / 8u;
                        for (std::size_t wi = 0u; wi < fnwords; ++wi) {
                            std::uint64_t word = 0u;
                            std::memcpy(&word, fp + wi * 8u, 8u);
                            fh ^= word;
                            fh *= 1099511628211ULL;
                        }
                        for (std::size_t bi = fnwords * 8u; bi < fnbytes; ++bi) {
                            fh ^= fp[bi];
                            fh *= 1099511628211ULL;
                        }
                        if (fh == 0u) {
                            fh = 1u;
                        }
                        if (flt_gpu_rev != 0u && fh == flt_gpu_hash && flt_y0 == flt_gpu_y0 &&
                            flt_y1 == flt_gpu_y1) {
                            gpu->frame->set_ui_floating_overlay(&ui_float_overlay, flt_gpu_rev);
                            return;
                        }
                        const std::uint32_t up_y0 =
                            (flt_gpu_y0 < flt_gpu_y1) ? std::min(flt_y0, flt_gpu_y0) : flt_y0;
                        const std::uint32_t up_y1 =
                            (flt_gpu_y0 < flt_gpu_y1) ? std::max(flt_y1, flt_gpu_y1) : flt_y1;
                        ++flt_gpu_rev;
                        flt_gpu_hash = fh;
                        flt_gpu_y0 = flt_y0;
                        flt_gpu_y1 = flt_y1;
                        gpu->frame->set_ui_floating_overlay(&ui_float_overlay, flt_gpu_rev,
                                                            std::pair{up_y0, up_y1});
                    };
                    bind_floating_hud();
                    frames->river_time_ms = river_ms;
                    frames->fluid_time_ms = fluid_ms;
                    // Leave the last ~7 ms of a 60 Hz frame for sprites, water,
                    // UI composition and submission, including on cold jumps.
                    gpu->frame->set_chunk_deadline(perf.frame_start + std::chrono::milliseconds(9));
#ifdef __ANDROID__
                    // How long each pass takes, for the log: one frame per picture size and zoom,
                    // once the view has kept them for two seconds (the reading waits for the GPU).
                    static std::set<std::array<int, 4>> timed_views;
                    static std::array<int, 4> timing_view{};
                    static std::uint64_t timing_since = 0;
                    const std::array<int, 4> timing_now{
                        win_w, static_cast<int>(zoom_group),
                        static_cast<int>(std::lround(zoom_scale * 10.0)),
                        ui_state.graphics.water_style == anno::render::WaterStyle::Enhanced};
                    if (timing_now != timing_view) {
                        timing_view = timing_now;
                        timing_since = now_ms;
                    }
                    const bool time_passes =
                        ui_state.graphics.log_gpu_times && now_ms > timing_since + 2000u &&
                        !timed_views.contains(timing_now);
                    gpu->frame->set_gpu_timing(time_passes);
                    if (time_passes) {
                        timed_views.insert(timing_now);
                        gpu_passes_timed = true;
                    }
#endif
                    const auto rs = gpu->frame->render(*frames, scene, fv.view, zoom_group,
                                                       world_anim_ms,
                                                       ui_state.graphics.water_style, raw_tview,
                                                       fv.resample_ptr(), ghost_sprites,
                                                       unit_sprites, final_overlay, false,
                                                       overlay_rev, nullptr);
#ifdef __ANDROID__
                    if (figures.wants_building_fire() && !fire_asked) {
                        fire_asked = true;
                        fire_loop = std::async(std::launch::async, [] {
                            return anno::app::FigureLayer::cut_building_fire(read_building_fire());
                        });
                    }
                    if (fire_loop.valid() &&
                        fire_loop.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                        if (auto loop = fire_loop.get()) {
                            figures.set_building_fire(std::move(*loop));
                        }
                    }
                    if (static std::uint64_t said_ms = 0; perf.log && now_ms > said_ms + 5000u) {
                        said_ms = now_ms;
                        const auto mb = [](std::uint64_t b) { return static_cast<int>(b >> 20U); };
                        const auto kept = [&](std::size_t r) {
                            return rot_frames[r] ? mb(rot_frames[r]->cache_bytes()) : 0;
                        };
                        const struct mallinfo heap = mallinfo();
                        std::fprintf(stderr,
                                     "memory: GPU %d MiB (chunks %zu shown, %zu parked, %zu idle "
                                     "planes, atlases %.0f + %.0f), heap %d MiB (chunks %d shown, "
                                     "%d %d %d %d other rotations)\n",
                                     mb(anno::render::gpu::vulkan_memory_bytes()), rs.active_chunks,
                                     rs.parked_chunks, rs.idle_planes, rs.chunk_atlas_committed_mb,
                                     rs.unit_atlas_committed_mb,
                                     mb(static_cast<std::uint64_t>(heap.uordblks)),
                                     mb(frames->cache_bytes()), kept(0), kept(1), kept(2), kept(3));
                    }
#endif
                    if (perf.log && rs.total_ms > 15.0) {
                        char b[96];
                        for (const auto& [name, ms] : rs.steps()) {
                            if (ms >= 2.0) {
                                std::snprintf(b, sizeof(b), "%s%s=%.1f", perf.note.empty() ? " | " : " ",
                                              std::string(name).c_str(), ms);
                                perf.note += b;
                            }
                        }
                        std::snprintf(b, sizeof(b), " chunks=%zu new_sprites=%zu warm=%zu zoom=%zu",
                                      rs.chunks_uploaded, rs.sprites_new, rs.planes_warm, zoom_group);
                        perf.note += b;
                    }
                    if (bench.active || perf.log) {
                        bench.gpu_last = {rs.total_ms,
                                          rs.chunks_ms,
                                          rs.upload_ms,
                                          rs.under_ms,
                                          rs.sea_ms,
                                          rs.visible_ms,
                                          rs.chunk_sync_ms,
                                          rs.sync_drop_ms,
                                          rs.sync_real_ms,
                                          rs.sync_placeholder_ms,
                                          rs.sync_cb_res_ms,
                                          rs.sync_cb_upload_ms,
                                          rs.sync_cb_encode_ms,
                                          rs.upload_create_ms,
                                          rs.upload_write_ms,
                                          rs.decode_ms,
                                          rs.atlas_ms,
                                          rs.sprites_ms,
                                          rs.fluid_ms,
                                          rs.encode_ms,
                                          rs.finish_ms,
                                          rs.chunk_atlas_committed_mb,
                                          rs.unit_atlas_committed_mb,
                                          rs.chunks_built,
                                          rs.chunks_missing,
                                          rs.chunks_uploaded,
                                          rs.gpu_built_chunks,
                                          rs.chunk_atlas_grows,
                                          rs.sprites_new,
                                          rs.placeholders,
                                          rs.chunks_dropped,
                                          rs.unit_atlas_uploads,
                                          rs.unit_atlas_grows,
                                          rs.unit_atlas_evictions,
                                          rs.unit_atlas_failed,
                                          rs.cb_budget_overruns,
                                          rs.unit_atlas_bytes,
                                          rs.cb_max_single_upload_bytes,
                                          rs.unit_atlas_layers,
                                          rs.chunk_atlas_grows_total,
                                          rs.unit_atlas_grows_total,
                                          rs.unit_atlas_evictions_total,
                                          rs.unit_atlas_failed_total,
                                          rs.chunk_atlas_copied_bytes_total,
                                          rs.unit_atlas_copied_bytes_total,
                                          rs.chunk_atlas_peak_layers,
                                          rs.unit_atlas_peak_layers,
                                          rs.active_chunks,
                                          rs.parked_chunks,
                                          rs.idle_planes,
                                          rs.history_drops,
                                          rs.open_sea_chunks,
                                          rs.chunks_not_on_gpu,
                                          rs.stand_in_chunks,
                                          rs.chunks_fading,
                                          zoom_group};
                        if (perf.log) {
                            ++perf_ctx.gpu_frames;
                            perf_ctx.gpu_total_sum += rs.total_ms;
                            perf_ctx.gpu_total_max = std::max(perf_ctx.gpu_total_max, rs.total_ms);
                            perf_ctx.gpu_chunks_max =
                                std::max(perf_ctx.gpu_chunks_max, rs.chunks_ms);
                            perf_ctx.gpu_upload_max =
                                std::max(perf_ctx.gpu_upload_max, rs.upload_ms);
                            perf_ctx.gpu_sprites_max =
                                std::max(perf_ctx.gpu_sprites_max, rs.sprites_ms);
                            perf_ctx.gpu_encode_max =
                                std::max(perf_ctx.gpu_encode_max, rs.encode_ms);
                            perf_ctx.gpu_finish_max =
                                std::max(perf_ctx.gpu_finish_max, rs.finish_ms);
                            perf_ctx.gpu_built_sum += rs.chunks_built;
                            perf_ctx.gpu_uploaded_sum += rs.chunks_uploaded;
                            perf_ctx.gpu_missing_max =
                                std::max(perf_ctx.gpu_missing_max, rs.chunks_missing);
                            perf_ctx.gpu_placeholders_max =
                                std::max(perf_ctx.gpu_placeholders_max, rs.placeholders);
                        }
                    }
                    // The time from a jump or turn until every visible chunk is on screen.
                    if (bench.covered_pending && rot_pending == 0 && rs.open_sea_chunks == 0) {
                        bench.covered_ms.push_back(std::chrono::duration<double, std::milli>(
                                                       std::chrono::steady_clock::now() -
                                                       bench.shown_from)
                                                       .count());
                        bench.covered_pending = false;
                    }
                    if (bench.shown_pending && std::getenv("ANNO_CHUNK_LOG") != nullptr) {
                        std::fprintf(stderr, "[jump] t=%.1f frame missing=%zu open_sea=%zu\n",
                                     std::chrono::duration<double, std::milli>(
                                         std::chrono::steady_clock::now().time_since_epoch())
                                         .count(),
                                     static_cast<std::size_t>(rs.chunks_missing),
                                     static_cast<std::size_t>(rs.open_sea_chunks));
                    }
                    shown_missing = rs.chunks_missing + rs.chunks_not_on_gpu; // built and on screen
                    bench.cpu_fallbacks += rs.chunks_cpu_fallback;
                    const auto save_picture = [&](const std::string& name) {
                        auto [trace_tex, trace_view] = gpu->frame->offscreen_target(sw_w, sw_h);
                        stretch_hud();
                        bind_floating_hud();
                        (void)gpu->frame->render(*frames, scene, fv.view, zoom_group, now_ms,
                                                 ui_state.graphics.water_style, trace_view.get(),
                                                 fv.resample_ptr(), ghost_sprites, unit_sprites,
                                                 final_overlay, false, overlay_rev, nullptr);
                        auto px = gpu->frame->read_back(trace_tex.get(), sw_w, sw_h, 4);
                        if (gpu->frame->format() == WGPUTextureFormat_BGRA8Unorm) {
                            for (std::size_t i = 0; i + 3 < px.size(); i += 4) {
                                std::swap(px[i + 0], px[i + 2]);
                            }
                        }
                        // PNG encoding takes ~150 ms: off the main thread so the trace stays honest.
                        std::thread([path = fs::path(bench.trace_dir) / name, w = sw_w, h = sw_h,
                                     px = std::move(px)] { (void)anno::app::write_png(path, w, h, px); })
                            .detach();
                    };
                    if (bench.active && !bench.trace_dir.empty() && bench.seg < bench.plan.size() &&
                        bench.plan[bench.seg].kind == PerfBench::Kind::Fire &&
                        bench.seg_t * 15.0 >= bench.jumps) {
                        char name[24];
                        std::snprintf(name, sizeof(name), "fire_%04d.png", bench.jumps++);
                        save_picture(name);
                    }
                    // Per jump/turn readiness (always in the bench file as <seg>_events; per frame
                    // on stderr and timed screenshots with OPEN1503_JUMP_TRACE=<dir>).
                    if (bench.active && bench.trace_seg[0] != 0) {
                        if (bench.shown_from != bench.trace_from) {
                            bench.flush_event();
                            if (bench.trace_from == std::chrono::steady_clock::time_point{} ||
                                std::string_view(bench.trace_last_seg) != bench.trace_seg) {
                                bench.trace_n = 0;
                                bench.trace_last_seg = bench.trace_seg;
                            }
                            bench.trace_from = bench.shown_from;
                            if (!bench.trace_dir.empty()) {
                                std::fprintf(stderr, "[trace-event] %s abs=%.1f\n", bench.trace_seg,
                                             std::chrono::duration<double, std::milli>(
                                                 bench.trace_from.time_since_epoch())
                                                 .count());
                            }
                            ++bench.trace_n;
                            bench.trace_shot = 0;
                            bench.ev = {};
                            bench.ev.open = true;
                            bench.ev.missing0 = rs.chunks_missing;
                        }
                        const double since = std::chrono::duration<double, std::milli>(
                                                 std::chrono::steady_clock::now() - bench.trace_from)
                                                 .count();
                        if (bench.ev.open && since <= 2000.0) {
                            auto& e = bench.ev;
                            e.missing0 = std::max(e.missing0, rs.chunks_missing);
                            if (e.first_ms < 0.0 && rs.chunks_missing < e.missing0) {
                                e.first_ms = since;
                            }
                            if (e.shown_ms < 0.0) {
                                if (rot_pending == 0 && shown_missing == 0) {
                                    e.shown_ms = since;
                                }
                                e.built += rs.chunks_built;
                                e.uploads += rs.chunks_uploaded;
                                e.max_frame_ms = std::max(e.max_frame_ms, static_cast<double>(dt_ms));
                            } else {
                                e.after_uploads += rs.chunks_uploaded;
                                e.after_max_frame_ms = std::max(e.after_max_frame_ms, static_cast<double>(dt_ms));
                            }
                        }
                        if (!bench.trace_dir.empty() && bench.trace_n > 0 && since <= 2600.0) {
                            std::fprintf(stderr,
                                         "[trace] %s#%d t=%.0f missing=%zu open_sea=%zu fading=%zu stand_in=%zu "
                                         "uploaded=%zu built=%zu sprites_new=%zu decode=%.1f fluid_setup=%d "
                                         "river=%zu cpu_busy=%d gpu_pending=%d units=%zu render=%.1f\n",
                                         bench.trace_seg, bench.trace_n, since, rs.chunks_missing,
                                         rs.open_sea_chunks, rs.chunks_fading, rs.stand_in_chunks,
                                         rs.chunks_uploaded, rs.chunks_built, rs.sprites_new, rs.decode_ms,
                                         rs.fluid_setting_up ? 1 : 0, rs.river_chunks,
                                         frames->busy() ? 1 : 0, gpu->frame->work_pending() ? 1 : 0,
                                         unit_sprites.size(), rs.total_ms);
                            static constexpr double kShots[] = {100, 250, 500, 1000, 1500, 2500};
                            if (bench.trace_n <= 4 && bench.trace_shot < 6 &&
                                since >= kShots[bench.trace_shot]) {
                                save_picture(std::string(bench.trace_seg) + "_" +
                                             std::to_string(bench.trace_n) + "_" +
                                             std::to_string(static_cast<int>(kShots[bench.trace_shot])) +
                                             "ms.png");
                                ++bench.trace_shot;
                            }
                        }
                    }
                    if (bench.shown_pending && rot_pending == 0 && shown_missing == 0) {
                        bench.shown_ms.push_back(std::chrono::duration<double, std::milli>(
                                                     std::chrono::steady_clock::now() -
                                                     bench.shown_from)
                                                     .count());
                        bench.shown_pending = false;
                    }
                    const bool own = final_overlay == &ui_overlay;
                    ovl_gpu_rev = own ? ovl_cpu_rev : overlay_rev;
                    ovl_gpu_was_small = !own && hud_small;
                    ovl_gpu_was_scaled = base_overlay && base_overlay != &he_hud.base_canvas;
                    ovl_gpu_y0 = own ? ovl_cpu_y0 : 0u;
                    ovl_gpu_y1 = own ? ovl_cpu_y1 : 0u;
                    ovl_gpu_hash = own ? next_ovl_gpu_hash : 0u;
                    if (smoke.active && !smoke.pending_shot.empty()) {
                        // Ensure every visible terrain/building chunk is built and uploaded to GPU
                        // before capturing (especially after scene rebuilds in fast headless runs).
                        if (shown_missing > 0u || rs.chunks_fading > 0u) {
                            frames->fill_visible_sync(scene, fv.view, zoom_group);
                            for (int wr = 0; wr < 12; ++wr) {
                                const auto wrs = gpu->frame->render(
                                    *frames, scene, fv.view, zoom_group, world_anim_ms,
                                    ui_state.graphics.water_style, raw_tview, fv.resample_ptr(),
                                    ghost_sprites, unit_sprites, final_overlay, false, overlay_rev,
                                    nullptr);
                                if (wrs.chunks_missing == 0u && wrs.chunks_not_on_gpu == 0u &&
                                    wrs.chunks_fading == 0u) {
                                    break;
                                }
                            }
                        }
                        auto [otex, oview] = gpu->frame->offscreen_target(sw_w, sw_h);
                        stretch_hud();
                        bind_floating_hud();
                        (void)gpu->frame->render(*frames, scene, fv.view, zoom_group, now_ms,
                                                 ui_state.graphics.water_style, oview.get(),
                                                 fv.resample_ptr(), ghost_sprites, unit_sprites,
                                                 final_overlay, false, overlay_rev, nullptr);
                        auto pixels = gpu->frame->read_back(otex.get(), sw_w, sw_h, 4);
                        if (gpu->frame->format() == WGPUTextureFormat_BGRA8Unorm) {
                            for (std::size_t i = 0; i + 3 < pixels.size(); i += 4) {
                                std::swap(pixels[i + 0], pixels[i + 2]);
                            }
                        }
                        const auto err =
                            anno::app::write_png(smoke.out_dir / smoke.pending_shot, sw_w, sw_h, pixels);
                        smoke.log("SHOT " + smoke.pending_shot + " (" + std::to_string(sw_w) + "x" +
                                  std::to_string(sw_h) + ", rot=" + std::to_string(cam_rot) +
                                  ", err='" + err + "')");
                        smoke.pending_shot.clear();
                    }
                } else if (final_overlay != nullptr) {
                    // Lightweight single-pass UI overlay present for Main Menu / Setup / Lobby:
                    // skips empty 3D world passes and reuses GPU texture when idle.
                    stretch_hud();
                    const std::uint64_t pres_rev =
                        (final_overlay == &ui_overlay && !in_game_he && menu_overlay_rev != 0u)
                            ? (0x8000000000000000ULL | menu_overlay_rev)
                            : 0u;
                    gpu->frame->present_overlay(raw_tview, *final_overlay, pres_rev);
                }
                perf.mark(FramePerf::GpuRender);
                if (!gpu->headless) {
                    wgpuSurfacePresent(gpu->surface.get());
                    wgpuTextureRelease(stex.texture);
                } else {
                    // Headless has no swapchain present backpressure; pace to 3 frames in flight
                    // so unpaced runs don't queue 20k+ unexecuted command buffers in host RAM.
                    static std::uint32_t headless_flight = 0u;
                    if (++headless_flight >= 3u) {
                        gpu->frame->wait();
                        headless_flight = 0u;
                    }
                }
#ifdef __ANDROID__
                if (gpu_passes_timed) {
                    gpu_passes_timed = false;
                    (void)gpu->frame->sea_pass_ms();
                    const auto p = gpu->frame->pass_gpu_ms().value_or(anno::render::gpu::GpuPassTimes{});
                    const auto ms = [](const std::optional<double>& v) { return v.value_or(0.0); };
                    std::fprintf(stderr,
                                 "gpu passes: %dx%d zoom %zu x %.2f %s water, %.0f fps: frame %.1f "
                                 "terrain %.1f ground %.1f sea %.1f objects %.1f resample %.1f "
                                 "waves %.1f ms\n",
                                 win_w, win_h, zoom_group, zoom_scale,
                                 ui_state.graphics.water_style == anno::render::WaterStyle::Enhanced
                                     ? "enhanced"
                                     : "original",
                                 fps_smooth, ms(p.frame), ms(p.terrain), ms(p.under), ms(p.sea),
                                 ms(p.objects), ms(p.resample), ms(p.fluid));
                }
#endif
                perf.mark(FramePerf::Present);
                if (static bool first_frame = true; first_frame) {
                    first_frame = false;
                    boot_mark("first frame");
                }
#ifdef __ANDROID__
                if (loading_shown && !world_action) {
                    loading_shown = !SDL_SendAndroidMessage(0x8003, 0); // away with the picture
                }
#endif
            } else if (!gpu->headless &&
                       (stex.status == WGPUSurfaceGetCurrentTextureStatus_Outdated ||
                        stex.status == WGPUSurfaceGetCurrentTextureStatus_Lost)) {
#ifdef __ANDROID__
                g_surface_stale =
                    g_surface_stale || stex.status == WGPUSurfaceGetCurrentTextureStatus_Lost;
#endif
                if (!window_minimized) {
                    gpu->configure(static_cast<std::uint32_t>(win_w),
                                   static_cast<std::uint32_t>(win_h));
                }
                SDL_Delay(16);
            }
        } else
#endif
        if (sdl_ren != nullptr) {
            if (tex_w != win_w || tex_h != win_h || sdl_tex == nullptr) {
                if (sdl_tex != nullptr) {
                    SDL_DestroyTexture(sdl_tex);
                }
                sdl_tex = SDL_CreateTexture(sdl_ren, SDL_PIXELFORMAT_XRGB8888,
                                            SDL_TEXTUREACCESS_STREAMING, win_w, win_h);
                tex_w = win_w;
                tex_h = win_h;
            }
            cpu_xrgb.assign(static_cast<std::size_t>(win_w) * static_cast<std::size_t>(win_h),
                            0x00102030u);
            if (show_world) {
                const anno::render::Rect view{static_cast<int>(cam_cx) - win_w / 2,
                                              static_cast<int>(cam_cy) - win_h / 2, win_w, win_h};
                frames->set_water_highlights(gpu_water_highlights);
                frames->set_range_overlay(range_overlay.active() ? &range_overlay : nullptr);
                frames->river_time_ms = river_ms;
                frames->fluid_time_ms = fluid_ms;
                (void)frames->render(scene, view, zoom_group, world_anim_ms,
                                     ui_state.graphics.water_style, cpu_xrgb.data());
                const auto unit_sprites = build_all_sprites();
                anno::app::blend_units(unit_sprites, *scene, zoom_group, view, cpu_xrgb.data());
            }
            if (final_overlay != nullptr) {
                anno::ui::composite_rgba_over_xrgb(*final_overlay, cpu_xrgb.data(), win_w, win_h);
            }
            SDL_UpdateTexture(sdl_tex, nullptr, cpu_xrgb.data(),
                              win_w * static_cast<int>(sizeof(std::uint32_t)));
            SDL_RenderClear(sdl_ren);
            SDL_RenderTexture(sdl_ren, sdl_tex, nullptr, nullptr);
            SDL_RenderPresent(sdl_ren);
        }

        int fps_limit = ui_state.graphics.fps_limit;
#ifdef __ANDROID__
        // GraphicsSettings::battery_saver: half the pictures after ten seconds without a touch or
        // a movement of the view; the next one brings them back.
        if (ui_state.graphics.battery_saver && fps_limit == 60 && !smoke.active &&
            now_ms > active_ms + 10000u) {
            fps_limit = 30;
        }
#endif
        bool paced = false;
#ifdef __ANDROID__
        // Whole refreshes of the display, which Huawei switches between 60 and 90 Hz with every
        // touch: 60 pictures a second come unevenly at 90 Hz. The limit gives way to 90 then, and
        // with the battery saver to 45.
        if (const std::int64_t refresh = g_vsync_period_ns; fps_limit > 0 && refresh > 0) {
            const double per_picture = 1e9 / static_cast<double>(refresh) / fps_limit;
            const auto n = std::max<std::int64_t>(
                1, static_cast<std::int64_t>(ui_state.graphics.battery_saver
                                                 ? std::ceil(per_picture - 0.1)
                                                 : std::floor(per_picture + 0.1)));
            paced = true;
            if (n > 1) { // with one, presenting waits for the display
                const std::int64_t at = g_vsync_ns;
                const std::int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                             Clock::now().time_since_epoch())
                                             .count();
                const auto on_grid = [&](std::int64_t t) {
                    return at + std::llround(static_cast<double>(t - at) /
                                             static_cast<double>(refresh)) *
                                    refresh;
                };
                paced_at = on_grid(paced_at + n * refresh);
                if (paced_at < now - refresh || paced_at > now + n * refresh) {
                    paced_at = on_grid(now); // too late, or the rate has changed
                }
                perf.mark(FramePerf::Other);
                std::this_thread::sleep_until(
                    Clock::time_point(std::chrono::nanoseconds(paced_at + 1'000'000)));
                perf.mark(FramePerf::Limit);
            }
        }
#endif
        if (!paced && fps_limit > 0 && (!opt.headless || smoke.active) && !opt.perf_bench_out) {
            const auto period = std::chrono::duration_cast<Clock::duration>(
                std::chrono::duration<double>(1.0 / fps_limit));
            // One millisecond early: the display's own wait then lands on the wanted refresh.
            perf.mark(FramePerf::Other);
            std::this_thread::sleep_until(frame_tp + period - std::chrono::milliseconds(1));
            perf.mark(FramePerf::Limit);
        }
#ifdef __ANDROID__
        // Paused and left alone, the picture stands still: ten frames a second save the battery,
        // and any input ends the wait. Not in multiplayer, whose messages need every frame.
        {
            const std::array<double, 5> view_now{cam_cx, cam_cy, zoom_now, zoom_target,
                                                 static_cast<double>(cam_rot)};
            const bool loading = (frames && frames->busy())
#ifdef ANNO_VIEWER_GPU
                                 || (gpu && gpu->frame && gpu->frame->work_pending())
#endif
                ;
            if (view_now != active_view || loading || !touch.idle() || left_down ||
                right_dragging) {
                active_view = view_now;
                active_ms = now_ms;
            }
            if (ui_state.screen == anno::ui::AppScreen::InGame && driver.is_paused() &&
                !driver.is_multiplayer() && !smoke.active && !opt.perf_bench_out &&
                now_ms > active_ms + 1000u) {
                driver.join_steps(); // the events may save the game (see `autosave`)
                perf.resting = true;
                const auto until = frame_tp + std::chrono::milliseconds(100);
                while (Clock::now() < until) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    SDL_PumpEvents();
                    if (SDL_HasEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST)) {
                        break;
                    }
                }
            }
        }
#endif

        // 7. Live Interactive Smoke Driver (real SDL_PushEvent mouse/keyboard through SDL_PollEvent)
        if (smoke.active) {
            driver.join_steps();
            ++smoke.total_frames;
            auto push_key = [&](SDL_Keycode key) {
                SDL_Event e{};
                e.type = SDL_EVENT_KEY_DOWN;
                e.key.key = key;
                e.key.down = true;
                e.key.repeat = false;
                SDL_PushEvent(&e);
            };
            auto push_move = [&](int px, int py) {
                SDL_Event e{};
                e.type = SDL_EVENT_MOUSE_MOTION;
                e.motion.x = static_cast<float>(px) / dpi;
                e.motion.y = static_cast<float>(py) / dpi;
                SDL_PushEvent(&e);
            };
            auto push_btn = [&](Uint8 btn, bool down, int px, int py) {
                SDL_Event e{};
                e.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
                e.button.button = btn;
                e.button.down = down;
                e.button.clicks = 1;
                e.button.x = static_cast<float>(px) / dpi;
                e.button.y = static_cast<float>(py) / dpi;
                SDL_PushEvent(&e);
            };
            auto push_click = [&](Uint8 btn, int px, int py) {
                push_move(px, py);
                push_btn(btn, true, px, py);
                push_btn(btn, false, px, py);
            };
            constexpr std::uint32_t kTouchSmokeType = 801u; // forester
            auto push_finger = [&](Uint32 type, SDL_FingerID id, int px, int py) {
                SDL_Event e{};
                e.type = type;
                e.tfinger.fingerID = id;
                e.tfinger.x = static_cast<float>(px) / static_cast<float>(win_w);
                e.tfinger.y = static_cast<float>(py) / static_cast<float>(win_h);
                SDL_PushEvent(&e);
            };
            auto tap_tool = [&](anno::app::TouchTool tool) {
                for (const auto& b : touch_tools) {
                    if (b.tool == tool) {
                        const int x = b.rect.x + b.rect.w / 2, y = b.rect.y + b.rect.h / 2;
                        push_finger(SDL_EVENT_FINGER_DOWN, 1, x, y);
                        push_finger(SDL_EVENT_FINGER_UP, 1, x, y);
                        return true;
                    }
                }
                return false;
            };
            auto side_at = [&](anno::app::TouchTool tool) -> std::optional<std::pair<int, int>> {
                const auto ht = he_hud.transform(win_w, win_h, ui_state.graphics.ui_scale);
                for (const auto& b : he_hud.side) {
                    if (b.tool == tool) {
                        return std::pair{
                            static_cast<int>(static_cast<float>(ht.off_x) +
                                             static_cast<float>(b.rect.x + b.rect.w / 2) * ht.k),
                            static_cast<int>(static_cast<float>(ht.off_y) +
                                             static_cast<float>(b.rect.y + b.rect.h / 2) * ht.k)};
                    }
                }
                return std::nullopt;
            };
            auto tap_side = [&](anno::app::TouchTool tool) {
                const auto at = side_at(tool);
                if (at) {
                    push_finger(SDL_EVENT_FINGER_DOWN, 1, at->first, at->second);
                    push_finger(SDL_EVENT_FINGER_UP, 1, at->first, at->second);
                }
                return at.has_value();
            };
            auto push_wheel = [&](float wy) {
                SDL_Event e{};
                e.type = SDL_EVENT_MOUSE_WHEEL;
                e.wheel.y = wy;
                SDL_PushEvent(&e);
            };
            auto ref_to_win = [&](double rx, double ry) -> std::pair<int, int> {
                const auto tr = he_hud.transform(win_w, win_h, ui_state.graphics.ui_scale);
                const int dx = tr.ui_w - he_hud.hud.resolution_w;
                return {static_cast<int>(std::lround(tr.off_x + (rx + dx) * tr.k)),
                        static_cast<int>(std::lround(tr.off_y + ry * tr.k))};
            };
            auto tile_to_win = [&](anno::sim::TileXY wt) -> std::optional<std::pair<int, int>> {
                if (!frame_pf || !scene) {
                    return std::nullopt;
                }
                const auto [vx, vy] = anno::app::world_to_view_pt(
                    static_cast<double>(wt.x) + 0.5, static_cast<double>(wt.y) + 0.5, world_w,
                    world_h, cam_rot);
                const auto [sx, sy] = tile_to_scene_px(vx, vy, zoom_group);
                const double lift_per_h = anno::render::pick_geometry(zoom_group, 1.0).lift;
                const double gz =
                    scene->ground_height(static_cast<float>(vx), static_cast<float>(vy))
                        .value_or(0.0f);
                const double z = std::max(gz, static_cast<double>(anno::render::kSeaLevel));
                const double sc = frame_pf->map.scale > 0.0 ? frame_pf->map.scale : 1.0;
                const int px = static_cast<int>(std::lround((sx - frame_pf->map.x0) * sc));
                const int py =
                    static_cast<int>(std::lround((sy - z * lift_per_h - frame_pf->map.y0) * sc));
                if (px < 16 || py < 16 || px >= win_w - 280 || py >= win_h - 48) {
                    return std::nullopt;
                }
                return std::pair<int, int>{px, py};
            };
            auto find_cat_ref = [&](const std::string& want_cat) -> std::optional<std::pair<double, double>> {
                if (!he_hud.menu) {
                    return std::nullopt;
                }
                const auto elig = driver.construction_eligibility();
                for (int ry = 310; ry <= 690; ry += 10) {
                    const auto r = he_hud.menu->click(780.0, static_cast<double>(ry),
                                                      he_hud.open_category, false, &elig);
                    if (r.kind == anno::app::ConstructionClickKind::SwitchCategory &&
                        r.category == want_cat) {
                        return std::pair<double, double>{780.0, static_cast<double>(ry)};
                    }
                }
                return std::nullopt;
            };
            auto find_cell_ref = [&](std::uint32_t want_type) -> std::optional<std::pair<double, double>> {
                if (!he_hud.menu) {
                    return std::nullopt;
                }
                const auto elig = driver.construction_eligibility();
                for (int ry = 316; ry <= 668; ry += 16) {
                    for (int rx = 812; rx <= 1004; rx += 16) {
                        const auto r = he_hud.menu->click(static_cast<double>(rx),
                                                          static_cast<double>(ry),
                                                          he_hud.open_category, false, &elig);
                        if (r.kind == anno::app::ConstructionClickKind::Arm &&
                            r.type.v == want_type) {
                            return std::pair<double, double>{static_cast<double>(rx),
                                                             static_cast<double>(ry)};
                        }
                    }
                }
                return std::nullopt;
            };
            auto click_hud_elem = [&](const char* name) -> bool {
                const auto* el = he_hud.hud.element(name);
                if (el == nullptr || !el->has_pos || !el->has_size) {
                    return false;
                }
                const auto [px, py] =
                    ref_to_win(el->pos_x + static_cast<double>(el->size_w) * 0.5,
                               el->pos_y + static_cast<double>(el->size_h) * 0.5);
                push_click(SDL_BUTTON_LEFT, px, py);
                return true;
            };
            auto count_own_tile_objects = [&](std::uint32_t min_id, std::uint32_t max_id) -> std::size_t {
                std::size_t n = 0;
                const auto* wptr = driver.world();
                const auto cref = driver.first_own_city();
                if (wptr != nullptr && cref && cref->island.v < wptr->islands().size()) {
                    if (const auto& isl = wptr->islands()[cref->island.v];
                        isl && cref->city.v < isl->cities.size() && isl->cities[cref->city.v]) {
                        const std::uint32_t city_no = isl->cities[cref->city.v]->number.v;
                        const std::size_t cnt = isl->tiles.width() * isl->tiles.height();
                        for (std::size_t ti = 0; ti < cnt; ++ti) {
                            if (isl->tiles.owner(ti) == city_no) {
                                const std::uint32_t oid = isl->tiles.object(ti);
                                if (oid >= min_id && oid <= max_id) {
                                    ++n;
                                }
                            }
                        }
                    }
                }
                return n;
            };
            auto count_own_buildings = [&]() -> std::size_t {
                std::size_t n = 0;
                const auto* wptr = driver.world();
                const auto cref = driver.first_own_city();
                if (wptr != nullptr && cref && cref->island.v < wptr->islands().size()) {
                    if (const auto& isl = wptr->islands()[cref->island.v];
                        isl && cref->city.v < isl->cities.size()) {
                        if (const auto& city = isl->cities[cref->city.v]) {
                            for (const auto& lst : city->index.lists) {
                                for (const auto& sl : lst.slots) {
                                    if (sl.has_value()) {
                                        ++n;
                                    }
                                }
                            }
                        }
                    }
                }
                return n;
            };

            if (smoke.wait_frames > 0) {
                --smoke.wait_frames;
            } else if (smoke.mp_ui_mode) {
                auto ui_to_win = [&](double ux, double uy) -> std::pair<int, int> {
                    const auto tr = he_hud.transform(win_w, win_h, ui_state.graphics.ui_scale);
                    return {static_cast<int>(std::lround(tr.off_x + ux * tr.k)),
                            static_cast<int>(std::lround(tr.off_y + uy * tr.k))};
                };
                if (smoke.total_frames > 1200) {
                    smoke.check(false, "MP UI smoke timeout exceeded");
                    smoke.exit_code = 1;
                    running = false;
                } else {
                    switch (smoke.phase) {
                    case 0:
                        if (ui_state.screen == anno::ui::AppScreen::MultiplayerLobby &&
                            driver.mp_session() != nullptr &&
                            driver.mp_session()->phase() == anno::net::SessionPhase::Lobby) {
                            ui_state.graphics.ui_scale = 1.52f;
                            (void)driver.mp_session()->start_game();
                            smoke.wait_frames = 8;
                            smoke.phase = 1;
                        }
                        break;
                    case 1:
                        if (ui_state.screen == anno::ui::AppScreen::InGame && frames && he_hud.ok &&
                            driver.world() != nullptr) {
                            ui_state.graphics.ui_scale = 1.52f;
                            he_hud.mark_dirty();
                            smoke.wait_frames = 6;
                            smoke.phase = 2;
                        }
                        break;
                    case 2: { // Click top-left scaled Pause (P) pill in MP Host
                        const auto mp_h = driver.build_mp_hud_view();
                        const int qx = mp_h.speed_governed ? 246 : 182;
                        const int sw = std::max(
                            96, anno::ui::UiCanvas::measure_text(anno::ui::tr("Stats (F2)")) + 18);
                        const int pw = std::max(
                            80, anno::ui::UiCanvas::measure_text(anno::ui::tr("Pause (P)")) + 18);
                        const auto [px, py] = ui_to_win(qx + sw + 6 + pw * 0.5, 8.0 + 13.0);
                        push_click(SDL_BUTTON_LEFT, px, py);
                        smoke.wait_frames = 4;
                        smoke.phase = 3;
                        break;
                    }
                    case 3: { // Verify paused, then click centered HE pause modal "Continue game"
                        smoke.check(driver.is_paused(),
                                    "1.52x MP click on Pause (P) pill paused game");
                        const auto tr = he_hud.transform(win_w, win_h, ui_state.graphics.ui_scale);
                        const auto pl = anno::app::place_hud(he_hud.hud, tr.ui_w, tr.ui_h);
                        const auto* pb = he_hud.hud.element("pause_button");
                        const bool hit_btn = (pb != nullptr && pb->has_pos && pb->has_size);
                        smoke.check(hit_btn, "Located HE pause_button at 1.52x scale");
                        if (hit_btn) {
                            const auto [bx0, by0] = pl.place(pb->anchor, pb->pos_x, pb->pos_y);
                            const auto [px, py] = ui_to_win(
                                static_cast<double>(bx0 + pl.dx / 2) + pb->size_w * 0.5,
                                static_cast<double>(by0 + pl.dy / 2) + pb->size_h * 0.5);
                            push_click(SDL_BUTTON_LEFT, px, py);
                        }
                        smoke.wait_frames = 4;
                        smoke.phase = 4;
                        break;
                    }
                    case 4: { // Verify unpaused, then click top-left scaled Stats (F2) pill
                        smoke.check(!driver.is_paused(),
                                    "1.52x click on pause parchment Continue button unpaused game");
                        const auto mp_h = driver.build_mp_hud_view();
                        const int qx = mp_h.speed_governed ? 246 : 182;
                        const int sw = std::max(
                            96, anno::ui::UiCanvas::measure_text(anno::ui::tr("Stats (F2)")) + 18);
                        const auto [px, py] = ui_to_win(qx + sw * 0.5, 8.0 + 13.0);
                        push_click(SDL_BUTTON_LEFT, px, py);
                        smoke.wait_frames = 4;
                        smoke.phase = 5;
                        break;
                    }
                    case 5: { // Verify StatisticsPanel opened, then click Finances tab (tab 1)
                        smoke.check(ui_state.overlay == anno::ui::InGameOverlay::StatisticsPanel,
                                    "1.52x MP click on Stats (F2) pill opened StatisticsPanel");
                        const int pw = std::clamp(win_w - 48, 860, 1180);
                        const int ph = std::clamp(win_h - 48, 540, 760);
                        const int px0 = (win_w - pw) / 2;
                        const int py0 = std::max(28, (win_h - ph) / 2);
                        const int tw = (pw - 36) / 5;
                        push_click(SDL_BUTTON_LEFT, px0 + 18 + 1 * tw + (tw - 4) / 2,
                                   py0 + 104 + 13);
                        smoke.wait_frames = 4;
                        smoke.phase = 6;
                        break;
                    }
                    case 6: { // Verify Finances tab, capture shot, then click Production Chains (tab 3)
                        smoke.check(ui_state.stats_tab == 1u,
                                    "Layer-2 click on Statistics Finances tab switched tab=1");
                        smoke.pending_shot = "mp_152_01_stats_finances.png";
                        smoke.wait_frames = 2;
                        smoke.phase = 7;
                        break;
                    }
                    case 7: {
                        const int pw = std::clamp(win_w - 48, 860, 1180);
                        const int ph = std::clamp(win_h - 48, 540, 760);
                        const int px0 = (win_w - pw) / 2;
                        const int py0 = std::max(28, (win_h - ph) / 2);
                        const int tw = (pw - 36) / 5;
                        push_click(SDL_BUTTON_LEFT, px0 + 18 + 3 * tw + (tw - 4) / 2,
                                   py0 + 104 + 13);
                        smoke.wait_frames = 4;
                        smoke.phase = 8;
                        break;
                    }
                    case 8: {
                        smoke.check(ui_state.stats_tab == 3u,
                                    "Layer-2 click on Production Chains tab switched tab=3");
                        push_key(SDLK_F2);
                        smoke.wait_frames = 4;
                        smoke.phase = 9;
                        break;
                    }
                    case 9: {
                        smoke.check(ui_state.overlay == anno::ui::InGameOverlay::None,
                                    "F2 closed StatisticsPanel");
                        push_key(SDLK_ESCAPE);
                        smoke.wait_frames = 4;
                        smoke.phase = 10;
                        break;
                    }
                    case 10: { // Click Water / Gfx tab (tab 3) inside open InGameMenu
                        smoke.check(ui_state.overlay == anno::ui::InGameOverlay::InGameMenu,
                                    "Esc opened Layer-2 InGameMenu");
                        const int mw = std::min(win_w - 40, 840);
                        const int mh = std::min(win_h - 40, 560);
                        const int px0 = (win_w - mw) / 2;
                        const int py0 = (win_h - mh) / 2;
                        const int tab_w = (mw - 28) / 6;
                        push_click(SDL_BUTTON_LEFT, px0 + 14 + 3 * tab_w + (tab_w - 2) / 2,
                                   py0 + 42 + 15);
                        smoke.wait_frames = 4;
                        smoke.phase = 11;
                        break;
                    }
                    case 11: {
                        smoke.check(ui_state.menu_tab == anno::ui::InGameMenuTab::GraphicsWater,
                                    "Layer-2 click on InGameMenu Water/Gfx tab switched tab");
                        smoke.pending_shot = "mp_152_02_ingame_menu_gfx.png";
                        smoke.wait_frames = 2;
                        smoke.phase = 12;
                        break;
                    }
                    case 12: { // Click Audio tab (tab 4), then Game tab (tab 0), then Resume button
                        const int mw = std::min(win_w - 40, 840);
                        const int mh = std::min(win_h - 40, 560);
                        const int px0 = (win_w - mw) / 2;
                        const int py0 = (win_h - mh) / 2;
                        const int tab_w = (mw - 28) / 6;
                        push_click(SDL_BUTTON_LEFT, px0 + 14 + 4 * tab_w + (tab_w - 2) / 2,
                                   py0 + 42 + 15);
                        smoke.wait_frames = 4;
                        smoke.phase = 13;
                        break;
                    }
                    case 13: {
                        smoke.check(ui_state.menu_tab == anno::ui::InGameMenuTab::Audio,
                                    "Layer-2 click on InGameMenu Audio tab switched tab");
                        const int mw = std::min(win_w - 40, 840);
                        const int mh = std::min(win_h - 40, 560);
                        const int px0 = (win_w - mw) / 2;
                        const int py0 = (win_h - mh) / 2;
                        const int tab_w = (mw - 28) / 6;
                        push_click(SDL_BUTTON_LEFT, px0 + 14 + 0 * tab_w + (tab_w - 2) / 2,
                                   py0 + 42 + 15);
                        smoke.wait_frames = 4;
                        smoke.phase = 14;
                        break;
                    }
                    case 14: {
                        smoke.check(ui_state.menu_tab == anno::ui::InGameMenuTab::Game,
                                    "Layer-2 click on InGameMenu Game tab switched tab");
                        const int mw = std::min(win_w - 40, 840);
                        const int mh = std::min(win_h - 40, 560);
                        const int px0 = (win_w - mw) / 2;
                        const int py0 = (win_h - mh) / 2;
                        push_click(SDL_BUTTON_LEFT, px0 + mw / 2, py0 + 42 + 38 + 18 + 19);
                        smoke.wait_frames = 4;
                        smoke.phase = 15;
                        break;
                    }
                    case 15: { // Open MP Chat via Enter, inject real SDL_EVENT_TEXT_INPUT
                        smoke.check(ui_state.overlay == anno::ui::InGameOverlay::None,
                                    "Layer-2 click on Resume Game button closed InGameMenu");
                        push_key(SDLK_RETURN);
                        smoke.wait_frames = 4;
                        smoke.phase = 16;
                        break;
                    }
                    case 16: {
                        smoke.check(ui_state.in_game_chat_open, "Return opened Layer-2 MP chat");
                        static const char kChatMsg[] = "MP 1.52x click QA OK";
                        SDL_Event te{};
                        te.type = SDL_EVENT_TEXT_INPUT;
                        te.text.text = kChatMsg;
                        SDL_PushEvent(&te);
                        smoke.wait_frames = 4;
                        smoke.phase = 17;
                        break;
                    }
                    case 17: {
                        smoke.check(ui_state.mp_chat_input == "MP 1.52x click QA OK",
                                    "SDL_EVENT_TEXT_INPUT populated Layer-2 MP chat input");
                        smoke.pending_shot = "mp_152_03_chat_typing.png";
                        smoke.wait_frames = 2;
                        smoke.phase = 18;
                        break;
                    }
                    case 18: {
                        push_key(SDLK_RETURN);
                        smoke.wait_frames = 6;
                        smoke.phase = 19;
                        break;
                    }
                    case 19: {
                        bool found_chat = false;
                        if (const auto* mp = driver.mp_session()) {
                            for (const auto& m : mp->chat_log()) {
                                if (m.text == "MP 1.52x click QA OK") {
                                    found_chat = true;
                                }
                            }
                        }
                        smoke.check(!ui_state.in_game_chat_open && found_chat,
                                    "MP chat Enter sent and recorded message in session chat_log");
                        const bool clicked_build = click_hud_elem("tab_construction");
                        smoke.check(clicked_build, "Clicked HE tab_construction at 1.52x scale");
                        smoke.wait_frames = 4;
                        smoke.phase = 20;
                        break;
                    }
                    case 20: {
                        smoke.check(he_hud.construction_open,
                                    "1.52x click on HE tab_construction opened Construction Menu");
                        if (auto cr = find_cat_ref("roads")) {
                            const auto [px, py] = ref_to_win(cr->first, cr->second);
                            push_click(SDL_BUTTON_LEFT, px, py);
                        }
                        smoke.wait_frames = 4;
                        smoke.phase = 21;
                        break;
                    }
                    case 21: {
                        smoke.check(he_hud.open_category == "roads",
                                    "1.52x click on HE Construction Roads tab switched category");
#ifdef ANNO_VIEWER_GPU
                        smoke.check(gpu && gpu->frame && gpu->frame->errors() == 0,
                                    "Zero WebGPU validation errors across 1.52x MP UI click QA");
#endif
                        smoke.pending_shot = "mp_152_04_construction_and_chat.png";
                        smoke.wait_frames = 2;
                        smoke.phase = 22;
                        break;
                    }
                    case 22: {
                        smoke.exit_code = smoke.failures.empty() ? 0 : 1;
                        smoke.log(smoke.failures.empty()
                                      ? "=== MP 1.52x UI CLICK SMOKE: ALL CHECKS PASSED ==="
                                      : "=== MP 1.52x UI CLICK SMOKE FAILED (" +
                                            std::to_string(smoke.failures.size()) +
                                            " failures) ===");
                        std::ofstream rep(smoke.out_dir / "mp_ui_smoke_report.txt");
                        for (const auto& l : smoke.logs) {
                            rep << l << "\n";
                        }
                        running = false;
                        break;
                    }
                    default:
                        running = false;
                        break;
                    }
                }
            } else if (rot_pending != 0 && smoke.total_frames <= 4800) {
                // Wait for a deferred rotation (request_rotate) before checking cam_rot.
            } else if (smoke.total_frames > 4800) {
                smoke.check(false, "timeout exceeded (4800 frames)");
                running = false;
            } else {
                switch (smoke.phase) {
                case 0: // Wait for initial GPU world render
                    smoke.wait_frames = 25;
                    smoke.phase = 1;
                    break;
                case 1: { // Verify startup & press F4 to select flagship
                    smoke.check(driver.world() != nullptr && scene != nullptr,
                                "Endless world and scene loaded");
#ifdef ANNO_VIEWER_GPU
                    smoke.check(use_gpu && gpu && gpu->frame && gpu->frame->errors() == 0,
                                "WebGPU swapchain active with 0 errors");
#endif
                    push_key(SDLK_F4);
                    smoke.wait_frames = 4;
                    smoke.phase = 2;
                    break;
                }
                case 2: { // Right-drag pan test
                    smoke.check(selected_ship.has_value(), "F4 selected flagship");
                    smoke.saved_cam_cx = cam_cx;
                    smoke.saved_cam_cy = cam_cy;
                    push_btn(SDL_BUTTON_RIGHT, true, 520, 380);
                    push_move(490, 365);
                    push_move(460, 350);
                    push_move(430, 335);
                    push_btn(SDL_BUTTON_RIGHT, false, 430, 335);
                    smoke.wait_frames = 4;
                    smoke.phase = 3;
                    break;
                }
                case 3: { // Verify right-drag pan & test smooth wheel zoom out
                    const double moved =
                        std::hypot(cam_cx - smoke.saved_cam_cx, cam_cy - smoke.saved_cam_cy);
                    smoke.check(moved > 50.0,
                                "Right-drag camera pan moved (" + std::to_string(moved) + " px)");
                    smoke.saved_zoom = zoom_now;
                    push_move(500, 360);
                    push_wheel(-3.0f);
                    smoke.wait_frames = 18;
                    smoke.phase = 4;
                    break;
                }
                case 4: { // Verify zoom out & zoom back in
                    smoke.check(zoom_now < smoke.saved_zoom - 1.5,
                                "Mouse-wheel zoom out smooth (" + std::to_string(smoke.saved_zoom) +
                                    " -> " + std::to_string(zoom_now) + ")");
                    push_wheel(+4.0f);
                    smoke.wait_frames = 90;
                    smoke.phase = 5;
                    break;
                }
                case 5: { // Verify zoom returned past native Zoom 0, snap HOME to 1:1, sail to coast
                    smoke.check(zoom_now >= kZoomNativeTileW - 1.0 && zoom_group == 0u,
                                "Mouse-wheel zoom back to Zoom 0 (" + std::to_string(zoom_now) + ")");
                    push_key(SDLK_HOME);
                    push_key(SDLK_F4);
                    smoke.wait_frames = 25;
                    smoke.phase = 6;
                    break;
                }
                case 6: { // Right-click ocean near ship -> verify MoveCmd -> sail to nearest island coast
                    if (selected_ship) {
                        const auto ship_id = *selected_ship;
                        anno::sim::TileXY st{0, 0};
                        for (const auto& f : raw_figs) {
                            if (f.id == ship_id) {
                                st = {f.pos.x / 256, f.pos.y / 256};
                                break;
                            }
                        }
                        if (auto spx = tile_to_win({st.x + 4, st.y + 4})) {
                            push_click(SDL_BUTTON_RIGHT, spx->first, spx->second);
                        }
                    }
                    smoke.wait_frames = 6;
                    smoke.phase = 7;
                    break;
                }
                case 7: { // Verify sailing started, then sail flagship to nearest coast for live Kontor click
                    bool sailing = false;
                    if (selected_ship) {
                        for (const auto& f : raw_figs) {
                            if (f.id == *selected_ship &&
                                f.action == anno::app::FigureAction::Walk) {
                                sailing = true;
                            }
                        }
                    }
                    smoke.check(sailing, "Right-click sea issued live ship MoveCmd");
                    // Advance ship to nearest valid founding coast cleanly (same path as player sailing)
                    auto* wptr = driver.world_mut();
                    if (wptr != nullptr && selected_ship) {
                        const auto lp = driver.local_player();
                        anno::sim::TileXY st0{0, 0};
                        if (auto it = wptr->figures().by_id.find(*selected_ship);
                            it != wptr->figures().by_id.end()) {
                            const auto& sf = *wptr->figures().list.slots[it->second];
                            st0 = {sf.pos.x / 256, sf.pos.y / 256};
                        }
                        anno::sim::TileXY best_land = st0;
                        std::int64_t best_d2 = (1LL << 60);
                        for (const auto& isl : wptr->islands()) {
                            if (!isl || !isl->terrain) {
                                continue;
                            }
                            const auto r = isl->rect();
                            for (std::uint32_t ly = 0; ly < r.h; ly += 3) {
                                for (std::uint32_t lx = 0; lx < r.w; lx += 3) {
                                    const std::size_t idx =
                                        static_cast<std::size_t>(ly) * r.w + lx;
                                    if (idx < isl->terrain->height.size() &&
                                        isl->terrain->height[idx] >= 32u) {
                                        const int wx = r.x0 + static_cast<int>(lx);
                                        const int wy = r.y0 + static_cast<int>(ly);
                                        const std::int64_t d2 =
                                            static_cast<std::int64_t>(wx - st0.x) * (wx - st0.x) +
                                            static_cast<std::int64_t>(wy - st0.y) * (wy - st0.y);
                                        if (d2 < best_d2) {
                                            best_d2 = d2;
                                            best_land = {wx, wy};
                                        }
                                    }
                                }
                            }
                        }
                        int tx = best_land.x, ty = best_land.y;
                        const int sdx = (st0.x > tx) ? 1 : (st0.x < tx ? -1 : 0);
                        const int sdy = (st0.y > ty) ? 1 : (st0.y < ty ? -1 : 0);
                        for (int k = 0; k < 20; ++k) {
                            const auto* isl = wptr->island_at(tx, ty);
                            const auto ti = isl ? isl->tile_index(tx, ty) : anno::sim::kNoSlot;
                            if (!isl || !isl->terrain || ti == anno::sim::kNoSlot ||
                                ti >= isl->terrain->height.size() || isl->terrain->height[ti] == 0) {
                                break;
                            }
                            tx += sdx;
                            ty += sdy;
                        }
                        tx += sdx * 3;
                        ty += sdy * 3;
                        (void)wptr->apply(anno::sim::Command{
                            lp, anno::sim::MoveCmd{*selected_ship, tx * 256 + 128, ty * 256 + 128}});
                        bool found_beach = false;
                        for (int step = 0; step < 500 && !found_beach; ++step) {
                            (void)wptr->advance(500);
                            if (step % 4 != 3) {
                                continue;
                            }
                            anno::sim::TileXY cur = st0;
                            if (auto it = wptr->figures().by_id.find(*selected_ship);
                                it != wptr->figures().by_id.end()) {
                                const auto& sf = *wptr->figures().list.slots[it->second];
                                cur = {sf.pos.x / 256, sf.pos.y / 256};
                            }
                            for (int dy = -12; dy <= 12 && !found_beach; ++dy) {
                                for (int dx = -12; dx <= 12 && !found_beach; ++dx) {
                                    const anno::sim::TileXY cand{cur.x + dx, cur.y + dy};
                                    if (driver.evaluate_found_preview(*selected_ship, cand, 0)
                                            .valid) {
                                        smoke.beach_tile = cand;
                                        found_beach = true;
                                    }
                                }
                            }
                        }
                        smoke.check(found_beach, "Flagship reached coastal founding site");
                        if (found_beach) {
                            (void)wptr->apply(
                                anno::sim::Command{lp, anno::sim::StopCmd{*selected_ship}});
                            if (auto it = wptr->figures().by_id.find(*selected_ship);
                                it != wptr->figures().by_id.end()) {
                                const auto& sf = *wptr->figures().list.slots[it->second];
                                smoke.ship_coast_tile = {sf.pos.x / 256, sf.pos.y / 256};
                                center_camera_on_tile(smoke.ship_coast_tile.x,
                                                      smoke.ship_coast_tile.y);
                            } else {
                                center_camera_on_tile(smoke.beach_tile.x, smoke.beach_tile.y);
                            }
                            he_hud.mark_dirty();
                        }
                    }
                    smoke.wait_frames = 18;
                    smoke.phase = 75;
                    break;
                }
                case 75: { // Capture selected flagship right off the coast with its coastal selection ring!
                    smoke.pending_shot = "live_00b_coastal_ship_ring.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 76;
                    break;
                }
                case 76: { // Now arm Kontor founding and center on beach tile for live_01_kontor_ghost_rot0.png
                    founding_armed_ship = selected_ship;
                    center_camera_on_tile(smoke.beach_tile.x, smoke.beach_tile.y);
                    he_hud.mark_dirty();
                    smoke.wait_frames = 10;
                    smoke.phase = 8;
                    break;
                }
                case 8: { // Hover beach tile in rot=0 -> capture live depth-clipped Kontor ghost!
                    if (auto bpx = tile_to_win(smoke.beach_tile)) {
                        push_move(bpx->first, bpx->second);
                    }
                    smoke.wait_frames = 4;
                    smoke.phase = 9;
                    break;
                }
                case 9: {
                    smoke.pending_shot = "live_01_kontor_ghost_rot0.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 10;
                    break;
                }
                case 10: { // Live LEFT-CLICK beach pixel to found Kontor!
                    if (auto bpx = tile_to_win(smoke.beach_tile)) {
                        push_click(SDL_BUTTON_LEFT, bpx->first, bpx->second);
                    }
                    smoke.wait_frames = 18;
                    smoke.phase = 11;
                    break;
                }
                case 11: { // Verify Kontor founded, unload starting cargo, rotate camera 90 deg CW ('E')!
                    const bool founded = driver.first_own_city().has_value();
                    smoke.check(founded, "Live left-click founded Kontor #1");
                    if (founded && driver.world() != nullptr) {
                        const auto& c = game_hud.own_cities[0];
                        smoke.kontor_tile = {static_cast<int>(std::lround(c.center_x)),
                                             static_cast<int>(std::lround(c.center_y))};
                        // Unload flagship cargo (Wood/Tools/Food) into Kontor #1 (zero cheats!)
                        if (selected_ship) {
                            auto* wptr = driver.world_mut();
                            const auto lp = driver.local_player();
                            const auto kid = driver.building_at_tile(smoke.kontor_tile);
                            if (kid) {
                                (void)wptr->apply(anno::sim::Command{
                                    lp, anno::sim::MoveCmd{*selected_ship,
                                                           smoke.kontor_tile.x * 256 + 128,
                                                           smoke.kontor_tile.y * 256 + 128}});
                                for (int s = 0; s < 16; ++s) {
                                    (void)wptr->advance(500);
                                }
                                if (auto it = wptr->figures().by_id.find(*selected_ship);
                                    it != wptr->figures().by_id.end()) {
                                    const auto holds = wptr->figures().list.slots[it->second]->holds;
                                    for (std::uint32_t hi = 0; hi < holds.size(); ++hi) {
                                        const std::uint32_t tons =
                                            static_cast<std::uint32_t>(holds[hi].amount_88 / 256u);
                                        if (holds[hi].goods != 0u && tons > 0u) {
                                            (void)wptr->apply(anno::sim::Command{
                                                lp, anno::sim::UnloadCmd{*selected_ship, *kid, hi,
                                                                         holds[hi].goods, tons}});
                                        }
                                    }
                                }
                            }
                        }
                        center_camera_on_tile(smoke.kontor_tile.x, smoke.kontor_tile.y);
                    }
                    smoke.wait_frames = 6;
                    smoke.phase = 12;
                    break;
                }
                case 12: { // Press 'E' to rotate map camera 90 deg CW!
                    const auto [ox_s, oy_s] = pivot_scene_offset();
                    const int piv_x = static_cast<int>(std::lround(win_w * 0.5 + ox_s * zoom_scale));
                    const int piv_y = static_cast<int>(std::lround(win_h * 0.5 + oy_s * zoom_scale));
                    if (frame_pf) {
                        if (auto pk = pick_world_point(*frame_pf, piv_x, piv_y)) {
                            smoke.saved_tx = static_cast<double>(pk->tile.x);
                            smoke.saved_ty = static_cast<double>(pk->tile.y);
                        } else {
                            smoke.saved_tx = cam_tx_d;
                            smoke.saved_ty = cam_ty_d;
                        }
                    } else {
                        smoke.saved_tx = cam_tx_d;
                        smoke.saved_ty = cam_ty_d;
                    }
                    push_key(SDLK_E);
                    smoke.wait_frames = 8;
                    smoke.phase = 13;
                    break;
                }
                case 13: { // Wait until rotated chunks finish streaming, then verify rot=1 & press 'B'
                    if (frames && frames->busy() && smoke.total_frames < 900) {
                        break;
                    }
                    double cur_px = cam_tx_d, cur_py = cam_ty_d;
                    const auto [ox_s, oy_s] = pivot_scene_offset();
                    const int piv_x = static_cast<int>(std::lround(win_w * 0.5 + ox_s * zoom_scale));
                    const int piv_y = static_cast<int>(std::lround(win_h * 0.5 + oy_s * zoom_scale));
                    if (frame_pf) {
                        if (auto pk = pick_world_point(*frame_pf, piv_x, piv_y)) {
                            cur_px = static_cast<double>(pk->tile.x);
                            cur_py = static_cast<double>(pk->tile.y);
                        }
                    }
                    const double drift =
                        std::hypot(cur_px - smoke.saved_tx, cur_py - smoke.saved_ty);
                    smoke.check(cam_rot == 1u && drift < 1.5,
                                "Key 'E' rotated camera to rot=1 with center drift=" +
                                    std::to_string(drift));
                    bool pick_ok = false;
                    if (auto kpx = tile_to_win(smoke.kontor_tile); kpx && frame_pf) {
                        if (auto pk = pick_world_point(*frame_pf, kpx->first, kpx->second)) {
                            pick_ok = (std::abs(pk->tile.x - smoke.kontor_tile.x) <= 1 &&
                                       std::abs(pk->tile.y - smoke.kontor_tile.y) <= 1);
                        }
                    }
                    smoke.check(pick_ok, "Mouse world picking exact at cam_rot=1");
                    push_key(SDLK_B);
                    smoke.wait_frames = 5;
                    smoke.phase = 14;
                    break;
                }
                case 14: { // Verify Construction open with NOTHING armed -> capture nodim shot, then click Roads
                    smoke.check(he_hud.construction_open && !armed_build_type.has_value() &&
                                    !founding_armed_ship.has_value() &&
                                    !selected_building.has_value(),
                                "Key 'B' opened HE Construction menu with nothing armed (no dim veil)");
                    smoke.pending_shot = "live_01b_construction_open_nodim.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 141;
                    break;
                }
                case 141: { // Click Roads tab in Construction menu (cam_rot=1)
                    if (auto cr = find_cat_ref("roads")) {
                        const auto [px, py] = ref_to_win(cr->first, cr->second);
                        push_click(SDL_BUTTON_LEFT, px, py);
                    }
                    smoke.wait_frames = 4;
                    smoke.phase = 15;
                    break;
                }
                case 15: { // Click Dirt Road (2520) cell in HE Construction menu
                    if (auto cr = find_cell_ref(2520u)) {
                        const auto [px, py] = ref_to_win(cr->first, cr->second);
                        push_click(SDL_BUTTON_LEFT, px, py);
                    }
                    smoke.wait_frames = 4;
                    smoke.phase = 16;
                    break;
                }
                case 16: { // Find valid 5-tile inland road span through DENSE FOREST in rot=1 view!
                    smoke.check(armed_build_type && armed_build_type->v == 2520u,
                                "Live HUD click armed Dirt Road (2520)");
                    const auto tile_h = [&](anno::sim::TileXY t) -> int {
                        const auto* isl = driver.world() ? driver.world()->island_at(t.x, t.y)
                                                         : nullptr;
                        const auto ti = isl ? isl->tile_index(t.x, t.y) : anno::sim::kNoSlot;
                        return isl && isl->terrain && ti != anno::sim::kNoSlot &&
                                       ti < isl->terrain->height.size()
                                   ? static_cast<int>(isl->terrain->height[ti])
                                   : 0;
                    };
                    const auto corridor_trees = [&](anno::sim::TileXY a, anno::sim::TileXY b) -> int {
                        const auto* wptr = driver.world();
                        if (wptr == nullptr) return 0;
                        const auto* isl = wptr->island_at(a.x, a.y);
                        if (isl == nullptr) return 0;
                        const int x0 = std::min(a.x, b.x) - 2, x1 = std::max(a.x, b.x) + 2;
                        const int y0 = std::min(a.y, b.y) - 2, y1 = std::max(a.y, b.y) + 2;
                        int cnt = 0;
                        for (int y = y0; y <= y1; ++y) {
                            for (int x = x0; x <= x1; ++x) {
                                const auto ti = isl->tile_index(x, y);
                                if (ti == anno::sim::kNoSlot) continue;
                                const auto ci = wptr->types().crop_info(
                                    anno::sim::TypeId{isl->tiles.object(ti)});
                                if (ci.is_tree) ++cnt;
                            }
                        }
                        return cnt;
                    };
                    bool found_road = false;
                    int best_score = -1;
                    int best_spread = -1;
                    int best_trees = 0;
                    for (int dy = -12; dy <= 12; ++dy) {
                        for (int dx = -12; dx <= 12; ++dx) {
                            const anno::sim::TileXY a{smoke.kontor_tile.x + dx,
                                                      smoke.kontor_tile.y + dy};
                            for (int horiz = 0; horiz < 2; ++horiz) {
                                const anno::sim::TileXY b = horiz == 0 ? anno::sim::TileXY{a.x + 4, a.y}
                                                                       : anno::sim::TileXY{a.x, a.y + 4};
                                const auto bp = driver.evaluate_build_preview(
                                    anno::sim::TypeId{2520u}, a, b, 0, &road_deck);
                                if (bp.verdict != anno::sim::Reject::None ||
                                    bp.commit_records.size() < 5u) {
                                    continue;
                                }
                                bool has_pier = false;
                                for (const auto& rec : bp.commit_records) {
                                    if (rec.type.v == 2529u || rec.type.v == 2509u) {
                                        has_pier = true;
                                        break;
                                    }
                                }
                                if (has_pier) {
                                    continue;
                                }
                                const int trees = corridor_trees(a, b);
                                int lo = tile_h(a), hi = lo;
                                for (int s = 1; s <= 4; ++s) {
                                    const anno::sim::TileXY pt =
                                        horiz == 0 ? anno::sim::TileXY{a.x + s, a.y}
                                                   : anno::sim::TileXY{a.x, a.y + s};
                                    lo = std::min(lo, tile_h(pt));
                                    hi = std::max(hi, tile_h(pt));
                                }
                                const int score = trees * 100 + (hi - lo);
                                if (score > best_score) {
                                    best_score = score;
                                    best_spread = hi - lo;
                                    best_trees = trees;
                                    smoke.road_start = a;
                                    smoke.road_end = b;
                                    smoke.forest_bldg_tile = {
                                        (a.x + b.x) / 2, (a.y + b.y) / 2};
                                    found_road = true;
                                }
                            }
                        }
                    }
                    smoke.check(found_road, "Found valid road drag span in rot=1 view");
                    smoke.log("road span terrain height spread " + std::to_string(best_spread) +
                              " corridor_trees=" + std::to_string(best_trees));
                    smoke.saved_bldg_count = count_own_tile_objects(2500u, 2535u);
                    if (found_road) {
                        center_camera_on_tile((smoke.road_start.x + smoke.road_end.x) / 2,
                                              (smoke.road_start.y + smoke.road_end.y) / 2);
                        // Temporarily disarm to capture exact BEFORE reference over this forest patch!
                        armed_build_type.reset();
                        he_hud.mark_dirty();
                    }
                    smoke.wait_frames = 10;
                    smoke.phase = 165;
                    break;
                }
                case 165: { // Capture dense-forest BEFORE reference, then re-arm Dirt Road & start drag!
                    if (frames && frames->busy() && smoke.total_frames < 950) {
                        break;
                    }
                    smoke.pending_shot = "live_02_forest_before.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 166;
                    break;
                }
                case 166: { // Re-arm Dirt Road (2520) and press mouse on road_start
                    armed_build_type = anno::sim::TypeId{2520u};
                    he_hud.construction_open = true;
                    he_hud.placement_open = true;
                    he_hud.mark_dirty();
                    if (auto p0 = tile_to_win(smoke.road_start); p0 && tile_to_win(smoke.road_end)) {
                        const auto p1 = *tile_to_win(smoke.road_end);
                        smoke.log("road span window px (" + std::to_string(p0->first) + "," +
                                  std::to_string(p0->second) + ")-(" + std::to_string(p1.first) +
                                  "," + std::to_string(p1.second) + ")");
                        push_move(p0->first, p0->second);
                        push_btn(SDL_BUTTON_LEFT, true, p0->first, p0->second);
                    }
                    smoke.wait_frames = 3;
                    smoke.phase = 17;
                    break;
                }
                case 17: { // Drag mouse to road_end while holding LEFT button -> capture mid-drag ghost!
                    if (auto p1 = tile_to_win(smoke.road_end)) {
                        push_move(p1->first, p1->second);
                    }
                    smoke.wait_frames = 4;
                    smoke.phase = 18;
                    break;
                }
                case 18: {
                    smoke.check(build_dragging, "Live road drag active in cam_rot=1");
                    smoke.pending_shot = "live_02_road_drag_rot90.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 19;
                    break;
                }
                case 19: { // Release LEFT button to commit dragged road in cam_rot=1!
                    if (auto p1 = tile_to_win(smoke.road_end)) {
                        push_btn(SDL_BUTTON_LEFT, false, p1->first, p1->second);
                    }
                    smoke.wait_frames = 18;
                    smoke.phase = 20;
                    break;
                }
                case 20: { // Verify road built, hover armed Building over dense forest for tree-hide shot, then pier!
                    const std::size_t now_n = count_own_tile_objects(2500u, 2535u);
                    smoke.check(now_n > smoke.saved_bldg_count,
                                "Live road drag committed in cam_rot=1 (" +
                                    std::to_string(smoke.saved_bldg_count) + " -> " +
                                    std::to_string(now_n) + " road tiles)");
                    if (std::getenv("OPEN1503_TOUCH_SMOKE") != nullptr) {
                        smoke.phase = 8998; // the finger test instead of the rest
                        break;
                    }
                    // Hover Pioneer House (501) over dense forest right next to our road to verify
                    // 2-tile building tree-hiding in live_02c_building_forest_hide.png!
                    armed_build_type = anno::sim::TypeId{501u};
                    he_hud.mark_dirty();
                    if (auto fp = tile_to_win(smoke.forest_bldg_tile)) {
                        push_move(fp->first, fp->second);
                    }
                    smoke.wait_frames = 5;
                    smoke.phase = 2005;
                    break;
                }
                case 8998: { // Touch: the frame rate opens the graphics options
                    disarm_tools();
                    const auto& pill = he_hud.row.fps;
                    smoke.check(pill.has_value(), "Touch: the frame rate is shown");
                    if (pill) {
                        const auto ht = he_hud.transform(win_w, win_h, ui_state.graphics.ui_scale);
                        const double x = ht.off_x + ht.k * (pill->x + pill->w / 2);
                        const double y = ht.off_y + ht.k * (pill->y + pill->h / 2);
                        push_finger(SDL_EVENT_FINGER_DOWN, 1, x, y);
                        push_finger(SDL_EVENT_FINGER_UP, 1, x, y);
                    }
                    smoke.wait_frames = 10;
                    smoke.phase = 8999;
                    break;
                }
                case 8999: {
                    smoke.check(ui_state.overlay == anno::ui::InGameOverlay::InGameMenu &&
                                    ui_state.menu_tab == anno::ui::InGameMenuTab::GraphicsWater,
                                "Touch: tapping the frame rate opens the graphics options");
                    ui_state.overlay = anno::ui::InGameOverlay::None;
                    smoke.wait_frames = 5;
                    smoke.phase = 9030;
                    break;
                }
                case 9030: { // Touch: the speed goes 1x, 2x, 4x, 8x, 1x; also with a building in hand
                    static constexpr std::array<std::uint32_t, 5> kSpeeds{100u, 200u, 400u, 800u,
                                                                          100u};
                    static std::size_t taps = 0;
                    if (taps == 0) {
                        driver.set_speed(100);
                        armed_build_type = anno::sim::TypeId{kTouchSmokeType};
                    }
                    smoke.check(driver.speed_percent() == kSpeeds[taps],
                                "Touch: speed " + std::to_string(kSpeeds[taps]) + " after " +
                                    std::to_string(taps) + " taps");
                    if (taps == 1) {
                        smoke.pending_shot = "touch_05_top_row.png";
                    }
                    smoke.check(armed_build_type.has_value(), "Touch: the row keeps the tool");
                    const bool done = ++taps == kSpeeds.size();
                    const auto& pill = done ? he_hud.row.pause : he_hud.row.clock;
                    const auto ht = he_hud.transform(win_w, win_h, ui_state.graphics.ui_scale);
                    const double x = ht.off_x + ht.k * (pill.x + pill.w / 2);
                    const double y = ht.off_y + ht.k * (pill.y + pill.h / 2);
                    push_finger(SDL_EVENT_FINGER_DOWN, 1, x, y);
                    push_finger(SDL_EVENT_FINGER_UP, 1, x, y);
                    smoke.wait_frames = 10;
                    smoke.phase = done ? 9031 : 9030;
                    break;
                }
                case 9031: {
                    smoke.check(driver.is_paused(), "Touch: the row pauses");
                    smoke.pending_shot = "touch_06_paused.png";
                    smoke.wait_frames = 5;
                    smoke.phase = 9032;
                    break;
                }
                case 9032: {
                    driver.set_paused(false);
                    disarm_tools();
                    he_hud.mark_dirty();
                    smoke.wait_frames = 5;
                    smoke.phase = 9000;
                    break;
                }
                case 9000: { // Touch: mark the road for demolition with one finger
                    disarm_tools();
                    demolish_armed = true;
                    he_hud.mark_dirty();
                    smoke.saved_bldg_count = count_own_tile_objects(2500u, 2535u);
                    const auto a = tile_to_win(smoke.road_start), b = tile_to_win(smoke.road_end);
                    smoke.check(a && b, "Touch: road is in view");
                    if (a && b) {
                        push_finger(SDL_EVENT_FINGER_DOWN, 1, a->first, a->second);
                        push_finger(SDL_EVENT_FINGER_MOTION, 1, b->first, b->second);
                        push_finger(SDL_EVENT_FINGER_UP, 1, b->first, b->second);
                    }
                    smoke.wait_frames = 20;
                    smoke.phase = 9001;
                    break;
                }
                case 9001: { // Marked, not demolished; confirm
                    smoke.check(touch_demolish.has_value(), "Touch: demolition is marked");
                    smoke.check(count_own_tile_objects(2500u, 2535u) == smoke.saved_bldg_count,
                                "Touch: nothing is demolished before confirming");
                    smoke.pending_shot = "touch_01_demolish_mark.png";
                    smoke.wait_frames = 3;
                    smoke.phase = 9002;
                    break;
                }
                case 9002: {
                    smoke.check(tap_tool(anno::app::TouchTool::Accept),
                                "Touch: the mark has an accept button");
                    smoke.wait_frames = 25;
                    smoke.phase = 9003;
                    break;
                }
                case 9003: { // Demolished; then place a forester with preview and confirm
                    smoke.check(count_own_tile_objects(2500u, 2535u) < smoke.saved_bldg_count,
                                "Touch: confirming demolishes");
                    disarm_tools();
                    const anno::sim::TypeId type{kTouchSmokeType};
                    bool found = false;
                    for (int r = 1; r < 14 && !found; ++r) {
                        for (int dy = -r; dy <= r && !found; ++dy) {
                            for (int dx = -r; dx <= r && !found; ++dx) {
                                if (std::max(std::abs(dx), std::abs(dy)) != r) {
                                    continue;
                                }
                                const anno::sim::TileXY t{smoke.road_start.x + dx,
                                                          smoke.road_start.y + dy};
                                const auto px = tile_to_win(t);
                                if (!px) {
                                    continue;
                                }
                                const auto pick = pick_world_point(*frame_pf, px->first, px->second);
                                if (!pick) {
                                    continue;
                                }
                                const auto bp = driver.evaluate_build_preview(
                                    type, pick->tile, pick->tile, build_rot, &road_deck);
                                if (bp.city && bp.valid_count > 0 &&
                                    bp.verdict == anno::sim::Reject::None) {
                                    smoke.forester_tile = t;
                                    found = true;
                                }
                            }
                        }
                    }
                    smoke.check(found, "Touch: a building site is in view");
                    armed_build_type = type;
                    he_hud.mark_dirty();
                    smoke.saved_bldg_count = count_own_tile_objects(kTouchSmokeType, kTouchSmokeType);
                    smoke.wait_frames = 5;
                    smoke.phase = 9004;
                    break;
                }
                case 9004: {
                    if (const auto p = tile_to_win(smoke.forester_tile)) {
                        push_finger(SDL_EVENT_FINGER_DOWN, 1, p->first, p->second);
                        push_finger(SDL_EVENT_FINGER_UP, 1, p->first, p->second);
                    }
                    smoke.wait_frames = 20;
                    smoke.phase = 9005;
                    break;
                }
                case 9005: {
                    smoke.check(count_own_tile_objects(kTouchSmokeType, kTouchSmokeType) ==
                                    smoke.saved_bldg_count,
                                "Touch: a tap only shows the preview");
                    const auto p = tile_to_win(smoke.forester_tile);
                    smoke.check(p && std::abs(mouse_x - p->first) <= 2 &&
                                    std::abs(mouse_y - p->second) <= 2,
                                "Touch: the preview is where the finger was");
                    smoke.pending_shot = "touch_02_preview.png";
                    smoke.wait_frames = 3;
                    smoke.phase = 9012;
                    break;
                }
                case 9012: { // Take it along by its edge and bring it back: it keeps its offset
                    if (const auto p = tile_to_win(smoke.forester_tile)) {
                        const int x = p->first + 14, y = p->second + 6;
                        push_finger(SDL_EVENT_FINGER_DOWN, 1, x, y);
                        push_finger(SDL_EVENT_FINGER_MOTION, 1, x - 60, y - 50);
                        push_finger(SDL_EVENT_FINGER_MOTION, 1, x - 120, y - 70);
                        push_finger(SDL_EVENT_FINGER_UP, 1, x - 120, y - 70);
                    }
                    smoke.wait_frames = 20;
                    smoke.phase = 9096;
                    break;
                }
                case 9096: { // Then hold it for longer than a long press, and only then move
                    const auto p = tile_to_win(smoke.forester_tile);
                    smoke.check(p && std::abs(mouse_x - (p->first - 120)) <= 2 &&
                                    std::abs(mouse_y - (p->second - 70)) <= 2,
                                "Touch: the preview is taken along without a jump");
                    push_finger(SDL_EVENT_FINGER_DOWN, 1, mouse_x + 10, mouse_y);
                    smoke.saved_ms = now_ms;
                    smoke.phase = 9097;
                    break;
                }
                case 9097: {
                    if (now_ms - smoke.saved_ms < anno::app::TouchInput::kLongPressMs + 200) {
                        break;
                    }
                    smoke.check(armed_build_type.has_value(),
                                "Touch: a finger at rest on the preview keeps the tool");
                    if (const auto p = tile_to_win(smoke.forester_tile)) {
                        push_finger(SDL_EVENT_FINGER_MOTION, 1, p->first + 10, p->second);
                        push_finger(SDL_EVENT_FINGER_UP, 1, p->first + 10, p->second);
                    }
                    smoke.wait_frames = 20;
                    smoke.phase = 9098;
                    break;
                }
                case 9098: { // Beside it the finger moves the map, and the preview stays on its ground
                    const auto p = tile_to_win(smoke.forester_tile);
                    smoke.check(p && std::abs(mouse_x - p->first) <= 2 &&
                                    std::abs(mouse_y - p->second) <= 2,
                                "Touch: the preview is back");
                    smoke.saved_cam_cx = cam_cx;
                    const int x = win_w / 5, y = win_h * 7 / 10;
                    push_finger(SDL_EVENT_FINGER_DOWN, 1, x, y);
                    push_finger(SDL_EVENT_FINGER_MOTION, 1, x + 60, y);
                    push_finger(SDL_EVENT_FINGER_MOTION, 1, x + 100, y);
                    smoke.pending_shot = "touch_10_pan_placing.png";
                    smoke.wait_frames = 10;
                    smoke.phase = 9099;
                    break;
                }
                case 9099: {
                    smoke.check(cam_cx != smoke.saved_cam_cx, "Touch: beside the preview the map moves");
                    smoke.check(hover_pick && hover_pick->tile.x == smoke.forester_tile.x &&
                                    hover_pick->tile.y == smoke.forester_tile.y && tool_target,
                                "Touch: the preview stays on its ground while the map moves");
                    push_finger(SDL_EVENT_FINGER_UP, 1, win_w / 5 + 100, win_h * 7 / 10);
                    smoke.wait_frames = 40;
                    smoke.phase = 9013;
                    break;
                }
                case 9013: {
                    const auto p = tile_to_win(smoke.forester_tile);
                    smoke.check(p && std::abs(mouse_x - p->first) <= 2 &&
                                    std::abs(mouse_y - p->second) <= 2,
                                "Touch: after moving the map the preview is still there");
                    const bool clear =
                        tool_target && touch_tools.size() == 3 &&
                        std::all_of(touch_tools.begin(), touch_tools.end(), [&](const auto& b) {
                            const auto& r = b.rect;
                            const auto& t = *tool_target;
                            const bool apart = r.x >= t.right() || r.right() <= t.x ||
                                               r.y >= t.bottom() || r.bottom() <= t.y;
                            return apart && touch_on_map(static_cast<float>(r.x) / dpi,
                                                         static_cast<float>(r.bottom()) / dpi) &&
                                   touch_on_map(static_cast<float>(r.right()) / dpi,
                                                static_cast<float>(r.y) / dpi);
                        });
                    smoke.check(clear, "Touch: the buttons are beside the preview, on the map");
                    smoke.saved_rot = build_rot;
                    (void)tap_tool(anno::app::TouchTool::Rotate);
                    smoke.wait_frames = 10;
                    smoke.phase = 9094;
                    break;
                }
                case 9094: {
                    smoke.check(build_rot != smoke.saved_rot, "Touch: the rotate button turns it");
                    const auto p = tile_to_win(smoke.forester_tile);
                    smoke.check(p && std::abs(mouse_x - p->first) <= 2 &&
                                    std::abs(mouse_y - p->second) <= 2,
                                "Touch: a button leaves the preview where it is");
                    build_rot = smoke.saved_rot;
                    smoke.wait_frames = 5;
                    smoke.phase = 9006;
                    break;
                }
                case 9006: {
                    (void)tap_tool(anno::app::TouchTool::Accept);
                    smoke.wait_frames = 25;
                    smoke.phase = 9007;
                    break;
                }
                case 9007: { // Built; then a centred pinch with a ship selected
                    smoke.check(count_own_tile_objects(kTouchSmokeType, kTouchSmokeType) >
                                    smoke.saved_bldg_count,
                                "Touch: confirming builds");
                    smoke.check(tap_tool(anno::app::TouchTool::Cancel),
                                "Touch: the tool has a cancel button");
                    smoke.wait_frames = 10;
                    smoke.phase = 9095;
                    break;
                }
                case 9095: {
                    smoke.check(!armed_build_type, "Touch: the cancel button puts the tool away");
                    for (std::uint32_t id = 1; id < 4000 && !armed_build_type; ++id) {
                        const auto* bt = driver.registry()->find(anno::sim::TypeId{id});
                        if (bt != nullptr && bt->cls == anno::sim::RuntimeClass::House) {
                            armed_build_type = anno::sim::TypeId{id};
                        }
                    }
                    smoke.saved_bldg_count = count_own_buildings();
                    smoke.wait_frames = 10;
                    smoke.phase = 9100;
                    break;
                }
                case 9100: { // A house is taken along as well, instead of drawing out a block
                    smoke.check(armed_build_type && tool_target, "Touch: a house has a preview");
                    smoke.box_from = {mouse_x, mouse_y};
                    push_finger(SDL_EVENT_FINGER_DOWN, 1, mouse_x + 6, mouse_y);
                    push_finger(SDL_EVENT_FINGER_MOTION, 1, mouse_x - 74, mouse_y - 40);
                    push_finger(SDL_EVENT_FINGER_UP, 1, mouse_x - 74, mouse_y - 40);
                    smoke.wait_frames = 20;
                    smoke.phase = 9101;
                    break;
                }
                case 9101: {
                    smoke.check(std::abs(mouse_x - (smoke.box_from.first - 80)) <= 2 &&
                                    std::abs(mouse_y - (smoke.box_from.second - 40)) <= 2 &&
                                    count_own_buildings() == smoke.saved_bldg_count,
                                "Touch: a house is taken along, and none is built");
                    smoke.saved_cam_cx = cam_cx;
                    push_finger(SDL_EVENT_FINGER_DOWN, 1, win_w / 5, win_h * 7 / 10);
                    push_finger(SDL_EVENT_FINGER_MOTION, 1, win_w / 5 + 60, win_h * 7 / 10);
                    push_finger(SDL_EVENT_FINGER_MOTION, 1, win_w / 5 + 90, win_h * 7 / 10);
                    push_finger(SDL_EVENT_FINGER_UP, 1, win_w / 5 + 90, win_h * 7 / 10);
                    smoke.wait_frames = 30;
                    smoke.phase = 9102;
                    break;
                }
                case 9102: { // With the selection button on, the same drag draws out a block
                    smoke.check(cam_cx != smoke.saved_cam_cx &&
                                    count_own_buildings() == smoke.saved_bldg_count,
                                "Touch: beside a house the map moves");
                    smoke.saved_cam_cx = cam_cx;
                    smoke.check(tap_side(anno::app::TouchTool::Select), "Touch: the selection button is there");
                    push_finger(SDL_EVENT_FINGER_DOWN, 1, win_w / 5, win_h * 7 / 10);
                    push_finger(SDL_EVENT_FINGER_MOTION, 1, win_w / 5 + 60, win_h * 7 / 10);
                    push_finger(SDL_EVENT_FINGER_MOTION, 1, win_w / 5 + 90, win_h * 7 / 10);
                    smoke.wait_frames = 15;
                    smoke.phase = 9103;
                    break;
                }
                case 9103: {
                    smoke.check(house_dragging && cam_cx == smoke.saved_cam_cx,
                                "Touch: with the selection button a block of houses is drawn out");
                    smoke.check(he_hud.side_selecting, "Touch: the selection button shows it is on");
                    disarm_tools(); // before the finger lifts: nothing is built
                    push_finger(SDL_EVENT_FINGER_UP, 1, win_w / 5 + 90, win_h * 7 / 10);
                    (void)tap_side(anno::app::TouchTool::Select);
                    smoke.wait_frames = 15;
                    smoke.phase = 9104;
                    break;
                }
                case 9104: {
                    smoke.check(!touch_box_select && !house_dragging, "Touch: the block is put away");
                    selected_ship.reset();
                    if (const auto at = side_at(anno::app::TouchTool::NextShip)) {
                        push_finger(SDL_EVENT_FINGER_DOWN, 1, at->first, at->second);
                    }
                    smoke.saved_ms = now_ms;
                    smoke.phase = 9105;
                    break;
                }
                case 9105: { // Held, a button at the left edge says what it does
                    if (now_ms - smoke.saved_ms < anno::app::TouchInput::kLongPressMs + 200) {
                        break;
                    }
                    smoke.check(touch_tool_held && touch_tool_held->explained,
                                "Touch: holding a button names it");
                    if (const auto at = side_at(anno::app::TouchTool::NextShip)) {
                        push_finger(SDL_EVENT_FINGER_UP, 1, at->first, at->second);
                    }
                    smoke.wait_frames = 10;
                    smoke.phase = 9106;
                    break;
                }
                case 9106: {
                    smoke.check(!selected_ship, "Touch: and then does nothing");
                    smoke.saved_cam = {cam_cx, cam_cy};
                    (void)tap_side(anno::app::TouchTool::NextShip);
                    smoke.wait_frames = 40;
                    smoke.phase = 9107;
                    break;
                }
                case 9107: {
                    smoke.check(selected_ship.has_value() &&
                                    side_at(anno::app::TouchTool::Board).has_value(),
                                "Touch: the ship button selects one, which can then land units");
                    smoke.pending_shot = "touch_11_side.png";
                    smoke.wait_frames = 5;
                    smoke.phase = 9108;
                    break;
                }
                case 9108: {
                    selected_ship.reset();
                    std::tie(cam_cx, cam_cy) = smoke.saved_cam; // the ship button showed the ship
                    he_hud.construction_open = false;
                    smoke.saved_zoom = zoom_target;
                    smoke.saved_cam_cx = cam_cx;
                    const int cx = win_w * 2 / 5, cy = win_h / 2;
                    push_finger(SDL_EVENT_FINGER_DOWN, 1, cx - 60, cy);
                    push_finger(SDL_EVENT_FINGER_DOWN, 2, cx + 60, cy);
                    for (int i = 1; i <= 8; ++i) {
                        push_finger(SDL_EVENT_FINGER_MOTION, 1, cx - 60 + 5 * i, cy);
                        push_finger(SDL_EVENT_FINGER_MOTION, 2, cx + 60 - 5 * i, cy);
                    }
                    push_finger(SDL_EVENT_FINGER_UP, 1, cx - 20, cy);
                    push_finger(SDL_EVENT_FINGER_UP, 2, cx + 20, cy);
                    smoke.wait_frames = 30;
                    smoke.phase = 9008;
                    break;
                }
                case 9008: { // Zoomed; then drag the map with one finger
                    smoke.check(zoom_target < smoke.saved_zoom * 0.8, "Touch: pinching zooms out");
                    smoke.saved_cam_cx = cam_cx;
                    push_finger(SDL_EVENT_FINGER_DOWN, 1, win_w / 2, win_h / 2);
                    push_finger(SDL_EVENT_FINGER_MOTION, 1, win_w / 2 - 150, win_h / 2);
                    push_finger(SDL_EVENT_FINGER_UP, 1, win_w / 2 - 150, win_h / 2);
                    smoke.wait_frames = 20;
                    smoke.phase = 9009;
                    break;
                }
                case 9009: { // Panned; then leave the app
                    smoke.check(std::abs(cam_cx - smoke.saved_cam_cx) > 50.0,
                                "Touch: one finger pans the map");
                    std::error_code ec;
                    const auto regular = driver.saves_dir() / "Autosave.o153save";
                    const auto on_leave = driver.saves_dir() / (std::string(kLeaveSlot) + ".o153save");
                    fs::remove(regular, ec);
                    fs::remove(on_leave, ec);
                    SDL_Event e{};
                    e.type = SDL_EVENT_WILL_ENTER_BACKGROUND;
                    const auto t0 = Clock::now();
                    SDL_PushEvent(&e);
                    smoke.log("autosave took " +
                              std::to_string(std::chrono::duration<double, std::milli>(
                                                 Clock::now() - t0)
                                                 .count()) +
                              " ms");
                    smoke.check(fs::file_size(on_leave, ec) > 1000 && !ec &&
                                    !fs::exists(fs::path(on_leave) += ".part") &&
                                    !fs::exists(regular),
                                "Leaving the app writes a complete save of its own");
                    const std::size_t before = count_own_tile_objects(1u, 9999u);
                    const auto lr = driver.load_save_file(on_leave);
                    smoke.check(lr.ok() && count_own_tile_objects(1u, 9999u) == before,
                                "The autosave loads with the same buildings");
                    sync_scene_renderer(true);
                    smoke.check(std::any_of(ui_state.saves.begin(), ui_state.saves.end(),
                                            [&](const auto& s) { return s.name == kLeaveSlot; }),
                                "The autosave is in the list of saves");
                    fs::copy_file(on_leave, regular, ec); // the autosave before the next one
                    for (const char* old : {"Autosave 2.o153save", "Autosave 3.o153save"}) {
                        fs::remove(driver.saves_dir() / old, ec);
                    }
                    autosave_play_ms = kAutosaveEveryMs; // due now
                    smoke.wait_frames = 10;
                    smoke.phase = 9014;
                    break;
                }
                case 9014: {
                    smoke.check(fs::exists(driver.saves_dir() / "Autosave.o153save") &&
                                    fs::exists(driver.saves_dir() / "Autosave 2.o153save") &&
                                    autosave_play_ms < kAutosaveEveryMs / 2,
                                "Playing autosaves and keeps the one before");
                    autosave_play_ms = kAutosaveEveryMs;
                    push_key(SDLK_F8);
                    smoke.wait_frames = 10;
                    smoke.phase = 9015;
                    break;
                }
                case 9015: {
                    smoke.check(fs::exists(driver.saves_dir() / "Autosave 3.o153save"),
                                "Three autosaves are kept");
                    smoke.check(driver.speed_percent() == 800u, "The speed key sets 8x");
                    push_key(SDLK_P);
                    smoke.wait_frames = 5;
                    smoke.phase = 9017;
                    break;
                }
                case 9017: { // Paused by now: a save that falls due has to wait
                    autosave_play_ms = kAutosaveEveryMs;
                    smoke.wait_frames = 10;
                    smoke.phase = 9016;
                    break;
                }
                case 9016: {
                    smoke.check(driver.is_paused() && autosave_play_ms == kAutosaveEveryMs,
                                "Paused: no autosave");
                    autosave_play_ms = 0.0;
                    push_key(SDLK_P);
                    push_key(SDLK_F5);
                    he_hud.construction_open = false;
                    he_hud.mark_dirty();
                    push_key(SDLK_B);
                    smoke.wait_frames = 8;
                    smoke.phase = 9020;
                    break;
                }
                case 9020: { // Hold a finger on a category of the build menu
                    const auto cr = find_cat_ref("farms");
                    smoke.check(he_hud.construction_open && cr, "Touch: the build menu is open");
                    if (cr) {
                        const auto [px, py] = ref_to_win(cr->first, cr->second);
                        push_finger(SDL_EVENT_FINGER_DOWN, 1, px, py);
                    }
                    smoke.saved_ms = now_ms;
                    smoke.wait_frames = 2;
                    smoke.phase = 9021;
                    break;
                }
                case 9021: {
                    if (now_ms - smoke.saved_ms < 700) {
                        break; // a long press takes time, not frames
                    }
                    smoke.check(!hud_tip.empty(), "Touch: holding explains (" + hud_tip + ")");
                    smoke.check(he_hud.construction_open, "Touch: holding keeps the menu open");
                    smoke.pending_shot = "touch_04_explain.png";
                    if (const auto cr = find_cat_ref("farms")) {
                        const auto [px, py] = ref_to_win(cr->first, cr->second);
                        push_finger(SDL_EVENT_FINGER_UP, 1, px, py);
                    }
                    smoke.wait_frames = 8;
                    smoke.phase = 9040;
                    break;
                }
                case 9040: { // Tap the category
                    smoke.check(!hud_tip.empty(), "Touch: the explanation outlasts the finger");
                    if (const auto cr = find_cat_ref("farms")) {
                        const auto [px, py] = ref_to_win(cr->first, cr->second);
                        push_finger(SDL_EVENT_FINGER_DOWN, 1, px, py);
                        push_finger(SDL_EVENT_FINGER_UP, 1, px, py);
                    }
                    smoke.wait_frames = 10;
                    smoke.phase = 9041;
                    break;
                }
                case 9041: { // Tap a locked building
                    smoke.check(he_hud.open_category == "farms", "Touch: a tap opens the category");
                    smoke.check(hud_tip.empty(), "Touch: a tapped category is not explained");
                    smoke.pending_shot = "touch_07_category.png";
                    const auto elig = driver.construction_eligibility();
                    const auto& g = he_hud.construction.grid;
                    bool found = false;
                    for (int cell = 0; cell < g.cols * g.rows && !found; ++cell) {
                        const double x = g.origin_x + (cell % g.cols) * g.cell_px + g.sprite / 2;
                        const double y = g.origin_y + (cell / g.cols) * g.cell_px + g.sprite / 2;
                        found = he_hud.menu->click(x, y, "farms", false, &elig).kind ==
                                anno::app::ConstructionClickKind::Locked;
                        if (found) {
                            const auto [px, py] = ref_to_win(x, y);
                            push_finger(SDL_EVENT_FINGER_DOWN, 1, px, py);
                            push_finger(SDL_EVENT_FINGER_UP, 1, px, py);
                        }
                    }
                    smoke.check(found, "Touch: a building is locked");
                    smoke.wait_frames = 10;
                    smoke.phase = 9042;
                    break;
                }
                case 9042: {
                    smoke.check(!armed_build_type && !hud_tip.empty(),
                                "Touch: a locked building shows its costs (" + hud_tip + ")");
                    smoke.pending_shot = "touch_08_locked.png";
                    smoke.saved_ms = now_ms;
                    smoke.wait_frames = 5;
                    smoke.phase = 9043;
                    break;
                }
                case 9043: { // Then tap the gap right of a building that can be built
                    if (now_ms - smoke.saved_ms < kTouchTipMs + 200) {
                        break;
                    }
                    smoke.check(hud_tip.empty(), "Touch: the explanation ends by itself");
                    const auto& g = he_hud.construction.grid;
                    const auto cell = find_cell_ref(kTouchSmokeType);
                    const auto at = cell ? he_hud.menu->cell_at(cell->first, cell->second)
                                         : std::nullopt;
                    smoke.check(at.has_value(), "Touch: the building is in the menu");
                    if (at) {
                        const auto [px, py] = ref_to_win(
                            g.origin_x + at->first * g.cell_px + (g.cell_px + g.sprite) / 2.0,
                            cell->second);
                        push_finger(SDL_EVENT_FINGER_DOWN, 1, px, py);
                        push_finger(SDL_EVENT_FINGER_UP, 1, px, py);
                    }
                    smoke.wait_frames = 12;
                    smoke.phase = 9044;
                    break;
                }
                case 9044: {
                    smoke.check(armed_build_type == anno::sim::TypeId{kTouchSmokeType},
                                "Touch: a tap beside the picture takes the building");
                    smoke.pending_shot = "touch_09_chosen.png";
                    smoke.wait_frames = 5;
                    smoke.phase = 9045;
                    break;
                }
                case 9045: {
                    disarm_tools();
                    ui_state.graphics.fps_limit = 30;
                    smoke.wait_frames = 90;
                    smoke.phase = 9010;
                    break;
                }
                case 9010: {
                    smoke.log("frame rate with the 30 limit: " + std::to_string(fps_smooth));
                    smoke.check(fps_smooth > 26.0 && fps_smooth < 33.0, "The frame limit holds");
                    smoke.pending_shot = "touch_03_after_load.png";
                    smoke.wait_frames = 3;
                    smoke.phase = 9011;
                    break;
                }
                case 9011:
                    smoke.exit_code = smoke.failures.empty() ? 0 : 1;
                    running = false;
                    break;
                case 2005: { // Capture armed-building dense-forest tree-hiding shot, then center on Kontor for pier!
                    smoke.pending_shot = "live_02c_building_forest_hide.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 2006;
                    break;
                }
                case 2006: { // Re-arm Dirt Road (2520), center on Kontor, and place coastal pier (2529)
                    armed_build_type = anno::sim::TypeId{2520u};
                    he_hud.mark_dirty();
                    center_camera_on_tile(smoke.kontor_tile.x, smoke.kontor_tile.y);
                    smoke.wait_frames = 8;
                    smoke.phase = 2007;
                    break;
                }
                case 2007: { // Find a shoreline pier tile near Kontor whose picked pixel matches cand!
                    bool found_pier = false;
                    if (driver.world() != nullptr) {
                        for (int rad = 1; rad <= 10 && !found_pier; ++rad) {
                            for (int dy = -rad; dy <= rad && !found_pier; ++dy) {
                                for (int dx = -rad; dx <= rad && !found_pier; ++dx) {
                                    const anno::sim::TileXY cand{smoke.kontor_tile.x + dx,
                                                                 smoke.kontor_tile.y + dy};
                                    const auto bp = driver.evaluate_build_preview(
                                        anno::sim::TypeId{2520u}, cand, cand, 0, &road_deck);
                                    const auto pp_opt = tile_to_win(cand);
                                    bool pick_ok = false;
                                    if (pp_opt && frame_pf) {
                                        if (const auto pk = pick_world_point(*frame_pf, pp_opt->first,
                                                                             pp_opt->second)) {
                                            pick_ok = (pk->tile == cand);
                                        }
                                    }
                                    if (bp.verdict == anno::sim::Reject::None &&
                                        !bp.commit_records.empty() &&
                                        bp.commit_records[0].type.v == 2529u && pick_ok) {
                                        smoke.pier_tile = cand;
                                        found_pier = true;
                                    }
                                }
                            }
                        }
                    }
                    smoke.saved_bldg_count = count_own_tile_objects(2529u, 2529u);
                    if (found_pier) {
                        const auto pp = *tile_to_win(smoke.pier_tile);
                        push_click(SDL_BUTTON_LEFT, pp.first, pp.second);
                    }
                    smoke.check(found_pier, "Found coastal pier tile (2529) adjacent to Kontor");
                    smoke.wait_frames = 14;
                    smoke.phase = 201;
                    break;
                }
                case 201: { // Verify coastal pier placed at height 48, capture Zoom-0 close-up beside Kontor!
                    const std::size_t pier_now = count_own_tile_objects(2529u, 2529u);
                    bool all_piers_h48 = (pier_now > 0u);
                    std::uint8_t pier_h = 0u;
                    if (const auto* wptr = driver.world()) {
                        if (const auto cref = driver.first_own_city();
                            cref && cref->island.v < wptr->islands().size() &&
                            wptr->islands()[cref->island.v]) {
                            const auto& isl = *wptr->islands()[cref->island.v];
                            const std::size_t cnt = isl.tiles.width() * isl.tiles.height();
                            for (std::size_t ti = 0; ti < cnt; ++ti) {
                                if (isl.tiles.object(ti) == 2529u) {
                                    pier_h = isl.tiles.item_height(ti);
                                    if (pier_h != 48u) {
                                        all_piers_h48 = false;
                                    }
                                }
                            }
                        }
                    }
                    smoke.check(pier_now > smoke.saved_bldg_count && all_piers_h48,
                                "Coastal pier (2529) placed beside Kontor at flush height=" +
                                    std::to_string(pier_h) + " (total piers=" +
                                    std::to_string(pier_now) + ")");
                    center_camera_on_tile(smoke.kontor_tile.x, smoke.kontor_tile.y);
                    smoke.pending_shot = "live_02b_pier_kontor_z0.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 202;
                    break;
                }
                case 202: { // Click Farms tab -> Forest (104) for 2D rect drag in rot=1!
                    if (auto cr = find_cat_ref("farms")) {
                        const auto [px, py] = ref_to_win(cr->first, cr->second);
                        push_click(SDL_BUTTON_LEFT, px, py);
                    }
                    smoke.wait_frames = 4;
                    smoke.phase = 21;
                    break;
                }
                case 21: { // Click Forest (104) in Farms grid
                    if (auto cr = find_cell_ref(104u)) {
                        const auto [px, py] = ref_to_win(cr->first, cr->second);
                        push_click(SDL_BUTTON_LEFT, px, py);
                    }
                    smoke.wait_frames = 4;
                    smoke.phase = 22;
                    break;
                }
                case 22: { // Begin 2D rectangle drag for Forest (104) in cam_rot=1!
                    smoke.check(armed_build_type && armed_build_type->v == 104u,
                                "Live HUD click armed Forest (104)");
                    bool found_f = false;
                    for (int dy = -10; dy <= 10 && !found_f; ++dy) {
                        for (int dx = -10; dx <= 10 && !found_f; ++dx) {
                            const anno::sim::TileXY a{smoke.kontor_tile.x + dx,
                                                      smoke.kontor_tile.y + dy};
                            const anno::sim::TileXY b{a.x + 1, a.y + 1};
                            const auto fr = driver.evaluate_field_rect_preview(
                                anno::sim::TypeId{104u}, a, b, 0);
                            if (fr.valid_records.size() >= 3 && tile_to_win(a) && tile_to_win(b)) {
                                smoke.forest_start = a;
                                smoke.forest_end = b;
                                found_f = true;
                            }
                        }
                    }
                    smoke.saved_bldg_count = count_own_tile_objects(100u, 119u);
                    if (found_f) {
                        const auto p0 = *tile_to_win(smoke.forest_start);
                        push_move(p0.first, p0.second);
                        push_btn(SDL_BUTTON_LEFT, true, p0.first, p0.second);
                    }
                    smoke.wait_frames = 3;
                    smoke.phase = 23;
                    break;
                }
                case 23: { // Drag forest rect to forest_end & release
                    if (auto p1 = tile_to_win(smoke.forest_end)) {
                        push_move(p1->first, p1->second);
                        smoke.check(field_dragging, "Live 2D forest rect drag active in cam_rot=1");
                        push_btn(SDL_BUTTON_LEFT, false, p1->first, p1->second);
                    }
                    smoke.wait_frames = 18;
                    smoke.phase = 24;
                    break;
                }
                case 24: { // Verify forest planted, click Public tab -> Pioneer House (501)
                    const std::size_t now_n = count_own_tile_objects(100u, 119u);
                    smoke.check(now_n > smoke.saved_bldg_count,
                                "Live 2D forest drag committed in cam_rot=1 (" +
                                    std::to_string(smoke.saved_bldg_count) + " -> " +
                                    std::to_string(now_n) + " forest tiles)");
                    if (auto cr = find_cat_ref("public")) {
                        const auto [px, py] = ref_to_win(cr->first, cr->second);
                        push_click(SDL_BUTTON_LEFT, px, py);
                    }
                    smoke.wait_frames = 4;
                    smoke.phase = 25;
                    break;
                }
                case 25: { // Arm Pioneer House (501) & press 'R' twice to verify decoupled building rotation
                    if (auto cr = find_cell_ref(501u)) {
                        const auto [px, py] = ref_to_win(cr->first, cr->second);
                        push_click(SDL_BUTTON_LEFT, px, py);
                    }
                    smoke.saved_build_rot = build_rot;
                    push_key(SDLK_R);
                    push_key(SDLK_R);
                    smoke.wait_frames = 4;
                    smoke.phase = 26;
                    break;
                }
                case 26: { // Verify 'R' rotated building only (cam_rot still 1) & place Pioneer House via click
                    smoke.check(build_rot == ((smoke.saved_build_rot + 2u) & 3u) && cam_rot == 1u,
                                "Key 'R' rotated building only (cam_rot stayed 1)");
                    smoke.saved_bldg_count = count_own_buildings();
                    for (int dy = -11; dy <= 11; ++dy) {
                        bool ok = false;
                        for (int dx = -11; dx <= 11; ++dx) {
                            const anno::sim::TileXY cand{smoke.kontor_tile.x + dx,
                                                         smoke.kontor_tile.y + dy};
                            const auto bp = driver.evaluate_build_preview(
                                anno::sim::TypeId{501u}, cand, cand, build_rot);
                            if (bp.verdict == anno::sim::Reject::None && tile_to_win(cand)) {
                                smoke.house_tile = cand;
                                const auto px = *tile_to_win(cand);
                                push_click(SDL_BUTTON_LEFT, px.first, px.second);
                                ok = true;
                                break;
                            }
                        }
                        if (ok) {
                            break;
                        }
                    }
                    smoke.wait_frames = 18;
                    smoke.phase = 27;
                    break;
                }
                case 27: { // Verify Pioneer House built, switch to Farms -> Forester (801)
                    smoke.check(count_own_buildings() > smoke.saved_bldg_count,
                                "Live click placed Pioneer House in cam_rot=1");
                    if (auto cr = find_cat_ref("farms")) {
                        const auto [px, py] = ref_to_win(cr->first, cr->second);
                        push_click(SDL_BUTTON_LEFT, px, py);
                    }
                    smoke.wait_frames = 4;
                    smoke.phase = 28;
                    break;
                }
                case 28: { // Click Forester (801)
                    if (auto cr = find_cell_ref(801u)) {
                        const auto [px, py] = ref_to_win(cr->first, cr->second);
                        push_click(SDL_BUTTON_LEFT, px, py);
                    }
                    smoke.wait_frames = 4;
                    smoke.phase = 29;
                    break;
                }
                case 29: { // Place Forester (801) in cam_rot=1 via live click
                    smoke.saved_bldg_count = count_own_buildings();
                    for (int dy = -11; dy <= 11; ++dy) {
                        bool ok = false;
                        for (int dx = -11; dx <= 11; ++dx) {
                            const anno::sim::TileXY cand{smoke.kontor_tile.x + dx,
                                                         smoke.kontor_tile.y + dy};
                            const auto bp = driver.evaluate_build_preview(
                                anno::sim::TypeId{801u}, cand, cand, build_rot);
                            if (bp.verdict == anno::sim::Reject::None && tile_to_win(cand)) {
                                smoke.forester_tile = cand;
                                const auto px = *tile_to_win(cand);
                                push_click(SDL_BUTTON_LEFT, px.first, px.second);
                                ok = true;
                                break;
                            }
                        }
                        if (ok) {
                            break;
                        }
                    }
                    smoke.wait_frames = 22;
                    smoke.phase = 30;
                    break;
                }
                case 30: { // Verify Forester built & capture rot=1 town immediately showing new builds!
                    smoke.check(count_own_buildings() > smoke.saved_bldg_count,
                                "Live click placed Forester (801) in cam_rot=1");
                    push_click(SDL_BUTTON_RIGHT, 500, 360); // disarm tool
                    smoke.wait_frames = 6;
                    smoke.phase = 31;
                    break;
                }
                case 31: {
                    smoke.check(!armed_build_type.has_value(), "Right-click disarmed build tool");
                    smoke.pending_shot = "live_03_built_rot90.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 32;
                    break;
                }
                case 32: { // Close Construction menu ('B'), left-click Forester in cam_rot=1, pause it (Zzz)!
                    push_key(SDLK_B);
                    smoke.wait_frames = 4;
                    smoke.phase = 33;
                    break;
                }
                case 33: {
                    if (auto fpx = tile_to_win(smoke.forester_tile)) {
                        push_click(SDL_BUTTON_LEFT, fpx->first, fpx->second);
                    }
                    smoke.wait_frames = 6;
                    smoke.phase = 34;
                    break;
                }
                case 34: { // Verify Forester selected in cam_rot=1 & switch production OFF -> Zzz icon!
                    smoke.check(selected_building.has_value(),
                                "Live click selected Forester in cam_rot=1");
                    if (game_hud.selected_building) {
                        anno::sim::SetProductionLineCmd pc;
                        pc.tile = anno::sim::TileXY{game_hud.selected_building->tile_x,
                                                    game_hud.selected_building->tile_y};
                        pc.goods = 42u;
                        pc.on = false;
                        driver.submit_command(pc);
                    }
                    smoke.wait_frames = 14;
                    smoke.phase = 35;
                    break;
                }
                case 35: { // Verify floating Zzz status icon placed in rotated cam_rot=1 scene!
                    auto views = driver.status_icon_views();
                    bool has_zzz = false;
                    for (auto& v : views) {
                        if (v.icon == anno::app::StatusIcon::Off) {
                            has_zzz = true;
                        }
                        const auto vr = anno::app::world_to_view_rect(
                            v.x, v.y, static_cast<int>(v.w), static_cast<int>(v.h), world_w,
                            world_h, cam_rot);
                        v.x = vr.x;
                        v.y = vr.y;
                        v.w = static_cast<std::uint32_t>(vr.w);
                        v.h = static_cast<std::uint32_t>(vr.h);
                        v.rotation = anno::app::world_to_view_rot4(v.rotation, cam_rot);
                    }
                    const auto placed = scene ? anno::app::place_status_icons(views, *scene)
                                              : std::vector<anno::app::PlacedStatusIcon>{};
                    smoke.check(has_zzz && !placed.empty(),
                                "Floating Zzz status icon active & placed in cam_rot=1 (placed=" +
                                    std::to_string(placed.size()) + ")");
                    smoke.pending_shot = "live_04_status_icon_rot90.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 36;
                    break;
                }
                case 36: { // Rotate through rot=2, rot=3, back to rot=0 + test Pause 'P' & Water 'F3'
                    push_key(SDLK_E); // rot=2
                    smoke.wait_frames = 12;
                    smoke.phase = 37;
                    break;
                }
                case 37: {
                    smoke.check(cam_rot == 2u, "Key 'E' reached cam_rot=2");
                    push_key(SDLK_E); // rot=3
                    smoke.wait_frames = 12;
                    smoke.phase = 38;
                    break;
                }
                case 38: {
                    smoke.check(cam_rot == 3u, "Key 'E' reached cam_rot=3");
                    push_key(SDLK_Q); // rot=2
                    smoke.wait_frames = 6;
                    smoke.phase = 39;
                    break;
                }
                case 39: {
                    smoke.check(cam_rot == 2u, "Key 'Q' rotated CCW back to cam_rot=2");
                    push_key(SDLK_E); // rot=3
                    push_key(SDLK_E); // rot=0
                    smoke.wait_frames = 12;
                    smoke.phase = 40;
                    break;
                }
                case 40: {
                    smoke.check(cam_rot == 0u, "Full 360-deg camera rotation returned to cam_rot=0");
                    // Torture-test the exact vid_1538 bug: zoom out to Zoom 1 -> click HUD compass_e
                    // button -> zoom all the way back into Zoom 0 -> verify NO Arctic snow chunk mix!
                    center_camera_on_tile(smoke.kontor_tile.x, smoke.kontor_tile.y);
                    push_move(win_w / 2, win_h / 2);
                    push_wheel(-5.0f);
                    smoke.wait_frames = 35;
                    smoke.phase = 401;
                    break;
                }
                case 401: { // Click LIVE HUD compass_e button while zoomed out at Zoom 1!
                    smoke.check(zoom_group >= 1u,
                                "Zoomed out to Zoom 1+ before compass click (group=" +
                                    std::to_string(zoom_group) + ")");
                    smoke.check(click_hud_elem("compass_e"), "Clicked live HUD compass_e button");
                    smoke.wait_frames = 8;
                    smoke.phase = 402;
                    break;
                }
                case 402: { // Zoom ALL THE WAY BACK IN to Zoom 0 right after compass rotation!
                    smoke.check(cam_rot == 1u, "HUD compass_e rotated camera 0 -> 1 cleanly");
                    push_move(win_w / 2, win_h / 2);
                    push_wheel(+7.0f);
                    smoke.wait_frames = 85;
                    smoke.phase = 403;
                    break;
                }
                case 403: { // Verify full Zoom 0 reached cleanly after compass rotate -> capture screenshot!
                    if (std::abs(zoom_now - zoom_target) > 0.5 && smoke.total_frames < 2400) {
                        break;
                    }
                    smoke.check(zoom_group == 0u && zoom_now >= kZoomNativeTileW - 0.5,
                                "Zoomed cleanly back to Zoom 0 after compass click (group=" +
                                    std::to_string(zoom_group) + ", zoom=" +
                                    std::to_string(zoom_now) + ")");
                    smoke.pending_shot = "live_05_compass_rot1_zoom0.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 404;
                    break;
                }
                case 404: { // Click HUD compass_e 3 more times LIVE at Zoom 0 (1->2->3->0)!
                    (void)click_hud_elem("compass_e");
                    smoke.wait_frames = 6;
                    smoke.phase = 405;
                    break;
                }
                case 405: {
                    smoke.check(cam_rot == 2u, "HUD compass_e rotated 1 -> 2 at Zoom 0");
                    (void)click_hud_elem("compass_e");
                    smoke.wait_frames = 6;
                    smoke.phase = 406;
                    break;
                }
                case 406: {
                    smoke.check(cam_rot == 3u, "HUD compass_e rotated 2 -> 3 at Zoom 0");
                    (void)click_hud_elem("compass_e");
                    smoke.wait_frames = 6;
                    smoke.phase = 407;
                    break;
                }
                case 407: {
                    smoke.check(cam_rot == 0u && zoom_group == 0u,
                                "HUD compass_e completed full 360 at Zoom 0 with 0 stalls");
                    push_key(SDLK_HOME);
                    smoke.wait_frames = 10;
                    smoke.phase = 408;
                    break;
                }
                case 408: {
                    smoke.pending_shot = "live_06_compass_rot0_after4x_zoom0.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 4081;
                    break;
                }
                case 4081: { // Reproduce vid_2254: maximize/2560x1440, arm Dirt Road, rotate 8x while hovering Kontor/shore!
                    if (opt.headless) {
                        win_w = 2560;
                        win_h = 1440;
#ifdef ANNO_VIEWER_GPU
                        if (gpu) {
                            gpu->configure(2560u, 1440u);
                        }
#endif
                    } else {
                        SDL_MaximizeWindow(window);
                    }
                    smoke.wait_frames = 15;
                    smoke.phase = 4082;
                    break;
                }
                case 4082: {
                    smoke.log("Maximized window size = " + std::to_string(win_w) + "x" +
                              std::to_string(win_h));
                    armed_build_type = anno::sim::TypeId{2520u};
                    he_hud.construction_open = true;
                    he_hud.placement_open = true;
                    he_hud.mark_dirty();
                    center_camera_on_tile(smoke.kontor_tile.x, smoke.kontor_tile.y);
                    // Also crank speed to 400% briefly so AI/trees mutate scene while rotated!
                    driver.set_speed(400);
                    smoke.wait_frames = 10;
                    smoke.phase = 4083;
                    break;
                }
                case 4083:
                case 4084:
                case 4085:
                case 4086:
                case 4087:
                case 4088:
                case 4089:
                case 4090: {
                    const auto t_rot0 = Clock::now();
                    (void)click_hud_elem("compass_e");
                    // Sweep cursor across nearby tiles to trigger build_objects_patch on bushes/trees!
                    const int step = smoke.phase - 4083;
                    if (auto kp = tile_to_win({smoke.kontor_tile.x + (step % 3) - 1,
                                               smoke.kontor_tile.y + (step / 3) - 1})) {
                        push_move(kp->first, kp->second);
                    }
                    const double rot_ms =
                        std::chrono::duration<double, std::milli>(Clock::now() - t_rot0).count();
                    smoke.log("2560-rot step " + std::to_string(step + 1) +
                              " rot=" + std::to_string(cam_rot) +
                              " patch=" + std::to_string(cached_ghost_patch != nullptr ? 1 : 0) +
                              " click_ms=" + std::to_string(rot_ms) +
                              " fps=" + std::to_string(fps_smooth));
                    smoke.wait_frames = (step < 4) ? 20 : 2;
                    smoke.phase = (smoke.phase < 4090) ? (smoke.phase + 1) : 4091;
                    break;
                }
                case 4091: {
                    driver.set_speed(100);
                    smoke.check(cam_rot == 0u,
                                "Maximized 2560x1440 8x compass rotations with Dirt Road armed completed without crash");
                    // Test armed-build GPU Territory Dim Veil accuracy + scrolling smoothness at 2560x1440
                    armed_build_type = anno::sim::TypeId{801u};
                    he_hud.mark_dirty();
                    center_camera_on_tile(smoke.kontor_tile.x, smoke.kontor_tile.y);
                    zoom_target = kZoomNativeTileW * 0.65;
                    zoom_now = zoom_target;
                    zoom_group = 0u;
                    zoom_scale = 0.65;
                    smoke.scroll_step = 0;
                    smoke.wait_frames = 3;
                    smoke.phase = 40915;
                    break;
                }
                case 40915: { // Wait for 2560x1369 chunks to finish loading, then verify dim veil!
                    if (frames && frames->busy() && smoke.total_frames < 1800) {
                        break;
                    }
                    const std::size_t lit_cnt = static_cast<std::size_t>(std::count(
                        territory_map_cache.tiles.begin(), territory_map_cache.tiles.end(), 1u));
                    const auto kvt = anno::app::world_to_view_tile(
                        smoke.kontor_tile, world_w, world_h, cam_rot);
                    const bool kontor_lit =
                        range_overlay.dim_mode ==
                            anno::render::RangeOverlaySpec::DimMode::Territory &&
                        territory_map_cache.w > 0 && territory_map_cache.h > 0 &&
                        kvt.x >= 0 && kvt.y >= 0 &&
                        static_cast<std::uint32_t>(kvt.x) < territory_map_cache.w &&
                        static_cast<std::uint32_t>(kvt.y) < territory_map_cache.h &&
                        territory_map_cache.tiles[static_cast<std::size_t>(kvt.y) *
                                                      territory_map_cache.w +
                                                  static_cast<std::size_t>(kvt.x)] == 1u;
                    smoke.check(kontor_lit && lit_cnt > 100u &&
                                    lit_cnt < territory_map_cache.tiles.size(),
                                "Combined Kontor+Market construction-range dim veil active & Kontor lit while Forester is armed (lit=" +
                                    std::to_string(lit_cnt) + "/" +
                                    std::to_string(territory_map_cache.tiles.size()) + ")");
                    smoke.pending_shot = "live_06b_armed_dim_veil_z0.png";
                    push_move(win_w / 2, win_h / 2);
                    push_btn(SDL_BUTTON_RIGHT, true, win_w / 2, win_h / 2);
                    smoke.wait_frames = 2;
                    smoke.phase = 4092;
                    break;
                }
                case 4092: { // Right-drag scroll 12 steps while Forester is armed at 2560x1440
                    ++smoke.scroll_step;
                    push_move(win_w / 2 - smoke.scroll_step * 18,
                              win_h / 2 - smoke.scroll_step * 10);
                    if (smoke.scroll_step >= 12) {
                        push_btn(SDL_BUTTON_RIGHT, false, win_w / 2 - smoke.scroll_step * 18,
                                 win_h / 2 - smoke.scroll_step * 10);
                        smoke.log("2560-armed-scroll fps=" + std::to_string(fps_smooth));
                        smoke.check(fps_smooth >= 45.0,
                                    "2560x1440 right-drag scroll with Forester armed stayed smooth (fps=" +
                                        std::to_string(fps_smooth) + ")");
                        smoke.scroll_step = 0;
                        disarm_tools();
                        // Place a 4-6 Pioneer house drag block to verify smoking chimneys (505/513) live!
                        driver.apply_sandbox_resources(10000000, 5000u);
                        anno::sim::TileXY smoke_center = smoke.kontor_tile;
                        bool placed_block = false;
                        auto try_house_block = [&]() {
                            for (int dy = -32; dy <= 32 && !placed_block; ++dy) {
                                for (int dx = -32; dx <= 32 && !placed_block; ++dx) {
                                    const anno::sim::TileXY a{smoke.kontor_tile.x + dx,
                                                              smoke.kontor_tile.y + dy};
                                    for (int orient = 0; orient < 2 && !placed_block; ++orient) {
                                        const anno::sim::TileXY b =
                                            orient == 0 ? anno::sim::TileXY{a.x + 11, a.y + 7}
                                                        : anno::sim::TileXY{a.x + 7, a.y + 11};
                                        const auto hr = driver.evaluate_house_drag_preview(
                                            anno::sim::TypeId{501u}, a, b, 0u);
                                        if (hr.valid_records.size() >= 4u && hr.city) {
                                            anno::sim::BuildCmd bc;
                                            bc.city = *hr.city;
                                            bc.placements = hr.valid_records;
                                            driver.submit_command(bc);
                                            smoke_center = {hr.valid_records[0].x + 4,
                                                            hr.valid_records[0].y + 3};
                                            placed_block = true;
                                        }
                                    }
                                }
                            }
                        };
                        try_house_block();
                        // If the starter coast's Kontor-only disc lacked a 4-house plateau, place
                        // one Market Building inland to expand owned flat land and retry.
                        if (!placed_block) {
                            bool placed_mkt = false;
                            for (int rad = 6; rad <= 16 && !placed_mkt; ++rad) {
                                for (int dy = -rad; dy <= rad && !placed_mkt; ++dy) {
                                    for (int dx = -rad; dx <= rad && !placed_mkt; ++dx) {
                                        const anno::sim::TileXY mc{smoke.kontor_tile.x + dx,
                                                                   smoke.kontor_tile.y + dy};
                                        const auto mp = driver.evaluate_build_preview(
                                            anno::sim::TypeId{1301u}, mc, mc, 0u);
                                        if (mp.verdict == anno::sim::Reject::None &&
                                            !mp.commit_records.empty() && mp.city) {
                                            anno::sim::BuildCmd mbc;
                                            mbc.city = *mp.city;
                                            mbc.placements = mp.commit_records;
                                            driver.submit_command(mbc);
                                            placed_mkt = true;
                                        }
                                    }
                                }
                            }
                            if (placed_mkt) {
                                try_house_block();
                            }
                        }
                        smoke.check(placed_block,
                                    "Placed 4+ Pioneer house block for live smoke verification");
                        center_camera_on_tile(smoke_center.x, smoke_center.y);
                        zoom_target = kZoomNativeTileW;
                        zoom_now = kZoomNativeTileW;
                        zoom_group = 0u;
                        zoom_scale = 1.0;
                        smoke.wait_frames = 25;
                        smoke.phase = 4094;
                    } else {
                        smoke.wait_frames = 1;
                    }
                    break;
                }
                case 4094: { // Capture 1:1 native Zoom-0 Pioneer block showing smoking chimneys!
                    std::size_t house_smoke_sprites = 0;
                    if (const auto sc_chk = resolve_render_scene(driver.scene())) {
                        const auto fv_chk = compute_frame_view(
                            cam_cx, cam_cy, static_cast<std::uint32_t>(win_w),
                            static_cast<std::uint32_t>(win_h), zoom_scale);
                        for (const auto& d : sc_chk->animated_sprites(fv_chk.view, 0, now_ms)) {
                            const auto id = std::get<0>(d.key);
                            if (id == 505u || id == 513u) {
                                ++house_smoke_sprites;
                            }
                        }
                    }
                    if (house_smoke_sprites == 0u && smoke.wait_frames == 0 &&
                        smoke.total_frames < 2600 && smoke.scroll_step < 120) {
                        ++smoke.scroll_step;
                        break;
                    }
                    smoke.scroll_step = 0;
                    smoke.check(house_smoke_sprites > 0u,
                                "Live Pioneer house block emits animated chimney smoke (sprites=" +
                                    std::to_string(house_smoke_sprites) + ")");
                    smoke.pending_shot = "live_07_pioneer_smoke_z0.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 4095;
                    break;
                }
                case 4095: { // Pan to a Native Village island (3000..3999) and capture 1:1 Zoom 0!
                    if (const auto* w_ptr = driver.world()) {
                        bool found_native = false;
                        for (const auto& isl_opt : w_ptr->islands()) {
                            if (!isl_opt || found_native) {
                                continue;
                            }
                            const auto& isl = *isl_opt;
                            const auto ir = isl.rect();
                            for (std::uint32_t ly = 0; ly < ir.h && !found_native; ++ly) {
                                for (std::uint32_t lx = 0; lx < ir.w && !found_native; ++lx) {
                                    const std::size_t idx =
                                        static_cast<std::size_t>(ly) * ir.w + lx;
                                    const std::uint32_t oid = isl.tiles.object(idx);
                                    if (oid >= 3000u && oid < 4000u && isl.tiles.foot_dx(idx) == 0u &&
                                        isl.tiles.foot_dy(idx) == 0u) {
                                        center_camera_on_tile(ir.x0 + static_cast<int>(lx),
                                                              ir.y0 + static_cast<int>(ly));
                                        found_native = true;
                                    }
                                }
                            }
                        }
                        smoke.check(found_native, "Found native village island in Endless world");
                    }
                    if (frames) {
                        if (const auto sc_nat = resolve_render_scene(driver.scene())) {
                            const auto fv_nat = compute_frame_view(
                                cam_cx, cam_cy, static_cast<std::uint32_t>(win_w),
                                static_cast<std::uint32_t>(win_h), zoom_scale);
                            frames->fill_visible_sync(sc_nat, fv_nat.view, zoom_group);
                        }
                    }
                    smoke.wait_frames = 45;
                    smoke.phase = 4096;
                    break;
                }
                case 4096: {
                    smoke.pending_shot = "live_08_native_village_z0.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 40961;
                    break;
                }
                case 40961: { // Place real Fortress (2220), Cannon Tower (2229), Palace (1380), and stage live battle
                    if (auto* wptr = driver.world_mut()) {
                        const auto lp = driver.local_player();
                        anno::sim::sandbox_grant_resources(*wptr, lp, 10000000, 5000u, true);
                        auto place_near = [&](std::uint32_t tid, anno::sim::TileXY center,
                                              int max_r) -> std::optional<anno::sim::TileXY> {
                            for (int r = 3; r <= max_r; ++r) {
                                for (int dy = -r; dy <= r; ++dy) {
                                    for (int dx = -r; dx <= r; ++dx) {
                                        if (std::abs(dx) != r && std::abs(dy) != r) {
                                            continue;
                                        }
                                        const anno::sim::TileXY pt{center.x + dx, center.y + dy};
                                        for (std::uint8_t rot = 0u; rot < 4u; ++rot) {
                                            const auto bp = driver.evaluate_build_preview(
                                                anno::sim::TypeId{tid}, pt, pt, rot);
                                            if (bp.city && bp.valid_count > 0 &&
                                                bp.verdict == anno::sim::Reject::None &&
                                                !bp.records.empty()) {
                                                anno::sim::BuildCmd bc;
                                                bc.city = *bp.city;
                                                bc.placements.push_back(bp.records[0]);
                                                if (wptr->apply(anno::sim::Command{lp, bc}).ok()) {
                                                    return pt;
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                            return std::nullopt;
                        };
                        const auto mkt_pt = place_near(1301u, smoke.kontor_tile, 22);
                        const anno::sim::TileXY hub = mkt_pt.value_or(smoke.kontor_tile);
                        if (const auto fp = place_near(2220u, hub, 34)) {
                            smoke.fortress_tile = *fp;
                            smoke.fortress_id = driver.building_at_tile(*fp);
                        }
                        if (const auto pp = place_near(1380u, hub, 34)) {
                            smoke.palace_tile = *pp;
                            smoke.palace_id = driver.building_at_tile(*pp);
                        }
                        const auto tower_pt = place_near(2229u, hub, 34);
                        // Pick & clear an open flat 12x10 grass battleground right beside the Cannon Tower
                        // so every land unit archetype, siege engine, arrow/cannonball VFX, and death
                        // animation renders cleanly with zero forest/building occlusion.
                        smoke.battle_tile = tower_pt.value_or(
                            smoke.fortress_id ? smoke.fortress_tile : hub);
                        if (auto cref_opt = driver.first_own_city();
                            cref_opt && cref_opt->island.v < wptr->islands().size() &&
                            wptr->islands()[cref_opt->island.v].has_value()) {
                            auto& isl_mut = const_cast<anno::sim::Island&>(
                                *wptr->islands()[cref_opt->island.v]);
                            anno::sim::TileXY best_bc = smoke.battle_tile;
                            int best_score = -1;
                            const auto ir = isl_mut.rect();
                            for (int cy = smoke.battle_tile.y - 12; cy <= smoke.battle_tile.y + 12;
                                 ++cy) {
                                for (int cx = smoke.battle_tile.x - 12;
                                     cx <= smoke.battle_tile.x + 12; ++cx) {
                                    if (cx < ir.x0 + 6 || cy < ir.y0 + 6 ||
                                        cx + 6 >= ir.x0 + static_cast<int>(ir.w) ||
                                        cy + 6 >= ir.y0 + static_cast<int>(ir.h)) {
                                        continue;
                                    }
                                    int clear_n = 0;
                                    bool ok_arena = true;
                                    for (int dy = -3; dy <= 3 && ok_arena; ++dy) {
                                        for (int dx = -4; dx <= 4 && ok_arena; ++dx) {
                                            const auto ti = isl_mut.tile_index(cx + dx, cy + dy);
                                            if (ti == anno::sim::kNoSlot ||
                                                !isl_mut.terrain ||
                                                ti >= isl_mut.terrain->height.size() ||
                                                isl_mut.terrain->height[ti] < 48u ||
                                                isl_mut.tiles.walk_code(ti) > 4u) {
                                                ok_arena = false;
                                                break;
                                            }
                                            const std::uint32_t oid = isl_mut.tiles.object(ti);
                                            if (oid == 0u) {
                                                ++clear_n;
                                            } else if (oid >= 500u &&
                                                       !(oid >= 700u && oid <= 760u)) {
                                                ok_arena = false; // avoid buildings
                                            }
                                        }
                                    }
                                    if (ok_arena && clear_n > best_score) {
                                        best_score = clear_n;
                                        best_bc = {cx, cy};
                                    }
                                }
                            }
                            smoke.battle_tile = best_bc;
                            for (int dy = -4; dy <= 5; ++dy) {
                                for (int dx = -6; dx <= 5; ++dx) {
                                    const auto ti = isl_mut.tile_index(best_bc.x + dx, best_bc.y + dy);
                                    if (ti != anno::sim::kNoSlot) {
                                        const std::uint32_t oid = isl_mut.tiles.object(ti);
                                        if (oid != 0u && (oid < 500u || (oid >= 700u && oid <= 760u))) {
                                            isl_mut.tiles.set_object(ti, 0u);
                                            isl_mut.tiles.set_walk_code(ti, 2u);
                                        }
                                    }
                                }
                            }
                            (void)place_near(2229u, best_bc, 8);
                        }
                        (void)driver.rebuild_scene();
                        center_camera_on_tile(smoke.fortress_tile.x, smoke.fortress_tile.y);
                        zoom_target = kZoomNativeTileW;
                        zoom_now = kZoomNativeTileW;
                        zoom_group = 0u;
                        zoom_scale = 1.0;
                        selected_ship.reset();
                        selected_units.clear();
                        selected_building = smoke.fortress_id;
                        he_hud.sel_state.fortress_page = 0;
                        he_hud.mark_dirty();
                        smoke.check(smoke.fortress_id.has_value(),
                                    "Placed live Fortress (2220) for GPU/SDL 3-page UI audit");
                        smoke.check(smoke.palace_id.has_value(),
                                    "Placed live Aristocrat Palace (1380) for separation audit");
                    }
                    smoke.wait_frames = 10;
                    smoke.phase = 40962;
                    break;
                }
                case 40962: { // Verify Fortress Page 1 & capture GPU/SDL screenshot
                    smoke.check(game_hud.selected_building.has_value() &&
                                    game_hud.selected_building->is_castle,
                                "Fortress (2220) opens Fortress recruitment panel (Page 1/3)");
                    smoke.pending_shot = "live_10_fortress_page1.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 40963;
                    break;
                }
                case 40963: { // Click Next Page button -> Page 2/3
                    const auto [nx, ny] = ref_to_win(980.0, 542.0);
                    push_click(SDL_BUTTON_LEFT, nx, ny);
                    smoke.wait_frames = 6;
                    smoke.phase = 40964;
                    break;
                }
                case 40964: { // Verify Fortress Page 2 & capture
                    smoke.check(he_hud.sel_state.fortress_page == 1,
                                "Live HUD click switched Fortress panel to Page 2/3");
                    smoke.pending_shot = "live_11_fortress_page2.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 40965;
                    break;
                }
                case 40965: { // Click Next Page button -> Page 3/3
                    const auto [nx, ny] = ref_to_win(980.0, 542.0);
                    push_click(SDL_BUTTON_LEFT, nx, ny);
                    smoke.wait_frames = 6;
                    smoke.phase = 40966;
                    break;
                }
                case 40966: { // Verify Fortress Page 3, recruit Field Cannon (710), capture Page 3
                    smoke.check(he_hud.sel_state.fortress_page == 2,
                                "Live HUD click switched Fortress panel to Page 3/3");
                    smoke.pending_shot = "live_12_fortress_page3.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 40967;
                    break;
                }
                case 40967: { // Select Aristocrat Palace (1380) & verify NO Fortress recruitment UI
                    selected_building = smoke.palace_id;
                    center_camera_on_tile(smoke.palace_tile.x, smoke.palace_tile.y);
                    he_hud.mark_dirty();
                    smoke.wait_frames = 6;
                    smoke.phase = 40968;
                    break;
                }
                case 40968: {
                    smoke.check(game_hud.selected_building.has_value() &&
                                    !game_hud.selected_building->is_castle,
                                "Aristocrat Palace (1380) does NOT open Fortress recruitment panel");
                    smoke.pending_shot = "live_13_palace_no_recruit.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 40969;
                    break;
                }
                case 40969: { // Stage live multi-unit land battle (all HE classes + Cannon Tower + War)
                    if (auto* wptr = driver.world_mut(); wptr != nullptr && driver.first_own_city()) {
                        const auto lp = driver.local_player();
                        const auto cref = *driver.first_own_city();
                        // Pick any hostile player that already owns a city (prefer AI, fall back to Native tribe)
                        anno::sim::PlayerId enemy_pid{2u};
                        std::optional<anno::sim::CityRef> ecity;
                        for (int pass = 0; pass < 2 && !ecity; ++pass) {
                            for (const auto& oi : wptr->islands()) {
                                if (!oi) continue;
                                for (const auto& oc : oi->cities) {
                                    if (!oc || oc->owner == lp) continue;
                                    const auto* epl = wptr->players().find(oc->owner);
                                    if (epl == nullptr || epl->state != anno::sim::PlayerState::Alive) {
                                        continue;
                                    }
                                    if (pass == 0 && epl->kind != 12u) continue;
                                    enemy_pid = oc->owner;
                                    ecity = anno::sim::CityRef{oi->index, oc->number};
                                    break;
                                }
                                if (ecity) break;
                            }
                        }
                        (void)wptr->apply(anno::sim::Command{
                            lp, anno::sim::make_diplomacy_cmd(
                                    {enemy_pid, anno::sim::DiplomacyKind::DeclareWar, 0u})});
                        // Recruit a full mixed company of P1 HE land units at Fortress!
                        for (const std::uint32_t k :
                             {700u, 701u, 702u, 703u, 704u, 705u, 706u, 708u, 709u, 710u, 711u,
                              712u, 716u, 717u}) {
                            (void)wptr->apply(anno::sim::Command{
                                lp, anno::sim::make_recruit_soldier_cmd(
                                        {cref, k, smoke.fortress_id.value_or(anno::sim::BuildingId{})})});
                        }
                        // Arrange friendly & hostile forces cleanly spaced across the open meadow!
                        const anno::sim::TileXY bc = smoke.battle_tile;
                        const std::array<anno::sim::TileXY, 14> p1_slots = {{
                            {bc.x - 1, bc.y - 2}, // Pikeman (melee front)
                            {bc.x - 3, bc.y - 3}, // Archer (ranged back)
                            {bc.x - 1, bc.y + 0}, // Lancer (melee front)
                            {bc.x - 1, bc.y + 2}, // Musketeer (inspect_soldier, clear spot)
                            {bc.x - 1, bc.y - 1}, // Swordsman (melee front)
                            {bc.x - 1, bc.y + 1}, // Cavalry (melee front)
                            {bc.x - 5, bc.y - 3}, // Catapult (3t apart from Cannon)
                            {bc.x - 3, bc.y - 1}, // Marksman (ranged)
                            {bc.x - 3, bc.y + 1}, // Crossbow (ranged)
                            {bc.x - 5, bc.y + 0}, // Field Cannon (clear rear slot)
                            {bc.x - 5, bc.y + 3}, // Mortar (3t apart from Cannon)
                            {bc.x - 2, bc.y + 4}, // Siege Tower (clear south flank)
                            {bc.x - 3, bc.y + 3}, // Medic
                            {bc.x - 4, bc.y + 4}, // Scout + Mule
                        }};
                        int p1_idx = 0;
                        for (auto& sl :
                             const_cast<std::vector<std::optional<anno::sim::Figure>>&>(
                                 wptr->figures().list.slots)) {
                            if (!sl || sl->expiry_stamp || sl->nav || sl->parent.valid() ||
                                sl->owner != lp || (sl->job != 0x3Bu && sl->job != 0x3Cu)) {
                                continue;
                            }
                            if (sl->kind == 703u || !smoke.inspect_soldier.has_value()) {
                                smoke.inspect_soldier = sl->id;
                            }
                            const auto pt =
                                p1_slots[static_cast<std::size_t>(p1_idx) % p1_slots.size()];
                            sl->pos = {pt.x * 256 + 128, pt.y * 256 + 128};
                            sl->dir16 = 8u; // face east toward enemy line
                            sl->transport.wait = 0xFFFF0000u;
                            if (sl->kind == 703u) {
                                sl->hp = 920u; // pre-wound so HP bar is clearly visible
                            }
                            ++p1_idx;
                        }
                        const std::array<anno::sim::TileXY, 8> p2_slots = {{
                            {bc.x + 1, bc.y - 2}, {bc.x + 1, bc.y + 2},
                            {bc.x + 2, bc.y - 1}, {bc.x + 2, bc.y + 1},
                            {bc.x + 3, bc.y - 2}, {bc.x + 3, bc.y + 2},
                            {bc.x + 3, bc.y + 0}, {bc.x + 2, bc.y - 3},
                        }};
                        if (ecity) {
                            anno::sim::sandbox_grant_resources(*wptr, enemy_pid, 1000000, 500u, true);
                            for (const std::uint32_t ek :
                                 {700u, 704u, 701u, 705u, 704u, 709u, 701u, 704u}) {
                                (void)wptr->apply(anno::sim::Command{
                                    enemy_pid, anno::sim::make_recruit_soldier_cmd({*ecity, ek})});
                            }
                            int ei = 0;
                            for (auto& sl :
                                 const_cast<std::vector<std::optional<anno::sim::Figure>>&>(
                                     wptr->figures().list.slots)) {
                                if (!sl || sl->expiry_stamp || sl->nav || sl->parent.valid() ||
                                    sl->owner != enemy_pid ||
                                    (sl->job != 0x3Bu && sl->job != 0x3Cu)) {
                                    continue;
                                }
                                const auto pt =
                                    p2_slots[static_cast<std::size_t>(ei) % p2_slots.size()];
                                sl->pos = {pt.x * 256 + 128, pt.y * 256 + 128};
                                sl->dir16 = 0u; // face west toward friendly line
                                sl->transport.wait = 0xFFFF0000u;
                                // Pre-wound first 2 frontline enemies so FigureAction::Die triggers cleanly!
                                if (ei < 2) {
                                    sl->hp = 60u;
                                }
                                ++ei;
                            }
                        }
                        selected_building.reset();
                        selected_units.clear();
                        center_camera_on_tile(bc.x, bc.y);
                        // Step combat in small bursts while feeding combat_vfx with the sim clock!
                        std::uint64_t last_vfx_tick = 0u;
                        for (int burst = 0; burst < 36; ++burst) {
                            (void)wptr->advance(100u);
                            std::vector<anno::sim::CombatVfxEvent> b_vfx;
                            for (const auto& sev : wptr->drain_events()) {
                                if (sev.kind == anno::sim::SimEventKind::CombatVfx &&
                                    sev.combat_vfx.has_value()) {
                                    b_vfx.push_back(*sev.combat_vfx);
                                }
                            }
                            smoke.combat_vfx_seen += b_vfx.size();
                            if (!b_vfx.empty()) {
                                last_vfx_tick = wptr->clock().tick();
                                figures.push_combat_vfx(b_vfx, last_vfx_tick * 2u);
                            }
                            for (const auto& sn : driver.figure_snapshots()) {
                                if (sn.job == 0x3Bu || sn.job == 0x3Cu) {
                                    if (sn.action == anno::app::FigureAction::Shoot) {
                                        smoke.saw_shoot_anim = true;
                                    } else if (sn.action == anno::app::FigureAction::Die) {
                                        smoke.saw_die_anim = true;
                                    }
                                }
                            }
                            if (smoke.saw_shoot_anim && smoke.saw_die_anim &&
                                smoke.combat_vfx_seen > 0u &&
                                wptr->clock().tick() <= last_vfx_tick + 200u) {
                                break;
                            }
                        }
                        // Step 650 more ticks (1300 ms) so fallen soldiers complete their 0x11 collapse
                        // onto the grass while surviving units keep firing fresh CombatVfx!
                        for (int settle = 0; settle < 6; ++settle) {
                            (void)wptr->advance(100u);
                            std::vector<anno::sim::CombatVfxEvent> s_vfx;
                            for (const auto& sev : wptr->drain_events()) {
                                if (sev.kind == anno::sim::SimEventKind::CombatVfx &&
                                    sev.combat_vfx.has_value()) {
                                    s_vfx.push_back(*sev.combat_vfx);
                                }
                            }
                            if (!s_vfx.empty()) {
                                smoke.combat_vfx_seen += s_vfx.size();
                                figures.push_combat_vfx(s_vfx, wptr->clock().tick() * 2u);
                            }
                        }
                        (void)wptr->advance(110u);
                        std::vector<anno::sim::CombatVfxEvent> tail_vfx;
                        for (const auto& sev : wptr->drain_events()) {
                            if (sev.kind == anno::sim::SimEventKind::CombatVfx &&
                                sev.combat_vfx.has_value()) {
                                tail_vfx.push_back(*sev.combat_vfx);
                            }
                        }
                        if (!tail_vfx.empty()) {
                            smoke.combat_vfx_seen += tail_vfx.size();
                            figures.push_combat_vfx(tail_vfx, wptr->clock().tick() * 2u);
                        }
                        he_hud.mark_dirty();
                    }
                    smoke.wait_frames = 10;
                    smoke.phase = 40970;
                    break;
                }
                case 40970: { // Capture Zoom-0 live land combat frame (Shoot + Die + VFX + HP bars!)
                    int active_corpses = 0;
                    std::uint32_t max_die_ms = 0u;
                    for (const auto& sn : driver.figure_snapshots()) {
                        if (sn.action == anno::app::FigureAction::Die) {
                            ++active_corpses;
                            max_die_ms = std::max(max_die_ms, sn.die_elapsed_ms);
                        }
                    }
                    std::fprintf(stderr, "[live-smoke] active Die corpses=%d max_die_ms=%u\n",
                                 active_corpses, max_die_ms);
                    smoke.check(smoke.saw_shoot_anim,
                                "Live land battle triggered FigureAction::Shoot (0x0C) animation");
                    smoke.check(smoke.saw_die_anim,
                                "Live land battle triggered FigureAction::Die (0x11) death animation");
                    smoke.check(smoke.combat_vfx_seen > 0u,
                                "Live land battle emitted CombatVfx projectiles (count=" +
                                    std::to_string(smoke.combat_vfx_seen) + ")");
                    smoke.pending_shot = "live_14_land_combat_zoom0.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 40971;
                    break;
                }
                case 40971: { // Select a live combat soldier, center on it & capture right-side HE unit HUD panel
                    if (smoke.inspect_soldier) {
                        selected_units = {*smoke.inspect_soldier};
                        if (const auto* wptr = driver.world()) {
                            if (const auto it = wptr->figures().by_id.find(*smoke.inspect_soldier);
                                it != wptr->figures().by_id.end() &&
                                wptr->figures().list.slots[it->second].has_value()) {
                                const auto& sf = *wptr->figures().list.slots[it->second];
                                center_camera_on_tile(sf.pos.x / 256, sf.pos.y / 256);
                            }
                        }
                        he_hud.mark_dirty();
                    }
                    smoke.wait_frames = 2;
                    smoke.phase = 40972;
                    break;
                }
                case 40972: {
                    smoke.check(game_hud.selected_unit.has_value() &&
                                    game_hud.selected_unit->max_hp >= 350u,
                                "Selected combat soldier HUD shows real HE max_hp & unit icon");
                    smoke.pending_shot = "live_15_soldier_selected_hud.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 40973;
                    break;
                }
                case 40973: { // Stage live BuildingFire disaster, spread, firebreak demolish & Fire Brigade!
                    selected_units.clear();
                    selected_building.reset();
                    if (auto* wptr = driver.world_mut(); wptr != nullptr && driver.first_own_city()) {
                        const auto lp = driver.local_player();
                        const auto cref = *driver.first_own_city();
                        anno::sim::sandbox_grant_resources(*wptr, lp, 10000000, 5000u, true);
                        // Reuse the existing 4+ adjacent house block placed in phase 4093!
                        std::vector<const anno::sim::Building*> own_houses;
                        if (cref.island.v < wptr->islands().size() &&
                            wptr->islands()[cref.island.v].has_value()) {
                            if (const auto* city = wptr->islands()[cref.island.v]->city(cref.city)) {
                                for (const auto& lst : city->index.lists) {
                                    for (const auto& sl : lst.slots) {
                                        if (sl.has_value() &&
                                            std::holds_alternative<anno::sim::House>(sl->payload)) {
                                            own_houses.push_back(&*sl);
                                        }
                                    }
                                }
                            }
                        }
                        for (std::size_t i = 0; i < own_houses.size() && !smoke.fire_h1; ++i) {
                            for (std::size_t j = i + 1; j < own_houses.size(); ++j) {
                                if (std::abs(own_houses[i]->x - own_houses[j]->x) <= 4 &&
                                    std::abs(own_houses[i]->y - own_houses[j]->y) <= 4) {
                                    smoke.fire_h1 = own_houses[i]->id;
                                    smoke.fire_h2 = own_houses[j]->id;
                                    smoke.fire_center = {own_houses[i]->x + 1,
                                                         own_houses[i]->y + 1};
                                    break;
                                }
                            }
                        }
                        if (smoke.fire_h1) {
                            const bool ign =
                                anno::sim::sandbox_ignite_building(*wptr, *smoke.fire_h1, 160u);
                            smoke.check(ign, "Ignited house via sandbox_ignite_building");
                            for (int st = 0; st < 7; ++st) {
                                (void)wptr->advance(500u);
                                for (const auto& sev : wptr->drain_events()) {
                                    if (sev.kind == anno::sim::SimEventKind::Notice &&
                                        sev.code == 0xF1AEu) {
                                        smoke.saw_fire_notice = true;
                                    }
                                    if (sev.kind == anno::sim::SimEventKind::CombatVfx &&
                                        sev.combat_vfx.has_value()) {
                                        const std::array<anno::sim::CombatVfxEvent, 1> evs{
                                            *sev.combat_vfx};
                                        figures.push_combat_vfx(evs, wptr->clock().tick() * 2u);
                                    }
                                }
                            }
                            (void)driver.rebuild_scene();
                            center_camera_on_tile(smoke.fire_center.x, smoke.fire_center.y);
                            zoom_target = kZoomNativeTileW;
                            zoom_now = kZoomNativeTileW;
                            zoom_group = 0u;
                            zoom_scale = 1.0;
                            he_hud.mark_dirty();
                        }
                    }
                    smoke.wait_frames = 10;
                    smoke.phase = 40974;
                    break;
                }
                case 40974: { // Capture Zoom-0 live burning house (flames + dark soot smoke!)
                    const auto* wptr = driver.world();
                    const bool active_f =
                        wptr != nullptr && smoke.fire_h1 &&
                        wptr->extension_rules().fires.find(*smoke.fire_h1) != nullptr;
                    smoke.check(active_f,
                                "Active house fire persists in FireState for live rendering");
                    smoke.check(figures.has_building_fire(), "Burning buildings show the new fire");
                    smoke.pending_shot = "live_16_building_fire_z0.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 40975;
                    break;
                }
                case 40975: { // Advance past 10s burn-up + realistic 6s orthogonal spread cadence!
                    if (auto* wptr = driver.world_mut()) {
                        for (int st = 0; st < 80; ++st) {
                            (void)wptr->advance(500u);
                            for (const auto& sev : wptr->drain_events()) {
                                if (sev.kind == anno::sim::SimEventKind::Notice &&
                                    sev.code == 0xF1AEu) {
                                    smoke.saw_fire_notice = true;
                                }
                            }
                            if (wptr->extension_rules().fires.fires.size() >= 2u &&
                                smoke.saw_fire_notice) {
                                break;
                            }
                        }
                        (void)driver.rebuild_scene();
                        smoke.check(wptr->extension_rules().fires.fires.size() >= 2u,
                                    "Building fire spread to adjacent house (active=" +
                                        std::to_string(wptr->extension_rules().fires.fires.size()) +
                                        ")");
                        smoke.check(smoke.saw_fire_notice,
                                    "Fire spread emitted 0xF1AE fire alarm notice");
                        he_hud.mark_dirty();
                    }
                    smoke.pending_shot = "live_17_fire_spread_z0.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 40976;
                    break;
                }
                case 40976: { // Live firebreak demolish on house #1 + road-connected Fire Brigade (1350) -> extinguish!
                    if (auto* wptr = driver.world_mut();
                        wptr != nullptr && driver.first_own_city() && smoke.fire_h1) {
                        const auto lp = driver.local_player();
                        const auto cref = *driver.first_own_city();
                        if (const auto* b1 = wptr->find_building(*smoke.fire_h1)) {
                            const bool dem_ok =
                                wptr->apply(anno::sim::Command{
                                                lp, anno::sim::DemolishCmd{cref, {{b1->x, b1->y}}}})
                                    .ok();
                            smoke.check(
                                dem_ok &&
                                    wptr->extension_rules().fires.find(*smoke.fire_h1) == nullptr,
                                "Live firebreak DemolishCmd immediately extinguished house #1");
                        }
                        // Place Fire Brigade (1350) + touching Dirt Road (2520) so its road-
                        // dispatched firefighter (FIG 145) sprints out and douses the fire!
                        bool placed_fb = false;
                        int fb_x = 0, fb_y = 0;
                        for (int rad = 2; rad <= 14 && !placed_fb; ++rad) {
                            for (int dy = -rad; dy <= rad && !placed_fb; ++dy) {
                                for (int dx = -rad; dx <= rad && !placed_fb; ++dx) {
                                    if (std::abs(dx) != rad && std::abs(dy) != rad) continue;
                                    const anno::sim::PlacementWire pw{
                                        anno::sim::TypeId{1350u}, smoke.fire_center.x + dx,
                                        smoke.fire_center.y + dy, 0u};
                                    if (wptr->check_build_record(cref, pw) ==
                                        anno::sim::Reject::None) {
                                        anno::sim::BuildCmd bc;
                                        bc.city = cref;
                                        bc.placements.push_back(pw);
                                        placed_fb = wptr->apply(anno::sim::Command{lp, bc}).ok();
                                        if (placed_fb) {
                                            fb_x = pw.x;
                                            fb_y = pw.y;
                                        }
                                    }
                                }
                            }
                        }
                        if (placed_fb) {
                            const auto* fb_bt = wptr->types().find(anno::sim::TypeId{1350u});
                            const auto [fw, fh] = fb_bt != nullptr
                                                      ? anno::sim::footprint(*fb_bt, 0u)
                                                      : std::pair<std::uint32_t, std::uint32_t>{3u, 3u};
                            for (int ey = fb_y - 1; ey <= fb_y + static_cast<int>(fh); ++ey) {
                                for (int ex = fb_x - 1; ex <= fb_x + static_cast<int>(fw); ++ex) {
                                    const bool on_edge =
                                        (ex == fb_x - 1 || ex == fb_x + static_cast<int>(fw) ||
                                         ey == fb_y - 1 || ey == fb_y + static_cast<int>(fh));
                                    const bool corner =
                                        (ex == fb_x - 1 || ex == fb_x + static_cast<int>(fw)) &&
                                        (ey == fb_y - 1 || ey == fb_y + static_cast<int>(fh));
                                    if (!on_edge || corner) continue;
                                    const anno::sim::PlacementWire rw{
                                        anno::sim::TypeId{2520u}, ex, ey, 0u};
                                    if (wptr->check_build_record(cref, rw) ==
                                        anno::sim::Reject::None) {
                                        anno::sim::BuildCmd rbc;
                                        rbc.city = cref;
                                        rbc.placements.push_back(rw);
                                        (void)wptr->apply(anno::sim::Command{lp, rbc});
                                        break;
                                    }
                                }
                            }
                        }
                        for (int st = 0; st < 45 && !wptr->extension_rules().fires.fires.empty();
                             ++st) {
                            (void)wptr->advance(1000u);
                            (void)wptr->drain_events();
                        }
                        (void)driver.rebuild_scene();
                        smoke.check(placed_fb && wptr->extension_rules().fires.fires.empty(),
                                    "Fire Brigade (1350) extinguished remaining active fires");
                        he_hud.mark_dirty();
                    }
                    smoke.pending_shot = "live_18_firebreak_and_brigade_z0.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 4097;
                    break;
                }
                case 4097: { // Open Statistics Menu via F2 hotkey and capture live UI!
                    push_key(SDLK_F2);
                    smoke.wait_frames = 4;
                    smoke.phase = 4098;
                    break;
                }
                case 4098: {
                    smoke.check(ui_state.overlay == anno::ui::InGameOverlay::StatisticsPanel,
                                "Key 'F2' opened live in-game Statistics menu");
                    smoke.pending_shot = "live_09_statistics_menu.png";
                    smoke.wait_frames = 2;
                    smoke.phase = 4099;
                    break;
                }
                case 4099: {
                    push_key(SDLK_F2);
                    smoke.wait_frames = 3;
                    smoke.phase = 409;
                    break;
                }
                case 409: {
                    smoke.check(ui_state.overlay == anno::ui::InGameOverlay::None,
                                "Key 'F2' toggled Statistics menu closed");
                    push_key(SDLK_P);
                    smoke.wait_frames = 3;
                    smoke.phase = 41;
                    break;
                }
                case 41: {
                    smoke.check(driver.is_paused(), "Key 'P' paused live game");
                    push_key(SDLK_P);
                    push_key(SDLK_F3);
                    smoke.wait_frames = 4;
                    smoke.phase = 42;
                    break;
                }
                case 42: {
                    smoke.check(!driver.is_paused() &&
                                    ui_state.graphics.water_style ==
                                        anno::render::WaterStyle::Original,
                                "Key 'P' unpaused & 'F3' toggled Original Water");
                    push_key(SDLK_F3);
                    smoke.wait_frames = 4;
                    smoke.phase = 43;
                    break;
                }
                case 43: {
                    smoke.check(ui_state.graphics.water_style == anno::render::WaterStyle::Enhanced,
                                "Key 'F3' restored Enhanced Water");
#ifdef ANNO_VIEWER_GPU
                    smoke.check(gpu && gpu->frame && gpu->frame->errors() == 0,
                                "Zero WebGPU validation errors across entire live interactive run");
#endif
                    smoke.exit_code = smoke.failures.empty() ? 0 : 1;
                    smoke.log(smoke.failures.empty()
                                  ? "=== LIVE INTERACTIVE SMOKE TEST: ALL CHECKS PASSED ==="
                                  : "=== LIVE INTERACTIVE SMOKE TEST FAILED (" +
                                        std::to_string(smoke.failures.size()) + " failures) ===");
                    std::ofstream rep(smoke.out_dir / "live_smoke_report.txt");
                    for (const auto& l : smoke.logs) {
                        rep << l << "\n";
                    }
                    running = false;
                    break;
                }
                default:
                    running = false;
                    break;
                }
            }
        }
    }

    // Teardown order: stop async scene/chunk workers and sim first, then audio, then WebGPU
    // surface/device WHILE the SDL window & X11/Wayland display are still alive (prevents Linux
    // SIGSEGV inside wgpuSurfaceUnconfigure/wgpuSurfaceRelease), and finally SDL window + SDL_Quit.
    SDL_RemoveEventWatch(modal_keepalive_watch, &modal_keepalive);
    SDL_RemoveEventWatch(leave_watch, &save_on_leave);
#ifdef __ANDROID__
    g_in_background = true; // nothing is drawn any more: closing need not wait
#endif
    driver.join_steps();
    clear_rot_cache();
    frames.reset();
    rot_bg_workers.reset();
    driver.leave_multiplayer();
    driver.stop_world();
    store_mix();
    audio.shutdown();
#ifdef ANNO_VIEWER_GPU
    if (gpu && gpu->frame) {
        gpu->frame->wait();
    }
    gpu.reset();
#endif
    if (sdl_tex != nullptr) {
        SDL_DestroyTexture(sdl_tex);
        sdl_tex = nullptr;
    }
    if (sdl_ren != nullptr) {
        SDL_DestroyRenderer(sdl_ren);
        sdl_ren = nullptr;
    }
    if (demolish_cursor != nullptr) {
        SDL_DestroyCursor(demolish_cursor);
        demolish_cursor = nullptr;
    }
    if (default_cursor != nullptr) {
        SDL_DestroyCursor(default_cursor);
        default_cursor = nullptr;
    }
    SDL_StopTextInput(window);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return smoke.active ? smoke.exit_code : 0;
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    std::vector<std::string> raw;
    for (int i = 1; i < argc; ++i) {
        raw.push_back(anno::app::to_utf8(fs::path(argv[i])));
    }
    const LaunchOptions opt = parse_launch_options(raw);
    if (opt.players < 1u || opt.players > anno::sim::kMaxEndlessPlayers) {
        std::fprintf(stderr, "open1503: --players must be between 1 and %u (got %u)\n",
                     anno::sim::kMaxEndlessPlayers, opt.players);
        return 2;
    }
    const fs::path game_dir = resolve_game_dir(opt);
    if (opt.mp_self_test) {
        auto [ok, msg] = anno::app::GameSessionDriver::run_mp_udp_self_test(game_dir);
        if (!ok) {
            std::fprintf(stderr, "MP SELF-TEST FAILED: %s\n", msg.c_str());
            return 1;
        }
        std::fprintf(stdout, "%s\n", msg.c_str());
        return 0;
    }
#ifdef ANNO_VIEWER_GPU
    if (opt.screenshot_suite_dir) {
        return run_screenshot_suite(game_dir, *opt.screenshot_suite_dir);
    }
#endif
    return run_interactive_app(opt, game_dir);
}
#else
#ifdef __ANDROID__
/// The game reports to stderr, which Android discards: it goes to logcat and to a file that the
/// start screen can share.
static void start_android_log() {
    const auto echo = [](const char* line) {
        __android_log_write(ANDROID_LOG_INFO, "open1503", line);
    };
    if (const char* log = std::getenv("OPEN1503_LOG"); log != nullptr) {
        (void)anno::app::crash_log::start(log, echo);
    }
}

/// Called on Android's own thread when the window is about to go: returns once the game has stopped
/// drawing on it, or after a second.
extern "C" JNIEXPORT void JNICALL
Java_org_open1503_android_GameActivity_displayRefresh(JNIEnv*, jclass, jlong at, jlong period) {
    g_vsync_ns = at;
    g_vsync_period_ns = period;
}

extern "C" JNIEXPORT void JNICALL
Java_org_open1503_android_GameActivity_audioFocus(JNIEnv*, jclass, jint focus) {
    g_audio_focus = focus;
}

extern "C" JNIEXPORT void JNICALL
Java_org_open1503_android_GameActivity_waitUntilStopped(JNIEnv*, jclass) {
#ifdef ANNO_VIEWER_GPU
    for (int i = 0; i < 200 && !g_in_background; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
#endif
}
#endif

static int run_app(int argc, char** argv) {
#ifdef __ANDROID__
    start_android_log();
    // GameActivity unpacks data/ui here; relative paths are looked up from the working folder.
    if (const char* dir = std::getenv("OPEN1503_APP_DIR"); dir != nullptr && ::chdir(dir) != 0) {
        std::fprintf(stderr, "open1503: cannot enter %s\n", dir);
    }
#endif
    std::vector<std::string> raw(argv + 1, argv + argc);
    const LaunchOptions opt = parse_launch_options(raw);
    if (opt.players < 1u || opt.players > anno::sim::kMaxEndlessPlayers) {
        std::fprintf(stderr, "open1503: --players must be between 1 and %u (got %u)\n",
                     anno::sim::kMaxEndlessPlayers, opt.players);
        return 2;
    }
    const fs::path game_dir = resolve_game_dir(opt);
    if (opt.mp_self_test) {
        auto [ok, msg] = anno::app::GameSessionDriver::run_mp_udp_self_test(game_dir);
        if (!ok) {
            std::fprintf(stderr, "MP SELF-TEST FAILED: %s\n", msg.c_str());
            return 1;
        }
        std::fprintf(stdout, "%s\n", msg.c_str());
        return 0;
    }
#ifdef ANNO_VIEWER_GPU
    if (opt.screenshot_suite_dir) {
        return run_screenshot_suite(game_dir, *opt.screenshot_suite_dir);
    }
#endif
    return run_interactive_app(opt, game_dir);
}

int main(int argc, char** argv) {
    const int code = run_app(argc, argv);
#ifdef __ANDROID__
    anno::app::crash_log::finish(code);
#endif
    return code;
}
#endif
