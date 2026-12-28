// The computer players' own memory, saved with the world (players extension tag 1, "ai_state").
//
// Only the "improved" AI mode (header extension ai_rules) writes it: as in the original, the
// computer players keep no memory between turns, so in that mode the table stays empty, the
// extension writes no byte and the state hash is that of a world without it. A world saved
// before the extension existed loads with an empty table, and an improved player without an
// entry rebuilds its memory from the world on its next turn.
//
// The table changes only through the AI's own command (kWireAiState), which the simulation
// accepts only from the computer-player pass inside an advance, so every peer of a multiplayer
// game holds the same memory.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include <anno/sim/archive.hpp>

namespace anno::sim {

/// Areas a computer player works in; each has its own turn period in the improved mode.
enum class AiDomain : std::uint8_t {
    City = 0,
    Research = 1,
    Trade = 2,
    Fleet = 3,
    Diplomacy = 4,
    Count = 5,
};

/// Layout versions of AiPlayerState and the bounds the reader enforces.
enum AiStateLayout : std::uint32_t {
    kAiStateLayout1 = 1, ///< turns, next_tick per domain, tasks, locks
    kAiStateLayout2 = 2, ///< layout 1 and the reservations (AI-FIN-2)
    kAiStateLayout3 = 3, ///< layout 2 and per-rival diplomatic memory (Phase E.2)
    kAiStateLayout4 = 4, ///< layout 3 and outgoing decline memory (A5)
    kAiStateMaxTasks = 64,
    kAiStateMaxLocks = 64,
    kAiStateMaxReservations = 16,
    kAiStateMaxRelations = 16,
};

/// Element-wise equality of two record vectors, written as an index loop: GCC reports the
/// library's comparison of an empty vector as a possible null dereference.
template <class T> [[nodiscard]] bool ai_same(const std::vector<T>& a, const std::vector<T>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (!(a[i] == b[i])) {
            return false;
        }
    }
    return true;
}

/// One open task of a city: what to build where, since when and how often it was tried.
struct AiTask {
    std::uint16_t kind = 0;   ///< the need it serves (AiNeed in the AI's own code)
    std::uint16_t city = 0;   ///< the city's number on its island
    std::uint32_t island = 0; ///< the island's index
    std::uint32_t type = 0;   ///< building type or other subject of the task
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::uint64_t since = 0; ///< tick the task was pushed
    std::uint8_t tries = 0;
    // Written out: a defaulted == lets the library compare whole vectors with memcmp, which GCC
    // reports as a possible null dereference for an empty one.
    friend bool operator==(const AiTask& a, const AiTask& b) {
        return a.kind == b.kind && a.city == b.city && a.island == b.island && a.type == b.type &&
               a.x == b.x && a.y == b.y && a.since == b.since && a.tries == b.tries;
    }
};

/// A need of a city the player leaves alone until `until` after repeated failures.
struct AiLock {
    std::uint16_t kind = 0;   ///< the need (as AiTask::kind)
    std::uint16_t city = 0;   ///< the city's number on its island
    std::uint32_t island = 0; ///< the island's index
    std::uint32_t type = 0;   ///< building type of the need
    /// The last site that failed, or 0, 0 when no site was found.
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::uint64_t until = 0; ///< tick until which the need is skipped
    std::uint8_t fails = 0;  ///< failures in a row
    friend bool operator==(const AiLock&, const AiLock&) = default;
};

/// Gold and goods a plan holds back from the player's other building until the plan spends them
/// or `until` passes (AI-FIN-2). The goods are tons in the stock of the city named.
struct AiReservation {
    std::uint16_t plan = 0;   ///< what the reservation is for (AiPlanKind)
    std::uint16_t city = 0;   ///< the city whose stock holds the goods
    std::uint32_t island = 0; ///< that city's island
    std::int64_t gold = 0;
    std::uint32_t wood = 0;  ///< tons
    std::uint32_t tools = 0; ///< tons
    std::uint64_t until = 0; ///< tick at which an unspent reservation lapses
    friend bool operator==(const AiReservation&, const AiReservation&) = default;
};

