#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iterator>
#include <numeric>
#include <span>
#include <utility>

#include <anno/app/figure_layer.hpp>
#include <anno/app/golondrina.hpp>
#include <anno/app/loader.hpp>
#include <anno/app/ship_layer.hpp>
#include <anno/app/view_rotate.hpp>
#include <anno/assets/figure.hpp>
#include <anno/formats/bytes.hpp>
#include <anno/formats/file.hpp>
#include <anno/render/iso.hpp>
#include <anno/sim/enhanced_gameplay.hpp>
#include <anno/sim/hunting.hpp>
#include <anno/sim/placement.hpp>
#include <anno/sim/resident_job.hpp>
#include <anno/sim/terrain_view.hpp>
#include <anno/sim/transport.hpp>

namespace anno::app {

namespace {

constexpr std::uint32_t kRingFigId = 0xFFFEu;
constexpr std::uint32_t kHpBarFigId = 0xFFFDu;
constexpr std::uint32_t kWakeFoamFigId = 0xFFFCu;
constexpr std::uint32_t kVfxBallFigId = 0xFFFBu;
constexpr std::uint32_t kVfxFlashFigId = 0xFFFAu;
constexpr std::uint32_t kVfxSmokeFigId = 0xFFF9u;
constexpr std::uint32_t kVfxSplashFigId = 0xFFF8u;
constexpr std::uint32_t kVfxFireFlameFigId = 0xFFF7u;
constexpr std::uint32_t kVfxFireSmokeFigId = 0xFFF6u;
constexpr std::uint32_t kBuildingFireFigId = 0xFFF5u;
constexpr std::uint32_t kVfxWaterStreamFigId = 0xFFF4u;
constexpr std::uint32_t kVfxWaterSprayFigId = 0xFFF3u;
constexpr std::uint32_t kJetDirections = 16u; // of the pieces of a water jet, over half a turn
constexpr std::uint32_t kVfxWaterSteamFigId = 0xFFF1u;
constexpr std::uint32_t kShipFlagFigId = 0xFFE8u;
// The sheet of tools/fire_showcase/capture.py game: supports the current 60 FPS sheet (tiles 56,
// 28, 14, 7 px wide drawn 1.5x with bilinear filtering) and the legacy 20 FPS sheet (84, 42, 20, 10).
constexpr int kFireColumns = 10;
constexpr int kFireCellW = 252, kFireCellH = 420; // for tiles kTile[0].w wide
constexpr int kFireFootX = 84, kFireFootY = 392;  // the foot of the flames in a cell
constexpr std::array<int, render::kGroups + 1> kFireTilesLegacy{84, 42, 20, 10};
constexpr std::array<int, render::kGroups + 1> kFireTiles60{56, 28, 14, 7};
constexpr std::uint32_t kShipCannonballFigKind = 1539u; // EffekteKanonenkugel
constexpr std::uint32_t kSailorFigKind = 713u;          // goes overboard when a ship blows up
constexpr std::uint32_t kShipMuzzleFigKind = 1580u;     // EffektSchiffskanone01
constexpr std::uint32_t kHunterArrowFigKind = 1586u;    // JAEGER (108) bow arrow projectile
constexpr std::uint32_t kFireFlameLargeFigKind = 1596u; // EffektFeuer01 (30 frames)
constexpr std::uint32_t kFireFlameSmallFigKind = 1598u; // EffektFeuer02 (30 frames)
constexpr std::uint32_t kFireSmokeFigKind = 1610u;      // Effekt_Feuerrauch01 (32 frames)
constexpr std::uint32_t kFireWaterJetFigKind = 1614u;   // Effekt_Feuerwehrwasser02 (12 frames)
constexpr std::uint32_t kJobFirefighter = 0x20u;        // Authentic ROUTETYPE::LOESCH (FIG 145)
constexpr std::uint32_t kJobWhalerBoat = 0x3Fu;
constexpr std::uint32_t kJobWildlife = 0x3Eu;
constexpr std::uint32_t kJobHunterPatrol = 0x3Du;
constexpr std::uint32_t kJobScoutPatrol = 0x3Cu;
constexpr std::uint32_t kJobSoldierPatrol = 0x3Bu;
constexpr std::uint32_t kJobScoutMule = 0x3Au;
constexpr std::uint32_t kJobFurTrapper = 0x0Du;

/// `tenths`: radius of the ring in tenths of a tile.
render::UnitFrame make_ring_frame(std::size_t group, std::uint32_t rgb, std::uint32_t tenths) {
    const auto [tw, th] = render::kTile[group];
    const bool compact = tenths < 8u;
    const int rx =
        std::max(compact ? 4 : 5, static_cast<int>(static_cast<std::uint32_t>(tw) * tenths / 10u));
    const int ry =
        std::max(compact ? 2 : 3, static_cast<int>(static_cast<std::uint32_t>(th) * tenths / 10u));
    const int thick = std::max(1, static_cast<int>(tw / (compact ? 28 : 24)));
    const int w = 2 * rx + 3, h = 2 * ry + 3;
    auto img = std::make_shared<render::Rgba>();
    img->width = static_cast<std::uint16_t>(w);
    img->height = static_cast<std::uint16_t>(h);
    img->pixels.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4, 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const double dx = (x - (rx + 1)) / static_cast<double>(rx);
            const double dy = (y - (ry + 1)) / static_cast<double>(ry);
            const double r = std::sqrt(dx * dx + dy * dy);
            const double inner = 1.0 - static_cast<double>(thick) / rx;
            if (r <= 1.0 && r >= inner) {
                std::uint8_t* p =
                    &img->pixels[(static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                  static_cast<std::size_t>(x)) *
                                 4];
                p[0] = static_cast<std::uint8_t>(rgb >> 16);
                p[1] = static_cast<std::uint8_t>(rgb >> 8);
                p[2] = static_cast<std::uint8_t>(rgb);
                p[3] = 255;
            }
        }
    }
    formats::figuren::Frame frame;
    frame.width = img->width;
    frame.height = img->height;
    frame.anchor_x = static_cast<std::int16_t>(rx + 1);
    frame.anchor_y = static_cast<std::int16_t>(ry + 1);
    return render::UnitFrame{
        frame, img,
        render::UnitFrameId{true, kRingFigId,
                            static_cast<std::uint32_t>(group + 8u * tenths), rgb}};
}

render::UnitFrame make_wake_foam_frame(std::size_t group, std::uint32_t phase) {
    const auto [tw, th] = render::kTile[group];
    const int rx = std::max(4, static_cast<int>(tw * 3 / 10));
    const int ry = std::max(3, static_cast<int>(th * 3 / 10));
    const int w = 2 * rx + 3;
    const int h = 2 * ry + 3;
    auto img = std::make_shared<render::Rgba>();
    img->width = static_cast<std::uint16_t>(w);
    img->height = static_cast<std::uint16_t>(h);
    img->pixels.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4, 0);
    const double ph = static_cast<double>(phase) * 1.5707963;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const double nx = (x - (rx + 1)) / static_cast<double>(rx);
            const double ny = (y - (ry + 1)) / static_cast<double>(ry);
            const double r2 = nx * nx + ny * ny;
            if (r2 >= 1.0) {
                continue;
            }
            // Soft, feathery whitewater foam fading smoothly to zero at edges (no harsh ovals)
            const double edge = 1.0 - r2;
            const double ripple = 0.65 + 0.35 * std::sin(nx * 5.0 + ph) * std::cos(ny * 4.5 - ph * 0.7);
            const double a = std::clamp(edge * edge * edge * ripple * 1.15, 0.0, 0.46);
            const std::uint8_t alpha = static_cast<std::uint8_t>(std::lround(a * 255.0));
            if (alpha < 10u) {
                continue;
            }
            std::uint8_t* p =
                &img->pixels[(static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                              static_cast<std::size_t>(x)) *
                             4];
            p[0] = 226u;
            p[1] = 244u;
            p[2] = 252u;
            p[3] = alpha;
        }
    }
    formats::figuren::Frame frame;
    frame.width = img->width;
    frame.height = img->height;
    frame.anchor_x = static_cast<std::int16_t>(rx + 1);
    frame.anchor_y = static_cast<std::int16_t>(ry + 1);
    return render::UnitFrame{
        frame, img,
        render::UnitFrameId{true, kWakeFoamFigId,
                            static_cast<std::uint32_t>(group * 16u + (phase & 7u)), 0u}};
}

std::uint16_t gfx_action_code(const formats::figuren::GfxSet& set) {
    if (set.prefix.size() >= 2) {
        return formats::u16_le(set.prefix, 0);
    }
    return 0xFFFFu;
}

const formats::figuren::GfxSet* pick_gfx_set(const formats::figuren::Entry& entry,
                                             FigureAction action) {
    if (entry.gfx.empty()) {
        return nullptr;
    }
    std::array<std::uint16_t, 4> prefs{};
    switch (action) {
    case FigureAction::Idle:
        // Jaeger (108) has no 0x00 set. Its eight stationary facings are
        // 0x0d. Falling through to 0x04 cycles the feet during lodge waits.
        if (entry.id == 108u) {
            prefs = {0x00u, 0x0Du, 0x07u, 0x11u};
        } else {
            prefs = {0x00u, 0x04u, 0x07u, 0x05u};
        }
        break;
    case FigureAction::Walk:
        prefs = {0x04u, 0x05u, 0x00u, 0x07u};
        break;
    case FigureAction::Carry:
        prefs = {0x05u, 0x04u, 0x07u, 0x00u};
        break;
    case FigureAction::Work:
        prefs = {0x07u, 0x08u, 0x00u, 0x04u};
        break;
    case FigureAction::Shoot:
        prefs = {0x0Cu, 0x07u, 0x0Du, 0x04u};
        break;
    case FigureAction::Die:
        prefs = {0x11u, 0x00u, 0x0Du, 0x07u};
        break;
    }
    auto set_has_pixels = [](const formats::figuren::GfxSet& g) {
        if (g.frame_sets.empty() || g.frame_sets.front().frames.empty()) {
            return false;
        }
        for (const auto& f : g.frame_sets.front().frames) {
            if (f.length > 0 && f.width > 0 && f.height > 0) {
                return true;
            }
        }
        return false;
    };
    for (const std::uint16_t want : prefs) {
        for (const auto& g : entry.gfx) {
            if (set_has_pixels(g) && gfx_action_code(g) == want) {
                return &g;
            }
        }
    }
    for (const auto& g : entry.gfx) {
        if (set_has_pixels(g)) {
            return &g;
        }
    }
    return nullptr;
}

std::pair<std::uint32_t, std::uint32_t> read_anim_meta(const formats::figuren::GfxSet& set,
                                                       std::size_t total_frames) {
    std::uint32_t fpf = 1u;
    std::uint32_t ms = 90u;
    for (const auto& rec : set.records) {
        if (rec.name() == "ANIM" && rec.payload.size() >= 8) {
            const std::uint32_t w0 = formats::u32_le(rec.payload, 0);
            const std::uint32_t w1 = formats::u32_le(rec.payload, 4);
            const std::uint32_t parsed_fpf = w0 >> 16;
            const std::uint32_t parsed_ms = w1 & 0xFFFFu;
            if (parsed_fpf >= 1u && parsed_fpf <= total_frames &&
                (total_frames % parsed_fpf) == 0) {
                fpf = parsed_fpf;
            }
            if (parsed_ms >= 30u && parsed_ms <= 2000u) {
                ms = parsed_ms;
            }
            break;
        }
    }
    return {fpf, ms};
}

std::uint8_t dir16_from_vel(double dx, double dy) {
    constexpr double kPi = 3.14159265358979323846;
    const double ang = std::atan2(dy, -dx);
    return static_cast<std::uint8_t>(static_cast<int>(std::lround(ang * (8.0 / kPi))) & 15);
}

std::uint32_t bird_kind_for_climate(std::uint8_t climate, std::uint32_t slot) {
    // 513 = Seagull (Möve), 518 = Raven (Rabe), 525 = Falcon (Falke),
    // 512 = Vulture (Aasgeier), 519/520/521/522 = Parrots/Tropical birds.
    if ((slot % 3u) == 0u) {
        return 513u; // coastal seagulls on every island
    }
    switch (climate) {
    case 0: // Polar
        return 513u;
    case 1: // Tundra
    case 2: // Nord / Temperate
        return (slot % 3u == 1u) ? 518u : 525u;
    case 3: // Praerie
    case 5: // Steppe
    case 6: // Desert
        return (slot % 3u == 1u) ? 512u : 525u;
    case 4: // Dschungel
        return 519u + (slot % 4u); // 519..522
    default:
        return 518u;
    }
}

std::uint32_t marine_kind_for_climate(std::uint8_t climate, std::uint32_t slot) {
    // Authentic FigurenHeader marine species:
    // 1202 = Whale, 1200 = Dolphin, 511/1201/1203/1204/1205/1207 = Fish & Sharks.
    switch (climate) {
    case 0: // Polar
    case 1: // Tundra
        switch (slot % 4u) {
        case 0u: return 1202u; // Whale
        case 1u: return 1201u;
        case 2u: return 511u;
        default: return 1203u;
        }
    case 2: // Nord
        switch (slot % 5u) {
        case 0u: return 1202u; // Whale (northern waters only)
        case 1u: return 1200u; // Dolphin
        case 2u: return 511u;
        case 3u: return 1204u;
        default: return 1205u;
        }
    default: // Prairie / Jungle / Steppe / Desert (warm seas — no whales)
        switch (slot % 4u) {
        case 0u: return 1200u; // Dolphin
        case 1u: return 1203u; // Shark / tropical fish
        case 2u: return 1205u;
        default: return 1207u;
        }
    }
}

std::uint64_t ambient_mix(std::uint64_t a, std::uint64_t b, std::uint64_t c) {
    std::uint64_t x = a * 0x9E3779B97F4A7C15ULL ^ (b + 0xBF58476D1CE4E5B9ULL) ^ (c << 17);
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

std::array<std::uint32_t, 32> ambient_wildlife_species(std::uint8_t climate) {
    // Authentic Anno 1503 7-climate fauna tables:
    // 0 Polar, 1 Tundra, 2 Nord, 3 Prairie, 4 Jungle, 5 Steppe, 6 Desert.
    static constexpr std::array<std::array<std::uint32_t, 32>, 7> kTable = {{
        {128u, 1206u, 129u, 129u, 128u, 128u, 129u, 128u, 129u, 1206u, 128u, 529u, 129u, 129u, 128u, 128u,
         128u, 1206u, 129u, 129u, 128u, 128u, 129u, 128u, 129u, 1206u, 128u, 529u, 129u, 129u, 128u, 128u},
        {127u, 127u, 530u, 131u, 516u, 516u, 529u, 503u, 501u, 516u, 501u, 516u, 514u, 504u, 514u, 514u,
         127u, 127u, 131u, 530u, 516u, 516u, 530u, 503u, 501u, 516u, 501u, 516u, 514u, 504u, 514u, 514u},
        {501u, 501u, 528u, 501u, 501u, 502u, 502u, 514u, 503u, 503u, 504u, 504u, 504u, 505u, 505u, 530u,
         501u, 501u, 528u, 501u, 501u, 502u, 502u, 514u, 503u, 530u, 504u, 504u, 504u, 505u, 505u, 131u},
        {141u, 141u, 141u, 117u, 117u, 117u, 117u, 117u, 530u, 131u, 502u, 502u, 502u, 502u, 502u, 502u,
         141u, 141u, 141u, 117u, 117u, 117u, 117u, 117u, 131u, 131u, 502u, 502u, 502u, 502u, 502u, 502u},
        {531u, 116u, 201u, 201u, 119u, 132u, 132u, 116u, 531u, 135u, 135u, 120u, 119u, 531u, 119u, 119u,
         116u, 120u, 201u, 120u, 201u, 132u, 132u, 116u, 135u, 531u, 135u, 116u, 531u, 119u, 119u, 119u},
        {517u, 117u, 117u, 118u, 531u, 120u, 120u, 122u, 517u, 122u, 123u, 132u, 137u, 137u, 120u, 126u,
         117u, 517u, 517u, 118u, 517u, 120u, 531u, 122u, 122u, 122u, 123u, 132u, 137u, 137u, 201u, 117u},
        {517u, 117u, 117u, 118u, 531u, 120u, 120u, 122u, 517u, 122u, 123u, 132u, 137u, 137u, 120u, 126u,
         117u, 517u, 517u, 118u, 517u, 120u, 531u, 122u, 122u, 122u, 123u, 132u, 137u, 137u, 201u, 117u},
    }};
    return kTable[std::min<std::size_t>(climate, kTable.size() - 1)];
}

bool is_ambient_predator(std::uint32_t kind) {
    return kind == 127u || kind == 129u || kind == 131u || kind == 135u;
}

bool island_intersects_view(const sim::TileRect& r, double pad, int ww, int wh,
                            std::uint8_t cam_rot,
                            const std::optional<std::array<double, 4>>& view_box) {
    if (!view_box) {
        return true;
    }
    const double x0 = static_cast<double>(r.x0) - pad;
    const double y0 = static_cast<double>(r.y0) - pad;
    const double x1 = static_cast<double>(r.x0 + static_cast<std::int32_t>(r.w)) + pad;
    const double y1 = static_cast<double>(r.y0 + static_cast<std::int32_t>(r.h)) + pad;
    if ((cam_rot & 3u) == 0u) {
        return !(x1 < (*view_box)[0] || y1 < (*view_box)[1] ||
                 x0 > (*view_box)[2] || y0 > (*view_box)[3]);
    }
    double vx0 = 1e9, vy0 = 1e9, vx1 = -1e9, vy1 = -1e9;
    for (const double wx : {x0, x1}) {
        for (const double wy : {y0, y1}) {
            const auto [vx, vy] = world_to_view_pt(wx, wy, ww, wh, cam_rot);
            vx0 = std::min(vx0, vx);
            vy0 = std::min(vy0, vy);
            vx1 = std::max(vx1, vx);
            vy1 = std::max(vy1, vy);
        }
    }
    return !(vx1 < (*view_box)[0] || vy1 < (*view_box)[1] ||
             vx0 > (*view_box)[2] || vy0 > (*view_box)[3]);
}

std::size_t count_island_buildings(const sim::Island& isl) {
    std::size_t n = 0;
    for (const auto& c : isl.cities) {
        if (!c.has_value()) {
            continue;
        }
        for (const auto& list : c->index.lists) {
            for (const auto& sl : list.slots) {
                if (sl.has_value()) {
                    ++n;
                }
            }
        }
    }
    return n;
}

} // namespace

std::pair<float, float> interpolated_figure_pos(std::pair<float, float> prev,
                                                std::pair<float, float> curr, float alpha) {
    const float dx = curr.first - prev.first;
    const float dy = curr.second - prev.second;
    if (dx * dx + dy * dy > 4.0f) {
        return curr; // snap across respawns / teleports
    }
    const float a = std::clamp(alpha, 0.0f, 1.0f);
    return {prev.first + dx * a, prev.second + dy * a};
}

std::optional<FigureAction> figure_visible_action(const sim::Figure& f,
                                                const sim::WildlifeState* wildlife,
                                                std::optional<std::uint16_t> world_t) {
    if (f.parent.valid()) {
        return std::nullopt;
    }
    if (f.expiry_stamp.has_value()) {
        // Show dying soldiers/scouts playing their 0x11 death animation for 5s (2500 ticks).
        if (f.job == kJobSoldierPatrol || f.job == kJobScoutPatrol) {
            if (!world_t.has_value() ||
                static_cast<std::uint16_t>(*world_t - *f.expiry_stamp) < 2500u) {
                return FigureAction::Die;
            }
        }
        return std::nullopt;
    }
    if (f.nav.has_value()) {
        if ((f.state_word & sim::kShipOnStocksState) != 0u) {
            return std::nullopt;
        }
        const bool moving = (f.nav->seg.kind != sim::NavSegKind::Idle) || !f.nav->nodes.empty() ||
                            f.nav->order.has_value();
        return moving ? FigureAction::Walk : FigureAction::Idle;
    }
    if (f.harvest.has_value()) {
        switch (f.harvest->step) {
        case sim::HarvestStep::Start:
        case sim::HarvestStep::Done:
            return std::nullopt;
        case sim::HarvestStep::Cut:
            return FigureAction::Work;
        case sim::HarvestStep::ToHome:
            if (f.harvest->route.empty()) {
                return std::nullopt;
            }
            return f.cargo_88 > 0 ? FigureAction::Carry : FigureAction::Walk;
        case sim::HarvestStep::ToTree:
            return FigureAction::Walk;
        default:
            return FigureAction::Idle;
        }
    }
    if (f.resident.has_value()) {
        switch (f.resident->step) {
        case sim::ResidentStep::Start:
        case sim::ResidentStep::Done:
            return std::nullopt;
        case sim::ResidentStep::ToStall:
            return FigureAction::Walk;
        case sim::ResidentStep::ToHome:
            return FigureAction::Carry;
        case sim::ResidentStep::Wait:
            return FigureAction::Work;
        default:
            return FigureAction::Idle;
        }
    }
    if (sim::transport_runs_job(f.job)) {
        switch (f.transport.step) {
        case sim::TransportStep::Start:
        case sim::TransportStep::Done:
            return std::nullopt;
        case sim::TransportStep::ToSource:
            return FigureAction::Walk;
        case sim::TransportStep::ToHome:
            return f.cargo_88 > 0 ? FigureAction::Carry : FigureAction::Walk;
        case sim::TransportStep::Load:
            // Market carts and workshop carriers step inside the doorway while loading/unloading
            // instead of looping their walking animation stationary on the grass outside.
            return std::nullopt;
        default:
            return FigureAction::Idle;
        }
    }
    if (f.job == kJobFirefighter) {
        if (f.transport.step == sim::TransportStep::Load) {
            return FigureAction::Shoot; // Authentic FIG 145 action 0x0c pumping/dousing animation!
        }
        if ((f.transport.step == sim::TransportStep::ToSource ||
             f.transport.step == sim::TransportStep::ToHome) &&
            !f.transport.route.empty()) {
            return FigureAction::Walk;
        }
        return FigureAction::Idle;
    }
    if (f.job == kJobWhalerBoat) {
        if (f.transport.step == sim::TransportStep::ToSource && !f.transport.route.empty()) {
            return FigureAction::Walk;
        }
        if (f.transport.step == sim::TransportStep::ToHome && !f.transport.route.empty()) {
            return f.cargo_88 > 0 ? FigureAction::Carry : FigureAction::Walk;
        }
        if (f.transport.step == sim::TransportStep::Load) {
            return FigureAction::Carry;
        }
        return FigureAction::Idle;
    }
    if (f.job == kJobFurTrapper) {
        if (wildlife != nullptr) {
            if (const auto* m = wildlife->find_mission(f.id)) {
                switch (m->phase) {
                case sim::HuntPhase::Shoot:
                    return FigureAction::Shoot;
                case sim::HuntPhase::Loot:
                    return FigureAction::Work;
                case sim::HuntPhase::ReturnHome:
                    return f.cargo_88 > 0 ? FigureAction::Carry : FigureAction::Walk;
                case sim::HuntPhase::Approach:
                case sim::HuntPhase::ToCorpse:
                    return FigureAction::Walk;
                }
            }
        }
        if (f.transport.step == sim::TransportStep::ToSource && !f.transport.route.empty()) {
            return FigureAction::Walk;
        }
        if (f.transport.step == sim::TransportStep::ToHome && !f.transport.route.empty()) {
            return f.cargo_88 > 0 ? FigureAction::Carry : FigureAction::Walk;
        }
        if (f.transport.step == sim::TransportStep::Load) {
            return FigureAction::Work;
        }
        return FigureAction::Idle;
    }
    if (f.job == kJobWildlife) {
        const auto* ag = wildlife != nullptr ? wildlife->find_agent(f.id) : nullptr;
        if ((f.state_word & sim::kWildlifeDeadStateBit) != 0u || f.hp == 0u ||
            (ag != nullptr && ag->corpse_until != 0u)) {
            return FigureAction::Die;
        }
        if (ag != nullptr && ag->attack_timer > 0u) {
            return FigureAction::Shoot;
        }
        if (!f.transport.route.empty()) {
            return FigureAction::Walk;
        }
        return FigureAction::Idle;
    }
    if (f.job == kJobHunterPatrol || f.job == kJobScoutPatrol ||
        f.job == kJobSoldierPatrol || f.job == 0x3Au) {
        if ((f.job == kJobSoldierPatrol || f.job == kJobScoutPatrol) &&
            f.expiry_stamp.has_value()) {
            return FigureAction::Die;
        }
        if ((f.job == kJobSoldierPatrol || f.job == kJobScoutPatrol) &&
            (f.state_word & 0x0400u) != 0u) {
            return FigureAction::Shoot;
        }
        if ((f.transport.step == sim::TransportStep::ToSource ||
             (f.job == kJobHunterPatrol && f.transport.step == sim::TransportStep::ToHome)) &&
            !f.transport.route.empty()) {
            return FigureAction::Walk;
        }
        if (f.job == kJobHunterPatrol && f.transport.step == sim::TransportStep::Load) {
            return FigureAction::Work;
        }
        return FigureAction::Idle;
    }
    return FigureAction::Idle;
}

FigureLayer::FigureLayer(std::filesystem::path game_dir) : game_dir_(std::move(game_dir)) {
    header_job_ = std::async(std::launch::async, [dir = game_dir_] {
        HeaderLoad load;
        auto bytes = formats::read_file(dir / "FigurenHeader.dat");
        if (!bytes) {
            return load;
        }
        load.bytes = std::move(*bytes);
        if (auto parsed = formats::figuren::FigurenHeader::parse(load.bytes)) {
            load.header = std::move(parsed).value();
        } else {
            load.bytes.clear();
        }
        return load;
    });
}

FigureLayer::~FigureLayer() {
    {
        const std::lock_guard lock(bg_mutex_);
        bg_stop_ = true;
    }
    bg_wake_.notify_all();
    for (auto& th : workers_) {
        if (th.joinable()) {
            th.join();
        }
    }
}

void FigureLayer::ensure_workers_started() {
    if (!workers_.empty()) {
        return;
    }
    // 2-4 persistent workers leave ample CPU headroom for sim ticks and chunk workers (Option B).
    const std::size_t count =
        std::clamp<std::size_t>(std::thread::hardware_concurrency() / 4u, 2u, 4u);
    workers_.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        workers_.emplace_back([this] { worker_loop(); });
    }
}

void FigureLayer::set_worker_delay_ms_for_test(std::uint32_t ms) {
    const std::lock_guard lock(bg_mutex_);
    worker_delay_ms_ = ms;
}

void FigureLayer::worker_loop() {
    const assets::unit::VolumeReader read = make_figure_volume_reader(game_dir_);
    for (;;) {
        Key key;
        std::uint32_t delay_ms = 0;
        {
            std::unique_lock lock(bg_mutex_);
            bg_wake_.wait(lock, [this] {
                return bg_stop_ || !bg_queues_[0].empty() || !bg_queues_[1].empty() ||
                       !bg_queues_[2].empty();
            });
            if (bg_stop_) {
                return;
            }
            bool got = false;
            for (auto& q : bg_queues_) {
                while (!q.empty()) {
                    const BgJob job = q.front();
                    q.pop_front();
                    const auto git = bg_req_gen_.find(job.key);
                    if (git == bg_req_gen_.end() || git->second != job.gen ||
                        bg_completed_.contains(job.key) || !bg_claimed_.insert(job.key).second) {
                        continue; // superseded promotion or already completed/claimed
                    }
                    bg_req_gen_.erase(git);
                    key = job.key;
                    delay_ms = worker_delay_ms_;
                    ++bg_active_;
                    got = true;
                    break;
                }
                if (got) {
                    break;
                }
            }
            if (!got) {
                continue;
            }
        }
        if (delay_ms > 0u) {
            std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
        }
        auto anim = decode_anim(key, read);
        const std::lock_guard lock(bg_mutex_);
        --bg_active_;
        ++bg_decodes_total_;
        bg_completed_.insert(key);
        bg_done_.emplace_back(key, std::move(anim));
    }
}

