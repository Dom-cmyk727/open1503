// Seed compatibility with GameSessionDriver::load_save_file and sim-replay's unwrap_app_save.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <anno/app/loader.hpp>
#include <anno/formats/file.hpp>
#include <anno/formats/result.hpp>
#include <anno/net/protocol.hpp>
#include <anno/sim/world.hpp>

namespace anno::mp_soak {

struct LoadedSeedBlob {
    std::vector<std::uint8_t> sim_bytes;
    std::vector<app::PlacedIsland> placed_islands;
    std::string map_name = "mp_soak";
    bool enhanced_rules = true;
};

namespace seed_detail {
inline constexpr std::uint32_t kAppMagic = 0x53333531u;    // "153S"
inline constexpr std::uint32_t kLegacyMagic = 0x3335314Fu; // "O153", old soak only
inline constexpr std::uint32_t kVersion = 1u;
inline constexpr std::uint32_t kMaxVersion = 2u;
inline constexpr std::size_t kMaxEntries = 512;
inline constexpr std::size_t kMaxName = 256;
inline constexpr std::size_t kMaxPath = 512;

// World::load validates the checksum, versions and contents against the actual registry.
inline bool is_sim_frame(std::span<const std::uint8_t> bytes) {
    return bytes.size() >= 12 && bytes[0] == 'A' && bytes[1] == '3' && bytes[2] == 'S' &&
           bytes[3] == 'V';
}

inline bool valid_placement(const app::PlacedIsland& pi, std::string_view file) {
    // load_placed_scene requires unsigned 16-bit island coordinates.
    return pi.x >= 0 && pi.x <= 65535 && pi.y >= 0 && pi.y <= 65535 &&
           (!file.empty() || !pi.inline_bytes.empty()) &&
           file.size() <= kMaxPath && file.find('\0') == std::string_view::npos;
}
} // namespace seed_detail

[[nodiscard]] inline formats::Result<LoadedSeedBlob, std::string>
load_seed_blob(const std::filesystem::path& path) {
    auto raw = formats::read_file(path);
    if (!raw) {
        return "cannot open seed file: " + path.string();
    }
    LoadedSeedBlob out;
    if (seed_detail::is_sim_frame(*raw)) {
        out.sim_bytes = std::move(*raw);
        return out;
    }
    net::WireReader r(*raw);
    const auto magic = r.u32();
    const auto version = r.u32();
    if (!r.ok() || (magic != seed_detail::kAppMagic && magic != seed_detail::kLegacyMagic) ||
        version < seed_detail::kVersion || version > seed_detail::kMaxVersion) {
        return std::string("expected raw A3SV or version 1-2 of 153S or legacy O153");
    }
    // Legacy O153 also used origin 1 for generated maps. Render from the placement table.
    const auto origin = r.u8();
    const auto enhanced = r.u8();
    (void)r.u32(); // The session assigns local players independently of the save owner.
    out.map_name = r.str(seed_detail::kMaxName);
    (void)r.str(seed_detail::kMaxPath); // scenario path
    if (!r.ok() || origin > 1u || enhanced > 1u) {
        return std::string("invalid seed map metadata");
    }
    out.enhanced_rules = enhanced != 0;
    const auto np = r.u32();
    if (!r.ok() || np > seed_detail::kMaxEntries) {
        return std::string("invalid seed island count");
    }
    out.placed_islands.reserve(np);
    for (std::uint32_t i = 0; i < np; ++i) {
        app::PlacedIsland pi;
        pi.number = r.u32();
        pi.x = r.i32();
        pi.y = r.i32();
        const auto file = r.str(seed_detail::kMaxPath);
        if (version >= 2u) {
            const auto comp = r.bytes(16u * 1024u * 1024u);
            if (!r.ok()) {
                return "corrupt inline island payload at index " + std::to_string(i);
            }
            if (!comp.empty()) {
                auto dec = net::decompress_bytes(comp, 32u * 1024u * 1024u);
                if (!dec) {
                    return "failed to decompress inline island at index " + std::to_string(i) +
                           ": " + dec.error();
                }
                pi.inline_bytes = std::move(dec).value();
            }
        }
        if (!r.ok() || !seed_detail::valid_placement(pi, file)) {
            return "invalid seed island placement at index " + std::to_string(i);
        }
        pi.file = file;
        out.placed_islands.push_back(std::move(pi));
    }
    const auto nl = r.u32();
    if (!r.ok() || nl > seed_detail::kMaxEntries) {
        return std::string("invalid seed scenario link count");
    }
    for (std::uint32_t i = 0; i < nl; ++i) {
        (void)r.u32();
        (void)r.str(seed_detail::kMaxPath);
        if (!r.ok()) {
            return std::string("invalid seed scenario link");
        }
    }
    const auto length = r.u32();
    if (!r.ok() || r.remaining() < length) {
        return std::string("seed sim payload length does not match file");
    }
    const auto payload =
        std::span<const std::uint8_t>(*raw).subspan(raw->size() - r.remaining(), length);
    if (!seed_detail::is_sim_frame(payload)) {
        return std::string("expected A3SV sim payload in seed");
    }
    out.sim_bytes.assign(payload.begin(), payload.end());
    return out;
}

// Only generated, enhanced Endless worlds are exported. Reuse the exact Turn-0 bytes
// distributed to the peers and write them directly after the small app header.
[[nodiscard]] inline bool write_o153_seed(const std::filesystem::path& path,
                                          std::span<const std::uint8_t> sim_bytes,
                                          std::span<const app::PlacedIsland> placed,
                                          std::string_view map_name) {
    if (!seed_detail::is_sim_frame(sim_bytes) ||
        sim_bytes.size() > std::numeric_limits<std::uint32_t>::max() ||
        placed.size() > seed_detail::kMaxEntries || map_name.size() > seed_detail::kMaxName) {
        return false;
    }
    net::WireWriter wr;
    wr.u32(seed_detail::kAppMagic);
    wr.u32(seed_detail::kVersion);
    wr.u8(0u);  // GameSessionDriver::MapOrigin::Endless
    wr.u8(1u);  // enhanced rules
    wr.u32(1u); // local player
    wr.str(map_name);
    wr.str(""); // scenario path
    wr.u32(static_cast<std::uint32_t>(placed.size()));
    for (const auto& pi : placed) {
        const auto file = pi.file.string();
        if (!seed_detail::valid_placement(pi, file)) {
            return false;
        }
        wr.u32(pi.number);
        wr.i32(pi.x);
        wr.i32(pi.y);
        wr.str(file);
    }
    wr.u32(0u); // scenario links
    wr.u32(static_cast<std::uint32_t>(sim_bytes.size()));
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) {
        return false;
    }
    f.write(reinterpret_cast<const char*>(wr.data().data()),
            static_cast<std::streamsize>(wr.data().size()));
    f.write(reinterpret_cast<const char*>(sim_bytes.data()),
            static_cast<std::streamsize>(sim_bytes.size()));
    f.close();
    return f.good();
}

[[nodiscard]] inline bool write_o153_seed(const std::filesystem::path& path,
                                          const sim::World& world,
                                          std::span<const app::PlacedIsland> placed,
                                          std::string_view map_name) {
    return write_o153_seed(path, world.save(), placed, map_name);
}

} // namespace anno::mp_soak
