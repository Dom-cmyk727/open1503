#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <utility>

#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/hunting.hpp>
#include <anno/sim/production.hpp>
#include <anno/sim/tick.hpp>
#include <anno/sim/transport.hpp>

#include "hunting_internal.hpp"

namespace anno::sim {
namespace {
constexpr std::uint32_t kCycle = 7500u;             // 15 simulation seconds (4 trips/min max)
//  2-min respawn scaled by FLEISCHTIER species share (~2/3 quarry):
// 180 s (90,000 ticks) per chunk spawn slot; 12 reachable slots / 3 min = 4 hunts/min (100%).
constexpr std::uint32_t kDeerRespawnTicks = 90000u;
constexpr std::uint32_t kFood = 26u, kHides = 18u;
// Exact Anlagen.dat / Anlagen.addon 805 & symmetric 50:50 split (0x40):
// 4 trips/min * 38 (8.8) = 152 (8.8) = 0.59375 t/min each for NAHRUNG & TIERHAEUTE.
constexpr std::uint32_t kSharePerTrip = 38u;
constexpr std::uint32_t kFullSiteSlots = 12u;
// Exact chunk spawn-record density table for n=0..16 qualifying cells.
constexpr std::array<std::uint8_t, 17> kChunkSpawnSlots = {
    0u, 1u, 1u, 1u, 2u, 2u, 2u, 2u, 3u, 3u, 3u, 3u, 4u, 4u, 5u, 5u, 5u};

auto order_for(auto& orders, BuildingId lodge) {
    return std::ranges::lower_bound(orders, lodge, {}, &HuntOrder::lodge);
}

bool redundant(const HuntOrder& order) {
    return order.enabled == HuntProducts{} &&
           std::ranges::all_of(order.delivered, [](HuntProducts p) { return p == HuntProducts{}; });
}

auto patch_key(const HuntPatch& p) { return std::pair{p.island, p.origin}; }
auto lodge_key(const HuntLodge& l) { return l.lodge; }
} // namespace

HuntProducts HuntingState::products(BuildingId lodge) const {
    const auto it = order_for(orders, lodge);
    return it != orders.end() && it->lodge == lodge ? it->enabled : HuntProducts{};
}

void HuntingState::set_products(BuildingId lodge, HuntProducts enabled) {
    const auto it = order_for(orders, lodge);
    if (it == orders.end() || it->lodge != lodge) {
        if (enabled != HuntProducts{}) {
            orders.insert(it, HuntOrder{lodge, enabled});
        }
        return;
    }
    it->enabled = enabled;
    if (redundant(*it)) {
        orders.erase(it);
    }
}

const HuntLodge* HuntingState::find(BuildingId lodge) const {
    const auto it = std::ranges::lower_bound(lodges, lodge, {}, lodge_key);
    return it != lodges.end() && it->lodge == lodge ? &*it : nullptr;
}

bool HuntingState::available(IslandId island, Slot origin, std::uint64_t now) const {
    const auto key = std::pair{island, origin};
    const auto it = std::ranges::lower_bound(patches, key, {}, patch_key);
    return it == patches.end() || patch_key(*it) != key || it->ready <= now;
}

HuntReport HuntingState::report(BuildingId lodge, std::uint64_t now) const {
    HuntReport r;
    const auto it = order_for(orders, lodge);
    const auto* order = it != orders.end() && it->lodge == lodge ? &*it : nullptr;
    if (order) {
        r.food_on = order->enabled.food;
        r.hides_on = order->enabled.hides;
    }
    if (const auto* row = find(lodge)) {
        r.status = row->status;
        r.mature = now >= row->first_tick && now - row->first_tick >= 4u * kCycle;
        for (std::size_t i = 0; i < row->deliveries.size(); ++i) {
            const auto& d = row->deliveries[i];
            if (d.tick <= now && now - d.tick < 4u * kCycle) {
                r.food_88 += d.food_88;
                r.hides_88 += d.hides_88;
            }
        }
        r.food_pct = std::min<std::uint32_t>(100u, r.food_88 * 100u / (4u * kSharePerTrip));
        r.hides_pct = std::min<std::uint32_t>(100u, r.hides_88 * 100u / (4u * kSharePerTrip));
    }
    return r;
}

void HuntingState::apply(const HuntAction& action, std::uint64_t tick, CityStock& stock) {
    auto it = std::ranges::lower_bound(lodges, action.lodge, {}, lodge_key);
    if (it == lodges.end() || it->lodge != action.lodge) {
        HuntLodge fresh;
        fresh.lodge = action.lodge;
        fresh.first_tick = tick;
        it = lodges.insert(it, fresh);
    }
    it->status = action.status;
    if (action.status == HuntStatus::Searching) {
        it->departed = tick;
    }
    if (action.patch != kNoSlot) {
        const HuntPatch p{island_of(action.lodge), action.patch, tick + action.recovery_ticks};
        auto pos = std::ranges::lower_bound(patches, patch_key(p), {}, patch_key);
        if (pos == patches.end() || patch_key(*pos) != patch_key(p)) {
            patches.insert(pos, p);
        } else {
            pos->ready = p.ready;
        }
    }
    if (!action.deliver) {
        return;
    }
    auto credit = [&](GoodsId good, std::uint32_t amount) {
        const auto n = std::min<std::uint64_t>(stock.free_88(good), amount);
        return stock.credit(good, n) ? static_cast<std::uint32_t>(n) : 0u;
    };
    const auto oi = order_for(orders, action.lodge);
    const auto mode = oi != orders.end() && oi->lodge == action.lodge ? oi->enabled : HuntProducts{};
    if (!mode.food && !mode.hides) {
        return;
    }
    // Authentic fixed 50:50 split (0x40, Manual p.29): disabling one
    // output stops producing it without doubling the other output per deer.
    const HuntDelivery d{tick, mode.food ? credit(kFood, kSharePerTrip) : 0u,
                         mode.hides ? credit(kHides, kSharePerTrip) : 0u};
    if (d.food_88 || d.hides_88) {
        auto& history = it->deliveries;
        std::move_backward(history.begin(), history.end() - 1, history.end());
        history.front() = d;
        if (oi != orders.end() && oi->lodge == action.lodge) {
            auto& modes = oi->delivered;
            std::move_backward(modes.begin(), modes.end() - 1, modes.end());
            modes.front() = mode;
            if (redundant(*oi)) {
                orders.erase(oi);
            }
        }
    } else {
        it->status = HuntStatus::StorageFull;
    }
}

std::string HuntingState::validate_orders(const std::vector<HuntOrder>& entries) {
    BuildingId previous;
    for (const auto& order : entries) {
        if (!order.lodge.valid() || !serial_of(order.lodge) ||
            (previous.valid() && previous >= order.lodge) || redundant(order) ||
            std::ranges::any_of(order.delivered, [](HuntProducts p) { return !p.food && !p.hides; })) {
            return "invalid or unordered hunting order";
        }
        previous = order.lodge;
    }
    return {};
}

// Tags 2 and 3 are read independently. Once both are available, check the exact limits for
// each recorded choice, including the original mixed-mode caps when there is no override.
std::string HuntingState::validate_deliveries() const {
    auto oi = orders.begin();
    const auto pending = [](const HuntOrder& o) {
        return std::ranges::any_of(o.delivered, [](HuntProducts p) { return p != HuntProducts{}; });
    };
    for (const auto& lodge : lodges) {
        while (oi != orders.end() && oi->lodge < lodge.lodge) {
            if (pending(*oi++)) {
                return "hunting delivery mode without a lodge history";
            }
        }
        const auto* order = oi != orders.end() && oi->lodge == lodge.lodge ? &*oi++ : nullptr;
        for (std::size_t i = 0; i < lodge.deliveries.size(); ++i) {
            const auto& d = lodge.deliveries[i];
            const auto mode = order ? order->delivered[i] : HuntProducts{};
            if ((!d.tick && mode != HuntProducts{}) || (!mode.food && d.food_88) ||
                (!mode.hides && d.hides_88) || d.food_88 > kSharePerTrip ||
                d.hides_88 > kSharePerTrip) {
                return "hunting delivery does not match product choice";
            }
        }
    }
    return std::any_of(oi, orders.end(), pending) ? "hunting delivery mode without a lodge history" : "";
}

std::string HuntingState::validate() const {
    if (auto error = ledger().validate(); !error.empty()) {
        return error;
    }
    if (auto error = validate_orders(orders); !error.empty()) {
        return error;
    }
    return validate_deliveries();
}

std::string HuntLedger::validate() const {
    BuildingId previous;
    for (const auto& l : lodges) {
        if (!l.lodge.valid() || !serial_of(l.lodge) ||
            (previous.valid() && previous >= l.lodge) || l.status > HuntStatus::StorageFull ||
            (l.departed && l.departed < l.first_tick)) {
            return "invalid or unordered hunting lodge";
        }
        previous = l.lodge;
        const HuntDelivery* newer = nullptr;
        for (const auto& d : l.deliveries) {
            if (d.food_88 > kSharePerTrip || d.hides_88 > kSharePerTrip ||
                ((d.tick == 0) != (d.food_88 == 0 && d.hides_88 == 0)) ||
                (d.tick && (d.tick < l.first_tick ||
                            (newer && (newer->tick <= d.tick || newer->tick - d.tick < kCycle))))) {
                return "invalid hunting delivery";
            }
            newer = &d;
        }
    }
    const HuntPatch* last = nullptr;
    for (const auto& p : patches) {
        if (!p.island.valid() || p.origin == kNoSlot || !p.ready ||
            (last && patch_key(*last) >= patch_key(p))) {
            return "invalid or unordered hunting patch";
        }
        last = &p;
    }
    return {};
}

bool is_hunt_tree(const BuildingType& type, const TypeRegistry* types) {
    if (type.id.v == 104u || (!type.output_goods.empty() && type.output_goods[0] == 70u)) {
        return true;
    }
    // Growing tree saplings (PRODTYPE 226: 104 Temperate, 201..256 Jungle, 404..422 Pine/Steppe)
    // carry BAUM (70) on their ripe id + 1 entry rather than on the growing entry.
    if (types != nullptr && type.prodtype == 226u) {
        const BuildingType* ripe = types->find(TypeId{type.id.v + 1u});
        if (ripe != nullptr && !ripe->output_goods.empty() && ripe->output_goods[0] == 70u) {
            return true;
        }
    }
    return false;
}

namespace {
constexpr int kRadius = 14;
constexpr int kWidth = 2 * kRadius + 1;
constexpr int kCells = kWidth * kWidth;
constexpr std::array<TileXY, 4> kDirections{{{0, -1}, {1, 0}, {0, 1}, {-1, 0}}};

struct LodgeBox {
    std::int32_t x0 = 0, y0 = 0, x1 = 2, y1 = 2; // inclusive footprint bounds
    TileXY center() const { return {(x0 + x1) / 2, (y0 + y1) / 2}; }
    bool inside(std::int32_t x, std::int32_t y) const {
        return x >= x0 && x <= x1 && y >= y0 && y <= y1;
    }
    bool on_perimeter(TileXY p) const {
        return !inside(p.x, p.y) && p.x >= x0 - 1 && p.x <= x1 + 1 && p.y >= y0 - 1 &&
               p.y <= y1 + 1;
    }
};

LodgeBox box_of(std::int32_t x, std::int32_t y, const BuildingType* bt, std::uint8_t rot) {
    const auto [fw, fh] = bt != nullptr ? footprint(*bt, rot)
                                        : std::pair<std::uint32_t, std::uint32_t>{3u, 3u};
    const std::int32_t w = std::max<std::int32_t>(1, static_cast<std::int32_t>(fw));
    const std::int32_t h = std::max<std::int32_t>(1, static_cast<std::int32_t>(fh));
    return LodgeBox{x, y, x + w - 1, y + h - 1};
}

int radius_of(const BuildingType* bt) {
    if (bt != nullptr && bt->action_radius > 0u) {
        return std::clamp<int>(static_cast<int>(bt->action_radius), 4, kRadius);
    }
    return 10;
}

struct Woods {
    Slot patch = kNoSlot;
    bool available = false;
};

struct HuntArea {
    const TypeRegistry& types;
    const SimConfig& cfg;
    const HuntingState* hunting = nullptr;
    std::uint64_t tick = 0;
    int radius = 10;
    bool check_patches = true;
};

// : BAUM (70, incl. growing sapling id+1) or TIERHOEHLE (PRODTYPE 0x145).
bool is_fauna_cover(const BuildingType& bt, const TypeRegistry& types) {
    return bt.prodtype == 325u || is_hunt_tree(bt, &types);
}

// Exact habitat predicate: center must carry BAUM or TIERHOEHLE
// and 3x3 score must be >= 4 (>= 1 on climate 5 Steppe). Town buildings/roads displace trees and
// naturally disqualify urban/edge cells.
bool fauna_cell_qualifies(const Island& isl, const TypeRegistry& types, int wx, int wy,
                          const LodgeBox& box) {
    if (box.inside(wx, wy)) {
        return false;
    }
    const auto cidx = isl.tile_index(wx, wy);
    if (cidx == kNoSlot) {
        return false;
    }
    const auto cobj = isl.tiles.object(cidx);
    const auto* cbt = cobj ? types.find(TypeId{cobj}) : nullptr;
    if (cbt == nullptr || !is_fauna_cover(*cbt, types)) {
        return false;
    }
    std::uint32_t score = 1u;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            if ((dx == 0 && dy == 0) || box.inside(wx + dx, wy + dy)) {
                continue;
            }
            const auto nidx = isl.tile_index(wx + dx, wy + dy);
            if (nidx == kNoSlot) {
                continue;
            }
            const auto nobj = isl.tiles.object(nidx);
            const auto* nbt = nobj ? types.find(TypeId{nobj}) : nullptr;
            if (nbt != nullptr && is_fauna_cover(*nbt, types)) {
                ++score;
            }
        }
    }
    return score >= (isl.climate == 5u ? 1u : 4u);
}

