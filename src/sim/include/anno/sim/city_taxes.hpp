// The tax rate a city's owner chose for it, saved with the world (islands extension tag 1,
// "city_taxes").
//
// Without an entry a city books its goods with the world's tax column (WorldSettings::prop10),
// as before. An entry gives one city its own column of the goods' tax table. The table changes
// only through the owner's command (kWireSetCityTax). Empty by default, so a world without
// entries writes no byte and keeps its state hash.
//
// The booking charges the tax per good, not per inhabitant level, so a rate holds for the
// whole city; a level-wise rate would need the booking to know which level bought a good.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <anno/sim/archive.hpp>

namespace anno::sim {

/// Most entries the table accepts: one per city slot of a large world is far below this.
inline constexpr std::uint32_t kCityTaxesMaxEntries = 4096u;

/// One city's own tax column. `owner` is the player who set it: the entry only counts while
/// that player owns the city, so a conquered city falls back to the world's column.
struct CityTax {
    std::uint32_t island = 0;
    std::uint32_t city = 0;
    std::uint32_t owner = 0;
    std::uint8_t column = 0;
    friend bool operator==(const CityTax&, const CityTax&) = default;
};

struct CityTaxTable {
    std::vector<CityTax> cities; ///< by strictly ascending (island, city)
    friend bool operator==(const CityTaxTable& a, const CityTaxTable& b) {
        if (a.cities.size() != b.cities.size()) {
            return false;
        }
        for (std::size_t i = 0; i < a.cities.size(); ++i) {
            if (!(a.cities[i] == b.cities[i])) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] const CityTax* find(std::uint32_t island, std::uint32_t city) const {
        for (const auto& c : cities) {
            if (c.island == island && c.city == city) {
                return &c;
            }
        }
        return nullptr;
    }

    /// The column a city of `owner` books with: its own entry when `owner` set it and it is
    /// below `tax_count`, otherwise `world_column`.
    [[nodiscard]] std::uint32_t column_for(std::uint32_t island, std::uint32_t city,
                                           std::uint32_t owner, std::uint32_t world_column,
                                           std::uint32_t tax_count) const {
        if (const CityTax* c = find(island, city);
            c != nullptr && c->owner == owner && c->column < tax_count) {
            return c->column;
        }
        return world_column;
    }

    /// Sets (column < 255) or removes (column 255) a city's entry, keeping the order.
    void set(std::uint32_t island, std::uint32_t city, std::uint32_t owner, std::uint8_t column) {
        auto it = cities.begin();
        while (it != cities.end() &&
               (it->island < island || (it->island == island && it->city < city))) {
            ++it;
        }
        const bool found = it != cities.end() && it->island == island && it->city == city;
        if (column == kClear) {
            if (found) {
                cities.erase(it);
            }
            return;
        }
        if (found) {
            *it = CityTax{island, city, owner, column};
        } else {
            cities.insert(it, CityTax{island, city, owner, column});
        }
    }

    /// The column value of a command that removes a city's entry.
    static constexpr std::uint8_t kClear = 0xFF;
};

template <class A, class T> void city_tax_fields(A& a, T& c) {
    a.u32(c.island);
    a.u32(c.city);
    a.u32(c.owner);
    a.u8(c.column);
}

/// Empty when the entries ascend by (island, city), fit the bound and no column is kClear.
[[nodiscard]] inline std::string validate_city_tax_table(const CityTaxTable& t) {
    if (t.cities.size() > kCityTaxesMaxEntries) {
        return "city_taxes has too many entries";
    }
    for (std::size_t i = 0; i < t.cities.size(); ++i) {
        const CityTax& c = t.cities[i];
        if (c.column == CityTaxTable::kClear) {
            return "city_taxes column 255 only clears an entry";
        }
        if (i != 0) {
            const CityTax& p = t.cities[i - 1];
            if (c.island < p.island || (c.island == p.island && c.city <= p.city)) {
                return "city_taxes cities must be strictly ascending";
            }
        }
    }
    return {};
}

} // namespace anno::sim
