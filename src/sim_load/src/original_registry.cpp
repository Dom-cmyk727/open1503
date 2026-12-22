// The original-data registry build. See original_registry.hpp.
#include <fstream>
#include <iterator>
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
    const std::vector<std::uint8_t> anlagen_bytes = read_all(anlagen_path);
    auto anlagen = formats::anlagen::AnlagenFile::parse(anlagen_bytes);
    if (!anlagen) {
        out.error = "cannot read " + anlagen_path.string();
        return out;
    }

    std::vector<formats::figuren::Entry> figure_entries;
    const fs::path figures_path = gs.figuren_header_path();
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

    const std::vector<std::uint8_t> walk_bytes = read_all(gs.annowelt_path());
    auto walk = formats::annowelt::read_walk_tables(walk_bytes);
    if (!walk) {
        out.error = std::string("AnnoWelt.dll: ") + formats::annowelt::error_message(walk.error());
        return out;
    }

    const std::vector<std::uint8_t> group_bytes = read_all(gs.data_path("BGruppen.dat"));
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
    return out;
}

} // namespace anno::sim_load

namespace anno::sim_load {

formats::Result<std::vector<std::string>, std::string>
load_city_names(const std::filesystem::path& game_dir) {
    auto gs_res = formats::GameSource::open(game_dir);
    const fs::path texte_file = gs_res ? gs_res.value().texte_path() : (game_dir / "Texte.dat");
    std::ifstream in(texte_file, std::ios::binary);
    if (!in) {
        return std::string("Texte.dat: cannot be opened in the game directory");
    }
    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                          std::istreambuf_iterator<char>());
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
