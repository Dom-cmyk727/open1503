// Ships that are shot at, break in two and sink, made from the original's pictures.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <numeric>
#include <optional>
#include <set>
#include <span>
#include <vector>

#include <doctest/doctest.h>

#include <anno/app/ship_battle.hpp>
#include <anno/test/game_dir.hpp>

#include "ship_art.hpp"

using namespace anno::app::ragdoll;
using anno::render::kGroups;

namespace {

constexpr std::array<std::uint32_t, 8> kShips{1501, 1502, 1503, 1504, 1505, 1506, 1507, 1508};

std::shared_ptr<const ShipModel> model(const std::filesystem::path& game, std::uint32_t kind) {
    auto made = ShipModel::make(kind, ship_art::load(game, kind));
    REQUIRE(made != nullptr);
    return made;
}

/// Where the ship has what pixel `q` of picture `pic` shows at full size.
V3 place(const ShipModel::Spots& spots, const Hull::View& v, std::size_t pic, std::size_t q) {
    const PictureAxes a = picture_axes(static_cast<double>(pic));
    const auto w = static_cast<std::size_t>(v.w);
    const double right = static_cast<double>(q % w) + 0.5 - v.ax - spots.ox;
    const double down = static_cast<double>(q / w) + 0.5 - v.ay;
    const double deep = static_cast<double>(spots.depth[pic][q]);
    const double front = kFlat * down + kUp * deep;
    return {right * a.rx + front * a.nx, right * a.ry + front * a.ny, kFlat * deep - kUp * down};
}

bool differ(std::uint32_t a, std::uint32_t b, int by) {
    return std::ranges::any_of(std::array{0U, 8U, 16U}, [&](std::uint32_t s) {
        return std::abs(static_cast<int>(a >> s & 255U) - static_cast<int>(b >> s & 255U)) > by;
    });
}

} // namespace

TEST_CASE("ship battle: an unhurt ship is the game's picture, and still when it breaks") {
    const auto game = anno::test::game_dir();
    if (!game) {
        MESSAGE("ANNO1503_GAME_DIR not set, skipped");
        return;
    }
    for (const std::uint32_t kind : kShips) {
        CAPTURE(kind);
        const auto ship = model(*game, kind);
        const bool armed = kind != 1502 && kind != 1503 && kind != 1505;
        CHECK(ship->guns.empty() != armed);
        CHECK(!ship->masts.empty());
        for (std::size_t pic = 0; pic < 16; pic += 3) {
            CAPTURE(pic);
            const std::size_t act = pic & 1U;
            Hull hull(ship);
            for (std::size_t g = 0; g < kGroups; ++g) {
                const Picture& own = ship->spots(act, g).pictures[pic];
                const Hull::View& v = hull.view(pic, g, act);
                std::size_t wrong = 0;
                for (std::size_t q = 0; q < v.px.size(); ++q) {
                    const std::uint8_t* c = &own.image->pixels[4 * q];
                    wrong += c[3] == 0 ? v.px[q] != 0 : v.px[q] == 0 || differ(v.px[q], pack_rgb(c[0], c[1], c[2]), 0);
                }
                CHECK(wrong == 0);
            }
            // The moment it breaks the pieces still make the same picture.
            const Hull::View& v = hull.view(pic, 0, act);
            const Wreck w = wreck(hull, 0, pic, act, heading(static_cast<double>(pic)), {}, 0, 7);
            std::vector<std::uint32_t> px(v.px.size());
            std::vector<double> near(px.size(), -1e9);
            const Sight look = sight(0);
            for (const Chunk& c : w.parts) {
                for (std::size_t j = 0; j < c.pieces.own; ++j) {
                    const auto& at = c.pieces.at[j];
                    const V3 p = c.body->where({at[0], at[1], at[2]});
                    const double front = dot(p, look.front);
                    const auto x = static_cast<int>(std::floor(dot(p, look.right) + ship->axis)) + v.ax;
                    const auto y = static_cast<int>(std::floor(front * kFlat - p.z * kUp)) + v.ay;
                    if (x < 0 || y < 0 || x >= v.w || y >= v.h) {
                        continue;
                    }
                    const auto q = static_cast<std::size_t>(y * v.w + x);
                    if (const double d = front * kUp + p.z * kFlat; d > near[q]) {
                        near[q] = d;
                        px[q] = c.pieces.rgb[j];
                    }
                }
            }
            std::size_t wrong = 0, all = 0;
            for (std::size_t q = 0; q < px.size(); ++q) {
                all += v.px[q] != 0;
                wrong += (v.px[q] != 0) != (px[q] != 0) || differ(v.px[q], px[q], 20);
            }
            CHECK(static_cast<double>(wrong) < 0.025 * static_cast<double>(all));
        }
    }
}

