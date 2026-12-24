// See burning_building.hpp.
#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <numeric>
#include <span>

#include <anno/app/burning_building.hpp>
#include <anno/app/view_rotate.hpp>
#include <anno/render/depth.hpp>
#include <anno/sim/building.hpp>

namespace anno::app {

namespace {

constexpr float kHeightTiles = 0.04f; // one HEIGHT unit in tiles (kHeightLift)
constexpr float kPerTile = static_cast<float>(render::depth::kPerTileSum);
constexpr float kPerHeight = static_cast<float>(render::depth::kPerHeight);
constexpr std::array<float, kFireLights> kLight{0.0f, 0.6f, 1.15f};

/// Pixels per HEIGHT unit.
float lift_px(render::Lift lift, std::size_t group) {
    return static_cast<float>(lift.num) / static_cast<float>(lift.den) *
           static_cast<float>(render::kTile[group].w) / static_cast<float>(render::kTile[0].w);
}

struct V3 {
    float x = 0, y = 0, z = 0;
};
V3 operator+(V3 a, V3 b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}
V3 operator-(V3 a, V3 b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}
V3 operator*(V3 a, float s) {
    return {a.x * s, a.y * s, a.z * s};
}
V3 operator*(V3 a, V3 b) {
    return {a.x * b.x, a.y * b.y, a.z * b.z};
}
float dot(V3 a, V3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
V3 cross(V3 a, V3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
float length(V3 a) {
    return std::sqrt(dot(a, a));
}
V3 unit(V3 a) {
    return a * (1.0f / std::max(length(a), 1e-6f));
}

constexpr V3 kToViewer{0.615f, 0.615f, 0.493f};
constexpr V3 kFire{1.0f, 0.44f, 0.11f}; // the colour of its light

float square(float v) {
    return v * v;
}
float clamp01(float v) {
    return std::clamp(v, 0.0f, 1.0f);
}
float smooth(float from, float to, float v) {
    const float t = clamp01((v - from) / (to - from));
    return t * t * (3.0f - 2.0f * t);
}

/// Hot matter from dark red over orange to yellow.
V3 glow(float heat) {
    const float t = clamp01(heat);
    return {std::min(t * 2.2f, 1.0f), std::clamp(t * 1.7f - 0.45f, 0.0f, 0.9f),
            std::clamp(t * 2.0f - 1.35f, 0.0f, 0.5f)};
}

std::uint32_t mix(std::uint32_t h, int value) {
    h = (h ^ static_cast<std::uint32_t>(value)) * 16777619u;
    return h ^ (h >> 15);
}
/// 0 .. 1, the same for the same numbers.
float random01(int seed, int a, int b = 0) {
    std::uint32_t h = mix(mix(mix(2166136261u, seed), a), b) * 2246822519u;
    h ^= h >> 13;
    return static_cast<float>(h) / 4294967296.0f;
}

/// Smooth randomness in space, 0 .. 1, with `scale` bumps per tile.
float noise(V3 p, float scale, int seed) {
    const std::array<float, 3> q{p.x * scale, p.y * scale, p.z * scale};
    std::array<int, 3> cell{};
    std::array<float, 3> part{};
    for (std::size_t c = 0; c < 3; ++c) {
        cell[c] = static_cast<int>(q[c]) - (q[c] < 0.0f ? 1 : 0);
        const float t = q[c] - static_cast<float>(cell[c]);
        part[c] = t * t * (3.0f - 2.0f * t);
    }
    const auto blend = [](float from, float to, float t) { return from + (to - from) * t; };
    std::array<float, 2> across{};
    for (int a = 0; a < 2; ++a) {
        const std::uint32_t row = mix(static_cast<std::uint32_t>(seed), cell[0] + a);
        std::array<float, 2> down{};
        for (int b = 0; b < 2; ++b) {
            const std::uint32_t column = mix(row, cell[1] + b);
            down[static_cast<std::size_t>(b)] =
                blend(random01(static_cast<int>(column), cell[2]),
                      random01(static_cast<int>(column), cell[2] + 1), part[2]);
        }
        across[static_cast<std::size_t>(a)] = blend(down[0], down[1], part[1]);
    }
    return blend(across[0], across[1], part[0]);
}

float cloudy(V3 p, float scale, int seed) {
    return 0.55f * noise(p, scale, seed) + 0.28f * noise(p, scale * 2.1f, seed + 1) +
           0.17f * noise(p, scale * 4.3f, seed + 2);
}

/// The sum of `v` over the square of 2r + 1 pixels around each pixel.
std::vector<float> box_sum(std::vector<float> v, int w, int h, int r) {
    std::vector<double> sums(static_cast<std::size_t>(std::max(w, h)) + 1);
    const auto along = [&](int count, int step, std::size_t first) {
        for (int i = 0; i < count; ++i) {
            sums[static_cast<std::size_t>(i) + 1] =
                sums[static_cast<std::size_t>(i)] + v[first + static_cast<std::size_t>(i * step)];
        }
        for (int i = 0; i < count; ++i) {
            v[first + static_cast<std::size_t>(i * step)] =
                static_cast<float>(sums[static_cast<std::size_t>(std::min(i + r + 1, count))] -
                                   sums[static_cast<std::size_t>(std::max(i - r, 0))]);
        }
    };
    for (int y = 0; y < h; ++y) {
        along(w, 1, static_cast<std::size_t>(y * w));
    }
    for (int x = 0; x < w; ++x) {
        along(h, w, static_cast<std::size_t>(x));
    }
    return v;
}

/// The house behind one picture; places are in tiles from the footprint's centre, z upwards.
struct House {
    const BuildingPicture& pic;
    float tile_w, tile_h, lift; // pixels per tile and per HEIGHT unit
    float scale;                // 1 in the largest pictures
    std::vector<std::uint8_t> solid{};
    std::vector<V3> at{}, normal{};
    std::vector<float> rough{}; // how far the surroundings are from a flat face; leaves, edges

    [[nodiscard]] std::pair<float, float> project(V3 p) const {
        return {(p.y - p.x) * tile_w * 0.5f,
                (p.x + p.y) * tile_h * 0.5f - p.z / kHeightTiles * lift};
    }
};

House rebuild(const BuildingView& view, std::size_t group) {
    const BuildingPicture& pic = view.pictures[group];
    House house{pic, static_cast<float>(render::kTile[group].w),
                static_cast<float>(render::kTile[group].h), lift_px(view.lift, group), 0.0f};
    house.scale = house.tile_w / static_cast<float>(render::kTile[0].w);
    const float half_w = house.tile_w * 0.5f, half_h = house.tile_h * 0.5f;
    const float per_row = kPerHeight / house.lift;
    const float per_sum = kPerTile + per_row * half_h;
    const int w = pic.width, h = pic.height;
    const auto n = static_cast<std::size_t>(w * h);
    house.solid.resize(n);
    house.at.resize(n);
    house.normal.resize(n);
    house.rough.assign(n, 9.0f);
    for (std::size_t i = 0; i < n; ++i) {
        // Both the pixel's row and its depth are sums of x + y and the height: solve for the two.
        const float sx = static_cast<float>(static_cast<int>(i) % w + pic.left) + 0.5f;
        const float sy = static_cast<float>(static_cast<int>(i) / w + pic.top) + 0.5f;
        const float sum = (pic.nearer[i] + per_row * sy) / per_sum, diff = sx / half_w;
        house.solid[i] = pic.rgba[i * 4 + 3] > 76 ? 1 : 0;
        house.at[i] = {(sum - diff) * 0.5f, (sum + diff) * 0.5f,
                       (sum * half_h - sy) / house.lift * kHeightTiles};
    }
    // The faces: the plane that fits the depths around each pixel best.
    constexpr int kReach = 4;
    struct Offset {
        int dx, dy;
        float limit;
    };
    std::vector<Offset> offsets;
    for (int dy = -kReach; dy <= kReach; dy += 2) {
        for (int dx = -kReach; dx <= kReach; dx += 2) {
            offsets.push_back(
                {dx, dy,
                 1.5f + 1.3f / house.scale *
                            std::hypot(static_cast<float>(dx), static_cast<float>(dy))});
        }
    }
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const auto i = static_cast<std::size_t>(y * w + x);
            if (house.solid[i] == 0) {
                continue;
            }
            float c = 0, sx = 0, sy = 0, sd = 0, sxx = 0, sxy = 0, syy = 0, sxd = 0, syd = 0,
                  sdd = 0;
            for (const Offset& o : offsets) {
                const int px = x + o.dx, py = y + o.dy;
                if (px < 0 || py < 0 || px >= w || py >= h) {
                    continue;
                }
                const auto j = static_cast<std::size_t>(py * w + px);
                const float d = pic.nearer[j] - pic.nearer[i];
                if (house.solid[j] == 0 || std::abs(d) >= o.limit) {
                    continue;
                }
                const auto fx = static_cast<float>(o.dx), fy = static_cast<float>(o.dy);
                c += 1.0f;
                sx += fx;
                sy += fy;
                sd += d;
                sxx += fx * fx;
                sxy += fx * fy;
                syy += fy * fy;
                sxd += fx * d;
                syd += fy * d;
                sdd += d * d;
            }
            sxx -= sx * sx / c;
            sxy -= sx * sy / c;
            syy -= sy * sy / c;
            sxd -= sx * sd / c;
            syd -= sy * sd / c;
            const float det = sxx * syy - sxy * sxy;
            float across = 0.0f, down = 0.25f / house.scale;
            if (det > 1e-3f) {
                across = (sxd * syy - syd * sxy) / det;
                down = (syd * sxx - sxd * sxy) / det;
                const float off = sdd - sd * sd / c - across * sxd - down * syd;
                house.rough[i] = std::sqrt(std::max(off, 0.0f) / c) * house.scale;
            }
            const float sum_x = across / per_sum, sum_y = (down + per_row) / per_sum;
            const float to_z = kHeightTiles / house.lift;
            const V3 right{(sum_x - 1.0f / half_w) * 0.5f, (sum_x + 1.0f / half_w) * 0.5f,
                           to_z * half_h * sum_x};
            const V3 below{sum_y * 0.5f, sum_y * 0.5f, to_z * (half_h * sum_y - 1.0f)};
            const V3 face = unit(cross(right, below));
            house.normal[i] = dot(face, kToViewer) < 0.0f ? face * -1.0f : face;
        }
    }
    return house;
}

V3 colour_at(const BuildingPicture& pic, std::size_t i) {
    return V3{static_cast<float>(pic.rgba[i * 4]), static_cast<float>(pic.rgba[i * 4 + 1]),
              static_cast<float>(pic.rgba[i * 4 + 2])} *
           (1.0f / 255.0f);
}
float brightness(V3 c) {
    return dot(c, {0.3f, 0.59f, 0.11f});
}

/// 1 at the window panes: small dark patches of a wall, about as high as wide along its slant.
std::vector<float> find_panes(const House& house) {
    const BuildingPicture& pic = house.pic;
    const int w = pic.width, h = pic.height;
    const auto n = static_cast<std::size_t>(w * h);
    std::vector<float> light(n), count(n), panes(n);
    for (std::size_t i = 0; i < n; ++i) {
        count[i] = house.solid[i] != 0 ? 1.0f : 0.0f;
        light[i] = count[i] * brightness(colour_at(pic, i));
    }
    const auto around = box_sum(light, w, h, 9), covered = box_sum(count, w, h, 9);
    std::vector<std::uint8_t> dark(n);
    for (std::size_t i = 0; i < n; ++i) {
        const V3 c = colour_at(pic, i);
        const bool leaves = c.y > c.x * 1.08f && c.y > c.z * 1.25f;
        dark[i] = house.solid[i] != 0 && std::abs(house.normal[i].z) < 0.35f &&
                  house.at[i].z > 0.12f && house.rough[i] < 0.9f && !leaves && light[i] < 0.30f &&
                  light[i] < 0.58f * around[i] / std::max(covered[i], 1.0f);
    }
    std::vector<int> patch;
    for (std::size_t first = 0; first < n; ++first) {
        if (dark[first] == 0) {
            continue;
        }
        patch.assign(1, static_cast<int>(first));
        dark[first] = 0;
        int x0 = w, x1 = 0;
        std::array<float, 2> low{1e9f, 1e9f}, high{-1e9f, -1e9f};
        for (std::size_t k = 0; k < patch.size(); ++k) {
            const int x = patch[k] % w, y = patch[k] / w;
            x0 = std::min(x0, x);
            x1 = std::max(x1, x + 1);
            for (std::size_t s = 0; s < 2; ++s) { // walls run down to the right or to the left
                const float row =
                    static_cast<float>(y) + (s == 0 ? -0.5f : 0.5f) * static_cast<float>(x);
                low[s] = std::min(low[s], row);
                high[s] = std::max(high[s], row + 1.0f);
            }
            const std::array<std::pair<bool, int>, 4> next{{{x > 0, patch[k] - 1},
                                                            {x + 1 < w, patch[k] + 1},
                                                            {y > 0, patch[k] - w},
                                                            {y + 1 < h, patch[k] + w}}};
            for (const auto& [inside, j] : next) {
                if (inside && dark[static_cast<std::size_t>(j)] != 0) {
                    dark[static_cast<std::size_t>(j)] = 0;
                    patch.push_back(j);
                }
            }
        }
        const auto size = static_cast<float>(patch.size()), wide = static_cast<float>(x1 - x0);
        const float tall = std::min(high[0] - low[0], high[1] - low[1]);
        if (size >= 5.0f && size <= 260.0f && wide <= 20.0f && tall <= 24.0f &&
            tall <= 4.0f * wide && wide <= 2.2f * tall + 1.0f && size > 0.55f * tall * wide) {
            for (const int i : patch) {
                panes[static_cast<std::size_t>(i)] = 1.0f;
            }
        }
    }
    return panes;
}

/// `panes` of the largest picture for the pixels of a smaller one.
std::vector<float> shrink(const std::vector<float>& panes, const House& from, const House& to) {
    constexpr int kParts = 4;
    std::vector<float> out(to.solid.size());
    const float f = from.tile_w / to.tile_w;
    for (std::size_t i = 0; i < out.size() * kParts * kParts; ++i) {
        const auto pixel = static_cast<int>(i / (kParts * kParts));
        const auto part = static_cast<int>(i % (kParts * kParts));
        const auto place = [&](int whole, int sub, int origin) {
            return static_cast<int>(std::floor(
                (static_cast<float>(whole + origin) + (static_cast<float>(sub) + 0.5f) / kParts) *
                f));
        };
        const int x = place(pixel % to.pic.width, part % kParts, to.pic.left) - from.pic.left;
        const int y = place(pixel / to.pic.width, part / kParts, to.pic.top) - from.pic.top;
        if (x >= 0 && y >= 0 && x < from.pic.width && y < from.pic.height) {
            out[static_cast<std::size_t>(pixel)] +=
                panes[static_cast<std::size_t>(y * from.pic.width + x)] / (kParts * kParts);
        }
    }
    return out;
}

struct Hole {
    V3 centre, normal, up, across; // up the slope and along it
    float radius = 0;              // 0: not open yet
    float size = 0, largest = 0;   // of its flames, now and in the end
    float front = 0;               // x + y at its lower rim in the end
};

/// The size of the flames in a hole that has opened to `share` of its last radius.
float flames(float share) {
    return std::min(1.35f * share, 1.0f);
}

/// Where it burns: broad roof faces high up. The first hole opens quickly and then grows slowly,
/// the others break open later. `step` decides on nothing but their size.
std::vector<Hole> choose_holes(const House& house, int width, int depth, int step, int seed) {
    const float room = std::min(0.30f * static_cast<float>(std::min(width, depth)), 1.08f);
    const bool big = width * depth >= 25;
    const float burnt = static_cast<float>(step) / static_cast<float>(kBurnSteps);
    const std::vector<float> opens =
        big ? std::vector{0.0f, 0.15f, 0.3f, 0.5f, 0.74f} : std::vector{0.0f, 0.5f, 0.74f};
    const int w = house.pic.width, h = house.pic.height;
    const std::size_t n = house.solid.size();

    std::vector<float> heights;
    for (std::size_t i = 0; i < n; ++i) {
        if (house.solid[i] != 0) {
            heights.push_back(house.at[i].z);
        }
    }
    if (heights.empty()) {
        return {};
    }
    // Masts and spires do not count: their few pixels are above this.
    const auto high = heights.begin() +
                      static_cast<std::ptrdiff_t>(static_cast<double>(heights.size() - 1) * 0.93);
    std::nth_element(heights.begin(), high, heights.end());
    const float top = std::max(*high, 0.05f);
    std::vector<float> roof(n);
    for (std::size_t i = 0; i < n; ++i) {
        roof[i] = house.solid[i] != 0 && house.normal[i].z > 0.25f && house.at[i].z > 0.38f * top &&
                          house.rough[i] < 0.9f
                      ? 1.0f
                      : 0.0f;
    }
    if (std::accumulate(roof.begin(), roof.end(), 0.0f) < 30.0f) { // no roof: just high up
        for (std::size_t i = 0; i < n; ++i) {
            roof[i] = house.solid[i] != 0 && house.at[i].z > 0.5f * top ? 1.0f : 0.0f;
        }
    }

    std::vector<Hole> holes;
    for (int k = 0; k < static_cast<int>(opens.size()); ++k) {
        const bool main = k == 0 || big;
        const float needs = std::min(main ? 0.8f : 0.5f, room);
        const int r = std::max(2, static_cast<int>(needs * 31.5f));
        const auto area = box_sum(roof, w, h, r);
        const auto share = [&](std::size_t i) {
            return area[i] / static_cast<float>((2 * r + 1) * (2 * r + 1));
        };
        float best = -9.0f;
        std::size_t at = n;
        for (std::size_t i = 0; i < n; ++i) {
            if (roof[i] == 0.0f) {
                continue;
            }
            const V3 p = house.at[i];
            const bool taken = std::any_of(holes.begin(), holes.end(), [&](const Hole& o) {
                return length(p - o.centre) < std::max(1.5f * needs, 0.9f);
            });
            const float score =
                share(i) + 0.30f * std::min(p.z / top, 1.2f) + 0.30f * noise(p, 1.3f, seed + 7 * k);
            if (!taken && score > best) {
                best = score;
                at = i;
            }
        }
        if (at == n) {
            break;
        }
        Hole hole;
        hole.centre = house.at[at];
        const float open = clamp01((burnt - opens[static_cast<std::size_t>(k)]) /
                                   (1.0f - opens[static_cast<std::size_t>(k)]));
        const float grown = k == 0 ? std::pow(open, 0.7f) : open;
        const float radius = main ? room : 0.62f * room;
        hole.radius = grown * radius;
        hole.largest = std::min(width, depth) < 2 || !main || share(at) < 0.2f ? 0.5f : 1.0f;
        hole.size = hole.largest * flames(grown);
        const int cx = static_cast<int>(at) % w, cy = static_cast<int>(at) / w;
        for (int y = std::max(0, cy - 6); y < std::min(h, cy + 7); ++y) {
            for (int x = std::max(0, cx - 6); x < std::min(w, cx + 7); ++x) {
                const auto i = static_cast<std::size_t>(y * w + x);
                hole.normal = hole.normal + house.normal[i] * roof[i];
            }
        }
        hole.normal = unit(hole.normal);
        hole.up = hole.normal.z > 0.97f ? V3{-0.707f, -0.707f, 0.0f}
                                        : unit(V3{0, 0, 1} - hole.normal * hole.normal.z);
        hole.across = cross(hole.up, hole.normal);
        hole.front = hole.centre.x + hole.centre.y +
                     (radius + 0.1f) *
                         std::hypot(hole.across.x + hole.across.y, (hole.up.x + hole.up.y) / 0.85f);
        holes.push_back(hole);
    }
    return holes;
}

/// 0 .. 1: soot, embers and lit windows come with the hole and are not there before it.
float begun(const Hole& hole) {
    return smooth(0.0f, 0.3f, hole.radius);
}

/// The whole picture in each light; what a pixel has become of.
struct Painted {
    std::array<std::vector<std::uint8_t>, kFireLights> rgba;
    std::vector<std::uint8_t> open; // seen through a hole
    std::vector<std::uint8_t> beam; // a rafter or lath across one
};

Painted paint(const House& house, std::span<const Hole> holes, const std::vector<float>& panes,
              int width, int depth, int seed) {
    const BuildingPicture& pic = house.pic;
    const int w = pic.width, h = pic.height;
    const std::size_t n = house.solid.size();
    const float pixel = 1.0f / (59.16f * house.scale); // tiles along a tile's edge

    // The panes near the fire, the shine around them and the soot above them.
    std::vector<float> lit(n), soot(n);
    for (std::size_t i = 0; i < n; ++i) {
        if (panes[i] <= 0.0f) {
            continue;
        }
        float near = 0.0f;
        for (const Hole& o : holes) {
            const V3 q = house.at[i] - o.centre;
            const float reach = length(q * V3{1, 1, 0.6f}) / (0.6f + 0.6f * o.radius);
            near = std::max(near, begun(o) * clamp01(1.6f - reach));
        }
        lit[i] = panes[i] * near * (0.55f + 0.9f * noise(house.at[i], 2.0f, seed + 21));
    }
    const int r = std::max(1, static_cast<int>(std::lround(4.0f * house.scale)));
    const auto shine = box_sum(lit, w, h, r);
    for (std::size_t i = n - static_cast<std::size_t>(w); i-- > 0;) {
        const std::size_t below = i + static_cast<std::size_t>(w);
        soot[i] = std::max(soot[below] * (1.0f - 0.13f / house.scale), std::min(lit[below], 1.0f));
    }
    soot = box_sum(std::move(soot), w, h, 1);

    Painted out;
    out.open.resize(n);
    out.beam.resize(n);
    out.rgba.fill(pic.rgba);
    for (std::size_t i = 0; i < n; ++i) {
        if (house.solid[i] == 0) {
            continue;
        }
        const V3 p = house.at[i], normal = house.normal[i];
        const float stays = (normal.z < 0.25f ? 0.30f : 0.0f) + (p.z < 0.3f ? 9.0f : 0.0f) +
                            (house.rough[i] > 1.2f ? 0.25f : 0.0f); // walls, the yard, leaves
        std::optional<float> ragged, smudged;
        float edge = 9.0f, rim = 9.0f, sooty = 0.0f, coals = 0.0f, ember = 0.0f, light = 0.0f;
        bool beam = false;
        for (const Hole& o : holes) {
            const V3 q = p - o.centre;
            const float u = dot(q, o.across), v = dot(q, o.up), off = dot(q, o.normal);
            float d = std::sqrt(u * u + square(0.85f * v) + square(0.7f * off)) - o.radius + stays;
            if (d < 0.66f) { // beyond, the ragged edge is out of reach
                if (!ragged) {
                    ragged = 0.55f * (cloudy(p, 2.6f, seed) - 0.5f) +
                             0.16f * (noise(p, 13.0f, seed + 5) - 0.5f);
                }
                d += *ragged * std::min(1.0f, o.radius / 0.6f);
            }
            // Soot goes up the slope.
            float s =
                std::sqrt(u * u + square(v > 0.0f ? 0.42f * v : v) + square(0.5f * off)) - o.radius;
            if (s < 0.9f) {
                if (!smudged) {
                    smudged = 0.5f * (cloudy(p, 2.2f, seed + 9) - 0.5f);
                }
                s += *smudged;
            }
            sooty =
                std::max(sooty, begun(o) * smooth(0.62f, -0.02f,
                                                  std::max(s, -0.1f) + (p.z < 0.3f ? 0.6f : 0.0f)));
            if (d < 0.02f && std::abs(off) < 0.22f) {
                // Rafters up the slope, laths across: near the rim they last longest.
                const float rafter = std::floor(u / 0.23f);
                const float rest =
                    0.16f + 0.75f * random01(seed + 3, static_cast<int>(rafter)) * o.radius;
                if (d > -rest &&
                    std::abs(u / 0.23f - rafter - 0.5f) * 0.23f < std::max(0.030f, 0.5f * pixel)) {
                    beam = true;
                    ember = std::max(ember, std::exp(-square((d + rest) / 0.05f)));
                }
                const float lath = std::floor(v / 0.13f);
                if (house.scale > 0.9f && std::abs(v / 0.13f - lath - 0.5f) * 0.13f < 0.013f &&
                    d > -(0.04f + 0.30f * random01(seed + 4, static_cast<int>(rafter),
                                                   static_cast<int>(lath)))) {
                    beam = true;
                }
            }
            if (d < 0.0f) {
                // Where the line of sight meets the floor of coals under the roof.
                const V3 f = p - kToViewer * ((p.z - (o.centre.z - 0.62f)) / kToViewer.z);
                float heat = clamp01(1.25f - std::hypot(f.x - o.centre.x, f.y - o.centre.y) /
                                                 (1.35f * o.radius)) *
                             (0.35f + 1.1f * cloudy(f, 4.5f, seed + 11));
                const float joist = dot(f, o.across) / 0.3f;
                if (std::abs(joist - std::floor(joist) - 0.5f) < 0.12f) {
                    heat *= 0.45f;
                }
                coals = std::max(coals, heat);
            }
            edge = std::min(edge, d);
            rim = std::min(rim, d + 0.3f * (1.0f - begun(o)));
            const float size = o.size;
            const auto shine_on = [&](V3 lamp, float power, float reach) {
                const V3 l = lamp - p;
                const float far = length(l) + 1e-3f;
                light += power * (0.12f + 0.88f * std::max(dot(l, normal) / far, 0.0f)) /
                         (1.0f + square(far / reach));
            };
            shine_on(o.centre + o.normal * (0.30f * size) + V3{0, 0, 0.55f * size}, size,
                     0.75f * size);
            shine_on(o.centre + o.normal * 0.12f, 0.55f * size, 0.40f * size);
        }
        // No light at the edge of the plot: the neighbouring ground does not get any.
        const float inland = smooth(0.0f, 0.7f,
                                    std::min(static_cast<float>(width) * 0.5f - std::abs(p.x),
                                             static_cast<float>(depth) * 0.5f - std::abs(p.y)));
        light *= inland + (1.0f - inland) * smooth(0.3f, 1.0f, p.z);
        light *= 0.45f + 0.55f * smooth(0.0f, 0.7f, p.z); // by day it hardly reaches the ground

        const bool open = edge < 0.0f;
        beam = beam && open;
        out.open[i] = open ? 1 : 0;
        out.beam[i] = beam ? 1 : 0;
        const float grain = beam || open ? noise(p, 30.0f, seed + 61) : 0.0f;
        float black = sooty;
        if (black > 0.0f) {
            black *= 0.62f + 0.9f * (cloudy(p, 7.0f, seed + 31) - 0.35f);
        }
        if (soot[i] > 0.0f && lit[i] <= 0.0f && normal.z < 0.35f) {
            black += 0.75f * soot[i] / 9.0f * (0.5f + noise(p, 11.0f, seed + 33));
        }
        black = clamp01(black);
        float hot = 0.0f; // the glowing rim and cracks running away from it
        if (!open && rim < 0.3f) {
            hot = 0.95f * std::exp(-square(rim / std::max(0.022f, 0.6f * pixel))) *
                  smooth(0.38f, 0.62f, noise(p, 9.0f, seed + 41));
            if (std::abs(cloudy(p, 8.0f, seed + 51) - 0.5f) < 0.018f) {
                hot += 0.55f * smooth(0.30f, 0.02f, rim);
            }
        }
        const V3 was = colour_at(pic, i);
        const float grey = brightness(was);
        const V3 faded = was * (1.0f - 0.55f * black) + V3{grey, grey, grey} * (0.55f * black);
        const float halo = shine[i] / static_cast<float>((2 * r + 1) * (2 * r + 1));
        for (std::size_t step = 0; step < kFireLights; ++step) {
            const float power = kLight[step];
            const bool cold = step == 0;
            V3 c;
            if (cold) { // charred wood over ash in the daylight, burnt-out windows
                c = beam ? V3{0.045f, 0.040f, 0.037f} +
                               V3{1.0f, 0.93f, 0.87f} * (0.42f * grey * grain)
                    : open ? V3{0.040f, 0.034f, 0.031f} +
                                 V3{0.30f, 0.28f, 0.26f} * (coals * (0.45f + 0.75f * grain))
                           : faded * ((1.0f - 0.76f * black) * (lit[i] > 0.15f ? 0.35f : 1.0f));
            } else if (beam) {
                c = V3{0.045f, 0.032f, 0.026f} * (1.0f + 3.0f * grain) *
                        (V3{1, 1, 1} + kFire * (2.2f * power)) +
                    glow(ember * (0.5f + 0.5f * power));
            } else if (open) {
                c = V3{0.022f, 0.012f, 0.008f} + glow(coals * (0.45f + 0.62f * power));
            } else {
                c = faded * (1.0f - 0.86f * black) *
                        (V3{1, 1, 1} + kFire * (6.0f * power * light)) +
                    kFire * (0.05f * power * light) + glow(hot * (0.55f + 0.45f * power)) +
                    glow(lit[i] * (0.55f + 0.5f * power)) * 1.1f + kFire * (0.55f * power * halo);
            }
            const auto store = [&](std::size_t channel, float value, float before) {
                if (value > 0.75f) { // film-like shoulder instead of a hard limit on the firelight
                    value = std::max(0.75f + 0.25f * (1.0f - std::exp(-(value - 0.75f) / 0.25f)),
                                     std::min(value, before));
                }
                out.rgba[step][i * 4 + channel] =
                    static_cast<std::uint8_t>(clamp01(value) * 255.0f + 0.5f);
            };
            store(0, c.x, was.x);
            store(1, c.y, was.y);
            store(2, c.z, was.z);
        }
    }
    return out;
}

/// The pixels of `rgba` that `keep` wants as picture `index` of `sprite`, which must have its
/// place.
template <class Keep>
void add_frame(render::UnitSprite& sprite, const BuildingView& view, std::size_t group,
               const std::vector<std::uint8_t>& rgba, std::uint32_t index, Keep&& keep) {
    const BuildingPicture& pic = view.pictures[group];
    int x0 = pic.width, y0 = pic.height, x1 = 0, y1 = 0;
    for (int i = 0; i < pic.width * pic.height; ++i) {
        if (rgba[static_cast<std::size_t>(i) * 4 + 3] != 0 && keep(static_cast<std::size_t>(i))) {
            x0 = std::min(x0, i % pic.width);
            x1 = std::max(x1, i % pic.width + 1);
            y0 = std::min(y0, i / pic.width);
            y1 = std::max(y1, i / pic.width + 1);
        }
    }
    if (x0 >= x1) {
        sprite.frames.emplace_back();
        return;
    }
    auto image = std::make_shared<render::Rgba>();
    image->width = static_cast<std::uint16_t>(x1 - x0);
    image->height = static_cast<std::uint16_t>(y1 - y0);
    image->pixels.resize(static_cast<std::size_t>((x1 - x0) * (y1 - y0)) * 4);
    image->z.resize(sprite.on_building ? image->pixels.size() / 4 : 0);
    std::size_t to = 0;
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x, ++to) {
            const auto i = static_cast<std::size_t>(y * pic.width + x);
            if (sprite.on_building) {
                image->z[to] = static_cast<std::uint8_t>(static_cast<std::int8_t>(
                    std::clamp(std::floor(0.5f - pic.nearer[i]), -128.0f, 127.0f)));
            }
            if (keep(i)) {
                std::copy_n(rgba.begin() + static_cast<std::ptrdiff_t>(i * 4), 4,
                            image->pixels.begin() + static_cast<std::ptrdiff_t>(to * 4));
            }
        }
    }
    const auto at = sprite.anchor(group, view.lift), centre = view.centre(group);
    formats::figuren::Frame frame;
    frame.width = image->width;
    frame.height = image->height;
    frame.anchor_x = static_cast<std::int16_t>(at.first - centre.first - pic.left - x0);
    frame.anchor_y = static_cast<std::int16_t>(at.second - centre.second - pic.top - y0);
    sprite.frames.push_back(render::UnitFrame{
        frame, std::move(image), render::UnitFrameId{true, kBurntBuildingFigId, index}});
}

} // namespace