struct ChunkSpawns {
    int cx = -1, cy = -1;
    std::uint8_t count = 0;
    std::array<Slot, 5> slots{};
};

// Exact + 8x8 chunk fauna spawn slots (deterministic selection
// from the 16 odd sample cells {1,3,5,7}x{1,3,5,7} so zero world PRNG draws are consumed).
ChunkSpawns compute_chunk_spawns(const Island& isl, const TypeRegistry& types, int cx, int cy,
                                 const LodgeBox& box) {
    ChunkSpawns out;
    out.cx = cx;
    out.cy = cy;
    const auto r = isl.rect();
    const int base_x = r.x0 + cx * 8;
    const int base_y = r.y0 + cy * 8;
    std::array<Slot, 16> cand{};
    std::size_t n = 0;
    for (int oy : {1, 3, 5, 7}) {
        for (int ox : {1, 3, 5, 7}) {
            const int wx = base_x + ox;
            const int wy = base_y + oy;
            if (fauna_cell_qualifies(isl, types, wx, wy, box)) {
                cand[n++] = isl.tile_index(wx, wy);
            }
        }
    }
    const std::uint8_t k = kChunkSpawnSlots[n];
    out.count = k;
    for (std::uint8_t s = 0; s < k; ++s) {
        out.slots[s] = cand[(static_cast<std::size_t>(s) * n) / k];
    }
    return out;
}

