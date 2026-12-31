// World::apply: commands applied between advances. Stage S8
// implements SetSpeed and SetProductionLine; stage S10 Build, Demolish, SetTradeFlag
// and SetTradeSlot (§8.4, §15 S10). A legacy record is never executed (fail closed).
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <type_traits>
#include <variant>
#include <vector>

#include <anno/sim/apply.hpp>
#include <anno/sim/city_booking.hpp>
#include <anno/sim/clock.hpp>
#include <anno/sim/create.hpp>
#include <anno/sim/draw.hpp>
#include <anno/sim/driver.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/founding.hpp>
#include <anno/sim/freight.hpp>
#include <anno/sim/house_tick.hpp>
#include <anno/sim/hunting.hpp>
#include <anno/sim/market_storage.hpp>
#include <anno/sim/mine_source.hpp>
#include <anno/sim/placement.hpp>
#include <anno/sim/road_drag.hpp>
#include <anno/sim/road_shape.hpp>
#include <anno/sim/ship_cargo.hpp>
#include <anno/sim/ship_orders.hpp>
#include <anno/sim/site_checks.hpp>
#include <anno/sim/walk_cells.hpp>
#include <anno/sim/world.hpp>

#include "scheduler_internal.hpp"

namespace anno::sim {

namespace {

/// What the command functions read and write, handed down by Commands::apply (the
/// friend of World). `tick` is the clock's tick: between two advances the tick of the
/// last advance, inside one the tick being advanced to.
struct Env {
    World& w;
    const SimConfig& cfg;
    const Rules& rules;
    const WorldSettings& settings;
    const Seams& seams;
    const TypeRegistry& types;
    PlayerTable& players;
    std::vector<std::optional<Island>>& islands;
    WorldRng& rng;
    std::uint64_t tick;
    const InAdvance* in_advance;
};

/// Switches the line of output `index` of a payload in place and returns its previous state, or
/// nullopt when the payload has no switch for that output (a class without one, or index OOB).
std::optional<bool> switch_line(Payload& payload, std::size_t index, bool on) {
    struct Switch {
        std::size_t index;
        bool on;
        std::optional<bool> operator()(Workshop& w) const {
            const bool prev = w.switched_on;
            w.switched_on = on;
            return prev;
        }
        std::optional<bool> operator()(Farm& f) const {
            const bool prev = f.switched_on;
            f.switched_on = on;
            return prev;
        }
        std::optional<bool> operator()(Mine& m) const {
            const bool prev = m.switched_on;
            m.switched_on = on;
            return prev;
        }
        std::optional<bool> operator()(WeaponsWorkshop& w) const {
            if (index >= w.line_on.size()) {
                return std::nullopt;
            }
            const bool prev = w.line_on[index];
            w.line_on[index] = on;
            return prev;
        }
        std::optional<bool> operator()(SmallFarm& s) const {
            if (index >= s.line_on.size()) {
                return std::nullopt;
            }
            const bool prev = s.line_on[index];
            s.line_on[index] = on;
            return prev;
        }
        std::optional<bool> operator()(Inert&) const { return std::nullopt; }
        std::optional<bool> operator()(Inn&) const { return std::nullopt; }
        std::optional<bool> operator()(Quarry&) const { return std::nullopt; }
        std::optional<bool> operator()(Market&) const { return std::nullopt; }
        std::optional<bool> operator()(House&) const { return std::nullopt; }
    };
    return std::visit(Switch{index, on}, payload);
}

Reject set_speed(const SimConfig& cfg, const Rules& rules, WorldSettings& settings,
                 const Command& c, const SetSpeedCmd& s) {
    if (c.issuer != cfg.host_player) {
        return Reject::NotHost;
    }
    const bool allow_enhanced_mp_4x =
        cfg.multiplayer && rules.forestry_claim_hygiene && s.percent == 400u;
    if (!allow_enhanced_mp_4x && !is_original_speed(s.percent, cfg.multiplayer)) {
        return Reject::BadSpeed;
    }
    settings.speed_percent = s.percent;
    return Reject::None;
}

Reject set_production_line(World& w, const SimConfig& cfg, const TypeRegistry& types,
                           HuntingState& hunting, const Command& c, const SetProductionLineCmd& s) {
    Island* is = w.island_at(s.tile.x, s.tile.y);
    if (is == nullptr) {
        return Reject::UnknownIsland;
    }
    const Slot idx = is->tile_index(s.tile.x, s.tile.y);
    const std::uint32_t owner = is->tiles.owner(idx);
    City* city = owner == cfg.neutral_owner ? nullptr : is->city(CityNo{owner});
    if (city == nullptr) {
        return Reject::UnknownCity;
    }
    if (city->owner != c.issuer) {
        return Reject::NotCityOwner;
    }
    const Building* found = is->building_at(cfg.layout, city->number, s.tile.x, s.tile.y);
    if (found == nullptr) {
        return Reject::NoBuildingAtTile;
    }
    const BuildingType* type = types.find(found->type);
    if (type == nullptr) {
        return Reject::UnknownType;
    }
    Building* b = find_building_mut(*is, found->id);
    if (b == nullptr || s.goods == 0u)
        return Reject::LineNotFound;
    // Mutate in place with stack-only rollback so SetProductionLineCmd performs zero heap
    // allocations (command_apply_test: apply is O(command)).
    const Player* player = w.rules().city_booking ? w.players().find(city->owner) : nullptr;
    std::optional<BuildingCost> before;
    if (w.rules().city_booking) {
        const auto r = building_cost(types, *type, *b, player);
        if (!r) {
            return Reject::CityAccounting;
        }
        before = r.value();
    }
    std::optional<HuntProducts> products;
    bool mutated_inert = false;
    std::optional<bool> prev_inert_active;
    std::size_t switched_idx = 0u;
    std::optional<bool> prev_line_on;
    if (type->cls == RuntimeClass::Hunter) {
        // Enhanced lodges deliver directly into city stock, with no regular production payload.
        auto* inert = std::get_if<Inert>(&b->payload);
        if (!w.rules().forestry_claim_hygiene || !inert || (s.goods != 26u && s.goods != 18u)) {
            return Reject::LineNotFound;
        }
        products = hunting.products(b->id);
        (s.goods == 26u ? products->food : products->hides) = s.on;
        prev_inert_active = inert->financial_active;
        inert->financial_active = products->food || products->hides;
        mutated_inert = true;
    } else if (type->cls == RuntimeClass::Whaler || is_siege_works_building(*type)) {
        auto* inert = std::get_if<Inert>(&b->payload);
        const auto it = std::find(type->output_goods.begin(), type->output_goods.end(), s.goods);
        if (!w.rules().forestry_claim_hygiene || !inert || it == type->output_goods.end()) {
            return Reject::LineNotFound;
        }
        prev_inert_active = inert->financial_active;
        inert->financial_active = s.on;
        mutated_inert = true;
    } else {
        const auto it = std::find(type->output_goods.begin(), type->output_goods.end(), s.goods);
        if (it == type->output_goods.end()) {
            return Reject::LineNotFound;
        }
        switched_idx = static_cast<std::size_t>(it - type->output_goods.begin());
        prev_line_on = switch_line(b->payload, switched_idx, s.on);
        if (!prev_line_on) {
            return Reject::LineNotFound;
        }
    }
    auto rollback = [&]() {
        if (mutated_inert) {
            if (auto* inert = std::get_if<Inert>(&b->payload)) {
                inert->financial_active = prev_inert_active;
            }
        } else if (prev_line_on) {
            static_cast<void>(switch_line(b->payload, switched_idx, *prev_line_on));
        }
    };
    if (w.rules().city_booking) {
        const auto after = building_cost(types, *type, *b, player);
        if (!after) {
            rollback();
            return Reject::CityAccounting;
        }
        if (before.value().active != after.value().active) {
            const auto sub = change_city_cost(city->accounts, before.value(), false);
            if (!sub) {
                rollback();
                return Reject::CityAccounting;
            }
            const auto add = change_city_cost(sub.value(), after.value(), true);
            if (!add) {
                rollback();
                return Reject::CityAccounting;
            }
            city->accounts = add.value();
        }
    }
    if (products) {
        hunting.set_products(b->id, *products);
    }
    return Reject::None;
}

// ---- city-scoped commands ----------------------------------------------------------

/// Whether `bt` is a Library (PRODTYPE 78 / output goods 0x56 BIBLIOTHEK).
bool is_library_type(const BuildingType& bt) {
    return bt.prodtype == 78u || (!bt.output_goods.empty() && bt.output_goods[0] == 0x56u);
}

/// 0 (City::has_university): whether `city` has any live PRODTYPE 73
/// (HOCHSCHULE) building in the public list.
bool city_has_university(const SimConfig& cfg, const TypeRegistry& types, const City& city) {
    const ListId pub = cfg.layout.roles.public_list;
    if (pub >= city.index.lists.size()) {
        return false;
    }
    for (const auto& slot : city.index.lists[pub].slots) {
        if (!slot.has_value()) {
            continue;
        }
        if (const BuildingType* bt = types.find(slot->type); bt != nullptr && bt->prodtype == 73u) {
            return true;
        }
    }
    return false;
}

/// 0 (City::replace_building_type): swap a public building's type in
/// place (preserving BuildingId, slot, position, rotation, and footprint) while keeping
/// city_booking accounts, derived service_counters, footprint tiles, and building_revision in sync.
bool morph_building_type(Env& env, Island& is, City& city, const Player* owner, Building& b,
                         const BuildingType& old_bt, const BuildingType& new_bt) {
    if (old_bt.cls != new_bt.cls || old_bt.width != new_bt.width || old_bt.height != new_bt.height) {
        return false;
    }
    if (!payload_problem(b.payload, new_bt, env.types.class_info(new_bt.cls), env.cfg, env.types)
             .empty()) {
        return false;
    }
    if (env.rules.city_booking) {
        const auto before = building_cost(env.types, old_bt, b, owner);
        const auto after = building_cost(env.types, new_bt, b, owner);
        if (!before || !after) {
            return false;
        }
        const auto sub = change_city_cost(city.accounts, before.value(), false);
        if (!sub) {
            return false;
        }
        const auto add = change_city_cost(sub.value(), after.value(), true);
        if (!add) {
            return false;
        }
        city.accounts = add.value();
    }
    const std::uint32_t bits = std::min<std::uint32_t>(env.cfg.service_bits, 32u);
    for (std::uint32_t bit = 0; bit < bits && bit < city.index.service_counters.size(); ++bit) {
        if (((old_bt.service_mask >> bit) & 1u) != 0u && city.index.service_counters[bit] > 0u) {
            --city.index.service_counters[bit];
        }
        if (((new_bt.service_mask >> bit) & 1u) != 0u) {
            ++city.index.service_counters[bit];
        }
    }
    b.type = new_bt.id;
    std::vector<std::uint64_t> written;
    static_cast<void>(place_object_record(is.tiles, env.types, new_bt, b.x, b.y, b.rotation, 0,
                                          b.byte0f, &written));
    invalidate_claims(is, env.rules, written);
    ++is.cache.building_revision;
    return true;
}

/// a (University placed -> morph Schools 1346->1347) and 8
/// (last University removed -> revert Schools 1347->1346).
void sync_university_school_morphs(Env& env, Island& is, City& city, const Player* owner,
                                   bool to_university) {
    const ListId pub = env.cfg.layout.roles.public_list;
    if (pub >= city.index.lists.size()) {
        return;
    }
    for (auto& slot : city.index.lists[pub].slots) {
        if (!slot.has_value()) {
            continue;
        }
        const BuildingType* bt = env.types.find(slot->type);
        if (bt == nullptr || bt->prodtype != 72u || bt->output_goods.empty()) {
            continue;
        }
        if (to_university && bt->output_goods[0] == 0x50u) {
            const BuildingType* next = env.types.find(TypeId{bt->id.v + 1u});
            if (next != nullptr && next->prodtype == 72u && !next->output_goods.empty() &&
                next->output_goods[0] == 0x51u) {
                static_cast<void>(morph_building_type(env, is, city, owner, *slot, *bt, *next));
            }
        } else if (!to_university && bt->output_goods[0] == 0x51u && bt->id.v > 0u) {
            const BuildingType* prev = env.types.find(TypeId{bt->id.v - 1u});
            if (prev != nullptr && prev->prodtype == 72u && !prev->output_goods.empty() &&
                prev->output_goods[0] == 0x50u) {
                static_cast<void>(morph_building_type(env, is, city, owner, *slot, *bt, *prev));
            }
        }
    }
}

/// The island and city a city-scoped command names, or why not (§8.2 item 3, F9, F11):
/// the island slot must hold an island (UnknownIsland), the city slot a city
/// (UnknownCity), and the city must be the issuer's (NotCityOwner).
struct Target {
    Island* island = nullptr;
    City* city = nullptr;
    Reject status = Reject::None;
};

Target resolve_city(Env& env, const Command& c, CityRef ref) {
    Target t;
    if (!ref.island.valid() || ref.island.v >= env.islands.size() ||
        !env.islands[ref.island.v].has_value()) {
        t.status = Reject::UnknownIsland;
        return t;
    }
    Island& is = *env.islands[ref.island.v];
    City* city = is.city(ref.city);
    if (city == nullptr) {
        t.status = Reject::UnknownCity;
        return t;
    }
    if (city->owner != c.issuer) {
        t.status = Reject::NotCityOwner;
        return t;
    }
    t.island = &is;
    t.city = city;
    return t;
}

/// Runs a Place or Remove seam (Seams::on_placed / on_removed, O-4, O-5) on `b` and
/// merges its Effects at once (C2). Inside an advance the seam gets the advance's
/// context and draw source; between two advances a context at the clock's tick over
/// the world PRNG (its draws are the seam's, like those of every seam). A seam without
/// a function is the default: nothing.
void run_building_seam(Env& env, const Seam<Seams::PlaceHook>& seam, Island& is, City& city,
                       Building& b) {
    if (seam.fn == nullptr) {
        return;
    }
    Effects fx;
    if (env.in_advance != nullptr && env.in_advance->ctx != nullptr &&
        env.in_advance->draws != nullptr) {
        const TickContext& ctx = *env.in_advance->ctx;
        const auto before = env.in_advance->draws->counts;
        seam.fn(seam.ctx, ctx, is, city, b, fx);
        fx.draws = draw_records_between(before, env.in_advance->draws->counts);
        Scheduler::merge(env.w, fx, ctx.tick, ctx.t, true);
        return;
    }
    GlobalDraw global(env.rng);
    CountingDraw draw(global);
    const auto t = static_cast<std::uint32_t>(env.tick);
    TickContext ctx{env.tick,
                    t,
                    env.cfg,
                    env.rules,
                    env.settings,
                    env.types,
                    PlayersView(env.players),
                    IslandsView(env.islands),
                    draw,
                    env.seams};
    ctx.market_storage = env.w.extension_rules().storage_rules.enabled == 1;
    ctx.any_side_road_access = env.w.any_side_road_access();
    ctx.wildlife_density = env.w.wildlife_density();
    ctx.gameplay = env.w.gameplay_rules();
    seam.fn(seam.ctx, ctx, is, city, b, fx);
    Scheduler::merge(env.w, fx, env.tick, t, false);
}

// ---- Build 0x64 (§8.4) -------------------------------------------------------------

/// The placement rule's data for this world: the original constants and the world's enhanced road
/// choices (Rules::road_require_land_level / road_preserve_nonroad_pieces, stream 125).
PlacementParams placement_params(const Rules& rules,
                                 const std::map<std::uint64_t, TypeId>* overlay = nullptr) {
    PlacementParams p;
    p.object_overlay = overlay;
    p.road_require_land_level = rules.road_require_land_level;
    p.road_preserve_nonroad_pieces = rules.road_preserve_nonroad_pieces;
    p.allow_road_piers = rules.forestry_claim_hygiene;
    if (rules.forestry_claim_hygiene) {
        p.mountain_wares.push_back("GOLD");
        p.mountain_wares.push_back("EDELSTEINE");
    }
    return p;
}

/// Whether any building of the island (any city, any list) covers tile `idx`.
bool tile_has_building(const Island& is, std::uint64_t idx) {
    for (const std::vector<std::uint32_t>& grid : is.cache.grids) {
        if (idx < grid.size() && grid[static_cast<std::size_t>(idx)] != 0) {
            return true;
        }
    }
    return false;
}

/// The scratch budget of the atomic dry run (Rules::build_atomic, D8, §8.2 item 5): what
/// the records before the current one would take if they were placed.
struct Budget {
    CityAccounts accounts; // simulated financial history of accepted records
    /// Gold of the earlier records.
    std::int64_t money = 0;
    /// Goods of the earlier records, by goods number.
    std::map<GoodsId, std::uint64_t> goods;
    /// Serials of the earlier records.
    std::uint64_t serials = 0;
    /// Island tile indices the earlier BUILDING records cover.
    std::set<std::uint64_t> tiles;
    /// The type of the tile object an earlier ROAD record writes on a tile (the last record wins,
    /// like the tile layer): the virtual object later records are checked against, so that the dry
    /// run decides like the live run, which reads the written tile (road-placement.md section 5).
    std::map<std::uint64_t, TypeId> objects;
};

/// Enhanced Mode: in-place same-footprint building upgrade pairs:
/// - Market House: 1301 -> 1303 -> 1305 (4x3)
/// - Kontor:       1302 -> 1304 -> 1306 (4x4)
/// - Ore Mine:     1205/1210 -> 1216/1217 (3x4; preserves shared deposit & buffered ore)
/// - Well:         1341 -> 1342 (1x1)
int upgrade_building_tier(std::uint32_t type_id, int& family_out) {
    switch (type_id) {
    case 1301u: family_out = 1; return 1; // Market House I
    case 1303u: family_out = 1; return 2; // Market House II
    case 1305u: family_out = 1; return 3; // Market House III (Markthaupthaus)
    case 1302u: family_out = 2; return 1; // Kontor I
    case 1304u: family_out = 2; return 2; // Kontor II
    case 1306u: family_out = 2; return 3; // Kontor III
    case 1205u:
    case 1210u: family_out = 3; return 1; // Small Ore Mine
    case 1216u:
    case 1217u: family_out = 3; return 2; // Large Ore Mine
    case 1341u: family_out = 4; return 1; // Well
    case 1342u: family_out = 4; return 2; // Deep Well
    default: family_out = 0; return 0;
    }
}

bool is_in_place_upgrade_pair(TypeId old_type, TypeId new_type) {
    int old_fam = 0;
    int new_fam = 0;
    const int old_tier = upgrade_building_tier(old_type.v, old_fam);
    const int new_tier = upgrade_building_tier(new_type.v, new_fam);
    return old_fam != 0 && old_fam == new_fam && new_tier > old_tier;
}

/// One record after validation: the record to create (after an upgrade rewrite), its
/// type, and whether the cost is waived.
struct Checked {
    Reject status = Reject::None;
    /// Type id 0: the record is skipped (D: op 6 skips it, §8.4 step 1).
    bool skip = false;
    const BuildingType* type = nullptr;
    PlacementRecord rec;
    bool free = false;
    /// Identical growing crop already on the tile (or dry tree): no write, no charge (Review #3).
    bool noop = false;
    /// A tile object (a land road): no building record, no serial (MAP-ROAD-1).
    bool tile_object = false;
    bool is_road = false;
    /// Non-invalid when this placement upgrades an existing lower-tier Market/Kontor in place.
    BuildingId replace_building;
    std::optional<CityAccounts> accounts_after;
};

/// Resolves the effective placed crop type for a growing crop/sapling (`prodtype == 226`):
/// wet `type`, its dry variant `HEAD[0x26]`, or `nullptr` if a dry tree cannot be planted.
const BuildingType* resolve_growing_crop_type(const Island& is, const TypeRegistry& types,
                                              const BuildingType& type, std::int32_t x,
                                              std::int32_t y) {
    if (type.prodtype != 226u) {
        return &type;
    }
    const BuildingType* ripe = types.find(TypeId{type.id.v + 1u});
    // Pass growing `type` (not `*ripe`) so HE HEAD[0x13] climate mask matches 6.
    if (ripe != nullptr && site::crop_dry(is, types, x, y, type)) {
        const std::uint32_t dry =
            type.head_raw.size() > 0x27
                ? type.head_raw[0x26] | (std::uint32_t{type.head_raw[0x27]} << 8)
                : 0u;
        const bool tree = !ripe->output_goods.empty() && ripe->output_goods[0] == 0x46u;
        return (dry == 0u || tree) ? nullptr : types.find(TypeId{dry});
    }
    return &type;
}

/// The island tile indices of a footprint that lies on the island.
template <class F>
void for_each_footprint_tile(const Island& is, const BuildingType& type, const PlacementRecord& rec,
                             F&& f) {
    const auto [fw, fh] = footprint(type, rec.rotation);
    const TileLayer& tiles = is.tiles;
    const TileBox box =
        clip_to_layer(tiles.x0(), tiles.y0(), tiles.width(), tiles.height(), rec.x, rec.y, fw, fh);
    for (std::int64_t y = box.y0; y < box.y1; ++y) {
        for (std::int64_t x = box.x0; x < box.x1; ++x) {
            f(static_cast<std::uint64_t>(y * tiles.width() + x));
        }
    }
}

bool same_record(const PlacementRecord& a, const PlacementRecord& b) {
    return a.type == b.type && a.x == b.x && a.y == b.y && a.rotation == b.rotation &&
           a.byte0f == b.byte0f;
}

/// What check_record reads: const views only, so World::check_build_record can run it on a
/// const world (UI-GHOST-1) and apply runs it on the same members.
struct CheckEnv {
    const World& w;
    const SimConfig& cfg;
    const Rules& rules;
    const Seams& seams;
    const TypeRegistry& types;
};

CheckEnv check_env(const Env& env) {
    return CheckEnv{env.w, env.cfg, env.rules, env.seams, env.types};
}

/// Steps 1-6 of §8.4 for one record, read-only. With `budget` (the atomic dry run) the
/// earlier records of the command count as placed: their gold, goods and serials are
/// spent and their tiles taken. When `check_cost` is false (path tail past first refusal),
/// affordability and city-booking budget checks are skipped so pure site validity is tested.
Checked check_record(const CheckEnv& env, const Island& is, const City& city, const Player& owner,
                     const PlacementWire& p, const Budget* budget, bool check_cost = true) {
    Checked out;
    // 1. Type id 0 is skipped (D, §8.4).
    if (p.type.v == 0) {
        out.skip = true;
        return out;
    }
    // The wire bytes 7 and 8 are never read: byte0f of a command-created building is the height
    // the placement rule derives from the terrain at execution time (
    // A1; the original, which trusts the wire byte on its apply path, lets a client build on sea).
    PlacementRecord rec{p.type, p.x, p.y, p.rotation, 0};
    const BuildingType* type = nullptr;
    // A rewrite by Seams::upgrade_rewrite (step 4) is validated again from step 1, once.
    for (bool rewritten = false;;) {
        type = env.types.find(rec.type);
        if (type == nullptr) {
            out.status = Reject::UnknownType; // F4
            return out;
        }
        out.is_road = is_land_road(*type) ||
                      (env.rules.forestry_claim_hygiene && is_road_ramp(*type));
        if (rec.rotation > 3) {
            out.status = Reject::BadRotation; // F4
            return out;
        }
        // PRODTYPE 0 or a number without a list (roads, crops/forests, plazas, walls, decor).
        // Legacy mode supports land roads only; Enhanced Mode also allows planting ROHSTWACHS
        // crops/forests (226), plazas/fences (199..201), walls/gates (257..259), and decor (289..291).
        const bool tile_object = !env.cfg.layout.list_for(type->prodtype).has_value();
        const bool enhanced_tile_object =
            env.rules.forestry_claim_hygiene &&
            (is_road_pier(*type) || is_road_ramp(*type) || is_road_bridge(*type) ||
             type->prodtype == 226u ||
             (type->prodtype >= 199u && type->prodtype <= 201u) ||
             (type->prodtype >= 257u && type->prodtype <= 259u) ||
             (type->prodtype >= 289u && type->prodtype <= 291u));
        if (tile_object && !out.is_road && !enhanced_tile_object) {
            out.status = Reject::Unsupported;
            return out;
        }
        out.tile_object = tile_object;
        // 2. The footprint on the island, on the city's tiles.
        // With road_rules enabled, road drags require every tile to be owned by `city`.
        const Reject owner_reject =
            (out.tile_object && out.is_road && env.w.road_drag_enabled() &&
             env.w.road_rules().every_tile_territory != 0)
                ? footprint_all_owned_rule(is, env.cfg, *type, rec, city.number)
                : footprint_owner_rule(is, env.cfg, *type, rec, city.number);
        if (owner_reject != Reject::None) {
            out.status = owner_reject;
            return out;
        }
        // Buildings first: a tile a building stands on (live) or an earlier record of the
        // atomic dry run takes answers Occupied before any terrain verdict, so the dry run
        // (which writes no tiles) and the live run (where the earlier building's type id is on
        // its tiles) refuse the same record with the same status (ship-placement.md "Precedence").
        // create_building repeats this check (F32), so a validated record cannot fail there even
        // when a placement seam ignores buildings.
        bool taken = false;
        bool budget_taken = false;
        for_each_footprint_tile(is, *type, rec, [&](std::uint64_t idx) {
            if (budget != nullptr && budget->tiles.count(idx) != 0) {
                taken = true;
                budget_taken = true;
            } else if (tile_has_building(is, idx)) {
                taken = true;
            }
        });
        out.replace_building = BuildingId{};
        if (taken && !budget_taken && env.rules.forestry_claim_hygiene && !out.tile_object) {
            // Enhanced Mode: allow in-place Market House (1301->1303->1305) & Kontor
            // (1302->1304->1306) upgrades directly over a single own lower-tier building
            // occupying the exact same footprint.
            int req_fam = 0;
            if (upgrade_building_tier(type->id.v, req_fam) > 1) {
                const auto [new_fw, new_fh] = footprint(*type, rec.rotation);
                const Building* cand =
                    is.building_at(env.cfg.layout, city.number, rec.x, rec.y);
                if (cand != nullptr && is_in_place_upgrade_pair(cand->type, type->id)) {
                    const BuildingType* old_bt = env.types.find(cand->type);
                    if (old_bt != nullptr) {
                        const auto [old_fw, old_fh] = footprint(*old_bt, cand->rotation);
                        if (cand->x == rec.x && cand->y == rec.y && old_fw == new_fw &&
                            old_fh == new_fh) {
                            bool all_same = true;
                            for (std::uint32_t dy = 0; dy < new_fh && all_same; ++dy) {
                                for (std::uint32_t dx = 0; dx < new_fw && all_same; ++dx) {
                                    const Building* at_t = is.building_at(
                                        env.cfg.layout, city.number,
                                        rec.x + static_cast<std::int32_t>(dx),
                                        rec.y + static_cast<std::int32_t>(dy));
                                    if (at_t == nullptr || at_t->id != cand->id) {
                                        all_same = false;
                                    }
                                }
                            }
                            if (all_same) {
                                out.replace_building = cand->id;
                                taken = false;
                            }
                        }
                    }
                }
            }
        }
        if (taken) {
            out.status = Reject::Occupied;
            return out;
        }
        // Enhanced Mode: Whalers require cold/northern waters (Polar/Tundra/Nord, climate <= 2).
        if (env.rules.forestry_claim_hygiene && type->cls == RuntimeClass::Whaler &&
            is.climate > 2u) {
            out.status = Reject::TerrainRefused;
            return out;
        }
        // Enhanced Mode: one Kontor per player per island (prevents accidental duplicate Kontors
        // placed right next to an existing Kontor; additional coastal depots use Markets).
        if (env.rules.forestry_claim_hygiene && type->prodtype == 35u &&
            !out.replace_building.valid()) {
            for (const auto& c_opt : is.cities) {
                if (!c_opt || c_opt->owner != city.owner) {
                    continue;
                }
                for (const auto& list : c_opt->index.lists) {
                    for (const auto& b_opt : list.slots) {
                        if (!b_opt) {
                            continue;
                        }
                        const BuildingType* bt = env.types.find(b_opt->type);
                        if (bt != nullptr && bt->prodtype == 35u) {
                            out.status = Reject::Occupied;
                            return out;
                        }
                    }
                }
            }
        }
        // ROADS-1: no downgrade (dirt over cobblestone refused).
        if (out.tile_object && out.is_road && env.w.road_drag_enabled() &&
            env.w.road_rules().no_downgrade != 0) {
            bool downgrade = false;
            for_each_footprint_tile(is, *type, rec, [&](std::uint64_t idx) {
                std::uint32_t existing_id = is.tiles.object(idx);
                if (budget != nullptr) {
                    if (const auto it = budget->objects.find(idx); it != budget->objects.end()) {
                        existing_id = it->second.v;
                    }
                }
                const BuildingType* existing =
                    existing_id != 0 ? env.types.find(TypeId{existing_id}) : nullptr;
                if (existing != nullptr && is_road_downgrade(*existing, *type)) {
                    downgrade = true;
                }
            });
            if (downgrade) {
                out.status = Reject::Occupied;
                return out;
            }
        }
        // The default rule reads the latest objects through PlacementParams::object_overlay (one
        // view: an earlier record's road supersedes the physical object). A placement seam takes no
        // overlay, so for an installed seam only, the earlier records' objects are tested here
        // against the physical-layer verdict (the pre-MAP-ROAD-CLOSE-2 behaviour, test seams only).
        if (env.seams.placement_rule.fn != nullptr && budget != nullptr &&
            !budget->objects.empty()) {
            bool blocked = false;
            for_each_footprint_tile(is, *type, rec, [&](std::uint64_t idx) {
                const auto it = budget->objects.find(idx);
                const BuildingType* existing =
                    it != budget->objects.end() ? env.types.find(it->second) : nullptr;
                // Only land roads write virtual objects, so R-A3 cannot apply to them.
                blocked = blocked ||
                          (existing != nullptr && site::overlap_with_existing(*type, *existing) !=
                                                      site::Compat::Compatible);
            });
            if (blocked) {
                out.status = Reject::Occupied;
                return out;
            }
        }
        // 3. The placement rule for the EFFECTIVE type (O-27): verdict and the
        // authoritative item height. The default is placement_rule (terrain, class, overlap);
        // the D17 stand-in is only an installed seam.
        std::map<std::uint64_t, TypeId> upgrade_overlay;
        const std::map<std::uint64_t, TypeId>* rule_overlay =
            (budget != nullptr && !budget->objects.empty()) ? &budget->objects : nullptr;
        if (out.replace_building.valid()) {
            if (rule_overlay != nullptr) {
                upgrade_overlay = *rule_overlay;
            }
            for_each_footprint_tile(is, *type, rec, [&](std::uint64_t idx) {
                upgrade_overlay[idx] = TypeId{0};
            });
            rule_overlay = &upgrade_overlay;
        }
        const PlacementResult placed =
            env.seams.placement_rule.fn != nullptr
                ? env.seams.placement_rule.fn(env.seams.placement_rule.ctx, is, env.types, *type,
                                              rec)
                : placement_rule(is, env.types, *type, rec,
                                 placement_params(env.rules, rule_overlay));
        if (placed.reject != Reject::None) {
            out.status = placed.reject;
            return out;
        }
        rec.byte0f = placed.height; // record byte 8, Building::byte0f, every footprint tile
        // 4. The upgrade rewrite ( for PRODTYPE 0x43 / 0x48, O-28; default
        // none).
        if (!rewritten && env.seams.upgrade_rewrite.fn != nullptr) {
            PlacementRecord changed = rec;
            env.seams.upgrade_rewrite.fn(env.seams.upgrade_rewrite.ctx, *type, changed);
            rewritten = true;
            if (!same_record(changed, rec)) {
                rec = changed;
                continue;
            }
        }
        break;
    }
    // SCRIPT1: authoritative apply-time context and exact-type policy. Rewrites
    // must satisfy both requested and effective content requirements.
    for (auto id : {p.type, rec.type}) {
        const auto eligible = env.w.construction_eligibility(city.owner, id);
        if (!eligible.allowed()) {
            out.status = eligible.status == BuildEligibilityStatus::ContextUnavailable
                             ? Reject::PermissionContext
                             : Reject::ConstructionDenied;
            return out;
        }
        // In Anlagen.addon, Aristocrat house variants 584/585 omit INFRAMIN while base 580
        // requires INFRA_STUFE_4F; enforce the base house type's stage gate in Enhanced Mode.
        if (env.rules.forestry_claim_hygiene) {
            if (const BuildingType* bt = env.types.find(id);
                bt != nullptr && bt->cls == RuntimeClass::House && bt->construction.stage == 0 &&
                env.cfg.house_type_stride > 0) {
                const TypeId base_id{id.v - (id.v % env.cfg.house_type_stride)};
                if (base_id != id) {
                    if (const BuildingType* base_bt = env.types.find(base_id);
                        base_bt != nullptr && base_bt->cls == RuntimeClass::House &&
                        base_bt->prodtype == bt->prodtype && base_bt->construction.stage != 0) {
                        const auto base_elig = env.w.construction_eligibility(city.owner, base_id);
                        if (!base_elig.allowed()) {
                            out.status = base_elig.status == BuildEligibilityStatus::ContextUnavailable
                                             ? Reject::PermissionContext
                                             : Reject::ConstructionDenied;
                            return out;
                        }
                    }
                }
            }
        }
        if (p.type == rec.type)
            break;
    }
    // ROADS-1: figure veto per road tile, after
    // City::Build / eligibility (BUILDINGSOBJECTS §10.1 4e-f).
    // footprint() swaps width/height on odd rotation, matching veto::scan_extents.
    if (out.tile_object && out.is_road && env.w.road_drag_enabled() &&
        env.w.road_rules().figure_veto != 0) {
        const auto [fw, fh] = footprint(*type, rec.rotation);
        if (const Reject vr = check_road_figure_veto(env.w, city.owner, rec.x, rec.y, fw, fh);
            vr != Reject::None) {
            out.status = vr;
            return out;
        }
    }
    // 5. Research (Rules::enforce_research, O-30; default off: the original has no
    // sim-side research gate on Build). Respects free_build and multi-research unlocks
    // (type->construction.research_any, e.g. Gunsmith unlocked by either Ship Cannons or Musket).
    if (env.rules.enforce_research && !owner.free_build && !env.rules.free_build_cheat &&
        type->research_id != 0) {
        bool ok_res = owner.research.researched(type->research_id);
        if (!ok_res) {
            for (const std::uint32_t alt : type->construction.research_any) {
                if (alt != 0 && owner.research.researched(alt)) {
                    ok_res = true;
                    break;
                }
            }
        }
        if (!ok_res) {
            out.status = Reject::NotResearched;
            return out;
        }
    }
    // 7: placing a School (PRODTYPE 72, WARE=SCHULE 0x50) in a city that
    // already has a University (PRODTYPE 73) upgrades it to its +1 HOCHSCHULE variant (1346->1347).
    if (!out.tile_object && env.rules.forestry_claim_hygiene && type->prodtype == 72u &&
        !type->output_goods.empty() && type->output_goods[0] == 0x50u &&
        city_has_university(env.cfg, env.types, city)) {
        const BuildingType* upgraded = env.types.find(TypeId{type->id.v + 1u});
        if (upgraded != nullptr && upgraded->prodtype == 72u && upgraded->width == type->width &&
            upgraded->height == type->height && !upgraded->output_goods.empty() &&
            upgraded->output_goods[0] == 0x51u) {
            rec.type = upgraded->id;
            type = upgraded;
        }
    }
    // No deposit test here: the original has none at mine placement (
    // section 22: the island predicate reads no ore object; the production step binds). A mine at a
    // legal site with no ore in reach is accepted, charged and created unbound (owner decision
    // 2026-11-07, replacing policy B). A host that wants to warn first calls
    // mine_site_deposit_in_reach (mine_facts.hpp), which is read-only.
    // The serial the creation takes (create_building refuses 0 and 0xffffffff). A tile object
    // takes none.
    const std::uint64_t serials_before = budget != nullptr ? budget->serials : 0;
    if (!out.tile_object &&
        (is.next_serial == 0 || std::uint64_t{is.next_serial} + serials_before >= 0xffffffffU)) {
        out.status = Reject::SerialExhausted;
        return out;
    }
    // 6. Affordability, read-only, against the state the earlier records
    // left (D8). Waived by the owner's free-build flag (D owner slot +0x9c(7), O-9) and
    // by Rules::free_build_cheat (F13: the original's free-build flag 0x2000000 came from
    // the payload; here it is a hashed session rule, never a wire field; OQ-125). A waiver
    // skips the check and the charge (I: "cost waiver"; OQ-126).
    bool same_family_free = false;
    if (check_cost && out.tile_object && out.is_road && env.w.road_drag_enabled() &&
        env.w.road_rules().free_same_family != 0) {
        bool any_tile = false;
        bool all_same_family = true;
        for_each_footprint_tile(is, *type, rec, [&](std::uint64_t idx) {
            any_tile = true;
            std::uint32_t existing_id = is.tiles.object(idx);
            if (budget != nullptr) {
                if (const auto it = budget->objects.find(idx); it != budget->objects.end()) {
                    existing_id = it->second.v;
                }
            }
            const BuildingType* existing =
                existing_id != 0 ? env.types.find(TypeId{existing_id}) : nullptr;
            if (existing == nullptr || !same_road_family(*existing, *type)) {
                all_same_family = false;
            }
        });
        same_family_free = any_tile && all_same_family;
    }
    // Review #3: Re-planting the exact same growing crop/sapling on a tile that already holds it
    // (e.g. delayed MP echo or repeated F/sheaf click) is an idempotent 0-cost no-op.
    if (out.tile_object && type->prodtype == 226u) {
        const BuildingType* eff_crop =
            resolve_growing_crop_type(is, env.types, *type, rec.x, rec.y);
        if (eff_crop == nullptr) {
            out.noop = true;
        } else {
            const Slot ti = is.tile_index(rec.x, rec.y);
            if (ti != kNoSlot) {
                std::uint32_t cur_obj = is.tiles.object(ti);
                if (budget != nullptr) {
                    if (const auto bit = budget->objects.find(ti); bit != budget->objects.end()) {
                        cur_obj = bit->second.v;
                    }
                }
                if (cur_obj == eff_crop->id.v) {
                    out.noop = true;
                }
            }
        }
    }
    out.free = env.rules.free_build_cheat || owner.free_build || same_family_free || out.noop;
    if (check_cost && !out.free) {
        const std::int64_t gold_before = budget != nullptr ? budget->money : 0;
        if (owner.money < gold_before + std::int64_t{type->cost_gold}) {
            out.status = Reject::CannotAfford;
            return out;
        }
        // The goods per goods number: a type may name one goods twice (the registry does
        // not refuse it), and the sum must be in stock.
        std::map<GoodsId, std::uint64_t> need;
        for (const CostEntry& cost : type->cost_goods) {
            // A cost goods outside the charged goods (validate_against refuses such a
            // registry) or the warehouse cannot be paid.
            if (cost.goods < env.cfg.build_goods_first ||
                cost.goods - env.cfg.build_goods_first >= city.build_goods.size() ||
                cost.goods >= city.stock.stock.size()) {
                out.status = Reject::CannotAfford;
                return out;
            }
            need[cost.goods] += cost.amount_88;
        }
        for (const auto& [goods, amount] : need) {
            std::uint64_t used = 0;
            if (budget != nullptr) {
                const auto it = budget->goods.find(goods);
                used = it != budget->goods.end() ? it->second : 0;
            }
            if (used + amount > city.stock.stock[goods]) {
                out.status = Reject::CannotAfford;
                return out;
            }
        }
    }
    // 7. MAP-POP-CLOSE-1 G1: with the live House update, a house whose group has an unsupported
    // first-assignment domain is refused here, before any draw, charge or serial (the dry run of an
    // atomic command draws nothing; create_building repeats the check).
    if (const Reject h = first_assignment_problem(env.cfg, env.rules, env.types, *type);
        h != Reject::None) {
        out.status = h;
        return out;
    }
    if (check_cost && env.rules.city_booking && !out.tile_object) {
        CityAccounts base_accounts = budget != nullptr ? budget->accounts : city.accounts;
        if (out.replace_building.valid()) {
            if (const Building* old_b = is.find_building(out.replace_building)) {
                if (const BuildingType* old_bt = env.types.find(old_b->type)) {
                    const auto old_cost = building_cost(env.types, *old_bt, *old_b, &owner);
                    if (!old_cost) {
                        out.status = Reject::CityAccounting;
                        return out;
                    }
                    const auto sub = change_city_cost(base_accounts, old_cost.value(), false);
                    if (!sub) {
                        out.status = Reject::CityAccounting;
                        return out;
                    }
                    base_accounts = sub.value();
                }
            }
        }
        Building prototype;
        prototype.payload =
            make_payload(*type, env.types.class_info(type->cls), env.cfg, env.types);
        const auto cost = building_cost(env.types, *type, prototype, &owner);
        if (!cost) {
            out.status = Reject::CityAccounting;
            return out;
        }
        const auto next = change_city_cost(base_accounts, cost.value(), true);
        if (!next) {
            out.status = Reject::CityAccounting;
            return out;
        }
        out.accounts_after = next.value();
    }
    out.type = type;
    out.rec = rec;
    return out;
}

/// Records the tiles/objects/serials of a validated placement in the scratch budget.
void record_budget_footprint(Budget& budget, const Island& is, const Checked& c) {
    if (c.tile_object) {
        for_each_footprint_tile(is, *c.type, c.rec,
                                [&](std::uint64_t idx) { budget.objects[idx] = c.type->id; });
        return;
    }
    ++budget.serials;
    for_each_footprint_tile(is, *c.type, c.rec,
                            [&](std::uint64_t idx) { budget.tiles.insert(idx); });
}

/// Adds a validated record to the dry run's budget.
void spend(Budget& budget, const Island& is, const Checked& c) {
    if (c.noop) {
        return;
    }
    if (c.accounts_after)
        budget.accounts = *c.accounts_after;
    if (!c.free) {
        budget.money += std::int64_t{c.type->cost_gold};
        for (const CostEntry& cost : c.type->cost_goods) {
            budget.goods[cost.goods] += cost.amount_88;
        }
    }
    record_budget_footprint(budget, is, c);
}

/// Step 7: create, charge, run the Place seam. The original charges
/// before Create and does not refund when Create fails (F18); here nothing reads the
/// money or the stock between the two, so charging after a successful creation is the
/// same state and leaves nothing to refund when the creation is refused (ListFull, a
/// list of 2^32 slots; or a placement seam that let an overlap through: create_building
/// refuses it, F32).
RecordResult place(Env& env, Island& is, City& city, Player& owner, const Checked& c) {
    RecordResult r;
    if (c.tile_object) {
        if (c.noop) {
            r.tile_object = true; // identical growing crop already present or dry tree: no write/debit
            return r;
        }
        // A land road: the tile writer only, no building record, serial or seam.
        const BuildingType* placed =
            resolve_growing_crop_type(is, env.types, *c.type, c.rec.x, c.rec.y);
        if (placed == nullptr) {
            r.tile_object = true; // nothing planted, nothing charged
            return r;
        }
        if (c.type->prodtype == 226u) {
            const Slot ti = is.tile_index(c.rec.x, c.rec.y);
            if (ti != kNoSlot && is.tiles.object(ti) == placed->id.v) {
                r.tile_object = true; // re-validated immediately before mutation: 0 debit
                return r;
            }
        }
        // Clear any pre-existing replaceable tile object (e.g. multi-tile boulder/rock/tree/ruin)
        // across the placed footprint BEFORE writing the new tile object, so a road built through
        // any non-anchor tile of a boulder never leaves the boulder's anchor standing over the road!
        if (env.rules.forestry_claim_hygiene) {
            const auto [pfw, pfh] = footprint(*placed, c.rec.rotation);
            std::vector<std::uint64_t> pre_cleared;
            for (std::uint32_t dy = 0u; dy < pfh; ++dy) {
                for (std::uint32_t dx = 0u; dx < pfw; ++dx) {
                    const std::int32_t tx = c.rec.x + static_cast<std::int32_t>(dx);
                    const std::int32_t ty = c.rec.y + static_cast<std::int32_t>(dy);
                    const Slot ti = is.tile_index(tx, ty);
                    if (ti == kNoSlot || tile_has_building(is, ti)) {
                        continue;
                    }
                    const std::uint32_t oid = is.tiles.object(ti);
                    if (oid == 0u || oid == placed->id.v) {
                        continue;
                    }
                    const BuildingType* obt = env.types.find(TypeId{oid});
                    if (obt != nullptr &&
                        ((obt->width > 1u || obt->height > 1u) ||
                         !(is_land_road(*obt) && is_land_road(*placed)))) {
                        clear_object_record(is.tiles, env.types, tx, ty, &pre_cleared,
                                            env.w.fisher_enabled() ? is.terrain.get() : nullptr);
                    }
                }
            }
            if (!pre_cleared.empty()) {
                restore_building_tiles_after_clear(is, env.types, pre_cleared);
                invalidate_claims(is, env.rules, pre_cleared);
            }
        }
        std::vector<std::uint64_t> written;
        static_cast<void>(place_object_record(is.tiles, env.types, *placed, c.rec.x, c.rec.y,
                                              c.rec.rotation, 0, c.rec.byte0f, &written));
        invalidate_claims(is, env.rules, written); // enhanced only
        if (!c.free) {
            owner.money -= std::int64_t{c.type->cost_gold};
            for (const CostEntry& cost : c.type->cost_goods) {
                city.build_goods[cost.goods - env.cfg.build_goods_first].spent += cost.amount_88;
                static_cast<void>(city.stock.remove(cost.goods, cost.amount_88));
            }
        }
        r.tile_object = true;
        return r;
    }
    // The world draw source of a player build: inside an advance the advance's counting source
    // (telemetry), else the world PRNG itself.
    GlobalDraw global(env.rng);
    DrawSource& draws = env.in_advance != nullptr && env.in_advance->draws != nullptr
                            ? static_cast<DrawSource&>(*env.in_advance->draws)
                            : static_cast<DrawSource&>(global);
    PlacementRecord create_rec = c.rec;
    const bool prev_defeat_pending = owner.defeat_pending;
    std::uint32_t preserved_mine_out = 0u;
    if (c.replace_building.valid()) {
        const auto old_key_it = is.cache.by_id.find(c.replace_building);
        Building* old_b = find_building_mut(is, c.replace_building);
        if (old_key_it == is.cache.by_id.end() || old_b == nullptr) {
            r.status = Reject::Occupied;
            return r;
        }
        create_rec.kontor_id = old_b->kontor_id;
        if (const auto* old_mine = std::get_if<Mine>(&old_b->payload)) {
            preserved_mine_out = old_mine->out;
        }
        const TileXY old_tile{old_b->x, old_b->y};
        const BuildingKey old_key = old_key_it->second;
        run_building_seam(env, env.seams.on_removed, is, city, *old_b);
        if (!remove_building(env.cfg, env.rules, env.types, env.players, is, old_key, old_tile,
                             env.w.fisher_enabled())) {
            r.status = Reject::Occupied;
            return r;
        }
    }
    const auto key = create_building(env.cfg, env.rules, env.types, is, city, create_rec,
                                     static_cast<std::uint32_t>(env.tick), nullptr, &draws, &owner);
    if (c.replace_building.valid()) {
        owner.defeat_pending = prev_defeat_pending;
    }
    if (!key.ok()) {
        r.status = key.error();
        return r;
    }
    if (!c.free) {
        owner.money -= std::int64_t{c.type->cost_gold}; // >= cost, checked in step 6
        for (const CostEntry& cost : c.type->cost_goods) {
            city.build_goods[cost.goods - env.cfg.build_goods_first].spent += cost.amount_88;
            static_cast<void>(city.stock.remove(cost.goods, cost.amount_88));
        }
    }
    Building& b = *city.index.lists[key.value().list].slots[key.value().slot];
    r.building = b.id;
    // In-place Kontor/warehouse upgrades replace the BuildingId; rebind active freight stops and
    // receipts so trade routes visiting this port stay intact across 1302 -> 1304 -> 1306 upgrades.
    if (c.replace_building.valid() && c.type->prodtype == 35u) {
        FreightRoutes::rebind_warehouse(env.w, c.replace_building, b.id);
    }
    // Streams 135 and 137: a mine placed by a command runs the attach lookup once, like the
    // original's attach ( calls, which stores the best ore object, or
    // none, in the mine and whose return value is discarded). The best ore in reach is bound,
    // materialising its shared deposit if no mine has bound it yet; with none in reach the mine
    // stays unbound and idle (Mine::deposit empty). Only a bound mine searches again, from its
    // production step when the deposit is spent or short (mine_step, the driver's relookup).
    // Here and not in create_building, which the scenario loader shares: imported mines keep
    // their loader binding (create.cpp). This overrides the find_deposit of creation.
    if (auto* mine = std::get_if<Mine>(&b.payload)) {
        if (preserved_mine_out > 0u) {
            const std::uint32_t cap =
                (c.type->has_prod && !c.type->prod.capacity.empty() && c.type->prod.capacity[0] > 0u)
                    ? c.type->prod.capacity[0]
                    : preserved_mine_out;
            mine->out = std::min(preserved_mine_out, cap);
        }
        mine->deposit = bind_mine_deposit(
            is, env.types, b, *c.type, mine->deep,
            env.w.transport_stats() != nullptr ? &env.w.transport_stats()->ore_lookup : nullptr);
    }
    // A replacement is an atomic upgrade. Its count never changes, even temporarily.
    if (env.w.extension_rules().storage_rules.enabled && !c.replace_building.valid() &&
        key.value().list == env.cfg.layout.roles.market_list) {
        update_market_storage(city, env.cfg, env.types, true);
    }
    if (env.rules.forestry_claim_hygiene) {
        // a /: placing a University morphs all existing
        // Schools (1346->1347); placing a Library updates knowledge_cap_q8 immediately.
        if (c.type->prodtype == 73u) {
            sync_university_school_morphs(env, is, city, &owner, true);
        }
        if (is_library_type(*c.type)) {
            city.knowledge_cap_q8 = compute_city_knowledge_cap_q8(env.types, city);
        }
    }
    run_building_seam(env, env.seams.on_placed, is, city, b);
    return r;
}

/// ROADS-2b: a road drag's records after the original's reshaper (road_shape.hpp; AnnoWelt
/// , table). Runs only while road_rules is enabled (header tag 2), so the
/// faithful default and every save without road_rules are unchanged. The road records (land roads
/// whose id the reshaper places) form the path in record order; each gets its shaped id and
/// rotation, and every existing road beside the path whose piece changes is appended as a re-lay
/// record (same family: free, ROADS-1). Other records are kept as they are.
/// ADAPTATION (OQ-765, unread in the original): the corner, T, cross and end pieces are slope
/// class 0x1186, so a shaped piece on water is refused by the ordinary placement rule at that
/// tile, and the kind-9 prefix commit stops there.
std::vector<PlacementWire> shape_road_records(const World& w, const Island& is,
                                              const TypeRegistry& types,
                                              std::span<const PlacementWire> records) {
    if (!w.road_drag_enabled()) {
        return {records.begin(), records.end()};
    }
    const RoadAt existing = [&](TileXY p) -> std::optional<RoadObject> {
        const Slot idx = is.tiles.index_of(p.x, p.y);
        if (idx == kNoSlot) {
            return std::nullopt;
        }
        const std::uint32_t id = is.tiles.object(idx);
        if (id == 0) {
            return std::nullopt;
        }
        return RoadObject{id, is.tiles.foot_rotation(idx)};
    };
    std::vector<PlacementWire> out = shape_road_placements(types, records, existing);
    // ROADS-5+ (Enhanced Mode, modeled on):
    // Upgrade sloped road tiles (mx - lo >= 16) to RAMPEHIGH (2515 cobble / 2535 dirt) and flat
    // aligned base lead-ins directly downhill of RAMPEHIGH to RAMPELOW (2514 / 2534), while
    // keeping mild uneven tiles (< 16) as ordinary flat/shaped roads and avoiding HE's 90-degree
    // corner overhang & double-slope refusal glitches.
    if (!w.rules().forestry_claim_hygiene || out.empty()) {
        return out;
    }
    const VertexGrid vgrid = VertexGrid::of(is);
    if (!vgrid.ok()) {
        return out;
    }
    const RoadShapeTable rtable{};
    const std::array<std::pair<std::int32_t, std::int32_t>, 4> kDirs{
        {{0, -1}, {1, 0}, {0, 1}, {-1, 0}}}; // 0:N, 1:E, 2:S, 3:W
    const std::array<std::uint8_t, 4> kDirRot = {3u, 2u, 1u, 0u}; // tab_a500 in AnnoWeltAddOn.dll
    auto tile_corners = [&](std::int32_t x, std::int32_t y, std::array<std::uint8_t, 4>& c) -> bool {
        const auto v00 = vgrid.at(x, y);
        const auto v10 = vgrid.at(x + 1, y);
        const auto v01 = vgrid.at(x, y + 1);
        const auto v11 = vgrid.at(x + 1, y + 1);
        if (!v00 || !v10 || !v01 || !v11) {
            return false;
        }
        c = {*v00, *v10, *v01, *v11};
        return true;
    };
    auto is_ramp_high_id = [](std::uint32_t id) { return id == 2515u || id == 2535u; };
    auto is_dirt_road_id = [&](std::uint32_t id) {
        return id >= rtable.dirt_first && id <= rtable.dirt_last;
    };
    std::map<TileXY, std::size_t> out_idx;
    for (std::size_t i = 0; i < out.size(); ++i) {
        out_idx[TileXY{out[i].x, out[i].y}] = i;
    }
    auto road_id_at = [&](TileXY p) -> std::uint32_t {
        if (auto it = out_idx.find(p); it != out_idx.end()) {
            return out[it->second].type.v;
        }
        const auto ex = existing(p);
        return ex ? ex->id : 0u;
    };
    auto mask_at = [&](TileXY p) -> unsigned {
        unsigned m = 0u;
        for (std::size_t d = 0; d < 4; ++d) {
            const std::uint32_t nid =
                road_id_at(TileXY{p.x + kDirs[d].first, p.y + kDirs[d].second});
            if (nid != 0u && road_connects(rtable, nid)) {
                m |= (1u << d);
            }
        }
        return m;
    };
    // Cardinal 1-level terrace wall matching the rigid 3D RAMPEHIGH+RAMPELOW sprite geometry
    // (lo -> lo + 16 within +-1 HEIGHT unit on both edges, lo a multiple of 16 >= 32): covers
    // 99.7% of shipped .scp cardinal terrace walls (48->64, 48->63, 47->64) without ever placing a
    // rigid 16-unit ramp on a mismatched slope where it would float or step off adjacent roads.
    // All gentler hills, mismatched slopes, 1-corner/3-corner shoulders, and diagonal creases stay
    // terrain-draped shaped roads (2500..2508 / 2520..2528).
    auto cardinal_ramp_up_dir = [&](const std::array<std::uint8_t, 4>& c,
                                    std::uint32_t& out_lo) -> int {
        const std::uint32_t raw_min = std::min({c[0], c[1], c[2], c[3]});
        const std::uint32_t raw_max = std::max({c[0], c[1], c[2], c[3]});
        if (raw_min + 1u < 32u || raw_max - raw_min < 14u || raw_max - raw_min > 18u) {
            return -1;
        }
        // c = {v00 (NW), v10 (NE), v01 (SW), v11 (SE)}
        const std::array<std::array<std::size_t, 4>, 4> kEdgeIdx{{
            {{0, 1, 2, 3}}, // 0: uphill N (rot=3)
            {{1, 3, 0, 2}}, // 1: uphill E (rot=2)
            {{2, 3, 0, 1}}, // 2: uphill S (rot=1)
            {{0, 2, 1, 3}}, // 3: uphill W (rot=0)
        }};
        for (int d = 0; d < 4; ++d) {
            const int up0 = c[kEdgeIdx[static_cast<std::size_t>(d)][0]];
            const int up1 = c[kEdgeIdx[static_cast<std::size_t>(d)][1]];
            const int dn0 = c[kEdgeIdx[static_cast<std::size_t>(d)][2]];
            const int dn1 = c[kEdgeIdx[static_cast<std::size_t>(d)][3]];
            const std::uint32_t min_dn = static_cast<std::uint32_t>(std::min(dn0, dn1));
            const std::uint32_t base_lo = (min_dn + 1u) & 0xF0u;
            const int lo_i = static_cast<int>(base_lo);
            const int hi_i = lo_i + 16;
            if (base_lo < 32u) {
                continue;
            }
            if (std::abs(dn0 - lo_i) <= 1 && std::abs(dn1 - lo_i) <= 1 &&
                std::abs(up0 - hi_i) <= 1 && std::abs(up1 - hi_i) <= 1) {
                out_lo = base_lo;
                return d;
            }
        }
        return -1;
    };
    auto is_terrace_level_at = [&](const std::array<std::uint8_t, 4>& c, std::uint32_t target_h,
                                   int tol) -> bool {
        const int th = static_cast<int>(target_h);
        return std::abs(static_cast<int>(c[0]) - th) <= tol &&
               std::abs(static_cast<int>(c[1]) - th) <= tol &&
               std::abs(static_cast<int>(c[2]) - th) <= tol &&
               std::abs(static_cast<int>(c[3]) - th) <= tol;
    };
    auto road_rot_at = [&](TileXY p) -> std::uint8_t {
        if (auto it = out_idx.find(p); it != out_idx.end()) {
            return out[it->second].rotation;
        }
        const auto ex = existing(p);
        return ex ? ex->rotation : 0u;
    };
    auto rot_to_up_dir = [](std::uint8_t rot) -> int {
        static constexpr std::array<int, 4> kRotDir = {3, 2, 1, 0}; // inverse of {3,2,1,0}
        return kRotDir[rot & 3u];
    };
    auto axis_straight_mask = [](int dir, unsigned m) -> bool {
        return (dir == 0 || dir == 2) ? (m == 1u || m == 4u || m == 5u)
                                      : (m == 2u || m == 8u || m == 10u);
    };
    auto is_any_ramp_id = [](std::uint32_t id) {
        return id == 2514u || id == 2515u || id == 2534u || id == 2535u;
    };
    // Atomic 1:1 ramp-pair promotion (matching 81:81 cobble & 178:184 dirt pairing in shipped
    // scenarios): RAMPEHIGH (2515/2535) is ONLY emitted together with its aligned flat downhill
    // RAMPELOW (2514/2534) at exact height `lo`, never naked (which exposes its 16px vertical
    // retaining wall) and never stacked directly on another RAMPEHIGH.
    const std::size_t base_n = out.size();
    for (std::size_t i = 0; i < base_n; ++i) {
        PlacementWire& rec = out[i];
        const BuildingType* bt = types.find(rec.type);
        if (bt == nullptr || !is_land_road(*bt)) {
            continue;
        }
        const bool dirt = is_dirt_road_id(rec.type.v);
        const std::uint32_t ramp_hi = dirt ? 2535u : 2515u;
        const std::uint32_t ramp_lo = dirt ? 2534u : 2514u;
        if (types.find(TypeId{ramp_hi}) == nullptr || types.find(TypeId{ramp_lo}) == nullptr) {
            continue;
        }
        std::array<std::uint8_t, 4> c{};
        std::uint32_t lo = 0u;
        if (!tile_corners(rec.x, rec.y, c)) {
            continue;
        }
        const int up_dir = cardinal_ramp_up_dir(c, lo);
        if (up_dir < 0) {
            continue;
        }
        const unsigned m = mask_at(TileXY{rec.x, rec.y});
        if (!axis_straight_mask(up_dir, m)) {
            continue; // keep perpendicular ridge roads, corners, T, and cross as flat pieces
        }
        // Uphill neighbour MUST be a real upper plateau landing road at `lo + 16` (+-1 unit), not
        // bare grass, another RAMPEHIGH (stacked stairs), or a 1-tile razor ridge dropping back down
        // (which leaves RAMPEHIGH hovering 10-20px above the upper road), and must not already
        // receive an orthogonal RAMPEHIGH (which causes stone/wood parapets to V-clip on the 1x1
        // junction).
        const TileXY up_p{rec.x + kDirs[static_cast<std::size_t>(up_dir)].first,
                          rec.y + kDirs[static_cast<std::size_t>(up_dir)].second};
        const std::uint32_t up_road = road_id_at(up_p);
        if (up_road == 0u || !road_connects(rtable, up_road) || is_ramp_high_id(up_road)) {
            continue;
        }
        std::array<std::uint8_t, 4> uc{};
        if (!tile_corners(up_p.x, up_p.y, uc) || !is_terrace_level_at(uc, lo + 16u, 1)) {
            continue;
        }
        bool up_has_other_ramp = false;
        for (int od = 0; od < 4; ++od) {
            const TileXY op{up_p.x + kDirs[static_cast<std::size_t>(od)].first,
                            up_p.y + kDirs[static_cast<std::size_t>(od)].second};
            if (op.x == rec.x && op.y == rec.y) {
                continue;
            }
            if (is_ramp_high_id(road_id_at(op)) && rot_to_up_dir(road_rot_at(op)) == (od ^ 2)) {
                up_has_other_ramp = true;
                break;
            }
        }
        if (up_has_other_ramp) {
            continue;
        }
        // Downhill neighbour MUST be an aligned flat straight/end road at `lo` (+-1 unit)
        // that can become our paired RAMPELOW (in `out`, or an existing road on the island).
        const int dn_dir = up_dir ^ 2;
        const TileXY dn_p{rec.x + kDirs[static_cast<std::size_t>(dn_dir)].first,
                          rec.y + kDirs[static_cast<std::size_t>(dn_dir)].second};
        std::array<std::uint8_t, 4> dc{};
        if (!tile_corners(dn_p.x, dn_p.y, dc) || !is_terrace_level_at(dc, lo, 1)) {
            continue;
        }
        const unsigned m_dn = mask_at(dn_p);
        if (!axis_straight_mask(up_dir, m_dn)) {
            continue;
        }
        const std::uint8_t rot = kDirRot[static_cast<std::size_t>(up_dir)];
        if (auto it = out_idx.find(dn_p); it != out_idx.end()) {
            PlacementWire& dn_rec = out[it->second];
            const BuildingType* dn_bt = types.find(dn_rec.type);
            if (dn_bt == nullptr || !is_land_road(*dn_bt) || is_any_ramp_id(dn_rec.type.v)) {
                continue;
            }
            const std::uint32_t dn_ramp_lo =
                (dirt && is_dirt_road_id(dn_rec.type.v)) ? 2534u : 2514u;
            rec.type = TypeId{ramp_hi};
            rec.rotation = rot;
            dn_rec.type = TypeId{dn_ramp_lo};
            dn_rec.rotation = rot;
        } else {
            const auto ex = existing(dn_p);
            if (!ex) {
                continue;
            }
            const bool ex_is_matching_low =
                (ex->id == 2514u || ex->id == 2534u) && ex->rotation == rot;
            const bool ex_is_shaped_road = road_shaped_base(rtable, ex->id).has_value();
            if (!ex_is_matching_low && !ex_is_shaped_road) {
                continue;
            }
            rec.type = TypeId{ramp_hi};
            rec.rotation = rot;
            if (ex_is_shaped_road || (!dirt && ex->id == 2534u)) {
                const std::uint32_t ex_ramp_lo = (dirt && is_dirt_road_id(ex->id)) ? 2534u : 2514u;
                PlacementWire nb = rec;
                nb.type = TypeId{ex_ramp_lo};
                nb.x = dn_p.x;
                nb.y = dn_p.y;
                nb.rotation = rot;
                out_idx[dn_p] = out.size();
                out.push_back(nb);
            }
        }
    }
    // Cleanup pass: if any road in `out` overwrote one half of an existing RAMPELOW+RAMPEHIGH
    // pair (e.g. a perpendicular crossroad turning RAMPEHIGH into a T-junction), demote the
    // orphaned other half back into a normal shaped flat road so no half-ramp retaining wall is
    // ever left dangling.
    const std::size_t after_n = out.size();
    for (std::size_t i = 0; i < after_n; ++i) {
        for (int d = 0; d < 4; ++d) {
            const TileXY np{out[i].x + kDirs[static_cast<std::size_t>(d)].first,
                            out[i].y + kDirs[static_cast<std::size_t>(d)].second};
            if (out_idx.count(np) != 0) {
                continue;
            }
            const auto ex = existing(np);
            if (!ex || !is_any_ramp_id(ex->id)) {
                continue;
            }
            const bool is_hi = is_ramp_high_id(ex->id);
            const int up_d = rot_to_up_dir(ex->rotation);
            const int partner_d = is_hi ? (up_d ^ 2) : up_d;
            const TileXY pp{np.x + kDirs[static_cast<std::size_t>(partner_d)].first,
                            np.y + kDirs[static_cast<std::size_t>(partner_d)].second};
            const std::uint32_t pid = road_id_at(pp);
            const bool partner_ok = is_hi ? (pid == 2514u || pid == 2534u)
                                          : (pid == 2515u || pid == 2535u);
            if (partner_ok) {
                continue;
            }
            const unsigned nm = mask_at(np);
            const RoadShapeEntry se = road_shape(rtable, ex->id, nm);
            PlacementWire fix = out[i];
            fix.type = TypeId{se.id};
            fix.x = np.x;
            fix.y = np.y;
            fix.rotation = nm != 0u ? se.rotation : ex->rotation;
            out_idx[np] = out.size();
            out.push_back(fix);
        }
    }
    return out;
}

ApplyResult build(Env& env, const Command& c, const BuildCmd& cmd) {
    ApplyResult result;
    const Target t = resolve_city(env, c, cmd.city);
    if (t.status != Reject::None) {
        result.status = t.status;
        return result;
    }
    Island& is = *t.island;
    City& city = *t.city;
    Player* owner = env.players.find(city.owner); // the issuer, who exists
    if (owner == nullptr) {
        result.status = Reject::UnknownIssuer;
        return result;
    }
    // ROADS-2b: the reshaper's records (unchanged unless road_rules is enabled).
    const std::vector<PlacementWire> placements =
        shape_road_records(env.w, is, env.types, cmd.placements);
    result.records.resize(placements.size());

    // Rules::build_atomic (D8): every record is validated against a scratch budget
    // first; one failure places nothing. The records that would have passed say
    // AtomicAbort, the failing ones their own reason.
    if (env.rules.build_atomic) {
        Budget budget;
        budget.accounts = city.accounts;
        bool all_pass = true;
        for (std::size_t i = 0; i < placements.size(); ++i) {
            const Checked chk =
                check_record(check_env(env), is, city, *owner, placements[i], &budget);
            if (chk.skip) {
                continue;
            }
            if (chk.status != Reject::None) {
                result.records[i].status = chk.status;
                all_pass = false;
                continue;
            }
            spend(budget, is, chk);
        }
        if (!all_pass) {
            for (std::size_t i = 0; i < placements.size(); ++i) {
                if (result.records[i].status == Reject::None && placements[i].type.v != 0) {
                    result.records[i].status = Reject::AtomicAbort;
                }
            }
            result.status = Reject::AtomicAbort;
            return result;
        }
    }

    // Record by record in stream order (§8.2 item 5; D: op 6 continues after a failed
    // record), each validated against the state the earlier ones left. Under
    // build_atomic every record passed the dry run; the live check repeats it (only a
    // Place seam's Effects could make it differ: the dry run repeats create_building's
    // checks, so a validated record is created).
    bool placed_any = false;
    Reject first_failure = Reject::None;
    std::uint32_t road_count = 0;
    const bool road_drag = env.w.road_drag_enabled();
    const std::uint32_t drag_cap = env.w.road_rules().drag_cap;
    const bool stop_on_refusal = road_drag && env.w.road_rules().stop_at_first_refusal != 0;
    for (std::size_t i = 0; i < placements.size(); ++i) {
        const Checked chk = check_record(check_env(env), is, city, *owner, placements[i], nullptr);
        if (chk.skip) {
            continue;
        }
        // The rewritten neighbours appended after the drag's own records do not count towards
        // the drag cap (L, inferred: they are not dragged tiles; unread in the original, OQ-903).
        if (road_drag && chk.is_road && i < cmd.placements.size()) {
            if (road_count >= drag_cap) {
                for (std::size_t j = i; j < placements.size(); ++j) {
                    if (placements[j].type.v != 0) {
                        result.records[j].status = Reject::PrefixStopped;
                    }
                }
                if (first_failure == Reject::None) {
                    first_failure = Reject::PrefixStopped;
                }
                break;
            }
            ++road_count;
        }
        if (chk.status == Reject::None) {
            result.records[i] = place(env, is, city, *owner, chk);
        } else {
            result.records[i].status = chk.status;
        }
        if (result.records[i].status == Reject::None) {
            placed_any = true;
        } else {
            if (first_failure == Reject::None) {
                first_failure = result.records[i].status;
            }
            // Kind-9 prefix commit (OQ-043): stop at first refusal
            // for dragged road tiles (never stopping ordinary multi-building BuildCmds, and
            // never letting one refused neighbor re-lay abort other neighbor re-lays).
            if (stop_on_refusal && i < cmd.placements.size() && (chk.is_road || road_count > 0)) {
                for (std::size_t j = i + 1; j < placements.size(); ++j) {
                    if (placements[j].type.v != 0) {
                        result.records[j].status = Reject::PrefixStopped;
                    }
                }
                break;
            }
        }
    }
    // The command is rejected only when it changed nothing: no record placed and at
    // least one refused. A partial drag build is accepted (its records tell which).
    if (!placed_any) {
        result.status = first_failure;
    }
    return result;
}

// ---- Demolish 0x68 (§8.4) ----------------------------------------------------------

/// Removes a whole city (D9: after city slot +0x78 reports empty; O-48:
/// only the list destructor is read, so the rebuild drops the whole index):
/// every building through remove_building (derived indexes, footprint objects, the
/// market list's defeat flag), every tile of the city becomes neutral (a stand-in that
/// keeps §9.6 "every owner is a present city or neutral"; what the original does with
/// the tiles is unread, OQ-126), and the slot is emptied.
bool remove_city(Env& env, Island& is, CityNo no) {
    City& city = *is.cities[no.v];
    // Preflight this cleanup primitive before deleting any of its remaining
    // buildings. An earlier successful tile removal remains a completed action.
    if (env.rules.city_booking) {
        auto remaining = city.accounts;
        for (const auto& list : city.index.lists) {
            for (const auto& slot : list.slots) {
                if (!slot)
                    continue;
                const auto* type = env.types.find(slot->type);
                AccountingFault fault = AccountingFault::Type;
                if (type != nullptr) {
                    const auto cost =
                        building_cost(env.types, *type, *slot, env.players.find(city.owner));
                    if (cost) {
                        const auto next = change_city_cost(remaining, cost.value(), false);
                        if (next) {
                            remaining = next.value();
                            continue;
                        }
                        fault = next.error();
                    } else
                        fault = cost.error();
                }
                FaultRecord record;
                record.accounting = fault;
                record.city = CityRef{is.index, no};
                Scheduler::record_fault(env.w, record);
                return false;
            }
        }
    }
    for (std::size_t l = 0; l < city.index.lists.size(); ++l) {
        const std::size_t n = city.index.lists[l].slots.size();
        for (std::size_t s = 0; s < n; ++s) {
            if (city.index.lists[l].slots[s].has_value()) {
                static_cast<void>(
                    remove_building(env.cfg, env.rules, env.types, env.players, is,
                                    BuildingKey{CityRef{is.index, no}, static_cast<ListId>(l),
                                                static_cast<Slot>(s)},
                                    std::nullopt, env.w.fisher_enabled()));
            }
        }
    }
    for (std::uint64_t idx = 0; idx < is.tiles.tile_count(); ++idx) {
        if (is.tiles.owner(idx) == no.v) {
            is.tiles.set_owner(idx, env.cfg.neutral_owner);
        }
    }
    is.cities[no.v].reset();
    return true;
}

/// What a demolished building gives back: the chosen share of its type's costs. A damaged building
/// gives less in proportion, a burning one nothing (else a fire would cost nothing), and whoever
/// builds for free gets nothing.
struct DemolishRefund {
    std::int64_t gold = 0;
    std::vector<CostEntry> goods;
};

DemolishRefund demolish_refund(const Env& env, const Player* owner, const Building& b) {
    DemolishRefund out;
    const std::uint64_t percent = env.w.gameplay_rules().demolish_refund;
    const BuildingType* type = env.types.find(b.type);
    if (percent == 0 || type == nullptr || owner == nullptr || owner->free_build ||
        env.rules.free_build_cheat || env.w.extension_rules().fires.find(b.id) != nullptr) {
        return out;
    }
    const std::uint64_t condition = b.byte0e >= 128u ? 127u : b.byte0e;
    const auto share = [&](std::uint64_t cost) { return cost * percent * condition / 12700u; };
    out.gold = static_cast<std::int64_t>(share(type->cost_gold));
    for (const CostEntry& cost : type->cost_goods) {
        out.goods.push_back(CostEntry{cost.goods, static_cast<std::uint32_t>(share(cost.amount_88))});
    }
    return out;
}

ApplyResult demolish(Env& env, const Command& c, const DemolishCmd& cmd) {
    ApplyResult result;
    const Target t = resolve_city(env, c, cmd.city);
    if (t.status != Reject::None) {
        result.status = t.status;
        return result;
    }
    Island& is = *t.island;
    const CityNo no = cmd.city.city;
    result.records.resize(cmd.tiles.size());
    // Tile by tile in stream order; a tile that is not the city's is skipped silently
    // (D: op 6 of). The command as a whole is never refused after the city
    // checks; each record tells what happened to its tile.
    for (std::size_t i = 0; i < cmd.tiles.size(); ++i) {
        RecordResult& r = result.records[i];
        City* city = is.city(no);
        if (city == nullptr) {
            r.status = Reject::UnknownCity; // the city was removed by an earlier tile (D9)
            continue;
        }
        const TileXY tile = cmd.tiles[i];
        const Slot idx = is.tile_index(tile.x, tile.y);
        if (idx == kNoSlot) {
            r.status = Reject::OutOfIsland;
        } else if (is.tiles.owner(idx) != no.v) {
            r.status = Reject::TileNotOwned;
        } else if (const Building* found = is.building_at(env.cfg.layout, no, tile.x, tile.y)) {
            // FindByTile over the lookup order, then RemoveAt
            // : the Remove seam first (O-5), then the removal (§7.3).
            const BuildingId id = found->id;
            const auto key = is.cache.by_id.find(id);
            Building* b = find_building_mut(is, id);
            if (key == is.cache.by_id.end() || b == nullptr) {
                r.status = Reject::NoBuildingAtTile; // a derived index out of date
            } else {
                const BuildingKey k = key->second;
                if (const auto problem =
                        building_removal_problem(env.rules, env.types, env.players, *city, *b);
                    problem != Reject::None) {
                    r.status = problem;
                    continue;
                }
                const BuildingType* removed_bt = env.types.find(b->type);
                Player* owner = env.players.find(city->owner);
                const DemolishRefund refund = demolish_refund(env, owner, *b);
                run_building_seam(env, env.seams.on_removed, is, *city, *b);
                r.status = remove_building(env.cfg, env.rules, env.types, env.players, is, k, tile,
                                           env.w.fisher_enabled())
                               ? Reject::None
                               : Reject::NoBuildingAtTile;
                if (r.status == Reject::None && env.w.extension_rules().storage_rules.enabled &&
                    k.list == env.cfg.layout.roles.market_list) {
                    update_market_storage(*city, env.cfg, env.types, false);
                }
                if (r.status == Reject::None && owner != nullptr) {
                    owner->money += refund.gold;
                    for (const CostEntry& g : refund.goods) { // what the warehouse has no room for is lost
                        // credit, not add: add lowers a stock that is above the capacity
                        static_cast<void>(city->stock.credit(
                            g.goods, std::min<std::uint64_t>(g.amount_88,
                                                             city->stock.free_88(g.goods))));
                    }
                }
                if (r.status == Reject::None && env.rules.forestry_claim_hygiene &&
                    removed_bt != nullptr) {
                    // 8 /: removing the last University
                    // reverts morphed Schools (1347->1346); removing a Library refreshes cap
                    // immediately without truncating stored Knowledge.
                    if (removed_bt->prodtype == 73u &&
                        !city_has_university(env.cfg, env.types, *city)) {
                        sync_university_school_morphs(env, is, *city,
                                                      env.players.find(city->owner), false);
                    }
                    if (is_library_type(*removed_bt)) {
                        city->knowledge_cap_q8 = compute_city_knowledge_cap_q8(env.types, *city);
                    }
                }
                r.building = id;
            }
        } else if (!tile_has_building(is, idx) && is.tiles.object(idx) != 0) {
            const std::uint32_t obj_id = is.tiles.object(idx);
            const BuildingType* ot = env.types.find(TypeId{obj_id});
            if (env.rules.forestry_claim_hygiene &&
                (ot == nullptr || !is_demolishable_tile_object(env.types, *ot))) {
                r.status = Reject::Unsupported;
                continue;
            }
            const bool was_road =
                ot != nullptr &&
                (is_land_road(*ot) || is_road_pier(*ot) || is_road_ramp(*ot) ||
                 is_road_bridge(*ot));
            const bool was_bridge = ot != nullptr && is_road_bridge(*ot);
            const bool was_ag_crop =
                ot != nullptr && env.types.crop_info(ot->id).is_agricultural_crop;
            // deviation: the non-building command path is still open (OQ-201).
            // This branch uses the building clear arm as a stand-in.
            // The named tile may be any tile of the object. A building of another
            // city on this city's tile is left alone (the branch above).
            std::vector<std::uint64_t> cleared;
            clear_object_record(is.tiles, env.types, tile.x, tile.y, &cleared,
                                env.w.fisher_enabled() ? is.terrain.get() : nullptr);
            restore_building_tiles_after_clear(is, env.types, cleared);
            invalidate_claims(is, env.rules, cleared); // enhanced only (forestry.md 3.5)
            // Demolishing a river bridge must re-close the river channel immediately so it never
            // leaves a walkable dry gap across the river.
            if (was_bridge && is.tiles.object(idx) == 0u) {
                static constexpr std::array<std::pair<int, int>, 4> kDirsB{
                    {{0, -1}, {1, 0}, {0, 1}, {-1, 0}}};
                bool touches_river = false;
                for (const auto& [dx, dy] : kDirsB) {
                    const Slot nidx = is.tiles.index_of(tile.x + dx, tile.y + dy);
                    if (nidx == kNoSlot) continue;
                    const std::uint32_t nid = is.tiles.object(nidx);
                    if (const BuildingType* nbt =
                            nid != 0u ? env.types.find(TypeId{nid}) : nullptr;
                        nbt != nullptr && is_river_object(*nbt)) {
                        touches_river = true;
                        break;
                    }
                }
                if (touches_river) {
                    is.tiles.set_walk_code(idx, 7u);
                    is.tiles.set_walk_mask(idx, 0x1ffu);
                }
            }
            // Restoring natural pasture grass when agricultural crops (e.g. Small Farm potatoes)
            // are demolished on fertile flat ground lets Small Farms / Cattle / Sheep immediately
            // resume grazing Food/Wool/Hides instead of leaving permanent dead bare turf.
            if (was_ag_crop && env.rules.forestry_claim_hygiene && is.terrain != nullptr) {
                const std::int64_t lx = tile.x - is.tiles.x0();
                const std::int64_t ly = tile.y - is.tiles.y0();
                const std::uint32_t iw = is.tiles.width();
                const std::uint32_t ih = is.tiles.height();
                if (lx >= 0 && ly >= 0 && lx + 1 < static_cast<std::int64_t>(iw) &&
                    ly + 1 < static_cast<std::int64_t>(ih)) {
                    const std::size_t ti0 = static_cast<std::size_t>(ly) * iw + lx;
                    const bool flat48 = is.terrain->height.size() == std::size_t{iw} * ih &&
                                        is.terrain->height[ti0] == 48u &&
                                        is.terrain->height[ti0 + 1u] == 48u &&
                                        is.terrain->height[ti0 + iw] == 48u &&
                                        is.terrain->height[ti0 + iw + 1u] == 48u;
                    const bool fertile = is.terrain->fertility.size() == std::size_t{iw} * ih &&
                                         (is.terrain->fertility[ti0] & 0x0Fu) >= 5u;
                    if (flat48 && fertile && is.tiles.object(idx) == 0u) {
                        if (const BuildingType* gbt =
                                site::find_climate_grass_type(env.types, is.climate, /*ripe=*/true);
                            gbt != nullptr && !site::crop_dry(is, env.types, tile.x, tile.y, *gbt)) {
                            static_cast<void>(place_object_record(is.tiles, env.types, *gbt, tile.x,
                                                                  tile.y, 0u, 0u, 48u));
                        }
                    }
                }
            }
            // Reshape remaining cardinal neighbor roads so demolishing a junction leaves clean ends.
            if (was_road && env.w.road_drag_enabled()) {
                const RoadShapeTable rtable{};
                constexpr std::array<std::pair<int, int>, 4> kDirs{
                    {{0, -1}, {1, 0}, {0, 1}, {-1, 0}}};
                for (const auto& [dx, dy] : kDirs) {
                    const TileXY np{tile.x + dx, tile.y + dy};
                    const Slot nidx = is.tiles.index_of(np.x, np.y);
                    if (nidx == kNoSlot || tile_has_building(is, nidx)) {
                        continue;
                    }
                    const std::uint32_t nid = is.tiles.object(nidx);
                    const bool nb_is_ramp =
                        env.rules.forestry_claim_hygiene &&
                        (nid == 2514u || nid == 2515u || nid == 2534u || nid == 2535u);
                    if (nid == 0 || (!road_shaped_base(rtable, nid) && !nb_is_ramp)) {
                        continue;
                    }
                    if (nb_is_ramp) {
                        // Only demote an adjacent ramp if its paired half was the demolished tile
                        static constexpr std::array<int, 4> kRotDir = {3, 2, 1, 0};
                        const bool is_hi = (nid == 2515u || nid == 2535u);
                        const int up_d = kRotDir[is.tiles.foot_rotation(nidx) & 3u];
                        const int partner_d = is_hi ? (up_d ^ 2) : up_d;
                        const Slot pidx = is.tiles.index_of(np.x + kDirs[partner_d].first,
                                                            np.y + kDirs[partner_d].second);
                        const std::uint32_t pid = pidx != kNoSlot ? is.tiles.object(pidx) : 0u;
                        const bool partner_ok = is_hi ? (pid == 2514u || pid == 2534u)
                                                      : (pid == 2515u || pid == 2535u);
                        if (partner_ok) {
                            continue;
                        }
                    }
                    unsigned mask = 0;
                    for (std::size_t d = 0; d < kDirs.size(); ++d) {
                        const Slot aidx =
                            is.tiles.index_of(np.x + kDirs[d].first, np.y + kDirs[d].second);
                        if (aidx != kNoSlot && road_connects(rtable, is.tiles.object(aidx))) {
                            mask |= (1U << d);
                        }
                    }
                    const std::uint8_t cur_rot = is.tiles.foot_rotation(nidx);
                    RoadShapeEntry e = road_shape(rtable, nid, mask);
                    const bool straight =
                        road_shaped_base(rtable, e.id) == std::optional{rtable.cobble_first};
                    const bool was_straight =
                        road_shaped_base(rtable, nid) == std::optional{rtable.cobble_first};
                    const std::uint32_t new_id = (straight && was_straight) ? nid : e.id;
                    const std::uint8_t new_rot = (mask != 0) ? e.rotation : cur_rot;
                    if (new_id != nid || new_rot != cur_rot) {
                        if (const BuildingType* nbt = env.types.find(TypeId{new_id})) {
                            const std::uint8_t h = is.tiles.item_height(nidx);
                            static_cast<void>(place_object_record(is.tiles, env.types, *nbt, np.x,
                                                                  np.y, new_rot, 0, h, nullptr));
                        }
                    }
                }
            }
        } else {
            r.status = Reject::NoBuildingAtTile;
        }
        // D9 (city slot +0x78 =, O-6): the predicate is
        // unread, so by default (no seam) no city is ever removed.
        City* still = is.city(no);
        if (still != nullptr && !env.rules.keep_empty_city &&
            env.seams.city_is_empty.fn != nullptr &&
            env.seams.city_is_empty.fn(env.seams.city_is_empty.ctx, *still)) {
            if (!remove_city(env, is, no))
                break;
        }
    }
    return result;
}

// ---- SetTradeFlag 0x7c, SetTradeSlot 0x73 / 0x8a (§8.4) ----------------------------

/// The "none" value of a trade-list index on the wire (the original's byte 0xff, -1):
/// a wire value, not a count.
enum : std::uint32_t { kNoListIndex = 0xffffffffU };

ApplyResult set_trade_flag(Env& env, const Command& c, const SetTradeFlagCmd& cmd) {
    ApplyResult result;
    const Target t = resolve_city(env, c, cmd.city);
    if (t.status != Reject::None) {
        result.status = t.status;
        return result;
    }
    City& city = *t.city;
    // .
    if (cmd.goods >= city.goods.size()) {
        result.status = Reject::BadIndex;
        return result;
    }
    if (cmd.mode == 0 || cmd.mode == 1) {
        // Modes 0 / 1: the trade-list index of the goods on list `mode` (the original
        // stores the low byte of `value` at +0x0b and `mode` in bit 0 of +0x0a). The
        // rebuild takes -1 or the index of the entry of that list that holds the goods
        // (§9.6, validate_trade); anything else would be a state the loader refuses.
        std::int32_t index = -1;
        if (cmd.value != kNoListIndex) {
            const std::uint32_t list = cmd.mode;
            if (list >= city.trade_lists.size() || cmd.value >= city.trade_lists[list].size() ||
                cmd.value > static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()) ||
                city.trade_lists[list][cmd.value].goods != cmd.goods) {
                result.status = Reject::BadValue;
                return result;
            }
            index = static_cast<std::int32_t>(cmd.value);
        }
        city.goods[cmd.goods].list_index = index;
        city.goods[cmd.goods].buy = cmd.mode == 1;
    } else if (cmd.mode == 9) {
        // Mode 9: the setting of a build goods (D: [city + 0x48c + 8g]); goods outside
        // the build goods are ignored.
        if (cmd.goods >= env.cfg.build_goods_first &&
            cmd.goods - env.cfg.build_goods_first < city.build_goods.size()) {
            city.build_goods[cmd.goods - env.cfg.build_goods_first].setting = cmd.value;
        }
    }
    // Any other mode is ignored ( handles 0, 1 and 9 only).
    return result;
}

ApplyResult set_trade_slot(Env& env, const Command& c, const SetTradeSlotCmd& cmd) {
    ApplyResult result;
    const Target t = resolve_city(env, c, cmd.city);
    if (t.status != Reject::None) {
        result.status = t.status;
        return result;
    }
    City& city = *t.city;
    // I (O-14, OQ-127): list < trade_lists, index < the list's length or kAppendIndex
    // (0x8a).
    if (cmd.list >= city.trade_lists.size()) {
        result.status = Reject::BadIndex;
        return result;
    }
    std::vector<TradeEntry>& list = city.trade_lists[cmd.list];
    if (cmd.index != kAppendIndex && cmd.index >= list.size()) {
        result.status = Reject::BadIndex;
        return result;
    }
    // An entry names a warehouse goods (§9.6); goods 0 clears an entry and appends none.
    if (cmd.goods >= env.cfg.warehouse_goods || (cmd.goods == 0 && cmd.index == kAppendIndex) ||
        (cmd.goods != 0 && cmd.price > 9999u)) {
        result.status = Reject::BadValue;
        return result;
    }
    const TradeEntry entry =
        cmd.goods == 0 ? TradeEntry{} : TradeEntry{cmd.goods, cmd.amount_88, cmd.price};
    if (cmd.index == kAppendIndex) {
        // Review #6: Deduplicate concurrent appends for the same good on the same list so two
        // unacknowledged UI submissions never consume duplicate trade slots.
        for (std::size_t i = 0; i < list.size(); ++i) {
            if (list[i].goods == cmd.goods) {
                list[i] = entry;
                return result;
            }
        }
        if (env.w.extension_rules().storage_rules.enabled) {
            const auto limit = market_trade_slots(city, env.cfg, env.types, cmd.list);
            if (list.size() >= limit) {
                // Clearing a slot leaves a hole so other saved indices stay valid. At the
                // limit an append from the HUD must still be able to reuse that space.
                for (std::uint32_t i = 0; i < limit; ++i) {
                    if (list[i].goods == 0u) {
                        list[i] = entry;
                        return result;
                    }
                }
                result.status = Reject::BadIndex;
                return result;
            }
        }
        list.push_back(entry);
        return result;
    }
    const GoodsId old = list[cmd.index].goods;
    list[cmd.index] = entry;
    // A goods setting that named this entry for the goods it held is unlinked, as the
    // original's entry removal writes 0xff into the goods byte (
    // ); so every setting keeps naming an entry that holds its goods (§9.6).
    if (old != entry.goods && old < city.goods.size()) {
        GoodsSetting& gs = city.goods[old];
        if (gs.list_index >= 0 && static_cast<std::uint32_t>(gs.list_index) == cmd.index &&
            (gs.buy ? 1U : 0U) == cmd.list) {
            gs.list_index = -1;
        }
    }
    return result;
}

} // namespace

