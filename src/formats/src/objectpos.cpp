#include <algorithm>
#include <cmath>
#include <cstring>

#include <anno/formats/objectpos.hpp>

namespace anno::formats::objectpos {

namespace {
constexpr std::array<std::uint8_t, kNameLen> kConpo2 = {'C', 'O', 'N', 'P', 'O', '2'};
constexpr std::array<std::uint8_t, kNameLen> kWPlane = {'W', 'P', 'L', 'A', 'N', 'E'};

float f32_le(Bytes data, std::size_t off) {
    const std::uint32_t bits = u32_le(data, off);
    float f = 0.0F;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}
} // namespace

std::string SubRecord::name_str() const {
    const auto end = std::find(name.begin(), name.end(), std::uint8_t{0});
    return {name.begin(), end};
}

Result<ObjectPos, std::string> ObjectPos::parse(Bytes record) {
    ObjectPos out;
    std::size_t at = 0;
    while (at < record.size()) {
        if (record.size() - at < kHeaderLen) {
            return "OBJECTPOS: sub-record header at " + std::to_string(at) + " runs past the end";
        }
        SubRecord sub;
        std::copy_n(record.begin() + static_cast<std::ptrdiff_t>(at), kNameLen, sub.name.begin());
        const std::size_t size = u16_le(record, at + kNameLen);
        at += kHeaderLen;
        if (record.size() - at < size) {
            return "OBJECTPOS: sub-record '" + sub.name_str() + "' of " + std::to_string(size) +
                   " bytes runs past the end";
        }
        if (sub.name == kConpo2 && size % kArrowLen != 0) {
            return "OBJECTPOS: CONPO2 size " + std::to_string(size) + " is not a multiple of 3";
        }
        const auto first = record.begin() + static_cast<std::ptrdiff_t>(at);
        sub.data.assign(first, first + static_cast<std::ptrdiff_t>(size));
        at += size;
        out.records.push_back(std::move(sub));
    }
    return out;
}

ByteBuffer ObjectPos::to_bytes() const {
    ByteBuffer out;
    for (const SubRecord& sub : records) {
        out.insert(out.end(), sub.name.begin(), sub.name.end());
        put_u16_le(out, static_cast<std::uint16_t>(sub.data.size()));
        out.insert(out.end(), sub.data.begin(), sub.data.end());
    }
    return out;
}

std::vector<Arrow> ObjectPos::conpo2() const {
    std::vector<Arrow> out;
    for (const SubRecord& sub : records) {
        if (sub.name != kConpo2)
            continue;
        out.clear();
        for (std::size_t i = 0; i + kArrowLen <= sub.data.size(); i += kArrowLen)
            out.push_back(Arrow{sub.data[i], sub.data[i + 1], sub.data[i + 2]});
    }
    return out;
}

std::vector<WPlaneQuad> ObjectPos::wplanes() const {
    std::vector<WPlaneQuad> out;
    for (const SubRecord& sub : records) {
        if (sub.name != kWPlane)
            continue;
        out.clear();
        const Bytes data(sub.data);
        for (std::size_t off = 0; off + kWPlaneLen <= data.size(); off += kWPlaneLen) {
            WPlaneQuad q;
            q.type = data[off];
            for (std::size_t k = 0; k < 4; ++k) {
                const std::size_t vo = off + 4u + k * 12u;
                q.v[k][0] = f32_le(data, vo);
                q.v[k][1] = f32_le(data, vo + 4u);
                q.v[k][2] = f32_le(data, vo + 8u);
            }
            out.push_back(q);
        }
    }
    return out;
}

std::optional<float> eval_wplane(std::span<const WPlaneQuad> quads, std::uint8_t w0,
                                 std::uint8_t h0, std::uint8_t rot, float local_x, float local_z) {
    if (quads.empty()) {
        return std::nullopt;
    }
    // Exact inverse of tAnlage::slot[38]
    float px = local_x;
    float pz = local_z;
    switch (rot & 3U) {
    case 1U:
        px = static_cast<float>(w0) - local_z;
        pz = local_x;
        break;
    case 2U:
        px = static_cast<float>(w0) - local_x;
        pz = static_cast<float>(h0) - local_z;
        break;
    case 3U:
        px = local_z;
        pz = static_cast<float>(h0) - local_x;
        break;
    default:
        break;
    }

    auto edge_proj = [&](const WPlaneQuad& q, int k) -> float {
        const int prev = (k + 3) & 3;
        const float ex = q.v[static_cast<std::size_t>(prev)][0] - q.v[static_cast<std::size_t>(k)][0];
        const float ez = q.v[static_cast<std::size_t>(prev)][2] - q.v[static_cast<std::size_t>(k)][2];
        const float len = static_cast<float>(std::sqrt(static_cast<double>(ex * ex + ez * ez)));
        if (!(len > 0.0F)) {
            return -1.0F;
        }
        const float inv = 1.0F / len;
        return ((px - q.v[static_cast<std::size_t>(k)][0]) * inv) * (ex * inv) +
               ((pz - q.v[static_cast<std::size_t>(k)][2]) * inv) * (ez * inv);
    };

    for (const WPlaneQuad& q : quads) {
        float t[4]{};
        bool inside = true;
        for (int k = 0; k < 4; ++k) {
            t[k] = edge_proj(q, k);
            if (t[k] < -1e-4F) {
                inside = false;
                break;
            }
        }
        if (!inside) {
            continue;
        }
        const float t0 = std::clamp(t[0], 0.0F, 1.0F);
        const float t1 = std::clamp(t[1], 0.0F, 1.0F);
        switch (q.type) {
        case 0U:
            return q.v[0][1];
        case 1U:
            return q.v[0][1] + (q.v[0][1] - q.v[1][1]) * t1 + (q.v[3][1] - q.v[0][1]) * t0;
        case 2U: {
            const float cross = -(q.v[3][2] - q.v[1][2]) * (px - q.v[1][0]) +
                                (q.v[3][0] - q.v[1][0]) * (pz - q.v[1][2]);
            if (cross < 0.0F) {
                return q.v[1][1] + (q.v[2][1] - q.v[1][1]) * t0 + (q.v[3][1] - q.v[2][1]) * t1;
            }
            return q.v[1][1] + (q.v[3][1] - q.v[0][1]) * t0 + (q.v[0][1] - q.v[1][1]) * t1;
        }
        default:
            continue;
        }
    }
    return std::nullopt;
}

} // namespace anno::formats::objectpos