struct ChunkSpawnCache {
    std::array<ChunkSpawns, 36> entries{};
    std::uint32_t used = 0u;

    const ChunkSpawns& get(const Island& isl, const TypeRegistry& types, int cx, int cy,
                           const LodgeBox& box) {
        for (std::uint32_t i = 0u; i < used; ++i) {
            if (entries[i].cx == cx && entries[i].cy == cy) {
                return entries[i];
            }
        }
        const ChunkSpawns fresh = compute_chunk_spawns(isl, types, cx, cy, box);
        if (used < static_cast<std::uint32_t>(entries.size())) {
            entries[used] = fresh;
            return entries[used++];
        }
        entries.back() = fresh;
        return entries.back();
    }
};

// Returns an authentic chunk spawn slot reachable from walkable tile `at`
// (within its 3x3 neighborhood so unwalkable mature trees are reachable from adjacent tiles).
Woods habitat(const Island& isl, const HuntArea& tc, TileXY at, const LodgeBox& box,
              ChunkSpawnCache* cache = nullptr) {
    Woods wood;
    const auto slot = isl.tile_index(at.x, at.y);
    if (slot == kNoSlot || isl.tiles.walk_code(slot) == 0u) {
        return wood;
    }
    const auto r = isl.rect();
    for (int y = at.y - 1; y <= at.y + 1; ++y) {
        for (int x = at.x - 1; x <= at.x + 1; ++x) {
            if (box.inside(x, y)) {
                continue;
            }
            const int lx = x - r.x0;
            const int ly = y - r.y0;
            if (lx < 0 || ly < 0 || (lx & 1) == 0 || (ly & 1) == 0) {
                continue;
            }
            const auto idx = isl.tile_index(x, y);
            if (idx == kNoSlot) {
                continue;
            }
            const int cx = lx >> 3;
            const int cy = ly >> 3;
            const ChunkSpawns local_spawns =
                cache ? ChunkSpawns{} : compute_chunk_spawns(isl, tc.types, cx, cy, box);
            const ChunkSpawns& cs =
                cache ? cache->get(isl, tc.types, cx, cy, box) : local_spawns;
            for (std::uint8_t s = 0; s < cs.count; ++s) {
                if (cs.slots[s] != idx) {
                    continue;
                }
                const bool avail = !tc.check_patches ||
                                   (tc.hunting != nullptr &&
                                    tc.hunting->available(isl.index, idx, tc.tick));
                if (avail) {
                    return Woods{idx, true};
                }
                if (wood.patch == kNoSlot) {
                    wood.patch = idx;
                }
            }
        }
    }
    return wood;
}

