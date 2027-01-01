// Primary contract:; acceptance: original-unit-import.md.
#include "original_units.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <anno/formats/bytes.hpp>
#include <anno/formats/tagged.hpp>
#include <anno/sim/ship.hpp>

namespace anno::sim {
namespace {
namespace tagged = formats::tagged;
using formats::Bytes;
using FigureSpec = ScenarioSpec::FigureSpec;
enum class Role { Ship, Land, Crew, Gunner, HeldDonkey, LandDonkey };

struct Coordinate {
    std::int32_t q8 = 0;
    std::int64_t q32 = 0;
};

// Exact f32 decomposition, checked before shifts. The simulation never receives a float.
// Nonnav Q8 truncates; a ship's finer Q32 uses the established navigation ties-even policy.
formats::Result<Coordinate, std::string> coordinate(std::uint32_t bits, std::uint32_t extent) {
    if (extent == 0 || extent > kWorldEdgeBound) {
        return std::string("position outside a supported nonempty world extent");
    }
    const auto exponent = (bits >> 23) & 255U;
    const auto fraction = bits & 0x7fffffU;
    if (exponent == 255U) {
        return std::string("nonfinite position");
    }
    const std::uint64_t mantissa = exponent == 0 ? fraction : fraction | 0x800000U;
    if (mantissa == 0) {
        return Coordinate{}; // +0 and -0 have the same canonical position.
    }
    if ((bits >> 31) != 0) {
        return std::string("negative position");
    }
    const auto power = exponent == 0 ? -149 : static_cast<std::int32_t>(exponent) - 150;
    // A legal world edge is <= 2^14. Values >= 2^32 tiles are certainly out of world,
    // and rejecting them first keeps both conversion shifts in their integer domains.
    if (power >= 9) {
        return std::string("position outside world");
    }
    auto scaled = [mantissa, power](std::int32_t scale, bool nearest) {
        const auto shift = power + scale;
        if (shift >= 0) {
            return mantissa << static_cast<std::uint32_t>(shift);
        }
        const auto right = static_cast<std::uint32_t>(-shift);
        if (right >= 64) {
            return std::uint64_t{0};
        }
        auto result = mantissa >> right;
        if (nearest) {
            const auto residue = mantissa & ((std::uint64_t{1} << right) - 1);
            const auto half = std::uint64_t{1} << (right - 1);
            result += residue > half || (residue == half && (result & 1U) != 0) ? 1U : 0U;
        }
        return result;
    };
    const auto q8 = scaled(8, false);
    const auto q32 = scaled(32, true);
    const auto bound = std::uint64_t{extent} << 32;
    if (extent == 0 || q32 >= bound || q8 >= std::uint64_t{extent} * 256 ||
        q8 > static_cast<std::uint64_t>(INT32_MAX) || q32 > static_cast<std::uint64_t>(INT64_MAX)) {
        return std::string("position outside world");
    }
    return Coordinate{static_cast<std::int32_t>(q8), static_cast<std::int64_t>(q32)};
}

std::uint64_t payload_offset(const tagged::Record& r) {
    return r.offset + r.encoded_len() - r.payload.size();
}

class Decoder {
  public:
    Decoder(const TypeRegistry& types, const SimConfig& config, const WorldSettings& settings,
            const std::map<std::uint32_t, std::optional<GoodsId>>& goods,
            const UnitImportOptions& limits)
        : types_(types), config_(config), settings_(settings), goods_(goods), limits_(limits) {}

