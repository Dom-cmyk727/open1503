#include <algorithm>

#include <anno/formats/anlagen.hpp>

namespace anno::formats::anlagen {

Result<AnlagenFile, std::string> AnlagenFile::parse(Bytes buf) {
    auto cs = colors::parse_anlagen(buf);
    if (!cs) {
        return cs.error();
    }
    auto f = chunk::parse_file(buf);
    if (!f) {
        return std::string("Anlagen.dat: no root");
    }
    const chunk::Chunk& root = f.value().chunks.front();
    if (!root.is_container) {
        return std::string("Anlagen.dat: root is not a container");
    }
    AnlagenFile out;
    out.colors = std::move(cs).value();
    const chunk::Chunk* anl = nullptr;
    for (const auto& c : root.children) {
        if (c.name() == "ANLAGEN") {
            anl = &c;
            break;
        }
    }
    if (anl == nullptr) {
        return std::string("Anlagen.dat: no ANLAGEN");
    }
    auto entry_list = chunk::parse_chunks(anl->payload);
    if (!entry_list) {
        return std::string("Anlagen.dat: ANLAGEN is not a chunk sequence");
    }
    out.entry_chunks = std::move(*entry_list);
    for (const auto& c : out.entry_chunks) {
        auto e = figuren::Entry::parse(c);
        if (!e) {
            return e.error();
        }
        out.entries.push_back(std::move(e).value());
    }
    for (const auto& c : root.children) {
        if (c.name() != "TEXTURES") {
            continue;
        }
        if (c.payload.size() < kVolumePrefixLen) {
            return std::string("Anlagen.dat: TEXTURES shorter than 8");
        }
        out.volumes.push_back(
            {u32_le(c.payload, 0), u32_le(c.payload, 4), c.payload.subspan(kVolumePrefixLen)});
    }
    out.id_lut.assign(4096u, -1);
    out.stage_shift_lut.assign(4096u, 0);
    out.id_index.reserve(out.entries.size());
    for (std::size_t i = 0; i < out.entries.size(); ++i) {
        const std::uint32_t eid = out.entries[i].id;
        if (eid < out.id_lut.size() && out.id_lut[eid] < 0) {
            out.id_lut[eid] = static_cast<std::int32_t>(i);
            if (const auto head = out.entries[i].record("HEAD"); head && head->size() > 0x18) {
                out.stage_shift_lut[eid] = (*head)[0x18];
            }
        }
        out.id_index.emplace_back(eid, i);
    }
    std::stable_sort(out.id_index.begin(), out.id_index.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    return out;
}

const Volume* AnlagenFile::volume(std::uint32_t group) const {
    for (const auto& v : volumes) {
        if (v.group == group) {
            return &v;
        }
    }
    return nullptr;
}

const figuren::Entry* AnlagenFile::entry(std::uint32_t id) const {
    if (id_index.size() == entries.size()) {
        if (id < id_lut.size()) {
            const std::int32_t idx = id_lut[id];
            if (idx >= 0 && static_cast<std::size_t>(idx) < entries.size() &&
                entries[static_cast<std::size_t>(idx)].id == id) {
                return &entries[static_cast<std::size_t>(idx)];
            }
            if (idx < 0) {
                return nullptr;
            }
        } else {
            const auto it = std::lower_bound(
                id_index.begin(), id_index.end(), id,
                [](const auto& kv, std::uint32_t target) { return kv.first < target; });
            if (it != id_index.end() && it->first == id && it->second < entries.size() &&
                entries[it->second].id == id) {
                return &entries[it->second];
            }
            if (it == id_index.end() || it->first != id) {
                return nullptr;
            }
        }
    }
    for (const auto& e : entries) {
        if (e.id == id) {
            return &e;
        }
    }
    return nullptr;
}

std::optional<std::pair<std::uint8_t, std::uint8_t>>
AnlagenFile::footprint(std::uint32_t id) const {
    const figuren::Entry* e = entry(id);
    if (e == nullptr) {
        return std::nullopt;
    }
    auto head = e->record("HEAD");
    if (!head || head->size() < 2) {
        return std::nullopt;
    }
    return std::pair{(*head)[0], (*head)[1]};
}

std::uint8_t AnlagenFile::stage_shift(std::uint32_t id) const {
    if (id < stage_shift_lut.size()) {
        return stage_shift_lut[id];
    }
    const figuren::Entry* e = entry(id);
    const auto head = e != nullptr ? e->record("HEAD") : std::nullopt;
    return head && head->size() > 0x18 ? (*head)[0x18] : std::uint8_t{0};
}

} // namespace anno::formats::anlagen
