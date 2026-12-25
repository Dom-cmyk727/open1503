#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <string_view>
#include <vector>

#include <anno/app/scene_picture.hpp>
#include <anno/app/view_rotate.hpp>
#include <anno/formats/bytes.hpp>
#include <anno/formats/chunk.hpp>
#include <anno/formats/insel.hpp>

namespace anno::app {

namespace {

struct RotatedBackingHolder {
    std::shared_ptr<const render::Scene> base;
    std::vector<std::vector<std::uint8_t>> storage;
};

void push_u16_le(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
}

void push_u32_le(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
}

void append_rotated_object_records(const formats::insel::Island& src,
                                   const formats::anlagen::AnlagenFile& anlagen, int iw, int ih,
                                   int vw, int vh, std::uint8_t rot, formats::insel::Island& dst,
                                   render::Buffers& storage) {
    static constexpr std::array<std::string_view, 3> kObjRecs = {"GELAENDE", "PROD2", "FLUESSE"};
    // Flat 12-bit footprint cache avoids 90k+ AnlagenFile::footprint() lookups per Huge island.
    std::array<std::uint16_t, 4096> fp_cache{}; // packed (w << 8) | h; 0 = uncached
    const int blk_side = static_cast<int>(formats::insel::kBlock);
    const std::size_t bx_cnt = static_cast<std::size_t>((vw + blk_side - 1) / blk_side);
    const std::size_t by_cnt = static_cast<std::size_t>((vh + blk_side - 1) / blk_side);
    struct RotItem {
        std::uint16_t id_word;
        std::uint16_t state;
        std::uint16_t x;
        std::uint16_t y;
    };
    std::vector<std::vector<RotItem>> buckets(bx_cnt * by_cnt);
    for (const std::string_view rname : kObjRecs) {
        const auto objs = src.objects(rname);
        if (!objs || objs.value().empty()) {
            continue;
        }
        const auto nf = formats::chunk::name_field(rname);
        if (!nf) {
            continue;
        }
        for (auto& b : buckets) {
            b.clear();
        }
        for (const formats::insel::PlacedObject& o : objs.value()) {
            std::uint8_t fpw = 1u, fph = 1u;
            if (o.anlage < fp_cache.size()) {
                std::uint16_t packed = fp_cache[o.anlage];
                if (packed == 0u) {
                    const auto fp = anlagen.footprint(o.anlage).value_or(
                        std::pair<std::uint8_t, std::uint8_t>{std::uint8_t{1}, std::uint8_t{1}});
                    fpw = std::max<std::uint8_t>(1u, fp.first);
                    fph = std::max<std::uint8_t>(1u, fp.second);
                    fp_cache[o.anlage] = static_cast<std::uint16_t>((std::uint16_t{fpw} << 8) | fph);
                } else {
                    fpw = static_cast<std::uint8_t>(packed >> 8);
                    fph = static_cast<std::uint8_t>(packed & 0xFFu);
                }
            } else {
                const auto fp = anlagen.footprint(o.anlage).value_or(
                    std::pair<std::uint8_t, std::uint8_t>{std::uint8_t{1}, std::uint8_t{1}});
                fpw = fp.first;
                fph = fp.second;
            }
            const auto [ow, oh] = o.footprint(fpw, fph);
            const ViewRect vr = world_to_view_rect(o.x, o.y, ow, oh, iw, ih, rot);
            if (vr.x < 0 || vr.y < 0 || vr.x >= vw || vr.y >= vh) {
                continue;
            }
            const std::uint8_t nrot = world_to_view_rot4(o.rotation, rot);
            const std::uint16_t id_word = static_cast<std::uint16_t>(
                (o.anlage & 0x0FFFu) | ((o.reserved & 3u) << 12) | (nrot << 14));
            const std::size_t bx = static_cast<std::size_t>(vr.x / blk_side);
            const std::size_t by = static_cast<std::size_t>(vr.y / blk_side);
            buckets[bx * by_cnt + by].push_back(RotItem{id_word, o.state,
                                                        static_cast<std::uint16_t>(vr.x),
                                                        static_cast<std::uint16_t>(vr.y)});
        }
        // Emit in (bx, by) order matching the previous std::map<{bx, by}> ordering.
        for (std::size_t bx = 0; bx < bx_cnt; ++bx) {
            for (std::size_t by = 0; by < by_cnt; ++by) {
                const auto& list = buckets[bx * by_cnt + by];
                if (list.empty()) {
                    continue;
                }
                formats::insel::Block blk;
                blk.x = static_cast<std::uint16_t>(bx * static_cast<std::size_t>(blk_side));
                blk.y = static_cast<std::uint16_t>(by * static_cast<std::size_t>(blk_side));
                blk.width = static_cast<std::uint8_t>(
                    std::min<int>(blk_side, vw - static_cast<int>(blk.x)));
                blk.height = static_cast<std::uint8_t>(
                    std::min<int>(blk_side, vh - static_cast<int>(blk.y)));
                const auto hdr = blk.header_bytes();
                std::vector<std::uint8_t> payload;
                payload.reserve(hdr.size() + list.size() * formats::insel::kItemLen);
                payload.insert(payload.end(), hdr.begin(), hdr.end());
                for (const RotItem& it : list) {
                    push_u16_le(payload, it.id_word);
                    push_u16_le(payload, it.state);
                    payload.push_back(static_cast<std::uint8_t>(it.x - blk.x));
                    payload.push_back(static_cast<std::uint8_t>(it.y - blk.y));
                }
                storage.push_back(std::move(payload));
                formats::chunk::Chunk ch;
                ch.name_field = *nf;
                ch.payload = formats::Bytes(storage.back());
                dst.records.push_back(std::move(ch));
            }
        }
    }
}

} // namespace

std::pair<double, double>
world_to_view_pt(double wx, double wy, int world_w, int world_h, std::uint8_t cam_rot) {
    switch (cam_rot & 3u) {
    case 1u:
        return {wy, static_cast<double>(world_w) - wx};
    case 2u:
        return {static_cast<double>(world_w) - wx, static_cast<double>(world_h) - wy};
    case 3u:
        return {static_cast<double>(world_h) - wy, wx};
    default:
        return {wx, wy};
    }
}

std::pair<double, double>
view_to_world_pt(double vx, double vy, int world_w, int world_h, std::uint8_t cam_rot) {
    switch (cam_rot & 3u) {
    case 1u:
        return {static_cast<double>(world_w) - vy, vx};
    case 2u:
        return {static_cast<double>(world_w) - vx, static_cast<double>(world_h) - vy};
    case 3u:
        return {vy, static_cast<double>(world_h) - vx};
    default:
        return {vx, vy};
    }
}

sim::TileXY
world_to_view_tile(sim::TileXY w, int world_w, int world_h, std::uint8_t cam_rot) {
    switch (cam_rot & 3u) {
    case 1u:
        return {w.y, world_w - 1 - w.x};
    case 2u:
        return {world_w - 1 - w.x, world_h - 1 - w.y};
    case 3u:
        return {world_h - 1 - w.y, w.x};
    default:
        return w;
    }
}

sim::TileXY
view_to_world_tile(sim::TileXY v, int world_w, int world_h, std::uint8_t cam_rot) {
    switch (cam_rot & 3u) {
    case 1u:
        return {world_w - 1 - v.y, v.x};
    case 2u:
        return {world_w - 1 - v.x, world_h - 1 - v.y};
    case 3u:
        return {v.y, world_h - 1 - v.x};
    default:
        return v;
    }
}

ViewRect
world_to_view_rect(int x, int y, int w, int h, int world_w, int world_h, std::uint8_t cam_rot) {
    switch (cam_rot & 3u) {
    case 1u:
        return {y, world_w - x - w, h, w};
    case 2u:
        return {world_w - x - w, world_h - y - h, w, h};
    case 3u:
        return {world_h - y - h, x, h, w};
    default:
        return {x, y, w, h};
    }
}

std::shared_ptr<const render::Scene>
rotate_scene_for_view(const std::shared_ptr<const render::Scene>& base, int world_w, int world_h,
                      std::uint8_t cam_rot) {
    const std::uint8_t rot = cam_rot & 3u;
    if (!base || rot == 0u) {
        return base;
    }
    auto holder = std::make_shared<RotatedBackingHolder>();
    holder->base = base;
    auto own_buf = [&](std::vector<std::uint8_t> buf) -> formats::Bytes {
        holder->storage.push_back(std::move(buf));
        return formats::Bytes(holder->storage.back());
    };

    const auto name_height = formats::chunk::name_field("HEIGHT");
    const auto name_gfx = formats::chunk::name_field("GFXID");
    if (!name_height || !name_gfx) {
        return base;
    }

    std::vector<formats::insel::Island> out_islands;
    out_islands.reserve(base->islands.size());

    for (const formats::insel::Island& src : base->islands) {
        const int iw = static_cast<int>(src.width);
        const int ih = static_cast<int>(src.height);
        if (iw <= 0 || ih <= 0) {
            continue;
        }
        const ViewRect vrect = world_to_view_rect(src.x, src.y, iw, ih, world_w, world_h, rot);
        const int vw = vrect.w;
        const int vh = vrect.h;

        formats::insel::Island dst;
        dst.version = formats::insel::Version::Insel5;
        dst.x = static_cast<std::uint16_t>(std::clamp(vrect.x, 0, 65535));
        dst.y = static_cast<std::uint16_t>(std::clamp(vrect.y, 0, 65535));
        dst.width = static_cast<std::uint16_t>(vw);
        dst.height = static_cast<std::uint16_t>(vh);
        dst.number = src.number;

        std::vector<std::uint8_t> head_bytes;
        head_bytes.reserve(formats::insel::kInsel5HeadLen);
        push_u16_le(head_bytes, dst.x);
        push_u16_le(head_bytes, dst.y);
        push_u16_le(head_bytes, dst.width);
        push_u16_le(head_bytes, dst.height);
        push_u32_le(head_bytes, dst.number);
        dst.head = own_buf(std::move(head_bytes));

        // Keep non-grid/non-object metadata records verbatim (INFO, ANBAU, etc.)
        for (const auto& rec : src.records) {
            const auto rn = rec.name();
            if (rn != "HEIGHT" && rn != "GFXID" && rn != "GELAENDE" && rn != "PROD2" &&
                rn != "FLUESSE") {
                dst.records.push_back(rec);
            }
        }

        // 1. Rotate HEIGHT vertex grid (iso::corners reads (lx, ly), (lx+1, ly), (lx, ly+1), (lx+1, ly+1))
        if (auto sh = src.heights(); sh && sh.value().size() == static_cast<std::size_t>(iw * ih)) {
            const auto& src_h = sh.value();
            std::vector<std::uint8_t> dst_h(static_cast<std::size_t>(vw * vh), 0u);
            for (int vly = 0; vly < vh; ++vly) {
                for (int vlx = 0; vlx < vw; ++vlx) {
                    int wlx = 0, wly = 0;
                    if (rot == 1u) {
                        wlx = iw - vly;
                        wly = vlx;
                    } else if (rot == 2u) {
                        wlx = iw - vlx;
                        wly = ih - vly;
                    } else {
                        wlx = vly;
                        wly = ih - vlx;
                    }
                    wlx = std::clamp(wlx, 0, iw - 1);
                    wly = std::clamp(wly, 0, ih - 1);
                    dst_h[static_cast<std::size_t>(vly * vw + vlx)] =
                        src_h[static_cast<std::size_t>(wly * iw + wlx)];
                }
            }
            auto blocks = formats::insel::encode_blocks(
                dst_h, static_cast<std::size_t>(vw), static_cast<std::size_t>(vh), 1u);
            for (auto& b : blocks) {
                formats::chunk::Chunk ch;
                ch.name_field = *name_height;
                ch.payload = own_buf(std::move(b));
                dst.records.push_back(std::move(ch));
            }
        }

        // 2. Rotate GFXID tile grid & increment each GroundCell's quarter-turn texture rotation
        if (auto sg = src.gfx_ids(); sg && sg.value().size() == static_cast<std::size_t>(iw * ih)) {
            const auto& src_g = sg.value();
            std::vector<std::uint8_t> dst_g(static_cast<std::size_t>(vw * vh) * 2u, 0u);
            for (int ly = 0; ly < ih; ++ly) {
                for (int lx = 0; lx < iw; ++lx) {
                    const sim::TileXY vt = world_to_view_tile({lx, ly}, iw, ih, rot);
                    auto gc = formats::insel::GroundCell::from_gfx_id(
                        src_g[static_cast<std::size_t>(ly * iw + lx)]);
                    if (gc.texture != 0u) {
                        gc.rotation = static_cast<std::uint8_t>((gc.rotation + rot) & 3u);
                    }
                    const std::uint16_t raw = gc.to_gfx_id();
                    const std::size_t off = static_cast<std::size_t>(vt.y * vw + vt.x) * 2u;
                    dst_g[off] = static_cast<std::uint8_t>(raw & 0xFFu);
                    dst_g[off + 1] = static_cast<std::uint8_t>(raw >> 8);
                }
            }
            auto blocks = formats::insel::encode_blocks(
                dst_g, static_cast<std::size_t>(vw), static_cast<std::size_t>(vh), 2u);
            for (auto& b : blocks) {
                formats::chunk::Chunk ch;
                ch.name_field = *name_gfx;
                ch.payload = own_buf(std::move(b));
                dst.records.push_back(std::move(ch));
            }
        }

        // 3. Rotate GELAENDE / PROD2 / FLUESSE placed objects & their Anlagen 4-angle sprite rotation
        append_rotated_object_records(src, base->anlagen, iw, ih, vw, vh, rot, dst,
                                      holder->storage);
        out_islands.push_back(std::move(dst));
    }

    render::Scene::Backing backing(holder, &holder->storage);
    auto out = render::Scene::create_sharing_caches(*base, base->name, std::move(out_islands),
                                                    std::move(backing));
    out->flip_terrain_diag = (rot & 1u) != 0u;
    return out;
}

RotatedScenePatch
update_rotated_scene_islands(const std::shared_ptr<const render::Scene>& prev_rot,
                             const std::shared_ptr<const render::Scene>& base,
                             std::span<const std::size_t> changed_islands, int world_w, int world_h,
                             std::uint8_t cam_rot) {
    const std::uint8_t rot = cam_rot & 3u;
    if (!base || rot == 0u) {
        return {base, {}};
    }
    if (!prev_rot || prev_rot->islands.size() != base->islands.size()) {
        return {rotate_scene_for_view(base, world_w, world_h, rot), {}};
    }
    std::set<std::size_t> unique_idx;
    for (const std::size_t idx : changed_islands) {
        if (idx < base->islands.size()) {
            unique_idx.insert(idx);
        }
    }
    if (unique_idx.empty()) {
        return {prev_rot, {}};
    }
    std::vector<render::Scene::IslandUpdate> updates;
    updates.reserve(unique_idx.size());
    std::set<render::ChunkKey> keys;
    for (const std::size_t idx : unique_idx) {
        const formats::insel::Island& src = base->islands[idx];
        const formats::insel::Island& old_rot = prev_rot->islands[idx];
        const int iw = static_cast<int>(src.width);
        const int ih = static_cast<int>(src.height);
        const int vw = static_cast<int>(old_rot.width);
        const int vh = static_cast<int>(old_rot.height);
        if (iw <= 0 || ih <= 0 || vw <= 0 || vh <= 0) {
            continue;
        }
        formats::insel::Island dst = old_rot;
        dst.records.clear();
        dst.records.reserve(old_rot.records.size());
        // Reuse rotated HEIGHT, GFXID, INFO, ANBAU, etc. verbatim (owned by prev_rot's backing).
        for (const auto& rec : old_rot.records) {
            const auto rn = rec.name();
            if (rn != "GELAENDE" && rn != "PROD2" && rn != "FLUESSE") {
                dst.records.push_back(rec);
            }
        }
        render::Buffers storage;
        append_rotated_object_records(src, prev_rot->anlagen, iw, ih, vw, vh, rot, dst, storage);
        auto lists = render::Scene::build_island_lists(dst, prev_rot->anlagen,
                                                       render::PayloadKind::Incremental);
        const auto ckeys =
            island_change_chunk_keys(*prev_rot, idx, prev_rot->island_lists(idx), *lists);
        keys.insert(ckeys.begin(), ckeys.end());
        render::Scene::IslandUpdate u;
        u.index = idx;
        u.island = std::move(dst);
        u.lists = std::move(lists);
        u.storage = render::accounted_buffers(std::move(storage), render::PayloadKind::Incremental);
        updates.push_back(std::move(u));
    }
    if (updates.empty()) {
        return {prev_rot, {}};
    }
    return {prev_rot->with_islands(std::move(updates)),
            std::vector<render::ChunkKey>(keys.begin(), keys.end())};
}

} // namespace anno::app