ApplyResult Commands::apply(World& w, const Command& command, const InAdvance* in_advance) {
    Env env{w,          w.config_,  w.rules_, w.settings_,     w.seams_,  *w.types_,
            w.players_, w.islands_, w.rng_,   w.clock_.tick(), in_advance};
    ApplyResult result;
    if (w.players_.find(command.issuer) == nullptr) {
        result.status = Reject::UnknownIssuer;
    } else if (const auto* speed = std::get_if<SetSpeedCmd>(&command.body)) {
        result.status = set_speed(w.config_, w.rules_, w.settings_, command, *speed);
    } else if (const auto* line = std::get_if<SetProductionLineCmd>(&command.body)) {
        result.status = set_production_line(w, w.config_, *w.types_, w.extensions_.hunting,
                                            command, *line);
    } else if (const auto* b = std::get_if<BuildCmd>(&command.body)) {
        result = build(env, command, *b);
    } else if (const auto* d = std::get_if<DemolishCmd>(&command.body)) {
        result = demolish(env, command, *d);
        for (const auto& rec : result.records) {
            if (rec.status == Reject::None && rec.building.valid()) {
                w.extensions_.fires.extinguish(rec.building);
            }
        }
    } else if (const auto* f = std::get_if<SetTradeFlagCmd>(&command.body)) {
        result = set_trade_flag(env, command, *f);
    } else if (const auto* s = std::get_if<SetTradeSlotCmd>(&command.body)) {
        result = set_trade_slot(env, command, *s);
    } else if (const auto* fd = std::get_if<FoundCmd>(&command.body)) {
        result = Founding::apply(w, command, *fd, in_advance);
    } else if (const auto* mv = std::get_if<MoveCmd>(&command.body)) {
        result = ShipOrders::move(w, command, *mv, in_advance);
    } else if (const auto* st = std::get_if<StopCmd>(&command.body)) {
        result = ShipOrders::stop(w, command, *st, in_advance);
    } else if (const auto* un = std::get_if<UnloadCmd>(&command.body)) {
        result = ShipCargo::unload(w, command, *un, in_advance);
    } else if (const auto* ld = std::get_if<LoadCmd>(&command.body)) {
        result = ShipCargo::load(w, command, *ld, in_advance);
    } else if (const auto* route = std::get_if<AssignFreightRouteCmd>(&command.body)) {
        result = FreightRoutes::assign(w, command, *route, in_advance);
    } else if (const auto* control = std::get_if<ControlFreightRouteCmd>(&command.body)) {
        result = FreightRoutes::control(w, command, *control, in_advance);
    } else if (const auto* raw = std::get_if<LegacyRawCmd>(&command.body);
               raw != nullptr && raw->type >= kWireEnhancedFirst &&
               raw->type <= kWireEnhancedLast) {
        if ((raw->type == kWireAiState || raw->type == kWireTraderAction ||
             raw->type == kWirePirateAction) &&
            (in_advance == nullptr || !in_advance->ai)) {
            // AI-STATE-1 / CHandelCompPlayer / CPirateCompPlayer: only the AI pass may issue these.
            result.status = Reject::Unsupported;
        } else {
            result = apply_enhanced_command(w, command, *raw);
        }
    } else {
        // A legacy record is never executed (fail closed, §8.3).
        result.status = Reject::Unsupported;
    }
    if (result.ok()) {
        // Internal auto operations bypass this public ingress. Only accepted
        // manual control/cargo/founding commands take over the assignment.
        std::visit(
            [&](const auto& body) {
                using T = std::decay_t<decltype(body)>;
                if constexpr (std::is_same_v<T, MoveCmd> || std::is_same_v<T, StopCmd> ||
                              std::is_same_v<T, LoadCmd> || std::is_same_v<T, UnloadCmd> ||
                              std::is_same_v<T, FoundCmd>)
                    FreightRoutes::manual_takeover(w, body.ship, in_advance);
            },
            command.body);
    }
    if (!result.ok()) {
        SimEvent e;
        e.kind = SimEventKind::CommandRejected;
        e.tick = w.clock_.tick();
        e.player = command.issuer;
        e.code = static_cast<std::uint32_t>(result.status);
        e.command = wire_type(command.body);
        e.by_ai = in_advance != nullptr && in_advance->ai;
        w.host_events_.push(e);
        if (in_advance != nullptr) {
            w.out_.events.push_back(e);
        }
    }
    return result;
}