TEST_CASE("ship battle: holes stay where they are, and what was hit is gone") {
    const auto game = anno::test::game_dir();
    if (!game) {
        MESSAGE("ANNO1503_GAME_DIR not set, skipped");
        return;
    }
    for (const std::uint32_t kind : kShips) {
        CAPTURE(kind);
        const auto ship = model(*game, kind);
        Dice dice(3);
        Hull hull(ship), whole(ship);
        const auto shoot = [&](Hull& at, V3 from) {
            at.strike(aim(*ship, 0, from, at.holes(), dice), 11, 0, 0, kUnturned, {}, 0, dice, nullptr);
        };
        shoot(hull, {0, 1, 0});
        const V3 first = hull.holes().front().c;
        std::size_t far = 0, changed = 0;
        const auto each = [&](Hull& of, const auto& see) {
            for (std::size_t act = 0; act < 2; ++act) {
                const ShipModel::Spots& spots = ship->spots(act, 0);
                for (std::size_t pic = 0; pic < 16; ++pic) {
                    const Hull::View &v = of.view(pic, 0, act), &old = whole.view(pic, 0, act);
                    const std::set<std::size_t> behind(v.filled.begin(), v.filled.end());
                    for (std::size_t q = 0; q < v.px.size(); ++q) {
                        if (old.px[q] != 0) {
                            see(place(spots, v, pic, q), v.px[q], old.px[q], behind.contains(q));
                        }
                    }
                }
            }
        };
        each(hull, [&](V3 p, std::uint32_t now, std::uint32_t old, bool) {
            changed += now != old;
            far += now != old && length(p - first) > 47;
        });
        CHECK(changed > 100);
        CHECK(far == 0);

        for (int i = 0; i < 14; ++i) {
            shoot(hull, {0, i % 2 == 0 ? 1.0 : -1.0, 0});
        }
        for (std::size_t i = 0; i < std::min<std::size_t>(2, ship->guns.size()); ++i) {
            const V3 g = ship->guns[i];
            hull.strike({g, {0, g.y > 0 ? 1.0 : -1.0, 0}}, 10, 0, 0, kUnturned, {}, 0, dice, nullptr);
            CHECK(hull.lost(i));
        }
        std::size_t sea = 0, cut = 0, seen = 0;
        each(hull, [&](V3 p, std::uint32_t now, std::uint32_t old, bool behind) {
            sea += now == 0 && p.z < ship->slice(p.x).hi - 0.5;
            cut += now == 0 && ship->pole(p);
            for (std::size_t i = 0; now == old && !behind && i < ship->guns.size(); ++i) {
                const V3 g = ship->guns[i];
                seen += hull.lost(i) && std::hypot(p.x - g.x, p.z - g.z) < 4.5 &&
                        p.y * (g.y > 0 ? 1 : -1) > std::abs(g.y) - 23;
            }
        });
        CHECK(sea == 0);
        CHECK(cut == 0);
        CHECK(seen == 0);

        while (!hull.holes().empty()) {
            hull.mend();
        }
        std::size_t marks = 0;
        each(hull, [&](V3, std::uint32_t now, std::uint32_t old, bool) { marks += now != old; });
        CHECK(marks == 0);
    }
}

