// The ship-founding transaction (task MAP-2; contract:;
// evidence). A FoundCmd is applied through
// Commands::apply (apply.cpp) like every command; this is the friend of World that does the work.
//
// Shape: preparation reads the world and decides; it writes nothing. Commit then applies every
// effect with no fallible step left: the single operation that can still refuse (building
// creation) runs first, on a city that exists only locally, and refuses without touching the
// island (create_building validates before it mutates, and creation_problem is the same function
// the preparation called). A rejected command therefore leaves the state hash, the PRNG cursor and
// every byte of the world unchanged.
//
// Reveal is ported literally, including the original's
// single-visit quirk; island objects (treasure, mountains) are not modelled and are named in the
// contract as omitted.
#pragma once

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include <anno/sim/apply.hpp>
#include <anno/sim/command.hpp>
#include <anno/sim/ids.hpp>
#include <anno/sim/island.hpp>
#include <anno/sim/reject.hpp>

namespace anno::sim {

struct Command;
struct Figure;

struct Founding {
    /// The main market a scout builds.
    enum : std::uint32_t { kScoutMarket = 1301 };

    /// Validates and applies one FoundCmd. Total. On success `records[0].building` is the new
    /// warehouse; on a rejection nothing changed.
    static ApplyResult apply(World& w, const Command& command, const FoundCmd& found,
                             const InAdvance* in_advance = nullptr);

    /// A scout standing on land: it founds with a main market where a ship founds with a warehouse,
    /// and pays from its own load.
    [[nodiscard]] static bool is_landed_scout(const Figure& f);

    /// The foreign warehouse (for a ship) or main market (for a scout) under the tile (x, y) that
    /// `type` would replace; `building` is invalid when there is none. `reject` says why it cannot
    /// be taken over yet: no war with its owner, more than a quarter of its strength left (the
    /// help pages only say "almost destroyed"; the quarter is ours), or too far away.
    struct Target {
        BuildingId building;
        std::int32_t x = 0, y = 0;
        std::uint8_t rotation = 0;
        Reject reject = Reject::None;
    };
    [[nodiscard]] static Target takeover_target(const World& w, PlayerId me, const Figure& founder,
                                                TypeId type, std::int32_t x, std::int32_t y);

    /// The reveal's centre: the origin plus (w - 1) / 2 and (h - 1) / 2 of
    /// the ACCEPTED rotation's footprint, truncated; not the parity terms the territory claim uses.
    [[nodiscard]] static std::pair<std::int64_t, std::int64_t>
    reveal_centre(std::int64_t origin_x, std::int64_t origin_y, std::uint32_t w, std::uint32_t h);

    /// Claim stage 2's selection of one object (
    /// ship-founding.md 16.2): whether the object on tile (ox, oy) is within reach of a claim
    /// centred on (cx, cy) with footprint w x h and the type's action radius `radius`.
    /// `table` is the half-width table of radius radius + 6 (territory::disc_profile). dy = cy -
    /// oy, or ((h-1) & 1) + (oy - cy) when oy is south of the centre; accept dy <= radius; likewise
    /// dx with w; accept dx <= table[dy]. All inclusive. NOT the reveal's geometry (radius + 8, no
    /// parity terms, a different table).
    [[nodiscard]] static bool object_in_reach(std::int64_t ox, std::int64_t oy, std::int64_t cx,
                                              std::int64_t cy, std::uint32_t w, std::uint32_t h,
                                              std::uint32_t radius,
                                              const std::vector<std::uint32_t>& table);

    /// The reveal's visited city: the lowest-numbered
    /// city owning a kept sample, i.e. a sample tile whose owner is not `neutral_owner`, is a
    /// present city of the island whose player mask lacks `player`, and lies within `radius` of the
    /// centre (cx, cy) by the half-width table `half_width` (index |dy|, inclusive); nullopt when
    /// none or when every present city already knows the player (the early-out through the
    /// island's complete word). Pure; reads the tile owners and the masks as they are.
    [[nodiscard]] static std::optional<std::uint32_t>
    reveal_city(const Island& island, std::uint32_t neutral_owner, PlayerId player, std::int64_t cx,
                std::int64_t cy, std::uint32_t radius,
                const std::vector<std::uint32_t>& half_width);

private:
    /// Replaces the target by the issuer's own building and hands over the service area: its tiles
    /// and every building standing on them except other warehouses and main markets, to the
    /// issuer's city on the island, or a new one. A refusal changes nothing.
    static ApplyResult take_over(World& w, PlayerId me, const FoundCmd& found, const Target& target,
                                 const InAdvance* in_advance);
};

} // namespace anno::sim
