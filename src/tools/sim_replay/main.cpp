// anno-sim-replay: drive and diagnose a simulation replay log (
// §8.7). Subcommands:
//   run <log>                 replay the log, report whether every checkpoint matched
//   hashes <log>              the state hash after each entry, one per line (hex)
//   first-diff <a> <b>        the first entry at which two `hashes` outputs differ
//   tree <log> --entry N      the hash tree at entry N, one "path digest" line per
//                             scope (--depth D, default 8)
//        [--dump-scope PATH]  instead, the scope's fields as text (PrintArchive); PATH
//                             as `tree` prints it or diff_trees returns it
//   golden <log>              a stable, committable fingerprint of the whole run
//   measure <scenario>        wall time of state_hash after N ticks (default
//         [--ticks N]         30000) over R reps (default 50): every chunk clean,
//         [--reps R]          then one tile write on each island. Also save()
//                             bytes and the tile and chunk counts. The clock is
//                             this tool's; src/sim has none.
//   state <save> --summary    one line per party of a saved game (ANNO1503_GAME_DIR)
//   join <scenario>           wall time of World::load on an already serialized
//         [--ticks N]         save, then of catch-up through run_turn. The age
//         [--reps R]          is the same advance(100) loop as measure. A turn
//         [--warmup W]        is run_turn of 10 steps of 10 game ms (50 ticks),
//         [--catchup T]       not one advance and not one tick. Load is timed
//         [--replay-reps N]   apart from file I/O, scenario parsing, registry
//                             creation and save generation. A hash mismatch
//                             drops the timings. synthetic needs no game files.
//
// The log carries the registry's digest, not the registry itself, so a world is
// rebuilt from the log's initial save on the code-built registry whose digest the log
// names: the empty one (the original goods table, no building types: the headless
// golden and the S9 tests), the synthetic types (synthetic::make_synthetic_types) or
// the synthetic types with build costs (synthetic::make_build_types, the golden G2 of
// S10), with growing tile objects (synthetic::make_growth_types, the golden G5 of S13) or
// with a market cart and a workshop carrier (synthetic::make_transport_types, the golden G6
// of T24).
// A log made against another registry reports a digest mismatch here (the full
// scenario path arrives with the game files, S14).
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <string_view>
#include <system_error>
#include <thread>
#include <variant>
#include <vector>

#include <anno/sim/ai_finance.hpp>
#include <anno/sim/build_availability.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/founding.hpp>
#include <anno/sim/house_groups.hpp>
#include <anno/sim/house_transition.hpp>
#include <anno/sim/reject.hpp>
#include <anno/sim/placement.hpp>
#include <anno/sim/replay.hpp>
#include <anno/sim/route_world.hpp>
#include <anno/sim/scenario_formats.hpp>
#include <anno/sim/ship_cargo.hpp>
#include <anno/sim/site_checks.hpp>
#include <anno/sim/state_fields.hpp>
#include <anno/sim/synthetic.hpp>
#include <anno/sim/terrain_view.hpp>
#include <anno/sim/transport.hpp>
#include <anno/sim/walk_search.hpp>
#include <anno/sim/types.hpp>
#include <anno/sim/world.hpp>
#include <anno/sim/world_gen.hpp>
#include <anno/sim_load/original_registry.hpp>
#include <anno/sim_load/scenario_load.hpp>
#include <anno/sim_load/world_gen_load.hpp>
#include <anno/net/protocol.hpp>

namespace {

namespace sim = anno::sim;

std::optional<std::vector<std::uint8_t>> read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in),
                                     std::istreambuf_iterator<char>());
}

/// The sim payload of an app save (.o153save, mp_play_driver.cpp load_save_file: "153S"
/// header, then u16-length strings and the placed-island and link tables); other bytes as is.
std::vector<std::uint8_t> unwrap_app_save(std::vector<std::uint8_t> raw) {
    std::size_t p = 0;
    bool ok = true;
    auto take = [&](std::size_t n) {
        ok = ok && p + n <= raw.size();
        const std::size_t at = p;
        p = ok ? p + n : p;
        return at;
    };
    auto u32 = [&] {
        const std::size_t at = take(4);
        return ok ? std::uint32_t{raw[at]} | std::uint32_t{raw[at + 1]} << 8 |
                        std::uint32_t{raw[at + 2]} << 16 | std::uint32_t{raw[at + 3]} << 24
                  : 0u;
    };
    auto str = [&] {
        const std::size_t at = take(2);
        if (ok) {
            take(std::size_t{raw[at]} | std::size_t{raw[at + 1]} << 8);
        }
    };
    if (u32() != 0x53333531u) {
        return raw;
    }
    const std::uint32_t ver = u32(); // version (1 = file-linked, 2 = optional inline island bytes)
    take(2);                         // map origin, enhanced rules
    u32();                           // local player
    str();                           // map name
    str();                           // scenario path
    for (std::uint32_t n = u32(), i = 0; ok && i < n; ++i) {
        u32(), u32(), u32(), str();
        if (ver >= 2u) {
            const std::uint32_t inline_len = u32();
            take(inline_len);
        }
    }
    for (std::uint32_t n = u32(), i = 0; ok && i < n; ++i) {
        u32(), str();
    }
    const std::uint32_t len = u32();
    if (!ok || raw.size() - p < len) {
        return raw;
    }
    return {raw.begin() + static_cast<std::ptrdiff_t>(p),
            raw.begin() + static_cast<std::ptrdiff_t>(p + len)};
}

std::string hex64(std::uint64_t v) {
    std::ostringstream o;
    o << std::hex << std::nouppercase;
    o.width(16);
    o.fill('0');
    o << v;
    return o.str();
}

std::optional<sim::ReplayLog> load_log(const std::string& path) {
    const auto bytes = read_file(path);
    if (!bytes) {
        std::cerr << "cannot read " << path << "\n";
        return std::nullopt;
    }
    auto log = sim::read_log(*bytes);
    if (!log.ok()) {
        std::cerr << "bad replay log: " << log.error() << "\n";
        return std::nullopt;
    }
    return std::move(log).value();
}

/// The code-built registry whose digest the log names; the empty one when none matches
/// (World::load then names the mismatch).
std::shared_ptr<const sim::TypeRegistry> registry_for(const sim::ReplayLog& log) {
    std::vector<std::shared_ptr<const sim::TypeRegistry>> known{sim::TypeRegistry::empty()};
    for (auto make : {&sim::synthetic::make_synthetic_types, &sim::synthetic::make_build_types,
                      &sim::synthetic::make_growth_types, &sim::synthetic::make_transport_types,
                      &sim::synthetic::make_founding_types, &sim::synthetic::make_cargo_types}) {
        auto t = make();
        if (t.ok()) {
            known.push_back(t.value().registry);
        }
    }
    for (const auto& r : known) {
        if (r->digest() == log.registry_digest) {
            return r;
        }
    }
    // A log made on the original files (the ship-start canary): the registry of the game directory,
    // with the figure types, when its digest is the log's.
    if (const char* dir = std::getenv("ANNO1503_GAME_DIR"); dir != nullptr && *dir != '\0') {
        const anno::sim_load::OriginalRegistryLoad loaded =
            anno::sim_load::load_original_registry(dir, anno::sim_load::FigureEntries::Required);
        if (loaded.error.empty() && loaded.types != nullptr &&
            loaded.types->digest() == log.registry_digest) {
            return loaded.types;
        }
    }
    return sim::TypeRegistry::empty();
}

std::optional<sim::World> build_world(const sim::ReplayLog& log) {
    auto w = sim::World::load(log.initial_save, registry_for(log), {});
    if (!w.ok()) {
        std::cerr << "cannot rebuild the initial world from the log: " << w.error() << "\n";
        return std::nullopt;
    }
    return std::move(w).value();
}

int cmd_run(const std::string& path) {
    auto log = load_log(path);
    if (!log) {
        return 2;
    }
    auto world = build_world(*log);
    if (!world) {
        return 2;
    }
    auto outcome = sim::replay(*world, *log);
    if (!outcome.ok()) {
        std::cerr << outcome.error() << "\n";
        return 2;
    }
    const sim::ReplayOutcome& o = outcome.value();
    std::cout << "entries " << o.entries_applied << ", checkpoints " << o.checkpoints_matched << "/"
              << o.checkpoints_total << ", final tick " << o.final_tick << "\n";
    if (o.reproduced()) {
        std::cout << "reproduced: every checkpoint matched\n";
        return 0;
    }
    std::cout << "DIVERGED at entry " << *o.diverged_entry << ": expected "
              << hex64(o.expected_hash) << ", got " << hex64(o.actual_hash) << "\n";
    return 1;
}

int cmd_hashes(const std::string& path) {
    auto log = load_log(path);
    if (!log) {
        return 2;
    }
    auto world = build_world(*log);
    if (!world) {
        return 2;
    }
    for (const std::uint64_t h : sim::hash_per_entry(*world, *log)) {
        std::cout << hex64(h) << "\n";
    }
    return 0;
}

/// The whole of `text` as an unsigned number in `base`, or nullopt: an empty string, a
/// sign, a leading space, trailing characters and a value beyond u64 are all refused
/// (std::from_chars: no exceptions and no locale, unlike std::stoull, which throws on
/// "abc" and wraps "-1").
std::optional<std::uint64_t> parse_u64(const std::string& text, int base = 10) {
    std::uint64_t v = 0;
    const char* first = text.data();
    const char* last = first + text.size();
    const auto [end, ec] = std::from_chars(first, last, v, base);
    if (text.empty() || ec != std::errc{} || end != last) {
        return std::nullopt;
    }
    return v;
}

std::vector<std::uint64_t> read_hashes(const std::string& path, bool& ok) {
    std::vector<std::uint64_t> out;
    std::ifstream in(path);
    ok = static_cast<bool>(in);
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream ls(line);
        std::string token;
        if (ls >> token) {
            // A line whose first token is not wholly hex (a header) is skipped.
            if (const auto h = parse_u64(token, 16)) {
                out.push_back(*h);
            }
        }
    }
    return out;
}

int cmd_first_diff(const std::string& a, const std::string& b) {
    bool oka = false;
    bool okb = false;
    const std::vector<std::uint64_t> ha = read_hashes(a, oka);
    const std::vector<std::uint64_t> hb = read_hashes(b, okb);
    if (!oka || !okb) {
        std::cerr << "cannot read one of the hash files\n";
        return 2;
    }
    const auto d = sim::first_divergent_entry(ha, hb);
    if (!d) {
        std::cout << "none (the two runs agree)\n";
        return 0;
    }
    std::cout << "first divergent entry: " << *d << "\n";
    return 1;
}

int cmd_tree(const std::string& path, std::size_t entry, std::uint32_t depth,
             const std::string& dump_scope) {
    auto log = load_log(path);
    if (!log) {
        return 2;
    }
    auto world = build_world(*log);
    if (!world) {
        return 2;
    }
    if (!dump_scope.empty()) {
        // Drive the world to the requested entry, then dump the scope's fields.
        for (std::size_t i = 0; i < log->entries.size() && i <= entry; ++i) {
            const sim::ReplayEntry& e = log->entries[i];
            if (e.kind == sim::ReplayEntry::Kind::Advance) {
                world->advance(e.ms);
            } else if (e.kind == sim::ReplayEntry::Kind::Commands) {
                for (const sim::Command& c : e.commands) {
                    world->apply(c);
                }
            }
        }
        sim::PrintArchive print(dump_scope);
        fields(print, *world);
        std::cout << print.text();
        return 0;
    }
    const sim::HashTree tree = sim::tree_at(*world, *log, entry, depth);
    // One line per node: its full scope path (the form diff_trees returns and
    // --dump-scope takes), then its digest. A line diff of two runs' trees names the
    // diverging paths directly.
    struct Walk {
        static void go(const sim::HashNode& n, const std::string& prefix) {
            std::string path =
                prefix.empty() ? std::string(n.name) : prefix + "/" + std::string(n.name);
            if (n.indexed) {
                path += "[" + std::to_string(n.index) + "]";
            }
            std::cout << path << " " << hex64(n.hash) << "\n";
            for (const sim::HashNode& c : n.children) {
                go(c, path);
            }
        }
    };
    Walk::go(tree.root, {});
    return 0;
}

int cmd_golden(const std::string& path) {
    auto log = load_log(path);
    if (!log) {
        return 2;
    }
    auto world = build_world(*log);
    if (!world) {
        return 2;
    }
    // A deterministic fingerprint of the whole run: the frame versions, the digests,
    // the PRNG timeline, then the state hash after each entry. Stable across builds
    // and platforms (no floats, no pointers), so it is committed and diffed directly.
    std::cout << "replay_log_version " << sim::kReplayLogVersion << "\n";
    std::cout << "command_wire_version " << sim::kCommandWireVersion << "\n";
    std::cout << "config_digest " << hex64(log->config_digest) << "\n";
    std::cout << "rules_digest " << hex64(log->rules_digest) << "\n";
    std::cout << "registry_digest " << hex64(log->registry_digest) << "\n";
    std::cout << "seams_digest " << hex64(log->seams_digest) << "\n";
    std::cout << "prng_timeline_version " << log->prng_timeline_version << "\n";
    for (const std::string& m : log->prng_timeline_missing) {
        std::cout << "prng_timeline_missing " << m << "\n";
    }
    std::cout << "entries " << log->entries.size() << "\n";
    for (const std::uint64_t h : sim::hash_per_entry(*world, *log)) {
        std::cout << "hash " << hex64(h) << "\n";
    }
    return 0;
}

/// The island content of World::create on all cores (
/// load-time work per island in parallel, results in table order).
class ThreadExecutor final : public sim::Executor {
  public:
    void run(std::uint64_t n, Body body, void* ctx) const override {
        const std::uint64_t threads =
            std::min<std::uint64_t>(n, std::max(1U, std::thread::hardware_concurrency()));
        std::atomic<std::uint64_t> next{0};
        std::vector<std::thread> pool;
        for (std::uint64_t t = 0; t < threads; ++t) {
            pool.emplace_back([&] {
                for (std::uint64_t i = next++; i < n; i = next++) {
                    body(ctx, i);
                }
            });
        }
        for (std::thread& th : pool) {
            th.join();
        }
    }
};

/// The registry of the game directory (ANNO1503_GAME_DIR/Anlagen.dat), or the empty
/// one (then every placed item is an UnknownObject) with a note.
std::shared_ptr<const sim::TypeRegistry> scenario_registry() {
    const char* dir = std::getenv("ANNO1503_GAME_DIR");
    if (dir == nullptr || *dir == '\0') {
        std::cout << "registry empty (ANNO1503_GAME_DIR not set)\n";
        return sim::TypeRegistry::empty();
    }
    // FigurenHeader stays optional, with the same note, then any later failure.
    const anno::sim_load::OriginalRegistryLoad loaded =
        anno::sim_load::load_original_registry(dir, anno::sim_load::FigureEntries::OptionalNote);
    if (!loaded.figure_note.empty()) {
        std::cout << loaded.figure_note << "\n";
    }
    if (!loaded.error.empty()) {
        std::cout << "registry empty (" << loaded.error << ")\n";
        return sim::TypeRegistry::empty();
    }
    return loaded.types;
}

/// The island templates of the game directory (ANNO1503_GAME_DIR/Scenes/Islands), or
/// none (then every link stays unresolved) with a note.
anno::sim_load::IslandTemplates scenario_templates() {
    const char* dir = std::getenv("ANNO1503_GAME_DIR");
    if (dir == nullptr || *dir == '\0') {
        std::cout << "island templates none (ANNO1503_GAME_DIR not set)\n";
        return {};
    }
    anno::sim_load::IslandTemplates t = anno::sim_load::scan_island_templates(dir);
    std::cout << "island templates " << t.summaries.size() << "\n";
    return t;
}

int cmd_scenario(const std::string& path, std::uint64_t ticks, std::uint32_t step_ms) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::cerr << "cannot read " << path << "\n";
        return 1;
    }
    const std::vector<std::uint8_t> buf{std::istreambuf_iterator<char>(in), {}};
    const auto types = scenario_registry();
    const anno::sim_load::IslandTemplates templates = scenario_templates();
    const sim::SimConfig cfg;
    using clock = std::chrono::steady_clock;
    const auto t0 = clock::now();
    auto resolved = anno::sim_load::load_scenario_with_context(
        buf, path, std::getenv("ANNO1503_GAME_DIR") ? std::getenv("ANNO1503_GAME_DIR") : "",
        templates, *types, cfg, {});
    const auto t1 = clock::now();
    if (!resolved) {
        std::cout << "refused: " << resolved.error() << "\n";
        return 1;
    }
    const sim::LoadedScenario& loaded = resolved.value().loaded;
    const sim::LinkResolution& res = resolved.value().resolution;
    // The links as the selection resolved them: the
    // template, the raw-material and ore kinds, the special flag, the treasure.
    for (std::size_t i = 0; i < loaded.links.size(); ++i) {
        const sim::IslandLinkSpec& l = loaded.links[i];
        const sim::ResolvedLink& r = res.links[i];
        std::cout << "link " << i << " island " << l.number << " at " << l.x << "," << l.y << " "
                  << l.w << "x" << l.h << " climate " << l.climate << " -> "
                  << (r.candidate ? templates.summaries[*r.candidate].name
                                  : std::string("unresolved"))
                  << " (" << r.kept << " of " << r.matched << " candidates) raw";
        for (std::size_t k = 0; k < r.raw_marks.size(); ++k) {
            if (r.raw_marks[k] != 0) {
                std::cout << " " << k;
            }
        }
        std::cout << " ores";
        for (std::size_t k = 0; k < r.ore_marks.size(); ++k) {
            if (r.ore_marks[k] != 0) {
                std::cout << " " << k;
            }
        }
        std::cout << " special " << static_cast<unsigned>(r.special) << " treasure "
                  << (r.treasure ? 1 : 0) << "\n";
    }
    if (!loaded.links.empty()) {
        std::cout << "link draws";
        for (std::size_t s = 0; s < sim::kDrawSiteCount; ++s) {
            if (res.draws[s] != 0) {
                std::cout << " " << sim::draw_site_name(static_cast<sim::DrawSite>(s)) << " "
                          << res.draws[s];
            }
        }
        std::cout << "; cursor " << resolved.value().seed_before << " -> " << loaded.spec.seed
                  << "\n";
    }
    const sim::ScenarioCounts c = sim::count(loaded);
    std::cout << "islands " << c.islands << " links " << c.links << " links_resolved "
              << c.links_resolved << " links_unresolved " << c.links_unresolved << " players "
              << c.players << " cities " << c.cities << " buildings " << c.buildings
              << " tile_objects " << c.tile_objects << " deposits " << c.deposits << "\n";
    for (const sim::ScenarioWarningKind k : sim::all_warning_kinds()) {
        const auto it = c.warnings.find(k);
        std::cout << "warnings " << sim::warning_kind_name(k) << " "
                  << (it == c.warnings.end() ? 0 : it->second) << "\n";
    }
    const ThreadExecutor ex;
    auto w = sim::World::create(loaded.spec, types, cfg, {}, {}, ex);
    const auto t2 = clock::now();
    if (!w) {
        std::cout << "create refused: " << w.error() << "\n";
        return 1;
    }
    sim::World world = std::move(w).value();
    std::cout << "hash after create " << hex64(world.state_hash()) << "\n";
    // Advances of step_ms until the tick reaches `ticks` (a tick is 2 ms).
    const std::uint64_t target = world.clock().tick() + ticks;
    while (world.clock().tick() < target) {
        world.advance(step_ms);
    }
    const auto t3 = clock::now();
    std::cout << "hash after " << world.clock().tick() << " ticks " << hex64(world.state_hash())
              << "\n";
    const std::string problem = world.check_invariants();
    std::cout << "check_invariants " << (problem.empty() ? std::string("clean") : problem) << "\n";
    auto ms = [](auto d) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(d).count();
    };
    std::cout << "time load " << ms(t1 - t0) << " ms, create " << ms(t2 - t1) << " ms, run "
              << ms(t3 - t2) << " ms\n";
    return problem.empty() ? 0 : 1;
}

/// W4-NEXT-2 X: residents and the town-store total at a list
/// of game-second checkpoints, summed over every city of every player (the co-developer's own
/// "all towns counted" rule) - measurement only, no sim change. Loads and creates exactly as
/// `cmd_scenario`; a load/create refusal is reported the same way and is itself the evidence (the
/// scenario cannot run in this engine yet). "Town store" here is the sum of every tracked good in
/// every city's `CityStock` (8.8 fixed point, divided by `kTon`) - a total across the whole
/// warehouse, not a single named good; the shared list's own rows do not say which good(s) "town
/// store" means, so this is a labelled proxy, not a claim of matching it exactly. Workshops' input
/// stores (a separate row in the shared list) are not computed here: that needs iterating every
/// workshop-kind building's own input stock, not just the city warehouse - left for a follow-up
/// pass if the owner wants it, not guessed at.
int cmd_population(const std::string& path, const std::vector<std::uint64_t>& seconds,
                   std::uint32_t step_ms, bool house_updates) {
    for (std::size_t i = 1; i < seconds.size(); ++i) {
        if (seconds[i] <= seconds[i - 1]) {
            std::cerr << "--seconds must be strictly increasing (got " << seconds[i - 1] << " then "
                      << seconds[i] << ")\n";
            return 2;
        }
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::cerr << "cannot read " << path << "\n";
        return 1;
    }
    const std::vector<std::uint8_t> buf{std::istreambuf_iterator<char>(in), {}};
    const auto types = scenario_registry();
    const anno::sim_load::IslandTemplates templates = scenario_templates();
    const sim::SimConfig cfg;
    sim::Rules rules;
    rules.house_updates = house_updates; // F5: a measurement setting here, not a sim change
    auto resolved = anno::sim_load::load_scenario_with_context(
        buf, path, std::getenv("ANNO1503_GAME_DIR") ? std::getenv("ANNO1503_GAME_DIR") : "",
        templates, *types, cfg, rules);
    if (!resolved) {
        std::cout << "refused: " << resolved.error() << "\n";
        return 1;
    }
    const sim::LoadedScenario& loaded = resolved.value().loaded;
    const ThreadExecutor ex;
    auto w = sim::World::create(loaded.spec, types, cfg, rules, {}, ex);
    if (!w) {
        std::cout << "create refused: " << w.error() << "\n";
        return 1;
    }
    sim::World world = std::move(w).value();
    // F5 (2026-11-11 review, finding 3): house_updates off makes the House tick an exact no-op by
    // design (config.hpp's own comment on the field) - printed once so "no growth" below is read
    // as expected-under-this-setting, not as a finding about the engine on its own.
    std::cout << "step_ms=" << step_ms << " rules_digest=" << std::hex << world.rules().digest()
              << std::dec << " house_updates=" << (world.rules().house_updates ? "on" : "off")
              << "\n";

    bool any_problem = false;
    auto sample = [&world, &any_problem](std::uint64_t at_seconds) {
        std::int64_t residents = 0;
        std::uint64_t store_8_8 = 0;
        for (std::size_t i = 0; i < world.islands().size(); ++i) {
            const auto& island = world.islands()[i];
            if (!island) {
                continue;
            }
            for (const std::optional<sim::City>& city : island->cities) {
                if (!city) {
                    continue;
                }
                const sim::CityRef ref{sim::IslandId{static_cast<std::uint32_t>(i)}, city->number};
                if (const auto pop = world.city_population(ref)) {
                    residents += *pop;
                }
                for (const std::uint32_t g : city->stock.stock) {
                    store_8_8 += g;
                }
            }
        }
        // F5: check_invariants at each checkpoint, printed - cmd_population did not call it
        // before this change, so OQ-571's "confirmed by cmd_scenario/cmd_population both" was
        // not true of this command; it is now. G5 (finding 9 of the 2026-11-11 fix review): a
        // problem is reported but exit stayed 0 - a broken invariant is itself the measurement
        // this command exists to make reliable, so it now fails the run like any other tool here.
        const std::string problem = world.check_invariants();
        if (!problem.empty()) {
            any_problem = true;
        }
        std::cout << "t=" << at_seconds << "s tick=" << world.clock().tick()
                  << " residents=" << residents << " town_store_tons=" << (store_8_8 / sim::kTon)
                  << " check_invariants=" << (problem.empty() ? std::string("clean") : problem)
                  << "\n";
    };

    const std::uint64_t start_tick = world.clock().tick();
    sample(0);
    for (const std::uint64_t s : seconds) {
        if (s == 0) {
            continue; // already sampled above, at the scenario's own starting tick
        }
        // A tick is 2 ms game time (cmd_scenario's own comment); s game seconds after the
        // scenario's own start is start_tick + s*500 ticks, not s*500 from absolute zero (a
        // loaded scenario's clock need not start at tick 0).
        const std::uint64_t target = start_tick + s * 500;
        while (world.clock().tick() < target) {
            world.advance(step_ms);
        }
        sample(s);
    }
    return any_problem ? 1 : 0;
}