std::pair<int, int> BuildingView::centre(std::size_t group) const {
    render::UnitSprite sprite;
    sprite.x = x;
    sprite.y = y;
    sprite.z = z;
    return sprite.anchor(group, lift);
}

std::optional<BuildingView> view_building(const sim::Building& b, const sim::World& world,
                                          const render::Scene* scene, std::uint8_t cam_rot) {
    const auto* type = world.types().find(b.type);
    const auto [w, h] = type != nullptr ? sim::footprint(*type, b.rotation)
                                        : std::pair<std::uint32_t, std::uint32_t>{2u, 2u};
    const ViewRect r = world_to_view_rect(b.x, b.y, static_cast<int>(w), static_cast<int>(h),
                                          static_cast<int>(world.settings().world_width),
                                          static_cast<int>(world.settings().world_height), cam_rot);
    BuildingView view;
    view.width = r.w;
    view.depth = r.h;
    view.x = static_cast<float>(r.x) + static_cast<float>(r.w) * 0.5f;
    view.y = static_cast<float>(r.y) + static_cast<float>(r.h) * 0.5f;
    view.z = static_cast<float>(b.byte0f);
    if (scene == nullptr || scene->lift.num <= 0 || b.type.v > 0xFFFFu) {
        return view;
    }
    view.lift = scene->lift;
    const auto isl = std::find_if(scene->islands.begin(), scene->islands.end(), [&](const auto& i) {
        return r.x >= i.x && r.y >= i.y && r.x < i.x + static_cast<int>(i.width) &&
               r.y < i.y + static_cast<int>(i.height);
    });
    if (isl == scene->islands.end()) {
        return std::nullopt;
    }
    const auto index = static_cast<std::size_t>(isl - scene->islands.begin());
    const auto id = static_cast<std::uint16_t>(b.type.v);
    const auto x = static_cast<std::uint16_t>(r.x - isl->x);
    const auto y = static_cast<std::uint16_t>(r.y - isl->y);
    std::size_t colour = 0; // of the owner; preview_sprites leaves it out
    for (const auto& [o, size] : scene->island_lists(index).other) {
        if (o.anlage == id && o.x == x && o.y == y) {
            colour = std::size_t{o.player_colour()} << 8;
        }
    }
    for (std::size_t g = 0; g < render::kGroups; ++g) {
        std::vector<std::pair<render::SpriteDraw, std::shared_ptr<const render::Rgba>>> parts;
        constexpr int kFar = std::numeric_limits<int>::max();
        int left = kFar, top = kFar, right = -kFar, bottom = -kFar;
        // shortcut: the few buildings that move as a whole (1327, 3516, 3603) burn in their first
        // picture; take the pixels that change out of the skin if that ever shows.
        for (render::SpriteDraw& d :
             scene->preview_sprites(index, id, world_to_view_rot4(b.rotation, cam_rot), x, y,
                                    b.byte0f, g, 0, render::AnimFilter::StillOnly)) {
            if (d.is_shadow() || d.frame == nullptr) {
                continue;
            }
            std::get<1>(d.key) |= colour;
            auto image = scene->sprites.get(scene->anlagen, d.key, *d.frame);
            if (!image) {
                continue;
            }
            const auto box = d.rect();
            left = std::min(left, box[0]);
            top = std::min(top, box[1]);
            right = std::max(right, box[0] + static_cast<int>(image->width));
            bottom = std::max(bottom, box[1] + static_cast<int>(image->height));
            parts.emplace_back(d, std::move(image));
        }
        if (parts.empty()) {
            view.pictures = {};
            return view;
        }
        BuildingPicture& pic = view.pictures[g];
        const auto centre = view.centre(g);
        pic.width = right - left;
        pic.height = bottom - top;
        pic.left = left - centre.first;
        pic.top = top - centre.second;
        pic.nearer.resize(static_cast<std::size_t>(pic.width * pic.height));
        pic.rgba.resize(pic.nearer.size() * 4);
        // A part's own depths count from its anchor; see the depth test of sprite_fs in gpu.wgsl.
        const float lift = lift_px(view.lift, g);
        const float per_row =
            2.0f * kPerTile / (41.2402f * static_cast<float>(render::kTile[g].w) / 84.0f);
        const float per_height =
            2.0f * kPerTile * lift / static_cast<float>(render::kTile[g].h) + kPerHeight;
        for (const auto& [d, image] : parts) {
            const auto box = d.rect();
            const float base = static_cast<float>(d.anchor.second - centre.second) * per_row +
                               (static_cast<float>(d.height) - view.z) * per_height;
            const bool depths = image->z.size() * 4 == image->pixels.size();
            for (std::size_t i = 0; i < image->pixels.size() / 4; ++i) {
                if (image->pixels[i * 4 + 3] == 0) {
                    continue;
                }
                const int px = static_cast<int>(i % image->width);
                const int py = static_cast<int>(i / image->width);
                const float nearer =
                    base + (depths
                                ? -static_cast<float>(static_cast<std::int8_t>(image->z[i]))
                                : static_cast<float>(d.frame->anchor_y - py) * kPerHeight / lift);
                const auto to =
                    static_cast<std::size_t>((box[1] - top + py) * pic.width + box[0] - left + px);
                if (pic.rgba[to * 4 + 3] == 0 || nearer >= pic.nearer[to] - 1.0f) {
                    std::copy_n(image->pixels.begin() + static_cast<std::ptrdiff_t>(i * 4), 4,
                                pic.rgba.begin() + static_cast<std::ptrdiff_t>(to * 4));
                    pic.nearer[to] = nearer;
                }
            }
        }
    }
    return view;
}