/// Plans that reserve gold and goods before they spend them.
enum AiPlanKind : std::uint16_t {
    kAiPlanColony = 1, ///< a colony expedition: the warehouse of the new colony
    kAiPlanShip = 2,   ///< emergency replacement trader when fleet drops to 0 ships
};

/// Saved diplomatic memory per rival in improved mode (Phase E.2, layout 3; decline tracking, layout 4).
struct AiRelationMemory {
    std::uint32_t other = 0;          ///< rival player slot
    std::int32_t trust = 0;           ///< -100..+100 standing adjusted by treaties/betrayal/tribute
    std::uint8_t last_flags = 0;      ///< bits 0..2: war/trade/alliance; bits 3..7: last warship count
    std::uint8_t war_losses = 0;      ///< warships lost while at war with this rival
    std::uint64_t grudge_until = 0;   ///< tick until which treaties are refused after betrayal
    std::uint8_t pending_out_mask = 0;///< layout 4: outgoing offer bits awaiting reply
    std::uint8_t decline_count = 0;   ///< layout 4: consecutive declined trade/alliance offers
    std::int32_t last_decline_trust = 0; ///< layout 4: eff_trust when last declined
    friend bool operator==(const AiRelationMemory&, const AiRelationMemory&) = default;
};

static_assert(static_cast<int>(AiDomain::Count) == 5,
              "AiPlayerState::next_tick holds one per domain");

struct AiPlayerState {
    std::uint32_t player = 0; ///< the player's slot index
    std::uint16_t layout = kAiStateLayout4;
    std::uint64_t turns = 0; ///< turns played in the improved mode
    /// The tick at which each domain (AiDomain) is due next; 0 means "due now".
    std::vector<std::uint64_t> next_tick = {0, 0, 0, 0, 0}; ///< one per AiDomain
    std::vector<AiTask> tasks;
    std::vector<AiLock> locks;
    std::vector<AiReservation> reservations; ///< layout 2 on
    std::vector<AiRelationMemory> relations; ///< layout 3 on
    friend bool operator==(const AiPlayerState& a, const AiPlayerState& b) {
        return a.player == b.player && a.layout == b.layout && a.turns == b.turns &&
               ai_same(a.next_tick, b.next_tick) && ai_same(a.tasks, b.tasks) &&
               ai_same(a.locks, b.locks) && ai_same(a.reservations, b.reservations) &&
               ai_same(a.relations, b.relations);
    }
};

/// Every computer player's memory, by ascending player slot.
struct AiStateTable {
    std::vector<AiPlayerState> players;
    friend bool operator==(const AiStateTable& a, const AiStateTable& b) {
        return ai_same(a.players, b.players);
    }

    [[nodiscard]] const AiPlayerState* find(std::uint32_t player) const {
        for (const auto& p : players) {
            if (p.player == player) {
                return &p;
            }
        }
        return nullptr;
    }
};

/// Field lists of the records; `T` is the record type, const when writing or hashing.
/// What a lock is about: one need of one city with one building type.
struct AiLockKey {
    std::uint16_t kind = 0;
    std::uint16_t city = 0;
    std::uint32_t island = 0;
    std::uint32_t type = 0;
};

/// How failures turn into locks (the values are the AI's tuning, ai_tuning.hpp).
struct AiLockRule {
    std::uint32_t after_fails = 1; ///< every this many failures in a row lock the need
    std::uint64_t ticks = 0;       ///< length of the first lock; each further one a step longer
    std::uint32_t max_steps = 1;   ///< longest lock in steps
};

[[nodiscard]] inline bool ai_lock_matches(const AiLock& l, const AiLockKey& k) {
    return l.kind == k.kind && l.city == k.city && l.island == k.island && l.type == k.type;
}

