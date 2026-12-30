// The improved mode's maintenance of a computer player's city (AI-ECO-6): before each city build
// turn, one row of the island is looked over and what serves nothing is cleared. Part of the
// computer-player engine (ai_engine.cpp); ai_internal.hpp holds what the parts share. The mode as
// in the original never comes here.
#include <algorithm>

#include <anno/sim/hunting.hpp>
#include <anno/sim/placement.hpp>
#include <anno/sim/transport.hpp>

#include "ai_internal.hpp"

namespace anno::sim::ai_detail {

namespace {

/// One output line as seen by its owner. The blocked flag and status are shared by both
/// lines at a small farm, so confirm the condition against this line's own buffers.
struct LineState {
    bool enabled = true;
    bool out_of_input = false;
    bool idle = false;
    bool pickup_pending = false;
    std::uint32_t output = 0;
};

std::uint32_t amount_at(const auto& amounts, std::size_t line) {
    return line < amounts.size() ? amounts[line] : 0u;
}

LineState line_state(const Payload& payload, const BuildingType& bt, std::size_t line) {
    LineState state;
    const auto missing = [&](std::uint32_t raw, std::size_t input) {
        // The production step only starts when at least half the required input is present.
        const auto need = amount_at(bt.prod.input_per_step, input);
        return raw < (need >> 1u) + (need & 1u);
    };
    const auto read_workshop = [&](const auto& w) {
        state.output = amount_at(w.out, line);
        state.pickup_pending = amount_at(w.reserved, line) != 0u;
        state.idle = amount_at(w.activity, line) == 0u;
        if (w.blocked && state.idle) {
            for (std::size_t j = 0; j < w.in.size(); ++j) {
                if (missing(w.in[j], j)) {
                    state.out_of_input = true;
                    break;
                }
            }
        }
    };
    if (const auto* f = std::get_if<Farm>(&payload)) {
        state.enabled = f->switched_on && !f->suspended;
        state.output = f->out;
        state.pickup_pending = f->reserved != 0u;
        state.idle = f->activity == 0u;
        state.out_of_input = f->blocked && state.idle && missing(f->raw, 0u);
    } else if (const auto* sf = std::get_if<SmallFarm>(&payload)) {
        state.enabled = !sf->suspended && line < sf->line_on.size() && sf->line_on[line];
        state.output = amount_at(sf->out, line);
        state.pickup_pending = amount_at(sf->reserved, line) != 0u;
        state.idle = amount_at(sf->activity, line) == 0u;
        state.out_of_input = sf->blocked && state.idle && missing(amount_at(sf->raw, line), line);
    } else if (const auto* w = std::get_if<Workshop>(&payload)) {
        state.enabled = w->switched_on && !w->suspended;
        read_workshop(*w);
    } else if (const auto* ww = std::get_if<WeaponsWorkshop>(&payload)) {
        state.enabled = !ww->suspended && line < ww->line_on.size() && ww->line_on[line] &&
                        line < ww->unlocked.size() && ww->unlocked[line];
        read_workshop(*ww);
    } else if (const auto* m = std::get_if<Mine>(&payload)) {
        state.enabled = m->switched_on;
        state.output = m->out;
        state.pickup_pending = m->reserved != 0u;
        state.idle = m->activity == 0u;
        state.out_of_input = m->blocked && state.idle && m->status.code == Status::MissingInput;
    }
    return state;
}

bool waiting_for_cart(const CityCensus& cc, const BuildingType& bt, GoodsId good,
                      const LineState& state) {
    // Both output lines use the first capacity (production.cpp). Cart pickup requires at
    // least one tonne and some room at the destination (transport.cpp, choose_source).
    const std::uint32_t cap =
        !bt.prod.capacity.empty() && bt.prod.capacity.front() > 0u
            ? bt.prod.capacity.front()
            : (bt.cls == RuntimeClass::Hunter ? 4u * kTon : 0u);
    return state.enabled && !state.pickup_pending && state.output >= kTon && cap > 0u &&
           state.output >= cap && cc.city != nullptr && good < cc.city->stock.stock.size() &&
           cc.city->stock.stock[good] < cc.city->stock.capacity;
}

/// The crop a tile object grows as a planted field, 0 when it is none. Grass and trees grow wild
/// as well, so they are no fields here.
GoodsId field_crop(const BuildingType& ot) {
    if (ot.output_goods.empty()) {
        return 0;
    }
    const GoodsId g = ot.output_goods[0];
    return g >= kCropGrain && g < kCropGrass ? g : GoodsId{0};
}

/// Whether a farm of the city that takes `crop` harvests the tile (x, y).
bool farmed(const CityCensus& cc, const TickContext& tc, GoodsId crop, std::int32_t x,
            std::int32_t y) {
    return std::any_of(cc.prod_buildings.begin(), cc.prod_buildings.end(), [&](const Building* b) {
        const BuildingType* bt = tc.types.find(b->type);
        return bt != nullptr &&
               std::find(bt->input_goods.begin(), bt->input_goods.end(), crop) !=
                   bt->input_goods.end() &&
               search_area(*b, *bt).contains(x, y);
    });
}

/// Whether the road tile (x, y) is an unused orphan or dead-end leaf (touches no building and
/// at most one adjacent road tile), so demolished/abandoned stubs peel back cleanly.
bool road_alone(const Island& isl, const TypeRegistry& types, std::int32_t x, std::int32_t y) {
    /// The four sides of a tile.
    constexpr std::array kSides{TileXY{0, -1}, TileXY{1, 0}, TileXY{0, 1}, TileXY{-1, 0}};
    int road_nbrs = 0;
    for (const TileXY& d : kSides) {
        const Slot idx = isl.tile_index(x + d.x, y + d.y);
        if (idx == kNoSlot) {
            continue;
        }
        if (tile_has_any_building(isl, idx)) {
            return false;
        }
        if (const std::uint32_t obj = isl.tiles.object(idx); obj != 0u) {
            const BuildingType* t = types.find(TypeId{obj});
            if (t != nullptr && is_land_road(*t)) {
                ++road_nbrs;
            }
        }
    }
    return road_nbrs <= 1;
}

} // namespace

LineState hunter_line_state(const Building& b, const BuildingType& bt, std::size_t line,
                            const TickContext* tc) {
    LineState state;
    if (tc == nullptr || tc->wildlife == nullptr) {
        return state;
    }
    const auto* inert = std::get_if<Inert>(&b.payload);
    const HuntProducts mode = tc->hunting != nullptr ? tc->hunting->products(b.id) : HuntProducts{};
    const bool line_on = line == 0u ? mode.food : mode.hides;
    state.enabled = line_on && (inert == nullptr || !inert->suspended);
    if (const HunterLodgeState* hl = tc->wildlife->find_lodge(b.id)) {
        if (line < hl->out.size()) {
            state.output = hl->out[line];
            state.pickup_pending = hl->reserved[line] != 0u;
            state.idle = hl->activity[line] == 0u;
        }
        const std::uint32_t need =
            !bt.prod.input_per_step.empty() && bt.prod.input_per_step[0] > 0u
                ? bt.prod.input_per_step[0]
                : 57u;
        state.out_of_input = (inert != nullptr && inert->blocked) && state.idle &&
                             (hl->raw << 7u) / need < 64u;
    }
    return state;
}

bool stalled_pickup(const CityCensus& cc, const Building& b, const BuildingType& bt,
                    const TickContext* tc) {
    for (std::size_t line = 0; line < bt.output_goods.size(); ++line) {
        if (bt.output_goods[line] != 0u) {
            const LineState ls = bt.cls == RuntimeClass::Hunter
                                     ? hunter_line_state(b, bt, line, tc)
                                     : line_state(b.payload, bt, line);
            if (waiting_for_cart(cc, bt, bt.output_goods[line], ls)) {
                return true;
            }
        }
    }
    return false;
}

void observe_supply(CitySupply& s, const CityCensus& cc, const TickContext& tc, const Building& b,
                    const BuildingType& bt, std::size_t line, GoodsId good, std::uint32_t rate_88) {
    ++s.buildings;
    s.rate_88 += rate_88;
    if (tc.ai_improved) {
        if (bt.cls == RuntimeClass::Hunter && tc.wildlife != nullptr &&
            (good == kGoodsFood || good == kGoodsHides)) {
            const std::size_t hline = (good == kGoodsHides) ? 1u : 0u;
            const LineState state = hunter_line_state(b, bt, hline, &tc);
            const bool waiting = waiting_for_cart(cc, bt, good, state);
            const bool stalled =
                waiting && (state.idle || (cc.island != nullptr && !producer_touches_road(cc, tc, b)));
            const std::uint32_t cap =
                !bt.prod.capacity.empty() && bt.prod.capacity.front() > 0u
                    ? bt.prod.capacity.front()
                    : 4u * kTon;
            if (!state.enabled || stalled || (state.out_of_input && state.output < cap)) {
                ++s.blocked;
                return;
            }
            if (const HunterLodgeState* hl = tc.wildlife->find_lodge(b.id);
                hl != nullptr && hl->activity[hline] > 0u) {
                rate_88 = std::min(rate_88, hunter_lodge_measured_rate_88(*hl, hline));
            }
            s.available_88 += rate_88;
            return;
        }
        const LineState state = line_state(b.payload, bt, line);
        // A brief trip to fetch inputs or a cart already on its way is normal. Require
        // exhausted activity or a missing road at the actual door before discounting a
        // full line. A full destination is an inventory constraint, not a production deficit.
        const bool waiting = waiting_for_cart(cc, bt, good, state);
        const bool stalled = waiting &&
                             (state.idle || (cc.island != nullptr &&
                                             !producer_touches_road(cc, tc, b)));
        if (!state.enabled || stalled ||
            (state.out_of_input && state.output < amount_at(bt.prod.capacity, 0u))) {
            ++s.blocked;
            return;
        }
    }
    s.available_88 += rate_88;
}

bool run_ai_maintenance(const CityCensus& cc, const TickContext& tc, const Player& pl,
                        std::uint64_t turn, std::vector<Command>& out, AiTraceSink* trace) {
    if (cc.island == nullptr || cc.city == nullptr) {
        return false;
    }
    const Island& isl = *cc.island;
    const TileRect r = isl.rect();
    if (r.h == 0u || r.w == 0u) {
        return false;
    }
    // One row a turn, in turn order, so the whole island is looked over once in its height of
    // turns and no turn scans more than a row.
    const std::int32_t y = r.y0 + static_cast<std::int32_t>(turn % r.h);
    DemolishCmd cmd;
    cmd.city = cc.ref;
    for (std::uint32_t lx = 0; lx < r.w && cmd.tiles.size() < kAiMaintenanceTilesPerTurn; ++lx) {
        const std::int32_t x = r.x0 + static_cast<std::int32_t>(lx);
        const Slot idx = isl.tile_index(x, y);
        if (idx == kNoSlot || isl.tiles.owner(idx) != cc.city->number.v ||
            tile_has_any_building(isl, idx)) {
            continue;
        }
        const std::uint32_t obj = isl.tiles.object(idx);
        const BuildingType* ot = obj != 0u ? tc.types.find(TypeId{obj}) : nullptr;
        if (ot == nullptr || !is_demolishable_tile_object(tc.types, *ot)) {
            continue;
        }
        const GoodsId crop = field_crop(*ot);
        // A field no farm of the city harvests, and a piece of road that leads nowhere.
        if ((crop != 0u && !farmed(cc, tc, crop, x, y)) ||
            (crop == 0u && is_land_road(*ot) && road_alone(isl, tc.types, x, y))) {
            cmd.tiles.push_back(TileXY{x, y});
        }
    }
    if (cmd.tiles.empty()) {
        return false;
    }
    emit_trace(trace, tc.tick, pl.index, cc.ref, "maintenance",
               static_cast<std::uint32_t>(cmd.tiles.size()), cmd.tiles.front().x, y, "clear");
    out.push_back(Command{pl.index, std::move(cmd)});
    return true;
}

} // namespace anno::sim::ai_detail