    formats::Result<ImportedUnits, std::string>
    run(const formats::sze::Scene& scene, const std::vector<formats::sze::Player>& players) {
        if (limits_.max_actors == 0 || limits_.max_actors > kListSizeBound ||
            limits_.max_registry_slots == 0 || limits_.max_registry_slots > kListSizeBound ||
            !valid_list_initial_size(config_.list_initial_size) ||
            !valid_list_min_growth(config_.figure_min_growth)) {
            return std::string("unit import: invalid allocation limits");
        }
        auto main = scene.chunks("MAIN");
        if (main.size() > 1 || (!main.empty() && main.front()->payload.size() > 16)) {
            return std::string("unit import: duplicate or oversized MAIN");
        }
        std::array<std::uint8_t, 16> buffer{};
        if (!main.empty()) {
            std::copy(main.front()->payload.begin(), main.front()->payload.end(), buffer.begin());
        }
        // Welt: MAIN+4, not SCENE HEAD, pre-sizes the registry.
        out_.initial_slots = formats::u32_le(buffer, 4);
        slots_ = out_.initial_slots == 0 ? config_.list_initial_size : out_.initial_slots;
        if (slots_ > limits_.max_registry_slots) {
            return std::string("unit import: MAIN registry length exceeds allocation budget");
        }
        for (std::size_t p = 0; p < players.size(); ++p) {
            const auto& player = players[p];
            std::uint32_t ordinal = 0;
            for (const auto& record : player.records) {
                if (record.name != "SCHIFF" && record.name != "SOLDAT") {
                    continue;
                }
                const auto path = "players[" + std::to_string(p) + "]." + std::string(record.name) +
                                  "[" + std::to_string(ordinal++) + "]";
                auto unit = formats::sze::Unit::parse(record.payload, payload_offset(record));
                if (!unit) {
                    return path + ": " + unit.error();
                }
                const auto& u = unit.value();
                if (u.reserved != 0 && !limits_.extended) {
                    return path + ": unsupported unit activation flags";
                }
                auto x = coordinate(u.x_bits, settings_.world_width);
                auto y = coordinate(u.y_bits, settings_.world_height);
                if (!x || !y) {
                    return path + ": " + (!x ? x.error() : y.error());
                }
                const bool ship = record.name == "SCHIFF";
                if (u.attr > (ship ? 15 : 7) && !limits_.extended) {
                    return path + ": unsupported facing";
                }
                FigureSpec f;
                f.kind = u.figure;
                f.owner = PlayerId{player.index}; // Prefix owner is deliberately never read.
                f.pos = {x.value().q8, y.value().q8};
                f.dir16 = static_cast<std::uint8_t>(ship ? (u.attr & 15U) : (u.attr & 7U) * 2U);
                if (ship) {
                    f.nav_position_q32 = std::array{x.value().q32, y.value().q32};
                }
                f.on_land = !ship;
                if (auto error = actor(u.id, std::move(f), ship ? Role::Ship : Role::Land,
                                       u.records, path, record.offset);
                    !error.empty()) {
                    return error;
                }
            }
        }
        return std::move(out_);
    }

  private:
    const TypeRegistry& types_;
    const SimConfig& config_;
    const WorldSettings& settings_;
    const std::map<std::uint32_t, std::optional<GoodsId>>& goods_;
    const UnitImportOptions& limits_;
    ImportedUnits out_;
    std::set<std::uint32_t> raw_ids_;
    std::uint64_t slots_ = 0;

    void warning(const std::string& path, const tagged::Record& r, std::string message) {
        out_.warnings.push_back({ScenarioWarningKind::UnknownRecord, path, std::string(r.name),
                                 r.offset, std::move(message)});
    }