std::vector<LiveFigureSnapshot>
FigureLayer::snapshot_world(const sim::World& world,
                            std::optional<std::array<double, 4>> world_box,
                            std::span<const sim::FigureId> keep_ids,
                            bool include_wildlife) {
    std::vector<LiveFigureSnapshot> out;
    const auto& types = world.types();
    const auto& players = world.players();
    const auto& reg = world.figures();
    const auto is_kept = [&](sim::FigureId id) -> bool {
        for (const sim::FigureId k : keep_ids) {
            if (k == id) {
                return true;
            }
        }
        return false;
    };
    const std::uint16_t world_t = static_cast<std::uint16_t>(world.clock().tick());
    auto emit_figure = [&](const sim::Figure& f, bool force_keep) {
        if ((f.state_word & 0x2000u) != 0u) {
            return; // BigBrother SET_UNIT_VISIBLE(obj, FALSE) hidden scenario actor
        }
        if (!include_wildlife && f.job == kJobWildlife && !force_keep) {
            return;
        }
        if (world_box && !force_keep) {
            const double tx = static_cast<double>(f.pos.x) / 256.0;
            const double ty = static_cast<double>(f.pos.y) / 256.0;
            if ((tx < (*world_box)[0] || ty < (*world_box)[1] || tx > (*world_box)[2] ||
                 ty > (*world_box)[3]) &&
                !is_kept(f.id)) {
                return;
            }
        }
        const auto action =
            figure_visible_action(f, &world.extension_rules().wildlife, world_t);
        if (!action.has_value()) {
            return;
        }
        // Residents disappear through their own door as soon as they cross the footprint, and also
        // stay hidden inside enterable public buildings (Wirtshaus, Kapelle, Schule, Arzt, etc.)
        // while visiting or stepping across their doorway, whereas open-air MarketStall shoppers
        // stay visible standing outside along the counter.
        if (f.resident) {
            if (f.resident->step == sim::ResidentStep::Wait && f.resident->target.valid()) {
                const auto* target = world.find_building(f.resident->target);
                const auto* tt = target ? types.find(target->type) : nullptr;
                if (tt != nullptr && sim::is_enterable_service_building(tt->cls)) {
                    return;
                }
            }
            if (f.resident->step == sim::ResidentStep::ToHome ||
                f.resident->step == sim::ResidentStep::ToStall) {
                const std::int32_t tx = sim::tile_of_q8(f.pos.x);
                const std::int32_t ty = sim::tile_of_q8(f.pos.y);
                const auto* home = world.find_building(f.home);
                const auto* type = home ? types.find(home->type) : nullptr;
                if (type && sim::tile_in_footprint(*home, *type, tx, ty)) {
                    return;
                }
                // Only hide a resident inside an enterable service building (e.g. Wirtshaus) when
                // that specific building is their destination OR when stepping out of an enterable
                // service building on their way home (`ToHome`, after `start_home()` clears target).
                if (f.resident->target.valid()) {
                    const auto* tgt = world.find_building(f.resident->target);
                    const auto* tt = tgt ? types.find(tgt->type) : nullptr;
                    if (tt != nullptr && sim::is_enterable_service_building(tt->cls) &&
                        sim::tile_in_footprint(*tgt, *tt, tx, ty)) {
                        return;
                    }
                } else if (f.resident->step == sim::ResidentStep::ToHome) {
                    if (const auto* r_isl = world.island_at(tx, ty); r_isl != nullptr) {
                        const auto ti = r_isl->tile_index(tx, ty);
                        const std::uint32_t oid = ti != sim::kNoSlot ? r_isl->tiles.object(ti) : 0u;
                        const auto* obt = oid != 0u ? types.find(sim::TypeId{oid}) : nullptr;
                        if (obt != nullptr && sim::is_enterable_service_building(obt->cls)) {
                            return;
                        }
                    }
                }
            }
        }
        LiveFigureSnapshot s;
        s.id = f.id;
        s.kind = f.kind;
        s.owner = f.owner;
        if (const auto* pl = players.find(f.owner); pl != nullptr) {
            const std::uint32_t col =
                pl->default_colour != sim::kNoColour ? pl->default_colour : pl->colour_slot;
            s.colour = static_cast<std::uint8_t>(col % assets::figure::kExtendedPlayerColours.size());
        } else {
            s.colour = static_cast<std::uint8_t>(
                f.owner.v % assets::figure::kExtendedPlayerColours.size());
        }
        s.pos = f.pos;
        s.dir16 = f.dir16;
        s.is_ship = f.nav.has_value();
        s.on_water = s.is_ship || sim::fisher_job(f.job) || f.job == kJobWhalerBoat;
        s.is_wildlife = (f.job == kJobWildlife);
        s.action = *action;
        s.job = f.job;
        if (*action == FigureAction::Die && f.expiry_stamp.has_value()) {
            const std::uint16_t age_ticks =
                static_cast<std::uint16_t>(world_t - *f.expiry_stamp);
            s.die_elapsed_ms = static_cast<std::uint32_t>(age_ticks) * 2u;
            sim::Figure alive = f;
            alive.expiry_stamp.reset();
            s.before_death = figure_visible_action(alive).value_or(FigureAction::Idle);
        }
        if (f.kind == 718u && f.job == kJobScoutMule) {
            const std::uint64_t linked = static_cast<std::uint64_t>(f.home_counter) |
                                         (static_cast<std::uint64_t>(f.cargo_88) << 32);
            if (linked != 0u) {
                s.linked_scout = sim::FigureId{linked};
            }
        }
        if (s.is_ship) {
            const auto* ft = types.find_figure_type(f.kind);
            s.max_hp =
                (ft != nullptr && ft->nav.has_value() && ft->nav->max_hp > 0) ? ft->nav->max_hp : 100u;
            s.hp = f.nav->health.value_or(s.max_hp);
        } else {
            const std::uint32_t base_max = sim::land_unit_max_hp(f.kind, players.find(f.owner));
            s.hp = (*action == FigureAction::Die) ? 0u : (f.hp > 0 ? f.hp : base_max);
            s.max_hp = std::max(base_max, s.hp);
        }
        out.push_back(s);
    };

    // O(visible) spatial frustum path using FigureRegistry::figure_cells (16x16-tile cells).
    if (world_box && !reg.figure_cells.empty()) {
        const std::int32_t cx0 =
            std::max<std::int32_t>(0, static_cast<std::int32_t>(std::floor((*world_box)[0])) >> 4);
        const std::int32_t cz0 =
            std::max<std::int32_t>(0, static_cast<std::int32_t>(std::floor((*world_box)[1])) >> 4);
        const std::int32_t cx1 =
            std::max<std::int32_t>(0, static_cast<std::int32_t>(std::ceil((*world_box)[2])) >> 4);
        const std::int32_t cz1 =
            std::max<std::int32_t>(0, static_cast<std::int32_t>(std::ceil((*world_box)[3])) >> 4);
        std::vector<sim::FigureId> emitted_kept;
        emitted_kept.reserve(keep_ids.size());
        for (std::int32_t cz = cz0; cz <= cz1; ++cz) {
            for (std::int32_t cx = cx0; cx <= cx1; ++cx) {
                const auto cit = reg.figure_cells.find({cz, cx});
                if (cit == reg.figure_cells.end()) {
                    continue;
                }
                for (const sim::FigureId fid : cit->second) {
                    if (const sim::Figure* f = sim::find_figure(reg, fid); f != nullptr) {
                        const bool kept = !keep_ids.empty() && is_kept(fid);
                        if (kept) {
                            emitted_kept.push_back(fid);
                        }
                        emit_figure(*f, kept);
                    }
                }
            }
        }
        for (const sim::FigureId kid : keep_ids) {
            if (std::find(emitted_kept.begin(), emitted_kept.end(), kid) != emitted_kept.end()) {
                continue;
            }
            if (const sim::Figure* f = sim::find_figure(reg, kid); f != nullptr) {
                emit_figure(*f, true);
            }
        }
        return out;
    }

    for (const auto& slot : reg.list.slots) {
        if (!slot.has_value()) {
            continue;
        }
        emit_figure(*slot, false);
    }
    return out;
}

void FigureLayer::ensure_rings() {
    if (rings_.empty()) {
        for (const std::uint32_t rgb : {0xFFE040u, 0x48C8FFu}) {
            const auto ring = [&](std::uint32_t tenths) {
                render::UnitSprite sp;
                for (std::size_t g = 0; g < render::kGroups; ++g) {
                    sp.frames.push_back(make_ring_frame(g, rgb, tenths));
                    sp.shadows.emplace_back();
                }
                return sp;
            };
            rings_.push_back(ring(8u));
            long_ship_rings_.push_back(ring(11u));
            land_rings_.push_back(ring(3u));
        }
    }
    if (hp_bars_.empty()) {
        auto build_bar_table = [](std::vector<render::UnitSprite>& dst, bool land_unit) {
            dst.reserve(21);
            for (std::uint32_t bucket = 0; bucket <= 20u; ++bucket) {
                const float frac = static_cast<float>(bucket) / 20.0f;
                render::UnitSprite bar;
                for (std::size_t g = 0; g < render::kGroups; ++g) {
                    const int w = land_unit ? (g == 0 ? 26 : (g == 1 ? 18 : 12))
                                            : (g == 0 ? 44 : (g == 1 ? 28 : 16));
                    const int h = land_unit ? (g == 0 ? 5 : (g == 1 ? 4 : 3)) : (g == 0 ? 6 : 4);
                    auto img = std::make_shared<render::Rgba>();
                    img->width = static_cast<std::uint16_t>(w);
                    img->height = static_cast<std::uint16_t>(h);
                    img->pixels.assign(
                        static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4, 0);
                    const int raw_fill =
                        static_cast<int>(std::lround(static_cast<float>(w - 2) * frac));
                    const int fill =
                        (bucket > 0u) ? std::clamp(std::max(3, raw_fill), 1, w - 2) : 0;
                    const std::uint8_t fr = frac > 0.5f ? 58 : (frac > 0.25f ? 228 : 216);
                    const std::uint8_t fg = frac > 0.5f ? 204 : (frac > 0.25f ? 174 : 50);
                    const std::uint8_t fb = 48;
                    for (int py = 0; py < h; ++py) {
                        for (int px = 0; px < w; ++px) {
                            std::uint8_t* p =
                                &img->pixels[(static_cast<std::size_t>(py) *
                                                  static_cast<std::size_t>(w) +
                                              static_cast<std::size_t>(px)) *
                                             4];
                            if (px == 0 || py == 0 || px == w - 1 || py == h - 1) {
                                p[0] = 18;
                                p[1] = 14;
                                p[2] = 10;
                                p[3] = 235;
                            } else if (px - 1 < fill) {
                                p[0] = fr;
                                p[1] = fg;
                                p[2] = fb;
                                p[3] = 240;
                            } else {
                                p[0] = 44;
                                p[1] = 26;
                                p[2] = 22;
                                p[3] = 210;
                            }
                        }
                    }
                    formats::figuren::Frame frame;
                    frame.width = img->width;
                    frame.height = img->height;
                    frame.anchor_x = static_cast<std::int16_t>(w / 2);
                    // Ship HP bar sits cleanly above the mainmast flag (matching HE), never over the hull.
                    frame.anchor_y = static_cast<std::int16_t>(
                        land_unit ? (g == 0 ? 48 : (g == 1 ? 30 : 18))
                                  : (g == 0 ? 128 : (g == 1 ? 66 : 34)));
                    bar.frames.push_back(render::UnitFrame{
                        frame, img,
                        render::UnitFrameId{true, kHpBarFigId, static_cast<std::uint32_t>(g),
                                            bucket + (land_unit ? 64u : 0u)}});
                    bar.shadows.emplace_back();
                }
                dst.push_back(std::move(bar));
            }
        };
        build_bar_table(hp_bars_, false);
        build_bar_table(land_hp_bars_, true);
    }
    if (wake_foams_.empty()) {
        wake_foams_.reserve(4);
        for (std::uint32_t ph = 0; ph < 4u; ++ph) {
            render::UnitSprite foam;
            for (std::size_t g = 0; g < render::kGroups; ++g) {
                foam.frames.push_back(make_wake_foam_frame(g, ph));
                foam.shadows.emplace_back();
            }
            wake_foams_.push_back(std::move(foam));
        }
    }
}

bool FigureLayer::ensure_header_loaded(bool allow_wait) {
    if (header_.has_value()) {
        return true;
    }
    if (header_attempted_) {
        return false;
    }
    if (!allow_wait && header_job_.valid() &&
        header_job_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return false;
    }
    header_attempted_ = true;
    HeaderLoad load = header_job_.get();
    if (!load.header) {
        return false;
    }
    // The vector moves its buffer, so what the header refers to in it stays put.
    header_bytes_ = std::move(load.bytes);
    header_ = std::move(load.header);
    vol_reader_ = make_figure_volume_reader(game_dir_);
    return true;
}

namespace {
inline constexpr const auto& kExtPlayerPalette = assets::figure::kExtendedPlayerColours;

const formats::figuren::GfxSet* find_gfx_set_by_code(const formats::figuren::Entry& entry,
                                                     std::uint16_t want_code) {
    auto has_px = [](const formats::figuren::GfxSet& g) {
        if (g.frame_sets.empty() || g.frame_sets.front().frames.empty()) {
            return false;
        }
        for (const auto& f : g.frame_sets.front().frames) {
            if (f.length > 0 && f.width > 0 && f.height > 0) {
                return true;
            }
        }
        return false;
    };
    for (const auto& g : entry.gfx) {
        if (has_px(g) && gfx_action_code(g) == want_code) {
            return &g;
        }
    }
    for (const auto& g : entry.gfx) {
        if (has_px(g)) {
            return &g;
        }
    }
    return nullptr;
}
} // namespace

std::size_t FigureLayer::drain_completed(std::size_t max_publish) {
    std::vector<std::pair<Key, std::optional<AnimSet>>> done;
    std::size_t q_depth = 0;
    std::size_t active = 0;
    std::size_t unpublished = 0;
    std::uint64_t decodes_total = 0;
    {
        const std::lock_guard lock(bg_mutex_);
        if (max_publish == 0u || bg_done_.size() <= max_publish) {
            done.swap(bg_done_);
        } else {
            done.assign(std::make_move_iterator(bg_done_.begin()),
                        std::make_move_iterator(bg_done_.begin() +
                                                static_cast<std::ptrdiff_t>(max_publish)));
            bg_done_.erase(bg_done_.begin(),
                           bg_done_.begin() + static_cast<std::ptrdiff_t>(max_publish));
        }
        for (const auto& [key, anim] : done) {
            (void)anim;
            bg_claimed_.erase(key);
        }
        q_depth = bg_req_gen_.size();
        active = bg_active_;
        unpublished = bg_done_.size();
        decodes_total = bg_decodes_total_;
    }
    for (auto& [key, anim] : done) {
        in_flight_.erase(key);
        if (cache_.contains(key) || failed_.contains(key)) {
            ++bg_duplicate_decodes_;
            continue;
        }
        if (anim) {
            auto [it, inserted] = cache_.emplace(key, std::move(*anim));
            if (inserted) {
                const auto [kind, act_tag, col] = key;
                pose_fallback_.try_emplace(
                    PoseFallbackKey{kind, static_cast<std::uint8_t>(act_tag & 3u), col},
                    &it->second);
            }
        } else {
            failed_.insert(key);
        }
    }
    last_stats_.bg_published += done.size();
    last_stats_.queue_depth = q_depth;
    last_stats_.bg_active = active;
    last_stats_.bg_unpublished = unpublished;
    last_stats_.bg_decodes_total = decodes_total;
    last_stats_.bg_duplicate_decodes = bg_duplicate_decodes_;
    last_stats_.cache_keys = cache_.size();
    return done.size();
}

std::optional<FigureLayer::Key> FigureLayer::canonical_key(std::uint32_t kind, FigureAction action,
                                                           std::uint8_t colour,
                                                           std::uint8_t lift_mode,
                                                           bool* collapsed_neutral) {
    if (kind == 0u || kind > 0xFFFEu || !header_) {
        return std::nullopt;
    }
    const std::uint8_t col_in = static_cast<std::uint8_t>(colour % kExtPlayerPalette.size());
    if (kind == sim::kGolondrinaKind) {
        return Key{kind, action == FigureAction::Walk ? 4u << 2u : 0u, col_in};
    }
    const std::uint64_t memo_k = (static_cast<std::uint64_t>(kind) << 16u) |
                                 (static_cast<std::uint64_t>(static_cast<std::uint8_t>(action))
                                  << 10u) |
                                 (static_cast<std::uint64_t>(lift_mode & 3u) << 8u) | col_in;
    if (const auto it = key_memo_.find(memo_k); it != key_memo_.end()) {
        if (collapsed_neutral != nullptr) {
            *collapsed_neutral = it->second.second;
        }
        return it->second.first;
    }
    const formats::figuren::Entry* entry = header_->entry(kind);
    if (entry == nullptr) {
        key_memo_.emplace(memo_k, std::pair{std::optional<Key>{}, false});
        return std::nullopt;
    }
    const formats::figuren::GfxSet* set = pick_gfx_set(*entry, action);
    if (set == nullptr || set->frame_sets.empty() || set->frame_sets.front().frames.empty()) {
        key_memo_.emplace(memo_k, std::pair{std::optional<Key>{}, false});
        return std::nullopt;
    }
    const bool coloured = assets::figure::player_coloured(*entry);
    const std::uint8_t canon_col = coloured ? col_in : kNeutralColour;
    const std::uint32_t act_tag =
        (static_cast<std::uint32_t>(gfx_action_code(*set)) << 2u) | (lift_mode & 3u);
    const Key out{kind, act_tag, canon_col};
    const bool deduped = !coloured && col_in != 0u;
    key_memo_.emplace(memo_k, std::pair{std::optional<Key>{out}, deduped});
    if (collapsed_neutral != nullptr) {
        *collapsed_neutral = deduped;
    }
    return out;
}

bool FigureLayer::enqueue_key(const Key& key, DecodePriority prio) {
    if (cache_.contains(key) || failed_.contains(key)) {
        return false;
    }
    ensure_workers_started();
    if (const auto it = in_flight_.find(key); it != in_flight_.end()) {
        if (static_cast<std::uint8_t>(prio) < static_cast<std::uint8_t>(it->second)) {
            it->second = prio;
            bool pushed = false;
            {
                const std::lock_guard lock(bg_mutex_);
                if (!bg_claimed_.contains(key) && !bg_completed_.contains(key)) {
                    const std::uint64_t g = bg_next_gen_++;
                    bg_req_gen_[key] = g;
                    bg_queues_[static_cast<std::size_t>(prio)].push_back(BgJob{key, g});
                    pushed = true;
                }
            }
            if (pushed) {
                bg_wake_.notify_one();
            }
        }
        return false;
    }
    in_flight_.emplace(key, prio);
    bool pushed = false;
    {
        const std::lock_guard lock(bg_mutex_);
        if (!bg_claimed_.contains(key) && !bg_completed_.contains(key)) {
            const std::uint64_t g = bg_next_gen_++;
            bg_req_gen_[key] = g;
            bg_queues_[static_cast<std::size_t>(prio)].push_back(BgJob{key, g});
            pushed = true;
        }
    }
    if (pushed) {
        bg_wake_.notify_one();
    }
    return true;
}

void FigureLayer::prewarm(const std::vector<LiveFigureSnapshot>& figs, double budget_ms) {
    drain_completed(async_only_ ? 64u : 0u);
    if (figs.empty() || !ensure_header_loaded(!async_only_)) {
        return;
    }
    const auto start = std::chrono::steady_clock::now();
    // A slice of the list per call: once all is cached, a pass is only O(1) memo/cache lookups.
    const std::size_t n = std::min<std::size_t>(figs.size(), 256u);
    for (std::size_t k = 0; k < n; ++k) {
        const auto& f = figs[prewarm_at_++ % figs.size()];
        if (const auto key = canonical_key(f.kind, f.action, f.colour, 0u)) {
            enqueue_key(*key, DecodePriority::World);
        }
        if (f.kind == 220u) {
            const FigureAction pact =
                (f.action == FigureAction::Idle) ? FigureAction::Idle : FigureAction::Walk;
            if (const auto pkey = canonical_key(221u, pact, f.colour, 0u)) {
                enqueue_key(*pkey, DecodePriority::World);
            }
        }
        if (std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
                .count() >= budget_ms) {
            break;
        }
    }
    prewarm_at_ %= figs.size();
    const std::lock_guard lock(bg_mutex_);
    last_stats_.queue_depth = bg_queues_[0].size() + bg_queues_[1].size() + bg_queues_[2].size();
    last_stats_.cache_keys = cache_.size();
}

bool FigureLayer::discover_world(const sim::World& world, std::size_t max_slots, bool full_scan) {
    drain_completed(async_only_ ? 64u : 0u);
    if (!ensure_header_loaded(!async_only_)) {
        return false;
    }
    const auto& slots = world.figures().list.slots;
    const auto& active = world.figures().non_wildlife_slots;
    const auto& players = world.players();
    auto colour_of = [&](sim::PlayerId owner) -> std::uint8_t {
        if (const auto* pl = players.find(owner); pl != nullptr) {
            const std::uint32_t col =
                pl->default_colour != sim::kNoColour ? pl->default_colour : pl->colour_slot;
            return static_cast<std::uint8_t>(col % kExtPlayerPalette.size());
        }
        return static_cast<std::uint8_t>(owner.v % kExtPlayerPalette.size());
    };
    // Wildlife species are warmed once per climate below; scan only active gameplay figures here.
    if (!active.empty()) {
        const std::size_t count =
            full_scan ? active.size()
                      : std::min<std::size_t>(active.size(), std::max<std::size_t>(1u, max_slots));
        const std::size_t start = full_scan ? 0u : (discover_cursor_ % active.size());
        for (std::size_t i = 0; i < count; ++i) {
            const sim::Slot sidx = active[(start + i) % active.size()];
            if (sidx >= slots.size() || !slots[sidx].has_value()) {
                continue;
            }
            const sim::Figure& f = *slots[sidx];
            const auto act = figure_visible_action(f);
            if (!act.has_value()) {
                continue;
            }
            const std::uint8_t col = colour_of(f.owner);
            if (const auto key = canonical_key(f.kind, *act, col, 0u)) {
                enqueue_key(*key, DecodePriority::World);
            }
            // Queue paired Walk/Idle pose for ships & mobile workers so action changes don't miss.
            const FigureAction alt =
                (*act == FigureAction::Walk) ? FigureAction::Idle : FigureAction::Walk;
            if (const auto akey = canonical_key(f.kind, alt, col, 0u)) {
                enqueue_key(*akey, DecodePriority::World);
            }
            if (f.kind == 220u) {
                for (const FigureAction pa : {FigureAction::Walk, FigureAction::Idle}) {
                    if (const auto pkey = canonical_key(221u, pa, col, 0u)) {
                        enqueue_key(*pkey, DecodePriority::World);
                    }
                }
            }
        }
        if (!full_scan) {
            discover_cursor_ = (start + count) % active.size();
        }
    }
    if (full_scan) {
        // Also warm neutral ambient bird/marine/wildlife species present on the world's climates.
        std::array<bool, 8> climates{};
        for (const auto& isl : world.islands()) {
            if (isl.has_value()) {
                climates[isl->climate & 7u] = true;
            }
        }
        for (std::uint8_t cl = 0; cl < 8u; ++cl) {
            if (!climates[cl]) {
                continue;
            }
            for (std::uint32_t slot = 0; slot < 3u; ++slot) {
                if (const auto k = canonical_key(bird_kind_for_climate(cl, slot),
                                                 FigureAction::Walk, 0u, 1u)) {
                    enqueue_key(*k, DecodePriority::World);
                }
                if (const auto k = canonical_key(marine_kind_for_climate(cl, slot),
                                                 FigureAction::Walk, 0u, 0u)) {
                    enqueue_key(*k, DecodePriority::World);
                }
            }
            const auto sp = ambient_wildlife_species(cl);
            for (const std::uint32_t wk : sp) {
                for (const FigureAction wa : {FigureAction::Walk, FigureAction::Idle}) {
                    if (const auto k = canonical_key(wk, wa, 0u, 0u)) {
                        enqueue_key(*k, DecodePriority::World);
                    }
                }
            }
        }
    }
    const std::lock_guard lock(bg_mutex_);
    last_stats_.queue_depth = bg_queues_[0].size() + bg_queues_[1].size() + bg_queues_[2].size();
    last_stats_.cache_keys = cache_.size();
    return true;
}

void FigureLayer::prewarm_region(const sim::World& world, const std::array<double, 4>& world_box) {
    if (!ensure_header_loaded(!async_only_)) {
        return;
    }
    const auto& players = world.players();
    const auto& reg = world.figures();
    const std::int32_t cx0 =
        sim::figure_cell_of(static_cast<std::int32_t>(std::floor(world_box[0])) * 256);
    const std::int32_t cy0 =
        sim::figure_cell_of(static_cast<std::int32_t>(std::floor(world_box[1])) * 256);
    const std::int32_t cx1 =
        sim::figure_cell_of(static_cast<std::int32_t>(std::ceil(world_box[2])) * 256 + 255);
    const std::int32_t cy1 =
        sim::figure_cell_of(static_cast<std::int32_t>(std::ceil(world_box[3])) * 256 + 255);
    for (std::int32_t cy = cy0; cy <= cy1; ++cy) {
        for (std::int32_t cx = cx0; cx <= cx1; ++cx) {
            const auto cit = reg.figure_cells.find({cy, cx});
            if (cit == reg.figure_cells.end()) {
                continue;
            }
            for (const sim::FigureId fid : cit->second) {
                const sim::Figure* fp = sim::find_figure(reg, fid);
                if (fp == nullptr) {
                    continue;
                }
                const sim::Figure& f = *fp;
                const double tx = static_cast<double>(f.pos.x) / 256.0;
                const double ty = static_cast<double>(f.pos.y) / 256.0;
                if (tx < world_box[0] || ty < world_box[1] || tx > world_box[2] ||
                    ty > world_box[3]) {
                    continue;
                }
                const auto act = figure_visible_action(f);
                if (!act.has_value()) {
                    continue;
                }
                std::uint8_t col = static_cast<std::uint8_t>(f.owner.v % kExtPlayerPalette.size());
                if (const auto* pl = players.find(f.owner); pl != nullptr) {
                    const std::uint32_t c = pl->default_colour != sim::kNoColour
                                                ? pl->default_colour
                                                : pl->colour_slot;
                    col = static_cast<std::uint8_t>(c % kExtPlayerPalette.size());
                }
                if (const auto key = canonical_key(f.kind, *act, col, 0u)) {
                    enqueue_key(*key, DecodePriority::Predicted);
                }
                if (f.kind == 220u) {
                    const FigureAction pact =
                        (*act == FigureAction::Idle) ? FigureAction::Idle : FigureAction::Walk;
                    if (const auto pkey = canonical_key(221u, pact, col, 0u)) {
                        enqueue_key(*pkey, DecodePriority::Predicted);
                    }
                }
            }
        }
    }
}

void FigureLayer::load_missing(const std::vector<LiveFigureSnapshot>& figs) {
    // Always publish ready background results BEFORE checking for misses (Option A).
    drain_completed(async_only_ ? 64u : 0u);
    if (!ensure_header_loaded(!async_only_)) {
        return;
    }
    std::set<Key> want;
    for (const auto& f : figs) {
        if (const auto key = canonical_key(f.kind, f.action, f.colour, 0u)) {
            if (!cache_.contains(*key) && !failed_.contains(*key)) {
                want.insert(*key);
            }
        }
        if (f.kind == 220u) {
            const FigureAction pact =
                (f.action == FigureAction::Idle) ? FigureAction::Idle : FigureAction::Walk;
            if (const auto pkey = canonical_key(221u, pact, f.colour, 0u)) {
                if (!cache_.contains(*pkey) && !failed_.contains(*pkey)) {
                    want.insert(*pkey);
                }
            }
        }
    }
    if (want.empty()) {
        return;
    }
    if (async_only_) {
        // Option B: NEVER block the interactive render thread on volume reads or thread joins;
        // enqueue/promote all visible misses at Tier-1 priority on persistent background workers.
        for (const Key& key : want) {
            if (enqueue_key(key, DecodePriority::Visible)) {
                ++last_stats_.newly_queued;
            } else {
                ++last_stats_.pending;
            }
        }
        return;
    }
    // Sync path (unit tests & headless batch tools only): skip keys already decoded on background
    // workers, decode the rest in parallel when >= 4.
    std::vector<Key> keys;
    keys.reserve(want.size());
    for (const Key& key : want) {
        if (!in_flight_.contains(key)) {
            keys.push_back(key);
        }
    }
    if (keys.size() < 4u) {
        return; // ensure_loaded decodes them on the spot in sync mode
    }
    const std::size_t threads = std::min<std::size_t>(
        keys.size(), std::clamp<std::size_t>(std::thread::hardware_concurrency() / 2u, 1u, 8u));
    while (par_readers_.size() < threads) {
        par_readers_.push_back(make_figure_volume_reader(game_dir_));
    }
    std::vector<std::optional<AnimSet>> out(keys.size());
    std::vector<std::thread> pool;
    for (std::size_t t = 0; t < threads; ++t) {
        pool.emplace_back([&, t] {
            for (std::size_t i = t; i < keys.size(); i += threads) {
                out[i] = decode_anim(keys[i], par_readers_[t]);
            }
        });
    }
    for (auto& th : pool) {
        th.join();
    }
    for (std::size_t i = 0; i < keys.size(); ++i) {
        ++last_stats_.sync_decodes;
        if (out[i]) {
            auto [it, ins] = cache_.emplace(keys[i], std::move(*out[i]));
            if (ins) {
                const auto [kind, act_tag, col] = keys[i];
                pose_fallback_.try_emplace(
                    PoseFallbackKey{kind, static_cast<std::uint8_t>(act_tag & 3u), col},
                    &it->second);
            }
        } else {
            failed_.insert(keys[i]);
        }
    }
}

const FigureLayer::AnimSet* FigureLayer::ensure_loaded(std::uint32_t kind, FigureAction action,
                                                       std::uint8_t colour,
                                                       std::uint8_t lift_mode,
                                                       bool* out_used_fallback,
                                                       bool* out_invalid_art) {
    if (out_used_fallback != nullptr) {
        *out_used_fallback = false;
    }
    if (out_invalid_art != nullptr) {
        *out_invalid_art = false;
    }
    if (kind == 0u || kind > 0xFFFEu) {
        if (out_invalid_art != nullptr) {
            *out_invalid_art = true;
        }
        return nullptr;
    }
    if (!ensure_header_loaded(!async_only_)) {
        return nullptr;
    }
    bool deduped = false;
    const auto ckey = canonical_key(kind, action, colour, lift_mode, &deduped);
    if (!ckey) {
        if (out_invalid_art != nullptr) {
            *out_invalid_art = true;
        }
        return nullptr;
    }
    if (deduped) {
        ++last_stats_.neutral_dedups;
    }
    if (auto it = cache_.find(*ckey); it != cache_.end()) {
        ++last_stats_.hits;
        return &it->second;
    }
    if (failed_.count(*ckey) != 0) {
        if (out_invalid_art != nullptr) {
            *out_invalid_art = true;
        }
        return nullptr;
    }
    ++last_stats_.misses;
    if (async_only_) {
        if (enqueue_key(*ckey, DecodePriority::Visible)) {
            ++last_stats_.newly_queued;
        } else {
            ++last_stats_.pending;
        }
        // Hold any already-cached valid pose of the same figure kind & player colour while the
        // exact action finishes decoding off-thread (never hide an entity or alter its colour).
        const auto [k_id, act_tag, col] = *ckey;
        if (const auto pit = pose_fallback_.find(
                PoseFallbackKey{k_id, static_cast<std::uint8_t>(act_tag & 3u), col});
            pit != pose_fallback_.end()) {
            ++last_stats_.fallback_hits;
            if (out_used_fallback != nullptr) {
                *out_used_fallback = true;
            }
            return pit->second;
        }
        return nullptr;
    }
    ++last_stats_.sync_decodes;
    auto anim = decode_anim(*ckey, vol_reader_);
    if (!anim) {
        failed_.insert(*ckey);
        if (out_invalid_art != nullptr) {
            *out_invalid_art = true;
        }
        return nullptr;
    }
    auto [it, ok] = cache_.emplace(*ckey, std::move(*anim));
    if (ok) {
        const auto [k_id, act_tag, col] = *ckey;
        pose_fallback_.try_emplace(
            PoseFallbackKey{k_id, static_cast<std::uint8_t>(act_tag & 3u), col}, &it->second);
    }
    return &it->second;
}

