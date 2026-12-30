#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <tuple>
#include <utility>
#include <vector>

#include <anno/sim/building.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/figure.hpp>
#include <anno/sim/island.hpp>
#include <anno/sim/production.hpp>
#include <anno/sim/production_ext.hpp>
#include <anno/sim/route_world.hpp>
#include <anno/sim/tick.hpp>
#include <anno/sim/transport.hpp>
#include <anno/sim/types.hpp>

namespace anno::sim {
namespace {

enum : std::uint32_t {
    kWhaleCycleTicks = 7500u,         // 15 s per trip (4 trips/min)
    kWhaleWindowTicks = 30000u,       // 60 s rolling rate window
    kWhaleLoadTicks = 1500u,          // 3 s harpooning on whaling grounds
    kWhaleDefaultNominal88 = 512u,    // 2.00 t/min fallback when PROD3 display_rate0 is 0
    kWhaleMaxCatch88 = 1024u,         // sanity bound for save validation (4 t per trip)
    kWhaleSearchMaxRadius = 24u,      // bounded BFS radius (49x49 cells)
    kCannonCycleTicks = 15000u,       // 30 s per siege engine (2/min = 1.0/min per line)
    kCannonWindowTicks = 30000u,      // 60 s rolling window
    kCannonNominalPerMin = 2u,        // 2 engines/min = 100%
    kCannonMaxPerStep = 4u,           // validation cap per delivery
};

auto whaler_key(const WhalerEntry& e) { return e.whaler; }
auto cannon_bldg_key(const CannonworksEntry& e) { return e.building; }
auto siege_stock_key(const SiegeStockEntry& s) {
    return std::tuple{s.city.island.v, s.city.city.v, s.goods};
}

bool valid_world_tile(std::int32_t x, std::int32_t y, std::int32_t w, std::int32_t h) {
    return x >= 0 && y >= 0 && x < w && y < h;
}

bool open_water_3x3(const WorldTileSource& wts, std::int32_t x, std::int32_t y, std::int32_t w,
                    std::int32_t h) {
    for (std::int32_t dy = -1; dy <= 1; ++dy) {
        for (std::int32_t dx = -1; dx <= 1; ++dx) {
            if (!valid_world_tile(x + dx, y + dy, w, h) || !wts.tile_is_water(x + dx, y + dy)) {
                return false;
            }
        }
    }
    return true;
}

bool open_water_4(const WorldTileSource& wts, std::int32_t x, std::int32_t y, std::int32_t w,
                  std::int32_t h) {
    static const std::array<TileXY, 4> kDirs{{{0, -1}, {1, 0}, {0, 1}, {-1, 0}}};
    for (const auto d : kDirs) {
        if (!valid_world_tile(x + d.x, y + d.y, w, h) || !wts.tile_is_water(x + d.x, y + d.y)) {
            return false;
        }
    }
    return true;
}

std::optional<TileXY> find_whaler_dock(const WorldTileSource& wts, std::int32_t world_w,
                                       std::int32_t world_h, const BuildingType& bt,
                                       std::int32_t bx, std::int32_t by, std::uint8_t rot) {
    const auto [fw, fh] = footprint(bt, rot);
    const std::int32_t x0 = bx;
    const std::int32_t y0 = by;
    const std::int32_t x1 = bx + static_cast<std::int32_t>(fw) - 1;
    const std::int32_t y1 = by + static_cast<std::int32_t>(fh) - 1;
    for (std::int32_t ring = 1; ring <= 2; ++ring) {
        for (std::int32_t wy = y0 - ring; wy <= y1 + ring; ++wy) {
            for (std::int32_t wx = x0 - ring; wx <= x1 + ring; ++wx) {
                if (wx >= x0 && wx <= x1 && wy >= y0 && wy <= y1) {
                    continue;
                }
                if (std::abs(wx - std::clamp(wx, x0, x1)) != ring &&
                    std::abs(wy - std::clamp(wy, y0, y1)) != ring) {
                    continue;
                }
                if (valid_world_tile(wx, wy, world_w, world_h) && wts.tile_is_water(wx, wy)) {
                    return TileXY{wx, wy};
                }
            }
        }
    }
    return std::nullopt;
}

enum class SeaGoal : std::uint8_t { WhalingGround, Dock };

bool route_whaler_sea(const WorldTileSource& wts, std::int32_t world_w, std::int32_t world_h,
                      TileXY dock, TileXY from, std::int32_t radius, SeaGoal goal,
                      std::uint64_t variant_seed, std::vector<TileXY>* path) {
    const std::int32_t rad = std::clamp<std::int32_t>(radius, 6, kWhaleSearchMaxRadius);
    const std::int32_t width = 2 * rad + 1;
    const std::int32_t cells = width * width;
    const TileXY origin{dock.x - rad, dock.y - rad};
    auto inside = [&](TileXY p) {
        if (!valid_world_tile(p.x, p.y, world_w, world_h)) {
            return false;
        }
        const std::int32_t dx = p.x - dock.x;
        const std::int32_t dy = p.y - dock.y;
        return std::abs(dx) <= rad && std::abs(dy) <= rad && dx * dx + dy * dy <= rad * rad;
    };
    auto key = [&](TileXY p) { return (p.y - origin.y) * width + (p.x - origin.x); };
    auto point = [&](std::int32_t i) { return TileXY{origin.x + i % width, origin.y + i / width}; };
    if (!inside(from) || !wts.tile_is_water(from.x, from.y)) {
        return false;
    }
    std::vector<std::int32_t> parent(static_cast<std::size_t>(cells), -1);
    std::vector<std::int32_t> queue;
    queue.reserve(static_cast<std::size_t>(cells));
    const std::int32_t first = key(from);
    parent[static_cast<std::size_t>(first)] = first;
    queue.push_back(first);

    std::vector<std::int32_t> deep_candidates;
    std::vector<std::int32_t> shallow_candidates;
    std::int32_t goal_idx = -1;

    static const std::array<TileXY, 4> kDirs{{{0, -1}, {1, 0}, {0, 1}, {-1, 0}}};
    for (std::size_t head = 0; head < queue.size(); ++head) {
        const std::int32_t cur = queue[head];
        const TileXY p = point(cur);
        if (goal == SeaGoal::Dock) {
            if (std::max(std::abs(p.x - dock.x), std::abs(p.y - dock.y)) <= 1) {
                goal_idx = cur;
                break;
            }
        } else {
            const std::int32_t cheb = std::max(std::abs(p.x - dock.x), std::abs(p.y - dock.y));
            if (cheb >= 8 && cheb <= 14 && open_water_3x3(wts, p.x, p.y, world_w, world_h)) {
                deep_candidates.push_back(cur);
                if (deep_candidates.size() >= 16u) {
                    break;
                }
            } else if (cheb >= 4 && open_water_4(wts, p.x, p.y, world_w, world_h)) {
                if (shallow_candidates.size() < 16u) {
                    shallow_candidates.push_back(cur);
                }
            }
        }
        for (const auto d : kDirs) {
            const TileXY q{p.x + d.x, p.y + d.y};
            if (!inside(q)) {
                continue;
            }
            const std::size_t qk = static_cast<std::size_t>(key(q));
            if (parent[qk] != -1) {
                continue;
            }
            if (!wts.tile_is_water(q.x, q.y)) {
                parent[qk] = -2;
                continue;
            }
            parent[qk] = cur;
            queue.push_back(static_cast<std::int32_t>(qk));
        }
    }
    if (goal == SeaGoal::WhalingGround) {
        const auto& pool = !deep_candidates.empty() ? deep_candidates : shallow_candidates;
        if (pool.empty()) {
            return false;
        }
        goal_idx = pool[static_cast<std::size_t>(variant_seed % pool.size())];
    }
    if (goal_idx < 0) {
        return false;
    }
    if (path != nullptr) {
        path->clear();
        for (std::int32_t i = goal_idx;; i = parent[static_cast<std::size_t>(i)]) {
            path->push_back(point(i));
            if (i == first) {
                break;
            }
        }
        std::reverse(path->begin(), path->end());
    }
    return true;
}

} // namespace

// ---- WhalingState ----------------------------------------------------------------------

const WhalerEntry* WhalingState::find(BuildingId whaler) const {
    const auto it = std::ranges::lower_bound(entries, whaler, {}, whaler_key);
    return it != entries.end() && it->whaler == whaler ? &*it : nullptr;
}

WhalerReport WhalingState::report(BuildingId whaler, std::uint64_t now,
                                  std::uint32_t nominal_tpm_88, bool active) const {
    WhalerReport r;
    r.active = active;
    if (!active) {
        r.status = WhalerStatus::Paused;
        return r;
    }
    const std::uint32_t nominal = nominal_tpm_88 > 0u ? nominal_tpm_88 : kWhaleDefaultNominal88;
    if (const auto* row = find(whaler)) {
        r.status = row->status;
        r.mature = now >= row->first_tick && now - row->first_tick >= kWhaleWindowTicks;
        std::uint64_t sum = 0;
        for (const auto& d : row->deliveries) {
            if (d.tick != 0u && d.tick <= now && now - d.tick < kWhaleWindowTicks) {
                sum += d.blubber_88;
            }
        }
        r.blubber_88 = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(sum, std::numeric_limits<std::uint32_t>::max()));
        r.pct = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(100u, (sum * 100u + nominal / 2u) / nominal));
    }
    return r;
}

