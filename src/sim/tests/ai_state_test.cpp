// The computer players' memory (ai_state.hpp): the task stack and the lock rules of the
// improved AI mode.
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <doctest/doctest.h>

#include <anno/sim/ai_finance.hpp>
#include <anno/sim/ai_state.hpp>
#include <anno/sim/archive.hpp>
#include <anno/sim/city_taxes.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/player.hpp>
#include <anno/sim/scenario_formats.hpp>

namespace sim = anno::sim;

namespace {

constexpr sim::AiLockRule kRule{3u, 100u, 4u};
constexpr sim::AiLockKey kKey{7u, 1u, 2u, 1100u};

} // namespace

TEST_CASE("ai_state locks: every third failure locks the need, each lock a step longer") {
    sim::AiPlayerState p;
    sim::ai_lock_fail(p, kKey, 0, 0, 1000u, kRule);
    sim::ai_lock_fail(p, kKey, 0, 0, 1010u, kRule);
    CHECK_FALSE(sim::ai_locked(p, kKey, 1020u));
    sim::ai_lock_fail(p, kKey, 5, 6, 1020u, kRule);
    REQUIRE(p.locks.size() == 1u);
    CHECK(p.locks[0].fails == 3u);
    CHECK(p.locks[0].x == 5);
    CHECK(p.locks[0].until == 1120u);
    CHECK(sim::ai_locked(p, kKey, 1119u));
    CHECK_FALSE(sim::ai_locked(p, kKey, 1120u));
    // Another city, need or type is not locked.
    CHECK_FALSE(sim::ai_locked(p, sim::AiLockKey{7u, 2u, 2u, 1100u}, 1050u));
    CHECK_FALSE(sim::ai_locked(p, sim::AiLockKey{8u, 1u, 2u, 1100u}, 1050u));
    // Three more failures: the second lock is twice as long; the steps stop at max_steps.
    for (int i = 0; i < 3; ++i) {
        sim::ai_lock_fail(p, kKey, 0, 0, 2000u, kRule);
    }
    CHECK(p.locks[0].until == 2200u);
    for (int i = 0; i < 30; ++i) {
        sim::ai_lock_fail(p, kKey, 0, 0, 3000u, kRule);
    }
    CHECK(p.locks[0].until == 3400u);
    // A success clears the run of failures.
    sim::ai_lock_clear(p, kKey);
    CHECK(p.locks.empty());
    CHECK_FALSE(sim::ai_locked(p, kKey, 3001u));
}

TEST_CASE("ai_state locks and tasks stay within their bounds") {
    sim::AiPlayerState p;
    for (std::uint32_t i = 0; i < sim::kAiStateMaxLocks + 5u; ++i) {
        sim::ai_lock_fail(p, sim::AiLockKey{1u, 0u, 0u, i}, 0, 0, 10u + i,
                          sim::AiLockRule{1u, 50u, 1u});
    }
    CHECK(p.locks.size() == sim::kAiStateMaxLocks);
    CHECK(p.locks.front().type == 5u); // the locks ending first gave way
    for (std::uint32_t i = 0; i < sim::kAiStateMaxTasks + 3u; ++i) {
        sim::AiTask t;
        t.type = i;
        sim::ai_push_task(p, t);
    }
    CHECK(p.tasks.size() == sim::kAiStateMaxTasks);
    CHECK(p.tasks.front().type == 3u); // the oldest tasks gave way
    CHECK(sim::validate_ai_player_state(p).empty());
}

namespace {

std::vector<std::uint8_t> comp_record(const std::vector<std::string>& keys) {
    std::vector<std::uint8_t> b = {12, 0, 0, 0, 3, 0, 0, 0}; // type 12, player 3
    for (const auto& k : keys) {
        b.insert(b.end(), k.begin(), k.end());
        b.push_back(0);
    }
    return b;
}

void put_u32(std::vector<std::uint8_t>& b, std::size_t off, std::uint32_t v) {
    for (std::size_t i = 0; i < 4; ++i) {
        b[off + i] = static_cast<std::uint8_t>(v >> (8 * i));
    }
}

} // namespace

