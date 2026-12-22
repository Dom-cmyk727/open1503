// Enhanced hunting. Wildlife is shared per habitat, independent of the visible ambient sprites.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include <anno/sim/ids.hpp>

namespace anno::sim {
struct BuildingType;
struct CityStock;
struct Island;
struct TickContext;
class TypeRegistry;

enum class HuntStatus : std::uint8_t {
    Waiting, Searching, Hunting, Returning, NoHabitat, Depleted, Blocked, StorageFull
};

struct HuntDelivery {
    std::uint64_t tick = 0;
    std::uint32_t food_88 = 0, hides_88 = 0;
    friend bool operator==(const HuntDelivery&, const HuntDelivery&) = default;
};

struct HuntLodge {
    BuildingId lodge;
    std::uint64_t first_tick = 0, departed = 0;
    HuntStatus status = HuntStatus::Waiting;
    // At most one successful trip per 7,500 ticks. Newest delivery first.
    std::array<HuntDelivery, 4> deliveries{};
    friend bool operator==(const HuntLodge&, const HuntLodge&) = default;
};

struct HuntReport {
    std::uint32_t food_88 = 0, hides_88 = 0;
    std::uint32_t food_pct = 0, hides_pct = 0;
    HuntStatus status = HuntStatus::Waiting;
    bool mature = false;
    bool food_on = true, hides_on = true;
};

struct HuntPatch {
    IslandId island;
    Slot origin = kNoSlot;
    std::uint64_t ready = 0;
    friend bool operator==(const HuntPatch&, const HuntPatch&) = default;
};

// Emitted by a single hunter, merged before the next figure runs.
struct HuntAction {
    BuildingId lodge;
    HuntStatus status = HuntStatus::Waiting;
    Slot patch = kNoSlot;
    std::uint32_t recovery_ticks = 0;
    bool deliver = false;
};

// The original ledger remains Islands tag 2, byte-for-byte identical for mixed production.
struct HuntLedger {
    std::vector<HuntLodge> lodges;
    std::vector<HuntPatch> patches;
    [[nodiscard]] std::string validate() const;
    friend bool operator==(const HuntLedger&, const HuntLedger&) = default;
};

struct HuntProducts {
    bool food = true, hides = true;
    friend bool operator==(const HuntProducts&, const HuntProducts&) = default;
};

// Keep the mode of each successful trip so changing lines cannot retroactively change efficiency.
struct HuntOrder {
    BuildingId lodge;
    HuntProducts enabled;
    std::array<HuntProducts, 4> delivered{};
    friend bool operator==(const HuntOrder&, const HuntOrder&) = default;
};

struct HuntingState : HuntLedger {
    std::vector<HuntOrder> orders; // sparse, sorted by lodge, Islands tag 3
    [[nodiscard]] HuntLedger& ledger() { return *this; }
    [[nodiscard]] const HuntLedger& ledger() const { return *this; }
    [[nodiscard]] HuntProducts products(BuildingId lodge) const;
    void set_products(BuildingId lodge, HuntProducts enabled);
    [[nodiscard]] const HuntLodge* find(BuildingId lodge) const;
    [[nodiscard]] bool available(IslandId island, Slot origin, std::uint64_t now) const;
    [[nodiscard]] HuntReport report(BuildingId lodge, std::uint64_t now) const;
    void apply(const HuntAction& action, std::uint64_t tick, CityStock& stock);
    [[nodiscard]] static std::string validate_orders(const std::vector<HuntOrder>&);
    [[nodiscard]] std::string validate_deliveries() const;
    [[nodiscard]] std::string validate() const;
    friend bool operator==(const HuntingState&, const HuntingState&) = default;
};

[[nodiscard]] bool is_hunt_tree(const BuildingType& type, const TypeRegistry* types = nullptr);
// Same walkability and woodland rules as the worker, ignoring trees under a prospective lodge.
[[nodiscard]] bool has_hunting_ground(const Island&, const TickContext&, std::int32_t x,
                                      std::int32_t y, const BuildingType* bt = nullptr,
                                      std::uint8_t rotation = 0u);
} // namespace anno::sim
