#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <iterator>

#include <anno/audio/audio.hpp>
#include <anno/formats/bytes.hpp>
#include <anno/formats/file.hpp>

namespace anno::audio {

namespace {

constexpr std::array<int, 16> kImaIndexTable = {
    -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8,
};

constexpr std::array<int, 89> kImaStepTable = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,
    25,    28,    31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,
    88,    97,    107,   118,   130,   143,   157,   173,   190,   209,   230,   253,   279,
    307,   337,   371,   408,   449,   494,   544,   598,   658,   724,   796,   876,   963,
    1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,  2272,  2499,  2749,  3024,  3327,
    3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,  9493,  10442, 11487,
    12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
};

struct ImaState {
    int predictor = 0;
    int step_index = 0;

    std::int16_t decode_nibble(std::uint8_t nibble) {
        const int step = kImaStepTable[static_cast<std::size_t>(step_index)];
        int diff = step >> 3;
        if (nibble & 1u) {
            diff += step >> 2;
        }
        if (nibble & 2u) {
            diff += step >> 1;
        }
        if (nibble & 4u) {
            diff += step;
        }
        if (nibble & 8u) {
            predictor -= diff;
        } else {
            predictor += diff;
        }
        predictor = std::clamp(predictor, -32768, 32767);
        step_index = std::clamp(step_index + kImaIndexTable[nibble & 0x0Fu], 0, 88);
        return static_cast<std::int16_t>(predictor);
    }
};

formats::Result<PcmBuffer, std::string> decode_ima_adpcm(std::span<const std::uint8_t> data,
                                                         std::uint32_t sample_rate,
                                                         std::uint16_t channels,
                                                         std::uint16_t block_align) {
    if (channels != 1 && channels != 2) {
        return std::string("IMA-ADPCM supports only 1 or 2 channels");
    }
    const std::size_t header_bytes = static_cast<std::size_t>(channels) * 4;
    if (block_align < header_bytes) {
        return std::string("IMA-ADPCM block_align too small");
    }
    PcmBuffer out;
    out.sample_rate = sample_rate;
    out.channels = channels;
    const std::size_t num_blocks = data.size() / block_align;
    out.samples.reserve(num_blocks * (block_align * 2));

    for (std::size_t b = 0; b < num_blocks; ++b) {
        const std::size_t base = b * block_align;
        ImaState st[2]{};
        for (std::uint16_t ch = 0; ch < channels; ++ch) {
            const std::size_t off = base + static_cast<std::size_t>(ch) * 4;
            st[ch].predictor = static_cast<std::int16_t>(formats::u16_le(data, off));
            st[ch].step_index = std::clamp<int>(data[off + 2], 0, 88);
        }
        if (channels == 1) {
            out.samples.push_back(static_cast<std::int16_t>(st[0].predictor));
            for (std::size_t pos = base + 4; pos < base + block_align; ++pos) {
                const std::uint8_t byte = data[pos];
                out.samples.push_back(st[0].decode_nibble(byte & 0x0Fu));
                out.samples.push_back(st[0].decode_nibble((byte >> 4) & 0x0Fu));
            }
        } else {
            out.samples.push_back(static_cast<std::int16_t>(st[0].predictor));
            out.samples.push_back(static_cast<std::int16_t>(st[1].predictor));
            // Stereo Microsoft IMA-ADPCM interleaves 4 bytes (8 samples) left, 4 bytes right.
            for (std::size_t pos = base + 8; pos + 8 <= base + block_align; pos += 8) {
                std::int16_t left[8]{};
                std::int16_t right[8]{};
                for (int i = 0; i < 4; ++i) {
                    const std::uint8_t lb = data[pos + static_cast<std::size_t>(i)];
                    left[i * 2] = st[0].decode_nibble(lb & 0x0Fu);
                    left[i * 2 + 1] = st[0].decode_nibble((lb >> 4) & 0x0Fu);
                    const std::uint8_t rb = data[pos + 4 + static_cast<std::size_t>(i)];
                    right[i * 2] = st[1].decode_nibble(rb & 0x0Fu);
                    right[i * 2 + 1] = st[1].decode_nibble((rb >> 4) & 0x0Fu);
                }
                for (int i = 0; i < 8; ++i) {
                    out.samples.push_back(left[i]);
                    out.samples.push_back(right[i]);
                }
            }
        }
    }
    return out;
}

constexpr std::array<int, 16> kMsAdpcmAdaptTable = {
    230, 230, 230, 230, 307, 409, 512, 614, 768, 614, 512, 409, 307, 230, 230, 230,
};

formats::Result<PcmBuffer, std::string>
decode_ms_adpcm(std::span<const std::uint8_t> data, std::uint32_t sample_rate,
                std::uint16_t channels, std::uint16_t block_align, std::uint16_t samples_per_block,
                std::span<const std::pair<std::int16_t, std::int16_t>> coeffs) {
    if (channels != 1 && channels != 2) {
        return std::string("MS-ADPCM supports only 1 or 2 channels");
    }
    const std::size_t header_bytes = static_cast<std::size_t>(channels) * 7;
    if (block_align < header_bytes || coeffs.empty()) {
        return std::string("MS-ADPCM invalid block_align or coefficient table");
    }
    PcmBuffer out;
    out.sample_rate = sample_rate;
    out.channels = channels;
    const std::size_t num_blocks = data.size() / block_align;
    const std::size_t phys_frames = 2u + ((block_align - header_bytes) * 2u) / channels;
    const std::size_t max_frames =
        samples_per_block >= 2u ? std::min<std::size_t>(samples_per_block, phys_frames)
                                : phys_frames;
    constexpr std::size_t kMaxAdpcmSamples = 128u * 1024u * 1024u; // 256 MiB PCM ceiling
    if (num_blocks > 0u && max_frames > kMaxAdpcmSamples / (num_blocks * channels)) {
        return std::string("MS-ADPCM decoded sample count exceeds safety limit");
    }
    out.samples.reserve(num_blocks * max_frames * channels);

    struct MsCh {
        int c1 = 0;
        int c2 = 0;
        int delta = 16;
        int s1 = 0;
        int s2 = 0;
        std::int16_t step(std::uint8_t nibble) {
            const std::int64_t signed_nib =
                (nibble >= 8u) ? (static_cast<std::int64_t>(nibble) - 16)
                               : static_cast<std::int64_t>(nibble);
            const std::int64_t pred64 =
                ((std::int64_t{s1} * c1) + (std::int64_t{s2} * c2)) / 256 +
                signed_nib * std::int64_t{delta};
            const int pred = static_cast<int>(std::clamp<std::int64_t>(pred64, -32768, 32767));
            s2 = s1;
            s1 = pred;
            const std::int64_t next_delta =
                (std::int64_t{kMsAdpcmAdaptTable[nibble & 0x0Fu]} * std::int64_t{delta}) / 256;
            delta = static_cast<int>(std::clamp<std::int64_t>(next_delta, 16, 32767));
            return static_cast<std::int16_t>(pred);
        }
    };

    for (std::size_t b = 0; b < num_blocks; ++b) {
        const std::size_t base = b * block_align;
        MsCh ch[2]{};
        for (std::uint16_t c = 0; c < channels; ++c) {
            const std::size_t idx =
                std::min<std::size_t>(data[base + c], coeffs.size() - 1);
            ch[c].c1 = coeffs[idx].first;
            ch[c].c2 = coeffs[idx].second;
            const int raw_delta = static_cast<std::int16_t>(
                formats::u16_le(data, base + channels + static_cast<std::size_t>(c) * 2));
            ch[c].delta = std::clamp(raw_delta, 16, 32767);
            ch[c].s1 = static_cast<std::int16_t>(
                formats::u16_le(data, base + channels * 3 + static_cast<std::size_t>(c) * 2));
            ch[c].s2 = static_cast<std::int16_t>(
                formats::u16_le(data, base + channels * 5 + static_cast<std::size_t>(c) * 2));
        }
        for (std::uint16_t c = 0; c < channels; ++c) {
            out.samples.push_back(static_cast<std::int16_t>(ch[c].s2));
        }
        for (std::uint16_t c = 0; c < channels; ++c) {
            out.samples.push_back(static_cast<std::int16_t>(ch[c].s1));
        }
        std::size_t emitted = 2u * channels;
        const std::size_t limit = max_frames * channels;
        std::uint16_t cur_ch = 0;
        for (std::size_t pos = base + header_bytes; pos < base + block_align && emitted < limit;
             ++pos) {
            const std::uint8_t byte = data[pos];
            out.samples.push_back(ch[cur_ch].step((byte >> 4) & 0x0Fu));
            ++emitted;
            cur_ch = static_cast<std::uint16_t>((cur_ch + 1u) % channels);
            if (emitted < limit) {
                out.samples.push_back(ch[cur_ch].step(byte & 0x0Fu));
                ++emitted;
                cur_ch = static_cast<std::uint16_t>((cur_ch + 1u) % channels);
            }
        }
    }
    return out;
}

} // namespace