std::optional<TileXY> doorstep(const Island& isl, const HuntArea& tc, const LodgeBox& box) {
    for (int y = box.y0 - 1; y <= box.y1 + 1; ++y) {
        for (int x = box.x0 - 1; x <= box.x1 + 1; ++x) {
            if (box.on_perimeter({x, y}) && hunt_walkable(isl, tc.types, tc.cfg, x, y)) {
                return TileXY{x, y};
            }
        }
    }
    return std::nullopt;
}

enum class Goal { SiteCheck, Woodland, Home };

// Four-way BFS. No diagonal corner cutting, world-sized buffers or camera-dependent state.
// The AI can stop at the first viable habitat and ignores temporary herd depletion.
HuntStatus route(const Island& isl, const HuntArea& tc, const LodgeBox& box, TileXY from,
                 Goal goal, std::vector<TileXY>* path, int* potential = nullptr,
                 std::uint32_t skip_patches = 0u) {
    const TileXY center = box.center();
    const int rad = std::clamp(tc.radius, 4, kRadius);
    const TileXY origin{center.x - kRadius, center.y - kRadius};
    auto key = [&](TileXY p) { return (p.y - origin.y) * kWidth + p.x - origin.x; };
    auto point = [&](int i) { return TileXY{origin.x + i % kWidth, origin.y + i / kWidth}; };
    auto inside = [&](TileXY p) {
        const auto dx = p.x - center.x, dy = p.y - center.y;
        return std::abs(dx) <= rad && std::abs(dy) <= rad && dx * dx + dy * dy <= rad * rad;
    };
    if (!inside(from)) {
        return HuntStatus::Blocked;
    }
    std::array<int, kCells> parent, queue;
    parent.fill(-1);
    auto at = [](int i) -> std::size_t { return static_cast<std::size_t>(i); };
    int tail = 0;
    const int first = key(from);
    parent[at(first)] = first;
    queue[at(tail++)] = first;
    bool depleted = false;
    int fallback_cur = -1;
    std::uint32_t matched_patches = 0u;
    // Up to kFullSiteSlots (8) distinct 8x8-chunk wildlife spawn slots saturate 100% yield
    // (8 slots / 2 min respawn = 4 hunts/min).
    std::array<Slot, kFullSiteSlots> seen{};
    seen.fill(kNoSlot);
    ChunkSpawnCache chunk_cache;
    Slot last_skipped = kNoSlot;
    for (int head = 0; head < tail; ++head) {
        const int cur = queue[at(head)];
        const TileXY p = point(cur);
        bool found = goal == Goal::Home && box.on_perimeter(p);
        if (goal != Goal::Home && !box.on_perimeter(p)) {
            const auto wood = habitat(isl, tc, p, box, &chunk_cache);
            if (wood.patch != kNoSlot) {
                if (goal == Goal::SiteCheck) {
                    if (!potential) {
                        return HuntStatus::Searching;
                    }
                    for (auto& slot : seen) {
                        if (slot == wood.patch) {
                            break;
                        }
                        if (slot == kNoSlot) {
                            slot = wood.patch;
                            ++(*potential);
                            if (*potential >= static_cast<int>(kFullSiteSlots)) {
                                return HuntStatus::Searching;
                            }
                            break;
                        }
                    }
                }
                if (wood.available) {
                    if (fallback_cur < 0) {
                        fallback_cur = cur;
                    }
                    if (skip_patches > 0u && wood.patch != last_skipped &&
                        matched_patches < skip_patches) {
                        last_skipped = wood.patch;
                        ++matched_patches;
                    } else {
                        found = true;
                    }
                } else {
                    depleted = true;
                }
            }
        }
        if (found && path) {
            for (int i = cur;; i = parent[at(i)]) {
                path->push_back(point(i));
                if (i == first) {
                    break;
                }
            }
            std::reverse(path->begin(), path->end());
            return goal == Goal::Home ? HuntStatus::Returning : HuntStatus::Searching;
        }
        for (auto d : kDirections) {
            const TileXY q{p.x + d.x, p.y + d.y};
            const int qk = key(q);
            if (!inside(q) || parent[at(qk)] != -1) {
                continue;
            }
            if (box.inside(q.x, q.y) || !hunt_walkable(isl, tc.types, tc.cfg, q.x, q.y)) {
                parent[at(qk)] = -2;
                continue;
            }
            parent[at(qk)] = cur;
            queue[at(tail++)] = qk;
        }
    }
    if (goal == Goal::Woodland && fallback_cur >= 0 && path) {
        for (int i = fallback_cur;; i = parent[at(i)]) {
            path->push_back(point(i));
            if (i == first) {
                break;
            }
        }
        std::reverse(path->begin(), path->end());
        return HuntStatus::Searching;
    }
    if (goal == Goal::Home || tail == 1) {
        return HuntStatus::Blocked;
    }
    return depleted ? HuntStatus::Depleted : HuntStatus::NoHabitat;
}
} // namespace