TEST_CASE("ai profiles: computer record keys within range are taken, others ignored") {
    const auto rec = comp_record({"TYP=6", "LAGER=9", "HANDEL=1", "TRANSPORT=3", "PROZENTE=4",
                                  "KAMPFTYP=27", "MAXSTADT=7", "ZIELGRUPPE=4", "CHEATLIMIT=0,0",
                                  "SETTRIBUTSPERRE=18", "NOVALUE="});
    sim::AiProfileRecord p;
    REQUIRE(sim::apply_ai_comp_keys(rec, p));
    CHECK(p.typ == 6u);
    CHECK(p.lager == 2u); // 9 is out of range: the default stays
    CHECK(p.handel == 1u);
    CHECK(p.transport == 3u);
    CHECK(p.prozente == 20u); // 4 is below 5
    CHECK(p.kampftyp == 11u); // the low four bits of 27
    CHECK(p.max_stadt == 7u);
    CHECK(p.zielgruppe == 4u);
    sim::AiProfileRecord q;
    CHECK_FALSE(sim::apply_ai_comp_keys(std::vector<std::uint8_t>{12, 0, 0}, q));
}

TEST_CASE("ai profiles: an opponent profile needs a valid identity") {
    std::vector<std::uint8_t> entry(168, 0);
    put_u32(entry, 0x04, 7);  // TYP
    put_u32(entry, 0x0c, 1);  // LAGER
    put_u32(entry, 0x18, 25); // PROZENTE
    put_u32(entry, 0x24, 15); // KAMPFTYP
    put_u32(entry, 0x2c, 9);  // MAXSTADT, out of range
    sim::AiProfileRecord p;
    CHECK_FALSE(sim::apply_ai_profile_entry(entry, p)); // identity all zero: no profile
    CHECK(p == sim::AiProfileRecord{});
    entry[0x4c] = 0x53;
    REQUIRE(sim::apply_ai_profile_entry(entry, p));
    CHECK(p.typ == 7u);
    CHECK(p.lager == 1u);
    CHECK(p.prozente == 25u);
    CHECK(p.kampftyp == 15u);
    CHECK(p.max_stadt == 5u);
    sim::AiProfileTable t;
    t.players = {p};
    CHECK(sim::validate_ai_profile_table(t).empty());
    t.players[0].prozente = 31;
    CHECK_FALSE(sim::validate_ai_profile_table(t).empty());
}

TEST_CASE("AI subsidy: the original table, for computer players that do not build for free") {
    // AI-FIN-4: computer players below 2 500 gold get 1 375, below 5 000 gold 539; human players
    // and free builders get nothing. The improved mode pays it while kAiSubsidyInImprovedMode.
    sim::Player p;
    p.kind = 12u;
    p.money = 2499;
    CHECK(sim::ai_subsidy_amount(p, false) == 1375);
    p.money = 2500;
    CHECK(sim::ai_subsidy_amount(p, false) == 539);
    p.money = 4999;
    CHECK(sim::ai_subsidy_amount(p, false) == 539);
    p.money = 5000;
    CHECK(sim::ai_subsidy_amount(p, false) == 0);
    p.money = -20000;
    CHECK(sim::ai_subsidy_amount(p, false) == 1375);
    CHECK(sim::ai_subsidy_amount(p, true) == 1375);
    CHECK(sim::ai_subsidy_eligible(p, true));
    CHECK(sim::ai_subsidy_for_gold(4999) == 539);
    CHECK(sim::ai_subsidy_for_gold(5000) == 0);
    p.kind = 13u;
    CHECK(sim::ai_subsidy_amount(p, false) == 1375);
    p.free_build = true;
    CHECK(sim::ai_subsidy_amount(p, false) == 0);
    p.free_build = false;
    p.kind = 8u;
    CHECK(sim::ai_subsidy_amount(p, false) == 0);
}

