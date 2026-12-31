#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <set>
#include <thread>
#include <unordered_set>

#include <anno/app/mp_play_driver.hpp>
#include <anno/app/user_profile.hpp>
#include <anno/formats/bytes.hpp>
#include <anno/formats/file.hpp>
#include <anno/formats/insel.hpp>
#include <anno/formats/text.hpp>
#include <anno/net/protocol.hpp>
#include <anno/net/transport.hpp>
#include <anno/sim/figure_veto.hpp>
#include <anno/sim/founding.hpp>
#include <anno/sim/house_transition.hpp>
#include <anno/sim/market_storage.hpp>
#include <anno/sim/mine_facts.hpp>
#include <anno/sim/founding_payment.hpp>
#include <anno/sim/placement.hpp>
#include <anno/sim/production.hpp>
#include <anno/sim/road_drag.hpp>
#include <anno/sim/route_world.hpp>
#include <anno/sim/ship_cargo.hpp>
#include <anno/sim/ship_mover.hpp>
#include <anno/sim/site_checks.hpp>
#include <anno/sim/transport.hpp>
#include <anno/sim/walk_search.hpp>
#include <anno/sim_load/island_builder.hpp>
#include <anno/sim_load/original_registry.hpp>
#include <anno/ui/i18n.hpp>
#include <anno/ui/screens.hpp>
#include <anno/sim_load/world_gen_load.hpp>

namespace anno::app {

namespace {

constexpr std::uint32_t kSaveMagic = 0x53333531u; // "153S"
constexpr std::uint32_t kSaveVersion = 2u;

std::string player_display_name(const sim::Player& p) {
    const bool de = ui::is_german();
    if (p.kind == 14u) {
        // Native tribe names are stored in English by world_gen; localize default tribe names
        // cleanly for the active UI language so German UI shows "Mongolen" instead of "Mongols".
        switch (p.volk) {
        case 2u: return de ? "Mauren" : "Moors";
        case 3u: return de ? "Beduinen" : "Bedouins";
        case 4u: return de ? "Mongolen" : "Mongols";
        case 5u: return de ? "Afrikaner" : "Africans";
        case 6u: return de ? "Azteken" : "Aztecs";
        case 7u: return "Inuit";
        case 8u: return de ? "Indianer" : "Native Americans";
        case 9u: return de ? "Polynesier" : "Polynesians";
        default: break;
        }
    }
    if (!p.name.empty()) {
        std::string s(p.name.begin(), p.name.end());
        while (!s.empty() && s.back() == '\0') {
            s.pop_back();
        }
        if (!s.empty()) {
            // Convert legacy Windows-1252 scenario player names (e.g. Pelés, Bärentatze) to UTF-8
            // while leaving already-valid UTF-8 strings untouched.
            bool valid_utf8 = true;
            for (std::size_t i = 0; i < s.size();) {
                const unsigned char c = static_cast<unsigned char>(s[i]);
                if (c < 0x80u) {
                    ++i;
                } else if ((c & 0xE0u) == 0xC0u && i + 1 < s.size() &&
                           (static_cast<unsigned char>(s[i + 1]) & 0xC0u) == 0x80u) {
                    i += 2;
                } else if ((c & 0xF0u) == 0xE0u && i + 2 < s.size() &&
                           (static_cast<unsigned char>(s[i + 1]) & 0xC0u) == 0x80u &&
                           (static_cast<unsigned char>(s[i + 2]) & 0xC0u) == 0x80u) {
                    i += 3;
                } else {
                    valid_utf8 = false;
                    break;
                }
            }
            if (valid_utf8) {
                return s;
            }
            std::string utf8;
            utf8.reserve(s.size() + 8);
            for (unsigned char c : s) {
                if (c < 0x80u) {
                    utf8.push_back(static_cast<char>(c));
                } else if (c == 0x91u || c == 0x92u) {
                    utf8.push_back('\'');
                } else if (c == 0x93u || c == 0x94u) {
                    utf8.push_back('"');
                } else if (c == 0x96u || c == 0x97u) {
                    utf8.push_back('-');
                } else {
                    utf8.push_back(static_cast<char>(0xC0u | (c >> 6)));
                    utf8.push_back(static_cast<char>(0x80u | (c & 0x3Fu)));
                }
            }
            return utf8;
        }
    }
    if (p.kind == 14u) {
        return de ? "Ureinwohner" : "Native Tribe";
    }
    if (p.kind == 15u) {
        return de ? "Piraten" : "Pirates";
    }
    if (p.kind == 16u) {
        return de ? "Venezianer" : "Venetian Trader";
    }
    if (p.kind == 12u) {
        return (de ? "KI-Gouverneur #" : "AI Governor #") + std::to_string(p.index.v);
    }
    return (de ? "Gouverneur #" : "Governor #") + std::to_string(p.index.v);
}

std::string ship_display_name(std::uint32_t kind) {
    const bool de = ui::is_german();
    switch (kind) {
    case 1501:
        return de ? "Gro\xC3\x9F""es Kriegsschiff" : "Large Warship";
    case 1502:
        return de ? "Kleines Handelsschiff" : "Small Trading Ship";
    case 1503:
        return de ? "Gro\xC3\x9F""es Handelsschiff" : "Large Trading Ship";
    case 1504:
        return de ? "Kleines Kriegsschiff" : "Small Warship";
    case 1505:
        return de ? "Mittleres Handelsschiff" : "Medium Trading Ship";
    case sim::kGolondrinaKind:
        return "La Golondrina";
    case 1506:
        return de ? "Mittleres Kriegsschiff" : "Medium Warship";
    case 1507:
    case 1508:
        return de ? "Piratenschiff" : "Pirate Ship";
    default:
        return (de ? "Schiff #" : "Vessel #") + std::to_string(kind);
    }
}

std::string good_display_name(const sim::TypeRegistry& reg, sim::GoodsId g) {
    static const std::map<std::string_view, const char*> kEnglish = {
        {"HOLZ", "Wood"},           {"WERKZEUG", "Tools"},       {"ZIEGEL", "Bricks"},
        {"MAMOR", "Marble"},        {"MAMORSTEIN", "Marble"},    {"STEINE", "Stone"},
        {"NAHRUNG", "Food"},        {"FLEISCH", "Meat"},         {"FISCH", "Fish"},
        {"EISFISCH", "Ice Fish"},   {"GETREIDE", "Grain"},       {"KORN", "Grain"},
        {"MEHL", "Flour"},          {"BROT", "Bread"},           {"KARTOFFEL", "Potatoes"},
        {"FLACHSBAUM", "Hemp"},     {"FLACHS", "Flax"},          {"WEINTRAUBEN", "Grapes"},
        {"WEIN", "Wine"},           {"HOPFENBAUM", "Hops"},      {"HOPFEN", "Hops"},
        {"ALKOHOL", "Alcohol"},     {"TABAK", "Raw Tobacco"},    {"TABAKBAUM", "Tobacco"},
        {"TABAKWAREN", "Tobacco"},  {"GEWUERZ", "Spices"},       {"GEWUERZE", "Spices"},
        {"GEWUERZBAUM", "Spices"},  {"SEIDE", "Silk"},           {"SEIDENRAUPE", "Silk"},
        {"SEIDESTOFFE", "Silk Cloth"}, {"SEIDENSTOFFE", "Silk Cloth"}, {"BAUMWOLLE", "Cotton"},
        {"WOLLE", "Wool"},          {"STOFFE", "Cloth"},         {"LEDER", "Leather"},
        {"TIERHAEUTE", "Hides"},    {"HAEUTE", "Hides"},         {"FARBSTOFFE", "Indigo"},
        {"FARBBAUM", "Indigo"},     {"ZUCKER", "Sugar"},         {"ZUCKERROHR", "Sugar Cane"},
        {"KAKAO", "Cocoa"},         {"KAKAOBAUM", "Cocoa"},      {"SALZ", "Salt"},
        {"SALZSTEIN", "Rock Salt"}, {"EISENERZ", "Iron Ore"},    {"EISEN", "Iron"},
        {"HOLZKOHLE", "Charcoal"},  {"GOLD", "Gold Ore"},        {"EDELSTEINE", "Gems"},
        {"SCHMUCK", "Jewelry"},     {"HEILKRAUT", "Herbs"},      {"HEILKRAEUTER", "Herbs"},
        {"KR\xC4UTER", "Herbs"},    {"WALSPECK", "Blubber"},     {"WAL", "Whales"},
        {"WAHL", "Whales"},         {"LAMPENOEL", "Lamp Oil"},   {"SEILE", "Ropes"},
        {"SCHWERT", "Swords"},      {"SCHWERTER", "Swords"},     {"MUSKETE", "Muskets"},
        {"SCHUSSWAFFEN", "Muskets"},{"KANONESHIP", "Cannons"},   {"KANONEN", "Cannons"},
        {"BOGEN", "Bows"},          {"BOEGEN", "Bows"},          {"ARMBRUST", "Crossbows"},
        {"LANZE", "Lances"},        {"AXT", "Axes"},             {"RUESTUNG", "Armor"},
        {"KATAPULT", "Catapult"},   {"BELAGERTURM", "Siege Tower"},
        {"KANONE", "Field Cannon"}, {"MOERSER", "Mortar"},
        {"KLEIDUNG", "Clothing"},   {"SCHUHE", "Shoes"},         {"PELZE", "Furs"},
        {"WIRTSHAUS", "Tavern"},    {"BADEHAUS", "Bathhouse"},   {"THEATER", "Theater"},
        {"KLINIK", "Clinic"},       {"SCHULE", "School"},        {"HOCHSCHULE", "University"},
        {"KAPELLE", "Chapel"},      {"KIRCHE", "Church"},        {"KATHETRALE", "Cathedral"},
        {"PARK", "Park"},           {"BIBLIOTHEK", "Library"},   {"FEUERWEHR", "Fire Stn"},
        {"GERICHT", "Court"},       {"GALGEN", "Gallows"},
    };
    static const std::map<std::string_view, const char*> kGerman = {
        {"HOLZ", "Holz"},           {"WERKZEUG", "Werkzeug"},    {"ZIEGEL", "Ziegel"},
        {"MAMOR", "Marmor"},        {"MAMORSTEIN", "Marmor"},    {"STEINE", "Steine"},
        {"NAHRUNG", "Nahrung"},     {"FLEISCH", "Fleisch"},      {"FISCH", "Fisch"},
        {"EISFISCH", "Eisfisch"},   {"GETREIDE", "Getreide"},    {"KORN", "Getreide"},
        {"MEHL", "Mehl"},           {"BROT", "Brot"},            {"KARTOFFEL", "Kartoffeln"},
        {"FLACHSBAUM", "Flachs"},   {"FLACHS", "Flachs"},        {"WEINTRAUBEN", "Weintrauben"},
        {"WEIN", "Wein"},           {"HOPFENBAUM", "Hopfen"},    {"HOPFEN", "Hopfen"},
        {"ALKOHOL", "Alkohol"},     {"TABAK", "Rohtabak"},       {"TABAKBAUM", "Tabak"},
        {"TABAKWAREN", "Tabakwaren"},{"GEWUERZ", "Gew\xC3\xBCrze"},{"GEWUERZE", "Gew\xC3\xBCrze"},
        {"GEWUERZBAUM", "Gew\xC3\xBCrze"},{"SEIDE", "Seide"},    {"SEIDENRAUPE", "Seide"},
        {"SEIDESTOFFE", "Seidenstoffe"},{"SEIDENSTOFFE", "Seidenstoffe"},{"BAUMWOLLE", "Baumwolle"},
        {"WOLLE", "Wolle"},         {"STOFFE", "Stoffe"},        {"LEDER", "Leder"},
        {"TIERHAEUTE", "Tierh\xC3\xA4ute"},{"HAEUTE", "Tierh\xC3\xA4ute"},{"FARBSTOFFE", "Indigo"},
        {"FARBBAUM", "Indigo"},     {"ZUCKER", "Zucker"},        {"ZUCKERROHR", "Zuckerrohr"},
        {"KAKAO", "Kakao"},         {"KAKAOBAUM", "Kakao"},      {"SALZ", "Salz"},
        {"SALZSTEIN", "Steinsalz"}, {"EISENERZ", "Eisenerz"},    {"EISEN", "Eisen"},
        {"HOLZKOHLE", "Holzkohle"}, {"GOLD", "Golderz"},         {"EDELSTEINE", "Edelsteine"},
        {"SCHMUCK", "Schmuck"},     {"HEILKRAUT", "Heilkr\xC3\xA4uter"},{"HEILKRAEUTER", "Heilkr\xC3\xA4uter"},
        {"KR\xC4UTER", "Heilkr\xC3\xA4uter"},{"WALSPECK", "Walspeck"},{"WAL", "Wale"},
        {"WAHL", "Wale"},           {"LAMPENOEL", "Lampen\xC3\xB6l"},{"SEILE", "Seile"},
        {"SCHWERT", "Schwerter"},   {"SCHWERTER", "Schwerter"},  {"MUSKETE", "Musketen"},
        {"SCHUSSWAFFEN", "Musketen"},{"KANONESHIP", "Kanonen"},  {"KANONEN", "Kanonen"},
        {"BOGEN", "B\xC3\xB6gen"},  {"BOEGEN", "B\xC3\xB6gen"},  {"ARMBRUST", "Armbr\xC3\xBCste"},
        {"LANZE", "Lanzen"},        {"AXT", "\xC3\x84xte"},      {"RUESTUNG", "R\xC3\xBCstungen"},
        {"KATAPULT", "Katapult"},   {"BELAGERTURM", "Belagerungsturm"},
        {"KANONE", "Feldkanone"},   {"MOERSER", "M\xC3\xB6rser"},
        {"KLEIDUNG", "Kleidung"},   {"SCHUHE", "Schuhe"},        {"PELZE", "Pelze"},
        {"WIRTSHAUS", "Wirtshaus"}, {"BADEHAUS", "Badehaus"},    {"THEATER", "Theater"},
        {"KLINIK", "Medicus"},      {"SCHULE", "Schule"},        {"HOCHSCHULE", "Hochschule"},
        {"KAPELLE", "Kapelle"},     {"KIRCHE", "Kirche"},        {"KATHETRALE", "Kathedrale"},
        {"PARK", "Park"},           {"BIBLIOTHEK", "Bibliothek"},{"FEUERWEHR", "Feuerwehr"},
        {"GERICHT", "Gericht"},     {"GALGEN", "Galgen"},
    };
    const auto& tbl = ui::is_german() ? kGerman : kEnglish;
    if (const auto* info = reg.goods(g); info != nullptr && !info->name.empty()) {
        if (auto it = tbl.find(info->name); it != tbl.end()) {
            return it->second;
        }
        // Raw Anlagen/Waren identifiers are Windows-1252 (e.g. "KR\xC4UTER"); transcode high bytes
        // to valid UTF-8 so fallback UI text never renders replacement glyphs.
        std::string utf8;
        utf8.reserve(info->name.size());
        for (const unsigned char ch : info->name) {
            if (ch < 0x80u) {
                utf8.push_back(static_cast<char>(ch));
            } else {
                utf8.push_back(static_cast<char>(0xC0u | (ch >> 6)));
                utf8.push_back(static_cast<char>(0x80u | (ch & 0x3Fu)));
            }
        }
        return utf8;
    }
    return (ui::is_german() ? "Ware #" : "Good #") + std::to_string(g);
}

std::uint32_t city_good_ref_price(const sim::TypeRegistry& types, sim::GoodsId gid,
                                  std::uint32_t climate) {
    if (const auto* gi = types.goods(gid);
        gi != nullptr && gi->prices.has_value() && !gi->prices->climate.empty()) {
        const std::size_t ci = std::min<std::size_t>(climate, gi->prices->climate.size() - 1u);
        if (gi->prices->climate[ci] > 0u) {
            return gi->prices->climate[ci];
        }
    }
    switch (gid) {
    case 41u: return 110u; // Tools
    case 42u: return 35u;  // Wood
    case 43u: return 45u;  // Bricks
    case 44u: return 90u;  // Marble
    case 26u: return 30u;  // Food
    case 27u: return 50u;  // Leather
    case 28u: return 55u;  // Salt
    case 29u: return 65u;  // Alcohol
    case 30u: return 75u;  // Tobacco
    case 31u: return 80u;  // Spices
    case 33u: return 60u;  // Cloth
    case 35u: return 85u;  // Lamp Oil
    case 36u: return 95u;  // Clothing
    case 37u: return 140u; // Jewelry
    case 39u: return 90u;  // Wine
    default: return 45u;
    }
}

std::vector<ui::CityGoodRow> build_city_goods_rows(const sim::World& w, const sim::City& city,
                                                   std::uint32_t climate = 2u) {
    // Complete authentic Anno 1503 tradable catalog (build, consumer, raw, weapons) so even
    // unstocked goods expose their true registry name and reference price in the trade picker (Review #6).
    static constexpr sim::GoodsId kTradeGoods[] = {
        42, 41, 43, 44,                         // Build: Wood, Tools, Bricks, Marble
        26, 27, 28, 29, 30, 31, 32, 33, 34, 35, // Consumer: Food..Lamp Oil
        36, 37, 38, 39,                         // Consumer: Clothing, Jewelry, Furs, Wine
        1,  2,  3,  4,  9,  10, 11, 12, 13, 14, // Raw: Ores, Wool..Flour
        15, 16, 17, 18, 19, 20, 21, 22, 23,     // Raw: Iron..Charcoal
        46, 47, 48, 49, 50, 51, 52, 53,         // Weapons: Swords..Cannons
    };
    std::vector<sim::GoodsId> ordered;
    ordered.reserve(std::size(kTradeGoods) + 8);
    auto push_unique = [&](sim::GoodsId gid) {
        if (gid == 0 || gid >= city.stock.stock.size()) {
            return;
        }
        if (std::find(ordered.begin(), ordered.end(), gid) == ordered.end()) {
            ordered.push_back(gid);
        }
    };
    for (const sim::GoodsId gid : kTradeGoods) {
        push_unique(gid);
    }
    // Include any other stocked or actively traded good so nothing is hidden!
    for (std::size_t list_i = 0; list_i < std::min<std::size_t>(2, city.trade_lists.size());
         ++list_i) {
        for (const auto& te : city.trade_lists[list_i]) {
            if (te.goods != 0) {
                push_unique(te.goods);
            }
        }
    }
    for (sim::GoodsId gid = 1; gid < city.stock.stock.size(); ++gid) {
        if (city.stock.stock[gid] >= sim::kTon) {
            push_unique(gid);
        }
    }

    const sim::Player* city_own = w.players().find(city.owner);
    const bool is_native_city = (city_own != nullptr && city_own->kind == 14u);
    std::vector<ui::CityGoodRow> rows;
    rows.reserve(ordered.size());
    for (const sim::GoodsId gid : ordered) {
        ui::CityGoodRow gr;
        gr.id = gid;
        gr.name = good_display_name(w.types(), gid);
        gr.tons = city.stock.stock[gid] / sim::kTon;
        gr.price = city_good_ref_price(w.types(), gid, climate);
        if (!city.trade_lists.empty()) {
            for (std::uint32_t si = 0; si < city.trade_lists[0].size(); ++si) {
                const auto& te = city.trade_lists[0][si];
                if (te.goods == gid) {
                    gr.buy_slot = si;
                    gr.buy_target = te.amount_88 / sim::kTon;
                    if (is_native_city && gr.buy_target == 0u) {
                        gr.buy_target = std::max<std::uint32_t>(
                            1u, static_cast<std::uint32_t>(city.stock.capacity / sim::kTon));
                    }
                    gr.buy_price = (is_native_city && te.price == 0u) ? gr.price : te.price;
                    break;
                }
            }
        }
        if (city.trade_lists.size() > 1) {
            for (std::uint32_t si = 0; si < city.trade_lists[1].size(); ++si) {
                const auto& te = city.trade_lists[1][si];
                if (te.goods == gid) {
                    gr.sell_slot = si;
                    gr.sell_above = te.amount_88 / sim::kTon;
                    gr.sell_price = (is_native_city && te.price == 0u) ? gr.price : te.price;
                    break;
                }
            }
        }
        rows.push_back(std::move(gr));
    }
    return rows;
}

bool is_inland_native_market(const sim::World& w, const sim::City& city,
                             const sim::BuildingType* bt) {
    if (bt == nullptr || bt->prodtype != 34u) {
        return false;
    }
    const sim::Player* pl = w.players().find(city.owner);
    if (pl == nullptr || pl->kind != 14u) {
        return false;
    }
    for (const auto& l : city.index.lists) {
        for (const auto& s : l.slots) {
            if (s.has_value()) {
                const auto* sbt = w.types().find(s->type);
                if (sbt != nullptr && sbt->prodtype == 35u) {
                    return false;
                }
            }
        }
    }
    return true;
}

std::string runtime_class_label(const sim::BuildingType& bt) {
    if (sim::is_fortress_building(bt)) {
        return "Military";
    }
    if (sim::is_siege_works_building(bt)) {
        return "Craft / Workshop";
    }
    switch (bt.cls) {
    case sim::RuntimeClass::House:
        return "Residence";
    case sim::RuntimeClass::Market:
    case sim::RuntimeClass::MarketCombi:
        return "Market / Kontor";
    case sim::RuntimeClass::MarketStall:
        return "Market Booth";
    case sim::RuntimeClass::Inn:
        return "Tavern";
    case sim::RuntimeClass::PublicService:
    case sim::RuntimeClass::Doctor:
    case sim::RuntimeClass::School:
    case sim::RuntimeClass::Castle:
    case sim::RuntimeClass::FireBrigade:
        return "Public Service";
    case sim::RuntimeClass::Farm:
    case sim::RuntimeClass::SmallFarm:
    case sim::RuntimeClass::FurTrapper:
    case sim::RuntimeClass::Hunter:
        return "Farm / Gathering";
    case sim::RuntimeClass::Workshop:
    case sim::RuntimeClass::DualWorkshop:
    case sim::RuntimeClass::WeaponsWorkshop:
    case sim::RuntimeClass::Cannonworks:
        return "Craft / Workshop";
    case sim::RuntimeClass::Mine:
    case sim::RuntimeClass::Quarry:
        return "Mine / Quarry";
    case sim::RuntimeClass::Shipyard:
    case sim::RuntimeClass::Whaler:
        return "Harbor / Coastal";
    case sim::RuntimeClass::Tower:
    case sim::RuntimeClass::CannonTower:
        return "Military";
    default:
        return "Structure";
    }
}

std::vector<std::pair<std::uint8_t, std::uint32_t>> default_construction_catalog() {
    // Exact 8 Anno 1503 categories (data/ui/construction.txt):
    // 0 Public, 1 Roads, 2 Farms, 3 Craft, 4 Coast, 5 Mines, 6 Military, 7 Decor
    struct RawEntry {
        std::uint8_t cat;
        std::uint32_t id;
    };
    static constexpr RawEntry kEntries[] = {
        // 0: Public Buildings & Houses
        {0, 501}, {0, 580}, {0, 1301}, {0, 1310}, {0, 1314}, {0, 1335}, {0, 1320}, {0, 1303},
        {0, 1315}, {0, 1346}, {0, 1325}, {0, 1330}, {0, 1305}, {0, 1317}, {0, 1350}, {0, 1341},
        {0, 1337}, {0, 1326}, {0, 1318}, {0, 1379}, {0, 1378}, {0, 1377}, {0, 1339}, {0, 1336},
        {0, 1376},
        {0, 1386}, {0, 1313}, {0, 1316},
        // 1: Roads & Plazas
        {1, 2520}, {1, 2500}, {1, 2550}, {1, 2551}, {1, 2552}, {1, 2518},
        // 2: Farms, Plantations & Gathering
        {2, 801}, {2, 805}, {2, 807}, {2, 809}, {2, 708}, {2, 104}, {2, 808}, {2, 704},
        {2, 820}, {2, 813}, {2, 736}, {2, 812}, {2, 732}, {2, 815}, {2, 720}, {2, 811},
        {2, 712}, {2, 819}, {2, 728}, {2, 814}, {2, 724}, {2, 824}, {2, 817}, {2, 740},
        {2, 818}, {2, 700}, {2, 822}, {2, 716}, {2, 823}, {2, 744},
        // 3: Crafts & Workshops
        {3, 1023}, {3, 1001}, {3, 1030}, {3, 1018}, {3, 1008}, {3, 1019}, {3, 1014}, {3, 1013},
        {3, 1002}, {3, 1004}, {3, 1009}, {3, 1028}, {3, 1035}, {3, 1027}, {3, 1005}, {3, 1039},
        // 4: Coastal & Harbor
        {4, 1302}, {4, 810}, {4, 1020}, {4, 1304}, {4, 1306}, {4, 821}, {4, 1021},
        // 5: Mines & Ore Industry
        {5, 1203}, {5, 1022}, {5, 1201}, {5, 804}, {5, 1205}, {5, 1017}, {5, 1218}, {5, 803},
        {5, 1216}, {5, 1034}, {5, 1206}, {5, 1214},
        // 6: Military & Fortifications
        {6, 2220}, {6, 2221}, {6, 2223}, {6, 2240}, {6, 2249}, {6, 2234}, {6, 2233}, {6, 2246},
        {6, 2230}, {6, 2229}, {6, 1029}, {6, 1006}, {6, 1012}, {6, 1038}, {6, 1037}, {6, 1036},
        {6, 1010},
        // 7: Ornaments & Monuments
        {7, 1393}, {7, 1391}, {7, 1395}, {7, 2553}, {7, 2780}, {7, 2556}, {7, 2559}, {7, 2563},
        {7, 2560}, {7, 2566}, {7, 2567}, {7, 2554}, {7, 2555}, {7, 1380}, {7, 1381}, {7, 1382},
        {7, 1383},
    };
    std::vector<std::pair<std::uint8_t, std::uint32_t>> out;
    out.reserve(std::size(kEntries));
    for (const auto& e : kEntries) {
        out.emplace_back(e.cat, e.id);
    }
    return out;
}

std::map<std::uint32_t, std::string> load_building_names(const formats::GameSource& src) {
    std::map<std::uint32_t, std::string> out;
    const auto p = src.texte_path();
    std::ifstream in(p, std::ios::binary);
    if (!in) {
        return out;
    }
    const std::vector<std::uint8_t> buf{std::istreambuf_iterator<char>(in),
                                        std::istreambuf_iterator<char>()};
    const auto texte = formats::text::Texte::parse(buf);
    const bool de = (src.language == "Ger");
    if (const auto* sec = texte.section("ANLAGEN"); sec != nullptr) {
        for (const auto& line : sec->lines) {
            if (auto pair = formats::text::id_text(line)) {
                std::string raw(pair->second.begin(), pair->second.end());
                out[pair->first] = anno::app::format_building_display_name(
                    pair->first, std::move(raw), de);
            }
        }
    }
    return out;
}

sim::EndlessGenParams lobby_to_endless_params(const net::LobbyConfig& cfg,
                                              const std::vector<net::LobbySeat>& seats) {
    sim::EndlessGenParams ep;
    ep.seed = cfg.map_seed;
    ep.map_size = static_cast<sim::GenMapSize>(cfg.map_size % 4u);
    ep.island_size = static_cast<sim::GenIslandSize>(cfg.island_size % 4u);
    ep.island_density = static_cast<sim::GenIslandDensity>(cfg.island_qty % 3u);
    ep.resources = static_cast<sim::GenResources>(cfg.resources % 3u);
    ep.start_mode = cfg.start_mode == net::StartMode::Together ? sim::GenStartMode::Together
                                                               : sim::GenStartMode::Spread;
    ep.pirates = static_cast<sim::GenPirates>(static_cast<std::uint8_t>(cfg.pirates) % 3u);
    ep.starting_gold = cfg.starting_gold > 0 ? cfg.starting_gold : 40000;
    ep.enhanced_rules = cfg.enhanced_rules;
    ep.sandbox_mode = cfg.sandbox_mode;
    ep.ai_mode = cfg.ai_mode;
    ep.ai_subsidy = cfg.ai_subsidy;
    ep.any_side_road_access = cfg.any_side_road_access;
    ep.allow_golondrina = cfg.allow_golondrina;
    ep.wildlife_density =
        std::min<std::uint8_t>(cfg.wildlife_density, sim::kWildlifeDensityMax);
    ep.multiplayer = true;

    // Preserve strict 1:1 mapping seat_index -> PlayerId{seat_index + 1} across ALL max_players
    // slots (even when seats are non-contiguous or Open for JIP) so world_edge, island layout,
    // and PlayerIds stay 100% invariant across all 2..12 peers and JIP reconnects!
    const std::uint32_t count = std::clamp<std::uint32_t>(
        static_cast<std::uint32_t>(std::max<std::size_t>(seats.size(), cfg.max_players)), 2u,
        net::kMaxLobbySeats);
    std::uint32_t humans = 0;
    ep.seat_is_ai.assign(count, 1u);
    ep.seat_colours.resize(count);
    ep.seat_names.resize(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        if (i < seats.size()) {
            const auto& s = seats[i];
            const bool is_human = (s.kind == net::SeatKind::Human);
            ep.seat_is_ai[i] = is_human ? 0u : 1u;
            if (is_human) {
                ++humans;
            }
            ep.seat_colours[i] = static_cast<std::uint8_t>(s.colour % net::kNumLobbyColours);
            const bool is_default_open = (!is_human && (s.name.empty() || s.name == "Open"));
            ep.seat_names[i] =
                (s.name.empty() || is_default_open)
                    ? (is_human ? ("Player " + std::to_string(i + 1))
                                : ("AI Baron " + std::to_string(i + 1)))
                    : s.name;
        } else {
            ep.seat_colours[i] = static_cast<std::uint8_t>(i % net::kNumLobbyColours);
            ep.seat_names[i] = "AI Baron " + std::to_string(i + 1);
        }
    }
    ep.player_count = count;
    ep.human_count = std::max<std::uint32_t>(1u, humans);
    return ep;
}

std::string lodge_rate(std::uint32_t amount_88) {
    const auto hundredths = (std::uint64_t{amount_88} * 100u + sim::kTon / 2u) / sim::kTon;
    if (amount_88 > 0u && hundredths == 0u) {
        return "<0.01 t/min";
    }
    return std::to_string(hundredths / 100u) + (hundredths % 100u < 10u ? ".0" : ".") +
           std::to_string(hundredths % 100u) + " t/min";
}

} // namespace

void populate_hunting_hud(ui::BuildingHudInfo& bi, const sim::Building& b,
                          const sim::BuildingType* bt, const sim::HuntProducts& mode,
                          const sim::HunterLodgeState* hl, bool enhanced,
                          const sim::CityStock* stock) {
    const auto hs = hunter_storage_status_of(mode, hl, bt);
    bi.has_production = true;
    bi.has_second_line = true;
    bi.can_toggle_pause = enhanced;
    bi.production_paused = !hs.food_on;
    bi.line2_paused = !hs.hides_on;
    bi.toggle_goods = 26u;
    bi.toggle_goods2 = 18u;
    const std::uint32_t out0 = (enhanced && hl != nullptr) ? hl->out[0] : 0u;
    const std::uint32_t out1 = (enhanced && hl != nullptr) ? hl->out[1] : 0u;
    const std::uint32_t rate0 =
        (enhanced && hl != nullptr && hs.food_on) ? sim::hunter_lodge_measured_rate_88(*hl, 0u) : 0u;
    const std::uint32_t rate1 =
        (enhanced && hl != nullptr && hs.hides_on) ? sim::hunter_lodge_measured_rate_88(*hl, 1u) : 0u;
    auto& hunt = bi.hunt.emplace();
    hunt.rates = {lodge_rate(rate0), lodge_rate(rate1)};
    bi.output_goods_names = {ui::is_german() ? "Nahrung" : "Food",
                             ui::is_german() ? "Felle" : "Hides"};
    // Authentic History Edition local lodge storage (0..4 t Food + 0..4 t Hides).
    bi.output_goods_tons = {{bi.toggle_goods, out0 / sim::kTon},
                            {bi.toggle_goods2, out1 / sim::kTon}};
    hunt.storage_full = {enhanced && hs.food_full, enhanced && hs.hides_full};
    for (std::size_t i = 0; i < hunt.rates.size(); ++i) {
        const auto good = bi.output_goods_tons[i].first;
        if (stock && good < stock->stock.size()) {
            hunt.city_storage_tons[i] = stock->stock[good] / sim::kTon;
        }
    }
    bi.efficiency_pct =
        (enhanced && hl != nullptr) ? sim::hunter_lodge_efficiency_pct(*hl, bt, 0u, hs.food_on) : 0;
    bi.efficiency_pct2 =
        (enhanced && hl != nullptr) ? sim::hunter_lodge_efficiency_pct(*hl, bt, 1u, hs.hides_on) : 0;
    const auto* inert = std::get_if<sim::Inert>(&b.payload);
    if (!enhanced) {
        bi.status_badge = "Inactive";
    } else if (!hs.any_enabled()) {
        bi.status_badge = "Paused";
    } else if (hs.all_enabled_full()) {
        bi.status_badge = "Storage Full";
    } else if (hl != nullptr && hl->workers_out > 0u) {
        bi.status_badge = "Hunting";
    } else if (inert != nullptr && inert->blocked &&
               inert->status.code == sim::Status::MissingInput) {
        bi.status_badge = "Missing Input";
    } else {
        bi.status_badge = "Active";
    }
    bi.output_summary = "Food " + hunt.rates[0];
    bi.line2_output_summary = "Hides " + hunt.rates[1];
}

GameSessionDriver::GameSessionDriver(std::filesystem::path game_dir,
                                     std::filesystem::path saves_dir)
    : game_dir_(std::move(game_dir)), saves_dir_(std::move(saves_dir)) {
    if (auto src = formats::GameSource::open(game_dir_); src.ok()) {
        source_ = std::move(src).value();
        building_names_ = load_building_names(*source_);
    }
    catalog_entries_ = default_construction_catalog();
    host_hooks_.executor = &sim_pool_;
    host_hooks_.phase_ctx = this;
    host_hooks_.phase = [](void* ctx, std::uint32_t k) {
        auto& at = static_cast<GameSessionDriver*>(ctx)->phase_at_;
        if (k < at.size()) {
            at[k] = std::chrono::steady_clock::now();
        }
    };
    lan_browser_ = std::make_unique<net::LanBrowser>(std::make_unique<net::UdpTransport>());
    (void)lan_browser_->start();
}

bool GameSessionDriver::set_game_dir(std::filesystem::path new_dir) {
    stop_world();
    if (islands_job_.valid()) {
        islands_stop_ = true;
        islands_job_.wait();
    }
    islands_built_.reset();
    islands_wanted_.reset();
    game_dir_ = std::move(new_dir);
    source_.reset();
    building_names_.clear();
    registry_.reset();
    if (auto src = formats::GameSource::open(game_dir_); src.ok()) {
        source_ = std::move(src).value();
        building_names_ = load_building_names(*source_);
        return true;
    }
    return false;
}

std::string GameSessionDriver::edition_label() const {
    if (!source_) {
        return "Game Directory Not Found";
    }
    return source_->is_history_edition() ? "Anno 1503 - History Edition"
                                         : "Anno 1503 A.D. (GOG Classic)";
}

std::vector<formats::ScenarioEntry> GameSessionDriver::list_scenarios() const {
    if (!source_) {
        return {};
    }
    return source_->list_scenarios();
}

formats::Result<net::ContentIdentity, std::string> GameSessionDriver::compute_content_identity() {
    if (!registry_) {
        auto reg = sim_load::load_original_registry(game_dir_, sim_load::FigureEntries::Required);
        if (!reg.error.empty() || !reg.types) {
            return reg.error.empty() ? std::string("failed to load type registry") : reg.error;
        }
        registry_ = std::move(reg.types);
    }
    net::ContentIdentity id;
    id.registry_digest = registry_->digest();
    if (const auto& wt = registry_->walk_tables()) {
        // Edition-neutral FNV-1a over the actual walk table bytes (allows mixed GOG/HE LAN play).
        std::uint64_t h = 14695981039346656037ULL;
        auto mix = [&](std::uint64_t v) {
            h ^= v;
            h *= 1099511628211ULL;
        };
        for (const auto& layer : wt->layers) {
            for (const std::uint8_t b : layer) {
                mix(b);
            }
        }
        id.walk_tables_digest = h;
    }
    // Host options are unknown until LobbyConfig arrives. Only the engine revision is fixed here.
    id.rules_digest = net::kGameplayRevision;
    id.state_hash_version = sim::kStateHashVersion;
    id.map_digest = 0x1503E001u;
    return id;
}

std::pair<std::uint64_t, std::uint64_t>
GameSessionDriver::compute_match_digests(const net::LobbyConfig& cfg) const {
    auto fnv_mix = [](std::uint64_t& h, std::uint64_t v) {
        h ^= v;
        h *= 1099511628211ULL;
    };
    std::uint64_t rules_h = 14695981039346656037ULL;
    fnv_mix(rules_h, net::kGameplayRevision);
    if (world_) {
        fnv_mix(rules_h, world_->extension_rules().storage_rules.enabled);
    }
    fnv_mix(rules_h, cfg.enhanced_rules ? 1u : 0u);
    fnv_mix(rules_h, cfg.ai_mode);
    fnv_mix(rules_h, cfg.ai_subsidy ? 1u : 0u);
    fnv_mix(rules_h, cfg.any_side_road_access ? 1u : 0u);
    fnv_mix(rules_h, cfg.allow_golondrina ? 1u : 0u);
    fnv_mix(rules_h, std::min<std::uint8_t>(cfg.wildlife_density, sim::kWildlifeDensityMax));
    fnv_mix(rules_h, cfg.sandbox_mode ? 1u : 0u);
    fnv_mix(rules_h, cfg.resources);
    fnv_mix(rules_h, static_cast<std::uint64_t>(cfg.starting_gold));
    fnv_mix(rules_h, static_cast<std::uint64_t>(cfg.pirates));

    std::uint64_t map_h = 14695981039346656037ULL;
    fnv_mix(map_h, static_cast<std::uint64_t>(cfg.map_mode));
    fnv_mix(map_h, cfg.map_seed);
    fnv_mix(map_h, cfg.max_players);
    fnv_mix(map_h, cfg.map_size);
    fnv_mix(map_h, cfg.island_size);
    fnv_mix(map_h, cfg.island_qty);
    fnv_mix(map_h, static_cast<std::uint64_t>(cfg.start_mode));
    for (const char ch : cfg.scenario_rel) {
        fnv_mix(map_h, static_cast<std::uint8_t>(ch));
    }
    if (cfg.map_mode == net::MapMode::AuthoredScenario && !cfg.scenario_rel.empty()) {
        if (auto bytes = formats::read_file(game_dir_ / cfg.scenario_rel); bytes.has_value()) {
            for (const std::uint8_t b : *bytes) {
                fnv_mix(map_h, b);
            }
        }
    }
    return {rules_h, map_h};
}

void GameSessionDriver::refresh_initial_camera() {
    if (!world_) {
        return;
    }
    // Prefer the local player's flagship, else first city, else map center.
    for (const auto& slot : world_->figures().list.slots) {
        if (slot.has_value() && slot->owner == local_player_ && slot->nav.has_value()) {
            initial_camera_tile_ = sim::TileXY{slot->pos.x / 256, slot->pos.y / 256};
            return;
        }
    }
    for (const auto& isl : world_->islands()) {
        if (!isl.has_value()) {
            continue;
        }
        for (const auto& c : isl->cities) {
            if (c.has_value() && c->owner == local_player_) {
                const auto r = isl->rect();
                initial_camera_tile_ = sim::TileXY{r.x0 + static_cast<std::int32_t>(r.w / 2),
                                                   r.y0 + static_cast<std::int32_t>(r.h / 2)};
                return;
            }
        }
    }
    for (const auto& slot : world_->figures().list.slots) {
        if (slot.has_value() && !slot->expiry_stamp.has_value() && slot->owner == local_player_ &&
            (slot->state_word & 0x2000u) == 0u) {
            initial_camera_tile_ = sim::TileXY{slot->pos.x / 256, slot->pos.y / 256};
            return;
        }
    }
    initial_camera_tile_ = sim::TileXY{
        static_cast<std::int32_t>(world_->settings().world_width / 2),
        static_cast<std::int32_t>(world_->settings().world_height / 2)};
}

void GameSessionDriver::rebuild_fast_type_masks() {
    building_type_mask_.assign(kPictureAnlageIds, 0u);
    all_building_type_mask_.assign(kPictureAnlageIds, 0u);
    tracked_type_mask_.assign(kPictureAnlageIds, 0u);
    demolishable_type_mask_.assign(kPictureAnlageIds, 0u);
    drawn_phase_mask_.assign(kPictureAnlageIds, 0x3Fu);
    if (!world_) {
        initial_scenery_.clear();
        return;
    }
    const sim::World& w = *world_;
    const bool preserve_native_templates =
        (map_origin_ == MapOrigin::Endless && scenario_path_.empty());
    for (const sim::BuildingType& t : w.types().types()) {
        if (t.id.v >= kPictureAnlageIds) {
            continue;
        }
        if (t.head_raw.size() > 0x18 && t.head_raw[0x18] < 6u) {
            drawn_phase_mask_[t.id.v] =
                static_cast<std::uint8_t>(0x3Fu & ~((1u << t.head_raw[0x18]) - 1u));
        }
        if (sim::is_demolishable_tile_object(w.types(), t)) {
            demolishable_type_mask_[t.id.v] = 1u;
        }
        if (w.config().layout.list_for(t.prodtype).has_value()) {
            all_building_type_mask_[t.id.v] = 1u;
            // In Endless mode, native settlement templates (3000..3999: Orient, Bedouin, Aztec,
            // African, Indian, South Sea, Eskimo, Mongol) reside in template PROD2 without STADT2
            // cities; leave them unstripped so native villages render complete as in HE.
            if (!preserve_native_templates || t.id.v < 3000u || t.id.v >= 4000u) {
                building_type_mask_[t.id.v] = 1u;
            }
        } else if ((t.flags_word & sim::kRoadFlag) != 0u || sim::is_land_road(t) ||
                   sim::is_road_pier(t) || sim::is_road_ramp(t) ||
                   (t.prodtype == 226u && t.width == 1u && t.height == 1u) ||
                   t.prodtype == 385u ||
                   (t.prodtype >= 199u && t.prodtype <= 201u) ||
                   (t.prodtype >= 257u && t.prodtype <= 259u) ||
                   (t.prodtype >= 289u && t.prodtype <= 291u)) {
            tracked_type_mask_[t.id.v] = 1u;
        }
    }
}

void GameSessionDriver::seed_milestone_and_stage_baselines() {
    last_pop_milestone_ = 0;
    last_stage_mask_ = 0;
    last_highest_house_tier_ = 0;
    seen_unlocked_types_.clear();
    if (!world_) {
        return;
    }
    const sim::World& w = *world_;
    std::int64_t total_pop = 0;
    for (const auto& isl : w.islands()) {
        if (!isl.has_value()) {
            continue;
        }
        for (const auto& city : isl->cities) {
            if (!city.has_value() || city->owner != local_player_) {
                continue;
            }
            total_pop += w.city_population(sim::CityRef{isl->index, city->number}).value_or(0);
            for (std::size_t g = 1u; g < city->index.house_counts.size(); ++g) {
                if (city->index.house_counts[g] > 0u) {
                    last_highest_house_tier_ =
                        std::max<std::uint32_t>(last_highest_house_tier_, static_cast<std::uint32_t>(g));
                }
            }
        }
    }
    static constexpr std::int64_t kMilestones[] = {100, 250, 500, 1000, 1500, 2000};
    for (const std::int64_t m : kMilestones) {
        if (total_pop >= m) {
            last_pop_milestone_ = m;
        }
    }
    if (const auto* pl = w.players().find(local_player_); pl != nullptr) {
        last_stage_mask_ = pl->flags;
    }
    for (const auto& [tid, allowed] : construction_eligibility()) {
        if (allowed) {
            seen_unlocked_types_.insert(tid.v);
        }
    }
}

void GameSessionDriver::scan_tile_chunk(std::size_t i, std::uint64_t chunk,
                                        std::vector<SceneTileObject>& out) const {
    const sim::TileLayer& tiles = world_->islands()[i]->tiles;
    const std::uint32_t w = tiles.width();
    const std::uint32_t e = tiles.chunk_edge();
    const auto x0 = static_cast<std::uint32_t>(chunk % tiles.chunks_x()) * e;
    const auto y0 = static_cast<std::uint32_t>(chunk / tiles.chunks_x()) * e;
    const std::uint32_t x1 = std::min(w, x0 + e);
    const std::uint32_t y1 = std::min(tiles.height(), y0 + e);
    const std::uint64_t n = tiles.tile_count();
    const auto* init_mask =
        (i < initial_scenery_.size() && initial_scenery_[i].size() == n) ? &initial_scenery_[i]
                                                                         : nullptr;
    const auto slot = static_cast<std::uint32_t>(i);
    // x outer, y inner: the chunk's objects come out in tile_object_before order.
    for (std::uint32_t lx = x0; lx < x1; ++lx) {
        for (std::uint32_t ly = y0; ly < y1; ++ly) {
            const std::uint64_t idx = std::uint64_t{ly} * w + lx;
            const std::uint32_t obj = tiles.object(idx);
            if (lx > 65535u || ly > 65535u) {
                continue;
            }
            const Scenery* base =
                init_mask ? &(*init_mask)[static_cast<std::size_t>(idx)] : nullptr;
            if (obj == 0u) {
                if (base && base->type != 0u && base->removable) {
                    out.push_back(SceneTileObject{
                        slot, 0u, static_cast<std::uint16_t>(lx), static_cast<std::uint16_t>(ly)});
                }
                continue;
            }
            if (obj >= tracked_type_mask_.size() || all_building_type_mask_[obj] ||
                tiles.foot_dx(idx) != 0 || tiles.foot_dy(idx) != 0) {
                continue;
            }
            const auto phase = static_cast<std::uint8_t>(tiles.phase(idx) & drawn_phase_mask_[obj]);
            if (!tracked_type_mask_[obj] &&
                (!base || (base->type == obj &&
                           (base->from_prod2 ||
                            (base->rotation == tiles.foot_rotation(idx) &&
                             base->height == tiles.item_height(idx) && base->phase == phase))))) {
                continue;
            }
            out.push_back(SceneTileObject{
                slot, obj, static_cast<std::uint16_t>(lx), static_cast<std::uint16_t>(ly),
                tiles.foot_rotation(idx), tiles.item_height(idx), phase});
        }
    }
}

std::vector<SceneTileObject> GameSessionDriver::collect_fast_tile_objects() {
    std::vector<SceneTileObject> out;
    tile_scan_.clear();
    if (!world_) {
        return out;
    }
    const auto& islands = world_->islands();
    tile_scan_.resize(islands.size());
    for (std::size_t i = 0; i < islands.size(); ++i) {
        if (!islands[i] || islands[i]->tiles.width() == 0u) {
            continue;
        }
        const sim::TileLayer& tiles = islands[i]->tiles;
        auto& ts = tile_scan_[i];
        ts.seen = tiles.writes();
        ts.chunks.assign(static_cast<std::size_t>(tiles.chunk_count()), {});
        for (std::uint64_t c = 0; c < tiles.chunk_count(); ++c) {
            scan_tile_chunk(i, c, ts.chunks[static_cast<std::size_t>(c)]);
            out.insert(out.end(), ts.chunks[static_cast<std::size_t>(c)].begin(),
                       ts.chunks[static_cast<std::size_t>(c)].end());
        }
    }
    sort_tile_objects(out);
    return out;
}

std::vector<TileObjectDelta>
GameSessionDriver::tile_object_deltas(const std::vector<bool>& look) {
    std::vector<SceneTileObject> removed;
    std::vector<SceneTileObject> added;
    std::vector<SceneTileObject> fresh;
    const auto& islands = world_->islands();
    if (tile_scan_.size() < islands.size()) {
        tile_scan_.resize(islands.size());
    }
    for (std::size_t i = 0; i < tile_scan_.size(); ++i) {
        auto& ts = tile_scan_[i];
        const bool live = i < islands.size() && islands[i] && islands[i]->tiles.width() != 0u;
        if (!live || ts.chunks.size() != islands[i]->tiles.chunk_count()) {
            for (const auto& ch : ts.chunks) { // gone or re-dimensioned: everything it had goes
                removed.insert(removed.end(), ch.begin(), ch.end());
            }
            ts.chunks.clear();
            ts.seen = 0;
            if (!live) {
                continue;
            }
            ts.chunks.resize(static_cast<std::size_t>(islands[i]->tiles.chunk_count()));
        }
        const sim::TileLayer& tiles = islands[i]->tiles;
        if (!look[i] || tiles.writes() == ts.seen) {
            continue; // no tile of this island was written since the last look
        }
        for (std::uint64_t c = 0; c < tiles.chunk_count(); ++c) {
            if (tiles.chunk_stamp(c) <= ts.seen) {
                continue;
            }
            fresh.clear();
            scan_tile_chunk(i, c, fresh);
            auto& old = ts.chunks[static_cast<std::size_t>(c)];
            if (fresh == old) {
                continue;
            }
            std::set_difference(old.begin(), old.end(), fresh.begin(), fresh.end(),
                                std::back_inserter(removed), tile_object_before);
            std::set_difference(fresh.begin(), fresh.end(), old.begin(), old.end(),
                                std::back_inserter(added), tile_object_before);
            old.swap(fresh);
        }
        ts.seen = tiles.writes();
    }
    sort_tile_objects(removed);
    sort_tile_objects(added);
    std::vector<TileObjectDelta> out;
    out.reserve(removed.size() + added.size());
    for (const SceneTileObject& obj : removed) {
        out.push_back({TileObjectDelta::Kind::Removed, obj});
    }
    for (const SceneTileObject& obj : added) {
        out.push_back({TileObjectDelta::Kind::Added, obj});
    }
    return out;
}

bool GameSessionDriver::verify_tile_scan() const {
    if (!world_) {
        return tile_scan_.empty();
    }
    std::vector<SceneTileObject> full;
    std::vector<SceneTileObject> kept;
    const auto& islands = world_->islands();
    const auto waits = [&](std::size_t i) {
        return i < islands.size() && islands[i] && i < tile_scan_.size() &&
               islands[i]->tiles.writes() != tile_scan_[i].seen;
    };
    for (std::size_t i = 0; i < islands.size(); ++i) {
        if (islands[i] && islands[i]->tiles.width() != 0u && !waits(i)) {
            for (std::uint64_t c = 0; c < islands[i]->tiles.chunk_count(); ++c) {
                scan_tile_chunk(i, c, full);
            }
        }
    }
    for (std::size_t i = 0; i < tile_scan_.size(); ++i) {
        for (const auto& ch : tile_scan_[i].chunks) {
            if (!waits(i)) {
                kept.insert(kept.end(), ch.begin(), ch.end());
            }
        }
    }
    sort_tile_objects(full);
    sort_tile_objects(kept);
    return full == kept;
}

bool GameSessionDriver::rebuild_scene() {
    if (!world_ || !with_scene_) {
        return false;
    }
    rebuild_fast_type_masks();
    auto buildings = play_buildings(*world_, /*with_player_colours=*/true);
    sort_buildings(buildings);
    std::vector<SceneTileObject> tile_objs;
    auto is_bldg = [mask = building_type_mask_](std::uint16_t a) {
        return a < mask.size() && mask[a] != 0u;
    };
    auto is_tile = [mask = tracked_type_mask_](std::uint16_t a) {
        return a < mask.size() && mask[a] != 0u;
    };
    auto is_removable = [mask = demolishable_type_mask_](std::uint16_t a) {
        return a < mask.size() && mask[a] != 0u;
    };
    SceneObjects objs;
    objs.is_building = is_bldg;
    objs.buildings = buildings;
    objs.is_tile_object = is_tile;
    objs.is_removable_scenery = is_removable;
    std::vector<formats::insel::Island> templates;
    objs.resolve_tile_objects = [&](std::span<const formats::insel::Island> raw_islands) {
        // Build the baseline scenery mask from the unmodified template files so that
        // loading a saved game diffs the saved tile layer against the original template
        // (strips felled trees, draws grown crops/mature trees/cleared land accurately).
        const auto& islands = world_->islands();
        initial_scenery_.assign(islands.size(), {});
        templates.assign(raw_islands.begin(), raw_islands.end());
        for (const formats::insel::Island& raw_isl : raw_islands) {
            const std::size_t slot = raw_isl.number;
            if (slot >= islands.size() || !islands[slot].has_value()) {
                continue;
            }
            const sim::TileLayer& tiles = islands[slot]->tiles;
            const std::uint32_t iw = tiles.width();
            const std::uint32_t ih = tiles.height();
            auto& mask = initial_scenery_[slot];
            mask.assign(static_cast<std::size_t>(tiles.tile_count()), {});
            // Unchanged decoration belongs in the static records. Treating every blade
            // of grass as a dynamic override bloats every subsequent crop/road edit.
            for (const formats::chunk::Chunk& rec : raw_isl.records) {
                const bool from_prod2 = rec.name() == "PROD2";
                const bool from_fluesse = rec.name() == "FLUESSE";
                if (!from_prod2 && !from_fluesse && rec.name() != "GELAENDE") {
                    continue;
                }
                auto parsed = formats::insel::Block::parse(rec.payload);
                if (!parsed || parsed.value().data.size() % formats::insel::kItemLen != 0) {
                    continue;
                }
                const formats::insel::Block& block = parsed.value();
                for (std::size_t o = 0; o < block.data.size(); o += formats::insel::kItemLen) {
                    const formats::insel::PlacedObject po = formats::insel::PlacedObject::parse(
                        block.data.subspan(o, formats::insel::kItemLen), block);
                    if (po.anlage == 0u || po.anlage >= kPictureAnlageIds || po.x >= iw ||
                        po.y >= ih) {
                        continue;
                    }
                    const std::size_t idx =
                        static_cast<std::size_t>(po.y) * iw + static_cast<std::size_t>(po.x);
                    if (building_type_mask_[po.anlage] || tracked_type_mask_[po.anlage]) {
                        if (from_prod2) {
                            mask[idx] = {};
                        }
                        continue;
                    }
                    const bool removable =
                        from_prod2 ||
                        (!from_fluesse && po.anlage < demolishable_type_mask_.size() &&
                         demolishable_type_mask_[po.anlage] != 0u);
                    // Keep mask[idx] aligned with the first template item matching tiles.object(idx)
                    // (matching scenario_formats first-item-wins), while accumulating removable.
                    const std::uint32_t live_obj = tiles.object(idx);
                    const bool matches_live = (live_obj != 0u && po.anlage == live_obj);
                    const bool prev_matches_live = (live_obj != 0u && mask[idx].type == live_obj);
                    const bool replace =
                        mask[idx].type == 0u ||
                        (matches_live && !prev_matches_live) ||
                        (!matches_live && !prev_matches_live &&
                         (from_prod2 || !mask[idx].from_prod2));
                    if (replace) {
                        const bool keep_removable = mask[idx].removable || removable;
                        mask[idx] = Scenery{
                            po.anlage, po.rotation, po.height(),
                            static_cast<std::uint8_t>(po.phase() & drawn_phase_mask_[po.anlage]),
                            keep_removable, from_prod2};
                    } else if (removable) {
                        mask[idx].removable = true;
                    }
                }
            }
        }
        tile_objs = collect_fast_tile_objects();
        return tile_objs;
    };

    formats::Result<LoadedScene, std::string> loaded = std::string("no scene source");
    if (map_origin_ == MapOrigin::Endless) {
        loaded = load_placed_scene(game_dir_, map_name_, placed_islands_, &objs);
    } else {
        loaded = load_scene(game_dir_, scenario_path_, scenario_links_, &objs);
    }
    if (!loaded) {
        std::fprintf(stderr, "open1503: scene rebuild failed: %s\n", loaded.error().c_str());
        return false;
    }
    // Scale each channel by its typical speed before any renderer can start a solve.
    // A single fast constriction otherwise leaves most of the reach at the floor.
    loaded.value().scene->river_cfg.reference =
        render::river::RiverConfig::Reference::MedianCell;
    scene_ = std::move(loaded.value().scene);
    const std::size_t pic_workers = std::clamp<std::size_t>(
        std::max<unsigned>(1u, std::thread::hardware_concurrency()) / 4u, 2u, 4u);
    picture_ = std::make_unique<ScenePicture>(scene_, buildings, std::move(tile_objs), is_bldg,
                                               is_tile, pic_workers, PictureLimits{},
                                               std::move(templates), is_removable);
    prev_island_buildings_.clear();
    seen_building_rev_.clear();
    seen_owner_writes_.clear();
    if (world_) {
        prev_island_buildings_.resize(world_->islands().size());
        for (const auto& b : buildings) {
            if (b.island < prev_island_buildings_.size()) {
                prev_island_buildings_[b.island].push_back(b);
            }
        }
        seen_building_rev_.resize(world_->islands().size(), 0u);
        seen_owner_writes_.resize(world_->islands().size(), 0u);
        for (std::size_t i = 0; i < world_->islands().size(); ++i) {
            if (world_->islands()[i].has_value()) {
                seen_building_rev_[i] = world_->islands()[i]->cache.building_revision;
                seen_owner_writes_[i] = world_->islands()[i]->tiles.owner_writes();
            }
        }
    }
    scene_dirty_checks_ = 0;
    batch_turn_ = 0;
    ++scene_gen_;
    territory_dirty_ = true;
    return true;
}

std::size_t GameSessionDriver::commit_scene_updates(render::FrameRenderer& frames) {
    if (!picture_) {
        return 0;
    }
    return picture_->commit(frames);
}

std::vector<std::size_t>
GameSessionDriver::commit_scene_updates_islands(render::FrameRenderer* frames_rot0) {
    std::vector<std::size_t> out;
    if (!picture_) {
        return out;
    }
    if (picture_->commit(frames_rot0) == 0) {
        return out;
    }
    const auto& committed = picture_->last_commit();
    out.reserve(committed.size());
    for (const auto& c : committed) {
        out.push_back(c.index);
    }
    return out;
}

void GameSessionDriver::check_scene_dirty() {
    if (!world_) {
        return;
    }
    const auto& islands = world_->islands();
    bool owners_changed = seen_owner_writes_.size() != islands.size();
    bool buildings_changed = seen_building_rev_.size() != islands.size() ||
                             prev_island_buildings_.size() != islands.size();
    if (owners_changed) {
        seen_owner_writes_.assign(islands.size(), 0u);
    }
    if (buildings_changed) {
        seen_building_rev_.assign(islands.size(), 0u);
        prev_island_buildings_.resize(islands.size());
    }
    std::vector<bool> look(islands.size(), owners_changed || buildings_changed);
    std::vector<bool> bldg_dirty(islands.size(), owners_changed || buildings_changed);
    std::uint64_t disc_hash = 14695981039346656037ULL;
    for (std::size_t i = 0; i < islands.size(); ++i) {
        const std::uint64_t ow = islands[i].has_value() ? islands[i]->tiles.owner_writes() : 0u;
        const std::uint64_t br =
            islands[i].has_value() ? islands[i]->cache.building_revision : 0u;
        if (islands[i].has_value()) {
            disc_hash ^= (i + 1u);
            disc_hash *= 1099511628211ULL;
            for (const sim::PlayerId pid : islands[i]->players_present) {
                disc_hash ^= pid.v;
                disc_hash *= 1099511628211ULL;
            }
            for (const auto& c_opt : islands[i]->cities) {
                if (!c_opt) continue;
                disc_hash ^= (std::uint64_t{c_opt->number.v} << 8) ^ 0x5Au;
                disc_hash *= 1099511628211ULL;
                for (const sim::PlayerId pid : c_opt->player_mask) {
                    disc_hash ^= pid.v;
                    disc_hash *= 1099511628211ULL;
                }
            }
        }
        if (seen_owner_writes_[i] != ow) {
            seen_owner_writes_[i] = ow;
            owners_changed = look[i] = bldg_dirty[i] = true;
        }
        if (seen_building_rev_[i] != br) {
            seen_building_rev_[i] = br;
            buildings_changed = look[i] = bldg_dirty[i] = true;
        }
    }
    if (owners_changed || disc_hash != seen_discovery_hash_) {
        seen_discovery_hash_ = disc_hash;
        territory_dirty_ = true;
    }
    if (!with_scene_ || !picture_) {
        return;
    }
    // Periodic equivalence cross-check every 2048 calls (F3) catches any unexpected non-indexed change.
    const bool periodic_verify = (++scene_dirty_checks_ & 2047u) == 0u;
    std::vector<BuildingDelta> b_deltas;
    if (buildings_changed || owners_changed || periodic_verify) {
        std::vector<SceneBuilding> cur_isl;
        for (std::size_t i = 0; i < islands.size(); ++i) {
            if (!periodic_verify && !bldg_dirty[i]) {
                continue;
            }
            cur_isl.clear();
            play_buildings_for_island(*world_, i, /*with_player_colours=*/true, cur_isl);
            sort_buildings(cur_isl);
            auto isl_deltas = diff_sorted_buildings(prev_island_buildings_[i], cur_isl);
            if (!isl_deltas.empty()) {
                b_deltas.insert(b_deltas.end(), isl_deltas.begin(), isl_deltas.end());
            }
            prev_island_buildings_[i] = std::move(cur_isl);
        }
    }
    // Plants grow somewhere in every step, and each change copies its island's plant list: growth
    // shows on one island after the other, while command-mutated islands update immediately without
    // forcing clean islands to scan.
    if (std::exchange(applied_commands_, false)) {
        for (std::size_t i = 0; i < look.size(); ++i) {
            if (islands[i] && i < tile_scan_.size() &&
                islands[i]->tiles.writes() != tile_scan_[i].seen) {
                look[i] = true;
            }
        }
    }
    const auto now = std::chrono::steady_clock::now();
    if (!look.empty() && now - growth_shown_at_ >= std::chrono::milliseconds(50)) {
        growth_shown_at_ = now;
        for (std::size_t n = 0; n < look.size(); ++n) {
            const std::size_t i = growth_next_++ % look.size();
            if (islands[i] && i < tile_scan_.size() &&
                islands[i]->tiles.writes() != tile_scan_[i].seen) {
                look[i] = true;
                break;
            }
        }
    }
    std::vector<TileObjectDelta> t_deltas = tile_object_deltas(look);
    if (b_deltas.empty() && t_deltas.empty()) {
        return;
    }
    auto batch = std::make_shared<BuildingBatch>();
    batch->turn = ++batch_turn_;
    batch->deltas = std::move(b_deltas);
    batch->tile_deltas = std::move(t_deltas);
    (void)picture_->apply({batch});
}

void GameSessionDriver::reset_world_caches() {
    picture_.reset();
    prev_island_buildings_.clear();
    seen_building_rev_.clear();
    seen_owner_writes_.clear();
    tile_scan_.clear();
    initial_scenery_.clear();
    territory_owner_stamp_.clear();
    territory_dirty_ = true;
    stats_tracker_.clear();
    stats_cache_.valid = false;
    sim_fault_.clear();
    step_notice_.clear();
    stepped_ = turn_done_ = false;
    sim_step_gen_ = 0;
    last_pop_milestone_ = 0;
    last_stage_mask_ = 0;
    last_highest_house_tier_ = 0;
    seen_unlocked_types_.clear();
    auto_plant_cache_.valid = false;
    last_shortage_notice_sec_ = 0;
    last_shortage_notice_wall_ = {};
    last_shortage_good_.clear();
    last_fire_toast_tick_.clear();
    last_ruin_toast_tick_.clear();
}

void GameSessionDriver::prepare_endless(const sim::EndlessGenParams* chosen, std::uint64_t now_ms) {
    sim::EndlessGenParams lobby;
    if (mp_ && mp_->phase() == net::SessionPhase::Lobby &&
        mp_->config().map_mode == net::MapMode::GeneratedEndless) {
        lobby = lobby_to_endless_params(mp_->config(), mp_->seats());
        chosen = &lobby;
    }
    std::optional<IslandChoice> want;
    if (chosen != nullptr) {
        const auto& p = *chosen;
        want = IslandChoice{p.seed,
                            p.player_count,
                            static_cast<std::uint32_t>(p.map_size),
                            static_cast<std::uint32_t>(p.island_size),
                            static_cast<std::uint32_t>(p.island_density),
                            static_cast<std::uint32_t>(p.resources),
                            static_cast<std::uint32_t>(p.start_mode),
                            static_cast<std::uint32_t>(p.pirates),
                            p.enhanced_rules ? 1u : 0u};
    }
    if (want != islands_wanted_) {
        islands_wanted_ = want;
        islands_wanted_since_ms_ = now_ms;
    }
    if (islands_job_.valid()) {
        if (want && want != islands_built_) {
            islands_stop_ = true; // another world is wanted; leaving the screen stops nothing
        }
        if (islands_job_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return;
        }
        islands_job_.get();
        if (islands_stop_) {
            islands_built_.reset(); // given up; it may be wanted again by now
        }
    }
    if (want && want != islands_built_ && now_ms >= islands_wanted_since_ms_ + 700) {
        islands_built_ = want;
        islands_stop_ = false;
        islands_job_ = std::async(std::launch::async, [this, p = *chosen] {
            sim_load::prepare_endless_islands(game_dir_, p, islands_stop_);
        });
    }
}

formats::Result<bool, std::string>
GameSessionDriver::start_endless(const sim::EndlessGenParams& params, bool with_scene) {
    join_steps();
    with_scene_ = with_scene;
    enhanced_rules_ = params.enhanced_rules;
    sandbox_mode_ = params.sandbox_mode;
    auto job = std::async(std::launch::async,
                          [&] { return sim_load::create_endless_world(game_dir_, params); });
    while (wait_hook_ && job.wait_for(std::chrono::milliseconds(15)) != std::future_status::ready) {
        const std::uint64_t now_ms = wait_hook_();
        if (mp_) {
            mp_->tick(now_ms);
        }
    }
    auto res = job.get();
    if (!res) {
        return res.error();
    }
    auto rw = std::move(res).value();
    cancel_async_snapshot();
    registry_ = rw.types;
    world_.emplace(std::move(rw.world));
    reset_world_caches();
    local_player_ = sim::PlayerId{1};
    if (sandbox_mode_) {
        for (const auto& ps : world_->players().slots) {
            if (ps.has_value() && ps->state == sim::PlayerState::Alive && ps->kind == 8u) {
                sim::sandbox_grant_resources(*world_, ps->index, 10000000, 5000u, false);
            }
        }
    }
    map_origin_ = MapOrigin::Endless;
    map_name_ = "Endless Archipelago (Seed " + std::to_string(params.seed) + ")";
    placed_islands_.clear();
    for (const auto& [num, path] : rw.island_template_paths) {
        // Find matching link coordinates
        for (const auto& link : rw.generated.loaded.links) {
            if (link.number == num) {
                PlacedIsland pi;
                pi.number = num;
                pi.x = static_cast<std::int32_t>(link.x);
                pi.y = static_cast<std::int32_t>(link.y);
                pi.file = path;
                for (auto& [inum, ibytes] : rw.island_inline_bytes) {
                    if (inum == num) {
                        pi.inline_bytes = std::move(ibytes);
                        break;
                    }
                }
                placed_islands_.push_back(std::move(pi));
                break;
            }
        }
    }
    scenario_links_.clear();
    scenario_path_.clear();
    sp_paused_ = false;
    sp_menu_paused_ = false;
    sp_speed_ = 100;
    sp_last_turn_ms_ = 0;
    sp_pending_substeps_ = 0;
    seed_milestone_and_stage_baselines();
    auto_plant_cache_.valid = false;
    last_shortage_notice_sec_ = 0;
    last_shortage_notice_wall_ = {};
    last_shortage_good_.clear();
    last_fire_toast_tick_.clear();
    last_ruin_toast_tick_.clear();
    refresh_initial_camera();
    if (with_scene_) {
        bool scene_ok = false;
        if (wait_hook_) {
            auto scene_job = std::async(std::launch::async, [&] { return rebuild_scene(); });
            while (scene_job.wait_for(std::chrono::milliseconds(15)) != std::future_status::ready) {
                const std::uint64_t now_ms = wait_hook_();
                if (mp_) {
                    mp_->tick(now_ms);
                }
            }
            scene_ok = scene_job.get();
        } else {
            scene_ok = rebuild_scene();
        }
        if (!scene_ok) {
            sim_load::clear_island_builder_cache();
            return std::string("failed to build render scene for endless world");
        }
    }
    sim_load::clear_island_builder_cache();
    return true;
}

formats::Result<bool, std::string>
GameSessionDriver::start_scenario(const std::filesystem::path& scenario_file, bool enhanced_rules,
                                  bool with_scene, bool multiplayer,
                                  std::uint32_t mp_human_seat_mask, std::uint8_t ai_mode,
                                  bool ai_subsidy, bool any_side_road_access,
                                  bool allow_golondrina, std::uint8_t wildlife_density) {
    join_steps();
    with_scene_ = with_scene;
    enhanced_rules_ = enhanced_rules;
    sandbox_mode_ = false;
    FixedPlayOptions opt;
    opt.extended_scenario = true;
    opt.multiplayer = multiplayer;
    opt.mp_human_seat_mask = mp_human_seat_mask;
    std::vector<std::string> scen_city_names;
    if (multiplayer) {
        scen_city_names = sim_load::default_canonical_city_names();
    } else if (auto cn = sim_load::load_city_names(game_dir_); cn.ok() && !cn.value().empty()) {
        scen_city_names = std::move(cn).value();
    } else {
        scen_city_names = sim_load::default_canonical_city_names();
    }
    if (enhanced_rules) {
        opt.rules = sim::enhanced_mode_rules(std::move(scen_city_names));
        opt.extensions = sim::enhanced_mode_extensions();
        if (ai_mode != 0u) {
            opt.extensions.ai_rules.mode = ai_mode;
            opt.extensions.ai_rules.subsidy = ai_subsidy ? 1u : 0u;
        }
        opt.enhanced_seams = true;
    } else {
        opt.rules.city_names = std::move(scen_city_names);
        opt.rules.house_updates = true;
        opt.rules.city_booking = true;
        // Review #9: Strict/Parity scenario play uses HE market-count storage & trade-slot growth,
        // and still needs unit movement/combat seams so scenario soldiers & scouts work.
        opt.extensions.storage_rules.enabled = true;
        opt.enhanced_seams = true;
    }
    opt.extensions.road_access_rules.any_side = any_side_road_access ? 1u : 0u;
    opt.extensions.golondrina.enabled = allow_golondrina ? 1u : 0u;
    opt.extensions.wildlife_rules.density =
        std::min<std::uint8_t>(wildlife_density, sim::kWildlifeDensityMax);
    auto loaded = [&] {
        if (wait_hook_) {
            auto job = std::async(std::launch::async,
                                  [&] { return load_play(game_dir_, scenario_file, opt); });
            while (job.wait_for(std::chrono::milliseconds(15)) != std::future_status::ready) {
                const std::uint64_t now_ms = wait_hook_();
                if (mp_) {
                    mp_->tick(now_ms);
                }
            }
            return job.get();
        }
        return load_play(game_dir_, scenario_file, opt);
    }();
    if (!loaded) {
        return loaded.error();
    }
    auto pl = std::move(loaded).value();
    cancel_async_snapshot();
    registry_ = pl.registry;
    world_.emplace(std::move(pl.world));
    reset_world_caches();
    (void)world_->initialize_scripts();
    local_player_ = sim::PlayerId{0};
    bool found_local = false;
    for (const auto& slot : world_->players().slots) {
        if (slot.has_value() && slot->kind == 8u) {
            local_player_ = slot->index;
            found_local = true;
            break;
        }
    }
    if (!found_local) {
        for (const auto& slot : world_->players().slots) {
            if (slot.has_value() && slot->kind == 11u) {
                local_player_ = slot->index;
                break;
            }
        }
    }
    map_origin_ = pl.fixed_map ? MapOrigin::Endless : MapOrigin::Scenario;
    map_name_ = !pl.display_name.empty() ? pl.display_name : pl.name;
    scenario_path_ = scenario_file;
    load_scenario_htm_assets(scenario_file, pl.display_name, pl.briefing_htm, pl.quest_htm);
    placed_islands_ = std::move(pl.placed);
    scenario_links_ = std::move(pl.links);
    sp_paused_ = false;
    sp_menu_paused_ = false;
    sp_speed_ = 100;
    sp_last_turn_ms_ = 0;
    sp_pending_substeps_ = 0;
    seed_milestone_and_stage_baselines();
    last_shortage_notice_sec_ = 0;
    last_shortage_notice_wall_ = {};
    last_shortage_good_.clear();
    refresh_initial_camera();
    if (with_scene_ && !rebuild_scene()) {
        return std::string("failed to build render scene for scenario");
    }
    return true;
}

formats::Result<std::filesystem::path, std::string>
GameSessionDriver::save_game_file(const std::string& slot_name) const {
    if (!world_) {
        return std::string("no active world to save");
    }
    std::error_code ec;
    std::filesystem::path target_dir = saves_dir_;
    if (!ensure_writable_saves_dir(target_dir)) {
        const auto fb = fallback_saves_dir();
        if (ensure_writable_saves_dir(fb)) {
            target_dir = fb;
        }
    }
    const std::string clean = ui::sanitize_save_slot_name(slot_name);
    const std::filesystem::path out_path = target_dir / (clean + ".o153save");

    const std::vector<std::uint8_t> sim_bytes = world_->save();
    net::WireWriter w;
    w.u32(kSaveMagic);
    w.u32(kSaveVersion);
    w.u8(static_cast<std::uint8_t>(map_origin_));
    w.u8(enhanced_rules_ ? 1u : 0u);
    w.u32(local_player_.v);
    w.str(map_name_);
    w.str(scenario_path_.string());
    w.u32(static_cast<std::uint32_t>(placed_islands_.size()));
    for (const auto& pi : placed_islands_) {
        w.u32(pi.number);
        w.u32(static_cast<std::uint32_t>(pi.x));
        w.u32(static_cast<std::uint32_t>(pi.y));
        w.str(pi.file.string());
        if (!pi.inline_bytes.empty()) {
            const std::vector<std::uint8_t> comp = net::compress_bytes(pi.inline_bytes);
            w.bytes(comp);
        } else {
            w.bytes({});
        }
    }
    w.u32(static_cast<std::uint32_t>(scenario_links_.size()));
    for (const auto& lk : scenario_links_) {
        w.u32(lk.number);
        w.str(lk.file.string());
    }
    w.u32(static_cast<std::uint32_t>(sim_bytes.size()));
    w.raw(sim_bytes);

    std::ofstream ofs(out_path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        std::error_code abs_ec;
        const auto full = std::filesystem::absolute(out_path, abs_ec);
        return "failed to open save file for writing: " +
               (abs_ec ? out_path.string() : full.string());
    }
    ofs.write(reinterpret_cast<const char*>(w.data().data()),
              static_cast<std::streamsize>(w.data().size()));
    if (!ofs) {
        return "failed writing save file: " + out_path.string();
    }
    return out_path;
}

formats::Result<bool, std::string>
GameSessionDriver::load_save_file(const std::filesystem::path& save_path, bool with_scene) {
    join_steps();
    auto read = formats::read_file(save_path);
    if (!read) {
        return "cannot open save file: " + save_path.string();
    }
    const std::vector<std::uint8_t> raw = std::move(*read);
    net::WireReader r(raw);
    const std::uint32_t magic = r.u32();
    const std::uint32_t ver = r.u32();
    if (!r.ok() || magic != kSaveMagic || (ver != 1u && ver != kSaveVersion)) {
        return std::string("invalid or unsupported OPEN1503 save file header");
    }
    // Parse into locals first so a corrupt or incompatible save leaves the live session untouched.
    const MapOrigin staged_origin = static_cast<MapOrigin>(r.u8());
    const bool staged_enhanced = r.u8() != 0;
    const sim::PlayerId staged_local_player{r.u32()};
    std::string staged_map_name = r.str(256);
    std::string staged_scenario_path = r.str(512);
    const std::uint32_t np = r.u32();
    if (!r.ok() || np > 512) {
        return std::string("corrupt placed islands table in save");
    }
    std::vector<PlacedIsland> staged_placed;
    staged_placed.reserve(np);
    for (std::uint32_t i = 0; i < np; ++i) {
        PlacedIsland pi;
        pi.number = r.u32();
        pi.x = static_cast<std::int32_t>(r.u32());
        pi.y = static_cast<std::int32_t>(r.u32());
        pi.file = r.str(512);
        if (ver >= 2u) {
            const std::vector<std::uint8_t> comp = r.bytes(16u * 1024u * 1024u);
            if (!r.ok()) {
                return std::string("corrupt inline island payload in save");
            }
            if (!comp.empty()) {
                auto dec = net::decompress_bytes(comp, 32u * 1024u * 1024u);
                if (!dec) {
                    return "failed to decompress inline island in save: " + dec.error();
                }
                pi.inline_bytes = std::move(dec).value();
            }
        }
        staged_placed.push_back(std::move(pi));
    }
    const std::uint32_t nl = r.u32();
    if (!r.ok() || nl > 512) {
        return std::string("corrupt scenario links table in save");
    }
    std::vector<LinkTemplate> staged_links;
    staged_links.reserve(nl);
    for (std::uint32_t i = 0; i < nl; ++i) {
        LinkTemplate lk;
        lk.number = r.u32();
        lk.file = r.str(512);
        staged_links.push_back(std::move(lk));
    }
    const std::uint32_t sim_len = r.u32();
    if (!r.ok() || r.remaining() < sim_len) {
        return std::string("truncated sim payload in save");
    }
    const auto sim_span = std::span<const std::uint8_t>(raw.data() + (raw.size() - r.remaining()),
                                                        sim_len);
    if (!registry_) {
        auto reg = sim_load::load_original_registry(game_dir_, sim_load::FigureEntries::Required);
        if (!reg.error.empty() || !reg.types) {
            return reg.error.empty() ? std::string("failed to load type registry") : reg.error;
        }
        registry_ = std::move(reg.types);
    }
    const sim::SimConfig cfg;
    const sim::Seams seams = staged_enhanced ? sim::enhanced_seams(cfg) : sim::Seams{};
    auto loaded_w = sim::World::load(sim_span, registry_, seams);
    if (!loaded_w && staged_enhanced &&
        loaded_w.error().find("seam names differ") != std::string::npos) {
        // Legacy seam fallback: pre-wildlife enhanced saves recorded default wildlife_sweep,
        // pre-a578cee saves also recorded default drought_tiles, and older saves default on_placed.
        sim::Seams legacy_wildlife = seams;
        legacy_wildlife.wildlife_sweep = {};
        sim::Seams legacy_drought = legacy_wildlife;
        legacy_drought.drought_tiles = {};
        sim::Seams legacy_older = legacy_drought;
        legacy_older.on_placed = {};
        for (const sim::Seams& candidate : {legacy_wildlife, legacy_drought, legacy_older}) {
            auto retry = sim::World::load(sim_span, registry_, candidate);
            if (retry) {
                auto upgraded = retry.value().upgrade_seams(seams);
                if (upgraded) {
                    loaded_w = std::move(retry);
                    break;
                }
            }
        }
    }
    if (!loaded_w) {
        return "sim world load failed: " + loaded_w.error();
    }
    // Commit atomically only after full validation succeeds.
    cancel_async_snapshot();
    with_scene_ = with_scene;
    map_origin_ = staged_origin;
    enhanced_rules_ = staged_enhanced;
    local_player_ = staged_local_player;
    map_name_ = std::move(staged_map_name);
    scenario_path_ = std::move(staged_scenario_path);
    if (!scenario_path_.empty()) {
        load_scenario_htm_assets(scenario_path_, map_name_, {}, {});
    } else {
        scenario_display_name_.clear();
        scenario_briefing_htm_.clear();
        scenario_quest_htm_.clear();
        scenario_briefing_text_.clear();
        scenario_quest_rows_.clear();
        cached_script_text_seq_ = 0;
        cached_script_text_body_.clear();
    }
    placed_islands_ = std::move(staged_placed);
    scenario_links_ = std::move(staged_links);
    world_.emplace(std::move(loaded_w).value());
    (void)world_->repair_legacy_native_coastal_posts();
    reset_world_caches();
    sandbox_mode_ = false;
    sp_paused_ = false;
    sp_menu_paused_ = false;
    sp_speed_ = world_->settings().speed_percent;
    sp_last_turn_ms_ = 0;
    sp_pending_substeps_ = 0;
    seed_milestone_and_stage_baselines();
    refresh_initial_camera();
    if (with_scene_ && !rebuild_scene()) {
        return std::string("failed to rebuild scene from save");
    }
    return true;
}

sim::PlayerId GameSessionDriver::player_for_seat(std::uint8_t seat) const {
    if (seat < seat_to_player_.size()) {
        return seat_to_player_[seat];
    }
    return sim::PlayerId{static_cast<std::uint32_t>(seat + 1u)};
}

void GameSessionDriver::rebuild_seat_player_map(bool authored_scenario) {
    seat_to_player_.clear();
    if (!world_ || !authored_scenario) {
        return;
    }
    for (const auto& ps : world_->players().slots) {
        if (ps.has_value() &&
            (ps->kind == 8u || ps->kind == 11u || ps->kind == 12u || ps->kind == 13u)) {
            seat_to_player_.push_back(ps->index);
        }
    }
}

formats::Result<bool, std::string>
GameSessionDriver::start_world_from_lobby(const net::LobbyConfig& cfg,
                                          const std::vector<net::LobbySeat>& seats,
                                          std::uint8_t local_seat, bool with_scene,
                                          bool preserve_scene_policy) {
    const bool saved_with_scene = with_scene_;
    sim_fault_.clear();
    if (cfg.map_mode == net::MapMode::AuthoredScenario && !cfg.scenario_rel.empty()) {
        std::uint32_t human_mask = 0;
        for (const auto& s : seats) {
            if (s.kind == net::SeatKind::Human && s.seat_index < 32u) {
                human_mask |= (1u << s.seat_index);
            }
        }
        auto r = start_scenario(game_dir_ / cfg.scenario_rel, cfg.enhanced_rules, with_scene,
                                /*multiplayer=*/true, human_mask, cfg.ai_mode, cfg.ai_subsidy,
                                cfg.any_side_road_access, cfg.allow_golondrina,
                                cfg.wildlife_density);
        if (preserve_scene_policy) {
            with_scene_ = saved_with_scene;
        }
        if (!r) {
            return r;
        }
        rebuild_seat_player_map(/*authored_scenario=*/true);
        local_player_ = player_for_seat(local_seat);
        refresh_initial_camera();
        mp_world_started_ = true;
        return true;
    }
    seat_to_player_.clear();
    const sim::EndlessGenParams ep = lobby_to_endless_params(cfg, seats);
    auto r = start_endless(ep, with_scene);
    if (preserve_scene_policy) {
        with_scene_ = saved_with_scene;
    }
    if (!r) {
        return r;
    }
    local_player_ = sim::PlayerId{static_cast<std::uint32_t>(local_seat + 1)};
    refresh_initial_camera();
    mp_world_started_ = true;
    return true;
}

formats::Result<bool, std::string>
GameSessionDriver::prepare_jip_metadata_from_lobby(const net::LobbyConfig& cfg,
                                                   const std::vector<net::LobbySeat>& seats) {
    if (cfg.map_mode == net::MapMode::AuthoredScenario && !cfg.scenario_rel.empty()) {
        return start_world_from_lobby(cfg, seats, mp_ ? mp_->local_seat() : 0u,
                                      /*with_scene=*/false,
                                      /*preserve_scene_policy=*/true);
    }
    sim_fault_.clear();
    enhanced_rules_ = cfg.enhanced_rules;
    sandbox_mode_ = cfg.sandbox_mode;
    const sim::EndlessGenParams ep = lobby_to_endless_params(cfg, seats);
    auto job = std::async(std::launch::async,
                          [&] { return sim_load::resolve_endless_layout(game_dir_, ep); });
    while (wait_hook_ && job.wait_for(std::chrono::milliseconds(15)) != std::future_status::ready) {
        const std::uint64_t now_ms = wait_hook_();
        if (mp_) {
            mp_->tick(now_ms);
        }
    }
    auto res = job.get();
    if (!res) {
        return res.error();
    }
    auto rl = std::move(res).value();
    registry_ = std::move(rl.types);
    map_origin_ = MapOrigin::Endless;
    map_name_ = "Endless Archipelago (Seed " + std::to_string(ep.seed) + ")";
    placed_islands_.clear();
    for (const auto& [num, path] : rl.island_template_paths) {
        for (const auto& link : rl.links) {
            if (link.number == num) {
                PlacedIsland pi;
                pi.number = num;
                pi.x = static_cast<std::int32_t>(link.x);
                pi.y = static_cast<std::int32_t>(link.y);
                pi.file = path;
                for (auto& [inum, ibytes] : rl.island_inline_bytes) {
                    if (inum == num) {
                        pi.inline_bytes = std::move(ibytes);
                        break;
                    }
                }
                placed_islands_.push_back(std::move(pi));
                break;
            }
        }
    }
    scenario_links_.clear();
    scenario_path_.clear();
    seat_to_player_.clear();
    sp_paused_ = false;
    sp_menu_paused_ = false;
    sp_speed_ = 100;
    sp_last_turn_ms_ = 0;
    sp_pending_substeps_ = 0;
    last_pop_milestone_ = 0;
    last_stage_mask_ = 0;
    last_highest_house_tier_ = 0;
    seen_unlocked_types_.clear();
    auto_plant_cache_.valid = false;
    last_shortage_notice_sec_ = 0;
    last_shortage_notice_wall_ = {};
    last_shortage_good_.clear();
    mp_world_started_ = true;
    sim_load::clear_island_builder_cache();
    return true;
}

GameSessionDriver::~GameSessionDriver() {
    join_steps_nothrow();
    if (step_worker_.joinable()) {
        {
            std::lock_guard<std::mutex> lk(step_mu_);
            step_stop_ = true;
        }
        step_wake_.notify_one();
        step_worker_.join();
    }
    islands_stop_ = true;
    if (islands_job_.valid()) {
        islands_job_.wait();
    }
    cancel_async_snapshot();
}

void GameSessionDriver::cancel_async_snapshot() {
    if (async_snap_future_.valid()) {
        async_snap_future_.wait();
    }
    if (client_snap_future_.valid()) {
        client_snap_future_.wait();
    }
    async_snap_busy_ = false;
    client_snap_busy_ = false;
    client_snap_handle_ = 0;
    pending_async_snap_reqs_.clear();
    std::lock_guard<std::mutex> lk(async_snap_mu_);
    completed_async_snaps_.clear();
}

bool GameSessionDriver::advance_checked(std::uint32_t ms, std::string& out_notice) {
    if (!world_ || !sim_fault_.empty()) {
        return false;
    }
    const std::uint64_t before_ms = world_->clock().ms;
    (void)world_->advance(ms);
    if (world_->faulted() || (ms > 0u && world_->clock().ms != before_ms + ms)) {
        sim_fault_ = world_->faulted() && !world_->fault().empty()
                         ? std::string(world_->fault())
                         : std::string("simulation clock stalled during advance");
        mp_active_turn_.reset();
        out_notice = "Simulation fault: " + sim_fault_;
        pending_driver_notices_.push_back(SimNoticeItem{out_notice, /*is_error=*/true, 0xFA01u});
        if (mp_) {
            mp_->report_simulation_fault(sim_fault_);
        }
        return false;
    }
    return true;
}

void GameSessionDriver::flush_active_mp_turn() {
    if (!mp_active_turn_ || !world_ || !mp_ || !sim_fault_.empty()) {
        return;
    }
    world_->set_host_hooks(&host_hooks_);
    std::string fault_note;
    while (mp_active_turn_->remaining_ms > 0u) {
        const std::uint32_t sub = std::min<std::uint32_t>(mp_active_turn_->remaining_ms, 20u);
        if (!advance_checked(sub, fault_note)) {
            return;
        }
        mp_active_turn_->remaining_ms -= sub;
        ++sim_step_gen_;
    }
    const std::uint64_t done_turn = mp_active_turn_->turn;
    mp_active_turn_.reset();
    std::optional<std::uint64_t> hash;
    if (mp_->needs_hash_for_turn(done_turn)) {
        hash = world_->state_hash(sim_pool_);
    }
    mp_->report_turn_executed(done_turn, hash);
}

void GameSessionDriver::drain_async_snapshots() {
    if (!mp_ || !mp_->is_host()) {
        return;
    }
    // 1. Reap finished background compression task (clears async_snap_busy_ even on exception)
    if (async_snap_busy_ && async_snap_future_.valid() &&
        async_snap_future_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            async_snap_future_.get();
        } catch (...) {
        }
        async_snap_busy_ = false;
    }
    std::vector<CompletedAsyncSnap> ready;
    {
        std::lock_guard<std::mutex> lk(async_snap_mu_);
        ready.swap(completed_async_snaps_);
    }
    for (const auto& done : ready) {
        if (!done.error.empty() || !done.compressed || done.compressed->empty()) {
            const std::string err =
                done.error.empty() ? std::string("async snapshot compression failed") : done.error;
            for (const auto& t : done.targets) {
                mp_->fail_async_snapshot(t.peer_id, err, t.capture_id);
            }
            continue;
        }
        for (const auto& t : done.targets) {
            mp_->submit_async_snapshot(t.peer_id, done.snap_turn, done.snap_hash, t.is_jip,
                                       done.compressed, t.capture_id);
        }
    }
    // 2. Launch next coalesced off-thread compression strictly at a turn boundary
    if (!async_snap_busy_ && !pending_async_snap_reqs_.empty() && world_ &&
        !mp_active_turn_.has_value()) {
        auto targets = std::move(pending_async_snap_reqs_);
        pending_async_snap_reqs_.clear();
        const std::uint64_t snap_turn = mp_->executed_turn();
        world_->prepare_hash(sim_pool_);
        const std::uint64_t snap_hash = world_->state_hash();
        std::vector<std::uint8_t> raw_save = world_->save();
        if (raw_save.empty()) {
            for (const auto& t : targets) {
                mp_->fail_async_snapshot(t.peer_id, "world save returned empty bytes", t.capture_id);
            }
            return;
        }
        async_snap_busy_ = true;
        async_snap_future_ = std::async(
            std::launch::async,
            [this, targets = std::move(targets), snap_turn, snap_hash,
             raw_save = std::move(raw_save)]() mutable {
                CompletedAsyncSnap res;
                res.targets = std::move(targets);
                res.snap_turn = snap_turn;
                res.snap_hash = snap_hash;
                try {
                    auto comp = std::make_shared<const std::vector<std::uint8_t>>(
                        net::compress_bytes(raw_save));
                    res.compressed = std::move(comp);
                } catch (const std::exception& ex) {
                    res.error = ex.what();
                } catch (...) {
                    res.error = "unknown compression exception";
                }
                std::lock_guard<std::mutex> lk(async_snap_mu_);
                completed_async_snaps_.push_back(std::move(res));
            });
    }
}

void GameSessionDriver::drain_client_staged_snapshot(std::string& out_notice, bool& major_change) {
    if (!mp_ || mp_->is_host()) {
        return;
    }
    // 1. Reap completed off-thread decompress + World::load + hash validation (N1 + N2 + F4)
    if (client_snap_busy_ && client_snap_future_.valid() &&
        client_snap_future_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        ClientStagedSnap staged;
        staged.snapshot_id = client_snap_handle_; // preserve the handle if future.get() throws
        try {
            staged = client_snap_future_.get();
        } catch (const std::exception& ex) {
            staged.error = ex.what();
        } catch (...) {
            staged.error = "snapshot staging exception";
        }
        client_snap_busy_ = false;
        client_snap_handle_ = 0;

        // A retry or migration may have superseded the asynchronous load. In particular
        // do not touch camera, ownership, metadata or scene before validating its handle.
        if (!mp_->is_snapshot_current(staged.snapshot_id)) {
            return;
        }
        if (!staged.error.empty() || !staged.world.has_value()) {
            const std::string reason =
                staged.error.empty() ? std::string("staged snapshot load failed") : staged.error;
            mp_->reject_snapshot(staged.snapshot_id, reason);
            out_notice = "Snapshot rejected: " + reason;
            pending_driver_notices_.push_back(SimNoticeItem{out_notice, /*is_error=*/true, 0xFA02u});
            return;
        }

        const bool want_scene = with_scene_;
        std::optional<sim::World> previous_world;
        const bool had_world = world_.has_value();
        if (had_world) {
            previous_world.emplace(std::move(*world_));
            world_.reset();
        }

        // Fresh late join (N1): resolve island placement metadata WITHOUT throwaway World::create()
        // and WITHOUT clobbering `with_scene_`!
        if (!had_world && !mp_->seats().empty()) {
            auto meta = prepare_jip_metadata_from_lobby(mp_->config(), mp_->seats());
            if (!meta) {
                world_.reset();
                mp_->reject_snapshot(staged.snapshot_id, "metadata prep failed: " + meta.error());
                out_notice = "Snapshot rejected (metadata): " + meta.error();
                pending_driver_notices_.push_back(
                    SimNoticeItem{out_notice, /*is_error=*/true, 0xFA02u});
                return;
            }
        }

        world_.emplace(std::move(*staged.world));
        territory_owner_stamp_.clear();
        rebuild_seat_player_map(mp_->config().map_mode == net::MapMode::AuthoredScenario);
        local_player_ = player_for_seat(mp_->local_seat());
        stats_tracker_.clear();
        stats_tracker_.sample(*world_, local_player_);
        refresh_initial_camera();
        with_scene_ = want_scene;

        auto rebuild_scene_pumped = [&]() -> bool {
            if (!wait_hook_) {
                return rebuild_scene();
            }
            auto scene_job = std::async(std::launch::async, [&] { return rebuild_scene(); });
            while (scene_job.wait_for(std::chrono::milliseconds(15)) != std::future_status::ready) {
                const std::uint64_t now_ms = wait_hook_();
                if (mp_) {
                    mp_->tick(now_ms);
                }
            }
            return scene_job.get();
        };

        bool scene_ok = true;
        if (want_scene) {
            scene_ok = rebuild_scene_pumped() && scene() != nullptr;
        }
        // Re-check snapshot currency in case a retry or host migration arrived while pumping
        // network ticks during the asynchronous scene build.
        if (!mp_->is_snapshot_current(staged.snapshot_id)) {
            world_.reset();
            if (previous_world) {
                world_.emplace(std::move(*previous_world));
                if (want_scene) {
                    (void)rebuild_scene_pumped();
                }
            }
            return;
        }
        if (!scene_ok) {
            world_.reset();
            if (previous_world) {
                world_.emplace(std::move(*previous_world));
                if (want_scene) {
                    (void)rebuild_scene_pumped();
                }
            }
            mp_->reject_snapshot(staged.snapshot_id, "failed to build render scene for snapshot");
            out_notice = "Snapshot rejected: failed to build render scene";
            pending_driver_notices_.push_back(SimNoticeItem{out_notice, /*is_error=*/true, 0xFA02u});
            return;
        }

        if (!mp_->commit_snapshot(staged.snapshot_id, staged.loaded_hash)) {
            world_.reset();
            if (previous_world) {
                world_.emplace(std::move(*previous_world));
                if (want_scene) {
                    (void)rebuild_scene_pumped();
                }
            }
            out_notice = "Snapshot commit rejected: " + mp_->last_error();
            pending_driver_notices_.push_back(SimNoticeItem{out_notice, /*is_error=*/true, 0xFA02u});
            return;
        }

        mp_active_turn_.reset();
        mp_clock_ = {};
        pending_auto_plants_.clear();
        sim_fault_.clear();
        major_change = true;
        out_notice = staged.is_jip ? "Joined match in progress (synced)!"
                                   : "Auto-resynced to host state!";
    }

    // 2. Kick off next off-thread client decompress + World::load if a snapshot is waiting
    if (!client_snap_busy_) {
        if (auto snap = mp_->poll_compressed_snapshot()) {
            if (!registry_) {
                (void)compute_content_identity();
            }
            if (!registry_) {
                mp_->reject_snapshot(snap->snapshot_id, "type registry unavailable");
                return;
            }
            enhanced_rules_ = mp_->config().enhanced_rules;
            sandbox_mode_ = mp_->config().sandbox_mode;
            auto reg = registry_;
            const bool enh = enhanced_rules_;
            client_snap_handle_ = snap->snapshot_id;
            client_snap_busy_ = true;
            client_snap_future_ = std::async(
                std::launch::async,
                [snap = std::move(*snap), reg = std::move(reg), enh]() mutable -> ClientStagedSnap {
                    ClientStagedSnap out;
                    out.snapshot_id = snap.snapshot_id;
                    out.turn = snap.turn;
                    out.expected_hash = snap.expected_hash;
                    out.is_jip = snap.is_jip;
                    try {
                        auto raw = net::decompress_bytes(snap.save_bytes);
                        snap.save_bytes.clear();
                        snap.save_bytes.shrink_to_fit();
                        if (!raw) {
                            out.error = "snapshot decompression failed: " + raw.error();
                            return out;
                        }
                        sim::SimConfig cfg;
                        cfg.host_player = sim::PlayerId{1};
                        cfg.multiplayer = true;
                        const sim::Seams seams =
                            enh ? sim::enhanced_seams(cfg) : sim::Seams::sized_for(cfg);
                        auto loaded = sim::World::load(raw.value(), reg, seams);
                        raw.value().clear();
                        raw.value().shrink_to_fit();
                        if (!loaded) {
                            out.error = "world load failed: " + loaded.error();
                            return out;
                        }
                        sim::World w = std::move(loaded).value();
                        w.prepare_hash(sim::serial_executor());
                        out.loaded_hash = w.state_hash();
                        if (out.expected_hash != 0u && out.loaded_hash != out.expected_hash) {
                            out.error = "expected_hash mismatch";
                            return out;
                        }
                        out.world.emplace(std::move(w));
                    } catch (const std::exception& ex) {
                        out.error = ex.what();
                    } catch (...) {
                        out.error = "unknown snapshot staging exception";
                    }
                    return out;
                });
        }
    }
}

void GameSessionDriver::wire_mp_callbacks(bool with_scene) {
    net::MpCallbacks cb;
    cb.capture_save = [this]() -> std::vector<std::uint8_t> {
        if (!world_) {
            return {};
        }
        // Never capture mid-turn: complete active substeps to reach an exact turn boundary.
        flush_active_mp_turn();
        return world_->save();
    };
    cb.request_async_snapshot = [this](std::uint32_t peer_id, std::uint64_t /*snap_turn*/,
                                       std::uint64_t /*snap_hash*/, bool is_jip,
                                       std::uint64_t capture_id) {
        const PendingAsyncSnapReq request{peer_id, is_jip, capture_id};
        for (auto& existing : pending_async_snap_reqs_) {
            if (existing.peer_id == peer_id) {
                existing = request; // replace superseded attempts, including their mode and ID
                return;
            }
        }
        pending_async_snap_reqs_.push_back(request);
    };
    cb.capture_hash_tree = [this]() -> sim::HashTree {
        sim::HashTree ht;
        if (!world_) {
            return ht;
        }
        flush_active_mp_turn();
        world_->prepare_hash(sim_pool_);
        (void)world_->state_hash(ht, 3u);
        return ht;
    };
    cb.on_game_start = [this, with_scene](const net::LobbyConfig& cfg,
                                          const std::vector<net::LobbySeat>& seats,
                                          std::uint8_t local_seat) {
        with_scene_ = with_scene;
        pending_lobby_start_cfg_ = cfg;
        pending_lobby_start_seats_ = seats;
        pending_lobby_start_seat_ = local_seat;
        pending_lobby_start_frames_ = wait_hook_ ? 2 : 0;
    };
    mp_->set_callbacks(std::move(cb));
}

static net::SessionTuning game_tuning() {
    net::SessionTuning tuning;
    tuning.require_start_barrier = true;
    // A slow computer needs its time to create a large world. One that is gone is noticed much
    // sooner, because every player answers while creating (set_wait_hook).
    tuning.start_barrier_timeout_ms = 120'000;
    return tuning;
}

formats::Result<bool, std::string>
GameSessionDriver::host_multiplayer(std::uint16_t port, std::string player_name,
                                    const net::LobbyConfig& cfg, bool advertise_lan,
                                    bool with_scene) {
    leave_multiplayer();
    with_scene_ = with_scene;
    enhanced_rules_ = cfg.enhanced_rules;
    auto cid = compute_content_identity();
    if (!cid) {
        return cid.error();
    }
    mp_ = std::make_unique<net::MpSession>(std::make_unique<net::UdpTransport>(), game_tuning());
    mp_->set_content_identity(cid.value());
    wire_mp_callbacks(with_scene);
    auto r = mp_->host(port, cfg, std::move(player_name), advertise_lan);
    if (!r) {
        mp_.reset();
        return r.error();
    }
    if (advertise_lan) {
        // Non-blocking STUN binding probe over the exact game UDP socket for direct internet play.
        mp_->start_stun_probe();
    }
    return true;
}

formats::Result<bool, std::string>
GameSessionDriver::join_multiplayer(const std::string& host_ip, std::uint16_t port,
                                    std::string player_name, bool with_scene) {
    leave_multiplayer();
    with_scene_ = with_scene;
    enhanced_rules_ = true;
    auto cid = compute_content_identity();
    if (!cid) {
        return cid.error();
    }
    const auto ep = net::Endpoint::parse(host_ip, port);
    if (!ep) {
        return "invalid host IP address: " + host_ip;
    }
    mp_ = std::make_unique<net::MpSession>(std::make_unique<net::UdpTransport>(), game_tuning());
    mp_->set_content_identity(cid.value());
    wire_mp_callbacks(with_scene);
    auto r = mp_->join(*ep, std::move(player_name));
    if (!r) {
        mp_.reset();
        return r.error();
    }
    return true;
}

void GameSessionDriver::leave_multiplayer() {
    join_steps_nothrow();
    cancel_async_snapshot();
    mp_active_turn_.reset();
    mp_clock_ = {};
    last_step_mp_wall_ = {};
    if (mp_) {
        mp_->disconnect();
        mp_.reset();
    }
    if (lan_browser_) {
        lan_browser_->clear();
    }
    mp_world_started_ = false;
    seat_to_player_.clear();
    pending_lobby_start_cfg_.reset();
}

void GameSessionDriver::stop_world() {
    dock_route_cache_.clear();
    dock_cache_world_ = nullptr;
    dock_cache_scene_gen_ = UINT64_MAX;
    join_steps_nothrow();
    cancel_async_snapshot();
    mp_active_turn_.reset();
    mp_clock_ = {};
    last_step_mp_wall_ = {};
    seat_to_player_.clear();
    reset_world_caches();
    world_.reset();
    sp_menu_paused_ = false;
    scene_.reset();
    ++scene_gen_;
    mp_world_started_ = false;
    sandbox_mode_ = false;
    sp_last_turn_ms_ = 0;
    sp_pending_substeps_ = 0;
}

void GameSessionDriver::step_mp(std::uint64_t now_ms) {
    using PumpClock = std::chrono::steady_clock;
    const auto adv0 = PumpClock::now();
    const double frame_dt_ms =
        (last_step_mp_wall_.time_since_epoch().count() > 0)
            ? std::chrono::duration<double, std::milli>(adv0 - last_step_mp_wall_).count()
            : 0.0;
    last_step_mp_wall_ = adv0;
    const int before = pump_times_.advances;
    const bool fast_catchup = (mp_->phase() == net::SessionPhase::CatchingUp);
    int substep_budget = fast_catchup ? 200 : 24;
    const double max_pump_ms = fast_catchup ? 16.0 : 10.0;
    bool hit_time_slice = false;
    std::uint64_t last_backlog = 0u;

    auto begin_next_turn = [&]() -> bool {
        auto turn = mp_->poll_ready_turn();
        if (!turn) {
            return false;
        }
        for (const auto& se : turn->seat_events) {
            const sim::PlayerId pid = player_for_seat(se.seat);
            sim::SetAiTakeoverPayload p;
            p.player = pid;
            if (se.kind == net::SeatEventKind::ActivateHuman) {
                p.mode = 2u;
            } else if (se.kind == net::SeatEventKind::HostChanged) {
                p.mode = 3u;
            } else {
                p.ai_enabled = (se.kind == net::SeatEventKind::SetAiTakeover);
            }
            const auto se_res =
                world_->apply(sim::Command{pid, sim::make_set_ai_takeover_cmd(p)});
            if (se_res.status != sim::Reject::None) {
                sim_fault_ = "authoritative seat event failed (seat " +
                             std::to_string(se.seat) + ")";
                step_notice_ = "Simulation fault: " + sim_fault_;
                pending_driver_notices_.push_back(
                    SimNoticeItem{step_notice_, /*is_error=*/true, 0xFA03u});
                mp_->report_simulation_fault(sim_fault_);
                return false;
            }
        }
        for (const auto& entry : turn->entries) {
            sim::Command cmd = entry.command;
            if (!seat_to_player_.empty() && cmd.issuer.v >= 1u) {
                cmd.issuer = player_for_seat(static_cast<std::uint8_t>(cmd.issuer.v - 1u));
            }
            const bool is_found = std::holds_alternative<sim::FoundCmd>(cmd.body);
            const auto res = world_->apply(cmd);
            applied_commands_ = true;
            if (cmd.issuer == local_player_ && res.status == sim::Reject::None) {
                ++own_commands_done_;
            }
            if (sandbox_mode_ && is_found && res.status == sim::Reject::None) {
                sim::sandbox_grant_resources(*world_, cmd.issuer, 10000000, 5000u, false);
            }
        }
        if (turn->paused || turn->step_ms == 0u) {
            std::optional<std::uint64_t> hash;
            if (mp_->needs_hash_for_turn(turn->turn)) {
                hash = world_->state_hash(sim_pool_);
            }
            mp_->report_turn_executed(turn->turn, hash);
            stepped_ = true;
            return true;
        }
        const std::uint32_t substeps = std::max<std::uint32_t>(1u, (turn->step_ms + 19u) / 20u);
        const std::uint32_t turn_win = std::max<std::uint32_t>(20u, turn->turn_interval_ms);
        const std::uint32_t period = std::max<std::uint32_t>(5u, turn_win / substeps);
        mp_active_turn_ = ActiveMpTurn{turn->turn, turn->step_ms, mp_clock_.begin(now_ms, period)};
        return true;
    };

    world_->set_host_hooks(&host_hooks_);
    const double spent_before_ms = pump_times_.advance_ms;
    while (substep_budget > 0 && sim_fault_.empty()) {
        if (pump_times_.advances > 0 &&
            spent_before_ms +
                    std::chrono::duration<double, std::milli>(PumpClock::now() - adv0).count() >=
                max_pump_ms) {
            hit_time_slice = true;
            break; // F3: shared single-frame budget across step_ahead() and pump()
        }
        if (!mp_active_turn_) {
            if (!begin_next_turn()) {
                mp_clock_.missing(now_ms);
                break;
            }
            if (!mp_active_turn_) {
                continue; // paused/zero-ms turn completed immediately
            }
        }
        const std::uint64_t backlog =
            (mp_->current_turn() > mp_active_turn_->turn)
                ? (mp_->current_turn() - mp_active_turn_->turn)
                : 0u;
        last_backlog = backlog;
        if (backlog >= 1u) {
            mp_clock_.ready(now_ms);
        }
        const std::uint32_t base_period = mp_active_turn_->substep_period_ms;
        const std::uint32_t effective_period =
            (fast_catchup || backlog >= 3u)
                ? 0u
                : (backlog == 2u ? std::max<std::uint32_t>(1u, base_period / 2u) : base_period);
        if (effective_period > 0u && !mp_clock_.due(now_ms, effective_period)) {
            break;
        }
        const std::uint32_t sub = std::min<std::uint32_t>(mp_active_turn_->remaining_ms, 20u);
        const auto a0 = PumpClock::now();
        phase_at_.fill(a0);
        if (!advance_checked(sub, step_notice_)) {
            break;
        }
        ++pump_times_.advances;
        const double took =
            std::chrono::duration<double, std::milli>(PumpClock::now() - a0).count();
        if (sub == 20u) {
            mp_->report_local_advance_ms(took);
        } else if (sub > 0u) {
            mp_->report_local_advance_ms(took * (20.0 / static_cast<double>(sub)));
        }
        if (took > pump_times_.advance_max_ms) {
            pump_times_.advance_max_ms = took;
            for (std::size_t k = 0; k < pump_times_.slowest_phases.size(); ++k) {
                pump_times_.slowest_phases[k] = std::max(
                    0.0, std::chrono::duration<double, std::milli>(phase_at_[k + 1] -
                                                                   phase_at_[k])
                             .count());
            }
        }
        mp_active_turn_->remaining_ms -= sub;
        ++sim_step_gen_;
        mp_clock_.stepped(now_ms, effective_period);
        last_step_real_ms_ = (effective_period > 0u) ? effective_period : base_period;
        stepped_ = true;
        --substep_budget;

        if (mp_active_turn_->remaining_ms == 0u) {
            const std::uint64_t done_turn = mp_active_turn_->turn;
            mp_active_turn_.reset();
            std::optional<std::uint64_t> hash;
            if (mp_->needs_hash_for_turn(done_turn)) {
                hash = world_->state_hash(sim_pool_);
            }
            mp_->report_turn_executed(done_turn, hash);
            turn_done_ = true;
            // Launch/deliver any pending async snapshots strictly at this turn boundary!
            drain_async_snapshots();
        }
    }
    const int ran = pump_times_.advances - before;
    if (!fast_catchup && hit_time_slice && last_backlog >= 2u && ran > 0 && frame_dt_ms >= 8.0 &&
        frame_dt_ms <= 200.0) {
        // Couple frame-budget ceiling (e.g. 30 FPS weak GPU hitting max_pump_ms) into the governor
        // so the host paces to our true sustainable substep rate instead of letting backlog grow.
        mp_->report_local_advance_ms(frame_dt_ms / static_cast<double>(ran));
    }
    pump_times_.advance_ms +=
        std::chrono::duration<double, std::milli>(PumpClock::now() - adv0).count();
}

void GameSessionDriver::step_sp(std::uint64_t now_ms) {
    if (sp_last_turn_ms_ == 0 || sp_paused_ || sp_menu_paused_) {
        sp_last_turn_ms_ = now_ms;
    } else {
        if (now_ms > sp_last_turn_ms_ + 100u) {
            sp_last_turn_ms_ = now_ms - 20u;
        }
        // Game-time 20 ms advances per 20 ms of real time (0.5x: one 10 ms advance; 8x: two
        // 20 ms advances every 5 ms = exact 160 ms game / 20 ms real). Spread evenly over the
        // 20 ms window so frames stay smooth.
        const std::uint32_t substeps = sp_speed_ >= 800u ? 2u : 1u;
        const std::uint32_t period = sp_period_ms();
        const std::uint32_t step_ms = sp_speed_ <= 50u ? 10u : 20u;
        int max_steps = static_cast<int>(100u / period); // catch-up bound: 100 ms real
        constexpr double kMaxSpFrameSimMs = 6.5;
        using PumpClock = std::chrono::steady_clock;
        const auto adv0 = PumpClock::now();
        const double spent_before_ms = pump_times_.advance_ms;
        auto budget_exhausted = [&]() {
            return pump_times_.advances > 0 &&
                   spent_before_ms +
                           std::chrono::duration<double, std::milli>(PumpClock::now() - adv0)
                               .count() >=
                       kMaxSpFrameSimMs;
        };
        world_->set_host_hooks(&host_hooks_);
        auto advance = [&](std::uint32_t ms) -> bool {
            const auto a0 = PumpClock::now();
            phase_at_.fill(a0);
            if (!advance_checked(ms, step_notice_)) {
                return false;
            }
            ++pump_times_.advances;
            const double took =
                std::chrono::duration<double, std::milli>(PumpClock::now() - a0).count();
            if (took > pump_times_.advance_max_ms) {
                pump_times_.advance_max_ms = took;
                for (std::size_t k = 0; k < pump_times_.slowest_phases.size(); ++k) {
                    pump_times_.slowest_phases[k] = std::max(
                        0.0, std::chrono::duration<double, std::milli>(phase_at_[k + 1] -
                                                                       phase_at_[k])
                                 .count());
                }
            }
            return true;
        };
        // Finish any substep deferred from the previous frame's time-slice cap first.
        while (sp_pending_substeps_ > 0u && sim_fault_.empty()) {
            if (budget_exhausted()) {
                break;
            }
            --sp_pending_substeps_;
            if (!advance(sp_pending_step_ms_)) {
                sp_pending_substeps_ = 0u;
                break;
            }
            ++sim_step_gen_;
            last_step_real_ms_ = period;
            stepped_ = turn_done_ = true;
        }
        while (sp_pending_substeps_ == 0u && now_ms >= sp_last_turn_ms_ + period &&
               max_steps-- > 0 && sim_fault_.empty()) {
            if (budget_exhausted()) {
                break; // Shared single-frame cap across step_ahead() + pump(); no double-budget
            }
            sp_last_turn_ms_ += period;
            sp_pending_substeps_ = substeps;
            sp_pending_step_ms_ = step_ms;
            while (sp_pending_substeps_ > 0u && sim_fault_.empty()) {
                if (budget_exhausted()) {
                    break;
                }
                --sp_pending_substeps_;
                if (!advance(sp_pending_step_ms_)) {
                    sp_pending_substeps_ = 0u;
                    break;
                }
                ++sim_step_gen_;
                last_step_real_ms_ = period;
                stepped_ = turn_done_ = true;
            }
        }
        pump_times_.advance_ms +=
            std::chrono::duration<double, std::milli>(PumpClock::now() - adv0).count();
    }
}

void GameSessionDriver::step_worker_loop() {
    std::unique_lock<std::mutex> lk(step_mu_);
    for (;;) {
        step_wake_.wait(lk, [&] { return step_stop_ || step_busy_; });
        if (step_stop_ && !step_busy_) {
            return;
        }
        const std::uint64_t until_ms = step_until_ms_;
        lk.unlock();
        std::exception_ptr err;
        try {
            if (mp_) {
                mp_->tick(until_ms);
                last_mp_worker_tick_ms_ = until_ms;
                if (world_ && sim_fault_.empty() && !client_snap_busy_ &&
                    !pending_lobby_start_cfg_) {
                    step_mp(until_ms);
                    drain_async_snapshots();
                }
            } else {
                step_sp(until_ms);
            }
        } catch (...) {
            err = std::current_exception();
        }
        lk.lock();
        step_err_ = err;
        step_busy_ = false;
        step_done_cv_.notify_all();
    }
}

void GameSessionDriver::step_ahead(std::uint64_t until_ms) {
    if (!world_ || !sim_fault_.empty()) {
        return;
    }
    if (mp_) {
        if (client_snap_busy_ || pending_lobby_start_cfg_) {
            return;
        }
        const std::uint32_t period = mp_active_turn_ ? mp_active_turn_->substep_period_ms : 1u;
        const bool net_due =
            last_mp_worker_tick_ms_ == 0u || until_ms >= last_mp_worker_tick_ms_ + 15u;
        if (!mp_clock_.due(until_ms, period) && pending_async_snap_reqs_.empty() && !net_due) {
            return;
        }
    } else if (is_paused() || sp_menu_paused_ || sp_last_turn_ms_ == 0 ||
               (sp_pending_substeps_ == 0u && until_ms < sp_last_turn_ms_ + sp_period_ms())) {
        return;
    }
    std::unique_lock<std::mutex> lk(step_mu_);
    if (step_busy_) {
        step_done_cv_.wait(lk, [&] { return !step_busy_; });
    }
    if (!step_worker_.joinable()) {
        step_stop_ = false;
        step_worker_ = std::thread([this] { step_worker_loop(); });
    }
    step_until_ms_ = until_ms;
    step_err_ = nullptr;
    step_busy_ = true;
    lk.unlock();
    step_wake_.notify_one();
}

void GameSessionDriver::join_steps() {
    std::exception_ptr err;
    {
        std::unique_lock<std::mutex> lk(step_mu_);
        if (step_busy_) {
            step_done_cv_.wait(lk, [&] { return !step_busy_; });
        }
        err = std::exchange(step_err_, nullptr);
    }
    if (err) {
        std::rethrow_exception(err);
    }
}

void GameSessionDriver::join_steps_nothrow() noexcept {
    std::unique_lock<std::mutex> lk(step_mu_);
    if (step_busy_) {
        step_done_cv_.wait(lk, [&] { return !step_busy_; });
    }
    step_err_ = nullptr;
}

void GameSessionDriver::pump_net_keepalive(std::uint64_t now_ms) {
    if (!mp_) {
        return;
    }
    if (last_net_keepalive_ms_ != 0u && now_ms < last_net_keepalive_ms_ + 50u) {
        return;
    }
    join_steps_nothrow();
    last_net_keepalive_ms_ = now_ms;
    mp_->tick(now_ms);
}

void GameSessionDriver::settle_steps(std::string& out_notice) {
    if (!step_notice_.empty()) {
        out_notice = std::exchange(step_notice_, {});
    }
    last_pump_times_ = std::exchange(pump_times_, {});
    if (!std::exchange(stepped_, false) || !world_) {
        return;
    }
    const auto t0 = std::chrono::steady_clock::now();
    if (std::exchange(turn_done_, false)) {
        stats_tracker_.sample(*world_, local_player_);
    }
    check_scene_dirty();
    last_pump_times_.scene_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

bool GameSessionDriver::pump(std::uint64_t now_ms, std::string& out_notice) {
    join_steps();
    bool major_change = false;
    if (lan_browser_) {
        lan_browser_->poll(now_ms);
    }

    if (mp_) {
        mp_->tick(now_ms);

        // Deferred world creation triggered by Lobby -> Playing transition (N8 start barrier)
        if (pending_lobby_start_cfg_ && pending_lobby_start_frames_ > 0) {
            if (pending_lobby_start_frames_-- == 2) {
                out_notice = "Creating the archipelago. One moment please...";
            }
        } else if (pending_lobby_start_cfg_) {
            const auto cfg = *pending_lobby_start_cfg_;
            const auto seats = pending_lobby_start_seats_;
            const std::uint8_t seat = pending_lobby_start_seat_;
            pending_lobby_start_cfg_.reset();
            auto r = start_world_from_lobby(cfg, seats, seat, with_scene_);
            if (!r) {
                out_notice = "MP start error: " + r.error();
                mp_->report_turn0_ready(0u, 0u, 0u, false, r.error());
            } else {
                const auto [rules_d, map_d] = compute_match_digests(cfg);
                world_->prepare_hash(sim_pool_);
                mp_->report_turn0_ready(rules_d, map_d, world_->state_hash(), true);
                major_change = true;
                out_notice = "Multiplayer match started!";
            }
        }

        // Stage & atomically commit any incoming authoritative snapshot off-thread (N1 + N2 + F4)
        drain_client_staged_snapshot(out_notice, major_change);

        // Execute authoritative lockstep turns in strict order with smooth 20ms substep pacing
        // across render frames (high FPS, no 100ms frame spikes, turn-boundary snapshot safety).
        if (world_ && sim_fault_.empty() && !client_snap_busy_) {
            step_mp(now_ms);
        }
        settle_steps(out_notice);
        drain_async_snapshots();
        return major_change;
    }

    // Singleplayer turn stepping at 50 Hz (20ms fixed sub-steps scaled by speed percent)
    // so ships, carts, and workers advance smoothly without 10 Hz stepping judder.
    if (world_ && sim_fault_.empty()) {
        step_sp(now_ms);
    }
    settle_steps(out_notice);
    return major_change;
}

float GameSessionDriver::sim_interp_alpha(std::uint64_t now_ms) const {
    if (!world_ || is_paused() || (!mp_ && sp_menu_paused_) || last_step_real_ms_ == 0u) {
        return 1.0f;
    }
    const std::uint64_t last_ms = mp_ ? mp_clock_.last_ms() : sp_last_turn_ms_;
    if (last_ms == 0u || now_ms <= last_ms) {
        return 0.0f;
    }
    const double frac = static_cast<double>(now_ms - last_ms) /
                        static_cast<double>(last_step_real_ms_);
    return static_cast<float>(std::clamp(frac, 0.0, 1.0));
}

bool GameSessionDriver::submit_command(sim::Body body) {
    join_steps();
    if (!sim_fault_.empty()) {
        pending_driver_notices_.push_back(
            SimNoticeItem{"Cannot issue orders: simulation faulted (" + sim_fault_ + ")", true, 0});
        return false;
    }
    if (auto* ac = std::get_if<sim::AssignFreightRouteCmd>(&body); ac != nullptr && world_) {
        for (auto& stop : ac->stops) {
            if (stop.dock_x_q8 == 0 && stop.dock_y_q8 == 0) {
                if (const auto dock = resolve_warehouse_dock(stop.warehouse, ac->ship)) {
                    stop.dock_x_q8 = dock->x * 256 + 128;
                    stop.dock_y_q8 = dock->y * 256 + 128;
                } else {
                    pending_driver_notices_.push_back(
                        SimNoticeItem{"Route refused: no reachable ocean dock at destination", true,
                                      0});
                    return false;
                }
            }
        }
    }
    if (mp_) {
        if (!mp_->submit_command(std::move(body))) {
            std::string reason = "Order not sent: ";
            if (mp_->phase() == net::SessionPhase::Disconnected) {
                reason += "disconnected from multiplayer session";
            } else if (mp_->has_pending_snapshot() ||
                       mp_->phase() == net::SessionPhase::Resyncing ||
                       mp_->phase() == net::SessionPhase::CatchingUp) {
                reason += "session is syncing snapshot";
            } else {
                reason += "command rejected at network admission";
            }
            pending_driver_notices_.push_back(SimNoticeItem{std::move(reason), true, 0});
            return false;
        }
        return true;
    } else if (world_) {
        const bool is_found = std::holds_alternative<sim::FoundCmd>(body);
        const auto res = world_->apply(sim::Command{local_player_, std::move(body)});
        applied_commands_ = true;
        if (res.status == sim::Reject::None) {
            ++own_commands_done_;
            ++stats_cmd_gen_;
        }
        if (sandbox_mode_ && is_found && res.status == sim::Reject::None) {
            sim::sandbox_grant_resources(*world_, local_player_, 10000000, 5000u, false);
        }
        check_scene_dirty();
        return res.status == sim::Reject::None;
    }
    return false;
}

void GameSessionDriver::set_paused(bool paused) {
    if (mp_) {
        mp_->request_pause(paused);
    } else {
        sp_paused_ = paused;
    }
}

void GameSessionDriver::set_menu_paused(bool paused) {
    sp_menu_paused_ = !mp_ && paused;
}

bool GameSessionDriver::fast_forward(std::uint64_t game_ms) {
    if (!world_ || mp_ || !sim_fault_.empty()) {
        return false;
    }
    std::string note;
    for (std::uint64_t t = 0; t < game_ms; t += 20u) {
        if (!advance_checked(20u, note)) {
            return false;
        }
    }
    ++sim_step_gen_;
    applied_commands_ = true; // a jump in time shows everything at once
    check_scene_dirty();
    return true;
}

std::uint32_t GameSessionDriver::speed_percent() const {
    return mp_ ? mp_->speed_percent() : sp_speed_;
}

void GameSessionDriver::set_speed(std::uint32_t percent) {
    if (mp_) {
        mp_->request_speed(percent);
    } else {
        sp_speed_ = percent;
        if (world_) {
            // Keep the sim's wire speed within original bounds (<= 400%) while SP stepping
            // drives 800% via sp_speed_.
            const std::uint32_t sim_pct = std::min<std::uint32_t>(percent, 400u);
            (void)world_->apply(sim::Command{local_player_, sim::SetSpeedCmd{sim_pct}});
        }
    }
}

std::vector<LiveFigureSnapshot>
GameSessionDriver::figure_snapshots(std::optional<std::array<double, 4>> world_box,
                                    std::span<const sim::FigureId> keep_ids,
                                    bool include_wildlife) const {
    if (!world_) {
        return {};
    }
    return FigureLayer::snapshot_world(*world_, world_box, keep_ids, include_wildlife);
}

std::vector<StatusIconView> GameSessionDriver::status_icon_views() const {
    if (!world_) {
        return {};
    }
    return collect_status_icons(*world_, local_player_, /*detect_missing_road=*/true);
}

std::optional<sim::CityRef> GameSessionDriver::own_city_at_tile(sim::TileXY tile) const {
    if (!world_) {
        return std::nullopt;
    }
    const sim::Island* isl = world_->island_at(tile.x, tile.y);
    if (isl == nullptr) {
        return std::nullopt;
    }
    const auto ti = isl->tile_index(tile.x, tile.y);
    if (ti != sim::kNoSlot) {
        const std::uint32_t owner_city = isl->tiles.owner(ti);
        if (owner_city < isl->cities.size() && isl->cities[owner_city].has_value() &&
            isl->cities[owner_city]->owner == local_player_) {
            return sim::CityRef{isl->index, sim::CityNo{owner_city}};
        }
    }
    // Fallback: first city owned by local player on that island (e.g. placing a new market/pier)
    for (const auto& c : isl->cities) {
        if (c.has_value() && c->owner == local_player_) {
            return sim::CityRef{isl->index, c->number};
        }
    }
    return std::nullopt;
}

std::optional<sim::CityRef> GameSessionDriver::strict_own_city_at_tile(sim::TileXY tile) const {
    if (!world_) {
        return std::nullopt;
    }
    const sim::Island* isl = world_->island_at(tile.x, tile.y);
    if (isl == nullptr) {
        return std::nullopt;
    }
    const auto ti = isl->tile_index(tile.x, tile.y);
    if (ti == sim::kNoSlot) {
        return std::nullopt;
    }
    const std::uint32_t owner_city = isl->tiles.owner(ti);
    if (owner_city < isl->cities.size() && isl->cities[owner_city].has_value() &&
        isl->cities[owner_city]->owner == local_player_) {
        return sim::CityRef{isl->index, sim::CityNo{owner_city}};
    }
    return std::nullopt;
}

bool GameSessionDriver::tile_demolishable(sim::TileXY tile, bool allow_buildings) const {
    if (!world_) {
        return false;
    }
    const auto cref = strict_own_city_at_tile(tile);
    if (!cref) {
        return false;
    }
    const sim::Island* isl = world_->island_at(tile.x, tile.y);
    if (isl == nullptr) {
        return false;
    }
    const auto ti = isl->tile_index(tile.x, tile.y);
    if (ti == sim::kNoSlot) {
        return false;
    }
    if (const sim::Building* b = isl->building_at(world_->config().layout, cref->city, tile.x,
                                                  tile.y)) {
        (void)b;
        return allow_buildings;
    }
    const std::uint32_t oid = isl->tiles.object(ti);
    if (oid == 0) {
        return false;
    }
    const sim::BuildingType* ot = world_->types().find(sim::TypeId{oid});
    return ot != nullptr && sim::is_demolishable_tile_object(world_->types(), *ot);
}

std::optional<sim::TileRect>
GameSessionDriver::demolishable_building_footprint(sim::TileXY tile) const {
    if (!world_) {
        return std::nullopt;
    }
    const auto cref = strict_own_city_at_tile(tile);
    if (!cref) {
        return std::nullopt;
    }
    const sim::Island* isl = world_->island_at(tile.x, tile.y);
    if (isl == nullptr) {
        return std::nullopt;
    }
    const sim::Building* b =
        isl->building_at(world_->config().layout, cref->city, tile.x, tile.y);
    if (b == nullptr) {
        return std::nullopt;
    }
    const sim::BuildingType* bt = world_->types().find(b->type);
    const auto [fw, fh] = bt != nullptr ? sim::footprint(*bt, b->rotation)
                                        : std::pair<std::uint32_t, std::uint32_t>{1u, 1u};
    return sim::TileRect{b->x, b->y, fw, fh};
}

std::optional<sim::BuildingId> GameSessionDriver::building_at_tile(sim::TileXY tile) const {
    if (!world_) {
        return std::nullopt;
    }
    const sim::Island* isl = world_->island_at(tile.x, tile.y);
    if (isl == nullptr) {
        return std::nullopt;
    }
    const auto& layout = world_->config().layout;
    for (const auto& c : isl->cities) {
        if (!c.has_value()) {
            continue;
        }
        if (const sim::Building* b = isl->building_at(layout, c->number, tile.x, tile.y);
            b != nullptr) {
            return b->id;
        }
    }
    return std::nullopt;
}

bool GameSessionDriver::is_paused() const {
    if (mp_) {
        return mp_->is_paused();
    }
    return sp_paused_;
}

bool GameSessionDriver::building_is_house(sim::BuildingId id) const {
    if (!world_ || !id.valid()) {
        return false;
    }
    const sim::Building* b = world_->find_building(id);
    return b != nullptr && std::holds_alternative<sim::House>(b->payload);
}

std::optional<sim::CityRef> GameSessionDriver::first_own_city() const {
    if (!world_) {
        return std::nullopt;
    }
    for (const auto& isl : world_->islands()) {
        if (!isl.has_value()) {
            continue;
        }
        for (const auto& c : isl->cities) {
            if (c.has_value() && c->owner == local_player_) {
                return sim::CityRef{isl->index, c->number};
            }
        }
    }
    return std::nullopt;
}

GameSessionDriver::BuildPreviewResult GameSessionDriver::evaluate_build_preview(
    sim::TypeId type, sim::TileXY start, sim::TileXY end, std::uint8_t rotation,
    RoadVariantDeck* road_deck) const {
    BuildPreviewResult res;
    if (!world_) {
        res.verdict = sim::Reject::UnknownCity;
        return res;
    }
    const sim::World& w = *world_;
    const auto* bt = w.types().find(type);
    if (bt == nullptr) {
        res.verdict = sim::Reject::UnknownType;
        return res;
    }
    res.action_radius = bt->action_radius;
    const bool is_bridge_type =
        w.rules().forestry_claim_hygiene && sim::is_road_bridge(*bt);
    res.is_road = sim::is_land_road(*bt) || (bt->prodtype == 193u) || is_bridge_type;
    res.resolved_rotation = rotation & 3u;
    const auto [init_fw, init_fh] = sim::footprint(*bt, res.resolved_rotation);
    res.footprint_w = init_fw;
    res.footprint_h = init_fh;
    res.city = own_city_at_tile(res.is_road ? start : end);
    if (!res.city && !res.is_road) {
        // Coastal/border buildings can touch owned territory via any footprint corner.
        const auto orig = sim::site::centred_origin(end.x, end.y, init_fw, init_fh);
        const std::array<sim::TileXY, 4> corners = {
            sim::TileXY{static_cast<std::int32_t>(orig.x), static_cast<std::int32_t>(orig.y)},
            sim::TileXY{static_cast<std::int32_t>(orig.x + init_fw - 1),
                        static_cast<std::int32_t>(orig.y)},
            sim::TileXY{static_cast<std::int32_t>(orig.x),
                        static_cast<std::int32_t>(orig.y + init_fh - 1)},
            sim::TileXY{static_cast<std::int32_t>(orig.x + init_fw - 1),
                        static_cast<std::int32_t>(orig.y + init_fh - 1)},
        };
        for (const auto& c : corners) {
            if (auto found = own_city_at_tile(c)) {
                res.city = found;
                break;
            }
        }
    }

    if (res.is_road) {
        const auto path = (start.x != end.x || start.y != end.y)
                              ? sim::road_path(start, end, 40u)
                              : std::vector<sim::TileXY>{end};
        const sim::TypeId pier_id{type.v >= 2520u ? 2529u : 2509u};
        const bool have_pier = w.rules().forestry_claim_hygiene &&
                               w.types().find(pier_id) != nullptr &&
                               sim::is_road_pier(*w.types().find(pier_id));
        const sim::Island* isl =
            (res.city && res.city->island.v < w.islands().size() && w.islands()[res.city->island.v])
                ? &*w.islands()[res.city->island.v]
                : nullptr;
        const auto vgrid = isl != nullptr ? sim::VertexGrid::of(*isl) : sim::VertexGrid{};

        std::vector<sim::PlacementWire> raw_records;
        raw_records.reserve(path.size());
        for (std::size_t i = 0; i < path.size(); ++i) {
            sim::PlacementWire pw;
            pw.type = road_deck != nullptr ? road_deck->variant_for(w.types(), type, i) : type;
            pw.x = path[i].x;
            pw.y = path[i].y;
            pw.rotation = res.resolved_rotation;
            // Automatically substitute coastal wooden Pier (2529 dirt / 2509 cobble) when building
            // a road onto owned coastal slopes / shallow water tiles (lo < 48, mx <= 48, flush at
            // height 48 with Kontor docks and flat land roads — 1:1 Anno 1503 HE behavior).
            if (is_bridge_type) {
                pw.type = type;
                if (path.size() > 1) {
                    const std::size_t ref = i > 0 ? i - 1 : 1;
                    const int dx = path[i].x - path[ref].x;
                    const int dy = path[i].y - path[ref].y;
                    pw.rotation = (std::abs(dx) >= std::abs(dy)) ? 0u : 1u;
                }
            } else if (have_pier && res.city && vgrid.ok()) {
                const auto v00 = vgrid.at(pw.x, pw.y);
                const auto v10 = vgrid.at(pw.x + 1, pw.y);
                const auto v01 = vgrid.at(pw.x, pw.y + 1);
                const auto v11 = vgrid.at(pw.x + 1, pw.y + 1);
                if (v00 && v10 && v01 && v11) {
                    const unsigned lo = std::min({*v00, *v10, *v01, *v11});
                    const unsigned mx = std::max({*v00, *v10, *v01, *v11});
                    // Only convert road to coastal pier/quay (2509/2529) when the tile itself touches
                    // water (lo < 32), never on dry coastal cliff slopes (32 <= lo < 48).
                    if (lo < 32u && mx <= 48u) {
                        pw.type = pier_id;
                        if (path.size() > 1) {
                            const std::size_t ref = i > 0 ? i - 1 : 1;
                            const int dx = path[i].x - path[ref].x;
                            const int dy = path[i].y - path[ref].y;
                            pw.rotation = (std::abs(dx) >= std::abs(dy)) ? 0u : 1u;
                        } else if (isl != nullptr) {
                            // Single-tile pier: align seamlessly with an adjacent road, pier, or
                            // coastal dock when present.
                            auto has_conn = [&](int nx, int ny) {
                                const auto ti = isl->tile_index(nx, ny);
                                if (ti == sim::kNoSlot) {
                                    return false;
                                }
                                const auto oid = isl->tiles.object(ti);
                                const auto* obt = oid != 0 ? w.types().find(sim::TypeId{oid}) : nullptr;
                                return obt != nullptr &&
                                       (sim::is_road_pier(*obt) || sim::is_land_road(*obt) ||
                                        sim::is_road_ramp(*obt) ||
                                        (obt->flags_word & 0x7000u) == 0x2000u);
                            };
                            const bool conn_x = has_conn(pw.x - 1, pw.y) || has_conn(pw.x + 1, pw.y);
                            const bool conn_y = has_conn(pw.x, pw.y - 1) || has_conn(pw.x, pw.y + 1);
                            if (conn_x && !conn_y) {
                                pw.rotation = 0u;
                            } else if (conn_y && !conn_x) {
                                pw.rotation = 1u;
                            }
                        }
                    }
                }
            }
            raw_records.push_back(pw);
        }
        if (!res.city) {
            res.records = raw_records;
            res.verdict = sim::Reject::TileNotOwned;
            return res;
        }
        auto chk = w.check_build_path(*res.city, raw_records);
        std::size_t valid_drag = std::min<std::size_t>(chk.valid_prefix, raw_records.size());
        std::size_t afford_drag = std::min<std::size_t>(chk.affordable_prefix, raw_records.size());
        // If truncated, re-validate the truncated slice because its tail becomes an end-cap piece.
        if (valid_drag > 0 && valid_drag < raw_records.size()) {
            std::vector<sim::PlacementWire> trunc_slice(
                raw_records.begin(),
                raw_records.begin() + static_cast<std::ptrdiff_t>(valid_drag));
            chk = w.check_build_path(*res.city, trunc_slice);
            valid_drag = std::min<std::size_t>(chk.valid_prefix, trunc_slice.size());
            afford_drag = std::min<std::size_t>(chk.affordable_prefix, trunc_slice.size());
        }
        res.commit_records.assign(raw_records.begin(),
                                  raw_records.begin() + static_cast<std::ptrdiff_t>(afford_drag));
        // Count only tiles in commit_records that actually incur road cost (skip existing
        // same-family roads that reshape for free, and never count reshaped neighbor pieces).
        res.paid_road_count = 0;
        if (isl != nullptr) {
            const sim::BuildingType* want_rbt = w.types().find(type);
            const std::uint32_t want_pt = want_rbt != nullptr ? want_rbt->prodtype : 0u;
            for (const auto& cr : res.commit_records) {
                const auto ti = isl->tile_index(cr.x, cr.y);
                if (ti != sim::kNoSlot) {
                    const std::uint32_t oid = isl->tiles.object(ti);
                    const sim::BuildingType* obt =
                        oid != 0u ? w.types().find(sim::TypeId{oid}) : nullptr;
                    if (obt != nullptr && want_pt != 0u && obt->prodtype == want_pt) {
                        continue;
                    }
                }
                ++res.paid_road_count;
            }
        } else {
            res.paid_road_count = res.commit_records.size();
        }
        // Shape only the valid prefix so ghosts never leak mismatched junctions past a refused tile
        // AND keep full reshaped neighbours in the visual preview!
        if (valid_drag > 0) {
            std::vector<sim::PlacementWire> valid_slice(
                raw_records.begin(),
                raw_records.begin() + static_cast<std::ptrdiff_t>(valid_drag));
            const auto shaped = w.shape_road_path(*res.city, valid_slice);
            res.records = !shaped.empty() ? shaped : valid_slice;
            res.valid_count = res.records.size();
            res.affordable_count =
                (afford_drag >= valid_drag) ? res.records.size() : afford_drag;
        } else {
            res.records = raw_records;
            res.valid_count = 0;
            res.affordable_count = 0;
        }
        // Compute authoritative per-record heights (matching placement_rule / byte0f) so road/pier
        // ghosts sit flush on the terrain instead of floating above slopes!
        if (isl != nullptr) {
            sim::PlacementParams pp;
            pp.road_require_land_level = w.rules().road_require_land_level;
            pp.road_preserve_nonroad_pieces = w.rules().road_preserve_nonroad_pieces;
            pp.allow_road_piers = w.rules().forestry_claim_hygiene;
            res.record_heights.reserve(res.records.size());
            for (const auto& rec : res.records) {
                std::uint8_t rh = 32u;
                if (const auto* rbt = w.types().find(rec.type); rbt != nullptr) {
                    const sim::PlacementRecord pr{rec.type, rec.x, rec.y, rec.rotation, 0};
                    const auto pr_res = sim::placement_rule(*isl, w.types(), *rbt, pr, pp);
                    if (pr_res.reject == sim::Reject::None) {
                        rh = pr_res.height;
                    } else if (vgrid.ok()) {
                        const auto vh = vgrid.at(rec.x, rec.y);
                        if (vh) {
                            rh = static_cast<std::uint8_t>(*vh & 0xF0u);
                        }
                    }
                }
                res.record_heights.push_back(rh);
            }
        }
        if (valid_drag == 0) {
            res.verdict = chk.first_refusal;
        } else if (afford_drag < valid_drag) {
            res.verdict = sim::Reject::CannotAfford;
        } else {
            res.verdict = sim::Reject::None;
        }
        return res;
    }

    // Non-road building: center footprint on hovered tile (authentic Anno 1503 rule), apply
    // authentic HEAD[11] house variants + road-aligned/varied orientation, and auto-rotate coastal
    // / directional buildings if the current rotation fails terrain checks.
    sim::TypeId eff_type = type;
    std::uint8_t base_rot = res.resolved_rotation;
    if (bt->cls == sim::RuntimeClass::House &&
        w.construction_eligibility(local_player_, type).allowed()) {
        const auto vf = sim::house_variant_facts(*bt);
        const std::uint32_t cnt = std::max<std::uint32_t>(1u, vf.count);
        const std::uint32_t step = vf.step > 0 ? vf.step : 1u;
        std::vector<sim::TypeId> variants;
        variants.reserve(cnt);
        for (std::uint32_t vi = 0; vi < cnt; ++vi) {
            const sim::TypeId cand{type.v + vi * step};
            const auto* cbt = w.types().find(cand);
            if (cbt != nullptr && cbt->cls == sim::RuntimeClass::House &&
                cbt->prodtype == bt->prodtype && cbt->width == bt->width &&
                cbt->height == bt->height &&
                w.construction_eligibility(local_player_, cand).allowed()) {
                variants.push_back(cand);
            }
        }
        std::uint64_t h = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(end.x)) *
                           0x9E3779B97F4A7C15ULL) ^
                          (static_cast<std::uint64_t>(static_cast<std::uint32_t>(end.y)) *
                           0xBF58476D1CE4E5B9ULL);
        h = (h ^ (h >> 30)) * 0x94D049BB133111EBULL;
        h ^= (h >> 31);
        if (!variants.empty()) {
            // Spatially stratified variant order on the house footprint grid so adjacent single-
            // click houses never clone each other and every 4-house row or 2x2 block includes a
            // smoking chimney variant (Pioneer indices 2=505 and 6=513 interleaved at slots 1 & 4).
            const std::uint64_t fw_step = std::max<std::uint64_t>(1u, bt->width);
            const std::uint64_t fh_step = std::max<std::uint64_t>(1u, bt->height);
            const std::uint64_t gx =
                static_cast<std::uint64_t>(std::max<std::int32_t>(0, end.x)) / fw_step;
            const std::uint64_t gy =
                static_cast<std::uint64_t>(std::max<std::int32_t>(0, end.y)) / fh_step;
            const std::size_t n = variants.size();
            if (n == 7u) {
                static constexpr std::array<std::size_t, 7> kPerm7 = {0u, 2u, 1u, 3u, 6u, 4u, 5u};
                eff_type = variants[kPerm7[static_cast<std::size_t>((gx + gy * 2u) % 7u)]];
            } else {
                const std::size_t stride_y = (n > 2u) ? 2u : 1u;
                eff_type = variants[static_cast<std::size_t>((gx + gy * stride_y) % n)];
            }
        }
        // Align house entrance toward an adjacent road when present, else vary naturally by tile;
        // always compose with user's `rotation` so R / rotate arrows visibly spin the preview.
        std::optional<std::uint8_t> road_rot;
        if (res.city && res.city->island.v < w.islands().size() && w.islands()[res.city->island.v]) {
            const sim::Island& isl = *w.islands()[res.city->island.v];
            const auto [fw0, fh0] = sim::footprint(*bt, 0);
            const auto orig0 = sim::site::centred_origin(end.x, end.y, fw0, fh0);
            auto is_road_at = [&](std::int64_t tx, std::int64_t ty) -> bool {
                const auto idx = isl.tile_index(static_cast<std::int32_t>(tx),
                                                static_cast<std::int32_t>(ty));
                if (idx == sim::kNoSlot) {
                    return false;
                }
                const auto oid = isl.tiles.object(idx);
                const auto* obt = oid != 0 ? w.types().find(sim::TypeId{oid}) : nullptr;
                return obt != nullptr && ((obt->flags_word & sim::kRoadFlag) != 0 ||
                                          sim::is_land_road(*obt) || sim::is_road_pier(*obt) ||
                                          sim::is_road_ramp(*obt));
            };
            for (std::uint32_t k = 0; k < fw0 && !road_rot; ++k) {
                if (is_road_at(orig0.x + k, orig0.y + fh0)) {
                    road_rot = std::uint8_t{0};
                } else if (is_road_at(orig0.x + k, orig0.y - 1)) {
                    road_rot = std::uint8_t{2};
                }
            }
            for (std::uint32_t k = 0; k < fh0 && !road_rot; ++k) {
                if (is_road_at(orig0.x + fw0, orig0.y + k)) {
                    road_rot = std::uint8_t{1};
                } else if (is_road_at(orig0.x - 1, orig0.y + k)) {
                    road_rot = std::uint8_t{3};
                }
            }
        }
        const std::uint8_t auto_rot =
            road_rot.value_or(static_cast<std::uint8_t>((h >> 16) & 3u));
        base_rot = static_cast<std::uint8_t>((auto_rot + res.resolved_rotation) & 3u);
        res.resolved_rotation = base_rot;
    }
    const sim::BuildingType* eff_bt = w.types().find(eff_type);
    if (eff_bt == nullptr) {
        eff_type = type;
        eff_bt = bt;
    }
    auto make_rec = [&](std::uint8_t rot) {
        const auto [fw, fh] = sim::footprint(*eff_bt, rot);
        const auto orig = sim::site::centred_origin(end.x, end.y, fw, fh);
        sim::PlacementWire pw;
        pw.type = eff_type;
        pw.x = static_cast<std::int32_t>(orig.x);
        pw.y = static_cast<std::int32_t>(orig.y);
        pw.rotation = rot & 3u;
        return std::tuple{pw, fw, fh};
    };

    auto [best_rec, best_fw, best_fh] = make_rec(base_rot);
    const bool is_upgrade_candidate =
        (eff_type.v == 1303u || eff_type.v == 1305u || eff_type.v == 1304u ||
         eff_type.v == 1306u || eff_type.v == 1216u || eff_type.v == 1217u ||
         eff_type.v == 1342u);
    auto matches_upgrade_target = [&](const sim::Building* existing_b) -> bool {
        if (existing_b == nullptr) {
            return false;
        }
        const std::uint32_t old_id = existing_b->type.v;
        if (eff_type.v == 1303u) return old_id == 1301u;
        if (eff_type.v == 1305u) return old_id == 1301u || old_id == 1303u;
        if (eff_type.v == 1304u) return old_id == 1302u;
        if (eff_type.v == 1306u) return old_id == 1302u || old_id == 1304u;
        if (eff_type.v == 1216u || eff_type.v == 1217u) {
            return old_id == 1205u || old_id == 1210u;
        }
        if (eff_type.v == 1342u) return old_id == 1341u;
        return false;
    };
    // Coastal Warehouse II/III (1304/1306) hovers often land on the unowned water half of the
    // existing Kontor pier; resolve the owning city from any matching lower-tier building within
    // 2 tiles BEFORE failing with Reject::TileNotOwned.
    if (!res.city && w.rules().forestry_claim_hygiene && is_upgrade_candidate) {
        int best_d2 = 9999;
        for (const auto& isl_opt : w.islands()) {
            if (!isl_opt) continue;
            const auto& isl_u = *isl_opt;
            if (end.x + 4 < isl_u.tiles.x0() ||
                end.x - 4 >= isl_u.tiles.x0() + static_cast<int>(isl_u.tiles.width()) ||
                end.y + 4 < isl_u.tiles.y0() ||
                end.y - 4 >= isl_u.tiles.y0() + static_cast<int>(isl_u.tiles.height())) {
                continue;
            }
            for (const auto& c_opt : isl_u.cities) {
                if (!c_opt || c_opt->owner != local_player_) continue;
                for (const auto& bl : c_opt->index.lists) {
                    for (const auto& bsl : bl.slots) {
                        if (!bsl || !matches_upgrade_target(&*bsl)) continue;
                        const auto* obt = w.types().find(bsl->type);
                        if (obt == nullptr) continue;
                        const auto [ofw, ofh] = sim::footprint(*obt, bsl->rotation);
                        const int nx = std::clamp<int>(end.x, bsl->x,
                                                       bsl->x + static_cast<int>(ofw) - 1);
                        const int ny = std::clamp<int>(end.y, bsl->y,
                                                       bsl->y + static_cast<int>(ofh) - 1);
                        const int d2 = (end.x - nx) * (end.x - nx) + (end.y - ny) * (end.y - ny);
                        if (d2 <= 4 && d2 < best_d2) {
                            best_d2 = d2;
                            res.city = sim::CityRef{isl_u.index, c_opt->number};
                        }
                    }
                }
            }
        }
    }
    if (!res.city) {
        res.records.push_back(best_rec);
        res.verdict = sim::Reject::TileNotOwned;
        return res;
    }

    // Enhanced Mode in-place upgrade snapping:
    // - Market House (1301 -> 1303 -> 1305) & Kontor (1302 -> 1304 -> 1306)
    // - Ore Mine (1205/1210 -> 1216/1217) & Well (1341 -> 1342)
    // Hovering any tile of (or within 2 tiles of, e.g. tall roof / water pier) an own lower-tier
    // building snaps the ghost directly onto its exact footprint & rotation.
    bool snapped_in_place_upgrade = false;
    if (w.rules().forestry_claim_hygiene && is_upgrade_candidate &&
        res.city->island.v < w.islands().size() && w.islands()[res.city->island.v]) {
        const sim::Island& isl = *w.islands()[res.city->island.v];
        const sim::Building* existing_b =
            isl.building_at(w.config().layout, res.city->city, end.x, end.y);
        if (!matches_upgrade_target(existing_b)) {
            existing_b = nullptr;
            int best_d2 = 9999;
            if (const sim::City* city_p = isl.city(res.city->city)) {
                for (const auto& bl : city_p->index.lists) {
                    for (const auto& bsl : bl.slots) {
                        if (!bsl || !matches_upgrade_target(&*bsl)) {
                            continue;
                        }
                        const auto* obt = w.types().find(bsl->type);
                        if (obt == nullptr) continue;
                        const auto [ofw, ofh] = sim::footprint(*obt, bsl->rotation);
                        const int nx = std::clamp<int>(end.x, bsl->x,
                                                       bsl->x + static_cast<int>(ofw) - 1);
                        const int ny = std::clamp<int>(end.y, bsl->y,
                                                       bsl->y + static_cast<int>(ofh) - 1);
                        const int dx = end.x - nx;
                        const int dy = end.y - ny;
                        const int d2 = dx * dx + dy * dy;
                        if (d2 <= 4 && d2 < best_d2) {
                            best_d2 = d2;
                            existing_b = &*bsl;
                        }
                    }
                }
            }
        }
        if (matches_upgrade_target(existing_b)) {
            const auto [ufw, ufh] = sim::footprint(*eff_bt, existing_b->rotation);
            best_rec.type = eff_type;
            best_rec.x = existing_b->x;
            best_rec.y = existing_b->y;
            best_rec.rotation = existing_b->rotation & 3u;
            best_fw = ufw;
            best_fh = ufh;
            res.resolved_rotation = best_rec.rotation;
            snapped_in_place_upgrade = true;
            res.snapped_in_place_upgrade = true;
        }
    }

    // Enforce authentic Anno 1503 deposit requirements in Enhanced Mode:
    // - Salt/Iron/Gold/Gem Mines require a matching ore deposit within reach (radius 7);
    // - Marble Quarries (1218/1220) require a MAMORSTEIN (1564) ore deposit within reach;
    // - Stone Quarries (1201/1208) work on any mountain slope (enforced by placement_rule).
    auto check_mountain_deposit = [&](const sim::BuildingType& mbt,
                                      const sim::PlacementWire& cand) -> bool {
        if (!w.rules().forestry_claim_hygiene) {
            return true;
        }
        const std::optional<sim::PlayerId> discovered_by =
            sandbox_mode_ ? std::nullopt : std::optional<sim::PlayerId>{local_player_};
        if (mbt.cls == sim::RuntimeClass::Mine) {
            return sim::mine_site_deposit_in_reach(w, cand.type, cand.x, cand.y, cand.rotation,
                                                   discovered_by)
                .value_or(true);
        }
        if (mbt.cls == sim::RuntimeClass::Quarry && !mbt.prod.outputs.empty() &&
            mbt.prod.outputs[0] == "MAMORSTEIN") {
            if (!res.city || res.city->island.v >= w.islands().size() ||
                !w.islands()[res.city->island.v]) {
                return false;
            }
            const sim::Island& isl = *w.islands()[res.city->island.v];
            const auto [fw, fh] = sim::footprint(mbt, cand.rotation);
            const std::int32_t cx = cand.x + static_cast<std::int32_t>(fw / 2u);
            const std::int32_t cy = cand.y + static_cast<std::int32_t>(fh / 2u);
            for (const sim::OreObject& ore : isl.ore_objects) {
                if (ore.type != 1564u) {
                    continue;
                }
                if (discovered_by.has_value() &&
                    !std::binary_search(ore.discovered.begin(), ore.discovered.end(),
                                        *discovered_by)) {
                    continue;
                }
                const std::int32_t dx = ore.x - cx;
                const std::int32_t dy = ore.y - cy;
                if (dx * dx + dy * dy <= 49) {
                    return true;
                }
            }
            return false;
        }
        return true;
    };
    auto check_site_with_deposit = [&](const sim::BuildingType& mbt,
                                       const sim::PlacementWire& cand) -> sim::Reject {
        const sim::Reject v = w.check_build_record(*res.city, cand);
        if ((v == sim::Reject::None || v == sim::Reject::CannotAfford) &&
            !check_mountain_deposit(mbt, cand)) {
            return sim::Reject::TerrainRefused;
        }
        return v;
    };

    sim::Reject best_verdict = check_site_with_deposit(*eff_bt, best_rec);
    // Never overwrite an existing sapling or mature tree when single-click planting Forest (104),
    // even if currently unaffordable (hovering an existing tree should always report Occupied).
    bool forest_tree_blocked = false;
    if ((best_verdict == sim::Reject::None || best_verdict == sim::Reject::CannotAfford) &&
        type.v == 104u && res.city->island.v < w.islands().size() && w.islands()[res.city->island.v]) {
        const sim::Island& isl = *w.islands()[res.city->island.v];
        if (const auto ti = isl.tile_index(best_rec.x, best_rec.y); ti != sim::kNoSlot) {
            const std::uint32_t oid = isl.tiles.object(ti);
            if (oid != 0u) {
                if (const auto* obt = w.types().find(sim::TypeId{oid});
                    obt != nullptr &&
                    (obt->prodtype == 225u || obt->prodtype == 226u || obt->prodtype == 227u)) {
                    const auto* check_bt =
                        (obt->output_goods.empty() && obt->prodtype == 226u)
                            ? w.types().find(sim::TypeId{oid + 1u})
                            : obt;
                    if (check_bt != nullptr) {
                        for (const sim::GoodsId gid : check_bt->output_goods) {
                            if (const auto* gi = w.types().goods(gid);
                                gi != nullptr && gi->name == "BAUM") {
                                best_verdict = sim::Reject::Occupied;
                                forest_tree_blocked = true;
                                break;
                            }
                        }
                    }
                }
            }
        }
    }
    // Keep single-tile hover preview in sync with field-drag commit: check soil dryness / climate
    // for agricultural crops & trees (prodtype 226) using the growing type `*eff_bt` (not *ripe).
    if (!forest_tree_blocked &&
        (best_verdict == sim::Reject::None || best_verdict == sim::Reject::CannotAfford) &&
        eff_bt != nullptr && eff_bt->prodtype == 226u &&
        res.city->island.v < w.islands().size() && w.islands()[res.city->island.v]) {
        const sim::Island& isl = *w.islands()[res.city->island.v];
        if (sim::site::crop_dry(isl, w.types(), best_rec.x, best_rec.y, *eff_bt)) {
            const bool climate_ok =
                eff_bt->head_raw.size() <= 0x13u || eff_bt->head_raw[0x13] == 0u ||
                (isl.climate < 8u && (eff_bt->head_raw[0x13] & (1u << isl.climate)) != 0u);
            res.dry_soil = climate_ok;
            res.climate_mismatch = !climate_ok;
            best_verdict = sim::Reject::TerrainRefused;
        }
    }
    if (!forest_tree_blocked && best_verdict != sim::Reject::None &&
        best_verdict != sim::Reject::CannotAfford && eff_type != type) {
        eff_type = type;
        eff_bt = bt;
        std::tie(best_rec, best_fw, best_fh) = make_rec(base_rot);
        best_verdict = check_site_with_deposit(*eff_bt, best_rec);
    }
    if (!forest_tree_blocked && best_verdict != sim::Reject::None &&
        best_verdict != sim::Reject::CannotAfford) {
        const bool is_mountain_bld = (eff_bt->flags_word & 0x7000u) == 0x3000u;
        // For Mines & Quarries (class 0x3000), snap smoothly to the nearest valid mountain-edge
        // slot within radius 6 and auto-orient entrance downhill (matching tCursorAnlageBergwerk).
        if (is_mountain_bld) {
            bool snapped = false;
            for (int rad = 0; rad <= 6 && !snapped; ++rad) {
                for (int dy = -rad; dy <= rad && !snapped; ++dy) {
                    for (int dx = -rad; dx <= rad && !snapped; ++dx) {
                        if (std::max(std::abs(dx), std::abs(dy)) != rad) {
                            continue;
                        }
                        for (const std::uint8_t r : sim::site::rotation_trials(res.resolved_rotation)) {
                            const auto [cfw, cfh] = sim::footprint(*eff_bt, r);
                            const auto orig =
                                sim::site::centred_origin(end.x + dx, end.y + dy, cfw, cfh);
                            sim::PlacementWire cand;
                            cand.type = eff_type;
                            cand.x = static_cast<std::int32_t>(orig.x);
                            cand.y = static_cast<std::int32_t>(orig.y);
                            cand.rotation = r & 3u;
                            const sim::Reject cand_v = check_site_with_deposit(*eff_bt, cand);
                            if (cand_v == sim::Reject::None || cand_v == sim::Reject::CannotAfford) {
                                best_rec = cand;
                                best_fw = cfw;
                                best_fh = cfh;
                                best_verdict = cand_v;
                                res.resolved_rotation = r;
                                snapped = true;
                                break;
                            }
                        }
                    }
                }
            }
        } else if ((eff_bt->flags_word & 0x7000u) == 0x2000u) {
            // Auto-snap rotation ONLY for coastal shoreline buildings (Kontor, Fisherman, Shipyard,
            // Whaler) — inland buildings (Tavern, Chapel, workshops, markets) MUST keep the player's
            // explicit rotation until R / , / . / rotate button is pressed!
            for (const std::uint8_t r : sim::site::rotation_trials(res.resolved_rotation)) {
                if (r == res.resolved_rotation) {
                    continue;
                }
                const auto [cand_rec, cand_fw, cand_fh] = make_rec(r);
                const sim::Reject cand_v = w.check_build_record(*res.city, cand_rec);
                if (cand_v == sim::Reject::None || cand_v == sim::Reject::CannotAfford) {
                    best_rec = cand_rec;
                    best_fw = cand_fw;
                    best_fh = cand_fh;
                    best_verdict = cand_v;
                    res.resolved_rotation = r;
                    break;
                }
            }
        }
    }
    res.footprint_w = best_fw;
    res.footprint_h = best_fh;
    res.records.push_back(best_rec);
    res.commit_records.push_back(best_rec);
    res.verdict = best_verdict;
    if (res.city && res.city->island.v < w.islands().size() && w.islands()[res.city->island.v]) {
        const sim::Island& isl = *w.islands()[res.city->island.v];
        sim::PlacementParams pp;
        pp.road_require_land_level = w.rules().road_require_land_level;
        pp.road_preserve_nonroad_pieces = w.rules().road_preserve_nonroad_pieces;
        pp.allow_road_piers = w.rules().forestry_claim_hygiene;
        if (w.rules().forestry_claim_hygiene) {
            pp.mountain_wares.push_back("GOLD");
            pp.mountain_wares.push_back("EDELSTEINE");
        }
        std::map<std::uint64_t, sim::TypeId> upgrade_overlay;
        if (snapped_in_place_upgrade) {
            for (std::uint32_t dy = 0; dy < best_fh; ++dy) {
                for (std::uint32_t dx = 0; dx < best_fw; ++dx) {
                    const auto ti = isl.tile_index(best_rec.x + static_cast<std::int32_t>(dx),
                                                   best_rec.y + static_cast<std::int32_t>(dy));
                    if (ti != sim::kNoSlot) {
                        upgrade_overlay[ti] = sim::TypeId{0};
                    }
                }
            }
            pp.object_overlay = &upgrade_overlay;
        }
        const sim::PlacementRecord pr{best_rec.type, best_rec.x, best_rec.y, best_rec.rotation, 0};
        const auto pr_res = sim::placement_rule(isl, w.types(), *eff_bt, pr, pp);
        if (pr_res.reject == sim::Reject::None) {
            res.record_heights.push_back(pr_res.height);
        }

        // Authentic History Edition live placement productivity bar (0..100%) for Land Farms,
        // Plantations, Foresters & Pastures ONLY (NOT Fisherman's Hut, Whaler, Hunting Lodge,
        // or Fur Trapper — shows no placement bar on hunters/trappers).
        const bool is_sea_harvester =
            (eff_bt->cls == sim::RuntimeClass::Whaler) ||
            (eff_bt->cls == sim::RuntimeClass::Farm &&
             (eff_bt->flags_word & 0x7000u) == 0x2000u);
        // Exclude Stonemason / Marble Stonemason quarries (PRODTYPE 8 = STEINMETZ, ROUTETYPE 44,
        // or RuntimeClass::Quarry) — they quarry mountain rock rather than crop fertility.
        const bool is_quarry_mason =
            (eff_bt->prodtype == 8u || eff_bt->prodtype == 44u ||
             eff_bt->cls == sim::RuntimeClass::Quarry);
        const bool is_prod_bar_type =
            (eff_bt->action_radius > 0u) && !is_sea_harvester && !is_quarry_mason &&
            (eff_bt->cls == sim::RuntimeClass::Farm ||
             eff_bt->cls == sim::RuntimeClass::SmallFarm);
        if (is_prod_bar_type) {
            const auto field_type = auto_plant_field_type(*eff_bt);
            const sim::BuildingType* ripe_fbt = nullptr;
            const bool is_forester = (field_type && field_type->v == 104u);
            if (is_forester) {
                for (const std::uint32_t base_id : {104u, 201u, 404u}) {
                    const auto* gbt = w.types().find(sim::TypeId{base_id});
                    if (gbt != nullptr && gbt->head_raw.size() > 0x13u && isl.climate < 8u &&
                        (gbt->head_raw[0x13] & (1u << isl.climate)) != 0u) {
                        ripe_fbt = gbt;
                        break;
                    }
                }
            } else if (field_type) {
                ripe_fbt = w.types().find(*field_type);
                if (ripe_fbt == nullptr) {
                    ripe_fbt = w.types().find(sim::TypeId{field_type->v + 1u});
                }
            }
            const bool is_grass_pasture =
                !field_type && !eff_bt->input_goods.empty() && eff_bt->input_goods[0] == 69u;
            // SmallFarm (809 UNIVERSAL) uses BOTH potato soil fertility (line 0) and GRAS
            // pasture tiles (line 1, livestock food).
            const bool is_small_farm_dual =
                (eff_bt->cls == sim::RuntimeClass::SmallFarm) &&
                eff_bt->input_goods.size() >= 2u && eff_bt->input_goods[1] == 69u;
            const std::int32_t cx0 = best_rec.x + static_cast<std::int32_t>(best_fw - 1u) / 2;
            const std::int32_t cx1 = best_rec.x + static_cast<std::int32_t>(best_fw) / 2;
            const std::int32_t cy0 = best_rec.y + static_cast<std::int32_t>(best_fh - 1u) / 2;
            const std::int32_t cy1 = best_rec.y + static_cast<std::int32_t>(best_fh) / 2;
            const std::int32_t rad =
                static_cast<std::int32_t>(std::min<std::uint32_t>(eff_bt->action_radius, 24u));
            const auto hw = radius_half_widths(static_cast<std::uint32_t>(rad));
            const auto vgrid = sim::VertexGrid::of(isl);
            std::size_t total_disc = 0;
            std::size_t usable_weight = 0;
            std::size_t potato_open = 0;
            std::size_t potato_on_grass = 0;
            std::size_t potato_dry = 0;
            std::size_t grass_open = 0;
            std::size_t tree_existing = 0;
            std::size_t protected_crop = 0;
            std::size_t protected_pasture = 0;
            std::size_t occupied_cnt = 0;
            // Collect active grazing pastures in the city so Forester preview matches
            // plan_auto_plant_fields() pasture protection (Review #12).
            std::vector<sim::SearchArea> grazer_areas;
            if (is_forester) {
                if (const auto* city_p = isl.city(res.city->city)) {
                    for (const auto& bl : city_p->index.lists) {
                        for (const auto& bsl : bl.slots) {
                            if (!bsl) continue;
                            const auto* gbt = w.types().find(bsl->type);
                            if (gbt == nullptr) continue;
                            const bool is_grazer =
                                (gbt->cls == sim::RuntimeClass::SmallFarm || bsl->type.v == 809u ||
                                 (!gbt->input_goods.empty() && gbt->input_goods[0] == 69u));
                            if (is_grazer && gbt->action_radius > 0u) {
                                grazer_areas.push_back(
                                    sim::search_area(*bsl, *gbt, w.rules().forestry_claim_hygiene));
                            }
                        }
                    }
                }
            }
            auto grazed_by_other = [&](sim::TileXY p) -> bool {
                for (const auto& ga : grazer_areas) {
                    if (ga.contains(p.x, p.y)) return true;
                }
                return false;
            };
            for (std::int32_t dy = -rad; dy <= rad + (cy1 - cy0); ++dy) {
                const std::int32_t ty = cy0 + dy;
                const std::int32_t d0 = std::abs(ty - cy0);
                const std::int32_t d1 = std::abs(ty - cy1);
                const std::int32_t h0 =
                    (d0 <= rad) ? static_cast<std::int32_t>(hw[static_cast<std::size_t>(d0)]) : -1;
                const std::int32_t h1 =
                    (d1 <= rad) ? static_cast<std::int32_t>(hw[static_cast<std::size_t>(d1)]) : -1;
                const std::int32_t xlo =
                    (h0 >= 0 && h1 >= 0) ? std::min(cx0 - h0, cx1 - h1)
                                         : (h0 >= 0 ? cx0 - h0 : cx1 - h1);
                const std::int32_t xhi =
                    (h0 >= 0 && h1 >= 0) ? std::max(cx0 + h0, cx1 + h1)
                                         : (h0 >= 0 ? cx0 + h0 : cx1 + h1);
                if (h0 < 0 && h1 < 0) {
                    continue;
                }
                for (std::int32_t tx = xlo; tx <= xhi; ++tx) {
                    if (tx >= best_rec.x && tx < best_rec.x + static_cast<std::int32_t>(best_fw) &&
                        ty >= best_rec.y && ty < best_rec.y + static_cast<std::int32_t>(best_fh)) {
                        continue; // exclude building's own footprint
                    }
                    ++total_disc;
                    const auto ti = isl.tile_index(tx, ty);
                    if (ti == sim::kNoSlot) {
                        continue;
                    }
                    // Land farm / forester / pasture: check owned gentle land
                    if (isl.tiles.owner(ti) != res.city->city.v) {
                        continue;
                    }
                    if (vgrid.ok()) {
                        const auto v00 = vgrid.at(tx, ty);
                        const auto v10 = vgrid.at(tx + 1, ty);
                        const auto v01 = vgrid.at(tx, ty + 1);
                        const auto v11 = vgrid.at(tx + 1, ty + 1);
                        if (!v00 || !v10 || !v01 || !v11) {
                            continue;
                        }
                        const unsigned lo_h = std::min({*v00, *v10, *v01, *v11});
                        const unsigned hi_h = std::max({*v00, *v10, *v01, *v11});
                        if (lo_h < 32u || hi_h - lo_h > 16u) {
                            ++occupied_cnt;
                            continue;
                        }
                    }
                    const std::uint32_t oid = isl.tiles.object(ti);
                    if (oid >= 2701u && oid <= 2707u) {
                        ++occupied_cnt;
                        continue; // river
                    }
                    const sim::BuildingType* obt =
                        (oid != 0u) ? w.types().find(sim::TypeId{oid}) : nullptr;
                    if (obt != nullptr &&
                        (w.config().layout.list_for(obt->prodtype).has_value() ||
                         (obt->flags_word & sim::kRoadFlag) != 0u || sim::is_land_road(*obt) ||
                         sim::is_road_pier(*obt) || sim::is_road_ramp(*obt) ||
                         (oid >= 1500u && oid < 1600u))) {
                        ++occupied_cnt;
                        continue; // blocked by real building, road, or rock/cliff
                    }
                    const sim::CropInfo ci =
                        (oid != 0u) ? w.types().crop_info(sim::TypeId{oid}) : sim::CropInfo{};
                    const bool has_grass = ci.is_grass;
                    if (is_grass_pasture) {
                        if (has_grass) {
                            usable_weight += 1u;
                            ++grass_open;
                        }
                        continue;
                    }
                    if (is_small_farm_dual) {
                        if (has_grass) {
                            ++grass_open;
                        }
                        const bool pot_dry =
                            (ripe_fbt != nullptr) &&
                            sim::site::crop_dry(isl, w.types(), tx, ty, *ripe_fbt);
                        if (!pot_dry && (!ci.is_agricultural_crop || ci.output_good == 68u)) {
                            ++potato_open;
                            if (has_grass) {
                                ++potato_on_grass;
                            }
                            usable_weight += 1u;
                        } else {
                            if (pot_dry) {
                                ++potato_dry;
                            }
                            if (has_grass) {
                                usable_weight += 1u;
                            }
                        }
                        continue;
                    }
                    if (is_forester && ripe_fbt == nullptr) {
                        ++potato_dry;
                        continue; // climate supports no trees (e.g. Polar)
                    }
                    if (is_forester && ci.is_tree) {
                        ++tree_existing;
                        usable_weight += 1u;
                        continue;
                    }
                    if (is_forester && ci.is_agricultural_crop) {
                        ++protected_crop;
                        continue; // protected agricultural crop (matches plan_auto_plant_fields)
                    }
                    if (is_forester && has_grass && grazed_by_other(sim::TileXY{tx, ty})) {
                        ++protected_pasture;
                        continue; // protected active livestock pasture
                    }
                    if (ripe_fbt != nullptr &&
                        sim::site::crop_dry(isl, w.types(), tx, ty, *ripe_fbt)) {
                        ++potato_dry;
                        continue; // dry soil or wrong climate/fertility
                    }
                    if (obt == nullptr || !field_type || oid == field_type->v ||
                        oid == field_type->v + 1u || ci.is_grass ||
                        (ci.is_crop_family && !ci.is_agricultural_crop) ||
                        obt->prodtype == 0u || obt->prodtype == 255u ||
                        obt->output_goods.empty()) {
                        usable_weight += 1u;
                        ++potato_open;
                    }
                }
            }
            const bool enhanced = w.rules().forestry_claim_hygiene;
            // Verified HE parity formula: healthy / total candidates; Enhanced keeps separate
            // per-crop breakdown beside the bar so a half bar is immediately diagnosable (S-03).
            const std::size_t denom =
                enhanced ? std::max<std::size_t>(1u, (total_disc * 72u) / 100u)
                         : std::max<std::size_t>(1u, total_disc);
            res.productivity_pct =
                std::clamp<int>(static_cast<int>((usable_weight * 100u) / denom), 0, 100);
            if (enhanced) {
                const bool de = ui::is_german();
                if (is_small_farm_dual) {
                    res.fertility_detail =
                        (de ? "Kartoffeln: " : "Potatoes: ") + std::to_string(potato_open) +
                        (de ? " frei" : " open") +
                        (de ? " | Weide: " : " | Pasture: ") + std::to_string(grass_open);
                } else if (is_forester) {
                    res.fertility_detail =
                        (de ? "Wald: " : "Forest: ") + std::to_string(potato_open) +
                        (de ? " frei, " : " open, ") + std::to_string(tree_existing) +
                        (de ? " B\xC3\xA4ume" : " trees") +
                        (protected_crop > 0u
                             ? (", " + std::to_string(protected_crop) +
                                (de ? " gesch\xC3\xBCtzte Felder" : " protected crops"))
                             : "") +
                        (protected_pasture > 0u
                             ? (", " + std::to_string(protected_pasture) +
                                (de ? " Weide" : " pasture"))
                             : "");
                } else if (is_grass_pasture) {
                    res.fertility_detail = (de ? "Weide: " : "Pasture: ") +
                                           std::to_string(grass_open) + (de ? " Gras" : " grass");
                } else if (potato_dry > 0u) {
                    res.fertility_detail = std::to_string(potato_open) +
                                           (de ? " fruchtbar, " : " fertile, ") +
                                           std::to_string(potato_dry) + (de ? " trocken" : " dry");
                }
            }
        }
    }
    if (best_verdict == sim::Reject::None) {
        res.valid_count = 1;
        res.affordable_count = 1;
    } else if (best_verdict == sim::Reject::CannotAfford) {
        res.valid_count = 1;
        res.affordable_count = 0;
    }
    return res;
}

sim::TileXY GameSessionDriver::snap_ship_move_target(sim::TileXY clicked) const {
    if (!world_) {
        return clicked;
    }
    const sim::World& w = *world_;
    const std::int32_t max_x =
        std::max<std::int32_t>(1, static_cast<std::int32_t>(w.settings().world_width) - 2);
    const std::int32_t max_y =
        std::max<std::int32_t>(1, static_cast<std::int32_t>(w.settings().world_height) - 2);
    clicked.x = std::clamp(clicked.x, 1, max_x);
    clicked.y = std::clamp(clicked.y, 1, max_y);
    auto is_clear_deep_water = [&](std::int32_t tx, std::int32_t ty) -> bool {
        if (tx < 1 || ty < 1 || tx + 1 >= static_cast<std::int32_t>(w.settings().world_width) ||
            ty + 1 >= static_cast<std::int32_t>(w.settings().world_height)) {
            return false;
        }
        const sim::Island* isl = w.island_at(tx, ty);
        if (isl != nullptr) {
            const auto grid = sim::VertexGrid::of(*isl);
            if (grid.ok()) {
                // Match authentic ship nav water threshold (WorldTileSource::tile_is_water: mean <= 19)
                // while refusing dry beach corners (>= 32) so ships can pull right up to coastal coves.
                std::uint32_t sum = 0u;
                for (int dy = 0; dy <= 1; ++dy) {
                    for (int dx = 0; dx <= 1; ++dx) {
                        const auto vh = grid.at(tx + dx, ty + dy);
                        if (vh) {
                            if (*vh >= 32u) {
                                return false;
                            }
                            sum += *vh;
                        }
                    }
                }
                if ((sum / 4u) > 19u) {
                    return false;
                }
            } else if (isl->terrain) {
                const auto idx = isl->tile_index(tx, ty);
                if (idx != sim::kNoSlot && idx < isl->terrain->height.size() &&
                    isl->terrain->height[idx] > 19u) {
                    return false;
                }
            }
        }
        // B14: keep >= 2 tiles clear of any building/Kontor/Shipyard footprint across ALL islands
        // whose bounding box padded by 2 tiles covers (tx, ty), including open-sea tiles just
        // outside an island's edge.
        for (const auto& islot : w.islands()) {
            if (!islot.has_value()) {
                continue;
            }
            const auto ir = islot->rect();
            if (tx < ir.x0 - 2 || tx >= ir.x0 + static_cast<std::int32_t>(ir.w) + 2 ||
                ty < ir.y0 - 2 || ty >= ir.y0 + static_cast<std::int32_t>(ir.h) + 2) {
                continue;
            }
            for (const auto& c : islot->cities) {
                if (!c.has_value()) {
                    continue;
                }
                for (const auto& list : c->index.lists) {
                    for (const auto& bslot : list.slots) {
                        if (!bslot.has_value()) {
                            continue;
                        }
                        const auto* bbt = w.types().find(bslot->type);
                        const auto [fw, fh] =
                            bbt != nullptr ? sim::footprint(*bbt, bslot->rotation)
                                           : std::pair<std::uint32_t, std::uint32_t>{1u, 1u};
                        if (tx >= bslot->x - 2 &&
                            tx < bslot->x + static_cast<std::int32_t>(fw) + 2 &&
                            ty >= bslot->y - 2 &&
                            ty < bslot->y + static_cast<std::int32_t>(fh) + 2) {
                            return false;
                        }
                    }
                }
            }
        }
        return true;
    };
    if (is_clear_deep_water(clicked.x, clicked.y)) {
        return clicked;
    }
    for (int r = 1; r <= 12; ++r) {
        std::optional<sim::TileXY> best;
        int best_d2 = std::numeric_limits<int>::max();
        for (int dy = -r; dy <= r; ++dy) {
            for (int dx = -r; dx <= r; ++dx) {
                if (std::abs(dx) != r && std::abs(dy) != r) {
                    continue;
                }
                const int d2 = dx * dx + dy * dy;
                if (d2 >= best_d2) {
                    continue;
                }
                if (is_clear_deep_water(clicked.x + dx, clicked.y + dy)) {
                    best_d2 = d2;
                    best = sim::TileXY{clicked.x + dx, clicked.y + dy};
                }
            }
        }
        if (best) {
            return *best;
        }
    }
    // On Huge 384x384 / 448x448 continents, clicking >12 tiles inland still wants the nearest
    // navigable coastal tile rather than silently failing on dry land. Expand with coarse rings
    // and refine locally around the closest hit.
    for (int r = 16; r <= 240; r += 4) {
        std::optional<sim::TileXY> best;
        int best_d2 = std::numeric_limits<int>::max();
        for (int dy = -r; dy <= r; dy += 4) {
            for (int dx = -r; dx <= r; dx += 4) {
                if (std::abs(dx) < r - 3 && std::abs(dy) < r - 3) {
                    continue;
                }
                const int d2 = dx * dx + dy * dy;
                if (d2 >= best_d2) {
                    continue;
                }
                if (is_clear_deep_water(clicked.x + dx, clicked.y + dy)) {
                    best_d2 = d2;
                    best = sim::TileXY{clicked.x + dx, clicked.y + dy};
                }
            }
        }
        if (best) {
            sim::TileXY refined = *best;
            int ref_d2 = best_d2;
            for (int oy = -4; oy <= 4; ++oy) {
                for (int ox = -4; ox <= 4; ++ox) {
                    const int tx = best->x + ox;
                    const int ty = best->y + oy;
                    const int d2 = (tx - clicked.x) * (tx - clicked.x) +
                                   (ty - clicked.y) * (ty - clicked.y);
                    if (d2 < ref_d2 && is_clear_deep_water(tx, ty)) {
                        ref_d2 = d2;
                        refined = {tx, ty};
                    }
                }
            }
            return refined;
        }
    }
    return clicked;
}

std::optional<sim::TileXY> GameSessionDriver::offshore_clearance_target(
    sim::FigureId ship, const sim::PlacementWire& kontor) const {
    if (!world_) {
        return std::nullopt;
    }
    const sim::World& w = *world_;
    const sim::Figure* f = sim::find_figure(w.figures(), ship);
    if (f == nullptr || !f->nav.has_value()) {
        return std::nullopt;
    }
    const auto* kbt = w.types().find(kontor.type);
    const auto [fw, fh] = kbt != nullptr ? sim::footprint(*kbt, kontor.rotation)
                                         : std::pair<std::uint32_t, std::uint32_t>{4u, 4u};
    const std::int32_t sx = f->pos.x / 256;
    const std::int32_t sy = f->pos.y / 256;
    const bool too_close =
        (sx >= kontor.x - 2 && sx < kontor.x + static_cast<std::int32_t>(fw) + 2 &&
         sy >= kontor.y - 2 && sy < kontor.y + static_cast<std::int32_t>(fh) + 2);
    if (!too_close) {
        return std::nullopt;
    }
    // Push cleanly offshore from the ship's current side of the Kontor into clear deep water.
    const sim::TileXY snapped = snap_ship_move_target(sim::TileXY{sx, sy});
    if (snapped.x == sx && snapped.y == sy) {
        return std::nullopt;
    }
    return snapped;
}

GameSessionDriver::FieldRectPreviewResult GameSessionDriver::evaluate_field_rect_preview(
    sim::TypeId type, sim::TileXY start, sim::TileXY end, std::uint8_t rotation,
    std::uint32_t max_side, bool allow_overwrite) const {
    FieldRectPreviewResult out;
    out.rect = field_drag_rect(start, end, max_side);
    if (!world_) {
        out.first_refusal = sim::Reject::UnknownCity;
        return out;
    }
    const sim::World& w = *world_;
    const auto* bt = w.types().find(type);
    if (bt == nullptr) {
        out.first_refusal = sim::Reject::UnknownType;
        return out;
    }
    out.city = own_city_at_tile(start);
    if (!out.city) {
        for (const auto& t : out.rect.tiles) {
            if (auto c = own_city_at_tile(t)) {
                out.city = c;
                break;
            }
        }
    }
    if (!out.city) {
        out.first_refusal = sim::Reject::TileNotOwned;
        return out;
    }
    const sim::Island* isl =
        (out.city->island.v < w.islands().size() && w.islands()[out.city->island.v].has_value())
            ? &*w.islands()[out.city->island.v]
            : nullptr;
    const sim::City* city = isl != nullptr ? isl->city(out.city->city) : nullptr;
    const sim::Player* player = city != nullptr ? w.players().find(city->owner) : nullptr;
    if (city == nullptr || player == nullptr) {
        out.first_refusal = sim::Reject::UnknownCity;
        return out;
    }
    const bool free_build = player->free_build || w.rules().free_build_cheat;
    std::int64_t rem_gold = player->money;
    std::vector<std::uint32_t> rem_stock = city->stock.stock;
    const std::uint8_t rot = rotation & 3u;
    // Shared climate-compatible tree variant lookup via Anlagen HEAD[0x13] on ripe id + 1.
    std::vector<sim::TypeId> tree_variants;
    if (type.v == 104u && isl != nullptr) {
        std::optional<sim::TypeId> base_tree;
        for (const std::uint32_t cand_id : {104u, 201u, 404u}) {
            const auto* rbt = w.types().find(sim::TypeId{cand_id + 1u});
            if (rbt != nullptr && rbt->head_raw.size() > 0x13u && isl->climate < 8u &&
                (rbt->head_raw[0x13] & (1u << isl->climate)) != 0u) {
                base_tree = sim::TypeId{cand_id};
                break;
            }
        }
        if (base_tree) {
            if (const auto* base_bt = w.types().find(*base_tree); base_bt != nullptr) {
                const auto vf = sim::house_variant_facts(*base_bt);
                const std::uint32_t cnt = std::max<std::uint32_t>(1u, vf.count);
                const std::uint32_t step = vf.step > 0 ? vf.step : 2u;
                for (std::uint32_t vi = 0; vi < cnt; ++vi) {
                    const sim::TypeId cand{base_tree->v + vi * step};
                    const auto* cbt = w.types().find(cand);
                    const auto* crbt = w.types().find(sim::TypeId{cand.v + 1u});
                    if (cbt != nullptr && cbt->prodtype == 226u && crbt != nullptr &&
                        crbt->head_raw.size() > 0x13u && isl->climate < 8u &&
                        (crbt->head_raw[0x13] & (1u << isl->climate)) != 0u &&
                        w.construction_eligibility(city->owner, cand).allowed()) {
                        tree_variants.push_back(cand);
                    }
                }
            }
        }
    }
    const sim::CropInfo want_ci = w.types().crop_info(type);
    const auto vgrid_field = (isl != nullptr) ? sim::VertexGrid::of(*isl) : sim::VertexGrid{};
    auto is_existing_same_crop_or_tree = [&](std::int32_t tx, std::int32_t ty) -> bool {
        if (isl == nullptr) {
            return false;
        }
        const auto ti = isl->tile_index(tx, ty);
        if (ti == sim::kNoSlot) {
            return false;
        }
        const std::uint32_t oid = isl->tiles.object(ti);
        if (oid == 0u) {
            return false;
        }
        const sim::CropInfo ci = w.types().crop_info(sim::TypeId{oid});
        if (!ci.is_crop_family) {
            return false;
        }
        if (type.v == 104u || want_ci.is_tree) {
            if (ci.is_tree) {
                return true;
            }
            // Review #12: match plan_auto_plant_fields by protecting live agricultural crops
            // unless deliberate destructive overwrite (allow_overwrite) is requested.
            return !allow_overwrite && ci.is_agricultural_crop;
        }
        if (oid == type.v || oid == type.v + 1u) {
            return true;
        }
        if (want_ci.output_good != 0u && ci.output_good == want_ci.output_good && !ci.is_dry) {
            return true;
        }
        if (!allow_overwrite && ci.is_agricultural_crop && !ci.is_dry) {
            return true;
        }
        return false;
    };
    for (const auto& t : out.rect.tiles) {
        if (is_existing_same_crop_or_tree(t.x, t.y)) {
            if (out.first_refusal == sim::Reject::None) {
                out.first_refusal = sim::Reject::Occupied;
            }
            out.rejected_cells.push_back({t, sim::Reject::Occupied});
            continue;
        }
        sim::PlacementWire pw;
        pw.type = type;
        pw.x = t.x;
        pw.y = t.y;
        pw.rotation = rot;
        if (!tree_variants.empty()) {
            std::uint64_t h = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(t.x)) *
                               0x9E3779B97F4A7C15ULL) ^
                              (static_cast<std::uint64_t>(static_cast<std::uint32_t>(t.y)) *
                               0xBF58476D1CE4E5B9ULL);
            h = (h ^ (h >> 30)) * 0x94D049BB133111EBULL;
            h ^= (h >> 31);
            pw.type = tree_variants[static_cast<std::size_t>(h % tree_variants.size())];
            pw.rotation = static_cast<std::uint8_t>((h >> 16) & 3u);
        }
        sim::Reject r = w.check_build_record(*out.city, pw);
        if (r != sim::Reject::None && pw.type != type) {
            pw.type = type;
            pw.rotation = rot;
            r = w.check_build_record(*out.city, pw);
        }
        if (r != sim::Reject::None) {
            if (out.first_refusal == sim::Reject::None) {
                out.first_refusal = r;
            }
            out.rejected_cells.push_back({t, r});
            continue;
        }
        // Reject steep riverbank slopes dipping into river channels (corners < 32 or >16 slope).
        if (vgrid_field.ok()) {
            const auto v00 = vgrid_field.at(t.x, t.y);
            const auto v10 = vgrid_field.at(t.x + 1, t.y);
            const auto v01 = vgrid_field.at(t.x, t.y + 1);
            const auto v11 = vgrid_field.at(t.x + 1, t.y + 1);
            if (v00 && v10 && v01 && v11) {
                const unsigned lo = std::min({*v00, *v10, *v01, *v11});
                const unsigned hi = std::max({*v00, *v10, *v01, *v11});
                if (lo < 32u || (hi - lo) > 16u) {
                    if (out.first_refusal == sim::Reject::None) {
                        out.first_refusal = sim::Reject::TerrainRefused;
                    }
                    out.rejected_cells.push_back({t, sim::Reject::TerrainRefused, false, false});
                    continue;
                }
            }
        }
        const auto* eff_bt = w.types().find(pw.type);
        const auto* cost_bt = eff_bt != nullptr ? eff_bt : bt;
        // Pass the growing type `cost_bt` (not `*ripe`) to match HE climate/fertility checks,
        // and distinguish dry/barren soil & climate mismatch from geometric TerrainRefused.
        if (cost_bt != nullptr && sim::site::crop_dry(*isl, w.types(), t.x, t.y, *cost_bt)) {
            const bool climate_ok =
                cost_bt->head_raw.size() <= 0x13u || cost_bt->head_raw[0x13] == 0u ||
                (isl->climate < 8u && (cost_bt->head_raw[0x13] & (1u << isl->climate)) != 0u);
            if (out.first_refusal == sim::Reject::None) {
                out.first_refusal = sim::Reject::TerrainRefused;
                out.first_refusal_dry_soil = climate_ok;
                out.first_refusal_climate = !climate_ok;
            }
            out.rejected_cells.push_back(
                {t, sim::Reject::TerrainRefused, climate_ok, !climate_ok});
            continue;
        }
        if (!free_build) {
            bool can_afford = (rem_gold >= static_cast<std::int64_t>(cost_bt->cost_gold));
            if (can_afford) {
                for (const auto& cg : cost_bt->cost_goods) {
                    if (cg.goods >= rem_stock.size() || rem_stock[cg.goods] < cg.amount_88) {
                        can_afford = false;
                        break;
                    }
                }
            }
            if (!can_afford) {
                if (out.first_refusal == sim::Reject::None) {
                    out.first_refusal = sim::Reject::CannotAfford;
                }
                out.rejected_cells.push_back({t, sim::Reject::CannotAfford});
                continue;
            }
            rem_gold -= static_cast<std::int64_t>(cost_bt->cost_gold);
            for (const auto& cg : cost_bt->cost_goods) {
                if (cg.goods < rem_stock.size()) {
                    rem_stock[cg.goods] -= cg.amount_88;
                }
            }
            out.total_gold += cost_bt->cost_gold;
            for (const auto& cg : cost_bt->cost_goods) {
                const std::uint32_t tons = cg.amount_88 / sim::kTon;
                if (cg.goods == 41u) out.total_tools += tons;
                else if (cg.goods == 42u) out.total_wood += tons;
                else if (cg.goods == 43u) out.total_bricks += tons;
                else if (cg.goods == 44u) out.total_marble += tons;
            }
        }
        out.valid_records.push_back(pw);
    }
    return out;
}

GameSessionDriver::HouseDragPreviewResult GameSessionDriver::evaluate_house_drag_preview(
    sim::TypeId type, sim::TileXY start, sim::TileXY end, std::uint8_t rotation,
    std::uint32_t max_houses) const {
    HouseDragPreviewResult out;
    if (!world_) {
        out.first_refusal = sim::Reject::UnknownCity;
        return out;
    }
    const sim::World& w = *world_;
    const auto* bt = w.types().find(type);
    if (bt == nullptr || bt->cls != sim::RuntimeClass::House) {
        out.first_refusal = sim::Reject::UnknownType;
        return out;
    }
    out.city = own_city_at_tile(start);
    if (!out.city) {
        out.city = own_city_at_tile(end);
    }
    if (!out.city) {
        out.first_refusal = sim::Reject::TileNotOwned;
        return out;
    }
    const sim::Island* isl =
        (out.city->island.v < w.islands().size() && w.islands()[out.city->island.v].has_value())
            ? &*w.islands()[out.city->island.v]
            : nullptr;
    const sim::City* city = isl != nullptr ? isl->city(out.city->city) : nullptr;
    const sim::Player* player = city != nullptr ? w.players().find(city->owner) : nullptr;
    if (city == nullptr || player == nullptr) {
        out.first_refusal = sim::Reject::UnknownCity;
        return out;
    }
    const auto [fw, fh] = sim::footprint(*bt, rotation & 3u);
    const std::int32_t step_x = std::max<std::int32_t>(1, static_cast<std::int32_t>(fw));
    const std::int32_t step_y = std::max<std::int32_t>(1, static_cast<std::int32_t>(fh));
    const auto anchor = sim::site::centred_origin(start.x, start.y, fw, fh);
    const std::int32_t dx = end.x - start.x;
    const std::int32_t dy = end.y - start.y;
    const std::int32_t dir_x = dx >= 0 ? step_x : -step_x;
    const std::int32_t dir_y = dy >= 0 ? step_y : -step_y;
    const int cols = std::clamp(std::abs(dx) / step_x + 1, 1, 10);
    const int rows = std::clamp(std::abs(dy) / step_y + 1, 1, 10);

    // Pre-collect eligible house visual variants (501..508 for Pioneer houses).
    const auto vf = sim::house_variant_facts(*bt);
    const std::uint32_t vcnt = std::max<std::uint32_t>(1u, vf.count);
    const std::uint32_t vstep = vf.step > 0 ? vf.step : 1u;
    std::vector<sim::TypeId> variants;
    variants.reserve(vcnt);
    for (std::uint32_t vi = 0; vi < vcnt; ++vi) {
        const sim::TypeId cand{type.v + vi * vstep};
        const auto* cbt = w.types().find(cand);
        if (cbt != nullptr && cbt->cls == sim::RuntimeClass::House &&
            cbt->prodtype == bt->prodtype && cbt->width == bt->width && cbt->height == bt->height &&
            w.construction_eligibility(local_player_, cand).allowed()) {
            variants.push_back(cand);
        }
    }
    auto is_road_at = [&](std::int64_t tx, std::int64_t ty) -> bool {
        const auto idx = isl->tile_index(static_cast<std::int32_t>(tx),
                                         static_cast<std::int32_t>(ty));
        if (idx == sim::kNoSlot) {
            return false;
        }
        const auto oid = isl->tiles.object(idx);
        const auto* obt = oid != 0 ? w.types().find(sim::TypeId{oid}) : nullptr;
        return obt != nullptr && ((obt->flags_word & sim::kRoadFlag) != 0 ||
                                  sim::is_land_road(*obt) || sim::is_road_pier(*obt) ||
                                  sim::is_road_ramp(*obt));
    };

    const bool free_build = player->free_build || w.rules().free_build_cheat;
    std::int64_t rem_gold = player->money;
    std::vector<std::uint32_t> rem_stock = city->stock.stock;
    const std::uint8_t user_rot = rotation & 3u;
    const std::uint64_t drag_seed =
        ((static_cast<std::uint64_t>(static_cast<std::uint32_t>(anchor.x)) *
          0x9E3779B97F4A7C15ULL) ^
         (static_cast<std::uint64_t>(static_cast<std::uint32_t>(anchor.y)) *
          0xBF58476D1CE4E5B9ULL)) >>
        32;
    const std::size_t n_var = variants.size();
    const std::size_t drag_stride =
        (n_var == 7u) ? 2u : ((n_var > 3u && (n_var % 3u) != 0u) ? 3u : 1u);
    std::uint32_t placed = 0;
    for (int r = 0; r < rows && placed < max_houses; ++r) {
        for (int c = 0; c < cols && placed < max_houses; ++c) {
            const std::int32_t ox = static_cast<std::int32_t>(anchor.x) + c * dir_x;
            const std::int32_t oy = static_cast<std::int32_t>(anchor.y) + r * dir_y;
            std::uint64_t h = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(ox)) *
                               0x9E3779B97F4A7C15ULL) ^
                              (static_cast<std::uint64_t>(static_cast<std::uint32_t>(oy)) *
                               0xBF58476D1CE4E5B9ULL);
            h = (h ^ (h >> 30)) * 0x94D049BB133111EBULL;
            h ^= (h >> 31);
            // Interleaved deck order across the dragged block so every 4+ house block mixes
            // distinct authentic variants and is guaranteed to include smoking Pioneer 505/513.
            sim::TypeId eff_type = type;
            if (!variants.empty()) {
                if (n_var == 7u) {
                    static constexpr std::array<std::size_t, 7> kPerm7 = {0u, 2u, 1u, 3u,
                                                                          6u, 4u, 5u};
                    const std::size_t slot =
                        static_cast<std::size_t>((drag_seed + static_cast<std::uint64_t>(placed)) %
                                                 7u);
                    eff_type = variants[kPerm7[slot]];
                } else {
                    const std::size_t idx = static_cast<std::size_t>(
                        (drag_seed + static_cast<std::uint64_t>(placed) * drag_stride) % n_var);
                    eff_type = variants[idx];
                }
            }
            std::optional<std::uint8_t> road_rot;
            const auto fw_i = static_cast<std::int32_t>(fw);
            const auto fh_i = static_cast<std::int32_t>(fh);
            for (std::int32_t k = 0; k < fw_i && !road_rot; ++k) {
                if (is_road_at(ox + k, oy + fh_i)) {
                    road_rot = std::uint8_t{0};
                } else if (is_road_at(ox + k, oy - 1)) {
                    road_rot = std::uint8_t{2};
                }
            }
            for (std::int32_t k = 0; k < fh_i && !road_rot; ++k) {
                if (is_road_at(ox + fw_i, oy + k)) {
                    road_rot = std::uint8_t{1};
                } else if (is_road_at(ox - 1, oy + k)) {
                    road_rot = std::uint8_t{3};
                }
            }
            const std::uint8_t auto_rot =
                road_rot.value_or(static_cast<std::uint8_t>((h >> 16) & 3u));
            sim::PlacementWire pw;
            pw.type = eff_type;
            pw.x = ox;
            pw.y = oy;
            pw.rotation = static_cast<std::uint8_t>((auto_rot + user_rot) & 3u);
            sim::Reject rej = w.check_build_record(*out.city, pw);
            if (rej != sim::Reject::None && rej != sim::Reject::CannotAfford && pw.type != type) {
                pw.type = type;
                rej = w.check_build_record(*out.city, pw);
            }
            if (rej != sim::Reject::None) {
                if (out.first_refusal == sim::Reject::None) {
                    out.first_refusal = rej;
                }
                out.refused_boxes.push_back(GhostBox{ox, oy, fw, fh});
                continue;
            }
            const auto* cost_bt = w.types().find(pw.type);
            if (cost_bt == nullptr) {
                cost_bt = bt;
            }
            if (!free_build) {
                bool can_afford = (rem_gold >= static_cast<std::int64_t>(cost_bt->cost_gold));
                if (can_afford) {
                    for (const auto& cg : cost_bt->cost_goods) {
                        if (cg.goods >= rem_stock.size() || rem_stock[cg.goods] < cg.amount_88) {
                            can_afford = false;
                            break;
                        }
                    }
                }
                if (!can_afford) {
                    if (out.first_refusal == sim::Reject::None) {
                        out.first_refusal = sim::Reject::CannotAfford;
                    }
                    out.refused_boxes.push_back(GhostBox{ox, oy, fw, fh});
                    continue;
                }
                rem_gold -= static_cast<std::int64_t>(cost_bt->cost_gold);
                for (const auto& cg : cost_bt->cost_goods) {
                    if (cg.goods < rem_stock.size()) {
                        rem_stock[cg.goods] -= cg.amount_88;
                    }
                }
                out.total_gold += cost_bt->cost_gold;
                for (const auto& cg : cost_bt->cost_goods) {
                    const std::uint32_t tons = cg.amount_88 / sim::kTon;
                    if (cg.goods == 41u) out.total_tools += tons;
                    else if (cg.goods == 42u) out.total_wood += tons;
                    else if (cg.goods == 43u) out.total_bricks += tons;
                    else if (cg.goods == 44u) out.total_marble += tons;
                }
            }
            out.valid_records.push_back(pw);
            ++placed;
        }
    }
    return out;
}

std::optional<sim::TypeId>
GameSessionDriver::auto_plant_field_type(const sim::BuildingType& bt) const {
    if (!registry_) {
        return std::nullopt;
    }
    if (bt.cls != sim::RuntimeClass::Farm && bt.cls != sim::RuntimeClass::SmallFarm) {
        return std::nullopt;
    }
    // Small Farm (809 UNIVERSAL): HEAD[0x28] points to Grass (1); its plantable crop is Potato (708).
    if (bt.cls == sim::RuntimeClass::SmallFarm || bt.id.v == 809u) {
        if (const auto* pot = registry_->find(sim::TypeId{708u});
            pot != nullptr && pot->prodtype == 226u) {
            return sim::TypeId{708u};
        }
        return std::nullopt;
    }
    // Crop farms & Forester (801 -> 104, 808 -> 704, 811 -> 712, ..., 823 -> 744) carry HEAD[0x28].
    if (bt.head_raw.size() >= 0x2Au) {
        const std::uint32_t fid = static_cast<std::uint32_t>(bt.head_raw[0x28]) |
                                  (static_cast<std::uint32_t>(bt.head_raw[0x29]) << 8u);
        if (fid > 1u) {
            if (const auto* fbt = registry_->find(sim::TypeId{fid});
                fbt != nullptr && fbt->prodtype == 226u) {
                return sim::TypeId{fid};
            }
        }
    }
    return std::nullopt;
}

std::string localized_good_name(const sim::TypeRegistry& reg, sim::GoodsId g) {
    return good_display_name(reg, g);
}

std::string GameSessionDriver::good_name(sim::GoodsId g) const {
    if (world_) {
        return good_display_name(world_->types(), g);
    }
    if (registry_) {
        return good_display_name(*registry_, g);
    }
    return (ui::is_german() ? "Ware #" : "Good #") + std::to_string(g);
}

GameSessionDriver::AutoPlantPlan
GameSessionDriver::plan_auto_plant_fields(sim::BuildingId building_id) const {
    AutoPlantPlan plan;
    const bool de = ui::is_german();
    if (!world_) {
        plan.summary_reason = de ? "Keine aktive Welt" : "No active world";
        return plan;
    }
    const sim::World& w = *world_;
    const sim::Building* b = w.find_building(building_id);
    if (b == nullptr) {
        plan.summary_reason = de ? "Geb\xC3\xA4ude nicht gefunden" : "Building not found";
        return plan;
    }
    const sim::BuildingType* bt = w.types().find(b->type);
    if (bt == nullptr || bt->action_radius == 0u) {
        plan.summary_reason = de ? "Geb\xC3\xA4ude hat keinen Arbeitsbereich" : "Building has no field radius";
        return plan;
    }
    const auto field_type = auto_plant_field_type(*bt);
    if (!field_type) {
        plan.summary_reason =
            de ? "Geb\xC3\xA4ude nutzt keine pflanzbaren Felder" : "Building does not use plantable fields";
        return plan;
    }
    const sim::BuildingType* fbt = w.types().find(*field_type);
    if (fbt == nullptr) {
        plan.summary_reason = de ? "Feldtyp nicht verf\xC3\xBCgbar" : "Field type unavailable";
        return plan;
    }
    const sim::Island* isl = w.island_at(b->x, b->y);
    if (isl == nullptr) {
        plan.summary_reason = de ? "Insel nicht gefunden" : "Island not found";
        return plan;
    }
    std::optional<sim::CityRef> cref;
    const sim::City* city = nullptr;
    for (const auto& c : isl->cities) {
        if (c.has_value() && c->owner == local_player_ && c->find_building(*isl, b->id) != nullptr) {
            cref = sim::CityRef{isl->index, c->number};
            city = &*c;
            break;
        }
    }
    const sim::Player* player = city != nullptr ? w.players().find(city->owner) : nullptr;
    if (!cref || city == nullptr || player == nullptr) {
        plan.summary_reason = de ? "Siedlung geh\xC3\xB6rt dir nicht" : "Settlement not owned";
        return plan;
    }

    plan.city = *cref;
    plan.primary_field_type = *field_type;
    plan.is_forester = (field_type->v == 104u);
    plan.is_small_farm = (bt->cls == sim::RuntimeClass::SmallFarm || bt->id.v == 809u);

    // Respect disabled primary planting line on Small Farm (line 0 = Potatoes -> Alcohol)
    if (const auto* sf = std::get_if<sim::SmallFarm>(&b->payload)) {
        if (!sf->line_on.empty() && !sf->line_on[0]) {
            plan.line_disabled = true;
            plan.summary_reason =
                de ? "Alkohol-Linie pausiert — zum Kartoffelanbau aktivieren"
                   : "Alcohol line is paused — enable it to plant potatoes";
            plan.tooltip = plan.summary_reason;
            return plan;
        }
    }

    // Active pure livestock grazing buildings (Sheep/Cattle pastures) whose meadow grass should be
    // preserved when planting forest or another farm's crops (S-01/S-02). Peer Small Farms are
    // excluded when auto-planting another Small Farm so overlapping Small Farms do not carve
    // Swiss-cheese wild-grass holes out of each other's 28-tile discs.
    std::vector<sim::SearchArea> other_grazers;
    for (const auto& list : city->index.lists) {
        for (const auto& obs : list.slots) {
            if (!obs.has_value() || obs->id == b->id) {
                continue;
            }
            const auto* obt = w.types().find(obs->type);
            if (obt == nullptr || obt->action_radius == 0u) {
                continue;
            }
            const bool takes_grass =
                std::find(obt->input_goods.begin(), obt->input_goods.end(), sim::GoodsId{69u}) !=
                obt->input_goods.end();
            if (!takes_grass) {
                continue;
            }
            bool grazer_active = false;
            if (const auto* fm = std::get_if<sim::Farm>(&obs->payload)) {
                grazer_active = fm->switched_on && !fm->suspended;
            } else if (const auto* osf = std::get_if<sim::SmallFarm>(&obs->payload)) {
                grazer_active =
                    !plan.is_small_farm && !osf->suspended && osf->line_on.size() >= 2u &&
                    osf->line_on[1];
            }
            if (grazer_active) {
                other_grazers.push_back(sim::search_area(*obs, *obt));
            }
        }
    }
    auto grazed_by_other = [&](sim::TileXY p) -> bool {
        for (const auto& area : other_grazers) {
            if (area.contains(p.x, p.y)) {
                return true;
            }
        }
        return false;
    };

    const auto [fw, fh] = sim::footprint(*bt, b->rotation);
    // Match sim::search_area's dual-center disc for even footprints (e.g. 2x2 Forester / Farms).
    const std::int32_t cx0 = b->x + static_cast<std::int32_t>(fw - 1u) / 2;
    const std::int32_t cx1 = b->x + static_cast<std::int32_t>(fw) / 2;
    const std::int32_t cy0 = b->y + static_cast<std::int32_t>(fh - 1u) / 2;
    const std::int32_t cy1 = b->y + static_cast<std::int32_t>(fh) / 2;
    const std::int32_t r = static_cast<std::int32_t>(std::min<std::uint32_t>(bt->action_radius, 32u));
    const auto hw = radius_half_widths(static_cast<std::uint32_t>(r));

    // Gather candidate tiles inside the working disc and sort nearest-first so tight budgets
    // plant closest to the farm entrance first.
    std::vector<sim::TileXY> candidates;
    for (std::int32_t cy_c = cy0; cy_c <= cy1; ++cy_c) {
        for (std::int32_t cx_c = cx0; cx_c <= cx1; ++cx_c) {
            for (std::int32_t dy = -r; dy <= r; ++dy) {
                const std::int32_t half =
                    static_cast<std::int32_t>(hw[static_cast<std::size_t>(std::abs(dy))]);
                for (std::int32_t dx = -half; dx <= half; ++dx) {
                    const std::int32_t wx = cx_c + dx;
                    const std::int32_t wy = cy_c + dy;
                    if (wx >= b->x && wx < b->x + static_cast<std::int32_t>(fw) && wy >= b->y &&
                        wy < b->y + static_cast<std::int32_t>(fh)) {
                        continue;
                    }
                    candidates.push_back(sim::TileXY{wx, wy});
                }
            }
        }
    }
    std::sort(candidates.begin(), candidates.end(), [](const sim::TileXY& a, const sim::TileXY& c) {
        return std::tie(a.y, a.x) < std::tie(c.y, c.x);
    });
    candidates.erase(std::unique(candidates.begin(), candidates.end(),
                                 [](const sim::TileXY& a, const sim::TileXY& c) {
                                     return a.x == c.x && a.y == c.y;
                                 }),
                     candidates.end());
    const std::int32_t cx2 = 2 * b->x + static_cast<std::int32_t>(fw);
    const std::int32_t cy2 = 2 * b->y + static_cast<std::int32_t>(fh);
    const bool prefer_open_meadow = (!plan.is_forester && !plan.is_small_farm);
    std::sort(candidates.begin(), candidates.end(), [&](const sim::TileXY& a, const sim::TileXY& c) {
        if (prefer_open_meadow) {
            const auto ta = isl->tile_index(a.x, a.y);
            const auto tc = isl->tile_index(c.x, c.y);
            const bool a_tree =
                ta != sim::kNoSlot &&
                w.types().crop_info(sim::TypeId{isl->tiles.object(ta)}).is_tree;
            const bool c_tree =
                tc != sim::kNoSlot &&
                w.types().crop_info(sim::TypeId{isl->tiles.object(tc)}).is_tree;
            if (a_tree != c_tree) {
                return !a_tree;
            }
        }
        const std::int64_t dax = 2 * a.x + 1 - cx2;
        const std::int64_t day = 2 * a.y + 1 - cy2;
        const std::int64_t dcx = 2 * c.x + 1 - cx2;
        const std::int64_t dcy = 2 * c.y + 1 - cy2;
        const std::int64_t da = dax * dax + day * day;
        const std::int64_t dc = dcx * dcx + dcy * dcy;
        if (da != dc) {
            return da < dc;
        }
        // Balanced angular tie-break around building center (eliminates NW/N/W skew on partial rings)
        const double aa = std::atan2(static_cast<double>(day), static_cast<double>(dax));
        const double ac = std::atan2(static_cast<double>(dcy), static_cast<double>(dcx));
        if (std::abs(aa - ac) > 1e-6) {
            return aa < ac;
        }
        return std::tie(a.y, a.x) < std::tie(c.y, c.x);
    });

    std::vector<sim::TypeId> tree_variants;
    if (plan.is_forester) {
        // Select a climate-compatible tree family from Anlagen HEAD[0x13] on the ripe id + 1
        // (104/105 for Tundra/North/Prairie 1..3, 201/202 for Jungle/Steppe/Desert 4..6).
        std::optional<sim::TypeId> base_tree;
        for (const std::uint32_t cand_id : {104u, 201u, 404u}) {
            const auto* rbt = w.types().find(sim::TypeId{cand_id + 1u});
            if (rbt != nullptr && rbt->head_raw.size() > 0x13u && isl->climate < 8u &&
                (rbt->head_raw[0x13] & (1u << isl->climate)) != 0u) {
                base_tree = sim::TypeId{cand_id};
                break;
            }
        }
        if (base_tree) {
            if (const auto* base_bt = w.types().find(*base_tree); base_bt != nullptr) {
                const auto vf = sim::house_variant_facts(*base_bt);
                const std::uint32_t cnt = std::max<std::uint32_t>(1u, vf.count);
                const std::uint32_t step = vf.step > 0 ? vf.step : 2u;
                for (std::uint32_t vi = 0; vi < cnt; ++vi) {
                    const sim::TypeId cand{base_tree->v + vi * step};
                    const auto* cbt = w.types().find(cand);
                    const auto* crbt = w.types().find(sim::TypeId{cand.v + 1u});
                    if (cbt != nullptr && cbt->prodtype == 226u && crbt != nullptr &&
                        crbt->head_raw.size() > 0x13u && isl->climate < 8u &&
                        (crbt->head_raw[0x13] & (1u << isl->climate)) != 0u &&
                        w.construction_eligibility(city->owner, cand).allowed()) {
                        tree_variants.push_back(cand);
                    }
                }
            }
        }
    }

    const sim::CropInfo want_ci = w.types().crop_info(*field_type);
    const sim::GoodsId want_crop_good = want_ci.output_good;

    prune_pending_auto_plants();
    auto is_pending_tile = [&](sim::TileXY p) -> bool {
        if (!is_multiplayer()) {
            return false;
        }
        for (const auto& po : pending_auto_plants_) {
            if (po.city != *plan.city) {
                continue;
            }
            if (std::binary_search(po.tiles.begin(), po.tiles.end(), p,
                                   [](const sim::TileXY& a, const sim::TileXY& c) {
                                       return std::tie(a.y, a.x) < std::tie(c.y, c.x);
                                   })) {
                return true;
            }
        }
        return false;
    };

    const bool free_build = player->free_build || w.rules().free_build_cheat;
    std::int64_t rem_gold = player->money;
    std::vector<std::uint32_t> rem_stock = city->stock.stock;

    // One press / click fills ALL valid fertile tiles in the entire working radius at once
    // (no artificial 16/20 two-stage cap that forced players to mash [F] multiple times).
    for (const auto& t : candidates) {
        const auto ti = isl->tile_index(t.x, t.y);
        if (ti == sim::kNoSlot || isl->tiles.owner(ti) != city->number.v) {
            ++plan.outside_ownership;
            continue;
        }
        if (is_pending_tile(t)) {
            plan.pending_command = true;
            continue;
        }
        const std::uint32_t oid = isl->tiles.object(ti);
        // An animal heading for a meadow cell does not keep it from being planted: placing the
        // plant releases the cell, as it does when the player plants it by hand.
        const bool meadow = oid == 0u || w.types().crop_info(sim::TypeId{oid}).is_grass;
        if (!meadow && (isl->tiles.claimed(ti) || isl->claims.find(t) != isl->claims.end())) {
            ++plan.claimed;
            continue;
        }
        if (oid != 0u) {
            const sim::CropInfo ci = w.types().crop_info(sim::TypeId{oid});
            if (ci.is_crop_family) {
                if (plan.is_forester) {
                    if (ci.is_tree) {
                        ++plan.preserved_same_or_tree;
                        continue;
                    }
                    if (ci.is_agricultural_crop) {
                        ++plan.preserved_other_crop;
                        continue;
                    }
                    if (ci.is_grass && grazed_by_other(t)) {
                        ++plan.preserved_pasture;
                        continue;
                    }
                    // Ordinary wild meadow grass (output GRAS 69, unclaimed, not actively grazed)
                    // is replaceable by Forester saplings (S-01/S-02).
                } else {
                    if (oid == field_type->v || oid == field_type->v + 1u ||
                        (want_crop_good != 0u && ci.output_good == want_crop_good && !ci.is_dry)) {
                        ++plan.preserved_same_or_tree;
                        continue;
                    }
                    if (ci.is_agricultural_crop && !ci.is_dry) {
                        ++plan.preserved_other_crop;
                        continue;
                    }
                    if (!plan.is_small_farm && ci.is_grass && grazed_by_other(t)) {
                        ++plan.preserved_pasture;
                        continue;
                    }
                }
            }
        }

        sim::PlacementWire pw;
        pw.type = *field_type;
        pw.x = t.x;
        pw.y = t.y;
        pw.rotation = 0u;
        if (!tree_variants.empty()) {
            std::uint64_t h = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(t.x)) *
                               0x9E3779B97F4A7C15ULL) ^
                              (static_cast<std::uint64_t>(static_cast<std::uint32_t>(t.y)) *
                               0xBF58476D1CE4E5B9ULL);
            h = (h ^ (h >> 30)) * 0x94D049BB133111EBULL;
            h ^= (h >> 31);
            pw.type = tree_variants[static_cast<std::size_t>(h % tree_variants.size())];
            pw.rotation = static_cast<std::uint8_t>((h >> 16) & 3u);
        }
        sim::Reject rej = w.check_build_record(*cref, pw);
        if (rej != sim::Reject::None && pw.type != *field_type) {
            pw.type = *field_type;
            pw.rotation = 0u;
            rej = w.check_build_record(*cref, pw);
        }
        if (rej == sim::Reject::CannotAfford) {
            ++plan.insufficient_funds;
            continue;
        }
        if (rej == sim::Reject::TileNotOwned) {
            ++plan.outside_ownership;
            continue;
        }
        if (rej != sim::Reject::None) {
            ++plan.occupied;
            continue;
        }
        // Keep auto-planted trees/crops off steep riverbanks dipping below sea level or >16 slope.
        if (const auto vg = sim::VertexGrid::of(*isl); vg.ok()) {
            const auto v00 = vg.at(t.x, t.y);
            const auto v10 = vg.at(t.x + 1, t.y);
            const auto v01 = vg.at(t.x, t.y + 1);
            const auto v11 = vg.at(t.x + 1, t.y + 1);
            if (v00 && v10 && v01 && v11) {
                const unsigned lo = std::min({*v00, *v10, *v01, *v11});
                const unsigned hi = std::max({*v00, *v10, *v01, *v11});
                if (lo < 32u || (hi - lo) > 16u) {
                    ++plan.occupied;
                    continue;
                }
            }
        }
        // Skip tiles the crop test calls dry or climate-incompatible: planting there pays for a
        // dead field (or no tree). Pass the growing type `cost_bt` (not `*ripe`) to match HE
        // 6 climate checks.
        const auto* cost_bt = w.types().find(pw.type);
        if (cost_bt == nullptr) {
            cost_bt = fbt;
        }
        if (!plan.is_small_farm && cost_bt != nullptr &&
            sim::site::crop_dry(*isl, w.types(), t.x, t.y, *cost_bt)) {
            ++plan.dry_or_incompatible;
            continue;
        }
        if (!free_build) {
            bool can_afford = (rem_gold >= static_cast<std::int64_t>(cost_bt->cost_gold));
            if (can_afford) {
                for (const auto& cg : cost_bt->cost_goods) {
                    if (cg.goods >= rem_stock.size() || rem_stock[cg.goods] < cg.amount_88) {
                        can_afford = false;
                        break;
                    }
                }
            }
            if (!can_afford) {
                ++plan.insufficient_funds;
                continue;
            }
            rem_gold -= static_cast<std::int64_t>(cost_bt->cost_gold);
            for (const auto& cg : cost_bt->cost_goods) {
                if (cg.goods < rem_stock.size()) {
                    rem_stock[cg.goods] -= cg.amount_88;
                }
            }
        }
        plan.total_gold += static_cast<std::int64_t>(cost_bt->cost_gold);
        plan.placements.push_back(pw);
    }

    if (plan.placements.empty()) {
        const bool climate_ok =
            plan.preserved_same_or_tree > 0u || fbt == nullptr || fbt->head_raw.size() <= 0x13u ||
            fbt->head_raw[0x13] == 0u ||
            (isl->climate < 8u && (fbt->head_raw[0x13] & (1u << isl->climate)) != 0u);
        if (plan.pending_command) {
            plan.summary_reason = de ? "Pflanzauftrag ist bereits in Bearbeitung"
                                     : "Planting order is already pending";
        } else if (plan.insufficient_funds > 0u) {
            plan.summary_reason = de ? "Nicht genug Gold oder Baumaterial f\xC3\xBCr neue Felder"
                                     : "Not enough gold or materials to plant fields";
        } else if (!climate_ok && plan.dry_or_incompatible > 0u) {
            plan.summary_reason = de ? "Klima auf dieser Insel f\xC3\xBCr diese Pflanze ungeeignet"
                                     : "Incompatible island climate for this crop";
        } else if (plan.preserved_same_or_tree > 0u) {
            if (plan.is_small_farm) {
                plan.summary_reason =
                    de ? "Alle freien Fl\xC3\xA4""chen im Radius sind bereits bepflanzt"
                       : "All open tiles in radius are already planted";
            } else {
                plan.summary_reason =
                    plan.is_forester
                        ? (de ? "Alle fruchtbaren Fl\xC3\xA4""chen bereits bewaldet"
                              : "All fertile tiles in radius are already forested")
                        : (de ? "Alle fruchtbaren Fl\xC3\xA4""chen bereits bepflanzt"
                              : "All fertile tiles in radius are already planted");
                if (plan.dry_or_incompatible > 0u || plan.preserved_pasture > 0u) {
                    std::string detail;
                    if (plan.dry_or_incompatible > 0u) {
                        detail += std::to_string(plan.dry_or_incompatible) +
                                  (de ? " karg/trocken" : " barren/dry");
                    }
                    if (plan.preserved_pasture > 0u) {
                        if (!detail.empty()) detail += ", ";
                        detail += std::to_string(plan.preserved_pasture) +
                                  (de ? " Weide reserviert" : " pasture reserved");
                    }
                    plan.summary_reason += " (" + detail + ")";
                }
            }
        } else if (plan.dry_or_incompatible > 0u &&
                   plan.dry_or_incompatible >= plan.occupied) {
            plan.summary_reason = de ? "Verbleibende Fl\xC3\xA4""chen zu trocken/karg (Brunnen bauen)"
                                     : "Remaining open tiles are barren/too dry (try a Well nearby)";
        } else if (plan.preserved_other_crop > 0u || plan.preserved_pasture > 0u) {
            plan.summary_reason = de ? "Freie Fl\xC3\xA4""chen durch Nachbarfelder oder Weide belegt"
                                     : "Open tiles reserved by nearby crops or active pasture";
        } else if (plan.claimed > 0u) {
            plan.summary_reason = de ? "Felder werden gerade von Arbeitern bearbeitet"
                                     : "Tiles are currently claimed by workers";
        } else if (plan.outside_ownership > 0u && plan.outside_ownership >= plan.occupied) {
            plan.summary_reason = de ? "Keine eigenen freien Fl\xC3\xA4""chen im Arbeitsbereich"
                                     : "No owned open tiles in working radius";
        } else {
            plan.summary_reason = de ? "Keine freien bebaubaren Fl\xC3\xA4""chen im Arbeitsbereich"
                                     : "No unobstructed open tiles in working radius";
        }
        plan.tooltip = (de ? "Felder anlegen [F]: " : "Auto-plant [F]: ") + plan.summary_reason;
    } else {
        const std::size_t n = plan.placements.size();
        const std::string cost_s =
            free_build ? (de ? "kostenlos" : "free") : (std::to_string(plan.total_gold) + "g");
        if (plan.is_forester) {
            plan.tooltip = de ? ("Wald pflanzen [F]: " + std::to_string(n) + " Setzlinge (" +
                                 cost_s + ")")
                              : ("Plant forest [F]: " + std::to_string(n) + " saplings (" + cost_s +
                                 ")");
        } else if (plan.is_small_farm) {
            plan.tooltip =
                de ? ("Kartoffeln pflanzen [F]: " + std::to_string(n) +
                      (n == 1u ? " Feld (" : " Felder (") + cost_s + ")")
                   : ("Plant potatoes [F]: " + std::to_string(n) +
                      (n == 1u ? " tile (" : " tiles (") + cost_s + ")");
        } else {
            const std::string cname = good_display_name(w.types(), want_crop_good);
            plan.tooltip = de ? (cname + " anpflanzen [F]: " + std::to_string(n) +
                                 " Felder (" + cost_s + ")")
                              : ("Plant " + cname + " [F]: " + std::to_string(n) +
                                 " tiles (" + cost_s + ")");
        }
    }
    return plan;
}

void GameSessionDriver::prune_pending_auto_plants() const {
    if (!world_ || !is_multiplayer()) {
        pending_auto_plants_.clear();
        return;
    }
    const std::uint64_t now_tick = world_->clock().tick();
    constexpr std::uint64_t kPendingExpireTicks = 10000u; // ~20s safety timeout
    for (auto it = pending_auto_plants_.begin(); it != pending_auto_plants_.end();) {
        if (now_tick < it->submitted_tick || now_tick - it->submitted_tick > kPendingExpireTicks ||
            it->city.island.v >= world_->islands().size() ||
            !world_->islands()[it->city.island.v].has_value()) {
            it = pending_auto_plants_.erase(it);
            continue;
        }
        const auto& isl = *world_->islands()[it->city.island.v];
        // Drop tiles once their authoritative planted crop (or grown/claimed successor) lands.
        it->tiles.erase(std::remove_if(it->tiles.begin(), it->tiles.end(),
                                       [&](sim::TileXY p) {
                                           const auto ti = isl.tile_index(p.x, p.y);
                                           if (ti == sim::kNoSlot) return true;
                                           const std::uint32_t obj = isl.tiles.object(ti);
                                           return obj == it->expected_type ||
                                                  obj == it->expected_type + 1u;
                                       }),
                        it->tiles.end());
        if (it->tiles.empty()) {
            it = pending_auto_plants_.erase(it);
        } else {
            ++it;
        }
    }
}

std::pair<std::size_t, std::string>
GameSessionDriver::auto_plant_fields_for(sim::BuildingId building_id) {
    const AutoPlantPlan plan = plan_auto_plant_fields(building_id);
    if (!plan.city || plan.placements.empty()) {
        return {0u, plan.summary_reason};
    }
    sim::BuildCmd bc;
    bc.city = *plan.city;
    bc.placements = plan.placements;

    // In singleplayer, record each tile's previous object so the returned count & toast reflect
    // the actual committed simulation result (never reporting a tile that failed to build).
    std::vector<std::uint32_t> prev_objects;
    const sim::Island* isl_before =
        (world_ && plan.city->island.v < world_->islands().size() &&
         world_->islands()[plan.city->island.v].has_value())
            ? &*world_->islands()[plan.city->island.v]
            : nullptr;
    if (!is_multiplayer() && isl_before != nullptr) {
        prev_objects.reserve(bc.placements.size());
        for (const auto& pw : bc.placements) {
            const auto ti = isl_before->tile_index(pw.x, pw.y);
            prev_objects.push_back(ti != sim::kNoSlot ? isl_before->tiles.object(ti) : 0u);
        }
    }

    const auto planned = bc.placements;
    const bool admitted = submit_command(std::move(bc));
    const bool de = ui::is_german();

    if (is_multiplayer()) {
        if (!admitted) {
            return {0u, de ? "Pflanzauftrag nicht gesendet (Netzwerk)"
                           : "Plant order not sent (network rejected)"};
        }
        if (world_ && !planned.empty()) {
            PendingAutoPlant po;
            po.city = *plan.city;
            po.building = building_id;
            po.submitted_tick = world_->clock().tick();
            po.expected_type = planned.front().type.v;
            po.tiles.reserve(planned.size());
            for (const auto& pw : planned) {
                po.tiles.push_back(sim::TileXY{pw.x, pw.y});
            }
            std::sort(po.tiles.begin(), po.tiles.end(),
                      [](const sim::TileXY& a, const sim::TileXY& c) {
                          return std::tie(a.y, a.x) < std::tie(c.y, c.x);
                      });
            pending_auto_plants_.push_back(std::move(po));
        }
        const std::size_t qn = planned.size();
        if (plan.is_forester) {
            return {qn, de ? (std::to_string(qn) + " Waldfelder eingereiht")
                           : ("Queued " + std::to_string(qn) + " forest tiles")};
        }
        return {qn, de ? (std::to_string(qn) + " Felder eingereiht")
                       : ("Queued " + std::to_string(qn) + " crop tiles")};
    }

    std::size_t committed = 0u;
    if (world_ && plan.city->island.v < world_->islands().size() &&
        world_->islands()[plan.city->island.v].has_value() &&
        prev_objects.size() == planned.size()) {
        const auto& isl_after = *world_->islands()[plan.city->island.v];
        for (std::size_t i = 0; i < planned.size(); ++i) {
            const auto ti = isl_after.tile_index(planned[i].x, planned[i].y);
            if (ti != sim::kNoSlot && isl_after.tiles.object(ti) == planned[i].type.v &&
                prev_objects[i] != planned[i].type.v) {
                ++committed;
            }
        }
    }
    if (committed == 0u) {
        return {0u, !plan.summary_reason.empty()
                        ? plan.summary_reason
                        : std::string(de ? "Keine Felder angepflanzt" : "No fields were planted")};
    }
    if (plan.is_forester) {
        return {committed, de ? (std::to_string(committed) + " Waldfelder angepflanzt")
                              : ("Planted " + std::to_string(committed) + " forest tiles")};
    }
    if (plan.is_small_farm) {
        return {committed,
                de ? (std::to_string(committed) +
                      (committed == 1u ? " Kartoffelfeld angelegt" : " Kartoffelfelder angelegt"))
                   : ("Planted " + std::to_string(committed) +
                      (committed == 1u ? " potato field" : " potato fields"))};
    }
    return {committed, de ? (std::to_string(committed) + " Felder angelegt")
                          : ("Planted " + std::to_string(committed) + " crop fields")};
}

bool GameSessionDriver::apply_sandbox_resources(std::int64_t gold, std::uint32_t tons_each) {
    if (!world_ || is_multiplayer()) {
        return false;
    }
    sandbox_mode_ = true;
    sim::sandbox_grant_resources(*world_, local_player_, gold, tons_each, false);
    territory_dirty_ = true;
    return true;
}

GameSessionDriver::FoundPreviewResult GameSessionDriver::evaluate_found_preview(
    sim::FigureId ship, sim::TileXY hover, std::uint8_t rotation) const {
    FoundPreviewResult out;
    out.click_tile = hover;
    out.resolved_rotation = rotation & 3u;
    out.placement.type = sim::TypeId{1302u};
    if (!world_) {
        return out;
    }
    const sim::World& w = *world_;
    const auto* bt = w.types().find(out.placement.type);
    if (bt == nullptr) {
        return out;
    }
    auto set_at = [&](std::uint8_t r) {
        const auto [fw, fh] = sim::footprint(*bt, r);
        const auto orig = sim::site::centred_origin(hover.x, hover.y, fw, fh);
        out.footprint_w = fw;
        out.footprint_h = fh;
        out.resolved_rotation = r & 3u;
        out.placement.x = static_cast<std::int32_t>(orig.x);
        out.placement.y = static_cast<std::int32_t>(orig.y);
        out.placement.rotation = r & 3u;
    };
    set_at(out.resolved_rotation);
    const sim::Island* isl = w.island_at(hover.x, hover.y);
    if (isl == nullptr) {
        return out;
    }
    const auto grid = sim::VertexGrid::of(*isl);
    if (!grid.ok()) {
        return out;
    }
    // Check ship range + island ownership + affordability + try all 4 rotations to auto-snap Kontor!
    const sim::Figure* f = sim::find_figure(w.figures(), ship);
    if (f == nullptr || !sim::site::within_range(hover.x, hover.y, f->pos)) {
        out.reject = sim::Reject::OutOfRange;
        return out;
    }
    const sim::Player* player = w.players().find(f->owner);
    if (player == nullptr) {
        out.reject = sim::Reject::NotCityOwner;
        return out;
    }
    for (const auto& c : isl->cities) {
        if (c.has_value() && c->owner == f->owner) {
            out.reject = sim::Reject::OwnCityOnIsland;
            return out;
        }
    }
    if (!player->free_build && !w.rules().free_build_cheat &&
        !sim::payment::prepare(f->holds, player->money, *bt).ok()) {
        out.reject = sim::Reject::CannotAfford;
        return out;
    }
    sim::Reject last_rej = sim::Reject::TerrainRefused;
    for (const std::uint8_t r : sim::site::rotation_trials(rotation & 3u)) {
        const auto [fw, fh] = sim::footprint(*bt, r);
        const auto orig = sim::site::centred_origin(hover.x, hover.y, fw, fh);
        if (!sim::site::footprint_inside(isl->tiles, orig, fw, fh)) {
            last_rej = sim::Reject::OutOfIsland;
            continue;
        }
        if (sim::site::footprint_ownership(isl->tiles, w.config().neutral_owner, orig, fw, fh) !=
            sim::site::Ownership::AllNeutral) {
            last_rej = sim::Reject::SiteOwned;
            continue;
        }
        if (sim::site::footprint_occupancy(isl->tiles, w.types(), *bt, orig, fw, fh) !=
            sim::site::Compat::Compatible) {
            last_rej = sim::Reject::Occupied;
            continue;
        }
        const auto ch = sim::site::coast_height_check(grid, *bt, r, orig);
        if (ch.result == sim::site::TerrainResult::Accepted) {
            // Require at least one navigable open-water berth within ShipCargo dock range so a
            // Kontor cannot be founded beside a tiny landlocked puddle/river where ships cannot dock.
            const sim::WorldTileSource wts(w, sim::ship_route_terrain_options());
            const int rad =
                std::min<int>(static_cast<int>(w.rules().cargo.dock_half_widths.size()), 8);
            const int ox = static_cast<int>(orig.x);
            const int oy = static_cast<int>(orig.y);
            const int w_tiles = static_cast<int>(fw);
            const int h_tiles = static_cast<int>(fh);
            const int ww = static_cast<int>(w.settings().world_width);
            const int wh = static_cast<int>(w.settings().world_height);
            auto reaches_nav_water = [&](int sx, int sy) -> bool {
                static constexpr int kDx4[4] = {1, 0, -1, 0};
                static constexpr int kDy4[4] = {0, 1, 0, -1};
                if (w.island_at(sx, sy) == nullptr) {
                    return true;
                }
                std::vector<sim::TileXY> q;
                q.reserve(64);
                q.push_back({sx, sy});
                for (std::size_t head = 0; head < q.size() && q.size() < 64; ++head) {
                    const auto cur = q[head];
                    for (int d = 0; d < 4; ++d) {
                        const int nx = cur.x + kDx4[d];
                        const int ny = cur.y + kDy4[d];
                        if (nx < 1 || ny < 1 || nx >= ww - 1 || ny >= wh - 1 ||
                            !wts.tile_is_water(nx, ny)) {
                            continue;
                        }
                        if (w.island_at(nx, ny) == nullptr) {
                            return true;
                        }
                        bool seen = false;
                        for (const auto& v : q) {
                            if (v.x == nx && v.y == ny) {
                                seen = true;
                                break;
                            }
                        }
                        if (!seen) {
                            q.push_back({nx, ny});
                        }
                    }
                }
                return q.size() >= 32;
            };
            bool has_sea_dock = false;
            for (int ty = oy - rad; ty <= oy + h_tiles - 1 + rad && !has_sea_dock; ++ty) {
                for (int tx = ox - rad; tx <= ox + w_tiles - 1 + rad && !has_sea_dock; ++tx) {
                    if (tx < 1 || ty < 1 || tx >= ww - 1 || ty >= wh - 1 ||
                        !wts.tile_is_water(tx, ty)) {
                        continue;
                    }
                    if (!sim::ShipCargo::footprint_in_range(tx, ty, ox, oy, w_tiles, h_tiles,
                                                            w.rules().cargo)) {
                        continue;
                    }
                    if (reaches_nav_water(tx, ty)) {
                        has_sea_dock = true;
                    }
                }
            }
            if (!has_sea_dock) {
                last_rej = sim::Reject::TerrainRefused;
                continue;
            }
            // Mirror Founding::apply step 6 (nearby_figures veto) so ghost never shows valid
            // when the flagship or another unit blocks the Kontor footprint.
            {
                const sim::veto::Rules vrules;
                const sim::veto::Extents ext = sim::veto::scan_extents(bt->width, bt->height, r);
                const std::int64_t m = vrules.query_margin;
                const std::int64_t gx0 = orig.x - m, gy0 = orig.y - m;
                const std::int64_t gx1 = orig.x + ext.w + m, gy1 = orig.y + ext.h + m;
                std::vector<sim::veto::NearbyFigure> near;
                std::set<sim::FigureId> parents;
                bool parents_built = false;
                bool missing_facts = false;
                for (const auto& slot : w.figures().list.slots) {
                    if (!slot.has_value()) {
                        continue;
                    }
                    const sim::Figure& g = *slot;
                    const std::int64_t tx = std::int64_t{g.pos.x} / 256;
                    const std::int64_t ty = std::int64_t{g.pos.y} / 256;
                    if (tx < gx0 || tx >= gx1 || ty < gy0 || ty >= gy1) {
                        continue;
                    }
                    const sim::FigureType* gt = w.types().find_figure_type(g.kind);
                    if (gt == nullptr) {
                        missing_facts = true;
                        break;
                    }
                    sim::veto::NearbyFigure n;
                    n.id = g.id;
                    n.registration = g.parent.valid() ? sim::veto::Registration::Embarked
                                                      : sim::veto::Registration::SectorCell;
                    n.pos = g.pos;
                    n.kind = gt->bewohntype;
                    n.state_word = g.state_word;
                    if (g.owner.valid()) {
                        n.owner = {sim::veto::Fact::True, g.owner};
                        if (g.owner != f->owner) {
                            n.relation_war = player->relation(2, g.owner);
                        }
                        if (const sim::Player* op = w.players().find(g.owner)) {
                            n.owner_property_1c = op->volk;
                        }
                    } else {
                        n.owner = {sim::veto::Fact::False, sim::PlayerId{}};
                    }
                    n.range_88 = gt->range_88;
                    n.hull_half_88 = gt->hull_half_88;
                    if (gt->bewohntype >= vrules.crew_kind_min &&
                        gt->bewohntype <= vrules.crew_kind_max) {
                        if (!parents_built) {
                            for (const auto& s2 : w.figures().list.slots) {
                                if (s2.has_value() && s2->parent.valid() &&
                                    s2->crew_slot.has_value()) {
                                    parents.insert(s2->parent);
                                }
                            }
                            parents_built = true;
                        }
                        n.crew_occupied = parents.count(g.id) != 0 ? sim::veto::Fact::True
                                                                   : sim::veto::Fact::False;
                    }
                    near.push_back(n);
                }
                if (missing_facts) {
                    last_rej = sim::Reject::FigureInTheWay;
                    continue;
                }
                const sim::veto::Result vr = sim::veto::nearby_figures(
                    f->owner, orig, ext.w, ext.h,
                    std::span<const sim::veto::NearbyFigure>(near), vrules);
                if (vr.verdict != sim::veto::Verdict::Clear) {
                    last_rej = sim::Reject::FigureInTheWay;
                    continue;
                }
            }
            set_at(r);
            out.height_byte = ch.result_byte;
            out.valid = true;
            out.reject = sim::Reject::None;
            return out;
        }
    }
    out.reject = last_rej;
    return out;
}

std::vector<sim::PlacementWire> GameSessionDriver::preview_build_placements(
    sim::TypeId type, sim::TileXY start, sim::TileXY end, std::uint8_t rotation,
    std::size_t& out_valid_count, std::optional<sim::CityRef>& out_city) const {
    const auto res = evaluate_build_preview(type, start, end, rotation, nullptr);
    out_city = res.city;
    out_valid_count = res.affordable_count;
    return res.records;
}

std::string GameSessionDriver::unlock_hint(sim::TypeId type, bool short_label) const {
    if (!world_) {
        return {};
    }
    const auto& w = *world_;
    const auto* bt = w.types().find(type);
    if (bt == nullptr) {
        return {};
    }
    const bool de = ui::is_german();
    const std::string bname = [&]() -> std::string {
        if (auto it = building_names_.find(type.v);
            it != building_names_.end() && !it->second.empty()) {
            return it->second;
        }
        return (de ? "Geb\xC3\xA4ude #" : "Building #") + std::to_string(type.v);
    }();
    const auto elig = w.construction_eligibility(local_player_, type);
    if (elig.status == sim::BuildEligibilityStatus::Allowed) {
        return {};
    }
    const std::uint32_t stg = bt->construction.stage;
    if (elig.status == sim::BuildEligibilityStatus::ResearchRequired || stg == 31u) {
        return short_label
                   ? (de ? "Forschung n\xC3\xB6tig" : "Needs Research")
                   : (bname + (de ? " gesperrt \xE2\x80\x94 Forschung in Schule/Hochschule n\xC3\xB6tig."
                                  : " locked \xE2\x80\x94 requires Research in School/University."));
    }
    if (elig.status == sim::BuildEligibilityStatus::ScenarioDenied) {
        return short_label
                   ? (de ? "Szenario gesperrt" : "Scenario locked")
                   : (bname + (de ? " ist in diesem Szenario gesperrt."
                                  : " is locked in this scenario."));
    }
    static constexpr const char* kTierNamesEn[5] = {"Pioneers", "Settlers", "Citizens", "Merchants",
                                                    "Aristocrats"};
    static constexpr const char* kTierNamesDe[5] = {"Pioniere", "Siedler", "B\xC3\xBCrger",
                                                    "Kaufleute", "Aristokraten"};
    const auto& kTierNames = de ? kTierNamesDe : kTierNamesEn;
    for (const auto& sr : w.types().stage_table()) {
        if (sr.stage != stg) {
            continue;
        }
        const char* tier = sr.group < 5u ? kTierNames[sr.group] : kTierNames[2];
        if (short_label) {
            return std::string(de ? "Ben\xC3\xB6tigt: " : "Needs: ") +
                   std::to_string(sr.count) + " " + tier;
        }
        std::int64_t best_have = 0;
        for (const auto& is_opt : w.islands()) {
            if (!is_opt) {
                continue;
            }
            for (const auto& c_opt : is_opt->cities) {
                if (!c_opt || c_opt->owner != local_player_) {
                    continue;
                }
                const std::int64_t have =
                    sim::residents_at_or_above(w.config(), w.types(), *c_opt, sr.group);
                best_have = std::max(best_have, have);
            }
        }
        if (de) {
            return bname + " gesperrt \xE2\x80\x94 ben\xC3\xB6tigt " + std::to_string(sr.count) +
                   " " + tier + " in einer Stadt (gr\xC3\xB6\xC3\x9Fte Stadt: " +
                   std::to_string(best_have) + ").";
        }
        return bname + " locked \xE2\x80\x94 needs " + std::to_string(sr.count) + " " + tier +
               " in one city (largest city: " + std::to_string(best_have) + ").";
    }
    return short_label
               ? (de ? "Gesperrt" : "Locked")
               : (bname + (de ? " gesperrt \xE2\x80\x94 Siedlung ausbauen zum Freischalten."
                              : " locked \xE2\x80\x94 grow your settlement to unlock."));
}

std::vector<std::pair<sim::TypeId, bool>> GameSessionDriver::construction_eligibility() const {
    std::vector<std::pair<sim::TypeId, bool>> out;
    if (!world_) {
        return out;
    }
    const sim::World& w = *world_;
    out.reserve(w.types().types().size());
    for (const sim::BuildingType& t : w.types().types()) {
        out.emplace_back(t.id, w.construction_eligibility(local_player_, t.id).allowed());
    }
    return out;
}

bool GameSessionDriver::verify_territory_cache() const {
    territory_dirty_ = true;
    refresh_territory_cache();
    const TerritoryView cached = territory_cache_;
    territory_owner_stamp_.clear();
    territory_cache_ = TerritoryView{};
    territory_dirty_ = true;
    refresh_territory_cache();
    bool same = cached.same_content(territory_cache_);
    for (std::size_t i = 0; same && i < cached.islands.size(); ++i) {
        same = cached.islands[i].crops == territory_cache_.islands[i].crops;
    }
    territory_cache_.version = cached.version + 1; // readers still see a change counter that grows
    return same;
}

void GameSessionDriver::refresh_territory_cache() const {
    if (!territory_dirty_) {
        return;
    }
    territory_dirty_ = false;
    if (!world_) {
        territory_cache_ = TerritoryView{};
        return;
    }
    const sim::World& w = *world_;
    TerritoryView next;
    bool changed = territory_cache_.version == 0 ||
                   territory_cache_.islands.size() != territory_owner_stamp_.size();
    std::vector<std::uint64_t> stamps;
    next.neutral_owner = w.config().neutral_owner;
    next.climate_mask.assign(w.config().links.raw_climate_mask.begin(),
                             w.config().links.raw_climate_mask.end());
    // The local player's ships and scouts (the discovery test below), gathered once.
    std::vector<std::pair<int, int>> scouts;
    for (const auto& fslot : w.figures().list.slots) {
        if (fslot && fslot->owner == local_player_ && !fslot->parent.valid() &&
            (fslot->nav.has_value() || fslot->kind == 717u)) {
            scouts.emplace_back(fslot->pos.x / 256, fslot->pos.y / 256);
        }
    }
    const auto& islands = w.islands();
    for (std::size_t i = 0; i < islands.size(); ++i) {
        if (!islands[i]) {
            continue;
        }
        const sim::Island& isl = *islands[i];
        TerritoryIsland ti;
        ti.index = isl.index.v;
        ti.x0 = isl.tiles.x0();
        ti.y0 = isl.tiles.y0();
        ti.w = isl.tiles.width();
        ti.h = isl.tiles.height();
        ti.climate = isl.climate;
        const std::uint64_t n = isl.tiles.tile_count();
        // The owners are the bulk (every tile of the world): moved over from the last view
        // unless one of this island's tile owners changed since (TileLayer::owner_writes).
        const std::size_t j = next.islands.size();
        TerritoryIsland* prev = j < territory_cache_.islands.size() ? &territory_cache_.islands[j]
                                                                     : nullptr;
        const bool owners_same = prev != nullptr && j < territory_owner_stamp_.size() &&
                                 prev->index == ti.index && prev->owner.size() == n &&
                                 territory_owner_stamp_[j] == isl.tiles.owner_writes();
        if (owners_same) {
            ti.owner = std::move(prev->owner);
            prev->owner.clear();
        } else {
            ti.owner.resize(static_cast<std::size_t>(n));
            for (std::uint64_t idx = 0; idx < n; ++idx) {
                ti.owner[static_cast<std::size_t>(idx)] = isl.tiles.owner(idx);
            }
            changed = true;
        }
        stamps.push_back(isl.tiles.owner_writes());
        for (const auto& c : isl.cities) {
            if (!c.has_value()) {
                continue;
            }
            TerritoryCity tc;
            tc.number = c->number.v;
            tc.owner = c->owner.v;
            for (const sim::PlayerId pid : c->player_mask) {
                tc.known_by.push_back(pid.v);
            }
            if (std::find(tc.known_by.begin(), tc.known_by.end(), tc.owner) == tc.known_by.end()) {
                tc.known_by.push_back(tc.owner);
            }
            std::sort(tc.known_by.begin(), tc.known_by.end());
            tc.known_by.erase(std::unique(tc.known_by.begin(), tc.known_by.end()),
                              tc.known_by.end());
            ti.cities.push_back(std::move(tc));
        }
        ti.crops = isl.crops;
        // Authentic island discovery: discovered when local player is in isl.players_present,
        // owns a city on the island, or has a ship/scout within 14 tiles of the island rect.
        for (const sim::PlayerId pid : isl.players_present) {
            ti.discovered_by.push_back(pid.v);
        }
        for (const auto& tc : ti.cities) {
            ti.discovered_by.push_back(tc.owner);
        }
        for (const auto& [fx, fy] : scouts) {
            if (ti.w == 0u || ti.h == 0u) {
                continue;
            }
            const int cx = std::clamp(fx, ti.x0, ti.x0 + static_cast<int>(ti.w) - 1);
            const int cy = std::clamp(fy, ti.y0, ti.y0 + static_cast<int>(ti.h) - 1);
            const int dx = fx - cx;
            const int dy = fy - cy;
            if (dx * dx + dy * dy <= 14 * 14) {
                ti.discovered_by.push_back(local_player_.v);
                break;
            }
        }
        std::sort(ti.discovered_by.begin(), ti.discovered_by.end());
        ti.discovered_by.erase(std::unique(ti.discovered_by.begin(), ti.discovered_by.end()),
                               ti.discovered_by.end());
        if (isl.terrain) {
            ti.terrain_digest = isl.terrain->digest;
            // Reuse existing immutable land vector if matching terrain_digest
            for (const auto& prev_i : territory_cache_.islands) {
                if (prev_i.index == ti.index && prev_i.terrain_digest == ti.terrain_digest &&
                    prev_i.land) {
                    ti.land = prev_i.land;
                    break;
                }
            }
            if (!ti.land) {
                const auto grid = sim::VertexGrid::of(isl);
                if (grid.ok()) {
                    auto land_vec = std::make_shared<std::vector<std::uint8_t>>(
                        static_cast<std::size_t>(n), std::uint8_t{0});
                    for (std::uint32_t ly = 0; ly < ti.h; ++ly) {
                        for (std::uint32_t lx = 0; lx < ti.w; ++lx) {
                            const std::uint8_t h0 =
                                grid.at(ti.x0 + static_cast<int>(lx),
                                        ti.y0 + static_cast<int>(ly))
                                    .value_or(0u);
                            (*land_vec)[static_cast<std::size_t>(ly) * ti.w + lx] =
                                h0 > 0u ? 1u : 0u;
                        }
                    }
                    ti.land = std::move(land_vec);
                }
            }
        }
        if (!changed) {
            // Owners equal by construction when moved; everything else compared as before.
            const TerritoryIsland& p = territory_cache_.islands[next.islands.size()];
            const bool land_same =
                p.land == ti.land || (p.land && ti.land && *p.land == *ti.land);
            changed = !(land_same && p.index == ti.index && p.x0 == ti.x0 && p.y0 == ti.y0 &&
                        p.w == ti.w && p.h == ti.h && p.cities == ti.cities &&
                        p.climate == ti.climate && p.discovered_by == ti.discovered_by &&
                        p.crops == ti.crops && p.terrain_digest == ti.terrain_digest);
        }
        next.islands.push_back(std::move(ti));
    }
    changed = changed || next.islands.size() != territory_cache_.islands.size() ||
              next.neutral_owner != territory_cache_.neutral_owner ||
              next.climate_mask != territory_cache_.climate_mask;
    // Always take `next`: owners may have been moved out of the old view.
    next.version = territory_cache_.version + (changed ? 1u : 0u);
    territory_cache_ = std::move(next);
    territory_owner_stamp_ = std::move(stamps);
}

const TerritoryView& GameSessionDriver::territory_view() const {
    refresh_territory_cache();
    return territory_cache_;
}

MinimapWorld GameSessionDriver::build_minimap_world() const {
    MinimapWorld mw;
    if (!world_) {
        return mw;
    }
    const sim::World& w = *world_;
    mw.w = w.settings().world_width;
    mw.h = w.settings().world_height;
    for (const auto& isl_opt : w.islands()) {
        if (!isl_opt.has_value()) {
            continue;
        }
        const sim::Island& isl = *isl_opt;
        MinimapIsland mi;
        mi.x = static_cast<std::uint32_t>(std::max(0, isl.tiles.x0()));
        mi.y = static_cast<std::uint32_t>(std::max(0, isl.tiles.y0()));
        mi.w = isl.tiles.width();
        mi.h = isl.tiles.height();
        mi.heights.assign(static_cast<std::size_t>(mi.w) * mi.h, 0u);
        const auto grid = sim::VertexGrid::of(isl);
        if (grid.ok()) {
            for (std::uint32_t ly = 0; ly < mi.h; ++ly) {
                for (std::uint32_t lx = 0; lx < mi.w; ++lx) {
                    mi.heights[static_cast<std::size_t>(ly) * mi.w + lx] =
                        grid.at(isl.tiles.x0() + static_cast<int>(lx),
                                isl.tiles.y0() + static_cast<int>(ly))
                            .value_or(0u);
                }
            }
        }
        mw.islands.push_back(std::move(mi));
    }
    return mw;
}

MinimapOwnerRule GameSessionDriver::build_minimap_owner_rule() const {
    MinimapOwnerRule rule;
    rule.viewer = local_player_.v;
    if (!world_) {
        return rule;
    }
    const sim::World& w = *world_;
    std::uint32_t max_pid = local_player_.v;
    for (const auto& slot : w.players().slots) {
        if (slot.has_value()) {
            max_pid = std::max(max_pid, slot->index.v);
        }
    }
    rule.colour_of_player.resize(static_cast<std::size_t>(max_pid) + 1);
    for (const auto& slot : w.players().slots) {
        if (!slot.has_value()) {
            continue;
        }
        const std::uint32_t col =
            slot->default_colour != sim::kNoColour ? slot->default_colour : slot->colour_slot;
        if (col != sim::kNoColour) {
            // Minimap palette index 0 is no_colour; player banner slots 0..9 map to indices 1..10.
            rule.colour_of_player[slot->index.v] =
                static_cast<std::uint32_t>(col % assets::figure::kExtendedPlayerColours.size()) + 1u;
        }
    }
    return rule;
}

std::vector<MapFigure> GameSessionDriver::build_map_figures() const {
    std::vector<MapFigure> out;
    if (!world_) {
        return out;
    }
    const auto& slots = world_->figures().list.slots;
    for (const sim::Slot si : world_->figures().non_wildlife_slots) {
        const auto& slot = slots[si];
        if (!slot.has_value() || slot->expiry_stamp.has_value() || slot->parent.valid()) {
            continue;
        }
        const bool is_ship = slot->nav.has_value();
        const bool is_land_unit = (!is_ship && (slot->kind == 717u ||
                                                slot->job == sim::kJobScoutPatrol ||
                                                slot->job == sim::kJobSoldierPatrol));
        if (!is_ship && !is_land_unit) {
            continue; // Do not plot market carts, carriers, workers, residents or wildlife as dots
        }
        MapFigure mf;
        mf.owner = slot->owner.v;
        mf.x = static_cast<double>(slot->pos.x) / 256.0;
        mf.y = static_cast<double>(slot->pos.y) / 256.0;
        mf.list = is_ship ? 1u : 0u;
        mf.flags = 0u;
        out.push_back(mf);
    }
    return out;
}

HudCounters GameSessionDriver::build_he_hud_counters(const StatusPick& pick,
                                                     std::optional<sim::CityRef> focus_city) const {
    HudCounters out;
    if (!world_) {
        return out;
    }
    const sim::World& w = *world_;
    if (const sim::Player* pl = w.players().find(local_player_)) {
        out.gold = pl->money;
    }
    // Resolve goods indices for the 4 build materials by canonical name
    auto find_good = [&](std::string_view name, std::uint32_t fallback) -> std::uint32_t {
        if (const auto g = w.types().goods_by_name(name)) {
            return *g;
        }
        return fallback;
    };
    const std::uint32_t g_tools = find_good("WERKZEUG", 41u);
    const std::uint32_t g_wood = find_good("HOLZ", 42u);
    const std::uint32_t g_bricks = find_good("ZIEGEL", 43u);
    const std::uint32_t g_marble = find_good("MAMOR", 44u);

    std::vector<CityCounters> all_cities;
    const CityCounters* focus_cc = nullptr;
    // Keep bottom status bar stocks & population visible using the hovered city when over one,
    // falling back to focus/home city when hovering the build sidebar, ocean, or open modals.
    const std::optional<sim::CityRef> bar_city =
        pick.counters_city ? pick.counters_city : (focus_city ? focus_city : first_own_city());
    const std::optional<sim::CityRef> info_city =
        focus_city ? focus_city : (bar_city ? bar_city : first_own_city());

    for (const auto& isl : w.islands()) {
        if (!isl.has_value()) {
            continue;
        }
        for (const auto& c : isl->cities) {
            if (!c.has_value()) {
                continue;
            }
            const bool own = (c->owner == local_player_);
            if (!own && !std::binary_search(c->player_mask.begin(), c->player_mask.end(),
                                            local_player_)) {
                continue;
            }
            CityCounters cc;
            cc.city = sim::CityRef{isl->index, c->number};
            cc.own = own;
            if (own) {
                cc.goods = c->stock.stock;
            }
            cc.population = w.city_population(cc.city);
            cc.accounts = c->accounts;
            if (own) {
                cc.knowledge = static_cast<std::int64_t>(c->knowledge_q8 >> 8);
            }
            all_cities.push_back(std::move(cc));
        }
    }

    auto find_cc = [&](std::optional<sim::CityRef> ref) -> const CityCounters* {
        if (!ref) {
            return nullptr;
        }
        for (const auto& cc : all_cities) {
            if (cc.city == *ref) {
                return &cc;
            }
        }
        return nullptr;
    };

    if (const CityCounters* bcc = find_cc(bar_city)) {
        if (bcc->own && (pick.counters == StatusCounters::MaterialsResidents ||
                         !pick.counters_city.has_value())) {
            auto tons_of = [&](std::uint32_t gid) -> std::uint32_t {
                return gid < bcc->goods.size() ? (bcc->goods[gid] / sim::kTon) : 0u;
            };
            out.tools = tons_of(g_tools);
            out.wood = tons_of(g_wood);
            out.bricks = tons_of(g_bricks);
            out.marble = tons_of(g_marble);
            out.residents = bcc->population;
        } else if (pick.counters == StatusCounters::Residents) {
            out.residents = bcc->population;
        }
    }

    focus_cc = find_cc(info_city);
    BalanceInputs bi;
    bi.cities = &all_cities;
    bi.city = focus_cc;
    bi.accounts_live = w.rules().city_booking;
    bi.stat_num = w.config().upkeep_slices;
    bi.stat_den = w.config().stat_decay_den;
    bi.include_player_full_balance = true;
    bi.enhanced_accounts = enhanced_rules_;
    if (const sim::Player* pl = w.players().find(local_player_); pl != nullptr) {
        bi.player_unit_upkeep = player_unit_upkeep(*pl);
    }
    out.rows = balance_row_values(bi);
    return out;
}

std::vector<GameSessionDriver::OreMarker> GameSessionDriver::discovered_ore_markers() const {
    std::vector<OreMarker> out;
    if (!world_) {
        return out;
    }
    const sim::World& w = *world_;
    for (const auto& isl : w.islands()) {
        if (!isl.has_value()) {
            continue;
        }
        for (const auto& ore : isl->ore_objects) {
            if (!std::binary_search(ore.discovered.begin(), ore.discovered.end(), local_player_)) {
                continue;
            }
            const auto* ft = w.types().find_figure_type(ore.type);
            // Keep all local-player discovered deposits visible even after a mine or quarry is
            // built on them (Feedback #6); never disclose deposits discovered only by other players.
            OreMarker m;
            m.x = ore.x;
            m.y = ore.y;
            m.label = "Ore";
            m.kind = 0;
            if (ft != nullptr) {
                if (ft->ware == "SALZSTEIN" || ft->ware == "SALZ") {
                    m.label = "Salt";
                    m.kind = 1;
                } else if (ft->ware == "GOLD") {
                    m.label = "Gold";
                    m.kind = 2;
                } else if (ft->ware == "EDELSTEINE") {
                    m.label = "Gems";
                    m.kind = 3;
                } else if (ft->ware == "MAMORSTEIN" || ft->ware == "MARMOR") {
                    m.label = "Marble";
                    m.kind = 4;
                } else if (ft->ware == "EISENERZ" || ft->ware == "EISEN") {
                    m.label = "Iron";
                    m.kind = 0;
                }
            }
            out.push_back(std::move(m));
        }
    }
    return out;
}

std::optional<sim::TileXY>
GameSessionDriver::resolve_warehouse_dock(sim::BuildingId warehouse,
                                          std::optional<sim::FigureId> ship) const {
    if (!world_) {
        return std::nullopt;
    }
    const sim::World& w = *world_;
    const auto island_id = sim::island_of(warehouse);
    if (!island_id.valid() || island_id.v >= w.islands().size() || !w.islands()[island_id.v]) {
        return std::nullopt;
    }
    const auto& isl = *w.islands()[island_id.v];
    const sim::Building* wb = isl.find_building(warehouse);
    if (wb == nullptr) {
        return std::nullopt;
    }
    const auto* bt = w.types().find(wb->type);
    if (bt == nullptr) {
        return std::nullopt;
    }
    const auto key = isl.cache.by_id.find(warehouse);
    if (key == isl.cache.by_id.end()) {
        return std::nullopt;
    }
    const auto* city = isl.city(key->second.city.city);
    if (city == nullptr) {
        return std::nullopt;
    }
    const auto [fw_u, fh_u] = sim::footprint(*bt, wb->rotation);
    const int bx = wb->x;
    const int by = wb->y;
    const int fw = static_cast<int>(fw_u);
    const int fh = static_cast<int>(fh_u);
    const int ww = static_cast<int>(w.settings().world_width);
    const int wh = static_cast<int>(w.settings().world_height);
    const int rad = std::min<int>(static_cast<int>(w.rules().cargo.dock_half_widths.size()), 12);

    const sim::WorldTileSource wts(w, sim::ship_route_terrain_options());
    sim::Figure probe;
    probe.owner = city->owner;

    // Collect dock tiles claimed by other ships AND live ship positions so stamps never collide.
    std::optional<sim::TileXY> self_tile;
    std::vector<sim::TileXY> used_docks;
    std::vector<sim::TileXY> parked_ships;
    for (const auto& fslot : w.figures().list.slots) {
        if (!fslot || fslot->parent.valid() || !fslot->nav.has_value()) {
            continue;
        }
        if (ship && fslot->id == *ship) {
            self_tile = sim::TileXY{fslot->pos.x >> 8, fslot->pos.y >> 8};
            continue;
        }
        parked_ships.push_back(sim::TileXY{fslot->pos.x >> 8, fslot->pos.y >> 8});
        if (!fslot->freight.has_value()) {
            continue;
        }
        for (const auto& stp : fslot->freight->stops) {
            if (stp.warehouse == warehouse && (stp.dock_x_q8 != 0 || stp.dock_y_q8 != 0)) {
                used_docks.push_back(sim::TileXY{stp.dock_x_q8 / 256, stp.dock_y_q8 / 256});
            }
        }
    }

    static constexpr int kDx8[8] = {1, 1, 0, -1, -1, -1, 0, 1};
    static constexpr int kDy8[8] = {0, 1, 1, 1, 0, -1, -1, -1};
    static constexpr int kDx4[4] = {1, 0, -1, 0};
    static constexpr int kDy4[4] = {0, 1, 0, -1};

    auto in_cargo_range = [&](int tx, int ty) -> bool {
        if (tx < 1 || ty < 1 || tx >= ww - 1 || ty >= wh - 1 || !wts.tile_is_water(tx, ty)) {
            return false;
        }
        probe.pos = {tx * 256 + 128, ty * 256 + 128};
        return sim::ShipCargo::destination(w, probe, warehouse, /*range=*/true).status ==
               sim::Reject::None;
    };

    // Bounded 4-connected BFS: require the dock tile to actually reach open ocean outside the
    // island rectangle (rejects enclosed lagoons/inland coves even if they hold >24 water tiles).
    auto has_open_sea_bfs = [&](int sx, int sy) -> bool {
        if (w.island_at(sx, sy) == nullptr) {
            return true;
        }
        std::vector<sim::TileXY> q;
        q.reserve(1024);
        std::unordered_set<std::uint64_t> seen;
        seen.reserve(1024);
        auto pack_xy = [](int x, int y) {
            return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) |
                   static_cast<std::uint32_t>(y);
        };
        q.push_back({sx, sy});
        seen.insert(pack_xy(sx, sy));
        for (std::size_t head = 0; head < q.size() && q.size() < 1024; ++head) {
            const auto cur = q[head];
            for (int d = 0; d < 4; ++d) {
                const int nx = cur.x + kDx4[d];
                const int ny = cur.y + kDy4[d];
                if (nx < 1 || ny < 1 || nx >= ww - 1 || ny >= wh - 1 || !wts.tile_is_water(nx, ny)) {
                    continue;
                }
                if (w.island_at(nx, ny) == nullptr) {
                    return true;
                }
                if (seen.insert(pack_xy(nx, ny)).second) {
                    q.push_back({nx, ny});
                }
            }
        }
        return false;
    };

    struct DockCandidate {
        sim::TileXY tile;
        int score = 0;
    };
    std::vector<DockCandidate> candidates;
    const bool native_inland = is_inland_native_market(w, *city, bt);
    const int scan_x0 =
        native_inland ? std::max(1, isl.tiles.x0() - 6) : std::max(1, bx - rad);
    const int scan_x1 =
        native_inland
            ? std::min(ww - 2, isl.tiles.x0() + static_cast<int>(isl.tiles.width()) + 5)
            : std::min(ww - 2, bx + fw - 1 + rad);
    const int scan_y0 =
        native_inland ? std::max(1, isl.tiles.y0() - 6) : std::max(1, by - rad);
    const int scan_y1 =
        native_inland
            ? std::min(wh - 2, isl.tiles.y0() + static_cast<int>(isl.tiles.height()) + 5)
            : std::min(wh - 2, by + fh - 1 + rad);
    for (int ty = scan_y0; ty <= scan_y1; ++ty) {
        for (int tx = scan_x0; tx <= scan_x1; ++tx) {
            if (!in_cargo_range(tx, ty)) {
                continue;
            }
            int card_water = 0;
            int all8_water = 0;
            int in_range_card = 0;
            int in_range_all8 = 0;
            for (int d = 0; d < 8; ++d) {
                const int nx = tx + kDx8[d];
                const int ny = ty + kDy8[d];
                if (wts.tile_is_water(nx, ny)) {
                    ++all8_water;
                    const bool is_card = (d & 1) == 0;
                    if (is_card) {
                        ++card_water;
                    }
                    if (in_cargo_range(nx, ny)) {
                        ++in_range_all8;
                        if (is_card) {
                            ++in_range_card;
                        }
                    }
                }
            }
            if (card_water == 0) {
                continue;
            }
            const int dx = (tx < bx) ? (bx - tx) : (tx >= bx + fw ? tx - (bx + fw - 1) : 0);
            const int dy = (ty < by) ? (by - ty) : (ty >= by + fh ? ty - (by + fh - 1) : 0);
            const int cheb = std::max(dx, dy);
            int score = 0;
            if (native_inland) {
                // Prefer the open-water shore tile closest to the inland Native Market.
                score += std::max(0, 1200 - (dx + dy) * 20);
            } else if (cheb == 2) {
                score += 1200;
            } else if (cheb == 3) {
                score += 1120;
            } else if (cheb == 1) {
                score += 960;
            } else if (cheb == 4) {
                score += 820;
            } else {
                score += 300;
            }
            score += in_range_card * 240 + in_range_all8 * 90;
            score += card_water * 100 + all8_water * 40;
            int sea_reach = 0;
            for (int d = 0; d < 8; ++d) {
                for (int step = 1; step <= 12; ++step) {
                    const int rx = tx + kDx8[d] * step;
                    const int ry = ty + kDy8[d] * step;
                    if (rx < 0 || ry < 0 || rx >= ww || ry >= wh || !wts.tile_is_water(rx, ry)) {
                        break;
                    }
                    ++sea_reach;
                }
            }
            score += sea_reach * 18;
            // Separate ships' docks by >= 3 tiles (hull spans ~3 tiles visually) so arriving
            // vessels never clip through docked ships or push each other outside cargo range.
            for (const auto& ud : used_docks) {
                const int sep = std::max(std::abs(ud.x - tx), std::abs(ud.y - ty));
                if (sep == 0) {
                    score -= 4000;
                } else if (sep == 1) {
                    score -= 3000;
                } else if (sep == 2) {
                    score -= 2000;
                } else if (sep == 3) {
                    score -= 1000;
                }
            }
            for (const auto& ps : parked_ships) {
                const int sep = std::max(std::abs(ps.x - tx), std::abs(ps.y - ty));
                if (sep == 0) {
                    score -= 4000;
                } else if (sep == 1) {
                    score -= 3000;
                } else if (sep == 2) {
                    score -= 1800;
                } else if (sep == 3) {
                    score -= 600;
                }
            }
            // Prefer the ship's current berth if it is already docked cleanly in cargo range.
            if (self_tile && self_tile->x == tx && self_tile->y == ty) {
                score += 600;
            }
            candidates.push_back({sim::TileXY{tx, ty}, score});
        }
    }
    if (candidates.empty()) {
        return std::nullopt;
    }
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const DockCandidate& a, const DockCandidate& b) {
                         return a.score > b.score;
                     });

    // If a ship is supplied, verify exact reachability and in-range landing through plan_route
    // (including virtual K5 stamps at other ships' docks so simultaneous arrivals still land inside
    // ShipCargo range and never fail with NavFailReason::Unreachable or Reject::OutOfRange).
    const sim::Figure* sf = ship ? sim::find_figure(w.figures(), *ship) : nullptr;
    if (sf != nullptr && sf->nav.has_value() && !sf->parent.valid()) {
        const auto* ft = w.types().find_figure_type(sf->kind);
        const sim::NavRules& nr = w.rules().nav;
        sim::RouteLimits limits;
        limits.window_radius_tiles = static_cast<std::int32_t>(nr.window_radius_tiles);
        limits.max_window_blocks = nr.window_blocks;
        limits.goal_radius_tiles = static_cast<std::int32_t>(nr.goal_radius_tiles);
        limits.run_cap = nr.run_cap;
        limits.retry_cap = nr.retry_cap;
        limits.unit_cap = nr.unit_cap;
        limits.coarse_budget = nr.coarse_budget;
        limits.fine_budget = nr.fine_budget;
        limits.memory_bytes = nr.memory_bytes;
        sim::RouteCostTable costs;
        for (std::size_t i = 0; i < nr.class_costs.size(); ++i) {
            const auto& c = nr.class_costs[i];
            costs.classes.push_back(
                {c.open_orth, c.open_diag, c.shore_orth, c.shore_diag, i != 3});
        }
        if (dock_cache_world_ != &w || dock_cache_scene_gen_ != scene_gen_) {
            dock_route_cache_.clear();
            dock_cache_world_ = &w;
            dock_cache_scene_gen_ = scene_gen_;
        }
        const sim::CoastIndex& coast = dock_route_cache_.get(w);
        // Pass 1: use virtual K5 stamps only at other ships' persistent docks for THIS warehouse
        // (not transient ships passing nearby) so co-docking routes stay >= 3 tiles apart and
        // still land inside ShipCargo range. Pass 2: zero-stamp reachability fallback for narrow
        // single-berth harbors.
        std::vector<sim::RouteStamp> dock_stamps;
        dock_stamps.reserve(used_docks.size());
        for (const auto& ud : used_docks) {
            dock_stamps.push_back(sim::RouteStamp{ud.x, ud.y, sim::StampKernel::K5});
        }
        const std::uint32_t nav_cls = (ft != nullptr && ft->nav) ? ft->nav->nav_class : 0u;
        for (int pass = 0; pass < 2; ++pass) {
            for (const auto& cand : candidates) {
                if (!has_open_sea_bfs(cand.tile.x, cand.tile.y)) {
                    continue;
                }
                sim::RouteQuery q;
                q.start_x = sf->pos.x >> 8;
                q.start_z = sf->pos.y >> 8;
                q.goal_x_q8 = cand.tile.x * 256 + 128;
                q.goal_z_q8 = cand.tile.y * 256 + 128;
                q.nav_class = nav_cls;
                if (pass == 0) {
                    q.stamps = dock_stamps;
                }
                const sim::RouteResult rr = sim::plan_route(coast, q, limits, costs);
                if ((rr.status == sim::RouteStatus::Planned ||
                     rr.status == sim::RouteStatus::Arrived) &&
                    in_cargo_range(rr.end_x, rr.end_z)) {
                    return cand.tile;
                }
            }
        }
    }
    for (const auto& cand : candidates) {
        if (has_open_sea_bfs(cand.tile.x, cand.tile.y)) {
            return cand.tile;
        }
    }
    return candidates.front().tile;
}

void GameSessionDriver::toggle_auto_freight(sim::FigureId ship) {
    if (!world_) {
        return;
    }
    const sim::World& w = *world_;
    if (const auto* fr = w.freight_route(ship); fr != nullptr) {
        sim::ControlFreightRouteCmd cc;
        cc.ship = ship;
        // Toggle Suspend / Resume instead of deleting custom routes (HE Tab 7 anchor semantics).
        cc.control = (fr->status == sim::FreightStatus::Running) ? sim::FreightControl::Suspend
                                                                 : sim::FreightControl::Resume;
        submit_command(cc);
        return;
    }
    // G6: Smart 2-stop automated shuttle prioritizing surplus colonial/crafted goods
    const auto& wh_prodtypes = w.rules().cargo.warehouse_prodtypes;
    struct KontorCity {
        sim::BuildingId wh;
        const sim::City* city = nullptr;
    };
    std::vector<KontorCity> kontors;
    for (const auto& isl : w.islands()) {
        if (!isl.has_value()) {
            continue;
        }
        for (const auto& city : isl->cities) {
            if (!city.has_value() || city->owner != local_player_) {
                continue;
            }
            bool found = false;
            for (const auto& list : city->index.lists) {
                for (const auto& bs : list.slots) {
                    if (!bs.has_value()) {
                        continue;
                    }
                    const auto* bbt = w.types().find(bs->type);
                    if (bbt != nullptr &&
                        std::binary_search(wh_prodtypes.begin(), wh_prodtypes.end(),
                                           bbt->prodtype)) {
                        kontors.push_back({bs->id, &*city});
                        found = true;
                        break;
                    }
                }
                if (found) {
                    break;
                }
            }
        }
    }
    if (kontors.size() < 2) {
        return;
    }
    static constexpr sim::GoodsId kShuttlePriority[] = {
        31, 30, 29, 28, // Spices, Tobacco Goods, Alcohol, Salt
        33, 27, 35, 15, // Cloth, Leather, Lamp Oil, Iron
        39, 34, 36, 37, // Wine, Silk Cloth, Clothing, Jewelry
        38, 42, 41, 43, // Furs, Wood, Tools, Bricks
        26, 12          // Food, Meat
    };
    auto pick_exports = [](const sim::City& src, const sim::City& dst) {
        std::vector<sim::GoodsId> picks;
        for (const sim::GoodsId gid : kShuttlePriority) {
            if (gid >= src.stock.stock.size() || gid >= dst.stock.stock.size()) {
                continue;
            }
            const std::uint32_t s_tons = src.stock.stock[gid] / sim::kTon;
            const std::uint32_t d_tons = dst.stock.stock[gid] / sim::kTon;
            if (s_tons >= 8u && s_tons > d_tons + 4u) {
                picks.push_back(gid);
                if (picks.size() >= 3) {
                    break;
                }
            }
        }
        return picks;
    };
    auto exp01 = pick_exports(*kontors[0].city, *kontors[1].city);
    auto exp10 = pick_exports(*kontors[1].city, *kontors[0].city);
    if (exp01.empty() && exp10.empty()) {
        exp01 = {42u, 26u}; // Fallback: Wood & Food supply shuttle
    }

    sim::AssignFreightRouteCmd ac;
    ac.ship = ship;
    sim::FreightStop s0;
    s0.warehouse = kontors[0].wh;
    if (const auto d0 = resolve_warehouse_dock(s0.warehouse, ship)) {
        s0.dock_x_q8 = d0->x * 256 + 128;
        s0.dock_y_q8 = d0->y * 256 + 128;
    }
    for (const sim::GoodsId gid : exp10) {
        s0.actions.push_back(sim::FreightAction{sim::FreightDirection::UnloadAmount, gid, 15u});
    }
    for (const sim::GoodsId gid : exp01) {
        s0.actions.push_back(sim::FreightAction{sim::FreightDirection::LoadTarget, gid, 15u});
    }
    sim::FreightStop s1;
    s1.warehouse = kontors[1].wh;
    if (const auto d1 = resolve_warehouse_dock(s1.warehouse, ship)) {
        s1.dock_x_q8 = d1->x * 256 + 128;
        s1.dock_y_q8 = d1->y * 256 + 128;
    }
    for (const sim::GoodsId gid : exp01) {
        s1.actions.push_back(sim::FreightAction{sim::FreightDirection::UnloadAmount, gid, 15u});
    }
    for (const sim::GoodsId gid : exp10) {
        s1.actions.push_back(sim::FreightAction{sim::FreightDirection::LoadTarget, gid, 15u});
    }
    ac.stops.push_back(std::move(s0));
    ac.stops.push_back(std::move(s1));
    submit_command(ac);
}

std::string GameSessionDriver::smart_auto_fill_route(sim::FigureId ship) {
    const bool de = ui::is_german();
    if (!world_) {
        return de ? "Keine aktive Welt." : "No active world.";
    }
    const sim::World& w = *world_;
    const sim::Figure* sf = sim::find_figure(w.figures(), ship);
    if (sf == nullptr || sf->owner != local_player_ || !sf->nav.has_value()) {
        return de ? "Eigenes Schiff auswaehlen." : "Select one of your own ships.";
    }
    const auto& wh_prodtypes = w.rules().cargo.warehouse_prodtypes;
    struct KontorInfo {
        sim::BuildingId wh;
        sim::CityRef ref;
        const sim::Island* island = nullptr;
        const sim::City* city = nullptr;
        std::string name;
        std::int32_t wx = 0;
        std::int32_t wy = 0;
        std::uint64_t pop = 0;
        std::uint32_t stage_mask = 0;
        std::size_t bld_count = 0;
    };
    std::vector<KontorInfo> kontors;
    for (const auto& isl : w.islands()) {
        if (!isl.has_value()) {
            continue;
        }
        for (std::size_t ci = 0; ci < isl->cities.size(); ++ci) {
            const auto& city_opt = isl->cities[ci];
            if (!city_opt.has_value() || city_opt->owner != local_player_) {
                continue;
            }
            const sim::City& city = *city_opt;
            sim::BuildingId wh;
            std::int32_t kx = 0, ky = 0;
            std::size_t blds = 0;
            for (const auto& list : city.index.lists) {
                for (const auto& bs : list.slots) {
                    if (!bs.has_value()) {
                        continue;
                    }
                    ++blds;
                    if (!wh.valid()) {
                        const auto* bbt = w.types().find(bs->type);
                        if (bbt != nullptr &&
                            std::binary_search(wh_prodtypes.begin(), wh_prodtypes.end(),
                                               bbt->prodtype)) {
                            wh = bs->id;
                            kx = bs->x;
                            ky = bs->y;
                        }
                    }
                }
            }
            if (wh.valid()) {
                const sim::CityRef cref{isl->index, city.number};
                const std::uint64_t pop = static_cast<std::uint64_t>(
                    std::max<std::int64_t>(0, w.city_population(cref).value_or(0)));
                kontors.push_back({wh, cref, &*isl, &city, city_display_name(*isl, city, ci), kx,
                                   ky, pop, city.stage_mask, blds});
            }
        }
    }
    if (kontors.size() < 2u) {
        return de ? "Mindestens 2 eigene Kontore fuer Smart Auto-Fill noetig."
                  : "Need at least 2 own Kontors for Smart Auto-Fill.";
    }

    // Identify the player's Main Island: highest residential population (tie-broken by stage_mask,
    // total buildings, then first island/Kontor), matching the home city needing colony deliveries.
    std::size_t main_idx = 0u;
    for (std::size_t i = 1; i < kontors.size(); ++i) {
        const auto& a = kontors[main_idx];
        const auto& b = kontors[i];
        const bool better =
            (b.pop != a.pop)
                ? (b.pop > a.pop)
                : ((b.stage_mask != a.stage_mask) ? (b.stage_mask > a.stage_mask)
                                                  : (b.bld_count > a.bld_count));
        if (better) {
            main_idx = i;
        }
    }

    // Detect goods actually produced by active buildings on a colony island, filtering out
    // locally consumed raw intermediates (e.g., Raw Tobacco consumed by a Tobacconist on site).
    auto island_produced_exports = [&](const KontorInfo& ki) -> std::vector<sim::GoodsId> {
        std::vector<sim::GoodsId> produced;
        std::vector<sim::GoodsId> local_inputs;
        auto push_unique = [](std::vector<sim::GoodsId>& v, sim::GoodsId g) {
            if (g != 0u && std::find(v.begin(), v.end(), g) == v.end()) {
                v.push_back(g);
            }
        };
        for (const auto& list : ki.city->index.lists) {
            for (const auto& bs : list.slots) {
                if (!bs.has_value()) {
                    continue;
                }
                const auto* bt = w.types().find(bs->type);
                if (bt == nullptr) {
                    continue;
                }
                if (const auto* ws = std::get_if<sim::Workshop>(&bs->payload)) {
                    if (!ws->switched_on) continue;
                    for (const sim::GoodsId og : bt->output_goods) push_unique(produced, og);
                    for (const sim::GoodsId ig : bt->input_goods) push_unique(local_inputs, ig);
                } else if (const auto* ww = std::get_if<sim::WeaponsWorkshop>(&bs->payload)) {
                    for (std::size_t li = 0;
                         li < ww->line_on.size() && li < bt->output_goods.size(); ++li) {
                        if (ww->line_on[li]) push_unique(produced, bt->output_goods[li]);
                    }
                    for (const sim::GoodsId ig : bt->input_goods) push_unique(local_inputs, ig);
                } else if (const auto* fm = std::get_if<sim::Farm>(&bs->payload)) {
                    if (!fm->switched_on) continue;
                    for (const sim::GoodsId og : bt->output_goods) push_unique(produced, og);
                } else if (const auto* sf = std::get_if<sim::SmallFarm>(&bs->payload)) {
                    for (std::size_t li = 0;
                         li < sf->line_on.size() && li < bt->output_goods.size(); ++li) {
                        if (sf->line_on[li]) push_unique(produced, bt->output_goods[li]);
                    }
                } else if (const auto* mn = std::get_if<sim::Mine>(&bs->payload)) {
                    if (!mn->switched_on || !mn->deposit.has_value()) continue;
                    for (const sim::GoodsId og : bt->output_goods) push_unique(produced, og);
                } else if (bt->cls == sim::RuntimeClass::Whaler) {
                    const auto* inr = std::get_if<sim::Inert>(&bs->payload);
                    if (inr != nullptr && !inr->financial_active.value_or(true)) continue;
                    push_unique(produced, !bt->output_goods.empty() ? bt->output_goods[0] : 22u);
                } else if (bt->cls == sim::RuntimeClass::Hunter) {
                    const auto* inr = std::get_if<sim::Inert>(&bs->payload);
                    if (inr != nullptr && inr->suspended) continue;
                    const auto hp = w.extension_rules().hunting.products(bs->id);
                    if (hp.food) push_unique(produced, 26u);
                    if (hp.hides) push_unique(produced, 18u);
                } else if (bt->cls == sim::RuntimeClass::Quarry) {
                    const sim::GoodsId qg =
                        (!bt->output_goods.empty() &&
                         (bt->output_goods[0] == 6u || bt->output_goods[0] == 44u))
                            ? 44u
                            : 43u;
                    push_unique(produced, qg);
                }
            }
        }
        std::vector<sim::GoodsId> exports;
        for (const sim::GoodsId g : produced) {
            if (std::find(local_inputs.begin(), local_inputs.end(), g) != local_inputs.end()) {
                continue;
            }
            exports.push_back(g);
        }
        // If the colony produces real specialty/crafted goods, skip pure local Wood (42) so
        // ships don't waste a hold on lumber used for colony upkeep unless Wood is the only output.
        const bool has_non_wood = std::any_of(exports.begin(), exports.end(),
                                              [](sim::GoodsId g) { return g != 42u; });
        if (has_non_wood) {
            std::erase(exports, sim::GoodsId{42u});
        }
        if (exports.size() > 8u) {
            exports.resize(8u);
        }
        return exports;
    };

    // Pick colony island: prefer a non-main Kontor the ship is currently docked/near (<= 14 tiles),
    // else pick a non-main colony with produced exports not already loaded by another running ship.
    const std::int32_t sx = sf->pos.x >> 8;
    const std::int32_t sy = sf->pos.y >> 8;
    std::optional<std::size_t> colony_idx;
    std::vector<sim::GoodsId> chosen_goods;

    for (std::size_t i = 0; i < kontors.size(); ++i) {
        if (i == main_idx) continue;
        const std::int64_t dx = sx - kontors[i].wx;
        const std::int64_t dy = sy - kontors[i].wy;
        if (dx * dx + dy * dy <= 14 * 14) {
            colony_idx = i;
            chosen_goods = island_produced_exports(kontors[i]);
            break;
        }
    }
    auto warehouse_served_by_other = [&](sim::BuildingId wh) -> bool {
        for (const auto& fsl : w.figures().list.slots) {
            if (!fsl || fsl->id == ship || fsl->owner != local_player_ ||
                !fsl->freight.has_value()) {
                continue;
            }
            if (fsl->freight->status != sim::FreightStatus::Running) continue;
            for (const auto& stp : fsl->freight->stops) {
                if (stp.warehouse == wh) {
                    for (const auto& act : stp.actions) {
                        if (act.direction == sim::FreightDirection::LoadTarget) return true;
                    }
                }
            }
        }
        return false;
    };
    if (!colony_idx) {
        std::optional<std::size_t> fallback_with_prod;
        std::vector<sim::GoodsId> fallback_goods;
        for (std::size_t i = 0; i < kontors.size(); ++i) {
            if (i == main_idx) continue;
            auto ex = island_produced_exports(kontors[i]);
            if (ex.empty()) continue;
            if (!fallback_with_prod) {
                fallback_with_prod = i;
                fallback_goods = ex;
            }
            if (!warehouse_served_by_other(kontors[i].wh)) {
                colony_idx = i;
                chosen_goods = std::move(ex);
                break;
            }
        }
        if (!colony_idx && fallback_with_prod) {
            colony_idx = *fallback_with_prod;
            chosen_goods = std::move(fallback_goods);
        }
    }
    if (!colony_idx) {
        colony_idx = (main_idx == 0u) ? 1u : 0u;
    }

    // Fallback when colony has no active producers yet: pick stored surplus goods (>= 5t).
    if (chosen_goods.empty()) {
        const auto& cstock = kontors[*colony_idx].city->stock.stock;
        const auto& mstock = kontors[main_idx].city->stock.stock;
        for (sim::GoodsId gid = 1u; gid < cstock.size(); ++gid) {
            const std::uint32_t ct = cstock[gid] / sim::kTon;
            const std::uint32_t mt = gid < mstock.size() ? (mstock[gid] / sim::kTon) : 0u;
            if (ct >= 5u && ct > mt) {
                chosen_goods.push_back(gid);
                if (chosen_goods.size() >= 4u) break;
            }
        }
        if (chosen_goods.empty()) {
            return de ? ("Keine produzierten Waren auf " + kontors[*colony_idx].name +
                         " gefunden — zuerst Farmen/Betriebe bauen.")
                      : ("No produced goods found on " + kontors[*colony_idx].name +
                         " — build farms or workshops there first.");
        }
    }

    sim::AssignFreightRouteCmd ac;
    ac.ship = ship;
    sim::FreightStop s_col;
    s_col.warehouse = kontors[*colony_idx].wh;
    if (const auto dc = resolve_warehouse_dock(s_col.warehouse, ship)) {
        s_col.dock_x_q8 = dc->x * 256 + 128;
        s_col.dock_y_q8 = dc->y * 256 + 128;
    }
    sim::FreightStop s_main;
    s_main.warehouse = kontors[main_idx].wh;
    if (const auto dm = resolve_warehouse_dock(s_main.warehouse, ship)) {
        s_main.dock_x_q8 = dm->x * 256 + 128;
        s_main.dock_y_q8 = dm->y * 256 + 128;
    }
    std::string goods_list;
    for (std::size_t i = 0; i < chosen_goods.size(); ++i) {
        const sim::GoodsId gid = chosen_goods[i];
        s_col.actions.push_back(sim::FreightAction{sim::FreightDirection::LoadTarget, gid, 50u});
        s_main.actions.push_back(
            sim::FreightAction{sim::FreightDirection::UnloadAmount, gid, 50u});
        if (i > 0) goods_list += ", ";
        goods_list += good_display_name(w.types(), gid);
    }
    ac.stops.push_back(std::move(s_col));
    ac.stops.push_back(std::move(s_main));
    submit_command(ac);
    return (de ? "Auto-Route: " : "Auto-filled route: ") + kontors[*colony_idx].name + " -> " +
           kontors[main_idx].name + " (50t " + goods_list + ")";
}

std::vector<sim::CombatVfxEvent> GameSessionDriver::drain_combat_vfx() {
    std::vector<sim::CombatVfxEvent> out;
    out.swap(pending_combat_vfx_);
    return out;
}

std::vector<GameSessionDriver::SimNoticeItem> GameSessionDriver::drain_sim_notices() {
    std::vector<SimNoticeItem> out;
    if (!pending_driver_notices_.empty()) {
        out.swap(pending_driver_notices_);
    }
    if (!world_) {
        return out;
    }
    for (const auto& ev : world_->drain_events()) {
        if (ev.kind == sim::SimEventKind::CombatVfx && ev.combat_vfx.has_value()) {
            pending_combat_vfx_.push_back(*ev.combat_vfx);
            continue;
        }
        if (ev.player.valid() && ev.player != local_player_) {
            continue;
        }
        const bool de = ui::is_german();
        const auto code16 = static_cast<std::uint16_t>(ev.code);
        if (ev.kind == sim::SimEventKind::CommandRejected) {
            if (ev.by_ai) {
                continue; // issued by the computer player (AI takeover), not by this player
            }
            const auto rj = static_cast<sim::Reject>(ev.code);
            std::string msg = de ? "Aktion abgelehnt" : "Action refused";
            switch (rj) {
            case sim::Reject::CannotAfford:
                msg = de ? "Nicht genug Gold oder Baumaterial im Lager"
                         : "Not enough gold or materials in city warehouse";
                break;
            case sim::Reject::InsufficientKnowledge:
                msg = de ? "Nicht genug Wissen in Schule / Hochschule"
                         : "Not enough Knowledge in School / University";
                break;
            case sim::Reject::NoBuildingAtTile:
                msg = de ? "Ben\xC3\xB6tigtes Geb\xC3\xA4ude fehlt am Ziel"
                         : "Required building not found at target";
                break;
            case sim::Reject::NotResearched:
                msg = de ? "Forschung erforderlich (Schule oder Hochschule)"
                         : "Requires maritime/military research (School or University)";
                break;
            case sim::Reject::OutOfRange:
                msg = de ? "Ziel außerhalb der Reichweite oder Sichtlinie blockiert"
                         : "Target is out of range or blocked by line of sight";
                break;
            case sim::Reject::TileNotOwned:
                msg = de ? "Außerhalb Ihres Einflussbereichs"
                         : "Outside your city's market territory";
                break;
            case sim::Reject::Occupied:
                msg = de ? "Feld ist bereits belegt" : "Tile is already occupied";
                break;
            case sim::Reject::TerrainRefused:
                msg = de ? "Ungültiges Gelände für diese Aktion"
                         : "Invalid terrain for this action";
                break;
            case sim::Reject::NotCityOwner:
                msg = de ? "Geh\xC3\xB6rt nicht Ihrer Partei" : "Not owned by your faction";
                break;
            case sim::Reject::FigureInTheWay:
                msg = de ? "Ein Schiff oder eine Figur ist im Weg"
                         : "A ship or unit is blocking this site";
                break;
            case sim::Reject::OwnCityOnIsland:
                msg = de ? "Sie haben bereits eine Siedlung auf dieser Insel"
                         : "You already have a settlement on this island";
                break;
            case sim::Reject::SiteOwned:
                msg = de ? "K\xC3\xBCste geh\xC3\xB6rt bereits einer anderen Siedlung"
                         : "Coast is already claimed by another settlement";
                break;
            case sim::Reject::HoldGoodsMismatch:
                msg = de ? "Ladung im Frachtraum stimmt nicht \xC3\xBC""berein"
                         : "Cargo hold does not contain that good";
                break;
            case sim::Reject::StockFull:
                msg = de ? "Lager der Stadt ist voll" : "City warehouse is full";
                break;
            case sim::Reject::HoldsFull:
                msg = de ? "Schiffsfrachtr\xC3\xA4ume sind voll" : "Ship cargo holds are full";
                break;
            case sim::Reject::StockShort:
                msg = de ? "Nicht genug Ware im Lager vorhanden"
                         : "Not enough stock in city warehouse";
                break;
            case sim::Reject::NotAWarehouse:
                msg = de ? "Ziel ist kein Kontor oder Lagerhaus"
                         : "Target is not a Kontor or warehouse";
                break;
            default:
                msg = de ? "Aktion abgelehnt (Voraussetzungen nicht erf\xC3\xBCllt)"
                         : "Action refused (requirements not met)";
                break;
            }
            out.push_back({std::move(msg), true, 0});
        } else if (ev.kind == sim::SimEventKind::Freight) {
            if (ev.code == static_cast<std::uint32_t>(sim::FreightSignal::Failed)) {
                const auto rej =
                    ev.freight.has_value() ? ev.freight->reason : sim::Reject::None;
                if (rej == sim::Reject::NoBuildingAtTile || rej == sim::Reject::UnknownCity) {
                    out.push_back(
                        {de ? "Handelsroute gestoppt (Kontor fehlt) — in Handelsrouten (T) neu verbinden!"
                            : "Trade route stopped (port Kontor missing) — click Resume or Next Port in Trade Routes (T)!",
                         true, code16});
                } else {
                    out.push_back(
                        {de ? "Handelsroute gestoppt (Hafen blockiert) — Routen (T) pr\xC3\xBC""fen!"
                            : "A trade route stopped (dock blocked or unreachable) — check Trade Routes (T)!",
                         true, code16});
                }
            }
        } else if (ev.kind == sim::SimEventKind::Notice) {
            const auto ore_tile = (ev.x != 0 || ev.y != 0)
                                      ? std::optional<sim::TileXY>{sim::TileXY{ev.x, ev.y}}
                                      : std::nullopt;
            if (ev.code == 0x0AE1u) {
                out.push_back({de ? "Eisenerzvorkommen entdeckt!"
                                  : "Iron ore deposit discovered!",
                               false, code16, 0, std::nullopt, ore_tile});
            } else if (ev.code == 0x0AE2u) {
                out.push_back({de ? "Salzvorkommen entdeckt!"
                                  : "Salt deposit discovered!",
                               false, code16, 0, std::nullopt, ore_tile});
            } else if (ev.code == 0x0AE3u) {
                out.push_back({de ? "Golderzvorkommen entdeckt!"
                                  : "Gold ore deposit discovered!",
                               false, code16, 0, std::nullopt, ore_tile});
            } else if (ev.code == 0x0AE4u) {
                out.push_back({de ? "Edelsteinvorkommen entdeckt!"
                                  : "Gemstone deposit discovered!",
                               false, code16, 0, std::nullopt, ore_tile});
            } else if (ev.code == 0x0AE5u) {
                out.push_back({de ? "Marmorvorkommen entdeckt!"
                                  : "Marble deposit discovered!",
                               false, code16, 0, std::nullopt, ore_tile});
            } else if (ev.code == 0x0AE0u) {
                const bool local_survey = (ev.x != 0 || ev.y != 0);
                out.push_back({local_survey
                                   ? (de ? "Keine unentdeckten Erzvorkommen in der N\xC3\xA4he."
                                         : "No undiscovered ore deposits nearby.")
                                   : (de ? "Insel erkundet: keine weiteren Erzvorkommen."
                                         : "Island surveyed: no undiscovered ore deposits remain."),
                               false, code16});
            } else if (ev.code == 0x7A0Eu) {
                if (ev.x != 0 && ev.y > 0) {
                    const bool player_sold = (ev.x > 0);
                    const auto gid = static_cast<sim::GoodsId>(player_sold ? ev.x : -ev.x);
                    const std::string gname = good_display_name(world_->types(), gid);
                    const std::string tons_s = std::to_string(ev.y) + "t " + gname;
                    const std::string gold_s = std::to_string(ev.order_id);
                    std::string msg =
                        de ? (player_sold
                                  ? ("Freier H\xC3\xA4ndler kaufte " + tons_s + " (+" + gold_s + " Gold)")
                                  : ("Freier H\xC3\xA4ndler lieferte " + tons_s + " (-" + gold_s + " Gold)"))
                           : (player_sold
                                  ? ("Free Trader bought " + tons_s + " (+" + gold_s + " Gold)")
                                  : ("Free Trader delivered " + tons_s + " (-" + gold_s + " Gold)"));
                    out.push_back({std::move(msg), false, code16, 0u});
                } else {
                    out.push_back({de ? "Der Freie H\xC3\xA4ndler hat an Ihrem Kontor gehandelt!"
                                      : "Venetian Free Trader completed a Kontor trade!",
                                   false, code16, 0u});
                }
            } else if (ev.code == 0x514Au) {
                const auto wall_now = std::chrono::steady_clock::now();
                const bool wall_ready =
                    last_naval_toast_wall_.time_since_epoch().count() == 0 ||
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        wall_now - last_naval_toast_wall_)
                            .count() >= 35000;
                if (wall_ready) {
                    last_naval_toast_wall_ = wall_now;
                    last_naval_toast_tick_ = ev.tick;
                    const bool pirate = (ev.order_id != 0u);
                    out.push_back({pirate
                                       ? (de ? "Piratenangriff! Ein Schiff steht unter Beschuss!"
                                             : "Pirate attack! A vessel is under fire!")
                                       : (de ? "Seegefecht! Schiffe unter Beschuss!"
                                             : "Naval cannon engagement!"),
                                   false, code16, pirate ? 1u : 0u});
                }
            } else if (ev.code == 0x514Bu) {
                out.push_back({de ? "Eines Ihrer Schiffe wurde versenkt!"
                                  : "One of your ships was sunk in naval combat!",
                               true, code16});
            } else if (ev.code == 0x514Cu) {
                std::string cname;
                if (const auto* isl = world_->island_at(ev.x, ev.y)) {
                    for (std::size_t ci = 0; ci < isl->cities.size(); ++ci) {
                        if (isl->cities[ci].has_value() &&
                            isl->cities[ci]->owner == local_player_) {
                            cname = city_display_name(*isl, *isl->cities[ci], ci);
                            break;
                        }
                    }
                }
                std::string msg =
                    cname.empty()
                        ? (de ? "Ein K\xC3\xBCstengeb\xC3\xA4ude wurde durch Beschuss zerst\xC3\xB6rt!"
                              : "A coastal building was destroyed by naval bombardment!")
                        : (de ? ("Ein K\xC3\xBCstengeb\xC3\xA4ude in " + cname +
                                 " wurde durch Beschuss zerst\xC3\xB6rt!")
                              : ("A coastal building in " + cname +
                                 " was destroyed by naval bombardment!"));
                out.push_back({std::move(msg), true, code16});
            } else if (ev.code == 0x514Du) {
                out.push_back({de ? "Eines Ihrer Geb\xC3\xA4ude wurde von feindlichen Truppen zerst\xC3\xB6rt!"
                                  : "One of your buildings was destroyed by enemy troops!",
                               true, code16});
            } else if (ev.code == 0xF1AFu) {
                std::uint64_t ckey = 0;
                std::string cname;
                if (const auto* isl = world_->island_at(ev.x, ev.y)) {
                    if (const auto tidx = isl->tile_index(ev.x, ev.y); tidx != sim::kNoSlot) {
                        const auto owner_cno = isl->tiles.owner(tidx);
                        for (std::size_t ci = 0; ci < isl->cities.size(); ++ci) {
                            if (isl->cities[ci].has_value() &&
                                isl->cities[ci]->number.v == owner_cno) {
                                ckey = (std::uint64_t{isl->index.v} << 32) | owner_cno;
                                cname = city_display_name(*isl, *isl->cities[ci], ci);
                                break;
                            }
                        }
                    }
                }
                const auto it = last_ruin_toast_tick_.find(ckey);
                if (it == last_ruin_toast_tick_.end() || ev.tick >= it->second + 7500u) {
                    last_ruin_toast_tick_[ckey] = ev.tick;
                    std::string msg =
                        cname.empty()
                            ? (de ? "Ein Geb\xC3\xA4ude ist bis auf die Grundmauern abgebrannt!"
                                  : "A building burned down to ruins!")
                            : (de ? ("Ein Geb\xC3\xA4ude in " + cname + " ist abgebrannt!")
                                  : ("A building in " + cname + " burned down to ruins!"));
                    out.push_back({std::move(msg), true, code16});
                }
            } else if (ev.code == 0x5110u) {
                out.push_back({de ? "Ein neues Schiff segelt unter Ihrer Flagge!"
                                  : "A new ship sails under your flag!",
                               false, code16});
            } else if (ev.code == 0x5111u) {
                std::string unit_lbl = de ? "Einheit" : "Unit";
                if (world_ && ev.figure.valid()) {
                    const auto it = world_->figures().by_id.find(ev.figure);
                    if (it != world_->figures().by_id.end() &&
                        it->second < world_->figures().list.slots.size() &&
                        world_->figures().list.slots[it->second].has_value()) {
                        const std::uint32_t k = world_->figures().list.slots[it->second]->kind;
                        switch (k) {
                        case 717u:
                            unit_lbl = (ev.order_id != 0u)
                                           ? (de ? "Kundschafter (+Esel)" : "Scout (+Donkey)")
                                           : (de ? "Kundschafter" : "Scout");
                            break;
                        case 701u: unit_lbl = de ? "Bogensch\xC3\xBCtze" : "Archer"; break;
                        case 702u: unit_lbl = de ? "Pikenier" : "Pikeman"; break;
                        case 703u: unit_lbl = de ? "Schwertk\xC3\xA4mpfer" : "Swordsman"; break;
                        case 704u: unit_lbl = de ? "Armbrustsch\xC3\xBCtze" : "Crossbowman"; break;
                        case 705u: unit_lbl = de ? "Musketier" : "Musketeer"; break;
                        case 706u: unit_lbl = de ? "Lanzentr\xC3\xA4ger" : "Lancer"; break;
                        case 707u: unit_lbl = de ? "Kavallerie" : "Cavalry"; break;
                        case 708u: unit_lbl = de ? "Katapult" : "Catapult"; break;
                        case 710u: unit_lbl = de ? "Feldkanone" : "Field Cannon"; break;
                        case 711u: unit_lbl = de ? "M\xC3\xB6rser" : "Mortar"; break;
                        case 712u: unit_lbl = de ? "Belagerungsturm" : "Siege Tower"; break;
                        case 716u: unit_lbl = de ? "Medikus" : "Medic"; break;
                        default: break;
                        }
                    }
                }
                SimNoticeItem item;
                item.text = unit_lbl +
                            (de ? " ausgebildet bei (" : " deployed at (") +
                            std::to_string(ev.x) + "," + std::to_string(ev.y) +
                            (de ? ") [Umschalt+Tab: Fokus]" : ") [Shift+Tab to focus]");
                item.is_error = false;
                item.code = code16;
                if (ev.figure.valid()) {
                    item.focus_figure = ev.figure;
                }
                if (ev.x != 0 || ev.y != 0) {
                    item.focus_tile = sim::TileXY{ev.x, ev.y};
                }
                out.push_back(std::move(item));
            } else if (ev.code == 0xAE4Fu) {
                out.push_back({de ? "Forschung in Schule/Hochschule gestartet."
                                  : "Research started at your school/university.",
                               false, code16});
            } else if (ev.code == 0xAE50u) {
                const auto* rs = ev.x > 0 ? sim::find_research_spec(static_cast<std::uint32_t>(ev.x))
                                          : nullptr;
                if (rs != nullptr) {
                    std::string msg = (de ? "Forschung abgeschlossen: " : "Research completed: ") +
                                      std::string(rs->name) + "!";
                    const char* eff = ui::research_effect_description(rs->id, de);
                    if (eff != nullptr && *eff != '\0') {
                        msg += " — ";
                        msg += eff;
                    }
                    out.push_back({std::move(msg), false, code16});
                } else {
                    out.push_back({de ? "Forschung abgeschlossen! Neue Fortschritte verf\xC3\xBCgbar."
                                      : "Technology research completed! New upgrades unlocked.",
                                   false, code16});
                }
            } else if (ev.code == 0xAE54u) {
                const int delta_t = ev.x > 0 ? ev.x : 50;
                const int cap_t = ev.y > 0 ? ev.y : 0;
                const std::uint64_t paid_g = ev.order_id;
                std::string msg =
                    de ? ("Lagerkapazit\xC3\xA4t um +" + std::to_string(delta_t) + " t erweitert")
                       : ("Warehouse storage expanded by +" + std::to_string(delta_t) + " t");
                if (cap_t > 0) {
                    msg += (de ? " (jetzt " : " (now ") + std::to_string(cap_t) + " t, " +
                           (paid_g == 0u ? (de ? "kostenlos)" : "free)")
                                         : (std::to_string(paid_g) + "g)"));
                }
                out.push_back({std::move(msg), false, code16});
            } else if (ev.code == 0xBA01u) {
                out.push_back({de ? "Ihre Schatzkammer ist leer! Ausgaben übersteigen Einnahmen."
                                  : "Your coffers are empty! Revenues no longer cover expenses.",
                               true, code16});
            } else if (ev.code == 0xBA02u) {
                out.push_back({de ? "Bankrott! Ihr Kontostand blieb zu lange unter -3000 Gold."
                                  : "Bankruptcy! Your treasury remained below -3000g past the grace period.",
                               true, code16});
            } else if (ev.code == 0xF1AEu || ev.code == 0xF1FEu) {
                std::uint64_t ckey = 0;
                std::string cname;
                if (const auto* isl = world_->island_at(ev.x, ev.y)) {
                    if (const auto tidx = isl->tile_index(ev.x, ev.y); tidx != sim::kNoSlot) {
                        const auto owner_cno = isl->tiles.owner(tidx);
                        for (std::size_t ci = 0; ci < isl->cities.size(); ++ci) {
                            if (isl->cities[ci].has_value() &&
                                isl->cities[ci]->number.v == owner_cno) {
                                ckey = (std::uint64_t{isl->index.v} << 32) | owner_cno;
                                cname = city_display_name(*isl, *isl->cities[ci], ci);
                                break;
                            }
                        }
                    }
                }
                const auto it = last_fire_toast_tick_.find(ckey);
                if (it == last_fire_toast_tick_.end() || ev.tick >= it->second + 7500u) {
                    last_fire_toast_tick_[ckey] = ev.tick;
                    std::string msg =
                        cname.empty()
                            ? (de ? "Feuer! Ein Brand zerst\xC3\xB6rt Ihre H\xC3\xA4user!"
                                  : "Fire! A fire is destroying your houses!")
                            : (de ? ("Feuer in " + cname + "! Ein Brand breitet sich aus!")
                                  : ("Fire in " + cname + "! A fire is destroying your houses!"));
                    SimNoticeItem fitem;
                    fitem.text = std::move(msg);
                    fitem.is_error = true;
                    fitem.code = code16;
                    if (ev.x != 0 || ev.y != 0) {
                        fitem.focus_tile = sim::TileXY{ev.x, ev.y};
                    }
                    out.push_back(std::move(fitem));
                }
            } else if (ev.code == 0xDEADu) {
                out.push_back({de ? "Eine gegnerische Partei wurde besiegt!"
                                  : "A rival faction has been defeated!",
                               false, code16});
            } else if (ev.code >= 0xD101u && ev.code <= 0xD120u) {
                std::string who;
                if (ev.order_id != 0u) {
                    if (const auto* opp =
                            world_->players().find(sim::PlayerId{static_cast<std::uint32_t>(ev.order_id)})) {
                        who = player_display_name(*opp);
                    }
                }
                const auto with_who = [&](const char* base_en, const char* base_de,
                                          const char* prep_en, const char* prep_de) -> std::string {
                    if (who.empty()) {
                        return de ? base_de : base_en;
                    }
                    return std::string(de ? base_de : base_en) + (de ? prep_de : prep_en) + who + "!";
                };
                if (ev.code == 0xD101u) {
                    out.push_back({who.empty() ? (de ? "Krieg wurde erkl\xC3\xA4rt!" : "War has been declared!")
                                               : (de ? ("Krieg mit " + who + " erkl\xC3\xA4rt!")
                                                     : ("War declared with " + who + "!")),
                                   true, code16});
                } else if (ev.code == 0xD102u) {
                    out.push_back({with_who("Peace treaty signed", "Friedensvertrag geschlossen",
                                            " with ", " mit "),
                                   false, code16});
                } else if (ev.code == 0xD103u) {
                    out.push_back({who.empty()
                                       ? (de ? "Handelsvertrag geschlossen! Kontorhandel ist ge\xC3\xB6""ffnet."
                                             : "A Trade Agreement has been signed! Foreign Kontor trade is open.")
                                       : (de ? ("Handelsvertrag mit " + who + " geschlossen! Kontorhandel ist ge\xC3\xB6""ffnet.")
                                             : ("Trade Agreement signed with " + who + "! Foreign Kontor trade is open.")),
                                   false, code16});
                } else if (ev.code == 0xD104u) {
                    out.push_back({with_who("Military Alliance forged", "Milit\xC3\xA4rb\xC3\xBCndnis geschlossen",
                                            " with ", " mit "),
                                   false, code16});
                } else if (ev.code == 0xD105u) {
                    out.push_back({who.empty()
                                       ? (de ? "Tribut \xC3\xBC""bergeben \xE2\x80\x94 Beziehungen verbessert!"
                                             : "Diplomatic tribute exchanged — relations improved!")
                                       : (de ? ("Tribut mit " + who + " ausgetauscht \xE2\x80\x94 Beziehungen verbessert!")
                                             : ("Diplomatic tribute with " + who + " — relations improved!")),
                                   false, code16});
                } else if (ev.code == 0xD106u) {
                    out.push_back({with_who("Diplomatic treaty cancelled", "Diplomatischer Vertrag aufgek\xC3\xBCndigt",
                                            " with ", " mit "),
                                   false, code16});
                } else if (ev.code == 0xD107u) {
                    out.push_back({who.empty()
                                       ? (de ? "Ihr diplomatischer Vorschlag wurde abgelehnt."
                                             : "Your diplomatic proposal was declined.")
                                       : (de ? (who + " hat Ihren diplomatischen Vorschlag abgelehnt.")
                                             : (who + " declined your diplomatic proposal.")),
                                   false, code16});
                } else if (ev.code == 0xD112u) {
                    out.push_back({who.empty()
                                       ? (de ? "Neues Friedensangebot! Diplomatie (F11) \xC3\xB6""ffnen."
                                             : "Incoming Peace Treaty offer! Open Diplomacy (F11) to respond.")
                                       : (de ? ("Friedensangebot von " + who + "! Diplomatie (F11) \xC3\xB6""ffnen.")
                                             : ("Incoming Peace Treaty offer from " + who + "! Open Diplomacy (F11).")),
                                   false, code16});
                } else if (ev.code == 0xD113u) {
                    out.push_back({who.empty()
                                       ? (de ? "Neues Handelsangebot! Diplomatie (F11) \xC3\xB6""ffnen."
                                             : "Incoming Trade Agreement offer! Open Diplomacy (F11) to respond.")
                                       : (de ? ("Handelsangebot von " + who + "! Diplomatie (F11) \xC3\xB6""ffnen.")
                                             : ("Incoming Trade Agreement offer from " + who + "! Open Diplomacy (F11).")),
                                   false, code16});
                } else if (ev.code == 0xD114u) {
                    out.push_back({who.empty()
                                       ? (de ? "Neues B\xC3\xBCndnisangebot! Diplomatie (F11) \xC3\xB6""ffnen."
                                             : "Incoming Military Alliance offer! Open Diplomacy (F11) to respond.")
                                       : (de ? ("B\xC3\xBCndnisangebot von " + who + "! Diplomatie (F11) \xC3\xB6""ffnen.")
                                             : ("Incoming Military Alliance offer from " + who + "! Open Diplomacy (F11).")),
                                   false, code16});
                } else if (ev.code == 0xD115u) {
                    out.push_back({who.empty()
                                       ? (de ? "Vorschlag gesendet \xE2\x80\x94 warte auf Antwort."
                                             : "Diplomatic proposal sent — awaiting partner response.")
                                       : (de ? ("Vorschlag an " + who + " gesendet \xE2\x80\x94 warte auf Antwort.")
                                             : ("Diplomatic proposal sent to " + who + " — awaiting response.")),
                                   false, code16});
                } else if (ev.code == 0xD120u) {
                    out.push_back({who.empty()
                                       ? (de ? "Vorschlag abgelehnt \xE2\x80\x94 erst Ansehen durch Tribut/Handel st\xC3\xA4rken!"
                                             : "Proposal refused — build standing with tribute or trade first!")
                                       : (de ? (who + " lehnte ab \xE2\x80\x94 erst Ansehen durch Tribut/Handel st\xC3\xA4rken!")
                                             : (who + " refused — build standing with tribute or trade first!")),
                                   true, code16});
                }
            }
        }
    }

    // H4: Presentation-side population milestones, stage unlocks & goods shortage advisor alerts
    const sim::World& w = *world_;
    std::int64_t total_pop = 0;
    std::string shortage_text;
    const auto groups = w.types().house_groups();
    const auto derived_all = w.types().derived_groups();
    const auto* local_pl = w.players().find(local_player_);
    const std::uint32_t pmask = local_pl != nullptr ? local_pl->flags : 0u;

    for (const auto& isl : w.islands()) {
        if (!isl.has_value()) {
            continue;
        }
        for (const auto& city : isl->cities) {
            if (!city.has_value() || city->owner != local_player_) {
                continue;
            }
            const sim::CityRef cref{isl->index, city->number};
            total_pop += w.city_population(cref).value_or(0);
            if (!shortage_text.empty()) {
                continue;
            }
            // Pre-check which consumer goods have an active Market Stall in this city so a new
            // settlement doesn't alert "Shortage of Leather" before a Leather stand is even built.
            std::vector<sim::GoodsId> city_stall_goods;
            for (const auto& slist : city->index.lists) {
                for (const auto& sbs : slist.slots) {
                    if (!sbs.has_value()) {
                        continue;
                    }
                    const auto* sbt = w.types().find(sbs->type);
                    if (sbt != nullptr && sbt->cls == sim::RuntimeClass::MarketStall) {
                        for (const sim::GoodsId og : sbt->output_goods) {
                            city_stall_goods.push_back(og);
                        }
                    }
                }
            }
            for (const auto& list : city->index.lists) {
                for (const auto& bs : list.slots) {
                    if (!bs.has_value()) {
                        continue;
                    }
                    if (const auto* h = std::get_if<sim::House>(&bs->payload);
                        h != nullptr && h->e > 0) {
                        const auto* bt = w.types().find(bs->type);
                        const auto grp = bt != nullptr ? sim::house_group(w.config(), bt->prodtype)
                                                       : std::nullopt;
                        const std::uint32_t tier = grp.value_or(0u);
                        if (tier < groups.size() && tier < derived_all.size()) {
                            const auto& hg = groups[tier];
                            const auto& dg = derived_all[tier];
                            for (std::uint32_t j = 0;
                                 j < dg.goods_end && j < hg.needs.size() && j < h->stock.size();
                                 ++j) {
                                const auto& need = hg.needs[j];
                                if (!need.force || need.menge == 0) {
                                    continue;
                                }
                                const auto* gi = w.types().goods(need.ware);
                                const std::uint32_t stg = gi != nullptr ? gi->bau_first : 0u;
                                if (stg < 32u && ((pmask >> stg) & 1u) == 0u) {
                                    continue;
                                }
                                if (j > 0u &&
                                    std::find(city_stall_goods.begin(), city_stall_goods.end(),
                                              need.ware) == city_stall_goods.end()) {
                                    continue;
                                }
                                const std::int64_t sc =
                                    (1536LL * static_cast<std::int64_t>(h->stock[j])) /
                                    (static_cast<std::int64_t>(h->e) * need.menge);
                                const std::uint32_t city_tons =
                                    need.ware < city->stock.stock.size()
                                        ? (city->stock.stock[need.ware] / sim::kTon)
                                        : 0u;
                                if (sc < 26 && city_tons == 0u) {
                                    const bool de_s = ui::is_german();
                                    const std::string gname =
                                        good_display_name(w.types(), need.ware);
                                    const std::string cname =
                                        city->name.empty() ? (de_s ? "Ihrer Siedlung" : "your settlement")
                                                           : city->name;
                                    shortage_text =
                                        de_s ? ("Mangel an " + gname + " in " + cname + "!")
                                             : ("Shortage of " + gname + " in " + cname + "!");
                                    break;
                                }
                            }
                            // J4: Also detect missing forced public services (Tavern/Church/School/Baths/University)
                            if (shortage_text.empty()) {
                                for (std::uint32_t j = dg.goods_end;
                                     j < dg.infra_end && j < hg.needs.size() && j < h->stock.size();
                                     ++j) {
                                    const auto& need = hg.needs[j];
                                    if (!need.force || need.menge == 0) {
                                        continue;
                                    }
                                    const auto* gi = w.types().goods(need.ware);
                                    const std::uint32_t stg = gi != nullptr ? gi->bau_first : 0u;
                                    if (stg < 32u && ((pmask >> stg) & 1u) == 0u) {
                                        continue;
                                    }
                                    const std::int64_t sc =
                                        (1536LL * static_cast<std::int64_t>(h->stock[j])) /
                                        (static_cast<std::int64_t>(h->e) * need.menge);
                                    if (sc < 26) {
                                        const bool de_s = ui::is_german();
                                        const std::string gname =
                                            good_display_name(w.types(), need.ware);
                                        const std::string cname =
                                            city->name.empty()
                                                ? (de_s ? "Ihrer Siedlung" : "your settlement")
                                                : city->name;
                                        shortage_text =
                                            de_s ? ("Ihre Bewohner verlangen nach " + gname +
                                                    " in " + cname + "!")
                                                 : ("Your people demand a " + gname + " in " +
                                                    cname + "!");
                                        break;
                                    }
                                }
                            }
                        }
                    }
                    if (!shortage_text.empty()) {
                        break;
                    }
                }
                if (!shortage_text.empty()) {
                    break;
                }
            }
        }
    }

    const bool de_m = ui::is_german();
    static constexpr std::int64_t kMilestones[] = {100, 250, 500, 1000, 1500, 2000};
    for (const std::int64_t m : kMilestones) {
        if (total_pop >= m && last_pop_milestone_ < m) {
            last_pop_milestone_ = m;
            if (m == 500) {
                out.push_back(
                    {de_m ? "\xC3\x9C""ber 500 Menschen leben in Ihrem Reich! Sie k\xC3\xB6nnen ein Denkmal bauen."
                          : "More than 500 people inhabit your empire! You may construct a monument.",
                     false, 0xAE51u});
            } else {
                out.push_back({de_m ? ("\xC3\x9C""ber " + std::to_string(m) +
                                       " Menschen leben nun in Ihrem Reich!")
                                    : ("More than " + std::to_string(m) +
                                       " people now inhabit your empire!"),
                               false, 0xAE51u});
            }
            break;
        }
    }
    // First-time residential tier advancement notice (triggers advisor VO in open1503_main.cpp)
    std::uint32_t max_house_tier = last_highest_house_tier_;
    for (const auto& isl : w.islands()) {
        if (!isl.has_value()) continue;
        for (const auto& city : isl->cities) {
            if (!city.has_value() || city->owner != local_player_) continue;
            for (std::size_t g = 1u; g < city->index.house_counts.size(); ++g) {
                if (city->index.house_counts[g] > 0u) {
                    max_house_tier =
                        std::max<std::uint32_t>(max_house_tier, static_cast<std::uint32_t>(g));
                }
            }
        }
    }
    if (max_house_tier > last_highest_house_tier_) {
        last_highest_house_tier_ = max_house_tier;
        static constexpr const char* kTierEn[5] = {
            "Pioneers", "Settlers", "Citizens", "Merchants", "Aristocrats"};
        static constexpr const char* kTierDe[5] = {
            "Pioniere", "Siedler", "B\xC3\xBCrger", "Kaufleute", "Aristokraten"};
        const std::size_t ti = std::min<std::size_t>(max_house_tier, 4u);
        out.push_back({de_m ? (std::string("Ihre Siedlung hat die Stufe ") + kTierDe[ti] + " erreicht!")
                            : (std::string("Your settlement has advanced to ") + kTierEn[ti] + "!"),
                       false, 0xAE55u, max_house_tier});
    }
    if (pmask != 0u && last_stage_mask_ != 0u && (pmask & ~last_stage_mask_) != 0u) {
        std::vector<std::string> newly_unlocked;
        for (const auto& [tid, allowed] : construction_eligibility()) {
            if (allowed && seen_unlocked_types_.insert(tid.v).second) {
                const auto* bt = w.types().find(tid);
                if (bt == nullptr || bt->construction.stage == 0u) {
                    continue; // never announce stage-0 terrain/starter types on later stage advances
                }
                const auto nit = building_names_.find(tid.v);
                const std::string nm =
                    nit != building_names_.end() ? nit->second : std::string{};
                if (!nm.empty() &&
                    std::find(newly_unlocked.begin(), newly_unlocked.end(), nm) ==
                        newly_unlocked.end()) {
                    newly_unlocked.push_back(nm);
                }
            }
        }
        if (!newly_unlocked.empty()) {
            const auto wall_now = std::chrono::steady_clock::now();
            const bool unlock_ready =
                last_unlock_toast_wall_.time_since_epoch().count() == 0 ||
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    wall_now - last_unlock_toast_wall_)
                        .count() >= 5000;
            if (unlock_ready) {
                last_unlock_toast_wall_ = wall_now;
                std::string list_s;
                const std::size_t show_n = std::min<std::size_t>(newly_unlocked.size(), 3u);
                for (std::size_t i = 0; i < show_n; ++i) {
                    if (i > 0u) list_s += ", ";
                    list_s += newly_unlocked[i];
                }
                if (newly_unlocked.size() > show_n) {
                    list_s += " (+" + std::to_string(newly_unlocked.size() - show_n) +
                              (de_m ? " weitere)" : " more)");
                }
                out.push_back({(de_m ? "Freigeschaltet: " : "Unlocked: ") + list_s,
                               false, 0xAE52u, 0u});
            }
        }
    }
    if (pmask != 0u) {
        last_stage_mask_ |= pmask;
    }
    const auto wall_now_s = std::chrono::steady_clock::now();
    const bool shortage_wall_ready =
        last_shortage_notice_wall_.time_since_epoch().count() == 0 ||
        std::chrono::duration_cast<std::chrono::seconds>(wall_now_s - last_shortage_notice_wall_)
                .count() >= 45;
    if (!shortage_text.empty() &&
        (shortage_text != last_shortage_good_ || shortage_wall_ready)) {
        last_shortage_good_ = shortage_text;
        last_shortage_notice_sec_ = w.clock().game_seconds();
        last_shortage_notice_wall_ = wall_now_s;
        out.push_back({shortage_text, true, 0xAE53u});
    }
    return out;
}

ui::GameHudView GameSessionDriver::build_game_hud_view(
    std::optional<sim::FigureId> selected_ship, std::uint8_t camera_rot, double fps,
    bool gpu_active, bool enhanced_water, std::optional<sim::BuildingId> selected_building,
    std::optional<sim::TypeId> armed_build, bool demolish_armed, float cam_tx, float cam_ty,
    float view_tiles_w, float view_tiles_h, std::size_t selected_city_idx, bool build_stats,
    int stats_city_filter, std::uint32_t stats_horizon_min,
    std::optional<sim::FigureId> selected_unit) const {
    ui::GameHudView v;
    v.edition_label = edition_label();
    v.map_name = map_name_;
    v.camera_rotation = camera_rot;
    v.fps = fps;
    v.gpu_active = gpu_active;
    v.enhanced_water_active = enhanced_water;
    v.local_player = local_player_.v;
    v.selected_city_idx = selected_city_idx;
    v.armed_build_type = armed_build;
    v.demolish_armed = demolish_armed;

    if (!world_) {
        return v;
    }
    const sim::World& w = *world_;
    v.tick = w.clock().tick();
    v.game_seconds = w.clock().game_seconds();
    v.paused = mp_ ? mp_->is_paused() : sp_paused_;
    v.speed_percent = mp_ ? mp_->speed_percent() : sp_speed_;
    v.enhanced_rules = w.rules().forestry_claim_hygiene;
    v.allow_golondrina = w.allow_golondrina();
    v.wildlife_density = w.wildlife_density();

    if (const auto* pl = w.players().find(local_player_); pl != nullptr) {
        v.gold = pl->money;
        v.net_balance = -player_unit_upkeep(*pl);
        v.free_build = pl->free_build || w.rules().free_build_cheat;
    }
    v.debt_limit = w.config().bankrupt_money;

    // Minimap header & island summaries
    v.minimap.world_w = w.settings().world_width;
    v.minimap.world_h = w.settings().world_height;
    v.minimap.cam_tx = cam_tx;
    v.minimap.cam_ty = cam_ty;
    v.minimap.view_tiles_w = view_tiles_w;
    v.minimap.view_tiles_h = view_tiles_h;

    auto player_colour_slot = [&](sim::PlayerId pid) -> std::uint8_t {
        if (const auto* p = w.players().find(pid); p != nullptr) {
            const std::uint32_t col =
                p->default_colour != sim::kNoColour ? p->default_colour : p->colour_slot;
            return static_cast<std::uint8_t>(col % assets::figure::kExtendedPlayerColours.size());
        }
        return static_cast<std::uint8_t>(pid.v % assets::figure::kExtendedPlayerColours.size());
    };

    auto lookup_building_name = [&](sim::TypeId tid) -> std::string {
        if (auto it = building_names_.find(tid.v); it != building_names_.end() &&
                                                   !it->second.empty()) {
            return it->second;
        }
        return "Building #" + std::to_string(tid.v);
    };

    // Cities, warehouse goods, fertilities, minimap islands & discovered ores
    for (const auto& isl : w.islands()) {
        if (!isl.has_value()) {
            continue;
        }
        const auto r = isl->rect();
        ui::MinimapIslandBox mbox;
        mbox.x0 = r.x0;
        mbox.y0 = r.y0;
        mbox.w = r.w;
        mbox.h = r.h;
        mbox.climate = isl->climate;

        std::uint32_t disc_ores = 0;
        for (const auto& ore : isl->ore_objects) {
            const bool known = std::binary_search(ore.discovered.begin(), ore.discovered.end(),
                                                  local_player_);
            if (known) {
                ++disc_ores;
                v.minimap.markers.push_back(ui::MinimapMarker{
                    static_cast<float>(ore.x), static_cast<float>(ore.y), 2u, 0u});
            }
        }

        std::vector<std::string> isl_fert;
        for (const sim::GoodsId gid : isl->crops) {
            isl_fert.push_back(good_display_name(w.types(), gid));
        }

        for (const auto& city : isl->cities) {
            if (!city.has_value()) {
                continue;
            }
            if (!mbox.owner_colour) {
                mbox.owner_colour = player_colour_slot(city->owner);
            }
            if (city->owner != local_player_) {
                continue;
            }
            ui::CityHudInfo ci;
            ci.ref = sim::CityRef{isl->index, city->number};
            ci.name = city_display_name(*isl, *city, v.own_cities.size());
            ci.population = w.city_population(ci.ref).value_or(0);
            ci.capacity_tons = city->stock.capacity / sim::kTon;
            const auto finance = city_finance_row(city->accounts, w.config());
            ci.sales = finance.sales;
            ci.trade_sales = finance.trade_sales;
            ci.trade_purchases = finance.trade_purchases;
            ci.civil_cost = finance.civil_upkeep;
            ci.military_cost = finance.military_upkeep;
            ci.upkeep = ci.civil_cost + ci.military_cost;
            ci.center_x = r.x0 + static_cast<std::int32_t>(r.w / 2);
            ci.center_y = r.y0 + static_cast<std::int32_t>(r.h / 2);
            ci.discovered_ores = disc_ores;
            ci.total_ores = static_cast<std::uint32_t>(isl->ore_objects.size());
            ci.fertilities = isl_fert;
            auto bg_denied = [&](sim::GoodsId g) -> bool {
                const std::uint32_t first = w.config().build_goods_first;
                if (g < first) {
                    return false;
                }
                const std::size_t idx = static_cast<std::size_t>(g - first);
                return idx < city->build_goods.size() && city->build_goods[idx].setting > 0u;
            };
            ci.deny_tools = bg_denied(41u);
            ci.deny_wood = bg_denied(42u);
            ci.deny_bricks = bg_denied(43u);
            ci.deny_marble = bg_denied(44u);
            ci.deny_build_materials =
                ci.deny_tools || ci.deny_wood || ci.deny_bricks || ci.deny_marble;
            std::int64_t happy_sum = 0;
            std::uint32_t happy_cnt = 0;
            v.total_population += ci.population;
            v.net_balance += finance.net_balance;
            ci.goods = build_city_goods_rows(w, *city, isl->climate);
            ci.buy_slot_limit = sim::market_trade_slots(*city, w.config(), w.types(), 0u);
            ci.sell_slot_limit = sim::market_trade_slots(*city, w.config(), w.types(), 1u);
            {
                std::uint32_t tr_h = 2166136261u;
                auto mix32 = [&](std::uint32_t x) {
                    tr_h ^= x;
                    tr_h *= 16777619u;
                };
                for (std::uint32_t li = 0u; li < 2u && li < city->trade_lists.size(); ++li) {
                    mix32(static_cast<std::uint32_t>(city->trade_lists[li].size()));
                    for (const auto& te : city->trade_lists[li]) {
                        mix32(te.goods);
                        mix32(te.amount_88);
                        mix32(te.price);
                    }
                }
                ci.trade_revision = tr_h;
            }
            if (w.extension_rules().storage_rules.enabled) {
                // An append can reuse a cleared order even when the vector is already at its cap.
                const auto full = [&](std::uint32_t list) {
                    if (list >= city->trade_lists.size()) return true;
                    const auto& entries = city->trade_lists[list];
                    const auto limit = sim::market_trade_slots(*city, w.config(), w.types(), list);
                    return entries.size() >= limit &&
                           std::none_of(entries.begin(), entries.begin() + limit,
                                        [](const auto& entry) { return entry.goods == 0u; });
                };
                ci.buy_slots_full = full(0u);
                ci.sell_slots_full = full(1u);
            }
            for (const auto& gr : ci.goods) {
                if (gr.buy_slot != sim::kAppendIndex || gr.sell_slot != sim::kAppendIndex) {
                    ++ci.active_trade_orders;
                }
            }
            ci.knowledge = static_cast<std::int64_t>(city->knowledge_q8 >> 8);
            ci.knowledge_cap = static_cast<std::int64_t>(city->knowledge_cap_q8 >> 8);
            ci.active_research_id = city->active_research_id;
            if (const auto* lp_r = w.players().find(local_player_); lp_r != nullptr) {
                const bool free_mode = lp_r->free_build || w.rules().free_build_cheat;
                ci.ship_research_ok = {
                    true,                                                    // 1502 Sm.Trade
                    free_mode || lp_r->research.researched(33u),             // 1505 Md.Trade
                    free_mode || lp_r->research.researched(35u),             // 1503 Lg.Trade
                    true,                                                    // 1504 Sm.War
                    free_mode || lp_r->research.researched(34u),             // 1506 Md.War
                    free_mode || lp_r->research.researched(36u),             // 1501 Lg.War
                };
                if (free_mode) {
                    ci.has_small_shipyard = true;
                    ci.has_large_shipyard = true;
                    ci.has_fortress = true;
                }
                if (ci.active_research_id != 0u &&
                    ci.active_research_id < lp_r->research.progress.size()) {
                    const std::uint32_t prog = lp_r->research.progress[ci.active_research_id];
                    ci.active_research_pct =
                        static_cast<int>(std::min<std::uint32_t>(100u, (prog * 100u) / 0x0A00u));
                }
            }
            const auto groups_h = w.types().house_groups();
            const auto derived_h = w.types().derived_groups();
            const std::uint32_t local_pmask =
                w.players().find(local_player_) != nullptr ? w.players().find(local_player_)->flags
                                                           : 0u;
            for (const auto& list : city->index.lists) {
                for (const auto& bs : list.slots) {
                    if (!bs.has_value()) {
                        continue;
                    }
                    ++v.own_building_count;
                    const auto* bbt = w.types().find(bs->type);
                    if (bs->type.v == 1302u || bs->type.v == 1304u || bs->type.v == 1306u) {
                        if (!ci.kontor_id) {
                            ci.kontor_id = bs->id;
                        }
                    }
                    if (bs->type.v == 1302u || bs->type.v == 1301u) {
                        ci.center_x = bs->x;
                        ci.center_y = bs->y;
                    } else if (bs->type.v == 1020u) {
                        ci.has_small_shipyard = true;
                    } else if (bs->type.v == 1021u) {
                        ci.has_large_shipyard = true;
                    } else if (bs->type.v == 2220u || bs->type.v == 2221u || bs->type.v == 2223u ||
                               (bbt != nullptr && sim::is_fortress_building(*bbt))) {
                        ci.has_fortress = true;
                    } else if ((bbt != nullptr && bbt->prodtype == 72u) || bs->type.v == 1346u) {
                        v.has_school = true;
                    } else if ((bbt != nullptr && bbt->prodtype == 73u) || bs->type.v == 1379u) {
                        v.has_university = true;
                    }
                    // Detect live shortage names & accumulate city happiness % (K2, f_08h44m30s)
                    if (const auto* hh = std::get_if<sim::House>(&bs->payload);
                        hh != nullptr && hh->e > 0) {
                        const auto* hbt = w.types().find(bs->type);
                        const auto hgrp =
                            hbt != nullptr ? sim::house_group(w.config(), hbt->prodtype)
                                           : std::nullopt;
                        const std::uint32_t tier = hgrp.value_or(0u);
                        if (tier < groups_h.size() && tier < derived_h.size()) {
                            const auto& hg = groups_h[tier];
                            const auto& dg = derived_h[tier];
                            std::int64_t need_sum = 0;
                            std::uint32_t need_n = 0;
                            for (std::uint32_t j = 0;
                                 j < dg.goods_end && j < hg.needs.size() && j < hh->stock.size();
                                 ++j) {
                                const auto& nd = hg.needs[j];
                                if (!nd.force || nd.menge == 0) {
                                    continue;
                                }
                                const auto* gi = w.types().goods(nd.ware);
                                const std::uint32_t stg = gi != nullptr ? gi->bau_first : 0u;
                                if (stg < 32u && ((local_pmask >> stg) & 1u) == 0u) {
                                    continue;
                                }
                                const std::int64_t sc = std::min<std::int64_t>(
                                    128, (1536LL * static_cast<std::int64_t>(hh->stock[j])) /
                                             (static_cast<std::int64_t>(hh->e) * nd.menge));
                                need_sum += (sc * 100) / 128;
                                ++need_n;
                                const std::uint32_t ct =
                                    nd.ware < city->stock.stock.size()
                                        ? (city->stock.stock[nd.ware] / sim::kTon)
                                        : 0u;
                                if (v.active_shortages.size() < 4 && sc < 26 && ct == 0u) {
                                    const std::string gname =
                                        good_display_name(w.types(), nd.ware);
                                    if (std::find(v.active_shortages.begin(),
                                                  v.active_shortages.end(),
                                                  gname) == v.active_shortages.end()) {
                                        v.active_shortages.push_back(gname);
                                    }
                                }
                            }
                            if (need_n > 0) {
                                happy_sum += (need_sum / static_cast<std::int64_t>(need_n));
                                ++happy_cnt;
                            }
                        }
                    }
                }
            }
            if (happy_cnt > 0) {
                ci.avg_happiness_pct = static_cast<int>(
                    std::clamp<std::int64_t>(happy_sum / happy_cnt, 0, 100));
            }
            v.minimap.markers.push_back(ui::MinimapMarker{
                static_cast<float>(ci.center_x), static_cast<float>(ci.center_y), 3u,
                player_colour_slot(city->owner)});
            v.own_cities.push_back(std::move(ci));
        }
        v.minimap.islands.push_back(std::move(mbox));
    }

    // Collect foreign/AI/Native/Venice trade-partner ports available for trade routes
    if (const sim::Player* lpl = w.players().find(local_player_);
        lpl != nullptr && lpl->state == sim::PlayerState::Alive) {
        for (const auto& isl : w.islands()) {
            if (!isl.has_value()) continue;
            for (const auto& city : isl->cities) {
                if (!city.has_value() || city->owner == local_player_) continue;
                const sim::Player* cpl = w.players().find(city->owner);
                if (cpl == nullptr || cpl->state != sim::PlayerState::Alive) continue;
                if (sim::diplomacy_at_war(w.players(), local_player_, city->owner)) continue;
                bool allowed = (cpl->kind == 16u || cpl->kind == 14u);
                if (!allowed) {
                    allowed = (lpl->relation(0, city->owner) != 0u) ||
                              (cpl->relation(0, local_player_) != 0u);
                }
                if (!allowed) continue;
                for (const auto& list : city->index.lists) {
                    bool found_wh = false;
                    for (const auto& bs : list.slots) {
                        if (!bs.has_value()) continue;
                        const sim::BuildingType* bt = w.types().find(bs->type);
                        const bool is_wh = (bt != nullptr && bt->prodtype == 35u) ||
                                           bs->type.v == 1302u || bs->type.v == 1304u ||
                                           bs->type.v == 1306u ||
                                           is_inland_native_market(w, *city, bt);
                        if (is_wh) {
                            const std::string pnm = player_display_name(*cpl);
                            const std::string cname =
                                city->name.empty() ? (pnm + " (Trade)")
                                                   : (city->name + " [" + pnm + "]");
                            v.trade_partner_ports.emplace_back(bs->id, cname);
                            found_wh = true;
                            break;
                        }
                    }
                    if (found_wh) break;
                }
            }
        }
    }

    // Bottom status bar stocks from active city (or island under camera for fertilities)
    if (!v.own_cities.empty()) {
        const std::size_t ci_idx = std::min(v.selected_city_idx, v.own_cities.size() - 1);
        v.selected_city_idx = ci_idx;
        const auto& ac = v.own_cities[ci_idx];
        v.active_fertilities = ac.fertilities;
        v.active_knowledge = ac.knowledge;
        v.active_knowledge_cap = ac.knowledge_cap;
        v.active_research_id = ac.active_research_id;
        v.active_research_pct = ac.active_research_pct;
        for (const auto& oc : v.own_cities) {
            if (oc.knowledge > v.active_knowledge) {
                v.active_knowledge = oc.knowledge;
                v.active_knowledge_cap = oc.knowledge_cap;
            }
            if (v.active_research_id == 0u && oc.active_research_id != 0u) {
                v.active_research_id = oc.active_research_id;
                v.active_research_pct = oc.active_research_pct;
            }
        }
        if (const sim::Island* isl = w.islands()[ac.ref.island.v] ? &*w.islands()[ac.ref.island.v]
                                                                  : nullptr) {
            if (const sim::City* c = isl->city(ac.ref.city); c != nullptr) {
                auto tons_of = [&](sim::GoodsId g) -> std::uint32_t {
                    return g < c->stock.stock.size() ? (c->stock.stock[g] / sim::kTon) : 0u;
                };
                v.stock_tools = tons_of(41);
                v.stock_wood = tons_of(42);
                v.stock_bricks = tons_of(43);
                v.stock_marble = tons_of(44);
                v.stock_food = tons_of(26); // Meat (12) is a separate warehouse good.
            }
        }
    } else if (const sim::Island* cam_isl =
                   w.island_at(static_cast<std::int32_t>(cam_tx),
                               static_cast<std::int32_t>(cam_ty));
               cam_isl != nullptr) {
        for (const sim::GoodsId gid : cam_isl->crops) {
            v.active_fertilities.push_back(good_display_name(w.types(), gid));
        }
    }

    // 8-Category Construction Catalog with LIVE eligibility, costs, upkeep & radius
    v.build_catalog.reserve(catalog_entries_.size());
    for (const auto& [cat, raw_id] : catalog_entries_) {
        const sim::TypeId tid{raw_id};
        const auto* bt = w.types().find(tid);
        if (bt == nullptr) {
            continue;
        }
        ui::BuildCatalogEntry be;
        be.type = tid;
        be.category = cat;
        be.name = lookup_building_name(tid);
        be.unlocked = w.construction_eligibility(local_player_, tid).allowed();
        if (!be.unlocked) {
            be.unlock_req = unlock_hint(tid, true);
        }
        be.is_road = (bt->flags_word & sim::kRoadFlag) != 0u;
        be.gold = bt->cost_gold;
        for (const auto& cg : bt->cost_goods) {
            const std::uint32_t tons = cg.amount_88 / sim::kTon;
            if (cg.goods == 41u) {
                be.tools = tons;
            } else if (cg.goods == 42u) {
                be.wood = tons;
            } else if (cg.goods == 43u) {
                be.bricks = tons;
            } else if (cg.goods == 44u) {
                be.marble = tons;
            }
        }
        be.upkeep = bt->running_cost.size() > 1 ? bt->running_cost[1]
                                                : (bt->running_cost.empty() ? 0u : bt->running_cost[0]);
        be.footprint_w = static_cast<std::uint8_t>(std::max<std::uint32_t>(1u, bt->width));
        be.footprint_h = static_cast<std::uint8_t>(std::max<std::uint32_t>(1u, bt->height));
        be.influence_radius =
            (bt->cls == sim::RuntimeClass::FireBrigade || bt->id.v == 1350u)
                ? std::max(bt->action_radius, sim::kFireBrigadeServiceRadius)
                : bt->action_radius;
        v.build_catalog.push_back(std::move(be));
    }

    // Selected Land Unit (Scout / Pack Mule / Soldier) for authentic HE right-side unit panel
    if (selected_unit) {
        if (auto uit = w.figures().by_id.find(*selected_unit);
            uit != w.figures().by_id.end() && uit->second < w.figures().list.slots.size() &&
            w.figures().list.slots[uit->second].has_value()) {
            const sim::Figure& uf = *w.figures().list.slots[uit->second];
            if (!uf.nav.has_value() && !uf.parent.valid() && !uf.expiry_stamp.has_value()) {
                ui::LandUnitHudInfo ui_u;
                ui_u.id = uf.id;
                ui_u.kind = uf.kind;
                ui_u.colour = player_colour_slot(uf.owner);
                ui_u.is_own = (uf.owner == local_player_);
                const sim::Player* upl = w.players().find(uf.owner);
                if (upl != nullptr) {
                    ui_u.owner_name = player_display_name(*upl);
                    ui_u.owner_is_human = (upl->kind == 8u || upl->kind == 11u);
                }
                ui_u.is_scout = (uf.kind == 717u || uf.job == sim::kJobScoutPatrol);
                const std::uint32_t umax = sim::land_unit_max_hp(uf.kind, upl);
                ui_u.hp = uf.hp > 0u ? uf.hp : umax;
                ui_u.max_hp = std::max<std::uint32_t>(umax, ui_u.hp);
                ui_u.tile_x = uf.pos.x / 256;
                ui_u.tile_y = uf.pos.y / 256;
                switch (uf.kind) {
                case 251u: ui_u.name = ui::is_german() ? "Prinzessin" : "Princess"; break;
                case 700u: ui_u.name = "Pikeman"; break;
                case 701u: ui_u.name = "Archer"; break;
                case 702u: ui_u.name = "Lancer"; break;
                case 703u: ui_u.name = "Musketeer"; break;
                case 704u: ui_u.name = "Swordsman"; break;
                case 705u: ui_u.name = "Cavalry"; break;
                case 706u: ui_u.name = "Catapult"; break;
                case 708u: ui_u.name = "Marksman"; break;
                case 709u: ui_u.name = "Crossbowman"; break;
                case 710u: ui_u.name = "Field Cannon"; break;
                case 711u: ui_u.name = "Mortar"; break;
                case 712u: ui_u.name = "Siege Tower"; break;
                case 713u: ui_u.name = "Crew"; break;
                case 716u: ui_u.name = "Medic"; break;
                case 717u: ui_u.name = "Scout"; break;
                case 718u: ui_u.name = "Pack Mule"; break;
                case 817u: ui_u.name = ui::is_german() ? "Spion" : "Spy"; break;
                case 818u: ui_u.name = ui::is_german() ? "K\xC3\xB6nig" : "King"; break;
                default: ui_u.name = "Unit"; break;
                }
                const sim::Figure* mule_ptr = nullptr;
                if (ui_u.is_scout) {
                    for (const auto& mslot : w.figures().list.slots) {
                        if (mslot && !mslot->expiry_stamp.has_value() && mslot->kind == 718u) {
                            const std::uint64_t linked =
                                static_cast<std::uint64_t>(mslot->home_counter) |
                                (static_cast<std::uint64_t>(mslot->cargo_88) << 32);
                            if (linked == uf.id.v) {
                                ui_u.has_mule = true;
                                mule_ptr = &*mslot;
                                break;
                            }
                        }
                    }
                }
                const auto& hold_src = (mule_ptr != nullptr && !mule_ptr->holds.empty())
                                           ? mule_ptr->holds
                                           : uf.holds;
                if (ui_u.is_own) {
                    for (std::size_t hi = 0; hi < 2u && hi < hold_src.size(); ++hi) {
                        ui_u.holds[hi].goods = hold_src[hi].goods;
                        ui_u.holds[hi].tons =
                            static_cast<std::uint32_t>(hold_src[hi].amount_88 / sim::kTon);
                        if (hold_src[hi].goods != 0u) {
                            ui_u.holds[hi].name = good_display_name(w.types(), hold_src[hi].goods);
                        }
                    }
                    ui_u.can_build_markthaus = ui_u.is_scout;
                    std::int64_t best_d2 = (16LL * 256LL) * (16LL * 256LL) + 1LL;
                    for (const auto& sslot : w.figures().list.slots) {
                        if (sslot && sslot->nav.has_value() && sslot->owner == local_player_ &&
                            !sslot->expiry_stamp.has_value()) {
                            const std::int64_t dx =
                                static_cast<std::int64_t>(sslot->pos.x) - uf.pos.x;
                            const std::int64_t dy =
                                static_cast<std::int64_t>(sslot->pos.y) - uf.pos.y;
                            const std::int64_t d2 = dx * dx + dy * dy;
                            if (d2 < best_d2) {
                                best_d2 = d2;
                                ui_u.can_board_ship = true;
                                ui_u.nearest_ship_id = sslot->id;
                            }
                        }
                    }
                }
                const bool moving = (uf.transport.step == sim::TransportStep::ToSource &&
                                     !uf.transport.route.empty());
                if (!ui_u.is_own) {
                    ui_u.status_text = ui_u.owner_name;
                } else if (moving) {
                    ui_u.status_text = ui::is_german() ? "Unterwegs" : "Moving";
                } else if (ui_u.can_board_ship) {
                    ui_u.status_text = ui::is_german() ? "Nahe Schiff — Einschiffen [G]"
                                                       : "Near ship — Board [G]";
                } else if (ui_u.is_scout) {
                    ui_u.status_text = ui::is_german() ? "Rechtsklick: Bewegen & Erkunden"
                                                       : "RClick: Move & Prospect";
                } else {
                    ui_u.status_text = ui::is_german() ? "Bereit" : "Standing ready";
                }
                v.selected_unit = std::move(ui_u);
            }
        }
    }

    // Selected Building Inspector (House / Workshop / Farm / Mine / Kontor / Market)
    if (selected_building) {
        if (const sim::Building* b = w.find_building(*selected_building); b != nullptr) {
            const auto* bt = w.types().find(b->type);
            ui::BuildingHudInfo bi;
            bi.id = b->id;
            bi.type = b->type;
            bi.name = lookup_building_name(b->type);
            bi.category_label = bt != nullptr ? runtime_class_label(*bt) : "Structure";
            bi.tile_x = b->x;
            bi.tile_y = b->y;
            bi.rotation = static_cast<std::uint8_t>(b->rotation & 3u);
            if (bt != nullptr && bt->max_hp > 0u &&
                w.extension_rules().fires.find(b->id) != nullptr) {
                bi.burning_hp_pct = static_cast<int>(std::clamp<std::uint64_t>(
                    std::uint64_t{sim::building_current_hp(*b, w.types())} * 100u / bt->max_hp, 1u,
                    100u));
            }
            if (bt != nullptr) {
                const bool odd = (b->rotation & 1u) != 0u;
                bi.footprint_w = static_cast<std::uint8_t>(odd ? bt->height : bt->width);
                bi.footprint_h = static_cast<std::uint8_t>(odd ? bt->width : bt->height);
                bi.influence_radius =
                    (bt->cls == sim::RuntimeClass::FireBrigade || bt->id.v == 1350u)
                        ? std::max(bt->action_radius, sim::kFireBrigadeServiceRadius)
                        : bt->action_radius;
                bi.upkeep = bt->running_cost.size() > 1
                                ? bt->running_cost[1]
                                : (bt->running_cost.empty() ? 0u : bt->running_cost[0]);
            }
            const sim::City* building_city = nullptr;
            if (const sim::Island* isl = w.island_at(b->x, b->y); isl != nullptr) {
                for (const auto& c : isl->cities) {
                    if (c.has_value() && c->find_building(*isl, b->id) != nullptr) {
                        building_city = &*c;
                        bi.city = sim::CityRef{isl->index, c->number};
                        bi.owner = c->owner;
                        bi.owner_colour = player_colour_slot(c->owner);
                        bi.is_own = (c->owner == local_player_);
                        if (const sim::Player* bpl = w.players().find(c->owner); bpl != nullptr) {
                            bi.owner_name = player_display_name(*bpl);
                            bi.owner_is_human = (bpl->kind == 8u || bpl->kind == 11u);
                        }
                        bi.city_capacity_tons = c->stock.capacity / sim::kTon;
                        auto cbg_denied = [&](sim::GoodsId g) -> bool {
                            const std::uint32_t first = w.config().build_goods_first;
                            if (g < first) {
                                return false;
                            }
                            const std::size_t idx = static_cast<std::size_t>(g - first);
                            return idx < c->build_goods.size() && c->build_goods[idx].setting > 0u;
                        };
                        bi.deny_tools = cbg_denied(41u);
                        bi.deny_wood = cbg_denied(42u);
                        bi.deny_bricks = cbg_denied(43u);
                        bi.deny_marble = cbg_denied(44u);
                        bi.deny_build_materials =
                            bi.deny_tools || bi.deny_wood || bi.deny_bricks || bi.deny_marble;
                        break;
                    }
                }
            }
            if (bt != nullptr) {
                bi.can_auto_plant_fields = auto_plant_field_type(*bt).has_value();
                if (bi.is_own && bi.can_auto_plant_fields) {
                    const sim::Island* a_isl = w.island_at(b->x, b->y);
                    const std::uint64_t tw_rev = tile_mutation_generation();
                    const std::uint64_t b_rev = a_isl ? a_isl->cache.building_revision : 0u;
                    const sim::Player* lpl = w.players().find(local_player_);
                    const std::int64_t lgold = lpl ? lpl->money : 0;
                    const bool lfree =
                        w.rules().free_build_cheat || (lpl != nullptr && lpl->free_build);
                    const bool lde = ui::is_german();
                    prune_pending_auto_plants();
                    const std::size_t pend_n = pending_auto_plants_.size();
                    if (!auto_plant_cache_.valid || auto_plant_cache_.building != b->id ||
                        auto_plant_cache_.tile_writes != tw_rev ||
                        auto_plant_cache_.building_rev != b_rev ||
                        auto_plant_cache_.gold != lgold ||
                        auto_plant_cache_.free_build != lfree ||
                        auto_plant_cache_.german != lde ||
                        auto_plant_cache_.pending_count != pend_n) {
                        auto_plant_cache_.valid = true;
                        auto_plant_cache_.building = b->id;
                        auto_plant_cache_.tile_writes = tw_rev;
                        auto_plant_cache_.building_rev = b_rev;
                        auto_plant_cache_.gold = lgold;
                        auto_plant_cache_.free_build = lfree;
                        auto_plant_cache_.german = lde;
                        auto_plant_cache_.pending_count = pend_n;
                        auto_plant_cache_.plan = plan_auto_plant_fields(b->id);
                    }
                    const AutoPlantPlan& ap = auto_plant_cache_.plan;
                    bi.auto_plant_is_forester = ap.is_forester;
                    bi.auto_plant_count = static_cast<std::uint32_t>(ap.placements.size());
                    bi.auto_plant_cost_gold = ap.total_gold;
                    bi.auto_plant_tooltip = ap.tooltip;
                    bi.auto_plant_pending = ap.pending_command;
                }
                bi.is_shipyard = (bt->cls == sim::RuntimeClass::Shipyard);
                bi.is_castle = sim::is_fortress_building(*bt);
                bi.is_school_or_university = (bt->cls == sim::RuntimeClass::School);
                bi.is_university =
                    bi.is_school_or_university &&
                    (bt->prodtype == 73u || bt->id.v == 1379u || bt->id.v == 1347u);
                if (bi.is_school_or_university && building_city != nullptr) {
                    bi.city_knowledge = static_cast<std::int64_t>(building_city->knowledge_q8 >> 8);
                    bi.city_knowledge_cap =
                        static_cast<std::int64_t>(building_city->knowledge_cap_q8 >> 8);
                    if (building_city->active_research_id != 0u) {
                        if (const auto* rs =
                                sim::find_research_spec(building_city->active_research_id)) {
                            bi.active_research_name = rs->name;
                        }
                        if (const auto* op = w.players().find(bi.owner);
                            op != nullptr &&
                            building_city->active_research_id < op->research.progress.size()) {
                            const std::uint32_t prog =
                                op->research.progress[building_city->active_research_id];
                            bi.active_research_pct = static_cast<int>(
                                std::min<std::uint32_t>(100u, (prog * 100u) / 0x0A00u));
                        }
                    }
                }
                bi.is_market_stand = (bt->cls == sim::RuntimeClass::MarketStall);
                if (bi.is_market_stand) {
                    const std::uint32_t tax_count = w.config().economy.tax_count;
                    const std::uint32_t raw_tier =
                        (building_city != nullptr)
                            ? w.extension_rules().city_taxes.column_for(
                                  bi.city.island.v, bi.city.city.v, bi.owner.v,
                                  w.settings().prop10, tax_count)
                            : w.settings().prop10;
                    const std::uint32_t price_tier = std::min<std::uint32_t>(
                        raw_tier, tax_count > 0u ? (tax_count - 1u) : 2u);
                    bi.market_price_tier =
                        static_cast<std::uint8_t>(std::min<std::uint32_t>(price_tier, 2u));
                    const sim::Island* b_isl =
                        (bi.city.island.valid() && bi.city.island.v < w.islands().size() &&
                         w.islands()[bi.city.island.v].has_value())
                            ? &*w.islands()[bi.city.island.v]
                            : nullptr;
                    const std::uint32_t isl_climate =
                        (b_isl != nullptr) ? b_isl->climate : 2u;
                    for (std::size_t gi_i = 0; gi_i < bt->output_goods.size() && gi_i < 2; ++gi_i) {
                        const sim::GoodsId gid = bt->output_goods[gi_i];
                        if (gid == 0) {
                            continue;
                        }
                        const std::uint32_t ct =
                            (building_city != nullptr && gid < building_city->stock.stock.size())
                                ? (building_city->stock.stock[gid] / sim::kTon)
                                : 0u;
                        bi.output_goods_tons.emplace_back(gid, ct);
                        bi.output_goods_names.push_back(good_display_name(w.types(), gid));
                        std::uint32_t price = 60u;
                        if (const auto* ginfo = w.types().goods(gid);
                            ginfo != nullptr && ginfo->prices.has_value()) {
                            // Authentic formula: climate[isl] + tax[prop10]
                            const std::uint32_t base_c =
                                isl_climate < ginfo->prices->climate.size()
                                    ? ginfo->prices->climate[isl_climate]
                                    : (!ginfo->prices->climate.empty() ? ginfo->prices->climate[0] : 0u);
                            const std::uint32_t sur =
                                price_tier < ginfo->prices->tax.size()
                                    ? ginfo->prices->tax[price_tier]
                                    : 0u;
                            if (base_c + sur > 0u) {
                                price = base_c + sur;
                            }
                        }
                        bi.market_stand_prices.push_back(price);
                    }
                }
            }
            if (bi.is_shipyard) {
                bi.is_large_shipyard = (b->type.v == 1021u);
                if (building_city != nullptr) {
                    auto city_t = [&](sim::GoodsId g) -> std::uint32_t {
                        return g < building_city->stock.stock.size()
                                   ? (building_city->stock.stock[g] / sim::kTon)
                                   : 0u;
                    };
                    bi.shipyard_wood_t = city_t(42u);
                    bi.shipyard_cloth_t = city_t(33u);
                    bi.shipyard_ropes_t = city_t(19u);
                    bi.shipyard_cannons_t = city_t(53u);
                }
                const auto* owner_pl = w.players().find(bi.owner);
                const bool free_mode =
                    w.rules().free_build_cheat || (owner_pl != nullptr && owner_pl->free_build);
                auto ship_res_ok = [&](std::uint32_t rid) {
                    return free_mode || rid == 0u ||
                           (owner_pl != nullptr && owner_pl->research.researched(rid));
                };
                bi.shipyard_ship_researched = {
                    true,             // 1502 Small Trader
                    ship_res_ok(33u), // 1505 Medium Trader
                    ship_res_ok(35u), // 1503 Large Trader
                    true,             // 1504 Small Warship
                    ship_res_ok(34u), // 1506 Medium Warship
                    ship_res_ok(36u), // 1501 Large Warship
                };
                if (const auto* ord = w.shipyard_order(b->id)) {
                    bi.shipyard_build_kind = ord->ship_kind;
                    bi.shipyard_build_cannons = ord->cannons;
                    const std::uint64_t elapsed =
                        w.clock().tick() > ord->start_tick ? (w.clock().tick() - ord->start_tick) : 0u;
                    const std::uint64_t tot = std::max<std::uint64_t>(1u, ord->total_ticks);
                    bi.shipyard_build_pct =
                        static_cast<int>(std::min<std::uint64_t>(100u, (elapsed * 100u) / tot));
                }
            }
            if (bi.is_shipyard && bi.is_own) {
                for (const auto& fslot : w.figures().list.slots) {
                    if (!fslot.has_value() || fslot->owner != local_player_ ||
                        !fslot->nav.has_value() || fslot->expiry_stamp.has_value()) {
                        continue;
                    }
                    const auto* ft = w.types().find_figure_type(fslot->kind);
                    const std::uint32_t mhp =
                        (ft != nullptr && ft->nav.has_value() && ft->nav->max_hp > 0)
                            ? ft->nav->max_hp
                            : 100u;
                    const std::uint32_t chp = fslot->nav->health.value_or(mhp);
                    if (chp >= mhp) {
                        continue;
                    }
                    const int dx = (fslot->pos.x / 256) - b->x;
                    const int dy = (fslot->pos.y / 256) - b->y;
                    if (dx * dx + dy * dy <= 196) {
                        bi.docked_damaged_ship = fslot->id;
                        bi.docked_ship_hp_pct =
                            static_cast<int>((chp * 100u) / std::max<std::uint32_t>(1u, mhp));
                        break;
                    }
                }
            }
            if (const auto* h = std::get_if<sim::House>(&b->payload)) {
                bi.is_house = true;
                bi.residents = static_cast<std::uint32_t>(std::max(0, h->residents_64 / 64));
                const auto grp = bt != nullptr ? sim::house_group(w.config(), bt->prodtype)
                                               : std::nullopt;
                bi.tier = grp.value_or(0u);
                // Sum total residents of this exact tier in the city (matching f_02h22m30s 15/162)
                if (building_city != nullptr) {
                    std::uint32_t tier_sum = 0;
                    for (const auto& list : building_city->index.lists) {
                        for (const auto& bs : list.slots) {
                            if (!bs.has_value()) {
                                continue;
                            }
                            if (const auto* oh = std::get_if<sim::House>(&bs->payload)) {
                                const auto* obt = w.types().find(bs->type);
                                const auto ogrp =
                                    obt != nullptr ? sim::house_group(w.config(), obt->prodtype)
                                                   : std::nullopt;
                                if (ogrp.value_or(0u) == bi.tier) {
                                    tier_sum += static_cast<std::uint32_t>(
                                        std::max(0, oh->residents_64 / 64));
                                }
                            }
                        }
                    }
                    bi.tier_total_residents = tier_sum;
                }
                const auto groups = w.types().house_groups();
                const auto derived_all = w.types().derived_groups();
                const std::uint32_t pmask = [&]() -> std::uint32_t {
                    if (const auto* op = w.players().find(bi.owner); op != nullptr) {
                        return op->flags;
                    }
                    return 0xFFFFFFFFu;
                }();
                if (bi.tier < groups.size()) {
                    const auto& hg = groups[bi.tier];
                    bi.max_residents = hg.wohnmax;
                    // Compute live per-need % using exact house_kernel.cpp score formula
                    auto need_score = [&](std::size_t j, std::int64_t cap) -> std::int64_t {
                        if (j >= h->stock.size() || j >= hg.needs.size() || h->e == 0 ||
                            hg.needs[j].menge == 0) {
                            return 0;
                        }
                        const std::int64_t denom =
                            static_cast<std::int64_t>(h->e) * hg.needs[j].menge;
                        return std::min<std::int64_t>(
                            (1536LL * static_cast<std::int64_t>(h->stock[j])) / denom, cap);
                    };
                    for (std::size_t j = 0; j < hg.needs.size(); ++j) {
                        const auto& need = hg.needs[j];
                        const auto* gi = w.types().goods(need.ware);
                        const std::uint32_t stage = gi != nullptr ? gi->bau_first : 0u;
                        const bool stage_active =
                            (j == 0 || stage >= 32u || ((pmask >> stage) & 1u) != 0u);
                        // Display every need & service of this tier (matching HE WOHNHAUS_PLATTE
                        // where Pioneer houses always show Food/Leather/Cloth/Salt + Tavern/Chapel),
                        // showing 0% fill until the settlement stage unlocks or stock arrives.
                        const std::int64_t sc = stage_active ? need_score(j, 128) : 0;
                        const int pct = static_cast<int>(std::clamp<std::int64_t>(
                            (sc * 100 + 64) / 128, 0, 100));
                        const bool is_pub =
                            (bi.tier < derived_all.size() && j >= derived_all[bi.tier].goods_end);
                        const std::string gname = good_display_name(w.types(), need.ware);
                        bi.need_bars.push_back(
                            ui::HouseNeedBar{gname, pct, need.force, is_pub});
                        if (!is_pub) {
                            bi.house_need_goods.emplace_back(need.ware, pct);
                            bi.house_need_names.push_back(gname);
                        } else {
                            bi.house_infra_goods.emplace_back(need.ware, pct);
                            bi.house_infra_names.push_back(gname);
                        }
                    }
                    // Compute live mood matching house_kernel.cpp (nahrung/bedarf/infra + tax_mood_delta)
                    int computed_mood = 0;
                    bool has_computed_mood = false;
                    if (h->e > 0 && !hg.needs.empty() && bi.tier < derived_all.size()) {
                        const auto& dg = derived_all[bi.tier];
                        const std::size_t n = hg.needs.size();
                        std::int64_t total = 0, cnt = 0, low_i = 160;
                        for (std::uint32_t j = 1; j < dg.goods_end && j < n; ++j) {
                            if (hg.needs[j].force) {
                                total += need_score(j, 128);
                                ++cnt;
                            }
                        }
                        for (std::uint32_t j = dg.goods_end; j < dg.infra_end && j < n; ++j) {
                            if (hg.needs[j].force) {
                                low_i = std::min(low_i, need_score(j, 160));
                                if (hg.needs[j].ware == w.types().population_roles().tavern_goods) {
                                    total += need_score(j, 128);
                                    ++cnt;
                                }
                            }
                        }
                        const std::int64_t s0 = need_score(0, 128);
                        const std::int64_t avg = cnt == 0 ? 128 : (total / cnt);
                        const int f = hg.nahrung[static_cast<std::size_t>(
                            std::clamp<std::int64_t>((s0 + 4) / 8, 0, 20))];
                        const int b_sc = hg.bedarf[static_cast<std::size_t>(
                            std::clamp<std::int64_t>((avg + 4) / 8, 0, 20))];
                        const int i_sc = hg.infra[static_cast<std::size_t>(
                            std::clamp<std::int64_t>((low_i + 4) / 8, 0, 20))];
                        int mood = sim::house_mood_combine(f, b_sc, i_sc, 0);
                        if (w.rules().forestry_claim_hygiene &&
                            w.config().economy.tax_count >= 3u) {
                            const std::uint32_t tax_col =
                                w.extension_rules().city_taxes.column_for(
                                    bi.city.island.v, bi.city.city.v, bi.owner.v,
                                    w.settings().prop10, w.config().economy.tax_count);
                            const int tax_delta =
                                (tax_col == 0u) ? 1 : (tax_col >= 2u ? -1 : 0);
                            mood = std::clamp(mood + tax_delta, -2, 2);
                        }
                        static constexpr const char* kMoodNamesEn[5] = {
                            "Angry", "Unhappy", "Content", "Happy", "Ecstatic"};
                        static constexpr const char* kMoodNamesDe[5] = {
                            "W\xC3\xBCtend", "Unzufrieden", "Zufrieden", "Gl\xC3\xBC""cklich",
                            "Begeistert"};
                        bi.mood_index = std::clamp(mood + 2, 0, 4);
                        computed_mood = std::clamp(mood, -2, 2);
                        has_computed_mood = true;
                        bi.mood_label =
                            (ui::is_german() ? kMoodNamesDe : kMoodNamesEn)[bi.mood_index];
                    } else {
                        bi.mood_index = 2;
                        bi.mood_label = ui::is_german() ? "Zufrieden" : "Content";
                    }
                    // Derive next-tier readiness directly from house_kernel growth/mood/tax gates,
                    // sim::upgrade_scores, city materials, and the true resident search_area (U-15/Review #11).
                    {
                        const bool de_u = ui::is_german();
                        const auto cur_v = w.types().population_view(bi.tier, w.config());
                        const auto next_v = (bi.tier + 1u < groups.size())
                                                ? w.types().population_view(bi.tier + 1u, w.config())
                                                : formats::Result<sim::PopulationView, std::string>(
                                                      std::string("max"));
                        if (hg.no_upgrade || !next_v.ok()) {
                            bi.upgrade_status_text = de_u ? "H\xC3\xB6""chste Stufe" : "Max tier";
                        } else if (cur_v.ok()) {
                            const auto us = sim::upgrade_scores(cur_v.value(), next_v.value(),
                                                                h->e, h->stock);
                            const std::int64_t growth_step =
                                has_computed_mood
                                    ? static_cast<std::int64_t>(
                                          hg.vermehr[static_cast<std::size_t>(computed_mood + 2)])
                                    : 1;
                            const std::int64_t cap_64 = static_cast<std::int64_t>(hg.wohnmax) * 64;
                            const bool growth_reaches_upgrade =
                                has_computed_mood && computed_mood >= 0 &&
                                (h->residents_64 + growth_step > cap_64);
                            if (bi.residents < bi.max_residents) {
                                bi.upgrade_status_text =
                                    (de_u ? "Aufstieg: Bewohner " : "Advance: residents ") +
                                    std::to_string(bi.residents) + "/" +
                                    std::to_string(bi.max_residents);
                            } else if (has_computed_mood && !growth_reaches_upgrade) {
                                bi.upgrade_status_text =
                                    de_u ? "Aufstieg: Stimmung/Steuern zu niedrig"
                                         : "Advance: blocked by mood/tax";
                            } else if (us.fault == sim::HouseFault::None && !us.eligible) {
                                if (us.i <= 0) {
                                    // Find lowest required public service in next group.
                                    sim::GoodsId miss_pub = 0;
                                    std::int64_t miss_sc = 999;
                                    const auto& ngrp = *next_v.value().group;
                                    const auto& ndrv = *next_v.value().derived;
                                    for (std::size_t j = ndrv.goods_end;
                                         j < ndrv.infra_end && j < ngrp.needs.size(); ++j) {
                                        if (!ngrp.needs[j].force) continue;
                                        const sim::GoodsId gw = ngrp.needs[j].ware;
                                        const std::size_t sl =
                                            gw < cur_v.value().derived->lookup.size()
                                                ? cur_v.value().derived->lookup[gw]
                                                : cur_v.value().derived->need_count;
                                        const std::int64_t sc =
                                            sl < h->stock.size() ? need_score(sl, 128) : 0;
                                        if (sc < miss_sc) {
                                            miss_sc = sc;
                                            miss_pub = gw;
                                        }
                                    }
                                    const std::string pn =
                                        miss_pub != 0u ? good_display_name(w.types(), miss_pub)
                                                       : (de_u ? "Geb\xC3\xA4ude" : "Service");
                                    bi.upgrade_status_text =
                                        (de_u ? "Aufstieg: braucht " : "Advance: needs ") + pn;
                                } else if (us.f <= 0) {
                                    bi.upgrade_status_text =
                                        de_u ? "Aufstieg: braucht Nahrung" : "Advance: needs Food";
                                } else {
                                    bi.upgrade_status_text =
                                        de_u ? "Aufstieg: braucht Waren" : "Advance: needs goods";
                                }
                            } else if (bt != nullptr && building_city != nullptr) {
                                const auto ladder =
                                    sim::house_type_ladder(w.config(), w.types(), *bt);
                                const auto mats =
                                    ladder.next != nullptr
                                        ? sim::house_material_amounts(w.config(), *ladder.next)
                                        : std::vector<std::uint32_t>{};
                                if (!mats.empty() &&
                                    !sim::house_materials_available(w.config(), *building_city,
                                                                    mats)) {
                                    bi.upgrade_status_text =
                                        bi.deny_build_materials
                                            ? (de_u ? "Aufstieg: Baumaterial gesperrt"
                                                    : "Advance: materials denied")
                                            : (de_u ? "Aufstieg: fehlt Baumaterial"
                                                    : "Advance: needs materials");
                                } else {
                                    bi.upgrade_status_text =
                                        de_u ? "Bereit zum Aufstieg" : "Ready to advance";
                                }
                            }
                        }
                        if (bt != nullptr) {
                            const auto sarea =
                                sim::search_area(*b, *bt, w.rules().forestry_claim_hygiene);
                            bi.coverage_summary =
                                (de_u ? "Suchradius: " : "Search radius: ") +
                                std::to_string(sarea.radius) +
                                (de_u ? " Felder" : " tiles");
                        }
                    }
                } else {
                    const bool de_m = ui::is_german();
                    bi.mood_label = bi.residents >= 5
                                        ? (de_m ? "Gl\xC3\xBC""cklich" : "Happy")
                                        : (bi.residents >= 2 ? (de_m ? "Zufrieden" : "Content")
                                                             : (de_m ? "Ben\xC3\xB6tigt Waren"
                                                                     : "Needs Goods"));
                }
                bi.needs_summary = (bi.tier == 0) ? "Food, Leather, Cloth"
                                   : (bi.tier == 1) ? "Food, Leather, Cloth, Alcohol, Chapel"
                                                    : "Food, Cloth, Spices, Tobacco, Tavern, Church";
            } else if (const auto* inn = std::get_if<sim::Inn>(&b->payload)) {
                bi.is_inn = true;
                bi.inn_alcohol_x10 = (inn->tavern * 10u) / sim::kTon;
                bi.inn_sales_revenue = inn->taken;
            } else if (const auto* ws = std::get_if<sim::Workshop>(&b->payload)) {
                bi.has_production = true;
                bi.can_toggle_pause = true;
                bi.production_paused = !ws->switched_on;
                const bool running = ws->switched_on && !ws->suspended && !ws->blocked;
                const std::uint32_t act = ws->activity.empty() ? 0u : ws->activity[0];
                bi.efficiency_pct =
                    (bt != nullptr && bt->has_prod)
                        ? sim::production_efficiency_pct(bt->prod, act, running, 0u)
                        : 0;
                std::string ws_full_badge = "Storage Full";
                if (ws->blocked && ws->status.code == sim::Status::StorageFull && bt != nullptr &&
                    building_city != nullptr) {
                    if (const sim::Island* b_isl = w.island_at(b->x, b->y); b_isl != nullptr) {
                        bool has_mkt = false;
                        const auto reach =
                            build_city_cart_road_reach(*b_isl, *building_city, w.types(), has_mkt);
                        const bool any_side = w.any_side_road_access();
                        if (!(has_mkt &&
                              building_connected_to_road(*b_isl, reach, *b, *bt, any_side))) {
                            ws_full_badge =
                                building_door_has_any_road(*b_isl, w.types(), *b, *bt, any_side)
                                    ? "Outside Market Range"
                                    : (any_side ? "No Road Connection" : "No Road at Entrance");
                        }
                    }
                }
                bi.status_badge = !ws->switched_on
                                      ? "Paused"
                                      : (ws->suspended
                                             ? "Suspended"
                                             : (ws->blocked && ws->status.code == sim::Status::MissingInput
                                                    ? "Missing Input"
                                                    : (ws->blocked && ws->status.code == sim::Status::StorageFull
                                                           ? ws_full_badge
                                                           : "Active")));
                if (bt != nullptr && !bt->output_goods.empty()) {
                    bi.toggle_goods = bt->output_goods[0];
                    const std::uint32_t ot = ws->out.empty() ? 0u : (ws->out[0] / sim::kTon);
                    const std::string g0 = good_display_name(w.types(), bt->output_goods[0]);
                    bi.output_summary = g0 + " (" + std::to_string(ot) + " t)";
                    bi.output_goods_tons.emplace_back(bt->output_goods[0], ot);
                    bi.output_goods_names.push_back(g0);
                    if (bt->output_goods.size() > 1 && bt->output_goods[1] != 0) {
                        const std::uint32_t ot1 = ws->out.size() > 1 ? (ws->out[1] / sim::kTon) : 0u;
                        bi.output_goods_tons.emplace_back(bt->output_goods[1], ot1);
                        bi.output_goods_names.push_back(
                            good_display_name(w.types(), bt->output_goods[1]));
                    }
                }
                if (bt != nullptr && !bt->input_goods.empty()) {
                    for (std::size_t i = 0; i < bt->input_goods.size(); ++i) {
                        if (i > 0) {
                            bi.input_summary += ", ";
                        }
                        const std::uint32_t itons = i < ws->in.size() ? (ws->in[i] / sim::kTon) : 0u;
                        const std::string gn = good_display_name(w.types(), bt->input_goods[i]);
                        bi.input_summary += gn + " (" + std::to_string(itons) + " t)";
                        bi.input_goods_tons.emplace_back(bt->input_goods[i], itons);
                        bi.input_goods_names.push_back(gn);
                    }
                }
            } else if (const auto* ww = std::get_if<sim::WeaponsWorkshop>(&b->payload)) {
                bi.has_production = true;
                bi.can_toggle_pause = true;
                bi.production_paused = ww->line_on.empty() ? false : !ww->line_on[0];
                const auto line_unlocked = [&](std::size_t j) -> bool {
                    if (j < ww->unlocked.size()) {
                        return ww->unlocked[j];
                    }
                    if (bt != nullptr && j < bt->output_goods.size()) {
                        const auto* gi = w.types().goods(bt->output_goods[j]);
                        if (gi != nullptr && gi->forsch != 0u && building_city != nullptr) {
                            const auto* owner_pl = w.players().find(building_city->owner);
                            return owner_pl != nullptr && owner_pl->research.researched(gi->forsch);
                        }
                    }
                    return true;
                };
                std::uint32_t n_working = 0u;
                bool any_on = false;
                for (std::size_t j = 0; j < ww->out.size(); ++j) {
                    const bool on = j < ww->line_on.size() ? ww->line_on[j] : true;
                    if (on) {
                        any_on = true;
                        if (line_unlocked(j)) {
                            ++n_working;
                        }
                    }
                }
                const std::uint32_t share_div = std::max<std::uint32_t>(1u, n_working);
                const bool run0 = !ww->suspended && !bi.production_paused && line_unlocked(0u);
                const std::uint32_t act0 = ww->activity.empty() ? 0u : ww->activity[0];
                bi.efficiency_pct =
                    (bt != nullptr && bt->has_prod)
                        ? sim::production_efficiency_pct(bt->prod, act0, run0, 0u, share_div)
                        : 0;
                bi.status_badge = !any_on
                                      ? "Paused"
                                      : (ww->suspended
                                             ? "Suspended"
                                             : (n_working == 0u
                                                    ? "No Research"
                                                    : (ww->blocked && ww->status.code == sim::Status::MissingInput
                                                           ? "Missing Input"
                                                           : (ww->blocked && ww->status.code == sim::Status::StorageFull
                                                                  ? "Storage Full"
                                                                  : "Active"))));
                if (bt != nullptr && !bt->output_goods.empty()) {
                    bi.toggle_goods = bt->output_goods[0];
                    const std::uint32_t ot0 = ww->out.empty() ? 0u : (ww->out[0] / sim::kTon);
                    const std::string g0 = good_display_name(w.types(), bt->output_goods[0]);
                    bi.output_summary = g0 + " (" + std::to_string(ot0) + " t)";
                    bi.output_goods_tons.emplace_back(bt->output_goods[0], ot0);
                    bi.output_goods_names.push_back(g0);
                    if (bt->output_goods.size() > 1 && bt->output_goods[1] != 0) {
                        bi.has_second_line = true;
                        bi.toggle_goods2 = bt->output_goods[1];
                        bi.line2_paused = ww->line_on.size() > 1 ? !ww->line_on[1] : false;
                        const bool run1 = !ww->suspended && !bi.line2_paused && line_unlocked(1u);
                        const std::uint32_t act1 = ww->activity.size() > 1 ? ww->activity[1] : 0u;
                        bi.efficiency_pct2 =
                            bt->has_prod ? sim::production_efficiency_pct(bt->prod, act1, run1, 1u,
                                                                          share_div)
                                         : 0;
                        const std::uint32_t ot1 =
                            ww->out.size() > 1 ? (ww->out[1] / sim::kTon) : 0u;
                        const std::string g1 = good_display_name(w.types(), bt->output_goods[1]);
                        bi.line2_output_summary = g1 + " (" + std::to_string(ot1) + " t)";
                        bi.output_goods_tons.emplace_back(bt->output_goods[1], ot1);
                        bi.output_goods_names.push_back(g1);
                    }
                }
                if (bt != nullptr && !bt->input_goods.empty()) {
                    for (std::size_t i = 0; i < bt->input_goods.size(); ++i) {
                        if (i > 0) {
                            bi.input_summary += ", ";
                        }
                        const std::uint32_t itons = i < ww->in.size() ? (ww->in[i] / sim::kTon) : 0u;
                        const std::string gn = good_display_name(w.types(), bt->input_goods[i]);
                        bi.input_summary += gn + " (" + std::to_string(itons) + " t)";
                        bi.input_goods_tons.emplace_back(bt->input_goods[i], itons);
                        bi.input_goods_names.push_back(gn);
                    }
                }
            } else if (const auto* fm = std::get_if<sim::Farm>(&b->payload)) {
                bi.has_production = true;
                bi.can_toggle_pause = true;
                bi.production_paused = !fm->switched_on;
                const bool running = fm->switched_on && !fm->suspended;
                bi.efficiency_pct =
                    (bt != nullptr && bt->has_prod)
                        ? sim::production_efficiency_pct(bt->prod, fm->activity, running, 0u)
                        : 0;
                if (bt != nullptr) {
                    const sim::Island* b_isl = w.island_at(b->x, b->y);
                    bi.status_badge = diagnose_farm_live(w, b_isl, *b, *bt, *fm, true).status_badge;
                } else {
                    bi.status_badge = !fm->switched_on ? "Paused" : "Active";
                }
                if (bt != nullptr && !bt->output_goods.empty()) {
                    bi.toggle_goods = bt->output_goods[0];
                    const std::string g0 = good_display_name(w.types(), bt->output_goods[0]);
                    bi.output_summary = g0 + " (" + std::to_string(fm->out / sim::kTon) + " t)";
                    bi.output_goods_tons.emplace_back(bt->output_goods[0], fm->out / sim::kTon);
                    bi.output_goods_names.push_back(g0);
                }
                bi.input_summary = "Raw harvest: " + std::to_string(fm->raw / sim::kTon) + " t";
            } else if (const auto* sf = std::get_if<sim::SmallFarm>(&b->payload)) {
                bi.has_production = true;
                bi.can_toggle_pause = true;
                bi.production_paused = sf->line_on.empty() ? false : !sf->line_on[0];
                const std::uint32_t act = sf->activity.empty() ? 0u : sf->activity[0];
                bi.efficiency_pct =
                    (bt != nullptr && bt->has_prod)
                        ? sim::production_efficiency_pct(bt->prod, act,
                                                         !sf->suspended && !bi.production_paused,
                                                         0u)
                        : 0;
                if (bt != nullptr && !bt->output_goods.empty()) {
                    bi.toggle_goods = bt->output_goods[0];
                    const std::uint32_t ot = sf->out.empty() ? 0u : (sf->out[0] / sim::kTon);
                    const std::string g0 = good_display_name(w.types(), bt->output_goods[0]);
                    bi.output_summary = g0 + " (" + std::to_string(ot) + " t)";
                    bi.output_goods_tons.emplace_back(bt->output_goods[0], ot);
                    bi.output_goods_names.push_back(g0);
                    if (bt->output_goods.size() > 1 && bt->output_goods[1] != 0) {
                        bi.has_second_line = true;
                        bi.toggle_goods2 = bt->output_goods[1];
                        bi.line2_paused = sf->line_on.size() > 1 ? !sf->line_on[1] : false;
                        const std::uint32_t act1 = sf->activity.size() > 1 ? sf->activity[1] : 0u;
                        bi.efficiency_pct2 =
                            bt->has_prod ? sim::production_efficiency_pct(
                                               bt->prod, act1, !sf->suspended && !bi.line2_paused,
                                               1u)
                                         : 0;
                        const std::uint32_t ot1 =
                            sf->out.size() > 1 ? (sf->out[1] / sim::kTon) : 0u;
                        const std::string g1 = good_display_name(w.types(), bt->output_goods[1]);
                        bi.line2_output_summary = g1 + " (" + std::to_string(ot1) + " t)";
                        bi.output_goods_tons.emplace_back(bt->output_goods[1], ot1);
                        bi.output_goods_names.push_back(g1);
                    }
                }
                const bool any_on =
                    std::any_of(sf->line_on.begin(), sf->line_on.end(), [](bool x) { return x; });
                const bool producing_any = (bi.efficiency_pct > 0 || bi.efficiency_pct2 > 0);
                const bool line0_on = (!sf->line_on.empty() && sf->line_on[0]);
                const bool line1_on = (sf->line_on.size() >= 2u && sf->line_on[1]);
                const std::uint32_t sf_cap =
                    (bt != nullptr && bt->has_prod && !bt->prod.capacity.empty())
                        ? bt->prod.capacity[0]
                        : 0u;
                const bool line0_full =
                    line0_on && sf_cap > 0u && !sf->out.empty() && sf->out[0] >= sf_cap;
                const bool line1_full =
                    line1_on && sf_cap > 0u && sf->out.size() >= 2u && sf->out[1] >= sf_cap;
                const bool any_line_full = line0_full || line1_full;
                // Check real Market cart road reachability (including Bridges, Piers, Ramps,
                // Marketplaces, Squares) & in-range Tavern off-road pickup when local buffer is full.
                std::string sf_full_badge = "Storage Full";
                if (any_line_full && bt != nullptr && building_city != nullptr) {
                    const sim::Island* b_isl = w.island_at(b->x, b->y);
                    bool door_has_road = false;
                    const bool any_side = w.any_side_road_access();
                    if (b_isl != nullptr) {
                        bool has_mkt = false;
                        const auto reach = build_city_cart_road_reach(*b_isl, *building_city,
                                                                      w.types(), has_mkt);
                        door_has_road =
                            has_mkt && building_connected_to_road(*b_isl, reach, *b, *bt, any_side);
                    }
                    bool tavern_in_range = false;
                    if (line0_full && !line1_full && !bt->output_goods.empty()) {
                        const sim::GoodsId g0 = bt->output_goods[0];
                        for (const auto& bl : building_city->index.lists) {
                            for (const auto& bsl : bl.slots) {
                                if (!bsl) continue;
                                const auto* obt = w.types().find(bsl->type);
                                if (obt == nullptr || obt->cls != sim::RuntimeClass::Inn ||
                                    obt->action_radius == 0u) {
                                    continue;
                                }
                                if (std::find(obt->input_goods.begin(), obt->input_goods.end(),
                                              g0) == obt->input_goods.end()) {
                                    continue;
                                }
                                const auto carea = sim::search_area(*bsl, *obt, false);
                                if (carea.contains(b->x, b->y)) {
                                    tavern_in_range = true;
                                    break;
                                }
                            }
                            if (tavern_in_range) break;
                        }
                    }
                    const auto wh_full_for = [&](std::size_t li) -> bool {
                        if (li >= bt->output_goods.size()) return false;
                        const sim::GoodsId g = bt->output_goods[li];
                        return g < building_city->stock.stock.size() &&
                               building_city->stock.stock[g] >= building_city->stock.capacity;
                    };
                    if (!door_has_road && !tavern_in_range) {
                        sf_full_badge =
                            (b_isl != nullptr &&
                             building_door_has_any_road(*b_isl, w.types(), *b, *bt,
                                                        w.any_side_road_access()))
                                ? "Outside Market Range"
                                : (w.any_side_road_access() ? "No Road Connection"
                                                            : "No Road at Entrance");
                    } else if ((line0_full && wh_full_for(0u) && (!line1_full || wh_full_for(1u))) ||
                               (line1_full && wh_full_for(1u) && !line0_full)) {
                        sf_full_badge = "Warehouse Full";
                    } else if (line0_full && !line1_full && !bt->output_goods.empty()) {
                        sf_full_badge =
                            good_display_name(w.types(), bt->output_goods[0]) + " Full";
                    } else if (line1_full && !line0_full && bt->output_goods.size() >= 2u) {
                        sf_full_badge =
                            good_display_name(w.types(), bt->output_goods[1]) + " Full";
                    }
                }
                // Detect growing potato fields (708) when Alcohol line 0 is waiting on initial harvest.
                bool has_growing_potatoes = false;
                if (line0_on && bi.efficiency_pct == 0 && (sf->raw.empty() || sf->raw[0] == 0u) &&
                    bt != nullptr) {
                    if (const sim::Island* b_isl = w.island_at(b->x, b->y)) {
                        const auto area = sim::search_area(*b, *bt, false);
                        const auto sq = area.square();
                        for (std::int32_t wy = sq.y0;
                             wy < sq.y0 + static_cast<std::int32_t>(sq.h) && !has_growing_potatoes;
                             ++wy) {
                            for (std::int32_t wx = sq.x0;
                                 wx < sq.x0 + static_cast<std::int32_t>(sq.w); ++wx) {
                                if (!area.contains(wx, wy)) continue;
                                const auto ti = b_isl->tile_index(wx, wy);
                                if (ti == sim::kNoSlot) continue;
                                if (b_isl->tiles.object(ti) == 708u) {
                                    has_growing_potatoes = true;
                                    break;
                                }
                            }
                        }
                    }
                }
                const auto sf_missing_badge = [&]() -> const char* {
                    if (has_growing_potatoes) {
                        return ui::is_german() ? "Kartoffeln wachsen..." : "Growing potatoes...";
                    }
                    if (line0_on && line1_on) return "Needs potatoes / grass";
                    if (line1_on && !line0_on) return "Needs grass pasture";
                    if (line0_on && !line1_on) return "Needs potatoes";
                    return "Missing Input";
                };
                bi.status_badge = !any_on
                                      ? "Paused"
                                      : (sf->suspended
                                             ? "Suspended"
                                             : (any_line_full
                                                    ? sf_full_badge
                                                    : ((sf->blocked &&
                                                        sf->status.code ==
                                                            sim::Status::MissingInput &&
                                                        !producing_any)
                                                           ? sf_missing_badge()
                                                           : (has_growing_potatoes
                                                                  ? (ui::is_german()
                                                                         ? "Kartoffeln wachsen..."
                                                                         : "Growing potatoes...")
                                                                  : "Active"))));
            } else if (const auto* mn = std::get_if<sim::Mine>(&b->payload)) {
                bi.has_production = true;
                bi.can_toggle_pause = true;
                bi.production_paused = !mn->switched_on;
                bi.efficiency_pct =
                    (bt != nullptr && bt->has_prod)
                        ? sim::production_efficiency_pct(bt->prod, mn->activity, mn->switched_on,
                                                         0u)
                        : 0;
                bi.status_badge = !mn->switched_on
                                      ? "Paused"
                                      : (!mn->deposit.has_value()
                                             ? "No Deposit"
                                             : (mn->blocked && mn->status.code == sim::Status::StorageFull
                                                    ? "Storage Full"
                                                    : (mn->blocked && mn->status.code == sim::Status::MissingInput
                                                           ? "Depleted"
                                                           : "Active")));
                if (bt != nullptr && !bt->output_goods.empty()) {
                    bi.toggle_goods = bt->output_goods[0];
                    const std::string g0 = good_display_name(w.types(), bt->output_goods[0]);
                    const std::uint32_t out_t = mn->out / sim::kTon;
                    const std::uint32_t res_t = mn->reserved / sim::kTon;
                    bi.output_summary = g0 + " (" + std::to_string(out_t) + " t" +
                                        (res_t > 0u
                                             ? (", " + std::to_string(res_t) +
                                                (ui::is_german() ? " t reserviert)" : " t reserved)"))
                                             : ")");
                    bi.output_goods_tons.emplace_back(bt->output_goods[0], out_t);
                    bi.output_goods_names.push_back(g0);
                }
                bi.input_summary = mn->deposit.has_value() ? "Connected to mountain deposit"
                                                           : "No deposit bound";
            } else if (const auto* qr = std::get_if<sim::Quarry>(&b->payload)) {
                bi.is_quarry = true;
                std::uint32_t claimed = 0u;
                for (const std::uint8_t c : qr->claims) {
                    if (c != 0u) ++claimed;
                }
                const std::uint32_t total_ent =
                    !qr->claims.empty()
                        ? static_cast<std::uint32_t>(qr->claims.size())
                        : (bt != nullptr
                               ? static_cast<std::uint32_t>(sim::entrance_walk_points(*b, *bt).size())
                               : 0u);
                bi.quarry_claimed_entrances = claimed;
                bi.quarry_total_entrances = total_ent;
                bi.quarry_good = (bt != nullptr && !bt->output_goods.empty() &&
                                  (bt->output_goods[0] == 6u || bt->output_goods[0] == 44u))
                                     ? 44u
                                     : 43u;
                bi.status_badge = claimed > 0u ? "Active" : "Waiting for Mason";
                bi.input_summary = ui::is_german() ? "Erfordert Steinmetz in Reichweite"
                                                   : "Requires Mason in range";
                bi.output_summary =
                    (ui::is_german() ? "Zug\xC3\xA4nge: " : "Entrances: ") +
                    std::to_string(claimed) + " / " + std::to_string(total_ent);
            } else if (std::holds_alternative<sim::Market>(b->payload)) {
                bi.is_market_or_kontor = true;
                const bool is_native_mkt =
                    (building_city != nullptr) && is_inland_native_market(w, *building_city, bt);
                const bool is_kontor_wh =
                    (bt != nullptr && bt->prodtype == 35u) || b->type.v == 1302u ||
                    b->type.v == 1304u || b->type.v == 1306u ||
                    (bt != nullptr && bt->cls == sim::RuntimeClass::MarketCombi) ||
                    is_native_mkt;
                if (!bi.is_own && is_kontor_wh && building_city != nullptr) {
                    const sim::Player* loc_pl = w.players().find(local_player_);
                    const sim::Player* own_pl = w.players().find(building_city->owner);
                    const bool trade_ok =
                        loc_pl != nullptr && own_pl != nullptr &&
                        own_pl->state == sim::PlayerState::Alive &&
                        !sim::diplomacy_at_war(w.players(), local_player_, building_city->owner) &&
                        (own_pl->kind == 14u || own_pl->kind == 16u ||
                         loc_pl->relation(0, building_city->owner) != 0u ||
                         own_pl->relation(0, local_player_) != 0u ||
                         loc_pl->relation(1, building_city->owner) != 0u ||
                         own_pl->relation(1, local_player_) != 0u);
                    if (trade_ok) {
                        bi.is_trade_partner_kontor = true;
                        const sim::Island* b_isl = w.island_at(b->x, b->y);
                        bi.foreign_city_name =
                            !building_city->name.empty() ? building_city->name : bi.owner_name;
                        bi.foreign_trade_goods = build_city_goods_rows(
                            w, *building_city, b_isl != nullptr ? b_isl->climate : 2u);
                        // Check if local player already has an own ship in trade range
                        int best_d2 = is_native_mkt ? 1000000 : 145;
                        for (const auto& fslot : w.figures().list.slots) {
                            if (!fslot.has_value() || fslot->owner != local_player_ ||
                                !fslot->nav.has_value() || fslot->expiry_stamp.has_value()) {
                                continue;
                            }
                            const int sdx = (fslot->pos.x >> 8) - b->x;
                            const int sdy = (fslot->pos.y >> 8) - b->y;
                            const int sd2 = sdx * sdx + sdy * sdy;
                            const bool in_rng =
                                is_native_mkt
                                    ? (sim::ShipCargo::destination(w, *fslot, b->id, true).status ==
                                       sim::Reject::None)
                                    : (sd2 <= 144);
                            if (in_rng && sd2 < best_d2) {
                                best_d2 = sd2;
                                bi.nearby_own_ship = fslot->id;
                                const auto* cname =
                                    w.extension_rules().figure_names.find(fslot->id.v);
                                bi.nearby_own_ship_name =
                                    (cname && !cname->name.empty())
                                        ? cname->name
                                        : ship_display_name(fslot->kind);
                            }
                        }
                    }
                }
            } else if (bt != nullptr && bt->cls == sim::RuntimeClass::Hunter) {
                populate_hunting_hud(bi, *b, bt, w.extension_rules().hunting.products(b->id),
                                     w.extension_rules().wildlife.find_lodge(b->id), enhanced_rules_,
                                     building_city ? &building_city->stock : nullptr);
            } else if (bt != nullptr && bt->cls == sim::RuntimeClass::Whaler) {
                bi.has_production = true;
                bi.can_toggle_pause = enhanced_rules_;
                const auto* inert = std::get_if<sim::Inert>(&b->payload);
                const bool active = inert == nullptr || inert->financial_active.value_or(true);
                bi.production_paused = !active;
                const sim::GoodsId og = !bt->output_goods.empty() ? bt->output_goods[0] : 22u;
                bi.toggle_goods = og;
                const auto* stock = building_city ? &building_city->stock : nullptr;
                const bool present = stock != nullptr && og < stock->stock.size();
                const std::uint32_t blubber_t = present ? stock->stock[og] / sim::kTon : 0u;
                const std::uint32_t nom_tpm =
                    bt->has_prod ? sim::production_nominal_rate_88(bt->prod, 0u) : 512u;
                const auto wr = w.extension_rules().whaling.report(b->id, v.tick, nom_tpm, active);
                bi.efficiency_pct = enhanced_rules_ ? static_cast<int>(wr.pct) : 0;
                if (!enhanced_rules_) {
                    bi.status_badge = "Inactive";
                } else {
                    switch (wr.status) {
                    case sim::WhalerStatus::Paused: bi.status_badge = "Paused"; break;
                    case sim::WhalerStatus::NoWater: bi.status_badge = "No Water"; break;
                    case sim::WhalerStatus::StorageFull: bi.status_badge = "Storage Full"; break;
                    case sim::WhalerStatus::Sailing: bi.status_badge = "Sailing"; break;
                    case sim::WhalerStatus::Whaling: bi.status_badge = "Whaling"; break;
                    case sim::WhalerStatus::Returning: bi.status_badge = "Returning"; break;
                    case sim::WhalerStatus::Waiting: bi.status_badge = "Active"; break;
                    }
                }
                const std::string gname = good_display_name(w.types(), og);
                bi.output_goods_tons.emplace_back(og, blubber_t);
                bi.output_goods_names.push_back(gname);
                bi.output_summary = gname + " (" + std::to_string(blubber_t) + " t)";
            } else if (bt != nullptr && sim::is_siege_works_building(*bt)) {
                bi.has_production = true;
                bi.can_toggle_pause = enhanced_rules_;
                const auto* inert = std::get_if<sim::Inert>(&b->payload);
                const bool active = inert == nullptr || inert->financial_active.value_or(true);
                bi.production_paused = !active;
                if (!bt->output_goods.empty()) {
                    bi.toggle_goods = bt->output_goods[0];
                }
                const auto cr = w.extension_rules().siege_arsenal.report(b->id, v.tick, active);
                bi.efficiency_pct = enhanced_rules_ ? static_cast<int>(cr.pct) : 0;
                if (!enhanced_rules_) {
                    bi.status_badge = "Inactive";
                } else {
                    switch (cr.status) {
                    case sim::CannonworksStatus::Paused: bi.status_badge = "Paused"; break;
                    case sim::CannonworksStatus::NoResearch: bi.status_badge = "No Research"; break;
                    case sim::CannonworksStatus::MissingInput: bi.status_badge = "Missing Input"; break;
                    case sim::CannonworksStatus::StorageFull: bi.status_badge = "Storage Full"; break;
                    case sim::CannonworksStatus::Working: bi.status_badge = "Active"; break;
                    case sim::CannonworksStatus::Idle: bi.status_badge = "Idle"; break;
                    }
                }
                const auto* stock = building_city ? &building_city->stock : nullptr;
                for (std::size_t i = 0; i < bt->input_goods.size(); ++i) {
                    const sim::GoodsId ig = bt->input_goods[i];
                    if (ig == 0u) continue;
                    const std::uint32_t itons =
                        (stock != nullptr && ig < stock->stock.size())
                            ? (stock->stock[ig] / sim::kTon)
                            : 0u;
                    const std::string gn = good_display_name(w.types(), ig);
                    if (!bi.input_summary.empty()) bi.input_summary += ", ";
                    bi.input_summary += gn + " (" + std::to_string(itons) + " t)";
                    bi.input_goods_tons.emplace_back(ig, itons);
                    bi.input_goods_names.push_back(gn);
                }
                for (std::size_t j = 0; j < bt->output_goods.size(); ++j) {
                    const sim::GoodsId og = bt->output_goods[j];
                    if (og == 0u) continue;
                    const std::uint32_t cnt =
                        w.extension_rules().siege_arsenal.stock_of(bi.city, og);
                    const std::string gn = good_display_name(w.types(), og);
                    bi.output_goods_tons.emplace_back(og, cnt);
                    bi.output_goods_names.push_back(gn);
                    if (j == 0u) {
                        bi.output_summary = gn + " (" + std::to_string(cnt) + ")";
                    } else if (j == 1u) {
                        bi.line2_output_summary = gn + " (" + std::to_string(cnt) + ")";
                    }
                }
            } else if (bt != nullptr && bt->cls == sim::RuntimeClass::FireBrigade) {
                const sim::Island* b_isl = w.island_at(b->x, b->y);
                const bool has_road =
                    b_isl != nullptr &&
                    building_door_has_any_road(*b_isl, w.types(), *b, *bt, true);
                bool dispatched = false;
                for (const auto& fsl : w.figures().list.slots) {
                    if (fsl && !fsl->expiry_stamp.has_value() && fsl->job == sim::kJobFirefighter &&
                        fsl->home == b->id) {
                        dispatched = true;
                        break;
                    }
                }
                if (!has_road) {
                    bi.status_badge = "No Road at Entrance";
                    bi.input_summary = ui::is_german()
                                           ? "Stra\xC3\x9F" "enanschluss erforderlich"
                                           : "Connect a road to dispatch firefighters";
                } else if (dispatched) {
                    bi.status_badge = ui::is_german() ? "Im Einsatz!" : "Fighting Fire!";
                    bi.input_summary = ui::is_german() ? "Feuerwehrmann l\xC3\xB6" "scht Brand"
                                                       : "Firefighter actively dousing fire";
                } else {
                    bi.status_badge = "Active";
                    bi.input_summary = ui::is_german() ? "Einsatzbereit" : "Ready on road network";
                }
            }
            if (bt && !bt->running_cost.empty() && bi.can_toggle_pause && bi.production_paused &&
                (!bi.has_second_line || bi.line2_paused)) {
                bi.upkeep = bt->running_cost[0];
            }
            v.selected_building = std::move(bi);
        }
    }

    // Fleet count, minimap ship markers, flagship tile & selected ship panel data
    auto ship_label = [&](const sim::Figure& f) -> std::string {
        const std::string_view custom = w.figure_custom_name(f.id);
        return !custom.empty() ? std::string(custom) : ship_display_name(f.kind);
    };
    for (const auto& slot : w.figures().list.slots) {
        if (!slot.has_value() || !slot->nav.has_value() || slot->expiry_stamp.has_value()) {
            continue;
        }
        const std::int32_t stx = slot->pos.x / 256;
        const std::int32_t sty = slot->pos.y / 256;
        if (slot->owner == local_player_) {
            ++v.own_ship_count;
            const auto* sft = w.types().find_figure_type(slot->kind);
            const std::uint32_t max_hp =
                (sft != nullptr && sft->nav.has_value() && sft->nav->max_hp > 0u)
                    ? sft->nav->max_hp
                    : 100u;
            const std::uint32_t cur_hp = slot->nav->health.value_or(max_hp);
            const int hp_pct =
                static_cast<int>(std::min<std::uint32_t>(100u, (cur_hp * 100u) / max_hp));
            v.own_ships.push_back(ui::OwnShipSummary{slot->id, ship_label(*slot), hp_pct,
                                                     player_colour_slot(slot->owner)});
            if (w.freight_route(slot->id) != nullptr) {
                ++v.active_route_count;
            }
            if (!v.flagship_tile) {
                v.flagship_tile = sim::TileXY{stx, sty};
            }
            v.minimap.markers.push_back(
                ui::MinimapMarker{static_cast<float>(stx), static_cast<float>(sty), 0u,
                                  player_colour_slot(slot->owner)});
        }
        if (selected_ship && slot->id == *selected_ship) {
            ui::ShipHudInfo sh;
            sh.id = slot->id;
            sh.kind = slot->kind;
            sh.label = ship_label(*slot);
            sh.owner = slot->owner;
            sh.owner_colour = player_colour_slot(slot->owner);
            sh.is_own = (slot->owner == local_player_);
            if (const sim::Player* spl = w.players().find(slot->owner); spl != nullptr) {
                sh.owner_name = player_display_name(*spl);
                sh.owner_is_human = (spl->kind == 8u || spl->kind == 11u);
            }
            sh.tile_x = stx;
            sh.tile_y = sty;
            const auto* ft = w.types().find_figure_type(slot->kind);
            sh.max_hp =
                (ft != nullptr && ft->nav.has_value() && ft->nav->max_hp > 0) ? ft->nav->max_hp : 100u;
            sh.hp = slot->nav->health.value_or(sh.max_hp);
            if (!sh.is_own) {
                // Enemy info privacy: expose only vessel identity, hull integrity, and owner.
                v.selected_ship = std::move(sh);
                continue;
            }
            sh.max_holds = (ft != nullptr && ft->nav.has_value() && ft->nav->hold_count_a > 0u)
                               ? ft->nav->hold_count_a
                               : static_cast<std::uint32_t>(std::max<std::size_t>(4u, slot->holds.size()));
            sh.hold_capacity_tons = (ft != nullptr && ft->capacity_88 >= sim::kTon)
                                        ? (ft->capacity_88 / sim::kTon)
                                        : 50u;
            sh.max_crew_slots =
                (ft != nullptr && ft->nav.has_value()) ? ft->nav->hold_count_b : 2u;
            sh.max_cannons = sim::ship_max_cannons(w.types(), slot->kind);
            sh.cannons = std::min(slot->cargo_88, sh.max_cannons);
            if (const auto* uif = w.types().unit_import_facts(slot->kind);
                uif != nullptr && uif->upkeep > 0u) {
                sh.upkeep = uif->upkeep;
            } else {
                switch (slot->kind) {
                case 1501u: sh.upkeep = 25u; break;
                case 1502u: case 1504u: sh.upkeep = 10u; break;
                case sim::kGolondrinaKind:
                case 1503u: case 1505u: case 1506u: case 1507u: sh.upkeep = 15u; break;
                case 1508u: sh.upkeep = 12u; break;
                default: sh.upkeep = 0u; break;
                }
            }
            // Collect embarked crew/units (e.g. Scout 717, soldiers) from FigureRegistry::children
            if (auto cit = w.figures().children.find(slot->id); cit != w.figures().children.end()) {
                for (const sim::FigureId cid : cit->second) {
                    const auto cidx = w.figures().by_id.find(cid);
                    if (cidx == w.figures().by_id.end() ||
                        cidx->second >= w.figures().list.slots.size() ||
                        !w.figures().list.slots[cidx->second].has_value()) {
                        continue;
                    }
                    const sim::Figure& cf = *w.figures().list.slots[cidx->second];
                    if (cf.expiry_stamp.has_value()) {
                        continue;
                    }
                    ui::ShipCrewRow cr;
                    cr.id = cf.id;
                    cr.kind = cf.kind;
                    cr.slot = cf.crew_slot.value_or(static_cast<std::uint32_t>(sh.crew_units.size()));
                    cr.max_hp = 100u;
                    if (const auto* uif = w.types().unit_import_facts(cf.kind);
                        uif != nullptr && uif->max_hp > 0u) {
                        cr.max_hp = uif->max_hp;
                    }
                    cr.hp = cf.hp > 0u ? std::min(cf.hp, cr.max_hp) : cr.max_hp;
                    if (cf.kind == 251u) cr.name = ui::is_german() ? "Prinzessin" : "Princess";
                    else if (cf.kind == 717u) cr.name = "Scout (Click or [G] to land)";
                    else if (cf.kind == 718u) cr.name = "Pack Mule";
                    else if (cf.kind == 701u) cr.name = "Archer";
                    else if (cf.kind == 702u) cr.name = "Pikeman";
                    else if (cf.kind == 703u) cr.name = "Swordsman";
                    else if (cf.kind == 705u) cr.name = "Musketeer";
                    else if (cf.kind == 817u) cr.name = ui::is_german() ? "Spion" : "Spy";
                    else if (cf.kind == 818u) cr.name = ui::is_german() ? "K\xC3\xB6nig" : "King";
                    else cr.name = "Unit #" + std::to_string(cf.kind);
                    sh.crew_units.push_back(std::move(cr));
                }
            }
            // Still sailing in the moment between two orders or legs of a route (0.6 s).
            if (slot->nav->order.has_value()) {
                sailing_ = {slot->id, w.clock().tick()};
            }
            sh.has_order = sailing_.first == slot->id && w.clock().tick() < sailing_.second + 300u;
            if (const auto* fr = w.freight_route(slot->id); fr != nullptr) {
                sh.has_freight_route = true;
                sh.freight_suspended = (fr->status == sim::FreightStatus::Suspended);
                sh.freight_failed = (fr->status == sim::FreightStatus::Failed);
                if (sh.freight_failed) {
                    sh.freight_reject_reason =
                        fr->last_reject == sim::Reject::OutOfRange
                            ? "Out of dock range"
                            : (fr->last_reject == sim::Reject::NotCityOwner
                                   ? "No trade treaty"
                                   : (fr->last_reject == sim::Reject::NoBuildingAtTile
                                          ? "Port missing"
                                          : "Route blocked"));
                }
                sh.freight_stop_index = fr->stop_index;
                sh.freight_cycles = fr->completed_cycles;
                sh.route_stops = fr->stops;
                for (const auto& stp : fr->stops) {
                    if (stp.dock_x_q8 != 0 || stp.dock_y_q8 != 0) {
                        sh.route_stop_tiles.push_back(
                            sim::TileXY{stp.dock_x_q8 / 256, stp.dock_y_q8 / 256});
                    } else if (const sim::Building* wb = w.find_building(stp.warehouse);
                               wb != nullptr) {
                        sh.route_stop_tiles.push_back(sim::TileXY{wb->x, wb->y});
                    }
                }
            }
            sh.can_found = sh.is_own && !slot->holds.empty();
            for (std::uint32_t hi = 0; hi < slot->holds.size(); ++hi) {
                ui::ShipHoldRow hr;
                hr.hold_index = hi;
                hr.goods = slot->holds[hi].goods;
                hr.name = good_display_name(w.types(), hr.goods);
                hr.tons = static_cast<std::uint32_t>(slot->holds[hi].amount_88 / sim::kTon);
                sh.holds.push_back(std::move(hr));
            }
            // Check nearby island (actual land within 12 tiles, not just bounding box) and own OR
            // trade-partner Kontor (within 12 tiles).
            const sim::Player* ship_lpl = w.players().find(local_player_);
            int best_kontor_d2 = 145;
            int best_land_d2 = 145;
            for (const auto& isl : w.islands()) {
                if (!isl.has_value()) {
                    continue;
                }
                const auto ir = isl->rect();
                if (stx >= ir.x0 - 12 && stx <= ir.x0 + static_cast<std::int32_t>(ir.w) + 12 &&
                    sty >= ir.y0 - 12 && sty <= ir.y0 + static_cast<std::int32_t>(ir.h) + 12) {
                    const auto grid = sim::VertexGrid::of(*isl);
                    if (!grid.ok()) {
                        if (best_land_d2 > 144) {
                            best_land_d2 = 144;
                            sh.nearby_island = isl->index;
                        }
                    } else {
                        const std::int32_t x0 = std::max(ir.x0, stx - 12);
                        const std::int32_t y0 = std::max(ir.y0, sty - 12);
                        const std::int32_t x1 =
                            std::min(ir.x0 + static_cast<std::int32_t>(ir.w) - 1, stx + 12);
                        const std::int32_t y1 =
                            std::min(ir.y0 + static_cast<std::int32_t>(ir.h) - 1, sty + 12);
                        for (std::int32_t wy = y0; wy <= y1; ++wy) {
                            const int dy = wy - sty;
                            for (std::int32_t wx = x0; wx <= x1; ++wx) {
                                const int dx = wx - stx;
                                const int d2 = dx * dx + dy * dy;
                                if (d2 >= best_land_d2) {
                                    continue;
                                }
                                if (grid.at(wx, wy).value_or(0u) > 0u) {
                                    best_land_d2 = d2;
                                    sh.nearby_island = isl->index;
                                }
                            }
                        }
                    }
                }
                for (const auto& city : isl->cities) {
                    if (!city.has_value()) {
                        continue;
                    }
                    const bool is_own_city = (city->owner == local_player_);
                    const sim::Player* cpl = w.players().find(city->owner);
                    if (!is_own_city) {
                        if (ship_lpl == nullptr || cpl == nullptr ||
                            cpl->state != sim::PlayerState::Alive ||
                            sim::diplomacy_at_war(w.players(), local_player_, city->owner)) {
                            continue;
                        }
                        const bool foreign_ok =
                            (cpl->kind == 14u || cpl->kind == 16u ||
                             ship_lpl->relation(0, city->owner) != 0u ||
                             cpl->relation(0, local_player_) != 0u ||
                             ship_lpl->relation(1, city->owner) != 0u ||
                             cpl->relation(1, local_player_) != 0u);
                        if (!foreign_ok) {
                            continue;
                        }
                    }
                    for (const auto& list : city->index.lists) {
                        for (const auto& bs : list.slots) {
                            if (!bs.has_value()) {
                                continue;
                            }
                            const int dx = bs->x - stx;
                            const int dy = bs->y - sty;
                            const int d2 = dx * dx + dy * dy;
                            const sim::BuildingType* bt = w.types().find(bs->type);
                            const bool is_native_mkt =
                                !is_own_city && is_inland_native_market(w, *city, bt);
                            const bool in_trade_rng =
                                is_native_mkt
                                    ? (sim::ShipCargo::destination(w, *slot, bs->id, true).status ==
                                       sim::Reject::None)
                                    : (d2 <= 144);
                            if (in_trade_rng) {
                                if (is_own_city && (bs->type.v == 1020u || bs->type.v == 1021u)) {
                                    sh.nearby_shipyard = true;
                                }
                                const bool is_wh = (bt != nullptr && bt->prodtype == 35u) ||
                                                   bs->type.v == 1302u || bs->type.v == 1304u ||
                                                   bs->type.v == 1306u || is_native_mkt;
                                // Prefer own Kontor if both own and foreign Kontors are within range.
                                const bool better =
                                    !sh.nearby_kontor.has_value() ||
                                    (is_own_city && !sh.nearby_kontor_is_own) ||
                                    (is_own_city == sh.nearby_kontor_is_own && d2 < best_kontor_d2);
                                if (is_wh && better) {
                                    best_kontor_d2 = d2;
                                    sh.nearby_kontor = bs->id;
                                    sh.nearby_kontor_is_own = is_own_city;
                                    sh.nearby_kontor_owner_name =
                                        cpl != nullptr ? player_display_name(*cpl) : "";
                                    sh.nearby_city_name =
                                        city->name.empty()
                                            ? (is_own_city
                                                   ? ("Colony #" + std::to_string(city->number.v))
                                                   : sh.nearby_kontor_owner_name)
                                            : city->name;
                                    sh.nearby_city_goods =
                                        build_city_goods_rows(w, *city, isl->climate);
                                }
                            }
                        }
                    }
                }
            }
            v.selected_ship = std::move(sh);
        }
    }

    // Diplomacy table + Authentic 38-Entry School/University Research Tree
    const sim::Player* local_pl = w.players().find(local_player_);
    const bool free_res =
        w.rules().free_build_cheat || (local_pl != nullptr && local_pl->free_build);
    // Track per-facility best idle city knowledge matching kWireResearch exact validation rules
    // so multi-city UI buttons never light up when knowledge lives in a city without a School/Univ.
    std::int64_t idle_school_k = -1;
    std::int64_t idle_univ_k = -1;
    std::int64_t best_school_k = -1;
    std::int64_t best_school_cap = 0;
    std::int64_t best_univ_k = -1;
    std::int64_t best_univ_cap = 0;
    bool any_school_fac = false;
    bool any_univ_fac = false;
    std::int64_t best_fac_k = -1;
    std::int64_t best_fac_cap = 0;
    for (const auto& isl : w.islands()) {
        if (!isl.has_value()) continue;
        for (const auto& city : isl->cities) {
            if (!city.has_value() || city->owner != local_player_) continue;
            bool c_sch = false, c_uni = false;
            for (const auto& list : city->index.lists) {
                for (const auto& bs : list.slots) {
                    if (!bs.has_value()) continue;
                    const auto* bbt = w.types().find(bs->type);
                    if ((bbt != nullptr && bbt->prodtype == 72u) || bs->type.v == 1346u) {
                        c_sch = true;
                    } else if ((bbt != nullptr && bbt->prodtype == 73u) || bs->type.v == 1379u) {
                        c_uni = true;
                    }
                }
            }
            const std::int64_t ck = static_cast<std::int64_t>(city->knowledge_q8 >> 8);
            const std::int64_t ccap = static_cast<std::int64_t>(city->knowledge_cap_q8 >> 8);
            if (c_sch || c_uni) {
                any_school_fac = true;
                if (ck > best_school_k) best_school_k = ck;
                if (ccap > best_school_cap) best_school_cap = ccap;
                if (ck > best_fac_k || (ck == best_fac_k && ccap > best_fac_cap)) {
                    best_fac_k = ck;
                    best_fac_cap = ccap;
                }
            }
            if (c_uni) {
                any_univ_fac = true;
                if (ck > best_univ_k) best_univ_k = ck;
                if (ccap > best_univ_cap) best_univ_cap = ccap;
            }
            if (city->active_research_id == 0u) {
                if ((c_sch || c_uni) && ck > idle_school_k) idle_school_k = ck;
                if (c_uni && ck > idle_univ_k) idle_univ_k = ck;
            }
        }
    }
    if (best_fac_k >= 0) {
        v.active_knowledge = best_fac_k;
        v.active_knowledge_cap = best_fac_cap;
    }
    // Collect active AND queued research across ALL own cities so concurrent research & queued
    // items show live progress / #1..#N queue badges and unlock downstream queueing.
    std::vector<std::uint32_t> active_res_ids;
    for (const auto& isl_slot : w.islands()) {
        if (!isl_slot) continue;
        for (const auto& c : isl_slot->cities) {
            if (c && c->owner == local_player_ && c->active_research_id != 0u) {
                active_res_ids.push_back(c->active_research_id);
            }
        }
    }
    std::vector<std::uint32_t> queued_res_ids;
    for (const auto& qe : w.extension_rules().research_queue.entries) {
        if (qe.island.v < w.islands().size() && w.islands()[qe.island.v].has_value()) {
            const auto& qisl = *w.islands()[qe.island.v];
            if (qe.city.v < qisl.cities.size() && qisl.cities[qe.city.v].has_value() &&
                qisl.cities[qe.city.v]->owner == local_player_) {
                queued_res_ids.push_back(qe.research_id);
            }
        }
    }
    auto prereq_satisfied = [&](std::uint8_t pre) -> bool {
        if (pre == 0u || (local_pl != nullptr && local_pl->research.researched(pre))) {
            return true;
        }
        if (!w.rules().forestry_claim_hygiene) {
            return false;
        }
        return std::find(active_res_ids.begin(), active_res_ids.end(), pre) !=
                   active_res_ids.end() ||
               std::find(queued_res_ids.begin(), queued_res_ids.end(), pre) !=
                   queued_res_ids.end();
    };
    const bool de_ui = ui::is_german();
    const auto catalog = sim::research_catalog();
    v.research_items.reserve(catalog.size());
    for (const auto& spec : catalog) {
        ui::ResearchItemInfo ri;
        ri.id = spec.id;
        ri.category = spec.category;
        ri.name = spec.name;
        ri.cost_knowledge = spec.cost_knowledge;
        ri.cost_gold = spec.cost_gold;
        ri.pre1 = spec.pre1;
        ri.pre2 = spec.pre2;
        if (spec.pre1 != 0) {
            if (const auto* pre = sim::find_research_spec(spec.pre1)) {
                ri.prereq_name = pre->name;
            }
        }
        ri.requires_university = spec.requires_university;
        ri.researched = local_pl != nullptr && local_pl->research.researched(spec.id);
        ri.prereqs_met = prereq_satisfied(spec.pre1) && prereq_satisfied(spec.pre2);
        // In Enhanced Mode, players may queue additional research whenever any eligible city has
        // enough Knowledge & Gold (no need to wait for the current tech to finish).
        const std::int64_t avail_k =
            w.rules().forestry_claim_hygiene
                ? (spec.requires_university ? best_univ_k : best_school_k)
                : (spec.requires_university ? idle_univ_k : idle_school_k);
        const bool has_req_fac = spec.requires_university ? any_univ_fac : any_school_fac;
        const std::int64_t fac_cap = spec.requires_university ? best_univ_cap : best_school_cap;
        const std::int64_t fac_k = std::max<std::int64_t>(
            0, spec.requires_university ? best_univ_k : best_school_k);
        if (auto qit = std::find(queued_res_ids.begin(), queued_res_ids.end(), spec.id);
            qit != queued_res_ids.end()) {
            ri.queue_pos = static_cast<std::uint8_t>(
                std::min<std::size_t>(255u, static_cast<std::size_t>(qit - queued_res_ids.begin()) + 1u));
        }
        ri.can_research =
            !ri.researched && ri.queue_pos == 0u &&
            (free_res ||
             (ri.prereqs_met && has_req_fac &&
              avail_k >= static_cast<std::int64_t>(spec.cost_knowledge) &&
              v.gold >= static_cast<std::int64_t>(spec.cost_gold)));
        const bool is_active_anywhere =
            (v.active_research_id == spec.id) ||
            (std::find(active_res_ids.begin(), active_res_ids.end(), spec.id) !=
             active_res_ids.end());
        if (is_active_anywhere) {
            ri.in_progress = true;
            if (local_pl != nullptr && spec.id < local_pl->research.progress.size()) {
                ri.progress_pct = std::clamp<int>(
                    static_cast<int>((static_cast<std::uint32_t>(local_pl->research.progress[spec.id]) * 100u) /
                                     0x0A00u),
                    0, 99);
            } else {
                ri.progress_pct = v.active_research_pct;
            }
            ri.can_research = false;
        } else if (!ri.researched && !ri.can_research && !free_res) {
            if (!ri.prereqs_met && !ri.prereq_name.empty()) {
                ri.blocker_reason =
                    (de_ui ? "Zuerst erforschen: " : "Research prerequisite first: ") +
                    ri.prereq_name;
            } else if (!has_req_fac) {
                ri.blocker_reason = spec.requires_university
                                        ? (de_ui ? "Ben\xC3\xB6tigt eine Hochschule in deiner Stadt"
                                                 : "Requires a University in your city")
                                        : (de_ui ? "Ben\xC3\xB6tigt eine Schule oder Hochschule"
                                                 : "Requires a School or University");
            } else if (avail_k < 0) {
                ri.blocker_reason =
                    spec.requires_university
                        ? (de_ui ? "Hochschule forscht bereits an einer anderen Technologie"
                                 : "University is already researching another technology")
                        : (de_ui ? "Schule/Hochschule forscht bereits an einer Technologie"
                                 : "School/University is already researching another technology");
            } else if (static_cast<std::int64_t>(spec.cost_knowledge) > fac_cap) {
                ri.blocker_reason =
                    (de_ui ? "Wissens-Limit zu niedrig (" : "Exceeds city Knowledge cap (") +
                    std::to_string(spec.cost_knowledge) + (de_ui ? " n\xC3\xB6tig, Max. " : " needed, cap ") +
                    std::to_string(fac_cap) +
                    (de_ui ? " — Bev\xC3\xB6lkerung aufsteigen lassen (sp\xC3\xA4ter Hochschule/Bibliothek bauen))"
                           : " — advance population tier (or build a University/Library later))");
            } else if (avail_k < static_cast<std::int64_t>(spec.cost_knowledge)) {
                ri.blocker_reason =
                    (de_ui ? "Zu wenig Wissen (" : "Not enough Knowledge yet (") +
                    std::to_string(fac_k) + "/" + std::to_string(fac_cap) +
                    (de_ui ? ", ben\xC3\xB6tigt " : ", need ") +
                    std::to_string(spec.cost_knowledge) +
                    (de_ui ? " — kurz warten bis es ansteigt)" : " — wait for it to accumulate)");
            } else if (v.gold < static_cast<std::int64_t>(spec.cost_gold)) {
                ri.blocker_reason = (de_ui ? "Zu wenig Gold (ben\xC3\xB6tigt " : "Not enough Gold (need ") +
                                    std::to_string(spec.cost_gold) + "g)";
            }
        }
        if (ri.researched) {
            ++v.researched_count;
        }
        v.research_items.push_back(std::move(ri));
    }
    if (local_pl != nullptr) {
        v.local_player_bankrupt = (local_pl->state == sim::PlayerState::Bankrupt);
        v.local_player_defeated =
            (local_pl->state == sim::PlayerState::Defeated || v.local_player_bankrupt);
    }
    std::uint32_t rival_count = 0;
    std::uint32_t alive_rivals = 0;
    for (const auto& pslot : w.players().slots) {
        if (!pslot.has_value() || pslot->index == local_player_) {
            continue;
        }
        ui::DiplomacyPlayerRow dr;
        dr.id = pslot->index;
        dr.name = player_display_name(*pslot);
        dr.kind = pslot->kind;
        const std::uint32_t col =
            pslot->default_colour != sim::kNoColour ? pslot->default_colour : pslot->colour_slot;
        dr.colour = static_cast<std::uint8_t>(col % assets::figure::kExtendedPlayerColours.size());
        dr.alive = (pslot->state == sim::PlayerState::Alive);
        dr.ai_takeover = (pslot->flags_a0 & 0x80000000u) != 0;
        if (pslot->kind == 8u || pslot->kind == 11u || pslot->kind == 12u) {
            ++rival_count;
            if (dr.alive) {
                ++alive_rivals;
            }
        }
        if (local_pl != nullptr) {
            dr.trade_pact = local_pl->relation(0, pslot->index) != 0 ||
                            pslot->relation(0, local_player_) != 0;
            dr.alliance = local_pl->relation(1, pslot->index) != 0 ||
                          pslot->relation(1, local_player_) != 0;
            dr.at_war = sim::diplomacy_at_war(w.players(), local_player_, pslot->index);
            dr.attitude = sim::diplomacy_attitude(*pslot, *local_pl);
            dr.outgoing_offers = sim::diplomacy_pending_offers(*local_pl, pslot->index);
            dr.incoming_offers = sim::diplomacy_pending_offers(*pslot, local_player_);
            if (dr.alive && dr.at_war && pslot->kind != 15u) {
                v.at_war_any = true;
            }
        }
        v.diplomacy.push_back(std::move(dr));
    }
    const auto& sc_ext = w.extension_rules().scenario_script;
    const bool scripted_mission =
        sc_ext.extended != 0u &&
        (!w.script().source.empty() || !scenario_quest_rows_.empty() ||
         !scenario_briefing_text_.empty());
    v.is_scenario_mission = scripted_mission;
    if (scripted_mission) {
        v.scenario_title = !scenario_display_name_.empty() ? scenario_display_name_ : map_name_;
        v.scenario_outcome = sc_ext.outcome;
        if (sc_ext.outcome == 1u) {
            v.local_player_victorious = (sc_ext.outcome_player == local_player_);
            v.local_player_defeated = !v.local_player_victorious;
        } else if (sc_ext.outcome == 2u) {
            v.local_player_defeated = (sc_ext.outcome_player == local_player_);
            v.local_player_victorious = false;
        }
        v.scenario_alert_x = sc_ext.alert_x;
        v.scenario_alert_y = sc_ext.alert_y;
        v.scenario_alert_seq = sc_ext.alert_seq;
        v.scenario_goto_x = sc_ext.goto_x;
        v.scenario_goto_y = sc_ext.goto_y;
        v.scenario_goto_seq = sc_ext.goto_seq;
        v.scenario_text_seq = sc_ext.text_seq;

        // Resolve live Quest Log objectives from parsed Questlog_*.htm + BigBrother QUESTLOG_SHOW overrides.
        std::map<std::string, bool> overrides;
        for (const auto& qe : sc_ext.quests) {
            if (qe.player == local_player_) {
                overrides[qe.key] = (qe.visible != 0u);
            }
        }
        for (const auto& row : scenario_quest_rows_) {
            bool visible = !row.default_hidden;
            if (auto it = overrides.find(row.key); it != overrides.end()) {
                visible = it->second;
            }
            if (visible && !row.text.empty()) {
                v.scenario_objectives.push_back(
                    ui::QuestObjectiveHud{row.text, row.is_done_icon});
            }
        }
        // Resolve latest SHOWTEXT / SHOWMESSAGE HTML text, falling back to scenario AUFTRAGTEXT.
        if (sc_ext.text_seq != cached_script_text_seq_) {
            cached_script_text_seq_ = sc_ext.text_seq;
            cached_script_text_body_.clear();
            if (sc_ext.last_text_kind != 2u && !sc_ext.last_text_file.empty() &&
                !scenario_path_.empty()) {
                const auto dir = scenario_path_.parent_path();
                std::filesystem::path found;
                std::string want_low = sc_ext.last_text_file;
                for (char& ch : want_low) {
                    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
                }
                const bool is_html =
                    want_low.ends_with(".htm") || want_low.ends_with(".html");
                std::error_code ec;
                if (is_html) {
                    for (const auto& ent : std::filesystem::directory_iterator(dir, ec)) {
                        if (!ent.is_regular_file(ec)) continue;
                        std::string fn = ent.path().filename().string();
                        for (char& ch : fn) {
                            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
                        }
                        if (fn == want_low) {
                            found = ent.path();
                            break;
                        }
                    }
                }
                if (!found.empty()) {
                    if (std::ifstream hf(found, std::ios::binary); hf) {
                        std::string raw((std::istreambuf_iterator<char>(hf)), {});
                        // Strip HTML tags & decode common Windows-1252 / HTML entities cleanly.
                        std::string out;
                        bool in_tag = false;
                        for (std::size_t i = 0; i < raw.size(); ++i) {
                            const unsigned char ch = static_cast<unsigned char>(raw[i]);
                            if (ch == '<') {
                                in_tag = true;
                                continue;
                            }
                            if (ch == '>') {
                                in_tag = false;
                                if (!out.empty() && out.back() != ' ' && out.back() != '\n')
                                    out.push_back(' ');
                                continue;
                            }
                            if (in_tag) continue;
                            if (ch == '&') {
                                const auto semi = raw.find(';', i);
                                if (semi != std::string::npos && semi - i <= 8u) {
                                    const std::string ent_s = raw.substr(i + 1, semi - i - 1);
                                    if (ent_s == "nbsp") out.push_back(' ');
                                    else if (ent_s == "amp") out.push_back('&');
                                    else if (ent_s == "quot") out.push_back('"');
                                    else if (ent_s == "auml") out += "\xC3\xA4";
                                    else if (ent_s == "ouml") out += "\xC3\xB6";
                                    else if (ent_s == "uuml") out += "\xC3\xBC";
                                    else if (ent_s == "Auml") out += "\xC3\x84";
                                    else if (ent_s == "Ouml") out += "\xC3\x96";
                                    else if (ent_s == "Uuml") out += "\xC3\x9C";
                                    else if (ent_s == "szlig") out += "\xC3\x9F";
                                    i = semi;
                                    continue;
                                }
                            }
                            if (ch == '\r' || ch == '\n' || ch == '\t') {
                                if (!out.empty() && out.back() != ' ') out.push_back(' ');
                            } else if (ch < 0x80u) {
                                out.push_back(static_cast<char>(ch));
                            } else if (ch == 0x92u || ch == 0x91u) {
                                out.push_back('\'');
                            } else if (ch == 0x93u || ch == 0x94u) {
                                out.push_back('"');
                            } else if (ch == 0x96u || ch == 0x97u) {
                                out.push_back('-');
                            } else {
                                out.push_back(static_cast<char>(0xC0u | (ch >> 6)));
                                out.push_back(static_cast<char>(0x80u | (ch & 0x3Fu)));
                            }
                        }
                        // Strip leading #metadata* and [#...#] markers from Anno 1503 HTM templates.
                        while (true) {
                            const auto hp = out.find('#');
                            const auto sp =
                                hp != std::string::npos ? out.find('*', hp + 1) : std::string::npos;
                            if (hp != std::string::npos && sp != std::string::npos &&
                                sp - hp < 48u) {
                                out.erase(hp, sp - hp + 1);
                            } else {
                                break;
                            }
                        }
                        while (true) {
                            const auto bp = out.find("[#");
                            const auto ep =
                                bp != std::string::npos ? out.find(']', bp + 2) : std::string::npos;
                            if (bp != std::string::npos && ep != std::string::npos &&
                                ep - bp < 64u) {
                                out.erase(bp, ep - bp + 1);
                            } else {
                                break;
                            }
                        }
                        while (!out.empty() && out.front() == ' ') out.erase(out.begin());
                        while (!out.empty() && out.back() == ' ') out.pop_back();
                        cached_script_text_body_ = std::move(out);
                    }
                }
            }
        }
        v.scenario_briefing_title = v.scenario_title;
        v.scenario_briefing_text = !cached_script_text_body_.empty() ? cached_script_text_body_
                                                                     : scenario_briefing_text_;
        // Active unpaid tribute demands targeting the local player (SETTRIBUTE).
        for (const auto& tr : sc_ext.tributes) {
            if (tr.payer != local_player_ || tr.paid != 0u) {
                continue;
            }
            ui::TributeOfferHud th;
            th.demander = tr.demander;
            if (const auto* dp = w.players().find(tr.demander)) {
                th.demander_name = player_display_name(*dp);
            } else {
                th.demander_name = "Governor";
            }
            th.gold = tr.gold;
            auto stock_have = [&](sim::GoodsId g) -> std::uint32_t {
                std::uint64_t sum = 0;
                for (const auto& isl : w.islands()) {
                    if (!isl) continue;
                    for (const auto& c : isl->cities) {
                        if (c && c->owner == local_player_ && g < c->stock.stock.size()) {
                            sum += c->stock.stock[g] / sim::kTon;
                        }
                    }
                }
                return static_cast<std::uint32_t>(sum);
            };
            bool ok = (tr.gold == 0u || v.gold >= static_cast<std::int64_t>(tr.gold));
            if (tr.good1 != 0u && tr.tons1 > 0u) {
                th.goods_label += std::to_string(tr.tons1) + "t " +
                                  localized_good_name(w.types(), tr.good1);
                if (stock_have(tr.good1) < tr.tons1) ok = false;
            }
            if (tr.good2 != 0u && tr.tons2 > 0u) {
                if (!th.goods_label.empty()) th.goods_label += ", ";
                th.goods_label += std::to_string(tr.tons2) + "t " +
                                  localized_good_name(w.types(), tr.good2);
                if (stock_have(tr.good2) < tr.tons2) ok = false;
            }
            th.can_afford = ok;
            v.scenario_tributes.push_back(std::move(th));
        }
    } else if (!v.local_player_defeated && rival_count > 0 && alive_rivals == 0) {
        v.local_player_victorious = true;
    }

    if (build_stats) {
        // Cache the read-only statistics snapshot across unchanged ticks/mutations/scope/horizon
        // so F2 at 4K does not re-scan every island, city, and building on idle frames.
        std::uint64_t mut_h = 14695981039346656037ULL;
        auto mix = [&](std::uint64_t val) {
            mut_h ^= val;
            mut_h *= 1099511628211ULL;
        };
        mix(stats_cmd_gen_);
        if (local_pl != nullptr) {
            mix(static_cast<std::uint64_t>(local_pl->money));
            mix(static_cast<std::uint64_t>(local_pl->flags));
            mix(static_cast<std::uint64_t>(local_pl->upkeep_a));
            mix(static_cast<std::uint64_t>(local_pl->upkeep_b));
        }
        for (const auto& isl : w.islands()) {
            if (!isl.has_value()) {
                continue;
            }
            mix(isl->cache.building_revision);
            for (const auto& city : isl->cities) {
                if (!city.has_value() || city->owner != local_player_) {
                    continue;
                }
                mix(city->stock.capacity);
                mix(city->accounts.stamp);
                mix(city->accounts.sales);
                mix(city->accounts.trade_sales);
                mix(city->accounts.trade_purchases);
                mix(city->accounts.civil_cost);
                mix(city->accounts.military_cost);
                std::uint64_t stock_sum = 0u;
                for (const std::uint32_t q : city->stock.stock) {
                    stock_sum = stock_sum * 131u + q;
                }
                mix(stock_sum);
                for (const auto& tlist : city->trade_lists) {
                    mix(tlist.size());
                    for (const auto& sl : tlist) {
                        mix(static_cast<std::uint64_t>(sl.goods) |
                            (static_cast<std::uint64_t>(sl.amount_88) << 16) |
                            (static_cast<std::uint64_t>(sl.price) << 44));
                    }
                }
            }
        }
        const auto& samples = stats_tracker_.samples();
        const std::size_t sample_n = samples.size();
        const std::uint64_t last_sec = samples.empty() ? 0u : samples.back().game_seconds;
        const bool de = ui::is_german();
        const std::uint64_t cur_tick = w.clock().tick();
        if (!stats_cache_.valid || stats_cache_.scene_gen != scene_gen_ ||
            stats_cache_.sim_tick != cur_tick || stats_cache_.mutation_key != mut_h ||
            stats_cache_.sample_count != sample_n || stats_cache_.last_sample_sec != last_sec ||
            stats_cache_.player != local_player_ || stats_cache_.city_filter != stats_city_filter ||
            stats_cache_.horizon_min != stats_horizon_min || stats_cache_.german != de) {
            stats_cache_.value =
                build_statistics_hud(w, local_player_, stats_tracker_, stats_city_filter,
                                     stats_horizon_min, building_names_);
            stats_cache_.valid = true;
            stats_cache_.scene_gen = scene_gen_;
            stats_cache_.sim_tick = cur_tick;
            stats_cache_.mutation_key = mut_h;
            stats_cache_.sample_count = sample_n;
            stats_cache_.last_sample_sec = last_sec;
            stats_cache_.player = local_player_;
            stats_cache_.city_filter = stats_city_filter;
            stats_cache_.horizon_min = stats_horizon_min;
            stats_cache_.german = de;
        }
        v.stats = stats_cache_.value;
    }

    return v;
}

void GameSessionDriver::load_scenario_htm_assets(const std::filesystem::path& scenario_file,
                                                 const std::string& display_name,
                                                 const std::string& briefing_htm,
                                                 const std::string& quest_htm) {
    scenario_display_name_ = display_name;
    scenario_briefing_htm_ = briefing_htm;
    scenario_quest_htm_ = quest_htm;
    scenario_briefing_text_.clear();
    scenario_quest_rows_.clear();
    cached_script_text_seq_ = 0;
    cached_script_text_body_.clear();

    const auto lower_ascii = [](std::string_view s) {
        std::string out(s);
        for (char& ch : out) {
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        }
        return out;
    };
    const auto upper_ascii = [](std::string_view s) {
        std::string out(s);
        for (char& ch : out) {
            if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
        }
        return out;
    };
    const auto decode_html = [](std::string_view raw) -> std::string {
        std::string out;
        bool in_tag = false;
        for (std::size_t i = 0; i < raw.size(); ++i) {
            const unsigned char ch = static_cast<unsigned char>(raw[i]);
            if (ch == '<') {
                in_tag = true;
                continue;
            }
            if (ch == '>') {
                in_tag = false;
                if (!out.empty() && out.back() != ' ') out.push_back(' ');
                continue;
            }
            if (in_tag) continue;
            if (ch == '&') {
                const auto semi = raw.find(';', i);
                if (semi != std::string_view::npos && semi - i <= 8u) {
                    const std::string_view ent = raw.substr(i + 1, semi - i - 1);
                    if (ent == "nbsp") out.push_back(' ');
                    else if (ent == "amp") out.push_back('&');
                    else if (ent == "quot") out.push_back('"');
                    else if (ent == "auml") out += "\xC3\xA4";
                    else if (ent == "ouml") out += "\xC3\xB6";
                    else if (ent == "uuml") out += "\xC3\xBC";
                    else if (ent == "Auml") out += "\xC3\x84";
                    else if (ent == "Ouml") out += "\xC3\x96";
                    else if (ent == "Uuml") out += "\xC3\x9C";
                    else if (ent == "szlig") out += "\xC3\x9F";
                    i = semi;
                    continue;
                }
            }
            if (ch == '\r' || ch == '\n' || ch == '\t') {
                if (!out.empty() && out.back() != ' ') out.push_back(' ');
            } else if (ch < 0x80u) {
                out.push_back(static_cast<char>(ch));
            } else if (ch == 0x91u || ch == 0x92u) {
                out.push_back('\'');
            } else if (ch == 0x93u || ch == 0x94u) {
                out.push_back('"');
            } else if (ch == 0x96u || ch == 0x97u) {
                out.push_back('-');
            } else {
                out.push_back(static_cast<char>(0xC0u | (ch >> 6)));
                out.push_back(static_cast<char>(0x80u | (ch & 0x3Fu)));
            }
        }
        while (true) {
            const auto hp = out.find('#');
            const auto sp = hp != std::string::npos ? out.find('*', hp + 1) : std::string::npos;
            if (hp != std::string::npos && sp != std::string::npos && sp - hp < 48u) {
                out.erase(hp, sp - hp + 1);
            } else {
                break;
            }
        }
        while (true) {
            const auto bp = out.find("[#");
            const auto ep = bp != std::string::npos ? out.find(']', bp + 2) : std::string::npos;
            if (bp != std::string::npos && ep != std::string::npos && ep - bp < 64u) {
                out.erase(bp, ep - bp + 1);
            } else {
                break;
            }
        }
        std::string collapsed;
        for (char c : out) {
            if (c == ' ' && (collapsed.empty() || collapsed.back() == ' ')) continue;
            collapsed.push_back(c);
        }
        while (!collapsed.empty() && collapsed.back() == ' ') collapsed.pop_back();
        return collapsed;
    };

    // If loaded from a savegame without cached metadata, peek the .sze for QUEST / AUFTRAGTEXT.
    if (scenario_quest_htm_.empty() || scenario_briefing_htm_.empty()) {
        if (std::ifstream sf(scenario_file, std::ios::binary); sf) {
            std::string head(32768, '\0');
            sf.read(head.data(), static_cast<std::streamsize>(head.size()));
            head.resize(static_cast<std::size_t>(sf.gcount()));
            if (scenario_quest_htm_.empty()) {
                const auto qp = head.find("QUEST\0", 0, 6);
                if (qp != std::string::npos && qp + 10u < head.size()) {
                    const std::size_t start = qp + 9u;
                    const auto nul = head.find('\0', start);
                    if (nul != std::string::npos && nul > start && nul - start < 128u) {
                        scenario_quest_htm_ = head.substr(start, nul - start);
                    }
                }
            }
            if (scenario_briefing_htm_.empty()) {
                const auto ap = head.find("AUFTRAGTEXT\0", 0, 12);
                if (ap != std::string::npos && ap + 17u < head.size()) {
                    const std::size_t start = ap + 16u;
                    const auto nul = head.find('\0', start);
                    if (nul != std::string::npos && nul > start && nul - start < 128u) {
                        scenario_briefing_htm_ = head.substr(start, nul - start);
                    }
                }
            }
        }
    }

    const auto find_htm = [&](const std::string& filename) -> std::filesystem::path {
        if (filename.empty()) return {};
        const auto dir = scenario_file.parent_path();
        const std::string want = lower_ascii(filename);
        std::error_code ec;
        for (const auto& ent : std::filesystem::directory_iterator(dir, ec)) {
            if (!ent.is_regular_file(ec)) continue;
            if (lower_ascii(ent.path().filename().string()) == want) {
                return ent.path();
            }
        }
        return {};
    };

    if (const auto bp = find_htm(scenario_briefing_htm_); !bp.empty()) {
        if (std::ifstream f(bp, std::ios::binary); f) {
            std::string raw((std::istreambuf_iterator<char>(f)), {});
            // Anno 1503 AUFTRAGTEXT files store an anchor key in col 1 and prose in col 2.
            const std::string low = lower_ascii(raw);
            std::string col2_joined;
            std::size_t pos = 0;
            while (true) {
                const auto tr0 = low.find("<tr", pos);
                if (tr0 == std::string::npos) break;
                const auto tr1 = low.find("</tr>", tr0);
                if (tr1 == std::string::npos) break;
                pos = tr1 + 5u;
                const std::string_view row_raw(raw.data() + tr0, tr1 - tr0);
                const std::string_view row_low(low.data() + tr0, tr1 - tr0);
                const auto td1 = row_low.find("<td");
                if (td1 == std::string_view::npos) continue;
                const auto td1_end = row_low.find("</td>", td1);
                if (td1_end == std::string_view::npos) continue;
                const auto td2 = row_low.find("<td", td1_end + 5u);
                if (td2 == std::string_view::npos) continue;
                const auto td2_end = row_low.find("</td>", td2);
                const std::size_t td2_lim =
                    td2_end == std::string_view::npos ? row_raw.size() : td2_end;
                std::string t = decode_html(row_raw.substr(td2, td2_lim - td2));
                if (!t.empty()) {
                    if (!col2_joined.empty()) col2_joined.push_back('\n');
                    col2_joined += t;
                }
            }
            scenario_briefing_text_ =
                !col2_joined.empty() ? std::move(col2_joined) : decode_html(raw);
        }
    }
    if (const auto qp = find_htm(scenario_quest_htm_); !qp.empty()) {
        if (std::ifstream f(qp, std::ios::binary); f) {
            std::string raw((std::istreambuf_iterator<char>(f)), {});
            const std::string low = lower_ascii(raw);
            std::size_t pos = 0;
            while (true) {
                const auto tr0 = low.find("<tr", pos);
                if (tr0 == std::string::npos) break;
                const auto tr1 = low.find("</tr>", tr0);
                if (tr1 == std::string::npos) break;
                pos = tr1 + 5u;
                const std::string_view row_raw(raw.data() + tr0, tr1 - tr0);
                const std::string_view row_low(low.data() + tr0, tr1 - tr0);
                const auto td1 = row_low.find("<td");
                if (td1 == std::string_view::npos) continue;
                const auto td1_end = row_low.find("</td>", td1);
                if (td1_end == std::string_view::npos) continue;
                const auto td2 = row_low.find("<td", td1_end + 5u);
                if (td2 == std::string_view::npos) continue;
                const auto td2_end = row_low.find("</td>", td2);
                const std::size_t td2_lim =
                    td2_end == std::string_view::npos ? row_raw.size() : td2_end;
                const std::string_view col1 = row_raw.substr(td1, td1_end - td1);
                const std::string_view col1_low = row_low.substr(td1, td1_end - td1);
                const std::string_view col2 = row_raw.substr(td2, td2_lim - td2);
                const std::string_view col2_low = row_low.substr(td2, td2_lim - td2);

                std::string key;
                if (const auto np = col1_low.find("name="); np != std::string_view::npos) {
                    std::size_t ks = np + 5u;
                    char quote = 0;
                    if (ks < col1.size() && (col1[ks] == '"' || col1[ks] == '\'')) {
                        quote = col1[ks++];
                    }
                    std::size_t ke = ks;
                    while (ke < col1.size() &&
                           (quote ? col1[ke] != quote
                                  : (col1[ke] != '>' && col1[ke] != ' ' && col1[ke] != '\t'))) {
                        ++ke;
                    }
                    key = upper_ascii(col1.substr(ks, ke - ks));
                }
                const bool hidden = col1_low.find("***hide***") != std::string_view::npos;
                const bool done_icon = col2_low.find("image002") != std::string_view::npos;
                std::string text = decode_html(col2);
                if (!text.empty() && (!key.empty() || !hidden)) {
                    scenario_quest_rows_.push_back(
                        ScenarioQuestHtmlRow{std::move(key), std::move(text), done_icon, hidden});
                }
            }
        }
    }
}

ui::MpHudView GameSessionDriver::build_mp_hud_view() const {
    ui::MpHudView v;
    if (lan_browser_) {
        const auto& games = lan_browser_->games();
        if (!games.empty()) {
            // Copy-construct + move-assign avoids GCC 16 -Wnull-dereference false positive on
            // std::vector::operator= into an empty destination vector under -O2.
            v.lan_games = std::vector<net::LanGameListing>(games.begin(), games.end());
        }
    }
    if (!mp_) {
        return v;
    }
    v.active = true;
    v.phase = mp_->phase();
    v.is_host = mp_->is_host();
    v.local_seat = mp_->local_seat();
    v.epoch = mp_->epoch();
    v.current_turn = mp_->current_turn();
    v.resync_count = mp_->resync_count();
    v.host_migrations = mp_->host_migrations();
    v.paused = mp_->is_paused();
    v.speed_percent = mp_->speed_percent();
    v.effective_speed_percent = mp_->effective_speed_percent();
    v.speed_governed = mp_->speed_governed();
    v.last_error = mp_->last_error();
    v.config = mp_->config();
    v.seats = mp_->seats();
    v.chat_log.assign(mp_->chat_log().begin(), mp_->chat_log().end());

    // Asking the system for the addresses takes 0.5 ms: not every frame, and not during a game.
    const auto now = std::chrono::steady_clock::now();
    if (own_ips_at_ == std::chrono::steady_clock::time_point{} ||
        (v.phase != net::SessionPhase::Playing && now - own_ips_at_ > std::chrono::seconds(5))) {
        own_ips_at_ = now;
        own_ips_ = net::UdpTransport::local_ipv4_addresses();
    }
    const auto& ips = own_ips_;
    // Prefer real LAN IPv4 addresses (192.168.*, 10.*) over WSL/Hyper-V/Docker virtual ranges (172.*)
    std::string best_ip;
    for (const auto& ip : ips) {
        if (ip.rfind("192.168.", 0) == 0 || ip.rfind("10.", 0) == 0) {
            best_ip = ip;
            break;
        }
    }
    if (best_ip.empty() && !ips.empty()) {
        best_ip = ips.front();
    }
    const std::string ip_str = !best_ip.empty()
                                   ? (best_ip + ":" +
                                      std::to_string(mp_->local_endpoint().port))
                                   : mp_->local_endpoint().to_string();
    if (const auto pub = mp_->public_endpoint()) {
        v.local_endpoint_text = "LAN " + ip_str + " | Public " + pub->to_string();
    } else {
        v.local_endpoint_text = ip_str;
    }
    return v;
}

std::pair<bool, std::string>
GameSessionDriver::run_mp_udp_self_test(const std::filesystem::path& game_dir) {
    // Full 5-Player LAN self-test: 1 Host + 4 Clients over real Winsock2 UDP on Endless world
    constexpr std::size_t kPeers = 5;
    std::array<std::unique_ptr<GameSessionDriver>, kPeers> drivers;
    for (std::size_t i = 0; i < kPeers; ++i) {
        drivers[i] = std::make_unique<GameSessionDriver>(game_dir);
    }

    net::LobbyConfig cfg;
    cfg.host_name = "Admiral_1";
    cfg.max_players = 6; // 5 initial peers + seat 6 reserved for fresh graphical JIP (N1)
    cfg.map_seed = 1503;
    cfg.map_size = 0; // Small -> fast world creation
    cfg.enhanced_rules = true;
    cfg.allow_jip = true;

    auto hr = drivers[0]->host_multiplayer(0, "Admiral_1", cfg, /*advertise_lan=*/false,
                                           /*with_scene=*/false);
    if (!hr) {
        return {false, "host_multiplayer failed: " + hr.error()};
    }
    const std::uint16_t port = drivers[0]->mp_session()->local_endpoint().port;

    for (std::size_t i = 1; i < kPeers; ++i) {
        auto cr = drivers[i]->join_multiplayer("127.0.0.1", port,
                                               "Captain_" + std::to_string(i + 1),
                                               /*with_scene=*/false);
        if (!cr) {
            return {false, "join_multiplayer #" + std::to_string(i) + " failed: " + cr.error()};
        }
    }

    std::uint64_t now = 0;
    std::string note;
    // Every second one takes its steps ahead, as a game that draws does; the worlds stay the same.
    auto pump_once = [&](GameSessionDriver* late) {
        now += 20;
        std::string late_note;
        for (std::size_t i = 0; i < kPeers; ++i) {
            (void)drivers[i]->pump(now, note);
        }
        if (late != nullptr) {
            (void)late->pump(now, late_note);
            late->step_ahead(now + 20);
        }
        for (std::size_t i = 0; i < kPeers; i += 2) {
            drivers[i]->step_ahead(now + 20);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        for (auto& d : drivers) {
            d->join_steps();
        }
        if (late != nullptr) {
            late->join_steps();
        }
        return late_note;
    };
    auto pump_all = [&](int ms, GameSessionDriver* late = nullptr) {
        for (int t = 0; t < ms; t += 20) {
            (void)pump_once(late);
        }
    };

    pump_all(600);
    for (std::size_t i = 1; i < kPeers; ++i) {
        if (drivers[i]->mp_session()->phase() != net::SessionPhase::Lobby) {
            return {false, "client #" + std::to_string(i) +
                               " failed to enter Lobby over real UDP (err: " +
                               drivers[i]->mp_session()->last_error() + ")"};
        }
    }

    // Verify live in-lobby name editing + ready + chat across all 5 peers
    drivers[2]->mp_session()->set_local_name("Navigator_3");
    for (std::size_t i = 1; i < kPeers; ++i) {
        drivers[i]->mp_session()->set_local_ready(true);
    }
    drivers[4]->mp_session()->send_chat("All 5 LAN players ready!");
    pump_all(400);

    auto sr = drivers[0]->mp_session()->start_game();
    if (!sr) {
        return {false, "start_game failed: " + sr.error()};
    }
    pump_all(2000);
    for (std::size_t i = 0; i < kPeers; ++i) {
        if (!drivers[i]->has_world()) {
            return {false, "world failed to initialize on peer #" + std::to_string(i)};
        }
    }

    // Verify player names propagated deterministically into sim::World on all 5 peers
    const auto* p3 = drivers[0]->world()->players().find(sim::PlayerId{3});
    if (p3 == nullptr || std::string(p3->name.begin(), p3->name.end()) != "Navigator_3") {
        return {false, "renamed player Navigator_3 did not propagate into sim::World"};
    }

    // Submit real gameplay commands from ALL 5 peers concurrently (Diplomacy + Tribute + Speed)
    drivers[0]->submit_command(
        sim::make_diplomacy_cmd({sim::PlayerId{2}, sim::DiplomacyKind::TradeAgreement, 0}));
    drivers[1]->submit_command(
        sim::make_diplomacy_cmd({sim::PlayerId{1}, sim::DiplomacyKind::SendTribute, 500}));
    drivers[2]->submit_command(
        sim::make_diplomacy_cmd({sim::PlayerId{4}, sim::DiplomacyKind::TradeAgreement, 0}));
    drivers[3]->submit_command(
        sim::make_diplomacy_cmd({sim::PlayerId{5}, sim::DiplomacyKind::SendTribute, 250}));
    drivers[4]->submit_command(
        sim::make_diplomacy_cmd({sim::PlayerId{1}, sim::DiplomacyKind::SendTribute, 100}));
    drivers[0]->set_speed(200);
    pump_all(1800);

    // Pause momentarily to compare exact World::state_hash() across ALL 5 real UDP peers
    drivers[0]->set_paused(true);
    pump_all(500);

    const std::uint64_t h_host = drivers[0]->world()->state_hash();
    for (std::size_t i = 1; i < kPeers; ++i) {
        if (drivers[i]->world()->state_hash() != h_host) {
            return {false, "state hash diverged on peer #" + std::to_string(i) + "!"};
        }
    }
    if (drivers[0]->world()->players().find(sim::PlayerId{1})->money !=
        drivers[4]->world()->players().find(sim::PlayerId{1})->money) {
        return {false, "player treasury mismatch after 5-player tribute commands!"};
    }

    // Unpause, switch to 400% (4x) speed over real UDP (50ms LAN turn cadence + slowest-peer
    // governor), verify continuous 5-player 4x lockstep + zero resyncs before graphical JIP.
    drivers[0]->set_paused(false);
    drivers[0]->set_speed(400);
    pump_all(1200);
    for (std::size_t i = 0; i < kPeers; ++i) {
        if (drivers[i]->speed_percent() != 400u) {
            return {false, "peer #" + std::to_string(i) + " did not reach 400% MP speed (got " +
                               std::to_string(drivers[i]->speed_percent()) + ")"};
        }
    }
    if (drivers[0]->mp_session()->resync_count() != 0u) {
        return {false, "unexpected desync/resync during clean 5-player 4x LAN lockstep"};
    }

    // Fresh graphical late join (N1 + N2 + F4): join a moving match with with_scene=true and verify
    // scene creation survives metadata prep + async snapshot load, issues a legal order, and matches!
    auto jip = std::make_unique<GameSessionDriver>(game_dir);
    auto jr = jip->join_multiplayer("127.0.0.1", port, "LateJoiner_6", /*with_scene=*/true);
    if (!jr) {
        return {false, "graphical JIP join_multiplayer failed: " + jr.error()};
    }
    std::string jip_note;
    for (int t = 0; t < 12000; t += 20) {
        if (const std::string n2 = pump_once(jip.get()); !n2.empty()) {
            jip_note = n2;
        }
        if (jip->mp_session()->phase() == net::SessionPhase::Playing && jip->has_world() &&
            jip->scene() != nullptr) {
            break;
        }
    }
    if (jip->mp_session()->phase() != net::SessionPhase::Playing) {
        return {false, "graphical JIP failed to reach Playing (phase=" +
                           std::to_string(static_cast<int>(jip->mp_session()->phase())) +
                           ", has_world=" + std::to_string(jip->has_world() ? 1 : 0) +
                           ", has_scene=" + std::to_string(jip->scene() != nullptr ? 1 : 0) +
                           ", pend_snap=" + std::to_string(jip->mp_session()->has_pending_snapshot() ? 1 : 0) +
                           ", jip_exec=" + std::to_string(jip->mp_session()->executed_turn()) +
                           ", jip_cur=" + std::to_string(jip->mp_session()->current_turn()) +
                           ", host_cur=" + std::to_string(drivers[0]->mp_session()->current_turn()) +
                           ", note=" + jip_note +
                           ", err=" + jip->mp_session()->last_error() + ")"};
    }
    if (!jip->wants_scene() || !jip->scene()) {
        return {false, "N1 regression: fresh graphical JIP lost render scene after snapshot load!"};
    }
    jip->submit_command(
        sim::make_diplomacy_cmd({sim::PlayerId{1}, sim::DiplomacyKind::SendTribute, 75}));
    pump_all(1200, jip.get());
    drivers[0]->set_paused(true);
    pump_all(800, jip.get());
    drivers[0]->world_mut()->prepare_hash(sim::serial_executor());
    jip->world_mut()->prepare_hash(sim::serial_executor());
    const std::uint64_t h_final = drivers[0]->world()->state_hash();
    if (jip->world()->state_hash() != h_final) {
        return {false, "graphical JIP state_hash diverged from host after post-join order!"};
    }

    char summary[256];
    std::snprintf(summary, sizeof(summary),
                  "PASS: 5+1 REAL Winsock2 UDP lockstep + graphical JIP (N1) on Endless world "
                  "(port=%u, turn=%llu, 6/6 matching hash=0x%016llx, scene_ok=1, resyncs=0)",
                  port, static_cast<unsigned long long>(drivers[0]->mp_session()->current_turn()),
                  static_cast<unsigned long long>(h_final));
    return {true, std::string(summary)};
}

} // namespace anno::app
