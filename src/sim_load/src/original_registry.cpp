// The original-data registry build. See original_registry.hpp.
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

#include <anno/formats/anlagen.hpp>
#include <anno/formats/annowelt.hpp>
#include <anno/formats/figuren.hpp>
#include <anno/formats/file.hpp>
#include <anno/formats/game_source.hpp>
#include <anno/formats/text.hpp>
#include <anno/sim/goods_metadata.hpp>
#include <anno/sim/house_groups.hpp>
#include <anno/sim_load/original_registry.hpp>

namespace anno::sim_load {

namespace fs = std::filesystem;

namespace {

std::vector<std::uint8_t> read_all(const fs::path& path) {
    return formats::read_file(path).value_or(std::vector<std::uint8_t>{});
}

struct RegistryCacheKey {
    std::string canonical_dir;
    int figures_mode = 0;
    std::uint64_t stamp = 0;
    friend bool operator<(const RegistryCacheKey& a, const RegistryCacheKey& b) {
        return std::tie(a.canonical_dir, a.figures_mode, a.stamp) <
               std::tie(b.canonical_dir, b.figures_mode, b.stamp);
    }
};

std::uint64_t file_stamp(const fs::path& p) {
    std::error_code ec;
    const auto sz = fs::file_size(p, ec);
    if (ec) {
        return 0u;
    }
    const auto wt = fs::last_write_time(p, ec);
    const std::uint64_t t =
        ec ? 0u : static_cast<std::uint64_t>(wt.time_since_epoch().count());
    return sz ^ (t * 0x9E3779B97F4A7C15ULL);
}

std::mutex g_registry_cache_mu;
std::map<RegistryCacheKey, OriginalRegistryLoad> g_registry_cache;

} // namespace

OriginalRegistryLoad load_original_registry(const fs::path& game_dir, FigureEntries figures) {
    OriginalRegistryLoad out;
    auto gs_res = formats::GameSource::open(game_dir);
    if (!gs_res) {
        out.error = gs_res.error();
        return out;
    }
    const formats::GameSource& gs = gs_res.value();

    const fs::path anlagen_path = gs.anlagen_path();
    const fs::path figures_path = gs.figuren_header_path();
    const fs::path annowelt_path = gs.annowelt_path();
    const fs::path bgruppen_path = gs.data_path("BGruppen.dat");
    std::error_code ec;
    const fs::path canon = fs::weakly_canonical(game_dir, ec);
    const std::uint64_t stamp = file_stamp(anlagen_path) ^
                                (file_stamp(figures_path) * 0xBF58476D1CE4E5B9ULL) ^
                                (file_stamp(annowelt_path) * 0x94D049BB133111EBULL) ^
                                (file_stamp(bgruppen_path) * 0xD6E8FEB86659FD93ULL);
    const RegistryCacheKey cache_key{
        (ec ? game_dir : canon).generic_string(), static_cast<int>(figures), stamp};
    if (stamp != 0u) {
        const std::lock_guard lock(g_registry_cache_mu);
        if (const auto it = g_registry_cache.find(cache_key); it != g_registry_cache.end()) {
            return it->second;
        }
    }

    const std::vector<std::uint8_t> anlagen_bytes = read_all(anlagen_path);
    auto anlagen = formats::anlagen::AnlagenFile::parse(anlagen_bytes);
    if (!anlagen) {
        out.error = "cannot read " + anlagen_path.string();
        return out;
    }

    std::vector<formats::figuren::Entry> figure_entries;
    const std::vector<std::uint8_t> figure_bytes = read_all(figures_path);
    auto header = formats::figuren::FigurenHeader::parse(figure_bytes);
    if (header) {
        figure_entries = std::move(header.value().entries);
    } else if (figures == FigureEntries::Required) {
        out.error = header.error();
        return out;
    } else {
        // sim_replay printed this for every parse failure, not the parser's text.
        out.figure_note = "no figure types (cannot read " + figures_path.string() + ")";
    }

    const std::vector<std::uint8_t> walk_bytes = read_all(annowelt_path);
    auto walk = formats::annowelt::read_walk_tables(walk_bytes);
    if (!walk) {
        out.error = std::string("AnnoWelt.dll: ") + formats::annowelt::error_message(walk.error());
        return out;
    }

    const std::vector<std::uint8_t> group_bytes = read_all(bgruppen_path);
    std::vector<sim::GoodsInfo> goods = sim::original_goods();
    if (const std::string problem = sim::apply_goods_metadata(group_bytes, goods);
        !problem.empty()) {
        out.error = problem;
        return out;
    }
    auto groups = sim::parse_house_groups(group_bytes, goods);
    if (!groups) {
        out.error = "BGruppen.dat: " + groups.error();
        return out;
    }

    auto stages = sim::parse_stage_table(group_bytes);
    if (!stages) {
        out.error = stages.error();
        return out;
    }
    auto built = sim::TypeRegistry::build(
        anlagen.value().entries, goods, sim::SimConfig{}, figure_entries,
        std::make_shared<const formats::annowelt::WalkTables>(std::move(walk).value()),
        std::move(groups).value(), std::move(stages).value(),
        /*declare_irregular_successors=*/true,
        // Original content declarations, not runtime id branches..
        sim::BuildAvailabilityProfile{{46, 47, 48, 49, 50, 51, 52, 53, 54, 55},
                                      {{sim::TypeId{1021}, {35, 36}},
                                       {sim::TypeId{2518}, {53}}}});
    if (!built) {
        out.error = built.error();
        return out;
    }
    out.types = std::move(built).value();
    if (stamp != 0u) {
        const std::lock_guard lock(g_registry_cache_mu);
        g_registry_cache[cache_key] = out;
    }
    return out;
}

} // namespace anno::sim_load

