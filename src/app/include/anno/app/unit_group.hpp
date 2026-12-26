#pragma once

#include <algorithm>
#include <cstddef>
#include <numeric>
#include <span>
#include <vector>

#include <anno/sim/ids.hpp>

namespace anno::app {

/// Where each member of a group goes when the group is sent to `goal`: a square block around it,
/// `spacing` tiles apart, in which everyone keeps the place he has among the others now, so their
/// ways do not cross. `standing` is where they are; the result has the same order.
[[nodiscard]] inline std::vector<sim::TileXY>
group_targets(std::span<const sim::TileXY> standing, sim::TileXY goal, int spacing) {
    const std::size_t n = standing.size();
    std::size_t cols = 1;
    while (cols * cols < n) {
        ++cols;
    }
    std::vector<std::size_t> order(n);
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return standing[a].y < standing[b].y;
    });
    const int rows = static_cast<int>((n + cols - 1) / cols);
    std::vector<sim::TileXY> out(n, goal);
    for (std::size_t first = 0; first < n; first += cols) {
        const std::size_t end = std::min(n, first + cols);
        const auto row = std::span(order).subspan(first, end - first);
        std::stable_sort(row.begin(), row.end(), [&](std::size_t a, std::size_t b) {
            return standing[a].x < standing[b].x;
        });
        for (std::size_t i = 0; i < row.size(); ++i) {
            const int c = 2 * static_cast<int>(i) - static_cast<int>(row.size()) + 1;
            const int r = 2 * static_cast<int>(first / cols) - rows + 1;
            out[row[i]] = {goal.x + c * spacing / 2, goal.y + r * spacing / 2};
        }
    }
    return out;
}

} // namespace anno::app
