#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <anno/sim/ids.hpp>

namespace anno::sim {

struct ScenarioQuestEntry {
    PlayerId player;
    std::string key;
    std::uint8_t visible = 0;
    friend bool operator==(const ScenarioQuestEntry&, const ScenarioQuestEntry&) = default;
};

struct ScenarioWareLog {
    PlayerId buyer;
    PlayerId seller;
    GoodsId goods = 0;
    std::uint32_t amount_88 = 0;
    friend bool operator==(const ScenarioWareLog&, const ScenarioWareLog&) = default;
};

struct ScenarioTribute {
    PlayerId demander;
    PlayerId payer;
    std::uint32_t gold = 0;
    GoodsId good1 = 0;
    std::uint32_t tons1 = 0;
    GoodsId good2 = 0;
    std::uint32_t tons2 = 0;
    std::uint8_t paid = 0;
    friend bool operator==(const ScenarioTribute&, const ScenarioTribute&) = default;
};

struct ScenarioLossCounter {
    PlayerId player;
    std::uint32_t ships_lost = 0;
    std::uint32_t soldiers_lost = 0;
    friend bool operator==(const ScenarioLossCounter&, const ScenarioLossCounter&) = default;
};

struct ScenarioPionierItem {
    PlayerId player;
    std::uint32_t item_id = 0;
    std::uint8_t active = 0;
    friend bool operator==(const ScenarioPionierItem&, const ScenarioPionierItem&) = default;
};

/// Persistent extended BigBrother scenario state (Script section tag 1).
/// Empty/default (extended == 0) emits 0 bytes so all endless/strict saves keep identical hashes.
struct ScenarioScriptState {
    std::uint8_t extended = 0;
    std::uint8_t outcome = 0; // 0=active, 1=Won, 2=Lost
    PlayerId outcome_player;
    std::uint32_t outcome_code = 0;
    std::int32_t bonus_score = 0;
    std::uint32_t quest_draw_seq = 0;
    std::uint32_t text_seq = 0;
    std::uint8_t last_text_kind = 0; // 0=SHOWTEXT, 1=SHOWMESSAGE, 2=PLAYVIDEO
    std::string last_text_file;
    std::uint32_t alert_seq = 0;
    std::int32_t alert_x = -1;
    std::int32_t alert_y = -1;
    std::uint32_t goto_seq = 0;
    std::int32_t goto_x = -1;
    std::int32_t goto_y = -1;
    std::uint8_t goto_zoom = 0;
    std::vector<ScenarioQuestEntry> quests;
    std::vector<CityRef> frozen_cities;
    std::vector<ScenarioWareLog> ware_logs;
    std::vector<ScenarioTribute> tributes;
    std::vector<ScenarioLossCounter> losses;
    std::vector<ScenarioPionierItem> pionier_items;
    std::vector<PlayerId> suspended_ai;
    std::vector<PlayerId> pirate_attack_all;

    friend bool operator==(const ScenarioScriptState&, const ScenarioScriptState&) = default;

    [[nodiscard]] std::string validate() const {
        if (extended > 1u) {
            return "scenario_script extended must be 0 or 1";
        }
        if (outcome > 2u) {
            return "scenario_script outcome out of range";
        }
        if (last_text_kind > 2u) {
            return "scenario_script last_text_kind out of range";
        }
        if (quests.size() > 1024u || frozen_cities.size() > 256u || ware_logs.size() > 256u ||
            tributes.size() > 64u || losses.size() > 64u || pionier_items.size() > 128u ||
            suspended_ai.size() > 64u || pirate_attack_all.size() > 64u) {
            return "scenario_script table exceeds bound";
        }
        if (last_text_file.size() > 256u) {
            return "scenario_script last_text_file exceeds bound";
        }
        for (const auto& q : quests) {
            if (q.key.size() > 128u || q.visible > 1u) {
                return "scenario_script quest entry invalid";
            }
        }
        for (const auto& t : tributes) {
            if (t.paid > 1u) {
                return "scenario_script tribute paid flag invalid";
            }
        }
        for (const auto& p : pionier_items) {
            if (p.active > 1u) {
                return "scenario_script pionier_item flag invalid";
            }
        }
        return {};
    }

    void record_ware_trade(PlayerId buyer, PlayerId seller, GoodsId goods,
                           std::uint32_t delta_88) {
        if (extended == 0u || buyer == seller || goods == 0u || delta_88 == 0u) {
            return;
        }
        for (auto& wl : ware_logs) {
            if (wl.buyer == buyer && wl.seller == seller && wl.goods == goods) {
                const std::uint64_t next = std::uint64_t{wl.amount_88} + delta_88;
                wl.amount_88 =
                    next > 0xFFFFFFFFULL ? 0xFFFFFFFFU : static_cast<std::uint32_t>(next);
                return;
            }
        }
        if (ware_logs.size() < 256u) {
            ware_logs.push_back({buyer, seller, goods, delta_88});
        }
    }

    void record_ship_loss(PlayerId owner) {
        if (extended == 0u) {
            return;
        }
        for (auto& l : losses) {
            if (l.player == owner) {
                ++l.ships_lost;
                return;
            }
        }
        if (losses.size() < 64u) {
            losses.push_back({owner, 1u, 0u});
        }
    }

    void record_soldier_loss(PlayerId owner) {
        if (extended == 0u) {
            return;
        }
        for (auto& l : losses) {
            if (l.player == owner) {
                ++l.soldiers_lost;
                return;
            }
        }
        if (losses.size() < 64u) {
            losses.push_back({owner, 0u, 1u});
        }
    }

    [[nodiscard]] bool is_city_frozen(CityRef ref) const {
        for (const auto& fc : frozen_cities) {
            if (fc == ref) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool is_ai_suspended(PlayerId p) const {
        for (const auto& sp : suspended_ai) {
            if (sp == p) {
                return true;
            }
        }
        return false;
    }
};

} // namespace anno::sim