void WhalingState::apply(const WhalerAction& action, std::uint64_t tick, CityStock& stock) {
    auto it = std::ranges::lower_bound(entries, action.whaler, {}, whaler_key);
    if (it == entries.end() || it->whaler != action.whaler) {
        WhalerEntry fresh;
        fresh.whaler = action.whaler;
        fresh.first_tick = tick;
        it = entries.insert(it, fresh);
    }
    it->status = action.status;
    if (action.status == WhalerStatus::Sailing) {
        it->departed = tick;
    }
    if (!action.deliver || action.output_good == 0u || action.amount_88 == 0u) {
        return;
    }
    const std::uint64_t room = stock.free_88(action.output_good);
    const std::uint32_t take = static_cast<std::uint32_t>(std::min<std::uint64_t>(room, action.amount_88));
    if (take > 0u && stock.credit(action.output_good, take)) {
        auto& hist = it->deliveries;
        std::move_backward(hist.begin(), hist.end() - 1, hist.end());
        hist.front() = WhalerDelivery{tick, take};
    } else {
        it->status = WhalerStatus::StorageFull;
    }
}

std::string WhalingState::validate() const {
    BuildingId previous;
    for (const auto& e : entries) {
        if (!e.whaler.valid() || !serial_of(e.whaler) ||
            (previous.valid() && previous >= e.whaler) || e.status > WhalerStatus::Paused ||
            (e.departed != 0u && e.departed < e.first_tick)) {
            return "invalid or unordered whaling entry";
        }
        previous = e.whaler;
        const WhalerDelivery* newer = nullptr;
        for (const auto& d : e.deliveries) {
            if (d.blubber_88 > kWhaleMaxCatch88 || ((d.tick == 0u) != (d.blubber_88 == 0u)) ||
                (d.tick != 0u &&
                 (d.tick < e.first_tick ||
                  (newer != nullptr && (newer->tick <= d.tick ||
                                        newer->tick - d.tick < kWhaleCycleTicks))))) {
                return "invalid whaling delivery";
            }
            newer = &d;
        }
    }
    return {};
}

