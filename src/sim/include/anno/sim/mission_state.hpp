// What a scenario's script has told the game so far, saved with the world (header extension tag 9,
// "mission"). Empty by default, so a game without such a script writes 0 bytes and keeps its hash.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <anno/sim/archive.hpp>
#include <anno/sim/ids.hpp>

namespace anno::sim {

/// Bounds of a loaded state, far above what any scenario uses.
inline constexpr std::size_t kMissionMaxRows = 4096u;
inline constexpr std::size_t kMissionMaxKey = 256u;

/// QUESTLOG_SHOW: an entry of the quest log the script showed or hid. An entry without a row keeps
/// what the text file says (hidden if marked so there).
struct MissionQuest {
    std::uint32_t player = 0;
    std::string key; ///< upper case
    std::uint8_t shown = 0;
    friend bool operator==(const MissionQuest&, const MissionQuest&) = default;
};
/// WON / LOST. The first one a player gets stays.
struct MissionOutcome {
    std::uint32_t player = 0;
    std::uint8_t won = 0;
    friend bool operator==(const MissionOutcome&, const MissionOutcome&) = default;
};
/// SETWARELOG(…, "CLEAR") starts the count of what `buyer` bought from `seller`.
struct MissionTrade {
    std::uint32_t buyer = 0, seller = 0, goods = 0;
    std::uint64_t amount_88 = 0;
    friend bool operator==(const MissionTrade&, const MissionTrade&) = default;
};
/// SET_FOR_BUY: a good the player's cities keep on their buy lists.
struct MissionOffer {
    std::uint32_t player = 0, goods = 0, tons = 0;
    friend bool operator==(const MissionOffer&, const MissionOffer&) = default;
};
/// ATTACK_AREA: where the player's warships go once its KAMPFTYP allows an attack.
struct MissionAttack {
    std::uint32_t player = 0;
    std::int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    friend bool operator==(const MissionAttack&, const MissionAttack&) = default;
};

/// FREEZE_CITY: the computer player no longer builds in this city.
struct MissionFrozen {
    std::uint32_t island = 0, city = 0;
    friend bool operator==(const MissionFrozen&, const MissionFrozen&) = default;
};

struct MissionState {
    std::vector<MissionQuest> quests; ///< in the order the script first named them
    std::vector<MissionOutcome> outcomes;
    std::vector<MissionTrade> trades;
    std::vector<MissionOffer> offers;
    std::vector<MissionAttack> attacks;
    std::vector<MissionFrozen> frozen;
    friend bool operator==(const MissionState& a, const MissionState& b) {
        const auto same = [](const auto& x, const auto& y) {
            return std::equal(x.begin(), x.end(), y.begin(), y.end());
        };
        return same(a.quests, b.quests) && same(a.outcomes, b.outcomes) &&
               same(a.trades, b.trades) && same(a.offers, b.offers) && same(a.attacks, b.attacks) &&
               same(a.frozen, b.frozen);
    }

