#include <cmath>

#include <doctest/doctest.h>

#include <anno/render/cascade.hpp>

namespace {

using anno::render::cascade::Marker;
using anno::render::cascade::project;
using anno::render::cascade::sample;
using anno::render::cascade::shade;

TEST_CASE("cascade follows a ballistic descent into the receiving pool") {
    const Marker fall{100.0F, 80.0F, 120.0F, 122.0F, 12.0F, 36.0F, 0.43F};
    const auto middle = sample(fall, 110.0F, 92.0F);
    CHECK(middle.progress == doctest::Approx(0.25F));
    CHECK(middle.cross == doctest::Approx(0.0F));
    CHECK(middle.coverage == doctest::Approx(1.0F));
    const auto impact = sample(fall, 120.0F, 122.0F);
    CHECK(impact.progress == doctest::Approx(1.0F));
    CHECK(impact.coverage == doctest::Approx(1.0F));
    const auto pool = sample(fall, 122.1F, 125.9F);
    CHECK(pool.progress == doctest::Approx(1.175F));
    CHECK(pool.coverage == doctest::Approx(0.5F));
    CHECK(sample(fall, 120.0F, 140.0F).coverage == 0.0F);
    CHECK(sample(fall, 140.0F, 92.0F).coverage == 0.0F);
}

TEST_CASE("cascade handles a projected sheet turning toward the camera") {
    const Marker fall{0.0F, 20.0F, 50.0F, 30.0F, 6.0F, 50.0F, 0.0F};
    // At this height the same screen row crosses the path at t=.2 and t=.6.
    CHECK(sample(fall, 10.0F, 14.0F).progress == doctest::Approx(0.04F));
    CHECK(sample(fall, 30.0F, 14.0F).progress == doctest::Approx(0.36F));
}

TEST_CASE("cascade fades in at the lip and at the tangent of an oblique fall") {
    const Marker fall{0, 0, 0, 40, 10, 40, 0};
    CHECK(sample(fall, 0, 0).coverage == 0.0F);
    CHECK(sample(fall, 0, 0.1F).coverage < 0.30F);
    CHECK(sample(fall, 0, 3.0F).coverage > 0.95F);
    const Marker back{0, 20, 50, 30, 6, 50, 0};
    CHECK(sample(back, 20, 12).coverage == 0.0F);
}

TEST_CASE("cascade shade moves through the fall without adding foam") {
    const auto water = sample({0.0F, 0.0F, 0.0F, 40.0F, 10.0F, 40.0F, 0.23F},
                              1.0F, 29.0F);
    const auto early = shade(water, 713U, 1.0F);
    const auto late = shade(water, 902U, 1.0F);
    CHECK(std::isfinite(early.light));
    CHECK(early.light != late.light);
    CHECK(early.foam == 0.0F);
    CHECK(late.foam == 0.0F);
    CHECK(early.tint > 0.0F);
    CHECK(shade(water, 48713U, 1.0F).light == doctest::Approx(early.light));
    CHECK(shade({}, 713U, 1.0F).light == 0.0F);
}

TEST_CASE("authored waterfall placement preserves its tier and animation seed") {
    anno::render::Prepared placed{};
    placed.first.anlage = 2702;
    placed.first.state = 64U << 8U;
    placed.first.x = 2;
    placed.first.y = 5;
    placed.second = {std::uint8_t{3}, std::uint8_t{3}};
    const auto origin = project(placed, {0, 0}, 0, {2, 1});
    const auto moved = project(placed, {17, -8}, 0, {2, 1});
    CHECK(origin.drop_pixels == 32.0F);
    CHECK(moved.lip_x == doctest::Approx(origin.lip_x + 17.0F));
    CHECK(moved.pool_y == doctest::Approx(origin.pool_y - 8.0F));
    CHECK(moved.phase == origin.phase);
    placed.first.rotation = 2;
    const auto flipped = project(placed, {0, 0}, 0, {2, 1});
    CHECK(flipped.pool_x - flipped.lip_x == doctest::Approx(origin.lip_x - origin.pool_x));
    placed.first.rotation = 1;
    const auto east = project(placed, {0, 0}, 0, {2, 1});
    CHECK(east.pool_x < east.lip_x);
    placed.first.state = 16U << 8U;
    const auto coastal = project(placed, {0, 0}, 0, {2, 1});
    CHECK(coastal.drop_pixels == 18.0F);
    CHECK(project(placed, {0, 0}, anno::render::kGroups, {2, 1}).drop_pixels == 0.0F);
    placed.first.anlage = 2703;
    CHECK(project(placed, {0, 0}, 0, {2, 1}).drop_pixels == 0.0F);
}

TEST_CASE("cascade joins descending authored tiers through a common pool in every rotation") {
    using anno::render::Prepared;
    using anno::render::cascade::Neighbours;
    // Two tiles downstream and one across, as at a bend between terraces.
    constexpr std::array<std::pair<int, int>, 4> moves{
        std::pair{1, 2}, {2, -1}, {-1, -2}, {-2, 1}};
    for (std::size_t rotation = 0; rotation < moves.size(); ++rotation) {
        Prepared top{};
        top.first.anlage = 2702;
        top.first.rotation = static_cast<std::uint8_t>(rotation);
        top.first.x = 14;
        top.first.y = 25;
        top.first.state = 64U << 8U;
        top.second = {std::uint8_t{3}, std::uint8_t{3}};
        Prepared lower = top;
        const auto [dx, dy] = moves[rotation];
        lower.first.x = static_cast<std::uint16_t>(top.first.x + dx);
        lower.first.y = static_cast<std::uint16_t>(top.first.y + dy);
        lower.first.state = 48U << 8U;
        const std::array falls{lower, top};
        const Neighbours context{falls, {}, {}};
        for (const std::size_t group : {0U, 1U}) {
            const auto upper = project(top, {733, -239}, group, {2059, 1000}, context);
            const auto next = project(lower, {733, -239}, group, {2059, 1000}, context);
            CHECK(upper.pool_x == doctest::Approx(next.lip_x));
            CHECK(upper.pool_y == doctest::Approx(next.lip_y));
            CHECK(sample(upper, next.lip_x, next.lip_y).coverage > 0.99F);
            const auto single = project(top, {733, -239}, group, {2059, 1000});
            CHECK(upper.pool_x != single.pool_x);
            CHECK(upper.lip_x == single.lip_x);
            CHECK(upper.phase == single.phase);
        }
    }
}

TEST_CASE("cascade measures a head drop and rejects unrelated neighbouring markers") {
    using anno::render::Prepared;
    Prepared top{};
    top.first.anlage = 2702;
    top.first.x = 8;
    top.first.y = 9;
    top.first.state = 48U << 8U;
    top.second = {std::uint8_t{3}, std::uint8_t{3}};
    Prepared river = top;
    river.first.anlage = 2705;
    river.first.y = 6;
    river.first.state = 60U << 8U;
    const std::array channels{river};
    const auto measured = project(top, {0, 0}, 0, {2, 1}, {{}, {}, channels});
    CHECK(measured.drop_pixels == 24.0F);
    const auto isolated = project(top, {0, 0}, 0, {2, 1});
    Prepared other = top;
    other.first.y = 11;
    auto unchanged = [&] {
        const std::array candidates{other};
        const auto m = project(top, {0, 0}, 0, {2, 1}, {candidates, {}, {}});
        CHECK(m.pool_x == isolated.pool_x);
        CHECK(m.pool_y == isolated.pool_y);
    };
    unchanged(); // parallel sheets at the same elevation
    other.first.state = 64U << 8U;
    unchanged(); // uphill
    other.first.state = 32U << 8U;
    other.first.rotation = 2;
    unchanged(); // faces the other way
    other.first.rotation = 0;
    other.first.anlage = 2703;
    unchanged(); // mouth
    other.first.anlage = 2702;
    other.first.x += 2;
    unchanged(); // neighbouring channel
}

} // namespace