TEST_CASE("city tax table: a city's own column counts only for the owner who set it") {
    sim::CityTaxTable t;
    t.set(2, 1, 4, 2);
    t.set(0, 3, 1, 0);
    t.set(2, 0, 4, 1);
    REQUIRE(t.cities.size() == 3);
    CHECK(sim::validate_city_tax_table(t).empty());
    CHECK(t.column_for(2, 1, 4, 1, 3) == 2);
    CHECK(t.column_for(0, 3, 1, 1, 3) == 0);
    // Another owner (the city changed hands), an unknown city or a column the goods' table does
    // not have: the world's column.
    CHECK(t.column_for(2, 1, 5, 1, 3) == 1);
    CHECK(t.column_for(9, 9, 4, 1, 3) == 1);
    CHECK(t.column_for(2, 1, 4, 1, 2) == 1);
    t.set(2, 1, 4, sim::CityTaxTable::kClear);
    CHECK(t.find(2, 1) == nullptr);
    CHECK(t.cities.size() == 2);

    sim::CityTaxTable bad = t;
    std::swap(bad.cities[0], bad.cities[1]);
    CHECK_FALSE(sim::validate_city_tax_table(bad).empty());
    bad = t;
    bad.cities[0].column = sim::CityTaxTable::kClear;
    CHECK_FALSE(sim::validate_city_tax_table(bad).empty());
}

TEST_CASE("AI tax policy: reserve step, lowest on a shortage, highest shortly before bankruptcy") {
    // AI-FIN-1, improved mode: three columns (0 low, 1 normal, 2 high).
    CHECK(sim::ai_tax_column(5000, false, 3) == 1);
    CHECK(sim::ai_tax_column(5000, true, 3) == 0);
    CHECK(sim::ai_tax_column(-999, true, 3) == 0);
    CHECK(sim::ai_tax_column(-1001, false, 3) == 2);
    CHECK(sim::ai_tax_column(-1001, true, 3) == 2);
    CHECK(sim::ai_tax_column(5000, false, 1) == 0);
    CHECK(sim::ai_tax_column(-5000, false, 1) == 0);
    CHECK(sim::ai_tax_column(5000, false, 0) == 0);
}

TEST_CASE("AI hold: a held decision lasts until its tick and is extended, never shortened") {
    sim::AiPlayerState p;
    const sim::AiLockKey k{sim::kAiHoldTaxLow, 1u, 2u, 0u};
    sim::ai_hold(p, k, 500u);
    CHECK(sim::ai_locked(p, k, 499u));
    CHECK_FALSE(sim::ai_locked(p, k, 500u));
    sim::ai_hold(p, k, 300u);
    CHECK(sim::ai_locked(p, k, 499u));
    sim::ai_hold(p, k, 900u);
    CHECK(sim::ai_locked(p, k, 899u));
    REQUIRE(p.locks.size() == 1);
    CHECK(p.locks[0].fails == 0);
    CHECK(sim::validate_ai_player_state(p).empty());
}

TEST_CASE("AI budget: net gold per minute from the cities' own accounts") {
    // AI-FIN-2 with the original's periods: a booking every 2 000 ticks (15 a minute), sales
    // decaying by 104/105, a fifteenth of the running costs per booking.
    const sim::SimConfig cfg;
    sim::CityAccounts a;
    a.sales = 105u * 40u; // 40 gold a booking
    a.trade_sales = 105u * 10u;
    a.trade_purchases = 105u * 4u;
    a.civil_cost = 300u; // 20 a booking
    a.military_cost = 150u;
    sim::CityAccounts b;
    b.civil_cost = 45u;
    const std::vector<const sim::CityAccounts*> cities = {&a, nullptr, &b};
    // (40 + 10 - 4 - 30 - 3) * 15 = 195, less the player's upkeep: 75 a period of 2 000 ticks,
    // of which a fifteenth is charged, 15 periods a minute.
    CHECK(sim::ai_net_gold_per_minute(cities, 0u, cfg) == 195);
    CHECK(sim::ai_net_gold_per_minute(cities, 75u, cfg) == 195 - 75);
    CHECK(sim::ai_net_gold_per_minute({}, 0u, cfg) == 0);
    sim::SimConfig broken = cfg;
    broken.economy.period = 0;
    CHECK(sim::ai_net_gold_per_minute(cities, 0u, broken) == 0);
}

