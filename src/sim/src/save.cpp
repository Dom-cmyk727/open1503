// The save frame: World::save and World::load.
//
//   "A3SV"                      4 bytes
//   u32 save version            kSaveVersion
//   u32 stream version          kStateHashVersion
//   u64 script schema           kScriptSchema
//   u8  PRNG table kind         0 = the original msvc_rand_sequence(2048, 1);
//                               1 = custom: u64 n, n x u16
//   10 sections                  u64 byte length, then the section's bytes: the
//                               top-level scopes of the stream, in order (header,
//                               clock_rng, settings, ids, players, islands, figures,
//                               events, timers_monopoly, script)
//   terrain blobs               per present island, in slot order: bool present,
//                               then height (u64 n + bytes), gfx (u64 n + u16s),
//                               fertility (u64 n + bytes)
//   u64 FNV-1a 64               of everything before it
//
// The sections are the same field lists the hash runs (state_fields.hpp), each
// into its own archive; the length in front lets a reader bound a section before
// it parses it. Unknown section versions/extensions are refused (§9.7). The version check is exact:
// a save of version v is rejected by v + 1 with a clear message. Original
// savegames are not read (their layout cannot be validated without an x86
// Windows oracle).
#include <algorithm>
#include <array>
#include <cassert>
#include <string>
#include <utility>
#include <vector>

#include <anno/sim/archive.hpp>
#include <anno/sim/building.hpp>
#include <anno/sim/site_checks.hpp>
#include <anno/sim/terrain_view.hpp>
#include <anno/sim/walk_cells.hpp>
#include <anno/sim/create.hpp>
#include <anno/sim/freight.hpp>
#include <anno/sim/hash.hpp>
#include <anno/sim/state_fields.hpp>
#include <anno/sim/world.hpp>

