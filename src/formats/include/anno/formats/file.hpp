// Whole-file reads.
#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <system_error>
#include <vector>

#ifdef __linux__ // Android too
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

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

/// The bytes of a file for as long as `owner` lives. Mapped where the system can: only the parts in
/// use take memory, and the system may drop them again. Otherwise read as a whole.
struct FileView {
    std::shared_ptr<const void> owner;
    std::span<const std::uint8_t> bytes;
};

[[nodiscard]] inline std::optional<FileView> view_file(const std::filesystem::path& p) {
#ifdef __linux__
    if (const int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC); fd >= 0) {
        struct stat st{};
        void* at = MAP_FAILED;
        if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
            at = ::mmap(nullptr, static_cast<std::size_t>(st.st_size), PROT_READ, MAP_PRIVATE, fd, 0);
        }
        ::close(fd);
        if (at != MAP_FAILED) {
            const auto size = static_cast<std::size_t>(st.st_size);
            return FileView{std::shared_ptr<const void>(
                                at, [size](const void* q) { ::munmap(const_cast<void*>(q), size); }),
                            {static_cast<const std::uint8_t*>(at), size}};
        }
    }
#endif
    auto read = read_file(p);
    if (!read) {
        return std::nullopt;
    }
    auto kept = std::make_shared<const std::vector<std::uint8_t>>(std::move(*read));
    const std::span<const std::uint8_t> bytes(*kept);
    return FileView{std::move(kept), bytes};
}

} // namespace anno::formats
