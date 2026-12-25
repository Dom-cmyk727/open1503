// The pictures of the original's ships, for the tests that need its files.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <vector>

#include <anno/app/figure_layer.hpp>
#include <anno/app/shipwreck.hpp>

namespace ship_art {

inline anno::app::ragdoll::ShipArt load(const std::filesystem::path& game, std::uint32_t kind,
                                        std::uint8_t colour = 0) {
    anno::app::FigureLayer layer(game);
    anno::app::ragdoll::ShipArt art;
    for (std::size_t act = 0; act < art.size(); ++act) {
        std::vector<anno::app::LiveFigureSnapshot> ships(16);
        for (std::uint8_t k = 0; k < 16; ++k) {
            ships[k].id = anno::sim::FigureId{k + 16u * act};
            ships[k].kind = kind;
            ships[k].colour = colour;
            ships[k].dir16 = k;
            ships[k].is_ship = true;
            ships[k].action =
                act == 0 ? anno::app::FigureAction::Idle : anno::app::FigureAction::Walk;
        }
        for (const auto& sprite :
             layer.build_sprites(ships, std::nullopt, anno::sim::PlayerId{0})) {
            if (sprite.figure_id == 0 || sprite.decorative) {
                continue;
            }
            const std::size_t k = (sprite.figure_id - 1) % 16;
            for (std::size_t g = 0; g < sprite.frames.size() && g < anno::render::kGroups; ++g) {
                if (const auto& f = sprite.frames[g]; f && f->id.figure == kind) {
                    art[act][g][k] = {f->image, f->frame.anchor_x, f->frame.anchor_y};
                }
            }
        }
    }
    return art;
}

} // namespace ship_art