bool has_hunting_ground(const Island& isl, const TickContext& tc, std::int32_t x, std::int32_t y,
                        const BuildingType* bt, std::uint8_t rotation) {
    const LodgeBox box = box_of(x, y, bt, rotation);
    const HuntArea area{tc.types, tc.cfg, nullptr, 0u, radius_of(bt), false};
    const auto start = doorstep(isl, area, box);
    return start && route(isl, area, box, *start, Goal::SiteCheck, nullptr) == HuntStatus::Searching;
}

int hunting_site_percent(const Island& isl, const TypeRegistry& types, const SimConfig& cfg,
                         std::int32_t x, std::int32_t y, const BuildingType* bt,
                         std::uint8_t rotation) {
    const LodgeBox box = box_of(x, y, bt, rotation);
    const HuntArea area{types, cfg, nullptr, 0u, radius_of(bt), false};
    int slots = 0;
    if (const auto start = doorstep(isl, area, box)) {
        route(isl, area, box, *start, Goal::SiteCheck, nullptr, &slots);
    }
    return std::min(100, slots * 100 / static_cast<int>(kFullSiteSlots));
}

void tick_hunt(const TickContext& tc, SerialWorld& sw, Figure& fig, const Island& isl,
               const Building& lodge, const CityStock& stock) {
    const auto ticks = static_cast<std::uint16_t>(tc.t - fig.stamp);
    fig.stamp = static_cast<std::uint16_t>(tc.t);
    if (!ticks || !tc.hunting) {
        return;
    }
    const auto* row = tc.hunting->find(lodge.id);
    const BuildingType* bt = tc.types.find(lodge.type);
    const LodgeBox box = box_of(lodge.x, lodge.y, bt, lodge.rotation);
    const HuntArea area{tc.types, tc.cfg, tc.hunting, tc.tick, radius_of(bt), true};
    auto& tr = fig.transport;
    auto here = [&] { return TileXY{tile_of_q8(fig.pos.x), tile_of_q8(fig.pos.y)}; };
    auto pause = [&](HuntStatus status, std::uint32_t wait) {
        tr = {};
        tr.target = lodge.id;
        tr.wait = wait;
        sw.fx.hunt = HuntAction{lodge.id, status};
    };
    // Older saves have a wandering patrol but no lodge ledger. Discard its old waypoint and
    // start at the door, never grant goods for an old route or a move through a new obstacle.
    if (!row) {
        tr = {};
        tr.target = lodge.id;
        fig.cargo_88 = 0;
    }
    if (tr.wait > ticks) {
        tr.wait -= ticks;
        return;
    }
    tr.wait = 0;
    const auto mode = tc.hunting->products(lodge.id);
    const bool full = (!mode.food || !stock.free_88(kFood)) &&
                      (!mode.hides || !stock.free_88(kHides));
    if (!row || !hunt_walkable(isl, tc.types, tc.cfg, here().x, here().y)) {
        const auto start = doorstep(isl, area, box);
        fig.cargo_88 = 0;
        if (!start) {
            pause(HuntStatus::Blocked, 2000u);
            return;
        }
        fig.pos = FixedPos{start->x * 256 + 128, start->y * 256 + 128};
        tr = {};
        tr.target = lodge.id;
    }

    WalkRef walk{tr.route, tr.next, tr.along};
    if (tr.step == TransportStep::ToSource || tr.step == TransportStep::ToHome) {
        const auto* ft = tc.types.find_figure_type(fig.kind);
        const std::uint32_t speed = ft && ft->speed_q24
            ? std::max(8000u, (ft->speed_q24 * 3u) / 4u) : 20000u;
        // Check every waypoint this step can touch, including a large editor/fast-forward step.
        auto distance = static_cast<std::uint64_t>(ticks) * speed + tr.along;
        bool blocked = false;
        for (auto i = tr.next; i > 0 && i < tr.route.size(); ++i) {
            const auto p = tr.route[i];
            if (!hunt_walkable(isl, tc.types, tc.cfg, tile_of_q8(p.x), tile_of_q8(p.y))) {
                blocked = true;
                break;
            }
            const auto len = segment_length_q24(tr.route[i - 1], p);
            if (distance < len) {
                break;
            }
            distance -= len;
        }
        if (blocked) {
            pause(HuntStatus::Blocked, 500u);
            return;
        }
        const auto prev = fig.pos;
        const auto rest = walk_ticks(fig.pos, walk, ticks, speed);
        if (fig.pos != prev) {
            const auto dx = fig.pos.x - prev.x, dy = fig.pos.y - prev.y;
            fig.dir16 = std::abs(dx) >= std::abs(dy) ? (dx < 0 ? 0u : 8u) : (dy < 0 ? 12u : 4u);
        }
        if (!rest) {
            return;
        }
        if (tr.step == TransportStep::ToSource) {
            tr.step = TransportStep::Load;
            tr.wait = 1000u;
            sw.fx.hunt = HuntAction{lodge.id, HuntStatus::Hunting};
            return;
        }
        tr.step = TransportStep::Start;
    }

    const auto at = here();
    if (tr.step == TransportStep::Load) {
        // The trees may have been cleared or another lodge may have taken this spawn slot.
        const auto wood = habitat(isl, area, at, box);
        if (!full && wood.patch != kNoSlot && wood.available) {
            std::vector<TileXY> back;
            if (route(isl, area, box, at, Goal::Home, &back) != HuntStatus::Returning) {
                pause(HuntStatus::Blocked, 2000u);
                return;
            }
            // Authentic 120 s (60,000-tick) per-slot wildlife respawn.
            sw.fx.hunt = HuntAction{lodge.id, HuntStatus::Returning, wood.patch, kDeerRespawnTicks};
            fig.cargo_goods = mode.food ? kFood : kHides;
            fig.cargo_88 = kSharePerTrip;
            tr.step = TransportStep::ToHome;
            start_walk(fig.pos, back, walk);
            return;
        }
        tr.step = TransportStep::Start;
    }

    if (!box.on_perimeter(at)) {
        // Return empty after an unsuccessful attempt, or replan a blocked return without
        // duplicating the catch. Never deposit cargo remotely.
        std::vector<TileXY> back;
        if (route(isl, area, box, at, Goal::Home, &back) != HuntStatus::Returning) {
            pause(HuntStatus::Blocked, 2000u);
            return;
        }
        tr.step = TransportStep::ToHome;
        start_walk(fig.pos, back, walk);
        sw.fx.hunt = HuntAction{lodge.id, HuntStatus::Returning};
        return;
    }
    // Let a hunter already away return home. A paused lodge holds an in-flight catch at the
    // doorstep and starts no more trips. Product choices are applied when the catch is credited.
    if (!mode.food && !mode.hides) {
        pause(HuntStatus::Waiting, 1500u);
        return;
    }
    if (fig.cargo_88 && row) {
        const auto last = row->deliveries.front().tick;
        if (last && last <= tc.tick && tc.tick - last < kCycle) {
            tr.wait = static_cast<std::uint32_t>(kCycle - (tc.tick - last));
            return;
        }
        fig.cargo_88 = 0;
        const auto elapsed = tc.tick - row->departed;
        const auto rest = elapsed < kCycle ? static_cast<std::uint32_t>(kCycle - elapsed) : 0u;
        pause(HuntStatus::Waiting, rest);
        sw.fx.hunt->deliver = true;
        return;
    }
    if (full) {
        pause(HuntStatus::StorageFull, 1500u);
        return;
    }
    std::vector<TileXY> path;
    const auto result = route(isl, area, box, at, Goal::Woodland, &path);
    if (result != HuntStatus::Searching) {
        pause(result, 2500u);
        return;
    }
    tr.step = TransportStep::ToSource;
    start_walk(fig.pos, path, walk);
    sw.fx.hunt = HuntAction{lodge.id, HuntStatus::Searching};
}