std::optional<FrameSides> FigureLayer::frame_sides(std::uint32_t kind, std::uint8_t colour,
                                                   const Fallen::Act& act, std::uint8_t cam_rot,
                                                   bool& never) {
    bool other_pose = false;
    const AnimSet* anim = ensure_loaded(kind, act.action, colour, 0u, &other_pose, &never);
    if (anim == nullptr || other_pose) {
        return std::nullopt;
    }
    never = anim->facings != 8u;
    if (never) {
        return std::nullopt;
    }
    const std::size_t step =
        static_cast<std::uint32_t>(act.ms / anim->frame_ms) % anim->frames_per_facing;
    const auto frame = [&](std::size_t side) -> const render::UnitSprite& {
        return anim->frames[side * anim->frames_per_facing + step];
    };
    const auto picture = [](const render::UnitFrameSlots& from,
                            std::size_t group) -> ragdoll::Picture {
        if (group >= from.size() || !from[group]) {
            return {};
        }
        const render::UnitFrame& f = *from[group];
        return {f.image, f.frame.anchor_x, f.frame.anchor_y};
    };
    FrameSides out;
    for (std::size_t g = 0; g < render::kGroups; ++g) {
        for (std::size_t side = 0; side < 8u; ++side) {
            out.sides[g][side] = picture(frame(side).frames, g);
        }
        out.shadow[g] = picture(frame(world_to_view_dir16(act.dir16, cam_rot) / 2u).shadows, g);
    }
    return out;
}

std::optional<ragdoll::ShipArt> FigureLayer::ship_sides(std::uint32_t kind, std::uint8_t colour,
                                                        bool& never) {
    ragdoll::ShipArt out;
    for (std::size_t act = 0; act < out.size(); ++act) {
        bool other_pose = false;
        const AnimSet* anim = ensure_loaded(
            kind, act == 0 ? FigureAction::Idle : FigureAction::Walk, colour, 0u, &other_pose, &never);
        if (never || anim == nullptr || other_pose) {
            return std::nullopt;
        }
        never = anim->facings != 16u;
        if (never) {
            return std::nullopt;
        }
        for (std::size_t side = 0; side < 16u; ++side) {
            const auto& frames = anim->frames[side * anim->frames_per_facing].frames;
            for (std::size_t g = 0; g < std::min(frames.size(), render::kGroups); ++g) {
                if (const auto& f = frames[g]) {
                    out[act][g][side] = {f->image, f->frame.anchor_x, f->frame.anchor_y};
                }
            }
        }
    }
    return out;
}

const render::UnitSprite& FigureLayer::min_proxy_sprite(bool is_ship, std::uint8_t colour) {
    const std::size_t col_idx = static_cast<std::size_t>(colour) % kExtPlayerPalette.size();
    const std::size_t slot = (is_ship ? 12u : 0u) + col_idx;
    if (min_proxies_[slot]) {
        return *min_proxies_[slot];
    }
    const auto rgb = kExtPlayerPalette[col_idx];
    const std::uint32_t colour_id =
        (std::uint32_t{rgb[0]} << 16u) | (std::uint32_t{rgb[1]} << 8u) | rgb[2];
    render::UnitSprite sp;
    sp.frames.resize(render::kGroups);
    // Compact player-coloured silhouettes across zoom groups 0, 1, 2 (ship vs land unit) so
    // critical interactive units are immediately visible, owner-coloured, and clickable on
    // Frame 1 even while full multi-facing animation frames decode asynchronously.
    static constexpr std::array<std::pair<std::uint32_t, std::uint32_t>, 3> kShipDims = {
        {{36u, 28u}, {18u, 14u}, {10u, 8u}}};
    static constexpr std::array<std::pair<std::uint32_t, std::uint32_t>, 3> kLandDims = {
        {{16u, 26u}, {10u, 16u}, {6u, 10u}}};
    const auto& dims = is_ship ? kShipDims : kLandDims;
    for (std::uint32_t g = 0; g < render::kGroups; ++g) {
        const std::uint32_t w = dims[g].first;
        const std::uint32_t h = dims[g].second;
        auto img = std::make_shared<render::Rgba>();
        img->width = static_cast<std::uint16_t>(w);
        img->height = static_cast<std::uint16_t>(h);
        img->pixels.assign(std::size_t{w} * h * 4u, 0u);
        auto set_px = [&](std::uint32_t px, std::uint32_t py, std::uint8_t r, std::uint8_t gr,
                          std::uint8_t b, std::uint8_t a) {
            if (px >= w || py >= h) {
                return;
            }
            const std::size_t i = (std::size_t{py} * w + px) * 4u;
            img->pixels[i + 0] = r;
            img->pixels[i + 1] = gr;
            img->pixels[i + 2] = b;
            img->pixels[i + 3] = a;
        };
        if (is_ship) {
            // Hull bottom + player-coloured sail pennant on top.
            const std::uint32_t sail_h = std::max<std::uint32_t>(2u, h * 2u / 3u);
            for (std::uint32_t y = 0; y < h; ++y) {
                for (std::uint32_t x = 0; x < w; ++x) {
                    if (y < sail_h) {
                        const std::uint32_t inset = (w / 5u);
                        if (x >= inset && x + inset < w) {
                            const bool edge = (x == inset || x + inset + 1u == w || y == 0 ||
                                               y + 1u == sail_h);
                            set_px(x, y, edge ? 30u : rgb[0], edge ? 24u : rgb[1],
                                   edge ? 18u : rgb[2], 245u);
                        }
                    } else {
                        const std::uint32_t taper = (y - sail_h);
                        if (x >= taper && x + taper < w) {
                            const bool edge = (x == taper || x + taper + 1u == w || y + 1u == h);
                            set_px(x, y, edge ? 40u : 112u, edge ? 28u : 78u, edge ? 18u : 46u,
                                   250u);
                        }
                    }
                }
            }
        } else {
            // Compact upright player-coloured figure token with dark outline.
            const std::uint32_t head_h = std::max<std::uint32_t>(2u, h / 4u);
            for (std::uint32_t y = 0; y < h; ++y) {
                const std::uint32_t inset = (y < head_h) ? (w / 4u) : (w / 6u);
                for (std::uint32_t x = inset; x + inset < w; ++x) {
                    const bool edge =
                        (x == inset || x + inset + 1u == w || y == 0 || y + 1u == h);
                    if (y < head_h) {
                        set_px(x, y, edge ? 42u : 228u, edge ? 30u : 196u, edge ? 24u : 162u, 250u);
                    } else {
                        set_px(x, y, edge ? 24u : rgb[0], edge ? 24u : rgb[1], edge ? 24u : rgb[2],
                               250u);
                    }
                }
            }
        }
        formats::figuren::Frame fh{};
        fh.width = static_cast<std::uint16_t>(w);
        fh.height = static_cast<std::uint16_t>(h);
        fh.anchor_x = static_cast<std::int16_t>(w / 2u);
        fh.anchor_y = static_cast<std::int16_t>(is_ship ? (h * 3u / 4u) : h);
        sp.frames[g] = render::UnitFrame{
            fh, std::move(img),
            render::UnitFrameId{true, is_ship ? 0xFFFAu : 0xFFF9u, g, colour_id}};
    }
    min_proxies_[slot] = std::move(sp);
    return *min_proxies_[slot];
}

std::optional<FigureLayer::AnimSet>
FigureLayer::decode_anim(const Key& key, const assets::unit::VolumeReader& read) const {
    const auto [kind, act_tag, col_key] = key;
    const std::uint16_t want_code = static_cast<std::uint16_t>(act_tag >> 2u);
    const std::uint8_t lift_mode = static_cast<std::uint8_t>(act_tag & 3u);
    if (kind == sim::kGolondrinaKind) {
        AnimSet anim;
        anim.facings = 16;
        anim.frames = golondrina_facings(want_code == 4u,
                                         kExtPlayerPalette[col_key % kExtPlayerPalette.size()]);
        return anim;
    }
    if (kind == 0u || kind > 0xFFFEu || !header_) {
        return std::nullopt;
    }
    const formats::figuren::Entry* entry = header_->entry(kind);
    if (entry == nullptr) {
        return std::nullopt;
    }
    const formats::figuren::GfxSet* set = find_gfx_set_by_code(*entry, want_code);
    if (set == nullptr || set->frame_sets.empty() || set->frame_sets.front().frames.empty()) {
        return std::nullopt;
    }

    const std::size_t total_frames = set->frame_sets.front().frames.size();
    const auto [raw_fpf, raw_ms] = read_anim_meta(*set, total_frames);
    const std::uint32_t facings =
        std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(total_frames / raw_fpf));
    // Sample every 2nd animation frame for 16-frame cycles -> 8 crisp frames per facing at half VRAM.
    const std::uint32_t stride = raw_fpf > 8u ? 2u : 1u;
    const std::uint32_t sampled_fpf = std::max<std::uint32_t>(1u, raw_fpf / stride);
    const std::uint32_t effective_ms = std::max<std::uint32_t>(55u, raw_ms * stride);

    const auto& palette = kExtPlayerPalette;
    const std::optional<assets::figure::Rgb> player_rgb =
        (col_key != kNeutralColour) ? std::optional(palette[col_key % palette.size()])
                                    : std::nullopt;
    const std::uint32_t colour_id =
        player_rgb ? (std::uint32_t{(*player_rgb)[0]} << 16u |
                      std::uint32_t{(*player_rgb)[1]} << 8u | (*player_rgb)[2])
                   : render::UnitFrameId::kNoColour;
    const std::uint32_t action_tag =
        (static_cast<std::uint32_t>(gfx_action_code(*set)) << 16u) |
        (static_cast<std::uint32_t>(lift_mode) << 14u);

    auto decode_group_frame = [&](const std::vector<formats::figuren::FrameSet>& sets,
                                  std::uint32_t g, std::size_t raw_idx,
                                  bool shadow) -> std::optional<render::UnitFrame> {
        const auto fs = std::find_if(sets.begin(), sets.end(),
                                     [g](const formats::figuren::FrameSet& s) {
                                         return s.group == g;
                                     });
        if (fs == sets.end() || fs->frames.empty()) {
            return std::nullopt;
        }
        const std::size_t k = raw_idx % fs->frames.size();
        formats::figuren::Frame fh = fs->frames[k];
        if (fh.length == 0) {
            return std::nullopt;
        }
        auto data = read(g, fh.offset, fh.length);
        if (!data) {
            return std::nullopt;
        }
        auto img = assets::figure::decode(*entry, fh, *data, shadow ? std::nullopt : player_rgb);
        if (!img) {
            return std::nullopt;
        }
        // Soaring birds (mode 1): lift bird high above ground/trees.
        if (lift_mode != 0u && !shadow) {
            static constexpr std::array<std::int16_t, 3> kSoarLift = {76, 38, 19};
            fh.anchor_y =
                static_cast<std::int16_t>(fh.anchor_y + kSoarLift[std::min<std::size_t>(g, 2)]);
        }
        const std::uint32_t frame_key =
            (shadow ? (1u << 29u) : 0u) | ((g & 3u) << 26u) | action_tag |
            (static_cast<std::uint32_t>(k) & 0x7FFFu);
        return render::UnitFrame{
            fh, std::make_shared<const render::Rgba>(std::move(img).value()),
            render::UnitFrameId{true, kind, frame_key,
                                shadow ? render::UnitFrameId::kNoColour : colour_id}};
    };

    const std::size_t total_slots = static_cast<std::size_t>(facings) * sampled_fpf;
    // C1 shadow sharing: player-coloured entries share identical shadow frames across all 12 seats.
    SharedShadows shared_shadows;
    if (set->shadow) {
        const ShadowKey sk{kind, gfx_action_code(*set)};
        {
            const std::lock_guard lock(shadow_mutex_);
            if (const auto it = shadow_cache_.find(sk); it != shadow_cache_.end()) {
                shared_shadows = it->second;
            }
        }
        if (!shared_shadows) {
            auto built = std::make_shared<std::vector<render::UnitFrameSlots>>(total_slots);
            for (std::uint32_t d = 0; d < facings; ++d) {
                for (std::uint32_t s = 0; s < sampled_fpf; ++s) {
                    const std::size_t raw_idx = static_cast<std::size_t>(d) * raw_fpf + s * stride;
                    auto& dst = (*built)[static_cast<std::size_t>(d) * sampled_fpf + s];
                    dst.resize(render::kGroups);
                    for (std::uint32_t g = 0; g < render::kGroups; ++g) {
                        dst[g] = decode_group_frame(set->shadow->frame_sets, g, raw_idx, true);
                    }
                }
            }
            const std::lock_guard lock(shadow_mutex_);
            auto [it, ins] = shadow_cache_.try_emplace(sk, std::move(built));
            (void)ins;
            shared_shadows = it->second;
        }
    }

    AnimSet anim;
    anim.facings = facings;
    anim.frames_per_facing = sampled_fpf;
    anim.frame_ms = effective_ms;
    anim.frames.resize(total_slots);
    for (std::uint32_t d = 0; d < facings; ++d) {
        for (std::uint32_t s = 0; s < sampled_fpf; ++s) {
            const std::size_t slot_idx = static_cast<std::size_t>(d) * sampled_fpf + s;
            const std::size_t raw_idx = static_cast<std::size_t>(d) * raw_fpf + s * stride;
            render::UnitSprite sp;
            sp.frames.resize(render::kGroups);
            if (shared_shadows && slot_idx < shared_shadows->size()) {
                sp.shadows = (*shared_shadows)[slot_idx];
            } else {
                sp.shadows.resize(render::kGroups);
            }
            for (std::uint32_t g = 0; g < render::kGroups; ++g) {
                sp.frames[g] = decode_group_frame(set->frame_sets, g, raw_idx, false);
            }
            // Cross-group scale sanity guard: if a Figure asset stores an anomalous unscaled
            // bitmap in group 1/2 (>1.35x expected ratio vs group 0), downsample it cleanly so no
            // figure ever pops at 2x-3x giant scale at medium/far zoom.
            if (sp.frames[0] && sp.frames[0]->image && sp.frames[0]->frame.height >= 12u) {
                const int h0 = static_cast<int>(sp.frames[0]->frame.height);
                for (std::uint32_t g = 1u; g < render::kGroups; ++g) {
                    if (!sp.frames[g] || !sp.frames[g]->image) {
                        continue;
                    }
                    const double ratio = static_cast<double>(render::kTile[g].h) /
                                         static_cast<double>(render::kTile[0].h);
                    const int hg = static_cast<int>(sp.frames[g]->frame.height);
                    if (hg > static_cast<int>(std::lround(h0 * ratio * 1.35)) && hg > 8) {
                        const auto& src = *sp.frames[g]->image;
                        const double scale = (h0 * ratio) / static_cast<double>(hg);
                        const int nw = std::max(1, static_cast<int>(std::lround(src.width * scale)));
                        const int nh = std::max(1, static_cast<int>(std::lround(src.height * scale)));
                        auto dst = std::make_shared<render::Rgba>();
                        dst->width = static_cast<std::uint16_t>(nw);
                        dst->height = static_cast<std::uint16_t>(nh);
                        dst->pixels.assign(
                            static_cast<std::size_t>(nw) * static_cast<std::size_t>(nh) * 4u, 0u);
                        for (int y = 0; y < nh; ++y) {
                            const int sy = std::min(static_cast<int>(src.height) - 1,
                                                    (y * static_cast<int>(src.height)) / nh);
                            for (int x = 0; x < nw; ++x) {
                                const int sx = std::min(static_cast<int>(src.width) - 1,
                                                        (x * static_cast<int>(src.width)) / nw);
                                const std::size_t si =
                                    (static_cast<std::size_t>(sy) * src.width +
                                     static_cast<std::size_t>(sx)) *
                                    4u;
                                const std::size_t di =
                                    (static_cast<std::size_t>(y) * static_cast<std::size_t>(nw) +
                                     static_cast<std::size_t>(x)) *
                                    4u;
                                std::copy_n(&src.pixels[si], 4, &dst->pixels[di]);
                            }
                        }
                        sp.frames[g]->frame.width = dst->width;
                        sp.frames[g]->frame.height = dst->height;
                        sp.frames[g]->frame.anchor_x = static_cast<std::int16_t>(
                            std::lround(sp.frames[g]->frame.anchor_x * scale));
                        sp.frames[g]->frame.anchor_y = static_cast<std::int16_t>(
                            std::lround(sp.frames[g]->frame.anchor_y * scale));
                        sp.frames[g]->image = std::move(dst);
                    }
                }
            }
            anim.frames[slot_idx] = std::move(sp);
        }
    }
    // Fill any sparse/empty frame slots from nearest populated facing so turning/animating never flickers out.
    for (std::uint32_t g = 0; g < render::kGroups; ++g) {
        const render::UnitFrame* fallback = nullptr;
        for (const auto& sp : anim.frames) {
            if (g < sp.frames.size() && sp.frames[g].has_value()) {
                fallback = &*sp.frames[g];
                break;
            }
        }
        if (fallback != nullptr) {
            for (auto& sp : anim.frames) {
                if (g < sp.frames.size() && !sp.frames[g].has_value()) {
                    sp.frames[g] = *fallback;
                }
            }
        }
    }
    return anim;
}

render::UnitSprite FigureLayer::make_hp_bar_sprite(float x, float y, float frac,
                                                   std::optional<float> ground_z, bool land_unit) {
    ensure_rings();
    const std::uint32_t bucket =
        (frac > 0.0f)
            ? static_cast<std::uint32_t>(std::clamp(std::lround(frac * 20.0f), 1l, 20l))
            : 0u;
    render::UnitSprite bar = land_unit ? land_hp_bars_[bucket] : hp_bars_[bucket];
    bar.x = x;
    bar.y = y;
    bar.z = ground_z;
    bar.decorative = true;
    return bar;
}

const render::UnitSprite& FigureLayer::ship_flag_sprite(std::uint8_t colour, bool is_pirate,
                                                        bool is_free_trader, std::uint32_t phase) {
    const std::uint32_t ph = phase & 3u;
    const std::uint32_t style = is_pirate ? 2u : (is_free_trader ? 1u : 0u);
    const std::uint32_t col_idx =
        static_cast<std::uint32_t>(colour) %
        static_cast<std::uint32_t>(kExtPlayerPalette.size());
    const std::uint32_t key = (style << 12u) | (col_idx << 4u) | ph;
    if (const auto it = ship_flags_.find(key); it != ship_flags_.end()) {
        return it->second;
    }
    const auto base_rgb = is_pirate
                              ? std::array<std::uint8_t, 3>{28u, 26u, 30u}
                              : (is_free_trader ? std::array<std::uint8_t, 3>{184u, 34u, 38u}
                                                : kExtPlayerPalette[col_idx]);
    const std::array<std::uint8_t, 3> cross_rgb =
        is_pirate ? std::array<std::uint8_t, 3>{238u, 234u, 224u}
                  : (is_free_trader ? std::array<std::uint8_t, 3>{246u, 208u, 76u}
                                    : std::array<std::uint8_t, 3>{246u, 246u, 248u});
    const std::array<std::uint8_t, 3> trim_rgb =
        is_pirate ? std::array<std::uint8_t, 3>{206u, 200u, 186u}
                  : std::array<std::uint8_t, 3>{238u, 204u, 82u};
    render::UnitSprite sp;
    constexpr double kTwoPi = 6.283185307179586;
    const double wave_ph = static_cast<double>(ph) * (kTwoPi / 4.0);
    for (std::size_t g = 0; g < render::kGroups; ++g) {
        const int w = (g == 0) ? 24 : (g == 1 ? 14 : 9);
        const int h = (g == 0) ? 14 : (g == 1 ? 9 : 6);
        auto img = std::make_shared<render::Rgba>();
        img->width = static_cast<std::uint16_t>(w);
        img->height = static_cast<std::uint16_t>(h);
        img->pixels.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u, 0u);
        auto put = [&](int px, int py, std::uint8_t r, std::uint8_t gr, std::uint8_t b,
                       std::uint8_t a) {
            if (px < 0 || py < 0 || px >= w || py >= h) {
                return;
            }
            const std::size_t off =
                (static_cast<std::size_t>(py) * static_cast<std::size_t>(w) +
                 static_cast<std::size_t>(px)) *
                4u;
            img->pixels[off + 0] = r;
            img->pixels[off + 1] = gr;
            img->pixels[off + 2] = b;
            img->pixels[off + 3] = a;
        };
        const double mid_y = static_cast<double>(h - 1) * 0.48;
        for (int px = 0; px < w; ++px) {
            const double u = static_cast<double>(px) / std::max(1, w - 1);
            // Wooden mast extension + gold finial seamlessly seated onto the ship's real mast tip
            if (px == 0) {
                for (int py = 1; py < h; ++py) {
                    put(px, py, 96u, 68u, 38u, 255u);
                }
                put(px, 0, 232u, 198u, 88u, 255u);
                continue;
            }
            // Rectangular waving heraldic player flag matching the authentic Anno 1503 Kontor
            // flag (Nordic cross in white + golden accent on player's exact banner colour).
            const double wave = std::sin(u * 4.8 - wave_ph) * (g == 0 ? 1.25 : 0.70) * u;
            const double half_h =
                std::max(1.2, (static_cast<double>(h) * 0.40) * (1.0 - 0.10 * u));
            const double shade = 0.88 + 0.15 * std::cos(u * 4.8 - wave_ph);
            const int y0 = std::max(0, static_cast<int>(std::floor(mid_y + wave - half_h)));
            const int y1 = std::min(h - 1, static_cast<int>(std::ceil(mid_y + wave + half_h)));
            for (int py = y0; py <= y1; ++py) {
                const bool edge = (py == y0 || py == y1 || px == w - 1);
                const double dy = std::abs(static_cast<double>(py) - (mid_y + wave));
                const double v_cross_u = 0.34;
                const bool h_bar = dy <= (g == 0 ? 1.55 : (g == 1 ? 0.95 : 0.65));
                const bool v_bar = std::abs(u - v_cross_u) <= (g == 0 ? 0.085 : 0.11);
                const bool h_trim = dy <= (g == 0 ? 0.55 : 0.35);
                const bool v_trim = std::abs(u - v_cross_u) <= (g == 0 ? 0.032 : 0.045);
                std::array<std::uint8_t, 3> c = base_rgb;
                if (is_pirate) {
                    const bool skull =
                        (u > 0.24 && u < 0.58 && dy <= (g == 0 ? 2.2 : 1.1));
                    if (skull) c = cross_rgb;
                } else if (h_trim || v_trim) {
                    c = trim_rgb;
                } else if (h_bar || v_bar) {
                    c = cross_rgb;
                }
                const double s = edge ? shade * 0.62 : shade;
                put(px, py,
                    static_cast<std::uint8_t>(std::clamp(std::lround(c[0] * s), 0l, 255l)),
                    static_cast<std::uint8_t>(std::clamp(std::lround(c[1] * s), 0l, 255l)),
                    static_cast<std::uint8_t>(std::clamp(std::lround(c[2] * s), 0l, 255l)), 255u);
            }
        }
        formats::figuren::Frame frame;
        frame.width = img->width;
        frame.height = img->height;
        frame.anchor_x = 0;
        frame.anchor_y = static_cast<std::int16_t>(h);
        sp.frames.push_back(render::UnitFrame{
            frame, img,
            render::UnitFrameId{true, kShipFlagFigId, static_cast<std::uint32_t>(g), key}});
        sp.shadows.emplace_back();
    }
    auto [it, _] = ship_flags_.emplace(key, std::move(sp));
    return it->second;
}

void FigureLayer::invalidate_island(std::size_t island_idx) {
    wildlife_cache_.erase(static_cast<std::uint32_t>(island_idx));
}

void FigureLayer::clear_ambient_cache() {
    wildlife_cache_.clear();
    last_wildlife_world_ = nullptr;
    last_ambient_ms_ = 0;
    published_.clear();
    published_by_id_.clear();
    publish_rev_ = 0;
    fallback_first_ms_.clear();
    interp_tracks_.clear();
    ship_headings_.clear();
    ship_wakes_.clear();
    combat_vfx_.clear();
    fallen_.clear();
    sea_fight_.clear();
    burning_.clear();
    burning_ms_ = 0;
    fires_in_view_ = 0;
    jets_.clear();
    jets_ms_ = 0;
    prewarm_at_ = 0;
    discover_cursor_ = 0;
}

void FigureLayer::push_combat_vfx(std::span<const sim::CombatVfxEvent> events,
                                  std::uint64_t sim_ms) {
    if (events.empty()) {
        return;
    }
    const std::uint64_t t0 = (sim_ms > 0u) ? sim_ms : last_ambient_ms_;
    for (const auto& ev : events) {
        if (ev.victim.valid()) {
            fallen_.report(ev, t0);
            continue;
        }
        const bool at_sea = sea_fight_.report(ev);
        if (at_sea && ev.kind != sim::CombatVfxKind::TowerCannon) {
            continue;
        }
        if (combat_vfx_.size() >= 64u) {
            combat_vfx_.erase(combat_vfx_.begin());
        }
        combat_vfx_.push_back(ActiveCombatVfx{ev, t0, at_sea});
    }
}