bool has_whaling_water(const std::vector<const Island*>& islands, const TypeRegistry& types,
                       std::int32_t world_w, std::int32_t world_h, bool hygiene,
                       const BuildingType& bt, std::int32_t x, std::int32_t y,
                       std::uint8_t rotation) {
    const WorldTileSource wts(islands, types, world_w, world_h,
                              ship_route_terrain_options(hygiene));
    const auto dock = find_whaler_dock(wts, world_w, world_h, bt, x, y, rotation);
    if (!dock) {
        return false;
    }
    const std::int32_t rad = bt.action_radius > 0u ? static_cast<std::int32_t>(bt.action_radius) : 16;
    return route_whaler_sea(wts, world_w, world_h, *dock, *dock, rad, SeaGoal::WhalingGround, 0u,
                            nullptr);
}

void tick_whaler_boat(const TickContext& tc, SerialWorld& sw, Figure& fig) {
    const auto ticks = static_cast<std::uint16_t>(tc.t - fig.stamp);
    fig.stamp = static_cast<std::uint16_t>(tc.t);
    auto& tr = fig.transport;
    if (!tr.target.valid()) {
        (void)sw.end_figure(fig, tc.t);
        return;
    }
    const Island* isl = sw.island(island_of(tr.target));
    if (isl == nullptr) {
        (void)sw.end_figure(fig, tc.t);
        return;
    }
    const Building* b = isl->find_building(tr.target);
    const auto bit = isl->cache.by_id.find(tr.target);
    const City* city = bit != isl->cache.by_id.end() ? sw.city(bit->second.city) : nullptr;
    const BuildingType* bt = b != nullptr ? tc.types.find(b->type) : nullptr;
    const auto* inert = b != nullptr ? std::get_if<Inert>(&b->payload) : nullptr;
    if (b == nullptr || city == nullptr || bt == nullptr || inert == nullptr ||
        bt->cls != RuntimeClass::Whaler || city->owner != fig.owner) {
        (void)sw.end_figure(fig, tc.t);
        return;
    }
    if (!ticks || tc.whaling == nullptr) {
        return;
    }

    const GoodsId out_good = !bt->output_goods.empty() ? bt->output_goods[0] : GoodsId{22u};
    const std::uint32_t nom_tpm =
        bt->has_prod ? production_nominal_rate_88(bt->prod, 0u) : kWhaleDefaultNominal88;
    const std::uint32_t catch_88 =
        std::clamp<std::uint32_t>((nom_tpm > 0u ? nom_tpm : kWhaleDefaultNominal88) / 4u, 32u,
                                  kWhaleMaxCatch88);
    const bool active = inert->financial_active.value_or(true);
    const WhalerEntry* row = tc.whaling->find(b->id);

    auto pause = [&](WhalerStatus st, std::uint32_t wait) {
        tr = {};
        tr.target = b->id;
        tr.wait = wait;
        sw.fx.whaler = WhalerAction{b->id, st, out_good, 0u, false};
    };

    if (tr.wait > ticks) {
        tr.wait -= ticks;
        return;
    }
    tr.wait = 0u;

    if (tc.rules.forestry_claim_hygiene && isl->climate > 2u) {
        fig.cargo_88 = 0u;
        pause(WhalerStatus::NoWater, 5000u);
        return;
    }

    const std::int32_t world_w = static_cast<std::int32_t>(tc.settings.world_width);
    const std::int32_t world_h = static_cast<std::int32_t>(tc.settings.world_height);
    std::vector<const Island*> isls;
    isls.reserve(tc.islands.count());
    for (std::uint32_t i = 0; i < tc.islands.count(); ++i) {
        isls.push_back(sw.island(IslandId{i}));
    }
    const WorldTileSource wts(isls, tc.types, world_w, world_h,
                              ship_route_terrain_options(tc.rules.forestry_claim_hygiene));
    const auto dock = find_whaler_dock(wts, world_w, world_h, *bt, b->x, b->y, b->rotation);
    if (!dock) {
        fig.cargo_88 = 0u;
        pause(WhalerStatus::NoWater, 2500u);
        return;
    }

    auto here = [&] { return TileXY{tile_of_q8(fig.pos.x), tile_of_q8(fig.pos.y)}; };
    if (!valid_world_tile(here().x, here().y, world_w, world_h) ||
        !wts.tile_is_water(here().x, here().y)) {
        fig.pos = FixedPos{dock->x * 256 + 128, dock->y * 256 + 128};
        tr = {};
        tr.target = b->id;
    }

    const std::int32_t rad =
        bt->action_radius > 0u ? static_cast<std::int32_t>(bt->action_radius) : 16;
    WalkRef walk{tr.route, tr.next, tr.along};
    if (tr.step == TransportStep::ToSource || tr.step == TransportStep::ToHome) {
        const auto* ft = tc.types.find_figure_type(fig.kind);
        const std::uint32_t speed =
            (ft != nullptr && ft->speed_q24 > 0u) ? ft->speed_q24 : 80000u;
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
            tr.wait = kWhaleLoadTicks;
            sw.fx.whaler = WhalerAction{b->id, WhalerStatus::Whaling, out_good, 0u, false};
            return;
        }
        tr.step = TransportStep::Start;
    }

    const TileXY at = here();
    if (tr.step == TransportStep::Load) {
        std::vector<TileXY> back;
        if (!route_whaler_sea(wts, world_w, world_h, *dock, at, rad, SeaGoal::Dock, 0u, &back)) {
            fig.pos = FixedPos{dock->x * 256 + 128, dock->y * 256 + 128};
            fig.cargo_88 = 0u;
            pause(WhalerStatus::NoWater, 2500u);
            return;
        }
        fig.cargo_goods = out_good;
        fig.cargo_88 = catch_88;
        tr.step = TransportStep::ToHome;
        start_walk(fig.pos, back, walk);
        sw.fx.whaler = WhalerAction{b->id, WhalerStatus::Returning, out_good, 0u, false};
        return;
    }

    const bool at_dock = std::max(std::abs(at.x - dock->x), std::abs(at.y - dock->y)) <= 1;
    if (!at_dock) {
        std::vector<TileXY> back;
        if (!route_whaler_sea(wts, world_w, world_h, *dock, at, rad, SeaGoal::Dock, 0u, &back)) {
            fig.pos = FixedPos{dock->x * 256 + 128, dock->y * 256 + 128};
            fig.cargo_88 = 0u;
            pause(WhalerStatus::NoWater, 2500u);
            return;
        }
        tr.step = TransportStep::ToHome;
        start_walk(fig.pos, back, walk);
        sw.fx.whaler = WhalerAction{b->id, WhalerStatus::Returning, out_good, 0u, false};
        return;
    }

    if (!active) {
        pause(WhalerStatus::Paused, 1500u);
        return;
    }

    if (fig.cargo_88 > 0u) {
        if (row != nullptr) {
            const std::uint64_t last = row->deliveries.front().tick;
            if (last != 0u && last <= tc.tick && tc.tick - last < kWhaleCycleTicks) {
                tr.wait = static_cast<std::uint32_t>(kWhaleCycleTicks - (tc.tick - last));
                return;
            }
        }
        const std::uint32_t deliver_88 = fig.cargo_88;
        fig.cargo_88 = 0u;
        const std::uint64_t elapsed = (row != nullptr && tc.tick >= row->departed)
                                          ? (tc.tick - row->departed)
                                          : static_cast<std::uint64_t>(kWhaleCycleTicks);
        const std::uint32_t rest =
            elapsed < kWhaleCycleTicks ? static_cast<std::uint32_t>(kWhaleCycleTicks - elapsed) : 0u;
        pause(WhalerStatus::Waiting, rest);
        sw.fx.whaler->amount_88 = deliver_88;
        sw.fx.whaler->deliver = true;
        return;
    }

    if (city->stock.free_88(out_good) == 0u) {
        pause(WhalerStatus::StorageFull, 1500u);
        return;
    }

    std::vector<TileXY> path;
    const std::uint64_t seed = b->id.v + (tc.tick / kWhaleCycleTicks);
    if (!route_whaler_sea(wts, world_w, world_h, *dock, at, rad, SeaGoal::WhalingGround, seed,
                          &path)) {
        pause(WhalerStatus::NoWater, 2500u);
        return;
    }
    tr.step = TransportStep::ToSource;
    start_walk(fig.pos, path, walk);
    sw.fx.whaler = WhalerAction{b->id, WhalerStatus::Sailing, out_good, 0u, false};
}

