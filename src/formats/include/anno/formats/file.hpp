// Whole-file reads.
#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <system_error>
#include <vector>

namespace anno::formats {

/// The bytes of the regular file `p`, or nothing when it cannot be opened or read. One sized
/// read: an istreambuf_iterator copy took about a second for the 200 MB Anlagen file.
[[nodiscard]] inline std::optional<std::vector<std::uint8_t>>
read_file(const std::filesystem::path& p) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(p, ec)) {
        return std::nullopt;
    }
    std::ifstream in(p, std::ios::binary | std::ios::ate);
    if (!in) {
        return std::nullopt;
    }
    const std::streamoff size = in.tellg();
    if (size < 0) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> out(static_cast<std::size_t>(size));
    in.seekg(0, std::ios::beg);
    if (size > 0 && !in.read(reinterpret_cast<char*>(out.data()), size)) {
        return std::nullopt;
    }
    return out;
}

} // namespace anno::formats