void FigureLayer::ensure_combat_vfx_sprites() {
    if (!vfx_balls_.empty()) {
        return;
    }
    auto make_circle = [](int radius, std::uint32_t fig_id, std::uint32_t variant, std::size_t g,
                          auto shade_fn) -> render::UnitFrame {
        const int r = std::max(2, radius);
        const int sz = 2 * r + 3;
        auto img = std::make_shared<render::Rgba>();
        img->width = static_cast<std::uint16_t>(sz);
        img->height = static_cast<std::uint16_t>(sz);
        img->pixels.assign(static_cast<std::size_t>(sz) * static_cast<std::size_t>(sz) * 4, 0);
        const double cx = static_cast<double>(r + 1);
        for (int y = 0; y < sz; ++y) {
            for (int x = 0; x < sz; ++x) {
                const double nx = (x - cx) / static_cast<double>(r);
                const double ny = (y - cx) / static_cast<double>(r);
                const double d2 = nx * nx + ny * ny;
                if (d2 > 1.0) {
                    continue;
                }
                const auto rgba = shade_fn(nx, ny, std::sqrt(d2));
                if (rgba[3] == 0u) {
                    continue;
                }
                std::uint8_t* p =
                    &img->pixels[(static_cast<std::size_t>(y) * static_cast<std::size_t>(sz) +
                                  static_cast<std::size_t>(x)) *
                                 4];
                p[0] = rgba[0];
                p[1] = rgba[1];
                p[2] = rgba[2];
                p[3] = rgba[3];
            }
        }
        formats::figuren::Frame frame;
        frame.width = img->width;
        frame.height = img->height;
        frame.anchor_x = static_cast<std::int16_t>(r + 1);
        frame.anchor_y = static_cast<std::int16_t>(r + 1);
        return render::UnitFrame{
            frame, img,
            render::UnitFrameId{true, fig_id, static_cast<std::uint32_t>(g * 16u + variant), 0u}};
    };
    // 1. Iron cannonball with subtle specular highlight & hot ember edge (2 variants: ball, trail)
    for (std::uint32_t v = 0; v < 2u; ++v) {
        render::UnitSprite sp;
        for (std::size_t g = 0; g < render::kGroups; ++g) {
            const int base_r = (g == 0 ? 5 : (g == 1 ? 3 : 2));
            const int r = (v == 0u) ? base_r : std::max(2, base_r - 1);
            sp.frames.push_back(make_circle(
                r, kVfxBallFigId, v, g, [v](double nx, double ny, double d) -> std::array<std::uint8_t, 4> {
                    if (v == 0u) {
                        if (d < 0.72) {
                            const double lit = std::clamp(0.35 - 0.55 * (nx + ny), 0.0, 1.0);
                            const auto c = static_cast<std::uint8_t>(26 + lit * 95);
                            return {c, c, static_cast<std::uint8_t>(std::min(255, int{c} + 10)), 255};
                        }
                        const double a = std::clamp((1.0 - d) / 0.28, 0.0, 1.0);
                        return {255, 168, 64, static_cast<std::uint8_t>(a * 170)};
                    }
                    const double a = std::clamp((1.0 - d) * 0.55, 0.0, 1.0);
                    return {212, 208, 202, static_cast<std::uint8_t>(a * 180)};
                }));
            sp.shadows.emplace_back();
        }
        vfx_balls_.push_back(std::move(sp));
    }
    // 2. Fiery muzzle blast / hull impact flash (3 stages: core flash, starburst, ember glow)
    for (std::uint32_t v = 0; v < 3u; ++v) {
        const int vi = static_cast<int>(v);
        render::UnitSprite sp;
        for (std::size_t g = 0; g < render::kGroups; ++g) {
            const int r = (g == 0 ? (11 + vi * 3) : (g == 1 ? (7 + vi * 2) : (4 + vi)));
            sp.frames.push_back(make_circle(
                r, kVfxFlashFigId, v, g, [v](double nx, double ny, double d) -> std::array<std::uint8_t, 4> {
                    const double ang = std::atan2(ny, nx);
                    const double spike = 0.72 + 0.28 * std::cos(ang * 6.0 + static_cast<double>(v) * 1.1);
                    if (d > spike) {
                        return {0, 0, 0, 0};
                    }
                    const double t = d / spike;
                    const double fade = (v == 0u) ? 1.0 : (v == 1u ? 0.85 : 0.55);
                    if (t < 0.38) {
                        return {255, 250, 210, static_cast<std::uint8_t>(245 * fade)};
                    }
                    if (t < 0.72) {
                        return {255, 166, 48, static_cast<std::uint8_t>(225 * fade)};
                    }
                    const double edge = std::clamp((1.0 - t) / 0.28, 0.0, 1.0);
                    return {224, 72, 24, static_cast<std::uint8_t>(edge * 195 * fade)};
                }));
            sp.shadows.emplace_back();
        }
        vfx_flashes_.push_back(std::move(sp));
    }
    // 3. Expanding cannon smoke puff (4 stages, expanding & fading smoothly)
    for (std::uint32_t v = 0; v < 4u; ++v) {
        const int vi = static_cast<int>(v);
        render::UnitSprite sp;
        for (std::size_t g = 0; g < render::kGroups; ++g) {
            const int r = (g == 0 ? (9 + vi * 4) : (g == 1 ? (6 + vi * 2) : (3 + vi)));
            sp.frames.push_back(make_circle(
                r, kVfxSmokeFigId, v, g, [vi](double nx, double ny, double d) -> std::array<std::uint8_t, 4> {
                    const double billow = 0.78 + 0.22 * std::sin(nx * 5.0 + static_cast<double>(vi)) *
                                                     std::cos(ny * 5.0 - static_cast<double>(vi));
                    const double fall = std::clamp((1.0 - d) * billow, 0.0, 1.0);
                    const double fade = 1.0 - static_cast<double>(vi) * 0.22;
                    const auto lum = static_cast<std::uint8_t>(192 - vi * 14 - ny * 22);
                    return {lum, lum, static_cast<std::uint8_t>(std::min(255, int{lum} + 6)),
                            static_cast<std::uint8_t>(fall * fade * 215)};
                }));
            sp.shadows.emplace_back();
        }
        vfx_smokes_.push_back(std::move(sp));
    }
    // 4. Rising whitewater cannonball splash plume (4 stages)
    for (std::uint32_t v = 0; v < 4u; ++v) {
        const int vi = static_cast<int>(v);
        render::UnitSprite sp;
        for (std::size_t g = 0; g < render::kGroups; ++g) {
            const int w = (g == 0 ? (18 + vi * 5) : (g == 1 ? (11 + vi * 3) : (6 + vi * 2)));
            const int h = (g == 0 ? (26 - vi * 2) : (g == 1 ? (16 - vi) : 9));
            auto img = std::make_shared<render::Rgba>();
            img->width = static_cast<std::uint16_t>(w);
            img->height = static_cast<std::uint16_t>(h);
            img->pixels.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4, 0);
            const double fade = 1.0 - static_cast<double>(v) * 0.20;
            for (int y = 0; y < h; ++y) {
                const double vy = static_cast<double>(y) / std::max(1, h - 1); // 0 top .. 1 base
                const double half_w = 0.22 + 0.78 * vy * vy;
                for (int x = 0; x < w; ++x) {
                    const double nx = (2.0 * x / std::max(1, w - 1)) - 1.0;
                    const double r = std::abs(nx) / half_w;
                    if (r > 1.0) {
                        continue;
                    }
                    const double crest = (1.0 - r * r) * (0.45 + 0.55 * std::sin(vy * 3.14159));
                    const auto a = static_cast<std::uint8_t>(std::clamp(crest * fade * 235.0, 0.0, 235.0));
                    if (a < 12u) {
                        continue;
                    }
                    std::uint8_t* p =
                        &img->pixels[(static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                      static_cast<std::size_t>(x)) *
                                     4];
                    p[0] = 224u;
                    p[1] = 244u;
                    p[2] = 255u;
                    p[3] = a;
                }
            }
            formats::figuren::Frame frame;
            frame.width = img->width;
            frame.height = img->height;
            frame.anchor_x = static_cast<std::int16_t>(w / 2);
            frame.anchor_y = static_cast<std::int16_t>(h - 2);
            sp.frames.push_back(render::UnitFrame{
                frame, img,
                render::UnitFrameId{true, kVfxSplashFigId, static_cast<std::uint32_t>(g * 16u + v), 0u}});
            sp.shadows.emplace_back();
        }
        vfx_splashes_.push_back(std::move(sp));
    }
    // 5. Continuous organic building-fire flames (4 animated frames, rounded ember base + dancing tongues)
    for (std::uint32_t v = 0; v < 4u; ++v) {
        const double phase = static_cast<double>(v) * 1.5707963;
        render::UnitSprite sp;
        for (std::size_t g = 0; g < render::kGroups; ++g) {
            const int w = (g == 0 ? 38 : (g == 1 ? 24 : 14));
            const int h = (g == 0 ? 48 : (g == 1 ? 30 : 18));
            auto img = std::make_shared<render::Rgba>();
            img->width = static_cast<std::uint16_t>(w);
            img->height = static_cast<std::uint16_t>(h);
            img->pixels.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4, 0);
            for (int y = 0; y < h; ++y) {
                const double vy = static_cast<double>(y) / std::max(1, h - 1); // 0 tip .. 1 base
                // Smoothly round the bottom ember bed instead of a flat horizontal cutoff.
                const double base_round =
                    (vy > 0.72) ? std::sqrt(std::max(0.0, 1.0 - std::pow((vy - 0.72) / 0.28, 2.0)))
                                : 1.0;
                const double sway = 0.20 * (1.0 - vy) * std::sin(phase + (1.0 - vy) * 4.2);
                const double half_w =
                    std::clamp(std::pow(vy, 0.52) * 0.92 * base_round, 0.04, 0.92);
                for (int x = 0; x < w; ++x) {
                    const double nx = (2.0 * x / std::max(1, w - 1)) - 1.0 - sway;
                    const double main_r = std::abs(nx) / half_w;
                    const double l_sway = 0.14 * std::cos(phase + vy * 5.0);
                    const double r_sway = 0.14 * std::sin(phase - vy * 5.0);
                    const double lick_l =
                        std::abs(nx + 0.34 * base_round + l_sway) / std::max(0.06, half_w * 0.56);
                    const double lick_r =
                        std::abs(nx - 0.34 * base_round + r_sway) / std::max(0.06, half_w * 0.56);
                    const double d = std::min(main_r, std::min(lick_l + (1.0 - vy) * 0.35,
                                                               lick_r + (1.0 - vy) * 0.42));
                    if (d > 1.0) {
                        continue;
                    }
                    const double core = (1.0 - d) * (0.40 + 0.60 * std::sin(vy * 2.55));
                    std::uint8_t r_c = 255u, g_c = 80u, b_c = 16u;
                    if (core > 0.64) {
                        r_c = 255u;
                        g_c = 248u;
                        b_c = 175u;
                    } else if (core > 0.36) {
                        r_c = 255u;
                        g_c = 152u;
                        b_c = 28u;
                    } else {
                        r_c = 224u;
                        g_c = 46u;
                        b_c = 12u;
                    }
                    const double edge_a = std::clamp((1.0 - d * d) * (0.45 + 0.55 * base_round), 0.0, 1.0);
                    const auto a = static_cast<std::uint8_t>(std::clamp(edge_a * 242.0, 0.0, 242.0));
                    if (a < 14u) {
                        continue;
                    }
                    std::uint8_t* p =
                        &img->pixels[(static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                      static_cast<std::size_t>(x)) *
                                     4];
                    p[0] = r_c;
                    p[1] = g_c;
                    p[2] = b_c;
                    p[3] = a;
                }
            }
            formats::figuren::Frame frame;
            frame.width = img->width;
            frame.height = img->height;
            frame.anchor_x = static_cast<std::int16_t>(w / 2);
            frame.anchor_y = static_cast<std::int16_t>(h - 6);
            sp.frames.push_back(render::UnitFrame{
                frame, img,
                render::UnitFrameId{true, kVfxFireFlameFigId, static_cast<std::uint32_t>(g * 16u + v),
                                    0u}});
            sp.shadows.emplace_back();
        }
        vfx_fire_flames_.push_back(std::move(sp));
    }
    // 6. Thick billowing dark charcoal soot smoke plumes (4 expanding stages, amber fire-lit base)
    for (std::uint32_t v = 0; v < 4u; ++v) {
        const int vi = static_cast<int>(v);
        render::UnitSprite sp;
        for (std::size_t g = 0; g < render::kGroups; ++g) {
            const int r = (g == 0 ? (18 + vi * 5) : (g == 1 ? (12 + vi * 3) : (6 + vi * 2)));
            sp.frames.push_back(make_circle(
                r, kVfxFireSmokeFigId, v, g, [vi](double nx, double ny, double d) -> std::array<std::uint8_t, 4> {
                    // Multi-lobed turbulent cloud boundary so soot plumes read as dense billowing smoke.
                    const double l1 = std::hypot(nx + 0.22, ny + 0.12) * 1.15;
                    const double l2 = std::hypot(nx - 0.24, ny - 0.08) * 1.18;
                    const double l3 = std::hypot(nx, ny - 0.22) * 1.22;
                    const double cd = std::min({d, l1, l2, l3});
                    if (cd > 1.0) {
                        return {0, 0, 0, 0};
                    }
                    const double solid = std::clamp((1.0 - cd) / 0.34, 0.0, 1.0);
                    const double fade = 1.0 - static_cast<double>(vi) * 0.14;
                    const double underglow =
                        (vi <= 1 && ny > 0.15) ? std::clamp((ny - 0.15) * (1.0 - cd) * 1.6, 0.0, 1.0) : 0.0;
                    const int base_lum = std::clamp(30 + vi * 10 - static_cast<int>(ny * 12), 18, 76);
                    const auto rr = static_cast<std::uint8_t>(std::clamp(base_lum + static_cast<int>(underglow * 140.0), 18, 220));
                    const auto gg = static_cast<std::uint8_t>(std::clamp(base_lum + static_cast<int>(underglow * 58.0), 16, 130));
                    const auto bb = static_cast<std::uint8_t>(std::clamp(base_lum - 2, 14, 72));
                    const auto aa = static_cast<std::uint8_t>(std::clamp(solid * fade * 228.0, 0.0, 228.0));
                    return {rr, gg, bb, aa};
                }));
            sp.shadows.emplace_back();
        }
        vfx_fire_smokes_.push_back(std::move(sp));
    }
    // 7. A piece of the firefighters' water jet in each of 16 directions. Its ends fade out so that
    //    pieces laid one over the next show one unbroken stream.
    for (std::uint32_t v = 0; v < kJetDirections; ++v) {
        const double turn = static_cast<double>(v) * 3.14159265358979323846 / kJetDirections;
        render::UnitSprite sp;
        for (std::size_t g = 0; g < render::kGroups; ++g) {
            const int r = (g == 0 ? 15 : (g == 1 ? 9 : 5));
            // Half the width, as a share of the length: never thinner than a pixel can show.
            const double half = g == 0 ? 0.17 : (g == 1 ? 0.19 : 0.27);
            sp.frames.push_back(make_circle(
                r, kVfxWaterStreamFigId, v, g,
                [turn, half](double nx, double ny, double) -> std::array<std::uint8_t, 4> {
                    const double along = nx * std::cos(turn) + ny * std::sin(turn);
                    const double across = (ny * std::cos(turn) - nx * std::sin(turn)) / half;
                    const double window = std::pow(std::cos(along * 1.5707963), 2.0);
                    const double body = std::exp(-across * across);
                    const double core = std::exp(-across * across * 4.0);
                    const auto a = static_cast<std::uint8_t>(window * body * 235.0);
                    // White where the water is thick, the colour of the sky at its edges.
                    return {static_cast<std::uint8_t>(172.0 + 78.0 * core),
                            static_cast<std::uint8_t>(208.0 + 45.0 * core),
                            static_cast<std::uint8_t>(232.0 + 23.0 * core), a};
                }));
            sp.shadows.emplace_back();
        }
        vfx_water_stream_.push_back(std::move(sp));
    }
    // 8. Fine sparkling atomized spray droplets & mist veil along the water arc (4 frames)
    for (std::uint32_t v = 0; v < 4u; ++v) {
        const double ph = static_cast<double>(v) * 1.5707963;
        render::UnitSprite sp;
        for (std::size_t g = 0; g < render::kGroups; ++g) {
            const int r = (g == 0 ? 9 : (g == 1 ? 6 : 3));
            sp.frames.push_back(make_circle(
                r, kVfxWaterSprayFigId, v, g,
                [ph](double nx, double ny, double d) -> std::array<std::uint8_t, 4> {
                    if (d > 1.0) {
                        return {0, 0, 0, 0};
                    }
                    // Cluster of crisp droplets inside a faint mist halo.
                    const double d1 = std::hypot(nx - 0.35 * std::cos(ph), ny - 0.30 * std::sin(ph));
                    const double d2 = std::hypot(nx + 0.42 * std::sin(ph), ny + 0.24 * std::cos(ph));
                    const double d3 = std::hypot(nx - 0.15 * std::sin(ph * 1.7), ny + 0.44 * std::cos(ph * 1.3));
                    const double drop =
                        std::max({0.0, 1.0 - d1 * 3.4, 1.0 - d2 * 3.8, 1.0 - d3 * 4.0});
                    const double mist = std::pow(1.0 - d, 1.8) * 0.28;
                    const double a = std::clamp(drop * 0.85 + mist, 0.0, 0.85);
                    if (a < 0.06) {
                        return {0, 0, 0, 0};
                    }
                    const auto rr = static_cast<std::uint8_t>(std::clamp(205.0 + 50.0 * drop, 0.0, 255.0));
                    const auto gg = static_cast<std::uint8_t>(std::clamp(236.0 + 19.0 * drop, 0.0, 255.0));
                    const auto bb = 255u;
                    return {rr, gg, bb, static_cast<std::uint8_t>(a * 215.0)};
                }));
            sp.shadows.emplace_back();
        }
        vfx_water_spray_.push_back(std::move(sp));
    }
    // 9. Soft white extinguishing steam puffs rising from doused flames (4 frames)
    for (std::uint32_t v = 0; v < 4u; ++v) {
        const int vi = static_cast<int>(v);
        render::UnitSprite sp;
        for (std::size_t g = 0; g < render::kGroups; ++g) {
            const int r = (g == 0 ? (11 + vi * 3) : (g == 1 ? (7 + vi * 2) : (4 + vi)));
            sp.frames.push_back(make_circle(
                r, kVfxWaterSteamFigId, v, g,
                [vi](double nx, double ny, double d) -> std::array<std::uint8_t, 4> {
                    const double l1 = std::hypot(nx + 0.20, ny + 0.10) * 1.18;
                    const double l2 = std::hypot(nx - 0.22, ny - 0.12) * 1.20;
                    const double cd = std::min({d, l1, l2});
                    if (cd > 1.0) {
                        return {0, 0, 0, 0};
                    }
                    const double puff = std::pow(1.0 - cd, 1.45);
                    const double fade = 1.0 - static_cast<double>(vi) * 0.20;
                    const auto aa = static_cast<std::uint8_t>(std::clamp(puff * fade * 150.0, 0.0, 150.0));
                    return {236u, 245u, 250u, aa};
                }));
            sp.shadows.emplace_back();
        }
        vfx_water_steam_.push_back(std::move(sp));
    }
}

std::optional<FigureLayer::FireLoop> FigureLayer::cut_building_fire(const assets::Rgba& sheet) {
    FireLoop out;
    const auto scaled = [](int px, int tile) { return px * tile / 84; };
    const auto scaled_round = [](int px, int tile) {
        return static_cast<int>(std::lround(static_cast<double>(px) * tile / 84.0));
    };
    const auto match_layout = [&](const std::array<int, render::kGroups + 1>& tiles, int& rows_out) {
        const int expect_w = scaled(kFireCellW, tiles[0]) * kFireColumns;
        int row_h = 0;
        for (const int tile : tiles) {
            row_h += scaled(kFireCellH, tile);
        }
        if (sheet.width != expect_w || row_h <= 0 || sheet.height <= 0 ||
            sheet.height % row_h != 0) {
            return false;
        }
        const std::size_t stride = std::size_t{sheet.width} * 4u;
        if (sheet.pixels.size() != stride * sheet.height) {
            return false;
        }
        rows_out = sheet.height / row_h;
        return rows_out > 0;
    };
    int rows = 0;
    bool is_60fps = false;
    std::array<int, render::kGroups + 1> tiles = kFireTilesLegacy;
    if (match_layout(kFireTiles60, rows)) {
        tiles = kFireTiles60;
        is_60fps = true;
    } else if (!match_layout(kFireTilesLegacy, rows)) {
        return std::nullopt;
    }
    const int nframes = rows * kFireColumns;
    out.frames = static_cast<std::size_t>(nframes);
    out.fps = is_60fps ? 60.0 : 20.0;
    out.scale = is_60fps ? static_cast<float>(render::kTile[0].w) / static_cast<float>(tiles[0])
                           : 1.0f;
    const std::size_t stride = std::size_t{sheet.width} * 4u;
    for (auto& set : out.pictures) {
        set.assign(out.frames, {});
    }
    std::vector<double> glare(out.frames, 0.0);
    int top = 0;
    for (std::size_t size = 0; size < tiles.size(); ++size) {
        const int tile = tiles[size];
        const int w = scaled(kFireCellW, tile), h = scaled(kFireCellH, tile);
        const int foot_x = is_60fps ? scaled_round(kFireFootX, tile) : scaled(kFireFootX, tile);
        const int foot_y = is_60fps ? scaled_round(kFireFootY, tile) : scaled(kFireFootY, tile);
        for (int i = 0; i < nframes; ++i) {
            const std::size_t row0 = static_cast<std::size_t>(top + i / kFireColumns * h);
            const std::size_t col0 = static_cast<std::size_t>(i % kFireColumns * w);
            const std::uint8_t* cell = sheet.pixels.data() + row0 * stride + col0 * 4u;
            // Only the covered part of a cell takes room in the sprite atlas.
            int x0 = w, y0 = h, x1 = 0, y1 = 0;
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    const std::uint8_t* px = cell + static_cast<std::size_t>(y) * stride +
                                             static_cast<std::size_t>(x) * 4u;
                    if (px[3] != 0) {
                        x0 = std::min(x0, x);
                        y0 = std::min(y0, y);
                        x1 = std::max(x1, x + 1);
                        y1 = std::max(y1, y + 1);
                    }
                    if (size == 0 && px[0] > 200) {
                        glare[static_cast<std::size_t>(i)] += px[0] * px[3];
                    }
                }
            }
            std::array<formats::figuren::Frame, 2> frames{};
            std::array<std::shared_ptr<render::Rgba>, 2> images; // with and without smoke
            if (x0 < x1) {
                auto img = std::make_shared<render::Rgba>();
                img->width = static_cast<std::uint16_t>(x1 - x0);
                img->height = static_cast<std::uint16_t>(y1 - y0);
                for (int y = y0; y < y1; ++y) {
                    const std::uint8_t* row = cell + static_cast<std::size_t>(y) * stride;
                    img->pixels.insert(img->pixels.end(), row + x0 * 4, row + x1 * 4);
                }
                frames[0].width = img->width;
                frames[0].height = img->height;
                frames[0].anchor_x = static_cast<std::int16_t>(foot_x - x0);
                frames[0].anchor_y = static_cast<std::int16_t>(foot_y - y0);
                // Re-trim no-smoke flames after stripping grey smoke so empty smoke space never
                // wastes hot-atlas layers.
                const int iw = img->width, ih = img->height;
                std::vector<std::uint8_t> cleared = img->pixels;
                int cx0 = iw, cy0 = ih, cx1 = 0, cy1 = 0;
                for (int y = 0; y < ih; ++y) {
                    for (int x = 0; x < iw; ++x) {
                        std::uint8_t* px = &cleared[static_cast<std::size_t>(y * iw + x) * 4u];
                        // Flames are orange, smoke is grey.
                        const float orange = static_cast<float>(px[0] - px[2]) /
                                             static_cast<float>(std::max<int>(px[0], 1));
                        const std::uint8_t a = static_cast<std::uint8_t>(
                            static_cast<float>(px[3]) *
                                std::clamp((orange - 0.12f) / 0.33f, 0.0f, 1.0f) +
                            0.5f);
                        px[3] = a;
                        if (a != 0) {
                            cx0 = std::min(cx0, x);
                            cy0 = std::min(cy0, y);
                            cx1 = std::max(cx1, x + 1);
                            cy1 = std::max(cy1, y + 1);
                        }
                    }
                }
                std::shared_ptr<render::Rgba> clear;
                if (cx0 < cx1) {
                    clear = std::make_shared<render::Rgba>();
                    clear->width = static_cast<std::uint16_t>(cx1 - cx0);
                    clear->height = static_cast<std::uint16_t>(cy1 - cy0);
                    clear->pixels.reserve(static_cast<std::size_t>(clear->width) * clear->height *
                                          4u);
                    for (int y = cy0; y < cy1; ++y) {
                        const std::uint8_t* row =
                            cleared.data() + static_cast<std::size_t>(y * iw) * 4u;
                        clear->pixels.insert(clear->pixels.end(), row + cx0 * 4, row + cx1 * 4);
                    }
                    frames[1].width = clear->width;
                    frames[1].height = clear->height;
                    frames[1].anchor_x = static_cast<std::int16_t>(frames[0].anchor_x - cx0);
                    frames[1].anchor_y = static_cast<std::int16_t>(frames[0].anchor_y - cy0);
                }
                images = {std::move(img), std::move(clear)};
            }
            for (std::uint32_t set = 0; set < out.pictures.size(); ++set) {
                // Half-size flames are the pictures of the next size.
                if (size < set / 2 || size - set / 2 >= render::kGroups) {
                    continue;
                }
                auto& f = out.pictures[set][static_cast<std::size_t>(i)].frames.emplace_back();
                if (images[set % 2]) {
                    f = render::UnitFrame{
                        frames[set % 2], images[set % 2],
                        render::UnitFrameId{true, kBuildingFireFigId,
                                            set * static_cast<std::uint32_t>(nframes) +
                                                static_cast<std::uint32_t>(i),
                                            0u}};
                }
            }
        }
        top += rows * h;
    }
    // The house flickers with its flames, evenly spread between weak and strong light, gently
    // smoothed around the loop so wall glow never jumps sharply between adjacent frames.
    std::vector<std::size_t> by_glare(out.frames);
    std::iota(by_glare.begin(), by_glare.end(), std::size_t{0});
    std::stable_sort(by_glare.begin(), by_glare.end(),
                     [&](std::size_t a, std::size_t b) { return glare[a] < glare[b]; });
    out.light.resize(out.frames);
    const float denom = static_cast<float>(std::max<std::size_t>(out.frames - 1u, 1u));
    for (std::size_t rank = 0; rank < by_glare.size(); ++rank) {
        out.light[by_glare[rank]] = static_cast<float>(rank) / denom;
    }
    if (out.frames >= 3u) {
        const int passes = is_60fps ? 2 : 1;
        std::vector<float> smooth(out.frames);
        for (int p = 0; p < passes; ++p) {
            for (std::size_t i = 0; i < out.frames; ++i) {
                const std::size_t prev = (i + out.frames - 1u) % out.frames;
                const std::size_t next = (i + 1u) % out.frames;
                smooth[i] =
                    0.2f * out.light[prev] + 0.6f * out.light[i] + 0.2f * out.light[next];
            }
            out.light.swap(smooth);
        }
    }
    return out;
}

bool FigureLayer::set_building_fire(const assets::Rgba& sheet) {
    auto loop = cut_building_fire(sheet);
    if (loop) {
        set_building_fire(std::move(*loop));
    }
    return loop.has_value();
}

namespace {

/// How far a building with `damage` (0 .. 1) has burnt, in steps of burn_building: a fire takes
/// hold quickly and then eats on more slowly.
float burn_step(float damage) {
    return static_cast<float>(kBurnSteps) * std::pow(std::clamp(damage, 0.0f, 1.0f), 0.6f);
}

/// Shows pictures of one thing as a single one, bottom first, each with its share of the look:
/// what the later ones will cover of a picture, its opacity makes up for.
void show_mixed(std::vector<render::UnitSprite>& out,
                std::span<const std::pair<const render::UnitSprite*, float>> pictures) {
    float above = 0.0f;
    for (const auto& [picture, share] : pictures) {
        above += share;
    }
    for (const auto& [picture, share] : pictures) {
        above -= share;
        if (share > 0.002f && !picture->frames.empty()) {
            out.push_back(*picture);
            out.back().opacity = share / (1.0f - above);
        }
    }
}

/// What makes the marks and the flicker of a building differ from those of its neighbours.
std::uint32_t burning_seed(std::int32_t x, std::int32_t y) {
    return (static_cast<std::uint32_t>(x) * 73856093u ^ static_cast<std::uint32_t>(y) * 19349663u) *
               2654435761u >>
           12;
}

} // namespace

/// The buildings that burn or have burned: each in its burnt picture, then for every hole in it the
/// flames and what stands in front of them. The rules damage a building in blows, put a fire out in
/// splashes and take a building away at once; what is shown goes evenly from one to the next.
void FigureLayer::append_burning_buildings(std::vector<render::UnitSprite>& out,
                                           std::uint64_t ambient_ms, const render::Scene* scene,
                                           const sim::World& world, std::uint8_t cam_rot) {
    using namespace std::chrono_literals;
    constexpr std::ptrdiff_t kPainters = 8;      // pictures painted at the same time
    constexpr std::uint64_t kForgetMs = 10'000u; // out of view this long, a picture is dropped
    const std::uint8_t rot_slot = cam_rot & 3u;
    // Has the picture of the building at that step painted, seen from the side of this view.
    const auto paint = [&](BurningBuilding& e, const sim::Building& b, int step) {
        auto view = view_building(b, world, scene, rot_slot);
        if (!view) {
            return false;
        }
        const std::uint32_t seed = burning_seed(e.x, e.y);
        e.next_look = {rot_slot, step};
        e.next = std::async(async_only_ ? std::launch::async : std::launch::deferred, burn_building,
                            *std::move(view), seed, step, burnt_pictures_);
        burnt_pictures_ += kBurntPictureIds;
        return true;
    };
    const auto take_painted = [](BurningBuilding& e) { // waits for it if need be
        BurntBuilding picture = e.next.get();
        e.pictures[e.next_look.first & 3u].insert_or_assign(e.next_look.second, std::move(picture));
    };
    // shortcut: with more fires in view than this, the walls stop flickering and the steps fade
    // quickly, or their pictures crowd the flames out of the GPU's room for figures; revisit when
    // that room (hot_atlas_max_layers) grows.
    const bool many = std::exchange(fires_in_view_, 0) > 8;
    const float seconds =
        ambient_ms > burning_ms_ ? static_cast<float>(ambient_ms - burning_ms_) / 1000.0f : 0.0f;
    const std::uint64_t last_ms = std::exchange(burning_ms_, ambient_ms);
    // The view was turned: the fires in it must not go out for a moment. All their pictures from
    // the new side are painted side by side, and this one frame waits for them.
    // shortcut: of more fires than there are painters the rest come some frames later; paint the
    // other sides ahead of time if that shows.
    std::vector<BurningBuilding*> turned;
    for (auto& [id, e] : burning_) {
        const sim::Building* b = world.find_building(id);
        const int step = static_cast<int>(std::round(e.burnt.now));
        auto& pics = e.pictures[rot_slot];
        if (last_ms == 0u || e.seen_ms != last_ms || e.cam_rot == rot_slot || b == nullptr ||
            pics.contains(step) || turned.size() >= static_cast<std::size_t>(kPainters)) {
            continue;
        }
        if (e.next.valid()) {
            take_painted(e);
        }
        pics.clear();
        if (paint(e, *b, step)) {
            turned.push_back(&e);
        }
    }
    for (BurningBuilding* e : turned) {
        take_painted(*e);
    }
    const auto& fires = world.extension_rules().fires;
    for (const sim::BuildingFire& f : fires.fires) {
        if (const sim::Building* b = world.find_building(f.building)) {
            if (const auto [at, fresh] = burning_.try_emplace(f.building); fresh) {
                at->second.type = b->type;
                at->second.x = b->x;
                at->second.y = b->y;
                at->second.missed =
                    static_cast<float>(world.clock().tick() - f.started_tick) / 500.0f - seconds;
            }
        }
    }
    for (auto it = burning_.begin(); it != burning_.end();) {
        BurningBuilding& e = it->second;
        const sim::Building* b = world.find_building(it->first);
        const sim::BuildingFire* fire = fires.find(it->first);
        const bool busy = e.next.valid() && e.next.wait_for(0s) == std::future_status::timeout;
        const bool gone = b == nullptr; // the flames go down with it and die on its ruins
        const bool other = !gone && (e.type != b->type || e.x != b->x || e.y != b->y);
        const float damage =
            gone || b->byte0e >= 127u ? 0.0f : 1.0f - static_cast<float>(b->byte0e) / 127.0f;
        // Over, or begun anew for another building in its place. Erasing waits for the painter, so
        // never while it is at work.
        // shortcut: a house upgraded while it burns shows no fire for the few frames until its new
        // picture is painted; keep the old one until then if anybody notices.
        if (other || (gone ? e.flames.now <= 0.0f
                           : fire == nullptr && damage <= 0.0f && e.burnt.now <= 0.0f)) {
            it = busy ? std::next(it) : burning_.erase(it);
            continue;
        }
        ++it;

        // The next blow comes three seconds after the last and takes about this much.
        const float ahead = burn_step(damage + 1.0f / 22.0f);
        if (gone) {
            e.house.to(0.0f, 0.8f);
            e.flames.to(0.0f, 3.5f);
            e.burnt.to(e.burnt.now, 1.0f);
        } else if (fire != nullptr) {
            e.burnt.to(ahead, 3.0f);
            e.flames.to(std::min(static_cast<float>(fire->intensity) / 100.0f, 1.0f), 1.5f);
            e.glow.to(1.0f, 1.0f);
        } else { // only repairs change it now; at rest it is a whole step, so one picture will do
            e.burnt.to(damage > 0.0f ? std::round(std::min(e.burnt.now, ahead)) : 0.0f, 3.0f);
            e.flames.to(0.0f, 1.5f);
            e.glow.to(0.0f, 6.0f);
        }
        const float passed = seconds + std::exchange(e.missed, 0.0f);
        for (Glide* g : {&e.burnt, &e.flames, &e.glow, &e.house}) {
            g->run(passed);
        }
        const auto centre =
            world_to_view_pt(e.x + 1.0, e.y + 1.0, static_cast<int>(world.settings().world_width),
                             static_cast<int>(world.settings().world_height), cam_rot);
        if (view_box &&
            (centre.first < (*view_box)[0] - 8.0 || centre.first > (*view_box)[2] + 8.0 ||
             centre.second < (*view_box)[1] - 8.0 || centre.second > (*view_box)[3] + 8.0)) {
            if (ambient_ms > e.seen_ms + kForgetMs) {
                for (auto& pm : e.pictures) {
                    pm.clear();
                }
            }
            continue;
        }
        e.seen_ms = ambient_ms;
        e.cam_rot = rot_slot;
        auto& pics = e.pictures[rot_slot];

        // It never gets past the pictures there are: when one is late, the fire waits for it.
        e.burnt.now = pics.empty()
                          ? std::round(e.burnt.now)
                          : std::clamp(e.burnt.now, static_cast<float>(pics.begin()->first),
                                       static_cast<float>(pics.rbegin()->first));
        const int from = static_cast<int>(e.burnt.now);
        const int to = static_cast<int>(std::ceil(e.burnt.now));
        // It takes the two pictures around it and soon the one after them.
        const int then = e.burnt.goal > static_cast<float>(to)     ? to + 1
                         : e.burnt.goal < static_cast<float>(from) ? from - 1
                                                                   : to;
        const auto [first, last] = std::minmax({from, to, then});
        pics.erase(pics.begin(), pics.lower_bound(first));
        pics.erase(pics.upper_bound(last), pics.end());
        const auto painted = [&e] {
            return e.next.valid() && e.next.wait_for(0s) != std::future_status::timeout;
        };
        if (painted()) {
            take_painted(e);
        }
        const int missing = !pics.contains(from) ? from : !pics.contains(to) ? to : then;
        if (!gone && !pics.contains(missing) && !e.next.valid() &&
            std::count_if(burning_.begin(), burning_.end(), [](const auto& o) {
                return o.second.next.valid();
            }) < kPainters) {
            paint(e, *b, missing);
        }
        if (painted()) {
            take_painted(e);
        }
        const auto less = pics.find(from), more = pics.find(to);
        if (less == pics.end() || more == pics.end()) {
            continue; // its first picture from this side is still being painted
        }

        // Each building starts at its own sub-frame phase in the loop, so neighbours never step
        // in lockstep and wall glow interpolates continuously between adjacent frames.
        const double frames_d = static_cast<double>(fire_.frames);
        const double step_f = static_cast<double>(ambient_ms) * fire_.fps / 1000.0;
        const std::uint32_t seed = burning_seed(e.x, e.y);
        const double offset_f =
            fire_.fps > 25.0
                ? static_cast<double>(seed % 10007u) * frames_d / 10007.0
                : static_cast<double>(seed % static_cast<std::uint32_t>(fire_.frames));
        const double loop_f = std::fmod(step_f + offset_f, frames_d);
        const std::size_t frame = static_cast<std::size_t>(loop_f) % fire_.frames;
        const std::size_t next_frame = (frame + 1u) % fire_.frames;
        const float frac = static_cast<float>(loop_f - std::floor(loop_f));
        const float flicker = std::lerp(fire_.light[frame], fire_.light[next_frame], frac);
        ++fires_in_view_;
        const float strong = (many ? 1.0f : flicker) * e.flames.now * e.glow.now;
        const std::array<float, kFireLights> light{1.0f - e.glow.now, e.glow.now - strong, strong};
        const float part = e.burnt.now - static_cast<float>(from);
        const float fade = many ? std::max(4.0f * part - 3.0f, 0.0f) : part;
        // Once the house has fallen, only its last pictures can still show it: they are whole.
        const float house = gone && from < kBurnSteps - 1 ? 0.0f : e.house.now;
        // On top is what has the more changed pixels: they show the house where they are missing.
        std::array<std::pair<const render::UnitSprite*, float>, 2 * kFireLights> skins;
        for (std::size_t l = 0; l < kFireLights; ++l) {
            skins[2 * l] = {&less->second.skin[l], (1.0f - fade) * light[l] * house};
            skins[2 * l + 1] = {&more->second.skin[l], fade * light[l] * house};
        }
        show_mixed(out, skins);
        for (std::size_t i = 0; i < less->second.seats.size(); ++i) {
            const FireSeat &seat = less->second.seats[i], &later = more->second.seats[i];
            const float size = std::lerp(seat.size, later.size, part) * e.flames.now;
            if (size < 0.02f) {
                continue;
            }
            // Small flames are the pictures made at half the size; the smoke leaves through the
            // first hole.
            const bool half = size <= 0.5f;
            const std::size_t seat_frame =
                (fire_.fps > 25.0)
                    ? static_cast<std::size_t>(
                          std::fmod(loop_f + static_cast<double>(i) * 47.37, frames_d)) %
                          fire_.frames
                    : (frame + i * 23u) % fire_.frames;
            render::UnitSprite flames =
                fire_.pictures[(half ? 2u : 0u) + (i == 0u ? 0u : 1u)][seat_frame];
            flames.x = seat.x;
            flames.y = seat.y;
            flames.z = seat.z;
            flames.depth_test = true;
            flames.scale = fire_.scale * (half ? 2.0f * size : size);
            flames.opacity = std::min(size / 0.1f, 1.0f);
            for (std::size_t g = 0; g < render::kGroups; ++g) {
                if (flames.frames[g]) {
                    const auto drawn = [&](std::int16_t anchor, int foot) {
                        return static_cast<std::int16_t>(
                            std::lround(static_cast<float>(anchor) * flames.scale) + foot);
                    };
                    auto& at = flames.frames[g]->frame;
                    at.anchor_x = drawn(at.anchor_x, seat.foot[g].first);
                    at.anchor_y = drawn(
                        at.anchor_y, static_cast<int>(std::lround(
                                         static_cast<float>(seat.foot[g].second) * e.house.now)));
                }
            }
            out.push_back(std::move(flames));
            // Less of the roof is left in front of them in the later picture, so it lies below.
            std::array<std::pair<const render::UnitSprite*, float>, 2 * (kFireLights - 1)> front;
            for (std::size_t l = 1; l < kFireLights; ++l) {
                front[l - 1] = {&later.front[l], fade * light[l] * house};
                front[kFireLights + l - 2] = {&seat.front[l], (1.0f - fade) * light[l] * house};
            }
            show_mixed(out, front);
        }
    }
}