// ---- SiegeArsenalState & Cannonworks ---------------------------------------------------

std::uint32_t SiegeArsenalState::stock_of(CityRef city, GoodsId goods) const {
    const SiegeStockEntry probe{city, goods, 0u};
    const auto it = std::ranges::lower_bound(stocks, siege_stock_key(probe), {}, siege_stock_key);
    return it != stocks.end() && siege_stock_key(*it) == siege_stock_key(probe) ? it->count : 0u;
}

bool SiegeArsenalState::consume(CityRef city, GoodsId goods, std::uint32_t n) {
    if (n == 0u) {
        return true;
    }
    const SiegeStockEntry probe{city, goods, 0u};
    const auto it = std::ranges::lower_bound(stocks, siege_stock_key(probe), {}, siege_stock_key);
    if (it == stocks.end() || siege_stock_key(*it) != siege_stock_key(probe) || it->count < n) {
        return false;
    }
    it->count -= n;
    if (it->count == 0u) {
        stocks.erase(it);
    }
    return true;
}

const CannonworksEntry* SiegeArsenalState::find_building(BuildingId id) const {
    const auto it = std::ranges::lower_bound(buildings, id, {}, cannon_bldg_key);
    return it != buildings.end() && it->building == id ? &*it : nullptr;
}

CannonworksReport SiegeArsenalState::report(BuildingId id, std::uint64_t now, bool active) const {
    CannonworksReport r;
    r.active = active;
    if (!active) {
        r.status = CannonworksStatus::Paused;
        return r;
    }
    if (const auto* row = find_building(id)) {
        r.status = row->status;
        std::uint64_t sum = 0;
        for (const auto& d : row->deliveries) {
            if (d.tick != 0u && d.tick <= now && now - d.tick < kCannonWindowTicks) {
                sum += d.count;
            }
        }
        r.crafted_60s = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(sum, std::numeric_limits<std::uint32_t>::max()));
        r.pct = static_cast<std::uint32_t>(std::min<std::uint64_t>(
            100u, (sum * 100u + kCannonNominalPerMin / 2u) / kCannonNominalPerMin));
    }
    return r;
}

