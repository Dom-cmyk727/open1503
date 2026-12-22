#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

#include <anno/sim/build_availability.hpp>
#include <anno/sim/command.hpp>
#include <anno/sim/figure_veto.hpp>
#include <anno/sim/ship_cargo.hpp>
#include <anno/sim/world.hpp>

namespace anno::mp_soak {

struct WorkloadCounts {
    std::uint64_t active_routes = 0;
    std::uint64_t workers = 0;
};

// Sample at reporting cadence. Count live transport and harvesting jobs,
// excluding livestock, expired figures, walkers and completed jobs.
[[nodiscard]] inline WorkloadCounts workload_counts(const sim::World& world) {
    WorkloadCounts totals;
    for (const auto& f : world.figures().list.slots) {
        if (!f || f->expiry_stamp)
            continue;
        if (f->freight.has_value() && f->freight->status == sim::FreightStatus::Running)
            ++totals.active_routes;
        if ((f->job == 0x34u && f->transport.step != sim::TransportStep::Done) ||
            (f->harvest && !sim::animal_job(f->job) && f->harvest->step != sim::HarvestStep::Done))
            ++totals.workers;
    }
    return totals;
}

namespace workload_detail {

// Use the ordered ship index. Do not interrupt an active voyage or replace
// a route carrying cargo. A repair must preserve every stop and transfer.
[[nodiscard]] inline std::optional<sim::Body> freight_order(const sim::World& world,
                                                           sim::PlayerId player) {
    const auto& figures = world.figures();
    for (const auto& cell : figures.ship_cells) {
        for (const auto id : cell.second) {
            const auto* ship = sim::find_figure(figures, id);
            if (!ship || ship->owner != player || !ship->freight.has_value() ||
                ship->expiry_stamp || ship->parent.valid() || !ship->nav || ship->nav->order ||
                (ship->state_word & world.rules().nav.move_blocked_mask) != 0)
                continue;
            const auto& route = *ship->freight;
            if (route.status == sim::FreightStatus::Running || route.stop_index >= route.stops.size())
                continue;
            const auto* type = world.types().find_figure_type(ship->kind);
            if (!type || !type->nav || type->bewohntype != sim::veto::Rules{}.ship_kind)
                continue;
            sim::Figure probe;
            probe.owner = player;
            const auto own_dock = [&](const sim::FreightStop& stop) {
                probe.pos = {stop.dock_x_q8, stop.dock_y_q8};
                const auto dest = sim::ShipCargo::destination(world, probe, stop.warehouse, true);
                return dest.status == sim::Reject::None &&
                       world.islands()[dest.city.island.v]->city(dest.city.city)->owner == player;
            };
            if (route.status == sim::FreightStatus::Suspended) {
                if (route.phase != sim::FreightPhase::NeedLeg &&
                    sim::ShipCargo::destination(world, *ship, route.stops[route.stop_index].warehouse,
                                                true).status != sim::Reject::None)
                    continue;
                if (std::all_of(route.stops.begin(), route.stops.end(), own_dock))
                    return sim::ControlFreightRouteCmd{id, sim::FreightControl::Resume};
                continue;
            }
            // Assignment restarts at stop zero. Only correct a failed initial
            // approach before any transfer or completed cycle. Look one tile
            // around the original dock, strictly in open sea outside islands.
            if (route.last_reject != sim::Reject::OutOfRange || route.stop_index != 0 ||
                route.action_index != 0 || route.completed_cycles != 0 ||
                ship->freight_generation == UINT64_MAX ||
                std::any_of(ship->holds.begin(), ship->holds.end(),
                            [](const auto& h) { return h.amount_88 != 0; }))
                continue;
            if (own_dock(route.stops.front()) ||
                !std::all_of(route.stops.begin() + 1, route.stops.end(), own_dock))
                continue;
            const auto& original = route.stops.front();
            for (std::int32_t dy = -1; dy <= 1; ++dy) {
                for (std::int32_t dx = -1; dx <= 1; ++dx) {
                    const auto x = original.dock_x_q8 / 256 + dx;
                    const auto y = original.dock_y_q8 / 256 + dy;
                    if (x < 1 || y < 1 || x + 1 >= static_cast<int>(world.settings().world_width) ||
                        y + 1 >= static_cast<int>(world.settings().world_height) ||
                        world.island_at(x, y) != nullptr)
                        continue;
                    const sim::FreightStop dock{original.warehouse, x * 256 + 128, y * 256 + 128, {}};
                    if (own_dock(dock)) {
                        auto stops = route.stops;
                        stops.front().dock_x_q8 = dock.dock_x_q8;
                        stops.front().dock_y_q8 = dock.dock_y_q8;
                        return sim::AssignFreightRouteCmd{id, std::move(stops)};
                    }
                }
            }
        }
    }
    return std::nullopt;
}

// Pave a single existing dirt road near a market. The normal road preview
// reshapes neighbours and checks the figure veto, cost and terrain. Require
// exactly one affordable placement so no adjacent tile is touched.
[[nodiscard]] inline std::optional<sim::Body>
pave_road(const sim::World& world, const sim::Island& island, const sim::City& city,
          std::uint64_t round) {
    constexpr sim::GoodsId bricks = 43u;
    if (!world.road_drag_enabled() || bricks >= city.stock.stock.size() ||
        city.stock.stock[bricks] < 12u * sim::kTon)
        return std::nullopt;
    const sim::CityRef ref{island.index, city.number};
    const auto& markets = city.index.lists[world.config().layout.roles.market_list].slots;
    for (std::size_t i = 0; i < markets.size(); ++i) {
        const auto& market = markets[static_cast<std::size_t>((round + i) % markets.size())];
        if (!market)
            continue;
        std::uint32_t previews = 0;
        for (std::uint32_t n = 0; n < 100u; ++n) {
            const auto index = static_cast<std::int32_t>((round * 17u + n) % 100u);
            const auto x = market->x + index % 10 - 3;
            const auto y = market->y + index / 10 - 3;
            const auto tile = island.tile_index(x, y);
            if (tile == sim::kNoSlot || island.tiles.owner(tile) != city.number.v)
                continue;
            const auto dirt = island.tiles.object(tile);
            if (dirt < 2520u || dirt > 2528u)
                continue;
            const sim::TypeId cobble{dirt - 20u};
            if (!world.construction_eligibility(city.owner, cobble).allowed())
                continue;
            if (++previews > 3u)
                break;
            const sim::PlacementWire record{cobble, x, y, island.tiles.foot_rotation(tile)};
            const std::array path{record};
            const auto shaped = world.shape_road_path(ref, path);
            if (shaped.size() != 1 || shaped.front() != record)
                continue;
            const auto check = world.check_build_path(ref, path);
            if (check.first_refusal == sim::Reject::None && check.affordable_prefix == 1)
                return sim::BuildCmd{ref, {record}};
        }
        break;
    }
    return std::nullopt;
}

} // namespace workload_detail

// Increment serial per seat on every attempt. Only the issuer chooses an order.
// The normal command path still validates and charges it at execution time.
[[nodiscard]] inline std::optional<sim::Body>
economy_order(const sim::World& world, sim::PlayerId player, std::uint64_t serial) {
    const auto* owner = world.players().find(player);
    if (!owner || owner->state != sim::PlayerState::Alive || owner->defeat_pending)
        return std::nullopt;

    // Visit each settlement once per round in slot order. Keep no cached
    // pointers that could survive snapshot replacement.
    std::vector<std::pair<const sim::Island*, const sim::City*>> owned;
    for (const auto& island : world.islands()) {
        if (!island)
            continue;
        for (const auto& city : island->cities) {
            if (city && city->owner == player)
                owned.emplace_back(&*island, &*city);
        }
    }
    if (owned.empty())
        return std::nullopt;
    const auto [island, city] = owned[static_cast<std::size_t>(serial % owned.size())];
    const sim::CityRef ref{island->index, city->number};
    const auto& layout = world.config().layout;
    const auto& stock = city->stock.stock;
    const auto round = serial / owned.size() + player.v;
    const auto phase = round % 4u;

    if (phase == 1 && serial % owned.size() == 0) {
        if (auto route = workload_detail::freight_order(world, player))
            return route;
    }

    // Upgrade an idle Market House I in place under enhanced rules. Leave the
    // Kontor and its route references alone, and retain an operating reserve.
    if (phase == 0 && !owner->free_build && !world.rules().free_build_cheat) {
        constexpr sim::TypeId next{1303u};
        const auto* type = world.types().find(next);
        if (world.rules().forestry_claim_hygiene && type &&
            owner->money >= 3000 + std::int64_t{type->cost_gold} &&
            world.construction_eligibility(player, next).allowed() &&
            std::all_of(type->cost_goods.begin(), type->cost_goods.end(), [&](const auto& cost) {
                return cost.goods < stock.size() &&
                       stock[cost.goods] >= std::uint64_t{cost.amount_88} + 4u * sim::kTon;
            })) {
            for (const auto& b : city->index.lists[layout.roles.market_list].slots) {
                if (!b || b->type.v != 1301u)
                    continue;
                const auto* market = std::get_if<sim::Market>(&b->payload);
                if (!market || market->carts_out || market->blocked || market->suspended)
                    continue;
                const sim::PlacementWire record{next, b->x, b->y, b->rotation};
                if (world.check_build_record(ref, record) == sim::Reject::None)
                    return sim::BuildCmd{ref, {record}};
            }
        }
        if (owner->money >= 3000) {
            if (auto road = workload_detail::pave_road(world, *island, *city, round / 4u))
                return road;
        }
    }

    // Restart a stopped single-output farm or workshop when running short.
    // Check the same tile owner and building lookup as SetProductionLine.
    if (phase == 1 && owner->money >= 1500) {
        for (const auto& b : city->index.lists[layout.roles.production_list].slots) {
            if (!b)
                continue;
            const auto* farm = std::get_if<sim::Farm>(&b->payload);
            const auto* shop = std::get_if<sim::Workshop>(&b->payload);
            if (!(farm && !farm->switched_on && !farm->suspended && !farm->blocked) &&
                !(shop && !shop->switched_on && !shop->suspended && !shop->blocked))
                continue;
            const auto* type = world.types().find(b->type);
            if (!type || type->output_goods.size() != 1)
                continue;
            const auto g = type->output_goods.front();
            if (g == 0 || g >= stock.size() || stock[g] >= 5u * sim::kTon)
                continue;
            if (island->tiles.owner(island->tile_index(b->x, b->y)) == city->number.v &&
                island->building_at(layout, city->number, b->x, b->y) == &*b)
                return sim::SetProductionLineCmd{{b->x, b->y}, g, true};
        }
    }

    // Refresh existing asks and bids near the local price. Never append slots
    // from a delayed view, replace goods, or change the quantity on offer.
    if (phase >= 2) {
        const std::uint32_t list = phase == 2 ? 1u : 0u;
        if (list < city->trade_lists.size()) {
            const auto& entries = city->trade_lists[list];
            for (std::size_t i = 0; i < entries.size(); ++i) {
                const auto idx = static_cast<std::uint32_t>((round / 4u + i) % entries.size());
                const auto& e = entries[idx];
                if (e.goods == 0 || e.price == 0 || e.amount_88 == 0)
                    continue;
                const auto* info = world.types().goods(e.goods);
                if (!info || !info->prices || island->climate >= info->prices->climate.size())
                    continue;
                const auto base = info->prices->climate[island->climate];
                if (base < 2u || base > 65534u)
                    continue;
                // Preserve custom offers. Only move between the local quote
                // and a one-gold margin in the issuing player's favour.
                const auto margin = list == 1u ? base + 1u : base - 1u;
                if (e.price != base && e.price != margin)
                    continue;
                const auto price = e.price == base ? margin : base;
                return sim::SetTradeSlotCmd{ref, list, idx, e.goods, e.amount_88, price};
            }
        }
    }

    // Cycle small upgrade reserves for tools, timber and bricks. Preserve
    // larger user settings and release the buffer when supplies run low.
    constexpr std::array<sim::GoodsId, 3> materials{41u, 42u, 43u};
    for (std::size_t i = 0; i < materials.size(); ++i) {
        const auto g = materials[static_cast<std::size_t>((round + i) % materials.size())];
        const auto first = world.config().build_goods_first;
        if (g < first || g - first >= city->build_goods.size() || g >= stock.size())
            continue;
        const auto old = city->build_goods[g - first].setting;
        if (old != 0 && old != 2u * sim::kTon)
            continue;
        const auto reserve = stock[g] >= 6u * sim::kTon && old == 0 ? 2u * sim::kTon : 0u;
        if (reserve != old)
            return sim::SetTradeFlagCmd{ref, 9u, g, reserve};
    }
    return std::nullopt;
}

} // namespace anno::mp_soak
