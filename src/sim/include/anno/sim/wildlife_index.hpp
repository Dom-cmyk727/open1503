// Derived lookups of the wildlife tick: which tiles an animal may stand on, and which animals live
// near a tile. Never saved or hashed, and every answer equals the direct scan it replaces, so a
// world with or without the index takes the same course.
#pragma once

#include <cstdint>
#include <cstdlib>
#include <memory>
#include <vector>

#include <anno/sim/figure.hpp>
#include <anno/sim/island.hpp>
#include <anno/sim/wildlife.hpp>

namespace anno::sim {

/// Serial use only (figure phase and merge): the lookups fill the cache.
class WildlifeIndex {
  public:
    WildlifeIndex() = default;
    // Emptied by copying or moving the World, like RouteCache: the copy fills its own.
    WildlifeIndex(const WildlifeIndex&) noexcept {}
    WildlifeIndex& operator=(const WildlifeIndex&) noexcept {
        tiles_.clear();
        herds_.clear();
        herd_agents_ = 0;
        return *this;
    }

    /// wildlife_tile_walkable(isl, types, cfg, wx, wy, avoid_roads).
    [[nodiscard]] bool walkable(const Island& isl, const TypeRegistry& types, const SimConfig& cfg,
                                std::int32_t wx, std::int32_t wy, bool avoid_roads);
    /// Whether a resting place on the tile is too close to houses, roads, rivers or cliffs.
    [[nodiscard]] bool near_civilization(const Island& isl, const TypeRegistry& types,
                                         const SimConfig& cfg, std::int32_t wx, std::int32_t wy);

    /// ws.find_agent(figure). The figure phase visits the animals nearly in their agents' order, so
    /// the one after the last answer is tried first.
    [[nodiscard]] const WildlifeAgent* agent_of(const WildlifeState& ws, FigureId figure) {
        if (++last_agent_ >= ws.agents.size() || ws.agents[last_agent_].figure != figure) {
            const WildlifeAgent* found = ws.find_agent(figure);
            if (found == nullptr) {
                return nullptr;
            }
            last_agent_ = static_cast<std::size_t>(found - ws.agents.data());
        }
        return &ws.agents[last_agent_];
    }

    /// find_figure(figures, figure), without the search when the figure was asked for before.
    [[nodiscard]] const Figure* figure_of(const FigureRegistry& figures, FigureId figure) {
        slot_of_.resize(std::size_t{1} << 16, 0u);
        Slot& slot = slot_of_[figure.v % slot_of_.size()];
        const auto& slots = figures.list.slots;
        if (slot < slots.size() && slots[slot].has_value() && slots[slot]->id == figure) {
            return &*slots[slot];
        }
        const Figure* found = find_figure(figures, figure);
        if (found != nullptr) {
            slot = figures.by_id.at(figure);
        }
        return found;
    }

    /// Calls fn(agent) for every agent of the island whose home lies within `reach` tiles of
    /// (x, y) in both axes, until fn returns true; returns whether it did. The order is the grid's,
    /// not the figure order.
    template <class Fn>
    bool any_near(const WildlifeState& ws, IslandId island, std::int32_t x, std::int32_t y,
                  std::int32_t reach, Fn&& fn) {
        sync_herds(ws);
        if (!island.valid() || island.v >= herds_.size()) {
            return false;
        }
        const Herd& h = herds_[island.v];
        if (h.members.empty()) {
            return false;
        }
        const std::int32_t cx1 = h.column(x + reach);
        const std::int32_t cy1 = h.row(y + reach);
        for (std::int32_t cy = h.row(y - reach); cy <= cy1; ++cy) {
            for (std::int32_t cx = h.column(x - reach); cx <= cx1; ++cx) {
                const auto cell = static_cast<std::size_t>(cy * h.columns + cx);
                for (std::uint32_t k = h.start[cell]; k < h.start[cell + 1u]; ++k) {
                    const WildlifeAgent& a = ws.agents[h.members[k]];
                    if (std::abs(a.home_x - x) <= reach && std::abs(a.home_y - y) <= reach &&
                        fn(a)) {
                        return true;
                    }
                }
            }
        }
        return false;
    }

  private:
    struct Tiles {
        std::shared_ptr<const Terrain> terrain; // held, so that no other one gets its address
        std::uint64_t writes = 0;          // TileLayer::walk_writes() the flags were checked at
        std::vector<std::uint64_t> stamps; // TileLayer::walk_stamps() at that point
        std::vector<std::uint8_t> flags;   // per tile: kKnown << question, kYes << question
    };
    struct Herd {
        std::int32_t x0 = 0, y0 = 0, columns = 0, rows = 0; // cells of kCell tiles around the homes
        std::vector<std::uint32_t> start;                   // per cell, one more than cells
        std::vector<std::uint32_t> members;                 // indices into WildlifeState::agents
        [[nodiscard]] std::int32_t column(std::int32_t x) const { return cell(x - x0, columns); }
        [[nodiscard]] std::int32_t row(std::int32_t y) const { return cell(y - y0, rows); }
        [[nodiscard]] static std::int32_t cell(std::int32_t d, std::int32_t n) {
            const std::int32_t c = d < 0 ? 0 : d / kCell;
            return c < n ? c : n - 1;
        }
    };
    static constexpr std::int32_t kCell = 16;

    template <class Compute>
    bool cached(const Island& isl, Slot idx, unsigned question, Compute&& compute);
    void sync_tiles(const Island& isl, Tiles& t);
    void sync_herds(const WildlifeState& ws);

    std::vector<Tiles> tiles_; // by island slot
    std::vector<Herd> herds_;  // by island slot
    // The agents the herds were built from. Figure ids only grow and a home never moves, so an
    // added agent changes the last id and a removed one changes the count.
    std::size_t herd_agents_ = 0;
    std::size_t last_agent_ = 0;
    std::vector<Slot> slot_of_; // by the low bits of the figure id
    FigureId herd_last_;
};

} // namespace anno::sim
