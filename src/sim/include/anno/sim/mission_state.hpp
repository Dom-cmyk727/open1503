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
#include <anno/sim/figure.hpp>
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

/// MOVE_UNIT: where a computer player's ship goes. The computer player leaves it alone from then on.
struct MissionMove {
    FigureId ship;
    std::int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    std::uint64_t retry = 0; ///< not ordered again before this tick
    friend bool operator==(const MissionMove&, const MissionMove&) = default;
};
/// A condition "HEALTH < below" of the script on a ship.
struct MissionWatch {
    FigureId ship;
    std::uint32_t below = 0;
    friend bool operator==(const MissionWatch&, const MissionWatch&) = default;
};
/// SETTRIBUTE: what `payer` is to pay `receiver`, in gold and tons.
struct MissionTribute {
    std::uint32_t receiver = 0, payer = 0, gold = 0;
    std::uint32_t goods_a = 0, tons_a = 0, goods_b = 0, tons_b = 0;
    std::uint8_t paid = 0;
    friend bool operator==(const MissionTribute&, const MissionTribute&) = default;
};

/// BEAMUP and BEAMDOWN: a ship on its way to the next mission, or one aboard of it.
struct CarriedUnit {
    std::uint32_t kind = 0;
    std::uint32_t health = 0;
    /// The unit it is aboard of, as its place in the list counted from 1. 0: a ship itself. Always
    /// earlier in the list.
    std::uint32_t parent = 0;
    std::uint32_t crew_slot = 0; ///< counted from 1, 0 without one
    std::uint32_t goods = 0, amount_88 = 0; ///< its own load; a ship's amount is its cannons
    std::vector<ShipHold> holds;
    friend bool operator==(const CarriedUnit&, const CarriedUnit&) = default;
};