    void show_quest(std::uint32_t player, const std::string& key, bool shown) {
        for (auto& q : quests) {
            if (q.player == player && q.key == key) {
                q.shown = shown ? 1u : 0u;
                return;
            }
        }
        quests.push_back({player, key, static_cast<std::uint8_t>(shown ? 1u : 0u)});
    }
    [[nodiscard]] const MissionOutcome* outcome(std::uint32_t player) const {
        for (const auto& o : outcomes) {
            if (o.player == player) {
                return &o;
            }
        }
        return nullptr;
    }
    void finish(std::uint32_t player, bool won) {
        if (outcome(player) == nullptr) {
            outcomes.push_back({player, static_cast<std::uint8_t>(won ? 1u : 0u)});
        }
    }
    void clear_trade(std::uint32_t buyer, std::uint32_t seller, std::uint32_t goods) {
        for (auto& t : trades) {
            if (t.buyer == buyer && t.seller == seller && t.goods == goods) {
                t.amount_88 = 0;
                return;
            }
        }
        trades.push_back({buyer, seller, goods, 0});
    }
    /// Counts a sale if the script asked for it.
    void record_trade(PlayerId buyer, PlayerId seller, GoodsId goods, std::uint64_t amount_88) {
        for (auto& t : trades) {
            if (t.buyer == buyer.v && t.seller == seller.v && t.goods == goods) {
                t.amount_88 = t.amount_88 > ~std::uint64_t{0} - amount_88 ? ~std::uint64_t{0}
                                                                         : t.amount_88 + amount_88;
            }
        }
    }
    [[nodiscard]] std::uint64_t traded_tons(std::uint32_t buyer, std::uint32_t seller,
                                            std::uint32_t goods) const {
        for (const auto& t : trades) {
            if (t.buyer == buyer && t.seller == seller && t.goods == goods) {
                return t.amount_88 / 256u;
            }
        }
        return 0;
    }
    void offer(std::uint32_t player, std::uint32_t goods, std::uint32_t tons) {
        for (auto& o : offers) {
            if (o.player == player && o.goods == goods) {
                o.tons = tons;
                return;
            }
        }
        offers.push_back({player, goods, tons});
    }
    [[nodiscard]] bool offers_to_buy(PlayerId player, GoodsId goods) const {
        return std::any_of(offers.begin(), offers.end(), [&](const MissionOffer& o) {
            return o.player == player.v && o.goods == goods;
        });
    }
    [[nodiscard]] bool is_frozen(std::uint32_t island, std::uint32_t city) const {
        return std::find(frozen.begin(), frozen.end(), MissionFrozen{island, city}) != frozen.end();
    }
    void freeze(std::uint32_t island, std::uint32_t city) {
        if (!is_frozen(island, city)) {
            frozen.push_back({island, city});
        }
    }
    void attack(const MissionAttack& order) {
        for (auto& a : attacks) {
            if (a.player == order.player) {
                a = order;
                return;
            }
        }
        attacks.push_back(order);
    }
    [[nodiscard]] const MissionAttack* attack_of(PlayerId player) const {
        for (const auto& a : attacks) {
            if (a.player == player.v) {
                return &a;
            }
        }
        return nullptr;
    }
};

template <class A, class P> void mission_fields(A& a, P& m) {
    ar::seq(a, m.quests, 9, [&](auto& q) {
        a.u32(q.player);
        a.str(q.key);
        a.u8(q.shown);
    });
    ar::seq(a, m.outcomes, 5, [&](auto& o) {
        a.u32(o.player);
        a.u8(o.won);
    });
    ar::seq(a, m.trades, 20, [&](auto& t) {
        a.u32(t.buyer);
        a.u32(t.seller);
        a.u32(t.goods);
        a.u64(t.amount_88);
    });
    ar::seq(a, m.offers, 12, [&](auto& o) {
        a.u32(o.player);
        a.u32(o.goods);
        a.u32(o.tons);
    });
    ar::seq(a, m.attacks, 20, [&](auto& t) {
        a.u32(t.player);
        a.i32(t.x0);
        a.i32(t.y0);
        a.i32(t.x1);
        a.i32(t.y1);
    });
    // Came later: written only if there is one, so that older saves still load.
    bool more = !m.frozen.empty();
    if constexpr (A::kReading) {
        more = !a.failed() && a.remaining() > 0u;
    }
    if (more) {
        ar::seq(a, m.frozen, 8, [&](auto& c) {
            a.u32(c.island);
            a.u32(c.city);
        });
    } else if constexpr (A::kReading) {
        m.frozen.clear();
    }
}

[[nodiscard]] inline std::string validate_mission_state(const MissionState& m) {
    if (std::max({m.quests.size(), m.outcomes.size(), m.trades.size(), m.offers.size(),
                  m.attacks.size(), m.frozen.size()}) > kMissionMaxRows) {
        return "mission has too many entries";
    }
    for (const auto& q : m.quests) {
        if (q.key.empty() || q.key.size() > kMissionMaxKey || q.shown > 1u) {
            return "mission quest entry out of range";
        }
    }
    for (const auto& o : m.outcomes) {
        if (o.won > 1u) {
            return "mission outcome must be 0 or 1";
        }
    }
    return {};
}

} // namespace anno::sim
