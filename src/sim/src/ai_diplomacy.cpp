// The computer players' diplomacy.
// Part of the computer-player engine (ai_engine.cpp); ai_internal.hpp holds what
// the parts share.
#include <algorithm>
#include <limits>

#include "ai_internal.hpp"

namespace anno::sim::ai_detail {

/// Diplomatic evaluation (mirrors CFullCompPlayer in mode 0; interactive
/// trust/grudge/decline memory, fair slot rotation, and per-killer loss attribution in improved
/// mode, Phase E.2-E.3 + Review A5/A7).
void run_ai_diplomacy(const TickContext& tc, const SerialWorld& sw, const Player& pl,
                      const AiProfile& prof, const std::vector<CityCensus>& my_cities,
                      AiMemoryTurn& memory, std::vector<Command>& out, AiTraceSink* trace) {
    if (my_cities.empty()) {
        return;
    }
    std::uint32_t my_warships = 0;
    for (const Slot si : sw.figures().ship_slots) {
        const auto& sl = sw.figures().list.slots[si];
        if (sl.has_value() && !sl->expiry_stamp.has_value() && sl->nav.has_value() &&
            sl->owner == pl.index && is_warship_kind(sl->kind)) {
            ++my_warships;
        }
    }
    const AiProfileWeights w = ai_profile_weights(prof);
    const std::uint32_t max_slots = tc.cfg.player_slots;

    if (!tc.ai_improved) {
        for (std::uint32_t other_id = 0u; other_id < max_slots; ++other_id) {
            if (other_id == pl.index.v) {
                continue;
            }
            const Player* other = sw.players().find(PlayerId{other_id});
            if (other == nullptr || other->state != PlayerState::Alive ||
                !is_human_or_ai_kind(other->kind)) {
                continue;
            }
            bool other_has_city = false;
            std::uint32_t other_warships = 0;
            for (std::uint32_t i = 0; i < tc.islands.count() && !other_has_city; ++i) {
                const Island* isl = sw.island(IslandId{i});
                if (isl == nullptr) {
                    continue;
                }
                for (const auto& c : isl->cities) {
                    if (c.has_value() && c->owner == other->index) {
                        other_has_city = true;
                        break;
                    }
                }
            }
            if (!other_has_city) {
                continue;
            }
            for (const Slot si : sw.figures().non_wildlife_slots) {
                const auto& sl = sw.figures().list.slots[si];
                if (sl.has_value() && !sl->expiry_stamp.has_value() && sl->nav.has_value() &&
                    sl->owner == other->index && is_warship_kind(sl->kind)) {
                    ++other_warships;
                }
            }
            const Relation* rel = find_relation(pl, other->index);
            const bool at_war = (rel != nullptr && rel->war != 0);
            const bool has_trade = (rel != nullptr && rel->trade != 0);

            if (at_war) {
                if ((my_warships == 0u && other_warships > 0u) || pl.money < 500) {
                    out.push_back(Command{pl.index, make_diplomacy_cmd(
                                                        {other->index, DiplomacyKind::ProposePeace,
                                                         0u})});
                    emit_trace(trace, tc.tick, pl.index, my_cities[0].ref, "diplomacy_peace",
                               other->index.v, 0, 0, "weak_recovery");
                    return;
                }
            } else if (!has_trade) {
                if (prof.typ <= 4u && (prof.kampftyp & 0x0Cu) <= 4u && tc.tick >= 120000u) {
                    out.push_back(Command{
                        pl.index,
                        make_diplomacy_cmd({other->index, DiplomacyKind::TradeAgreement, 0u})});
                    emit_trace(trace, tc.tick, pl.index, my_cities[0].ref, "diplomacy_trade",
                               other->index.v, 0, 0, prof.name);
                    return;
                }
                if (prof.typ >= 6u && (prof.kampftyp & 0x0Cu) >= 8u &&
                    tc.tick >= kWarEarliestTicks && my_warships >= 2u &&
                    my_warships > other_warships && my_cities[0].tier >= 2u) {
                    out.push_back(Command{
                        pl.index, make_diplomacy_cmd({other->index, DiplomacyKind::DeclareWar, 0u})});
                    emit_trace(trace, tc.tick, pl.index, my_cities[0].ref, "diplomacy_war",
                               other->index.v, 0, 0, prof.name);
                    return;
                }
            }
        }
        return;
    }

    // Improved mode (Phase E.2-E.3 + Review A5/A7):
    // Pass 1 updates EVERY known rival's memory (trust, grudge, decline backoff, per-killer war
    // losses) with no early return; Pass 2 answers ALL pending incoming offers prioritized
    // Peace > Trade > Alliance; Pass 3 issues at most one proactive move in turn-rotated order.
    struct RivalEval {
        const Player* other = nullptr;
        bool at_war = false;
        bool has_trade = false;
        bool has_milit = false;
        std::uint8_t incoming = 0u;
        std::uint8_t outgoing = 0u;
        std::uint32_t other_warships = 0u;
        std::int32_t eff_trust = 0;
        bool grudge = false;
        bool outgunned = false;
        bool loss_reached = false;
        bool winning = false;
        std::uint32_t war_losses = 0u;
        std::uint8_t decline_count = 0u;
        std::int32_t last_decline_trust = 0;
    };
    std::vector<RivalEval> evals;
    std::uint32_t active_rival_wars = 0u;

    for (std::uint32_t other_id = 0u; other_id < max_slots; ++other_id) {
        if (other_id == pl.index.v) {
            continue;
        }
        const Player* other = sw.players().find(PlayerId{other_id});
        if (other == nullptr || other->state != PlayerState::Alive ||
            !is_human_or_ai_kind(other->kind)) {
            continue;
        }
        const Relation* rel = find_relation(pl, other->index);
        const bool at_war = (rel != nullptr && rel->war != 0u);
        const bool has_trade = (rel != nullptr && rel->trade != 0u);
        const bool has_milit = (rel != nullptr && rel->milit != 0u);
        if (at_war) {
            ++active_rival_wars;
        }
        const std::uint8_t incoming = diplomacy_pending_offers(*other, pl.index);
        const std::uint8_t outgoing = diplomacy_pending_offers(pl, other->index);

        // Fair knowledge: know rivals whose island or ship we have sighted, with whom we already
        // hold a diplomatic link/offer, or whom we previously met (saved in Layout 4 memory).
        bool known_rival = at_war || has_trade || has_milit || incoming != 0u ||
                           (memory.active() &&
                            memory.find_relation_memory(other->index.v) != nullptr);
        if (!known_rival) {
            for (std::uint32_t i = 0u; i < tc.islands.count() && !known_rival; ++i) {
                const Island* isl = sw.island(IslandId{i});
                if (isl == nullptr ||
                    !std::binary_search(isl->players_present.begin(), isl->players_present.end(),
                                        pl.index)) {
                    continue;
                }
                for (const auto& c : isl->cities) {
                    if (c.has_value() && c->owner == other->index) {
                        known_rival = true;
                        break;
                    }
                }
            }
        }
        if (!known_rival) {
            for (const Slot si : sw.figures().non_wildlife_slots) {
                const auto& sl = sw.figures().list.slots[si];
                if (sl.has_value() && !sl->expiry_stamp.has_value() && !sl->parent.valid() &&
                    sl->nav.has_value() && sl->owner == other->index &&
                    ship_sighted_by(sw, pl.index, my_cities, *sl)) {
                    known_rival = true;
                    break;
                }
            }
        }
        if (!known_rival) {
            continue;
        }

        // Fair fleet knowledge: count only hostile warships within sight of our ships/cities.
        std::uint32_t other_warships = 0u;
        for (const Slot si : sw.figures().non_wildlife_slots) {
            const auto& sl = sw.figures().list.slots[si];
            if (sl.has_value() && !sl->expiry_stamp.has_value() && !sl->parent.valid() &&
                sl->nav.has_value() && sl->owner == other->index && is_warship_kind(sl->kind) &&
                ship_sighted_by(sw, pl.index, my_cities, *sl)) {
                ++other_warships;
            }
        }

        const std::int32_t att = static_cast<std::int32_t>(diplomacy_attitude(pl, *other));
        std::int32_t saved_trust = 0;
        std::uint64_t grudge_until = 0u;
        std::uint32_t war_losses = 0u;
        std::uint8_t decline_count = 0u;
        std::int32_t last_decline_trust = 0;
        if (memory.active()) {
            AiRelationMemory& rm = memory.relation_memory(other->index.v);
            const bool was_war = (rm.last_flags & kAiRelFlagWar) != 0u;
            const bool was_trade = (rm.last_flags & kAiRelFlagTrade) != 0u;
            const bool was_milit = (rm.last_flags & kAiRelFlagMilit) != 0u;
            std::int32_t trust = rm.trust;
            if (at_war && !was_war) {
                if (was_trade || was_milit) {
                    trust -= kAiBetrayalTrustPenalty;
                    rm.grudge_until = std::max(rm.grudge_until, tc.tick + w.grudge_ticks);
                } else {
                    trust -= kAiWarTrustPenalty;
                }
                rm.pending_out_mask = 0u;
            } else if (!at_war && ((was_trade && !has_trade) || (was_milit && !has_milit))) {
                trust -= kAiCancelTrustPenalty;
                rm.grudge_until = std::max(rm.grudge_until, tc.tick + w.grudge_ticks);
            }
            if (at_war) {
                // A7: exact per-killer ship losses attributed in enhanced_gameplay.cpp (never
                // cross-contaminated by concurrent wars or masked by ship replacements).
                rm.war_losses = diplomacy_war_ship_losses(pl, other->index);
            } else {
                rm.war_losses = 0u;
                if (has_trade && trust < kAiTradeTrustCap) {
                    trust = std::min<std::int32_t>(kAiTradeTrustCap,
                                                   trust + kAiTradeTrustGainPerTurn);
                }
            }
            rm.trust = std::clamp<std::int32_t>(trust, kAiRelTrustMin, kAiRelTrustMax);
            const std::int32_t cur_eff_trust = rm.trust + (att - kAiRelAttitudeNeutral);

            // A5: detect declined outgoing trade/alliance offers and apply exponential backoff +
            // trust-improvement gate so identical refused offers are not re-sent every 20 minutes.
            if (has_trade && (rm.pending_out_mask & kDiplomacyOfferTrade) != 0u) {
                rm.pending_out_mask =
                    static_cast<std::uint8_t>(rm.pending_out_mask & ~kDiplomacyOfferTrade);
                rm.decline_count = 0u;
            } else if (!at_war && !has_trade &&
                       (rm.pending_out_mask & kDiplomacyOfferTrade) != 0u &&
                       (outgoing & kDiplomacyOfferTrade) == 0u) {
                rm.pending_out_mask =
                    static_cast<std::uint8_t>(rm.pending_out_mask & ~kDiplomacyOfferTrade);
                if (rm.decline_count < kAiDeclineMaxCount) {
                    ++rm.decline_count;
                }
                rm.last_decline_trust = cur_eff_trust;
                const std::uint32_t shift =
                    std::min<std::uint32_t>(rm.decline_count, kAiDeclineBackoffMaxShift);
                memory.hold_player(kAiHoldDiplomacyOffer, other->index.v,
                                   tc.tick + (kAiDiplomacyOfferCooldownTicks << shift));
            }
            if (has_milit && (rm.pending_out_mask & kDiplomacyOfferAlliance) != 0u) {
                rm.pending_out_mask =
                    static_cast<std::uint8_t>(rm.pending_out_mask & ~kDiplomacyOfferAlliance);
                rm.decline_count = 0u;
            } else if (!at_war && !has_milit &&
                       (rm.pending_out_mask & kDiplomacyOfferAlliance) != 0u &&
                       (outgoing & kDiplomacyOfferAlliance) == 0u) {
                rm.pending_out_mask =
                    static_cast<std::uint8_t>(rm.pending_out_mask & ~kDiplomacyOfferAlliance);
                if (rm.decline_count < kAiDeclineMaxCount) {
                    ++rm.decline_count;
                }
                rm.last_decline_trust = cur_eff_trust;
                const std::uint32_t shift =
                    std::min<std::uint32_t>(rm.decline_count, kAiDeclineBackoffMaxShift);
                memory.hold_player(kAiHoldDiplomacyOffer, other->index.v,
                                   tc.tick + (kAiDiplomacyOfferCooldownTicks << shift));
            }

            const std::uint8_t cur_flags =
                (at_war ? kAiRelFlagWar : 0u) | (has_trade ? kAiRelFlagTrade : 0u) |
                (has_milit ? kAiRelFlagMilit : 0u) |
                static_cast<std::uint8_t>(
                    std::min<std::uint32_t>(my_warships, kAiRelShipsMask) << kAiRelShipsShift);
            rm.last_flags = cur_flags;
            saved_trust = rm.trust;
            grudge_until = rm.grudge_until;
            war_losses = rm.war_losses;
            decline_count = rm.decline_count;
            last_decline_trust = rm.last_decline_trust;
        }

        const std::int32_t eff_trust = saved_trust + (att - kAiRelAttitudeNeutral);
        const bool grudge = tc.tick < grudge_until;
        const bool outgunned = my_warships == 0u && other_warships > 0u;
        const bool loss_reached = war_losses >= w.loss_tolerance;
        const bool winning =
            my_warships > other_warships && !loss_reached && pl.money >= kAiWarSolventGold;

        evals.push_back(RivalEval{other, at_war, has_trade, has_milit, incoming, outgoing,
                                  other_warships, eff_trust, grudge, outgunned, loss_reached,
                                  winning, war_losses, decline_count, last_decline_trust});
    }

    if (evals.empty()) {
        return;
    }

    auto mark_rel_flag = [&](PlayerId oid, std::uint8_t set_bits, std::uint8_t clear_bits) {
        if (memory.active()) {
            AiRelationMemory& rm = memory.relation_memory(oid.v);
            rm.last_flags = static_cast<std::uint8_t>((rm.last_flags & ~clear_bits) | set_bits);
        }
    };

    const std::size_t rot =
        memory.active() ? static_cast<std::size_t>(memory.state().turns % evals.size()) : 0u;

    // Pass 2: Answer pending incoming offers in priority order Peace > Trade > Alliance, with
    // deterministic turn-rotated tie-breaking so lower slot IDs never starve higher ones.
    bool answered_any = false;
    const auto offer_prio = std::to_array<std::uint8_t>(
        {kDiplomacyOfferPeace, kDiplomacyOfferTrade, kDiplomacyOfferAlliance});
    for (const std::uint8_t offer_bit : offer_prio) {
        for (std::size_t off = 0u; off < evals.size(); ++off) {
            const RivalEval& ev = evals[(rot + off) % evals.size()];
            if (offer_bit == kDiplomacyOfferPeace && (ev.incoming & kDiplomacyOfferPeace) != 0u &&
                ev.at_war) {
                const bool accept = ev.outgunned || ev.loss_reached ||
                                    pl.money < kAiPeaceLowGold ||
                                    (w.peace_eager && (!ev.grudge || !ev.winning)) ||
                                    (!ev.winning && ev.eff_trust >= w.peace_accept_trust) ||
                                    ev.eff_trust >= kAiPeaceAcceptWarlordTrust;
                if (accept) {
                    mark_rel_flag(ev.other->index, 0u, kAiRelFlagWar);
                    out.push_back(Command{
                        pl.index,
                        make_diplomacy_cmd({ev.other->index, DiplomacyKind::ProposePeace, 0u})});
                    emit_trace(trace, tc.tick, pl.index, my_cities[0].ref, "diplomacy_accept_peace",
                               ev.other->index.v, ev.eff_trust, 0, prof.name);
                } else {
                    out.push_back(Command{
                        pl.index,
                        make_diplomacy_cmd({ev.other->index, DiplomacyKind::DeclineOffer, 0u})});
                    emit_trace(trace, tc.tick, pl.index, my_cities[0].ref,
                               "diplomacy_decline_peace", ev.other->index.v, ev.eff_trust, 0,
                               prof.name);
                }
                answered_any = true;
            } else if (offer_bit == kDiplomacyOfferTrade &&
                       (ev.incoming & kDiplomacyOfferTrade) != 0u && !ev.at_war && !ev.has_trade) {
                const bool accept =
                    !ev.grudge && ev.eff_trust >= w.trade_accept_trust && prof.handel != 0u;
                if (accept) {
                    mark_rel_flag(ev.other->index, kAiRelFlagTrade, 0u);
                    out.push_back(Command{
                        pl.index,
                        make_diplomacy_cmd({ev.other->index, DiplomacyKind::TradeAgreement, 0u})});
                    emit_trace(trace, tc.tick, pl.index, my_cities[0].ref, "diplomacy_accept_trade",
                               ev.other->index.v, ev.eff_trust, 0, prof.name);
                } else {
                    out.push_back(Command{
                        pl.index,
                        make_diplomacy_cmd({ev.other->index, DiplomacyKind::DeclineOffer, 0u})});
                    emit_trace(trace, tc.tick, pl.index, my_cities[0].ref,
                               "diplomacy_decline_trade", ev.other->index.v, ev.eff_trust, 0,
                               prof.name);
                }
                answered_any = true;
            } else if (offer_bit == kDiplomacyOfferAlliance &&
                       (ev.incoming & kDiplomacyOfferAlliance) != 0u && !ev.at_war &&
                       !ev.has_milit) {
                const bool accept =
                    !ev.grudge && ev.has_trade && ev.eff_trust >= w.alliance_accept_trust;
                if (accept) {
                    mark_rel_flag(ev.other->index, kAiRelFlagTrade | kAiRelFlagMilit, 0u);
                    out.push_back(Command{
                        pl.index,
                        make_diplomacy_cmd({ev.other->index, DiplomacyKind::Alliance, 0u})});
                    emit_trace(trace, tc.tick, pl.index, my_cities[0].ref,
                               "diplomacy_accept_alliance", ev.other->index.v, ev.eff_trust, 0,
                               prof.name);
                } else {
                    out.push_back(Command{
                        pl.index,
                        make_diplomacy_cmd({ev.other->index, DiplomacyKind::DeclineOffer, 0u})});
                    emit_trace(trace, tc.tick, pl.index, my_cities[0].ref,
                               "diplomacy_decline_alliance", ev.other->index.v, ev.eff_trust, 0,
                               prof.name);
                }
                answered_any = true;
            }
        }
    }
    if (answered_any) {
        return;
    }

    // Pass 3: At most one proactive move, scanning rivals in turn-rotated order.
    const bool solvent_for_war =
        pl.money >= kAiWarSolventGold &&
        (!memory.active() || memory.budget().net_per_minute >= 0 ||
         pl.money >= kAiWarTreasuryOverrideGold) &&
        active_rival_wars < kAiMaxConcurrentWars;

    for (std::size_t off = 0u; off < evals.size(); ++off) {
        const RivalEval& ev = evals[(rot + off) % evals.size()];
        if (ev.at_war) {
            if ((ev.outgunned || ev.loss_reached || pl.money < kAiPeaceLowGold) &&
                (ev.outgoing & kDiplomacyOfferPeace) == 0u) {
                if (ev.outgunned &&
                    pl.money >= kAiPeaceLowGold + static_cast<std::int64_t>(kAiPeaceTributeGold)) {
                    out.push_back(Command{
                        pl.index,
                        make_diplomacy_cmd(
                            {ev.other->index, DiplomacyKind::SendTribute, kAiPeaceTributeGold})});
                    emit_trace(trace, tc.tick, pl.index, my_cities[0].ref, "diplomacy_tribute",
                               ev.other->index.v, static_cast<std::int32_t>(kAiPeaceTributeGold), 0,
                               "buy_peace");
                }
                out.push_back(Command{
                    pl.index,
                    make_diplomacy_cmd({ev.other->index, DiplomacyKind::ProposePeace, 0u})});
                emit_trace(trace, tc.tick, pl.index, my_cities[0].ref, "diplomacy_peace",
                           ev.other->index.v, static_cast<std::int32_t>(ev.war_losses), 0,
                           ev.loss_reached ? "loss_limit" : "weak_recovery");
                return;
            }
        } else if ((ev.has_trade || ev.has_milit) && ev.grudge) {
            out.push_back(Command{
                pl.index, make_diplomacy_cmd({ev.other->index, DiplomacyKind::CancelTreaty, 0u})});
            emit_trace(trace, tc.tick, pl.index, my_cities[0].ref, "diplomacy_cancel",
                       ev.other->index.v, ev.eff_trust, 0, "grudge");
            return;
        } else if (!ev.has_trade) {
            const bool reopen_ok =
                ev.decline_count == 0u ||
                ev.eff_trust >= ev.last_decline_trust + kAiDeclineReopenTrustDelta;
            if (!ev.grudge && prof.handel != 0u && tc.tick >= w.trade_earliest_ticks &&
                ev.eff_trust >= w.trade_propose_trust && reopen_ok &&
                (ev.outgoing & kDiplomacyOfferTrade) == 0u &&
                !memory.player_holds(kAiHoldDiplomacyOffer, ev.other->index.v, tc.tick)) {
                memory.hold_player(kAiHoldDiplomacyOffer, ev.other->index.v,
                                   tc.tick + kAiDiplomacyOfferCooldownTicks);
                if (memory.active()) {
                    memory.relation_memory(ev.other->index.v).pending_out_mask |=
                        kDiplomacyOfferTrade;
                }
                out.push_back(Command{
                    pl.index,
                    make_diplomacy_cmd({ev.other->index, DiplomacyKind::TradeAgreement, 0u})});
                emit_trace(trace, tc.tick, pl.index, my_cities[0].ref, "diplomacy_trade",
                           ev.other->index.v, ev.eff_trust, 0, prof.name);
                return;
            }
            if (w.can_declare_war && solvent_for_war && tc.tick >= kWarEarliestTicks &&
                ev.eff_trust < kAiWarMaxTrust && my_warships >= w.war_min_warships &&
                my_warships > ev.other_warships && my_cities[0].tier >= kAiCitizenTier) {
                out.push_back(Command{
                    pl.index,
                    make_diplomacy_cmd({ev.other->index, DiplomacyKind::DeclareWar, 0u})});
                emit_trace(trace, tc.tick, pl.index, my_cities[0].ref, "diplomacy_war",
                           ev.other->index.v, static_cast<std::int32_t>(my_warships), 0, prof.name);
                return;
            }
        } else if (!ev.has_milit && !ev.grudge && ev.eff_trust >= kAiAllianceProposeTrust &&
                   (ev.decline_count == 0u ||
                    ev.eff_trust >= ev.last_decline_trust + kAiDeclineReopenTrustDelta) &&
                   (ev.outgoing & kDiplomacyOfferAlliance) == 0u &&
                   !memory.player_holds(kAiHoldDiplomacyOffer, ev.other->index.v, tc.tick)) {
            memory.hold_player(kAiHoldDiplomacyOffer, ev.other->index.v,
                               tc.tick + kAiDiplomacyOfferCooldownTicks);
            if (memory.active()) {
                memory.relation_memory(ev.other->index.v).pending_out_mask |=
                    kDiplomacyOfferAlliance;
            }
            out.push_back(Command{
                pl.index, make_diplomacy_cmd({ev.other->index, DiplomacyKind::Alliance, 0u})});
            emit_trace(trace, tc.tick, pl.index, my_cities[0].ref, "diplomacy_alliance",
                       ev.other->index.v, ev.eff_trust, 0, prof.name);
            return;
        }
    }
}

} // namespace anno::sim::ai_detail
