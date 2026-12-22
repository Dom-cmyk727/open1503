#include <anno/render/cascade.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

#include <anno/render/fluid.hpp>
#include <anno/render/river.hpp>
#include <anno/render/sea.hpp>

namespace anno::render::cascade {
namespace {

constexpr float kPoolEnd = 1.35F;
constexpr float kTau = 6.28318530718F;

float unit(float x) {
    return std::clamp(x, 0.0F, 1.0F);
}

float ramp(float a, float b, float x) {
    const float t = unit((x - a) / (b - a));
    return t * t * (3.0F - 2.0F * t);
}

} // namespace

Sample sample(const Marker& m, float x, float y) {
    if (m.half_width <= 0.0F || m.drop_pixels <= 0.0F) {
        return {};
    }
    const float fall = m.drop_pixels;
    const float dx = m.pool_x - m.lip_x;
    // In projection, world horizontal velocity gives a linear run and gravity
    // gives a quadratic vertical drop. Invert y to find the crossing time.
    const float dy = m.pool_y - m.lip_y - fall;
    const float relative_y = y - m.lip_y;
    if (x < std::min(m.lip_x, m.pool_x) - 2.2F * m.half_width ||
        x > std::max(m.lip_x, m.pool_x) + 2.2F * m.half_width) {
        return {};
    }
    const float disc = dy * dy + 4.0F * fall * relative_y;
    Sample out{};
    if (disc >= 0.0F) {
        const float root = std::sqrt(disc);
        for (const float t : {(-dy + root) / (2.0F * fall), (-dy - root) / (2.0F * fall)}) {
            if (t < 0.0F || t > 1.0F) {
                continue;
            }
            const float width = m.half_width * (1.0F - 0.20F * t + 0.32F * t * t * t);
            const float cross = (x - (m.lip_x + dx * t)) / width;
            const float coverage = (1.0F - ramp(0.65F, 1.0F, std::abs(cross))) *
                                   ramp(0.0F, 0.18F, t) *
                                   ramp(0.0F, 0.14F * m.half_width, root);
            if (coverage > out.coverage) {
                out = {cross, t * t, m.phase, coverage};
            }
        }
    }

    // The impact footprint extends across the receiving plane and broadens
    // as the water fans out. At its front, join the last row of the falling sheet.
    const float pool_length = std::max(m.half_width * 0.65F, 1.0F);
    const float pool = (y - m.pool_y) / pool_length;
    if (pool >= 0.0F && pool <= 1.0F) {
        const float width = m.half_width * (1.12F + 0.65F * pool);
        const float drift = std::clamp(dx, -m.half_width, m.half_width) * (0.35F * pool);
        const float cross = (x - m.pool_x - drift) / width;
        const float coverage = (1.0F - ramp(0.65F, 1.0F, std::abs(cross))) *
                               (1.0F - ramp(0.0F, 1.0F, pool));
        if (coverage > out.coverage) {
            out = {cross, 1.0F + (kPoolEnd - 1.0F) * pool, m.phase, coverage};
        }
    }
    return out;
}

Marker project(const Prepared& placed, std::pair<int, int> island_offset, std::size_t group,
               Lift lift, Neighbours nearby) {
    const auto& [object, footprint] = placed;
    if (group >= kTile.size() || object.anlage != 2702 || lift.den <= 0) {
        return {};
    }
    const auto [tile_w, tile_h] = kTile[group];
    const auto tw = static_cast<float>(tile_w);
    const auto th = static_cast<float>(tile_h);
    const float lambda = static_cast<float>(lift.num) / static_cast<float>(lift.den) * tw /
                         static_cast<float>(kTile[0].w);
    constexpr std::array<std::pair<float, float>, 4> axis{
        std::pair{0.0F, 1.0F}, {1.0F, 0.0F}, {0.0F, -1.0F}, {-1.0F, 0.0F}};
    const auto [ux, uy] = axis[object.rotation & 3U];
    const float cx = static_cast<float>(object.x) + 0.5F * footprint.first;
    const float cy = static_cast<float>(object.y) + 0.5F * footprint.second;
    const float bed_surface = static_cast<float>(object.height()) + sea::kRiverLevel;
    // A chain of 2702 pieces marks successive terraces. An upstream pool
    // and the next lip share the midpoint of their overlapping footprints.
    // Keep the short throw at a free end and on isolated falls.
    struct End {
        float x, y;
        float distance2 = std::numeric_limits<float>::max();
    };
    End lip{-ux * 0.275F, -uy * 0.275F};
    End pool{ux * 0.275F, uy * 0.275F};
    constexpr float default_step = 16.0F;
    float lip_z = bed_surface + default_step;
    for (const auto falls : {nearby.falls_above, nearby.falls_below}) {
        for (const auto& [other, size] : falls) {
            if (other.anlage != 2702 || other.rotation != object.rotation) {
                continue;
            }
            const float dx = static_cast<float>(other.x) + 0.5F * size.first - cx;
            const float dy = static_cast<float>(other.y) + 0.5F * size.second - cy;
            const float along = dx * ux + dy * uy;
            const float dz = static_cast<float>(other.height()) - object.height();
            if (along * dz >= 0.0F || (along > 0.0F && bed_surface <= kSeaLevel) ||
                std::abs(along) > 3.0F || std::abs(dx * uy - dy * ux) > 1.0F) {
                continue;
            }
            End& end = along < 0.0F ? lip : pool;
            const float d2 = dx * dx + dy * dy;
            if (d2 < end.distance2) {
                end = {0.5F * dx, 0.5F * dy, d2};
                if (along < 0.0F) {
                    lip_z = bed_surface + dz;
                }
            }
        }
    }
    // At the head of a flight, read the higher channel's authored surface.
    // Some bed pieces overlap the lower tier too, so count only higher ones.
    if (lip.distance2 == std::numeric_limits<float>::max()) {
        float best = std::numeric_limits<float>::max();
        for (const auto& [other, size] : nearby.river) {
            if (other.height() <= object.height()) {
                continue;
            }
            const float dx = static_cast<float>(other.x) + 0.5F * size.first - cx;
            const float dy = static_cast<float>(other.y) + 0.5F * size.second - cy;
            const float along = dx * ux + dy * uy;
            const float d2 = dx * dx + dy * dy;
            if (along < 0.0F && along >= -3.0F && std::abs(dx * uy - dy * ux) <= 1.0F &&
                d2 < best) {
                lip_z = static_cast<float>(other.height()) + sea::kRiverLevel;
                best = d2;
            }
        }
    }
    const float pool_z = std::clamp(static_cast<float>(kSeaLevel), bed_surface, lip_z);
    const auto [x0, y0] = tile_screen(lip.x, lip.y, tw, th);
    const auto [x1, y1] = tile_screen(pool.x, pool.y, tw, th);
    const auto [x, y] = tile_screen(cx, cy, tw, th);
    const float ox = x + static_cast<float>(island_offset.first);
    const float oy = y + static_cast<float>(island_offset.second);
    const auto seed = (std::uint32_t{object.x} * 53U + std::uint32_t{object.y} * 97U +
                       std::uint32_t{object.height()} * 19U + object.phase()) &
                      255U;
    return {ox + x0,
            oy + y0 - lip_z * lambda,
            ox + x1,
            oy + y1 - pool_z * lambda,
            tw * 0.31F,
            (lip_z - pool_z) * lambda,
            static_cast<float>(seed) / 255.0F, 0.0F, pool_z == kSeaLevel};
}

river::Outlet* couple(Marker& m, const river::RiverFlow& flow, float island_x, float island_y,
                       std::span<river::Outlet> outlets, std::size_t group, Lift lift) {
    if (!m.coastal || m.rim_slope != 0.0F || m.drop_pixels <= 0.0F ||
        group >= kTile.size() || lift.den <= 0 || lift.num <= 0) {
        return nullptr;
    }
    const float tw = static_cast<float>(kTile[group].w);
    const float th = static_cast<float>(kTile[group].h);
    const float lambda = (static_cast<float>(lift.num) / lift.den) * tw / kTile[0].w;
    const auto [px, py] = screen_tile(m.pool_x, m.pool_y + kSeaLevel * lambda, tw, th);
    const auto [lx, ly] = screen_tile(m.lip_x, m.lip_y + kSeaLevel * lambda + m.drop_pixels, tw, th);
    // The four authored orientations use the two tile axes. Adjacent beach
    // cells can also drain sideways, so choose the aligned, high-flux face.
    const bool axis_x = std::abs(px - lx) > std::abs(py - ly);
    const float dx = axis_x ? std::copysign(1.0F, px - lx) : 0.0F;
    const float dy = axis_x ? 0.0F : std::copysign(1.0F, py - ly);
    river::Outlet* jet = nullptr;
    float best = 0.0F;
    for (auto& o : outlets) {
        const float align = dx * o.dx + dy * o.dy;
        const float d2 = (px - o.x) * (px - o.x) + (py - o.y) * (py - o.y);
        const float score = o.discharge * align / (0.25F + d2);
        if (d2 < 6.25F && align > 0.35F && score > best) {
            jet = &o;
            best = score;
        }
    }
    // Sample just above the crest. The solver's outlet width sums *all*
    // draining faces including side shelves, which overstates the wet throat.
    const float c = static_cast<float>(flow.cells_per_tile());
    const int limit = static_cast<int>(4 * flow.cells_per_tile());
    if (limit == 0) {
        return nullptr;
    }
    // On a rear-facing fall the projected shelf can obscure the entire lip
    // in the height raster. Walk upstream to the first intact cross-section.
    const auto wet = [&](int start, int across, bool shelf) {
        for (int row = start; row <= start + 2; ++row) {
            const auto x = static_cast<int>(std::floor((lx - island_x) * c - dx * row - dy * across));
            const auto y = static_cast<int>(std::floor((ly - island_y) * c - dy * row + dx * across));
            const auto index = flow.cell_at(x, y);
            if (index != river::RiverFlow::npos &&
                (flow.cells()[index].level > kSeaLevel ||
                 (shelf && flow.cells()[index].river != river::RiverFlow::kPond))) {
                return true;
            }
        }
        return false;
    };
    int centre = 0;
    const auto bank = [&](int sign, int start, bool shelf) {
        int last = -1;
        for (int i = 0; i < limit && i <= last + 2; ++i) {
            if (wet(start, centre + i * sign, shelf)) {
                last = i;
            }
        }
        return last;
    };
    int left = -1, right = -1;
    const auto measured = [&] { return left >= 0 && right >= 0 && left + right >= 2; };
    for (int start = 0; start <= limit / 2; start += 2) {
        left = bank(-1, start, false);
        right = bank(1, start, false);
        if (measured()) {
            break;
        }
    }
    // At a tight bend the authored lip can sit over the inside bank.
    // Search at most half a tile sideways before using the receiving shelf.
    for (int i = 1; !measured() && i <= limit / 8; ++i) {
        for (const int sign : {-1, 1}) {
            centre = sign * i;
            left = bank(-1, 0, false);
            right = bank(1, 0, false);
            if (measured()) {
                break;
            }
        }
    }
    const float run = std::abs(px - lx) + std::abs(py - ly);
    const int pool = static_cast<int>(std::ceil(c * std::min(run + 0.5F, 2.0F)));
    for (int start = 0; !measured() && start >= -pool; start -= 2) {
        centre = 0;
        left = bank(-1, start, true);
        right = bank(1, start, true);
    }
    if (!measured()) {
        return nullptr;
    }
    const float width = (left + right + 1) / c;
    const float offset = (centre + (right - left) * 0.5F) / c;
    const auto [sx, sy] = tile_screen(-dy * offset, dx * offset, tw, th);
    m.lip_x += sx;
    m.lip_y += sy;
    m.pool_x += sx;
    m.pool_y += sy;
    m.half_width = 0.25F * tw * width;
    m.rim_slope = (axis_x ? th : -th) / tw;

    if (!jet) {
        // A bend can drain at right angles to its authored lip. Leave the
        // coastal current at its solved location in that case.
        return nullptr;
    }
    // Keep solved volume flux. Redirect some of the impact's kinetic energy
    // into the horizontal jet. The remainder is lost to mixing and aeration.
    jet->x = px - dy * offset;
    jet->y = py + dx * offset;
    jet->drop = m.drop_pixels / lambda * river::kUnitTiles;
    const float throat = jet->speed * std::clamp(jet->width / width, 0.5F, 2.0F);
    const fluid::FluidConfig water{};
    const float fall_energy = 2.0F * water.gravity() * (jet->drop / river::kUnitTiles);
    jet->speed = std::min(water.max_speed, std::sqrt(throat * throat + 0.12F * fall_energy));
    jet->width = width;
    return jet;
}

Shade shade(Sample value, std::uint64_t time_ms, float detail) {
    if (value.coverage <= 0.0F) {
        return {};
    }
    const float t = static_cast<float>(time_ms % 48000U) / 48000.0F;
    const float p = value.progress;
    // Parcel age follows sqrt(drop). Equal spacing in age opens up as
    // parcels accelerate, and the broken ribbons separate toward the pool.
    const float age = std::sqrt(std::min(p, 1.0F));
    const float cross = value.cross;
    const float seed = value.phase;
    const float ribbon = std::sin(kTau * (2.3F * cross + 0.23F * age + seed));
    const float parcels = std::sin(kTau * (3.1F * age - 96.0F * t + 0.42F * ribbon + seed));
    const float pool = std::max(0.0F, p - 1.0F) / (kPoolEnd - 1.0F);
    const float sheet = 1.0F - ramp(0.0F, 0.46F, pool);
    const float impact = ramp(0.78F, 1.0F, p) * (1.0F - ramp(0.0F, 1.0F, pool));
    const float radius = std::sqrt(cross * cross + 2.0F * pool * pool);
    const float ripples = std::sin(kTau * (2.0F * radius - 64.0F * t + seed));
    const float fine = unit(detail);
    const float beads = fine * ramp(0.67F, 0.94F, p) * sheet *
                        ramp(0.70F, 1.0F, ribbon * parcels);
    const float light = sheet * (0.15F + fine * (0.085F * ribbon + 0.058F * parcels)) +
                        0.22F * beads + impact * (0.12F + 0.084F * ripples);
    return {value.coverage * light, 0.0F,
            value.coverage * (0.15F * sheet + 0.23F * impact)};
}

} // namespace anno::render::cascade
