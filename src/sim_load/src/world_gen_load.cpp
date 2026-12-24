#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <iterator>
#include <set>

#include <anno/formats/file.hpp>
#include <anno/formats/insel.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/site_checks.hpp>
#include <anno/sim_load/original_registry.hpp>
#include <anno/sim_load/world_gen_load.hpp>

#include "procedural_island.hpp"

namespace anno::sim_load {

namespace fs = std::filesystem;

namespace {

std::optional<std::vector<std::uint8_t>> read_all(const fs::path& p) {
    return formats::read_file(p);
}

} // namespace

formats::Result<ResolvedEndlessWorld, std::string>
create_endless_world(const fs::path& game_dir, const sim::EndlessGenParams& params) {
    auto reg = load_original_registry(game_dir, FigureEntries::Required);
    if (!reg.types) {
        return reg.error.empty() ? std::string("failed to load original registry") : reg.error;
    }
    std::vector<std::string> city_names;
    if (!params.multiplayer) {
        if (auto cn = load_city_names(game_dir); cn.ok()) {
            city_names = std::move(cn).value();
        }
    }

    sim::SimConfig cfg;
    cfg.host_player = sim::PlayerId{1}; // Endless generator seats the human host at slot 1
    cfg.multiplayer = params.multiplayer;
    sim::Rules rules = params.enhanced_rules ? sim::enhanced_mode_rules(std::move(city_names))
                                             : sim::Rules{};
    if (!params.enhanced_rules) {
        rules.city_names = std::move(city_names);
        // Classic Endless still needs live house growth, Tavern consumption, and unlock stages
        // so players are never soft-locked at INFRA_EVER.
        rules.house_updates = true;
        rules.city_booking = true;
    }
    sim::ExtensionContext ext =
        params.enhanced_rules ? sim::enhanced_mode_extensions() : sim::ExtensionContext{};
    if (params.enhanced_rules) {
        ext.ai_rules.mode = params.ai_mode;
        ext.ai_rules.subsidy = (params.ai_mode != 0 && !params.ai_subsidy) ? 0u : 1u;
    } else {
        // Review #9: Strict/Parity Endless uses the HE market-building count table for warehouse
        // capacity and trade-slot growth (while keeping the paid +50t shortcut disabled).
        ext.storage_rules.enabled = true;
    }
    const sim::Seams seams =
        params.enhanced_rules ? sim::enhanced_seams(cfg) : sim::Seams::sized_for(cfg);

    auto gen = sim::generate_endless_world(params, *reg.types, cfg);
    if (!gen) {
        return gen.error();
    }
    // Scale navigation window & admission budget for Large/Huge 5-12 player worlds (C2: cap
    // plans_per_advance at 16 and window_blocks at 48 so 12p Huge doesn't spike A* work).
    const std::uint32_t world_edge = std::max(gen.value().loaded.spec.settings.world_width,
                                              gen.value().loaded.spec.settings.world_height);
    if (world_edge > 1536u) {
        rules.nav.window_blocks =
            std::clamp<std::uint32_t>((world_edge + 63u) / 64u + 4u, 32u, 48u);
        rules.nav.window_radius_tiles = std::max<std::uint32_t>(1024u, world_edge);
    }
    if (params.player_count > 2u) {
        rules.nav.plans_per_advance = std::clamp<std::uint32_t>(params.player_count * 2u, 4u, 16u);
    }

    const IslandTemplates templates = scan_island_templates(game_dir);
    if (templates.summaries.empty()) {
        return std::string("no island templates found under Scenes/Islands in ") + game_dir.string();
    }

    // Enhanced Mode supports composed super-continents beyond shipped .scp templates (384x384 /
    // 448x448 Huge continents and 256x256+ Prairie islands). Clamp sizes strictly during
    // resolve_scenario_links so raw/ore/treasure budgets resolve cleanly against shipped
    // summaries, then restore exact target dimensions before loading/composing.
    std::vector<std::pair<std::uint32_t, std::uint32_t>> orig_link_dims;
    orig_link_dims.reserve(gen.value().loaded.links.size());
    for (auto& lk : gen.value().loaded.links) {
        orig_link_dims.emplace_back(lk.w, lk.h);
        if (params.enhanced_rules) {
            if (lk.w > 256u) {
                lk.w = 256u;
                lk.h = 256u;
            }
            if ((lk.climate == 0u || lk.climate == 3u) && lk.w >= 256u) {
                lk.w = 128u;
                lk.h = 128u;
            }
            if (lk.climate == 1u && lk.w < 80u) {
                lk.w = 80u;
                lk.h = 80u;
            }
        }
    }

    auto res = sim::resolve_scenario_links(gen.value().loaded, templates.summaries, cfg, rules);
    if (!res) {
        return res.error();
    }
    for (std::size_t i = 0; i < gen.value().loaded.links.size() && i < orig_link_dims.size(); ++i) {
        gen.value().loaded.links[i].w = orig_link_dims[i].first;
        gen.value().loaded.links[i].h = orig_link_dims[i].second;
    }

    // Load non-native real .scp template pool once in Enhanced Mode (for authentic starter checks
    // and seamless super-continent fusion on 384/448 and Prairie 256+ islands). Standard <=256
    // islands always use real unmodified shipped .scp templates directly!
    std::optional<AuthenticTemplatePool> auth_pool;
    std::uint32_t iron_ore_default = 1560u;
    if (params.enhanced_rules) {
        auth_pool = build_authentic_template_pool(templates, *reg.types);
        for (const sim::FigureType& ft : reg.types->figure_types()) {
            if (ft.bewohntype == 145u && ft.ware == "EISENERZ") {
                iron_ore_default = ft.id;
                break;
            }
        }
    }

    std::vector<std::vector<std::uint8_t>> buffers(gen.value().loaded.links.size());
    std::vector<formats::Bytes> views(gen.value().loaded.links.size());
    std::vector<std::pair<std::uint32_t, fs::path>> template_paths;
    std::vector<std::pair<std::uint32_t, std::vector<std::uint8_t>>> inline_bytes;
    std::set<std::size_t> used_starter_tpls;
    for (std::size_t i = 0; i < res.value().links.size(); ++i) {
        const auto c = res.value().links[i].candidate;
        if (!c.has_value()) {
            continue;
        }
        const auto& lk = gen.value().loaded.links[i];
        fs::path chosen_path = templates.files[*c];
        const bool needs_compose =
            params.enhanced_rules && auth_pool &&
            (lk.w > 256u || (lk.climate == 3u && lk.w >= 256u));

        if (needs_compose) {
            std::uint32_t ore_marks = 0u;
            for (const std::uint8_t om : res.value().links[i].ore_marks) {
                ore_marks += (om != 0u) ? 1u : 0u;
            }
            SuperIslandRequest req;
            req.seed = params.seed;
            req.link_number = lk.number;
            req.width = static_cast<std::uint16_t>(lk.w);
            req.height = static_cast<std::uint16_t>(lk.h);
            req.climate = static_cast<std::uint8_t>(lk.climate);
            req.min_ore_slots =
                std::max<std::uint32_t>(ore_marks, (i < params.player_count) ? 3u : 2u);
            req.default_ore_type = iron_ore_default;
            req.prefer_river = (lk.climate != 0u);
            req.starter_island = (i < params.player_count);
            if (auto composed = compose_super_island(req, *auth_pool, *reg.types)) {
                buffers[i] = std::move(*composed);
                inline_bytes.emplace_back(lk.number, buffers[i]);
                views[i] = formats::Bytes(buffers[i]);
                template_paths.emplace_back(lk.number, chosen_path);
                continue;
            }
        }

        // Standard size (64/80/128/256): use 100% authentic unmodified shipped .scp template!
        // For player starter islands on 128/256 in Enhanced Mode, ensure we never hand a player a
        // native-occupied village or tiny-flatland steep rock when a spacious non-native .scp
        // exists in the exact same (climate, size).
        if (params.enhanced_rules && auth_pool && i < params.player_count && lk.climate < 6u &&
            (lk.w == 128u || lk.w == 256u)) {
            const auto& pool_vec = (lk.w == 256u) ? auth_pool->non_native_256[lk.climate]
                                                  : auth_pool->non_native_128[lk.climate];
            if (!pool_vec.empty()) {
                bool cur_good = false;
                for (const auto& t : pool_vec) {
                    if (t.template_index == *c) {
                        cur_good = (t.dry_tiles > 0u && t.flat48_tiles * 100u >= t.dry_tiles * 58u &&
                                    used_starter_tpls.find(*c) == used_starter_tpls.end());
                        break;
                    }
                }
                if (cur_good) {
                    used_starter_tpls.insert(*c);
                } else {
                    std::vector<const LoadedScpTemplate*> ranked;
                    ranked.reserve(pool_vec.size());
                    for (const auto& t : pool_vec) {
                        if (used_starter_tpls.find(t.template_index) == used_starter_tpls.end()) {
                            ranked.push_back(&t);
                        }
                    }
                    if (ranked.empty()) {
                        for (const auto& t : pool_vec) ranked.push_back(&t);
                    }
                    std::sort(ranked.begin(), ranked.end(),
                              [](const LoadedScpTemplate* a, const LoadedScpTemplate* b) {
                                  if (a->flat48_tiles != b->flat48_tiles) {
                                      return a->flat48_tiles > b->flat48_tiles;
                                  }
                                  return a->template_index < b->template_index;
                              });
                    const std::size_t top_k = std::min<std::size_t>(ranked.size(), 5u);
                    const std::size_t pick =
                        static_cast<std::size_t>((params.seed + i * 2654435761u) % top_k);
                    const std::size_t chosen_idx = ranked[pick]->template_index;
                    used_starter_tpls.insert(chosen_idx);
                    chosen_path = templates.files[chosen_idx];
                }
            }
        }

        auto b = read_all(chosen_path);
        if (!b) {
            return "cannot read island template: " + chosen_path.string();
        }
        buffers[i] = std::move(*b);
        views[i] = formats::Bytes(buffers[i]);
        template_paths.emplace_back(lk.number, chosen_path);
    }

    if (auto err = sim::place_island_links(gen.value().loaded, res.value(), views, *reg.types, cfg)) {
        return *err;
    }
    // Clear editor-authored DISCOVER bits carried inside shipped .scp templates so Endless worlds
    // never pre-discover arbitrary islands before the player's ships or scouts visit them.
    for (auto& isl : gen.value().loaded.spec.islands) {
        isl.players_present.clear();
    }
    if (params.resources == sim::GenResources::Plenty) {
        for (auto& isl : gen.value().loaded.spec.islands) {
            if (isl.climate < cfg.links.raw_climate_mask.size()) {
                std::set<sim::GoodsId> full_crops;
                if (isl.crops) {
                    full_crops.insert(isl.crops->begin(), isl.crops->end());
                } else {
                    full_crops.insert(cfg.crops.base_goods.begin(), cfg.crops.base_goods.end());
                }
                const std::uint32_t cmask = cfg.links.raw_climate_mask[isl.climate];
                for (std::uint32_t k = 0; k < cfg.crops.mask_bits && k < 32u; ++k) {
                    if (((cmask >> k) & 1u) != 0u) {
                        full_crops.insert(cfg.crops.mask_first_goods + static_cast<sim::GoodsId>(k));
                    }
                }
                isl.crops = std::vector<sim::GoodsId>(full_crops.begin(), full_crops.end());
            }
        }
    }

    // Preserve native settlement buildings (IDs 3000..3999 in template PROD2: Orient, Bedouin,
    // Aztec, African, Indian, South Sea, Eskimo, Mongol) in island tile occupancy so players/AI
    // cannot build through native villages and Endless maps show complete HE native settlements.
    // In Enhanced Mode, also promote up to 4 native settlements into live kind-14 Native Tribes
    // with coastal Native Kontors, exotic trade stocks, and active buy/sell trade lists!
    const std::uint32_t npc_base = sim::endless_npc_base_slot(params.player_count);
    std::uint32_t next_native_player = npc_base + 2u;
    const std::uint32_t kMaxNativePlayer = npc_base + 5u;
    std::set<std::uint32_t> used_native_volks;
    auto path_upper = [](const fs::path& p) {
        std::string s = p.string();
        for (char& ch : s) {
            ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        }
        return s;
    };
    struct NativeTribeProfile {
        std::uint32_t volk;
        const char* name;
        std::uint32_t kontor_id;
        std::array<sim::GoodsId, 3> sells;
        std::array<sim::GoodsId, 3> buys;
    };
    auto pick_native_profile = [&](const std::string& up_path, std::uint32_t climate) -> NativeTribeProfile {
        if (up_path.find("AZTEK") != std::string::npos) {
            return {6u, "Aztecs", 3314u, {31u, 25u, 30u}, {41u, 33u, 29u}};
        }
        if (up_path.find("BEDUIN") != std::string::npos) {
            return {3u, "Bedouins", 3018u, {31u, 34u, 39u}, {41u, 42u, 26u}};
        }
        if (up_path.find("MAUR") != std::string::npos || up_path.find("ORIENT") != std::string::npos) {
            return {2u, "Moors", 3018u, {34u, 31u, 28u}, {41u, 42u, 33u}};
        }
        if (up_path.find("AFRIKA") != std::string::npos) {
            return {5u, "Africans", 3513u, {37u, 31u, 34u}, {41u, 33u, 29u}};
        }
        if (up_path.find("ESKIMO") != std::string::npos) {
            return {7u, "Inuit", 3712u, {38u, 22u, 35u}, {42u, 41u, 29u}};
        }
        if (up_path.find("INDIAN") != std::string::npos) {
            return {8u, "Native Americans", 3855u, {30u, 38u, 27u}, {41u, 33u, 29u}};
        }
        if (up_path.find("MONGOL") != std::string::npos) {
            return {4u, "Mongols", 3855u, {27u, 21u, 28u}, {41u, 42u, 29u}};
        }
        if (up_path.find("SUEDSEE") != std::string::npos) {
            return {9u, "Polynesians", 3314u, {31u, 32u, 34u}, {42u, 41u, 33u}};
        }
        switch (climate) {
        case 0u:
        case 1u:
            return {7u, "Inuit", 3712u, {38u, 22u, 35u}, {42u, 41u, 29u}};
        case 2u:
        case 3u:
            return {8u, "Native Americans", 3855u, {30u, 38u, 27u}, {41u, 33u, 29u}};
        case 4u:
            return {6u, "Aztecs", 3314u, {31u, 25u, 30u}, {41u, 33u, 29u}};
        case 5u:
            return {5u, "Africans", 3513u, {37u, 31u, 34u}, {41u, 33u, 29u}};
        default:
            return {3u, "Bedouins", 3018u, {31u, 34u, 39u}, {41u, 42u, 26u}};
        }
    };
    auto good_climate_price = [&](sim::GoodsId g, std::uint32_t climate) -> std::uint32_t {
        if (const sim::GoodsInfo* gi = reg.types->goods(g);
            gi != nullptr && gi->prices.has_value() && !gi->prices->climate.empty()) {
            const std::size_t ci = std::min<std::size_t>(climate, gi->prices->climate.size() - 1u);
            if (gi->prices->climate[ci] > 0u) {
                return gi->prices->climate[ci];
            }
            if (gi->prices->climate[0] > 0u) {
                return gi->prices->climate[0];
            }
        }
        return 30u;
    };

    for (std::size_t i = 0; i < views.size() && i < gen.value().loaded.links.size(); ++i) {
        if (views[i].empty()) {
            continue;
        }
        auto parsed_isls = formats::insel::islands(views[i]);
        if (!parsed_isls || parsed_isls.value().empty()) {
            continue;
        }
        auto prod2 = parsed_isls.value().front().objects("PROD2");
        if (!prod2 || prod2.value().empty()) {
            continue;
        }
        const std::uint32_t slot_id = gen.value().loaded.links[i].number & 0xFFFFu;
        for (auto& isl : gen.value().loaded.spec.islands) {
            if (isl.slot.v != slot_id) {
                continue;
            }
            std::set<std::uint32_t> native_idx;
            std::vector<std::uint8_t> native_occupied(std::size_t{isl.w} * isl.h, 0u);
            std::optional<sim::ScenarioSpec::BuildingSpec> found_kontor;
            std::int64_t sum_x = 0, sum_y = 0, cnt_n = 0;
            for (const formats::insel::PlacedObject& po : prod2.value()) {
                if (po.anlage < 3000u || po.anlage >= 4000u || po.x >= isl.w || po.y >= isl.h) {
                    continue;
                }
                const sim::BuildingType* bt = reg.types->find(sim::TypeId{po.anlage});
                if (bt == nullptr || !cfg.layout.list_for(bt->prodtype).has_value()) {
                    continue;
                }
                sum_x += po.x;
                sum_y += po.y;
                ++cnt_n;
                const auto [pfw, pfh] = sim::footprint(*bt, po.rotation);
                const bool is_tpl_kontor = (bt->prodtype == 35u);
                if (params.enhanced_rules && !found_kontor && is_tpl_kontor) {
                    if (po.x + pfw <= isl.w && po.y + pfh <= isl.h) {
                        const std::uint8_t kh = po.height() != 0u ? po.height() : std::uint8_t{48u};
                        found_kontor = sim::ScenarioSpec::BuildingSpec{
                            sim::TypeId{po.anlage}, isl.x0 + static_cast<std::int32_t>(po.x),
                            isl.y0 + static_cast<std::int32_t>(po.y), po.rotation, kh};
                    }
                }
                // Retain every template object (including template Kontors!) in isl.objects until
                // a live native city actually commits and clears the Kontor footprint below.
                const std::uint32_t tidx =
                    static_cast<std::uint32_t>(po.y) * isl.w + static_cast<std::uint32_t>(po.x);
                if (native_idx.insert(tidx).second) {
                    if (!is_tpl_kontor) {
                        for (std::uint32_t dy = 0u; dy < pfh && po.y + dy < isl.h; ++dy) {
                            for (std::uint32_t dx = 0u; dx < pfw && po.x + dx < isl.w; ++dx) {
                                native_occupied[(po.y + dy) * isl.w + (po.x + dx)] = 1u;
                            }
                        }
                    }
                    // Native buildings overwrite any pre-populated GELAENDE scenery at their origin.
                    std::erase_if(isl.objects,
                                  [tidx](const sim::ScenarioSpec::TileObjectSpec& e) {
                                      return e.index == tidx;
                                  });
                    sim::ScenarioSpec::TileObjectSpec obj;
                    obj.index = tidx;
                    obj.object = po.anlage;
                    obj.phase = po.phase();
                    obj.rotation = po.rotation;
                    obj.height = po.height();
                    isl.objects.push_back(obj);
                }
            }

            // Promote native village into a live tradable Native Tribe (kind 14) with a coastal Kontor.
            if (params.enhanced_rules && cnt_n > 0 && isl.cities.empty() && isl.terrain &&
                isl.terrain->height.size() == std::size_t{isl.w} * isl.h &&
                next_native_player <= kMaxNativePlayer && next_native_player < cfg.player_slots) {
                std::string tpl_up;
                for (const auto& [num, tp] : template_paths) {
                    if ((num & 0xFFFFu) == slot_id) {
                        tpl_up = path_upper(tp);
                        break;
                    }
                }
                const NativeTribeProfile prof = pick_native_profile(tpl_up, isl.climate);
                if (used_native_volks.insert(prof.volk).second) {
                    // If the template had no native Kontor, pick a clean coastal tile nearest the village.
                    if (!found_kontor) {
                        std::uint32_t ktype = prof.kontor_id;
                        const sim::BuildingType* kbt = reg.types->find(sim::TypeId{ktype});
                        if (kbt == nullptr || kbt->prodtype != 35u ||
                            !cfg.layout.list_for(kbt->prodtype).has_value()) {
                            ktype = 1302u;
                            kbt = reg.types->find(sim::TypeId{ktype});
                        }
                        if (kbt != nullptr) {
                            const std::int64_t cx = sum_x / cnt_n;
                            const std::int64_t cy = sum_y / cnt_n;
                            struct CoastCand {
                                std::uint32_t lx = 0, ly = 0;
                                std::uint8_t rot = 0;
                                std::uint8_t h = 48u;
                            };
                            std::int64_t best_rule_d2 = (1LL << 60);
                            std::optional<CoastCand> best_rule;
                            std::int64_t best_rule_nowater_d2 = (1LL << 60);
                            std::optional<CoastCand> best_rule_nowater;
                            std::int64_t best_fb_d2 = (1LL << 60);
                            std::optional<CoastCand> best_fb;
                            const auto& hm = isl.terrain->height;
                            auto is_footprint_free = [&](std::uint32_t lx, std::uint32_t ly,
                                                         std::uint32_t fw, std::uint32_t fh) {
                                for (std::uint32_t dy = 0u; dy < fh; ++dy) {
                                    for (std::uint32_t dx = 0u; dx < fw; ++dx) {
                                        if (native_occupied[(ly + dy) * isl.w + (lx + dx)] != 0u) {
                                            return false;
                                        }
                                    }
                                }
                                return true;
                            };
                            auto has_water_approach = [&](std::uint32_t lx, std::uint32_t ly,
                                                          std::uint32_t fw, std::uint32_t fh,
                                                          std::uint8_t rot) {
                                const std::uint32_t span = (rot & 1u) ? fh : fw;
                                std::uint32_t sea_ok = 0u;
                                for (std::uint32_t wi = 0u; wi < span; ++wi) {
                                    std::int64_t sx = lx;
                                    std::int64_t sy = ly;
                                    switch (rot & 3u) {
                                    case 0u:
                                        sx = static_cast<std::int64_t>(lx) + wi;
                                        sy = static_cast<std::int64_t>(ly) + fh;
                                        break;
                                    case 1u:
                                        sx = static_cast<std::int64_t>(lx) + fw;
                                        sy = static_cast<std::int64_t>(ly) + wi;
                                        break;
                                    case 2u:
                                        sx = static_cast<std::int64_t>(lx) + wi;
                                        sy = static_cast<std::int64_t>(ly) - 1;
                                        break;
                                    default:
                                        sx = static_cast<std::int64_t>(lx) - 1;
                                        sy = static_cast<std::int64_t>(ly) + wi;
                                        break;
                                    }
                                    if (sx < 0 || sy < 0 || sx >= isl.w || sy >= isl.h ||
                                        hm[static_cast<std::size_t>(sy) * isl.w +
                                           static_cast<std::size_t>(sx)] <= 16u) {
                                        ++sea_ok;
                                    }
                                }
                                return sea_ok * 2u >= span;
                            };
                            for (std::uint8_t rot = 0; rot < 4u; ++rot) {
                                const auto [fw, fh] = sim::footprint(*kbt, rot);
                                for (std::uint32_t ly = 2u; ly + fh + 2u < isl.h; ++ly) {
                                    for (std::uint32_t lx = 2u; lx + fw + 2u < isl.w; ++lx) {
                                        if (!is_footprint_free(lx, ly, fw, fh)) {
                                            continue;
                                        }
                                        const std::int64_t ddx = static_cast<std::int64_t>(lx) - cx;
                                        const std::int64_t ddy = static_cast<std::int64_t>(ly) - cy;
                                        const std::int64_t d2 = ddx * ddx + ddy * ddy;
                                        const auto tv = sim::site::coast_height_rule(
                                            kbt->width, kbt->height, rot,
                                            [&](std::uint64_t vx, std::uint64_t vy)
                                                -> std::optional<std::uint8_t> {
                                                const std::uint64_t gx = lx + vx;
                                                const std::uint64_t gy = ly + vy;
                                                if (gx >= isl.w || gy >= isl.h) {
                                                    return std::nullopt;
                                                }
                                                return hm[gy * isl.w + gx];
                                            });
                                        const bool sea_access =
                                            has_water_approach(lx, ly, fw, fh, rot);
                                        if (tv.result == sim::site::TerrainResult::Accepted) {
                                            const std::uint8_t ch = tv.result_byte != 0u
                                                                        ? tv.result_byte
                                                                        : std::uint8_t{48u};
                                            if (sea_access) {
                                                if (d2 < best_rule_d2) {
                                                    best_rule_d2 = d2;
                                                    best_rule = CoastCand{lx, ly, rot, ch};
                                                }
                                            } else if (!best_rule && d2 < best_rule_nowater_d2) {
                                                best_rule_nowater_d2 = d2;
                                                best_rule_nowater = CoastCand{lx, ly, rot, ch};
                                            }
                                            continue;
                                        }
                                        if (best_rule || best_rule_nowater || !sea_access ||
                                            d2 >= best_fb_d2) {
                                            continue;
                                        }
                                        // Oriented fallback: require safe heights (<= 48), dry
                                        // shore edge matching `rot`, and water on opposite edge.
                                        bool steep = false;
                                        for (std::uint32_t dy = 0; dy <= fh && !steep; ++dy) {
                                            for (std::uint32_t dx = 0; dx <= fw; ++dx) {
                                                if (hm[(ly + dy) * isl.w + (lx + dx)] >= 64u) {
                                                    steep = true;
                                                    break;
                                                }
                                            }
                                        }
                                        if (steep) {
                                            continue;
                                        }
                                        const std::uint32_t span = (rot & 1u) ? fh : fw;
                                        std::uint32_t land_edge = 0u;
                                        std::uint32_t water_edge = 0u;
                                        for (std::uint32_t ei = 0u; ei <= span; ++ei) {
                                            std::uint8_t sh = 0u;
                                            std::uint8_t wh = 0u;
                                            switch (rot & 3u) {
                                            case 0u:
                                                sh = hm[ly * isl.w + (lx + ei)];
                                                wh = hm[(ly + fh) * isl.w + (lx + ei)];
                                                break;
                                            case 1u:
                                                sh = hm[(ly + ei) * isl.w + lx];
                                                wh = hm[(ly + ei) * isl.w + (lx + fw)];
                                                break;
                                            case 2u:
                                                sh = hm[(ly + fh) * isl.w + (lx + ei)];
                                                wh = hm[ly * isl.w + (lx + ei)];
                                                break;
                                            default:
                                                sh = hm[(ly + ei) * isl.w + (lx + fw)];
                                                wh = hm[(ly + ei) * isl.w + lx];
                                                break;
                                            }
                                            if (sh >= 32u && sh <= 48u) ++land_edge;
                                            if (wh <= 16u) ++water_edge;
                                        }
                                        if (land_edge * 2u >= span + 1u &&
                                            water_edge * 2u >= span + 1u) {
                                            best_fb_d2 = d2;
                                            best_fb = CoastCand{lx, ly, rot, 48u};
                                        }
                                    }
                                }
                            }
                            const auto chosen =
                                best_rule ? best_rule
                                          : (best_rule_nowater ? best_rule_nowater : best_fb);
                            if (chosen) {
                                found_kontor = sim::ScenarioSpec::BuildingSpec{
                                    sim::TypeId{ktype},
                                    isl.x0 + static_cast<std::int32_t>(chosen->lx),
                                    isl.y0 + static_cast<std::int32_t>(chosen->ly), chosen->rot,
                                    chosen->h};
                            }
                        }
                    }
                    if (found_kontor) {
                        const sim::BuildingType* kbt = reg.types->find(found_kontor->type);
                        if (kbt != nullptr) {
                            const auto [fw, fh] = sim::footprint(*kbt, found_kontor->rotation);
                            const std::int32_t klx = found_kontor->x - isl.x0;
                            const std::int32_t kly = found_kontor->y - isl.y0;
                            // Clear any scenery/native props inside the Kontor footprint.
                            std::erase_if(isl.objects, [&](const sim::ScenarioSpec::TileObjectSpec& e) {
                                const std::int32_t ox = static_cast<std::int32_t>(e.index % isl.w);
                                const std::int32_t oy = static_cast<std::int32_t>(e.index / isl.w);
                                return ox >= klx && ox < klx + static_cast<std::int32_t>(fw) &&
                                       oy >= kly && oy < kly + static_cast<std::int32_t>(fh);
                            });

                            const sim::PlayerId npid{next_native_player++};
                            sim::ScenarioSpec::PlayerSpec npl;
                            npl.id = npid;
                            npl.kind = 14u; // authentic Native Peoples
                            npl.volk = prof.volk;
                            npl.colour = 7u;
                            npl.money = 25000;
                            npl.flags = 1u;
                            const std::string nm(prof.name);
                            npl.name.assign(nm.begin(), nm.end());
                            gen.value().loaded.spec.players.push_back(std::move(npl));

                            sim::ScenarioSpec::CitySpec ncity;
                            ncity.no = sim::CityNo{0u};
                            ncity.owner = npid;
                            ncity.capacity = 80u * sim::kTon;
                            std::vector<std::uint32_t> st(cfg.warehouse_goods, 0u);
                            std::vector<std::vector<sim::TradeEntry>> tls(cfg.trade_lists);
                            for (const sim::GoodsId sg : prof.sells) {
                                if (sg < st.size() && reg.types->goods(sg) != nullptr) {
                                    st[sg] = 25u * sim::kTon;
                                    const std::uint32_t bp = good_climate_price(sg, isl.climate);
                                    const std::uint32_t sp = std::max<std::uint32_t>(10u, (bp * 95u) / 100u);
                                    if (tls.size() > 1u) {
                                        tls[1].push_back(sim::TradeEntry{sg, 0u, sp});
                                    }
                                }
                            }
                            for (const sim::GoodsId bg : prof.buys) {
                                if (bg < st.size() && reg.types->goods(bg) != nullptr && !tls.empty()) {
                                    const std::uint32_t bp = good_climate_price(bg, isl.climate);
                                    const std::uint32_t offer =
                                        std::max<std::uint32_t>(12u, (bp * 120u) / 100u);
                                    tls[0].push_back(sim::TradeEntry{bg, 30u * sim::kTon, offer});
                                }
                            }
                            ncity.stock = std::move(st);
                            ncity.trade_lists = std::move(tls);
                            ncity.buildings.push_back(*found_kontor);
                            isl.cities.push_back(std::move(ncity));

                            // Claim a 12-tile radius around the Native Kontor so ships can dock & trade.
                            const std::size_t ntiles = std::size_t{isl.w} * isl.h;
                            std::vector<std::uint32_t> owners(ntiles, cfg.neutral_owner);
                            const std::int32_t cx_t = klx + static_cast<std::int32_t>(fw / 2u);
                            const std::int32_t cy_t = kly + static_cast<std::int32_t>(fh / 2u);
                            for (std::int32_t ty = 0; ty < static_cast<std::int32_t>(isl.h); ++ty) {
                                for (std::int32_t tx = 0; tx < static_cast<std::int32_t>(isl.w); ++tx) {
                                    const std::int32_t ddx = tx - cx_t;
                                    const std::int32_t ddy = ty - cy_t;
                                    if (ddx * ddx + ddy * ddy <= 144) {
                                        owners[static_cast<std::size_t>(ty) * isl.w +
                                               static_cast<std::size_t>(tx)] = 0u;
                                    }
                                }
                            }
                            isl.owner_runs.clear();
                            for (std::size_t ti = 0; ti < ntiles;) {
                                const std::uint32_t ov = owners[ti];
                                std::size_t run = 1;
                                while (ti + run < ntiles && owners[ti + run] == ov) {
                                    ++run;
                                }
                                isl.owner_runs.emplace_back(ov, static_cast<std::uint32_t>(run));
                                ti += run;
                            }
                            if (std::find(isl.players_present.begin(), isl.players_present.end(),
                                          npid) == isl.players_present.end()) {
                                isl.players_present.push_back(npid);
                                std::sort(isl.players_present.begin(), isl.players_present.end());
                            }
                        }
                    }
                }
            }
            break;
        }
    }

    // Apply resolved INSELLNK ore marks onto island mountain slots (Iron/Gold/Salt/Gems/Marble)
    // using real FigurenHeader WARE names ("EISENERZ"=1560, "GOLD"=1561, "SALZSTEIN"=1562,
    // "EDELSTEINE"=1563, "MAMORSTEIN"=1564) so Endless maps have rich, non-monoculture deposits.
    auto find_ore_kind = [&](std::string_view ware, std::uint32_t fallback) -> std::uint32_t {
        for (const sim::FigureType& ft : reg.types->figure_types()) {
            if (ft.bewohntype == 145u && ft.ware == ware) {
                return ft.id;
            }
        }
        return fallback;
    };
    const std::uint32_t iron_kind = find_ore_kind("EISENERZ", 1560u);
    const std::uint32_t gold_kind = find_ore_kind("GOLD", 1561u);
    const std::uint32_t salt_kind = find_ore_kind("SALZSTEIN", 1562u);
    const std::uint32_t gems_kind = find_ore_kind("EDELSTEINE", 1563u);
    const std::uint32_t marble_kind = find_ore_kind("MAMORSTEIN", 1564u);
    const std::array<std::uint32_t, 4> ore_kind_by_mark = {
        iron_kind,
        gold_kind,
        salt_kind,
        gems_kind,
    };
    auto add_unique = [](std::vector<std::uint32_t>& vec, std::uint32_t kind) {
        if (std::find(vec.begin(), vec.end(), kind) == vec.end()) {
            vec.push_back(kind);
        }
    };
    std::uint32_t salt_assigned = 0;
    for (std::size_t i = 0; i < res.value().links.size() && i < gen.value().loaded.links.size();
         ++i) {
        const auto& rl = res.value().links[i];
        const std::uint32_t slot_id = gen.value().loaded.links[i].number & 0xFFFFu;
        for (auto& isl : gen.value().loaded.spec.islands) {
            if (isl.slot.v != slot_id || isl.ore_objects.empty()) {
                continue;
            }
            std::vector<std::uint32_t> desired;
            for (std::size_t m = 0; m < ore_kind_by_mark.size() && m < rl.ore_marks.size(); ++m) {
                if (rl.ore_marks[m] != 0u) {
                    add_unique(desired, ore_kind_by_mark[m]);
                }
            }
            if (desired.empty()) {
                // Climate-matched default when link resolver left an island unmarked.
                if (isl.climate >= 5u) {
                    add_unique(desired, gold_kind);
                } else {
                    add_unique(desired, iron_kind);
                }
            }
            // Guarantee northern/tundra islands with >= 2 slots carry Salt if sparse.
            if ((isl.climate == 1u || isl.climate == 2u) && isl.ore_objects.size() >= 2u &&
                salt_assigned < 3u) {
                add_unique(desired, salt_kind);
            }
            // Never stamp a multi-mountain island with only one ore kind (e.g. all-Salt):
            // supplement with climate-authentic secondary/tertiary deposits.
            if (isl.ore_objects.size() >= 2u && desired.size() < 2u) {
                if (isl.climate == 1u || isl.climate == 2u) {
                    add_unique(desired, iron_kind);
                    if (desired.size() < 2u) {
                        add_unique(desired, salt_kind);
                    }
                } else if (isl.climate == 3u || isl.climate == 4u) {
                    add_unique(desired, iron_kind);
                    if (desired.size() < 2u) {
                        add_unique(desired, ((i & 1u) == 0u) ? gold_kind : marble_kind);
                    }
                } else {
                    add_unique(desired, gold_kind);
                    if (desired.size() < 2u) {
                        add_unique(desired, ((i & 1u) == 0u) ? gems_kind : iron_kind);
                    }
                }
            }
            if (isl.ore_objects.size() >= 3u && desired.size() < 3u) {
                if (isl.climate >= 5u) {
                    add_unique(desired, gems_kind);
                    add_unique(desired, iron_kind);
                } else if (isl.climate == 3u || isl.climate == 4u) {
                    add_unique(desired, gold_kind);
                    add_unique(desired, marble_kind);
                } else {
                    add_unique(desired, ((i & 1u) == 0u) ? marble_kind : gold_kind);
                }
            }
            for (std::size_t oi = 0; oi < isl.ore_objects.size(); ++oi) {
                const std::uint32_t kind = desired[oi % desired.size()];
                isl.ore_objects[oi].type = kind;
                if (kind == salt_kind) {
                    ++salt_assigned;
                }
            }
            break;
        }
    }

    auto world = sim::World::create(gen.value().loaded.spec, reg.types, cfg, rules, seams,
                                    sim::serial_executor(), ext);
    if (!world) {
        return world.error();
    }

    return ResolvedEndlessWorld{std::move(world).value(), std::move(reg.types),
                                std::move(gen).value(), std::move(res).value(),
                                std::move(template_paths), std::move(inline_bytes)};
}

} // namespace anno::sim_load
