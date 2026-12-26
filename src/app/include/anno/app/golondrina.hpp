#pragma once

#include <vector>

#include <anno/assets/figure.hpp>
#include <anno/render/scene.hpp>

namespace anno::app {

/// Original artwork, independent of the installed FigurenHeader and figure volumes.
[[nodiscard]] std::vector<render::UnitSprite> golondrina_facings(bool sailing,
                                                                assets::figure::Rgb pennant);
[[nodiscard]] const assets::Rgba& golondrina_icon();

} // namespace anno::app