    std::string actor(std::uint32_t raw, FigureSpec f, Role role,
                      const std::vector<tagged::Record>& records, const std::string& path,
                      std::uint64_t offset) {
        const auto* type = types_.find_figure_type(f.kind);
        const auto* facts = types_.unit_import_facts(f.kind);
        const bool donkey = role == Role::HeldDonkey || role == Role::LandDonkey;
        // 97 is the scout, 98 to 112 are the soldiers, war machines and armed natives.
        const auto expected = [&](std::uint32_t c) {
            return role == Role::Ship ? c == 113U : donkey ? c == 53U : c >= 97U && c <= 112U;
        };
        const bool strict_ok = type != nullptr && expected(type->bewohntype) &&
                               facts != nullptr && ((role == Role::Ship) == type->nav.has_value());
        const bool extended_ok =
            limits_.extended && type != nullptr && ((role == Role::Ship) == type->nav.has_value()) &&
            (role != Role::Ship || facts != nullptr);
        if (!strict_ok && !extended_ok) {
            return path + ": unsupported actor kind/class/import facts " + std::to_string(f.kind) +
                   " at offset " + std::to_string(offset);
        }
        const std::uint32_t max_hp_fallback =
            facts != nullptr ? facts->max_hp : (role == Role::Ship ? type->nav->max_hp : 100U);
        const std::uint32_t cargo_slots_eff = facts != nullptr ? facts->cargo_slots : 0U;
        if (out_.figures.size() >= limits_.max_actors || !raw_ids_.insert(raw).second) {
            return path + ": actor budget exceeded or duplicate raw unit ID " + std::to_string(raw);
        }
        if (raw >= slots_) {
            const auto required = SlotList<Figure>::grown_size(raw, config_.figure_min_growth);
            if (required == 0 || required > limits_.max_registry_slots) {
                return path + ": required registry growth exceeds allocation budget";
            }
            slots_ = required; // Preflight the real growth, never clip it to the budget.
        }
        f.registry_slot = raw;
        const auto index = static_cast<std::uint32_t>(out_.figures.size());
        out_.figures.push_back(std::move(f));
        bool head = false, waren = false, privat = false;
        for (const auto& record : records) {
            if (record.name == "HEAD") {
                if (head || record.payload.size() != 16) {
                    if (limits_.extended && !head && record.payload.size() >= 10) {
                        // Accept shorter extended HEAD safely.
                    } else {
                        return path + ".HEAD: duplicate or unsupported record length";
                    }
                }
                head = true;
                auto& figure = out_.figures[index];
                const auto p = record.payload;
                figure.state_word = (figure.state_word & ~0x20U) | (p[1] < 128 ? 0x20U : 0U);
                if (role == Role::Ship) {
                    const auto maximum = type->nav->max_hp;
                    if (facts->max_hp != maximum || facts->cargo_slots != type->nav->hold_count_a ||
                        facts->crew_slots != type->nav->hold_count_b) {
                        return path + ".HEAD: ship import facts disagree with navigation facts";
                    }
                    const auto hp = p[9] == 0 ? maximum : std::uint64_t{maximum} * p[9] / 128;
                    if (hp > maximum) {
                        if (limits_.extended) {
                            figure.health = maximum;
                        } else {
                            return path + ".HEAD: imported ship health exceeds navigation domain";
                        }
                    } else {
                        figure.health = static_cast<std::uint32_t>(hp);
                    }
                    figure.cannons = std::min<std::uint32_t>(p[8], facts->other_crew);
                    figure.state_word =
                        (figure.state_word & ~0x100U) | (std::uint32_t{p[10] & 1U} << 8);
                    // Byte 8 is the number of cannons: in the original files it is never above the
                    // type's maximum, and 0 for the types that carry none. 0x8000 = unarmed.
                    figure.state_word =
                        (figure.state_word & ~0x8000U) | (figure.cannons != 0 ? 0U : 0x8000U);
                } else {
                    // Generic HEAD: signed i16, not a ship's ratio byte.
                    const auto raw_hp = formats::u16_le(p, 8);
                    const auto hp = raw_hp == 0 || raw_hp >= 0x8000U ? max_hp_fallback : raw_hp;
                    figure.hp = std::min(hp, max_hp_fallback);
                }
                warning(path + ".HEAD", record,
                        "unit HEAD projection: morale/account/cached cell fields are unmodelled; "
                        "ship avoidance stance remains deferred, not presentation-only");
            } else if (record.name == "WAREN") {
                if (waren || (!limits_.extended &&
                              std::uint64_t{cargo_slots_eff} * 8 != record.payload.size())) {
                    return path + ".WAREN: duplicate or unsupported hold record length";
                }
                waren = true;
                auto& holds = out_.figures[index].holds;
                const std::uint32_t n_slots =
                    limits_.extended
                        ? std::min<std::uint32_t>(
                              cargo_slots_eff,
                              static_cast<std::uint32_t>(record.payload.size() / 8u))
                        : cargo_slots_eff;
                holds.reserve(cargo_slots_eff);
                for (std::uint32_t h = 0; h < n_slots; ++h) {
                    const auto pos = std::size_t{h} * 8;
                    const auto file_goods = record.payload[pos];
                    const auto tons = formats::u16_le(record.payload, pos + 2);
                    if (file_goods == 0 && tons == 0) {
                        holds.push_back({0, 0});
                        continue;
                    }
                    const auto mapped = goods_.find(file_goods);
                    if (mapped == goods_.end() || !mapped->second || *mapped->second == 0) {
                        if (tons != 0 && !limits_.extended) {
                            return path + ".WAREN: nonempty unknown/unmapped goods " +
                                   std::to_string(file_goods);
                        }
                        holds.push_back({0, 0});
                        warning(path + ".WAREN", record,
                                tons == 0 ? "empty unknown cargo mapping retains an empty hold"
                                          : "unknown cargo mapping retains an empty hold");
                        continue;
                    }
                    holds.push_back(
                        {*mapped->second,
                         std::min<std::uint64_t>(std::uint64_t{tons} * 256, type->capacity_88)});
                }
                while (holds.size() < cargo_slots_eff) {
                    holds.push_back({0, 0});
                }
            } else if (record.name == "PRIVAT") {
                if (privat) {
                    return path + ".PRIVAT: duplicate record";
                }
                privat = true;
                if (auto error = private_records(index, role, record, path); !error.empty()) {
                    return error;
                }
            } else if (record.name == "TASK" && known_task(record.payload)) {
                if (role == Role::Ship && !record.payload.empty() && record.payload[0] == 3) {
                    out_.figures[index].route_running = true;
                } else if (!record.payload.empty()) {
                    warning(path + ".TASK", record,
                            "unit order " + std::to_string(record.payload[0]) +
                                " is not carried over; the unit stays where it is");
                }
            } else if (limits_.extended) {
                warning(path + "." + std::string(record.name), record,
                        "extended scenario import: skipped unsupported unit subrecord");
            } else {
                return path + "." + std::string(record.name) + ": unsupported unit record/state";
            }
        }
        if (!head || (!waren && cargo_slots_eff != 0)) {
            if (limits_.extended) {
                auto& figure = out_.figures[index];
                if (!head) {
                    if (role == Role::Ship) {
                        figure.health = type->nav->max_hp;
                    } else {
                        figure.hp = max_hp_fallback;
                    }
                }
                if (!waren && cargo_slots_eff != 0) {
                    figure.holds.assign(cargo_slots_eff, {0, 0});
                }
            } else {
                return path + ": missing required HEAD/WAREN";
            }
        }
        return {};
    }

