// The improved mode's memory of a computer player (ai_state.hpp): loaded at the start of its
// turn, rebuilt when the save holds none, and written back at the end of the turn through the
// AI's own command. In the mode "as in the original" nothing happens here.
#include <algorithm>
#include <array>
#include <string_view>

#include "ai_internal.hpp"

namespace anno::sim::ai_detail {

namespace {

/// The need list of the mode "as in the original": the steps of the city build order
/// (run_city_build_waterfall) by the tag each step builds with, in the order they appear there.
/// A need's number is its place in this list plus one; 0 is a build outside the list. New needs
/// go at the end, so the numbers in saved tasks keep their meaning.
constexpr auto kOriginalNeeds = std::to_array<std::string_view>({
    "colony_wood",
    "colony_salt_mine",
    "colony_salt_works",
    "colony_ore_mine",
    "colony_smelter",
    "colony_spices",
    "colony_tobacco_farm",
    "colony_tobacco_factory",
    "colony_silk",
    "colony_indigo",
    "colony_dyeworks",
    "colony_wine",
    "colony_market_expand",
    "colony_quarry",
    "colony_quarry_b",
    "colony_stonemason",
    "p1_fire_brigade",
    "p1_school",
    "p1_doctor",
    "p1_university",
    "p1_library",
    "p2_first_forester",
    "p2_first_hunter",
    "p2_first_fisher",
    "p3_first_market",
    "p3_stand_food",
    "p3_stand_cloth",
    "p3_stand_tobacco_spice",
    "p3_stand_lampoil",
    "p3_stand_clothing",
    "p3_stand_wine",
    "p3_stand_jewelry",
    "p4_chapel",
    "p4_tavern",
    "p4_church",
    "p4_bathhouse",
    "p4_courthouse",
    "p4_theater",
    "p5_house",
    "p5_market_for_houses",
    "p6_forester",
    "p6_hunter",
    "p6_small_farm",
    "p6_fisher",
    "p6_grain_farm",
    "p6_mill",
    "p6_bakery",
    "p6_cattle",
    "p6_butcher",
    "p6_weaver",
    "p6_wool_farm",
    "p6_alc_smallfarm",
    "p6_hops",
    "p6_brewery",
    "p6_sugar",
    "p6_distillery",
    "p6_tannery",
    "p6_quarry",
    "p6_quarry_b",
    "p6_stonemason",
    "p6_salt_mine",
    "p6_salt_works",
    "p6_ore_mine",
    "p6_smelter",
    "p6_smith",
    "p6_hemp",
    "p6_ropemaker",
    "p6_spices",
    "p6_tobacco_farm",
    "p6_tobacco_factory",
    "p6_whaler",
    "p6_whaleoil",
    "p6_trapper",
    "p6_tailor",
    "p6_silk",
    "p6_indigo",
    "p6_dyeworks",
    "p6_winery",
    "p6_herbs",
    "p7_shipyard",
    "p7_fortress",
    "p7_watchtower",
    "p7_weapon_smith",
    "p8_market_expand",
    "p6i_chain",
    "p6i_service",
    "p6i_colony_wood",
    "p6i_colony_chain",
    "p6i_colony_market",
    "p5_aristocrat_house",
    "p7_large_shipyard",
    "p7_cannon_tower",
});

std::uint16_t need_of(const char* reason) {
    if (reason == nullptr) {
        return 0;
    }
    const std::string_view r{reason};
    for (std::size_t i = 0; i < kOriginalNeeds.size(); ++i) {
        if (kOriginalNeeds[i] == r) {
            return static_cast<std::uint16_t>(i + 1u);
        }
    }
    return 0;
}

/// The lock rule of ai_tuning.hpp (kAiLockAfterFails, kAiLockTicks, kAiLockMaxSteps).
constexpr AiLockRule kLockRule{kAiLockAfterFails, kAiLockTicks, kAiLockMaxSteps};

AiLockKey lock_key(const CityCensus& cc, std::uint16_t kind, std::uint32_t type) {
    return AiLockKey{kind, static_cast<std::uint16_t>(cc.ref.city.v), cc.ref.island.v, type};
}

template <class T> bool same_city(const T& t, const CityCensus& cc) {
    return t.island == cc.ref.island.v && t.city == cc.ref.city.v;
}

} // namespace

AiMemoryTurn::AiMemoryTurn(const TickContext& tc, const Player& pl, std::vector<Command>& out)
    : out_(out), issuer_(pl.index), active_(tc.ai_improved && tc.ai_state != nullptr) {
    if (!active_) {
        return;
    }
    difficulty_ = tc.settings.prop2;
    if (const AiPlayerState* saved = tc.ai_state->find(pl.index.v); saved != nullptr) {
        state_ = *saved;
    } else {
        // No memory yet (a new game, or a save from before the improved mode): start from what
        // the world shows; the needs are found again from the cities on this turn.
        state_.player = pl.index.v;
    }
    before_ = state_;
    state_.turns += 1;
}

AiMemoryTurn::~AiMemoryTurn() {
    if (active_ && state_ != before_) {
        out_.push_back(Command{issuer_, make_ai_state_cmd(state_)});
    }
}

} // namespace anno::sim::ai_detail