namespace anno::sim_load {

std::vector<std::string> default_canonical_city_names() {
    return {
        "Abemsville", "Abmont",      "Altenburg",  "Argenhall",  "Avenaria",    "Barlin",
        "Baston",     "Bergen",      "Bichester",  "Bilbao",     "Blackpul",    "Bordeaux",
        "Bremen",     "Bristol",     "Bruegge",    "Cadiz",      "Calais",      "Danzig",
        "Drebtown",   "Emden",       "Faro",       "Flensburg",  "Genua",       "Groningen",
        "Hamburg",    "Hanseheim",   "Harwich",    "Kiel",       "Korfu",       "La Rochelle",
        "Lissabon",   "Luebeck",     "Malmoe",     "Marseille",  "Nantes",      "Neapel",
        "Nordhaven",  "Oldenburg",   "Palermo",    "Plymouth",   "Porto",       "Puerto Pablo",
        "Queckborm",  "Querfort",    "Radolfsell", "Ragusa",     "Riga",        "Rostock",
        "Rotterdam",  "Santander",   "Sevilla",    "Stettin",    "Stralsund",   "Syrakus",
        "Toulon",     "Triest",      "Ubleck",     "Uhlburg",    "Valencia",    "Vigo",
        "Wismar",     "Wolgast",     "Yarmouth",   "Zeeland",
    };
}

formats::Result<std::vector<std::string>, std::string>
load_city_names(const std::filesystem::path& game_dir) {
    auto gs_res = formats::GameSource::open(game_dir);
    const fs::path texte_file = gs_res ? gs_res.value().texte_path() : (game_dir / "Texte.dat");
    const auto bytes_opt = formats::read_file(texte_file);
    if (!bytes_opt) {
        return std::string("Texte.dat: cannot be opened in the game directory");
    }
    const std::vector<std::uint8_t>& bytes = *bytes_opt;
    const formats::text::Texte texte = formats::text::Texte::parse(bytes);
    const formats::text::TextSection* section = texte.section("STAEDTE");
    if (section == nullptr) {
        return std::string("Texte.dat: no [STAEDTE] section");
    }
    std::vector<std::string> names;
    names.reserve(section->lines.size());
    for (const formats::Bytes& line : section->lines) {
        std::string name(line.begin(), line.end());
        if (name.find('\0') != std::string::npos) {
            return std::string("Texte.dat [STAEDTE]: a name contains a NUL byte");
        }
        names.push_back(std::move(name));
    }
    return names;
}

} // namespace anno::sim_load
