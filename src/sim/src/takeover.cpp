// Taking over a warehouse or a main market (see founding.hpp). The rule is the one of the game's
// own help pages: damage it until it is almost destroyed, then build your own on top while it still
// stands; the buildings in its service area become yours.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <anno/sim/building.hpp>
#include <anno/sim/city_booking.hpp>
#include <anno/sim/city_creation.hpp>
#include <anno/sim/create.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/founding.hpp>
#include <anno/sim/founding_payment.hpp>
#include <anno/sim/market_storage.hpp>
#include <anno/sim/site_checks.hpp>
#include <anno/sim/territory.hpp>
#include <anno/sim/tick.hpp>
#include <anno/sim/world.hpp>

#include "ai_engine.hpp"
#include "scheduler_internal.hpp"

namespace anno::sim {

namespace {

ApplyResult refuse(Reject r) {
    ApplyResult out;
    out.status = r;
    return out;
}

void insert_player(std::vector<PlayerId>& set, PlayerId p) {
    const auto at = std::lower_bound(set.begin(), set.end(), p);
    if (at == set.end() || *at != p) {
        set.insert(at, p);
    }
}

/// Books the running cost of `b` in or out of `city`; false when the accounts refuse it.
bool book(const World& w, City& city, const Building& b, const Player* owner, bool add) {
    if (!w.rules().city_booking) {
        return true;
    }
    const BuildingType* type = w.types().find(b.type);
    if (type == nullptr) {
        return false;
    }
    const auto cost = building_cost(w.types(), *type, b, owner);
    if (!cost) {
        return false;
    }
    const auto next = change_city_cost(city.accounts, cost.value(), add);
    if (!next) {
        return false;
    }
    city.accounts = next.value();
    return true;
}

} // namespace

bool Founding::is_landed_scout(const Figure& f) {
    return f.kind == 717u && !f.parent.valid() && !f.expiry_stamp.has_value();
}

Founding::Target Founding::takeover_target(const World& w, PlayerId me, const Figure& founder,
                                           TypeId type_id, std::int32_t x, std::int32_t y) {
    Target out;
    const Island* island = w.island_at(x, y);
    const BuildingType* type = w.types().find(type_id);
    if (island == nullptr || type == nullptr) {
        return out;
    }
    const Slot idx = island->tile_index(x, y);
    if (idx == kNoSlot) {
        return out;
    }
    const City* city = island->city(CityNo{island->tiles.owner(idx)});
    if (city == nullptr || city->owner == me) {
        return out;
    }
    const Building* b = island->building_at(w.config().layout, city->number, x, y);
    const BuildingType* old = b != nullptr ? w.types().find(b->type) : nullptr;
    // A ship puts a warehouse on a warehouse, a scout a main market on a main market.
    if (old == nullptr || old->prodtype != type->prodtype ||
        footprint(*old, b->rotation) != footprint(*type, b->rotation)) {
        return out;
    }
    out.building = b->id;
    out.x = b->x;
    out.y = b->y;
    out.rotation = b->rotation;
    if (!site::within_range(x, y, founder.pos)) {
        out.reject = Reject::OutOfRange;
    } else if (!ai_detail::players_at_war(w.players(), me, city->owner)) {
        out.reject = Reject::SiteOwned;
    } else if (std::uint64_t{building_current_hp(*b, w.types())} * 4u > old->max_hp) {
        out.reject = Reject::NotWeakened;
    }
    return out;
}

ApplyResult Founding::take_over(World& w, PlayerId me, const FoundCmd& f, const Target& target,
                                const InAdvance* in_advance) {
    if (target.reject != Reject::None) {
        return refuse(target.reject);
    }
    const SimConfig& cfg = w.config_;
    const TypeRegistry& types = *w.types_;
    Player* player = w.players_.find(me);
    Figure* founder = find_figure(w.figures_, f.ship);
    const BuildingType& type = *types.find(f.placement.type);
    Island& island = *w.island_at(target.x, target.y);
    if (island.locked()) {
        return refuse(Reject::IslandLocked);
    }
    const BuildingKey old_key = island.cache.by_id.at(target.building);
    City& loser = *island.city(old_key.city.city);
    Player* loser_player = w.players_.find(loser.owner);
    const Building before = *loser.index.lists[old_key.list].slots[old_key.slot];

    auto pay = payment::prepare(founder->holds, player->money, type);
    if (!pay.ok()) {
        return refuse(Reject::CannotAfford);
    }
    auto kontor = CityCreation::prepare_kontor(w, island.index);
    if (!kontor.ok() || island.next_serial == 0 || island.next_serial == 0xffffffffU) {
        return refuse(Reject::SerialExhausted);
    }
    City* mine = nullptr;
    for (std::optional<City>& c : island.cities) {
        if (c.has_value() && c->owner == me) {
            mine = &*c;
        }
    }
    std::optional<CityPlan> plan;
    if (mine == nullptr) {
        CityRequest req;
        req.island = island.index;
        req.owner = me;
        req.stamp = static_cast<std::uint16_t>(w.clock_.tick());
        if (!w.rules_.city_names.empty()) {
            req.names = std::span<const std::string>(w.rules_.city_names);
        }
        auto prepared = CityCreation::prepare(w, req);
        if (!prepared.ok()) {
            return refuse(prepared.error() == CityRefusal::NoCitySlot ? Reject::NoCitySlot
                                                                      : Reject::BadValue);
        }
        plan = std::move(prepared.value());
    }

    // The service area: the disc this building claims, as far as the loser holds it. Worked out on
    // a copy in which the loser's tiles are free, so the shape is that of every other claim.
    const auto [fw, fh] = footprint(type, before.rotation);
    const territory::Footprint fp{before.x, before.y, fw, fh};
    const std::uint32_t mark = loser.number.v;
    const std::uint64_t tiles = island.tiles.tile_count();
    TileLayer area = island.tiles;
    for (std::uint64_t i = 0; i < tiles; ++i) {
        area.set_owner(i, area.owner(i) == mark ? cfg.neutral_owner : mark);
    }
    std::vector<std::uint8_t> taken(static_cast<std::size_t>(tiles), 0);
    {
        TileLayer claimed = area;
        const std::uint32_t other = mark == 0u ? 1u : 0u;
        static_cast<void>(territory::claim_neutral_disc(claimed, cfg.neutral_owner, other, fp,
                                                        type.action_radius, type.action_radius));
        static_cast<void>(territory::claim_neutral_rect(claimed, cfg.neutral_owner, other, fp));
        for (std::uint64_t i = 0; i < tiles; ++i) {
            taken[static_cast<std::size_t>(i)] =
                area.owner(i) == cfg.neutral_owner && claimed.owner(i) == other ? 1 : 0;
        }
    }
    const auto each_tile = [&](const Building& b, const auto& fn) {
        const auto [w0, h0] = footprint(*types.find(b.type), b.rotation);
        for (std::uint32_t dy = 0; dy < h0; ++dy) {
            for (std::uint32_t dx = 0; dx < w0; ++dx) {
                const Slot at = island.tile_index(b.x + static_cast<std::int32_t>(dx),
                                                  b.y + static_cast<std::int32_t>(dy));
                if (at != kNoSlot) {
                    fn(at);
                }
            }
        }
    };
    // A building goes with the tile it was placed on, whole. Other warehouses and markets stay
    // until they are taken themselves.
    std::vector<BuildingKey> moved;
    for (std::size_t l = 0; l < loser.index.lists.size(); ++l) {
        const auto& slots = loser.index.lists[l].slots;
        for (std::size_t s = 0; s < slots.size(); ++s) {
            if (!slots[s].has_value() || slots[s]->id == before.id ||
                types.find(slots[s]->type) == nullptr) {
                continue;
            }
            const Building& b = *slots[s];
            const Slot at = island.tile_index(b.x, b.y);
            const bool goes = l != cfg.layout.roles.market_list && at != kNoSlot && taken[at] != 0;
            each_tile(b, [&](Slot tile) { taken[tile] = goes ? 1 : 0; });
            if (goes) {
                moved.push_back({old_key.city, static_cast<ListId>(l), static_cast<Slot>(s)});
            }
        }
    }
    // The accounts are the only thing that can still refuse: tried on a copy first.
    {
        City trial = make_city(loser.number, loser.owner, cfg);
        trial.accounts = loser.accounts;
        City gain = make_city(loser.number, me, cfg);
        if (mine != nullptr) {
            gain.accounts = mine->accounts;
        }
        bool ok = book(w, trial, before, loser_player, false) && book(w, gain, before, player, true);
        for (const BuildingKey& k : moved) {
            const Building& b = *loser.index.lists[k.list].slots[k.slot];
            ok = ok && book(w, trial, b, loser_player, false) && book(w, gain, b, player, true);
        }
        if (!ok) {
            return refuse(Reject::CityAccounting);
        }
    }

    // ---- commit ----------------------------------------------------------------------------
    // The workers of the old owner go home for good; the new owner's buildings send out their own.
    {
        std::set<FigureId> workers;
        const auto collect = [&](BuildingId id) {
            for (const auto* index : {&w.figures_.by_home, &w.figures_.by_resident_target}) {
                if (const auto it = index->find(id); it != index->end()) {
                    workers.insert(it->second.begin(), it->second.end());
                }
            }
        };
        collect(before.id);
        for (const BuildingKey& k : moved) {
            collect(loser.index.lists[k.list].slots[k.slot]->id);
        }
        Effects fx;
        for (const FigureId id : workers) {
            if (Figure* g = find_figure(w.figures_, id)) {
                end_figure(w.figures_, *g, static_cast<std::uint32_t>(w.clock_.tick()), fx);
            }
        }
        const std::uint64_t tick =
            in_advance != nullptr ? in_advance->ctx->tick : w.clock_.tick();
        const std::uint32_t t =
            in_advance != nullptr ? in_advance->ctx->t : static_cast<std::uint32_t>(tick);
        Scheduler::merge(w, fx, tick, t, in_advance != nullptr);
    }
    w.extensions_.fires.extinguish(before.id);
    player->money = pay.value().money_after;
    founder->holds = pay.value().holds;
    bool new_city = false;
    if (plan.has_value()) {
        DrawSource* source = in_advance != nullptr && in_advance->draws != nullptr
                                 ? static_cast<DrawSource*>(in_advance->draws)
                                 : nullptr;
        const auto draws_before = source != nullptr ? in_advance->draws->counts
                                                    : std::array<std::uint32_t, kDrawSiteCount>{};
        const auto number = CityCreation::commit(w, *plan, source);
        if (source != nullptr) {
            Effects fx;
            fx.draws = draw_records_between(draws_before, in_advance->draws->counts);
            Scheduler::merge(w, fx, in_advance->ctx->tick, in_advance->ctx->t, true);
        }
        mine = island.city(number.value());
        new_city = true;
    }
    static_cast<void>(remove_building(cfg, w.rules_, types, w.players_, island, old_key,
                                      std::nullopt, w.fisher_enabled()));
    if (w.extensions_.storage_rules.enabled) {
        update_market_storage(loser, cfg, types, false);
    }
    for (const BuildingKey& k : moved) {
        std::optional<Building>& slot = loser.index.lists[k.list].slots[k.slot];
        Building b = std::move(*slot);
        static_cast<void>(book(w, loser, b, loser_player, false));
        static_cast<void>(book(w, *mine, b, player, true));
        loser.index.lists[k.list].remove(k.slot);
        static_cast<void>(mine->index.lists[k.list].insert(std::move(b), SlotParams{cfg.list_min_growth, w.rules_.slot_policy}));
    }
    for (std::uint64_t i = 0; i < tiles; ++i) {
        if (taken[static_cast<std::size_t>(i)] != 0) {
            island.tiles.set_owner(i, mine->number.v);
        }
    }
    static_cast<void>(
        territory::claim_neutral_rect(island.tiles, cfg.neutral_owner, mine->number.v, fp));
    rebuild_island_index(island, cfg, types);

    PlacementRecord rec;
    rec.type = type.id;
    rec.x = before.x;
    rec.y = before.y;
    rec.rotation = before.rotation;
    rec.byte0f = before.byte0f;
    rec.kontor_id = kontor.value().id;
    const auto key = create_building(cfg, w.rules_, types, island, *mine, rec,
                                     static_cast<std::uint32_t>(w.clock_.tick()), nullptr, nullptr,
                                     player);
    static_cast<void>(CityCreation::commit_kontor(w, kontor.value()));
    if (w.extensions_.storage_rules.enabled && !new_city && key.ok()) {
        update_market_storage(*mine, cfg, types, true);
    }
    // Both sides know the new city and its owner.
    insert_player(mine->player_mask, me);
    insert_player(mine->player_mask, loser.owner);
    insert_player(loser.player_mask, me);
    insert_player(island.players_present, me);
    insert_player(player->discovery, loser.owner);
    if (loser_player != nullptr) {
        insert_player(loser_player->discovery, me);
        loser_player->defeat_pending = true;
    }
    ++island.cache.building_revision;

    for (const PlayerId p : {me, loser.owner}) {
        SimEvent ev;
        ev.kind = SimEventKind::Notice;
        ev.tick = w.clock_.tick();
        ev.player = p;
        ev.x = before.x;
        ev.y = before.y;
        ev.code = p == me ? 0x514Eu : 0x514Fu;
        w.host_events_.push(ev);
    }
    ApplyResult out;
    if (!key.ok()) {
        return refuse(key.error()); // the site was a market of the same size a moment ago
    }
    RecordResult rr;
    rr.building = mine->index.lists[key.value().list].slots[key.value().slot]->id;
    out.records.push_back(rr);
    return out;
}

} // namespace anno::sim
