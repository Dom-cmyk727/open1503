// Internal deterministic AI engine (modeled on GOG/HE CompLogic.dll: CFullCompPlayer,
// CCityCompStadt, CPirateCompPlayer, CHandelCompPlayer). Pure integer arithmetic, zero mutable
// globals, zero save-stream changes.
#pragma once

#include <cstdint>
#include <vector>

#include <anno/sim/command.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/tick.hpp>

namespace anno::sim::ai_detail {

/// Exact `COMPPROFIL2` profile parameters (Profiles/Texte/Profil01..12.htm).
struct AiProfile {
    const char* name = "";
    std::uint8_t typ = 4;        // 0..7 personality (0=Trader .. 7=Tactician/Reckless)
    std::uint8_t lager = 2;      // 1..3 warehouse stock buffer multiplier
    std::uint8_t handel = 3;     // bit0=buy, bit1=sell
    std::uint8_t transport = 2;  // 1..3 inter-island shipping priority
    std::uint8_t prozente = 20;  // 18..25 trade price margin %
    std::uint8_t kampftyp = 7;   // bits 0..1 naval/defense, bits 2..3 offense/military
    std::uint8_t max_stadt = 5;  // 4..7 max colonies
    std::uint8_t zielgruppe = 3; // 0..4 target civilization tier (3=Merchant, 4=Aristocrat)
};

/// Deterministically selects one of the 12 shipped Anno 1503 AI profiles for a player slot.
[[nodiscard]] const AiProfile& profile_for_player(const Player& pl, std::uint32_t world_seed);

/// Shared boundary-crossing check using a 16-bit previous stamp: step-size and round-robin safe.
[[nodiscard]] bool crossed_period(std::uint64_t tick, std::uint16_t prev_stamp,
                                  std::uint64_t period);

/// Shared diplomatic war predicate (fixed Pirate peace: an explicit war=0 relation ends war).
[[nodiscard]] bool players_at_war(const PlayerTable& players, PlayerId a, PlayerId b);

/// Computes an authentic base trade price (gold/ton) for `goods` from TypeRegistry / BGruppen.dat.
[[nodiscard]] std::uint32_t base_trade_price(const TypeRegistry& types, GoodsId goods,
                                             std::uint32_t climate = 2u);

/// Authoritative dock-range predicate shared by AI dispatch and DockedTrade settlement (Review #7):
/// checks BOTH `ShipCargo::footprint_in_range` and `city_owns_outline_tile`.
[[nodiscard]] bool ship_in_warehouse_dock_range(const Island& island, const City& city,
                                                const Building& wh, const BuildingType& wht,
                                                const CargoRules& cargo, FixedPos ship_pos);

/// Shared executable Free Trader buy-offer quote (tons) used identically by `ai_trader.cpp`
/// scoring and `enhanced_gameplay.cpp` DockedTrade settlement (S-05): enforces >80% REF price,
/// 1t Tools/Iron onboard reserve, whole-ton capacity clamp, `floor(deficit * price / ref)`, and
/// partner treasury cash so 0-ton residuals never score positively.
[[nodiscard]] inline std::uint32_t free_trader_buy_quote_tons(const City& city,
                                                              const Player& partner,
                                                              std::uint32_t onboard_tons,
                                                              const TradeEntry& te,
                                                              std::uint64_t base_price) {
    if (te.goods == 0u || te.goods >= city.stock.stock.size() || te.price == 0u) {
        return 0u;
    }
    const std::uint32_t cur = city.stock.stock[te.goods];
    const std::uint32_t lim = std::min(te.amount_88, city.stock.capacity);
    if (cur >= lim) {
        return 0u;
    }
    const std::uint32_t deficit = (lim - cur) / kTon;
    if (deficit == 0u) {
        return 0u;
    }
    if (static_cast<std::uint64_t>(te.price) * 100u <= base_price * 80u) {
        return 0u;
    }
    const std::uint32_t avail =
        (te.goods == 41u || te.goods == 15u)
            ? (onboard_tons > 1u ? onboard_tons - 1u : 0u)
            : onboard_tons;
    if (avail == 0u) {
        return 0u;
    }
    const std::uint32_t want = std::min<std::uint32_t>(
        deficit, static_cast<std::uint32_t>((static_cast<std::uint64_t>(deficit) * te.price) /
                                            std::max<std::uint64_t>(1u, base_price)));
    std::uint32_t qty = std::min(avail, want);
    if (!partner.free_build) {
        if (partner.money < static_cast<std::int64_t>(te.price)) {
            return 0u;
        }
        qty = std::min<std::uint32_t>(qty, static_cast<std::uint32_t>(partner.money / te.price));
    }
    return qty;
}

/// Main deterministic AI pass called from `enhanced_ai_pass` (Seams::ai).
void run_ai_pass(AiTraceSink* trace, const TickContext& tc, const SerialWorld& sw,
                 std::vector<Command>& out);

} // namespace anno::sim::ai_detail