void SiegeArsenalState::apply(const CannonworksAction& action, std::uint64_t tick) {
    auto it = std::ranges::lower_bound(buildings, action.building, {}, cannon_bldg_key);
    if (it == buildings.end() || it->building != action.building) {
        CannonworksEntry fresh;
        fresh.building = action.building;
        fresh.first_tick = tick;
        it = buildings.insert(it, fresh);
    }
    it->status = action.status;
    if (action.crafted_good == 0u || action.crafted_count == 0u) {
        return;
    }
    const SiegeStockEntry probe{action.city, action.crafted_good, 0u};
    auto sit = std::ranges::lower_bound(stocks, siege_stock_key(probe), {}, siege_stock_key);
    const std::uint32_t cap = std::max<std::uint32_t>(1u, action.max_store);
    const std::uint32_t cur =
        (sit != stocks.end() && siege_stock_key(*sit) == siege_stock_key(probe)) ? sit->count : 0u;
    const std::uint32_t add = cur < cap ? std::min<std::uint32_t>(cap - cur, action.crafted_count) : 0u;
    if (add == 0u) {
        it->status = CannonworksStatus::StorageFull;
        return;
    }
    if (sit != stocks.end() && siege_stock_key(*sit) == siege_stock_key(probe)) {
        sit->count += add;
    } else {
        stocks.insert(sit, SiegeStockEntry{action.city, action.crafted_good, add});
    }
    auto& hist = it->deliveries;
    std::move_backward(hist.begin(), hist.end() - 1, hist.end());
    hist.front() = CannonworksDelivery{tick, action.crafted_good, add};
}