namespace anno::sim::ai_detail {

void AiMemoryTurn::begin_city(const CityCensus& cc, const TickContext& tc, AiTraceSink* trace) {
    if (!active_ || cc.city == nullptr) {
        return;
    }
    auto& tasks = state_.tasks;
    for (std::size_t i = 0; i < tasks.size();) {
        const AiTask& t = tasks[i];
        if (!same_city(t, cc)) {
            ++i;
            continue;
        }
        bool stands = false;
        for (const auto& list : cc.city->index.lists) {
            for (const auto& slot : list.slots) {
                if (slot.has_value() && slot->type.v == t.type && slot->x == t.x &&
                    slot->y == t.y) {
                    stands = true;
                    break;
                }
            }
            if (stands) {
                break;
            }
        }
        const AiTask done = t;
        tasks.erase(tasks.begin() + static_cast<std::ptrdiff_t>(i));
        if (!stands) {
            emit_trace(trace, tc.tick, issuer_, cc.ref, "task_failed", done.type, done.x, done.y,
                       done.kind != 0u ? kOriginalNeeds[done.kind - 1u].data() : "other");
            ai_lock_fail(state_, lock_key(cc, done.kind, done.type), done.x, done.y, tc.tick,
                         kLockRule);
        }
    }
}

void AiMemoryTurn::placed(const CityCensus& cc, const char* reason, std::uint32_t type,
                          std::int32_t x, std::int32_t y, std::uint64_t tick) {
    if (!active_) {
        return;
    }
    const AiLockKey key = lock_key(cc, need_of(reason), type);
    ai_lock_clear(state_, key); // a placed building ends the need's run of failures
    AiTask t;
    t.kind = key.kind;
    t.city = key.city;
    t.island = key.island;
    t.type = type;
    t.x = x;
    t.y = y;
    t.since = tick;
    ai_push_task(state_, t);
}

bool AiMemoryTurn::locked(const CityCensus& cc, const char* reason, std::uint32_t type,
                          std::uint64_t tick) const {
    return active_ && ai_locked(state_, lock_key(cc, need_of(reason), type), tick);
}

bool AiMemoryTurn::has_build_lock(const CityCensus& cc, std::uint64_t tick) const {
    if (!active_) {
        return false;
    }
    for (const auto& l : state_.locks) {
        if (same_city(l, cc) && l.fails > 0u && l.until > tick) {
            return true;
        }
    }
    return false;
}

void AiMemoryTurn::no_site(const CityCensus& cc, const char* reason, std::uint32_t type,
                           std::uint64_t tick) {
    if (active_) {
        ai_lock_fail(state_, lock_key(cc, need_of(reason), type), 0, 0, tick, kLockRule);
    }
}

bool AiMemoryTurn::due(AiDomain domain, std::uint64_t tick, bool original_due) {
    if (!active_) {
        return original_due;
    }
    static constexpr std::array<std::uint64_t, static_cast<std::size_t>(AiDomain::Count)> kPeriod =
        {kAiCityPeriodTicks, kAiResearchPeriodTicks, kAiTradePeriodTicks, kAiFleetPeriodTicks,
         kAiDiplomacyPeriodTicks};
    const auto d = static_cast<std::size_t>(domain);
    if (tick < state_.next_tick[d]) {
        return false;
    }
    std::uint64_t period = kPeriod[d];
    if (domain == AiDomain::City) {
        if (difficulty_ == 0u) {
            period = kAiEasyCityPeriodTicks;
        } else {
            // Phase E.5: human burst-then-pause city cadence (2000, 2000, 8000 -> 4000 avg).
            period = (state_.turns % kAiCityBurstCycleLen) == 0u ? kAiCityPausePeriodTicks
                                                                 : kAiCityBurstPeriodTicks;
        }
    } else if (difficulty_ == 0u && domain == AiDomain::Trade) {
        period = kAiEasyTradePeriodTicks;
    } else if (difficulty_ == 0u && domain == AiDomain::Diplomacy) {
        period = kAiEasyDiplomacyPeriodTicks;
    } else if ((domain == AiDomain::Research || domain == AiDomain::Fleet) &&
               difficulty_ >= kAiHardestDifficulty) {
        period = kAiHardStrategyPeriodTicks;
    }
    state_.next_tick[d] = tick + period;
    return true;
}

void AiMemoryTurn::hold(const CityCensus& cc, std::uint16_t kind, std::uint64_t until,
                        std::uint32_t type) {
    if (active_) {
        ai_hold(state_, lock_key(cc, kind, type), until);
    }
}

bool AiMemoryTurn::window_passed(const CityCensus& cc, std::uint16_t kind, std::uint32_t type,
                                 std::uint64_t tick, std::uint64_t length) {
    if (!active_) {
        return true;
    }
    const AiLockKey key = lock_key(cc, kind, type);
    for (const auto& l : state_.locks) {
        if (ai_lock_matches(l, key)) {
            if (tick < l.until) {
                return false;
            }
            ai_lock_clear(state_, key);
            return true;
        }
    }
    ai_hold(state_, key, tick + length);
    return false;
}

bool AiMemoryTurn::held(const CityCensus& cc, std::uint16_t kind, std::uint64_t tick) {
    if (!active_) {
        return false;
    }
    const AiLockKey key = lock_key(cc, kind, 0u);
    if (ai_locked(state_, key, tick)) {
        return true;
    }
    ai_lock_clear(state_, key);
    return false;
}

bool AiMemoryTurn::held_type(const CityCensus& cc, std::uint16_t kind, std::uint32_t type,
                             std::uint64_t tick) const {
    return active_ && ai_locked(state_, lock_key(cc, kind, type), tick);
}

void AiMemoryTurn::hold_player(std::uint16_t kind, std::uint32_t type, std::uint64_t until) {
    if (active_) {
        ai_hold(state_, AiLockKey{kind, 0u, 0u, type}, until);
    }
}

bool AiMemoryTurn::player_holds(std::uint16_t kind, std::uint32_t type, std::uint64_t tick) const {
    return active_ && ai_locked(state_, AiLockKey{kind, 0u, 0u, type}, tick);
}

std::optional<std::uint32_t> AiMemoryTurn::player_held(std::uint16_t kind,
                                                       std::uint64_t tick) const {
    if (active_) {
        for (const AiLock& l : state_.locks) {
            if (l.kind == kind && l.city == 0u && l.island == 0u && tick < l.until) {
                return l.type;
            }
        }
    }
    return std::nullopt;
}

void AiMemoryTurn::release_player(std::uint16_t kind) {
    if (active_) {
        std::erase_if(state_.locks, [&](const AiLock& l) {
            return l.kind == kind && l.city == 0u && l.island == 0u;
        });
    }
}

void AiMemoryTurn::set_budget(std::int64_t money, std::int64_t net_per_minute,
                              std::uint32_t subsidy_upkeeps_per_minute, std::uint64_t tick,
                              std::int64_t cushion_override) {
    if (!active_) {
        return;
    }
    budget_.money = money;
    budget_.net_per_minute = net_per_minute;
    budget_.subsidy_upkeeps_per_minute = subsidy_upkeeps_per_minute;
    budget_.horizon_minutes =
        difficulty_ == 0u ? kAiEasyBudgetHorizonMin : kAiBudgetHorizonMinutes;
    budget_.cushion = cushion_override;
    std::erase_if(state_.reservations, [&](const AiReservation& r) { return r.until <= tick; });
}

AiRelationMemory& AiMemoryTurn::relation_memory(std::uint32_t other) {
    if (state_.layout < kAiStateLayout4) {
        state_.layout = kAiStateLayout4;
    }
    for (AiRelationMemory& m : state_.relations) {
        if (m.other == other) {
            return m;
        }
    }
    if (state_.relations.size() >= kAiStateMaxRelations) {
        state_.relations.erase(state_.relations.begin());
    }
    state_.relations.push_back(AiRelationMemory{other, 0, 0u, 0u, 0u, 0u, 0u, 0});
    return state_.relations.back();
}

const AiRelationMemory* AiMemoryTurn::find_relation_memory(std::uint32_t other) const {
    for (const AiRelationMemory& m : state_.relations) {
        if (m.other == other) {
            return &m;
        }
    }
    return nullptr;
}

bool AiMemoryTurn::fits(std::int64_t cost, std::int64_t upkeep_per_minute) const {
    if (!active_) {
        return true;
    }
    AiBudget b = budget_;
    b.reserved = reserved_gold() + spent_;
    return ai_budget_allows(b, cost, upkeep_per_minute, kAiPlanYieldMinutes);
}

void AiMemoryTurn::spend(std::int64_t cost) {
    if (active_) {
        spent_ += cost;
    }
}

void AiMemoryTurn::reserve(AiPlanKind plan, CityRef city, std::int64_t gold, std::uint32_t wood,
                           std::uint32_t tools, std::uint64_t until) {
    if (!active_) {
        return;
    }
    const AiReservation r{plan,          static_cast<std::uint16_t>(city.city.v),
                          city.island.v, std::max<std::int64_t>(gold, 0),
                          wood,          tools,
                          until};
    for (auto& e : state_.reservations) {
        if (e.plan == plan) {
            // A plan under way keeps the time it started with.
            e = AiReservation{r.plan, r.city, r.island, r.gold, r.wood, r.tools, e.until};
            return;
        }
    }
    if (state_.reservations.size() < kAiStateMaxReservations) {
        state_.reservations.push_back(r);
    }
}

void AiMemoryTurn::settle(AiPlanKind plan) {
    if (active_) {
        std::erase_if(state_.reservations, [&](const AiReservation& r) { return r.plan == plan; });
    }
}

bool AiMemoryTurn::reserved(AiPlanKind plan) const {
    return active_ && std::any_of(state_.reservations.begin(), state_.reservations.end(),
                                  [&](const AiReservation& r) { return r.plan == plan; });
}

std::int64_t AiMemoryTurn::reserved_gold() const {
    std::int64_t sum = 0;
    if (active_) {
        for (const auto& r : state_.reservations) {
            sum += r.gold;
        }
    }
    return sum;
}

std::uint32_t AiMemoryTurn::reserved_wood(CityRef city) const {
    std::uint32_t sum = 0;
    if (active_) {
        for (const auto& r : state_.reservations) {
            if (r.island == city.island.v && r.city == city.city.v) {
                sum += r.wood;
            }
        }
    }
    return sum;
}

std::uint32_t AiMemoryTurn::reserved_tools(CityRef city) const {
    std::uint32_t sum = 0;
    if (active_) {
        for (const auto& r : state_.reservations) {
            if (r.island == city.island.v && r.city == city.city.v) {
                sum += r.tools;
            }
        }
    }
    return sum;
}

} // namespace anno::sim::ai_detail