void tick_fur_trapper_worker(const TickContext& tc, SerialWorld& sw, Figure& fig) {
    const auto ticks = static_cast<std::uint16_t>(tc.t - fig.stamp);
    fig.stamp = static_cast<std::uint16_t>(tc.t);
    if (!fig.home.valid()) {
        (void)sw.end_figure(fig, tc.t);
        return;
    }
    const Island* isl = sw.island(island_of(fig.home));
    const Building* lodge = isl != nullptr ? isl->find_building(fig.home) : nullptr;
    const BuildingType* bt = lodge != nullptr ? tc.types.find(lodge->type) : nullptr;
    const auto* fm = lodge != nullptr ? std::get_if<Farm>(&lodge->payload) : nullptr;
    if (isl == nullptr || lodge == nullptr || bt == nullptr || fm == nullptr ||
        bt->cls != RuntimeClass::FurTrapper || !fm->switched_on || fm->suspended) {
        (void)sw.end_figure(fig, tc.t);
        return;
    }
    if (!ticks) {
        return;
    }
    auto& tr = fig.transport;
    if (tr.wait > ticks) {
        tr.wait -= ticks;
        return;
    }
    tr.wait = 0u;

    const LodgeBox box = box_of(lodge->x, lodge->y, bt, lodge->rotation);
    const HuntArea area{tc.types, tc.cfg, nullptr, tc.tick, radius_of(bt), false};
    auto here = [&] { return TileXY{tile_of_q8(fig.pos.x), tile_of_q8(fig.pos.y)}; };
    if (box.inside(here().x, here().y) || !hunt_walkable(*isl, tc.types, tc.cfg, here().x, here().y)) {
        const auto start = doorstep(*isl, area, box);
        if (!start) {
            (void)sw.end_figure(fig, tc.t);
            return;
        }
        fig.pos = FixedPos{start->x * 256 + 128, start->y * 256 + 128};
    }

    WalkRef walk{tr.route, tr.next, tr.along};
    if (tr.step == TransportStep::ToSource || tr.step == TransportStep::ToHome) {
        const auto* ft = tc.types.find_figure_type(fig.kind);
        const std::uint32_t speed =
            (ft != nullptr && ft->speed_q24 > 0u) ? std::max(8000u, (ft->speed_q24 * 3u) / 4u) : 20000u;
        const FixedPos prev = fig.pos;
        const auto rest = walk_ticks(fig.pos, walk, ticks, speed);
        if (fig.pos != prev) {
            const std::int32_t dx = fig.pos.x - prev.x;
            const std::int32_t dy = fig.pos.y - prev.y;
            fig.dir16 = std::abs(dx) >= std::abs(dy) ? (dx < 0 ? 0u : 8u) : (dy < 0 ? 12u : 4u);
        }
        if (!rest) {
            return;
        }
        if (tr.step == TransportStep::ToSource) {
            tr.step = TransportStep::Load;
            tr.wait = 1000u;
            return;
        }
        tr.step = TransportStep::Done;
    }

    const TileXY at = here();
    if (tr.step == TransportStep::Load) {
        const auto wood = habitat(*isl, area, at, box);
        if (wood.patch != kNoSlot) {
            // Deliver 0.5 t (128) raw pelts per 30 s total cycle (25 s away + 5 s processing)
            // -> 256 raw/min -> ~1.00 t/min PELZE matching Anlagen.addon dr0 = 1.00.
            fig.cargo_goods = !bt->input_goods.empty() ? bt->input_goods[0] : GoodsId{138u};
            fig.cargo_88 = 128u;
        }
        std::vector<TileXY> back;
        if (route(*isl, area, box, at, Goal::Home, &back) != HuntStatus::Returning) {
            (void)sw.end_figure(fig, tc.t);
            return;
        }
        tr.step = TransportStep::ToHome;
        start_walk(fig.pos, back, walk);
        return;
    }

    if (tr.step == TransportStep::Done) {
        if (fig.cargo_88 > 0u) {
            const std::uint32_t age = static_cast<std::uint32_t>(tc.t - fig.born);
            const std::uint32_t min_away = 12500u; // 25 s away + ~5 s processing = 30 s cycle
            if (age < min_away) {
                tr.wait = min_away - age;
                return;
            }
            const std::uint32_t cap =
                (bt->has_prod && !bt->prod.capacity.empty() && bt->prod.capacity[0] > 0u)
                    ? bt->prod.capacity[0]
                    : (5u * kTon);
            if (fm->raw < cap) {
                const std::uint32_t deliver = std::min<std::uint32_t>(cap - fm->raw, fig.cargo_88);
                sw.fx.store_deltas.push_back(
                    StoreDelta{lodge->id, StoreDelta::Store::Input, 0u, std::int64_t{deliver}});
            }
            fig.cargo_88 = 0u;
        }
        (void)sw.end_figure(fig, tc.t);
        return;
    }

    // Start: route out to a forest patch within bt->action_radius (12 tiles for 824).
    std::vector<TileXY> path;
    const std::uint32_t skip = static_cast<std::uint32_t>(fig.id.v % 3u);
    if (route(*isl, area, box, at, Goal::Woodland, &path, nullptr, skip) != HuntStatus::Searching) {
        (void)sw.end_figure(fig, tc.t);
        return;
    }
    tr.step = TransportStep::ToSource;
    start_walk(fig.pos, path, walk);
}
} // namespace anno::sim