    // A ship's trade route: ENTRY records, the first byte tells their kind. 9 = a stop (number, x,
    // y of the warehouse), 10 = goods of the last stop (a TRADE record: 0, tons, goods, slot, ?, x,
    // y; the first slots load, those from 6 on unload), 8 = a point of the way between the stops,
    // which the ship finds itself.
    bool route(std::uint32_t index, const std::vector<tagged::Record>& entries) {
        std::vector<ScenarioSpec::RouteStopSpec> stops;
        for (const auto& entry : entries) {
            const auto p = entry.payload;
            if (entry.name == "POS") { // how far the ship is; ours begin at the first stop
                continue;
            }
            if (entry.name != "ENTRY" || p.size() < 6) {
                return false;
            }
            if (p[0] == 9 && p.size() == 6) {
                stops.push_back({formats::u16_le(p, 2), formats::u16_le(p, 4), {}});
            } else if (p[0] == 10 && !stops.empty()) {
                const auto trade = tagged::parse_records(p.subspan(2));
                if (!trade || trade.value().size() != 1 || trade.value()[0].name != "TRADE" ||
                    trade.value()[0].payload.size() < 12) {
                    return false;
                }
                const auto t = trade.value()[0].payload;
                const auto good = goods_.find(formats::u16_le(t, 4));
                if (good == goods_.end() || !good->second || *good->second == 0 ||
                    formats::u16_le(t, 8) != stops.back().x ||
                    formats::u16_le(t, 10) != stops.back().y) {
                    return false;
                }
                const unsigned kUnloadSlot = 6;
                stops.back().actions.push_back({t[6] < kUnloadSlot ? FreightDirection::LoadTarget
                                                                   : FreightDirection::UnloadAmount,
                                                *good->second, formats::u16_le(t, 2)});
            } else if (p[0] != 8) {
                return false;
            }
        }
        for (auto& stop : stops) { // unload first, that makes room
            std::stable_partition(stop.actions.begin(), stop.actions.end(), [](const auto& a) {
                return a.direction == FreightDirection::UnloadAmount;
            });
        }
        out_.figures[index].route = std::move(stops);
        return true;
    }