BurntBuilding burn_building(const BuildingView& view, std::uint32_t seed, int step,
                            std::uint32_t first_id) {
    BurntBuilding out;
    const int noise_seed = static_cast<int>(seed & 0xFFFFu);
    std::uint32_t next_id = first_id;
    std::vector<House> houses;
    for (std::size_t g = 0; g < render::kGroups; ++g) {
        houses.push_back(rebuild(view, g));
    }
    const House& large = houses.front();
    const auto holes = choose_holes(large, view.width, view.depth, step, noise_seed);
    if (holes.empty()) {
        FireSeat seat;
        seat.x = view.x;
        seat.y = view.y;
        seat.z = view.z;
        seat.size = flames(static_cast<float>(step) / static_cast<float>(kBurnSteps));
        seat.foot = {{{0, 40}, {0, 20}, {0, 10}}};
        out.seats.push_back(std::move(seat));
        return out;
    }
    const auto panes = find_panes(large);
    const std::span open(holes.begin(), std::find_if(holes.begin(), holes.end(), [](const Hole& o) {
                             return o.radius <= 0.0f;
                         }));
    std::array<Painted, render::kGroups> painted;
    for (std::size_t g = 0; g < render::kGroups; ++g) {
        painted[g] = paint(houses[g], open, g == 0 ? panes : shrink(panes, large, houses[g]),
                           view.width, view.depth, noise_seed);
    }
    const auto stand = [&](float x, float y) {
        render::UnitSprite sprite;
        sprite.x = view.x + x;
        sprite.y = view.y + y;
        sprite.z = view.z;
        sprite.depth_test = true;
        return sprite;
    };
    for (std::size_t light = 0; light < kFireLights; ++light, ++next_id) {
        out.skin[light] = stand(0.0f, 0.0f);
        out.skin[light].on_building = true;
        for (std::size_t g = 0; g < render::kGroups; ++g) {
            const auto& now = painted[g].rgba[light];
            const auto& was = view.pictures[g].rgba;
            add_frame(out.skin[light], view, g, now, next_id, [&](std::size_t i) {
                return step >= kBurnSteps - 1 || std::abs(now[i * 4] - was[i * 4]) > 1 ||
                       std::abs(now[i * 4 + 1] - was[i * 4 + 1]) > 1 ||
                       std::abs(now[i * 4 + 2] - was[i * 4 + 2]) > 1;
            });
        }
    }
    for (const Hole& hole : holes) {
        // The flames stand under the roof, in the plane of the hole's lower rim: the renderer hides
        // them behind everything beyond it, the front picture behind what is nearer than their
        // foot.
        const V3 root = hole.centre - hole.normal * (0.06f + 0.28f * hole.largest);
        const float sum = root.x + root.y, diff = root.y - root.x;
        const auto sprite = stand((hole.front - diff) * 0.5f, (hole.front + diff) * 0.5f);
        FireSeat seat;
        seat.x = sprite.x;
        seat.y = sprite.y;
        seat.z = view.z;
        seat.size = hole.size;
        for (std::size_t g = 0; g < render::kGroups; ++g) {
            const auto [fx, fy] = houses[g].project(root);
            const auto at = sprite.anchor(g, view.lift), centre = view.centre(g);
            seat.foot[g] = {at.first - centre.first - static_cast<int>(std::lround(fx)),
                            at.second - centre.second - static_cast<int>(std::lround(fy))};
        }
        for (std::size_t light = 1; light < kFireLights; ++light, ++next_id) {
            seat.front[light] = sprite;
            for (std::size_t g = 0; g < render::kGroups; ++g) {
                const House& house = houses[g];
                const auto [fx, fy] = house.project(root);
                const float reach = hole.largest * house.scale;
                add_frame(
                    seat.front[light], view, g, painted[g].rgba[light], next_id,
                    [&](std::size_t i) {
                        const float s = house.at[i].x + house.at[i].y;
                        const float dx = static_cast<float>(static_cast<int>(i) % house.pic.width +
                                                            house.pic.left) -
                                         fx;
                        const float dy = static_cast<float>(static_cast<int>(i) / house.pic.width +
                                                            house.pic.top) -
                                         fy;
                        return house.solid[i] != 0 && s > sum && s < hole.front + 0.1f &&
                               (painted[g].open[i] == 0 || painted[g].beam[i] != 0) &&
                               std::abs(dx) < 90.0f * reach && dy < 30.0f * reach &&
                               dy > -260.0f * reach;
                    });
            }
        }
        out.seats.push_back(std::move(seat));
    }
    return out;
}

} // namespace anno::app
