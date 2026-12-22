#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include <anno/audio/audio.hpp>

namespace anno::audio {

// Real-time ambient scheduler split into two buses:
//   - Bus::Voice (Speech & Voices bus): market criers matched strictly to present StallKinds,
//     tavern chatter, and doctor/bathhouse calls.
//   - Bus::Sfx (SFX bus): market hall bustle, sheep bleats, and woodcutter chopping.
// Independent of building count, simulation speed, and game RNG; preserves deadlines when a
// source briefly leaves the view and returns.
struct AmbientSchedule {
    enum class Bus : std::uint8_t { Voice = 0, Sfx = 1 };
    enum Kind : unsigned {
        Stall = 0,
        Tavern = 1,
        Doctor = 2,
        Market = 3,
        Sheep = 4,
        Woodcutter = 5,
        Count = 6,
    };

    Kind current_voice = Count;
    Kind current_sfx = Count;
    std::array<std::uint64_t, Count> due{};
    std::array<unsigned, Count> variant{};
    std::array<unsigned, kStallKindCount> stall_variant{};
    unsigned stall_cursor = 0;
    std::uint64_t next_voice = 0;
    std::uint64_t next_sfx = 0;

    static constexpr Bus bus_of(Kind k) {
        return (k == Stall || k == Tavern || k == Doctor) ? Bus::Voice : Bus::Sfx;
    }

    static float gain(Kind kind, const Ambience& levels) {
        switch (kind) {
        case Stall: return levels.max_stall() * 0.36F;
        case Tavern: return levels.tavern * 0.36F;
        case Doctor: return levels.doctor * 0.36F;
        case Market: return levels.market * 0.32F;
        case Sheep: return levels.sheep * 0.36F;
        case Woodcutter: return levels.woodcutter * 0.42F;
        default: return 0.0F;
        }
    }

    static std::string_view stall_clip(StallKind kind, unsigned n) {
        // Verified against Anno 1503 History Edition Samples/ WAV transcriptions so early
        // colonies never hear cloth/spice/wine/jewelry criers for goods they do not stock.
        static constexpr std::array<std::string_view, 8> kFoodSalt{
            "w4.wav", "w5.wav", "w9.wav", "w16.wav", "m6.wav", "Nahrungsstand.wav", "w6.wav",
            "m11.wav"};
        static constexpr std::array<std::string_view, 3> kLeather{"w19.wav", "w10.wav", "m13.wav"};
        static constexpr std::array<std::string_view, 3> kCloth{"w3.wav", "w10.wav", "m13.wav"};
        static constexpr std::array<std::string_view, 5> kTobaccoSpice{
            "m3.wav", "m4.wav", "m8.wav", "w1.wav", "Gewuerzstand.wav"};
        static constexpr std::array<std::string_view, 3> kClothingSilk{
            "w7.wav", "w11.wav", "m15.wav"};
        static constexpr std::array<std::string_view, 3> kWine{"m5.wav", "w6.wav", "m16.wav"};
        static constexpr std::array<std::string_view, 4> kLampOil{
            "w10.wav", "w11.wav", "m13.wav", "m15.wav"};
        static constexpr std::array<std::string_view, 4> kJewelry{
            "w12.wav", "w13.wav", "m18.wav", "w10.wav"};
        static constexpr std::array<std::string_view, 7> kGeneric{
            "w6.wav", "w10.wav", "w11.wav", "m11.wav", "m13.wav", "m15.wav", "m16.wav"};

        switch (kind) {
        case StallKind::FoodSalt: return kFoodSalt[n % kFoodSalt.size()];
        case StallKind::Leather: return kLeather[n % kLeather.size()];
        case StallKind::Cloth: return kCloth[n % kCloth.size()];
        case StallKind::TobaccoSpice: return kTobaccoSpice[n % kTobaccoSpice.size()];
        case StallKind::ClothingSilk: return kClothingSilk[n % kClothingSilk.size()];
        case StallKind::Wine: return kWine[n % kWine.size()];
        case StallKind::LampOil: return kLampOil[n % kLampOil.size()];
        case StallKind::Jewelry: return kJewelry[n % kJewelry.size()];
        default: return kGeneric[n % kGeneric.size()];
        }
    }

    // Called only when the previous ambient sample on `bus` has finished.
    std::string choose_bus(Bus bus, const Ambience& levels, std::uint64_t now_ms) {
        auto& next_bus = (bus == Bus::Voice) ? next_voice : next_sfx;
        auto& cur_bus = (bus == Bus::Voice) ? current_voice : current_sfx;
        if (now_ms < next_bus) {
            return {};
        }
        static constexpr std::array<Kind, 3> kVoiceKinds{Stall, Tavern, Doctor};
        static constexpr std::array<Kind, 3> kSfxKinds{Market, Sheep, Woodcutter};
        static constexpr std::array<unsigned, Count> kMinCooldownMs{
            34000u, 32000u, 34000u, 22000u, 17000u, 14000u};
        const auto& kinds = (bus == Bus::Voice) ? kVoiceKinds : kSfxKinds;

        std::size_t start = 0;
        for (std::size_t idx = 0; idx < kinds.size(); ++idx) {
            if (kinds[idx] == cur_bus) {
                start = (idx + 1u) % kinds.size();
                break;
            }
        }
        for (std::size_t i = 0; i < kinds.size(); ++i) {
            const Kind k = kinds[(start + i) % kinds.size()];
            if (gain(k, levels) <= 0.0F || now_ms < due[k]) {
                continue;
            }
            cur_bus = k;
            const unsigned n = variant[k]++;
            const std::uint64_t bus_gap =
                (bus == Bus::Voice ? (12000u + now_ms % 4001u) : (6000u + now_ms % 3001u));
            next_bus = now_ms + bus_gap;
            due[k] = now_ms + kMinCooldownMs[k] + now_ms % 5001u;

            if (k == Stall) {
                for (std::size_t s = 0; s < kStallKindCount; ++s) {
                    const std::size_t sk = (stall_cursor + s) % kStallKindCount;
                    if (levels.stalls[sk] > 0.0F) {
                        stall_cursor = static_cast<unsigned>((sk + 1u) % kStallKindCount);
                        const unsigned sv = stall_variant[sk]++;
                        return std::string(stall_clip(static_cast<StallKind>(sk), sv));
                    }
                }
                return {};
            }
            if (k == Tavern) {
                static constexpr std::array<std::string_view, 5> kTavern{
                    "Wirtshaus.wav", "m2.wav", "Wirtshaus1.wav", "m7.wav", "Wirtshaus2.wav"};
                return std::string(kTavern[n % kTavern.size()]);
            }
            if (k == Doctor) {
                static constexpr std::array<std::string_view, 6> kDoctor{
                    "m9.wav", "w2.wav", "m12.wav", "w15.wav", "w8.wav", "m1.wav"};
                return std::string(kDoctor[n % kDoctor.size()]);
            }
            if (k == Market) {
                return "Markthaupt" + std::to_string(1u + n % 3u) + ".wav";
            }
            if (k == Sheep) {
                return "Schaf" + std::to_string(1u + n % 2u) + ".wav";
            }
            static constexpr std::array<std::string_view, 3> kWoodcutter{
                "Axt1.wav", "Axt Hit Holz.wav", "Axt2.wav"};
            return std::string(kWoodcutter[n % kWoodcutter.size()]);
        }
        return {};
    }
};

} // namespace anno::audio