/// The water of the firefighters: from each hose one stream into the flames as the pictures of the
/// burning building show them, moving slowly from one to the next. Everything goes evenly over
/// time, the opening and closing of the hose too, so nothing blinks when the rules change.
void FigureLayer::append_water_jets(std::vector<render::UnitSprite>& out, std::uint64_t ambient_ms,
                                    const render::Scene* scene, const sim::World& world,
                                    std::uint8_t cam_rot) {
    constexpr float kPxPerHeight = 2.059f; // iso.hpp: what one HEIGHT unit measures at group 0
    constexpr std::uint64_t kOpenMs = 380u, kSteamMs = 1700u;
    const float dt = ambient_ms > jets_ms_ ? static_cast<float>(ambient_ms - jets_ms_) / 1000.0f
                                           : 0.0f;
    jets_ms_ = ambient_ms;
    const auto& fires = world.extension_rules().fires;
    const int ww = static_cast<int>(world.settings().world_width);
    const int wh = static_cast<int>(world.settings().world_height);
    if (!fires.fires.empty()) {
        for (const auto& f : world.figures().list.slots) {
            if (!f || f->expiry_stamp || f->job != kJobFirefighter ||
                f->transport.step != sim::TransportStep::Load) {
                continue;
            }
            const sim::BuildingFire* fire = fires.find(f->transport.target);
            const sim::Building* b =
                fire != nullptr ? world.find_building(f->transport.target) : nullptr;
            if (b == nullptr) {
                continue;
            }
            const auto at = world_to_view_pt(f->pos.x / 256.0, f->pos.y / 256.0, ww, wh, cam_rot);
            if (view_box && (at.first < (*view_box)[0] - 8.0 || at.first > (*view_box)[2] + 8.0 ||
                             at.second < (*view_box)[1] - 8.0 || at.second > (*view_box)[3] + 8.0)) {
                continue;
            }
            // Into the flames, one after the other; without pictures of them into the middle.
            const auto* bt = world.types().find(b->type);
            const auto [bw, bh] = bt != nullptr
                                      ? sim::footprint(*bt, b->rotation)
                                      : std::pair<std::uint32_t, std::uint32_t>{2u, 2u};
            const auto mid = world_to_view_pt(b->x + bw * 0.5, b->y + bh * 0.5, ww, wh, cam_rot);
            WaterJet::Aim goal{};
            goal[0] = static_cast<float>(mid.first);
            goal[1] = static_cast<float>(mid.second);
            goal[2] = static_cast<float>(b->byte0f) + 12.0f;
            if (const auto e = burning_.find(b->id); e != burning_.end()) {
                const auto& pictures = e->second.pictures[cam_rot & 3u];
                const auto shown = pictures.find(static_cast<int>(e->second.burnt.now));
                std::vector<const FireSeat*> seats;
                if (shown != pictures.end()) {
                    for (const FireSeat& seat : shown->second.seats) {
                        if (seat.size > 0.05f) {
                            seats.push_back(&seat);
                        }
                    }
                }
                if (!seats.empty()) {
                    const FireSeat& seat = *seats[(ambient_ms / 2300u + f->id.v) % seats.size()];
                    goal = {seat.x, seat.y, seat.z};
                    for (std::size_t g = 0; g < render::kGroups; ++g) {
                        // The foot of the flames, and a little up into them.
                        goal[3 + 2 * g] = static_cast<float>(seat.foot[g].first);
                        goal[4 + 2 * g] = static_cast<float>(seat.foot[g].second) +
                                          5.0f * static_cast<float>(render::kTile[g].h) /
                                              static_cast<float>(render::kTile[0].h);
                    }
                }
            }
            auto [it, fresh] = jets_.try_emplace(f->id);
            WaterJet& jet = it->second;
            if (fresh || jet.cam_rot != cam_rot || ambient_ms > jet.seen_ms + kOpenMs ||
                ambient_ms < jet.start_ms) {
                jet.start_ms = ambient_ms;
                jet.cam_rot = cam_rot;
                jet.hose = jet.tip = goal;
            }
            // The hose turns to its next flames, and the far end of the water follows it.
            const auto follow = [&](WaterJet::Aim& aim, float seconds) {
                const float part = 1.0f - std::exp(-dt / seconds);
                for (std::size_t i = 0; i < aim.size(); ++i) {
                    aim[i] += (goal[i] - aim[i]) * part;
                }
            };
            follow(jet.hose, 0.35f);
            follow(jet.tip, 0.75f);
            jet.x = static_cast<float>(at.first);
            jet.y = static_cast<float>(at.second);
            jet.ground = (scene != nullptr ? scene->walkable_height(jet.x, jet.y) : std::nullopt)
                             .value_or(static_cast<float>(b->byte0f));
            jet.left = std::min(static_cast<float>(fire->intensity) / 100.0f, 1.0f);
            jet.seen_ms = ambient_ms;
        }
    }
    if (jets_.empty()) {
        return;
    }
    ensure_combat_vfx_sprites();
    const double t = static_cast<double>(ambient_ms) * 0.001;
    for (auto it = jets_.begin(); it != jets_.end();) {
        const WaterJet& jet = it->second;
        if (jet.cam_rot != cam_rot || ambient_ms > jet.seen_ms + kSteamMs ||
            ambient_ms < jet.start_ms) {
            it = jets_.erase(it);
            continue;
        }
        const double own = static_cast<double>(it->first.v % 97u) * 0.61;
        ++it;
        const float since = static_cast<float>(ambient_ms - jet.seen_ms);
        const float head =
            std::min(static_cast<float>(ambient_ms - jet.start_ms) / static_cast<float>(kOpenMs),
                     1.0f);
        const float tail = std::min(since / static_cast<float>(kOpenMs), 1.0f);

        // Puts a picture on a point of the scene, moved by `foot` pixels of each zoom step.
        const auto put = [&](render::UnitSprite sp, float x, float y, float z,
                             const WaterJet::Aim* foot, float share, float scale, float opacity) {
            sp.x = x;
            sp.y = y;
            sp.z = z;
            // Its first part can be hidden, as the firefighter can; from there on it is in the air.
            sp.depth_test = share < 0.25f;
            sp.scale = scale;
            sp.opacity = std::clamp(opacity, 0.0f, 1.0f);
            for (std::size_t g = 0; g < render::kGroups; ++g) {
                if (sp.frames[g]) {
                    auto& at = sp.frames[g]->frame;
                    const auto moved = [&](std::int16_t anchor, std::size_t i) {
                        const float by = foot != nullptr ? (*foot)[3 + 2 * g + i] * share : 0.0f;
                        return static_cast<std::int16_t>(
                            std::lround(static_cast<float>(anchor) * scale + by));
                    };
                    at.anchor_x = moved(at.anchor_x, 0);
                    at.anchor_y = moved(at.anchor_y, 1);
                }
            }
            out.push_back(std::move(sp));
        };
        const float reach = std::hypot(jet.hose[0] - jet.x, jet.hose[1] - jet.y);
        const float ux = reach > 0.01f ? (jet.hose[0] - jet.x) / reach : 0.7f;
        const float uy = reach > 0.01f ? (jet.hose[1] - jet.y) / reach : 0.7f;
        const float rise = std::clamp(2.0f + reach * 3.0f, 4.0f, 24.0f);
        struct Point {
            float x, y, z, sx, sy; // sx, sy: on the screen at group 0
        };
        const auto along = [&](float u) {
            WaterJet::Aim aim;
            for (std::size_t i = 0; i < aim.size(); ++i) {
                aim[i] = std::lerp(jet.hose[i], jet.tip[i], u);
            }
            const float x0 = jet.x + ux * 0.22f, y0 = jet.y + uy * 0.22f;
            Point p{};
            p.x = std::lerp(x0, aim[0], u);
            p.y = std::lerp(y0, aim[1], u);
            p.z = std::lerp(jet.ground + 13.0f, aim[2], u) + rise * 4.0f * u * (1.0f - u);
            const auto [sx, sy] =
                render::tile_screen(p.x, p.y, static_cast<float>(render::kTile[0].w),
                                    static_cast<float>(render::kTile[0].h));
            p.sx = sx - aim[3] * u;
            p.sy = sy - p.z * kPxPerHeight - aim[4] * u;
            return p;
        };
        const Point from = along(0.0f), top = along(0.5f), to = along(1.0f);
        const float length = std::hypot(top.sx - from.sx, top.sy - from.sy) +
                             std::hypot(to.sx - top.sx, to.sy - top.sy);
        if (tail < 1.0f) {
            const int pieces = std::clamp(static_cast<int>(length / 5.0f), 6, 70);
            for (int i = 0; i <= pieces; ++i) {
                const float u = static_cast<float>(i) / static_cast<float>(pieces);
                if (u < tail || u > head) {
                    continue;
                }
                const Point p = along(u), q = along(u + 0.02f);
                const double angle = std::atan2(q.sy - p.sy, q.sx - p.sx);
                const auto dir = static_cast<std::size_t>(
                    static_cast<int>(std::lround(angle / 3.14159265358979323846 * kJetDirections)) +
                    2 * static_cast<int>(kJetDirections)) %
                    kJetDirections;
                // Thicker and thinner water runs along it; it widens and tears up on its way.
                const float run = static_cast<float>(
                    0.5 + 0.28 * std::sin(u * length * 0.11 - t * 17.0 + own) +
                    0.22 * std::sin(u * length * 0.043 - t * 9.3 + own * 2.0));
                put(vfx_water_stream_[dir], p.x, p.y, p.z, &jet.tip, u, 0.5f + 0.5f * u,
                    (0.85f - 0.42f * u) * (1.0f - (0.15f + 0.45f * u) * (1.0f - run)));
            }
            // Drops that leave the stream on its way.
            for (int i = 0; i < 6; ++i) {
                const double life = std::fmod(t * 1.7 + own + i * 0.1667, 1.0);
                const float u = 0.35f + 0.65f * static_cast<float>(life);
                if (u < tail || u > head) {
                    continue;
                }
                const Point p = along(u);
                const float side = 0.10f * static_cast<float>(std::sin(i * 2.4 + own) * life);
                put(vfx_water_spray_[static_cast<std::size_t>(i) % vfx_water_spray_.size()],
                    p.x - uy * side, p.y + ux * side, p.z - 2.5f * static_cast<float>(life * life),
                    &jet.tip, u, 0.6f, 0.65f * static_cast<float>(std::sin(life * 3.14159)));
            }
        }
        // It bursts on the wall: drops fly back off it and fall.
        if (head >= 1.0f && tail < 1.0f) {
            for (int i = 0; i < 9; ++i) {
                const double life = std::fmod(t * 2.6 + own + i * 0.3819660, 1.0);
                const double turn = std::sin(i * 12.9898 + std::floor(t * 2.6 + own + i * 0.38)) * 1.2;
                const float out_by = static_cast<float>(life * (0.10 + 0.16 * std::cos(turn)));
                const float side = static_cast<float>(life * 0.30 * std::sin(turn));
                const float up = static_cast<float>(life * 7.0 - life * life * 11.0);
                put(vfx_water_spray_[static_cast<std::size_t>(i) % vfx_water_spray_.size()],
                    to.x - ux * out_by - uy * side, to.y - uy * out_by + ux * side, to.z + up,
                    &jet.tip, 1.0f, 0.8f, 0.9f * (1.0f - static_cast<float>(life)) * (1.0f - tail));
            }
        }
        // And turns to steam, the more the less fire is left.
        const float steam = (head >= 1.0f ? 1.0f : 0.0f) *
                            (1.0f - since / static_cast<float>(kSteamMs)) *
                            (1.0f - 0.35f * jet.left);
        for (int i = 0; steam > 0.0f && i < 4; ++i) {
            const double life = std::fmod(t * 0.62 + own + i * 0.25, 1.0);
            const float grown = static_cast<float>(life);
            const float drift = static_cast<float>(std::sin(t * 0.7 + i * 1.9 + own)) * 0.10f;
            put(vfx_water_steam_.back(), to.x + 0.05f - 0.25f * grown + drift,
                to.y + 0.05f + 0.10f * grown - drift, to.z + 1.0f + 20.0f * grown, &jet.tip, 1.0f,
                0.4f + 0.6f * grown,
                steam * static_cast<float>(std::sin(std::sqrt(life) * 3.14159)));
        }
    }
}

void FigureLayer::append_combat_vfx(std::vector<render::UnitSprite>& out, std::uint64_t ambient_ms,
                                    const render::Scene* scene, const sim::World* world,
                                    std::uint8_t cam_rot) {
    const bool has_fires = world != nullptr && !world->extension_rules().fires.fires.empty();
    const std::vector<SeaFight::Ball> balls =
        sea_fight_.balls({scene, world, cam_rot, ambient_ms, view_box, !async_only_, view_group});
    if (combat_vfx_.empty() && !has_fires && balls.empty()) {
        return;
    }
    ensure_combat_vfx_sprites();
    constexpr std::uint64_t kMaxLifeMs = 1550u;
    combat_vfx_.erase(
        std::remove_if(combat_vfx_.begin(), combat_vfx_.end(),
                       [&](const ActiveCombatVfx& v) {
                           return ambient_ms > v.start_ms + kMaxLifeMs;
                       }),
        combat_vfx_.end());
    if (combat_vfx_.empty() && !has_fires && balls.empty()) {
        return;
    }
    const int ww = world != nullptr ? static_cast<int>(world->settings().world_width) : 0;
    const int wh = world != nullptr ? static_cast<int>(world->settings().world_height) : 0;
    const bool rot = (cam_rot & 3u) != 0u && ww > 0 && wh > 0;
    auto to_view = [&](sim::FixedPos fp) -> std::pair<float, float> {
        const double wx = static_cast<double>(fp.x) / 256.0;
        const double wy = static_cast<double>(fp.y) / 256.0;
        if (rot) {
            const auto [vx, vy] = world_to_view_pt(wx, wy, ww, wh, cam_rot);
            return {static_cast<float>(vx), static_cast<float>(vy)};
        }
        return {static_cast<float>(wx), static_cast<float>(wy)};
    };
    auto emit_lifted = [&](render::UnitSprite sp, float x, float y, float lift_g0_px,
                           bool depth_test, bool decorative = true) {
        sp.x = x;
        sp.y = y;
        sp.z = (scene != nullptr) ? scene->walkable_height(x, y) : std::nullopt;
        sp.depth_test = depth_test;
        sp.decorative = decorative;
        for (std::size_t g = 0; g < sp.frames.size() && g < render::kGroups; ++g) {
            if (!sp.frames[g]) {
                continue;
            }
            const float scale = static_cast<float>(render::kTile[g].h) /
                                static_cast<float>(render::kTile[0].h);
            const int lift_px = static_cast<int>(std::lround(lift_g0_px * scale));
            sp.frames[g]->frame.anchor_y = static_cast<std::int16_t>(
                std::clamp<int>(int{sp.frames[g]->frame.anchor_y} + lift_px, -2048, 4095));
        }
        out.push_back(std::move(sp));
    };
    // Opportunistically load authentic Anno 1503 VFX sprites from FigurenHeader.dat:
    // cannonball (1539), muzzle (1580), arrow (1586), building fires (1596/1598), fire smoke
    // (1610).
    const AnimSet* auth_ball = ensure_loaded(kShipCannonballFigKind, FigureAction::Idle, 0u, 0u);
    const AnimSet* auth_muzzle = ensure_loaded(kShipMuzzleFigKind, FigureAction::Idle, 0u, 0u);
    const AnimSet* auth_arrow = ensure_loaded(kHunterArrowFigKind, FigureAction::Idle, 0u, 0u);
    const bool original_fire = has_fires && !has_building_fire();
    const AnimSet* auth_fire_lg =
        original_fire ? ensure_loaded(kFireFlameLargeFigKind, FigureAction::Idle, 0u, 0u) : nullptr;
    const AnimSet* auth_fire_sm =
        original_fire ? ensure_loaded(kFireFlameSmallFigKind, FigureAction::Idle, 0u, 0u) : nullptr;
    const AnimSet* auth_fire_smoke =
        original_fire ? ensure_loaded(kFireSmokeFigKind, FigureAction::Idle, 0u, 0u) : nullptr;
    constexpr double kPi = 3.14159265358979323846;

    for (const SeaFight::Ball& b : balls) {
        emit_lifted(vfx_balls_[1], b.before.x, b.before.y, b.before.up, false);
        const bool drawn = auth_ball != nullptr && !auth_ball->frames.empty();
        emit_lifted(drawn ? auth_ball->frames[(b.ms / 60u) % auth_ball->frames.size()]
                          : vfx_balls_[0],
                    b.now.x, b.now.y, b.now.up, false);
    }
    for (const ActiveCombatVfx& entry : combat_vfx_) {
        const std::uint64_t elapsed =
            (ambient_ms >= entry.start_ms) ? (ambient_ms - entry.start_ms) : 0u;
        const auto [fx, fy] = to_view(entry.ev.from);
        const auto [tx, ty] = to_view(entry.ev.to);
        if (view_box) {
            const float min_x = std::min(fx, tx), max_x = std::max(fx, tx);
            const float min_y = std::min(fy, ty), max_y = std::max(fy, ty);
            if (max_x < (*view_box)[0] - 8.0 || min_x > (*view_box)[2] + 8.0 ||
                max_y < (*view_box)[1] - 8.0 || min_y > (*view_box)[3] + 8.0) {
                continue;
            }
        }
        if (entry.ev.kind == sim::CombatVfxKind::HunterArrow) {
            if (elapsed >= kBowDrawMs && elapsed <= kBowDrawMs + kArrowFlightMs) {
                const float u =
                    static_cast<float>(elapsed - kBowDrawMs) / static_cast<float>(kArrowFlightMs);
                const float ax = fx + (tx - fx) * u;
                const float ay = fy + (ty - fy) * u;
                const float lift = 14.0f + 10.0f * 4.0f * u * (1.0f - u);
                const std::uint8_t adir = rot ? world_to_view_dir16(entry.ev.attacker_dir16, cam_rot)
                                              : (entry.ev.attacker_dir16 & 15u);
                if (auth_arrow != nullptr && !auth_arrow->frames.empty()) {
                    const std::uint32_t fi =
                        static_cast<std::uint32_t>((static_cast<std::uint32_t>(adir) *
                                                    auth_arrow->facings) /
                                                   16u) %
                        std::max<std::uint32_t>(1u, auth_arrow->facings);
                    const std::size_t idx = std::min<std::size_t>(
                        auth_arrow->frames.size() - 1,
                        static_cast<std::size_t>(fi) * auth_arrow->frames_per_facing);
                    emit_lifted(auth_arrow->frames[idx], ax, ay, lift, false);
                } else if (!vfx_balls_.empty()) {
                    emit_lifted(vfx_balls_.front(), ax, ay, lift, false);
                }
            }
            continue;
        }
        if (entry.ev.kind == sim::CombatVfxKind::BuildingFire) {
            if (has_fires) {
                continue; // Live world FireState renders continuous flames & soot below.
            }
            static constexpr std::array<std::array<float, 3>, 3> kFlames = {{
                {0.0f, 0.0f, 0.0f},
                {-0.32f, 0.24f, 160.0f},
                {0.30f, -0.20f, 320.0f},
            }};
            for (const auto& fl : kFlames) {
                const auto delay = static_cast<std::uint64_t>(fl[2]);
                if (elapsed < delay) {
                    continue;
                }
                const std::uint64_t loc = elapsed - delay;
                const float bx = fx + fl[0];
                const float by = fy + fl[1];
                if (loc < 1100u && !vfx_fire_smokes_.empty()) {
                    const std::size_t si =
                        std::min<std::size_t>(vfx_fire_smokes_.size() - 1, loc / 280u);
                    emit_lifted(vfx_fire_smokes_[si], bx, by,
                                30.0f + static_cast<float>(loc) * 0.035f, false);
                }
                if (loc < 900u && !vfx_fire_flames_.empty()) {
                    const std::size_t fi = (loc / 120u) % vfx_fire_flames_.size();
                    emit_lifted(vfx_fire_flames_[fi], bx, by, 10.0f, false);
                }
            }
            continue;
        }
        if (entry.ev.kind == sim::CombatVfxKind::ShipSink) {
            static constexpr std::array<std::array<float, 3>, 4> kBursts = {{
                {0.0f, 0.0f, 0.0f},
                {-0.45f, 0.30f, 180.0f},
                {0.42f, -0.25f, 360.0f},
                {0.10f, 0.40f, 540.0f},
            }};
            for (std::size_t bi = 0; bi < kBursts.size(); ++bi) {
                const auto delay = static_cast<std::uint64_t>(kBursts[bi][2]);
                if (elapsed < delay) {
                    continue;
                }
                const std::uint64_t loc = elapsed - delay;
                const float bx = fx + kBursts[bi][0];
                const float by = fy + kBursts[bi][1];
                if (loc < 320u) {
                    const std::size_t fi = std::min<std::size_t>(vfx_flashes_.size() - 1, loc / 110u);
                    emit_lifted(vfx_flashes_[fi], bx, by, 14.0f + static_cast<float>(loc) * 0.04f,
                                false);
                }
                if (loc < 820u) {
                    const std::size_t si = std::min<std::size_t>(vfx_smokes_.size() - 1, loc / 210u);
                    emit_lifted(vfx_smokes_[si], bx, by, 16.0f + static_cast<float>(loc) * 0.055f,
                                false);
                }
                if (loc < 520u) {
                    const std::size_t wi = std::min<std::size_t>(vfx_splashes_.size() - 1, loc / 135u);
                    emit_lifted(vfx_splashes_[wi], bx, by, 0.0f, true);
                }
            }
            continue;
        }
        const float dx = tx - fx;
        const float dy = ty - fy;
        const float dist = std::sqrt(dx * dx + dy * dy);
        const std::uint8_t vdir =
            rot ? world_to_view_dir16(entry.ev.attacker_dir16, cam_rot) : (entry.ev.attacker_dir16 & 15u);
        const double ang = static_cast<double>(vdir) * (kPi / 8.0);
        const float fwd_x = static_cast<float>(-std::cos(ang));
        const float fwd_y = static_cast<float>(std::sin(ang));
        float side_x = -fwd_y;
        float side_y = fwd_x;
        if (side_x * dx + side_y * dy < 0.0f) {
            side_x = -side_x;
            side_y = -side_y;
        }
        const int shots = std::clamp<int>(entry.ev.shots, 1, 4);
        const std::uint64_t flight_ms = ball_flight_ms(dist);
        const float peak_px = std::clamp(16.0f + dist * 4.5f, 18.0f, 52.0f);
        const float deck_px = (entry.ev.kind == sim::CombatVfxKind::TowerCannon) ? 30.0f : 14.0f;

        for (int s = 0; s < shots; ++s) {
            const std::uint64_t stagger = static_cast<std::uint64_t>(s) * 75u;
            if (elapsed < stagger) {
                continue;
            }
            const std::uint64_t loc = elapsed - stagger;
            const float along =
                (shots == 1) ? 0.0f : (-0.52f + 1.04f * static_cast<float>(s) / static_cast<float>(shots - 1));
            const float lat = (entry.ev.kind == sim::CombatVfxKind::ShipBroadside) ? 0.42f : 0.0f;
            const float mx = fx + fwd_x * along + side_x * lat;
            const float my = fy + fwd_y * along + side_y * lat;
            // Last ball of multi-shot salvos splashes near the hull for dramatic water plumes.
            const bool is_splash = (shots >= 2 && s == shots - 1);
            const float jitter = static_cast<float>((s - 1)) * 0.24f;
            const float aim_x = tx + (is_splash ? (side_x * 0.75f + fwd_x * 0.55f) : (fwd_x * jitter));
            const float aim_y = ty + (is_splash ? (side_y * 0.75f + fwd_y * 0.55f) : (fwd_y * jitter));

            // Muzzle flash (0..220ms)
            if (loc < 220u) {
                if (auth_muzzle != nullptr && !auth_muzzle->frames.empty()) {
                    const std::size_t mf = std::min<std::size_t>(
                        auth_muzzle->frames.size() - 1,
                        (loc * auth_muzzle->frames.size()) / 220u);
                    emit_lifted(auth_muzzle->frames[mf], mx, my, deck_px, false);
                }
                const std::size_t fi = std::min<std::size_t>(vfx_flashes_.size() - 1, loc / 75u);
                emit_lifted(vfx_flashes_[fi], mx, my, deck_px, false);
            }
            // Broadside cannon smoke cloud drifting outward (0..640ms)
            if (loc < 640u) {
                const float su = static_cast<float>(loc) / 640.0f;
                const std::size_t si = std::min<std::size_t>(vfx_smokes_.size() - 1, loc / 165u);
                emit_lifted(vfx_smokes_[si], mx + side_x * 0.45f * su, my + side_y * 0.45f * su,
                            deck_px + 20.0f * su, false);
            }
            // Parabolic flying cannonball + light smoke trail (0..flight_ms)
            if (loc <= flight_ms) {
                const float u = static_cast<float>(loc) / static_cast<float>(flight_ms);
                const float bx = mx + (aim_x - mx) * u;
                const float by = my + (aim_y - my) * u;
                const float arc = deck_px * (1.0f - u) + 12.0f * u + peak_px * 4.0f * u * (1.0f - u);
                if (u > 0.14f) {
                    const float tu = u - 0.12f;
                    const float tbx = mx + (aim_x - mx) * tu;
                    const float tby = my + (aim_y - my) * tu;
                    const float tarc =
                        deck_px * (1.0f - tu) + 12.0f * tu + peak_px * 4.0f * tu * (1.0f - tu);
                    emit_lifted(vfx_balls_[1], tbx, tby, tarc, false);
                }
                if (auth_ball != nullptr && !auth_ball->frames.empty()) {
                    const std::size_t bf =
                        static_cast<std::size_t>((loc / 60u) % auth_ball->frames.size());
                    emit_lifted(auth_ball->frames[bf], bx, by, arc, false);
                } else {
                    emit_lifted(vfx_balls_[0], bx, by, arc, false);
                }
            } else {
                // Target hull impact explosion OR near-miss water splash plume
                const std::uint64_t imp = loc - flight_ms;
                if (is_splash) {
                    if (imp < 520u) {
                        const std::size_t wi =
                            std::min<std::size_t>(vfx_splashes_.size() - 1, imp / 135u);
                        emit_lifted(vfx_splashes_[wi], aim_x, aim_y, 0.0f, true);
                    }
                } else if (!entry.strikes_ship) {
                    if (imp < 240u) {
                        const std::size_t fi =
                            std::min<std::size_t>(vfx_flashes_.size() - 1, imp / 85u);
                        emit_lifted(vfx_flashes_[fi], aim_x, aim_y, 14.0f, false);
                    }
                    if (imp < 540u) {
                        const float su = static_cast<float>(imp) / 540.0f;
                        const std::size_t si =
                            std::min<std::size_t>(vfx_smokes_.size() - 1, imp / 140u);
                        emit_lifted(vfx_smokes_[si], aim_x, aim_y, 14.0f + 22.0f * su, false);
                    }
                }
            }
        }
    }
    if (has_fires) {
        auto splitmix64 = [](std::uint64_t x) -> std::uint64_t {
            x += 0x9E3779B97F4A7C15ULL;
            x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
            x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
            return x ^ (x >> 31);
        };
        const bool have_auth_fire =
            (auth_fire_lg != nullptr && !auth_fire_lg->frames.empty()) &&
            (auth_fire_sm != nullptr && !auth_fire_sm->frames.empty());
        const bool have_auth_smoke =
            (auth_fire_smoke != nullptr && !auth_fire_smoke->frames.empty());
        for (const auto& bf : world->extension_rules().fires.fires) {
            if (!original_fire) {
                break; // append_burning_buildings draws them
            }
            const sim::Building* b = world->find_building(bf.building);
            if (b == nullptr) {
                continue;
            }
            const auto* bt = world->types().find(b->type);
            const auto [fw, fh] = bt != nullptr
                                      ? sim::footprint(*bt, b->rotation)
                                      : std::pair<std::uint32_t, std::uint32_t>{2u, 2u};
            const sim::FixedPos center_fp{
                static_cast<std::int32_t>(b->x * 256 + static_cast<int>(fw) * 128),
                static_cast<std::int32_t>(b->y * 256 + static_cast<int>(fh) * 128)};
            const auto [cx, cy] = to_view(center_fp);
            if (view_box && (cx < (*view_box)[0] - 8.0 || cx > (*view_box)[2] + 8.0 ||
                             cy < (*view_box)[1] - 8.0 || cy > (*view_box)[3] + 8.0)) {
                continue;
            }
            const std::uint64_t h0 = splitmix64(
                bf.building.v ^ (static_cast<std::uint64_t>(b->x) * std::uint64_t{73856093}) ^
                (static_cast<std::uint64_t>(b->y) * std::uint64_t{19349663}));
            const float inten = std::clamp(static_cast<float>(bf.intensity) / 100.0f, 0.25f, 1.0f);
            const float spread_x = std::min(0.65f, static_cast<float>(fw) * 0.16f);
            const float spread_y = std::min(0.65f, static_cast<float>(fh) * 0.16f);

            // 1. Billowing smoke strictly BEHIND flames (negative x+y bias so pack_ships sorts
            //    smoke behind flames and never blinks flames out; decorative=false avoids hot
            //    atlas eviction dropouts).
            if (have_auth_smoke) {
                const std::size_t n_sm = auth_fire_smoke->frames.size();
                const std::uint64_t sm_step = 65u + (h0 % 25u); // 65..89 ms/frame per building
                const std::size_t sm_idx =
                    static_cast<std::size_t>(((ambient_ms + (h0 >> 12)) / sm_step) % n_sm);
                emit_lifted(auth_fire_smoke->frames[sm_idx], cx - 0.18f, cy - 0.18f, 22.0f, false,
                            /*decorative=*/false);
            } else if (!vfx_fire_smokes_.empty()) {
                const std::uint64_t sm_period = 1550u + (h0 % 550u);
                for (std::size_t si = 0; si < 3u; ++si) {
                    const std::uint64_t cycle =
                        (ambient_ms + (h0 >> 8) + si * (sm_period / 3u)) % sm_period;
                    const std::size_t fi = std::min<std::size_t>(
                        vfx_fire_smokes_.size() - 1, (cycle * vfx_fire_smokes_.size()) / sm_period);
                    const float u = static_cast<float>(cycle) / static_cast<float>(sm_period);
                    emit_lifted(vfx_fire_smokes_[fi], cx - 0.20f - u * 0.10f,
                                cy - 0.20f - u * 0.10f, 36.0f + u * 64.0f, false,
                                /*decorative=*/false);
                }
            }

            // 2. Authentic Anno 1503 fire animations (1596 large + 1598 smaller tongues) with
            //    per-building de-synced phase, speed, and footprint-aware offsets!
            if (have_auth_fire) {
                const std::size_t n_lg = auth_fire_lg->frames.size();
                const std::size_t n_sm = auth_fire_sm->frames.size();
                const std::uint64_t lg_step = 55u + ((h0 >> 4) % 22u);
                const std::size_t lg_idx =
                    static_cast<std::size_t>(((ambient_ms + (h0 >> 16)) / lg_step) % n_lg);
                emit_lifted(auth_fire_lg->frames[lg_idx], cx + 0.04f, cy + 0.04f, 12.0f, false,
                            /*decorative=*/false);
                const int extra_tongues = (fw >= 3u || fh >= 3u) ? (inten > 0.55f ? 2 : 1) : 1;
                for (int ti = 0; ti < extra_tongues; ++ti) {
                    const std::uint64_t ht = splitmix64(h0 + static_cast<std::uint64_t>(ti + 1) * 31u);
                    const float ox = (ti == 0 ? -spread_x : spread_x) * (0.6f + 0.4f * static_cast<float>(ht & 7u) / 7.0f);
                    const float oy = (ti == 0 ? spread_y * 0.7f : -spread_y * 0.5f);
                    const std::uint64_t sm_step = 50u + ((ht >> 6) % 24u);
                    const std::size_t sm_idx =
                        static_cast<std::size_t>(((ambient_ms + (ht >> 14)) / sm_step) % n_sm);
                    emit_lifted(auth_fire_sm->frames[sm_idx], cx + ox + 0.08f, cy + oy + 0.08f,
                                10.0f + static_cast<float>(ti) * 4.0f, false, /*decorative=*/false);
                }
            } else if (!vfx_fire_flames_.empty()) {
                for (int ti = 0; ti < 3; ++ti) {
                    const std::uint64_t ht = splitmix64(h0 + static_cast<std::uint64_t>(ti) * 19u);
                    const std::uint64_t f_step = 95u + (ht % 45u);
                    const std::size_t fi =
                        static_cast<std::size_t>(((ambient_ms + (ht >> 10)) / f_step) %
                                                 vfx_fire_flames_.size());
                    const float ox = (ti == 0 ? 0.04f : (ti == 1 ? -spread_x : spread_x));
                    const float oy = (ti == 0 ? 0.04f : (ti == 1 ? spread_y * 0.6f : -spread_y * 0.4f));
                    const float sway =
                        2.0f * static_cast<float>(std::sin(static_cast<double>(ambient_ms + (ht & 1023u)) * 0.008));
                    emit_lifted(vfx_fire_flames_[fi], cx + ox, cy + oy, 18.0f + sway, false,
                                /*decorative=*/false);
                }
            }
        }
    }
}

