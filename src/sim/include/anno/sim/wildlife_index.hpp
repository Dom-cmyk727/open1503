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
        island_min_ready_.clear();
        chunk_sync_.clear();
        agent_slot_of_.clear();
        slot_of_.clear();
        herd_agents_ = 0;
        herd_built_ = false;
        herd_last_ = FigureId{};
        return *this;
    }

    /// wildlife_tile_walkable(isl, types, cfg, wx, wy, avoid_roads).
    [[nodiscard]] bool walkable(const Island& isl, const TypeRegistry& types, const SimConfig& cfg,
                                std::int32_t wx, std::int32_t wy, bool avoid_roads);
    /// Whether a resting place on the tile is too close to houses, roads, rivers or cliffs.
    [[nodiscard]] bool near_civilization(const Island& isl, const TypeRegistry& types,
                                         const SimConfig& cfg, std::int32_t wx, std::int32_t wy);

    /// ws.find_agent(figure) with an O(1) direct-mapped slot cache verified against ws.agents.
    [[nodiscard]] const WildlifeAgent* agent_of(const WildlifeState& ws, FigureId figure) {
        if (agent_slot_of_.empty()) {
            agent_slot_of_.assign(std::size_t{1} << 16, 0u);
        }
        std::uint32_t& idx = agent_slot_of_[figure.v & 0xFFFFu];
        if (idx < ws.agents.size() && ws.agents[idx].figure == figure) {
            return &ws.agents[idx];
        }
        const WildlifeAgent* found = ws.find_agent(figure);
        if (found == nullptr) {
            return nullptr;
        }
        idx = static_cast<std::uint32_t>(found - ws.agents.data());
        return found;
    }

    /// find_figure(figures, figure), without the search when the figure was asked for before.
    [[nodiscard]] const Figure* figure_of(const FigureRegistry& figures, FigureId figure) {
        if (slot_of_.empty()) {
            slot_of_.assign(std::size_t{1} << 16, 0u);
        }
        Slot& slot = slot_of_[figure.v & 0xFFFFu];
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

    /// Incremental O(1) herd updates called by Scheduler::merge right after ws.agents mutates,
    /// avoiding full multi-island grid rebuilds on every wildlife kill or respawn.
    /// A change they cannot record drops the grid: later changes could bring the count and the last
    /// id back in step, and the grid would go on without that animal until the game is loaded again.
    void on_agent_added(const WildlifeState& ws, const WildlifeAgent& ag);
    void on_agent_removed(const WildlifeState& ws, const WildlifeAgent& ag);
    void invalidate_herds() noexcept { herd_built_ = false; }

    /// Per-island vacant-spawn readiness guard so SyncChunk skips scanning thousands of occupied
    /// spawn slots when no slot on that island can respawn at `tick`.
    static constexpr std::uint64_t kReadyNone = ~std::uint64_t{0};
    [[nodiscard]] bool island_may_spawn(IslandId island, std::uint64_t tick) const noexcept {
        return !island.valid() || island.v >= island_min_ready_.size() ||
               island_min_ready_[island.v] <= tick;
    }
    void note_island_vacant(IslandId island, std::uint64_t ready_tick) {
        if (!island.valid()) {
            return;
        }
        if (island.v >= island_min_ready_.size()) {
            island_min_ready_.resize(island.v + 1u, 0u);
        }
        if (ready_tick < island_min_ready_[island.v]) {
            island_min_ready_[island.v] = ready_tick;
        }
    }
    void set_island_min_ready(IslandId island, std::uint64_t min_ready) {
        if (!island.valid()) {
            return;
        }
        if (island.v >= island_min_ready_.size()) {
            island_min_ready_.resize(island.v + 1u, 0u);
        }
        island_min_ready_[island.v] = min_ready;
    }

    /// Returns true when chunk `(cx, cy)` and its 1-chunk neighbor rim have not changed walk
    /// stamps since the last SeedIsland/SyncChunk, so enhanced_wildlife_sweep can skip rescanning.
    [[nodiscard]] bool chunk_clean_since_sync(const Island& isl, std::int32_t cx,
                                              std::int32_t cy) const noexcept {
        if (!isl.index.valid() || isl.index.v >= chunk_sync_.size() || cx < 0 || cy < 0) {
            return false;
        }
        const ChunkSync& cs = chunk_sync_[isl.index.v];
        const std::uint32_t w = isl.tiles.chunks_x();
        const std::uint32_t h = isl.tiles.chunks_y();
        if (cs.terrain != isl.terrain || cs.w != w || cs.h != h ||
            static_cast<std::uint32_t>(cx) >= w || static_cast<std::uint32_t>(cy) >= h) {
            return false;
        }
        const std::size_t k = static_cast<std::size_t>(cy) * w + static_cast<std::size_t>(cx);
        return cs.synced[k] != 0u && cs.sigs[k] == chunk_sig(isl.tiles, cx, cy);
    }

    void mark_chunk_synced(const Island& isl, std::int32_t cx, std::int32_t cy) {
        if (!isl.index.valid() || cx < 0 || cy < 0) {
            return;
        }
        const std::uint32_t w = isl.tiles.chunks_x();
        const std::uint32_t h = isl.tiles.chunks_y();
        if (static_cast<std::uint32_t>(cx) >= w || static_cast<std::uint32_t>(cy) >= h) {
            return;
        }
        ChunkSync& cs = ensure_chunk_sync(isl);
        const std::size_t k = static_cast<std::size_t>(cy) * w + static_cast<std::size_t>(cx);
        cs.sigs[k] = chunk_sig(isl.tiles, cx, cy);
        cs.synced[k] = 1u;
    }

    void mark_island_chunks_synced(const Island& isl) {
        if (!isl.index.valid()) {
            return;
        }
        ChunkSync& cs = ensure_chunk_sync(isl);
        const std::uint32_t w = cs.w;
        const std::uint32_t h = cs.h;
        for (std::uint32_t cy = 0u; cy < h; ++cy) {
            for (std::uint32_t cx = 0u; cx < w; ++cx) {
                const std::size_t k = static_cast<std::size_t>(cy) * w + cx;
                cs.sigs[k] = chunk_sig(isl.tiles, static_cast<std::int32_t>(cx),
                                       static_cast<std::int32_t>(cy));
                cs.synced[k] = 1u;
            }
        }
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
        if (h.cells.empty()) {
            return false;
        }
        const std::int32_t cx1 = h.column(x + reach);
        const std::int32_t cy1 = h.row(y + reach);
        for (std::int32_t cy = h.row(y - reach); cy <= cy1; ++cy) {
            for (std::int32_t cx = h.column(x - reach); cx <= cx1; ++cx) {
                const auto cell = static_cast<std::size_t>(cy * h.columns + cx);
                for (const HerdEntry& e : h.cells[cell]) {
                    if (std::abs(e.home_x - x) <= reach && std::abs(e.home_y - y) <= reach) {
                        if (const WildlifeAgent* a = agent_of(ws, e.figure);
                            a != nullptr && fn(*a)) {
                            return true;
                        }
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
    struct ChunkSync {
        std::shared_ptr<const Terrain> terrain;
        std::uint32_t w = 0;
        std::uint32_t h = 0;
        std::vector<std::uint64_t> sigs;
        std::vector<std::uint8_t> synced;
    };
    static std::uint64_t chunk_sig(const TileLayer& tl, std::int32_t cx,
                                   std::int32_t cy) noexcept {
        const auto& ws = tl.walk_stamps();
        const auto w = static_cast<std::int32_t>(tl.chunks_x());
        const auto h = static_cast<std::int32_t>(tl.chunks_y());
        std::uint64_t sig = 0x9E3779B97F4A7C15ULL;
        for (std::int32_t dy = -1; dy <= 1; ++dy) {
            const std::int32_t ny = cy + dy;
            if (ny < 0 || ny >= h) {
                continue;
            }
            for (std::int32_t dx = -1; dx <= 1; ++dx) {
                const std::int32_t nx = cx + dx;
                if (nx < 0 || nx >= w) {
                    continue;
                }
                const std::size_t idx =
                    static_cast<std::size_t>(ny) * static_cast<std::size_t>(w) +
                    static_cast<std::size_t>(nx);
                sig ^= ws[idx] + 0x9E3779B97F4A7C15ULL + (sig << 6) + (sig >> 2);
            }
        }
        return sig;
    }
    ChunkSync& ensure_chunk_sync(const Island& isl) {
        if (isl.index.v >= chunk_sync_.size()) {
            chunk_sync_.resize(isl.index.v + 1u);
        }
        ChunkSync& cs = chunk_sync_[isl.index.v];
        const std::uint32_t w = isl.tiles.chunks_x();
        const std::uint32_t h = isl.tiles.chunks_y();
        const std::size_t n = static_cast<std::size_t>(w) * h;
        if (cs.terrain != isl.terrain || cs.w != w || cs.h != h || cs.sigs.size() != n) {
            cs.terrain = isl.terrain;
            cs.w = w;
            cs.h = h;
            cs.sigs.assign(n, 0u);
            cs.synced.assign(n, 0u);
        }
        return cs;
    }

    struct HerdEntry {
        FigureId figure;
        std::int32_t home_x = 0;
        std::int32_t home_y = 0;
    };
    struct Herd {
        std::int32_t x0 = 0, y0 = 0, columns = 0, rows = 0; // cells of kCell tiles around the homes
        std::vector<std::vector<HerdEntry>> cells;
        [[nodiscard]] bool contains(std::int32_t x, std::int32_t y) const noexcept {
            return columns > 0 && rows > 0 && x >= x0 && y >= y0 &&
                   (x - x0) / kCell < columns && (y - y0) / kCell < rows;
        }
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
    std::vector<std::uint64_t> island_min_ready_;
    std::vector<ChunkSync> chunk_sync_;
    // The agents the herds were built from. Updated in lockstep by on_agent_added/removed; any
    // out-of-band mutation (e.g. unit tests) changes count or last id and triggers a full rebuild.
    std::uint64_t herd_agents_ = 0;
    bool herd_built_ = false;
    std::vector<std::uint32_t> agent_slot_of_; // direct-mapped FigureId -> ws.agents index
    std::vector<Slot> slot_of_;                // direct-mapped FigureId -> figures.list slot
    FigureId herd_last_;
};

} // namespace anno::sim
