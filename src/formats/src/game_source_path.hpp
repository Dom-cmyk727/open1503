#pragma once

#include <filesystem>

namespace anno::formats::detail {
// Resolve one component by the spelling on disk. Used after a native lookup misses.
std::filesystem::path match_component(const std::filesystem::path& directory,
                                      const std::filesystem::path& name);
} // namespace anno::formats::detail
