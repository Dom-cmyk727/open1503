// Improved AI observations of real unloads. A request, partial load or skipped action never
// creates supply. The two most recent calls of a ship at a warehouse share one record per ware.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <tuple>
#include <vector>

#include <anno/sim/ids.hpp>

namespace anno::sim {

struct FreightReceipt {
    BuildingId warehouse;
    GoodsId good = 0;
    FigureId ship;
    std::uint64_t generation = 0, cycle = 0;
    std::uint64_t last_tick = 0, previous_tick = 0;
    std::uint32_t last_88 = 0, previous_88 = 0;
    [[nodiscard]] auto key() const { return std::tuple{warehouse, good, ship}; }
    friend bool operator==(const FreightReceipt&, const FreightReceipt&) = default;
};

struct FreightReceipts {
    // At most 30 KiB of payload per world. Evict by oldest visit, then canonical key.
    enum : std::size_t { max_entries = 512 };
    std::vector<FreightReceipt> entries;
    friend bool operator==(const FreightReceipts&, const FreightReceipts&) = default;

    void credit(BuildingId warehouse, GoodsId good, FigureId ship, std::uint64_t generation,
                std::uint64_t cycle, std::uint64_t tick, std::uint32_t actual_88);
    [[nodiscard]] std::string validate() const;
};

} // namespace anno::sim
