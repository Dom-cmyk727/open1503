// World::advance, the figure registry tick and the effect merge (
// §5.3, §5.7–§5.10, §4.11; stages S7 and S12). The island phase is island_tick.cpp.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

#include <anno/sim/apply.hpp>
#include <anno/sim/city_booking.hpp>
#include <anno/sim/clock.hpp>
#include <anno/sim/create.hpp>
#include <anno/sim/draw.hpp>
#include <anno/sim/driver.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/freight.hpp>
#include <anno/sim/harvest.hpp>
#include <anno/sim/house_tick.hpp>
#include <anno/sim/inn.hpp>
#include <anno/sim/island_tick.hpp>
#include <anno/sim/market_storage.hpp>
#include <anno/sim/mason.hpp>
#include <anno/sim/player.hpp>
#include <anno/sim/resident_job.hpp>
#include <anno/sim/scheduler.hpp>
#include <anno/sim/ship.hpp>
#include <anno/sim/ship_mover.hpp>
#include <anno/sim/tick.hpp>
#include <anno/sim/timers.hpp>
#include <anno/sim/transport.hpp>
#include <anno/sim/wildlife.hpp>
#include <anno/sim/wildlife_index.hpp>
#include <anno/sim/world.hpp>

#include "mission.hpp"
#include "scheduler_internal.hpp"