formats::Result<PcmBuffer, std::string> decode_wav(std::span<const std::uint8_t> bytes) {
    if (bytes.size() < 12 || std::memcmp(bytes.data(), "RIFF", 4) != 0 ||
        std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) {
        return std::string("not a RIFF/WAVE file");
    }

    bool have_fmt = false;
    std::uint16_t format_tag = 0;
    std::uint16_t channels = 0;
    std::uint32_t sample_rate = 0;
    std::uint16_t block_align = 0;
    std::uint16_t bits_per_sample = 0;
    std::uint16_t ms_samples_per_block = 0;
    std::vector<std::pair<std::int16_t, std::int16_t>> ms_coeffs;
    std::span<const std::uint8_t> data_chunk;

    std::size_t pos = 12;
    while (pos + 8 <= bytes.size()) {
        const std::uint32_t chunk_sz = formats::u32_le(bytes, pos + 4);
        const std::size_t payload_pos = pos + 8;
        if (payload_pos > bytes.size()) {
            break;
        }
        const std::size_t avail = std::min<std::size_t>(chunk_sz, bytes.size() - payload_pos);
        if (std::memcmp(bytes.data() + pos, "fmt ", 4) == 0 && avail >= 16) {
            format_tag = formats::u16_le(bytes, payload_pos + 0);
            channels = formats::u16_le(bytes, payload_pos + 2);
            sample_rate = formats::u32_le(bytes, payload_pos + 4);
            block_align = formats::u16_le(bytes, payload_pos + 12);
            bits_per_sample = formats::u16_le(bytes, payload_pos + 14);
            if (format_tag == 0x0002u && avail >= 22) {
                ms_samples_per_block = formats::u16_le(bytes, payload_pos + 18);
                const std::uint16_t n_coef = formats::u16_le(bytes, payload_pos + 20);
                ms_coeffs.clear();
                for (std::uint16_t i = 0;
                     i < n_coef && payload_pos + 22 + static_cast<std::size_t>(i) * 4 + 4 <=
                                       payload_pos + avail;
                     ++i) {
                    const std::size_t co = payload_pos + 22 + static_cast<std::size_t>(i) * 4;
                    ms_coeffs.emplace_back(static_cast<std::int16_t>(formats::u16_le(bytes, co)),
                                           static_cast<std::int16_t>(formats::u16_le(bytes, co + 2)));
                }
            }
            have_fmt = true;
        } else if (std::memcmp(bytes.data() + pos, "data", 4) == 0) {
            data_chunk = bytes.subspan(payload_pos, avail);
        }
        pos = payload_pos + chunk_sz + (chunk_sz & 1u);
    }

    if (!have_fmt || data_chunk.empty() || channels == 0 || sample_rate == 0) {
        return std::string("WAV missing fmt or data chunk");
    }

    if (format_tag == 0x0002u) {
        return decode_ms_adpcm(data_chunk, sample_rate, channels, block_align,
                               ms_samples_per_block, ms_coeffs);
    }
    if (format_tag == 0x0011u) {
        return decode_ima_adpcm(data_chunk, sample_rate, channels, block_align);
    }
    if (format_tag != 1u) {
        return std::string("unsupported WAV format tag: ") + std::to_string(format_tag);
    }

    PcmBuffer out;
    out.sample_rate = sample_rate;
    out.channels = channels;
    if (bits_per_sample == 16) {
        const std::size_t count = data_chunk.size() / 2;
        out.samples.resize(count);
        for (std::size_t i = 0; i < count; ++i) {
            out.samples[i] = static_cast<std::int16_t>(formats::u16_le(data_chunk, i * 2));
        }
        return out;
    }
    if (bits_per_sample == 8) {
        out.samples.resize(data_chunk.size());
        for (std::size_t i = 0; i < data_chunk.size(); ++i) {
            out.samples[i] = static_cast<std::int16_t>((static_cast<int>(data_chunk[i]) - 128) << 8);
        }
        return out;
    }
    return std::string("unsupported PCM bit depth: ") + std::to_string(bits_per_sample);
}

formats::Result<PcmBuffer, std::string> decode_wav_file(const std::filesystem::path& path) {
    const auto bytes = formats::read_file(path);
    if (!bytes) {
        return std::string("cannot open WAV file: ") + path.string();
    }
    return decode_wav(*bytes);
}

} // namespace anno::audio