TEST_CASE("AI budget: an expensive plan must keep the cushion now, at its yield and in 30 min") {
    // Cushion 1 000 gold, horizon 30 minutes.
    sim::AiBudget b{5000, 0, 0};
    CHECK(sim::ai_budget_allows(b, 4000, 0, 5));
    CHECK_FALSE(sim::ai_budget_allows(b, 4001, 0, 5)); // now
    b.reserved = 1000;
    CHECK_FALSE(sim::ai_budget_allows(b, 3500, 0, 5));
    b = sim::AiBudget{5000, -100, 0};
    CHECK(sim::ai_budget_allows(b, 1000, 0, 5));       // 4000, 3500, 1000
    CHECK_FALSE(sim::ai_budget_allows(b, 1001, 0, 5)); // ends below the cushion
    b = sim::AiBudget{5000, 100, 0};
    CHECK(sim::ai_budget_allows(b, 3000, 160, 5));       // 2000, 2500, 1000
    CHECK_FALSE(sim::ai_budget_allows(b, 3000, 161, 5)); // its upkeep sinks the horizon
    b = sim::AiBudget{1500, -300, 0};
    CHECK_FALSE(sim::ai_budget_allows(b, 0, 0, 2)); // 1500, 900: below at the yield
}

TEST_CASE("AI budget: a player that gets the subsidy counts it as income") {
    // 15 upkeeps a minute. Losing 300 a minute from 6 000 gold, a 3 000 plan ends far below the
    // cushion without the subsidy, but the subsidy (539 below 5 000) holds the gold up.
    sim::AiBudget b{6000, -300, 0};
    CHECK_FALSE(sim::ai_budget_allows(b, 3000, 0, 5));
    b.subsidy_upkeeps_per_minute = 15u;
    CHECK(sim::ai_budget_allows(b, 3000, 0, 5));
    // The cushion still holds right after paying: the subsidy only comes at the next upkeep.
    CHECK_FALSE(sim::ai_budget_allows(b, 5001, 0, 5));
    // A plan whose own running cost outgrows even the subsidy (at most 1 375 x 15 = 20 625 a
    // minute) does not fit.
    CHECK_FALSE(sim::ai_budget_allows(b, 3000, 30000, 5));
}

TEST_CASE("AI memory layout 4: relations and decline memory save, layouts 1-3 still read") {
    sim::AiPlayerState p;
    p.player = 3;
    p.reservations.push_back(sim::AiReservation{sim::kAiPlanColony, 1, 2, 1800, 15, 8, 99000});
    p.relations.push_back(sim::AiRelationMemory{1, -35, 0x19u, 2u, 900000u, 0x02u, 3u, -10});
    CHECK(p.layout == sim::kAiStateLayout4);
    CHECK(sim::validate_ai_player_state(p).empty());
    sim::WriteArchive w;
    sim::ai_player_fields(w, p);
    const auto bytes = w.take();
    sim::ReadArchive r(bytes);
    sim::AiPlayerState q;
    sim::ai_player_fields(r, q);
    CHECK_FALSE(r.failed());
    CHECK(r.remaining() == 0);
    CHECK(q == p);

    sim::AiPlayerState old1;
    old1.layout = sim::kAiStateLayout1;
    old1.turns = 5;
    sim::WriteArchive w1;
    sim::ai_player_fields(w1, old1);
    const auto bytes1 = w1.take();
    sim::AiPlayerState old2 = old1;
    old2.layout = sim::kAiStateLayout2;
    old2.reservations = p.reservations;
    sim::WriteArchive w2;
    sim::ai_player_fields(w2, old2);
    const auto bytes2 = w2.take();
    sim::AiPlayerState old3 = old2;
    old3.layout = sim::kAiStateLayout3;
    old3.relations.push_back(sim::AiRelationMemory{1, -35, 0x19u, 2u, 900000u, 0u, 0u, 0});
    sim::WriteArchive w3;
    sim::ai_player_fields(w3, old3);
    const auto bytes3 = w3.take();
    CHECK(bytes1.size() < bytes2.size());
    CHECK(bytes2.size() < bytes3.size());
    CHECK(bytes3.size() < bytes.size());

    sim::ReadArchive r1(bytes1);
    sim::AiPlayerState q1;
    sim::ai_player_fields(r1, q1);
    CHECK(r1.remaining() == 0);
    CHECK(q1 == old1);
    CHECK(sim::validate_ai_player_state(q1).empty());
    q1.reservations = p.reservations;
    CHECK_FALSE(sim::validate_ai_player_state(q1).empty());

    sim::ReadArchive r2(bytes2);
    sim::AiPlayerState q2;
    sim::ai_player_fields(r2, q2);
    CHECK(r2.remaining() == 0);
    CHECK(q2 == old2);
    CHECK(sim::validate_ai_player_state(q2).empty());
    q2.relations = p.relations;
    CHECK_FALSE(sim::validate_ai_player_state(q2).empty());

    sim::ReadArchive r3(bytes3);
    sim::AiPlayerState q3;
    sim::ai_player_fields(r3, q3);
    CHECK(r3.remaining() == 0);
    CHECK(q3 == old3);
    CHECK(sim::validate_ai_player_state(q3).empty());

    p.reservations[0].gold = -1;
    CHECK_FALSE(sim::validate_ai_player_state(p).empty());
    p.reservations[0].gold = 100;
    p.relations[0].trust = 101;
    CHECK_FALSE(sim::validate_ai_player_state(p).empty());
}