TEST_CASE("ship battle: a damaged ship turns evenly from one picture to the next") {
    const auto game = anno::test::game_dir();
    if (!game) {
        MESSAGE("ANNO1503_GAME_DIR not set, skipped");
        return;
    }
    for (const std::uint32_t kind : {1502U, 1506U}) {
        const auto ship = model(*game, kind);
        Hull hull(ship);
        Dice dice(3);
        for (int i = 0; i < 6; ++i) {
            hull.strike(aim(*ship, 0, {0, i % 2 == 0 ? 1.0 : -1.0, 0}, hull.holes(), dice), 11, 0, 0,
                        kUnturned, {}, 0, dice, nullptr);
        }
        for (const std::size_t act : {std::size_t{0}, std::size_t{1}}) {
            CAPTURE(kind);
            CAPTURE(act);
            std::vector<double> steps;
            Picture last;
            for (int i = 0; i <= 20; ++i) {
                const Picture now = hull.picture(2.8667 + i / 75.0, 0, act);
                REQUIRE(now.image);
                if (last.image) {
                    // Always as large, so that the game can repaint it where it is.
                    REQUIRE(now.image->pixels.size() == last.image->pixels.size());
                    std::size_t moved = 0, all = 0;
                    for (std::size_t q = 0; q < now.image->pixels.size(); q += 4) {
                        const auto* a = &now.image->pixels[q];
                        const auto* b = &last.image->pixels[q];
                        all += a[3] != 0;
                        moved += std::abs(a[0] * a[3] - b[0] * b[3]) > 20 * 255 ||
                                 std::abs(a[1] * a[3] - b[1] * b[3]) > 20 * 255;
                    }
                    steps.push_back(static_cast<double>(moved) / static_cast<double>(all));
                }
                last = now;
            }
            std::ranges::sort(steps);
            CHECK(steps.back() < 1.9 * steps[steps.size() / 2]);
        }
    }
}

TEST_CASE("ship battle: a beaten ship blows up and goes down with all that is left of it") {
    const auto game = anno::test::game_dir();
    if (!game) {
        MESSAGE("ANNO1503_GAME_DIR not set, skipped");
        return;
    }
    const ShipBattle::Place at{0, 0, 2, 0};
    const std::array end{ShipBattle::Event{0.02, ShipBattle::End{}}};
    for (const std::uint32_t kind : kShips) {
        CAPTURE(kind);
        const auto ship = model(*game, kind);
        ShipBattle battle(ship, 7, 0, at);
        CHECK(battle.quiet());
        battle.run(0.05, at, end);
        CHECK(battle.broken());
        battle.run(6, at, {});
        CHECK(!battle.quiet());
        battle.run(17, at, {});
        battle.run(28, at, {});
        CHECK(battle.quiet());
        CHECK(!battle.paint({}).battle.image);
    }
    // The same fight looks the same wherever it is calculated.
    const auto ship = model(*game, 1501);
    std::array<ShipBattle, 2> twins{ShipBattle(ship, 7, 0, at), ShipBattle(ship, 7, 0, at)};
    std::array<ShipBattle::Pictures, 2> seen;
    for (std::size_t i = 0; i < 2; ++i) {
        for (int k = 1; k <= 30; ++k) {
            twins[i].run(k / 30.0, at, k == 1 ? std::span<const ShipBattle::Event>(end)
                                               : std::span<const ShipBattle::Event>());
        }
        seen[i] = twins[i].paint({});
        REQUIRE(seen[i].battle.image);
        REQUIRE(seen[i].water.image);
    }
    CHECK(seen[0].battle.image->pixels == seen[1].battle.image->pixels);
    CHECK(seen[0].water.image->pixels == seen[1].water.image->pixels);
}