namespace anno::sim {

// ---------------------------------------------------------------------------
// The world: advance and the effect merge. Scheduler is the friend of World that
// reaches its private state; everything else in this file works on views.

namespace {

/// The context of one per-player seam call (Seams::player_groups, Seams::defeat),
/// bound to the PlayerHooks of player_tick.
struct PlayerPassCtx {
    World* world = nullptr;
    const TickContext* ctx = nullptr;
    const Seam<Seams::PlayerPass>* seam = nullptr;
    CountingDraw* draws = nullptr;
};

/// The context of the AI call (Seams::ai), bound to PlayerHooks::ai.
struct AiCtx {
    World* world = nullptr;
    const TickContext* ctx = nullptr;
    CountingDraw* draws = nullptr;
};

/// |delta| as a u32, cut at 0xFFFFFFFF.
std::uint32_t magnitude32(std::int64_t delta) {
    const std::uint64_t m = delta < 0 ? std::uint64_t{0} - static_cast<std::uint64_t>(delta)
                                      : static_cast<std::uint64_t>(delta);
    return m > std::numeric_limits<std::uint32_t>::max() ? std::numeric_limits<std::uint32_t>::max()
                                                         : static_cast<std::uint32_t>(m);
}

/// Adds the draws of one call to the advance's per-site totals (site order).
void add_draws(std::vector<DrawRecord>& total, const std::vector<DrawRecord>& more) {
    for (const DrawRecord& r : more) {
        auto it = std::find_if(total.begin(), total.end(),
                               [&](const DrawRecord& x) { return x.site == r.site; });
        if (it != total.end()) {
            it->count += r.count;
        } else {
            total.push_back(r);
        }
    }
    std::sort(total.begin(), total.end(), [](const DrawRecord& a, const DrawRecord& b) {
        return static_cast<int>(a.site) < static_cast<int>(b.site);
    });
}

} // namespace

Island* Scheduler::island_of_id(World& w, IslandId id) {
    if (!id.valid() || id.v >= w.islands_.size() || !w.islands_[id.v].has_value()) {
        return nullptr;
    }
    return &*w.islands_[id.v];
}

City* Scheduler::city_of_ref(World& w, CityRef ref) {
    Island* is = island_of_id(w, ref.island);
    return is != nullptr ? is->city(ref.city) : nullptr;
}

void Scheduler::record_fault(World& w, const FaultRecord& fault) {
    if (!w.faulted_) {
        w.faulted_ = true;
        w.fault_message_ = fault_message(fault);
    }
}

void Scheduler::release_counter(World& w, BuildingId home, std::uint32_t home_counter) {
    Island* is = island_of_id(w, island_of(home));
    Building* b = is != nullptr ? find_building_mut(*is, home) : nullptr;
    std::uint32_t* counter = b != nullptr ? figure_counter(b->payload, home_counter) : nullptr;
    if (counter != nullptr && *counter > 0) {
        --*counter;
    }
}

void Scheduler::release_walker(World& w, BuildingId home, std::uint32_t slot, FigureId figure) {
    // A House holds its walkers as ids: the slot is cleared only while it still names this figure
    // (an old job never clears a newer owner's slot).
    Island* is = island_of_id(w, island_of(home));
    Building* b = is != nullptr ? find_building_mut(*is, home) : nullptr;
    House* h = b != nullptr ? std::get_if<House>(&b->payload) : nullptr;
    if (h != nullptr && slot < h->walkers.size() && h->walkers[slot] == figure) {
        h->walkers[slot] = FigureId{};
    }
}

void Scheduler::merge(World& w, Effects& fx, std::uint64_t tick, std::uint32_t t, bool in_advance) {
    // 1. Spawns: a figure per request, id from the world counter, slot by the group
    // list's policy (A6), and a FigureSpawned event.
    for (const SpawnRequest& s : fx.spawns) {
        // Enhanced Fur Trapper (824, job 0x0d): only dispatch when a reachable live PELZTIER
        // (138) exists in action_radius (12) so the trapper never flickers at the door without prey.
        std::optional<FigureId> trapper_prey;
        FixedPos spawn_pos = s.pos;
        if (w.rules_.forestry_claim_hygiene && s.job == kJobHunterBow && s.home.valid()) {
            Island* hi = island_of_id(w, island_of(s.home));
            Building* hb = hi != nullptr ? find_building_mut(*hi, s.home) : nullptr;
            const BuildingType* bt = hb != nullptr ? w.types_->find(hb->type) : nullptr;
            if (hi == nullptr || hb == nullptr || bt == nullptr) {
                release_counter(w, s.home, s.home_counter);
                continue;
            }
            const auto [fw, fh] = footprint(*bt, hb->rotation);
            const std::int32_t x0 = hb->x;
            const std::int32_t y0 = hb->y;
            const std::int32_t x1 = hb->x + std::max<std::int32_t>(1, static_cast<std::int32_t>(fw)) - 1;
            const std::int32_t y1 = hb->y + std::max<std::int32_t>(1, static_cast<std::int32_t>(fh)) - 1;
            const auto doors = lodge_doorsteps(*hi, *w.types_, w.config_, x0, y0, x1, y1);
            const FixedPos center{(x0 + x1 + 1) * 128, (y0 + y1 + 1) * 128};
            const std::int32_t rad = bt->action_radius > 0u ? static_cast<std::int32_t>(bt->action_radius) : 12;
            const auto prey_from = [&](TileXY start) {
                return find_nearest_huntable_prey(*hi, *w.types_, w.config_, w.figures_,
                                                  w.extensions_.wildlife, center, start, rad,
                                                  kGoodsPelztier, &w.wildlife_index_);
            };
            if (doors.empty()) {
                trapper_prey = prey_from(TileXY{tile_of_q8(s.pos.x), tile_of_q8(s.pos.y)});
            }
            for (const TileXY door : doors) {
                trapper_prey = prey_from(door);
                if (trapper_prey) {
                    spawn_pos = FixedPos{door.x * 256 + 128, door.y * 256 + 128};
                    break;
                }
            }
            if (!trapper_prey) {
                release_counter(w, s.home, s.home_counter);
                continue;
            }
        }
        // An id space that is used up (next_figure at the invalid id, a state the
        // loader accepts), an id already in the registry or a list that cannot grow
        // is refused by add_figure.
        Figure f;
        f.id = FigureId{w.ids_.next_figure};
        f.kind = s.figure_kind;
        f.owner = s.owner;
        f.home = s.home;
        f.home_counter = s.home_counter;
        f.transport.target = s.patrol_target;
        f.job = s.job;
        f.pos = spawn_pos;
        f.cargo_goods = s.cargo_goods;
        if (s.harvest) {
            f.harvest = HarvestState{}; // Start, the first delay owed
        }
        if (s.resident) {
            // A house walker needs an empty walker slot of a House (L2): else no figure, and
            // nothing was taken at the tick, so there is nothing to give back.
            Island* hi = island_of_id(w, island_of(s.home));
            Building* hb = hi != nullptr ? find_building_mut(*hi, s.home) : nullptr;
            House* hh = hb != nullptr ? std::get_if<House>(&hb->payload) : nullptr;
            if (hh == nullptr || s.home_counter >= hh->walkers.size() ||
                hh->walkers[s.home_counter].valid()) {
                continue;
            }
            ResidentState rs;
            rs.cargo.assign(w.config_.resident_cargo_slots, ResidentCargo{});
            f.resident = std::move(rs);
        }
        f.born = t;
        f.stamp = static_cast<std::uint16_t>(t); // the unit's +8 from its creation
        if (add_figure(w.figures_, f, w.config_, w.rules_) == kNoSlot) {
            // No figure: the tick raised the home counter for it, so it is taken back
            // here, or the building would count a carrier that no release can ever
            // clear (F35).
            release_counter(w, s.home, s.home_counter);
            continue;
        }
        ++w.ids_.next_figure;
        if (trapper_prey) {
            w.extensions_.wildlife.upsert_mission(
                HunterMission{f.id, *trapper_prey, HuntPhase::Approach, 0u, 0u});
        }
        if (s.resident) {
            // The same house the slot check above found (nothing ran in between); looked up again
            // with the same guards so no path dereferences a null.
            Island* hi = island_of_id(w, island_of(s.home));
            Building* hb = hi != nullptr ? find_building_mut(*hi, s.home) : nullptr;
            if (House* hh = hb != nullptr ? std::get_if<House>(&hb->payload) : nullptr) {
                hh->walkers[s.home_counter] = f.id;
            }
        }
        SimEvent e;
        e.kind = SimEventKind::FigureSpawned;
        e.tick = tick;
        e.player = s.owner;
        e.building = s.home;
        e.figure = f.id;
        e.code = s.figure_kind;
        e.x = s.pos.x / 256;
        e.y = s.pos.y / 256;
        fx.ui.push_back(e);
    }
    // Hunters run serially. The next hunter sees both depleted habitat and credited goods.
    if (fx.hunt) {
        const auto id = fx.hunt->lodge;
        if (Island* is = island_of_id(w, island_of(id))) {
            const auto it = is->cache.by_id.find(id);
            if (it != is->cache.by_id.end()) {
                if (City* city = is->city(it->second.city.city)) {
                    w.extensions_.hunting.apply(*fx.hunt, tick, city->stock);
                }
            }
        }
    }
    if (fx.whaler) {
        const auto id = fx.whaler->whaler;
        if (Island* is = island_of_id(w, island_of(id))) {
            const auto it = is->cache.by_id.find(id);
            if (it != is->cache.by_id.end()) {
                if (City* city = is->city(it->second.city.city)) {
                    w.extensions_.whaling.apply(*fx.whaler, tick, city->stock);
                }
            }
        }
    }
    for (const auto& ca : fx.cannonworks) {
        w.extensions_.siege_arsenal.apply(ca, tick);
    }
    for (const auto& fa : fx.fire_actions) {
        w.extensions_.fires.apply(fa, tick);
    }
    for (const WildlifeOp& op : fx.wildlife_ops) {
        WildlifeState& ws = w.extensions_.wildlife;
        switch (op.kind) {
        case WildlifeOp::Kind::MarkSeeded:
            ws.mark_seeded(op.island);
            break;
        case WildlifeOp::Kind::SeedIsland: {
            ws.mark_seeded(op.island);
            Island* isl = island_of_id(w, op.island);
            if (isl == nullptr || op.chunk_slots.empty()) {
                break;
            }
            auto skey = [](const WildlifeSpawn& s) { return std::tuple{s.island, s.y, s.x}; };
            std::vector<WildlifeSpawn> batch;
            batch.reserve(op.chunk_slots.size());
            for (const TileXY tile : op.chunk_slots) {
                batch.push_back(WildlifeSpawn{op.island, tile.x, tile.y, 0u, FigureId{}});
            }
            std::sort(batch.begin(), batch.end(),
                      [&](const WildlifeSpawn& a, const WildlifeSpawn& b) {
                          return skey(a) < skey(b);
                      });
            batch.erase(std::unique(batch.begin(), batch.end(),
                                    [&](const WildlifeSpawn& a, const WildlifeSpawn& b) {
                                        return skey(a) == skey(b);
                                    }),
                        batch.end());
            // Merge batch into ws.spawns in O(N) once instead of O(N^2) single-item inserts.
            const std::size_t old_sz = ws.spawns.size();
            ws.spawns.insert(ws.spawns.end(), batch.begin(), batch.end());
            std::inplace_merge(ws.spawns.begin(),
                               ws.spawns.begin() + static_cast<std::ptrdiff_t>(old_sz),
                               ws.spawns.end(),
                               [&](const WildlifeSpawn& a, const WildlifeSpawn& b) {
                                   return skey(a) < skey(b);
                               });
            ws.spawns.erase(std::unique(ws.spawns.begin(), ws.spawns.end(),
                                        [&](const WildlifeSpawn& a, const WildlifeSpawn& b) {
                                            return skey(a) == skey(b);
                                        }),
                            ws.spawns.end());
            auto slots = std::ranges::equal_range(ws.spawns, op.island, {}, &WildlifeSpawn::island);
            std::uint64_t min_ready = WildlifeIndex::kReadyNone;
            for (WildlifeSpawn& sp : slots) {
                if (sp.figure.valid()) {
                    continue;
                }
                if (sp.ready_tick > tick) {
                    min_ready = std::min(min_ready, sp.ready_tick);
                    continue;
                }
                if (!w.wildlife_index_.walkable(*isl, *w.types_, w.config_, sp.x, sp.y, true)) {
                    continue;
                }
                std::uint64_t h_slot =
                    (static_cast<std::uint64_t>(op.island.v) * 0x9E3779B97F4A7C15ULL) ^
                    (static_cast<std::uint64_t>(static_cast<std::uint32_t>(sp.x)) *
                     0xBF58476D1CE4E5B9ULL) ^
                    (static_cast<std::uint64_t>(static_cast<std::uint32_t>(sp.y)) *
                     0x94D049BB133111EBULL);
                h_slot ^= h_slot >> 30;
                h_slot *= 0xBF58476D1CE4E5B9ULL;
                h_slot ^= h_slot >> 27;
                std::uint64_t h = h_slot ^ ((tick / 1000u) * 0x517CC1B727220A95ULL);
                h ^= h >> 30;
                h *= 0xBF58476D1CE4E5B9ULL;
                h ^= h >> 27;
                const std::uint32_t kind = wildlife_climate_species(
                    isl->climate, static_cast<std::uint32_t>((h_slot >> 16) & 31u));
                if (w.types_->find_figure_type(kind) == nullptr) {
                    continue;
                }
                const WildlifeSpeciesInfo* info = wildlife_species_info(kind);
                Figure f;
                f.id = FigureId{w.ids_.next_figure};
                f.kind = kind;
                f.owner = PlayerId{};
                f.job = 0x3Eu;
                f.pos = FixedPos{sp.x * 256 + 128, sp.y * 256 + 128};
                f.hp = info != nullptr ? info->max_hp : 40u;
                f.dir16 = static_cast<std::uint8_t>((h >> 8) & 15u);
                f.born = t;
                f.stamp = static_cast<std::uint16_t>(t);
                f.transport.step = TransportStep::Load;
                f.transport.wait = static_cast<std::uint32_t>(250u + ((h >> 24) % 1500u));
                if (add_figure(w.figures_, f, w.config_, w.rules_) == kNoSlot) {
                    continue;
                }
                ++w.ids_.next_figure;
                sp.figure = f.id;
                WildlifeAgent ag;
                ag.figure = f.id;
                ag.island = op.island;
                ag.home_x = sp.x;
                ag.home_y = sp.y;
                if (info != nullptr && info->is_predator) {
                    // Spread across the full satiety cycle so predators never phase-lock in waves.
                    ag.next_hunt_tick = tick + 15000u + (h % kPredatorSatietyTicks);
                }
                ws.agents.push_back(ag);
            }
            w.wildlife_index_.set_island_min_ready(op.island, min_ready);
            w.wildlife_index_.mark_island_chunks_synced(*isl);
            w.wildlife_index_.invalidate_herds();
            std::sort(ws.agents.begin(), ws.agents.end(),
                      [](const WildlifeAgent& a, const WildlifeAgent& b) {
                          return a.figure < b.figure;
                      });
            break;
        }
        case WildlifeOp::Kind::SyncChunk: {
            Island* isl = island_of_id(w, op.island);
            if (isl == nullptr) {
                break;
            }
            const TileRect r = isl->rect();
            const std::int32_t edge =
                w.config_.chunk_edge > 0u ? static_cast<std::int32_t>(w.config_.chunk_edge) : 8;
            const std::int32_t x0 = r.x0 + op.cx * edge;
            const std::int32_t y0 = r.y0 + op.cy * edge;
            const std::int32_t x1 = x0 + edge;
            const std::int32_t y1 = y0 + edge;
            // The save invariant is (island, y, x) order. Sweep only these rows of the island,
            // instead of visiting the whole world's spawn table four times per fauna chunk.
            auto island_slots = [&] {
                return std::ranges::equal_range(ws.spawns, op.island, {}, &WildlifeSpawn::island);
            };
            auto slots = island_slots();
            const auto first = std::ranges::lower_bound(slots, y0, {}, &WildlifeSpawn::y);
            const auto last = std::ranges::lower_bound(first, slots.end(), y1, {}, &WildlifeSpawn::y);
            auto in_chunk = [&](const WildlifeSpawn& sp) { return sp.x >= x0 && sp.x < x1; };
            auto in_wanted = [&](std::int32_t x, std::int32_t y) {
                return std::any_of(op.chunk_slots.begin(), op.chunk_slots.end(),
                                   [&](TileXY p) { return p.x == x && p.y == y; });
            };
            // Reconcile bound figures and prune invalid unoccupied slots in this chunk.
            bool vacated_any = false;
            for (auto it = first; it != last; ++it) {
                WildlifeSpawn& sp = *it;
                if (!in_chunk(sp) || !sp.figure.valid()) {
                    continue;
                }
                const Figure* lf = w.wildlife_index_.figure_of(w.figures_, sp.figure);
                if (lf == nullptr || lf->expiry_stamp.has_value() || lf->hp == 0u ||
                    (lf->state_word & kWildlifeDeadStateBit) != 0u) {
                    sp.figure = FigureId{};
                    if (sp.ready_tick < tick) {
                        sp.ready_tick = tick + kWildlifeRespawnTicks;
                    }
                    w.wildlife_index_.note_island_vacant(op.island, sp.ready_tick);
                    vacated_any = true;
                }
            }
            const auto kept = std::remove_if(first, last, [&](const WildlifeSpawn& sp) {
                return in_chunk(sp) && !sp.figure.valid() && !in_wanted(sp.x, sp.y);
            });
            auto chunk_count = static_cast<std::size_t>(std::count_if(first, kept, in_chunk));
            bool edited = kept != last;
            if (edited) {
                ws.spawns.erase(kept, last);
            }
            auto skey = [](const WildlifeSpawn& s) { return std::tuple{s.island, s.y, s.x}; };
            bool inserted_vacant = false;
            for (const TileXY tile : op.chunk_slots) {
                if (chunk_count >= op.chunk_slots.size()) {
                    break;
                }
                WildlifeSpawn cand{op.island, tile.x, tile.y, 0u, FigureId{}};
                const auto it = std::ranges::lower_bound(ws.spawns, skey(cand), {}, skey);
                if (it == ws.spawns.end() || skey(*it) != skey(cand)) {
                    ws.spawns.insert(it, cand);
                    edited = true;
                    inserted_vacant = true;
                    ++chunk_count;
                }
            }
            // Materialize eligible unoccupied spawn slots on this island only when at least one
            // slot may be ready, avoiding O(island spawns) scans on every quiet chunk sweep.
            if (inserted_vacant || vacated_any ||
                w.wildlife_index_.island_may_spawn(op.island, tick)) {
                if (edited) {
                    slots = island_slots(); // insertion or erasure may have invalidated endpoints
                }
                std::uint64_t min_ready = WildlifeIndex::kReadyNone;
                for (WildlifeSpawn& sp : slots) {
                    if (sp.figure.valid()) {
                        continue;
                    }
                    if (sp.ready_tick > tick) {
                        min_ready = std::min(min_ready, sp.ready_tick);
                        continue;
                    }
                    if (!w.wildlife_index_.walkable(*isl, *w.types_, w.config_, sp.x, sp.y, true)) {
                        continue;
                    }
                    // Bind each spawn slot's species role deterministically to (island, x, y)
                    // without tick so hunting Fleischtier never ratchets slots into predators.
                    std::uint64_t h_slot =
                        (static_cast<std::uint64_t>(op.island.v) * 0x9E3779B97F4A7C15ULL) ^
                        (static_cast<std::uint64_t>(static_cast<std::uint32_t>(sp.x)) *
                         0xBF58476D1CE4E5B9ULL) ^
                        (static_cast<std::uint64_t>(static_cast<std::uint32_t>(sp.y)) *
                         0x94D049BB133111EBULL);
                    h_slot ^= h_slot >> 30;
                    h_slot *= 0xBF58476D1CE4E5B9ULL;
                    h_slot ^= h_slot >> 27;
                    std::uint64_t h = h_slot ^ ((tick / 1000u) * 0x517CC1B727220A95ULL);
                    h ^= h >> 30;
                    h *= 0xBF58476D1CE4E5B9ULL;
                    h ^= h >> 27;
                    const std::uint32_t kind = wildlife_climate_species(
                        isl->climate, static_cast<std::uint32_t>((h_slot >> 16) & 31u));
                    if (w.types_->find_figure_type(kind) == nullptr) {
                        continue;
                    }
                    const WildlifeSpeciesInfo* info = wildlife_species_info(kind);
                    Figure f;
                    f.id = FigureId{w.ids_.next_figure};
                    f.kind = kind;
                    f.owner = PlayerId{};
                    f.job = 0x3Eu; // kJobWildlife
                    f.pos = FixedPos{sp.x * 256 + 128, sp.y * 256 + 128};
                    f.hp = info != nullptr ? info->max_hp : 40u;
                    f.dir16 = static_cast<std::uint8_t>((h >> 8) & 15u);
                    f.born = t;
                    f.stamp = static_cast<std::uint16_t>(t);
                    f.transport.step = TransportStep::Load;
                    f.transport.wait = static_cast<std::uint32_t>(250u + ((h >> 24) % 1500u));
                    if (add_figure(w.figures_, f, w.config_, w.rules_) == kNoSlot) {
                        continue;
                    }
                    ++w.ids_.next_figure;
                    sp.figure = f.id;
                    WildlifeAgent ag;
                    ag.figure = f.id;
                    ag.island = op.island;
                    ag.home_x = sp.x;
                    ag.home_y = sp.y;
                    if (info != nullptr && info->is_predator) {
                        ag.next_hunt_tick = tick + 15000u + (h % kPredatorSatietyTicks);
                    }
                    ws.upsert_agent(ag);
                    w.wildlife_index_.on_agent_added(ws, ag);
                }
                w.wildlife_index_.set_island_min_ready(op.island, min_ready);
            }
            w.wildlife_index_.mark_chunk_synced(*isl, op.cx, op.cy);
            break;
        }
        case WildlifeOp::Kind::UpsertAgent:
            if (const Figure* f = find_figure(w.figures_, op.agent.figure);
                f != nullptr && !f->expiry_stamp.has_value()) {
                ws.upsert_agent(op.agent);
            }
            break;
        case WildlifeOp::Kind::DamageWildlife: {
            Figure* tgt = find_figure(w.figures_, op.target);
            if (tgt == nullptr || tgt->expiry_stamp.has_value() || tgt->hp == 0u) {
                break;
            }
            if (tgt->hp > op.amount) {
                tgt->hp -= op.amount;
                break;
            }
            tgt->hp = 0u;
            tgt->state_word |= kWildlifeDeadStateBit;
            tgt->transport.route.clear();
            tgt->transport.next = 0u;
            tgt->transport.along = 0u;
            tgt->transport.wait = 0u;
            // Release spawn slot immediately upon death (40 s on predator kills so predators never
            // starve hunting lodges; 60 s on hunter kills sustains active lodges).
            const std::uint64_t respawn_cd =
                op.flag ? (kWildlifeRespawnTicks / 3u) : (kWildlifeRespawnTicks / 2u);
            const std::optional<WildlifeAgent> prev_ag = [&]() -> std::optional<WildlifeAgent> {
                const WildlifeAgent* p = w.wildlife_index_.agent_of(ws, op.target);
                return p != nullptr ? std::optional<WildlifeAgent>(*p) : std::nullopt;
            }();
            if (prev_ag.has_value()) {
                ws.release_spawn_at(prev_ag->island, prev_ag->home_x, prev_ag->home_y, op.target,
                                    tick + respawn_cd);
                w.wildlife_index_.note_island_vacant(prev_ag->island, tick + respawn_cd);
            } else {
                ws.release_spawn_for_figure(op.target, tick + respawn_cd);
            }
            if (op.flag) {
                // Predator kill: consumes carcass right away.
                end_figure(w.figures_, *tgt, t, fx);
                ws.erase_agent(op.target);
                if (prev_ag.has_value()) {
                    w.wildlife_index_.on_agent_removed(ws, *prev_ag);
                }
            } else if (WildlifeAgent* ag = ws.find_agent_mut(op.target)) {
                ag->corpse_until = tick + kWildlifeCorpseTicks;
                ag->prey = FigureId{};
                ag->attack_timer = 0u;
            }
            break;
        }
        case WildlifeOp::Kind::ConsumeCorpse: {
            const std::optional<WildlifeAgent> prev_ag = [&]() -> std::optional<WildlifeAgent> {
                const WildlifeAgent* p = w.wildlife_index_.agent_of(ws, op.target);
                return p != nullptr ? std::optional<WildlifeAgent>(*p) : std::nullopt;
            }();
            if (Figure* tgt = find_figure(w.figures_, op.target);
                tgt != nullptr && !tgt->expiry_stamp.has_value()) {
                end_figure(w.figures_, *tgt, t, fx);
            }
            ws.erase_agent(op.target);
            if (prev_ag.has_value()) {
                w.wildlife_index_.on_agent_removed(ws, *prev_ag);
            }
            break;
        }
        case WildlifeOp::Kind::UpsertMission:
            if (const Figure* f = find_figure(w.figures_, op.mission.figure);
                f != nullptr && !f->expiry_stamp.has_value()) {
                ws.upsert_mission(op.mission);
            }
            break;
        case WildlifeOp::Kind::EraseMission:
            ws.erase_mission(op.figure);
            break;
        case WildlifeOp::Kind::HunterStep: {
            HunterLodgeState& ld = ws.ensure_lodge(op.lodge);
            ld.raw = op.raw;
            ld.out = op.out;
            ld.activity = op.activity;
            if (!op.flag || ld.workers_out > 0u ||
                w.types_->find_figure_type(op.figure_kind) == nullptr) {
                break;
            }
            Island* isl = island_of_id(w, op.island);
            const Building* b = isl != nullptr ? isl->find_building(op.lodge) : nullptr;
            const BuildingType* bt = b != nullptr ? w.types_->find(b->type) : nullptr;
            if (isl == nullptr || b == nullptr || bt == nullptr) {
                break;
            }
            const auto [fw, fh] = footprint(*bt, b->rotation);
            const FixedPos center{(b->x * 2 + static_cast<std::int32_t>(std::max<std::uint32_t>(1u, fw))) * 128,
                                  (b->y * 2 + static_cast<std::int32_t>(std::max<std::uint32_t>(1u, fh))) * 128};
            FixedPos start = op.pos;
            const auto prey_from = [&](TileXY at) {
                return find_nearest_huntable_prey(*isl, *w.types_, w.config_, w.figures_, ws, center,
                                                  at, op.radius, kGoodsFleischtier,
                                                  &w.wildlife_index_);
            };
            auto prey = prey_from(TileXY{tile_of_q8(start.x), tile_of_q8(start.y)});
            if (!prey) {
                const auto doors = lodge_doorsteps(
                    *isl, *w.types_, w.config_, b->x, b->y,
                    b->x + static_cast<std::int32_t>(std::max<std::uint32_t>(1u, fw)) - 1,
                    b->y + static_cast<std::int32_t>(std::max<std::uint32_t>(1u, fh)) - 1);
                for (std::size_t i = 1; i < doors.size() && !prey; ++i) { // op.pos is the first
                    prey = prey_from(doors[i]);
                    start = FixedPos{doors[i].x * 256 + 128, doors[i].y * 256 + 128};
                }
            }
            if (!prey) {
                break;
            }
            Figure f;
            f.id = FigureId{w.ids_.next_figure};
            f.kind = op.figure_kind;
            f.owner = op.owner;
            f.job = kJobHunterBow;
            f.transport.target = op.lodge;
            f.pos = start;
            f.born = t;
            f.stamp = static_cast<std::uint16_t>(t);
            if (add_figure(w.figures_, f, w.config_, w.rules_) == kNoSlot) {
                break;
            }
            ++w.ids_.next_figure;
            ld.workers_out = 1u;
            ws.upsert_mission(HunterMission{f.id, *prey, HuntPhase::Approach, 0u, 0u});
            SimEvent ev;
            ev.kind = SimEventKind::FigureSpawned;
            ev.tick = tick;
            ev.player = op.owner;
            ev.building = op.lodge;
            ev.figure = f.id;
            ev.code = op.figure_kind;
            ev.x = start.x / 256;
            ev.y = start.y / 256;
            fx.ui.push_back(ev);
            break;
        }
        case WildlifeOp::Kind::HunterFinish:
            ws.erase_mission(op.figure);
            if (HunterLodgeState* ld = ws.find_lodge_mut(op.lodge);
                ld != nullptr && ld->workers_out > 0u) {
                --ld->workers_out;
            }
            break;
        }
    }
    // 1b. Crew positions written from their carrier ship (MAP-NAV-2).
    for (const FigureMove& m : fx.figure_moves) {
        if (Figure* f = find_figure(w.figures_, m.figure); f != nullptr) {
            const FigureIndexKey before = capture_figure_index_key(*f);
            nav_place(*f, m.pos); // also keeps the fine position of a carried navigating figure
            sync_figure_index(w.figures_, *f, before);
        }
    }
    // 1c. The residents' deliveries (L2), before the releases the figure's end pushed: a delivery
    // is applied only while the house exists and the figure still holds one of its walker slots.
    for (const HouseDelivery& d : fx.house_deliveries) {
        Island* is = island_of_id(w, island_of(d.home));
        Building* b = is != nullptr ? find_building_mut(*is, d.home) : nullptr;
        House* h = b != nullptr ? std::get_if<House>(&b->payload) : nullptr;
        const BuildingType* type = b != nullptr ? w.types_->find(b->type) : nullptr;
        const Figure* f = find_figure(w.figures_, d.figure);
        if (h == nullptr || type == nullptr || f == nullptr ||
            f->home_counter >= h->walkers.size() || h->walkers[f->home_counter] != d.figure) {
            if (w.transport_stats_ != nullptr) {
                w.transport_stats_->residents.merge_dropped_by_goods[d.goods] += d.amount_88;
            }
            continue;
        }
        const std::optional<HouseFacts> facts = house_facts_of(w.config_, *w.types_, *type, *h);
        if (!facts) {
            if (w.transport_stats_ != nullptr) {
                w.transport_stats_->residents.merge_dropped_by_goods[d.goods] += d.amount_88;
            }
            continue;
        }
        const std::vector<std::uint32_t> stock_before = h->stock;
        const DeliverResult r = house_deliver(*facts, h->stock, d.goods, d.amount_88);
        if (w.transport_stats_ != nullptr && r.fault == ResidentFault::None) {
            // Diagnostic ledger: the amount applied and the stock raised at the goods' own slot
            // and by the IdSec replays (stock units).
            ResidentStats& rs = w.transport_stats_->residents;
            rs.merged_delivered_by_goods[d.goods] += d.amount_88;
            std::uint64_t primary = 0, other = 0;
            const std::size_t own = d.goods < facts->lookup.size() ? facts->lookup[d.goods] : 0;
            for (std::size_t k = 0; k < h->stock.size() && k < stock_before.size(); ++k) {
                const std::uint64_t diff = h->stock[k] - stock_before[k];
                (k == own ? primary : other) += diff;
            }
            rs.stock_expected_by_goods[d.goods] +=
                std::uint64_t{d.amount_88} * 16 * r.touched; // one add per chain entry
            rs.stock_primary_by_goods[d.goods] += primary;
            rs.stock_replay_by_goods[d.goods] += other;
        }
        if (r.fault != ResidentFault::None) {
            if (w.transport_stats_ != nullptr) {
                ++w.transport_stats_->residents.deliveries_refused; // diagnostic only
            }
            // P-1/P-3: a refused delivery is a typed fault, not a counted skip.
            FaultRecord rec;
            rec.resident = r.fault;
            rec.building = d.home;
            rec.figure = d.figure;
            rec.goods = d.goods;
            record_fault(w, rec);
        }
    }
    // 2. Releases. One that names a figure goes through it (only while the
    // unit's home +0x78 is set, which it then clears), so a figure releases once.
    for (const ReleaseCounter& r : fx.releases) {
        if (!r.figure.valid()) {
            release_counter(w, r.home, r.home_counter);
            if (r.holder.valid()) {
                release_walker(w, r.home, r.home_counter, r.holder);
            }
            continue;
        }
        Figure* f = find_figure(w.figures_, r.figure);
        if (f != nullptr && f->home.valid()) {
            const FigureIndexKey before = capture_figure_index_key(*f);
            const BuildingId home = f->home;
            f->home = BuildingId{};
            sync_figure_index(w.figures_, *f, before);
            release_counter(w, home, f->home_counter);
            release_walker(w, home, f->home_counter, f->id);
        }
    }
    // 3. Generic monetary effects retain their established saturation. Booking
    // barriers consume only their call-time prefix, then the remainder follows.
    std::size_t money_cursor = 0;
    const auto money_to = [&](std::size_t end) {
        while (money_cursor < end) {
            const auto& m = fx.money[money_cursor++];
            if (auto* p = w.players_.find(m.player))
                p->money = add_money_saturating(p->money, m.delta);
        }
    };
    if (fx.city_bookings.empty())
        money_to(fx.money.size());
    // 4. Goods moves.
    for (const GoodsMove& g : fx.goods_moves) {
        City* c = city_of_ref(w, g.city);
        if (c == nullptr) {
            continue;
        }
        if (g.delta_88 > 0) {
            static_cast<void>(c->stock.add(g.goods, magnitude32(g.delta_88)));
        } else if (g.delta_88 < 0) {
            const std::uint32_t before =
                g.goods < c->stock.stock.size() ? c->stock.stock[g.goods] : 0U;
            static_cast<void>(c->stock.remove(g.goods, magnitude32(g.delta_88)));
            if (g.resident && w.transport_stats_ != nullptr && g.goods < c->stock.stock.size()) {
                w.transport_stats_->residents.merged_taken_by_goods[g.goods] +=
                    before - c->stock.stock[g.goods]; // diagnostic ledger: the store really taken
                w.transport_stats_->residents.merged_taken_by_city[{g.city, g.goods}] +=
                    before - c->stock.stock[g.goods];
            }
        }
    }
    // 4b. Billed counters (L2): the requested amounts, saturating at u32.
    std::size_t billed_cursor = 0;
    const auto billed_to = [&](std::size_t end) {
        while (billed_cursor < end) {
            const BilledDelta& d = fx.billed_deltas[billed_cursor++];
            City* c = city_of_ref(w, d.city);
            if (c == nullptr || d.goods >= c->billed.size()) {
                continue;
            }
            const std::uint32_t billed_before = c->billed[d.goods];
            const std::uint64_t sum = std::uint64_t{c->billed[d.goods]} + d.amount;
            c->billed[d.goods] = static_cast<std::uint32_t>(
                std::min<std::uint64_t>(sum, std::numeric_limits<std::uint32_t>::max()));
            if (w.transport_stats_ != nullptr) {
                w.transport_stats_->residents.merged_billed_by_goods[d.goods] +=
                    c->billed[d.goods] - billed_before; // diagnostic ledger
            }
        }
    };
    for (const auto& request : fx.city_bookings) {
        if (!w.rules_.city_booking)
            continue;
        // A malformed internal request cannot make a prefix wrap or replay an
        // effect. Normal requests are emitted in city visit order with one tick.
        if (request.money_prefix < money_cursor || request.money_prefix > fx.money.size() ||
            request.billed_prefix < billed_cursor ||
            request.billed_prefix > fx.billed_deltas.size() ||
            request.fault_prefix > fx.faults.size() || request.tick != t) {
            FaultRecord f;
            f.accounting = AccountingFault::Configuration;
            f.city = request.city;
            record_fault(w, f);
            continue;
        }
        money_to(static_cast<std::size_t>(request.money_prefix));
        billed_to(static_cast<std::size_t>(request.billed_prefix));
        // Queued faults after this barrier do not suppress an earlier booking.
        // Immediate faults from earlier merge phases and earlier booking faults do.
        if (request.fault_prefix != 0 && !w.faulted_)
            record_fault(w, fx.faults.front());
        if (w.faulted_)
            continue;
        City* city = city_of_ref(w, request.city);
        Player* player = w.players_.find(request.owner);
        AccountingFault fault = AccountingFault::None;
        if (city == nullptr)
            fault = AccountingFault::City;
        else if (player == nullptr || city->owner != request.owner)
            fault = AccountingFault::Owner;
        std::vector<BookingRow> rows;
        if (fault == AccountingFault::None) {
            if (w.config_.billed_goods_last >= city->billed.size())
                fault = AccountingFault::PriceDimensions;
            else {
                rows.reserve(
                    std::size_t{w.config_.billed_goods_last - w.config_.billed_goods_first} + 1);
                for (std::uint64_t g = w.config_.billed_goods_first;
                     g <= w.config_.billed_goods_last; ++g) {
                    const auto* info = w.types_->goods(static_cast<GoodsId>(g));
                    if (info == nullptr) {
                        fault = AccountingFault::PriceDimensions;
                        break;
                    }
                    BookingRow row;
                    row.billed = city->billed[static_cast<std::size_t>(g)];
                    if (info->prices) {
                        if (request.climate >= info->prices->climate.size() ||
                            request.tax >= info->prices->tax.size()) {
                            fault = AccountingFault::PriceDimensions;
                            break;
                        }
                        row.price = info->prices->climate[request.climate];
                        row.surcharge = info->prices->tax[request.tax];
                    }
                    rows.push_back(row);
                }
            }
        }
        CityBookingLedger ledger;
        ledger.city = request.city;
        ledger.owner = request.owner;
        ledger.money_before = player == nullptr ? 0 : player->money;
        ledger.money_after = ledger.money_before;
        BookingResult result;
        if (fault == AccountingFault::None) {
            auto snapshot = request.accounts;
            snapshot.stamp = city->accounts.stamp; // duplicate requests see an earlier commit
            result = calculate_city_booking(w.config_, request.tick, snapshot, rows, player->money);
            fault = result.fault;
            ledger.rows = result.rows;
            if (fault == AccountingFault::None && !result.stepped)
                continue;
        }
        ledger.fault = fault;
        if (fault != AccountingFault::None) {
            FaultRecord f;
            f.accounting = fault;
            f.city = request.city;
            record_fault(w, f);
        } else {
            player->money = result.money;
            // Booking changes these fields only. Later successful lifecycle
            // activity must not be overwritten by the call-time cost snapshot.
            city->accounts.stamp = result.accounts.stamp;
            city->accounts.sales = result.accounts.sales;
            // Preserve any same-tick post-snapshot trade deltas (e.g. Free Trader visits).
            const std::uint64_t extra_sales =
                city->accounts.trade_sales >= request.accounts.trade_sales
                    ? (city->accounts.trade_sales - request.accounts.trade_sales)
                    : 0u;
            const std::uint64_t extra_purch =
                city->accounts.trade_purchases >= request.accounts.trade_purchases
                    ? (city->accounts.trade_purchases - request.accounts.trade_purchases)
                    : 0u;
            city->accounts.trade_sales = result.accounts.trade_sales + extra_sales;
            city->accounts.trade_purchases = result.accounts.trade_purchases + extra_purch;
            for (std::uint64_t g = w.config_.billed_goods_first; g <= w.config_.billed_goods_last;
                 ++g)
                city->billed[static_cast<std::size_t>(g)] = 0;
            ledger.income = result.income;
            ledger.upkeep = result.upkeep;
            ledger.money_after = result.money;
        }
        SimEvent event;
        event.kind = SimEventKind::CityBooking;
        event.tick = tick;
        event.player = request.owner;
        event.code = static_cast<std::uint32_t>(fault);
        event.booking = ledger;
        fx.ui.push_back(std::move(event));
    }
    money_to(fx.money.size());
    billed_to(fx.billed_deltas.size());
    // 4c. Inn debits (C2): the tavern stock falls by what was sold, the taken statistic rises.
    for (const TavernDebit& d : fx.tavern_debits) {
        Island* is = island_of_id(w, island_of(d.inn));
        Building* b = is != nullptr ? find_building_mut(*is, d.inn) : nullptr;
        auto* inn = b != nullptr ? std::get_if<Inn>(&b->payload) : nullptr;
        if (inn == nullptr) {
            continue;
        }
        //  on the Inn: n = min(request, stock), taken += n, tavern -= n, 16-bit wraps.
        const std::uint32_t tavern_before = inn->tavern;
        inn_take(*inn, std::int64_t{d.amount});
        if (w.transport_stats_ != nullptr) {
            w.transport_stats_->residents.inn_taken_by_building[d.inn] +=
                tavern_before > inn->tavern ? tavern_before - inn->tavern : 0U; // diagnostic ledger
        }
    }
    // 4d. City Knowledge (Wissen) earned from School/University visits.
    if (w.rules_.forestry_claim_hygiene) {
        for (const KnowledgeDelta& kd : fx.knowledge_deltas) {
            City* c = city_of_ref(w, kd.city);
            if (c == nullptr || kd.amount_q8 == 0) {
                continue;
            }
            if (c->knowledge_cap_q8 == 0) {
                c->knowledge_cap_q8 = compute_city_knowledge_cap_q8(*w.types_, *c);
            }
            // Unconditionally clamp to cap on add
            // (so Knowledge above a lowered cap after demolishing a Library clamps on next visit).
            const std::uint64_t sum = std::uint64_t{c->knowledge_q8} + kd.amount_q8;
            c->knowledge_q8 = static_cast<std::uint32_t>(
                std::min<std::uint64_t>(sum, c->knowledge_cap_q8));
        }
    }
    // 5. Reserves.
    for (const Reserve& r : fx.reserves) {
        Figure* f = find_figure(w.figures_, r.figure);
        Island* is = island_of_id(w, island_of(r.building));
        Building* b = is != nullptr ? find_building_mut(*is, r.building) : nullptr;
        if (f == nullptr || b == nullptr) {
            continue;
        }
        const BuildingType* type = w.types_->find(b->type);
        std::uint32_t* store = output_store(b->payload, r.out_index);
        if (type == nullptr || store == nullptr || r.out_index >= type->output_goods.size()) {
            continue;
        }
        const GoodsId goods = type->output_goods[r.out_index];
        if (f->cargo_88 != 0 && f->cargo_goods != goods) {
            continue; // the cart carries something else
        }
        const std::uint32_t room = std::numeric_limits<std::uint32_t>::max() - f->cargo_88;
        const std::uint32_t taken = std::min({r.amount_88, *store, room});
        if (taken == 0) {
            continue;
        }
        *store -= taken;
        f->cargo_goods = goods;
        f->cargo_88 += taken;
    }
    // 6. Deliveries.
    for (const Deliver& d : fx.deliveries) {
        Figure* f = find_figure(w.figures_, d.figure);
        City* c = city_of_ref(w, d.city);
        if (f == nullptr || c == nullptr || f->cargo_88 == 0 ||
            f->cargo_goods >= c->stock.stock.size()) {
            continue;
        }
        const std::uint32_t before = c->stock.stock[f->cargo_goods];
        static_cast<void>(c->stock.add(f->cargo_goods, f->cargo_88));
        const std::uint32_t after = c->stock.stock[f->cargo_goods];
        const std::uint32_t delivered = after > before ? after - before : 0U;
        f->cargo_88 -= std::min(delivered, f->cargo_88);
        if (f->cargo_88 == 0) {
            f->cargo_goods = 0;
        }
    }
    // 6b. Store deltas (T24: reservations and loads, computed by the transport body).
    for (const StoreDelta& d : fx.store_deltas) {
        Island* is = island_of_id(w, island_of(d.building));
        Building* b = is != nullptr ? find_building_mut(*is, d.building) : nullptr;
        if (b != nullptr && d.store == StoreDelta::Store::Input) {
            if (auto* inn = std::get_if<Inn>(&b->payload)) {
                // : a 16-bit add of the carried amount (8.8).
                inn_unload(*inn, static_cast<std::uint32_t>(std::max<std::int64_t>(d.delta_88, 0)));
                continue;
            }
        }
        std::uint32_t* store = nullptr;
        if (b != nullptr) {
            switch (d.store) {
            case StoreDelta::Store::Output:
                store = output_store(b->payload, d.index);
                break;
            case StoreDelta::Store::Reserved:
                store = reserved_store(b->payload, d.index);
                break;
            case StoreDelta::Store::Input:
                store = input_store(b->payload, d.index);
                break;
            }
        }
        if (store == nullptr && b != nullptr) {
            if (auto* hl = w.extensions_.wildlife.find_lodge_mut(d.building)) {
                switch (d.store) {
                case StoreDelta::Store::Output:
                    store = d.index < hl->out.size() ? &hl->out[d.index] : nullptr;
                    break;
                case StoreDelta::Store::Reserved:
                    store = d.index < hl->reserved.size() ? &hl->reserved[d.index] : nullptr;
                    break;
                case StoreDelta::Store::Input:
                    store = d.index == 0u ? &hl->raw : nullptr;
                    break;
                }
            }
        }
        if (store == nullptr) {
            continue;
        }
        const std::int64_t v = std::int64_t{*store} + d.delta_88;
        *store = static_cast<std::uint32_t>(
            std::clamp<std::int64_t>(v, 0, std::numeric_limits<std::uint32_t>::max()));
    }
    // 6c. The harvest body's tile writes (MAP-ECON-1 E3), in issue
    // order. The planned cut is re-checked against the tile (it cannot differ: nothing writes the
    // island between the body and this merge); a mismatch is a defect counter, never repaired.
    for (const TileEdit& e : fx.tile_edits) {
        Island* is = island_of_id(w, e.island);
        const Slot idx = is != nullptr ? is->tile_index(e.tile.x, e.tile.y) : kNoSlot;
        if (idx == kNoSlot) {
            continue;
        }
        switch (e.kind) {
        case TileEdit::Kind::Claim:
            is->tiles.set_aux(idx, is->tiles.aux(idx) | kTileClaim);
            if (w.rules_.forestry_claim_hygiene) {
                is->claims[e.tile] = e.actor;
            }
            break;
        case TileEdit::Kind::Unclaim:
            is->tiles.set_aux(idx, is->tiles.aux(idx) & ~kTileClaim);
            if (w.rules_.forestry_claim_hygiene) {
                is->claims.erase(e.tile);
            }
            break;
        case TileEdit::Kind::Release:
            // The shared end path (MAP-ECON-1-CLOSE-1): enhanced only, and only the ending
            // worker's own entry; the faithful rules write nothing here.
            if (w.rules_.forestry_claim_hygiene) {
                const auto it = is->claims.find(e.tile);
                if (it != is->claims.end() && it->second == e.actor) {
                    is->tiles.set_aux(idx, is->tiles.aux(idx) & ~kTileClaim);
                    is->claims.erase(it);
                }
            }
            break;
        case TileEdit::Kind::Cut: {
            const std::uint32_t id = is->tiles.object(idx);
            if (harvest_cuttable(*w.types_, id)) {
                is->tiles.set_object(idx, id - 1);
                is->tiles.set_phase(idx, static_cast<std::uint8_t>(is->tiles.phase(idx) & 0x80U));
            } else if (const BuildingType* rbt = w.types_->find(TypeId{id});
                       rbt != nullptr && rbt->prodtype == 321u && rbt->max_hp > 0u) {
                // Destructible rockfall boulder cleared by siege mortar barrage (e.g. S01_06_01).
                clear_object_record(is->tiles, *w.types_, e.tile.x, e.tile.y);
                ++is->cache.building_revision;
            } else if (w.transport_stats_ != nullptr) {
                ++w.transport_stats_->forestry.cut_mismatches;
            }
            break;
        }
        }
    }
    // 6d. The mason job's quarry claims, in issue order.
    for (const QuarryClaim& c : fx.quarry_claims) {
        Island* is = island_of_id(w, c.island);
        if (is == nullptr) {
            continue;
        }
        for (std::size_t n = 0; n < is->cities.size(); ++n) {
            const Building* at =
                is->building_at(w.config_.layout, CityNo{static_cast<std::uint32_t>(n)}, c.tile.x,
                                c.tile.y, kMasonMask);
            if (at == nullptr) {
                continue;
            }
            Building* b = find_building_mut(*is, at->id);
            const BuildingType* type = b != nullptr ? w.types_->find(b->type) : nullptr;
            auto* quarry = b != nullptr ? std::get_if<Quarry>(&b->payload) : nullptr;
            if (quarry != nullptr && type != nullptr) {
                const std::vector<WalkPoint> goals = entrance_walk_points(*b, *type);
                for (std::size_t i = 0; i < goals.size() && i < quarry->claims.size(); ++i) {
                    if (goals[i].tile == c.tile && goals[i].col == c.col && goals[i].row == c.row) {
                        quarry->claims[i] = c.set;
                        break;
                    }
                }
            }
            break; // one building owns the tile
        }
    }
    if (fx.harvest_lost_88 != 0 && w.transport_stats_ != nullptr) {
        w.transport_stats_->forestry.raw_lost_88 += fx.harvest_lost_88; // diagnostic only
    }
    // 7. Timed events.
    for (const EnqueueEvent& e : fx.events) {
        w.events_.enqueue(w.ids_, tick, e.delay, e.e);
    }
    // 7b. Typed faults of the live population update (L4): the first one stops the world.
    for (const FaultRecord& f : fx.faults) {
        record_fault(w, f);
    }
    // 7c. A7 per-killer war ship losses (bits 11..15 of victim's Relation::credit toward killer).
    auto record_war_ship_loss = [&](PlayerId victim, PlayerId killer) {
        Player* vp = w.players_.find(victim);
        if (vp == nullptr || !killer.valid() || killer == victim) {
            return;
        }
        auto it = std::lower_bound(vp->relations.begin(), vp->relations.end(), killer,
                                   [](const Relation& r, PlayerId id) { return r.other < id; });
        if (it == vp->relations.end() || it->other != killer) {
            Relation fresh;
            fresh.other = killer;
            it = vp->relations.insert(it, fresh);
        }
        const std::uint8_t cur = static_cast<std::uint8_t>((it->credit >> 11) & 0x1Fu);
        if (cur < 0x1Fu) {
            it->credit = static_cast<std::uint16_t>((it->credit & 0x07FFu) |
                                                    (static_cast<std::uint16_t>(cur + 1u) << 11));
        }
    };
    for (const WarShipLoss& wl : fx.war_ship_losses) {
        record_war_ship_loss(wl.victim, wl.killer);
    }
    // 7d. Land, siege, and defensive tower combat effects.
    for (const CombatEffect& ce : fx.combat_effects) {
        if (ce.kind == CombatEffect::Kind::DamageFigure) {
            Figure* tf = find_figure(w.figures_, ce.target_figure);
            if (tf == nullptr || tf->expiry_stamp.has_value() || tf->nav.has_value() ||
                tf->parent.valid() || ce.amount == 0u) {
                continue;
            }
            if (tf->hp <= ce.amount) {
                const FigureIndexKey before = capture_figure_index_key(*tf);
                const FigureId dead_id = tf->id;
                const bool was_scout = (tf->kind == 717u);
                tf->hp = 0u;
                tf->stamp = static_cast<std::uint16_t>(t);
                sync_figure_index(w.figures_, *tf, before);
                if (ce.killed.has_value()) {
                    SimEvent sev;
                    sev.kind = SimEventKind::CombatVfx;
                    sev.tick = tick;
                    sev.player = tf->owner;
                    sev.figure = dead_id;
                    sev.combat_vfx = ce.killed;
                    if (in_advance) {
                        w.out_.events.push_back(sev);
                    }
                    w.host_events_.push(sev);
                }
                Effects end_fx;
                end_figure(w.figures_, *tf, t, end_fx);
                if (was_scout) {
                    for (auto& mslot : w.figures_.list.slots) {
                        if (!mslot.has_value() || mslot->expiry_stamp.has_value() ||
                            mslot->kind != 718u || mslot->job != kJobScoutMule) {
                            continue;
                        }
                        const std::uint64_t linked =
                            static_cast<std::uint64_t>(mslot->home_counter) |
                            (static_cast<std::uint64_t>(mslot->cargo_88) << 32);
                        if (linked == dead_id.v) {
                            const FigureIndexKey mbefore = capture_figure_index_key(*mslot);
                            mslot->hp = 0u;
                            mslot->stamp = static_cast<std::uint16_t>(t);
                            sync_figure_index(w.figures_, *mslot, mbefore);
                            end_figure(w.figures_, *mslot, t, end_fx);
                        }
                    }
                }
                if (!end_fx.releases.empty() || !end_fx.tile_edits.empty() ||
                    !end_fx.quarry_claims.empty()) {
                    merge(w, end_fx, tick, t);
                }
            } else {
                tf->hp -= ce.amount;
            }
        } else if (ce.kind == CombatEffect::Kind::HealFigure) {
            Figure* tf = find_figure(w.figures_, ce.target_figure);
            if (tf == nullptr || tf->expiry_stamp.has_value() || tf->nav.has_value() ||
                tf->parent.valid() || tf->hp == 0u || ce.amount == 0u) {
                continue;
            }
            const std::uint32_t umax = land_unit_max_hp(tf->kind, w.players_.find(tf->owner));
            if (tf->hp < umax) {
                const FigureIndexKey before = capture_figure_index_key(*tf);
                tf->hp = std::min<std::uint32_t>(umax, tf->hp + ce.amount);
                sync_figure_index(w.figures_, *tf, before);
            }
        } else if (ce.kind == CombatEffect::Kind::DamageShip) {
            Figure* sf = find_figure(w.figures_, ce.target_figure);
            if (sf == nullptr || sf->expiry_stamp.has_value() || !sf->nav.has_value() ||
                sf->parent.valid() || ce.amount == 0u) {
                continue;
            }
            const auto* sft = w.types_->find_figure_type(sf->kind);
            const std::uint32_t smax =
                (sft != nullptr && sft->nav.has_value() && sft->nav->max_hp > 0u)
                    ? sft->nav->max_hp
                    : 100u;
            if (!sf->nav->health.has_value()) {
                sf->nav->health = smax;
            }
            const std::uint32_t left = w.extensions_.mission.health_after(
                sf->id, *sf->nav->health, ce.amount);
            if (left == 0u) {
                *sf->nav->health = 0u;
                if (w.ai_improved() && ce.attacker.valid() && ce.attacker != sf->owner) {
                    record_war_ship_loss(sf->owner, ce.attacker);
                }
                SimEvent nev;
                nev.kind = SimEventKind::Notice;
                nev.tick = tick;
                nev.player = sf->owner;
                nev.code = 0x514Bu;
                nev.x = sf->pos.x >> 8;
                nev.y = sf->pos.y >> 8;
                SimEvent sev;
                sev.kind = SimEventKind::CombatVfx;
                sev.tick = tick;
                sev.player = sf->owner;
                sev.figure = sf->id;
                sev.combat_vfx = CombatVfxEvent{CombatVfxKind::ShipSink, sf->pos, sf->pos,
                                                sf->dir16, 4u};
                if (in_advance) {
                    w.out_.events.push_back(nev);
                    w.out_.events.push_back(sev);
                }
                w.host_events_.push(nev);
                w.host_events_.push(sev);
                Effects end_fx;
                end_figure(w.figures_, *sf, t, end_fx);
                if (!end_fx.releases.empty() || !end_fx.tile_edits.empty() ||
                    !end_fx.quarry_claims.empty()) {
                    merge(w, end_fx, tick, t);
                }
            } else {
                *sf->nav->health = left;
            }
        } else if (ce.kind == CombatEffect::Kind::DamageBuilding) {
            if (!ce.target_building.valid() || ce.amount == 0u) {
                continue;
            }
            const IslandId iid = island_of(ce.target_building);
            if (!iid.valid() || iid.v >= w.islands_.size() || !w.islands_[iid.v].has_value()) {
                continue;
            }
            auto& iopt = w.islands_[iid.v];
            {
                const auto kit = iopt->cache.by_id.find(ce.target_building);
                if (kit == iopt->cache.by_id.end()) {
                    continue;
                }
                const BuildingKey key = kit->second;
                City* c = iopt->city(key.city.city);
                if (c == nullptr || key.list >= c->index.lists.size() ||
                    key.slot >= c->index.lists[key.list].slots.size() ||
                    !c->index.lists[key.list].slots[key.slot].has_value()) {
                    continue;
                }
                Building& tb = *c->index.lists[key.list].slots[key.slot];
                const BuildingType* tbt = w.types_->find(tb.type);
                if (tbt == nullptr || tbt->max_hp == 0u) {
                    continue;
                }
                const std::uint32_t cur_hp = building_current_hp(tb, *w.types_);
                const PlayerId def_owner = c->owner;
                const bool is_scenario_fortress_capture =
                    w.extensions_.scenario_script.extended != 0u && ce.attacker.valid() &&
                    ce.attacker != def_owner &&
                    (is_fortress_building(*tbt) || tb.type.v == 1380u || tb.type.v == 1382u ||
                     tb.type.v == 1383u || tb.type.v == 1386u) &&
                    (cur_hp <= ce.amount || (cur_hp - ce.amount) <= tbt->max_hp / 4u);
                if (is_scenario_fortress_capture) {
                    w.extensions_.fires.extinguish(ce.target_building);
                    c->owner = ce.attacker;
                    tb.byte0e = 64u;
                    auto cit =
                        std::lower_bound(c->player_mask.begin(), c->player_mask.end(), ce.attacker);
                    if (cit == c->player_mask.end() || *cit != ce.attacker) {
                        c->player_mask.insert(cit, ce.attacker);
                    }
                    auto pit = std::lower_bound(iopt->players_present.begin(),
                                                iopt->players_present.end(), ce.attacker);
                    if (pit == iopt->players_present.end() || *pit != ce.attacker) {
                        iopt->players_present.insert(pit, ce.attacker);
                    }
                    SimEvent ev;
                    ev.kind = SimEventKind::Notice;
                    ev.tick = tick;
                    ev.player = ce.attacker;
                    ev.x = tb.x;
                    ev.y = tb.y;
                    ev.code = 0x514Eu;
                    if (in_advance) {
                        w.out_.events.push_back(ev);
                    }
                    w.host_events_.push(ev);
                } else if (cur_hp <= ce.amount) {
                    const bool was_fire =
                        !ce.attacker.valid() &&
                        w.extensions_.fires.find(ce.target_building) != nullptr;
                    const std::int32_t bx = tb.x;
                    const std::int32_t by = tb.y;
                    const auto [bfw, bfh] = footprint(*tbt, tb.rotation);
                    const std::uint8_t b_height = tb.byte0f;
                    const std::uint64_t b_id_seed = tb.id.v;
                    const bool had_rubble = (tbt->rubble != 0u) || was_fire;
                    w.extensions_.fires.extinguish(ce.target_building);
                    const bool removed =
                        remove_building(w.config_, w.rules_, *w.types_, w.players_, *iopt, key,
                                        std::nullopt, w.fisher_enabled());
                    if (removed && w.extensions_.storage_rules.enabled &&
                        key.list == w.config_.layout.roles.market_list) {
                        if (City* c_upd = iopt->city(key.city.city); c_upd != nullptr) {
                            update_market_storage(*c_upd, w.config_, *w.types_, false);
                        }
                    }
                    // Leave authentic overbuildable 1x1 RUINE (PRODTYPE 385, flag 0x20) rubble
                    // tiles across the destroyed building's footprint instead of bare grass.
                    if (removed && had_rubble) {
                        static constexpr std::array<std::uint32_t, 12> kRuinIds = {
                            2214u, 2201u, 2202u, 2203u, 2204u, 2205u,
                            2206u, 2208u, 2209u, 2210u, 1410u, 2232u};
                        std::vector<const BuildingType*> ruin_pool;
                        for (const std::uint32_t rid : kRuinIds) {
                            if (const BuildingType* rbt = w.types_->find(TypeId{rid});
                                rbt != nullptr && rbt->prodtype == 385u && rbt->width == 1u &&
                                rbt->height == 1u && (rbt->flags_word & 0x20u) != 0u) {
                                ruin_pool.push_back(rbt);
                            }
                        }
                        if (!ruin_pool.empty()) {
                            bool placed_any = false;
                            for (std::uint32_t dy = 0; dy < bfh; ++dy) {
                                for (std::uint32_t dx = 0; dx < bfw; ++dx) {
                                    // Scatter rubble naturally (~55% coverage, always >= 1 tile).
                                    const std::uint64_t h =
                                        (b_id_seed * 0x9E3779B97F4A7C15ULL) ^
                                        (static_cast<std::uint64_t>(dx + 1u) * 0xBF58476D1CE4E5B9ULL) ^
                                        (static_cast<std::uint64_t>(dy + 1u) * 0x94D049BB133111EBULL);
                                    if ((dx > 0u || dy > 0u) && ((h >> 16) % 100u) >= 58u) {
                                        continue;
                                    }
                                    const std::int32_t rx = bx + static_cast<std::int32_t>(dx);
                                    const std::int32_t ry = by + static_cast<std::int32_t>(dy);
                                    const Slot rti = iopt->tile_index(rx, ry);
                                    if (rti == kNoSlot || iopt->tiles.object(rti) != 0u) {
                                        continue;
                                    }
                                    const BuildingType* rbt =
                                        ruin_pool[static_cast<std::size_t>(h % ruin_pool.size())];
                                    const std::uint8_t rot = static_cast<std::uint8_t>((h >> 8) & 3u);
                                    (void)place_object_record(iopt->tiles, *w.types_, *rbt, rx, ry,
                                                              rot, 0u, b_height);
                                    placed_any = true;
                                }
                            }
                            if (placed_any) {
                                ++iopt->cache.building_revision;
                            }
                        }
                    }
                    SimEvent ev;
                    ev.kind = SimEventKind::Notice;
                    ev.tick = tick;
                    ev.player = def_owner;
                    ev.x = bx;
                    ev.y = by;
                    ev.code = was_fire ? 0xF1AFu : (ce.attacker.valid() ? 0x514Du : 0x514Cu);
                    if (in_advance) {
                        w.out_.events.push_back(ev);
                    }
                    w.host_events_.push(ev);
                } else {
                    const std::uint32_t rem = cur_hp - ce.amount;
                    const std::uint32_t scaled = std::max<std::uint32_t>(
                        1u, (rem * 127u + tbt->max_hp - 1u) / tbt->max_hp);
                    tb.byte0e = static_cast<std::uint8_t>(std::min<std::uint32_t>(127u, scaled));
                }
            }
        } else if (ce.kind == CombatEffect::Kind::StampBuilding) {
            if (!ce.target_building.valid()) {
                continue;
            }
            const IslandId iid = island_of(ce.target_building);
            if (!iid.valid() || iid.v >= w.islands_.size() || !w.islands_[iid.v].has_value()) {
                continue;
            }
            if (Building* tb = find_building_mut(*w.islands_[iid.v], ce.target_building);
                tb != nullptr) {
                if (auto* tin = std::get_if<Inert>(&tb->payload); tin != nullptr) {
                    tin->last = static_cast<std::uint16_t>(ce.amount);
                }
            }
        }
    }
    // 7e. Reconcile city civil/military upkeep totals after research unlocks (e.g. WeaponsWorkshop).
    for (const PlayerId pid : fx.reconcile_cost_players) {
        const Player* pl = w.players_.find(pid);
        if (pl == nullptr) {
            continue;
        }
        for (auto& iopt : w.islands_) {
            if (!iopt.has_value()) {
                continue;
            }
            for (auto& copt : iopt->cities) {
                if (!copt.has_value() || copt->owner != pid) {
                    continue;
                }
                std::uint64_t civil = 0u;
                std::uint64_t military = 0u;
                bool ok = true;
                for (const auto& list : copt->index.lists) {
                    for (const auto& slot : list.slots) {
                        if (!slot.has_value()) {
                            continue;
                        }
                        const BuildingType* bt = w.types_->find(slot->type);
                        if (bt == nullptr) {
                            continue;
                        }
                        const auto bc = building_cost(*w.types_, *bt, *slot, pl);
                        if (!bc.ok()) {
                            ok = false;
                            break;
                        }
                        if (bc.value().kind == 1u) {
                            civil += bc.value().amount;
                        } else {
                            military += bc.value().amount;
                        }
                    }
                    if (!ok) {
                        break;
                    }
                }
                if (ok) {
                    copt->accounts.civil_cost = civil;
                    copt->accounts.military_cost = military;
                }
            }
        }
    }
    // 7f. Promote queued research entries whenever a city finishes its active research.
    if (!w.extensions_.research_queue.entries.empty()) {
        auto& rq = w.extensions_.research_queue.entries;
        std::vector<QueuedResearch> remaining;
        remaining.reserve(rq.size());
        for (const auto& qe : rq) {
            if (qe.island.v >= w.islands_.size() || !w.islands_[qe.island.v].has_value()) {
                continue;
            }
            Island& isl = *w.islands_[qe.island.v];
            if (qe.city.v >= isl.cities.size() || !isl.cities[qe.city.v].has_value()) {
                continue;
            }
            City& city = *isl.cities[qe.city.v];
            Player* pl = w.players_.find(city.owner);
            if (pl == nullptr || qe.research_id == 0u ||
                qe.research_id >= pl->research.state.size()) {
                continue;
            }
            if (pl->research.researched(qe.research_id) ||
                city.active_research_id == qe.research_id) {
                continue;
            }
            const ResearchSpec* spec = find_research_spec(qe.research_id);
            const bool prereqs_done =
                spec == nullptr ||
                ((spec->pre1 == 0u || pl->research.researched(spec->pre1)) &&
                 (spec->pre2 == 0u || pl->research.researched(spec->pre2)));
            if (city.active_research_id == 0u && prereqs_done) {
                city.active_research_id = qe.research_id;
                city.research_stamp = static_cast<std::uint16_t>(w.clock_.tick());
                if (qe.research_id < pl->research.progress.size()) {
                    pl->research.progress[qe.research_id] = 0u;
                }
                SimEvent ev;
                ev.kind = SimEventKind::Notice;
                ev.tick = w.clock_.tick();
                ev.player = city.owner;
                ev.code = 0xAE4Fu;
                ev.x = static_cast<std::int32_t>(qe.research_id);
                fx.ui.push_back(std::move(ev));
            } else {
                remaining.push_back(qe);
            }
        }
        rq = std::move(remaining);
    }
    // 8. UI events, and the telemetry of the call (inside an advance only: between two
    // advances SimOutput belongs to the last advance and is not touched).
    for (const SimEvent& e : fx.ui) {
        if (w.extensions_.scenario_script.extended != 0u &&
            e.kind == SimEventKind::CombatVfx && e.combat_vfx.has_value()) {
            const auto ck = e.combat_vfx->kind;
            if (ck == CombatVfxKind::ShipSink) {
                w.extensions_.scenario_script.record_ship_loss(e.player);
            } else if (ck == CombatVfxKind::KilledByBlade || ck == CombatVfxKind::KilledByArrow ||
                       ck == CombatVfxKind::KilledByStone || ck == CombatVfxKind::KilledByCannon) {
                w.extensions_.scenario_script.record_soldier_loss(e.player);
            }
        }
        if (in_advance) {
            w.out_.events.push_back(e);
        }
        w.host_events_.push(e);
    }
    if (in_advance) {
        add_draws(w.out_.draws, fx.draws);
    }
}

void Scheduler::destroy_figure(World& w, FigureId id, std::uint64_t tick, std::uint32_t t) {
    // Phase C: empties the figure's registry entry, calls the unit's
    // destructor (which frees only the unit) and lowers the live count. It
    // releases nothing: the home counter went back at the figure's end (end_figure,
    // OQ-131).
    // Whoever removes a parent releases its children first (state.md MAP-2): the figures it
    // carries (a sunk ship's scout and that scout's mule) go down with it.
    if (const auto kids = w.figures_.children.find(id); kids != w.figures_.children.end()) {
        for (const FigureId child : std::vector<FigureId>(kids->second)) {
            if (Figure* f = find_figure(w.figures_, child); f != nullptr) {
                const FigureIndexKey before = capture_figure_index_key(*f);
                Effects fx;
                static_cast<void>(end_figure(*f, t, fx));
                sync_figure_index(w.figures_, *f, before);
                merge(w, fx, tick, t);
            }
            destroy_figure(w, child, tick, t);
        }
    }
    static_cast<void>(remove_figure(w.figures_, id));
}

void Scheduler::run_figures(World& w, const TickContext& ctx, CountingDraw& draw) {
    //  (world +0x114). Phase A (sector re-bucketing
    // of the float positions, /250) is derived spatial data and not modelled (O-17).
    FigureRegistry& reg = w.figures_;
    const std::uint32_t t = ctx.t;
    // Phase B: n = the entries of the vector, read once; an
    // empty vector skips the phase. count = clamp(d·n/50, 1,
    // n), no +1. A cursor at or beyond n (A8, an inconsistent state that
    // validate_figures refuses) visits nothing.
    const std::uint64_t n = reg.list.slots.size();
    if (n > 0 && reg.list.cursor < n) {
        const Seam<Seams::FigureTick>& seam = w.seams_.figure_tick;
        const std::uint32_t interim = w.rules_.interim_figure_return_ticks;
        std::uint32_t plans_started = 0; // the planning quota of this Advance (12.2)
        Effects animal_fx;
        Effects scratch_fx;
        auto visit_slot = [&](std::size_t slot) {
            if (slot < reg.list.slots.size() && reg.list.slots[slot].has_value()) {
                Figure& fig = *reg.list.slots[slot];
                if (fig.nav.has_value() && fig.parent.valid()) {
                    // A carried navigating figure does not sail on its own: its position comes
                    // from its carrier through the effects buffer (ship.hpp nav_place).
                } else if (fig.nav.has_value()) {
                    // Dispatch by figure kind: a navigating ship
                    // goes to the mover, with the same protocol as a seam (its own figure and its
                    // Effects, merged right after the call, C2).
                    scratch_fx.clear();
                    if (fig.freight.has_value())
                        FreightRoutes::visit(w, ctx, fig, scratch_fx, plans_started);
                    else
                        ShipMover::visit(w, ctx, fig, scratch_fx, plans_started);
                    merge(w, scratch_fx, ctx.tick, t);
                    // In Enhanced Mode (when ai seam is also active), run figure_tick on live ships
                    // after movement so naval cannon combat & harbor auto-repair execute cleanly
                    // without disturbing base-sim seam tests.
                    if (seam.fn != nullptr && w.seams_.ai.fn != nullptr &&
                        slot < reg.list.slots.size() && reg.list.slots[slot].has_value() &&
                        !reg.list.slots[slot]->expiry_stamp.has_value()) {
                        Figure& live_ship = *reg.list.slots[slot];
                        const FigureId sid = live_ship.id;
                        const FigureIndexKey idx_before = capture_figure_index_key(live_ship);
                        const bool had_stamp = live_ship.expiry_stamp.has_value();
                        const auto ticket =
                            live_ship.nav.has_value() ? live_ship.nav->ticket : std::nullopt;
                        scratch_fx.clear();
                        {
                            SerialWorld serial(w.islands_, w.config_.layout, reg, w.players_,
                                               scratch_fx);
                            const auto before = draw.counts;
                            seam.fn(seam.ctx, ctx, serial, live_ship);
                            scratch_fx.draws = draw_records_between(before, draw.counts);
                        }
                        live_ship.id = sid;
                        sync_figure_lists(reg, live_ship, had_stamp, scratch_fx);
                        sync_figure_index(reg, live_ship, idx_before);
                        // A ship pushed off its way plans again: it queues for that.
                        if (live_ship.nav && live_ship.nav->order &&
                            !live_ship.nav->order->routed && !live_ship.nav->ticket) {
                            live_ship.nav->ticket = w.ids_.next_ticket++;
                        }
                        // A ship that settles beside an occupied berth drops its order; a ticket
                        // left behind would keep every other ship waiting for its route.
                        note_ticket(reg, ticket,
                                    live_ship.nav.has_value() ? live_ship.nav->ticket
                                                              : std::nullopt);
                        merge(w, scratch_fx, ctx.tick, t);
                    }
                } else if (seam.fn != nullptr && ctx.wildlife != nullptr &&
                           fig.job == kJobWildlife &&
                           rest_wildlife(ctx.tick, t, fig, ctx.wildlife, ctx.wildlife_index)) {
                    // A resting animal: no effects to merge.
                } else if (seam.fn != nullptr && ctx.wildlife != nullptr &&
                           fig.job == kJobWildlife) {
                    // An animal's strolls rarely have effects: one buffer serves them all.
                    const FigureIndexKey idx_before = capture_figure_index_key(fig);
                    const bool had_stamp = fig.expiry_stamp.has_value();
                    SerialWorld serial(w.islands_, w.config_.layout, reg, w.players_, animal_fx);
                    tick_wildlife_agent(ctx, serial, fig);
                    sync_figure_index(reg, fig, idx_before);
                    if (!animal_fx.wildlife_ops.empty() ||
                        fig.expiry_stamp.has_value() != had_stamp) {
                        sync_figure_lists(reg, fig, had_stamp, animal_fx);
                        sync_figure_index(reg, fig, idx_before);
                        merge(w, animal_fx, ctx.tick, t); // may grow the list: `fig` is not used
                        animal_fx.clear();
                    }
                } else if (seam.fn != nullptr) {
                    // The unit's slot +0x74 is the behaviour seam (O-8):
                    // it writes only its own figure and its Effects, merged right after
                    // it returns (C2).
                    const FigureId id = fig.id;
                    const FigureIndexKey idx_before = capture_figure_index_key(fig);
                    const bool had_stamp = fig.expiry_stamp.has_value();
                    const auto ticket_before = fig.nav ? fig.nav->ticket : std::nullopt;
                    scratch_fx.clear();
                    {
                        SerialWorld serial(w.islands_, w.config_.layout, reg, w.players_,
                                           scratch_fx);
                        const auto before = draw.counts;
                        seam.fn(seam.ctx, ctx, serial, fig);
                        scratch_fx.draws = draw_records_between(before, draw.counts);
                    }
                    fig.id = id; // the identity is the registry's, never the seam's
                    if (fig.nav) {
                        note_ticket(reg, ticket_before, fig.nav->ticket);
                    }
                    sync_figure_lists(reg, fig, had_stamp, scratch_fx);
                    sync_figure_index(reg, fig, idx_before);
                    merge(w, scratch_fx, ctx.tick, t); // may grow the list: `fig` is not used below
                } else {
                    // The default body of the market cart and the workshop carrier (T24,
                    // ): the same protocol as a seam (its own figure
                    // and its Effects, merged right after the call, C2). It draws nothing.
                    bool ran = false;
                    const FigureIndexKey idx_before = capture_figure_index_key(fig);
                    if (fig.harvest.has_value()) {
                        // MAP-ECON-1 E3: the harvest job, chosen by the
                        // state the spawn created, never by the job id alone (0x2a is also the
                        // small farm's worker job). The same protocol as the transport.
                        const bool had_stamp = fig.expiry_stamp.has_value();
                        scratch_fx.clear();
                        {
                            SerialWorld serial(w.islands_, w.config_.layout, reg, w.players_,
                                               scratch_fx);
                            ran = harvest_tick(ctx, serial, fig);
                        }
                        if (ran) {
                            sync_figure_lists(reg, fig, had_stamp, scratch_fx);
                            sync_figure_index(reg, fig, idx_before);
                            merge(w, scratch_fx, ctx.tick, t); // may grow the list: `fig` is not used
                        }
                    } else if (resident_runs_job(fig.job)) {
                        // MAP-POP-LIVE-1 L2: the house walker (
                        // section 3), the same protocol as the transport.
                        const bool had_stamp = fig.expiry_stamp.has_value();
                        scratch_fx.clear();
                        {
                            SerialWorld serial(w.islands_, w.config_.layout, reg, w.players_,
                                               scratch_fx);
                            ran = resident_tick(ctx, serial, fig);
                        }
                        if (ran) {
                            sync_figure_lists(reg, fig, had_stamp, scratch_fx);
                            sync_figure_index(reg, fig, idx_before);
                            merge(w, scratch_fx, ctx.tick, t); // may grow the list: `fig` is not used
                        }
                    } else if (transport_runs_job(fig.job)) {
                        const bool had_stamp = fig.expiry_stamp.has_value();
                        scratch_fx.clear();
                        {
                            SerialWorld serial(w.islands_, w.config_.layout, reg, w.players_,
                                               scratch_fx);
                            ran = transport_tick(ctx, serial, fig);
                        }
                        if (ran) {
                            sync_figure_lists(reg, fig, had_stamp, scratch_fx);
                            sync_figure_index(reg, fig, idx_before);
                            merge(w, scratch_fx, ctx.tick, t); // may grow the list: `fig` is not used
                        }
                    }
                    // A harvest worker never takes the D12 stand-in: its own body ends it (and
                    // releases its claims), E2 review.
                    if (!ran && interim > 0 && !fig.harvest.has_value() &&
                        !fig.expiry_stamp.has_value() &&
                        static_cast<std::uint32_t>(t - fig.born) >= interim) {
                        // D12 (OQ-047, off by default): a figure returns after N ticks. It
                        // ends as the original's do (end_figure: the counter back now, the
                        // figure on the expiry list), and its slot is freed by phase C
                        // figure_expiry_ticks later.
                        scratch_fx.clear();
                        end_figure(reg, fig, t, scratch_fx);
                        merge(w, scratch_fx, ctx.tick, t);
                    }
                }
            }
        };

        if (reg.wildlife_slots.empty()) {
            // Vanilla / no-wildlife worlds run the exact original slot cursor traversal.
            const std::uint64_t count = visit_count_clamped(t, reg.stamp, n, w.config_.figure_b_div);
            std::uint64_t cur = reg.list.cursor;
            for (std::uint64_t i = 0; i < count; ++i) {
                visit_slot(static_cast<std::size_t>(cur));
                if (++cur >= n) {
                    cur -= n;
                }
            }
            reg.list.cursor = static_cast<std::uint32_t>(cur);
        } else {
            // Enhanced worlds decouple active gameplay figures (full 10 Hz cadence) from ambient
            // wildlife (deterministic 5 Hz / 200 ms slice cadence derived purely from saved tick
            // and stamp so save/load and MP lockstep remain bit-identical).
            const std::uint64_t nw = reg.non_wildlife_slots.size();
            if (nw > 0u) {
                const std::uint64_t count =
                    visit_count_clamped(t, reg.stamp, nw, w.config_.figure_b_div);
                std::uint64_t cur = reg.list.cursor % nw;
                for (std::uint64_t i = 0; i < count; ++i) {
                    if (cur < reg.non_wildlife_slots.size()) {
                        visit_slot(static_cast<std::size_t>(reg.non_wildlife_slots[cur]));
                    }
                    if (++cur >= nw) {
                        cur -= nw;
                    }
                }
                reg.list.cursor = static_cast<std::uint32_t>(cur);
            } else {
                reg.list.cursor = 0u;
            }
            if (seam.fn != nullptr && ctx.wildlife != nullptr) {
                const std::uint16_t delta_ticks = static_cast<std::uint16_t>(t - reg.stamp);
                const std::uint64_t prev_tick =
                    ctx.tick >= delta_ticks ? (ctx.tick - delta_ticks) : 0u;
                const std::uint64_t prev_step = prev_tick / kWildlifeSliceTicks;
                const std::uint64_t cur_step = ctx.tick / kWildlifeSliceTicks;
                const std::uint64_t crossed = cur_step - prev_step;
                const std::size_t wl_n = reg.wildlife_slots.size();
                auto visit_wildlife_range = [&](std::size_t lo, std::size_t hi) {
                    for (std::size_t wi = lo; wi < hi && wi < reg.wildlife_slots.size(); ++wi) {
                        visit_slot(static_cast<std::size_t>(reg.wildlife_slots[wi]));
                    }
                };
                if (crossed >= kWildlifeSlices) {
                    visit_wildlife_range(0u, wl_n);
                } else {
                    for (std::uint64_t s = 1u; s <= crossed; ++s) {
                        const std::uint64_t b = (prev_step + s) % kWildlifeSlices;
                        const auto lo = static_cast<std::size_t>((b * wl_n) / kWildlifeSlices);
                        const auto hi =
                            static_cast<std::size_t>(((b + 1u) * wl_n) / kWildlifeSlices);
                        visit_wildlife_range(lo, hi);
                    }
                }
            }
        }
    }
    reg.stamp = static_cast<std::uint16_t>(t); // after phase B
    // Phase C: batch-pop the expired prefix in O(N) once instead of O(k * N) repeated
    // front-erases while preserving exact destruction order.
    if (!reg.expiry.empty()) {
        std::size_t pop_n = 0;
        while (pop_n < reg.expiry.size()) {
            const Figure* f = find_figure(reg, reg.expiry[pop_n]);
            if (f != nullptr && f->expiry_stamp.has_value() &&
                static_cast<std::uint16_t>(t - *f->expiry_stamp) < w.config_.figure_expiry_ticks) {
                break;
            }
            ++pop_n;
        }
        if (pop_n > 0) {
            std::vector<FigureId> due(reg.expiry.begin(),
                                      reg.expiry.begin() + static_cast<std::ptrdiff_t>(pop_n));
            reg.expiry.erase(reg.expiry.begin(),
                             reg.expiry.begin() + static_cast<std::ptrdiff_t>(pop_n));
            for (const FigureId id : due) {
                destroy_figure(w, id, ctx.tick, t);
            }
        }
    }
    // Phase D deletes the records on the list +0x58 through
    // registry slot +0x3c: the pooled sector records of registry slot
    // +0x38, never a figure (OQ-131); not modelled (O-17, OQ-134).
}

void Scheduler::run_player_pass(void* raw, Player& p) {
    auto& c = *static_cast<PlayerPassCtx*>(raw);
    World& w = *c.world;
    Effects fx;
    SerialWorld serial(w.islands_, w.config_.layout, w.figures_, w.players_, fx);
    const auto before = c.draws->counts;
    c.seam->fn(c.seam->ctx, *c.ctx, serial, p);
    fx.draws = draw_records_between(before, c.draws->counts);
    merge(w, fx, c.ctx->tick, c.ctx->t);
}

void Scheduler::run_ai(void* raw) {
    // : the AI reads the state through the SerialWorld,
    // draws through the tick's DrawSource, writes its consequences to the Effects
    // (merged right after the call, C2) and returns commands that are applied at once,
    // in order, by the same code as a host command. Nobody logs them: a replay needs
    // the same seam installed.
    auto& c = *static_cast<AiCtx*>(raw);
    World& w = *c.world;
    Effects fx;
    std::vector<Command> commands;
    {
        const SerialWorld serial(w.islands_, w.config_.layout, w.figures_, w.players_, fx,
                                 &w.shipyard_orders_);
        const auto before = c.draws->counts;
        w.seams_.ai.fn(w.seams_.ai.ctx, *c.ctx, serial, commands);
        fx.draws = draw_records_between(before, c.draws->counts);
    }
    merge(w, fx, c.ctx->tick, c.ctx->t);
    const InAdvance in_advance{c.ctx, c.draws, true};
    for (const Command& command : commands) {
        const auto* move = std::get_if<MoveCmd>(&command.body);
        const auto* stop = std::get_if<StopCmd>(&command.body);
        if ((move && w.extensions_.mission.leads(move->ship)) ||
            (stop && w.extensions_.mission.leads(stop->ship)))
            continue; // the scenario's script steers this ship
        static_cast<void>(Commands::apply(w, command, &in_advance));
    }
}

std::uint64_t Scheduler::advance(World& w, std::uint32_t game_ms) {
    const HostHooks* hooks_in = w.host_hooks_;
    auto phase = [hooks_in](std::uint32_t k) {
        if (hooks_in != nullptr && hooks_in->phase != nullptr) {
            hooks_in->phase(hooks_in->phase_ctx, k);
        }
    };
    phase(0);
    if (w.faulted_) {
        // A recorded fault (World::fault) stops the world: nothing changes, not even the clock.
        w.out_ = SimOutput{};
        w.out_.rng_cursor_before = w.out_.rng_cursor_after = w.rng_.cursor();
        return w.clock_.tick();
    }
    std::vector<SimEvent> script_events;
    if (!MissionOps::run_script(w, static_cast<std::uint32_t>(w.clock_.tick()), script_events)) {
        w.faulted_ = true;
        w.fault_message_ = "script runtime fault";
        w.out_ = SimOutput{};
        w.out_.rng_cursor_before = w.out_.rng_cursor_after = w.rng_.cursor();
        return w.clock_.tick();
    }
    phase(1);
    w.route_cache_.begin_advance(); // derived index: compare again before the first plan
    //  0: the original adds 0 and still
    // runs every subsystem.
    w.out_ = SimOutput{};
    w.out_.rng_cursor_before = w.rng_.cursor();
    for (const auto& e : script_events) {
        w.out_.events.push_back(e);
        w.host_events_.push(e);
    }
    const std::uint64_t tick = w.clock_.begin(game_ms);
    if (tick / 7500u != w.clock_.last_tick / 7500u) {
        auto& hunting = w.extensions_.hunting;
        std::erase_if(hunting.patches, [tick](const HuntPatch& p) { return p.ready <= tick; });
        const auto missing_lodge = [&](const auto& l) {
            const Island* is = island_of_id(w, island_of(l.lodge));
            return is == nullptr || is->find_building(l.lodge) == nullptr;
        };
        std::erase_if(hunting.lodges, missing_lodge);
        std::erase_if(hunting.orders, missing_lodge);
        std::erase_if(w.extensions_.whaling.entries, [&](const WhalerEntry& e) {
            const Island* is = island_of_id(w, island_of(e.whaler));
            return is == nullptr || is->find_building(e.whaler) == nullptr;
        });
        std::erase_if(w.extensions_.siege_arsenal.buildings, [&](const CannonworksEntry& e) {
            const Island* is = island_of_id(w, island_of(e.building));
            return is == nullptr || is->find_building(e.building) == nullptr;
        });
        std::erase_if(w.extensions_.siege_arsenal.stocks, [&](const SiegeStockEntry& s) {
            return city_of_ref(w, s.city) == nullptr;
        });
        std::erase_if(w.extensions_.fires.fires, [&](const BuildingFire& f) {
            const Island* is = island_of_id(w, island_of(f.building));
            return is == nullptr || is->find_building(f.building) == nullptr;
        });
        auto& wl = w.extensions_.wildlife;
        std::erase_if(wl.lodges, [&](const HunterLodgeState& ld) {
            const Island* is = island_of_id(w, island_of(ld.lodge));
            return is == nullptr || is->find_building(ld.lodge) == nullptr;
        });
        if (w.figures_.wildlife_gc_dirty) {
            w.figures_.wildlife_gc_dirty = false;
            const std::size_t erased_agents = std::erase_if(wl.agents, [&](const WildlifeAgent& ag) {
                const Figure* f = w.wildlife_index_.figure_of(w.figures_, ag.figure);
                const bool gone = f == nullptr || f->expiry_stamp.has_value();
                if (gone) {
                    const std::uint64_t ready = tick + (kWildlifeRespawnTicks / 3u);
                    wl.release_spawn_at(ag.island, ag.home_x, ag.home_y, ag.figure, ready);
                    w.wildlife_index_.note_island_vacant(ag.island, ready);
                }
                return gone;
            });
            if (erased_agents > 0u) {
                w.wildlife_index_.invalidate_herds();
            }
        }
        std::erase_if(wl.missions, [&](const HunterMission& m) {
            const Figure* f = find_figure(w.figures_, m.figure);
            return f == nullptr || f->expiry_stamp.has_value();
        });
        if (!wl.lodges.empty()) {
            std::map<BuildingId, std::uint32_t> live_by_lodge;
            for (const Slot si : w.figures_.non_wildlife_slots) {
                const auto& slot = w.figures_.list.slots[si];
                if (slot.has_value() && !slot->expiry_stamp.has_value() &&
                    slot->job == kJobHunterBow && !slot->home.valid() &&
                    slot->transport.target.valid()) {
                    ++live_by_lodge[slot->transport.target];
                }
            }
            for (HunterLodgeState& ld : wl.lodges) {
                const auto it = live_by_lodge.find(ld.lodge);
                ld.workers_out = it != live_by_lodge.end() ? it->second : 0u;
            }
        }
    }
    if (!w.island_grid_.matches(w.islands_) && !w.islands_.empty()) {
        w.island_grid_.rebuild(w.islands_, w.settings_.world_width, w.settings_.world_height);
    }
    const auto t = static_cast<std::uint32_t>(tick);
    GlobalDraw global(w.rng_);
    CountingDraw draw(global);
    // MAP-POP-LIVE-1 L4: the serial resources of the live House path (house_tick.hpp). Set only
    // with Rules::house_updates: nothing else reads them.
    const SerialResources serial{&w.players_, &w.figures_};
    const TickContext ctx{tick,
                          t,
                          w.config_,
                          w.rules_,
                          w.settings_,
                          *w.types_,
                          PlayersView(w.players_),
                          IslandsView(w.islands_, &w.island_grid_),
                          draw,
                          w.seams_,
                          w.transport_stats_,
                          (w.rules_.house_updates || w.rules_.forestry_claim_hygiene) ? &serial
                                                                                      : nullptr,
                          w.fisher_enabled(),
                          hooks_in != nullptr ? hooks_in->executor : nullptr,
                          w.ai_improved(),
                          w.ai_subsidy(),
                          &w.extensions_.ai_state,
                          &w.extensions_.ai_profiles,
                          &w.extensions_.city_taxes,
                          w.extensions_.storage_rules.enabled == 1,
                          &w.extensions_.freight_receipts,
                          &w.extensions_.hunting,
                          game_ms,
                          &w.extensions_.whaling,
                          &w.extensions_.siege_arsenal,
                          &w.extensions_.wildlife,
                          &w.extensions_.fires,
                          w.any_side_road_access(),
                          w.wildlife_density(),
                          w.gameplay_rules(),
                          &w.extensions_.mission,
                          &w.extensions_.scenario_script};
    // 1. The islands, in table order (nulls skipped): aura sync + growth sweep
    // + pure enhanced fauna sweep run in parallel across islands on ctx.executor, then the
    // serial post-pass and Effects merge run strictly in ascending island order (bit-identical
    // to serial execution).
    std::vector<std::size_t> present_islands;
    present_islands.reserve(w.islands_.size());
    for (std::size_t i = 0; i < w.islands_.size(); ++i) {
        if (w.islands_[i].has_value()) {
            present_islands.push_back(i);
        }
    }
    if (!present_islands.empty()) {
        std::vector<Effects> pre_fx(present_islands.size());
        std::vector<std::uint8_t> did_fauna(present_islands.size(), 0u);
        auto run_pre = [&](std::uint64_t k) {
            const std::size_t idx = present_islands[static_cast<std::size_t>(k)];
            did_fauna[static_cast<std::size_t>(k)] =
                island_tick_parallel_pre(ctx, *w.islands_[idx],
                                         pre_fx[static_cast<std::size_t>(k)])
                    ? 1u
                    : 0u;
        };
        if (ctx.executor != nullptr && present_islands.size() > 1u) {
            parallel_for(*ctx.executor, present_islands.size(), run_pre);
        } else {
            for (std::uint64_t k = 0; k < present_islands.size(); ++k) {
                run_pre(k);
            }
        }
        for (std::size_t k = 0; k < present_islands.size(); ++k) {
            const std::size_t i = present_islands[k];
            Effects fx = std::move(pre_fx[k]);
            const auto before = draw.counts;
            island_tick_serial_post(ctx, *w.islands_[i], fx, did_fauna[k] != 0u);
            fx.draws = draw_records_between(before, draw.counts);
            merge(w, fx, tick, t);
            if (w.faulted_) {
                // P-1: a fault of the live population update ends the advance after this island's
                // merge; the clock stays where this advance put it.
                w.clock_.end();
                w.out_.rng_cursor_after = w.rng_.cursor();
                return tick;
            }
        }
    }
    phase(2);
    // 2. The timed events (events.cpp).
    PopResult events = run_events(w, ctx, draw);
    phase(3);
    // 3. The figure registry ( via world +0x114, slot +0x20).
    TickContext figure_ctx = ctx;
    figure_ctx.wildlife_index = &w.wildlife_index_;
    figure_ctx.land_paths = &w.land_paths_;
    run_figures(w, figure_ctx, draw);
    phase(4);
    if (w.faulted_) {
        // A resident fault recorded by the figure phase (its merge ran right after the call)
        // stops the world here, like a House fault after its island's merge: the rest of the
        // advance (second event pass, players, timers, monopoly, 7.5 minute event) does not run.
        w.clock_.end();
        w.out_.rng_cursor_after = w.rng_.cursor();
        return tick;
    }
    // D4 (OQ-039, off by default): a second event pass after the figure phase, so a
    // delayed hit a figure enqueued with delay 0 lands in this advance.
    if (w.rules_.events_flush_after_figures) {
        const PopResult again = run_events(w, ctx, draw);
        events.dispatched += again.dispatched;
        events.capped = events.capped || again.capped;
    }
    w.out_.events_dispatched = events.dispatched;
    w.out_.events_capped = events.capped;
    // 4. The player table ( via world +0x118), with the two per-player
    // seams bound to the hooks of player_tick; a seam without a function is the
    // documented default (does nothing), so its hook stays null. Seams::ai is the
    // table-level hook, called after the visits and before the stamp (A15).
    PlayerPassCtx groups_ctx{&w, &ctx, &w.seams_.player_groups, &draw};
    PlayerPassCtx defeat_ctx{&w, &ctx, &w.seams_.defeat, &draw};
    PlayerHooks hooks;
    if (w.seams_.player_groups.fn != nullptr) {
        hooks.groups = &Scheduler::run_player_pass;
        hooks.groups_ctx = &groups_ctx;
    }
    if (w.seams_.defeat.fn != nullptr) {
        hooks.defeat = &Scheduler::run_player_pass;
        hooks.defeat_ctx = &defeat_ctx;
    }
    TickContext ai_tick_ctx = ctx;
    ai_tick_ctx.land_paths = &w.land_paths_;
    ai_tick_ctx.parallel_land_paths = &w.parallel_land_paths_.pools;
    if (w.seams_.ai.fn != nullptr) {
        ai_tick_ctx.world_tile_source = &w.route_cache_.tile_source(w);
    }
    AiCtx ai_ctx{&w, &ai_tick_ctx, &draw};
    if (w.seams_.ai.fn != nullptr) {
        hooks.ai = &Scheduler::run_ai;
        hooks.ai_ctx = &ai_ctx;
    }
    player_table_tick(w.players_, t, w.config_, w.rules_, hooks);
    phase(5);
    // 5.-7. (timers.cpp): their UI events and draws go through one Effects buffer. Room
    // for its at most two events is made first: GCC 13 at -O3 otherwise reports a false
    // -Wstringop-overflow in the reallocation path of the second push_back.
    Effects fx;
    fx.ui.reserve(2);
    const auto before = draw.counts;
    // 5. The script timers ( via world +0x69c8, slot +0x14).
    if (timers_tick(w.timers_, t, w.rules_.timer0_clamp)) {
        SimEvent e;
        e.kind = SimEventKind::TimerExpired;
        e.tick = tick;
        e.code = 0;
        fx.ui.push_back(e);
    }
    // 6. The monopoly refresh ( with this = world + 4, the step in ms);
    // game seconds = world property 7 = t / 500 + offset (settings.hpp).
    const std::uint32_t game_seconds = t / 500U + w.settings_.prop7_offset;
    static_cast<void>(monopoly_refresh(w.monopoly_, game_ms, w.config_, w.rules_, w.islands_,
                                       w.players_, game_seconds));
    // 7. The 7.5 minute event (the step in ms): the message-manager
    // event 0x15a at the island's centre (x0 + w / 2,
    // y0 + h / 2).
    const std::optional<IslandId> hit =
        event750(w.event750_acc_, game_ms, w.config_, w.rules_, w.settings_, w.islands_, draw);
    if (hit.has_value()) {
        const TileRect r = w.islands_[hit->v]->rect();
        SimEvent e;
        e.kind = SimEventKind::Event15a;
        e.tick = tick;
        e.code = 0x15a;
        e.x = static_cast<std::int32_t>(static_cast<std::int64_t>(r.x0) + r.w / 2);
        e.y = static_cast<std::int32_t>(static_cast<std::int64_t>(r.y0) + r.h / 2);
        fx.ui.push_back(e);
    }
    fx.draws = draw_records_between(before, draw.counts);
    merge(w, fx, tick, t);
    phase(6);
    w.clock_.end();
    w.out_.rng_cursor_after = w.rng_.cursor();
    return tick;
}

std::string World::initialize_scripts() {
    if (faulted_)
        return "script startup refuses a faulted world";
    if (script_.state.context == ScriptContext::Ready ||
        script_.state.context == ScriptContext::ExplicitNone)
        return {};
    if (script_.state.context != ScriptContext::Pending)
        return "script startup requires supported script context";
    if (clock_.ms != 0 || clock_.last_tick != 0)
        return "script startup requires a fresh zero clock";
    std::vector<SimEvent> script_events;
    if (!MissionOps::run_script(*this, 0, script_events)) {
        faulted_ = true;
        fault_message_ = "script runtime fault";
        return fault_message_;
    }
    for (const auto& e : script_events) {
        out_.events.push_back(e);
        host_events_.push(e);
    }
    return {};
}

std::uint64_t World::advance(std::uint32_t game_ms) {
    return Scheduler::advance(*this, game_ms);
}

std::vector<SimEvent> World::drain_events() {
    std::vector<SimEvent> out(host_events_.events.begin(), host_events_.events.end());
    host_events_.events.clear();
    return out;
}

void World::set_event_capacity(std::uint64_t capacity) {
    host_events_.capacity = capacity;
    host_events_.trim();
}

std::uint64_t World::event_capacity() const {
    return host_events_.capacity;
}

std::uint64_t World::events_dropped() const {
    return host_events_.dropped;
}

void World::set_transport_stats(TransportStats* stats) {
    transport_stats_ = stats;
}

TransportStats* World::transport_stats() const {
    return transport_stats_;
}

} // namespace anno::sim
