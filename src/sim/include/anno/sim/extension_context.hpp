// Compile-time extension schema; no runtime registration (state.md §9.8).
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include <anno/sim/ai_state.hpp>
#include <anno/sim/city_taxes.hpp>
#include <anno/sim/figure_names.hpp>
#include <anno/sim/freight_receipts.hpp>
#include <anno/sim/gameplay_rules.hpp>
#include <anno/sim/mission_state.hpp>
#include <anno/sim/hunting.hpp>
#include <anno/sim/production_ext.hpp>
#include <anno/sim/scenario_script_state.hpp>
#include <anno/sim/wildlife.hpp>

namespace anno::sim {
// This order is the fixed wire framing, not a gameplay/content limit.
enum class StateSection : std::uint8_t {
    Header,
    ClockRng,
    Settings,
    Ids,
    Players,
    Islands,
    Figures,
    Events,
    TimersMonopoly,
    Script,
    Count
};
struct ExtensionSchemaEntry {
    StateSection section;
    std::uint16_t tag;
    std::string_view name;
    friend bool operator==(const ExtensionSchemaEntry&, const ExtensionSchemaEntry&) = default;
};

template <bool TestRange, class... E> consteval bool valid_extension_list() {
    constexpr std::array<std::uint16_t, sizeof...(E)> tags{E::tag...};
    for (std::size_t i = 0; i < tags.size(); ++i) {
        if (tags[i] == 0 || (tags[i] >= 0xf000) != TestRange || (i != 0 && tags[i] <= tags[i - 1]))
            return false;
    }
    return true;
}
template <bool TestRange, class... E> struct BasicExtensionList {
    static_assert(valid_extension_list<TestRange, E...>(),
                  "extension tags must be nonzero, strictly sorted and in their assigned range");
    static constexpr std::size_t size = sizeof...(E);
    template <class F> static constexpr void visit(F&& f) { (f.template operator()<E>(), ...); }
};
template <class... E> using ExtensionList = BasicExtensionList<false, E...>;
template <class... E> using TestExtensionList = BasicExtensionList<true, E...>;

// Header tag 1 (FISHER-1b): one explicit byte; bool would canonicalize invalid
// saved values before validation could reject them.
struct FisherRules {
    std::uint8_t enabled = 0;
    friend bool operator==(const FisherRules&, const FisherRules&) = default;
};
struct FisherRulesExtension {
    using Payload = FisherRules;
    static constexpr std::uint16_t tag = 1;
    static constexpr const char* name = "fisher_rules";
    static constexpr Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) { return context.fisher_rules; }
    template <class A, class P> static void fields(A& a, P& payload) { a.u8(payload.enabled); }
    static std::string validate(const Payload& payload) {
        return payload.enabled <= 1 ? "" : "enabled must be 0 or 1";
    }
};
// Header tag 2 (ROADS-1): persistent road drag rules; default (enabled = 0) emits 0 bytes.
struct RoadRules {
    std::uint8_t enabled = 0;
    std::uint32_t drag_cap = 40;
    std::uint8_t every_tile_territory = 1;
    std::uint8_t no_downgrade = 1;
    std::uint8_t free_same_family = 1;
    std::uint8_t stop_at_first_refusal = 1;
    std::uint8_t figure_veto = 1;
    friend bool operator==(const RoadRules&, const RoadRules&) = default;
};
struct RoadRulesExtension {
    using Payload = RoadRules;
    static constexpr std::uint16_t tag = 2;
    static constexpr const char* name = "road_rules";
    static constexpr Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) { return context.road_rules; }
    template <class A, class P> static void fields(A& a, P& payload) {
        a.u8(payload.enabled);
        a.u32(payload.drag_cap);
        a.u8(payload.every_tile_territory);
        a.u8(payload.no_downgrade);
        a.u8(payload.free_same_family);
        a.u8(payload.stop_at_first_refusal);
        a.u8(payload.figure_veto);
    }
    static std::string validate(const Payload& payload) {
        if (payload.enabled > 1 || payload.every_tile_territory > 1 || payload.no_downgrade > 1 ||
            payload.free_same_family > 1 || payload.stop_at_first_refusal > 1 ||
            payload.figure_veto > 1) {
            return "road_rules boolean fields must be 0 or 1";
        }
        if (payload.drag_cap == 0) {
            return "drag_cap must be positive";
        }
        if (payload.enabled == 0 && payload != default_value()) {
            return "disabled road_rules must equal default_value()";
        }
        return {};
    }
};
// Header tag 3 (AI-MODE-1): how the computer players play. 0 "as in the original" (default,
// emits 0 bytes, so every older world keeps its bytes and hash), 1 "improved". `subsidy`: 1 pays
// the gold subsidy (default), 0 turns it off in improved mode.
struct AiRules {
    std::uint8_t mode = 0;
    std::uint8_t subsidy = 1;
    friend bool operator==(const AiRules&, const AiRules&) = default;
};
struct AiRulesExtension {
    using Payload = AiRules;
    static constexpr std::uint16_t tag = 3;
    static constexpr const char* name = "ai_rules";
    static constexpr Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) { return context.ai_rules; }
    template <class A, class P> static void fields(A& a, P& payload) {
        a.u8(payload.mode);
        a.u8(payload.subsidy);
    }
    static std::string validate(const Payload& payload) {
        if (payload.mode > 1) {
            return "mode must be 0 (original) or 1 (improved)";
        }
        if (payload.subsidy > 1) {
            return "subsidy must be 0 or 1";
        }
        if (payload.mode == 0 && payload != default_value()) {
            return "original ai_rules must equal default_value()";
        }
        return {};
    }
};
// Header tag 4. Absence preserves pre-existing saves, including legacy Enhanced market growth.
struct StorageRules {
    std::uint8_t enabled = 0;
    friend bool operator==(const StorageRules&, const StorageRules&) = default;
};
struct StorageRulesExtension {
    using Payload = StorageRules;
    static constexpr std::uint16_t tag = 4;
    static constexpr const char* name = "storage_rules";
    static constexpr Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) { return context.storage_rules; }
    template <class A, class P> static void fields(A& a, P& payload) { a.u8(payload.enabled); }
    static std::string validate(const Payload& payload) {
        return payload.enabled <= 1 ? "" : "enabled must be 0 or 1";
    }
};
// Header tag 5 (ROADS-ANY-SIDE): optional setting allowing roads connected to ANY orthogonal
// side/tile of a production or market building to enable goods pickup and delivery. Default
// (any_side = 0) emits 0 bytes so all existing saves and golden hashes stay unchanged.
struct RoadAccessRules {
    std::uint8_t any_side = 0;
    friend bool operator==(const RoadAccessRules&, const RoadAccessRules&) = default;
};
struct RoadAccessRulesExtension {
    using Payload = RoadAccessRules;
    static constexpr std::uint16_t tag = 5;
    static constexpr const char* name = "road_access_rules";
    static constexpr Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) {
        return context.road_access_rules;
    }
    template <class A, class P> static void fields(A& a, P& payload) { a.u8(payload.any_side); }
    static std::string validate(const Payload& payload) {
        return payload.any_side <= 1 ? "" : "any_side must be 0 or 1";
    }
};
// Header tag 6. Only new La Golondrina orders need this switch. Off emits no bytes.
struct GolondrinaRules {
    std::uint8_t enabled = 0;
    friend bool operator==(const GolondrinaRules&, const GolondrinaRules&) = default;
};
struct GolondrinaRulesExtension {
    using Payload = GolondrinaRules;
    static constexpr std::uint16_t tag = 6;
    static constexpr const char* name = "golondrina";
    static constexpr Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) { return context.golondrina; }
    template <class A, class P> static void fields(A& a, P& payload) { a.u8(payload.enabled); }
    static std::string validate(const Payload& payload) {
        return payload.enabled <= 1 ? "" : "enabled must be 0 or 1";
    }
};
// Header tag 7: 4-stage wildlife density multiplier (0=Less, 1=Faithful default, 2=More,
// 3=Very High). Default (1 = Faithful) emits 0 bytes so all existing saves keep exact hashes.
struct WildlifeRules {
    std::uint8_t density = kWildlifeDensityFaithful;
    friend bool operator==(const WildlifeRules&, const WildlifeRules&) = default;
};
struct WildlifeRulesExtension {
    using Payload = WildlifeRules;
    static constexpr std::uint16_t tag = 7;
    static constexpr const char* name = "wildlife_rules";
    static constexpr Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) { return context.wildlife_rules; }
    template <class A, class P> static void fields(A& a, P& payload) { a.u8(payload.density); }
    static std::string validate(const Payload& payload) {
        return payload.density <= kWildlifeDensityMax ? "" : "density must be 0..3";
    }
};
// Header tag 8: accidents and the demolition refund (gameplay_rules.hpp). The default emits 0 bytes.
struct GameplayRulesExtension {
    using Payload = GameplayRules;
    static constexpr std::uint16_t tag = 8;
    static constexpr const char* name = "gameplay_rules";
    static constexpr Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) { return context.gameplay_rules; }
    template <class A, class P> static void fields(A& a, P& payload) {
        a.u8(payload.fires);
        a.u8(payload.droughts);
        a.u8(payload.demolish_refund);
    }
    static std::string validate(const Payload& payload) {
        return payload.valid() ? "" : "fires must be 0..3, droughts 0..1, demolish_refund 0..100";
    }
};
// Header tag 9: what the scenario's script told the game (mission_state.hpp). Empty = 0 bytes.
struct MissionExtension {
    using Payload = MissionState;
    static constexpr std::uint16_t tag = 9;
    static constexpr const char* name = "mission";
    static Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) { return context.mission; }
    template <class A, class P> static void fields(A& a, P& payload) { mission_fields(a, payload); }
    static std::string validate(const Payload& payload) { return validate_mission_state(payload); }
};
// Players tag 1 (AI-STATE-1): the computer players' memory (ai_state.hpp). Empty by default and in
// the "as in the original" AI mode, so it emits 0 bytes there.
struct AiStateExtension {
    using Payload = AiStateTable;
    static constexpr std::uint16_t tag = 1;
    static constexpr const char* name = "ai_state";
    static Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) { return context.ai_state; }
    template <class A, class P> static void fields(A& a, P& payload) {
        ar::seq(a, payload.players, 30, [&](auto& p) { ai_player_fields(a, p); });
    }
    static std::string validate(const Payload& payload) { return validate_ai_state_table(payload); }
};
// Players tag 2 (AI-PROFILES-1): the computer players' profiles a scenario sets (ai_state.hpp).
// Empty for generated worlds and scenarios without profiles, so it emits 0 bytes there.
struct AiProfilesExtension {
    using Payload = AiProfileTable;
    static constexpr std::uint16_t tag = 2;
    static constexpr const char* name = "ai_profiles";
    static Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) { return context.ai_profiles; }
    template <class A, class P> static void fields(A& a, P& payload) {
        ar::seq(a, payload.players, 12, [&](auto& p) { ai_profile_fields(a, p); });
    }
    static std::string validate(const Payload& payload) {
        return validate_ai_profile_table(payload);
    }
};
// Players tag 3. Empty until the first actual automated receipt in an Improved world.
struct FreightReceiptsExtension {
    using Payload = FreightReceipts;
    static constexpr std::uint16_t tag = 3;
    static constexpr const char* name = "freight_receipts";
    static Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) { return context.freight_receipts; }
    template <class A, class P> static void fields(A& a, P& payload) {
        ar::seq(a, payload.entries, 60, [&](auto& r) {
            a.u64(r.warehouse.v);
            a.u32(r.good);
            a.u64(r.ship.v);
            a.u64(r.generation);
            a.u64(r.cycle);
            a.u64(r.last_tick);
            a.u64(r.previous_tick);
            a.u32(r.last_88);
            a.u32(r.previous_88);
        });
    }
    static std::string validate(const Payload& payload) { return payload.validate(); }
};
// Islands tag 1 (AI-FIN-1): the tax column a city's owner chose for it (city_taxes.hpp). Empty
// by default, so it emits 0 bytes until a player sets a city's own rate.
struct CityTaxesExtension {
    using Payload = CityTaxTable;
    static constexpr std::uint16_t tag = 1;
    static constexpr const char* name = "city_taxes";
    static Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) { return context.city_taxes; }
    template <class A, class P> static void fields(A& a, P& payload) {
        ar::seq(a, payload.cities, 13, [&](auto& c) { city_tax_fields(a, c); });
    }
    static std::string validate(const Payload& payload) { return validate_city_tax_table(payload); }
};
// Islands tag 2. Absent for older saves and for worlds without active hunting lodges.
template <> struct EnumInfo<HuntStatus> : ContiguousEnum<8> {};
struct HuntingExtension {
    using Payload = HuntLedger;
    static constexpr std::uint16_t tag = 2;
    static constexpr const char* name = "hunting";
    static Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) { return context.hunting.ledger(); }
    template <class A, class P> static void fields(A& a, P& payload) {
        ar::seq(a, payload.lodges, 89, [&](auto& l) {
            a.u64(l.lodge.v);
            a.u64(l.first_tick);
            a.u64(l.departed);
            a.enumv(l.status);
            for (auto& d : l.deliveries) {
                a.u64(d.tick);
                a.u32(d.food_88);
                a.u32(d.hides_88);
            }
        });
        ar::seq(a, payload.patches, 16, [&](auto& p) {
            a.u32(p.island.v);
            a.u32(p.origin);
            a.u64(p.ready);
        });
    }
    static std::string validate(const Payload& payload) { return payload.validate(); }
};
// Islands tag 3. Older saves have no overrides and all deliveries use the original split.
struct HuntOrdersExtension {
    using Payload = std::vector<HuntOrder>;
    static constexpr std::uint16_t tag = 3;
    static constexpr const char* name = "hunt_orders";
    static Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) { return context.hunting.orders; }
    template <class A, class P> static void fields(A& a, P& payload) {
        ar::seq(a, payload, 18, [&](auto& o) {
            a.u64(o.lodge.v);
            a.boolean(o.enabled.food);
            a.boolean(o.enabled.hides);
            for (auto& d : o.delivered) {
                a.boolean(d.food);
                a.boolean(d.hides);
            }
        });
    }
    static std::string validate(const Payload& payload) { return HuntingState::validate_orders(payload); }
    template <class Context> static std::string validate_context(const Context& context) {
        return context.hunting.validate_deliveries();
    }
};
// Islands tag 4. Sparse real whaling ledger; emits 0 bytes until a whaler boat ticks.
template <> struct EnumInfo<WhalerStatus> : ContiguousEnum<7> {};
struct WhalingExtension {
    using Payload = WhalingState;
    static constexpr std::uint16_t tag = 4;
    static constexpr const char* name = "whaling";
    static Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) { return context.whaling; }
    template <class A, class P> static void fields(A& a, P& payload) {
        ar::seq(a, payload.entries, 73, [&](auto& e) {
            a.u64(e.whaler.v);
            a.u64(e.first_tick);
            a.u64(e.departed);
            a.enumv(e.status);
            for (auto& d : e.deliveries) {
                a.u64(d.tick);
                a.u32(d.blubber_88);
            }
        });
    }
    static std::string validate(const Payload& payload) { return payload.validate(); }
};
// Islands tag 5. Sparse siege arsenal & cannonworks ledger; emits 0 bytes until cannonworks run.
template <> struct EnumInfo<CannonworksStatus> : ContiguousEnum<6> {};
struct SiegeArsenalExtension {
    using Payload = SiegeArsenalState;
    static constexpr std::uint16_t tag = 5;
    static constexpr const char* name = "siege_arsenal";
    static Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) { return context.siege_arsenal; }
    template <class A, class P> static void fields(A& a, P& payload) {
        ar::seq(a, payload.stocks, 16, [&](auto& s) {
            a.u32(s.city.island.v);
            a.u32(s.city.city.v);
            a.u32(s.goods);
            a.u32(s.count);
        });
        ar::seq(a, payload.buildings, 81, [&](auto& b) {
            a.u64(b.building.v);
            a.u64(b.first_tick);
            a.enumv(b.status);
            for (auto& d : b.deliveries) {
                a.u64(d.tick);
                a.u32(d.goods);
                a.u32(d.count);
            }
        });
    }
    static std::string validate(const Payload& payload) { return payload.validate(); }
};
// Islands tag 6. Sparse live sim wildlife, predators & enhanced Hunter lodge state;
// emits 0 bytes in vanilla saves.
template <> struct EnumInfo<HuntPhase> : ContiguousEnum<5> {};
struct WildlifeExtension {
    using Payload = WildlifeState;
    static constexpr std::uint16_t tag = 6;
    static constexpr const char* name = "wildlife";
    static Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) { return context.wildlife; }
    template <class A, class P> static void fields(A& a, P& payload) {
        ar::seq(a, payload.seeded_islands, 4, [&](auto& id) { a.u32(id.v); });
        ar::seq(a, payload.spawns, 28, [&](auto& s) {
            a.u32(s.island.v);
            a.i32(s.x);
            a.i32(s.y);
            a.u64(s.ready_tick);
            a.u64(s.figure.v);
        });
        ar::seq(a, payload.agents, 48, [&](auto& ag) {
            a.u64(ag.figure.v);
            a.u32(ag.island.v);
            a.i32(ag.home_x);
            a.i32(ag.home_y);
            a.u64(ag.prey.v);
            a.u64(ag.corpse_until);
            a.u64(ag.next_hunt_tick);
            a.u32(ag.attack_timer);
        });
        ar::seq(a, payload.lodges, 40, [&](auto& l) {
            a.u64(l.lodge.v);
            a.u32(l.raw);
            a.u32(l.out[0]);
            a.u32(l.out[1]);
            a.u32(l.reserved[0]);
            a.u32(l.reserved[1]);
            a.u32(l.activity[0]);
            a.u32(l.activity[1]);
            a.u32(l.workers_out);
        });
        ar::seq(a, payload.missions, 20, [&](auto& m) {
            a.u64(m.figure.v);
            a.u64(m.prey.v);
            a.enumv(m.phase);
            a.u8(m.repaths);
            a.u16(m.timer);
        });
    }
    static std::string validate(const Payload& payload) { return payload.validate(); }
};
// Islands tag 7: active building fires (sparse; 0 bytes when no building is burning).
struct FireStateExtension {
    using Payload = FireState;
    static constexpr std::uint16_t tag = 7;
    static constexpr const char* name = "fires";
    static Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) { return context.fires; }
    template <class A, class P> static void fields(A& a, P& payload) {
        ar::seq(a, payload.fires, 26, [&](auto& f) {
            a.u64(f.building.v);
            a.u64(f.started_tick);
            a.u64(f.last_tick);
            a.u16(f.intensity);
        });
    }
    static std::string validate(const Payload& payload) { return payload.validate(); }
};
// Islands tag 8: deterministic per-city research queue (0 bytes when empty).
struct QueuedResearch {
    IslandId island;
    CityNo city;
    std::uint8_t research_id = 0;
    friend bool operator==(const QueuedResearch&, const QueuedResearch&) = default;
};
struct ResearchQueueState {
    std::vector<QueuedResearch> entries;
    friend bool operator==(const ResearchQueueState&, const ResearchQueueState&) = default;
    [[nodiscard]] std::string validate() const {
        if (entries.size() > 512u) {
            return "research_queue exceeds 512 entries";
        }
        for (const auto& e : entries) {
            if (e.research_id == 0u) {
                return "research_queue entry has zero research_id";
            }
        }
        return {};
    }
};
struct ResearchQueueExtension {
    using Payload = ResearchQueueState;
    static constexpr std::uint16_t tag = 8;
    static constexpr const char* name = "research_queue";
    static Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) {
        return context.research_queue;
    }
    template <class A, class P> static void fields(A& a, P& payload) {
        ar::seq(a, payload.entries, 9, [&](auto& e) {
            a.u32(e.island.v);
            a.u32(e.city.v);
            a.u8(e.research_id);
        });
    }
    static std::string validate(const Payload& payload) { return payload.validate(); }
};
// Figures tag 1 (U4): player-assigned custom ship/figure names (figure_names.hpp). Empty by
// default, so unmodified saves emit 0 bytes and keep their exact state hash.
struct FigureNamesExtension {
    using Payload = FigureNameTable;
    static constexpr std::uint16_t tag = 1;
    static constexpr const char* name = "figure_names";
    static Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) { return context.figure_names; }
    template <class A, class P> static void fields(A& a, P& payload) {
        ar::seq(a, payload.figures, 16, [&](auto& f) { figure_name_fields(a, f); });
    }
    static std::string validate(const Payload& payload) {
        return validate_figure_name_table(payload);
    }
};
// Script tag 1: persistent extended BigBrother scenario state (quests, briefings, outcome,
// trade logs, tributes, loss counters). Default (extended == 0) emits 0 bytes.
struct ScenarioScriptExtension {
    using Payload = ScenarioScriptState;
    static constexpr std::uint16_t tag = 1;
    static constexpr const char* name = "scenario_script";
    static Payload default_value() { return {}; }
    template <class Context> static auto& state(Context& context) {
        return context.scenario_script;
    }
    template <class A, class P> static void fields(A& a, P& payload) {
        a.u8(payload.extended);
        a.u8(payload.outcome);
        a.u32(payload.outcome_player.v);
        a.u32(payload.outcome_code);
        a.i32(payload.bonus_score);
        a.u32(payload.quest_draw_seq);
        a.u32(payload.text_seq);
        a.u8(payload.last_text_kind);
        a.str(payload.last_text_file);
        a.u32(payload.alert_seq);
        a.i32(payload.alert_x);
        a.i32(payload.alert_y);
        a.u32(payload.goto_seq);
        a.i32(payload.goto_x);
        a.i32(payload.goto_y);
        a.u8(payload.goto_zoom);
        ar::seq(a, payload.quests, 13, [&](auto& q) {
            a.u32(q.player.v);
            a.str(q.key);
            a.u8(q.visible);
        });
        ar::seq(a, payload.frozen_cities, 8, [&](auto& c) {
            a.u32(c.island.v);
            a.u32(c.city.v);
        });
        ar::seq(a, payload.ware_logs, 16, [&](auto& w) {
            a.u32(w.buyer.v);
            a.u32(w.seller.v);
            a.u32(w.goods);
            a.u32(w.amount_88);
        });
        ar::seq(a, payload.tributes, 29, [&](auto& t) {
            a.u32(t.demander.v);
            a.u32(t.payer.v);
            a.u32(t.gold);
            a.u32(t.good1);
            a.u32(t.tons1);
            a.u32(t.good2);
            a.u32(t.tons2);
            a.u8(t.paid);
        });
        ar::seq(a, payload.losses, 12, [&](auto& l) {
            a.u32(l.player.v);
            a.u32(l.ships_lost);
            a.u32(l.soldiers_lost);
        });
        ar::seq(a, payload.pionier_items, 9, [&](auto& p) {
            a.u32(p.player.v);
            a.u32(p.item_id);
            a.u8(p.active);
        });
        ar::seq(a, payload.suspended_ai, 4, [&](auto& p) { a.u32(p.v); });
        ar::seq(a, payload.pirate_attack_all, 4, [&](auto& p) { a.u32(p.v); });
    }
    static std::string validate(const Payload& payload) { return payload.validate(); }
};
struct ExtensionContext {
    FisherRules fisher_rules;
    RoadRules road_rules;
    AiRules ai_rules;
    AiStateTable ai_state;
    AiProfileTable ai_profiles;
    CityTaxTable city_taxes;
    StorageRules storage_rules;
    RoadAccessRules road_access_rules;
    GolondrinaRules golondrina;
    WildlifeRules wildlife_rules;
    GameplayRules gameplay_rules;
    MissionState mission;
    FreightReceipts freight_receipts;
    HuntingState hunting;
    WhalingState whaling;
    SiegeArsenalState siege_arsenal;
    WildlifeState wildlife;
    FireState fires;
    ResearchQueueState research_queue;
    FigureNameTable figure_names;
    ScenarioScriptState scenario_script;
    friend bool operator==(const ExtensionContext&, const ExtensionContext&) = default;
    using Lists =
        std::tuple<ExtensionList<FisherRulesExtension, RoadRulesExtension, AiRulesExtension,
                                 StorageRulesExtension, RoadAccessRulesExtension,
                                 GolondrinaRulesExtension, WildlifeRulesExtension,
                                 GameplayRulesExtension, MissionExtension>,
                   ExtensionList<>, ExtensionList<>, ExtensionList<>,
                   ExtensionList<AiStateExtension, AiProfilesExtension, FreightReceiptsExtension>,
                   ExtensionList<CityTaxesExtension, HuntingExtension, HuntOrdersExtension,
                                 WhalingExtension, SiegeArsenalExtension, WildlifeExtension,
                                 FireStateExtension, ResearchQueueExtension>,
                   ExtensionList<FigureNamesExtension>, ExtensionList<>,
                   ExtensionList<>, ExtensionList<ScenarioScriptExtension>>;
    template <StateSection S> using List = std::tuple_element_t<static_cast<std::size_t>(S), Lists>;
};

template <StateSection Section, class Context, std::size_t N>
constexpr void append_extension_schema(std::array<ExtensionSchemaEntry, N>& out, std::size_t& at) {
    using List = typename Context::template List<Section>;
    List::visit([&]<class E> { out[at++] = {Section, E::tag, E::name}; });
}
template <class Context, std::size_t... I>
consteval auto extension_schema_impl(std::index_sequence<I...>) {
    std::array<ExtensionSchemaEntry,
               (Context::template List<static_cast<StateSection>(I)>::size + ... + 0)>
        out{};
    std::size_t at = 0;
    (append_extension_schema<static_cast<StateSection>(I), Context>(out, at), ...);
    return out;
}
template <class Context> consteval auto extension_schema() {
    return extension_schema_impl<Context>(
        std::make_index_sequence<static_cast<std::size_t>(StateSection::Count)>{});
}
inline constexpr auto kKnownExtensions = extension_schema<ExtensionContext>();
static_assert(
    [] {
        for (const auto& entry : kKnownExtensions)
            if (entry.tag == 0 || entry.tag >= 0xf000)
                return false;
        return true;
    }(),
    "production schema may not expose a test-range tag");
} // namespace anno::sim