/// Whether the need is locked at `tick`.
[[nodiscard]] inline bool ai_locked(const AiPlayerState& p, const AiLockKey& k,
                                    std::uint64_t tick) {
    for (const auto& l : p.locks) {
        if (ai_lock_matches(l, k)) {
            return tick < l.until;
        }
    }
    return false;
}

/// Kinds of a lock that holds a decision for a while rather than counting failures; the
/// needs of the build order are numbered from 1 and stay far below.
enum AiHoldKind : std::uint16_t {
    kAiHoldTaxLow = 0x8001,      ///< a city keeps its low tax rate after a shortage (AI-FIN-1)
    kAiHoldBuffer = 0x8002,      ///< a trade-list buffer (type: the good) stays up (AI-FIN-5)
    kAiHoldColonyGood = 0x8003,  ///< the player's colony plan is for this good (AI-LOG-2)
    kAiHoldAvoidIsland = 0x8004, ///< the player stays off an island it left (type: the island)
    kAiHoldYoungCity = 0x8005,   ///< a city's window to grow before it is judged (AI-LOG-3)
    kAiHoldScoutOre = 0x8006,    ///< an ore index unreachable by scout pathfinding (Phase A.9)
    kAiHoldDiplomacyOffer = 0x8007, ///< cooldown after proposing trade/alliance to rival `type`
    kAiHoldDebtLineToggle = 0x8008, ///< minimum dwell between pausing/waking a good's line (A3)
    kAiHoldForeignEmpty = 0x8009,   ///< cooldown after a foreign Kontor had no surplus on arrival (A6)
    kAiHoldExploreSector = 0x800A,  ///< advancing spiral sector cursor for fog-blind scouting (A6)
    kAiHoldLuxuryImports = 0x800B,  ///< cool down discretionary purchases after an import shock
    kAiHoldDebtDemolish = 0x800C,   ///< cooldown against immediately rebuilding a debt-demolished type
};

/// Holds the decision `k` until `until` (or longer, if it was held longer already).
inline void ai_hold(AiPlayerState& p, const AiLockKey& k, std::uint64_t until) {
    for (auto& l : p.locks) {
        if (ai_lock_matches(l, k)) {
            l.until = std::max(l.until, until);
            return;
        }
    }
    if (p.locks.size() >= kAiStateMaxLocks) {
        p.locks.erase(
            std::min_element(p.locks.begin(), p.locks.end(),
                             [](const AiLock& a, const AiLock& b) { return a.until < b.until; }));
    }
    p.locks.push_back(AiLock{k.kind, k.city, k.island, k.type, 0, 0, until, 0});
}