ApplyResult World::apply(const Command& command) {
    return Commands::apply(*this, command, nullptr);
}

Reject Commands::check_build(const World& w, CityRef ref, const PlacementWire& record) {
    if (!ref.island.valid() || ref.island.v >= w.islands_.size() ||
        !w.islands_[ref.island.v].has_value()) {
        return Reject::UnknownIsland;
    }
    const Island& is = *w.islands_[ref.island.v];
    const City* city = is.city(ref.city);
    if (city == nullptr) {
        return Reject::UnknownCity;
    }
    const Player* owner = w.players_.find(city->owner);
    if (owner == nullptr) {
        return Reject::UnknownIssuer;
    }
    const CheckEnv env{w, w.config_, w.rules_, w.seams_, *w.types_};
    const Checked chk = check_record(env, is, *city, *owner, record, nullptr);
    return chk.skip ? Reject::None : chk.status;
}

Reject World::check_build_record(CityRef city, const PlacementWire& record) const {
    return Commands::check_build(*this, city, record);
}

RoadPathCheck Commands::check_build_path(const World& w, CityRef ref,
                                         std::span<const PlacementWire> records) {
    RoadPathCheck out;
    if (!ref.island.valid() || ref.island.v >= w.islands_.size() ||
        !w.islands_[ref.island.v].has_value()) {
        out.first_refusal = Reject::UnknownIsland;
        return out;
    }
    const Island& is = *w.islands_[ref.island.v];
    const City* city = is.city(ref.city);
    if (city == nullptr) {
        out.first_refusal = Reject::UnknownCity;
        return out;
    }
    const Player* owner = w.players_.find(city->owner);
    if (owner == nullptr) {
        out.first_refusal = Reject::UnknownIssuer;
        return out;
    }
    const CheckEnv env{w, w.config_, w.rules_, w.seams_, *w.types_};
    // ROADS-2b: the same shaped records the commit places (preview == commit).
    const std::vector<PlacementWire> shaped = shape_road_records(w, is, *w.types_, records);
    Budget budget;
    budget.accounts = city->accounts;
    bool still_affordable = true;
    std::uint32_t road_count = 0;
    const bool road_drag = w.road_drag_enabled();
    const std::uint32_t drag_cap = w.road_rules().drag_cap;
    for (const PlacementWire& p : shaped) {
        Checked chk = check_record(env, is, *city, *owner, p, &budget, still_affordable);
        if (chk.skip) {
            continue;
        }
        if (road_drag && chk.is_road && road_count >= drag_cap) {
            if (out.first_refusal == Reject::None) {
                out.first_refusal = Reject::PrefixStopped;
            }
            break;
        }
        if (chk.status == Reject::None) {
            ++out.valid_prefix;
            if (chk.is_road) {
                ++road_count;
            }
            if (still_affordable) {
                ++out.affordable_prefix;
                spend(budget, is, chk);
            } else {
                record_budget_footprint(budget, is, chk);
            }
            continue;
        }
        if (still_affordable && chk.status == Reject::CannotAfford) {
            const Checked site_chk = check_record(env, is, *city, *owner, p, &budget, false);
            if (site_chk.status == Reject::None) {
                still_affordable = false;
                out.first_refusal = Reject::CannotAfford;
                ++out.valid_prefix;
                if (site_chk.is_road) {
                    ++road_count;
                }
                record_budget_footprint(budget, is, site_chk);
                continue;
            }
            chk = site_chk;
        }
        if (out.first_refusal == Reject::None) {
            out.first_refusal = chk.status;
        }
        break;
    }
    return out;
}

RoadPathCheck World::check_build_path(CityRef city, std::span<const PlacementWire> records) const {
    return Commands::check_build_path(*this, city, records);
}

std::vector<PlacementWire> Commands::shape_road_path(const World& w, CityRef ref,
                                                     std::span<const PlacementWire> records) {
    if (!ref.island.valid() || ref.island.v >= w.islands_.size() ||
        !w.islands_[ref.island.v].has_value()) {
        return {records.begin(), records.end()};
    }
    return shape_road_records(w, *w.islands_[ref.island.v], *w.types_, records);
}

std::vector<PlacementWire> World::shape_road_path(CityRef city,
                                                  std::span<const PlacementWire> records) const {
    return Commands::shape_road_path(*this, city, records);
}

} // namespace anno::sim