namespace anno::sim {

std::vector<std::uint8_t> StateIO::save(const World& w) {
    return save_with_extensions(w, w.extensions_);
}
formats::Result<World, std::string> StateIO::load(std::span<const std::uint8_t> bytes,
                                                  std::shared_ptr<const TypeRegistry> types,
                                                  Seams seams) {
    ExtensionContext extensions;
    auto result = load_with_extensions(bytes, std::move(types), std::move(seams), extensions);
    if (result.ok()) {
        result.value().extensions_ = std::move(extensions);
        result.value().island_grid_.rebuild(result.value().islands_,
                                            result.value().settings_.world_width,
                                            result.value().settings_.world_height);
    }
    return result;
}

std::vector<std::uint8_t> World::save() const {
    return StateIO::save(*this);
}

formats::Result<World, std::string> World::load(std::span<const std::uint8_t> bytes,
                                                std::shared_ptr<const TypeRegistry> types,
                                                Seams seams) {
    return StateIO::load(bytes, std::move(types), std::move(seams));
}

formats::Result<bool, std::string> World::upgrade_seams(Seams seams) {
    if (const std::string err = validate_seams(seams, config_); !err.empty()) {
        return err;
    }
    seams_ = std::move(seams);
    return true;
}

std::size_t World::repair_legacy_native_coastal_posts() {
    std::size_t repaired = 0u;
    for (auto& isl_opt : islands_) {
        if (!isl_opt || !isl_opt->terrain) {
            continue;
        }
        Island& isl = *isl_opt;
        const auto grid = VertexGrid::of(isl);
        if (!grid.ok()) {
            continue;
        }
        bool isl_changed = false;
        for (auto& city_opt : isl.cities) {
            if (!city_opt) {
                continue;
            }
            City& city = *city_opt;
            const Player* owner = players_.find(city.owner);
            if (owner == nullptr || owner->kind != 14u) {
                continue; // Strictly verified Native Peoples only.
            }
            for (BuildingList& list : city.index.lists) {
                for (auto& b_opt : list.slots) {
                    if (!b_opt) {
                        continue;
                    }
                    Building& b = *b_opt;
                    const BuildingType* bt = types_->find(b.type);
                    if (bt == nullptr || bt->prodtype != 35u || b.byte0f != 128u) {
                        continue; // Only legacy sentinel height-128 native Kontors.
                    }
                    const auto [old_fw, old_fh] = footprint(*bt, b.rotation);
                    // Verify corroborating low coastal vertex grid (never touch high plateaus).
                    std::uint8_t min_v = 255u;
                    std::uint8_t max_v = 0u;
                    bool grid_ok = true;
                    for (std::uint32_t dy = 0u; dy <= old_fh && grid_ok; ++dy) {
                        for (std::uint32_t dx = 0u; dx <= old_fw; ++dx) {
                            const auto v = grid.at(static_cast<std::int64_t>(b.x) + dx,
                                                   static_cast<std::int64_t>(b.y) + dy);
                            if (!v) {
                                grid_ok = false;
                                break;
                            }
                            min_v = std::min(min_v, *v);
                            max_v = std::max(max_v, *v);
                        }
                    }
                    if (!grid_ok || max_v > 64u || max_v < 32u) {
                        continue;
                    }
                    const site::Origin origin{b.x, b.y};
                    if (min_v > 16u) {
                        // No corner in the water: a coast only if the site rule accepts it, as it
                        // does when the shore drops to 24 at the post and to the sea just outside.
                        bool fits_coast = false;
                        for (std::uint8_t cand = 0u; cand < 4u && !fits_coast; ++cand) {
                            fits_coast = footprint(*bt, cand) == footprint(*bt, b.rotation) &&
                                         site::coast_height_check(grid, *bt, cand, origin).result ==
                                             site::TerrainResult::Accepted;
                        }
                        if (!fits_coast) {
                            continue;
                        }
                    }
                    auto water_edge_open = [&](std::uint8_t rot) -> int {
                        int water_cnt = 0;
                        const auto [fw, fh] = footprint(*bt, rot);
                        for (std::uint32_t i = 0u; i < (rot & 1u ? fh : fw); ++i) {
                            std::int64_t sx = b.x;
                            std::int64_t sy = b.y;
                            switch (rot & 3u) {
                            case 0u:
                                sx = static_cast<std::int64_t>(b.x) + i;
                                sy = static_cast<std::int64_t>(b.y) + fh;
                                break;
                            case 1u:
                                sx = static_cast<std::int64_t>(b.x) + fw;
                                sy = static_cast<std::int64_t>(b.y) + i;
                                break;
                            case 2u:
                                sx = static_cast<std::int64_t>(b.x) + i;
                                sy = static_cast<std::int64_t>(b.y) - 1;
                                break;
                            default:
                                sx = static_cast<std::int64_t>(b.x) - 1;
                                sy = static_cast<std::int64_t>(b.y) + i;
                                break;
                            }
                            const auto v = grid.at(sx, sy);
                            if (v && *v <= 16u) {
                                ++water_cnt;
                            }
                        }
                        return water_cnt;
                    };

                    std::uint8_t new_rot = b.rotation & 3u;
                    std::uint8_t new_h = 48u;
                    const auto cur_v = site::coast_height_check(grid, *bt, new_rot, origin);
                    if (cur_v.result == site::TerrainResult::Accepted) {
                        new_h = cur_v.result_byte != 0u ? cur_v.result_byte : std::uint8_t{48u};
                    } else {
                        int best_open = -1;
                        for (std::uint8_t cand = 0u; cand < 4u; ++cand) {
                            const auto [cfw, cfh] = footprint(*bt, cand);
                            if (cfw != old_fw || cfh != old_fh) {
                                continue; // Never change footprint bounds on a live building.
                            }
                            const auto tv = site::coast_height_check(grid, *bt, cand, origin);
                            if (tv.result == site::TerrainResult::Accepted) {
                                const int open = water_edge_open(cand);
                                if (open > best_open) {
                                    best_open = open;
                                    new_rot = cand;
                                    new_h = tv.result_byte != 0u ? tv.result_byte
                                                                 : std::uint8_t{48u};
                                }
                            }
                        }
                    }
                    b.rotation = new_rot;
                    b.byte0f = new_h;
                    static_cast<void>(place_object_record(isl.tiles, *types_, *bt, b.x, b.y,
                                                          b.rotation, 0u, b.byte0f));
                    isl_changed = true;
                    ++repaired;
                }
            }
        }
        if (isl_changed) {
            ++isl.cache.building_revision;
        }
    }
    return repaired;
}

} // namespace anno::sim