/// A success ends the need's run of failures.
inline void ai_lock_clear(AiPlayerState& p, const AiLockKey& k) {
    for (std::size_t i = 0; i < p.locks.size(); ++i) {
        if (ai_lock_matches(p.locks[i], k)) {
            p.locks.erase(p.locks.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
    }
}

/// One more failure of the need (at site x, y, or 0, 0 when none was found). Every
/// `after_fails`-th failure in a row locks the need, each time one step longer.
inline void ai_lock_fail(AiPlayerState& p, const AiLockKey& k, std::int32_t x, std::int32_t y,
                         std::uint64_t tick, const AiLockRule& rule) {
    AiLock* l = nullptr;
    for (auto& e : p.locks) {
        if (ai_lock_matches(e, k)) {
            l = &e;
            break;
        }
    }
    if (l == nullptr) {
        if (p.locks.size() >= kAiStateMaxLocks) {
            // The lock that ends first gives way.
            p.locks.erase(std::min_element(
                p.locks.begin(), p.locks.end(),
                [](const AiLock& a, const AiLock& b) { return a.until < b.until; }));
        }
        AiLock fresh;
        fresh.kind = k.kind;
        fresh.city = k.city;
        fresh.island = k.island;
        fresh.type = k.type;
        p.locks.push_back(fresh);
        l = &p.locks.back();
    }
    l->x = x;
    l->y = y;
    if (l->fails < 255u) {
        ++l->fails;
    }
    const std::uint32_t every = std::max<std::uint32_t>(rule.after_fails, 1u);
    if (l->fails % every == 0u) {
        const std::uint64_t steps =
            std::min<std::uint64_t>(l->fails / every, std::max<std::uint32_t>(rule.max_steps, 1u));
        l->until = tick + steps * rule.ticks;
    }
}

/// Pushes a task; when the stack is full the oldest gives way.
inline void ai_push_task(AiPlayerState& p, const AiTask& t) {
    if (p.tasks.size() >= kAiStateMaxTasks) {
        p.tasks.erase(p.tasks.begin());
    }
    p.tasks.push_back(t);
}

/// A computer player's profile as a scenario sets it (players extension tag 2, "ai_profiles"):
/// the columns of its opponent profile or the keys of its computer record. A player without a
/// record takes a profile from the built-in table, as before.
struct AiProfileRecord {
    std::uint32_t player = 0;
    std::uint8_t typ = 4;        ///< personality 0..7
    std::uint8_t lager = 2;      ///< stock buffer 0..3
    std::uint8_t handel = 3;     ///< bit 0 buy, bit 1 sell
    std::uint8_t transport = 2;  ///< supply between islands 0..3
    std::uint8_t prozente = 20;  ///< trade margin in percent, 5..30
    std::uint8_t kampftyp = 15;  ///< two 2-bit combat switches
    std::uint8_t max_stadt = 5;  ///< most cities 0..8
    std::uint8_t zielgruppe = 3; ///< target inhabitant level 0..4
    friend bool operator==(const AiProfileRecord& a, const AiProfileRecord& b) { // as AiTask
        return a.player == b.player && a.typ == b.typ && a.lager == b.lager &&
               a.handel == b.handel && a.transport == b.transport && a.prozente == b.prozente &&
               a.kampftyp == b.kampftyp && a.max_stadt == b.max_stadt &&
               a.zielgruppe == b.zielgruppe;
    }
};

struct AiProfileTable {
    std::vector<AiProfileRecord> players; ///< by strictly ascending player
    friend bool operator==(const AiProfileTable& a, const AiProfileTable& b) {
        return ai_same(a.players, b.players);
    }

    [[nodiscard]] const AiProfileRecord* find(std::uint32_t player) const {
        for (const auto& p : players) {
            if (p.player == player) {
                return &p;
            }
        }
        return nullptr;
    }
};

template <class A, class T> void ai_profile_fields(A& a, T& p) {
    a.u32(p.player);
    a.u8(p.typ);
    a.u8(p.lager);
    a.u8(p.handel);
    a.u8(p.transport);
    a.u8(p.prozente);
    a.u8(p.kampftyp);
    a.u8(p.max_stadt);
    a.u8(p.zielgruppe);
}

/// Empty when every value is in the range the computer players accept and the players ascend.
[[nodiscard]] inline std::string validate_ai_profile_table(const AiProfileTable& t) {
    for (std::size_t i = 0; i < t.players.size(); ++i) {
        const AiProfileRecord& p = t.players[i];
        if (i != 0 && p.player <= t.players[i - 1].player) {
            return "ai_profiles players must be strictly ascending";
        }
        if (p.typ > 7u || p.lager > 3u || p.handel > 3u || p.transport > 3u || p.prozente < 5u ||
            p.prozente > 30u || p.kampftyp > 15u || p.max_stadt > 8u || p.zielgruppe > 4u) {
            return "ai_profiles value out of range";
        }
    }
    return {};
}

template <class A, class T> void ai_task_fields(A& a, T& t) {
    a.u16(t.kind);
    a.u16(t.city);
    a.u32(t.island);
    a.u32(t.type);
    a.i32(t.x);
    a.i32(t.y);
    a.u64(t.since);
    a.u8(t.tries);
}

template <class A, class T> void ai_lock_fields(A& a, T& l) {
    a.u16(l.kind);
    a.u16(l.city);
    a.u32(l.island);
    a.u32(l.type);
    a.i32(l.x);
    a.i32(l.y);
    a.u64(l.until);
    a.u8(l.fails);
}

template <class A, class T> void ai_player_fields(A& a, T& p) {
    a.u32(p.player);
    a.u16(p.layout);
    a.u64(p.turns);
    ar::seq(a, p.next_tick, 8, [&](auto& t) { a.u64(t); });
    ar::seq(a, p.tasks, 29, [&](auto& t) { ai_task_fields(a, t); });
    ar::seq(a, p.locks, 29, [&](auto& l) { ai_lock_fields(a, l); });
    if (p.layout >= kAiStateLayout2) {
        ar::seq(a, p.reservations, 32, [&](auto& r) {
            a.u16(r.plan);
            a.u16(r.city);
            a.u32(r.island);
            a.i64(r.gold);
            a.u32(r.wood);
            a.u32(r.tools);
            a.u64(r.until);
        });
    }
    if (p.layout >= kAiStateLayout3) {
        const std::size_t elem_bytes = p.layout >= kAiStateLayout4 ? 24u : 18u;
        ar::seq(a, p.relations, elem_bytes, [&](auto& m) {
            a.u32(m.other);
            a.i32(m.trust);
            a.u8(m.last_flags);
            a.u8(m.war_losses);
            a.u64(m.grudge_until);
            if (p.layout >= kAiStateLayout4) {
                a.u8(m.pending_out_mask);
                a.u8(m.decline_count);
                a.i32(m.last_decline_trust);
            }
        });
    }
}

/// Empty when `p` is a valid record of layout 1, 2, 3, or 4.
[[nodiscard]] inline std::string validate_ai_player_state(const AiPlayerState& p) {
    if (p.layout != kAiStateLayout1 && p.layout != kAiStateLayout2 &&
        p.layout != kAiStateLayout3 && p.layout != kAiStateLayout4) {
        return "unknown ai_state layout";
    }
    if (p.layout == kAiStateLayout1 && !p.reservations.empty()) {
        return "ai_state layout 1 holds no reservations";
    }
    if (p.layout < kAiStateLayout3 && !p.relations.empty()) {
        return "ai_state layout below 3 holds no relations";
    }
    if (p.reservations.size() > kAiStateMaxReservations) {
        return "ai_state holds too many reservations";
    }
    if (p.relations.size() > kAiStateMaxRelations) {
        return "ai_state holds too many relations";
    }
    for (const auto& r : p.reservations) {
        if (r.gold < 0) {
            return "ai_state reservation of negative gold";
        }
    }
    for (const auto& m : p.relations) {
        if (m.trust < -100 || m.trust > 100) {
            return "ai_state relation trust out of range";
        }
    }
    if (p.next_tick.size() != static_cast<std::size_t>(AiDomain::Count)) {
        return "ai_state next_tick must hold one tick per domain";
    }
    if (p.tasks.size() > kAiStateMaxTasks || p.locks.size() > kAiStateMaxLocks) {
        return "ai_state holds too many tasks or locks";
    }
    return {};
}

/// Empty when `t` is canonical: valid records in strictly ascending player order.
[[nodiscard]] inline std::string validate_ai_state_table(const AiStateTable& t) {
    for (std::size_t i = 0; i < t.players.size(); ++i) {
        if (i != 0 && t.players[i].player <= t.players[i - 1].player) {
            return "ai_state players must be strictly ascending";
        }
        if (auto e = validate_ai_player_state(t.players[i]); !e.empty()) {
            return e;
        }
    }
    return {};
}

} // namespace anno::sim