/// One sample at the lower and upper middle, averaged, so an even count stays an
/// integer microsecond. p95 is the nearest rank: the sample at ceil(0.95 * n).
struct UsecStats {
    std::uint64_t min = 0;
    std::uint64_t median = 0;
    std::uint64_t p95 = 0;
    std::uint64_t max = 0;
};

UsecStats usec_stats(std::vector<std::uint64_t> samples) {
    std::sort(samples.begin(), samples.end());
    const std::size_t n = samples.size();
    UsecStats s;
    if (n == 0) {
        return s;
    }
    s.min = samples.front();
    s.max = samples.back();
    if (n % 2 == 0) {
        s.median = (samples[n / 2 - 1] + samples[n / 2]) / 2;
    } else {
        s.median = samples[n / 2];
    }
    const std::size_t rank = static_cast<std::size_t>((n * 95 + 99) / 100);
    s.p95 = samples[rank - 1];
    return s;
}

/// Same object id, so the saved bytes do not change. set_object still marks that
/// chunk dirty (island.cpp). state_hash() is const and does not clear the bit
/// (world.hpp; the const chunk_digest recomputes a dirty chunk on every call),
/// so one write then R hashes are all incremental.
void dirty_one_tile_per_island(sim::World& world) {
    for (const auto& slot : world.islands()) {
        if (!slot || slot->tiles.tile_count() == 0) {
            continue;
        }
        sim::Island* live = world.island_at(slot->tiles.x0(), slot->tiles.y0());
        if (live == nullptr) {
            continue;
        }
        const sim::Slot idx = live->tiles.index_of(live->tiles.x0(), live->tiles.y0());
        if (idx == sim::kNoSlot) {
            continue;
        }
        live->tiles.set_object(idx, live->tiles.object(idx));
    }
}

UsecStats time_state_hash(const sim::World& world, std::uint64_t reps) {
    std::vector<std::uint64_t> samples;
    samples.reserve(static_cast<std::size_t>(reps));
    volatile std::uint64_t sink = 0;
    for (std::uint64_t i = 0; i < reps; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        const std::uint64_t hash = world.state_hash();
        const auto t1 = std::chrono::steady_clock::now();
        sink = hash;
        samples.push_back(static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count()));
    }
    // A volatile store-then-load keeps the hashes in the timed region under LTO.
    // The load is the use: a store alone is -Wunused-but-set-variable.
    static volatile std::uint64_t published = 0;
    published = sink;
    const std::uint64_t kept = published;
    if (kept != published) {
        samples.push_back(kept);
    }
    return usec_stats(std::move(samples));
}

std::uint64_t count_tiles(const sim::World& world) {
    std::uint64_t n = 0;
    for (const auto& slot : world.islands()) {
        if (slot) {
            n += slot->tiles.tile_count();
        }
    }
    return n;
}

std::uint64_t count_chunks(const sim::World& world) {
    std::uint64_t n = 0;
    for (const auto& slot : world.islands()) {
        if (slot) {
            n += slot->tiles.chunk_count();
        }
    }
    return n;
}

std::uint64_t count_dirty(const sim::World& world) {
    std::uint64_t n = 0;
    for (const auto& slot : world.islands()) {
        if (slot) {
            n += slot->tiles.dirty_chunks();
        }
    }
    return n;
}

int cmd_measure(const std::string& path, std::uint64_t ticks, std::uint64_t reps) {
    // `synthetic` is the code-built two-island world (synthetic.hpp). It needs no
    // game files, so the tool test can require every field name. A path is a .sze.
    std::shared_ptr<const sim::TypeRegistry> types;
    sim::ScenarioSpec spec;
    if (path == "synthetic") {
        types = sim::TypeRegistry::empty();
        spec = sim::synthetic::two_island_scenario();
    } else {
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            std::cerr << "cannot read " << path << "\n";
            return 1;
        }
        const std::vector<std::uint8_t> buf{std::istreambuf_iterator<char>(in), {}};
        types = scenario_registry();
        const anno::sim_load::IslandTemplates templates = scenario_templates();
        const sim::SimConfig load_cfg;
        auto resolved = anno::sim_load::load_scenario_with_context(
            buf, path, std::getenv("ANNO1503_GAME_DIR") ? std::getenv("ANNO1503_GAME_DIR") : "",
            templates, *types, load_cfg, {});
        if (!resolved) {
            std::cout << "refused: " << resolved.error() << "\n";
            return 1;
        }
        spec = std::move(resolved.value().loaded.spec);
    }
    const sim::SimConfig cfg;
    const ThreadExecutor ex;
    auto w = sim::World::create(spec, types, cfg, {}, {}, ex);
    if (!w) {
        std::cout << "create refused: " << w.error() << "\n";
        return 1;
    }
    sim::World world = std::move(w).value();
    // The same step as `scenario`'s default: 100 ms per advance, and a tick is 2 ms.
    constexpr std::uint32_t kStepMs = 100;
    const std::uint64_t target = world.clock().tick() + ticks;
    while (world.clock().tick() < target) {
        world.advance(kStepMs);
    }
    // Create marks every chunk dirty, and the tick never calls prepare_hash.
    // state_hash() is const, so it recomputes those chunks on every call and
    // does not clear them (world.hpp). That is the check with no prepare.
    const std::uint64_t dirty_before = count_dirty(world);
    const UsecStats unprepared = time_state_hash(world, reps);
    // Clean: prepare_hash fills every chunk digest and clears the dirty bits.
    // The timed calls are const and only read those digests.
    world.prepare_hash(ex);
    const UsecStats clean = time_state_hash(world, reps);
    dirty_one_tile_per_island(world);
    const std::uint64_t dirty = count_dirty(world);
    const UsecStats incremental = time_state_hash(world, reps);
    const std::uint64_t save_bytes = world.save().size();
    std::cout << "measure ticks=" << world.clock().tick() << " reps=" << reps
              << " hash_unprepared_us min=" << unprepared.min << " median=" << unprepared.median
              << " p95=" << unprepared.p95 << " max=" << unprepared.max
              << " dirty_chunks_unprepared=" << dirty_before << " hash_clean_us min=" << clean.min
              << " median=" << clean.median << " p95=" << clean.p95 << " max=" << clean.max
              << " hash_incremental_us min=" << incremental.min << " median=" << incremental.median
              << " p95=" << incremental.p95 << " max=" << incremental.max
              << " save_bytes=" << save_bytes << " tiles=" << count_tiles(world)
              << " chunks=" << count_chunks(world) << " dirty_chunks=" << dirty << "\n";
    const std::string problem = world.check_invariants();
    if (!problem.empty()) {
        std::cout << "check_invariants " << problem << "\n";
        return 1;
    }
    return 0;
}

/// ADR 0003 §3 / §13 comparison lines. Not a sim default and not a packet this
/// tool writes. An encoded turn is only the back-to-back TurnEntry stream.
constexpr std::size_t kAdrPayloadMax = 1200;
constexpr std::size_t kAdrHeaderBytes = 25;
constexpr std::size_t kAdrIpv4UdpBytes = 28;
constexpr std::size_t kAdrEmptyPayloadBytes = 16;
/// Multiplayer turn at 100% (clock.hpp Timing, ADR 0003 §6): 10 steps of 10
/// game ms. One tick is 2 game ms, so the turn is 50 ticks. The age loop below
/// is a different call: World::advance(100), the same one measure uses.
constexpr std::uint32_t kMpStepMs = 10;
constexpr std::uint32_t kMpSteps = 10;
constexpr std::uint32_t kAgeStepMs = 100;
constexpr std::uint32_t kTickGameMs = 2;

const char* compiler_name() {
#if defined(_MSC_VER)
    return "msvc";
#elif defined(__clang__)
    return "clang";
#elif defined(__GNUC__)
    return "gcc";
#else
    return "unknown";
#endif
}

template <class F> std::uint64_t time_call_us(F&& fn) {
    const auto t0 = std::chrono::steady_clock::now();
    std::forward<F>(fn)();
    const auto t1 = std::chrono::steady_clock::now();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
}

std::uint64_t floor_per_s(std::uint64_t us) {
    if (us == 0) {
        return 0;
    }
    return 1000000ULL / us;
}

std::uint64_t ceil_ms(std::uint64_t us) {
    return (us + 999ULL) / 1000ULL;
}

std::string one_line(std::string text) {
    for (char& c : text) {
        if (c == '\n' || c == '\r') {
            c = ' ';
        }
    }
    return text;
}

int fail_join(const std::string& reason) {
    // No timing line. A failed check must not be quotable as a measurement.
    std::cout << "join validation=fail reason=" << one_line(reason) << "\n";
    return 1;
}

sim::Command speed_command(std::uint32_t percent) {
    sim::Command command;
    command.issuer = sim::PlayerId{0};
    command.body = sim::SetSpeedCmd{percent};
    return command;
}

std::uint32_t scripted_percent(std::uint64_t index) {
    static constexpr std::uint32_t kSpeeds[3] = {50, 100, 200};
    return kSpeeds[static_cast<std::size_t>(index % 3)];
}

struct EncodedTurn {
    std::vector<std::uint8_t> bytes;
    std::string error;
};

EncodedTurn encode_commands(const std::vector<sim::Command>& commands) {
    EncodedTurn out;
    for (std::size_t i = 0; i < commands.size(); ++i) {
        sim::TurnEntry entry;
        entry.command = commands[i];
        entry.seq = static_cast<std::uint32_t>(i);
        auto encoded = sim::encode_turn_entry(entry);
        if (!encoded.ok()) {
            out.error = encoded.error();
            out.bytes.clear();
            return out;
        }
        const std::vector<std::uint8_t>& piece = encoded.value();
        out.bytes.insert(out.bytes.end(), piece.begin(), piece.end());
    }
    return out;
}

struct Prepared {
    std::shared_ptr<const sim::TypeRegistry> types;
    std::vector<std::uint8_t> save;
    std::uint64_t source_hash = 0;
    std::uint64_t start_tick = 0;
    std::uint64_t age_tick = 0;
    std::uint64_t age_advances = 0;
    std::uint64_t io_us = 0;
    std::uint64_t registry_us = 0;
    std::uint64_t templates_us = 0;
    std::uint64_t parse_us = 0;
    std::uint64_t create_age_us = 0;
    std::uint64_t save_generation_us = 0;
    int file_io = 0;
};

struct LoadOutcome {
    std::optional<sim::World> world;
    std::string error;
};

LoadOutcome load_save(const std::vector<std::uint8_t>& bytes,
                      const std::shared_ptr<const sim::TypeRegistry>& types) {
    LoadOutcome out;
    auto loaded = sim::World::load(bytes, types, {});
    if (!loaded.ok()) {
        out.error = loaded.error();
        return out;
    }
    out.world = std::move(loaded).value();
    return out;
}

int prepare_join(const std::string& path, std::uint64_t ticks, Prepared& out) {
    sim::ScenarioSpec spec;
    if (path == "synthetic") {
        out.file_io = 0;
        out.io_us = 0;
        out.registry_us = time_call_us([&] { out.types = sim::TypeRegistry::empty(); });
        out.templates_us = 0;
        out.parse_us = time_call_us([&] { spec = sim::synthetic::two_island_scenario(); });
    } else {
        out.file_io = 1;
        std::vector<std::uint8_t> buf;
        bool opened = false;
        out.io_us = time_call_us([&] {
            std::ifstream in(path, std::ios::binary);
            opened = static_cast<bool>(in);
            if (opened) {
                buf.assign(std::istreambuf_iterator<char>(in), {});
            }
        });
        if (!opened) {
            std::cerr << "cannot read " << path << "\n";
            return 1;
        }
        out.registry_us = time_call_us([&] { out.types = scenario_registry(); });
        anno::sim_load::IslandTemplates templates;
        out.templates_us = time_call_us([&] { templates = scenario_templates(); });
        const sim::SimConfig load_cfg;
        bool parsed = false;
        std::string parse_error;
        out.parse_us = time_call_us([&] {
            auto resolved = anno::sim_load::load_scenario_with_context(
                buf, path, std::getenv("ANNO1503_GAME_DIR") ? std::getenv("ANNO1503_GAME_DIR") : "",
                templates, *out.types, load_cfg, {});
            if (!resolved) {
                parse_error = resolved.error();
                return;
            }
            spec = std::move(resolved.value().loaded.spec);
            parsed = true;
        });
        if (!parsed) {
            return fail_join("refused: " + parse_error);
        }
    }
    const sim::SimConfig cfg;
    const ThreadExecutor ex;
    std::optional<sim::World> created;
    std::string create_error;
    out.create_age_us = time_call_us([&] {
        auto made = sim::World::create(spec, out.types, cfg, {}, {}, ex);
        if (!made) {
            create_error = made.error();
            return;
        }
        sim::World world = std::move(made).value();
        out.start_tick = world.clock().tick();
        const std::uint64_t target = out.start_tick + ticks;
        while (world.clock().tick() < target) {
            world.advance(kAgeStepMs);
            ++out.age_advances;
        }
        out.age_tick = world.clock().tick();
        created = std::move(world);
    });
    if (!created) {
        return fail_join("create refused: " + create_error);
    }
    out.save_generation_us = time_call_us([&] { out.save = created->save(); });
    out.source_hash = created->state_hash();
    return 0;
}

struct ApplyTally {
    std::uint64_t accepted = 0;
    std::uint64_t rejected = 0;
    std::uint64_t speed_ok = 0;
    std::uint64_t speed_bad = 0;
};

void tally_apply(sim::World& world, const sim::Command& command, ApplyTally& tally) {
    const sim::ApplyResult result = world.apply(command);
    if (!result.ok()) {
        ++tally.rejected;
        return;
    }
    ++tally.accepted;
    if (const auto* speed = std::get_if<sim::SetSpeedCmd>(&command.body)) {
        if (world.settings().speed_percent == speed->percent) {
            ++tally.speed_ok;
        } else {
            ++tally.speed_bad;
        }
    }
}

void advance_turn_steps(sim::World& world) {
    for (std::uint32_t step = 0; step < kMpSteps; ++step) {
        world.advance(kMpStepMs);
    }
}

void run_script_turn(sim::World& world, const std::vector<sim::Command>& commands,
                     std::uint64_t index) {
    sim::Turn turn;
    turn.index = index;
    turn.step_ms = kMpStepMs;
    turn.commands = commands;
    sim::run_turn(world, nullptr, turn, kMpSteps);
}

struct WorkloadResult {
    std::string name;
    UsecStats times;
    UsecStats payload;
    std::uint64_t samples = 0;
    std::uint64_t duration_us = 0;
    std::uint64_t commands_per_turn = 0;
    std::uint64_t container_capacity = 0;
    std::uint64_t accepted = 0;
    std::uint64_t rejected = 0;
    std::uint64_t speed_ok = 0;
    std::uint64_t speed_bad = 0;
    int over_cap = 0;
    std::string error;
};

std::vector<std::vector<sim::Command>> script_turns(const std::string& name, std::uint64_t catchup,
                                                    std::string& error) {
    std::vector<std::vector<sim::Command>> turns;
    if (name == "empty") {
        turns.assign(static_cast<std::size_t>(catchup), {});
        return turns;
    }
    if (name == "scripted") {
        turns.reserve(static_cast<std::size_t>(catchup));
        for (std::uint64_t i = 0; i < catchup; ++i) {
            turns.push_back({speed_command(scripted_percent(i))});
        }
        return turns;
    }
    // One synthetic turn whose encoded TurnEntry stream is past the ADR cap.
    // The count is however many records the wire needs. It is not a play session.
    std::vector<sim::Command> burst;
    for (;;) {
        const std::uint32_t percent = (burst.size() % 2 == 0) ? 50U : 100U;
        std::vector<sim::Command> trial = burst;
        trial.push_back(speed_command(percent));
        EncodedTurn encoded = encode_commands(trial);
        if (!encoded.error.empty()) {
            error = encoded.error;
            return {};
        }
        burst.push_back(speed_command(percent));
        if (encoded.bytes.size() > kAdrPayloadMax) {
            break;
        }
        // A record that encodes to nothing would not move the size. Stop rather
        // than loop. The SetSpeed record is longer than the cap long before this.
        if (burst.size() > 10000) {
            error = "burst did not pass the payload cap";
            return {};
        }
    }
    turns.push_back(std::move(burst));
    return turns;
}

int check_script(const Prepared& prepared, const std::vector<std::vector<sim::Command>>& turns,
                 ApplyTally& tally) {
    LoadOutcome via_run = load_save(prepared.save, prepared.types);
    if (!via_run.world) {
        return fail_join("reference load: " + via_run.error);
    }
    for (std::size_t i = 0; i < turns.size(); ++i) {
        run_script_turn(*via_run.world, turns[i], static_cast<std::uint64_t>(i));
    }
    const std::uint64_t run_hash = via_run.world->state_hash();
    via_run.world.reset();

    LoadOutcome via_apply = load_save(prepared.save, prepared.types);
    if (!via_apply.world) {
        return fail_join("apply reference load: " + via_apply.error);
    }
    for (const std::vector<sim::Command>& turn : turns) {
        for (const sim::Command& command : turn) {
            tally_apply(*via_apply.world, command, tally);
        }
        advance_turn_steps(*via_apply.world);
    }
    const std::uint64_t apply_hash = via_apply.world->state_hash();
    if (apply_hash != run_hash) {
        return fail_join("run_turn hash " + hex64(run_hash) + " differs from checked apply " +
                         hex64(apply_hash));
    }
    return 0;
}

int measure_replay(const Prepared& prepared, const std::string& name, std::uint64_t catchup,
                   std::uint64_t warmup, std::uint64_t reps, WorkloadResult& out) {
    out.name = name;
    std::string script_error;
    const std::uint64_t turn_count = name == "burst" ? 1 : catchup;
    const std::vector<std::vector<sim::Command>> turns =
        script_turns(name, turn_count, script_error);
    if (!script_error.empty()) {
        return fail_join(script_error);
    }
    if (turns.empty()) {
        return fail_join("workload " + name + " has no turns");
    }
    std::vector<std::uint64_t> sizes;
    sizes.reserve(turns.size());
    for (const std::vector<sim::Command>& turn : turns) {
        EncodedTurn encoded = encode_commands(turn);
        if (!encoded.error.empty()) {
            return fail_join(encoded.error);
        }
        sizes.push_back(static_cast<std::uint64_t>(encoded.bytes.size()));
        if (encoded.bytes.capacity() > out.container_capacity) {
            out.container_capacity = static_cast<std::uint64_t>(encoded.bytes.capacity());
        }
    }
    out.payload = usec_stats(std::move(sizes));
    out.commands_per_turn = static_cast<std::uint64_t>(turns.front().size());
    out.over_cap = out.payload.max > kAdrPayloadMax ? 1 : 0;

    ApplyTally tally;
    if (const int failed = check_script(prepared, turns, tally)) {
        return failed;
    }
    out.accepted = tally.accepted;
    out.rejected = tally.rejected;
    out.speed_ok = tally.speed_ok;
    out.speed_bad = tally.speed_bad;
    if (tally.rejected != 0 || tally.speed_bad != 0) {
        return fail_join(name + " commands rejected=" + std::to_string(tally.rejected) +
                         " speed_bad=" + std::to_string(tally.speed_bad));
    }
    if (name != "empty" && tally.accepted == 0) {
        return fail_join(name + " accepted no commands");
    }

    LoadOutcome reference = load_save(prepared.save, prepared.types);
    if (!reference.world) {
        return fail_join("replay reference load: " + reference.error);
    }
    for (std::size_t i = 0; i < turns.size(); ++i) {
        run_script_turn(*reference.world, turns[i], static_cast<std::uint64_t>(i));
    }
    const std::uint64_t reference_hash = reference.world->state_hash();
    reference.world.reset();

    std::vector<std::uint64_t> samples;
    samples.reserve(static_cast<std::size_t>(reps * turns.size()));
    for (std::uint64_t rep = 0; rep < warmup + reps; ++rep) {
        const bool keep = rep >= warmup;
        LoadOutcome loaded = load_save(prepared.save, prepared.types);
        if (!loaded.world) {
            return fail_join("replay load: " + loaded.error);
        }
        for (std::size_t i = 0; i < turns.size(); ++i) {
            const std::uint64_t us = time_call_us(
                [&] { run_script_turn(*loaded.world, turns[i], static_cast<std::uint64_t>(i)); });
            if (keep) {
                samples.push_back(us);
            }
        }
        // The hash is outside the timer. A mismatch drops every sample.
        if (loaded.world->state_hash() != reference_hash) {
            return fail_join(name + " replay hash mismatch expected " + hex64(reference_hash) +
                             " got " + hex64(loaded.world->state_hash()));
        }
    }
    out.samples = static_cast<std::uint64_t>(samples.size());
    out.duration_us = 0;
    for (const std::uint64_t us : samples) {
        out.duration_us += us;
    }
    out.times = usec_stats(std::move(samples));
    return 0;
}

void print_span(const char* label, const UsecStats& stats) {
    std::cout << label << " min=" << stats.min << " median=" << stats.median << " p95=" << stats.p95
              << " max=" << stats.max;
}

std::uint64_t per_s_from_sum(std::uint64_t samples, std::uint64_t duration_us) {
    if (duration_us == 0) {
        return 0;
    }
    return samples * 1000000ULL / duration_us;
}