std::string SiegeArsenalState::validate() const {
    const SiegeStockEntry* prev_s = nullptr;
    for (const auto& s : stocks) {
        if (!s.city.island.valid() || s.goods == 0u || s.count == 0u ||
            (prev_s != nullptr && siege_stock_key(*prev_s) >= siege_stock_key(s))) {
            return "invalid or unordered siege arsenal stock";
        }
        prev_s = &s;
    }
    BuildingId prev_b;
    for (const auto& b : buildings) {
        if (!b.building.valid() || !serial_of(b.building) ||
            (prev_b.valid() && prev_b >= b.building) || b.status > CannonworksStatus::Paused) {
            return "invalid or unordered cannonworks entry";
        }
        prev_b = b.building;
        const CannonworksDelivery* newer = nullptr;
        for (const auto& d : b.deliveries) {
            const bool empty_slot = (d.tick == 0u && d.count == 0u && d.goods == 0u);
            const bool valid_slot = (d.tick != 0u && d.count != 0u && d.goods != 0u);
            if (d.count > kCannonMaxPerStep || (!empty_slot && !valid_slot) ||
                (d.tick != 0u &&
                 (d.tick < b.first_tick ||
                  (newer != nullptr && (newer->tick <= d.tick ||
                                        newer->tick - d.tick < kCannonCycleTicks))))) {
                return "invalid cannonworks delivery";
            }
            newer = &d;
        }
    }
    return {};
}