const FigureLayer::IslandWildlifeCache&
FigureLayer::ensure_island_wildlife(const sim::World& world, const sim::Island& isl) {
    if (last_wildlife_world_ != &world) {
        wildlife_cache_.clear();
        last_wildlife_world_ = &world;
    }
    const sim::TileRect r = isl.rect();
    const std::size_t bldg_cnt = count_island_buildings(isl);
    const std::uint64_t tick = world.clock().tick();
    const sim::TileLayer& tl = isl.tiles;
    IslandWildlifeCache& cache = wildlife_cache_[isl.index.v];
    const bool same_island =
        cache.terrain == isl.terrain.get() && cache.rect.x0 == r.x0 && cache.rect.y0 == r.y0 &&
        cache.rect.w == r.w && cache.rect.h == r.h && cache.climate == isl.climate &&
        cache.stamps.size() == tl.walk_stamps().size() && !cache.stamps.empty();
    if (same_island && !cache.reading && cache.next_serial == isl.next_serial &&
        cache.building_count == bldg_cnt &&
        (cache.walk_writes == tl.walk_writes() ||
         (tick >= cache.last_check_tick && tick < cache.last_check_tick + 2000u))) {
        return cache; // a new building counts at once, growing crops and trees every four seconds
    }
    cache.next_serial = isl.next_serial;
    cache.building_count = bldg_cnt;
    cache.last_check_tick = tick;
    cache.walk_writes = tl.walk_writes();

    const int w = static_cast<int>(r.w);
    const int h = static_cast<int>(r.h);
    const std::size_t total = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    if (!same_island) {
        cache.terrain = isl.terrain.get();
        cache.rect = r;
        cache.climate = isl.climate;
        cache.changed = true;
        cache.animals.clear();
        cache.stamps.assign(tl.walk_stamps().size(), 0u); // no chunk has this one: all are read
        cache.ground.assign(total, 0u);
    }
    if (r.w < 16u || r.h < 16u) {
        return cache;
    }

    // 1. What each tile is to an animal, one bit a kind. Only the chunks whose tiles changed are
    //    read again, and a change that leaves every bit alone (a crop growing) moves no animal.
    //    A whole island new in view is read over several pictures, so none of them comes late.
    enum : std::uint8_t { kShut = 1, kRough = 2, kRoad = 4, kRiver = 8, kHouse = 16, kTree = 32 };
    const auto& types = world.types();
    const auto& layout = world.config().layout;
    const auto vgrid = sim::VertexGrid::of(isl);
    if (ground_types_ != &types) {
        ground_types_ = &types;
        ground_of_type_.clear();
    }
    auto type_ground = [&](std::uint32_t obj) -> std::uint8_t {
        if (obj == 0u) {
            return 0u;
        }
        constexpr std::uint8_t kUnread = 0xFFu;
        if (obj >= ground_of_type_.size()) {
            if (obj > 0xFFFFu) {
                return 0u;
            }
            ground_of_type_.resize(obj + 1u, kUnread);
        }
        std::uint8_t& g = ground_of_type_[obj];
        if (g == kUnread) {
            g = 0u;
            if (obj >= 2701u && obj <= 2707u) {
                g = kRiver;
            } else if (const sim::BuildingType* bt = types.find(sim::TypeId{obj}); bt != nullptr) {
                if (layout.list_for(bt->prodtype).has_value()) {
                    g |= kHouse;
                }
                if ((bt->flags_word & sim::kRoadFlag) != 0u || sim::is_land_road(*bt) ||
                    sim::is_road_ramp(*bt) || sim::is_road_pier(*bt)) {
                    g |= kRoad;
                }
                if (sim::is_hunt_tree(*bt, &types)) {
                    g |= kTree;
                }
            }
        }
        return g;
    };
    auto read_tile = [&](int lx, int ly) -> std::uint8_t {
        const std::int32_t wx = r.x0 + lx;
        const std::int32_t wy = r.y0 + ly;
        const sim::Slot ti = isl.tile_index(wx, wy);
        if (ti == sim::kNoSlot) {
            return kShut | kRough;
        }
        std::uint8_t g = type_ground(tl.object(ti));
        if (lx < 3 || ly < 3 || lx >= w - 3 || ly >= h - 3) {
            g |= kShut;
        }
        const std::uint16_t wc = tl.walk_code(ti);
        if ((tl.walk_mask(ti) & 0x1ffu) == 0x1ffu || wc == 3u) {
            g |= kShut;
        }
        if (wc == 0u) {
            g |= kRoad;
        }
        if (vgrid.ok()) {
            const auto h00 = vgrid.at(wx, wy);
            const auto h10 = vgrid.at(wx + 1, wy);
            const auto h01 = vgrid.at(wx, wy + 1);
            const auto h11 = vgrid.at(wx + 1, wy + 1);
            if (!h00 || !h10 || !h01 || !h11) {
                g |= kRough;
            } else {
                const std::uint8_t lo_h = std::min({*h00, *h10, *h01, *h11});
                const std::uint8_t hi_h = std::max({*h00, *h10, *h01, *h11});
                if (lo_h < 32u || hi_h >= 64u || static_cast<unsigned>(hi_h - lo_h) > 16u) {
                    g |= kRough;
                }
            }
        } else if (isl.terrain && ti < isl.terrain->height.size() &&
                   isl.terrain->height[ti] < 32u) {
            g |= kRough;
        }
        return g;
    };
    int chunks_left = async_only_ ? 12 : std::numeric_limits<int>::max();
    const int edge = static_cast<int>(tl.chunk_edge());
    for (std::size_t k = 0; k < cache.stamps.size(); ++k) {
        if (cache.stamps[k] == tl.walk_stamps()[k]) {
            continue;
        }
        cache.reading = chunks_left-- == 0;
        if (cache.reading) {
            return cache;
        }
        cache.stamps[k] = tl.walk_stamps()[k];
        const int x0 = static_cast<int>(k % tl.chunks_x()) * edge;
        const int y0 = static_cast<int>(k / tl.chunks_x()) * edge;
        for (int ly = y0; ly < std::min(h, y0 + edge); ++ly) {
            for (int lx = x0; lx < std::min(w, x0 + edge); ++lx) {
                std::uint8_t& g = cache.ground[static_cast<std::size_t>(ly) *
                                                   static_cast<std::size_t>(w) +
                                               static_cast<std::size_t>(lx)];
                const std::uint8_t now = read_tile(lx, ly);
                cache.changed = cache.changed || now != g;
                g = now;
            }
        }
    }
    if (!std::exchange(cache.changed, false)) {
        return cache;
    }

    // Keep wildlife strictly clear of coastlines/cliffs (rad 1), roads (rad 1), rivers (rad 2),
    // and town building footprints (rad 3 = 4 tiles clear, allowing scenic forest-edge herds
    // near towns without ever entering yards or clipping walls).
    std::vector<std::uint8_t> blocked(total, 0u); // 0: an animal may stand there
    std::vector<std::uint8_t> rows(total);
    for (std::size_t i = 0; i < total; ++i) {
        blocked[i] = cache.ground[i] & kShut;
    }
    auto keep_clear = [&](std::uint8_t kinds, int rad) {
        // Along the rows, then across them: plain loops over bytes, which the compiler vectorises.
        const std::size_t width = static_cast<std::size_t>(w);
        std::fill(rows.begin(), rows.end(), std::uint8_t{0});
        for (int ly = 0; ly < h; ++ly) {
            const std::uint8_t* src = &cache.ground[static_cast<std::size_t>(ly) * width];
            std::uint8_t* dst = &rows[static_cast<std::size_t>(ly) * width];
            for (int d = -rad; d <= rad; ++d) {
                const int x1 = std::min(w, w - d);
                for (int lx = std::max(0, -d); lx < x1; ++lx) {
                    dst[lx] |= static_cast<std::uint8_t>(src[lx + d] & kinds);
                }
            }
        }
        for (int ly = 0; ly < h; ++ly) {
            std::uint8_t* dst = &blocked[static_cast<std::size_t>(ly) * width];
            for (int yy = std::max(0, ly - rad); yy <= std::min(h - 1, ly + rad); ++yy) {
                const std::uint8_t* src = &rows[static_cast<std::size_t>(yy) * width];
                for (int lx = 0; lx < w; ++lx) {
                    dst[lx] |= src[lx];
                }
            }
        }
    };
    keep_clear(kRough | kRoad, 1);
    keep_clear(kRiver, 2);
    keep_clear(kHouse, 3);

    // 2. Forest habitat: at least 2 tree tiles in the 3x3 neighborhood.
    auto is_forest = [&](int lx, int ly) {
        int trees = 0;
        for (int yy = ly - 1; yy <= ly + 1; ++yy) {
            for (int xx = lx - 1; xx <= lx + 1; ++xx) {
                trees += (cache.ground[static_cast<std::size_t>(yy) * static_cast<std::size_t>(w) +
                                       static_cast<std::size_t>(xx)] &
                          kTree) != 0
                             ? 1
                             : 0;
            }
        }
        return trees >= 2;
    };
    cache.animals.clear();

    auto is_walk = [&](int lx, int ly) -> bool {
        return lx >= 0 && ly >= 0 && lx < w && ly < h &&
               blocked[static_cast<std::size_t>(ly) * static_cast<std::size_t>(w) +
                       static_cast<std::size_t>(lx)] == 0u;
    };
    auto seg_walk = [&](int x0, int y0, int x1, int y1) -> bool {
        const int steps = std::max(std::abs(x1 - x0), std::abs(y1 - y0));
        if (steps <= 0) {
            return is_walk(x1, y1);
        }
        const int samples = steps * 2;
        for (int s = 1; s <= samples; ++s) {
            const int sx = x0 + ((x1 - x0) * s + (x1 >= x0 ? samples / 2 : -samples / 2)) / samples;
            const int sy = y0 + ((y1 - y0) * s + (y1 >= y0 ? samples / 2 : -samples / 2)) / samples;
            if (!is_walk(sx, sy)) {
                return false;
            }
        }
        return true;
    };

    const auto raw_species = ambient_wildlife_species(static_cast<std::uint8_t>(isl.climate));
    std::vector<std::uint32_t> species;
    species.reserve(raw_species.size());
    for (const std::uint32_t sid : raw_species) {
        if (types.find_figure_type(sid) != nullptr) {
            species.push_back(sid);
        }
    }
    if (species.empty()) {
        return cache;
    }

    // 3. Deterministically seed lush climate-matched grazing herds (~3x denser than legacy sim
    //    wildlife, capped at 320 per large island, zero sim/MP cost).
    const std::uint32_t target = std::clamp<std::uint32_t>((r.w * r.h) / 22u, 90u, 320u);
    std::vector<std::uint8_t> herd_used(total, 0u);
    cache.animals.reserve(target);

    auto build_animal = [&](std::uint32_t kind, int lx, int ly, std::uint64_t seed) {
        AmbientAnimal a;
        a.kind = kind;
        a.seed = static_cast<std::uint32_t>(seed);
        a.pts[0] = {static_cast<float>(r.x0 + lx) + 0.5f, static_cast<float>(r.y0 + ly) + 0.5f};
        a.count = 1u;
        const bool pred = is_ambient_predator(kind);
        a.speed = (pred ? 0.85f : 0.60f) + 0.05f * static_cast<float>(seed % 5u);
        a.idle_sec = (pred ? 2.4f : 3.6f) + 0.6f * static_cast<float>((seed >> 8) % 6u);
        a.phase_sec = static_cast<float>((seed >> 16) % 240u) * 0.25f;

        // Build a verified 3..4 waypoint closed grazing loop strictly on walkable tiles.
        int cur_x = lx;
        int cur_y = ly;
        const int want_pts = 3 + static_cast<int>((seed >> 24) & 1u);
        for (int p = 1; p < want_pts; ++p) {
            for (int tries = 0; tries < 10; ++tries) {
                const std::uint64_t mh = ambient_mix(seed, static_cast<std::uint64_t>(p * 17 + tries),
                                                     static_cast<std::uint64_t>(isl.index.v));
                const int ox = static_cast<int>(mh % 9u) - 4;
                const int oy = static_cast<int>((mh >> 8) % 9u) - 4;
                if (std::abs(ox) + std::abs(oy) < 2) {
                    continue;
                }
                const int nx = lx + ox;
                const int ny = ly + oy;
                if (seg_walk(cur_x, cur_y, nx, ny) &&
                    (p + 1 < want_pts || seg_walk(nx, ny, lx, ly))) {
                    a.pts[a.count++] = {static_cast<float>(r.x0 + nx) + 0.5f,
                                        static_cast<float>(r.y0 + ny) + 0.5f};
                    cur_x = nx;
                    cur_y = ny;
                    break;
                }
            }
        }
        // Guarantee closing edge back to pts[0] is walkable; otherwise drop back to pts[0].
        if (a.count > 1u && !seg_walk(cur_x, cur_y, lx, ly)) {
            a.count = 1u;
        }
        cache.animals.push_back(a);
    };

    const std::uint32_t max_attempts = 1600u;
    const std::uint32_t forest_cutoff = 1040u;
    const std::array<std::pair<int, int>, 12> kHerdOffsets = {{
        {2, 0}, {-2, 0}, {0, 2}, {0, -2}, {2, 1}, {-2, -1},
        {1, -2}, {-1, 2}, {3, 1}, {-3, -1}, {1, 3}, {-1, -3},
    }};
    for (std::uint32_t attempt = 0; attempt < max_attempts && cache.animals.size() < target;
         ++attempt) {
        const std::uint64_t hv = ambient_mix(
            static_cast<std::uint64_t>(isl.index.v) * 131u + static_cast<std::uint64_t>(r.x0),
            static_cast<std::uint64_t>(r.y0) * 17u + static_cast<std::uint64_t>(isl.climate),
            static_cast<std::uint64_t>(attempt) * 313u + 19u);
        const int lx = 3 + static_cast<int>(hv % static_cast<std::uint64_t>(std::max(1, w - 6)));
        const int ly =
            3 + static_cast<int>((hv >> 16) % static_cast<std::uint64_t>(std::max(1, h - 6)));
        const std::size_t idx = static_cast<std::size_t>(ly) * static_cast<std::size_t>(w) +
                                static_cast<std::size_t>(lx);
        if (blocked[idx] != 0u || herd_used[idx]) {
            continue;
        }
        const bool prefer_forest = (attempt < forest_cutoff) && (isl.climate <= 4u);
        if (prefer_forest && !is_forest(lx, ly)) {
            continue;
        }
        const std::uint32_t kind = species[(hv >> 32) % species.size()];
        // Mark 3-tile herd spacing radius in O(1) grid instead of O(N) linear scan.
        for (int dy = -3; dy <= 3; ++dy) {
            const int yy = ly + dy;
            if (yy < 0 || yy >= h) continue;
            for (int dx = -3; dx <= 3; ++dx) {
                const int xx = lx + dx;
                if (xx >= 0 && xx < w) {
                    herd_used[static_cast<std::size_t>(yy) * static_cast<std::size_t>(w) +
                              static_cast<std::size_t>(xx)] = 1u;
                }
            }
        }
        build_animal(kind, lx, ly, hv);
        // Herbivores graze in natural herds of 3-5; predators travel solo or in pairs.
        const std::uint32_t extra =
            is_ambient_predator(kind)
                ? static_cast<std::uint32_t>((hv >> 48) % 2u)
                : (2u + static_cast<std::uint32_t>((hv >> 48) % 3u));
        std::uint32_t added = 0;
        for (std::size_t k = 0;
             k < kHerdOffsets.size() && added < extra && cache.animals.size() < target; ++k) {
            const auto [ox, oy] = kHerdOffsets[(k + static_cast<std::size_t>(hv & 15u)) %
                                               kHerdOffsets.size()];
            const int hx = lx + ox;
            const int hy = ly + oy;
            if (!is_walk(hx, hy)) {
                continue;
            }
            build_animal(kind, hx, hy, ambient_mix(hv, static_cast<std::uint64_t>(k + 1u), 73u));
            ++added;
        }
    }
    return cache;
}

void FigureLayer::append_ambient_land_wildlife(std::vector<render::UnitSprite>& out,
                                               const render::Scene* scene, const sim::World* world,
                                               std::uint64_t now_ms, std::uint8_t cam_rot) {
    if (world == nullptr || scene == nullptr) {
        return;
    }
    // Automatic LOD at zoomed-out overview scales: sub-pixel animals skip cleanly.
    std::size_t stride = 1u;
    if (view_box) {
        const double span =
            std::max((*view_box)[2] - (*view_box)[0], (*view_box)[3] - (*view_box)[1]);
        if (span > 240.0) {
            return;
        }
        if (span > 150.0) {
            stride = 2u;
        }
    }
    const int ww = static_cast<int>(world->settings().world_width);
    const int wh = static_cast<int>(world->settings().world_height);
    const double t_sec = static_cast<double>(now_ms) * 0.001;

    for (const auto& isl_opt : world->islands()) {
        if (!isl_opt.has_value()) {
            continue;
        }
        const sim::Island& isl = *isl_opt;
        const sim::TileRect r = isl.rect();
        if (r.w < 16u || r.h < 16u ||
            !island_intersects_view(r, 2.0, ww, wh, cam_rot, view_box)) {
            continue;
        }
        const IslandWildlifeCache& cache = ensure_island_wildlife(*world, isl);
        for (std::size_t i = 0; i < cache.animals.size(); i += stride) {
            const AmbientAnimal& a = cache.animals[i];
            double wx = a.pts[0].first;
            double wy = a.pts[0].second;
            double vx = 1.0;
            double vy = 0.0;
            FigureAction act = FigureAction::Idle;
            if (a.count > 1u) {
                double seg_dur[4]{};
                double seg_tot = 0.0;
                for (std::uint8_t s = 0; s < a.count; ++s) {
                    const auto& p0 = a.pts[s];
                    const auto& p1 = a.pts[(s + 1u) % a.count];
                    const double dx = static_cast<double>(p1.first - p0.first);
                    const double dy = static_cast<double>(p1.second - p0.second);
                    const double walk_s =
                        std::max(0.5, std::hypot(dx, dy) / std::max(0.1, static_cast<double>(a.speed)));
                    seg_dur[s] = walk_s + static_cast<double>(a.idle_sec);
                    seg_tot += seg_dur[s];
                }
                double u = std::fmod(t_sec + static_cast<double>(a.phase_sec), seg_tot);
                if (u < 0.0) {
                    u += seg_tot;
                }
                for (std::uint8_t s = 0; s < a.count; ++s) {
                    if (u <= seg_dur[s] || s + 1u == a.count) {
                        const auto& p0 = a.pts[s];
                        const auto& p1 = a.pts[(s + 1u) % a.count];
                        const double dx = static_cast<double>(p1.first - p0.first);
                        const double dy = static_cast<double>(p1.second - p0.second);
                        const double walk_s = seg_dur[s] - static_cast<double>(a.idle_sec);
                        if (u < walk_s && walk_s > 1e-4) {
                            const double frac = u / walk_s;
                            wx = static_cast<double>(p0.first) + dx * frac;
                            wy = static_cast<double>(p0.second) + dy * frac;
                            vx = dx;
                            vy = dy;
                            act = FigureAction::Walk;
                        } else {
                            wx = static_cast<double>(p1.first);
                            wy = static_cast<double>(p1.second);
                            vx = dx;
                            vy = dy;
                            act = FigureAction::Idle;
                        }
                        break;
                    }
                    u -= seg_dur[s];
                }
            } else {
                // Stationary grazer: gently shifts facing based on seed.
                const double ang = static_cast<double>(a.seed % 16u) * 0.39269908;
                vx = -std::cos(ang);
                vy = std::sin(ang);
            }
            const auto [vbx, vby] =
                (cam_rot & 3u) != 0u ? world_to_view_pt(wx, wy, ww, wh, cam_rot)
                                     : std::pair<double, double>{wx, wy};
            if (view_box && (vbx < (*view_box)[0] || vby < (*view_box)[1] ||
                             vbx > (*view_box)[2] || vby > (*view_box)[3])) {
                continue;
            }
            const AnimSet* anim = ensure_loaded(a.kind, act, 0u, 0u);
            if (anim == nullptr || anim->frames.empty()) {
                continue;
            }
            const std::uint8_t dir16 = world_to_view_dir16(dir16_from_vel(vx, vy), cam_rot);
            const std::uint32_t facing_idx =
                static_cast<std::uint32_t>((static_cast<std::uint32_t>(dir16) * anim->facings) / 16u) %
                anim->facings;
            const std::uint32_t step =
                anim->frames_per_facing > 1u
                    ? static_cast<std::uint32_t>((now_ms + static_cast<std::uint64_t>(a.seed) * 113u) /
                                                 anim->frame_ms) %
                          anim->frames_per_facing
                    : 0u;
            render::UnitSprite sp = anim->frames[facing_idx * anim->frames_per_facing + step];
            sp.x = static_cast<float>(vbx);
            sp.y = static_cast<float>(vby);
            sp.z = scene->walkable_height(sp.x, sp.y);
            sp.depth_test = true;
            out.push_back(std::move(sp));
        }
    }
}

