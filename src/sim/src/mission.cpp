#include "mission.hpp"

#include <algorithm>
#include <cstdlib>

#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/figure.hpp>
#include <anno/sim/route_world.hpp>
#include <anno/sim/ship.hpp>
#include <anno/sim/script_runtime.hpp>

namespace anno::sim {
namespace {
constexpr GoodsId kWood = 42, kTools = 41, kFood = 26;
constexpr std::uint32_t kLargeWarship = 1501, kLargeTrader = 1503;
constexpr std::uint32_t kArcher = 701, kSwordsman = 704, kScout = 717, kMule = 718;

/// The water tile nearest to the middle of the area with room for a ship.
std::optional<TileXY> ship_place(const World& w, const ScriptArea& a) {
    const WorldTileSource tiles(w,
                                ship_route_terrain_options(w.rules().forestry_claim_hygiene));
    const auto width = static_cast<std::int32_t>(w.settings().world_width);
    const auto height = static_cast<std::int32_t>(w.settings().world_height);
    const std::int32_t x0 = std::clamp(a.x0, 4, width - 5), x1 = std::clamp(a.x1, 4, width - 5);
    const std::int32_t y0 = std::clamp(a.y0, 4, height - 5), y1 = std::clamp(a.y1, 4, height - 5);
    const auto free = [&](std::int32_t x, std::int32_t y) {
        for (std::int32_t dy = -2; dy <= 2; ++dy)
            for (std::int32_t dx = -2; dx <= 2; ++dx)
                if (!tiles.tile_is_water(x + dx, y + dy))
                    return false;
        for (const auto& f : w.figures().list.slots)
            if (f && f->nav && !f->expiry_stamp &&
                std::max(std::abs(f->pos.x / 256 - x), std::abs(f->pos.y / 256 - y)) <= 3)
                return false;
        return true;
    };
    const std::int32_t mx = x0 + (x1 - x0) / 2, my = y0 + (y1 - y0) / 2;
    std::optional<TileXY> best;
    std::int64_t best_d = 0;
    for (std::int32_t y = y0; y <= y1; ++y) {
        for (std::int32_t x = x0; x <= x1; ++x) {
            const std::int64_t dx = x - mx, dy = y - my, d = dx * dx + dy * dy;
            if ((!best || d < best_d) && free(x, y)) {
                best = TileXY{x, y};
                best_d = d;
            }
        }
    }
    return best;
}
} // namespace

/// BEAMDOWN lands what BEAMUP took along at the end of the mission before. A mission started on its
/// own has nothing to land, so its human player gets what mission 1 asks for before it can be won:
/// 4 archers, 4 swordsmen, 50 t wood, 100 t tools and 50 t food.
void MissionOps::beam_down(World& w, const ScriptArea& area) {
    const Player* human = nullptr;
    for (const auto& p : w.players_.slots)
        if (p && (p->kind == 8u || p->kind == 11u)) {
            human = &*p;
            break;
        }
    const auto place = ship_place(w, area);
    std::uint32_t kind = kLargeWarship; // the one ship with crew room for all of them
    const auto* type = w.types_->find_figure_type(kind);
    if (!type || !type->nav)
        type = w.types_->find_figure_type(kind = kLargeTrader);
    if (!human || !place || !type || !type->nav)
        return;
    const auto stamp = static_cast<std::uint16_t>(w.clock_.tick());
    const auto figure = [&](std::uint32_t figure_kind) {
        Figure f;
        f.id = FigureId{w.ids_.next_figure++};
        f.kind = figure_kind;
        f.owner = human->index;
        f.pos = FixedPos{place->x * 256 + 128, place->y * 256 + 128};
        f.born = static_cast<std::uint32_t>(w.clock_.tick());
        f.stamp = stamp;
        return f;
    };
    Figure ship = figure(kind);
    const auto ship_id = ship.id;
    ship.holds.resize(type->nav->hold_count_a);
    std::size_t hold = 0;
    for (auto [goods, tons] : {std::pair{kWood, 50u}, std::pair{kTools, 100u}, std::pair{kFood, 50u}})
        while (tons > 0 && hold < ship.holds.size() && w.types_->goods(goods)) {
            const auto part = std::min(tons, std::max(type->capacity_88 / 256u, 1u));
            ship.holds[hold++] = ShipHold{goods, part * 256u};
            tons -= part;
        }
    ship.cargo_88 = std::min<std::uint32_t>(2u, ship_max_cannons(*w.types_, kind));
    ship.nav = make_nav_motion(ship.pos, stamp);
    ship.nav->health = type->nav->max_hp > 0 ? type->nav->max_hp : 100u;
    if (add_figure(w.figures_, std::move(ship), w.config_, w.rules_) == kNoSlot)
        return;
    std::uint32_t slot = 0;
    const auto board = [&](std::uint32_t crew, FigureId parent, bool in_slot) -> FigureId {
        if (!w.types_->find_figure_type(crew) || (in_slot && slot >= type->nav->hold_count_b))
            return {};
        Figure f = figure(crew);
        const auto id = f.id;
        f.parent = parent;
        if (in_slot)
            f.crew_slot = slot++;
        f.hp = land_unit_max_hp(crew, nullptr);
        return add_figure(w.figures_, std::move(f), w.config_, w.rules_) == kNoSlot ? FigureId{}
                                                                                    : id;
    };
    if (const auto scout = board(kScout, ship_id, true); scout.valid())
        board(kMule, scout, false);
    for (int i = 0; i < 4; ++i) {
        board(kArcher, ship_id, true);
        board(kSwordsman, ship_id, true);
    }
}

/// Keeps the goods the script ordered on the buy lists of the player's cities.
void MissionOps::keep_offers(World& w) {
    for (const auto& offer : w.extensions_.mission.offers) {
        for (auto& island : w.islands_) {
            if (!island)
                continue;
            for (auto& city : island->cities) {
                if (!city || city->owner.v != offer.player || city->trade_lists.empty())
                    continue;
                auto& list = city->trade_lists[0];
                const auto listed = std::find_if(list.begin(), list.end(), [&](const auto& e) {
                    return e.goods == offer.goods;
                });
                if (listed != list.end() && listed->price > 0 &&
                    listed->amount_88 >= offer.tons * 256u)
                    continue;
                std::uint32_t price = 25;
                if (const auto* info = w.types_->goods(offer.goods);
                    info && info->prices && !info->prices->climate.empty())
                    price = static_cast<std::uint32_t>(std::max<std::int64_t>(
                        1, info->prices->climate[std::min<std::size_t>(
                               island->climate, info->prices->climate.size() - 1)]));
                const TradeEntry entry{offer.goods, offer.tons * 256u, price};
                const auto unused = std::find_if(list.begin(), list.end(),
                                                 [](const auto& e) { return e.goods == 0; });
                if (listed != list.end())
                    *listed = entry;
                else if (unused != list.end())
                    *unused = entry;
                else
                    list.push_back(entry);
            }
        }
    }
}

bool MissionOps::run_script(World& w, std::uint32_t arg, std::vector<SimEvent>& events) {
    ScriptMission mission{w.extensions_.mission, w.extensions_.ai_profiles, w.config_,
                          w.rules_.forestry_claim_hygiene, {}};
    if (!advance_script(w.script_, w.players_, w.timers_, *w.types_, arg, &w.figures_,
                        &w.settings_, &events, w.clock_.tick(), w.islands_, &mission))
        return false;
    for (const auto& area : mission.beamed_down)
        beam_down(w, area);
    if (!w.extensions_.mission.offers.empty())
        keep_offers(w);
    return true;
}
} // namespace anno::sim