TEST_CASE("AI debt ladder: the steps by gold, and when demolishing beats switching off") {
    CHECK(sim::ai_debt_step(0) == sim::AiDebtStep::None);
    CHECK(sim::ai_debt_step(-1000) == sim::AiDebtStep::None);
    CHECK(sim::ai_debt_step(-1001) == sim::AiDebtStep::SwitchOff);
    CHECK(sim::ai_debt_step(-5000) == sim::AiDebtStep::SwitchOff);
    CHECK(sim::ai_debt_step(-5001) == sim::AiDebtStep::Weigh);
    CHECK(sim::ai_debt_step(-10000) == sim::AiDebtStep::Weigh);
    CHECK(sim::ai_debt_step(-10001) == sim::AiDebtStep::Demolish);
    // Over the 30 minutes of the budget's horizon.
    CHECK(sim::ai_demolish_beats_idle(10, 299));
    CHECK_FALSE(sim::ai_demolish_beats_idle(10, 300));
    CHECK_FALSE(sim::ai_demolish_beats_idle(0, 0));
}

TEST_CASE("AI trade buffer: the use over the trader's round trip and the safety time") {
    // 15 s round trip plus 2 minutes of safety: 2.25 minutes of use, rounded up.
    constexpr std::uint64_t t = 7500u;
    CHECK(sim::ai_trade_buffer_tons(0u, t, 50u) == 4u);           // the minimum
    CHECK(sim::ai_trade_buffer_tons(4u * 256u, t, 50u) == 9u);    // 4 t a minute: 9 t
    CHECK(sim::ai_trade_buffer_tons(8u * 256u, t, 50u) == 18u);   // 8 t a minute: 18 t
    CHECK(sim::ai_trade_buffer_tons(100u * 256u, t, 50u) == 50u); // at most the store
    CHECK(sim::ai_trade_buffer_tons(0u, t, 2u) == 2u);            // a tiny store
    CHECK(sim::ai_trade_buffer_tons(256u, 0u, 50u) == 4u);
}

TEST_CASE("AI fair play: subsidy toggle disables improved subsidy and rivals never get free_build") {
    sim::Player rival;
    rival.kind = 12u;
    rival.money = 100;
    rival.free_build = false;
    CHECK(sim::ai_subsidy_eligible(rival, false, true));
    CHECK(sim::ai_subsidy_eligible(rival, true, true));
    CHECK_FALSE(sim::ai_subsidy_eligible(rival, true, false));
    CHECK(sim::ai_subsidy_amount(rival, true, false) == 0);
    // Original mode ignores ai_subsidy=false (kept for legacy parity).
    CHECK(sim::ai_subsidy_eligible(rival, false, false));

    rival.free_build = true;
    CHECK_FALSE(sim::ai_subsidy_eligible(rival, false, true));
    CHECK_FALSE(sim::ai_subsidy_eligible(rival, true, true));
}