void FigureLayer::append_ambient_birds(std::vector<render::UnitSprite>& out,
                                       const render::Scene* scene, const sim::World* world,
                                       std::uint64_t now_ms, std::uint8_t cam_rot) {
    if (world == nullptr || scene == nullptr) {
        return;
    }
    bool leaders_only = false;
    if (view_box) {
        const double span =
            std::max((*view_box)[2] - (*view_box)[0], (*view_box)[3] - (*view_box)[1]);
        if (span > 280.0) {
            return;
        }
        leaders_only = (span > 170.0);
    }
    const int ww = static_cast<int>(world->settings().world_width);
    const int wh = static_cast<int>(world->settings().world_height);
    const double t_sec = static_cast<double>(now_ms) * 0.001;
    for (const auto& isl_opt : world->islands()) {
        if (!isl_opt.has_value()) {
            continue;
        }
        const sim::Island& isl = *isl_opt;
        const sim::TileRect r = isl.rect();
        if (r.w < 16u || r.h < 16u ||
            !island_intersects_view(r, 14.0, ww, wh, cam_rot, view_box)) {
            continue;
        }
        // ~2.5x-3x bird density grouped into natural flocks of 2-3 wheeling over localized
        // coastal bays & inland forest sectors so 4-10 birds are regularly in zoom-0/1 view.
        const std::uint32_t flocks = std::clamp<std::uint32_t>((r.w + r.h) / 5u, 14u, 36u);
        const double cx = static_cast<double>(r.x0) + static_cast<double>(r.w) * 0.5;
        const double cy = static_cast<double>(r.y0) + static_cast<double>(r.h) * 0.5;
        for (std::uint32_t f = 0; f < flocks; ++f) {
            const bool coastal = (f % 2u) == 0u;
            const std::uint32_t seed = isl.index.v * 73u + f * 37u + 11u;
            // Distribute localized orbit centers around coastal rim or island interior sectors.
            const double sec_ang = static_cast<double>(f) * 2.39996323 +
                                   static_cast<double>(seed % 31u) * 0.04;
            const double anchor_r = coastal ? 0.36 : (0.10 + 0.16 * static_cast<double>((seed / 5u) % 3u) * 0.5);
            const double fcx = cx + static_cast<double>(r.w) * anchor_r * std::cos(sec_ang);
            const double fcy = cy + static_cast<double>(r.h) * anchor_r * std::sin(sec_ang);
            const double rx = (coastal ? 11.0 : 8.5) + static_cast<double>(seed % 7u);
            const double ry = (coastal ? 10.0 : 8.0) + static_cast<double>((seed / 3u) % 7u);
            const double omega =
                (coastal ? 0.14 : 0.17) * ((f & 1u) ? 1.0 : -1.0) * (0.85 + 0.06 * (seed % 5u));
            const double phase = static_cast<double>(seed % 628u) * 0.01;
            const double ang = phase + t_sec * omega;
            const double lx = fcx + rx * std::cos(ang) + 2.0 * std::sin(ang * 2.0);
            const double ly = fcy + ry * std::sin(ang);
            const double vx = -rx * omega * std::sin(ang) + 4.0 * omega * std::cos(ang * 2.0);
            const double vy = ry * omega * std::cos(ang);
            const double spd = std::max(0.01, std::hypot(vx, vy));
            const double fx_dir = vx / spd;
            const double fy_dir = vy / spd;
            const double rx_dir = -fy_dir;
            const double ry_dir = fx_dir;

            const std::uint32_t flock_size =
                leaders_only ? 1u : (2u + (seed % 2u)); // 2-3 birds per flock
            const std::uint32_t bkind =
                coastal ? 513u : bird_kind_for_climate(static_cast<std::uint8_t>(isl.climate), f);
            const AnimSet* anim = nullptr;
            for (std::uint32_t m = 0; m < flock_size; ++m) {
                const double back = (m == 0u) ? 0.0 : (1.25 * static_cast<double>(m));
                const double side =
                    (m == 0u) ? 0.0 : (((m & 1u) ? 1.0 : -1.0) * (0.95 + 0.35 * static_cast<double>(m)));
                const double bx = lx - fx_dir * back + rx_dir * side;
                const double by = ly - fy_dir * back + ry_dir * side;
                const auto [vbx, vby] =
                    (cam_rot & 3u) != 0u ? world_to_view_pt(bx, by, ww, wh, cam_rot)
                                         : std::pair<double, double>{bx, by};
                if (view_box && (vbx < (*view_box)[0] || vby < (*view_box)[1] ||
                                 vbx > (*view_box)[2] || vby > (*view_box)[3])) {
                    continue;
                }
                if (anim == nullptr) {
                    anim = ensure_loaded(bkind, FigureAction::Walk, 0u, 1u);
                    if (anim == nullptr || anim->frames.empty()) {
                        break;
                    }
                }
                const std::uint8_t dir16 = world_to_view_dir16(dir16_from_vel(vx, vy), cam_rot);
                const std::uint32_t facing_idx =
                    static_cast<std::uint32_t>((static_cast<std::uint32_t>(dir16) * anim->facings) /
                                               16u) %
                    anim->facings;
                const std::uint32_t step =
                    static_cast<std::uint32_t>((now_ms + (seed + m * 23u) * 137u) / anim->frame_ms) %
                    anim->frames_per_facing;
                render::UnitSprite sp = anim->frames[facing_idx * anim->frames_per_facing + step];
                sp.x = static_cast<float>(vbx);
                sp.y = static_cast<float>(vby);
                sp.z = scene->ground_height(sp.x, sp.y);
                out.push_back(std::move(sp));
            }
        }
    }
}

void FigureLayer::append_ambient_marine_wildlife(std::vector<render::UnitSprite>& out,
                                                 const render::Scene* scene,
                                                 const sim::World* world, std::uint64_t now_ms,
                                                 std::uint8_t cam_rot) {
    if (world == nullptr || scene == nullptr) {
        return;
    }
    if (view_box) {
        const double span =
            std::max((*view_box)[2] - (*view_box)[0], (*view_box)[3] - (*view_box)[1]);
        if (span > 900.0) {
            return;
        }
    }
    const int ww = static_cast<int>(world->settings().world_width);
    const int wh = static_cast<int>(world->settings().world_height);
    if (ww <= 32 || wh <= 32) {
        return;
    }
    const double t_sec = static_cast<double>(now_ms) * 0.001;
    std::vector<sim::TileRect> island_rects;
    bool rects_built = false;
    auto in_open_ocean = [&](double wx, double wy) -> bool {
        if (wx < 8.0 || wy < 8.0 || wx > ww - 8.0 || wy > wh - 8.0) {
            return false;
        }
        if (!rects_built) {
            island_rects.reserve(world->islands().size());
            for (const auto& opt : world->islands()) {
                if (opt.has_value()) {
                    island_rects.push_back(opt->rect());
                }
            }
            rects_built = true;
        }
        for (const sim::TileRect& ir : island_rects) {
            const double x0 = static_cast<double>(ir.x0);
            const double y0 = static_cast<double>(ir.y0);
            if (wx >= x0 - 4.0 && wx <= x0 + static_cast<double>(ir.w) + 4.0 &&
                wy >= y0 - 4.0 && wy <= y0 + static_cast<double>(ir.h) + 4.0) {
                return false;
            }
        }
        return true;
    };
    for (const auto& isl_opt : world->islands()) {
        if (!isl_opt.has_value()) {
            continue;
        }
        const sim::Island& isl = *isl_opt;
        const sim::TileRect r = isl.rect();
        if (r.w < 16u || r.h < 16u ||
            !island_intersects_view(r, 30.0, ww, wh, cam_rot, view_box)) {
            continue;
        }
        // 8 open-ocean marine pods around visible islands' sea channels; view_box culled BEFORE
        // ocean-collision checks and animation lookups.
        for (std::uint32_t m = 0; m < 8u; ++m) {
            const std::uint32_t seed = isl.index.v * 97u + m * 41u + 19u;
            const double base_ang = (static_cast<double>(m) * 0.78539816) +
                                    static_cast<double>(seed % 100u) * 0.012;
            const double rad_x = static_cast<double>(r.w) * 0.5 + 11.0 + static_cast<double>(seed % 12u);
            const double rad_y = static_cast<double>(r.h) * 0.5 + 11.0 + static_cast<double>((seed / 7u) % 12u);
            const double acx = static_cast<double>(r.x0) + static_cast<double>(r.w) * 0.5 +
                               rad_x * std::cos(base_ang);
            const double acy = static_cast<double>(r.y0) + static_cast<double>(r.h) * 0.5 +
                               rad_y * std::sin(base_ang);
            const double orbit_rx = 4.5 + static_cast<double>(seed % 4u);
            const double orbit_ry = 3.5 + static_cast<double>((seed / 3u) % 4u);
            const double omega = 0.055 * ((m & 1u) ? 1.0 : -1.0);
            const double ang = static_cast<double>(seed % 628u) * 0.01 + t_sec * omega;
            const double mx = acx + orbit_rx * std::cos(ang);
            const double my = acy + orbit_ry * std::sin(ang);
            const auto [vmx, vmy] =
                (cam_rot & 3u) != 0u ? world_to_view_pt(mx, my, ww, wh, cam_rot)
                                     : std::pair<double, double>{mx, my};
            if (view_box && (vmx < (*view_box)[0] || vmy < (*view_box)[1] ||
                             vmx > (*view_box)[2] || vmy > (*view_box)[3])) {
                continue;
            }
            if (!in_open_ocean(acx, acy) || !in_open_ocean(mx, my)) {
                continue;
            }
            const std::uint32_t mkind =
                marine_kind_for_climate(static_cast<std::uint8_t>(isl.climate), m);
            const AnimSet* anim = ensure_loaded(mkind, FigureAction::Walk, 0u, 0u);
            if (anim == nullptr || anim->frames.empty()) {
                continue;
            }
            const double vx = -orbit_rx * omega * std::sin(ang);
            const double vy = orbit_ry * omega * std::cos(ang);
            const std::uint8_t dir16 = world_to_view_dir16(dir16_from_vel(vx, vy), cam_rot);
            const std::uint32_t facing_idx =
                static_cast<std::uint32_t>((static_cast<std::uint32_t>(dir16) * anim->facings) / 16u) %
                anim->facings;
            const std::uint32_t step =
                static_cast<std::uint32_t>((now_ms + seed * 193u) / std::max<std::uint32_t>(anim->frame_ms, 80u)) %
                anim->frames_per_facing;
            render::UnitSprite sp = anim->frames[facing_idx * anim->frames_per_facing + step];
            sp.x = static_cast<float>(vmx);
            sp.y = static_cast<float>(vmy);
            sp.z = std::nullopt;
            sp.depth_test = true;
            sp.submerged_marine = true;
            out.push_back(std::move(sp));
        }
    }
}

std::vector<render::UnitSprite>
FigureLayer::build_sprites(const std::vector<LiveFigureSnapshot>& figs,
                           std::span<const sim::FigureId> selected_ids, sim::PlayerId local_player,
                           const render::Scene* scene, std::uint64_t now_ms,
                           const sim::World* world, float interp_alpha, std::uint64_t sim_gen,
                           std::uint8_t cam_rot) {
    last_stats_ = FrameStats{};
    published_.clear();
    published_by_id_.clear();
    if (published_by_id_.bucket_count() < figs.size()) {
        published_by_id_.reserve(figs.size());
    }
    ++publish_rev_;
    ensure_rings();
    load_missing(figs);
    const bool rot_changed = (cam_rot != last_cam_rot_);
    if (rot_changed) {
        interp_tracks_.clear();
        ship_headings_.clear();
        last_cam_rot_ = cam_rot;
    }
    // Track exact real-time sim tick rate for smooth sub-tick ship extrapolation at any display Hz.
    double sub_ticks = 0.0;
    if (world != nullptr && now_ms > 0) {
        const std::uint64_t wt = world->clock().tick();
        if (last_tick_ms_ == 0 || wt < last_world_tick_) {
            last_world_tick_ = wt;
            last_tick_ms_ = now_ms;
            last_ambient_ms_ = wt * 2u;
            ticks_per_ms_ = 0.5;
        } else if (wt > last_world_tick_) {
            const std::uint64_t d_tick = wt - last_world_tick_;
            const std::uint64_t d_ms = (now_ms > last_tick_ms_) ? (now_ms - last_tick_ms_) : 0u;
            if (d_ms > 0 && d_ms < 500u && d_tick < 5000u) {
                const double inst = static_cast<double>(d_tick) / static_cast<double>(d_ms);
                ticks_per_ms_ = 0.75 * ticks_per_ms_ + 0.25 * std::clamp(inst, 0.05, 8.0);
            }
            last_world_tick_ = wt;
            last_tick_ms_ = now_ms;
        } else if (now_ms > last_tick_ms_) {
            const std::uint64_t since_ms = now_ms - last_tick_ms_;
            // Stop extrapolating when sim is paused (> 80 ms without a tick advance).
            if (since_ms <= 80u) {
                sub_ticks = std::clamp(static_cast<double>(since_ms) * ticks_per_ms_, 0.0, 25.0);
            }
        }
    }

    auto track_pos = [](const InterpTrack& tr, std::uint64_t t_ms, float fallback_alpha) {
        if (tr.prev == tr.curr) {
            return tr.curr;
        }
        float alpha = fallback_alpha;
        if (t_ms > 0 && tr.start_ms > 0 && tr.duration_ms > 0) {
            const double elapsed =
                (t_ms >= tr.start_ms) ? static_cast<double>(t_ms - tr.start_ms) : 0.0;
            alpha = static_cast<float>(
                std::clamp(elapsed / static_cast<double>(tr.duration_ms), 0.0, 1.0));
        }
        return interpolated_figure_pos(tr.prev, tr.curr, alpha);
    };

    if (sim_gen != 0 && (sim_gen != last_sim_gen_ || rot_changed)) {
        const bool reset_tracks = (last_sim_gen_ == 0 || sim_gen < last_sim_gen_ || rot_changed);
        if (reset_tracks) {
            interp_tracks_.clear();
        }
        for (const auto& f : figs) {
            const std::pair<float, float> cur{static_cast<float>(f.pos.x) / 256.0f,
                                              static_cast<float>(f.pos.y) / 256.0f};
            if (!reset_tracks) {
                if (auto it = interp_tracks_.find(f.id.v); it != interp_tracks_.end()) {
                    InterpTrack& old = it->second;
                    // If this figure was absent on the previous build_sprites sim_gen (e.g. a
                    // resident inside a Tavern/House/Chapel re-emerging at its doorway), SNAP
                    // directly to `cur`; multi-step sim_gen jumps while continuously visible keep gliding.
                    const bool reappeared =
                        (old.last_sim_gen > 0u && old.last_sim_gen != last_sim_gen_);
                    old.last_seen_ms = now_ms;
                    old.last_sim_gen = sim_gen;
                    if (reappeared) {
                        old.prev = cur;
                        old.curr = cur;
                        old.start_ms = now_ms;
                    } else if (cur != old.curr) {
                        const auto start_p = track_pos(old, now_ms, 1.0f);
                        const double raw_dt =
                            (now_ms > old.start_ms && old.start_ms > 0)
                                ? std::clamp(static_cast<double>(now_ms - old.start_ms), 4.0, 320.0)
                                : old.ema_dt_ms;
                        const double ema = 0.80 * old.ema_dt_ms + 0.20 * raw_dt;
                        const std::uint64_t dur = static_cast<std::uint64_t>(
                            std::clamp(std::lround(ema * 1.08), 6l, 300l));
                        old = InterpTrack{start_p, cur, now_ms, dur, ema, now_ms, sim_gen};
                    }
                    continue;
                }
            }
            interp_tracks_.emplace(f.id.v, InterpTrack{cur, cur, now_ms, 100u, 100.0, now_ms, sim_gen});
        }
        // Prune only genuinely stale tracks (> 6s unseen) so frustum panning never resets motion.
        if (now_ms > 6000u) {
            for (auto it = interp_tracks_.begin(); it != interp_tracks_.end();) {
                if (now_ms > it->second.last_seen_ms + 6000u) {
                    it = interp_tracks_.erase(it);
                } else {
                    ++it;
                }
            }
            for (auto it = ship_headings_.begin(); it != ship_headings_.end();) {
                if (now_ms > it->second.last_turn_ms + 30000u &&
                    interp_tracks_.find(it->first) == interp_tracks_.end()) {
                    it = ship_headings_.erase(it);
                } else {
                    ++it;
                }
            }
        }
        last_sim_gen_ = sim_gen;
    }

    // Read-only continuous analytical extrapolation for sailing ships directly from sim::NavMotion:
    // eliminates 10 Hz stepper quantization, stop-start lag, and rubber-banding at 60-240+ Hz.
    auto extrapolate_ship_view_pos = [&](sim::FigureId fid) -> std::optional<std::pair<float, float>> {
        if (world == nullptr) {
            return std::nullopt;
        }
        const sim::Figure* wf = sim::find_figure(world->figures(), fid);
        if (wf == nullptr || !wf->nav.has_value()) {
            return std::nullopt;
        }
        const sim::NavMotion& m = *wf->nav;
        static constexpr double kPosUnitsPerTile = 500.0 * 4294967296.0;
        static constexpr std::array<double, 8> kDx = {-1.0, -1.0, 0.0, 1.0, 1.0, 1.0, 0.0, -1.0};
        static constexpr std::array<double, 8> kDy = {0.0, 1.0, 1.0, 1.0, 0.0, -1.0, -1.0, -1.0};
        static constexpr double kInvSqrt2 = 0.7071067811865475244;
        double pu_x = static_cast<double>(m.pos_u[0]);
        double pu_y = static_cast<double>(m.pos_u[1]);
        const std::uint16_t dt16 =
            static_cast<std::uint16_t>((world->clock().tick() & 0xFFFFu) - m.last);
        const double elapsed_t = (dt16 <= 200u ? static_cast<double>(dt16) : 0.0) + sub_ticks;
        if (m.seg.kind == sim::NavSegKind::Move && m.seg.speed_q32 > 0u && elapsed_t > 0.0) {
            const double rate =
                static_cast<double>(m.seg.speed_q32) * static_cast<double>(m.seg.factor_percent);
            const double budget = elapsed_t * rate;
            const double rem = static_cast<double>(m.seg.remaining_x500);
            const double step0 = std::min(budget, rem);
            const std::uint8_t d0 = m.seg.dir8 & 7u;
            const double s0 = (d0 & 1u) ? kInvSqrt2 : 1.0;
            pu_x += step0 * kDx[d0] * s0;
            pu_y += step0 * kDy[d0] * s0;
            // Spill any leftover sub-visit budget seamlessly into the next move node.
            if (budget > rem && !m.nodes.empty() && m.nodes.front().kind == sim::NavSegKind::Move) {
                const sim::NavNode& nxt = m.nodes.front();
                const double nxt_rate =
                    static_cast<double>(nxt.speed_q32) * static_cast<double>(m.seg.factor_percent);
                if (nxt_rate > 0.0) {
                    const double left_t = (budget - rem) / rate;
                    const double nxt_len = static_cast<double>(nxt.length_q32) * 500.0;
                    const double step1 = std::min(left_t * nxt_rate, nxt_len);
                    const std::uint8_t d1 = nxt.dir8 & 7u;
                    const double s1 = (d1 & 1u) ? kInvSqrt2 : 1.0;
                    pu_x += step1 * kDx[d1] * s1;
                    pu_y += step1 * kDy[d1] * s1;
                }
            }
        }
        const double wx = pu_x / kPosUnitsPerTile;
        const double wy = pu_y / kPosUnitsPerTile;
        if ((cam_rot & 3u) != 0u) {
            const int ww = static_cast<int>(world->settings().world_width);
            const int wh = static_cast<int>(world->settings().world_height);
            const auto [vx, vy] = world_to_view_pt(wx, wy, ww, wh, cam_rot);
            return std::pair<float, float>{static_cast<float>(vx), static_cast<float>(vy)};
        }
        return std::pair<float, float>{static_cast<float>(wx), static_cast<float>(wy)};
    };

    // Pause-aware, MP-synchronized ambient clock (2 ms/tick + smooth sub-tick extrapolation,
    // monotonic across pause): freezes cleanly when paused, scales with game speed, and falls
    // back to wall-clock `now_ms` at tick 0 (static previews / unit tests).
    std::uint64_t ambient_ms = now_ms;
    if (world != nullptr && world->clock().tick() > 0u) {
        const std::uint64_t raw_ms = static_cast<std::uint64_t>(
            std::max(0.0, (static_cast<double>(world->clock().tick()) + sub_ticks) * 2.0));
        if (last_wildlife_world_ == world && raw_ms < last_ambient_ms_) {
            ambient_ms = last_ambient_ms_;
        } else {
            ambient_ms = raw_ms;
            last_ambient_ms_ = raw_ms;
        }
    }
    const Fallen::View fallen_view{scene,    world,        cam_rot,   ambient_ms,
                                   view_box, !async_only_, view_group};
    fallen_.update(fallen_view, now_ms,
                   [&](std::uint32_t kind, std::uint8_t colour, const Fallen::Act& act,
                       bool& never) { return frame_sides(kind, colour, act, cam_rot, never); });
    sea_fight_.update(fallen_view);

    std::vector<render::UnitSprite> out;
    out.reserve(figs.size() + 32);
    published_.reserve(figs.size());
    // The animation clock can be paused or simulated. Sample real elapsed time once per frame.
    const auto wall_ms = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    auto measure_fallback = [&](const FallbackStart& start, std::uint64_t& longest) {
        if (now_ms >= start.animation_ms) {
            longest = std::max(longest, now_ms - start.animation_ms);
        }
        last_stats_.fallback_wall_max_ms =
            std::max(last_stats_.fallback_wall_max_ms, wall_ms - start.wall_ms);
    };
    for (const auto& f : figs) {
        // U-14: Smooth ship sail-furl / unfurl visual hysteresis synced with 16-dir heading turns
        // (purely visual; sim movement, cargo, docking and picking are untouched).
        FigureAction draw_action = f.action;
        std::uint8_t draw_dir16 = f.dir16 & 15u;
        std::uint64_t anim_ms = now_ms + f.id.v * 173u;
        if (fallen_.fell(f.id)) {
            continue;
        }
        if (const auto act = fallen_.act(f, ambient_ms)) {
            draw_action = act->action;
            draw_dir16 = world_to_view_dir16(act->dir16, cam_rot);
            anim_ms = act->ms;
        }
        if (f.is_ship && now_ms > 0) {
            auto [it, ins] = ship_headings_.emplace(
                f.id.v, ShipHeadingTrack{draw_dir16, now_ms, draw_action, now_ms});
            if (!ins) {
                std::uint8_t cur_d = it->second.shown_dir16 & 15u;
                const bool still_turning = (cur_d != draw_dir16);
                if (still_turning && now_ms >= it->second.last_turn_ms + 55u) {
                    const int diff = (static_cast<int>(draw_dir16) - static_cast<int>(cur_d)) & 15;
                    const int step_dir = (diff <= 8) ? 1 : -1;
                    cur_d = static_cast<std::uint8_t>((static_cast<int>(cur_d) + step_dir) & 15);
                    it->second.shown_dir16 = cur_d;
                    it->second.last_turn_ms = now_ms;
                }
                draw_dir16 = it->second.shown_dir16;
                if (f.action == FigureAction::Die || f.action == FigureAction::Work) {
                    it->second.shown_action = f.action;
                    it->second.action_hold_until_ms = now_ms;
                } else if (f.action != it->second.shown_action) {
                    // Hold full sails briefly while finishing final approach turn before furling.
                    if (f.action == FigureAction::Idle &&
                        (still_turning || now_ms < it->second.action_hold_until_ms)) {
                        draw_action = it->second.shown_action;
                    } else {
                        it->second.shown_action = f.action;
                        it->second.action_hold_until_ms = now_ms + 260u;
                    }
                } else if (f.action == FigureAction::Walk) {
                    // Long enough for the moment between two orders or legs of a route, in which
                    // the ship has nothing to do.
                    it->second.action_hold_until_ms = now_ms + 600u;
                }
            }
        }
        bool used_pose_fb = false;
        bool invalid_art = false;
        const AnimSet* anim =
            ensure_loaded(f.kind, draw_action, f.colour, 0u, &used_pose_fb, &invalid_art);
        const bool use_min_proxy =
            (anim == nullptr || anim->frames.empty()) && async_only_ && !invalid_art;
        if ((anim == nullptr || anim->frames.empty()) && !use_min_proxy) {
            if (invalid_art) {
                ++last_stats_.invalid_art_skips;
            }
            // Unavailable noninteractive art is a separate content diagnostic. An
            // omitted selectable body is always a failure, even for an invalid key.
            if (!invalid_art || f.is_ship || f.kind == 717u || f.kind == 718u ||
                f.job == kJobScoutPatrol || f.job == kJobSoldierPatrol) {
                ++last_stats_.missing_bodies;
            }
            continue;
        }
        const bool is_fallback = use_min_proxy || used_pose_fb;
        if (use_min_proxy) {
            ++last_stats_.proxy_hits;
        }
        if (is_fallback) {
            const auto fit =
                fallback_first_ms_.try_emplace(f.id.v, FallbackStart{now_ms, wall_ms}).first;
            measure_fallback(fit->second, last_stats_.fallback_max_age_ms);
        } else if (const auto fit = fallback_first_ms_.find(f.id.v); fit != fallback_first_ms_.end()) {
            measure_fallback(fit->second, last_stats_.fallback_completed_age_ms);
            fallback_first_ms_.erase(fit);
        }
        float x = static_cast<float>(f.pos.x) / 256.0f;
        float y = static_cast<float>(f.pos.y) / 256.0f;
        if (f.is_ship) {
            if (const auto ex = extrapolate_ship_view_pos(f.id)) {
                x = ex->first;
                y = ex->second;
            } else if (sim_gen != 0) {
                if (auto it = interp_tracks_.find(f.id.v); it != interp_tracks_.end()) {
                    const auto [ix, iy] = track_pos(it->second, now_ms, interp_alpha);
                    x = ix;
                    y = iy;
                }
            }
        } else if (sim_gen != 0) {
            if (auto it = interp_tracks_.find(f.id.v); it != interp_tracks_.end()) {
                const auto [ix, iy] = track_pos(it->second, now_ms, interp_alpha);
                x = ix;
                y = iy;
            }
        }
        // Heading & sail state already smoothed above in ship_headings_.
        const std::optional<float> ground_z =
            (!f.on_water && scene != nullptr) ? scene->walkable_height(x, y) : std::nullopt;
        auto id_in_selection = [&](sim::FigureId qid) -> bool {
            for (const sim::FigureId sid : selected_ids) {
                if (sid == qid) {
                    return true;
                }
            }
            return false;
        };
        const bool is_sel =
            f.action != FigureAction::Die &&
            (id_in_selection(f.id) || (f.linked_scout && id_in_selection(*f.linked_scout)));
        if (is_sel) {
            const auto& ring_pool = f.kind == sim::kGolondrinaKind ? long_ship_rings_
                                    : f.is_ship                    ? rings_
                                                                   : land_rings_;
            render::UnitSprite ring = ring_pool[f.owner == local_player ? 0 : 1];
            ring.x = x;
            ring.y = y;
            ring.z = ground_z;
            // Ship rings sit on the flat sea waterline underneath the hull/sails; land rings stay
            // un-depth-tested so sloped terrain never clips them.
            ring.depth_test = f.is_ship;
            ring.decorative = true;
            out.push_back(std::move(ring));
        }
        // Direct ship-water interaction: frothy whitewater bow-cheek spray & trailing Kelvin
        // V-wake foam puffs drawn on the sea surface ONLY while the ship is actually moving
        // (never leave a frozen stern wake wedge behind a docked/stalled/broadside-parked ship!).
        const bool ship_moving_now = [&]() {
            if (!f.is_ship || draw_action != FigureAction::Walk) {
                return false;
            }
            if (const auto wit = ship_wakes_.find(f.id.v); wit != ship_wakes_.end()) {
                const auto& tr = wit->second;
                const float spd2 = tr.vx * tr.vx + tr.vy * tr.vy;
                return spd2 > 0.02f && tr.stalled_s < 0.14;
            }
            return false;
        }();
        if (ship_moving_now && !wake_foams_.empty()) {
            constexpr double kPi = 3.14159265358979323846;
            // dir16 heading unit vector: 0=(-x,0), 4=(0,+y), 8=(+x,0), 12=(0,-y)
            const double ang = static_cast<double>(draw_dir16 & 15u) * (kPi / 8.0);
            const float fwd_x = static_cast<float>(-std::cos(ang));
            const float fwd_y = static_cast<float>(std::sin(ang));
            const float side_x = -fwd_y;
            const float side_y = fwd_x;
            struct WakeTap {
                float along;
                float across;
                float opacity;
                std::uint32_t phase_ms;
            };
            // Enhanced Water renders continuous GPU Kelvin V-wakes; keep only delicate bow-cheek
            // whitewater spray tucked right against the cutwater (zero detached puddles!).
            static constexpr std::array<WakeTap, 2> kEnhancedBowSpray = {{
                {0.68f, 0.16f, 0.24f, 0u},
                {0.68f, -0.16f, 0.24f, 180u},
            }};
            // Original Water fallback: tightly overlapping, smoothly fading bow-to-stern foam.
            static constexpr std::array<WakeTap, 10> kWakeTaps = {{
                {0.72f, 0.16f, 0.42f, 0u},    {0.72f, -0.16f, 0.42f, 140u},
                {0.30f, 0.26f, 0.34f, 260u},  {0.30f, -0.26f, 0.34f, 400u},
                {-0.15f, 0.36f, 0.24f, 520u}, {-0.15f, -0.36f, 0.24f, 660u},
                {-0.60f, 0.46f, 0.15f, 780u}, {-0.60f, -0.46f, 0.15f, 920u},
                {-1.05f, 0.56f, 0.09f, 1040u}, {-1.05f, -0.56f, 0.09f, 1180u},
            }};
            // The fast caravel's stern gallery overhangs the waterline. Carry a finer,
            // longer trail aft so the foam clears the gallery at oblique headings.
            static constexpr std::array<WakeTap, 14> kCaravelWake = {{
                {1.15f, 0.32f, 0.42f, 0u},     {1.15f, -0.32f, 0.42f, 160u},
                {0.35f, 0.51f, 0.36f, 280u},   {0.35f, -0.51f, 0.36f, 420u},
                {-0.55f, 0.59f, 0.30f, 560u},  {-0.55f, -0.59f, 0.30f, 700u},
                {-1.85f, 0.69f, 0.22f, 840u},  {-1.85f, -0.69f, 0.22f, 980u},
                {-2.25f, 0.77f, 0.18f, 1120u}, {-2.25f, -0.77f, 0.18f, 1260u},
                {-2.65f, 0.85f, 0.14f, 1400u}, {-2.65f, -0.85f, 0.14f, 1540u},
                {-3.05f, 0.93f, 0.11f, 1680u}, {-3.05f, -0.93f, 0.11f, 1820u},
            }};
            const bool caravel = f.kind == sim::kGolondrinaKind;
            const auto taps =
                enhanced_water_wakes
                    ? std::span<const WakeTap>{kEnhancedBowSpray}
                    : (caravel ? std::span<const WakeTap>{kCaravelWake}
                               : std::span<const WakeTap>{kWakeTaps});
            for (const auto& tap : taps) {
                const std::uint32_t step_w =
                    static_cast<std::uint32_t>((now_ms + f.id.v * 97u + tap.phase_ms) / 140u) %
                    static_cast<std::uint32_t>(wake_foams_.size());
                render::UnitSprite wsp = wake_foams_[step_w];
                wsp.opacity = tap.opacity;
                wsp.x = x + fwd_x * tap.along + side_x * tap.across;
                wsp.y = y + fwd_y * tap.along + side_y * tap.across;
                wsp.z = std::nullopt;
                wsp.depth_test = true;
                wsp.decorative = true;
                out.push_back(std::move(wsp));
            }
        }
        render::UnitSprite sp;
        if (use_min_proxy) {
            sp = min_proxy_sprite(f.is_ship, f.colour);
        } else {
            const std::uint32_t facing_idx =
                static_cast<std::uint32_t>((static_cast<std::uint32_t>(draw_dir16) * anim->facings) /
                                           16u) %
                anim->facings;
            const std::uint32_t step =
                draw_action == FigureAction::Die
                    ? (anim->frames_per_facing > 0u
                           ? std::min<std::uint32_t>(
                                 anim->frames_per_facing - 1u,
                                 f.die_elapsed_ms / std::max<std::uint32_t>(1u, anim->frame_ms))
                           : 0u)
                    : (anim->frames_per_facing > 1u
                           ? static_cast<std::uint32_t>(anim_ms / anim->frame_ms) %
                                 anim->frames_per_facing
                           : 0u);
            sp = anim->frames[facing_idx * anim->frames_per_facing + step];
        }
        sp.x = x;
        sp.y = y;
        sp.z = ground_z;
        sp.depth_test = true;
        sp.figure_id = f.id.v + 1u;
        if (f.action != FigureAction::Die) {
            PublishedFigure pub;
            pub.id = f.id;
            pub.kind = f.kind;
            pub.owner = f.owner;
            pub.is_ship = f.is_ship;
            pub.job = f.job;
            pub.linked_scout = f.linked_scout;
            pub.x = sp.x;
            pub.y = sp.y;
            pub.z = sp.z;
            pub.depth_key = static_cast<double>(sp.x) + static_cast<double>(sp.y);
            pub.cam_rot = cam_rot & 3u;
            pub.publish_rev = publish_rev_;
            pub.is_fallback = is_fallback;
            for (std::size_t g = 0; g < render::kGroups && g < sp.frames.size(); ++g) {
                if (sp.frames[g]) {
                    pub.group_frames[g] = sp.frames[g]->frame;
                    pub.group_images[g] = sp.frames[g]->image;
                }
            }
            published_by_id_[f.id.v] = published_.size();
            published_.push_back(pub);
        }
        if (f.is_ship && !is_fallback) {
            sea_fight_.dress(sp, f, draw_dir16, draw_action == FigureAction::Walk, fallen_view);
        }
        std::array<int, render::kGroups> above{}; // pixels from the figure's place to its top
        std::array<std::pair<std::int16_t, std::int16_t>, render::kGroups> mast_tips{};
        std::array<bool, render::kGroups> mast_tip_ok{};
        for (std::size_t g = 0; g < render::kGroups && g < sp.frames.size(); ++g) {
            above[g] = sp.frames[g] ? sp.frames[g]->frame.anchor_y : 0;
            if (f.is_ship && sp.frames[g] && sp.frames[g]->image && !use_min_proxy) {
                const auto& uf = *sp.frames[g];
                const std::uint64_t fkey =
                    (static_cast<std::uint64_t>(uf.id.figure) << 36) ^
                    (static_cast<std::uint64_t>(g) << 32) ^
                    static_cast<std::uint64_t>(uf.id.index);
                if (const auto mit = mast_tips_.find(fkey); mit != mast_tips_.end()) {
                    mast_tips[g] = mit->second;
                    mast_tip_ok[g] = true;
                } else if (uf.image->width > 0u && uf.image->height > 0u) {
                    const int sw = static_cast<int>(uf.image->width);
                    const int sh = static_cast<int>(uf.image->height);
                    int top_y = -1;
                    for (int py = 0; py < sh && top_y < 0; ++py) {
                        for (int px = 0; px < sw; ++px) {
                            if (uf.image->pixels[(static_cast<std::size_t>(py) * sw + px) * 4u + 3u] >=
                                128u) {
                                top_y = py;
                                break;
                            }
                        }
                    }
                    if (top_y >= 0) {
                        // Measure the topmost opaque mast tip cluster (rows top_y .. top_y+3).
                        const int band = (g == 0) ? 4 : (g == 1 ? 3 : 2);
                        int sum_x = 0;
                        int cnt_x = 0;
                        for (int py = top_y; py < std::min(sh, top_y + band); ++py) {
                            for (int px = 0; px < sw; ++px) {
                                if (uf.image->pixels[(static_cast<std::size_t>(py) * sw + px) * 4u +
                                                     3u] >= 128u) {
                                    sum_x += px;
                                    ++cnt_x;
                                }
                            }
                        }
                        const int mast_px = cnt_x > 0 ? (sum_x / cnt_x) : uf.frame.anchor_x;
                        const auto dx_orig = static_cast<std::int16_t>(mast_px - uf.frame.anchor_x);
                        const auto dy_above = static_cast<std::int16_t>(uf.frame.anchor_y - top_y);
                        mast_tips[g] = {dx_orig, dy_above};
                        mast_tips_.emplace(fkey, mast_tips[g]);
                        mast_tip_ok[g] = true;
                    }
                }
            }
        }
        out.push_back(std::move(sp));
        // Authentic player-banner masthead flag seated directly onto the ship's real mainmast tip
        // (matching the Kontor Nordic-cross player flag across all 16 facings & 3 zoom levels).
        if (f.is_ship && f.action != FigureAction::Die && !use_min_proxy) {
            bool is_pirate = (f.kind == 1507u || f.kind == 1508u);
            bool is_free_trader = false;
            if (world != nullptr) {
                if (const auto* pl = world->players().find(f.owner)) {
                    if (pl->kind == 15u) is_pirate = true;
                    if (pl->kind == 16u) is_free_trader = true;
                }
            }
            const std::uint32_t flag_phase =
                static_cast<std::uint32_t>((now_ms + f.id.v * 131u) / 170u) & 3u;
            render::UnitSprite fl =
                ship_flag_sprite(f.colour, is_pirate, is_free_trader, flag_phase);
            fl.x = x;
            fl.y = y;
            fl.z = std::nullopt;
            fl.depth_test = true;
            fl.decorative = true;
            for (std::size_t g = 0; g < render::kGroups && g < fl.frames.size(); ++g) {
                if (fl.frames[g]) {
                    const int fh = static_cast<int>(fl.frames[g]->frame.height);
                    if (mast_tip_ok[g]) {
                        // Seat hoist col 0 right on the detected masthead pixel (overlapping by 2px
                        // so the flag collar sits flush ON the mast with zero air gap!).
                        fl.frames[g]->frame.anchor_x =
                            static_cast<std::int16_t>(-mast_tips[g].first);
                        fl.frames[g]->frame.anchor_y =
                            static_cast<std::int16_t>(mast_tips[g].second + std::max(1, fh - 3));
                    } else {
                        const int min_mast = (g == 0) ? 72 : (g == 1 ? 38 : 20);
                        const int mast_top = std::max(above[g], min_mast);
                        fl.frames[g]->frame.anchor_y =
                            static_cast<std::int16_t>(mast_top + std::max(1, fh - 3));
                    }
                }
            }
            out.push_back(std::move(fl));
        }
        // Anno 1503 Market Cart (220 = Marktler\Wagen) is paired with its human pusher (221 = Marktler\Träger)
        // walking right behind it along the opposite heading vector.
        if (f.kind == 220u) {
            const FigureAction pusher_act =
                (f.action == FigureAction::Idle) ? FigureAction::Idle : FigureAction::Walk;
            if (const AnimSet* pusher = ensure_loaded(221u, pusher_act, f.colour, false);
                pusher != nullptr && !pusher->frames.empty()) {
                constexpr double kPi = 3.14159265358979323846;
                const double ang = static_cast<double>(f.dir16 & 15u) * (kPi / 8.0);
                const float px = x + static_cast<float>(0.36 * std::cos(ang));
                const float py = y - static_cast<float>(0.36 * std::sin(ang));
                const std::uint32_t pf =
                    static_cast<std::uint32_t>((static_cast<std::uint32_t>(f.dir16) * pusher->facings) /
                                               16u) %
                    pusher->facings;
                const std::uint32_t ps =
                    pusher->frames_per_facing > 1u
                        ? static_cast<std::uint32_t>((now_ms + f.id.v * 173u) / pusher->frame_ms) %
                              pusher->frames_per_facing
                        : 0u;
                render::UnitSprite psp = pusher->frames[pf * pusher->frames_per_facing + ps];
                psp.x = px;
                psp.y = py;
                psp.z = scene != nullptr ? scene->walkable_height(px, py) : ground_z;
                psp.depth_test = true;
                psp.decorative = true;
                out.push_back(std::move(psp));
            }
        }
        const bool is_combat_or_scout =
            (!f.is_ship && f.action != FigureAction::Die &&
             (f.kind == 717u || f.kind == 718u || f.job == kJobScoutPatrol ||
              f.job == kJobSoldierPatrol || f.job == kJobScoutMule));
        if (f.is_ship && f.max_hp > 0 && (f.hp < f.max_hp || is_sel)) {
            auto bar = make_hp_bar_sprite(
                x, y, static_cast<float>(f.hp) / static_cast<float>(f.max_hp), std::nullopt, false);
            for (std::size_t g = 0; g < render::kGroups && g < bar.frames.size(); ++g) {
                // Sit cleanly above the masthead flag, never across the sails or pennant.
                auto& fr = bar.frames[g]->frame;
                const int flag_clear = (g == 0) ? 10 : (g == 1 ? 6 : 4);
                fr.anchor_y = static_cast<std::int16_t>(
                    std::max<int>(fr.anchor_y, above[g] + fr.height + flag_clear));
            }
            out.push_back(std::move(bar));
        } else if (is_combat_or_scout && f.max_hp > 0 && (f.hp < f.max_hp || is_sel)) {
            // Land units (including Scout + Pack Mule pair: two bars, one above each) sit at ground_z.
            out.push_back(make_hp_bar_sprite(x, y,
                                             static_cast<float>(f.hp) / static_cast<float>(f.max_hp),
                                             ground_z, true));
        }
    }
    // A later revisit is a new exposure. Never charge off-camera time to a fallback.
    for (auto it = fallback_first_ms_.begin(); it != fallback_first_ms_.end();) {
        if (published_by_id_.contains(it->first)) {
            ++it;
            continue;
        }
        ++last_stats_.fallback_exits;
        last_stats_.fallback_wall_max_ms =
            std::max(last_stats_.fallback_wall_max_ms, wall_ms - it->second.wall_ms);
        it = fallback_first_ms_.erase(it);
    }
    sea_fight_.append_ships(out, fallen_view);
    const auto first_ambient = out.size();
    // Suppress client-only decorative land herds when authoritative sim wildlife is active so
    // every deer/boar/wolf/bear on screen is a real huntable sim figure.
    if (world == nullptr || world->seams().wildlife_sweep.fn == nullptr) {
        append_ambient_land_wildlife(out, scene, world, ambient_ms, cam_rot);
    }
    append_ambient_marine_wildlife(out, scene, world, ambient_ms, cam_rot);
    append_ambient_birds(out, scene, world, ambient_ms, cam_rot);
    fire_wanted_ = world != nullptr && !has_building_fire() &&
                   !world->extension_rules().fires.fires.empty();
    // Mark ONLY ambient wildlife/birds as decorative (droppable under hot-atlas pressure);
    // burning buildings, water jets, ragdolls, sea battles, and combat VFX stay non-decorative.
    for (auto i = first_ambient; i < out.size(); ++i) {
        out[i].decorative = true;
    }
    if (world != nullptr && has_building_fire()) {
        append_burning_buildings(out, ambient_ms, scene, *world, cam_rot);
    }
    if (world != nullptr) {
        append_water_jets(out, ambient_ms, scene, *world, cam_rot);
    }
    fallen_.append(out, fallen_view);
    sea_fight_.append(
        out, fallen_view,
        {[&](std::uint32_t kind, std::uint8_t colour, bool& never) {
             return ship_sides(kind, colour, never);
         },
         [&](std::uint8_t colour, bool& never) {
             return frame_sides(kSailorFigKind, colour, {FigureAction::Idle, 0, 0}, cam_rot, never);
         }});
    append_combat_vfx(out, ambient_ms, scene, world, cam_rot);
    return out;
}

