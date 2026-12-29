#include <algorithm>
#include <array>

#include <anno/sim/hash.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/world_gen.hpp>

namespace anno::sim {

namespace {

struct SplitMix {
    std::uint64_t state = 1;
    explicit SplitMix(std::uint64_t seed) : state(seed == 0 ? 0x9E3779B97F4A7C15ULL : seed) {}
    std::uint64_t next() {
        std::uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }
    std::uint32_t range(std::uint32_t bound) {
        return bound == 0 ? 0 : static_cast<std::uint32_t>(next() % bound);
    }
};

struct IslandRect {
    std::uint32_t x = 0, y = 0, w = 0, h = 0;
    std::uint8_t climate = 2;
};

bool overlaps_with_margin(const IslandRect& a, const IslandRect& b, std::uint32_t margin) {
    return !(a.x + a.w + margin <= b.x || b.x + b.w + margin <= a.x ||
             a.y + a.h + margin <= b.y || b.y + b.h + margin <= a.y);
}

std::uint8_t climate_for_y(std::uint32_t y_center, std::uint32_t edge, SplitMix& rng) {
    const std::uint32_t permille = (y_center * 1000u) / std::max(edge, 1u);
    const int jitter = static_cast<int>(rng.range(90)) - 45;
    const int pos = std::clamp(static_cast<int>(permille) + jitter, 0, 999);
    if (pos < 160) {
        return 0; // Polar
    }
    if (pos < 260) {
        return 1; // Tundra
    }
    if (pos < 520) {
        return 2; // Nord
    }
    if (pos < 660) {
        return 3; // Prairie
    }
    if (pos < 800) {
        return 4; // Jungle
    }
    return 5; // Steppe
}

std::uint32_t clamp_valid_size_for_climate(std::uint8_t climate, std::uint32_t want,
                                           bool enhanced) {
    if (enhanced) {
        if (climate == 0) {
            return std::min<std::uint32_t>(want, 128u); // Polar stays compact ice islands
        }
        if (climate == 1 && want < 80u) {
            return 80u; // Tundra has no 64 templates
        }
        return want; // Authentic compositor supports 384/448 super-continents & Prairie 256+
    }
    if (climate == 0 || climate == 3) {
        return want >= 256 ? 128 : want; // Polar & Prairie have no 256 templates
    }
    if (climate == 1 && want < 80) {
        return 80; // Tundra has no 64 templates
    }
    return want;
}

std::string dummy_rel_for(std::uint8_t climate, std::uint32_t sz) {
    static constexpr std::array<const char*, 6> kFolder = {"Polar",   "Tundra",    "Nord",
                                                           "Praerie", "Dschungel", "Steppe"};
    static constexpr std::array<const char*, 6> kPrefix = {"Po", "T", "N", "Pr", "D", "S"};
    const std::size_t c = std::min<std::size_t>(climate, 5);
    std::string s = std::to_string(sz);
    while (s.size() < 3) {
        s.insert(s.begin(), '0');
    }
    return std::string("Islands\\") + kFolder[c] + "\\" + kPrefix[c] + "_" + s + "x" + s +
           "_Dummy.scp";
}

} // namespace

std::uint64_t isqrt_u64(std::uint64_t n) {
    if (n < 2) {
        return n;
    }
    std::uint64_t x = n;
    std::uint64_t y = (x + 1) >> 1;
    while (y < x) {
        x = y;
        y = (x + n / x) >> 1;
    }
    return x;
}

std::uint32_t scaled_world_edge(std::uint32_t player_count, GenMapSize map_size) {
    const std::uint32_t n = std::clamp<std::uint32_t>(player_count, 1, kMaxEndlessPlayers);
    std::uint64_t base_4p = 1024;
    switch (map_size) {
    case GenMapSize::Small:
        base_4p = 800;
        break;
    case GenMapSize::Medium:
        base_4p = 1024;
        break;
    case GenMapSize::Large:
        base_4p = 1280;
        break;
    case GenMapSize::Huge:
        base_4p = 1792;
        break;
    }
    const std::uint64_t scale_n = std::max<std::uint64_t>(n, 4);
    const std::uint64_t raw = (isqrt_u64(base_4p * base_4p * scale_n) + 1) / 2;
    const std::uint64_t aligned = ((raw + 7) / 8) * 8;
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(aligned, kWorldEdgeBound));
}

