// Enhanced production extensions: real Whaler boat sailing/deliveries (Islands tag 4) and
// Cannonworks Siege Arsenal storage/crafting ledger (Islands tag 5). Sparse: 0 bytes when empty.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <anno/sim/ids.hpp>

namespace anno::sim {
struct Building;
struct BuildingType;
struct City;
struct CityStock;
struct Effects;
struct Figure;
struct Island;
struct Player;
class SerialWorld;
struct SimConfig;
struct TickContext;
class TypeRegistry;

// ---- Whaling (Islands tag 4) -----------------------------------------------------------

enum class WhalerStatus : std::uint8_t {
    Waiting,
    Sailing,
    Whaling,
    Returning,
    NoWater,
    StorageFull,
    Paused
};

struct WhalerDelivery {
    std::uint64_t tick = 0;
    std::uint32_t blubber_88 = 0;
    friend bool operator==(const WhalerDelivery&, const WhalerDelivery&) = default;
};

struct WhalerEntry {
    BuildingId whaler;
    std::uint64_t first_tick = 0;
    std::uint64_t departed = 0;
    WhalerStatus status = WhalerStatus::Waiting;
    // At most one successful trip per 7,500 ticks (15 s). Newest delivery first.
    std::array<WhalerDelivery, 4> deliveries{};
    friend bool operator==(const WhalerEntry&, const WhalerEntry&) = default;
};

struct WhalerReport {
    std::uint32_t blubber_88 = 0;
    std::uint32_t pct = 0;
    WhalerStatus status = WhalerStatus::Waiting;
    bool mature = false;
    bool active = true;
};

// Emitted by a single whaling boat, merged before the next figure runs.
struct WhalerAction {
    BuildingId whaler;
    WhalerStatus status = WhalerStatus::Waiting;
    GoodsId output_good = 0;
    std::uint32_t amount_88 = 0;
    bool deliver = false;
};

struct WhalingState {
    std::vector<WhalerEntry> entries; // sparse, sorted unique by whaler id
    [[nodiscard]] const WhalerEntry* find(BuildingId whaler) const;
    [[nodiscard]] WhalerReport report(BuildingId whaler, std::uint64_t now,
                                      std::uint32_t nominal_tpm_88, bool active) const;
    void apply(const WhalerAction& action, std::uint64_t tick, CityStock& stock);
    [[nodiscard]] std::string validate() const;
    friend bool operator==(const WhalingState& a, const WhalingState& b) {
        if (a.entries.size() != b.entries.size()) {
            return false;
        }
        for (std::size_t i = 0; i < a.entries.size(); ++i) {
            if (!(a.entries[i] == b.entries[i])) {
                return false;
            }
        }
        return true;
    }
};

/// Returns true if a Whaler footprint at (x, y, rotation) on `isl` has an adjacent navigable water
/// dock AND reachable open-ocean whaling grounds within `bt.action_radius`.
[[nodiscard]] bool has_whaling_water(const std::vector<const Island*>& islands,
                                     const TypeRegistry& types, std::int32_t world_w,
                                     std::int32_t world_h, bool hygiene, const BuildingType& bt,
                                     std::int32_t x, std::int32_t y, std::uint8_t rotation);

/// Runs one tick of a sailing Whaler boat (`kJobWhalerBoat`, figure `1511`).
void tick_whaler_boat(const TickContext& tc, SerialWorld& sw, Figure& fig);

// ---- Cannonworks & Siege Arsenal (Islands tag 5) ---------------------------------------

enum class CannonworksStatus : std::uint8_t {
    Idle,
    Working,
    MissingInput,
    StorageFull,
    NoResearch,
    Paused
};

struct SiegeStockEntry {
    CityRef city;
    GoodsId goods = 0;
    std::uint32_t count = 0;
    friend bool operator==(const SiegeStockEntry&, const SiegeStockEntry&) = default;
};

struct CannonworksDelivery {
    std::uint64_t tick = 0;
    GoodsId goods = 0;
    std::uint32_t count = 0;
    friend bool operator==(const CannonworksDelivery&, const CannonworksDelivery&) = default;
};

struct CannonworksEntry {
    BuildingId building;
    std::uint64_t first_tick = 0;
    CannonworksStatus status = CannonworksStatus::Idle;
    // At most one completed siege engine per 15,000 ticks (30 s). Newest first.
    std::array<CannonworksDelivery, 4> deliveries{};
    friend bool operator==(const CannonworksEntry&, const CannonworksEntry&) = default;
};

struct CannonworksReport {
    std::uint32_t crafted_60s = 0;
    std::uint32_t pct = 0;
    CannonworksStatus status = CannonworksStatus::Idle;
    bool active = true;
};

struct CannonworksAction {
    BuildingId building;
    CityRef city;
    CannonworksStatus status = CannonworksStatus::Idle;
    GoodsId crafted_good = 0;
    std::uint32_t crafted_count = 0;
    std::uint32_t max_store = 5;
};

struct SiegeArsenalState {
    std::vector<SiegeStockEntry> stocks;       // sparse, sorted unique by (city, goods), count > 0
    std::vector<CannonworksEntry> buildings;   // sparse, sorted unique by building id
    [[nodiscard]] std::uint32_t stock_of(CityRef city, GoodsId goods) const;
    bool consume(CityRef city, GoodsId goods, std::uint32_t n = 1u);
    [[nodiscard]] const CannonworksEntry* find_building(BuildingId id) const;
    [[nodiscard]] CannonworksReport report(BuildingId id, std::uint64_t now, bool active) const;
    void apply(const CannonworksAction& action, std::uint64_t tick);
    [[nodiscard]] std::string validate() const;
    friend bool operator==(const SiegeArsenalState& a, const SiegeArsenalState& b) {
        if (a.stocks.size() != b.stocks.size() || a.buildings.size() != b.buildings.size()) {
            return false;
        }
        for (std::size_t i = 0; i < a.stocks.size(); ++i) {
            if (!(a.stocks[i] == b.stocks[i])) {
                return false;
            }
        }
        for (std::size_t i = 0; i < a.buildings.size(); ++i) {
            if (!(a.buildings[i] == b.buildings[i])) {
                return false;
            }
        }
        return true;
    }
};

/// Resolves the research id required to manufacture a siege engine good (reads `GoodsInfo::forsch`
/// first, with data-backed fallback for Anno 1503's four Cannonworks outputs 108/110/112/114).
[[nodiscard]] std::uint32_t siege_research_id(const TypeRegistry& types, GoodsId goods);

/// Steps one Cannonworks building (`1010` / `1038`) on the 15 s gather cadence, deducting inputs
/// from `city.stock` and emitting a `CannonworksAction` into `fx.cannonworks`.
void tick_cannonworks_building(const TickContext& tc, const Island& island, City& city,
                               const Building& b, const BuildingType& bt, Effects& fx);

// ---- Active Building Fires (Islands tag 7) ---------------------------------------------

struct BuildingFire {
    BuildingId building;
    std::uint64_t started_tick = 0;
    std::uint64_t last_tick = 0;
    std::uint16_t intensity = 100; // 1..255; extinguished at 0
    friend bool operator==(const BuildingFire&, const BuildingFire&) = default;
};

struct FireAction {
    enum class Kind : std::uint8_t { Ignite = 0, Update = 1, Extinguish = 2 };
    Kind kind = Kind::Ignite;
    BuildingId building;
    std::uint16_t intensity = 100;
};

struct FireState {
    std::vector<BuildingFire> fires; // sparse, sorted unique by building id
    [[nodiscard]] const BuildingFire* find(BuildingId building) const;
    bool ignite(BuildingId building, std::uint64_t tick, std::uint16_t intensity = 100u);
    bool extinguish(BuildingId building);
    void apply(const FireAction& action, std::uint64_t tick);
    [[nodiscard]] std::string validate() const;
    friend bool operator==(const FireState&, const FireState&) = default;
};

} // namespace anno::sim