    // The orders of the original files: byte 0 is the order, 1 to a place (two f32 follow), 3 to
    // sail the trade route, 20 and 21 only for land units. What 20 and 21 mean is not known.
    static bool known_task(formats::Bytes task) {
        return task.empty() || (task.size() == 14 && task[0] == 1) ||
               (task.size() == 8 && (task[0] == 3 || task[0] == 20 || task[0] == 21));
    }

    // Only Ship -> Crew, Land or Crew -> Gunner (a war machine) and Land or Crew -> donkey call
    // actor again. Role checks precede those calls;
    // arbitrary nested tags never cause unbounded recursion or an actor to be silently skipped.
    std::string private_records(std::uint32_t index, Role role, const tagged::Record& record,
                                const std::string& path) {
        auto records = tagged::parse_records(record.payload, payload_offset(record));
        if (!records) {
            return path + ".PRIVAT: " + records.error();
        }
        bool crew = false, donkey = false, private_head = false;
        const auto* carrier = types_.unit_import_facts(out_.figures[index].kind);
        const bool takes_crew = role == Role::Ship || ((role == Role::Land || role == Role::Crew) &&
                                                       carrier != nullptr && carrier->crew_slots != 0);
        for (const auto& child : records.value()) {
            const auto where = path + ".PRIVAT." + std::string(child.name);
            if (takes_crew && child.name == "CREW") {
                if (crew) {
                    return where + ": duplicate crew record";
                }
                crew = true;
                auto entries = tagged::parse_records(child.payload, payload_offset(child));
                if (!entries) {
                    return where + ": " + entries.error();
                }
                std::set<std::uint32_t> slots;
                std::uint32_t ordinal = 0;
                for (const auto& entry : entries.value()) {
                    const auto at = where + ".ENTRY[" + std::to_string(ordinal++) + "]";
                    if (entry.name != "ENTRY" || entry.payload.size() < 6 ||
                        entry.payload[5] != 0) {
                        return at + ": malformed or unsupported crew prefix";
                    }
                    const auto slot = entry.payload[4];
                    if (slot >= carrier->crew_slots || !slots.insert(slot).second) {
                        return at + ": duplicate or unavailable crew slot";
                    }
                    auto body =
                        tagged::parse_records(entry.payload.subspan(6), payload_offset(entry) + 6);
                    if (!body) {
                        return at + ": " + body.error();
                    }
                    FigureSpec f;
                    f.kind = formats::u16_le(entry.payload, 2);
                    f.owner = out_.figures[index].owner;
                    f.parent = index;
                    f.crew_slot = slot;
                    f.pos = out_.figures[index].pos; // Ship reader.
                    f.state_word = 0x88; // Constructor8; attach (&AE)|80; stop preserves8.
                    if (auto error = actor(formats::u16_le(entry.payload, 0), std::move(f),
                                           role == Role::Ship ? Role::Crew : Role::Gunner,
                                           body.value(), at, entry.offset);
                        !error.empty()) {
                        return error;
                    }
                }
            } else if ((role == Role::Land || role == Role::Crew) && child.name == "ESEL") {
                if (donkey || child.payload.size() < 8) {
                    return where + ": duplicate or malformed ESEL";
                }
                donkey = true;
                const auto state = out_.figures[index].state_word;
                const bool land = role == Role::Land;
                auto body =
                    tagged::parse_records(child.payload.subspan(8), payload_offset(child) + 8);
                if (!body) {
                    return where + ": " + body.error();
                }
                FigureSpec f;
                f.kind = formats::u16_le(child.payload, 0);
                f.owner = out_.figures[index].owner;
                f.pos = out_.figures[index].pos;
                if (land) {
                    // Its own place, in tenths of a tile.
                    const auto x = std::int64_t{formats::u16_le(child.payload, 4)} * 256 / 10;
                    const auto y = std::int64_t{formats::u16_le(child.payload, 6)} * 256 / 10;
                    if (x >= std::int64_t{settings_.world_width} * 256 ||
                        y >= std::int64_t{settings_.world_height} * 256) {
                        return where + ": position outside world";
                    }
                    f.pos = {static_cast<std::int32_t>(x), static_cast<std::int32_t>(y)};
                    f.dir16 = out_.figures[index].dir16;
                    f.on_land = true;
                    f.follows = index;
                } else {
                    // Original held ownxyz is uninitialized; normalize only this nonspatial
                    // cached point to its effective parent, as the established carrier model does.
                    f.parent = index;
                    f.state_word = (state & 0xafU) | 0x80U;
                }
                if (auto error = actor(formats::u16_le(child.payload, 2), std::move(f),
                                       land ? Role::LandDonkey : Role::HeldDonkey, body.value(),
                                       where, child.offset);
                    !error.empty()) {
                    return error;
                }
            } else if (role == Role::Ship && (child.name == "NAME" || child.name == "VERK")) {
                warning(where, child,
                        "unprojected unit name/trade filter; no automatic trade path");
            } else if (role == Role::Ship && child.name == "HEAD") {
                if (private_head || child.payload.empty() ||
                    (!limits_.extended && (child.payload[0] & 1U) != 0)) {
                    return where + ": duplicate or unsupported automatic route state";
                }
                private_head = true;
                warning(where, child, "inactive private route state is not projected");
            } else if (role == Role::Ship && child.name == "ROUTE" &&
                       tagged::parse_records(child.payload, payload_offset(child))) {
                if (!route(index, tagged::parse_records(child.payload).value())) {
                    warning(where, child, "the trade route is not known; the ship waits");
                }
            } else if (role == Role::Land && child.name == "SBT" && child.payload.size() == 16) {
                warning(where, child, "siege tower state is not known");
            } else if (limits_.extended) {
                warning(where, child,
                        "extended scenario import: skipped unsupported private record");
            } else {
                return where + ": unsupported required unit private record/state";
            }
        }
        return {};
    }
};
} // namespace

formats::Result<ImportedUnits, std::string>
import_original_units(const formats::sze::Scene& scene,
                      const std::vector<formats::sze::Player>& players, const TypeRegistry& types,
                      const SimConfig& config, const WorldSettings& settings,
                      const std::map<std::uint32_t, std::optional<GoodsId>>& goods,
                      const UnitImportOptions& options) {
    return Decoder(types, config, settings, goods, options).run(scene, players);
}
} // namespace anno::sim
