// Rules a player chooses when setting up a game: accidents and the refund for demolished buildings.
#pragma once
#include <cstdint>

namespace anno::sim {

/// How often fires break out in towns (Enhanced Mode only).
enum FireLevel : std::uint8_t {
    kFiresOff = 0u,
    kFiresRare = 1u,     ///< a third as often as normal
    kFiresNormal = 2u,
    kFiresFrequent = 3u, ///< three times as often as normal
    kFireLevelMax = 3u,
};

/// Header tag 8. The defaults play as before the choice existed and emit 0 bytes, so older saves
/// keep their bytes and hashes.
struct GameplayRules {
    std::uint8_t fires = kFiresNormal;
    std::uint8_t droughts = 1;       ///< 0 = off; a scenario's own "no droughts" always holds
    std::uint8_t demolish_refund = 0; ///< percent of the building costs, 0..100
    [[nodiscard]] bool valid() const {
        return fires <= kFireLevelMax && droughts <= 1u && demolish_refund <= 100u;
    }
    friend bool operator==(const GameplayRules&, const GameplayRules&) = default;
};

/// Choices for a generated world that its WorldSettings already have a place for, so they are saved
/// there and not in GameplayRules. A scenario brings its own.
struct WorldChoices {
    std::uint8_t ai_difficulty = 2; ///< 0 (easiest) .. 3, prop2; the improved AI only
    std::uint8_t prices = 1;        ///< 0 low, 1 normal, 2 high: prop10, until a town sets its own
    std::uint8_t endless_ore = 0;   ///< 1 = no deposit runs out, as in the base game (prop14)
    [[nodiscard]] bool valid() const {
        return ai_difficulty <= 3u && prices <= 2u && endless_ore <= 1u;
    }
    friend bool operator==(const WorldChoices&, const WorldChoices&) = default;
};

/// A town without a fire catches one in 1 of this many checks; 0 = never.
[[nodiscard]] constexpr std::uint32_t fire_outbreak_odds(std::uint8_t level) {
    switch (level) {
    case kFiresOff: return 0u;
    case kFiresRare: return 360u;
    case kFiresFrequent: return 40u;
    default: return 120u;
    }
}

} // namespace anno::sim