int cmd_join(const std::string& path, std::uint64_t ticks, std::uint64_t warmup, std::uint64_t reps,
             std::uint64_t catchup, std::uint64_t replay_reps) {
    Prepared prepared;
    if (const int failed = prepare_join(path, ticks, prepared)) {
        return failed;
    }
    LoadOutcome checked = load_save(prepared.save, prepared.types);
    if (!checked.world) {
        return fail_join("load: " + checked.error);
    }
    if (checked.world->state_hash() != prepared.source_hash) {
        return fail_join("load hash mismatch expected " + hex64(prepared.source_hash) + " got " +
                         hex64(checked.world->state_hash()));
    }
    checked.world.reset();
    std::vector<std::uint64_t> load_samples;
    load_samples.reserve(static_cast<std::size_t>(reps));
    for (std::uint64_t rep = 0; rep < warmup + reps; ++rep) {
        LoadOutcome loaded;
        const std::uint64_t us =
            time_call_us([&] { loaded = load_save(prepared.save, prepared.types); });
        if (!loaded.world) {
            return fail_join("load: " + loaded.error);
        }
        // Hash after the timer. One mismatch invalidates the series.
        if (loaded.world->state_hash() != prepared.source_hash) {
            return fail_join("load hash mismatch expected " + hex64(prepared.source_hash) +
                             " got " + hex64(loaded.world->state_hash()));
        }
        if (rep >= warmup) {
            load_samples.push_back(us);
        }
    }
    const UsecStats load_times = usec_stats(std::move(load_samples));

    WorkloadResult empty;
    WorkloadResult scripted;
    WorkloadResult burst;
    if (const int failed = measure_replay(prepared, "empty", catchup, warmup, replay_reps, empty)) {
        return failed;
    }
    if (const int failed =
            measure_replay(prepared, "scripted", catchup, warmup, replay_reps, scripted)) {
        return failed;
    }
    if (const int failed = measure_replay(prepared, "burst", catchup, warmup, replay_reps, burst)) {
        return failed;
    }

    const unsigned threads = std::thread::hardware_concurrency();
    const std::uint32_t ticks_per_turn = (kMpStepMs * kMpSteps) / kTickGameMs;
    std::cout << "join validation=ok path=" << path << "\n";
    std::cout << "join age_tick=" << prepared.age_tick << " start_tick=" << prepared.start_tick
              << " ticks_advanced=" << (prepared.age_tick - prepared.start_tick)
              << " state_version=" << sim::kStateHashVersion
              << " save_version=" << sim::kSaveVersion
              << " wire_version=" << sim::kCommandWireVersion << "\n";
    std::cout << "join build compiler=" << compiler_name()
#if defined(_MSC_VER)
              << " msvc_ver=" << _MSC_VER
#endif
              << " ndebug="
#if defined(NDEBUG)
              << "1"
#else
              << "0"
#endif
              << " threads=" << threads
              << " create_executor=threads load_executor=none clock=steady_clock"
              << " timing_includes_hash=0\n";
    std::cout << "join phases samples=1 file_io=" << prepared.file_io << " io_us=" << prepared.io_us
              << " registry_us=" << prepared.registry_us
              << " templates_us=" << prepared.templates_us << " parse_us=" << prepared.parse_us
              << " create_age_us=" << prepared.create_age_us
              << " save_generation_us=" << prepared.save_generation_us
              << " save_bytes=" << prepared.save.size() << "\n";
    std::cout << "join load warmup=" << warmup << " reps=" << reps << " ";
    print_span("load_us", load_times);
    std::cout << " load_ms_ceil_median=" << ceil_ms(load_times.median) << "\n";
    std::cout << "join mapping tick_game_ms=" << kTickGameMs
              << " age_method=advance age_step_ms=" << kAgeStepMs
              << " age_advances=" << prepared.age_advances
              << " replay_method=run_turn step_ms=" << kMpStepMs << " steps=" << kMpSteps
              << " ticks_per_turn=" << ticks_per_turn << "\n";

    const WorkloadResult* rows[] = {&empty, &scripted, &burst};
    std::uint64_t rejected = 0;
    std::uint64_t speed_bad = 0;
    for (const WorkloadResult* row : rows) {
        rejected += row->rejected;
        speed_bad += row->speed_bad;
        std::cout << "join replay workload=" << row->name << " warmup=" << warmup
                  << " reps=" << replay_reps << " turns=" << (row->name == "burst" ? 1 : catchup)
                  << " samples=" << row->samples << " ";
        print_span("run_turn_us", row->times);
        std::cout << " duration_us=" << row->duration_us
                  << " throughput_turns_per_s_floor_median=" << floor_per_s(row->times.median)
                  << " throughput_turns_per_s_from_sum="
                  << per_s_from_sum(row->samples, row->duration_us)
                  << " commands_per_turn=" << row->commands_per_turn
                  << " commands_accepted=" << row->accepted
                  << " commands_rejected=" << row->rejected << " speed_ok=" << row->speed_ok
                  << " speed_bad=" << row->speed_bad << "\n";
        std::cout << "join encoded workload=" << row->name << " ";
        print_span("payload_bytes", row->payload);
        std::cout << " commands_per_turn=" << row->commands_per_turn
                  << " container_capacity_bytes=" << row->container_capacity
                  << " adr_header_bytes=" << kAdrHeaderBytes
                  << " adr_ipv4_udp_bytes=" << kAdrIpv4UdpBytes
                  << " adr_empty_payload_bytes=" << kAdrEmptyPayloadBytes
                  << " adr_empty_datagram_bytes="
                  << (kAdrHeaderBytes + kAdrEmptyPayloadBytes + kAdrIpv4UdpBytes)
                  << " packet_overhead=adr_proposal not_a_packet=1 cap_payload_max="
                  << kAdrPayloadMax << " over_cap=" << row->over_cap << "\n";
    }
    std::cout << "join_ok validation=ok replay_method=run_turn age_method=advance"
              << " ticks_per_turn=" << ticks_per_turn << " commands_rejected=" << rejected
              << " speed_bad=" << speed_bad << " burst_over_cap=" << burst.over_cap
              << " empty_payload_bytes=" << empty.payload.max
              << " scripted_commands=" << scripted.commands_per_turn
              << " state_version=" << sim::kStateHashVersion
              << " save_bytes=" << prepared.save.size() << "\n";
    return 0;
}

// ---- ai-playthrough: headless 60-min+ Early & Mid-Late AI & Active-Human Simulation ----
struct AiPlaythroughOpts {
    std::string game_dir;
    std::string scenario_path;
    std::string load_save;
    std::string save_out;
    std::string out_prefix = "ai_sim";
    std::uint64_t minutes = 60;
    std::uint32_t step_ms = 50;
    std::uint32_t seed = 1503;
    std::uint32_t phase = 0; // EndlessGenParams::rng_offset: same map, other random draws
    std::uint8_t ai_mode = 0; // ExtensionContext::ai_rules: 0 as in the original, 1 improved
    bool ai_subsidy = true; // ExtensionContext::ai_rules.subsidy (effective when ai_mode == 1)
    std::uint32_t players = 4;
    sim::GenPirates pirates = sim::GenPirates::Mild;
    bool human_active = true;
    bool all_ai = false; // --all-ai: ep.human_count = 0 so every seat 1..N is an active AI
    bool human_cheats = false;
    bool ai_boom = false; // stress saves: every player topped up each minute
    bool hash_every_minute = false; // print the state hash at each game minute
    sim::GenMapSize map_size = sim::GenMapSize::Medium;
    sim::GenIslandSize island_size = sim::GenIslandSize::Medium;
};

struct HumanBot {
    std::uint64_t last_action_tick = 0;

    static std::optional<sim::TileXY> find_dock(const sim::World& w, const sim::Island& isl,
                                                const sim::City& city, const sim::Building& wh,
                                                const sim::BuildingType& wht,
                                                const sim::WorldTileSource& wts) {
        const auto [fw, fh] = sim::footprint(wht, wh.rotation);
        const auto& half = w.rules().cargo.dock_half_widths;
        const int rad = static_cast<int>(half.size()) + 1;
        std::optional<sim::TileXY> best;
        int best_nbrs = -1;
        for (int wy = wh.y - rad; wy <= wh.y + static_cast<int>(fh) + rad; ++wy) {
            for (int wx = wh.x - rad; wx <= wh.x + static_cast<int>(fw) + rad; ++wx) {
                if (!wts.tile_is_water(wx, wy)) {
                    continue;
                }
                if (!sim::ShipCargo::footprint_in_range(wx, wy, wh.x, wh.y, fw, fh,
                                                        w.rules().cargo)) {
                    continue;
                }
                bool outline_ok = false;
                for (std::size_t k = 0; k < half.size() && !outline_ok; ++k) {
                    const int wk = static_cast<int>(half[k]);
                    const int kk = static_cast<int>(k);
                    const int xs[4] = {wx - wk, wx + wk, wx - wk, wx + wk};
                    const int ys[4] = {wy - kk, wy - kk, wy + kk, wy + kk};
                    for (int i = 0; i < 4; ++i) {
                        const sim::Slot s = isl.tile_index(xs[i], ys[i]);
                        if (s != sim::kNoSlot && isl.tiles.owner(s) == city.number.v) {
                            outline_ok = true;
                            break;
                        }
                    }
                }
                if (!outline_ok) {
                    continue;
                }
                int nbrs = 0;
                for (int dy = -2; dy <= 2; ++dy) {
                    for (int dx = -2; dx <= 2; ++dx) {
                        if (wts.tile_is_water(wx + dx, wy + dy)) {
                            ++nbrs;
                        }
                    }
                }
                if (nbrs > best_nbrs && nbrs >= 6) {
                    best_nbrs = nbrs;
                    best = sim::TileXY{wx, wy};
                }
            }
        }
        return best;
    }

    static bool try_place(sim::World& w, sim::PlayerId pid, sim::CityRef cref, std::uint32_t tid,
                          sim::TileXY center, int max_rad, bool multi_rot) {
        const auto* bt = w.types().find(sim::TypeId{tid});
        if (bt == nullptr || !w.construction_eligibility(pid, sim::TypeId{tid}).allowed()) {
            return false;
        }
        const auto& isl = *w.islands()[cref.island.v];
        const auto* city = isl.city(cref.city);
        const auto* pl = w.players().find(pid);
        if (city == nullptr || pl == nullptr) {
            return false;
        }
        if (!pl->free_build) {
            if (pl->money < static_cast<std::int64_t>(bt->cost_gold) + 200) {
                return false;
            }
            for (const auto& ce : bt->cost_goods) {
                if (ce.goods >= city->stock.stock.size() ||
                    city->stock.stock[ce.goods] < ce.amount_88) {
                    return false;
                }
            }
        }
        const bool is_coastal = (tid == 1020u || tid == 1021u || tid == 810u || tid == 821u);
        const bool is_mine =
            (tid == 1201u || tid == 1203u || tid == 1205u || tid == 1208u);
        if (is_coastal || is_mine) {
            const auto ir = isl.rect();
            const std::uint32_t max_side = std::max(bt->width, bt->height);
            for (std::uint32_t ly = 1; ly + max_side < ir.h; ++ly) {
                for (std::uint32_t lx = 1; lx + max_side < ir.w; ++lx) {
                    const int wx = ir.x0 + static_cast<int>(lx);
                    const int wy = ir.y0 + static_cast<int>(ly);
                    const int ox_hi = static_cast<int>(max_side) - 1;
                    bool any_owned = false;
                    for (const auto [cx, cy] : std::array<std::pair<int, int>, 4>{
                             {{wx, wy}, {wx + ox_hi, wy}, {wx, wy + ox_hi}, {wx + ox_hi, wy + ox_hi}}}) {
                        const sim::Slot cs = isl.tile_index(cx, cy);
                        if (cs != sim::kNoSlot && isl.tiles.owner(cs) == cref.city.v) {
                            any_owned = true;
                            break;
                        }
                    }
                    if (!any_owned) continue;
                    for (std::uint8_t rot = 0; rot < 4u; ++rot) {
                        const sim::PlacementWire pw{sim::TypeId{tid}, wx, wy, rot};
                        if (w.check_build_record(cref, pw) != sim::Reject::None) continue;
                        sim::BuildCmd bc;
                        bc.city = cref;
                        bc.placements.push_back(pw);
                        if (w.apply(sim::Command{pid, bc}).ok()) {
                            return true;
                        }
                    }
                }
            }
            return false;
        }
        const int step =
            ((tid >= 1310u && tid <= 1380u) || tid == 1001u || tid == 1023u || tid == 1030u) ? 1
                                                                                              : 2;
        const std::uint8_t rmax = multi_rot ? 4u : 1u;
        for (int rad = 0; rad <= max_rad; rad += step) {
            for (int dy = -rad; dy <= rad; dy += step) {
                for (int dx = -rad; dx <= rad; dx += step) {
                    if (rad > 0 && std::abs(dx) != rad && std::abs(dy) != rad) {
                        continue;
                    }
                    const int wx = center.x + dx;
                    const int wy = center.y + dy;
                    const sim::Slot s = isl.tile_index(wx, wy);
                    if (s == sim::kNoSlot || isl.tiles.owner(s) != cref.city.v) {
                        continue;
                    }
                    for (std::uint8_t rot = 0; rot < rmax; ++rot) {
                        const sim::PlacementWire pw{sim::TypeId{tid}, wx, wy, rot};
                        if (w.check_build_record(cref, pw) != sim::Reject::None) {
                            continue;
                        }
                        sim::BuildCmd bc;
                        bc.city = cref;
                        bc.placements.push_back(pw);
                        if (w.apply(sim::Command{pid, bc}).ok()) {
                            return true;
                        }
                    }
                }
            }
        }
        return false;
    }

    static bool island_grows_crop(const sim::Island& isl, const sim::TypeRegistry& types,
                                  std::uint32_t crop_tile_id, sim::GoodsId crop_good) {
        const sim::BuildingType* ripe = types.find(sim::TypeId{crop_tile_id + 1u});
        if (ripe == nullptr) {
            ripe = types.find(sim::TypeId{crop_tile_id});
        }
        if (ripe != nullptr && ripe->head_raw.size() > 0x13u && ripe->head_raw[0x13] != 0u) {
            if (isl.climate >= 8u || (ripe->head_raw[0x13] & (1u << isl.climate)) == 0u) {
                return false;
            }
        }
        if (isl.crops.empty()) {
            return true;
        }
        return std::binary_search(isl.crops.begin(), isl.crops.end(), crop_good);
    }

    static bool plant_crops_for_farm(sim::World& w, sim::PlayerId pid, sim::CityRef cref,
                                     const sim::Island& isl, const sim::City& city,
                                     std::uint32_t farm_type, std::uint32_t crop_type,
                                     std::uint32_t min_crops) {
        for (const auto& list : city.index.lists) {
            for (const auto& bsl : list.slots) {
                if (!bsl.has_value() || bsl->type.v != farm_type) {
                    continue;
                }
                std::uint32_t have = 0;
                for (int dy = -3; dy <= 3; ++dy) {
                    for (int dx = -3; dx <= 3; ++dx) {
                        const sim::Slot s = isl.tile_index(bsl->x + 1 + dx, bsl->y + 1 + dy);
                        if (s != sim::kNoSlot) {
                            const std::uint32_t obj = isl.tiles.object(s);
                            if (obj >= crop_type && obj < crop_type + 4u) {
                                ++have;
                            }
                        }
                    }
                }
                if (have >= min_crops) {
                    continue;
                }
                sim::BuildCmd bc;
                bc.city = cref;
                for (int dy = -3; dy <= 3 && bc.placements.size() < 4u; ++dy) {
                    for (int dx = -3; dx <= 3 && bc.placements.size() < 4u; ++dx) {
                        const int wx = bsl->x + 1 + dx;
                        const int wy = bsl->y + 1 + dy;
                        const sim::Slot s = isl.tile_index(wx, wy);
                        if (s == sim::kNoSlot) {
                            continue;
                        }
                        const std::uint32_t cur = isl.tiles.object(s);
                        if (cur >= crop_type && cur < crop_type + 4u) {
                            continue;
                        }
                        if (const auto* cbt = cur ? w.types().find(sim::TypeId{cur}) : nullptr;
                            cbt != nullptr &&
                            (sim::is_land_road(*cbt) || sim::is_road_family(*cbt))) {
                            continue;
                        }
                        const sim::PlacementWire pw{sim::TypeId{crop_type}, wx, wy, 0u};
                        if (w.check_build_record(cref, pw) == sim::Reject::None) {
                            bc.placements.push_back(pw);
                        }
                    }
                }
                if (!bc.placements.empty() && w.apply(sim::Command{pid, bc}).ok()) {
                    return true;
                }
            }
        }
        return false;
    }

    static bool connect_roads_for_city(sim::World& w, sim::PlayerId pid, sim::CityRef cref,
                                       const sim::Island& isl, const sim::City& city,
                                       const sim::Building& kontor, std::int64_t money) {
        if (money < 250) {
            return false;
        }
        const auto vgrid = sim::VertexGrid::of(isl);
        const auto r = isl.rect();
        const int iw = static_cast<int>(r.w), ih = static_cast<int>(r.h);
        const std::size_t n = static_cast<std::size_t>(iw) * static_cast<std::size_t>(ih);
        auto is_road = [&](int wx, int wy) {
            const sim::Slot s = isl.tile_index(wx, wy);
            if (s == sim::kNoSlot) return false;
            const std::uint32_t o = isl.tiles.object(s);
            const auto* bt = o != 0u ? w.types().find(sim::TypeId{o}) : nullptr;
            return bt != nullptr && (sim::is_land_road(*bt) || sim::is_road_family(*bt) ||
                                     (bt->flags_word & sim::kRoadFlag) != 0u);
        };
        auto lidx = [&](int wx, int wy) -> int {
            const int lx = wx - r.x0, ly = wy - r.y0;
            return (lx >= 0 && ly >= 0 && lx < iw && ly < ih) ? (ly * iw + lx) : -1;
        };
        std::vector<std::uint8_t> conn(n, 0u);
        std::vector<int> q;
        auto add_perim = [&](const sim::Building& b, std::vector<sim::TileXY>& out_p) {
            const auto* bt = w.types().find(b.type);
            const auto [fw, fh] = bt ? sim::footprint(*bt, b.rotation)
                                     : std::pair<std::uint32_t, std::uint32_t>{1u, 1u};
            for (int ox = 0; ox < static_cast<int>(fw); ++ox) {
                out_p.push_back({b.x + ox, b.y - 1});
                out_p.push_back({b.x + ox, b.y + static_cast<int>(fh)});
            }
            for (int oy = 0; oy < static_cast<int>(fh); ++oy) {
                out_p.push_back({b.x - 1, b.y + oy});
                out_p.push_back({b.x + static_cast<int>(fw), b.y + oy});
            }
        };
        std::vector<sim::TileXY> kp;
        add_perim(kontor, kp);
        for (const auto& p : kp) {
            const int li = lidx(p.x, p.y);
            if (li >= 0 && is_road(p.x, p.y) && !conn[li]) {
                conn[li] = 1u;
                q.push_back(li);
            }
        }
        static constexpr int kDx[4] = {1, -1, 0, 0}, kDy[4] = {0, 0, 1, -1};
        for (std::size_t qi = 0; qi < q.size(); ++qi) {
            const int cx = r.x0 + q[qi] % iw, cy = r.y0 + q[qi] / iw;
            for (int d = 0; d < 4; ++d) {
                const int nx = cx + kDx[d], ny = cy + kDy[d], nl = lidx(nx, ny);
                if (nl >= 0 && !conn[nl] && is_road(nx, ny)) {
                    conn[nl] = 1u;
                    q.push_back(nl);
                }
            }
        }
        std::vector<const sim::Building*> unconn;
        for (const auto& list : city.index.lists) {
            for (const auto& bsl : list.slots) {
                if (!bsl.has_value() || bsl->id == kontor.id) continue;
                std::vector<sim::TileXY> bp;
                add_perim(*bsl, bp);
                bool ok = false;
                for (const auto& p : bp) {
                    const int li = lidx(p.x, p.y);
                    if (li >= 0 && conn[li]) { ok = true; break; }
                }
                if (!ok) unconn.push_back(&*bsl);
            }
        }
        if (unconn.empty()) {
            return false;
        }
        std::vector<int> par(n, -2), bfs;
        auto passable = [&](int wx, int wy) {
            if (is_road(wx, wy)) return true;
            if (vgrid.ok()) {
                const auto h0 = vgrid.at(wx, wy), h1 = vgrid.at(wx + 1, wy),
                           h2 = vgrid.at(wx, wy + 1), h3 = vgrid.at(wx + 1, wy + 1);
                if (!h0 || !h1 || !h2 || !h3 || *h0 < 32u || *h0 != *h1 || *h0 != *h2 ||
                    *h0 != *h3) return false;
            }
            return w.check_build_record(
                       cref, sim::PlacementWire{sim::TypeId{2520u}, wx, wy, 0u}) ==
                   sim::Reject::None;
        };
        for (const int li : q) { par[li] = -1; bfs.push_back(li); }
        for (const auto& p : kp) {
            const int li = lidx(p.x, p.y);
            if (li >= 0 && par[li] == -2 && passable(p.x, p.y)) {
                par[li] = -1;
                bfs.push_back(li);
            }
        }
        for (std::size_t bi = 0; bi < bfs.size() && bfs.size() < 2400u; ++bi) {
            const int cx = r.x0 + bfs[bi] % iw, cy = r.y0 + bfs[bi] / iw;
            for (int d = 0; d < 4; ++d) {
                const int nx = cx + kDx[d], ny = cy + kDy[d], nl = lidx(nx, ny);
                if (nl >= 0 && par[nl] == -2 && passable(nx, ny)) {
                    par[nl] = bfs[bi];
                    bfs.push_back(nl);
                }
            }
        }
        for (const sim::Building* b : unconn) {
            std::vector<sim::TileXY> bp;
            add_perim(*b, bp);
            int goal = -1;
            for (const auto& p : bp) {
                const int li = lidx(p.x, p.y);
                if (li >= 0 && par[li] != -2) { goal = li; break; }
            }
            if (goal < 0) continue;
            std::vector<sim::TileXY> rev;
            for (int cur = goal; cur >= 0; cur = par[cur]) {
                rev.push_back({r.x0 + cur % iw, r.y0 + cur / iw});
                if (par[cur] == -1 || rev.size() > 56u) break;
            }
            std::reverse(rev.begin(), rev.end());
            int placed = 0;
            for (const auto& t : rev) {
                if (is_road(t.x, t.y)) continue;
                sim::BuildCmd bc;
                bc.city = cref;
                bc.placements.push_back(sim::PlacementWire{sim::TypeId{2520u}, t.x, t.y, 0u});
                if (w.apply(sim::Command{pid, bc}).ok()) {
                    if (++placed >= 6) break;
                } else {
                    break;
                }
            }
            if (placed > 0) return true;
        }
        return false;
    }