std::uint32_t siege_research_id(const TypeRegistry& types, GoodsId goods) {
    if (const auto* g = types.goods(goods); g != nullptr && g->forsch != 0u) {
        return g->forsch;
    }
    if (const auto* g = types.goods(goods); g != nullptr) {
        if (g->name == "KATAPULT") return 2u;
        if (g->name == "BELAGERTURM") return 5u;
        if (g->name == "KANONE") return 21u;
        if (g->name == "MOERSER") return 24u;
    }
    return 0u;
}

void tick_cannonworks_building(const TickContext& tc, const Island& island, City& city,
                               const Building& b, const BuildingType& bt, Effects& fx) {
    const CityRef cref{island.index, city.number};
    const auto* inert = std::get_if<Inert>(&b.payload);
    const bool active = inert == nullptr || inert->financial_active.value_or(true);
    const std::uint32_t max_store =
        (bt.has_prod && !bt.prod.capacity.empty() && bt.prod.capacity[0] >= kTon)
            ? (bt.prod.capacity[0] / kTon)
            : 5u;

    if (!active) {
        fx.cannonworks.push_back(
            CannonworksAction{b.id, cref, CannonworksStatus::Paused, 0u, 0u, max_store});
        return;
    }
    if (!tc.players.present(city.owner) || bt.output_goods.empty()) {
        fx.cannonworks.push_back(
            CannonworksAction{b.id, cref, CannonworksStatus::Idle, 0u, 0u, max_store});
        return;
    }

    // Check researched outputs from Anlagen WARE, picking the researched output with lowest stock.
    GoodsId best_out = 0u;
    std::uint32_t best_stock = std::numeric_limits<std::uint32_t>::max();
    bool any_researched = false;
    for (const GoodsId og : bt.output_goods) {
        if (og == 0u) {
            continue;
        }
        const std::uint32_t req = siege_research_id(tc.types, og);
        if (req != 0u && !tc.players.researched(city.owner, req)) {
            continue;
        }
        any_researched = true;
        const std::uint32_t cur =
            tc.siege_arsenal != nullptr ? tc.siege_arsenal->stock_of(cref, og) : 0u;
        // Also count pending creations queued earlier in this same city pass.
        std::uint32_t pending = 0u;
        for (const auto& act : fx.cannonworks) {
            if (act.city == cref && act.crafted_good == og) {
                pending += act.crafted_count;
            }
        }
        if (cur + pending < max_store && cur + pending < best_stock) {
            best_stock = cur + pending;
            best_out = og;
        }
    }
    if (!any_researched) {
        fx.cannonworks.push_back(
            CannonworksAction{b.id, cref, CannonworksStatus::NoResearch, 0u, 0u, max_store});
        return;
    }
    if (best_out == 0u) {
        fx.cannonworks.push_back(
            CannonworksAction{b.id, cref, CannonworksStatus::StorageFull, 0u, 0u, max_store});
        return;
    }

    // Check inputs (1 t of every ROHSTOFF good in Anlagen.addon).
    for (const GoodsId ig : bt.input_goods) {
        if (ig == 0u || ig >= city.stock.stock.size() || city.stock.stock[ig] < kTon) {
            fx.cannonworks.push_back(
                CannonworksAction{b.id, cref, CannonworksStatus::MissingInput, 0u, 0u, max_store});
            return;
        }
    }

    // Pace to kCannonCycleTicks (30 s = 2 engines/min = 100%).
    const CannonworksEntry* row =
        tc.siege_arsenal != nullptr ? tc.siege_arsenal->find_building(b.id) : nullptr;
    if (row != nullptr && row->deliveries.front().tick != 0u &&
        tc.tick >= row->deliveries.front().tick &&
        tc.tick - row->deliveries.front().tick < kCannonCycleTicks) {
        fx.cannonworks.push_back(
            CannonworksAction{b.id, cref, CannonworksStatus::Working, 0u, 0u, max_store});
        return;
    }

    for (const GoodsId ig : bt.input_goods) {
        if (ig != 0u && ig < city.stock.stock.size()) {
            city.stock.stock[ig] -= kTon;
        }
    }
    fx.cannonworks.push_back(
        CannonworksAction{b.id, cref, CannonworksStatus::Working, best_out, 1u, max_store});
}

