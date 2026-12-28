// The game-directory side of the scenario load.
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <anno/formats/file.hpp>
#include <anno/formats/game_source.hpp>
#include <anno/sim_load/scenario_load.hpp>

namespace anno::sim_load {

namespace fs = std::filesystem;

namespace {

std::optional<std::vector<std::uint8_t>> read_bytes(const fs::path& p) {
    return formats::read_file(p);
}

} // namespace

IslandTemplates scan_island_templates(const fs::path& game_dir) {
    IslandTemplates out;
    const fs::path root = game_dir / "Scenes" / "Islands";
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
        return out;
    }
    // : every directory below Scenes\Islands except. and..,
    // every file whose name passes the filter and for which GetAnnoInselFileData
    // succeeds. The candidate order is the resolver's (Rules::island_candidate_order);
    // sorting here only makes the list the same on every file system.
    std::vector<std::pair<std::string, fs::path>> found;
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        std::error_code fe;
        if (!it->is_regular_file(fe)) {
            continue;
        }
        const std::string file = it->path().filename().string();
        if (!sim::link_candidate_name(file)) {
            continue;
        }
        const std::string rel = fs::relative(it->path(), root, fe).generic_string();
        if (fe) {
            continue;
        }
        found.emplace_back(sim::ascii_upper(rel), it->path());
    }
    std::sort(found.begin(), found.end());
    std::uint64_t fp = 14695981039346656037ULL;
    auto mix = [&](std::uint64_t v) {
        fp ^= v;
        fp *= 1099511628211ULL;
    };
    for (const auto& [name, path] : found) {
        for (const char ch : name) {
            mix(static_cast<unsigned char>(ch));
        }
        std::error_code fe;
        const auto sz = fs::file_size(path, fe);
        mix(fe ? 0u : static_cast<std::uint64_t>(sz));
        const auto wt = fs::last_write_time(path, fe);
        mix(fe ? 0u : static_cast<std::uint64_t>(wt.time_since_epoch().count()));
    }
    std::error_code cec;
    const fs::path canon_root = fs::weakly_canonical(root, cec);
    const std::string cache_key = (cec ? root : canon_root).generic_string();
    struct CachedTemplates {
        std::uint64_t fp = 0;
        IslandTemplates data;
    };
    static std::mutex g_tpl_cache_mu;
    static std::map<std::string, CachedTemplates> g_tpl_cache;
    {
        const std::lock_guard lock(g_tpl_cache_mu);
        if (const auto cit = g_tpl_cache.find(cache_key);
            cit != g_tpl_cache.end() && cit->second.fp == fp) {
            return cit->second.data;
        }
    }
    const std::size_t n = found.size();
    std::vector<std::optional<sim::TemplateSummary>> parsed(n);
    const std::size_t workers =
        n >= 8u ? std::min<std::size_t>(n, std::max(1u, std::thread::hardware_concurrency())) : 1u;
    auto parse_idx = [&](std::size_t idx) {
        const std::optional<std::vector<std::uint8_t>> bytes = read_bytes(found[idx].second);
        if (bytes) {
            parsed[idx] = sim::template_summary(*bytes, found[idx].first);
        }
    };
    if (workers <= 1u) {
        for (std::size_t idx = 0; idx < n; ++idx) {
            parse_idx(idx);
        }
    } else {
        std::atomic<std::size_t> next{0u};
        auto run = [&] {
            for (std::size_t idx; (idx = next.fetch_add(1u, std::memory_order_relaxed)) < n;) {
                parse_idx(idx);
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
    out.summaries.reserve(n);
    out.files.reserve(n);
    for (std::size_t idx = 0; idx < n; ++idx) {
        if (parsed[idx]) {
            out.summaries.push_back(std::move(*parsed[idx]));
            out.files.push_back(found[idx].second);
        }
    }
    {
        const std::lock_guard lock(g_tpl_cache_mu);
        g_tpl_cache[cache_key] = CachedTemplates{fp, out};
    }
    return out;
}

formats::Result<ResolvedScenario, std::string>
load_scenario_with_links(formats::Bytes file, const IslandTemplates& templates,
                         const sim::TypeRegistry& types, const sim::SimConfig& config,
                         const sim::Rules& rules, const sim::UnitImportOptions& units) {
    auto loaded = sim::load_scenario(file, types, config, units);
    if (!loaded) {
        return loaded.error();
    }
    ResolvedScenario out{std::move(loaded).value(), {}, 0};
    out.seed_before = out.loaded.spec.seed;
    auto res = sim::resolve_scenario_links(out.loaded, templates.summaries, config, rules);
    if (!res) {
        return res.error();
    }
    out.resolution = std::move(res).value();
    std::vector<std::vector<std::uint8_t>> bytes(out.loaded.links.size());
    std::vector<formats::Bytes> views(out.loaded.links.size());
    for (std::size_t i = 0; i < out.resolution.links.size(); ++i) {
        const std::optional<std::uint32_t> c = out.resolution.links[i].candidate;
        if (!c.has_value()) {
            continue;
        }
        const fs::path& p = templates.files[*c];
        std::optional<std::vector<std::uint8_t>> b = read_bytes(p);
        if (!b) {
            return "links[" + std::to_string(i) + "]: cannot read " + p.string();
        }
        bytes[i] = std::move(*b);
        views[i] = formats::Bytes(bytes[i]);
    }
    if (auto e = sim::place_island_links(out.loaded, out.resolution, views, types, config)) {
        return *e;
    }
    return out;
}

formats::Result<ResolvedScenario, std::string>
load_scenario_with_context(formats::Bytes bytes, const fs::path& file, const fs::path& game_dir,
                           const IslandTemplates& templates, const sim::TypeRegistry& types,
                           const sim::SimConfig& config, const sim::Rules& rules,
                           const sim::UnitImportOptions& units) {
    std::vector<fs::path> roots;
    if (auto gs = formats::GameSource::open(game_dir); gs.ok()) {
        roots = gs.value().scenes_roots();
    } else {
        roots.push_back(game_dir / "Scenes");
    }
    fs::path relative;
    bool found_root = false;
    for (const fs::path& scenes_root : roots) {
        std::error_code ec;
        const auto rel = fs::relative(file, scenes_root, ec);
        if (ec || rel.empty() || rel.is_absolute()) {
            continue;
        }
        bool escapes = false;
        for (const auto& part : rel) {
            if (part == "..") {
                escapes = true;
                break;
            }
        }
        if (!escapes) {
            relative = rel;
            found_root = true;
            break;
        }
    }
    if (!found_root)
        return std::string("scenario file lies outside Scenes");
    auto loaded = load_scenario_with_links(bytes, templates, types, config, rules, units);
    if (!loaded)
        return loaded.error();
    auto folder = relative.parent_path().generic_string();
    loaded.value().loaded.spec.script_asset_namespace =
        "scenes" + (folder.empty() ? std::string{} : "/" + folder);
    return std::move(loaded).value();
}
formats::Result<ResolvedScenario, std::string>
load_scenario_file(const fs::path& file, const fs::path& game_dir, const IslandTemplates& templates,
                   const sim::TypeRegistry& types, const sim::SimConfig& config,
                   const sim::Rules& rules, const sim::UnitImportOptions& units) {
    fs::path resolved_file = file;
    std::error_code ec;
    if (!fs::is_regular_file(resolved_file, ec)) {
        const fs::path rel = fs::relative(file, game_dir / "Scenes", ec);
        if (!ec && !rel.empty() && !rel.is_absolute()) {
            const fs::path he_try = formats::history_language_dir(game_dir) / "Scenes" / rel;
            if (fs::is_regular_file(he_try, ec)) {
                resolved_file = he_try;
            }
        }
    }
    auto bytes = read_bytes(resolved_file);
    if (!bytes)
        return "cannot read scenario: " + resolved_file.string();
    return load_scenario_with_context(*bytes, resolved_file, game_dir, templates, types, config,
                                      rules, units);
}
} // namespace anno::sim_load