    void step(sim::World& w, sim::PlayerId pid) {
        if (w.clock().tick() < last_action_tick + 1200u) {
            return;
        }
        last_action_tick = w.clock().tick();
        const sim::Player* pl = w.players().find(pid);
        if (pl == nullptr || pl->state != sim::PlayerState::Alive) {
            return;
        }
        const sim::WorldTileSource wts(w, sim::ship_route_terrain_options());

        // Locate ALL human cities (Capital + up to 2 specialized climate Colonies) and ALL human ships
        struct OwnedCity {
            sim::CityRef ref;
            const sim::City* city = nullptr;
            const sim::Island* isl = nullptr;
            const sim::Building* kontor = nullptr;
        };
        std::vector<OwnedCity> my_cities;
        for (std::uint32_t i = 0; i < w.islands().size(); ++i) {
            if (!w.islands()[i].has_value()) {
                continue;
            }
            for (const auto& c : w.islands()[i]->cities) {
                if (c.has_value() && c->owner == pid) {
                    OwnedCity oc;
                    oc.ref = sim::CityRef{sim::IslandId{i}, c->number};
                    oc.city = &*c;
                    oc.isl = &*w.islands()[i];
                    for (const auto& list : c->index.lists) {
                        for (const auto& sl : list.slots) {
                            if (sl.has_value() &&
                                (sl->type.v == 1302u || sl->type.v == 1304u || sl->type.v == 1306u)) {
                                oc.kontor = &*sl;
                                break;
                            }
                        }
                        if (oc.kontor != nullptr) break;
                    }
                    my_cities.push_back(oc);
                }
            }
        }
        std::vector<const sim::Figure*> my_ships;
        for (const auto& sl : w.figures().list.slots) {
            if (sl.has_value() && !sl->expiry_stamp.has_value() && sl->nav.has_value() &&
                sl->owner == pid) {
                my_ships.push_back(&*sl);
            }
        }
        const sim::Figure* ship = my_ships.empty() ? nullptr : my_ships.front();
        const std::optional<sim::CityRef> cref =
            my_cities.empty() ? std::nullopt : std::optional<sim::CityRef>(my_cities[0].ref);
        const sim::City* city = my_cities.empty() ? nullptr : my_cities[0].city;
        const sim::Island* isl = my_cities.empty() ? nullptr : my_cities[0].isl;

        // Step 1: Sail to best temperate unsettled island & found Kontor!
        if (!cref && ship != nullptr) {
            const sim::BuildingType* ktype = w.types().find(sim::TypeId{1302u});
            if (ktype == nullptr) {
                return;
            }
            const sim::Island* best_i = nullptr;
            std::int64_t best_sc = std::numeric_limits<std::int64_t>::min();
            for (const auto& oi : w.islands()) {
                if (!oi.has_value() || !oi->terrain || oi->locked()) {
                    continue;
                }
                const auto r = oi->rect();
                if (r.w < 48u || r.h < 48u) {
                    continue;
                }
                bool taken = false;
                for (const auto& c : oi->cities) {
                    if (c.has_value()) {
                        taken = true;
                        break;
                    }
                }
                if (taken) {
                    continue;
                }
                std::int64_t sc = (oi->climate == 2u || oi->climate == 3u) ? 1000 : 0;
                const std::int64_t dist =
                    std::abs(r.x0 + static_cast<int>(r.w / 2) - (ship->pos.x >> 8)) +
                    std::abs(r.y0 + static_cast<int>(r.h / 2) - (ship->pos.y >> 8));
                sc -= dist * 3;
                if (sc > best_sc) {
                    best_sc = sc;
                    best_i = &*oi;
                }
            }
            if (best_i == nullptr) {
                return;
            }
            const auto vgrid = sim::VertexGrid::of(*best_i);
            const auto r = best_i->rect();
            for (std::uint32_t ly = 2; ly + 4 < r.h; ly += 2) {
                for (std::uint32_t lx = 2; lx + 4 < r.w; lx += 2) {
                    const int wx = r.x0 + static_cast<int>(lx);
                    const int wy = r.y0 + static_cast<int>(ly);
                    const auto vh = vgrid.at(wx, wy);
                    if (!vh || *vh < 8u || *vh > 48u) {
                        continue;
                    }
                    for (std::uint8_t rot = 0; rot < 4u; ++rot) {
                        const auto [fw, fh] = sim::footprint(*ktype, rot);
                        const auto orig = sim::site::centred_origin(wx, wy, fw, fh);
                        if (!sim::site::footprint_inside(best_i->tiles, orig, fw, fh) ||
                            sim::site::footprint_ownership(best_i->tiles, w.config().neutral_owner,
                                                           orig, fw, fh) !=
                                sim::site::Ownership::AllNeutral ||
                            sim::site::footprint_occupancy(best_i->tiles, w.types(), *ktype, orig,
                                                           fw, fh) != sim::site::Compat::Compatible ||
                            sim::site::coast_height_check(vgrid, *ktype, rot, orig).result !=
                                sim::site::TerrainResult::Accepted) {
                            continue;
                        }
                        if (sim::site::within_range(wx, wy, ship->pos)) {
                            sim::FoundCmd fc;
                            fc.ship = ship->id;
                            fc.click_x = wx;
                            fc.click_y = wy;
                            fc.placement = sim::PlacementWire{sim::TypeId{1302u},
                                                              static_cast<int>(orig.x),
                                                              static_cast<int>(orig.y), rot};
                            if (w.apply(sim::Command{pid, fc}).ok()) {
                                return;
                            }
                        } else if (!ship->nav->order.has_value()) {
                            for (int ay = static_cast<int>(orig.y) - 5;
                                 ay <= static_cast<int>(orig.y) + static_cast<int>(fh) + 5; ++ay) {
                                for (int ax = static_cast<int>(orig.x) - 5;
                                     ax <= static_cast<int>(orig.x) + static_cast<int>(fw) + 5;
                                     ++ax) {
                                    if (wts.tile_is_water(ax, ay) &&
                                        sim::ShipCargo::footprint_in_range(
                                            ax, ay, orig.x, orig.y, fw, fh, w.rules().cargo)) {
                                        (void)w.apply(sim::Command{
                                            pid, sim::MoveCmd{ship->id, ax * 256 + 128,
                                                              ay * 256 + 128}});
                                        return;
                                    }
                                }
                            }
                        }
                    }
                }
            }
            return;
        }

        if (!cref || city == nullptr || isl == nullptr) {
            return;
        }

        // Step 2: Count Capital infrastructure across ALL 5 civilization tiers!
        const sim::Building* kontor = my_cities[0].kontor;
        std::uint32_t foresters = 0, hunters = 0, small_farms = 0, sheep = 0, weavers = 0,
                      houses = 0, stands_food = 0, stands_cloth = 0, stands_tob_sp = 0,
                      stands_lamp = 0, stands_clothing = 0, stands_wine = 0, stands_jewel = 0,
                      chapels = 0, churches = 0, taverns = 0, large_taverns = 0, tanneries = 0,
                      schools = 0, fire_brig = 0, doctors = 0, courthouses = 0, bathhouses = 0,
                      theaters = 0, libraries = 0, universities = 0, quarries = 0, masons = 0,
                      salt_mines = 0, salt_works = 0, ore_mines = 0, smelters = 0, smiths = 0,
                      grain_farms = 0, mills = 0, bakeries = 0, hops_farms = 0, breweries = 0,
                      cattle_farms = 0, butchers = 0, tailors = 0, whalers = 0, whale_oil = 0,
                      hemp_farms = 0, ropemakers = 0, shipyards = 0, markets = 0;
        sim::TileXY hub{0, 0};
        if (kontor != nullptr) {
            hub = sim::TileXY{kontor->x, kontor->y};
        }
        std::int64_t hsum_x = 0, hsum_y = 0;
        for (const auto& list : city->index.lists) {
            for (const auto& sl : list.slots) {
                if (!sl.has_value()) continue;
                const std::uint32_t t = sl->type.v;
                if (std::holds_alternative<sim::House>(sl->payload)) {
                    ++houses;
                    hsum_x += sl->x;
                    hsum_y += sl->y;
                    continue;
                }
                switch (t) {
                case 1301u: case 1303u: ++markets; break;
                case 801u: ++foresters; break;
                case 805u: ++hunters; break;
                case 809u: ++small_farms; break;
                case 807u: ++sheep; break;
                case 808u: ++hemp_farms; break;
                case 1001u: case 1005u: ++weavers; break;
                case 1030u: ++ropemakers; break;
                case 1310u: ++stands_food; break;
                case 1314u: ++stands_cloth; break;
                case 1315u: ++stands_tob_sp; break;
                case 1317u: ++stands_lamp; break;
                case 1318u: ++stands_clothing; break;
                case 1316u: ++stands_wine; break;
                case 1313u: ++stands_jewel; break;
                case 1320u: ++chapels; break;
                case 1325u: ++churches; break;
                case 1335u: ++taverns; break;
                case 1336u: ++large_taverns; break;
                case 1023u: ++tanneries; break;
                case 1346u: ++schools; break;
                case 1350u: ++fire_brig; break;
                case 1337u: ++doctors; break;
                case 1339u: ++courthouses; break;
                case 1377u: ++bathhouses; break;
                case 1376u: ++theaters; break;
                case 1378u: ++libraries; break;
                case 1379u: ++universities; break;
                case 1201u: case 1208u: ++quarries; break;
                case 804u: ++masons; break;
                case 1203u: ++salt_mines; break;
                case 1022u: ++salt_works; break;
                case 1205u: ++ore_mines; break;
                case 1017u: ++smelters; break;
                case 1019u: ++smiths; break;
                case 811u: ++grain_farms; break;
                case 1002u: ++mills; break;
                case 1004u: ++bakeries; break;
                case 815u: ++hops_farms; break;
                case 1014u: ++breweries; break;
                case 820u: ++cattle_farms; break;
                case 1018u: ++butchers; break;
                case 1027u: ++tailors; break;
                case 821u: ++whalers; break;
                case 1028u: ++whale_oil; break;
                case 1020u: case 1021u: ++shipyards; break;
                default: break;
                }
            }
        }
        if (kontor == nullptr) {
            return;
        }
        const sim::TileXY house_center =
            houses > 0u ? sim::TileXY{static_cast<std::int32_t>(hsum_x / houses),
                                      static_cast<std::int32_t>(hsum_y / houses)}
                        : hub;

        // Emergency firebreak: demolish burning building immediately if no Fire Brigade exists yet.
        if (fire_brig == 0u && !w.extension_rules().fires.fires.empty()) {
            for (const auto& list : city->index.lists) {
                for (const auto& sl : list.slots) {
                    if (!sl.has_value() || w.extension_rules().fires.find(sl->id) == nullptr) {
                        continue;
                    }
                    if (sl->type.v == 1302u || sl->type.v == 1304u || sl->type.v == 1306u ||
                        sl->type.v == 1301u || sl->type.v == 1303u) {
                        continue;
                    }
                    if (w.apply(sim::Command{pid, sim::DemolishCmd{*cref, {{sl->x, sl->y}}}}).ok()) {
                        return;
                    }
                }
            }
        }

        // Active School/University research (prioritizing Well -> Fire Station 51 like a real player!).
        if ((schools > 0u || universities > 0u) && city->active_research_id == 0u) {
            static constexpr std::array<std::uint32_t, 12> kHumanResearch = {
                49u, 51u, 50u, 33u, 38u, 54u, 57u, 1u, 4u, 6u, 9u, 55u};
            for (const std::uint32_t rid : kHumanResearch) {
                if (rid >= pl->research.state.size() || pl->research.researched(rid)) {
                    continue;
                }
                const auto* sp = sim::find_research_spec(rid);
                if (sp == nullptr || (sp->requires_university && universities == 0u)) {
                    continue;
                }
                if ((sp->pre1 != 0u && !pl->research.researched(sp->pre1)) ||
                    (sp->pre2 != 0u && !pl->research.researched(sp->pre2))) {
                    continue;
                }
                if (pl->free_build ||
                    (city->knowledge_q8 >= (static_cast<std::uint32_t>(sp->cost_knowledge) << 8) &&
                     pl->money >= static_cast<std::int64_t>(sp->cost_gold) + 250)) {
                    if (w.apply(sim::Command{pid, sim::make_research_cmd({rid})}).ok()) {
                        return;
                    }
                }
            }
        }

        auto hb_cap_tons = [&](std::size_t g) -> std::uint32_t {
            return g < city->stock.stock.size() ? (city->stock.stock[g] / sim::kTon) : 0u;
        };
        auto hb_in_dock_range = [&](const sim::Figure& sh, const sim::Building& wh) -> bool {
            const auto* wbt = w.types().find(wh.type);
            if (wbt == nullptr) return false;
            const auto [wfw, wfh] = sim::footprint(*wbt, wh.rotation);
            return sim::ShipCargo::footprint_in_range(sh.pos.x >> 8, sh.pos.y >> 8, wh.x, wh.y,
                                                      wfw, wfh, w.rules().cargo);
        };

        // Step 2a: Shipbuilding at Capital Shipyard -> build up to 4 trade ships (only when affordable!).
        if (shipyards > 0u && my_ships.size() < 4u) {
            const std::uint32_t skind =
                (my_ships.size() == 1u && (pl->free_build || pl->research.researched(33u)))
                    ? 1505u
                    : 1502u;
            const std::int64_t sgold = (skind == 1505u) ? 2500 : 1500;
            const std::uint32_t swood = (skind == 1505u) ? 25u : 15u;
            const std::uint32_t scloth = (skind == 1505u) ? 10u : 8u;
            const std::uint32_t sropes = (skind == 1505u) ? 7u : 5u;
            if (pl->free_build ||
                (pl->money >= sgold + 500 && hb_cap_tons(42u) >= swood &&
                 hb_cap_tons(33u) >= scloth && hb_cap_tons(19u) >= sropes)) {
                if (w.apply(sim::Command{pid, sim::make_build_ship_cmd({*cref, skind})}).ok()) {
                    return;
                }
            }
        }

        // Step 2b: Develop every Colony (Colony #2 Southern Spices/Tobacco/Wine/Silk, Colony #3 Resource/Salt/Ore/Whaling)
        //          and assign a dedicated Freight Ship per Colony via AssignFreightRouteCmd!
        for (std::size_t ci = 1; ci < my_cities.size(); ++ci) {
            const auto& col = my_cities[ci];
            if (col.kontor == nullptr) continue;
            const sim::TileXY chub{col.kontor->x, col.kontor->y};
            if (connect_roads_for_city(w, pid, col.ref, *col.isl, *col.city, *col.kontor, pl->money)) {
                return;
            }
            std::uint32_t c_for = 0, c_hun = 0, c_sp = 0, c_tob = 0, c_tobf = 0, c_win = 0,
                          c_silk = 0, c_sm = 0, c_sw = 0, c_om = 0, c_smel = 0, c_smi = 0,
                          c_whal = 0, c_woil = 0, c_mkt = 0;
            for (const auto& list : col.city->index.lists) {
                for (const auto& sl : list.slots) {
                    if (!sl.has_value()) continue;
                    switch (sl->type.v) {
                    case 801u: ++c_for; break;
                    case 805u: ++c_hun; break;
                    case 812u: ++c_sp; break;
                    case 813u: ++c_tob; break;
                    case 1008u: ++c_tobf; break;
                    case 822u: ++c_win; break;
                    case 817u: ++c_silk; break;
                    case 1203u: ++c_sm; break;
                    case 1022u: ++c_sw; break;
                    case 1205u: ++c_om; break;
                    case 1017u: ++c_smel; break;
                    case 1019u: ++c_smi; break;
                    case 821u: ++c_whal; break;
                    case 1028u: ++c_woil; break;
                    case 1301u: ++c_mkt; break;
                    default: break;
                    }
                }
            }
            if (c_for < 2u && try_place(w, pid, col.ref, 801u, chub, 18, false)) return;
            if (c_hun < 1u && try_place(w, pid, col.ref, 805u, chub, 18, false)) return;
            // Warm/Southern colony crops (strictly gated on real island climate & ANBAU fertility!)
            if (c_sp < 2u && island_grows_crop(*col.isl, w.types(), 732u, 58u) &&
                try_place(w, pid, col.ref, 812u, chub, 24, false)) return;
            if (c_sp > 0u && island_grows_crop(*col.isl, w.types(), 732u, 58u) &&
                plant_crops_for_farm(w, pid, col.ref, *col.isl, *col.city, 812u, 732u, 6u)) return;
            if (c_tob < 2u && island_grows_crop(*col.isl, w.types(), 736u, 57u) &&
                try_place(w, pid, col.ref, 813u, chub, 24, false)) return;
            if (c_tob > 0u && island_grows_crop(*col.isl, w.types(), 736u, 57u) &&
                plant_crops_for_farm(w, pid, col.ref, *col.isl, *col.city, 813u, 736u, 6u)) return;
            if (c_tob > 0u && c_tobf < 1u && try_place(w, pid, col.ref, 1008u, chub, 22, false)) return;
            if (c_win < 2u && island_grows_crop(*col.isl, w.types(), 716u, 62u) &&
                try_place(w, pid, col.ref, 822u, chub, 24, false)) return;
            if (c_win > 0u && island_grows_crop(*col.isl, w.types(), 716u, 62u) &&
                plant_crops_for_farm(w, pid, col.ref, *col.isl, *col.city, 822u, 716u, 6u)) return;
            if (c_silk < 1u && island_grows_crop(*col.isl, w.types(), 740u, 65u) &&
                try_place(w, pid, col.ref, 817u, chub, 24, false)) return;
            if (c_silk > 0u && island_grows_crop(*col.isl, w.types(), 740u, 65u) &&
                plant_crops_for_farm(w, pid, col.ref, *col.isl, *col.city, 817u, 740u, 6u)) return;
            // Resource/Northern colony chains (Salt, Iron/Tools, Whaling -> Lamp Oil)
            if (c_sm < 1u && try_place(w, pid, col.ref, 1203u, chub, 26, true)) return;
            if (c_sm > 0u && c_sw < 1u && try_place(w, pid, col.ref, 1022u, chub, 22, false)) return;
            if (c_om < 1u && try_place(w, pid, col.ref, 1205u, chub, 26, true)) return;
            if (c_om > 0u && c_smel < 1u && try_place(w, pid, col.ref, 1017u, chub, 22, false)) return;
            if (c_smel > 0u && c_smi < 1u && try_place(w, pid, col.ref, 1019u, chub, 22, false)) return;
            if (c_whal < 1u && try_place(w, pid, col.ref, 821u, chub, 26, true)) return;
            if (c_whal > 0u && c_woil < 1u && try_place(w, pid, col.ref, 1028u, chub, 22, false)) return;
            if (c_mkt < 1u && try_place(w, pid, col.ref, 1301u, chub, 24, false)) return;

            // Check if any ship is already running a freight route serving this colony's Kontor
            bool has_route = false;
            for (const sim::Figure* sh : my_ships) {
                if (!sh->freight.has_value()) continue;
                if (sh->freight->status == sim::FreightStatus::Failed) {
                    (void)w.apply(sim::Command{pid, sim::ControlFreightRouteCmd{sh->id, sim::FreightControl::Cancel}});
                    return;
                }
                for (const auto& st : sh->freight->stops) {
                    if (st.warehouse == col.kontor->id) {
                        has_route = true;
                        break;
                    }
                }
                if (has_route) break;
            }
            if (!has_route) {
                // Pick an idle non-freight ship to run this colony's live trade route!
                const sim::Figure* fship = nullptr;
                for (const sim::Figure* sh : my_ships) {
                    if (!sh->freight.has_value()) {
                        fship = sh;
                        break;
                    }
                }
                if (fship != nullptr) {
                    // Unload any founding leftovers at the colony first (only when within dock range)
                    if (hb_in_dock_range(*fship, *col.kontor)) {
                        for (std::uint32_t hi = 0; hi < fship->holds.size(); ++hi) {
                            const auto& hd = fship->holds[hi];
                            if (hd.goods == 0u || hd.amount_88 < sim::kTon) continue;
                            const std::uint64_t room = col.city->stock.free_88(hd.goods);
                            if (room < sim::kTon) continue;
                            const std::uint32_t tons = static_cast<std::uint32_t>(
                                std::min<std::uint64_t>(hd.amount_88, room) / sim::kTon);
                            if (w.apply(sim::Command{pid, sim::UnloadCmd{fship->id, col.kontor->id, hi, hd.goods, tons}}).ok()) {
                                return;
                            }
                        }
                    }
                    const auto* kt_cap = w.types().find(kontor->type);
                    const auto* kt_col = w.types().find(col.kontor->type);
                    if (kt_cap != nullptr && kt_col != nullptr) {
                        const auto d_cap = find_dock(w, *isl, *city, *kontor, *kt_cap, wts);
                        const auto d_col = find_dock(w, *col.isl, *col.city, *col.kontor, *kt_col, wts);
                        if (d_cap.has_value() && d_col.has_value()) {
                            sim::AssignFreightRouteCmd fcmd;
                            fcmd.ship = fship->id;
                            sim::FreightStop s_col;
                            s_col.warehouse = col.kontor->id;
                            s_col.dock_x_q8 = d_col->x * 256 + 128;
                            s_col.dock_y_q8 = d_col->y * 256 + 128;
                            sim::FreightStop s_cap;
                            s_cap.warehouse = kontor->id;
                            s_cap.dock_x_q8 = d_cap->x * 256 + 128;
                            s_cap.dock_y_q8 = d_cap->y * 256 + 128;
                            // Haul high-tier specialty goods matching colony #2 (warm) vs #3 (resource) + Wood/Food
                            const std::array<sim::GoodsId, 4> goods_to_haul =
                                (ci == 1u) ? std::array<sim::GoodsId, 4>{31u, 30u, 39u, 42u}  // Spices, Tobacco, Wine, Wood
                                           : std::array<sim::GoodsId, 4>{28u, 41u, 35u, 26u}; // Salt, Tools, LampOil, Food
                            for (const sim::GoodsId g : goods_to_haul) {
                                s_col.actions.push_back(sim::FreightAction{sim::FreightDirection::LoadTarget, g, 12u});
                                s_cap.actions.push_back(sim::FreightAction{sim::FreightDirection::UnloadAmount, g, 12u});
                            }
                            fcmd.stops.push_back(std::move(s_col));
                            fcmd.stops.push_back(std::move(s_cap));
                            if (w.apply(sim::Command{pid, std::move(fcmd)}).ok()) {
                                return;
                            }
                        }
                    }
                }
            }
        }

        // Step 2c: Expand to Colony #2 (warm climate for Spices/Tobacco/Wine) and Colony #3 (resource island for Salt/Ore/Whaling)!
        const sim::Figure* colony_ship = nullptr;
        for (const sim::Figure* sh : my_ships) {
            if (!sh->freight.has_value()) {
                colony_ship = sh;
                break;
            }
        }
        bool ship_in_colony_mission = false;
        const std::uint32_t target_colonies = (my_ships.size() >= 2u) ? 3u : 2u;
        if (my_cities.size() < target_colonies && colony_ship != nullptr && houses >= 6u && pl->money >= 2500) {
            std::uint32_t sw = 0, st = 0;
            for (const auto& hd : colony_ship->holds) {
                if (hd.goods == 42u) sw += static_cast<std::uint32_t>(hd.amount_88 / sim::kTon);
                else if (hd.goods == 41u) st += static_cast<std::uint32_t>(hd.amount_88 / sim::kTon);
            }
            if ((sw >= 12u && st >= 6u) || (hb_cap_tons(42u) + sw >= 22u && hb_cap_tons(41u) + st >= 12u)) {
                ship_in_colony_mission = true;
                if (sw >= 12u && st >= 6u) {
                    const sim::BuildingType* ktype = w.types().find(sim::TypeId{1302u});
                    const sim::Island* best_i = nullptr;
                    std::int64_t best_sc = std::numeric_limits<std::int64_t>::min();
                    const bool want_warm = (my_cities.size() == 1u);
                    for (const auto& oi : w.islands()) {
                        if (!oi.has_value() || !oi->terrain || oi->locked()) continue;
                        const auto r = oi->rect();
                        if (r.w < 44u || r.h < 44u) continue;
                        bool taken = false;
                        for (const auto& c : oi->cities) if (c.has_value()) { taken = true; break; }
                        if (taken) continue;
                        std::int64_t sc = 0;
                        if (want_warm && (oi->climate == 4u || oi->climate == 5u || oi->climate == 6u)) {
                            sc += 1500; // Prefer Southern/Jungle/Steppe for Spices, Tobacco, Wine, Silk
                        } else if (!want_warm && (oi->climate == 1u || oi->climate == 2u || oi->climate == 3u)) {
                            sc += 1200; // Prefer Northern/Temperate for Salt, Iron, Whaling
                        }
                        const std::int64_t dist =
                            std::abs(r.x0 + static_cast<int>(r.w / 2) - (colony_ship->pos.x >> 8)) +
                            std::abs(r.y0 + static_cast<int>(r.h / 2) - (colony_ship->pos.y >> 8));
                        sc -= dist * 2;
                        if (sc > best_sc) { best_sc = sc; best_i = &*oi; }
                    }
                    if (best_i != nullptr && ktype != nullptr) {
                        const auto vgrid = sim::VertexGrid::of(*best_i);
                        const auto r = best_i->rect();
                        for (std::uint32_t ly = 2; ly + 4 < r.h; ly += 2) {
                            for (std::uint32_t lx = 2; lx + 4 < r.w; lx += 2) {
                                const int wx = r.x0 + static_cast<int>(lx), wy = r.y0 + static_cast<int>(ly);
                                const auto vh = vgrid.at(wx, wy);
                                if (!vh || *vh < 8u || *vh > 48u) continue;
                                for (std::uint8_t rot = 0; rot < 4u; ++rot) {
                                    const auto [fw, fh] = sim::footprint(*ktype, rot);
                                    const auto orig = sim::site::centred_origin(wx, wy, fw, fh);
                                    if (!sim::site::footprint_inside(best_i->tiles, orig, fw, fh) ||
                                        sim::site::footprint_ownership(best_i->tiles, w.config().neutral_owner, orig, fw, fh) != sim::site::Ownership::AllNeutral ||
                                        sim::site::footprint_occupancy(best_i->tiles, w.types(), *ktype, orig, fw, fh) != sim::site::Compat::Compatible ||
                                        sim::site::coast_height_check(vgrid, *ktype, rot, orig).result != sim::site::TerrainResult::Accepted)
                                        continue;
                                    if (sim::site::within_range(wx, wy, colony_ship->pos)) {
                                        sim::FoundCmd fc;
                                        fc.ship = colony_ship->id;
                                        fc.click_x = wx; fc.click_y = wy;
                                        fc.placement = sim::PlacementWire{sim::TypeId{1302u}, static_cast<int>(orig.x), static_cast<int>(orig.y), rot};
                                        if (w.apply(sim::Command{pid, fc}).ok()) return;
                                    } else if (!colony_ship->nav->order.has_value()) {
                                        for (int ay = static_cast<int>(orig.y) - 5; ay <= static_cast<int>(orig.y) + static_cast<int>(fh) + 5; ++ay) {
                                            for (int ax = static_cast<int>(orig.x) - 5; ax <= static_cast<int>(orig.x) + static_cast<int>(fw) + 5; ++ax) {
                                                if (wts.tile_is_water(ax, ay) && sim::ShipCargo::footprint_in_range(ax, ay, orig.x, orig.y, fw, fh, w.rules().cargo)) {
                                                    (void)w.apply(sim::Command{pid, sim::MoveCmd{colony_ship->id, ax * 256 + 128, ay * 256 + 128}});
                                                    return;
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                } else {
                    const sim::GoodsId lg = (sw < 12u) ? 42u : 41u;
                    const std::uint32_t need = (lg == 42u) ? (14u - sw) : (8u - st);
                    bool loaded = false;
                    if (hb_in_dock_range(*colony_ship, *kontor)) {
                        for (std::uint32_t hi = 0; hi < colony_ship->holds.size(); ++hi) {
                            const auto& hd = colony_ship->holds[hi];
                            if (hd.goods == 0u || hd.goods == lg) {
                                if (w.apply(sim::Command{pid, sim::LoadCmd{colony_ship->id, kontor->id, hi, lg, need}}).ok()) {
                                    loaded = true;
                                    break;
                                }
                            }
                        }
                    }
                    if (loaded) return;
                    if (!colony_ship->nav->order.has_value()) {
                        if (const auto* kt = w.types().find(kontor->type); kt != nullptr) {
                            if (const auto dock = find_dock(w, *isl, *city, *kontor, *kt, wts); dock.has_value()) {
                                (void)w.apply(sim::Command{pid, sim::MoveCmd{colony_ship->id, dock->x * 256 + 128, dock->y * 256 + 128}});
                                return;
                            }
                        }
                    }
                }
            }
        }

        if (ship != nullptr && !ship_in_colony_mission && !ship->freight.has_value()) {
            bool has_unloadable = false;
            const auto* sft = w.types().find_figure_type(ship->kind);
            const std::size_t hlim = (sft != nullptr && sft->nav.has_value())
                                         ? std::min<std::size_t>(ship->holds.size(),
                                                                 sft->nav->hold_count_a)
                                         : ship->holds.size();
            for (std::uint32_t hi = 0; hi < hlim; ++hi) {
                const auto& hd = ship->holds[hi];
                if (hd.goods == 0u || hd.amount_88 < sim::kTon) {
                    continue;
                }
                const std::uint64_t room = city->stock.free_88(hd.goods);
                if (room < sim::kTon) {
                    continue; // Warehouse already at cap for this good
                }
                has_unloadable = true;
                if (hb_in_dock_range(*ship, *kontor)) {
                    const std::uint32_t tons =
                        static_cast<std::uint32_t>(std::min<std::uint64_t>(hd.amount_88, room) / sim::kTon);
                    sim::UnloadCmd uc{ship->id, kontor->id, hi, hd.goods, tons};
                    if (w.apply(sim::Command{pid, uc}).ok()) {
                        return;
                    }
                }
                break;
            }
            if (has_unloadable && !ship->nav->order.has_value()) {
                if (const auto* kt = w.types().find(kontor->type); kt != nullptr) {
                    if (const auto dock = find_dock(w, *isl, *city, *kontor, *kt, wts);
                        dock.has_value()) {
                        const std::int64_t dx = (ship->pos.x >> 8) - dock->x;
                        const std::int64_t dy = (ship->pos.y >> 8) - dock->y;
                        if (dx * dx + dy * dy > 2 * 2) {
                            (void)w.apply(sim::Command{
                                pid,
                                sim::MoveCmd{ship->id, dock->x * 256 + 128, dock->y * 256 + 128}});
                            return;
                        }
                    }
                }
            }
        }

        // Step 2d: Lay flat dirt road tiles connecting Capital Kontor -> all production/houses!
        if (connect_roads_for_city(w, pid, *cref, *isl, *city, *kontor, pl->money)) {
            return;
        }

        // Step 3: Active continuous 5-tier Capital settlement & production buildout (Pioneers -> Aristocrats)!
        if (foresters < 2u && try_place(w, pid, *cref, 801u, hub, 20, false)) return;
        if (hunters < 1u && try_place(w, pid, *cref, 805u, hub, 20, false)) return;
        if (markets < 1u && try_place(w, pid, *cref, 1301u, hub, 26, false)) return;
        if (stands_food < 1u && try_place(w, pid, *cref, 1310u, hub, 18, false)) return;
        if (houses < 8u && try_place(w, pid, *cref, 501u, hub, 22, false)) return;
        if (foresters < 4u && try_place(w, pid, *cref, 801u, hub, 26, false)) return;
        if (foresters > 0u && hb_cap_tons(42u) < 45u &&
            plant_crops_for_farm(w, pid, *cref, *isl, *city, 801u, 104u, 8u)) return;
        if (small_farms < 2u && try_place(w, pid, *cref, 809u, hub, 22, false)) return;
        if (small_farms > 0u && plant_crops_for_farm(w, pid, *cref, *isl, *city, 809u, 708u, 6u)) return;
        if (hunters < 2u && try_place(w, pid, *cref, 805u, hub, 22, false)) return;
        if (sheep < 2u && try_place(w, pid, *cref, 807u, hub, 22, false)) return;
        if (weavers < 1u && try_place(w, pid, *cref, 1001u, hub, 20, false)) return;
        if (stands_cloth < 1u && try_place(w, pid, *cref, 1314u, hub, 18, false)) return;
        // Pioneer -> Settler -> Citizen essentials FIRST (Chapel, Tavern, Tannery, School, Shipyard, Stands)!
        if (chapels < 1u && try_place(w, pid, *cref, 1320u, house_center, 32, true)) return;
        if (taverns < 1u && try_place(w, pid, *cref, 1335u, house_center, 32, true)) return;
        if (cattle_farms < 2u && try_place(w, pid, *cref, 820u, hub, 24, false)) return;
        if (tanneries < 1u && try_place(w, pid, *cref, 1023u, hub, 22, false)) return;
        if (schools < 1u && try_place(w, pid, *cref, 1346u, house_center, 28, true)) return;
        if (fire_brig < 1u && try_place(w, pid, *cref, 1350u, house_center, 28, true)) return;
        if (hemp_farms < 2u && island_grows_crop(*isl, w.types(), 704u, 59u) &&
            try_place(w, pid, *cref, 808u, hub, 26, false)) return;
        if (hemp_farms > 0u && island_grows_crop(*isl, w.types(), 704u, 59u) &&
            plant_crops_for_farm(w, pid, *cref, *isl, *city, 808u, 704u, 6u)) return;
        if (hemp_farms > 0u && ropemakers < 1u && try_place(w, pid, *cref, 1030u, hub, 24, false)) return;
        if (shipyards < 1u && try_place(w, pid, *cref, 1020u, hub, 36, true)) return;
        if (stands_tob_sp < 1u && try_place(w, pid, *cref, 1315u, house_center, 24, false)) return;
        if (churches < 1u && try_place(w, pid, *cref, 1325u, house_center, 36, true)) return;
        if (sheep < 4u && try_place(w, pid, *cref, 807u, hub, 24, false)) return;
        if (weavers < 2u && try_place(w, pid, *cref, 1001u, hub, 22, false)) return;
        if (cattle_farms > 0u && butchers < 1u && try_place(w, pid, *cref, 1018u, hub, 22, false)) return;
        if (markets < 2u && try_place(w, pid, *cref, 1301u, hub, 28, false)) return;
        if (houses < 22u && try_place(w, pid, *cref, 501u, hub, 26, false)) return;
        if (quarries < 1u && try_place(w, pid, *cref, 1201u, hub, 30, true)) return;
        if (quarries > 0u && masons < 1u && try_place(w, pid, *cref, 804u, hub, 22, false)) return;

        // Citizens -> Merchants -> Aristocrats chains & civic infrastructure
        if (salt_mines < 1u && try_place(w, pid, *cref, 1203u, hub, 30, true)) return;
        if (salt_mines > 0u && salt_works < 1u && try_place(w, pid, *cref, 1022u, hub, 24, false)) return;
        if (ore_mines < 1u && try_place(w, pid, *cref, 1205u, hub, 30, true)) return;
        if (ore_mines > 0u && smelters < 1u && try_place(w, pid, *cref, 1017u, hub, 24, false)) return;
        if (smelters > 0u && smiths < 1u && try_place(w, pid, *cref, 1019u, hub, 24, false)) return;
        if (grain_farms < 2u && try_place(w, pid, *cref, 811u, hub, 26, false)) return;
        if (grain_farms > 0u && plant_crops_for_farm(w, pid, *cref, *isl, *city, 811u, 712u, 6u)) return;
        if (grain_farms > 0u && mills < 1u && try_place(w, pid, *cref, 1002u, hub, 24, false)) return;
        if (mills > 0u && bakeries < 1u && try_place(w, pid, *cref, 1004u, hub, 24, false)) return;
        if (hops_farms < 2u && try_place(w, pid, *cref, 815u, hub, 26, false)) return;
        if (hops_farms > 0u && plant_crops_for_farm(w, pid, *cref, *isl, *city, 815u, 720u, 6u)) return;
        if (hops_farms > 0u && breweries < 1u && try_place(w, pid, *cref, 1014u, hub, 24, false)) return;
        if (whalers < 1u && try_place(w, pid, *cref, 821u, hub, 30, true)) return;
        if (whalers > 0u && whale_oil < 1u && try_place(w, pid, *cref, 1028u, hub, 24, false)) return;
        if (tailors < 1u && try_place(w, pid, *cref, 1027u, hub, 24, false)) return;

        // Stands & Public buildings for Citizens / Merchants / Aristocrats
        if (stands_tob_sp < 1u && try_place(w, pid, *cref, 1315u, hub, 24, false)) return;
        if (stands_lamp < 1u && try_place(w, pid, *cref, 1317u, hub, 24, false)) return;
        if (stands_clothing < 1u && try_place(w, pid, *cref, 1318u, hub, 24, false)) return;
        if (stands_wine < 1u && try_place(w, pid, *cref, 1316u, hub, 24, false)) return;
        if (stands_jewel < 1u && try_place(w, pid, *cref, 1313u, hub, 24, false)) return;
        if (churches < 1u && try_place(w, pid, *cref, 1325u, house_center, 36, true)) return;
        if (large_taverns < 1u && try_place(w, pid, *cref, 1336u, hub, 26, false)) return;
        if (doctors < 1u && try_place(w, pid, *cref, 1337u, hub, 26, false)) return;
        if (courthouses < 1u && try_place(w, pid, *cref, 1339u, hub, 26, false)) return;
        if (bathhouses < 1u && try_place(w, pid, *cref, 1377u, hub, 28, false)) return;
        if (theaters < 1u && try_place(w, pid, *cref, 1376u, hub, 28, false)) return;
        if (libraries < 1u && try_place(w, pid, *cref, 1378u, hub, 28, false)) return;
        if (universities < 1u && try_place(w, pid, *cref, 1379u, hub, 30, false)) return;
        if (markets < 4u && try_place(w, pid, *cref, 1301u, hub, 32, false)) return;

        auto hb_stock = [&](std::size_t g) -> std::uint32_t {
            return g < city->stock.stock.size() ? city->stock.stock[g] : 0u;
        };
        if (houses < 44u && hb_stock(26u) >= 8u * sim::kTon &&
            try_place(w, pid, *cref, 501u, hub, 32, false)) {
            return;
        }
        if (foresters < 5u && hb_stock(42u) < 25u * sim::kTon &&
            try_place(w, pid, *cref, 801u, hub, 28, false)) {
            return;
        }
        if (small_farms < 4u && hb_stock(26u) < 20u * sim::kTon &&
            try_place(w, pid, *cref, 809u, hub, 28, false)) {
            return;
        }
    }
};

/// One player's census for the minute table and `state --summary`: cities, ships, people,
/// buildings by kind, research and the stock of the key goods (sums over the player's cities).
struct PlayerCensus {
    std::uint32_t cities = 0, ships = 0, freight = 0, soldiers = 0, pop = 0;
    std::array<std::uint32_t, 5> h_lv{};
    std::uint32_t blds = 0, roads = 0, markets = 0, stands = 0, pubs = 0, farms = 0, work = 0,
                  mines = 0, shipyards = 0, forts = 0;
    std::uint32_t res_done = 0, act_res = 0, know = 0;
    std::uint32_t wood = 0, tools = 0, food = 0, cloth = 0, leather = 0, alc = 0, bricks = 0,
                  salt = 0, iron = 0, spices = 0, tobacco = 0;
    std::uint32_t buy_s = 0, sell_s = 0, wars = 0, trades = 0;
    std::int64_t income_pm = 0, upkeep_pm = 0;
    std::uint32_t stand_kinds = 0;
    std::string ascent_blocker = "none";
};

std::string city_ascent_blocker(const sim::World& w, const sim::Player* pl, const sim::City& city) {
    const auto& types = w.types();
    const auto& cfg = w.config();
    const auto goods = types.goods_table();
    auto ware_name = [&](sim::GoodsId g) -> std::string {
        if (g < goods.size() && !goods[g].name.empty()) {
            return goods[g].name;
        }
        return "g" + std::to_string(g);
    };
    std::array<std::vector<const sim::Building*>, 5> by_grp;
    for (const auto& list : city.index.lists) {
        for (const auto& bsl : list.slots) {
            if (!bsl.has_value() || !std::holds_alternative<sim::House>(bsl->payload)) {
                continue;
            }
            const auto* bt = types.find(bsl->type);
            if (bt == nullptr) continue;
            if (const auto grp = sim::house_group(cfg, bt->prodtype); grp.has_value() && *grp < 5u) {
                by_grp[*grp].push_back(&*bsl);
            }
        }
    }
    // Focus on the highest non-terminal tier (0..3) that has houses, falling back to aristocrats.
    std::uint32_t dom = 5u;
    std::size_t best_cnt = 0;
    for (std::uint32_t g = 0; g < 4u; ++g) {
        if (by_grp[g].size() > best_cnt) {
            best_cnt = by_grp[g].size();
            dom = g;
        }
    }
    if (dom == 5u) {
        return by_grp[4].empty() ? "none" : "t4:aristocrat";
    }
    if (dom == 3u) {
        // Aristocrat houses are placed once INFRA_STUFE_4F unlocks (stage 19).
        const auto* ari_bt = types.find(sim::TypeId{580u});
        if (ari_bt != nullptr && ari_bt->construction.stage < 32u && pl != nullptr &&
            (pl->flags & (std::uint32_t{1} << ari_bt->construction.stage)) == 0u) {
            return "t3:stage:" + std::to_string(ari_bt->construction.stage);
        }
        return "t3:place_ari";
    }
    const auto cur_pv = types.population_view(dom, cfg);
    const auto next_pv = types.population_view(dom + 1u, cfg);
    if (!cur_pv.ok() || !next_pv.ok()) {
        return "none";
    }
    const auto& cp = cur_pv.value();
    const auto& np = next_pv.value();
    const std::size_t ngoods_end = std::min<std::size_t>(np.derived->goods_end, np.group->needs.size());
    const std::size_t ninfra_end = std::min<std::size_t>(np.derived->infra_end, np.group->needs.size());
    std::map<std::string, std::uint32_t> counts;
    for (const sim::Building* b : by_grp[dom]) {
        const auto& h = std::get<sim::House>(b->payload);
        const auto* bt = types.find(b->type);
        const sim::UpgradeScores us = sim::upgrade_scores(cp, np, h.e, h.stock);
        std::string reason;
        auto slot_score = [&](sim::GoodsId w_id) -> std::int64_t {
            const std::size_t sl = w_id < cp.derived->lookup.size() ? cp.derived->lookup[w_id]
                                                                    : cp.derived->need_count;
            if (sl >= cp.group->needs.size() || sl >= h.stock.size() || h.e == 0u ||
                cp.group->needs[sl].menge == 0u) {
                return 0;
            }
            return std::min<std::int64_t>(
                (std::int64_t{h.stock[sl]} * 1536) / (std::int64_t{h.e} * cp.group->needs[sl].menge),
                128);
        };
        if (us.fault != sim::HouseFault::None) {
            reason = std::string("fault:") + sim::house_fault_name(us.fault);
        } else if (us.f <= 0 || us.b <= 0 || us.i <= 0) {
            // Report the lowest-satisfaction failing item across food, forced goods, and forced
            // infrastructure so a transient food dip (~112/128) does not mask a missing good or
            // unbuilt service (0/128).
            std::int64_t best_sc = 1000;
            if (us.i <= 0) {
                for (std::size_t j = ngoods_end; j < ninfra_end; ++j) {
                    if (!np.group->needs[j].force) continue;
                    const std::int64_t sc = slot_score(np.group->needs[j].ware);
                    if (sc < best_sc) {
                        best_sc = sc;
                        reason = "infra:" + ware_name(np.group->needs[j].ware);
                    }
                }
            }
            if (us.b <= 0) {
                for (std::size_t j = 1; j < ngoods_end; ++j) {
                    if (!np.group->needs[j].force) continue;
                    const std::int64_t sc = slot_score(np.group->needs[j].ware);
                    if (sc < best_sc) {
                        best_sc = sc;
                        reason = "goods:" + ware_name(np.group->needs[j].ware);
                    }
                }
                for (std::size_t j = ngoods_end; j < ninfra_end; ++j) {
                    if (!np.group->needs[j].force || np.group->needs[j].ware != cp.roles.tavern_goods) {
                        continue;
                    }
                    const std::int64_t sc = slot_score(np.group->needs[j].ware);
                    if (sc < best_sc) {
                        best_sc = sc;
                        reason = "goods:" + ware_name(np.group->needs[j].ware);
                    }
                }
            }
            if (us.f <= 0 && us.food < best_sc) {
                best_sc = us.food;
                reason = "food";
            }
        } else if (bt != nullptr) {
            const sim::TypeLadder lad = sim::house_type_ladder(cfg, types, *bt);
            if (lad.next == nullptr) {
                reason = "end_of_ladder";
            } else {
                const auto mats = sim::house_material_amounts(cfg, *lad.next);
                if (!sim::house_materials_available(cfg, city, mats)) {
                    sim::GoodsId miss = 0;
                    for (std::size_t k = 0; k < mats.size(); ++k) {
                        if (mats[k] == 0u) continue;
                        const std::size_t g = std::size_t{cfg.build_goods_first} + k;
                        const std::int64_t have =
                            (g < city.stock.stock.size() && k < city.build_goods.size())
                                ? std::int64_t{city.stock.stock[g]} -
                                      std::int64_t{city.build_goods[k].setting}
                                : 0;
                        if (std::int64_t{mats[k]} > have) {
                            miss = static_cast<sim::GoodsId>(g);
                            break;
                        }
                    }
                    reason = "mat:" + ware_name(miss);
                } else if (h.residents_64 < static_cast<std::int32_t>(cp.group->wohnmax) * 64) {
                    reason = "filling";
                } else {
                    reason = "ready";
                }
            }
        }
        ++counts["t" + std::to_string(dom) + ":" + reason];
    }
    std::string modal = "none";
    std::uint32_t modal_c = 0;
    for (const auto& [k, v] : counts) {
        if (v > modal_c) {
            modal_c = v;
            modal = k;
        }
    }
    return modal;
}

PlayerCensus player_census(const sim::World& w, const sim::Player* pl) {
    PlayerCensus c;
    auto& [cities, ships, freight, soldiers, pop, h_lv, blds, roads, markets, stands, pubs, farms,
           work, mines, shipyards, forts, res_done, act_res, know, wood, tools, food, cloth,
           leather, alc, bricks, salt, iron, spices, tobacco, buy_s, sell_s, wars, trades,
           income_pm, upkeep_pm, stand_kinds, ascent_blocker] = c;
    const sim::City* main_city = nullptr;
    std::uint32_t main_city_houses = 0;
    const auto& cfg = w.config();
    const std::int64_t share =
        cfg.stat_decay_den > 0u ? static_cast<std::int64_t>(cfg.stat_decay_den - cfg.stat_decay_num)
                                : 0;
    const std::int64_t den = std::max<std::int64_t>(1, static_cast<std::int64_t>(cfg.stat_decay_den));
    const std::int64_t bookings =
        cfg.economy.period > 0u ? static_cast<std::int64_t>(30000u / cfg.economy.period) : 0;
    const std::int64_t upkeeps =
        cfg.upkeep_period > 0u ? static_cast<std::int64_t>(30000u / cfg.upkeep_period) : 0;
    if (cfg.upkeep_slices > 0u) {
        upkeep_pm += static_cast<std::int64_t>((std::uint64_t{pl->upkeep_a} + pl->upkeep_b) /
                                               cfg.upkeep_slices) *
                     upkeeps;
    }
    for (const std::uint8_t st : pl->research.state) {
        if ((st & 0x02u) != 0u) {
            ++res_done;
        }
    }
    for (const auto& rel : pl->relations) {
        if (rel.war != 0) {
            ++wars;
        }
        if (rel.trade != 0) {
            ++trades;
        }
    }
    for (const auto& sl : w.figures().list.slots) {
        if (!sl.has_value() || sl->expiry_stamp.has_value() || sl->owner != pl->index) {
            continue;
        }
        if (sl->nav.has_value()) {
            ++ships;
            if (sl->freight.has_value() &&
                sl->freight->status == sim::FreightStatus::Running) {
                ++freight;
            }
        } else if (sl->job == 0x3Bu) {
            ++soldiers;
        }
    }
    for (const auto& oi : w.islands()) {
        if (!oi.has_value()) {
            continue;
        }
        for (const auto& oc : oi->cities) {
            if (!oc.has_value() || oc->owner != pl->index) {
                continue;
            }
            ++cities;
            {
                const auto& a = oc->accounts;
                const std::int64_t flow = static_cast<std::int64_t>(a.sales) +
                                          static_cast<std::int64_t>(a.trade_sales) -
                                          static_cast<std::int64_t>(a.trade_purchases);
                income_pm += (flow * share * bookings) / den;
                if (cfg.upkeep_slices > 0u) {
                    upkeep_pm += static_cast<std::int64_t>((a.civil_cost + a.military_cost) /
                                                           cfg.upkeep_slices) *
                                 bookings;
                }
            }
            if (oc->active_research_id != 0u) {
                act_res = oc->active_research_id;
            }
            know += oc->knowledge_q8 >> 8;
            if (oc->trade_lists.size() >= 2u) {
                buy_s += static_cast<std::uint32_t>(oc->trade_lists[0].size());
                sell_s += static_cast<std::uint32_t>(oc->trade_lists[1].size());
            }
            auto st_t = [&](std::uint32_t g) {
                return g < oc->stock.stock.size() ? oc->stock.stock[g] / sim::kTon : 0u;
            };
            wood += st_t(42u);
            tools += st_t(41u);
            food += st_t(26u);
            cloth += st_t(33u);
            leather += st_t(27u);
            alc += st_t(29u);
            bricks += st_t(43u);
            salt += st_t(28u);
            iron += st_t(15u);
            spices += st_t(31u);
            tobacco += st_t(30u);

            const auto r = oi->rect();
            for (std::uint32_t ly = 0; ly < r.h; ++ly) {
                for (std::uint32_t lx = 0; lx < r.w; ++lx) {
                    const sim::Slot tidx = oi->tile_index(r.x0 + static_cast<int>(lx),
                                                          r.y0 + static_cast<int>(ly));
                    if (tidx != sim::kNoSlot && oi->tiles.owner(tidx) == oc->number.v) {
                        const std::uint32_t obj = oi->tiles.object(tidx);
                        if (obj != 0u) {
                            if (const auto* bt = w.types().find(sim::TypeId{obj});
                                bt != nullptr &&
                                (sim::is_land_road(*bt) || sim::is_road_family(*bt) ||
                                 (bt->flags_word & sim::kRoadFlag) != 0u)) {
                                ++roads;
                            }
                        }
                    }
                }
            }

            std::set<std::uint32_t> city_stand_types;
            std::uint32_t city_houses = 0;
            for (const auto& list : oc->index.lists) {
                for (const auto& bsl : list.slots) {
                    if (!bsl.has_value()) {
                        continue;
                    }
                    ++blds;
                    const auto* bt = w.types().find(bsl->type);
                    if (const auto* h = std::get_if<sim::House>(&bsl->payload);
                        h != nullptr) {
                        ++city_houses;
                        pop += static_cast<std::uint32_t>(
                            std::max<std::int32_t>(0, h->residents_64) / 64);
                        if (bt != nullptr) {
                            if (const auto grp = sim::house_group(w.config(), bt->prodtype);
                                grp.has_value() && *grp < 5u) {
                                ++h_lv[*grp];
                            }
                        }
                    } else if (bt != nullptr) {
                        switch (bt->cls) {
                        case sim::RuntimeClass::Market:
                        case sim::RuntimeClass::MarketCombi: ++markets; break;
                        case sim::RuntimeClass::MarketStall:
                            ++stands;
                            city_stand_types.insert(bsl->type.v);
                            break;
                        case sim::RuntimeClass::Inn:
                        case sim::RuntimeClass::PublicService:
                        case sim::RuntimeClass::Doctor:
                        case sim::RuntimeClass::School:
                        case sim::RuntimeClass::FireBrigade: ++pubs; break;
                        case sim::RuntimeClass::Farm:
                        case sim::RuntimeClass::SmallFarm:
                        case sim::RuntimeClass::Hunter:
                        case sim::RuntimeClass::FurTrapper:
                        case sim::RuntimeClass::Whaler: ++farms; break;
                        case sim::RuntimeClass::Workshop:
                        case sim::RuntimeClass::DualWorkshop:
                        case sim::RuntimeClass::WeaponsWorkshop: ++work; break;
                        case sim::RuntimeClass::Mine:
                        case sim::RuntimeClass::Quarry: ++mines; break;
                        case sim::RuntimeClass::Shipyard: ++shipyards; break;
                        case sim::RuntimeClass::Cannonworks:
                            if (sim::is_fortress_building(*bt)) {
                                ++forts;
                            } else {
                                ++work;
                            }
                            break;
                        case sim::RuntimeClass::Tower:
                        case sim::RuntimeClass::CannonTower: ++forts; break;
                        default: break;
                        }
                    }
                }
            }
            stand_kinds += static_cast<std::uint32_t>(city_stand_types.size());
            if (city_houses > main_city_houses || (main_city == nullptr && city_houses == 0u)) {
                main_city_houses = city_houses;
                main_city = &*oc;
            }
        }
    }
    if (main_city != nullptr && main_city_houses > 0u) {
        ascent_blocker = city_ascent_blocker(w, pl, *main_city);
    }
    return c;
}

int cmd_economy_table(const std::string& game_dir) {
    if (game_dir.empty()) {
        std::cerr << "economy-table: --game-dir or ANNO1503_GAME_DIR is required\n";
        return 2;
    }
    const auto reg = anno::sim_load::load_original_registry(
        game_dir, anno::sim_load::FigureEntries::Required);
    if (!reg.error.empty() || reg.types == nullptr) {
        std::cerr << "economy-table: registry load failed: " << reg.error << "\n";
        return 1;
    }
    const sim::TypeRegistry& types = *reg.types;
    const sim::SimConfig cfg;
    const auto goods = types.goods_table();
    auto gname = [&](sim::GoodsId g) -> std::string {
        return (g < goods.size() && !goods[g].name.empty()) ? goods[g].name
                                                            : ("g" + std::to_string(g));
    };

    std::cout << "=== STAGE UNLOCK TABLE (per-city residents at-or-above group) ===\n";
    std::cout << "stage\tgroup\tcount\n";
    for (const auto& s : types.stage_table()) {
        std::cout << s.stage << '\t' << s.group << '\t' << s.count << '\n';
    }

    std::cout << "\n=== POPULATION GROUPS (BGruppen.dat) & INCOME PER 100 RESIDENTS/MIN ===\n";
    const auto groups = types.house_groups();
    const auto derived = types.derived_groups();
    for (std::size_t g = 0; g < groups.size() && g < derived.size(); ++g) {
        const auto& grp = groups[g];
        const auto& drv = derived[g];
        std::cout << "\n[Group " << g << "] wohnmax=" << grp.wohnmax
                  << " no_upgrade=" << (grp.no_upgrade ? 1 : 0)
                  << " goods_end=" << drv.goods_end << " infra_end=" << drv.infra_end << '\n';
        // Print base house costs for this group
        for (const auto& bt : types.types()) {
            if (bt.cls != sim::RuntimeClass::House) continue;
            const auto hg = sim::house_group(cfg, bt.prodtype);
            if (!hg.has_value() || *hg != g) continue;
            std::cout << "  base_house=" << bt.id.v << " (" << bt.width << "x" << bt.height
                      << ") stage=" << bt.construction.stage << " gold=" << bt.cost_gold
                      << " mats=";
            for (const auto& ce : bt.cost_goods) {
                std::cout << gname(ce.goods) << ":" << (ce.amount_88 / 256u) << "t ";
            }
            std::cout << '\n';
            break;
        }
        double rev_clim2_base = 0.0;
        double rev_clim2_top = 0.0;
        std::cout << "  slot\tkind\tware\tname\tforce\tmenge\tbau_first\tt_per_100_min\tp_clim2\ttax_top\trev100_base\trev100_top\n";
        for (std::size_t j = 0; j < grp.needs.size(); ++j) {
            const auto& n = grp.needs[j];
            const char* kind = (j < drv.goods_end) ? "GOOD" : ((j < drv.infra_end) ? "INFRA" : "OTHER");
            const std::uint32_t bf = (n.ware < goods.size()) ? goods[n.ware].bau_first : 0u;
            // Menge: 100 residents => e = 100 * 64 = 6400; consumption per minute = menge / 41.0 tons (exact: menge * 100 / 4096)
            const double tons_100 = static_cast<double>(n.menge) / 40.96;
            std::uint32_t p2 = 0u, tax_top = 0u;
            if (const auto* gi = types.goods(n.ware); gi != nullptr && gi->prices.has_value()) {
                if (gi->prices->climate.size() > 2u) p2 = gi->prices->climate[2];
                if (!gi->prices->tax.empty()) tax_top = gi->prices->tax.back();
            }
            const double r_base = (j < drv.goods_end) ? tons_100 * p2 : 0.0;
            const double r_top = (j < drv.goods_end) ? tons_100 * (p2 + tax_top) : 0.0;
            rev_clim2_base += r_base;
            rev_clim2_top += r_top;
            std::cout << "  " << j << '\t' << kind << '\t' << n.ware << '\t' << gname(n.ware)
                      << '\t' << (n.force ? 1 : 0) << '\t' << n.menge << '\t' << bf << '\t'
                      << std::fixed << std::setprecision(3) << tons_100 << '\t' << p2 << '\t'
                      << tax_top << '\t' << std::setprecision(1) << r_base << '\t' << r_top << '\n';
        }
        std::cout << "  => TOTAL_GOODS_REV_PER_100_MIN (clim2): base=" << std::fixed
                  << std::setprecision(1) << rev_clim2_base << " top_tax=" << rev_clim2_top << '\n';
        auto print_curve = [](const char* lbl, const auto& arr) {
            std::cout << "  " << lbl << ":";
            for (std::size_t k = 0; k < arr.size(); ++k) {
                std::cout << (k ? "," : " ") << static_cast<int>(arr[k]);
            }
            std::cout << '\n';
        };
        print_curve("nahrung", grp.nahrung);
        print_curve("bedarf", grp.bedarf);
        print_curve("infra", grp.infra);
    }

    std::cout << "\n=== KEY BUILDINGS: FOOTPRINT, RADIUS, STAGE, RESEARCH, COST, UPKEEP, FOLKS ===\n";
    std::cout << "id\tprodtype\tcls\twxh\trad\tstage\tres\tgold\tidle\twork\tfolks\tinputs\toutputs\trate0_88\n";
    for (const auto& bt : types.types()) {
        const bool interesting =
            bt.cls == sim::RuntimeClass::Market || bt.cls == sim::RuntimeClass::MarketCombi ||
            bt.cls == sim::RuntimeClass::MarketStall || bt.cls == sim::RuntimeClass::Inn ||
            bt.cls == sim::RuntimeClass::PublicService || bt.cls == sim::RuntimeClass::School ||
            bt.cls == sim::RuntimeClass::Doctor || bt.cls == sim::RuntimeClass::FireBrigade ||
            bt.cls == sim::RuntimeClass::Shipyard || bt.cls == sim::RuntimeClass::Farm ||
            bt.cls == sim::RuntimeClass::SmallFarm || bt.cls == sim::RuntimeClass::Workshop ||
            bt.cls == sim::RuntimeClass::DualWorkshop || bt.cls == sim::RuntimeClass::Mine ||
            bt.cls == sim::RuntimeClass::Quarry || bt.cls == sim::RuntimeClass::Hunter ||
            bt.cls == sim::RuntimeClass::FurTrapper || bt.cls == sim::RuntimeClass::Whaler;
        if (!interesting || bt.cost_gold == 0u) continue;
        const std::uint32_t idle = bt.running_cost.size() >= 1u ? bt.running_cost[0] : 0u;
        const std::uint32_t work = bt.running_cost.size() >= 2u ? bt.running_cost[1] : idle;
        std::cout << bt.id.v << '\t' << bt.prodtype << '\t' << static_cast<int>(bt.cls) << '\t'
                  << bt.width << 'x' << bt.height << '\t' << bt.action_radius << '\t'
                  << bt.construction.stage << '\t' << bt.research_id << '\t' << bt.cost_gold
                  << '\t' << idle << '\t' << work << '\t';
        for (std::size_t i = 0; i < bt.permissions.folks.size(); ++i) {
            if (i) std::cout << ',';
            std::cout << bt.permissions.folks[i];
        }
        std::cout << '\t';
        for (std::size_t i = 0; i < bt.input_goods.size(); ++i) {
            if (i) std::cout << ',';
            std::cout << gname(bt.input_goods[i]);
        }
        std::cout << '\t';
        for (std::size_t i = 0; i < bt.output_goods.size(); ++i) {
            if (i) std::cout << ',';
            std::cout << gname(bt.output_goods[i]);
        }
        std::cout << '\t' << bt.prod.display_rate0 << '\n';
    }
    return 0;
}

/// `state <save> --summary`: one line per competing party of a saved game (the census of the
/// minute table). The registry comes from ANNO1503_GAME_DIR; the AI seams are installed so
/// that an enhanced save loads.
int cmd_state_summary(const std::string& path) {
    const char* dir = std::getenv("ANNO1503_GAME_DIR");
    if (dir == nullptr || *dir == '\0') {
        std::cerr << "state: ANNO1503_GAME_DIR is not set\n";
        return 2;
    }
    const auto reg =
        anno::sim_load::load_original_registry(dir, anno::sim_load::FigureEntries::Required);
    if (!reg.error.empty() || reg.types == nullptr) {
        std::cerr << "state: registry load failed: " << reg.error << "\n";
        return 1;
    }
    auto bytes = read_file(path);
    if (!bytes) {
        std::cerr << "state: cannot read " << path << "\n";
        return 1;
    }
    auto loaded = sim::World::load(unwrap_app_save(std::move(*bytes)), reg.types,
                                   sim::enhanced_seams(sim::SimConfig{}));
    if (!loaded.ok()) {
        std::cerr << "state: load failed: " << loaded.error() << "\n";
        return 1;
    }
    const sim::World& w = loaded.value();
    std::cout << "tick " << w.clock().tick() << " minute " << w.clock().tick() / 30000u
              << " hash " << hex64(w.state_hash()) << "\n";
    std::cout << "player\tkind\tstate\tmoney\tcities\tships\tsoldiers\tpop\th_pio\th_set\t"
                 "h_cit\th_mer\th_ari\tblds\tmarkets\tfarms\twork\tmines\tshipyards\tforts\t"
                 "research\twars\ttrades\n";
    for (std::uint32_t ps = 0u; ps < w.config().player_slots; ++ps) {
        const sim::Player* pl = w.players().find(sim::PlayerId{ps});
        if (pl == nullptr || (pl->kind != 8u && pl->kind != 11u && pl->kind != 12u &&
                              pl->kind != 13u && pl->kind != 15u && pl->kind != 16u)) {
            continue;
        }
        const PlayerCensus c = player_census(w, pl);
        std::cout << ps << '\t' << pl->kind << '\t' << static_cast<int>(pl->state) << '\t'
                  << pl->money << '\t' << c.cities << '\t' << c.ships << '\t' << c.soldiers
                  << '\t' << c.pop << '\t' << c.h_lv[0] << '\t' << c.h_lv[1] << '\t' << c.h_lv[2]
                  << '\t' << c.h_lv[3] << '\t' << c.h_lv[4] << '\t' << c.blds << '\t'
                  << c.markets << '\t' << c.farms << '\t' << c.work << '\t' << c.mines << '\t'
                  << c.shipyards << '\t' << c.forts << '\t' << c.res_done << '\t' << c.wars
                  << '\t' << c.trades << '\n';
    }
    return 0;
}

int cmd_ai_playthrough(const AiPlaythroughOpts& opts) {
    if (opts.game_dir.empty()) {
        std::cerr << "ai-playthrough: --game-dir or ANNO1503_GAME_DIR is required\n";
        return 2;
    }

    std::ofstream tasks_out(opts.out_prefix + "_tasks.tsv");
    std::ofstream mins_out(opts.out_prefix + "_minutes.tsv");
    std::ofstream rej_out(opts.out_prefix + "_rejects.tsv");
    if (!tasks_out || !mins_out || !rej_out) {
        std::cerr << "ai-playthrough: cannot open output TSV files under " << opts.out_prefix
                  << "\n";
        return 2;
    }
    tasks_out << "tick\tmin\tplayer\tisland\tcity\ttask\tdetail_id\tx\ty\tnote\n";
    mins_out
        << "min\ttick\tplayer\tkind\tstate\tmoney\tcities\tships\tfreight\tsoldiers\tpop\t"
           "h_pio\th_set\th_cit\th_mer\th_ari\tblds\troads\tmarkets\tstands\tpubs\tfarms\t"
           "work\tmines\tshipyards\tforts\tres_done\tact_res\tknow\twood\ttools\tfood\tcloth\t"
           "leather\talcohol\tbricks\tsalt\tiron\tspices\ttobacco\tbuy_slots\tsell_slots\twars\t"
           "trades\tincome_pm\tupkeep_pm\tstand_kinds\tascent_blocker\n";
    rej_out << "tick\tmin\tplayer\tcode\tx\ty\tcommand\tby_ai\n";

    struct TraceCtx {
        std::ofstream* out = nullptr;
        std::uint64_t total_tasks = 0;
        std::chrono::steady_clock::time_point pass_t0{};
        std::uint64_t pass_count = 0;
        std::uint64_t pass_total_ns = 0;
        std::uint64_t pass_max_ns = 0;
        std::vector<std::uint64_t> pass_ns;
    } trace_ctx{&tasks_out, 0};

    sim::AiTraceSink trace_sink;
    trace_sink.user = &trace_ctx;
    trace_sink.emit = [](void* u, const sim::AiTraceRecord& r) {
        auto* tc = static_cast<TraceCtx*>(u);
        ++tc->total_tasks;
        const std::uint64_t m = r.tick / 30000u;
        (*tc->out) << r.tick << '\t' << m << '\t' << r.player.v << '\t' << r.city.island.v << '\t'
                   << r.city.city.v << '\t' << r.task << '\t' << r.detail_id << '\t' << r.x << '\t'
                   << r.y << '\t' << r.note << '\n';
    };
    trace_sink.on_pass_begin = [](void* u, std::uint64_t) {
        static_cast<TraceCtx*>(u)->pass_t0 = std::chrono::steady_clock::now();
    };
    trace_sink.on_pass_end = [](void* u, std::uint64_t) {
        auto* tc = static_cast<TraceCtx*>(u);
        const auto dt = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - tc->pass_t0)
                .count());
        ++tc->pass_count;
        tc->pass_total_ns += dt;
        tc->pass_ns.push_back(dt);
        if (dt > tc->pass_max_ns) {
            tc->pass_max_ns = dt;
        }
    };

    std::shared_ptr<const sim::TypeRegistry> types;
    std::optional<sim::World> world;

    if (!opts.load_save.empty()) {
        const auto reg = anno::sim_load::load_original_registry(
            opts.game_dir, anno::sim_load::FigureEntries::Required);
        if (!reg.error.empty() || reg.types == nullptr) {
            std::cerr << "ai-playthrough: registry load failed: " << reg.error << "\n";
            return 1;
        }
        types = reg.types;
        auto bytes = read_file(opts.load_save);
        if (!bytes) {
            std::cerr << "ai-playthrough: cannot read save " << opts.load_save << "\n";
            return 1;
        }
        bytes = unwrap_app_save(std::move(*bytes));
        auto w = sim::World::load(*bytes, types, sim::enhanced_seams(sim::SimConfig{}, &trace_sink));
        if (!w.ok()) {
            std::cerr << "ai-playthrough: save load failed: " << w.error() << "\n";
            return 1;
        }
        world.emplace(std::move(w).value());
    } else if (!opts.scenario_path.empty()) {
        const auto reg = anno::sim_load::load_original_registry(
            opts.game_dir, anno::sim_load::FigureEntries::Required);
        if (!reg.error.empty() || reg.types == nullptr) {
            std::cerr << "ai-playthrough: registry load failed: " << reg.error << "\n";
            return 1;
        }
        types = reg.types;
        const auto bytes = read_file(opts.scenario_path);
        if (!bytes) {
            std::cerr << "ai-playthrough: cannot read scenario " << opts.scenario_path << "\n";
            return 1;
        }
        const auto templates = anno::sim_load::scan_island_templates(opts.game_dir);
        auto sc = anno::sim_load::load_scenario_with_context(
            *bytes, opts.scenario_path, opts.game_dir, templates, *types, sim::SimConfig{}, {});
        if (!sc.ok()) {
            std::cerr << "ai-playthrough: scenario load failed: " << sc.error() << "\n";
            return 1;
        }
        auto w = sim::World::create(
            sc.value().loaded.spec, types, sim::SimConfig{}, sim::enhanced_mode_rules(),
            sim::enhanced_seams(sim::SimConfig{}, &trace_sink), sim::serial_executor(), [&] {
                sim::ExtensionContext ext = sim::enhanced_mode_extensions();
                ext.ai_rules.mode = opts.ai_mode;
                ext.ai_rules.subsidy = (opts.ai_mode != 0u && !opts.ai_subsidy) ? 0u : 1u;
                ext.ai_profiles = sc.value().loaded.ai_profiles;
                return ext;
            }());
        if (!w.ok()) {
            std::cerr << "ai-playthrough: world create failed: " << w.error() << "\n";
            return 1;
        }
        for (const auto& p : sc.value().loaded.ai_profiles.players) {
            std::cout << "AI PROFILE player=" << p.player << " typ=" << int(p.typ)
                      << " lager=" << int(p.lager) << " handel=" << int(p.handel)
                      << " transport=" << int(p.transport) << " prozente=" << int(p.prozente)
                      << " kampftyp=" << int(p.kampftyp) << " max_stadt=" << int(p.max_stadt)
                      << " zielgruppe=" << int(p.zielgruppe) << '\n';
        }
        world.emplace(std::move(w).value());
    } else {
        if (opts.players == 0u || opts.players > sim::kMaxEndlessPlayers) {
            std::cerr << "ai-playthrough: --players must be between 1 and "
                      << sim::kMaxEndlessPlayers << " (got " << opts.players << ")\n";
            return 1;
        }
        sim::EndlessGenParams ep;
        ep.seed = opts.seed;
        ep.rng_offset = opts.phase;
        ep.ai_mode = opts.ai_mode;
        ep.ai_subsidy = opts.ai_subsidy;
        ep.player_count = opts.players;
        ep.human_count = opts.all_ai ? 0u : 1u;
        ep.map_size = opts.map_size;
        ep.island_size = opts.island_size;
        ep.island_density = sim::GenIslandDensity::Normal;
        ep.start_mode = sim::GenStartMode::Spread;
        ep.pirates = opts.pirates;
        ep.enhanced_rules = true;
        auto gen = anno::sim_load::create_endless_world(opts.game_dir, ep);
        if (!gen.ok()) {
            std::cerr << "ai-playthrough: endless gen failed: " << gen.error() << "\n";
            return 1;
        }
        types = gen.value().types;
        // Reload immediately with AiTraceSink attached (also exercises t=0 save/load round-trip!)
        const auto saved0 = gen.value().world.save();
        auto w = sim::World::load(saved0, types,
                                  sim::enhanced_seams(gen.value().world.config(), &trace_sink));
        if (!w.ok()) {
            std::cerr << "ai-playthrough: trace attach reload failed: " << w.error() << "\n";
            return 1;
        }
        world.emplace(std::move(w).value());
    }

    sim::World& w = *world;
    // Detect active human seat automatically (slot 0 kind=11 in shipped .sze, slot 1 kind=8 in Endless)
    sim::PlayerId human_pid{1};
    for (std::uint32_t ps = 0u; ps < w.config().player_slots; ++ps) {
        if (const sim::Player* pl = w.players().find(sim::PlayerId{ps});
            pl != nullptr && (pl->kind == 8u || pl->kind == 11u)) {
            human_pid = pl->index;
            break;
        }
    }
    if (opts.human_cheats) {
        sim::sandbox_grant_resources(w, human_pid, 250000, 120u, false);
    }

    const std::uint64_t start_tick = w.clock().tick();
    const std::uint64_t target_ticks = opts.minutes * 30000u;
    const auto wall0 = std::chrono::steady_clock::now();
    HumanBot hbot;
    std::uint64_t next_min_tick = start_tick;
    std::uint64_t total_rejects = 0;
    std::map<std::uint32_t, std::uint64_t> rejects_by_player;
    // Computer-player rejects by (player, reason code, command wire type).
    std::map<std::tuple<std::uint32_t, std::uint32_t, std::uint16_t>, std::uint64_t> ai_rejects;

    auto dump_minute = [&](std::uint64_t cur_min) {
        for (std::uint32_t ps = 0u; ps < w.config().player_slots; ++ps) {
            const sim::Player* pl = w.players().find(sim::PlayerId{ps});
            if (pl == nullptr) {
                continue;
            }
            if (pl->kind != 8u && pl->kind != 11u && pl->kind != 12u && pl->kind != 13u &&
                pl->kind != 15u && pl->kind != 16u) {
                continue;
            }
            const PlayerCensus c = player_census(w, pl);
            const auto& [cities, ships, freight, soldiers, pop, h_lv, blds, roads, markets, stands,
                         pubs, farms, work, mines, shipyards, forts, res_done, act_res, know, wood,
                         tools, food, cloth, leather, alc, bricks, salt, iron, spices, tobacco,
                         buy_s, sell_s, wars, trades, income_pm, upkeep_pm, stand_kinds,
                         ascent_blocker] = c;
            mins_out << cur_min << '\t' << w.clock().tick() << '\t' << ps << '\t' << pl->kind
                     << '\t' << static_cast<int>(pl->state) << '\t' << pl->money << '\t' << cities
                     << '\t' << ships << '\t' << freight << '\t' << soldiers << '\t' << pop << '\t'
                     << h_lv[0] << '\t' << h_lv[1] << '\t' << h_lv[2] << '\t' << h_lv[3] << '\t'
                     << h_lv[4] << '\t' << blds << '\t' << roads << '\t' << markets << '\t'
                     << stands << '\t' << pubs << '\t' << farms << '\t' << work << '\t' << mines
                     << '\t' << shipyards << '\t' << forts << '\t' << res_done << '\t' << act_res
                     << '\t' << know << '\t' << wood << '\t' << tools << '\t' << food << '\t'
                     << cloth << '\t' << leather << '\t' << alc << '\t' << bricks << '\t' << salt
                     << '\t' << iron << '\t' << spices << '\t' << tobacco << '\t' << buy_s << '\t'
                     << sell_s << '\t' << wars << '\t' << trades << '\t' << income_pm << '\t'
                     << upkeep_pm << '\t' << stand_kinds << '\t' << ascent_blocker << '\n';
            if ((cur_min % 10u) == 0u || cur_min == opts.minutes || cur_min == 5u) {
                if (pl->kind == 8u || pl->kind == 11u || pl->kind == 12u || pl->kind == 13u) {
                    std::cout << "[m=" << cur_min << " P" << ps << " k" << pl->kind
                              << "] gold=" << pl->money << " c=" << cities << " sh=" << ships
                              << "(fr=" << freight << ") pop=" << pop << " H=[" << h_lv[0] << ","
                              << h_lv[1] << "," << h_lv[2] << "," << h_lv[3] << "," << h_lv[4]
                              << "] bld=" << blds << " rd=" << roads << " st=" << stands
                              << " pub=" << pubs << " fm=" << farms << " wk=" << work
                              << " mn=" << mines << " sy=" << shipyards << " res=" << res_done
                              << " W/T/F=" << wood << "/" << tools << "/" << food << "\n";
                }
            }
        }
    };

    dump_minute(start_tick / 30000u);
    next_min_tick = start_tick + 30000u;

    bool sandbox_kit_granted = false;
    while (w.clock().tick() < start_tick + target_ticks) {
        if (opts.human_cheats && !sandbox_kit_granted) {
            // Once human founds their Capital Kontor, grant sandbox construction materials ONLY
            // (Wood/Tools/Bricks/Marble — never consumer goods, so real production chains & ship
            // trade routes supply Food, Cloth, Leather, Alcohol, Salt, Spices, Tobacco, Wine, etc.).
            for (const auto& oi : w.islands()) {
                if (!oi.has_value()) continue;
                for (const auto& oc : oi->cities) {
                    if (oc.has_value() && oc->owner == human_pid) {
                        sim::sandbox_grant_resources(w, human_pid, 250000, 120u, false);
                        sandbox_kit_granted = true;
                        break;
                    }
                }
                if (sandbox_kit_granted) break;
            }
        }
        if (opts.human_active) {
            hbot.step(w, human_pid);
        }
        (void)w.advance(opts.step_ms);
        if (std::getenv("INV_EVERY") != nullptr) {
            // INV_EVERY=1: check the invariants after every step; name the first failing tick.
            if (const std::string inv = w.check_invariants(); !inv.empty()) {
                std::cerr << "ai-playthrough: INVARIANT FAILURE at tick " << w.clock().tick()
                          << ": " << inv << "\n";
                for (const sim::SimEvent& ev : w.drain_events()) {
                    std::cerr << "  event kind=" << static_cast<int>(ev.kind)
                              << " player=" << ev.player.v << " code=" << ev.code << " at "
                              << ev.x << "," << ev.y << "\n";
                }
                return 1;
            }
        }
        if (const char* tr = std::getenv("CROP_TRACE"); tr != nullptr) {
            // CROP_TRACE=<island>:<tile index>: print every change of that tile's object or phase.
            static std::uint32_t last = 0xFFFFFFFFu;
            const std::string s(tr);
            const auto colon = s.find(':');
            const std::uint32_t ti = static_cast<std::uint32_t>(std::stoul(s.substr(0, colon)));
            const std::uint64_t idx = std::stoull(s.substr(colon + 1));
            for (const auto& oi : w.islands()) {
                if (oi.has_value() && oi->index.v == ti &&
                    idx < std::uint64_t{oi->tiles.width()} * oi->tiles.height()) {
                    const std::uint32_t now = oi->tiles.object(idx) << 8 | oi->tiles.phase(idx);
                    if (now != last) {
                        std::cout << "TRACE tick=" << w.clock().tick() << " o=" << (now >> 8)
                                  << " phase=" << (now & 0xFFu) << " counter=" << (now & 0x3Fu)
                                  << '\n';
                        last = now;
                    }
                }
            }
        }
        for (const sim::SimEvent& ev : w.drain_events()) {
            if (ev.kind == sim::SimEventKind::CommandRejected) {
                ++total_rejects;
                ++rejects_by_player[ev.player.v];
                rej_out << ev.tick << '\t' << (ev.tick / 30000u) << '\t' << ev.player.v << '\t'
                        << ev.code << '\t' << ev.x << '\t' << ev.y << '\t' << std::hex << "0x"
                        << ev.command << std::dec << '\t' << (ev.by_ai ? 1 : 0) << '\n';
                if (ev.by_ai) {
                    ++ai_rejects[{ev.player.v, ev.code, ev.command}];
                }
            }
        }
        if (!w.fault().empty()) {
            std::cerr << "ai-playthrough: WORLD FAULT at tick " << w.clock().tick() << ": "
                      << w.fault() << "\n";
            return 1;
        }
        if (w.clock().tick() >= next_min_tick) {
            const std::uint64_t cur_m = w.clock().tick() / 30000u;
            if (opts.hash_every_minute) {
                std::cout << "HASH m=" << cur_m << ' ' << std::hex << w.state_hash() << std::dec
                          << '\n';
            }
            dump_minute(cur_m);
            if (cur_m % 5u == 0u) {
                // Crop census: field tile objects (ids 700-760) by owning player and id.
                std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint64_t> crops;
                for (const auto& oi : w.islands()) {
                    if (!oi.has_value()) continue;
                    const std::uint64_t n = std::uint64_t{oi->tiles.width()} * oi->tiles.height();
                    for (std::uint64_t i = 0; i < n; ++i) {
                        const std::uint32_t o = oi->tiles.object(i);
                        if (o < 700u || o > 760u) continue;
                        std::uint32_t pl = 99u;
                        for (const auto& oc : oi->cities) {
                            if (oc.has_value() && oc->number.v == oi->tiles.owner(i)) pl = oc->owner.v;
                        }
                        ++crops[{pl, o}];
                    }
                }
                static bool params_done = false;
                for (std::uint32_t id = 700u; !params_done && id <= 760u; ++id) {
                    const auto* ct = w.types().find(sim::TypeId{id});
                    if (ct == nullptr || (ct->prod.growth_period == 0u && ct->prod.prodtype != "ROHSTOFF")) continue;
                    const auto& pp = ct->prod;
                    std::cout << "CROPTYPE " << id << ' ' << pp.prodtype << " S=" << pp.stages
                              << " k=" << pp.stage_shift << " P=" << pp.growth_period << " ripe_s="
                              << (std::uint64_t{pp.stages} << pp.stage_shift) * (pp.growth_period / 2u) / 500u
                              << " clim=0x" << std::hex
                              << (ct->head_raw.size() > 0x13 ? int(ct->head_raw[0x13]) : -1)
                              << std::dec << " dry=" << (ct->head_raw.size() > 0x27 ? ct->head_raw[0x26] | ct->head_raw[0x27] << 8 : -1)
                              << '\n';
                }
                params_done = true;
                std::cout << "CROPS m=" << cur_m;
                for (const auto& [key, c] : crops) {
                    const auto* ct = w.types().find(sim::TypeId{key.second});
                    std::cout << " P" << key.first << ':' << key.second << '=' << c
                              << (ct != nullptr && ct->prod.prodtype == "ROHSTOFF" ? "R" : "");
                }
                std::cout << '\n';
            }
            // Save Early (m=15) and Mid (m=60) checkpoints alongside final --save-out
            if (!opts.save_out.empty() && (cur_m == 15u || cur_m == 60u)) {
                const auto cp_bytes = w.save();
                std::ofstream cp_out(opts.save_out + ".m" + std::to_string(cur_m), std::ios::binary);
                cp_out.write(reinterpret_cast<const char*>(cp_bytes.data()),
                             static_cast<std::streamsize>(cp_bytes.size()));
            }
            if (opts.ai_boom) {
                for (std::uint32_t p = 1; p <= opts.players; ++p) {
                    if (w.players().find(sim::PlayerId{p}) != nullptr) {
                        sim::sandbox_grant_resources(w, sim::PlayerId{p}, 1000000, 200u, true);
                    }
                }
            }
            next_min_tick += 30000u;
        }
    }

    const std::string inv = w.check_invariants();
    if (!inv.empty()) {
        std::cerr << "ai-playthrough: INVARIANT FAILURE: " << inv << "\n";
        return 1;
    }

    // Diagnostic house-need inspector when running `--minutes 0 --load-save <file>`
    if (opts.minutes == 0u && !opts.load_save.empty()) {
        const auto goods = w.types().goods_table();
        for (const auto& oi : w.islands()) {
            if (!oi.has_value()) continue;
            for (const auto& oc : oi->cities) {
                if (!oc.has_value()) continue;
                const auto* pl = w.players().find(oc->owner);
                std::uint32_t hcnt = 0;
                const sim::Building* sample_h = nullptr;
                for (const auto& l : oc->index.lists) {
                    for (const auto& bs : l.slots) {
                        if (bs.has_value() && std::holds_alternative<sim::House>(bs->payload)) {
                            ++hcnt;
                            if (sample_h == nullptr) sample_h = &*bs;
                        }
                    }
                }
                if (hcnt == 0u || sample_h == nullptr) continue;
                const auto& hs = std::get<sim::House>(sample_h->payload);
                const auto* hbt = w.types().find(sample_h->type);
                const auto grp = hbt ? sim::house_group(w.config(), hbt->prodtype) : std::nullopt;
                auto st_ton = [&](std::size_t g) -> std::uint32_t {
                    return g < oc->stock.stock.size() ? (oc->stock.stock[g] / 256u) : 0u;
                };
                std::cout << "INSPECT P" << oc->owner.v << " isl=" << oi->index.v << " c=" << oc->number.v
                          << " pflags=0x" << std::hex << (pl ? pl->flags : 0u) << std::dec
                          << " hcnt=" << hcnt << " sample_tid=" << sample_h->type.v
                          << " res=" << (hs.residents_64 / 64) << " e=" << hs.e
                          << " W=" << st_ton(42) << " T=" << st_ton(41)
                          << " F=" << st_ton(26) << " C=" << st_ton(33)
                          << " A=" << st_ton(29) << " B=" << st_ton(43) << "\n";
                if (grp.has_value()) {
                    const auto pv = w.types().population_view(*grp, w.config());
                    if (pv.ok() && pv.value().group != nullptr) {
                        std::cout << "  needs:";
                        for (std::size_t j = 0; j < pv.value().group->needs.size() && j < hs.stock.size(); ++j) {
                            const auto& nd = pv.value().group->needs[j];
                            const std::int64_t denom = std::max<std::int64_t>(1, std::int64_t{hs.e} * nd.menge);
                            const std::int64_t sc = (1536LL * hs.stock[j]) / denom;
                            const std::string gname = nd.ware < goods.size() ? goods[nd.ware].name : "?";
                            std::cout << " " << gname << "(f=" << nd.force << ",st="
                                      << (nd.ware < goods.size() ? goods[nd.ware].bau_first : 0u)
                                      << ")=" << sc;
                        }
                        std::cout << "\n";
                    }
                }
            }
        }
    }

    // Production chain & live ship freight-route audit (<prefix>_prod.tsv)
    {
        std::ofstream prod_out(opts.out_prefix + "_prod.tsv");
        prod_out << "player\tisland\tcity\ttype_id\tcls\tx\ty\tin0\tin1\tout0\tout1\tactivity\tblocked\tstatus\tworkers\tcart_path\tin_disc\troad_adj\n";
        std::map<std::uint32_t, std::pair<std::uint32_t, std::uint32_t>> by_type; // {total, active_or_has_out}
        for (const auto& oi : w.islands()) {
            if (!oi.has_value()) continue;
            for (const auto& oc : oi->cities) {
                if (!oc.has_value()) continue;
                // cart_path: a market cart of this city can walk to the producer (OQ-103: roads only).
                std::vector<std::pair<const sim::Building*, const sim::BuildingType*>> mkts;
                for (const auto& l : oc->index.lists) {
                    for (const auto& bs : l.slots) {
                        const auto* t = bs.has_value() ? w.types().find(bs->type) : nullptr;
                        if (t != nullptr && t->cls == sim::RuntimeClass::Market) mkts.emplace_back(&*bs, t);
                    }
                }
                for (const auto& l : oc->index.lists) {
                    for (const auto& bs : l.slots) {
                        if (!bs.has_value()) continue;
                        const auto* bt = w.types().find(bs->type);
                        if (bt == nullptr) continue;
                        bool is_prod = false;
                        std::uint32_t in0 = 0, in1 = 0, out0 = 0, out1 = 0, act = 0, st = 0, wk = 0;
                        bool blk = false;
                        if (const auto* fm = std::get_if<sim::Farm>(&bs->payload)) {
                            is_prod = true; in0 = fm->raw; out0 = fm->out; act = fm->activity;
                            blk = fm->blocked; st = static_cast<std::uint32_t>(fm->status.code); wk = fm->workers_out;
                        } else if (const auto* sf = std::get_if<sim::SmallFarm>(&bs->payload)) {
                            is_prod = true;
                            in0 = sf->raw.size() > 0 ? sf->raw[0] : 0u;
                            in1 = sf->raw.size() > 1 ? sf->raw[1] : 0u;
                            out0 = sf->out.size() > 0 ? sf->out[0] : 0u;
                            out1 = sf->out.size() > 1 ? sf->out[1] : 0u;
                            act = (sf->activity.size() > 0 ? sf->activity[0] : 0u) + (sf->activity.size() > 1 ? sf->activity[1] : 0u);
                            blk = sf->blocked; st = static_cast<std::uint32_t>(sf->status.code);
                        } else if (const auto* ws = std::get_if<sim::Workshop>(&bs->payload)) {
                            is_prod = true;
                            in0 = ws->in.size() > 0 ? ws->in[0] : 0u;
                            in1 = ws->in.size() > 1 ? ws->in[1] : 0u;
                            out0 = ws->out.size() > 0 ? ws->out[0] : 0u;
                            act = ws->activity.size() > 0 ? ws->activity[0] : 0u;
                            blk = ws->blocked; st = static_cast<std::uint32_t>(ws->status.code); wk = ws->carriers_out;
                        } else if (const auto* ww = std::get_if<sim::WeaponsWorkshop>(&bs->payload)) {
                            is_prod = true;
                            in0 = ww->in.size() > 0 ? ww->in[0] : 0u;
                            in1 = ww->in.size() > 1 ? ww->in[1] : 0u;
                            out0 = ww->out.size() > 0 ? ww->out[0] : 0u;
                            out1 = ww->out.size() > 1 ? ww->out[1] : 0u;
                            act = (ww->activity.size() > 0 ? ww->activity[0] : 0u) + (ww->activity.size() > 1 ? ww->activity[1] : 0u);
                            blk = ww->blocked; st = static_cast<std::uint32_t>(ww->status.code); wk = ww->carriers_out;
                        } else if (const auto* mn = std::get_if<sim::Mine>(&bs->payload)) {
                            is_prod = true; out0 = mn->out; act = mn->activity;
                            blk = mn->blocked; st = static_cast<std::uint32_t>(mn->status.code);
                        } else if (bt->cls == sim::RuntimeClass::Hunter) {
                            is_prod = true;
                            if (const auto* hl = w.extension_rules().wildlife.find_lodge(bs->id);
                                hl != nullptr) {
                                in0 = hl->raw;
                                out0 = hl->out[0];
                                out1 = hl->out[1];
                                const int p0 = sim::hunter_lodge_efficiency_pct(*hl, bt, 0u, true);
                                const int p1 = sim::hunter_lodge_efficiency_pct(*hl, bt, 1u, true);
                                act = static_cast<std::uint32_t>((p0 + p1) / 2);
                                wk = hl->workers_out;
                                blk = (act == 0u && hl->workers_out == 0u && hl->out[0] == 0u &&
                                       hl->out[1] == 0u);
                                st = blk ? 1u : 0u;
                            } else {
                                // Legacy fallback when wildlife extension is inactive.
                                const auto h = w.extension_rules().hunting.report(bs->id, w.clock().tick());
                                out0 = h.food_88;
                                out1 = h.hides_88;
                                act = (h.food_pct + h.hides_pct) / 2u;
                                st = static_cast<std::uint32_t>(h.status);
                                blk = h.status == sim::HuntStatus::NoHabitat ||
                                      h.status == sim::HuntStatus::Blocked ||
                                      h.status == sim::HuntStatus::Depleted ||
                                      h.status == sim::HuntStatus::StorageFull;
                                wk = h.status == sim::HuntStatus::Hunting ||
                                     h.status == sim::HuntStatus::Returning ||
                                     h.status == sim::HuntStatus::Searching ? 1u : 0u;
                            }
                        } else if (bt->cls == sim::RuntimeClass::Whaler ||
                                   bt->cls == sim::RuntimeClass::Quarry ||
                                   sim::is_siege_works_building(*bt)) {
                            is_prod = true; act = 1u;
                        }
                        if (!is_prod) continue;
                        int cart_path = 0;
                        const auto entrances = sim::entrance_walk_points(*bs, *bt);
                        const auto [fw, fh] = sim::footprint(*bt, bs->rotation);
                        const std::int32_t x1 = bs->x + static_cast<std::int32_t>(fw) - 1;
                        const std::int32_t y1 = bs->y + static_cast<std::int32_t>(fh) - 1;
                        int in_disc = 0, road_adj = 0;
                        for (const auto& [m, mt] : mkts) {
                            const auto a = sim::search_area(*m, *mt);
                            if (a.contains(bs->x, bs->y) && a.contains(x1, bs->y) && a.contains(bs->x, y1) &&
                                a.contains(x1, y1)) in_disc = 1;
                        }
                        auto road_at = [&](std::int32_t tx, std::int32_t ty) {
                            const auto idx = oi->tile_index(tx, ty);
                            if (idx == sim::kNoSlot || oi->tiles.object(idx) == 0u) return false;
                            const auto* rt = w.types().find(sim::TypeId{oi->tiles.object(idx)});
                            return rt != nullptr && sim::is_land_road(*rt);
                        };
                        for (std::int32_t tx = bs->x - 1; tx <= x1 + 1; ++tx) {
                            if (road_at(tx, bs->y - 1) || road_at(tx, y1 + 1)) road_adj = 1;
                        }
                        for (std::int32_t ty = bs->y; ty <= y1; ++ty) {
                            if (road_at(bs->x - 1, ty) || road_at(x1 + 1, ty)) road_adj = 1;
                        }
                        for (const auto& [m, mt] : mkts) {
                            const auto* ft = mt->prod.figure_ids.empty()
                                                 ? nullptr
                                                 : w.types().find_figure_type(mt->prod.figure_ids[0]);
                            for (const auto& e : entrances) {
                                if (ft != nullptr && cart_path == 0 &&
                                    sim::path_home(*oi, w.types(), *m, *mt,
                                                   sim::subcell_centre(e.tile, e.col, e.row), ft->layer)) {
                                    cart_path = 1;
                                }
                            }
                        }
                        prod_out << oc->owner.v << '\t' << oi->index.v << '\t' << oc->number.v << '\t'
                                 << bs->type.v << '\t' << static_cast<int>(bt->cls) << '\t'
                                 << bs->x << '\t' << bs->y << '\t' << in0 << '\t' << in1 << '\t'
                                 << out0 << '\t' << out1 << '\t' << act << '\t' << (blk ? 1 : 0) << '\t'
                                 << st << '\t' << wk << '\t' << cart_path << '\t' << in_disc << '\t' << road_adj << '\n';
                        auto& entry = by_type[bs->type.v];
                        ++entry.first;
                        if (act > 0u || out0 > 0u || out1 > 0u || !blk) ++entry.second;
                    }
                }
            }
        }
        for (const auto& sl : w.figures().list.slots) {
            if (sl.has_value() && !sl->expiry_stamp.has_value() && sl->freight.has_value()) {
                const auto& fr = *sl->freight;
                std::uint32_t cargo_t = 0;
                for (const auto& h : sl->holds) cargo_t += static_cast<std::uint32_t>(h.amount_88 / sim::kTon);
                std::cout << "FREIGHT_ROUTE P" << sl->owner.v << " ship=" << sl->id.v
                          << " status=" << static_cast<int>(fr.status)
                          << " stop=" << fr.stop_index << "/" << fr.stops.size()
                          << " cargo_t=" << cargo_t << "\n";
            }
        }
    }

    const std::uint64_t final_hash = w.state_hash();
    if (!opts.save_out.empty()) {
        const auto saved = w.save();
        std::ofstream sf(opts.save_out, std::ios::binary);
        sf.write(reinterpret_cast<const char*>(saved.data()),
                 static_cast<std::streamsize>(saved.size()));
        sf.close();
        auto rel = sim::World::load(saved, types, sim::enhanced_seams(w.config()));
        if (!rel.ok() || rel.value().state_hash() != final_hash) {
            std::cerr << "ai-playthrough: SAVE/RELOAD HASH MISMATCH!\n";
            return 1;
        }
    }
    const auto wall_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - wall0)
                             .count();
    const double ai_avg_ms =
        trace_ctx.pass_count > 0u
            ? static_cast<double>(trace_ctx.pass_total_ns) / (1e6 * static_cast<double>(trace_ctx.pass_count))
            : 0.0;
    const double ai_max_ms = static_cast<double>(trace_ctx.pass_max_ns) / 1e6;
    double ai_p50_ms = 0.0, ai_p95_ms = 0.0, ai_p99_ms = 0.0;
    if (!trace_ctx.pass_ns.empty()) {
        std::sort(trace_ctx.pass_ns.begin(), trace_ctx.pass_ns.end());
        auto pct = [&](double q) {
            const std::size_t idx = std::min<std::size_t>(
                trace_ctx.pass_ns.size() - 1u,
                static_cast<std::size_t>(q * static_cast<double>(trace_ctx.pass_ns.size())));
            return static_cast<double>(trace_ctx.pass_ns[idx]) / 1e6;
        };
        ai_p50_ms = pct(0.50);
        ai_p95_ms = pct(0.95);
        ai_p99_ms = pct(0.99);
    }
    const double ai_cpu_ms_per_min =
        opts.minutes > 0u
            ? (static_cast<double>(trace_ctx.pass_total_ns) / 1e6) / static_cast<double>(opts.minutes)
            : 0.0;
    std::cout << "ai-playthrough DONE: minutes=" << opts.minutes << " step_ms=" << opts.step_ms
              << " wall_ms=" << wall_ms << " tasks=" << trace_ctx.total_tasks
              << " rejects=" << total_rejects << " ai_active_passes=" << trace_ctx.pass_count
              << " ai_pass_avg_ms=" << std::fixed << std::setprecision(4) << ai_avg_ms
              << " ai_pass_p50_ms=" << std::setprecision(3) << ai_p50_ms
              << " ai_pass_p95_ms=" << ai_p95_ms << " ai_pass_p99_ms=" << ai_p99_ms
              << " ai_pass_max_ms=" << ai_max_ms
              << " ai_cpu_ms_per_sim_min=" << std::setprecision(2) << ai_cpu_ms_per_min
              << " hash=" << hex64(final_hash) << "\n";
    for (const auto& [pid, cnt] : rejects_by_player) {
        std::cout << "  rejects P" << pid << ": " << cnt << "\n";
    }
    for (const auto& [key, cnt] : ai_rejects) {
        const auto& [pid, code, command] = key;
        std::cout << "  ai rejects P" << pid << " code=" << code << " ("
                  << sim::reject_name(static_cast<sim::Reject>(code)) << ") command=0x" << std::hex
                  << command << std::dec << ": " << cnt << "\n";
    }
    return 0;
}

void usage() {
    std::cerr << "usage: anno-sim-replay "
                 "<run|hashes|first-diff|tree|golden|scenario|population|measure|join> ...\n"
                 "  run <log>\n"
                 "  hashes <log>\n"
                 "  first-diff <a> <b>\n"
                 "  tree <log> [--entry N] [--depth D] [--dump-scope PATH]\n"
                 "  golden <log>\n"
                 "  scenario <file.sze> [--ticks N] [--step-ms M]   (the registry of "
                 "ANNO1503_GAME_DIR)\n"
                 "  population <file.sze> [--seconds S,S,..] [--step-ms M] [--house-updates]\n"
                 "    (seconds strictly increasing, default 0,10,30,60; step-ms default 10, the\n"
                 "    play mode's own step at 100% speed; house-updates off by default, a\n"
                 "    measurement setting, not a sim change; exits 1 if check_invariants reports\n"
                 "    a problem at any checkpoint, after printing it; W4-NEXT-2 X)\n"
                 "      residents and the town-store total (every city, every player), at each\n"
                 "      game-second checkpoint. A refused load/create is reported, not guessed.\n"
                 "  measure <file.sze|synthetic> [--ticks N] [--reps R]\n"
                 "      N default 30000, R default 50; hash times in us, clean then\n"
                 "      one dirty chunk per island. synthetic needs no game files.\n"
                 "  state <save> --summary\n"
                 "      One line per party of a saved game (.o153save or a sim save): money,\n"
                 "      cities, ships, people, houses per tier, buildings, research, wars.\n"
                 "      Needs ANNO1503_GAME_DIR.\n"
                 "  join <file.sze|synthetic> [--ticks N] [--reps R] [--warmup W]\n"
                 "      [--catchup T] [--replay-reps N]\n"
                 "      Times World::load of an in-memory save, then run_turn.\n"
                 "      N ticks default 30000, R and replay reps default 5, warmup 1,\n"
                 "      catch-up turns 20. Age is advance(100). A turn is 10x10 ms.\n"
                 "      synthetic needs no game files. A failed check prints no times.\n";
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args(argv + 1, argv + argc);
    if (args.empty()) {
        usage();
        return 2;
    }
    const std::string& sub = args[0];
    if (sub == "run" && args.size() == 2) {
        return cmd_run(args[1]);
    }
    if (sub == "hashes" && args.size() == 2) {
        return cmd_hashes(args[1]);
    }
    if (sub == "first-diff" && args.size() == 3) {
        return cmd_first_diff(args[1], args[2]);
    }
    if (sub == "golden" && args.size() == 2) {
        return cmd_golden(args[1]);
    }
    if (sub == "tree" && args.size() >= 2) {
        std::size_t entry = ~std::size_t{0};
        std::uint32_t depth = 8;
        std::string dump_scope;
        for (std::size_t i = 2; i < args.size(); ++i) {
            if (args[i] == "--entry" && i + 1 < args.size()) {
                // An entry beyond the log applies the whole log (tree_at), so any u64
                // is meaningful; on a 32-bit size_t a larger value saturates.
                const auto v = parse_u64(args[++i]);
                if (!v) {
                    std::cerr << "bad --entry value '" << args[i]
                              << "': expected a non-negative decimal integer\n";
                    usage();
                    return 2;
                }
                entry = static_cast<std::size_t>(
                    std::min<std::uint64_t>(*v, std::numeric_limits<std::size_t>::max()));
            } else if (args[i] == "--depth" && i + 1 < args.size()) {
                const auto v = parse_u64(args[++i]);
                if (!v || *v > std::numeric_limits<std::uint32_t>::max()) {
                    std::cerr << "bad --depth value '" << args[i]
                              << "': expected a decimal integer from 0 to 4294967295\n";
                    usage();
                    return 2;
                }
                depth = static_cast<std::uint32_t>(*v);
            } else if (args[i] == "--dump-scope" && i + 1 < args.size()) {
                dump_scope = args[++i];
            } else {
                usage();
                return 2;
            }
        }
        return cmd_tree(args[1], entry, depth, dump_scope);
    }
    if (sub == "scenario" && args.size() >= 2) {
        std::uint64_t ticks = 0;
        std::uint32_t step_ms = 100;
        for (std::size_t i = 2; i < args.size(); ++i) {
            if (args[i] == "--ticks" && i + 1 < args.size()) {
                const auto v = parse_u64(args[++i]);
                if (!v) {
                    std::cerr << "bad --ticks value '" << args[i]
                              << "': expected a non-negative decimal integer\n";
                    usage();
                    return 2;
                }
                ticks = *v;
            } else if (args[i] == "--step-ms" && i + 1 < args.size()) {
                const auto v = parse_u64(args[++i]);
                if (!v || *v == 0 || *v > std::numeric_limits<std::uint32_t>::max()) {
                    std::cerr << "bad --step-ms value '" << args[i]
                              << "': expected a decimal integer from 1 to 4294967295\n";
                    usage();
                    return 2;
                }
                step_ms = static_cast<std::uint32_t>(*v);
            } else {
                usage();
                return 2;
            }
        }
        return cmd_scenario(args[1], ticks, step_ms);
    }
    if (sub == "population" && args.size() >= 2) {
        std::vector<std::uint64_t> seconds = {0, 10, 30, 60};
        // F5: 10, the play mode's own step at 100% speed (sim::multiplayer_step_ms(100),
        // sim_test.cpp:159) - the default was 100, which is not what "normal speed" measures.
        std::uint32_t step_ms = 10;
        bool house_updates = false;
        for (std::size_t i = 2; i < args.size(); ++i) {
            if (args[i] == "--seconds" && i + 1 < args.size()) {
                seconds.clear();
                std::string_view rest = args[++i];
                while (!rest.empty()) {
                    const auto comma = rest.find(',');
                    const std::string_view part = rest.substr(0, comma);
                    const auto v = parse_u64(std::string(part));
                    if (!v) {
                        std::cerr << "bad --seconds value '" << part
                                  << "': expected comma-separated non-negative integers\n";
                        usage();
                        return 2;
                    }
                    seconds.push_back(*v);
                    if (comma == std::string_view::npos) {
                        break;
                    }
                    rest = rest.substr(comma + 1);
                }
            } else if (args[i] == "--step-ms" && i + 1 < args.size()) {
                const auto v = parse_u64(args[++i]);
                if (!v || *v == 0 || *v > std::numeric_limits<std::uint32_t>::max()) {
                    std::cerr << "bad --step-ms value '" << args[i]
                              << "': expected a decimal integer from 1 to 4294967295\n";
                    usage();
                    return 2;
                }
                step_ms = static_cast<std::uint32_t>(*v);
            } else if (args[i] == "--house-updates") {
                house_updates = true;
            } else {
                usage();
                return 2;
            }
        }
        return cmd_population(args[1], seconds, step_ms, house_updates);
    }
    if (sub == "measure" && args.size() >= 2) {
        std::uint64_t ticks = 30000;
        std::uint64_t reps = 50;
        for (std::size_t i = 2; i < args.size(); ++i) {
            if (args[i] == "--ticks" && i + 1 < args.size()) {
                const auto v = parse_u64(args[++i]);
                if (!v) {
                    std::cerr << "bad --ticks value '" << args[i]
                              << "': expected a non-negative decimal integer\n";
                    usage();
                    return 2;
                }
                ticks = *v;
            } else if (args[i] == "--reps" && i + 1 < args.size()) {
                const auto v = parse_u64(args[++i]);
                if (!v || *v == 0) {
                    std::cerr << "bad --reps value '" << args[i]
                              << "': expected a decimal integer from 1\n";
                    usage();
                    return 2;
                }
                reps = *v;
            } else {
                usage();
                return 2;
            }
        }
        return cmd_measure(args[1], ticks, reps);
    }
    if (sub == "wrap-save" && args.size() >= 3) {
        // A raw sim save of an ai-playthrough (endless world) into the game's .o153save, which
        // also carries the island placement: regenerated from the same seed and sizes.
        sim::EndlessGenParams ep;
        ep.human_count = 1;
        ep.island_density = sim::GenIslandDensity::Normal;
        ep.start_mode = sim::GenStartMode::Spread;
        ep.enhanced_rules = true;
        ep.seed = 1503;
        ep.player_count = 4;
        std::string game_dir;
        if (const char* e = std::getenv("ANNO1503_GAME_DIR"); e != nullptr) {
            game_dir = e;
        }
        auto size_of = [](const std::string& v) -> std::uint8_t {
            return v == "small" ? 0 : v == "large" ? 2 : v == "huge" ? 3 : 1;
        };
        for (std::size_t i = 3; i + 1 < args.size(); i += 2) {
            if (args[i] == "--seed") {
                ep.seed = static_cast<std::uint32_t>(std::stoul(args[i + 1]));
            } else if (args[i] == "--players") {
                ep.player_count = static_cast<std::uint32_t>(std::stoul(args[i + 1]));
            } else if (args[i] == "--map-size") {
                ep.map_size = static_cast<sim::GenMapSize>(size_of(args[i + 1]));
            } else if (args[i] == "--island-size") {
                ep.island_size = static_cast<sim::GenIslandSize>(size_of(args[i + 1]));
            } else if (args[i] == "--game-dir") {
                game_dir = args[i + 1];
            }
        }
        std::ifstream in(args[1], std::ios::binary);
        const std::vector<std::uint8_t> sim_bytes((std::istreambuf_iterator<char>(in)),
                                                  std::istreambuf_iterator<char>());
        auto gen = anno::sim_load::create_endless_world(game_dir, ep);
        if (sim_bytes.empty() || !gen.ok()) {
            std::cerr << "wrap-save: " << (gen.ok() ? "empty input" : gen.error()) << '\n';
            return 1;
        }
        // Same layout as GameSessionDriver::save_game_file (magic "153S", version 1).
        anno::net::WireWriter w;
        w.u32(0x53333531u);
        w.u32(1u);
        w.u8(0u); // MapOrigin::Endless
        w.u8(1u); // enhanced rules
        w.u32(1u); // local player
        w.str("Endless Archipelago (Seed " + std::to_string(ep.seed) + ")");
        w.str("");
        const auto& g = gen.value();
        std::vector<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t, std::string>> placed;
        for (const auto& [num, path] : g.island_template_paths) {
            for (const auto& link : g.generated.loaded.links) {
                if (link.number == num) {
                    placed.emplace_back(num, static_cast<std::uint32_t>(link.x),
                                        static_cast<std::uint32_t>(link.y), path.string());
                    break;
                }
            }
        }
        w.u32(static_cast<std::uint32_t>(placed.size()));
        for (const auto& [num, x, y, path] : placed) {
            w.u32(num);
            w.u32(x);
            w.u32(y);
            w.str(path);
        }
        w.u32(0u); // scenario links
        w.u32(static_cast<std::uint32_t>(sim_bytes.size()));
        w.raw(sim_bytes);
        std::ofstream out(args[2], std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(w.data().data()),
                  static_cast<std::streamsize>(w.data().size()));
        return out ? 0 : 1;
    }
    if (sub == "ai-playthrough") {
        AiPlaythroughOpts o;
        if (const char* env_dir = std::getenv("ANNO1503_GAME_DIR");
            env_dir != nullptr && *env_dir != '\0') {
            o.game_dir = env_dir;
        }
        for (std::size_t i = 1; i < args.size(); ++i) {
            if (args[i] == "--game-dir" && i + 1 < args.size()) {
                o.game_dir = args[++i];
            } else if (args[i] == "--scenario" && i + 1 < args.size()) {
                o.scenario_path = args[++i];
            } else if (args[i] == "--load-save" && i + 1 < args.size()) {
                o.load_save = args[++i];
            } else if (args[i] == "--save-out" && i + 1 < args.size()) {
                o.save_out = args[++i];
            } else if (args[i] == "--out-prefix" && i + 1 < args.size()) {
                o.out_prefix = args[++i];
            } else if (args[i] == "--minutes" && i + 1 < args.size()) {
                if (const auto v = parse_u64(args[++i])) {
                    o.minutes = *v;
                }
            } else if (args[i] == "--step-ms" && i + 1 < args.size()) {
                if (const auto v = parse_u64(args[++i]); v && *v > 0) {
                    o.step_ms = static_cast<std::uint32_t>(*v);
                }
            } else if (args[i] == "--seed" && i + 1 < args.size()) {
                if (const auto v = parse_u64(args[++i])) {
                    o.seed = static_cast<std::uint32_t>(*v);
                }
            } else if (args[i] == "--hash-every-minute") {
                o.hash_every_minute = true;
            } else if (args[i] == "--ai-mode" && i + 1 < args.size()) {
                const std::string& m = args[++i];
                if (m != "original" && m != "improved") {
                    std::cerr << "ai-playthrough: --ai-mode is original or improved\n";
                    return 2;
                }
                o.ai_mode = m == "improved" ? std::uint8_t{1} : std::uint8_t{0};
            } else if (args[i] == "--no-ai-subsidy") {
                o.ai_subsidy = false;
            } else if (args[i] == "--phase" && i + 1 < args.size()) {
                if (const auto v = parse_u64(args[++i])) {
                    o.phase = static_cast<std::uint32_t>(*v);
                }
            } else if (args[i] == "--players" && i + 1 < args.size()) {
                if (const auto v = parse_u64(args[++i])) {
                    o.players = static_cast<std::uint32_t>(*v);
                }
            } else if (args[i] == "--pirates" && i + 1 < args.size()) {
                const std::string p = args[++i];
                if (p == "none") {
                    o.pirates = sim::GenPirates::None;
                } else if (p == "aggressive") {
                    o.pirates = sim::GenPirates::Aggressive;
                } else {
                    o.pirates = sim::GenPirates::Mild;
                }
            } else if (args[i] == "--no-human") {
                o.human_active = false;
            } else if (args[i] == "--all-ai") {
                o.all_ai = true;
                o.human_active = false;
            } else if (args[i] == "--human-cheats") {
                o.human_cheats = true;
            } else if (args[i] == "--ai-boom") {
                o.ai_boom = true;
            } else if ((args[i] == "--map-size" || args[i] == "--island-size") &&
                       i + 1 < args.size()) {
                const bool map = args[i] == "--map-size";
                const std::string v = args[++i];
                const std::uint8_t k = v == "small" ? 0 : v == "large" ? 2 : v == "huge" ? 3 : 1;
                if (map) {
                    o.map_size = static_cast<sim::GenMapSize>(k);
                } else {
                    o.island_size = static_cast<sim::GenIslandSize>(k);
                }
            } else {
                std::cerr << "ai-playthrough: unknown arg " << args[i] << "\n";
                return 2;
            }
        }
        return cmd_ai_playthrough(o);
    }
    if (sub == "economy-table") {
        std::string gdir;
        if (const char* env_dir = std::getenv("ANNO1503_GAME_DIR");
            env_dir != nullptr && *env_dir != '\0') {
            gdir = env_dir;
        }
        for (std::size_t i = 1; i < args.size(); ++i) {
            if (args[i] == "--game-dir" && i + 1 < args.size()) {
                gdir = args[++i];
            }
        }
        return cmd_economy_table(gdir);
    }
    if (sub == "state" && args.size() == 3 && args[2] == "--summary") {
        return cmd_state_summary(args[1]);
    }
    if (sub == "join" && args.size() >= 2) {
        std::uint64_t ticks = 30000;
        std::uint64_t reps = 5;
        std::uint64_t warmup = 1;
        std::uint64_t catchup = 20;
        std::uint64_t replay_reps = 5;
        for (std::size_t i = 2; i < args.size(); ++i) {
            const auto take = [&](const char* flag, std::uint64_t& dest, bool allow_zero) -> int {
                if (args[i] != flag) {
                    return 0;
                }
                if (i + 1 >= args.size()) {
                    usage();
                    return 2;
                }
                const auto v = parse_u64(args[++i]);
                if (!v || (!allow_zero && *v == 0)) {
                    std::cerr << "bad " << flag << " value '" << args[i] << "': expected a decimal "
                              << (allow_zero ? "integer from 0\n" : "integer from 1\n");
                    usage();
                    return 2;
                }
                dest = *v;
                return 1;
            };
            int taken = 0;
            if (args[i] == "--ticks") {
                taken = take("--ticks", ticks, true);
            } else if (args[i] == "--reps") {
                taken = take("--reps", reps, false);
            } else if (args[i] == "--warmup") {
                taken = take("--warmup", warmup, true);
            } else if (args[i] == "--catchup") {
                taken = take("--catchup", catchup, false);
            } else if (args[i] == "--replay-reps") {
                taken = take("--replay-reps", replay_reps, false);
            } else {
                usage();
                return 2;
            }
            if (taken == 2) {
                return 2;
            }
        }
        return cmd_join(args[1], ticks, warmup, reps, catchup, replay_reps);
    }
    usage();
    return 2;
}