// ---- Active Building Fires (Islands tag 7) ---------------------------------------------

const BuildingFire* FireState::find(BuildingId building) const {
    if (!building.valid()) {
        return nullptr;
    }
    const auto it = std::lower_bound(
        fires.begin(), fires.end(), building,
        [](const BuildingFire& f, BuildingId id) { return f.building < id; });
    return (it != fires.end() && it->building == building) ? &*it : nullptr;
}

bool FireState::ignite(BuildingId building, std::uint64_t tick, std::uint16_t intensity) {
    if (!building.valid() || serial_of(building) == 0u || intensity == 0u) {
        return false;
    }
    const std::uint16_t clamped = std::min<std::uint16_t>(intensity, 255u);
    const auto it = std::lower_bound(
        fires.begin(), fires.end(), building,
        [](const BuildingFire& f, BuildingId id) { return f.building < id; });
    if (it != fires.end() && it->building == building) {
        return false;
    }
    fires.insert(it, BuildingFire{building, tick, tick, clamped});
    return true;
}

bool FireState::extinguish(BuildingId building) {
    if (!building.valid()) {
        return false;
    }
    const auto it = std::lower_bound(
        fires.begin(), fires.end(), building,
        [](const BuildingFire& f, BuildingId id) { return f.building < id; });
    if (it == fires.end() || it->building != building) {
        return false;
    }
    fires.erase(it);
    return true;
}

void FireState::apply(const FireAction& action, std::uint64_t tick) {
    if (!action.building.valid() || serial_of(action.building) == 0u) {
        return;
    }
    if (action.kind == FireAction::Kind::Ignite) {
        (void)ignite(action.building, tick, action.intensity > 0u ? action.intensity : 100u);
        return;
    }
    if (action.kind == FireAction::Kind::Extinguish || action.intensity == 0u) {
        (void)extinguish(action.building);
        return;
    }
    const auto it = std::lower_bound(
        fires.begin(), fires.end(), action.building,
        [](const BuildingFire& f, BuildingId id) { return f.building < id; });
    if (it != fires.end() && it->building == action.building) {
        it->last_tick = tick;
        it->intensity = std::min<std::uint16_t>(action.intensity, 255u);
    }
}

std::string FireState::validate() const {
    const BuildingFire* prev = nullptr;
    for (const BuildingFire& f : fires) {
        if (!f.building.valid() || serial_of(f.building) == 0u || f.intensity == 0u ||
            f.intensity > 255u || f.last_tick < f.started_tick ||
            (prev != nullptr && !(prev->building < f.building))) {
            return "invalid or unordered active fire entry";
        }
        prev = &f;
    }
    return {};
}

} // namespace anno::sim