Rules enhanced_mode_rules(std::vector<std::string> city_names) {
    Rules r;
    r.house_updates = true;
    r.city_booking = true;
    r.forestry_claim_hygiene = true;
    r.forestry_skip_uncuttable = true;
    r.road_require_land_level = true;
    r.road_preserve_nonroad_pieces = true;
    r.enforce_research = true;
    r.city_names = std::move(city_names);
    return r;
}

ExtensionContext enhanced_mode_extensions() {
    ExtensionContext ext;
    ext.fisher_rules.enabled = 1;
    ext.storage_rules.enabled = 1;
    ext.road_rules.enabled = 1;
    ext.road_rules.figure_veto = 0; // Allow placing roads underneath units/carts
    return ext;
}

formats::Result<GeneratedEndlessSpec, std::string>
generate_endless_world(const EndlessGenParams& params, const TypeRegistry& types,
                       const SimConfig& config) {
    if (params.player_count == 0 || params.player_count > kMaxEndlessPlayers) {
        return std::string("player_count must be between 1 and 12");
    }

    const std::uint32_t edge = scaled_world_edge(params.player_count, params.map_size);
    SplitMix rng((static_cast<std::uint64_t>(params.seed) << 16) ^
                 (static_cast<std::uint64_t>(params.player_count) << 8) ^
                 (static_cast<std::uint64_t>(params.map_size) << 4) ^
                 (static_cast<std::uint64_t>(params.island_size) << 2) ^
                 static_cast<std::uint64_t>(params.island_density));

    GeneratedEndlessSpec out;
    out.world_edge = edge;

    auto& spec = out.loaded.spec;
    spec.script_context = ScriptContext::ExplicitNone;
    spec.seed = params.seed + params.rng_offset;
    spec.settings.world_width = edge;
    spec.settings.world_height = edge;
    spec.settings.speed_percent = 100;
    const WorldChoices choices = params.choices.valid() ? params.choices : WorldChoices{};
    spec.settings.prop2 = choices.ai_difficulty;
    spec.settings.prop10 = choices.prices;
    if (choices.endless_ore != 0u) {
        spec.settings.prop14 = 1; // the base game's edition value: no deposit depletes
    }

    // 1. Choose target island count and size mix scaled to player count & options.
    const std::uint32_t eff_players = std::max<std::uint32_t>(params.player_count, 4);
    std::uint32_t target_links = (24u * eff_players) / 4u;
    if (params.island_density == GenIslandDensity::Few) {
        target_links = (target_links * 3u) / 4u;
    } else if (params.island_density == GenIslandDensity::Many) {
        target_links = (target_links * 5u) / 4u;
    }
    const std::uint32_t max_links = params.player_count > 8u ? 96u : 72u;
    target_links = std::clamp<std::uint32_t>(target_links, 14, max_links);

    const bool enhanced = params.enhanced_rules;
    std::vector<std::uint32_t> sizes;
    sizes.reserve(target_links);
    std::uint32_t n448 = 0, n384 = 0, n256 = 0, n128 = 0, n80 = 0;
    if (params.island_size == GenIslandSize::Huge) {
        // Enhanced Mode Huge islands feature massive 448x448 (~3.06x area of vanilla 256x256)
        // and 384x384 (~2.25x area) authentic super-continents plus 256x256 islands and zero 64x64
        // scraps.
        const std::uint32_t total_big = std::max<std::uint32_t>(
            std::max<std::uint32_t>(8u, params.player_count + 3u), (target_links * 58u) / 100u);
        if (enhanced) {
            if (edge >= 1536u) {
                n448 = std::min<std::uint32_t>(
                    total_big, std::max<std::uint32_t>(params.player_count, total_big / 2u));
                const std::uint32_t rem = total_big - n448;
                n384 = std::min<std::uint32_t>(rem, std::max<std::uint32_t>(2u, rem / 2u));
            } else if (edge >= 1280u) {
                n448 = std::min<std::uint32_t>(2u, total_big);
                n384 = std::min<std::uint32_t>(3u, total_big - n448);
            } else {
                // On 1024x1024 Medium maps, place 1 flagship 384x384 continent with plenty of
                // 256x256 islands so total >=256 count strictly exceeds Large maps.
                n384 = std::min<std::uint32_t>(1u, total_big);
            }
            n256 = total_big - n448 - n384;
        } else {
            n256 = total_big;
        }
        n128 = (target_links * 36u) / 100u;
        n80 = target_links > (total_big + n128) ? (target_links - total_big - n128) : 0u;
    } else if (params.island_size == GenIslandSize::Large) {
        n256 = std::max<std::uint32_t>(std::max<std::uint32_t>(3u, params.player_count),
                                       (target_links * 24u) / 100u);
        n128 = (target_links * 44u) / 100u;
        n80 = target_links > (n256 + n128) ? ((target_links - n256 - n128) * 7u) / 10u : 0u;
    } else if (params.island_size == GenIslandSize::Medium) {
        n256 = std::max<std::uint32_t>(2u, target_links / 10u);
        n128 = (target_links * 40u) / 100u;
        n80 = (target_links * 35u) / 100u;
    } else {
        n256 = 0;
        n128 = (target_links * 22u) / 100u;
        n80 = (target_links * 48u) / 100u;
    }
    for (std::uint32_t i = 0; i < n448 && sizes.size() < target_links; ++i) {
        sizes.push_back(448);
    }
    for (std::uint32_t i = 0; i < n384 && sizes.size() < target_links; ++i) {
        sizes.push_back(384);
    }
    for (std::uint32_t i = 0; i < n256 && sizes.size() < target_links; ++i) {
        sizes.push_back(256);
    }
    for (std::uint32_t i = 0; i < n128 && sizes.size() < target_links; ++i) {
        sizes.push_back(128);
    }
    for (std::uint32_t i = 0; i < n80 && sizes.size() < target_links; ++i) {
        sizes.push_back(80);
    }
    while (sizes.size() < target_links) {
        sizes.push_back(params.island_size == GenIslandSize::Huge ? 80u : 64u);
    }

    // 2. Place non-overlapping 8-tile aligned islands with open sea channels between them.
    const std::uint32_t kSeaMargin =
        (params.island_size == GenIslandSize::Huge && edge < 1280u) ? 12u : 24u;
    const std::uint32_t kEdgeMargin =
        (params.island_size == GenIslandSize::Huge && edge < 1280u) ? 16u : 24u;
    std::vector<IslandRect> placed;
    placed.reserve(target_links);

    auto try_place = [&](std::uint32_t want_sz, std::optional<std::uint8_t> forced_climate,
                         std::uint32_t y_min_frac, std::uint32_t y_max_frac) -> bool {
        const std::uint32_t y_lo =
            std::max<std::uint32_t>(kEdgeMargin, (edge * y_min_frac) / 1000u);
        if (edge <= 2 * kEdgeMargin + want_sz) {
            return false;
        }
        const std::uint32_t y_hi =
            std::min<std::uint32_t>(edge - kEdgeMargin - want_sz, (edge * y_max_frac) / 1000u);
        if (y_hi < y_lo) {
            return false;
        }
        const std::uint32_t x_span = (edge - 2 * kEdgeMargin - want_sz) / 8u;
        const std::uint32_t y_span = (y_hi - y_lo) / 8u;
        auto try_at = [&](std::uint32_t x, std::uint32_t y) -> bool {
            const std::uint8_t climate =
                forced_climate ? *forced_climate : climate_for_y(y + want_sz / 2, edge, rng);
            const std::uint32_t sz = clamp_valid_size_for_climate(climate, want_sz, enhanced);
            if (x + sz + kEdgeMargin > edge || y + sz + kEdgeMargin > edge) {
                return false;
            }
            IslandRect cand{x, y, sz, sz, climate};
            for (const auto& other : placed) {
                if (overlaps_with_margin(cand, other, kSeaMargin)) {
                    return false;
                }
            }
            placed.push_back(cand);
            return true;
        };
        for (int attempt = 0; attempt < 240; ++attempt) {
            const std::uint32_t x = kEdgeMargin + rng.range(x_span + 1) * 8u;
            const std::uint32_t y = ((y_lo / 8u) + rng.range(y_span + 1)) * 8u;
            if (try_at(x, y)) {
                return true;
            }
        }
        // Deterministic coarse-grid fallback so large 256/384/448 continents and reserved climate
        // zones never fail to place while open ocean slots remain.
        const std::uint32_t x_steps = (x_span / 2u) + 1u;
        const std::uint32_t y_steps = (y_span / 2u) + 1u;
        const std::uint32_t x0 = rng.range(x_steps);
        const std::uint32_t y0 = rng.range(y_steps);
        for (std::uint32_t yi = 0; yi < y_steps; ++yi) {
            const std::uint32_t y = ((y_lo / 8u) + ((y0 + yi) % y_steps) * 2u) * 8u;
            if (y > y_hi) continue;
            for (std::uint32_t xi = 0; xi < x_steps; ++xi) {
                const std::uint32_t x = kEdgeMargin + (((x0 + xi) % x_steps) * 2u) * 8u;
                if (try_at(x, y)) {
                    return true;
                }
            }
        }
        return false;
    };

    // Place guaranteed habitable Nord/Prairie starter islands first.
    const bool huge_islands = params.island_size == GenIslandSize::Huge;
    const bool large_islands = params.island_size == GenIslandSize::Large;
    auto take_size_slot = [&](std::uint32_t want) -> std::uint32_t {
        if (sizes.empty()) {
            return want;
        }
        auto it = std::find(sizes.begin(), sizes.end(), want);
        if (it == sizes.end()) {
            it = std::find_if(sizes.begin(), sizes.end(),
                              [want](std::uint32_t s) { return s <= want; });
        }
        if (it == sizes.end()) {
            it = std::prev(sizes.end());
        }
        const std::uint32_t chosen = *it;
        sizes.erase(it);
        return std::min(chosen, want);
    };
    for (std::uint32_t p = 0; p < params.player_count && !sizes.empty(); ++p) {
        // Give EVERY competing player (human and AI alike) a spacious temperate starter island
        // with no odd-seat demotion to small islets!
        const bool big_starter = huge_islands || large_islands;
        const std::uint8_t starter_climate =
            (big_starter && !enhanced) ? std::uint8_t{2}
                                       : static_cast<std::uint8_t>((p % 2u == 0u) ? 2 : 3);
        std::uint32_t want_sz = big_starter ? 256u : 128u;
        if (huge_islands && enhanced) {
            if (edge >= 1536u || (edge >= 1280u && p < 2u)) {
                want_sz = 448u;
            } else if (edge >= 1280u || p == 0u) {
                want_sz = 384u;
            }
        }
        const std::uint32_t sz = take_size_slot(want_sz);
        if (!try_place(sz, starter_climate, 220, 700) &&
            !(sz >= 448u && try_place(384u, starter_climate, 220, 700)) &&
            !(sz >= 384u && try_place(256u, starter_climate, 220, 700)) &&
            !(sz >= 256u && try_place(128u, starter_climate, 220, 700)) &&
            !try_place(128u, starter_climate, 120, 860)) {
            (void)try_place(80u, starter_climate, 60, 920);
        }
    }
    // Reserve dedicated Jungle (4), Steppe (5), Polar (0), and Tundra (1) slots so every Endless
    // archipelago guarantees all 6 Anno 1503 climates (Whale Oil, Fur, Tobacco/Spices, Gems) even
    // when Huge mid-band continents dominate the map. Pack large southern islands before compact
    // northern islands so 256/384 continents are never fragmented by small islets.
    if (sizes.size() >= 4u) {
        const std::uint32_t jungle_want =
            (huge_islands && enhanced && edge >= 1536u) ? 384u : (huge_islands ? 256u : 128u);
        const std::uint32_t jungle_sz = take_size_slot(jungle_want);
        if (!try_place(jungle_sz, std::uint8_t{4}, 580, 940) &&
            !(jungle_sz >= 384u && try_place(256u, std::uint8_t{4}, 580, 940)) &&
            !(jungle_sz >= 256u && try_place(128u, std::uint8_t{4}, 580, 940))) {
            (void)try_place(80u, std::uint8_t{4}, 560, 960);
        }
        const std::uint32_t steppe_want =
            (huge_islands && enhanced && edge >= 1536u)
                ? 384u
                : (huge_islands ? 256u : (large_islands ? 128u : 80u));
        const std::uint32_t steppe_sz = take_size_slot(steppe_want);
        if (!try_place(steppe_sz, std::uint8_t{5}, 640, 984) &&
            !(steppe_sz >= 384u && try_place(256u, std::uint8_t{5}, 640, 984)) &&
            !(steppe_sz >= 256u && try_place(128u, std::uint8_t{5}, 720, 984))) {
            (void)try_place(80u, std::uint8_t{5}, 760, 984);
        }
        const std::uint32_t polar_sz = take_size_slot(128u);
        if (!try_place(polar_sz, std::uint8_t{0}, 16, 180)) {
            (void)try_place(80u, std::uint8_t{0}, 16, 220);
        }
        const std::uint32_t tundra_want =
            (huge_islands && edge >= 1536u) ? 256u : 128u;
        const std::uint32_t tundra_sz = take_size_slot(tundra_want);
        if (!try_place(tundra_sz, std::uint8_t{1}, 40, 320) &&
            !(tundra_sz >= 256u && try_place(128u, std::uint8_t{1}, 40, 320))) {
            (void)try_place(80u, std::uint8_t{1}, 20, 360);
        }
    }
    for (const std::uint32_t sz : sizes) {
        if (!try_place(sz, std::nullopt, 20, 980)) {
            if (sz >= 448u && try_place(384u, std::nullopt, 20, 980)) {
                continue;
            }
            if (sz >= 384u && try_place(256u, std::nullopt, 20, 980)) {
                continue;
            }
            if (sz >= 256u && try_place(128u, std::nullopt, 20, 980)) {
                continue;
            }
            if (sz > 80u) {
                (void)try_place(80u, std::nullopt, 20, 980);
            }
        }
    }

    // 3. Emit IslandLinkSpecs & LinkInputs scaled to LinkTables dimensions.
    out.loaded.links.clear();
    out.loaded.links.reserve(placed.size());
    for (std::size_t i = 0; i < placed.size(); ++i) {
        IslandLinkSpec link;
        link.number = static_cast<std::uint32_t>(i + 1);
        link.x = placed[i].x;
        link.y = placed[i].y;
        link.w = placed[i].w;
        link.h = placed[i].h;
        link.climate = placed[i].climate;
        link.path = dummy_rel_for(placed[i].climate, placed[i].w);
        link.where = "generated[" + std::to_string(i) + "]";
        out.loaded.links.push_back(std::move(link));
    }
    out.loaded.links_total = out.loaded.links.size();

    auto& li = out.loaded.link_inputs;
    // Scale both general crop fertilities and rare ore deposits proportionally with player_count
    // AND the user-selected Resources setting (Scarce / Regular [HE default] / Plenty).
    const std::uint32_t res_num =
        params.resources == GenResources::Scarce ? 1u
        : (params.resources == GenResources::Plenty ? 4u : 2u);
    const std::uint32_t ore_num =
        params.resources == GenResources::Scarce ? 1u
        : (params.resources == GenResources::Plenty ? 3u : 2u);
    const std::uint32_t p_scale = std::max<std::uint32_t>(4u, params.player_count);
    const std::uint32_t max_raw_per_kind =
        static_cast<std::uint32_t>(std::max<std::size_t>(1, placed.size()));
    li.raw_materials.assign(config.links.raw_kinds, 0u);
    for (std::size_t k = 1; k < li.raw_materials.size(); ++k) {
        if (k != 3) {
            const std::uint32_t want = (p_scale * res_num + 1u) / 2u;
            li.raw_materials[k] = static_cast<std::uint16_t>(
                std::clamp<std::uint32_t>(want, 1u, max_raw_per_kind));
        }
    }
    li.ores.assign(config.links.ore_kinds, 0u);
    if (li.ores.size() >= 4) {
        // Scale Iron(0), Gold(1), Salt(2), Gems(3) with player count & Resources, staying safely
        // within island template deposit slot capacity so resolve_scenario_links never fails.
        const std::uint32_t cap =
            static_cast<std::uint32_t>(std::max<std::size_t>(2, placed.size() / 2));
        auto scale_ore = [&](std::uint32_t base4p) -> std::uint16_t {
            const std::uint32_t v = (base4p * p_scale * ore_num + 4u) / 8u;
            return static_cast<std::uint16_t>(std::clamp<std::uint32_t>(v, 1u, cap));
        };
        li.ores[0] = scale_ore(6u); // Iron
        li.ores[1] = scale_ore(4u); // Gold
        li.ores[2] = scale_ore(4u); // Salt
        li.ores[3] = scale_ore(2u); // Gems
    }
    li.special_count = static_cast<std::uint16_t>(std::min<std::size_t>(placed.size() / 6, 4));
    li.treasures = static_cast<std::uint16_t>(
        std::clamp<std::uint32_t>((3u * p_scale * ore_num + 4u) / 8u, 1u, 24u));

    // 4. Create competing players (slots 1..player_count) + Free Trader + optional Pirates
    spec.players.clear();
    for (std::uint32_t p = 0; p < params.player_count; ++p) {
        ScenarioSpec::PlayerSpec ps;
        ps.id = PlayerId{p + 1};
        const bool is_ai = p < params.seat_is_ai.size() ? (params.seat_is_ai[p] != 0)
                                                        : (p >= params.human_count);
        ps.kind = is_ai ? 12u : 8u; // 8 = human, 12 = computer AI (authentic Anno 1503)
        ps.colour = p < params.seat_colours.size() ? params.seat_colours[p]
                                                   : static_cast<std::uint8_t>(p % 12u);
        if (p < params.seat_names.size() && !params.seat_names[p].empty()) {
            const std::string& nm = params.seat_names[p];
            ps.name.assign(nm.begin(), nm.end());
        }
        ps.money = params.starting_gold;
        ps.flags = 1u; // Pioneer stage unlocked
        ps.research.assign(config.research_entries, 0u);
        for (const ResearchSpec& rs : research_catalog()) {
            if (rs.id < ps.research.size() && rs.pre1 == 0u && rs.pre2 == 0u) {
                ps.research[rs.id] |= 0x01u;
            }
        }
        spec.players.push_back(std::move(ps));
    }
    const std::uint32_t npc_base = endless_npc_base_slot(params.player_count);
    const PlayerId trader_id{npc_base};
    const PlayerId pirate_id{npc_base + 1u};
    // Free Trader / Venetian slot (9 for 1..8p legacy parity, 17 for 9..12p)
    {
        ScenarioSpec::PlayerSpec trader;
        trader.id = trader_id;
        trader.kind = 16u; // Venice / Free Trader
        trader.colour = 6;
        trader.money = 1000000;
        trader.flags = 0x1Fu;
        spec.players.push_back(std::move(trader));
    }
    if (params.pirates != GenPirates::None) {
        ScenarioSpec::PlayerSpec pirate;
        pirate.id = pirate_id;
        pirate.kind = 15u; // Pirates
        pirate.colour = 7;
        pirate.money = 50000;
        pirate.flags = 1u;
        pirate.flags_a0 =
            (params.pirates == GenPirates::Aggressive) ? kPirateAggressiveFlag : 0u;
        spec.players.push_back(std::move(pirate));
    }

    // 5. Place each competing player's Exploration Ship in clear open water!
    auto is_open_water = [&](std::int32_t tx, std::int32_t ty) -> bool {
        if (tx < 12 || ty < 12 || tx + 12 >= static_cast<std::int32_t>(edge) ||
            ty + 12 >= static_cast<std::int32_t>(edge)) {
            return false;
        }
        for (const auto& isl : placed) {
            if (tx >= static_cast<std::int32_t>(isl.x) - 4 &&
                tx < static_cast<std::int32_t>(isl.x + isl.w) + 4 &&
                ty >= static_cast<std::int32_t>(isl.y) - 4 &&
                ty < static_cast<std::int32_t>(isl.y + isl.h) + 4) {
                return false;
            }
        }
        return true;
    };

    auto find_water_near = [&](std::int32_t cx, std::int32_t cy) -> TileXY {
        for (std::int32_t r = 0; r < static_cast<std::int32_t>(edge / 2); r += 4) {
            for (int dir = 0; dir < 8; ++dir) {
                static constexpr int kDx[8] = {1, -1, 0, 0, 1, -1, 1, -1};
                static constexpr int kDy[8] = {0, 0, 1, -1, 1, 1, -1, -1};
                const std::int32_t tx = cx + kDx[dir] * r;
                const std::int32_t ty = cy + kDy[dir] * r;
                if (is_open_water(tx, ty)) {
                    return TileXY{tx, ty};
                }
            }
        }
        return TileXY{16, 16};
    };

    const TileXY center_anchor = find_water_near(static_cast<std::int32_t>(edge / 2),
                                                 static_cast<std::int32_t>(edge / 2));

    std::uint32_t ship_fig = 1503;
    if (types.find_figure_type(ship_fig) == nullptr && !types.figure_types().empty()) {
        for (const FigureType& ft : types.figure_types()) {
            if (ft.nav.has_value()) {
                ship_fig = ft.id;
                break;
            }
        }
    }

    out.ship_starts.clear();
    for (std::uint32_t p = 0; p < params.player_count; ++p) {
        TileXY start = center_anchor;
        if (params.start_mode == GenStartMode::Together) {
            start = find_water_near(center_anchor.x + static_cast<std::int32_t>((p % 4) * 8) - 12,
                                    center_anchor.y + static_cast<std::int32_t>((p / 4) * 8) - 4);
        } else if (p < placed.size()) {
            const auto& isl = placed[p];
            start = find_water_near(static_cast<std::int32_t>(isl.x) - 8,
                                    static_cast<std::int32_t>(isl.y + isl.h / 2));
        } else {
            start = find_water_near(static_cast<std::int32_t>(rng.range(edge - 64) + 32),
                                    static_cast<std::int32_t>(rng.range(edge - 64) + 32));
        }
        out.ship_starts.push_back(start);

        if (types.find_figure_type(ship_fig) != nullptr) {
            ScenarioSpec::FigureSpec ship;
            ship.kind = ship_fig;
            ship.owner = PlayerId{p + 1};
            ship.pos = FixedPos{start.x * 256 + 128, start.y * 256 + 128};
            ship.dir16 = static_cast<std::uint8_t>((p * 2) % 16);
            // Authentic founding cargo (only add goods that exist in the active TypeRegistry)
            auto add_hold = [&](GoodsId g, std::uint64_t tons) {
                if (types.goods(g) != nullptr) {
                    ship.holds.push_back(ShipHold{g, tons * 256u});
                }
            };
            // Authentic Anno 1503 Endless starting cargo:
            // 50t Wood (42), 50t+30t Tools (41), 20t Food (NAHRUNG=26, never raw meat ID 12!).
            add_hold(42u, 50u); // Wood
            add_hold(41u, 50u); // Tools (hold 1)
            add_hold(41u, 30u); // Tools (hold 2 -> 80t total)
            add_hold(26u, 20u); // Food (NAHRUNG)
            if (const FigureType* sft = types.find_figure_type(ship_fig);
                sft != nullptr && sft->nav.has_value() && sft->nav->hold_count_a > ship.holds.size()) {
                ship.holds.resize(sft->nav->hold_count_a);
            }
            ship.cannons = std::min<std::uint32_t>(2u, ship_max_cannons(types, ship_fig));
            const auto ship_idx = static_cast<std::uint32_t>(spec.figures.size());
            spec.figures.push_back(std::move(ship));
            // Authentic Anno 1503 expedition crew: embarked Scout (717) + paired Pack Mule (718)
            // aboard every player's starting ship (matches sim_load/ship_start.cpp 1:1).
            if (types.find_figure_type(717u) != nullptr) {
                ScenarioSpec::FigureSpec scout;
                scout.kind = 717u;
                scout.owner = PlayerId{p + 1};
                scout.pos = FixedPos{start.x * 256 + 128, start.y * 256 + 128};
                scout.dir16 = static_cast<std::uint8_t>((p * 2) % 16);
                scout.parent = ship_idx;
                scout.crew_slot = 0u;
                scout.hp = land_unit_max_hp(717u, nullptr);
                const auto scout_idx = static_cast<std::uint32_t>(spec.figures.size());
                spec.figures.push_back(std::move(scout));
                if (types.find_figure_type(718u) != nullptr) {
                    ScenarioSpec::FigureSpec mule;
                    mule.kind = 718u;
                    mule.owner = PlayerId{p + 1};
                    mule.pos = FixedPos{start.x * 256 + 128, start.y * 256 + 128};
                    mule.dir16 = static_cast<std::uint8_t>((p * 2) % 16);
                    mule.parent = scout_idx;
                    mule.hp = land_unit_max_hp(718u, nullptr);
                    spec.figures.push_back(std::move(mule));
                }
            }
        }
    }

    // Spawn authentic Venetian / Free Trader vessel (Player 9) so Free Trader visibly sails
    // between active player Kontors (matching GOG/HE CHandelCompPlayer).
    if (types.find_figure_type(ship_fig) != nullptr) {
        const std::uint32_t ven_fig =
            types.find_figure_type(1505u) != nullptr ? 1505u : ship_fig;
        const TileXY vstart = find_water_near(48, 48);
        ScenarioSpec::FigureSpec vship;
        vship.kind = ven_fig;
        vship.owner = trader_id;
        vship.pos = FixedPos{vstart.x * 256 + 128, vstart.y * 256 + 128};
        vship.dir16 = 2;
        if (const FigureType* vft = types.find_figure_type(ven_fig);
            vft != nullptr && vft->nav.has_value() && vft->nav->hold_count_a > 0u) {
            vship.holds.resize(vft->nav->hold_count_a);
            // Seed 10t Tools (41) in hold 0 so the first physical visit can supply early colonies.
            if (types.goods(41u) != nullptr) {
                vship.holds[0] = ShipHold{41u, 10u * kTon};
            }
        }
        vship.cannons = std::min<std::uint32_t>(2u, ship_max_cannons(types, ven_fig));
        spec.figures.push_back(std::move(vship));
    }

    // Authentic HE CPirateCompPlayer: all endless presets start with 0 pirate ships; pirate
    // vessels spawn dynamically at map edges once >= 3 qualifying settlements exist
    // (Citizens > 20 || TotalPop > 280) and the TYP cooldown elapses (ai_pirate.cpp).

    StateHasher h;
    h.u32(edge);
    h.u32(params.seed);
    if (params.rng_offset != 0) {
        h.u32(params.rng_offset); // only a phase run's digest differs
    }
    h.u32(params.player_count);
    h.u64(out.loaded.links.size());
    for (const auto& l : out.loaded.links) {
        h.u32(l.number);
        h.u32(l.x);
        h.u32(l.y);
        h.u32(l.w);
        h.u32(l.h);
        h.u32(l.climate);
    }
    for (const auto& s : out.ship_starts) {
        h.u32(static_cast<std::uint32_t>(s.x));
        h.u32(static_cast<std::uint32_t>(s.y));
    }
    out.layout_digest = h.value();
    return out;
}

} // namespace anno::sim