std::vector<render::fluid::ShipWake>
FigureLayer::compute_wakes(const std::vector<LiveFigureSnapshot>& figs, double dt_seconds) {
    std::vector<render::fluid::ShipWake> wakes;
    const double dt = std::clamp(dt_seconds, 0.005, 0.25);
    std::unordered_map<std::uint64_t, ShipWakeTrack> next_wakes;
    next_wakes.reserve(ship_wakes_.size() + 8u);
    for (const auto& f : figs) {
        if (!f.is_ship) {
            continue;
        }
        const float raw_x = static_cast<float>(f.pos.x) / 256.0f;
        const float raw_y = static_cast<float>(f.pos.y) / 256.0f;
        ShipWakeTrack tr;
        if (auto it = ship_wakes_.find(f.id.v); it != ship_wakes_.end()) {
            tr = it->second;
            const float dx = raw_x - tr.last_raw_x;
            const float dy = raw_y - tr.last_raw_y;
            const float d2 = dx * dx + dy * dy;
            if (d2 > 1e-6f && d2 < 9.0f) {
                // Sim figure ring steps ships ~every 100ms: measure real velocity over elapsed time
                // since last sim step (clamped so starting from rest emits full wake immediately!).
                const double span = std::clamp(tr.stale_s + dt, 0.02, 0.18);
                const float inst_vx = static_cast<float>(dx / span);
                const float inst_vy = static_cast<float>(dy / span);
                tr.vx = (tr.stale_s < 0.4) ? (0.45f * tr.vx + 0.55f * inst_vx) : inst_vx;
                tr.vy = (tr.stale_s < 0.4) ? (0.45f * tr.vy + 0.55f * inst_vy) : inst_vy;
                tr.last_raw_x = raw_x;
                tr.last_raw_y = raw_y;
                tr.draw_x = raw_x;
                tr.draw_y = raw_y;
                tr.stale_s = 0.0;
                tr.stalled_s = 0.0;
            } else if (d2 >= 9.0f) {
                tr.last_raw_x = raw_x;
                tr.last_raw_y = raw_y;
                tr.draw_x = raw_x;
                tr.draw_y = raw_y;
                tr.vx = 0.0f;
                tr.vy = 0.0f;
                tr.stale_s = 1.0;
                tr.stalled_s = 1.0;
            } else {
                tr.stale_s += dt;
                tr.stalled_s += dt;
                if (tr.stale_s < 0.35) {
                    tr.draw_x += tr.vx * static_cast<float>(dt);
                    tr.draw_y += tr.vy * static_cast<float>(dt);
                } else {
                    tr.vx = 0.0f;
                    tr.vy = 0.0f;
                }
            }
        } else {
            tr.last_raw_x = raw_x;
            tr.last_raw_y = raw_y;
            tr.draw_x = raw_x;
            tr.draw_y = raw_y;
            tr.stale_s = 1.0;
            tr.stalled_s = 0.0;
        }
        // Keep interpolating between sailing samples, but once the sails
        // furl the wake source must stay at the hull. Ease off its forcing
        // over one figure update and let the existing waves disperse.
        float emit_vx = tr.vx;
        float emit_vy = tr.vy;
        if (f.action == FigureAction::Idle || tr.stalled_s >= 0.15) {
            tr.draw_x = raw_x;
            tr.draw_y = raw_y;
            constexpr double kFadeS = 0.125;
            if (f.action == FigureAction::Idle && tr.stale_s < kFadeS && tr.stalled_s < kFadeS) {
                const float fade = static_cast<float>(1.0 - tr.stale_s / kFadeS);
                emit_vx *= fade;
                emit_vy *= fade;
            } else {
                emit_vx = 0.0f;
                emit_vy = 0.0f;
                tr.vx = 0.0f;
                tr.vy = 0.0f;
            }
        }
        // Fallback heading velocity ONLY right after a sailing ship departs (stalled_s < 0.25s);
        // stalled or combat-parked ships with stalled_s >= 0.25s must NOT emit a frozen wake wedge!
        if (emit_vx * emit_vx + emit_vy * emit_vy <= 0.0025f && f.action == FigureAction::Walk &&
            tr.stalled_s < 0.25) {
            constexpr double kPi = 3.14159265358979323846;
            const double ang = static_cast<double>(f.dir16 & 15u) * (kPi / 8.0);
            emit_vx = static_cast<float>(-1.2 * std::cos(ang));
            emit_vy = static_cast<float>(1.2 * std::sin(ang));
        }
        const float spd = std::sqrt(emit_vx * emit_vx + emit_vy * emit_vy);
        if (spd > 0.05f) {
            // Boost real Anno 1503 ship speeds (~1.2 tiles/s) into FluidGpu's crisp Kelvin wake
            // band. Faster ships stay in it: beyond, the trough behind the stern turns dark.
            const float gain = std::min(3.5f, 4.6f / spd);
            render::fluid::ShipWake w;
            w.x = tr.draw_x;
            w.y = tr.draw_y;
            w.vx = emit_vx * gain;
            w.vy = emit_vy * gain;
            wakes.push_back(w);
        }
        next_wakes[f.id.v] = tr;
    }
    ship_wakes_ = std::move(next_wakes);
    return wakes;
}

std::optional<ScreenBox> FigureLayer::published_hit_box(const PublishedFigure& pub,
                                                        const PointerFrame& frame) {
    if (!frame.scene) {
        return std::nullopt;
    }
    const render::Scene& scene = *frame.scene;
    const render::ZoomLevels& levels = scene.levels();
    std::size_t base = frame.group;
    unsigned shift = 0;
    if (levels.size() > frame.group && frame.group >= levels.built_count()) {
        base = levels.ancestor(frame.group);
        shift = levels[frame.group].shift;
    }
    if (base >= pub.group_frames.size() || !pub.group_frames[base]) {
        return std::nullopt;
    }
    const formats::figuren::Frame& fh = *pub.group_frames[base];
    if (fh.width == 0u || fh.height == 0u) {
        return std::nullopt;
    }
    render::UnitSprite at;
    at.x = pub.x;
    at.y = pub.y;
    at.z = pub.z;
    const auto a = at.anchor(base, scene.lift);
    const double r = 1.0 / static_cast<double>(1u << shift);
    const double left = (a.first - fh.anchor_x) * r;
    const double top = (a.second - fh.anchor_y) * r;
    const double w = fh.width * r;
    const double h = fh.height * r;
    const auto to_px = [&](double sx, double sy) {
        return std::pair{(sx - frame.map.x0) * frame.map.scale,
                         (sy - frame.map.y0) * frame.map.scale};
    };
    const auto [x0, y0] = to_px(left, top);
    const auto [x1, y1] = to_px(left + w, top + h);
    // Padded snapshots can include figures outside the drawable. Do not let the
    // click margin pull an entirely offscreen figure onto the edge of the view.
    if ((frame.drawable_w > 0 && (x1 <= 0.0 || x0 >= frame.drawable_w)) ||
        (frame.drawable_h > 0 && (y1 <= 0.0 || y0 >= frame.drawable_h))) {
        return std::nullopt;
    }
    ScreenBox box;
    box.x0 = x0;
    box.y0 = y0;
    box.x1 = x1;
    box.y1 = y1;
    box.cx = (x0 + x1) * 0.5;
    box.cy = (y0 + y1) * 0.5;
    return box;
}

std::optional<sim::FigureId>
FigureLayer::pick_published(double px, double py, const PointerFrame& frame,
                            sim::PlayerId local_player, std::uint8_t cam_rot, bool* out_is_ship,
                            bool* out_is_scout, double margin_px, double* out_depth_key) const {
    if (out_is_ship != nullptr) {
        *out_is_ship = false;
    }
    if (out_is_scout != nullptr) {
        *out_is_scout = false;
    }
    if (out_depth_key != nullptr) {
        *out_depth_key = 0.0;
    }
    if (!frame.scene || published_.empty() ||
        (frame.drawable_w > 0 && (px < 0.0 || px >= frame.drawable_w)) ||
        (frame.drawable_h > 0 && (py < 0.0 || py >= frame.drawable_h))) {
        return std::nullopt;
    }
    const std::uint8_t rot_norm = cam_rot & 3u;
    // Sort indices by painter depth descending (front-most rendered figure tested first).
    std::vector<std::size_t> order;
    order.reserve(published_.size());
    for (std::size_t i = 0; i < published_.size(); ++i) {
        if (published_[i].cam_rot == rot_norm) {
            order.push_back(i);
        }
    }
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return published_[a].depth_key > published_[b].depth_key;
    });
    auto resolve_own_land_unit = [&](const PublishedFigure& p) -> std::optional<sim::FigureId> {
        if (p.is_ship || p.owner != local_player) {
            return std::nullopt;
        }
        if (p.kind == 718u) {
            return p.linked_scout;
        }
        if (p.kind == 717u || p.job == kJobScoutPatrol || p.job == kJobSoldierPatrol) {
            return p.id;
        }
        return std::nullopt;
    };
    auto ship_pixel_hit = [&](const PublishedFigure& p) -> bool {
        const render::Scene& scene = *frame.scene;
        const render::ZoomLevels& levels = scene.levels();
        std::size_t base = frame.group;
        unsigned shift = 0;
        if (levels.size() > frame.group && frame.group >= levels.built_count()) {
            base = levels.ancestor(frame.group);
            shift = levels[frame.group].shift;
        }
        if (base >= p.group_images.size() || !p.group_images[base] ||
            !p.group_frames[base] || p.group_images[base]->pixels.empty()) {
            return true; // synthetic test figures without RGBA pixels keep AABB behavior
        }
        const auto& fr = *p.group_frames[base];
        const auto& img = *p.group_images[base];
        render::UnitSprite at;
        at.x = p.x;
        at.y = p.y;
        at.z = p.z;
        const auto a = at.anchor(base, scene.lift);
        const double inv_r = static_cast<double>(1u << shift);
        const double sx = frame.map.x0 + px / frame.map.scale;
        const double sy = frame.map.y0 + py / frame.map.scale;
        const int lx = static_cast<int>(std::floor(sx * inv_r - (a.first - fr.anchor_x)));
        const int ly = static_cast<int>(std::floor(sy * inv_r - (a.second - fr.anchor_y)));
        // Allow +/-2 sprite pixels around masts/rigging while strictly rejecting empty sky/roofs.
        constexpr int kTol = 2;
        const int x0 = std::max(0, lx - kTol);
        const int y0 = std::max(0, ly - kTol);
        const int x1 = std::min(static_cast<int>(img.width) - 1, lx + kTol);
        const int y1 = std::min(static_cast<int>(img.height) - 1, ly + kTol);
        for (int yy = y0; yy <= y1; ++yy) {
            const std::size_t row = static_cast<std::size_t>(yy) * static_cast<std::size_t>(img.width);
            for (int xx = x0; xx <= x1; ++xx) {
                if (img.pixels[(row + static_cast<std::size_t>(xx)) * 4u + 3u] >= 32u) {
                    return true;
                }
            }
        }
        return false;
    };
    std::optional<sim::FigureId> hit_ship;
    double hit_ship_depth = 0.0;
    for (const std::size_t idx : order) {
        const PublishedFigure& p = published_[idx];
        const auto lu = resolve_own_land_unit(p);
        if (!p.is_ship && !lu.has_value()) {
            continue;
        }
        const auto b = published_hit_box(p, frame);
        if (!b || px < b->x0 - margin_px || px > b->x1 + margin_px || py < b->y0 - margin_px ||
            py > b->y1 + margin_px) {
            continue;
        }
        if (lu.has_value()) {
            // Prefer selectable own land units over overlapping coastal ships.
            if (out_is_scout != nullptr) {
                *out_is_scout = (p.kind == 717u || p.kind == 718u || p.job == kJobScoutPatrol);
            }
            if (out_depth_key != nullptr) {
                *out_depth_key = p.depth_key;
            }
            return *lu;
        }
        if (p.is_ship && !hit_ship.has_value() && ship_pixel_hit(p)) {
            hit_ship = p.id;
            hit_ship_depth = p.depth_key;
        }
    }
    if (hit_ship) {
        if (out_is_ship != nullptr) {
            *out_is_ship = true;
        }
        if (out_depth_key != nullptr) {
            *out_depth_key = hit_ship_depth;
        }
        return *hit_ship;
    }
    return std::nullopt;
}

std::optional<ScreenBox> FigureLayer::hit_box(const LiveFigureSnapshot& fig,
                                              const PointerFrame& frame,
                                              std::optional<std::uint8_t> expected_cam_rot) {
    if (!frame.scene || fig.kind == 0u || fig.kind > 0xFFFEu) {
        return std::nullopt;
    }
    // WYSIWYG picking (validation P1): once build_sprites() has published displayed figures,
    // hit boxes come strictly from the actually rendered figure representation (rejecting
    // unrendered figures and stale camera rotations so there are zero phantom click targets).
    if (publish_rev_ > 0u) {
        const auto it = published_by_id_.find(fig.id.v);
        if (it == published_by_id_.end() || it->second >= published_.size()) {
            return std::nullopt;
        }
        const PublishedFigure& pub = published_[it->second];
        if (expected_cam_rot && pub.cam_rot != (*expected_cam_rot & 3u)) {
            return std::nullopt;
        }
        return published_hit_box(pub, frame);
    }
    // The interactive path always supplies a rotation. Before the first publication
    // (also after snapshot replacement) it has no valid selectable bodies yet.
    if (expected_cam_rot || !ensure_header_loaded(!async_only_)) {
        return std::nullopt;
    }
    // Option B: derive exact screen hit box purely from FigurenHeader metadata (zero volume reads,
    // zero pixel decodes, zero worker waits — even before the animation pixels are loaded).
    const formats::figuren::Entry* entry = header_->entry(fig.kind);
    if (entry == nullptr) {
        return std::nullopt;
    }
    const formats::figuren::GfxSet* set = pick_gfx_set(*entry, fig.action);
    if (set == nullptr || set->frame_sets.empty() || set->frame_sets.front().frames.empty()) {
        return std::nullopt;
    }
    const render::Scene& scene = *frame.scene;
    const render::ZoomLevels& levels = scene.levels();
    std::size_t base = frame.group;
    unsigned shift = 0;
    if (levels.size() > frame.group && frame.group >= levels.built_count()) {
        base = levels.ancestor(frame.group);
        shift = levels[frame.group].shift;
    }
    const auto fs = std::find_if(
        set->frame_sets.begin(), set->frame_sets.end(),
        [base](const formats::figuren::FrameSet& s) { return s.group == base; });
    if (fs == set->frame_sets.end() || fs->frames.empty()) {
        return std::nullopt;
    }
    const std::size_t total_frames = set->frame_sets.front().frames.size();
    const auto [raw_fpf, raw_ms] = read_anim_meta(*set, total_frames);
    (void)raw_ms;
    const std::uint32_t facings =
        std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(total_frames / raw_fpf));
    const std::uint32_t facing_idx =
        static_cast<std::uint32_t>((static_cast<std::uint32_t>(fig.dir16) * facings) / 16u) %
        facings;
    const std::size_t raw_idx = static_cast<std::size_t>(facing_idx) * raw_fpf;
    const formats::figuren::Frame* fh = &fs->frames[raw_idx % fs->frames.size()];
    if (fh->length == 0u || fh->width == 0u || fh->height == 0u) {
        // Mirror decode_anim's sparse-frame fallback: first populated frame in this group.
        fh = nullptr;
        for (const auto& cand : fs->frames) {
            if (cand.length > 0u && cand.width > 0u && cand.height > 0u) {
                fh = &cand;
                break;
            }
        }
        if (fh == nullptr) {
            return std::nullopt;
        }
    }
    render::UnitSprite at;
    at.x = static_cast<float>(fig.pos.x) / 256.0f;
    at.y = static_cast<float>(fig.pos.y) / 256.0f;
    if (!fig.on_water) {
        at.z = scene.walkable_height(at.x, at.y);
    }
    const auto a = at.anchor(base, scene.lift);
    const double r = 1.0 / static_cast<double>(1u << shift);
    const double left = (a.first - fh->anchor_x) * r;
    const double top = (a.second - fh->anchor_y) * r;
    const double w = fh->width * r;
    const double h = fh->height * r;
    const auto to_px = [&](double sx, double sy) {
        return std::pair{(sx - frame.map.x0) * frame.map.scale,
                         (sy - frame.map.y0) * frame.map.scale};
    };
    const auto [x0, y0] = to_px(left, top);
    const auto [x1, y1] = to_px(left + w, top + h);
    ScreenBox box;
    box.x0 = x0;
    box.y0 = y0;
    box.x1 = x1;
    box.y1 = y1;
    box.cx = (x0 + x1) * 0.5;
    box.cy = (y0 + y1) * 0.5;
    return box;
}

} // namespace anno::app