struct MissionState {
    std::vector<MissionQuest> quests; ///< in the order the script first named them
    std::vector<MissionOutcome> outcomes;
    std::vector<MissionTrade> trades;
    std::vector<MissionOffer> offers;
    std::vector<MissionAttack> attacks;
    std::vector<MissionFrozen> frozen;
    /// The units and buildings the script names (OBJECT_FIGUR, OBJECT_ANLAGE), in the order of their
    /// definitions, found when the mission starts. An invalid id: the map has no such thing.
    std::vector<FigureId> units;
    std::vector<BuildingId> buildings;
    /// SET_UNIT_VISIBLE(.., FALSE): units taken out of the world, each followed by those it carries.
    std::vector<Figure> hidden;
    std::vector<MissionMove> moves;
    std::vector<MissionTribute> tributes;
    std::vector<MissionWatch> watches;
    /// Buildings the script wants captured (OBJECT .. OWNER): siege weapons spare them.
    std::vector<BuildingId> spared;
    /// Before BEAMDOWN what the mission before took along, after BEAMUP what this one does.
    std::vector<CarriedUnit> carried;
    friend bool operator==(const MissionState& a, const MissionState& b) {
        const auto same = [](const auto& x, const auto& y) {
            return std::equal(x.begin(), x.end(), y.begin(), y.end());
        };
        return same(a.quests, b.quests) && same(a.outcomes, b.outcomes) &&
               same(a.trades, b.trades) && same(a.offers, b.offers) && same(a.attacks, b.attacks) &&
               same(a.frozen, b.frozen) && same(a.units, b.units) &&
               same(a.buildings, b.buildings) && same(a.moves, b.moves) &&
               same(a.tributes, b.tributes) && same(a.watches, b.watches) &&
               same(a.spared, b.spared) && same(a.carried, b.carried) &&
               std::equal(a.hidden.begin(), a.hidden.end(), b.hidden.begin(), b.hidden.end(),
                          [](const Figure& x, const Figure& y) {
                              return x.id == y.id && x.owner == y.owner && x.hp == y.hp;
                          });
    }
    [[nodiscard]] const Figure* hidden_unit(FigureId id) const {
        const auto it = std::find_if(hidden.begin(), hidden.end(),
                                     [&](const Figure& f) { return f.id == id; });
        return it == hidden.end() ? nullptr : &*it;
    }
    [[nodiscard]] bool spares(BuildingId id) const {
        return std::find(spared.begin(), spared.end(), id) != spared.end();
    }
    /// Whether the script steers this ship.
    [[nodiscard]] bool leads(FigureId ship) const {
        return std::any_of(moves.begin(), moves.end(),
                           [&](const MissionMove& m) { return m.ship == ship; });
    }
    /// The hit points `damage` leaves the ship. A hit that would sink it from above a mark the
    /// script watches leaves it just below first, or a strong volley would skip its surrender.
    [[nodiscard]] std::uint32_t health_after(FigureId ship, std::uint32_t health,
                                             std::uint32_t damage) const {
        std::uint32_t left = health > damage ? health - damage : 0u;
        if (left == 0u) {
            for (const auto& w : watches) {
                if (w.ship == ship && w.below > 1u && health >= w.below) {
                    left = std::max(left, w.below - 1u);
                }
            }
        }
        return left;
    }
    /// The tribute `payer` still owes `receiver`.
    [[nodiscard]] const MissionTribute* owed(PlayerId payer, PlayerId receiver) const {
        for (const auto& t : tributes) {
            if (t.payer == payer.v && t.receiver == receiver.v && t.paid == 0u) {
                return &t;
            }
        }
        return nullptr;
    }
    [[nodiscard]] bool paid_tribute(PlayerId payer, PlayerId receiver) const {
        return std::any_of(tributes.begin(), tributes.end(), [&](const MissionTribute& t) {
            return t.payer == payer.v && t.receiver == receiver.v && t.paid != 0u;
        });
    }
    /// A new demand takes the place of the one before.
    void demand(const MissionTribute& tribute) {
        for (auto& t : tributes) {
            if (t.payer == tribute.payer && t.receiver == tribute.receiver) {
                t = tribute;
                return;
            }
        }
        tributes.push_back(tribute);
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
    bool objects = !m.units.empty() || !m.buildings.empty() || !m.hidden.empty() ||
                   !m.moves.empty() || !m.tributes.empty() || !m.watches.empty() ||
                   !m.spared.empty() || !m.carried.empty();
    bool more = !m.frozen.empty() || objects;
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
    if constexpr (A::kReading) {
        objects = !a.failed() && a.remaining() > 0u;
    }
    if (objects) {
        ar::seq(a, m.units, 8, [&](auto& id) { a.u64(id.v); });
        ar::seq(a, m.buildings, 8, [&](auto& id) { a.u64(id.v); });
        ar::seq(a, m.hidden, 64, [&](auto& f) { fields(a, f); });
        ar::seq(a, m.moves, 32, [&](auto& t) {
            a.u64(t.ship.v);
            a.i32(t.x0);
            a.i32(t.y0);
            a.i32(t.x1);
            a.i32(t.y1);
            a.u64(t.retry);
        });
        ar::seq(a, m.tributes, 29, [&](auto& t) {
            a.u32(t.receiver);
            a.u32(t.payer);
            a.u32(t.gold);
            a.u32(t.goods_a);
            a.u32(t.tons_a);
            a.u32(t.goods_b);
            a.u32(t.tons_b);
            a.u8(t.paid);
        });
        ar::seq(a, m.watches, 12, [&](auto& t) {
            a.u64(t.ship.v);
            a.u32(t.below);
        });
        ar::seq(a, m.spared, 8, [&](auto& id) { a.u64(id.v); });
    } else if constexpr (A::kReading) {
        m.units.clear();
        m.buildings.clear();
        m.hidden.clear();
        m.moves.clear();
        m.tributes.clear();
        m.watches.clear();
        m.spared.clear();
    }
    bool carries = !m.carried.empty();
    if constexpr (A::kReading) {
        carries = !a.failed() && a.remaining() > 0u;
    }
    if (carries) {
        ar::seq(a, m.carried, 28, [&](auto& c) {
            a.u32(c.kind);
            a.u32(c.health);
            a.u32(c.parent);
            a.u32(c.crew_slot);
            a.u32(c.goods);
            a.u32(c.amount_88);
            ar::seq(a, c.holds, 12, [&](auto& h) {
                a.u32(h.goods);
                a.u64(h.amount_88);
            });
        });
    } else if constexpr (A::kReading) {
        m.carried.clear();
    }
}

[[nodiscard]] inline std::string validate_mission_state(const MissionState& m) {
    if (std::max({m.quests.size(), m.outcomes.size(), m.trades.size(), m.offers.size(),
                  m.attacks.size(), m.frozen.size(), m.units.size(), m.buildings.size(),
                  m.hidden.size(), m.moves.size(), m.tributes.size(),
                  m.watches.size(), m.spared.size(), m.carried.size()}) > kMissionMaxRows) {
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
    for (const auto& t : m.tributes) {
        if (t.paid > 1u) {
            return "mission tribute must be 0 or 1";
        }
    }
    for (std::size_t i = 0; i < m.carried.size(); ++i) {
        if (m.carried[i].parent > i || m.carried[i].holds.size() > kMissionMaxRows) {
            return "mission carries a unit it cannot";
        }
    }
    for (std::size_t i = 0; i < m.hidden.size(); ++i) {
        for (std::size_t j = 0; j < i; ++j) {
            if (m.hidden[i].id == m.hidden[j].id) {
                return "mission hides a unit twice";
            }
        }
    }
    return {};
}

} // namespace anno::sim
